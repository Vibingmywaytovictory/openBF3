#include "bf3/render/placed_decals.h"

#include "bf3/core/level/world.h"
#include "bf3/core/math.h"
#include "bf3/core/util/text.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/roads.h"
#include "bf3/render/shader_database.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <optional>
#include <set>

namespace bf3::render {

namespace {

using core::EbxInstance;
using core::EbxValue;
using core::Vec3;
using core::level::LevelTransform;
using core::level::ObjectKind;
using core::vec::cross;
using core::vec::dot;
using core::vec::normalize_or;
using core::vec::scale;
using core::vec::sub;

std::optional<float> struct_f32(const core::EbxStruct &p_s, std::string_view p_field) {
	const std::optional<EbxValue> v = p_s.get(p_field);
	return v ? v->as_f32() : std::nullopt;
}

std::optional<bool> struct_bool(const core::EbxStruct &p_s, std::string_view p_field) {
	const std::optional<EbxValue> v = p_s.get(p_field);
	return v ? v->as_bool() : std::nullopt;
}

struct DecalFrame {
	core::Transform inverse{};
	Vec3 right{};
	Vec3 up{};
	Vec3 forward{};
	bool ok = false;
};

DecalFrame decal_frame(const LevelTransform &p_t) {
	DecalFrame f;
	// INFERRED: the basis rows are the box's full extents. Settle: notes R17-MT-decals D4 (box convention not read).
	// WHY: Metro's decal_lines_01 segments abut their crossings only as full extents, as half extents they overlap.
	const float s = 0.5f * p_t.scale;
	f.right = { p_t.right[0] * s, p_t.right[1] * s, p_t.right[2] * s };
	f.up = { p_t.up[0] * s, p_t.up[1] * s, p_t.up[2] * s };
	f.forward = { p_t.forward[0] * s, p_t.forward[1] * s, p_t.forward[2] * s };
	const core::Transform box = core::Transform::from_axes({ f.right, f.up, f.forward }, p_t.trans);
	const float det = box.determinant();
	if (!(std::fabs(det) > 1e-12f) || !std::isfinite(det)) {
		return f;
	}
	f.inverse = box.inverse();
	f.ok = true;
	return f;
}

struct ClipVertex {
	Vec3 world{};
	Vec3 box{};
	Vec3 normal{};
	std::array<float, 2> radiosity{};
	std::array<float, 2> uv0{};
	std::array<float, 2> uv1{};
	std::array<float, 2> uv2{};
	std::array<float, 4> color{ 1.0f, 1.0f, 1.0f, 1.0f };
	std::array<float, 4> tangent{ 1.0f, 0.0f, 0.0f, 1.0f };
};

ClipVertex lerp_vertex(const ClipVertex &p_a, const ClipVertex &p_b, float p_t) {
	ClipVertex v;
	for (size_t i = 0; i < 3; ++i) {
		v.world[i] = p_a.world[i] + (p_b.world[i] - p_a.world[i]) * p_t;
		v.box[i] = p_a.box[i] + (p_b.box[i] - p_a.box[i]) * p_t;
		v.normal[i] = p_a.normal[i] + (p_b.normal[i] - p_a.normal[i]) * p_t;
	}
	for (size_t i = 0; i < 2; ++i) {
		v.radiosity[i] = p_a.radiosity[i] + (p_b.radiosity[i] - p_a.radiosity[i]) * p_t;
		v.uv0[i] = p_a.uv0[i] + (p_b.uv0[i] - p_a.uv0[i]) * p_t;
		v.uv1[i] = p_a.uv1[i] + (p_b.uv1[i] - p_a.uv1[i]) * p_t;
		v.uv2[i] = p_a.uv2[i] + (p_b.uv2[i] - p_a.uv2[i]) * p_t;
	}
	for (size_t i = 0; i < 4; ++i) {
		v.color[i] = p_a.color[i] + (p_b.color[i] - p_a.color[i]) * p_t;
		v.tangent[i] = p_a.tangent[i] + (p_b.tangent[i] - p_a.tangent[i]) * p_t;
	}
	return v;
}

void clip_plane(std::vector<ClipVertex> &r_poly, size_t p_axis, float p_sign, std::vector<ClipVertex> &r_scratch) {
	r_scratch.clear();
	const size_t n = r_poly.size();
	for (size_t i = 0; i < n; ++i) {
		const ClipVertex &a = r_poly[i];
		const ClipVertex &b = r_poly[(i + 1) % n];
		const float da = 1.0f - p_sign * a.box[p_axis];
		const float db = 1.0f - p_sign * b.box[p_axis];
		if (da >= 0.0f) {
			r_scratch.push_back(a);
		}
		if ((da >= 0.0f) != (db >= 0.0f)) {
			r_scratch.push_back(lerp_vertex(a, b, da / (da - db)));
		}
	}
	r_poly.swap(r_scratch);
}

}

float decal_radius(const LevelTransform &p_transform) {
	const Vec3 s = p_transform.axis_scales();
	return std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
}

core::Result<std::vector<PlacedDecal>> read_placed_decals(
		const core::EbxResolver &p_db, const core::level::World &p_world) {
	std::vector<PlacedDecal> out;
	for (uint32_t at = 0; at < p_world.objects.size(); ++at) {
		const core::level::PlacedObject &object = p_world.objects[at];
		if (object.kind != ObjectKind::Decal || !object.entity.is_a("DecalEntityData")) {
			continue;
		}
		if (out.size() >= kMaxPlacedDecals) {
			return core::make_error("more than " + std::to_string(kMaxPlacedDecals) + " placed decals");
		}
		PlacedDecal d;
		d.object = at;
		d.transform = object.transform;
		d.shader = std::string(kDefaultDecalShader);
		if (const std::optional<EbxInstance> shader = p_db.follow(object.entity.data(), "Shader")) {
			if (const std::optional<std::string_view> name = p_db.name_of(shader->partition().guid())) {
				d.shader = core::to_lower_ascii(*name);
			}
		}
		if (const std::optional<EbxValue> tile = object.entity.get("AtlasTile")) {
			if (const std::optional<core::EbxStruct> t = tile->as_struct()) {
				d.tile.index_x = struct_f32(*t, "TileIndexX").value_or(0.0f);
				d.tile.index_y = struct_f32(*t, "TileIndexY").value_or(0.0f);
				d.tile.count_x = struct_f32(*t, "TileCountX").value_or(1.0f);
				d.tile.count_y = struct_f32(*t, "TileCountY").value_or(1.0f);
				d.tile.flip_x = struct_bool(*t, "FlipX").value_or(false);
				d.tile.flip_y = struct_bool(*t, "FlipY").value_or(false);
			}
		}
		if (!(d.tile.count_x > 0.0f) || !(d.tile.count_y > 0.0f) || !std::isfinite(d.tile.index_x) ||
				!std::isfinite(d.tile.index_y)) {
			return core::make_error("decal " + object.entity.guid().to_string() + " has an unusable AtlasTile");
		}
		const std::optional<EbxValue> priority = object.entity.get("SortingPriority");
		d.sorting_priority =
				uint8_t(std::min<uint32_t>((priority ? priority->as_u32() : std::nullopt).value_or(0), 255));
		d.projected = struct_bool(object.entity.data(), "Projected").value_or(true);
		d.enabled = struct_bool(object.entity.data(), "Enabled").value_or(true);
		out.push_back(std::move(d));
	}
	return out;
}

// SOURCE: notes R17-MT-decals D3 and its checker: every mesh entity whose bounds meet the sphere of radius
// decal_radius around the decal's position receives the decal.
// INFERRED: an instance hidden at level start was not there for the one-time placement (D2) and receives nothing.
// Settle: the spawn query's treatment of hidden entities read (notes R17-MT-decals Not found).
void hit_decal_instances(const LevelScenePlan &p_plan, std::vector<PlacedDecal> &r_decals) {
	struct Box {
		Vec3 lo, hi;
	};
	std::vector<std::optional<Box>> boxes(p_plan.instances.size());
	for (size_t i = 0; i < p_plan.instances.size(); ++i) {
		const SceneInstancePlan &inst = p_plan.instances[i];
		if (!inst.visible_at_start || inst.tree != kNoSceneTree || inst.mesh >= p_plan.meshes.size() ||
				!p_plan.meshes[inst.mesh].local_box) {
			continue;
		}
		const SceneMeshPlan &mesh = p_plan.meshes[inst.mesh];
		const std::array<Vec3, 2> &b = *mesh.local_box;
		Box box{ { INFINITY, INFINITY, INFINITY }, { -INFINITY, -INFINITY, -INFINITY } };
		for (uint32_t c = 0; c < 8; ++c) {
			Vec3 p{ b[c & 1u][0], b[(c >> 1) & 1u][1], b[(c >> 2) & 1u][2] };
			if (mesh.bake) {
				const std::array<Vec3, 3> &m = *mesh.bake;
				p = { dot(m[0], p), dot(m[1], p), dot(m[2], p) };
			}
			const Vec3 w = inst.transform.transform_point(p);
			for (size_t k = 0; k < 3; ++k) {
				box.lo[k] = std::min(box.lo[k], w[k]);
				box.hi[k] = std::max(box.hi[k], w[k]);
			}
		}
		boxes[i] = box;
	}
	for (PlacedDecal &d : r_decals) {
		d.instances.clear();
		if (!d.projected) {
			continue;
		}
		const float r = decal_radius(d.transform);
		const Vec3 &c = d.transform.trans;
		for (size_t i = 0; i < boxes.size(); ++i) {
			if (!boxes[i]) {
				continue;
			}
			float d2 = 0.0f;
			for (size_t k = 0; k < 3; ++k) {
				const float e = std::max({ boxes[i]->lo[k] - c[k], 0.0f, c[k] - boxes[i]->hi[k] });
				d2 += e * e;
			}
			if (d2 <= r * r) {
				d.instances.push_back(uint32_t(i));
			}
		}
	}
}

// SOURCE: notes R17-MT-decals and its checker: the decal pass writes G-buffer targets 0 and 1, so only a surface drawn
// into the G-buffer (not a blended or glass one) shows a placed decal.
std::vector<bool> decal_receivers(const LevelScenePlan &p_plan, uint32_t p_mesh, const PreparedMesh &p_prepared) {
	std::vector<bool> out(p_prepared.surfaces.size(), false);
	if (p_mesh >= p_plan.meshes.size()) {
		return out;
	}
	const std::vector<uint32_t> &slots = p_plan.meshes[p_mesh].surface_materials;
	for (size_t s = 0; s < p_prepared.surfaces.size(); ++s) {
		const uint32_t slot = p_prepared.surfaces[s].material_index;
		const uint32_t material = slot < slots.size() ? slots[slot] : kSceneUndrawnMaterial;
		out[s] = material < p_plan.materials.size() && !p_plan.materials[material].blend &&
				!p_plan.materials[material].glass;
	}
	return out;
}

// INFERRED: the box's s and t run from 0 to 1 across the tile and the fractional TileIndex is an offset in tiles
// (notes R17-MT-decals D5). Settle: the decal clipping job's UV formula read (notes R17-MT-decals Not found).
std::array<float, 2> decal_atlas_uv(const DecalAtlasTile &p_tile, float p_s, float p_t) {
	const float s = p_tile.flip_x ? 1.0f - p_s : p_s;
	const float t = p_tile.flip_y ? 1.0f - p_t : p_t;
	return { (p_tile.index_x + s) / p_tile.count_x, (p_tile.index_y + t) / p_tile.count_y };
}

// INFERRED: the box is projected along up, with s along right and t along forward.
// Settle: the decal clipping job's box read (notes R17-MT-decals D4, Not found).
// INFERRED: a triangle facing away from the decal's up receives nothing. Settle: the clipping job's rejection read.
DecalClipStats clip_decal(const PlacedDecal &p_decal, const PreparedMesh &p_mesh, const LevelTransform &p_instance,
		const std::vector<bool> &p_surface_receives, PreparedSurface &r_out) {
	DecalClipStats stats;
	const DecalFrame frame = decal_frame(p_decal.transform);
	if (!frame.ok) {
		return stats;
	}
	const Vec3 up_dir = normalize_or(frame.up, { 0.0f, 1.0f, 0.0f });
	const Vec3 right_dir = normalize_or(frame.right, { 1.0f, 0.0f, 0.0f });
	const Vec3 forward_dir = normalize_or(frame.forward, { 0.0f, 0.0f, 1.0f });
	const bool mirrored = p_instance.determinant() < 0.0f;
	std::vector<ClipVertex> poly, scratch;
	for (size_t s = 0; s < p_mesh.surfaces.size(); ++s) {
		if (s >= p_surface_receives.size() || !p_surface_receives[s]) {
			continue;
		}
		const PreparedSurface &surface = p_mesh.surfaces[s];
		const size_t vc = surface.vertex_count();
		const bool normals = surface.normals.size() == vc * 3;
		const bool radiosity = surface.uv_radiosity.size() == vc * 2;
		const bool receiver_uv0 = surface.uv0.size() == vc * 2;
		const bool receiver_uv1 = surface.uv1.size() == vc * 2;
		const bool receiver_uv2 = surface.uv2.size() == vc * 2;
		const bool receiver_color = surface.colors.size() == vc * 4;
		const bool receiver_tangents = surface.tangents.size() == vc * 4;
		std::vector<std::optional<ClipVertex>> moved(vc);
		const auto vertex = [&](int32_t p_index) -> const ClipVertex & {
			std::optional<ClipVertex> &v = moved[size_t(p_index)];
			if (!v) {
				ClipVertex c;
				const size_t i = size_t(p_index);
				c.world = p_instance.transform_point(
						{ surface.positions[i * 3], surface.positions[i * 3 + 1], surface.positions[i * 3 + 2] });
				c.box = frame.inverse.transform_point(c.world);
				if (normals) {
					c.normal = normalize_or(p_instance.rotate({ surface.normals[i * 3], surface.normals[i * 3 + 1],
													surface.normals[i * 3 + 2] }),
							up_dir);
				}
				if (radiosity) {
					c.radiosity = { surface.uv_radiosity[i * 2], surface.uv_radiosity[i * 2 + 1] };
				}
				if (receiver_uv0) {
					c.uv0 = { surface.uv0[i * 2], surface.uv0[i * 2 + 1] };
				}
				if (receiver_uv1) {
					c.uv1 = { surface.uv1[i * 2], surface.uv1[i * 2 + 1] };
				}
				if (receiver_uv2) {
					c.uv2 = { surface.uv2[i * 2], surface.uv2[i * 2 + 1] };
				}
				if (receiver_color) {
					for (size_t k = 0; k < 4; ++k) {
						c.color[k] = float(surface.colors[i * 4 + k]) / 255.0f;
					}
				}
				if (receiver_tangents) {
					const Vec3 t = p_instance.rotate(
							{ surface.tangents[i * 4], surface.tangents[i * 4 + 1], surface.tangents[i * 4 + 2] });
					c.tangent = { t[0], t[1], t[2], surface.tangents[i * 4 + 3] < 0.0f ? -1.0f : 1.0f };
				} else {
					const Vec3 n = normalize_or(normalize_or(c.normal, up_dir), up_dir);
					const Vec3 t = normalize_or(cross({ n[2], -n[0], n[1] }, n), right_dir);
					c.tangent = { t[0], t[1], t[2], 1.0f };
				}
				v = c;
			}
			return *v;
		};
		for (size_t t = 0; t + 2 < surface.indices.size(); t += 3) {
			const std::array<int32_t, 3> idx{ surface.indices[t], surface.indices[t + 1], surface.indices[t + 2] };
			if (std::any_of(idx.begin(), idx.end(), [&](int32_t p_i) { return p_i < 0 || size_t(p_i) >= vc; })) {
				continue;
			}
			const ClipVertex &a = vertex(idx[0]), &b = vertex(idx[1]), &c = vertex(idx[2]);
			bool outside = false;
			for (size_t axis = 0; axis < 3 && !outside; ++axis) {
				outside = (a.box[axis] > 1.0f && b.box[axis] > 1.0f && c.box[axis] > 1.0f) ||
						(a.box[axis] < -1.0f && b.box[axis] < -1.0f && c.box[axis] < -1.0f);
			}
			if (outside) {
				continue;
			}
			++stats.triangles_in;
			Vec3 face = cross(sub(b.world, a.world), sub(c.world, a.world));
			if (mirrored) {
				face = { -face[0], -face[1], -face[2] };
			}
			if (normals) {
				const Vec3 avg{ a.normal[0] + b.normal[0] + c.normal[0], a.normal[1] + b.normal[1] + c.normal[1],
					a.normal[2] + b.normal[2] + c.normal[2] };
				if (dot(avg, face) < 0.0f) {
					face = { -face[0], -face[1], -face[2] };
				}
			}
			if (dot(face, up_dir) <= 0.0f) {
				++stats.back_facing;
				continue;
			}
			poly = { a, b, c };
			for (size_t axis = 0; axis < 3 && poly.size() >= 3; ++axis) {
				clip_plane(poly, axis, 1.0f, scratch);
				if (poly.size() >= 3) {
					clip_plane(poly, axis, -1.0f, scratch);
				}
			}
			if (poly.size() < 3) {
				continue;
			}
			if (r_out.indices.size() / 3 + poly.size() - 2 > kMaxDecalTriangles) {
				return stats;
			}
			const Vec3 face_dir = normalize_or(face, up_dir);
			const int32_t base = int32_t(r_out.vertex_count());
			for (const ClipVertex &v : poly) {
				const Vec3 n = normals ? normalize_or(v.normal, face_dir) : face_dir;
				const Vec3 tangent = normalize_or(sub(right_dir, scale(n, dot(n, right_dir))), right_dir);
				const float sign = dot(cross(n, tangent), forward_dir) >= 0.0f ? 1.0f : -1.0f;
				r_out.positions.insert(r_out.positions.end(), { v.world[0], v.world[1], v.world[2] });
				r_out.normals.insert(r_out.normals.end(), { n[0], n[1], n[2] });
				r_out.tangents.insert(r_out.tangents.end(), { tangent[0], tangent[1], tangent[2], sign });
				const std::array<float, 2> uv =
						decal_atlas_uv(p_decal.tile, 0.5f * (v.box[0] + 1.0f), 0.5f * (v.box[2] + 1.0f));
				r_out.uv0.insert(r_out.uv0.end(), { uv[0], uv[1] });
				r_out.uv_radiosity.insert(r_out.uv_radiosity.end(), { v.radiosity[0], v.radiosity[1] });
				r_out.uv1.insert(r_out.uv1.end(), { v.uv0[0], v.uv0[1] });
				r_out.uv2.insert(r_out.uv2.end(), { v.uv1[0], v.uv1[1] });
				r_out.receiver_uv2.insert(r_out.receiver_uv2.end(), { v.uv2[0], v.uv2[1] });
				r_out.receiver_tangent.insert(r_out.receiver_tangent.end(), v.tangent.begin(), v.tangent.end());
				for (size_t k = 0; k < 4; ++k) {
					r_out.colors.push_back(uint8_t(std::lround(std::clamp(v.color[k], 0.0f, 1.0f) * 255.0f)));
				}
			}
			// WHY: the copy is in world space, so a mirrored instance's flipped winding is undone here.
			for (size_t k = 1; k + 1 < poly.size(); ++k) {
				const int32_t b1 = base + int32_t(mirrored ? k + 1 : k), b2 = base + int32_t(mirrored ? k : k + 1);
				r_out.indices.insert(r_out.indices.end(), { base, b1, b2 });
				++stats.triangles_out;
			}
		}
	}
	return stats;
}

void append_decal_piece(PreparedSurface &r_dst, const PreparedSurface &p_src, uint8_t p_decal_light_slot) {
	const int32_t base = int32_t(r_dst.positions.size() / 3);
	const size_t count = p_src.vertex_count();
	r_dst.positions.insert(r_dst.positions.end(), p_src.positions.begin(), p_src.positions.end());
	r_dst.normals.insert(r_dst.normals.end(), p_src.normals.begin(), p_src.normals.end());
	r_dst.tangents.insert(r_dst.tangents.end(), p_src.tangents.begin(), p_src.tangents.end());
	r_dst.uv0.insert(r_dst.uv0.end(), p_src.uv0.begin(), p_src.uv0.end());
	r_dst.uv1.insert(r_dst.uv1.end(), p_src.uv1.begin(), p_src.uv1.end());
	r_dst.uv2.insert(r_dst.uv2.end(), p_src.uv2.begin(), p_src.uv2.end());
	r_dst.uv_radiosity.insert(r_dst.uv_radiosity.end(), p_src.uv_radiosity.begin(), p_src.uv_radiosity.end());
	r_dst.receiver_uv2.insert(r_dst.receiver_uv2.end(), p_src.receiver_uv2.begin(), p_src.receiver_uv2.end());
	r_dst.receiver_tangent.insert(
			r_dst.receiver_tangent.end(), p_src.receiver_tangent.begin(), p_src.receiver_tangent.end());
	const size_t color_start = r_dst.colors.size();
	if (p_src.colors.size() == count * 4) {
		r_dst.colors.insert(r_dst.colors.end(), p_src.colors.begin(), p_src.colors.end());
	} else {
		r_dst.colors.resize(color_start + count * 4, 255);
	}
	r_dst.decal_light.insert(r_dst.decal_light.end(), count, p_decal_light_slot);
	r_dst.indices.reserve(r_dst.indices.size() + p_src.indices.size());
	for (const int32_t index : p_src.indices) {
		r_dst.indices.push_back(base + index);
	}
}

bool decal_draw_before(const DecalDrawOrder &p_a, const DecalDrawOrder &p_b) {
	if (p_a.sorting_priority != p_b.sorting_priority) {
		return p_a.sorting_priority < p_b.sorting_priority;
	}
	if (p_a.instance != p_b.instance) {
		return p_a.instance < p_b.instance;
	}
	if (p_a.decal != p_b.decal) {
		return p_a.decal < p_b.decal;
	}
	return p_a.receiver_material < p_b.receiver_material;
}

DecalGloss decal_receiver_gloss(DecalBlend p_blend, float p_receiver_smoothness, float p_receiver_specular, float p_alpha) {
	// SOURCE: notes R17-MT-decals D7 and its checker: modes 4 and 8 write the target alpha channels and scale the
	// receiver's smoothness and specular by (1 - a); the other placed-decal modes keep the receiver's values.
	const bool scale = p_blend == DecalBlend::LerpNoSpec || p_blend == DecalBlend::LerpDiffuseNoSpec;
	const float factor = scale ? 1.0f - p_alpha : 1.0f;
	return DecalGloss{ p_receiver_smoothness * factor, p_receiver_specular * factor };
}

namespace {

bool receiver_symbol(const std::string &p_token) {
	const auto digit_at = [&](size_t p_at) {
		return p_at < p_token.size() && std::isdigit(static_cast<unsigned char>(p_token[p_at])) != 0;
	};
	if (p_token.size() >= 2 && (p_token[0] == 't' || p_token[0] == 'x' || p_token[0] == 'r' || p_token[0] == 'o' ||
									   p_token[0] == 'v') &&
			digit_at(1)) {
		return true;
	}
	if (p_token.size() > 2 && p_token.rfind("cb", 0) == 0 && digit_at(2)) {
		return true;
	}
	return p_token.size() > 3 && p_token.rfind("vso", 0) == 0 && digit_at(3);
}

std::string rename_receiver_tokens(const std::string &p_code) {
	std::string out;
	out.reserve(p_code.size() + 64);
	size_t at = 0;
	while (at < p_code.size()) {
		const unsigned char c = static_cast<unsigned char>(p_code[at]);
		if (std::isalpha(c) == 0 && c != '_') {
			out.push_back(p_code[at++]);
			continue;
		}
		const size_t start = at;
		while (at < p_code.size()) {
			const unsigned char d = static_cast<unsigned char>(p_code[at]);
			if (std::isalnum(d) == 0 && d != '_') {
				break;
			}
			++at;
		}
		const std::string token = p_code.substr(start, at - start);
		if (receiver_symbol(token)) {
			out += "rcv_";
		}
		out += token;
	}
	return out;
}

std::string replace_tokens(const std::string &p_code, const std::map<std::string, std::string> &p_map) {
	std::string out;
	out.reserve(p_code.size() + 64);
	size_t at = 0;
	while (at < p_code.size()) {
		const unsigned char c = static_cast<unsigned char>(p_code[at]);
		if (std::isalpha(c) == 0 && c != '_') {
			out.push_back(p_code[at++]);
			continue;
		}
		const size_t start = at;
		while (at < p_code.size()) {
			const unsigned char d = static_cast<unsigned char>(p_code[at]);
			if (std::isalnum(d) == 0 && d != '_') {
				break;
			}
			++at;
		}
		const std::string token = p_code.substr(start, at - start);
		const auto found = p_map.find(token);
		out += found == p_map.end() ? token : found->second;
	}
	return out;
}

std::optional<std::string> function_body(const std::string &p_code, const std::string &p_head) {
	const size_t head = p_code.find(p_head);
	if (head == std::string::npos) {
		return std::nullopt;
	}
	const size_t open = p_code.find('{', head + p_head.size());
	if (open == std::string::npos) {
		return std::nullopt;
	}
	int depth = 0;
	for (size_t i = open; i < p_code.size(); ++i) {
		if (p_code[i] == '{') {
			++depth;
		} else if (p_code[i] == '}') {
			--depth;
			if (depth == 0) {
				return p_code.substr(open + 1, i - open - 1);
			}
		}
	}
	return std::nullopt;
}

// WHY: the clipped decal mesh stores the receiver's uv0 in its UV2 attribute and uv1/uv2 in the rcv_fUV12 varying, so
// the receiver fragment's UV, UV2 and CUSTOM0 read those.
const std::map<std::string, std::string> &receiver_fragment_inputs() {
	static const std::map<std::string, std::string> kInputs{
		{ "UV", "UV2" },
		{ "UV2", "rcv_fUV12.xy" },
		{ "CUSTOM0", "rcv_fUV12.zw" },
	};
	return kInputs;
}

const std::map<std::string, std::string> &receiver_vertex_inputs() {
	static const std::map<std::string, std::string> kInputs{
		{ "VERTEX", "rcv_VERTEX" }, { "NORMAL", "rcv_NORMAL" }, { "TANGENT", "rcv_TANGENT" },
		{ "BINORMAL", "rcv_BINORMAL" }, { "UV2", "rcv_UV2" }, { "UV", "rcv_UV" },
		{ "CUSTOM0", "rcv_CUSTOM0" }, { "CUSTOM1", "rcv_CUSTOM1" }, { "COLOR", "rcv_COLOR" },
	};
	return kInputs;
}

std::string strip_cloud_lines(const std::string &p_body) {
	const std::vector<std::string> lines = [&]() {
		std::vector<std::string> out;
		size_t start = 0;
		while (start <= p_body.size()) {
			const size_t end = p_body.find('\n', start);
			if (end == std::string::npos) {
				out.push_back(p_body.substr(start));
				break;
			}
			out.push_back(p_body.substr(start, end - start));
			start = end + 1;
		}
		return out;
	}();
	std::string out;
	bool cloud = false;
	for (const std::string &line : lines) {
		if (line.find("bf3_cloud_world") != std::string::npos) {
			cloud = true;
		}
		if (cloud) {
			if (line.find("bf3_cloud =") != std::string::npos) {
				cloud = false;
			}
			continue;
		}
		out += line;
		out += '\n';
	}
	return out;
}

struct SliceLine {
	enum class Kind : uint8_t { Declaration, Assign, Discard, Other };
	Kind kind = Kind::Other;
	std::string raw;
	std::string name;
	std::string rhs;
	uint8_t mask = 0xF;
	bool keep = false;
};

uint8_t swizzle_lanes(const std::string &p_swizzle) {
	uint8_t mask = 0;
	for (const char c : p_swizzle) {
		mask |= c == 'x' ? 1u : c == 'y' ? 2u : c == 'z' ? 4u : c == 'w' ? 8u : 0u;
	}
	return mask;
}

bool identifier_char(unsigned char p_c) {
	return std::isalnum(p_c) != 0 || p_c == '_';
}

std::optional<SliceLine> parse_slice_line(const std::string &p_line) {
	size_t first = 0;
	while (first < p_line.size() && (p_line[first] == ' ' || p_line[first] == '\t' || p_line[first] == '\r')) {
		++first;
	}
	size_t last = p_line.size();
	while (last > first && (p_line[last - 1] == ' ' || p_line[last - 1] == '\t' || p_line[last - 1] == '\r')) {
		--last;
	}
	SliceLine out;
	out.raw = p_line.substr(0, last);
	const std::string text = p_line.substr(first, last - first);
	if (text.empty() || text.rfind("//", 0) == 0) {
		out.kind = SliceLine::Kind::Other;
		return out;
	}
	if (text.rfind("if ", 0) == 0 && text.find("discard") != std::string::npos) {
		out.kind = SliceLine::Kind::Discard;
		out.rhs = text;
		return out;
	}
	const size_t space = text.find(' ');
	if (space != std::string::npos) {
		const std::string type = text.substr(0, space);
		const bool declaration = type == "vec2" || type == "vec3" || type == "vec4" || type == "float" ||
				type == "int" || type == "bool";
		if (declaration) {
			size_t pos = space;
			while (pos < text.size() && text[pos] == ' ') {
				++pos;
			}
			const size_t name_start = pos;
			if (pos >= text.size() || !(std::isalpha(static_cast<unsigned char>(text[pos])) != 0 || text[pos] == '_')) {
				return std::nullopt;
			}
			++pos;
			while (pos < text.size() && identifier_char(static_cast<unsigned char>(text[pos]))) {
				++pos;
			}
			out.name = text.substr(name_start, pos - name_start);
			while (pos < text.size() && text[pos] == ' ') {
				++pos;
			}
			const size_t semi = text.rfind(';');
			if (pos >= text.size() || text[pos] != '=' || semi == std::string::npos || semi < pos) {
				return std::nullopt;
			}
			out.kind = SliceLine::Kind::Declaration;
			out.rhs = text.substr(pos + 1, semi - pos - 1);
			out.mask = 0xF;
			return out;
		}
	}
	if (!(std::isalpha(static_cast<unsigned char>(text[0])) != 0 || text[0] == '_')) {
		return std::nullopt;
	}
	size_t pos = 0;
	while (pos < text.size() && identifier_char(static_cast<unsigned char>(text[pos]))) {
		++pos;
	}
	out.name = text.substr(0, pos);
	if (pos < text.size() && text[pos] == '.') {
		++pos;
		const size_t sw_start = pos;
		while (pos < text.size() && (text[pos] == 'x' || text[pos] == 'y' || text[pos] == 'z' || text[pos] == 'w')) {
			++pos;
		}
		if (pos == sw_start) {
			return std::nullopt;
		}
		out.mask = swizzle_lanes(text.substr(sw_start, pos - sw_start));
		if (out.mask == 0) {
			return std::nullopt;
		}
	}
	while (pos < text.size() && text[pos] == ' ') {
		++pos;
	}
	const size_t semi = text.rfind(';');
	if (pos >= text.size() || text[pos] != '=' || semi == std::string::npos || semi < pos) {
		return std::nullopt;
	}
	out.kind = SliceLine::Kind::Assign;
	out.rhs = text.substr(pos + 1, semi - pos - 1);
	return out;
}

void add_stage_reads(const std::string &p_text, const std::set<std::string> &p_locals,
		std::map<std::string, uint8_t> &r_live) {
	size_t at = 0;
	while (at < p_text.size()) {
		const unsigned char c = static_cast<unsigned char>(p_text[at]);
		if (!(std::isalpha(c) != 0 || c == '_')) {
			++at;
			continue;
		}
		const size_t start = at++;
		while (at < p_text.size() && identifier_char(static_cast<unsigned char>(p_text[at]))) {
			++at;
		}
		const std::string token = p_text.substr(start, at - start);
		if (p_locals.count(token) == 0) {
			continue;
		}
		uint8_t mask = 0xF;
		if (at < p_text.size() && p_text[at] == '.') {
			size_t k = at + 1;
			const size_t sw_start = k;
			while (k < p_text.size() && (p_text[k] == 'x' || p_text[k] == 'y' || p_text[k] == 'z' || p_text[k] == 'w')) {
				++k;
			}
			const uint8_t lanes = swizzle_lanes(p_text.substr(sw_start, k - sw_start));
			if (lanes != 0) {
				mask = lanes;
				at = k;
			}
		}
		r_live[token] |= mask;
	}
}

std::set<std::string> identifier_tokens(const std::string &p_text) {
	std::set<std::string> out;
	size_t at = 0;
	while (at < p_text.size()) {
		const unsigned char c = static_cast<unsigned char>(p_text[at]);
		if (!(std::isalpha(c) != 0 || c == '_')) {
			++at;
			continue;
		}
		const size_t start = at++;
		while (at < p_text.size() && identifier_char(static_cast<unsigned char>(p_text[at]))) {
			++at;
		}
		out.insert(p_text.substr(start, at - start));
	}
	return out;
}

struct StageSlice {
	std::string code;
	std::set<std::string> tokens;
};

std::optional<StageSlice> slice_receiver_stage(
		const std::string &p_code, const std::map<std::string, uint8_t> &p_live, bool p_discard_side_effect) {
	std::vector<SliceLine> lines;
	std::set<std::string> locals;
	std::map<std::string, size_t> declaration_at;
	{
		size_t start = 0;
		while (start <= p_code.size()) {
			const size_t end = p_code.find('\n', start);
			const std::string raw = p_code.substr(start, end == std::string::npos ? std::string::npos : end - start);
			start = end == std::string::npos ? p_code.size() + 1 : end + 1;
			std::optional<SliceLine> line = parse_slice_line(raw);
			if (!line) {
				return std::nullopt;
			}
			if (line->kind == SliceLine::Kind::Other && !line->raw.empty() && line->raw.find("//") == std::string::npos) {
				return std::nullopt;
			}
			if (line->kind == SliceLine::Kind::Declaration) {
				locals.insert(line->name);
				declaration_at[line->name] = lines.size();
			}
			lines.push_back(std::move(*line));
			if (end == std::string::npos) {
				break;
			}
		}
	}
	std::map<std::string, uint8_t> live = p_live;
	for (size_t i = lines.size(); i-- > 0;) {
		SliceLine &line = lines[i];
		if (line.kind == SliceLine::Kind::Discard) {
			if (!p_discard_side_effect) {
				return std::nullopt;
			}
			line.keep = true;
			add_stage_reads(line.rhs, locals, live);
			continue;
		}
		if (line.kind == SliceLine::Kind::Assign && (live[line.name] & line.mask) != 0) {
			line.keep = true;
			live[line.name] &= uint8_t(~line.mask);
			add_stage_reads(line.rhs, locals, live);
		}
	}
	std::set<std::string> used;
	for (const auto &[name, lanes] : p_live) {
		(void)lanes;
		if (declaration_at.count(name) != 0) {
			used.insert(name);
		}
	}
	for (const SliceLine &line : lines) {
		if (line.kind == SliceLine::Kind::Declaration || line.kind == SliceLine::Kind::Other) {
			continue;
		}
		if (!line.keep) {
			continue;
		}
		for (const std::string &token : identifier_tokens(line.raw)) {
			if (locals.count(token) != 0) {
				used.insert(token);
			}
		}
	}
	bool changed = true;
	while (changed) {
		changed = false;
		for (const std::string &name : std::set<std::string>(used.begin(), used.end())) {
			const auto found = declaration_at.find(name);
			if (found == declaration_at.end()) {
				continue;
			}
			for (const std::string &token : identifier_tokens(lines[found->second].rhs)) {
				if (locals.count(token) != 0 && used.insert(token).second) {
					changed = true;
				}
			}
		}
	}
	StageSlice out;
	for (const SliceLine &line : lines) {
		bool emit = false;
		if (line.kind == SliceLine::Kind::Declaration) {
			emit = used.count(line.name) != 0;
		} else if (line.kind == SliceLine::Kind::Assign || line.kind == SliceLine::Kind::Discard) {
			emit = line.keep;
		}
		if (!emit) {
			continue;
		}
		out.code += line.raw;
		out.code += '\n';
		for (const std::string &token : identifier_tokens(line.raw)) {
			out.tokens.insert(token);
		}
	}
	return out;
}

std::string declared_receiver_name(const std::string &p_line) {
	size_t pos = p_line.find(' ');
	if (pos == std::string::npos) {
		return std::string();
	}
	while (pos < p_line.size() && p_line[pos] == ' ') {
		++pos;
	}
	while (pos < p_line.size() && identifier_char(static_cast<unsigned char>(p_line[pos]))) {
		++pos;
	}
	while (pos < p_line.size() && p_line[pos] == ' ') {
		++pos;
	}
	const size_t start = pos;
	while (pos < p_line.size() && identifier_char(static_cast<unsigned char>(p_line[pos]))) {
		++pos;
	}
	return p_line.substr(start, pos - start);
}

}

std::string placed_decal_combined_code(
		const std::string &p_decal_code, const std::string &p_receiver_code, bool p_receiver_glossed) {
	// SOURCE: notes R17-MT-decals D7 and its checker: the receiver material's gloss lanes are evaluated in the
	// placed-decal draw so modes 0/4/5/6/7/8 inherit the surface's smoothness and specular.
	const std::string decl_marker = "//BF3_DECAL_RECEIVER_DECLS\n";
	const std::string vertex_marker = "\t//BF3_DECAL_RECEIVER_VERTEX\n";
	const std::string fragment_begin = "//BF3_DECAL_RECEIVER_FRAGMENT_BEGIN\n";
	const std::string fragment_end = "//BF3_DECAL_RECEIVER_FRAGMENT_END\n";
	if (p_receiver_code.empty() || !p_receiver_glossed ||
			p_decal_code.find(decl_marker) == std::string::npos ||
			p_decal_code.find(vertex_marker) == std::string::npos ||
			p_decal_code.find(fragment_begin) == std::string::npos ||
			p_decal_code.find(fragment_end) == std::string::npos) {
		return p_decal_code;
	}
	const std::optional<std::string> receiver_vertex = function_body(p_receiver_code, "void vertex()");
	const std::optional<std::string> receiver_fragment = function_body(p_receiver_code, "void fragment()");
	if (!receiver_fragment) {
		return p_decal_code;
	}
	std::string cleaned_vertex;
	if (receiver_vertex) {
		const std::string &body = *receiver_vertex;
		size_t start = 0;
		while (start <= body.size()) {
			const size_t end = body.find('\n', start);
			const std::string line = body.substr(start, end == std::string::npos ? std::string::npos : end - start);
			start = end == std::string::npos ? body.size() + 1 : end + 1;
			if (line.find("bf3_radiosity_uv") != std::string::npos) {
				continue;
			}
			cleaned_vertex += line;
			cleaned_vertex += '\n';
		}
	}
	const std::string stripped = strip_cloud_lines(*receiver_fragment);
	std::string prefix;
	{
		size_t start = 0;
		while (start < stripped.size()) {
			const size_t end = stripped.find('\n', start);
			const std::string line = stripped.substr(start, end == std::string::npos ? std::string::npos : end - start);
			start = end == std::string::npos ? stripped.size() : end + 1;
			const size_t first = line.find_first_not_of(" \t");
			if (first != std::string::npos && line.compare(first, 8, "ALBEDO =") == 0) {
				break;
			}
			prefix += line;
			prefix += '\n';
		}
	}
	size_t receiver_albedo_uses = 0;
	for (size_t at = p_decal_code.find("decal_receiver_albedo"); at != std::string::npos;
			at = p_decal_code.find("decal_receiver_albedo", at + 1)) {
		++receiver_albedo_uses;
	}
	std::map<std::string, uint8_t> fragment_live{ { "o0", 8 }, { "o1", 8 } };
	if (receiver_albedo_uses > 1) {
		fragment_live["o1"] |= 7;
	}
	// WHY: the clipped receiver copy only needs its gloss lanes, so the receiver's dead fragment and vertex
	// statements, textures and varyings are folded out instead of paying for the whole material graph per decal.
	const std::optional<StageSlice> fragment_slice = slice_receiver_stage(prefix, fragment_live, true);
	StageSlice fragment_code;
	StageSlice vertex_code;
	bool sliced = false;
	if (fragment_slice) {
		std::map<std::string, uint8_t> vertex_live;
		for (const std::string &token : fragment_slice->tokens) {
			const bool varying = token.size() > 3 && token.rfind("vso", 0) == 0 &&
					std::isdigit(static_cast<unsigned char>(token[3])) != 0;
			if (varying) {
				vertex_live[token] |= 0xF;
			}
		}
		const std::optional<StageSlice> vertex_slice =
				slice_receiver_stage(cleaned_vertex, vertex_live, false);
		if (vertex_slice) {
			sliced = true;
			fragment_code = *fragment_slice;
			vertex_code = *vertex_slice;
		}
	}
	std::set<std::string> needed;
	if (sliced) {
		needed = fragment_code.tokens;
		needed.insert(vertex_code.tokens.begin(), vertex_code.tokens.end());
	} else {
		// WHY: an unparsable receiver statement still needs its gloss lanes folded in, so the full body runs
		// under the rcv_ prefix instead of falling back to the receiver-less gloss defaults.
		fragment_code.code = prefix;
		vertex_code.code = cleaned_vertex;
		needed = identifier_tokens(prefix);
		const std::set<std::string> vertex_tokens = identifier_tokens(cleaned_vertex);
		needed.insert(vertex_tokens.begin(), vertex_tokens.end());
	}
	std::string decls;
	{
		size_t start = 0;
		while (start < p_receiver_code.size()) {
			const size_t end = p_receiver_code.find('\n', start);
			const std::string line = p_receiver_code.substr(start, end == std::string::npos ? std::string::npos : end - start);
			start = end == std::string::npos ? p_receiver_code.size() : end + 1;
			const bool uniform = line.rfind("uniform ", 0) == 0;
			const bool varying = line.rfind("varying ", 0) == 0;
			if (!uniform && !varying) {
				if (line.rfind("void ", 0) == 0) {
					break;
				}
				continue;
			}
			if (line.find("bf3_") != std::string::npos) {
				continue;
			}
			if (uniform && (line.find("normal_tex") != std::string::npos ||
								   line.find("has_normal") != std::string::npos ||
								   line.find("normal_uv ") != std::string::npos ||
								   line.find("normal_scale") != std::string::npos ||
								   line.find("roughness_value") != std::string::npos ||
								   line.find("albedo_") != std::string::npos ||
								   line.find("specular_value") != std::string::npos ||
								   line.find("emission_value") != std::string::npos ||
								   line.find("glass_opacity") != std::string::npos ||
								   line.find("alpha_cut") != std::string::npos)) {
				continue;
			}
			const std::string name = declared_receiver_name(line);
			if (name.empty() || needed.count(name) == 0) {
				continue;
			}
			decls += rename_receiver_tokens(line) + '\n';
		}
	}
	decls += "varying vec4 rcv_fUV12;\n";
	std::string vertex_out;
	{
		std::string renamed =
				replace_tokens(rename_receiver_tokens(vertex_code.code), receiver_vertex_inputs());
		if (!renamed.empty() && renamed.back() != '\n') {
			renamed += '\n';
		}
		vertex_out = "\tvec3 rcv_VERTEX = VERTEX;\n\tvec3 rcv_NORMAL = NORMAL;\n\tvec3 rcv_TANGENT = CUSTOM3.xyz;\n"
					 "\tvec3 rcv_BINORMAL = cross(rcv_NORMAL, rcv_TANGENT) * (CUSTOM3.w < 0.0 ? -1.0 : 1.0);\n"
					 "\tvec2 rcv_UV = UV2;\n\tvec2 rcv_UV2 = CUSTOM0.xy;\n\tvec2 rcv_CUSTOM0 = CUSTOM2.xy;\n"
					 "\tvec2 rcv_CUSTOM1 = CUSTOM1.xy;\n\tvec4 rcv_COLOR = COLOR;\n"
					 "\trcv_fUV12 = vec4(rcv_UV2, rcv_CUSTOM0);\n" +
				renamed;
	}
	std::string fragment_out;
	{
		std::string renamed =
				replace_tokens(rename_receiver_tokens(fragment_code.code), receiver_fragment_inputs());
		if (!renamed.empty() && renamed.back() != '\n') {
			renamed += '\n';
		}
		fragment_out = fragment_begin + renamed +
				"\tfloat decal_receiver_smoothness = clamp(rcv_o0.w, 0.0, 1.0);\n"
				"\tfloat decal_receiver_specular = max(rcv_o1.w * rcv_o1.w, 0.0);\n"
				"\tvec3 decal_receiver_albedo = rcv_o1.xyz * rcv_o1.xyz;\n" +
				fragment_end;
	}
	std::string out = p_decal_code;
	out.replace(out.find(decl_marker), decl_marker.size(), decls);
	out.replace(out.find(vertex_marker), vertex_marker.size(), vertex_out);
	const size_t begin = out.find(fragment_begin);
	const size_t end = out.find(fragment_end, begin);
	if (begin == std::string::npos || end == std::string::npos) {
		return p_decal_code;
	}
	out.replace(begin, end + fragment_end.size() - begin, fragment_out);
	return out;
}

core::Result<TerrainMaterial> placed_decal_material(
		const SceneWaterShader &p_shader, const LookEnvState &p_look, uint8_t p_sorting_priority) {
	std::string refused;
	// STAND-IN: the first solution that translates stands for the one the engine picks. Settle: the solution choice
	// read.
	for (size_t i = 0; i < p_shader.solutions.size(); ++i) {
		const ShaderSolution &solution = p_shader.solutions[i];
		const DecalBlend blend = DecalBlend(solution.blend_mode);
		std::string why;
		// SOURCE: notes R17-MT-decals D7 and its checker: additive, multiplicative and the undefined mode 3 stay out.
		// Modes 0, 4, 5, 6, 7 and 8 translate as placed-decal blend modes.
		if (solution.blend_mode == 1 || solution.blend_mode == 2 || solution.blend_mode == 3 ||
				solution.blend_mode > 8) {
			why = "blend mode " + std::to_string(solution.blend_mode);
		} else {
			SolutionBinding binding;
			binding.target = ProgramTarget::DeferredDecal;
			// STAND-IN: the terrain decals' pull toward the camera stands for the Decal depth-bias group's values.
			// Settle: ShaderDepthBiasGroup Decal's values read (notes R17-MT-decals D8).
			binding.view_pull = kTerrainDecalViewPull;
			// INFERRED: a higher SortingPriority draws later, on top. Settle: notes R17-MT-decals D8 (a guess there).
			binding.render_priority = int32_t(p_sorting_priority);
			// SOURCE: notes R17-MT-decals D7 and its checker: DecalLerpDiffuse and DecalLerpDiffuseNoSpec leave the
			// normal target alone.
			binding.decal_writes_normal = blend != DecalBlend::LerpDiffuse && blend != DecalBlend::LerpDiffuseNoSpec;
			binding.decal_surface_light = true;
			binding.decal_blend_mode = solution.blend_mode;
			binding.shader_defaults = true;
			core::Result<TerrainMaterial> m = terrain_solution_material(p_shader, solution, p_look, binding);
			if (m) {
				m->decal_blend = solution.blend_mode;
				return m;
			}
			why = m.error().message;
		}
		refused += (refused.empty() ? "" : "; ") + std::string("solution ") + std::to_string(i) + ": " + why;
	}
	return core::make_error(refused.empty() ? std::string("no solution") : refused);
}

void plan_placed_decals(const core::EbxResolver &p_db, const core::level::World &p_world,
		const core::LevelMount &p_mount, const ShaderLookup &p_shaders, const LookEnvState &p_look,
		const std::function<int32_t(const std::string &)> &p_texture, LevelScenePlan &r_plan) {
	PlacedDecalPlan &out = r_plan.placed_decals;
	out = PlacedDecalPlan{};
	core::Result<std::vector<PlacedDecal>> decals = read_placed_decals(p_db, p_world);
	if (!decals) {
		r_plan.failures.emplace_back("placed decals", decals.error().message);
		return;
	}
	out.decals = std::move(*decals);
	hit_decal_instances(r_plan, out.decals);
	std::map<std::string, int32_t> shader_of;
	std::map<std::pair<std::string, uint8_t>, int32_t> material_of;
	std::map<std::string, bool> srgb;
	for (PlacedDecal &d : out.decals) {
		++out.stats.placed;
		out.stats.projected += d.projected ? 1 : 0;
		// INFERRED: Enabled false does not hide a placed decal; the checker found no read of it in the decal code.
		// Settle: whether the 11 disabled MP decals draw (notes R17-MT-decals checker D1).
		out.stats.disabled += d.enabled ? 0 : 1;
		out.stats.without_hit += d.projected && d.instances.empty() ? 1 : 0;
		out.stats.hits += d.instances.size();
		auto shader = shader_of.find(d.shader);
		if (shader == shader_of.end()) {
			const SurfaceShader *s = p_shaders.by_name(d.shader);
			int32_t index = -1;
			if (s == nullptr) {
				out.refused.emplace_back(d.shader, "not in the shader database");
			} else {
				SceneWaterShader planned;
				planned.shader = d.shader;
				planned.solutions = s->solutions;
				for (const ShaderSolution &solution : s->solutions) {
					if (solution.pixel_constants == nullptr) {
						continue;
					}
					for (const auto &[slot, texture] : solution.pixel_constants->textures) {
						const bool known = std::any_of(planned.textures.begin(), planned.textures.end(),
								[&](const SceneTerrainTexture &t) { return t.slot == slot; });
						if (!known) {
							planned.textures.push_back(
									plan_terrain_texture(p_mount, slot, texture, p_texture, srgb, r_plan.failures));
						}
					}
				}
				index = int32_t(out.shaders.size());
				out.shaders.push_back(std::move(planned));
			}
			shader = shader_of.emplace(d.shader, index).first;
		}
		if (shader->second < 0) {
			++out.stats.refused_decals;
			continue;
		}
		const auto key = std::make_pair(d.shader, d.sorting_priority);
		auto material = material_of.find(key);
		if (material == material_of.end()) {
			++out.stats.shaders;
			core::Result<TerrainMaterial> m =
					placed_decal_material(out.shaders[size_t(shader->second)], p_look, d.sorting_priority);
			int32_t index = -1;
			if (m) {
				index = int32_t(out.materials.size());
				out.materials.push_back(std::move(*m));
				++out.stats.drawn_shaders;
			} else {
				out.refused.emplace_back(d.shader, m.error().message);
			}
			material = material_of.emplace(key, index).first;
		}
		d.material = material->second;
		out.stats.refused_decals += d.material < 0 ? 1 : 0;
	}
}

}
