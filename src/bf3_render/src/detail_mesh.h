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
// WHY: three UV sets and then the vertex colour, so every cut carries all that a surface paints with along.
using Uvs = std::array<double, 10>;

V3 add(const V3 &p_a, const V3 &p_b);
V3 sub(const V3 &p_a, const V3 &p_b);
V3 scale(const V3 &p_a, double p_s);
double dot(const V3 &p_a, const V3 &p_b);
V3 cross(const V3 &p_a, const V3 &p_b);
V3 unit(const V3 &p_a);

constexpr size_t kBentBones = 8;

struct Corner {
	V3 at{};
	V3 normal{};
	Uvs uv{};
	// WHY: a bipod's legs bend across bones; each corner of such a surface carries its share of the mesh's bent bones.
	std::array<float, kBentBones> skin{};
};

// WHY: a bone a table names and the skeleton lacks is -1, which must not stand for the surfaces that bend.
constexpr int32_t kBent = -2;

struct Face {
	std::array<Corner, 3> corners;
	int32_t bone = 0;
	int32_t surface = 0;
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

// WHY: where a rail's teeth stand apart from where the texture paints them, each piece takes the paint of its own kind.
struct PaintCell {
	Interval now{};
	Interval painted{};
	bool groove = false;
};

std::vector<PaintCell> repaint(std::span<const Interval> p_grooves, std::span<const Interval> p_painted, const Interval &p_reach,
		const Interval &p_paint);

struct GrooveCut {
	int32_t bone = 0;
	size_t across = 0;
	size_t up = 1;
	double sign = 1;
	double low = 0;
	double high = 0;
	double floor_low = 0;
	double floor_high = 0;
	double face = 0;
	double depth = 0;
	double chamfer = 0;
	std::vector<Interval> grooves;
	std::vector<PaintCell> cells;
	double lean = 0;
};

struct HoleCut {
	int32_t bone = 0;
	V3 centre{};
	V3 outward{};
	V3 along{};
	// WHY: convex and counter-clockwise seen from outside, in metres along `along` and across it.
	std::vector<V2> outline;
	double depth = 0;
};

struct RailBuild {
	int32_t bone = 0;
	size_t across = 0;
	size_t up = 1;
	double sign = 1;
	double centre = 0;
	double face = 0;
	double plain_flat = 0;
	double plain_half = 0;
	double plain_brow = 0;
	double clear = 0;
	// WHY: half widths and depths of the rail below its widest line, down to where it meets the gun.
	std::vector<V2> foot;
	std::vector<PaintCell> cells;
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

bool turned_over(const Face &p_f);

class DetailMesh {
public:
	bool take(const PreparedSurface &p_surface, int32_t p_index);
	void weld();
	void draw_on(int32_t p_surface) { surface_ = p_surface; }

	std::vector<Face> &faces() { return faces_; }
	size_t size() const { return faces_.size(); }
	bool finite() const;

	int32_t component_at(const Box &p_box, int32_t p_bone) const;
	size_t drop(const std::function<bool(const Face &)> &p_which);

	void triangle(int32_t p_bone, const Corner &p_a, const Corner &p_b, const Corner &p_c, const V3 &p_outward);
	void quad(int32_t p_bone, const std::array<Corner, 4> &p_corners, const V3 &p_outward);

	size_t cut_rail(const RailCut &p_cut);
	size_t cut_grooves(const GrooveCut &p_cut);
	size_t build_rail(const RailBuild &p_rail);
	size_t sink_hole(const HoleCut &p_cut);
	size_t round(const std::function<bool(const Face &)> &p_which, const V3 &p_centre, const V3 &p_axis, int p_levels);
	size_t soften(const std::function<bool(const Face &)> &p_which, int p_levels);
	size_t tidy_caps();
	size_t keep_on_top(std::span<const Face> p_retail, const std::function<bool(const Face &)> &p_wrap);
	size_t bevel(const std::function<bool(const Face &)> &p_which, double p_width);
	size_t sink_socket(int32_t p_component, const V3 &p_axis, double p_radius, double p_depth, int p_sides, double p_width);
	void lathe(const Lathe &p_lathe);

	void write(PreparedSurface &r_surface, int32_t p_index) const;

private:
	std::vector<Face> faces_;
	std::vector<Face> folded_;
	int32_t surface_ = 0;
	std::vector<int32_t> bent_;
};

}
