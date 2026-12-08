#include "bf3/render/surface_light.h"

#include "bf3/core/res/res_loader.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/core/util/text.h"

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

core::Result<LightMapSet> read_light_maps(
		const core::EbxResolver &p_db, const core::LevelMount &p_mount, const GlobalProbe &p_global) {
	LightMapSet out;
	// SOURCE: notes R15-EN-surfaces S2 and checker C4: light maps need Enable, a mode other than 2, LightMapsEnable and
	// all four textures of the database.
	if (!p_global.runtime_enable || !p_global.environment_enable || !p_global.light_maps_enable) {
		out.notes.push_back("Enlighten or its light maps are off");
		return out;
	}
	const auto texture_name = [&](const EbxInstance &p_owner, std::string_view p_field) {
		const std::optional<EbxInstance> t = p_db.follow(p_owner.data(), p_field);
		const std::optional<std::string_view> name = t ? p_db.name_of(t->partition().guid()) : std::nullopt;
		return name ? core::to_lower_ascii(*name) : std::string();
	};
	for (const ProbeDatabase &d : p_global.databases) {
		if (d.partner.empty()) {
			continue;
		}
		if (!out.database.empty()) {
			// STAND-IN: the light maps of the first paired database only. Settle: a level with several drawn.
			out.notes.push_back(d.database + " is a further paired database; its light maps are not drawn");
			continue;
		}
		const core::EbxPartition *data = p_db.partition_by_name(d.partner);
		const core::EbxPartition *asset = p_db.partition_by_name(d.database);
		if (data == nullptr || asset == nullptr) {
			out.notes.push_back(d.database + ": no StaticEnlightenData or EnlightenDataAsset partition");
			continue;
		}
		out.chroma = texture_name(data->primary(), "StaticIrradianceChromaTexture");
		out.luma = texture_name(data->primary(), "StaticIrradianceLumaTexture");
		out.direction = texture_name(data->primary(), "StaticDirectionTexture");
		out.sky_visibility = texture_name(asset->primary(), "SkyVisibilityTexture");
		if (out.chroma.empty() || out.luma.empty() || out.direction.empty() || out.sky_visibility.empty()) {
			out.notes.push_back(d.database + " lacks one of its four light-map textures");
			continue;
		}
		core::Result<core::res::EnlightenDatabase> database = core::res::load_enlighten_database(p_mount, d.database);
		if (!database) {
			return database.error();
		}
		out.database = d.database;
		out.tiles = std::move(database->terrain_tiles);
		out.instances = std::move(database->mesh_instances);
		out.on = true;
	}
	return out;
}

core::Result<LightMapImages> load_light_map_images(const core::LevelMount &p_mount, const LightMapSet &p_set) {
	LightMapImages out;
	const std::pair<const std::string *, LightMapImage *> images[] = { { &p_set.chroma, &out.chroma },
		{ &p_set.luma, &out.luma }, { &p_set.direction, &out.direction } };
	for (const auto &[name, image] : images) {
		core::Result<LightMapImage> loaded = load_image(p_mount, *name);
		if (!loaded) {
			return loaded.error();
		}
		*image = std::move(*loaded);
	}
	return out;
}

// SOURCE: notes R15-EN-surfaces S1 and checker C3: the same mesh asset GUID, translation and the diagonal of rotation
// x scale equal after the 1 cm / 0.01 rounding; the first hit in table order.
std::optional<uint32_t> match_light_map(
		const LightMapSet &p_set, const core::Guid &p_mesh, const core::level::LevelTransform &p_transform) {
	if (!p_set.on) {
		return std::nullopt;
	}
	const float s = p_transform.scale;
	const std::array<int64_t, 6> want{ key(p_transform.trans.x), key(p_transform.trans.y), key(p_transform.trans.z),
		key(p_transform.right.x * s), key(p_transform.up.y * s), key(p_transform.forward.z * s) };
	for (uint32_t i = 0; i < p_set.instances.size(); ++i) {
		const EnlightenMeshInstance &e = p_set.instances[i];
		if (e.mesh != p_mesh) {
			continue;
		}
		const std::array<int64_t, 6> have{ key(e.rows[3].x), key(e.rows[3].y), key(e.rows[3].z), key(e.rows[0].x),
			key(e.rows[1].y), key(e.rows[2].z) };
		if (have == want) {
			return i;
		}
	}
	return std::nullopt;
}

// INFERRED: the light maps are sampled bilinearly with clamped edges, as notes R15-EN-vectors compute them.
// Settle: the light-map sampler state read (notes R15-EN-surfaces Not found).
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

// SOURCE: notes R15-EN-surfaces S6 and checker C6: the first tile whose x and z ranges hold the point, its UV from the
// tile-relative a, b through UvTransform and UvTranslation, E = 16 luma w (0.5 + 0.5 n_y).
// INFERRED: the pixel's own position picks the tile, where the engine takes the patch's box centre (notes
// R15-EN-vectors C1 assumes the same tile). Settle: openBF3's terrain patches aligned to the tiles.
std::optional<std::array<float, 3>> terrain_light_map_irradiance(
		const LightMapSet &p_set, const LightMapImages &p_images, float p_x, float p_z, float p_normal_y) {
	for (const EnlightenTerrainTile &t : p_set.tiles) {
		if (p_x < t.min.x || p_x > t.max.x || p_z < t.min.z || p_z > t.max.z) {
			continue;
		}
		const float a = (p_x - t.min.x) / (t.max.x - t.min.x);
		const float b = (p_z - t.min.z) / (t.max.z - t.min.z);
		const float u = t.uv_transform[0] * a + t.uv_transform[1] * b + t.uv_translation[0];
		const float v = t.uv_transform[2] * a + t.uv_transform[3] * b + t.uv_translation[1];
		const float luma = sample_light_map(p_images.luma, u, v)[0];
		const std::array<float, 3> w = weights(sample_light_map(p_images.chroma, u, v));
		const float facing = 0.5f + 0.5f * p_normal_y;
		return std::array<float, 3>{ kLumaScale * luma * w[0] * facing, kLumaScale * luma * w[1] * facing,
			kLumaScale * luma * w[2] * facing };
	}
	return std::nullopt;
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

// INFERRED: the UNORM write rounds to nearest (notes R15-VG-gbuf3 F3, a D3D rule). Settle: a captured target 3.
std::array<float, 3> target3_round_trip(const std::array<float, 3> &p_e) {
	const float peak =
			std::max({ p_e[0] / kTarget3Scale, p_e[1] / kTarget3Scale, p_e[2] / kTarget3Scale, kTarget3Floor });
	const float m = std::ceil(255.0f * std::min(1.0f, peak)) / 255.0f;
	std::array<float, 3> out{};
	for (size_t c = 0; c < 3; ++c) {
		const float stored = std::round(std::clamp(p_e[c] / kTarget3Scale / m, 0.0f, 1.0f) * 255.0f) / 255.0f;
		out[c] = stored * m * kTarget3Scale;
	}
	return out;
}

}
