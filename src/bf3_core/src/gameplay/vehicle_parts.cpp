#include "bf3/core/gameplay/vehicle_parts.h"

#include "bf3/core/level/level_transform.h"
#include "ebx_fields.h"
#include "gameplay_read.h"

#include <cmath>
#include <optional>
#include <set>
#include <utility>

namespace bf3::core::gameplay {

using namespace detail;

namespace {

core::Transform to_model(const level::LevelTransform &p_t) {
	return { p_t.right, p_t.up, p_t.forward, p_t.trans };
}

core::Transform local_transform(const EbxInstance &p_component) {
	const Result<level::LevelTransform> local = component_transform(p_component);
	return to_model(local ? *local : level::LevelTransform::identity());
}

std::optional<core::Transform> pose_transform(const EbxValue &p_value) {
	const std::optional<std::array<core::Vec3, 4>> rows = p_value.as_transform();
	if (!rows) {
		return std::nullopt;
	}
	return core::Transform{ (*rows)[0], (*rows)[1], (*rows)[2], (*rows)[3] };
}

void read_poses(const EbxStruct &p_skeleton, std::string_view p_field, std::vector<core::Transform> &r_out) {
	const std::optional<EbxValue> v = p_skeleton.get(p_field);
	if (!v || !v->as_array()) {
		return;
	}
	for (const EbxValue e : *v->as_array()) {
		if (const std::optional<core::Transform> t = pose_transform(e)) {
			r_out.push_back(*t);
		}
	}
}

}

VehicleWheelPhysics wheel_physics_of(std::string_view p_name) {
	if (p_name == "wptNormal") {
		return VehicleWheelPhysics::Normal;
	}
	if (p_name == "wptFollow") {
		return VehicleWheelPhysics::Follow;
	}
	if (p_name == "wptStatic") {
		return VehicleWheelPhysics::Static;
	}
	return VehicleWheelPhysics::Other;
}

int32_t VehicleSkeletonDef::find(std::string_view p_name) const {
	for (size_t i = 0; i < bone_names.size(); ++i) {
		if (bone_names[i] == p_name) {
			return int32_t(i);
		}
	}
	return -1;
}

// SOURCE: notes R23-VG-parts A2/C3/C4 and its checker C1/C6/C23: FakePhysicsData fields and their subclasses.
VehicleFakePhysicsDef read_fake_physics(const EbxResolver &p_db, const EbxInstance &p_instance, WorkBudget &r_budget,
		size_t p_depth) {
	VehicleFakePhysicsDef out;
	const EbxStruct d = p_instance.data();
	out.spring = !p_instance.is_a("FakeHingeData");
	out.start_speed = float(number_or(d, "StartSpeed", 0));
	out.gravity_modifier = float(number_or(d, "GravityModifier", 0));
	out.start_dampening = float(number_or(d, "StartDampening", 0));
	out.end_dampening = float(number_or(d, "EndDampening", 0));
	out.min_speed = float(number_or(d, "MinSpeed", 0));
	out.max_speed = float(number_or(d, "MaxSpeed", 0));
	out.mass = float(number_or(d, "Mass", 0));
	out.progressive_exponent = float(number_or(d, "ProgressiveExponent", 0));
	if (out.spring) {
		out.direction = vec3(d, "Direction").value_or(core::Vec3{});
		out.length = float(number_or(d, "Length", 0));
		out.acceleration = float(number_or(d, "Acceleration", 0));
		out.damping = float(number_or(d, "Damping", 0));
	} else {
		out.pivot = vec3(d, "Pivot").value_or(core::Vec3{});
		out.rotation_axis = vec3(d, "RotationAxis").value_or(core::Vec3{ 0, 0, 0 });
		out.extension_axis = vec3(d, "ExtensionAxis").value_or(core::Vec3{ 0, 0, 0 });
		out.min_angle = float(number_or(d, "MinAngle", 0));
		out.max_angle = float(number_or(d, "MaxAngle", 0));
		out.angular_dampening = float(number_or(d, "AngularDampening", 0));
		out.pullback_acceleration = float(number_or(d, "PullbackAcceleration", 0));
		out.inertia_modifier = float(number_or(d, "InertiaModifier", 1));
	}
	if (p_depth < kMaxFakePhysicsDepth) {
		if (const std::optional<EbxInstance> child = p_db.follow(d, "ChildFakePhysics")) {
			out.child_fake_physics = true;
			if (r_budget.take_type(child->data())) {
				out.children.push_back(read_fake_physics(p_db, *child, r_budget, p_depth + 1));
			}
		}
	}
	const Status status = r_budget.status();
	(void)status;
	return out;
}

// SOURCE: notes R23-VG-parts A2/C5 and its checker C1/C6 (SkeletonAsset BoneNames, Hierarchy, LocalPose, ModelPose).
VehicleSkeletonDef read_vehicle_skeleton(const EbxResolver &p_db, std::string_view p_name, WorkBudget &r_budget) {
	VehicleSkeletonDef out;
	const EbxPartition *part = p_db.partition_by_name(p_name);
	if (part == nullptr) {
		return out;
	}
	const EbxInstance prim = part->primary();
	if (!prim.is_a("SkeletonAsset") || !r_budget.take_type(prim.data())) {
		return out;
	}
	const EbxStruct s = prim.data();
	if (const std::optional<EbxValue> names = s.get("BoneNames"); names && names->as_array()) {
		for (const EbxValue v : *names->as_array()) {
			out.bone_names.push_back(copy_text(r_budget, v.as_str().value_or("")));
		}
	}
	if (const std::optional<EbxValue> hierarchy = s.get("Hierarchy"); hierarchy && hierarchy->as_array()) {
		for (const EbxValue v : *hierarchy->as_array()) {
			out.parents.push_back(v.as_i32().value_or(-2));
		}
	}
	read_poses(s, "LocalPose", out.local_pose);
	read_poses(s, "ModelPose", out.model_pose);
	return out;
}

// SOURCE: notes R23-VG-parts A2/A4/B1/C5 and its checker C5/C14/C24: MeshComponentData / TrackComponentData data.
VehicleSkinnedMeshDef read_skinned_mesh_component(const EbxResolver &p_db, const EbxInstance &p_component,
		WorkBudget &r_budget) {
	VehicleSkinnedMeshDef out;
	const EbxStruct c = p_component.data();
	out.mesh = ref_name(r_budget, p_db, c, "Mesh");
	out.skeleton = ref_name(r_budget, p_db, c, "Skeleton");
	out.transform = local_transform(p_component);
	if (p_component.is_a("TrackComponentData")) {
		out.track = true;
		out.scroll_factor = float(number_or(c, "ScrollFactor", 0));
	}
	for (const EbxInstance &entry : follow_all(r_budget, p_db, c, "BoneFakePhysics")) {
		if (!entry.is_a("BoneFakePhysicsData")) {
			continue;
		}
		VehicleBoneFakePhysicsDef b;
		b.bone_id = int32_t(number_or(entry.data(), "BoneId", -1));
		b.bone_name = text(r_budget, entry.data(), "BoneName");
		if (const std::optional<EbxInstance> fake = p_db.follow(entry.data(), "FakePhysics");
				fake && r_budget.take_type(fake->data())) {
			b.physics = read_fake_physics(p_db, *fake, r_budget);
		}
		out.bone_fake_physics.push_back(std::move(b));
	}
	if (out.track) {
		for (const EbxInstance &child : follow_all(r_budget, p_db, c, "Components")) {
			if (!child.is_a("TrackWheelComponentData")) {
				continue;
			}
			VehicleTrackWheelDef w;
			w.physics = wheel_physics_of(text_view(child.data(), "PhysicsType"));
			w.bone_name = text(r_budget, child.data(), "BoneName");
			w.transform = local_transform(child);
			out.track_wheels.push_back(std::move(w));
		}
	}
	return out;
}

// SOURCE: notes R23-VG-parts D1/D2 and its checker C28/C31: wreck PhysicsEntityData RigidBodies.
bool read_wreck_physics(const EbxResolver &p_db, const EbxInstance &p_banger, WorkBudget &r_budget,
		std::vector<VehicleWreckBodyDef> &r_bodies) {
	const std::optional<EbxInstance> physics = p_db.follow(p_banger.data(), "PhysicsData");
	if (!physics || !physics->is_a("PhysicsEntityData") || !r_budget.take_type(physics->data())) {
		return false;
	}
	const EbxStruct p = physics->data();
	const OptionalEbxArray bodies = array_of(r_budget, p, "RigidBodies");
	if (!bodies) {
		return true;
	}
	for (const EbxValue element : *bodies) {
		const std::optional<EbxRef> ref = element.as_ref();
		const std::optional<EbxInstance> body = ref ? p_db.resolve(physics->partition(), *ref) : std::nullopt;
		if (!body || !r_budget.take_type(body->data())) {
			continue;
		}
		const EbxStruct b = body->data();
		VehicleWreckBodyDef d;
		d.body_type = text(r_budget, b, "RigidBodyType");
		d.motion_type = text(r_budget, b, "MotionType");
		d.mass = float(number_or(b, "Mass", 0));
		d.friction = float(number_or(b, "Friction", 0));
		d.restitution = float(number_or(b, "Restitution", 0));
		d.linear_damping = float(number_or(b, "LinearVelocityDamping", -1));
		d.angular_damping = float(number_or(b, "AngularVelocityDamping", -1));
		d.inertia_modifier = vec3(b, "InertiaModifier").value_or(core::Vec3{ 1, 1, 1 });
		r_bodies.push_back(std::move(d));
	}
	return true;
}

namespace {

void read_vehicle_parts_at(const EbxResolver &p_db, const EbxInstance &p_container, WorkBudget &r_budget,
		int32_t p_parent, size_t p_depth, std::set<std::pair<const EbxPartition *, uint32_t>> &r_seen,
		std::vector<VehiclePartDef> &r_parts) {
	if (p_depth > kMaxVehicleComponentDepth || r_parts.size() >= kMaxVehicleComponents) {
		return;
	}
	for (const EbxInstance &component : follow_all(r_budget, p_db, p_container.data(), "Components")) {
		if (!component.is_a("ComponentData") || r_parts.size() >= kMaxVehicleComponents ||
				!r_seen.emplace(&component.partition(), component.index()).second) {
			continue;
		}
		if (component.type_name() == "PartComponentData") {
			VehiclePartDef part;
			part.parent = p_parent;
			part.transform = local_transform(component);
			for (const EbxInstance &state : follow_all(r_budget, p_db, component.data(), "HealthStates")) {
				if (!state.is_a("HealthStateData")) {
					continue;
				}
				VehiclePartHealthStateDef h;
				const std::optional<double> index = number(state.data(), "PartIndex");
				h.part_index =
						index && *index >= 0 && *index <= double(0xFFFFFFFFu) ? uint32_t(*index) : 0xFFFFFFFFu;
				h.health = float(number_or(state.data(), "Health", 0));
				h.physics_enabled = boolean(state.data(), "PhysicsEnabled").value_or(false);
				h.copy_damage_to_banger = boolean(state.data(), "CopyDamageToBanger").value_or(false);
				h.banger_blueprint = ref_name(r_budget, p_db, state.data(), "SpawnedBangerBlueprint");
				part.health_states.push_back(std::move(h));
			}
			const int32_t at = int32_t(r_parts.size());
			r_parts.push_back(std::move(part));
			read_vehicle_parts_at(p_db, component, r_budget, at, p_depth + 1, r_seen, r_parts);
		} else {
			read_vehicle_parts_at(p_db, component, r_budget, p_parent, p_depth + 1, r_seen, r_parts);
		}
	}
}

}

// SOURCE: notes R23-VG-parts A1/C7 and its checker C7 (M1A2 87 PartComponentData, 10 empty HealthStates).
void read_vehicle_parts(const EbxResolver &p_db, const EbxInstance &p_entity, WorkBudget &r_budget,
		std::vector<VehiclePartDef> &r_parts) {
	std::set<std::pair<const EbxPartition *, uint32_t>> seen;
	read_vehicle_parts_at(p_db, p_entity, r_budget, -1, 0, seen, r_parts);
}

// SOURCE: notes R23-VG-parts D1/D2 and its checker C27: whole-object alive PartIndex 27 (M1A2/HMMWV), 40 (T90).
void read_whole_object_health(const EbxResolver &p_db, const EbxInstance &p_entity, WorkBudget &r_budget,
		uint32_t &r_alive_part_index, bool &r_destroyed_copy_damage_to_banger) {
	for (const EbxInstance &component : follow_all(r_budget, p_db, p_entity.data(), "Components")) {
		if (!component.is_a("PartComponentData") || !component.get("VehicleConfig")) {
			continue;
		}
		bool alive = false;
		for (const EbxInstance &state : follow_all(r_budget, p_db, component.data(), "HealthStates")) {
			if (!state.is_a("HealthStateData")) {
				continue;
			}
			const std::optional<double> part = number(state.data(), "PartIndex");
			const float health = float(number_or(state.data(), "Health", 0));
			if (part && *part == double(0xFFFFFFFFu) && health <= 0) {
				r_destroyed_copy_damage_to_banger = boolean(state.data(), "CopyDamageToBanger").value_or(false);
			} else if (!alive && health > 0 && part && *part <= double(0xFFFFFFFEu)) {
				r_alive_part_index = uint32_t(*part);
				alive = true;
			}
		}
		return;
	}
}

}
