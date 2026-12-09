#include "bf3/sim/weapons/supported_shooting.h"

#include "bf3/core/gameplay/soldier_def.h"
#include "bf3/sim/collision_world.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

namespace bf3::sim::weapons {

namespace {

constexpr float kDegToRad = 0.017453292519943295f;

Vec3 rotate_about_up(const Vec3 &p_v, float p_degrees) {
	const float a = p_degrees * kDegToRad;
	const float c = std::cos(a);
	const float s = std::sin(a);
	return { p_v.x * c + p_v.z * s, p_v.y, -p_v.x * s + p_v.z * c };
}

// WHY: notes R16-WH-bipod Side sends the support point, limits and yaw only while wanted or supported, so a record
// that is neither keeps none of them and a server state read from the wire is the state it was made from.
void clear_idle(SupportState &r_state) {
	if (r_state.wanted() || r_state.supported()) {
		return;
	}
	r_state.point = Vec3{};
	r_state.distance = 0.0f;
	r_state.yaw_left_deg = 0.0f;
	r_state.yaw_right_deg = 0.0f;
	r_state.deploy_yaw = 0.0f;
}

Vec3 lifted(const Vec3 &p_v, float p_height) {
	return { p_v.x, p_v.y + p_height, p_v.z };
}

std::optional<StaticHit> first_hit(
		const CollisionWorld &p_world, uint32_t p_mask, const Vec3 &p_from, const Vec3 &p_to) {
	StaticHit hit;
	if (!p_world.ray(p_from, core::vec::sub(p_to, p_from), p_mask, &hit)) {
		return std::nullopt;
	}
	return hit;
}

bool rays_ok(const SupportRays &p_rays) {
	const auto finite = [](float p_v) { return std::isfinite(p_v) && std::fabs(p_v) <= 10.0f; };
	return finite(p_rays.above_offset) && finite(p_rays.below_offset) && finite(p_rays.above_length) &&
			finite(p_rays.below_length) && p_rays.above_length > 0.0f && p_rays.below_length > 0.0f;
}

SupportRays rays_of(const core::gameplay::SupportRaysDef &p_def) {
	return { p_def.above_offset, p_def.above_length, p_def.below_offset, p_def.below_length };
}

SupportProbe accept(const Vec3 &p_support, const Vec3 &p_soldier_lifted, float p_distance, float p_max_yaw_deg,
		const SupportRayBlocked &p_blocked) {
	SupportProbe out;
	const SupportSwing swing =
			support_swing(lifted(p_support, kSupportLift), p_soldier_lifted, p_max_yaw_deg, p_blocked);
	if (!swing.accepted) {
		return out;
	}
	out.found = true;
	out.point = p_support;
	out.distance = p_distance;
	out.yaw_left_deg = swing.left_deg;
	out.yaw_right_deg = swing.right_deg;
	return out;
}

}

core::Result<SupportedShootingParams> make_supported_shooting_params(const core::gameplay::SoldierDef &p_soldier) {
	SupportedShootingParams out;
	if (!p_soldier.supported_shooting) {
		return out;
	}
	const core::gameplay::SupportedShootingDef &d = *p_soldier.supported_shooting;
	out.stand = rays_of(d.stand);
	out.crouch = rays_of(d.crouch);
	out.max_yaw_deg = d.max_yaw;
	if (!rays_ok(out.stand) || !rays_ok(out.crouch)) {
		return core::make_error("SupportedShootingCommonData: Stand or Crouch rays out of range");
	}
	if (!std::isfinite(out.max_yaw_deg) || std::fabs(out.max_yaw_deg) > 180.0f) {
		return core::make_error("SupportedShootingCommonData.AimingConstraints.MaxYaw " +
				std::to_string(out.max_yaw_deg) + " is outside -180..180");
	}
	if (!d.disable_firing_while_deploying) {
		return core::make_error("InputConfigurationAsset.DisableFiringWhileDeployingBipod is missing");
	}
	out.disable_firing_while_deploying = *d.disable_firing_while_deploying;
	out.present = true;
	return out;
}

int32_t support_swing_steps(float p_max_yaw_deg) {
	const float steps = std::round(std::fabs(p_max_yaw_deg) / 180.0f * float(kSupportSwingStepsPer180));
	return std::clamp(int32_t(steps), int32_t(1), kSupportSwingStepsPer180);
}

SupportSwing support_swing(const Vec3 &p_support_lifted, const Vec3 &p_soldier_lifted, float p_max_yaw_deg,
		const SupportRayBlocked &p_blocked) {
	const int32_t n = support_swing_steps(p_max_yaw_deg);
	const float step = std::fabs(p_max_yaw_deg) / float(n);
	const Vec3 v = core::vec::scale(core::vec::sub(p_support_lifted, p_soldier_lifted), kSupportSwingLengthFactor);
	SupportSwing out;
	for (const int32_t side : { 1, -1 }) {
		float limit = 0.0f;
		for (int32_t i = 1; i <= n; ++i) {
			const float signed_step = float(side * i);
			const Vec3 turned = rotate_about_up(v, -(signed_step * step * kSupportSwingAngleFactor));
			if (p_blocked(p_support_lifted, core::vec::sub(p_support_lifted, turned))) {
				break;
			}
			limit = signed_step * step;
		}
		(side > 0 ? out.right_deg : out.left_deg) = limit;
	}
	out.accepted = out.left_deg != out.right_deg;
	return out;
}

SupportProbe probe_support(const CollisionWorld &p_world, uint32_t p_mask, const SupportedShootingParams &p_params,
		const SupportFrame &p_frame) {
	if (!p_params.present) {
		return {};
	}
	const Vec3 forward{ std::sin(p_frame.yaw), 0.0f, std::cos(p_frame.yaw) };
	const Vec3 reference = lifted(p_frame.feet, p_frame.reference_height);
	const SupportRayBlocked blocked = [&](const Vec3 &p_from, const Vec3 &p_to) {
		return p_world.ray_any(p_from, core::vec::sub(p_to, p_from), p_mask);
	};
	const auto forward_ray = [&](float p_height, float p_length) {
		const Vec3 from = lifted(reference, p_height);
		return first_hit(p_world, p_mask, from, core::vec::add(from, core::vec::scale(forward, p_length)));
	};
	if (p_frame.pose == Pose::Prone) {
		// SOURCE: notes R16-WH-bipod checker (the prone probe first refuses when the Stand above-ray hits).
		if (forward_ray(p_params.stand.above_offset, p_params.stand.above_length)) {
			return {};
		}
		const Vec3 support = core::vec::add(p_frame.feet, core::vec::scale(forward, kSupportProneReach));
		const Vec3 lift = lifted(support, kSupportLift);
		// INFERRED: every surface supports; the "no-support" hit flag's source is not identified. Settle: R16-WH-bipod.
		if (!first_hit(p_world, p_mask, lift, lifted(lift, -kSupportProneGroundRay))) {
			return {};
		}
		return accept(support, lifted(p_frame.feet, kSupportLift), kSupportProneReach, p_params.max_yaw_deg, blocked);
	}
	const SupportRays &rays = p_frame.pose == Pose::Crouch ? p_params.crouch : p_params.stand;
	if (forward_ray(rays.above_offset, rays.above_length)) {
		return {};
	}
	const std::optional<StaticHit> face = forward_ray(rays.below_offset, rays.below_length);
	if (!face) {
		return {};
	}
	const Vec3 past = core::vec::add(face->position, core::vec::scale(forward, kSupportFacePush));
	const Vec3 top_from{ past.x, reference.y + rays.above_offset, past.z };
	StaticHit top_hit;
	if (!p_world.ray_on(top_from, core::vec::sub(past, top_from), p_mask, *face, &top_hit)) {
		return {};
	}
	// INFERRED: the swing returns towards the lifted probe reference, as for prone it returns to the lifted soldier
	// point. Settle: R16-WH-bipod's unidentified probe reference.
	return accept(top_hit.position, lifted(reference, kSupportLift),
			core::vec::horizontal_distance(top_hit.position, p_frame.feet), p_params.max_yaw_deg, blocked);
}

void step_supported_shooting(SupportState &r_state, const SupportInput &p_input) {
	const bool pressed = p_input.deploy_down && (r_state.flags & support_flags::kDeployDown) == 0;
	// INFERRED: R16-WH-bipod A3's soldier queries and its checker's at-once clear (a) are "not on the ground" (the
	// OnGround move mode): no deploy and no support off it. Settle: the two unidentified soldier queries.
	if (!p_input.on_ground) {
		r_state.progress = 0.0f;
		r_state.flags = p_input.deploy_down ? support_flags::kDeployDown : uint8_t(0);
		r_state.pose = p_input.pose;
		clear_idle(r_state);
		return;
	}
	bool wanted = r_state.wanted();
	bool supported = r_state.supported();
	float progress = r_state.progress;
	if (p_input.allowed && !wanted && !supported && pressed && p_input.probe.found) {
		wanted = true;
		progress = 0.0f;
		r_state.point = p_input.probe.point;
		r_state.distance = p_input.probe.distance;
		r_state.yaw_left_deg = p_input.probe.yaw_left_deg;
		r_state.yaw_right_deg = p_input.probe.yaw_right_deg;
		r_state.deploy_yaw = p_input.yaw;
	}
	// INFERRED: a change of the command's pose is R16-WH-bipod C3's ChangePose and Prone input, and a change of the
	// active weapon its "weapon list changed". Settle: the unidentified pose-hold flag and soldier query.
	const bool pose_changed = p_input.pose != r_state.pose;
	// SOURCE: bf3dump of input/venicesoldierinputmapping: no concept maps to EIAGearDownOrExitSupportedShooting, so
	// R16-WH-bipod C3's GearDown exit is never pressed and is not in this list.
	if (wanted &&
			(p_input.moving || p_input.jump_pressed || pose_changed || !p_input.allowed ||
					(supported && p_input.weapon_changed))) {
		wanted = false;
		progress = 1.0f;
	}
	const float delay = p_input.pose == Pose::Prone ? p_input.delay_prone : p_input.delay_stand;
	if (wanted && !supported) {
		progress = delay <= kSupportEpsilon ? 1.0f : progress + p_input.dt / delay;
		supported = progress >= 1.0f;
	} else if (!wanted && supported) {
		progress = delay <= kSupportEpsilon ? 0.0f : progress - p_input.dt / delay;
		supported = !(progress <= 0.0f);
	} else if (!wanted) {
		progress = 0.0f;
	}
	r_state.progress = std::clamp(progress, 0.0f, 1.0f);
	r_state.flags = uint8_t((wanted ? support_flags::kWanted : 0u) | (supported ? support_flags::kSupported : 0u) |
			(p_input.deploy_down ? support_flags::kDeployDown : 0u));
	r_state.pose = p_input.pose;
	clear_idle(r_state);
}

}
