#include "ao_effect.h"

#include "godot_util.h"
#include "rd_compute.h"

#include "bf3/core/util/format.h"
#include "bf3/render/look_ao.h"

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

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bf3::godot_side {

using namespace godot;

namespace {

constexpr uint32_t kGroupSide = 8;
constexpr float kPiF = 3.14159265358979f;

const char *kAoHead = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(std430, set = 0, binding = 15) readonly buffer FrameBuf {
	mat4 inv_vp;
	mat4 prev_vp;
	mat4 cur_view;
	mat4 prev_view;
	vec4 p0;
	vec4 p1;
	vec4 p2;
	vec4 p3;
	vec4 p4;
	vec4 p5;
	vec4 p6;
	vec4 p7;
	vec4 p8;
} fb;
)";

// SOURCE: notes R18-VE-ao A2.4-A2.7 and their checkers: HBAO quality 1 (default) and quality 2 kernels, pixel-rounded
// steps, true elevations, tangent-plane pre-loop, 60-degree directions, AOZ pack, blur taps and temporal filter.
// STAND-IN: HBAO quality 0 arithmetic is not decoded (notes R18-VE-ao Not found); the quality 1 kernel runs instead.
// Settle: the retail quality-0 shader read.
const char *kHbaoMain = R"(
layout(set = 0, binding = 0) uniform sampler2D hw_depth;
layout(rg16f, set = 0, binding = 2) uniform restrict writeonly image2D aoz_out;
layout(std430, set = 0, binding = 3) readonly buffer RandBuf { vec4 texels[]; } rnd;
vec3 view_pos_from(ivec2 q, float z, ivec2 res) {
	vec2 ndc = vec2((float(q.x) + 0.5) / float(res.x) * 2.0 - 1.0, 1.0 - (float(q.y) + 0.5) / float(res.y) * 2.0);
	return vec3(ndc.x * z / fb.p1.x, ndc.y * z / fb.p1.y, z);
}
float depth_at(ivec2 q, ivec2 res, ivec2 full) {
	q = clamp(q, ivec2(0), res - 1);
	ivec2 fq = clamp(ivec2(vec2(q) * fb.p8.zw), ivec2(0), full - 1);
	float hw = texelFetch(hw_depth, fq, 0).r;
	return fb.p1.w / (hw + fb.p1.z);
}
float tangent_tan(vec3 xb, vec3 yb, float dx, float dy_down) {
	vec3 T = dx * xb - dy_down * yb;
	float l = length(T.xy);
	if (l <= 1e-20) {
		return fb.p2.z;
	}
	return -T.z / l + fb.p2.z;
}
float sin_from_tan(float t) {
	if (abs(t) > 1e20) {
		return sign(t);
	}
	return t * inversesqrt(1.0 + t * t);
}
float elev_tan(float center_z, float sample_z, float horiz) {
	if (horiz <= 1e-20) {
		return center_z >= sample_z ? 1e20 : -1e20;
	}
	return (center_z - sample_z) / horiz;
}
void main() {
	ivec2 res = ivec2(fb.p0.xy);
	ivec2 full = ivec2(fb.p0.zw);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= res.x || p.y >= res.y) {
		return;
	}
	float d = depth_at(p, res, full);
	if (!(d > 0.0)) {
		imageStore(aoz_out, p, vec4(1.0, max(d, 0.0), 0.0, 0.0));
		return;
	}
	float radius = fb.p2.x;
	float S = fb.p1.x * radius * 0.5 * float(res.x) / d;
	if (S < 1.0) {
		imageStore(aoz_out, p, vec4(1.0, d, 0.0, 0.0));
		return;
	}
	vec3 P = view_pos_from(p, d, res);
	ivec2 qr = clamp(p + ivec2(1, 0), ivec2(0), res - 1);
	ivec2 ql = clamp(p + ivec2(-1, 0), ivec2(0), res - 1);
	ivec2 qu = clamp(p + ivec2(0, -1), ivec2(0), res - 1);
	ivec2 qd = clamp(p + ivec2(0, 1), ivec2(0), res - 1);
	vec3 pr = view_pos_from(qr, depth_at(qr, res, full), res);
	vec3 pl = view_pos_from(ql, depth_at(ql, res, full), res);
	vec3 pu = view_pos_from(qu, depth_at(qu, res, full), res);
	vec3 pd = view_pos_from(qd, depth_at(qd, res, full), res);
	vec3 rdiff = pr - P;
	vec3 ldiff = P - pl;
	vec3 udiff = pu - P;
	vec3 ddiff = P - pd;
	vec3 xb = dot(rdiff, rdiff) < dot(ldiff, ldiff) ? rdiff : ldiff;
	vec3 yb = dot(udiff, udiff) < dot(ddiff, ddiff) ? udiff : ddiff;
	yb *= float(res.y) / float(res.x);
	float basis_len = sqrt(max(dot(xb, xb), dot(yb, yb)));
	float n = min(S, fb.p3.y);
	float step_px = S / (n + 1.0);
	float max_step_px = float(res.x) * fb.p3.x;
	float kk = max_step_px / step_px;
	int rw = max(int(fb.p3.w), 1);
	int mask = rw - 1;
	ivec2 ti = ivec2(p.x & mask, p.y & mask);
	vec4 rt = rnd.texels[ti.y * 64 + ti.x];
	vec2 base = rt.xy;
	float jitter = rt.z;
	if (kk < n) {
		n = max(floor(kk + jitter + 0.5), 1.0);
		step_px = max_step_px / n;
	}
	int quality = int(fb.p4.x);
	float R2 = radius * radius;
	float acc_total = 0.0;
	vec2 dir = base;
	for (int j = 0; j < 6; ++j) {
		float acc_dir = 0.0;
		if (quality >= 2) {
			vec2 uv0 = round(dir + jitter * step_px * dir);
			ivec2 q_first = clamp(p + ivec2(uv0), ivec2(0), res - 1);
			float horizon_tan = tangent_tan(xb, yb, float(q_first.x - p.x), float(q_first.y - p.y));
			int count = int(ceil(n - 1e-5));
			float prev_diff = 0.0;
			for (int s = 0; s < count; ++s) {
				vec2 off_f = dir * (1.0 + jitter * step_px + float(s) * step_px);
				ivec2 q = clamp(p + ivec2(round(off_f)), ivec2(0), res - 1);
				vec3 Q = view_pos_from(q, depth_at(q, res, full), res);
				vec3 Dv = Q - P;
				float d2 = dot(Dv, Dv);
				if (d2 >= R2) {
					continue;
				}
				float tanElev = elev_tan(P.z, Q.z, length(Q.xy - P.xy));
				if (!(horizon_tan < tanElev)) {
					continue;
				}
				float sinElev = sin_from_tan(tanElev);
				float sinTan = sin_from_tan(tangent_tan(xb, yb, float(q.x - p.x), float(q.y - p.y)));
				float diff = sinElev - sinTan;
				float w = 1.0 - fb.p2.y * d2 / R2;
				acc_dir += w * (diff - prev_diff);
				prev_diff = diff;
				horizon_tan = tanElev;
			}
		} else {
			vec2 rstep_f = round(dir * step_px);
			ivec2 rstep = ivec2(rstep_f);
			float horizon_tan = tangent_tan(xb, yb, float(rstep.x), float(rstep.y));
			ivec2 q0 = clamp(p + ivec2(round(dir + jitter * rstep_f)), ivec2(0), res - 1);
			vec3 Q0 = view_pos_from(q0, depth_at(q0, res, full), res);
			vec3 D0 = Q0 - P;
			float d20 = dot(D0, D0);
			if (d20 < R2) {
				float tanElev = elev_tan(P.z, Q0.z, length(Q0.xy - P.xy));
				if (horizon_tan < tanElev) {
					float sinElev = sin_from_tan(tanElev);
					float sinTan = sin_from_tan(tangent_tan(xb, yb, float(q0.x - p.x), float(q0.y - p.y)));
					float w = 1.0 - fb.p2.y * d20 / R2;
					acc_dir += w * (sinElev - sinTan);
					horizon_tan = tanElev;
				}
			}
			int max_c = int(floor(n - 1.0 + 1e-5));
			ivec2 base_off = q0 - p;
			for (int c = 1; c <= max_c; ++c) {
				ivec2 q = clamp(p + base_off + c * rstep, ivec2(0), res - 1);
				vec3 Q = view_pos_from(q, depth_at(q, res, full), res);
				vec3 Dv = Q - P;
				float d2 = dot(Dv, Dv);
				if (d2 >= R2) {
					continue;
				}
				float tanElev = elev_tan(P.z, Q.z, length(Q.xy - P.xy));
				if (!(horizon_tan < tanElev)) {
					continue;
				}
				float sinElev = sin_from_tan(tanElev);
				float sinPrev = sin_from_tan(horizon_tan);
				float w = 1.0 - fb.p2.y * d2 / R2;
				acc_dir += w * (sinElev - sinPrev);
				horizon_tan = tanElev;
			}
		}
		acc_total += acc_dir;
		dir = vec2(dir.x * 0.5 - dir.y * 0.8660254, dir.x * 0.8660254 + dir.y * 0.5);
	}
	float ao = 1.0 - fb.p2.w * acc_total / 6.0;
	imageStore(aoz_out, p, vec4(ao, d, basis_len, 0.0));
}
)";

const char *kPackMain = R"(
layout(set = 0, binding = 0) uniform sampler2D hw_depth;
layout(rg16f, set = 0, binding = 1) uniform restrict readonly image2D aoz_in;
layout(rg16f, set = 0, binding = 2) uniform restrict writeonly image2D aoz_out;
layout(rg16f, set = 0, binding = 3) uniform restrict writeonly image2D mask_out;
layout(set = 0, binding = 4) uniform sampler2D aoz_linear;
void main() {
	ivec2 target = ivec2(fb.p0.xy);
	ivec2 full = ivec2(fb.p0.zw);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= full.x || p.y >= full.y) {
		return;
	}
	float hw = texelFetch(hw_depth, p, 0).r;
	float d = fb.p1.w / (hw + fb.p1.z);
	float raw = texture(aoz_linear, (vec2(p) + 0.5) / vec2(full)).r;
	float packed = d * fb.p6.x * (4.0 - 3.0 * clamp(d - 2.0, 0.0, 1.0));
	imageStore(aoz_out, p, vec4(raw, packed, 0.0, 0.0));
	ivec2 mt = ivec2((p * target) / full);
	if (p == ivec2((mt * full) / target)) {
		bool all_low = true;
		for (int dy = -1; dy <= 1; ++dy) {
			for (int dx = -1; dx <= 1; ++dx) {
				ivec2 q = clamp(mt + ivec2(dx, dy), ivec2(0), target - 1);
				if (!(imageLoad(aoz_in, q).r < fb.p5.y)) {
					all_low = false;
				}
			}
		}
		imageStore(mask_out, mt, vec4(all_low ? 1.0 : 0.0, 0.0, 0.0, 0.0));
	}
}
)";

const char *kBlurTaps = R"(
const int kBlurMaxM[8] = int[8](0, 2, 3, 6, 7, 8, 11, 14);
)";

const char *kBlurHMain = R"(
layout(rg16f, set = 0, binding = 0) uniform restrict readonly image2D aoz_in;
layout(rg16f, set = 0, binding = 1) uniform restrict writeonly image2D aoz_out;
void main() {
	ivec2 full = ivec2(fb.p0.zw);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= full.x || p.y >= full.y) {
		return;
	}
	int h = clamp(int(fb.p6.y + 0.5), 0, 7);
	vec4 centre = imageLoad(aoz_in, p);
	float sum_ao = centre.r;
	float sum_w = 1.0;
	float centre_d = centre.g;
	float denom = float(2 * h + 1);
	denom = denom * denom;
	for (int m = 1; m <= h; ++m) {
		float k = 2.0 * float(m * m) / denom;
		for (int sgn = -1; sgn <= 1; sgn += 2) {
			ivec2 q = clamp(p + ivec2(sgn * m, 0), ivec2(0), full - 1);
			vec4 t = imageLoad(aoz_in, q);
			float dz = centre_d - t.g;
			float w = exp(-dz * dz - k);
			sum_ao += w * t.r;
			sum_w += w;
		}
	}
	for (int m = h + 1; m <= kBlurMaxM[h]; m += 2) {
		float k = 2.0 * float(m * m) / denom;
		for (int sgn = -1; sgn <= 1; sgn += 2) {
			ivec2 q1 = clamp(p + ivec2(sgn * m, 0), ivec2(0), full - 1);
			ivec2 q2 = clamp(p + ivec2(sgn * (m + 1), 0), ivec2(0), full - 1);
			vec4 t = 0.5 * (imageLoad(aoz_in, q1) + imageLoad(aoz_in, q2));
			float dz = centre_d - t.g;
			float w = exp(-dz * dz - k);
			sum_ao += w * t.r;
			sum_w += w;
		}
	}
	imageStore(aoz_out, p, vec4(sum_ao / sum_w, centre_d, 0.0, 0.0));
}
)";

const char *kBlurApplyMain = R"(
layout(rg16f, set = 0, binding = 0) uniform restrict readonly image2D aoz_in;
layout(rgba16f, set = 0, binding = 1) uniform restrict image2D color_image;
void main() {
	ivec2 full = ivec2(fb.p0.zw);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= full.x || p.y >= full.y) {
		return;
	}
	int h = clamp(int(fb.p6.y + 0.5), 0, 7);
	vec4 centre = imageLoad(aoz_in, p);
	float sum_ao = centre.r;
	float sum_w = 1.0;
	float centre_d = centre.g;
	float denom = float(2 * h + 1);
	denom = denom * denom;
	for (int m = 1; m <= h; ++m) {
		float k = 2.0 * float(m * m) / denom;
		for (int sgn = -1; sgn <= 1; sgn += 2) {
			ivec2 q = clamp(p + ivec2(0, sgn * m), ivec2(0), full - 1);
			vec4 t = imageLoad(aoz_in, q);
			float dz = centre_d - t.g;
			float w = exp(-dz * dz - k);
			sum_ao += w * t.r;
			sum_w += w;
		}
	}
	for (int m = h + 1; m <= kBlurMaxM[h]; m += 2) {
		float k = 2.0 * float(m * m) / denom;
		for (int sgn = -1; sgn <= 1; sgn += 2) {
			ivec2 q1 = clamp(p + ivec2(0, sgn * m), ivec2(0), full - 1);
			ivec2 q2 = clamp(p + ivec2(0, sgn * (m + 1)), ivec2(0), full - 1);
			vec4 t = 0.5 * (imageLoad(aoz_in, q1) + imageLoad(aoz_in, q2));
			float dz = centre_d - t.g;
			float w = exp(-dz * dz - k);
			sum_ao += w * t.r;
			sum_w += w;
		}
	}
	float ao = clamp(sum_ao / sum_w, 0.0, 1.0);
	ao = pow(ao, max(fb.p5.w, 1e-6));
	vec4 c = imageLoad(color_image, p);
	if (fb.p6.w > 0.5) {
		c.rgb *= ao;
	} else {
		c.rgb = vec3(ao);
	}
	imageStore(color_image, p, c);
}
)";

const char *kTemporalMain = R"(
layout(set = 0, binding = 0) uniform sampler2D hw_depth;
layout(rg16f, set = 0, binding = 1) uniform restrict readonly image2D aoz_in;
layout(rg16f, set = 0, binding = 2) uniform restrict readonly image2D mask_in;
layout(rg16f, set = 0, binding = 3) uniform restrict readonly image2D prev_aoz;
layout(rg16f, set = 0, binding = 4) uniform restrict readonly image2D prev_count;
layout(rgba16f, set = 0, binding = 5) uniform restrict image2D color_image;
layout(rg16f, set = 0, binding = 6) uniform restrict writeonly image2D new_aoz;
layout(rg16f, set = 0, binding = 7) uniform restrict writeonly image2D new_count;
layout(set = 0, binding = 8) uniform sampler2D aoz_linear;
void main() {
	ivec2 full = ivec2(fb.p0.zw);
	ivec2 target = ivec2(fb.p0.xy);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= full.x || p.y >= full.y) {
		return;
	}
	int h = clamp(int(fb.p6.y + 0.5), 0, 7);
	vec4 centre = imageLoad(aoz_in, p);
	float sum_ao = centre.r;
	float sum_w = 1.0;
	float centre_d = centre.g;
	float denom = float(2 * h + 1);
	denom = denom * denom;
	for (int m = 1; m <= h; ++m) {
		float k = 2.0 * float(m * m) / denom;
		for (int sgn = -1; sgn <= 1; sgn += 2) {
			ivec2 q = clamp(p + ivec2(0, sgn * m), ivec2(0), full - 1);
			vec4 t = imageLoad(aoz_in, q);
			float dz = centre_d - t.g;
			float w = exp(-dz * dz - k);
			sum_ao += w * t.r;
			sum_w += w;
		}
	}
	for (int m = h + 1; m <= kBlurMaxM[h]; m += 2) {
		float k = 2.0 * float(m * m) / denom;
		for (int sgn = -1; sgn <= 1; sgn += 2) {
			vec2 uv = (vec2(p) + 0.5 + vec2(0.0, float(sgn) * (float(m) + 0.5))) / vec2(full);
			vec4 t = texture(aoz_linear, uv);
			float dz = centre_d - t.g;
			float w = exp(-dz * dz - k);
			sum_ao += w * t.r;
			sum_w += w;
		}
	}
	float cur_ao = pow(clamp(sum_ao / sum_w, 0.0, 1.0), max(fb.p5.w, 1e-6));
	float hw = texelFetch(hw_depth, p, 0).r;
	float ndc_x = (float(p.x) + 0.5) / float(full.x) * 2.0 - 1.0;
	float ndc_y = fb.p8.y * (1.0 - 2.0 * (float(p.y) + 0.5) / float(full.y));
	vec4 world_h = fb.inv_vp * vec4(ndc_x, ndc_y, hw, 1.0);
	vec3 world = world_h.xyz / world_h.w;
	vec4 pc = fb.prev_vp * vec4(world, 1.0);
	float prev_u = pc.x / pc.w * 0.5 + 0.5;
	float prev_v = fb.p8.y > 0.5 ? 0.5 - pc.y / pc.w * 0.5 : 0.5 + pc.y / pc.w * 0.5;
	bool inside = pc.w > 0.0 && prev_u >= 0.0 && prev_u <= 1.0 && prev_v >= 0.0 && prev_v <= 1.0;
	float cur_view_depth = -(fb.cur_view * vec4(world, 1.0)).z;
	float prev_view_depth = -(fb.prev_view * vec4(world, 1.0)).z;
	ivec2 mask_p = clamp(ivec2(floor((vec2(p) + 0.5) * vec2(target) / vec2(full))), ivec2(0), target - 1);
	float mask_texel = imageLoad(mask_in, mask_p).r;
	float prev_ao = 0.0;
	float prev_depth = 0.0;
	float prev_count_texel = 0.0;
	if (inside) {
		ivec2 pq = clamp(ivec2(floor(vec2(prev_u, prev_v) * vec2(full))), ivec2(0), full - 1);
		vec4 pa = imageLoad(prev_aoz, pq);
		prev_ao = pa.r;
		prev_depth = pa.g;
		prev_count_texel = imageLoad(prev_count, pq).r;
	}
	float err = prev_depth != 0.0 ? 1.0 - prev_view_depth / prev_depth : 1e9;
	bool accepted = inside && mask_texel == 0.0 && abs(err) < fb.p5.x;
	float out_ao = cur_ao;
	float out_count = 0.0;
	if (accepted) {
		float c = floor(prev_count_texel * 255.0 + 0.5);
		out_ao = (c * prev_ao + cur_ao) / (c + 1.0);
		out_count = min(c + 1.0, fb.p5.z);
	}
	vec4 ccol = imageLoad(color_image, p);
	if (fb.p6.w > 0.5) {
		ccol.rgb *= out_ao;
	} else {
		ccol.rgb = vec3(out_ao);
	}
	imageStore(color_image, p, ccol);
	imageStore(new_aoz, p, vec4(out_ao, cur_view_depth, 0.0, 0.0));
	imageStore(new_count, p, vec4(out_count / 255.0, 0.0, 0.0, 0.0));
}
)";

// SOURCE: notes R18-VE-ao A3.2/A3.3 and its checker: SSAO two passes, fixed offsets, crossed nested-lerp pair,
// AO = sat(0.5 + min(acc0, acc1) / 6), 4-tap half-res minimum apply 1 + fade (sat(m^3) - 1) multiplied into scene.
const char *kSsaoMain = R"(
layout(set = 0, binding = 0) uniform sampler2D hw_depth;
layout(rg16f, set = 0, binding = 1) uniform restrict writeonly image2D ssao_out;
layout(std430, set = 0, binding = 2) readonly buffer SsaoRand { vec4 v[16]; } sr;
float sat1(float x) {
	return clamp(x, 0.0, 1.0);
}
void main() {
	ivec2 full = ivec2(fb.p0.zw);
	ivec2 half_sz = ivec2((full.x + 1) / 2, (full.y + 1) / 2);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= half_sz.x || p.y >= half_sz.y) {
		return;
	}
	ivec2 centre = clamp(ivec2((p.x * full.x) / half_sz.x, (p.y * full.y) / half_sz.y), ivec2(0), full - 1);
	float d_raw = texelFetch(hw_depth, centre, 0).r;
	float D = sat1(d_raw);
	if (!(D > 0.0)) {
		imageStore(ssao_out, p, vec4(1.0, 0.0, 0.0, 0.0));
		return;
	}
	ivec2 ti = ivec2(p.x & 3, p.y & 3);
	vec4 rv = sr.v[ti.y * 4 + ti.x];
	float acc[2];
	float max_dists[2];
	max_dists[0] = D * fb.p7.x;
	max_dists[1] = D * fb.p7.y;
	for (int pass = 0; pass < 2; ++pass) {
		float slot = pass == 0 ? fb.p7.z : fb.p7.w;
		float rad = d_raw != 0.0 ? min(D * slot / d_raw, 1.5) : 0.0;
		float acc_pass = 0.0;
		for (int k = 0; k < 3; ++k) {
			vec2 koff = k == 0 ? vec2(0.0, 0.0390625) : (k == 1 ? vec2(0.05, 0.0296875) : vec2(0.015625, -0.0078125));
			float ox = rad * float(full.y) * (rv.y * koff.x + rv.x * koff.y);
			float oy = rad * float(full.y) * (-rv.x * koff.x + rv.y * koff.y);
			ivec2 off = ivec2(round(vec2(ox, oy)));
			ivec2 qp = clamp(centre + off, ivec2(0), full - 1);
			ivec2 qm = clamp(centre - off, ivec2(0), full - 1);
			float dp = texelFetch(hw_depth, qp, 0).r - d_raw;
			float dm = texelFetch(hw_depth, qm, 0).r - d_raw;
			float md = max_dists[pass];
			float sp = sat1(25.0 * dp + 0.5);
			float sm = sat1(25.0 * dm + 0.5);
			float tp = md > 0.0 ? sat1((dp + md) / md) : (dp > 0.0 ? 1.0 : 0.0);
			float tm = md > 0.0 ? sat1((dm + md) / md) : (dm > 0.0 ? 1.0 : 0.0);
			float up = 0.5 + tp * (0.5 - sp);
			float um = 0.5 + tm * (0.5 - sm);
			float outp = sat1(um + tp * (sp - um));
			float outm = sat1(up + tm * (sm - up));
			acc_pass += outp + outm;
		}
		acc[pass] = acc_pass;
	}
	float ao = sat1(0.5 + min(acc[0], acc[1]) / 6.0);
	imageStore(ssao_out, p, vec4(ao, 0.0, 0.0, 0.0));
}
)";

const char *kSsaoApplyMain = R"(
layout(rg16f, set = 0, binding = 0) uniform restrict readonly image2D ssao_in;
layout(rgba16f, set = 0, binding = 1) uniform restrict image2D color_image;
float sat1(float x) {
	return clamp(x, 0.0, 1.0);
}
void main() {
	ivec2 full = ivec2(fb.p0.zw);
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (p.x >= full.x || p.y >= full.y) {
		return;
	}
	ivec2 half_sz = ivec2((full.x + 1) / 2, (full.y + 1) / 2);
	ivec2 lo = ivec2(int(floor((float(p.x) - 1.0) * 0.5)), int(floor((float(p.y) - 1.0) * 0.5)));
	ivec2 hi = ivec2(int(floor((float(p.x) + 1.0) * 0.5)), int(floor((float(p.y) + 1.0) * 0.5)));
	ivec2 qa = clamp(ivec2(hi.x, hi.y), ivec2(0), half_sz - 1);
	ivec2 qb = clamp(ivec2(hi.x, lo.y), ivec2(0), half_sz - 1);
	ivec2 qc = clamp(ivec2(lo.x, hi.y), ivec2(0), half_sz - 1);
	ivec2 qd = clamp(ivec2(lo.x, lo.y), ivec2(0), half_sz - 1);
	float a = imageLoad(ssao_in, qa).r;
	float b = imageLoad(ssao_in, qb).r;
	float c = imageLoad(ssao_in, qc).r;
	float d = imageLoad(ssao_in, qd).r;
	float m = min(min(a, b), min(c, d));
	float outv = 1.0 + fb.p8.x * (sat1(m * m * m) - 1.0);
	vec4 col = imageLoad(color_image, p);
	if (fb.p6.w > 0.5) {
		col.rgb *= outv;
	} else {
		col.rgb = vec3(outv);
	}
	imageStore(color_image, p, col);
}
)";

const char *kClearMain = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rg16f, set = 0, binding = 0) uniform restrict writeonly image2D target_image;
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

struct AoFrameData {
	float inv_vp[16];
	float prev_vp[16];
	float cur_view[16];
	float prev_view[16];
	float p0[4];
	float p1[4];
	float p2[4];
	float p3[4];
	float p4[4];
	float p5[4];
	float p6[4];
	float p7[4];
	float p8[4];
};
static_assert(sizeof(AoFrameData) == 4 * 64 + 9 * 16);

struct ClearParams {
	int32_t width = 0;
	int32_t height = 0;
	float unused0 = 0.0f;
	float unused1 = 0.0f;
	float v[4] = {};
};
static_assert(sizeof(ClearParams) == 32);

void write_mat4(float *r_out, const Projection &p_matrix) {
	for (int c = 0; c < 4; ++c) {
		for (int r = 0; r < 4; ++r) {
			r_out[c * 4 + r] = float(p_matrix.columns[c][r]);
		}
	}
}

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

}

Bf3AoEffect::Bf3AoEffect() {
	// SOURCE: notes R17-VE-bloom-ao A4 and R18-VE-ao A1.4 and their checkers: AO multiplies the scene after the
	// deferred light pass and before the sky; Godot has no later callback, so the multiply is mapped to post-opaque.
	// INFERRED: Godot's post-opaque callback stands for BF3's post-light pre-sky point. Settle: a renderer hook after
	// Godot's opaque lighting and before sky and transparents.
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

RID Bf3AoEffect::make_texture(RenderingDevice &r_rd, int p_width, int p_height, RenderingDevice::DataFormat p_format) {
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

bool Bf3AoEffect::create(RenderingDevice &r_rd) {
	rd_ = &r_rd;
	const std::string head(kAoHead);
	const std::string blur_taps(kBlurTaps);
	const auto compile = [&](const std::string &p_code, const char *p_name, RID &r_shader, RID &r_pipeline) {
		return rd_compute_pipeline(r_rd, p_code, p_name, r_shader, r_pipeline);
	};
	std::string failure;
	if (failure.empty()) failure = compile(head + kHbaoMain, "ao hbao", hbao_shader_, hbao_pipeline_);
	if (failure.empty()) failure = compile(head + kPackMain, "ao pack", pack_shader_, pack_pipeline_);
	if (failure.empty()) {
		failure = compile(head + blur_taps + kBlurHMain, "ao blur h", blur_h_shader_, blur_h_pipeline_);
	}
	if (failure.empty()) {
		failure = compile(head + blur_taps + kBlurApplyMain, "ao blur apply", blur_apply_shader_, blur_apply_pipeline_);
	}
	if (failure.empty()) {
		failure = compile(head + blur_taps + kTemporalMain, "ao temporal", temporal_shader_, temporal_pipeline_);
	}
	if (failure.empty()) failure = compile(head + kSsaoMain, "ao ssao", ssao_shader_, ssao_pipeline_);
	if (failure.empty()) failure = compile(head + kSsaoApplyMain, "ao ssao apply", ssao_apply_shader_, ssao_apply_pipeline_);
	if (failure.empty()) failure = compile(kClearMain, "ao clear", clear_shader_, clear_pipeline_);
	if (!failure.empty()) {
		std::lock_guard lock(mutex_);
		error_ = std::move(failure);
		return false;
	}
	Ref<RDSamplerState> state;
	state.instantiate();
	state->set_min_filter(RenderingDevice::SAMPLER_FILTER_NEAREST);
	state->set_mag_filter(RenderingDevice::SAMPLER_FILTER_NEAREST);
	state->set_repeat_u(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
	state->set_repeat_v(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
	state->set_repeat_w(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
	sampler_ = r_rd.sampler_create(state);
	Ref<RDSamplerState> linear_state;
	linear_state.instantiate();
	linear_state->set_min_filter(RenderingDevice::SAMPLER_FILTER_LINEAR);
	linear_state->set_mag_filter(RenderingDevice::SAMPLER_FILTER_LINEAR);
	linear_state->set_repeat_u(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
	linear_state->set_repeat_v(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
	linear_state->set_repeat_w(RenderingDevice::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE);
	linear_sampler_ = r_rd.sampler_create(linear_state);
	frame_buf_ = r_rd.storage_buffer_create(sizeof(AoFrameData), bytes_of(AoFrameData{}));
	std::vector<render::HbaoRandomTexel> texels = render::hbao_random_texture(6.0f);
	std::vector<float> random_values(size_t(render::kHbaoRandomTextureSize) * size_t(render::kHbaoRandomTextureSize) * 4, 0.0f);
	for (size_t i = 0; i < texels.size() && i < size_t(render::kHbaoRandomTextureSize * render::kHbaoRandomTextureSize); ++i) {
		random_values[i * 4 + 0] = render::hbao_texel_to_unit(texels[i].x);
		random_values[i * 4 + 1] = render::hbao_texel_to_unit(texels[i].y);
		random_values[i * 4 + 2] = render::hbao_texel_to_unit(texels[i].z);
		random_values[i * 4 + 3] = 0.0f;
	}
	PackedByteArray random_bytes;
	random_bytes.resize(int64_t(random_values.size() * sizeof(float)));
	std::memcpy(random_bytes.ptrw(), random_values.data(), random_values.size() * sizeof(float));
	random_buf_ = r_rd.storage_buffer_create(uint32_t(random_bytes.size()), random_bytes);
	const std::array<std::array<uint8_t, 4>, 16> ssao_table = render::ssao_random_texture();
	std::array<float, 16 * 4> ssao_values{};
	for (size_t i = 0; i < 16; ++i) {
		const std::array<float, 2> v = render::ssao_random_vector(ssao_table[i]);
		ssao_values[i * 4 + 0] = v[0];
		ssao_values[i * 4 + 1] = v[1];
	}
	ssao_random_buf_ = r_rd.storage_buffer_create(uint32_t(ssao_values.size() * sizeof(float)),
			bytes_of(ssao_values));
	return sampler_.is_valid() && linear_sampler_.is_valid() && frame_buf_.is_valid() && random_buf_.is_valid() &&
			ssao_random_buf_.is_valid();
}

bool Bf3AoEffect::fit(RenderingDevice &r_rd, const Vector2i &p_size, bool p_half_res) {
	if (size_ == p_size && target_half_res_ == p_half_res && size_.x > 0 && hist_aoz_[0].is_valid()) {
		return true;
	}
	const std::vector<RID *> old{ &aoz_main_, &mask_, &aoz_full_, &aoz_full2_, &ssao_tex_,
		&hist_aoz_[0], &hist_aoz_[1], &hist_count_[0], &hist_count_[1] };
	for (RID *r : old) {
		if (r->is_valid()) {
			r_rd.free_rid(*r);
			*r = RID();
		}
	}
	const Vector2i target = p_half_res ? Vector2i((p_size.x + 1) / 2, (p_size.y + 1) / 2) : p_size;
	const Vector2i ssao_size((p_size.x + 1) / 2, (p_size.y + 1) / 2);
	aoz_main_ = make_texture(r_rd, target.x, target.y, RenderingDevice::DATA_FORMAT_R16G16_SFLOAT);
	mask_ = make_texture(r_rd, target.x, target.y, RenderingDevice::DATA_FORMAT_R16G16_SFLOAT);
	aoz_full_ = make_texture(r_rd, p_size.x, p_size.y, RenderingDevice::DATA_FORMAT_R16G16_SFLOAT);
	aoz_full2_ = make_texture(r_rd, p_size.x, p_size.y, RenderingDevice::DATA_FORMAT_R16G16_SFLOAT);
	ssao_tex_ = make_texture(r_rd, ssao_size.x, ssao_size.y, RenderingDevice::DATA_FORMAT_R16G16_SFLOAT);
	for (int i = 0; i < 2; ++i) {
		hist_aoz_[i] = make_texture(r_rd, p_size.x, p_size.y, RenderingDevice::DATA_FORMAT_R16G16_SFLOAT);
		hist_count_[i] = make_texture(r_rd, p_size.x, p_size.y, RenderingDevice::DATA_FORMAT_R16G16_SFLOAT);
	}
	size_ = p_size;
	target_ = target;
	target_half_res_ = p_half_res;
	sets_valid_ = false;
	hist_used_[0] = hist_used_[1] = false;
	hist_read_ = 0;
	has_prev_camera_ = false;
	const std::vector<RID> created{ aoz_main_, mask_, aoz_full_, aoz_full2_, ssao_tex_, hist_aoz_[0],
		hist_aoz_[1], hist_count_[0], hist_count_[1] };
	for (const RID &r : created) {
		if (!r.is_valid()) {
			return false;
		}
	}
	return true;
}

void Bf3AoEffect::release() {
	if (rd_ == nullptr) {
		return;
	}
	const std::vector<RID *> all{ &hbao_pipeline_, &pack_pipeline_, &blur_h_pipeline_, &blur_apply_pipeline_,
		&temporal_pipeline_, &ssao_pipeline_, &ssao_apply_pipeline_, &clear_pipeline_, &hbao_shader_, &pack_shader_,
		&blur_h_shader_, &blur_apply_shader_, &temporal_shader_, &ssao_shader_, &ssao_apply_shader_, &clear_shader_,
		&sampler_, &linear_sampler_, &frame_buf_, &random_buf_, &ssao_random_buf_, &aoz_main_, &mask_, &aoz_full_, &aoz_full2_,
		&ssao_tex_, &hist_aoz_[0], &hist_aoz_[1], &hist_count_[0], &hist_count_[1] };
	for (RID *r : all) {
		if (r->is_valid()) {
			rd_->free_rid(*r);
			*r = RID();
		}
	}
	size_ = Vector2i();
	sets_valid_ = false;
	frame_bytes_ = PackedByteArray();
	rd_ = nullptr;
}

void Bf3AoEffect::build_uniform_sets(const RID &p_depth, const RID &p_color) {
	const Ref<RDUniform> fb_u = u_storage(15, frame_buf_);
	set_hbao_ = cached_set(hbao_shader_, { u_sampler(0, sampler_, p_depth), u_image(2, aoz_main_),
		u_storage(3, random_buf_), fb_u });
	set_pack_ = cached_set(pack_shader_, { u_sampler(0, sampler_, p_depth), u_image(1, aoz_main_),
		u_image(2, aoz_full_), u_image(3, mask_), u_sampler(4, linear_sampler_, aoz_main_), fb_u });
	set_blur_h_ = cached_set(blur_h_shader_, { u_image(0, aoz_full_), u_image(1, aoz_full2_), fb_u });
	set_blur_apply_ = cached_set(blur_apply_shader_, { u_image(0, aoz_full2_), u_image(1, p_color), fb_u });
	set_ssao_ = cached_set(ssao_shader_, { u_sampler(0, sampler_, p_depth), u_image(1, ssao_tex_),
		u_storage(2, ssao_random_buf_), fb_u });
	set_ssao_apply_ = cached_set(ssao_apply_shader_, { u_image(0, ssao_tex_), u_image(1, p_color), fb_u });
	for (int slot = 0; slot < 2; ++slot) {
		const int other = 1 - slot;
		set_temporal_[slot] = cached_set(temporal_shader_, { u_sampler(0, sampler_, p_depth),
			u_image(1, aoz_full2_), u_image(2, mask_), u_image(3, hist_aoz_[slot]),
			u_image(4, hist_count_[slot]), u_image(5, p_color), u_image(6, hist_aoz_[other]),
			u_image(7, hist_count_[other]), u_sampler(8, linear_sampler_, aoz_full2_), fb_u });
		set_clear_aoz_[slot] = cached_set(clear_shader_, { u_image(0, hist_aoz_[slot]) });
		set_clear_count_[slot] = cached_set(clear_shader_, { u_image(0, hist_count_[slot]) });
	}
	cached_depth_ = p_depth;
	cached_color_ = p_color;
	sets_valid_ = true;
}

void Bf3AoEffect::bind_frame(const render::LookAo &p_ao, const Vector2i &p_target, const Vector2i &p_full,
		const Projection &p_current_projection, const float *p_inv_vp, const float *p_prev_vp,
		const float *p_cur_view, const float *p_prev_view) {
	AoFrameData data{};
	std::memcpy(data.inv_vp, p_inv_vp, sizeof(data.inv_vp));
	std::memcpy(data.prev_vp, p_prev_vp, sizeof(data.prev_vp));
	std::memcpy(data.cur_view, p_cur_view, sizeof(data.cur_view));
	std::memcpy(data.prev_view, p_prev_view, sizeof(data.prev_view));
	data.p0[0] = float(p_target.x);
	data.p0[1] = float(p_target.y);
	data.p0[2] = float(p_full.x);
	data.p0[3] = float(p_full.y);
	const float focal_x = std::max(std::fabs(float(p_current_projection.columns[0][0])), 1e-6f);
	const float focal_y = std::max(std::fabs(float(p_current_projection.columns[1][1])), 1e-6f);
	data.p1[0] = focal_x;
	data.p1[1] = focal_y;
	data.p1[2] = float(p_current_projection.columns[2][2]);
	data.p1[3] = float(p_current_projection.columns[3][2]);
	data.p2[0] = p_ao.radius;
	data.p2[1] = p_ao.attenuation;
	data.p2[2] = render::hbao_tan_bias(p_ao.angle_bias);
	data.p2[3] = render::hbao_contrast_factor(p_ao.contrast, p_ao.angle_bias);
	data.p3[0] = p_ao.footprint;
	data.p3[1] = p_ao.step_count;
	data.p3[2] = p_ao.dir_count;
	data.p3[3] = float(std::max(p_ao.random_width, 1u));
	data.p4[0] = float(p_ao.quality);
	data.p4[1] = 0.0f;
	data.p4[2] = p_ao.temporal ? 1.0f : 0.0f;
	data.p4[3] = p_ao.bilateral_blur ? 1.0f : 0.0f;
	data.p5[0] = p_ao.temporal_threshold;
	data.p5[1] = p_ao.temporal_threshold2;
	data.p5[2] = float(std::max(p_ao.temporal_max_frames, 1));
	data.p5[3] = p_ao.power;
	data.p6[0] = p_ao.blur_sharpness;
	int blur_h = p_ao.bilateral_blur ? p_ao.blur_radius / 2 : 0;
	blur_h = std::clamp(blur_h, 0, 7);
	data.p6[1] = float(blur_h);
	data.p6[2] = float(p_ao.temporal_debug_mode);
	data.p6[3] = p_ao.multiply_scene ? 1.0f : 0.0f;
	data.p7[0] = std::min(p_ao.ssao_max_distance_inner, 1.0f);
	data.p7[1] = std::min(p_ao.ssao_max_distance_outer, 1.0f);
	const std::array<float, 2> radius_slots = render::ssao_radius_slots(p_ao.ssao_radius);
	data.p7[2] = radius_slots[0];
	data.p7[3] = radius_slots[1];
	data.p8[0] = p_ao.ssao_fade;
	data.p8[1] = 0.0f;
	data.p8[2] = float(p_full.x) / float(std::max(p_target.x, 1));
	data.p8[3] = float(p_full.y) / float(std::max(p_target.y, 1));
	const float y_sign = float(p_current_projection.columns[1][1]) >= 0.0f ? 1.0f : -1.0f;
	data.p8[1] = y_sign;
	if (frame_bytes_.size() == int64_t(sizeof(AoFrameData))) {
		std::memcpy(frame_bytes_.ptrw(), &data, sizeof(AoFrameData));
	} else {
		frame_bytes_ = bytes_of(data);
	}
	rd_->buffer_update(frame_buf_, 0, uint32_t(sizeof(AoFrameData)), frame_bytes_);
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
	if (size.x <= 0 || size.y <= 0 || !fit(*rd, size, ao.half_res)) {
		skip("no AO texture of the internal size");
		return;
	}
	const Projection projection = scene->get_cam_projection();
	if (!(float(projection.columns[3][2]) > 0.0f && float(projection.columns[0][0]) != 0.0f &&
				float(projection.columns[1][1]) != 0.0f)) {
		skip(core::fmt("projection depth terms %g %g, scale %g %g", double(projection.columns[2][2]),
				double(projection.columns[3][2]), double(projection.columns[0][0]),
				double(projection.columns[1][1])));
		return;
	}
	const Transform3D cam = scene->get_cam_transform();
	const Projection view_matrix(cam.affine_inverse());
	const Projection vp = projection * view_matrix;
	const Projection inv_vp = vp.inverse();
	float inv_vp_data[16];
	float cur_view_data[16];
	write_mat4(inv_vp_data, inv_vp);
	write_mat4(cur_view_data, view_matrix);
	if (!has_prev_camera_) {
		write_mat4(prev_vp_, vp);
		write_mat4(prev_view_, view_matrix);
		has_prev_camera_ = true;
	}
	bind_frame(ao, target_, size, projection, inv_vp_data, prev_vp_, cur_view_data, prev_view_);
	const uint32_t groups_target_x = (uint32_t(target_.x) + kGroupSide - 1) / kGroupSide;
	const uint32_t groups_target_y = (uint32_t(target_.y) + kGroupSide - 1) / kGroupSide;
	const uint32_t groups_full_x = (uint32_t(size.x) + kGroupSide - 1) / kGroupSide;
	const uint32_t groups_full_y = (uint32_t(size.y) + kGroupSide - 1) / kGroupSide;
	const Vector2i ssao_size((size.x + 1) / 2, (size.y + 1) / 2);
	const uint32_t groups_ssao_x = (uint32_t(ssao_size.x) + kGroupSide - 1) / kGroupSide;
	const uint32_t groups_ssao_y = (uint32_t(ssao_size.y) + kGroupSide - 1) / kGroupSide;
	for (uint32_t view = 0; view < buffers->get_view_count() && view < 1; ++view) {
		const RID depth = buffers->get_depth_layer(view);
		const RID color = buffers->get_color_layer(view);
		if (!sets_valid_ || depth != cached_depth_ || color != cached_color_) {
			build_uniform_sets(depth, color);
		}
		const int64_t list = rd->compute_list_begin();
		const PackedByteArray no_push;
		const auto dispatch = [&](const RID &p_pipeline, const RID &p_set, uint32_t p_x, uint32_t p_y) {
			rd->compute_list_bind_compute_pipeline(list, p_pipeline);
			rd->compute_list_bind_uniform_set(list, p_set, 0);
			rd->compute_list_set_push_constant(list, no_push, 0);
			rd->compute_list_dispatch(list, p_x, p_y, 1);
			rd->compute_list_add_barrier(list);
		};
		if (ao.hbao) {
			dispatch(hbao_pipeline_, set_hbao_, groups_target_x, groups_target_y);
			if (ao.temporal) {
				dispatch(pack_pipeline_, set_pack_, groups_full_x, groups_full_y);
				dispatch(blur_h_pipeline_, set_blur_h_, groups_full_x, groups_full_y);
				const int read_slot = hist_read_;
				const int write_slot = 1 - read_slot;
				if (!hist_used_[read_slot]) {
					ClearParams clear;
					clear.width = size.x;
					clear.height = size.y;
					clear.v[0] = 1.0f;
					const PackedByteArray clear_aoz = bytes_of(clear);
					rd->compute_list_bind_compute_pipeline(list, clear_pipeline_);
					rd->compute_list_bind_uniform_set(list, set_clear_aoz_[read_slot], 0);
					rd->compute_list_set_push_constant(list, clear_aoz, uint32_t(clear_aoz.size()));
					rd->compute_list_dispatch(list, groups_full_x, groups_full_y, 1);
					rd->compute_list_add_barrier(list);
					clear.v[0] = 0.0f;
					const PackedByteArray clear_count = bytes_of(clear);
					rd->compute_list_bind_compute_pipeline(list, clear_pipeline_);
					rd->compute_list_bind_uniform_set(list, set_clear_count_[read_slot], 0);
					rd->compute_list_set_push_constant(list, clear_count, uint32_t(clear_count.size()));
					rd->compute_list_dispatch(list, groups_full_x, groups_full_y, 1);
					rd->compute_list_add_barrier(list);
					hist_used_[read_slot] = true;
				}
				dispatch(temporal_pipeline_, set_temporal_[read_slot], groups_full_x, groups_full_y);
				hist_used_[write_slot] = true;
				hist_read_ = write_slot;
			} else {
				dispatch(pack_pipeline_, set_pack_, groups_full_x, groups_full_y);
				dispatch(blur_h_pipeline_, set_blur_h_, groups_full_x, groups_full_y);
				dispatch(blur_apply_pipeline_, set_blur_apply_, groups_full_x, groups_full_y);
			}
		} else if (ao.ssao_compute) {
			// STAND-IN: the 4-tap-min apply reads the raw compute target and omits retail's two post-compute 1D
			// blur/dilate draws (mode-4 weights undecoded; R18-VE-ao A3.2, Not found), a blocker. Settle: those read.
			dispatch(ssao_pipeline_, set_ssao_, groups_ssao_x, groups_ssao_y);
			dispatch(ssao_apply_pipeline_, set_ssao_apply_, groups_full_x, groups_full_y);
		}
		rd->compute_list_end();
	}
	write_mat4(prev_vp_, vp);
	write_mat4(prev_view_, view_matrix);
	frames_.fetch_add(1, std::memory_order_relaxed);
}

}
