#include "bf3/core/gameplay/death_body.h"
#include "bf3/core/gameplay/tree_break.h"
#include "bf3/core/res/havok_ragdoll.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/sim/ragdoll_world.h"
#include "bf3/sim/tree_parts.h"
#include "sim_world_support.h"
#include "test_support.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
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

	// SOURCE: notes R17-VG-hinge H2 to H4, R18-VG-treerem H1/H2 and their checkers: a ball socket at the box's lower
	// end, twist held to +-0.1 rad about the world's up, planes [0, 2 pi] keeping the +X side, 0.9 inertia clamp.
	TEST_CASE(
			"sim.tree_parts: R17-VG-hinge's joint holds a pushed box on its pivot with its twist held, the R18-VG-treerem "
			"H2 clamp on its inertia, and a released box falls free") {
		std::vector<StaticTriangle> ground;
		add_floor(ground, -200.0f, -200.0f, 200.0f, 200.0f, 0.0f);
		core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(ground);
		REQUIRE(shapes.ok());
		core::Result<std::unique_ptr<TreePartWorld>> made = TreePartWorld::create(*shapes);
		REQUIRE(made.ok());
		TreePartWorld &world = **made;
		// SOURCE: notes R15-VG-split SV1 and R18-VG-treerem H2 checker: the aspen falling box, h 2.4588, r 0.1,
		// inertia 206.85 / 10.67 / 206.85 kg m^2 and a 0.8876 m pivot distance.
		const float h = 2.4588f;
		TreePartSpec box;
		box.frame.trans = Vec3{ 0.0f, 1.0f + h, 0.0f };
		box.half_extents = Vec3{ 0.1f, h, 0.1f };
		box.mass = 400.0f;
		box.centre_of_mass = Vec3{ 0.0f, -0.7f * h, 0.0f };
		box.max_angular_velocity = 4.0f / h;
		box.linear_damping = 0.05f;
		box.angular_damping = 0.85f;
		box.simulated = true;
		REQUIRE(world.add(1, box).ok());
		const std::optional<core::Vec3> raw = world.inertia(1);
		REQUIRE(raw);
		// SOURCE: notes R15-VG-split S1f: box inertia mass / 12 x (h^2 + 16 r^2, 32 r^2, h^2 + 16 r^2).
		const float w2 = 16.0f * 0.1f * 0.1f;
		std::array<float, 3> raw_sorted{ raw->x, raw->y, raw->z };
		std::sort(raw_sorted.begin(), raw_sorted.end());
		CHECK(raw_sorted[0] == doctest::Approx(400.0f / 12.0f * 2.0f * w2).epsilon(1e-4));
		CHECK(raw_sorted[1] == doctest::Approx(400.0f / 12.0f * (h * h + w2)).epsilon(1e-4));
		CHECK(raw_sorted[2] == doctest::Approx(400.0f / 12.0f * (h * h + w2)).epsilon(1e-4));
		TreePartHinge hinge;
		hinge.pivot = Vec3{ 0.0f, 0.85f, 0.0f };
		hinge.twist_min = -0.1f;
		hinge.twist_max = 0.1f;
		hinge.cone_max = 3.14f;
		hinge.planes_min = 0.0f;
		hinge.planes_max = 6.2831855f;
		REQUIRE(world.hinge(1, hinge).ok());
		CHECK(!world.hinge(1, hinge).ok());
		CHECK(!world.hinge(9, hinge).ok());
		CHECK(world.hinged(1));
		// SOURCE: notes R18-VG-treerem H2 and its checker: the SV1 aspen pivot distance is 0.3 h + 0.15 s = 0.8876 m,
		// so the clamp is 1 / (0.9 x 400 x 0.8876) = 0.00313 kg m^2 on all three axes.
		const std::optional<core::Vec3> clamped = world.inertia(1);
		REQUIRE(clamped);
		const float pivot_distance = 0.3f * h + 0.15f;
		const float limit = 1.0f / (0.9f * 400.0f * pivot_distance);
		CHECK(pivot_distance == doctest::Approx(0.88764f).epsilon(2e-4));
		CHECK(limit == doctest::Approx(0.0031295f).epsilon(1e-3));
		CHECK(clamped->x == doctest::Approx(limit).epsilon(2e-3));
		CHECK(clamped->y == doctest::Approx(limit).epsilon(2e-3));
		CHECK(clamped->z == doctest::Approx(limit).epsilon(2e-3));
		world.push(1, Vec3{ 4000.0f, 0.0f, 0.0f }, Vec3{ 0.0f, 1.0f + h + h - 0.6f, 0.3f });
		const Vec3 local{ 0.0f, -h - 0.15f, 0.0f };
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

	// SOURCE: notes R18-VG-treerem H1 and HV1 with its checker: phi = asin(a . X) in [-pi/2, pi/2] with the MP
	// [0, 2 pi] limits allowing a . X >= 0 (+X side) and the boundary in the world Y-Z plane; -X is pushed back.
	TEST_CASE("sim.tree_parts: R18-VG-treerem H1's hinge planes hold the falling box on the +X side of the Y-Z plane") {
		std::vector<StaticTriangle> ground;
		add_floor(ground, -200.0f, -200.0f, 200.0f, 200.0f, 0.0f);
		core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(ground);
		REQUIRE(shapes.ok());
		TreePartSpec box;
		box.frame.trans = Vec3{ 0.0f, 4.0f, 0.0f };
		box.half_extents = Vec3{ 0.1f, 3.0f, 0.1f };
		box.mass = 400.0f;
		box.centre_of_mass = Vec3{ 0.0f, -0.7f * 3.0f, 0.0f };
		box.max_angular_velocity = 4.0f / 3.0f;
		box.linear_damping = 0.05f;
		box.angular_damping = 0.85f;
		box.simulated = true;
		TreePartHinge hinge;
		hinge.pivot = Vec3{ 0.0f, 0.85f, 0.0f };
		hinge.twist_min = -0.1f;
		hinge.twist_max = 0.1f;
		hinge.cone_max = 3.14f;
		hinge.planes_min = 0.0f;
		hinge.planes_max = 6.2831855f;
		const auto run = [&](int p_id, const Vec3 &p_push, int p_steps, float &r_min_x, float &r_max_x, float &r_max_z,
								 float &r_min_dot) {
			core::Result<std::unique_ptr<TreePartWorld>> made = TreePartWorld::create(*shapes);
			REQUIRE(made.ok());
			TreePartWorld &w = **made;
			REQUIRE(w.add(p_id, box).ok());
			REQUIRE(w.hinge(p_id, hinge).ok());
			w.push(p_id, p_push, Vec3{ 0.0f, 6.5f, 0.0f });
			r_min_x = 10.0f;
			r_max_x = -10.0f;
			r_max_z = -10.0f;
			r_min_dot = 10.0f;
			for (int k = 0; k < p_steps; ++k) {
				REQUIRE(w.step(1.0f / 60.0f).ok());
				const std::optional<TreePartPose> p = w.pose(p_id);
				REQUIRE(p);
				const core::Transform t = core::Transform::from_rotation_translation(p->rotation, p->position);
				r_min_x = std::min(r_min_x, t.up.x);
				r_max_x = std::max(r_max_x, t.up.x);
				r_max_z = std::max(r_max_z, t.up.z);
				const core::Vec3 cr = core::vec::cross(t.up, hinge.plane_axis);
				const float s2 = core::vec::dot(cr, cr);
				const float dot = core::vec::dot(t.up, hinge.plane_axis);
				r_min_dot = std::min(r_min_dot, s2 < core::gameplay::kTreeHingeAngleEps
								? 10.0f
								: core::gameplay::tree_hinge_angle(t.up, hinge.plane_axis, true).phi);
				CHECK((s2 < core::gameplay::kTreeHingeAngleEps || dot >= -0.03f));
			}
		};
		float min_x = 0.0f, max_x = 0.0f, max_z = 0.0f, min_phi = 0.0f;
		run(1, Vec3{ -2000.0f, 0.0f, 0.0f }, 180, min_x, max_x, max_z, min_phi);
		std::printf("sim.tree_parts: the -X push reached a . X %.4f, phi %.4f rad\n", double(max_x), double(min_phi));
		CHECK(min_x >= -0.03f);
		CHECK(min_phi >= -0.03f);
		run(2, Vec3{ 2000.0f, 0.0f, 0.0f }, 90, min_x, max_x, max_z, min_phi);
		std::printf("sim.tree_parts: the +X push reached a . X %.4f, phi %.4f rad\n", double(max_x), double(min_phi));
		CHECK(max_x > 0.3f);
		run(3, Vec3{ 0.0f, 0.0f, 2000.0f }, 90, min_x, max_x, max_z, min_phi);
		std::printf("sim.tree_parts: the +Z push reached a . X %.4f, a . Z %.4f\n", double(max_x), double(max_z));
		CHECK(max_z > 0.3f);
		CHECK(max_x < 0.05f);
		CHECK(min_x > -0.05f);
	}

	TEST_CASE("sim.tree_parts: a hinged part hanging at rest sleeps and reports settled, and a push wakes it") {
		std::vector<StaticTriangle> ground;
		add_floor(ground, -200.0f, -200.0f, 200.0f, 200.0f, -20.0f);
		core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(ground);
		REQUIRE(shapes.ok());
		core::Result<std::unique_ptr<TreePartWorld>> made = TreePartWorld::create(*shapes);
		REQUIRE(made.ok());
		TreePartWorld &world = **made;
		TreePartSpec box;
		box.frame.trans = Vec3{ 0.0f, 3.0f, 0.0f };
		box.half_extents = Vec3{ 0.1f, 2.0f, 0.1f };
		box.mass = 400.0f;
		box.centre_of_mass = Vec3{ 0.0f, -1.0f, 0.0f };
		box.max_angular_velocity = 2.0f;
		box.linear_damping = 0.05f;
		box.angular_damping = 0.85f;
		box.simulated = true;
		REQUIRE(world.add(1, box).ok());
		TreePartHinge hinge;
		hinge.pivot = Vec3{ 0.0f, 5.0f, 0.0f };
		hinge.twist_min = -0.1f;
		hinge.twist_max = 0.1f;
		hinge.cone_max = 3.14f;
		hinge.planes_min = 0.0f;
		hinge.planes_max = 6.2831855f;
		REQUIRE(world.hinge(1, hinge).ok());
		int settled_at = -1;
		float drift = 0.0f;
		for (int k = 0; k < 240; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
			const std::optional<TreePartPose> p = world.pose(1);
			REQUIRE(p);
			const core::Transform t = core::Transform::from_rotation_translation(p->rotation, p->position);
			drift = std::max(
					drift, core::vec::length(core::vec::sub(t.transform_point(Vec3{ 0.0f, 2.0f, 0.0f }), hinge.pivot)));
			if (p->settled && settled_at < 0) {
				settled_at = k;
			}
		}
		std::printf("sim.tree_parts: the resting hinged part settled at step %d, its pivot moved %.4f m\n", settled_at,
				double(drift));
		CHECK(settled_at >= 0);
		CHECK(world.pose(1)->settled);
		CHECK(drift < 0.01f);
		world.push(1, Vec3{ -4000.0f, 0.0f, 0.0f }, Vec3{ 0.0f, 2.0f, 0.0f });
		REQUIRE(world.step(1.0f / 60.0f).ok());
		CHECK(!world.pose(1)->settled);
		float tilt = 0.0f;
		for (int k = 0; k < 60; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
			const core::Transform t =
					core::Transform::from_rotation_translation(world.pose(1)->rotation, world.pose(1)->position);
			tilt = std::max(tilt, std::acos(std::clamp(t.up.y, -1.0f, 1.0f)) * 57.29578f);
		}
		CHECK(tilt > 5.0f);
	}

	// STAND-IN: Jolt's 15 mm/0.5 s sleep test never passes for a hinged box held at a limit at H2's clamped inertia; a
	// projected hinge turn under 0.1 rad and 3 rad/s for 30 steps deactivates it. Settle: a Havok hinge run on MP_007.
	TEST_CASE("sim.tree_parts: a hinged box held at a limit sleeps by the hinge rest window, keeps its broadphase box at "
			  "the sleeping pose and wakes on a push, a mover touch and a release") {
		std::vector<StaticTriangle> ground;
		add_floor(ground, -200.0f, -200.0f, 200.0f, 200.0f, 0.0f);
		core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(ground);
		REQUIRE(shapes.ok());
		core::Result<std::unique_ptr<TreePartWorld>> made = TreePartWorld::create(*shapes);
		REQUIRE(made.ok());
		TreePartWorld &world = **made;
		// SOURCE: notes R15-VG-split SV1 and R18-VG-treerem H2: the aspen falling box, h 2.4588, r 0.1, 400 kg,
		// centre of mass -0.7 h, pivot 0.15 below the box's lower end.
		const float h = 2.4588f;
		TreePartSpec box;
		box.half_extents = Vec3{ 0.1f, h, 0.1f };
		box.mass = 400.0f;
		box.centre_of_mass = Vec3{ 0.0f, -0.7f * h, 0.0f };
		box.max_angular_velocity = 4.0f / h;
		box.linear_damping = 0.05f;
		box.angular_damping = 0.85f;
		box.simulated = true;
		const auto make_hinge = [&](const TreePartSpec &p_box) {
			TreePartHinge hinge;
			hinge.pivot = p_box.frame.transform_point(Vec3{ 0.0f, -h - 0.15f, 0.0f });
			hinge.twist_min = -0.1f;
			hinge.twist_max = 0.1f;
			hinge.cone_max = 3.14f;
			hinge.planes_min = 0.0f;
			hinge.planes_max = 6.2831855f;
			return hinge;
		};
		TreePartSpec held = box;
		held.frame.trans = Vec3{ 50.0f, 1.0f + h, 0.0f };
		REQUIRE(world.add(1, held).ok());
		REQUIRE(world.hinge(1, make_hinge(held)).ok());
		TreePartSpec hanging = box;
		hanging.frame.trans = Vec3{ -50.0f, 1.0f + h, 0.0f };
		REQUIRE(world.add(2, hanging).ok());
		REQUIRE(world.hinge(2, make_hinge(hanging)).ok());
		world.push(1, Vec3{ -2000.0f, 0.0f, 0.0f }, held.frame.transform_point(Vec3{ 0.0f, 0.8f * h, 0.0f }));
		const std::array<float, 4> start = world.pose(1)->rotation;
		int settled_at = -1;
		int hanging_settled_at = -1;
		float turn_from_start = 0.0f;
		float up_x = 0.0f;
		for (int k = 0; k < 120; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
			const std::optional<TreePartPose> p = world.pose(1);
			REQUIRE(p);
			const core::Transform t = core::Transform::from_rotation_translation(p->rotation, p->position);
			up_x = std::min(up_x, t.up.x);
			const float dot = std::fabs(p->rotation[0] * start[0] + p->rotation[1] * start[1] +
					p->rotation[2] * start[2] + p->rotation[3] * start[3]);
			turn_from_start = std::max(turn_from_start, 2.0f * std::acos(std::clamp(dot, 0.0f, 1.0f)));
			if (p->settled && settled_at < 0) {
				settled_at = k;
			}
			if (world.pose(2)->settled && hanging_settled_at < 0) {
				hanging_settled_at = k;
			}
		}
		std::printf("sim.tree_parts: the limit-held hinged box slept at step %d, max turn %.4f rad, min up.x %.4f; the "
					"hanging one at step %d\n",
				settled_at, double(turn_from_start), double(up_x), hanging_settled_at);
		CHECK(settled_at >= 0);
		CHECK(settled_at <= 40);
		CHECK(hanging_settled_at >= 0);
		CHECK(world.pose(1)->settled);
		CHECK(turn_from_start < 0.02f);
		CHECK(up_x >= -0.03f);
		const TreePartPose before_release = *world.pose(2);
		world.release(2);
		REQUIRE(world.step(1.0f / 60.0f).ok());
		CHECK(!world.pose(2)->settled);
		for (int k = 0; k < 30; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
		}
		const std::optional<TreePartPose> fallen = world.pose(2);
		REQUIRE(fallen);
		std::printf("sim.tree_parts: the released hinged box fell %.2f m\n",
				double(before_release.position.y - fallen->position.y));
		CHECK(before_release.position.y - fallen->position.y > 0.5f);
		world.push(1, Vec3{ 4000.0f, 0.0f, 0.0f }, held.frame.transform_point(Vec3{ 0.0f, 0.8f * h, 0.0f }));
		REQUIRE(world.step(1.0f / 60.0f).ok());
		CHECK(!world.pose(1)->settled);
		float tilt = 0.0f;
		for (int k = 0; k < 90; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
			const std::optional<TreePartPose> p = world.pose(1);
			const core::Transform t = core::Transform::from_rotation_translation(p->rotation, p->position);
			tilt = std::max(tilt, std::acos(std::clamp(t.up.y, -1.0f, 1.0f)) * 57.29578f);
		}
		CHECK(tilt > 10.0f);
		for (int k = 0; k < 900 && !world.pose(1)->settled; ++k) {
			REQUIRE(world.step(1.0f / 60.0f).ok());
		}
		const std::optional<TreePartPose> rest = world.pose(1);
		REQUIRE(rest);
		REQUIRE(rest->settled);
		const core::Transform rest_frame = core::Transform::from_rotation_translation(rest->rotation, rest->position);
		const std::shared_ptr<const VehicleModel> jeep = box_model(1.0f, 1.5f, 2.5f);
		TreePartMover mover;
		mover.origin = rest_frame.transform_point(Vec3{ 0.2f, 0.2f, 0.0f });
		mover.linear_velocity = Vec3{ 0.0f, 0.0f, 2.0f };
		mover.mass = 2000.0f;
		bool touched = false;
		for (int k = 0; k < 30 && !touched; ++k) {
			REQUIRE(world.set_mover(3, jeep, mover).ok());
			REQUIRE(world.step(1.0f / 60.0f).ok());
			for (const TreePartContact &c : world.contacts()) {
				touched = touched || c.part == 1;
			}
		}
		CHECK(touched);
		CHECK(!world.pose(1)->settled);
		world.remove_mover(3);
	}

	TEST_CASE("sim.tree_parts: a push or drop wake on an active hinged part starts a fresh full rest window") {
		std::vector<StaticTriangle> ground;
		add_floor(ground, -200.0f, -200.0f, 200.0f, 200.0f, 0.0f);
		core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(ground);
		REQUIRE(shapes.ok());
		// SOURCE: notes R15-VG-split SV1 and R18-VG-treerem H2: the aspen falling box, h 2.4588, r 0.1, 400 kg,
		// centre of mass -0.7 h, pivot 0.15 below the box's lower end.
		const float h = 2.4588f;
		TreePartSpec box;
		box.frame.trans = Vec3{ 50.0f, 1.0f + h, 0.0f };
		box.half_extents = Vec3{ 0.1f, h, 0.1f };
		box.mass = 400.0f;
		box.centre_of_mass = Vec3{ 0.0f, -0.7f * h, 0.0f };
		box.max_angular_velocity = 4.0f / h;
		box.linear_damping = 0.05f;
		box.angular_damping = 0.85f;
		box.simulated = true;
		const auto make_held_world = [&](std::unique_ptr<TreePartWorld> &r_world,
												 const std::shared_ptr<StaticDrops> &p_drops) {
			core::Result<std::unique_ptr<TreePartWorld>> made = TreePartWorld::create(*shapes);
			REQUIRE(made.ok());
			r_world = std::move(*made);
			if (p_drops != nullptr) {
				r_world->set_drops(p_drops);
			}
			REQUIRE(r_world->add(1, box).ok());
			TreePartHinge hinge;
			hinge.pivot = box.frame.transform_point(Vec3{ 0.0f, -h - 0.15f, 0.0f });
			hinge.twist_min = -0.1f;
			hinge.twist_max = 0.1f;
			hinge.cone_max = 3.14f;
			hinge.planes_min = 0.0f;
			hinge.planes_max = 6.2831855f;
			REQUIRE(r_world->hinge(1, hinge).ok());
			r_world->push(1, Vec3{ -2000.0f, 0.0f, 0.0f },
					box.frame.transform_point(Vec3{ 0.0f, 0.8f * h, 0.0f }));
			for (int k = 0; k < 28; ++k) {
				REQUIRE(r_world->step(1.0f / 60.0f).ok());
			}
			REQUIRE(!r_world->pose(1)->settled);
		};
		const auto quat_turn = [](const std::array<float, 4> &a, const std::array<float, 4> &b) {
			const float dot = std::fabs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
			return 2.0f * std::acos(std::clamp(dot, 0.0f, 1.0f));
		};
		std::unique_ptr<TreePartWorld> pushed;
		make_held_world(pushed, nullptr);
		const std::array<float, 4> before = pushed->pose(1)->rotation;
		pushed->push(1, Vec3{ 0.0f, 0.0f, 50.0f }, box.frame.transform_point(Vec3{ 0.0f, 0.8f * h, 0.0f }));
		int push_slept = -1;
		float turn_at_sleep = 0.0f;
		float max_turn = 0.0f;
		for (int k = 0; k < 600 && push_slept < 0; ++k) {
			REQUIRE(pushed->step(1.0f / 60.0f).ok());
			const std::optional<TreePartPose> p = pushed->pose(1);
			REQUIRE(p);
			const float turn = quat_turn(before, p->rotation);
			max_turn = std::max(max_turn, turn);
			if (p->settled) {
				push_slept = k;
				turn_at_sleep = turn;
			}
		}
		std::printf("sim.tree_parts: the active hinge pushed at step 28 slept %d steps after the push, turned %.4f "
					"rad by then and %.4f rad in all\n",
				push_slept, double(turn_at_sleep), double(max_turn));
		CHECK(push_slept >= 29);
		CHECK(turn_at_sleep > 0.1f);
		CHECK(max_turn > 0.1f);
		std::unique_ptr<TreePartWorld> woken;
		auto drops = std::make_shared<StaticDrops>();
		make_held_world(woken, drops);
		drops->drop(77);
		int drop_slept = -1;
		for (int k = 0; k < 120 && drop_slept < 0; ++k) {
			REQUIRE(woken->step(1.0f / 60.0f).ok());
			if (woken->pose(1)->settled) {
				drop_slept = k;
			}
		}
		std::printf("sim.tree_parts: the active hinge woken by a drop at step 28 slept %d steps after it\n", drop_slept);
		CHECK(drop_slept >= 29);
	}
}
