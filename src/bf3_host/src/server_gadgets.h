#pragma once

#include "bf3/host/gadgets.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/soldier_state.h"
#include "bf3/sim/weapons/ballistics.h"
#include "bf3/sim/weapons/gadgets.h"
#include "bf3/sim/weapons/guidance.h"
#include "bf3/sim/weapons/locking.h"
#include "bf3/sim/weapons/weapon_sim.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace bf3::host {

struct GunplayLevel;
class SquadTable;

struct GadgetSoldier {
	sim::SoldierState *state = nullptr;
	sim::weapons::SoldierWeaponsState *weapons = nullptr;
	uint8_t team = 0;
};

class ServerGadgets {
public:
	ServerGadgets(const GunplayLevel &p_level, std::shared_ptr<const sim::weapons::WeaponTable> p_table);

	bool is_gadget(uint16_t p_def) const { return field_.gadget_of(p_def) != nullptr; }
	sim::weapons::DeployOutcome deploy(const sim::weapons::ShotEvent &p_shot, uint8_t p_team, sim::Tick p_tick,
			const sim::CollisionWorld *p_world);
	void armed(uint8_t p_slot, const sim::weapons::SoldierWeaponsState &p_weapons);
	void step(sim::Tick p_tick, const sim::CollisionWorld *p_world, std::span<const GadgetSoldier> p_soldiers,
			float p_max_health);
	void blast(std::span<const sim::weapons::DetonationEvent> p_detonations, const sim::CollisionWorld *p_world,
			std::span<const uint8_t> p_teams, bool p_friendly_fire);
	void detonator(uint8_t p_slot, uint16_t p_def, bool p_pressed);
	void detonate_packs(sim::Tick p_tick, std::span<const sim::SoldierState> p_states, std::span<const uint8_t> p_teams,
			std::span<const sim::weapons::PackVehicle> p_vehicles, const sim::CollisionWorld &p_world,
			const sim::weapons::HitTargetProvider &p_targets, sim::weapons::ProjectileStepOutput &r_out);
	void forget(uint8_t p_slot);
	void owner_left(uint8_t p_slot);
	void owner_died(uint8_t p_slot, sim::Tick p_tick);
	bool ownerless(uint32_t p_shot_index) const;
	void clear();

	void set_lock_candidates(std::span<const sim::weapons::LockCandidate> p_candidates);
	void set_seat_painters(std::span<const sim::weapons::PainterSource> p_seats);
	void set_seat_sweeps(std::span<const sim::weapons::SweepSource> p_seats);
	void set_vehicle_sweep_subjects(std::span<const sim::weapons::SweepSubject> p_vehicles);
	bool aim_lock(uint8_t p_slot, uint8_t p_team, uint16_t p_def, uint8_t p_variant, const sim::Vec3 &p_eye,
			const sim::Vec3 &p_forward, bool p_zoom, const sim::CollisionWorld *p_world);
	uint32_t launch_target(uint8_t p_slot, uint16_t p_def, uint8_t p_variant);
	void reset_lock(uint8_t p_slot);
	const sim::weapons::WeaponLockState &lock(uint8_t p_slot) const;
	const sim::weapons::GuidanceTargets &guidance() const { return guidance_; }
	const sim::weapons::LaserPainters &painters() const { return painters_; }
	std::vector<sim::weapons::SweepHit> take_sweep_hits() { return std::exchange(sweep_hits_, {}); }
	std::vector<LockWarned> take_lock_warnings() { return std::exchange(lock_warnings_, {}); }

	std::optional<sim::Vec3> squad_beacon(uint8_t p_slot, uint8_t p_team, const SquadTable *p_squads) const;
	std::span<const sim::weapons::Deployable> live() const { return field_.live(); }
	uint64_t revision() const { return field_.revision(); }
	const GadgetStats &stats() const;

private:
	struct PendingBlast {
		sim::weapons::DetonationEvent event;
		bool owner_left = false;
		float delay = 0;
		float elapsed = 0;
	};

	void paint(const sim::CollisionWorld *p_world);

	const GunplayLevel *level_ = nullptr;
	std::shared_ptr<const sim::weapons::WeaponTable> table_;
	sim::weapons::GadgetField field_;
	std::array<sim::weapons::AmmoRefillState, net::kMaxSlots> refill_{};
	std::vector<sim::weapons::SupplyReceiver> receivers_;
	std::vector<sim::weapons::SupplyGrant> grants_;
	std::vector<uint8_t> receiver_slots_;
	std::vector<sim::weapons::PackSoldier> pack_soldiers_;
	std::vector<sim::weapons::PackVehicle> pack_vehicles_;
	std::array<bool, net::kMaxSlots> detonator_held_{};
	std::vector<PendingBlast> pending_;
	std::vector<uint32_t> ownerless_;
	std::array<sim::weapons::WeaponLockState, net::kMaxSlots> locks_{};
	std::array<uint16_t, net::kMaxSlots> lock_defs_{};
	LockGuidance guidance_;
	sim::weapons::LaserPainters painters_;
	std::vector<sim::weapons::PainterSource> seat_painters_;
	std::vector<sim::weapons::LockCandidate> marked_;
	sim::weapons::RadarSweeps sweeps_;
	std::vector<sim::weapons::SweepSource> seat_sweeps_;
	std::vector<sim::weapons::SweepSubject> sweep_subjects_;
	std::vector<sim::weapons::SweepSubject> vehicle_subjects_;
	std::vector<sim::weapons::SweepHit> sweep_hits_;
	std::vector<LockWarned> lock_warnings_;
	mutable GadgetStats stats_;
	sim::Tick tick_ = 0;
};

std::optional<net::OwnLock> own_lock_wire(const sim::weapons::WeaponLockState &p_lock);

// STAND-IN: a client's resting deployables are rechecked against its ghost scope every 30 ticks. Settle: a note on the
// ghost manager's update rates.
inline constexpr sim::Tick kDeployableScopeTicks = 30;
inline constexpr uint32_t kPackShotIndex = 0x80000000u;
inline constexpr size_t kMaxLockWarnings = 2u * net::kMaxSlots;
inline constexpr size_t kPackBlastWork = 1u << 16;

struct DeployableSyncStats {
	uint64_t messages = 0, added = 0, removed = 0, out_of_scope = 0;
};

class DeployableSync {
public:
	void configure(size_t p_slots, bool p_scoped);
	void reset(size_t p_slot);
	std::optional<std::vector<uint8_t>> update(size_t p_slot, uint8_t p_team, const sim::Vec3 &p_position,
			std::span<const sim::weapons::Deployable> p_live, uint64_t p_revision, sim::Tick p_tick);
	const DeployableSyncStats &stats() const { return stats_; }

private:
	struct Viewer {
		std::vector<uint16_t> known;
		uint64_t revision = UINT64_MAX;
		sim::Tick checked = 0;
	};
	std::vector<Viewer> viewers_;
	bool scoped_ = true;
	DeployableSyncStats stats_;
};

}
