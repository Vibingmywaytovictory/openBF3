#pragma once

#include "bf3/render/mesh_prep.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace bf3::render::detail {

using V3 = std::array<double, 3>;
using V2 = std::array<double, 2>;

V3 add(const V3 &p_a, const V3 &p_b);
V3 sub(const V3 &p_a, const V3 &p_b);
V3 scale(const V3 &p_a, double p_s);
double dot(const V3 &p_a, const V3 &p_b);
V3 cross(const V3 &p_a, const V3 &p_b);
V3 unit(const V3 &p_a);

struct Corner {
	V3 at{};
	V3 normal{};
	V2 uv{};
};

struct Face {
	std::array<Corner, 3> corners;
	int32_t bone = 0;
	int32_t component = -1;

	V3 plane_normal() const;
	V3 low() const;
	V3 high() const;
};

struct Box {
	V3 low{ -1e9, -1e9, -1e9 };
	V3 high{ 1e9, 1e9, 1e9 };

	bool holds(const Face &p_face) const;
};

using Interval = std::array<double, 2>;

struct RailCut {
	int32_t bone = 0;
	Box box;
	V3 outward{};
	double floor = 0;
	double chamfer = 0;
	// WHY: teeth are given in texels along U, where the retail texture paints them, and each face turns them into
	// lengths through its own UV map, so the cut lands on the paint whatever the face's offset.
	std::vector<Interval> teeth;
	double texture_size = 2048;
};

struct UvPatch {
	V2 low{};
	V2 high{};
};

struct LathePoint {
	double along = 0;
	double radius = 0;
};

struct Lathe {
	int32_t bone = 0;
	V3 centre{};
	V3 axis{ 0, 0, 1 };
	std::vector<LathePoint> profile;
	int segments = 32;
	bool inward = false;
	UvPatch uv;
};

class DetailMesh {
public:
	explicit DetailMesh(const PreparedSurface &p_surface);

	std::vector<Face> &faces() { return faces_; }
	size_t size() const { return faces_.size(); }

	int32_t component_at(const Box &p_box, int32_t p_bone) const;
	size_t drop(const std::function<bool(const Face &)> &p_which);

	void triangle(int32_t p_bone, const Corner &p_a, const Corner &p_b, const Corner &p_c, const V3 &p_outward);
	void quad(int32_t p_bone, const std::array<Corner, 4> &p_corners, const V3 &p_outward);

	size_t cut_rail(const RailCut &p_cut);
	size_t round(const std::function<bool(const Face &)> &p_which, const V3 &p_centre, const V3 &p_axis, int p_levels);
	size_t sink_socket(int32_t p_component, const V3 &p_axis, double p_radius, double p_depth, int p_sides, double p_width);
	void lathe(const Lathe &p_lathe);

	void write(PreparedSurface &r_surface) const;

private:
	void label();

	std::vector<Face> faces_;
	int32_t components_ = 0;
};

}
