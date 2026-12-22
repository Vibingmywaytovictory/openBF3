#pragma once

#include "bf3/fx/emitter_atlas.h"
#include "bf3/fx/fx_types.h"
#include "bf3/fx/simulator.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace bf3::fx {

inline constexpr size_t kMaxFxBatches = 32;
// STAND-IN: at most 64 effect lights a frame, a Godot cost budget (research gap-r2 6.2), not BF3's count.
// Settle: a BF3 light count in a firefight.
inline constexpr size_t kMaxFxLights = 64;

inline constexpr float kFxLightMinDistance2 = 0.01f;

// STAND-IN: an emitter whose texture the atlas does not hold draws this entry. Settle: what BF3 draws then.
inline constexpr const char *kFxDefaultTexture = "systems/emitter/defaulttexture";

enum class FxShaderClass : uint8_t { Saq = 0, Daq = 1, Waq = 2, Mesh = 3, Count };
enum class FxBlend : uint8_t { Alpha = 0, Additive = 1, Premultiplied = 2, Opaque = 3, Count };
enum class FxPass : uint8_t { World = 0, FirstPerson = 1, Count };
inline constexpr size_t kFxShaderClassCount = size_t(FxShaderClass::Count);
inline constexpr size_t kFxBlendCount = size_t(FxBlend::Count);
inline constexpr size_t kFxPassCount = size_t(FxPass::Count);
static_assert(kFxShaderClassCount * kFxBlendCount * kFxPassCount == kMaxFxBatches);


struct FxInstance {
	float transform[12];
	float color[4];
	float custom[4];
};
static_assert(sizeof(FxInstance) == 80);
static_assert(std::is_trivially_copyable_v<FxInstance>);

inline constexpr float kFxRectWhite = -1.0f;
inline constexpr uint32_t kFxClipSamples = 33;
inline constexpr uint32_t kFxClipLookupInts = kFxClipSamples * 4;
inline constexpr float kFxClipAgeMax = 0.999f;
inline constexpr float kFxClipDivisor = 32768.0f;
inline constexpr float kFxZOcclusionKeepThreshold = 0.99f;
inline constexpr float kFxZOcclusionAlphaGuard = 0.001f;

struct FxClipUvBounds {
	float u0 = 0, u1 = 0, v0 = 0, v1 = 0;
};
struct FxClipUvRect {
	Vec2 min;
	Vec2 size;
};
struct FxClipVertexStream {
	int16_t texture1[4]{};
	int16_t texture2[4]{};
};
struct FxParticleUv {
	float base[4]{};
	float normal[4]{};
};
static_assert(std::is_trivially_copyable_v<FxParticleUv>);

// SOURCE: notes R21-FX-quads C1-C2 and checker items 1-2: linear 33-sample interpolation at clamped age,
// each signed sample over 32768; an absent or short lookup is the whole quad.
Vec4 fx_clip_scale_at(std::span<const int16_t> p_lookup, float p_age);
// SOURCE: notes R21-FX-quads checker item 6: SNORM16 quantisation trunc(x*65534 - 32767) saturated, shader UV 0.5 v + 0.5.
int16_t fx_pack_snorm16(float p_x);
float fx_unpack_snorm16(int16_t p_q);
float fx_snorm16_to_uv(int16_t p_q);
uint32_t fx_flipbook_frame(float p_frame, uint32_t p_frame_count);
// SOURCE: notes R21-FX-quads checker correction 1: corner a in {-c2,+c3}, q in {-c1,+c0},
// U = Umin + sizeU (1+a)/2 and V = Vmin + sizeV (1-q)/2 with page offsets after the crop.
Vec2 fx_quad_uv_at(const Vec2 &p_rect_min, const Vec2 &p_rect_size, uint32_t p_frame_count, uint32_t p_frame_columns,
		uint32_t p_frame, float p_a, float p_q);
FxClipUvBounds fx_clip_uv_bounds(const Vec2 &p_rect_min, const Vec2 &p_rect_size, uint32_t p_frame_count,
		uint32_t p_frame_columns, uint32_t p_frame, const Vec4 &p_c);
FxClipUvBounds fx_quantise_uv_bounds(const FxClipUvBounds &p_bounds);
Vec2 fx_clip_corner_offset(const Vec4 &p_c, const Vec2 &p_half_size, const Vec2 &p_pivot, uint32_t p_corner);
// SOURCE: notes R21-FX-quads checker correction 2: stream +0x18 is [U1(f), V1(f), U1(f+1), V1(f+1)] and the second
// texture rect is a separate short4 at +0x58.
FxClipVertexStream fx_clip_vertex_stream(const FxClipUvRect &p_texture1, const FxClipUvRect &p_texture2,
		uint32_t p_frame_count, uint32_t p_frame_columns, uint32_t p_frame, const Vec4 &p_c, uint32_t p_corner);
// SOURCE: notes R21-FX-quads C12 and checker item 29: ZOcclusion needs QuadEnableZOcclusion, a non-empty lookup and
// neither Emissive nor Opaque; notes R17-FX-quads Q3 and checker give the pixel keep value.
bool fx_z_occlusion_participates(const EmitterTemplateDef &p_template, bool p_enabled);
float fx_z_occlusion_pixel(float p_tex_a, float p_alpha_min, float p_alpha_max, float p_exponent, float p_alpha, float p_fade);

struct FxEmitterParams {
	float base_rect[4];
	float flipbook[4];
	float normal_rect[4];
	float lighting[4];
};
static_assert(sizeof(FxEmitterParams) == 64);
static_assert(std::is_trivially_copyable_v<FxEmitterParams>);

inline constexpr uint32_t kFxAlphaLevelSteps = 1023;
float fx_pack_alpha_levels(float p_min, float p_max);
void fx_unpack_alpha_levels(float p_packed, float &r_min, float &r_max);

struct FxBatchKey {
	FxShaderClass shader = FxShaderClass::Saq;
	FxBlend blend = FxBlend::Alpha;
	FxPass pass = FxPass::World;

	bool operator==(const FxBatchKey &) const = default;
};

FxBatchKey fx_batch_key(const EmitterDef &p_emitter, bool p_first_person);
bool fx_emittable_drawn(EmittableType p_type);

float fx_distance_scale(const EmitterTemplateDef &p_template, float p_distance);
float fx_soft_particle_scale(float p_multiplier);
float fx_soft_particle_stream_w(float p_scale, float p_size_x, float p_size_y);

float fx_soft_fade_distance(float p_size_x, float p_size_y, float p_multiplier);

struct FxViewAxes {
	Vec3 right{ 1, 0, 0 };
	Vec3 up{ 0, 1, 0 };
};
FxViewAxes fx_view_axes(const Vec3 &p_forward);

Vec3 fx_pivoted_position(FxShaderClass p_shader, bool p_world_aligned, const Vec2 &p_pivot,
		const ParticleVertex &p_particle, const Vec3 &p_emitter_right, const Vec3 &p_emitter_up,
		const Vec3 &p_view_right, const Vec3 &p_view_up);

size_t fx_batch_index(const FxBatchKey &p_key);
FxBatchKey fx_batch_key_at(size_t p_index);

struct FxBatch {
	FxBatchKey key;
	uint32_t first_instance = 0;
	uint32_t instance_count = 0;
	uint32_t emitters = 0;
	Vec3 aabb_min, aabb_max;
};

struct FxLight {
	Vec3 position;
	float radius = 0;
	Vec3 color;
	float intensity = 0;
	float priority = 0;
	bool first_person = false;
	EffectHandle effect;
	uint32_t emitter = 0;
	uint32_t output = 0;
};
static_assert(std::is_trivially_copyable_v<FxLight>);

struct FxLightAudit {
	uint64_t particle_lights = 0;
	uint64_t off_curve = 0;
	uint64_t lit_emitters = 0;
	uint64_t off_mean = 0;
	uint64_t unshown = 0;
	uint64_t extra = 0;
};

void audit_fx_lights(const FxWorld &p_world, std::span<const FxLight> p_shown, FxLightAudit &r_audit);

struct FxExclusionVolume {
	Transform transform;
	Vec3 half_extents;
};

bool fx_inside_exclusion_volume(const FxExclusionVolume &p_volume, const Vec3 &p_point);

struct FxEmitterProbeRef {
	uint32_t instance = 0xFFFFFFFFu;
	uint32_t generation = 0;
};

struct RenderPrepStats {
	uint32_t instances = 0;
	uint32_t batches = 0;
	uint32_t lights = 0;
	uint32_t light_candidates = 0;
	uint64_t lights_dropped = 0;
	uint64_t unresolved_textures = 0;
	uint32_t unresolved_this_frame = 0;
	uint32_t mesh_instances = 0;
	uint32_t first_person_instances = 0;
	uint32_t excluded_particles = 0;
	std::array<uint64_t, kEmittableTypeCount> particles_by_type{};
	std::array<uint64_t, kEmittableTypeCount> instances_by_type{};
	std::array<uint64_t, kEmittableTypeCount> excluded_by_type{};
	uint64_t opaque_instances = 0;
	uint64_t frames = 0;
	double prepare_ms = 0;
};

class RenderPrep {
public:
	RenderPrep();
	~RenderPrep();
	RenderPrep(const RenderPrep &) = delete;
	RenderPrep &operator=(const RenderPrep &) = delete;

	void prepare(const FxWorld &p_world, const FxView &p_view, const EmitterAtlas &p_atlas);
	void set_exclusion_volumes(std::vector<FxExclusionVolume> p_volumes);
	std::span<const FxInstance> instances() const;
	std::span<const FxBatch> batches() const;
	std::span<const FxLight> lights() const;
	std::span<const FxEmitterParams> emitter_params() const;
	std::span<const FxParticleUv> particle_uvs() const;
	const std::string *row_mesh(uint32_t p_row) const;
	FxEmitterProbeRef emitter_probe(uint32_t p_row) const;
	const RenderPrepStats &stats() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

}
