// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CoverDetection.cpp and AIInterface/BFKnowledge/PlanePolygon.h @c47317b
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <list>
#include <utility>

namespace bf3::ai {

class PlanePolygon {
public:
	PlanePolygon() = default;
	explicit PlanePolygon(std::list<Vec2> p_vertices) : vertices_(std::move(p_vertices)) {}

	const std::list<Vec2> &vertices() const { return vertices_; }
	bool intersects(const Vec2 &p_direction, const Vec2 &p_point) const;

private:
	std::list<Vec2> vertices_;
};

// STAND-IN: the object's position and bounding box are passed in, as the port's physical plug-in has no bounding box,
// and the pin's output point, which it reads but never writes, is left out. Settle: a bounding box on IPIPhysical.
float has_cover_objects(const Vec3 &p_object_position, const Vec3 &p_box_min, const Vec3 &p_box_max,
		const Vec3 &p_position, const PlanePolygon &p_polygon);

}
