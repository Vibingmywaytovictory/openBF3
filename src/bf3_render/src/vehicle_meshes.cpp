#include "bf3/render/vehicle_meshes.h"

#include "bf3/core/util/elapsed.h"
#include "bf3/core/util/text.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/mesh_cache.h"
#include "bf3/render/slot_textures.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <utility>

namespace bf3::render {

namespace {

template <class T>
void gather(const std::vector<T> &p_from, std::vector<T> &r_to, size_t p_width, std::span<const int32_t> p_vertices) {
	if (p_from.empty()) {
		return;
	}
	r_to.reserve(p_vertices.size() * p_width);
	for (const int32_t v : p_vertices) {
		for (size_t k = 0; k < p_width; ++k) {
			r_to.push_back(p_from[size_t(v) * p_width + k]);
		}
	}
}

PreparedSurface part_surface(const PreparedSurface &p_s, std::span<const int32_t> p_indices) {
	PreparedSurface out;
	out.subset = p_s.subset;
	out.material_index = p_s.material_index;
	out.material_name = p_s.material_name;
	out.category = p_s.category;
	std::map<int32_t, int32_t> remap;
	std::vector<int32_t> vertices;
	out.indices.reserve(p_indices.size());
	for (const int32_t i : p_indices) {
		const auto [at, fresh] = remap.emplace(i, int32_t(vertices.size()));
		if (fresh) {
			vertices.push_back(i);
		}
		out.indices.push_back(at->second);
	}
	gather(p_s.positions, out.positions, 3, vertices);
	gather(p_s.normals, out.normals, 3, vertices);
	gather(p_s.tangents, out.tangents, 4, vertices);
	gather(p_s.uv0, out.uv0, 2, vertices);
	gather(p_s.uv1, out.uv1, 2, vertices);
	gather(p_s.uv2, out.uv2, 2, vertices);
	gather(p_s.colors, out.colors, 4, vertices);
	gather(p_s.bones, out.bones, 4, vertices);
	gather(p_s.weights, out.weights, 4, vertices);
	gather(p_s.parts, out.parts, 1, vertices);
	out.aabb_min = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
		std::numeric_limits<float>::max() };
	out.aabb_max = { -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
		-std::numeric_limits<float>::max() };
	for (size_t v = 0; v < out.vertex_count(); ++v) {
		for (size_t k = 0; k < 3; ++k) {
			out.aabb_min[k] = std::min(out.aabb_min[k], out.positions[v * 3 + k]);
			out.aabb_max[k] = std::max(out.aabb_max[k], out.positions[v * 3 + k]);
		}
	}
	return out;
}

}

core::Vec3 VehicleMeshPart::centre() const {
	return { 0.5f * (bounds_min[0] + bounds_max[0]), 0.5f * (bounds_min[1] + bounds_max[1]),
		0.5f * (bounds_min[2] + bounds_max[2]) };
}

const VehicleMeshKind *VehicleMeshSet::kind(const std::string &p_blueprint) const {
	for (const VehicleMeshKind &k : kinds) {
		if (k.blueprint == p_blueprint) {
			return &k;
		}
	}
	return nullptr;
}

const PreparedTexture *VehicleMeshSet::texture(const std::string &p_name) const {
	for (const PreparedTexture &t : textures) {
		if (core::iequals_ascii(t.name, p_name)) {
			return &t;
		}
	}
	return nullptr;
}

std::vector<VehicleMeshPart> split_mesh_parts(const PreparedMesh &p_mesh) {
	std::map<uint16_t, VehicleMeshPart> parts;
	for (const PreparedSurface &s : p_mesh.surfaces) {
		std::map<uint16_t, std::vector<int32_t>> triangles;
		for (size_t t = 0; t + 2 < s.indices.size(); t += 3) {
			const int32_t first = s.indices[t];
			const uint16_t part = s.parts.empty() ? uint16_t(0) : s.parts[size_t(first)];
			std::vector<int32_t> &list = triangles[part];
			list.insert(list.end(), s.indices.begin() + std::ptrdiff_t(t), s.indices.begin() + std::ptrdiff_t(t + 3));
		}
		for (const auto &[part, indices] : triangles) {
			VehicleMeshPart &p = parts[part];
			p.part = part;
			p.prepared.name = p_mesh.name;
			p.prepared.surfaces.push_back(part_surface(s, indices));
		}
	}
	std::vector<VehicleMeshPart> out;
	for (auto &[part, p] : parts) {
		p.bounds_min = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
			std::numeric_limits<float>::max() };
		p.bounds_max = { -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
			-std::numeric_limits<float>::max() };
		for (const PreparedSurface &s : p.prepared.surfaces) {
			p.prepared.vertices += s.vertex_count();
			p.prepared.triangles += s.indices.size() / 3;
			for (size_t k = 0; k < 3; ++k) {
				p.bounds_min[k] = std::min(p.bounds_min[k], s.aabb_min[k]);
				p.bounds_max[k] = std::max(p.bounds_max[k], s.aabb_max[k]);
			}
		}
		out.push_back(std::move(p));
	}
	return out;
}

// INFERRED: a wheel's mesh part is the one whose pivot lies within half a radius of the wheel's centre and whose half
// height is within half a radius of its radius. Settle: a data link from a wheel component to its mesh part.
std::vector<int8_t> vehicle_wheel_parts(const VehicleMeshKind &p_kind, std::span<const VehicleWheelRest> p_wheels) {
	std::vector<int8_t> out(p_kind.parts.size(), -1);
	for (size_t w = 0; w < p_wheels.size(); ++w) {
		const VehicleWheelRest &wheel = p_wheels[w];
		float best = std::numeric_limits<float>::max();
		int found = -1;
		for (size_t p = 0; p < p_kind.parts.size(); ++p) {
			const VehicleMeshPart &part = p_kind.parts[p];
			if (out[p] >= 0 || part.component) {
				continue;
			}
			const core::Vec3 &at = part.part_transform.trans;
			const float dx = at[0] - wheel.centre[0], dy = at[1] - wheel.centre[1], dz = at[2] - wheel.centre[2];
			const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
			const float half_height = 0.5f * (part.part_bounds_max[1] - part.part_bounds_min[1]);
			if (distance < 0.5f * wheel.radius && std::fabs(half_height - wheel.radius) < 0.5f * wheel.radius &&
					distance < best) {
				best = distance;
				found = int(p);
			}
		}
		if (found >= 0) {
			out[size_t(found)] = int8_t(w);
		}
	}
	return out;
}

core::Result<std::unique_ptr<VehicleMeshSet>> load_vehicle_meshes(const core::EbxResolver &p_db,
		const core::LevelMount &p_mount, std::span<const VehicleMeshSpec> p_specs, core::Cache *p_cache,
		const LookEnvState *p_look) {
	const auto start = std::chrono::steady_clock::now();
	auto set = std::make_unique<VehicleMeshSet>();
	const std::vector<std::string> databases = variation_database_names(p_mount);
	std::unique_ptr<LookResolver> look = LookResolver::open(p_mount);
	if (!look) {
		set->notes.push_back("no level shader database: every vehicle slot is drawn opaque");
	}
	for (const VehicleMeshSpec &spec : p_specs) {
		const std::string what = "vehicle " + spec.blueprint;
		if (spec.mesh.empty()) {
			return core::make_error(what + ": no Mesh");
		}
		VehicleMeshKind kind;
		kind.blueprint = spec.blueprint;
		kind.mesh = spec.mesh;
		std::vector<std::pair<std::string, core::Transform>> meshes{ { spec.mesh, core::Transform::identity() } };
		meshes.insert(meshes.end(), spec.component_meshes.begin(), spec.component_meshes.end());
		for (size_t m = 0; m < meshes.size(); ++m) {
			const std::string &name = meshes[m].first;
			const core::gameplay::VehicleSkinnedMeshDef *skinned_def = nullptr;
			for (const core::gameplay::VehicleSkinnedMeshDef &s : spec.skinned_meshes) {
				if (m > 0 && s.mesh == name && s.model_transform == meshes[m].second &&
						std::none_of(kind.skinned.begin(), kind.skinned.end(),
								[&](const VehicleSkinnedMeshKind &k) { return k.mesh_index == m; })) {
					skinned_def = &s;
					break;
				}
			}
			core::Result<MeshMaterials> materials = mesh_materials(p_db, name, 0, databases);
			if (!materials) {
				return core::error_at(what + ": " + name, materials.error());
			}
			// STAND-IN: LOD 0 at every distance, split per part; skinned components bind their SkeletonAsset and
			// draw through Godot's skeleton. Settle: the vehicles' LOD distances read.
			MeshRequest request;
			request.lods = { 0 };
			request.filter = core::res::SubsetFilter::Drawn;
			core::Result<MeshHead> head = read_mesh_head(p_mount, name);
			if (!head) {
				return core::error_at(what + ": " + name, head.error());
			}
			anim::Skeleton rig;
			anim::SkinBinds binds;
			anim::EbxSkeleton ebx_skeleton;
			if (skinned_def != nullptr) {
				const core::EbxPartition *skel_part = p_db.partition_by_name(skinned_def->skeleton);
				if (skel_part == nullptr) {
					return core::make_error(what + ": " + name + ": no skeleton partition " + skinned_def->skeleton);
				}
				core::Result<anim::EbxSkeleton> ebx = anim::read_ebx_skeleton(*skel_part, skinned_def->skeleton);
				if (!ebx) {
					return core::error_at(what + ": " + name, ebx.error());
				}
				ebx_skeleton = std::move(*ebx);
				core::Result<anim::Skeleton> rig_result = anim::skeleton_from_ebx(ebx_skeleton);
				if (!rig_result) {
					return core::error_at(what + ": " + name, rig_result.error());
				}
				rig = std::move(*rig_result);
				if (head->mesh.lods.empty()) {
					return core::make_error(what + ": " + name + ": no skeleton LOD 0");
				}
				core::Result<std::vector<std::vector<int32_t>>> lanes =
						binds.bind_lod(head->mesh.lods[0], ebx_skeleton, rig);
				if (!lanes) {
					return core::error_at(what + ": " + name, lanes.error());
				}
				request.lane_binds = &*lanes;
				core::Result<CachedMesh> mesh = load_mesh_cached(p_cache, p_mount, *head, request);
				if (!mesh) {
					return core::error_at(what + ": " + name, mesh.error());
				}
				if (mesh->mesh.meshes.size() != 1) {
					return core::make_error(what + ": " + name + ": no LOD 0 prepared");
				}
				VehicleSkinnedMeshKind sk;
				sk.mesh_index = uint32_t(m);
				sk.prepared = mesh->mesh.meshes[0];
				sk.rig = rig;
				sk.binds = std::move(binds);
				sk.def = *skinned_def;
				core::gameplay::WorkBudget budget;
				sk.skeleton_def = core::gameplay::read_vehicle_skeleton(p_db, skinned_def->skeleton, budget);
				kind.skinned.push_back(std::move(sk));
			}
			const std::vector<core::res::MeshPart> no_parts;
			const std::vector<core::res::MeshPart> &lod_parts =
					head->mesh.lods.empty() ? no_parts : head->mesh.lods[0].parts;
			PreparedMesh prepared;
			if (skinned_def != nullptr) {
				for (const VehicleSkinnedMeshKind &sk : kind.skinned) {
					if (sk.mesh_index == m) {
						prepared = sk.prepared;
					}
				}
			} else {
				core::Result<CachedMesh> mesh = load_mesh_cached(p_cache, p_mount, name, request);
				if (!mesh) {
					return core::error_at(what + ": " + name, mesh.error());
				}
				prepared = mesh->mesh.meshes[0];
				if (m == 0) {
					kind.cache = mesh->item;
				}
			}
			for (VehicleMeshPart &part : split_mesh_parts(prepared)) {
				if (part.part < lod_parts.size()) {
					part.part_transform = lod_parts[part.part].transform;
					part.part_bounds_min = lod_parts[part.part].bounds_min;
					part.part_bounds_max = lod_parts[part.part].bounds_max;
				}
				part.component = m > 0;
				part.skinned = skinned_def != nullptr;
				part.rest = meshes[m].second;
				kind.parts.push_back(std::move(part));
				kind.part_mesh.push_back(uint8_t(m));
			}
			std::vector<LookMaterial> looks(materials->slots.size());
			for (size_t i = 0; look && i < looks.size(); ++i) {
				// INFERRED: a TrackComponentData mesh's material scrolls its UVs through uv_offset.
				// Settle: the retail track material's UV channel and scroll axis.
				looks[i] = look->resolve(materials->slots[i], name, LookPrograms::Deferred, LookLighting::LightProbe, false,
						skinned_def != nullptr && skinned_def->track);
				for (const std::string &engine : p_look != nullptr ? bind_look_engine_constants(looks[i], *p_look)
																   : std::vector<std::string>{}) {
					set->notes.push_back(what + ": engine constant " + engine + " without a value");
				}
			}
			kind.looks.push_back(std::move(looks));
			kind.materials.push_back(std::move(*materials));
		}
		set->kinds.push_back(std::move(kind));
	}
	SlotTextureWants wants;
	for (const VehicleMeshKind &kind : set->kinds) {
		for (size_t p = 0; p < kind.parts.size(); ++p) {
			wants.add(kind.materials[kind.part_mesh[p]], kind.parts[p].prepared.surfaces);
			wants.add_looks(kind.looks[kind.part_mesh[p]], kind.parts[p].prepared.surfaces);
		}
	}
	set->textures = load_slot_textures(p_mount, wants, "vehicle", set->notes);
	set->seconds = core::seconds_since(start);
	return set;
}

}
