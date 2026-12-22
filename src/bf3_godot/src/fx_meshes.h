#pragma once

#include "look_material.h"

#include "bf3/fx/render_prep.h"
#include "bf3/render/effect_meshes.h"
#include "bf3/render/object_probe.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/variant/packed_float32_array.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace bf3::godot_side {

struct FxMeshStats {
	uint32_t meshes = 0;
	uint32_t failed = 0;
	uint32_t drawn = 0;
	uint32_t unknown = 0;
	uint64_t drawn_total = 0;
	uint64_t unknown_total = 0;
	uint32_t lit_surfaces = 0;
	uint32_t light_pass_surfaces = 0;
	uint32_t program_surfaces = 0;
	uint32_t viewmodel_program_surfaces = 0;
	uint32_t program_refused = 0;
	uint32_t probe_groups = 0;
	uint32_t probe_bound = 0;
	uint32_t probe_no_slot = 0;
	uint32_t probe_groups_max = 0;
	uint64_t probe_bound_pushes = 0;
	uint64_t probe_no_slot_pushes = 0;
	uint64_t probe_row_pushes = 0;
	bool probe_sample_valid = false;
	bool probe_sample_nonzero = false;
	uint32_t probe_sample_instance = 0;
	uint32_t probe_sample_generation = 0;
	std::array<float, 16> probe_sample_slot{};
	std::array<float, 16> probe_sample_pushed{};
};

class FxMeshes {
public:
	using ProbeRowsOf = std::function<bool(uint32_t p_instance, uint32_t p_generation, render::ProbeRows &r_rows)>;

	FxMeshes() = default;
	~FxMeshes();
	FxMeshes(const FxMeshes &) = delete;
	FxMeshes &operator=(const FxMeshes &) = delete;

	void load(std::unique_ptr<render::EffectMeshSet> p_set);
	bool build(godot::RID p_scenario, std::string *r_error);
	bool loaded(const std::string &p_name) const { return set_ != nullptr && set_->mesh(p_name) != nullptr; }
	void set_first_person_projection(float p_fov_override, float p_z_clip_scale);
	void draw(const fx::RenderPrep &p_prep);
	void push_probe_rows(const ProbeRowsOf &p_rows_of);
	void hide();
	void clear();
	const FxMeshStats &stats() const { return stats_; }
	const std::vector<std::string> &notes() const { return notes_; }

private:
	struct Drawn {
		godot::Ref<godot::ArrayMesh> mesh;
		godot::Ref<godot::ArrayMesh> first_person_mesh;
		std::vector<godot::Ref<godot::Material>> first_person;
		bool probe = false;
	};
	struct GroupKey {
		const Drawn *drawn = nullptr;
		uint8_t pass = 0;
		uint32_t emitter_instance = 0;
		uint32_t emitter_generation = 0;

		bool operator<(const GroupKey &p_other) const {
			if (drawn != p_other.drawn) {
				return drawn < p_other.drawn;
			}
			if (pass != p_other.pass) {
				return pass < p_other.pass;
			}
			if (emitter_instance != p_other.emitter_instance) {
				return emitter_instance < p_other.emitter_instance;
			}
			return emitter_generation < p_other.emitter_generation;
		}
	};
	struct Group {
		godot::RID multimesh;
		godot::RID instance;
		godot::PackedFloat32Array buffer;
		uint32_t capacity = 0;
		uint32_t count = 0;
		uint32_t idle = 0;
		bool shown = false;
		bool has_pushed = false;
		std::array<float, 16> pushed{};
	};

	void upload(Group &r_group);
	godot::Ref<godot::Shader> program_shader(const render::GraphProgram &p_program);

	std::unique_ptr<render::EffectMeshSet> set_;
	std::map<std::string, Drawn, std::less<>> drawn_;
	std::map<GroupKey, Group> groups_;
	std::map<const render::GraphProgram *, godot::Ref<godot::Shader>> program_shaders_;
	std::vector<std::string> notes_;
	godot::RID scenario_;
	// STAND-IN: 55 deg and a 0.25 z-clip scale for first-person mesh particles until set_first_person_projection.
	// Settle: start from the held weapon's SoldierWeaponData.RenderFov.
	float fp_fov_ = 55.0f;
	float fp_z_clip_ = 0.25f;
	FxMeshStats stats_;
	LookShaders look_shaders_;
};

}
