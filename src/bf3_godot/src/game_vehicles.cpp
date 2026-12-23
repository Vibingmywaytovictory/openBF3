#include "game_vehicles.h"
#include "dynamic_probes.h"

#include "game_fx.h"
#include "godot_util.h"
#include "render_bridge.h"
#include "vehicle_looks.h"
#include "viewmodel_muzzle.h"

#include "bf3/host/level_load.h"
#include "bf3/host/vehicle_hud_flow.h"
#include "bf3/present/vehicle_wheels.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/viewmodel_set.h"

#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/skeleton3d.hpp>
#include <godot_cpp/classes/skin.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>

using namespace godot;

namespace bf3::godot_side {

namespace {

Vector3 to_vector(const core::Vec3 &p_v) {
	return Vector3(p_v[0], p_v[1], p_v[2]);
}

Transform3D godot_transform(const core::Transform &p_t) {
	return Transform3D(Basis(to_vector(p_t.right), to_vector(p_t.up), to_vector(p_t.forward)), to_vector(p_t.trans));
}

core::Vec3 to_core(const Vector3 &p_v) {
	return core::Vec3{ p_v.x, p_v.y, p_v.z };
}

core::Transform core_transform(const Transform3D &p_t) {
	return core::Transform{ to_core(p_t.basis.get_column(0)), to_core(p_t.basis.get_column(1)),
		to_core(p_t.basis.get_column(2)), to_core(p_t.origin) };
}

void apply_blended_look(const Ref<StandardMaterial3D> &p_m, const render::LookMaterial &p_look,
		const std::function<Ref<Texture2D>(const std::string &)> &p_find_texture) {
	if (p_look.double_sided) {
		p_m->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
	}
	p_m->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
	if (p_m->get_texture(BaseMaterial3D::TEXTURE_ALBEDO).is_null() && p_look.color &&
			p_look.color->channel == render::kLookUv0) {
		if (const Ref<Texture2D> colour = p_find_texture(p_look.color->name); colour.is_valid()) {
			p_m->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, colour);
			p_m->set_albedo(Color(1, 1, 1));
			p_m->set_uv1_scale(Vector3(p_look.color->scale, p_look.color->scale, 1.0f));
		}
	}
	const render::ViewmodelBlend mode = render::viewmodel_blend_of(p_look.solution_blend.value_or(0));
	p_m->set_blend_mode(mode == render::ViewmodelBlend::Add	   ? BaseMaterial3D::BLEND_MODE_ADD
					: mode == render::ViewmodelBlend::Multiply ? BaseMaterial3D::BLEND_MODE_MUL
															   : BaseMaterial3D::BLEND_MODE_MIX);
}

constexpr uint64_t kWreckSeed = 0x77726563u;

void free_node(uint64_t p_id) {
	if (Node *node = Object::cast_to<Node>(ObjectDB::get_instance(p_id))) {
		node->queue_free();
	}
}

}

Transform3D vehicle_body_transform(const sim::VehicleModel &p_model, const host::PresentedVehiclePose &p_pose) {
	const Basis basis(
			Quaternion(p_pose.rotation[0], p_pose.rotation[1], p_pose.rotation[2], p_pose.rotation[3]).normalized());
	return Transform3D(basis, to_vector(p_pose.com_position) - basis.xform(to_vector(p_model.center_of_mass)));
}

Transform3D vehicle_wheel_transform(const sim::VehicleWheelModel &p_wheel, const host::PresentedVehiclePose &p_pose,
		size_t p_index, const Transform3D &p_rest) {
	return godot_transform(present::wheel_part_frame(p_wheel, p_pose.wheel_steer[p_index], p_pose.wheel_angle[p_index],
			p_pose.suspension_length[p_index], core_transform(p_rest)));
}

void GameVehicles::step_skinned(Shown &r_shown, const host::PresentedVehicle &p_vehicle,
		const host::PresentedVehiclePose &p_pose, const Transform3D &p_body, uint64_t p_now_ns) {
	if (r_shown.skinned.empty()) {
		return;
	}
	if (r_shown.last_ns == 0) {
		r_shown.last_ns = p_now_ns;
	}
	const double delta_s = p_now_ns > r_shown.last_ns ? double(p_now_ns - r_shown.last_ns) * 1e-9 : 0.0;
	const float dt = float(std::clamp(delta_s, 0.0, 0.1));
	r_shown.last_ns = p_now_ns;
	for (SkinnedRuntime &rt : r_shown.skinned) {
		Skeleton3D *skel = Object::cast_to<Skeleton3D>(ObjectDB::get_instance(rt.skeleton_id));
		if (skel == nullptr) {
			continue;
		}
		if (rt.track) {
			const size_t count = std::min<size_t>(p_vehicle.wheel_count, p_vehicle.wheel_spin.size());
			const std::span<const float> spin(p_vehicle.wheel_spin.data(), count);
			const std::span<const float> susp(p_pose.suspension_length.data(),
					std::min<size_t>(p_vehicle.wheel_count, p_pose.suspension_length.size()));
			rt.track_rig.step(spin, susp, dt);
			++stats_.track_scroll_steps;
			stats_.track_phase = rt.track_rig.scroll().phase;
			const std::vector<core::Transform> &local = rt.track_rig.local_pose();
			for (size_t b = 0; b < local.size() && b < size_t(skel->get_bone_count()); ++b) {
				const Transform3D t = godot_transform(local[b]);
				skel->set_bone_pose_position(int32_t(b), t.origin);
				skel->set_bone_pose_rotation(int32_t(b), t.basis.get_rotation_quaternion());
			}
			// INFERRED: the untraced shader/UV binding is applied as a uv_offset uniform along V on the fallback look
			// shader and translated track graph programs. Settle: the retail track shader's UV channel and scroll axis.
			for (const Ref<ShaderMaterial> &m : rt.scroll_materials) {
				if (m.is_valid()) {
					m->set_shader_parameter("uv_offset", Vector2(0.0f, rt.track_rig.scroll().phase));
				}
			}
		} else {
			const core::Transform mesh_world = core_transform(p_body * godot_transform(rt.def.model_transform));
			rt.bone_rig.step(mesh_world, dt);
			const size_t bones = std::min(rt.bone_rig.bone_count(), size_t(skel->get_bone_count()));
			for (size_t b = 0; b < bones; ++b) {
				const Transform3D t = godot_transform(rt.bone_rig.local(b));
				skel->set_bone_pose_position(int32_t(b), t.origin);
				skel->set_bone_pose_rotation(int32_t(b), t.basis.get_rotation_quaternion());
			}
			++stats_.skinned_steps;
		}
	}
}

void GameVehicles::probe_parts(render::ProbeSlotHandle p_slot, const Node3D &p_node) {
	for (int32_t c = 0; c < p_node.get_child_count(); ++c) {
		if (const MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(p_node.get_child(c))) {
			probes_->bind(p_slot, mi->get_instance());
		}
		if (const Node3D *child_node = Object::cast_to<Node3D>(p_node.get_child(c))) {
			probe_parts(p_slot, *child_node);
		}
	}
}

void GameVehicles::release_probe(render::ProbeSlotHandle &r_slot) {
	if (probes_ != nullptr) {
		probes_->release(r_slot);
	}
	r_slot = render::kNoProbeSlot;
}

GameVehicles::~GameVehicles() {
	if (root_ == nullptr) {
		return;
	}
	if (Node3D *root = Object::cast_to<Node3D>(ObjectDB::get_instance(root_id_))) {
		if (root->is_inside_tree()) {
			root->queue_free();
		} else {
			memdelete(root);
		}
	}
}

core::Status GameVehicles::load(const GameLoadInputs &p_in) {
	if (p_in.db == nullptr || p_in.db->level == nullptr || p_in.shared == nullptr || p_in.shared->vehicles == nullptr) {
		return core::make_error("vehicles: no level database or level vehicles");
	}
	level_ = p_in.shared->vehicles;
	std::vector<render::VehicleMeshSpec> specs;
	for (const host::LevelVehicleKind &k : level_->kinds) {
		specs.push_back(render::VehicleMeshSpec{ k.blueprint, k.mesh, k.component_meshes, k.skinned_meshes });
	}
	for (const host::LevelVehicleKind &k : level_->kinds) {
		const std::optional<core::gameplay::VehicleWreckDef> &w = k.damage_visuals.wreck;
		if (w && !w->mesh.empty() && std::none_of(specs.begin(), specs.end(), [&](const render::VehicleMeshSpec &p_s) {
				return p_s.blueprint == w->blueprint;
			})) {
			specs.push_back(render::VehicleMeshSpec{ w->blueprint, w->mesh, {} });
		}
	}
	std::optional<render::LookEnvState> look;
	if (p_in.db->world != nullptr) {
		core::Result<render::LookEnvironment> env =
				render::read_look_environment(p_in.db->level->db(), *p_in.db->world);
		if (env) {
			look = std::move(env->base);
		}
	}
	core::Result<std::unique_ptr<render::VehicleMeshSet>> set = render::load_vehicle_meshes(
			p_in.db->level->db(), p_in.db->level->mount(), specs, p_in.cache, look ? &*look : nullptr);
	if (!set) {
		return set.error();
	}
	set_ = std::move(*set);
	stats_.kinds = uint32_t(level_->kinds.size());
	stats_.wreck_kinds = uint32_t(set_->kinds.size() - std::min(set_->kinds.size(), level_->kinds.size()));
	return core::Status::success();
}

bool GameVehicles::build(Node3D *p_parent, std::string *r_error) {
	if (set_ == nullptr || level_ == nullptr || p_parent == nullptr) {
		*r_error = "vehicles: not loaded";
		return false;
	}
	std::map<std::string, Ref<Texture2D>> textures;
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
	std::map<std::string, Ref<Texture>> cubes;
	const auto find_cube = [&](const std::string &p_name) -> Ref<Texture> {
		const auto it = cubes.find(p_name);
		if (it != cubes.end()) {
			return it->second;
		}
		const render::PreparedTexture *t = set_->texture(p_name);
		Ref<Texture> cube;
		if (t != nullptr) {
			cube = make_cubemap(*t);
		}
		cubes[p_name] = cube;
		return cube;
	};
	VehicleLooks vehicle_looks(find_texture, find_cube);
	const auto make_parts = [&](const render::VehicleMeshKind *mk, const std::vector<int8_t> &wheel_of,
									const host::LevelVehicleKind *p_kind, std::vector<Part> &r_parts) {
		for (size_t p = 0; p < mk->parts.size(); ++p) {
			const render::VehicleMeshPart &part = mk->parts[p];
			const render::MeshMaterials &slots = mk->materials[mk->part_mesh[p]];
			const std::vector<render::LookMaterial> &looks = mk->looks[mk->part_mesh[p]];
			const int8_t wheel = p < wheel_of.size() ? wheel_of[p] : int8_t(-1);
			const int turret = p_kind != nullptr && p_kind->armament != nullptr
					? present::part_turret(
							  p_kind->part_turrets, p_kind->component_mesh_turrets, mk->part_mesh[p], part.part)
					: -1;
			const int8_t rides =
					turret >= 0 && size_t(turret) < p_kind->armament->turrets.size() ? int8_t(turret) : int8_t(-1);
			if (part.skinned) {
				r_parts.push_back(Part{ Ref<ArrayMesh>(), wheel, Transform3D(), rides, true });
				++stats_.skinned_parts;
				continue;
			}
			render::PreparedMesh drawn = part.prepared;
			std::erase_if(drawn.surfaces, [&](const render::PreparedSurface &p_s) {
				return p_s.material_index < looks.size() && !looks[p_s.material_index].drawn;
			});
			std::vector<Ref<Material>> materials;
			for (const render::PreparedSurface &s : drawn.surfaces) {
				Ref<Material> m;
				if (s.material_index < slots.slots.size()) {
					const render::MaterialSlot &slot = slots.slots[s.material_index];
					const render::LookMaterial *look =
							s.material_index < looks.size() ? &looks[s.material_index] : nullptr;
					if (look != nullptr) {
						m = vehicle_looks.material(*look, slot, !s.tangents.empty());
						stats_.glass_surfaces += look->glass ? 1u : 0u;
					} else {
						// WHY: a slot without a look has no program, so it draws the L1 look's object-probe code,
						// which reads the vehicle's probe slot as the programs do.
						m = vehicle_looks.slot_material(slot, !s.tangents.empty());
					}
					// STAND-IN: a blended surface outside the light pass draws with Godot's lighting and sky ambient,
					// not its own BF3 program's. Settle: the blended vehicle programs translated.
					if (m.is_null()) {
						Ref<StandardMaterial3D> standard =
								make_standard_material(slot, !s.tangents.empty(), find_texture, MaterialOptions{});
						apply_blended_look(standard, *look, find_texture);
						m = standard;
						++stats_.blended_surfaces;
					} else {
						++stats_.lit_surfaces;
						stats_.forward_surfaces += look != nullptr && look->graph && look->shader_transparent ? 1u : 0u;
						stats_.light_pass_surfaces += carries_light_pass(m) ? 1u : 0u;
						stats_.object_probe_surfaces += takes_object_probe(m) ? 1u : 0u;
					}
				}
				materials.push_back(m);
			}
			const bool unheld = p_kind != nullptr && mk->part_mesh[p] == 0 &&
					std::find(p_kind->unheld_parts.begin(), p_kind->unheld_parts.end(), part.part) !=
							p_kind->unheld_parts.end();
			stats_.unheld_parts += unheld ? 1u : 0u;
			if (drawn.surfaces.empty() || unheld) {
				r_parts.push_back(Part{ Ref<ArrayMesh>(), wheel, Transform3D(), rides });
				continue;
			}
			const render::PreparedSurface *first = drawn.surfaces.data();
			Ref<ArrayMesh> mesh = make_array_mesh(drawn, [&](const render::PreparedSurface &p_s) -> Ref<Material> {
				const size_t i = size_t(&p_s - first);
				return i < materials.size() ? materials[i] : Ref<Material>();
			});
			if (mesh.is_null()) {
				*r_error = "vehicles: no mesh made for part " + std::to_string(part.part) + " of " + mk->mesh;
				return false;
			}
			const Transform3D rest = godot_transform(part.rest) * godot_transform(part.part_transform);
			r_parts.push_back(Part{ mesh, wheel, rest, rides });
			++stats_.parts;
			stats_.turret_parts += rides >= 0 ? 1u : 0u;
		}
		return true;
	};
	const auto make_skinned = [&](const render::VehicleMeshKind *mk, Kind &r_kind) {
		for (const render::VehicleSkinnedMeshKind &s : mk->skinned) {
			SkinnedKind out;
			out.mesh_index = s.mesh_index;
			out.track = s.def.track;
			out.def = s.def;
			out.skeleton_def = s.skeleton_def;
			out.rig = s.rig;
			out.binds = s.binds;
			render::PreparedMesh drawn = s.prepared;
			const render::MeshMaterials &slots = mk->materials[s.mesh_index];
			const std::vector<render::LookMaterial> &looks = mk->looks[s.mesh_index];
			std::erase_if(drawn.surfaces, [&](const render::PreparedSurface &p_s) {
				return p_s.material_index < looks.size() && !looks[p_s.material_index].drawn;
			});
			std::vector<Ref<Material>> materials;
			uint32_t scroll = 0;
			for (const render::PreparedSurface &surface : drawn.surfaces) {
				Ref<Material> m;
				if (surface.material_index < slots.slots.size()) {
					const render::MaterialSlot &slot = slots.slots[surface.material_index];
					const render::LookMaterial *look =
							surface.material_index < looks.size() ? &looks[surface.material_index] : nullptr;
					if (look != nullptr) {
						m = vehicle_looks.material(*look, slot, !surface.tangents.empty());
						stats_.glass_surfaces += look->glass ? 1u : 0u;
					} else {
						m = vehicle_looks.slot_material(slot, !surface.tangents.empty());
					}
					if (m.is_null()) {
						Ref<StandardMaterial3D> standard =
								make_standard_material(slot, !surface.tangents.empty(), find_texture, MaterialOptions{});
						apply_blended_look(standard, *look, find_texture);
						m = standard;
						++stats_.blended_surfaces;
					} else {
						++stats_.lit_surfaces;
						stats_.forward_surfaces += look != nullptr && look->graph && look->shader_transparent ? 1u : 0u;
						stats_.light_pass_surfaces += carries_light_pass(m) ? 1u : 0u;
						stats_.object_probe_surfaces += takes_object_probe(m) ? 1u : 0u;
						if (const Ref<ShaderMaterial> sm = m; sm.is_valid() && sm->get_shader().is_valid()) {
							scroll += out.track &&
											to_std(sm->get_shader()->get_code()).find("uv_offset") != std::string::npos
									? 1u
									: 0u;
						}
					}
				}
				materials.push_back(m);
			}
			const render::PreparedSurface *first = drawn.surfaces.data();
			out.mesh = make_array_mesh(drawn, [&](const render::PreparedSurface &p_s) -> Ref<Material> {
				const size_t i = size_t(&p_s - first);
				return i < materials.size() ? materials[i] : Ref<Material>();
			});
			if (out.mesh.is_null()) {
				*r_error = "vehicles: no skinned mesh made for " + s.def.mesh;
				return false;
			}
			out.scroll_surfaces = scroll;
			stats_.skeleton_bones += uint32_t(s.skeleton_def.local_pose.size());
			r_kind.skinned.push_back(std::move(out));
		}
		return true;
	};
	kinds_.assign(level_->kinds.size(), Kind{});
	std::vector<core::gameplay::VehicleDamageVisualsDef> visuals;
	for (size_t k = 0; k < level_->kinds.size(); ++k) {
		const render::VehicleMeshKind *mk = set_->kind(level_->kinds[k].blueprint);
		if (mk == nullptr) {
			*r_error = "vehicles: no mesh loaded for " + level_->kinds[k].blueprint;
			return false;
		}
		const sim::VehicleModel &model = *level_->kinds[k].model;
		std::vector<render::VehicleWheelRest> wheels;
		for (size_t w = 0; w < model.wheel_count; ++w) {
			wheels.push_back(render::VehicleWheelRest{ model.wheels[w].data_centre, model.wheels[w].radius });
		}
		const std::vector<int8_t> wheel_of = render::vehicle_wheel_parts(*mk, wheels);
		for (const int8_t w : wheel_of) {
			stats_.wheel_parts += w >= 0 ? 1u : 0u;
		}
		if (!make_parts(mk, wheel_of, &level_->kinds[k], kinds_[k].parts)) {
			return false;
		}
		if (!make_skinned(mk, kinds_[k])) {
			return false;
		}
		visuals.push_back(level_->kinds[k].damage_visuals);
		const std::optional<core::gameplay::VehicleWreckDef> &wreck = level_->kinds[k].damage_visuals.wreck;
		if (!wreck || wrecks_.count(wreck->blueprint) != 0) {
			continue;
		}
		const render::VehicleMeshKind *wk = set_->kind(wreck->blueprint);
		if (wk == nullptr) {
			*r_error = "vehicles: no wreck mesh loaded for " + wreck->blueprint;
			return false;
		}
		if (!make_parts(wk, {}, nullptr, wrecks_[wreck->blueprint])) {
			return false;
		}
	}
	damage_fx_.emplace(std::move(visuals));
	set_->textures.clear();
	set_->textures.shrink_to_fit();
	for (render::VehicleMeshKind &kind : set_->kinds) {
		for (render::VehicleMeshPart &part : kind.parts) {
			part.prepared = render::PreparedMesh{};
		}
	}
	stats_.program_materials = vehicle_looks.program_materials();
	stats_.look_materials = vehicle_looks.look_materials();
	root_ = memnew(Node3D);
	root_->set_name("Vehicles");
	p_parent->add_child(root_);
	root_id_ = root_->get_instance_id();
	return true;
}

void GameVehicles::step(
		const host::PresentationFrame &p_frame, uint64_t p_now_ns, uint8_t p_own_slot, Bf3GameFx *p_fx) {
	own_.reset();
	seated_.clear();
	wreck_sources_.clear();
	if (root_ == nullptr || ObjectDB::get_instance(root_id_) == nullptr || level_ == nullptr) {
		return;
	}
	const double render_ticks = host::present_render_ticks(p_frame, p_now_ns);
	const double own_ticks = double(p_frame.tick) - 1.0 + host::present_own_fraction(p_frame, p_now_ns);
	std::set<uint16_t> live;
	std::vector<present::VehicleFxSight> sights;
	std::map<uint16_t, std::pair<Transform3D, Vector3>> placed;
	stats_.unknown = 0;
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		if (v.spawner >= level_->spawners.size()) {
			++stats_.unknown;
			continue;
		}
		const uint16_t kind = level_->spawners[v.spawner].kind;
		const sim::VehicleModel &model = *level_->kinds[kind].model;
		const std::optional<host::PresentedSeat> own_seat = host::vehicle_seat_of(std::span(&v, 1), p_own_slot);
		const host::PresentedVehiclePose pose = host::vehicle_pose_at(v, own_seat ? own_ticks : render_ticks);
		const Transform3D body = vehicle_body_transform(model, pose);
		const host::VehicleWreckSight wreck = wrecked_.see(v);
		sights.push_back(present::VehicleFxSight{ v.spawner, v.generation, kind, v.health, wreck.hidden,
				wreck.explosion, host::vehicle_engine_running(v), host::vehicle_boosting(v) });
		if (const std::optional<core::gameplay::VehicleWreckDef> &wd = level_->kinds[kind].damage_visuals.wreck) {
			sights.back().wreck_lifetime =
					core::gameplay::effective_wreck_lifetime(*wd, level_->spawners[v.spawner].wreck_duration);
		}
		placed[v.spawner] = { body, to_vector(v.linear_velocity) };
		if (wreck.explosion) {
			++stats_.wrecks;
			// INFERRED: the wreck's explosion source sits at the body origin, where its DetonationEffect starts.
			// Settle: where the vehicle's Explosion entity is spawned.
			if (const std::optional<render::TreeInfluence> source = tree_explosion_source(level_->kinds[kind].explosion,
						core::Vec3{ float(body.origin.x), float(body.origin.y), float(body.origin.z) })) {
				wreck_sources_.push_back(*source);
			}
			if (p_fx != nullptr && !level_->kinds[kind].explosion_effect.empty() &&
					!p_fx->start_effect(level_->kinds[kind].explosion_effect, to_fx_transform(body))) {
				++stats_.fx_failures;
			}
		}
		if (wreck.hidden) {
			continue;
		}
		std::vector<Transform3D> turrets;
		if (const std::shared_ptr<const sim::vehicles::VehicleArmament> &armament = level_->kinds[kind].armament) {
			const std::array<float, net::kMaxVehicleTurrets> &angle =
					v.predicted != 0 ? v.turret_angle : pose.turret_angle;
			const size_t angles = std::min<size_t>(v.turret_count, angle.size());
			for (const core::Transform &o :
					present::turret_offsets(*armament, std::span<const float>(angle.data(), angles))) {
				turrets.push_back(godot_transform(o));
			}
		}
		const host::LevelVehicleKind &seats = level_->kinds[kind];
		for (size_t s = 0; s < v.seat_count && s < seats.seat_defs.size(); ++s) {
			const core::gameplay::VehicleSeatDef &seat = seats.seat_defs[s];
			const uint8_t slot = v.occupants[s];
			if (slot == net::kNoVehicleOccupant || slot == p_own_slot || !seat.shows_soldier) {
				continue;
			}
			// STAND-IN: an entry on a turret keeps its rest frame. Settle: carry the entry on its turret.
			seated_.push_back(SeatedSoldierRoot{ slot, body * godot_transform(seat.transform) });
		}
		if (own_seat) {
			const Vector3 forward = body.basis.get_column(2);
			own_ = OwnVehicleSeat{ v.spawner, own_seat->seat, kind, body, std::atan2(forward.x, forward.z),
				to_vector(v.linear_velocity), turrets };
		}
		live.insert(v.spawner);
		Shown &shown = shown_[v.spawner];
		Node3D *node = Object::cast_to<Node3D>(ObjectDB::get_instance(shown.node_id));
		if (node != nullptr && shown.kind != kind) {
			release_probe(shown.probe);
			free_node(shown.node_id);
			node = nullptr;
		}
		if (node == nullptr) {
			node = memnew(Node3D);
			root_->add_child(node);
			shown.node_id = node->get_instance_id();
			shown.kind = kind;
			shown.part_ids.clear();
			shown.skinned.clear();
			for (const Part &part : kinds_[kind].parts) {
				if (part.skinned) {
					shown.part_ids.push_back(0);
					continue;
				}
				MeshInstance3D *mi = memnew(MeshInstance3D);
				mi->set_mesh(part.mesh);
				mi->set_transform(part.rest);
				node->add_child(mi);
				shown.part_ids.push_back(mi->get_instance_id());
			}
			// SOURCE: notes R23-VG-parts A2/C1/C3 and its checker C1/C2/C3/C5: each skinned component binds its
			// SkeletonAsset; bones are per-vehicle nodes driven by the fake physics and track rules.
			for (const SkinnedKind &sk : kinds_[kind].skinned) {
				Skeleton3D *skel = make_skeleton(sk.rig);
				skel->set_transform(godot_transform(sk.def.model_transform));
				node->add_child(skel);
				MeshInstance3D *mi = memnew(MeshInstance3D);
				mi->set_mesh(sk.mesh);
				mi->set_skin(make_skin(sk.binds.binds()));
				mi->set_skeleton_path(NodePath(".."));
				skel->add_child(mi);
				SkinnedRuntime runtime;
				runtime.def = sk.def;
				runtime.track = sk.track;
				runtime.skeleton_id = skel->get_instance_id();
				runtime.mesh_id = mi->get_instance_id();
				if (sk.track) {
					runtime.track_rig = present::VehicleTrackRig(sk.skeleton_def, sk.def);
					for (int32_t s = 0; s < sk.mesh->get_surface_count(); ++s) {
						const Ref<ShaderMaterial> base = sk.mesh->surface_get_material(s);
						if (base.is_null() || base->get_shader().is_null() ||
								to_std(base->get_shader()->get_code()).find("uv_offset") == std::string::npos) {
							continue;
						}
						const Ref<Resource> duplicated = base->duplicate();
						const Ref<ShaderMaterial> copy = duplicated;
						if (copy.is_valid()) {
							mi->set_surface_override_material(s, copy);
							runtime.scroll_materials.push_back(copy);
						}
					}
				} else {
					runtime.bone_rig = present::VehicleBoneRig(sk.skeleton_def, sk.def.bone_fake_physics);
				}
				shown.skinned.push_back(std::move(runtime));
			}
			++stats_.created;
		}
		shown.generation = v.generation;
		node->set_transform(body);
		// SOURCE: notes R17-EN-dynprobe-owners O2 and its checker K4: one slot per vehicle at its transform origin, set
		// again on every transform change; every part draws with it.
		if (probes_ != nullptr && probes_->on()) {
			const core::Vec3 origin{ float(body.origin.x), float(body.origin.y), float(body.origin.z) };
			if (shown.probe == render::kNoProbeSlot) {
				shown.probe = probes_->allocate(origin, ProbeOwner::Vehicle);
				shown.probe_at = body;
				probe_parts(shown.probe, *node);
			} else if (shown.probe_at != body) {
				probes_->set_position(shown.probe, origin);
				shown.probe_at = body;
			}
		}
		const std::vector<Part> &parts = kinds_[kind].parts;
		for (size_t p = 0; p < parts.size() && p < shown.part_ids.size(); ++p) {
			if (parts[p].turret >= 0 && size_t(parts[p].turret) < turrets.size()) {
				if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(shown.part_ids[p]))) {
					mi->set_transform(turrets[size_t(parts[p].turret)] * parts[p].rest);
				}
				continue;
			}
			if (parts[p].wheel < 0 || size_t(parts[p].wheel) >= v.wheel_count) {
				continue;
			}
			if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(shown.part_ids[p]))) {
				mi->set_transform(vehicle_wheel_transform(
						model.wheels[size_t(parts[p].wheel)], pose, size_t(parts[p].wheel), parts[p].rest));
			}
		}
		step_skinned(shown, v, pose, body, p_now_ns);
		show_parts(v.spawner);
	}
	for (auto it = shown_.begin(); it != shown_.end();) {
		if (live.count(it->first) != 0) {
			++it;
			continue;
		}
		release_probe(it->second.probe);
		free_node(it->second.node_id);
		++stats_.freed;
		it = shown_.erase(it);
	}
	stats_.shown = uint32_t(shown_.size());
	if (p_fx != nullptr && damage_fx_) {
		present_damage(sights, placed, double(p_now_ns) * 1e-9, *p_fx);
	}
}

void GameVehicles::present_damage(std::span<const present::VehicleFxSight> p_sights,
		const std::map<uint16_t, std::pair<Transform3D, Vector3>> &p_placed, double p_now_s, Bf3GameFx &r_fx) {
	std::vector<present::VehicleFxCommand> commands;
	damage_fx_->step(p_sights, p_now_s, kWreckSeed, commands);
	const auto start = [&](const std::string &p_effect, const Transform3D &p_at) -> std::optional<fx::EffectHandle> {
		core::Result<fx::EffectHandle> h = r_fx.start_effect(p_effect, to_fx_transform(p_at));
		if (!h) {
			++stats_.fx_failures;
			return std::nullopt;
		}
		return *h;
	};
	for (const present::VehicleFxCommand &c : commands) {
		const core::gameplay::VehicleDamageVisualsDef &def = level_->kinds[c.kind].damage_visuals;
		const auto at = p_placed.find(c.spawner);
		const Transform3D body = at != p_placed.end() ? at->second.first : Transform3D();
		const std::pair<uint16_t, uint16_t> key{ c.spawner, c.effect };
		switch (c.op) {
			case present::VehicleFxOp::StartDamage:
				if (const Transform3D local = godot_transform(def.damage[c.effect].transform);
						const std::optional<fx::EffectHandle> h = start(def.damage[c.effect].effect, body * local)) {
					damage_effects_[key] = DamageEffect{ *h, local };
					++stats_.damage_starts;
				}
				break;
			case present::VehicleFxOp::StopDamage:
				if (const auto it = damage_effects_.find(key); it != damage_effects_.end()) {
					r_fx.stop_effect(it->second.handle);
					damage_effects_.erase(it);
					++stats_.damage_stops;
				}
				break;
			case present::VehicleFxOp::StartEngine:
				if (const Transform3D local = godot_transform(def.engine[c.effect].transform);
						const std::optional<fx::EffectHandle> h = start(def.engine[c.effect].effect, body * local)) {
					engine_effects_[key] = DamageEffect{ *h, local };
					++stats_.engine_starts;
				}
				break;
			case present::VehicleFxOp::StopEngine:
				if (const auto it = engine_effects_.find(key); it != engine_effects_.end()) {
					r_fx.stop_effect(it->second.handle);
					engine_effects_.erase(it);
					++stats_.engine_stops;
				}
				break;
			case present::VehicleFxOp::StartWreck: {
				// STAND-IN: the wreck is the wreck mesh carried by the wire body's transform through the wreck def
				// transform, with no banger spawn impulse or loose-part physics. Settle: those banger behaviours simulated.
				Husk husk{ c.spawner, c.generation, 0, body * godot_transform(def.wreck->transform), {} };
				Node3D *node = memnew(Node3D);
				root_->add_child(node);
				node->set_transform(husk.at);
				for (const Part &part : wrecks_[def.wreck->blueprint]) {
					MeshInstance3D *mi = memnew(MeshInstance3D);
					mi->set_mesh(part.mesh);
					mi->set_transform(part.rest);
					node->add_child(mi);
				}
				husk.node_id = node->get_instance_id();
				// SOURCE: notes R17-EN-dynprobe-owners O6 and checker K8: a banger's slot is at its local box's centre.
				// INFERRED: the wreck is a banger whose box is its parts' meshes at rest. Settle: the class, traced.
				if (probes_ != nullptr && probes_->on()) {
					AABB box;
					bool any = false;
					for (const Part &part : wrecks_[def.wreck->blueprint]) {
						if (part.mesh.is_valid()) {
							const AABB b = part.rest.xform(part.mesh->get_aabb());
							box = any ? box.merge(b) : b;
							any = true;
						}
					}
					const Vector3 at = husk.at.xform(box.get_center());
					husk.probe = probes_->allocate({ float(at.x), float(at.y), float(at.z) }, ProbeOwner::Wreck);
					probe_parts(husk.probe, *node);
				}
				husks_.push_back(std::move(husk));
				++stats_.husks;
				break;
			}
			case present::VehicleFxOp::StartWreckEffect:
				for (Husk &h : husks_) {
					if (h.spawner == c.spawner && h.generation == c.generation) {
						const core::gameplay::VehicleWreckEffectDef &e = def.wreck->effects[c.effect];
						if (const std::optional<fx::EffectHandle> started =
										start(e.effect, h.at * godot_transform(e.transform))) {
							h.effects.push_back(*started);
							++stats_.husk_effects;
						}
					}
				}
				break;
			case present::VehicleFxOp::EndWreck:
				for (auto it = husks_.begin(); it != husks_.end();) {
					if (it->spawner != c.spawner || it->generation != c.generation) {
						++it;
						continue;
					}
					for (const fx::EffectHandle e : it->effects) {
						r_fx.stop_effect(e);
					}
					release_probe(it->probe);
					free_node(it->node_id);
					it = husks_.erase(it);
				}
				break;
		}
	}
	for (Husk &husk : husks_) {
		const auto at = p_placed.find(husk.spawner);
		if (at == p_placed.end() || husk.spawner >= level_->spawners.size()) {
			continue;
		}
		const uint16_t kind = level_->spawners[husk.spawner].kind;
		const std::optional<core::gameplay::VehicleWreckDef> &wreck = level_->kinds[kind].damage_visuals.wreck;
		if (wreck && (wreck->transform.trans[0] != 0.0f || wreck->transform.trans[1] != 0.0f ||
							wreck->transform.trans[2] != 0.0f || wreck->transform.right != core::Vec3{ 1, 0, 0 } ||
							wreck->transform.up != core::Vec3{ 0, 1, 0 } ||
							wreck->transform.forward != core::Vec3{ 0, 0, 1 })) {
			husk.at = at->second.first * godot_transform(wreck->transform);
		} else {
			husk.at = at->second.first;
		}
		if (Node3D *node = Object::cast_to<Node3D>(ObjectDB::get_instance(husk.node_id))) {
			node->set_transform(husk.at);
		}
	}
	for (const std::map<std::pair<uint16_t, uint16_t>, DamageEffect> *effects :
			{ &damage_effects_, &engine_effects_ }) {
		for (const auto &[key, effect] : *effects) {
			const auto at = p_placed.find(key.first);
			if (at == p_placed.end()) {
				continue;
			}
			const Vector3 v = at->second.second;
			r_fx.move_effect(
					effect.handle, to_fx_transform(at->second.first * effect.local), fx::Vec3{ v.x, v.y, v.z });
		}
	}
	stats_.damage_live = uint32_t(damage_effects_.size());
	stats_.engine_live = uint32_t(engine_effects_.size());
	stats_.husks_live = uint32_t(husks_.size());
}

uint32_t GameVehicles::engine_effects(uint16_t p_spawner) const {
	return uint32_t(std::count_if(engine_effects_.begin(), engine_effects_.end(),
			[p_spawner](const auto &p_e) { return p_e.first.first == p_spawner; }));
}

// SOURCE: notes R12-U-seat A2 checker (the CITV yaw part hidden on the client while the remote gunner's first-person
// camera is the local player's camera; a hidden turret part hides the turrets it carries).
void GameVehicles::show_parts(uint16_t p_spawner) {
	const auto it = shown_.find(p_spawner);
	if (it == shown_.end() || level_ == nullptr || it->second.kind >= level_->kinds.size()) {
		return;
	}
	const host::LevelVehicleKind &kind = level_->kinds[it->second.kind];
	if (kind.camera_turret_switches.empty()) {
		return;
	}
	const int camera = own_camera_ && own_ && own_->spawner == p_spawner && own_camera_->first == p_spawner
			? own_camera_->second
			: -1;
	const size_t turrets = kind.armament != nullptr ? kind.armament->turrets.size() : 0;
	std::vector<bool> hidden(turrets, false);
	for (const core::gameplay::VehicleCameraTurretSwitch &s : kind.camera_turret_switches) {
		if (s.turret >= 0 && size_t(s.turret) < turrets && (s.camera == camera) == s.hidden_while_active) {
			hidden[size_t(s.turret)] = true;
		}
	}
	for (size_t t = 0; t < turrets; ++t) {
		for (int up = kind.armament->turrets[t].parent; up >= 0 && size_t(up) < turrets && !hidden[t];
				up = kind.armament->turrets[size_t(up)].parent) {
			hidden[t] = hidden[size_t(up)];
		}
	}
	const std::vector<Part> &parts = kinds_[it->second.kind].parts;
	for (size_t p = 0; p < parts.size() && p < it->second.part_ids.size(); ++p) {
		if (parts[p].turret < 0 || size_t(parts[p].turret) >= turrets) {
			continue;
		}
		if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(it->second.part_ids[p]))) {
			mi->set_visible(!hidden[size_t(parts[p].turret)]);
		}
	}
}

std::optional<GameVehicleView> GameVehicles::view(uint16_t p_spawner) const {
	const auto it = shown_.find(p_spawner);
	if (it == shown_.end()) {
		return std::nullopt;
	}
	const Node3D *node = Object::cast_to<Node3D>(ObjectDB::get_instance(it->second.node_id));
	if (node == nullptr) {
		return std::nullopt;
	}
	GameVehicleView v;
	v.in_tree = node->is_inside_tree();
	v.visible = v.in_tree && node->is_visible_in_tree();
	v.parts = int32_t(it->second.part_ids.size());
	v.body = node->get_transform();
	const std::vector<Part> &parts = kinds_[it->second.kind].parts;
	for (size_t p = 0; p < parts.size() && p < it->second.part_ids.size(); ++p) {
		if (parts[p].turret >= 0) {
			if (const MeshInstance3D *mi = parts[p].mesh.is_valid()
							? Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(it->second.part_ids[p]))
							: nullptr) {
				v.turret_parts.push_back(
						GameVehicleTurretPart{ parts[p].turret, parts[p].rest, mi->get_transform(), mi->is_visible() });
			}
			continue;
		}
		if (parts[p].wheel < 0) {
			continue;
		}
		if (const MeshInstance3D *mi =
						Object::cast_to<MeshInstance3D>(ObjectDB::get_instance(it->second.part_ids[p]))) {
			v.wheels.push_back(mi->get_transform());
		}
	}
	return v;
}

}

namespace bf3::godot_side {

VehicleSeatView GameVehicles::seat_view(const OwnVehicleSeat &p_seat, uint32_t p_camera, float p_yaw, float p_pitch,
		float p_fov_deg, bool p_zoom, double p_dt, const sim::CollisionWorld *p_world) {
	VehicleSeatView out;
	out.fov_deg = p_fov_deg;
	out.left_yaw = out.right_yaw = sim::kPi;
	out.up_pitch = out.down_pitch = 0.5f * sim::kPi;
	if (level_ == nullptr || p_seat.kind >= level_->kinds.size()) {
		out.camera = p_seat.body;
		chase_key_.reset();
		return out;
	}
	const host::LevelVehicleKind &kind = level_->kinds[p_seat.kind];
	const core::gameplay::VehicleSeatDef *seat =
			p_seat.seat < kind.seat_defs.size() ? &kind.seat_defs[p_seat.seat] : nullptr;
	const std::vector<const core::gameplay::VehicleCameraDef *> cameras = seat != nullptr
			? host::vehicle_seat_cameras(*seat)
			: std::vector<const core::gameplay::VehicleCameraDef *>();
	const float relative = std::remainder(p_yaw - p_seat.heading, sim::kTwoPi);
	const Basis look = Basis(Vector3(0, 1, 0), relative + sim::kPi) * Basis(Vector3(1, 0, 0), p_pitch);
	if (cameras.empty()) {
		// STAND-IN: a seat without a camera views from its own transform. Settle: a note on a camera-less seat's view.
		const Vector3 at = seat != nullptr ? to_vector(seat->transform.trans) : Vector3();
		out.camera = p_seat.body * Transform3D(look, at);
		chase_key_.reset();
		return out;
	}
	const uint32_t index = p_camera % uint32_t(cameras.size());
	const core::gameplay::VehicleCameraDef &c = *cameras[index];
	out.first_person = c.first_person;
	out.camera_instance = c.instance;
	out.hud_camera = c.hud_camera;
	out.shadow_view_distance_scale = c.shadow_view_distance_scale;
	if (own_camera_ != std::optional<std::pair<uint16_t, int>>(std::pair{ p_seat.spawner, c.hud_camera })) {
		own_camera_ = std::pair{ p_seat.spawner, c.hud_camera };
		show_parts(p_seat.spawner);
	}
	const std::array<uint32_t, 3> view_key{ p_seat.spawner, p_seat.seat, index };
	if (zoom_key_ != view_key) {
		zoom_.reset();
		zoom_key_ = view_key;
	}
	std::optional<present::VehicleZoomDef> alternate;
	if (c.zoom_field_of_view) {
		alternate = present::VehicleZoomDef{ *c.zoom_field_of_view, c.zoom_fov_transition_time, c.zoom_fade_to_black,
			c.zoom_fade_out, c.zoom_black, c.zoom_fade_in };
	}
	// SOURCE: notes R12-U-seat A3 (CameraComponentData.FieldOfView 45 is the unzoomed view; AlternateView 20 zooms) and
	// R16-GD-soflam B (SOFLAM FieldOfView 45, RegularView 50).
	const float regular = c.field_of_view > 0.0f ? c.field_of_view : p_fov_deg;
	const present::VehicleZoomView zoomed = zoom_.step(alternate, p_zoom, regular, p_dt);
	out.fov_deg = zoomed.fov;
	out.zoomed = zoomed.zoomed;
	out.black = zoomed.black;
	const Transform3D on = c.turret >= 0 && size_t(c.turret) < p_seat.turrets.size() ? p_seat.turrets[size_t(c.turret)]
																					 : Transform3D();
	if (!c.first_person && c.chase) {
		const Vector3 pivot = p_seat.body.xform(on.xform(to_vector(c.transform.trans)));
		ChaseTarget target;
		target.eye = fx::Vec3{ pivot.x, pivot.y, pivot.z };
		target.yaw_rad = p_yaw;
		target.pitch_rad = p_pitch;
		target.velocity = fx::Vec3{ p_seat.velocity.x, p_seat.velocity.y, p_seat.velocity.z };
		if (chase_key_ != view_key) {
			chase_ = ChaseCamera(*c.chase);
			chase_.activate(target, p_world);
			chase_key_ = view_key;
		}
		out.camera = camera_transform(chase_.step(p_dt, target, p_world));
		return out;
	}
	chase_key_.reset();
	const present::VehicleLookLimits limits = present::camera_look_limits(c);
	out.look_centre = limits.centre;
	out.left_yaw = limits.left;
	out.right_yaw = limits.right;
	out.up_pitch = limits.up;
	out.down_pitch = limits.down;
	// WHY: placed where the drawn turret puts it but looking the player's way, as the client steps no turret and the
	// turret follows the look a round trip late.
	out.camera = p_seat.body * Transform3D(look, on.xform(to_vector(c.transform.trans)));
	return out;
}
}
