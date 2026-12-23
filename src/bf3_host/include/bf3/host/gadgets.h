#pragma once

#include "bf3/sim/weapons/gadgets.h"
#include "bf3/sim/weapons/guidance.h"
#include "bf3/sim/weapons/locking.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bf3::host {

struct GadgetStats {
	uint64_t deploys = 0;
	uint64_t refused = 0;
	uint64_t heal_ticks = 0;
	double healed = 0;
	uint64_t ammo_ticks = 0;
	uint64_t rounds_refilled = 0;
	uint64_t rounds_replenished = 0;
	uint64_t forgotten = 0;
	uint64_t remote_detonations = 0;
	uint64_t pack_detonations = 0;
	uint64_t lock_samples = 0;
	uint64_t lock_candidates = 0;
	uint64_t lock_rays = 0;
	uint64_t locks_gained = 0;
	uint64_t guided_launches = 0;
	uint64_t paint_samples = 0;
	uint64_t painted_candidates = 0;
	uint64_t radar_sweeps = 0;
	uint64_t sweep_hits = 0;
	std::array<uint64_t, 5> lock_warnings{};
	sim::weapons::GadgetFieldStats field;
};

struct LockWarned {
	sim::weapons::LockWarningEvent event;
	uint8_t player = 0;
};

// SOURCE: notes R22-SS-drivers2 Rule 4c (the four lock-event senders select the event player from the target warning
// component's PlayerType: WPTVictim 0 the caller-passed player, WPTInflictor 1 the owner's first-entry occupant or none).
uint8_t select_lock_warning_player(int32_t p_player_type, uint8_t p_caller, std::span<const uint8_t> p_occupants);

struct LevelVehicleKind;

class LockGuidance final : public sim::weapons::GuidanceTargets {
public:
	void set(std::span<const sim::weapons::LockCandidate> p_candidates);
	std::span<const sim::weapons::LockCandidate> candidates() const { return candidates_; }
	std::optional<sim::weapons::GuidanceTarget> guidance_target(uint32_t p_id) const override;
	bool runs_seekers() const override { return seekers_; }
	void run_seekers(bool p_on) { seekers_ = p_on; }
	std::span<const sim::weapons::LockCandidate> seeker_candidates() const override { return candidates_; }

private:
	std::vector<sim::weapons::LockCandidate> candidates_;
	bool seekers_ = false;
};

sim::weapons::LockCandidate lock_candidate_of(const LevelVehicleKind &p_kind, uint16_t p_spawner, uint8_t p_team,
		const sim::Vec3 &p_com, const std::array<float, 4> &p_rotation, bool p_occupied);

uint64_t gadget_defs_hash(
		std::span<const sim::weapons::GadgetDef> p_gadgets, std::span<const sim::weapons::AmmoPickupDef> p_pickups);

}
