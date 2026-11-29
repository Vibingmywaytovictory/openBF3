#pragma once

#include "bf3/core/math.h"

#include <cmath>

namespace bf3::present {

inline core::Transform turn_about(const core::Vec3 &p_axis, const core::Vec3 &p_pivot, float p_angle) {
	const core::Vec3 a = core::vec::normalize_or(p_axis, core::Vec3{ 0.0f, 1.0f, 0.0f });
	const float s = std::sin(0.5f * p_angle);
	core::Transform t =
			core::Transform::from_rotation_translation({ a[0] * s, a[1] * s, a[2] * s, std::cos(0.5f * p_angle) }, {});
	t.trans = core::vec::sub(p_pivot, t.transform_vector(p_pivot));
	return t;
}

}
