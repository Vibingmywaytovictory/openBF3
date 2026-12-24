#include "detail_mesh.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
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

void DetailMesh::take(const PreparedSurface &p_surface, int32_t p_index) {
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
		return c;
	};
	for (size_t t = 0; t + 2 < p_surface.indices.size(); t += 3) {
		Face f;
		f.surface = p_index;
		for (size_t k = 0; k < 3; ++k) {
			f.corners[k] = corner(p_surface.indices[t + k]);
		}
		// WHY: a few retail faces (the M416's muzzle ring) carry normals that point into the gun, which lights them wrongly.
		const V3 plane = f.plane_normal();
		for (Corner &c : f.corners) {
			c.normal = dot(c.normal, plane) < 0 ? plane : c.normal;
		}
		if (!p_surface.bones.empty()) {
			const size_t v = size_t(p_surface.indices[t]) * 4;
			size_t best = 0;
			for (size_t l = 1; l < 4; ++l) {
				best = p_surface.weights[v + l] > p_surface.weights[v + best] ? l : best;
			}
			f.bone = p_surface.bones[v + best];
		}
		faces_.push_back(f);
	}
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
				std::ranges::any_of(p_cut.grooves, [&](const Interval &p_g) { return p_g[0] < hi[2] && p_g[1] > lo[2]; });
		if (hit) {
			taken.push_back(p_f);
		}
		return hit;
	});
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
		const auto wall = [&](double p_z, double p_facing) {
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
			for (size_t i = 0; i < 4; ++i) {
				q[i].normal = out;
				// STAND-IN: a tooth's side takes the 2 to 5 texels of painted shadow beside it. Settle: owner's eye.
				const double texel = p_facing * (i < 2 ? 2.0 : 5.0) / 2048.0;
				q[i].uv[0] += run[0] / pace * texel;
				q[i].uv[1] += run[1] / pace * texel;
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
			fan(clip(clip(whole, 2, in0, true), 2, in1, false), n);
			for (const bool end : { false, true }) {
				if (!ease || !(end ? p_cut_after : cut_before)) {
					continue;
				}
				const double edge = end ? p_to : cursor, inner = end ? in1 : in0;
				std::vector<Corner> piece = clip(clip(whole, 2, std::min(edge, inner), true), 2, std::max(edge, inner), false);
				const V3 tilted = unit(add(n, V3{ 0, 0, end ? 1.0 : -1.0 }));
				for (Corner &v : piece) {
					v = lowered(v, height(v.at) - p_cut.chamfer * std::clamp(std::abs(v.at[2] - inner) / c, 0.0, 1.0));
					v.normal = tilted;
				}
				fan(piece, tilted);
			}
		};
		for (const Interval &g : p_cut.grooves) {
			const double from = std::max(g[0], lo), to = std::min(g[1], hi);
			if (to <= from) {
				continue;
			}
			solid(from, g[0] > lo);
			const std::vector<Corner> piece = clip(clip(whole, 2, from, true), 2, to, false);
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
					wall(g[0], 1.0);
				}
				if (g[1] < hi) {
					wall(g[1], -1.0);
				}
			}
			cursor = to;
			cut_before = g[1] < hi;
		}
		solid(hi, false);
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
	for (size_t f = 0; f < count; ++f) {
		for (size_t k = 0; k < 3; ++k) {
			if (width[size_t(corner[f][k])] > 0 && !fans[size_t(corner[f][k])].empty()) {
				faces_[f].corners[k].uv = Texels(before[f])(moved[f][k]);
			}
			faces_[f].corners[k].at = moved[f][k];
		}
	}
	size_t bevels = 0;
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
		quad(before[f].bone, q, unit(add(plane[f], plane[g])));
		++bevels;
	}
	for (size_t v = 0; v < at.size(); ++v) {
		if (fans[v].size() < 3 || width[v] <= 0) {
			continue;
		}
		std::vector<Corner> cap;
		V3 out{};
		for (const Fan &fan : fans[v]) {
			const size_t f = size_t(fan.faces.front());
			Corner c = faces_[f].corners[slot(fan.faces.front(), int32_t(v))];
			c.uv = cap.empty() ? c.uv : cap.front().uv;
			cap.push_back(c);
			out = add(out, plane[f]);
		}
		surface_ = before[size_t(around[v].front())].surface;
		for (size_t i = 2; i < cap.size(); ++i) {
			triangle(before[size_t(around[v].front())].bone, cap[0], cap[i - 1], cap[i], unit(out));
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
	std::map<std::array<float, 21>, int32_t> seen;
	constexpr double kNeedle = 0.00005;
	for (Face f : faces_) {
		if (f.surface != p_index) {
			continue;
		}
		// WHY: a needle's plane is rounding noise, so it is wound to face where its shading does.
		const V3 extent = sub(f.high(), f.low());
		if (turned_over(f) && doubled_area(f) < kNeedle * std::max({ extent[0], extent[1], extent[2] })) {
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
			const std::array<float, 21> key{ float(c.at[0]), float(c.at[1]), float(c.at[2]), float(n[0]), float(n[1]), float(n[2]),
				float(c.uv[0]), float(c.uv[1]), float(f.bone), std::round(float(t[0]) * 16), std::round(float(t[1]) * 16),
				std::round(float(t[2]) * 16), sign,
				float(c.uv[2]), float(c.uv[3]), float(c.uv[4]), float(c.uv[5]),
				std::round(float(c.uv[6])), std::round(float(c.uv[7])), std::round(float(c.uv[8])), std::round(float(c.uv[9])) };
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
				out.bones.insert(out.bones.end(), { f.bone, 0, 0, 0 });
				out.weights.insert(out.weights.end(), { 1.0f, 0.0f, 0.0f, 0.0f });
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
