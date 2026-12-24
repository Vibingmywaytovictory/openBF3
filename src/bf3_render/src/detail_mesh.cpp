#include "detail_mesh.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>

namespace bf3::render::detail {

V3 add(const V3 &p_a, const V3 &p_b) {
	return { p_a[0] + p_b[0], p_a[1] + p_b[1], p_a[2] + p_b[2] };
}
V3 sub(const V3 &p_a, const V3 &p_b) {
	return { p_a[0] - p_b[0], p_a[1] - p_b[1], p_a[2] - p_b[2] };
}
V3 scale(const V3 &p_a, double p_s) {
	return { p_a[0] * p_s, p_a[1] * p_s, p_a[2] * p_s };
}
double dot(const V3 &p_a, const V3 &p_b) {
	return p_a[0] * p_b[0] + p_a[1] * p_b[1] + p_a[2] * p_b[2];
}
V3 cross(const V3 &p_a, const V3 &p_b) {
	return { p_a[1] * p_b[2] - p_a[2] * p_b[1], p_a[2] * p_b[0] - p_a[0] * p_b[2], p_a[0] * p_b[1] - p_a[1] * p_b[0] };
}
V3 unit(const V3 &p_a) {
	const double l = std::sqrt(dot(p_a, p_a));
	return l > 1e-15 ? scale(p_a, 1.0 / l) : V3{ 0, 1, 0 };
}

namespace {

constexpr double kTwoPi = 2.0 * std::numbers::pi;

Corner mix(const Corner &p_a, const Corner &p_b, double p_t) {
	Corner out;
	out.at = add(scale(p_a.at, 1 - p_t), scale(p_b.at, p_t));
	out.normal = unit(add(scale(p_a.normal, 1 - p_t), scale(p_b.normal, p_t)));
	for (size_t k = 0; k < out.uv.size(); ++k) {
		out.uv[k] = p_a.uv[k] + (p_b.uv[k] - p_a.uv[k]) * p_t;
	}
	for (size_t k = 0; k < out.skin.size(); ++k) {
		out.skin[k] = p_a.skin[k] + (p_b.skin[k] - p_a.skin[k]) * float(p_t);
	}
	return out;
}

struct Texels {
	V3 origin{}, e1{}, e2{};
	std::array<Uvs, 3> uv{};

	explicit Texels(const Face &p_f) :
			origin(p_f.corners[0].at), e1(sub(p_f.corners[1].at, origin)), e2(sub(p_f.corners[2].at, origin)),
			uv{ p_f.corners[0].uv, p_f.corners[1].uv, p_f.corners[2].uv } {}

	Uvs operator()(const V3 &p_at) const {
		const V3 d = sub(p_at, origin);
		const double d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2), det = d11 * d22 - d12 * d12;
		// WHY: retail meshes hold a few triangles without area, which have no texel gradient to follow.
		if (det <= 1e-12 * d11 * d22 || det <= 0) {
			return uv[0];
		}
		const double s = (dot(d, e1) * d22 - dot(d, e2) * d12) / det, t = (dot(d, e2) * d11 - dot(d, e1) * d12) / det;
		Uvs out{};
		for (size_t k = 0; k < out.size(); ++k) {
			out[k] = uv[0][k] + s * (uv[1][k] - uv[0][k]) + t * (uv[2][k] - uv[0][k]);
		}
		return out;
	}
};

double doubled_area(const Face &p_f) {
	const V3 n = cross(sub(p_f.corners[1].at, p_f.corners[0].at), sub(p_f.corners[2].at, p_f.corners[0].at));
	return std::sqrt(dot(n, n));
}

std::vector<Corner> clip(const std::vector<Corner> &p_polygon, int p_axis, double p_at, bool p_above) {
	std::vector<Corner> out;
	for (size_t i = 0; i < p_polygon.size(); ++i) {
		const Corner &a = p_polygon[i], &b = p_polygon[(i + 1) % p_polygon.size()];
		const double da = p_above ? a.at[size_t(p_axis)] - p_at : p_at - a.at[size_t(p_axis)];
		const double db = p_above ? b.at[size_t(p_axis)] - p_at : p_at - b.at[size_t(p_axis)];
		if (da >= 0) {
			out.push_back(a);
		}
		if ((da > 0 && db < 0) || (da < 0 && db > 0)) {
			out.push_back(mix(a, b, da / (da - db)));
		}
	}
	return out;
}

void divide(const Face &p_face, const std::array<std::optional<Corner>, 3> &p_mid, std::vector<Face> &r_out) {
	const V3 plane = p_face.plane_normal();
	const auto push = [&](const Corner &p_a, const Corner &p_b, const Corner &p_c) {
		Face g = p_face;
		g.corners = { p_a, p_b, p_c };
		// WHY: a cap's thin faces fold over where its rim bends past them; the folded slivers would face backwards.
		if (dot(g.plane_normal(), plane) > 0) {
			r_out.push_back(g);
		}
	};
	const auto &v = p_face.corners;
	const int count = int(p_mid[0].has_value()) + int(p_mid[1].has_value()) + int(p_mid[2].has_value());
	if (count == 0) {
		r_out.push_back(p_face);
	} else if (count == 3) {
		push(v[0], *p_mid[0], *p_mid[2]);
		push(*p_mid[0], v[1], *p_mid[1]);
		push(*p_mid[2], *p_mid[1], v[2]);
		push(*p_mid[0], *p_mid[1], *p_mid[2]);
	} else {
		size_t s = 0;
		while (count == 1 ? !p_mid[s].has_value() : p_mid[(s + 2) % 3].has_value()) {
			++s;
		}
		const Corner &a = v[s], &b = v[(s + 1) % 3], &c = v[(s + 2) % 3];
		if (count == 1) {
			push(a, *p_mid[s], c);
			push(*p_mid[s], b, c);
		} else {
			push(*p_mid[s], b, *p_mid[(s + 1) % 3]);
			push(a, *p_mid[s], *p_mid[(s + 1) % 3]);
			push(a, *p_mid[(s + 1) % 3], c);
		}
	}
}

class Paint {
public:
	Paint(std::vector<Face> p_faces, std::vector<PaintCell> p_cells) : faces_(std::move(p_faces)), cells_(std::move(p_cells)) {}

	const PaintCell *cell(double p_z) const {
		const auto it = std::ranges::find_if(cells_, [&](const PaintCell &p_c) { return p_z >= p_c.now[0] && p_z <= p_c.now[1]; });
		return it == cells_.end() ? nullptr : &*it;
	}
	static double from(const PaintCell &p_c, double p_z) {
		return p_c.painted[0] + (p_z - p_c.now[0]) / (p_c.now[1] - p_c.now[0]) * (p_c.painted[1] - p_c.painted[0]);
	}
	// WHY: the paint runs over several UV charts, so a whole piece reads through the one face under its middle.
	void take(std::span<Corner> r_corners, std::span<const V3> p_from, const V3 &p_normal) const {
		V3 middle{};
		for (const V3 &p : p_from) {
			middle = add(middle, scale(p, 1.0 / double(p_from.size())));
		}
		const Face *best = nullptr;
		double least = 1e18;
		for (const Face &f : faces_) {
			const double away = 1.0 - dot(f.plane_normal(), p_normal);
			const double cost = distance(f, middle) + (away > 0.1 ? away : 0.0);
			if (doubled_area(f) > 1e-9 && cost < least) {
				least = cost;
				best = &f;
			}
		}
		if (best == nullptr) {
			return;
		}
		const Texels texels(*best);
		for (size_t i = 0; i < r_corners.size(); ++i) {
			r_corners[i].uv = texels(p_from[i]);
		}
	}
	void follow(std::vector<Corner> &r_polygon, const V3 &p_normal) const {
		if (cells_.empty() || r_polygon.size() < 3) {
			return;
		}
		double z = 0;
		for (const Corner &c : r_polygon) {
			z += c.at[2] / double(r_polygon.size());
		}
		const PaintCell *at = cell(z);
		if (at == nullptr) {
			return;
		}
		std::vector<V3> source;
		for (const Corner &c : r_polygon) {
			source.push_back({ c.at[0], c.at[1], from(*at, c.at[2]) });
		}
		take(r_polygon, source, p_normal);
	}

private:
	static double distance(const Face &p_f, const V3 &p_at) {
		const V3 n = p_f.plane_normal();
		double out = std::abs(dot(n, sub(p_at, p_f.corners[0].at)));
		for (size_t k = 0; k < 3; ++k) {
			const V3 &a = p_f.corners[k].at, &b = p_f.corners[(k + 1) % 3].at;
			const V3 inward = unit(cross(sub(b, a), n));
			out += std::max(0.0, -dot(inward, sub(p_at, a)));
		}
		return out;
	}

	std::vector<Face> faces_;
	std::vector<PaintCell> cells_;
};

void basis(const V3 &p_axis, V3 &r_u, V3 &r_v) {
	r_u = unit(cross(std::abs(p_axis[1]) < 0.9 ? V3{ 0, 1, 0 } : V3{ 1, 0, 0 }, p_axis));
	r_v = cross(p_axis, r_u);
}

}

V3 Face::plane_normal() const {
	return unit(cross(sub(corners[2].at, corners[0].at), sub(corners[1].at, corners[0].at)));
}

V3 Face::low() const {
	V3 out = corners[0].at;
	for (const Corner &c : corners) {
		for (size_t a = 0; a < 3; ++a) {
			out[a] = std::min(out[a], c.at[a]);
		}
	}
	return out;
}

V3 Face::high() const {
	V3 out = corners[0].at;
	for (const Corner &c : corners) {
		for (size_t a = 0; a < 3; ++a) {
			out[a] = std::max(out[a], c.at[a]);
		}
	}
	return out;
}

bool Box::holds(const Face &p_face) const {
	const V3 lo = p_face.low(), hi = p_face.high();
	return lo[0] >= low[0] && lo[1] >= low[1] && lo[2] >= low[2] && hi[0] <= high[0] && hi[1] <= high[1] && hi[2] <= high[2];
}

namespace {

void face_outward(Face &r_face) {
	const V3 plane = r_face.plane_normal();
	for (Corner &c : r_face.corners) {
		c.normal = dot(c.normal, plane) < 0 ? plane : c.normal;
	}
}

}

bool DetailMesh::take(const PreparedSurface &p_surface, int32_t p_index) {
	constexpr float kRigid = 0.99f;
	const std::vector<float> &weights = p_surface.weights;
	bool bent = false;
	for (size_t v = 0; v + 3 < weights.size() && !bent; v += 4) {
		bent = std::max({ weights[v], weights[v + 1], weights[v + 2], weights[v + 3] }) <= kRigid;
	}
	if (bent) {
		std::vector<int32_t> known = bent_;
		for (size_t l = 0; l < weights.size(); ++l) {
			const int32_t bone = p_surface.bones[l];
			if (weights[l] > 0 && std::ranges::find(known, bone) == known.end()) {
				known.push_back(bone);
			}
		}
		if (known.size() > kBentBones) {
			return false;
		}
		bent_ = std::move(known);
	}
	const auto corner = [&](int32_t p_i) {
		const size_t i = size_t(p_i);
		Corner c;
		c.at = { p_surface.positions[i * 3], p_surface.positions[i * 3 + 1], p_surface.positions[i * 3 + 2] };
		c.normal = { p_surface.normals[i * 3], p_surface.normals[i * 3 + 1], p_surface.normals[i * 3 + 2] };
		size_t k = 0;
		for (const std::vector<float> *set : { &p_surface.uv0, &p_surface.uv1, &p_surface.uv2 }) {
			for (size_t a = 0; a < 2; ++a, ++k) {
				c.uv[k] = set->empty() ? 0.0 : (*set)[i * 2 + a];
			}
		}
		for (size_t a = 0; a < 4 && !p_surface.colors.empty(); ++a, ++k) {
			c.uv[k] = p_surface.colors[i * 4 + a];
		}
		for (size_t l = i * 4; l < i * 4 + 4 && bent; ++l) {
			if (weights[l] > 0) {
				c.skin[size_t(std::ranges::find(bent_, p_surface.bones[l]) - bent_.begin())] += weights[l];
			}
		}
		return c;
	};
	for (size_t t = 0; t + 2 < p_surface.indices.size(); t += 3) {
		Face f;
		f.surface = p_index;
		for (size_t k = 0; k < 3; ++k) {
			f.corners[k] = corner(p_surface.indices[t + k]);
		}
		// WHY: a few retail faces (the M416's muzzle ring) carry normals that point into the gun, which lights them wrongly.
		if (!bent) {
			face_outward(f);
		}
		if (!p_surface.bones.empty()) {
			const size_t v = size_t(p_surface.indices[t]) * 4;
			size_t best = 0;
			for (size_t l = 1; l < 4; ++l) {
				best = p_surface.weights[v + l] > p_surface.weights[v + best] ? l : best;
			}
			f.bone = bent ? kBent : p_surface.bones[v + best];
		}
		faces_.push_back(f);
	}
	return true;
}

void DetailMesh::weld() {
	std::map<std::array<int64_t, 4>, int32_t> welded;
	std::vector<int32_t> parent;
	const std::function<int32_t(int32_t)> root = [&](int32_t p_i) {
		while (parent[size_t(p_i)] != p_i) {
			p_i = parent[size_t(p_i)] = parent[size_t(parent[size_t(p_i)])];
		}
		return p_i;
	};
	std::vector<int32_t> first(faces_.size());
	for (size_t i = 0; i < faces_.size(); ++i) {
		int32_t before = -1;
		for (const Corner &c : faces_[i].corners) {
			const std::array<int64_t, 4> key{ faces_[i].bone, std::llround(c.at[0] * 1e5), std::llround(c.at[1] * 1e5),
				std::llround(c.at[2] * 1e5) };
			const auto [it, added] = welded.try_emplace(key, int32_t(parent.size()));
			if (added) {
				parent.push_back(it->second);
			}
			if (before >= 0) {
				parent[size_t(root(before))] = root(it->second);
			}
			before = it->second;
		}
		first[i] = before;
	}
	for (size_t i = 0; i < faces_.size(); ++i) {
		faces_[i].component = root(first[i]);
	}
	// WHY: a telescoped part (the radio beacon's antenna) is folded into itself until its bones pull it out, so it has no
	// shape to detail here; its shading then disagrees with its faces, and it stays as retail has it.
	constexpr double kFolded = 0.05;
	constexpr float kWhole = 0.99f;
	using Areas = std::map<int32_t, std::array<double, 2>>;
	const auto measure = [&](const std::function<bool(const Face &)> &p_which) {
		Areas out;
		for (const Face &f : faces_) {
			if (f.bone == kBent && p_which(f)) {
				out[f.component][turned_over(f) ? 1 : 0] += doubled_area(f);
			}
		}
		return out;
	};
	// WHY: a face that moves with one bone keeps its shape, so it tells whether retail shades the whole part inside out, as
	// it does one leg of the shared bipod.
	const Areas stiff = measure([&](const Face &p_f) {
		return std::ranges::any_of(std::views::iota(size_t(0), kBentBones), [&](size_t p_l) {
			return std::ranges::all_of(p_f.corners, [&](const Corner &p_c) { return p_c.skin[p_l] > kWhole; });
		});
	});
	for (Face &f : faces_) {
		const auto it = f.bone == kBent ? stiff.find(f.component) : stiff.end();
		if (it != stiff.end() && it->second[1] > it->second[0]) {
			for (Corner &c : f.corners) {
				c.normal = scale(c.normal, -1.0);
			}
		}
	}
	const Areas bends = measure([](const Face &) { return true; });
	drop([&](const Face &p_f) {
		if (p_f.bone != kBent) {
			return false;
		}
		const std::array<double, 2> &area = bends.at(p_f.component);
		const bool folded = area[1] > kFolded * (area[0] + area[1]);
		if (folded) {
			folded_.push_back(p_f);
		}
		return folded;
	});
	for (Face &f : faces_) {
		if (f.bone == kBent) {
			face_outward(f);
		}
	}
}

int32_t DetailMesh::component_at(const Box &p_box, int32_t p_bone) const {
	std::map<int32_t, bool> inside;
	for (const Face &f : faces_) {
		if (f.bone == p_bone && f.component >= 0) {
			bool &in = inside.try_emplace(f.component, true).first->second;
			in = in && p_box.holds(f);
		}
	}
	int32_t found = -1;
	for (const auto &[component, in] : inside) {
		if (in) {
			if (found >= 0) {
				return -1;
			}
			found = component;
		}
	}
	return found;
}

bool DetailMesh::finite() const {
	return std::ranges::all_of(faces_, [](const Face &p_f) {
		return std::ranges::all_of(p_f.corners, [](const Corner &p_c) {
			const auto real = [](double p_v) { return std::isfinite(p_v); };
			return std::ranges::all_of(p_c.at, real) && std::ranges::all_of(p_c.normal, real) && std::ranges::all_of(p_c.uv, real);
		});
	});
}

size_t DetailMesh::drop(const std::function<bool(const Face &)> &p_which) {
	return std::erase_if(faces_, p_which);
}

void DetailMesh::triangle(int32_t p_bone, const Corner &p_a, const Corner &p_b, const Corner &p_c, const V3 &p_outward) {
	Face f;
	f.bone = p_bone;
	f.surface = surface_;
	f.corners = { p_a, p_b, p_c };
	const V3 n = cross(sub(p_c.at, p_a.at), sub(p_b.at, p_a.at));
	if (dot(n, n) < 1e-22) {
		return;
	}
	if (dot(n, p_outward) < 0) {
		std::swap(f.corners[1], f.corners[2]);
	}
	faces_.push_back(f);
}

void DetailMesh::quad(int32_t p_bone, const std::array<Corner, 4> &p_corners, const V3 &p_outward) {
	triangle(p_bone, p_corners[0], p_corners[1], p_corners[2], p_outward);
	triangle(p_bone, p_corners[0], p_corners[2], p_corners[3], p_outward);
}

size_t DetailMesh::cut_rail(const RailCut &p_cut) {
	std::vector<Face> taken;
	drop([&](const Face &p_f) {
		const bool hit = p_f.bone == p_cut.bone && p_cut.box.holds(p_f) && dot(p_f.plane_normal(), p_cut.outward) > 0.4;
		if (hit) {
			taken.push_back(p_f);
		}
		return hit;
	});
	const auto height = [&](const V3 &p_v) { return dot(p_v, p_cut.outward); };
	const auto lowered = [&](Corner p_c, double p_drop) {
		const double h = std::max(p_cut.floor, height(p_c.at) - p_drop);
		p_c.at = add(p_c.at, scale(p_cut.outward, h - height(p_c.at)));
		return p_c;
	};
	const auto fan = [&](const std::vector<Corner> &p_polygon, int32_t p_bone, const V3 &p_outward) {
		for (size_t i = 2; i < p_polygon.size(); ++i) {
			triangle(p_bone, p_polygon[0], p_polygon[i - 1], p_polygon[i], p_outward);
		}
	};
	for (const Face &f : taken) {
		const V3 n = f.plane_normal();
		const Corner &a = f.corners[0], &b = f.corners[1], &c = f.corners[2];
		const V3 e1 = sub(b.at, a.at), e2 = sub(c.at, a.at);
		const double w1 = dot(e1, cross(n, V3{ 0, 0, 1 })), w2 = dot(e2, cross(n, V3{ 0, 0, 1 }));
		const double det = w1 * e2[2] - w2 * e1[2];
		const double du1 = b.uv[0] - a.uv[0], du2 = c.uv[0] - a.uv[0];
		const double u_per_z = std::abs(det) > 1e-15 ? (w1 * du2 - w2 * du1) / det : 0.0;
		const std::vector<Corner> whole{ a, b, c };
		if (std::abs(u_per_z) < 0.1) {
			fan(whole, f.bone, n);
			continue;
		}
		const auto z_of = [&](double p_texel) { return a.at[2] + (p_texel / p_cut.texture_size - a.uv[0]) / u_per_z; };
		const double lo = f.low()[2], hi = f.high()[2];
		double cursor = lo;
		std::vector<Interval> teeth;
		for (const Interval &t : p_cut.teeth) {
			const double z0 = z_of(t[0]), z1 = z_of(t[1]);
			teeth.push_back({ std::min(z0, z1), std::max(z0, z1) });
		}
		std::sort(teeth.begin(), teeth.end());
		const auto groove = [&](double p_from, double p_to) {
			std::vector<Corner> piece = clip(clip(whole, 2, p_from, true), 2, p_to, false);
			for (Corner &v : piece) {
				v = lowered(v, 1.0);
				v.normal = p_cut.outward;
			}
			fan(piece, f.bone, p_cut.outward);
		};
		const auto side = [&](double p_z, double p_facing) {
			std::vector<Corner> line;
			for (size_t i = 0; i < 3; ++i) {
				const Corner &p = whole[i], &q = whole[(i + 1) % 3];
				if ((p.at[2] - p_z) * (q.at[2] - p_z) < 0) {
					line.push_back(mix(p, q, (p_z - p.at[2]) / (q.at[2] - p.at[2])));
				}
			}
			if (line.size() != 2) {
				return;
			}
			const V3 facing{ 0, 0, p_facing };
			std::array<Corner, 4> wall{ lowered(line[0], p_cut.chamfer), lowered(line[1], p_cut.chamfer), lowered(line[1], 1.0),
				lowered(line[0], 1.0) };
			for (size_t i = 0; i < 4; ++i) {
				wall[i].normal = facing;
				// STAND-IN: a tooth's side takes the 1 to 3 texels of painted shadow beside it. Settle: owner's eye.
				wall[i].uv[0] += p_facing * (u_per_z > 0 ? 1 : -1) * (i < 2 ? 1.0 : 3.0) / p_cut.texture_size;
			}
			quad(f.bone, wall, facing);
		};
		for (const Interval &t : teeth) {
			if (t[1] <= lo || t[0] >= hi) {
				continue;
			}
			if (t[0] > cursor) {
				groove(cursor, t[0]);
			}
			const bool front = t[0] > lo, back = t[1] < hi;
			const double in0 = front ? t[0] + p_cut.chamfer : lo, in1 = back ? t[1] - p_cut.chamfer : hi;
			fan(clip(clip(whole, 2, in0, true), 2, in1, false), f.bone, n);
			for (const bool end : { false, true }) {
				if (end ? !back : !front) {
					continue;
				}
				const double edge = end ? t[1] : t[0], inner = end ? in1 : in0, facing = end ? 1.0 : -1.0;
				std::vector<Corner> piece = clip(clip(whole, 2, std::min(edge, inner), true), 2, std::max(edge, inner), false);
				const V3 tilted = unit(add(n, V3{ 0, 0, facing }));
				for (Corner &v : piece) {
					v = lowered(v, p_cut.chamfer * std::clamp(std::abs(v.at[2] - inner) / p_cut.chamfer, 0.0, 1.0));
					v.normal = tilted;
				}
				fan(piece, f.bone, tilted);
				side(edge, facing);
			}
			cursor = std::max(cursor, t[1]);
		}
		if (cursor < hi) {
			groove(cursor, hi);
		}
	}
	return taken.size();
}

std::vector<PaintCell> repaint(std::span<const Interval> p_grooves, std::span<const Interval> p_painted, const Interval &p_reach,
		const Interval &p_paint) {
	constexpr double kInside = 0.00025;
	const auto middle = [](const Interval &p_i) { return 0.5 * (p_i[0] + p_i[1]); };
	// WHY: a painted screw or scratch sits on one tooth, so a tooth read once is read again only where none is as near.
	const double again = 0.6 * (p_painted.back()[0] - p_painted.front()[0]) / double(p_painted.size() - 1);
	const auto nearest = [&](const Interval &p_now, std::span<const Interval> p_of, std::set<double> &r_read) {
		const Interval &best = *std::ranges::min_element(p_of, {}, [&](const Interval &p_i) {
			return std::abs(middle(p_i) - middle(p_now)) + (r_read.contains(p_i[0]) ? again : 0.0);
		});
		r_read.insert(best[0]);
		return Interval{ best[0] + kInside, best[1] - kInside };
	};
	std::vector<Interval> teeth;
	for (size_t i = 1; i < p_painted.size(); ++i) {
		teeth.push_back({ p_painted[i - 1][1], p_painted[i][0] });
	}
	const double tooth_width = teeth.front()[1] - teeth.front()[0], first = p_painted.front()[0], last = p_painted.back()[1];
	for (const Interval &end : { Interval{ std::max(p_paint[0], first - tooth_width), first }, Interval{ last, std::min(p_paint[1], last + tooth_width) } }) {
		if (end[1] - end[0] > 0.5 * tooth_width) {
			teeth.push_back(end);
		}
	}
	std::vector<PaintCell> out;
	std::set<double> read_teeth, read_grooves;
	double cursor = p_reach[0];
	const auto tooth = [&](double p_to) {
		const Interval now{ cursor, p_to };
		out.push_back({ now, nearest(now, teeth, read_teeth), false });
	};
	for (const Interval &g : p_grooves) {
		tooth(g[0]);
		out.push_back({ g, nearest(g, p_painted, read_grooves), true });
		cursor = g[1];
	}
	tooth(p_reach[1]);
	return out;
}

size_t DetailMesh::build_rail(const RailBuild &p_rail) {
	// SOURCE: bf3dump vm export: the HK417's rails, which BF3 models whole, are 20.2 mm wide with a 15 mm flat and 3 mm deep
	// grooves; the M16A4's and M4A1's are plain boxes.
	constexpr double kFlat = 0.0073, kWidest = 0.0101, kDepth = 0.003, kSlack = 0.0004;
	const double height = p_rail.face * p_rail.sign;
	const Interval reach{ p_rail.cells.front().now[0], p_rail.cells.back().now[1] };
	std::vector<Face> plain;
	drop([&](const Face &p_f) {
		const bool hit = p_f.bone == p_rail.bone && std::ranges::all_of(p_f.corners, [&](const Corner &p_c) {
			const double depth = height - p_c.at[p_rail.up] * p_rail.sign;
			return std::abs(p_c.at[p_rail.across] - p_rail.centre) < p_rail.plain_half + kSlack && depth > -kSlack &&
					depth < p_rail.clear && p_c.at[2] > reach[0] - 0.001 && p_c.at[2] < reach[1] + 0.001;
		});
		if (hit) {
			plain.push_back(p_f);
		}
		return hit;
	});
	if (plain.empty()) {
		return 0;
	}
	const size_t taken = plain.size();
	const int32_t surface = plain.front().surface;
	surface_ = surface;
	const Paint paint(std::move(plain), p_rail.cells);
	const auto place = [&](double p_across, double p_depth, double p_z) {
		V3 out{};
		out[p_rail.across] = p_rail.centre + p_across;
		out[p_rail.up] = (height - p_depth) * p_rail.sign;
		out[2] = p_z;
		return out;
	};
	const auto direction = [&](double p_across, double p_up) {
		V3 out{};
		out[p_rail.across] = p_across;
		out[p_rail.up] = p_up * p_rail.sign;
		return unit(out);
	};
	struct Side {
		V2 a{}, b{}, from_a{}, from_b{};
		bool tooth = false;
		bool groove = false;
	};
	std::vector<Side> sides{ { { -kFlat, 0 }, { kFlat, 0 }, { -p_rail.plain_flat, 0 }, { p_rail.plain_flat, 0 }, true, false },
		{ { -kWidest, kDepth }, { kWidest, kDepth }, { -p_rail.plain_flat, 0 }, { p_rail.plain_flat, 0 }, false, true } };
	const double brow = std::max(p_rail.plain_brow, 0.0015), deepest = p_rail.clear - 0.0005;
	for (const double s : { -1.0, 1.0 }) {
		const double half = s * p_rail.plain_half;
		sides.push_back({ { s * kFlat, 0 }, { s * kWidest, kDepth }, { p_rail.plain_brow > 0 ? s * p_rail.plain_flat : half, 0 },
				{ half, brow }, true, false });
		V2 last{ kWidest, kDepth };
		double from = brow;
		for (size_t i = 0; i < p_rail.foot.size(); ++i) {
			const double to = brow + (deepest - brow) * double(i + 1) / double(p_rail.foot.size());
			sides.push_back({ { s * last[0], last[1] }, { s * p_rail.foot[i][0], p_rail.foot[i][1] }, { half, from }, { half, to },
					true, true });
			last = p_rail.foot[i];
			from = to;
		}
	}
	const auto outward_of = [&](const V2 &p_a, const V2 &p_b) {
		const double across = p_b[0] - p_a[0], down = p_b[1] - p_a[1];
		const V2 mid{ 0.5 * (p_a[0] + p_b[0]), 0.5 * (p_a[1] + p_b[1]) };
		const double turn = std::abs(down) < 1e-9 ? 1.0 : (mid[0] * down > 0 ? 1.0 : -1.0);
		return std::abs(down) < 1e-9 ? direction(0, 1) : direction(turn * down, turn * across);
	};
	for (const PaintCell &cell : p_rail.cells) {
		for (const Side &side : sides) {
			if (!(cell.groove ? side.groove : side.tooth)) {
				continue;
			}
			std::array<Corner, 4> q;
			const V3 out = outward_of(side.a, side.b);
			const std::array<V3, 4> from{ place(side.from_a[0], side.from_a[1], cell.painted[0]),
				place(side.from_b[0], side.from_b[1], cell.painted[0]), place(side.from_b[0], side.from_b[1], cell.painted[1]),
				place(side.from_a[0], side.from_a[1], cell.painted[1]) };
			q[0].at = place(side.a[0], side.a[1], cell.now[0]);
			q[1].at = place(side.b[0], side.b[1], cell.now[0]);
			q[2].at = place(side.b[0], side.b[1], cell.now[1]);
			q[3].at = place(side.a[0], side.a[1], cell.now[1]);
			for (Corner &c : q) {
				c.normal = out;
			}
			paint.take(q, from, outward_of(side.from_a, side.from_b));
			quad(p_rail.bone, q, out);
		}
		if (!cell.groove) {
			continue;
		}
		for (const bool end : { false, true }) {
			const V3 out{ 0, 0, end ? -1.0 : 1.0 };
			std::array<Corner, 4> q;
			std::array<V3, 4> from;
			const std::array<V2, 4> shape{ { { -kWidest, kDepth }, { -kFlat, 0 }, { kFlat, 0 }, { kWidest, kDepth } } };
			for (size_t i = 0; i < 4; ++i) {
				// STAND-IN: a tooth's side reads the 1.2 mm of painted shadow beside it. Settle: owner's eye.
				const double into = shape[i][1] > 0 ? 0.0012 : 0.0;
				q[i].at = place(shape[i][0], shape[i][1], cell.now[end ? 1 : 0]);
				q[i].normal = out;
				from[i] = place(shape[i][0] / kWidest * p_rail.plain_flat, 0, end ? cell.painted[1] - into : cell.painted[0] + into);
			}
			paint.take(q, from, direction(0, 1));
			quad(p_rail.bone, q, out);
		}
	}
	for (const bool end : { false, true }) {
		const V3 out{ 0, 0, end ? 1.0 : -1.0 };
		const double z = reach[end ? 1 : 0];
		V2 last{ kFlat, 0 };
		std::vector<V2> rows{ { kWidest, kDepth } };
		rows.insert(rows.end(), p_rail.foot.begin(), p_rail.foot.end());
		for (const V2 &row : rows) {
			if (row[1] > last[1]) {
				std::array<Corner, 4> q;
				std::array<V3, 4> from;
				const std::array<V2, 4> shape{ { { -last[0], last[1] }, last, row, { -row[0], row[1] } } };
				for (size_t i = 0; i < 4; ++i) {
					q[i].at = place(shape[i][0], shape[i][1], z);
					q[i].normal = out;
					from[i] = place(shape[i][0] / kWidest * p_rail.plain_half, std::min(shape[i][1], deepest), z);
				}
				paint.take(q, from, out);
				quad(p_rail.bone, q, out);
			}
			last = row;
		}
	}
	return taken;
}

namespace {

class FaceGrid {
public:
	void add(const Face &p_face, bool p_mark) {
		walk(p_face.low(), p_face.high(), [&](const Cell &p_cell) {
			if (p_mark) {
				cells_[p_cell].push_back(&p_face);
			} else if (const auto it = cells_.find(p_cell); it != cells_.end()) {
				it->second.push_back(&p_face);
			}
		});
	}

	void open_around(const Face &p_face) {
		walk(p_face.low(), p_face.high(), [&](const Cell &p_cell) { cells_[p_cell]; });
	}

	std::optional<std::pair<double, const Face *>> first(const V3 &p_from, const V3 &p_along, double p_reach, int32_t p_bone) const {
		std::optional<std::pair<double, const Face *>> best;
		const V3 to = bf3::render::detail::add(p_from, scale(p_along, p_reach));
		V3 low, high;
		for (size_t k = 0; k < 3; ++k) {
			low[k] = std::min(p_from[k], to[k]);
			high[k] = std::max(p_from[k], to[k]);
		}
		walk(low, high, [&](const Cell &p_cell) {
			const auto it = cells_.find(p_cell);
			if (it == cells_.end()) {
				return;
			}
			for (const Face *f : it->second) {
				const V3 a = f->corners[0].at, ab = sub(f->corners[1].at, a), ac = sub(f->corners[2].at, a), q = cross(p_along, ac);
				const double turn = dot(ab, q);
				if (f->bone != p_bone || std::abs(turn) < 1e-15) {
					continue;
				}
				const V3 s = sub(p_from, a), r = cross(s, ab);
				const double u = dot(s, q) / turn, v = dot(p_along, r) / turn, t = dot(ac, r) / turn;
				if (u >= 0 && v >= 0 && u + v <= 1 && t >= 0 && t <= p_reach && (!best || t < best->first)) {
					best = { t, f };
				}
			}
		});
		return best;
	}

private:
	using Cell = std::array<int32_t, 3>;
	static constexpr double kCell = 0.005;

	template <typename Do>
	static void walk(const V3 &p_low, const V3 &p_high, const Do &p_do) {
		Cell from, to;
		for (size_t k = 0; k < 3; ++k) {
			from[k] = int32_t(std::floor(p_low[k] / kCell));
			to[k] = int32_t(std::floor(p_high[k] / kCell));
		}
		for (int32_t x = from[0]; x <= to[0]; ++x) {
			for (int32_t y = from[1]; y <= to[1]; ++y) {
				for (int32_t z = from[2]; z <= to[2]; ++z) {
					p_do({ x, y, z });
				}
			}
		}
	}

	std::map<Cell, std::vector<const Face *>> cells_;
};

}

size_t DetailMesh::keep_on_top(std::span<const Face> p_retail, const std::function<bool(const Face &)> &p_wrap) {
	constexpr double kOver = 0.0015, kClear = 0.00015, kFacing = 0.5;
	FaceGrid retail;
	for (const Face &f : p_retail) {
		if (p_wrap(f)) {
			retail.open_around(f);
		}
	}
	for (const Face &f : p_retail) {
		retail.add(f, false);
	}
	const auto wrap_was_on_top = [&](const V3 &p_at, const V3 &p_normal, int32_t p_bone) {
		const auto hit = retail.first(add(p_at, scale(p_normal, kOver)), scale(p_normal, -1), 2 * kOver, p_bone);
		return hit && p_wrap(*hit->second);
	};
	size_t moved = 0;
	// WHY: the solid is pressed under the wrap first and the wrap lifted over what is left, so points of either that fall
	// inside a face of the other are both met.
	for (const bool lift : { false, true }) {
		FaceGrid others;
		for (const Face &f : faces_) {
			if (p_wrap(f) != lift) {
				others.add(f, true);
			}
		}
		std::map<std::array<int64_t, 3>, double> to;
		const auto key = [](const V3 &p_at) {
			return std::array<int64_t, 3>{ std::llround(p_at[0] * 1e7), std::llround(p_at[1] * 1e7), std::llround(p_at[2] * 1e7) };
		};
		for (const Face &f : faces_) {
			if (p_wrap(f) != lift || f.bone == kBent) {
				continue;
			}
			// WHY: a wrap's faces are small, so what pierces one between its corners lifts all three; a solid face may run the
			// length of the gun and only its own corners are pressed.
			const int steps = lift ? 4 : 1;
			for (int i = 0; i <= steps; ++i) {
				for (int k = 0; i + k <= steps; ++k) {
					const std::array<double, 3> part{ double(i) / steps, double(k) / steps, double(steps - i - k) / steps };
					V3 at{}, normal{};
					for (size_t c = 0; c < 3; ++c) {
						at = add(at, scale(f.corners[c].at, part[c]));
						normal = add(normal, scale(f.corners[c].normal, part[c]));
					}
					normal = unit(normal);
					const auto hit = others.first(at, scale(normal, lift ? 1 : -1), kOver, f.bone);
					if (!hit || dot(hit->second->plane_normal(), normal) < kFacing || !wrap_was_on_top(at, normal, f.bone)) {
						continue;
					}
					for (size_t c = 0; c < 3; ++c) {
						if (part[c] > 0) {
							double &by = to[key(f.corners[c].at)];
							by = std::max(by, hit->first + kClear);
						}
					}
				}
			}
		}
		std::map<std::array<int64_t, 3>, V3> along;
		for (const Face &f : faces_) {
			for (const Corner &c : f.corners) {
				if (p_wrap(f) == lift && to.contains(key(c.at))) {
					V3 &sum = along[key(c.at)];
					sum = add(sum, c.normal);
				}
			}
		}
		for (Face &f : faces_) {
			for (Corner &c : f.corners) {
				if (const auto it = to.find(key(c.at)); it != to.end() && p_wrap(f) == lift) {
					c.at = add(c.at, scale(unit(along.at(it->first)), lift ? it->second : -it->second));
				}
			}
		}
		moved += to.size();
	}
	return moved;
}

size_t DetailMesh::sink_hole(const HoleCut &p_cut) {
	constexpr double kReach = 0.0017, kFacing = 0.8, kSame = 1e-7;
	const V3 n = unit(p_cut.outward), d = unit(sub(p_cut.along, scale(n, dot(p_cut.along, n)))), e = cross(n, d);
	const auto flat = [&](const V3 &p_at) {
		const V3 r = sub(p_at, p_cut.centre);
		return V2{ dot(r, d), dot(r, e) };
	};
	V2 low{ 1e9, 1e9 }, high{ -1e9, -1e9 };
	for (const V2 &p : p_cut.outline) {
		low = { std::min(low[0], p[0]), std::min(low[1], p[1]) };
		high = { std::max(high[0], p[0]), std::max(high[1], p[1]) };
	}
	std::vector<Face> taken;
	drop([&](const Face &p_f) {
		if (p_f.bone != p_cut.bone || dot(p_f.plane_normal(), n) < kFacing) {
			return false;
		}
		V2 least{ 1e9, 1e9 }, most{ -1e9, -1e9 };
		double away = 1e9;
		for (const Corner &c : p_f.corners) {
			const V2 q = flat(c.at);
			least = { std::min(least[0], q[0]), std::min(least[1], q[1]) };
			most = { std::max(most[0], q[0]), std::max(most[1], q[1]) };
			away = std::min(away, std::abs(dot(sub(c.at, p_cut.centre), n)));
		}
		const bool hit = away < kReach && least[0] < high[0] && most[0] > low[0] && least[1] < high[1] && most[1] > low[1];
		if (hit) {
			taken.push_back(p_f);
		}
		return hit;
	});
	const size_t count = p_cut.outline.size();
	const auto side = [&](size_t p_edge, const V2 &p_at) {
		const V2 &a = p_cut.outline[p_edge], &b = p_cut.outline[(p_edge + 1) % count];
		const double x = b[0] - a[0], y = b[1] - a[1];
		return (x * (p_at[1] - a[1]) - y * (p_at[0] - a[0])) / std::hypot(x, y);
	};
	const auto inward_of = [&](size_t p_edge) {
		const V2 &a = p_cut.outline[p_edge % count], &b = p_cut.outline[(p_edge + 1) % count];
		return unit(add(scale(d, -(b[1] - a[1])), scale(e, b[0] - a[0])));
	};
	size_t cut = 0;
	for (const Face &f : taken) {
		surface_ = f.surface;
		const V3 plane = f.plane_normal();
		std::vector<std::vector<Corner>> outside;
		std::vector<Corner> rest(f.corners.begin(), f.corners.end());
		for (size_t i = 0; i < count && rest.size() > 2; ++i) {
			std::vector<Corner> in, out;
			for (size_t k = 0; k < rest.size(); ++k) {
				const Corner &a = rest[k], &b = rest[(k + 1) % rest.size()];
				const double da = side(i, flat(a.at)), db = side(i, flat(b.at));
				if (da >= -kSame) {
					in.push_back(a);
				}
				if (da <= kSame) {
					out.push_back(a);
				}
				if ((da > kSame && db < -kSame) || (da < -kSame && db > kSame)) {
					const Corner m = mix(a, b, da / (da - db));
					in.push_back(m);
					out.push_back(m);
				}
			}
			if (out.size() > 2) {
				outside.push_back(std::move(out));
			}
			rest = std::move(in);
		}
		if (rest.size() < 3) {
			faces_.push_back(f);
			continue;
		}
		++cut;
		const auto fan = [&](const std::vector<Corner> &p_polygon) {
			for (size_t k = 2; k < p_polygon.size(); ++k) {
				triangle(f.bone, p_polygon[0], p_polygon[k - 1], p_polygon[k], plane);
			}
		};
		for (const std::vector<Corner> &piece : outside) {
			fan(piece);
		}
		const Texels texels(f);
		const V3 down = scale(n, -p_cut.depth);
		for (size_t k = 0; k < rest.size(); ++k) {
			const Corner &a = rest[k], &b = rest[(k + 1) % rest.size()];
			for (size_t i = 0; i < count; ++i) {
				if (std::abs(side(i, flat(a.at))) > 2 * kSame || std::abs(side(i, flat(b.at))) > 2 * kSame) {
					continue;
				}
				const V3 inward = inward_of(i);
				const V2 &p = p_cut.outline[i], &q = p_cut.outline[(i + 1) % count];
				const auto shaded = [&](const V3 &p_at) {
					// WHY: a round outline is made of short sides; its wall is shaded as the curve they stand for.
					constexpr double kCurve = 0.75;
					const V2 r = flat(p_at);
					const double t = std::clamp(std::hypot(r[0] - p[0], r[1] - p[1]) / std::hypot(q[0] - p[0], q[1] - p[1]), 0.0, 1.0);
					const V3 before = inward_of(i + count - 1), after = inward_of(i + 1);
					const V3 start = dot(before, inward) > kCurve ? unit(add(before, inward)) : inward;
					const V3 end = dot(after, inward) > kCurve ? unit(add(after, inward)) : inward;
					return unit(add(scale(start, 1 - t), scale(end, t)));
				};
				std::array<Corner, 4> wall{ a, b, b, a };
				for (size_t m = 0; m < 4; ++m) {
					// STAND-IN: the wall reads the first 0.2 to 0.6 mm of paint inside the outline. Settle: owner's eye.
					wall[m].uv = texels(add(wall[m].at, scale(inward, m < 2 ? 0.0002 : 0.0006)));
					wall[m].normal = shaded(wall[m].at);
				}
				wall[2].at = add(wall[2].at, down);
				wall[3].at = add(wall[3].at, down);
				quad(f.bone, wall, inward);
				break;
			}
		}
		for (Corner &c : rest) {
			c.at = add(c.at, down);
		}
		fan(rest);
	}
	return cut;
}

size_t DetailMesh::cut_grooves(const GrooveCut &p_cut) {
	constexpr double kSlack = 0.0004, kFacing = 0.25;
	const double top = p_cut.face * p_cut.sign, floor = top - p_cut.depth;
	V3 outward{};
	outward[p_cut.up] = p_cut.sign;
	const auto height = [&](const V3 &p_v) { return p_v[p_cut.up] * p_cut.sign; };
	std::vector<Face> taken;
	drop([&](const Face &p_f) {
		const V3 lo = p_f.low(), hi = p_f.high();
		double least = 1e9, most = -1e9;
		for (const Corner &c : p_f.corners) {
			least = std::min(least, height(c.at));
			most = std::max(most, height(c.at));
		}
		const bool hit = p_f.bone == p_cut.bone && lo[p_cut.across] > p_cut.low - kSlack && hi[p_cut.across] < p_cut.high + kSlack &&
				most < top + kSlack && most > floor && hi[2] - lo[2] > 1e-6 &&
				std::ranges::any_of(p_cut.grooves, [&](const Interval &p_g) {
					const double a = p_cut.lean * lo[p_cut.across], b = p_cut.lean * hi[p_cut.across];
					return p_g[0] + std::min(a, b) < hi[2] && p_g[1] + std::max(a, b) > lo[2];
				});
		if (hit) {
			taken.push_back(p_f);
		}
		return hit;
	});
	// WHY: leaning grooves are cut upright in a space sheared along the gun, and the pieces are sheared back.
	const auto shear = [&](Face &r_face, double p_way) {
		for (Corner &c : r_face.corners) {
			c.at[2] += p_way * p_cut.lean * c.at[p_cut.across];
		}
	};
	for (Face &f : taken) {
		shear(f, -1.0);
	}
	const size_t kept_before = faces_.size();
	const Paint paint(p_cut.cells.empty() ? std::vector<Face>{} : taken, p_cut.cells);
	const auto lowered = [&](Corner p_c, double p_height) {
		p_c.at[p_cut.up] = p_height * p_cut.sign;
		return p_c;
	};
	for (const Face &f : taken) {
		const V3 n = f.plane_normal();
		const bool facing = dot(n, outward) > kFacing;
		const std::vector<Corner> whole{ f.corners[0], f.corners[1], f.corners[2] };
		const double lo = f.low()[2], hi = f.high()[2];
		const auto fan = [&](const std::vector<Corner> &p_polygon, const V3 &p_outward) {
			for (size_t i = 2; i < p_polygon.size(); ++i) {
				triangle(f.bone, p_polygon[0], p_polygon[i - 1], p_polygon[i], p_outward);
			}
		};
		surface_ = f.surface;
		const V3 along = sub(V3{ 0, 0, 1 }, scale(n, n[2]));
		const Texels texels(f);
		const Uvs here = texels(f.corners[0].at), there = texels(add(f.corners[0].at, scale(along, 0.001)));
		const V2 run{ there[0] - here[0], there[1] - here[1] };
		const double pace = std::max(std::hypot(run[0], run[1]), 1e-9);
		const auto wall = [&](double p_z, double p_facing, double p_width) {
			std::vector<Corner> line;
			for (size_t i = 0; i < 3; ++i) {
				const Corner &p = whole[i], &q = whole[(i + 1) % 3];
				if ((p.at[2] - p_z) * (q.at[2] - p_z) < 0) {
					line.push_back(mix(p, q, (p_z - p.at[2]) / (q.at[2] - p.at[2])));
				}
			}
			if (line.size() != 2) {
				return;
			}
			if (height(line[0].at) < height(line[1].at)) {
				std::swap(line[0], line[1]);
			}
			const double h0 = height(line[0].at) - p_cut.chamfer, h1 = height(line[1].at) - p_cut.chamfer;
			if (h0 <= floor) {
				return;
			}
			if (h1 < floor) {
				line[1] = mix(line[0], line[1], (h0 - floor) / (h0 - h1));
			}
			std::array<Corner, 4> q{ lowered(line[0], h0), lowered(line[1], std::max(h1, floor)), lowered(line[1], floor),
				lowered(line[0], floor) };
			const V3 out{ 0, 0, p_facing };
			V3 shaded = out;
			shaded[p_cut.across] = -p_cut.lean * p_facing;
			shaded = unit(shaded);
			for (size_t i = 0; i < 4; ++i) {
				q[i].normal = shaded;
				// STAND-IN: a tooth's side takes the 2 to 5 texels of painted shadow beside it. Settle: owner's eye.
				const double texel = p_facing * std::min((i < 2 ? 2.0 : 5.0) / 2048.0, 0.4 * p_width * 1000.0 * pace);
				q[i].uv[0] += run[0] / pace * texel;
				q[i].uv[1] += run[1] / pace * texel;
			}
			if (const PaintCell *cell = paint.cell(p_z + p_facing * 1e-5); cell != nullptr) {
				std::array<V3, 4> from;
				for (size_t i = 0; i < 4; ++i) {
					// STAND-IN: a tooth's side reads the 1.2 mm of painted shadow beside it. Settle: owner's eye.
					const Corner &c = line[i == 0 || i == 3 ? 0 : 1];
					from[i] = { c.at[0], c.at[1], Paint::from(*cell, p_z) + p_facing * (i < 2 ? 0.0 : 0.0012) };
				}
				paint.take(q, from, n);
			}
			// WHY: the side of a tooth on an undercut rail ends at the undercut, not straight below the face's edge.
			std::vector<Corner> side(q.begin(), q.end());
			constexpr double kUndercut = 0.0006;
			for (const bool high : { false, true }) {
				const double edge = high ? p_cut.high : p_cut.low, foot = high ? p_cut.floor_high : p_cut.floor_low;
				if (std::abs(foot - edge) < kUndercut) {
					continue;
				}
				const auto within = [&](const Corner &p_c) {
					const double limit = edge + (foot - edge) * (top - height(p_c.at)) / p_cut.depth;
					return (p_c.at[p_cut.across] - limit) * (high ? -1.0 : 1.0);
				};
				std::vector<Corner> kept;
				for (size_t i = 0; i < side.size(); ++i) {
					const Corner &a = side[i], &b = side[(i + 1) % side.size()];
					const double da = within(a), db = within(b);
					if (da >= 0) {
						kept.push_back(a);
					}
					if ((da > 0 && db < 0) || (da < 0 && db > 0)) {
						kept.push_back(mix(a, b, da / (da - db)));
					}
				}
				side = std::move(kept);
			}
			fan(side, out);
		};
		double cursor = lo;
		bool cut_before = false;
		const auto solid = [&](double p_to, bool p_cut_after) {
			if (p_to <= cursor) {
				return;
			}
			const bool ease = dot(n, outward) > 0.4;
			const double c = std::min(p_cut.chamfer, 0.45 * (p_to - cursor));
			const double in0 = ease && cut_before ? cursor + c : cursor, in1 = ease && p_cut_after ? p_to - c : p_to;
			std::vector<Corner> body = clip(clip(whole, 2, in0, true), 2, in1, false);
			paint.follow(body, n);
			fan(body, n);
			for (const bool end : { false, true }) {
				if (!ease || !(end ? p_cut_after : cut_before)) {
					continue;
				}
				const double edge = end ? p_to : cursor, inner = end ? in1 : in0;
				std::vector<Corner> piece = clip(clip(whole, 2, std::min(edge, inner), true), 2, std::max(edge, inner), false);
				paint.follow(piece, n);
				const V3 tilted = unit(add(n, V3{ 0, 0, end ? 1.0 : -1.0 }));
				// WHY: where the face sinks below the groove's floor there is no groove, so its edge must not be eased.
				const auto between = [&](double p_least, double p_most) {
					const bool up = p_cut.sign > 0;
					return clip(clip(piece, int(p_cut.up), p_least * p_cut.sign, up), int(p_cut.up), p_most * p_cut.sign, !up);
				};
				fan(between(-1e3, floor), n);
				for (std::vector<Corner> eased : { between(floor, floor + p_cut.chamfer), between(floor + p_cut.chamfer, 1e3) }) {
					for (Corner &v : eased) {
						const double h = height(v.at);
						v = lowered(v, h + (std::max(h - p_cut.chamfer, floor) - h) * std::clamp(std::abs(v.at[2] - inner) / c, 0.0, 1.0));
						v.normal = tilted;
					}
					fan(eased, tilted);
				}
			}
		};
		for (const Interval &g : p_cut.grooves) {
			const double from = std::max(g[0], lo), to = std::min(g[1], hi);
			if (to <= from) {
				continue;
			}
			solid(from, g[0] > lo);
			std::vector<Corner> piece = clip(clip(whole, 2, from, true), 2, to, false);
			paint.follow(piece, n);
			fan(clip(piece, int(p_cut.up), floor * p_cut.sign, p_cut.sign < 0), n);
			if (facing) {
				// WHY: a rail undercut below its face is narrower at the groove's floor than at the face the floor drops from.
				std::vector<Corner> sunk = clip(clip(clip(piece, int(p_cut.up), floor * p_cut.sign, p_cut.sign > 0), int(p_cut.across),
														p_cut.floor_low, true),
						int(p_cut.across), p_cut.floor_high, false);
				for (Corner &v : sunk) {
					v = lowered(v, floor);
					v.normal = outward;
				}
				fan(sunk, outward);
				if (g[0] > lo) {
					wall(g[0], 1.0, g[1] - g[0]);
				}
				if (g[1] < hi) {
					wall(g[1], -1.0, g[1] - g[0]);
				}
			}
			cursor = to;
			cut_before = g[1] < hi;
		}
		solid(hi, false);
	}
	for (size_t f = kept_before; f < faces_.size(); ++f) {
		shear(faces_[f], 1.0);
	}
	return taken.size();
}

size_t DetailMesh::round(
		const std::function<bool(const Face &)> &p_which, const V3 &p_centre, const V3 &p_axis, int p_levels) {
	V3 u, v;
	basis(p_axis, u, v);
	// WHY: only an edge of the round outline bends; a chord across a cap spans more and stays straight.
	constexpr double kWidest = 50.0 * std::numbers::pi / 180.0;
	size_t total = 0;
	std::vector<Face> work;
	drop([&](const Face &p_f) {
		const bool hit = p_which(p_f);
		if (hit) {
			work.push_back(p_f);
		}
		return hit;
	});
	total = work.size();
	double widest = kWidest;
	const auto key = [](const V3 &p_v) {
		return std::array<int64_t, 3>{ std::llround(p_v[0] * 1e6), std::llround(p_v[1] * 1e6), std::llround(p_v[2] * 1e6) };
	};
	using Edge = std::pair<std::array<int64_t, 3>, std::array<int64_t, 3>>;
	const auto edge = [&](const Corner &p_a, const Corner &p_b) {
		const auto a = key(p_a.at), b = key(p_b.at);
		return a < b ? Edge{ a, b } : Edge{ b, a };
	};
	std::set<int32_t> bones;
	for (const Face &f : work) {
		bones.insert(f.bone);
	}
	for (int level = 0; level < p_levels; ++level, widest *= 0.5) {
		std::map<Edge, V3> bent;
		const auto split = [&](const Corner &p_a, const Corner &p_b, Corner &r_mid) {
			const V3 a = sub(p_a.at, p_centre), b = sub(p_b.at, p_centre);
			const double ra = std::hypot(dot(a, u), dot(a, v)), rb = std::hypot(dot(b, u), dot(b, v));
			// STAND-IN: rims within 4 % of one radius count as one circle. Settle: owner's eye.
			if (ra < 1e-4 || std::abs(ra - rb) > 0.04 * std::max(ra, rb)) {
				return false;
			}
			const double ta = std::atan2(dot(a, v), dot(a, u));
			double turn = std::remainder(std::atan2(dot(b, v), dot(b, u)) - ta, kTwoPi);
			if (std::abs(turn) < widest * 0.12 || std::abs(turn) > widest) {
				return false;
			}
			r_mid = mix(p_a, p_b, 0.5);
			const double t = ta + turn * 0.5, r = 0.5 * (ra + rb), h = 0.5 * (dot(a, p_axis) + dot(b, p_axis));
			r_mid.at = add(p_centre, add(scale(p_axis, h), add(scale(u, r * std::cos(t)), scale(v, r * std::sin(t)))));
			bent.try_emplace(edge(p_a, p_b), r_mid.at);
			return true;
		};
		// WHY: a face beside the rounded ones follows their shared edge, or a crack would open along it.
		const auto follow = [&](const Corner &p_a, const Corner &p_b, Corner &r_mid) {
			const auto it = bent.find(edge(p_a, p_b));
			if (it == bent.end()) {
				return false;
			}
			r_mid = mix(p_a, p_b, 0.5);
			r_mid.at = it->second;
			return true;
		};
		const auto subdivide = [](const Face &f, const auto &p_split, std::vector<Face> &r_next) {
			std::array<std::optional<Corner>, 3> mid;
			for (size_t i = 0; i < 3; ++i) {
				Corner c;
				if (p_split(f.corners[i], f.corners[(i + 1) % 3], c)) {
					mid[i] = c;
				}
			}
			divide(f, mid, r_next);
		};
		std::vector<Face> next, beside;
		for (const Face &f : work) {
			subdivide(f, split, next);
		}
		for (const Face &f : faces_) {
			if (bones.contains(f.bone)) {
				subdivide(f, follow, beside);
			} else {
				beside.push_back(f);
			}
		}
		work = std::move(next);
		faces_ = std::move(beside);
	}
	faces_.insert(faces_.end(), work.begin(), work.end());
	return total;
}

bool turned_over(const Face &p_f) {
	return dot(p_f.plane_normal(), add(add(p_f.corners[0].normal, p_f.corners[1].normal), p_f.corners[2].normal)) < 0;
}

size_t DetailMesh::soften(const std::function<bool(const Face &)> &p_which, int p_levels) {
	using Key = std::array<int64_t, 4>;
	using Edge = std::pair<int32_t, int32_t>;
	// STAND-IN: what counts as a faceted curve: a shaded-smooth outline turning up to 36 degrees a step, or up to 62
	// where the steps are even; bends under 0.02 mm are left alone. Settle: owner's eye.
	constexpr double kGentle = 36.0 * std::numbers::pi / 180.0, kEven = 62.0 * std::numbers::pi / 180.0;
	constexpr double kEvenRatio = 1.4, kSameNormal = 0.985, kFlat = 0.9995, kLeast = 0.00002, kDeepest = 0.18;
	size_t bends = 0;
	for (int level = 0; level < p_levels; ++level) {
		std::map<Key, int32_t> welded;
		std::vector<V3> at;
		std::vector<std::array<int32_t, 3>> corner(faces_.size());
		std::vector<V3> plane(faces_.size());
		std::map<Edge, std::vector<int32_t>> edges;
		const auto edge = [](int32_t p_a, int32_t p_b) { return p_a < p_b ? Edge{ p_a, p_b } : Edge{ p_b, p_a }; };
		for (size_t f = 0; f < faces_.size(); ++f) {
			plane[f] = faces_[f].plane_normal();
			for (size_t k = 0; k < 3; ++k) {
				const V3 &p = faces_[f].corners[k].at;
				const Key key{ faces_[f].bone, std::llround(p[0] * 1e5), std::llround(p[1] * 1e5), std::llround(p[2] * 1e5) };
				const auto [it, added] = welded.try_emplace(key, int32_t(at.size()));
				if (added) {
					at.push_back(p);
				}
				corner[f][k] = it->second;
			}
			for (size_t k = 0; k < 3; ++k) {
				if (corner[f][k] != corner[f][(k + 1) % 3]) {
					edges[edge(corner[f][k], corner[f][(k + 1) % 3])].push_back(int32_t(f));
				}
			}
		}
		const auto diagonal = [&](const std::vector<int32_t> &p_faces) {
			return p_faces.size() == 2 && dot(plane[size_t(p_faces[0])], plane[size_t(p_faces[1])]) > kFlat;
		};
		std::vector<std::vector<int32_t>> spokes(at.size());
		for (const auto &[e, faces] : edges) {
			if (!diagonal(faces)) {
				spokes[size_t(e.first)].push_back(e.second);
				spokes[size_t(e.second)].push_back(e.first);
			}
		}
		const auto normal_at = [&](int32_t p_face, int32_t p_vertex) {
			for (size_t k = 0; k < 3; ++k) {
				if (corner[size_t(p_face)][k] == p_vertex) {
					return faces_[size_t(p_face)].corners[k].normal;
				}
			}
			return V3{};
		};
		// WHY: only a surface shaded smooth across the outline's vertex was meant to be round; a hard-shaded hexagon stays.
		const auto smooth = [&](const Edge &p_in, const Edge &p_out, int32_t p_vertex, double p_turn) {
			for (const int32_t f : edges.at(p_in)) {
				for (const int32_t g : edges.at(p_out)) {
					const double between = dot(plane[size_t(f)], plane[size_t(g)]);
					if (f != g && between < std::cos(p_turn * 0.4) && between > std::cos(p_turn * 1.4) &&
							dot(unit(normal_at(f, p_vertex)), unit(normal_at(g, p_vertex))) > kSameNormal) {
						return true;
					}
				}
			}
			return false;
		};
		const auto next = [&](int32_t p_from, int32_t p_at, double &r_turn) {
			const V3 in = unit(sub(at[size_t(p_at)], at[size_t(p_from)]));
			int32_t best = -1;
			double most = std::cos(kEven);
			for (const int32_t to : spokes[size_t(p_at)]) {
				const double c = to == p_from ? -1.0 : dot(in, unit(sub(at[size_t(to)], at[size_t(p_at)])));
				if (c > most) {
					most = c;
					best = to;
				}
			}
			r_turn = std::acos(std::clamp(most, -1.0, 1.0));
			return best;
		};
		const auto tangent = [&](int32_t p_from, int32_t p_at, V3 &r_tangent) {
			double turn = 0, back = 0;
			const int32_t to = next(p_from, p_at, turn);
			if (to < 0 || turn < 0.02 || next(to, p_at, back) != p_from || !smooth(edge(p_from, p_at), edge(p_at, to), p_at, turn)) {
				return false;
			}
			const V3 in = sub(at[size_t(p_at)], at[size_t(p_from)]), out = sub(at[size_t(to)], at[size_t(p_at)]);
			const double li = std::sqrt(dot(in, in)), lo = std::sqrt(dot(out, out));
			if (turn > kGentle && std::max(li, lo) > kEvenRatio * std::min(li, lo)) {
				return false;
			}
			r_tangent = unit(add(in, out));
			return true;
		};
		std::map<Edge, V3> bent;
		for (const auto &[e, faces] : edges) {
			if (diagonal(faces) || std::ranges::none_of(faces, [&](int32_t p_f) { return p_which(faces_[size_t(p_f)]); })) {
				continue;
			}
			const V3 chord = sub(at[size_t(e.second)], at[size_t(e.first)]);
			const double length = std::sqrt(dot(chord, chord));
			V3 leave = unit(chord), arrive = leave, back{};
			bool round = false;
			if (tangent(e.second, e.first, back)) {
				leave = scale(back, -1);
				round = true;
			}
			round = tangent(e.first, e.second, arrive) || round;
			const V3 shift = scale(sub(leave, arrive), length / 8.0);
			const double most = std::sqrt(dot(shift, shift));
			if (round && most > kLeast && most < kDeepest * length) {
				bent[e] = shift;
			}
		}
		// WHY: a diagonal across a bent facet has to rise with the outline, or the facet would crease along it.
		constexpr int kReach = 6;
		for (int pass = 0; pass < kReach; ++pass) {
			std::map<Edge, V3> across;
			for (const auto &[e, faces] : edges) {
				if (!diagonal(faces) || bent.contains(e)) {
					continue;
				}
				const V3 n = plane[size_t(faces[0])];
				double lift = 0;
				int sides = 0;
				for (const int32_t f : faces) {
					double of_face = 0;
					for (size_t k = 0; k < 3; ++k) {
						const auto it = bent.find(edge(corner[size_t(f)][k], corner[size_t(f)][(k + 1) % 3]));
						of_face += it != bent.end() ? dot(it->second, n) : 0.0;
					}
					lift += of_face;
					sides += std::abs(of_face) > kLeast * 0.25 ? 1 : 0;
				}
				if (sides > 0 && std::abs(lift) > kLeast) {
					across[e] = scale(n, lift / sides);
				}
			}
			if (across.empty()) {
				break;
			}
			bent.insert(across.begin(), across.end());
		}
		const auto divided = [&](size_t p_f, std::vector<Face> &r_out) {
			std::array<std::optional<Corner>, 3> mid;
			for (size_t k = 0; k < 3; ++k) {
				const auto it = bent.find(edge(corner[p_f][k], corner[p_f][(k + 1) % 3]));
				if (it != bent.end()) {
					mid[k] = mix(faces_[p_f].corners[k], faces_[p_f].corners[(k + 1) % 3], 0.5);
					mid[k]->at = add(mid[k]->at, it->second);
				}
			}
			divide(faces_[p_f], mid, r_out);
		};
		// WHY: a bend deeper than the narrow face beside it would turn part of that face over, so its outline stays straight.
		for (bool folded = true; folded;) {
			folded = false;
			for (size_t f = 0; f < faces_.size(); ++f) {
				std::vector<Face> parts;
				divided(f, parts);
				if (parts.size() < 2 || std::ranges::none_of(parts, [&](const Face &p_part) {
						return dot(p_part.plane_normal(), plane[f]) < 0.2 || (turned_over(p_part) && !turned_over(faces_[f]));
					})) {
					continue;
				}
				for (size_t k = 0; k < 3; ++k) {
					folded = bent.erase(edge(corner[f][k], corner[f][(k + 1) % 3])) > 0 || folded;
				}
			}
		}
		if (bent.empty()) {
			break;
		}
		bends += bent.size();
		std::vector<Face> out;
		for (size_t f = 0; f < faces_.size(); ++f) {
			divided(f, out);
		}
		faces_ = std::move(out);
	}
	return bends;
}

size_t DetailMesh::tidy_caps() {
	using Key = std::array<int64_t, 4>;
	using Edge = std::pair<int32_t, int32_t>;
	constexpr double kCoplanar = 0.9998, kFacing = 0.985, kSameTexel = 0.002;
	constexpr size_t kFewest = 8;
	std::map<Key, int32_t> welded;
	std::vector<std::array<int32_t, 3>> corner(faces_.size());
	std::map<Edge, std::vector<int32_t>> edges;
	const auto edge = [](int32_t p_a, int32_t p_b) { return p_a < p_b ? Edge{ p_a, p_b } : Edge{ p_b, p_a }; };
	std::vector<bool> flat(faces_.size());
	std::vector<V3> plane(faces_.size());
	for (size_t f = 0; f < faces_.size(); ++f) {
		plane[f] = faces_[f].plane_normal();
		flat[f] = std::ranges::all_of(faces_[f].corners, [&](const Corner &p_c) { return dot(unit(p_c.normal), plane[f]) > kFacing; });
		for (size_t k = 0; k < 3; ++k) {
			const V3 &p = faces_[f].corners[k].at;
			const Key key{ faces_[f].bone, std::llround(p[0] * 1e5), std::llround(p[1] * 1e5), std::llround(p[2] * 1e5) };
			corner[f][k] = welded.try_emplace(key, int32_t(welded.size())).first->second;
		}
		for (size_t k = 0; k < 3; ++k) {
			edges[edge(corner[f][k], corner[f][(k + 1) % 3])].push_back(int32_t(f));
		}
	}
	std::vector<bool> seen(faces_.size(), false), gone(faces_.size(), false);
	std::vector<int32_t> owner(faces_.size(), -1);
	std::vector<Face> made;
	size_t caps = 0;
	for (size_t start = 0; start < faces_.size(); ++start) {
		if (seen[start] || !flat[start]) {
			continue;
		}
		std::vector<int32_t> region{ int32_t(start) };
		seen[start] = true;
		owner[start] = int32_t(start);
		bool whole = true;
		for (size_t i = 0; i < region.size(); ++i) {
			const auto &c = corner[size_t(region[i])];
			for (size_t k = 0; k < 3; ++k) {
				const auto &beside = edges.at(edge(c[k], c[(k + 1) % 3]));
				whole = whole && beside.size() <= 2;
				for (const int32_t g : beside) {
					if (!seen[size_t(g)] && flat[size_t(g)] && faces_[size_t(g)].surface == faces_[start].surface &&
							dot(plane[size_t(g)], plane[start]) > kCoplanar) {
						seen[size_t(g)] = true;
						owner[size_t(g)] = int32_t(start);
						region.push_back(g);
					}
				}
			}
		}
		if (!whole || region.size() + 2 < kFewest) {
			continue;
		}
		const Texels texels(faces_[size_t(*std::ranges::max_element(
				region, {}, [&](int32_t p_f) { return doubled_area(faces_[size_t(p_f)]); }))]);
		std::map<int32_t, std::pair<int32_t, Corner>> follow;
		size_t rim = 0;
		for (const int32_t f : region) {
			for (size_t k = 0; k < 3; ++k) {
				const Corner &c = faces_[size_t(f)].corners[k];
				const Uvs uv = texels(c.at);
				whole = whole && std::hypot(uv[0] - c.uv[0], uv[1] - c.uv[1]) < kSameTexel;
				const int32_t a = corner[size_t(f)][k], b = corner[size_t(f)][(k + 1) % 3];
				size_t inside = 0;
				for (const int32_t g : edges.at(edge(a, b))) {
					inside += owner[size_t(g)] == int32_t(start) ? 1 : 0;
				}
				if (inside == 1) {
					whole = whole && follow.try_emplace(a, b, c).second;
					++rim;
				}
			}
		}
		if (!whole || rim < kFewest) {
			continue;
		}
		std::vector<std::vector<Corner>> loops;
		while (!follow.empty()) {
			std::vector<Corner> loop;
			int32_t v = follow.begin()->first;
			for (auto it = follow.find(v); it != follow.end(); it = follow.find(v)) {
				loop.push_back(it->second.second);
				v = it->second.first;
				follow.erase(it);
			}
			loops.push_back(std::move(loop));
		}
		if (loops.size() > 2) {
			continue;
		}
		V3 u, w;
		basis(plane[start], u, w);
		const auto middle = [](const std::vector<Corner> &p_loop) {
			V3 out{};
			double round = 0;
			for (size_t i = 0; i < p_loop.size(); ++i) {
				const V3 &a = p_loop[i].at, &b = p_loop[(i + 1) % p_loop.size()].at;
				const V3 side = sub(b, a);
				const double length = std::sqrt(dot(side, side));
				out = add(out, scale(add(a, b), 0.5 * length));
				round += length;
			}
			return scale(out, 1.0 / round);
		};
		const V3 centre = middle(loops[0]);
		const auto angle = [&](const V3 &p_at) { return std::atan2(dot(sub(p_at, centre), w), dot(sub(p_at, centre), u)); };
		struct Spoke {
			double turn = 0;
			Corner corner;
		};
		std::array<std::vector<Spoke>, 2> walked;
		bool star = true;
		for (size_t l = 0; l < loops.size() && star; ++l) {
			std::vector<Corner> loop = loops[l];
			double sum = 0;
			for (size_t i = 0; i < loop.size(); ++i) {
				sum += std::remainder(angle(loop[(i + 1) % loop.size()].at) - angle(loop[i].at), kTwoPi);
			}
			if (sum < 0) {
				std::ranges::reverse(loop);
			}
			star = std::abs(std::abs(sum) - kTwoPi) < 0.01;
			size_t first = 0;
			for (size_t i = 1; i < loop.size(); ++i) {
				first = angle(loop[i].at) < angle(loop[first].at) ? i : first;
			}
			double turn = angle(loop[first].at);
			for (size_t i = 0; i <= loop.size(); ++i) {
				const Corner &c = loop[(first + i) % loop.size()];
				if (i > 0) {
					const double step = std::remainder(angle(c.at) - turn, kTwoPi);
					star = star && step > 1e-4;
					turn += step;
				}
				walked[l].push_back({ turn, c });
			}
		}
		if (!star) {
			continue;
		}
		const int32_t bone = faces_[start].bone;
		const size_t from = faces_.size();
		surface_ = faces_[start].surface;
		if (loops.size() == 1) {
			Corner hub;
			hub.at = centre;
			hub.normal = plane[start];
			hub.uv = texels(centre);
			hub.skin = faces_[start].corners[0].skin;
			for (size_t i = 0; i + 1 < walked[0].size(); ++i) {
				triangle(bone, hub, walked[0][i].corner, walked[0][i + 1].corner, plane[start]);
			}
		} else {
			size_t i = 0, j = 0;
			while (i + 1 < walked[0].size() || j + 1 < walked[1].size()) {
				const bool first = j + 1 >= walked[1].size() ||
						(i + 1 < walked[0].size() && walked[0][i].turn + walked[0][i + 1].turn < walked[1][j].turn + walked[1][j + 1].turn);
				if (first) {
					triangle(bone, walked[0][i].corner, walked[0][i + 1].corner, walked[1][j].corner, plane[start]);
					++i;
				} else {
					triangle(bone, walked[1][j].corner, walked[1][j + 1].corner, walked[0][i].corner, plane[start]);
					++j;
				}
			}
		}
		double before = 0, after = 0;
		for (const int32_t f : region) {
			before += doubled_area(faces_[size_t(f)]);
		}
		for (size_t f = from; f < faces_.size(); ++f) {
			after += doubled_area(faces_[f]);
		}
		// WHY: a cap this walk cannot cover exactly once (a crossing or an off-centre hole) changes area and is kept.
		if (std::abs(after - before) < 0.002 * before) {
			made.insert(made.end(), faces_.begin() + std::ptrdiff_t(from), faces_.end());
			for (const int32_t f : region) {
				gone[size_t(f)] = true;
			}
			++caps;
		}
		faces_.resize(from);
	}
	std::vector<Face> out;
	for (size_t f = 0; f < faces_.size(); ++f) {
		if (!gone[f]) {
			out.push_back(faces_[f]);
		}
	}
	out.insert(out.end(), made.begin(), made.end());
	faces_ = std::move(out);
	return caps;
}

size_t DetailMesh::bevel(const std::function<bool(const Face &)> &p_which, double p_width) {
	using Key = std::array<int64_t, 4>;
	using Edge = std::pair<int32_t, int32_t>;
	// STAND-IN: an edge is hard when its faces are shaded apart and meet at 40 to 145 degrees, and a bevel takes at most
	// 30 % of the shortest edge beside it. Settle: owner's eye.
	constexpr double kHardNormal = 0.93, kShare = 0.3, kReach = 2.5;
	const double least_turn = std::cos(40.0 * std::numbers::pi / 180.0), most_turn = std::cos(145.0 * std::numbers::pi / 180.0);
	const size_t count = faces_.size();
	std::map<Key, int32_t> welded;
	std::vector<V3> at;
	std::vector<std::array<int32_t, 3>> corner(count);
	std::vector<V3> plane(count);
	std::map<Edge, std::vector<int32_t>> edges;
	std::vector<std::vector<int32_t>> around;
	std::vector<double> shortest;
	const auto edge = [](int32_t p_a, int32_t p_b) { return p_a < p_b ? Edge{ p_a, p_b } : Edge{ p_b, p_a }; };
	for (size_t f = 0; f < count; ++f) {
		plane[f] = faces_[f].plane_normal();
		for (size_t k = 0; k < 3; ++k) {
			const V3 &p = faces_[f].corners[k].at;
			const Key key{ faces_[f].bone, std::llround(p[0] * 1e5), std::llround(p[1] * 1e5), std::llround(p[2] * 1e5) };
			const auto [it, added] = welded.try_emplace(key, int32_t(at.size()));
			if (added) {
				at.push_back(p);
				around.emplace_back();
				shortest.push_back(1.0);
			}
			corner[f][k] = it->second;
			around[size_t(it->second)].push_back(int32_t(f));
		}
	}
	std::vector<bool> locked(at.size(), false);
	for (size_t f = 0; f < count; ++f) {
		for (size_t k = 0; k < 3; ++k) {
			const int32_t a = corner[f][k], b = corner[f][(k + 1) % 3];
			if (a == b) {
				locked[size_t(a)] = true;
				continue;
			}
			edges[edge(a, b)].push_back(int32_t(f));
			const V3 d = sub(at[size_t(b)], at[size_t(a)]);
			const double length = std::sqrt(dot(d, d));
			shortest[size_t(a)] = std::min(shortest[size_t(a)], length);
			shortest[size_t(b)] = std::min(shortest[size_t(b)], length);
		}
	}
	const auto slot = [&](int32_t p_face, int32_t p_vertex) {
		const auto &c = corner[size_t(p_face)];
		return size_t(c[0] == p_vertex ? 0 : c[1] == p_vertex ? 1 : 2);
	};
	const auto third = [&](int32_t p_face, const Edge &p_e) {
		for (const int32_t v : corner[size_t(p_face)]) {
			if (v != p_e.first && v != p_e.second) {
				return v;
			}
		}
		return p_e.first;
	};
	std::map<Edge, bool> hard;
	for (const auto &[e, faces] : edges) {
		if (faces.size() != 2) {
			locked[size_t(e.first)] = locked[size_t(e.second)] = true;
			continue;
		}
		const size_t f = size_t(faces[0]), g = size_t(faces[1]);
		const double turn = dot(plane[f], plane[g]);
		const bool convex = dot(sub(at[size_t(third(faces[1], e))], at[size_t(e.first)]), plane[f]) < 0;
		const auto apart = [&](int32_t p_v) {
			return dot(unit(faces_[f].corners[slot(faces[0], p_v)].normal), unit(faces_[g].corners[slot(faces[1], p_v)].normal)) < kHardNormal;
		};
		if (convex && turn < least_turn && turn > most_turn && apart(e.first) && apart(e.second) && p_which(faces_[f]) &&
				p_which(faces_[g])) {
			hard[e] = true;
		}
	}
	struct Fan {
		std::vector<int32_t> faces;
		V3 shift{};
	};
	std::vector<double> width(at.size());
	for (size_t v = 0; v < at.size(); ++v) {
		width[v] = locked[v] ? 0.0 : std::min(p_width, kShare * shortest[v]);
	}
	std::vector<std::vector<Fan>> fans(at.size());
	std::vector<std::array<V3, 3>> moved(count);
	const auto inward = [&](int32_t p_face, const Edge &p_e) {
		const V3 d = unit(sub(at[size_t(p_e.second)], at[size_t(p_e.first)]));
		const V3 to = sub(at[size_t(third(p_face, p_e))], at[size_t(p_e.first)]);
		return unit(sub(to, scale(d, dot(to, d))));
	};
	for (size_t v = 0; v < at.size(); ++v) {
		if (locked[v]) {
			continue;
		}
		const int32_t vertex = int32_t(v);
		std::vector<int32_t> ring;
		std::vector<Edge> crossed;
		int32_t face = around[v].front();
		const auto others = [&](int32_t p_face) {
			const size_t k = slot(p_face, vertex);
			return std::array<int32_t, 2>{ corner[size_t(p_face)][(k + 1) % 3], corner[size_t(p_face)][(k + 2) % 3] };
		};
		int32_t leaving = others(face)[1];
		do {
			ring.push_back(face);
			const Edge e = edge(vertex, leaving);
			crossed.push_back(e);
			const auto &pair = edges.at(e);
			face = pair[0] == face ? pair[1] : pair[0];
			const auto o = others(face);
			leaving = o[0] == leaving ? o[1] : o[0];
		} while (face != ring.front() && ring.size() <= around[v].size());
		if (ring.size() != around[v].size()) {
			locked[v] = true;
			width[v] = 0;
			continue;
		}
		std::vector<size_t> cuts;
		for (size_t i = 0; i < ring.size(); ++i) {
			if (hard.contains(crossed[i])) {
				cuts.push_back(i);
			}
		}
		for (size_t c = 0; c < cuts.size(); ++c) {
			Fan fan;
			const size_t from = cuts[c], to = cuts[(c + 1) % cuts.size()];
			for (size_t i = (from + 1) % ring.size();; i = (i + 1) % ring.size()) {
				fan.faces.push_back(ring[i]);
				if (i == to) {
					break;
				}
			}
			if (cuts.size() > 1) {
				const V3 p = inward(fan.faces.front(), crossed[from]), q = inward(fan.faces.back(), crossed[to]);
				const double along = dot(p, q);
				V3 shift = scale(add(p, q), 1.0 / std::max(0.05, 1.0 + along));
				const double far = std::sqrt(dot(shift, shift));
				fan.shift = far > kReach ? scale(shift, kReach / far) : shift;
			}
			fans[v].push_back(std::move(fan));
		}
	}
	const auto place = [&]() {
		for (size_t f = 0; f < count; ++f) {
			for (size_t k = 0; k < 3; ++k) {
				moved[f][k] = faces_[f].corners[k].at;
			}
		}
		for (size_t v = 0; v < at.size(); ++v) {
			for (const Fan &fan : fans[v]) {
				for (const int32_t f : fan.faces) {
					V3 &p = moved[size_t(f)][slot(f, int32_t(v))];
					p = add(p, scale(fan.shift, width[v]));
				}
			}
		}
	};
	// WHY: a sliver beside a bevel can turn over; its corners then keep a narrower bevel until none does.
	const auto unfold = [&](int p_pass) {
		place();
		bool turned = false;
		for (size_t f = 0; f < count; ++f) {
			const V3 n = cross(sub(moved[f][2], moved[f][0]), sub(moved[f][1], moved[f][0]));
			const V3 was = cross(sub(faces_[f].corners[2].at, faces_[f].corners[0].at), sub(faces_[f].corners[1].at, faces_[f].corners[0].at));
			Face shrunk = faces_[f];
			for (size_t k = 0; k < 3; ++k) {
				shrunk.corners[k].at = moved[f][k];
			}
			if (dot(n, plane[f]) < 0.15 * std::sqrt(dot(was, was)) || (turned_over(shrunk) && !turned_over(faces_[f]))) {
				for (const int32_t v : corner[f]) {
					turned = turned || width[size_t(v)] > 0;
					width[size_t(v)] = p_pass < 8 ? width[size_t(v)] * 0.5 : 0.0;
				}
			}
		}
		return turned;
	};
	for (int pass = 0; pass < 12 && unfold(pass); ++pass) {
	}
	// WHY: a bevel that jumps in width from one vertex of a rim to the next reads as a dent, so widths only ease along it.
	constexpr double kEase = 1.2;
	for (bool eased = true; eased;) {
		eased = false;
		for (const auto &[e, yes] : hard) {
			double &a = width[size_t(e.first)], &b = width[size_t(e.second)];
			if (a > 0 && b > 0 && std::max(a, b) > kEase * 1.001 * std::min(a, b)) {
				(a > b ? a : b) = kEase * std::min(a, b);
				eased = true;
			}
		}
	}
	while (unfold(12)) {
	}
	const std::vector<Face> before = faces_;
	// WHY: a millimetre face can span the whole texture, and a corner moved off such a face would run far past its paint.
	constexpr double kStray = 0.008;
	for (size_t f = 0; f < count; ++f) {
		for (size_t k = 0; k < 3; ++k) {
			if (width[size_t(corner[f][k])] > 0 && !fans[size_t(corner[f][k])].empty()) {
				Uvs uv = Texels(before[f])(moved[f][k]);
				for (size_t c = 0; c < uv.size(); ++c) {
					const auto [low, high] = std::minmax({ before[f].corners[0].uv[c], before[f].corners[1].uv[c], before[f].corners[2].uv[c] });
					uv[c] = std::clamp(uv[c], low - kStray, high + kStray);
				}
				faces_[f].corners[k].uv = uv;
			}
			faces_[f].corners[k].at = moved[f][k];
		}
	}
	size_t bevels = 0;
	// WHY: a strip twists where the bevel narrows along it, so each half is wound by its own shading, never by its plane.
	const auto shaded = [](const Corner &p_a, const Corner &p_b, const Corner &p_c) {
		return unit(add(add(p_a.normal, p_b.normal), p_c.normal));
	};
	for (const auto &[e, yes] : hard) {
		if (width[size_t(e.first)] <= 0 && width[size_t(e.second)] <= 0) {
			continue;
		}
		const auto &pair = edges.at(e);
		const size_t f = size_t(pair[0]), g = size_t(pair[1]);
		const size_t fa = slot(pair[0], e.first), fb = slot(pair[0], e.second), ga = slot(pair[1], e.first), gb = slot(pair[1], e.second);
		std::array<Corner, 4> q{ faces_[f].corners[fa], faces_[f].corners[fb], faces_[g].corners[gb], faces_[g].corners[ga] };
		q[2].uv = before[f].corners[fb].uv;
		q[3].uv = before[f].corners[fa].uv;
		surface_ = before[f].surface;
		triangle(before[f].bone, q[0], q[1], q[2], shaded(q[0], q[1], q[2]));
		triangle(before[f].bone, q[0], q[2], q[3], shaded(q[0], q[2], q[3]));
		++bevels;
	}
	for (size_t v = 0; v < at.size(); ++v) {
		if (fans[v].size() < 3 || width[v] <= 0) {
			continue;
		}
		std::vector<Corner> cap;
		for (const Fan &fan : fans[v]) {
			const size_t f = size_t(fan.faces.front());
			Corner c = faces_[f].corners[slot(fan.faces.front(), int32_t(v))];
			c.uv = cap.empty() ? c.uv : cap.front().uv;
			cap.push_back(c);
		}
		surface_ = before[size_t(around[v].front())].surface;
		for (size_t i = 2; i < cap.size(); ++i) {
			triangle(before[size_t(around[v].front())].bone, cap[0], cap[i - 1], cap[i], shaded(cap[0], cap[i - 1], cap[i]));
		}
	}
	return bevels;
}

size_t DetailMesh::sink_socket(
		int32_t p_component, const V3 &p_axis, double p_radius, double p_depth, int p_sides, double p_width) {
	double top = -std::numeric_limits<double>::max();
	int32_t bone = 0;
	for (const Face &f : faces_) {
		if (f.component == p_component) {
			bone = f.bone;
			for (const Corner &c : f.corners) {
				top = std::max(top, dot(c.at, p_axis));
			}
		}
	}
	std::vector<Face> cap;
	drop([&](const Face &p_f) {
		const bool hit = p_f.component == p_component && dot(p_f.plane_normal(), p_axis) > 0.95 &&
				std::ranges::all_of(p_f.corners, [&](const Corner &p_c) { return top - dot(p_c.at, p_axis) < 2e-4; });
		if (hit) {
			cap.push_back(p_f);
		}
		return hit;
	});
	if (cap.empty()) {
		return 0;
	}
	const auto key = [](const V3 &p_v) {
		return std::array<int64_t, 3>{ std::llround(p_v[0] * 1e6), std::llround(p_v[1] * 1e6), std::llround(p_v[2] * 1e6) };
	};
	std::map<std::pair<std::array<int64_t, 3>, std::array<int64_t, 3>>, std::pair<Corner, Corner>> rim;
	for (const Face &f : cap) {
		for (size_t i = 0; i < 3; ++i) {
			const Corner &a = f.corners[i], &b = f.corners[(i + 1) % 3];
			if (rim.erase({ key(b.at), key(a.at) }) == 0) {
				rim[{ key(a.at), key(b.at) }] = { a, b };
			}
		}
	}
	V3 u, v, centre{};
	basis(p_axis, u, v);
	const Face *largest = &cap.front();
	double area = 0;
	double round = 0;
	for (const auto &[k, e] : rim) {
		const V3 side = sub(e.second.at, e.first.at);
		const double length = std::sqrt(dot(side, side));
		centre = add(centre, scale(add(e.first.at, e.second.at), 0.5 * length));
		round += length;
	}
	centre = scale(centre, 1.0 / round);
	for (const Face &f : cap) {
		const V3 c = cross(sub(f.corners[1].at, f.corners[0].at), sub(f.corners[2].at, f.corners[0].at));
		if (dot(c, c) > area) {
			area = dot(c, c);
			largest = &f;
		}
	}
	const Corner &o = largest->corners[0];
	const V3 e1 = sub(largest->corners[1].at, o.at), e2 = sub(largest->corners[2].at, o.at);
	const double d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2), det = d11 * d22 - d12 * d12;
	const auto point = [&](double p_x, double p_y, double p_down, const V3 &p_normal) {
		Corner c;
		const V3 flat = add(centre, add(scale(u, p_x), scale(v, p_y)));
		const V3 d = sub(flat, o.at);
		const double s = (dot(d, e1) * d22 - dot(d, e2) * d12) / det, t = (dot(d, e2) * d11 - dot(d, e1) * d12) / det;
		for (size_t k = 0; k < c.uv.size(); ++k) {
			c.uv[k] = o.uv[k] + s * (largest->corners[1].uv[k] - o.uv[k]) + t * (largest->corners[2].uv[k] - o.uv[k]);
		}
		c.at = sub(flat, scale(p_axis, p_down));
		c.normal = p_normal;
		return c;
	};
	std::vector<V2> hole;
	if (p_width > 0) {
		hole = { { p_radius, p_width }, { -p_radius, p_width }, { -p_radius, -p_width }, { p_radius, -p_width } };
	} else {
		for (int i = 0; i < p_sides; ++i) {
			hole.push_back({ p_radius * std::cos(kTwoPi * i / p_sides), p_radius * std::sin(kTwoPi * i / p_sides) });
		}
	}
	const auto on_hole = [&](double p_angle) {
		const V2 d{ std::cos(p_angle), std::sin(p_angle) };
		double best = std::numeric_limits<double>::max();
		for (size_t i = 0; i < hole.size(); ++i) {
			const V2 &a = hole[i], &b = hole[(i + 1) % hole.size()];
			const V2 e{ b[0] - a[0], b[1] - a[1] };
			const double cr = d[0] * e[1] - d[1] * e[0];
			if (std::abs(cr) < 1e-12) {
				continue;
			}
			const double along = (a[0] * e[1] - a[1] * e[0]) / cr, at = (a[0] * d[1] - a[1] * d[0]) / cr;
			if (along > 0 && at >= -1e-9 && at <= 1 + 1e-9) {
				best = std::min(best, along);
			}
		}
		return V2{ d[0] * best, d[1] * best };
	};
	std::vector<double> angles;
	const auto angle_of = [&](const V3 &p_at) { return std::atan2(dot(sub(p_at, centre), v), dot(sub(p_at, centre), u)); };
	for (const auto &[k, e] : rim) {
		const double a0 = angle_of(e.first.at), turn = std::remainder(angle_of(e.second.at) - a0, kTwoPi);
		std::vector<double> stops{ 0.0, 1.0 };
		for (const V2 &h : hole) {
			const double s = std::remainder(std::atan2(h[1], h[0]) - a0, kTwoPi) / turn;
			if (s > 1e-4 && s < 1 - 1e-4) {
				stops.push_back(s);
			}
		}
		std::sort(stops.begin(), stops.end());
		for (size_t i = 0; i + 1 < stops.size(); ++i) {
			const V2 h0 = on_hole(a0 + turn * stops[i]), h1 = on_hole(a0 + turn * stops[i + 1]);
			Corner r0 = mix(e.first, e.second, stops[i]), r1 = mix(e.first, e.second, stops[i + 1]);
			quad(bone, { r0, r1, point(h1[0], h1[1], 0, p_axis), point(h0[0], h0[1], 0, p_axis) }, p_axis);
			const V2 m{ 0.5 * (h0[0] + h1[0]), 0.5 * (h0[1] + h1[1]) };
			const V2 along{ h1[0] - h0[0], h1[1] - h0[1] };
			V3 in = unit(add(scale(u, along[1]), scale(v, -along[0])));
			if (dot(in, add(scale(u, m[0]), scale(v, m[1]))) > 0) {
				in = scale(in, -1);
			}
			quad(bone, { point(h0[0], h0[1], 0, in), point(h1[0], h1[1], 0, in), point(h1[0], h1[1], p_depth, in),
							   point(h0[0], h0[1], p_depth, in) },
					in);
			triangle(bone, point(0, 0, p_depth, p_axis), point(h0[0], h0[1], p_depth, p_axis),
					point(h1[0], h1[1], p_depth, p_axis), p_axis);
		}
	}
	return cap.size();
}

void DetailMesh::lathe(const Lathe &p_lathe) {
	V3 u, v;
	basis(p_lathe.axis, u, v);
	if (p_lathe.profile.size() < 2) {
		return;
	}
	double walked = 0, total = 0;
	for (size_t i = 0; i + 1 < p_lathe.profile.size(); ++i) {
		const LathePoint &a = p_lathe.profile[i], &b = p_lathe.profile[i + 1];
		total += std::hypot(b.along - a.along, b.radius - a.radius);
	}
	const double facing = p_lathe.inward ? -1.0 : 1.0;
	for (size_t i = 0; i + 1 < p_lathe.profile.size(); ++i) {
		const LathePoint &a = p_lathe.profile[i], &b = p_lathe.profile[i + 1];
		const double step = std::hypot(b.along - a.along, b.radius - a.radius);
		if (step < 1e-9) {
			continue;
		}
		const double slope_out = (b.along - a.along) / step * facing, slope_along = -(b.radius - a.radius) / step * facing;
		for (int s = 0; s < p_lathe.segments; ++s) {
			std::array<Corner, 4> q;
			V3 middle{};
			for (int k = 0; k < 4; ++k) {
				const LathePoint &p = k < 2 ? a : b;
				const int column = s + ((k == 1 || k == 2) ? 1 : 0);
				const double t = kTwoPi * column / p_lathe.segments;
				const V3 out = add(scale(u, std::cos(t)), scale(v, std::sin(t)));
				Corner &c = q[size_t(k)];
				c.at = add(p_lathe.centre, add(scale(p_lathe.axis, p.along), scale(out, p.radius)));
				c.normal = add(scale(out, slope_out), scale(p_lathe.axis, slope_along));
				middle = add(middle, scale(c.normal, 0.25));
				const double around = std::abs(2.0 * column / p_lathe.segments - 1.0);
				const double down = (walked + (k < 2 ? 0 : step)) / total;
				c.uv = { p_lathe.uv.low[0] + (p_lathe.uv.high[0] - p_lathe.uv.low[0]) * down,
					p_lathe.uv.low[1] + (p_lathe.uv.high[1] - p_lathe.uv.low[1]) * around };
			}
			quad(p_lathe.bone, q, middle);
		}
		walked += step;
	}
}

void DetailMesh::write(PreparedSurface &r_surface, int32_t p_index) const {
	const bool skinned = !r_surface.bones.empty(), tangents = !r_surface.tangents.empty();
	const bool second = !r_surface.uv1.empty(), third = !r_surface.uv2.empty();
	PreparedSurface out;
	out.subset = r_surface.subset;
	out.material_index = r_surface.material_index;
	out.material_name = r_surface.material_name;
	out.category = r_surface.category;
	out.aabb_min = { 1e9f, 1e9f, 1e9f };
	out.aabb_max = { -1e9f, -1e9f, -1e9f };
	const bool coloured = !r_surface.colors.empty();
	std::map<std::array<float, 21 + kBentBones>, int32_t> seen;
	constexpr double kNeedle = 0.00005;
	for (size_t i = 0; i < faces_.size() + folded_.size(); ++i) {
		const bool folded = i >= faces_.size();
		Face f = folded ? folded_[i - faces_.size()] : faces_[i];
		if (f.surface != p_index) {
			continue;
		}
		// WHY: a needle's plane is rounding noise, so it is wound to face where its shading does.
		const V3 extent = sub(f.high(), f.low());
		if (!folded && turned_over(f) && doubled_area(f) < kNeedle * std::max({ extent[0], extent[1], extent[2] })) {
			std::swap(f.corners[1], f.corners[2]);
		}
		const V3 e1 = sub(f.corners[1].at, f.corners[0].at), e2 = sub(f.corners[2].at, f.corners[0].at);
		const V2 d1{ f.corners[1].uv[0] - f.corners[0].uv[0], f.corners[1].uv[1] - f.corners[0].uv[1] };
		const V2 d2{ f.corners[2].uv[0] - f.corners[0].uv[0], f.corners[2].uv[1] - f.corners[0].uv[1] };
		const double det = d1[0] * d2[1] - d2[0] * d1[1];
		// SOURCE: a survey of the 66 catalog guns with bf3dump vm export: retail tangents run against U, bitangents along V.
		const double way = det < 0 ? 1.0 : -1.0;
		const V3 along = scale(sub(scale(e1, d2[1]), scale(e2, d1[1])), way);
		const V3 across = scale(sub(scale(e2, d1[0]), scale(e1, d2[0])), -way);
		for (const Corner &c : f.corners) {
			const V3 n = unit(c.normal);
			const V3 side = unit(cross(n, std::abs(n[1]) < 0.9 ? V3{ 0, 1, 0 } : V3{ 1, 0, 0 }));
			const V3 flat = sub(along, scale(n, dot(along, n)));
			const V3 t = dot(flat, flat) > 1e-24 ? unit(flat) : side;
			const float sign = dot(cross(n, t), across) < 0 ? -1.0f : 1.0f;
			std::array<float, 21 + kBentBones> key{ float(c.at[0]), float(c.at[1]), float(c.at[2]), float(n[0]), float(n[1]), float(n[2]),
				float(c.uv[0]), float(c.uv[1]), float(f.bone), std::round(float(t[0]) * 16), std::round(float(t[1]) * 16),
				std::round(float(t[2]) * 16), sign,
				float(c.uv[2]), float(c.uv[3]), float(c.uv[4]), float(c.uv[5]),
				std::round(float(c.uv[6])), std::round(float(c.uv[7])), std::round(float(c.uv[8])), std::round(float(c.uv[9])) };
			std::ranges::copy(c.skin, key.begin() + 21);
			const auto [it, added] = seen.try_emplace(key, int32_t(out.vertex_count()));
			out.indices.push_back(it->second);
			if (!added) {
				continue;
			}
			for (size_t a = 0; a < 3; ++a) {
				out.positions.push_back(float(c.at[a]));
				out.normals.push_back(float(n[a]));
				out.aabb_min[a] = std::min(out.aabb_min[a], float(c.at[a]));
				out.aabb_max[a] = std::max(out.aabb_max[a], float(c.at[a]));
			}
			if (tangents) {
				out.tangents.insert(out.tangents.end(), { float(t[0]), float(t[1]), float(t[2]), sign });
			}
			out.uv0.insert(out.uv0.end(), { float(c.uv[0]), float(c.uv[1]) });
			if (second) {
				out.uv1.insert(out.uv1.end(), { float(c.uv[2]), float(c.uv[3]) });
			}
			if (third) {
				out.uv2.insert(out.uv2.end(), { float(c.uv[4]), float(c.uv[5]) });
			}
			for (size_t a = 6; a < 10 && coloured; ++a) {
				out.colors.push_back(uint8_t(std::clamp(std::lround(c.uv[a]), 0L, 255L)));
			}
			if (skinned) {
				std::array<std::pair<float, int32_t>, kBentBones> share{ { { 1.0f, f.bone } } };
				if (f.bone == kBent) {
					for (size_t l = 0; l < kBentBones; ++l) {
						share[l] = { c.skin[l], c.skin[l] > 0 ? bent_[l] : 0 };
					}
					std::ranges::sort(share, std::greater{});
				}
				const float whole = share[0].first + share[1].first + share[2].first + share[3].first;
				for (size_t l = 0; l < 4; ++l) {
					out.bones.push_back(share[l].second);
					out.weights.push_back(share[l].first / whole);
				}
			}
		}
		const int32_t *drawn = &out.indices[out.indices.size() - 3];
		if (drawn[0] == drawn[1] || drawn[1] == drawn[2] || drawn[0] == drawn[2]) {
			out.indices.resize(out.indices.size() - 3);
		}
	}
	r_surface = std::move(out);
}

}
