#include "bf3/render/surface_light.h"

#include "bf3/core/res/res_loader.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/core/util/text.h"
#include "bf3/render/dxbc.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/shader_database.h"
#include "bf3/render/sky_visibility.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bf3::render {

namespace {

using core::EbxInstance;
using core::res::EnlightenMeshInstance;
using core::res::EnlightenTerrainTile;

// SOURCE: notes R15-EN-surfaces S5 and S6, checker C2 and C6: irradiance 16 x luma x (c.g, 1 - c.g - c.r, c.r), the
// direction's half-Lambert 0.5 (n . d) + 0.5 over max(a, 0.0001), the terrain's 0.5 + 0.5 n_y.
constexpr float kLumaScale = 16.0f;
constexpr float kRescaleFloor = 0.0001f;
// SOURCE: notes R15-VG-gbuf3 F3 and R12-VG-leaf L2: target 3 stores E / 8 under a multiplier rounded up to 1/255,
// floored at 1e-6, in 8-bit UNORM.
constexpr float kTarget3Scale = 8.0f;
constexpr float kTarget3Floor = 1e-6f;
// SOURCE: notes R15-EN-surfaces S1 and checker C3: the instance key rounds 100 v + 0.4999 toward zero.
constexpr float kKeyScale = 100.0f;
constexpr float kKeyBias = 0.4999f;

int64_t key(float p_v) {
	return int64_t(kKeyScale * p_v + kKeyBias);
}

std::array<float, 3> weights(const std::array<float, 4> &p_chroma) {
	return { p_chroma[1], 1.0f - p_chroma[1] - p_chroma[0], p_chroma[0] };
}

core::Result<LightMapImage> load_image(const core::LevelMount &p_mount, const std::string &p_name) {
	core::Result<core::res::LoadedTexture> texture = core::res::load_texture(p_mount, p_name);
	if (!texture) {
		return texture.error();
	}
	std::vector<core::res::MipSlice> mips;
	if (const core::res::ResError e = texture->mips(mips); !e.ok()) {
		return core::make_error(p_name + ": " + e.message());
	}
	if (mips.empty() || mips.front().mip != 0) {
		return core::make_error(p_name + ": no mip 0");
	}
	LightMapImage out;
	out.width = mips.front().width;
	out.height = mips.front().height;
	if (!mips.front().texels(texture->texture.format, out.texels)) {
		return core::make_error(p_name + ": format " + std::to_string(int(texture->texture.format)) + " not decoded");
	}
	return out;
}

std::array<float, 4> texel(const LightMapImage &p_image, int64_t p_x, int64_t p_y) {
	const int64_t x = std::clamp<int64_t>(p_x, 0, int64_t(p_image.width) - 1);
	const int64_t y = std::clamp<int64_t>(p_y, 0, int64_t(p_image.height) - 1);
	return p_image.texels[size_t(y) * p_image.width + size_t(x)];
}

}

bool LightMapDatabase::textured() const {
	return !chroma.name.empty() && !luma.name.empty() && !direction.name.empty() && !sky_visibility.name.empty();
}

core::Result<LightMapSet> read_light_maps(
		const core::EbxResolver &p_db, const core::LevelMount &p_mount, const GlobalProbe &p_global) {
	LightMapSet out;
	// SOURCE: notes R15-EN-surfaces S2 and checker C4: light maps need Enable, a mode other than 2, LightMapsEnable and
	// all four textures of the database.
	if (!p_global.runtime_enable || !p_global.environment_enable || !p_global.light_maps_enable) {
		out.notes.push_back("Enlighten or its light maps are off");
		return out;
	}
	const auto texture = [&](const EbxInstance &p_owner, std::string_view p_field) {
		LightMapTexture t;
		const std::optional<EbxInstance> asset = p_db.follow(p_owner.data(), p_field);
		const std::optional<std::string_view> name = asset ? p_db.name_of(asset->partition().guid()) : std::nullopt;
		if (!name) {
			return t;
		}
		core::Result<core::res::RawRes> res = core::res::read_raw_res(p_mount, core::to_lower_ascii(*name));
		core::res::DxTexture header;
		if (!res || !core::res::DxTexture::parse(res->bytes(), header).ok()) {
			return t;
		}
		t.name = core::to_lower_ascii(*name);
		t.format = header.format;
		t.width = header.width;
		t.height = header.height;
		t.mips = header.mip_count;
		return t;
	};
	// SOURCE: notes R17-EN-lm-multi M1 and M2, checker-confirmed: every registered database in list order, each
	// with its own instance table; a paired one takes its partner's three maps and its own sky-visibility map.
	for (const ProbeDatabase &d : p_global.databases) {
		LightMapDatabase m;
		m.database = d.database;
		m.partner = d.partner;
		core::Result<core::res::EnlightenDatabase> database = core::res::load_enlighten_database(p_mount, d.database);
		if (!database) {
			return database.error();
		}
		m.tiles = std::move(database->terrain_tiles);
		m.instances = std::move(database->mesh_instances);
		const core::EbxPartition *data = d.partner.empty() ? nullptr : p_db.partition_by_name(d.partner);
		const core::EbxPartition *asset = p_db.partition_by_name(d.database);
		if (data != nullptr && asset != nullptr) {
			m.chroma = texture(data->primary(), "StaticIrradianceChromaTexture");
			m.luma = texture(data->primary(), "StaticIrradianceLumaTexture");
			m.direction = texture(data->primary(), "StaticDirectionTexture");
			m.sky_visibility = texture(asset->primary(), "SkyVisibilityTexture");
		}
		if (!m.textured()) {
			out.notes.push_back(d.database + " has no four light-map textures; what it lists takes its probe");
		}
		out.databases.push_back(std::move(m));
	}
	// SOURCE: notes R17-EN-lm-multi M5, checker-confirmed: the terrain takes the first database in list order with
	// a terrain tile and all four textures.
	for (size_t i = 0; i < out.databases.size() && out.terrain < 0; ++i) {
		if (!out.databases[i].tiles.empty() && out.databases[i].textured()) {
			out.terrain = int32_t(i);
		}
	}
	out.atlas = plan_light_map_atlas(out.databases);
	out.on = std::any_of(
			out.databases.begin(), out.databases.end(), [](const LightMapDatabase &p_d) { return p_d.textured(); });
	return out;
}

core::Result<std::vector<LightMapImages>> load_light_map_images(
		const core::LevelMount &p_mount, const LightMapSet &p_set) {
	std::vector<LightMapImages> out(p_set.databases.size());
	for (size_t d = 0; d < p_set.databases.size(); ++d) {
		const LightMapDatabase &database = p_set.databases[d];
		if (!database.textured()) {
			continue;
		}
		const std::pair<const LightMapTexture *, LightMapImage *> images[] = { { &database.chroma, &out[d].chroma },
			{ &database.luma, &out[d].luma }, { &database.direction, &out[d].direction },
			{ &database.sky_visibility, &out[d].sky_visibility } };
		for (const auto &[texture, image] : images) {
			core::Result<LightMapImage> loaded = load_image(p_mount, texture->name);
			if (!loaded) {
				return loaded.error();
			}
			*image = std::move(*loaded);
		}
	}
	return out;
}

core::Result<LightMapImages> load_light_map_atlas(const core::LevelMount &p_mount, const LightMapSet &p_set) {
	core::Result<std::vector<LightMapImages>> images = load_light_map_images(p_mount, p_set);
	if (!images) {
		return images.error();
	}
	LightMapImages out;
	out.chroma = pack_light_map_atlas(p_set.atlas, *images, &LightMapImages::chroma);
	out.luma = pack_light_map_atlas(p_set.atlas, *images, &LightMapImages::luma);
	out.direction = pack_light_map_atlas(p_set.atlas, *images, &LightMapImages::direction);
	out.sky_visibility = pack_light_map_atlas(p_set.atlas, *images, &LightMapImages::sky_visibility);
	return out;
}

// SOURCE: notes R15-EN-surfaces S1 and checker C3: the same mesh asset GUID, translation and the diagonal of rotation
// x scale equal after the 1 cm / 0.01 rounding.
// SOURCE: notes R17-EN-lm-multi M2 and M4, checker-confirmed: the first database in list order whose table holds the
// key wins; a winner without its four textures gives no light map, with no fall-through to a later database.
std::optional<LightMapEntry> match_light_map(
		const LightMapSet &p_set, const core::Guid &p_mesh, const core::level::LevelTransform &p_transform) {
	if (!p_set.on) {
		return std::nullopt;
	}
	const float s = p_transform.scale;
	const std::array<int64_t, 6> want{ key(p_transform.trans.x), key(p_transform.trans.y), key(p_transform.trans.z),
		key(p_transform.right.x * s), key(p_transform.up.y * s), key(p_transform.forward.z * s) };
	for (uint32_t d = 0; d < p_set.databases.size(); ++d) {
		const LightMapDatabase &database = p_set.databases[d];
		for (uint32_t i = 0; i < database.instances.size(); ++i) {
			const EnlightenMeshInstance &e = database.instances[i];
			if (e.mesh != p_mesh) {
				continue;
			}
			const std::array<int64_t, 6> have{ key(e.rows[3].x), key(e.rows[3].y), key(e.rows[3].z), key(e.rows[0].x),
				key(e.rows[1].y), key(e.rows[2].z) };
			if (have == want) {
				return database.textured() ? std::optional<LightMapEntry>(LightMapEntry{ d, i }) : std::nullopt;
			}
		}
	}
	return std::nullopt;
}

const EnlightenMeshInstance *light_map_entry(const LightMapSet &p_set, const LightMapEntry &p_entry) {
	if (p_entry.database >= p_set.databases.size() ||
			p_entry.entry >= p_set.databases[p_entry.database].instances.size()) {
		return nullptr;
	}
	return &p_set.databases[p_entry.database].instances[p_entry.entry];
}

// WHY: Godot binds one texture per light map, so the databases' maps stack in one atlas; clamping a fetch to its
// database's edge texel centres gives what a clamp sampler gives at that texture's own edge.
LightMapAtlas plan_light_map_atlas(const std::vector<LightMapDatabase> &p_databases) {
	LightMapAtlas out;
	for (const LightMapDatabase &d : p_databases) {
		if (!d.textured() || d.luma.width == 0 || d.luma.height == 0) {
			out.rects.emplace_back();
			continue;
		}
		out.rects.push_back(LightMapAtlasRect{ 0, out.height, d.luma.width, d.luma.height });
		out.width = std::max(out.width, d.luma.width);
		out.height += d.luma.height;
	}
	return out;
}

std::array<float, 2> atlas_uv(const LightMapAtlasRect &p_rect, const LightMapAtlas &p_atlas, float p_u, float p_v) {
	return { (float(p_rect.x) + p_u * float(p_rect.width)) / float(p_atlas.width),
		(float(p_rect.y) + p_v * float(p_rect.height)) / float(p_atlas.height) };
}

std::array<float, 4> atlas_clamp(const LightMapAtlasRect &p_rect, const LightMapAtlas &p_atlas) {
	return { (float(p_rect.x) + 0.5f) / float(p_atlas.width), (float(p_rect.y) + 0.5f) / float(p_atlas.height),
		(float(p_rect.x + p_rect.width) - 0.5f) / float(p_atlas.width),
		(float(p_rect.y + p_rect.height) - 0.5f) / float(p_atlas.height) };
}

LightMapImage pack_light_map_atlas(const LightMapAtlas &p_atlas, const std::vector<LightMapImages> &p_images,
		LightMapImage LightMapImages::*p_map) {
	LightMapImage out;
	out.width = p_atlas.width;
	out.height = p_atlas.height;
	out.texels.assign(size_t(out.width) * out.height, std::array<float, 4>{});
	for (size_t d = 0; d < p_atlas.rects.size() && d < p_images.size(); ++d) {
		const LightMapImage &image = p_images[d].*p_map;
		if (!p_atlas.rects[d] || image.width != p_atlas.rects[d]->width || image.height != p_atlas.rects[d]->height) {
			continue;
		}
		const LightMapAtlasRect &r = *p_atlas.rects[d];
		for (uint32_t y = 0; y < r.height; ++y) {
			std::copy_n(image.texels.begin() + ptrdiff_t(size_t(y) * r.width), r.width,
					out.texels.begin() + ptrdiff_t(size_t(r.y + y) * out.width + r.x));
		}
	}
	return out;
}

// SOURCE: notes R17-EN-lm-decals D5, checker-confirmed: the mesh light-map sampler is MIN_MAG_MIP_LINEAR with CLAMP
// on U, V and W over one mip, so a fetch is bilinear with the edge texels repeated.
std::array<float, 4> sample_light_map(const LightMapImage &p_image, float p_u, float p_v) {
	if (p_image.texels.empty()) {
		return {};
	}
	const float x = p_u * float(p_image.width) - 0.5f;
	const float y = p_v * float(p_image.height) - 0.5f;
	const float fx = std::floor(x), fy = std::floor(y);
	const float ax = x - fx, ay = y - fy;
	const int64_t x0 = int64_t(fx), y0 = int64_t(fy);
	std::array<float, 4> out{};
	const std::array<float, 4> c00 = texel(p_image, x0, y0), c10 = texel(p_image, x0 + 1, y0),
							   c01 = texel(p_image, x0, y0 + 1), c11 = texel(p_image, x0 + 1, y0 + 1);
	for (size_t c = 0; c < 4; ++c) {
		out[c] = (c00[c] * (1.0f - ax) + c10[c] * ax) * (1.0f - ay) + (c01[c] * (1.0f - ax) + c11[c] * ax) * ay;
	}
	return out;
}

std::array<float, 4> sample_light_map_clamped(
		const LightMapImage &p_image, float p_u, float p_v, const std::array<float, 4> &p_clamp) {
	return sample_light_map(p_image, std::clamp(p_u, p_clamp[0], p_clamp[2]), std::clamp(p_v, p_clamp[1], p_clamp[3]));
}

// SOURCE: notes R17-EN-lm-decals D3 and R17-EN-lm-multi M5, checker-confirmed: a terrain tile is the first record
// whose x and z ranges hold the patch AABB centre (x and z inclusive), else none.
int32_t terrain_tile_at(const LightMapSet &p_set, float p_x, float p_z) {
	if (p_set.terrain < 0 || size_t(p_set.terrain) >= p_set.databases.size()) {
		return -1;
	}
	const std::vector<EnlightenTerrainTile> &tiles = p_set.databases[size_t(p_set.terrain)].tiles;
	for (size_t i = 0; i < tiles.size(); ++i) {
		const EnlightenTerrainTile &t = tiles[i];
		if (p_x < t.min.x || p_x > t.max.x || p_z < t.min.z || p_z > t.max.z) {
			continue;
		}
		return int32_t(i);
	}
	return -1;
}

// SOURCE: notes R17-EN-lm-decals D3 and R17-EN-lm-multi M5: the patch-tile table holds a tile index or -1 for none.
// The shader decodes the float texel with floor(x + 0.5), so -1 stays negative (no hit) and a tile k stays k.
int32_t terrain_patch_tile_decode(float p_stored) {
	return int32_t(std::floor(p_stored + 0.5f));
}

// SOURCE: notes R17-EN-lm-decals D3 and R17-EN-lm-multi M5, checker-confirmed: patch build takes the first tile of
// the chosen terrain database holding the patch AABB centre (inclusive), else none; shipped patches straddle 0.
std::vector<int16_t> terrain_patch_tiles(const LightMapSet &p_set, const std::array<float, 2> &p_origin,
		float p_patch, uint32_t p_columns, uint32_t p_rows, const core::level::LevelTransform &p_transform) {
	if (!(p_patch > 0.0f) || p_columns == 0 || p_rows == 0) {
		return {};
	}
	std::vector<int16_t> out(size_t(p_columns) * p_rows, -1);
	for (uint32_t z = 0; z < p_rows; ++z) {
		for (uint32_t x = 0; x < p_columns; ++x) {
			const float cx = p_origin[0] + (float(x) + 0.5f) * p_patch;
			const float cz = p_origin[1] + (float(z) + 0.5f) * p_patch;
			const core::Vec3 centre = p_transform.transform_point({ cx, 0.0f, cz });
			const int32_t tile = terrain_tile_at(p_set, centre.x, centre.z);
			if (tile >= 0 && tile <= 32767) {
				out[size_t(z) * p_columns + x] = int16_t(tile);
			}
		}
	}
	return out;
}

TerrainPatchAxes terrain_patch_local_axes(const core::level::LevelTransform &p_transform) {
	using core::vec::cross;
	using core::vec::dot;
	using core::vec::scale;
	const core::Vec3 c0 = scale(p_transform.right, p_transform.scale);
	const core::Vec3 c1 = scale(p_transform.up, p_transform.scale);
	const core::Vec3 c2 = scale(p_transform.forward, p_transform.scale);
	const core::Vec3 r0 = cross(c1, c2);
	const core::Vec3 r2 = cross(c0, c1);
	const float det = dot(c0, r0);
	TerrainPatchAxes out;
	if (std::fabs(det) < 1e-12f) {
		out.local_x = { 1.0f, 0.0f, 0.0f, -p_transform.trans.x };
		out.local_z = { 0.0f, 0.0f, 1.0f, -p_transform.trans.z };
		return out;
	}
	const core::Vec3 row0 = scale(r0, 1.0f / det);
	const core::Vec3 row2 = scale(r2, 1.0f / det);
	out.local_x = { row0.x, row0.y, row0.z, -dot(row0, p_transform.trans) };
	out.local_z = { row2.x, row2.y, row2.z, -dot(row2, p_transform.trans) };
	return out;
}

// SOURCE: notes R15-EN-surfaces S6 and checker C6: the chosen tile's UV from tile-relative a, b through UvTransform
// and UvTranslation, E = 16 luma w (0.5 + 0.5 n_y); a tile selected by the patch centre applies to every patch pixel.
// SOURCE: notes R19-EN-lm-bind TV1 and checker: terrain maps sample s1 ANISOTROPIC max 2, clamp U/V/W, zero bias,
// and a magnified one-mip fetch equals bilinear clamp, which this CPU helper models, not the GPU's minified anisotropy.
std::optional<std::array<float, 3>> terrain_light_map_irradiance(const LightMapSet &p_set,
		const std::vector<LightMapImages> &p_images, int32_t p_tile, float p_x, float p_z, float p_normal_y) {
	if (p_set.terrain < 0 || size_t(p_set.terrain) >= p_images.size() || p_tile < 0) {
		return std::nullopt;
	}
	const std::vector<EnlightenTerrainTile> &tiles = p_set.databases[size_t(p_set.terrain)].tiles;
	if (size_t(p_tile) >= tiles.size()) {
		return std::nullopt;
	}
	const LightMapImages &images = p_images[size_t(p_set.terrain)];
	const EnlightenTerrainTile &t = tiles[size_t(p_tile)];
	const float a = (p_x - t.min.x) / (t.max.x - t.min.x);
	const float b = (p_z - t.min.z) / (t.max.z - t.min.z);
	const float u = t.uv_transform[0] * a + t.uv_transform[1] * b + t.uv_translation[0];
	const float v = t.uv_transform[2] * a + t.uv_transform[3] * b + t.uv_translation[1];
	const float luma = sample_light_map(images.luma, u, v)[0];
	const std::array<float, 3> w = weights(sample_light_map(images.chroma, u, v));
	const float facing = 0.5f + 0.5f * p_normal_y;
	return std::array<float, 3>{ kLumaScale * luma * w[0] * facing, kLumaScale * luma * w[1] * facing,
		kLumaScale * luma * w[2] * facing };
}

// SOURCE: notes R15-EN-surfaces S4: u' = T.x u + T.y v + Tr.x, v' = T.z u + T.w v + Tr.y on the RadiosityTexCoord.
std::array<float, 2> light_map_uv(const EnlightenMeshInstance &p_entry, float p_u, float p_v) {
	return { p_entry.uv_transform[0] * p_u + p_entry.uv_transform[1] * p_v + p_entry.uv_translation[0],
		p_entry.uv_transform[2] * p_u + p_entry.uv_transform[3] * p_v + p_entry.uv_translation[1] };
}

// SOURCE: notes R15-EN-surfaces S5 and checker C2: d = (2b - 1, 2g - 1, 2r - 1) unnormalised, E = 16 luma w
// (0.5 n . d + 0.5) / max(a, 0.0001).
std::array<float, 3> mesh_light_map_irradiance(
		const LightMapImages &p_images, float p_u, float p_v, const core::Vec3 &p_normal) {
	const float luma = sample_light_map(p_images.luma, p_u, p_v)[0];
	const std::array<float, 3> w = weights(sample_light_map(p_images.chroma, p_u, p_v));
	const std::array<float, 4> dir = sample_light_map(p_images.direction, p_u, p_v);
	const float d_dot_n = (2.0f * dir[2] - 1.0f) * p_normal.x + (2.0f * dir[1] - 1.0f) * p_normal.y +
			(2.0f * dir[0] - 1.0f) * p_normal.z;
	const float f = (0.5f * d_dot_n + 0.5f) / std::max(dir[3], kRescaleFloor);
	return { kLumaScale * luma * w[0] * f, kLumaScale * luma * w[1] * f, kLumaScale * luma * w[2] * f };
}

// SOURCE: notes R19-MT-edgedec D4 and checker, R15-VG-gbuf3 F3: target 3 = RGBM(E) with m = ceil(255 x min(1,
// max(E / 8, 1e-6))) / 255 (round toward +infinity), rgb = (E / 8) / m and alpha = m; target 2 = 0.
std::array<float, 4> target3_rgbm(const std::array<float, 3> &p_e) {
	const float peak =
			std::max({ p_e[0] / kTarget3Scale, p_e[1] / kTarget3Scale, p_e[2] / kTarget3Scale, kTarget3Floor });
	const float m = std::ceil(255.0f * std::min(1.0f, peak)) / 255.0f;
	return { p_e[0] / kTarget3Scale / m, p_e[1] / kTarget3Scale / m, p_e[2] / kTarget3Scale / m, m };
}

// SOURCE: notes R17-VG-leafdata L1, F3 checker-confirmed: the engine rounds nothing but the multiplier's ceil; rgb
// goes to the GPU's UNORM store.
// INFERRED: the store rounds to nearest, halves away from zero (L1 tags the hardware rule inferred; LV2 lets a half
// step land either way). Settle: a captured target 3.
std::array<float, 3> target3_round_trip(const std::array<float, 3> &p_e) {
	const std::array<float, 4> rgbm = target3_rgbm(p_e);
	std::array<float, 3> out{};
	for (size_t c = 0; c < 3; ++c) {
		const float stored = std::round(std::clamp(rgbm[c], 0.0f, 1.0f) * 255.0f) / 255.0f;
		out[c] = stored * rgbm[3] * kTarget3Scale;
	}
	return out;
}

// SOURCE: notes R15-EN-surfaces checker C1: only the light-map-capable shaders carry a LightMap variant, the ones
// whose solutions bind the light-map textures.
bool has_light_map_variant(const SurfaceShader &p_shader) {
	for (const ShaderSolution &s : p_shader.solutions) {
		if (!s.pixel_program) {
			continue;
		}
		core::Result<dxbc::Program> pixel = dxbc::parse(*s.pixel_program);
		if (pixel && pixel->binding(dxbc::BindingType::Texture, kLightMapLumaBinding) != nullptr) {
			return true;
		}
	}
	return false;
}

// SOURCE: notes R15-EN-object-probe P1, checker C2 and C3: a tree's slot at its position, a mesh entity's at its local
// box centre in the world; a LightProbe mesh takes the nearest authored probe, the others interpolate.
// SOURCE: notes R15-EN-object-probe P4: a static object is sampled once, on its first visible frame.
// INFERRED: the mesh's local box is its MeshSet's stored bounds. Settle: the box the slot allocation reads, named.
core::Vec3 instance_probe_position(const LevelScenePlan &p_plan, const SceneInstancePlan &p_instance) {
	if (p_instance.tree != kNoSceneTree || p_instance.mesh >= p_plan.meshes.size() ||
			!p_plan.meshes[p_instance.mesh].local_box) {
		return p_instance.transform.trans;
	}
	const SceneMeshPlan &mesh = p_plan.meshes[p_instance.mesh];
	const std::array<core::Vec3, 2> &b = *mesh.local_box;
	core::Vec3 c{ 0.5f * (b[0].x + b[1].x), 0.5f * (b[0].y + b[1].y), 0.5f * (b[0].z + b[1].z) };
	if (mesh.bake) {
		const std::array<core::Vec3, 3> &m = *mesh.bake;
		c = { m[0].x * c.x + m[0].y * c.y + m[0].z * c.z, m[1].x * c.x + m[1].y * c.y + m[1].z * c.z,
			m[2].x * c.x + m[2].y * c.y + m[2].z * c.z };
	}
	return p_instance.transform.transform_point(c);
}

ObjectSurfaceLight instance_surface_light(const LevelScenePlan &p_plan, const SceneInstancePlan &p_instance) {
	ObjectSurfaceLight out;
	if (p_plan.probe_field.on && p_instance.mesh < p_plan.meshes.size()) {
		const core::Vec3 at = instance_probe_position(p_plan, p_instance);
		out.probe = true;
		out.rows = p_plan.meshes[p_instance.mesh].enlighten_type == EnlightenType::LightProbe &&
						p_instance.tree == kNoSceneTree
				? nearest_authored_probe(p_plan.probe_field, at)
				: sample_probe_field(p_plan.probe_field, at).rows;
	}
	const LightMapSet &maps = p_plan.light_maps;
	// SOURCE: notes R21-EN-forward32 A3 and checker 4, 7: a composite plain draw sets only the probe slot and never
	// reads the entity's light-map entry, in the G-buffer passes and the forward pass alike.
	const bool composite = p_instance.mesh < p_plan.meshes.size() && p_plan.meshes[p_instance.mesh].composite;
	const EnlightenMeshInstance *e =
			!composite && p_instance.light_map ? light_map_entry(maps, *p_instance.light_map) : nullptr;
	if (e != nullptr && p_instance.light_map->database < maps.atlas.rects.size() &&
			maps.atlas.rects[p_instance.light_map->database]) {
		const LightMapAtlasRect &r = *maps.atlas.rects[p_instance.light_map->database];
		const float su = float(r.width) / float(maps.atlas.width), sv = float(r.height) / float(maps.atlas.height);
		const std::array<float, 2> origin = atlas_uv(r, maps.atlas, 0.0f, 0.0f);
		out.light_map = true;
		out.uv_transform = { su * e->uv_transform[0], su * e->uv_transform[1], sv * e->uv_transform[2],
			sv * e->uv_transform[3] };
		out.uv_translation = { su * e->uv_translation[0] + origin[0], sv * e->uv_translation[1] + origin[1] };
		out.uv_clamp = atlas_clamp(r, maps.atlas);
	}
	return out;
}

std::vector<std::array<float, 4>> terrain_tile_texels(const LightMapSet &p_set) {
	std::vector<std::array<float, 4>> out;
	if (p_set.terrain < 0 || size_t(p_set.terrain) >= p_set.atlas.rects.size() ||
			!p_set.atlas.rects[size_t(p_set.terrain)]) {
		return out;
	}
	const LightMapAtlasRect &r = *p_set.atlas.rects[size_t(p_set.terrain)];
	const float su = float(r.width) / float(p_set.atlas.width), sv = float(r.height) / float(p_set.atlas.height);
	const std::array<float, 2> origin = atlas_uv(r, p_set.atlas, 0.0f, 0.0f);
	const std::vector<EnlightenTerrainTile> &tiles = p_set.databases[size_t(p_set.terrain)].tiles;
	out.reserve(tiles.size() * kTerrainTileTexels);
	for (const EnlightenTerrainTile &t : tiles) {
		out.push_back({ t.min.x, t.min.z, t.max.x, t.max.z });
		out.push_back(
				{ su * t.uv_transform[0], su * t.uv_transform[1], sv * t.uv_transform[2], sv * t.uv_transform[3] });
		out.push_back({ su * t.uv_translation[0] + origin[0], sv * t.uv_translation[1] + origin[1], 0.0f, 0.0f });
	}
	return out;
}

std::array<float, 4> terrain_light_clamp(const LightMapSet &p_set) {
	if (p_set.terrain < 0 || size_t(p_set.terrain) >= p_set.atlas.rects.size() ||
			!p_set.atlas.rects[size_t(p_set.terrain)]) {
		return {};
	}
	return atlas_clamp(*p_set.atlas.rects[size_t(p_set.terrain)], p_set.atlas);
}

// SOURCE: notes R19-EN-lm-bind T1 and checker: terrain light maps sample through slot s1, ANISOTROPIC (0x55), clamp
// U/V/W, comparison NEVER, unlimited LOD; the DB/settings override sets bias 0 and max anisotropy 2 by default.
// SOURCE: notes R19-EN-lm-bind Q1 and checker caveat: a second per-draw bias override reads an untraced field, so
// bias 0 at defaults assumes that field is zero; the main terrain layer family's slot 1 record is invariant.
// SOURCE: notes R19-EN-lm-bind Data fields and Not found: the override settings' EBX field names were not resolved.
// Their values are ShaderSystemSettings constructor defaults and no shipped data instance overrides them.
// INFERRED: Godot's filter_linear_mipmap_anisotropic, repeat_disable maps slot s1; project anisotropic value 1 is 2x.
// Settle: a grazing terrain light-map capture compared against retail.
std::string terrain_light_map_sampler_hints() {
	return "filter_linear_mipmap_anisotropic, repeat_disable";
}

std::string surface_light_head(bool p_decal_rows, bool p_terrain) {
	std::string rows;
	if (p_decal_rows) {
		rows = "global uniform sampler2D " + std::string(kDecalSurfaceLightGlobal) +
				" : filter_nearest, repeat_disable;\n";
	} else {
		rows = "instance uniform vec4 " + std::string(kObjectProbeInstance[0]) + ";\ninstance uniform vec4 " +
				std::string(kObjectProbeInstance[1]) + ";\ninstance uniform vec4 " +
				std::string(kObjectProbeInstance[2]) + ";\ninstance uniform vec4 " +
				std::string(kObjectProbeSkyInstance) + ";\ninstance uniform vec4 " + std::string(kLightMapUvInstance) +
				";\ninstance uniform vec4 " + std::string(kLightMapOffsetInstance) + ";\ninstance uniform vec4 " +
				std::string(kLightMapClampInstance) + ";\n";
	}
	const std::string light_map_hints =
			p_terrain ? terrain_light_map_sampler_hints() : std::string("filter_linear, repeat_disable");
	return light_pass_probe_head() + "global uniform float " + std::string(kSurfaceLightGlobal) +
			";\nglobal uniform float " + std::string(kLightMapGlobal) + ";\nglobal uniform sampler2D " +
			std::string(kLightMapLumaGlobal) + " : " + light_map_hints + ";\nglobal uniform sampler2D " +
			std::string(kLightMapChromaGlobal) + " : " + light_map_hints + ";\nglobal uniform sampler2D " +
			std::string(kLightMapDirectionGlobal) + " : filter_linear, repeat_disable;\nglobal uniform sampler2D " +
			std::string(kLightMapSkyGlobal) + " : filter_linear, repeat_disable;\nglobal uniform sampler2D " +
			std::string(kTerrainTilesGlobal) + " : filter_nearest, repeat_disable;\nglobal uniform int " +
			std::string(kTerrainTileCountGlobal) + ";\nglobal uniform vec4 " + std::string(kTerrainLightClampGlobal) +
			";\nuniform sampler2D " + std::string(kTerrainPatchTilesUniform) +
			" : filter_nearest, repeat_disable;\nuniform vec4 " + std::string(kTerrainPatchGridUniform) +
			";\nuniform vec4 " + std::string(kTerrainPatchShapeUniform) + ";\nuniform vec4 " +
			std::string(kTerrainPatchLocalXUniform) + ";\nuniform vec4 " + std::string(kTerrainPatchLocalZUniform) +
			";\n" + rows +
			(p_decal_rows ? "varying vec4 " + std::string(kDecalSurfaceLightUv) + ";\n" :
							"varying vec2 bf3_radiosity_uv;\n") +
			"vec3 bf3_light_map_e(vec2 uv, float facing) {\n"
			"\tfloat luma = texture(" +
			std::string(kLightMapLumaGlobal) + ", uv).r;\n\tvec2 c = texture(" + std::string(kLightMapChromaGlobal) +
			", uv).rg;\n" + "\treturn 16.0 * luma * vec3(c.g, 1.0 - c.g - c.r, c.r) * facing;\n" + "}\n";
}

// SOURCE: notes R17-EN-lm-decals D1 and its checker: a decal pixel keeps the target 3 under it, so each merged
// placed-decal piece carries its source instance's probe and light-map rows in a global texel grid.
std::string decal_surface_light_fragment() {
	const std::string fetch("texelFetch(" + std::string(kDecalSurfaceLightGlobal) + ", bf3_dsl_row + ivec2(");
	return "\tint bf3_dsl_i = int(" + std::string(kDecalSurfaceLightBase) +
			" + 0.5) + int(" + std::string(kDecalSurfaceLightUv) + ".z + 0.5);\n"
			"\tivec2 bf3_dsl_row = ivec2((bf3_dsl_i & 63) * 8, bf3_dsl_i >> 6);\n"
			"\tvec4 " + std::string(kObjectProbeInstance[0]) + " = " + fetch + "0, 0), 0);\n"
			"\tvec4 " + std::string(kObjectProbeInstance[1]) + " = " + fetch + "1, 0), 0);\n"
			"\tvec4 " + std::string(kObjectProbeInstance[2]) + " = " + fetch + "2, 0), 0);\n"
			"\tvec4 " + std::string(kObjectProbeVisibilityInstance) + " = " + fetch + "3, 0), 0);\n"
			"\tvec4 " + std::string(kLightMapUvInstance) + " = " + fetch + "4, 0), 0);\n"
			"\tvec4 " + std::string(kLightMapOffsetInstance) + " = " + fetch + "5, 0), 0);\n"
			"\tvec4 " + std::string(kLightMapClampInstance) + " = " + fetch + "6, 0), 0);\n";
}

std::string decal_surface_light_vertex() {
	return "\t" + std::string(kDecalSurfaceLightUv) + " = vec4(CUSTOM1.xy, CUSTOM0.z, 0.0);\n";
}

std::string surface_light_vertex() {
	return "\tbf3_radiosity_uv = CUSTOM1.xy;\n";
}

// SOURCE: notes R15-EN-surfaces S2 and checker C4: the light maps' own gates decide a light-mapped draw, not
// LightProbeEnable.
std::string surface_light_map_branch(std::string_view p_radiosity_uv) {
	return "\tif (" + std::string(kLightMapOffsetInstance) + ".z > 0.5 && " + std::string(kLightMapGlobal) +
			" > 0.5) {\n"
			"\t\tvec2 bf3_sl_uv = clamp(vec2(dot(" +
			std::string(kLightMapUvInstance) + ".xy, " + std::string(p_radiosity_uv) + "), dot(" +
			std::string(kLightMapUvInstance) + ".zw, " + std::string(p_radiosity_uv) + ")) + " +
			std::string(kLightMapOffsetInstance) + ".xy, " +
			std::string(kLightMapClampInstance) + ".xy, " + std::string(kLightMapClampInstance) +
			".zw);\n"
			"\t\tvec4 bf3_sl_d = texture(" +
			std::string(kLightMapDirectionGlobal) +
			", bf3_sl_uv);\n"
			"\t\tfloat bf3_sl_f = (0.5 * dot(bf3_sl_n, bf3_sl_d.bgr * 2.0 - 1.0) + 0.5) / max(bf3_sl_d.a, 0.0001);\n"
			"\t\tbf3_sl_e = bf3_light_map_e(bf3_sl_uv, bf3_sl_f);\n"
			"\t\tbf3_sl_v = texture(" +
			std::string(kLightMapSkyGlobal) +
			", bf3_sl_uv).r;\n"
			"\t\tbf3_sl_w = 1.0;\n"
			"\t}\n";
}

// SOURCE: notes R15-EN-surfaces S3, S5 and S7: a draw with a light-map entry takes the light map, else its object's
// probe max(0, row . (n, 1)); target 3 is the light pass's whole ambient in the skyVis pass (S10).
// SOURCE: notes R17-EN-skyvis W1 to W3, checker-confirmed: target 2 .x is the sky-visibility map at the light-map
// UV, else the probe's O . (n, 1), else 0; target 2 .z is 0, so the custom envmap's red channel.
// STAND-IN: a light-mapped draw whose shader has no LightMap variant takes its probe instead (census: 5 deferred
// G-buffer slots, 18 instances, 2 levels). Settle: the engine's path (notes R17-EN-lm-decals D4 Not found).
// INFERRED: terrain-scatter meshes take the global probe (notes R15-EN-object-probe P9; its owner inferred in C13).
// Settle: the meshes that terrain-module pass draws, named.
// STAND-IN: effect meshes, with no slot, take the global probe. Settle: emitter slots for mesh particles (notes
// R17-EN-dynprobe-owners checker K7).
// WHY: the dynamic look has no light map, so its offset row's w flags rows that are the slot's record even when zero.
// SOURCE: notes R17-EN-lm-decals D1 and TV1, checker-confirmed: a decal pixel keeps the target 3 under it.
// WHY: Godot multiplies IRRADIANCE by the albedo after its decals, so a Decal's albedo meets this target 3.
std::string surface_light_fragment(std::string_view p_normal, bool p_light_map, std::string_view p_light_map_gate,
		bool p_record_flag, bool p_decal_rows) {
	const std::string r(kObjectProbeInstance[0]), g(kObjectProbeInstance[1]), b(kObjectProbeInstance[2]);
	const std::string radiosity = p_decal_rows ? std::string(kDecalSurfaceLightUv) + ".xy" : "bf3_radiosity_uv";
	return "\tvec3 bf3_sl_n = normalize((INV_VIEW_MATRIX * vec4(" + std::string(p_normal) +
			", 0.0)).xyz);\n"
			"\tbool bf3_sl_own = " +
			(p_record_flag ? std::string(kLightMapOffsetInstance) + ".w > 0.5 || " : std::string()) + "any(notEqual(" +
			r +
			", vec4(0.0)));\n"
			"\tvec4 bf3_sl_n1 = vec4(bf3_sl_n, 1.0);\n\tfloat bf3_sl_w = " +
			std::string(kSurfaceLightGlobal) +
			";\n"
			"\tvec3 bf3_sl_e = max(vec3(dot(bf3_sl_own ? " +
			r + " : bf3_sh_probe_r, bf3_sl_n1), dot(bf3_sl_own ? " + g +
			" : bf3_sh_probe_g, bf3_sl_n1), dot(bf3_sl_own ? " + b +
			" : bf3_sh_probe_b, bf3_sl_n1)), vec3(0.0));\n\tfloat bf3_sl_v = bf3_sl_w * dot(bf3_sl_own ? " +
			std::string(kObjectProbeSkyInstance) + " : " + std::string(kShProbeSkyGlobal) + ", bf3_sl_n1);\n" +
			(!p_light_map
							? std::string()
							: p_light_map_gate.empty()
									? surface_light_map_branch(radiosity)
									: "\tif (" + std::string(p_light_map_gate) + ") {\n" +
											surface_light_map_branch(radiosity) + "\t}\n") +
			"\tIRRADIANCE = vec4(bf3_target3(bf3_sl_e), bf3_sl_w);\n" +
			sky_visibility_radiance("bf3_sl_v", "bf3_target3(bf3_sl_e) * bf3_sl_w", "bf3_sl_n", "0.0");
}

// SOURCE: notes R19-MT-edgedec D4/D6 and checker: edge materials sample the light-map atlas at UV0 and UV1,
// I_k = 16 luma (c.g, 1 - c.g - c.r, c.r), E = I_1 + w (I_0 - I_1), target 2 = 0 and target 3 = RGBM(E).
// INFERRED: Godot filter_linear_mipmap_anisotropic, repeat_disable maps both edge samplers' anisotropic clamp.
// Settle: a grazing edge decoration captured against retail.
std::string edge_light_map_head() {
	return light_pass_probe_head() + "global uniform float " + std::string(kLightMapGlobal) +
			";\nglobal uniform sampler2D " + std::string(kLightMapLumaGlobal) +
			" : filter_linear_mipmap_anisotropic, repeat_disable;\nglobal uniform sampler2D " +
			std::string(kLightMapChromaGlobal) +
			" : filter_linear_mipmap_anisotropic, repeat_disable;\ninstance uniform vec4 " +
			std::string(kObjectProbeInstance[0]) + ";\ninstance uniform vec4 " +
			std::string(kObjectProbeInstance[1]) + ";\ninstance uniform vec4 " +
			std::string(kObjectProbeInstance[2]) + ";\ninstance uniform vec4 " +
			std::string(kObjectProbeSkyInstance) +
			";\nvarying vec4 bf3_edge_uv;\nvarying float bf3_edge_weight;\n";
}

// SOURCE: notes R19-MT-edgedec D4/D5 and checker: the edge LightMap solution blends both sampled UVs by the
// vertex Color0.x weight; without a light-map record the probe solution uses max(0, row . (n, 1)).
std::string edge_light_map_fragment() {
	return "\tvec3 bf3_edge_n = normalize((INV_VIEW_MATRIX * vec4(NORMAL, 0.0)).xyz);\n"
		   "\tvec4 bf3_edge_n1 = vec4(bf3_edge_n, 1.0);\n\tvec3 bf3_edge_e = vec3(0.0);\n"
		   "\tfloat bf3_edge_v = 0.0;\n\tif (" +
		   std::string(kLightMapGlobal) +
		   " > 0.5 && any(notEqual(bf3_edge_uv, vec4(0.0)))) {\n"
		   "\t\tvec2 bf3_edge_uv0 = bf3_edge_uv.xy;\n\t\tvec2 bf3_edge_uv1 = bf3_edge_uv.zw;\n"
		   "\t\tfloat bf3_edge_l0 = texture(" +
		   std::string(kLightMapLumaGlobal) + ", bf3_edge_uv0).r;\n\t\tvec2 bf3_edge_c0 = texture(" +
		   std::string(kLightMapChromaGlobal) + ", bf3_edge_uv0).rg;\n\t\tvec3 bf3_edge_i0 = 16.0 * bf3_edge_l0 * "
		   "vec3(bf3_edge_c0.g, 1.0 - bf3_edge_c0.g - bf3_edge_c0.r, bf3_edge_c0.r);\n"
		   "\t\tfloat bf3_edge_l1 = texture(" +
		   std::string(kLightMapLumaGlobal) + ", bf3_edge_uv1).r;\n\t\tvec2 bf3_edge_c1 = texture(" +
		   std::string(kLightMapChromaGlobal) + ", bf3_edge_uv1).rg;\n\t\tvec3 bf3_edge_i1 = 16.0 * bf3_edge_l1 * "
		   "vec3(bf3_edge_c1.g, 1.0 - bf3_edge_c1.g - bf3_edge_c1.r, bf3_edge_c1.r);\n"
		   "\t\tbf3_edge_e = bf3_edge_i1 + clamp(bf3_edge_weight, 0.0, 1.0) * (bf3_edge_i0 - bf3_edge_i1);\n"
		   "\t} else {\n\t\tbf3_edge_e = max(vec3(dot(" +
		   std::string(kObjectProbeInstance[0]) + ", bf3_edge_n1), dot(" +
		   std::string(kObjectProbeInstance[1]) + ", bf3_edge_n1), dot(" +
		   std::string(kObjectProbeInstance[2]) + ", bf3_edge_n1)), vec3(0.0));\n\t\tbf3_edge_v = dot(" +
		   std::string(kObjectProbeSkyInstance) + ", bf3_edge_n1);\n\t}\n"
		   "\tIRRADIANCE = vec4(bf3_target3(bf3_edge_e), 1.0);\n" +
			sky_visibility_radiance("bf3_edge_v", "bf3_target3(bf3_edge_e)", "bf3_edge_n", "0.0");
}

// SOURCE: notes R17-EN-lm-decals D3 and TV3 and R17-EN-lm-multi M5, checker-confirmed: a patch takes the first tile
// of the terrain database holding the patch AABB centre (inclusive), else none, and every patch pixel uses that tile.
// SOURCE: notes R15-EN-surfaces S6: a patch with no tile, or a level whose database has none, writes zero target 3.
std::string terrain_light_fragment(std::string_view p_world_normal) {
	const std::string grid(kTerrainPatchGridUniform), shape(kTerrainPatchShapeUniform),
			lx(kTerrainPatchLocalXUniform), lz(kTerrainPatchLocalZUniform), patch_tiles(kTerrainPatchTilesUniform);
	return "\tvec3 bf3_tl_p = (INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;\n"
		   "\tvec2 bf3_tl_local = vec2(dot(bf3_tl_p, " +
			lx + ".xyz) + " + lx + ".w, dot(bf3_tl_p, " + lz + ".xyz) + " + lz + ".w);\n"
		   "\tvec2 bf3_tl_cell = floor((bf3_tl_local - " +
			grid + ".xy) * " + grid + ".z);\n"
		   "\tivec2 bf3_tl_ij = ivec2(clamp(bf3_tl_cell, vec2(0.0), " +
			shape + ".xy - vec2(1.0)));\n"
		   "\tint bf3_tl_tile = int(floor(texelFetch(" +
			patch_tiles + ", bf3_tl_ij, 0).r + 0.5));\n"
		   "\tbool bf3_tl_hit = bf3_tl_tile >= 0;\n"
		   "\tvec3 bf3_tl_e = vec3(0.0);\n"
		   "\tif (bf3_tl_hit) {\n"
		   "\t\tvec4 box = texelFetch(" +
			std::string(kTerrainTilesGlobal) + ", ivec2(0, bf3_tl_tile), 0);\n"
		   "\t\tvec4 t = texelFetch(" +
			std::string(kTerrainTilesGlobal) + ", ivec2(1, bf3_tl_tile), 0);\n"
		   "\t\tvec2 o = texelFetch(" +
			std::string(kTerrainTilesGlobal) + ", ivec2(2, bf3_tl_tile), 0).xy;\n"
		   "\t\tvec2 ab = (bf3_tl_p.xz - box.xy) / (box.zw - box.xy);\n"
		   "\t\tvec2 bf3_tl_uv = clamp(vec2(dot(t.xy, ab), dot(t.zw, ab)) + o, " +
			std::string(kTerrainLightClampGlobal) + ".xy, " + std::string(kTerrainLightClampGlobal) + ".zw);\n"
		   "\t\tbf3_tl_e = bf3_light_map_e(bf3_tl_uv, 0.5 + 0.5 * normalize(" +
			std::string(p_world_normal) + ").y);\n"
		   "\t}\n"
		   "\tfloat bf3_tl_on = bf3_tl_hit ? " +
			std::string(kLightMapGlobal) + " : 0.0;\n\tIRRADIANCE = vec4(bf3_target3(bf3_tl_e) * bf3_tl_on, max(bf3_tl_on, " +
			std::string(kSkyVisibilityPassGlobal) + "));\n";
}

bool replaces_sky_ambient(std::string_view p_code) {
	return p_code.find("IRRADIANCE = vec4(bf3_target3(") != std::string_view::npos;
}
}
