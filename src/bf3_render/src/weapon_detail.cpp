#include "bf3/render/weapon_detail.h"

#include "detail_mesh.h"
#include "weapon_holes.h"
#include "weapon_rails.h"

#include "bf3/core/ids.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <ranges>

namespace bf3::render {

namespace {

using namespace detail;

// STAND-IN: every length, bolt and texel below was measured or picked by hand against the exported M416 mesh and
// atlas, as the retail data describes no finer weapon than its LOD 0. Settle: the owner's feedback on each gun.
constexpr std::string_view kM416 = "weapons/m416/m416_1p_mesh";
constexpr std::string_view kM416Sight = "weapons/m416/m416_sight_1p_mesh";
// SOURCE: bf3dump vm export: four scopes' zoom meshes hold a plate 0.42 m wide and high that blacks out the view around
// the tube, 0.15 m deep; a launcher is as wide but over 0.8 m long.
constexpr float kMask = 0.38f, kMaskDepth = 0.2f;
constexpr size_t kM416Triangles = 4256;
constexpr size_t kM416SightTriangles = 857;

constexpr V3 kX{ 1, 0, 0 }, kY{ 0, 1, 0 }, kZ{ 0, 0, 1 };
constexpr int kRoundLevels = 2;
constexpr double kBevel = 0.0004;

const std::vector<Interval> kTopTeeth{ { 505.3, 532.6 }, { 562.2, 590.5 }, { 620.5, 648.8 }, { 676.8, 705.8 }, { 735, 763.8 },
	{ 793, 821.4 }, { 850.4, 879.7 }, { 908.3, 936.2 }, { 965.5, 994.2 }, { 1023.8, 1052 }, { 1081.4, 1109.4 },
	{ 1137.7, 1167.7 }, { 1195.3, 1225.3 }, { 1253.6, 1400 } };
const std::vector<Interval> kSideTeeth{ { 1200, 1275.7 }, { 1295.5, 1316.6 }, { 1336.1, 1356.2 }, { 1376.7, 1397.2 },
	{ 1417, 1437.5 }, { 1457.3, 1477.4 }, { 1497.6, 1518 }, { 1537.6, 1558.3 }, { 1578.5, 1599.2 }, { 1618.8, 1639.6 },
	{ 1659.2, 1680.4 }, { 1699.7, 1720.5 }, { 1740.2, 1760.4 }, { 1780.7, 1801.5 }, { 1821.5, 1841.4 }, { 1861.7, 1882.2 },
	{ 1901.5, 1922.4 }, { 1941.7, 1962.3 }, { 1982.2, 2002.8 }, { 2022.4, 2060 } };
const std::vector<Interval> kBottomTeeth{ { -20, 33.8 }, { 62, 92 }, { 120, 149 }, { 177.6, 207 }, { 235.2, 265 },
	{ 292.9, 322.3 }, { 350.2, 379 } };
constexpr double kToothChamfer = 0.00035;

constexpr UvPatch kSteel{ { 0.345, 0.812 }, { 0.455, 0.868 } };
constexpr UvPatch kShell{ { 0.62, 0.108 }, { 0.98, 0.120 } };
constexpr UvPatch kBlack{ { 0.10, 0.962 }, { 0.30, 0.982 } };

int32_t bind_of(std::span<const anim::SkinBind> p_binds, std::string_view p_name) {
	for (size_t i = 0; i < p_binds.size(); ++i) {
		if (p_binds[i].name == p_name) {
			return int32_t(i);
		}
	}
	return -1;
}

struct RoundPart {
	Box box;
	V3 axis{};
	std::optional<V3> centre;
	double socket = 0;
	double depth = 0;
	double slot = 0;
};

Box around(const V3 &p_low, const V3 &p_high) {
	constexpr double kSlack = 0.0003;
	return { sub(p_low, { kSlack, kSlack, kSlack }), add(p_high, { kSlack, kSlack, kSlack }) };
}

void round_parts(DetailMesh &r_mesh, int32_t p_bone, std::span<const RoundPart> p_parts, std::string &r_error) {
	for (const RoundPart &p : p_parts) {
		const int32_t c = r_mesh.component_at(p.box, p_bone);
		if (c < 0) {
			r_error = "a round part is not where the recipe expects it (z " + std::to_string(p.box.low[2]) + ")";
			return;
		}
		const V3 centre = p.centre.value_or(scale(add(p.box.low, p.box.high), 0.5));
		const auto of_part = [&](const Face &p_f) { return p_f.component == c; };
		r_mesh.round(of_part, centre, p.axis, kRoundLevels);
		if (p.socket > 0) {
			r_mesh.sink_socket(c, p.axis, p.socket, p.depth, 6, p.slot);
		}
	}
}

void finish(DetailMesh &r_mesh) {
	r_mesh.soften([](const Face &) { return true; }, kRoundLevels);
	r_mesh.tidy_caps();
	r_mesh.bevel([](const Face &) { return true; }, kBevel);
}

constexpr double kMm = 0.001;

std::vector<Interval> grooves_at(std::span<const double> p_centres_mm, double p_width_mm) {
	std::vector<Interval> out;
	for (const double centre : p_centres_mm) {
		out.push_back({ (centre - 0.5 * p_width_mm) * kMm, (centre + 0.5 * p_width_mm) * kMm });
	}
	return out;
}

std::string build_plain_rails(DetailMesh &r_mesh, std::string_view p_mesh, std::span<const anim::SkinBind> p_binds) {
	for (const PlainRail &rail : plain_rails()) {
		if (rail.mesh != p_mesh) {
			continue;
		}
		const bool upright = rail.side == RailSide::Up || rail.side == RailSide::Down;
		RailBuild build;
		build.bone = bind_of(p_binds, rail.bone);
		build.across = upright ? 0 : 1;
		build.up = upright ? 1 : 0;
		build.sign = rail.side == RailSide::Up || rail.side == RailSide::Left ? 1.0 : -1.0;
		build.centre = rail.centre_mm * kMm;
		build.face = rail.face_mm * kMm;
		build.plain_flat = rail.flat_mm * kMm;
		build.plain_half = rail.half_mm * kMm;
		build.plain_brow = rail.brow_mm * kMm;
		build.clear = rail.clear_mm * kMm;
		for (const std::array<double, 2> &p : rail.foot_mm) {
			build.foot.push_back({ p[0] * kMm, p[1] * kMm });
		}
		// WHY: a rebuilt rail runs on past the painted face, whose ends hold no whole tooth.
		const std::vector<Interval> painted = grooves_at(rail.painted_mm, rail.painted_groove_mm);
		build.cells = repaint(grooves_at(rail.centres_mm, rail.groove_mm), painted, { rail.reach_mm[0] * kMm, rail.reach_mm[1] * kMm },
				{ painted.front()[0], painted.back()[1] });
		if (r_mesh.build_rail(build) == 0) {
			return "a plain rail is not where the table has it (" + std::to_string(rail.face_mm) + " mm)";
		}
	}
	return {};
}

std::vector<V2> outline_of(const PaintedHole &p_hole) {
	constexpr double kTurn = 2.0 * std::numbers::pi;
	const double a = 0.5 * p_hole.length_mm * kMm, b = 0.5 * p_hole.width_mm * kMm;
	std::vector<V2> out;
	const auto ring = [&](int p_sides, double p_a, double p_b) {
		for (int i = 0; i < p_sides; ++i) {
			const double t = kTurn * i / p_sides;
			out.push_back({ p_a * std::cos(t), p_b * std::sin(t) });
		}
	};
	switch (p_hole.shape) {
		case HoleShape::Ellipse:
			ring(32, a, b);
			break;
		case HoleShape::Hexagon:
			ring(6, 0.5 * (a + b), 0.5 * (a + b));
			break;
		case HoleShape::Rounded: {
			constexpr int kSteps = 8;
			const double r = std::min({ p_hole.corner_mm * kMm, a, b });
			for (int corner = 0; corner < 4; ++corner) {
				const double x = corner == 0 || corner == 3 ? a - r : r - a, y = corner < 2 ? b - r : r - b;
				for (int i = 0; i <= kSteps; ++i) {
					const double t = kTurn * (corner + double(i) / kSteps) / 4.0;
					const V2 p{ x + r * std::cos(t), y + r * std::sin(t) };
					if (out.empty() || (std::hypot(p[0] - out.back()[0], p[1] - out.back()[1]) > 5e-5 &&
											   std::hypot(p[0] - out.front()[0], p[1] - out.front()[1]) > 5e-5)) {
						out.push_back(p);
					}
				}
			}
			break;
		}
	}
	return out;
}

std::string sink_painted_holes(DetailMesh &r_mesh, std::string_view p_mesh, std::span<const anim::SkinBind> p_binds) {
	for (const PaintedHole &hole : painted_holes()) {
		if (hole.mesh != p_mesh) {
			continue;
		}
		const HoleCut cut{ bind_of(p_binds, hole.bone), scale(hole.centre_mm, kMm), hole.outward, hole.along, outline_of(hole),
			hole.depth_mm * kMm };
		if (r_mesh.sink_hole(cut) == 0) {
			return "a painted hole is not where the table has it (z " + std::to_string(hole.centre_mm[2]) + " mm)";
		}
	}
	return {};
}

std::string cut_painted_rails(DetailMesh &r_mesh, std::string_view p_mesh, std::span<const anim::SkinBind> p_binds) {
	for (const WeaponRail &rail : weapon_rails()) {
		if (rail.mesh != p_mesh) {
			continue;
		}
		const bool upright = rail.side == RailSide::Up || rail.side == RailSide::Down;
		GrooveCut cut;
		cut.bone = bind_of(p_binds, rail.bone);
		cut.across = upright ? 0 : 1;
		cut.up = upright ? 1 : 0;
		cut.sign = rail.side == RailSide::Up || rail.side == RailSide::Left ? 1.0 : -1.0;
		cut.low = rail.low_mm * kMm;
		cut.high = rail.high_mm * kMm;
		cut.floor_low = rail.floor_low_mm * kMm;
		cut.floor_high = rail.floor_high_mm * kMm;
		cut.face = rail.face_mm * kMm;
		cut.depth = rail.depth_mm * kMm;
		cut.chamfer = std::min(kToothChamfer, 0.2 * cut.depth);
		cut.lean = rail.lean;
		cut.grooves = grooves_at(rail.centres_mm, rail.groove_mm);
		if (!rail.painted_mm.empty()) {
			const Interval reach{ rail.reach_mm[0] * kMm, rail.reach_mm[1] * kMm };
			cut.cells = repaint(cut.grooves, grooves_at(rail.painted_mm, rail.painted_groove_mm), reach, reach);
		}
		if (r_mesh.cut_grooves(cut) == 0) {
			return "a painted rail is not where the table has it (" + std::to_string(rail.face_mm) + " mm)";
		}
	}
	return {};
}

Corner flat(const V3 &p_at, const V3 &p_normal, double p_u, double p_v) {
	Corner c;
	c.at = p_at;
	c.normal = p_normal;
	c.uv = { p_u, p_v };
	return c;
}

void panel(DetailMesh &r_mesh, int32_t p_bone, const std::array<V3, 4> &p_at, const V3 &p_normal, const UvPatch &p_uv) {
	r_mesh.quad(p_bone,
			{ flat(p_at[0], p_normal, p_uv.low[0], p_uv.low[1]), flat(p_at[1], p_normal, p_uv.high[0], p_uv.low[1]),
					flat(p_at[2], p_normal, p_uv.high[0], p_uv.high[1]), flat(p_at[3], p_normal, p_uv.low[0], p_uv.high[1]) },
			p_normal);
}

void open_handguard(DetailMesh &r_mesh, int32_t p_root) {
	r_mesh.drop([&](const Face &p_f) {
		const V3 lo = p_f.low(), hi = p_f.high();
		const double inner = std::min(std::abs(lo[0]), std::abs(hi[0])), outer = std::max(std::abs(lo[0]), std::abs(hi[0]));
		return p_f.bone == p_root && lo[2] > 0.515 && hi[2] < 0.675 && lo[1] > 0.0210 && hi[1] < 0.0615 && inner > 0.0132 &&
				outer < 0.0145 && std::abs(p_f.plane_normal()[0]) > 0.85;
	});
	constexpr double kFront = 0.7060, kRear = 0.4730, kRoof = 0.0613, kKnee = 0.0225, kFloor = 0.0196, kWall = 0.0132, kFoot = 0.0085;
	panel(r_mesh, p_root, { V3{ -kWall, kRoof, kRear }, { -kWall, kRoof, kFront }, { kWall, kRoof, kFront }, { kWall, kRoof, kRear } },
			{ 0, -1, 0 }, kShell);
	panel(r_mesh, p_root, { V3{ -kFoot, kFloor, kRear }, { -kFoot, kFloor, kFront }, { kFoot, kFloor, kFront }, { kFoot, kFloor, kRear } },
			kY, kShell);
	const std::array<Interval, 5> solid{ { { kRear, 0.5215 }, { 0.5391, 0.5591 }, { 0.5923, 0.6113 }, { 0.6450, 0.6543 },
			{ 0.6694, kFront } } };
	const std::array<V2, 9> outline{ { { 0.0136, 0.0613 }, { 0.0159, 0.0590 }, { 0.0169, 0.0573 }, { 0.0188, 0.0539 },
			{ 0.0188, 0.0345 }, { 0.0180, 0.0294 }, { 0.0169, 0.0270 }, { 0.0158, 0.0244 }, { 0.0138, 0.0214 } } };
	for (const double side : { -1.0, 1.0 }) {
		for (const Interval &s : solid) {
			panel(r_mesh, p_root,
					{ V3{ side * kWall, kKnee, s[0] }, { side * kWall, kKnee, s[1] }, { side * kWall, kRoof, s[1] },
							{ side * kWall, kRoof, s[0] } },
					{ -side, 0, 0 }, kShell);
			panel(r_mesh, p_root,
					{ V3{ side * kFoot, kFloor, s[0] }, { side * kFoot, kFloor, s[1] }, { side * kWall, kKnee, s[1] },
							{ side * kWall, kKnee, s[0] } },
					unit({ -side * (kKnee - kFloor), kWall - kFoot, 0 }), kShell);
			for (const bool end : { false, true }) {
				const double z = end ? s[1] : s[0];
				if (z == kRear || z == kFront) {
					continue;
				}
				for (size_t i = 0; i + 1 < outline.size(); ++i) {
					const V2 &a = outline[i], &b = outline[i + 1];
					panel(r_mesh, p_root,
							{ V3{ side * a[0], a[1], z }, { side * b[0], b[1], z }, { side * kWall, b[1], z }, { side * kWall, a[1], z } },
							{ 0, 0, end ? 1.0 : -1.0 }, kShell);
				}
			}
		}
	}
	Lathe barrel;
	barrel.bone = p_root;
	barrel.centre = { 0, 0.0418, 0 };
	barrel.uv = kSteel;
	barrel.segments = 28;
	barrel.profile = { { 0.4730, 0.0098 }, { 0.5280, 0.0098 }, { 0.5300, 0.0086 }, { 0.6180, 0.0086 }, { 0.6180, 0.0112 },
		{ 0.6190, 0.0116 }, { 0.6420, 0.0116 }, { 0.6430, 0.0112 }, { 0.6430, 0.0086 }, { 0.7065, 0.0086 } };
	r_mesh.lathe(barrel);
	Lathe piston = barrel;
	piston.centre = { 0, 0.0565, 0 };
	piston.segments = 16;
	piston.profile = { { 0.4730, 0.0024 }, { 0.5700, 0.0024 }, { 0.5700, 0.0036 }, { 0.6160, 0.0036 }, { 0.6160, 0.0043 },
		{ 0.6440, 0.0043 }, { 0.6440, 0.0030 }, { 0.6480, 0.0030 }, { 0.6480, 0.0000 } };
	r_mesh.lathe(piston);
}

void detail_muzzle(DetailMesh &r_mesh, int32_t p_root) {
	const V3 centre{ 0, 0.0418, 0 };
	r_mesh.round(
			[&](const Face &p_f) {
				const V3 lo = p_f.low(), hi = p_f.high();
				return p_f.bone == p_root && lo[2] > 0.7055 && lo[1] > 0.0300 && hi[1] < 0.0535 && lo[0] > -0.0115 && hi[0] < 0.0115;
			},
			centre, kZ, kRoundLevels);
	Lathe crown;
	crown.bone = p_root;
	crown.centre = centre;
	crown.uv = kSteel;
	crown.segments = 32;
	crown.profile = { { 0.7479, 0.0084 }, { 0.7479, 0.0052 }, { 0.7474, 0.0034 }, { 0.7470, 0.0029 } };
	// WHY: a profile walked towards the axis at one height faces -Z, so the crown is turned to look out of the muzzle.
	crown.inward = true;
	r_mesh.lathe(crown);
	Lathe bore = crown;
	bore.uv = kBlack;
	bore.segments = 16;
	bore.profile = { { 0.7470, 0.0029 }, { 0.7150, 0.0029 }, { 0.7150, 0.0 } };
	r_mesh.lathe(bore);
}

double line_at(std::span<const V2> p_line, double p_down) {
	for (size_t i = 0; i + 1 < p_line.size(); ++i) {
		if (p_down <= p_line[i + 1][0] || i + 2 == p_line.size()) {
			const double t = (p_down - p_line[i][0]) / (p_line[i + 1][0] - p_line[i][0]);
			return p_line[i][1] + (p_line[i + 1][1] - p_line[i][1]) * t;
		}
	}
	return 0;
}

V2 uv_under(std::span<const Face> p_faces, double p_y, double p_z) {
	double nearest = -1e9;
	V2 out{};
	for (const Face &f : p_faces) {
		const V3 &a = f.corners[0].at, &b = f.corners[1].at, &c = f.corners[2].at;
		const double det = (b[1] - a[1]) * (c[2] - a[2]) - (c[1] - a[1]) * (b[2] - a[2]);
		const double s = ((p_y - a[1]) * (c[2] - a[2]) - (c[1] - a[1]) * (p_z - a[2])) / det;
		const double t = ((b[1] - a[1]) * (p_z - a[2]) - (p_y - a[1]) * (b[2] - a[2])) / det;
		const double inside = std::min({ s, t, 1 - s - t });
		if (inside > nearest) {
			nearest = inside;
			for (size_t k = 0; k < 2; ++k) {
				out[k] = f.corners[0].uv[k] * (1 - s - t) + f.corners[1].uv[k] * s + f.corners[2].uv[k] * t;
			}
		}
	}
	return out;
}

// STAND-IN: the groove edges, {depth below the bind origin, z}, are traced off the painted magazine by eye.
// Settle: the owner's feedback.
const std::array<std::vector<V2>, 6> kMagazineEdges{ {
		{ { 0.1033, 0.0522 }, { 0.140, 0.0517 }, { 0.170, 0.0523 }, { 0.190, 0.0538 }, { 0.210, 0.0560 }, { 0.230, 0.0602 },
				{ 0.250, 0.0648 }, { 0.270, 0.0703 }, { 0.2982, 0.0822 } },
		{ { 0.1033, 0.0558 }, { 0.140, 0.0552 }, { 0.170, 0.0560 }, { 0.190, 0.0575 }, { 0.210, 0.0603 }, { 0.230, 0.0647 },
				{ 0.250, 0.0698 }, { 0.270, 0.0762 }, { 0.2967, 0.0855 } },
		{ { 0.1033, 0.0647 }, { 0.140, 0.0645 }, { 0.170, 0.0657 }, { 0.190, 0.0672 }, { 0.210, 0.0700 }, { 0.230, 0.0742 },
				{ 0.250, 0.0800 }, { 0.270, 0.0863 }, { 0.2923, 0.0945 } },
		{ { 0.1033, 0.0688 }, { 0.140, 0.0687 }, { 0.170, 0.0700 }, { 0.190, 0.0715 }, { 0.210, 0.0742 }, { 0.230, 0.0788 },
				{ 0.250, 0.0847 }, { 0.270, 0.0913 }, { 0.2908, 0.0978 } },
		{ { 0.1033, 0.0795 }, { 0.140, 0.0798 }, { 0.170, 0.0807 }, { 0.190, 0.0822 }, { 0.210, 0.0855 }, { 0.230, 0.0905 },
				{ 0.250, 0.0963 }, { 0.270, 0.1023 }, { 0.2858, 0.1085 } },
		{ { 0.1033, 0.0878 }, { 0.140, 0.0875 }, { 0.170, 0.0890 }, { 0.190, 0.0910 }, { 0.210, 0.0937 }, { 0.230, 0.0988 },
				{ 0.250, 0.1048 }, { 0.270, 0.1103 }, { 0.2822, 0.1162 } },
} };

std::string press_magazine(DetailMesh &r_mesh, int32_t p_magazine) {
	constexpr double kSide = 0.0113, kDepth = 0.0009, kSlope = 0.0007;
	const std::array<V2, 7> front{ { { -0.0930, 0.0416 }, { -0.1033, 0.0416 }, { -0.1780, 0.0416 }, { -0.2100, 0.0438 },
			{ -0.2411, 0.0501 }, { -0.2717, 0.0591 }, { -0.3035, 0.0719 } } };
	const std::array<V2, 7> back{ { { -0.0929, 0.1052 }, { -0.1033, 0.1052 }, { -0.1742, 0.1052 }, { -0.1970, 0.1061 },
			{ -0.2241, 0.1115 }, { -0.2507, 0.1193 }, { -0.2761, 0.1299 } } };
	for (const double side : { -1.0, 1.0 }) {
		std::vector<Face> taken;
		r_mesh.drop([&](const Face &p_f) {
			const bool hit = p_f.bone == p_magazine && p_f.plane_normal()[0] * side > 0.99 &&
					std::ranges::all_of(p_f.corners, [&](const Corner &p_c) { return std::abs(p_c.at[0] - side * kSide) < 1e-4; });
			if (hit) {
				taken.push_back(p_f);
			}
			return hit;
		});
		if (taken.size() != 11) {
			return "the magazine's sides are not where the recipe expects them";
		}
		struct Row {
			std::vector<V3> at;
		};
		std::vector<Row> rows;
		const auto row = [&](const V2 &p_front, const V2 &p_back, double p_depth) {
			const auto on = [&](double p_s) {
				return V2{ p_front[0] + (p_back[0] - p_front[0]) * p_s, p_front[1] + (p_back[1] - p_front[1]) * p_s };
			};
			Row r;
			const auto push = [&](const V2 &p_yz, double p_in) { r.at.push_back({ side * (kSide - p_in), p_yz[0], p_yz[1] }); };
			push(p_front, 0);
			for (size_t e = 0; e < kMagazineEdges.size(); ++e) {
				double lo = 0, hi = 1;
				for (int i = 0; i < 40; ++i) {
					const double m = 0.5 * (lo + hi);
					const V2 q = on(m);
					(line_at(kMagazineEdges[e], std::max(-q[0], 0.1033)) > q[1] ? lo : hi) = m;
				}
				const double inset = kSlope / std::hypot(p_back[0] - p_front[0], p_back[1] - p_front[1]);
				if (e % 2 == 0) {
					push(on(lo), 0);
					push(on(lo + inset), p_depth);
				} else {
					push(on(lo - inset), p_depth);
					push(on(lo), 0);
				}
			}
			push(p_back, 0);
			rows.push_back(std::move(r));
		};
		constexpr int kSteps = 4;
		row(front[0], back[0], 0);
		for (size_t i = 1; i + 1 < front.size(); ++i) {
			for (int k = 0; k < kSteps; ++k) {
				const double t = double(k) / kSteps;
				row({ front[i][0] + (front[i + 1][0] - front[i][0]) * t, front[i][1] + (front[i + 1][1] - front[i][1]) * t },
						{ back[i][0] + (back[i + 1][0] - back[i][0]) * t, back[i][1] + (back[i + 1][1] - back[i][1]) * t },
						i == 1 && k == 0 ? 0.0 : kDepth);
			}
		}
		row(front.back(), back.back(), 0);
		for (size_t r = 0; r + 1 < rows.size(); ++r) {
			for (size_t c = 0; c + 1 < rows[r].at.size(); ++c) {
				const std::array<V3, 4> q{ rows[r].at[c], rows[r].at[c + 1], rows[r + 1].at[c + 1], rows[r + 1].at[c] };
				V3 n = unit(cross(sub(q[2], q[0]), sub(q[3], q[1])));
				n = n[0] * side < 0 ? scale(n, -1) : n;
				std::array<Corner, 4> k;
				for (size_t i = 0; i < 4; ++i) {
					const V2 uv = uv_under(taken, q[i][1], q[i][2]);
					k[i] = flat(q[i], n, uv[0], uv[1]);
				}
				r_mesh.quad(p_magazine, k, { side, 0, 0 });
			}
		}
		if (side > 0) {
			const V2 a = uv_under(taken, -0.165, 0.0900), b = uv_under(taken, -0.115, 0.1040);
			const UvPatch paint{ a, b };
			const V3 along = unit({ 0, 0.0274, 0.0580 }), down = unit({ 0, -0.0580, 0.0274 });
			const V3 rear = add(V3{ 0, -0.3042, 0.0692 }, scale(along, -0.0010));
			constexpr double kLong = 0.0690, kThick = 0.0030, kWide = 0.0126, kEdge = 0.0007;
			const auto at = [&](double p_x, double p_along, double p_down) {
				return add(V3{ p_x, 0, 0 }, add(rear, add(scale(along, p_along), scale(down, p_down))));
			};
			const auto ring = [&](double p_in, double p_down) {
				return std::array<V3, 4>{ at(-kWide + p_in, p_in, p_down), at(kWide - p_in, p_in, p_down),
					at(kWide - p_in, kLong - p_in, p_down), at(-kWide + p_in, kLong - p_in, p_down) };
			};
			const std::array<std::array<V3, 4>, 4> rings{ ring(kEdge, -0.0004), ring(0, kEdge - 0.0004), ring(0, kThick - kEdge),
				ring(kEdge, kThick) };
			const std::array<V3, 4> out{ scale(along, -1), kX, along, V3{ -1, 0, 0 } };
			panel(r_mesh, p_magazine, rings[0], scale(down, -1), paint);
			panel(r_mesh, p_magazine, rings[3], down, paint);
			for (size_t r = 0; r + 1 < rings.size(); ++r) {
				for (size_t e = 0; e < 4; ++e) {
					const V3 n = unit(add(out[e], scale(down, double(r) - 1.0)));
					panel(r_mesh, p_magazine, { rings[r][e], rings[r][(e + 1) % 4], rings[r + 1][(e + 1) % 4], rings[r + 1][e] }, n, paint);
				}
			}
		}
	}
	return {};
}

std::string detail_m416(DetailMesh &r_mesh, std::span<const anim::SkinBind> p_binds) {
	const int32_t root = bind_of(p_binds, "Wep_Root");
	const int32_t magazine = bind_of(p_binds, "Wep_Mag");
	if (root < 0 || magazine < 0) {
		return "no Wep_Root or Wep_Mag bind";
	}
	RailCut top{ root, { { -0.0105, 0.0778, 0.29 }, { 0.0105, 0.0820, 0.70 } }, kY, 0.07825, kToothChamfer, kTopTeeth };
	RailCut left{ root, { { 0.0248, 0.0338, 0.470 }, { 0.0290, 0.0546, 0.700 } }, kX, 0.02495, kToothChamfer, kSideTeeth };
	RailCut right = left;
	right.box = { { -0.0290, 0.0338, 0.470 }, { -0.0252, 0.0546, 0.700 } };
	right.outward = { -1, 0, 0 };
	right.floor = 0.02545;
	RailCut bottom{ root, { { -0.0105, 0.0078, 0.470 }, { 0.0105, 0.0118, 0.708 } }, { 0, -1, 0 }, -0.01135, kToothChamfer,
		kBottomTeeth };
	for (const RailCut *cut : { &top, &left, &right, &bottom }) {
		if (r_mesh.cut_rail(*cut) < 6) {
			return "a rail is not where the recipe expects it";
		}
	}
	const V3 left_side = kX, right_side{ -1, 0, 0 };
	const RoundPart parts[] = {
		{ around({ -0.0243, 0.0158, 0.4915 }, { -0.0211, 0.0286, 0.5034 }), right_side, {}, 0.0042, 0.0012, 0.0007 },
		{ around({ 0.0207, 0.0158, 0.4915 }, { 0.0239, 0.0286, 0.5034 }), left_side, {}, 0.0042, 0.0012, 0.0007 },
		{ around({ -0.0206, 0.0176, 0.6855 }, { -0.0175, 0.0250, 0.6924 }), right_side, {}, 0.0019, 0.0014, 0 },
		{ around({ 0.0170, 0.0176, 0.6855 }, { 0.0202, 0.0250, 0.6924 }), left_side, {}, 0.0019, 0.0014, 0 },
		{ around({ -0.0140, 0.0121, 0.2800 }, { -0.0118, 0.0237, 0.2910 }), right_side },
		{ around({ -0.0135, -0.0025, 0.3018 }, { -0.0119, 0.0085, 0.3135 }), right_side },
		{ around({ 0.0111, 0.0146, 0.2822 }, { 0.0134, 0.0213, 0.2886 }), left_side },
		{ around({ 0.0146, 0.0114, 0.4551 }, { 0.0161, 0.0211, 0.4644 }), left_side },
		{ around({ -0.0234, 0.0306, 0.3567 }, { -0.0203, 0.0336, 0.4692 }), kZ },
		{ around({ -0.0152, 0.0194, 0.0604 }, { 0.0152, 0.0499, 0.2463 }), kZ, V3{ 0, 0.0347, 0 } },
		{ around({ -0.0174, 0.0175, 0.2419 }, { 0.0174, 0.0524, 0.2559 }), kZ, V3{ 0, 0.0350, 0 } },
		{ around({ -0.0402, 0.0345, 0.2585 }, { -0.0213, 0.0522, 0.2759 }), unit({ -0.3523, 0.0477, -0.9347 }),
				V3{ -0.0321, 0.0434, 0.2615 } },
	};
	std::string error;
	round_parts(r_mesh, root, parts, error);
	if (!error.empty()) {
		return error;
	}
	detail_muzzle(r_mesh, root);
	if (std::string pressed = press_magazine(r_mesh, magazine); !pressed.empty()) {
		return pressed;
	}
	const auto stock_part = [&](double p_above, double p_from, double p_to) {
		return [=](const Face &p_f) {
			return p_f.bone == root && p_f.low()[1] > p_above && p_f.low()[2] > p_from && p_f.high()[2] < p_to;
		};
	};
	r_mesh.round(stock_part(0.0340, -0.0185, 0.1495), { 0, 0.0361, 0 }, kZ, kRoundLevels);
	r_mesh.round(stock_part(0.0135, 0.1490, 0.1530), { 0, 0.0350, 0 }, kZ, kRoundLevels);
	r_mesh.round(
			[&](const Face &p_f) {
				const V3 lo = p_f.low(), hi = p_f.high();
				return p_f.bone == root && lo[2] > 0.2515 && hi[2] < 0.3625 && lo[1] > 0.0325 && hi[1] < 0.0560 &&
						std::max(-lo[0], hi[0]) < 0.0204 && std::max(std::hypot(lo[0], lo[1] - 0.0405), std::hypot(hi[0], hi[1] - 0.0405)) > 0.0170;
			},
			{ 0, 0.0405, 0 }, kZ, kRoundLevels);
	r_mesh.round(
			[&](const Face &p_f) {
				const V3 lo = p_f.low(), hi = p_f.high();
				return p_f.bone == root && lo[2] > 0.2515 && hi[2] < 0.2725 && lo[1] > 0.0535 && std::max(-lo[0], hi[0]) < 0.0106;
			},
			{ 0, 0.0157, 0 }, kZ, kRoundLevels);
	finish(r_mesh);
	open_handguard(r_mesh, root);
	return {};
}

std::string detail_m416_sight(DetailMesh &r_mesh) {
	const RoundPart parts[] = {
		{ around({ -0.0107, 0.0071, -0.1960 }, { 0.0107, 0.0279, -0.1710 }), unit({ 0, 0.9543, 0.2989 }),
				V3{ 0, 0.0177, -0.1836 } },
		{ around({ -0.0037, -0.0135, 0.2026 }, { -0.0029, -0.0059, 0.2063 }), { -1, 0, 0 } },
		{ around({ 0.0029, -0.0135, 0.2026 }, { 0.0038, -0.0059, 0.2063 }), kX },
		{ around({ 0.0134, 0.0100, -0.2047 }, { 0.0149, 0.0145, -0.2004 }), kX },
		{ around({ -0.0159, -0.0026, -0.1929 }, { -0.0145, 0.0026, -0.1877 }), { -1, 0, 0 } },
		{ around({ 0.0145, -0.0026, -0.1929 }, { 0.0159, 0.0026, -0.1877 }), kX },
	};
	std::string error;
	round_parts(r_mesh, 0, parts, error);
	r_mesh.round([](const Face &p_f) { return p_f.low()[2] > 0.2005 && p_f.low()[1] > 0.0150; }, { 0, 0.0222, 0 }, kZ, kRoundLevels);
	finish(r_mesh);
	return error;
}

}

WeaponDetailResult apply_weapon_detail(
		PreparedMesh &r_mesh, std::span<const anim::SkinBind> p_binds, std::span<const DetailSurface> p_surfaces) {
	WeaponDetailResult out;
	out.triangles_before = out.triangles_after = r_mesh.triangles;
	const std::string name = core::to_lower_ascii(r_mesh.name);
	const size_t expected = name == kM416 ? kM416Triangles : name == kM416Sight ? kM416SightTriangles : 0;
	DetailMesh mesh;
	size_t largest = 0;
	std::vector<size_t> taken;
	for (size_t i = 0; i < r_mesh.surfaces.size(); ++i) {
		const PreparedSurface &s = r_mesh.surfaces[i];
		const size_t n = s.vertex_count();
		// WHY: the tool carries normals, tangents, three UV sets, colours and eight bent bones; one with more keeps retail's.
		const bool mask = std::min(s.aabb_max[0] - s.aabb_min[0], s.aabb_max[1] - s.aabb_min[1]) > kMask &&
				s.aabb_max[2] - s.aabb_min[2] < kMaskDepth;
		if (i >= p_surfaces.size() || p_surfaces[i] == DetailSurface::Retail || s.indices.empty() || mask || s.normals.size() != n * 3 ||
				s.uv0.size() != n * 2 || (!s.colors.empty() && s.colors.size() != n * 4) || !s.uv_radiosity.empty() || !s.receiver_uv2.empty() ||
				!s.receiver_tangent.empty() || !s.decal_light.empty() || !s.parts.empty() || !mesh.take(s, int32_t(i))) {
			continue;
		}
		if (taken.empty() || s.indices.size() > r_mesh.surfaces[largest].indices.size()) {
			largest = i;
		}
		taken.push_back(i);
	}
	if (taken.empty()) {
		out.error = "no solid surface";
		return out;
	}
	if (expected != 0 && r_mesh.surfaces[largest].indices.size() != expected * 3) {
		out.error = "not the mesh the recipe was measured on";
		return out;
	}
	mesh.weld();
	mesh.draw_on(int32_t(largest));
	if (name == kM416) {
		out.error = detail_m416(mesh, p_binds);
	} else if (name == kM416Sight) {
		out.error = detail_m416_sight(mesh);
	} else {
		const auto wrap = [&](const Face &p_f) { return p_surfaces[size_t(p_f.surface)] == DetailSurface::Wrap; };
		const std::vector<Face> retail = std::ranges::any_of(mesh.faces(), wrap) ? mesh.faces() : std::vector<Face>();
		out.error = build_plain_rails(mesh, name, p_binds);
		finish(mesh);
		if (!retail.empty()) {
			mesh.keep_on_top(retail, wrap);
		}
		if (out.error.empty()) {
			out.error = cut_painted_rails(mesh, name, p_binds);
		}
		if (out.error.empty()) {
			out.error = sink_painted_holes(mesh, name, p_binds);
		}
	}
	if (out.error.empty() && !mesh.finite()) {
		out.error = "the detail is not finite";
	}
	if (!out.error.empty()) {
		return out;
	}
	for (const size_t i : taken) {
		PreparedSurface &s = r_mesh.surfaces[i];
		const size_t vertices = s.vertex_count(), triangles = s.indices.size() / 3;
		mesh.write(s, int32_t(i));
		r_mesh.vertices += s.vertex_count() - vertices;
		r_mesh.triangles += s.indices.size() / 3 - triangles;
	}
	out.triangles_after = r_mesh.triangles;
	out.applied = true;
	return out;
}

}
