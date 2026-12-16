#include "ao_effect.h"

#include "godot_util.h"
#include "rd_compute.h"

#include "bf3/core/util/format.h"

#include <godot_cpp/classes/rd_sampler_state.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/render_scene_buffers_rd.hpp>
#include <godot_cpp/classes/render_scene_data.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/uniform_set_cache_rd.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include <cmath>
#include <cstring>

namespace bf3::godot_side {

using namespace godot;

namespace {

constexpr uint32_t kGroupSide = 8;

const char *kViewHead = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(push_constant, std430) uniform Params {
	ivec2 size;
	float depth_a;
	float depth_b;
	float scale_x;
	float scale_y;
	float radius;
	float attenuation;
	float angle_bias;
	float power;
	float contrast;
	float footprint;
	uint directions;
	uint steps;
	uint random_width;
	uint unused;
	vec2 ndc_scale;
	vec2 ndc_bias;
	vec2 inv_view_scale;
} params;
float view_depth(float d) {
	return params.depth_b / (d + params.depth_a);
}
vec3 view_at(sampler2D depth, ivec2 p) {
	p = clamp(p, ivec2(0), params.size - 1);
	float z = view_depth(texelFetch(depth, p, 0).r);
	vec2 ndc = vec2(p) * params.ndc_scale + params.ndc_bias;
	return vec3(ndc.x * z * params.inv_view_scale.x, ndc.y * z * params.inv_view_scale.y, z);
}
)";

// STAND-IN: per step max(0, N.V - sin(bias)) x max(0, 1 - attenuation d^2 / r^2), AO = saturate(1 - contrast x
// mean)^power. Settle: the HBAO kernel decoded (notes R17-VE-bloom-ao A2).
// SOURCE: notes R17-VE-bloom-ao A2 and its checker: HbaoHalfResEnable and HbaoHalfResDepthEnable are on by
// GlobalPostProcessSettings' constructor, so the AO runs at half size from every second depth texel.
// INFERRED: HbaoMaxFootprintRadius caps the radius as a share of the view width. Settle: the kernel decoded (A2).
const char *kAoMain = R"(layout(set = 0, binding = 0) uniform sampler2D depth_texture;
layout(r16f, set = 0, binding = 1) uniform restrict writeonly image2D ao_image;
void main() {
	ivec2 h = ivec2(gl_GlobalInvocationID.xy);
	if (h.x >= (params.size.x + 1) / 2 || h.y >= (params.size.y + 1) / 2) {
		return;
	}
	ivec2 p = min(h * 2, params.size - 1);
	float d = texelFetch(depth_texture, p, 0).r;
	if (d <= 0.0) {
		imageStore(ao_image, h, vec4(1.0));
		return;
	}
	vec3 c = view_at(depth_texture, p);
	vec3 dx0 = view_at(depth_texture, p + ivec2(2, 0)) - c;
	vec3 dx1 = c - view_at(depth_texture, p - ivec2(2, 0));
	vec3 dy0 = view_at(depth_texture, p + ivec2(0, 2)) - c;
	vec3 dy1 = c - view_at(depth_texture, p - ivec2(0, 2));
	vec3 n = normalize(cross(abs(dx0.z) < abs(dx1.z) ? dx0 : dx1, abs(dy0.z) < abs(dy1.z) ? dy0 : dy1));
	if (dot(n, c) > 0.0) {
		n = -n;
	}
	float pixels = params.radius * params.scale_x * 0.5 * float(params.size.x) / c.z;
	pixels = min(pixels, params.footprint * float(params.size.x));
	if (pixels < 2.0) {
		imageStore(ao_image, h, vec4(1.0));
		return;
	}
	uint w = max(params.random_width, 1u);
	uint cell = uint(h.x) % w + (uint(h.y) % w) * w;
	float jitter = fract(float(cell) * 0.618034);
	float bias = sin(params.angle_bias);
	float r2 = params.radius * params.radius;
	float occlusion = 0.0;
	float inv_steps = 1.0 / float(max(params.steps, 1u));
	if (params.directions == 6u) {
		float delta = 1.04719755 * jitter;
		float rot_c = cos(delta), rot_s = sin(delta);
		const vec2 base_dirs[6] = vec2[6](vec2(1.0, 0.0), vec2(0.5, 0.8660254), vec2(-0.5, 0.8660254),
				vec2(-1.0, 0.0), vec2(-0.5, -0.8660254), vec2(0.5, -0.8660254));
		for (uint i = 0u; i < 6u; ++i) {
			vec2 b = base_dirs[i];
			vec2 dir = vec2(b.x * rot_c - b.y * rot_s, b.x * rot_s + b.y * rot_c);
			for (uint s = 1u; s <= params.steps; ++s) {
				float t = (float(s) - 1.0 + jitter) * inv_steps;
				ivec2 q = p + ivec2(round(dir * max(2.0, pixels * (t + inv_steps))));
				vec3 v = view_at(depth_texture, q) - c;
				float l2 = dot(v, v);
				if (l2 <= 1e-8) {
					continue;
				}
				float falloff = max(0.0, 1.0 - params.attenuation * l2 / r2);
				occlusion += max(0.0, dot(n, v) * inversesqrt(l2) - bias) * falloff;
			}
		}
	} else {
		for (uint i = 0u; i < params.directions; ++i) {
			float a = 6.2831853 * (float(i) + jitter) / float(params.directions);
			vec2 dir = vec2(cos(a), sin(a));
			for (uint s = 1u; s <= params.steps; ++s) {
				float t = (float(s) - 1.0 + jitter) * inv_steps;
				ivec2 q = p + ivec2(round(dir * max(2.0, pixels * (t + inv_steps))));
				vec3 v = view_at(depth_texture, q) - c;
				float l2 = dot(v, v);
				if (l2 <= 1e-8) {
					continue;
				}
				float falloff = max(0.0, 1.0 - params.attenuation * l2 / r2);
				occlusion += max(0.0, dot(n, v) * inversesqrt(l2) - bias) * falloff;
			}
		}
	}
	occlusion /= float(max(params.directions * params.steps, 1u));
	float ao = pow(clamp(1.0 - params.contrast * occlusion, 0.0, 1.0), params.power);
	imageStore(ao_image, h, vec4(ao));
}
)";

// STAND-IN: a 4x4 depth-weighted box blur for HBAO's bilateral blur and temporal filter. Settle: those passes decoded
// (notes R17-VE-bloom-ao A2 checker, seen and not decoded).
const char *kApplyMain = R"(layout(set = 0, binding = 0) uniform sampler2D depth_texture;
layout(r16f, set = 0, binding = 1) uniform restrict readonly image2D ao_image;
layout(rgba16f, set = 0, binding = 2) uniform restrict image2D color_image;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= params.size.x || p.y >= params.size.y) {
		return;
	}
	float d = texelFetch(depth_texture, p, 0).r;
	if (d <= 0.0) {
		return;
	}
	float z = view_depth(d);
	float sum = 0.0;
	float weight = 0.0;
	ivec2 half_size = (params.size + 1) / 2;
	for (int y = -2; y < 2; ++y) {
		for (int x = -2; x < 2; ++x) {
			ivec2 q = clamp(p / 2 + ivec2(x, y), ivec2(0), half_size - 1);
			float zq = view_depth(texelFetch(depth_texture, min(q * 2, params.size - 1), 0).r);
			float k = abs(zq - z) <= 0.1 * z ? 1.0 : 0.0;
			sum += imageLoad(ao_image, q).r * k;
			weight += k;
		}
	}
	float ao = weight > 0.0 ? sum / weight : 1.0;
	vec4 color = imageLoad(color_image, p);
	imageStore(color_image, p, vec4(color.rgb * ao, color.a));
}
)";

struct Params {
	int32_t width = 0;
	int32_t height = 0;
	float depth_a = 0.0f;
	float depth_b = 0.0f;
	float scale_x = 0.0f;
	float scale_y = 0.0f;
	float radius = 0.0f;
	float attenuation = 0.0f;
	float angle_bias = 0.0f;
	float power = 1.0f;
	float contrast = 1.0f;
	float footprint = 0.0f;
	uint32_t directions = 0;
	uint32_t steps = 0;
	uint32_t random_width = 0;
	uint32_t unused = 0;
	float ndc_scale_x = 0.0f;
	float ndc_scale_y = 0.0f;
	float ndc_bias_x = 0.0f;
	float ndc_bias_y = 0.0f;
	float inv_view_scale_x = 0.0f;
	float inv_view_scale_y = 0.0f;
};
static_assert(sizeof(Params) == 88);

}

Bf3AoEffect::Bf3AoEffect() {
	// SOURCE: notes R17-VE-bloom-ao A4 and its checker: AO multiplies the scene target after the deferred light pass
	// and before the sky, so it darkens all opaque lighting and nothing drawn later.
	set_effect_callback_type(EFFECT_CALLBACK_TYPE_POST_OPAQUE);
}

Bf3AoEffect::~Bf3AoEffect() = default;

void Bf3AoEffect::_notification(int p_what) {
	if (p_what == NOTIFICATION_PREDELETE) {
		release();
	}
}

void Bf3AoEffect::set_ao(const render::LookAo &p_ao) {
	std::lock_guard lock(mutex_);
	ao_ = p_ao;
}

void Bf3AoEffect::skip(const std::string &p_reason) {
	std::lock_guard lock(mutex_);
	skipped_ = p_reason;
}

std::string Bf3AoEffect::skipped() const {
	std::lock_guard lock(mutex_);
	return skipped_;
}

std::string Bf3AoEffect::error() const {
	std::lock_guard lock(mutex_);
	return error_;
}

bool Bf3AoEffect::create(RenderingDevice &r_rd) {
	rd_ = &r_rd;
	std::string failure = rd_compute_pipeline(r_rd, std::string(kViewHead) + kAoMain, "ao", ao_shader_, ao_pipeline_);
	if (failure.empty()) {
		failure = rd_compute_pipeline(
				r_rd, std::string(kViewHead) + kApplyMain, "ao apply", apply_shader_, apply_pipeline_);
	}
	if (!failure.empty()) {
		std::lock_guard lock(mutex_);
		error_ = std::move(failure);
		return false;
	}
	Ref<RDSamplerState> state;
	state.instantiate();
	state->set_min_filter(RenderingDevice::SAMPLER_FILTER_NEAREST);
	state->set_mag_filter(RenderingDevice::SAMPLER_FILTER_NEAREST);
	sampler_ = r_rd.sampler_create(state);
	return sampler_.is_valid();
}

bool Bf3AoEffect::fit(RenderingDevice &r_rd, const Vector2i &p_size) {
	if (ao_texture_.is_valid() && size_ == p_size) {
		return true;
	}
	if (ao_texture_.is_valid()) {
		r_rd.free_rid(ao_texture_);
		ao_texture_ = RID();
	}
	Ref<RDTextureFormat> format;
	format.instantiate();
	format->set_format(RenderingDevice::DATA_FORMAT_R16_SFLOAT);
	format->set_width(uint32_t((p_size.x + 1) / 2));
	format->set_height(uint32_t((p_size.y + 1) / 2));
	format->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT);
	Ref<RDTextureView> view;
	view.instantiate();
	ao_texture_ = r_rd.texture_create(format, view);
	size_ = p_size;
	return ao_texture_.is_valid();
}

void Bf3AoEffect::release() {
	if (rd_ == nullptr) {
		return;
	}
	for (RID *r : { &ao_pipeline_, &ao_shader_, &apply_pipeline_, &apply_shader_, &ao_texture_, &sampler_ }) {
		if (r->is_valid()) {
			rd_->free_rid(*r);
			*r = RID();
		}
	}
	rd_ = nullptr;
}

void Bf3AoEffect::_render_callback(int32_t p_effect_callback_type, RenderData *p_render_data) {
	if (p_effect_callback_type != EFFECT_CALLBACK_TYPE_POST_OPAQUE || p_render_data == nullptr || failed_) {
		return;
	}
	render::LookAo ao;
	{
		std::lock_guard lock(mutex_);
		ao = ao_;
	}
	if (!ao.on) {
		return;
	}
	RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
	Ref<RenderSceneBuffersRD> buffers = p_render_data->get_render_scene_buffers();
	RenderSceneData *scene = p_render_data->get_render_scene_data();
	if (rd == nullptr || buffers.is_null() || scene == nullptr) {
		skip("no rendering device, scene buffers or scene data");
		return;
	}
	if (rd_ == nullptr && !create(*rd)) {
		failed_ = true;
		return;
	}
	const Vector2i size = buffers->get_internal_size();
	if (size.x <= 0 || size.y <= 0 || !fit(*rd, size)) {
		skip("no AO texture of the internal size");
		return;
	}
	const Projection projection = scene->get_cam_projection();
	Params params;
	params.width = size.x;
	params.height = size.y;
	// WHY: the scene data's projection is the one the depth buffer was drawn with (reverse Z, Vulkan's Y), so the
	// view distance of a depth d is P[3][2] / (d + P[2][2]).
	params.depth_a = float(projection.columns[2][2]);
	params.depth_b = float(projection.columns[3][2]);
	params.scale_x = float(projection.columns[0][0]);
	params.scale_y = float(projection.columns[1][1]);
	params.radius = ao.radius;
	params.attenuation = ao.attenuation;
	params.angle_bias = ao.angle_bias;
	params.power = ao.power;
	params.contrast = ao.contrast;
	params.footprint = ao.footprint;
	params.directions = ao.directions;
	params.steps = ao.steps;
	params.random_width = ao.random_width;
	if (!(params.depth_b > 0.0f && params.scale_x != 0.0f && params.scale_y != 0.0f)) {
		skip(core::fmt("projection depth terms %g %g, scale %g %g", double(params.depth_a), double(params.depth_b),
				double(params.scale_x), double(params.scale_y)));
		return;
	}
	params.ndc_scale_x = 2.0f / float(size.x);
	params.ndc_scale_y = 2.0f / float(size.y);
	params.ndc_bias_x = 1.0f / float(size.x) - 1.0f;
	params.ndc_bias_y = 1.0f / float(size.y) - 1.0f;
	params.inv_view_scale_x = 1.0f / params.scale_x;
	params.inv_view_scale_y = 1.0f / params.scale_y;
	PackedByteArray bytes;
	bytes.resize(int64_t(sizeof(Params)));
	std::memcpy(bytes.ptrw(), &params, sizeof(Params));
	const uint32_t groups_x = (uint32_t(size.x) + kGroupSide - 1) / kGroupSide;
	const uint32_t groups_y = (uint32_t(size.y) + kGroupSide - 1) / kGroupSide;
	for (uint32_t view = 0; view < buffers->get_view_count() && view < 1; ++view) {
		const RID depth = buffers->get_depth_layer(view);
		const RID color = buffers->get_color_layer(view);
		TypedArray<RDUniform> ao_uniforms;
		ao_uniforms.push_back(rd_uniform(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, sampler_, depth));
		ao_uniforms.push_back(rd_uniform(RenderingDevice::UNIFORM_TYPE_IMAGE, 1, ao_texture_));
		TypedArray<RDUniform> apply_uniforms;
		apply_uniforms.push_back(rd_uniform(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, sampler_, depth));
		apply_uniforms.push_back(rd_uniform(RenderingDevice::UNIFORM_TYPE_IMAGE, 1, ao_texture_));
		apply_uniforms.push_back(rd_uniform(RenderingDevice::UNIFORM_TYPE_IMAGE, 2, color));
		const int64_t list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, ao_pipeline_);
		rd->compute_list_bind_uniform_set(list, UniformSetCacheRD::get_cache(ao_shader_, 0, ao_uniforms), 0);
		rd->compute_list_set_push_constant(list, bytes, uint32_t(bytes.size()));
		rd->compute_list_dispatch(list, (groups_x + 1) / 2, (groups_y + 1) / 2, 1);
		rd->compute_list_add_barrier(list);
		rd->compute_list_bind_compute_pipeline(list, apply_pipeline_);
		rd->compute_list_bind_uniform_set(list, UniformSetCacheRD::get_cache(apply_shader_, 0, apply_uniforms), 0);
		rd->compute_list_set_push_constant(list, bytes, uint32_t(bytes.size()));
		rd->compute_list_dispatch(list, groups_x, groups_y, 1);
		rd->compute_list_end();
	}
	frames_.fetch_add(1, std::memory_order_relaxed);
}

}
