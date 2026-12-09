#pragma once

#include "bf3/core/result.h"
#include "bf3/sim/sim_types.h"

#include <cstdint>
#include <functional>

namespace bf3::core::gameplay {
struct SoldierDef;
}

namespace bf3::sim {
class CollisionWorld;
}

namespace bf3::sim::weapons {

// SOURCE: notes R16-WH-bipod constants (prone reach, lift, prone ground ray, push past the face, swing steps per
// 180 degrees of MaxYaw, the swing angle and length factors, the input and delay epsilons).
inline constexpr float kSupportProneReach = 0.6f;
inline constexpr float kSupportLift = 0.2f;
inline constexpr float kSupportProneGroundRay = 0.4f;
inline constexpr float kSupportFacePush = 0.11f;
inline constexpr int32_t kSupportSwingStepsPer180 = 12;
inline constexpr float kSupportSwingAngleFactor = 1.5f;
inline constexpr float kSupportSwingLengthFactor = 1.5f;
inline constexpr float kSupportEpsilon = 1e-6f;

struct SupportRays {
	float above_offset = 0;
	float above_length = 0;
	float below_offset = 0;
	float below_length = 0;

	constexpr bool operator==(const SupportRays &) const = default;
};

struct SupportedShootingParams {
	bool present = false;
	SupportRays stand;
	SupportRays crouch;
	float max_yaw_deg = 0;
	bool disable_firing_while_deploying = false;

	constexpr bool operator==(const SupportedShootingParams &) const = default;
};

core::Result<SupportedShootingParams> make_supported_shooting_params(const core::gameplay::SoldierDef &p_soldier);

struct SupportProbe {
	bool found = false;
	Vec3 point{};
	float distance = 0;
	float yaw_left_deg = 0;
	float yaw_right_deg = 0;

	constexpr bool operator==(const SupportProbe &) const = default;
};

struct SupportSwing {
	bool accepted = false;
	float left_deg = 0;
	float right_deg = 0;
};

using SupportRayBlocked = std::function<bool(const Vec3 &p_from, const Vec3 &p_to)>;

int32_t support_swing_steps(float p_max_yaw_deg);
SupportSwing support_swing(const Vec3 &p_support_lifted, const Vec3 &p_soldier_lifted, float p_max_yaw_deg,
		const SupportRayBlocked &p_blocked);

struct SupportFrame {
	Vec3 feet{};
	float yaw = 0;
	float reference_height = 0;
	Pose pose = Pose::Stand;
};

SupportProbe probe_support(const CollisionWorld &p_world, uint32_t p_mask, const SupportedShootingParams &p_params,
		const SupportFrame &p_frame);

namespace support_flags {
inline constexpr uint8_t kWanted = 1u << 0;
inline constexpr uint8_t kSupported = 1u << 1;
inline constexpr uint8_t kDeployDown = 1u << 2;
}

struct SupportState {
	float progress = 0;
	Vec3 point{};
	float distance = 0;
	float yaw_left_deg = 0;
	float yaw_right_deg = 0;
	float deploy_yaw = 0;
	uint8_t flags = 0;
	Pose pose = Pose::Stand;

	constexpr bool wanted() const { return (flags & support_flags::kWanted) != 0; }
	constexpr bool supported() const { return (flags & support_flags::kSupported) != 0; }
	constexpr bool operator==(const SupportState &) const = default;
};

struct SupportInput {
	bool allowed = false;
	bool on_ground = true;
	bool deploy_down = false;
	bool moving = false;
	bool jump_pressed = false;
	bool weapon_changed = false;
	Pose pose = Pose::Stand;
	float yaw = 0;
	float delay_stand = 0;
	float delay_prone = 0;
	float dt = 0;
	SupportProbe probe;
};

void step_supported_shooting(SupportState &r_state, const SupportInput &p_input);

}
