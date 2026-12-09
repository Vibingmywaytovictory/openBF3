#include "bf3/sim/ladder.h"

#include "bf3/core/util/fnv.h"

#include <algorithm>
#include <cmath>

namespace bf3::sim {

namespace {

constexpr size_t kMaxLadderVolumes = 256;
constexpr int kSegmentSearchSteps = 40;

float dot3(const Vec3 &p_a, const Vec3 &p_b) {
	return p_a[0] * p_b[0] + p_a[1] * p_b[1] + p_a[2] * p_b[2];
}

Vec3 sub3(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a[0] - p_b[0], p_a[1] - p_b[1], p_a[2] - p_b[2] };
}

Vec3 local_of(const LadderVolume &p_v, const Vec3 &p_world) {
	const Vec3 d = sub3(p_world, p_v.origin);
	return { dot3(d, p_v.right), dot3(d, p_v.up), dot3(d, p_v.out) };
}

Vec3 world_of(const LadderVolume &p_v, const Vec3 &p_local) {
	Vec3 w = p_v.origin;
	for (size_t k = 0; k < 3; ++k) {
		w[k] += p_v.right[k] * p_local[0] + p_v.up[k] * p_local[1] + p_v.out[k] * p_local[2];
	}
	return w;
}

Vec3 clamp_box(const LadderVolume &p_v, const Vec3 &p_local) {
	return { std::clamp(p_local[0], p_v.min[0], p_v.max[0]), std::clamp(p_local[1], p_v.min[1], p_v.max[1]),
		std::clamp(p_local[2], p_v.min[2], p_v.max[2]) };
}

float box_distance2(const LadderVolume &p_v, const Vec3 &p_local) {
	const Vec3 d = sub3(p_local, clamp_box(p_v, p_local));
	return dot3(d, d);
}

bool finite_vec(const Vec3 &p_v) {
	return std::isfinite(p_v[0]) && std::isfinite(p_v[1]) && std::isfinite(p_v[2]);
}

}

LadderVolume ladder_volume(const core::Transform &p_frame, const Vec3 &p_local_min, const Vec3 &p_local_max) {
	LadderVolume v;
	v.origin = p_frame.trans;
	const std::array<Vec3, 3> axes = p_frame.axes();
	std::array<Vec3, 3> unit{};
	std::array<float, 3> scale{};
	for (size_t i = 0; i < 3; ++i) {
		scale[i] = std::sqrt(dot3(axes[i], axes[i]));
		const float inv = scale[i] > 0.0f ? 1.0f / scale[i] : 0.0f;
		unit[i] = { axes[i][0] * inv, axes[i][1] * inv, axes[i][2] * inv };
	}
	v.right = unit[0];
	v.up = unit[1];
	v.out = unit[2];
	for (size_t i = 0; i < 3; ++i) {
		const float a = p_local_min[i] * scale[i];
		const float b = p_local_max[i] * scale[i];
		v.min[i] = std::min(a, b);
		v.max[i] = std::max(a, b);
	}
	return v;
}

core::Result<std::shared_ptr<const LadderSet>> LadderSet::build(std::span<const LadderVolume> p_volumes) {
	if (p_volumes.size() > kMaxLadderVolumes) {
		return core::make_error("ladders: more than " + std::to_string(kMaxLadderVolumes) + " ladder volumes");
	}
	auto out = std::shared_ptr<LadderSet>(new LadderSet());
	uint64_t h = core::kFnv1aOffset;
	core::fnv1a_value(h, uint64_t(p_volumes.size()));
	for (const LadderVolume &v : p_volumes) {
		for (const Vec3 *p : { &v.origin, &v.right, &v.up, &v.out, &v.min, &v.max }) {
			if (!finite_vec(*p)) {
				return core::make_error("ladders: a ladder volume is not finite");
			}
			core::fnv1a_value(h, *p);
		}
		if (!(v.max[0] >= v.min[0] && v.max[1] > v.min[1] && v.max[2] >= v.min[2])) {
			return core::make_error("ladders: a ladder volume has no height");
		}
		out->volumes_.push_back(v);
	}
	out->digest_ = h;
	return std::shared_ptr<const LadderSet>(std::move(out));
}

float ladder_top(const LadderVolume &p_volume) {
	return p_volume.origin[1] + p_volume.max[1];
}

// INFERRED: the character's ladder phantom is a capsule round the pose's axis, and the overlap's contact point is the
// lowest box point nearest that axis. Settle: notes R16-SM-ladder Not found (the phantom and the overlap record).
std::optional<LadderContact> ladder_overlap(
		const LadderSet &p_set, const Vec3 &p_feet, float p_radius, float p_reach, float p_height) {
	const float lo = p_radius;
	const float hi = std::max(p_radius, p_height - p_radius);
	for (size_t i = 0; i < p_set.volumes().size(); ++i) {
		const LadderVolume &v = p_set.volumes()[i];
		const Vec3 a = local_of(v, { p_feet[0], p_feet[1] + lo, p_feet[2] });
		const Vec3 b = local_of(v, { p_feet[0], p_feet[1] + hi, p_feet[2] });
		const auto at = [&](float p_t) {
			return Vec3{ a[0] + (b[0] - a[0]) * p_t, a[1] + (b[1] - a[1]) * p_t, a[2] + (b[2] - a[2]) * p_t };
		};
		float t0 = 0.0f;
		float t1 = 1.0f;
		for (int step = 0; step < kSegmentSearchSteps; ++step) {
			const float m0 = t0 + (t1 - t0) / 3.0f;
			const float m1 = t1 - (t1 - t0) / 3.0f;
			if (box_distance2(v, at(m0)) <= box_distance2(v, at(m1))) {
				t1 = m1;
			} else {
				t0 = m0;
			}
		}
		const Vec3 nearest = at(0.5f * (t0 + t1));
		if (box_distance2(v, nearest) <= p_reach * p_reach) {
			return LadderContact{ i, world_of(v, clamp_box(v, nearest)) };
		}
	}
	return std::nullopt;
}

// SOURCE: notes R16-SM-ladder A3 and A4 and their checker (the front branch with the facing test and the top
// approach looking down over the ladder); f . D in the note is -facing . D.
LadderProbe probe_ladder(const LadderSet &p_set, const LadderParams &p_params, const LadderProbeInput &p_in) {
	LadderProbe out;
	if (!p_params.present) {
		return out;
	}
	const std::optional<LadderContact> contact =
			ladder_overlap(p_set, p_in.feet, p_in.radius, p_in.phantom, p_in.height);
	if (!contact) {
		return out;
	}
	const LadderVolume &v = p_set.volumes()[contact->index];
	const float cos_accept = std::cos(p_params.accept_angle_degrees * core::kDegToRadF);
	const bool front = local_of(v, p_in.feet)[2] > ladder_rules::kFrontRadiusShare * p_in.radius;
	const bool near_top = ladder_top(v) - contact->contact[1] <= ladder_rules::kNearTop;
	const float facing_in = -dot3(p_in.facing, v.out);
	if (front || p_in.forward <= 0.0f) {
		if (!(facing_in > cos_accept)) {
			return out;
		}
		if (!p_in.climbing && near_top) {
			return out;
		}
		out.at = true;
		out.snap = !p_in.climbing && p_in.forward > 0.0f;
		out.index = contact->index;
		return out;
	}
	if (near_top && p_in.pitch <= p_params.accept_pitch_degrees * core::kDegToRadF && -facing_in > cos_accept) {
		out.at = true;
		out.snap = true;
		out.from_top = true;
		out.index = contact->index;
	}
	return out;
}

// SOURCE: notes R16-SM-ladder C and its checker (centred, one radius plus the proxy keep distance plus half the
// shape's depth in front, from the top 0.5 m below the y extent).
Vec3 ladder_snap_feet(const LadderVolume &p_volume, const Vec3 &p_feet, float p_radius, float p_keep, bool p_from_top) {
	Vec3 local = local_of(p_volume, p_feet);
	local[0] = 0.0f;
	local[2] = p_radius + p_keep + 0.5f * (p_volume.max[2] - p_volume.min[2]);
	if (p_from_top) {
		local[1] = (p_volume.max[1] - p_volume.min[1]) - ladder_rules::kTopSnapDrop;
	}
	return world_of(p_volume, local);
}

}
