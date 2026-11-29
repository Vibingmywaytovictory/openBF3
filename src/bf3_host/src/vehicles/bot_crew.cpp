#include "bot_crew.h"

#include "../bot_weapon_templates.h"
#include "../tdm_bot_body.h"
#include "../tdm_bot_shared.h"
#include "../tdm_bot_weapons.h"
#include "../tdm_bot_weapons_vehicles.h"
#include "../tdm_strategy.h"
#include "bf3/ai/main/ai_main.h"
#include "bf3/ai/main/bot_manager.h"
#include "bf3/ai/strategic/strategic_object.h"
#include "bf3/core/gameplay/kit_def.h"
#include "bf3/core/math.h"
#include "bf3/host/ai_world.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/kits.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/server_view.h"
#include "bf3/sim/nav_query.h"
#include "bf3/sim/vehicles/chassis_rules.h"
#include "bf3/sim/vehicles/land_rules.h"
#include "bf3/sim/vehicles/tracked_rules.h"
#include "bf3/sim/vehicles/tyre_rules.h"
#include "bf3/sim/vehicles/vehicle_armament.h"
#include "bf3/sim/vehicles/vehicle_input.h"
#include "bot_driver.h"
#include "server_vehicles.h"
#include "vehicle_nav.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace bf3::host {

namespace {

constexpr float kAltitudeProbeMetres = 200.0f;
// STAND-IN: a bot walking to a vehicle repaths when its goal moves 5 m; hand-picked. Settle: BF2's BBPChange approach.
constexpr float kChangeRepathMetres = 5.0f;

float ground_altitude(const sim::CollisionWorld &p_world, const sim::Vec3 &p_from, float p_origin_y) {
	sim::StaticHit hit;
	if (!p_world.ray(p_from, { 0.0f, -kAltitudeProbeMetres, 0.0f }, sim::query_mask::kMovement, &hit)) {
		return kAltitudeProbeMetres;
	}
	return p_origin_y - hit.position[1];
}

double seconds(sim::Tick p_tick) {
	return double(p_tick) * double(sim::kTickSeconds);
}

std::optional<sim::Vec3> mission_of(const TdmShared &p_shared, uint8_t p_slot) {
	return p_shared.strategy != nullptr ? p_shared.strategy->mission(p_slot) : std::nullopt;
}

bool live_vehicle(const ServerVehicles &p_vehicles, int p_id) {
	return p_id >= 0 && size_t(p_id) < p_vehicles.vehicles().size() && p_vehicles.vehicles()[size_t(p_id)].live &&
			p_vehicles.vehicles()[size_t(p_id)].health.condition != sim::vehicles::VehicleCondition::Destroyed;
}

bool allowed_by_bots(const TdmShared &p_shared, const ServerVehicle &p_vehicle, size_t p_index) {
	if (p_index >= p_shared.vehicle_bans.size()) {
		return true;
	}
	const VehicleBan &ban = p_shared.vehicle_bans[p_index];
	if (!ban.banned || ban.generation != p_vehicle.generation) {
		return true;
	}
	return std::any_of(p_vehicle.player_left.begin(), p_vehicle.player_left.end(),
			[&](const std::optional<sim::Tick> &p_left) { return p_left && *p_left > ban.at; });
}

constexpr float kDegreesPerRadian = 180.0f / std::numbers::pi_v<float>;

// INFERRED: BF2's seat camera test is the seat's turret yaw and pitch limits about the hull.
// Settle: BF2's camera test against a BF3 seat's camera data.
void seat_aim(const LevelVehicleKind &p_kind, uint8_t p_seat, ai::ChangeSeat &r_seat) {
	if (p_kind.armament == nullptr) {
		return;
	}
	for (const sim::vehicles::ArmamentTurret &turret : p_kind.armament->turrets) {
		if (turret.seat != int(p_seat)) {
			continue;
		}
		if (turret.aim == sim::vehicles::TurretAimAxis::Yaw) {
			r_seat.aim_yaw_deg = std::atan2(turret.frame.forward[0], turret.frame.forward[2]) * kDegreesPerRadian;
			if (turret.rule.constrained) {
				r_seat.yaw_min_deg = turret.rule.min_degrees;
				r_seat.yaw_max_deg = turret.rule.max_degrees;
			}
		} else if (turret.aim == sim::vehicles::TurretAimAxis::Pitch && turret.rule.constrained) {
			r_seat.pitch_min_deg = turret.rule.min_degrees;
			r_seat.pitch_max_deg = turret.rule.max_degrees;
		}
	}
}

ai::ChangeSensed sensed_row(const TdmShared &p_shared, const ServerVehicles &p_vehicles,
		std::span<const ai::ChangeVehicle> p_scene, uint8_t p_slot, const sim::Vec3 &p_at) {
	ai::ChangeSensed s;
	s.position = p_at;
	s.sided = p_shared.host.view->team(p_slot) != 0;
	const std::optional<VehicleSeat> seat = p_vehicles.seat_of(p_slot);
	if (seat && size_t(seat->vehicle) < p_scene.size()) {
		const ai::ChangeVehicle &v = p_scene[size_t(seat->vehicle)];
		s.strength_type = v.strength_type;
		s.strengths = v.seat[std::min<size_t>(seat->seat, ai::kMaxChangeSeats - 1)].strengths;
	} else {
		s.strengths = change_soldier_strengths(p_shared, p_slot);
	}
	return s;
}

std::vector<ai::Vec3> neighbour_offsets(const TdmShared &p_shared, int p_side, uint32_t p_bot_id) {
	std::vector<ai::Vec3> out;
	const TdmStrategy *strategy = p_shared.strategy.get();
	const ai::Sai *sai = strategy != nullptr ? strategy->sai(p_side) : nullptr;
	const HostAiWorld *world = strategy != nullptr ? strategy->world() : nullptr;
	if (sai == nullptr || world == nullptr) {
		return out;
	}
	const int ordered = sai->bot_ordered_pos(int(p_bot_id));
	if (ordered == -1 && sai->bot_current_pos(int(p_bot_id)) != -1) {
		return out;
	}
	const ai::AIStrategicObject *object = world->strategic().strategic_object(ordered);
	const auto *area = dynamic_cast<const ai::AIStrategicArea *>(object);
	if (area == nullptr) {
		return out;
	}
	const ai::Vec2 from = area->position(p_side);
	for (const ai::AIStrategicObject *neighbour : area->neighbours()) {
		if (neighbour->status(p_side) == ai::StrategicStatus::Owned) {
			continue;
		}
		const ai::Vec2 to = neighbour->position(p_side);
		out.push_back({ to.x - from.x, 0.0f, to.y - from.y });
	}
	return out;
}

std::vector<ai::ChangeSensed> change_known(const TdmShared &p_shared, const ServerVehicles &p_vehicles,
		std::span<const ai::ChangeVehicle> p_scene, int p_side) {
	std::vector<ai::ChangeSensed> out;
	const HostAiWorld *world = p_shared.strategy != nullptr ? p_shared.strategy->world() : nullptr;
	if (world == nullptr) {
		return out;
	}
	const size_t slots = p_shared.host.view->states().size();
	for (size_t slot = 0; slot < slots; ++slot) {
		if (const ai::Vec3 *at = world->known_enemy(p_side, uint8_t(slot))) {
			out.push_back(sensed_row(p_shared, p_vehicles, p_scene, uint8_t(slot), *at));
		}
	}
	return out;
}

std::vector<ai::ChangeSensed> change_sensed(const TdmShared &p_shared, const ServerVehicles &p_vehicles,
		std::span<const ai::ChangeVehicle> p_scene, const sim::bots::Perception &p_perception,
		const std::optional<tdm_bot::SeenVehicle> &p_vehicle) {
	std::vector<ai::ChangeSensed> out;
	for (const sim::bots::PerceivedEnemy &e : p_perception.enemies()) {
		out.push_back(sensed_row(p_shared, p_vehicles, p_scene, e.slot, e.last_position));
	}
	if (!p_vehicle || p_vehicle->crew_count == 0) {
		return out;
	}
	const std::span<const uint8_t> crew(p_vehicle->crew.data(), p_vehicle->crew_count);
	const bool perceived = std::any_of(p_perception.enemies().begin(), p_perception.enemies().end(),
			[&](const sim::bots::PerceivedEnemy &p_enemy) {
				return std::find(crew.begin(), crew.end(), p_enemy.slot) != crew.end();
			});
	if (!perceived) {
		out.push_back(sensed_row(p_shared, p_vehicles, p_scene, crew.front(), p_vehicle->centre));
	}
	return out;
}

float counter_scale(const TdmShared &p_shared, KitRole p_kit, uint8_t p_slot, ai::CombatStrengthType p_type) {
	float sum = 0.0f;
	int count = 0;
	for (const auto &team : p_shared.host.gunplay->level().kits.loadouts) {
		for (const KitLoadout &kit : team) {
			if (kit.kit != uint8_t(p_kit)) {
				continue;
			}
			sum += float(p_shared.weapons->of(kit.defs[p_slot], 0).strength(p_type));
			++count;
		}
	}
	return sum > 0.0f ? p_shared.host.soldier_top_speed * float(count) / sum : 0.0f;
}

}

// STAND-IN: every strength type shares one unit, the soldier's top speed over the assault primaries' mean Infantry
// strength, as vanilla BF2 rates a rifle against infantry at its soldier template's max speed. Settle: BF3 AI units.
ai::ChangeStrengths change_strength_scales(const TdmShared &p_shared) {
	ai::ChangeStrengths out{};
	if (p_shared.host.gunplay == nullptr || p_shared.weapons == nullptr || !(p_shared.host.soldier_top_speed > 0.0f)) {
		return out;
	}
	out.fill(counter_scale(p_shared, KitRole::Assault, kKitSlots[0], ai::CombatStrengthType::Infantry));
	return out;
}

// STAND-IN: a seat in a tracked hull is BF2's Tank class and any other hull's its Car class.
// Settle: a BF3 data field that classes vehicles.
ai::EquipmentClass seat_equipment(const TdmShared &p_shared, uint8_t p_slot) {
	const ServerVehicles *vehicles = p_shared.host.view->server_vehicles();
	const std::optional<VehicleSeat> seat = vehicles != nullptr ? vehicles->seat_of(p_slot) : std::nullopt;
	if (!seat) {
		return ai::EquipmentClass::Infantry;
	}
	const LevelVehicleKind &kind = vehicles->level()->kinds[vehicles->level()->spawners[seat->vehicle].kind];
	return kind.model != nullptr && land_tracked(*kind.model) ? ai::EquipmentClass::Tank : ai::EquipmentClass::Car;
}

ai::ChangeStrengths change_strengths(const TdmShared &p_shared, const ai::ChangeStrengths &p_per_minute) {
	const ai::ChangeStrengths scale = change_strength_scales(p_shared);
	ai::ChangeStrengths out{};
	for (size_t i = 0; i < out.size(); ++i) {
		out[i] = p_per_minute[i] * scale[i];
	}
	return out;
}

ai::ChangeStrengths change_soldier_strengths(const TdmShared &p_shared, uint8_t p_slot) {
	return change_strengths(p_shared, soldier_template_strengths(p_shared, p_slot));
}

ai::ChangeStrengths soldier_template_strengths(const TdmShared &p_shared, uint8_t p_slot) {
	ai::ChangeStrengths out{};
	if (p_shared.host.gunplay == nullptr || p_shared.weapons == nullptr) {
		return out;
	}
	const tdm_bot::BotArms arms(p_shared.host.gunplay, p_slot);
	for (uint8_t s = 0; s < sim::weapons::kMaxWeaponSlots; ++s) {
		if (arms.def(s) == nullptr) {
			continue;
		}
		const ai::WeaponType type = tdm_bot::weapon_type(*p_shared.host.gunplay, arms.weapons()->slots[s].def);
		// WHY: a support weapon's template row counts repairs, heals, refills or revives per minute, not kills.
		if (type == ai::WeaponType::Heal || type == ai::WeaponType::Ammo || type == ai::WeaponType::Resurrect) {
			continue;
		}
		const ai::WeaponTemplate &weapon = tdm_bot::slot_template(p_shared, arms, s);
		for (size_t i = 0; i < ai::kChangeStrengthCount; ++i) {
			out[i] = std::max(out[i], float(weapon.strengths[i]));
		}
	}
	return out;
}

int unit_strength_type(const TdmShared &p_shared, uint8_t p_slot) {
	const ServerVehicles *vehicles = p_shared.host.view != nullptr ? p_shared.host.view->server_vehicles() : nullptr;
	const std::optional<VehicleSeat> seat = vehicles != nullptr ? vehicles->seat_of(p_slot) : std::nullopt;
	if (!seat) {
		return int(ai::CombatStrengthType::Infantry);
	}
	return int(vehicle_strength_type(vehicles->level()->kinds[vehicles->level()->spawners[seat->vehicle].kind]));
}

// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/AIObjectUnit.cpp @c47317b (a soldier's unit takes the best of
// its weapons' rows in each class; a vehicle's takes its template's).
std::array<int, ai::kBattleStrengthCount> unit_battle_strengths(const TdmShared &p_shared, uint8_t p_slot) {
	std::array<int, ai::kBattleStrengthCount> out{};
	ai::ChangeStrengths rows = soldier_template_strengths(p_shared, p_slot);
	const ServerVehicles *vehicles = p_shared.host.view != nullptr ? p_shared.host.view->server_vehicles() : nullptr;
	const std::optional<VehicleSeat> seat = vehicles != nullptr ? vehicles->seat_of(p_slot) : std::nullopt;
	if (seat && p_shared.weapons != nullptr) {
		rows = p_shared.weapons->seat(vehicles->level()->spawners[seat->vehicle].kind, seat->seat).strengths;
	}
	for (size_t i = 0; i < out.size() && i < rows.size(); ++i) {
		out[i] = int(std::lround(rows[i]));
	}
	return out;
}

namespace {

constexpr float kSteadySpeedStep = 0.01f;
constexpr float kSteadySpeedLimit = 100.0f;

// SOURCE: notes R8-G1-topspeed (at steady speed each track wheel's forward drive balances its rolling resistance and
// TransmissionLoss, the rpm following the wheel spin through the gear, the differential and the efficiency).
// INFERRED: the wheel spins at the hull speed over its radius and the drag reaction is left out. Settle: a note on the
// steady wheel slip and drag reaction.
float track_balance(
		const sim::VehicleModel &p_model, const sim::VehicleWheelModel &p_wheel, float p_gear, float p_speed) {
	const sim::LandDriveModel &land = p_model.land;
	const float spin = p_speed / p_wheel.radius;
	const float rpm = std::min(land.engine.rpm_max,
			spin * sim::vehicles::kRadPerSecToRpm * std::fabs(p_gear) * p_wheel.diff_gear_ratio *
					land.transmission_efficiency);
	const float torque = sim::vehicles::engine_torque(rpm,
			std::span<const float>(land.rpm_points.data(), land.curve_points),
			std::span<const float>(land.torque_points.data(), land.curve_points), land.power_multiplier, 1.0f, 0.0f);
	const float rolling = p_wheel.rolling_resistance != 0
			? sim::vehicles::rolling_resistance(spin, p_wheel.rolling_base, p_wheel.rolling_velocity_kmh, p_wheel.width,
					  p_wheel.mass, p_model.wheel_count)
			: 0.0f;
	const float loss = p_wheel.driven != 0
			? sim::vehicles::transmission_loss_resistance(
					  std::span<const sim::vehicles::CurvePoint>(
							  land.transmission_loss.data(), land.transmission_loss_points),
					  p_speed, 1.0f, p_model.mass, p_model.wheel_count)
			: 0.0f;
	return sim::vehicles::track_forward_term(torque, p_gear) - rolling - loss;
}

bool wheel_reacts(const sim::VehicleWheelModel &p_wheel) {
	return p_wheel.radius > 0.0f && p_wheel.diff_gear_ratio > 0.0f && p_wheel.fx_torque_multiplier > 0.0f;
}

// SOURCE: notes R9-G1-wheeled (at steady speed each wheel's tyre force is its drive less its rolling resistance and
// TransmissionLoss over its reaction per newton, and the wheels' forces sum to the chassis drag).
// INFERRED: the wheels spin at the hull speed over their radius, the engine's wheels are the driven ones and the
// chassis z axis is forward. Settle: a note on the steady wheel slip and the engine's wheel list.
float wheeled_balance(const sim::VehicleModel &p_model, float p_gear, float p_speed) {
	const sim::LandDriveModel &land = p_model.land;
	float rpm_sum = 0.0f;
	size_t driven = 0;
	for (size_t i = 0; i < p_model.wheel_count; ++i) {
		const sim::VehicleWheelModel &w = p_model.wheels[i];
		if (w.driven != 0 && wheel_reacts(w)) {
			const float spin = p_speed / w.radius;
			rpm_sum += sim::vehicles::wheel_rpm(
					std::span<const float>(&spin, 1), p_gear, w.diff_gear_ratio, land.transmission_efficiency);
			++driven;
		}
	}
	if (driven == 0) {
		return -1.0f;
	}
	const float rpm = std::min(land.engine.rpm_max, rpm_sum / float(driven));
	const float torque = sim::vehicles::engine_torque(rpm,
			std::span<const float>(land.rpm_points.data(), land.curve_points),
			std::span<const float>(land.torque_points.data(), land.curve_points), land.power_multiplier, 1.0f, 0.0f);
	const std::span<const sim::vehicles::CurvePoint> loss(land.transmission_loss.data(), land.transmission_loss_points);
	float force = 0.0f;
	for (size_t i = 0; i < p_model.wheel_count; ++i) {
		const sim::VehicleWheelModel &w = p_model.wheels[i];
		if (!wheel_reacts(w)) {
			continue;
		}
		const float spin = p_speed / w.radius;
		const float drive = w.driven != 0 ? sim::vehicles::wheel_drive_torque(torque, p_gear, w.diff_gear_ratio,
													land.transmission_efficiency, 1.0f)
										  : 0.0f;
		const float rolling = w.rolling_resistance != 0
				? sim::vehicles::rolling_resistance(
						  spin, w.rolling_base, w.rolling_velocity_kmh, w.width, w.mass, p_model.wheel_count)
				: 0.0f;
		const float transmission = w.driven != 0
				? sim::vehicles::transmission_loss_resistance(loss, p_speed, 1.0f, p_model.mass, p_model.wheel_count)
				: 0.0f;
		const float per_newton = sim::vehicles::wheel_reaction_torque(
				1.0f, 0.0f, p_model.mass, p_model.wheel_count, w.radius, w.fx_torque_multiplier, w.diff_gear_ratio);
		force += (drive - rolling - transmission) / per_newton;
	}
	const float damped = 1.0f - sim::vehicles::motion_damping_linear(p_model.motion_damping, sim::kTickSeconds)[2];
	const float wind = p_model.wind_resistance ? sim::vehicles::wind_drag(p_model.wind, p_speed) : 0.0f;
	return force - p_model.mass * p_speed * damped / sim::kTickSeconds - wind;
}

template <typename Balance> float gear_balance_speed(const Balance &p_balance, float p_from) {
	float low = p_from;
	for (float v = p_from + kSteadySpeedStep; v < kSteadySpeedLimit; v += kSteadySpeedStep) {
		if (!(p_balance(v) > 0.0f)) {
			float high = v;
			for (int i = 0; i < 30; ++i) {
				const float mid = 0.5f * (low + high);
				(p_balance(mid) > 0.0f ? low : high) = mid;
			}
			return low;
		}
		low = v;
	}
	return low;
}

// INFERRED: the steady gear is the first from gear 1 whose full-throttle balance, reached on from the speed where the
// last gear shifted up, asks for no upshift. Settle: notes R8-G1-topspeed's steady gear 2 on the M1A2.
template <typename Balance> float steady_top_speed(const sim::LandDriveModel &p_land, const Balance &p_balance) {
	const sim::vehicles::GearboxRule rule = sim::land_gearbox_rule(p_land);
	sim::vehicles::GearboxState state;
	const auto shifts_up = [&](float p_speed) {
		return sim::vehicles::gearbox_request(rule, state, 1.0f, 0.0f, p_speed) == sim::vehicles::GearRequest::Up;
	};
	float shift = 0.0f;
	for (state.gear = 1;; ++state.gear) {
		const float gear = sim::land_gear_ratio(p_land, state.gear);
		const float speed = gear_balance_speed([&](float p_speed) { return p_balance(gear, p_speed); }, shift);
		if (state.gear >= int32_t(p_land.forward_gears) || !shifts_up(speed)) {
			return speed;
		}
		while (shift < speed && !shifts_up(shift)) {
			shift += kSteadySpeedStep;
		}
	}
}

}

float change_vehicle_max_speed(const sim::VehicleModel &p_model) {
	const sim::LandDriveModel &land = p_model.land;
	if (land.forward_gears == 0) {
		return 0.0f;
	}
	if (!land_tracked(p_model)) {
		return steady_top_speed(
				land, [&](float p_gear, float p_speed) { return wheeled_balance(p_model, p_gear, p_speed); });
	}
	const sim::VehicleWheelModel *wheel = nullptr;
	for (size_t i = 0; i < p_model.wheel_count && wheel == nullptr; ++i) {
		wheel = p_model.wheels[i].track_steer != 0 && p_model.wheels[i].radius > 0.0f ? &p_model.wheels[i] : nullptr;
	}
	if (wheel == nullptr) {
		return 0.0f;
	}
	return steady_top_speed(
			land, [&](float p_gear, float p_speed) { return track_balance(p_model, *wheel, p_gear, p_speed); });
}

// STAND-IN: a vehicle's radius is its hull box's half diagonal. Settle: BF2's vehicle radius source.
float change_vehicle_radius(const LevelVehicleKind &p_kind) {
	return core::vec::length(p_kind.box.half);
}

// STAND-IN: a vehicle's smallest radius is its hull box's smaller horizontal half extent. Settle: BF2's
// smallest radius source.
float change_vehicle_smallest_radius(const LevelVehicleKind &p_kind) {
	return std::min(p_kind.box.half[0], p_kind.box.half[2]);
}

std::vector<ai::ChangeVehicle> change_vehicles(
		const TdmShared &p_shared, const ServerVehicles &p_vehicles, uint8_t p_slot, bool p_ground) {
	const ServerView &view = *p_shared.host.view;
	const std::span<const ServerVehicle> live = p_vehicles.vehicles();
	std::vector<ai::ChangeVehicle> out(live.size());
	const std::optional<sim::Vec3> mine = mission_of(p_shared, p_slot);
	for (size_t i = 0; i < live.size(); ++i) {
		const ServerVehicle &v = live[i];
		ai::ChangeVehicle &c = out[i];
		if (!v.live || v.health.condition == sim::vehicles::VehicleCondition::Destroyed) {
			c.on_nav = false;
			continue;
		}
		const LevelVehicleKind &kind = p_vehicles.level()->kinds[p_vehicles.level()->spawners[i].kind];
		const sim::VehicleState s = p_vehicles.world()->state(sim::VehicleSlot(i));
		c.kind = ai::ChangeUnitKind::Ground;
		c.nav_map = p_shared.nav != nullptr && p_shared.nav->vehicle_queries[size_t(hull_class(kind))] != nullptr
				? kVehicleNavMap
				: kInfantryNavMap;
		c.allowed_by_bots = allowed_by_bots(p_shared, v, i) && team_admits(v.team, view.team(p_slot));
		// INFERRED: a vehicle's side is its first occupant's team, else its spawner's, as BF2's object side follows
		// its crew. Settle: BF2's vehicle side rule.
		c.side = v.spawner_team;
		for (const uint8_t occupant : v.occupants) {
			if (occupant != net::kNoVehicleOccupant) {
				c.side = view.team(occupant);
				break;
			}
		}
		c.position = s.body.com_position;
		c.up = sim::vehicles::hull_up_y(s.body.rotation);
		const core::Transform hull = sim::vehicles::hull_transform(s.body.rotation, s.body.com_position);
		c.right = hull.right;
		c.hull_up = hull.up;
		c.forward = hull.forward;
		c.radius = change_vehicle_radius(kind);
		c.max_speed = p_shared.vehicle_max_speed(kind);
		c.strength_type = int(vehicle_strength_type(kind));
		const float full = sim::vehicles::full_vehicle_health(kind.damage);
		c.health = full > 0.0f ? p_vehicles.health(i).value_or(0.0f) / full : 0.0f;
		// SOURCE: notes R3-G3 B and C (a disabled vehicle burns while DecayRate > 0 until repaired to full health).
		c.decaying = v.health.condition == sim::vehicles::VehicleCondition::Disabled && kind.damage.decay_rate > 0.0f;
		c.seats = uint8_t(std::min<size_t>(kind.seats, ai::kMaxChangeSeats));
		const float basic = p_shared.host.gunplay != nullptr
				? vehicle_basic_strength(kind, p_shared.host.gunplay->level().max_health)
				: 0.0f;
		for (uint8_t k = 0; k < c.seats; ++k) {
			ai::ChangeSeat &seat = c.seat[k];
			seat.basic = basic;
			const uint8_t occupant = v.occupants[k];
			if (occupant != net::kNoVehicleOccupant) {
				seat.occupant = occupant;
				seat.occupant_bot = view.bot(occupant);
				seat.same_order = mission_of(p_shared, occupant) == mine;
			}
			const uint8_t booked =
					i < p_shared.vehicle_bookings.size() ? p_shared.vehicle_bookings[i][k] : net::kNoVehicleOccupant;
			seat.booked_by = booked != net::kNoVehicleOccupant ? int(booked) : -1;
			seat.possessed_s = v.player_left[k] ? seconds(*v.player_left[k]) : ai::kNeverPossessedSeconds;
			if (p_shared.weapons != nullptr) {
				const SeatArms &arms = p_shared.weapons->seat(p_vehicles.level()->spawners[i].kind, k);
				seat.armed = arms.armed;
				seat.min_range = arms.min_range;
				seat.max_range = arms.max_range;
				seat.strengths = change_strengths(p_shared, arms.strengths);
			}
			seat_aim(kind, k, seat);
			seat.exposed = kind.exposed[k];
		}
		if (!p_ground) {
			continue;
		}
		c.altitude = ground_altitude(view.world(), s.body.com_position, s.body.origin[1]);
		c.on_nav = false;
		if (p_shared.nav != nullptr && p_shared.nav->query != nullptr) {
			sim::NavPolyRef poly = 0;
			sim::Vec3 near{};
			const sim::Vec3 extent{ 2.0f * c.radius, kNavProbeHeight, 2.0f * c.radius };
			c.on_nav = drive_query(*p_shared.nav, kind).nearest(s.body.com_position, extent, &poly, &near) && poly != 0;
			poly = 0;
			// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBChange.cpp @c47317b (the island test reads the
			// vehicle's own map, the reach test its last valid position on map 0, the soldiers' map).
			if (c.on_nav && p_shared.nav->query->nearest(s.body.com_position, extent, &poly, &near) && poly != 0) {
				c.nav_gap = std::hypot(near[0] - s.body.com_position[0], near[2] - s.body.com_position[2]);
			} else {
				c.on_nav = false;
			}
		}
	}
	return out;
}

ai::ChangeBot change_bot(const TdmShared &p_shared, const ServerVehicles &p_vehicles, uint8_t p_slot,
		const sim::SoldierState &p_state, bool p_stuck, bool p_idle) {
	const ServerView &view = *p_shared.host.view;
	ai::ChangeBot b;
	b.player_id = p_slot;
	b.side = view.team(p_slot);
	b.position = p_state.position;
	// STAND-IN: a bot's own move term is the level motor's standing sprint speed, as BF3 data has no AI template
	// max speed. Settle: BF2's soldier AI max speed against BF3's sprint.
	b.max_speed = p_shared.host.soldier_top_speed;
	b.radius = p_shared.nav != nullptr && p_shared.nav->level != nullptr && p_shared.nav->level->nav != nullptr
			? p_shared.nav->level->nav->params().agent_radius
			: 0.0f;
	const float full = p_shared.host.gunplay != nullptr ? p_shared.host.gunplay->level().max_health : 0.0f;
	b.health = full > 0.0f ? p_state.health / full : 0.0f;
	b.now_s = seconds(view.tick());
	b.bail_value = p_shared.ai != nullptr ? p_shared.ai->main().bot_manager().vehicle_bail_value() : b.bail_value;
	b.stuck = p_stuck;
	const ai::SquadMember *member = p_shared.strategy != nullptr ? p_shared.strategy->squad_member(p_slot) : nullptr;
	b.close_to_non_owned_target = member != nullptr && member->is_close_to_non_owned_target();
	b.idle_taking_flag = p_idle && member != nullptr && member->is_taking_flag();
	if (const std::optional<VehicleSeat> seat = p_vehicles.seat_of(p_slot)) {
		b.vehicle = seat->vehicle;
		b.seat = seat->seat;
	}
	b.strengths = change_soldier_strengths(p_shared, p_slot);
	b.basic = ai::kSoldierBasicStrength;
	if (const ai::Sai *sai = p_shared.strategy != nullptr ? p_shared.strategy->sai(b.side) : nullptr) {
		b.enemy_strengths = change_strengths(p_shared, sai->enemy_strengths());
		b.enemy_types = sai->enemy_counts();
		b.side_owns_control_points = sai->have_any_owned_control_points(b.side);
	}
	if (member != nullptr) {
		if (const ai::SquadArea *area = member->squad().squad_strategic_area_assignment()) {
			ai::ChangeArea a;
			a.takeable = area->is_takeable();
			a.control_point = area->is_control_point();
			a.order_positions = { area->order_position(kInfantryNavMap), area->order_position(kVehicleNavMap) };
			area->control_point(a.control_point_position, a.control_point_radius);
			b.area = a;
		}
		ai::Vec3 at{};
		if (member->position(at)) {
			b.squad_position = at;
		}
	}
	return b;
}

void ban_vehicle(TdmShared &r_shared, uint8_t p_slot) {
	const ServerVehicles *const vehicles = r_shared.host.view->server_vehicles();
	const std::optional<VehicleSeat> seat = vehicles != nullptr ? vehicles->seat_of(p_slot) : std::nullopt;
	if (!seat) {
		return;
	}
	if (r_shared.vehicle_bans.size() <= seat->vehicle) {
		r_shared.vehicle_bans.resize(size_t(seat->vehicle) + 1);
	}
	VehicleBan &ban = r_shared.vehicle_bans[seat->vehicle];
	ban.banned = true;
	ban.generation = vehicles->vehicles()[seat->vehicle].generation;
	ban.at = r_shared.host.view->tick();
}

void BotCrew::new_life(TdmShared &r_shared, uint8_t p_slot) {
	book(r_shared, p_slot, std::nullopt);
	use_down_ = false;
}

void BotCrew::book(TdmShared &r_shared, uint8_t p_slot, std::optional<ai::ChangeTarget> p_target) {
	if (target_ && !target_->soldier() && size_t(target_->vehicle) < r_shared.vehicle_bookings.size()) {
		uint8_t &held = r_shared.vehicle_bookings[size_t(target_->vehicle)][target_->seat];
		if (held == p_slot) {
			held = net::kNoVehicleOccupant;
		}
	}
	target_ = p_target;
	if (target_ && !target_->soldier()) {
		if (r_shared.vehicle_bookings.size() <= size_t(target_->vehicle)) {
			std::array<uint8_t, net::kMaxVehicleSeats> none;
			none.fill(net::kNoVehicleOccupant);
			r_shared.vehicle_bookings.resize(size_t(target_->vehicle) + 1, none);
		}
		r_shared.vehicle_bookings[size_t(target_->vehicle)][target_->seat] = p_slot;
	}
}

ai::ChangeChoice BotCrew::evaluate(TdmShared &r_shared, uint8_t p_slot, uint32_t p_bot_id,
		const sim::SoldierState &p_state, bool p_stuck, bool p_idle, const sim::bots::Perception &p_perception,
		const std::optional<tdm_bot::SeenVehicle> &p_vehicle) {
	evaluated_.reset();
	const ServerVehicles *const vehicles = r_shared.host.view->server_vehicles();
	if (vehicles == nullptr || !vehicles->on()) {
		return {};
	}
	const std::vector<ai::ChangeVehicle> scene = change_vehicles(r_shared, *vehicles, p_slot, true);
	const std::vector<ai::ChangeSensed> sensed = change_sensed(r_shared, *vehicles, scene, p_perception, p_vehicle);
	ai::ChangeBot bot = change_bot(r_shared, *vehicles, p_slot, p_state, p_stuck, p_idle);
	const std::vector<ai::ChangeSensed> known = change_known(r_shared, *vehicles, scene, bot.side);
	const std::vector<ai::Vec3> neighbours = neighbour_offsets(r_shared, bot.side, p_bot_id);
	bot.sensed = sensed;
	bot.known = known;
	bot.neighbour_offsets = neighbours;
	const ai::ChangeChoice choice = ai::choose_change(bot, scene);
	r_shared.count(&TdmBotStats::vehicle_change_checks);
	const bool enemy_known =
			std::any_of(bot.enemy_types.begin(), bot.enemy_types.end(), [](float p_count) { return p_count > 0.0f; });
	r_shared.count(&TdmBotStats::vehicle_enemy_known_checks, enemy_known ? uint64_t(1) : uint64_t(0));
	const bool armour_known = std::any_of(
			bot.enemy_types.begin() + 1, bot.enemy_types.end(), [](float p_count) { return p_count > 0.0f; });
	r_shared.count(&TdmBotStats::vehicle_enemy_armour_checks, armour_known ? uint64_t(1) : uint64_t(0));
	if (bot.vehicle >= 0 && bot.seat == 0 && scene[size_t(bot.vehicle)].seat[0].armed) {
		r_shared.count(&TdmBotStats::vehicle_armed_driver_checks);
		r_shared.count(
				&TdmBotStats::vehicle_side_owns_checks, bot.side_owns_control_points ? uint64_t(1) : uint64_t(0));
		ai::ChangeBot owning_none = bot;
		owning_none.side_owns_control_points = false;
		if (ai::close_and_should_avoid_vehicles(owning_none, scene, bot.vehicle) &&
				!ai::close_and_should_avoid_vehicles(bot, scene, bot.vehicle)) {
			r_shared.count(&TdmBotStats::vehicle_side_owns_keeps);
		}
	}
	if (bot.vehicle < 0) {
		r_shared.count(&TdmBotStats::vehicle_foot_decisions);
		r_shared.count(&TdmBotStats::vehicle_foot_stay_milli, uint64_t(std::llround(double(choice.current) * 1000.0)));
	}
	if (choice.change) {
		r_shared.count(&TdmBotStats::vehicle_choices);
		r_shared.count(&TdmBotStats::vehicle_change_milli, uint64_t(std::llround(double(choice.urgency) * 1000.0)));
	}
	evaluated_ = choice;
	return choice;
}

void BotCrew::settle(TdmShared &r_shared, uint8_t p_slot, bool p_chosen, float p_chosen_urgency) {
	if (!evaluated_) {
		return;
	}
	const ai::ChangeChoice choice = *evaluated_;
	evaluated_.reset();
	if (choice.change) {
		r_shared.count(&TdmBotStats::vehicle_winner_milli, uint64_t(std::llround(double(p_chosen_urgency) * 1000.0)));
	}
	if (p_chosen) {
		r_shared.count(&TdmBotStats::vehicle_change_won);
	}
	book(r_shared, p_slot,
			p_chosen && choice.change && choice.urgency > 0.0f ? std::optional(choice.target) : std::nullopt);
}

bool BotCrew::press_use() {
	use_down_ = !use_down_;
	return use_down_;
}

bool BotCrew::command(tdm_bot::BotBody &r_body, const tdm_bot::BotFrame &p_frame, sim::Command &r_cmd) {
	TdmShared &sh = *r_body.shared;
	const ServerVehicles *const vehicles = sh.host.view->server_vehicles();
	if (vehicles == nullptr || !vehicles->on()) {
		return false;
	}
	const bool seated = vehicles->seated(r_body.slot);
	if (!target_) {
		return seated;
	}
	const std::vector<ai::ChangeVehicle> scene = change_vehicles(sh, *vehicles, r_body.slot, false);
	if (!target_->soldier() && !live_vehicle(*vehicles, target_->vehicle)) {
		book(sh, r_body.slot, std::nullopt);
		return seated;
	}
	const ai::ChangeBot bot = change_bot(sh, *vehicles, r_body.slot, p_frame.self, false, false);
	const ai::ChangeOrder order = ai::change_plan_step(bot, scene, *target_);
	switch (order.step) {
		case ai::ChangeStep::None:
			book(sh, r_body.slot, std::nullopt);
			return seated;
		case ai::ChangeStep::Hold:
			return true;
		case ai::ChangeStep::SelectSeat:
			r_cmd.buttons = sim::vehicles::with_seat_request(r_cmd.buttons, order.seat);
			return true;
		case ai::ChangeStep::GetOut:
			if (press_use()) {
				r_cmd.buttons |= sim::buttons::kUse;
				sh.count(&TdmBotStats::vehicle_get_outs);
				if (ai::close_and_should_avoid_vehicles(bot, scene, bot.vehicle)) {
					sh.count(&TdmBotStats::vehicle_avoid_get_outs);
				}
			}
			return true;
		case ai::ChangeStep::Approach:
		case ai::ChangeStep::Enter: {
			tdm_bot::BotIntent i;
			r_body.navigation.approach(sh, p_frame.tick, order.goal, 0.0f, kChangeRepathMetres);
			r_body.walk_facing(p_frame, i);
			// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPChange.cpp @c47317b (on foot, at max speed).
			// INFERRED: a soldier's max speed is his sprint, as change_bot reads it. Settle: BF2's soldier max speed.
			i.hold_sprint();
			const bool aligned = r_body.turn(p_frame, i);
			r_body.compose(p_frame, r_body.activity, i, aligned, r_cmd);
			// WHY: Use enters the nearest vehicle in reach, so a press near another vehicle seats the bot there and the
			// plan's GetOut for the target undoes it the next press, a get-in and get-out loop.
			const std::optional<VehicleSeat> entered = vehicles->entry_choice(
					p_frame.self.position, VehicleRider{ sh.host.view->team(r_body.slot), true });
			if (order.step == ai::ChangeStep::Enter && entered && int(entered->vehicle) == target_->vehicle &&
					press_use()) {
				r_cmd.buttons |= sim::buttons::kUse;
			}
			return true;
		}
	}
	return seated;
}

}
