#include "viewmodel.h"

#include "fp_camera.h"
#include "godot_util.h"
#include "look_material.h"
#include "render_bridge.h"
#include "vehicle_looks.h"

#include "bf3/host/presentation_events.h"
#include "bf3/host/presentation_weapon.h"
#include "bf3/render/look_materials.h"
#include "bf3/render/viewmodel_vault.h"
#include "bf3/sim/weapons/sim_time.h"
#include "bf3/sim/weapons/weapon_sim.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/skeleton3d.hpp>
#include <godot_cpp/classes/spot_light3d.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/math.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace bf3::godot_side {

using namespace godot;
namespace sw = bf3::sim::weapons;

static_assert(bf3::anim::kVmPhaseDeploying == uint8_t(sw::WeaponPhase::Deploying));

namespace {

Transform3D xform_to_godot(const bf3::anim::Xform &p_x) {
	return to_godot(p_x);
}

}

ViewmodelFrame viewmodel_frame_from(const bf3::host::PresentedWeapon &p_weapon, const Vector3 &p_eye, double p_yaw, double p_pitch, float p_dt, bool p_sprinting,
		float p_speed, float p_view_yaw_rate, float p_view_pitch_rate) {
	ViewmodelFrame f;
	f.time_s = p_weapon.time_s;
	f.dt = p_dt;
	f.phase = uint8_t(p_weapon.phase);
	f.phase_start_s = p_weapon.phase_start_s;
	f.phase_end_s = p_weapon.phase_end_s;
	f.magazine = p_weapon.magazine;
	f.zoomed = p_weapon.valid && p_weapon.zoomed;
	f.sprinting = p_sprinting;
	f.speed = p_speed;
	f.recoil_pitch_deg = p_weapon.recoil.pitch;
	f.recoil_yaw_deg = p_weapon.recoil.yaw;
	f.eye = p_eye;
	f.yaw = p_yaw;
	f.pitch = p_pitch;
	f.view_yaw_rate = p_view_yaw_rate;
	f.view_pitch_rate = p_view_pitch_rate;
	return f;
}

void viewmodel_cues_from(std::span<const bf3::present::PresentEvent> p_events, int32_t p_magazine, std::vector<bf3::anim::VmCue> &r_cues) {
	using Kind = bf3::anim::VmCue::Kind;
	r_cues.clear();
	for (const bf3::present::PresentEvent &e : p_events) {
		bf3::anim::VmCue c;
		c.time_s = sw::units_to_seconds(e.time);
		if (e.kind == bf3::host::PresentKind::OwnShot) {
			c.kind = Kind::Shot;
		} else if (e.kind == bf3::host::PresentKind::OwnTimed) {
			switch (e.id) {
				case sw::weapon_events::kDeployStarted:
					c.kind = Kind::DeployStarted;
					break;
				case sw::weapon_events::kDeployFinished:
					c.kind = Kind::DeployFinished;
					break;
				case sw::weapon_events::kReloadStarted:
					c.kind = Kind::ReloadStarted;
					c.empty_reload = p_magazine == 0;
					break;
				case sw::weapon_events::kReloadCommitted:
					c.kind = Kind::ReloadCommitted;
					break;
				case sw::weapon_events::kReloadFinished:
					c.kind = Kind::ReloadFinished;
					break;
				case sw::weapon_events::kReloadCancelled:
					c.kind = Kind::ReloadCancelled;
					break;
				case sw::weapon_events::kBoltStarted:
					c.kind = Kind::BoltStarted;
					break;
				case sw::weapon_events::kThrown:
					c.kind = Kind::Thrown;
					break;
				case sw::weapon_events::kHoldStarted:
					c.kind = Kind::HoldStarted;
					break;
				default:
					continue;
			}
		} else {
			continue;
		}
		r_cues.push_back(c);
	}
	std::stable_sort(r_cues.begin(), r_cues.end(), [](const bf3::anim::VmCue &p_a, const bf3::anim::VmCue &p_b) { return p_a.time_s < p_b.time_s; });
}

Bf3Viewmodel::Bf3Viewmodel() = default;
Bf3Viewmodel::~Bf3Viewmodel() = default;

void Bf3Viewmodel::_bind_methods() {}

size_t Bf3Viewmodel::item_count() const {
	return items_.size();
}

const bf3::render::ViewmodelItem *Bf3Viewmodel::current_item() const {
	return item_ >= 0 && size_t(item_) < items_.size() ? items_[size_t(item_)].item : nullptr;
}

std::vector<std::string> Bf3Viewmodel::visible_attachments() const {
	std::vector<std::string> out;
	if (item_ >= 0 && size_t(item_) < items_.size()) {
		for (const ItemNodes::Attachment &a : items_[size_t(item_)].attachments) {
			if (a.mesh != nullptr && a.mesh->is_visible()) {
				out.push_back(a.name);
			}
		}
	}
	return out;
}

ViewmodelLightNodes Bf3Viewmodel::light_nodes() const {
	ViewmodelLightNodes out;
	if (item_ < 0 || size_t(item_) >= items_.size()) {
		return out;
	}
	const ItemNodes &n = items_[size_t(item_)];
	for (const ItemNodes::Attachment &a : n.attachments) {
		out.toggled += a.light_toggle ? 1 : 0;
		out.toggled_shown += a.light_toggle && a.mesh != nullptr && a.mesh->is_visible() ? 1 : 0;
	}
	for (const ItemNodes::Light &l : n.lights) {
		++out.lights;
		out.lights_shown += l.node->is_visible() ? 1 : 0;
		out.lights_shadowed += l.node->has_shadow() ? 1 : 0;
	}
	return out;
}

// SOURCE: notes R17-EN-forward-programs F8, F9 and F3 with their checkers: a lens is a lit glass-family forward
// shader, a reticle an unlit blended surface (scope_hud, scope_hud_preset) on its own forward program.
SightSurfaces Bf3Viewmodel::sight_surfaces() const {
	SightSurfaces out;
	if (item_ < 0 || size_t(item_) >= items_.size() || set_ == nullptr) {
		return out;
	}
	const ItemNodes &n = items_[size_t(item_)];
	const bf3::render::ViewmodelSet *textures = n.set != nullptr ? n.set : set_;
	const std::optional<bf3::render::ViewmodelSight> &sight = n.item->sight;
	for (size_t a = 0; a < n.attachments.size() && a < n.item->attachments.size(); ++a) {
		const MeshInstance3D *mesh = n.attachments[a].mesh;
		if (!mesh->is_visible() || mesh->get_mesh().is_null()) {
			continue;
		}
		const bf3::render::ViewmodelAttachment &at = n.item->attachments[a];
		for (int32_t i = 0; i < mesh->get_mesh()->get_surface_count() &&
				size_t(i) < at.part.prepared.surfaces.size();
				++i) {
			const size_t slot = at.part.prepared.surfaces[size_t(i)].material_index;
			if (slot >= at.looks.size() || slot >= at.part.materials.slots.size()) {
				continue;
			}
			const bf3::render::ViewmodelSlotLook &look = at.looks[slot];
			if (!look.blend) {
				continue;
			}
			if (look.unlit) {
				if (!sight || sight->attachment != a) {
					continue;
				}
				++out.reticles;
				bool textured = textures != nullptr && !look.color_texture.empty() &&
						textures->texture(look.color_texture, look.color_role) != nullptr;
				const std::string diffuse = at.part.materials.slots[slot].texture("Diffuse");
				textured = textured ||
						(textures != nullptr && !diffuse.empty() &&
								textures->texture(diffuse, bf3::render::TextureRole::Color) != nullptr);
				out.reticles_textured += textured ? 1u : 0u;
				out.reticle_programs += look.program && look.program->graph ? 1u : 0u;
				continue;
			}
			if (look.program && look.program->graph) {
				++out.lens_programs;
			} else {
				++out.lenses;
			}
		}
	}
	return out;
}

namespace {

std::optional<Vector3> project_px(const Camera3D *p_camera, float p_fov_deg, const Vector3 &p_world) {
	const Vector3 eye = p_camera->get_global_transform().affine_inverse().xform(p_world);
	if (eye.z >= 0.0f || p_fov_deg <= 0.0f) {
		return std::nullopt;
	}
	const real_t height = p_camera->get_viewport()->get_visible_rect().size.y;
	const real_t focal = height * 0.5f / real_t(std::tan(Math::deg_to_rad(double(p_fov_deg)) * 0.5));
	return Vector3(eye.x / -eye.z * focal, -eye.y / -eye.z * focal, focal / -eye.z);
}

}

std::optional<Vector2> Bf3Viewmodel::sight_offset_px(const Camera3D *p_camera) const {
	if (p_camera == nullptr || item_ < 0 || size_t(item_) >= items_.size()) {
		return std::nullopt;
	}
	const ItemNodes &n = items_[size_t(item_)];
	const std::optional<bf3::render::ViewmodelSight> &s = n.item->sight;
	if (!s || s->attachment >= n.attachments.size() || !n.attachments[s->attachment].mesh->is_visible()) {
		return std::nullopt;
	}
	const std::optional<Vector3> px = project_px(p_camera, viewmodel_fov_,
			n.attachments[s->attachment].mesh->get_global_transform().xform(to_godot(s->local)));
	return px ? std::optional<Vector2>(Vector2(px->x, px->y)) : std::nullopt;
}

std::vector<SightMark> Bf3Viewmodel::sight_marks(const Camera3D *p_camera) const {
	std::vector<SightMark> out;
	if (p_camera == nullptr || item_ < 0 || size_t(item_) >= items_.size()) {
		return out;
	}
	const ItemNodes &n = items_[size_t(item_)];
	const std::optional<bf3::render::ViewmodelSight> &s = n.item->sight;
	if (!s || s->attachment >= n.item->attachments.size()) {
		return out;
	}
	const std::string &socket = n.item->attachments[s->attachment].socket_unlock;
	for (size_t a = 0; a < n.attachments.size() && a < n.item->attachments.size(); ++a) {
		const bf3::render::ViewmodelAttachment &at = n.item->attachments[a];
		if (at.socket_unlock != socket || !n.attachments[a].mesh->is_visible()) {
			continue;
		}
		const Transform3D xform = n.attachments[a].mesh->get_global_transform();
		const Ref<Mesh> drawn = n.attachments[a].mesh->get_mesh();
		const bool one_to_one =
				drawn.is_valid() && size_t(drawn->get_surface_count()) == at.part.prepared.surfaces.size();
		for (size_t si = 0; si < at.part.prepared.surfaces.size(); ++si) {
			const bf3::render::PreparedSurface &sf = at.part.prepared.surfaces[si];
			if (sf.material_index >= at.looks.size() || !at.looks[sf.material_index].blend ||
					!at.looks[sf.material_index].unlit || sf.vertex_count() == 0) {
				continue;
			}
			const Vector3 centre = xform.xform(Vector3((sf.aabb_min.x + sf.aabb_max.x) * 0.5f,
					(sf.aabb_min.y + sf.aabb_max.y) * 0.5f, (sf.aabb_min.z + sf.aabb_max.z) * 0.5f));
			const std::optional<Vector3> px = project_px(p_camera, viewmodel_fov_, centre);
			if (!px) {
				continue;
			}
			SightMark m;
			m.mesh = at.part.mesh;
			m.centre = Vector2(px->x, px->y);
			m.tint = at.looks[sf.material_index].tint;
			m.blend = at.looks[sf.material_index].blend_mode;
			m.inner_px = std::numeric_limits<float>::max();
			const bool colours = sf.colors.size() >= 4 * sf.vertex_count();
			const Ref<BaseMaterial3D> mat =
					one_to_one ? Ref<BaseMaterial3D>(drawn->surface_get_material(int32_t(si))) : Ref<BaseMaterial3D>();
			const bool program_colour = at.looks[sf.material_index].program &&
					at.looks[sf.material_index].program->graph &&
					at.looks[sf.material_index].program->graph->translated.code.find("COLOR.") != std::string::npos;
			m.vertex_colour = colours &&
					((mat.is_valid() && mat->get_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR)) || program_colour);
			for (size_t k = 0; k < sf.vertex_count(); ++k) {
				const Vector3 v =
						xform.xform(Vector3(sf.positions[3 * k], sf.positions[3 * k + 1], sf.positions[3 * k + 2]));
				const float r = float((v - centre).length() * px->z);
				const float colour = colours ? float(sf.colors[4 * k]) / 255.0f : 1.0f;
				if (r < m.inner_px) {
					m.inner_px = r;
					m.colour_inner = colour;
				}
				if (r > m.outer_px) {
					m.outer_px = r;
					m.colour_outer = colour;
				}
			}
			out.push_back(m);
		}
	}
	return out;
}

namespace {

struct SetTextures {
	const bf3::render::ViewmodelSet *set = nullptr;
	LookShaders *looks = nullptr;
	std::map<std::string, Ref<Texture2D>> made;
	std::map<std::pair<std::string, bf3::render::TextureRole>, Ref<Texture2D>> made_roles;

	Ref<Texture2D> find(const std::string &p_name) {
		const auto it = made.find(p_name);
		if (it != made.end()) {
			return it->second;
		}
		const bf3::render::PreparedTexture *t = set->texture(p_name);
		Ref<Texture2D> tex;
		if (t != nullptr) {
			tex = make_texture(*t);
		}
		made[p_name] = tex;
		return tex;
	}

	Ref<Texture2D> find(const std::string &p_name, bf3::render::TextureRole p_role) {
		const auto it = made_roles.find({ p_name, p_role });
		if (it != made_roles.end()) {
			return it->second;
		}
		const bf3::render::PreparedTexture *t = set->texture(p_name, p_role);
		Ref<Texture2D> tex;
		if (t != nullptr) {
			tex = make_texture(*t);
		}
		made_roles[{ p_name, p_role }] = tex;
		return tex;
	}

	std::map<std::string, Ref<Texture>> cubes;
	std::unique_ptr<VehicleLooks> programs;

	VehicleLooks &program_looks() {
		if (!programs) {
			programs = std::make_unique<VehicleLooks>(
					[this](const std::string &p_name) { return find(p_name, bf3::render::TextureRole::Data); },
					[this](const std::string &p_name) {
						Ref<Texture> &cube = cubes[p_name];
						const bf3::render::PreparedTexture *t = set->texture(p_name, bf3::render::TextureRole::Data);
						if (cube.is_null() && t != nullptr) {
							cube = make_cubemap(*t);
						}
						return cube;
					});
		}
		return *programs;
	}
};

void apply_blend_look(
		const Ref<StandardMaterial3D> &p_m, const bf3::render::ViewmodelSlotLook &p_look, SetTextures &r_textures) {
	using bf3::render::ViewmodelBlend;
	if (!p_look.color_texture.empty()) {
		if (const Ref<Texture2D> t = r_textures.find(p_look.color_texture, p_look.color_role); t.is_valid()) {
			p_m->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, t);
		}
	}
	p_m->set_albedo(Color(p_look.tint[0], p_look.tint[1], p_look.tint[2], p_look.tint[3]));
	p_m->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
	p_m->set_blend_mode(p_look.blend_mode == ViewmodelBlend::Add	? BaseMaterial3D::BLEND_MODE_ADD
					: p_look.blend_mode == ViewmodelBlend::Multiply ? BaseMaterial3D::BLEND_MODE_MUL
																	: BaseMaterial3D::BLEND_MODE_MIX);
	if (p_look.unlit) {
		p_m->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	}
	p_m->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, bf3::render::viewmodel_slot_vertex_colour(p_look));
}

SpotLight3D *make_weapon_light(
		Skeleton3D *p_skeleton, const bf3::render::WeaponSocketLight &p_light, SetTextures &r_textures) {
	const bf3::core::level::SpotLight &l = p_light.light;
	SpotLight3D *node = memnew(SpotLight3D);
	node->set_name(to_godot(p_light.socket_unlock.substr(p_light.socket_unlock.rfind('/') + 1)));
	node->set_color(Color(l.color[0], l.color[1], l.color[2]));
	// INFERRED: energy is the data's Intensity with an inverse-square falloff to Radius; AttenuationOffset is not
	// applied. Settle: a note on the spot light's intensity and falloff law.
	node->set_param(Light3D::PARAM_ENERGY, l.intensity);
	node->set_param(Light3D::PARAM_ATTENUATION, 2.0f);
	node->set_param(Light3D::PARAM_RANGE, l.radius);
	node->set_param(Light3D::PARAM_SPOT_ANGLE, bf3::render::spot_light_half_angle_deg(l));
	node->set_param(Light3D::PARAM_SPECULAR, l.specular ? 1.0f : 0.0f);
	node->set_shadow(false);
	if (!l.texture.empty()) {
		if (const Ref<Texture2D> t = r_textures.find(l.texture, bf3::render::TextureRole::Color); t.is_valid()) {
			node->set_projector(t);
		}
	}
	node->set_visible(false);
	p_skeleton->add_child(node);
	return node;
}

MeshInstance3D *make_part_mesh(Skeleton3D *p_skeleton, const bf3::render::ViewmodelPart &p_part,
		const std::vector<bf3::render::ViewmodelSlotLook> &p_looks, std::vector<Ref<Material>> &r_materials,
		SetTextures &r_textures) {
	MaterialOptions options;
	options.viewmodel = true;
	options.fov_override = 55.0f;
	const auto find_texture = [&](const std::string &p_name) { return r_textures.find(p_name); };
	std::map<uint32_t, Ref<Material>> materials;
	std::map<uint32_t, Ref<Material>> glow_materials;
	const auto glow_material = [&](const bf3::render::PreparedSurface &p_s) -> Ref<Material> {
		if (p_s.material_index >= p_looks.size() || p_s.material_index >= p_part.materials.slots.size()) {
			return Ref<Material>();
		}
		const bf3::render::ViewmodelSlotLook &look = p_looks[p_s.material_index];
		if (!look.glow || !look.glow->graph) {
			return Ref<Material>();
		}
		Ref<Material> &g = glow_materials[p_s.material_index];
		if (g.is_null()) {
			// SOURCE: notes R21-EN-forward32 B4 and checker 17, 23: the pass-5 additive glow is a second unshaded
			// unfogged draw, depth-write off, cull from the solution flag, drawn after opaque and before the glass.
			g = r_textures.program_looks().material(*look.glow, p_part.materials.slots[p_s.material_index], !p_s.tangents.empty());
			if (g.is_valid()) {
				set_fov_override(g, options.fov_override);
				set_z_clip_scale(g, options.z_clip_scale);
				// INFERRED: Godot sorts transparent materials by render priority; -1 draws the glow before the
				// priority-0 forward glass. Settle: the transparent list's sort order read.
				g->set_render_priority(-1);
				r_materials.push_back(g);
			}
		}
		return g;
	};
	const Ref<ArrayMesh> mesh =
			make_array_mesh(p_part.prepared, [&](const bf3::render::PreparedSurface &p_s) -> Ref<Material> {
				if (p_s.material_index >= p_part.materials.slots.size()) {
					return Ref<Material>();
				}
				Ref<Material> &m = materials[p_s.material_index];
				if (m.is_null()) {
					const bf3::render::MaterialSlot &slot = p_part.materials.slots[p_s.material_index];
					const bf3::render::ViewmodelSlotLook *look =
							p_s.material_index < p_looks.size() ? &p_looks[p_s.material_index] : nullptr;
					if (look != nullptr && look->blend && look->program) {
						m = r_textures.program_looks().material(*look->program, slot, !p_s.tangents.empty());
						set_fov_override(m, options.fov_override);
						set_z_clip_scale(m, options.z_clip_scale);
					} else if (look == nullptr || !look->blend) {
						SlotLook lit;
						lit.alpha_mode = look != nullptr && look->alpha_test ? 1 : 0;
						lit.double_sided = look != nullptr && look->double_sided;
						lit.viewmodel = true;
						lit.fov_override = options.fov_override;
						lit.z_clip_scale = options.z_clip_scale;
						lit.alpha_cut = bf3::render::kViewmodelAlphaScissor;
						lit.no_specular = look != nullptr && look->no_specular;
						m = make_slot_look_material(*r_textures.looks, slot, !p_s.tangents.empty(), find_texture, lit);
					}
					if (m.is_null() && look != nullptr && look->blend) {
						// STAND-IN: a blended slot whose program did not translate draws Godot's material.
						// Settle: its weapon program translated and drawn.
						const Ref<StandardMaterial3D> blended =
								make_standard_material(slot, !p_s.tangents.empty(), find_texture, options);
						if (look->alpha_test) {
							blended->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA_SCISSOR);
							blended->set_alpha_scissor_threshold(bf3::render::kViewmodelAlphaScissor);
						}
						if (look->double_sided) {
							blended->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
						}
						apply_blend_look(blended, *look, r_textures);
						if (look->no_specular) {
							blended->set_specular(0.0f);
						}
						m = blended;
					}
					r_materials.push_back(m);
				}
				return m;
			}, glow_material);
	MeshInstance3D *mi = memnew(MeshInstance3D);
	mi->set_name(to_godot(p_part.mesh.substr(p_part.mesh.rfind('/') + 1)));
	mi->set_mesh(mesh);
	// WHY: the bind-pose bounds miss the animated, fov-overridden mesh, so a box around the camera keeps it drawn.
	mi->set_custom_aabb(AABB(Vector3(-3, -1, -3), Vector3(6, 4, 6)));
	mi->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
	p_skeleton->add_child(mi);
	mi->set_skeleton_path(NodePath(".."));
	return mi;
}
}

bool Bf3Viewmodel::build(const bf3::render::ViewmodelSet &p_set, const bf3::anim::ViewmodelTuning &p_tuning) {
	if (p_set.items.empty() || p_set.rig.find("CameraJoint") < 0) {
		return false;
	}
	set_ = &p_set;
	tuning_ = p_tuning;
	camera_joint_ = p_set.rig.find("CameraJoint");
	skeleton_ = make_skeleton(p_set.rig);
	skeleton_->set_name("ViewmodelRig");
	add_child(skeleton_);
	SetTextures textures{ &p_set, &look_shaders_, {} };
	arms_ = make_part_mesh(skeleton_, p_set.arms, p_set.arms_looks, arms_materials_, textures);
	add_item_nodes(p_set);
	arms_->set_visible(false);
	return true;
}

int Bf3Viewmodel::add_items(const bf3::render::ViewmodelSet &p_set) {
	if (!set_ || p_set.items.empty() || p_set.rig.size() != set_->rig.size() || p_set.arms.mesh != set_->arms.mesh) {
		return -1;
	}
	const int first = int(items_.size());
	add_item_nodes(p_set);
	return first;
}

bool Bf3Viewmodel::optic_hides_weapon() const {
	return item_ >= 0 && size_t(item_) < items_.size() && items_[size_t(item_)].item->sight &&
			items_[size_t(item_)].item->sight->hides_weapon;
}

bool Bf3Viewmodel::weapon_drawn() const {
	return item_ >= 0 && size_t(item_) < items_.size() && items_[size_t(item_)].weapon != nullptr &&
			items_[size_t(item_)].weapon->is_visible();
}

void Bf3Viewmodel::add_item_nodes(const bf3::render::ViewmodelSet &p_set) {
	SetTextures textures{ &p_set, &look_shaders_, {} };
	for (const bf3::render::ViewmodelItem &it : p_set.items) {
		ItemNodes &n = items_.emplace_back();
		n.item = &it;
		// WHY: picked accessories arrive in catalog sets with their own decoded textures, not the base team set.
		n.set = &p_set;
		n.skin = make_skin(it.binds.binds());
		n.weapon = make_part_mesh(skeleton_, it.weapon, it.weapon_looks, n.materials, textures);
		n.weapon->set_skin(n.skin);
		n.weapon->set_visible(false);
		n.refs = bf3::render::viewmodel_clip_refs(it);
		for (const bf3::render::ViewmodelAttachment &a : it.attachments) {
			ItemNodes::Attachment na;
			na.mesh = make_part_mesh(skeleton_, a.part, a.looks, n.materials, textures);
			na.mesh->set_visible(false);
			na.bone = a.rig_bone;
			na.xform = to_godot(a.transform);
			na.hip = a.hip;
			na.zoom = a.zoom;
			na.skinned = a.skinned;
			na.light_toggle = a.light_toggle;
			na.name = a.socket_unlock + " " + a.part.mesh;
			na.scope = bf3::render::viewmodel_scope_part(it, a);
			if (a.skinned) {
				na.mesh->set_skin(n.skin);
			}
			n.attachments.push_back(na);
		}
		for (const bf3::render::ViewmodelLight &l : it.lights) {
			if (l.rig_bone >= 0) {
				n.lights.push_back({ make_weapon_light(skeleton_, l.socket, textures), l.rig_bone,
						to_godot(l.socket.transform), &l.socket.light });
			}
		}
	}
}

void Bf3Viewmodel::select_item(int p_index) {
	if (!set_) {
		return;
	}
	if (item_ >= 0 && size_t(item_) < items_.size()) {
		items_[size_t(item_)].weapon->set_visible(false);
		for (const ItemNodes::Attachment &a : items_[size_t(item_)].attachments) {
			a.mesh->set_visible(false);
		}
		for (const ItemNodes::Light &l : items_[size_t(item_)].lights) {
			l.node->set_visible(false);
		}
	}
	item_ = p_index >= 0 && size_t(p_index) < items_.size() ? p_index : -1;
	ads_.reset();
	ads_frame_ = bf3::anim::AdsFrame{};
	output_ = bf3::anim::ViewmodelOutput{};
	zoom_mesh_ = false;
	scope_only_ = false;
	if (item_ < 0) {
		arms_->set_visible(false);
		animator_.reset();
		return;
	}
	ItemNodes &n = items_[size_t(item_)];
	n.weapon->set_visible(true);
	arms_->set_skin(n.skin);
	arms_->set_visible(true);
	animator_ = std::make_unique<bf3::anim::ViewmodelAnimator>(set_->rig, n.refs, tuning_);
	if (!has_user_arg("no-locomotion")) {
		animator_->set_locomotion(bf3::render::viewmodel_locomotion(*n.item));
	}
	animator_->set_throw_flow(n.item->throw_flow);
	animator_->set_vault(bf3::render::viewmodel_vault(set_->rig, *n.item));
	animator_->set_hand_reach(set_->hand_reach);
	ads_params_ = bf3::render::viewmodel_ads_params(*n.item, tuning_);
	viewmodel_fov_ = -1;
	set_viewmodel_fov(ads_params_.render_fov);
}

void Bf3Viewmodel::refresh_vault() {
	if (set_ && animator_ && item_ >= 0 && size_t(item_) < items_.size()) {
		animator_->set_vault(bf3::render::viewmodel_vault(set_->rig, *items_[size_t(item_)].item));
	}
}

void Bf3Viewmodel::set_tuning(const bf3::anim::ViewmodelTuning &p_tuning) {
	tuning_ = p_tuning;
	select_item(item_);
}

void Bf3Viewmodel::set_viewmodel_fov(float p_fov) {
	if (std::fabs(p_fov - viewmodel_fov_) < 1e-5f) {
		return;
	}
	viewmodel_fov_ = p_fov;
	for (const Ref<Material> &m : arms_materials_) {
		set_fov_override(m, p_fov);
	}
	if (item_ >= 0) {
		for (const Ref<Material> &m : items_[size_t(item_)].materials) {
			set_fov_override(m, p_fov);
		}
	}
}

// SOURCE: notes R21-EN-charaxes D1, D2, D5: the 1p-only record with a null probe is the current weapon-slot mesh,
// which openBF3 draws as the item's weapon mesh apart from the arms and attachments.
RID Bf3Viewmodel::current_weapon_instance() const {
	if (item_ < 0 || size_t(item_) >= items_.size() || items_[size_t(item_)].weapon == nullptr) {
		return RID();
	}
	return items_[size_t(item_)].weapon->get_instance();
}

float Bf3Viewmodel::applied_weapon_fov() const {
	if (item_ < 0 || items_[size_t(item_)].materials.empty()) {
		return 0.0f;
	}
	return fov_override_of(items_[size_t(item_)].materials.front());
}

size_t Bf3Viewmodel::alpha_scissor_materials(int p_item) const {
	if (p_item < 0 || size_t(p_item) >= items_.size()) {
		return 0;
	}
	size_t n = 0;
	for (const Ref<Material> &m : items_[size_t(p_item)].materials) {
		n += alpha_scissored(m) ? 1 : 0;
	}
	return n;
}

SurfaceLighting Bf3Viewmodel::surface_lighting() const {
	SurfaceLighting out;
	const auto count = [&](const std::vector<Ref<Material>> &p_materials) {
		for (const Ref<Material> &m : p_materials) {
			const Ref<BaseMaterial3D> base = m;
			if ((base.is_valid() && base->get_transparency() == BaseMaterial3D::TRANSPARENCY_ALPHA) ||
					draws_forward_program(m)) {
				continue;
			}
			++out.surfaces;
			out.light_pass += carries_light_pass(m) ? 1u : 0u;
			out.object_probe += takes_object_probe(m) ? 1u : 0u;
		}
	};
	count(arms_materials_);
	for (const ItemNodes &n : items_) {
		count(n.materials);
	}
	return out;
}

float Bf3Viewmodel::applied_arms_fov() const {
	return arms_materials_.empty() ? 0.0f : fov_override_of(arms_materials_.front());
}

void Bf3Viewmodel::present(const ViewmodelFrame &p_frame, std::span<const bf3::anim::VmCue> p_cues, Camera3D *p_camera) {
	if (!set_ || item_ < 0 || size_t(item_) >= items_.size() || !animator_) {
		return;
	}
	const uint64_t t0 = Time::get_singleton()->get_ticks_usec();

	ads_allowed_ = bf3::anim::ads_allowed(p_frame.phase, p_frame.sprinting);
	ads_frame_ =
			ads_.step(bf3::anim::with_hip_fov(ads_params_, hip_fov_deg_), p_frame.zoomed && ads_allowed_, p_frame.dt);

	bf3::anim::ViewmodelFrameInput in;
	in.time_s = p_frame.time_s;
	in.dt = p_frame.dt;
	in.phase = p_frame.phase;
	in.phase_start_s = p_frame.phase_start_s;
	in.phase_end_s = p_frame.phase_end_s;
	in.ads = ads_frame_.blend;
	in.speed = p_frame.speed;
	in.grounded = p_frame.grounded;
	in.sprinting = p_frame.sprinting;
	in.view_yaw_rate = p_frame.view_yaw_rate;
	in.view_pitch_rate = p_frame.view_pitch_rate;
	in.switch_back = p_frame.switch_back;
	in.vault = p_frame.vault;
	in.vault_seconds = p_frame.vault_seconds;
	// SOURCE: notes R16-WH-lag B (the LagData by IsZoomed, isSupported and the weapon type's bit).
	const ItemNodes &selected = items_[size_t(item_)];
	const bf3::render::ViewmodelSet *item_set = selected.set;
	in.lag = item_set != nullptr && item_set->lag_table
			? item_set->lag_table->pick(ads_frame_.zoomed, p_frame.supported, selected.item->lag_weapon_type)
			: nullptr;
	animator_->step(in, p_cues, pose_, output_);
	bf3::anim::model_pose(set_->rig, pose_, model_);

	ViewEffects fx;
	fx.world_fov_deg = world_fov();
	fx.recoil_pitch_deg = p_frame.recoil_pitch_deg;
	fx.recoil_yaw_deg = p_frame.recoil_yaw_deg;
	fx.kick_pitch_deg = output_.camera_recoil_pitch_deg;
	fx.kick_yaw_deg = output_.camera_recoil_yaw_deg;
	fx.shake_pitch_rad = p_frame.shake_pitch_rad;
	fx.shake_yaw_rad = p_frame.shake_yaw_rad;
	fx.shake_roll_rad = p_frame.shake_roll_rad;
	apply_view_effects(p_camera, p_frame.eye, p_frame.yaw, p_frame.pitch, fx);

	// INFERRED: the CameraJoint frame looks down +Z and a Godot camera down -Z, so it turns 180 degrees about Y.
	// Settle: a research or note fact on the CameraJoint's view axis.
	const Transform3D turn(Basis(Vector3(0, 1, 0), real_t(Math::PI)), Vector3());
	if (p_camera != nullptr && output_.vault_clip != bf3::anim::kNoVaultAnim) {
		p_camera->set_global_transform(p_camera->get_global_transform() * turn * xform_to_godot(output_.camera_offset) *
				turn.affine_inverse());
	}
	const Transform3D cam = p_camera ? p_camera->get_global_transform() : Transform3D();
	const Transform3D joint = xform_to_godot(model_[size_t(camera_joint_)]);
	Transform3D sight;
	if (const std::optional<bf3::render::ViewmodelSight> &s = items_[size_t(item_)].item->sight) {
		// INFERRED: the sight's centre at ZoomIdle's first frame moves onto the camera axis in x and y with the ADS blend,
		// as WeaponZoomedOffsetY's sign and per-weapon ratio do not fit it. Settle: a note on the 1p ADS alignment.
		sight.origin = Vector3(-s->at_zoom_pose.x, -s->at_zoom_pose.y, 0.0f) * ads_frame_.blend;
	}
	skeleton_->set_global_transform(
			cam * xform_to_godot(output_.weapon_offset) * turn * sight * joint.affine_inverse());
	for (size_t b = 0; b < pose_.joints.size() && b < size_t(skeleton_->get_bone_count()); ++b) {
		skeleton_->set_bone_pose_rotation(int32_t(b), to_godot(pose_.joints[b].q));
		skeleton_->set_bone_pose_position(int32_t(b), to_godot(pose_.joints[b].t));
	}

	const ItemNodes &shown = items_[size_t(item_)];
	zoom_mesh_ = bf3::render::viewmodel_zoom_mesh_shown(zoom_mesh_, ads_frame_.blend, *shown.item);
	scope_only_ = zoom_mesh_ && optic_hides_weapon();
	// STAND-IN: the arms hide with the rifle behind a frame-filling scope, as they share its lens; the data hides only the
	// rifle. Settle: retail footage of a sniper scope at full ADS.
	arms_->set_visible(!scope_only_);
	shown.weapon->set_visible(!scope_only_);
	for (const ItemNodes::Attachment &a : shown.attachments) {
		const bool on = (zoom_mesh_ ? a.zoom : a.hip) && (!scope_only_ || a.scope) &&
				(weapon_light_ || !a.light_toggle) && (a.skinned || (a.bone >= 0 && size_t(a.bone) < model_.size()));
		a.mesh->set_visible(on);
		if (on && !a.skinned) {
			a.mesh->set_transform(xform_to_godot(model_[size_t(a.bone)]) * a.xform);
		}
	}
	for (const ItemNodes::Light &l : shown.lights) {
		const bool on = weapon_light_ && size_t(l.bone) < model_.size();
		l.node->set_visible(on);
		l.node->set_shadow(on && bf3::render::spot_light_shadow_eligible(shadow_settings_, *l.light));
		if (on) {
			l.node->set_transform(xform_to_godot(model_[size_t(l.bone)]) * l.xform);
		}
	}
	set_viewmodel_fov(ads_frame_.viewmodel_fov);
	last_present_us_ = double(Time::get_singleton()->get_ticks_usec() - t0);
}

}
