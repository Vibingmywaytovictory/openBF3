// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CoverDetection.cpp and AIInterface/BFKnowledge/PlanePolygon.cpp @c47317b
#include "bf3/ai/bot/cover_detection.h"

#include <cmath>

namespace bf3::ai {

namespace {

Vec2 xz(const Vec3 &p_v) {
	return { p_v.x, p_v.z };
}

// INFERRED: Math's getNormal of a 2-D direction is its left perpendicular, the normal PlanePolygon::isInside builds
// inline. Settle: OpenBF2's Code/BF2/Math, outside the ported AI tree.
Vec2 normal_of(const Vec2 &p_direction) {
	return { -p_direction.y, p_direction.x };
}

}

// STAND-IN: the first edge starts at the last vertex and a negative previous side tests the current one, where the
// pin reads past the list's end and tests a zero vector. Settle: the shipped polygon test on the retail game.
bool PlanePolygon::intersects(const Vec2 &p_direction, const Vec2 &p_point) const {
	if (vertices_.empty()) {
		return false;
	}
	const Vec2 normal = normal_of(p_direction);
	const auto side = [&](const Vec2 &p_v) { return (p_v.x - p_point.x) * normal.x + (p_v.y - p_point.y) * normal.y; };
	float previous = side(vertices_.back());
	auto it = vertices_.begin();
	float current = side(*it);
	if (previous >= 0.0f ? current <= 0.0f : current >= 0.0f) {
		return true;
	}
	previous = current;
	for (++it; it != vertices_.end(); ++it) {
		current = side(*it);
		if (previous >= 0.0f ? current <= 0.0f : current >= 0.0f) {
			return true;
		}
		previous = current;
	}
	return false;
}

float has_cover_objects(const Vec3 &p_object_position, const Vec3 &p_box_min, const Vec3 &p_box_max,
		const Vec3 &p_position, const PlanePolygon &p_polygon) {
	const Vec2 direction = xz({ p_object_position.x - p_position.x, p_object_position.y - p_position.y,
			p_object_position.z - p_position.z });
	Vec2 normal = normal_of(direction);
	const float squared = normal.x * normal.x + normal.y * normal.y;
	if (!(std::fabs(squared - 1.0f) < 1.1920928955078125e-7f)) {
		if (!(std::fabs(squared) < 1.4210854715202004e-14f)) {
			const float inverse = 1.0f / std::sqrt(squared);
			normal.x *= inverse;
			normal.y *= inverse;
		} else {
			normal = {};
		}
	}
	const auto projection = [&](const Vec2 &p_point) {
		return (p_point.x * normal.x + p_point.y * normal.y) / std::sqrt(p_point.x * p_point.x + p_point.y * p_point.y);
	};
	const Vec2 maximum = xz({ p_box_max.x - p_position.x, p_box_max.y - p_position.y, p_box_max.z - p_position.z });
	const Vec2 minimum = xz({ p_box_min.x - p_position.x, p_box_min.y - p_position.y, p_box_min.z - p_position.z });
	Vec2 high = maximum;
	Vec2 low = maximum;
	float highest = projection(maximum);
	float lowest = highest;
	Vec2 corner{ maximum.x, minimum.y };
	float value = projection(corner);
	if (value > highest) {
		highest = value;
		high = corner;
	} else if (value < lowest) {
		lowest = value;
		low = corner;
	}
	corner.x = minimum.x;
	value = projection(corner);
	if (value > highest) {
		highest = value;
		high = corner;
	} else if (value < lowest) {
		lowest = value;
		low = corner;
	}
	corner.y = maximum.y;
	value = projection(corner);
	if (value > highest) {
		high = corner;
	} else if (value < lowest) {
		low = corner;
	}
	const Vec2 origin = xz(p_position);
	if (p_polygon.intersects(high, origin)) {
		return p_polygon.intersects(low, origin) ? 1.0f : 0.25f;
	}
	return p_polygon.intersects(low, origin) ? 0.25f : 0.0f;
}

}
