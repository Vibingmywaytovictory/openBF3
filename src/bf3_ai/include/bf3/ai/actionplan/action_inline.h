// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPActionInline.h, AIPlanInterpreter/VehicleControlInline.h and
// Code/BF2/Math/Vec3.cpp (rotateXZ) @c47317b
#pragma once

#include "bf3/ai/actionplan/statement.h"
#include "bf3/ai/knowledge/ai_object.h"
#include "bf3/ai/knowledge/handle_pool.h"
#include "bf3/ai/knowledge/information_factory.h"

#include <cmath>

namespace bf3::ai {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPActionInline.h @c47317b (FLT_EPSILON, and the Vec2
// normalise's FLT_EPSILON squared zero test).
inline constexpr float kNormaliseEpsilon = 1.1920929e-07f;
inline constexpr float kVec2ZeroSq = 1.4210855e-14f;

inline void normalize(Vec3 &r_v) {
	const float lsq = r_v.x * r_v.x + r_v.y * r_v.y + r_v.z * r_v.z;
	if (std::fabs(1.0f - lsq) < kNormaliseEpsilon) {
		return;
	}
	if (std::fabs(lsq) < kNormaliseEpsilon) {
		r_v = Vec3{};
		return;
	}
	const float inverse = 1.0f / std::sqrt(lsq);
	r_v.x *= inverse;
	r_v.y *= inverse;
	r_v.z *= inverse;
}

inline void normalize(Vec2 &r_v) {
	const float lsq = r_v.x * r_v.x + r_v.y * r_v.y;
	if (std::fabs(lsq - 1.0f) < kNormaliseEpsilon) {
		return;
	}
	if (std::fabs(lsq) < kVec2ZeroSq) {
		r_v = Vec2{};
		return;
	}
	const float inverse = 1.0f / std::sqrt(lsq);
	r_v.x *= inverse;
	r_v.y *= inverse;
}

inline Vec3 rotate_xz(const Vec3 &p_in, float p_radians) {
	const float c = std::cos(p_radians);
	const float s = std::sin(p_radians);
	return { p_in.x * c - p_in.z * s, 0.0f, s * p_in.x + c * p_in.z };
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPActionInline.h @c47317b (info: the information manager's
// handle lookup).
inline Information *plan_information(const PlanBot &p_bot, uint32_t p_handle) {
	const InformationManager *const information = p_bot.information();
	if (information == nullptr || (p_handle & kHandleIndexMask) == 0) {
		return nullptr;
	}
	return information->information(p_handle);
}
}
