#include <doctest/doctest.h>

#include "bf3/core/level/level.h"
#include "bf3/core/level/world.h"
#include "bf3/core/res/res_types.h"
#include "bf3/core/res/terrain.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/core/thread_pool.h"
#include "bf3/core/util/text.h"
#include "bf3/render/edge_light_map.h"
#include "bf3/render/edge_models.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/light_probe.h"
#include "bf3/render/shader_translate.h"
#include "bf3/render/sky_visibility.h"
#include "bf3/render/surface_light.h"
#include "bf3/render/terrain_look.h"
#include "bf3/render/texture_prep.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace bf3;
using namespace bf3::render;

namespace {

using core::res::TextureFormat;

core::res::EnlightenMeshInstance table_entry(uint8_t p_guid, float p_x, float p_u0) {
	core::res::EnlightenMeshInstance e;
	e.mesh.bytes[0] = p_guid;
	e.rows = { core::Vec3{ 1.0f, 0.0f, 0.0f }, core::Vec3{ 0.0f, 1.0f, 0.0f }, core::Vec3{ 0.0f, 0.0f, 1.0f },
		core::Vec3{ p_x, 2.0f, -3.0f } };
	e.uv_transform = { 0.5f, 0.0f, 0.0f, 0.25f };
	e.uv_translation = { p_u0, 0.5f };
	return e;
}

LightMapTexture texture(uint32_t p_width, uint32_t p_height) {
	return LightMapTexture{ "t", TextureFormat::Argb8888, p_width, p_height, 1 };
}

LightMapDatabase database(std::string p_name, bool p_textured, uint32_t p_width, uint32_t p_height) {
	LightMapDatabase d;
	d.database = std::move(p_name);
	if (p_textured) {
		d.partner = d.database + "_static";
		d.chroma = d.luma = d.direction = d.sky_visibility = texture(p_width, p_height);
	}
	return d;
}

core::level::LevelTransform placed_at(const core::res::EnlightenMeshInstance &p_entry) {
	core::level::LevelTransform t;
	t.right = p_entry.rows[0];
	t.up = p_entry.rows[1];
	t.forward = p_entry.rows[2];
	t.trans = p_entry.rows[3];
	return t;
}

LightMapImage pattern(uint32_t p_width, uint32_t p_height, uint32_t p_seed) {
	LightMapImage image;
	image.width = p_width;
	image.height = p_height;
	uint32_t s = p_seed;
	for (size_t i = 0; i < size_t(p_width) * p_height; ++i) {
		std::array<float, 4> t{};
		for (float &c : t) {
			s = s * 1664525u + 1013904223u;
			c = float(s >> 8) / float(1u << 24);
		}
		image.texels.push_back(t);
	}
	return image;
}

struct CensusRow {
	const char *level;
	const char *database;
	int64_t priority;
	const char *partner;
	uint32_t width, height;
	bool argb_direction;
	size_t tiles, entries, guids;
	uint32_t probes;
};

// SOURCE: notes R17-EN-lm-census table, checker-confirmed: one row per Enlighten database of the 29 MP and XP levels.
constexpr CensusRow kCensus[] = {
	{ "MP_001", "enlighten_mp_001", 2000, "enlighten_static_mp001", 1024, 1024, false, 5, 1458, 141, 2707 },
	{ "MP_003", "mp003_dusk_enlighten", 2000, "mp003_dusk_enlightenstatic", 1024, 1024, false, 18, 1255, 69, 1745 },
	{ "MP_007", "enlighten", 2000, "mp_forest_static", 512, 1024, false, 28, 591, 39, 1952 },
	{ "MP_011", "enlighten", 2000, "mp_011_static_enlighten", 2048, 1024, false, 0, 1972, 125, 5116 },
	{ "MP_012", "enlighten", 2000, "mp12_enlightenstatic", 512, 1024, false, 28, 857, 66, 1453 },
	{ "MP_013", "mp_013_enlighten", 2000, "mp_013_static", 2048, 512, false, 102, 1332, 65, 1986 },
	{ "MP_017", "mp_017_enlighten", 3000, "mp17_static_enlighten", 1024, 1024, false, 43, 1445, 110, 3013 },
	{ "MP_018", "enlighten", 2000, "mp18_staticenlighten", 1024, 1024, false, 40, 1183, 62, 3361 },
	{ "MP_Subway", "mp_subway_enlighten_2", 1000, "mp_subway_static_2", 512, 1024, false, 18, 1034, 117, 2526 },
	{ "MP_Subway", "mp_subway_enlighten_3", 500, "mp_subway_static_3", 1024, 1024, false, 0, 1330, 91, 827 },
	{ "XP1_001", "enlighten_karkand", 2000, "enligthen_karkand_static", 1024, 1024, false, 13, 721, 68, 3749 },
	{ "XP1_002", "oman_enlighten", 3000, "oman_static_enlighten", 512, 1024, false, 40, 513, 38, 1672 },
	{ "XP1_003", "sharqi_enlighten", 2000, "sharqi_enlighten_static", 512, 1024, false, 25, 578, 54, 3177 },
	{ "XP1_004", "enlighten_wake", 2000, "enlighten_wake_static", 512, 1024, false, 28, 593, 31, 669 },
	{ "XP2_Factory", "enlighten_factory_dynamic", 2000, "factory_staticenlighten_2", 1024, 256, false, 0, 812, 99,
			4899 },
	{ "XP2_Office", "officeenlighten_05", 2000, "staticenlightenoffice_02", 512, 512, true, 0, 704, 109, 1333 },
	{ "XP2_Palace", "ed_xp2_palace", 2000, "es_xp2_palace", 512, 512, true, 0, 1012, 219, 1598 },
	{ "XP2_Skybar", "ed_xp2_skybar", 2000, "es_xp2_skybar", 1024, 256, true, 0, 1034, 69, 1710 },
	{ "XP3_Alborz", "enlighten_dynamic", 2000, "enlighten_static", 512, 512, false, 28, 666, 10, 2546 },
	{ "XP3_Desert", "bandar_enlighten", 2000, "bandar_enlighten_static", 512, 1024, false, 28, 933, 47, 2823 },
	{ "XP3_Shield", "enlighten_dynamic", 2000, "enlighten_static", 1024, 512, false, 28, 629, 35, 3519 },
	{ "XP3_Valley", "xp3_valley_enlighten", 2000, "xp3_valley_enlightenstatic", 1024, 512, false, 28, 867, 39, 1178 },
	{ "XP4_FD", "xp4_finandist_enlighten", 2000, "xp4_finandist_enlightenstatic", 512, 2048, false, 31, 1369, 103,
			5557 },
	{ "XP4_Parl", "parliament_enlighten", 2000, "parliament_enlighten_static_01", 512, 2048, false, 26, 2210, 110,
			4610 },
	{ "XP4_Quake", "earthquake_enlighten", 2000, "earthquakeenlightenstatic", 512, 2048, false, 34, 2097, 116, 2498 },
	{ "XP4_Rubble", "xp4_rubble_enlighten", 2000, "xp4_rubble_enlighten_static_1", 1024, 1024, false, 4, 1747, 138,
			1525 },
	{ "XP5_001", "xp5_001_enlighten", 2000, "xp5_001_staticenlighten", 1024, 1024, false, 27, 877, 42, 1404 },
	{ "XP5_002", "xp5_002_enlighten_01", 2000, "xp5_002_enlighten_01_static", 256, 1024, false, 28, 222, 29, 2028 },
	{ "XP5_003", "xp5_003_enlighten_01", 2000, "xp5_003_staticenlighten_01", 256, 1024, false, 100, 565, 33, 1117 },
	{ "XP5_004", "xp5_004_enlighten_01", 2000, "xp5_004_enlighten_01_static", 256, 1024, false, 13, 756, 50, 2014 },
};

struct TerrainCensusRow {
	const char *level;
	uint32_t patch_m, columns, rows, patches, centre_hits, no_tile;
};

// SOURCE: notes R17-EN-lm-decals D3 and the shipped-install terrain census (render.light_maps.census).
constexpr TerrainCensusRow kTerrainCensus[] = {
	{ "MP_001", 8, 128, 128, 16384, 5120, 11264 },
	{ "MP_003", 4, 2048, 2048, 4194304, 3145728, 1048576 },
	{ "MP_007", 16, 512, 512, 262144, 262144, 0 },
	{ "MP_011", 0, 0, 0, 0, 0, 0 },
	{ "MP_012", 8, 1024, 1024, 1048576, 1048576, 0 },
	{ "MP_013", 8, 1024, 1024, 1048576, 786432, 262144 },
	{ "MP_017", 16, 512, 512, 262144, 262144, 0 },
	{ "MP_018", 16, 512, 512, 262144, 262144, 0 },
	{ "MP_Subway", 4, 256, 256, 65536, 24576, 40960 },
	{ "XP1_001", 16, 128, 128, 16384, 16384, 0 },
	{ "XP1_002", 16, 512, 512, 262144, 262144, 0 },
	{ "XP1_003", 8, 512, 512, 262144, 262144, 0 },
	{ "XP1_004", 4, 2048, 2048, 4194304, 4194304, 0 },
	{ "XP2_Factory", 0, 0, 0, 0, 0, 0 },
	{ "XP2_Office", 0, 0, 0, 0, 0, 0 },
	{ "XP2_Palace", 0, 0, 0, 0, 0, 0 },
	{ "XP2_Skybar", 0, 0, 0, 0, 0, 0 },
	{ "XP3_Alborz", 16, 512, 512, 262144, 262144, 0 },
	{ "XP3_Desert", 4, 2048, 2048, 4194304, 4194304, 0 },
	{ "XP3_Shield", 8, 1024, 1024, 1048576, 1048576, 0 },
	{ "XP3_Valley", 16, 512, 512, 262144, 262144, 0 },
	{ "XP4_FD", 16, 256, 256, 65536, 16384, 49152 },
	{ "XP4_Parl", 16, 512, 512, 262144, 32768, 229376 },
	{ "XP4_Quake", 4, 512, 512, 262144, 65536, 196608 },
	{ "XP4_Rubble", 16, 64, 64, 4096, 4096, 0 },
	{ "XP5_001", 16, 512, 512, 262144, 245760, 16384 },
	{ "XP5_002", 8, 1024, 1024, 1048576, 1048576, 0 },
	{ "XP5_003", 16, 512, 512, 262144, 262144, 0 },
	{ "XP5_004", 8, 1024, 1024, 1048576, 1048576, 0 },
};

struct TerrainPatchCensus {
	size_t terrains = 0;
	uint32_t patches = 0;
	uint32_t centre_hits = 0;
	uint32_t no_tile = 0;
	uint32_t straddles = 0;
	uint32_t non_centre = 0;
	float patch = 0.0f;
	uint32_t columns = 0;
	uint32_t rows = 0;
	size_t tiles = 0;
	std::vector<std::string> straddle_rows;
	std::vector<std::string> errors;
};

float terrain_mask_rect(const core::res::TerrainMaskTree &p_tree) {
	float side = p_tree.bounds[2] - p_tree.bounds[0];
	for (const core::res::TerrainMaskNode &n : p_tree.nodes) {
		for (const core::res::TerrainMaskRecord &r : n.records) {
			side = std::min(side, r.rect[2] - r.rect[0]);
		}
	}
	return side;
}

TerrainPatchCensus census_terrain_patches(const core::EbxResolver &p_db, const core::LevelMount &p_mount,
		const core::level::World &p_world, const LightMapSet &p_maps) {
	TerrainPatchCensus out;
	const auto ceil_div = [](float p_extent, float p_rect) {
		return uint32_t(std::max(1.0, std::ceil(double(p_extent) / double(p_rect) - 1e-6)));
	};
	for (const core::level::PlacedObject &object : p_world.objects) {
		if (object.kind != core::level::ObjectKind::Terrain) {
			continue;
		}
		++out.terrains;
		const std::optional<core::EbxInstance> asset = p_db.follow(object.entity.data(), "TerrainAsset");
		const std::optional<core::EbxValue> name = asset ? asset->get("Name") : std::nullopt;
		const std::optional<std::string_view> text = name ? name->as_str() : std::nullopt;
		if (!text || text->empty()) {
			out.errors.push_back("terrain object without an asset name");
			continue;
		}
		core::Result<std::pair<core::ResInfo, std::vector<uint8_t>>> terrain = p_mount.read_res(std::string(*text));
		if (!terrain) {
			out.errors.push_back(std::string(*text) + ": " + terrain.error().message);
			continue;
		}
		std::string tree_name;
		if (core::res::ResError e = core::res::terrain_streaming_tree_name(terrain->second, tree_name); !e.ok()) {
			out.errors.push_back(std::string(*text) + ": " + e.message());
			continue;
		}
		core::Result<std::pair<core::ResInfo, std::vector<uint8_t>>> tree_bytes = p_mount.read_res(tree_name);
		if (!tree_bytes) {
			out.errors.push_back(tree_name + ": " + tree_bytes.error().message);
			continue;
		}
		core::res::TerrainStreamingTree tree;
		if (core::res::ResError e = core::res::TerrainStreamingTree::parse(tree_bytes->second, tree); !e.ok()) {
			out.errors.push_back(tree_name + ": " + e.message());
			continue;
		}
		if (!tree.heightfield || tree.heightfield->nodes.empty() || !tree.mask) {
			out.errors.push_back(tree_name + ": no heightfield or mask");
			continue;
		}
		const core::res::TerrainMaskTree &mask = *tree.mask;
		const float mask_rect = terrain_mask_rect(mask);
		if (!(mask_rect > 0.0f)) {
			out.errors.push_back(tree_name + ": empty mask rect");
			continue;
		}
		const uint32_t split = 1u << kTerrainPatchSplits;
		const float patch = mask_rect / float(split);
		const core::res::HeightfieldNode &root = tree.heightfield->nodes.front();
		const float origin_x = root.bounds_min[0], origin_z = root.bounds_min[2];
		const float extent_x = root.bounds_max[0] - origin_x, extent_z = root.bounds_max[2] - origin_z;
		if (!(extent_x > 0.0f) || !(extent_z > 0.0f)) {
			out.errors.push_back(tree_name + ": empty terrain bounds");
			continue;
		}
		const uint32_t columns = ceil_div(extent_x, mask_rect) * split;
		const uint32_t rows = ceil_div(extent_z, mask_rect) * split;
		if (out.patch == 0.0f) {
			out.patch = patch;
			out.columns = columns;
			out.rows = rows;
		}
		const std::vector<core::res::EnlightenTerrainTile> *tiles = nullptr;
		if (p_maps.terrain >= 0 && size_t(p_maps.terrain) < p_maps.databases.size()) {
			tiles = &p_maps.databases[size_t(p_maps.terrain)].tiles;
		}
		out.tiles += tiles != nullptr ? tiles->size() : 0;
		const core::level::LevelTransform &t = object.transform;
		for (uint32_t z = 0; z < rows; ++z) {
			for (uint32_t x = 0; x < columns; ++x) {
				const float lx0 = origin_x + float(x) * patch, lz0 = origin_z + float(z) * patch;
				const float lx1 = lx0 + patch, lz1 = lz0 + patch;
				const core::Vec3 centre = t.transform_point({ 0.5f * (lx0 + lx1), 0.0f, 0.5f * (lz0 + lz1) });
				const int32_t chosen = terrain_tile_at(p_maps, centre.x, centre.z);
				++out.patches;
				if (chosen >= 0) {
					++out.centre_hits;
				} else {
					++out.no_tile;
				}
				const core::Vec3 corners[] = { t.transform_point({ lx0, 0.0f, lz0 }),
					t.transform_point({ lx1, 0.0f, lz0 }), t.transform_point({ lx0, 0.0f, lz1 }),
					t.transform_point({ lx1, 0.0f, lz1 }) };
				float bx0 = INFINITY, bz0 = INFINITY, bx1 = -INFINITY, bz1 = -INFINITY;
				for (const core::Vec3 &c : corners) {
					bx0 = std::min(bx0, c.x);
					bz0 = std::min(bz0, c.z);
					bx1 = std::max(bx1, c.x);
					bz1 = std::max(bz1, c.z);
				}
				size_t overlapping = 0;
				bool other = false;
				if (tiles != nullptr) {
					for (size_t i = 0; i < tiles->size(); ++i) {
						const core::res::EnlightenTerrainTile &tile = (*tiles)[i];
						if (bx1 > tile.min.x && bx0 < tile.max.x && bz1 > tile.min.z && bz0 < tile.max.z) {
							++overlapping;
							other = other || int32_t(i) != chosen;
						}
					}
				}
				if (overlapping > 1) {
					++out.straddles;
					if (other) {
						++out.non_centre;
					}
					if (out.straddle_rows.size() < 4) {
						char row[256];
						std::snprintf(row, sizeof(row), "cell (%u, %u) world AABB (%.2f, %.2f)..(%.2f, %.2f) -> tile %d",
								x, z, double(bx0), double(bz0), double(bx1), double(bz1), int(chosen));
						out.straddle_rows.emplace_back(row);
					}
				}
			}
		}
	}
	return out;
}

struct EdgeAssetCensus {
	std::string building;
	uint32_t max_instances = 0;
	size_t groups = 0;
	size_t uv_count = 0;
	size_t floats = 0;
	float min_uv = 0.0f;
	float max_uv = 0.0f;
};

struct EdgeLevelCensus {
	std::vector<EdgeAssetCensus> assets;
	std::map<std::string, size_t> placed;
	size_t placed_total = 0;
	size_t placed_slots = 0;
	size_t layer17_references = 0;
	size_t placed_in_subworlds = 0;
};

std::string edge_building_of(const core::EbxDb &p_db, const core::EbxInstance &p_entity) {
	const std::optional<core::EbxInstance> mesh = p_db.follow(p_entity.data(), "Mesh");
	if (!mesh) {
		return {};
	}
	const std::optional<std::string_view> path = p_db.name_of(mesh->partition().guid());
	if (!path) {
		return {};
	}
	std::string_view name = *path;
	if (const size_t slash = name.rfind('/'); slash != std::string_view::npos) {
		name.remove_prefix(slash + 1);
	}
	constexpr std::string_view suffix = "_destruction_mesh";
	if (name.ends_with(suffix)) {
		name.remove_suffix(suffix.size());
	}
	return std::string(name);
}

std::optional<std::array<float, 4>> ebx_vec4(const core::EbxValue &p_value) {
	const std::optional<core::EbxValue> x = p_value.get("x"), y = p_value.get("y"), z = p_value.get("z"),
			w = p_value.get("w");
	if (!x || !y || !z || !w) {
		return std::nullopt;
	}
	const std::optional<float> fx = x->as_f32(), fy = y->as_f32(), fz = z->as_f32(), fw = w->as_f32();
	if (!fx || !fy || !fz || !fw) {
		return std::nullopt;
	}
	return std::array<float, 4>{ *fx, *fy, *fz, *fw };
}

EdgeLevelCensus census_edges(const core::EbxDb &p_db, const core::level::World &p_world) {
	EdgeLevelCensus out;
	for (size_t i = 0; i < p_db.size(); ++i) {
		const core::EbxPartition &part = p_db.partition_at(i);
		if (p_db.name_at(i) == "levels/mp_007/mp_007/layer17_propslarge") {
			out.layer17_references = part.instances_of("ReferenceObjectData").size();
		}
		for (const core::EbxInstance &entity : part.instances_of("BreakableModelEntityData")) {
			EdgeAssetCensus row;
			row.building = edge_building_of(p_db, entity);
			if (row.building.empty()) {
				continue;
			}
			row.min_uv = 1.0e30f;
			row.max_uv = -1.0e30f;
			const std::optional<core::EbxInstance> light_map = p_db.follow(entity.data(), "EdgeModelLightMapData");
			if (light_map) {
				const std::optional<core::EbxValue> uvs_value = light_map->get("LightMapUvs");
				const core::OptionalEbxArray uvs = uvs_value ? uvs_value->as_array() : core::OptionalEbxArray();
				if (uvs) {
					row.uv_count = uvs->size();
					for (const core::EbxValue value : *uvs) {
						const std::optional<std::array<float, 4>> v = ebx_vec4(value);
						if (!v) {
							continue;
						}
						for (float c : *v) {
							row.min_uv = std::min(row.min_uv, c);
							row.max_uv = std::max(row.max_uv, c);
							++row.floats;
						}
					}
				}
			}
			std::vector<core::EbxInstance> pending = p_db.follow_all(entity.data(), "Components");
			for (size_t seen = 0; seen < 256 && !pending.empty(); ++seen) {
				const core::EbxInstance component = pending.back();
				pending.pop_back();
				if (component.is_a("EdgeModelComponentData")) {
					const std::optional<core::EbxValue> max_value = component.get("MaxInstanceCount");
					row.max_instances = max_value ? max_value->as_u32().value_or(0) : 0;
					const std::optional<core::EbxValue> meshes_value = component.get("RigidMeshes");
					const core::OptionalEbxArray meshes =
							meshes_value ? meshes_value->as_array() : core::OptionalEbxArray();
					row.groups = meshes ? meshes->size() : 0;
				}
				for (const core::EbxInstance &child : p_db.follow_all(component.data(), "Components")) {
					pending.push_back(child);
				}
			}
			out.assets.push_back(std::move(row));
		}
	}
	for (const core::level::PlacedObject &object : p_world.objects) {
		if (!object.entity.is_a("BreakableModelEntityData")) {
			continue;
		}
		const std::string building = edge_building_of(p_db, object.entity);
		if (!building.empty()) {
			++out.placed[building];
			++out.placed_total;
			if (object.subworld != 0) {
				++out.placed_in_subworlds;
			}
		}
	}
	for (const EdgeAssetCensus &asset : out.assets) {
		const auto at = out.placed.find(asset.building);
		if (at != out.placed.end()) {
			out.placed_slots += at->second * asset.max_instances;
		}
	}
	return out;
}

struct LevelCensus {
	std::string level;
	std::string error;
	std::array<bool, 6> settings{};
	GlobalProbe probe;
	LightMapSet maps;
	TerrainPatchCensus terrain_patches;
	size_t shared_keys = 0;
	std::vector<std::optional<LightMapEntry>> first_entries;
	EdgeLevelCensus edges;
};

LevelCensus census_level(const std::shared_ptr<core::Install> &p_install, const std::string &p_level) {
	LevelCensus out;
	out.level = p_level;
	core::Result<core::level::LevelInfo> info = core::level::level_info(*p_install, p_level);
	if (!info || info->modes.empty()) {
		out.error = "no level info or modes";
		return out;
	}
	core::Result<std::unique_ptr<core::level::LoadedLevel>> level =
			core::level::load_level(p_install, p_level, info->modes.front());
	if (!level) {
		out.error = level.error().message;
		return out;
	}
	core::Result<std::unique_ptr<core::level::World>> world = core::level::World::traverse(**level);
	if (!world) {
		out.error = world.error().message;
		return out;
	}
	const core::EbxPartition *settings = (*level)->db().partition_by_name(
			"levels/" + core::to_lower_ascii(p_level) + "/" + core::to_lower_ascii(p_level) + "/settings_win32");
	if (settings != nullptr) {
		for (const core::EbxInstance &s : settings->instances_of("EnlightenRuntimeSettings")) {
			const char *fields[] = { "Enable", "LightMapsEnable", "LightProbeEnable", "TerrainMapEnable",
				"LightProbeJobsEnable", "ForceDynamic" };
			for (size_t f = 0; f < 6; ++f) {
				const std::optional<core::EbxValue> v = s.get(fields[f]);
				out.settings[f] = (v ? v->as_bool() : std::nullopt).value_or(false);
			}
		}
	}
	core::Result<GlobalProbe> probe = read_global_probe((*level)->db(), **world, (*level)->mount());
	if (!probe) {
		out.error = probe.error().message;
		return out;
	}
	out.probe = std::move(*probe);
	core::Result<LightMapSet> maps = read_light_maps((*level)->db(), (*level)->mount(), out.probe);
	if (!maps) {
		out.error = maps.error().message;
		return out;
	}
	out.maps = std::move(*maps);
	out.terrain_patches = census_terrain_patches((*level)->db(), (*level)->mount(), **world, out.maps);
	using Key = std::pair<core::Guid, std::array<int64_t, 6>>;
	std::set<Key> seen;
	for (size_t d = 0; d < out.maps.databases.size(); ++d) {
		std::set<Key> own;
		for (const core::res::EnlightenMeshInstance &e : out.maps.databases[d].instances) {
			const auto k = [](float p_v) { return int64_t(100.0f * p_v + 0.4999f); };
			own.insert({ e.mesh,
					{ k(e.rows[3].x), k(e.rows[3].y), k(e.rows[3].z), k(e.rows[0].x), k(e.rows[1].y),
							k(e.rows[2].z) } });
		}
		for (const Key &k : own) {
			out.shared_keys += seen.insert(k).second ? 0 : 1;
		}
		const std::vector<core::res::EnlightenMeshInstance> &instances = out.maps.databases[d].instances;
		out.first_entries.push_back(instances.empty()
						? std::nullopt
						: match_light_map(out.maps, instances.front().mesh, placed_at(instances.front())));
	}
	if (p_level == "MP_007") {
		out.edges = census_edges((*level)->db(), **world);
	}
	return out;
}

}

TEST_SUITE("render-light-maps-unit") {
	TEST_CASE("render.light_maps.unit: a key takes the first database in list order that lists it, and an unpaired "
			  "winner gives no light map") {
		LightMapSet set;
		set.databases.push_back(database("first", true, 512, 1024));
		set.databases.push_back(database("second", true, 1024, 1024));
		set.databases[0].instances = { table_entry(1, 10.0f, 0.1f) };
		set.databases[1].instances = { table_entry(2, 20.0f, 0.2f), table_entry(1, 10.0f, 0.3f) };
		set.atlas = plan_light_map_atlas(set.databases);
		set.on = true;
		// SOURCE: notes R17-EN-lm-multi M2 and TV1: the key listed only in the later database takes that database's
		// entry; a key listed in both takes the first database's.
		const std::optional<LightMapEntry> only_second =
				match_light_map(set, set.databases[1].instances[0].mesh, placed_at(set.databases[1].instances[0]));
		REQUIRE(only_second.has_value());
		CHECK(*only_second == LightMapEntry{ 1, 0 });
		const std::optional<LightMapEntry> both =
				match_light_map(set, set.databases[0].instances[0].mesh, placed_at(set.databases[0].instances[0]));
		REQUIRE(both.has_value());
		CHECK(*both == LightMapEntry{ 0, 0 });
		// SOURCE: notes R15-EN-surfaces S1: a placement 1 cm off the entry is another key.
		core::level::LevelTransform moved = placed_at(set.databases[1].instances[0]);
		moved.trans.x += 0.01f;
		CHECK_FALSE(match_light_map(set, set.databases[1].instances[0].mesh, moved).has_value());
		// SOURCE: notes R17-EN-lm-multi M4 and TV2: the first database lists the key but has no textures, so the
		// draw takes its probe even though the second database has textures.
		LightMapSet unpaired = set;
		unpaired.databases[0] = database("first", false, 0, 0);
		unpaired.databases[0].instances = set.databases[0].instances;
		unpaired.atlas = plan_light_map_atlas(unpaired.databases);
		CHECK_FALSE(match_light_map(
				unpaired, unpaired.databases[0].instances[0].mesh, placed_at(unpaired.databases[0].instances[0]))
						.has_value());
		CHECK(match_light_map(unpaired, unpaired.databases[1].instances[0].mesh,
					  placed_at(unpaired.databases[1].instances[0])) == LightMapEntry{ 1, 0 });
		CHECK(unpaired.atlas.rects.size() == 2);
		CHECK_FALSE(unpaired.atlas.rects[0].has_value());
	}

	TEST_CASE("render.light_maps.unit: an atlas fetch clamped to its database's edge texel centres equals a clamp "
			  "sampler's fetch of that database's own map") {
		std::vector<LightMapDatabase> databases{ database("a", true, 8, 16), database("b", true, 16, 16) };
		const LightMapAtlas atlas = plan_light_map_atlas(databases);
		CHECK(atlas.width == 16);
		CHECK(atlas.height == 32);
		REQUIRE(atlas.rects.size() == 2);
		REQUIRE(atlas.rects[1].has_value());
		CHECK(atlas.rects[1]->y == 16);
		std::vector<LightMapImages> images(2);
		images[0].luma = pattern(8, 16, 7);
		images[1].luma = pattern(16, 16, 11);
		const LightMapImage packed = pack_light_map_atlas(atlas, images, &LightMapImages::luma);
		const float probes[] = { -0.3f, 0.0f, 0.01f, 0.031f, 0.5f, 0.77f, 0.99f, 1.0f, 1.4f };
		float worst = 0.0f;
		for (size_t d = 0; d < 2; ++d) {
			const std::array<float, 4> clamp = atlas_clamp(*atlas.rects[d], atlas);
			for (float u : probes) {
				for (float v : probes) {
					const std::array<float, 2> at = atlas_uv(*atlas.rects[d], atlas, u, v);
					const std::array<float, 4> got = sample_light_map_clamped(packed, at[0], at[1], clamp);
					const std::array<float, 4> want = sample_light_map(images[d].luma, u, v);
					for (size_t c = 0; c < 4; ++c) {
						worst = std::max(worst, std::fabs(got[c] - want[c]));
					}
				}
			}
		}
		std::printf("render.light_maps.unit atlas against own-map clamp fetch: worst difference %.3g\n", double(worst));
		CHECK(worst <= 2e-6f);
	}

	TEST_CASE("render.light_maps.unit: the terrain takes the first database with tiles and its four maps, in atlas "
			  "space") {
		LightMapSet set;
		set.databases.push_back(database("no_tiles", true, 512, 512));
		set.databases.push_back(database("tiled", true, 256, 512));
		core::res::EnlightenTerrainTile tile;
		tile.min = { -10.0f, 0.0f, -10.0f };
		tile.max = { 10.0f, 5.0f, 10.0f };
		tile.uv_transform = { 0.5f, 0.0f, 0.0f, 0.25f };
		tile.uv_translation = { 0.25f, 0.5f };
		set.databases[1].tiles = { tile };
		set.atlas = plan_light_map_atlas(set.databases);
		set.terrain = 1;
		const std::vector<std::array<float, 4>> texels = terrain_tile_texels(set);
		REQUIRE(texels.size() == kTerrainTileTexels);
		const std::array<float, 2> want =
				atlas_uv(*set.atlas.rects[1], set.atlas, 0.5f * 0.3f + 0.25f, 0.25f * 0.6f + 0.5f);
		CHECK(texels[1][0] * 0.3f + texels[1][1] * 0.6f + texels[2][0] == doctest::Approx(want[0]));
		CHECK(texels[1][2] * 0.3f + texels[1][3] * 0.6f + texels[2][1] == doctest::Approx(want[1]));
		const std::array<float, 4> clamp = terrain_light_clamp(set);
		CHECK(clamp[1] == doctest::Approx((512.0f + 0.5f) / 1024.0f));
		CHECK(clamp[2] == doctest::Approx((256.0f - 0.5f) / 512.0f));
	}
}

TEST_SUITE("render-edge-light-map-unit") {
	TEST_CASE("render.edge_light_map.unit: a facade edge decoration's two light-map UVs and blended irradiance follow "
			  "notes R19-MT-edgedec TV1/TV3") {
		// SOURCE: notes R19-MT-edgedec TV1: MP_007 storeroom_01's table entry and LightMapUvs[0], pair order
		// (x, y) = UV0/I_0 and (z, w) = UV1/I_1.
		core::res::EnlightenMeshInstance building;
		building.uv_transform = { 0.058594f, 0.0f, 0.0f, 0.035156f };
		building.uv_translation = { 0.890625f, 0.0f };
		const core::res::Vec4 light_map_uvs{ 0.29006487f, 0.51813227f, 0.77659655f, 0.4720397f };
		CHECK(edge_light_map_uv_bits(building, light_map_uvs) ==
				std::array<uint16_t, 4>{ 0x3B43, 0x24AA, 0x3B7D, 0x2440 });
		const EdgeLightMapUvs uvs = edge_light_map_uvs(building, light_map_uvs);
		CHECK(uvs.first[0] == core::res::half_to_f32(0x3B43));
		CHECK(uvs.first[1] == core::res::half_to_f32(0x24AA));
		CHECK(uvs.second[0] == core::res::half_to_f32(0x3B7D));
		CHECK(uvs.second[1] == core::res::half_to_f32(0x2440));
		CHECK(uvs.first[0] == doctest::Approx(0.90771484f));
		CHECK(uvs.first[1] == doctest::Approx(0.01821899f));
		CHECK(uvs.second[0] == doctest::Approx(0.93603516f));
		CHECK(uvs.second[1] == doctest::Approx(0.01660156f));
		// SOURCE: notes R19-MT-edgedec TV2: binary16 round-to-nearest-even in the normal range, subnormal step and
		// largest finite; the engine converter matches IEEE RNE for shipped UV/matrix ranges.
		const auto float_from_bits = [](uint32_t p_bits) { return std::bit_cast<float>(p_bits); };
		CHECK(core::res::half_bits(float_from_bits(0x3F801000u)) == 0x3C00);
		CHECK(core::res::half_bits(float_from_bits(0x3F803000u)) == 0x3C02);
		CHECK(core::res::half_bits(std::ldexp(1.0f, -15)) == 0x0200);
		CHECK(core::res::half_bits(std::ldexp(1.0f, -24)) == 0x0001);
		CHECK(core::res::half_bits(-0.0f) == 0x8000);
		CHECK(core::res::half_bits(65504.0f) == 0x7BFF);
		CHECK(core::res::half_bits(65520.0f) == 0x7C00);
		CHECK(core::res::round_to_half(1.0f + 1.0f / 2048.0f) == 1.0f);
		CHECK(core::res::round_to_half(1.0f + 3.0f / 2048.0f) == 1.0f + 2.0f / 1024.0f);
		CHECK(core::res::round_to_half(3.0e-8f) == std::ldexp(1.0f, -24));
		CHECK(core::res::round_to_half(65504.0f) == 65504.0f);
		// SOURCE: notes R19-MT-edgedec checker: the engine converter's subnormal tie+epsilon deviation gives 0x0200
		// while this helper is exact IEEE RNE (0x0201) and shipped data is unaffected.
		CHECK(core::res::half_bits(float_from_bits(0x38002001u)) == 0x0201);
		// SOURCE: notes R19-MT-edgedec TV1/TV3: the samples' decode and the blend at w = 1, 0.5 and 0.
		const std::array<float, 3> first = edge_irradiance(0.058437f, { 0.33278f, 0.31820f, 0.0f, 0.0f });
		const std::array<float, 3> second = edge_irradiance(0.015860f, { 0.32941f, 0.33333f, 0.0f, 0.0f });
		const std::array<float, 3> want_first{ 0.29751f, 0.32633f, 0.31115f },
				want_second{ 0.08459f, 0.08558f, 0.08359f }, want_half{ 0.19105f, 0.20595f, 0.19737f };
		const std::array<float, 3> half = edge_blend(first, second, 0.5f);
		for (size_t c = 0; c < 3; ++c) {
			CHECK(first[c] == doctest::Approx(want_first[c]).epsilon(1e-4));
			CHECK(second[c] == doctest::Approx(want_second[c]).epsilon(1e-4));
			CHECK(half[c] == doctest::Approx(want_half[c]).epsilon(1e-4));
			CHECK(edge_blend(first, second, 1.0f)[c] == first[c]);
			CHECK(edge_blend(first, second, 0.0f)[c] == second[c]);
		}
		// SOURCE: notes R19-MT-edgedec TV1/TV3: w = 1 (Color0.x = 255) gives E = I_0 and target 3 rgb
		// (0.8621, 0.9456, 0.9016) with alpha 11 / 255.
		const std::array<float, 4> rgbm = target3_rgbm(first);
		CHECK(rgbm[3] == doctest::Approx(11.0f / 255.0f));
		for (size_t c = 0; c < 3; ++c) {
			CHECK(rgbm[c] == doctest::Approx(std::array<float, 3>{ 0.8621f, 0.9456f, 0.9016f }[c]).epsilon(3e-3));
		}
		const std::array<float, 3> stored = target3_round_trip(first);
		for (size_t c = 0; c < 3; ++c) {
			CHECK(stored[c] ==
					doctest::Approx(std::array<float, 3>{ 0.8621f, 0.9456f, 0.9016f }[c] * 11.0f / 255.0f * 8.0f)
							.epsilon(3e-3));
		}
	}

	TEST_CASE("render.edge_light_map.unit: the edge weight is Color0.x and the RGBM multiplier rounds up with a "
			  "1e-6 floor, so zero radiance has alpha 1/255 (notes R19-MT-edgedec TV4 and checker)") {
		// SOURCE: notes R19-MT-edgedec TV4 is synthetic: Color0 bytes (128, 200, 0, 0) give w = 128 / 255.
		const float weight = float(128) / 255.0f;
		CHECK(weight == doctest::Approx(0.5019608f));
		const std::array<float, 3> first{ 1.0f, 1.0f, 1.0f }, second{ 0.5f, 0.5f, 0.5f };
		const std::array<float, 3> e = edge_blend(first, second, weight);
		for (float channel : e) {
			CHECK(channel == doctest::Approx(0.750980f).epsilon(1e-5));
		}
		const std::array<float, 4> rgbm = target3_rgbm(e);
		const float m = 24.0f / 255.0f;
		for (size_t c = 0; c < 3; ++c) {
			CHECK(rgbm[c] == doctest::Approx((0.7509804f / 8.0f) / m).epsilon(1e-4));
		}
		CHECK(rgbm[3] == doctest::Approx(m));
		// SOURCE: notes R19-MT-edgedec D4/checker: m = ceil(255 x min(1, max(E / 8, 1e-6))) / 255.
		const std::array<float, 4> ceiling = target3_rgbm({ 0.36f, 0.36f, 0.36f });
		CHECK(ceiling[3] == doctest::Approx(12.0f / 255.0f));
		const std::array<float, 4> zero = target3_rgbm({ 0.0f, 0.0f, 0.0f });
		CHECK(zero[3] == doctest::Approx(1.0f / 255.0f));
		CHECK(zero[0] == 0.0f);
		CHECK(zero[1] == 0.0f);
		CHECK(zero[2] == 0.0f);
		const std::array<float, 4> tiny = target3_rgbm({ 1.0e-9f, 0.0f, 0.0f });
		CHECK(tiny[3] == doctest::Approx(1.0f / 255.0f));
		CHECK(std::isfinite(tiny[0]));
		CHECK(tiny[0] >= 0.0f);
		const std::array<float, 4> full = target3_rgbm({ 8.0f, 8.0f, 8.0f });
		CHECK(full[3] == doctest::Approx(1.0f));
		CHECK(full[0] == doctest::Approx(1.0f));
	}

	TEST_CASE("render.edge_light_map.unit: the runtime table marks one byte per active id and the slot packer writes "
			  "the TV3/TV5/TV6 halves and gates") {
		// SOURCE: notes R19-MT-edgedec TV5: pair (start 2, length 3) over id map positions 2..4 holding
		// [7, 9, 7] marks ids 7 and 9 in the 1024-byte byte-per-id mask; groups 0 and 3 each emit one record.
		EdgeModelTable table;
		table.transforms.resize(10);
		table.transforms[7].quaternion = { 0.0f, 0.0f, 0.0f, 1.0f };
		table.transforms[7].translation = { 7.0f, 0.0f, 0.0f, 0.0f };
		table.transforms[9].quaternion = { 0.0f, 0.0f, 0.0f, 1.0f };
		table.transforms[9].translation = { 9.0f, 0.0f, 0.0f, 0.0f };
		table.id_map = { 0, 1, 7, 9, 7 };
		table.group_ends = { 8, 9, 9, 10 };
		const EdgeActiveRange range{ 2, 3 };
		const EdgeActiveMask mask = edge_active_mask(table, { &range, 1 });
		CHECK(mask[7] == 1);
		CHECK(mask[9] == 1);
		size_t marked = 0;
		for (uint8_t byte : mask) {
			marked += byte != 0 ? 1 : 0;
		}
		CHECK(marked == 2);
		const std::array<core::res::Vec4, 10> raw_uvs{};
		const EdgeListResult listed = edge_list_active(table, raw_uvs, { &range, 1 });
		REQUIRE(listed.records.size() == 2);
		CHECK(listed.records[0].group == 0);
		CHECK(listed.records[0].translation[0] == 7.0f);
		CHECK(listed.records[1].group == 3);
		CHECK(listed.records[1].translation[0] == 9.0f);
		CHECK(listed.group_counts == std::vector<uint32_t>{ 1, 0, 0, 1 });
		const EdgeListResult empty = edge_list_active(table, raw_uvs, {});
		CHECK(empty.records.empty());
		CHECK(empty.group_counts == std::vector<uint32_t>{ 0, 0, 0, 0 });
		CHECK(sizeof(EdgeListerRecord) == kEdgeRecordBytes);
		// SOURCE: notes R19-MT-edgedec TV3: identity rotation, translation (1, 2, -3), UV halfs of TV1 give the
		// 32-byte slot; a null light-map transform leaves the four UV halfs zero.
		core::res::EnlightenMeshInstance building;
		building.uv_transform = { 0.058594f, 0.0f, 0.0f, 0.035156f };
		building.uv_translation = { 0.890625f, 0.0f };
		EdgeModelTable single;
		EdgeCompactTransform entry;
		entry.quaternion = { 0.0f, 0.0f, 0.0f, 1.0f };
		entry.translation = { 1.0f, 2.0f, -3.0f, 0.0f };
		single.transforms = { entry };
		single.id_map = { 0 };
		single.group_ends = { 1 };
		const std::array<core::res::Vec4, 1> tv1{ core::res::Vec4{ 0.29006487f, 0.51813227f, 0.77659655f, 0.4720397f } };
		const EdgeActiveRange one{ 0, 1 };
		const EdgeListResult one_listed = edge_list_active(single, tv1, { &one, 1 });
		REQUIRE(one_listed.records.size() == 1);
		CHECK(one_listed.records[0].translation == std::array<float, 4>{ 1.0f, 2.0f, -3.0f, 1.0f });
		CHECK(one_listed.records[0].rotation[0] == 1.0f);
		CHECK(one_listed.records[0].rotation[5] == 1.0f);
		CHECK(one_listed.records[0].rotation[10] == 1.0f);
		CHECK(one_listed.records[0].rotation[1] == 0.0f);
		CHECK(one_listed.records[0].light_map_uvs == tv1[0]);
		const EdgeSlot slot = edge_pack_slot(one_listed.records[0], &building);
		const EdgeSlot want_slot{ 0x3C00, 0x0000, 0x0000, 0x3C00, 0x0000, 0x3C00, 0x0000, 0x4000, 0x0000, 0x0000,
			0x3C00, 0xC200, 0x3B43, 0x24AA, 0x3B7D, 0x2440 };
		CHECK(slot == want_slot);
		const EdgeSlot no_light_map = edge_pack_slot(one_listed.records[0], nullptr);
		CHECK(std::equal(slot.begin(), slot.begin() + 12, no_light_map.begin()));
		for (size_t i = 12; i < 16; ++i) {
			CHECK(no_light_map[i] == 0);
		}
		// SOURCE: notes R19-MT-edgedec TV6 and D5: the slot limit is 2048 against the shared accumulator; overflow
		// rejects the whole building without changing the accumulator.
		EdgeSlotBudget budget{ 2000, kEdgeModelMaxVisibleInstanceCountDefault };
		CHECK(budget.limit == 2048);
		CHECK_FALSE(edge_slot_budget_commit(budget, 147));
		CHECK(budget.used == 2000);
		CHECK(edge_slot_budget_commit(budget, 48));
		CHECK(budget.used == 2048);
		EdgeSlotBudget other{};
		CHECK(edge_slot_budget_commit(other, 2048));
		CHECK_FALSE(edge_slot_budget_commit(other, 1));
		CHECK(other.used == 2048);
		// SOURCE: notes R19-MT-edgedec checker: MP_007's 29 placed buildings total 2516 slots if all active, above
		// one view's 2048-slot limit.
		EdgeSlotBudget mp007_view{};
		CHECK_FALSE(edge_slot_budget_commit(mp007_view, 2516));
		CHECK(mp007_view.used == 0);
		// SOURCE: notes R19-MT-edgedec D5/checker: StaticModelEnable, EdgeModelsEnable, view-mask intersection with
		// non-state-1 job views, camera distance <= EdgeModelViewDistance (50 m) and a non-null render set.
		EdgeVisibility visible;
		visible.static_model_enable = true;
		visible.edge_models_enable = true;
		visible.building_view_mask = 2;
		visible.job_views = 3;
		visible.camera_distance = 50.0f;
		visible.render_set = true;
		CHECK(visible.view_distance == 50.0f);
		CHECK(edge_building_draws(visible));
		EdgeVisibility failed = visible;
		failed.static_model_enable = false;
		CHECK_FALSE(edge_building_draws(failed));
		failed = visible;
		failed.edge_models_enable = false;
		CHECK_FALSE(edge_building_draws(failed));
		failed = visible;
		failed.building_view_mask = 4;
		CHECK_FALSE(edge_building_draws(failed));
		failed = visible;
		failed.camera_distance = 50.001f;
		CHECK_FALSE(edge_building_draws(failed));
		failed = visible;
		failed.render_set = false;
		CHECK_FALSE(edge_building_draws(failed));
		failed = visible;
		failed.view_distance = 80.0f;
		failed.camera_distance = 75.0f;
		CHECK(edge_building_draws(failed));
	}

	TEST_CASE("render.edge_light_map.unit: the destruction packfile parser locates GlobalDecorationData with the "
			  "bounded virtual-fixup table and rejects malformed copies, and the active entries build the mask") {
		constexpr const char *kDecorationClassName = "hkdDecorateFractureFaceActionGlobalDecorationData";
		const auto align16 = [](uint32_t p_x) { return (p_x + 15u) & ~uint32_t(15u); };
		const auto build = [&](uint32_t p_terminator_bytes, bool p_has_class, bool p_bad_pad, bool p_bad_map,
								   bool p_bad_ends, uint32_t p_layout) {
			const uint32_t kPrefix = 0x10, kData = 0x200, kClassnames = 0x100, kGroups = 2, kCount = 3;
			const uint32_t kObject = 0x20;
			const uint32_t kTemplates = align16(kObject + 0x5c);
			const uint32_t kRaw = align16(kTemplates + 4 * kGroups);
			const uint32_t kMap = kRaw + 32 * kCount;
			const uint32_t kEnds = align16(kMap + 2 * kCount);
			std::string classnames;
			const uint32_t hk_offset = uint32_t(classnames.size()) + 5;
			classnames += std::string(4, '\0');
			classnames += char(0x09);
			classnames += "hkClass";
			classnames.push_back('\0');
			const uint32_t deco_offset = uint32_t(classnames.size()) + 5;
			classnames += std::string(4, '\0');
			classnames += char(0x09);
			classnames += kDecorationClassName;
			classnames.push_back('\0');
			const uint32_t full_end = kEnds + 2 * kGroups;
			const uint32_t vf = align16(full_end + 0x10);
			const uint32_t entries = p_has_class ? 2u : 1u;
			const uint32_t bound = vf + 12 * entries + p_terminator_bytes;
			std::vector<uint8_t> payload(kPrefix + kData + bound + 0x20, 0);
			const auto put32 = [&](size_t p_at, uint32_t p_v) {
				for (int i = 0; i < 4; ++i) {
					payload[p_at + size_t(i)] = uint8_t((p_v >> (8 * i)) & 0xFFu);
				}
			};
			const auto put16 = [&](size_t p_at, uint16_t p_v) {
				payload[p_at] = uint8_t(p_v & 0xFFu);
				payload[p_at + 1] = uint8_t((p_v >> 8) & 0xFFu);
			};
			const auto putf = [&](size_t p_at, float p_v) {
				uint32_t bits = 0;
				std::memcpy(&bits, &p_v, 4);
				put32(p_at, bits);
			};
			const size_t p = kPrefix;
			put32(p + 0x00, 0x57e0e057u);
			put32(p + 0x04, 0x10c0c010u);
			put32(p + 0x0c, 8);
			put32(p + 0x10, p_layout);
			put32(p + 0x14, 3);
			put32(p + 0x18, 2);
			put32(p + 0x20, 0);
			put32(p + 0x24, 0x4b);
			std::memcpy(payload.data() + p + 0x28, "hk_2010.2.0-r1", 14);
			payload[p + 0x36] = 0;
			payload[p + 0x37] = 0xff;
			put32(p + 0x3c, 0xffffffffu);
			const auto section = [&](uint32_t p_index, const char *p_tag, int32_t p_start, int32_t p_virtual,
									 int32_t p_exports, int32_t p_imports, int32_t p_end) {
				const size_t at = p + 0x40 + p_index * 0x30;
				std::memcpy(payload.data() + at, p_tag, std::strlen(p_tag));
				put32(at + 20, uint32_t(p_start));
				put32(at + 24, 0);
				put32(at + 28, 0);
				put32(at + 32, uint32_t(p_virtual));
				put32(at + 36, uint32_t(p_exports));
				put32(at + 40, uint32_t(p_imports));
				put32(at + 44, uint32_t(p_end));
			};
			// SOURCE: notes R21-MT-edgedraw checker: section fields are absolute data start relative to the packfile
			// then table offsets relative to that section's data start, so classnames end at start + end.
			const uint32_t class_end =
					uint32_t(5 + std::strlen("hkClass") + 1 + 5 + std::strlen(kDecorationClassName) + 1);
			section(0, "__classnames__", kClassnames, 0, 0, 0, int32_t(align16(class_end)));
			section(1, "__types__", 0, 0, 0, 0, 0);
			section(2, "__data__", kData, int32_t(vf), int32_t(bound), int32_t(bound), int32_t(bound));
			std::memcpy(payload.data() + p + kClassnames, classnames.data(), classnames.size());
			std::memset(payload.data() + p + kClassnames + classnames.size(), 0xff, 8);
			const size_t o = p + kData + kObject;
			put32(o + 0x08, 0);
			put32(o + 0x0c, kGroups);
			put32(o + 0x10, 0x80000000u | kGroups);
			put32(o + 0x14, 0);
			put32(o + 0x18, 0);
			put32(o + 0x1c, 0x80000000u);
			put32(o + 0x20, 0);
			put32(o + 0x24, kCount);
			put32(o + 0x28, 0x80000000u | kCount);
			put32(o + 0x2c, 0);
			put32(o + 0x30, 0);
			put32(o + 0x34, 0x80000000u);
			put32(o + 0x38, 0);
			put32(o + 0x3c, 0);
			put32(o + 0x40, 0x80000000u);
			put32(o + 0x44, 0);
			put32(o + 0x48, kCount);
			put32(o + 0x4c, 0x80000000u | kCount);
			put32(o + 0x50, 0);
			put32(o + 0x54, kGroups);
			put32(o + 0x58, 0x80000000u | kGroups);
			const size_t raw = p + kData + kRaw;
			for (uint32_t i = 0; i < kCount; ++i) {
				putf(raw + i * 32 + 0, 0.0f);
				putf(raw + i * 32 + 4, 0.0f);
				putf(raw + i * 32 + 8, 0.0f);
				putf(raw + i * 32 + 12, 1.0f);
				putf(raw + i * 32 + 16, float(i + 1));
				putf(raw + i * 32 + 20, float(i + 4));
				putf(raw + i * 32 + 24, float(i + 7));
				putf(raw + i * 32 + 28, 1.0f);
			}
			const uint16_t map[3] = { p_bad_map ? uint16_t(1) : uint16_t(2), 1, 0 };
			for (uint32_t i = 0; i < 3; ++i) {
				put16(p + kData + kMap + i * 2, map[i]);
			}
			put16(p + kData + kEnds, 2);
			put16(p + kData + kEnds + 2, p_bad_ends ? uint16_t(2) : uint16_t(3));
			if (p_bad_pad) {
				payload[p + kData + kObject + 0x5c] = 1;
			}
			const size_t v = p + kData + vf;
			put32(v + 0, 0x10);
			put32(v + 4, 0);
			put32(v + 8, hk_offset);
			if (p_has_class) {
				put32(v + 12, kObject);
				put32(v + 16, 0);
				put32(v + 20, deco_offset);
			}
			if (p_terminator_bytes >= 4) {
				put32(v + 12 * entries, 0xffffffffu);
			}
			if (p_terminator_bytes >= 8) {
				put32(v + 12 * entries + 4, 0xffffffffu);
			}
			return payload;
		};
		const std::vector<uint8_t> none = build(0, true, false, false, false, 0x01000104u);
		EdgeDecorationSource source;
		core::Result<EdgeModelTable> parsed = parse_edge_decoration(core::res::Bytes(none.data(), none.size()), &source);
		REQUIRE(parsed.ok());
		CHECK(source.prefix == 0x10);
		CHECK(source.object == 0x20);
		CHECK(parsed->transforms.size() == 3);
		CHECK(parsed->group_ends == std::vector<uint16_t>{ 2, 3 });
		CHECK(parsed->id_map == std::vector<uint16_t>{ 2, 1, 0 });
		CHECK(parsed->transforms[2].translation[0] == 3.0f);
		const std::vector<uint8_t> single = build(4, true, false, false, false, 0x01000104u);
		CHECK(parse_edge_decoration(core::res::Bytes(single.data(), single.size())).ok());
		const std::vector<uint8_t> twice = build(8, true, false, false, false, 0x01000104u);
		CHECK(parse_edge_decoration(core::res::Bytes(twice.data(), twice.size())).ok());
		const std::vector<uint8_t> no_class = build(0, false, false, false, false, 0x01000104u);
		CHECK_FALSE(parse_edge_decoration(core::res::Bytes(no_class.data(), no_class.size())).ok());
		const std::vector<uint8_t> bad_layout = build(0, true, false, false, false, 0x01000108u);
		CHECK_FALSE(parse_edge_decoration(core::res::Bytes(bad_layout.data(), bad_layout.size())).ok());
		const std::vector<uint8_t> bad_pad = build(0, true, true, false, false, 0x01000104u);
		CHECK_FALSE(parse_edge_decoration(core::res::Bytes(bad_pad.data(), bad_pad.size())).ok());
		const std::vector<uint8_t> bad_map = build(0, true, false, true, false, 0x01000104u);
		CHECK_FALSE(parse_edge_decoration(core::res::Bytes(bad_map.data(), bad_map.size())).ok());
		const std::vector<uint8_t> bad_ends = build(0, true, false, false, true, 0x01000104u);
		CHECK_FALSE(parse_edge_decoration(core::res::Bytes(bad_ends.data(), bad_ends.size())).ok());
		CHECK_FALSE(parse_edge_decoration(core::res::Bytes(none.data(), 64)).ok());
		EdgeModelTable table;
		table.id_map = { 0, 1, 7, 9, 7 };
		table.transforms.resize(10);
		table.group_ends = { 8, 10 };
		EdgeActiveEntry entries[2];
		entries[0].present = true;
		entries[0].pairs = { EdgeActiveRange{ 2, 3 } };
		const EdgeActiveMask mask = edge_active_mask_entries(table, entries);
		CHECK(mask[7] == 1);
		CHECK(mask[9] == 1);
		CHECK(mask[0] == 0);
		CHECK(edge_active_ranges(entries) == std::vector<EdgeActiveRange>{ EdgeActiveRange{ 2, 3 } });
		CHECK(edge_transition_clears_entry(0));
		CHECK_FALSE(edge_transition_clears_entry(1));
		CHECK(edge_transition_clears_entry(2));
		const EdgeActiveRange wrapped{ 65530, 10 };
		const EdgeActiveMask wrapped_mask = edge_active_mask(table, { &wrapped, 1 });
		CHECK(wrapped_mask[7] == 0);
		CHECK(wrapped_mask[9] == 0);
		CHECK_FALSE(edge_clear_active_entry(entries, 2, 1));
		CHECK(edge_clear_active_entry(entries, 2, 0));
		CHECK_FALSE(entries[0].present);
	}
}

TEST_SUITE("render-sky-visibility-unit") {
	TEST_CASE("render.sky_visibility.unit: the stored sky visibility weighs the sky and custom envmaps as notes "
			  "R17-EN-skyvis's MP_007 vectors") {
		// SOURCE: notes R17-EN-skyvis data fields and test vectors: MP_007's SkyVisibilityExponent 0.2,
		// SkyEnvmapShadowScale 0.2, SkyEnvmap8BitTexScale 0.25; v stored in 8 bits.
		EnvmapParams mp007;
		mp007.custom_scale = 1.0f;
		mp007.exponent = 0.2f;
		mp007.shadow_scale = 0.2f;
		mp007.envmap_8bit_scale = 0.25f;
		const struct {
			const char *pixel;
			float v;
			int stored;
			float p, lit, shadowed, custom;
		} rows[] = {
			{ "rock V2", 0.3597f, 92, 0.81555f, 3.26219f, 0.65244f, 0.18445f },
			{ "bark toward the sun", 0.53684f, 137, 0.88315f, 3.53261f, 0.70652f, 0.11685f },
			{ "bark away from the sun", 0.55056f, 140, 0.88699f, 3.54795f, 0.70959f, 0.11301f },
			{ "bark up", 0.97474f, 249, 0.99525f, 3.98100f, 0.79620f, 0.00475f },
			{ "terrain", 1.0f, 255, 1.0f, 4.0f, 0.8f, 0.0f },
			{ "global probe up", 1.1547f, 255, 1.0f, 4.0f, 0.8f, 0.0f },
			{ "leaf", 0.0f, 0, 0.0f, 0.0f, 0.0f, 1.0f },
		};
		for (const auto &r : rows) {
			CAPTURE(r.pixel);
			const float stored = target2_store(r.v);
			CHECK(stored == float(r.stored) / 255.0f);
			const SkyEnvmapWeights lit = sky_envmap_weights(stored, 1.0f, mp007);
			const SkyEnvmapWeights shadowed = sky_envmap_weights(stored, 0.0f, mp007);
			CHECK(lit.sky == doctest::Approx(r.lit).epsilon(2e-5));
			CHECK(shadowed.sky == doctest::Approx(r.shadowed).epsilon(2e-5));
			CHECK(lit.custom == doctest::Approx(r.custom).epsilon(1e-4));
			CHECK(1.0f - lit.custom == doctest::Approx(r.p).epsilon(2e-5));
		}
		// SOURCE: notes R17-EN-skyvis W2 and R15-EN-object-probe TV1: the tree's probe O row gives the bark rows' v.
		const core::res::EnlightenProbe tree{ { { 0.015073f, 0.051068f, -0.017849f, 0.163200f },
				{ 0.007019f, 0.046625f, 0.013033f, 0.176967f }, { 0.002438f, 0.082656f, 0.042652f, 0.139988f },
				{ -0.010646f, 0.431044f, -0.000943f, 0.543700f } } };
		CHECK(probe_sky_visibility(tree, { 0.7071f, 0.0f, -0.7071f }) == doctest::Approx(0.53684f).epsilon(1e-4));
		CHECK(probe_sky_visibility(tree, { -0.7071f, 0.0f, 0.7071f }) == doctest::Approx(0.55056f).epsilon(1e-4));
		CHECK(probe_sky_visibility(tree, { 0.0f, 1.0f, 0.0f }) == doctest::Approx(0.97474f).epsilon(1e-4));
		// SOURCE: notes R17-EN-skyvis C: the shader constant is (CustomEnvmapScale, CustomEnvmapAmbient,
		// SkyVisibilityExponent, SkyEnvmapShadowScale).
		CHECK(envmap_params_global(mp007) == std::array<float, 4>{ 1.0f, 0.0f, 0.2f, 0.2f });
		const std::string surface = surface_light_fragment(kSurfaceLightNormal, true);
		CHECK(surface.find(sky_visibility_radiance(
					  "bf3_sl_v", "bf3_target3(bf3_sl_e) * bf3_sl_w", "bf3_sl_n", "0.0")) != std::string::npos);
		CHECK(surface_light_map_branch().find(std::string("bf3_sl_v = texture(") + std::string(kLightMapSkyGlobal)) !=
				std::string::npos);
		// SOURCE: notes R17-EN-skyvis W2: the O row is the fourth row of the same probe record as the R, G and B rows.
		CHECK(surface.find("bf3_sl_own ? " + std::string(kObjectProbeSkyInstance) + " : " +
					  std::string(kShProbeSkyGlobal) + ", bf3_sl_n1)") != std::string::npos);
		const std::string radiance = sky_visibility_radiance("v", "e", "n", "k");
		CHECK(radiance.find("RADIANCE = vec4(0.0, 0.0, 0.0, 1.0);") != std::string::npos);
		CHECK(radiance.find("bf3_env_sky = vec3(bf3_specular) * (bf3_sv_p * " +
					  std::string(kSkyEnvmapScaleGlobal) + ") * bf3_sv_sky;") != std::string::npos);
		CHECK(radiance.find("bf3_env_custom = vec3(bf3_specular) * ((1.0 - bf3_sv_p) * (e + " +
					  std::string(kEnvmapParamsGlobal) + ".y) * " + std::string(kEnvmapParamsGlobal) +
					  ".x * bf3_sv_ch);") != std::string::npos);
		CHECK(radiance.find("bf3_env_sky = vec3(bf3_specular) * " + std::string(kSkyEnvmapScaleGlobal) +
					  " * bf3_sv_sky;") != std::string::npos);
		CHECK(radiance.find(std::string(kSkyVisibilityPassGlobal) + " > 0.5") != std::string::npos);
		// SOURCE: notes R18-EN-skyenvmap TV3: stored v = 92/255, p = 0.81555; sh = 0.5 and cloud factor 0.4 give
		// f = 0.2 + 0.8 x 0.2 = 0.36 and weight p x f = 0.29360; cloud factor 1 gives f = 0.6 and 0.48933.
		const float v92 = target2_store(0.3597f);
		const SkyEnvmapWeights cloudy = sky_envmap_weights(v92, 0.5f, mp007, 0.4f);
		CHECK(cloudy.sky == doctest::Approx(0.29360f * 4.0f).epsilon(2e-5));
		CHECK(cloudy.custom == doctest::Approx(0.18445f).epsilon(1e-4));
		CHECK(sky_envmap_weights(v92, 0.5f, mp007).sky == doctest::Approx(0.48933f * 4.0f).epsilon(2e-5));
		const SkyEnvmapWeights terrain = sky_envmap_weights(1.0f, 0.5f, mp007, 0.4f);
		CHECK(terrain.sky == doctest::Approx(0.36f * 4.0f).epsilon(2e-5));
		CHECK(terrain.custom == 0.0f);
		// SOURCE: notes R18-EN-skyenvmap TV4: XP2_Skybar's SkyEnvmapShadowScale 2.0 gives f = 1.8 unclamped; with
		// p = 0.5 the sky weight is 0.9, and without skyVis f x inv scale carries no p or custom remainder.
		EnvmapParams skybar = mp007;
		skybar.shadow_scale = 2.0f;
		skybar.exponent = 1.0f;
		skybar.envmap_8bit_scale = 1.0f;
		CHECK(sky_envmap_shadow_factor(0.5f, 0.4f, 2.0f) == doctest::Approx(1.8f).epsilon(1e-6));
		CHECK(sky_envmap_weights(0.5f, 0.5f, skybar, 0.4f).sky == doctest::Approx(0.9f).epsilon(1e-6));
		CHECK(sky_envmap_skyvis0_weight(0.5f, 0.4f, skybar) == doctest::Approx(1.8f).epsilon(1e-6));
		CHECK(sky_envmap_inv_scale(0.25f) == 4.0f);
		// SOURCE: notes R18-EN-skyenvmap TV7 and E4.4: the custom envmap binds only with Enlighten active,
		// CustomEnvmapEnable and a named texture.
		CHECK(custom_envmap_bindable(true, true, true));
		CHECK(!custom_envmap_bindable(false, true, true));
		CHECK(!custom_envmap_bindable(true, false, true));
		CHECK(!custom_envmap_bindable(true, true, false));
		// SOURCE: notes R19-EN-lm-bind T3 and checker: size, linear format, MipLevels floor(log2(size)) (128: 7 levels
		// to 2x2; 256: 8; 2: 1), and capture cadence; all six faces render in the first update, then none until settings.
		const SkyEnvmapDesc d128 = sky_envmap_desc(128, true);
		CHECK(d128.size == 128);
		CHECK(!d128.half_float);
		CHECK(d128.mip_levels == 7);
		const SkyEnvmapDesc d200 = sky_envmap_desc(200, false);
		CHECK(d200.size == 256);
		CHECK(d200.half_float);
		CHECK(d200.mip_levels == 8);
		CHECK(sky_envmap_desc(0, true).size == 0);
		const SkyEnvmapDesc d2 = sky_envmap_desc(2, true);
		CHECK(d2.size == 2);
		CHECK(d2.mip_levels == 1);
		CHECK(kSkyEnvmapMipmapGenEnable);
		SkyEnvmapUpdater updater;
		updater.settings_changed();
		bool mip = false;
		CHECK(updater.update(&mip) == 6);
		CHECK(mip);
		CHECK(updater.next_face == 0);
		CHECK(!updater.force);
		CHECK(updater.counter == 0);
		CHECK(updater.update(&mip) == 0);
		CHECK(!mip);
		updater.force_update_enable = true;
		CHECK(updater.update(&mip) == 0);
		updater.force_update_enable = false;
		updater.settings_changed();
		CHECK(updater.update(&mip) == 6);
	}

	TEST_CASE("render.sky_visibility.unit: R19-EN-lm-bind sRGB envmap views, cube mips and lod clamp") {
		// SOURCE: notes R19-EN-lm-bind T3/TV3: textureLod = 10 (1 - gloss) clamps to the highest exposed mip (6 at 128).
		CHECK(sky_envmap_lod_index(1.0f, 7) == 1);
		CHECK(sky_envmap_lod_index(5.0f, 7) == 5);
		CHECK(sky_envmap_lod_index(10.0f, 7) == 6);
		CHECK(sky_envmap_lod_index(10.0f, 8) == 7);
		CHECK(sky_envmap_lod_index(10.0f, 1) == 0);
		CHECK(sky_envmap_lod_index(-2.0f, 7) == 0);
		// SOURCE: notes R19-EN-lm-bind T3 and checker: per-face mips = 2x2 box average down to 2x2 (4: levels 4, 2).
		std::vector<std::vector<uint8_t>> faces(6, std::vector<uint8_t>(4 * 4 * 4, 0));
		for (int y = 0; y < 4; ++y) {
			for (int x = 0; x < 4; ++x) {
				const size_t at = size_t(y * 4 + x) * 4;
				faces[0][at] = uint8_t(x * 16 + y * 4);
				faces[0][at + 1] = 7;
				faces[0][at + 2] = 9;
				faces[0][at + 3] = 255;
			}
		}
		for (size_t f = 1; f < 6; ++f) {
			for (size_t p = 0; p < 16; ++p) {
				faces[f][p * 4] = 100;
				faces[f][p * 4 + 1] = 50;
				faces[f][p * 4 + 2] = 25;
				faces[f][p * 4 + 3] = 255;
			}
		}
		const std::vector<std::vector<uint8_t>> mips = sky_envmap_mip_faces(faces, 4, false, true);
		REQUIRE(mips.size() == 6);
		for (const std::vector<uint8_t> &f : mips) {
			CHECK(f.size() == 64 + 16);
		}
		const uint8_t want_r[4] = { 10, 42, 18, 50 };
		for (size_t b = 0; b < 4; ++b) {
			CHECK(mips[0][64 + b * 4] == want_r[b]);
			CHECK(mips[0][64 + b * 4 + 1] == 7);
			CHECK(mips[0][64 + b * 4 + 3] == 255);
		}
		CHECK(mips[1][64] == 100);
		CHECK(mips[1][65] == 50);
		const std::vector<std::vector<uint8_t>> skipped = sky_envmap_mip_faces(faces, 4, false, false);
		REQUIRE(skipped.size() == 6);
		CHECK(skipped[0].size() == 80);
		CHECK(std::equal(faces[0].begin(), faces[0].end(), skipped[0].begin()));
		for (size_t i = 64; i < skipped[0].size(); ++i) {
			CHECK(skipped[0][i] == 0);
		}
		std::vector<std::vector<uint8_t>> bad = faces;
		bad.pop_back();
		CHECK(sky_envmap_mip_faces(bad, 4, false, true).empty());
		// SOURCE: notes R19-EN-lm-bind T4/TV4/TV5: ARGB8888 flags 0 is linear raw/255; header sRGB with a format twin
		// (Metro DXT5 flags 3, MP_007 static DXT3 flags 2) decodes RGB, alpha stays linear; no-twin formats stay linear.
		core::res::DxTexture argb;
		argb.format = TextureFormat::Argb8888;
		argb.flags = 0;
		CHECK(!core::res::texture_srgb_view(argb));
		argb.flags = core::res::DxTexture::kFlagSrgb;
		CHECK(core::res::texture_srgb_view(argb));
		core::res::DxTexture metro;
		metro.format = TextureFormat::Dxt5;
		metro.flags = core::res::DxTexture::kFlagSrgb | core::res::DxTexture::kFlagStreaming;
		CHECK(core::res::texture_srgb_view(metro));
		core::res::DxTexture mp007;
		mp007.format = TextureFormat::Dxt3;
		mp007.flags = core::res::DxTexture::kFlagSrgb;
		CHECK(core::res::texture_srgb_view(mp007));
		core::res::DxTexture l8;
		l8.format = TextureFormat::L8;
		l8.flags = core::res::DxTexture::kFlagSrgb;
		CHECK(!core::res::texture_srgb_view(l8));
		CHECK(float(128) / 255.0f == doctest::Approx(0.50196f).epsilon(1e-5));
		CHECK(srgb_to_linear(float(128) / 255.0f) == doctest::Approx(0.21586f).epsilon(1e-4));
		CHECK(srgb_to_linear(float(51) / 255.0f) == doctest::Approx(0.03310f).epsilon(1e-4));
		// SOURCE: notes R19-EN-lm-bind T4: the constant-handle custom envmap always binds view[1], decoded in the
		// shader by the weight when the header sRGB flag has a format twin; sky and terrain envmaps stay linear.
		const std::string head = sky_visibility_head();
		CHECK(head.find("global uniform samplerCube bf3_custom_envmap : filter_linear_mipmap;") != std::string::npos);
		CHECK(head.find("global uniform float bf3_custom_envmap_srgb;") != std::string::npos);
		CHECK(head.find("global uniform samplerCube bf3_sky_envmap : filter_linear_mipmap;") != std::string::npos);
		CHECK(head.find("source_color") == std::string::npos);
		const std::string radiance = sky_visibility_radiance("v", "e", "n", "k");
		CHECK(radiance.find("vec4 bf3_sv_c = textureLod(bf3_custom_envmap, bf3_sv_r, bf3_sv_lod);") !=
				std::string::npos);
		CHECK(radiance.find("pow((bf3_sv_c.rgb + 0.055) / 1.055, vec3(2.4))") != std::string::npos);
		CHECK(radiance.find("bf3_sv_c.rgb = mix(bf3_sv_c.rgb, bf3_sv_c_lin, bf3_custom_envmap_srgb);") !=
				std::string::npos);
		CHECK(terrain_sky_envmap_radiance("n").find("bf3_custom_envmap") == std::string::npos);
	}
}

TEST_SUITE("render-terrain-light-unit") {
	TEST_CASE("render.terrain_light.unit: a terrain patch picks the tile holding its AABB centre and every pixel of the "
			  "patch uses that tile") {
		// SOURCE: notes R17-EN-lm-decals D3 and R17-EN-lm-multi M5, checker-confirmed: the first tile whose x and
		// z ranges hold the patch AABB centre (inclusive), else none, applies to every pixel of the patch.
		LightMapSet set;
		set.databases.push_back(database("terrain", true, 4, 4));
		core::res::EnlightenTerrainTile left, right;
		left.min = { -10.0f, 0.0f, -10.0f };
		left.max = { 0.0f, 5.0f, 10.0f };
		left.uv_transform = { 0.05f, 0.0f, 0.0f, 0.05f };
		left.uv_translation = { 0.1f, 0.1f };
		right.min = { 0.0f, 0.0f, -10.0f };
		right.max = { 10.0f, 5.0f, 10.0f };
		right.uv_transform = { 0.8f, 0.0f, 0.0f, 0.8f };
		right.uv_translation = { 0.05f, 0.05f };
		set.databases[0].tiles = { left, right };
		set.terrain = 0;
		CHECK(terrain_tile_at(set, -0.01f, 0.0f) == 0);
		CHECK(terrain_tile_at(set, 0.0f, 0.0f) == 0);
		CHECK(terrain_tile_at(set, 0.01f, 0.0f) == 1);
		CHECK(terrain_tile_at(set, 10.0f, -10.0f) == 1);
		CHECK(terrain_tile_at(set, 10.01f, 0.0f) == -1);
		const std::vector<int16_t> straddle =
				terrain_patch_tiles(set, { -2.0f, -2.0f }, 4.0f, 1, 1, core::level::LevelTransform{});
		REQUIRE(straddle.size() == 1);
		CHECK(straddle[0] == 0);
		const std::vector<int16_t> inside = terrain_patch_tiles(
				set, { 3.0f, -2.0f }, 4.0f, 1, 1, core::level::LevelTransform{});
		REQUIRE(inside.size() == 1);
		CHECK(inside[0] == 1);
		core::level::LevelTransform moved;
		moved.trans = { 10.0f, 0.0f, 0.0f };
		moved.scale = 2.0f;
		const std::vector<int16_t> shifted = terrain_patch_tiles(set, { -2.0f, -2.0f }, 4.0f, 2, 1, moved);
		REQUIRE(shifted.size() == 2);
		CHECK(shifted[0] == 1);
		CHECK(shifted[1] == -1);
		const TerrainPatchAxes axes = terrain_patch_local_axes(moved);
		const core::Vec3 world = moved.transform_point({ 3.0f, 0.0f, 5.0f });
		CHECK(core::vec::dot(core::Vec3{ axes.local_x[0], axes.local_x[1], axes.local_x[2] }, world) + axes.local_x[3] ==
				doctest::Approx(3.0f));
		CHECK(core::vec::dot(core::Vec3{ axes.local_z[0], axes.local_z[1], axes.local_z[2] }, world) + axes.local_z[3] ==
				doctest::Approx(5.0f));
		std::vector<LightMapImages> images(1);
		images[0].luma = pattern(4, 4, 1);
		images[0].chroma = pattern(4, 4, 2);
		images[0].direction = pattern(4, 4, 3);
		images[0].sky_visibility = pattern(4, 4, 4);
		// WHY: the straddling patch's centre (0, 0) takes tile 0, so the pixel at (1.5, 1.5) in tile 1's range
		// still lights through tile 0's transform with a, b outside tile 0's range.
		const float a = (1.5f + 10.0f) / 10.0f, b = (1.5f + 10.0f) / 20.0f;
		const float u = 0.05f * a + 0.1f, v = 0.05f * b + 0.1f;
		const float luma = sample_light_map(images[0].luma, u, v)[0];
		const std::array<float, 4> chroma = sample_light_map(images[0].chroma, u, v);
		const std::array<float, 3> weight{ chroma[1], 1.0f - chroma[1] - chroma[0], chroma[0] };
		const std::optional<std::array<float, 3>> got =
				terrain_light_map_irradiance(set, images, straddle[0], 1.5f, 1.5f, 1.0f);
		const std::optional<std::array<float, 3>> other =
				terrain_light_map_irradiance(set, images, 1, 1.5f, 1.5f, 1.0f);
		REQUIRE(got.has_value());
		REQUIRE(other.has_value());
		float difference = 0.0f;
		for (size_t c = 0; c < 3; ++c) {
			CHECK((*got)[c] == doctest::Approx(16.0f * luma * weight[c]).epsilon(1e-5));
			difference = std::max(difference, std::fabs((*got)[c] - (*other)[c]));
		}
		CHECK(difference > 1e-3f);
		CHECK_FALSE(terrain_light_map_irradiance(set, images, -1, 0.0f, 0.0f, 1.0f).has_value());
	}

	TEST_CASE("render.terrain_light.unit: R19-EN-lm-bind D5 terrain light-map sampler record and Godot hints") {
		struct SamplerRecord {
			uint32_t filter, address_u, address_v, address_w, comparison, max_anisotropy;
			float mip_lod_bias, border[4], min_lod, max_lod;
		};
		const auto effective = [](SamplerRecord p_r, float p_bias, uint32_t p_aniso) {
			p_r.mip_lod_bias = std::clamp(p_bias, -16.0f, 15.99f);
			p_r.max_anisotropy = p_aniso;
			return p_r;
		};
		// SOURCE: notes R19-EN-lm-bind T1 and checker: terrain block slot 1 is ANISOTROPIC (0x55), CLAMP 3/3/3,
		// comparison NEVER (1), border 0, unlimited LOD, bias 0 and max anisotropy 1 before the global override.
		const float flt_max = std::numeric_limits<float>::max();
		const SamplerRecord slot1{ 0x55u, 3u, 3u, 3u, 1u, 1u, 0.0f, { 0.0f, 0.0f, 0.0f, 0.0f }, -flt_max, flt_max };
		const SamplerRecord merged = effective(slot1, 0.0f, 2u);
		CHECK(merged.filter == 0x55u);
		CHECK((merged.address_u == 3u && merged.address_v == 3u && merged.address_w == 3u));
		CHECK(merged.comparison == 1u);
		CHECK(merged.mip_lod_bias == 0.0f);
		CHECK(merged.max_anisotropy == 2u);
		CHECK(std::all_of(std::begin(merged.border), std::end(merged.border), [](float p_v) { return p_v == 0.0f; }));
		CHECK(merged.min_lod == -flt_max);
		CHECK(merged.max_lod == flt_max);
		CHECK(effective(slot1, -20.0f, 2u).mip_lod_bias == -16.0f);
		CHECK(effective(slot1, 20.0f, 2u).mip_lod_bias == 15.99f);
		// INFERRED: Godot's filter_linear_mipmap_anisotropic, repeat_disable maps slot s1; project value 1 is 2x.
		// Settle: a grazing terrain light-map capture compared against retail.
		const std::string hints = terrain_light_map_sampler_hints();
		CHECK(hints == "filter_linear_mipmap_anisotropic, repeat_disable");
		const std::string terrain_head = surface_light_head(false, true);
		CHECK(terrain_head.find("global uniform sampler2D bf3_light_map_luma : " + hints + ";") != std::string::npos);
		CHECK(terrain_head.find("global uniform sampler2D bf3_light_map_chroma : " + hints + ";") != std::string::npos);
		const std::string mesh_head = surface_light_head();
		CHECK(mesh_head.find("global uniform sampler2D bf3_light_map_luma : filter_linear, repeat_disable;") !=
				std::string::npos);
		CHECK(mesh_head.find("global uniform sampler2D bf3_light_map_chroma : filter_linear, repeat_disable;") !=
				std::string::npos);
		// SOURCE: notes R19-EN-lm-bind TV1: at a magnified footprint the anisotropic clamp s1 equals bilinear clamp.
		LightMapSet set;
		set.databases.push_back(database("terrain", true, 4, 4));
		core::res::EnlightenTerrainTile tile;
		tile.min = { -10.0f, 0.0f, -10.0f };
		tile.max = { 10.0f, 5.0f, 10.0f };
		tile.uv_transform = { 0.5f, 0.0f, 0.0f, 0.5f };
		tile.uv_translation = { 0.25f, 0.25f };
		set.databases[0].tiles = { tile };
		set.terrain = 0;
		std::vector<LightMapImages> images(1);
		images[0].luma = pattern(4, 4, 5);
		images[0].chroma = pattern(4, 4, 6);
		REQUIRE(terrain_tile_at(set, 0.0f, 0.0f) == 0);
		const std::optional<std::array<float, 3>> got = terrain_light_map_irradiance(set, images, 0, 1.0f, 2.0f, 1.0f);
		const float a = (1.0f + 10.0f) / 20.0f, b = (2.0f + 10.0f) / 20.0f;
		const float u = 0.5f * a + 0.25f, v = 0.5f * b + 0.25f;
		const std::array<float, 4> luma = sample_light_map(images[0].luma, u, v);
		const std::array<float, 4> chroma = sample_light_map(images[0].chroma, u, v);
		const std::array<float, 3> w{ chroma[1], 1.0f - chroma[1] - chroma[0], chroma[0] };
		REQUIRE(got.has_value());
		for (size_t c = 0; c < 3; ++c) {
			CHECK((*got)[c] == doctest::Approx(16.0f * luma[0] * w[c]).epsilon(1e-5));
		}
	}
	TEST_CASE("render.terrain_light.unit: a terrain patch with no tile of the terrain's database writes zero target 3 "
			  "in the skyVis pass, not Godot's sky ambient") {
		// SOURCE: notes R17-EN-lm-decals D3 and TV3: no containing tile, or no tile at all (MP_011), gives
		// enlightenEnable off, target 3 (0, 0, 0, 1/255), and in the skyVis pass no ambient.
		const std::string code = terrain_light_fragment("n");
		CHECK(code.find("bool bf3_tl_hit = bf3_tl_tile >= 0;") != std::string::npos);
		CHECK(code.find(std::string("texelFetch(") + std::string(kTerrainPatchTilesUniform) + ", bf3_tl_ij, 0)") !=
				std::string::npos);
		CHECK(code.find("for (int i = 0; i <") == std::string::npos);
		CHECK(code.find(std::string(kTerrainTilesGlobal) + ", ivec2(0, bf3_tl_tile)") != std::string::npos);
		CHECK(code.find("IRRADIANCE = vec4(bf3_target3(bf3_tl_e) * bf3_tl_on, max(bf3_tl_on, " +
					  std::string(kSkyVisibilityPassGlobal) + "));") != std::string::npos);
		CHECK(replaces_sky_ambient(code));
	}
	TEST_CASE("render.terrain_light.unit: the patch tile table decodes the no-tile sentinel -1 as no hit, not tile 0") {
		// SOURCE: notes R17-EN-lm-decals D3 and R17-EN-lm-multi M5: a patch with no containing tile stores -1 in the
		// float table; the shader's floor(x + 0.5) decode keeps it negative and takes the zero target 3 branch.
		CHECK(terrain_patch_tile_decode(-1.0f) == -1);
		CHECK(terrain_patch_tile_decode(-1.0f) < 0);
		for (const int32_t tile : { 0, 1, 2, 17, 32767 }) {
			CHECK(terrain_patch_tile_decode(float(tile)) == tile);
			CHECK(terrain_patch_tile_decode(float(tile)) >= 0);
		}
		LightMapSet set;
		set.databases.push_back(database("terrain", true, 4, 4));
		core::res::EnlightenTerrainTile left;
		left.min = { -10.0f, 0.0f, -10.0f };
		left.max = { 0.0f, 5.0f, 10.0f };
		left.uv_transform = { 0.05f, 0.0f, 0.0f, 0.05f };
		left.uv_translation = { 0.1f, 0.1f };
		set.databases[0].tiles = { left };
		set.terrain = 0;
		const std::vector<int16_t> hit =
				terrain_patch_tiles(set, { -2.0f, -2.0f }, 4.0f, 1, 1, core::level::LevelTransform{});
		REQUIRE(hit.size() == 1);
		CHECK(hit[0] == 0);
		const float stored_tile0 = hit[0] < 0 ? -1.0f : float(hit[0]);
		CHECK(stored_tile0 == 0.0f);
		CHECK(terrain_patch_tile_decode(stored_tile0) == 0);
		const std::vector<int16_t> none =
				terrain_patch_tiles(set, { 20.0f, 20.0f }, 4.0f, 1, 1, core::level::LevelTransform{});
		REQUIRE(none.size() == 1);
		CHECK(none[0] == -1);
		const float stored_none = none[0] < 0 ? -1.0f : float(none[0]);
		CHECK(stored_none == -1.0f);
		CHECK(terrain_patch_tile_decode(stored_none) == -1);
		std::vector<LightMapImages> images(1);
		images[0].luma = pattern(4, 4, 1);
		images[0].chroma = pattern(4, 4, 2);
		const std::optional<std::array<float, 3>> lit = terrain_light_map_irradiance(
				set, images, terrain_patch_tile_decode(stored_tile0), 1.5f, 1.5f, 1.0f);
		CHECK(lit.has_value());
		CHECK_FALSE(terrain_light_map_irradiance(
							set, images, terrain_patch_tile_decode(stored_none), 1.5f, 1.5f, 1.0f)
							.has_value());
		const std::string code = terrain_light_fragment("n");
		CHECK(code.find("int(floor(texelFetch(" + std::string(kTerrainPatchTilesUniform) +
					  ", bf3_tl_ij, 0).r + 0.5))") != std::string::npos);
		CHECK(code.find("int(texelFetch(" + std::string(kTerrainPatchTilesUniform) + ", bf3_tl_ij, 0).r + 0.5)") ==
				std::string::npos);
	}
	TEST_CASE(
			"render.terrain_light.unit: every target 3 term reaches Godot as IRRADIANCE, which takes the albedo after "
			"decals, not as EMISSION of the surface's own albedo") {
		// SOURCE: notes R17-EN-lm-decals D1 and TV1: a decal changes albedo, normal and gloss only, so a decal pixel's
		// ambient is the decal's albedo x the target 3 of the surface under it.
		for (const std::string &code : { surface_light_fragment(kSurfaceLightNormal, true), terrain_light_fragment("n"),
					 light_pass_probe() }) {
			CHECK(replaces_sky_ambient(code));
			CHECK(code.find("EMISSION") == std::string::npos);
			CHECK(code.find("IRRADIANCE = vec4(bf3_target3(") != std::string::npos);
		}
	}
}

TEST_SUITE("render-light-maps") {
	TEST_CASE("render.light_maps.census: every MP and XP level's Enlighten switches, databases, pairing, light-map "
			  "textures, terrain tiles and instance tables match notes R17-EN-lm-census") {
		test::Mounted *m = test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		std::vector<std::string> levels;
		for (const core::Level &l : m->install->levels()) {
			if (l.id.starts_with("MP_") || l.id.starts_with("XP")) {
				levels.push_back(l.id);
			}
		}
		std::set<std::string> want_levels;
		for (const CensusRow &row : kCensus) {
			want_levels.insert(row.level);
		}
		CHECK(std::set<std::string>(levels.begin(), levels.end()) == want_levels);
		// WHY: four lanes keep the levels' EBX in memory at once to a few gigabytes.
		const std::vector<LevelCensus> census = core::parallel_map<LevelCensus>(
				levels.size(), [&](size_t i) { return census_level(m->install, levels[i]); }, 4);
		size_t databases = 0;
		size_t light_probe_on = 0;
		uint64_t patches = 0, centre_hits = 0, no_tile = 0, straddles = 0, non_centre = 0;
		const LevelCensus *mp007 = nullptr;
		for (const LevelCensus &c : census) {
			if (c.level == "MP_007") {
				mp007 = &c;
			}
			CAPTURE(c.level);
			REQUIRE_MESSAGE(c.error.empty(), c.error);
			// SOURCE: notes R17-EN-lm-census: Enable, LightMapsEnable, LightProbeEnable, TerrainMapEnable and
			// LightProbeJobsEnable on and ForceDynamic off everywhere, and every level environment's Enlighten on.
			CHECK(c.settings == std::array<bool, 6>{ true, true, true, true, true, false });
			CHECK(c.settings[2]);
			CHECK(c.probe.probe_enable);
			light_probe_on += c.settings[2] && c.probe.probe_enable ? 1 : 0;
			CHECK(c.probe.environment_enable);
			CHECK(c.probe.sky_visibility_pass);
			CHECK(c.probe.on);
			CHECK(c.probe.chosen == 0);
			CHECK(c.maps.on);
			CHECK(c.shared_keys == 0);
			const TerrainPatchCensus &tp = c.terrain_patches;
			for (const std::string &e : tp.errors) {
				FAIL_CHECK(c.level, " terrain: ", e);
			}
			const TerrainCensusRow *expected = nullptr;
			for (const TerrainCensusRow &row : kTerrainCensus) {
				if (c.level == row.level) {
					expected = &row;
				}
			}
			REQUIRE(expected != nullptr);
			CHECK(tp.patch == float(expected->patch_m));
			CHECK(tp.columns == expected->columns);
			CHECK(tp.rows == expected->rows);
			CHECK(tp.patches == expected->patches);
			CHECK(tp.centre_hits == expected->centre_hits);
			CHECK(tp.no_tile == expected->no_tile);
			CHECK(tp.terrains == (expected->patches > 0 ? 1u : 0u));
			CHECK(tp.straddles == 0);
			CHECK(tp.non_centre == 0);
			patches += tp.patches;
			centre_hits += tp.centre_hits;
			no_tile += tp.no_tile;
			straddles += tp.straddles;
			non_centre += tp.non_centre;
			std::printf("render.light_maps.census %s LightProbeEnable %d probe %d: terrain %zu, patch %.2f m %u x %u, "
						"%u patches, %u centre hits, %u no tile, %u straddle, %u non-centre, %zu tiles\n",
					c.level.c_str(), int(c.settings[2]), int(c.probe.probe_enable), tp.terrains, double(tp.patch),
					tp.columns, tp.rows, tp.patches, tp.centre_hits, tp.no_tile, tp.straddles, tp.non_centre,
					tp.tiles);
			for (const std::string &row : tp.straddle_rows) {
				std::printf("render.light_maps.census %s straddle %s\n", c.level.c_str(), row.c_str());
			}
			std::vector<const CensusRow *> rows;
			for (const CensusRow &row : kCensus) {
				if (c.level == row.level) {
					rows.push_back(&row);
				}
			}
			REQUIRE(c.maps.databases.size() == rows.size());
			REQUIRE(c.probe.databases.size() == rows.size());
			int32_t terrain = -1;
			for (size_t d = 0; d < rows.size(); ++d) {
				const CensusRow &row = *rows[d];
				const LightMapDatabase &db = c.maps.databases[d];
				const ProbeDatabase &probe = c.probe.databases[d];
				CAPTURE(row.database);
				std::set<std::string> guids;
				for (const core::res::EnlightenMeshInstance &e : db.instances) {
					guids.insert(e.mesh.to_string());
				}
				std::printf("render.light_maps.census %s %s (%lld) -> %s: %u x %u, direction %d, %zu tiles, %zu / %zu "
							"entries, %u probes\n",
						c.level.c_str(), db.database.c_str(), static_cast<long long>(probe.priority),
						db.partner.c_str(), db.luma.width, db.luma.height, int(db.direction.format), db.tiles.size(),
						db.instances.size(), guids.size(), probe.probe_count);
				CHECK(db.database.starts_with("levels/"));
				CHECK(db.database.ends_with(std::string("/lighting/") + row.database));
				CHECK(db.partner == db.database.substr(0, db.database.rfind('/') + 1) + row.partner);
				CHECK(probe.priority == row.priority);
				CHECK(probe.probe_count == row.probes);
				CHECK_FALSE(probe.dynamic);
				CHECK(db.textured());
				CHECK(db.tiles.size() == row.tiles);
				CHECK(db.instances.size() == row.entries);
				CHECK(guids.size() == row.guids);
				const std::pair<const LightMapTexture *, TextureFormat> maps[] = {
					{ &db.chroma, TextureFormat::Argb8888 }, { &db.luma, TextureFormat::L16 },
					{ &db.direction, row.argb_direction ? TextureFormat::Argb8888 : TextureFormat::Dxt5 },
					{ &db.sky_visibility, TextureFormat::Dxt5A }
				};
				for (const auto &[texture, format] : maps) {
					CAPTURE(texture->name);
					CHECK(texture->format == format);
					CHECK(texture->width == row.width);
					CHECK(texture->height == row.height);
					CHECK(texture->mips == 1);
				}
				if (terrain < 0 && row.tiles > 0) {
					terrain = int32_t(d);
				}
				REQUIRE(d < c.first_entries.size());
				CHECK(c.first_entries[d] == std::optional<LightMapEntry>(LightMapEntry{ uint32_t(d), 0 }));
				REQUIRE(c.maps.atlas.rects[d].has_value());
				CHECK(c.maps.atlas.rects[d]->width == row.width);
				CHECK(c.maps.atlas.rects[d]->height == row.height);
				++databases;
			}
			// SOURCE: notes R17-EN-lm-census C2 and R17-EN-lm-multi M5: the first database with tiles lights the
			// terrain; five levels have none.
			CHECK(c.maps.terrain == terrain);
		}
		CHECK(databases == std::size(kCensus));
		std::printf("render.light_maps.census: %zu levels, LightProbeEnable true on %zu; terrain %llu patches, %llu "
					"centre hits, %llu no tile, %llu straddle, %llu non-centre tile\n",
				levels.size(), light_probe_on, static_cast<unsigned long long>(patches),
				static_cast<unsigned long long>(centre_hits), static_cast<unsigned long long>(no_tile),
				static_cast<unsigned long long>(straddles), static_cast<unsigned long long>(non_centre));
		CHECK(light_probe_on == levels.size());
		// SOURCE: notes R17-EN-lm-decals D3 and the shipped-install census: every MP/XP terrain patch lies in one
		// tile of its chosen terrain database or in none; no shipped patch straddles a tile boundary.
		CHECK(patches == 20877312);
		CHECK(centre_hits == 19022848);
		CHECK(no_tile == 1854464);
		CHECK(straddles == 0);
		CHECK(non_centre == 0);
		// SOURCE: notes R19-MT-edgedec D4/checker: the MP_007 destruction assets, their slots and the placed
		// buildings in layer17_propslarge (29 placements, 2516 slots if all active).
		REQUIRE(mp007 != nullptr);
		struct EdgeAssetRow {
			const char *building;
			uint32_t slots;
			uint32_t groups;
			uint32_t placed;
		};
		const EdgeAssetRow want_assets[] = {
			{ "ind_servicebuilding_01", 31, 5, 7 },
			{ "ind_servicebuilding_02", 86, 5, 4 },
			{ "me_house01_garage", 66, 4, 3 },
			{ "me_house01_large", 147, 6, 3 },
			{ "me_house01_medium", 102, 5, 2 },
			{ "officebuilding_02", 136, 6, 3 },
			{ "storeroom_01", 74, 4, 4 },
			{ "warehouse_02", 136, 4, 3 },
		};
		REQUIRE(mp007->edges.assets.size() == std::size(want_assets));
		size_t slots = 0, floats = 0;
		float min_uv = 1.0f, max_uv = 0.0f;
		for (const EdgeAssetCensus &asset : mp007->edges.assets) {
			CAPTURE(asset.building);
			const auto want = std::find_if(std::begin(want_assets), std::end(want_assets),
					[&](const EdgeAssetRow &r) { return asset.building == r.building; });
			REQUIRE(want != std::end(want_assets));
			CHECK(asset.max_instances == want->slots);
			CHECK(asset.uv_count == asset.max_instances);
			CHECK(asset.groups == want->groups);
			CHECK(asset.floats == asset.uv_count * 4);
			const auto placed = mp007->edges.placed.find(asset.building);
			CHECK((placed != mp007->edges.placed.end() ? placed->second : 0) == want->placed);
			slots += asset.uv_count;
			floats += asset.floats;
			min_uv = std::min(min_uv, asset.min_uv);
			max_uv = std::max(max_uv, asset.max_uv);
		}
		CHECK(slots == 778);
		CHECK(floats == 3112);
		CHECK(min_uv == doctest::Approx(0.017486f).epsilon(1e-4));
		CHECK(max_uv == doctest::Approx(0.983989f).epsilon(1e-4));
		CHECK(mp007->edges.placed_total == 29);
		CHECK(mp007->edges.placed.size() == std::size(want_assets));
		CHECK(mp007->edges.placed_slots == 2516);
		CHECK(mp007->edges.layer17_references == 66);
		CHECK(mp007->edges.placed_in_subworlds == 0);
		std::printf("render.light_maps.census MP_007 edge models: %zu assets, %zu slots, %zu floats in "
					"[%.6f, %.6f], %zu placed buildings, %zu slots if all active\n",
				mp007->edges.assets.size(), slots, floats, double(min_uv), double(max_uv),
				mp007->edges.placed_total, mp007->edges.placed_slots);
	}

	TEST_CASE("render.light_maps.edges: MP_007's eight destruction resources parse into the R19/R21 edge tables, "
			  "group orders, UVs and transforms") {
		test::Mounted *m = test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		core::Result<core::level::LevelInfo> info = core::level::level_info(*m->install, "MP_007");
		REQUIRE(info.ok());
		REQUIRE(!info->modes.empty());
		std::shared_ptr<const core::Install> install = m->install;
		core::Result<std::unique_ptr<core::level::LoadedLevel>> level =
				core::level::load_level(install, "MP_007", info->modes.front());
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
		core::Result<std::unique_ptr<core::level::World>> world = core::level::World::traverse(**level);
		REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error().message));
		struct Want {
			const char *building;
			const char *folder;
			uint32_t slots;
			std::vector<uint16_t> ends;
			std::vector<const char *> meshes;
		};
		const std::vector<Want> want = {
			{ "ind_servicebuilding_01", "ind_servicebuilding_01", 31, { 21, 24, 25, 29, 31 },
				{ "s128_01", "s256_02", "s128_02", "s512_02", "s256_01" } },
			{ "ind_servicebuilding_02", "ind_servicebuilding_02", 86, { 33, 51, 61, 83, 86 },
				{ "s128_01", "s256_02", "s512_02", "s256_01", "s512_01" } },
			{ "me_house01_garage", "me_house01", 66, { 8, 36, 60, 66 },
				{ "s512_02", "s256_01", "s256_02", "s512_01" } },
			{ "me_house01_large", "me_house01", 147, { 48, 107, 127, 136, 142, 147 },
				{ "s256_02", "s128_02", "s256_01", "s512_01", "s512_02", "s128_01" } },
			{ "me_house01_medium", "me_house01", 102, { 30, 39, 66, 100, 102 },
				{ "s256_01", "s512_01", "s256_02", "s128_01", "s512_02" } },
			{ "officebuilding_02", "officebuilding_02", 136, { 49, 82, 89, 116, 129, 136 },
				{ "s256_02", "s128_01", "s128_02", "s256_01", "s512_01", "s512_02" } },
			{ "storeroom_01", "storeroom_01", 74, { 37, 66, 70, 74 },
				{ "s256_01", "s256_02", "s512_01", "s512_02" } },
			{ "warehouse_02", "warehouse_02", 136, { 10, 76, 122, 136 },
				{ "s512_01", "s256_02", "s256_01", "s512_02" } },
		};
		const core::EbxDb &db = (*level)->db();
		std::map<std::string, EdgeBuildingAsset> got;
		for (size_t i = 0; i < db.size(); ++i) {
			for (const core::EbxInstance &entity : db.partition_at(i).instances_of("BreakableModelEntityData")) {
				bool edge = false;
				std::vector<core::EbxInstance> pending = db.follow_all(entity.data(), "Components");
				for (size_t seen = 0; seen < 256 && !pending.empty() && !edge; ++seen) {
					const core::EbxInstance current = pending.back();
					pending.pop_back();
					if (current.is_a("EdgeModelComponentData")) {
						edge = true;
						break;
					}
					for (const core::EbxInstance &child : db.follow_all(current.data(), "Components")) {
						pending.push_back(child);
					}
				}
				if (!edge) {
					continue;
				}
				core::Result<EdgeBuildingAsset> asset = read_edge_building_asset(db, (*level)->mount(), entity);
				REQUIRE_MESSAGE(asset.ok(), (asset.ok() ? std::string() : asset.error().message));
				got[asset->building] = std::move(*asset);
			}
		}
		CHECK(got.size() == want.size());
		size_t total_slots = 0;
		for (const Want &row : want) {
			CAPTURE(row.building);
			REQUIRE(got.count(row.building) == 1);
			const EdgeBuildingAsset &asset = got.at(row.building);
			CHECK(asset.max_instance_count == row.slots);
			CHECK(asset.table.transforms.size() == row.slots);
			CHECK(asset.table.id_map.size() == row.slots);
			CHECK(asset.table.group_ends == row.ends);
			CHECK(asset.light_map_uvs.size() == row.slots);
			CHECK(asset.resource.size() > 0);
			CHECK(core::to_lower_ascii(asset.resource) ==
					std::string("architecture/") + row.folder + "/" + row.building +
							"_destruction_physics_0_win32");
			REQUIRE(asset.rigid_meshes.size() == row.meshes.size());
			for (size_t g = 0; g < row.meshes.size(); ++g) {
				CHECK(asset.rigid_meshes[g].partition ==
						std::string("architecture/facadedecorations/concrete_edgedecorationhighres_") + row.meshes[g] +
								"_mesh");
				bool normal = false, destrvolume = false;
				for (const MaterialSlot &slot : asset.rigid_meshes[g].materials) {
					const std::string shader = core::to_lower_ascii(slot.shader);
					normal = normal || shader.ends_with("/edgedec_shader_normal");
					destrvolume = destrvolume || shader.ends_with("/edgedec_destrvolume_shader");
				}
				CHECK(normal);
				CHECK(destrvolume);
			}
			total_slots += row.slots;
		}
		CHECK(total_slots == 778);
		// SOURCE: notes R21-MT-edgedraw TV2/TV6: storeroom_01's map head/tail, first and last transforms and
		// TV1 LightMapUvs[0]; ind_servicebuilding_01's first LightMapUvs is R19 TV7.
		const EdgeBuildingAsset &storeroom = got.at("storeroom_01");
		CHECK(std::vector<uint16_t>(storeroom.table.id_map.begin(), storeroom.table.id_map.begin() + 12) ==
				std::vector<uint16_t>{ 21, 72, 57, 22, 67, 23, 24, 45, 25, 26, 58, 46 });
		CHECK(std::vector<uint16_t>(storeroom.table.id_map.end() - 8, storeroom.table.id_map.end()) ==
				std::vector<uint16_t>{ 17, 18, 53, 19, 55, 71, 56, 20 });
		const EdgeCompactTransform &first = storeroom.table.transforms[0];
		for (size_t k = 0; k < 4; ++k) {
			CHECK(first.quaternion[k] ==
					doctest::Approx(std::array<float, 4>{ -0.49999979f, -0.49999973f, 0.49999973f, 0.50000012f }[k])
							.epsilon(1e-5));
			CHECK(first.translation[k] ==
					doctest::Approx(std::array<float, 4>{ 5.7391458f, 4.2925987f, -4.369998f, 1.0f }[k]).epsilon(1e-5));
		}
		const EdgeCompactTransform &last = storeroom.table.transforms[73];
		for (size_t k = 0; k < 4; ++k) {
			CHECK(last.quaternion[k] ==
					doctest::Approx(std::array<float, 4>{ -0.08854628f, -0.08854654f, -0.7015408f, 0.7015409f }[k])
							.epsilon(1e-5));
			CHECK(last.translation[k] ==
					doctest::Approx(std::array<float, 4>{ 6.8399973f, 4.7362704f, -1.8653424f, 1.0f }[k]).epsilon(1e-5));
		}
		const core::res::Vec4 &storeroom_uv0 = storeroom.light_map_uvs[0];
		for (size_t k = 0; k < 4; ++k) {
			CHECK(storeroom_uv0[k] ==
					doctest::Approx(std::array<float, 4>{ 0.29006487f, 0.51813227f, 0.77659655f, 0.4720397f }[k])
							.epsilon(1e-5));
			CHECK(got.at("ind_servicebuilding_01").light_map_uvs[0][k] ==
					doctest::Approx(std::array<float, 4>{ 0.45187503f, 0.14608234f, 0.787127f, 0.77831244f }[k])
							.epsilon(1e-5));
		}
		core::res::EnlightenMeshInstance building;
		building.uv_transform = { 0.058594f, 0.0f, 0.0f, 0.035156f };
		building.uv_translation = { 0.890625f, 0.0f };
		CHECK(edge_light_map_uv_bits(building, storeroom_uv0) == std::array<uint16_t, 4>{ 0x3B43, 0x24AA, 0x3B7D, 0x2440 });
		CHECK(kEdgeModelSelector == 1);
		CHECK(kEdgeModelStaticEnableDefault);
		CHECK(kEdgeModelEnableDefault);
		CHECK_FALSE(kEdgeModelUseMainLodDefault);
		CHECK_FALSE(kEdgeModelCastShadowsDefault);
		CHECK(kEdgeModelLodScaleDefault == 1.0f);
		CHECK(kEdgeModelMaxVisibleInstanceCountDefault == 2048);
		CHECK(kEdgeModelViewDistanceDefault == 50.0f);
		CHECK(edge_pass_draws(0, false));
		CHECK(edge_pass_draws(4, false));
		CHECK_FALSE(edge_pass_draws(3, false));
		CHECK(edge_pass_draws(3, true));
		CHECK_FALSE(edge_pass_draws(1, true));
		CHECK_FALSE(edge_pass_draws(2, true));
		core::Result<core::level::MeshCensus> census = core::level::mesh_census(**level, **world);
		REQUIRE_MESSAGE(census.ok(), (census.ok() ? std::string() : census.error().message));
		core::Result<LevelScenePlan> plan = plan_level_scene(**level, **world, *census);
		REQUIRE_MESSAGE(plan.ok(), (plan.ok() ? std::string() : plan.error().message));
		CHECK(plan->edges.assets.size() == 8);
		CHECK(plan->edges.asset_slots == 778);
		CHECK(plan->edges.placements.size() == 29);
		CHECK(plan->edges.placed_slots == 2516);
		size_t edge_meshes = 0, edge_mats = 0, edge_programs = 0, edge_light_mapped = 0;
		for (const SceneMeshPlan &mesh : plan->meshes) {
			if (!mesh.edge_model) {
				continue;
			}
			++edge_meshes;
			for (uint32_t mat : mesh.surface_materials) {
				if (mat >= plan->materials.size()) {
					continue;
				}
				++edge_mats;
				const SceneMaterialPlan &m = plan->materials[mat];
				edge_programs += m.program >= 0 ? 1 : 0;
				if (mat == mesh.surface_materials.front() && m.program >= 0) {
					const std::string &code = plan->programs[size_t(m.program)]->translated.code;
					CHECK(code.find("bf3_edge_uv") != std::string::npos);
					CHECK(code.find("bf3_edge_weight") != std::string::npos);
					CHECK(code.find("bf3_edge_e") != std::string::npos);
					for (int32_t tex : m.program_textures) {
						CAPTURE(tex);
						CHECK((tex == -1 || (tex >= 0 && size_t(tex) < plan->textures.size())));
						if (tex >= 0 && size_t(tex) < plan->textures.size()) {
							CHECK_FALSE(plan->textures[size_t(tex)].name.empty());
						}
					}
				}
			}
		}
		for (const EdgePlacementPlan &placement : plan->edges.placements) {
			edge_light_mapped += placement.light_map.has_value() ? 1 : 0;
		}
		std::printf("render.light_maps.edges MP_007 plan: %zu edge meshes, %zu edge materials (%zu through programs), "
					"%zu of %zu placements light-mapped, %zu plan failures\n",
				edge_meshes, edge_mats, edge_programs, edge_light_mapped, plan->edges.placements.size(),
				plan->failures.size());
		for (const auto &[item, why] : plan->failures) {
			std::printf("render.light_maps.edges failure %s: %s\n", item.c_str(), why.c_str());
		}

		size_t edge_refused = 0;
		for (const SceneMaterialPlan &m : plan->materials) {
			if (m.edge_model && m.program < 0) {
				++edge_refused;
				std::printf("render.light_maps.edges not drawn %s: %s\n", m.slot.shader.c_str(),
						m.look ? m.look->graph_refusal.c_str() : "");
			}
		}
		CHECK(edge_refused == 1);
		CHECK(edge_meshes == 6);
		CHECK(edge_programs > 0);
		CHECK(edge_light_mapped == 29);
		std::printf("render.light_maps.edges MP_007: %zu assets, %zu slots, storeroom_01 %u slots / %zu groups\n",
				got.size(), total_slots, storeroom.max_instance_count, storeroom.table.group_ends.size());
	}

TEST_CASE("render.light_maps.edges.subway: MP_Subway facade groups with only unread shaders are skipped") {
	test::Mounted *m = test::shared_mount_or_skip();
	if (m == nullptr) {
		return;
	}
	core::Result<core::level::LevelInfo> info = core::level::level_info(*m->install, "MP_Subway");
	REQUIRE(info.ok());
	REQUIRE(!info->modes.empty());
	core::Result<std::unique_ptr<core::level::LoadedLevel>> level =
			core::level::load_level(m->install, "MP_Subway", info->modes.front());
	REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
	core::Result<std::unique_ptr<core::level::World>> world = core::level::World::traverse(**level);
	REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error().message));
	core::Result<core::level::MeshCensus> census = core::level::mesh_census(**level, **world);
	REQUIRE_MESSAGE(census.ok(), (census.ok() ? std::string() : census.error().message));
	core::Result<LevelScenePlan> plan = plan_level_scene(**level, **world, *census);
	REQUIRE_MESSAGE(plan.ok(), (plan.ok() ? std::string() : plan.error().message));
	CHECK(plan->edges.placements.size() == 17);
	CHECK(plan->failures.empty());
	size_t edge_meshes = 0;
	for (const SceneMeshPlan &mesh : plan->meshes) {
		if (!mesh.edge_model) {
			continue;
		}
		++edge_meshes;
		bool drawable = false;
		for (uint32_t mat : mesh.surface_materials) {
			if (mat < plan->materials.size()) {
				drawable = drawable || plan->materials[mat].program >= 0;
			}
		}
		// WHY: a mesh whose surface slots are all undrawn cannot prepare a LOD and would stall the upload.
		CHECK(drawable);
	}
	CHECK(edge_meshes == 6);
	for (const EdgeBuildingPlan &asset : plan->edges.assets) {
		for (uint32_t mesh : asset.mesh) {
			if (mesh == UINT32_MAX) {
				continue;
			}
			REQUIRE(mesh < plan->meshes.size());
			bool drawable = false;
			for (uint32_t mat : plan->meshes[mesh].surface_materials) {
				if (mat < plan->materials.size()) {
					drawable = drawable || plan->materials[mat].program >= 0;
				}
			}
			CHECK(plan->meshes[mesh].edge_model);
			CHECK(drawable);
		}
	}
}
}
