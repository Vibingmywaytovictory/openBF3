#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/result.h"
#include "bf3/sim/sim_types.h"
#include "bf3/sim/weapons/mechanics.h"
#include "bf3/sim/weapons/weapon_sim.h"
#include "bf3/sim/weapons/weapon_sim_def.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::sim {
class CollisionWorld;
}

namespace bf3::sim::weapons {

enum class GadgetKind : uint8_t {
	None = 0,
	Supply = 1,
	SpawnBeacon = 2,
	ExplosionPack = 3,
	LaserDesignator = 4,
	RadarSweep = 5
};
const char *gadget_kind_name(GadgetKind p_kind);
bool placed_on_ground(GadgetKind p_kind);

struct SupplyUnitDef {
	float radius = 0;
	float inc_speed = 0;
	float capacity = 0;
	float refill_speed = 0;
	bool infinite = false;

	bool active() const { return radius > 0.0f && inc_speed > 0.0f; }
	bool operator==(const SupplyUnitDef &) const = default;
};

struct AmmoPickupDef {
	int32_t amount = -1;
	float delay_multiplier = 1;
	bool auto_replenish = false;
	float auto_replenish_delay = 0;

	bool operator==(const AmmoPickupDef &) const = default;
};

struct ExplosionPackDef {
	bool remote_detonator = false;
	bool vehicle_detonation = false;
	float vehicle_radius = 0;
	float vehicle_delay_s = 0;
	bool soldier_detonation = false;
	float soldier_radius = 0;
	float soldier_angle_deg = 0;
	float soldier_min_speed = 0;
	float soldier_delay_s = 0;
	bool use_angle = false;

	bool operator==(const ExplosionPackDef &) const = default;
};

struct LaserPainterDef {
	LockingControllerSimDef controller;
	SimTime painted_time = 0;
	Vec3 origin{};
	bool always_active = false;

	bool operator==(const LaserPainterDef &) const = default;
};

struct RadarSweepDef {
	float radius = 0;
	SimTime interval = 0;
	float speed_threshold = 0;

	bool operator==(const RadarSweepDef &) const = default;
};

struct GadgetDef {
	std::string weapon;
	std::string projectile_type;
	GadgetKind kind = GadgetKind::None;
	uint16_t def = kNoWeapon;
	SupplyUnitDef healing;
	SupplyUnitDef ammo;
	bool team_specific = false;
	bool exclude_self = false;
	bool supply_soldiers = false;
	uint8_t max_count = 1;
	float max_attach_inclination_deg = 90;
	float ground_ray_m = 0;
	float ground_flatness = 0;
	float health = 0;
	bool destructible = false;
	bool receives_explosion_damage = false;
	float time_to_live_s = 0;
	float time_to_live_on_owner_gone_s = 0;
	ExplosionPackDef pack;
	LaserPainterDef painter;
	RadarSweepDef sweep;

	bool operator==(const GadgetDef &) const = default;
};

core::Result<AmmoPickupDef> read_ammo_pickup(const core::EbxResolver &p_db, std::string_view p_weapon);
core::Result<GadgetDef> read_gadget_def(const core::EbxResolver &p_db, std::string_view p_weapon);

// STAND-IN: a thrown bag falls at 9.81 m/s^2 and is lost after 10 s in flight. Settle: a note on the supply bag's flight.
inline constexpr float kGadgetGravity = 9.81f;
inline constexpr Tick kGadgetFlightTicks = 10u * kSimHz;
inline constexpr size_t kMaxDeployables = 512;
// STAND-IN: hand-picked lifts off a slide contact and above a pack for its blast. Settle: a note on the bag's
// slide and the pack blast origin.
inline constexpr float kGadgetSlideLift = 0.01f;
inline constexpr float kBlastEyeLift = 0.05f;
// SOURCE: notes R2-G4 C (pack checks each once its timer passes 0.2 s; a soldier within 1e-6 m trips a claymore).
inline constexpr double kPackCheckInterval = 0.2;
inline constexpr float kPackCloseTrigger = 1e-6f;
inline constexpr uint8_t kNoPackDriver = 0xFF;

struct Deployable {
	uint16_t id = 0;
	uint16_t def = kNoWeapon;
	uint8_t gadget = 0;
	uint8_t owner = 0;
	uint8_t team = 0;
	bool resting = false;
	uint16_t flight = 0;
	Tick deployed = 0;
	Vec3 position{};
	Vec3 velocity{};
	float healing_points = 0;
	float ammo_points = 0;
	float health = 0;
	bool owner_gone = false;
	bool owner_left = false;
	Tick owner_gone_tick = 0;
	Vec3 facing{ 0, 0, 1 };
	Vec3 normal{ 0, 1, 0 };
	float armed_s = 0;
	float vehicle_check_s = 0;
	float soldier_check_s = 0;
	bool detonating = false;
};

enum class DeployOutcome : uint8_t { Thrown = 0, Placed = 1, NoGround = 2, Steep = 3, NotGadget = 4, Full = 5 };

struct GadgetThrow {
	uint16_t def = kNoWeapon;
	uint8_t owner = 0;
	uint8_t team = 0;
	Tick tick = 0;
	Vec3 origin{};
	Vec3 direction{};
	Vec3 launch_velocity{};
};

struct SupplyReceiver {
	uint8_t slot = 0;
	uint8_t team = 0;
	bool alive = false;
	Vec3 position{};
};

struct SupplyGrant {
	float health = 0;
	float ammo = 0;
};

struct PackSoldier {
	uint8_t slot = 0;
	uint8_t team = 0;
	Vec3 position{};
	float speed = 0;
};

struct PackVehicle {
	uint8_t driver_team = 0;
	Vec3 centre{};
	Vec3 position{};
	Vec3 velocity{};
	float min_speed_for_mine = 0;
	uint8_t driver = kNoPackDriver;
};

bool soldier_trips(const ExplosionPackDef &p_pack, const Deployable &p_mine, const PackSoldier &p_soldier);
bool vehicle_trips(const ExplosionPackDef &p_pack, const Deployable &p_mine, const PackVehicle &p_vehicle);

bool supplies(const GadgetDef &p_gadget, const Deployable &p_bag, const SupplyReceiver &p_receiver, bool p_healing);

struct GadgetFieldStats {
	uint64_t thrown = 0, placed = 0, landed = 0, no_ground = 0, steep = 0, full = 0, replaced = 0, lost = 0,
			 removed = 0;
	uint64_t slides = 0;
	uint64_t damaged = 0, destroyed = 0, expired = 0, orphaned = 0;
	uint64_t soldier_trips = 0, vehicle_trips = 0, remote = 0, detonated = 0;
};

Vec3 shot_frame_vector(const Vec3 &p_direction, const Vec3 &p_local);

class GadgetField {
public:
	GadgetField() = default;
	explicit GadgetField(std::vector<GadgetDef> p_defs);

	const GadgetDef *gadget_of(uint16_t p_def) const;
	std::span<const GadgetDef> defs() const { return defs_; }

	DeployOutcome deploy(const GadgetThrow &p_throw, const CollisionWorld *p_world, uint16_t *r_id = nullptr);
	void step(const CollisionWorld &p_world);
	void supply(std::span<const SupplyReceiver> p_receivers, float p_seconds, std::span<SupplyGrant> r_grants);
	size_t remove_owner(uint8_t p_owner);
	size_t owner_gone(uint8_t p_owner, Tick p_tick);
	size_t orphan_packs(uint8_t p_owner, Tick p_tick);
	size_t expire(Tick p_tick);
	bool damage(uint16_t p_id, float p_amount, bool p_explosion);
	size_t blast(const ExplosionSimDef &p_explosion, BlastFalloff p_falloff, const Vec3 &p_at, const Vec3 &p_normal,
			const CollisionWorld *p_occluders, uint8_t p_spared_team = 0);
	bool remove(uint16_t p_id);
	void clear();

	void arm_packs(std::span<const PackSoldier> p_soldiers, std::span<const PackVehicle> p_vehicles, float p_dt);
	size_t remote_detonate(uint8_t p_owner, uint16_t p_def);
	std::vector<Deployable> take_detonating();

	std::span<const Deployable> live() const { return live_; }
	const Deployable *find(uint16_t p_id) const;
	const GadgetFieldStats &stats() const { return stats_; }
	uint64_t revision() const { return revision_; }

private:
	uint16_t next_id();
	void erase_at(size_t p_index);

	std::vector<GadgetDef> defs_;
	std::vector<Deployable> live_;
	uint16_t next_id_ = 1;
	uint64_t revision_ = 0;
	GadgetFieldStats stats_;
};

LockAim painter_aim(const LaserPainterDef &p_painter, const Deployable &p_designator);

struct PaintedTarget {
	uint32_t id = kNoLockTarget;
	SimTime until = 0;
};

inline constexpr uint32_t kVehicleSensorKeyBase = 0x10000u;
inline constexpr uint32_t kVehicleSensors = 8u;

constexpr uint32_t vehicle_sensor_key(uint32_t p_vehicle, uint32_t p_sensor) {
	return kVehicleSensorKeyBase + p_vehicle * kVehicleSensors + p_sensor;
}

struct PainterSource {
	uint32_t key = 0;
	LaserPainterDef painter;
	LockAim aim;
};

class LaserPainters {
public:
	void step(std::span<const GadgetDef> p_defs, std::span<const Deployable> p_live,
			std::span<const LockCandidate> p_candidates, const CollisionWorld *p_world, SimTime p_now,
			LockStepStats *r_stats = nullptr);
	void step(std::span<const GadgetDef> p_defs, std::span<const Deployable> p_live,
			std::span<const PainterSource> p_seats, std::span<const LockCandidate> p_candidates,
			const CollisionWorld *p_world, SimTime p_now, LockStepStats *r_stats = nullptr);
	bool painted(uint32_t p_id, SimTime p_now) const;
	void mark(std::span<LockCandidate> r_candidates, SimTime p_now) const;
	const LockState *lock_of(uint32_t p_designator) const;
	std::span<const PaintedTarget> painted() const { return painted_; }
	void clear();

private:
	struct Designator {
		uint32_t id = 0;
		LockState lock;
	};
	std::vector<Designator> designators_;
	std::vector<PaintedTarget> painted_;
	std::vector<PainterSource> sources_;
};

enum class SweepKind : uint8_t { Soldier = 0, Vehicle = 1 };

struct SweepSubject {
	uint8_t slot = 0;
	uint8_t team = 0;
	Vec3 position{};
	float speed = 0;
	SweepKind kind = SweepKind::Soldier;
	uint16_t vehicle = 0;
};

struct SweepHit {
	uint8_t target = 0;
	uint8_t owner = 0;
	uint32_t sensor = 0;
	SweepKind kind = SweepKind::Soldier;
	uint16_t vehicle = 0;
};

struct SweepSource {
	uint32_t key = 0;
	RadarSweepDef sweep;
	Vec3 position{};
	uint8_t team = 0;
	uint8_t owner = 0;
};

bool sweeps(const RadarSweepDef &p_sweep, const Deployable &p_sensor, const SweepSubject &p_subject);
bool sweeps(const RadarSweepDef &p_sweep, const Vec3 &p_position, uint8_t p_team, const SweepSubject &p_subject);

class RadarSweeps {
public:
	void step(std::span<const GadgetDef> p_defs, std::span<const Deployable> p_live,
			std::span<const SweepSubject> p_subjects, std::vector<SweepHit> &r_hits);
	void step(std::span<const GadgetDef> p_defs, std::span<const Deployable> p_live,
			std::span<const SweepSource> p_seats, std::span<const SweepSubject> p_subjects,
			std::vector<SweepHit> &r_hits);
	uint64_t sweep_count() const { return sweeps_; }
	void clear() {
		sensors_.clear();
		sources_.clear();
	}

private:
	struct Sensor {
		uint32_t id = 0;
		SimTime timer = 0;
	};
	std::vector<Sensor> sensors_;
	std::vector<SweepSource> sources_;
	uint64_t sweeps_ = 0;
};

struct AmmoRefillState {
	std::array<float, kMaxWeaponSlots> progress{};
	std::array<Tick, kMaxWeaponSlots> low_since{};
	std::array<int32_t, kMaxWeaponSlots> caps{};
};

void arm_ammo_refill(AmmoRefillState &r_state, const SoldierWeaponsState &p_weapons);

int32_t refill_ammo(SoldierWeaponsState &r_weapons, const WeaponTable &p_table,
		std::span<const AmmoPickupDef> p_pickups, float p_points, AmmoRefillState &r_state);

int32_t replenish_ammo(SoldierWeaponsState &r_weapons, const WeaponTable &p_table,
		std::span<const AmmoPickupDef> p_pickups, Tick p_tick, AmmoRefillState &r_state);

}
