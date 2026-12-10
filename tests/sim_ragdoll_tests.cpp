#include "bf3/core/gameplay/death_body.h"
#include "bf3/core/res/havok_ragdoll.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/sim/ragdoll_world.h"
#include "bf3/sim/tree_parts.h"
#include "sim_world_support.h"
#include "test_support.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

using namespace bf3;
using namespace bf3::sim;
using namespace sim_world_test;

namespace {

std::shared_ptr<const core::res::RagdollDef> load_ragdoll() {
	test::Mounted *m = test::shared_mount_or_skip();
	if (m == nullptr) {
		return nullptr;
	}
	core::Result<core::LevelMount> mount = m->install->mount_superbundle("Win32/Levels/MP_001/MP_001");
	REQUIRE(mount.ok());
	REQUIRE(mount->load_all_bundles().ok());
	auto res = mount->read_res("animations/settings/ragdolls/ragdoll01");
	REQUIRE(res.ok());
	auto def = std::make_shared<core::res::RagdollDef>();
	const core::res::ResError e = core::res::RagdollDef::parse(res->second, res->first.res_meta, *def);
	REQUIRE_MESSAGE(e.ok(), e.message());
	return def;
}

std::shared_ptr<const StaticWorldShapes> floor_world() {
	std::vector<StaticTriangle> tris;
	add_floor(tris, -20.0f, -20.0f, 20.0f, 20.0f, 0.0f);
	core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(tris);
	REQUIRE(shapes.ok());
	return *shapes;
}

std::vector<RagdollBodyPose> rest_pose(const core::res::RagdollDef &p_def, float p_lift) {
	std::vector<RagdollBodyPose> out;
	for (const core::res::RagdollBodyDef &b : p_def.bodies) {
		RagdollBodyPose p;
		p.position = Vec3{ b.rest.trans.x, b.rest.trans.y + p_lift, b.rest.trans.z };
		p.rotation = b.rotation;
		out.push_back(p);
	}
	return out;
}

float joint_gap(const core::res::RagdollDef &p_def, const core::res::RagdollJointDef &p_joint,
		std::span<const RagdollBodyPose> p_pose) {
	auto world = [&](uint32_t p_body, const core::Vec3 &p_local) {
		const core::Transform t =
				core::Transform::from_rotation_translation(p_pose[p_body].rotation, p_pose[p_body].position);
		return t.transform_point(p_local);
	};
	return core::vec::length(core::vec::sub(
			world(p_joint.child, p_joint.child_frame.trans), world(p_joint.parent, p_joint.parent_frame.trans)));
}

}

TEST_SUITE("sim-ragdoll") {
	TEST_CASE("ragdoll01 in Jolt: a soldier let go standing on a floor falls, keeps its joints and freezes by the "
			  "R5-DT2 C rule") {
		std::shared_ptr<const core::res::RagdollDef> def = load_ragdoll();
		if (def == nullptr) {
			return;
		}
		core::Result<std::unique_ptr<RagdollWorld>> world = RagdollWorld::create(floor_world(), def);
		REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error().message));
		RagdollWorld &w = **world;
		CHECK(w.body_count() == 15);
		CHECK(std::count(w.parents().begin(), w.parents().end(), UINT32_MAX) == 1);
		const std::vector<RagdollBodyPose> start = rest_pose(*def, 0.05f);
		std::vector<Vec3> push(def->bodies.size(), Vec3{ 0.0f, 0.0f, 0.0f });
		push[size_t(def->find_body("Head"))] = Vec3{ 0.0f, 0.0f, 1.5f };
		REQUIRE(w.add(7, start, push, {}).ok());
		CHECK_FALSE(w.add(7, start, {}, {}).ok());
		CHECK(w.has(7));
		core::gameplay::RagdollSettle settle;
		const float dt = 1.0f / 60.0f;
		int frozen_at = -1;
		float worst_gap = 0.0f;
		std::vector<RagdollBodyPose> pose(def->bodies.size());
		for (int i = 1; i <= 600 && frozen_at < 0; ++i) {
			REQUIRE(w.step(dt).ok());
			REQUIRE(w.pose(7, pose));
			for (const core::res::RagdollJointDef &j : def->joints) {
				worst_gap = std::max(worst_gap, joint_gap(*def, j, pose));
			}
			if (settle.update(dt, w.max_linear_speed(7), w.max_angular_speed(7))) {
				w.freeze(7);
				frozen_at = i;
			}
		}
		CHECK(frozen_at > 30);
		CHECK(frozen_at < 480);
		CHECK(w.frozen(7));
		CHECK(worst_gap < 0.05f);
		REQUIRE(w.pose(7, pose));
		const RagdollBodyPose &hips = pose[size_t(def->find_body("Hips"))];
		std::printf("sim.ragdoll: frozen on step %d (%.2f s), hips %.3f m high, worst joint gap %.4f m\n", frozen_at,
				double(frozen_at) / 60.0, double(hips.position.y), double(worst_gap));
		CHECK(hips.position.y < 0.4f);
		CHECK(hips.position.y > 0.05f);
		for (const RagdollBodyPose &b : pose) {
			CHECK(std::isfinite(b.position.x));
			CHECK(b.position.y > -0.05f);
		}
		std::vector<RagdollBodyPose> later(def->bodies.size());
		REQUIRE(w.step(dt).ok());
		REQUIRE(w.pose(7, later));
		CHECK(later[0].position == pose[0].position);
		w.remove(7);
		CHECK_FALSE(w.has(7));
		CHECK(w.ragdoll_count() == 0);
	}

	TEST_CASE("ragdoll world refuses a pose of the wrong size and a non-rotation") {
		std::shared_ptr<const core::res::RagdollDef> def = load_ragdoll();
		if (def == nullptr) {
			return;
		}
		core::Result<std::unique_ptr<RagdollWorld>> world = RagdollWorld::create(floor_world(), def);
		REQUIRE(world.ok());
		std::vector<RagdollBodyPose> pose = rest_pose(*def, 0.0f);
		CHECK_FALSE((*world)->add(1, std::span(pose).subspan(1), {}, {}).ok());
		pose[3].rotation = { 0.0f, 0.0f, 0.0f, 0.0f };
		CHECK_FALSE((*world)->add(1, pose, {}, {}).ok());
		CHECK_FALSE((*world)->step(-1.0f).ok());
		CHECK((*world)->ragdoll_count() == 0);
	}
}

TEST_SUITE("sim-tree-parts") {
	TEST_CASE("sim.tree_parts: R15-VG-split's falling box topples under its break impulse and settles on the ground, "
			  "the stump never moves, and a dropped object's triangles are passed through") {
		std::vector<StaticTriangle> ground;
		add_floor(ground, -200.0f, -200.0f, 200.0f, 200.0f, 0.0f);
		const size_t trunk = ground.size();
		add_wall_x(ground, 0.0f, -0.05f, 0.05f, 0.0f, 8.0f);
		add_wall_x(ground, -0.05f, -0.05f, 0.05f, 0.0f, 8.0f);
		for (size_t i = trunk; i < ground.size(); ++i) {
			ground[i].object = 9;
		}
		const size_t pit = ground.size();
		add_floor(ground, 4.0f, 4.0f, 6.0f, 6.0f, 0.5f);
		for (size_t i = pit; i < ground.size(); ++i) {
			ground[i].object = 77;
		}
		core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(ground);
		REQUIRE(shapes.ok());
		core::Result<std::unique_ptr<TreePartWorld>> made = TreePartWorld::create(*shapes);
		REQUIRE(made.ok());
		TreePartWorld &world = **made;
		auto drops = std::make_shared<StaticDrops>();
		drops->drop(9);
		world.set_drops(drops);
		TreePartSpec stump;
		stump.frame.trans = Vec3{ 0.0f, 0.5f, 0.0f };
		stump.half_extents = Vec3{ 0.1f, 0.5f, 0.1f };
		REQUIRE(world.add(1, stump).ok());
		TreePartSpec falling;
		falling.frame.trans = Vec3{ 0.0f, 1.1f + 2.3725f, 0.0f };
		falling.half_extents = Vec3{ 0.1f, 2.3725f, 0.1f };
		falling.mass = 400.0f;
		falling.centre_of_mass = Vec3{ 0.0f, -0.4f * 2.3725f, 0.0f };
		falling.max_angular_velocity = 4.0f / 2.3725f;
		falling.linear_damping = 0.05f;
		falling.angular_damping = 0.65f;
		falling.spin = Vec3{ 0.2f, 0.4f, 0.3f };
		falling.simulated = true;
		REQUIRE(world.add(2, falling).ok());
		world.push(2, Vec3{ 4000.0f, 0.0f, 0.0f }, Vec3{ -0.1f, 3.0f, 0.0f });
		CHECK(!world.add(2, falling).ok());
		bool settled = false;
		float turned = 0.0f;
		for (int k = 0; k < 60 * 20 && !settled; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
			const std::optional<TreePartPose> pose = world.pose(2);
			REQUIRE(pose);
			const core::Transform t = core::Transform::from_rotation_translation(pose->rotation, pose->position);
			turned = std::acos(std::clamp(t.up.y, -1.0f, 1.0f)) * 57.29578f;
			settled = pose->settled;
		}
		const std::optional<TreePartPose> rest = world.pose(2);
		REQUIRE(rest);
		std::printf(
				"sim.tree_parts: the falling box turned %.1f degrees and settled at (%.2f %.3f %.2f) (settled %d)\n",
				double(turned), double(rest->position.x), double(rest->position.y), double(rest->position.z),
				int(settled));
		CHECK(settled);
		CHECK(turned > 60.0f);
		CHECK(rest->position.y > 0.0f);
		CHECK(rest->position.y < 1.0f);
		const std::optional<TreePartPose> stump_pose = world.pose(1);
		REQUIRE(stump_pose);
		CHECK(stump_pose->position.y == 0.5f);

		TreePartSpec sunk = falling;
		sunk.frame.trans = Vec3{ 5.0f, 3.0f, 5.0f };
		sunk.spin.reset();
		REQUIRE(world.add(3, sunk).ok());
		for (int k = 0; k < 180; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
		}
		CHECK(world.pose(3)->position.y > 2.7f);
		CHECK(world.pose(3)->settled);
		drops->drop(77);
		for (int k = 0; k < 120; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
		}
		CHECK(world.pose(3)->position.y < 2.5f);
		world.remove(3);
		CHECK(!world.has(3));
		CHECK(world.count() == 2);

		TreePartSpec log = falling;
		log.frame = core::Transform::from_rotation_translation(
				{ 0.0f, 0.0f, 0.70710678f, 0.70710678f }, Vec3{ -20.0f, 0.2f, 0.0f });
		log.spin.reset();
		REQUIRE(world.add(4, log).ok());
		const std::shared_ptr<const VehicleModel> jeep = box_model(1.0f, 1.5f, 2.5f);
		TreePartMover mover;
		mover.origin = Vec3{ -20.0f, 0.05f, -8.0f };
		mover.linear_velocity = Vec3{ 0.0f, 0.0f, 6.0f };
		mover.mass = 2000.0f;
		size_t touched = 0;
		TreePartContact first;
		for (int k = 0; k < 120 && touched == 0; ++k) {
			REQUIRE(world.set_mover(7, jeep, mover).ok());
			REQUIRE(world.step(1.0f / 60.0f).ok());
			mover.origin.z += 6.0f / 60.0f;
			for (const TreePartContact &c : world.contacts()) {
				if (c.part == 4 && touched++ == 0) {
					first = c;
				}
			}
		}
		REQUIRE(touched > 0);
		CHECK(first.mover == 7);
		CHECK(first.mass == 2000.0f);
		CHECK(first.velocity.z == doctest::Approx(6.0f).epsilon(0.05));
		world.remove_mover(7);
		CHECK(!world.set_mover(8, nullptr, mover).ok());
	}

	// SOURCE: notes R17-VG-hinge H2 to H4 and its checker: a ball socket at the box's lower end, twist held to +-0.1
	// rad about the world's up, the cone free, released only on demand.
	TEST_CASE(
			"sim.tree_parts: R17-VG-hinge's joint holds a pushed box on its pivot with its twist held, and a released "
			"box falls free") {
		std::vector<StaticTriangle> ground;
		add_floor(ground, -200.0f, -200.0f, 200.0f, 200.0f, 0.0f);
		core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(ground);
		REQUIRE(shapes.ok());
		core::Result<std::unique_ptr<TreePartWorld>> made = TreePartWorld::create(*shapes);
		REQUIRE(made.ok());
		TreePartWorld &world = **made;
		TreePartSpec box;
		box.frame.trans = Vec3{ 0.0f, 1.0f + 3.0f, 0.0f };
		box.half_extents = Vec3{ 0.1f, 3.0f, 0.1f };
		box.mass = 400.0f;
		box.centre_of_mass = Vec3{ 0.0f, -0.7f * 3.0f, 0.0f };
		box.max_angular_velocity = 4.0f / 3.0f;
		box.linear_damping = 0.05f;
		box.angular_damping = 0.85f;
		box.simulated = true;
		REQUIRE(world.add(1, box).ok());
		TreePartHinge hinge;
		hinge.pivot = Vec3{ 0.0f, 0.85f, 0.0f };
		hinge.twist_min = -0.1f;
		hinge.twist_max = 0.1f;
		hinge.cone_max = 3.14f;
		REQUIRE(world.hinge(1, hinge).ok());
		CHECK(!world.hinge(1, hinge).ok());
		CHECK(!world.hinge(9, hinge).ok());
		CHECK(world.hinged(1));
		world.push(1, Vec3{ 4000.0f, 0.0f, 0.0f }, Vec3{ 0.0f, 6.0f, 0.3f });
		const Vec3 local{ 0.0f, -3.15f, 0.0f };
		float peak = 0.0f, drift = 0.0f, twist = 0.0f, tilt = 0.0f;
		for (int k = 0; k < 600; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
			const std::optional<TreePartPose> p = world.pose(1);
			REQUIRE(p);
			const core::Transform t = core::Transform::from_rotation_translation(p->rotation, p->position);
			const float off = core::vec::length(core::vec::sub(t.transform_point(local), hinge.pivot));
			peak = std::max(peak, off);
			drift = k >= 480 ? std::max(drift, off) : drift;
			const float angle = 2.0f * std::atan2(p->rotation[1], p->rotation[3]);
			twist = std::max(twist, std::fabs(angle));
			tilt = std::acos(std::clamp(t.up.y, -1.0f, 1.0f)) * 57.29578f;
		}
		std::printf("sim.tree_parts: the hinged box tilted %.0f degrees, its pivot moved at most %.4f m, %.4f m in the "
					"last 2 s, its twist reached %.3f rad\n",
				double(tilt), double(peak), double(drift), double(twist));
		CHECK(peak < 0.1f);
		CHECK(drift < 0.01f);
		CHECK(twist <= 0.11f);
		CHECK(tilt > 60.0f);
		world.release(1);
		CHECK(!world.hinged(1));
		world.push(1, Vec3{ 0.0f, 8000.0f, 0.0f }, world.pose(1)->position);
		for (int k = 0; k < 30; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
		}
		const core::Transform freed =
				core::Transform::from_rotation_translation(world.pose(1)->rotation, world.pose(1)->position);
		CHECK(core::vec::length(core::vec::sub(freed.transform_point(local), hinge.pivot)) > 0.5f);
		REQUIRE(world.add(2, box).ok());
		REQUIRE(world.hinge(2, hinge).ok());
		world.remove(2);
		CHECK(!world.hinged(2));
		CHECK(!world.has(2));
		REQUIRE(world.step(1.0f / 60.0f).ok());
	}
}
