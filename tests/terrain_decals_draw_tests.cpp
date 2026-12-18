#include "bf3/core/level/census.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/world.h"
#include "bf3/core/res/terrain_decals.h"
#include "bf3/core/res/terrain_mask_field.h"
#include "bf3/core/util/text.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/placed_decals.h"
#include "bf3/render/roads.h"
#include "bf3/render/shader_translate.h"
#include "bf3/render/surface_light.h"
#include "bf3/render/terrain_page.h"
#include "bf3/render/terrain_program.h"
#include "dxbc_test_support.h"
#include "terrain_test_support.h"
#include "test_support.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace bf3;
using namespace bf3::core;

namespace {

struct DrawnDecals {
	std::vector<std::array<float, 6>> triangles;
	std::map<std::pair<int32_t, int32_t>, std::vector<uint32_t>> cells;

	static constexpr float kCell = 16.0f;

	void add(const render::PreparedSurface &p_surface) {
		for (size_t i = 0; i + 2 < p_surface.indices.size(); i += 3) {
			std::array<float, 6> t{};
			for (size_t k = 0; k < 3; ++k) {
				const size_t v = size_t(p_surface.indices[i + k]) * 3;
				t[k * 2] = p_surface.positions[v];
				t[k * 2 + 1] = p_surface.positions[v + 2];
			}
			const float lo_x = std::min({ t[0], t[2], t[4] }), hi_x = std::max({ t[0], t[2], t[4] });
			const float lo_z = std::min({ t[1], t[3], t[5] }), hi_z = std::max({ t[1], t[3], t[5] });
			for (int32_t cz = int32_t(std::floor(lo_z / kCell)); cz <= int32_t(std::floor(hi_z / kCell)); ++cz) {
				for (int32_t cx = int32_t(std::floor(lo_x / kCell)); cx <= int32_t(std::floor(hi_x / kCell)); ++cx) {
					cells[{ cx, cz }].push_back(uint32_t(triangles.size()));
				}
			}
			triangles.push_back(t);
		}
	}

	bool covers(float p_x, float p_z) const {
		const auto found = cells.find({ int32_t(std::floor(p_x / kCell)), int32_t(std::floor(p_z / kCell)) });
		if (found == cells.end()) {
			return false;
		}
		for (const uint32_t index : found->second) {
			const std::array<float, 6> &t = triangles[index];
			const auto side = [&](size_t p_a, size_t p_b) {
				return double(t[p_b * 2] - t[p_a * 2]) * double(p_z - t[p_a * 2 + 1]) -
						double(t[p_b * 2 + 1] - t[p_a * 2 + 1]) * double(p_x - t[p_a * 2]);
			};
			const double a = side(0, 1), b = side(1, 2), c = side(2, 0);
			const double slack = 1e-3;
			if ((a >= -slack && b >= -slack && c >= -slack) || (a <= slack && b <= slack && c <= slack)) {
				return true;
			}
		}
		return false;
	}
};

struct DecalCounts {
	size_t shapes = 0;
	size_t shapes_without_length = 0;
	uint32_t records = 0;
	uint32_t shaders = 0;
	std::vector<std::string> refused;
	std::string asphalt;
	std::vector<uint8_t> layers_under_asphalt;
	uint32_t asphalt_records = 0;
	uint32_t water_records = 0;
	size_t water_shapes = 0;
	size_t surface_shapes = 0;
	uint32_t surface_records = 0;
	size_t without_shader = 0;
	size_t shaderless_under_decal = 0;
	size_t shaderless_under_water = 0;
};

constexpr double kRoadLayerMargin = 64.0;

struct RasterContrast {
	size_t pairs = 0;
	double colour_across = 0.0;
	double colour_sides = 0.0;
	std::vector<double> mask_road;
	std::vector<double> mask_sides;
};

RasterContrast road_raster_contrast(
		const level::LoadedLevel &p_level, const render::SceneTerrainPlan &p_terrain, const std::string &p_shader) {
	RasterContrast out;
	auto res = p_level.mount().read_res(render::terrain_decals_name(p_terrain.asset));
	REQUIRE(res.ok());
	res::TerrainDecals decals;
	REQUIRE(res::TerrainDecals::parse(res->second, decals).ok());
	test::LoadedTerrainTree tree;
	REQUIRE(test::load_terrain_tree(p_level.mount(), p_terrain.asset, tree));
	REQUIRE(tree.tree.colour.has_value());
	test::TerrainChunks chunks(p_level.mount());
	const res::TerrainChunkFetch fetch = chunks.fetch();
	res::TerrainMaskField masks;
	REQUIRE(res::TerrainMaskField::build(tree.tree, fetch, masks).ok());
	const res::TerrainColourTree &colour = *tree.tree.colour;
	const uint8_t depth = colour.max_level();
	const float texel = (colour.bounds[2] - colour.bounds[0]) / float(uint32_t(1) << depth) /
			float(colour.texels_per_side - res::kTerrainColourBorder);
	const auto luma = [&](const std::array<float, 2> &p_at) {
		res::TerrainRegion region;
		region.origin = p_at;
		region.texel = texel;
		region.width = 1;
		region.height = 1;
		std::vector<uint8_t> rgba;
		REQUIRE(tree.tree.colour_grid(region, depth, fetch, rgba).ok());
		REQUIRE(rgba.size() == 4);
		return (0.299 * rgba[0] + 0.587 * rgba[1] + 0.114 * rgba[2]) / 255.0;
	};
	const level::LevelTransform &t = p_terrain.transform;
	const auto local = [&](const Vec3 &p_at) {
		return std::array<float, 2>{ (p_at[0] - t.trans[0]) / t.scale, (p_at[2] - t.trans[2]) / t.scale };
	};
	out.mask_road.assign(masks.layers(), 0.0);
	out.mask_sides.assign(masks.layers(), 0.0);
	const res::TerrainDecalSet &set = decals.planar;
	for (const res::TerrainDecalRecord &r : set.records) {
		if (to_lower_ascii(r.shader) != p_shader) {
			continue;
		}
		for (uint32_t a = r.first_vertex; a < r.end_vertex; ++a) {
			for (uint32_t b = r.first_vertex; b < r.end_vertex; ++b) {
				const res::TerrainDecalVertex &left = set.vertices[a], &right = set.vertices[b];
				if (!(left.uv[0] == 0.0f && right.uv[0] == 1.0f && left.uv[1] == right.uv[1])) {
					continue;
				}
				const std::array<float, 2> l = local(left.position), q = local(right.position);
				const std::array<float, 2> on{ (l[0] + q[0]) * 0.5f, (l[1] + q[1]) * 0.5f };
				const std::array<float, 2> beyond_left{ 2.0f * l[0] - q[0], 2.0f * l[1] - q[1] };
				const std::array<float, 2> beyond_right{ 2.0f * q[0] - l[0], 2.0f * q[1] - l[1] };
				const double c_on = luma(on), c_left = luma(beyond_left), c_right = luma(beyond_right);
				out.colour_across += std::fabs(c_on - (c_left + c_right) * 0.5);
				out.colour_sides += std::fabs(c_left - c_right);
				for (uint8_t layer = 0; layer < masks.layers(); ++layer) {
					out.mask_road[layer] += masks.coverage(layer, on[0], on[1]);
					out.mask_sides[layer] += (masks.coverage(layer, beyond_left[0], beyond_left[1]) +
													 masks.coverage(layer, beyond_right[0], beyond_right[1])) *
							0.5;
				}
				++out.pairs;
			}
		}
	}
	REQUIRE(out.pairs > 0);
	out.colour_across /= double(out.pairs);
	out.colour_sides /= double(out.pairs);
	for (size_t layer = 0; layer < out.mask_road.size(); ++layer) {
		out.mask_road[layer] /= double(out.pairs);
		out.mask_sides[layer] /= double(out.pairs);
	}
	return out;
}

void check_terrain_decals(const char *p_level, const char *p_mode, const DecalCounts &p_data) {
	test::Mounted *m = test::shared_mount_or_skip();
	if (m == nullptr) {
		return;
	}
	Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(m->install, p_level, p_mode);
	REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
	const level::LoadedLevel &lvl = **loaded;
	Result<std::unique_ptr<level::World>> world = level::World::traverse(lvl);
	REQUIRE(world.ok());
	Result<level::MeshCensus> census = level::mesh_census(lvl, **world);
	REQUIRE(census.ok());
	Result<render::LevelScenePlan> plan = render::plan_level_scene(lvl, **world, *census);
	REQUIRE_MESSAGE(plan.ok(), (plan.ok() ? std::string() : plan.error().message));
	REQUIRE(plan->terrains.size() == 1);
	Result<render::PreparedTerrain> terrain = render::prepare_scene_terrain(lvl.mount(), *plan, 0);
	REQUIRE_MESSAGE(terrain.ok(), (terrain.ok() ? std::string() : terrain.error().message));
	REQUIRE(terrain->look.has_value());

	DrawnDecals drawn, water, surface;
	size_t decal_surfaces = 0, water_surfaces = 0, surface_surfaces = 0;
	for (const render::PreparedSurface &s : terrain->mesh.surfaces) {
		const bool is_surface =
				std::any_of(plan->terrains[0].surface_decals.begin(), plan->terrains[0].surface_decals.end(),
						[&](const render::SceneWaterShader &w) { return w.shader == s.material_name; });
		if (is_surface) {
			surface.add(s);
			REQUIRE(s.material_index < terrain->look->materials.size());
			const std::string &code = terrain->look->materials[s.material_index].code;
			CHECK(code.find("ALBEDO = decal_colour * decal_colour;") != std::string::npos);
			CHECK(code.find("NORMAL = normalize((VIEW_MATRIX * vec4(o0.xyz") != std::string::npos);
			CHECK(code.find("skip_vertex_transform") != std::string::npos);
			CHECK(code.find("VERTEX = (MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz * " +
						  std::to_string(1.0f - render::kTerrainDecalViewPull)) != std::string::npos);
			++surface_surfaces;
			continue;
		}
		const bool is_water = std::any_of(plan->terrains[0].water.begin(), plan->terrains[0].water.end(),
				[&](const render::SceneWaterShader &w) { return w.shader == s.material_name; });
		if (is_water) {
			water.add(s);
			++water_surfaces;
			REQUIRE(s.material_index < terrain->look->materials.size());
			const std::string &code = terrain->look->materials[s.material_index].code;
			CHECK(code.find("blend_premul_alpha") != std::string::npos);
			CHECK(code.find("samplerCube bf3_sky_envmap") != std::string::npos);
		} else if (s.material_name != "terrain") {
			drawn.add(s);
			++decal_surfaces;
			REQUIRE(s.material_index < terrain->look->materials.size());
			CHECK(terrain->look->materials[s.material_index].render_priority < 0);
		}
	}
	const EbxPartition *partition = lvl.db().partition_by_name(render::terrain_decals_name(plan->terrains[0].asset));
	REQUIRE(partition != nullptr);
	size_t shapes = 0, shapes_drawn = 0, shapes_without_length = 0, shapes_refused = 0, points = 0, points_drawn = 0;
	size_t surface_shapes = 0, surface_shapes_drawn = 0, without_shader = 0, without_shader_recorded = 0;
	size_t without_shader_under_water = 0;
	for (const char *type : { "RoadData", "TerrainQuadDecalData" }) {
		for (const EbxInstance &shape : partition->instances_of(type)) {
			const std::optional<EbxInstance> shader2d = lvl.db().follow(shape.data(), "Shader2d");
			if (!shader2d) {
				const bool has_surface = lvl.db().follow(shape.data(), "Shader3d").has_value();
				const std::optional<EbxValue> list = shape.get("Points");
				const OptionalEbxArray array = list ? list->as_array() : OptionalEbxArray();
				REQUIRE(bool(array));
				std::vector<Vec3> at;
				for (const EbxValue &v : *array) {
					const std::optional<EbxStruct> st = v.as_struct();
					const std::optional<Vec3> p = st ? st->vec3() : std::nullopt;
					REQUIRE(p.has_value());
					at.push_back(*p);
				}
				if (has_surface) {
					++surface_shapes;
					size_t covered = 0;
					for (const Vec3 &p : at) {
						covered += surface.covers(p.x, p.z) ? 1 : 0;
					}
					surface_shapes_drawn += covered == at.size() ? 1 : 0;
				} else {
					++without_shader;
					size_t under_decal = 0, under_water = 0;
					float lowest = INFINITY, highest = -INFINITY;
					for (const Vec3 &p : at) {
						under_decal += drawn.covers(p.x, p.z) || surface.covers(p.x, p.z) ? 1 : 0;
						under_water += water.covers(p.x, p.z) ? 1 : 0;
						lowest = std::min(lowest, p.y);
						highest = std::max(highest, p.y);
					}
					without_shader_recorded += under_decal;
					without_shader_under_water += under_water;
					std::printf("%s %s: %s %s has neither Shader2d nor Shader3d; of its %zu points at y %.2f..%.2f, "
								"%zu lie "
								"under a drawn decal and %zu under the drawn water\n",
							p_level, p_mode, type, shape.guid().to_string().c_str(), at.size(), double(lowest),
							double(highest), under_decal, under_water);
				}
				continue;
			}
			const std::optional<std::string_view> shader_name = lvl.db().name_of(shader2d->partition().guid());
			REQUIRE(shader_name.has_value());
			const std::optional<EbxValue> list = shape.get("Points");
			const OptionalEbxArray array = list ? list->as_array() : OptionalEbxArray();
			REQUIRE(bool(array));
			std::vector<Vec3> at;
			for (const EbxValue &v : *array) {
				const std::optional<EbxStruct> s = v.as_struct();
				const std::optional<Vec3> p = s ? s->vec3() : std::nullopt;
				REQUIRE(p.has_value());
				at.push_back(*p);
			}
			double length = 0.0;
			for (size_t i = 1; i < at.size(); ++i) {
				length += std::hypot(double(at[i].x - at[i - 1].x), double(at[i].z - at[i - 1].z));
			}
			++shapes;
			if (!(length > 0.0)) {
				++shapes_without_length;
				continue;
			}
			if (std::find(p_data.refused.begin(), p_data.refused.end(), to_lower_ascii(*shader_name)) !=
					p_data.refused.end()) {
				++shapes_refused;
				continue;
			}
			if (std::string_view(type) == "TerrainQuadDecalData") {
				Vec3 centre{};
				for (const Vec3 &p : at) {
					centre = { centre.x + p.x / float(at.size()), 0.0f, centre.z + p.z / float(at.size()) };
				}
				at = { centre };
			} else if (at.size() > 2) {
				at.erase(at.begin());
				at.pop_back();
			}
			size_t covered = 0;
			for (const Vec3 &p : at) {
				covered += drawn.covers(p.x, p.z) ? 1 : 0;
			}
			points += at.size();
			points_drawn += covered;
			shapes_drawn += covered * 2 >= at.size() && covered > 0 ? 1 : 0;
		}
	}
	if (!p_data.asphalt.empty()) {
		const RasterContrast contrast = road_raster_contrast(lvl, plan->terrains[0], p_data.asphalt);
		std::printf(
				"%s %s: %zu %s cross sections; colour raster luma, road centre against the mean a road width beyond "
				"both edges %.4f, one side against the other %.4f; mask coverage on the road and beyond it, by layer:",
				p_level, p_mode, contrast.pairs, p_data.asphalt.c_str(), contrast.colour_across, contrast.colour_sides);
		std::vector<uint8_t> under;
		for (size_t layer = 0; layer < contrast.mask_road.size(); ++layer) {
			std::printf(" %zu %.3f/%.3f", layer, contrast.mask_road[layer], contrast.mask_sides[layer]);
			if (contrast.mask_road[layer] - contrast.mask_sides[layer] > kRoadLayerMargin) {
				under.push_back(uint8_t(layer));
			}
		}
		CHECK(contrast.colour_across < contrast.colour_sides);
		CHECK(under == p_data.layers_under_asphalt);
		std::printf("\n");
	}
	size_t water_shapes = 0, water_shapes_drawn = 0;
	for (const char *type : { "RiverData", "LakeData" }) {
		for (const EbxInstance &shape : partition->instances_of(type)) {
			const std::optional<EbxValue> list = shape.get("Points");
			const OptionalEbxArray array = list ? list->as_array() : OptionalEbxArray();
			REQUIRE(bool(array));
			std::vector<Vec3> at;
			for (const EbxValue &v : *array) {
				const std::optional<EbxStruct> st = v.as_struct();
				const std::optional<Vec3> p = st ? st->vec3() : std::nullopt;
				REQUIRE(p.has_value());
				at.push_back(*p);
			}
			if (std::string_view(type) == "RiverData" && at.size() > 2) {
				at.erase(at.begin());
				at.pop_back();
			} else if (std::string_view(type) == "LakeData" && at.size() > 2) {
				std::vector<Vec3> outline = at;
				at.clear();
				float lo_x = INFINITY, lo_z = INFINITY, hi_x = -INFINITY, hi_z = -INFINITY;
				for (const Vec3 &p : outline) {
					lo_x = std::min(lo_x, p.x), hi_x = std::max(hi_x, p.x);
					lo_z = std::min(lo_z, p.z), hi_z = std::max(hi_z, p.z);
				}
				constexpr int kLakeSamples = 32;
				for (int iz = 0; iz < kLakeSamples; ++iz) {
					for (int ix = 0; ix < kLakeSamples; ++ix) {
						const float x = lo_x + (hi_x - lo_x) * (float(ix) + 0.5f) / float(kLakeSamples);
						const float z = lo_z + (hi_z - lo_z) * (float(iz) + 0.5f) / float(kLakeSamples);
						bool inside = false;
						for (size_t i = 0, j = outline.size() - 1; i < outline.size(); j = i++) {
							const Vec3 &a = outline[i], &b = outline[j];
							if ((a.z > z) != (b.z > z) && x < (b.x - a.x) * (z - a.z) / (b.z - a.z) + a.x) {
								inside = !inside;
							}
						}
						if (inside) {
							at.push_back(Vec3{ x, 0.0f, z });
						}
					}
				}
			}
			size_t covered = 0;
			for (const Vec3 &p : at) {
				covered += water.covers(p.x, p.z) ? 1 : 0;
			}
			std::printf("%s %s: %s with %zu points (a lake's are a grid inside its outline), %zu under a drawn water "
						"triangle\n",
					p_level, p_mode, type, at.size(), covered);
			++water_shapes;
			water_shapes_drawn += covered * 2 >= at.size() && covered > 0 ? 1 : 0;
		}
	}
	const render::TerrainWaterStats &ws = terrain->water;
	std::printf("%s %s: water records %u of %u, shaders %u of %u, %zu surfaces, %llu triangles; %zu of %zu river and "
				"lake shapes under drawn water\n",
			p_level, p_mode, ws.drawn_records, ws.records, ws.drawn_shaders, ws.shaders, water_surfaces,
			(unsigned long long)ws.triangles, water_shapes_drawn, water_shapes);
	for (const auto &[shader, why] : ws.undrawn) {
		std::printf("  water not drawn: %s: %s\n", shader.c_str(), why.c_str());
	}
	CHECK(ws.records == p_data.water_records);
	CHECK(ws.drawn_records == ws.records);
	CHECK(ws.drawn_shaders == ws.shaders);
	CHECK(ws.undrawn.empty());
	CHECK(water_surfaces == ws.surfaces);
	CHECK(water_shapes == p_data.water_shapes);
	CHECK(water_shapes_drawn == water_shapes);
	const render::TerrainDecalStats &stats = terrain->decals;
	std::printf("%s %s: %zu of %zu road and decal shapes drawn, %zu more have no length (%zu of %zu control points "
				"under a drawn triangle); records "
				"%u of %u, shaders %u of %u, %zu surfaces, %llu triangles from %llu, area %.0f of %.0f m2\n",
			p_level, p_mode, shapes_drawn, shapes - shapes_without_length, shapes_without_length, points_drawn, points,
			stats.drawn_records, stats.records, stats.drawn_shaders, stats.shaders, decal_surfaces,
			(unsigned long long)stats.drawn_triangles, (unsigned long long)stats.data_triangles, stats.drawn_area,
			stats.data_area);
	for (const auto &[shader, why] : stats.undrawn) {
		std::printf("  not drawn: %s: %s\n", shader.c_str(), why.c_str());
	}
	CHECK(shapes == p_data.shapes);
	CHECK(shapes_without_length == p_data.shapes_without_length);
	CHECK((shapes_refused > 0) == !p_data.refused.empty());
	CHECK(shapes_drawn == shapes - shapes_without_length - shapes_refused);
	CHECK(stats.drawn_records + stats.refused_records == stats.records);
	CHECK(stats.drawn_area + stats.refused_area == doctest::Approx(stats.data_area).epsilon(0.001));
	CHECK(stats.records == p_data.records);
	CHECK(stats.shaders == p_data.shaders);
	CHECK(stats.drawn_shaders + p_data.refused.size() == stats.shaders);
	std::vector<std::string> undrawn;
	for (const auto &[shader, why] : stats.undrawn) {
		undrawn.push_back(shader);
	}
	CHECK(undrawn == p_data.refused);
	if (!p_data.asphalt.empty()) {
		const auto asphalt = stats.shader_records.find(p_data.asphalt);
		REQUIRE(asphalt != stats.shader_records.end());
		std::printf("%s %s: %s records %u of %u drawn\n", p_level, p_mode, p_data.asphalt.c_str(), asphalt->second[1],
				asphalt->second[0]);
		CHECK(asphalt->second[0] == p_data.asphalt_records);
		CHECK(asphalt->second[1] == p_data.asphalt_records);
		for (const render::PreparedSurface &s : terrain->mesh.surfaces) {
			if (s.material_name == p_data.asphalt) {
				const std::string &code = terrain->look->materials[s.material_index].code;
				const auto hints = [&](const char *p_texture) {
					const size_t at = code.find(std::string("uniform sampler2D ") + p_texture + " : ");
					return at == std::string::npos ? std::string() : code.substr(at, code.find('\n', at) - at);
				};
				CHECK(hints("t1").ends_with("repeat_disable;"));
				CHECK(hints("t2").ends_with("repeat_disable;"));
				CHECK(hints("t3").ends_with("repeat_enable;"));
				CHECK(code.find("? textureGrad(t2, vec2(") != std::string::npos);
				CHECK(code.find(" : vec4(0.0, 0.0, 0.0, 0.0))") != std::string::npos);
				CHECK(code.find("textureGrad(t1, vec2((1.0 - abs(mod(") != std::string::npos);
				CHECK(code.find("texture(t3, ") != std::string::npos);
			}
		}
	}
	CHECK(decal_surfaces == stats.surfaces);
	const render::TerrainSurfaceDecalStats &ss = terrain->surface_decals;
	std::printf("%s %s: surface (Shader3d) decals of the shapes without a Shader2d: %zu shapes, %zu with every corner "
				"under a drawn triangle; records %u of %u, shaders %u of %u, %zu surfaces, %llu triangles\n",
			p_level, p_mode, surface_shapes, surface_shapes_drawn, ss.drawn_records, ss.records, ss.drawn_shaders,
			ss.shaders, surface_surfaces, (unsigned long long)ss.triangles);
	for (const auto &[shader, why] : ss.undrawn) {
		std::printf("  surface decal not drawn: %s: %s\n", shader.c_str(), why.c_str());
	}
	size_t surface_codes = 0, surface_lit = 0, surface_target3 = 0;
	for (const render::TerrainMaterial &m : terrain->look->materials) {
		// SOURCE: notes R17-EN-skyvis L3: no lit terrain, road or decal draw scales its reflection by its ambient.
		CHECK((!render::uses_light_pass(m.code) || m.code.find(render::kLightPassRenderMode) != std::string::npos));
		if (m.code.find("vec3 decal_colour = o1.xyz / decal_cover;") == std::string::npos) {
			continue;
		}
		++surface_codes;
		surface_lit +=
				render::uses_light_pass(m.code) && m.code.find("bf3_specular = max(0.0, 0.0);") != std::string::npos;
		surface_target3 += render::replaces_sky_ambient(m.code) &&
				m.code.find(render::terrain_light_fragment("bf3_decal_terrain_n")) != std::string::npos;
	}
	std::printf("%s %s: %zu surface decal programs, %zu take the terrain's target 3 in place of Godot's sky ambient\n",
			p_level, p_mode, surface_codes, surface_target3);
	CHECK(surface_lit == surface_codes);
	// SOURCE: notes R15-EN-surfaces S6 and S10: the terrain's target 3 under a decal is the pixel's whole ambient.
	CHECK(surface_target3 == surface_codes);
	CHECK(surface_shapes == p_data.surface_shapes);
	CHECK(surface_shapes_drawn == surface_shapes);
	CHECK(ss.records == p_data.surface_records);
	CHECK(ss.drawn_records == ss.records);
	CHECK(ss.drawn_shaders == ss.shaders);
	CHECK(ss.undrawn.empty());
	CHECK(surface_surfaces == ss.surfaces);
	CHECK(without_shader == p_data.without_shader);
	CHECK(without_shader_recorded == p_data.shaderless_under_decal);
	CHECK(without_shader_under_water == p_data.shaderless_under_water);
}

render::PreparedMesh decal_floor(float p_normal_y) {
	render::PreparedMesh mesh;
	render::PreparedSurface s;
	s.positions = { -5.0f, 0.0f, -5.0f, 5.0f, 0.0f, -5.0f, 5.0f, 0.0f, 5.0f, -5.0f, 0.0f, 5.0f };
	s.normals = { 0.0f, p_normal_y, 0.0f, 0.0f, p_normal_y, 0.0f, 0.0f, p_normal_y, 0.0f, 0.0f, p_normal_y, 0.0f };
	s.uv_radiosity = { 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f };
	s.indices = { 0, 2, 1, 0, 3, 2 };
	mesh.surfaces.push_back(std::move(s));
	return mesh;
}

double decal_area(const render::PreparedSurface &p_s) {
	double area = 0.0;
	for (size_t t = 0; t + 2 < p_s.indices.size(); t += 3) {
		const float *a = &p_s.positions[size_t(p_s.indices[t]) * 3];
		const float *b = &p_s.positions[size_t(p_s.indices[t + 1]) * 3];
		const float *c = &p_s.positions[size_t(p_s.indices[t + 2]) * 3];
		const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
		const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
		const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
		area += 0.5 * std::sqrt(nx * nx + ny * ny + nz * nz);
	}
	return area;
}

std::vector<uint8_t> d7_world_vertex() {
	using namespace dxbct;
	return container({ { "RDEF", rdef({ { "$Globals", 0, 0 } }, "$Globals", { { "worldMatrix", 0, 64 } }) },
			{ "ISGN", signature({ { "TEXCOORD", 0, 0, 0, 0xF } }) },
			{ "OSGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "SHDR", code_chunk(1, 1,
							{ ins(54, { dst(kTemp, 0, 0x7), src(kInput, 0) }),
									ins(54, { dst(kTemp, 0, 0x8), imm(1, 1, 1, 1) }),
									ins(17, { dst(kOutput, 1, 0x1), src(kTemp, 0), cb(0, 0, kIdentity) }),
									ins(17, { dst(kOutput, 1, 0x2), src(kTemp, 0), cb(0, 1, kIdentity) }),
									ins(17, { dst(kOutput, 1, 0x4), src(kTemp, 0), cb(0, 2, kIdentity) }),
									ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 0) }) }) } });
}

std::vector<uint8_t> d7_glossy_pixel() {
	using namespace dxbct;
	return container({ { "RDEF", rdef({ { "texture_Texture", 2, 1 } }, nullptr, {}) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF }, { "SV_Target", 1, 0, 1, 0xF } }) },
			{ "SHDR", code_chunk(0, 1,
							{ ins(69, { dst(kTemp, 0, 0xF), src(kInput, 1, swz(0, 1, 0, 0)), src(kResource, 1),
											  sampler(0) }),
									ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 0) }),
									ins(54, { dst(kOutput, 1, 0xF), src(kTemp, 0) }) }) } });
}

size_t text_count(const std::string &p_text, const std::string &p_needle) {
	size_t count = 0;
	for (size_t at = p_text.find(p_needle); at != std::string::npos; at = p_text.find(p_needle, at + 1)) {
		++count;
	}
	return count;
}
}

TEST_SUITE("terrain-decals-draw-unit") {
	TEST_CASE("terrain decals: a triangle is cut along the terrain's own triangles and keeps its area") {
		core::res::HeightGrid grid;
		grid.origin_xz = { 0.0f, 0.0f };
		grid.sample_spacing = { 4.0f, 4.0f };
		grid.width = 4;
		grid.height = 4;
		grid.heights.assign(16, 0.0f);
		grid.holes.assign(16, 0);
		for (size_t z = 0; z < 4; ++z) {
			for (size_t x = 0; x < 4; ++x) {
				grid.heights[x + z * 4] = float(x) * 2.0f + float(z);
			}
		}
		std::array<render::DrapeVertex, 3> triangle;
		triangle[0] = { 1.0f, 1.0f, { 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } };
		triangle[1] = { 9.0f, 1.0f, { 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } };
		triangle[2] = { 1.0f, 9.0f, { 0.0f, 1.0f }, { 0.0f, 0.0f, 1.0f, 1.0f } };
		std::vector<render::DrapedVertex> out;
		const double area = render::drape_triangle(grid, triangle, out);
		CHECK(area == doctest::Approx(32.0));
		REQUIRE(out.size() % 3 == 0);
		CHECK(out.size() >= 9);
		double summed = 0.0;
		for (size_t i = 0; i < out.size(); i += 3) {
			const double twice = double(out[i + 1].x - out[i].x) * double(out[i + 2].z - out[i].z) -
					double(out[i + 1].z - out[i].z) * double(out[i + 2].x - out[i].x);
			CHECK(twice > 0.0);
			summed += twice * 0.5;
		}
		CHECK(summed == doctest::Approx(32.0));
		for (const render::DrapedVertex &v : out) {
			CHECK(v.y == doctest::Approx(v.x * 0.5f + v.z * 0.25f));
			CHECK(v.uv[0] == doctest::Approx((v.x - 1.0f) / 8.0f));
			CHECK(v.uv[1] == doctest::Approx((v.z - 1.0f) / 8.0f));
			CHECK(v.mask[0] + v.mask[1] + v.mask[2] == doctest::Approx(1.0f));
			CHECK(v.mask[3] == doctest::Approx(1.0f));
		}
		std::vector<render::DrapedVertex> cropped;
		const render::DrapeCells cells = render::drape_cells(grid, std::array<float, 4>{ 0.0f, 0.0f, 4.0f, 12.0f });
		CHECK(cells.x1 == 1);
		CHECK(render::drape_triangle(grid, triangle, cropped, cells) == doctest::Approx(32.0 - 12.5));
		grid.holes[1 + 1 * 4] = 1;
		std::vector<render::DrapedVertex> holed;
		CHECK(render::drape_triangle(grid, triangle, holed) == doctest::Approx(1.0));
	}

	TEST_CASE("terrain decals: a sampler's address modes reach the sample coordinate and the texture's repeat") {
		using namespace dxbct;
		const std::vector<std::vector<uint32_t>> code = {
			ins(69, { dst(kTemp, 0, 0xF), src(kInput, 3, swz(0, 1, 0, 0)), src(kResource, 1), sampler(0) }),
			ins(69, { dst(kTemp, 1, 0xF), src(kInput, 3, swz(0, 1, 0, 0)), src(kResource, 2), sampler(1) }),
			ins(69, { dst(kTemp, 2, 0xF), src(kInput, 3, swz(0, 1, 0, 0)), src(kResource, 3), sampler(2) }),
			ins(0, { dst(kOutput, 0, 0xF), src(kTemp, 0), src(kTemp, 1) }),
		};
		Result<render::dxbc::Program> program = render::dxbc::parse(container({ { "SHDR", code_chunk(0, 3, code) } }));
		REQUIRE(program.ok());
		std::vector<render::TextureSampler> samplers(3);
		samplers[0] = { 0, { 2, 1, 1 }, {} };
		samplers[1] = { 1, { 4, 1, 1 }, { 0.5f, 0.0f, 0.0f, 1.0f } };
		samplers[2] = { 2, { 1, 1, 1 }, {} };
		Result<render::PixelTranslation> plain = render::translate_pixel_program(*program);
		Result<render::PixelTranslation> t = render::translate_pixel_program(*program, samplers);
		REQUIRE(plain.ok());
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		INFO(t->body);
		CHECK(plain->clamped.empty());
		CHECK(t->clamped == std::vector<uint32_t>{ 1, 2 });
		const std::string c = "(v3.xyxx).xy";
		CHECK(t->body.find("textureGrad(t1, vec2((1.0 - abs(mod(" + c + ".x, 2.0) - 1.0)), fract(" + c + ".y)), dFdx(" +
					  c + "), dFdy(" + c + "))") != std::string::npos);
		CHECK(t->body.find("((" + c + ".x >= 0.0 && " + c + ".x <= 1.0) ? textureGrad(t2, vec2(" + c + ".x, fract(" +
					  c + ".y)), dFdx(" + c + "), dFdy(" + c + ")) : vec4(0.5, 0.0, 0.0, 1.0))") != std::string::npos);
		CHECK(t->body.find("texture(t3, " + c + ")") != std::string::npos);
		CHECK(plain->body.find("texture(t1, " + c + ")") != std::string::npos);
		render::TerrainMaterial material;
		for (uint32_t slot = 1; slot <= 3; ++slot) {
			render::TerrainTextureBinding b;
			b.slot = slot;
			b.texture = int32_t(slot);
			material.textures.push_back(b);
		}
		Result<std::string> head = render::terrain_shader_head(*t, material, "test", "blend_mix");
		REQUIRE(head.ok());
		CHECK(head->find("uniform sampler2D t1 : filter_linear_mipmap_anisotropic, repeat_disable;") !=
				std::string::npos);
		CHECK(head->find("uniform sampler2D t2 : filter_linear_mipmap_anisotropic, repeat_disable;") !=
				std::string::npos);
		CHECK(head->find("uniform sampler2D t3 : filter_linear_mipmap_anisotropic, repeat_enable;") !=
				std::string::npos);
		samplers.pop_back();
		CHECK_FALSE(render::translate_pixel_program(*program, samplers).ok());
		samplers.push_back({ 2, { 1, 6, 1 }, {} });
		CHECK_FALSE(render::translate_pixel_program(*program, samplers).ok());
	}

	TEST_CASE("terrain decals: the shader takes the mask, the world position and the decal coordinates") {
		render::PixelTranslation translation;
		translation.outputs = 3;
		translation.inputs = { 1, 2, 3 };
		translation.body = "o0 = v1 + v2 + v3;\n";
		render::TerrainMaterial material;
		material.surface.smoothness.atlas = 1;
		material.surface.smoothness.lane = 2;
		material.surface.specular.atlas = 1;
		Result<std::string> code = render::terrain_decal_shader_code(translation, material);
		REQUIRE(code.ok());
		CHECK(render::uses_light_pass(*code));
		CHECK(code->find("bf3_smoothness = clamp((abs(o2.y) / decal_cover), 0.0, 1.0);") != std::string::npos);
		CHECK(code->find("bf3_specular = max(" + render::terrain_page_camera() +
					  " ? 0.0 : (abs(o1.y) / decal_cover) * (abs(o1.y) / decal_cover), 0.0);") != std::string::npos);
		CHECK(code->find("depth_draw_never") != std::string::npos);
		CHECK(code->find("vec4 v1 = COLOR;") != std::string::npos);
		CHECK(code->find("ALPHA = clamp(o0.w, 0.0, 1.0);") != std::string::npos);
		translation.inputs = { 4 };
		CHECK_FALSE(render::terrain_decal_shader_code(translation, material).ok());
		translation.inputs = { 1 };
		translation.outputs = 1;
		CHECK_FALSE(render::terrain_decal_shader_code(translation, material).ok());
	}
	TEST_CASE("placed decals: a decal box cuts a floor to its footprint and spreads its atlas tile across it") {
		level::LevelTransform crossing;
		crossing.right = { 2.432f, 0.0f, 0.0f };
		crossing.up = { 0.0f, 0.35f, 0.0f };
		crossing.forward = { 0.0f, 0.0f, 0.25f };
		// SOURCE: notes R17-MT-decals TV1: the Metro crossing's sphere radius.
		CHECK(render::decal_radius(crossing) == doctest::Approx(2.470).epsilon(0.001));

		render::PlacedDecal d;
		d.transform.right = { 2.0f, 0.0f, 0.0f };
		d.transform.up = { 0.0f, 0.5f, 0.0f };
		d.transform.forward = { 0.0f, 0.0f, 1.0f };
		d.transform.trans = { 1.0f, 0.2f, 0.0f };
		d.tile = render::DecalAtlasTile{ 0.5f, 0.0f, 2.0f, 1.0f, false, false };
		const std::vector<bool> receives{ true };
		render::PreparedSurface out;
		const render::DecalClipStats stats =
				render::clip_decal(d, decal_floor(1.0f), level::LevelTransform::identity(), receives, out);
		CHECK(stats.triangles_in == 2);
		CHECK(stats.back_facing == 0);
		CHECK(decal_area(out) == doctest::Approx(2.0).epsilon(1e-4));
		REQUIRE(out.uv0.size() == out.vertex_count() * 2);
		REQUIRE(out.uv_radiosity.size() == out.vertex_count() * 2);
		REQUIRE(out.tangents.size() == out.vertex_count() * 4);
		for (size_t v = 0; v < out.vertex_count(); ++v) {
			CHECK(out.positions[v * 3] >= 0.0f - 1e-4f);
			CHECK(out.positions[v * 3] <= 2.0f + 1e-4f);
			CHECK(out.positions[v * 3 + 2] >= -0.5f - 1e-4f);
			CHECK(out.positions[v * 3 + 2] <= 0.5f + 1e-4f);
			CHECK(out.uv0[v * 2] >= 0.25f - 1e-4f);
			CHECK(out.uv0[v * 2] <= 0.75f + 1e-4f);
			CHECK(out.uv0[v * 2 + 1] >= -1e-4f);
			CHECK(out.uv0[v * 2 + 1] <= 1.0f + 1e-4f);
			CHECK(out.normals[v * 3 + 1] == doctest::Approx(1.0f));
			CHECK(out.tangents[v * 4] == doctest::Approx(1.0f));
			const float rx = (out.positions[v * 3] + 5.0f) / 10.0f;
			CHECK(out.uv_radiosity[v * 2] == doctest::Approx(rx).epsilon(1e-4));
		}

		render::PreparedSurface back;
		const render::DecalClipStats back_stats =
				render::clip_decal(d, decal_floor(-1.0f), level::LevelTransform::identity(), receives, back);
		CHECK(back.indices.empty());
		CHECK(back_stats.back_facing == 2);

		render::PreparedSurface above;
		d.transform.trans = { 1.0f, 0.3f, 0.0f };
		render::clip_decal(d, decal_floor(1.0f), level::LevelTransform::identity(), receives, above);
		CHECK(above.indices.empty());

		render::PreparedSurface skipped;
		d.transform.trans = { 1.0f, 0.2f, 0.0f };
		render::clip_decal(d, decal_floor(1.0f), level::LevelTransform::identity(), { false }, skipped);
		CHECK(skipped.indices.empty());

		render::PreparedSurface flipped;
		d.tile.flip_x = true;
		render::clip_decal(d, decal_floor(1.0f), level::LevelTransform::identity(), receives, flipped);
		REQUIRE(flipped.vertex_count() == out.vertex_count());
		for (size_t v = 0; v < out.vertex_count(); ++v) {
			CHECK(flipped.uv0[v * 2] == doctest::Approx(1.0f - out.uv0[v * 2]));
		}
	}
	TEST_CASE("placed decals: blend modes fold the receiver's pixel gloss and specular per the D7 table") {
		Result<render::dxbc::Program> vs = render::dxbc::parse(d7_world_vertex());
		Result<render::dxbc::Program> ps = render::dxbc::parse(d7_glossy_pixel());
		REQUIRE(vs.ok());
		REQUIRE(ps.ok());
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<render::VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		const std::vector<uint32_t> bound = { 1 };
		render::ProgramRequest receiver_request;
		receiver_request.pixel = &*ps;
		receiver_request.vertex = &*vs;
		receiver_request.vertex_formats = formats;
		receiver_request.vertex_lanes = lanes;
		receiver_request.bound_textures = bound;
		Result<render::TranslatedProgram> receiver = render::translate_program(receiver_request);
		REQUIRE_MESSAGE(receiver.ok(), (receiver.ok() ? std::string() : receiver.error().message));
		CHECK(receiver->gloss);
		CHECK(receiver->code.find("bf3_smoothness = clamp(o0.w, 0.0, 1.0);") != std::string::npos);
		CHECK(receiver->code.find("bf3_specular = max(o1.w * o1.w, 0.0);") != std::string::npos);
		const std::string receiver_uv =
				"shader_type spatial;\n"
				"uniform sampler2D t1 : source_color, filter_linear_mipmap_anisotropic, repeat_enable;\n"
				"uniform sampler2D t2 : source_color, filter_linear_mipmap_anisotropic, repeat_enable;\n"
				"void vertex() {\n"
				"\tvec4 v0 = vec4(0.0);\n"
				"\tvec4 o0 = v0;\n"
				"}\n"
				"void fragment() {\n"
				"\tvec4 v1 = vec4((UV.x * 1.0 + 0.0), (UV.y * 1.0 + 0.0), 0.0, 0.0);\n"
				"\tvec4 v2 = vec4((UV2.x * 1.0 + 0.0), (UV2.y * 1.0 + 0.0), 0.0, 0.0);\n"
				"\tvec4 v3 = vec4((CUSTOM0.x * 1.0 + 0.0), (CUSTOM0.y * 1.0 + 0.0), 0.0, 0.0);\n"
				"\tvec4 r0 = vec4((texture(t1, (v1.xyxx).xy).xyzw).xyzw);\n"
				"\tvec4 r1 = vec4((texture(t2, (v2.xyxx).xy).xyzw).xyzw);\n"
				"\tvec4 o0 = vec4(0.0);\n"
				"\tvec4 o1 = vec4(0.0);\n"
				"\to0.w = ((r0.xxxx) * (v2.xxxx)).w;\n"
				"\to1.w = ((r0.yyyy) * (v3.xxxx)).w;\n"
				"\to1.xyz = ((r1.xyzx) * vec4(3.0, 3.0, 3.0, 0.0)).xyz;\n"
				"\tALBEDO = o1.xyz * o1.xyz;\n"
				"}\n";
		const auto tail_gloss = [](bool p_no_spec) {
			return std::string("\tbf3_smoothness = clamp(") +
					(p_no_spec ? "(decal_receiver_smoothness * (1.0 - decal_alpha))" : "decal_receiver_smoothness") +
					", 0.0, 1.0);\n\tbf3_specular = max(" +
					(p_no_spec ? "(decal_receiver_specular * (1.0 - decal_alpha))" : "decal_receiver_specular") +
					", 0.0);\n";
		};
		for (const uint8_t mode : { uint8_t(0), uint8_t(4), uint8_t(5), uint8_t(6), uint8_t(7), uint8_t(8) }) {
			render::ProgramRequest decal_request = receiver_request;
			decal_request.target = render::ProgramTarget::DeferredDecal;
			decal_request.decal_surface_light = true;
			decal_request.decal_writes_normal = mode != 7 && mode != 8;
			decal_request.decal_blend_mode = mode;
			Result<render::TranslatedProgram> decal = render::translate_program(decal_request);
			REQUIRE_MESSAGE(decal.ok(), (decal.ok() ? std::string() : decal.error().message));
			CHECK(decal->code.find("//BF3_DECAL_RECEIVER_DECLS") != std::string::npos);
			CHECK(decal->code.find("uniform float decal_receiver_fallback_smoothness") != std::string::npos);
			CHECK(decal->code.find("global uniform sampler2D bf3_decal_surface_light : filter_nearest, "
								   "repeat_disable;") != std::string::npos);
			CHECK(decal->code.find("uniform float decal_light_base = 0.0;") != std::string::npos);
			CHECK(decal->code.find("instance uniform vec4 bf3_object_probe_r;") == std::string::npos);
			CHECK(decal->code.find("varying vec4 bf3_decal_light_uv;") != std::string::npos);
			CHECK(decal->code.find("bf3_decal_light_uv = vec4(CUSTOM1.xy, CUSTOM0.z, 0.0);") != std::string::npos);
			CHECK(decal->code.find("int(bf3_decal_light_uv.z + 0.5)") != std::string::npos);
			CHECK(decal->code.find("COLOR.a") == std::string::npos);
			const std::string combined = render::placed_decal_combined_code(decal->code, receiver_uv, true);
			CHECK(combined.find("texelFetch(bf3_decal_surface_light, bf3_dsl_row + ivec2(0, 0), 0)") !=
					std::string::npos);
			REQUIRE(combined != decal->code);
			CHECK(combined.find("uniform sampler2D rcv_t1 : source_color,") != std::string::npos);
			CHECK(combined.find("varying vec4 rcv_fUV12;") != std::string::npos);
			CHECK(combined.find("rcv_fUV12 = vec4(rcv_UV2, rcv_CUSTOM0);") != std::string::npos);
			CHECK(combined.find("vec4 rcv_COLOR = COLOR;") != std::string::npos);
			CHECK(combined.find("vec4 rcv_v1 = vec4((UV2.x * 1.0 + 0.0), (UV2.y * 1.0 + 0.0), 0.0, 0.0);") !=
					std::string::npos);
			CHECK(combined.find("vec4 rcv_v2 = vec4((rcv_fUV12.xy.x * 1.0 + 0.0), (rcv_fUV12.xy.y * 1.0 + 0.0), "
								"0.0, 0.0);") != std::string::npos);
			CHECK(combined.find("vec4 rcv_v3 = vec4((rcv_fUV12.zw.x * 1.0 + 0.0), (rcv_fUV12.zw.y * 1.0 + 0.0), "
								"0.0, 0.0);") != std::string::npos);
			CHECK(combined.find("(texture(rcv_t1, (rcv_v1.xyxx).xy).xyzw)") != std::string::npos);
			const bool need_albedo = mode == 5 || mode == 6;
			CHECK((combined.find("uniform sampler2D rcv_t2 : source_color,") != std::string::npos) == need_albedo);
			CHECK((combined.find("vec4 rcv_r1 = vec4((texture(rcv_t2,") != std::string::npos) == need_albedo);
			CHECK(combined.find("float decal_receiver_smoothness = clamp(rcv_o0.w, 0.0, 1.0);") != std::string::npos);
			CHECK(combined.find("float decal_receiver_specular = max(rcv_o1.w * rcv_o1.w, 0.0);") != std::string::npos);
			CHECK(combined.find("vec3 decal_receiver_albedo = rcv_o1.xyz * rcv_o1.xyz;") != std::string::npos);
			CHECK(combined.find(tail_gloss(mode == 4 || mode == 8)) != std::string::npos);
			if (mode == 5) {
				CHECK(combined.find("\tALBEDO = decal_receiver_albedo;\n\tALPHA = 1.0;\n") != std::string::npos);
			} else if (mode == 6) {
				CHECK(combined.find("\tALBEDO = decal_receiver_albedo * decal_colour * decal_colour;\n\tALPHA = 1.0;\n") !=
						std::string::npos);
			} else {
				CHECK(combined.find("\tALBEDO = decal_colour * decal_colour;\n\tALPHA = decal_alpha;\n") !=
						std::string::npos);
			}
			if (mode == 7) {
				// SOURCE: notes R17-MT-decals D7 and its checker: the placed-decal tail keeps the surface lit at the
				// receiver's gloss through the same envmap and target 3 path.
				const size_t gloss_at = combined.find("bf3_smoothness = clamp(decal_receiver_smoothness, 0.0, 1.0);");
				const size_t sky_at = combined.find("textureLod(bf3_sky_envmap");
				REQUIRE(gloss_at != std::string::npos);
				REQUIRE(sky_at != std::string::npos);
				CHECK(gloss_at < sky_at);
				CHECK(combined.find("textureLod(bf3_custom_envmap") != std::string::npos);
			}
			CHECK(render::placed_decal_combined_code(decal->code, receiver_uv, false) == decal->code);
		}
		for (const render::DecalBlend keep : { render::DecalBlend::Lerp, render::DecalBlend::LerpNormal,
					 render::DecalBlend::LerpNormalMultiplyDiffuse, render::DecalBlend::LerpDiffuse }) {
			const render::DecalGloss g = render::decal_receiver_gloss(keep, 0.72f, 0.16f, 0.3f);
			CHECK(g.smoothness == doctest::Approx(0.72f));
			CHECK(g.specular == doctest::Approx(0.16f));
		}
		for (const render::DecalBlend fade : { render::DecalBlend::LerpNoSpec, render::DecalBlend::LerpDiffuseNoSpec }) {
			const render::DecalGloss g = render::decal_receiver_gloss(fade, 0.72f, 0.16f, 0.3f);
			CHECK(g.smoothness == doctest::Approx(0.72f * 0.7f));
			CHECK(g.specular == doctest::Approx(0.16f * 0.7f));
		}
	}
	TEST_CASE("placed decals: placed_decal_material translates modes 0, 4, 5, 6, 7 and 8 with the D7 gloss tails") {
		Result<render::dxbc::Program> vs = render::dxbc::parse(d7_world_vertex());
		Result<render::dxbc::Program> ps = render::dxbc::parse(d7_glossy_pixel());
		REQUIRE(vs.ok());
		REQUIRE(ps.ok());
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<render::VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		const render::LookEnvState look;
		for (const uint8_t mode : { uint8_t(0), uint8_t(4), uint8_t(5), uint8_t(6), uint8_t(7), uint8_t(8) }) {
			render::SceneWaterShader shader;
			shader.shader = "levels/t/decal";
			render::ShaderSolution solution;
			solution.surface_type = render::SurfaceShaderType::TransparentDecal;
			solution.blend_mode = mode;
			solution.pixel_program = std::make_shared<const std::vector<uint8_t>>(d7_glossy_pixel());
			auto vertex = std::make_shared<render::ShaderVertexProgram>();
			vertex->bytes = d7_world_vertex();
			vertex->element_formats = formats;
			vertex->element_lanes = lanes;
			solution.vertex_program = vertex;
			auto constants = std::make_shared<render::ShaderConstants>();
			constants->textures = { { 1, "levels/t/decal_d" } };
			solution.pixel_constants = constants;
			shader.solutions.push_back(solution);
			shader.textures.push_back(render::SceneTerrainTexture{ 1, 0, false });
			Result<render::TerrainMaterial> material = render::placed_decal_material(shader, look, 0);
			const std::string detail =
					"mode " + std::to_string(mode) + ": " + (material.ok() ? std::string() : material.error().message);
			REQUIRE_MESSAGE(material.ok(), detail);
			const std::string &code = material->code;
			CHECK(code.find("//BF3_DECAL_RECEIVER_DECLS") != std::string::npos);
			CHECK(code.find("uniform float decal_receiver_fallback_smoothness = 0.4;") != std::string::npos);
			CHECK(code.find("uniform float decal_receiver_fallback_specular = 0.04;") != std::string::npos);
			CHECK(code.find("global uniform sampler2D bf3_decal_surface_light : filter_nearest, "
							"repeat_disable;") != std::string::npos);
			CHECK(code.find("uniform float decal_light_base = 0.0;") != std::string::npos);
			CHECK(code.find("instance uniform vec4 bf3_object_probe_r;") == std::string::npos);
			CHECK(code.find("float decal_receiver_smoothness = clamp(decal_receiver_fallback_smoothness, 0.0, 1.0);") !=
					std::string::npos);
			CHECK(code.find("float decal_receiver_specular = max(decal_receiver_fallback_specular, 0.0);") !=
					std::string::npos);
			const bool no_spec = mode == 4 || mode == 8;
			CHECK(code.find(std::string("\tbf3_smoothness = clamp(") +
							(no_spec ? "(decal_receiver_smoothness * (1.0 - decal_alpha))" : "decal_receiver_smoothness") +
							", 0.0, 1.0);\n\tbf3_specular = max(" +
							(no_spec ? "(decal_receiver_specular * (1.0 - decal_alpha))" : "decal_receiver_specular") +
							", 0.0);\n") != std::string::npos);
			if (mode == 5) {
				CHECK(code.find("\tALBEDO = decal_receiver_albedo;\n\tALPHA = 1.0;\n") != std::string::npos);
			} else if (mode == 6) {
				CHECK(code.find("\tALBEDO = decal_receiver_albedo * decal_colour * decal_colour;\n\tALPHA = 1.0;\n") !=
						std::string::npos);
			} else {
				CHECK(code.find("\tALBEDO = decal_colour * decal_colour;\n\tALPHA = decal_alpha;\n") != std::string::npos);
			}
			CHECK(render::replaces_sky_ambient(code));
			CHECK(code.find("bf3_sky_envmap") != std::string::npos);
		}
	}

	TEST_CASE("placed decals: merged pieces keep receiver colour alpha and carry the light slot in CUSTOM0") {
		render::PreparedSurface first;
		first.positions = { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
		first.normals = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f };
		first.tangents = { 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f };
		first.uv0 = { 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f };
		first.uv1 = { 0.25f, 0.5f, 0.75f, 1.0f, 0.125f, 0.25f };
		first.uv2 = { 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f };
		first.uv_radiosity = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f };
		first.receiver_uv2 = { 0.05f, 0.15f, 0.25f, 0.35f, 0.45f, 0.55f };
		first.receiver_tangent = { 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f };
		first.colors = { 10, 20, 30, 64, 40, 50, 60, 128, 70, 80, 90, 255 };
		first.indices = { 0, 1, 2 };
		render::PreparedSurface second;
		second.positions = { 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f };
		second.normals = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f };
		second.tangents = { 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f };
		second.uv0 = { 0.7f, 0.8f, 0.9f, 1.0f, 0.6f, 0.5f };
		second.uv2 = { 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f };
		second.indices = { 0, 2, 1 };
		render::PreparedSurface merged;
		render::append_decal_piece(merged, first, 7);
		render::append_decal_piece(merged, second, 200);
		REQUIRE(merged.vertex_count() == 6);
		REQUIRE(merged.decal_light.size() == 6);
		for (size_t v = 0; v < 3; ++v) {
			CHECK(merged.decal_light[v] == 7);
		}
		for (size_t v = 3; v < 6; ++v) {
			CHECK(merged.decal_light[v] == 200);
		}
		REQUIRE(merged.colors.size() == 24);
		const std::vector<uint8_t> expected_colors{ 10, 20, 30, 64, 40, 50, 60, 128, 70, 80, 90, 255,
			255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 };
		CHECK(merged.colors == expected_colors);
		REQUIRE(merged.uv2.size() == 12);
		CHECK(merged.uv2[0] == doctest::Approx(0.3f));
		CHECK(merged.uv2[11] == doctest::Approx(0.6f));
		CHECK(merged.indices == std::vector<int32_t>{ 0, 1, 2, 3, 5, 4 });

		render::PlacedDecal d;
		d.transform.right = { 2.0f, 0.0f, 0.0f };
		d.transform.up = { 0.0f, 0.5f, 0.0f };
		d.transform.forward = { 0.0f, 0.0f, 1.0f };
		d.transform.trans = { 1.0f, 0.2f, 0.0f };
		render::PreparedMesh receiver = decal_floor(1.0f);
		receiver.surfaces[0].colors = { 17, 34, 51, 96, 17, 34, 51, 96, 17, 34, 51, 96, 17, 34, 51, 96 };
		render::PreparedSurface clipped;
		render::clip_decal(d, receiver, level::LevelTransform::identity(), { true }, clipped);
		REQUIRE(clipped.vertex_count() > 0);
		for (size_t v = 0; v < clipped.vertex_count(); ++v) {
			CHECK(clipped.colors[v * 4] == 17);
			CHECK(clipped.colors[v * 4 + 1] == 34);
			CHECK(clipped.colors[v * 4 + 2] == 51);
			CHECK(clipped.colors[v * 4 + 3] == 96);
		}
		CHECK(render::decal_surface_light_fragment().find("COLOR.a") == std::string::npos);
		CHECK(render::decal_surface_light_fragment().find("bf3_decal_light_uv.z") != std::string::npos);
		CHECK(render::decal_surface_light_vertex().find("CUSTOM0.z") != std::string::npos);
		CHECK(render::decal_surface_light_vertex().find("CUSTOM1.xy") != std::string::npos);
	}

	TEST_CASE("placed decals: an unparsable receiver stage still folds its gloss lanes with renamed symbols") {
		Result<render::dxbc::Program> vs = render::dxbc::parse(d7_world_vertex());
		Result<render::dxbc::Program> ps = render::dxbc::parse(d7_glossy_pixel());
		REQUIRE(vs.ok());
		REQUIRE(ps.ok());
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<render::VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		const std::vector<uint32_t> bound = { 1 };
		render::ProgramRequest receiver_request;
		receiver_request.pixel = &*ps;
		receiver_request.vertex = &*vs;
		receiver_request.vertex_formats = formats;
		receiver_request.vertex_lanes = lanes;
		receiver_request.bound_textures = bound;
		Result<render::TranslatedProgram> receiver = render::translate_program(receiver_request);
		REQUIRE_MESSAGE(receiver.ok(), (receiver.ok() ? std::string() : receiver.error().message));
		const std::string receiver_complex =
				"shader_type spatial;\n"
				"uniform sampler2D t1 : source_color, filter_linear_mipmap_anisotropic, repeat_enable;\n"
				"uniform sampler2D t2 : source_color, filter_linear_mipmap_anisotropic, repeat_enable;\n"
				"void vertex() {\n"
				"\tvec4 v0 = vec4(0.0);\n"
				"\tvec4 o0 = v0;\n"
				"}\n"
				"void fragment() {\n"
				"\tvec4 v1 = vec4((UV.x * 1.0 + 0.0), (UV.y * 1.0 + 0.0), 0.0, 0.0);\n"
				"\tvec4 v2 = vec4((UV2.x * 1.0 + 0.0), (UV2.y * 1.0 + 0.0), 0.0, 0.0);\n"
				"\tvec4 v3 = vec4((CUSTOM0.x * 1.0 + 0.0), (CUSTOM0.y * 1.0 + 0.0), 0.0, 0.0);\n"
				"\tvec4 r0 = vec4((texture(t1, (v1.xyxx).xy).xyzw).xyzw);\n"
				"\tvec4 r1 = vec4((texture(t2, (v2.xyxx).xy).xyzw).xyzw);\n"
				"\tvec4 o0 = vec4(0.0);\n"
				"\tvec4 o1 = vec4(0.0);\n"
				"\tfloat test_weight = 1.0;\n"
				"\tif (v1.x > 0.5) {\n"
				"\t\ttest_weight = 0.5;\n"
				"\t}\n"
				"\to0.w = r0.x * v2.x * test_weight;\n"
				"\to1.w = r0.y * v3.x;\n"
				"\to1.xyz = r1.xyz * vec4(3.0, 3.0, 3.0, 0.0);\n"
				"\tALBEDO = o1.xyz * o1.xyz;\n"
				"}\n";
		const std::string receiver_vertex_complex =
				"shader_type spatial;\n"
				"uniform sampler2D t1 : source_color, filter_linear_mipmap_anisotropic, repeat_enable;\n"
				"void vertex() {\n"
				"\tvec4 v0 = vec4(0.0);\n"
				"\tif (v0.x > -1.0) {\n"
				"\t\to0 = v0;\n"
				"\t}\n"
				"}\n"
				"void fragment() {\n"
				"\tvec4 v1 = vec4((UV.x * 1.0 + 0.0), (UV.y * 1.0 + 0.0), 0.0, 0.0);\n"
				"\tvec4 r0 = vec4((texture(t1, (v1.xyxx).xy).xyzw).xyzw);\n"
				"\tvec4 o0 = vec4(0.0);\n"
				"\tvec4 o1 = vec4(0.0);\n"
				"\to0.w = r0.x;\n"
				"\to1.w = r0.y;\n"
				"\tALBEDO = o1.xyz * o1.xyz;\n"
				"}\n";
		for (const uint8_t mode : { uint8_t(0), uint8_t(4), uint8_t(5), uint8_t(6), uint8_t(7), uint8_t(8) }) {
			render::ProgramRequest decal_request = receiver_request;
			decal_request.target = render::ProgramTarget::DeferredDecal;
			decal_request.decal_surface_light = true;
			decal_request.decal_writes_normal = mode != 7 && mode != 8;
			decal_request.decal_blend_mode = mode;
			Result<render::TranslatedProgram> decal = render::translate_program(decal_request);
			REQUIRE_MESSAGE(decal.ok(), (decal.ok() ? std::string() : decal.error().message));
			for (const std::string *complex : { &receiver_complex, &receiver_vertex_complex }) {
				const std::string combined = render::placed_decal_combined_code(decal->code, *complex, true);
				REQUIRE(combined != decal->code);
				CHECK(combined.find("float decal_receiver_smoothness = clamp(rcv_o0.w, 0.0, 1.0);") !=
						std::string::npos);
				CHECK(combined.find("float decal_receiver_specular = max(rcv_o1.w * rcv_o1.w, 0.0);") !=
						std::string::npos);
				CHECK(combined.find("vec4 rcv_o0 = vec4(0.0);") != std::string::npos);
				CHECK(combined.find("uniform sampler2D rcv_t1 : source_color,") != std::string::npos);
				CHECK(text_count(combined, "uniform sampler2D t1 :") ==
						text_count(decal->code, "uniform sampler2D t1 :"));
				CHECK(text_count(combined, "vec4 o0 = vec4(0.0);") ==
						text_count(decal->code, "vec4 o0 = vec4(0.0);"));
				const bool no_spec = mode == 4 || mode == 8;
				CHECK(combined.find(std::string("\tbf3_smoothness = clamp(") +
								(no_spec ? "(decal_receiver_smoothness * (1.0 - decal_alpha))" :
										   "decal_receiver_smoothness") +
								", 0.0, 1.0);\n\tbf3_specular = max(" +
								(no_spec ? "(decal_receiver_specular * (1.0 - decal_alpha))" :
										   "decal_receiver_specular") +
								", 0.0);\n") != std::string::npos);
				if (complex == &receiver_complex) {
					CHECK(combined.find("if (rcv_v1.x > 0.5) {") != std::string::npos);
					CHECK(combined.find("uniform sampler2D rcv_t2 : source_color,") != std::string::npos);
					CHECK(combined.find("vec4 rcv_v1 = vec4((UV2.x * 1.0 + 0.0), (UV2.y * 1.0 + 0.0), 0.0, "
										   "0.0);") != std::string::npos);
					CHECK(combined.find("vec4 rcv_v2 = vec4((rcv_fUV12.xy.x * 1.0 + 0.0), "
										   "(rcv_fUV12.xy.y * 1.0 + 0.0), 0.0, 0.0);") != std::string::npos);
				} else {
					CHECK(combined.find("if (rcv_v0.x > -1.0) {") != std::string::npos);
					CHECK(combined.find("rcv_o0 = rcv_v0;") != std::string::npos);
				}
			}
		}
	}

	TEST_CASE("placed decals: merged piece order sorts by priority then a stable id") {
		const std::vector<render::DecalDrawOrder> pieces = {
			{ 0, 9, 1, 2 },
			{ 2, 1, 0, 4 },
			{ 0, 3, 8, 1 },
			{ 2, 1, 1, 0 },
			{ 0, 3, 8, 0 },
			{ 1, 5, 0, 1 },
		};
		const std::vector<render::DecalDrawOrder> wanted = {
			{ 0, 3, 8, 0 },
			{ 0, 3, 8, 1 },
			{ 0, 9, 1, 2 },
			{ 1, 5, 0, 1 },
			{ 2, 1, 0, 4 },
			{ 2, 1, 1, 0 },
		};
		auto sorted = pieces;
		std::sort(sorted.begin(), sorted.end(), render::decal_draw_before);
		REQUIRE(sorted.size() == wanted.size());
		for (size_t i = 0; i < sorted.size(); ++i) {
			CHECK(sorted[i].sorting_priority == wanted[i].sorting_priority);
			CHECK(sorted[i].instance == wanted[i].instance);
			CHECK(sorted[i].decal == wanted[i].decal);
			CHECK(sorted[i].receiver_material == wanted[i].receiver_material);
		}
		for (size_t shift = 1; shift < pieces.size(); ++shift) {
			auto shuffled = pieces;
			std::rotate(shuffled.begin(), shuffled.begin() + int(shift), shuffled.end());
			std::reverse(shuffled.begin(), shuffled.end());
			std::sort(shuffled.begin(), shuffled.end(), render::decal_draw_before);
			for (size_t i = 0; i < shuffled.size(); ++i) {
				CHECK(shuffled[i].sorting_priority == wanted[i].sorting_priority);
				CHECK(shuffled[i].instance == wanted[i].instance);
				CHECK(shuffled[i].decal == wanted[i].decal);
				CHECK(shuffled[i].receiver_material == wanted[i].receiver_material);
			}
		}
	}
}

TEST_SUITE("terrain-decals-draw") {
	TEST_CASE("terrain decals: MP_007 ConquestLarge0 draws its roads and quad decals") {
		check_terrain_decals("MP_007", "ConquestLarge0",
				DecalCounts{ 156, 1, 281, 5, {}, "levels/mp_007/shaders/mp_007_roadasphalt2d", {}, 72, 42, 4, 0, 0, 1,
						1, 53 });
	}

	TEST_CASE("terrain decals: MP_Subway ConquestLarge0 draws its roads and quad decals") {
		check_terrain_decals("MP_Subway", "ConquestLarge0", DecalCounts{ 75, 0, 44, 3, {}, {}, {}, 0, 25, 2, 4, 2, 0 });
	}

	TEST_CASE("terrain decals: MP_018 ConquestLarge0 draws its roads and quad decals") {
		check_terrain_decals("MP_018", "ConquestLarge0",
				DecalCounts{
						260, 0, 503, 7, {}, "levels/mp_018/terrain/shaders/mp018_road_01_2d", { 7 }, 121, 556, 1 });
	}
	TEST_CASE(
			"placed decals: MP_Subway's DecalEntityData project onto the meshes their spheres meet, through their own "
			"programs") {
		test::Mounted *m = test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		Result<std::unique_ptr<level::LoadedLevel>> loaded =
				level::load_level(m->install, "MP_Subway", "ConquestLarge0");
		REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
		const level::LoadedLevel &lvl = **loaded;
		Result<std::unique_ptr<level::World>> world = level::World::traverse(lvl);
		REQUIRE(world.ok());
		Result<level::MeshCensus> census = level::mesh_census(lvl, **world);
		REQUIRE(census.ok());
		Result<render::LevelScenePlan> plan = render::plan_level_scene(lvl, **world, *census);
		REQUIRE_MESSAGE(plan.ok(), (plan.ok() ? std::string() : plan.error().message));
		size_t data = 0;
		for (const level::PlacedObject &o : (*world)->objects) {
			data += o.entity.is_a("DecalEntityData") ? 1 : 0;
		}
		const render::PlacedDecalPlan &p = plan->placed_decals;
		std::printf("placed decals MP_Subway: %zu of %zu DecalEntityData planned, %zu projected, %zu disabled, %zu "
					"without a mesh hit, %zu hits; %zu shader and priority pairs, %zu drawn, %zu refused decals\n",
				p.decals.size(), data, p.stats.projected, p.stats.disabled, p.stats.without_hit, p.stats.hits,
				p.stats.shaders, p.stats.drawn_shaders, p.stats.refused_decals);
		for (const auto &[shader, why] : p.refused) {
			std::printf("placed decals MP_Subway refused %s: %s\n", shader.c_str(), why.c_str());
		}
		CHECK(data > 0);
		CHECK(p.decals.size() == data);
		CHECK(p.stats.projected == data);
		CHECK(p.stats.drawn_shaders > 0);
		CHECK(p.materials.size() == p.stats.drawn_shaders);
		size_t blend_counts[9] = {};
		for (const render::TerrainMaterial &mat : p.materials) {
			REQUIRE(mat.decal_blend <= 8);
			CHECK(mat.decal_blend != 255);
			++blend_counts[mat.decal_blend];
			CHECK(mat.code.find("//BF3_DECAL_RECEIVER_DECLS") != std::string::npos);
			CHECK(mat.code.find("uniform float decal_receiver_fallback_smoothness") != std::string::npos);
			CHECK(render::replaces_sky_ambient(mat.code));
			if (mat.decal_blend == uint8_t(render::DecalBlend::LerpNormal)) {
				CHECK(mat.code.find("ALBEDO = decal_receiver_albedo;") != std::string::npos);
			} else if (mat.decal_blend == uint8_t(render::DecalBlend::LerpNormalMultiplyDiffuse)) {
				CHECK(mat.code.find("ALBEDO = decal_receiver_albedo * decal_colour * decal_colour;") !=
						std::string::npos);
			} else {
				CHECK(mat.code.find("ALBEDO = decal_colour * decal_colour;") != std::string::npos);
			}
		}
		std::printf("placed decals MP_Subway blends: 0:%zu 4:%zu 5:%zu 6:%zu 7:%zu 8:%zu\n", blend_counts[0],
				blend_counts[4], blend_counts[5], blend_counts[6], blend_counts[7], blend_counts[8]);
		CHECK(blend_counts[7] > 0);
		CHECK(blend_counts[8] > 0);
		// SOURCE: notes R17-MT-decals TV1: the crossing decal of layer35_decals_03.
		const render::PlacedDecal *crossing = nullptr;
		for (const render::PlacedDecal &d : p.decals) {
			const Vec3 &t = d.transform.trans;
			if (std::fabs(t[0] + 197.95f) < 0.05f && std::fabs(t[1] - 64.27f) < 0.05f &&
					std::fabs(t[2] + 504.82f) < 0.05f) {
				crossing = &d;
			}
		}
		REQUIRE(crossing != nullptr);
		CHECK(render::decal_radius(crossing->transform) == doctest::Approx(2.470).epsilon(0.001));
		CHECK(crossing->shader.find("roaddecals_01_masked") != std::string::npos);
		REQUIRE(crossing->material >= 0);
		CHECK_FALSE(crossing->instances.empty());
		size_t triangles = 0;
		std::vector<uint32_t> crossing_receivers;
		for (const uint32_t i : crossing->instances) {
			const render::SceneInstancePlan &inst = plan->instances[i];
			Result<render::CachedMesh> cached =
					render::load_scene_request(nullptr, lvl.mount(), *plan, plan->meshes[inst.mesh].request);
			REQUIRE_MESSAGE(cached.ok(), (cached.ok() ? std::string() : cached.error().message));
			Result<render::PreparedSceneMesh> mesh =
					render::prepare_scene_mesh(nullptr, lvl.mount(), *plan, inst.mesh, cached->mesh);
			REQUIRE_MESSAGE(mesh.ok(), (mesh.ok() ? std::string() : mesh.error().message));
			const std::vector<bool> receives = render::decal_receivers(*plan, inst.mesh, mesh->lod0);
			const std::vector<uint32_t> &slots = plan->meshes[inst.mesh].surface_materials;
			for (size_t s = 0; s < mesh->lod0.surfaces.size() && s < receives.size(); ++s) {
				if (!receives[s]) {
					continue;
				}
				const uint32_t slot = mesh->lod0.surfaces[s].material_index;
				if (slot < slots.size() && slots[slot] < plan->materials.size() &&
						std::find(crossing_receivers.begin(), crossing_receivers.end(), slots[slot]) ==
								crossing_receivers.end()) {
					crossing_receivers.push_back(slots[slot]);
				}
			}
			render::PreparedSurface out;
			render::clip_decal(*crossing, mesh->lod0, inst.transform, receives, out);
			triangles += out.indices.size() / 3;
			for (size_t v = 0; v < out.vertex_count(); ++v) {
				const std::array<float, 2> lo = render::decal_atlas_uv(crossing->tile, 0.0f, 0.0f);
				const std::array<float, 2> hi = render::decal_atlas_uv(crossing->tile, 1.0f, 1.0f);
				CHECK(out.uv0[v * 2] >= std::min(lo[0], hi[0]) - 1e-4f);
				CHECK(out.uv0[v * 2] <= std::max(lo[0], hi[0]) + 1e-4f);
			}
		}
		const render::TerrainMaterial &crossing_material = p.materials[size_t(crossing->material)];
		CHECK(crossing_material.decal_blend == uint8_t(render::DecalBlend::LerpDiffuse));
		size_t crossing_glossy = 0;
		for (const uint32_t recv : crossing_receivers) {
			const render::SceneMaterialPlan &rm = plan->materials[recv];
			if (rm.program < 0) {
				continue;
			}
			const render::GraphProgram &prog = *plan->programs[size_t(rm.program)];
			if (!prog.translated.gloss) {
				continue;
			}
			const std::string combined =
					render::placed_decal_combined_code(crossing_material.code, prog.translated.code, true);
			REQUIRE(combined != crossing_material.code);
			CHECK(combined.find("float decal_receiver_smoothness = clamp(rcv_o0.w, 0.0, 1.0);") != std::string::npos);
			CHECK(combined.find("float decal_receiver_specular = max(rcv_o1.w * rcv_o1.w, 0.0);") != std::string::npos);
			CHECK(combined.find("bf3_smoothness = clamp(decal_receiver_smoothness, 0.0, 1.0);") != std::string::npos);
			CHECK(combined.find("bf3_specular = max(decal_receiver_specular, 0.0);") != std::string::npos);
			CHECK(combined.find("(decal_receiver_smoothness * (1.0 - decal_alpha))") == std::string::npos);
			CHECK(combined.find("bf3_sky_envmap") != std::string::npos);
			CHECK(combined.find("bf3_custom_envmap") != std::string::npos);
			++crossing_glossy;
		}
		CHECK(crossing_glossy > 0);
		std::printf("placed decals MP_Subway crossing: %zu instances hit, %zu triangles, %zu of %zu receivers glossy\n",
				crossing->instances.size(), triangles, crossing_glossy, crossing_receivers.size());
		CHECK(triangles > 0);
		size_t mode8_checks = 0;
		for (size_t d = 0; d < p.decals.size() && mode8_checks == 0; ++d) {
			const render::PlacedDecal &decal = p.decals[d];
			if (decal.material < 0 || size_t(decal.material) >= p.materials.size() ||
					p.materials[size_t(decal.material)].decal_blend !=
							uint8_t(render::DecalBlend::LerpDiffuseNoSpec)) {
				continue;
			}
			const render::TerrainMaterial &decal_material = p.materials[size_t(decal.material)];
			for (const uint32_t i : decal.instances) {
				if (mode8_checks > 0) {
					break;
				}
				const render::SceneInstancePlan &inst = plan->instances[i];
				Result<render::CachedMesh> cached =
						render::load_scene_request(nullptr, lvl.mount(), *plan, plan->meshes[inst.mesh].request);
				if (!cached) {
					continue;
				}
				Result<render::PreparedSceneMesh> mesh =
						render::prepare_scene_mesh(nullptr, lvl.mount(), *plan, inst.mesh, cached->mesh);
				if (!mesh) {
					continue;
				}
				const std::vector<bool> receives = render::decal_receivers(*plan, inst.mesh, mesh->lod0);
				const std::vector<uint32_t> &slots = plan->meshes[inst.mesh].surface_materials;
				for (size_t s = 0; s < mesh->lod0.surfaces.size() && s < receives.size() && mode8_checks == 0; ++s) {
					if (!receives[s]) {
						continue;
					}
					const uint32_t slot = mesh->lod0.surfaces[s].material_index;
					if (slot >= slots.size() || slots[slot] >= plan->materials.size()) {
						continue;
					}
					const render::SceneMaterialPlan &rm = plan->materials[slots[slot]];
					if (rm.program < 0) {
						continue;
					}
					const render::GraphProgram &prog = *plan->programs[size_t(rm.program)];
					if (!prog.translated.gloss) {
						continue;
					}
					const std::string combined =
							render::placed_decal_combined_code(decal_material.code, prog.translated.code, true);
					REQUIRE(combined != decal_material.code);
					CHECK(combined.find("float decal_receiver_smoothness = clamp(rcv_o0.w, 0.0, 1.0);") !=
							std::string::npos);
					CHECK(combined.find("bf3_smoothness = clamp((decal_receiver_smoothness * (1.0 - decal_alpha)), "
										"0.0, 1.0);") != std::string::npos);
					CHECK(combined.find("bf3_specular = max((decal_receiver_specular * (1.0 - decal_alpha)), 0.0);") !=
							std::string::npos);
					CHECK(combined.find("ALBEDO = decal_colour * decal_colour;") != std::string::npos);
					++mode8_checks;
				}
			}
		}
		CHECK(mode8_checks > 0);
		std::printf("placed decals MP_Subway mode 8: %zu combined receiver gloss check\n", mode8_checks);
	}
}
