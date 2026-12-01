// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotSubObjects.h @c47317b
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <cstdint>

namespace bf3::ai {

class InformationManager;

// WHY: the pin leaves the weapon, the correction-shot flag and the maximum height unset; they start at 0 here so no
// read of them is undefined.
struct FireCorrectionData {
	void new_target(uint32_t p_handle, const InformationManager &p_information);

	int weapon = 0;
	bool target_new = true;
	bool needs_correction = true;
	bool correction_shot_out = false;
	Vec3 fired_target{};
	Vec3 missed_position{};
	Vec3 aim_direction{};
	Vec3 correction{};
	Vec3 predicted_target{};
	double miss_time = 0.0;
	const AiObject *shot_target = nullptr;
	bool passed = false;
	bool passed_reported = false;
	Vec3 projectile_pre_point{};
	Vec3 projectile_post_point{};
	Vec3 projectile_target_point{};
	float projectile_max_height = 0.0f;
};

}
