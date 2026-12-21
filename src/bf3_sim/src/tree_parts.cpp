#include "bf3/sim/tree_parts.h"

#include "bf3/core/gameplay/tree_break.h"

#include "jolt_convert.h"
#include "jolt_runtime.h"
#include "static_world_internal.h"
#include "vehicle_world_internal.h"

#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

namespace bf3::sim {

namespace {

constexpr JPH::BroadPhaseLayer kStaticBroadPhase(0);
constexpr JPH::BroadPhaseLayer kPartBroadPhase(1);
// SOURCE: notes R15-VG-split S1f: the inertia's 1/12 with h, not 2h, and 4r, not 2r.
constexpr float kPartInertiaWidth = 4.0f;
// INFERRED: parts step in 60 Hz sub-steps, as the ragdolls do. Settle: a note on the Havok step rate.
constexpr float kPartStepSeconds = 1.0f / 60.0f;
constexpr uint32_t kMaxPartSubSteps = 8;
// STAND-IN: Jolt's 15 mm/0.5 s sleep test never passes at H2's clamped hinge inertia; a hinged body whose projected
// hinge turn stays within 0.1 rad and 3 rad/s for 30 steps (Jolt's 0.5 s) sleeps instead. Settle: a Havok hinge run.
constexpr float kHingeRestAngle = 0.1f;
constexpr float kHingeRestRate = 3.0f;
constexpr uint32_t kHingeRestSteps = 30;
// STAND-IN: a mover moving under 1 mm, 1 mrad or 1 cm/s is parked; its kinematic body sleeps so a part resting against
// it stays asleep. Settle: the parked vehicle's residual motion in BF3's physics (notes R15-VG-split Not found).
constexpr float kMoverParkedStep = 1.0e-3f;
constexpr float kMoverParkedTurn = 1.0e-3f;
constexpr float kMoverParkedSpeed = 1.0e-2f;

class PartBroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
	JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
	JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer p_layer) const override {
		return p_layer == kTreePartObjectLayer || p_layer == kTreePartMoverLayer ? kPartBroadPhase : kStaticBroadPhase;
	}
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
	const char *GetBroadPhaseLayerName(JPH::BroadPhaseLayer p_layer) const override {
		return p_layer == kStaticBroadPhase ? "STATIC" : "TREE PART";
	}
#endif
};

class PartObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
	bool ShouldCollide(JPH::ObjectLayer p_layer, JPH::BroadPhaseLayer p_broad) const override {
		return p_layer == kTreePartObjectLayer || (p_layer == kTreePartMoverLayer && p_broad == kPartBroadPhase);
	}
};

class PartObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
	bool ShouldCollide(JPH::ObjectLayer p_a, JPH::ObjectLayer p_b) const override {
		if (p_a != kTreePartObjectLayer && p_b != kTreePartObjectLayer) {
			return false;
		}
		const JPH::ObjectLayer other = p_a == kTreePartObjectLayer ? p_b : p_a;
		return other == kTreePartObjectLayer || other == kTreePartMoverLayer ||
				other == JPH::ObjectLayer(StaticLayer::Collision) || other == JPH::ObjectLayer(kStaticTerrainBodyLayer);
	}
};

// WHY: a broken tree's own triangles stay in the cooked tiles, so contacts with a dropped object are refused; a part
// touching a mover records the touch with the mover's mass for the server's collision rules.
class PartContacts final : public JPH::ContactListener {
public:
	const StaticWorldShapes::Impl *shapes = nullptr;
	std::shared_ptr<const StaticDrops::Set> dropped;
	std::map<uint64_t, float> mover_mass;
	std::mutex lock;
	std::vector<TreePartContact> touches;

	JPH::ValidateResult OnContactValidate(const JPH::Body &p_one, const JPH::Body &p_two, JPH::RVec3Arg,
			const JPH::CollideShapeResult &p_result) override {
		if (dropped == nullptr || !(p_one.IsStatic() || p_two.IsStatic())) {
			return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
		}
		const bool second = p_two.IsStatic();
		const JPH::Body &fixed = second ? p_two : p_one;
		const uint32_t object =
				static_object_of(*shapes, fixed.GetUserData(), second ? p_result.mSubShapeID2 : p_result.mSubShapeID1);
		return object != kNoStaticObject && StaticDrops::holds(*dropped, object) ? JPH::ValidateResult::RejectContact
																				 : JPH::ValidateResult::AcceptContact;
	}

	void OnContactAdded(const JPH::Body &p_one, const JPH::Body &p_two, const JPH::ContactManifold &p_manifold,
			JPH::ContactSettings &) override {
		const bool one_moves = p_one.GetObjectLayer() == kTreePartMoverLayer;
		if (!one_moves && p_two.GetObjectLayer() != kTreePartMoverLayer) {
			return;
		}
		const JPH::Body &mover = one_moves ? p_one : p_two;
		const JPH::Body &part = one_moves ? p_two : p_one;
		if (part.GetObjectLayer() != kTreePartObjectLayer || p_manifold.mRelativeContactPointsOn2.empty()) {
			return;
		}
		const JPH::RVec3 at = p_manifold.GetWorldSpaceContactPointOn2(0);
		TreePartContact c;
		c.part = uint32_t(part.GetUserData());
		c.mover = uint32_t(mover.GetUserData());
		c.point = from_jolt(JPH::Vec3(at));
		c.velocity = from_jolt(mover.GetPointVelocity(at) - part.GetPointVelocity(at));
		const auto mass = mover_mass.find(mover.GetUserData());
		c.mass = mass != mover_mass.end() ? mass->second : 0.0f;
		const std::lock_guard<std::mutex> hold(lock);
		touches.push_back(c);
	}
};

JPH::Quat quat_of(const core::Transform &p_t) {
	const JPH::Mat44 m(JPH::Vec4(p_t.right.x, p_t.right.y, p_t.right.z, 0.0f),
			JPH::Vec4(p_t.up.x, p_t.up.y, p_t.up.z, 0.0f), JPH::Vec4(p_t.forward.x, p_t.forward.y, p_t.forward.z, 0.0f),
			JPH::Vec4(0.0f, 0.0f, 0.0f, 1.0f));
	return m.GetQuaternion().Normalized();
}

}

struct TreePartWorld::Impl {
	std::shared_ptr<void> runtime;
	std::shared_ptr<const StaticWorldShapes> shapes;
	TreePartWorldOptions options;
	std::unique_ptr<PartBroadPhaseLayers> broadphase_layers;
	std::unique_ptr<PartObjectVsBroadPhase> object_vs_broadphase;
	std::unique_ptr<PartObjectPairs> object_pairs;
	std::unique_ptr<PartContacts> contacts;
	std::unique_ptr<JPH::TempAllocatorImpl> temp;
	std::unique_ptr<JPH::JobSystemSingleThreaded> jobs;
	std::unique_ptr<JPH::PhysicsSystem> system;
	struct HingeAnchor {
		JPH::Vec3 local_pivot_com;
		JPH::Vec3 com_local;
		JPH::Vec3 world_pivot;
		JPH::Quat creation_rotation;
		JPH::Vec3 twist_axis;
		JPH::Vec3 plane_axis;
		float twist_min = 0.0f;
		float twist_max = 0.0f;
		float cone_max = 0.0f;
		float planes_min = 0.0f;
		float planes_max = 0.0f;
		JPH::Quat rest_last{ 0.0f, 0.0f, 0.0f, 1.0f };
		JPH::Quat rest_anchor{ 0.0f, 0.0f, 0.0f, 1.0f };
		uint32_t rest_steps = 0;
	};
	std::unordered_map<uint32_t, JPH::BodyID> parts;
	std::unordered_map<uint32_t, JPH::Ref<JPH::Constraint>> hinges;
	std::unordered_map<uint32_t, HingeAnchor> anchors;
	struct Mover {
		JPH::BodyID body;
		JPH::RVec3 origin;
		JPH::Quat rotation;
		JPH::Vec3 linear;
		JPH::Vec3 angular;
	};
	std::map<uint32_t, Mover> movers;
	std::map<const VehicleModel *, JPH::RefConst<JPH::Shape>> mover_shapes;
	std::shared_ptr<const StaticDrops> drops;
	uint64_t drops_seen = 0;
	std::vector<TreePartContact> touched;

	void reset_hinge_rest(uint32_t p_id) {
		const auto anchor = anchors.find(p_id);
		const auto part = parts.find(p_id);
		if (anchor == anchors.end() || part == parts.end()) {
			return;
		}
		JPH::RVec3 position;
		JPH::Quat rotation;
		system->GetBodyInterfaceNoLock().GetPositionAndRotation(part->second, position, rotation);
		anchor->second.rest_last = anchor->second.rest_anchor = rotation;
		anchor->second.rest_steps = 0;
	}
};

TreePartWorld::TreePartWorld(std::unique_ptr<Impl> p_impl) : impl_(std::move(p_impl)) {}

TreePartWorld::~TreePartWorld() {
	if (impl_ == nullptr || impl_->system == nullptr) {
		return;
	}
	for (const auto &[id, hinge] : impl_->hinges) {
		impl_->system->RemoveConstraint(hinge.GetPtr());
	}
	impl_->hinges.clear();
	JPH::BodyInterface &bi = impl_->system->GetBodyInterfaceNoLock();
	for (const auto &[id, body] : impl_->parts) {
		bi.RemoveBody(body);
		bi.DestroyBody(body);
	}
	for (const auto &[id, mover] : impl_->movers) {
		bi.RemoveBody(mover.body);
		bi.DestroyBody(mover.body);
	}
	impl_->parts.clear();
	impl_->movers.clear();
}

core::Result<std::unique_ptr<TreePartWorld>> TreePartWorld::create(
		std::shared_ptr<const StaticWorldShapes> p_shapes, const TreePartWorldOptions &p_options) {
	if (p_shapes == nullptr) {
		return core::make_error("tree part world: no static shapes");
	}
	if (p_options.max_parts == 0 || p_options.max_parts > 65536 || !(p_options.gravity >= 0.0f)) {
		return core::make_error("tree part world: options out of range");
	}
	auto impl = std::make_unique<Impl>();
	Impl &w = *impl;
	const std::vector<StaticBodySpec> specs = static_body_specs(p_shapes->impl());
	const uint64_t max_bodies = uint64_t(specs.size()) + uint64_t(p_options.max_parts) + uint64_t(p_options.max_movers);
	if (max_bodies > (1u << 22)) {
		return core::make_error("tree part world: " + std::to_string(max_bodies) + " bodies exceed Jolt's limit");
	}
	w.runtime = jolt_runtime_acquire();
	w.shapes = std::move(p_shapes);
	w.options = p_options;
	w.broadphase_layers = std::make_unique<PartBroadPhaseLayers>();
	w.object_vs_broadphase = std::make_unique<PartObjectVsBroadPhase>();
	w.object_pairs = std::make_unique<PartObjectPairs>();
	w.contacts = std::make_unique<PartContacts>();
	w.contacts->shapes = &w.shapes->impl();
	w.temp = std::make_unique<JPH::TempAllocatorImpl>(p_options.temp_allocator_bytes);
	w.jobs = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
	w.system = std::make_unique<JPH::PhysicsSystem>();
	w.system->Init(JPH::uint(max_bodies), 0, p_options.max_body_pairs, p_options.max_contact_constraints,
			*w.broadphase_layers, *w.object_vs_broadphase, *w.object_pairs);
	w.system->SetGravity(JPH::Vec3(0.0f, -p_options.gravity, 0.0f));
	w.system->SetContactListener(w.contacts.get());
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	std::vector<JPH::BodyID> statics;
	statics.reserve(specs.size());
	for (const StaticBodySpec &spec : specs) {
		JPH::BodyCreationSettings body(spec.shape, JPH::RVec3(spec.position), spec.rotation, JPH::EMotionType::Static,
				JPH::ObjectLayer(spec.layer));
		body.mUserData = spec.user;
		JPH::Body *created = bi.CreateBody(body);
		if (created == nullptr) {
			return core::make_error("tree part world: Jolt refused static body " + std::to_string(statics.size()));
		}
		statics.push_back(created->GetID());
	}
	if (!statics.empty()) {
		const JPH::BodyInterface::AddState state = bi.AddBodiesPrepare(statics.data(), int(statics.size()));
		bi.AddBodiesFinalize(statics.data(), int(statics.size()), state, JPH::EActivation::DontActivate);
	}
	w.system->OptimizeBroadPhase();
	return std::unique_ptr<TreePartWorld>(new TreePartWorld(std::move(impl)));
}

// SOURCE: notes R15-VG-split S1d to S1f and its checker: a box part with its mass, inertia, centre-of-mass shift,
// damping, angular clamp and spin; a part that is not simulated never moves.
core::Status TreePartWorld::add(uint32_t p_id, const TreePartSpec &p_spec) {
	Impl &w = *impl_;
	if (w.parts.contains(p_id)) {
		return core::make_error("tree part world: part " + std::to_string(p_id) + " exists");
	}
	if (w.parts.size() >= w.options.max_parts) {
		return core::make_error("tree part world: " + std::to_string(w.options.max_parts) + " parts in use");
	}
	const Vec3 &e = p_spec.half_extents;
	if (!(e.x > 0.0f && e.y > 0.0f && e.z > 0.0f) || !std::isfinite(e.x + e.y + e.z)) {
		return core::make_error("tree part world: part " + std::to_string(p_id) + " has no extent");
	}
	const float convex = std::min({ e.x, e.y, e.z, JPH::cDefaultConvexRadius });
	JPH::Ref<JPH::ShapeSettings> box = new JPH::BoxShapeSettings(to_jolt(e), convex);
	JPH::OffsetCenterOfMassShapeSettings shifted(to_jolt(p_spec.centre_of_mass), box);
	JPH::ShapeSettings::ShapeResult shape = shifted.Create();
	if (shape.HasError()) {
		return core::make_error("tree part world: part shape: " + std::string(shape.GetError().c_str()));
	}
	// INFERRED: the creator's motion types 1 and 2 are dynamic and keyframed. Settle: the physics-part creator behind
	// the engine factory (notes R15-VG-split Not found).
	const JPH::EMotionType motion = p_spec.simulated ? JPH::EMotionType::Dynamic : JPH::EMotionType::Kinematic;
	JPH::BodyCreationSettings body(shape.Get(), JPH::RVec3(to_jolt(p_spec.frame.trans)), quat_of(p_spec.frame), motion,
			JPH::ObjectLayer(kTreePartObjectLayer));
	body.mUserData = uint64_t(p_id);
	body.mLinearDamping = p_spec.linear_damping;
	body.mAngularDamping = p_spec.angular_damping;
	if (p_spec.max_angular_velocity > 0.0f) {
		body.mMaxAngularVelocity = p_spec.max_angular_velocity;
	}
	if (p_spec.simulated) {
		const float h2 = e.y * e.y;
		const float w2 = (kPartInertiaWidth * e.x) * (kPartInertiaWidth * e.x);
		body.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
		body.mMassPropertiesOverride.mMass = p_spec.mass;
		body.mMassPropertiesOverride.mInertia =
				JPH::Mat44::sScale(JPH::Vec3(h2 + w2, 2.0f * w2, h2 + w2) * (p_spec.mass / 12.0f));
	}
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	JPH::Body *created = bi.CreateBody(body);
	if (created == nullptr) {
		return core::make_error("tree part world: Jolt is out of bodies");
	}
	bi.AddBody(created->GetID(), p_spec.simulated ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
	// INFERRED: the spin is about world axes (notes R15-VG-split S1f). Settle: the frame of the creator's
	// angular-velocity call.
	if (p_spec.simulated && p_spec.spin) {
		bi.SetAngularVelocity(created->GetID(), to_jolt(*p_spec.spin));
	}
	w.parts.emplace(p_id, created->GetID());
	return core::Status::success();
}

void TreePartWorld::push(uint32_t p_id, const Vec3 &p_impulse, const Vec3 &p_point) {
	const auto it = impl_->parts.find(p_id);
	if (it == impl_->parts.end()) {
		return;
	}
	JPH::BodyInterface &bi = impl_->system->GetBodyInterfaceNoLock();
	if (bi.GetMotionType(it->second) == JPH::EMotionType::Dynamic) {
		// WHY: an impulse starts a new motion, so a hinge rest window mid-count on an already-active part must restart.
		impl_->reset_hinge_rest(p_id);
		bi.AddImpulse(it->second, to_jolt(p_impulse), JPH::RVec3(to_jolt(p_point)));
	}
}

// SOURCE: notes R17-VG-hinge H2 to H4 and R18-VG-treerem H1/H2 with their checkers: a ball socket at the pivot,
// twist about the creation-frame up, cone 3.14 rad, planes phi = asin(a . X) with the MP +X side allowed.
// STAND-IN: Jolt has no soft angular-limit tau; its position correction stands in for Havok's 0.8 tau.
// Settle: Havok's soft limit row arithmetic (notes R18-VG-treerem confidence).
core::Status TreePartWorld::hinge(uint32_t p_id, const TreePartHinge &p_hinge) {
	Impl &w = *impl_;
	const auto it = w.parts.find(p_id);
	if (it == w.parts.end() || w.hinges.contains(p_id)) {
		return core::make_error("tree part world: part " + std::to_string(p_id) + " cannot take a hinge");
	}
	JPH::SixDOFConstraintSettings c;
	c.mSpace = JPH::EConstraintSpace::WorldSpace;
	c.mSwingType = JPH::ESwingType::Pyramid;
	c.mPosition1 = c.mPosition2 = JPH::RVec3(to_jolt(p_hinge.pivot));
	c.mAxisX1 = c.mAxisX2 = to_jolt(p_hinge.twist_axis).Normalized();
	c.mAxisY1 = c.mAxisY2 = to_jolt(p_hinge.plane_axis).Normalized();
	for (const JPH::SixDOFConstraintSettings::EAxis axis : { JPH::SixDOFConstraintSettings::TranslationX,
				 JPH::SixDOFConstraintSettings::TranslationY, JPH::SixDOFConstraintSettings::TranslationZ }) {
		c.MakeFixedAxis(axis);
	}
	c.SetLimitedAxis(JPH::SixDOFConstraintSettings::RotationX, p_hinge.twist_min, p_hinge.twist_max);
	c.SetLimitedAxis(JPH::SixDOFConstraintSettings::RotationY, -p_hinge.cone_max, p_hinge.cone_max);
	// INFERRED: Jolt's pyramid swing-Z half-angle bounds asin(a . X): q_swing.z >= 0 is the phi >= 0 side exactly
	// and limits past pi/2 are free. Settle: non-MP FallDirectionStart/End ranges traced in the solver.
	const float half = core::gameplay::kTreeHingePerpendicularOffset;
	const float planes_min = std::clamp(p_hinge.planes_min, -half, half);
	const float planes_max = p_hinge.planes_max >= half ? 3.14159265f : std::clamp(p_hinge.planes_max, -half, half);
	c.SetLimitedAxis(JPH::SixDOFConstraintSettings::RotationZ, planes_min, planes_max);
	JPH::BodyLockWrite lock(w.system->GetBodyLockInterfaceNoLock(), it->second);
	if (!lock.Succeeded()) {
		return core::make_error("tree part world: part " + std::to_string(p_id) + " is not locked");
	}
	JPH::Body &body = lock.GetBody();
	JPH::Ref<JPH::Constraint> made = c.Create(JPH::Body::sFixedToWorld, body);
	w.system->AddConstraint(made.GetPtr());
	// SOURCE: notes R18-VG-treerem H2 and its checker: after the constraint exists the hinged part's own max
	// inertia diagonal, own pivot distance and inverse mass clamp each diagonal component, never raising one.
	if (body.GetMotionType() == JPH::EMotionType::Dynamic) {
		JPH::MotionProperties *mp = body.GetMotionProperties();
		const JPH::Vec3 inv = mp->GetInverseInertiaDiagonal();
		const core::Vec3 diag{ 1.0f / inv.GetX(), 1.0f / inv.GetY(), 1.0f / inv.GetZ() };
		const float highest = std::max({ diag.x, diag.y, diag.z });
		const JPH::Vec3 delta(JPH::RVec3(to_jolt(p_hinge.pivot)) - body.GetCenterOfMassPosition());
		const JPH::Vec3 local_pivot = body.GetRotation().Conjugated() * delta;
		const float distance = local_pivot.Length();
		Impl::HingeAnchor anchor;
		anchor.local_pivot_com = local_pivot;
		anchor.com_local = body.GetShape()->GetCenterOfMass();
		anchor.world_pivot = to_jolt(p_hinge.pivot);
		anchor.creation_rotation = body.GetRotation();
		anchor.twist_axis = to_jolt(p_hinge.twist_axis).Normalized();
		anchor.plane_axis = to_jolt(p_hinge.plane_axis).Normalized();
		anchor.twist_min = p_hinge.twist_min;
		anchor.twist_max = p_hinge.twist_max;
		anchor.cone_max = p_hinge.cone_max;
		anchor.planes_min = p_hinge.planes_min;
		anchor.planes_max = p_hinge.planes_max;
		anchor.rest_last = anchor.rest_anchor = body.GetRotation();
		w.anchors.emplace(p_id, anchor);
		const core::Vec3 clamped = core::gameplay::tree_stabilise_inertia(
				diag, core::gameplay::tree_stabilise_factor(highest, mp->GetInverseMass(), distance));
		if (clamped.x != diag.x || clamped.y != diag.y || clamped.z != diag.z) {
			mp->SetInverseInertia(
					JPH::Vec3(1.0f / clamped.x, 1.0f / clamped.y, 1.0f / clamped.z), mp->GetInertiaRotation());
		}
	}
	w.hinges.emplace(p_id, made);
	return core::Status::success();
}

void TreePartWorld::release(uint32_t p_id) {
	const auto it = impl_->hinges.find(p_id);
	if (it == impl_->hinges.end()) {
		return;
	}
	impl_->system->RemoveConstraint(it->second.GetPtr());
	impl_->hinges.erase(it);
	impl_->anchors.erase(p_id);
	if (const auto part = impl_->parts.find(p_id); part != impl_->parts.end()) {
		impl_->system->GetBodyInterfaceNoLock().ActivateBody(part->second);
	}
}

bool TreePartWorld::hinged(uint32_t p_id) const {
	return impl_->hinges.contains(p_id);
}

bool TreePartWorld::has(uint32_t p_id) const {
	return impl_->parts.contains(p_id);
}

// INFERRED: a removed part's hinge goes with it, as the rip removes the body but not the joint object. Settle: notes
// R17-VG-hinge (Havok dropping a constraint whose body left the world).
void TreePartWorld::remove(uint32_t p_id) {
	const auto it = impl_->parts.find(p_id);
	if (it == impl_->parts.end()) {
		return;
	}
	if (const auto hinge = impl_->hinges.find(p_id); hinge != impl_->hinges.end()) {
		impl_->system->RemoveConstraint(hinge->second.GetPtr());
		impl_->hinges.erase(hinge);
	}
	impl_->anchors.erase(p_id);
	JPH::BodyInterface &bi = impl_->system->GetBodyInterfaceNoLock();
	bi.RemoveBody(it->second);
	bi.DestroyBody(it->second);
	impl_->parts.erase(it);
}

size_t TreePartWorld::count() const {
	return impl_->parts.size();
}

core::Status TreePartWorld::step(float p_dt) {
	if (!std::isfinite(p_dt) || p_dt < 0.0f) {
		return core::make_error("tree part world: step of " + std::to_string(p_dt) + " s");
	}
	impl_->touched.clear();
	if (p_dt == 0.0f || impl_->parts.empty()) {
		return core::Status::success();
	}
	const int steps = int(std::clamp<float>(std::ceil(p_dt / kPartStepSeconds), 1.0f, float(kMaxPartSubSteps)));
	impl_->contacts->dropped = impl_->drops != nullptr ? impl_->drops->snapshot() : nullptr;
	if (impl_->contacts->dropped != nullptr && impl_->contacts->dropped->empty()) {
		impl_->contacts->dropped.reset();
	}
	impl_->contacts->touches.clear();
	// WHY: a sleeping part keeps its cached contacts, so a part resting on a newly dropped object is woken to fall.
	if (impl_->drops != nullptr && impl_->drops->version() != impl_->drops_seen) {
		impl_->drops_seen = impl_->drops->version();
		JPH::BodyInterface &bi = impl_->system->GetBodyInterfaceNoLock();
		for (const auto &[id, body] : impl_->parts) {
			if (bi.GetMotionType(body) == JPH::EMotionType::Dynamic) {
				impl_->reset_hinge_rest(id);
				bi.ActivateBody(body);
			}
		}
	}
	const JPH::EPhysicsUpdateError error = impl_->system->Update(p_dt, steps, impl_->temp.get(), impl_->jobs.get());
	// WHY: a mover's touch wakes the part, so its hinge rest window starts over rather than finishing a stale count.
	for (const TreePartContact &c : impl_->contacts->touches) {
		impl_->reset_hinge_rest(c.part);
	}
	// SOURCE: notes R18-VG-treerem H1/H2 and their checkers: each step projects the hinged part back onto the fixed
	// pivot and the asin(a . X) planes, twist and cone limits of its world-space axes.
	// STAND-IN: Jolt's single-precision solver loses the ball socket at the clamped inertia; this projection stands
	// in for a solver that holds it directly. Settle: a double-precision point constraint test.
	// STAND-IN: the correction above which the projection goes through BodyInterface to update Jolt's broadphase is
	// hand-picked. Settle: the engine hinge projection's resting tolerance (notes R17-VG-hinge Not found).
	{
		constexpr float kHingeSyncDrift = 1.0e-2f;
		constexpr float kHingeSyncTurnSin = 5.0e-3f;
		JPH::BodyInterface &bi = impl_->system->GetBodyInterfaceNoLock();
		const float rest_step_rad = kHingeRestRate * p_dt;
		for (auto &[id, anchor] : impl_->anchors) {
			const auto part = impl_->parts.find(id);
			if (part == impl_->parts.end() || bi.GetMotionType(part->second) != JPH::EMotionType::Dynamic) {
				continue;
			}
			if (!bi.IsActive(part->second)) {
				anchor.rest_steps = 0;
				continue;
			}
			JPH::RVec3 origin;
			JPH::Quat rotation;
			bi.GetPositionAndRotation(part->second, origin, rotation);
			JPH::Quat delta = (rotation * anchor.creation_rotation.Conjugated()).Normalized();
			const JPH::Vec3 twist_n = anchor.twist_axis;
			const float proj =
					delta.GetX() * twist_n.GetX() + delta.GetY() * twist_n.GetY() + delta.GetZ() * twist_n.GetZ();
			float twist = 2.0f * std::atan2(proj, delta.GetW());
			const float pi = 3.14159265358979323846f;
			if (twist > pi) {
				twist -= 2.0f * pi;
			} else if (twist < -pi) {
				twist += 2.0f * pi;
			}
			const float clamped_twist = std::clamp(twist, anchor.twist_min, anchor.twist_max);
			if (clamped_twist != twist) {
				const JPH::Quat q_twist =
						JPH::Quat(twist_n.GetX() * proj, twist_n.GetY() * proj, twist_n.GetZ() * proj, delta.GetW())
								.Normalized();
				const JPH::Quat q_swing = (q_twist.Conjugated() * delta).Normalized();
				delta = (JPH::Quat::sRotation(twist_n, clamped_twist) * q_swing).Normalized();
			}
			JPH::Vec3 axis = (delta * anchor.twist_axis).Normalized();
			const float cone = std::acos(std::clamp(axis.Dot(anchor.twist_axis), -1.0f, 1.0f));
			if (cone > anchor.cone_max) {
				const JPH::Vec3 cone_axis = axis.Cross(anchor.twist_axis);
				const float len = cone_axis.Length();
				if (len > 1.0e-4f) {
					delta = (JPH::Quat::sRotation(cone_axis / len, cone - anchor.cone_max) * delta).Normalized();
					axis = (delta * anchor.twist_axis).Normalized();
				}
			}
			const JPH::Vec3 cross = axis.Cross(anchor.plane_axis);
			const float s2 = cross.LengthSq();
			if (s2 >= core::gameplay::kTreeHingeAngleEps) {
				const float phi = std::asin(std::clamp(axis.Dot(anchor.plane_axis), -1.0f, 1.0f));
				const float half = core::gameplay::kTreeHingePerpendicularOffset;
				const float target =
						std::clamp(phi, std::clamp(anchor.planes_min, -half, half),
								anchor.planes_max >= half ? pi : std::clamp(anchor.planes_max, -half, half));
				if (target != phi) {
					delta = (JPH::Quat::sRotation(cross / std::sqrt(s2), target - phi) * delta).Normalized();
				}
			}
			const JPH::Quat new_rotation = (delta * anchor.creation_rotation).Normalized();
			const JPH::Vec3 local_pivot_origin = anchor.com_local + anchor.local_pivot_com;
			const JPH::RVec3 new_origin = JPH::RVec3(anchor.world_pivot) - new_rotation * local_pivot_origin;
			const JPH::Vec3 new_com = JPH::Vec3(new_origin) + new_rotation * anchor.com_local;
			const JPH::Vec3 omega = bi.GetAngularVelocity(part->second);
			const JPH::Vec3 linear = omega.Cross(new_com - anchor.world_pivot);
			const float drift_sq = JPH::Vec3(new_origin - origin).LengthSq();
			const float turn_sin = (new_rotation * rotation.Conjugated()).GetXYZ().Length();
			const auto note_rest = [&](const JPH::Quat &p_rotation) {
				if (anchor.rest_steps == 0) {
					anchor.rest_anchor = anchor.rest_last;
				}
				const JPH::Quat step = (p_rotation * anchor.rest_last.Conjugated()).Normalized();
				const float step_turn = 2.0f * std::atan2(step.GetXYZ().Length(), std::fabs(step.GetW()));
				const float anchor_turn =
						2.0f * std::acos(std::clamp(std::fabs(anchor.rest_anchor.Dot(p_rotation)), 0.0f, 1.0f));
				anchor.rest_last = p_rotation;
				if (step_turn <= rest_step_rad && anchor_turn <= kHingeRestAngle) {
					++anchor.rest_steps;
				} else {
					anchor.rest_anchor = p_rotation;
					anchor.rest_steps = 0;
				}
				const bool slept = anchor.rest_steps >= kHingeRestSteps;
				if (slept) {
					anchor.rest_steps = 0;
				}
				return slept;
			};
			if (drift_sq > kHingeSyncDrift * kHingeSyncDrift || turn_sin > kHingeSyncTurnSin) {
				bi.SetLinearVelocity(part->second, linear);
				bi.SetPositionAndRotation(part->second, new_origin, new_rotation, JPH::EActivation::Activate);
				if (note_rest(new_rotation)) {
					bi.DeactivateBody(part->second);
				}
				continue;
			}
			bool slept = false;
			{
				// WHY: Jolt's SetPositionAndRotation resets the sleep timer even without activating, so a small
				// projection is written through the locked body without a timer reset.
				JPH::BodyLockWrite lock(impl_->system->GetBodyLockInterfaceNoLock(), part->second);
				if (!lock.Succeeded()) {
					continue;
				}
				JPH::Body &body = lock.GetBody();
				if (!body.IsActive()) {
					anchor.rest_steps = 0;
					continue;
				}
				body.SetLinearVelocityClamped(linear);
				body.SetPositionAndRotationInternal(new_origin, new_rotation, false);
				slept = note_rest(new_rotation);
			}
			if (slept) {
				// WHY: a sleeping part's broadphase box must hold its final projected pose, so the public setter
				// notifies the broadphase before the body is deactivated.
				bi.SetPositionAndRotation(part->second, new_origin, new_rotation, JPH::EActivation::DontActivate);
				bi.DeactivateBody(part->second);
			}
		}
	}
	impl_->touched = impl_->contacts->touches;
	if (error != JPH::EPhysicsUpdateError::None) {
		return core::make_error("tree part world: Jolt update error " + std::to_string(uint32_t(error)));
	}
	return core::Status::success();
}

std::optional<core::Vec3> TreePartWorld::inertia(uint32_t p_id) const {
	const auto it = impl_->parts.find(p_id);
	if (it == impl_->parts.end()) {
		return std::nullopt;
	}
	JPH::BodyLockRead lock(impl_->system->GetBodyLockInterfaceNoLock(), it->second);
	if (!lock.Succeeded() || lock.GetBody().GetMotionType() != JPH::EMotionType::Dynamic) {
		return std::nullopt;
	}
	const JPH::Vec3 inv = lock.GetBody().GetMotionProperties()->GetInverseInertiaDiagonal();
	return core::Vec3{ inv.GetX() > 0.0f ? 1.0f / inv.GetX() : 0.0f, inv.GetY() > 0.0f ? 1.0f / inv.GetY() : 0.0f,
		inv.GetZ() > 0.0f ? 1.0f / inv.GetZ() : 0.0f };
}

// INFERRED: a part is settled when Jolt puts its body to sleep. Settle: the body query behind the settled bit (notes
// R15-VG-split Not found).
std::optional<TreePartPose> TreePartWorld::pose(uint32_t p_id) const {
	const auto it = impl_->parts.find(p_id);
	if (it == impl_->parts.end()) {
		return std::nullopt;
	}
	const JPH::BodyInterface &bi = impl_->system->GetBodyInterfaceNoLock();
	JPH::RVec3 position;
	JPH::Quat rotation;
	bi.GetPositionAndRotation(it->second, position, rotation);
	TreePartPose out;
	out.position = from_jolt(JPH::Vec3(position));
	out.rotation = { rotation.GetX(), rotation.GetY(), rotation.GetZ(), rotation.GetW() };
	out.settled = !bi.IsActive(it->second);
	return out;
}

void TreePartWorld::set_drops(std::shared_ptr<const StaticDrops> p_drops) {
	impl_->drops = std::move(p_drops);
}

// STAND-IN: a vehicle is a kinematic copy of its chassis in the part world, set to the vehicle's pose and velocities
// each step, so it pushes parts and parts never push it. Settle: one physics world holding parts and vehicles.
core::Status TreePartWorld::set_mover(
		uint32_t p_mover, const std::shared_ptr<const VehicleModel> &p_model, const TreePartMover &p_pose) {
	Impl &w = *impl_;
	if (p_model == nullptr) {
		return core::make_error("tree part world: mover " + std::to_string(p_mover) + " has no model");
	}
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	const JPH::Quat q =
			JPH::Quat(p_pose.rotation[0], p_pose.rotation[1], p_pose.rotation[2], p_pose.rotation[3]).Normalized();
	const auto found = w.movers.find(p_mover);
	if (found == w.movers.end()) {
		if (w.movers.size() >= w.options.max_movers) {
			return core::make_error("tree part world: " + std::to_string(w.options.max_movers) + " movers in use");
		}
		auto shape = w.mover_shapes.find(p_model.get());
		if (shape == w.mover_shapes.end()) {
			core::Result<JPH::RefConst<JPH::Shape>> made = vehicle_chassis_shape(*p_model);
			if (!made) {
				return made.error();
			}
			shape = w.mover_shapes.emplace(p_model.get(), *made).first;
		}
		JPH::BodyCreationSettings body(shape->second.GetPtr(), JPH::RVec3(to_jolt(p_pose.origin)), q,
				JPH::EMotionType::Kinematic, JPH::ObjectLayer(kTreePartMoverLayer));
		body.mUserData = uint64_t(p_mover);
		JPH::Body *created = bi.CreateBody(body);
		if (created == nullptr) {
			return core::make_error("tree part world: Jolt is out of bodies");
		}
		const JPH::RVec3 origin(to_jolt(p_pose.origin));
		const JPH::Vec3 linear = to_jolt(p_pose.linear_velocity);
		const JPH::Vec3 angular = to_jolt(p_pose.angular_velocity);
		bi.AddBody(created->GetID(), JPH::EActivation::Activate);
		bi.SetLinearAndAngularVelocity(created->GetID(), linear, angular);
		w.movers.emplace(p_mover, Impl::Mover{ created->GetID(), origin, q, linear, angular });
		w.contacts->mover_mass[uint64_t(p_mover)] = p_pose.mass;
		return core::Status::success();
	}
	Impl::Mover &mover = found->second;
	const JPH::RVec3 origin(to_jolt(p_pose.origin));
	const JPH::Vec3 linear = to_jolt(p_pose.linear_velocity);
	const JPH::Vec3 angular = to_jolt(p_pose.angular_velocity);
	const bool moved = (origin - mover.origin).LengthSq() > kMoverParkedStep * kMoverParkedStep ||
			std::fabs(q.Dot(mover.rotation)) < 1.0f - 0.125f * kMoverParkedTurn * kMoverParkedTurn ||
			(linear - mover.linear).LengthSq() > kMoverParkedSpeed * kMoverParkedSpeed ||
			(angular - mover.angular).LengthSq() > kMoverParkedSpeed * kMoverParkedSpeed;
	if (moved) {
		mover.origin = origin;
		mover.rotation = q;
		mover.linear = linear;
		mover.angular = angular;
		bi.SetPositionAndRotation(mover.body, origin, q, JPH::EActivation::Activate);
		bi.SetLinearAndAngularVelocity(mover.body, linear, angular);
	} else {
		// WHY: a parked kinematic body kept active wakes every sleeping part it touches each step, streaming poses.
		bi.DeactivateBody(mover.body);
	}
	w.contacts->mover_mass[uint64_t(p_mover)] = p_pose.mass;
	return core::Status::success();
}

void TreePartWorld::remove_mover(uint32_t p_mover) {
	Impl &w = *impl_;
	const auto it = w.movers.find(p_mover);
	if (it == w.movers.end()) {
		return;
	}
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	bi.RemoveBody(it->second.body);
	bi.DestroyBody(it->second.body);
	w.movers.erase(it);
	w.contacts->mover_mass.erase(uint64_t(p_mover));
}

std::span<const TreePartContact> TreePartWorld::contacts() const {
	return impl_->touched;
}
}
