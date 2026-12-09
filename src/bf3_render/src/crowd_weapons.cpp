#include "bf3/render/crowd_weapons.h"

#include "bf3/anim/crowd_clips.h"
#include "bf3/core/ebx.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/weapon_resolver.h"
#include "bf3/core/ids.h"
#include "bf3/core/math.h"
#include "bf3/core/res/res_loader.h"
#include "bf3/core/thread_pool.h"
#include "bf3/render/mesh_cache.h"
#include "bf3/render/weapon_camo.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <set>

namespace bf3::render {

namespace {

using Clock = std::chrono::steady_clock;

// STAND-IN: the 3p reload rate is clamped to 0.5..2 times the clip's own speed. Settle: retail 3p reloads timed.
constexpr float kReloadRateMin = 0.5f;
constexpr float kReloadRateMax = 2.0f;

anim::Quat axis_quat(float p_x, float p_y, float p_z, float p_rad) {
	const float s = std::sin(0.5f * p_rad);
	return anim::Quat{ p_x * s, p_y * s, p_z * s, std::cos(0.5f * p_rad) };
}

anim::Xform xform_of(const anim::Mat34 &p_m) {
	return anim::Xform{ anim::quat_from_mat(p_m), p_m.origin() };
}

std::string partition_name(const core::EbxLibrary &p_library, const core::EbxInstance &p_instance) {
	const std::optional<std::string_view> n = p_library.name_of(p_instance.partition().guid());
	return n ? std::string(*n) : std::string();
}

core::Result<core::EbxInstance> soldier_weapon_data(const core::EbxLibrary &p_library, const std::string &p_partition) {
	const core::EbxPartition *part = p_library.partition_by_name(p_partition);
	if (part == nullptr) {
		return core::make_error("weapon " + p_partition + " not found");
	}
	const std::vector<core::EbxInstance> data = part->instances_of("SoldierWeaponData");
	if (data.empty()) {
		return core::make_error("weapon " + p_partition + ": no SoldierWeaponData");
	}
	return data.front();
}

core::Result<uint32_t> weapon_ant_ref(const core::EbxInstance &p_data, const std::string &p_partition) {
	const std::optional<core::EbxValue> id = p_data.get_path("WeaponStates[0].Weapon.AssetId");
	if (!id) {
		return core::make_error("weapon " + p_partition + ": no WeaponStates[0].Weapon.AssetId");
	}
	const std::optional<int64_t> v = id->as_i64();
	if (!v || *v < 0 || *v > int64_t(UINT32_MAX)) {
		return core::make_error("weapon " + p_partition + ": WeaponStates[0].Weapon.AssetId is not a valid AntRef");
	}
	return uint32_t(*v);
}

std::string mesh_3p(const core::EbxLibrary &p_library, const core::EbxInstance &p_data) {
	// STAND-IN: WeaponStates[0] gives the 3p mesh, reload clip and AntRef; only the C4 has a second state (notes
	// R16-WH-underslung A, an underslung launcher is its own weapon). Settle: the C4's EIAZoom state switch built.
	const std::optional<core::EbxValue> state = p_data.get_path("WeaponStates[0]");
	if (!state) {
		return {};
	}
	const std::optional<core::EbxStruct> s = state->as_struct();
	if (!s) {
		return {};
	}
	const std::optional<core::EbxInstance> mesh = p_library.follow(*s, "Mesh3p");
	return mesh ? partition_name(p_library, *mesh) : std::string();
}

std::optional<anim::Vec3> vec3_field(const core::EbxStruct &p_s, std::string_view p_field) {
	const std::optional<core::EbxValue> v = p_s.get(p_field);
	if (!v) {
		return std::nullopt;
	}
	const std::optional<core::Vec3> a = v->as_vec3();
	if (!a || !std::isfinite((*a)[0]) || !std::isfinite((*a)[1]) || !std::isfinite((*a)[2])) {
		return std::nullopt;
	}
	return anim::Vec3{ (*a)[0], (*a)[1], (*a)[2] };
}

void place_rigid(PreparedSurface &r_s, const anim::Mat34 &p_m, int32_t p_bind) {
	const size_t n = r_s.vertex_count();
	for (size_t i = 0; i < n; ++i) {
		const anim::Vec3 p =
				anim::mat_point(p_m, { r_s.positions[i * 3], r_s.positions[i * 3 + 1], r_s.positions[i * 3 + 2] });
		r_s.positions[i * 3] = p.x;
		r_s.positions[i * 3 + 1] = p.y;
		r_s.positions[i * 3 + 2] = p.z;
		const core::Vec3 lo{ i == 0 ? p.x : std::min(r_s.aabb_min[0], p.x),
			i == 0 ? p.y : std::min(r_s.aabb_min[1], p.y), i == 0 ? p.z : std::min(r_s.aabb_min[2], p.z) };
		const core::Vec3 hi{ i == 0 ? p.x : std::max(r_s.aabb_max[0], p.x),
			i == 0 ? p.y : std::max(r_s.aabb_max[1], p.y), i == 0 ? p.z : std::max(r_s.aabb_max[2], p.z) };
		r_s.aabb_min = lo;
		r_s.aabb_max = hi;
		if (r_s.normals.size() >= (i + 1) * 3) {
			const anim::Vec3 v =
					anim::mat_vector(p_m, { r_s.normals[i * 3], r_s.normals[i * 3 + 1], r_s.normals[i * 3 + 2] });
			r_s.normals[i * 3] = v.x;
			r_s.normals[i * 3 + 1] = v.y;
			r_s.normals[i * 3 + 2] = v.z;
		}
		if (r_s.tangents.size() >= (i + 1) * 4) {
			const anim::Vec3 v =
					anim::mat_vector(p_m, { r_s.tangents[i * 4], r_s.tangents[i * 4 + 1], r_s.tangents[i * 4 + 2] });
			r_s.tangents[i * 4] = v.x;
			r_s.tangents[i * 4 + 1] = v.y;
			r_s.tangents[i * 4 + 2] = v.z;
		}
	}
	r_s.bones.assign(n * 4, 0);
	r_s.weights.assign(n * 4, 0.0f);
	for (size_t i = 0; i < n; ++i) {
		r_s.bones[i * 4] = p_bind;
		r_s.weights[i * 4] = 1.0f;
	}
}

core::Status attach_accessories(const core::EbxLibrary &p_lib, const SoldierSpec &p_spec, const SoldierAssets &p_assets,
		const core::EbxInstance &p_data, const std::vector<std::string> &p_databases, core::Cache *p_cache,
		CrowdWeaponPart &r_part) {
	const core::LevelMount &mount = p_lib.mount(0);
	const anim::EbxSkeleton &skeleton = p_assets.weapon_skeleton;
	for (const WeaponSocket &socket : read_weapon_sockets(p_lib, p_data)) {
		if (!socket_drawn(socket.unlock, r_part.spec.accessories)) {
			continue;
		}
		for (const WeaponSocketObject &o : socket.objects) {
			if (o.mesh_3p.empty()) {
				continue;
			}
			core::Result<MeshHead> head = read_mesh_head(mount, o.mesh_3p);
			if (!head) {
				return core::error_at(o.mesh_3p, head.error());
			}
			if (head->mesh.lods.empty()) {
				return core::make_error(o.mesh_3p + ": no LODs");
			}
			const uint32_t lod = uint32_t(std::min<size_t>(p_spec.lod, head->mesh.lods.size() - 1));
			MeshRequest request;
			request.lods = { lod };
			request.filter = core::res::SubsetFilter::Drawn;
			std::vector<std::vector<int32_t>> lanes;
			int32_t bind = -1;
			anim::Mat34 place;
			if (o.skinned) {
				core::Result<std::vector<std::vector<int32_t>>> l =
						r_part.binds.bind_lod(head->mesh.lods[lod], skeleton, p_assets.clips.rig);
				if (!l) {
					return core::error_at(o.mesh_3p, l.error());
				}
				lanes = std::move(*l);
				request.lane_binds = &lanes;
			} else {
				const int32_t bone = skeleton.find(socket.bone);
				if (bone < 0) {
					return core::make_error(
							o.mesh_3p + ": socket bone `" + socket.bone + "` is not a weapon skeleton bone");
				}
				core::Result<int32_t> b = r_part.binds.bind(skeleton, uint32_t(bone), p_assets.clips.rig);
				if (!b) {
					return core::error_at(o.mesh_3p, b.error());
				}
				bind = *b;
				place = anim::mat_mul(skeleton.model_pose[size_t(bone)], o.transform_3p.value_or(o.transform));
			}
			core::Result<CachedMesh> mesh = load_mesh_cached(p_cache, mount, *head, request);
			if (!mesh) {
				return mesh.error();
			}
			if (mesh->mesh.meshes.size() != 1) {
				return core::make_error(o.mesh_3p + ": LOD " + std::to_string(lod) + " not prepared");
			}
			core::Result<MeshMaterials> materials = mesh_materials(p_lib, o.mesh_3p,
					weapon_camo_hash(p_lib, r_part.spec.accessories, r_part.spec.weapon_unlock), p_databases);
			if (!materials) {
				return core::error_at(o.mesh_3p, materials.error());
			}
			const uint32_t offset = uint32_t(r_part.materials.slots.size());
			r_part.materials.slots.insert(
					r_part.materials.slots.end(), materials->slots.begin(), materials->slots.end());
			PreparedMesh &m = mesh->mesh.meshes[0];
			for (PreparedSurface &surface : m.surfaces) {
				surface.material_index += offset;
				if (!o.skinned) {
					place_rigid(surface, place, bind);
				}
				r_part.prepared.surfaces.push_back(std::move(surface));
			}
			r_part.prepared.vertices += m.vertices;
			r_part.accessory_vertices += m.vertices;
			r_part.prepared.triangles += m.triangles;
			r_part.accessory_meshes.push_back(o.mesh_3p);
		}
	}
	if (r_part.binds.size() > anim::kMaxPaletteBinds) {
		return core::make_error(r_part.spec.mesh + " with its accessories: " + std::to_string(r_part.binds.size()) +
				" binds (cap " + std::to_string(anim::kMaxPaletteBinds) + ")");
	}
	return core::Status::success();
}

struct MuzzleEntry {
	anim::Vec3 offset{};
	anim::Vec3 rotation_deg{};
	std::string effect;
	size_t index = 0;
	size_t entries = 0;
};
core::Result<MuzzleEntry> muzzle_entry(const core::EbxLibrary &p_library, const std::string &p_firing_data) {
	const size_t hash = p_firing_data.find('#');
	if (hash == std::string::npos) {
		return core::make_error("firing data '" + p_firing_data + "' is not <partition>#<guid>");
	}
	const core::EbxPartition *part = p_library.partition_by_name(p_firing_data.substr(0, hash));
	const std::optional<core::Guid> guid = core::Guid::parse(std::string_view(p_firing_data).substr(hash + 1));
	if (part == nullptr || !guid) {
		return core::make_error("firing data " + p_firing_data + " not found");
	}
	const std::optional<core::EbxInstance> wfd = part->instance_by_guid(*guid);
	if (!wfd) {
		return core::make_error("firing data " + p_firing_data + ": no such instance");
	}
	const std::optional<core::EbxInstance> ffd = p_library.follow(wfd->data(), "PrimaryFire");
	if (!ffd) {
		return core::make_error("firing data " + p_firing_data + ": no PrimaryFire");
	}
	const std::optional<core::EbxValue> list = ffd->get("FireEffects3p");
	if (!list) {
		return core::make_error("firing data " + p_firing_data + ": no FireEffects3p");
	}
	MuzzleEntry best;
	bool found = false, muzzle = false;
	size_t index = 0;
	for (const core::EbxValue e : *list->as_array()) {
		const size_t i = index++;
		if (i >= 64) {
			break;
		}
		const std::optional<core::EbxStruct> s = e.as_struct();
		if (!s) {
			continue;
		}
		const std::optional<anim::Vec3> offset = vec3_field(*s, "Offset");
		if (!offset) {
			continue;
		}
		std::string effect;
		if (const std::optional<core::EbxInstance> fx = p_library.follow(*s, "Effect")) {
			effect = partition_name(p_library, *fx);
		}
		// STAND-IN: the 3p muzzle is the first FireEffects3p entry whose effect name holds "muzz", else the first one.
		// Settle: how the engine picks the muzzle flash entry.
		const bool is_muzzle = effect.find("muzz") != std::string::npos;
		if (!found || (is_muzzle && !muzzle)) {
			best.offset = *offset;
			best.rotation_deg = vec3_field(*s, "Rotation").value_or(anim::Vec3{});
			best.effect = effect;
			best.index = i;
			found = true;
			muzzle = is_muzzle;
		}
	}
	best.entries = index;
	if (!found) {
		return core::make_error("firing data " + p_firing_data + ": FireEffects3p has no entry with an offset");
	}
	return best;
}

std::string load_vault_clips(const SoldierAssets &p_assets, const anim::VaultControllers &p_vault, uint32_t p_ant_ref,
		CrowdWeaponVaults &r_part) {
	core::Result<uint32_t> type = anim::weapon_type_index(*p_assets.library, p_ant_ref);
	if (!type) {
		return "; no vault clips (" + type.error().message + ")";
	}
	anim::ChooserIndices idx;
	idx.weapon_type = *type;
	std::string out = "; vault";
	for (size_t k = 0; k < anim::kVaultAnimKinds; ++k) {
		core::Result<anim::CrowdVaultClip> v =
				anim::load_crowd_vault(p_assets.clips, *p_assets.library, p_vault, k, idx);
		if (!v) {
			out += " " + p_vault.third_person[k].name + ": " + v.error().message;
			continue;
		}
		r_part.vault[k] = std::move(*v);
		r_part.have_vault[k] = true;
		char line[96];
		std::snprintf(line, sizeof(line), " %s %.3f s", r_part.vault[k].controller.c_str(),
				double(r_part.vault[k].play.seconds()));
		out += line;
	}
	return out;
}

core::Status prepare_item(const core::EbxLibrary &p_lib, const SoldierSpec &p_spec, const SoldierAssets &p_assets,
		const SoldierTeam &p_team, const std::vector<std::string> &p_databases, core::Cache *p_cache,
		const anim::VaultControllers *p_vault, CrowdWeaponPart &r_part, std::vector<std::string> &r_notes) {
	const anim::Skeleton &rig = p_assets.clips.rig;
	CrowdWeaponSpec &spec = r_part.spec;
	std::optional<core::EbxInstance> data;
	if (!spec.weapon_unlock.empty()) {
		core::Result<core::EbxInstance> d = soldier_weapon_data(p_lib, spec.weapon_unlock);
		if (d) {
			data = *d;
		} else if (spec.mesh.empty()) {
			return d.error();
		} else {
			r_notes.push_back(d.error().message + " (no reload clip)");
		}
	}
	if (spec.mesh.empty()) {
		spec.mesh = data ? mesh_3p(p_lib, *data) : std::string();
		if (spec.mesh.empty()) {
			return core::make_error("weapon " + spec.weapon_unlock + ": no WeaponStates[0].Mesh3p");
		}
	}

	core::Result<MeshMaterials> materials = mesh_materials(
			p_lib, spec.mesh, weapon_camo_hash(p_lib, spec.accessories, spec.weapon_unlock), p_databases);
	if (!materials) {
		return core::error_at(spec.mesh, materials.error());
	}
	r_part.materials = std::move(*materials);

	const core::LevelMount &mount = p_lib.mount(0);
	core::Result<MeshHead> head = read_mesh_head(mount, spec.mesh);
	if (!head) {
		return head.error();
	}
	if (head->mesh.lods.size() <= p_spec.lod) {
		return core::make_error(spec.mesh + ": no LOD " + std::to_string(p_spec.lod));
	}
	core::Result<std::vector<std::vector<int32_t>>> lanes = r_part.binds.bind_lod(head->mesh.lods[p_spec.lod], p_assets.weapon_skeleton, rig);
	if (!lanes) {
		return core::error_at(spec.mesh, lanes.error());
	}
	if (r_part.binds.size() == 0 || r_part.binds.size() > anim::kMaxPaletteBinds) {
		return core::make_error(spec.mesh + ": " + std::to_string(r_part.binds.size()) + " binds (1.." + std::to_string(anim::kMaxPaletteBinds) + ")");
	}
	MeshRequest request;
	request.lods = { p_spec.lod };
	request.filter = core::res::SubsetFilter::Drawn;
	request.lane_binds = &*lanes;
	core::Result<CachedMesh> mesh = load_mesh_cached(p_cache, mount, *head, request);
	if (!mesh) {
		return mesh.error();
	}
	if (mesh->mesh.meshes.size() != 1) {
		return core::make_error(spec.mesh + ": LOD " + std::to_string(p_spec.lod) + " not prepared");
	}
	r_part.prepared = std::move(mesh->mesh.meshes[0]);
	r_part.cache = mesh->item;
	if (data) {
		if (const core::Status st = attach_accessories(p_lib, p_spec, p_assets, *data, p_databases, p_cache, r_part);
				!st.ok()) {
			return st;
		}
	}
	r_part.vertices = r_part.prepared.vertices;
	r_part.triangles = r_part.prepared.triangles;

	r_part.weapon_joints = p_team.weapon_joints;
	r_part.weapon_local = p_team.weapon_local;

	std::string reload_line = "no reload clip";
	if (data) {
		core::Result<uint32_t> ref = weapon_ant_ref(*data, spec.weapon_unlock);
		core::Result<uint32_t> index = ref ? anim::weapon_choice_index(*p_assets.library, *ref) : core::Result<uint32_t>(ref.error());
		core::Result<anim::CrowdClipData> reload = index ? anim::load_chosen_clip(p_assets.clips, *p_assets.library, p_spec.clips.reload_chooser, *index)
														 : core::Result<anim::CrowdClipData>(index.error());
		if (reload && reload->mask.size() == rig.size() && reload->tracks.end_frame > 0) {
			r_part.reload = std::move(*reload);
			r_part.have_reload = true;
			char line[160];
			std::snprintf(line, sizeof(line), "reload AntRef %u -> index %u, %u frames (%.2f s)", *ref, *index, r_part.reload.tracks.end_frame,
					double(r_part.reload.tracks.duration_seconds()));
			reload_line = line;
		} else {
			reload_line = "no reload clip (" + (reload ? std::string("unusable clip") : reload.error().message) + ")";
		}
	}

	std::string vault_line;
	if (data) {
		core::Result<uint32_t> ref = weapon_ant_ref(*data, spec.weapon_unlock);
		if (ref) {
			r_part.ant_ref = *ref;
		}
		if (p_vault != nullptr) {
			CrowdWeaponVaults vaults;
			vault_line = ref ? load_vault_clips(p_assets, *p_vault, *ref, vaults)
							 : "; no vault clips (" + ref.error().message + ")";
			r_part.have_vault = vaults.have_vault;
			r_part.vault = std::move(vaults.vault);
		}
	}

	std::optional<core::gameplay::WeaponDef> def;
	if (!spec.weapon_def.empty()) {
		core::Result<core::gameplay::WeaponDef> w = core::gameplay::resolve_weapon(p_lib, spec.weapon_def);
		if (w) {
			def = std::move(*w);
		} else {
			r_notes.push_back("weapon " + spec.weapon_def + " did not resolve (reload rate 1, no muzzle): " + w.error().message);
		}
	}
	std::string throw_line;
	if (data && def && def->fire.logic == core::gameplay::FireLogic::HoldAndRelease) {
		core::Result<uint32_t> ref = weapon_ant_ref(*data, spec.weapon_unlock);
		core::Result<uint32_t> type =
				ref ? anim::weapon_type_index(*p_assets.library, *ref) : core::Result<uint32_t>(ref.error());
		core::Result<uint32_t> index =
				ref ? anim::weapon_choice_index(*p_assets.library, *ref) : core::Result<uint32_t>(ref.error());
		core::Result<anim::CrowdThrowClips> clips = core::make_error("no AntRef");
		if (type && index) {
			anim::ChooserIndices idx;
			idx.weapon_type = *type;
			idx.specific_weapon = int64_t(*index);
			clips = anim::load_crowd_throw(p_assets.clips, *p_assets.library, idx);
		}
		if (clips) {
			r_part.throw_clips = std::move(*clips);
			r_part.have_throw = true;
			char line[256];
			std::snprintf(line, sizeof(line), "; throw %s %.3f s, %s %.3f s (leaves on %s at %.3f s)",
					r_part.throw_clips.in_name.c_str(), double(r_part.throw_clips.in_seconds),
					r_part.throw_clips.release_name.c_str(), double(r_part.throw_clips.release_length_seconds),
					r_part.throw_clips.release_leave.c_str(), double(r_part.throw_clips.release_seconds));
			throw_line = line;
		} else {
			throw_line = "; no throw clips (" +
					(!type ? type.error().message
									: !index ? index.error().message
											 : clips.error().message) +
					")";
		}
	}
	if (r_part.have_reload && def && std::isfinite(def->fire.reload_time) && def->fire.reload_time > 0.0f) {
		// INFERRED: the 3p reload clip plays over the weapon's ReloadTime. Settle: a retail 3p reload timed against its clip.
		const float rate = r_part.reload.tracks.duration_seconds() / def->fire.reload_time;
		r_part.reload_rate = std::isfinite(rate) ? std::clamp(rate, kReloadRateMin, kReloadRateMax) : 1.0f;
		char line[96];
		std::snprintf(line, sizeof(line), ", reload time %.2f s -> rate %.3f", double(def->fire.reload_time), double(r_part.reload_rate));
		reload_line += line;
	}

	std::string muzzle_line = "no muzzle";
	const int32_t rig_root = rig.find("Wep_Root");
	const int32_t w_root = p_assets.weapon_skeleton.find("Wep_Root");
	if (def && rig_root >= 0 && w_root >= 0 && size_t(w_root) < p_assets.weapon_skeleton.model_pose.size()) {
		core::Result<MuzzleEntry> entry = muzzle_entry(p_lib, def->firing_data);
		if (entry) {
			const anim::Xform inv_bind = anim::xform_inverse(xform_of(p_assets.weapon_skeleton.model_pose[size_t(w_root)]));
			const anim::Vec3 r = entry->rotation_deg;

			// INFERRED: Rotation is in degrees, turned about y, then x, then z. Settle: a retail muzzle entry with a rotation.
			const anim::Quat q = anim::quat_mul(anim::quat_mul(axis_quat(0, 1, 0, r.y * core::kDegToRadF), axis_quat(1, 0, 0, r.x * core::kDegToRadF)),
					axis_quat(0, 0, 1, r.z * core::kDegToRadF));
			// INFERRED: effects emit along their +Y; a quarter turn about x lays it along the barrel (+Z). Settle: a retail flash.
			const anim::Xform in_mesh{ anim::quat_mul(q, axis_quat(1, 0, 0, 90.0f * core::kDegToRadF)), entry->offset };
			r_part.muzzle_joint = rig_root;
			r_part.muzzle_offset = anim::xform_mul(inv_bind, in_mesh);
			char line[256];
			std::snprintf(line, sizeof(line), "muzzle Wep_Root + FireEffects3p[%zu/%zu] %s at (%.3f, %.3f, %.3f) rot (%.1f, %.1f, %.1f)", entry->index, entry->entries,
					entry->effect.c_str(), double(entry->offset.x), double(entry->offset.y), double(entry->offset.z), double(r.x), double(r.y), double(r.z));
			muzzle_line = line;
		} else {
			muzzle_line = "no muzzle (" + entry.error().message + ")";
		}
	} else if (def) {
		muzzle_line = "no muzzle (no Wep_Root)";
	}
	char line[768];
	std::snprintf(line, sizeof(line),
			"item def %u %s: mesh %s and %zu accessory meshes, %zu binds, %llu vertices, %llu triangles; %s; %s",
			unsigned(spec.def), spec.weapon_def.c_str(), spec.mesh.c_str(), r_part.accessory_meshes.size(),
			r_part.binds.size(), (unsigned long long)r_part.vertices, (unsigned long long)r_part.triangles,
			(reload_line + throw_line + vault_line).c_str(), muzzle_line.c_str());
	r_notes.push_back(line);
	return core::Status::success();
}
}

core::Result<std::unique_ptr<CrowdWeaponSet>> load_crowd_weapons(const core::InstallReader &p_install,
		const SoldierSpec &p_spec, const SoldierAssets &p_assets,
		const std::array<std::span<const CrowdWeaponSpec>, 2> &p_items, core::Cache *p_cache, bool p_vault) {
	const Clock::time_point start = Clock::now();
	core::Result<std::shared_ptr<core::Install>> install = core::Install::open(p_install);
	if (!install) {
		return core::error_at("install", install.error());
	}
	core::Result<std::unique_ptr<core::EbxLibrary>> ebx = core::EbxLibrary::open(*install, { p_spec.superbundle });
	if (!ebx) {
		return core::error_at(p_spec.superbundle, ebx.error());
	}
	core::Result<std::unique_ptr<CrowdWeaponSet>> set =
			load_crowd_weapons(**ebx, p_spec, p_assets, p_items, p_cache, p_vault);
	if (set) {
		(*set)->seconds = std::chrono::duration<double>(Clock::now() - start).count();
	}
	return set;
}

core::Result<std::unique_ptr<CrowdWeaponSet>> load_crowd_weapons(const core::EbxLibrary &p_library,
		const SoldierSpec &p_spec, const SoldierAssets &p_assets,
		const std::array<std::span<const CrowdWeaponSpec>, 2> &p_items, core::Cache *p_cache, bool p_vault) {
	const Clock::time_point start = Clock::now();
	if (p_assets.library == nullptr || p_assets.clips.rig.size() == 0) {
		return core::make_error("crowd weapons: the soldier assets have no clip library or rig");
	}
	for (size_t t = 0; t < p_items.size(); ++t) {
		if (p_items[t].size() > anim::kMaxCrowdWeapons) {
			return core::make_error("crowd weapons: team " + std::to_string(t) + " has " + std::to_string(p_items[t].size()) + " items (cap " +
					std::to_string(anim::kMaxCrowdWeapons) + ")");
		}
	}
	auto set = std::make_unique<CrowdWeaponSet>();
	const core::EbxLibrary &lib = p_library;
	const std::vector<std::string> databases = variation_database_names(lib);
	const core::Result<anim::VaultControllers> vault =
			p_vault ? anim::find_vault_controllers(*p_assets.library) : core::make_error("deferred");
	if (p_vault && !vault) {
		set->notes.push_back("no vault clips: " + vault.error().message);
	}
	for (size_t t = 0; t < p_items.size(); ++t) {
		for (size_t i = 0; i < p_items[t].size(); ++i) {
			CrowdWeaponPart part;
			part.spec = p_items[t][i];
			const core::Status st = prepare_item(lib, p_spec, p_assets, p_assets.teams[t], databases, p_cache,
					vault ? &*vault : nullptr, part, set->notes);
			if (!st.ok()) {
				if (i == 0) {
					return core::error_at("crowd weapons: team " + std::to_string(t) + " item 0", st.error());
				}
				set->notes.push_back("team " + std::to_string(t) + " item def " + std::to_string(part.spec.def) + " (" + part.spec.weapon_def +
						") dropped: " + st.error().message);
				continue;
			}
			set->teams[t].push_back(std::move(part));
		}
	}

	std::vector<std::pair<std::string, TextureRole>> wanted;
	std::set<std::string> seen;
	for (const std::vector<CrowdWeaponPart> &team : set->teams) {
		for (const CrowdWeaponPart &part : team) {
			for (const PreparedSurface &s : part.prepared.surfaces) {
				if (s.material_index >= part.materials.slots.size()) {
					continue;
				}
				const MaterialSlot &slot = part.materials.slots[s.material_index];
				for (auto [param, role] : { std::pair{ "Diffuse", TextureRole::Color }, std::pair{ "Normal", TextureRole::Normal } }) {
					const std::string name = slot.texture(param);
					const PreparedTexture *own = name.empty() ? nullptr : p_assets.texture(name);
					if (!name.empty() && (own == nullptr || own->data.empty()) && seen.insert(name).second) {
						wanted.emplace_back(name, role);
					}
				}
			}
		}
	}
	const core::LevelMount &mount = lib.mount(0);
	std::vector<std::string> errors(wanted.size());
	std::vector<PreparedTexture> textures(wanted.size());
	core::parallel_for(wanted.size(), [&](size_t i) {
		core::Result<core::res::LoadedTexture> tex = core::res::load_texture(mount, wanted[i].first);
		if (!tex) {
			errors[i] = tex.error().message;
			return;
		}
		core::Result<PreparedTexture> p = prepare_texture(*tex, wanted[i].second);
		if (!p) {
			errors[i] = p.error().message;
			return;
		}
		textures[i] = std::move(*p);
	});
	size_t skipped = 0;
	for (size_t i = 0; i < wanted.size(); ++i) {
		if (!errors[i].empty()) {
			++skipped;
			set->notes.push_back("weapon texture skipped: " + errors[i]);
			continue;
		}
		set->textures.push_back(std::move(textures[i]));
	}
	set->seconds = std::chrono::duration<double>(Clock::now() - start).count();
	char line[160];
	std::snprintf(line, sizeof(line), "crowd weapons: %zu + %zu items, %zu extra textures (%zu skipped), %.2f s", set->teams[0].size(), set->teams[1].size(),
			set->textures.size(), skipped, set->seconds);
	set->notes.push_back(line);
	return set;
}

uint64_t release_soldier_textures(SoldierAssets &r_assets, const CrowdWeaponSet &p_weapons) {
	std::set<std::string> kept;
	for (const std::vector<CrowdWeaponPart> &team : p_weapons.teams) {
		for (const CrowdWeaponPart &part : team) {
			for (const MaterialSlot &slot : part.materials.slots) {
				for (const auto &[parameter, texture] : slot.textures) {
					kept.insert(texture);
				}
			}
		}
	}
	uint64_t freed = 0;
	for (PreparedTexture &t : r_assets.textures) {
		if (kept.count(t.name) == 0) {
			freed += release_texture_data(std::span<PreparedTexture>(&t, 1));
		}
	}
	return freed;
}

std::array<std::vector<CrowdWeaponVaults>, 2> load_crowd_weapon_vaults(
		const SoldierAssets &p_assets, const CrowdWeaponSet &p_set, std::vector<std::string> &r_notes) {
	std::array<std::vector<CrowdWeaponVaults>, 2> out;
	if (p_assets.library == nullptr) {
		r_notes.push_back("no vault clips: the soldier assets have no clip library");
		return out;
	}
	const core::Result<anim::VaultControllers> vault = anim::find_vault_controllers(*p_assets.library);
	if (!vault) {
		r_notes.push_back("no vault clips: " + vault.error().message);
		return out;
	}
	for (size_t t = 0; t < p_set.teams.size(); ++t) {
		out[t].resize(p_set.teams[t].size());
		for (size_t i = 0; i < p_set.teams[t].size(); ++i) {
			const CrowdWeaponPart &part = p_set.teams[t][i];
			if (!part.ant_ref) {
				continue;
			}
			const std::string line = load_vault_clips(p_assets, *vault, *part.ant_ref, out[t][i]);
			r_notes.push_back("team " + std::to_string(t) + " item def " + std::to_string(part.spec.def) + line);
		}
	}
	return out;
}
}
