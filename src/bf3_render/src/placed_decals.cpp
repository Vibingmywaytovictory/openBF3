#include "bf3/render/placed_decals.h"

#include "bf3/core/level/world.h"
#include "bf3/core/util/text.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/roads.h"
#include "bf3/render/shader_database.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace bf3::render {

namespace {

using core::EbxInstance;
using core::EbxValue;
using core::Vec3;
using core::level::LevelTransform;
using core::level::ObjectKind;

float dot3(const Vec3 &p_a, const Vec3 &p_b) {
	return p_a[0] * p_b[0] + p_a[1] * p_b[1] + p_a[2] * p_b[2];
}

Vec3 sub3(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a[0] - p_b[0], p_a[1] - p_b[1], p_a[2] - p_b[2] };
}

Vec3 cross3(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a[1] * p_b[2] - p_a[2] * p_b[1], p_a[2] * p_b[0] - p_a[0] * p_b[2], p_a[0] * p_b[1] - p_a[1] * p_b[0] };
}

Vec3 normalized3(const Vec3 &p_v, const Vec3 &p_fallback) {
	const float len = std::sqrt(dot3(p_v, p_v));
	return len > 1e-12f && std::isfinite(len) ? Vec3{ p_v[0] / len, p_v[1] / len, p_v[2] / len } : p_fallback;
}

std::optional<float> struct_f32(const core::EbxStruct &p_s, std::string_view p_field) {
	const std::optional<EbxValue> v = p_s.get(p_field);
	return v ? v->as_f32() : std::nullopt;
}

std::optional<bool> struct_bool(const core::EbxStruct &p_s, std::string_view p_field) {
	const std::optional<EbxValue> v = p_s.get(p_field);
	return v ? v->as_bool() : std::nullopt;
}

struct DecalFrame {
	std::array<Vec3, 3> inverse{};
	Vec3 origin{};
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
	f.origin = p_t.trans;
	const float det = dot3(f.right, cross3(f.up, f.forward));
	if (!(std::fabs(det) > 1e-12f) || !std::isfinite(det)) {
		return f;
	}
	const Vec3 a = cross3(f.up, f.forward), b = cross3(f.forward, f.right), c = cross3(f.right, f.up);
	f.inverse = { Vec3{ a[0] / det, a[1] / det, a[2] / det }, Vec3{ b[0] / det, b[1] / det, b[2] / det },
		Vec3{ c[0] / det, c[1] / det, c[2] / det } };
	f.ok = true;
	return f;
}

Vec3 to_box(const DecalFrame &p_f, const Vec3 &p_world) {
	const Vec3 d = sub3(p_world, p_f.origin);
	return { dot3(p_f.inverse[0], d), dot3(p_f.inverse[1], d), dot3(p_f.inverse[2], d) };
}

struct ClipVertex {
	Vec3 world{};
	Vec3 box{};
	Vec3 normal{};
	std::array<float, 2> radiosity{};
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
				p = { dot3(m[0], p), dot3(m[1], p), dot3(m[2], p) };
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
	const Vec3 up_dir = normalized3(frame.up, { 0.0f, 1.0f, 0.0f });
	const Vec3 right_dir = normalized3(frame.right, { 1.0f, 0.0f, 0.0f });
	const Vec3 forward_dir = normalized3(frame.forward, { 0.0f, 0.0f, 1.0f });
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
		std::vector<std::optional<ClipVertex>> moved(vc);
		const auto vertex = [&](int32_t p_index) -> const ClipVertex & {
			std::optional<ClipVertex> &v = moved[size_t(p_index)];
			if (!v) {
				ClipVertex c;
				const size_t i = size_t(p_index);
				c.world = p_instance.transform_point(
						{ surface.positions[i * 3], surface.positions[i * 3 + 1], surface.positions[i * 3 + 2] });
				c.box = to_box(frame, c.world);
				if (normals) {
					c.normal = normalized3(p_instance.rotate({ surface.normals[i * 3], surface.normals[i * 3 + 1],
												   surface.normals[i * 3 + 2] }),
							up_dir);
				}
				if (radiosity) {
					c.radiosity = { surface.uv_radiosity[i * 2], surface.uv_radiosity[i * 2 + 1] };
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
			Vec3 face = cross3(sub3(b.world, a.world), sub3(c.world, a.world));
			if (mirrored) {
				face = { -face[0], -face[1], -face[2] };
			}
			const Vec3 face_n = normalized3(face, up_dir);
			if (normals) {
				const Vec3 avg{ a.normal[0] + b.normal[0] + c.normal[0], a.normal[1] + b.normal[1] + c.normal[1],
					a.normal[2] + b.normal[2] + c.normal[2] };
				if (dot3(avg, face_n) < 0.0f) {
					face = { -face[0], -face[1], -face[2] };
				}
			}
			if (dot3(normalized3(face, up_dir), up_dir) <= 0.0f) {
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
			const int32_t base = int32_t(r_out.vertex_count());
			for (const ClipVertex &v : poly) {
				const Vec3 n = normals ? normalized3(v.normal, normalized3(face, up_dir)) : normalized3(face, up_dir);
				const Vec3 tangent = normalized3(sub3(right_dir,
														 Vec3{ n[0] * dot3(n, right_dir), n[1] * dot3(n, right_dir),
																 n[2] * dot3(n, right_dir) }),
						right_dir);
				const float sign = dot3(cross3(n, tangent), forward_dir) >= 0.0f ? 1.0f : -1.0f;
				r_out.positions.insert(r_out.positions.end(), { v.world[0], v.world[1], v.world[2] });
				r_out.normals.insert(r_out.normals.end(), { n[0], n[1], n[2] });
				r_out.tangents.insert(r_out.tangents.end(), { tangent[0], tangent[1], tangent[2], sign });
				const std::array<float, 2> uv =
						decal_atlas_uv(p_decal.tile, 0.5f * (v.box[0] + 1.0f), 0.5f * (v.box[2] + 1.0f));
				r_out.uv0.insert(r_out.uv0.end(), { uv[0], uv[1] });
				r_out.uv_radiosity.insert(r_out.uv_radiosity.end(), { v.radiosity[0], v.radiosity[1] });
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

core::Result<TerrainMaterial> placed_decal_material(
		const SceneWaterShader &p_shader, const LookEnvState &p_look, uint8_t p_sorting_priority) {
	std::string refused;
	// STAND-IN: the first solution that translates stands for the one the engine picks. Settle: the solution choice
	// read.
	for (size_t i = 0; i < p_shader.solutions.size(); ++i) {
		const ShaderSolution &solution = p_shader.solutions[i];
		const DecalBlend blend = DecalBlend(solution.blend_mode);
		std::string why;
		// SOURCE: notes R17-MT-decals D7 and its checker: these modes keep the albedo target or multiply it, which a
		// forward draw over the lit surface cannot express.
		if (blend == DecalBlend::Additive || blend == DecalBlend::Multiply || blend == DecalBlend::LerpNormal ||
				blend == DecalBlend::LerpNormalMultiplyDiffuse || solution.blend_mode > 8 || solution.blend_mode == 3) {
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
			binding.shader_defaults = true;
			core::Result<TerrainMaterial> m = terrain_solution_material(p_shader, solution, p_look, binding);
			if (m) {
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
