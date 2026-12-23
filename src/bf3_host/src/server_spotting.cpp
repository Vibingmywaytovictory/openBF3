#include "server_spotting.h"

#include "bf3/host/spotter.h"

#include <algorithm>
#include <array>

namespace bf3::host {

namespace sp = sim::spotting;
namespace cm = sim::commo;

namespace {

bool alive_at(std::span<const uint8_t> p_alive, uint8_t p_slot) {
	return p_slot < p_alive.size() && p_alive[p_slot] != 0;
}

}

sim::commo::Supplies soldier_supplies(const Gunplay &p_gunplay, uint8_t p_slot) {
	const sim::weapons::SoldierWeaponsState &w = p_gunplay.weapons(p_slot);
	std::array<uint16_t, sim::weapons::kMaxWeaponSlots> defs{};
	for (size_t i = 0; i < defs.size(); ++i) {
		defs[i] = w.slots[i].def;
	}
	return supplies_of(defs, p_gunplay.level().gadgets);
}

// SOURCE: notes R-E2 B (low ammo: a counted weapon's 100 x (ammo in weapon + reserve) / (capacity x count) is below
// OrderNeedAmmoPercentage).
// INFERRED: the counted weapons are slots 0 and 1, unlimited-ammo weapons skipped. Settle: a note naming the counted ones.
bool soldier_low_ammo(const Gunplay &p_gunplay, uint8_t p_slot, float p_need_percent) {
	const sim::weapons::SoldierWeaponsState &w = p_gunplay.weapons(p_slot);
	const sim::weapons::WeaponTable &table = p_gunplay.table();
	std::vector<cm::WeaponAmmo> ammo;
	for (size_t i = 0; i < 2; ++i) {
		const sim::weapons::WeaponSlotState &s = w.slots[i];
		if (s.def == sim::weapons::kNoWeapon || s.def >= table.defs.size()) {
			continue;
		}
		const sim::weapons::WeaponSimDef &d = table.def(s.def, s.variant);
		if (d.unlimited_ammo) {
			continue;
		}
		ammo.push_back({ float(std::max(s.magazine, 0)), float(std::max(s.reserve, 0)), float(d.magazine_capacity),
				float(d.magazines), true });
	}
	return cm::low_ammo(ammo, p_need_percent);
}

void ServerSpotting::configure(size_t p_slots, const sim::spotting::SpottingDef &p_def) {
	def_ = p_def;
	targets_.assign(p_slots, sp::SpotTarget{});
	low_ammo_.assign(p_slots, 0);
	low_health_.assign(p_slots, 0);
	sent_.assign(p_slots, net::SpotRow{});
	orders_.assign(p_slots, StoredOrder{});
	bots_.assign(p_slots, std::nullopt);
	queued_orders_.clear();
	for (size_t i = 0; i < p_slots; ++i) {
		sent_[i].slot = uint8_t(i);
	}
	low_ammo_timer_ = 0;
}

void ServerSpotting::reset(size_t p_slot) {
	if (p_slot >= targets_.size()) {
		return;
	}
	targets_[p_slot] = sp::SpotTarget{};
	low_ammo_[p_slot] = 0;
	low_health_[p_slot] = 0;
	orders_[p_slot] = StoredOrder{};
	bots_[p_slot].reset();
	for (sp::SpotTarget &t : targets_) {
		if (t.spotter == p_slot) {
			t.spotter = sp::kNoSpotter;
		}
	}
}

void ServerSpotting::spot(uint8_t p_spotter, const net::SpotRequest &p_request, std::span<const uint8_t> p_alive,
		std::span<const uint8_t> p_live) {
	++stats_.spot_requests;
	if (p_request.type != uint8_t(sp::SpotType::Active) && p_request.type != uint8_t(sp::SpotType::Passive)) {
		++stats_.unhandled_spot_types;
		return;
	}
	if (!def_.target_present || !alive_at(p_alive, p_spotter)) {
		stats_.spot_targets_refused += p_request.targets.size() + p_request.vehicles.size();
		return;
	}
	for (const uint8_t t : p_request.targets) {
		if (t >= targets_.size() || t == p_spotter || !alive_at(p_alive, t)) {
			++stats_.spot_targets_refused;
			continue;
		}
		const bool applied = p_request.type == uint8_t(sp::SpotType::Active)
				? sp::apply_active(targets_[t], def_.target, p_spotter)
				: sp::apply_passive(targets_[t], def_.target, p_spotter, false);
		stats_.spots_applied += applied ? 1u : 0u;
	}
	// SOURCE: notes Q11 A and R2-E1 E (a listed vehicle target applies Active or Passive like a soldier target).
	for (const uint16_t v : p_request.vehicles) {
		if (v >= vehicle_targets_.size() || !vehicle_defs_[v] || v >= p_live.size() || p_live[v] == 0) {
			++stats_.spot_targets_refused;
			continue;
		}
		const bool applied = p_request.type == uint8_t(sp::SpotType::Active)
				? sp::apply_active(vehicle_targets_[v], *vehicle_defs_[v], p_spotter)
				: sp::apply_passive(vehicle_targets_[v], *vehicle_defs_[v], p_spotter, false);
		stats_.spots_applied += applied ? 1u : 0u;
	}
}

void ServerSpotting::radar(uint8_t p_target, uint8_t p_spotter, std::span<const uint8_t> p_alive) {
	if (!def_.target_present || p_target >= targets_.size() || !alive_at(p_alive, p_target)) {
		return;
	}
	stats_.radar_spots +=
			sp::apply_radar(targets_[p_target], def_.target, p_spotter, sp::kRadarSweepSpottedTime) ? 1u : 0u;
}

void ServerSpotting::blast(
		const SpotBlast &p_blast, std::span<const SpotReached> p_reached, std::span<const uint8_t> p_alive) {
	if (!def_.target_present || (!p_blast.spotting.unspots && !p_blast.spotting.spots)) {
		return;
	}
	for (const SpotReached &e : p_reached) {
		if (e.slot >= targets_.size() || !alive_at(p_alive, e.slot)) {
			continue;
		}
		const sp::SpotState before = targets_[e.slot].state;
		if (!sp::apply_explosion(
					targets_[e.slot], def_.target, p_blast.spotting, p_blast.shooter, e.team == p_blast.team)) {
			continue;
		}
		stats_.blast_unspots += targets_[e.slot].state == sp::SpotState::Unspottable ? 1u : 0u;
		stats_.blast_spots +=
				targets_[e.slot].state == sp::SpotState::Active && before != sp::SpotState::Active ? 1u : 0u;
	}
}

void ServerSpotting::configure_vehicles(std::vector<std::optional<sp::TargetDef>> p_defs) {
	vehicle_defs_ = std::move(p_defs);
	vehicle_targets_.assign(vehicle_defs_.size(), sp::SpotTarget{});
	vehicle_sent_.assign(vehicle_defs_.size(), net::VehicleSpotRow{});
	for (size_t i = 0; i < vehicle_sent_.size(); ++i) {
		vehicle_sent_[i].vehicle = uint16_t(i);
	}
}

// SOURCE: notes R16-GD-tugs B3 (a swept controllable's spotting target takes the Radar spot as a soldier's does).
void ServerSpotting::radar_vehicle(uint16_t p_vehicle, uint8_t p_spotter, std::span<const uint8_t> p_live) {
	if (p_vehicle >= vehicle_targets_.size() || !vehicle_defs_[p_vehicle] || p_vehicle >= p_live.size() ||
			p_live[p_vehicle] == 0) {
		return;
	}
	stats_.vehicle_radar_spots += sp::apply_radar(vehicle_targets_[p_vehicle], *vehicle_defs_[p_vehicle], p_spotter,
										  sp::kRadarSweepSpottedTime)
			? 1u
			: 0u;
}

// SOURCE: notes R16-GD-smoke B3 and its checker (controllables in the blast's list with a spotting target, vehicles
// too; the shooter's team equal to the vehicle's makes it Unspottable).
void ServerSpotting::blast_vehicle(
		const SpotBlast &p_blast, uint16_t p_vehicle, uint8_t p_team, std::span<const uint8_t> p_live) {
	if (p_vehicle >= vehicle_targets_.size() || !vehicle_defs_[p_vehicle] || p_vehicle >= p_live.size() ||
			p_live[p_vehicle] == 0 || (!p_blast.spotting.unspots && !p_blast.spotting.spots)) {
		return;
	}
	if (sp::apply_explosion(vehicle_targets_[p_vehicle], *vehicle_defs_[p_vehicle], p_blast.spotting, p_blast.shooter,
				p_team == p_blast.team)) {
		stats_.vehicle_blast_unspots += vehicle_targets_[p_vehicle].state == sp::SpotState::Unspottable ? 1u : 0u;
	}
}

void ServerSpotting::step_vehicles(float p_dt, std::span<const uint8_t> p_live) {
	for (size_t i = 0; i < vehicle_targets_.size(); ++i) {
		if (i >= p_live.size() || p_live[i] == 0) {
			vehicle_targets_[i] = sp::SpotTarget{};
			continue;
		}
		sp::step_target(vehicle_targets_[i], p_dt);
	}
}

std::optional<OrderDelivery> ServerSpotting::order(
		uint8_t p_issuer, const net::OrderRequest &p_request, std::span<const uint8_t> p_alive) {
	++stats_.order_requests;
	if (p_request.target == net::kNoOrderTarget || p_request.order == cm::OrderType::None) {
		return std::nullopt;
	}
	if (p_request.target >= orders_.size() || p_request.target == p_issuer || !alive_at(p_alive, p_issuer) ||
			!alive_at(p_alive, p_request.target)) {
		++stats_.orders_refused;
		return std::nullopt;
	}
	StoredOrder &o = orders_[p_request.target];
	o.serial = ++order_serial_;
	o.type = p_request.order;
	o.issuer = p_issuer;
	++stats_.orders_stored;
	return OrderDelivery{ p_request.target, net::OrderNotice{ p_request.order, p_issuer } };
}

void ServerSpotting::step(float p_dt, std::span<const uint8_t> p_alive) {
	for (size_t i = 0; i < targets_.size(); ++i) {
		if (!alive_at(p_alive, uint8_t(i))) {
			targets_[i] = sp::SpotTarget{};
			continue;
		}
		sp::step_target(targets_[i], p_dt);
	}
}

void ServerSpotting::step_bots(double p_clock, float p_dt, std::span<const BotEye> p_bots,
		std::span<const SpotSubject> p_subjects, const sim::CollisionWorld *p_world, std::span<const uint8_t> p_alive) {
	if (!def_.spotter_present) {
		return;
	}
	rows_.resize(targets_.size());
	for (size_t i = 0; i < targets_.size(); ++i) {
		rows_[i] = row(uint8_t(i));
	}
	for (const BotEye &b : p_bots) {
		if (b.slot >= bots_.size() || !alive_at(p_alive, b.slot)) {
			continue;
		}
		std::optional<Spotter> &s = bots_[b.slot];
		if (!s) {
			s.emplace(def_.spotter);
		}
		SpotterInput in;
		in.clock = p_clock;
		in.dt = p_dt;
		in.own_slot = b.slot;
		in.own_team = b.team;
		in.eye = b.eye;
		in.view = b.view;
		in.subjects = p_subjects;
		in.states = rows_;
		in.world = p_world;
		bool sees = false;
		for (const SpotSubject &e : p_subjects) {
			const sp::SpotState state = targets_[e.slot].state;
			if (e.team == 0 || e.team == b.team || state == sp::SpotState::Active ||
					state == sp::SpotState::Unspottable ||
					!sp::in_spot_cone(b.eye, b.view, e.centre, def_.spotter.fov_deg, def_.spotter.distance)) {
				continue;
			}
			const std::vector<sp::RayHit> hits = spot_ray_hits(b.eye, e.centre, p_subjects, b.slot, p_world);
			if (sp::first_enemy_hit(hits, b.team) == std::optional<uint8_t>(e.slot)) {
				sees = true;
				break;
			}
		}
		const bool asked = b.slot < pressed_.size() && pressed_[b.slot] != 0;
		if (asked) {
			pressed_[b.slot] = 0;
			++ai_presses_;
		}
		// STAND-IN: a bot presses spot whenever its ray reaches an un-Active enemy in its cone and the press would be
		// allowed. Settle: a playtest of the bots' spotting.
		in.pressed = (sees || asked) && s->ready(in);
		const SpotterOutput out = s->update(in);
		if (out.spot) {
			spot(b.slot, *out.spot, p_alive);
		}
	}
}

// INFERRED: BF2's enemySpottedByAI spots the object; BF3 spots by the spotter's press (notes Q11 A-B, R-E1 4), so the
// AI's report presses the bot's spot key and its cone and rays pick the target. Settle: the owner's bot playtest.
void ServerSpotting::queue_press(uint8_t p_slot) {
	if (pressed_.size() < targets_.size()) {
		pressed_.resize(targets_.size(), 0);
	}
	if (p_slot < pressed_.size()) {
		pressed_[p_slot] = 1;
		++stats_.presses;
	}
}

void ServerSpotting::queue_order(uint8_t p_slot, const net::OrderRequest &p_request) {
	if (queued_orders_.size() < 4u * targets_.size()) {
		queued_orders_.push_back({ p_slot, p_request });
	}
}

std::vector<std::pair<uint8_t, net::OrderRequest>> ServerSpotting::take_queued_orders() {
	std::vector<std::pair<uint8_t, net::OrderRequest>> out;
	out.swap(queued_orders_);
	return out;
}

void ServerSpotting::set_low_ammo(uint8_t p_slot, bool p_low) {
	if (p_slot < low_ammo_.size()) {
		low_ammo_[p_slot] = p_low ? 1 : 0;
	}
}

void ServerSpotting::set_low_health(uint8_t p_slot, bool p_low) {
	if (p_slot < low_health_.size()) {
		low_health_[p_slot] = p_low ? 1 : 0;
	}
}

bool ServerSpotting::low_ammo_due(float p_dt) {
	low_ammo_timer_ -= p_dt;
	if (low_ammo_timer_ > 0.0f) {
		return false;
	}
	low_ammo_timer_ += sp::kLowAmmoCheckSeconds;
	return true;
}

net::SpotRow ServerSpotting::row(uint8_t p_slot) const {
	const sp::SpotTarget &t = targets_[p_slot];
	return net::SpotRow{ p_slot, t.state, t.state == sp::SpotState::None ? sp::kNoSpotter : t.spotter,
		low_ammo_[p_slot] != 0, low_health_[p_slot] != 0 };
}

std::optional<net::SpotStates> ServerSpotting::take_changes(sim::Tick p_tick) {
	net::SpotStates out;
	out.server_tick = p_tick;
	for (size_t i = 0; i < targets_.size(); ++i) {
		const net::SpotRow now = row(uint8_t(i));
		if (now != sent_[i]) {
			out.rows.push_back(now);
			sent_[i] = now;
		}
	}
	for (size_t i = 0; i < vehicle_targets_.size(); ++i) {
		const net::VehicleSpotRow now = vehicle_row(uint16_t(i));
		if (now != vehicle_sent_[i]) {
			out.vehicles.push_back(now);
			vehicle_sent_[i] = now;
		}
	}
	if (out.rows.empty() && out.vehicles.empty()) {
		return std::nullopt;
	}
	++stats_.state_messages;
	return out;
}

net::SpotStates ServerSpotting::full(sim::Tick p_tick) const {
	net::SpotStates out;
	out.server_tick = p_tick;
	out.full = true;
	for (size_t i = 0; i < targets_.size(); ++i) {
		out.rows.push_back(row(uint8_t(i)));
	}
	for (size_t i = 0; i < vehicle_targets_.size(); ++i) {
		out.vehicles.push_back(vehicle_row(uint16_t(i)));
	}
	return out;
}

net::VehicleSpotRow ServerSpotting::vehicle_row(uint16_t p_vehicle) const {
	if (p_vehicle >= vehicle_targets_.size()) {
		return net::VehicleSpotRow{ p_vehicle };
	}
	const sp::SpotTarget &t = vehicle_targets_[p_vehicle];
	return net::VehicleSpotRow{ p_vehicle, t.state, t.state == sp::SpotState::None ? sp::kNoSpotter : t.spotter };
}
}
