#include "bf3/sim/tree_parts.h"

#include "jolt_convert.h"
#include "jolt_runtime.h"
#include "static_world_internal.h"

#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <cmath>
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

class PartBroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
	JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
	JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer p_layer) const override {
		return p_layer == kTreePartObjectLayer ? kPartBroadPhase : kStaticBroadPhase;
	}
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
	const char *GetBroadPhaseLayerName(JPH::BroadPhaseLayer p_layer) const override {
		return p_layer == kStaticBroadPhase ? "STATIC" : "TREE PART";
	}
#endif
};

class PartObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
	bool ShouldCollide(JPH::ObjectLayer p_layer, JPH::BroadPhaseLayer) const override {
		return p_layer == kTreePartObjectLayer;
	}
};

class PartObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
	bool ShouldCollide(JPH::ObjectLayer p_a, JPH::ObjectLayer p_b) const override {
		if (p_a != kTreePartObjectLayer && p_b != kTreePartObjectLayer) {
			return false;
		}
		const JPH::ObjectLayer other = p_a == kTreePartObjectLayer ? p_b : p_a;
		return other == kTreePartObjectLayer || other == JPH::ObjectLayer(StaticLayer::Collision) ||
				other == JPH::ObjectLayer(kStaticTerrainBodyLayer);
	}
};

struct IgnoreBox {
	JPH::Vec3 low;
	JPH::Vec3 high;
};

// STAND-IN: the broken tree's own collision stays in the static world, so its parts ignore static contacts inside the
// tree's box. Settle: per-tree static bodies removed on a break (notes R15-VG-split S1b).
class PartContacts final : public JPH::ContactListener {
public:
	std::unordered_map<uint64_t, IgnoreBox> boxes;

	JPH::ValidateResult OnContactValidate(const JPH::Body &p_one, const JPH::Body &p_two, JPH::RVec3Arg p_base,
			const JPH::CollideShapeResult &p_result) override {
		const JPH::Body *part = p_one.GetObjectLayer() == kTreePartObjectLayer ? &p_one : &p_two;
		const JPH::Body *other = part == &p_one ? &p_two : &p_one;
		if (!other->IsStatic()) {
			return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
		}
		const auto it = boxes.find(part->GetUserData());
		if (it == boxes.end()) {
			return JPH::ValidateResult::AcceptContact;
		}
		const JPH::Vec3 at = JPH::Vec3(p_base + p_result.mContactPointOn2);
		const bool inside = at.GetX() >= it->second.low.GetX() && at.GetY() >= it->second.low.GetY() &&
				at.GetZ() >= it->second.low.GetZ() && at.GetX() <= it->second.high.GetX() &&
				at.GetY() <= it->second.high.GetY() && at.GetZ() <= it->second.high.GetZ();
		return inside ? JPH::ValidateResult::RejectContact : JPH::ValidateResult::AcceptContact;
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
	std::unordered_map<uint32_t, JPH::BodyID> parts;
};

TreePartWorld::TreePartWorld(std::unique_ptr<Impl> p_impl) : impl_(std::move(p_impl)) {}

TreePartWorld::~TreePartWorld() {
	if (impl_ == nullptr || impl_->system == nullptr) {
		return;
	}
	JPH::BodyInterface &bi = impl_->system->GetBodyInterfaceNoLock();
	for (const auto &[id, body] : impl_->parts) {
		bi.RemoveBody(body);
		bi.DestroyBody(body);
	}
	impl_->parts.clear();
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
	const uint64_t max_bodies = uint64_t(specs.size()) + uint64_t(p_options.max_parts);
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
	w.contacts->boxes[uint64_t(p_id)] = IgnoreBox{ to_jolt(p_spec.ignore_low), to_jolt(p_spec.ignore_high) };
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
		bi.AddImpulse(it->second, to_jolt(p_impulse), JPH::RVec3(to_jolt(p_point)));
	}
}

bool TreePartWorld::has(uint32_t p_id) const {
	return impl_->parts.contains(p_id);
}

void TreePartWorld::remove(uint32_t p_id) {
	const auto it = impl_->parts.find(p_id);
	if (it == impl_->parts.end()) {
		return;
	}
	JPH::BodyInterface &bi = impl_->system->GetBodyInterfaceNoLock();
	bi.RemoveBody(it->second);
	bi.DestroyBody(it->second);
	impl_->contacts->boxes.erase(uint64_t(p_id));
	impl_->parts.erase(it);
}

size_t TreePartWorld::count() const {
	return impl_->parts.size();
}

core::Status TreePartWorld::step(float p_dt) {
	if (!std::isfinite(p_dt) || p_dt < 0.0f) {
		return core::make_error("tree part world: step of " + std::to_string(p_dt) + " s");
	}
	if (p_dt == 0.0f || impl_->parts.empty()) {
		return core::Status::success();
	}
	const int steps = int(std::clamp<float>(std::ceil(p_dt / kPartStepSeconds), 1.0f, float(kMaxPartSubSteps)));
	const JPH::EPhysicsUpdateError error = impl_->system->Update(p_dt, steps, impl_->temp.get(), impl_->jobs.get());
	if (error != JPH::EPhysicsUpdateError::None) {
		return core::make_error("tree part world: Jolt update error " + std::to_string(uint32_t(error)));
	}
	return core::Status::success();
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

}
