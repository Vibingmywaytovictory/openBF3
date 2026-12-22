#pragma once

#include "bf3/fx/atlas_pixels.h"
#include "bf3/fx/render_prep.h"
#include "bf3/fx/simulator.h"
#include "bf3/render/object_probe.h"
#include "bf3/render/probe_slots.h"
#include "fx_meshes.h"

#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace bf3::godot_side {

class DynamicProbes;

inline constexpr int32_t kFxStepTasks = 4;
inline constexpr size_t kFxSerialItems = 16;
inline constexpr uint32_t kFxMinCapacity = 64;

// STAND-IN: the particles' self-lit share scaled by 0.3, a hand-set value.
// Settle: the particle shaders' lighting terms, or retail footage of the same effects.
inline constexpr float kFxSelfLitScale = 0.3f;

// STAND-IN: additive particle colours scaled by 0.125, a hand-set value.
// Settle: the additive particle shader's output scale, or retail footage of the same effects.
inline constexpr float kFxEmissiveScale = 0.125f;

// STAND-IN: an effect light's intensity x its colour's peak taken 1:1 as Godot light energy.
// Settle: retail footage of an impact light against a level lamp.
inline constexpr float kFxLightEnergyScale = 1.0f;
inline constexpr int32_t kFxParamsRowsPerLine = 64;
inline constexpr int32_t kFxUvParticlesPerRow = 1024;
inline constexpr int32_t kFxUvImageWidth = kFxUvParticlesPerRow * 2;

struct FxRendererStats {
	uint32_t drawn_instances = 0;
	uint32_t batches = 0;
	uint32_t lights = 0;
	uint32_t capacity = 0;
	double step_ms = 0;
	double prepare_ms = 0;
	double upload_ms = 0;
	uint64_t params_uploads = 0;
	uint64_t uv_uploads = 0;
	uint64_t reallocations = 0;
	bool atlas_ok = false;
	uint32_t atlas_mips_base = 0, atlas_mips_normal = 0;
};

class Bf3FxRenderer : public godot::Node3D {
	GDCLASS(Bf3FxRenderer, godot::Node3D)

public:
	Bf3FxRenderer();
	~Bf3FxRenderer() override;

	bool upload_atlas(const bf3::fx::AtlasPixels &p_pixels, std::string *r_error);
	void set_atlas_textures(const godot::Ref<godot::Texture2D> &p_base, const godot::Ref<godot::Texture2D> &p_normal);
	void set_soft_particles(bool p_enabled);

	void set_debug_view(int p_mode);

	void set_first_person_projection(float p_fov_override, float p_z_clip_scale);

	void step_world(bf3::fx::FxWorld &r_world, double p_dt, const bf3::fx::FxView &p_view);
	void draw(const bf3::fx::FxWorld &p_world, const bf3::fx::FxView &p_view, const bf3::fx::EmitterAtlas &p_atlas);

	void hide_all();
	void set_meshes(FxMeshes *p_meshes) { meshes_ = p_meshes; }
	void set_probes(DynamicProbes *p_probes) { probes_ = p_probes; }
	void sync_emitter_probes(const bf3::fx::FxWorld &p_world);
	void push_probe_rows();
	const FxMeshStats *mesh_stats() const { return meshes_ != nullptr ? &meshes_->stats() : nullptr; }

	void clear();

	const FxRendererStats &stats() const { return stats_; }
	const bf3::fx::RenderPrep &prep() const { return prep_; }
	void set_exclusion_volumes(std::vector<bf3::fx::FxExclusionVolume> p_volumes) {
		prep_.set_exclusion_volumes(std::move(p_volumes));
	}

protected:
	static void _bind_methods();
	void _notification(int p_what);

private:
	struct Batch {
		godot::RID multimesh;
		godot::RID instance;
		godot::Ref<godot::ShaderMaterial> material;
		godot::PackedFloat32Array buffer;
		uint32_t capacity = 0;
		uint32_t visible = 0;
		bool shown = false;
	};
	struct Light {
		godot::RID light;
		godot::RID instance;
		bool shown = false;
	};
	struct EmitterSlot {
		uint32_t generation = 0;
		render::ProbeSlotHandle handle = render::kNoProbeSlot;
		uint64_t writes = 0;
	};

	bool ensure_resources();
	bool emitter_probe_rows(uint32_t p_instance, uint32_t p_generation, render::ProbeRows &r_rows) const;
	void run_chunk(uint32_t p_index);
	void upload_params();
	void upload_particle_uvs();

	bf3::fx::RenderPrep prep_;
	std::array<Batch, bf3::fx::kMaxFxBatches> batches_{};
	std::array<Light, bf3::fx::kMaxFxLights> lights_{};
	godot::RID scenario_;
	godot::Ref<godot::Resource> quad_mesh_;
	FxMeshes *meshes_ = nullptr;
	DynamicProbes *probes_ = nullptr;
	std::vector<EmitterSlot> emitter_slots_;
	godot::Ref<godot::Texture2D> base_atlas_;
	godot::Ref<godot::Texture2D> normal_atlas_;
	godot::Ref<godot::ImageTexture> params_tex_;
	std::vector<float> params_staging_;
	std::vector<float> params_uploaded_;
	int32_t params_lines_ = 0;
	godot::Ref<godot::ImageTexture> uv_tex_;
	std::vector<float> uv_staging_;
	std::vector<float> uv_uploaded_;
	int32_t uv_rows_ = 0;
	std::array<uint32_t, bf3::fx::kMaxFxBatches> uv_bases_{};
	bool resources_ = false;
	bool soft_ = true;
	int debug_view_ = 0;
	// STAND-IN: 55 deg and a 0.25 z-clip scale for first-person particles until set_first_person_projection.
	// Settle: start from the held weapon's SoldierWeaponData.RenderFov.
	float fp_fov_ = 55.0f;
	float fp_z_clip_ = 0.25f;

	bf3::fx::FxWorld *chunk_world_ = nullptr;
	size_t chunk_items_ = 0;
	size_t chunk_size_ = 0;
	FxRendererStats stats_;
};

}
