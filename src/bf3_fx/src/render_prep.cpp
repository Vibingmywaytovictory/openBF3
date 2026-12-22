#include "bf3/fx/render_prep.h"

#include "bf3/core/math.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace bf3::fx {

namespace {

inline Vec3 sub(const Vec3 &a, const Vec3 &b) {
	return Vec3{ a.x - b.x, a.y - b.y, a.z - b.z };
}
inline float dot(const Vec3 &a, const Vec3 &b) {
	return a.x * b.x + a.y * b.y + a.z * b.z;
}
inline Vec3 scale(const Vec3 &a, float s) {
	return Vec3{ a.x * s, a.y * s, a.z * s };
}
inline Vec3 add(const Vec3 &a, const Vec3 &b) {
	return Vec3{ a.x + b.x, a.y + b.y, a.z + b.z };
}
inline Vec3 cross(const Vec3 &a, const Vec3 &b) {
	return Vec3{ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
inline float length(const Vec3 &a) {
	return std::sqrt(dot(a, a));
}
inline Vec3 normalized(const Vec3 &a, const Vec3 &p_fallback) {
	const float l2 = dot(a, a);
	if (!(l2 > 1e-20f) || !std::isfinite(l2)) {
		return p_fallback;
	}
	return scale(a, 1.0f / std::sqrt(l2));
}

inline void put_transform(float *r_t, const Vec3 &x, const Vec3 &y, const Vec3 &z, const Vec3 &o) {
	r_t[0] = x.x;
	r_t[1] = y.x;
	r_t[2] = z.x;
	r_t[3] = o.x;
	r_t[4] = x.y;
	r_t[5] = y.y;
	r_t[6] = z.y;
	r_t[7] = o.y;
	r_t[8] = x.z;
	r_t[9] = y.z;
	r_t[10] = z.z;
	r_t[11] = o.z;
}

struct Resolved {
	std::string texture;
	std::string normal_map;
	const AtlasEntry *base = nullptr;
	const AtlasEntry *normal = nullptr;
	bool fallback = false;
	bool untextured = false;
};

constexpr size_t kMaxResolved = 1u << 16;

struct OutputRef {
	uint32_t output = 0;
	float depth = 0;
};

}

Vec4 fx_clip_scale_at(std::span<const int16_t> p_lookup, float p_age) {
	Vec4 c{ 1.0f, 1.0f, 1.0f, 1.0f };
	if (p_lookup.size() < ptrdiff_t(kFxClipLookupInts)) {
		return c;
	}
	const float age = std::isfinite(p_age) ? p_age : 0.0f;
	const float clamped = std::clamp(age, 0.0f, kFxClipAgeMax);
	const float u = 32.0f * clamped;
	const uint32_t i = std::min(uint32_t(std::floor(u)), kFxClipSamples - 2);
	const float f = u - float(i);
	const auto sample = [&](uint32_t p_s, uint32_t p_k) { return float(p_lookup[size_t(p_s) * 4 + p_k]); };
	c.x = ((1.0f - f) * sample(i, 0) + f * sample(i + 1, 0)) / kFxClipDivisor;
	c.y = ((1.0f - f) * sample(i, 1) + f * sample(i + 1, 1)) / kFxClipDivisor;
	c.z = ((1.0f - f) * sample(i, 2) + f * sample(i + 1, 2)) / kFxClipDivisor;
	c.w = ((1.0f - f) * sample(i, 3) + f * sample(i + 1, 3)) / kFxClipDivisor;
	return c;
}

int16_t fx_pack_snorm16(float p_x) {
	if (!std::isfinite(p_x)) {
		return 0;
	}
	const float q = std::trunc(p_x * 65534.0f - 32767.0f);
	if (!(q > -32768.0f)) {
		return int16_t(-32768);
	}
	if (q > 32767.0f) {
		return int16_t(32767);
	}
	return int16_t(q);
}

float fx_unpack_snorm16(int16_t p_q) {
	return std::clamp(float(p_q) / 32767.0f, -1.0f, 1.0f);
}

float fx_snorm16_to_uv(int16_t p_q) {
	return 0.5f * fx_unpack_snorm16(p_q) + 0.5f;
}

uint32_t fx_flipbook_frame(float p_frame, uint32_t p_frame_count) {
	const uint32_t count = std::max(1u, p_frame_count);
	if (!std::isfinite(p_frame) || p_frame <= 0.0f) {
		return 0;
	}
	const double f = std::floor(double(p_frame));
	return uint32_t(uint64_t(f) % count);
}

Vec2 fx_quad_uv_at(const Vec2 &p_rect_min, const Vec2 &p_rect_size, uint32_t p_frame_count, uint32_t p_frame_columns,
		uint32_t p_frame, float p_a, float p_q) {
	const uint32_t count = std::max(1u, p_frame_count);
	const uint32_t columns = std::clamp(p_frame_columns, 1u, count);
	const uint32_t rows = (count + columns - 1) / columns;
	const uint32_t frame = p_frame % count;
	const float col = float(frame % columns);
	const float row = float(frame / columns);
	const float page_w = p_rect_size.x / float(columns);
	const float page_h = p_rect_size.y / float(rows);
	return Vec2{ p_rect_min.x + page_w * (col + 0.5f * (1.0f + p_a)),
		p_rect_min.y + page_h * (row + 0.5f * (1.0f - p_q)) };
}

FxClipUvBounds fx_clip_uv_bounds(const Vec2 &p_rect_min, const Vec2 &p_rect_size, uint32_t p_frame_count,
		uint32_t p_frame_columns, uint32_t p_frame, const Vec4 &p_c) {
	const uint32_t count = std::max(1u, p_frame_count);
	const uint32_t columns = std::clamp(p_frame_columns, 1u, count);
	const uint32_t rows = (count + columns - 1) / columns;
	const uint32_t frame = p_frame % count;
	const float col = float(frame % columns);
	const float row = float(frame / columns);
	const float page_w = p_rect_size.x / float(columns);
	const float page_h = p_rect_size.y / float(rows);
	const float u_base = p_rect_min.x + page_w * col;
	const float v_base = p_rect_min.y + page_h * row;
	return FxClipUvBounds{ u_base + page_w * 0.5f * (1.0f - p_c.z), u_base + page_w * 0.5f * (1.0f + p_c.w),
		v_base + page_h * 0.5f * (1.0f - p_c.x), v_base + page_h * 0.5f * (1.0f + p_c.y) };
}

FxClipUvBounds fx_quantise_uv_bounds(const FxClipUvBounds &p_bounds) {
	return FxClipUvBounds{ fx_snorm16_to_uv(fx_pack_snorm16(p_bounds.u0)),
		fx_snorm16_to_uv(fx_pack_snorm16(p_bounds.u1)), fx_snorm16_to_uv(fx_pack_snorm16(p_bounds.v0)),
		fx_snorm16_to_uv(fx_pack_snorm16(p_bounds.v1)) };
}

Vec2 fx_clip_corner_offset(const Vec4 &p_c, const Vec2 &p_half_size, const Vec2 &p_pivot, uint32_t p_corner) {
	float a = 0, q = 0;
	switch (p_corner & 3u) {
		case 0:
			a = -p_c.z;
			q = p_c.x;
			break;
		case 1:
			a = p_c.w;
			q = p_c.x;
			break;
		case 2:
			a = p_c.w;
			q = -p_c.y;
			break;
		default:
			a = -p_c.z;
			q = -p_c.y;
			break;
	}
	return Vec2{ (a - p_pivot.x) * p_half_size.x, (q - p_pivot.y) * p_half_size.y };
}

FxClipVertexStream fx_clip_vertex_stream(const FxClipUvRect &p_texture1, const FxClipUvRect &p_texture2,
		uint32_t p_frame_count, uint32_t p_frame_columns, uint32_t p_frame, const Vec4 &p_c, uint32_t p_corner) {
	const uint32_t count = std::max(1u, p_frame_count);
	const uint32_t f0 = p_frame % count;
	const uint32_t f1 = count > 1 ? (f0 + 1) % count : f0;
	float a = 0, q = 0;
	switch (p_corner & 3u) {
		case 0:
			a = -p_c.z;
			q = p_c.x;
			break;
		case 1:
			a = p_c.w;
			q = p_c.x;
			break;
		case 2:
			a = p_c.w;
			q = -p_c.y;
			break;
		default:
			a = -p_c.z;
			q = -p_c.y;
			break;
	}
	FxClipVertexStream out;
	const auto fill = [&](const FxClipUvRect &p_rect, int16_t (&r_out)[4]) {
		const Vec2 uv0 = fx_quad_uv_at(p_rect.min, p_rect.size, count, p_frame_columns, f0, a, q);
		const Vec2 uv1 = fx_quad_uv_at(p_rect.min, p_rect.size, count, p_frame_columns, f1, a, q);
		r_out[0] = fx_pack_snorm16(uv0.x);
		r_out[1] = fx_pack_snorm16(uv0.y);
		r_out[2] = fx_pack_snorm16(uv1.x);
		r_out[3] = fx_pack_snorm16(uv1.y);
	};
	fill(p_texture1, out.texture1);
	fill(p_texture2, out.texture2);
	return out;
}

bool fx_z_occlusion_participates(const EmitterTemplateDef &p_template, bool p_enabled) {
	return p_enabled && !p_template.z_occlusion_lookup.empty() &&
			(p_template.flags & (kEmitterEmissive | kEmitterOpaque)) == 0;
}

float fx_z_occlusion_pixel(float p_tex_a, float p_alpha_min, float p_alpha_max, float p_exponent, float p_alpha, float p_fade) {
	const float span = std::max(p_alpha_max - p_alpha_min, kFxZOcclusionAlphaGuard);
	const float x = std::clamp((p_tex_a - p_alpha_min) / span, 0.0f, 1.0f);
	const float shaped = std::pow(x, p_exponent);
	return shaped * p_fade * p_alpha;
}

FxBatchKey fx_batch_key(const EmitterDef &p_emitter, bool p_first_person) {
	FxBatchKey k;
	switch (p_emitter.tmpl.emittable) {
		case EmittableType::DirectionAlignedQuad:
			k.shader = FxShaderClass::Daq;
			break;
		case EmittableType::WorldAlignedQuad:
		case EmittableType::Quad:
			k.shader = FxShaderClass::Waq;
			break;
		case EmittableType::ParticleMesh:
			k.shader = FxShaderClass::Mesh;
			break;
		case EmittableType::ScreenAlignedQuad:
		case EmittableType::Trail:
		case EmittableType::Point:
		default:
			k.shader = FxShaderClass::Saq;
			break;
	}
	// INFERRED: Emissive draws additive and wins over Opaque, and Opaque draws in a pass of its own; the data names no
	// precedence. Settle: a note on the emitter render passes.
	k.blend = (p_emitter.tmpl.flags & kEmitterEmissive) != 0 ? FxBlend::Additive
			: (p_emitter.tmpl.flags & kEmitterOpaque) != 0	 ? FxBlend::Opaque
															 : FxBlend::Alpha;
	k.pass = p_first_person ? FxPass::FirstPerson : FxPass::World;
	return k;
}

// SOURCE: research/topics/gap-r2-vfx-effects-system.md 1.3 (no Trail or Point emitter in @all-mp).
// STAND-IN: Trail and Point emitters are not drawn. Settle: a level whose effects use them.
bool fx_emittable_drawn(EmittableType p_type) {
	switch (p_type) {
		case EmittableType::ScreenAlignedQuad:
		case EmittableType::DirectionAlignedQuad:
		case EmittableType::WorldAlignedQuad:
		case EmittableType::Quad:
		case EmittableType::ParticleMesh:
			return true;
		case EmittableType::Trail:
		case EmittableType::Point:
			return false;
	}
	return false;
}

// INFERRED: DistanceScaleNearValue at the camera to DistanceScaleFarValue at DistanceScaleLength m and beyond, linear
// between. Settle: a note on the emitter distance scale.
float fx_distance_scale(const EmitterTemplateDef &p_template, float p_distance) {
	const float near_scale = p_template.distance_scale_near, far_scale = p_template.distance_scale_far;
	if (!std::isfinite(near_scale) || !std::isfinite(far_scale) || !std::isfinite(p_distance)) {
		return 1.0f;
	}
	const float t = p_template.distance_scale_length > 0.0f
			? std::clamp(p_distance / p_template.distance_scale_length, 0.0f, 1.0f)
			: 1.0f;
	return near_scale + (far_scale - near_scale) * t;
}

// SOURCE: notes R18-GD-smoke E1 and E2: s = 1 + f, squared when above 1; the fade distance is sizeTerm / (2 s),
// with sizeTerm the mean of the particle's two size components floored at 1e-4.
float fx_soft_fade_distance(float p_size_x, float p_size_y, float p_multiplier) {
	float s = 1.0f + p_multiplier;
	if (s > 1.0f) {
		s *= s;
	}
	const float size_term = std::fmax(0.5f * (std::fabs(p_size_x) + std::fabs(p_size_y)), 1.0e-4f);
	return size_term / (2.0f * std::fmax(s, 1.0e-4f));
}

// SOURCE: notes R18-GD-smoke E1 and its checker C5: s is 1 + SoftParticlesFadeDistanceMultiplier, squared when above 1.
// A zero multiplier is the neutral baseline s of 1.
float fx_soft_particle_scale(float p_multiplier) {
	const double f = std::isfinite(p_multiplier) ? double(p_multiplier) : 0.0;
	double s = 1.0 + f;
	if (s > 1.0) {
		s = s * s;
	}
	return float(s);
}

// SOURCE: notes R18-GD-smoke E2 and its checker C5: stream world-position .w = 2s / max(0.5 (sx + sy), 1e-4).
float fx_soft_particle_stream_w(float p_scale, float p_size_x, float p_size_y) {
	const float size_term = 0.5f * (p_size_x + p_size_y);
	return float(2.0 * double(p_scale) / double(std::max(size_term, 1e-4f)));
}

FxViewAxes fx_view_axes(const Vec3 &p_forward) {
	FxViewAxes axes;
	const Vec3 forward = normalized(p_forward, Vec3{ 0, 0, 1 });
	axes.right = normalized(cross(forward, Vec3{ 0, 1, 0 }), Vec3{ 1, 0, 0 });
	axes.up = normalized(cross(axes.right, forward), Vec3{ 0, 1, 0 });
	return axes;
}

// INFERRED: size is the quad's full extent and UpdateSizeData.Pivot -1 and 1 are its edges, so the particle sits there.
// Settle: a retail capture of a pivoted emitter (ground mist, flames).
Vec3 fx_pivoted_position(FxShaderClass p_shader, bool p_world_aligned, const Vec2 &p_pivot,
		const ParticleVertex &p_particle, const Vec3 &p_emitter_right, const Vec3 &p_emitter_up,
		const Vec3 &p_view_right, const Vec3 &p_view_up) {
	if ((p_pivot.x == 0.0f && p_pivot.y == 0.0f) || !std::isfinite(p_pivot.x) || !std::isfinite(p_pivot.y)) {
		return p_particle.position;
	}
	const float along_x = p_pivot.x * p_particle.size.x * 0.5f, along_y = p_pivot.y * p_particle.size.y * 0.5f;
	const float c = std::cos(p_particle.rotation), s = std::sin(p_particle.rotation);
	switch (p_shader) {
		case FxShaderClass::Saq: {
			const float right = along_x * c - along_y * s, up = along_x * s + along_y * c;
			return sub(p_particle.position, add(scale(p_view_right, right), scale(p_view_up, up)));
		}
		case FxShaderClass::Daq: {
			const Vec3 axis = normalized(p_particle.axis, Vec3{ 0, 1, 0 });
			const float dx = dot(axis, p_view_right), dy = dot(axis, p_view_up);
			const float len = std::sqrt(dx * dx + dy * dy);
			const float ux = len > 1e-5f ? dx / len : 0.0f, uy = len > 1e-5f ? dy / len : 1.0f;
			const float right = uy * along_x + ux * along_y, up = -ux * along_x + uy * along_y;
			return sub(p_particle.position, add(scale(p_view_right, right), scale(p_view_up, up)));
		}
		case FxShaderClass::Waq: {
			const Vec3 bx = p_world_aligned ? Vec3{ 1, 0, 0 } : p_emitter_right;
			const Vec3 by = p_world_aligned ? Vec3{ 0, 0, -1 } : p_emitter_up;
			const Vec3 rx = add(scale(bx, c), scale(by, s));
			const Vec3 ry = add(scale(bx, -s), scale(by, c));
			return sub(p_particle.position, add(scale(rx, along_x), scale(ry, along_y)));
		}
		default:
			return p_particle.position;
	}
}

float fx_pack_alpha_levels(float p_min, float p_max) {
	auto q = [](float v) {
		if (!std::isfinite(v)) {
			return 0.0f;
		}
		return std::floor(std::clamp(v, 0.0f, 1.0f) * float(kFxAlphaLevelSteps) + 0.5f);
	};
	const float mn = q(p_min);
	const float mx = std::isfinite(p_max) ? q(p_max) : float(kFxAlphaLevelSteps);
	return mn * float(kFxAlphaLevelSteps + 1) + mx;
}

void fx_unpack_alpha_levels(float p_packed, float &r_min, float &r_max) {
	const float s = float(kFxAlphaLevelSteps + 1);
	const float mn = std::floor(p_packed / s);
	r_min = mn / float(kFxAlphaLevelSteps);
	r_max = (p_packed - mn * s) / float(kFxAlphaLevelSteps);
}

size_t fx_batch_index(const FxBatchKey &p_key) {
	return (size_t(p_key.pass) * kFxBlendCount + size_t(p_key.blend)) * kFxShaderClassCount + size_t(p_key.shader);
}

FxBatchKey fx_batch_key_at(size_t p_index) {
	FxBatchKey k;
	const size_t i = p_index % kMaxFxBatches;
	k.shader = FxShaderClass(i % kFxShaderClassCount);
	k.blend = FxBlend((i / kFxShaderClassCount) % kFxBlendCount);
	k.pass = FxPass(i / (kFxShaderClassCount * kFxBlendCount));
	return k;
}

namespace {
constexpr std::array<FxBlend, kFxBlendCount> kBlendDrawOrder{ FxBlend::Opaque, FxBlend::Alpha, FxBlend::Premultiplied,
	FxBlend::Additive };
}

struct RenderPrep::Impl {
	std::vector<FxInstance> instances;
	std::vector<FxParticleUv> particle_uvs;
	std::vector<FxBatch> batches;
	std::vector<FxLight> lights;
	std::vector<FxLight> candidates;
	std::vector<FxEmitterParams> params;
	std::vector<FxEmitterProbeRef> probes;
	std::vector<const std::string *> row_meshes;
	std::array<std::vector<OutputRef>, kMaxFxBatches> per_batch;
	std::unordered_map<const EmitterDef *, Resolved> resolved;
	const EmitterAtlas *atlas = nullptr;
	const AtlasEntry *default_entry = nullptr;
	std::vector<FxExclusionVolume> exclusion;
	RenderPrepStats stats;

	const Resolved &resolve(const EmitterDef &p_e, const EmitterAtlas &p_atlas) {
		if (resolved.size() >= kMaxResolved) {
			resolved.clear();
		}
		Resolved &r = resolved[&p_e];
		if (r.base != nullptr || r.fallback || r.untextured) {
			if (r.texture == p_e.texture.texture && r.normal_map == p_e.texture.normal_map) {
				return r;
			}
		}
		r.texture = p_e.texture.texture;
		r.normal_map = p_e.texture.normal_map;
		r.untextured = r.texture.empty() && p_e.tmpl.emittable == EmittableType::ParticleMesh;
		r.base = r.texture.empty() ? nullptr : p_atlas.resolve(r.texture);
		if (r.base != nullptr && r.base->kind != AtlasKind::Base) {
			r.base = nullptr;
		}

		r.fallback = r.base == nullptr && !r.untextured;
		if (r.fallback) {
			r.base = default_entry;
		}
		r.normal = r.normal_map.empty() ? nullptr : p_atlas.resolve(r.normal_map);
		if (r.normal != nullptr && (r.normal->kind != AtlasKind::Normal || r.normal->degenerate)) {
			r.normal = nullptr;
		}
		return r;
	}
};

RenderPrep::RenderPrep() :
		impl_(std::make_unique<Impl>()) {
	impl_->batches.reserve(kMaxFxBatches);
	impl_->lights.reserve(kMaxFxLights);
}

RenderPrep::~RenderPrep() = default;

bool fx_inside_exclusion_volume(const FxExclusionVolume &p_volume, const Vec3 &p_point) {
	const Vec3 d = sub(p_point, p_volume.transform.trans);
	const Vec3 axes[3] = { p_volume.transform.right, p_volume.transform.up, p_volume.transform.forward };
	const float half[3] = { p_volume.half_extents.x, p_volume.half_extents.y, p_volume.half_extents.z };
	for (int i = 0; i < 3; ++i) {
		const float len2 = dot(axes[i], axes[i]);
		if (!(len2 > 0.0f) || std::fabs(dot(d, axes[i])) > half[i] * len2) {
			return false;
		}
	}
	return true;
}

void RenderPrep::set_exclusion_volumes(std::vector<FxExclusionVolume> p_volumes) {
	impl_->exclusion = std::move(p_volumes);
}

void RenderPrep::prepare(const FxWorld &p_world, const FxView &p_view, const EmitterAtlas &p_atlas) {
	const auto t0 = std::chrono::steady_clock::now();
	Impl &m = *impl_;
	if (m.atlas != &p_atlas) {
		m.atlas = &p_atlas;
		m.resolved.clear();
		m.default_entry = p_atlas.resolve(kFxDefaultTexture);
		if (m.default_entry != nullptr && m.default_entry->kind != AtlasKind::Base) {
			m.default_entry = nullptr;
		}
	}
	const std::span<const EmitterOutput> outputs = p_world.outputs();
	const std::span<const ParticleVertex> particles = p_world.particles();
	const std::span<const ParticleLight> plights = p_world.lights();
	const Vec3 cam = p_view.camera_position;
	const Vec3 fwd = normalized(p_view.camera_forward, Vec3{ 0, 0, 1 });
	const FxViewAxes axes = fx_view_axes(fwd);
	const Vec3 view_right = axes.right;
	const Vec3 view_up = axes.up;

	m.params.resize(outputs.size());
	m.probes.resize(outputs.size());
	m.row_meshes.assign(outputs.size(), nullptr);
	m.candidates.clear();
	for (std::vector<OutputRef> &b : m.per_batch) {
		b.clear();
	}
	uint32_t unresolved = 0;
	for (size_t i = 0; i < outputs.size(); ++i) {
		const EmitterOutput &o = outputs[i];
		FxEmitterParams &row = m.params[i];
		std::memset(&row, 0, sizeof(row));
		m.probes[i] = FxEmitterProbeRef{ o.emitter_instance, o.emitter_generation };
		if (o.def == nullptr || o.emitter >= o.def->emitters.size()) {
			continue;
		}
		const EmitterDef &e = o.def->emitters[o.emitter];
		if (e.tmpl.emittable == EmittableType::ParticleMesh && !e.tmpl.mesh.empty()) {
			m.row_meshes[i] = &e.tmpl.mesh;
		}
		const Resolved &r = m.resolve(e, p_atlas);
		if (r.fallback && o.particle_count > 0) {
			++unresolved;
		}
		if (r.base != nullptr) {
			row.base_rect[0] = r.base->min_uv.x;
			row.base_rect[1] = r.base->min_uv.y;
			row.base_rect[2] = r.base->max_uv.x - r.base->min_uv.x;
			row.base_rect[3] = r.base->max_uv.y - r.base->min_uv.y;
		} else if (r.untextured) {
			row.base_rect[2] = kFxRectWhite;
			row.base_rect[3] = kFxRectWhite;
		}
		row.flipbook[0] = float(std::max<uint16_t>(1, e.texture.frame_count));
		row.flipbook[1] = float(std::clamp<uint16_t>(e.texture.frame_columns, 1, std::max<uint16_t>(1, e.texture.frame_count)));
		row.flipbook[2] = e.params.alpha_exponent;
		row.flipbook[3] = fx_soft_particle_scale(e.tmpl.soft_particles_fade);
		if (r.normal != nullptr) {
			row.normal_rect[0] = r.normal->min_uv.x;
			row.normal_rect[1] = r.normal->min_uv.y;
			row.normal_rect[2] = r.normal->max_uv.x - r.normal->min_uv.x;
			row.normal_rect[3] = r.normal->max_uv.y - r.normal->min_uv.y;
		}
		row.lighting[0] = e.tmpl.light_multiplier;
		row.lighting[1] = e.tmpl.light_wrap_around;
		row.lighting[2] = (e.tmpl.flags & kEmitterEmissive) != 0 ? 1.0f : 0.0f;
		row.lighting[3] = e.params.cull_threshold;

		const float depth = dot(sub(o.emitter_transform.trans, cam), fwd);
		if (o.particle_count > 0 && size_t(o.first_particle) + o.particle_count <= particles.size()) {
			m.stats.particles_by_type[size_t(e.tmpl.emittable)] += o.particle_count;
			m.per_batch[fx_batch_index(fx_batch_key(e, o.first_person))].push_back(OutputRef{ uint32_t(i), std::isfinite(depth) ? depth : 0.0f });
		}

		// INFERRED: an emitter's particle lights draw as one light at their intensity-weighted centre with their mean
		// intensity and largest radius. Settle: a retail capture of a lit-spark emitter's lighting.
		if (o.light_count > 0 && size_t(o.first_light) + o.light_count <= plights.size()) {
			FxLight l;
			double sum = 0, px = 0, py = 0, pz = 0, cr = 0, cg = 0, cb = 0;
			float radius = 0;
			for (uint32_t k = 0; k < o.light_count; ++k) {
				const ParticleLight &pl = plights[o.first_light + k];
				const double w = std::max(0.0f, pl.intensity);
				sum += w;
				px += w * pl.position.x;
				py += w * pl.position.y;
				pz += w * pl.position.z;
				cr += pl.color.x;
				cg += pl.color.y;
				cb += pl.color.z;
				radius = std::max(radius, pl.radius);
			}
			if (sum > 0.0 && radius > 0.0f) {
				l.position = Vec3{ float(px / sum), float(py / sum), float(pz / sum) };
				l.intensity = float(sum / double(o.light_count));

				// WHY: each particle light's colour is PointLightColor times its intensity, so summed colours over summed
				// intensities give the emitter's PointLightColor back.
				l.color = Vec3{ float(cr / sum), float(cg / sum), float(cb / sum) };
				l.radius = radius;
				const Vec3 d = sub(l.position, cam);
				// STAND-IN: the light pool keeps the lights of highest intensity over distance squared. Settle: BF3's light culling.
				l.priority = l.intensity / std::max(dot(d, d), kFxLightMinDistance2);
				l.first_person = o.first_person;
				l.effect = o.effect;
				l.emitter = o.emitter;
				l.output = uint32_t(i);
				if (std::isfinite(l.priority) && std::isfinite(l.color.x + l.color.y + l.color.z)) {
					m.candidates.push_back(l);
				}
			}
		}
	}

	m.batches.clear();
	m.instances.resize(particles.size());
	m.particle_uvs.resize(particles.size());
	uint32_t written = 0, mesh_instances = 0, first_person = 0, excluded = 0;
	for (size_t pass = 0; pass < kFxPassCount; ++pass) {
		for (const FxBlend blend : kBlendDrawOrder) {
			for (size_t sc = 0; sc < kFxShaderClassCount; ++sc) {
				const FxBatchKey key{ FxShaderClass(sc), blend, FxPass(pass) };
				std::vector<OutputRef> &list = m.per_batch[fx_batch_index(key)];
				if (list.empty()) {
					continue;
				}
				// STAND-IN: transparent emitters sort back to front by emitter origin and particles keep simulation order,
				// ForceNiceSorting is not read. Settle: a note on BF3's particle sort.
				if (blend != FxBlend::Additive) {
					std::stable_sort(list.begin(), list.end(), [](const OutputRef &a, const OutputRef &b) { return a.depth > b.depth; });
				}
				FxBatch batch;
				batch.key = key;
				batch.first_instance = written;
				Vec3 lo{ std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
				Vec3 hi{ -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max() };
				float extent = 0;
				for (const OutputRef &ref : list) {
					const EmitterOutput &o = outputs[ref.output];
					const float row = float(ref.output);
					const Transform &et = o.emitter_transform;
					const bool world_aligned = o.def->emitters[o.emitter].tmpl.emittable == EmittableType::WorldAlignedQuad;
					const Vec3 ex = normalized(et.right, Vec3{ 1, 0, 0 });
					const Vec3 ey = normalized(et.up, Vec3{ 0, 1, 0 });
					const Vec3 ez = normalized(et.forward, Vec3{ 0, 0, 1 });
					const EmitterDef &drawn = o.def->emitters[o.emitter];
					const bool culled_by_volumes = (drawn.tmpl.flags & kEmitterExclusionVolumeCull) != 0 &&
							!o.first_person && !m.exclusion.empty();
					++batch.emitters;
					for (uint32_t k = 0; k < o.particle_count; ++k) {
						ParticleVertex p = particles[o.first_particle + k];
						if (written >= m.instances.size()) {
							break;
						}
						if (culled_by_volumes &&
								std::any_of(m.exclusion.begin(), m.exclusion.end(), [&p](const FxExclusionVolume &v) {
									return fx_inside_exclusion_volume(v, p.position);
								})) {
							++excluded;
							++m.stats.excluded_by_type[size_t(drawn.tmpl.emittable)];
							continue;
						}
						if (!o.first_person) {
							const float s = fx_distance_scale(drawn.tmpl, length(sub(p.position, cam)));
							p.size = Vec3{ p.size.x * s, p.size.y * s, p.size.z * s };
						}
						p.position = fx_pivoted_position(
								key.shader, world_aligned, drawn.params.size_pivot, p, ex, ey, view_right, view_up);
						const uint32_t instance_index = written;
						FxInstance &in = m.instances[written++];
						++m.stats.instances_by_type[size_t(drawn.tmpl.emittable)];
						const bool has_clip = drawn.clip_lookup.size() >= ptrdiff_t(kFxClipLookupInts);
						const Vec4 clip_crop = has_clip ? fx_clip_scale_at(drawn.clip_lookup, p.age) : Vec4{ 1.0f, 1.0f, 1.0f, 1.0f };
						const FxEmitterParams &ep = m.params[size_t(ref.output)];
						const float c = std::cos(p.rotation), s = std::sin(p.rotation);
						switch (key.shader) {
							case FxShaderClass::Saq:
								put_transform(in.transform, Vec3{ p.size.x * c, p.size.x * s, 0 }, Vec3{ -p.size.y * s, p.size.y * c, 0 }, Vec3{}, p.position);
								break;
							case FxShaderClass::Daq:
								put_transform(in.transform, Vec3{ p.size.x, 0, 0 }, Vec3{ 0, p.size.y, 0 }, normalized(p.axis, Vec3{ 0, 1, 0 }), p.position);
								break;
							case FxShaderClass::Waq: {

								// INFERRED: a WorldAlignedQuad lies flat facing world up, a Quad in its emitter's right-up plane (research gap-r2 10:
								// neither convention checked). Settle: a retail capture of each type.
								const Vec3 bx = world_aligned ? Vec3{ 1, 0, 0 } : ex;
								const Vec3 by = world_aligned ? Vec3{ 0, 0, -1 } : ey;
								const Vec3 bn = world_aligned ? Vec3{ 0, 1, 0 } : ez;
								const Vec3 rx = add(scale(bx, c), scale(by, s));
								const Vec3 ry = add(scale(bx, -s), scale(by, c));
								put_transform(in.transform, scale(rx, p.size.x), scale(ry, p.size.y), bn, p.position);
								break;
							}
							case FxShaderClass::Mesh:
							default: {

								// INFERRED: SpawnOrientation is Euler degrees, turned about y, then x, then z. Settle: a capture of a mesh particle.
								const float yx = p.axis.y * core::kDegToRadF, xx = p.axis.x * core::kDegToRadF, zx = p.axis.z * core::kDegToRadF;
								const float cy = std::cos(yx), sy = std::sin(yx), cx = std::cos(xx), sx = std::sin(xx), cz = std::cos(zx), sz = std::sin(zx);

								const Vec3 c0{ cy * cz + sy * sx * sz, cx * sz, -sy * cz + cy * sx * sz };
								const Vec3 c1{ -cy * sz + sy * sx * cz, cx * cz, sy * sz + cy * sx * cz };
								const Vec3 c2{ sy * cx, -sx, cy * cx };
								const float sz3 = p.size.z != 0.0f ? p.size.z : p.size.x;
								put_transform(in.transform, scale(c0, p.size.x), scale(c1, p.size.y), scale(c2, sz3),
										p.position);
								++mesh_instances;
								break;
							}
						}
						FxParticleUv &puv = m.particle_uvs[instance_index];
						puv = FxParticleUv{};
						if (key.shader != FxShaderClass::Mesh) {
							// SOURCE: notes R21-FX-quads checker correction 1: cropped quad centre and extents on both axes.
							if (has_clip) {
								const float axis0 = 0.5f * (clip_crop.z + clip_crop.w);
								const float axis1 = 0.5f * (clip_crop.x + clip_crop.y);
								const float shift0 = 0.25f * (clip_crop.w - clip_crop.z);
								const float shift1 = 0.25f * (clip_crop.x - clip_crop.y);
								const float x0 = in.transform[0], y0 = in.transform[4], z0 = in.transform[8];
								const float x1 = in.transform[1], y1 = in.transform[5], z1 = in.transform[9];
								in.transform[0] = x0 * axis0;
								in.transform[4] = y0 * axis0;
								in.transform[8] = z0 * axis0;
								in.transform[1] = x1 * axis1;
								in.transform[5] = y1 * axis1;
								in.transform[9] = z1 * axis1;
								// WHY: Saq and Daq put view-space axis components in these columns, so their crop shift
								// is mapped through the view axes to world; Waq columns are already world axes.
								Vec3 shift_world{};
								if (key.shader == FxShaderClass::Saq) {
									const float view_x = shift0 * x0 + shift1 * x1;
									const float view_y = shift0 * y0 + shift1 * y1;
									shift_world = add(scale(view_right, view_x), scale(view_up, view_y));
								} else if (key.shader == FxShaderClass::Daq) {
									const Vec3 axis = normalized(p.axis, Vec3{ 0, 1, 0 });
									const float dx = dot(axis, view_right), dy = dot(axis, view_up);
									const float len = std::sqrt(dx * dx + dy * dy);
									const float ux = len > 1e-5f ? dx / len : 0.0f;
									const float uy = len > 1e-5f ? dy / len : 1.0f;
									const Vec3 axis0_world = sub(scale(view_right, uy), scale(view_up, ux));
									const Vec3 axis1_world = add(scale(view_right, ux), scale(view_up, uy));
									shift_world = add(scale(axis0_world, shift0 * p.size.x), scale(axis1_world, shift1 * p.size.y));
								} else {
									shift_world = Vec3{ shift0 * x0 + shift1 * x1, shift0 * y0 + shift1 * y1, shift0 * z0 + shift1 * z1 };
								}
								in.transform[3] += shift_world.x;
								in.transform[7] += shift_world.y;
								in.transform[11] += shift_world.z;
							}
							if (has_clip || key.shader == FxShaderClass::Waq) {
								Vec2 bmin{ ep.base_rect[0], ep.base_rect[1] }, bsize{ ep.base_rect[2], ep.base_rect[3] };
								if (bsize.x == 0.0f || bsize.y == 0.0f || bsize.x < 0.0f || bsize.y < 0.0f) {
									bmin = Vec2{ 0, 0 };
									bsize = Vec2{ 1, 1 };
								}
								const uint32_t frame = fx_flipbook_frame(p.frame, drawn.texture.frame_count);
								const FxClipUvBounds base_bounds = fx_quantise_uv_bounds(fx_clip_uv_bounds(bmin, bsize,
										drawn.texture.frame_count, drawn.texture.frame_columns, frame, clip_crop));
								puv.base[0] = base_bounds.u0;
								puv.base[1] = base_bounds.u1;
								puv.base[2] = base_bounds.v0;
								puv.base[3] = base_bounds.v1;
								if (ep.normal_rect[2] > 0.0f) {
									Vec2 nmin{ ep.normal_rect[0], ep.normal_rect[1] }, nsize{ ep.normal_rect[2], ep.normal_rect[3] };
									if (nsize.x == 0.0f || nsize.y == 0.0f) {
										nmin = Vec2{ 0, 0 };
										nsize = Vec2{ 1, 1 };
									}
									const FxClipUvBounds normal_bounds = fx_quantise_uv_bounds(fx_clip_uv_bounds(nmin, nsize,
											drawn.texture.frame_count, drawn.texture.frame_columns, frame, clip_crop));
									puv.normal[0] = normal_bounds.u0;
									puv.normal[1] = normal_bounds.u1;
									puv.normal[2] = normal_bounds.v0;
									puv.normal[3] = normal_bounds.v1;
								}
								// WHY: Saq and Daq carry the frame bounds in MODEL_MATRIX lanes their shader does not read,
								// so their vertex path needs no per-instance texture fetch.
								if (has_clip && key.shader == FxShaderClass::Saq) {
									in.transform[8] = base_bounds.u0;
									in.transform[9] = base_bounds.u1;
									in.transform[10] = base_bounds.v0;
									in.transform[2] = base_bounds.v1;
								} else if (has_clip && key.shader == FxShaderClass::Daq) {
									in.transform[1] = base_bounds.u0;
									in.transform[4] = base_bounds.u1;
									in.transform[8] = base_bounds.v0;
									in.transform[9] = base_bounds.v1;
								}
							}
						}
						in.color[0] = p.color.x;
						in.color[1] = p.color.y;
						in.color[2] = p.color.z;
						in.color[3] = p.color.w;
						in.custom[0] = row;
						in.custom[1] = p.frame;
						in.custom[2] = fx_pack_alpha_levels(p.alpha_min, p.alpha_max);
						in.custom[3] = std::isfinite(p.alpha_scale) ? p.alpha_scale : 1.0f;
						lo = Vec3{ std::min(lo.x, p.position.x), std::min(lo.y, p.position.y), std::min(lo.z, p.position.z) };
						hi = Vec3{ std::max(hi.x, p.position.x), std::max(hi.y, p.position.y), std::max(hi.z, p.position.z) };
						extent = std::max(extent, std::max(std::fabs(p.size.x), std::max(std::fabs(p.size.y), std::fabs(p.size.z))));
					}
				}
				batch.instance_count = written - batch.first_instance;
				if (batch.instance_count == 0) {
					continue;
				}
				batch.aabb_min = sub(lo, Vec3{ extent, extent, extent });
				batch.aabb_max = add(hi, Vec3{ extent, extent, extent });
				if (key.pass == FxPass::FirstPerson) {
					first_person += batch.instance_count;
				}
				m.stats.opaque_instances += key.blend == FxBlend::Opaque ? batch.instance_count : 0u;
				m.batches.push_back(batch);
			}
		}
	}
	m.instances.resize(written);
	m.particle_uvs.resize(written);

	const size_t keep = std::min(m.candidates.size(), kMaxFxLights);
	auto by_priority = [](const FxLight &a, const FxLight &b) { return a.priority > b.priority; };
	if (m.candidates.size() > keep) {
		std::nth_element(m.candidates.begin(), m.candidates.begin() + ptrdiff_t(keep), m.candidates.end(), by_priority);
	}
	m.lights.assign(m.candidates.begin(), m.candidates.begin() + ptrdiff_t(keep));
	std::sort(m.lights.begin(), m.lights.end(), by_priority);

	RenderPrepStats &st = m.stats;
	st.instances = written;
	st.batches = uint32_t(m.batches.size());
	st.lights = uint32_t(m.lights.size());
	st.light_candidates = uint32_t(m.candidates.size());
	st.lights_dropped += m.candidates.size() - keep;
	st.unresolved_textures += unresolved;
	st.unresolved_this_frame = unresolved;
	st.mesh_instances = mesh_instances;
	st.first_person_instances = first_person;
	st.excluded_particles = excluded;
	++st.frames;
	st.prepare_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::span<const FxInstance> RenderPrep::instances() const {
	return impl_->instances;
}

std::span<const FxBatch> RenderPrep::batches() const {
	return impl_->batches;
}

std::span<const FxLight> RenderPrep::lights() const {
	return impl_->lights;
}

std::span<const FxEmitterParams> RenderPrep::emitter_params() const {
	return impl_->params;
}

std::span<const FxParticleUv> RenderPrep::particle_uvs() const {
	return impl_->particle_uvs;
}

const std::string *RenderPrep::row_mesh(uint32_t p_row) const {
	return p_row < impl_->row_meshes.size() ? impl_->row_meshes[p_row] : nullptr;
}

FxEmitterProbeRef RenderPrep::emitter_probe(uint32_t p_row) const {
	return p_row < impl_->probes.size() ? impl_->probes[p_row] : FxEmitterProbeRef{};
}

const RenderPrepStats &RenderPrep::stats() const {
	return impl_->stats;
}

void audit_fx_lights(const FxWorld &p_world, std::span<const FxLight> p_shown, FxLightAudit &r_audit) {
	const std::span<const ParticleLight> plights = p_world.lights();
	const std::span<const ParticleVertex> particles = p_world.particles();
	size_t lit_outputs = 0;
	const std::span<const EmitterOutput> outputs = p_world.outputs();
	for (size_t i = 0; i < outputs.size(); ++i) {
		const EmitterOutput &o = outputs[i];
		if (o.light_count == 0 || o.def == nullptr || o.emitter >= o.def->emitters.size() ||
				size_t(o.first_light) + o.light_count > plights.size() ||
				size_t(o.first_particle) + o.light_count > particles.size()) {
			continue;
		}
		const PointLightDef &l = o.def->emitters[o.emitter].tmpl.light;
		const float rmin = std::min(l.random_min, l.random_max);
		const float rmax = std::max(l.random_min, l.random_max);
		double sum = 0;
		for (uint32_t k = 0; k < o.light_count; ++k) {
			const ParticleLight &pl = plights[o.first_light + k];
			const float curve = evaluate_polynomial(l.intensity, particles[o.first_particle + k].age);
			const bool on_curve = curve > 0
					? pl.intensity >= curve * rmin * 0.999f && pl.intensity <= curve * rmax * 1.001f
					: pl.intensity == 0;
			++r_audit.particle_lights;
			r_audit.off_curve += on_curve ? 0u : 1u;
			sum += std::max(0.0f, pl.intensity);
		}
		if (!(sum > 0) || !(l.radius > 0)) {
			continue;
		}
		++lit_outputs;
		++r_audit.lit_emitters;
		const float mean = float(sum / double(o.light_count));
		const auto shown = std::find_if(p_shown.begin(), p_shown.end(), [&](const FxLight &p_l) {
			return p_l.output == i && p_l.effect == o.effect && p_l.emitter == o.emitter;
		});
		if (shown == p_shown.end()) {
			++r_audit.unshown;
			continue;
		}
		r_audit.off_mean += std::fabs(shown->intensity - mean) <= 1e-4f * std::max(1.0f, mean) ? 0u : 1u;
	}
	r_audit.extra += p_shown.size() > lit_outputs ? p_shown.size() - lit_outputs : 0u;
}
}
