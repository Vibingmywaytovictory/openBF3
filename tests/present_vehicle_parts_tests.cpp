#include <doctest/doctest.h>

#include "bf3/core/gameplay/vehicle_damage_visuals.h"
#include "bf3/core/gameplay/vehicle_parts.h"
#include "bf3/present/vehicle_parts.h"

#include <array>
#include <cmath>
#include <vector>

using namespace bf3;

namespace {

core::gameplay::VehicleFakePhysicsDef spring_def() {
	core::gameplay::VehicleFakePhysicsDef d;
	d.spring = true;
	d.direction = { 0.0f, 1.0f, 0.0f };
	d.length = 2.0f;
	d.acceleration = 200.0f;
	d.progressive_exponent = 0.0f;
	d.damping = 0.05f;
	d.gravity_modifier = 1.0f;
	d.start_dampening = 0.1f;
	d.end_dampening = 0.1f;
	d.min_speed = 0.0f;
	d.max_speed = 10.0f;
	d.mass = 1.0f;
	return d;
}

core::gameplay::VehicleFakePhysicsDef hinge_def() {
	core::gameplay::VehicleFakePhysicsDef d;
	d.spring = false;
	d.rotation_axis = { 1.0f, 0.0f, 0.0f };
	d.extension_axis = { 0.0f, 0.0f, 1.0f };
	d.pivot = {};
	d.min_angle = -90.0f;
	d.max_angle = 90.0f;
	d.angular_dampening = 0.1f;
	d.pullback_acceleration = 50.0f;
	d.progressive_exponent = 0.0f;
	d.gravity_modifier = 0.0f;
	d.inertia_modifier = 1.0f;
	d.max_speed = 10.0f;
	return d;
}

void check_near(float p_a, float p_b, float p_eps = 1e-4f) {
	CHECK(p_a == doctest::Approx(p_b).epsilon(double(p_eps)));
}

void check_vec(const core::Vec3 &p_a, const core::Vec3 &p_b, float p_eps = 1e-4f) {
	for (size_t k = 0; k < 3; ++k) {
		CHECK(p_a[k] == doctest::Approx(p_b[k]).epsilon(double(p_eps)));
	}
}

}

TEST_SUITE("present-vehicle-parts-unit") {
	TEST_CASE("FakeSpring TV2: gravity on a vertical spring and a displaced horizontal spring match the note arithmetic") {
		const core::gameplay::VehicleFakePhysicsDef d = spring_def();
		present::FakePhysicsState state;
		const present::FakePhysicsOutput out =
				present::fake_spring_step(d, state, core::Transform::identity(), 1.0f / 30.0f);
		check_near(state.v, -0.3109666f);
		check_near(state.x, -0.0106384f);
		check_vec(out.matrix.trans, { 0.0f, -0.0106384f, 0.0f });
		CHECK(out.matrix.right == core::Vec3{ 1, 0, 0 });
		CHECK(out.matrix.up == core::Vec3{ 0, 1, 0 });
		CHECK(out.matrix.forward == core::Vec3{ 0, 0, 1 });

		core::gameplay::VehicleFakePhysicsDef h = spring_def();
		h.direction = { 0.0f, 0.0f, 1.0f };
		h.gravity_modifier = 0.0f;
		present::FakePhysicsState s2;
		s2.x = 0.1f;
		const present::FakePhysicsOutput o2 =
				present::fake_spring_step(h, s2, core::Transform::identity(), 1.0f / 30.0f);
		check_near(s2.v, -0.316667f);
		check_near(s2.x, 0.089167f);
		check_vec(o2.matrix.trans, { 0.0f, 0.0f, 0.089167f });
	}

	TEST_CASE("FakeSpring: progressive base, deadband, length limits with dampening, max-speed clamp and settle cap") {
		core::gameplay::VehicleFakePhysicsDef d = spring_def();
		d.direction = { 0.0f, 0.0f, 1.0f };
		d.gravity_modifier = 0.0f;
		d.progressive_exponent = 3.0f;
		present::FakePhysicsState state;
		state.x = 1.0f;
		const float p = std::pow(3.0f, 1.0f / 2.0f);
		const float dv = (1.0f / 30.0f) * (-p * (1.0f / 2.0f) * 200.0f);
		const float v_new = (1.0f - 0.05f) * dv;
		present::fake_spring_step(d, state, core::Transform::identity(), 1.0f / 30.0f);
		check_near(state.v, v_new, 1e-4f);
		check_near(state.x, 1.0f + 0.5f * (1.0f / 30.0f) * v_new + 0.5f * (1.0f / 30.0f) * dv, 1e-4f);

		d.progressive_exponent = 0.0f;
		d.acceleration = 0.0f;
		present::FakePhysicsState at_end;
		at_end.started = true;
		at_end.x = 2.0f;
		at_end.previous_x = 2.0f;
		at_end.v = 1.0f;
		present::fake_spring_step(d, at_end, core::Transform::identity(), 1.0f / 30.0f);
		CHECK(at_end.x == doctest::Approx(2.0f));
		CHECK(at_end.v < 0.0f);

		core::gameplay::VehicleFakePhysicsDef clamp = spring_def();
		clamp.direction = { 0.0f, 0.0f, 1.0f };
		clamp.gravity_modifier = 0.0f;
		clamp.acceleration = 0.0f;
		clamp.damping = 0.0f;
		clamp.max_speed = 0.1f;
		present::FakePhysicsState fast;
		fast.started = true;
		fast.x = 0.0f;
		fast.previous_x = 0.0f;
		fast.v = 100.0f;
		present::fake_spring_step(clamp, fast, core::Transform::identity(), 1.0f / 30.0f);
		CHECK(fast.x == doctest::Approx(0.1f / 30.0f));

		core::gameplay::VehicleFakePhysicsDef quiet_def = spring_def();
		quiet_def.gravity_modifier = 0.0f;
		quiet_def.acceleration = 0.0f;
		present::FakePhysicsState quiet;
		present::FakePhysicsOutput last;
		for (int i = 0; i < 30; ++i) {
			last = present::fake_spring_step(quiet_def, quiet, core::Transform::identity(), 1.0f / 30.0f);
		}
		CHECK(last.settled);
		CHECK(quiet.x == doctest::Approx(0.0f));
	}

	TEST_CASE("FakeHinge TV3: pullback acceleration and damping reproduce the note angles and pivot rotation") {
		core::gameplay::VehicleFakePhysicsDef d = hinge_def();
		present::FakePhysicsState state;
		state.angle = 0.2f;
		const present::FakePhysicsOutput out =
				present::fake_hinge_step(d, state, core::Transform::identity(), 1.0f / 30.0f);
		check_near(state.angular_velocity, -0.3f);
		check_near(state.angle, 0.1894444f);
		const float c = std::cos(0.1894444f), s = std::sin(0.1894444f);
		check_vec(out.matrix.up, { 0.0f, c, s }, 1e-4f);
		check_vec(out.matrix.forward, { 0.0f, -s, c }, 1e-4f);
		check_vec(out.matrix.trans, { 0.0f, 0.0f, 0.0f });

		present::FakePhysicsState pivot_state;
		pivot_state.angle = 0.2f;
		d.pivot = { 0.0f, 0.0f, 0.5f };
		const present::FakePhysicsOutput po =
				present::fake_hinge_step(d, pivot_state, core::Transform::identity(), 1.0f / 30.0f);
		const core::Vec3 p = po.matrix.transform_point({ 0.0f, 0.0f, 0.5f });
		check_vec(p, { 0.0f, 0.0f, 0.5f }, 1e-4f);

		core::gameplay::VehicleFakePhysicsDef limit = hinge_def();
		limit.min_angle = -10.0f;
		limit.max_angle = 10.0f;
		limit.max_speed = 0.0f;
		limit.angular_dampening = 0.0f;
		limit.pullback_acceleration = 0.0f;
		present::FakePhysicsState l;
		l.started = true;
		l.angle = 0.174f;
		l.v = 5.0f;
		present::fake_hinge_step(limit, l, core::Transform::identity(), 1.0f / 30.0f);
		CHECK(l.angle <= 10.0f * core::kDegToRadF + 1e-6f);
	}

	TEST_CASE("FakeSpring: parent acceleration enters the step and child output composes into the own output") {
		core::gameplay::VehicleFakePhysicsDef d = spring_def();
		d.direction = { 1.0f, 0.0f, 0.0f };
		d.gravity_modifier = 0.0f;
		present::FakePhysicsState state;
		present::fake_spring_step(d, state, core::Transform::from_translation({ 0, 0, 0 }), 1.0f / 60.0f);
		present::fake_spring_step(d, state, core::Transform::from_translation({ 0.02f, 0, 0 }), 1.0f / 60.0f);
		check_near(state.parent_delta_velocity[0], 1.2f, 1.0f);

		core::gameplay::VehicleFakePhysicsDef parent = spring_def();
		parent.direction = { 0.0f, 0.0f, 1.0f };
		parent.gravity_modifier = 0.0f;
		parent.acceleration = 0.0f;
		parent.damping = 0.0f;
		parent.min_speed = 0.0f;
		parent.max_speed = 0.0f;
		core::gameplay::VehicleFakePhysicsDef child = spring_def();
		child.direction = { 0.0f, 1.0f, 0.0f };
		child.gravity_modifier = 1.0f;
		child.acceleration = 0.0f;
		parent.children.push_back(child);
		present::FakePhysicsState cs;
		const present::FakePhysicsOutput o =
				present::fake_physics_step(parent, cs, core::Transform::identity(), 1.0f / 30.0f);
		check_near(o.matrix.trans[1], -0.0106384f);
		check_near(o.matrix.trans[2], 0.0f);
	}

	TEST_CASE("track scroll TV4: M1A2 -0.475 and T90 +0.11 averages wrap strictly at 0/1") {
		present::TrackScrollState m1a2;
		m1a2.phase = 0.2f;
		const float spins[3] = { 10.0f, 10.0f, 10.0f };
		const float average = present::track_normal_average(spins);
		CHECK(average == doctest::Approx(10.0f));
		present::track_scroll_step(m1a2, -0.475f, average, 1.0f / 30.0f);
		check_near(m1a2.phase, 0.041667f);
		present::track_scroll_step(m1a2, -0.475f, average, 1.0f / 30.0f);
		CHECK(m1a2.phase == 1.0f);
		present::track_scroll_step(m1a2, -0.475f, average, 1.0f / 30.0f);
		check_near(m1a2.phase, 0.841667f);

		present::TrackScrollState t90;
		t90.phase = 0.98f;
		present::track_scroll_step(t90, 0.11f, 10.0f, 1.0f / 30.0f);
		CHECK(t90.phase == 0.0f);
		present::TrackScrollState t90b;
		t90b.phase = 0.99f;
		present::track_scroll_step(t90b, 0.11f, 10.0f, 1.0f / 30.0f);
		CHECK(t90b.phase == 0.0f);
		present::TrackScrollState t90c;
		t90c.phase = 0.30f;
		present::track_scroll_step(t90c, 0.11f, 10.0f, 1.0f / 30.0f);
		check_near(t90c.phase, 0.336667f);
		CHECK(present::track_normal_average(std::span<const float>()) == 0.0f);
		CHECK(present::track_normal_average(std::array<float, 1>{ 7.0f }) == doctest::Approx(7.0f));
	}

	TEST_CASE("follow wheels: nearest two normal wheels by local Z key interpolate local Y only when Z keys differ") {
		const std::array<present::FollowWheelSample, 3> normals{ { { 2.0f, 0.3f }, { -0.35f, 0.5f }, { 1.0f, 0.4f } } };
		const std::optional<float> y = present::follow_wheel_y(normals, 1.1f, 9.0f);
		REQUIRE(y.has_value());
		const float ratio = (1.1f - 1.0f) / (2.0f - 1.0f);
		check_near(*y, 0.4f + (0.3f - 0.4f) * ratio);
		const std::optional<float> y2 = present::follow_wheel_y(normals, -0.5f, 0.0f);
		REQUIRE(y2.has_value());
		const float r2 = (-0.5f - (-0.35f)) / (1.0f - (-0.35f));
		check_near(*y2, 0.5f + (0.4f - 0.5f) * r2);
		const std::array<present::FollowWheelSample, 2> same{ { { 1.0f, 0.2f }, { 1.0f, 0.4f } } };
		CHECK(!present::follow_wheel_y(same, 1.0f, 0.0f).has_value());
		CHECK(!present::follow_wheel_y(std::span<const present::FollowWheelSample>(), 0.0f, 0.0f).has_value());
	}

	TEST_CASE("track rig: normal wheels spin at average*dt*0.5, follow wheels interpolate Y, static stay at rest") {
		core::gameplay::VehicleSkeletonDef sk;
		sk.bone_names = { "track_skeleton", "wheel2", "wheel3", "wheel4", "wheel5", "wheel6", "wheel7", "wheel8" };
		sk.parents = { -1, 0, 0, 0, 0, 0, 0, 0 };
		const float zs[8] = { 0.0f, 2.0f, 1.0f, 0.0f, -1.0f, -2.0f, -3.0f, -4.0f };
		for (size_t i = 0; i < 8; ++i) {
			core::Transform t;
			t.trans = { 0.0f, 0.286f, zs[i] };
			sk.local_pose.push_back(t);
		}
		core::gameplay::VehicleSkinnedMeshDef mesh;
		mesh.track = true;
		mesh.scroll_factor = -0.475f;
		const char *bones[7] = { "wheel2", "wheel5", "wheel8", "wheel3", "wheel4", "wheel6", "wheel7" };
		const core::gameplay::VehicleWheelPhysics types[7] = { core::gameplay::VehicleWheelPhysics::Normal,
			core::gameplay::VehicleWheelPhysics::Normal, core::gameplay::VehicleWheelPhysics::Normal,
			core::gameplay::VehicleWheelPhysics::Follow, core::gameplay::VehicleWheelPhysics::Follow,
			core::gameplay::VehicleWheelPhysics::Follow, core::gameplay::VehicleWheelPhysics::Follow };
		for (size_t i = 0; i < 7; ++i) {
			core::gameplay::VehicleTrackWheelDef w;
			w.physics = types[i];
			w.bone_name = bones[i];
			w.transform = sk.local_pose[sk.find(bones[i])];
			w.sim_wheel = types[i] == core::gameplay::VehicleWheelPhysics::Normal ? int32_t(i) : -1;
			mesh.track_wheels.push_back(w);
		}
		core::gameplay::VehicleTrackWheelDef parked;
		parked.physics = core::gameplay::VehicleWheelPhysics::Static;
		mesh.track_wheels.push_back(parked);
		present::VehicleTrackRig rig(sk, mesh);
		CHECK(rig.normal_count() == 3);
		const float spins[3] = { 10.0f, 10.0f, 10.0f };
		const float susp[3] = { 0.2f, 0.3f, 0.4f };
		rig.step(spins, susp, 1.0f / 30.0f);
		check_near(rig.scroll().average, 10.0f);
		CHECK(rig.scroll().phase == 1.0f);
		const float angle = 10.0f * (1.0f / 30.0f) * 0.5f;
		check_near(rig.normal_wheel_angle(0), angle);
		CHECK(rig.normal_wheel_angle(3) == 0.0f);
		const int32_t w2 = sk.find("wheel2");
		check_near(rig.local_pose()[size_t(w2)].up[2], std::sin(angle), 1e-4f);
		const int32_t w3 = sk.find("wheel3");
		check_near(rig.local_pose()[size_t(w3)].trans[1], 0.286f);
		const int32_t w7 = sk.find("wheel7");
		check_near(rig.local_pose()[size_t(w7)].trans[2], sk.local_pose[size_t(w7)].trans[2]);

		const float susp2[3] = { 0.2f, 0.3f, 0.5f };
		rig.step(spins, susp2, 1.0f / 30.0f);
		check_near(rig.local_pose()[size_t(sk.find("wheel8"))].trans[1], 0.386f);
		check_near(rig.local_pose()[size_t(w3)].trans[1], 0.286f);
		check_near(rig.local_pose()[size_t(sk.find("wheel6"))].trans[1], 0.286f + 0.1f / 3.0f);
		check_near(rig.local_pose()[size_t(w7)].trans[1], 0.386f - 0.1f / 3.0f);
		CHECK(rig.local_pose()[size_t(sk.find("wheel7"))].trans[2] ==
				doctest::Approx(sk.local_pose[size_t(w7)].trans[2]));
		check_near(rig.normal_wheel_angle(0), 2.0f * angle);
	}

	TEST_CASE("bone rig TV1: two perpendicular springs on one bone compose Z_out * X_out; unsettled until settled") {
		core::gameplay::VehicleSkeletonDef sk;
		sk.bone_names = { "root", "bone_a" };
		sk.parents = { -1, 0 };
		sk.local_pose = { core::Transform::identity(), core::Transform::from_translation({ 1.0f, 2.0f, 3.0f }) };
		core::gameplay::VehicleFakePhysicsDef x = spring_def();
		x.direction = { 1.0f, 0.0f, 0.0f };
		x.gravity_modifier = 0.0f;
		x.acceleration = 0.0f;
		x.damping = 0.0f;
		x.max_speed = 0.0f;
		x.min_speed = 0.0f;
		core::gameplay::VehicleFakePhysicsDef z = x;
		z.direction = { 0.0f, 0.0f, 1.0f };
		std::vector<core::gameplay::VehicleBoneFakePhysicsDef> binds(2);
		binds[0].bone_id = 1;
		binds[0].bone_name = "bone_a";
		binds[0].physics = x;
		binds[1].bone_id = 1;
		binds[1].bone_name = "bone_a";
		binds[1].physics = z;
		present::VehicleBoneRig rig(sk, binds);
		REQUIRE(rig.bindings().size() == 2);
		rig.bindings()[0].state.x = 0.5f;
		rig.bindings()[0].state.previous_x = 0.5f;
		rig.bindings()[0].state.last_parent_translation = { 1.0f, 2.0f, 3.0f };
		rig.bindings()[1].state.x = -0.25f;
		rig.bindings()[1].state.previous_x = -0.25f;
		rig.bindings()[1].state.last_parent_translation = { 1.0f, 2.0f, 3.0f };
		rig.step(core::Transform::identity(), 1.0f / 30.0f);
		CHECK(rig.any_unsettled());
		check_vec(rig.targets()[1].trans, { 0.5f, 0.0f, -0.25f });
		check_vec(rig.model()[1].trans, { 1.5f, 2.0f, 2.75f });
		check_vec(rig.local(1).trans, { 1.5f, 2.0f, 2.75f });

		core::gameplay::VehicleSkeletonDef flat;
		flat.bone_names = { "root" };
		flat.parents = { -1 };
		flat.local_pose = { core::Transform::identity() };
		present::VehicleBoneRig settled(flat, std::span<const core::gameplay::VehicleBoneFakePhysicsDef>());
		CHECK(!settled.any_unsettled());
		core::gameplay::VehicleFakePhysicsDef still = x;
		still.direction = { 0, 1, 0 };
		std::vector<core::gameplay::VehicleBoneFakePhysicsDef> one(1);
		one[0].bone_id = 0;
		one[0].physics = still;
		present::VehicleBoneRig settling(flat, one);
		for (int i = 0; i < 30; ++i) {
			settling.step(core::Transform::identity(), 1.0f / 30.0f);
		}
		CHECK(!settling.any_unsettled());
	}

	TEST_CASE("bone rig: mesh world transform moves skeleton parent; blend weight and time interpolate cache") {
		core::gameplay::VehicleSkeletonDef sk;
		sk.bone_names = { "root", "tip" };
		sk.parents = { -1, 0 };
		sk.local_pose = { core::Transform::identity(), core::Transform::from_translation({ 0.0f, 1.0f, 0.0f }) };
		present::VehicleBoneRig rig(sk, std::span<const core::gameplay::VehicleBoneFakePhysicsDef>());
		rig.step(core::Transform::from_translation({ 0.0f, 0.0f, 0.0f }), 0.0f);
		rig.step(core::Transform::from_translation({ 2.0f, 0.0f, 0.0f }), 0.0f, 0.0f, 0.0f, 0.5f, 1.0f);
		const float alpha = (1.0f - 0.5f) / (1.0f + 1.0f - 0.5f);
		check_near(rig.model()[1].trans[0], 2.0f * alpha, 1e-4f);
		CHECK(rig.model()[1].trans[1] == doctest::Approx(1.0f));
		check_near(rig.component_model()[1].trans[0], 2.0f * alpha - 2.0f, 1e-4f);
	}

	TEST_CASE("banger extrapolator: linear velocity position, bounds clamp restores incoming and zeroes velocity, "
			  "relative-quaternion orientation correction") {
		present::BangerExtrapolator ex;
		ex.set_incoming({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 1.0f }, { 10.0f, 0.0f, 0.0f });
		present::BangerExtrapolationPose p = ex.step(0.5f, 0.1f, { -100.0f, -100.0f, -100.0f }, { 100.0f, 100.0f, 100.0f });
		check_vec(p.position, { 5.0f, 0.0f, 0.0f });
		CHECK(p.rotation[3] == doctest::Approx(1.0f));

		present::BangerExtrapolator clamped;
		clamped.set_incoming({ 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 1.0f }, { 100.0f, 0.0f, 0.0f });
		present::BangerExtrapolationPose c = clamped.step(0.5f, 0.1f, { -10.0f, -10.0f, -10.0f }, { 10.0f, 10.0f, 10.0f });
		check_vec(c.position, { 1.0f, 0.0f, 0.0f });
		check_vec(clamped.linear_velocity(), { 0.0f, 0.0f, 0.0f });

		present::BangerExtrapolator turning;
		const float half = std::sin(0.25f), cw = std::cos(0.25f);
		turning.set_incoming({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f });
		turning.set_incoming({ 0.0f, 0.0f, 0.0f }, { 0.0f, half, 0.0f, cw }, { 0.0f, 0.0f, 0.0f });
		const present::BangerExtrapolationPose t = turning.step(0.1f, 0.2f, { -100.0f, -100.0f, -100.0f }, { 100.0f, 100.0f, 100.0f });
		const float qlen = std::sqrt(t.rotation[0] * t.rotation[0] + t.rotation[1] * t.rotation[1] +
				t.rotation[2] * t.rotation[2] + t.rotation[3] * t.rotation[3]);
		CHECK(qlen == doctest::Approx(1.0f));
		CHECK(t.rotation[1] > 0.0f);
		CHECK(t.rotation[1] < half);
		const present::BangerExtrapolationPose t2 = turning.step(10.0f, 0.2f, { -100.0f, -100.0f, -100.0f }, { 100.0f, 100.0f, 100.0f });
		check_near(t2.rotation[1], half, 1e-4f);
		check_near(t2.rotation[3], cw, 1e-4f);
	}

	TEST_CASE("wreck lifetime override and part break roll") {
		core::gameplay::VehicleWreckDef w;
		w.time_to_live = 60.0f;
		CHECK(core::gameplay::effective_wreck_lifetime(w, 0.0f) == doctest::Approx(60.0f));
		CHECK(core::gameplay::effective_wreck_lifetime(w, 25.0f) == doctest::Approx(25.0f));
		CHECK(core::gameplay::effective_wreck_lifetime(w, 60.0f) == doctest::Approx(60.0f));
		CHECK(core::gameplay::wreck_part_breaks(true, 0));
		CHECK(!core::gameplay::wreck_part_breaks(false, 70));
		CHECK(core::gameplay::wreck_part_breaks(false, 71));
	}
}
