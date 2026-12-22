#include "level_upload.h"

#include "godot_util.h"
#include "surface_light_bridge.h"
#include "texture_ledger.h"

#include "bf3/render/edge_models.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/look_shader.h"
#include "bf3/render/shader_translate.h"
#include "bf3/render/tree_skin.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_vector4_array.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector4.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <set>

namespace bf3::godot_side {

using namespace godot;
namespace render = bf3::render;
using bf3::host::LoadStage;

namespace {

bool graph_programs_off() {
	static const bool off = ("," + user_arg_value("look-off") + ",").find(",programs,") != std::string::npos;
	return off;
}

uint64_t now_us() {

	return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::optional<Vector3> camera_position() {
	const SceneTree *tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop());
	const Camera3D *camera =
			tree != nullptr && tree->get_root() != nullptr ? tree->get_root()->get_camera_3d() : nullptr;
	if (camera == nullptr) {
		return std::nullopt;
	}
	return camera->get_global_position();
}

RID terrain_image(const render::TerrainImage &p_image) {
	const Image::Format format = p_image.format == render::TerrainImageFormat::R8 ? Image::FORMAT_R8
			: p_image.format == render::TerrainImageFormat::Rgba8				  ? Image::FORMAT_RGBA8
																				  : Image::FORMAT_RF;
	const Ref<Image> image = image_from_bytes(p_image.width, p_image.height, format, p_image.data, p_image.mipmaps);
	if (image.is_null() || image->is_empty()) {
		return RID();
	}
	return RenderingServer::get_singleton()->texture_2d_create(image);
}

Image::Format image_format(render::GpuFormat p_format) {
	switch (p_format) {
		case render::GpuFormat::Bc1:
			return Image::FORMAT_DXT1;
		case render::GpuFormat::Bc2:
			return Image::FORMAT_DXT3;
		case render::GpuFormat::Bc3:
			return Image::FORMAT_DXT5;
		case render::GpuFormat::Bc4:
			return Image::FORMAT_RGTC_R;
		case render::GpuFormat::Bc5:
			return Image::FORMAT_RGTC_RG;
		case render::GpuFormat::Rgba8:
			return Image::FORMAT_RGBA8;
		case render::GpuFormat::L8:
			return Image::FORMAT_L8;
		case render::GpuFormat::Rg8:
			return Image::FORMAT_RG8;
	}
	return Image::FORMAT_RGBA8;
}

void octahedron_encode(float p_x, float p_y, float p_z, float &r_u, float &r_v) {
	const float sum = std::fabs(p_x) + std::fabs(p_y) + std::fabs(p_z);
	float nx = p_x / sum, ny = p_y / sum;
	const float nz = p_z / sum;
	float ox, oy;
	if (nz >= 0.0f) {
		ox = nx;
		oy = ny;
	} else {
		ox = (1.0f - std::fabs(ny)) * (nx >= 0.0f ? 1.0f : -1.0f);
		oy = (1.0f - std::fabs(nx)) * (ny >= 0.0f ? 1.0f : -1.0f);
	}
	r_u = ox * 0.5f + 0.5f;
	r_v = oy * 0.5f + 0.5f;
}

void octahedron_tangent_encode(float p_x, float p_y, float p_z, float p_sign, float &r_u, float &r_v) {
	const float bias = 1.0f / 32767.0f;
	octahedron_encode(p_x, p_y, p_z, r_u, r_v);
	r_v = std::max(r_v, bias);
	r_v = r_v * 0.5f + 0.5f;
	r_v = p_sign >= 0.0f ? r_v : 1.0f - r_v;
}

uint16_t unorm16(float p_value) {

	const float v = p_value * 65535.0f;
	return uint16_t(v < 0.0f ? 0.0f : (v > 65535.0f ? 65535.0f : v));
}

void put16(uint8_t *p_dst, uint16_t p_a, uint16_t p_b) {
	std::memcpy(p_dst, &p_a, 2);
	std::memcpy(p_dst + 2, &p_b, 2);
}

// STAND-IN: the plain --look=m1 shader: grey 0.55 without a colour texture, roughness 0.6, no metal, specular 0.5 and
// an alpha cut at 0.5. Settle: the L1 look, which draws through the data's shaders.
std::string shader_code(bool p_alpha, bool p_double_sided) {
	std::string code = "shader_type spatial;\n";
	code += std::string("render_mode blend_mix, depth_draw_opaque, diffuse_burley, specular_schlick_ggx, ") + (p_double_sided ? "cull_disabled" : "cull_back") +
			";\n";
	code += R"(uniform sampler2D albedo_tex : source_color, filter_linear_mipmap_anisotropic, repeat_enable;
uniform sampler2D normal_tex : hint_normal, filter_linear_mipmap_anisotropic, repeat_enable;
uniform bool has_albedo = false;
uniform bool has_normal = false;
uniform vec3 albedo_tint : source_color = vec3(0.55);
uniform float roughness_value = 0.6;
void fragment() {
	vec4 c = has_albedo ? texture(albedo_tex, UV) : vec4(1.0);
	ALBEDO = c.rgb * albedo_tint;
	ROUGHNESS = roughness_value;
	METALLIC = 0.0;
	SPECULAR = 0.5;
	if (has_normal) {
		NORMAL_MAP = vec3(texture(normal_tex, UV).rg, 1.0);
	}
)";
	if (p_alpha) {
		code += "\tALPHA = c.a;\n\tALPHA_SCISSOR_THRESHOLD = 0.5;\n";
	}
	code += "}\n";
	return code;
}

}

std::string look_shader_code(int p_alpha_mode, bool p_double_sided, bool p_viewmodel) {
	// WHY: --look-off=dyn-probes draws the sky-ambient look with the slots off, for before/after captures.
	static const bool sky_ambient = ("," + user_arg_value("look-off") + ",").find(",dyn-probes,") != std::string::npos;
	return sky_ambient ? render::look_shader_code(p_alpha_mode, p_double_sided, p_viewmodel, false, false)
					   : render::object_probe_look_code(p_alpha_mode, p_double_sided, p_viewmodel);
}

int64_t look_uv(uint8_t p_channel) {
	return int64_t(p_channel == render::kLookUvOverlay ? render::kLookUv0 : p_channel);
}

std::string level_shader_code(const std::string &p_code) {
	// WHY: a checks build's --hold-shader-time holds TIME at 0 in the data's translated programs, generic and object
	// look, tree skin, terrain and vehicle shaders, so capture TIME-driven motion (such as the light pass clouds) stops.
	static const bool held = has_check_arg("hold-shader-time");
	return held ? render::hold_shader_time(p_code, "0.0") : p_code;
}

void register_light_pass_globals() {
	static std::atomic<bool> registered{ false };
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr && !registered.exchange(true)) {
		rs->global_shader_parameter_add(
				to_godot(std::string(render::kSunSpecularScaleGlobal)), RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 1.0f);
		rs->global_shader_parameter_add(
				to_godot(std::string(render::kTranslucencyGlobal)), RenderingServer::GLOBAL_VAR_TYPE_VEC3, Vector3());
		for (std::string_view hemisphere :
				{ render::kHemisphereTopGlobal, render::kHemisphereBottomGlobal, render::kHemisphereDirectionGlobal }) {
			rs->global_shader_parameter_add(
					to_godot(std::string(hemisphere)), RenderingServer::GLOBAL_VAR_TYPE_VEC3, Vector3());
		}
		for (std::string_view row : render::kShProbeGlobals) {
			rs->global_shader_parameter_add(
					to_godot(std::string(row)), RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
		}
		rs->global_shader_parameter_add(to_godot(std::string(render::kTreeBonesGlobal)),
				RenderingServer::GLOBAL_VAR_TYPE_SAMPLER2DARRAY, RID());
		const render::LookVec3 &fade = render::kTransparentFadeOff;
		rs->global_shader_parameter_add(to_godot(std::string(render::kTransparentFadeGlobal)),
				RenderingServer::GLOBAL_VAR_TYPE_VEC3, Vector3(fade[0], fade[1], fade[2]));
		for (const auto &[name, global] : render::kOutdoorBlockGlobals) {
			rs->global_shader_parameter_add(
					to_godot(std::string(global)), RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
		}
		for (std::string_view cube : { render::kSkyEnvmapGlobal, render::kSkyEnvmapSrgbGlobal }) {
			rs->global_shader_parameter_add(
					to_godot(std::string(cube)), RenderingServer::GLOBAL_VAR_TYPE_SAMPLERCUBE, RID());
		}
		rs->global_shader_parameter_add(to_godot(std::string(render::kSkyEnvmapSrgbWeightGlobal)),
				RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 0.0f);
		rs->global_shader_parameter_add(
				to_godot(std::string(render::kCloudTextureGlobal)), RenderingServer::GLOBAL_VAR_TYPE_SAMPLER2D, RID());
		rs->global_shader_parameter_add(
				to_godot(std::string(render::kCloudScrollGlobal)), RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
		rs->global_shader_parameter_add(
				to_godot(std::string(render::kCloudShapeGlobal)), RenderingServer::GLOBAL_VAR_TYPE_VEC2, Vector2());
		rs->global_shader_parameter_add(
				to_godot(std::string(render::kCloudLightGlobal)), RenderingServer::GLOBAL_VAR_TYPE_VEC3, Vector3());
		rs->global_shader_parameter_add(to_godot(std::string(render::kSkyEnvmapScaleGlobal)),
				RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 1.0f);
		rs->global_shader_parameter_add(
				to_godot(std::string(render::kSkyCloudClockGlobal)), RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 0.0f);
		register_surface_light_globals();
	}
}

void register_shader_param_globals(const std::vector<std::string> &p_names) {
	static std::mutex mutex;
	static std::set<std::string> added;
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs == nullptr) {
		return;
	}
	std::lock_guard lock(mutex);
	for (const std::string &name : p_names) {
		const std::string global = render::look_shader_param_global_name(name);
		if (added.insert(global).second) {
			rs->global_shader_parameter_add(to_godot(global), RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
		}
	}
}

void set_look_params(const RID &p_material, const render::MaterialSlot &p_slot, bool p_has_albedo, bool p_glass,
		const std::optional<std::array<float, 3>> &p_flat, bool p_flat_unlit) {
	RenderingServer *rs = RenderingServer::get_singleton();
	// STAND-IN: grey 0.55 without a colour texture, roughness 0.6 without SmoothnessRegular, glass roughness 0.1.
	// Settle: the shader's own constants for these slots.
	Color tint = p_has_albedo ? Color(1, 1, 1) : Color(0.55f, 0.55f, 0.55f);
	// INFERRED: DiffuseDarkening multiplies the colour and SmoothnessRegular.x is 1 - roughness. Settle: the shader
	// programs that read them.
	if (const std::array<float, 4> *dark = p_slot.vector("DiffuseDarkening")) {
		tint = Color(tint.r * (*dark)[0], tint.g * (*dark)[1], tint.b * (*dark)[2]);
	}
	float roughness = 0.6f;
	if (const std::array<float, 4> *smooth = p_slot.vector("SmoothnessRegular")) {
		roughness = std::clamp(1.0f - (*smooth)[0], 0.05f, 1.0f);
	}
	if (p_glass) {
		roughness = 0.1f;
		if (!p_has_albedo) {
			tint = Color(render::kLookGlassTint, render::kLookGlassTint, render::kLookGlassTint);
		}
	}
	if (p_flat) {
		const std::array<float, 3> &flat = *p_flat;
		if (p_flat_unlit) {
			tint = Color(0, 0, 0);
			rs->material_set_param(p_material, "specular_value", 0.0f);
			rs->material_set_param(p_material, "emission_value", Vector3(flat[0], flat[1], flat[2]));
		} else {
			tint = Color(flat[0], flat[1], flat[2]);
		}
	}
	rs->material_set_param(p_material, "albedo_tint", tint);
	rs->material_set_param(p_material, "roughness_value", roughness);
}

Transform3D instance_transform(const bf3::core::level::LevelTransform &p_t) {

	const float s = p_t.scale;
	return Transform3D(Basis(p_t.right[0] * s, p_t.up[0] * s, p_t.forward[0] * s, p_t.right[1] * s, p_t.up[1] * s, p_t.forward[1] * s, p_t.right[2] * s,
							   p_t.up[2] * s, p_t.forward[2] * s),
			Vector3(p_t.trans[0], p_t.trans[1], p_t.trans[2]));
}

Dictionary encode_rs_surface(const render::PreparedSurface &p_surface, const RID &p_material) {
	RenderingServer *rs = RenderingServer::get_singleton();
	const int64_t vc = int64_t(p_surface.vertex_count());
	if (vc > (int64_t(1) << 28) || p_surface.indices.size() > (size_t(1) << 30)) {
		return Dictionary();
	}
	const int32_t vc32 = int32_t(vc);
	const bool normals = p_surface.normals.size() == size_t(vc) * 3 && vc > 0;
	const bool tangents = normals && p_surface.tangents.size() == size_t(vc) * 4;
	const bool uv0 = p_surface.uv0.size() == size_t(vc) * 2 && vc > 0;
	const bool uv1 = uv0 && p_surface.uv1.size() == size_t(vc) * 2;
	const bool uv2 = p_surface.uv2.size() == size_t(vc) * 2 && vc > 0;
	const bool radiosity = p_surface.uv_radiosity.size() == size_t(vc) * 2 && vc > 0;
	const bool receiver_uv2 = p_surface.receiver_uv2.size() == size_t(vc) * 2 && vc > 0;
	const bool receiver_tangent = p_surface.receiver_tangent.size() == size_t(vc) * 4 && vc > 0;
	const bool colors = p_surface.colors.size() == size_t(vc) * 4 && vc > 0;
	const bool decal_light = p_surface.decal_light.size() == size_t(vc) && vc > 0;
	const bool skin = p_surface.bones.size() == size_t(vc) * 4 && p_surface.weights.size() == size_t(vc) * 4 && vc > 0;
	uint64_t format = RenderingServer::ARRAY_FORMAT_VERTEX | RenderingServer::ARRAY_FORMAT_INDEX | RenderingServer::ARRAY_FLAG_FORMAT_CURRENT_VERSION;
	if (normals) {
		format |= RenderingServer::ARRAY_FORMAT_NORMAL | RenderingServer::ARRAY_FORMAT_TANGENT;
	}
	if (uv0) {
		format |= RenderingServer::ARRAY_FORMAT_TEX_UV;
	}
	if (uv1) {
		format |= RenderingServer::ARRAY_FORMAT_TEX_UV2;
	}
	if (colors) {
		format |= RenderingServer::ARRAY_FORMAT_COLOR;
	}
	if (uv2 || decal_light) {
		const RenderingServer::ArrayCustomFormat custom0 =
				decal_light ? RenderingServer::ARRAY_CUSTOM_RGBA_FLOAT : RenderingServer::ARRAY_CUSTOM_RG_FLOAT;
		format |= RenderingServer::ARRAY_FORMAT_CUSTOM0 |
				(uint64_t(custom0) << RenderingServer::ARRAY_FORMAT_CUSTOM0_SHIFT);
	}
	if (radiosity) {
		format |= RenderingServer::ARRAY_FORMAT_CUSTOM1 |
				(uint64_t(RenderingServer::ARRAY_CUSTOM_RG_FLOAT) << RenderingServer::ARRAY_FORMAT_CUSTOM1_SHIFT);
	}
	if (receiver_uv2) {
		format |= RenderingServer::ARRAY_FORMAT_CUSTOM2 |
				(uint64_t(RenderingServer::ARRAY_CUSTOM_RG_FLOAT) << RenderingServer::ARRAY_FORMAT_CUSTOM2_SHIFT);
	}
	if (receiver_tangent) {
		format |= RenderingServer::ARRAY_FORMAT_CUSTOM3 |
				(uint64_t(RenderingServer::ARRAY_CUSTOM_RGBA_FLOAT) << RenderingServer::ARRAY_FORMAT_CUSTOM3_SHIFT);
	}
	if (skin) {
		format |= RenderingServer::ARRAY_FORMAT_BONES | RenderingServer::ARRAY_FORMAT_WEIGHTS;
	}
	const BitField<RenderingServer::ArrayFormat> f = int64_t(format);
	const int64_t vstride = rs->mesh_surface_get_format_vertex_stride(f, vc32);
	const int64_t nstride = rs->mesh_surface_get_format_normal_tangent_stride(f, vc32);
	const int64_t astride = rs->mesh_surface_get_format_attribute_stride(f, vc32);
	const int64_t istride = rs->mesh_surface_get_format_index_stride(f, vc32);
	const int64_t off_normal = normals ? rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_NORMAL) : 0;
	const int64_t off_tangent = normals ? rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_TANGENT) : 0;
	const int64_t off_uv0 = uv0 ? rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_TEX_UV) : 0;
	const int64_t off_uv1 = uv1 ? rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_TEX_UV2) : 0;
	const int64_t off_color = colors ? rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_COLOR) : 0;
	const int64_t off_uv2 =
			(uv2 || decal_light) ? rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_CUSTOM0) : 0;
	const int64_t off_radiosity =
			radiosity ? rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_CUSTOM1) : 0;
	const int64_t off_receiver_uv2 =
			receiver_uv2 ? rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_CUSTOM2) : 0;
	const int64_t off_receiver_tangent =
			receiver_tangent ? rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_CUSTOM3) : 0;

	PackedByteArray vertex;
	vertex.resize(vc * (vstride + (normals ? nstride : 0)));
	uint8_t *vw = vertex.ptrw();
	Vector3 lo, hi;
	for (int64_t i = 0; i < vc; ++i) {
		const float *p = &p_surface.positions[size_t(i) * 3];
		std::memcpy(vw + i * vstride, p, 12);
		const Vector3 v(p[0], p[1], p[2]);
		if (i == 0) {
			lo = hi = v;
		} else {
			lo = Vector3(std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z));
			hi = Vector3(std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z));
		}
		if (!normals) {
			continue;
		}
		const float *n = &p_surface.normals[size_t(i) * 3];
		float u, w;
		octahedron_encode(n[0], n[1], n[2], u, w);
		put16(vw + off_normal + i * nstride, unorm16(u), unorm16(w));
		if (tangents) {
			const float *t = &p_surface.tangents[size_t(i) * 4];
			octahedron_tangent_encode(t[0], t[1], t[2], t[3], u, w);
		} else {

			const Vector3 nn = Vector3(n[0], n[1], n[2]);
			const Vector3 t = Vector3(nn.z, -nn.x, nn.y).cross(nn.normalized()).normalized();
			octahedron_tangent_encode(t.x, t.y, t.z, 1.0f, u, w);
		}
		uint16_t tu = unorm16(u), tv = unorm16(w);
		if (tu == 0 && tv == 65535) {
			tu = 65535;
		}
		put16(vw + off_tangent + i * nstride, tu, tv);
	}
	PackedByteArray attributes;
	if (astride > 0) {
		attributes.resize(vc * astride);
		uint8_t *aw = attributes.ptrw();
		for (int64_t i = 0; i < vc; ++i) {
			if (uv0) {
				std::memcpy(aw + off_uv0 + i * astride, &p_surface.uv0[size_t(i) * 2], 8);
			}
			if (uv1) {
				std::memcpy(aw + off_uv1 + i * astride, &p_surface.uv1[size_t(i) * 2], 8);
			}
			if (colors) {
				std::memcpy(aw + off_color + i * astride, &p_surface.colors[size_t(i) * 4], 4);
			}
			if (uv2 || decal_light) {
				if (decal_light) {
					const float custom0[4] = { uv2 ? p_surface.uv2[size_t(i) * 2] : 0.0f,
						uv2 ? p_surface.uv2[size_t(i) * 2 + 1] : 0.0f, float(p_surface.decal_light[size_t(i)]), 0.0f };
					std::memcpy(aw + off_uv2 + i * astride, custom0, 16);
				} else {
					std::memcpy(aw + off_uv2 + i * astride, &p_surface.uv2[size_t(i) * 2], 8);
				}
			}
			if (radiosity) {
				std::memcpy(aw + off_radiosity + i * astride, &p_surface.uv_radiosity[size_t(i) * 2], 8);
			}
			if (receiver_uv2) {
				std::memcpy(aw + off_receiver_uv2 + i * astride, &p_surface.receiver_uv2[size_t(i) * 2], 8);
			}
			if (receiver_tangent) {
				std::memcpy(aw + off_receiver_tangent + i * astride, &p_surface.receiver_tangent[size_t(i) * 4], 16);
			}
		}
	}
	PackedByteArray skin_data;
	if (skin) {
		const int64_t sstride = rs->mesh_surface_get_format_skin_stride(f, vc32);
		const int64_t off_bones = rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_BONES);
		const int64_t off_weights = rs->mesh_surface_get_format_offset(f, vc32, RenderingServer::ARRAY_WEIGHTS);
		skin_data.resize(vc * sstride);
		uint8_t *sw = skin_data.ptrw();
		for (int64_t i = 0; i < vc; ++i) {
			for (size_t l = 0; l < 4; ++l) {
				const uint16_t bone = uint16_t(std::clamp(p_surface.bones[size_t(i) * 4 + l], 0, 65535));
				const uint16_t weight = unorm16(std::clamp(p_surface.weights[size_t(i) * 4 + l], 0.0f, 1.0f));
				std::memcpy(sw + off_bones + i * sstride + int64_t(l) * 2, &bone, 2);
				std::memcpy(sw + off_weights + i * sstride + int64_t(l) * 2, &weight, 2);
			}
		}
	}
	const int64_t ic = int64_t(p_surface.indices.size());
	PackedByteArray index;
	index.resize(ic * istride);
	uint8_t *iw = index.ptrw();
	for (int64_t i = 0; i < ic; ++i) {
		const int32_t v = p_surface.indices[size_t(i)];
		if (istride == 2) {
			const uint16_t s = uint16_t(v);
			std::memcpy(iw + i * 2, &s, 2);
		} else {
			std::memcpy(iw + i * 4, &v, 4);
		}
	}

	Dictionary d;
	d["primitive"] = int64_t(RenderingServer::PRIMITIVE_TRIANGLES);
	d["format"] = int64_t(format);
	d["vertex_data"] = vertex;
	d["vertex_count"] = vc;
	if (astride > 0) {
		d["attribute_data"] = attributes;
	}
	if (skin) {
		d["skin_data"] = skin_data;
	}
	d["index_data"] = index;
	d["index_count"] = ic;
	d["aabb"] = AABB(lo, hi - lo);
	d["uv_scale"] = Vector4();
	if (p_material.is_valid()) {
		d["material"] = p_material;
	}
	return d;
}

LevelUpload::LevelUpload() = default;

LevelUpload::~LevelUpload() = default;

void LevelUpload::begin(std::shared_ptr<const render::LevelScenePlan> p_plan, const RID &p_scenario, bf3::host::LoadProgress *p_progress,
		const Options &p_options) {
	plan_ = std::move(p_plan);
	scenario_ = p_scenario;
	progress_ = p_progress;
	options_ = p_options;
	const render::LevelScenePlan &plan = *plan_;
	materials_.assign(plan.materials.size(), RID());
	glow_materials_.assign(plan.materials.size(), RID());
	terrain_materials_.assign(plan.terrains.size(), RID());
	textures_.assign(plan.textures.size(), RID());
	meshes_.assign(plan.meshes.size(), RID());
	mesh_surface_slots_.assign(plan.meshes.size(), {});
	terrain_meshes_.assign(plan.terrains.size(), RID());
	mesh_bounds_.assign(plan.meshes.size(), std::nullopt);
	terrain_bounds_.assign(plan.terrains.size(), std::nullopt);
	world_bounds_.reset();
	instances_by_mesh_.assign(plan.meshes.size(), {});
	plan_instances_.assign(plan.instances.size(), RID());
	lod_meshes_.assign(plan.meshes.size(), {});
	lod0_of_.assign(plan.meshes.size(), 0);
	mesh_lod_views_.resize(plan.meshes.size());
	for (size_t m = 0; m < plan.meshes.size(); ++m) {
		mesh_lod_views_[m] = render::mesh_lod_view(plan.meshes[m].lod, render::MeshSettings{});
	}
	view_items_.clear();
	view_data_.clear();
	view_results_.clear();
	instance_lod_.assign(plan.instances.size(), 0);
	instance_drawn_.assign(plan.instances.size(), 1);
	instance_cast_.assign(plan.instances.size(), 0);
	instance_visible_.assign(plan.instances.size(), 1);
	for (size_t i = 0; i < plan.instances.size(); ++i) {
		instance_visible_[i] = plan.instances[i].visible_at_start ? 1 : 0;
	}
	edge_buildings_.clear();
	edges_on_ = ("," + user_arg_value("look-off") + ",").find(",edges,") == std::string::npos;
	edges_built_ = !edges_on_ || plan.edges.placements.empty();
	edges_logged_ = false;
	edges_view_logged_ = false;
	edge_visible_buildings_ = 0;
	edge_visible_groups_ = 0;
	edge_visible_slots_ = 0;
	edge_lod_switches_ = 0;
	placed_decals_on_ = ("," + user_arg_value("look-off") + ",").find(",placed_decals,") == std::string::npos;
	if (placed_decals_on_) {
		placed_decals_.begin(plan);
	}
	for (size_t i = 0; i < plan.instances.size(); ++i) {
		if (plan.instances[i].mesh < plan.meshes.size()) {
			instances_by_mesh_[plan.instances[i].mesh].push_back(uint32_t(i));
		}
	}
	tree_materials_.assign(plan.materials.size(), 0);
	tree_meshes_.assign(plan.meshes.size(), 0);
	mesh_bone_boxes_.assign(plan.meshes.size(), {});
	tree_shaders_.clear();
	for (const render::SceneInstancePlan &inst : plan.instances) {
		if (inst.tree == render::kNoSceneTree || inst.mesh >= plan.meshes.size()) {
			continue;
		}
		tree_meshes_[inst.mesh] = 1;
		for (uint32_t s : plan.meshes[inst.mesh].surface_materials) {
			if (s < plan.materials.size()) {
				tree_materials_[s] = 1;
			}
		}
	}
	mesh_programs_.assign(plan.meshes.size(), 0);
	for (size_t i = 0; i < plan.meshes.size() && !graph_programs_off(); ++i) {
		for (uint32_t s : plan.meshes[i].surface_materials) {
			mesh_programs_[i] |= s < plan.materials.size() && plan.materials[s].program >= 0 ? 1 : 0;
		}
	}
	texture_users_.assign(plan.textures.size(), {});
	glow_texture_users_.assign(plan.textures.size(), {});
	terrain_texture_users_.assign(plan.textures.size(), {});
	for (size_t m = 0; m < plan.materials.size(); ++m) {
		const render::SceneMaterialPlan &mp = plan.materials[m];
		if (mp.albedo >= 0 && size_t(mp.albedo) < plan.textures.size()) {
			texture_users_[size_t(mp.albedo)].push_back({ uint32_t(m), "albedo_tex" });
		}
		if (mp.normal >= 0 && size_t(mp.normal) < plan.textures.size()) {
			texture_users_[size_t(mp.normal)].push_back({ uint32_t(m), "normal_tex" });
		}
		if (mp.program >= 0) {
			const std::vector<uint32_t> &registers = plan.programs[size_t(mp.program)]->translated.textures;
			for (size_t t = 0; t < mp.program_textures.size() && t < registers.size(); ++t) {
				if (mp.program_textures[t] >= 0 && size_t(mp.program_textures[t]) < plan.textures.size()) {
					texture_users_[size_t(mp.program_textures[t])].push_back(
							{ uint32_t(m), "t" + std::to_string(registers[t]) });
				}
			}
		}
		if (mp.glow_program >= 0) {
			const std::vector<uint32_t> &registers = plan.programs[size_t(mp.glow_program)]->translated.textures;
			for (size_t t = 0; t < mp.glow_program_textures.size() && t < registers.size(); ++t) {
				if (mp.glow_program_textures[t] >= 0 && size_t(mp.glow_program_textures[t]) < plan.textures.size()) {
					glow_texture_users_[size_t(mp.glow_program_textures[t])].push_back(
							{ uint32_t(m), "t" + std::to_string(registers[t]) });
				}
			}
		}
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	register_light_pass_globals();
	register_shader_param_globals(render::look_shader_param_names(plan.look_environment));
	if (plan.look == render::SceneLook::L1) {
		for (size_t v = 0; v < render::kLookGenericShaders; ++v) {
			const RID shader = rs->shader_create();
			rs->shader_set_code(shader, to_godot(level_shader_code(render::look_generic_code(v))));
			shaders_.push_back(shader);
		}
		program_shaders_ = shaders_.size();
		for (const std::shared_ptr<const render::GraphProgram> &program : plan.programs) {
			const RID shader = rs->shader_create();
			rs->shader_set_code(shader, to_godot(level_shader_code(program->translated.code)));
			shaders_.push_back(shader);
		}
	} else {
		for (int v = 0; v < 4; ++v) {
			const RID shader = rs->shader_create();
			rs->shader_set_code(shader, to_godot(level_shader_code(shader_code((v & 2) != 0, (v & 1) != 0))));
			shaders_.push_back(shader);
		}
	}
	if (progress_ != nullptr) {
		progress_->begin(LoadStage::Materials, uint32_t(plan.materials.size() + plan.terrains.size()));
		progress_->begin(LoadStage::Meshes, uint32_t(plan.meshes.size() + plan.terrains.size()));
		progress_->begin(LoadStage::Textures, uint32_t(plan.textures.size()));
	}
}

void LevelUpload::lanes_finished() {
	lanes_done_.store(true, std::memory_order_release);
}

void LevelUpload::push(Item &&p_item) {
	std::lock_guard lock(queue_mutex_);
	queue_.push_back(std::move(p_item));
	std::lock_guard stats_lock(stats_mutex_);
	if (stats_.first_item_us == 0) {
		stats_.first_item_us = now_us();
	}
	stats_.queued_peak = std::max<uint64_t>(stats_.queued_peak, queue_.size());
	if (queue_.back().kind == Kind::Texture) {
		stats_.texture_bytes += queue_.back().bytes;
	} else {
		stats_.mesh_bytes += queue_.back().bytes;
	}
}

void LevelUpload::mesh(render::PreparedSceneMesh &&p_mesh, uint64_t p_bytes) {
	Item item;
	item.kind = Kind::Mesh;
	item.index = p_mesh.mesh;
	item.bytes = p_bytes;
	item.mesh = std::make_unique<render::PreparedSceneMesh>(std::move(p_mesh));
	push(std::move(item));
}

void LevelUpload::texture(uint32_t p_texture, render::PreparedTexture &&p_data, uint64_t p_bytes) {
	Item item;
	item.kind = Kind::Texture;
	item.index = p_texture;
	item.bytes = p_bytes;
	item.texture = std::make_unique<render::PreparedTexture>(std::move(p_data));
	push(std::move(item));
}

void LevelUpload::terrain(uint32_t p_terrain, render::PreparedTerrain &&p_terrain_data, uint64_t p_bytes) {
	Item item;
	item.kind = Kind::Terrain;
	item.index = p_terrain;
	item.bytes = p_bytes;
	{
		std::lock_guard lock(queue_mutex_);
		for (const auto &[what, error] : p_terrain_data.scatter_failures) {
			failures_.emplace_back(what, error);
		}
		if (p_terrain_data.scatter != nullptr) {
			scatters_.emplace_back(p_terrain, p_terrain_data.scatter);
		}
		std::lock_guard stats_lock(stats_mutex_);
		stats_.failures += p_terrain_data.scatter_failures.size();
	}
	item.terrain = std::make_unique<render::PreparedTerrain>(std::move(p_terrain_data));
	push(std::move(item));
}

void LevelUpload::failure(const std::string &p_item, const std::string &p_error) {
	std::lock_guard lock(queue_mutex_);
	failures_.emplace_back(p_item, p_error);
	std::lock_guard stats_lock(stats_mutex_);
	++stats_.failures;
}

void LevelUpload::run_task() {
	const auto start = std::chrono::steady_clock::now();
	RenderingServer *rs = RenderingServer::get_singleton();
	const render::LevelScenePlan &plan = *plan_;
	UploadStats local;
	for (;;) {
		Item item;
		{
			std::lock_guard lock(queue_mutex_);
			if (queue_.empty()) {
				break;
			}
			item = std::move(queue_.front());
			queue_.pop_front();
		}
		Done done;
		done.kind = item.kind;
		done.index = item.index;
		if (item.kind == Kind::Texture) {
			const render::PreparedTexture &t = *item.texture;
			const int32_t width = int32_t(t.width), height = int32_t(t.height);
			const bool mipmaps = t.levels > 1;
			const Image::Format format = image_format(t.format);
			const std::string name = t.name;
			const uint32_t faces = std::max(t.faces, 1u);
			const size_t face_bytes = t.data.size() / faces;
			TypedArray<Ref<Image>> images;
			Ref<Image> first;
			for (uint32_t f = 0; f < faces; ++f) {
				PackedByteArray bytes;
				bytes.resize(int64_t(face_bytes));
				std::memcpy(bytes.ptrw(), t.data.data() + f * face_bytes, face_bytes);
				const Ref<Image> image = Image::create_from_data(width, height, mipmaps, format, bytes);
				if (image.is_valid() && !image->is_empty()) {
					images.push_back(image);
					first = f == 0 ? image : first;
				}
			}
			const uint64_t total = uint64_t(t.data.size());
			item.texture.reset();
			if (faces == 1 && first.is_valid()) {
				done.rid = rs->texture_2d_create(first);
			} else if (faces == render::kCubeFaces && !t.array && images.size() == int64_t(faces)) {
				done.rid = rs->texture_2d_layered_create(images, RenderingServer::TEXTURE_LAYERED_CUBEMAP);
			} else if (t.array && images.size() == int64_t(faces)) {
				done.rid = rs->texture_2d_layered_create(images, RenderingServer::TEXTURE_LAYERED_2D_ARRAY);
			}
			if (done.rid.is_valid()) {
				ledger_texture("level", name, total);
				++local.textures;
			}
		} else {
			const render::PreparedMesh &pm = item.kind == Kind::Mesh ? item.mesh->lod0 : item.terrain->mesh;
			if (item.kind == Kind::Mesh && placed_decals_on_) {
				placed_decals_.collect(plan, *item.mesh);
			}
			static const bool terrain_off =
					("," + user_arg_value("look-off") + ",").find(",terrain,") != std::string::npos;
			const bool look = item.kind == Kind::Terrain && item.terrain->look.has_value() && !terrain_off;
			if (look) {
				const render::TerrainDecalStats &ds = item.terrain->decals;
				std::string line = "[level] terrain decals: " + std::to_string(ds.drawn_records) + " of " +
						std::to_string(ds.records) + " records drawn, " + std::to_string(ds.drawn_shaders) + " of " +
						std::to_string(ds.shaders) + " shaders";
				for (const auto &[shader, why] : ds.undrawn) {
					line += "; not drawn: " + shader + ": " + why;
				}
				UtilityFunctions::print(to_godot(line));
				const render::TerrainWaterStats &ws = item.terrain->water;
				std::string water = "[level] terrain water: " + std::to_string(ws.drawn_records) + " of " +
						std::to_string(ws.records) + " records drawn, " + std::to_string(ws.drawn_shaders) + " of " +
						std::to_string(ws.shaders) + " shaders, " + std::to_string(ws.triangles) + " triangles";
				for (const auto &[shader, why] : ws.undrawn) {
					water += "; not drawn: " + shader + ": " + why;
				}
				UtilityFunctions::print(to_godot(water));
				const render::TerrainSurfaceDecalStats &ss = item.terrain->surface_decals;
				std::string surface = "[level] terrain surface decals: " + std::to_string(ss.drawn_records) + " of " +
						std::to_string(ss.records) + " records drawn, " + std::to_string(ss.drawn_shaders) + " of " +
						std::to_string(ss.shaders) + " shaders, " + std::to_string(ss.triangles) + " triangles";
				for (const auto &[shader, why] : ss.undrawn) {
					surface += "; not drawn: " + shader + ": " + why;
				}
				UtilityFunctions::print(to_godot(surface));
				for (const render::TerrainImage &img : item.terrain->look->images) {
					done.images.push_back(terrain_image(img));
				}
			}
			static const bool surface_decals_off =
					("," + user_arg_value("look-off") + ",").find(",surface_decals,") != std::string::npos;
			TypedArray<Dictionary> surfaces;
			TypedArray<Dictionary> glow_surfaces;
			for (const render::PreparedSurface &s : pm.surfaces) {
				const bool surface_decal = look &&
						std::any_of(plan.terrains[item.index].surface_decals.begin(),
								plan.terrains[item.index].surface_decals.end(),
								[&](const render::SceneWaterShader &w) { return w.shader == s.material_name; });
				if (surface_decal && surface_decals_off) {
					continue;
				}
				if (surface_decal) {
					done.surface_decal_materials.push_back(s.material_index);
				}
				RID material;
				if (look) {
					material = RID();
				} else if (item.kind == Kind::Terrain) {
					material = item.index < terrain_materials_.size() ? terrain_materials_[item.index] : RID();
				} else if (item.index < plan.meshes.size()) {
					const std::vector<uint32_t> &slots = plan.meshes[item.index].surface_materials;
					if (s.material_index < slots.size() && slots[s.material_index] < materials_.size()) {
						material = materials_[slots[s.material_index]];
					}
				}
				if (s.vertex_count() == 0 || s.indices.empty()) {
					continue;
				}
				const Dictionary surface = encode_rs_surface(s, material);
				if (surface.is_empty()) {
					continue;
				}
				surfaces.push_back(surface);
				if (item.kind == Kind::Mesh && item.index < tree_meshes_.size() && tree_meshes_[item.index] != 0) {
					render::add_tree_bone_boxes(s, done.bone_boxes);
				}
				const AABB box = surface["aabb"];
				done.bounds = done.bounds ? done.bounds->merge(box) : box;
				done.surface_materials.push_back(s.material_index);
				// SOURCE: notes R21-EN-forward32 B4 and checker 17, 23: the pass-5 glow is a second additive draw of the
				// same geometry in the scene target, following the opaque surfaces with the same instance rows.
				if (item.kind == Kind::Mesh && !look && item.index < plan.meshes.size()) {
					const std::vector<uint32_t> &slots = plan.meshes[item.index].surface_materials;
					if (s.material_index < slots.size() && slots[s.material_index] < glow_materials_.size() &&
							glow_materials_[slots[s.material_index]].is_valid()) {
						const Dictionary glow = encode_rs_surface(s, glow_materials_[slots[s.material_index]]);
						if (!glow.is_empty()) {
							glow_surfaces.push_back(glow);
						}
					}
				}
				++local.surfaces;
				local.vertices += s.vertex_count();
				local.triangles += s.indices.size() / 3;
			}
			for (int64_t g = 0; g < glow_surfaces.size(); ++g) {
				surfaces.push_back(glow_surfaces[g]);
			}
			if (look) {
				done.look = std::make_shared<const render::TerrainLook>(std::move(*item.terrain->look));
				done.detail = item.terrain->detail;
			}
			if (!surfaces.is_empty()) {
				done.rid = rs->mesh_create_from_surfaces(surfaces, 0);
				if (item.kind == Kind::Mesh) {
					++local.meshes;
				} else {
					++local.terrains;
				}
			} else {
				++local.empty_meshes;
			}
			if (item.kind == Kind::Mesh && item.index < plan.meshes.size()) {
				done.lod0_index = item.mesh->lod0_index;
				const std::vector<uint32_t> &slots = plan.meshes[item.index].surface_materials;
				for (const auto &[index, lod] : item.mesh->lods) {
					TypedArray<Dictionary> lod_surfaces;
					TypedArray<Dictionary> lod_glow;
					for (const render::PreparedSurface &s : lod.surfaces) {
						const RID material =
								s.material_index < slots.size() && slots[s.material_index] < materials_.size()
								? materials_[slots[s.material_index]]
								: RID();
						const Dictionary surface = s.vertex_count() == 0 || s.indices.empty()
								? Dictionary()
								: encode_rs_surface(s, material);
						if (!surface.is_empty()) {
							lod_surfaces.push_back(surface);
							if (s.material_index < slots.size() && slots[s.material_index] < glow_materials_.size() &&
									glow_materials_[slots[s.material_index]].is_valid()) {
								const Dictionary glow = encode_rs_surface(s, glow_materials_[slots[s.material_index]]);
								if (!glow.is_empty()) {
									lod_glow.push_back(glow);
								}
							}
							local.lod_vertices += s.vertex_count();
							// WHY: a tree's bounds hold every LOD it may draw, as each LOD skins to the same tree
							// bones.
							if (item.index < tree_meshes_.size() && tree_meshes_[item.index] != 0) {
								render::add_tree_bone_boxes(s, done.bone_boxes);
							}
						}
					}
					for (int64_t g = 0; g < lod_glow.size(); ++g) {
						lod_surfaces.push_back(lod_glow[g]);
					}
					if (!lod_surfaces.is_empty()) {
						done.lods.emplace_back(index, rs->mesh_create_from_surfaces(lod_surfaces, 0));
						++local.lod_meshes;
					}
				}
			}
		}
		if (lanes_ != nullptr) {
			lanes_->release_bytes(item.bytes);
		}
		{
			std::lock_guard lock(done_mutex_);
			done_.push_back(done);
		}
		if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() >= options_.task_budget_ms) {
			break;
		}
	}
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	{
		std::lock_guard lock(stats_mutex_);
		++stats_.tasks;
		stats_.c1_work_seconds += ms / 1000.0;
		stats_.c1_max_task_ms = std::max(stats_.c1_max_task_ms, ms);
		stats_.textures += local.textures;
		stats_.meshes += local.meshes;
		stats_.terrains += local.terrains;
		stats_.surfaces += local.surfaces;
		stats_.vertices += local.vertices;
		stats_.triangles += local.triangles;
		stats_.empty_meshes += local.empty_meshes;
		stats_.lod_meshes += local.lod_meshes;
		stats_.lod_vertices += local.lod_vertices;
		stats_.last_c1_us = now_us();
	}
	in_flight_.fetch_sub(1, std::memory_order_acq_rel);
}

void LevelUpload::create_materials(double p_deadline_us) {
	const render::LevelScenePlan &plan = *plan_;
	RenderingServer *rs = RenderingServer::get_singleton();
	const size_t total = plan.materials.size() + plan.terrains.size();
	while (next_material_ < total && double(now_us()) < p_deadline_us) {
		const RID m = rs->material_create();
		if (next_material_ < plan.materials.size()) {
			const render::SceneMaterialPlan &mp = plan.materials[next_material_];
			if (plan.look == render::SceneLook::L1) {

				const bool program = mp.program >= 0 && !graph_programs_off();
				const size_t generic = generic_index(mp);
				rs->material_set_shader(
						m, material_shader(next_material_, program ? program_shaders_ + size_t(mp.program) : generic));
				{
					const std::string code = program ? plan.programs[size_t(mp.program)]->translated.code
													 : render::look_generic_code(generic);
					std::lock_guard lock(stats_mutex_);
					stats_.program_materials += program ? 1 : 0;
					stats_.gloss_materials += program && plan.programs[size_t(mp.program)]->translated.gloss ? 1 : 0;
					stats_.gbuffer_materials += mp.look && mp.look->gbuffer_lanes ? 1 : 0;
					stats_.lit_materials += render::uses_light_pass(code) ? 1 : 0;
					stats_.target3_materials += render::replaces_sky_ambient(code) ? 1 : 0;
					// WHY: a blended draw that takes its surface's target 3 term is a decal, not a look keeping
					// Godot's sky ambient.
					stats_.blended_lit_materials += render::uses_light_pass(code) && mp.blend &&
							!render::replaces_sky_ambient(code) ? 1 : 0;
					stats_.level_materials += render::unshaded(code) ? 0 : 1;
				}
				if (program && mp.look) {
					const std::vector<render::ProgramConstant> &constants =
							plan.programs[size_t(mp.program)]->translated.constants;
					for (size_t c = 0; c < constants.size() && c < mp.look->graph_constants.size(); ++c) {
						const std::array<float, 4> &v = mp.look->graph_constants[c];
						rs->material_set_param(m, to_godot(constants[c].uniform), Vector4(v[0], v[1], v[2], v[3]));
					}
				}
				rs->material_set_param(m, to_godot(std::string(render::kSubsurfaceUniform)),
						program ? plan.programs[size_t(mp.program)]->translated.subsurface
								: render::shader_writes_subsurface(mp.slot.shader));
				rs->material_set_param(m, "albedo_uv", look_uv(mp.albedo_uv));
				rs->material_set_param(m, "albedo_scale", mp.albedo_scale);
				rs->material_set_param(m, "normal_uv", look_uv(mp.normal_uv));
				rs->material_set_param(m, "normal_scale", mp.normal_scale);
				rs->material_set_param(
						m, to_godot(std::string(render::kLookLightMapVariant)), mp.look && mp.look->light_map_variant);
				if (mp.glass) {
					rs->material_set_param(m, "glass_opacity", render::kLookGlassOpacity);
				}
				if (mp.look && mp.look->alpha_cut) {
					rs->material_set_param(m, "alpha_cut", *mp.look->alpha_cut);
				}
			} else {
				rs->material_set_shader(m, shaders_[(mp.alpha_test ? 2 : 0) + (mp.double_sided ? 1 : 0)]);
			}

			const bool l1 = plan.look == render::SceneLook::L1;
			const bool flat = l1 && mp.look && mp.look->flat_colour && mp.program < 0;
			set_look_params(m, mp.slot, mp.albedo >= 0, l1 && mp.glass, flat ? mp.look->flat_colour : std::nullopt,
					flat && mp.look->flat_unlit);
			materials_[next_material_] = m;
			if (l1 && !graph_programs_off() && mp.glow_program >= 0 && mp.look) {
				const RID gm = rs->material_create();
				rs->material_set_shader(gm, material_shader(next_material_, program_shaders_ + size_t(mp.glow_program)));
				const std::vector<render::ProgramConstant> &gc =
						plan.programs[size_t(mp.glow_program)]->translated.constants;
				for (size_t c = 0; c < gc.size() && c < mp.look->glow_constants.size(); ++c) {
					const std::array<float, 4> &v = mp.look->glow_constants[c];
					rs->material_set_param(gm, to_godot(gc[c].uniform), Vector4(v[0], v[1], v[2], v[3]));
				}
				// INFERRED: Godot sorts transparent materials by render priority; -1 places the pass-5 glow before
				// the priority-0 forward glass. Settle: the transparent list's sort order read.
				rs->material_set_render_priority(gm, -1);
				glow_materials_[next_material_] = gm;
				std::lock_guard lock(stats_mutex_);
				++stats_.glow_materials;
			}
		} else {
			const render::SceneTerrainPlan &tp = plan.terrains[next_material_ - plan.materials.size()];
			rs->material_set_shader(m, shaders_[0]);
			rs->material_set_param(m, "albedo_tint", Color(tp.color[0], tp.color[1], tp.color[2]));
			// STAND-IN: a terrain without its translated look draws its plan colour at roughness 0.9. Settle: the
			// terrain's surface shader.
			rs->material_set_param(m, "roughness_value", 0.9f);
			terrain_materials_[next_material_ - plan.materials.size()] = m;
		}
		++next_material_;
		std::lock_guard lock(stats_mutex_);
		++stats_.materials;
	}
	if (progress_ != nullptr) {
		const uint32_t done = progress_->done[size_t(LoadStage::Materials)].load(std::memory_order_relaxed);
		progress_->advance(LoadStage::Materials, uint32_t(next_material_) - done);
	}
	if (next_material_ >= total) {
		if (progress_ != nullptr) {
			progress_->end(LoadStage::Materials);
		}
		materials_ready_.store(true, std::memory_order_release);
	}
}

void LevelUpload::apply_done(double p_deadline_us) {
	std::vector<Done> done;
	{
		std::lock_guard lock(done_mutex_);
		done.swap(done_);
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	const render::LevelScenePlan &plan = *plan_;
	for (const Done &d : done) {
		if (d.kind == Kind::Texture) {
			++textures_done_;
			if (progress_ != nullptr) {
				progress_->advance(LoadStage::Textures);
			}
			if (d.index >= textures_.size() || !d.rid.is_valid()) {
				continue;
			}
			textures_[d.index] = d.rid;
			for (const auto &[material, param] : terrain_texture_users_[d.index]) {
				rs->material_set_param(material, StringName(param.c_str()), d.rid);
			}
			terrain_texture_users_[d.index].clear();
			for (const auto &[material, uniform] : texture_users_[d.index]) {
				rs->material_set_param(materials_[material], to_godot(uniform), d.rid);
				if (uniform == "albedo_tex" || uniform == "normal_tex") {
					rs->material_set_param(
							materials_[material], uniform == "normal_tex" ? "has_normal" : "has_albedo", true);
				}
				std::lock_guard lock(stats_mutex_);
				++stats_.texture_bindings;
			}
			for (const auto &[material, uniform] : glow_texture_users_[d.index]) {
				if (material < glow_materials_.size() && glow_materials_[material].is_valid()) {
					rs->material_set_param(glow_materials_[material], to_godot(uniform), d.rid);
					std::lock_guard lock(stats_mutex_);
					++stats_.texture_bindings;
				}
			}
		} else if (d.kind == Kind::Mesh) {
			++meshes_done_;
			if (progress_ != nullptr) {
				progress_->advance(LoadStage::Meshes);
			}
			if (d.index < meshes_.size() && d.rid.is_valid()) {
				meshes_[d.index] = d.rid;
				mesh_bounds_[d.index] = d.bounds;
				mesh_bone_boxes_[d.index] = std::move(d.bone_boxes);
				std::vector<RID> &lods = lod_meshes_[d.index];
				lods.assign(std::max<size_t>(plan.meshes[d.index].lod.lods, d.lod0_index + 1), RID());
				lods[d.lod0_index] = d.rid;
				lod0_of_[d.index] = d.lod0_index;
				for (const auto &[index, rid] : d.lods) {
					if (index >= lods.size()) {
						lods.resize(index + 1);
					}
					lods[index] = rid;
					extra_lods_.push_back(rid);
				}
				if (d.index < mesh_surface_slots_.size()) {
					mesh_surface_slots_[d.index] = d.surface_materials;
				}
				pending_instances_.push_back({ d.index, 0 });
			} else {
				for (const auto &[index, rid] : d.lods) {
					RenderingServer::get_singleton()->free_rid(rid);
				}
			}
		} else {
			++meshes_done_;
			if (progress_ != nullptr) {
				progress_->advance(LoadStage::Meshes);
			}
			terrain_look_rids_.insert(terrain_look_rids_.end(), d.images.begin(), d.images.end());
			if (d.index < terrain_meshes_.size() && d.rid.is_valid()) {
				terrain_meshes_[d.index] = d.rid;
				terrain_bounds_[d.index] = d.bounds;
				if (d.look != nullptr) {
					create_terrain_look(d);
				}
				pending_terrains_.push_back(d.index);
			}
		}
	}
	(void)p_deadline_us;
	(void)plan;
}

void LevelUpload::create_terrain_look(const Done &p_done) {
	RenderingServer *rs = RenderingServer::get_singleton();
	const render::TerrainLook &look = *p_done.look;
	static const bool surface_decal_lift =
			("," + user_arg_value("look-off") + ",").find(",surface_decal_lift,") != std::string::npos;
	RID patch_tiles;
	if (!look.patch_tile.empty() && look.patch_columns > 0 && look.patch_rows > 0) {
		const size_t count = look.patch_tile.size();
		PackedByteArray bytes;
		bytes.resize(int64_t(count * sizeof(float)));
		float *dst = reinterpret_cast<float *>(bytes.ptrw());
		for (size_t i = 0; i < count; ++i) {
			dst[i] = look.patch_tile[i] < 0 ? -1.0f : float(look.patch_tile[i]);
		}
		const Ref<Image> image = Image::create_from_data(int32_t(look.patch_columns), int32_t(look.patch_rows),
				false, Image::FORMAT_RF, bytes);
		if (image.is_valid() && !image->is_empty()) {
			patch_tiles = rs->texture_2d_create(image);
			terrain_look_rids_.push_back(patch_tiles);
		}
	}
	const render::TerrainPatchAxes axes =
			render::terrain_patch_local_axes(plan_->terrains[p_done.index].transform);
	const Vector4 patch_grid(look.patch_origin[0], look.patch_origin[1], look.patch > 0.0f ? 1.0f / look.patch : 0.0f,
			0.0f);
	const Vector4 patch_shape(float(look.patch_columns), float(look.patch_rows), 0.0f, 0.0f);
	const Vector4 local_x(axes.local_x[0], axes.local_x[1], axes.local_x[2], axes.local_x[3]);
	const Vector4 local_z(axes.local_z[0], axes.local_z[1], axes.local_z[2], axes.local_z[3]);
	std::vector<RID> materials;
	for (const render::TerrainMaterial &m : look.materials) {
		const bool lifted = surface_decal_lift &&
				std::find(p_done.surface_decal_materials.begin(), p_done.surface_decal_materials.end(),
						uint32_t(materials.size())) != p_done.surface_decal_materials.end();
		std::string code = m.code;
		if (lifted) {
			constexpr std::string_view kVertex = "void vertex() {\n";
			const std::string lift =
					"\tPOSITION = PROJECTION_MATRIX * vec4((MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz * 0.99, 1.0);\n";
			const size_t vertex = code.find(kVertex);
			if (vertex != std::string::npos) {
				code.insert(vertex + kVertex.size(), lift);
			} else if (const size_t fragment = code.find("void fragment()"); fragment != std::string::npos) {
				code.insert(fragment, std::string(kVertex) + lift + "}\n");
			}
		}
		const RID material = terrain_material_rid(m, p_done.images, code);
		if (material.is_valid() && patch_tiles.is_valid() &&
				code.find(std::string(render::kTerrainPatchTilesUniform)) != std::string::npos) {
			rs->material_set_param(material, to_godot(std::string(render::kTerrainPatchTilesUniform)), patch_tiles);
			rs->material_set_param(material, to_godot(std::string(render::kTerrainPatchGridUniform)), patch_grid);
			rs->material_set_param(material, to_godot(std::string(render::kTerrainPatchShapeUniform)), patch_shape);
			rs->material_set_param(material, to_godot(std::string(render::kTerrainPatchLocalXUniform)), local_x);
			rs->material_set_param(material, to_godot(std::string(render::kTerrainPatchLocalZUniform)), local_z);
		}
		materials.push_back(material);
	}
	for (size_t s = 0; s < p_done.surface_materials.size(); ++s) {
		if (p_done.surface_materials[s] < materials.size()) {
			rs->mesh_surface_set_material(p_done.rid, int32_t(s), materials[p_done.surface_materials[s]]);
		}
	}
	static const bool detail_off = ("," + user_arg_value("look-off") + ",").find(",detail,") != std::string::npos;
	if (p_done.detail != nullptr && !detail_off && p_done.index < plan_->terrains.size()) {
		std::unique_ptr<TerrainDetailDraw> draw = std::make_unique<TerrainDetailDraw>();
		draw->begin(plan_->terrains[p_done.index].asset, p_done.detail, look.detail, materials,
				instance_transform(plan_->terrains[p_done.index].transform));
		detail_draws_.push_back(std::move(draw));
	}
	if (!page_terrain_ && p_done.bounds && p_done.index < plan_->terrains.size()) {
		page_terrain_ = std::pair<uint32_t, float>(p_done.index, look.detail.data_mask_texel);
	}
	std::lock_guard lock(stats_mutex_);
	stats_.terrain_layer_materials += materials.size();
}

RID LevelUpload::terrain_material_rid(
		const render::TerrainMaterial &p_material, const std::vector<RID> &p_images, const std::string &p_code) {
	RenderingServer *rs = RenderingServer::get_singleton();
	const RID shader = rs->shader_create();
	rs->shader_set_code(shader, to_godot(level_shader_code(p_code)));
	{
		std::lock_guard lock(stats_mutex_);
		stats_.terrain_materials += render::unshaded(p_code) ? 0 : 1;
		stats_.terrain_lit += render::uses_light_pass(p_code) ? 1 : 0;
	}
	const RID material = rs->material_create();
	rs->material_set_shader(material, shader);
	rs->material_set_render_priority(material, p_material.render_priority);
	terrain_look_rids_.push_back(material);
	terrain_look_rids_.push_back(shader);
	PackedVector4Array constants;
	for (const std::array<float, 4> &c : p_material.constants) {
		constants.push_back(Vector4(c[0], c[1], c[2], c[3]));
	}
	if (!p_material.constants.empty()) {
		rs->material_set_param(
				material, StringName(("cb" + std::to_string(p_material.constant_slot)).c_str()), constants);
	}
	for (const auto &[name, value] : p_material.uniforms) {
		rs->material_set_param(material, StringName(name.c_str()), Vector4(value[0], value[1], value[2], value[3]));
	}
	for (const render::TerrainTextureBinding &b : p_material.textures) {
		const std::string param = b.param.empty() ? "t" + std::to_string(b.slot) : b.param;
		if (b.image >= 0) {
			if (size_t(b.image) < p_images.size()) {
				rs->material_set_param(material, StringName(param.c_str()), p_images[size_t(b.image)]);
			}
		} else if (size_t(b.texture) < textures_.size()) {
			if (textures_[size_t(b.texture)].is_valid()) {
				rs->material_set_param(material, StringName(param.c_str()), textures_[size_t(b.texture)]);
			} else {
				terrain_texture_users_[size_t(b.texture)].emplace_back(material, param);
			}
		}
	}
	return material;
}

void LevelUpload::add_world_bounds(const std::optional<AABB> &p_bounds, const Transform3D &p_transform) {
	if (!p_bounds) {
		return;
	}
	const AABB box = p_transform.xform(*p_bounds);
	world_bounds_ = world_bounds_ ? world_bounds_->merge(box) : box;
}

void LevelUpload::create_instances(double p_deadline_us) {
	RenderingServer *rs = RenderingServer::get_singleton();
	const render::LevelScenePlan &plan = *plan_;
	uint64_t made = 0, program_made = 0, double_sided = 0, non_casters = 0;
	while (!pending_terrains_.empty()) {
		const uint32_t t = pending_terrains_.front();
		pending_terrains_.pop_front();
		const RID inst = rs->instance_create2(terrain_meshes_[t], scenario_);
		rs->instance_set_transform(inst, instance_transform(plan.terrains[t].transform));
		// SOURCE: notes R17-VG-casters S4 and data: VisualTerrainSettings.CastShadowsEnable defaults off, so the
		// terrain heightfield does not cast sun shadows.
		rs->instance_geometry_set_cast_shadows_setting(inst, RenderingServer::SHADOW_CASTING_SETTING_OFF);
		add_world_bounds(terrain_bounds_[t], instance_transform(plan.terrains[t].transform));
		instances_.push_back(inst);
		++made;
	}
	if (placed_decals_on_ && meshes_done_ >= meshes_.size() + terrain_meshes_.size() && placed_decals_.pending()) {
		placed_decals_.create(plan, scenario_, instance_visible_, [&](uint32_t p_decal, uint32_t p_receiver) -> RID {
			if (p_decal >= plan.placed_decals.materials.size()) {
				return RID();
			}
			const render::TerrainMaterial &decal = plan.placed_decals.materials[p_decal];
			std::string receiver_code;
			bool receiver_glossed = false;
			// STAND-IN: a receiver without a gloss program falls back to smoothness 0.4, kLookSpecular and squared
			// grey-0.55 albedo 0.3025 (the uniform values below). Settle: that receiver material's own lanes read.
			float fallback_smooth = 0.4f;
			float fallback_spec = render::kLookSpecular;
			const render::SceneMaterialPlan *receiver =
					p_receiver < plan.materials.size() ? &plan.materials[p_receiver] : nullptr;
			if (receiver != nullptr) {
				float roughness = 0.6f;
				if (const std::array<float, 4> *smooth = receiver->slot.vector("SmoothnessRegular")) {
					roughness = std::clamp(1.0f - (*smooth)[0], 0.05f, 1.0f);
				}
				fallback_smooth = 1.0f - roughness;
				const bool skinned = p_receiver < tree_materials_.size() && tree_materials_[p_receiver] != 0;
				// STAND-IN: a skinned tree receiver's gloss lanes are not carried by the clipped copy; its material
				// smoothness and kLookSpecular stand in. Settle: notes R17-MT-decals D3 per-bone record gloss read.
				if (!skinned && receiver->program >= 0 && !graph_programs_off()) {
					const render::GraphProgram &program = *plan.programs[size_t(receiver->program)];
					if (program.translated.gloss) {
						receiver_code = program.translated.code;
						receiver_glossed = true;
					}
				}
			}
			render::TerrainMaterial variant = decal;
			variant.code = render::placed_decal_combined_code(decal.code, receiver_code, receiver_glossed);
			if (receiver_glossed && receiver != nullptr) {
				const render::GraphProgram &program = *plan.programs[size_t(receiver->program)];
				for (size_t i = 0; i < program.translated.textures.size(); ++i) {
					const uint32_t reg = program.translated.textures[i];
					if (i >= receiver->program_textures.size() || receiver->program_textures[i] < 0) {
						continue;
					}
					render::TerrainTextureBinding binding;
					binding.slot = reg;
					binding.texture = receiver->program_textures[i];
					binding.param = "rcv_t" + std::to_string(reg);
					variant.textures.push_back(binding);
				}
				for (size_t i = 0; i < program.translated.constants.size(); ++i) {
					if (receiver->look && i < receiver->look->graph_constants.size()) {
						variant.uniforms.emplace_back(
								"rcv_" + program.translated.constants[i].uniform, receiver->look->graph_constants[i]);
					}
				}
			}
			variant.uniforms.emplace_back(
					"decal_receiver_fallback_smoothness", std::array<float, 4>{ fallback_smooth, 0.0f, 0.0f, 0.0f });
			variant.uniforms.emplace_back(
					"decal_receiver_fallback_specular", std::array<float, 4>{ fallback_spec, 0.0f, 0.0f, 0.0f });
			variant.uniforms.emplace_back("decal_receiver_fallback_albedo",
					std::array<float, 4>{ 0.3025f, 0.3025f, 0.3025f, 0.0f });
			return terrain_material_rid(variant, {}, variant.code);
		});
	}
	while (!pending_instances_.empty() && double(now_us()) < p_deadline_us) {
		auto &[mesh, next] = pending_instances_.front();
		const std::vector<uint32_t> &list = instances_by_mesh_[mesh];

		for (int k = 0; k < 32 && next < list.size(); ++k, ++next) {
			const RID inst = rs->instance_create2(meshes_[mesh], scenario_);
			rs->instance_set_transform(inst, instance_transform(plan.instances[list[next]].transform));
			const render::SceneInstancePlan &placed_light = plan.instances[list[next]];
			set_instance_surface_light(inst, plan, placed_light);
			{
				// SOURCE: notes R21-EN-forward32 A3, A8 and checker 4, 5, 7: a rigid or skinned Static instance
				// with a light-map entry draws LightMap; otherwise (or composite) it draws the probe variant or None.
				const render::SceneMeshPlan &shape = plan.meshes[mesh];
				const bool take_light_map = placed_light.light_map.has_value() && !shape.composite;
				if (!take_light_map && !shape.fallback_materials.empty() && mesh < mesh_surface_slots_.size()) {
					const std::vector<uint32_t> &surface_slots = mesh_surface_slots_[mesh];
					for (size_t surface = 0; surface < surface_slots.size(); ++surface) {
						const uint32_t slot = surface_slots[surface];
						if (slot >= shape.fallback_materials.size() || slot >= shape.surface_materials.size() ||
								shape.fallback_materials[slot] == shape.surface_materials[slot]) {
							continue;
						}
						const uint32_t alt = shape.fallback_materials[slot];
						if (alt < materials_.size() && materials_[alt].is_valid()) {
							rs->instance_set_surface_override_material(inst, int32_t(surface), materials_[alt]);
						}
					}
				}
			}
			// INFERRED: casting level meshes draw both faces; R18-VG-shadcull's generic rule is back-face cull unless
			// the solution is two-sided; the shadow-pass state word and solution flags are untraced. Settle: those read.
			const bool casts = plan.instances[list[next]].casts_sun_shadow;
			rs->instance_geometry_set_cast_shadows_setting(inst,
					casts ? RenderingServer::SHADOW_CASTING_SETTING_DOUBLE_SIDED
						  : RenderingServer::SHADOW_CASTING_SETTING_OFF);
			double_sided += casts ? 1 : 0;
			non_casters += casts ? 0 : 1;
			add_world_bounds(mesh_bounds_[mesh], instance_transform(plan.instances[list[next]].transform));
			if (instance_visible_[list[next]] == 0) {
				rs->instance_set_visible(inst, false);
			}
			plan_instances_[list[next]] = inst;
			instance_lod_[list[next]] = lod0_of_[mesh];
			instance_cast_[list[next]] = casts ? 1 : 0;
			const render::SceneMeshPlan &shape = plan.meshes[mesh];
			const std::optional<AABB> &drawn = mesh_bounds_[mesh];
			// SOURCE: notes R17-VG-screencull Q5: the local box is the mesh asset's bounding box.
			// STAND-IN: a mesh without one takes its drawn surfaces' box. Settle: every mesh's own box read.
			if (shape.local_box || drawn) {
				const bf3::core::Vec3 low = shape.local_box ? (*shape.local_box)[0]
															: bf3::core::Vec3{ float(drawn->position.x),
																  float(drawn->position.y), float(drawn->position.z) };
				const bf3::core::Vec3 high = shape.local_box
						? (*shape.local_box)[1]
						: bf3::core::Vec3{ float(drawn->get_end().x), float(drawn->get_end().y),
							  float(drawn->get_end().z) };
				const render::SceneInstancePlan &placed = plan.instances[list[next]];
				render::InstanceCull cull = render::instance_cull(placed.transform, low, high, casts, placed.screen_culled);
				const std::vector<RID> &mesh_lods = lod_meshes_[mesh];
				const bool has_lods = mesh_lods.size() > 1;
				const bool cut = casts && shape.lod.shadow_distance > 0.0f;
				const bool small = placed.screen_culled && mesh_lod_views_[mesh].screen_minimum > 0.0f;
				if (has_lods || cut || small) {
					ViewItem item;
					item.rid = inst;
					item.lods = &lod_meshes_[mesh];
					for (size_t l = 0; l < mesh_lods.size() && l < 32; ++l) {
						if (mesh_lods[l].is_valid()) {
							item.lod_valid_mask |= 1u << uint32_t(l);
						}
					}
					item.lod_count = uint32_t(mesh_lods.size());
					item.instance = list[next];
					item.lod = instance_lod_[list[next]];
					item.drawn = instance_drawn_[list[next]];
					item.cast = instance_cast_[list[next]];
					item.tree = placed.tree != render::kNoSceneTree;
					view_items_.push_back(std::move(item));
					render::InstanceViewData data;
					data.corners = cull.corners;
					data.centre = cull.centre;
					data.radius = cull.radius;
					data.mesh = mesh_lod_views_[mesh];
					data.casts = cull.casts;
					data.screen_culled = cull.screen_culled;
					// SOURCE: notes R20-VG-trees C3 and its checker: a tree's LOD and shadow-cut metric uses the
					// placement x midpoint draw sphere with its longest placement row, not the world AABB cull sphere.
					if (placed.tree != render::kNoSceneTree) {
						const render::TreeSphere draw =
								render::tree_draw_sphere(placed.transform, render::TreeLocalBox::from_bounds(low, high));
						data.has_draw_sphere = true;
						data.draw_centre = draw.centre;
						data.draw_radius = draw.radius;
					}
					view_data_.push_back(data);
				}
			}
			instances_.push_back(inst);
			++made;
			program_made += mesh_programs_[mesh];
		}
		if (next >= list.size()) {
			pending_instances_.pop_front();
		}
	}
	if (made > 0) {
		if (progress_ != nullptr) {
			if (progress_->start_us[size_t(LoadStage::Upload)].load(std::memory_order_relaxed) == 0) {
				progress_->begin(LoadStage::Upload, uint32_t(plan.instances.size() + plan.terrains.size()));
			}
			progress_->advance(LoadStage::Upload, uint32_t(made));
		}
		std::lock_guard lock(stats_mutex_);
		stats_.instances += made;
		stats_.double_sided_casters += double_sided;
		stats_.non_casters += non_casters;
		stats_.program_instances += program_made;
	}
}

double LevelUpload::pump(const Callable &p_task, double p_budget_ms) {
	if (plan_ == nullptr) {
		return 0.0;
	}
	const uint64_t start = now_us();
	const double deadline = double(start) + p_budget_ms * 1000.0;
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();

	for (size_t i = 0; i < task_ids_.size();) {
		if (pool->is_task_completed(task_ids_[i])) {
			pool->wait_for_task_completion(task_ids_[i]);
			task_ids_[i] = task_ids_.back();
			task_ids_.pop_back();
		} else {
			++i;
		}
	}
	if (!materials_ready_.load(std::memory_order_acquire)) {
		create_materials(deadline);
	}

	if (materials_ready_.load(std::memory_order_acquire)) {
		size_t queued = 0;
		{
			std::lock_guard lock(queue_mutex_);
			queued = queue_.size();
		}
		while (queued > 0 && in_flight_.load(std::memory_order_acquire) < options_.max_tasks) {
			in_flight_.fetch_add(1, std::memory_order_acq_rel);
			task_ids_.push_back(pool->add_task(p_task, true, "openbf3 level upload"));
			--queued;
		}
	}
	apply_done(deadline);
	create_instances(deadline);
	build_edges();
	const uint64_t end = now_us();
	const double ms = double(end - start) / 1000.0;
	if (progress_ != nullptr) {
		if (textures_done_ >= textures_.size() && lanes_done()) {
			progress_->end(LoadStage::Textures);
		}
		if (meshes_done_ >= meshes_.size() + terrain_meshes_.size() && lanes_done()) {
			progress_->end(LoadStage::Meshes);
		}
	}
	std::lock_guard lock(stats_mutex_);
	stats_.c2_work_seconds += ms / 1000.0;
	++stats_.c2_frames;
	stats_.c2_max_frame_ms = std::max(stats_.c2_max_frame_ms, ms);
	if (ms > 0.05) {
		stats_.last_c2_us = end;
	}
	update_scatter();
	update_pages();
	update_detail();
	return ms;
}

bool LevelUpload::terrain_settled() const {
	const std::optional<Vector3> camera =
			detail_draws_.empty() && page_draws_.empty() ? std::nullopt : camera_position();
	if (!camera) {
		return true;
	}
	for (const std::unique_ptr<TerrainDetailDraw> &draw : detail_draws_) {
		if (!draw->settled(*camera)) {
			return false;
		}
	}
	const uint64_t ground = detail_draws_.empty() ? 0 : detail_draws_.front()->stats().windows;
	for (const std::unique_ptr<TerrainPageDraw> &draw : page_draws_) {
		if (!draw->settled(*camera, ground)) {
			return false;
		}
	}
	for (const std::unique_ptr<TerrainScatterDraw> &draw : scatter_draws_) {
		if (!draw->settled()) {
			return false;
		}
	}
	return true;
}

void LevelUpload::update_scatter() {
	static const bool scatter_off = ("," + user_arg_value("look-off") + ",").find(",scatter,") != std::string::npos;
	if (scatter_off) {
		return;
	}
	if (scatter_draws_.empty()) {
		if (scatter_checked_ || !finished()) {
			return;
		}
		scatter_checked_ = true;
		std::vector<std::pair<uint32_t, std::shared_ptr<const render::TerrainScatter>>> ready;
		{
			std::lock_guard lock(queue_mutex_);
			ready = scatters_;
		}
		for (const auto &[terrain, scatter] : ready) {
			if (terrain >= plan_->terrains.size()) {
				continue;
			}
			std::unique_ptr<TerrainScatterDraw> draw = std::make_unique<TerrainScatterDraw>();
			draw->begin(
					plan_->terrains[terrain].asset, scatter, scenario_,
					instance_transform(plan_->terrains[terrain].transform),
					[this](uint32_t p_mesh) { return mesh_rid(p_mesh); },
					[this](uint32_t p_mesh) {
						return p_mesh < mesh_bounds_.size() ? mesh_bounds_[p_mesh] : std::optional<AABB>();
					},
					[this](uint32_t p_mesh) {
						return p_mesh < plan_->meshes.size() ? plan_->requests[plan_->meshes[p_mesh].request].res
															 : std::string();
					});
			scatter_draws_.push_back(std::move(draw));
		}
	}
	const std::optional<Vector3> camera = camera_position();
	if (!camera) {
		return;
	}
	for (const std::unique_ptr<TerrainScatterDraw> &draw : scatter_draws_) {
		draw->update(*camera, 1.0);
	}
}

void LevelUpload::update_detail() {
	const std::optional<Vector3> camera =
			detail_draws_.empty() && page_draws_.empty() ? std::nullopt : camera_position();
	if (!camera) {
		return;
	}
	for (const std::unique_ptr<TerrainDetailDraw> &draw : detail_draws_) {
		draw->update(*camera);
	}
	const uint64_t ground = detail_draws_.empty() ? 0 : detail_draws_.front()->stats().windows;
	for (const std::unique_ptr<TerrainPageDraw> &draw : page_draws_) {
		draw->update(*camera, ground);
	}
}

void LevelUpload::update_pages() {
	if (pages_checked_ || !finished()) {
		return;
	}
	pages_checked_ = true;
	std::vector<size_t> users;
	for (size_t i = 0; i < plan_->materials.size() && i < materials_.size(); ++i) {
		const int32_t program = plan_->materials[i].program;
		if (program >= 0 && plan_->programs[size_t(program)]->translated.terrain_pages && materials_[i].is_valid()) {
			users.push_back(i);
		}
	}
	static const bool pages_off = ("," + user_arg_value("look-off") + ",").find(",pages,") != std::string::npos;
	if (!users.empty() && !pages_off && page_terrain_ && terrain_bounds_[page_terrain_->first]) {
		const uint32_t t = page_terrain_->first;
		const Transform3D terrain = instance_transform(plan_->terrains[t].transform);
		std::vector<RID> rids;
		for (size_t i : users) {
			rids.push_back(materials_[i]);
		}
		std::unique_ptr<TerrainPageDraw> draw = std::make_unique<TerrainPageDraw>();
		draw->begin(plan_->terrains[t].asset, terrain_meshes_[t], terrain, terrain.xform(*terrain_bounds_[t]),
				page_terrain_->second, std::move(rids));
		if (draw->begun()) {
			page_draws_.push_back(std::move(draw));
			return;
		}
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	for (size_t i : users) {
		rs->material_set_shader(materials_[i], material_shader(i, generic_index(plan_->materials[i])));
		std::lock_guard lock(stats_mutex_);
		stats_.gloss_materials -= plan_->programs[size_t(plan_->materials[i].program)]->translated.gloss ? 1 : 0;
	}
	if (!users.empty()) {
		UtilityFunctions::print(to_godot("[pages] no terrain pages: " + std::to_string(users.size()) +
				" looks that read them draw their resolved looks"));
	}
}

size_t LevelUpload::generic_index(const render::SceneMaterialPlan &p_material) const {
	static const bool blend_off = ("," + user_arg_value("look-off") + ",").find(",blend,") != std::string::npos;
	return render::look_generic_index(p_material, blend_off);
}

RID LevelUpload::generic_shader(const render::SceneMaterialPlan &p_material) const {
	return shaders_[generic_index(p_material)];
}

// WHY: Godot draws a skeleton's instance from its own skinned copy of the mesh, one draw per instance and pass, so a
// tree's materials skin in their vertex program from the bridge's bone texture and its instances share the mesh.
RID LevelUpload::material_shader(size_t p_material, size_t p_shader) {
	if (p_material >= tree_materials_.size() || tree_materials_[p_material] == 0) {
		return shaders_[p_shader];
	}
	const auto found = tree_shaders_.find(p_shader);
	if (found != tree_shaders_.end()) {
		return found->second;
	}
	const std::string code = p_shader >= program_shaders_
			? plan_->programs[p_shader - program_shaders_]->translated.code
			: render::look_generic_code(p_shader);
	const bf3::core::Result<std::string> skinned = render::tree_skin_shader(code);
	RID shader = shaders_[p_shader];
	if (skinned) {
		RenderingServer *rs = RenderingServer::get_singleton();
		shader = rs->shader_create();
		rs->shader_set_code(shader, to_godot(level_shader_code(*skinned)));
		shaders_.push_back(shader);
	} else {
		UtilityFunctions::push_error(
				to_godot("[trees] a tree material's shader takes no tree skin: " + skinned.error().message));
	}
	tree_shaders_[p_shader] = shader;
	return shader;
}

ScatterDrawStats LevelUpload::scatter_stats() const {
	ScatterDrawStats total;
	for (const std::unique_ptr<TerrainScatterDraw> &draw : scatter_draws_) {
		const ScatterDrawStats s = draw->stats();
		total.cells_generated += s.cells_generated;
		total.cells_drawn += s.cells_drawn;
		total.multimeshes += s.multimeshes;
		total.instances += s.instances;
		total.instances_drawn += s.instances_drawn;
		total.types_drawn += s.types_drawn;
	}
	return total;
}

bool LevelUpload::finished() const {
	if (plan_ == nullptr || !lanes_done() || !materials_ready_.load(std::memory_order_acquire) ||
			in_flight_.load(std::memory_order_acquire) != 0 || !pending_instances_.empty() ||
			!pending_terrains_.empty() || !task_ids_.empty() || placed_decals_.pending() || !edges_built_) {
		return false;
	}
	{
		std::lock_guard lock(queue_mutex_);
		if (!queue_.empty()) {
			return false;
		}
	}
	std::lock_guard lock(done_mutex_);
	return done_.empty();
}

void LevelUpload::wait_tasks() {
	WorkerThreadPool *pool = WorkerThreadPool::get_singleton();
	{

		std::lock_guard lock(queue_mutex_);
		if (lanes_ != nullptr) {
			for (const Item &item : queue_) {
				lanes_->release_bytes(item.bytes);
			}
		}
		queue_.clear();
	}
	for (const int64_t id : task_ids_) {
		pool->wait_for_task_completion(id);
	}
	task_ids_.clear();
}

void LevelUpload::free_all() {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs == nullptr) {
		return;
	}
	scatter_draws_.clear();
	detail_draws_.clear();
	page_draws_.clear();
	page_terrain_.reset();
	pages_checked_ = false;
	scatter_checked_ = false;
	{
		std::lock_guard lock(queue_mutex_);
		scatters_.clear();
	}
	placed_decals_.free_all();
	std::vector<Done> done;
	{
		std::lock_guard lock(done_mutex_);
		done.swap(done_);
	}
	for (const Done &d : done) {
		if (d.rid.is_valid()) {
			rs->free_rid(d.rid);
		}
	}
	for (const Done &d : done) {
		for (const auto &[index, rid] : d.lods) {
			rs->free_rid(rid);
		}
	}
	for (EdgeDrawBuilding &b : edge_buildings_) {
		for (EdgeDrawGroup &g : b.groups) {
			if (g.node.is_valid()) {
				rs->free_rid(g.node);
			}
			if (g.multimesh.is_valid()) {
				rs->free_rid(g.multimesh);
			}
		}
	}
	edge_buildings_.clear();
	edges_built_ = !edges_on_ || plan_ == nullptr || plan_->edges.placements.empty();
	edges_logged_ = false;
	edges_view_logged_ = false;
	edge_visible_buildings_ = 0;
	edge_visible_groups_ = 0;
	edge_visible_slots_ = 0;
	edge_lod_switches_ = 0;
	for (std::vector<RID> *list : { &instances_, &meshes_, &extra_lods_, &terrain_meshes_, &materials_,
				 &glow_materials_, &terrain_materials_, &terrain_look_rids_, &textures_, &shaders_ }) {
		for (RID &r : *list) {
			if (r.is_valid()) {
				rs->free_rid(r);
			}
			r = RID();
		}
		list->clear();
	}
	pending_instances_.clear();
	pending_terrains_.clear();
	plan_instances_.clear();
	tree_shaders_.clear();
	mesh_bone_boxes_.clear();
	mesh_surface_slots_.clear();
	instance_visible_.clear();
	lod_meshes_.clear();
	lod0_of_.clear();
	mesh_lod_views_.clear();
	view_items_.clear();
	view_data_.clear();
	view_results_.clear();
	instance_lod_.clear();
	instance_drawn_.clear();
	instance_cast_.clear();
}

void LevelUpload::set_instance_visible(uint32_t p_instance, bool p_visible) {
	if (p_instance >= instance_visible_.size() || (instance_visible_[p_instance] != 0) == p_visible) {
		return;
	}
	instance_visible_[p_instance] = p_visible ? 1 : 0;
	placed_decals_.set_instance_visible(p_instance, p_visible);
	show_instance(p_instance);
}

void LevelUpload::show_instance(uint32_t p_instance) {	if (plan_instances_[p_instance].is_valid()) {
		RenderingServer::get_singleton()->instance_set_visible(
				plan_instances_[p_instance], instance_visible_[p_instance] != 0 && instance_drawn_[p_instance] != 0);
	}
}

void LevelUpload::view(const render::ViewCamera &p_camera) {
	if (plan_ == nullptr) {
		return;
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	const float k = render::lod_fov_factor(p_camera.fov_y);
	const render::ScreenProjection projection = render::screen_projection(p_camera);
	const float scale = render::WorldShadowSettings{}.cull_screen_area_scale;
	const uint64_t began = now_us();
	uint64_t switches = 0, tree_switches = 0, dropped = 0, shadows_only = 0, cut = 0, empty_lod = 0;
	if (view_results_.size() != view_data_.size()) {
		view_results_.resize(view_data_.size());
	}
	// INFERRED: notes R20-VG-trees S5 to S7 give trees a separate shadow LOD, but Godot draws one instance mesh in
	// colour and shadow; the tree base LOD and shadow cut still follow the draw sphere. Settle: a shadow-pass LOD slot.
	render::instance_views(projection, k, view_data_, scale, view_results_);
	for (size_t at = 0; at < view_items_.size(); ++at) {
		ViewItem &item = view_items_[at];
		const render::InstanceView &v = view_results_[at];
		const uint32_t i = item.instance;
		// INFERRED: a static model group's member picks its LOD by its own sphere, as a standalone mesh does.
		// Settle: how the group renderer picks its instances' LODs (notes R17-VG-screencull Not found).
		// SOURCE: notes R17-VG-lod L6 and R15-VG-cull R8: a tree takes its LOD by the same routine, and each LOD's
		// sections skin through their own bone index lists to the tree's nodes.
		bool base_valid = false;
		if (v.lod < item.lod_count) {
			base_valid = v.lod < 32 ? ((item.lod_valid_mask >> v.lod) & 1u) != 0u : (*item.lods)[v.lod].is_valid();
		}
		if (v.lod != item.lod && base_valid) {
			rs->instance_set_base(item.rid, (*item.lods)[v.lod]);
			item.lod = v.lod;
			instance_lod_[i] = v.lod;
			++switches;
			tree_switches += item.tree ? 1 : 0;
		}
		const uint8_t drawn = v.drawn && base_valid ? 1 : 0;
		empty_lod += v.drawn && !base_valid ? 1 : 0;
		if (drawn != item.drawn) {
			item.drawn = drawn;
			instance_drawn_[i] = drawn;
			show_instance(i);
		}
		const uint8_t cast = v.shadows_only ? 2 : v.casts ? 1 : 0;
		if (cast != item.cast) {
			item.cast = cast;
			instance_cast_[i] = cast;
			rs->instance_geometry_set_cast_shadows_setting(item.rid,
					cast == 2			? RenderingServer::SHADOW_CASTING_SETTING_SHADOWS_ONLY
							: cast == 1 ? RenderingServer::SHADOW_CASTING_SETTING_DOUBLE_SIDED
										: RenderingServer::SHADOW_CASTING_SETTING_OFF);
		}
		dropped += v.drawn ? 0 : 1;
		shadows_only += v.shadows_only ? 1 : 0;
		cut += view_data_[at].casts && !v.casts ? 1 : 0;
	}
	update_edges(p_camera);
	std::lock_guard lock(stats_mutex_);
	stats_.lod_switches += switches;
	stats_.tree_lod_switches += tree_switches;
	stats_.screen_dropped = dropped;
	stats_.screen_shadows_only = shadows_only;
	stats_.shadow_cut = cut;
	stats_.empty_lod = empty_lod;
	stats_.edge_visible_buildings = edge_visible_buildings_;
	stats_.edge_visible_groups = edge_visible_groups_;
	stats_.edge_visible_slots = edge_visible_slots_;
	stats_.edge_lod_switches = edge_lod_switches_;
	stats_.view_us = double(now_us() - began);
	stats_.view_us_max = std::max(stats_.view_us_max, stats_.view_us);
}

void LevelUpload::build_edges() {
	if (edges_built_ || plan_ == nullptr || !lanes_done() || !materials_ready_.load(std::memory_order_acquire) ||
			in_flight_.load(std::memory_order_acquire) != 0 || !pending_instances_.empty() ||
			!pending_terrains_.empty()) {
		return;
	}
	{
		std::lock_guard lock(done_mutex_);
		if (!done_.empty()) {
			return;
		}
	}
	{
		std::lock_guard lock(queue_mutex_);
		if (!queue_.empty()) {
			return;
		}
	}
	edges_built_ = true;
	const render::LevelScenePlan &plan = *plan_;
	const render::EdgeModelPlan &edges = plan.edges;
	RenderingServer *rs = RenderingServer::get_singleton();
	edge_buildings_.resize(edges.placements.size());
	edge_buildings_.shrink_to_fit();
	size_t buildings = 0, groups = 0, slots = 0, light_mapped = 0;
	std::set<uint32_t> meshes;
	for (size_t pi = 0; pi < edges.placements.size(); ++pi) {
		const render::EdgePlacementPlan &pl = edges.placements[pi];
		EdgeDrawBuilding &building = edge_buildings_[pi];
		building.placement = uint32_t(pi);
		building.asset = pl.asset;
		if (pl.asset >= edges.assets.size()) {
			continue;
		}
		const render::EdgeBuildingPlan &asset = edges.assets[pl.asset];
		const uint32_t count = uint32_t(asset.table.transforms.size());
		std::vector<render::EdgeActiveRange> ranges;
		if (pl.use_active_list) {
			ranges = pl.active_ranges;
		} else if (count > 0) {
			// STAND-IN: no active-list creator was found (notes R21 checker 12), so intact buildings draw every
			// slot; use_active_list and active_ranges plug in a source. Settle: that missing population code traced.
			ranges.push_back(render::EdgeActiveRange{ 0, uint16_t(count) });
		}
		const render::EdgeListResult listed = render::edge_list_active(asset.table, asset.light_map_uvs, ranges);
		const core::res::EnlightenMeshInstance *entry = nullptr;
		const render::LightMapAtlasRect *rect = nullptr;
		render::LightMapAtlasRect rect_value{};
		if (pl.light_map) {
			entry = render::light_map_entry(plan.light_maps, *pl.light_map);
			if (entry != nullptr && pl.light_map->database < plan.light_maps.atlas.rects.size()) {
				const std::optional<render::LightMapAtlasRect> &r = plan.light_maps.atlas.rects[pl.light_map->database];
				if (r) {
					rect_value = *r;
					rect = &rect_value;
				}
			}
		}
		const render::LightMapAtlas &atlas = plan.light_maps.atlas;
		const bool atlas_ok = rect != nullptr && atlas.width > 0 && atlas.height > 0;
		const float su = atlas_ok ? float(rect->width) / float(atlas.width) : 0.0f;
		const float sv = atlas_ok ? float(rect->height) / float(atlas.height) : 0.0f;
		const float ox = atlas_ok ? float(rect->x) / float(atlas.width) : 0.0f;
		const float oy = atlas_ok ? float(rect->y) / float(atlas.height) : 0.0f;
		const std::array<float, 4> clamp = atlas_ok ? render::atlas_clamp(*rect, atlas) : std::array<float, 4>{};
		size_t record_at = 0;
		for (size_t g = 0; g < asset.mesh.size() && g < listed.group_counts.size(); ++g) {
			const uint32_t group_count = listed.group_counts[g];
			const size_t first_record = record_at;
			record_at += group_count;
			if (group_count == 0 || asset.mesh[g] >= plan.meshes.size() || asset.mesh[g] >= lod_meshes_.size()) {
				continue;
			}
			const uint32_t mesh_plan = asset.mesh[g];
			const std::vector<RID> &lods = lod_meshes_[mesh_plan];
			RID lod_mesh;
			for (size_t l = 0; l < lods.size() && !lod_mesh.is_valid(); ++l) {
				if (lods[l].is_valid()) {
					lod_mesh = lods[l];
				}
			}
			if (!lod_mesh.is_valid()) {
				continue;
			}
			const RID multimesh = rs->multimesh_create();
			rs->multimesh_allocate_data(multimesh, int32_t(group_count), RenderingServer::MULTIMESH_TRANSFORM_3D,
					false, true);
			for (uint32_t k = 0; k < group_count; ++k) {
				const render::EdgeListerRecord &record = listed.records[first_record + k];
				const render::EdgeSlot slot = render::edge_pack_slot(record, entry);
				std::array<float, 16> h{};
				for (size_t i = 0; i < 16; ++i) {
					h[i] = core::res::half_to_f32(slot[i]);
				}
				const Basis basis(h[0], h[4], h[8], h[1], h[5], h[9], h[2], h[6], h[10]);
				rs->multimesh_instance_set_transform(multimesh, int32_t(k), Transform3D(basis, Vector3(h[3], h[7], h[11])));
				Color custom(0.0f, 0.0f, 0.0f, 0.0f);
				if (atlas_ok) {
					const float u0 = std::clamp(h[12] * su + ox, clamp[0], clamp[2]);
					const float v0 = std::clamp(h[13] * sv + oy, clamp[1], clamp[3]);
					const float u1 = std::clamp(h[14] * su + ox, clamp[0], clamp[2]);
					const float v1 = std::clamp(h[15] * sv + oy, clamp[1], clamp[3]);
					custom = Color(u0, v0, u1, v1);
				}
				rs->multimesh_instance_set_custom_data(multimesh, int32_t(k), custom);
			}
			rs->multimesh_set_mesh(multimesh, lod_mesh);
			rs->multimesh_set_visible_instances(multimesh, int32_t(group_count));
			const RID node = rs->instance_create2(multimesh, scenario_);
			rs->instance_set_transform(node, instance_transform(pl.transform));
			rs->instance_geometry_set_cast_shadows_setting(node, RenderingServer::SHADOW_CASTING_SETTING_OFF);
			rs->instance_set_visible(node, false);
			if (pl.instance != render::kNoEdgeInstance && pl.instance < plan.instances.size()) {
				const render::ObjectSurfaceLight light =
						render::instance_surface_light(plan, plan.instances[pl.instance]);
				if (light.probe) {
					for (size_t c = 0; c < render::kObjectProbeInstance.size(); ++c) {
						const core::res::Vec4 &row = light.rows[c];
						rs->instance_geometry_set_shader_parameter(node,
								to_godot(std::string(render::kObjectProbeInstance[c])),
								Vector4(row[0], row[1], row[2], row[3]));
					}
					const core::res::Vec4 &o = light.rows[3];
					rs->instance_geometry_set_shader_parameter(node,
							to_godot(std::string(render::kObjectProbeVisibilityInstance)),
							Vector4(o[0], o[1], o[2], o[3]));
				}
			}
			EdgeDrawGroup draw;
			draw.mesh = mesh_plan;
			draw.active_count = group_count;
			draw.multimesh = multimesh;
			draw.node = node;
			building.groups.push_back(draw);
			meshes.insert(mesh_plan);
			++groups;
			slots += group_count;
		}
		if (!building.groups.empty()) {
			++buildings;
			if (entry != nullptr && atlas_ok) {
				++light_mapped;
			}
		}
	}
	{
		std::lock_guard lock(stats_mutex_);
		stats_.edge_buildings += buildings;
		stats_.edge_meshes += meshes.size();
		stats_.edge_groups += groups;
		stats_.edge_slots += slots;
		stats_.edge_light_mapped += light_mapped;
	}
	char line[200];
	std::snprintf(line, sizeof(line),
			"[level] edge models: %zu buildings, %zu meshes, %zu groups, %zu slots, %zu light-mapped", buildings,
			meshes.size(), groups, slots, light_mapped);
	UtilityFunctions::print(to_godot(std::string(line)));
	edges_logged_ = true;
}

void LevelUpload::update_edges(const render::ViewCamera &p_camera) {
	if (!edges_built_ || edge_buildings_.empty()) {
		edge_visible_buildings_ = 0;
		edge_visible_groups_ = 0;
		edge_visible_slots_ = 0;
		return;
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	const render::EdgeModelPlan &edges = plan_->edges;
	render::EdgeSlotBudget budget{};
	uint64_t vis_buildings = 0, vis_groups = 0, vis_slots = 0;
	for (EdgeDrawBuilding &building : edge_buildings_) {
		if (building.placement >= edges.placements.size()) {
			continue;
		}
		const render::EdgePlacementPlan &pl = edges.placements[building.placement];
		bool visible = pl.visible_at_start;
		if (pl.instance != render::kNoEdgeInstance && pl.instance < instance_visible_.size()) {
			visible = instance_visible_[pl.instance] != 0;
		}
		// INFERRED: the 50 m camera distance gate uses the camera-to-building-origin distance; Settle: the exact
		// engine distance operand and whether it subtracts a bounding radius read.
		const float dx = pl.transform.trans[0] - p_camera.position.x;
		const float dy = pl.transform.trans[1] - p_camera.position.y;
		const float dz = pl.transform.trans[2] - p_camera.position.z;
		const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
		render::EdgeVisibility gate;
		gate.static_model_enable = render::kEdgeModelStaticEnableDefault;
		gate.edge_models_enable = render::kEdgeModelEnableDefault;
		// SOURCE: notes R19-MT-edgedec D5 and R21-MT-edgedraw Q4/checker: the view mask intersects the non-state-1
		// job views; the main view is bit 0, and EdgeModelCastShadowsEnable off keeps pass 3 undrawn.
		gate.building_view_mask = visible ? 1u : 0u;
		gate.job_views = 1u;
		gate.camera_distance = distance;
		gate.view_distance = render::kEdgeModelViewDistanceDefault;
		gate.render_set = pl.asset < edges.assets.size() && !building.groups.empty();
		bool draw = render::edge_building_draws(gate);
		uint32_t active_count = 0;
		for (const EdgeDrawGroup &g : building.groups) {
			active_count += g.active_count;
		}
		if (draw && active_count > 0 && !render::edge_slot_budget_commit(budget, active_count)) {
			draw = false;
		}
		const bool building_visible = draw && active_count > 0;
		if (building_visible) {
			++vis_buildings;
			vis_slots += active_count;
		}
		for (EdgeDrawGroup &g : building.groups) {
			bool group_visible = building_visible && g.active_count > 0;
			if (group_visible) {
				// INFERRED: notes R19-MT-edgedec D5 give the LOD metric as distance x EdgeModelLodScale; the
				// camera-to-building-origin distance gate operand stands in. Settle: the engine's exact LOD operand.
				const render::MeshLodView &view = g.mesh < mesh_lod_views_.size() ? mesh_lod_views_[g.mesh]
																				 : render::MeshLodView{};
				uint32_t lod = render::lod_index(view, distance * render::kEdgeModelLodScaleDefault);
				if (view.lods == 0) {
					lod = 0;
				} else if (lod >= view.lods) {
					lod = view.lods - 1;
				}
				const std::vector<RID> &lods = g.mesh < lod_meshes_.size() ? lod_meshes_[g.mesh] : std::vector<RID>{};
				RID lod_mesh;
				uint32_t chosen = lod;
				for (int32_t l = int32_t(lod); l >= 0; --l) {
					if (size_t(l) < lods.size() && lods[size_t(l)].is_valid()) {
						lod_mesh = lods[size_t(l)];
						chosen = uint32_t(l);
						break;
					}
				}
				if (!lod_mesh.is_valid()) {
					group_visible = false;
				} else {
					if (rs->multimesh_get_mesh(g.multimesh) != lod_mesh) {
						rs->multimesh_set_mesh(g.multimesh, lod_mesh);
						++edge_lod_switches_;
					}
					g.lod = chosen;
				}
			}
			if (group_visible != g.visible) {
				rs->instance_set_visible(g.node, group_visible);
				g.visible = group_visible;
			}
			if (group_visible) {
				++vis_groups;
			}
		}
	}
	edge_visible_buildings_ = vis_buildings;
	edge_visible_groups_ = vis_groups;
	edge_visible_slots_ = vis_slots;
	if (!edges_view_logged_ && vis_buildings > 0) {
		edges_view_logged_ = true;
		char line[160];
		std::snprintf(line, sizeof(line), "[edge] view: %llu buildings visible, %llu groups, %llu slots",
				(unsigned long long)vis_buildings, (unsigned long long)vis_groups, (unsigned long long)vis_slots);
		UtilityFunctions::print(to_godot(std::string(line)));
	}
}

UploadStats LevelUpload::stats() const {
	std::lock_guard lock(stats_mutex_);
	return stats_;
}

std::vector<std::pair<std::string, std::string>> LevelUpload::failures() const {
	std::lock_guard lock(queue_mutex_);
	return failures_;
}

size_t LevelUpload::mesh_rids() const {
	size_t n = 0;
	for (const RID &r : meshes_) {
		n += r.is_valid() ? 1 : 0;
	}
	return n;
}

RID LevelUpload::mesh_rid(uint32_t p_mesh) const {
	return p_mesh < meshes_.size() ? meshes_[p_mesh] : RID();
}

RID LevelUpload::material_rid(uint32_t p_material) const {
	return p_material < materials_.size() ? materials_[p_material] : RID();
}

RID LevelUpload::texture_rid(uint32_t p_texture) const {
	return p_texture < textures_.size() ? textures_[p_texture] : RID();
}

}
