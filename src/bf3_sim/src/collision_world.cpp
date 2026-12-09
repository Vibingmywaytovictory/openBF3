#include "collision_world_internal.h"

#include "bf3/core/util/finite.h"

#include "jolt_runtime.h"
#include "static_world_internal.h"

#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/TransformedShape.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace bf3::sim {

namespace {

constexpr JPH::BroadPhaseLayer kStaticBroadPhase(0);
constexpr uint32_t kMaskCount = 8;

class StaticBroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
	JPH::uint GetNumBroadPhaseLayers() const override { return 1; }
	JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer) const override { return kStaticBroadPhase; }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
	const char *GetBroadPhaseLayerName(JPH::BroadPhaseLayer) const override { return "STATIC"; }
#endif
};

class StaticObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
	bool ShouldCollide(JPH::ObjectLayer p_layer, JPH::BroadPhaseLayer) const override { return p_layer >= kStaticLayerCount; }
};

class StaticObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
	bool ShouldCollide(JPH::ObjectLayer p_a, JPH::ObjectLayer p_b) const override {
		return p_a >= kStaticLayerCount || p_b >= kStaticLayerCount;
	}
};

class MaskBroadPhaseFilter final : public JPH::BroadPhaseLayerFilter {
public:
	explicit MaskBroadPhaseFilter(uint32_t p_mask) :
			mask_(p_mask) {}
	bool ShouldCollide(JPH::BroadPhaseLayer) const override {
		++queries_;
		return mask_ != 0;
	}
	uint64_t queries() const { return queries_; }

private:
	uint32_t mask_;
	mutable uint64_t queries_ = 0;
};

class MaskObjectFilter final : public JPH::ObjectLayerFilter {
public:
	explicit MaskObjectFilter(uint32_t p_mask) :
			mask_(p_mask) {}
	bool ShouldCollide(JPH::ObjectLayer p_layer) const override { return p_layer < kStaticLayerCount && ((mask_ >> p_layer) & 1u) != 0; }

private:
	uint32_t mask_;
};

class DeeperThanCollector final : public JPH::CollideShapeCollector {
public:
	explicit DeeperThanCollector(float p_tolerance) :
			tolerance_(p_tolerance) {}
	void AddHit(const JPH::CollideShapeResult &p_result) override {
		if (p_result.mPenetrationDepth > tolerance_) {
			hit_ = true;
			ForceEarlyOut();
		}
	}
	bool hit() const { return hit_; }

private:
	float tolerance_;
	bool hit_ = false;
};

using bf3::core::finite;

JPH::BodyID body_of(const JPH::RayCastResult &p_hit) {
	return p_hit.mBodyID;
}

JPH::BodyID body_of(const JPH::CollideShapeResult &p_hit) {
	return p_hit.mBodyID2;
}

// WHY: a dropped object's triangles stay in the cooked tiles, so its hits are discarded before the query's own
// collector sees them; with nothing dropped the query runs on its own collector alone.
template <class Base> class SkipDropped final : public Base {
public:
	using Result = typename Base::ResultType;
	SkipDropped(const CollisionWorld::Impl &p_world, const StaticDrops::Set &p_set, Base &r_inner) :
			world_(p_world), set_(p_set), inner_(r_inner) {}
	void AddHit(const Result &p_hit) override {
		if (world_.dropped_hit(set_, body_of(p_hit), p_hit.mSubShapeID2)) {
			return;
		}
		inner_.AddHit(p_hit);
		if (inner_.ShouldEarlyOut()) {
			this->ForceEarlyOut();
		} else {
			this->UpdateEarlyOutFraction(inner_.GetEarlyOutFraction());
		}
	}

private:
	const CollisionWorld::Impl &world_;
	const StaticDrops::Set &set_;
	Base &inner_;
};

// INFERRED: a hit's object is its placed object, else its terrain, else its cooked tile and layer (geometry with no
// object merges per tile). Settle: how the level's Havok static bodies group the triangles.
bool same_body(const StaticHit &p_a, const StaticHit &p_b) {
	if (p_a.object != kNoStaticObject || p_b.object != kNoStaticObject) {
		return p_a.object == p_b.object;
	}
	if (p_a.terrain != kNoStaticTerrain || p_b.terrain != kNoStaticTerrain) {
		return p_a.terrain == p_b.terrain;
	}
	return p_a.tile == p_b.tile && p_a.layer == p_b.layer;
}

class OnBody final : public JPH::CastRayCollector {
public:
	OnBody(const CollisionWorld::Impl &p_world, const StaticHit &p_body) : world_(p_world), body_(p_body) {}
	void AddHit(const JPH::RayCastResult &p_hit) override {
		if (p_hit.mFraction >= GetEarlyOutFraction()) {
			return;
		}
		StaticHit h;
		world_.describe_hit(p_hit.mBodyID, p_hit.mSubShapeID2, h);
		if (same_body(h, body_)) {
			hit = p_hit;
			had = true;
			UpdateEarlyOutFraction(p_hit.mFraction);
		}
	}
	JPH::RayCastResult hit;
	bool had = false;

private:
	const CollisionWorld::Impl &world_;
	const StaticHit &body_;
};

template <class Base, class Run> void collect(const CollisionWorld::Impl &p_world, Base &r_collector, Run &&p_run) {
	const std::shared_ptr<const StaticDrops::Set> set = p_world.dropped();
	if (set == nullptr) {
		p_run(r_collector);
		return;
	}
	SkipDropped<Base> filtered(p_world, *set, r_collector);
	p_run(filtered);
}

JPH::Vec3 to_jolt(const Vec3 &p_v) {
	return JPH::Vec3(p_v[0], p_v[1], p_v[2]);
}

Vec3 from_jolt(JPH::Vec3Arg p_v) {
	return { p_v.GetX(), p_v.GetY(), p_v.GetZ() };
}

JPH::RefConst<JPH::Shape> upright_capsule(float p_radius, float p_height) {
	if (!std::isfinite(p_radius) || !std::isfinite(p_height) || p_radius <= 0.0f || p_height < 2.0f * p_radius) {
		return nullptr;
	}
	const float half_cylinder = 0.5f * p_height - p_radius;
	if (half_cylinder <= 1e-6f) {
		return new JPH::SphereShape(p_radius);
	}
	return new JPH::CapsuleShape(half_cylinder, p_radius);
}

}

const JPH::BroadPhaseLayerFilter &CollisionWorld::Impl::broadphase_filter(uint32_t p_mask) const {
	return *broadphase_filters[p_mask & (kMaskCount - 1)];
}

const JPH::ObjectLayerFilter &CollisionWorld::Impl::object_filter(uint32_t p_mask) const {
	return *object_filters[p_mask & (kMaskCount - 1)];
}

void CollisionWorld::Impl::describe_hit(const JPH::BodyID &p_body, const JPH::SubShapeID &p_sub_shape, StaticHit &r_hit) const {
	const uint64_t user = system->GetBodyInterfaceNoLock().GetUserData(p_body);
	if ((user & kCollisionBoxUser) != 0) {
		const auto it = boxes.find(uint32_t(user & 0xFFFF'FFFFu));
		r_hit.tile = kNoStaticTile;
		r_hit.layer = StaticLayer::Collision;
		r_hit.tag = it != boxes.end() ? it->second.tag : SurfaceTag();
		r_hit.object = it != boxes.end() ? it->second.object : kNoStaticObject;
		return;
	}
	const uint64_t tile = user >> 2;
	const uint32_t layer = uint32_t(user & 3u);
	if (layer == kStaticTerrainBodyLayer) {

		r_hit.tile = kNoStaticTile;
		r_hit.terrain = uint32_t(tile);
		r_hit.layer = StaticLayer::Collision;
		r_hit.tag = tile < shapes->impl().terrains.size() ? static_terrain_tag() : SurfaceTag();
		return;
	}
	r_hit.tile = uint32_t(tile);
	r_hit.layer = StaticLayer(layer < kStaticLayerCount ? layer : 0);
	r_hit.tag = SurfaceTag();
	const StaticWorldShapes::Impl &s = shapes->impl();
	if (tile >= s.tiles.size() || layer >= kStaticLayerCount) {
		return;
	}
	const JPH::Shape *shape = s.tiles[tile].shapes[layer].GetPtr();
	if (shape == nullptr || shape->GetSubType() != JPH::EShapeSubType::Mesh) {
		return;
	}
	const uint32_t index = static_cast<const JPH::MeshShape *>(shape)->GetTriangleUserData(p_sub_shape);
	r_hit.tag = shapes->tag(tile, index);
	r_hit.object = shapes->object(tile, index);
}

std::shared_ptr<const StaticDrops::Set> CollisionWorld::Impl::dropped() const {
	std::shared_ptr<const StaticDrops::Set> set = drops != nullptr ? drops->snapshot() : nullptr;
	return set != nullptr && !set->empty() ? set : nullptr;
}

bool CollisionWorld::Impl::dropped_hit(
		const StaticDrops::Set &p_set, const JPH::BodyID &p_body, const JPH::SubShapeID &p_sub_shape) const {
	const uint64_t user = system->GetBodyInterfaceNoLock().GetUserData(p_body);
	const uint32_t object = static_object_of(shapes->impl(), user, p_sub_shape);
	return object != kNoStaticObject && StaticDrops::holds(p_set, object);
}

namespace {

JPH::Vec3 face_normal(const CollisionWorld::Impl &p_impl, const JPH::BodyID &p_body, const JPH::SubShapeID &p_sub_shape,
		JPH::Vec3Arg p_towards, JPH::Vec3Arg p_at) {
	const JPH::BodyInterface &bi = p_impl.system->GetBodyInterfaceNoLock();
	const uint64_t user = bi.GetUserData(p_body);
	const uint64_t tile = user >> 2;
	const uint32_t layer = uint32_t(user & 3u);
	const StaticWorldShapes::Impl &s = p_impl.shapes->impl();
	JPH::Vec3 n;
	if ((user & kCollisionBoxUser) != 0) {
		n = bi.GetTransformedShape(p_body).GetWorldSpaceSurfaceNormal(p_sub_shape, JPH::RVec3(p_at));
	} else if (layer == kStaticTerrainBodyLayer) {
		const JPH::RefConst<JPH::Shape> shape = bi.GetShape(p_body);
		n = static_face_normal(s, user, shape.GetPtr(), p_sub_shape);
	} else if (tile >= s.tiles.size() || layer >= kStaticLayerCount || s.tiles[tile].shapes[layer] == nullptr) {
		return JPH::Vec3::sAxisY();
	} else {
		n = s.tiles[tile].shapes[layer]->GetSurfaceNormal(p_sub_shape, JPH::Vec3::sZero());
	}
	if (n.Dot(p_towards) < 0.0f) {
		n = -n;
	}
	return n;
}
}

CollisionWorld::CollisionWorld(std::unique_ptr<Impl> p_impl) :
		impl_(std::move(p_impl)) {}

CollisionWorld::~CollisionWorld() {
	Impl &w = *impl_;
	if (w.system) {
		JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
		if (!w.bodies.empty()) {
			bi.RemoveBodies(w.bodies.data(), int(w.bodies.size()));
			bi.DestroyBodies(w.bodies.data(), int(w.bodies.size()));
		}
	}
	if (w.system) {
		JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
		for (const auto &[id, box] : w.boxes) {
			bi.RemoveBody(box.body);
			bi.DestroyBody(box.body);
		}
	}
	w.boxes.clear();
	w.bodies.clear();
	w.system.reset();
	w.temp.reset();
}

core::Result<std::unique_ptr<CollisionWorld>> CollisionWorld::create(std::shared_ptr<const StaticWorldShapes> p_shapes, const CollisionWorldOptions &p_options) {
	if (p_shapes == nullptr) {
		return core::make_error("collision world: no static shapes");
	}
	if (p_options.temp_allocator_bytes < (64u << 10)) {
		return core::make_error("collision world: temp_allocator_bytes " + std::to_string(p_options.temp_allocator_bytes) + " is below 64 KiB");
	}
	const std::vector<StaticBodySpec> specs = static_body_specs(p_shapes->impl());
	const size_t static_bodies = specs.size();
	const uint64_t max_bodies = uint64_t(static_bodies) + p_options.max_dynamic_bodies;
	if (max_bodies > (1u << 22)) {
		return core::make_error("collision world: " + std::to_string(max_bodies) + " bodies exceed Jolt's limit");
	}

	auto impl = std::make_unique<Impl>();
	Impl &w = *impl;
	w.runtime = jolt_runtime_acquire();
	w.shapes = std::move(p_shapes);
	w.broadphase_layers = std::make_unique<StaticBroadPhaseLayers>();
	w.object_vs_broadphase = std::make_unique<StaticObjectVsBroadPhase>();
	w.object_pairs = std::make_unique<StaticObjectPairs>();
	for (uint32_t mask = 0; mask < kMaskCount; ++mask) {
		w.broadphase_filters.push_back(std::make_unique<MaskBroadPhaseFilter>(mask));
		w.object_filters.push_back(std::make_unique<MaskObjectFilter>(mask));
	}
	w.temp = std::make_unique<JPH::TempAllocatorImpl>(p_options.temp_allocator_bytes);
	w.system = std::make_unique<JPH::PhysicsSystem>();
	const JPH::uint pairs = std::max<JPH::uint>(1024, p_options.max_dynamic_bodies * 4);
	w.system->Init(JPH::uint(max_bodies), 0, pairs, pairs, *w.broadphase_layers, *w.object_vs_broadphase, *w.object_pairs);

	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	w.bodies.reserve(static_bodies);
	for (const StaticBodySpec &spec : specs) {
		JPH::BodyCreationSettings settings(spec.shape, JPH::RVec3(spec.position), spec.rotation, JPH::EMotionType::Static, JPH::ObjectLayer(spec.layer));
		settings.mUserData = spec.user;
		JPH::Body *body = bi.CreateBody(settings);
		if (body == nullptr) {
			return core::make_error("collision world: Jolt refused body " + std::to_string(w.bodies.size()));
		}
		w.bodies.push_back(body->GetID());
	}
	if (!w.bodies.empty()) {
		const JPH::BodyInterface::AddState state = bi.AddBodiesPrepare(w.bodies.data(), int(w.bodies.size()));
		bi.AddBodiesFinalize(w.bodies.data(), int(w.bodies.size()), state, JPH::EActivation::DontActivate);
	}
	w.system->OptimizeBroadPhase();
	return std::unique_ptr<CollisionWorld>(new CollisionWorld(std::move(impl)));
}

uint64_t CollisionWorld::query_count() const {
	uint64_t total = 0;
	for (const std::unique_ptr<JPH::BroadPhaseLayerFilter> &f : impl_->broadphase_filters) {
		total += static_cast<const MaskBroadPhaseFilter *>(f.get())->queries();
	}
	return total;
}

const std::shared_ptr<const StaticWorldShapes> &CollisionWorld::shapes() const {
	return impl_->shapes;
}

void CollisionWorld::set_drops(std::shared_ptr<const StaticDrops> p_drops) {
	impl_->drops = std::move(p_drops);
}

core::Status CollisionWorld::add_box(uint32_t p_box, const core::Transform &p_frame, const Vec3 &p_half_extents,
		const SurfaceTag &p_tag, uint32_t p_object) {
	Impl &w = *impl_;
	if (w.boxes.contains(p_box)) {
		return core::make_error("collision world: box " + std::to_string(p_box) + " exists");
	}
	const JPH::Vec3 half = to_jolt(p_half_extents);
	if (!finite(p_frame.trans) || !(half.ReduceMin() > 0.0f)) {
		return core::make_error("collision world: box " + std::to_string(p_box) + " has no extent");
	}
	// STAND-IN: Jolt's default convex radius (5 cm) rounds the stump box's edges. Settle: the part creator's box shape
	// (notes R15-VG-split Not found).
	const JPH::RefConst<JPH::Shape> shape =
			new JPH::BoxShape(half, std::min(JPH::cDefaultConvexRadius, half.ReduceMin()));
	const JPH::Mat44 m(JPH::Vec4(p_frame.right.x, p_frame.right.y, p_frame.right.z, 0.0f),
			JPH::Vec4(p_frame.up.x, p_frame.up.y, p_frame.up.z, 0.0f),
			JPH::Vec4(p_frame.forward.x, p_frame.forward.y, p_frame.forward.z, 0.0f),
			JPH::Vec4(0.0f, 0.0f, 0.0f, 1.0f));
	JPH::BodyCreationSettings settings(shape, JPH::RVec3(to_jolt(p_frame.trans)), m.GetQuaternion().Normalized(),
			JPH::EMotionType::Static, JPH::ObjectLayer(StaticLayer::Collision));
	settings.mUserData = kCollisionBoxUser | uint64_t(p_box);
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	JPH::Body *body = bi.CreateBody(settings);
	if (body == nullptr) {
		return core::make_error("collision world: Jolt refused box " + std::to_string(p_box));
	}
	bi.AddBody(body->GetID(), JPH::EActivation::DontActivate);
	w.boxes.emplace(p_box, Impl::Box{ body->GetID(), p_tag, p_object });
	return core::Status::success();
}

void CollisionWorld::remove_box(uint32_t p_box) {
	Impl &w = *impl_;
	const auto it = w.boxes.find(p_box);
	if (it == w.boxes.end()) {
		return;
	}
	JPH::BodyInterface &bi = w.system->GetBodyInterfaceNoLock();
	bi.RemoveBody(it->second.body);
	bi.DestroyBody(it->second.body);
	w.boxes.erase(it);
}

bool CollisionWorld::has_box(uint32_t p_box) const {
	return impl_->boxes.contains(p_box);
}

bool CollisionWorld::ray(const Vec3 &p_origin, const Vec3 &p_delta, uint32_t p_mask, StaticHit *r_hit) const {
	const Impl &w = *impl_;
	if (!finite(p_origin) || !finite(p_delta)) {
		return false;
	}
	const JPH::Vec3 delta = to_jolt(p_delta);
	if (delta.LengthSq() <= 0.0f) {
		return false;
	}
	const JPH::RRayCast cast(JPH::RVec3(to_jolt(p_origin)), delta);
	JPH::RayCastSettings settings;
	// INFERRED: Havok's level collision is two-sided, so every query of this file (rays, sweeps, overlaps) hits back
	// faces. Settle: a note on the sidedness of Havok's level meshes.
	settings.SetBackFaceMode(JPH::EBackFaceMode::CollideWithBackFaces);
	JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector;
	collect<JPH::CastRayCollector>(w, collector, [&](JPH::CastRayCollector &r_c) {
		w.system->GetNarrowPhaseQueryNoLock().CastRay(cast, settings, r_c, w.broadphase_filter(p_mask),
				w.object_filter(p_mask), w.body_filter, w.shape_filter);
	});
	if (!collector.HadHit()) {
		return false;
	}
	if (r_hit != nullptr) {
		const JPH::RayCastResult &hit = collector.mHit;
		*r_hit = StaticHit();
		w.describe_hit(hit.mBodyID, hit.mSubShapeID2, *r_hit);
		r_hit->fraction = hit.mFraction;
		r_hit->position = from_jolt(to_jolt(p_origin) + delta * hit.mFraction);
		r_hit->normal = from_jolt(face_normal(w, hit.mBodyID, hit.mSubShapeID2, -delta, to_jolt(r_hit->position)));
	}
	return true;
}

bool CollisionWorld::ray_any(const Vec3 &p_origin, const Vec3 &p_delta, uint32_t p_mask) const {
	const Impl &w = *impl_;
	if (!finite(p_origin) || !finite(p_delta)) {
		return false;
	}
	const JPH::Vec3 delta = to_jolt(p_delta);
	if (delta.LengthSq() <= 0.0f) {
		return false;
	}
	const JPH::RRayCast cast(JPH::RVec3(to_jolt(p_origin)), delta);
	JPH::RayCastSettings settings;
	settings.SetBackFaceMode(JPH::EBackFaceMode::CollideWithBackFaces);
	JPH::AnyHitCollisionCollector<JPH::CastRayCollector> collector;
	collect<JPH::CastRayCollector>(w, collector, [&](JPH::CastRayCollector &r_c) {
		w.system->GetNarrowPhaseQueryNoLock().CastRay(cast, settings, r_c, w.broadphase_filter(p_mask),
				w.object_filter(p_mask), w.body_filter, w.shape_filter);
	});
	return collector.HadHit();
}

// SOURCE: notes R16-WH-bipod B2 (the support's vertical ray is cast against the object the face ray hit only).
bool CollisionWorld::ray_on(
		const Vec3 &p_origin, const Vec3 &p_delta, uint32_t p_mask, const StaticHit &p_body, StaticHit *r_hit) const {
	const Impl &w = *impl_;
	if (!finite(p_origin) || !finite(p_delta)) {
		return false;
	}
	const JPH::Vec3 delta = to_jolt(p_delta);
	if (delta.LengthSq() <= 0.0f) {
		return false;
	}
	const JPH::RRayCast cast(JPH::RVec3(to_jolt(p_origin)), delta);
	JPH::RayCastSettings settings;
	settings.SetBackFaceMode(JPH::EBackFaceMode::CollideWithBackFaces);
	OnBody collector(w, p_body);
	collect<JPH::CastRayCollector>(w, collector, [&](JPH::CastRayCollector &r_c) {
		w.system->GetNarrowPhaseQueryNoLock().CastRay(cast, settings, r_c, w.broadphase_filter(p_mask),
				w.object_filter(p_mask), w.body_filter, w.shape_filter);
	});
	if (!collector.had) {
		return false;
	}
	if (r_hit != nullptr) {
		const JPH::RayCastResult &hit = collector.hit;
		*r_hit = StaticHit();
		w.describe_hit(hit.mBodyID, hit.mSubShapeID2, *r_hit);
		r_hit->fraction = hit.mFraction;
		r_hit->position = from_jolt(to_jolt(p_origin) + delta * hit.mFraction);
		r_hit->normal = from_jolt(face_normal(w, hit.mBodyID, hit.mSubShapeID2, -delta, to_jolt(r_hit->position)));
	}
	return true;
}

bool CollisionWorld::sweep_capsule(const Vec3 &p_feet, float p_radius, float p_height, const Vec3 &p_delta, uint32_t p_mask, StaticHit *r_hit) const {
	const Impl &w = *impl_;
	if (!finite(p_feet) || !finite(p_delta)) {
		return false;
	}
	const JPH::RefConst<JPH::Shape> shape = upright_capsule(p_radius, p_height);
	if (shape == nullptr) {
		return false;
	}
	const JPH::Vec3 center = to_jolt(p_feet) + JPH::Vec3(0.0f, 0.5f * p_height, 0.0f);
	const JPH::Vec3 delta = to_jolt(p_delta);
	if (delta.LengthSq() <= 1e-12f) {

		JPH::CollideShapeSettings settings;
		settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
		JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> collector;
		collect<JPH::CollideShapeCollector>(w, collector, [&](JPH::CollideShapeCollector &r_c) {
			w.system->GetNarrowPhaseQueryNoLock().CollideShape(shape, JPH::Vec3::sOne(),
					JPH::RMat44::sTranslation(JPH::RVec3(center)), settings, JPH::RVec3(center), r_c,
					w.broadphase_filter(p_mask), w.object_filter(p_mask), w.body_filter, w.shape_filter);
		});
		if (!collector.HadHit()) {
			return false;
		}
		if (r_hit != nullptr) {
			const JPH::CollideShapeResult &hit = collector.mHit;
			*r_hit = StaticHit();
			w.describe_hit(hit.mBodyID2, hit.mSubShapeID2, *r_hit);
			r_hit->fraction = 0.0f;
			r_hit->position = from_jolt(center + hit.mContactPointOn2);
			JPH::Vec3 towards = -hit.mPenetrationAxis;
			if (towards.LengthSq() <= 1e-12f) {
				towards = JPH::Vec3::sAxisY();
			}
			r_hit->normal =
					from_jolt(face_normal(w, hit.mBodyID2, hit.mSubShapeID2, towards, to_jolt(r_hit->position)));
		}
		return true;
	}
	const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(shape, JPH::Vec3::sOne(), JPH::RMat44::sTranslation(JPH::RVec3(center)), delta);
	JPH::ShapeCastSettings settings;
	settings.SetBackFaceMode(JPH::EBackFaceMode::CollideWithBackFaces);
	settings.mReturnDeepestPoint = true;
	JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
	collect<JPH::CastShapeCollector>(w, collector, [&](JPH::CastShapeCollector &r_c) {
		w.system->GetNarrowPhaseQueryNoLock().CastShape(cast, settings, JPH::RVec3(center), r_c,
				w.broadphase_filter(p_mask), w.object_filter(p_mask), w.body_filter, w.shape_filter);
	});
	if (!collector.HadHit()) {
		return false;
	}
	if (r_hit != nullptr) {
		const JPH::ShapeCastResult &hit = collector.mHit;
		*r_hit = StaticHit();
		w.describe_hit(hit.mBodyID2, hit.mSubShapeID2, *r_hit);
		r_hit->fraction = hit.mFraction;
		r_hit->position = from_jolt(center + hit.mContactPointOn2);

		JPH::Vec3 towards = -hit.mPenetrationAxis;
		if (towards.LengthSq() <= 1e-12f) {
			towards = -delta;
		}
		r_hit->normal = from_jolt(face_normal(w, hit.mBodyID2, hit.mSubShapeID2, towards, to_jolt(r_hit->position)));
	}
	return true;
}

bool CollisionWorld::overlap_capsule(const Vec3 &p_feet, float p_radius, float p_height, uint32_t p_mask, float p_tolerance) const {
	const Impl &w = *impl_;
	if (!finite(p_feet) || !std::isfinite(p_tolerance)) {
		return false;
	}
	const JPH::RefConst<JPH::Shape> shape = upright_capsule(p_radius, p_height);
	if (shape == nullptr) {
		return false;
	}
	const JPH::Vec3 center = to_jolt(p_feet) + JPH::Vec3(0.0f, 0.5f * p_height, 0.0f);
	JPH::CollideShapeSettings settings;
	settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
	DeeperThanCollector collector(std::max(p_tolerance, 0.0f));
	collect<JPH::CollideShapeCollector>(w, collector, [&](JPH::CollideShapeCollector &r_c) {
		w.system->GetNarrowPhaseQueryNoLock().CollideShape(shape, JPH::Vec3::sOne(),
				JPH::RMat44::sTranslation(JPH::RVec3(center)), settings, JPH::RVec3(center), r_c,
				w.broadphase_filter(p_mask), w.object_filter(p_mask), w.body_filter, w.shape_filter);
	});
	return collector.hit();
}

bool CollisionWorld::overlap_box(const Vec3 &p_center, const Vec3 &p_half, float p_yaw, uint32_t p_mask, float p_tolerance) const {
	const Impl &w = *impl_;
	if (!finite(p_center) || !finite(p_half) || !std::isfinite(p_yaw) || !std::isfinite(p_tolerance)) {
		return false;
	}
	const JPH::Vec3 half = to_jolt(p_half);
	if (half.ReduceMin() <= 0.0f) {
		return false;
	}
	// STAND-IN: Jolt's default convex radius (5 cm) rounds the box's edges. Settle: a note on Havok's box queries.
	const JPH::RefConst<JPH::Shape> shape = new JPH::BoxShape(half, std::min(JPH::cDefaultConvexRadius, 0.5f * half.ReduceMin()));
	const JPH::RMat44 transform = JPH::RMat44::sRotationTranslation(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), p_yaw), JPH::RVec3(to_jolt(p_center)));
	JPH::CollideShapeSettings settings;
	settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
	DeeperThanCollector collector(std::max(p_tolerance, 0.0f));
	collect<JPH::CollideShapeCollector>(w, collector, [&](JPH::CollideShapeCollector &r_c) {
		w.system->GetNarrowPhaseQueryNoLock().CollideShape(shape, JPH::Vec3::sOne(), transform, settings,
				JPH::RVec3(to_jolt(p_center)), r_c, w.broadphase_filter(p_mask), w.object_filter(p_mask), w.body_filter,
				w.shape_filter);
	});
	return collector.hit();
}

bool CollisionWorld::ground_below(const Vec3 &p_from, float p_max_drop, uint32_t p_mask, StaticHit *r_hit) const {

	if (!std::isfinite(p_max_drop) || p_max_drop <= 0.0f) {
		return false;
	}
	return ray(p_from, { 0.0f, -p_max_drop, 0.0f }, p_mask, r_hit);
}

}
