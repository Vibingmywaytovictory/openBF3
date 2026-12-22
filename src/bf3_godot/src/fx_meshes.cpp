#include "fx_meshes.h"

#include "godot_util.h"
#include "level_upload.h"
#include "look_material.h"
#include "render_bridge.h"

#include "bf3/render/surface_light.h"

#include <godot_cpp/classes/base_material3d.hpp>
#include <godot_cpp/classes/cubemap.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <utility>

namespace bf3::godot_side {

using namespace godot;

namespace {

constexpr uint32_t kFxMeshMinCapacity = 16;
constexpr size_t kFxMeshTransformFloats = 12;
constexpr uint32_t kFxMeshGroupIdleFrames = 120;

uint32_t grow_to(uint32_t p_needed) {
	uint32_t c = kFxMeshMinCapacity;
	while (c < p_needed && c < (1u << 24)) {
		c <<= 1;
	}
	return c;
}

bool declares_probe_rows(const Ref<Material> &p_material) {
	const Ref<ShaderMaterial> m = p_material;
	if (m.is_null() || m->get_shader().is_null()) {
		return false;
	}
	return to_std(m->get_shader()->get_code())
					.find("instance uniform vec4 " + std::string(render::kObjectProbeInstance[0])) != std::string::npos;
}

bool declares_uniform(const Ref<Material> &p_material, const char *p_name) {
	if (const Ref<BaseMaterial3D> base = p_material; base.is_valid()) {
		return true;
	}
	const Ref<ShaderMaterial> m = p_material;
	if (m.is_null() || m->get_shader().is_null()) {
		return false;
	}
	return to_std(m->get_shader()->get_code()).find(p_name) != std::string::npos;
}

}

FxMeshes::~FxMeshes() {
	clear();
}

void FxMeshes::load(std::unique_ptr<render::EffectMeshSet> p_set) {
	set_ = std::move(p_set);
	stats_ = FxMeshStats{};
	notes_.clear();
	if (set_ != nullptr) {
		stats_.failed = uint32_t(set_->failed);
		notes_ = set_->notes;
	}
}

Ref<Shader> FxMeshes::program_shader(const render::GraphProgram &p_program) {
	Ref<Shader> &shader = program_shaders_[&p_program];
	if (shader.is_null()) {
		shader.instantiate();
		shader->set_code(to_godot(level_shader_code(p_program.translated.code)));
	}
	return shader;
}

bool FxMeshes::build(RID p_scenario, std::string *r_error) {
	clear();
	stats_.lit_surfaces = 0;
	stats_.light_pass_surfaces = 0;
	stats_.program_surfaces = 0;
	stats_.viewmodel_program_surfaces = 0;
	stats_.program_refused = 0;
	stats_.probe_groups = 0;
	stats_.probe_bound = 0;
	stats_.probe_no_slot = 0;
	stats_.probe_groups_max = 0;
	stats_.probe_bound_pushes = 0;
	stats_.probe_no_slot_pushes = 0;
	stats_.probe_row_pushes = 0;
	stats_.probe_sample_valid = false;
	stats_.probe_sample_nonzero = false;
	if (set_ == nullptr) {
		return true;
	}
	register_light_pass_globals();
	scenario_ = p_scenario;
	std::map<std::string, Ref<Texture2D>> textures;
	std::map<std::string, Ref<Cubemap>> cubes;
	Ref<Texture2D> zero;
	const auto zero_texture = [&]() -> Ref<Texture2D> {
		if (zero.is_null()) {
			PackedByteArray bytes;
			bytes.resize(4);
			bytes.fill(0);
			zero = ImageTexture::create_from_image(Image::create_from_data(1, 1, false, Image::FORMAT_RGBA8, bytes));
		}
		return zero;
	};
	const auto find_texture = [&](const std::string &p_name) -> Ref<Texture2D> {
		const auto it = textures.find(p_name);
		if (it != textures.end()) {
			return it->second;
		}
		const render::PreparedTexture *t = set_->texture(p_name);
		Ref<Texture2D> tex;
		if (t != nullptr) {
			tex = make_texture(*t);
		}
		textures[p_name] = tex;
		return tex;
	};
	const auto find_cube = [&](const std::string &p_name) -> Ref<Cubemap> {
		const auto it = cubes.find(p_name);
		if (it != cubes.end()) {
			return it->second;
		}
		const render::PreparedTexture *t = set_->texture(p_name);
		Ref<Cubemap> cube;
		if (t != nullptr) {
			cube = make_cubemap(*t);
		}
		cubes[p_name] = cube;
		return cube;
	};
	const auto program_material = [&](const render::LookMaterial &p_look, bool p_viewmodel) -> Ref<Material> {
		if (!p_look.graph) {
			return Ref<Material>();
		}
		const render::TranslatedProgram &program = p_look.graph->translated;
		Ref<ShaderMaterial> m;
		m.instantiate();
		m->set_shader(program_shader(*p_look.graph));
		for (size_t t = 0; t < program.textures.size() && t < p_look.graph_textures.size(); ++t) {
			const std::string &name = p_look.graph_textures[t];
			const String uniform = to_godot("t" + std::to_string(program.textures[t]));
			if (std::find(program.cubes.begin(), program.cubes.end(), program.textures[t]) != program.cubes.end()) {
				const Ref<Cubemap> cube = find_cube(name);
				if (cube.is_null()) {
					return Ref<Material>();
				}
				m->set_shader_parameter(uniform, cube);
				continue;
			}
			m->set_shader_parameter(uniform, name.empty() ? zero_texture() : find_texture(name));
		}
		for (size_t c = 0; c < program.constants.size() && c < p_look.graph_constants.size(); ++c) {
			const std::array<float, 4> &v = p_look.graph_constants[c];
			m->set_shader_parameter(to_godot(program.constants[c].uniform), Vector4(v[0], v[1], v[2], v[3]));
		}
		if (p_viewmodel) {
			// WHY: a first-person program without the viewmodel projection would draw at world fov and clip depth.
			if (program.code.find("fov_override") == std::string::npos ||
					program.code.find("z_clip_scale") == std::string::npos) {
				return Ref<Material>();
			}
			m->set_shader_parameter("fov_override", fp_fov_);
			m->set_shader_parameter("z_clip_scale", fp_z_clip_);
		}
		return m;
	};
	RenderingServer *rs = RenderingServer::get_singleton();
	for (const render::EffectMesh &m : set_->meshes) {
		std::vector<Ref<Material>> world;
		Drawn d;
		MaterialOptions fp;
		fp.viewmodel = true;
		fp.fov_override = fp_fov_;
		fp.z_clip_scale = fp_z_clip_;
		bool probe = false;
		for (const render::PreparedSurface &s : m.prepared.surfaces) {
			Ref<Material> w, f;
			if (s.material_index < m.materials.slots.size()) {
				const render::MaterialSlot &slot = m.materials.slots[s.material_index];
				const render::LookMaterial *look =
						s.material_index < m.looks.size() ? &m.looks[s.material_index] : nullptr;
				if (look != nullptr && look->blend == render::LookBlend::Blend && look->graph != nullptr && !look->glass) {
					const render::LookMaterial *viewmodel = look;
					if (s.material_index < m.viewmodel_looks.size() &&
							m.viewmodel_looks[s.material_index].graph != nullptr) {
						viewmodel = &m.viewmodel_looks[s.material_index];
					}
					w = program_material(*look, false);
					f = w.is_valid() ? program_material(*viewmodel, true) : Ref<Material>();
					if (w.is_valid() && f.is_valid()) {
						stats_.program_surfaces += 2;
						stats_.viewmodel_program_surfaces += 2;
					} else {
						++stats_.program_refused;
						w = Ref<Material>();
						f = Ref<Material>();
					}
				}
				if (w.is_null() && f.is_null()) {
					if (look == nullptr || look->blend != render::LookBlend::Blend) {
						SlotLook lit;
						lit.alpha_mode = look != nullptr && look->blend == render::LookBlend::AlphaTest ? 1 : 0;
						lit.double_sided = look != nullptr && look->double_sided;
						w = make_slot_look_material(look_shaders_, slot, !s.tangents.empty(), find_texture, lit);
						lit.viewmodel = true;
						lit.fov_override = fp.fov_override;
						lit.z_clip_scale = fp.z_clip_scale;
						f = make_slot_look_material(look_shaders_, slot, !s.tangents.empty(), find_texture, lit);
						stats_.lit_surfaces += 2;
						stats_.light_pass_surfaces +=
								(carries_light_pass(w) ? 1u : 0u) + (carries_light_pass(f) ? 1u : 0u);
					} else {
						// STAND-IN: a blended effect mesh outside the light pass draws with Godot's lighting, not its own
						// BF3 program's. Settle: the blended effect programs translated.
						const Ref<StandardMaterial3D> ws =
								make_standard_material(slot, !s.tangents.empty(), find_texture, MaterialOptions{});
						const Ref<StandardMaterial3D> fs =
								make_standard_material(slot, !s.tangents.empty(), find_texture, fp);
						apply_look_blend(ws, *look);
						apply_look_blend(fs, *look);
						w = ws;
						f = fs;
					}
				}
				probe = probe || declares_probe_rows(w) || declares_probe_rows(f);
			}
			world.push_back(w);
			d.first_person.push_back(f);
		}
		d.probe = probe;
		const render::PreparedSurface *first = m.prepared.surfaces.data();
		d.mesh = make_array_mesh(m.prepared, [&](const render::PreparedSurface &p_s) -> Ref<Material> {
			const size_t i = size_t(&p_s - first);
			return i < world.size() ? world[i] : Ref<Material>();
		});
		d.first_person_mesh = make_array_mesh(m.prepared, [&](const render::PreparedSurface &p_s) -> Ref<Material> {
			const size_t i = size_t(&p_s - first);
			return i < d.first_person.size() ? Ref<Material>(d.first_person[i]) : Ref<Material>();
		});
		if (d.mesh.is_null() || d.first_person_mesh.is_null()) {
			*r_error = "effect meshes: no mesh made for " + m.name;
			return false;
		}
		drawn_.emplace(m.name, std::move(d));
	}
	stats_.meshes = uint32_t(drawn_.size());
	return true;
}

void FxMeshes::set_first_person_projection(float p_fov_override, float p_z_clip_scale) {
	fp_fov_ = p_fov_override;
	fp_z_clip_ = p_z_clip_scale;
	for (auto &[name, d] : drawn_) {
		for (const Ref<Material> &m : d.first_person) {
			if (declares_uniform(m, "fov_override")) {
				set_fov_override(m, fp_fov_);
			}
			if (declares_uniform(m, "z_clip_scale")) {
				set_z_clip_scale(m, fp_z_clip_);
			}
		}
	}
}

void FxMeshes::upload(Group &r_group) {
	RenderingServer *rs = RenderingServer::get_singleton();
	PackedFloat32Array full;
	full.resize(int64_t(r_group.capacity) * int64_t(kFxMeshTransformFloats));
	std::memcpy(full.ptrw(), r_group.buffer.ptr(), size_t(r_group.count) * kFxMeshTransformFloats * sizeof(float));
	rs->multimesh_set_buffer(r_group.multimesh, full);
	rs->multimesh_set_visible_instances(r_group.multimesh, int32_t(r_group.count));
	if (!r_group.shown) {
		rs->instance_set_visible(r_group.instance, true);
		r_group.shown = true;
	}
}

void FxMeshes::draw(const fx::RenderPrep &p_prep) {
	for (auto &[key, g] : groups_) {
		g.count = 0;
		++g.idle;
	}
	stats_.drawn = 0;
	stats_.unknown = 0;
	const std::span<const fx::FxInstance> instances = p_prep.instances();
	RenderingServer *rs = RenderingServer::get_singleton();
	for (const fx::FxBatch &b : p_prep.batches()) {
		if (b.key.shader != fx::FxShaderClass::Mesh) {
			continue;
		}
		const uint8_t pass = b.key.pass == fx::FxPass::FirstPerson ? 1 : 0;
		for (uint32_t i = 0; i < b.instance_count; ++i) {
			const fx::FxInstance &in = instances[b.first_instance + i];
			const uint32_t row = uint32_t(in.custom[0]);
			const std::string *name = p_prep.row_mesh(row);
			const auto it = name != nullptr ? drawn_.find(*name) : drawn_.end();
			if (it == drawn_.end()) {
				++stats_.unknown;
				continue;
			}
			const fx::FxEmitterProbeRef ref = p_prep.emitter_probe(row);
			const GroupKey key{ &it->second, pass, ref.instance, ref.generation };
			Group &g = groups_[key];
			g.idle = 0;
			if (!g.multimesh.is_valid()) {
				g.multimesh = rs->multimesh_create();
				rs->multimesh_set_mesh(
						g.multimesh, (pass == 1 ? it->second.first_person_mesh : it->second.mesh)->get_rid());
				g.capacity = kFxMeshMinCapacity;
				rs->multimesh_allocate_data(
						g.multimesh, int32_t(g.capacity), RenderingServer::MULTIMESH_TRANSFORM_3D);
				rs->multimesh_set_visible_instances(g.multimesh, 0);
				g.buffer.resize(int64_t(g.capacity) * int64_t(kFxMeshTransformFloats));
				g.instance = rs->instance_create2(g.multimesh, scenario_);
				rs->instance_set_visible(g.instance, false);
				if (pass == 1) {
					rs->instance_geometry_set_cast_shadows_setting(
							g.instance, RenderingServer::SHADOW_CASTING_SETTING_OFF);
				}
			}
			if (int64_t(g.count + 1) * int64_t(kFxMeshTransformFloats) > g.buffer.size()) {
				g.capacity = grow_to(g.count + 1);
				rs->multimesh_allocate_data(
						g.multimesh, int32_t(g.capacity), RenderingServer::MULTIMESH_TRANSFORM_3D);
				g.buffer.resize(int64_t(g.capacity) * int64_t(kFxMeshTransformFloats));
			}
			std::memcpy(g.buffer.ptrw() + size_t(g.count) * kFxMeshTransformFloats, in.transform,
					kFxMeshTransformFloats * sizeof(float));
			++g.count;
			++stats_.drawn;
		}
	}
	for (auto it = groups_.begin(); it != groups_.end();) {
		Group &g = it->second;
		if (g.count > 0) {
			upload(g);
		} else if (g.shown) {
			rs->instance_set_visible(g.instance, false);
			rs->multimesh_set_visible_instances(g.multimesh, 0);
			g.shown = false;
		}
		if (g.count == 0 && g.idle > kFxMeshGroupIdleFrames) {
			if (g.instance.is_valid()) {
				rs->free_rid(g.instance);
			}
			if (g.multimesh.is_valid()) {
				rs->free_rid(g.multimesh);
			}
			it = groups_.erase(it);
		} else {
			++it;
		}
	}
	stats_.drawn_total += stats_.drawn;
	stats_.unknown_total += stats_.unknown;
}

// SOURCE: notes R22-EN-fxmesh K7 and its checker 6-7: each mesh batch entry resolves its emitter slot handle to the live
// 64-byte record pointer (or null); the probe-only draw sets the four rows R, G, B, O only when the pointer exists.
void FxMeshes::push_probe_rows(const ProbeRowsOf &p_rows_of) {
	RenderingServer *rs = RenderingServer::get_singleton();
	stats_.probe_groups = 0;
	stats_.probe_bound = 0;
	stats_.probe_no_slot = 0;
	for (auto &[key, g] : groups_) {
		if (g.count == 0 || !key.drawn->probe) {
			continue;
		}
		++stats_.probe_groups;
		render::ProbeRows rows{};
		const bool bound = p_rows_of(key.emitter_instance, key.emitter_generation, rows);
		if (bound) {
			++stats_.probe_bound;
			++stats_.probe_bound_pushes;
		} else {
			++stats_.probe_no_slot;
			++stats_.probe_no_slot_pushes;
		}
		std::array<float, 16> flat{};
		for (size_t c = 0; c < render::kObjectProbeInstance.size(); ++c) {
			const core::res::Vec4 &r = rows[c];
			flat[c * 4 + 0] = r[0];
			flat[c * 4 + 1] = r[1];
			flat[c * 4 + 2] = r[2];
			flat[c * 4 + 3] = r[3];
		}
		const core::res::Vec4 &o = rows[3];
		flat[12] = o[0];
		flat[13] = o[1];
		flat[14] = o[2];
		flat[15] = o[3];
		if (!g.has_pushed || g.pushed != flat) {
			for (size_t c = 0; c < render::kObjectProbeInstance.size(); ++c) {
				rs->instance_geometry_set_shader_parameter(g.instance,
						to_godot(std::string(render::kObjectProbeInstance[c])),
						Vector4(flat[c * 4 + 0], flat[c * 4 + 1], flat[c * 4 + 2], flat[c * 4 + 3]));
			}
			rs->instance_geometry_set_shader_parameter(g.instance,
					to_godot(std::string(render::kObjectProbeVisibilityInstance)),
					Vector4(flat[12], flat[13], flat[14], flat[15]));
			rs->instance_geometry_set_shader_parameter(g.instance,
					to_godot(std::string(render::kLightMapOffsetInstance)), Vector4(0.0f, 0.0f, 0.0f, 1.0f));
			g.pushed = flat;
			g.has_pushed = true;
			++stats_.probe_row_pushes;
		}
		const bool nonzero = std::any_of(flat.begin(), flat.end(), [](float p_v) { return p_v != 0.0f; });
		if (bound && (!stats_.probe_sample_valid || (!stats_.probe_sample_nonzero && nonzero))) {
			stats_.probe_sample_valid = true;
			stats_.probe_sample_nonzero = stats_.probe_sample_nonzero || nonzero;
			stats_.probe_sample_instance = key.emitter_instance;
			stats_.probe_sample_generation = key.emitter_generation;
			stats_.probe_sample_slot = flat;
			stats_.probe_sample_pushed = g.pushed;
		}
	}
	if (stats_.probe_groups > stats_.probe_groups_max) {
		stats_.probe_groups_max = stats_.probe_groups;
	}
}

void FxMeshes::hide() {
	RenderingServer *rs = RenderingServer::get_singleton();
	for (auto &[key, g] : groups_) {
		if (g.shown) {
			rs->instance_set_visible(g.instance, false);
			g.shown = false;
		}
		g.count = 0;
	}
	stats_.drawn = 0;
}

void FxMeshes::clear() {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr) {
		for (auto &[key, g] : groups_) {
			if (g.instance.is_valid()) {
				rs->free_rid(g.instance);
			}
			if (g.multimesh.is_valid()) {
				rs->free_rid(g.multimesh);
			}
		}
	}
	groups_.clear();
	drawn_.clear();
	program_shaders_.clear();
}

}
