#include "exposure_effect.h"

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
#include <godot_cpp/variant/typed_array.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <vector>

namespace bf3::godot_side {

using namespace godot;

namespace {

constexpr uint32_t kGroupSide = 8;
constexpr uint32_t kReductionW = 256;
constexpr uint32_t kReductionH = 128;
constexpr int kBloomMaxLevels = 8;


// SOURCE: notes R18-VE-bloom-pyramid P4-P8 and its checker: Tex2d single bilinear downsample times weight,
// DownsampleQuarter 4 taps, additive ONE/ONE combine, Gaussian 15 sigma 3 zero-border blur, composite max(F,s).
const char *kDownsampleMain = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(set = 0, binding = 0) uniform sampler2D src_tex;
layout(rgba16f, set = 0, binding = 1) uniform restrict writeonly image2D dst_image;
layout(push_constant, std430) uniform Push { vec4 weight; } pc;
void main() {
	ivec2 ds = imageSize(dst_image);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= ds.x || p.y >= ds.y) {
		return;
	}
	vec2 uv = (vec2(p) + 0.5) / vec2(ds);
	imageStore(dst_image, p, texture(src_tex, uv) * pc.weight);
}
)";

const char *kQuarterMain = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(set = 0, binding = 0) uniform sampler2D src_tex;
layout(rgba16f, set = 0, binding = 1) uniform restrict writeonly image2D dst_image;
layout(push_constant, std430) uniform Push { vec4 weight; } pc;
void main() {
	ivec2 ds = imageSize(dst_image);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= ds.x || p.y >= ds.y) {
		return;
	}
	vec2 uv = (vec2(p) + 0.5) / vec2(ds);
	vec2 off = 1.0 / (4.0 * vec2(ds));
	vec4 s = texture(src_tex, uv - vec2(off.x, off.y)) + texture(src_tex, uv + vec2(off.x, -off.y)) +
			texture(src_tex, uv + vec2(-off.x, off.y)) + texture(src_tex, uv + vec2(off.x, off.y));
	imageStore(dst_image, p, s * 0.25 * pc.weight);
}
)";

const char *kCombineMain = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict readonly image2D src_image;
layout(rgba16f, set = 0, binding = 1) uniform restrict image2D dst_image;
void main() {
	ivec2 ds = imageSize(dst_image);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= ds.x || p.y >= ds.y) {
		return;
	}
	ivec2 ss = imageSize(src_image);
	vec2 uv = (vec2(p) + 0.5) / vec2(ds);
	vec2 x = uv * vec2(ss) - 0.5;
	ivec2 i0 = ivec2(floor(x));
	vec2 f = x - vec2(i0);
	vec4 a = imageLoad(src_image, clamp(i0, ivec2(0), ss - 1));
	vec4 b = imageLoad(src_image, clamp(i0 + ivec2(1, 0), ivec2(0), ss - 1));
	vec4 c = imageLoad(src_image, clamp(i0 + ivec2(0, 1), ivec2(0), ss - 1));
	vec4 d = imageLoad(src_image, clamp(i0 + ivec2(1, 1), ivec2(0), ss - 1));
	vec4 s = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
	vec4 dst = imageLoad(dst_image, p);
	imageStore(dst_image, p, vec4(dst.rgb + s.rgb, s.a));
}
)";

const char *kBlurMain = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict readonly image2D src_image;
layout(rgba16f, set = 0, binding = 1) uniform restrict writeonly image2D dst_image;
layout(push_constant, std430) uniform Push {
	float dir_x;
	float dir_y;
	float pad0;
	float pad1;
	vec4 w[4];
} pc;
float weight_at(int idx) {
	const float kw[15] = float[15](0.008846951, 0.018215906, 0.033562395, 0.055335035, 0.081638025,
			0.107777932, 0.127324582, 0.134598348, 0.127324582, 0.107777932, 0.081638025, 0.055335035,
			0.033562395, 0.018215906, 0.008846951);
	return kw[idx];
}
void main() {
	ivec2 sz = imageSize(src_image);
	ivec2 ds = imageSize(dst_image);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= ds.x || p.y >= ds.y) {
		return;
	}
	ivec2 dir = ivec2(int(pc.dir_x), int(pc.dir_y));
	vec4 sum = vec4(0.0);
	for (int i = -7; i <= 7; ++i) {
		ivec2 q = p + dir * i;
		if (q.x < 0 || q.y < 0 || q.x >= sz.x || q.y >= sz.y) {
			continue;
		}
		sum += imageLoad(src_image, q) * weight_at(i + 7);
	}
	imageStore(dst_image, p, max(sum, vec4(0.0)));
}
)";

const char *kCompositeMain = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict image2D color_image;
layout(set = 0, binding = 1) uniform sampler2D bloom_image;
layout(std430, set = 0, binding = 2) readonly buffer StateBuf {
	vec4 main0;
	vec4 extra;
} st;
layout(push_constant, std430) uniform Push {
	vec4 scale;
	float fixed_exposure;
	float use_state;
	float pad0;
	float pad1;
} pc;
void main() {
	ivec2 sz = imageSize(color_image);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= sz.x || p.y >= sz.y) {
		return;
	}
	vec4 scene = imageLoad(color_image, p);
	vec3 bloom = vec3(0.0);
	if (dot(pc.scale.rgb, pc.scale.rgb) > 0.0) {
		vec2 uv = (vec2(p) + 0.5) / vec2(sz);
		bloom = texture(bloom_image, uv).rgb;
	}
	float exposure = pc.use_state > 0.5 ? st.main0.x : pc.fixed_exposure;
	vec3 c = (scene.rgb + bloom * pc.scale.rgb) * exposure;
	imageStore(color_image, p, vec4(c, scene.a));
}
)";

// SOURCE: notes R18-VE-bloom-exposure P2/P3 and its checker: pass 0 is one bilinear sample at each 256x128
// destination centre; log writes ln(dot(rgb, weights) * scale + 1e-5), plain copies RGB, then 2x2 box passes.
const char *kReducePass0Main = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict readonly image2D src_image;
layout(rgba16f, set = 0, binding = 1) uniform restrict writeonly image2D dst_image;
layout(push_constant, std430) uniform Push {
	float scale;
	float log_mode;
	float pad0;
	float pad1;
} pc;
void main() {
	ivec2 ds = imageSize(dst_image);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= ds.x || p.y >= ds.y) {
		return;
	}
	ivec2 ss = imageSize(src_image);
	vec2 uv = (vec2(p) + 0.5) / vec2(ds);
	vec2 x = uv * vec2(ss) - 0.5;
	ivec2 i0 = ivec2(floor(x));
	vec2 f = x - vec2(i0);
	vec4 a = imageLoad(src_image, clamp(i0, ivec2(0), ss - 1));
	vec4 b = imageLoad(src_image, clamp(i0 + ivec2(1, 0), ivec2(0), ss - 1));
	vec4 c = imageLoad(src_image, clamp(i0 + ivec2(0, 1), ivec2(0), ss - 1));
	vec4 d = imageLoad(src_image, clamp(i0 + ivec2(1, 1), ivec2(0), ss - 1));
	vec4 s = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
	if (pc.log_mode > 0.5) {
		float lum = dot(s.rgb, vec3(0.30, 0.59, 0.11)) * pc.scale;
		float y = log2(lum + 1e-5) * 0.693147;
		imageStore(dst_image, p, vec4(y, y, y, y));
	} else {
		imageStore(dst_image, p, s);
	}
}
)";

// SOURCE: notes R18-VE-bloom-exposure P2 and its checker: passes 1..8 halve 256x128..2x1 into RGBA16F targets as
// exact 2x2 box averages (the 2x1 to 1x1 pass averages the pair); each target store rounds to half.
// INFERRED: one 512-thread workgroup runs passes 1..8 in shared memory with explicit half rounding per stage, equal
// to the eight target passes, to avoid eight dispatch/barrier launches. Settle: a Godot pass-cost profile.
const char *kReduceBoxMain = R"(#version 450
layout(local_size_x = 32, local_size_y = 16, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict readonly image2D src_image;
layout(rgba16f, set = 0, binding = 1) uniform restrict writeonly image2D dst_image;
shared vec4 s512[512];
shared vec4 s128[128];
shared vec4 s32[32];
shared vec4 s8[8];
shared vec4 s2[2];
vec4 half4(vec4 v) {
	return vec4(unpackHalf2x16(packHalf2x16(v.xy)), unpackHalf2x16(packHalf2x16(v.zw)));
}
vec4 box4(vec4 a, vec4 b, vec4 c, vec4 d) {
	return half4((a + b + c + d) * 0.25);
}
void main() {
	int t = int(gl_LocalInvocationID.y) * 32 + int(gl_LocalInvocationID.x);
	ivec2 blk = ivec2(int(gl_LocalInvocationID.x) * 8, int(gl_LocalInvocationID.y) * 8);
	vec4 l2[2][2];
	for (int by = 0; by < 2; ++by) {
		for (int bx = 0; bx < 2; ++bx) {
			vec4 l1[2][2];
			for (int j = 0; j < 2; ++j) {
				for (int i = 0; i < 2; ++i) {
					ivec2 q = blk + ivec2((bx * 2 + i) * 2, (by * 2 + j) * 2);
					vec4 a = imageLoad(src_image, q);
					vec4 b = imageLoad(src_image, q + ivec2(1, 0));
					vec4 c = imageLoad(src_image, q + ivec2(0, 1));
					vec4 d = imageLoad(src_image, q + ivec2(1, 1));
					l1[j][i] = box4(a, b, c, d);
				}
			}
			l2[by][bx] = box4(l1[0][0], l1[0][1], l1[1][0], l1[1][1]);
		}
	}
	s512[t] = box4(l2[0][0], l2[0][1], l2[1][0], l2[1][1]);
	barrier();
	if (t < 128) {
		int x = (t % 16) * 2;
		int y = (t / 16) * 2;
		s128[t] = box4(s512[x + y * 32], s512[x + 1 + y * 32], s512[x + (y + 1) * 32],
				s512[x + 1 + (y + 1) * 32]);
	}
	barrier();
	if (t < 32) {
		int x = (t % 8) * 2;
		int y = (t / 8) * 2;
		s32[t] = box4(s128[x + y * 16], s128[x + 1 + y * 16], s128[x + (y + 1) * 16],
				s128[x + 1 + (y + 1) * 16]);
	}
	barrier();
	if (t < 8) {
		int x = (t % 4) * 2;
		int y = (t / 4) * 2;
		s8[t] = box4(s32[x + y * 8], s32[x + 1 + y * 8], s32[x + (y + 1) * 8], s32[x + 1 + (y + 1) * 8]);
	}
	barrier();
	if (t < 2) {
		s2[t] = box4(s8[t * 2], s8[t * 2 + 1], s8[t * 2 + 4], s8[t * 2 + 5]);
	}
	barrier();
	if (t == 0) {
		imageStore(dst_image, ivec2(0), half4((s2[0] + s2[1]) * 0.5));
	}
}
)";

// SOURCE: notes R18-VE-bloom-pyramid P5-P6: combines the smaller level bilinearly into the destination and runs the
// horizontal 15-tap Gaussian zero-border blur in one shared-memory dispatch; the vertical blur follows and clamps >= 0.
const char *kFusedMain = R"(#version 450
layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict readonly image2D dst_image;
layout(set = 0, binding = 1) uniform sampler2D add_image;
layout(rgba16f, set = 0, binding = 2) uniform restrict writeonly image2D out_image;
layout(push_constant, std430) uniform Push {
	float add_flag;
	float pad0;
	float pad1;
	float pad2;
	vec4 w[4];
} pc;
shared vec4 sraw[16][30];
float weight_at(int idx) {
	const float kw[15] = float[15](0.008846951, 0.018215906, 0.033562395, 0.055335035, 0.081638025,
			0.107777932, 0.127324582, 0.134598348, 0.127324582, 0.107777932, 0.081638025, 0.055335035,
			0.033562395, 0.018215906, 0.008846951);
	return kw[idx];
}
vec4 load_add(ivec2 q, ivec2 isz) {
	return texture(add_image, (vec2(q) + 0.5) / vec2(isz));
}
void main() {
	ivec2 isz = imageSize(dst_image);
	ivec2 osz = imageSize(out_image);
	ivec2 org = ivec2(gl_WorkGroupID.xy) * 16;
	int ltid = int(gl_LocalInvocationID.y) * 16 + int(gl_LocalInvocationID.x);
	for (int idx = ltid; idx < 480; idx += 256) {
		int ry = idx / 30;
		int rx = idx % 30;
		ivec2 q = org + ivec2(rx - 7, ry);
		vec4 val = vec4(0.0);
		if (q.x >= 0 && q.y >= 0 && q.x < isz.x && q.y < isz.y) {
			val = imageLoad(dst_image, q);
			if (pc.add_flag > 0.5) {
				vec4 ad = load_add(q, isz);
				val = vec4(val.rgb + ad.rgb, ad.a);
			}
		}
		sraw[ry][rx] = val;
	}
	barrier();
	ivec2 lc = ivec2(gl_LocalInvocationID.xy);
	ivec2 q = org + lc;
	if (q.x < osz.x && q.y < osz.y) {
		vec4 sum = vec4(0.0);
		for (int i = -7; i <= 7; ++i) {
			sum += sraw[lc.y][lc.x + i + 7] * weight_at(i + 7);
		}
		imageStore(out_image, q, max(sum, vec4(0.0)));
	}
}
)";

const char *kFinishMain = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict image2D ring_image;
layout(std430, set = 0, binding = 1) buffer StateBuf {
	vec4 main0;
	vec4 extra;
} st;
layout(rgba16f, set = 0, binding = 2) uniform restrict readonly image2D new_average;
layout(push_constant, std430) uniform Push {
	float middle_gray;
	float min_exposure;
	float max_exposure;
	float adjust_time;
	float dt;
	float reset;
	float force_exposure;
	float force_middle_gray;
	float clamp_enable;
	float direct_enable;
	float log_mode;
	float pad;
} pc;
void main() {
	if (gl_GlobalInvocationID.x > 0u || gl_GlobalInvocationID.y > 0u) {
		return;
	}
	vec3 rgb = imageLoad(ring_image, ivec2(0)).rgb;
	float L = pc.log_mode > 0.5 ? exp(rgb.r) : dot(rgb, vec3(0.30, 0.59, 0.11));
	vec4 m = st.main0;
	vec4 ex = st.extra;
	float exposure = m.x;
	float luminance = m.y;
	float measured = m.z;
	float frame_count = m.w;
	float smoothed = ex.x;
	float initialized = ex.y;
	bool valid = L >= 1e-5 && L <= 10000.0098;
	if (pc.force_exposure != -1.0) {
		exposure = pc.force_exposure;
		smoothed = pc.force_exposure;
	} else if (valid) {
		float mg = pc.force_middle_gray > 0.0 ? pc.force_middle_gray : pc.middle_gray;
		float raw = mg / (L + 0.001);
		float lo = pc.min_exposure;
		float hi = max(pc.min_exposure, pc.max_exposure);
		float target = pc.clamp_enable > 0.5 ? clamp(raw, lo, hi) : raw;
		bool blend = pc.direct_enable < 0.5 && pc.adjust_time > 0.01 && pc.reset < 0.5 && initialized > 0.5;
		if (blend) {
			float f = min(max(pc.dt, 0.0) / pc.adjust_time, 1.0);
			exposure = exposure * (1.0 - f) + target * f;
			smoothed = smoothed * (1.0 - f) + raw * f;
		} else {
			exposure = target;
			smoothed = raw;
		}
		if (pc.clamp_enable > 0.5) {
			exposure = clamp(exposure, lo, hi);
		}
		luminance = L;
		measured = 1.0;
	} else {
		if (pc.clamp_enable > 0.5) {
			exposure = clamp(exposure, pc.min_exposure, max(pc.min_exposure, pc.max_exposure));
		}
	}
	st.main0 = vec4(exposure, luminance, measured, frame_count + 1.0);
	st.extra = vec4(smoothed, 1.0, 0.0, 0.0);
	imageStore(ring_image, ivec2(0), imageLoad(new_average, ivec2(0)));
}
)";

const char *kClearMain = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict writeonly image2D target_image;
layout(push_constant, std430) uniform ClearParams {
	ivec2 size;
	vec2 unused;
	vec4 value;
} pc;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x < pc.size.x && p.y < pc.size.y) {
		imageStore(target_image, p, pc.value);
	}
}
)";

struct PushWeight {
	float w[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
};
static_assert(sizeof(PushWeight) == 16);

struct BlurPush {
	float dir_x = 1.0f;
	float dir_y = 0.0f;
	float pad0 = 0.0f;
	float pad1 = 0.0f;
	float w[16] = {};
};
static_assert(sizeof(BlurPush) == 80);

struct CompositePush {
	float scale[4] = {};
	float fixed_exposure = 1.0f;
	float use_state = 1.0f;
	float pad0 = 0.0f;
	float pad1 = 0.0f;
};
static_assert(sizeof(CompositePush) == 32);

struct Pass0Push {
	float scale = 1.0f;
	float log_mode = 1.0f;
	float pad0 = 0.0f;
	float pad1 = 0.0f;
};
static_assert(sizeof(Pass0Push) == 16);

struct FinishPush {
	float middle_gray = 0.18f;
	float min_exposure = 1.0f;
	float max_exposure = 1.0f;
	float adjust_time = 0.5f;
	float dt = 0.0f;
	float reset = 0.0f;
	float force_exposure = -1.0f;
	float force_middle_gray = 0.0f;
	float clamp_enable = 1.0f;
	float direct_enable = 0.0f;
	float log_mode = 1.0f;
	float pad = 0.0f;
};
static_assert(sizeof(FinishPush) == 48);

struct ClearPush {
	int32_t width = 0;
	int32_t height = 0;
	float unused0 = 0.0f;
	float unused1 = 0.0f;
	float v[4] = {};
};
static_assert(sizeof(ClearPush) == 32);

template <class T> PackedByteArray bytes_of(const T &p_value) {
	PackedByteArray out;
	out.resize(int64_t(sizeof(T)));
	std::memcpy(out.ptrw(), &p_value, sizeof(T));
	return out;
}

Ref<RDUniform> u_image(int32_t p_binding, const RID &p_image) {
	return rd_uniform(RenderingDevice::UNIFORM_TYPE_IMAGE, p_binding, p_image);
}

Ref<RDUniform> u_sampler(int32_t p_binding, const RID &p_sampler, const RID &p_texture) {
	return rd_uniform(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, p_binding, p_sampler, p_texture);
}

Ref<RDUniform> u_storage(int32_t p_binding, const RID &p_buffer) {
	return rd_uniform(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER, p_binding, p_buffer);
}

RID cached_set(const RID &p_shader, std::initializer_list<Ref<RDUniform>> p_uniforms) {
	TypedArray<RDUniform> uniforms;
	for (const Ref<RDUniform> &u : p_uniforms) {
		uniforms.push_back(u);
	}
	return UniformSetCacheRD::get_cache(p_shader, 0, uniforms);
}

std::array<int, 2> level_size(int p_width, int p_height, int p_level) {
	const int shift = std::clamp(p_level + 1, 0, 30);
	return { std::max(1, p_width >> shift), std::max(1, p_height >> shift) };
}

}

Bf3ExposureEffect::Bf3ExposureEffect() {
	// INFERRED: the post chain (bloom add and exposure multiply) runs after the transparent pass and before Godot's
	// tonemap, matching BF3's composite into the HDR scene. Settle: the Godot tonemap hook vs post-transparent order.
	set_effect_callback_type(EFFECT_CALLBACK_TYPE_POST_TRANSPARENT);
}

Bf3ExposureEffect::~Bf3ExposureEffect() = default;

void Bf3ExposureEffect::_notification(int p_what) {
	if (p_what == NOTIFICATION_PREDELETE) {
		release();
	}
}

void Bf3ExposureEffect::set_exposure(const render::LookExposure &p_exposure) {
	std::lock_guard lock(mutex_);
	exposure_ = p_exposure;
}

void Bf3ExposureEffect::set_post(const render::LookExposure &p_exposure, const render::LookBloomPlan &p_bloom,
		const render::LookExposureMeterSource &p_meter, bool p_metering_enabled, float p_fixed_exposure) {
	std::lock_guard lock(mutex_);
	exposure_ = p_exposure;
	bloom_ = p_bloom;
	meter_ = p_meter;
	metering_enabled_ = p_metering_enabled;
	fixed_exposure_ = p_fixed_exposure;
}

void Bf3ExposureEffect::reset() {
	std::lock_guard lock(mutex_);
	reset_pending_ = true;
}

void Bf3ExposureEffect::skip(const std::string &p_reason) {
	std::lock_guard lock(mutex_);
	skipped_ = p_reason;
}

std::optional<ExposureReading> Bf3ExposureEffect::read() const {
	if (rd_ == nullptr || !state_buf_.is_valid()) {
		return std::nullopt;
	}
	const PackedByteArray bytes = rd_->buffer_get_data(state_buf_, 0, 16);
	if (bytes.size() < 16) {
		return std::nullopt;
	}
	float v[4];
	std::memcpy(v, bytes.ptr(), sizeof(v));
	if (!(v[2] > 0.5f)) {
		return std::nullopt;
	}
	return ExposureReading{ render::ExposureState{ v[0], v[1], true }, uint64_t(v[3]) };
}

std::string Bf3ExposureEffect::error() const {
	std::lock_guard lock(mutex_);
	return error_;
}

RID Bf3ExposureEffect::make_texture(RenderingDevice &r_rd, int p_width, int p_height, RenderingDevice::DataFormat p_format) {
	Ref<RDTextureFormat> format;
	format.instantiate();
	format->set_format(p_format);
	format->set_width(uint32_t(std::max(p_width, 1)));
	format->set_height(uint32_t(std::max(p_height, 1)));
	format->set_usage_bits(RenderingDevice::TEXTURE_USAGE_STORAGE_BIT | RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT);
	Ref<RDTextureView> view;
	view.instantiate();
	return r_rd.texture_create(format, view);
}

void Bf3ExposureEffect::build_uniform_sets(const RID &p_color) {
	set_down_color_ = cached_set(downsample_shader_, { u_sampler(0, linear_sampler_, p_color),
		u_image(1, bloom_tex_[0]) });
	set_quarter_color_ = cached_set(quarter_shader_, { u_sampler(0, linear_sampler_, p_color),
		u_image(1, bloom_tex_[1]) });
	for (int i = 0; i < 8; ++i) {
		if (i == 0) {
			set_down_level_[i] = cached_set(downsample_shader_, { u_sampler(0, linear_sampler_, p_color),
				u_image(1, bloom_tex_[0]) });
			set_combine_[i] = cached_set(combine_shader_, { u_image(0, bloom_tex_[1]), u_image(1, bloom_tex_[0]) });
			set_comp_[i] = cached_set(composite_shader_, { u_image(0, p_color),
				u_sampler(1, linear_sampler_, bloom_tex_[0]), u_storage(2, state_buf_) });
		} else {
			set_down_level_[i] = cached_set(downsample_shader_, { u_sampler(0, linear_sampler_, bloom_tex_[i - 1]),
				u_image(1, bloom_tex_[i]) });
			set_combine_[i] = i < 7 ? cached_set(combine_shader_, { u_image(0, bloom_tex_[i + 1]),
				u_image(1, bloom_tex_[i]) }) : RID();
			set_comp_[i] = cached_set(composite_shader_, { u_image(0, p_color),
				u_sampler(1, linear_sampler_, bloom_tex_[i]), u_storage(2, state_buf_) });
		}
		set_blur_h_[i] = cached_set(blur_shader_, { u_image(0, bloom_tex_[i]), u_image(1, bloom_scratch_[i]) });
		set_blur_v_[i] = cached_set(blur_shader_, { u_image(0, bloom_scratch_[i]), u_image(1, bloom_tex_[i]) });
		set_fused_[i] = cached_set(fused_shader_, { u_image(0, bloom_tex_[i]),
			u_sampler(1, linear_sampler_, bloom_tex_[i < 7 ? i + 1 : 0]), u_image(2, bloom_scratch_[i]) });
		set_red0_bloom_[i] = cached_set(reduce_pass0_shader_, { u_image(0, bloom_tex_[i]),
			u_image(1, reduce_tex_) });
	}
	set_red0_scene_ = cached_set(reduce_pass0_shader_, { u_image(0, p_color), u_image(1, reduce_tex_) });
	set_reduce_box_ = cached_set(reduce_box_shader_, { u_image(0, reduce_tex_), u_image(1, reduce_state_) });
	for (int i = 0; i < 4; ++i) {
		set_finish_[i] = cached_set(finish_shader_, { u_image(0, ring_tex_[i]), u_storage(1, state_buf_),
			u_image(2, reduce_state_) });
		set_clear_[i] = cached_set(clear_shader_, { u_image(0, ring_tex_[i]) });
	}
	cached_color_ = p_color;
	sets_valid_ = true;
}

bool Bf3ExposureEffect::create(RenderingDevice &r_rd) {
	rd_ = &r_rd;
	const auto compile = [&](const char *p_code, const char *p_name, RID &r_shader, RID &r_pipeline) {
		return rd_compute_pipeline(r_rd, p_code, p_name, r_shader, r_pipeline);
	};
	std::string failure;
	if (failure.empty()) failure = compile(kDownsampleMain, "bloom downsample", downsample_shader_, downsample_pipeline_);
	if (failure.empty()) failure = compile(kQuarterMain, "bloom quarter", quarter_shader_, quarter_pipeline_);
	if (failure.empty()) failure = compile(kCombineMain, "bloom combine", combine_shader_, combine_pipeline_);
	if (failure.empty()) failure = compile(kBlurMain, "bloom blur", blur_shader_, blur_pipeline_);
	if (failure.empty()) failure = compile(kFusedMain, "bloom fused blur", fused_shader_, fused_pipeline_);
	if (failure.empty()) failure = compile(kCompositeMain, "bloom composite", composite_shader_, composite_pipeline_);
	if (failure.empty()) {
		failure = compile(kReducePass0Main, "exposure reduce pass0", reduce_pass0_shader_, reduce_pass0_pipeline_);
	}
	if (failure.empty()) {
		failure = compile(kReduceBoxMain, "exposure reduce box", reduce_box_shader_, reduce_box_pipeline_);
	}
	if (failure.empty()) failure = compile(kFinishMain, "exposure finish", finish_shader_, finish_pipeline_);
	if (failure.empty()) failure = compile(kClearMain, "exposure clear", clear_shader_, clear_pipeline_);
	if (!failure.empty()) {
		std::lock_guard lock(mutex_);
		error_ = std::move(failure);
		return false;
	}
	Ref<RDSamplerState> linear_state;
	linear_state.instantiate();
	linear_state->set_min_filter(RenderingDevice::SAMPLER_FILTER_LINEAR);
	linear_state->set_mag_filter(RenderingDevice::SAMPLER_FILTER_LINEAR);
	linear_state->set_repeat_u(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
	linear_state->set_repeat_v(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
	linear_state->set_repeat_w(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
	linear_sampler_ = r_rd.sampler_create(linear_state);
	const std::array<float, 8> initial{ 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	state_buf_ = r_rd.storage_buffer_create(uint32_t(sizeof(initial)), bytes_of(initial));
	reduce_state_ = make_texture(r_rd, 1, 1, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
	for (uint32_t i = 0; i < 4; ++i) {
		ring_tex_[i] = make_texture(r_rd, 1, 1, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
	}
	reduce_tex_ = make_texture(
			r_rd, int(kReductionW), int(kReductionH), RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
	if (!state_buf_.is_valid() || !reduce_state_.is_valid() || !reduce_tex_.is_valid() ||
			!linear_sampler_.is_valid()) {
		return false;
	}
	for (int i = 0; i < 4; ++i) {
		if (!ring_tex_[i].is_valid()) {
			return false;
		}
	}
	ring_clear_pending_ = true;
	ring_index_ = 0;
	sets_valid_ = false;
	return true;
}

bool Bf3ExposureEffect::fit(RenderingDevice &r_rd, const Vector2i &p_size) {
	if (size_ == p_size && size_.x > 0 && bloom_tex_[0].is_valid()) {
		return true;
	}
	for (int i = 0; i < kBloomMaxLevels; ++i) {
		if (bloom_tex_[i].is_valid()) {
			r_rd.free_rid(bloom_tex_[i]);
			bloom_tex_[i] = RID();
		}
		if (bloom_scratch_[i].is_valid()) {
			r_rd.free_rid(bloom_scratch_[i]);
			bloom_scratch_[i] = RID();
		}
	}
	for (int i = 0; i < kBloomMaxLevels; ++i) {
		const std::array<int, 2> s = level_size(p_size.x, p_size.y, i);
		bloom_tex_[i] = make_texture(r_rd, s[0], s[1], RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
		bloom_scratch_[i] = make_texture(r_rd, s[0], s[1], RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT);
		if (!bloom_tex_[i].is_valid() || !bloom_scratch_[i].is_valid()) {
			return false;
		}
	}
	size_ = p_size;
	sets_valid_ = false;
	return true;
}

void Bf3ExposureEffect::release() {
	if (rd_ == nullptr) {
		return;
	}
	const std::vector<RID *> all{ &downsample_pipeline_, &quarter_pipeline_, &combine_pipeline_, &blur_pipeline_,
		&fused_pipeline_, &composite_pipeline_, &reduce_pass0_pipeline_, &reduce_box_pipeline_, &finish_pipeline_,
		&clear_pipeline_, &downsample_shader_, &quarter_shader_, &combine_shader_, &blur_shader_, &fused_shader_,
		&composite_shader_, &reduce_pass0_shader_, &reduce_box_shader_, &finish_shader_, &clear_shader_, &state_buf_,
		&reduce_state_, &linear_sampler_ };
	for (RID *r : all) {
		if (r->is_valid()) {
			rd_->free_rid(*r);
			*r = RID();
		}
	}
	for (int i = 0; i < 4; ++i) {
		if (ring_tex_[i].is_valid()) {
			rd_->free_rid(ring_tex_[i]);
			ring_tex_[i] = RID();
		}
	}
	if (reduce_tex_.is_valid()) {
		rd_->free_rid(reduce_tex_);
		reduce_tex_ = RID();
	}
	for (int i = 0; i < kBloomMaxLevels; ++i) {
		if (bloom_tex_[i].is_valid()) {
			rd_->free_rid(bloom_tex_[i]);
			bloom_tex_[i] = RID();
		}
		if (bloom_scratch_[i].is_valid()) {
			rd_->free_rid(bloom_scratch_[i]);
			bloom_scratch_[i] = RID();
		}
	}
	size_ = Vector2i();
	sets_valid_ = false;
	rd_ = nullptr;
}

void Bf3ExposureEffect::_render_callback(int32_t p_effect_callback_type, RenderData *p_render_data) {
	if (p_effect_callback_type != EFFECT_CALLBACK_TYPE_POST_TRANSPARENT || p_render_data == nullptr || failed_) {
		return;
	}
	render::LookExposure exposure;
	render::LookBloomPlan bloom;
	render::LookExposureMeterSource meter;
	bool metering = true;
	float fixed_exposure = 1.0f;
	bool reset_now = false;
	{
		std::lock_guard lock(mutex_);
		exposure = exposure_;
		bloom = bloom_;
		meter = meter_;
		metering = metering_enabled_;
		fixed_exposure = fixed_exposure_;
		reset_now = reset_pending_;
		reset_pending_ = false;
	}
	RenderingDevice *rd = RenderingServer::get_singleton()->get_rendering_device();
	Ref<RenderSceneBuffersRD> buffers = p_render_data->get_render_scene_buffers();
	if (rd == nullptr || buffers.is_null()) {
		return;
	}
	if (rd_ == nullptr && !create(*rd)) {
		failed_ = true;
		return;
	}
	const Vector2i size = buffers->get_internal_size();
	if (size.x <= 0 || size.y <= 0 || !fit(*rd, size)) {
		skip("no bloom texture of the internal size");
		return;
	}
	// STAND-IN: the steady-clock frame delta stands in for the writer adding frame dt to retail's per-view elapsed
	// accumulator, which was not found (notes R18-VE-bloom-exposure Not found). Settle: that writer read.
	const auto now = std::chrono::steady_clock::now();
	float dt = 0.0f;
	{
		std::lock_guard lock(mutex_);
		dt = last_frame_ ? std::chrono::duration<float>(now - *last_frame_).count() : 0.0f;
		last_frame_ = now;
	}
	const uint32_t groups_full_x = (uint32_t(size.x) + kGroupSide - 1) / kGroupSide;
	const uint32_t groups_full_y = (uint32_t(size.y) + kGroupSide - 1) / kGroupSide;
	const auto groups_for = [](int p_w, int p_h) {
		return std::array<uint32_t, 2>{ (uint32_t(p_w) + kGroupSide - 1) / kGroupSide,
			(uint32_t(p_h) + kGroupSide - 1) / kGroupSide };
	};
	const auto groups16_for = [](int p_w, int p_h) {
		return std::array<uint32_t, 2>{ (uint32_t(p_w) + 15u) / 16u, (uint32_t(p_h) + 15u) / 16u };
	};
	std::array<float, 4> clear_value{ 0.0f, 0.0f, 0.0f, 0.0f };
	Pass0Push pass0;
	pass0.log_mode = meter.log_mode ? 1.0f : 0.0f;
	BlurPush blur_push;
	const std::array<float, render::kBloomBlurTaps> gw = render::bloom_gaussian_weights();
	for (size_t i = 0; i < gw.size(); ++i) {
		blur_push.w[i] = gw[i];
	}
	blur_push.w[15] = 0.0f;
	CompositePush composite;
	for (size_t c = 0; c < 3; ++c) {
		composite.scale[c] = bloom.on ? bloom.composite_scale[c] : 0.0f;
	}
	composite.fixed_exposure = fixed_exposure;
	composite.use_state = metering ? 1.0f : 0.0f;
	FinishPush finish;
	finish.middle_gray = exposure.middle_gray;
	finish.min_exposure = exposure.min_exposure;
	finish.max_exposure = exposure.max_exposure;
	finish.adjust_time = exposure.adjust_time;
	finish.dt = dt;
	finish.reset = reset_now ? 1.0f : 0.0f;
	finish.force_exposure = exposure.force_exposure;
	finish.force_middle_gray = exposure.force_middle_gray;
	finish.clamp_enable = exposure.exposure_clamp_enable ? 1.0f : 0.0f;
	finish.direct_enable = exposure.direct_exposure_enable ? 1.0f : 0.0f;
	finish.log_mode = exposure.downsample_log_average_enable ? 1.0f : 0.0f;

	const auto push_bytes = [](const auto &p_value) {
		PackedByteArray bytes;
		bytes.resize(int64_t(sizeof(p_value)));
		std::memcpy(bytes.ptrw(), &p_value, sizeof(p_value));
		return bytes;
	};
	const PackedByteArray blur_h_bytes = push_bytes(blur_push);
	const PackedByteArray fused_add_bytes = push_bytes(blur_push);
	blur_push.dir_x = 0.0f;
	blur_push.dir_y = 1.0f;
	const PackedByteArray blur_v_bytes = push_bytes(blur_push);
	blur_push.dir_x = 0.0f;
	blur_push.dir_y = 0.0f;
	const PackedByteArray fused_noadd_bytes = push_bytes(blur_push);
	const PackedByteArray composite_bytes = push_bytes(composite);
	const PackedByteArray finish_bytes = push_bytes(finish);

	// WHY: the lazily cleared ring slots and intermediate bloom textures are written before they are read each frame.
	for (uint32_t view = 0; view < buffers->get_view_count() && view < 1; ++view) {
		const RID color = buffers->get_color_layer(view);
		if (!sets_valid_ || color != cached_color_) {
			build_uniform_sets(color);
		}
		const int64_t list = rd->compute_list_begin();
		const auto dispatch_push = [&](const RID &p_pipeline, const RID &p_set, uint32_t p_x, uint32_t p_y,
										 const PackedByteArray &p_push) {
			rd->compute_list_bind_compute_pipeline(list, p_pipeline);
			rd->compute_list_bind_uniform_set(list, p_set, 0);
			rd->compute_list_set_push_constant(list, p_push, uint32_t(p_push.size()));
			rd->compute_list_dispatch(list, p_x, p_y, 1);
			rd->compute_list_add_barrier(list);
		};
		// STAND-IN: a fresh ring's four slots are cleared to zero, so the first finishes read L = exp(0) = 1.0; retail's
		// initial ring contents were not found (notes R18-VE-bloom-exposure Not found). Settle: that allocation read.
		if (metering && ring_clear_pending_) {
			ClearPush clear;
			clear.width = 1;
			clear.height = 1;
			const PackedByteArray clear_bytes = push_bytes(clear);
			for (uint32_t i = 0; i < 4; ++i) {
				dispatch_push(clear_pipeline_, set_clear_[i], 1, 1, clear_bytes);
			}
			ring_clear_pending_ = false;
		}
		// STAND-IN: pass 0 reduces the full frame; retail's per-view metering-window fraction (clamped 0.02, a centred
		// square when below 1) is untraced (notes R18-VE-bloom-exposure P6, Not found). Settle: that fraction read.
		const auto run_reduction = [&](const RID &p_set0, float p_scale) {
			pass0.scale = p_scale;
			const PackedByteArray pass0_bytes = push_bytes(pass0);
			dispatch_push(reduce_pass0_pipeline_, p_set0, (kReductionW + kGroupSide - 1) / kGroupSide,
					(kReductionH + kGroupSide - 1) / kGroupSide, pass0_bytes);
			dispatch_push(reduce_box_pipeline_, set_reduce_box_, 1, 1, PackedByteArray());
		};
		if (metering && !meter.from_bloom) {
			run_reduction(set_red0_scene_, 1.0f);
		}
		int final_index = 0;
		RID final_bloom = bloom_tex_[0];
		if (bloom.on) {
			const int s = std::clamp(bloom.first_level, 0, kBloomMaxLevels - 1);
			const int levels = std::clamp(bloom.level_count, s + 1, kBloomMaxLevels);
			const bool fused = bloom.blur_on && bloom.blur_iterations == 1;
			if (bloom.pyramid) {
				const std::array<int, 2> first_size = level_size(size.x, size.y, s);
				PushWeight first_weight;
				for (int c = 0; c < 4; ++c) {
					first_weight.w[c] = bloom.first_weight;
				}
				const PackedByteArray first_bytes = push_bytes(first_weight);
				if (s == 1 && bloom.quarter_res) {
					const std::array<uint32_t, 2> g = groups_for(first_size[0], first_size[1]);
					dispatch_push(quarter_pipeline_, set_quarter_color_, g[0], g[1], first_bytes);
				} else {
					const std::array<uint32_t, 2> g = groups_for(first_size[0], first_size[1]);
					dispatch_push(downsample_pipeline_, s == 0 ? set_down_color_ : set_down_level_[s], g[0], g[1],
							first_bytes);
				}
				PushWeight unit;
				const PackedByteArray unit_bytes = push_bytes(unit);
				for (int k = s + 1; k < levels; ++k) {
					const std::array<int, 2> ks = level_size(size.x, size.y, k);
					const std::array<uint32_t, 2> g = groups_for(ks[0], ks[1]);
					dispatch_push(downsample_pipeline_, set_down_level_[k], g[0], g[1], unit_bytes);
				}
				for (int idx = levels - 1; idx >= s; --idx) {
					const std::array<int, 2> is = level_size(size.x, size.y, idx);
					const std::array<uint32_t, 2> g = groups_for(is[0], is[1]);
					if (fused) {
						const std::array<uint32_t, 2> g16 = groups16_for(is[0], is[1]);
						dispatch_push(fused_pipeline_, set_fused_[idx], g16[0], g16[1],
								idx < levels - 1 ? fused_add_bytes : fused_noadd_bytes);
						dispatch_push(blur_pipeline_, set_blur_v_[idx], g[0], g[1], blur_v_bytes);
					} else {
						if (idx < levels - 1) {
							dispatch_push(combine_pipeline_, set_combine_[idx], g[0], g[1], PackedByteArray());
						}
						if (bloom.blur_on) {
							for (int it = 0; it < bloom.blur_iterations; ++it) {
								dispatch_push(blur_pipeline_, set_blur_h_[idx], g[0], g[1], blur_h_bytes);
								dispatch_push(blur_pipeline_, set_blur_v_[idx], g[0], g[1], blur_v_bytes);
							}
						}
					}
				}
				final_index = std::clamp(bloom.final_level, s, levels - 1);
				final_bloom = bloom_tex_[final_index];
			} else {
				const std::array<int, 2> first_size = level_size(size.x, size.y, s);
				const std::array<uint32_t, 2> g = groups_for(first_size[0], first_size[1]);
				PushWeight unit;
				const PackedByteArray unit_bytes = push_bytes(unit);
				if (bloom.quarter_res) {
					dispatch_push(quarter_pipeline_, set_quarter_color_, g[0], g[1], unit_bytes);
				} else {
					dispatch_push(downsample_pipeline_, s == 0 ? set_down_color_ : set_down_level_[s], g[0], g[1],
							unit_bytes);
				}
				if (fused) {
					const std::array<uint32_t, 2> g16 = groups16_for(first_size[0], first_size[1]);
					dispatch_push(fused_pipeline_, set_fused_[s], g16[0], g16[1], fused_noadd_bytes);
					dispatch_push(blur_pipeline_, set_blur_v_[s], g[0], g[1], blur_v_bytes);
					final_index = s;
					final_bloom = bloom_tex_[s];
				} else {
					if (bloom.blur_on) {
						for (int it = 0; it < bloom.blur_iterations; ++it) {
							dispatch_push(blur_pipeline_, set_blur_h_[s], g[0], g[1], blur_h_bytes);
							dispatch_push(blur_pipeline_, set_blur_v_[s], g[0], g[1], blur_v_bytes);
						}
					}
					final_index = s;
					final_bloom = bloom_tex_[s];
				}
			}
		}
		if (metering) {
			if (meter.from_bloom) {
				const float scale = meter.log_mode ? meter.luminance_scale : 1.0f;
				run_reduction(set_red0_bloom_[final_index], scale);
			}
			dispatch_push(finish_pipeline_, set_finish_[ring_index_], 1, 1, finish_bytes);
			ring_index_ = (ring_index_ + 1) % render::kExposureRingSlots;
		}
		dispatch_push(composite_pipeline_, set_comp_[final_index], groups_full_x, groups_full_y, composite_bytes);
		rd->compute_list_end();
	}
}

}
