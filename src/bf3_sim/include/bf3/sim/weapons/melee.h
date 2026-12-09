#pragma once

#include "bf3/core/result.h"
#include "bf3/sim/sim_types.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>

namespace bf3::core::gameplay {
struct SoldierDef;
}

namespace bf3::sim::weapons {

// SOURCE: notes R3-A8 and R16-WH-melee constants (the 0.75 facing cosine, the 1 m ray lift, at most 5 rays per
// update, the server's +0.5 m range slack, the 0.5 slash cone cosine).
inline constexpr float kMeleeFacingCos = 0.75f;
inline constexpr float kMeleeRayLift = 1.0f;
inline constexpr uint32_t kMeleeRaysPerUpdate = 5;
inline constexpr float kMeleeServerRangeSlack = 0.5f;
inline constexpr float kMeleeSlashConeCos = 0.5f;

struct MeleeParams {
	bool present = false;
	float trigger_delay = 0;
	float defend_window = 0;
	float kill_delay = 0;
	float end_delay = 0;
	float invalid_zone_deg = 0;
	float attack_distance = 0;
	float max_height_difference = 0;
	float kill_damage = 0;
	bool enable_abort = false;

	constexpr bool operator==(const MeleeParams &) const = default;
};

core::Result<MeleeParams> make_melee_params(const core::gameplay::SoldierDef &p_soldier);

struct MeleeSoldier {
	Vec3 feet{};
	Vec3 forward{ 0, 0, 1 };
	uint8_t team = 0;
	bool alive = true;
	bool on_ground = true;
	bool prone = false;
};

bool takedown_candidate(const MeleeParams &p_params, const MeleeSoldier &p_attacker, const MeleeSoldier &p_victim);
bool takedown_resolves(const MeleeParams &p_params, const MeleeSoldier &p_attacker, const MeleeSoldier &p_victim);

bool takedown_in_server_range(const MeleeParams &p_params, const Vec3 &p_weapon_point, const Vec3 &p_victim_box_centre);

namespace melee_state {
inline constexpr uint8_t kStarted = 0;
inline constexpr uint8_t kTriggered = 1;
inline constexpr uint8_t kDefended = 2;
inline constexpr uint8_t kKilled = 3;
}

struct MeleeAction {
	float t = 0;
	uint8_t state = melee_state::kStarted;
};

struct MeleeStep {
	bool triggered = false;
	bool kill = false;
	bool ended = false;
	bool aborted = false;
	float sequence_time = -1;
};

MeleeStep step_melee_action(
		MeleeAction &r_action, const MeleeParams &p_params, float p_dt, bool p_attacker_alive, bool p_victim_alive);

struct SlashCandidate {
	uint32_t id = 0;
	uint8_t team = 0;
	Vec3 box_centre{};
};

float slash_radius(float p_time_to_live, const Vec3 &p_initial_speed);

using SlashRayReaches = std::function<bool(uint32_t p_id, const Vec3 &p_from, const Vec3 &p_to)>;

std::optional<uint32_t> slash_victim(const Vec3 &p_weapon_point, const Vec3 &p_forward, float p_radius, uint8_t p_team,
		std::span<const SlashCandidate> p_candidates, const SlashRayReaches &p_reaches);

}
