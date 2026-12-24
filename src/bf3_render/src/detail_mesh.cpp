#include "detail_mesh.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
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
	out.uv = { p_a.uv[0] + (p_b.uv[0] - p_a.uv[0]) * p_t, p_a.uv[1] + (p_b.uv[1] - p_a.uv[1]) * p_t };
	return out;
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

DetailMesh::DetailMesh(const PreparedSurface &p_surface) {
	const auto corner = [&](int32_t p_i) {
		const size_t i = size_t(p_i);
		Corner c;
		c.at = { p_surface.positions[i * 3], p_surface.positions[i * 3 + 1], p_surface.positions[i * 3 + 2] };
		c.normal = { p_surface.normals[i * 3], p_surface.normals[i * 3 + 1], p_surface.normals[i * 3 + 2] };
		c.uv = { p_surface.uv0[i * 2], p_surface.uv0[i * 2 + 1] };
		return c;
	};
	for (size_t t = 0; t + 2 < p_surface.indices.size(); t += 3) {
		Face f;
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
	label();
}

void DetailMesh::label() {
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
	components_ = int32_t(parent.size());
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

size_t DetailMesh::drop(const std::function<bool(const Face &)> &p_which) {
	return std::erase_if(faces_, p_which);
}

void DetailMesh::triangle(int32_t p_bone, const Corner &p_a, const Corner &p_b, const Corner &p_c, const V3 &p_outward) {
	Face f;
	f.bone = p_bone;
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
		const auto subdivide = [](const Face &f, const auto &p_split, std::vector<Face> &next) {
			const V3 plane = f.plane_normal();
			std::array<Corner, 3> mid;
			std::array<bool, 3> cut{};
			int count = 0;
			for (size_t i = 0; i < 3; ++i) {
				cut[i] = p_split(f.corners[i], f.corners[(i + 1) % 3], mid[i]);
				count += cut[i] ? 1 : 0;
			}
			const auto push = [&](const Corner &p_a, const Corner &p_b, const Corner &p_c) {
				Face g = f;
				g.corners = { p_a, p_b, p_c };
				// WHY: a cap's thin faces fold over where its rim bends past them; the folded slivers would face backwards.
				if (dot(g.plane_normal(), plane) > 0) {
					next.push_back(g);
				}
			};
			if (count == 0) {
				next.push_back(f);
			} else if (count == 3) {
				push(f.corners[0], mid[0], mid[2]);
				push(mid[0], f.corners[1], mid[1]);
				push(mid[2], mid[1], f.corners[2]);
				push(mid[0], mid[1], mid[2]);
			} else {
				size_t s = 0;
				while (count == 1 ? !cut[s] : cut[(s + 2) % 3]) {
					++s;
				}
				const Corner &a = f.corners[s], &b = f.corners[(s + 1) % 3], &c = f.corners[(s + 2) % 3];
				if (count == 1) {
					push(a, mid[s], c);
					push(mid[s], b, c);
				} else {
					push(mid[s], b, mid[(s + 1) % 3]);
					push(a, mid[s], mid[(s + 1) % 3]);
					push(a, mid[(s + 1) % 3], c);
				}
			}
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
	for (const auto &[k, e] : rim) {
		centre = add(centre, scale(e.first.at, 1.0 / double(rim.size())));
	}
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
		for (size_t k = 0; k < 2; ++k) {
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

void DetailMesh::write(PreparedSurface &r_surface) const {
	const bool skinned = !r_surface.bones.empty(), tangents = !r_surface.tangents.empty();
	PreparedSurface out;
	out.subset = r_surface.subset;
	out.material_index = r_surface.material_index;
	out.material_name = r_surface.material_name;
	out.category = r_surface.category;
	out.aabb_min = { 1e9f, 1e9f, 1e9f };
	out.aabb_max = { -1e9f, -1e9f, -1e9f };
	std::map<std::array<float, 13>, int32_t> seen;
	for (const Face &f : faces_) {
		const V3 e1 = sub(f.corners[1].at, f.corners[0].at), e2 = sub(f.corners[2].at, f.corners[0].at);
		const V2 d1{ f.corners[1].uv[0] - f.corners[0].uv[0], f.corners[1].uv[1] - f.corners[0].uv[1] };
		const V2 d2{ f.corners[2].uv[0] - f.corners[0].uv[0], f.corners[2].uv[1] - f.corners[0].uv[1] };
		const double det = d1[0] * d2[1] - d2[0] * d1[1];
		const double way = det < 0 ? -1.0 : 1.0;
		const V3 along = scale(sub(scale(e1, d2[1]), scale(e2, d1[1])), way);
		const V3 across = scale(sub(scale(e2, d1[0]), scale(e1, d2[0])), way);
		for (const Corner &c : f.corners) {
			const V3 n = unit(c.normal);
			const V3 side = unit(cross(n, std::abs(n[1]) < 0.9 ? V3{ 0, 1, 0 } : V3{ 1, 0, 0 }));
			const V3 flat = sub(along, scale(n, dot(along, n)));
			const V3 t = dot(flat, flat) > 1e-24 ? unit(flat) : side;
			const float sign = dot(cross(n, t), across) < 0 ? -1.0f : 1.0f;
			const std::array<float, 13> key{ float(c.at[0]), float(c.at[1]), float(c.at[2]), float(n[0]), float(n[1]), float(n[2]),
				float(c.uv[0]), float(c.uv[1]), float(f.bone), std::round(float(t[0]) * 16), std::round(float(t[1]) * 16),
				std::round(float(t[2]) * 16), sign };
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
			if (skinned) {
				out.bones.insert(out.bones.end(), { f.bone, 0, 0, 0 });
				out.weights.insert(out.weights.end(), { 1.0f, 0.0f, 0.0f, 0.0f });
			}
		}
	}
	r_surface = std::move(out);
}

}
