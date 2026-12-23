#include "server_vehicles.h"

#include "bf3/core/gameplay/tree_break.h"
#include "bf3/host/gunplay.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/logic/round_natives.h"
#include "bf3/sim/vehicles/vehicle_input.h"
#include "bf3/sim/vehicles/vehicle_spawning.h"
#include "bf3/sim/vehicles/vehicle_targets.h"
#include "bf3/sim/weapons/spread_recoil.h"

#include <algorithm>
#include <cmath>

namespace bf3::host {

namespace {

static_assert(sim::weapons::kNoPackDriver == net::kNoVehicleOccupant);

sim::Vec3 rotate(const std::array<float, 4> &p_q, const sim::Vec3 &p_v) {
	const float x = p_q[0], y = p_q[1], z = p_q[2], w = p_q[3];
	const sim::Vec3 t = { 2.0f * (y * p_v[2] - z * p_v[1]), 2.0f * (z * p_v[0] - x * p_v[2]),
		2.0f * (x * p_v[1] - y * p_v[0]) };
	return { p_v[0] + w * t[0] + (y * t[2] - z * t[1]), p_v[1] + w * t[1] + (z * t[0] - x * t[2]),
		p_v[2] + w * t[2] + (x * t[1] - y * t[0]) };
}

}

EntryVehicle entry_vehicle(const ServerVehicle &p_vehicle) {
	return EntryVehicle{ p_vehicle.live, p_vehicle.team, p_vehicle.health.condition, p_vehicle.occupants,
		p_vehicle.occupant_ai };
}

ServerVehicles::ServerVehicles() {
	enter_target_.fill(kNoEnterTarget);
	use_held_.fill(0);
	seat_held_.fill(0);
}

ServerVehicles::~ServerVehicles() = default;

core::Status ServerVehicles::configure(std::shared_ptr<const LevelVehicles> p_level,
		std::shared_ptr<const sim::StaticWorldShapes> p_shapes, float p_spawn_delay_modifier) {
	level_ = std::move(p_level);
	shapes_ = std::move(p_shapes);
	modifier_ = std::isfinite(p_spawn_delay_modifier) && p_spawn_delay_modifier >= 0.0f ? p_spawn_delay_modifier : 1.0f;
	return rebuild();
}

void ServerVehicles::restart() {
	if (!rebuild().ok()) {
		++stats_.restart_failures;
	}
}

core::Status ServerVehicles::rebuild() {
	world_.reset();
	wreck_world_.reset();
	vehicles_.clear();
	targets_.clear();
	strikes_.clear();
	crew_kills_.clear();
	run_overs_.clear();
	obstacles_.clear();
	wrecks_.clear();
	destroyed_spawners_.clear();
	put_out_.clear();
	use_latch_.fill(0);
	use_ready_.fill(0);
	enter_target_.fill(kNoEnterTarget);
	enter_search_.fill(0);
	use_held_.fill(0);
	seat_held_.fill(0);
	exit_grace_.fill(0.0f);
	sent_tick_.reset();
	stats_.live = 0;
	if (level_ == nullptr || shapes_ == nullptr || level_->spawners.empty()) {
		return core::Status::success();
	}
	sim::VehicleWorldOptions o;
	o.max_vehicles = uint32_t(std::min<size_t>(level_->spawners.size(), sim::kMaxVehicleSlots));
	o.max_boxes = core::gameplay::kMaxTreeStumps;
	o.tuning = level_->tuning;
	core::Result<std::unique_ptr<sim::VehicleWorld>> w = sim::VehicleWorld::create(shapes_, o);
	if (!w) {
		return core::error_at("server vehicles", w.error());
	}
	world_ = std::move(*w);
	// SOURCE: notes R23-VG-parts D2 and its checker C31: the server wreck banger is a dynamic body beside the vehicles.
	core::Result<std::unique_ptr<sim::WreckWorld>> ww = sim::WreckWorld::create(shapes_, level_->tuning);
	if (!ww) {
		return core::error_at("server vehicles wrecks", ww.error());
	}
	wreck_world_ = std::move(*ww);
	vehicles_.resize(o.max_vehicles);
	for (ServerVehicle &v : vehicles_) {
		v.occupants.fill(net::kNoVehicleOccupant);
	}
	gunnery_.reset(vehicles_.size());
	scope_.configure(scope_viewers_, vehicles_.size(), scoped_);
	return core::Status::success();
}

void ServerVehicles::configure_scope(size_t p_viewers, bool p_scoped) {
	scope_viewers_ = p_viewers;
	scoped_ = p_scoped;
	scope_.configure(scope_viewers_, vehicles_.size(), scoped_);
}

std::optional<uint8_t> ServerVehicles::spawner_team(size_t p_spawner, const sim::logic::RoundNatives *p_natives) const {
	const LevelVehicleSpawner &s = level_->spawners[p_spawner];
	const sim::logic::ConquestNatives *conquest = p_natives != nullptr ? p_natives->conquest() : nullptr;
	if (conquest != nullptr) {
		if (const std::optional<uint8_t> gated = conquest->vehicle_spawner_team(s.object)) {
			return *gated == 0 ? std::nullopt : gated;
		}
	}
	bool enabled = s.enabled;
	if (p_natives != nullptr && s.logic_node != core::gameplay::kNoLogicIndex) {
		if (const std::optional<sim::logic::NativeStubState> native = p_natives->native_state(s.logic_node)) {
			enabled = native->enabled;
		}
	}
	if (!enabled) {
		return std::nullopt;
	}
	return s.team;
}

std::vector<uint32_t> ServerVehicles::take_destroyed_spawners() {
	std::vector<uint32_t> out;
	out.swap(destroyed_spawners_);
	return out;
}

void ServerVehicles::spawn_due(sim::Tick p_tick, const sim::logic::RoundNatives *p_natives) {
	if (!on()) {
		return;
	}
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		ServerVehicle &v = vehicles_[i];
		const LevelVehicleSpawner &s = level_->spawners[i];
		uint32_t requests = 0;
		if (p_natives != nullptr && s.logic_node != core::gameplay::kNoLogicIndex) {
			if (const std::optional<sim::logic::NativeStubState> native = p_natives->native_state(s.logic_node)) {
				requests = native->spawn_requests;
			}
		}
		const bool requested = requests > v.spawn_requests;
		v.spawn_requests = requests;
		if (v.live) {
			continue;
		}
		const std::optional<uint8_t> team = spawner_team(i, p_natives);
		if (!team) {
			v.counting = false;
			continue;
		}
		// INFERRED: an AutoSpawn-false spawner spawns only on its Spawn event, at once. Settle: a note on the vehicle
		// spawner's Spawn event.
		if (!s.auto_spawn) {
			if (!requested) {
				continue;
			}
			v.counting = true;
			v.due = p_tick;
		}
		// INFERRED: the respawn countdown starts once the wreck explodes and leaves (notes R3-G3 K: the start is not
		// traced). Settle: a note on when the vehicle respawn countdown starts.
		if (!v.counting) {
			v.counting = true;
			v.due = p_tick +
					sim::seconds_to_ticks(sim::vehicles::vehicle_spawn_delay(
							v.spawned, s.initial_spawn_delay, s.spawn_delay, modifier_));
		}
		if (p_tick < v.due) {
			continue;
		}
		const core::Status added = world_->add_vehicle(sim::VehicleSlot(i), level_->kinds[s.kind].model, s.placement);
		if (!added.ok()) {
			++stats_.spawn_failures;
			v.counting = false;
			continue;
		}
		if (wreck_world_ && wreck_world_->has(uint32_t(i))) {
			wreck_world_->remove(uint32_t(i));
		}
		v.wreck_on_wire = false;
		v.wreck_body = false;
		v.wreck_until = 0;
		v.live = true;
		v.counting = false;
		v.team = spawned_vehicle_team(level_->kinds[s.kind], s, *team);
		v.spawner_team = *team;
		++v.generation;
		++v.spawned;
		v.command = sim::VehicleCommand();
		v.jamming = {};
		v.occupants.fill(net::kNoVehicleOccupant);
		v.seen = v.occupants;
		v.seen_bot = {};
		v.player_left = {};
		v.seat_commands = {};
		v.armament = sim::vehicles::ArmamentState();
		v.health = sim::vehicles::spawned_vehicle_health(level_->kinds[s.kind].damage);
		v.disabler = VehicleCredit();
		v.destroyed_by = VehicleCredit();
		v.wreck_on_wire = false;
		gunnery_.spawned(i);
		++stats_.spawned;
		++stats_.live;
	}
	refresh_obstacles();
}

std::optional<VehicleSeat> ServerVehicles::seat_of(size_t p_slot) const {
	if (p_slot >= net::kMaxSlots) {
		return std::nullopt;
	}
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		const ServerVehicle &v = vehicles_[i];
		if (!v.live) {
			continue;
		}
		for (size_t k = 0; k < v.occupants.size(); ++k) {
			if (v.occupants[k] == p_slot) {
				return VehicleSeat{ uint16_t(i), uint8_t(k) };
			}
		}
	}
	return std::nullopt;
}

void ServerVehicles::vacate(const VehicleSeat &p_seat) {
	ServerVehicle &v = vehicles_[p_seat.vehicle];
	v.occupants[p_seat.seat] = net::kNoVehicleOccupant;
	if (p_seat.seat == 0) {
		v.command = sim::VehicleCommand();
	}
}

void ServerVehicles::exit(const VehicleSeat &p_seat) {
	const uint8_t occupant = vehicles_[p_seat.vehicle].occupants[p_seat.seat];
	if (occupant < exit_grace_.size()) {
		exit_grace_[occupant] = sim::vehicles::kRunOverExitGraceSeconds;
	}
	vacate(p_seat);
	ServerVehicle &v = vehicles_[p_seat.vehicle];
	if (const std::optional<uint8_t> team =
					team_on_last_exit(level_->kinds[level_->spawners[p_seat.vehicle].kind], entry_vehicle(v))) {
		v.team = *team;
	}
	++stats_.exits;
}

std::optional<sim::Vec3> ServerVehicles::use(size_t p_slot, const sim::Command &p_command,
		const sim::SoldierState &p_soldier, const sim::SoldierMotor &p_motor, const VehicleRider &p_rider) {
	if (!on() || p_slot >= net::kMaxSlots) {
		return std::nullopt;
	}
	const bool held = (p_command.buttons & sim::buttons::kUse) != 0;
	const bool pressed = held && use_held_[p_slot] == 0;
	use_held_[p_slot] = held ? 1 : 0;
	switch_seat(p_slot, sim::vehicles::seat_request(p_command.buttons), p_rider);
	if (!p_rider.ai) {
		return human_use(p_slot, p_command, p_soldier, p_motor, p_rider);
	}
	if (!pressed) {
		return std::nullopt;
	}
	if (const std::optional<VehicleSeat> seat = seat_of(p_slot)) {
		const std::optional<sim::Vec3> out = exit_position(p_slot, p_motor);
		exit(*seat);
		return out;
	}
	if (const std::optional<VehicleSeat> chosen = entry_choice(p_soldier.position, p_rider)) {
		take_seat(*chosen, p_slot, p_rider, p_motor);
	}
	return std::nullopt;
}

// SOURCE: notes R10-E-entry C1, C3, C5 and C6 (a latch set by an enter or exit and cleared while Use is up; enter and
// exit wait out a 0.5 s cooldown that both set). AI players skip this routine.
std::optional<sim::Vec3> ServerVehicles::human_use(size_t p_slot, const sim::Command &p_command,
		const sim::SoldierState &p_soldier, const sim::SoldierMotor &p_motor, const VehicleRider &p_rider) {
	const bool held = (p_command.buttons & sim::buttons::kUse) != 0;
	if (!held) {
		use_latch_[p_slot] = 0;
	}
	const std::optional<VehicleSeat> seat = seat_of(p_slot);
	if (seat) {
		enter_target_[p_slot] = kNoEnterTarget;
	} else if (p_command.tick >= enter_search_[p_slot]) {
		enter_target_[p_slot] = enter_target(p_soldier, p_motor, p_rider).value_or(kNoEnterTarget);
		enter_search_[p_slot] = p_command.tick + kEnterSearchTicks;
	}
	if (!held || use_latch_[p_slot] != 0 || p_command.tick < use_ready_[p_slot]) {
		return std::nullopt;
	}
	if (seat) {
		const std::optional<sim::Vec3> out = exit_position(p_slot, p_motor);
		exit(*seat);
		use_latch_[p_slot] = 1;
		use_ready_[p_slot] = p_command.tick + kUseCooldownTicks;
		return out;
	}
	const uint16_t target = enter_target_[p_slot];
	if (target >= vehicles_.size() || !vehicles_[target].live) {
		return std::nullopt;
	}
	const LevelVehicleSpawner &spawner = level_->spawners[target];
	if (const std::optional<uint8_t> chosen =
					entry_seat(level_->kinds[spawner.kind], spawner, entry_vehicle(vehicles_[target]), p_rider)) {
		take_seat(VehicleSeat{ target, *chosen }, p_slot, p_rider, p_motor);
		use_latch_[p_slot] = 1;
		use_ready_[p_slot] = p_command.tick + kUseCooldownTicks;
		enter_target_[p_slot] = kNoEnterTarget;
	}
	return std::nullopt;
}

// SOURCE: notes R12-U-hud D2 (the server's stored enter target is what the client's prompt shows).
// INFERRED: the target is written every time, as the input-action mask for EIAChangeVehicle is not found (notes
// R12-U-hud NOT FOUND). Settle: who sets that mask and its default.
std::optional<uint16_t> ServerVehicles::stored_enter_target(size_t p_slot) const {
	if (p_slot >= enter_target_.size() || enter_target_[p_slot] >= vehicles_.size() ||
			!vehicles_[enter_target_[p_slot]].live || seat_of(p_slot)) {
		return std::nullopt;
	}
	return enter_target_[p_slot];
}

// SOURCE: notes R10-E-entry C2 and its checker (the best score among the vehicles within 20 m of the feet, at the box
// centre in x and z and the origin's height; only that vehicle's reach is tested).
// INFERRED: the 10 considered are the nearest by origin. Settle: the order of the server's vehicle query.
std::optional<uint16_t> ServerVehicles::enter_target(
		const sim::SoldierState &p_soldier, const sim::SoldierMotor &p_motor, const VehicleRider &p_rider) const {
	if (!on()) {
		return std::nullopt;
	}
	const EnterView view = enter_view(p_soldier, p_motor.eye_height(p_soldier));
	std::vector<std::pair<float, size_t>> near;
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		if (!vehicles_[i].live) {
			continue;
		}
		const sim::Vec3 at = hull(i).trans;
		const float dx = at[0] - p_soldier.position[0], dy = at[1] - p_soldier.position[1],
					dz = at[2] - p_soldier.position[2];
		const float d2 = dx * dx + dy * dy + dz * dz;
		if (d2 <= kEnterSearchRadius * kEnterSearchRadius) {
			near.emplace_back(d2, i);
		}
	}
	std::stable_sort(near.begin(), near.end(), [](const auto &p_a, const auto &p_b) { return p_a.first < p_b.first; });
	near.resize(std::min(near.size(), kEnterSearchVehicles));
	std::optional<size_t> best;
	float best_score = 0.0f;
	for (const auto &[d2, i] : near) {
		const core::Transform h = hull(i);
		sim::Vec3 centre = h.transform_point(level_->kinds[level_->spawners[i].kind].box.centre);
		centre[1] = h.trans[1];
		const float score = enter_score(view, centre);
		if (score > best_score) {
			best_score = score;
			best = i;
		}
	}
	if (!best || !reachable(*best, view, p_rider)) {
		return std::nullopt;
	}
	return uint16_t(*best);
}

// SOURCE: notes R10-E-entry C4 and its checker (a seat P may take; then per seat in order: the seat point not behind
// the body, within its EntryRadius and a clear eye ray, with one second ray to the box centre per vehicle).
// INFERRED: the seat's box centre is the entry's transform with turrets at rest. Settle: the entry box's reader.
bool ServerVehicles::reachable(size_t p_vehicle, const EnterView &p_view, const VehicleRider &p_rider) const {
	const LevelVehicleSpawner &spawner = level_->spawners[p_vehicle];
	const LevelVehicleKind &kind = level_->kinds[spawner.kind];
	if (!entry_seat(kind, spawner, entry_vehicle(vehicles_[p_vehicle]), p_rider)) {
		return false;
	}
	const sim::VehicleState s = world_->state(sim::VehicleSlot(p_vehicle));
	bool second_ray = true;
	for (uint8_t k = 0; k < kind.seats && k < kind.seat_defs.size(); ++k) {
		const sim::Vec3 at = vehicle_seat_point(kind, k, s.body.rotation, s.body.origin);
		const sim::Vec3 w = { at[0] - p_view.eye[0], at[1] - p_view.eye[1], at[2] - p_view.eye[2] };
		const float reach = kind.seat_defs[k].entry_radius;
		if (p_view.body_forward[0] * w[0] + p_view.body_forward[1] * w[1] + p_view.body_forward[2] * w[2] < 0.0f ||
				!(w[0] * w[0] + w[1] * w[1] + w[2] * w[2] <= reach * reach)) {
			continue;
		}
		if (clear_line(p_vehicle, p_view.eye, at)) {
			return true;
		}
		if (second_ray) {
			second_ray = false;
			if (clear_line(p_vehicle, p_view.eye, hull_centre(p_vehicle))) {
				return true;
			}
		}
	}
	return false;
}

// SOURCE: notes R10-E-entry C4 checker (clear when the ray hits nothing or first hits the vehicle itself; the level's
// geometry and any other object block it).
// INFERRED: the ray meets the level's Collision and Raycast bodies and the vehicles' hull boxes, not soldiers.
// Settle: the enter ray's collision filter.
bool ServerVehicles::clear_line(size_t p_vehicle, const sim::Vec3 &p_from, const sim::Vec3 &p_to) const {
	float blocked = 1.0f;
	if (collision_ != nullptr) {
		sim::StaticHit hit;
		const sim::Vec3 delta = { p_to[0] - p_from[0], p_to[1] - p_from[1], p_to[2] - p_from[2] };
		if (collision_->ray(p_from, delta, sim::query_mask::kProjectile, &hit)) {
			blocked = std::min(blocked, hit.fraction);
		}
	}
	std::optional<float> own;
	for (const sim::vehicles::VehicleTarget &t : targets_) {
		sim::weapons::TargetHit hit;
		if (!sim::weapons::segment_target(p_from, p_to, t.target, hit)) {
			continue;
		}
		if (t.target.id == sim::vehicles::kVehicleTargetIdBase + uint32_t(p_vehicle)) {
			own = hit.fraction;
		} else {
			blocked = std::min(blocked, hit.fraction);
		}
	}
	return blocked >= 1.0f || (own && *own <= blocked);
}

// SOURCE: notes R10-E-entry D4 (a human entering a bot's seat from outside moves the bot to its next allowed seat, or
// puts it out when it has none).
void ServerVehicles::take_seat(
		const VehicleSeat &p_seat, size_t p_slot, const VehicleRider &p_rider, const sim::SoldierMotor &p_motor) {
	ServerVehicle &v = vehicles_[p_seat.vehicle];
	if (const std::optional<uint8_t> team = team_on_entry(entry_vehicle(v), p_rider)) {
		v.team = *team;
	}
	const uint8_t bot = v.occupants[p_seat.seat];
	const std::optional<sim::Vec3> bot_exit =
			bot != net::kNoVehicleOccupant ? exit_position(bot, p_motor) : std::nullopt;
	v.occupants[p_seat.seat] = uint8_t(p_slot);
	v.occupant_ai[p_seat.seat] = p_rider.ai;
	++stats_.entries;
	if (bot == net::kNoVehicleOccupant) {
		return;
	}
	const LevelVehicleSpawner &spawner = level_->spawners[p_seat.vehicle];
	if (const std::optional<uint8_t> next = next_entry_seat(
				level_->kinds[spawner.kind], spawner, entry_vehicle(v), p_seat.seat, VehicleRider{ v.team, true })) {
		v.occupants[*next] = bot;
		v.occupant_ai[*next] = true;
		++stats_.bots_moved_on;
		return;
	}
	if (bot_exit) {
		put_out_.emplace_back(bot, *bot_exit);
	}
	++stats_.bots_put_out;
	++stats_.exits;
}

std::vector<std::pair<uint8_t, sim::Vec3>> ServerVehicles::take_put_out() {
	std::vector<std::pair<uint8_t, sim::Vec3>> out;
	out.swap(put_out_);
	return out;
}

// STAND-IN: a bot's Use enters the nearest vehicle by centre of mass within its largest EntryRadius with a seat rule A
// allows; notes R10-E-entry E find no AI entry routine in BF3 MP. Settle: the bot AI port's own entry choice.
std::optional<VehicleSeat> ServerVehicles::entry_choice(const sim::Vec3 &p_at, const VehicleRider &p_rider) const {
	float best = INFINITY;
	std::optional<VehicleSeat> chosen;
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		const ServerVehicle &v = vehicles_[i];
		if (!v.live || v.health.condition == sim::vehicles::VehicleCondition::Destroyed) {
			continue;
		}
		const LevelVehicleSpawner &spawner = level_->spawners[i];
		const LevelVehicleKind &kind = level_->kinds[spawner.kind];
		const sim::Vec3 centre = world_->state(sim::VehicleSlot(i)).body.com_position;
		const float dx = centre[0] - p_at[0], dy = centre[1] - p_at[1], dz = centre[2] - p_at[2];
		const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
		if (!(distance <= kind.entry_radius) || distance >= best) {
			continue;
		}
		if (const std::optional<uint8_t> seat = entry_seat(kind, spawner, entry_vehicle(v), p_rider)) {
			best = distance;
			chosen = VehicleSeat{ uint16_t(i), *seat };
		}
	}
	return chosen;
}

void ServerVehicles::switch_seat(size_t p_slot, std::optional<uint8_t> p_wanted, const VehicleRider &p_rider) {
	const uint8_t key = p_wanted ? uint8_t(*p_wanted + 1u) : uint8_t(0);
	const bool pressed = key != 0 && key != seat_held_[p_slot];
	seat_held_[p_slot] = key;
	const std::optional<VehicleSeat> seat = pressed ? seat_of(p_slot) : std::nullopt;
	if (!seat || *p_wanted == seat->seat) {
		return;
	}
	ServerVehicle &v = vehicles_[seat->vehicle];
	const LevelVehicleSpawner &spawner = level_->spawners[seat->vehicle];
	if (!may_take_seat(level_->kinds[spawner.kind], spawner, entry_vehicle(v), *p_wanted, p_rider)) {
		return;
	}
	const uint8_t bot = v.occupants[*p_wanted];
	vacate(*seat);
	v.occupants[*p_wanted] = uint8_t(p_slot);
	v.occupant_ai[*p_wanted] = p_rider.ai;
	// SOURCE: notes R10-E-entry D4 checker (a seat key onto a bot's seat swaps the bot into the mover's old seat).
	if (bot != net::kNoVehicleOccupant) {
		v.occupants[seat->seat] = bot;
		v.occupant_ai[seat->seat] = true;
		++stats_.bots_moved_on;
	}
	++stats_.seat_switches;
}

void ServerVehicles::drive(size_t p_slot, const sim::Command &p_command) {
	const std::optional<VehicleSeat> seat = seat_of(p_slot);
	if (!seat) {
		return;
	}
	vehicles_[seat->vehicle].seat_commands[seat->seat] = p_command;
	if (seat->seat != 0) {
		return;
	}
	vehicles_[seat->vehicle].command = sim::vehicles::driver_command(p_command);
}

void ServerVehicles::leave(size_t p_slot) {
	if (const std::optional<VehicleSeat> seat = seat_of(p_slot)) {
		exit(*seat);
	}
	if (p_slot < use_held_.size()) {
		use_held_[p_slot] = 0;
		seat_held_[p_slot] = 0;
	}
}

core::Status ServerVehicles::configure_weapons(std::shared_ptr<const sim::weapons::SurfaceMaterialTable> p_materials,
		const sim::weapons::Mechanics &p_mechanics) {
	if (level_ == nullptr) {
		return core::Status::success();
	}
	kind_property_.assign(level_->kinds.size(), 0);
	kind_explosion_.assign(level_->kinds.size(), std::nullopt);
	kind_blast_property_.assign(level_->kinds.size(), std::nullopt);
	materials_ = p_materials;
	if (p_materials != nullptr) {
		for (size_t k = 0; k < level_->kinds.size(); ++k) {
			const LevelVehicleKind &kind = level_->kinds[k];
			if (kind.material.present) {
				const sim::weapons::SurfacePair pair = p_materials->pair_of(kind.material);
				kind_property_[k] = pair.resolved ? pair.property : uint8_t(0);
			}
			if (kind.explosion.present) {
				core::Result<sim::weapons::ExplosionSimDef> x =
						sim::weapons::make_explosion_sim_def(kind.explosion, *p_materials);
				if (!x) {
					return core::error_at("vehicle " + kind.blueprint, x.error());
				}
				kind_explosion_[k] = *x;
				const sim::weapons::SurfacePair blast = p_materials->pair_of(kind.explosion.material);
				if (kind.explosion.material.present && blast.resolved) {
					kind_blast_property_[k] = blast.property;
				}
			}
		}
	}
	BF3_TRY(gunnery_.configure(*level_, std::move(p_materials), p_mechanics));
	gunnery_.reset(vehicles_.size());
	if (gunnery_.table() != nullptr) {
		gunnery_source_.configure(*gunnery_.table(), level_->weapons);
	}
	kind_painters_.assign(level_->kinds.size(), {});
	for (size_t k = 0; k < level_->kinds.size() && gunnery_.table() != nullptr; ++k) {
		const LevelVehicleKind &kind = level_->kinds[k];
		const size_t weapons =
				kind.armament != nullptr ? std::min(kind.armament->weapons.size(), kind.weapon_defs.size()) : size_t(0);
		for (size_t w = 0; w < weapons; ++w) {
			const uint16_t def = kind.weapon_defs[w];
			if (def == kNoVehicleWeapon || def >= gunnery_.table()->defs.size()) {
				continue;
			}
			const sim::weapons::LockingSimDef &locking = gunnery_.table()->def(def, 0).locking;
			if (!locking.present || !locking.painter) {
				continue;
			}
			// INFERRED: a seat's laser painter locks through its LockingController like the soldier SOFLAM, from the
			// weapon's muzzle along its barrel. Settle: notes R12-U-seat B2 (the painter's lock law, unconfirmed).
			kind_painters_[k].push_back(SeatPainterDef{
					uint8_t(w), sim::weapons::LaserPainterDef{ locking.primary, locking.painted_time, {}, true } });
		}
	}
	return core::Status::success();
}

void ServerVehicles::configure_damage(
		const sim::weapons::WeaponTable &p_soldier_table, std::span<const core::gameplay::WeaponDef> p_soldier_defs) {
	soldier_source_.configure(p_soldier_table, p_soldier_defs);
}

bool ServerVehicles::hidden_crew(size_t p_slot) const {
	const std::optional<VehicleSeat> seat = seat_of(p_slot);
	return seat && !level_->kinds[level_->spawners[seat->vehicle].kind].exposed[seat->seat];
}

sim::Vec3 ServerVehicles::hull_centre(size_t p_vehicle) const {
	return hull(p_vehicle).transform_point(level_->kinds[level_->spawners[p_vehicle].kind].box.centre);
}

uint8_t ServerVehicles::hull_property(size_t p_vehicle) const {
	const uint16_t kind = level_->spawners[p_vehicle].kind;
	return kind < kind_property_.size() ? kind_property_[kind] : uint8_t(0);
}

void ServerVehicles::refresh_targets() {
	targets_.clear();
	pack_vehicles_.clear();
	lock_candidates_.clear();
	sweep_subjects_.clear();
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		const ServerVehicle &v = vehicles_[i];
		if (!v.live) {
			continue;
		}
		sim::vehicles::VehicleTarget t;
		t.target = sim::vehicles::hull_target(level_->kinds[level_->spawners[i].kind].box, hull(i),
				sim::vehicles::kVehicleTargetIdBase + uint32_t(i), hull_property(i));
		t.target.team = v.team;
		t.health = sim::vehicles::vehicle_health(level_->kinds[level_->spawners[i].kind].damage, v.health) /
				sim::vehicles::full_vehicle_health(level_->kinds[level_->spawners[i].kind].damage);
		for (const uint8_t o : v.occupants) {
			if (o != net::kNoVehicleOccupant && t.crew_count < t.crew.size()) {
				t.crew[t.crew_count++] = o;
			}
		}
		targets_.push_back(t);
		const sim::VehicleState state = world_->state(sim::VehicleSlot(i));
		pack_vehicles_.push_back(
				sim::weapons::PackVehicle{ 0, hull_centre(i), state.body.com_position, state.body.linear_velocity,
						level_->kinds[level_->spawners[i].kind].min_speed_for_mine, v.occupants[0] });
		sim::weapons::LockCandidate lock = level_->kinds[level_->spawners[i].kind].lock;
		lock.id = t.target.id;
		lock.team = v.team;
		lock.position = hull(i).trans;
		lock.aim = hull_centre(i);
		lock.occupied = t.crew_count > 0;
		// SOURCE: notes R2-G5 C and its checker (a jammed vehicle's lock signature is 0 for every lock type).
		lock.lockable = lock.lockable && !jammed(i);
		lock_candidates_.push_back(lock);
		// SOURCE: notes R16-GD-tugs B2 and its checker (every server controllable is a sweep candidate, vehicles too,
		// with its team and speed).
		sweep_subjects_.push_back(sim::weapons::SweepSubject{ 0, v.team, hull(i).trans,
				core::vec::length(state.body.linear_velocity), sim::weapons::SweepKind::Vehicle, uint16_t(i) });
	}
	refresh_obstacles();
}

// INFERRED: the painter aims with the vehicle's team and its first zoom level. Settle: notes R12-U-seat B2 (the
// lock law of the CITV painter) and the seat's zoom state reaching the lock.
void ServerVehicles::add_seat_sensors(size_t p_slot, const LevelVehicleKind &p_kind, const core::Transform &p_hull) {
	const uint16_t kind = level_->spawners[p_slot].kind;
	if (kind >= kind_painters_.size() || p_kind.armament == nullptr) {
		return;
	}
	const ServerVehicle &v = vehicles_[p_slot];
	for (const SeatPainterDef &p : kind_painters_[kind]) {
		const sim::vehicles::ArmamentWeapon &weapon = p_kind.armament->weapons[p.weapon];
		const size_t seat = size_t(weapon.seat);
		if (seat >= v.occupants.size() || v.occupants[seat] == net::kNoVehicleOccupant) {
			continue;
		}
		const core::Transform frame = sim::vehicles::weapon_world(*p_kind.armament, v.armament, p_hull, p.weapon);
		sim::weapons::LockAim aim;
		aim.origin = frame.transform_point(weapon.spawn_offset);
		aim.forward = core::vec::normalize_or(frame.forward, sim::Vec3{ 0.0f, 0.0f, 1.0f });
		aim.team = v.team;
		seat_painters_.push_back(sim::weapons::PainterSource{
				sim::weapons::vehicle_sensor_key(uint32_t(p_slot), uint32_t(seat)), p.painter, aim });
	}
	// SOURCE: notes R12-U-seat A1 and R12-U-unlocks D (the commander entry's RadarSweepComponentData sweeps while its
	// occupant sits there; one below no entry, UnlockableFromAllEntries, sweeps while anyone is aboard).
	// INFERRED: the sweep centres on the hull's box and credits that seat's occupant, or the first one aboard.
	// Settle: a note on a vehicle radar sweep's origin and owner.
	for (size_t i = 0; i < p_kind.radar_sweeps.size() && i < sim::weapons::kVehicleSensors; ++i) {
		const LevelRadarSweep &r = p_kind.radar_sweeps[i];
		uint8_t owner = net::kNoVehicleOccupant;
		for (size_t k = 0; k < v.occupants.size() && owner == net::kNoVehicleOccupant; ++k) {
			owner = r.seat < 0 || size_t(r.seat) == k ? v.occupants[k] : owner;
		}
		if (owner == net::kNoVehicleOccupant) {
			continue;
		}
		seat_sweeps_.push_back(
				sim::weapons::SweepSource{ sim::weapons::vehicle_sensor_key(uint32_t(p_slot), uint32_t(i)), r.sweep,
						hull_centre(p_slot), v.team, owner });
	}
}

void ServerVehicles::refresh_obstacles() {
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		if (!vehicles_[i].live || !world_->has_vehicle(sim::VehicleSlot(i))) {
			obstacles_.remove(uint32_t(i));
			continue;
		}
		const core::Status placed = obstacles_.place(
				uint32_t(i), level_->kinds[level_->spawners[i].kind].model, world_->state(sim::VehicleSlot(i)).body);
		if (!placed.ok()) {
			obstacles_.remove(uint32_t(i));
			++stats_.obstacle_failures;
		}
	}
}

WreckCredit wreck_credit(const VehicleCredit &p_killing_hit, const VehicleCredit &p_disabler, uint8_t p_driver) {
	const bool killer = p_killing_hit.player != net::kNoVehicleOccupant;
	const bool disabled = p_disabler.player != net::kNoVehicleOccupant;
	WreckCredit out;
	if (killer && p_killing_hit.player != p_driver) {
		out.credit = p_killing_hit;
	} else if (disabled) {
		// INFERRED: the disabler record's further copied field is its weapon (notes R16-RQ-wreck 3 checker).
		// Settle: a note on that field's use in the kill message.
		out.credit = p_disabler;
	} else {
		out.credit = p_killing_hit;
		out.driver_self_kill = killer;
	}
	return out;
}

// SOURCE: notes R16-RQ-wreck 1 and 2 and its checker (the disabler is written only on the healthy-to-disabled hit and
// emptied on every return to healthy).
// INFERRED: a hit that disables and destroys at once records its disabler before the death check. Settle: a note on
// the order of the disabled and destroyed tests in one hit.
std::optional<WreckCredit> note_wreck_events(VehicleCredit &r_disabler, VehicleCredit &r_destroyed_by, uint8_t p_events,
		const VehicleCredit &p_hit, uint8_t p_driver) {
	namespace ev = sim::vehicles::vehicle_events;
	if ((p_events & (ev::kHealthy | ev::kFullHealth)) != 0) {
		r_disabler = VehicleCredit();
	}
	if ((p_events & ev::kDisabled) != 0) {
		r_disabler = p_hit;
	}
	if ((p_events & ev::kDestroyed) == 0) {
		return std::nullopt;
	}
	const WreckCredit out = wreck_credit(p_hit, r_disabler, p_driver);
	r_destroyed_by = out.credit;
	return out;
}

// SOURCE: notes R3-G3 G (upside-down damage is the driver's) and R16-RQ-wreck 3 and its checker (water,
// abandonment and the disabled decay are hits with no player).
// INFERRED: a tick's events carry its last hit's record, the decay after the upside-down hit.
// Settle: a note on which hit's record a tick's health events carry.
VehicleCredit health_tick_hit(uint8_t p_events, float p_decay_damage, uint8_t p_driver) {
	const bool rolled = (p_events & sim::vehicles::vehicle_events::kUpsideDownHit) != 0 && !(p_decay_damage > 0.0f);
	return rolled ? VehicleCredit{ p_driver, sim::weapons::kNoWeapon } : VehicleCredit();
}

// SOURCE: notes R3-G3 I 1 and R16-RQ-wreck 4 (every occupant dies at once, credited to C; with F only the driver's
// death is credited, to himself).
// STAND-IN: no throw of 0.3 x the Explosion's BlastImpulse and no exit for a remote-control seat (both in I 1).
// Settle: building the note's throw and remote-seat rule.
void ServerVehicles::kill_crew(size_t p_vehicle, const WreckCredit &p_credit, sim::weapons::SimTime p_time,
		std::vector<sim::weapons::DamageEvent> &r_damage) {
	const uint8_t driver = vehicles_[p_vehicle].occupants[0];
	for (const uint8_t o : vehicles_[p_vehicle].occupants) {
		if (o == net::kNoVehicleOccupant) {
			continue;
		}
		const bool credited =
				p_credit.credit.player != net::kNoVehicleOccupant && (!p_credit.driver_self_kill || o == driver);
		sim::weapons::DamageEvent e;
		e.time = p_time;
		e.attacker_slot = credited ? p_credit.credit.player : net::kNoKiller;
		e.target = o;
		e.def = credited ? p_credit.credit.def : sim::weapons::kNoWeapon;
		e.kind = sim::weapons::DamageKind::Direct;
		e.base = sim::weapons::kMaxDamage;
		e.amount = sim::weapons::kMaxDamage;
		r_damage.push_back(e);
		++stats_.occupant_kills;
	}
}

void ServerVehicles::explode(size_t p_vehicle, sim::Tick p_tick) {
	ServerVehicle &v = vehicles_[p_vehicle];
	const uint16_t kind = level_->spawners[p_vehicle].kind;
	if (kind < kind_explosion_.size() && kind_explosion_[kind]) {
		// SOURCE: notes R16-RQ-wreck 5 and its checker (the record chosen on the killing hit, at the box centre).
		// STAND-IN: no offset along up from the generic detonate. Settle: a note on that untraced scalar.
		wrecks_.push_back(WreckBlast{ p_vehicle, v.destroyed_by, p_tick, hull_centre(p_vehicle) });
	}
	if (level_->spawners[p_vehicle].logic_node != core::gameplay::kNoLogicIndex) {
		destroyed_spawners_.push_back(level_->spawners[p_vehicle].logic_node);
	}
	// SOURCE: notes R23-VG-parts D2 and its checker C31: at the destroyed-event expiry the explosion spawns and the
	// original hull is removed; the wreck is a server banger with its own banger lifetime and dynamic body.
	const sim::VehicleState before = world_->state(sim::VehicleSlot(p_vehicle));
	v.wreck = before;
	v.wreck_on_wire = true;
	v.exploded = p_tick;
	const core::gameplay::VehicleDamageVisualsDef &visuals = level_->kinds[kind].damage_visuals;
	const core::gameplay::VehicleWreckDef *wreck = visuals.wreck ? &*visuals.wreck : nullptr;
	const float lifetime = wreck != nullptr
			? core::gameplay::effective_wreck_lifetime(*wreck, level_->spawners[p_vehicle].wreck_duration)
			: 0.0f;
	v.wreck_until = p_tick + (wreck != nullptr && lifetime > 0.0f
					? std::max<sim::Tick>(1, sim::seconds_to_ticks(lifetime))
					: kWreckWireTicks);
	v.wreck_body = false;
	if (wreck != nullptr && wreck_world_ != nullptr) {
		const core::gameplay::VehicleWreckBodyDef *dynamic = nullptr;
		for (const core::gameplay::VehicleWreckBodyDef &b : wreck->bodies) {
			if (b.body_type == "RBTypeCollision") {
				dynamic = &b;
			}
		}
		sim::WreckSpawn spawn;
		spawn.origin = before.body.origin;
		spawn.rotation = before.body.rotation;
		spawn.box_centre = level_->kinds[kind].box.centre;
		spawn.half_extents = level_->kinds[kind].box.half;
		spawn.center_of_mass = level_->kinds[kind].model->center_of_mass;
		spawn.linear_velocity = before.body.linear_velocity;
		spawn.angular_velocity = before.body.angular_velocity;
		spawn.mass = dynamic != nullptr ? dynamic->mass : level_->kinds[kind].model->mass;
		spawn.friction = dynamic != nullptr ? dynamic->friction : level_->kinds[kind].model->friction;
		spawn.restitution =
				dynamic != nullptr ? dynamic->restitution : level_->kinds[kind].model->restitution;
		spawn.angular_damping = dynamic != nullptr && dynamic->angular_damping > 0.0f ? dynamic->angular_damping : 0.0f;
		v.wreck_body = wreck_world_->add(uint32_t(p_vehicle), spawn).ok();
	}
	if (!world_->remove_vehicle(sim::VehicleSlot(p_vehicle)).ok()) {
		++stats_.remove_failures;
	}
	v.live = false;
	v.counting = false;
	v.command = sim::VehicleCommand();
	v.occupants.fill(net::kNoVehicleOccupant);
	v.seat_commands = {};
	gunnery_.spawned(p_vehicle);
	++stats_.exploded;
	if (stats_.live > 0) {
		--stats_.live;
	}
}

void ServerVehicles::step_health(sim::Tick p_tick, std::span<const sim::Vec3> p_soldiers) {
	if (!on()) {
		return;
	}
	// SOURCE: notes R16-RQ-roadkill 3a and its checker (the exit grace counts down by dt every update, floored at 0).
	// INFERRED: it is set on every seat exit and counts down after the motor steps. Settle: a note on its trigger.
	for (float &grace : exit_grace_) {
		grace = std::max(grace - sim::kTickSeconds, 0.0f);
	}
	// SOURCE: notes R23-VG-parts D1/D2 and its checker C29/C31: a wreck stays until its banger lifetime expires.
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		ServerVehicle &v = vehicles_[i];
		if (!v.live && v.wreck_on_wire && p_tick >= v.wreck_until) {
			if (wreck_world_ != nullptr) {
				wreck_world_->remove(uint32_t(i));
			}
			v.wreck_on_wire = false;
			v.wreck_body = false;
		}
	}
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		ServerVehicle &v = vehicles_[i];
		if (!v.live) {
			continue;
		}
		const LevelVehicleSpawner &spawner = level_->spawners[i];
		const LevelVehicleKind &kind = level_->kinds[spawner.kind];
		const sim::VehicleState s = world_->state(sim::VehicleSlot(i));
		sim::vehicles::VehicleTickInput in;
		in.dt = sim::kTickSeconds;
		in.up_y = sim::vehicles::hull_up_y(s.body.rotation);
		in.abandon_applies = spawner.apply_damage_to_abandoned;
		in.time_until_abandoned = spawner.time_until_abandoned;
		in.time_until_abandoned_is_destroyed = spawner.time_until_abandoned_is_destroyed;
		// SOURCE: notes R3-G3 H (abandoned: no occupant, no soldier within KeepAliveRadius, farther than RespawnRange).
		// INFERRED: RespawnRange always applies and a soldier of any team counts. Settle: the note's unidentified flags.
		const sim::Vec3 &home = spawner.placement.position;
		const float hx = s.body.origin[0] - home[0], hy = s.body.origin[1] - home[1], hz = s.body.origin[2] - home[2];
		bool kept = hx * hx + hy * hy + hz * hz <= spawner.respawn_range * spawner.respawn_range ||
				std::any_of(
						v.occupants.begin(), v.occupants.end(), [](uint8_t o) { return o != net::kNoVehicleOccupant; });
		const float keep = spawner.keep_alive_radius * spawner.keep_alive_radius;
		for (size_t k = 0; k < p_soldiers.size() && !kept; ++k) {
			const float dx = p_soldiers[k][0] - s.body.com_position[0];
			const float dy = p_soldiers[k][1] - s.body.com_position[1];
			const float dz = p_soldiers[k][2] - s.body.com_position[2];
			kept = dx * dx + dy * dy + dz * dz <= keep;
		}
		in.abandoned = !kept;
		in.water_check = water_ != nullptr && p_tick % sim::vehicles::kWaterCheckTicks == 0;
		if (in.water_check) {
			const sim::Vec3 centre = hull_centre(i);
			const std::optional<float> surface = water_->height(centre[0], centre[2]);
			in.below_water = surface && centre[1] + in.up_y * kind.damage.water_damage_offset < *surface;
		}
		const sim::vehicles::VehicleTickOutcome o = sim::vehicles::step_vehicle_health(kind.damage, v.health, in);
		const std::optional<WreckCredit> wrecked =
				note_health_events(v, o.events, health_tick_hit(o.events, o.decay_damage, v.occupants[0]));
		stats_.water_hits += o.water_damage > 0.0f ? 1u : 0u;
		if (o.throw_out) {
			++stats_.water_throw_outs;
			for (const uint8_t occupant : v.occupants) {
				if (occupant != net::kNoVehicleOccupant) {
					thrown_out_.push_back(occupant);
				}
			}
		}
		if (wrecked) {
			kill_crew(i, *wrecked, sim::weapons::tick_start(p_tick), crew_kills_);
		}
		if ((o.events & sim::vehicles::vehicle_events::kExploded) != 0) {
			explode(i, p_tick);
		}
	}
	refresh_targets();
}

std::vector<uint8_t> ServerVehicles::take_thrown_out() {
	std::vector<uint8_t> out;
	out.swap(thrown_out_);
	return out;
}

void ServerVehicles::strike(const VehicleStrike &p_strike, Gunplay &r_gunplay) {
	const sim::weapons::DamageEvent &e = p_strike.event;
	const size_t index = vehicle_of_target(e.target);
	if (index >= vehicles_.size() || !vehicles_[index].live) {
		return;
	}
	ServerVehicle &v = vehicles_[index];
	const LevelVehicleKind &kind = level_->kinds[level_->spawners[index].kind];
	const core::Transform h = hull(index);
	sim::vehicles::VehicleHit hit;
	hit.damage = p_strike.amount;
	if (p_strike.located) {
		const sim::vehicles::HullHit at =
				sim::vehicles::hull_hit(kind.box, sim::vehicles::to_hull(h, p_strike.position),
						p_strike.directional ? sim::vehicles::to_hull_direction(h, p_strike.direction) : sim::Vec3{});
		hit.zone = at.zone;
		hit.impact_degrees = at.impact_degrees;
		hit.zone_angle = at.zone_angle;
		hit.zone_degrees = at.zone_degrees;
	}
	const uint8_t attacker = uint8_t(std::min<uint32_t>(e.attacker_slot, 255u));
	sim::vehicles::DamageParties parties;
	parties.vehicle_team = v.team;
	parties.attacker_is_player = e.attacker_slot < net::kMaxSlots;
	parties.attacker_team = parties.attacker_is_player ? r_gunplay.team(attacker) : uint8_t(0);
	parties.attacker_is_occupant = parties.attacker_is_player &&
			std::find(v.occupants.begin(), v.occupants.end(), attacker) != v.occupants.end();
	// INFERRED: a bot occupant counts as the human occupant notes R-G3 4 name. Settle: a note on how BF3 tells a human
	// occupant.
	parties.human_occupant =
			std::any_of(v.occupants.begin(), v.occupants.end(), [](uint8_t o) { return o != net::kNoVehicleOccupant; });
	parties.friendly_fire = r_gunplay.config().friendly_fire;
	hit.modifier = sim::vehicles::damage_modifier(kind.damage.armor_multiplier, parties);
	// SOURCE: notes R3-G3 E (a repair tool hit on a vehicle of team 0 or the shooter's is -StartDamage, no modifiers).
	const float repair = p_strike.soldier_weapon ? soldier_source_.repair(e.def) : 0.0f;
	if (repair > 0.0f && parties.attacker_is_player && (v.team == 0 || v.team == parties.attacker_team)) {
		hit.damage = -repair;
		hit.modifiers = false;
		++stats_.repairs;
	}
	const sim::vehicles::VehicleDamageOutcome o = sim::vehicles::apply_vehicle_damage(kind.damage, v.health, hit);
	if (!o.applied) {
		return;
	}
	++stats_.hits;
	stats_.absorbed += o.absorbed ? 1u : 0u;
	const VehicleCredit credit = parties.attacker_is_player
			? VehicleCredit{ attacker, p_strike.soldier_weapon ? e.def : sim::weapons::kNoWeapon }
			: VehicleCredit();
	if (const std::optional<WreckCredit> wrecked = note_health_events(v, o.events, credit)) {
		kill_crew(index, *wrecked, e.time, crew_kills_);
	}
}

std::optional<WreckCredit> ServerVehicles::note_health_events(
		ServerVehicle &r_vehicle, uint8_t p_events, const VehicleCredit &p_hit) {
	stats_.disabled += (p_events & sim::vehicles::vehicle_events::kDisabled) != 0 ? 1u : 0u;
	stats_.destroyed += (p_events & sim::vehicles::vehicle_events::kDestroyed) != 0 ? 1u : 0u;
	return note_wreck_events(r_vehicle.disabler, r_vehicle.destroyed_by, p_events, p_hit, r_vehicle.occupants[0]);
}

void ServerVehicles::gather(std::span<const sim::weapons::DamageEvent> p_events, const VehicleDamageSource &p_source,
		const sim::weapons::ProjectileStepOutput &p_out, bool p_soldier_weapon) {
	for (const sim::weapons::DamageEvent &e : p_events) {
		const size_t index = vehicle_of_target(e.target);
		if (index >= vehicles_.size() || !vehicles_[index].live) {
			continue;
		}
		VehicleStrike s;
		s.event = e;
		s.soldier_weapon = p_soldier_weapon;
		s.amount = !p_soldier_weapon && e.shot_index >= kWreckShotIndexBase ? wreck_amount(e, hull_property(index))
																			: p_source.amount(e, hull_property(index));
		locate_strike(s, p_out, hull_centre(index));
		stats_.unlocated += s.located ? 0u : 1u;
		strikes_.push_back(s);
	}
}

void ServerVehicles::run_over(sim::Tick p_tick, size_t p_slot, std::span<const sim::ObstacleContact> p_contacts,
		const sim::SoldierState &p_soldier, const sim::MotorParams &p_motor) {
	if (!on() || seated(p_slot) || materials_ == nullptr) {
		return;
	}
	const bool grace = p_slot < exit_grace_.size() && exit_grace_[p_slot] > 0.0f;
	sim::vehicles::SoldierCollisionCurves curves;
	// SOURCE: notes R16-RQ-roadkill 2 (the curves apply to a soldier that is not AnimationControlled).
	// STAND-IN: a landing on a hull also runs the motor's landing damage. Settle: one soldier collision handler.
	if (p_soldier.mode != sim::MoveMode::AnimationControlled) {
		curves.vertical = &p_motor.fall_damage_vertical;
		curves.horizontal = &p_motor.fall_damage_horizontal;
	}
	const sim::vehicles::RunOverTotal total = sim::vehicles::run_over_total(
			p_contacts, curves, grace, [&](uint32_t p_hull) -> std::optional<sim::vehicles::RunOverHull> {
				if (p_hull >= vehicles_.size() || !vehicles_[p_hull].live) {
					return std::nullopt;
				}
				// INFERRED: the run-over relation is the hull's MaterialPair against the soldier's
				// body zone property. Settle: a note naming R2-A5 C4's pair.
				const core::gameplay::DamageRelation relation = materials_->relation(
						hull_property(p_hull), materials_->zone_property(sim::weapons::HitZone::Body));
				if (!relation.present) {
					return std::nullopt;
				}
				return sim::vehicles::RunOverHull{ level_->kinds[level_->spawners[p_hull].kind].run_over,
					relation.collision_multiplier, relation.collision_threshold };
			});
	if (!(total.damage > 0.0f) || !total.heaviest) {
		return;
	}
	const float amount = total.damage;
	const uint8_t driver = vehicles_[*total.heaviest].occupants[0];
	sim::weapons::DamageEvent e;
	e.time = sim::weapons::tick_start(p_tick);
	// SOURCE: notes R16-RQ-roadkill credit (the player in the vehicle's first entry).
	// STAND-IN: with that seat empty the soldier is credited, not the reference the vehicle keeps. Settle: a note on
	// which player that kept reference holds.
	e.attacker_slot = driver != net::kNoVehicleOccupant ? driver : uint32_t(p_slot);
	e.target = uint32_t(p_slot);
	e.kind = sim::weapons::DamageKind::Direct;
	e.base = amount;
	e.amount = amount;
	run_overs_.push_back(e);
	++stats_.run_overs;
}

void ServerVehicles::take_hits(Gunplay &r_gunplay, std::vector<sim::weapons::DamageEvent> &r_damage) {
	if (!on()) {
		return;
	}
	strikes_.clear();
	gather(gunnery_.vehicle_damage(), gunnery_source_, gunnery_.step_output(), false);
	taken_.clear();
	r_gunplay.take_damage_if(
			[](const sim::weapons::DamageEvent &e) { return e.target >= sim::vehicles::kVehicleTargetIdBase; }, taken_);
	gather(taken_, soldier_source_, r_gunplay.step_output(), true);
	push(gunnery_.step_output(), gunnery_.table());
	push(r_gunplay.step_output(), &r_gunplay.table());
	const auto hidden = [&](const sim::weapons::DamageEvent &e) {
		return e.target < net::kMaxSlots && hidden_crew(e.target);
	};
	taken_.clear();
	r_gunplay.take_damage_if(hidden, taken_);
	const size_t before = r_damage.size();
	std::erase_if(r_damage, hidden);
	stats_.hidden_crew_dropped += taken_.size() + (before - r_damage.size());
	std::sort(strikes_.begin(), strikes_.end(), strike_before);
	for (const VehicleStrike &s : strikes_) {
		strike(s, r_gunplay);
	}
	const bool friendly_fire = r_gunplay.config().friendly_fire;
	// WHY: with friendly fire off a teammate's credit would drop the crew kill as team damage, so each occupant is its
	// own killer instead.
	for (sim::weapons::DamageEvent &e : crew_kills_) {
		const uint8_t attacker = uint8_t(std::min<uint32_t>(e.attacker_slot, 255u));
		const uint8_t team = r_gunplay.team(attacker);
		if (!friendly_fire && e.attacker_slot != e.target && team != 0 && team == r_gunplay.team(uint8_t(e.target))) {
			e.attacker_slot = e.target;
			e.def = sim::weapons::kNoWeapon;
		}
	}
	r_damage.insert(r_damage.end(), crew_kills_.begin(), crew_kills_.end());
	crew_kills_.clear();
	r_damage.insert(r_damage.end(), run_overs_.begin(), run_overs_.end());
	run_overs_.clear();
}

void ServerVehicles::push(const sim::weapons::ProjectileStepOutput &p_out, const sim::weapons::WeaponTable *p_table) {
	if (p_table == nullptr) {
		return;
	}
	for (const sim::weapons::DetonationEvent &d : p_out.detonations) {
		if (d.def >= p_table->defs.size()) {
			continue;
		}
		const sim::weapons::ProjectileSimDef &p = p_table->def(d.def, d.variant).projectile;
		const sim::weapons::ExplosionSimDef &x = d.dud ? p.dud : p.explosion;
		if (!x.present) {
			continue;
		}
		for (size_t i = 0; i < vehicles_.size(); ++i) {
			if (!vehicles_[i].live) {
				continue;
			}
			const core::Transform h = hull(i);
			const sim::vehicles::HullBox &box = level_->kinds[level_->spawners[i].kind].box;
			sim::weapons::ImpulseBox b;
			b.centre = h.transform_point(box.centre);
			b.axes = h.axes();
			b.half = box.half;
			if (core::vec::length(core::vec::sub(b.centre, d.position)) > x.gather_radius()) {
				continue;
			}
			// INFERRED: R-G4 2's body reference point is the hull-box centre (the note does not name it). Settle: a note
			// on the impulse reference point.
			const sim::Vec3 impulse = sim::weapons::explosion_impulse(x, d.position, b.centre, b);
			if (world_->add_impulse(sim::VehicleSlot(i), impulse).ok()) {
				++stats_.pushes;
			}
		}
	}
}

core::Transform ServerVehicles::hull(size_t p_vehicle) const {
	const sim::VehicleState s = world_->state(sim::VehicleSlot(p_vehicle));
	return sim::vehicles::hull_transform(s.body.rotation, s.body.origin);
}

std::optional<float> ServerVehicles::health(size_t p_vehicle) const {
	if (level_ == nullptr || p_vehicle >= vehicles_.size() || !vehicles_[p_vehicle].live) {
		return std::nullopt;
	}
	const LevelVehicleKind &kind = level_->kinds[level_->spawners[p_vehicle].kind];
	return sim::vehicles::vehicle_health(kind.damage, vehicles_[p_vehicle].health);
}

void ServerVehicles::resolve_weapons(sim::Tick p_tick, const sim::CollisionWorld &p_world,
		const sim::weapons::HitTargetProvider &p_targets, std::vector<sim::weapons::DamageEvent> &r_damage) {
	const sim::vehicles::JoinedTargets joined(p_targets, targets_);
	gunnery_.step(p_tick, p_world, joined, r_damage);
	for (const WreckBlast &w : wrecks_) {
		const uint16_t kind = level_->spawners[w.vehicle].kind;
		sim::weapons::DetonationEvent source;
		source.player_slot = net::kNoVehicleOccupant;
		source.shot_index = kWreckShotIndexBase + uint32_t(w.vehicle);
		source.time = sim::weapons::tick_start(w.tick);
		source.position = w.at;
		source.normal = sim::Vec3{ 0.0f, 1.0f, 0.0f };
		const VehicleBlastHits hits =
				gunnery_.explode(*kind_explosion_[kind], source, w.credit.player, p_world, joined, r_damage);
		stats_.wreck_blasts += hits.ran ? 1u : 0u;
		stats_.wreck_blast_soldier_hits += hits.soldiers;
		stats_.wreck_blast_vehicle_hits += hits.vehicles;
	}
	wrecks_.clear();
}

float ServerVehicles::wreck_amount(const sim::weapons::DamageEvent &p_event, uint8_t p_hull_property) const {
	const size_t vehicle = p_event.shot_index - kWreckShotIndexBase;
	if (vehicle >= level_->spawners.size()) {
		return p_event.base;
	}
	return wreck_blast_amount(
			materials_.get(), kind_blast_property_[level_->spawners[vehicle].kind], p_hull_property, p_event.base);
}

float wreck_blast_amount(const sim::weapons::SurfaceMaterialTable *p_materials, std::optional<uint8_t> p_blast_property,
		uint8_t p_hull_property, float p_base) {
	if (p_materials == nullptr || !p_blast_property) {
		return p_base;
	}
	const core::gameplay::DamageRelation rel = p_materials->relation(*p_blast_property, p_hull_property);
	return rel.present
			? sim::vehicles::material_relation_damage(p_base, rel.protection_multiplier, rel.protection_threshold)
			: p_base;
}

core::Status ServerVehicles::step(sim::Tick p_tick, uint64_t p_weapon_seed, const std::function<bool(uint8_t)> &p_bot) {
	if (!on()) {
		return core::Status::success();
	}
	std::vector<sim::VehicleSlot> slots;
	std::vector<sim::VehicleCommand> commands;
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		if (vehicles_[i].live) {
			ServerVehicle &v = vehicles_[i];
			for (size_t k = 0; k < v.seen.size(); ++k) {
				if (v.seen[k] == v.occupants[k]) {
					continue;
				}
				// INFERRED: a seat is the object its player left; a death, disconnect or seat switch is a leave
				// and the bot flag is read on entry. Settle: the BF2 engine's calls of setPlayerExitedVehicle.
				if (v.seen[k] != net::kNoVehicleOccupant && !v.seen_bot[k]) {
					v.player_left[k] = p_tick;
				}
				v.seen[k] = v.occupants[k];
				v.seen_bot[k] = v.occupants[k] != net::kNoVehicleOccupant && p_bot(v.occupants[k]);
			}
			slots.push_back(sim::VehicleSlot(i));
			const sim::vehicles::VehicleCondition condition = vehicles_[i].health.condition;
			commands.push_back(condition == sim::vehicles::VehicleCondition::Destroyed ? sim::VehicleCommand()
							: condition == sim::vehicles::VehicleCondition::Disabled
							? disabled_command(
									  vehicles_[i].command, level_->kinds[level_->spawners[i].kind].disabled_input)
							: vehicles_[i].command);
		}
	}
	if (slots.empty()) {
		if (wreck_world_ != nullptr) {
			const core::Status ws = wreck_world_->step();
			if (!ws.ok()) {
				++stats_.step_failures;
				return ws;
			}
		}
		return core::Status::success();
	}
	const core::Status s = world_->step(slots, commands);
	if (!s.ok()) {
		++stats_.step_failures;
		return s;
	}
	if (wreck_world_ != nullptr) {
		const core::Status ws = wreck_world_->step();
		if (!ws.ok()) {
			++stats_.step_failures;
			return ws;
		}
	}
	seat_painters_.clear();
	seat_sweeps_.clear();
	for (const sim::VehicleSlot slot : slots) {
		ServerVehicle &v = vehicles_[slot];
		const LevelVehicleKind &kind = level_->kinds[level_->spawners[slot].kind];
		if (kind.armament == nullptr || v.health.condition == sim::vehicles::VehicleCondition::Destroyed) {
			continue;
		}
		const core::Transform h = hull(slot);
		if (p_tick % sim::vehicles::kTurretTickDivisor == 0) {
			std::array<sim::vehicles::SeatAim, net::kMaxVehicleSeats> aims{};
			for (size_t k = 0; k < aims.size(); ++k) {
				aims[k].active = v.occupants[k] != net::kNoVehicleOccupant;
				aims[k].direction = sim::weapons::aim_direction(v.seat_commands[k].yaw, v.seat_commands[k].pitch, {});
			}
			sim::vehicles::step_armament(*kind.armament, v.armament, h, aims);
		}
		add_seat_sensors(slot, kind, h);
		gunnery_.fire(p_tick, slot, kind, v.armament, h, v.occupants, v.seat_commands, p_weapon_seed);
	}
	now_ = p_tick;
	// SOURCE: notes R2-G5 C and its checker (the smoke deploy starts the jam timer at SmokeJammingData.JammingTime
	// and stores the deploy position, when EnableSmokeJamming is set).
	for (const auto &[vehicle, weapon] : gunnery_.take_countermeasures()) {
		const LevelVehicleKind &kind = level_->kinds[level_->spawners[vehicle].kind];
		if (kind.armament == nullptr || weapon >= kind.armament->weapons.size()) {
			continue;
		}
		const size_t source = kind.armament->weapons[weapon].source;
		if (source < kind.weapons.size() && kind.weapons[source].smoke_jamming.enabled) {
			ServerVehicle &v = vehicles_[vehicle];
			v.jamming = kind.weapons[source].smoke_jamming;
			v.jam_start = p_tick;
			v.jam_at = hull(vehicle).trans;
			++stats_.smoke_jams;
		}
	}
	return s;
}

// SOURCE: notes R2-G5 C and its checker (while the timer runs the radius shrinks from MaxRadius to MinRadius; with
// ReportJammedBasedOnStartPosition the vehicle is jammed only within it of the deploy position, else always).
bool ServerVehicles::jammed(size_t p_vehicle) const {
	if (p_vehicle >= vehicles_.size() || !vehicles_[p_vehicle].live || !vehicles_[p_vehicle].jamming.enabled) {
		return false;
	}
	const ServerVehicle &v = vehicles_[p_vehicle];
	const float left = v.jamming.jamming_time - float(now_ - v.jam_start) * sim::kTickSeconds;
	if (!(left > 0.0f) || !(v.jamming.jamming_time > 0.0f)) {
		return false;
	}
	if (!v.jamming.report_on_start_position) {
		return true;
	}
	const float r =
			left / v.jamming.jamming_time * (v.jamming.max_radius - v.jamming.min_radius) + v.jamming.min_radius;
	const sim::Vec3 d = core::vec::sub(hull(p_vehicle).trans, v.jam_at);
	return core::vec::dot(d, d) <= r * r;
}

std::optional<net::OwnSeatWeapon> ServerVehicles::own_seat_weapon(size_t p_slot) const {
	const std::optional<VehicleSeat> seat = seat_of(p_slot);
	if (!seat || level_ == nullptr || seat->vehicle >= level_->spawners.size()) {
		return std::nullopt;
	}
	const LevelVehicleKind &kind = level_->kinds[level_->spawners[seat->vehicle].kind];
	return gunnery_.seat_weapon(seat->vehicle, kind, seat->seat, uint8_t(p_slot));
}

std::optional<sim::Vec3> ServerVehicles::seat_position(size_t p_slot) const {
	const std::optional<VehicleSeat> seat = seat_of(p_slot);
	if (!seat) {
		return std::nullopt;
	}
	const sim::VehicleState s = world_->state(sim::VehicleSlot(seat->vehicle));
	const LevelVehicleKind &kind = level_->kinds[level_->spawners[seat->vehicle].kind];
	return vehicle_seat_point(kind, seat->seat, s.body.rotation, s.body.origin);
}

std::optional<sim::Vec3> ServerVehicles::capture_point(size_t p_slot) const {
	const std::optional<VehicleSeat> seat = seat_of(p_slot);
	if (!seat) {
		return std::nullopt;
	}
	const sim::VehicleState s = world_->state(sim::VehicleSlot(seat->vehicle));
	return vehicle_capture_point(s.body.origin, level_->kinds[level_->spawners[seat->vehicle].kind].box);
}

std::optional<sim::Vec3> ServerVehicles::exit_position(size_t p_slot, const sim::SoldierMotor &p_motor) const {
	const std::optional<VehicleSeat> seat = seat_of(p_slot);
	if (!seat) {
		return std::nullopt;
	}
	const sim::VehicleState s = world_->state(sim::VehicleSlot(seat->vehicle));
	const LevelVehicleKind &kind = level_->kinds[level_->spawners[seat->vehicle].kind];
	const std::vector<core::Vec3> order = vehicle_exit_order(kind, seat->seat);
	if (order.empty()) {
		return seat_position(p_slot);
	}
	const auto world_point = [&](const core::Vec3 &p_local) {
		const sim::Vec3 offset = rotate(s.body.rotation, p_local);
		return sim::Vec3{ s.body.origin[0] + offset[0], s.body.origin[1] + offset[1], s.body.origin[2] + offset[2] };
	};
	const sim::MotorParams &params = p_motor.params();
	const float pad = params.tuning.character_padding;
	const float height = params.poses[size_t(sim::Pose::Stand)].height;
	for (const core::Vec3 &local : order) {
		const sim::Vec3 at = world_point(local);
		if (p_motor.fits_standing(at) && !obstacles_.overlaps_capsule(at, params.radius + pad, height + 2.0f * pad)) {
			return at;
		}
	}
	// INFERRED: with no exit point clear of the level and the hulls he is put out at the nearest, as the notes give
	// no exit rule. Settle: a note on BF3's exit point choice.
	return world_point(order.front());
}

uint16_t wire_health(const sim::vehicles::VehicleDamageRule &p_rule, const sim::vehicles::VehicleHealth &p_health) {
	const float full = sim::vehicles::full_vehicle_health(p_rule);
	if (!(full > 0.0f)) {
		return net::kVehicleHealthFull;
	}
	const float ratio = std::clamp(sim::vehicles::vehicle_health(p_rule, p_health) / full, 0.0f, 1.0f);
	return uint16_t(std::ceil(ratio * float(net::kVehicleHealthFull)));
}

sim::VehicleCommand disabled_command(
		const sim::VehicleCommand &p_command, std::span<const core::gameplay::VehicleInputModifierDef> p_modifiers) {
	const auto scaled = [&](std::string_view p_action, float p_axis, float p_full) {
		return std::lround(core::gameplay::apply_input_modifiers(p_modifiers, p_action, p_axis / p_full) * p_full);
	};
	sim::VehicleCommand c = p_command;
	// INFERRED: EIAThrottle scales the forward pedal, EIABrake the back pedal and the brake, EIAYaw the steer.
	// Settle: a note on how the disabled input modifiers reach the vehicle's pedals.
	const float throttle = float(std::max<int>(p_command.throttle, -127));
	c.throttle =
			int8_t(throttle >= 0.0f ? scaled("EIAThrottle", throttle, 127.0f) : -scaled("EIABrake", -throttle, 127.0f));
	c.brake = uint8_t(std::clamp<long>(scaled("EIABrake", float(p_command.brake), 255.0f), 0, 255));
	c.steer = int8_t(scaled("EIAYaw", float(std::max<int>(p_command.steer, -127)), 127.0f));
	// SOURCE: notes R9-G1-boost F and R3-G2-turret-input (a digital level holds only at exactly 1, so the disabled
	// tank's EIASprint Scale 0 clears the boost).
	if ((c.buttons & sim::vehicle_buttons::kBoost) != 0 &&
			core::gameplay::apply_input_modifiers(p_modifiers, "EIASprint", 1.0f) != 1.0f) {
		c.buttons &= uint8_t(~sim::vehicle_buttons::kBoost);
	}
	return c;
}

// SOURCE: notes R3-G3 C (burning runs while disabled with DecayRate > 0, after DecayDelay).
bool vehicle_burning(const sim::vehicles::VehicleDamageRule &p_rule, const sim::vehicles::VehicleHealth &p_health) {
	return p_health.condition == sim::vehicles::VehicleCondition::Disabled && p_rule.decay_rate > 0.0f &&
			p_health.decay_timer >= p_rule.decay_delay;
}

net::VehicleWire ServerVehicles::wire_of(size_t p_vehicle, const sim::VehicleState &p_state) const {
	const ServerVehicle &v = vehicles_[p_vehicle];
	const LevelVehicleKind &kind = level_->kinds[level_->spawners[p_vehicle].kind];
	net::VehicleWire w;
	w.spawner = uint16_t(p_vehicle);
	w.generation = v.generation;
	w.team = v.team;
	w.seat_count = kind.seats;
	w.occupants = v.occupants;
	w.state = p_state;
	if (kind.armament != nullptr) {
		w.turret_count = uint8_t(std::min(
				{ kind.armament->turrets.size(), net::kMaxVehicleTurrets, sim::vehicles::kMaxArmamentTurrets }));
		for (size_t k = 0; k < w.turret_count; ++k) {
			w.turret_angles[k] = v.armament.bodies[k].angle;
		}
	}
	w.health = wire_health(kind.damage, v.health);
	w.condition = uint8_t(v.health.condition);
	w.burning = vehicle_burning(kind.damage, v.health);
	w.exploded = v.health.exploded;
	w.lock_warning = v.lock_warning;
	return w;
}

// SOURCE: notes R16-GD-lock B checker (each update a locking weapon raises OnLockingWarning or OnLockedWarning on its
// target) and R22-SS-drivers2 Rule 4c (the target warning component's PlayerType selects the event's player).
// INFERRED: the event player is held beside the target vehicle's wire state; the client warning sound gate stays the
// local occupant of the target vehicle. Settle: how the retail event player is consumed beyond the sender.
void ServerVehicles::set_lock_warnings(std::span<const LockWarned> p_warnings) {
	for (ServerVehicle &v : vehicles_) {
		v.lock_warning = 0;
		v.lock_warning_player = net::kNoVehicleOccupant;
	}
	for (const LockWarned &w : p_warnings) {
		if (w.event.target < sim::vehicles::kVehicleTargetIdBase) {
			continue;
		}
		const size_t i = w.event.target - sim::vehicles::kVehicleTargetIdBase;
		if (i >= vehicles_.size() || !vehicles_[i].live || i >= level_->spawners.size() ||
				level_->spawners[i].kind >= level_->kinds.size()) {
			continue;
		}
		const LevelVehicleKind &kind = level_->kinds[level_->spawners[i].kind];
		if (!kind.warning_present) {
			continue;
		}
		vehicles_[i].lock_warning_player =
				select_lock_warning_player(kind.warning_player_type, w.player, vehicles_[i].occupants);
		const uint8_t level = w.event.kind == sim::weapons::LockWarning::Locked
				? 2
				: (w.event.kind == sim::weapons::LockWarning::Locking ? 1 : 0);
		vehicles_[i].lock_warning = std::max(vehicles_[i].lock_warning, level);
	}
}

uint8_t ServerVehicles::lock_warning_player(size_t p_vehicle) const {
	return p_vehicle < vehicles_.size() ? vehicles_[p_vehicle].lock_warning_player : net::kNoVehicleOccupant;
}

// SOURCE: notes M-CQ1 1 and its checker (an occupant is tested at the vehicle's own x and z, y raised by the centre
// height of the vehicle's bounding box).
// INFERRED: that bounding box is the chassis box. Settle: a note on which box the capture test reads.
sim::Vec3 vehicle_capture_point(const sim::Vec3 &p_origin, const sim::vehicles::HullBox &p_box) {
	return { p_origin[0], p_origin[1] + p_box.centre[1], p_origin[2] };
}

void pack_vehicle_wire(std::vector<net::VehicleStates> &r_out, sim::Tick p_tick, net::VehicleWire &&p_wire) {
	if (!r_out.empty() && r_out.back().vehicles.size() < net::kMaxVehiclesPerDatagram) {
		r_out.back().vehicles.push_back(p_wire);
		if (net::vehicle_states_bits(r_out.back()) <= net::kMaxDatagramBytes * 8) {
			return;
		}
		r_out.back().vehicles.pop_back();
	}
	r_out.emplace_back();
	r_out.back().server_tick = p_tick;
	r_out.back().vehicles.push_back(std::move(p_wire));
}

std::vector<net::VehicleStates> ServerVehicles::wire_for(size_t p_slot, const GhostViewer &p_viewer, sim::Tick p_tick) {
	std::vector<net::VehicleStates> out;
	if (!on()) {
		return out;
	}
	if (sent_tick_ != p_tick) {
		sent_tick_ = p_tick;
		sent_states_.assign(vehicles_.size(), sim::VehicleState());
		for (size_t i = 0; i < vehicles_.size(); ++i) {
			if (vehicles_[i].live) {
				sent_states_[i] = world_->state(sim::VehicleSlot(i));
			} else if (vehicles_[i].wreck_on_wire) {
				sent_states_[i] = vehicles_[i].wreck;
				if (vehicles_[i].wreck_body && wreck_world_ != nullptr && wreck_world_->has(uint32_t(i))) {
					const sim::VehicleState dynamic = wreck_world_->state(uint32_t(i));
					sent_states_[i].body = dynamic.body;
					sent_states_[i].tick = dynamic.tick;
				}
			}
		}
	}
	for (size_t i = 0; i < vehicles_.size(); ++i) {
		const ServerVehicle &v = vehicles_[i];
		if (!v.live && !(v.wreck_on_wire && p_tick < v.wreck_until)) {
			continue;
		}
		const sim::VehicleState &s = sent_states_[i];
		VehicleScopeCandidate c;
		c.team = v.team;
		c.position = s.body.com_position;
		c.occupied_by_viewer = std::find(v.occupants.begin(), v.occupants.end(), uint8_t(p_slot)) != v.occupants.end();
		c.resting = s.body.active == 0 && std::all_of(v.occupants.begin(), v.occupants.end(), [](uint8_t o) {
			return o == net::kNoVehicleOccupant;
		});
		c.generation = v.generation;
		if (!v.live || scope_.due(p_slot, p_viewer, i, c)) {
			pack_vehicle_wire(out, p_tick, wire_of(i, s));
		}
	}
	return out;
}

}
