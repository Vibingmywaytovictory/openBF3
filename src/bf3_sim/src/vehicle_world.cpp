#include "vehicle_world_internal.h"

#include "bf3/core/util/finite.h"

#include "jolt_convert.h"
#include "jolt_runtime.h"
#include "static_world_internal.h"
#include "vehicles/land_drive.h"
#include "vehicles/land_model.h"

#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace bf3::sim {

namespace {

constexpr JPH::BroadPhaseLayer kStaticBroadPhase(0);
constexpr JPH::BroadPhaseLayer kMovingBroadPhase(1);
constexpr JPH::ObjectLayer kVehicleLayer = kVehicleObjectLayer;
constexpr uint32_t kObjectLayers = kVehicleObjectLayer + 1u;

class VehicleBroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
	JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
	JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer p_layer) const override {
		return p_layer < kStaticLayerCount ? kStaticBroadPhase : kMovingBroadPhase;
	}
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
	const char *GetBroadPhaseLayerName(JPH::BroadPhaseLayer p_layer) const override { return p_layer == kStaticBroadPhase ? "STATIC" : "MOVING"; }
#endif
};

class VehicleObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
	bool ShouldCollide(JPH::ObjectLayer p_layer, JPH::BroadPhaseLayer) const override { return p_layer >= kStaticLayerCount && p_layer < kObjectLayers; }
};

class VehicleObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
	bool ShouldCollide(JPH::ObjectLayer p_a, JPH::ObjectLayer p_b) const override {
		if (p_a == kVehicleLayer || p_b == kVehicleLayer) {
			const JPH::ObjectLayer other = p_a == kVehicleLayer ? p_b : p_a;
			return other == kVehicleLayer || other == JPH::ObjectLayer(StaticLayer::Collision);
		}
		return p_a >= kStaticLayerCount || p_b >= kStaticLayerCount;
	}
};

// STAND-IN: a chassis on static ground takes its own friction, two dynamic bodies the geometric mean; R-G1 checker 4's
// chassis friction switch (chassis_friction) is not applied. Settle: apply that switch.
float combine_contact_friction(const JPH::Body &p_body1, const JPH::SubShapeID &, const JPH::Body &p_body2, const JPH::SubShapeID &) {
	if (p_body1.IsStatic()) {
		return p_body2.GetFriction();
	}
	if (p_body2.IsStatic()) {
		return p_body1.GetFriction();
	}
	return JPH::Sqrt(p_body1.GetFriction() * p_body2.GetFriction());
}

using bf3::core::finite;

namespace body_at {
constexpr size_t kActive = 0, kPosition = 1, kRotation = 13, kLinear = 29, kAngular = 41, kForce = 53, kTorque = 65, kSpheres = 77, kTimer = 125,
				 kAllowSleeping = 129;
}
static_assert(body_at::kAllowSleeping + 1 == kJoltBodyStreamBytes);

namespace constraint_at {
constexpr size_t kEnabled = 0, kController = 1, kWheels = 45, kWheelBytes = 68;
constexpr size_t kForward = 0, kRight = 4, kBrake = 8, kHandBrake = 12, kPreviousDt = 16, kRpm = 20, kGear = 24, kClutch = 28, kSwitch = 32, kRelease = 36,
				 kLatency = 40;
constexpr size_t kSpin = 0, kAngle = 4, kContactBody = 8, kContactPosition = 12, kContactNormal = 24, kContactLateral = 36, kSuspension = 48,
				 kLambdaSuspension = 52, kLambdaMaxUp = 56, kLambdaLongitudinal = 60, kLambdaLateral = 64;
}
static_assert(constraint_at::kWheels + constraint_at::kWheelBytes * 4 + 20 == jolt_vehicle_constraint_stream_bytes(4));

template <typename T>
void put(std::vector<uint8_t> &r_bytes, size_t p_at, const T &p_value) {
	std::memcpy(r_bytes.data() + p_at, &p_value, sizeof(T));
}

template <typename T>
T get(const std::vector<uint8_t> &p_bytes, size_t p_at) {
	T v;
	std::memcpy(&v, p_bytes.data() + p_at, sizeof(T));
	return v;
}

void put_bytes(std::vector<uint8_t> &r_bytes, size_t p_at, const void *p_data, size_t p_size) {
	std::memcpy(r_bytes.data() + p_at, p_data, p_size);
}

void get_bytes(const std::vector<uint8_t> &p_bytes, size_t p_at, void *r_data, size_t p_size) {
	std::memcpy(r_data, p_bytes.data() + p_at, p_size);
}

bool same_world_keys(const VehicleTuning &p_a, const VehicleTuning &p_b) {
	return std::memcmp(&p_a.gravity, &p_b.gravity, sizeof(float)) == 0 && std::memcmp(&p_a.ground_friction, &p_b.ground_friction, sizeof(float)) == 0 &&
			p_a.collision_steps == p_b.collision_steps && p_a.velocity_steps == p_b.velocity_steps && p_a.position_steps == p_b.position_steps;
}

uint64_t fnv_bytes(uint64_t p_hash, const void *p_data, size_t p_size) {
	const unsigned char *b = static_cast<const unsigned char *>(p_data);
	for (size_t i = 0; i < p_size; ++i) {
		p_hash ^= b[i];
		p_hash *= 0x100000001B3ull;
	}
	return p_hash;
}

uint64_t snapshot_hash(const std::vector<uint8_t> &p_jolt, const std::vector<VehicleDriverState> &p_drivers) {
	uint64_t h = fnv_bytes(0xCBF29CE484222325ull, p_jolt.data(), p_jolt.size());
	for (const VehicleDriverState &d : p_drivers) {
		h = fnv_bytes(h, &d.steer_filter, sizeof(d.steer_filter));
		h = fnv_bytes(h, &d.throttle_filter, sizeof(d.throttle_filter));
		h = fnv_bytes(h, &d.brake_filter, sizeof(d.brake_filter));
		h = fnv_bytes(h, &d.stand_still_ticks, sizeof(d.stand_still_ticks));
		h = fnv_bytes(h, &d.reversing, sizeof(d.reversing));
		h = fnv_bytes(h, &d.engine_rpm, sizeof(d.engine_rpm));
		h = fnv_bytes(h, &d.gearbox, sizeof(d.gearbox));
		h = fnv_bytes(h, &d.substep_clock, sizeof(d.substep_clock));
		h = fnv_bytes(h, &d.stuck_seconds, sizeof(d.stuck_seconds));
		for (const VehicleTyreState &t : d.tyres) {
			h = fnv_bytes(h, &t.slip_ratio_sum, sizeof(t.slip_ratio_sum));
			h = fnv_bytes(h, &t.slip_angle_sum, sizeof(t.slip_angle_sum));
			h = fnv_bytes(h, &t.track_steer, sizeof(t.track_steer));
			h = fnv_bytes(h, &t.slip_ratio_samples, sizeof(t.slip_ratio_samples));
			h = fnv_bytes(h, &t.slip_angle_samples, sizeof(t.slip_angle_samples));
			h = fnv_bytes(h, &t.grip, sizeof(t.grip));
		}
	}
	return h;
}

JPH::EStateRecorderState jolt_section(VehicleSnapshotSection p_section) {
	switch (p_section) {
		case VehicleSnapshotSection::Global:
			return JPH::EStateRecorderState::Global;
		case VehicleSnapshotSection::Bodies:
			return JPH::EStateRecorderState::Bodies;
		case VehicleSnapshotSection::Contacts:
			return JPH::EStateRecorderState::Contacts;
		case VehicleSnapshotSection::Constraints:
			return JPH::EStateRecorderState::Constraints;
	}
	return JPH::EStateRecorderState::None;
}

}

void ByteStateRecorder::WriteBytes(const void *p_data, size_t p_size) {
	if (out_ == nullptr) {
		failed_ = true;
		return;
	}
	const uint8_t *b = static_cast<const uint8_t *>(p_data);
	out_->insert(out_->end(), b, b + p_size);
}

void ByteStateRecorder::ReadBytes(void *p_data, size_t p_size) {
	if (failed_ || in_.size() - at_ < p_size) {
		failed_ = true;
		std::memset(p_data, 0, p_size);
		return;
	}
	std::memcpy(p_data, in_.data() + at_, p_size);
	at_ += p_size;
}

void VehicleContactCounter::count(const JPH::Body &p_body1, const JPH::Body &p_body2, const JPH::ContactManifold &p_manifold) {
	if (contacts == nullptr) {
		return;
	}
	const JPH::Body *bodies[2] = { &p_body1, &p_body2 };
	for (size_t i = 0; i < 2; ++i) {
		const JPH::Body &self = *bodies[i];
		const JPH::Body &other = *bodies[1 - i];
		if (self.GetObjectLayer() != kVehicleLayer) {
			continue;
		}
		const uint32_t index = self.GetID().GetIndex();
		if (index < static_bodies || index - static_bodies >= contacts->size()) {
			continue;
		}
		VehicleContacts &c = (*contacts)[index - static_bodies];
		if (other.IsStatic()) {
			c.chassis_static_contacts = uint16_t(std::min<uint32_t>(c.chassis_static_contacts + 1u, 0xFFFFu));
		} else if (other.GetObjectLayer() == kVehicleLayer) {
			c.chassis_vehicle_contacts = uint16_t(std::min<uint32_t>(c.chassis_vehicle_contacts + 1u, 0xFFFFu));
		}
		c.max_penetration = std::max(c.max_penetration, p_manifold.mPenetrationDepth);
	}
}

bool VehicleContactCounter::owner(
		const JPH::Body &p_fixed, const JPH::SubShapeID &p_sub, uint32_t &r_object, uint32_t &r_box) const {
	const uint64_t user = p_fixed.GetUserData();
	r_object = kNoStaticObject;
	r_box = kNoVehicleBox;
	if ((user & kVehicleBoxUser) != 0) {
		r_box = uint32_t(user & 0xFFFF'FFFFu);
		return true;
	}
	if (shapes != nullptr) {
		r_object = static_object_of(*shapes, user, p_sub);
	}
	return r_object != kNoStaticObject;
}

void VehicleContactCounter::record(const VehicleObjectContact &p_contact) {
	if (objects == nullptr) {
		return;
	}
	for (const VehicleObjectContact &c : *objects) {
		if (c.slot == p_contact.slot && c.object == p_contact.object && c.box == p_contact.box) {
			return;
		}
	}
	objects->push_back(p_contact);
}

// WHY: a dropped object's triangles stay in the cooked tiles, so its contacts are refused here; a contact the gate
// passes (it breaks what it hits) is recorded and refused too.
JPH::ValidateResult VehicleContactCounter::OnContactValidate(const JPH::Body &p_body1, const JPH::Body &p_body2,
		JPH::RVec3Arg p_base, const JPH::CollideShapeResult &p_result) {
	if (dropped == nullptr && gate == nullptr) {
		return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
	}
	const bool second = p_body2.IsStatic();
	const JPH::Body &fixed = second ? p_body2 : p_body1;
	const JPH::Body &moving = second ? p_body1 : p_body2;
	if (!fixed.IsStatic() || moving.GetObjectLayer() != kVehicleLayer) {
		return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
	}
	uint32_t object = kNoStaticObject;
	uint32_t box = kNoVehicleBox;
	if (!owner(fixed, second ? p_result.mSubShapeID2 : p_result.mSubShapeID1, object, box)) {
		return JPH::ValidateResult::AcceptContact;
	}
	if (object != kNoStaticObject && dropped != nullptr && StaticDrops::holds(*dropped, object)) {
		return JPH::ValidateResult::RejectContact;
	}
	const uint32_t index = moving.GetID().GetIndex();
	if (gate == nullptr || index < static_bodies || contacts == nullptr || index - static_bodies >= contacts->size()) {
		return JPH::ValidateResult::AcceptContact;
	}
	const JPH::RVec3 at = p_base + (second ? p_result.mContactPointOn2 : p_result.mContactPointOn1);
	VehicleObjectContact c;
	c.slot = VehicleSlot(index - static_bodies);
	c.object = object;
	c.box = box;
	c.point = from_jolt(JPH::Vec3(at));
	c.velocity = from_jolt(moving.GetPointVelocity(at));
	c.mass = moving.GetMotionProperties()->GetInverseMass() > 0.0f
			? 1.0f / moving.GetMotionProperties()->GetInverseMass()
			: 0.0f;
	if (!(*gate)(c)) {
		return JPH::ValidateResult::AcceptContact;
	}
	c.passed = true;
	record(c);
	return JPH::ValidateResult::RejectContact;
}

// INFERRED: a contact reaches the trees on its first touch only, as Havok's contact-point-added callback would.
// Settle: the callback the tree's collision listener uses (notes R13-VG-nodes N1).
void VehicleContactCounter::touch(
		const JPH::Body &p_body1, const JPH::Body &p_body2, const JPH::ContactManifold &p_manifold) {
	const bool second = p_body2.IsStatic();
	const JPH::Body &fixed = second ? p_body2 : p_body1;
	const JPH::Body &moving = second ? p_body1 : p_body2;
	if (objects == nullptr || !fixed.IsStatic() || moving.GetObjectLayer() != kVehicleLayer) {
		return;
	}
	uint32_t object = kNoStaticObject;
	uint32_t box = kNoVehicleBox;
	if (!owner(fixed, second ? p_manifold.mSubShapeID2 : p_manifold.mSubShapeID1, object, box)) {
		return;
	}
	const uint32_t index = moving.GetID().GetIndex();
	if (index < static_bodies || contacts == nullptr || index - static_bodies >= contacts->size() ||
			p_manifold.mRelativeContactPointsOn1.empty()) {
		return;
	}
	const JPH::RVec3 at =
			second ? p_manifold.GetWorldSpaceContactPointOn2(0) : p_manifold.GetWorldSpaceContactPointOn1(0);
	VehicleObjectContact c;
	c.slot = VehicleSlot(index - static_bodies);
	c.object = object;
	c.box = box;
	c.point = from_jolt(JPH::Vec3(at));
	c.velocity = from_jolt(moving.GetPointVelocity(at));
	c.mass = moving.GetMotionProperties()->GetInverseMass() > 0.0f
			? 1.0f / moving.GetMotionProperties()->GetInverseMass()
			: 0.0f;
	record(c);
}

// STAND-IN: a wheel whose cast meets a dropped object's triangle is cast again as a ray along its suspension that
// skips them, in place of its own cast shape. Settle: wheel casts that skip a dropped object's triangles.
bool DroppingWheelTester::Collide(JPH::PhysicsSystem &r_system, const JPH::VehicleConstraint &p_constraint,
		JPH::uint p_wheel, JPH::RVec3Arg p_origin, JPH::Vec3Arg p_direction, const JPH::BodyID &p_vehicle,
		JPH::Body *&r_body, JPH::SubShapeID &r_sub, JPH::RVec3 &r_position, JPH::Vec3 &r_normal,
		float &r_length) const {
	if (!inner_->Collide(r_system, p_constraint, p_wheel, p_origin, p_direction, p_vehicle, r_body, r_sub, r_position,
				r_normal, r_length)) {
		return false;
	}
	if (contacts_.dropped == nullptr || r_body == nullptr || !r_body->IsStatic() || contacts_.shapes == nullptr) {
		return true;
	}
	const StaticDrops::Set &dropped = *contacts_.dropped;
	const StaticWorldShapes::Impl &shapes = *contacts_.shapes;
	const uint32_t object = static_object_of(shapes, r_body->GetUserData(), r_sub);
	if (object == kNoStaticObject || !StaticDrops::holds(dropped, object)) {
		return true;
	}
	const JPH::WheelSettings &wheel = *p_constraint.GetWheel(p_wheel)->GetSettings();
	const float reach = wheel.mSuspensionMaxLength + wheel.mRadius;
	const JPH::RRayCast ray{ p_origin, reach * p_direction };
	const JPH::BodyInterface &bi = r_system.GetBodyInterfaceNoLock();
	class Skip final : public JPH::CastRayCollector {
	public:
		Skip(const JPH::BodyInterface &p_bodies, const StaticWorldShapes::Impl &p_shapes,
				const StaticDrops::Set &p_dropped) : bodies_(p_bodies), shapes_(p_shapes), dropped_(p_dropped) {}
		void AddHit(const JPH::RayCastResult &p_hit) override {
			const uint32_t o = static_object_of(shapes_, bodies_.GetUserData(p_hit.mBodyID), p_hit.mSubShapeID2);
			if ((o != kNoStaticObject && StaticDrops::holds(dropped_, o)) || p_hit.mFraction >= GetEarlyOutFraction()) {
				return;
			}
			hit = p_hit;
			found = true;
			UpdateEarlyOutFraction(p_hit.mFraction);
		}
		JPH::RayCastResult hit;
		bool found = false;

	private:
		const JPH::BodyInterface &bodies_;
		const StaticWorldShapes::Impl &shapes_;
		const StaticDrops::Set &dropped_;
	};
	Skip collector(bi, shapes, dropped);
	const JPH::DefaultBroadPhaseLayerFilter broad(
			r_system.GetObjectVsBroadPhaseLayerFilter(), inner_->GetObjectLayer());
	const JPH::DefaultObjectLayerFilter layers(r_system.GetObjectLayerPairFilter(), inner_->GetObjectLayer());
	const JPH::IgnoreSingleBodyFilter body(p_vehicle);
	r_system.GetNarrowPhaseQueryNoLock().CastRay(ray, JPH::RayCastSettings(), collector, broad, layers, body);
	if (!collector.found) {
		return false;
	}
	const JPH::BodyLockRead lock(r_system.GetBodyLockInterfaceNoLock(), collector.hit.mBodyID);
	if (!lock.Succeeded()) {
		return false;
	}
	r_body = const_cast<JPH::Body *>(&lock.GetBody());
	r_sub = collector.hit.mSubShapeID2;
	r_position = ray.GetPointOnRay(collector.hit.mFraction);
	r_normal = r_body->GetWorldSpaceSurfaceNormal(r_sub, r_position);
	r_length = std::max(0.0f, reach * collector.hit.mFraction - wheel.mRadius);
	return true;
}

void DroppingWheelTester::PredictContactProperties(JPH::PhysicsSystem &r_system,
		const JPH::VehicleConstraint &p_constraint, JPH::uint p_wheel, JPH::RVec3Arg p_origin, JPH::Vec3Arg p_direction,
		const JPH::BodyID &p_vehicle, JPH::Body *&r_body, JPH::SubShapeID &r_sub, JPH::RVec3 &r_position,
		JPH::Vec3 &r_normal, float &r_length) const {
	inner_->PredictContactProperties(r_system, p_constraint, p_wheel, p_origin, p_direction, p_vehicle, r_body, r_sub,
			r_position, r_normal, r_length);
}

bool VehicleSaveFilter::ShouldSaveBody(const JPH::Body &p_body) const {
	return !p_body.IsStatic();
}

std::vector<VehicleSlot> VehicleWorld::Impl::used_slots() const {
	std::vector<VehicleSlot> out;
	for (VehicleSlot s = 0; s < vehicles.size(); ++s) {
		if (vehicles[s].used) {
			out.push_back(s);
		}
	}
	return out;
}

void VehicleWorld::Impl::save_body_stream(VehicleSlot p_slot, std::vector<uint8_t> &r_bytes) const {
	r_bytes.clear();
	ByteStateRecorder recorder(r_bytes);
	const JPH::BodyLockRead lock(system->GetBodyLockInterfaceNoLock(), vehicles[p_slot].body);
	if (lock.Succeeded()) {
		system->SaveBodyState(lock.GetBody(), recorder);
	}
}

void VehicleWorld::Impl::save_constraint_stream(VehicleSlot p_slot, std::vector<uint8_t> &r_bytes) const {
	r_bytes.clear();
	ByteStateRecorder recorder(r_bytes);
	vehicles[p_slot].constraint->SaveState(recorder);
}

void VehicleWorld::Impl::drive(VehicleSlot p_slot, const VehicleCommand &p_command) {
	land_drive(*this, p_slot, p_command);
}

const char *vehicle_snapshot_section_name(VehicleSnapshotSection p_section) {
	switch (p_section) {
		case VehicleSnapshotSection::Global:
			return "global";
		case VehicleSnapshotSection::Bodies:
			return "bodies";
		case VehicleSnapshotSection::Contacts:
			return "contacts";
		case VehicleSnapshotSection::Constraints:
			return "constraints";
	}
	return "?";
}

VehicleWorld::VehicleWorld(std::unique_ptr<Impl> p_impl) :
		impl_(std::move(p_impl)) {}

VehicleWorld::~VehicleWorld() {
	Impl &w = *impl_;
	if (w.system) {
		JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
		for (Impl::Vehicle &v : w.vehicles) {
			if (!v.used) {
				continue;
			}
			w.system->RemoveStepListener(v.constraint);
			w.system->RemoveConstraint(v.constraint);
			v.constraint = nullptr;
			bi.RemoveBody(v.body);
			bi.DestroyBody(v.body);
			v.used = false;
		}
		if (!w.statics.empty()) {
			bi.RemoveBodies(w.statics.data(), int(w.statics.size()));
			bi.DestroyBodies(w.statics.data(), int(w.statics.size()));
		}
		for (const auto &[box, at] : w.boxes) {
			const JPH::BodyID id(JPH::uint32(w.statics.size() + w.vehicles.size() + at));
			bi.RemoveBody(id);
			bi.DestroyBody(id);
		}
	}
	w.boxes.clear();
	w.statics.clear();
	w.system.reset();
	w.jobs.reset();
	w.temp.reset();
}

core::Result<JPH::RefConst<JPH::Shape>> vehicle_chassis_shape(const VehicleModel &p_model) {
	JPH::Array<JPH::RefConst<JPH::Shape>> hulls;
	for (size_t i = 0; i < p_model.chassis.size(); ++i) {
		JPH::Array<JPH::Vec3> points;
		points.reserve(p_model.chassis[i].points.size());
		for (const Vec3 &p : p_model.chassis[i].points) {
			points.push_back(to_jolt(p));
		}
		JPH::ConvexHullShapeSettings hull(points, p_model.chassis[i].convex_radius);
		JPH::ShapeSettings::ShapeResult r = hull.Create();
		if (r.HasError()) {
			return core::make_error("chassis piece " + std::to_string(i) + ": " + std::string(r.GetError().c_str()));
		}
		hulls.push_back(r.Get());
	}
	JPH::RefConst<JPH::Shape> inner;
	if (hulls.size() == 1) {
		inner = hulls[0];
	} else {
		JPH::StaticCompoundShapeSettings compound;
		for (const JPH::RefConst<JPH::Shape> &h : hulls) {
			compound.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), h.GetPtr());
		}
		JPH::ShapeSettings::ShapeResult r = compound.Create();
		if (r.HasError()) {
			return core::make_error("chassis compound: " + std::string(r.GetError().c_str()));
		}
		inner = r.Get();
	}
	JPH::OffsetCenterOfMassShapeSettings offset(
			to_jolt(p_model.center_of_mass) - inner->GetCenterOfMass(), inner.GetPtr());
	JPH::ShapeSettings::ShapeResult chassis = offset.Create();
	if (chassis.HasError()) {
		return core::make_error("chassis centre of mass: " + std::string(chassis.GetError().c_str()));
	}
	return JPH::RefConst<JPH::Shape>(chassis.Get());
}

core::Result<std::unique_ptr<VehicleWorld>> VehicleWorld::create(std::shared_ptr<const StaticWorldShapes> p_shapes, const VehicleWorldOptions &p_options) {
	if (p_shapes == nullptr) {
		return core::make_error("vehicle world: no static shapes");
	}
	if (p_options.max_vehicles == 0 || p_options.max_vehicles > kMaxVehicleSlots) {
		return core::make_error("vehicle world: max_vehicles " + std::to_string(p_options.max_vehicles) + " outside 1.." + std::to_string(kMaxVehicleSlots));
	}
	if (p_options.temp_allocator_bytes < (64u << 10) || p_options.max_body_pairs < 64 || p_options.max_contact_constraints < 64) {
		return core::make_error("vehicle world: allocator or pair limits too small");
	}
	const std::vector<StaticBodySpec> specs = static_body_specs(p_shapes->impl());
	const size_t static_bodies = specs.size();
	const uint64_t max_bodies = uint64_t(static_bodies) + p_options.max_vehicles + p_options.max_boxes;
	if (max_bodies > (1u << 22)) {
		return core::make_error("vehicle world: " + std::to_string(max_bodies) + " bodies exceed Jolt's limit");
	}

	auto impl = std::make_unique<Impl>();
	Impl &w = *impl;
	w.runtime = jolt_runtime_acquire();
	w.shapes = std::move(p_shapes);
	w.options = p_options;
	w.broadphase_layers = std::make_unique<VehicleBroadPhaseLayers>();
	w.object_vs_broadphase = std::make_unique<VehicleObjectVsBroadPhase>();
	w.object_pairs = std::make_unique<VehicleObjectPairs>();
	w.vehicles.resize(p_options.max_vehicles);
	w.contacts.resize(p_options.max_vehicles);
	w.listener = std::make_unique<VehicleContactCounter>();
	w.listener->static_bodies = uint32_t(static_bodies);
	w.listener->contacts = &w.contacts;
	w.listener->shapes = &w.shapes->impl();
	w.listener->objects = &w.objects;
	w.box_used.assign(p_options.max_boxes, 0);
	w.temp = std::make_unique<JPH::TempAllocatorImpl>(p_options.temp_allocator_bytes);
	w.jobs = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
	w.system = std::make_unique<JPH::PhysicsSystem>();
	w.system->Init(JPH::uint(max_bodies), 0, p_options.max_body_pairs, p_options.max_contact_constraints, *w.broadphase_layers, *w.object_vs_broadphase,
			*w.object_pairs);
	JPH::PhysicsSettings settings = w.system->GetPhysicsSettings();
	settings.mNumVelocitySteps = p_options.tuning.velocity_steps;
	settings.mNumPositionSteps = p_options.tuning.position_steps;
	w.system->SetPhysicsSettings(settings);
	w.system->SetGravity(JPH::Vec3(0.0f, -p_options.tuning.gravity, 0.0f));
	w.system->SetCombineFriction(combine_contact_friction);
	w.system->SetContactListener(w.listener.get());

	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	w.statics.reserve(static_bodies);
	for (const StaticBodySpec &spec : specs) {
		JPH::BodyCreationSettings body(spec.shape, JPH::RVec3(spec.position), spec.rotation, JPH::EMotionType::Static, JPH::ObjectLayer(spec.layer));
		body.mUserData = spec.user;
		JPH::Body *created = bi.CreateBody(body);
		if (created == nullptr) {
			return core::make_error("vehicle world: Jolt refused static body " + std::to_string(w.statics.size()));
		}
		w.statics.push_back(created->GetID());
	}
	if (!w.statics.empty()) {
		const JPH::BodyInterface::AddState state = bi.AddBodiesPrepare(w.statics.data(), int(w.statics.size()));
		bi.AddBodiesFinalize(w.statics.data(), int(w.statics.size()), state, JPH::EActivation::DontActivate);
	}
	w.system->OptimizeBroadPhase();
	return std::unique_ptr<VehicleWorld>(new VehicleWorld(std::move(impl)));
}

const std::shared_ptr<const StaticWorldShapes> &VehicleWorld::shapes() const {
	return impl_->shapes;
}

size_t VehicleWorld::static_body_count() const {
	return impl_->statics.size();
}

uint32_t VehicleWorld::static_body_id(size_t p_index) const {
	return p_index < impl_->statics.size() ? impl_->statics[p_index].GetIndexAndSequenceNumber() : kNoContactBody;
}

uint32_t VehicleWorld::vehicle_body_id(VehicleSlot p_slot) const {
	return JPH::BodyID(JPH::uint32(impl_->statics.size() + p_slot)).GetIndexAndSequenceNumber();
}

core::Status VehicleWorld::add_vehicle(VehicleSlot p_slot, std::shared_ptr<const VehicleModel> p_model, const VehiclePlacement &p_placement) {
	Impl &w = *impl_;
	const std::string where = "vehicle world: slot " + std::to_string(p_slot);
	if (p_slot >= w.vehicles.size()) {
		return core::make_error(where + " outside 0.." + std::to_string(w.vehicles.size() - 1));
	}
	if (w.vehicles[p_slot].used) {
		return core::make_error(where + " is in use");
	}
	if (p_model == nullptr || p_model->wheel_count == 0 || p_model->wheel_count > kMaxVehicleWheels || p_model->chassis.empty()) {
		return core::make_error(where + ": no usable model");
	}
	if (!same_world_keys(p_model->tuning, w.options.tuning)) {
		return core::make_error(where + ": the model was built with other world keys (gravity, ground friction, step counts) than the world");
	}
	const VehicleModel &m = *p_model;
	if (!finite(p_placement.position) || !finite(p_placement.rotation)) {
		return core::make_error(where + ": non-finite placement");
	}
	const JPH::Quat rotation = JPH::Quat(p_placement.rotation[0], p_placement.rotation[1], p_placement.rotation[2], p_placement.rotation[3]).Normalized();

	core::Result<JPH::RefConst<JPH::Shape>> chassis = vehicle_chassis_shape(m);
	if (!chassis) {
		return core::make_error(where + ": " + chassis.error().message);
	}

	JPH::MassProperties mass;
	if (m.chassis_inertia) {
		// INFERRED: the inertia stays as computed when the centre of mass moves to CenterOfMass (R8-G1-inertia rule 5).
		// Settle: a note that decodes the middleware's centre-of-mass setter.
		mass.mMass = m.mass;
		mass.mInertia = JPH::Mat44::sScale(to_jolt(*m.chassis_inertia));
	} else {
		// STAND-IN: a root R11-G1-bmp's leaves do not cover (a fixture, a mesh) keeps Jolt's hull inertia at the
		// chassis mass, each axis times InertiaModifier. Settle: a note decoding the mesh shape types' volume rule.
		mass = (*chassis)->GetMassProperties();
		mass.ScaleToMass(m.mass);
		const JPH::Mat44 scale = JPH::Mat44::sScale(JPH::Vec3(
				std::sqrt(m.inertia_modifier[0]), std::sqrt(m.inertia_modifier[1]), std::sqrt(m.inertia_modifier[2])));
		mass.mInertia = scale * mass.mInertia * scale;
	}

	JPH::BodyCreationSettings body(chassis->GetPtr(), JPH::RVec3(to_jolt(p_placement.position)), rotation,
			JPH::EMotionType::Dynamic, kVehicleLayer);
	body.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
	body.mMassPropertiesOverride = mass;
	body.mFriction = m.friction;
	body.mRestitution = m.restitution;
	body.mLinearDamping = m.linear_damping;
	// STAND-IN: Jolt's per-step damping law, w x (1 - c dt), stands in for the middleware's (R8-G1-inertia: not found).
	// Settle: a note that decodes the middleware's damping step.
	body.mAngularDamping = m.angular_damping;
	body.mGravityFactor = m.gravity_factor;
	body.mAllowSleeping = true;
	body.mUserData = p_slot;
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	JPH::Body *created = bi.CreateBodyWithID(JPH::BodyID(JPH::uint32(w.statics.size() + p_slot)), body);
	if (created == nullptr) {
		return core::make_error(where + ": Jolt refused the chassis body");
	}

	JPH::VehicleConstraintSettings vehicle;
	vehicle.mUp = JPH::Vec3::sAxisY();
	vehicle.mForward = JPH::Vec3::sAxisZ();
	vehicle.mMaxPitchRollAngle = m.max_pitch_roll_angle;
	w.vehicles[p_slot].wheel_settings.clear();
	for (size_t i = 0; i < m.wheel_count; ++i) {
		const VehicleWheelModel &wm = m.wheels[i];
		JPH::WheelSettingsWV *wheel = new JPH::WheelSettingsWV;
		wheel->mPosition = to_jolt(wm.attachment);
		wheel->mSuspensionForcePoint = to_jolt(wm.data_centre);
		wheel->mSuspensionDirection = -JPH::Vec3::sAxisY();
		wheel->mSteeringAxis = JPH::Vec3::sAxisY();
		wheel->mWheelUp = JPH::Vec3::sAxisY();
		wheel->mWheelForward = JPH::Vec3::sAxisZ();
		wheel->mSuspensionMinLength = wm.suspension_min;
		wheel->mSuspensionMaxLength = wm.suspension_max;
		wheel->mSuspensionPreloadLength = 0.0f;
		wheel->mSuspensionSpring = land_spring(m, wm, 0.0f, wm.rest_compression, 0.0f);
		wheel->mRadius = wm.radius;
		wheel->mWidth = wm.width;
		wheel->mInertia = wm.inertia;
		// SOURCE: notes R6-G1-apply 5 (no damping on a land wheel's spin body).
		wheel->mAngularDamping = 0.0f;
		wheel->mMaxSteerAngle = 0.0f;
		wheel->mMaxBrakeTorque = 0.0f;
		wheel->mMaxHandBrakeTorque = 0.0f;
		// STAND-IN: Jolt's default tyre friction curves, times the grip keys, act only while Jolt holds an idle vehicle
		// (land_drive's hold); FrictionMethod 0 drives it otherwise. Settle: as land_drive's hold.
		for (JPH::LinearCurve::Point &p : wheel->mLongitudinalFriction.mPoints) {
			p.mY *= m.tuning.longitudinal_grip;
		}
		for (JPH::LinearCurve::Point &p : wheel->mLateralFriction.mPoints) {
			p.mY *= m.tuning.lateral_grip;
		}
		vehicle.mWheels.push_back(wheel);
		w.vehicles[p_slot].wheel_settings.push_back(wheel);
	}
	JPH::WheeledVehicleControllerSettings *controller = new JPH::WheeledVehicleControllerSettings;
	controller->mTransmission.mMode = JPH::ETransmissionMode::Manual;
	vehicle.mController = controller;

	Impl::Vehicle &v = w.vehicles[p_slot];
	v.constraint = new JPH::VehicleConstraint(*created, vehicle);
	JPH::RefConst<JPH::VehicleCollisionTester> tester;
	switch (m.tester) {
		case WheelCollisionTester::Cylinder:
			tester = new JPH::VehicleCollisionTesterCastCylinder(kVehicleLayer);
			break;
		case WheelCollisionTester::Sphere:
			tester = new JPH::VehicleCollisionTesterCastSphere(kVehicleLayer, 0.5f * m.wheels[0].width);
			break;
		case WheelCollisionTester::Ray:
			tester = new JPH::VehicleCollisionTesterRay(kVehicleLayer);
			break;
	}
	v.tester = new DroppingWheelTester(tester, *w.listener);
	v.constraint->SetVehicleCollisionTester(v.tester);

	const float ground = w.options.tuning.ground_friction;
	v.jolt_grip = 1.0f;
	const float *grip = &v.jolt_grip;
	// WHY: jolt_grip 0 turns Jolt's tyre friction off while land_wheel_pass applies the FrictionMethod 0 forces.
	v.constraint->SetCombineFriction([ground, grip](JPH::uint, float &r_longitudinal, float &r_lateral,
											 const JPH::Body &p_body, const JPH::SubShapeID &) {
		if (p_body.IsStatic()) {
			r_longitudinal *= ground * *grip;
			r_lateral *= ground * *grip;
			return;
		}
		const float f = p_body.GetFriction();
		r_longitudinal = JPH::Sqrt(r_longitudinal * f) * *grip;
		r_lateral = JPH::Sqrt(r_lateral * f) * *grip;
	});
	VehicleWorld::Impl *world = &w;
	// WHY: the wheel pass needs this step's wheel contacts and suspension lengths, which Jolt fills in its own step.
	v.constraint->SetPostStepCallback(
			[world, p_slot](JPH::VehicleConstraint &, const JPH::PhysicsStepListenerContext &) {
				land_wheel_pass(*world, p_slot);
			});
	bi.AddBody(created->GetID(), JPH::EActivation::Activate);
	w.system->AddConstraint(v.constraint);
	w.system->AddStepListener(v.constraint);
	v.used = true;
	v.model = std::move(p_model);
	v.body = created->GetID();
	v.driver = land_driver_at_rest(m);
	w.contacts[p_slot] = VehicleContacts();

	VehicleState clean = state(p_slot);
	for (size_t i = 0; i < clean.wheel_count; ++i) {
		clean.wheels[i].contact_body = kNoContactBody;
		clean.wheels[i].contact_position = {};
		clean.wheels[i].contact_normal = {};
		clean.wheels[i].contact_lateral = {};
	}
	return restore_vehicle_state(p_slot, clean, vehicle_restore::kWheelContacts, ContactCachePolicy::Keep);
}

core::Status VehicleWorld::remove_vehicle(VehicleSlot p_slot) {
	Impl &w = *impl_;
	if (p_slot >= w.vehicles.size() || !w.vehicles[p_slot].used) {
		return core::make_error("vehicle world: slot " + std::to_string(p_slot) + " holds no vehicle");
	}
	Impl::Vehicle &v = w.vehicles[p_slot];
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	w.system->RemoveStepListener(v.constraint);
	w.system->RemoveConstraint(v.constraint);
	bi.RemoveBody(v.body);
	bi.DestroyBody(v.body);
	v = Impl::Vehicle();
	w.contacts[p_slot] = VehicleContacts();
	return core::Status::success();
}

core::Status VehicleWorld::add_impulse(VehicleSlot p_slot, const Vec3 &p_impulse) {
	Impl &w = *impl_;
	if (p_slot >= w.vehicles.size() || !w.vehicles[p_slot].used) {
		return core::make_error("vehicle world: slot " + std::to_string(p_slot) + " holds no vehicle");
	}
	if (!core::finite(p_impulse)) {
		return core::make_error("vehicle world: a non-finite impulse");
	}
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	bi.ActivateBody(w.vehicles[p_slot].body);
	bi.AddImpulse(w.vehicles[p_slot].body, to_jolt(p_impulse));
	return core::Status::success();
}

bool VehicleWorld::has_vehicle(VehicleSlot p_slot) const {
	return p_slot < impl_->vehicles.size() && impl_->vehicles[p_slot].used;
}

core::Status VehicleWorld::step(std::span<const VehicleSlot> p_slots, std::span<const VehicleCommand> p_commands) {
	Impl &w = *impl_;
	if (p_slots.size() != p_commands.size()) {
		return core::make_error("vehicle world step: " + std::to_string(p_slots.size()) + " slots and " + std::to_string(p_commands.size()) + " commands");
	}
	std::vector<VehicleCommand> commands(w.vehicles.size());
	std::vector<uint8_t> named(w.vehicles.size(), 0);
	for (size_t i = 0; i < p_slots.size(); ++i) {
		const VehicleSlot s = p_slots[i];
		if (!has_vehicle(s)) {
			return core::make_error("vehicle world step: no vehicle in slot " + std::to_string(s));
		}
		if (named[s] != 0) {
			return core::make_error("vehicle world step: slot " + std::to_string(s) + " named twice");
		}
		named[s] = 1;
		commands[s] = p_commands[i];
	}
	for (VehicleContacts &c : w.contacts) {
		c = VehicleContacts();
	}
	w.objects.clear();
	w.listener->dropped = w.drops != nullptr ? w.drops->snapshot() : nullptr;
	if (w.listener->dropped != nullptr && w.listener->dropped->empty()) {
		w.listener->dropped.reset();
	}
	w.listener->gate = w.gate ? &w.gate : nullptr;

	for (VehicleSlot s = 0; s < w.vehicles.size(); ++s) {
		if (w.vehicles[s].used) {
			w.drive(s, commands[s]);
		}
	}
	const JPH::EPhysicsUpdateError error = w.system->Update(kTickSeconds, int(w.options.tuning.collision_steps), w.temp.get(), w.jobs.get());
	for (VehicleSlot s = 0; s < w.vehicles.size(); ++s) {
		const Impl::Vehicle &v = w.vehicles[s];
		if (!v.used) {
			continue;
		}
		land_motion_damping(w, s);
		land_engine_update(w, s);
		uint8_t in_contact = 0;
		for (const JPH::Wheel *wheel : v.constraint->GetWheels()) {
			in_contact += wheel->HasContact() ? 1 : 0;
		}
		w.contacts[s].wheels_in_contact = in_contact;
	}
	++w.tick;
	if (error != JPH::EPhysicsUpdateError::None) {
		return core::make_error("vehicle world step: Jolt update error " + std::to_string(uint32_t(error)) + " (a contact cache is full)");
	}
	return core::Status::success();
}

Tick VehicleWorld::tick() const {
	return impl_->tick;
}

VehicleState VehicleWorld::state(VehicleSlot p_slot) const {
	const Impl &w = *impl_;
	VehicleState out;
	out.tick = w.tick;
	if (!has_vehicle(p_slot)) {
		return out;
	}
	const Impl::Vehicle &v = w.vehicles[p_slot];
	std::vector<uint8_t> body;
	w.save_body_stream(p_slot, body);
	std::vector<uint8_t> constraint;
	w.save_constraint_stream(p_slot, constraint);
	const size_t wheels = v.constraint->GetWheels().size();
	if (body.size() != kJoltBodyStreamBytes || constraint.size() != jolt_vehicle_constraint_stream_bytes(wheels) || wheels > kMaxVehicleWheels) {
		return out;
	}
	VehicleBodyState &b = out.body;
	b.active = get<uint8_t>(body, body_at::kActive) != 0 ? 1 : 0;
	get_bytes(body, body_at::kPosition, &b.com_position, 12);
	get_bytes(body, body_at::kRotation, b.rotation.data(), 16);
	get_bytes(body, body_at::kLinear, &b.linear_velocity, 12);
	get_bytes(body, body_at::kAngular, &b.angular_velocity, 12);
	get_bytes(body, body_at::kForce, &b.force, 12);
	get_bytes(body, body_at::kTorque, &b.torque, 12);
	get_bytes(body, body_at::kSpheres, b.sleep_test_spheres.data(), 48);
	b.sleep_test_timer = get<float>(body, body_at::kTimer);
	b.allow_sleeping = get<uint8_t>(body, body_at::kAllowSleeping) != 0 ? 1 : 0;
	{
		const JPH::BodyLockRead lock(w.system->GetBodyLockInterfaceNoLock(), v.body);
		if (lock.Succeeded()) {
			b.origin = from_jolt(JPH::Vec3(lock.GetBody().GetPosition()));
		}
	}
	out.constraint_enabled = get<uint8_t>(constraint, constraint_at::kEnabled) != 0 ? 1 : 0;
	VehicleControllerState &c = out.controller;
	const size_t ctl = constraint_at::kController;
	c.forward_input = get<float>(constraint, ctl + constraint_at::kForward);
	c.right_input = get<float>(constraint, ctl + constraint_at::kRight);
	c.brake_input = get<float>(constraint, ctl + constraint_at::kBrake);
	c.hand_brake_input = get<float>(constraint, ctl + constraint_at::kHandBrake);
	c.previous_delta_time = get<float>(constraint, ctl + constraint_at::kPreviousDt);
	c.engine_rpm = get<float>(constraint, ctl + constraint_at::kRpm);
	c.gear = get<int32_t>(constraint, ctl + constraint_at::kGear);
	c.clutch = get<float>(constraint, ctl + constraint_at::kClutch);
	c.gear_switch_time_left = get<float>(constraint, ctl + constraint_at::kSwitch);
	c.clutch_release_time_left = get<float>(constraint, ctl + constraint_at::kRelease);
	c.gear_switch_latency_time_left = get<float>(constraint, ctl + constraint_at::kLatency);
	out.wheel_count = uint8_t(wheels);
	for (size_t i = 0; i < wheels; ++i) {
		const size_t at = constraint_at::kWheels + i * constraint_at::kWheelBytes;
		VehicleWheelState &ws = out.wheels[i];
		ws.angular_velocity = get<float>(constraint, at + constraint_at::kSpin);
		ws.angle = get<float>(constraint, at + constraint_at::kAngle);
		ws.contact_body = get<uint32_t>(constraint, at + constraint_at::kContactBody);
		get_bytes(constraint, at + constraint_at::kContactPosition, &ws.contact_position, 12);
		get_bytes(constraint, at + constraint_at::kContactNormal, &ws.contact_normal, 12);
		get_bytes(constraint, at + constraint_at::kContactLateral, &ws.contact_lateral, 12);
		ws.suspension_length = get<float>(constraint, at + constraint_at::kSuspension);
		ws.lambda_suspension = get<float>(constraint, at + constraint_at::kLambdaSuspension);
		ws.lambda_suspension_max_up = get<float>(constraint, at + constraint_at::kLambdaMaxUp);
		ws.lambda_longitudinal = get<float>(constraint, at + constraint_at::kLambdaLongitudinal);
		ws.lambda_lateral = get<float>(constraint, at + constraint_at::kLambdaLateral);
		const JPH::Wheel *wheel = v.constraint->GetWheel(JPH::uint(i));
		ws.steer_angle = wheel->GetSteerAngle();
		ws.in_contact = wheel->HasContact() ? 1 : 0;
	}
	const size_t tail = constraint_at::kWheels + wheels * constraint_at::kWheelBytes;
	get_bytes(constraint, tail, &out.pitch_roll_axis, 12);
	out.pitch_roll_lambda = get<float>(constraint, tail + 12);
	out.current_step = get<uint32_t>(constraint, tail + 16);
	out.driver = v.driver;
	return out;
}

VehicleContacts VehicleWorld::contacts(VehicleSlot p_slot) const {
	return p_slot < impl_->contacts.size() ? impl_->contacts[p_slot] : VehicleContacts();
}

float VehicleWorld::mass(VehicleSlot p_slot) const {
	const Impl &w = *impl_;
	if (!has_vehicle(p_slot)) {
		return 0.0f;
	}
	const JPH::BodyLockRead lock(w.system->GetBodyLockInterfaceNoLock(), w.vehicles[p_slot].body);
	const JPH::MotionProperties *m = lock.Succeeded() ? lock.GetBody().GetMotionPropertiesUnchecked() : nullptr;
	return m != nullptr && m->GetInverseMass() > 0.0f ? 1.0f / m->GetInverseMass() : 0.0f;
}

void VehicleWorld::set_drops(std::shared_ptr<const StaticDrops> p_drops) {
	impl_->drops = std::move(p_drops);
}

void VehicleWorld::set_contact_gate(VehicleContactGate p_gate) {
	impl_->gate = std::move(p_gate);
}

std::span<const VehicleObjectContact> VehicleWorld::object_contacts() const {
	return impl_->objects;
}

core::Status VehicleWorld::add_box(uint32_t p_box, const core::Transform &p_frame, const Vec3 &p_half_extents) {
	Impl &w = *impl_;
	if (w.boxes.contains(p_box)) {
		return core::make_error("vehicle world: box " + std::to_string(p_box) + " exists");
	}
	const auto free = std::find(w.box_used.begin(), w.box_used.end(), uint8_t(0));
	if (free == w.box_used.end()) {
		return core::make_error("vehicle world: " + std::to_string(w.box_used.size()) + " boxes in use");
	}
	if (!(p_half_extents.x > 0.0f && p_half_extents.y > 0.0f && p_half_extents.z > 0.0f)) {
		return core::make_error("vehicle world: box " + std::to_string(p_box) + " has no extent");
	}
	const JPH::Vec3 half = to_jolt(p_half_extents);
	// STAND-IN: Jolt's default convex radius (5 cm) rounds the stump box's edges. Settle: the part creator's box shape
	// (notes R15-VG-split Not found).
	const JPH::RefConst<JPH::Shape> shape =
			new JPH::BoxShape(half, std::min(JPH::cDefaultConvexRadius, half.ReduceMin()));
	const JPH::Mat44 m(JPH::Vec4(p_frame.right.x, p_frame.right.y, p_frame.right.z, 0.0f),
			JPH::Vec4(p_frame.up.x, p_frame.up.y, p_frame.up.z, 0.0f),
			JPH::Vec4(p_frame.forward.x, p_frame.forward.y, p_frame.forward.z, 0.0f),
			JPH::Vec4(0.0f, 0.0f, 0.0f, 1.0f));
	JPH::BodyCreationSettings body(shape, JPH::RVec3(to_jolt(p_frame.trans)), m.GetQuaternion().Normalized(),
			JPH::EMotionType::Static, JPH::ObjectLayer(StaticLayer::Collision));
	body.mUserData = kVehicleBoxUser | uint64_t(p_box);
	const uint32_t at = uint32_t(free - w.box_used.begin());
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	JPH::Body *created = bi.CreateBodyWithID(JPH::BodyID(JPH::uint32(w.statics.size() + w.vehicles.size() + at)), body);
	if (created == nullptr) {
		return core::make_error("vehicle world: Jolt refused box " + std::to_string(p_box));
	}
	bi.AddBody(created->GetID(), JPH::EActivation::DontActivate);
	w.box_used[at] = 1;
	w.boxes.emplace(p_box, at);
	return core::Status::success();
}

void VehicleWorld::remove_box(uint32_t p_box) {
	Impl &w = *impl_;
	const auto it = w.boxes.find(p_box);
	if (it == w.boxes.end()) {
		return;
	}
	const JPH::BodyID id(JPH::uint32(w.statics.size() + w.vehicles.size() + it->second));
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	bi.RemoveBody(id);
	bi.DestroyBody(id);
	w.box_used[it->second] = 0;
	w.boxes.erase(it);
}

bool VehicleWorld::has_box(uint32_t p_box) const {
	return impl_->boxes.contains(p_box);
}

void VehicleWorld::save(VehicleWorldSnapshot &r_snapshot) const {
	const Impl &w = *impl_;
	r_snapshot.tick = w.tick;
	r_snapshot.jolt.clear();
	ByteStateRecorder recorder(r_snapshot.jolt);
	w.system->SaveState(recorder, JPH::EStateRecorderState::All, &w.save_filter);
	r_snapshot.drivers.clear();
	for (const Impl::Vehicle &v : w.vehicles) {
		if (v.used) {
			r_snapshot.drivers.push_back(v.driver);
		}
	}
	r_snapshot.hash = snapshot_hash(r_snapshot.jolt, r_snapshot.drivers);
}

void VehicleWorld::save_section(VehicleSnapshotSection p_section, std::vector<uint8_t> &r_bytes) const {
	const Impl &w = *impl_;
	r_bytes.clear();
	ByteStateRecorder recorder(r_bytes);
	w.system->SaveState(recorder, jolt_section(p_section), &w.save_filter);
}

core::Status VehicleWorld::restore(const VehicleWorldSnapshot &p_snapshot) {
	Impl &w = *impl_;
	const std::vector<VehicleSlot> slots = w.used_slots();
	if (p_snapshot.drivers.size() != slots.size()) {
		return core::make_error("vehicle world restore: the snapshot has " + std::to_string(p_snapshot.drivers.size()) + " vehicles, the world " +
				std::to_string(slots.size()));
	}

	const std::vector<uint8_t> &j = p_snapshot.jolt;
	constexpr size_t kHead = 1 + 4 + 12;
	constexpr size_t kBodyRecord = 4 + kJoltBodyStreamBytes;
	if (j.size() < kHead + 4 + slots.size() * kBodyRecord || j[0] != uint8_t(JPH::EStateRecorderState::All)) {
		return core::make_error("vehicle world restore: the stream is " + std::to_string(j.size()) + " bytes, too short or not a full save");
	}
	uint32_t bodies = 0;
	std::memcpy(&bodies, j.data() + kHead, 4);
	if (bodies != slots.size()) {
		return core::make_error("vehicle world restore: the stream has " + std::to_string(bodies) + " bodies, the world " + std::to_string(slots.size()) +
				" vehicles");
	}
	for (size_t i = 0; i < slots.size(); ++i) {
		uint32_t id = 0;
		std::memcpy(&id, j.data() + kHead + 4 + i * kBodyRecord, 4);
		if (id != w.vehicles[slots[i]].body.GetIndexAndSequenceNumber()) {
			return core::make_error("vehicle world restore: body " + std::to_string(i) + " of the stream is not slot " + std::to_string(slots[i]) +
					"'s vehicle (the slot lists differ)");
		}
	}

	std::vector<uint8_t> backup;
	{
		ByteStateRecorder out(backup);
		w.system->SaveState(out, JPH::EStateRecorderState::All, &w.save_filter);
	}
	ByteStateRecorder in{ std::span<const uint8_t>(j) };
	const bool ok = w.system->RestoreState(in, &w.save_filter) && !in.IsFailed() && in.consumed() == j.size();
	if (!ok) {
		ByteStateRecorder back{ std::span<const uint8_t>(backup) };
		const bool restored = w.system->RestoreState(back, &w.save_filter) && !back.IsFailed();
		return core::make_error(std::string("vehicle world restore: Jolt refused the stream") + (restored ? "; the world is unchanged" : "; the backup failed too"));
	}
	for (size_t i = 0; i < slots.size(); ++i) {
		w.vehicles[slots[i]].driver = p_snapshot.drivers[i];
	}
	w.tick = p_snapshot.tick;
	return core::Status::success();
}

core::Status VehicleWorld::restore_vehicle_state(VehicleSlot p_slot, const VehicleState &p_state, uint32_t p_groups, ContactCachePolicy p_contacts) {
	Impl &w = *impl_;
	namespace g = vehicle_restore;
	const std::string where = "vehicle world restore_vehicle_state: slot " + std::to_string(p_slot);
	if (!has_vehicle(p_slot)) {
		return core::make_error(where + " has no vehicle");
	}
	Impl::Vehicle &v = w.vehicles[p_slot];
	const VehicleModel &m = *v.model;
	if (p_state.wheel_count != m.wheel_count || p_state.wheel_count != v.constraint->GetWheels().size()) {
		return core::make_error(where + ": " + std::to_string(p_state.wheel_count) + " wheels, the model has " + std::to_string(m.wheel_count));
	}
	if ((p_groups & ~g::kAll) != 0) {
		return core::make_error(where + ": unknown restore groups");
	}

	const VehicleBodyState &b = p_state.body;
	if ((p_groups & g::kBody) != 0) {
		if (!finite(b.com_position) || !finite(b.rotation) || !finite(b.linear_velocity) ||
				!finite(b.angular_velocity) || b.active > 1) {
			return core::make_error(where + ": non-finite body state");
		}
		for (const float c : b.com_position) {
			if (std::fabs(c) > 1e6f) {
				return core::make_error(where + ": position outside 1e6 m");
			}
		}
		const double n = double(b.rotation[0]) * b.rotation[0] + double(b.rotation[1]) * b.rotation[1] + double(b.rotation[2]) * b.rotation[2] +
				double(b.rotation[3]) * b.rotation[3];
		if (!(n >= 1.0 - 1e-3 && n <= 1.0 + 1e-3)) {
			return core::make_error(where + ": rotation squared norm " + std::to_string(n) + " outside 1 +- 1e-3");
		}
	}
	if ((p_groups & g::kBodySleep) != 0) {
		bool ok = finite(b.force) && finite(b.torque) && std::isfinite(b.sleep_test_timer) && b.allow_sleeping <= 1;
		for (const VehicleSleepSphere &s : b.sleep_test_spheres) {
			ok = ok && finite(s.center) && std::isfinite(s.radius);
		}
		if (!ok) {
			return core::make_error(where + ": non-finite sleep state");
		}
	}
	const VehicleControllerState &c = p_state.controller;
	if ((p_groups & g::kController) != 0) {
		const float f[] = { c.previous_delta_time, c.engine_rpm, c.clutch, c.gear_switch_time_left, c.clutch_release_time_left, c.gear_switch_latency_time_left };
		if (!finite(f)) {
			return core::make_error(where + ": non-finite controller state");
		}
		if (c.gear < -int32_t(m.land.reverse_gears) || c.gear > int32_t(m.land.forward_gears)) {
			return core::make_error(where + ": gear " + std::to_string(c.gear) + " outside the model's range");
		}
	}
	if ((p_groups & g::kControllerInputs) != 0) {
		const float f[] = { c.forward_input, c.right_input, c.brake_input, c.hand_brake_input };
		if (!finite(f)) {
			return core::make_error(where + ": non-finite controller inputs");
		}
	}
	for (size_t i = 0; i < p_state.wheel_count; ++i) {
		const VehicleWheelState &ws = p_state.wheels[i];
		if ((p_groups & g::kWheels) != 0) {
			const float f[] = { ws.angular_velocity, ws.angle, ws.suspension_length };
			if (!finite(f)) {
				return core::make_error(where + ": wheel " + std::to_string(i) + " non-finite");
			}
		}
		if ((p_groups & g::kWheelContacts) != 0) {
			if (!finite(ws.contact_position) || !finite(ws.contact_normal) || !finite(ws.contact_lateral)) {
				return core::make_error(where + ": wheel " + std::to_string(i) + " contact non-finite");
			}
			if (ws.contact_body != kNoContactBody) {
				const JPH::BodyID id(ws.contact_body);
				const JPH::BodyLockRead lock(w.system->GetBodyLockInterfaceNoLock(), id);
				if (!lock.Succeeded()) {
					return core::make_error(where + ": wheel " + std::to_string(i) + " contact body " + std::to_string(ws.contact_body) + " is not in this world");
				}
			}
		}
		if ((p_groups & g::kLambdas) != 0) {
			const float f[] = { ws.lambda_suspension, ws.lambda_suspension_max_up, ws.lambda_longitudinal, ws.lambda_lateral };
			if (!finite(f)) {
				return core::make_error(where + ": wheel " + std::to_string(i) + " lambdas non-finite");
			}
		}
	}
	if ((p_groups & g::kPitchRoll) != 0 &&
			(!finite(p_state.pitch_roll_axis) || !std::isfinite(p_state.pitch_roll_lambda))) {
		return core::make_error(where + ": non-finite pitch-roll state");
	}
	if ((p_groups & g::kStep) != 0 && p_state.constraint_enabled > 1) {
		return core::make_error(where + ": constraint_enabled above 1");
	}
	const VehicleDriverState &d = p_state.driver;
	if ((p_groups & g::kDriver) != 0 &&
			(!std::isfinite(d.steer_filter) || !std::isfinite(d.throttle_filter) || !std::isfinite(d.brake_filter) ||
					d.reversing > 1 || !land_driver_state_valid(m, d))) {
		return core::make_error(where + ": non-finite driver state");
	}

	std::vector<uint8_t> body;
	w.save_body_stream(p_slot, body);
	std::vector<uint8_t> constraint;
	w.save_constraint_stream(p_slot, constraint);
	const size_t wheels = p_state.wheel_count;
	if (body.size() != kJoltBodyStreamBytes || constraint.size() != jolt_vehicle_constraint_stream_bytes(wheels)) {
		return core::make_error(where + ": Jolt's streams are " + std::to_string(body.size()) + " and " + std::to_string(constraint.size()) +
				" bytes, expected " + std::to_string(kJoltBodyStreamBytes) + " and " + std::to_string(jolt_vehicle_constraint_stream_bytes(wheels)));
	}
	if ((p_groups & g::kBody) != 0) {
		put<uint8_t>(body, body_at::kActive, b.active);
		put_bytes(body, body_at::kPosition, &b.com_position, 12);
		put_bytes(body, body_at::kRotation, b.rotation.data(), 16);
		put_bytes(body, body_at::kLinear, &b.linear_velocity, 12);
		put_bytes(body, body_at::kAngular, &b.angular_velocity, 12);
	}
	if ((p_groups & g::kBodySleep) != 0) {
		put_bytes(body, body_at::kForce, &b.force, 12);
		put_bytes(body, body_at::kTorque, &b.torque, 12);
		put_bytes(body, body_at::kSpheres, b.sleep_test_spheres.data(), 48);
		put<float>(body, body_at::kTimer, b.sleep_test_timer);
		put<uint8_t>(body, body_at::kAllowSleeping, b.allow_sleeping);
	}
	const size_t ctl = constraint_at::kController;
	if ((p_groups & g::kControllerInputs) != 0) {
		put<float>(constraint, ctl + constraint_at::kForward, c.forward_input);
		put<float>(constraint, ctl + constraint_at::kRight, c.right_input);
		put<float>(constraint, ctl + constraint_at::kBrake, c.brake_input);
		put<float>(constraint, ctl + constraint_at::kHandBrake, c.hand_brake_input);
	}
	if ((p_groups & g::kController) != 0) {
		put<float>(constraint, ctl + constraint_at::kPreviousDt, c.previous_delta_time);
		put<float>(constraint, ctl + constraint_at::kRpm, c.engine_rpm);
		put<int32_t>(constraint, ctl + constraint_at::kGear, c.gear);
		put<float>(constraint, ctl + constraint_at::kClutch, c.clutch);
		put<float>(constraint, ctl + constraint_at::kSwitch, c.gear_switch_time_left);
		put<float>(constraint, ctl + constraint_at::kRelease, c.clutch_release_time_left);
		put<float>(constraint, ctl + constraint_at::kLatency, c.gear_switch_latency_time_left);
	}
	for (size_t i = 0; i < wheels; ++i) {
		const size_t at = constraint_at::kWheels + i * constraint_at::kWheelBytes;
		const VehicleWheelState &ws = p_state.wheels[i];
		if ((p_groups & g::kWheels) != 0) {
			put<float>(constraint, at + constraint_at::kSpin, ws.angular_velocity);
			put<float>(constraint, at + constraint_at::kAngle, ws.angle);
			put<float>(constraint, at + constraint_at::kSuspension, ws.suspension_length);
		}
		if ((p_groups & g::kWheelContacts) != 0) {
			put<uint32_t>(constraint, at + constraint_at::kContactBody, ws.contact_body);
			put_bytes(constraint, at + constraint_at::kContactPosition, &ws.contact_position, 12);
			put_bytes(constraint, at + constraint_at::kContactNormal, &ws.contact_normal, 12);
			put_bytes(constraint, at + constraint_at::kContactLateral, &ws.contact_lateral, 12);
		}
		if ((p_groups & g::kLambdas) != 0) {
			put<float>(constraint, at + constraint_at::kLambdaSuspension, ws.lambda_suspension);
			put<float>(constraint, at + constraint_at::kLambdaMaxUp, ws.lambda_suspension_max_up);
			put<float>(constraint, at + constraint_at::kLambdaLongitudinal, ws.lambda_longitudinal);
			put<float>(constraint, at + constraint_at::kLambdaLateral, ws.lambda_lateral);
		}
	}
	const size_t tail = constraint_at::kWheels + wheels * constraint_at::kWheelBytes;
	if ((p_groups & g::kPitchRoll) != 0) {
		put_bytes(constraint, tail, &p_state.pitch_roll_axis, 12);
		put<float>(constraint, tail + 12, p_state.pitch_roll_lambda);
	}
	if ((p_groups & g::kStep) != 0) {
		put<uint8_t>(constraint, constraint_at::kEnabled, p_state.constraint_enabled);
		put<uint32_t>(constraint, tail + 16, p_state.current_step);
	}
	{
		JPH::BodyLockWrite lock(w.system->GetBodyLockInterfaceNoLock(), v.body);
		if (!lock.Succeeded()) {
			return core::make_error(where + ": the chassis body is gone");
		}
		ByteStateRecorder in{ std::span<const uint8_t>(body) };
		w.system->RestoreBodyState(lock.GetBody(), in);
	}
	{
		ByteStateRecorder in{ std::span<const uint8_t>(constraint) };
		v.constraint->RestoreState(in);
	}
	if ((p_groups & g::kDriver) != 0) {
		v.driver = d;
	}
	if (p_contacts == ContactCachePolicy::Invalidate) {
		w.system->GetBodyInterfaceNoLock().InvalidateContactCache(v.body);
	}
	return core::Status::success();
}

uint64_t VehicleWorld::state_hash() const {
	VehicleWorldSnapshot s;
	save(s);
	return s.hash;
}

namespace {

void add_quad(std::vector<StaticTriangle> &r_out, const Vec3 &p_0, const Vec3 &p_1, const Vec3 &p_2, const Vec3 &p_3) {
	StaticTriangle a;
	a.v = { p_0, p_1, p_2 };
	StaticTriangle b;
	b.v = { p_0, p_2, p_3 };
	r_out.push_back(a);
	r_out.push_back(b);
}

void add_box(std::vector<StaticTriangle> &r_out, const Vec3 &p_min, const Vec3 &p_max) {
	const float x0 = p_min[0], y0 = p_min[1], z0 = p_min[2], x1 = p_max[0], y1 = p_max[1], z1 = p_max[2];
	add_quad(r_out, { x0, y1, z0 }, { x0, y1, z1 }, { x1, y1, z1 }, { x1, y1, z0 });
	add_quad(r_out, { x0, y0, z0 }, { x0, y1, z0 }, { x1, y1, z0 }, { x1, y0, z0 });
	add_quad(r_out, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 }, { x0, y0, z1 });
	add_quad(r_out, { x0, y0, z1 }, { x0, y1, z1 }, { x0, y1, z0 }, { x0, y0, z0 });
	add_quad(r_out, { x1, y0, z0 }, { x1, y1, z0 }, { x1, y1, z1 }, { x1, y0, z1 });
}

void add_ridge(std::vector<StaticTriangle> &r_out, float p_x0, float p_x1, float p_z0, float p_z1, float p_z2, float p_z3, float p_y, float p_h) {
	const float top = p_y + p_h;
	add_quad(r_out, { p_x0, p_y, p_z0 }, { p_x0, top, p_z1 }, { p_x1, top, p_z1 }, { p_x1, p_y, p_z0 });
	if (p_z2 > p_z1) {
		add_quad(r_out, { p_x0, top, p_z1 }, { p_x0, top, p_z2 }, { p_x1, top, p_z2 }, { p_x1, top, p_z1 });
	}
	add_quad(r_out, { p_x0, top, p_z2 }, { p_x0, p_y, p_z3 }, { p_x1, p_y, p_z3 }, { p_x1, top, p_z2 });
}

}

core::Result<std::shared_ptr<const StaticWorldShapes>> build_synthetic_vehicle_ground(const SyntheticVehicleGround &p_ground) {
	if (!std::isfinite(p_ground.half_size) || !std::isfinite(p_ground.y) || p_ground.half_size < 64.0f || p_ground.half_size > 8192.0f) {
		return core::make_error("synthetic vehicle ground: half size outside 64..8192 m");
	}
	std::vector<StaticTriangle> t;
	const float h = p_ground.half_size;
	const float y = p_ground.y;
	for (float x = -h; x < h; x += kStaticTileSize) {
		for (float z = -h; z < h; z += kStaticTileSize) {
			const float x1 = std::min(x + kStaticTileSize, h), z1 = std::min(z + kStaticTileSize, h);
			add_quad(t, { x, y, z }, { x, y, z1 }, { x1, y, z1 }, { x1, y, z });
		}
	}
	if (p_ground.features && h >= 450.0f) {
		namespace sg = synthetic_ground;

		add_box(t, { sg::kWallX0, y, sg::kWallZ }, { sg::kWallX1, y + sg::kWallHeight, sg::kWallZ + sg::kWallThickness });

		for (size_t i = 0; i < sg::kBumpCount; ++i) {
			const float z0 = sg::kBumpZ0 + float(i) * sg::kBumpSpacing;
			add_ridge(t, sg::kBumpLineX - sg::kBumpHalfWidth, sg::kBumpLineX + sg::kBumpHalfWidth, z0, z0 + 0.5f * sg::kBumpLength, z0 + 0.5f * sg::kBumpLength,
					z0 + sg::kBumpLength, y, sg::kBumpHeight);
		}
		add_ridge(t, sg::kBumpLineX - sg::kBumpHalfWidth, sg::kBumpLineX + sg::kBumpHalfWidth, sg::kKickerZ0, sg::kKickerZ0 + sg::kKickerRamp,
				sg::kKickerZ0 + sg::kKickerRamp + sg::kKickerTop, sg::kKickerZ0 + 2.0f * sg::kKickerRamp + sg::kKickerTop, y, sg::kKickerHeight);

		const float rise = (sg::kSlopeX1 - sg::kSlopeX0) * sg::kSlopeTan;
		add_quad(t, { sg::kSlopeX0, y, sg::kSlopeZ0 }, { sg::kSlopeX0, y, sg::kSlopeZ1 }, { sg::kSlopeX1, y + rise, sg::kSlopeZ1 },
				{ sg::kSlopeX1, y + rise, sg::kSlopeZ0 });
	}
	return build_static_world(std::span<const StaticTriangle>(t));
}

namespace {
inline constexpr uint32_t kMaxWreckBodies = kMaxVehicleSlots;
}

struct WreckWorld::Impl {
	std::shared_ptr<void> runtime;
	std::shared_ptr<const StaticWorldShapes> shapes;
	VehicleTuning tuning;
	std::unique_ptr<JPH::BroadPhaseLayerInterface> broadphase_layers;
	std::unique_ptr<JPH::ObjectVsBroadPhaseLayerFilter> object_vs_broadphase;
	std::unique_ptr<JPH::ObjectLayerPairFilter> object_pairs;
	std::unique_ptr<JPH::TempAllocatorImpl> temp;
	std::unique_ptr<JPH::JobSystemSingleThreaded> jobs;
	std::unique_ptr<JPH::PhysicsSystem> system;
	std::vector<JPH::BodyID> statics;
	std::array<uint8_t, kMaxWreckBodies> used{};
	Tick tick = 0;
};

core::Result<std::unique_ptr<WreckWorld>> WreckWorld::create(
		std::shared_ptr<const StaticWorldShapes> p_shapes, const VehicleTuning &p_tuning) {
	if (p_shapes == nullptr) {
		return core::make_error("wreck world: no static shapes");
	}
	const std::vector<StaticBodySpec> specs = static_body_specs(p_shapes->impl());
	const uint64_t max_bodies = uint64_t(specs.size()) + kMaxWreckBodies;
	if (max_bodies > (1u << 22)) {
		return core::make_error("wreck world: too many static bodies");
	}
	auto impl = std::make_unique<Impl>();
	Impl &w = *impl;
	w.runtime = jolt_runtime_acquire();
	w.shapes = std::move(p_shapes);
	w.tuning = p_tuning;
	w.broadphase_layers = std::make_unique<VehicleBroadPhaseLayers>();
	w.object_vs_broadphase = std::make_unique<VehicleObjectVsBroadPhase>();
	w.object_pairs = std::make_unique<VehicleObjectPairs>();
	w.temp = std::make_unique<JPH::TempAllocatorImpl>(16u << 20);
	w.jobs = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
	w.system = std::make_unique<JPH::PhysicsSystem>();
	w.system->Init(JPH::uint(max_bodies), 0, 4096, 1024, *w.broadphase_layers, *w.object_vs_broadphase,
			*w.object_pairs);
	JPH::PhysicsSettings settings = w.system->GetPhysicsSettings();
	settings.mNumVelocitySteps = p_tuning.velocity_steps;
	settings.mNumPositionSteps = p_tuning.position_steps;
	w.system->SetPhysicsSettings(settings);
	w.system->SetGravity(JPH::Vec3(0.0f, -p_tuning.gravity, 0.0f));
	w.system->SetCombineFriction(combine_contact_friction);
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	w.statics.reserve(specs.size());
	for (const StaticBodySpec &spec : specs) {
		JPH::BodyCreationSettings body(spec.shape, JPH::RVec3(spec.position), spec.rotation,
				JPH::EMotionType::Static, JPH::ObjectLayer(spec.layer));
		body.mUserData = spec.user;
		JPH::Body *created = bi.CreateBody(body);
		if (created == nullptr) {
			return core::make_error("wreck world: Jolt refused static body " + std::to_string(w.statics.size()));
		}
		w.statics.push_back(created->GetID());
	}
	if (!w.statics.empty()) {
		const JPH::BodyInterface::AddState state = bi.AddBodiesPrepare(w.statics.data(), int(w.statics.size()));
		bi.AddBodiesFinalize(w.statics.data(), int(w.statics.size()), state, JPH::EActivation::DontActivate);
	}
	w.system->OptimizeBroadPhase();
	return std::unique_ptr<WreckWorld>(new WreckWorld(std::move(impl)));
}

WreckWorld::WreckWorld(std::unique_ptr<Impl> p_impl) :
		impl_(std::move(p_impl)) {}

WreckWorld::~WreckWorld() {
	Impl &w = *impl_;
	if (w.system) {
		JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
		for (uint32_t slot = 0; slot < w.used.size(); ++slot) {
			if (w.used[slot] == 0) {
				continue;
			}
			const JPH::BodyID id(JPH::uint32(w.statics.size() + slot));
			bi.RemoveBody(id);
			bi.DestroyBody(id);
			w.used[slot] = 0;
		}
		if (!w.statics.empty()) {
			bi.RemoveBodies(w.statics.data(), int(w.statics.size()));
			bi.DestroyBodies(w.statics.data(), int(w.statics.size()));
		}
	}
	w.statics.clear();
	w.system.reset();
	w.jobs.reset();
	w.temp.reset();
}

core::Status WreckWorld::add(uint32_t p_slot, const WreckSpawn &p_spawn) {
	Impl &w = *impl_;
	const std::string where = "wreck world: wreck " + std::to_string(p_slot);
	if (p_slot >= kMaxWreckBodies) {
		return core::make_error(where + " outside " + std::to_string(kMaxWreckBodies));
	}
	if (w.used[p_slot] != 0) {
		return core::make_error(where + " exists");
	}
	if (!(p_spawn.mass > 0.0f) || !(p_spawn.half_extents[0] > 0.0f && p_spawn.half_extents[1] > 0.0f &&
												 p_spawn.half_extents[2] > 0.0f) ||
			!finite(p_spawn.linear_velocity) || !finite(p_spawn.angular_velocity)) {
		return core::make_error(where + " has invalid mass, extents or velocity");
	}
	// STAND-IN: the body is a Jolt box of the chassis hull half-extents with the vehicle model's centre of mass,
	// not the banger's ScaledAssets shape or wreck-part bounds. Settle: notes R23-VG-parts D1/D2 read.
	const JPH::Vec3 half = to_jolt(p_spawn.half_extents);
	const JPH::RefConst<JPH::Shape> box =
			new JPH::BoxShape(half, std::min(JPH::cDefaultConvexRadius, half.ReduceMin()));
	JPH::RotatedTranslatedShapeSettings shifted(to_jolt(p_spawn.box_centre), JPH::Quat::sIdentity(), box.GetPtr());
	JPH::ShapeSettings::ShapeResult shifted_result = shifted.Create();
	if (shifted_result.HasError()) {
		return core::make_error(where + ": shape: " + std::string(shifted_result.GetError().c_str()));
	}
	const JPH::Vec3 offset = to_jolt(p_spawn.center_of_mass) - shifted_result.Get()->GetCenterOfMass();
	JPH::OffsetCenterOfMassShapeSettings offset_settings(offset, shifted_result.Get());
	JPH::ShapeSettings::ShapeResult shape_result = offset_settings.Create();
	if (shape_result.HasError()) {
		return core::make_error(where + ": centre of mass: " + std::string(shape_result.GetError().c_str()));
	}
	JPH::BodyCreationSettings body(shape_result.Get(), JPH::RVec3(to_jolt(p_spawn.origin)),
			to_jolt(p_spawn.rotation).Normalized(), JPH::EMotionType::Dynamic, kVehicleLayer);
	body.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
	body.mMassPropertiesOverride.mMass = p_spawn.mass;
	body.mFriction = p_spawn.friction;
	body.mRestitution = p_spawn.restitution;
	body.mGravityFactor = 1.0f;
	body.mLinearDamping = 0.0f;
	body.mAngularDamping = std::max(0.0f, p_spawn.angular_damping);
	body.mLinearVelocity = to_jolt(p_spawn.linear_velocity);
	body.mAngularVelocity = to_jolt(p_spawn.angular_velocity);
	body.mAllowSleeping = true;
	body.mUserData = uint64_t(p_slot);
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	JPH::Body *created = bi.CreateBodyWithID(JPH::BodyID(JPH::uint32(w.statics.size() + p_slot)), body);
	if (created == nullptr) {
		return core::make_error(where + ": Jolt refused the body");
	}
	bi.AddBody(created->GetID(), JPH::EActivation::Activate);
	w.used[p_slot] = 1;
	return core::Status::success();
}

void WreckWorld::remove(uint32_t p_slot) {
	Impl &w = *impl_;
	if (p_slot >= kMaxWreckBodies || w.used[p_slot] == 0) {
		return;
	}
	const JPH::BodyID id(JPH::uint32(w.statics.size() + p_slot));
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	bi.RemoveBody(id);
	bi.DestroyBody(id);
	w.used[p_slot] = 0;
}

bool WreckWorld::has(uint32_t p_slot) const {
	return p_slot < kMaxWreckBodies && impl_->used[p_slot] != 0;
}

core::Status WreckWorld::step() {
	Impl &w = *impl_;
	const JPH::EPhysicsUpdateError error =
			w.system->Update(kTickSeconds, int(w.tuning.collision_steps), w.temp.get(), w.jobs.get());
	++w.tick;
	if (error != JPH::EPhysicsUpdateError::None) {
		return core::make_error("wreck world step: Jolt update error " + std::to_string(uint32_t(error)));
	}
	return core::Status::success();
}

Tick WreckWorld::tick() const {
	return impl_->tick;
}

VehicleState WreckWorld::state(uint32_t p_slot) const {
	const Impl &w = *impl_;
	VehicleState out;
	out.tick = w.tick;
	if (p_slot >= kMaxWreckBodies || w.used[p_slot] == 0) {
		return out;
	}
	const JPH::BodyID id(JPH::uint32(w.statics.size() + p_slot));
	const JPH::BodyLockRead lock(w.system->GetBodyLockInterfaceNoLock(), id);
	if (!lock.Succeeded()) {
		return out;
	}
	const JPH::Body &b = lock.GetBody();
	out.body.active = b.IsActive() ? 1 : 0;
	out.body.origin = from_jolt(JPH::Vec3(b.GetPosition()));
	out.body.com_position = from_jolt(JPH::Vec3(b.GetCenterOfMassPosition()));
	const JPH::Quat q = b.GetRotation();
	out.body.rotation = { q.GetX(), q.GetY(), q.GetZ(), q.GetW() };
	out.body.linear_velocity = from_jolt(JPH::Vec3(b.GetLinearVelocity()));
	out.body.angular_velocity = from_jolt(JPH::Vec3(b.GetAngularVelocity()));
	out.body.allow_sleeping = b.GetAllowSleeping() ? 1 : 0;
	return out;
}

}
