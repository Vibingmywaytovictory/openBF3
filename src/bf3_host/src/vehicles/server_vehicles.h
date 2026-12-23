#pragma once

#include "bf3/core/result.h"
#include "bf3/host/gadgets.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/command.h"
#include "bf3/sim/soldier_motor.h"
#include "bf3/sim/soldier_state.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/vehicle_world.h"
#include "bf3/sim/vehicles/vehicle_armament.h"
#include "bf3/sim/vehicles/vehicle_obstacles.h"
#include "bf3/sim/water.h"
#include "bf3/sim/weapons/gadgets.h"
#include "vehicle_entry.h"
#include "vehicle_gunnery.h"
#include "vehicle_hits.h"
#include "vehicle_scope.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace bf3::sim::logic {
class RoundNatives;
}

namespace bf3::host {

class Gunplay;

struct ServerVehicleStats {
	uint32_t live = 0;
	uint64_t spawned = 0;
	uint64_t entries = 0;
	uint64_t exits = 0;
	uint64_t seat_switches = 0;
	uint64_t bots_moved_on = 0;
	uint64_t bots_put_out = 0;
	uint64_t step_failures = 0;
	uint64_t spawn_failures = 0;
	uint64_t restart_failures = 0;
	uint64_t hits = 0;
	uint64_t absorbed = 0;
	uint64_t repairs = 0;
	uint64_t disabled = 0;
	uint64_t destroyed = 0;
	uint64_t exploded = 0;
	uint64_t occupant_kills = 0;
	uint64_t hidden_crew_dropped = 0;
	uint64_t remove_failures = 0;
	uint64_t wreck_blasts = 0;
	uint64_t wreck_blast_soldier_hits = 0;
	uint64_t wreck_blast_vehicle_hits = 0;
	uint64_t unlocated = 0;
	uint64_t pushes = 0;
	uint64_t obstacle_failures = 0;
	uint64_t run_overs = 0;
	uint64_t water_hits = 0;
	uint64_t water_throw_outs = 0;
	uint64_t smoke_jams = 0;
};

// STAND-IN: an exploded vehicle stays on the wire for 6 ticks so every client sees it explode. Settle: a note on how long
// BF3 keeps a wreck's ghost.
inline constexpr sim::Tick kWreckWireTicks = 6;

// SOURCE: notes R10-E-entry C5 (vehicle-interact-cooldown-time 0.5 s).
inline constexpr sim::Tick kUseCooldownTicks = sim::seconds_to_ticks(0.5f);
inline constexpr uint16_t kNoEnterTarget = 0xFFFF;

struct VehicleCredit {
	uint8_t player = net::kNoVehicleOccupant;
	uint16_t def = sim::weapons::kNoWeapon;
	bool operator==(const VehicleCredit &) const = default;
};

struct WreckCredit {
	VehicleCredit credit;
	bool driver_self_kill = false;
};

// SOURCE: notes R16-RQ-wreck 3 and its checker (the killing hit's player unless he is missing or sits in the first
// entry; then the disabler if one is recorded; F when the driver killed it with no disabler recorded).
WreckCredit wreck_credit(const VehicleCredit &p_killing_hit, const VehicleCredit &p_disabler, uint8_t p_driver);
std::optional<WreckCredit> note_wreck_events(VehicleCredit &r_disabler, VehicleCredit &r_destroyed_by, uint8_t p_events,
		const VehicleCredit &p_hit, uint8_t p_driver);
VehicleCredit health_tick_hit(uint8_t p_events, float p_decay_damage, uint8_t p_driver);

struct ServerVehicle {
	bool live = false;
	// SOURCE: notes R10-E-entry B (DefaultTeam at spawn, the first entrant's team, DefaultTeam again on the last exit).
	uint8_t team = 0;
	uint8_t spawner_team = 0;
	uint8_t generation = 0;
	uint32_t spawned = 0;
	sim::Tick due = 0;
	bool counting = false;
	uint32_t spawn_requests = 0;
	std::array<uint8_t, net::kMaxVehicleSeats> occupants{};
	std::array<bool, net::kMaxVehicleSeats> occupant_ai{};
	sim::VehicleCommand command;
	std::array<sim::Command, net::kMaxVehicleSeats> seat_commands{};
	sim::vehicles::ArmamentState armament;
	sim::vehicles::VehicleHealth health;
	VehicleCredit disabler;
	VehicleCredit destroyed_by;
	bool wreck_on_wire = false;
	sim::Tick exploded = 0;
	std::array<uint8_t, net::kMaxVehicleSeats> seen{};
	std::array<bool, net::kMaxVehicleSeats> seen_bot{};
	std::array<std::optional<sim::Tick>, net::kMaxVehicleSeats> player_left{};
	sim::VehicleState wreck{};
	uint8_t lock_warning = 0;
	uint8_t lock_warning_player = net::kNoVehicleOccupant;
	sim::Tick jam_start = 0;
	core::gameplay::VehicleSmokeJammingDef jamming;
	sim::Vec3 jam_at{};
	sim::Tick wreck_until = 0;
	bool wreck_body = false;
};

EntryVehicle entry_vehicle(const ServerVehicle &p_vehicle);

struct VehicleSeat {
	uint16_t vehicle = 0;
	uint8_t seat = 0;
};

uint16_t wire_health(const sim::vehicles::VehicleDamageRule &p_rule, const sim::vehicles::VehicleHealth &p_health);
bool vehicle_burning(const sim::vehicles::VehicleDamageRule &p_rule, const sim::vehicles::VehicleHealth &p_health);
float wreck_blast_amount(const sim::weapons::SurfaceMaterialTable *p_materials, std::optional<uint8_t> p_blast_property,
		uint8_t p_hull_property, float p_base);
sim::VehicleCommand disabled_command(
		const sim::VehicleCommand &p_command, std::span<const core::gameplay::VehicleInputModifierDef> p_modifiers);
void pack_vehicle_wire(std::vector<net::VehicleStates> &r_out, sim::Tick p_tick, net::VehicleWire &&p_wire);
sim::Vec3 vehicle_capture_point(const sim::Vec3 &p_origin, const sim::vehicles::HullBox &p_box);

class ServerVehicles {
public:
	ServerVehicles();
	~ServerVehicles();

	core::Status configure(std::shared_ptr<const LevelVehicles> p_level,
			std::shared_ptr<const sim::StaticWorldShapes> p_shapes, float p_spawn_delay_modifier);
	bool on() const { return world_ != nullptr; }
	void restart();

	void spawn_due(sim::Tick p_tick, const sim::logic::RoundNatives *p_natives);
	std::vector<uint32_t> take_destroyed_spawners();
	std::optional<sim::Vec3> use(size_t p_slot, const sim::Command &p_command, const sim::SoldierState &p_soldier,
			const sim::SoldierMotor &p_motor, const VehicleRider &p_rider);
	void drive(size_t p_slot, const sim::Command &p_command);
	void leave(size_t p_slot);
	core::Status step(sim::Tick p_tick, uint64_t p_weapon_seed, const std::function<bool(uint8_t)> &p_bot);
	core::Status configure_weapons(std::shared_ptr<const sim::weapons::SurfaceMaterialTable> p_materials,
			const sim::weapons::Mechanics &p_mechanics);
	void resolve_weapons(sim::Tick p_tick, const sim::CollisionWorld &p_world,
			const sim::weapons::HitTargetProvider &p_targets, std::vector<sim::weapons::DamageEvent> &r_damage);
	void configure_damage(const sim::weapons::WeaponTable &p_soldier_table,
			std::span<const core::gameplay::WeaponDef> p_soldier_defs);
	void step_health(sim::Tick p_tick, std::span<const sim::Vec3> p_soldiers);
	void set_water(const sim::WaterSurface *p_water) { water_ = p_water; }
	void set_collision(const sim::CollisionWorld *p_world) { collision_ = p_world; }
	std::optional<uint16_t> enter_target(
			const sim::SoldierState &p_soldier, const sim::SoldierMotor &p_motor, const VehicleRider &p_rider) const;
	std::optional<uint16_t> stored_enter_target(size_t p_slot) const;
	std::vector<uint8_t> take_thrown_out();
	std::vector<std::pair<uint8_t, sim::Vec3>> take_put_out();
	void take_hits(Gunplay &r_gunplay, std::vector<sim::weapons::DamageEvent> &r_damage);
	void run_over(sim::Tick p_tick, size_t p_slot, std::span<const sim::ObstacleContact> p_contacts,
			const sim::SoldierState &p_soldier, const sim::MotorParams &p_motor);
	const sim::VehicleObstacles &obstacles() const { return obstacles_; }
	std::span<const sim::vehicles::VehicleTarget> targets() const { return targets_; }
	std::span<const sim::weapons::PackVehicle> pack_vehicles() const { return pack_vehicles_; }
	std::span<const sim::weapons::LockCandidate> lock_candidates() const { return lock_candidates_; }
	std::span<const sim::weapons::PainterSource> seat_painters() const { return seat_painters_; }
	std::span<const sim::weapons::SweepSource> seat_sweeps() const { return seat_sweeps_; }
	std::span<const sim::weapons::SweepSubject> sweep_subjects() const { return sweep_subjects_; }
	void set_lock_warnings(std::span<const LockWarned> p_warnings);
	uint8_t lock_warning_player(size_t p_vehicle) const;
	bool jammed(size_t p_vehicle) const;
	bool hidden_crew(size_t p_slot) const;
	const VehicleGunnery &gunnery() const { return gunnery_; }
	void end_gunnery_interval() { gunnery_.end_snapshot_interval(); }
	core::Transform hull(size_t p_vehicle) const;
	std::optional<float> health(size_t p_vehicle) const;

	std::optional<VehicleSeat> seat_of(size_t p_slot) const;
	std::optional<VehicleSeat> entry_choice(const sim::Vec3 &p_at, const VehicleRider &p_rider) const;
	bool seated(size_t p_slot) const { return seat_of(p_slot).has_value(); }
	std::optional<sim::Vec3> seat_position(size_t p_slot) const;
	std::optional<sim::Vec3> capture_point(size_t p_slot) const;
	std::optional<net::OwnSeatWeapon> own_seat_weapon(size_t p_slot) const;
	std::optional<sim::Vec3> exit_position(size_t p_slot, const sim::SoldierMotor &p_motor) const;

	void configure_scope(size_t p_viewers, bool p_scoped);
	void forget_viewer(size_t p_slot) { scope_.forget(p_slot); }
	std::vector<net::VehicleStates> wire_for(size_t p_slot, const GhostViewer &p_viewer, sim::Tick p_tick);
	const VehicleScopeStats &scope_stats() const { return scope_.stats(); }
	std::span<const ServerVehicle> vehicles() const { return vehicles_; }
	const LevelVehicles *level() const { return level_.get(); }
	const sim::VehicleWorld *world() const { return world_.get(); }
	sim::VehicleWorld *world() { return world_.get(); }
	const sim::WreckWorld *wreck_world() const { return wreck_world_.get(); }
	const ServerVehicleStats &stats() const { return stats_; }

private:
	std::optional<uint8_t> spawner_team(size_t p_spawner, const sim::logic::RoundNatives *p_natives) const;
	void vacate(const VehicleSeat &p_seat);
	void exit(const VehicleSeat &p_seat);
	void switch_seat(size_t p_slot, std::optional<uint8_t> p_wanted, const VehicleRider &p_rider);
	void take_seat(
			const VehicleSeat &p_seat, size_t p_slot, const VehicleRider &p_rider, const sim::SoldierMotor &p_motor);
	std::optional<sim::Vec3> human_use(size_t p_slot, const sim::Command &p_command, const sim::SoldierState &p_soldier,
			const sim::SoldierMotor &p_motor, const VehicleRider &p_rider);
	bool reachable(size_t p_vehicle, const EnterView &p_view, const VehicleRider &p_rider) const;
	bool clear_line(size_t p_vehicle, const sim::Vec3 &p_from, const sim::Vec3 &p_to) const;
	core::Status rebuild();
	void strike(const VehicleStrike &p_strike, Gunplay &r_gunplay);
	void kill_crew(size_t p_vehicle, const WreckCredit &p_credit, sim::weapons::SimTime p_time,
			std::vector<sim::weapons::DamageEvent> &r_damage);
	std::optional<WreckCredit> note_health_events(
			ServerVehicle &r_vehicle, uint8_t p_events, const VehicleCredit &p_hit);
	void explode(size_t p_vehicle, sim::Tick p_tick);
	float wreck_amount(const sim::weapons::DamageEvent &p_event, uint8_t p_hull_property) const;
	void push(const sim::weapons::ProjectileStepOutput &p_out, const sim::weapons::WeaponTable *p_table);
	void refresh_targets();
	void add_seat_sensors(size_t p_slot, const LevelVehicleKind &p_kind, const core::Transform &p_hull);
	void refresh_obstacles();
	net::VehicleWire wire_of(size_t p_vehicle, const sim::VehicleState &p_state) const;
	sim::Vec3 hull_centre(size_t p_vehicle) const;
	uint8_t hull_property(size_t p_vehicle) const;
	void gather(std::span<const sim::weapons::DamageEvent> p_events, const VehicleDamageSource &p_source,
			const sim::weapons::ProjectileStepOutput &p_out, bool p_soldier_weapon);

	std::shared_ptr<const LevelVehicles> level_;
	std::shared_ptr<const sim::StaticWorldShapes> shapes_;
	const sim::WaterSurface *water_ = nullptr;
	std::vector<uint8_t> thrown_out_;
	std::vector<std::pair<uint8_t, sim::Vec3>> put_out_;
	float modifier_ = 1.0f;
	std::unique_ptr<sim::VehicleWorld> world_;
	std::unique_ptr<sim::WreckWorld> wreck_world_;
	std::vector<ServerVehicle> vehicles_;
	std::array<uint8_t, net::kMaxSlots> use_held_{};
	std::array<uint8_t, net::kMaxSlots> seat_held_{};
	std::array<uint8_t, net::kMaxSlots> use_latch_{};
	std::array<sim::Tick, net::kMaxSlots> use_ready_{};
	std::array<uint16_t, net::kMaxSlots> enter_target_{};
	std::array<sim::Tick, net::kMaxSlots> enter_search_{};
	std::array<float, net::kMaxSlots> exit_grace_{};
	const sim::CollisionWorld *collision_ = nullptr;
	ServerVehicleStats stats_;
	VehicleGunnery gunnery_;
	VehicleDamageSource gunnery_source_;
	VehicleDamageSource soldier_source_;
	std::vector<uint8_t> kind_property_;
	std::vector<sim::vehicles::VehicleTarget> targets_;
	std::vector<sim::weapons::PackVehicle> pack_vehicles_;
	std::vector<sim::weapons::LockCandidate> lock_candidates_;
	struct SeatPainterDef {
		uint8_t weapon = 0;
		sim::weapons::LaserPainterDef painter;
	};
	std::vector<std::vector<SeatPainterDef>> kind_painters_;
	std::vector<sim::weapons::PainterSource> seat_painters_;
	std::vector<sim::weapons::SweepSource> seat_sweeps_;
	std::vector<sim::weapons::SweepSubject> sweep_subjects_;
	sim::Tick now_ = 0;
	std::vector<VehicleStrike> strikes_;
	std::vector<sim::weapons::DamageEvent> crew_kills_;
	std::vector<sim::weapons::DamageEvent> run_overs_;
	sim::VehicleObstacles obstacles_;
	std::vector<sim::weapons::DamageEvent> taken_;
	VehicleScope scope_;
	size_t scope_viewers_ = 0;
	bool scoped_ = true;
	std::vector<sim::VehicleState> sent_states_;
	std::optional<sim::Tick> sent_tick_;
	struct WreckBlast {
		size_t vehicle = 0;
		VehicleCredit credit;
		sim::Tick tick = 0;
		sim::Vec3 at{};
	};
	std::vector<WreckBlast> wrecks_;
	std::vector<uint32_t> destroyed_spawners_;
	std::shared_ptr<const sim::weapons::SurfaceMaterialTable> materials_;
	std::vector<std::optional<sim::weapons::ExplosionSimDef>> kind_explosion_;
	std::vector<std::optional<uint8_t>> kind_blast_property_;
};

}
