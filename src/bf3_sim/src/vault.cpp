#include "bf3/sim/vault.h"

#include "bf3/sim/collision_world.h"

#include <algorithm>
#include <cmath>

namespace bf3::sim {

namespace {

float clamp_between(float p_value, float p_low, float p_high) {
	return std::fmin(std::fmax(p_value, p_low), p_high);
}

float ratio_or(float p_measured, float p_optimum, float p_low, float p_high, float p_fallback) {
	return p_optimum > vault_rules::kOptimumFloor ? clamp_between(p_measured / p_optimum, p_low, p_high) : p_fallback;
}

Vec3 at(const Vec3 &p_feet, const Vec3 &p_forward, float p_ahead, float p_up) {
	return { p_feet[0] + p_forward[0] * p_ahead, p_feet[1] + p_up, p_feet[2] + p_forward[2] * p_ahead };
}

}

// INFERRED: the measurement rays' transform is the soldier's at his feet (notes R16-RQ-vault E: its writer is not
// found). Settle: a note on the special-moves transform's writer.
float vault_height_at(
		const CollisionWorld &p_world, const Vec3 &p_feet, const Vec3 &p_forward, float p_ahead, uint32_t p_mask) {
	StaticHit hit;
	const Vec3 top = at(p_feet, p_forward, p_ahead, vault_rules::kDownProbe);
	const float fraction =
			p_world.ray(top, { 0.0f, -vault_rules::kDownProbe, 0.0f }, p_mask, &hit) ? hit.fraction : 1.0f;
	return vault_probe_height(fraction);
}

std::optional<float> vault_face_distance(
		const CollisionWorld &p_world, const Vec3 &p_origin, const Vec3 &p_forward, uint32_t p_mask, float p_reach) {
	StaticHit hit;
	const Vec3 reach = { p_forward[0] * p_reach, 0.0f, p_forward[2] * p_reach };
	if (!p_world.ray(p_origin, reach, p_mask, &hit)) {
		return std::nullopt;
	}
	return hit.fraction * p_reach;
}

const char *vault_kind_name(VaultKind p_kind) {
	switch (p_kind) {
		case VaultKind::OverHigh:
			return "over high";
		case VaultKind::UpHigh:
			return "up";
		case VaultKind::OverLow:
			return "over low";
	}
	return "unknown";
}

bool vault_input_allows(float p_forward) {
	return !(vault_rules::kMinForwardInput > p_forward);
}

// SOURCE: notes R16-RQ-vault C and its checker (0.5 x clamp(|v|, 1.2, 5), raised to the minimum, then capped).
// INFERRED: the clamped vector is the soldier's velocity in m/s. Settle: a note naming the vector the scale reads.
float vault_probe_reach(const Vec3 &p_velocity) {
	const float speed =
			std::sqrt(p_velocity[0] * p_velocity[0] + p_velocity[1] * p_velocity[1] + p_velocity[2] * p_velocity[2]);
	return vault_probe_reach(speed);
}

float vault_probe_reach(float p_speed) {
	return vault_rules::kProbeReach *
			clamp_between(p_speed, vault_rules::kDetectionRayMinScale, vault_rules::kDetectionRayMaxScale);
}

float vault_probe_height(float p_fraction) {
	return std::fmax((1.0f - p_fraction) * vault_rules::kDownProbe, vault_rules::kMinHeight);
}

// SOURCE: notes Q10 checker (one-sided test; only the middle probe's kind becomes VaultUpHigh).
VaultKind vault_up_or_over(VaultKind p_kind, float p_front_height, float p_further_height) {
	if (p_kind == VaultKind::OverHigh && p_further_height >= p_front_height - vault_rules::kUpTolerance) {
		return VaultKind::UpHigh;
	}
	return p_kind;
}

// SOURCE: notes R-B4 C (the first entry whose three open bands hold the measurement, else the plain state).
uint8_t choose_vault_variant(const VaultParams &p_params, VaultKind p_kind, const VaultMeasure &p_measure) {
	const size_t k = size_t(p_kind);
	const size_t n = std::min<size_t>(p_params.variant_count[k], kMaxVaultVariants);
	for (size_t i = 0; i < n; ++i) {
		const VaultVariant &v = p_params.variants[k][i];
		if (std::fabs(p_measure.distance - v.distance) < v.distance_tolerance &&
				std::fabs(p_measure.height - v.height) < v.height_tolerance &&
				std::fabs(p_measure.length - v.length) < v.length_tolerance) {
			return uint8_t(i);
		}
	}
	return kPlainVaultMove;
}

const SpecialMoveParams &vault_move(const VaultParams &p_params, VaultKind p_kind, uint8_t p_variant) {
	const size_t k = std::min<size_t>(size_t(p_kind), kVaultKindCount - 1);
	if (p_variant < std::min<size_t>(p_params.variant_count[k], kMaxVaultVariants)) {
		return p_params.variants[k][p_variant].move;
	}
	return p_params.plain[k];
}

// SOURCE: notes R-B4 E5 (scales and the horizontal phase by distance moved; a 0 optimum gives 0, or 1 for length).
VaultScales vault_scales(const SpecialMoveParams &p_move, const VaultMeasure &p_measure, bool p_disabled) {
	VaultScales s;
	if (!p_move.scale_with_distance || p_disabled) {
		return s;
	}
	s.on = true;
	s.distance = ratio_or(
			p_measure.distance, p_move.optimum_distance, p_move.min_distance_scale, p_move.max_distance_scale, 0.0f);
	s.length =
			ratio_or(p_measure.length, p_move.optimum_length, p_move.min_length_scale, p_move.max_length_scale, 1.0f);
	s.height =
			ratio_or(p_measure.height, p_move.optimum_height, p_move.min_height_scale, p_move.max_height_scale, 0.0f);
	return s;
}

float vault_horizontal_scale(const VaultScales &p_scales, const VaultMeasure &p_measure, float p_moved) {
	if (!p_scales.on) {
		return 1.0f;
	}
	if (p_moved < p_measure.distance - vault_rules::kPhaseMargin) {
		return p_scales.distance;
	}
	if (p_moved >= p_measure.distance + p_measure.length + vault_rules::kPhaseMargin) {
		return 1.0f;
	}
	return p_scales.length;
}

// SOURCE: notes R-B4 E2 and F (linear between keys; the move lasts until the last MotionPoints key).
std::optional<Vec3> sample_move_keys(std::span<const MoveKey> p_keys, float p_time) {
	if (p_keys.empty()) {
		return std::nullopt;
	}
	if (p_time <= p_keys.front().time) {
		return p_keys.front().value;
	}
	for (size_t i = 1; i < p_keys.size(); ++i) {
		const MoveKey &a = p_keys[i - 1];
		const MoveKey &b = p_keys[i];
		if (p_time <= b.time) {
			const float span = b.time - a.time;
			if (!(span > 0.0f)) {
				return b.value;
			}
			const float w = (p_time - a.time) / span;
			return Vec3{ a.value[0] + (b.value[0] - a.value[0]) * w, a.value[1] + (b.value[1] - a.value[1]) * w,
				a.value[2] + (b.value[2] - a.value[2]) * w };
		}
	}
	return p_keys.back().value;
}

float move_duration(const SpecialMoveParams &p_move) {
	const size_t n = std::min<size_t>(p_move.motion_count, kMaxMoveKeys);
	return n == 0 ? 0.0f : p_move.motion[n - 1].time;
}

// SOURCE: notes R16-RQ-vault F and its checker (sampled at the move clock: linear, the last key held, the first pair
// extrapolated before the first key, none from an empty curve).
// INFERRED: the sample replaces the tick's gravity, in m/s^2. Settle: a note on the gravity override's consumer.
Vec3 vault_gravity(const SpecialMoveParams &p_move, uint32_t p_tick) {
	const size_t n = std::min<size_t>(p_move.gravity_count, kMaxMoveKeys);
	const float time = float(p_tick) * kTickSeconds;
	if (n == 0) {
		return {};
	}
	const MoveKey &first = p_move.gravity[0];
	if (n >= 2 && time < first.time) {
		const MoveKey &next = p_move.gravity[1];
		const float span = next.time - first.time;
		if (span > 0.0f) {
			const float w = (time - first.time) / span;
			return Vec3{ first.value[0] + (next.value[0] - first.value[0]) * w,
				first.value[1] + (next.value[1] - first.value[1]) * w,
				first.value[2] + (next.value[2] - first.value[2]) * w };
		}
	}
	return *sample_move_keys(std::span<const MoveKey>(p_move.gravity.data(), n), time);
}

// INFERRED: the vault's fall speed is that gravity summed over the ticks the soldier has been off the ground.
// Settle: the same note as vault_gravity.
Vec3 vault_fall_velocity(const SpecialMoveParams &p_move, uint32_t p_ticks, uint32_t p_airborne) {
	Vec3 fall{};
	for (uint32_t tick = p_ticks - std::min(p_airborne, p_ticks) + 1; tick <= p_ticks; ++tick) {
		const Vec3 g = vault_gravity(p_move, tick);
		for (size_t k = 0; k < 3; ++k) {
			fall[k] += g[k] * kTickSeconds;
		}
	}
	return fall;
}

bool vault_contact_aborts(const Vec3 &p_contact_offset, const Vec3 &p_normal, const Vec3 &p_motion) {
	const float d2 = p_contact_offset[0] * p_contact_offset[0] + p_contact_offset[1] * p_contact_offset[1] +
			p_contact_offset[2] * p_contact_offset[2];
	if (d2 < vault_rules::kContactSqrDistance) {
		return false;
	}
	const float m2 = p_motion[0] * p_motion[0] + p_motion[1] * p_motion[1] + p_motion[2] * p_motion[2];
	if (m2 < vault_rules::kContactMinSqrSpeed) {
		return false;
	}
	const float along =
			(p_normal[0] * p_motion[0] + p_normal[1] * p_motion[1] + p_normal[2] * p_motion[2]) / std::sqrt(m2);
	return along < vault_rules::kContactCos;
}

// SOURCE: notes R-B4 B (high probe refuses, middle gives VaultOverHigh, low VaultOverLow) and Q10 3 (the measurement).
// SOURCE: notes R16-RQ-vault B and its checker (the height probes start on the soldier's axis, reach along his yaw).
// INFERRED: the side and back rays sit at the hitting probe's height (Q10 3c-3e). Settle: a note on those rays' frame.
// INFERRED: Q10 3d's length 4 x fraction is taken as 4 x (1 - fraction) of a ray cast back from 4 m past the face.
// Settle: a note on the back ray's start and fraction.
std::optional<VaultStart> probe_vault(
		const CollisionWorld &p_world, const Vec3 &p_feet, const Vec3 &p_forward, uint32_t p_mask, float p_reach) {
	using namespace vault_rules;
	const Vec3 &forward = p_forward;
	const Vec3 right{ -forward[2], 0.0f, forward[0] };
	if (vault_face_distance(
				p_world, at(p_feet, forward, 0.0f, kMiddleHeight + kHighOffset), forward, p_mask, p_reach)) {
		return std::nullopt;
	}
	VaultStart out;
	float probe_up = kMiddleHeight + kMiddleOffset;
	std::optional<float> distance =
			vault_face_distance(p_world, at(p_feet, forward, 0.0f, probe_up), forward, p_mask, p_reach);
	if (!distance) {
		probe_up = kMiddleHeight + kLowOffset;
		distance = vault_face_distance(p_world, at(p_feet, forward, 0.0f, probe_up), forward, p_mask, p_reach);
		if (!distance) {
			return std::nullopt;
		}
		out.kind = VaultKind::OverLow;
	}
	const float d = *distance;
	const float front = vault_height_at(p_world, p_feet, forward, d + kFrontEpsilon, p_mask);
	const float further = vault_height_at(p_world, p_feet, forward, d + kUpLength, p_mask);
	out.kind = vault_up_or_over(out.kind, front, further);
	float nearest = d;
	for (const float side : { kSideOffset, -kSideOffset }) {
		const Vec3 origin{ p_feet[0] + right[0] * side, p_feet[1] + probe_up, p_feet[2] + right[2] * side };
		if (const std::optional<float> s = vault_face_distance(p_world, origin, forward, p_mask, p_reach)) {
			nearest = std::fmin(nearest, *s);
		}
	}
	float length = kUpLength;
	if (out.kind != VaultKind::UpHigh) {
		StaticHit back;
		const Vec3 beyond = at(p_feet, forward, d + kBackSearch, probe_up);
		const Vec3 toward{ -forward[0] * kBackSearch, 0.0f, -forward[2] * kBackSearch };
		length = p_world.ray(beyond, toward, p_mask, &back)
				? std::fmax(kBackSearch * (1.0f - back.fraction), kMinLength)
				: kMinLength;
	}
	const float middle = vault_height_at(p_world, p_feet, forward, d + 0.5f * length, p_mask);
	out.measure.distance = nearest;
	out.measure.height = std::fmax(std::fmax(front, further), middle);
	out.measure.length = length;
	return out;
}

}
