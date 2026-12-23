#include <doctest/doctest.h>

#include "bf3/core/ebx.h"
#include "bf3/core/gameplay/unlock_rules.h"
#include "bf3/core/gameplay/vehicle_def.h"
#include "bf3/core/gameplay/vehicle_parts.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/level/vehicle_spawns.h"
#include "bf3/host/level_load.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/render/look_shader.h"
#include "bf3/render/vehicle_meshes.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace bf3;

namespace {

std::shared_ptr<const core::Install> open_install(core::InstallReader &r_reader, const core::InstallSnapshot &r_before) {
	(void)r_before;
	core::Result<std::shared_ptr<core::Install>> install = core::Install::open(r_reader);
	REQUIRE(install.ok());
	return *install;
}

core::gameplay::VehicleDef read_def(const host::LevelDatabase &p_db, std::string_view p_blueprint) {
	core::Result<core::gameplay::UnlockGrants> grants =
			core::gameplay::read_unlock_grants(p_db.level->db(), core::gameplay::ServerUnlockSettings{
					core::gameplay::UnlockMode::All, {}, false, true, false, {} });
	REQUIRE(grants.ok());
	core::Result<core::gameplay::VehicleDef> def =
			core::gameplay::read_vehicle_def(p_db.level->db(), p_blueprint, nullptr, &*grants);
	if (!def) {
		std::printf("vehicle parts: read %s failed: %s\n", std::string(p_blueprint).c_str(), def.error().message.c_str());
		REQUIRE_MESSAGE(def.ok(), def.error().message);
		return core::gameplay::VehicleDef{};
	}
	return *def;
}

const core::gameplay::VehicleSkinnedMeshDef *find_mesh(const core::gameplay::VehicleDef &p_def, std::string_view p_mesh) {
	for (const core::gameplay::VehicleSkinnedMeshDef &m : p_def.skinned_meshes) {
		if (m.mesh == p_mesh) {
			return &m;
		}
	}
	return nullptr;
}

}

TEST_SUITE("render-vehicle-parts") {
	TEST_CASE("vehicle parts M1A2: antenna and track skinned components, skeleton LocalPose, fake springs, track wheels") {
		core::InstallReader reader;
		if (!reader.locate({})) {
			test::skip_install_case(reader.describe().c_str());
			return;
		}
		const core::InstallSnapshot before = reader.snapshot();
		const std::shared_ptr<const core::Install> install = open_install(reader, before);
		core::Result<host::LevelDatabase> db = host::open_level_database(install, "MP_007", "ConquestSmall0", 0, nullptr);
		REQUIRE_MESSAGE(db.ok(), (db.ok() ? "" : db.error().message));
		const core::gameplay::VehicleDef m1 = read_def(*db, "vehicles/m1a2/m1abrams");
		core::Result<std::shared_ptr<const host::LevelVehicles>> level = host::load_level_vehicles(*db, sim::VehicleTuning{});
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? "" : level.error().message));
		const host::LevelVehicleKind *m1kind = nullptr;
		for (const host::LevelVehicleKind &k : (*level)->kinds) {
			if (k.blueprint == "vehicles/m1a2/m1abrams") {
				m1kind = &k;
			}
		}
		REQUIRE(m1kind != nullptr);
		REQUIRE(m1kind->model != nullptr);
		CHECK(m1kind->model->wheel_count == 6);
		std::printf("vehicle parts: M1A2 %zu skinned meshes\n", m1.skinned_meshes.size());
		REQUIRE(m1.skinned_meshes.size() == 3);
		const core::gameplay::VehicleSkinnedMeshDef *antenna =
				find_mesh(m1, "vehicles/m1a2/kitunlocks/m1a2_kitantennas_mesh");
		REQUIRE(antenna != nullptr);
		CHECK(antenna->skeleton == "vehicles/m1a2/kitunlocks/m1a2_kitantennas_skeleton");
		CHECK(std::fabs(antenna->transform.trans[0] - (-0.008127003f)) < 1e-5f);
		CHECK(std::fabs(antenna->transform.trans[1] - (-1.5655602f)) < 1e-4f);
		CHECK(std::fabs(antenna->transform.trans[2] - (-0.09090065f)) < 1e-4f);

		CHECK(antenna->bone_fake_physics.size() == 4);

		core::gameplay::WorkBudget budget;
		const core::gameplay::VehicleSkeletonDef sk =
				core::gameplay::read_vehicle_skeleton(db->level->db(), antenna->skeleton, budget);
		REQUIRE(sk.bone_names.size() == 4);
		CHECK(sk.bone_names[0] == "Kit_Antennas_skeleton");
		CHECK(sk.bone_names[1] == "RootAntennas_joint");
		CHECK(sk.bone_names[2] == "AntennaTurretL_joint");
		CHECK(sk.bone_names[3] == "AntennaTurretR_joint");
		CHECK(sk.parents == std::vector<int32_t>{ -1, 0, 0, 0 });
		const std::array<core::Vec3, 4> rest_trans{ { { 0, 0, 0 }, { 0, 4.090862f, -0.0117579f },
			{ 1.0873815f, 4.413756f, -2.3640804f }, { -1.1738055f, 4.413756f, -2.3798869f } } };
		for (size_t i = 0; i < 4; ++i) {
			for (size_t k = 0; k < 3; ++k) {
				CHECK(sk.local_pose[i].trans[k] == doctest::Approx(rest_trans[i][k]).epsilon(1e-5));
			}
			CHECK(sk.local_pose[i].right == core::Vec3{ 1, 0, 0 });
			CHECK(sk.local_pose[i].up == core::Vec3{ 0, 1, 0 });
			CHECK(sk.local_pose[i].forward == core::Vec3{ 0, 0, 1 });
		}
		size_t x_count = 0, z_count = 0;
		std::set<int32_t> bones;
		for (const core::gameplay::VehicleBoneFakePhysicsDef &b : antenna->bone_fake_physics) {
			bones.insert(b.bone_id);
			CHECK(b.physics.spring);
			CHECK(b.physics.length == doctest::Approx(2.0f));
			CHECK(b.physics.acceleration == doctest::Approx(200.0f));
			CHECK(b.physics.progressive_exponent == doctest::Approx(0.0f));
			CHECK(b.physics.damping == doctest::Approx(0.05f));
			CHECK(b.physics.gravity_modifier == doctest::Approx(1.0f));
			CHECK(b.physics.start_speed == doctest::Approx(0.0f));
			CHECK(b.physics.start_dampening == doctest::Approx(0.1f));
			CHECK(b.physics.end_dampening == doctest::Approx(0.1f));
			CHECK(b.physics.min_speed == doctest::Approx(0.0f));
			CHECK(b.physics.max_speed == doctest::Approx(10.0f));
			CHECK(b.physics.mass == doctest::Approx(1.0f));
			x_count += b.physics.direction[0] == 1.0f ? 1u : 0u;
			z_count += b.physics.direction[2] == 1.0f ? 1u : 0u;
		}
		CHECK(bones == std::set<int32_t>{ 2, 3 });
		CHECK(x_count == 2);
		CHECK(z_count == 2);

		const core::gameplay::VehicleSkinnedMeshDef *left = nullptr;
		const core::gameplay::VehicleSkinnedMeshDef *right = nullptr;
		for (const core::gameplay::VehicleSkinnedMeshDef &m : m1.skinned_meshes) {
			if (m.track && m.transform.trans[0] < 0.0f) {
				left = &m;
			} else if (m.track) {
				right = &m;
			}
		}
		REQUIRE(left != nullptr);
		REQUIRE(right != nullptr);
		CHECK(left->mesh == "vehicles/m1a2/m1a2_tracks_mesh");
		CHECK(left->track);
		CHECK(left->scroll_factor == doctest::Approx(-0.475f));
		CHECK(left->skeleton == "vehicles/m1a2/m1a2_tracks_skeleton");
		CHECK(left->track_wheels.size() == 9);
		CHECK(left->transform.trans[0] == doctest::Approx(-1.4290466f));
		CHECK(right->transform.trans[0] == doctest::Approx(1.4290466f));
		size_t normal = 0, follow = 0, stat = 0;
		std::set<int32_t> sim_wheels;
		for (const core::gameplay::VehicleTrackWheelDef &w : left->track_wheels) {
			normal += w.physics == core::gameplay::VehicleWheelPhysics::Normal ? 1u : 0u;
			follow += w.physics == core::gameplay::VehicleWheelPhysics::Follow ? 1u : 0u;
			stat += w.physics == core::gameplay::VehicleWheelPhysics::Static ? 1u : 0u;
			if (w.physics == core::gameplay::VehicleWheelPhysics::Normal) {
				sim_wheels.insert(w.sim_wheel);
			}
			if (w.physics == core::gameplay::VehicleWheelPhysics::Static) {
				CHECK(w.bone_name.empty());
			}
		}
		CHECK(normal == 3);
		CHECK(follow == 4);
		CHECK(stat == 2);
		CHECK(sim_wheels.size() == 3);
		const core::gameplay::VehicleSkeletonDef track_sk =
				core::gameplay::read_vehicle_skeleton(db->level->db(), left->skeleton, budget);
		REQUIRE(track_sk.bone_names.size() == 9);
		CHECK(track_sk.bone_names == std::vector<std::string>{ "track_skeleton", "wheel2", "wheel3", "wheel4",
			"wheel5", "wheel6", "wheel7", "wheel8", "root" });
		CHECK(track_sk.parents == std::vector<int32_t>{ -1, 0, 0, 0, 0, 0, 0, 0, 0 });
		const std::set<int32_t> left_wheels = sim_wheels;
		std::set<int32_t> right_wheels;
		for (const core::gameplay::VehicleTrackWheelDef &w : right->track_wheels) {
			if (w.physics == core::gameplay::VehicleWheelPhysics::Normal) {
				right_wheels.insert(w.sim_wheel);
			}
		}
		CHECK(left_wheels.size() == 3);
		CHECK(right_wheels.size() == 3);
		std::set<int32_t> both = left_wheels;
		both.insert(right_wheels.begin(), right_wheels.end());
		CHECK(both == std::set<int32_t>{ 0, 1, 2, 3, 4, 5 });
		for (const int32_t s : left_wheels) {
			CHECK(right_wheels.count(s) == 0);
		}
		const auto side_of = [&](const std::set<int32_t> &p_sims) {
			for (const int32_t s : p_sims) {
				CHECK(m1kind->model->wheels[size_t(s)].data_centre[0] < -0.5f);
			}
		};
		const auto other_side = [&](const std::set<int32_t> &p_sims) {
			for (const int32_t s : p_sims) {
				CHECK(m1kind->model->wheels[size_t(s)].data_centre[0] > 0.5f);
			}
		};
		if (left->transform.trans[0] < 0.0f) {
			side_of(left_wheels);
			other_side(right_wheels);
		}
		CHECK(core::diff_snapshots(before, reader.snapshot()).clean());
	}

	TEST_CASE("vehicle parts data: T90/HMMWV/M1A2 whole-object PartIndex and CopyDamageToBanger, wreck bodies and health") {
		core::InstallReader reader;
		if (!reader.locate({})) {
			test::skip_install_case(reader.describe().c_str());
			return;
		}
		const core::InstallSnapshot before = reader.snapshot();
		const std::shared_ptr<const core::Install> install = open_install(reader, before);
		core::Result<host::LevelDatabase> db = host::open_level_database(install, "MP_007", "ConquestSmall0", 0, nullptr);
		REQUIRE_MESSAGE(db.ok(), (db.ok() ? "" : db.error().message));
		struct Row {
			const char *blueprint;
			uint32_t alive_part;
			bool destroyed_copy;
			const char *wreck_mesh;
			float mass;
			float friction;
		};
		const Row rows[2] = {
			{ "vehicles/m1a2/m1abrams", 27, false, "vehicles/m1a2/m1a2wreck_mesh", 5000.0f, 0.5f },
			{ "vehicles/t90/t90", 40, true, "vehicles/t90/t90_wreck_mesh", 5000.0f, 0.5f },
		};
		for (const Row &row : rows) {
			const core::gameplay::VehicleDef def = read_def(*db, row.blueprint);
			REQUIRE(def.damage_visuals.wreck.has_value());
			const core::gameplay::VehicleWreckDef &w = *def.damage_visuals.wreck;
			CHECK(w.alive_part_index == row.alive_part);
			CHECK(w.copy_damage_to_banger == row.destroyed_copy);
			CHECK(w.mesh == row.wreck_mesh);
			CHECK(w.time_to_live == doctest::Approx(60.0f));
			CHECK(w.health == doctest::Approx(250.0f));
			REQUIRE(w.bodies.size() == 2);
			const core::gameplay::VehicleWreckBodyDef *dynamic = nullptr, *fixed = nullptr;
			for (const core::gameplay::VehicleWreckBodyDef &b : w.bodies) {
				if (b.body_type == "RBTypeCollision") {
					dynamic = &b;
				} else if (b.body_type == "RBTypeRaycast") {
					fixed = &b;
				}
			}
			REQUIRE(dynamic != nullptr);
			REQUIRE(fixed != nullptr);
			CHECK(dynamic->mass == doctest::Approx(row.mass));
			CHECK(dynamic->friction == doctest::Approx(row.friction));
			CHECK(dynamic->restitution == doctest::Approx(0.4f));
			CHECK(fixed->mass == doctest::Approx(0.0f));
			CHECK(fixed->friction == doctest::Approx(0.5f));
			CHECK(fixed->restitution == doctest::Approx(0.4f));
			std::printf("vehicle parts: %s alive PartIndex %u copy %d wreck %s mass %.0f friction %.1f health %.0f\n",
					row.blueprint, w.alive_part_index, int(w.copy_damage_to_banger), w.mesh.c_str(),
					double(dynamic->mass), double(dynamic->friction), double(w.health));
		}
		{
			core::Result<host::LevelDatabase> m1db =
					host::open_level_database(install, "MP_001", "ConquestLarge0", 0, nullptr);
			REQUIRE_MESSAGE(m1db.ok(), (m1db.ok() ? "" : m1db.error().message));
			const core::gameplay::VehicleDef hum = read_def(*m1db, "vehicles/humveearmored/humveearmored");
			REQUIRE(hum.damage_visuals.wreck.has_value());
			const core::gameplay::VehicleWreckDef &w = *hum.damage_visuals.wreck;
			CHECK(w.alive_part_index == 27);
			CHECK(w.copy_damage_to_banger);
			CHECK(w.mesh == "vehicles/humveearmored/humveearmored_wreck_mesh");
			CHECK(w.time_to_live == doctest::Approx(60.0f));
			CHECK(w.health == doctest::Approx(250.0f));
			REQUIRE(w.bodies.size() == 2);
			const core::gameplay::VehicleWreckBodyDef *dynamic = nullptr;
			for (const core::gameplay::VehicleWreckBodyDef &b : w.bodies) {
				if (b.body_type == "RBTypeCollision") {
					dynamic = &b;
				}
			}
			REQUIRE(dynamic != nullptr);
			CHECK(dynamic->mass == doctest::Approx(1000.0f));
			CHECK(dynamic->friction == doctest::Approx(2.0f));
			CHECK(dynamic->restitution == doctest::Approx(0.4f));
			CHECK(dynamic->angular_damping == doctest::Approx(1.0f));
		}
		const core::gameplay::VehicleDef t90 = read_def(*db, "vehicles/t90/t90");
		const core::gameplay::VehicleSkinnedMeshDef *t90track = find_mesh(t90, "vehicles/t90/t90_tracks_mesh");
		REQUIRE(t90track != nullptr);
		CHECK(t90track->scroll_factor == doctest::Approx(0.11f));
		size_t t90n = 0, t90f = 0, t90s = 0;
		for (const core::gameplay::VehicleTrackWheelDef &w : t90track->track_wheels) {
			t90n += w.physics == core::gameplay::VehicleWheelPhysics::Normal ? 1u : 0u;
			t90f += w.physics == core::gameplay::VehicleWheelPhysics::Follow ? 1u : 0u;
			t90s += w.physics == core::gameplay::VehicleWheelPhysics::Static ? 1u : 0u;
		}
		CHECK(t90n == 3);
		CHECK(t90f == 3);
		CHECK(t90s == 2);
		core::gameplay::WorkBudget budget;
		const core::gameplay::VehicleSkeletonDef t90sk =
				core::gameplay::read_vehicle_skeleton(db->level->db(), t90track->skeleton, budget);
		CHECK(t90sk.bone_names.size() == 8);
		CHECK(core::diff_snapshots(before, reader.snapshot()).clean());
	}

	TEST_CASE("vehicle parts M1A2: 87 parts, 10 empty HealthStates, PartIndex set 0..39 and 49..57 plus three "
			  "destroyed whole-object states, turret subassembly with five part children") {
		core::InstallReader reader;
		if (!reader.locate({})) {
			test::skip_install_case(reader.describe().c_str());
			return;
		}
		const core::InstallSnapshot before = reader.snapshot();
		const std::shared_ptr<const core::Install> install = open_install(reader, before);
		core::Result<host::LevelDatabase> db = host::open_level_database(install, "MP_001", "RushLarge0", 0, nullptr);
		REQUIRE_MESSAGE(db.ok(), (db.ok() ? "" : db.error().message));
		const core::EbxPartition *part = db->level->db().partition_by_name("vehicles/m1a2/m1abrams");
		REQUIRE(part != nullptr);
		const std::optional<core::EbxInstance> entity = db->level->db().follow(part->primary().data(), "Object");
		REQUIRE(entity.has_value());
		core::gameplay::WorkBudget budget;
		std::vector<core::gameplay::VehiclePartDef> parts;
		core::gameplay::read_vehicle_parts(db->level->db(), *entity, budget, parts);
		CHECK(parts.size() == 44);
		size_t empty = 0, destroyed = 0;
		std::set<uint32_t> indices;
		const auto count = [&](const std::vector<core::gameplay::VehiclePartDef> &p_list) {
			for (const core::gameplay::VehiclePartDef &p : p_list) {
				if (p.health_states.empty()) {
					++empty;
				}
				for (const core::gameplay::VehiclePartHealthStateDef &h : p.health_states) {
					indices.insert(h.part_index);
					destroyed += h.part_index == 0xFFFFFFFFu ? 1u : 0u;
				}
			}
		};
		count(parts);
		size_t total_parts = parts.size();
		const char *wreck_flag[] = { "vehicles/m1a2/m1a2wreck",
			"xp5/gameplay/gamemodes/flags/vehicleflagctf_ru", "xp5/gameplay/gamemodes/flags/vehicleflagctf_us" };
		std::vector<core::gameplay::VehiclePartDef> wreck_parts;
		for (const char *name : wreck_flag) {
			const core::EbxPartition *extra = db->level->db().partition_by_name(name);
			REQUIRE(extra != nullptr);
			const std::optional<core::EbxInstance> obj = db->level->db().follow(extra->primary().data(), "Object");
			REQUIRE(obj.has_value());
			std::vector<core::gameplay::VehiclePartDef> extra_parts;
			core::gameplay::read_vehicle_parts(db->level->db(), *obj, budget, extra_parts);
			count(extra_parts);
			total_parts += extra_parts.size();
			if (std::string(name) == "vehicles/m1a2/m1a2wreck") {
				CHECK(extra_parts.size() == 39);
				wreck_parts = std::move(extra_parts);
			} else {
				CHECK(extra_parts.size() == 2);
			}
		}
		CHECK(total_parts == 87);
		CHECK(empty == 10);
		CHECK(destroyed == 3);
		std::set<uint32_t> expected;
		for (uint32_t i = 0; i <= 39; ++i) {
			expected.insert(i);
		}
		for (uint32_t i = 49; i <= 57; ++i) {
			expected.insert(i);
		}
		expected.insert(0xFFFFFFFFu);
		CHECK(indices == expected);
		int turret = -1;
		for (size_t i = 0; i < wreck_parts.size(); ++i) {
			const core::Vec3 &t = wreck_parts[i].transform.trans;
			if (std::fabs(t[0] - (-0.04454685f)) < 1e-4f && std::fabs(t[1] - 1.5097235f) < 1e-4f &&
					std::fabs(t[2] - 0.16374065f) < 1e-4f) {
				turret = int(i);
			}
		}
		REQUIRE(turret >= 0);
		size_t children = 0;
		for (const core::gameplay::VehiclePartDef &p : wreck_parts) {
			children += p.parent == turret ? 1u : 0u;
		}
		CHECK(children == 5);
		std::printf("vehicle parts: M1A2 main %zu parts, 87 with wreck and flags, %zu empty health, %zu unique "
					"PartIndex, wreck turret part %d with %zu children\n",
				parts.size(), empty, indices.size(), turret, children);
		CHECK(core::diff_snapshots(before, reader.snapshot()).clean());
	}

	TEST_CASE("vehicle parts data: M1A2 fake hinge and spring ranges, LAV-25/BMP-2 inert child barrels, MP_007 wreck "
			  "durations zero") {
		core::InstallReader reader;
		if (!reader.locate({})) {
			test::skip_install_case(reader.describe().c_str());
			return;
		}
		const core::InstallSnapshot before = reader.snapshot();
		const std::shared_ptr<const core::Install> install = open_install(reader, before);
		core::Result<host::LevelDatabase> rush_db = host::open_level_database(install, "MP_001", "RushLarge0", 0, nullptr);
		REQUIRE_MESSAGE(rush_db.ok(), (rush_db.ok() ? "" : rush_db.error().message));
		core::Result<host::LevelDatabase> db = host::open_level_database(install, "MP_001", "ConquestLarge0", 0, nullptr);
		REQUIRE_MESSAGE(db.ok(), (db.ok() ? "" : db.error().message));
		core::gameplay::WorkBudget budget;
		size_t hinges = 0, springs = 0;
		float min_angle = 0, max_angle = 0, min_damp = 1e9f, max_damp = 0, max_pull = 0;
		std::set<int32_t> prog, inertia, grav, min_speed;
		std::set<std::array<int32_t, 3>> rotation_axes;
		float min_max_speed = 1e9f, max_max_speed = 0;
		bool pivots_zero = true, mass_one = true, start_zero = true;
		const char *hinge_parts[][2] = { { "rush", "vehicles/m1a2/m1abrams" },
			{ "rush", "vehicles/m1a2/m1a2wreck" },
			{ "conquest", "vehicles/common/loosepart_camera_tank_bounce_copy" },
			{ "conquest", "vehicles/common/loosepart_camera_tank_pitch_copy" },
			{ "conquest", "vehicles/common/loosepart_camera_tank_roll" },
			{ "conquest", "vehicles/common/loosepart_camera_tank_turn_copy" } };
		for (const auto &entry : hinge_parts) {
			const bool rush = std::string(entry[0]) == "rush";
			const core::EbxPartition *p =
					(rush ? rush_db->level->db() : db->level->db()).partition_by_name(entry[1]);
			REQUIRE(p != nullptr);
			for (const core::EbxInstance &inst : p->instances_of("FakeHingeData")) {
				const core::gameplay::VehicleFakePhysicsDef d =
						core::gameplay::read_fake_physics(rush ? rush_db->level->db() : db->level->db(), inst, budget);
				++hinges;
				min_angle = hinges == 1 ? d.min_angle : std::min(min_angle, d.min_angle);
				max_angle = hinges == 1 ? d.max_angle : std::max(max_angle, d.max_angle);
				min_damp = std::min(min_damp, d.angular_dampening);
				max_damp = std::max(max_damp, d.angular_dampening);
				max_pull = std::max(max_pull, d.pullback_acceleration);
				prog.insert(int32_t(std::lround(d.progressive_exponent * 1000.0f)));
				inertia.insert(int32_t(std::lround(d.inertia_modifier * 1000.0f)));
				grav.insert(int32_t(std::lround(d.gravity_modifier * 1000.0f)));
				min_speed.insert(int32_t(std::lround(d.min_speed * 1000.0f)));
				min_max_speed = std::min(min_max_speed, d.max_speed);
				max_max_speed = std::max(max_max_speed, d.max_speed);
				rotation_axes.insert({ int32_t(std::lround(d.rotation_axis[0] * 1000.0f)),
					int32_t(std::lround(d.rotation_axis[1] * 1000.0f)),
					int32_t(std::lround(d.rotation_axis[2] * 1000.0f)) });
				pivots_zero = pivots_zero && d.pivot == core::Vec3{ 0, 0, 0 };
				mass_one = mass_one && std::fabs(d.mass - 1.0f) < 1e-4f;
				start_zero = start_zero && d.start_speed == 0.0f;
			}
		}
		const core::EbxPartition *m1part = rush_db->level->db().partition_by_name("vehicles/m1a2/m1abrams");
		REQUIRE(m1part != nullptr);
		for (const core::EbxInstance &inst : m1part->instances_of("FakeSpringData")) {
			++springs;
			(void)core::gameplay::read_fake_physics(rush_db->level->db(), inst, budget);
		}
		std::printf("vehicle parts: M1A2 %zu FakeHingeData (angles %.2f..%.2f, damp %.2f..%.2f, pull max %.0f), %zu "
					"FakeSpringData\n",
				hinges, double(min_angle), double(max_angle), double(min_damp), double(max_damp), double(max_pull),
				springs);
		CHECK(hinges == 22);
		CHECK(springs == 7);
		CHECK(min_angle == doctest::Approx(-112.976f).epsilon(1e-4));
		CHECK(max_angle == doctest::Approx(51.04f).epsilon(1e-4));
		CHECK(min_damp == doctest::Approx(0.05f).epsilon(1e-4));
		CHECK(max_damp == doctest::Approx(1.0f).epsilon(1e-4));
		CHECK(max_pull == doctest::Approx(1000.0f));
		CHECK(prog == std::set<int32_t>{ 0, 1000, 3000 });
		CHECK(inertia == std::set<int32_t>{ 800, 1000, 1500 });
		CHECK(grav == std::set<int32_t>{ 0, 1000, 2000, 5000, 10000, 15000 });
		CHECK(min_speed == std::set<int32_t>{ 0, 3000 });
		CHECK(min_max_speed == doctest::Approx(0.1f).epsilon(1e-3));
		CHECK(max_max_speed == doctest::Approx(10.0f));
		CHECK(rotation_axes.size() >= 4);
		CHECK(pivots_zero);
		CHECK(mass_one);
		CHECK(start_zero);

		const core::gameplay::VehicleDef lav = read_def(*db, "vehicles/lav25/lav25");
		size_t lav_barrels = 0;
		for (const core::gameplay::VehicleWeaponDef &w : lav.weapons) {
			for (const core::Transform &t : w.child_barrels) {
				++lav_barrels;
				CHECK(std::fabs(std::fabs(t.trans[0]) - 1.131831f) < 1e-4f);
				CHECK(std::fabs(t.trans[1] - 0.24976921f) < 1e-4f);
				CHECK(std::fabs(t.trans[2] - (-0.06982827f)) < 1e-4f);
				CHECK(t.right == core::Vec3{ 1, 0, 0 });
				CHECK(t.up == core::Vec3{ 0, 1, 0 });
				CHECK(t.forward == core::Vec3{ 0, 0, 1 });
			}
		}
		CHECK(lav_barrels == 4);
		const core::gameplay::VehicleDef bmp = read_def(*db, "vehicles/bmp2/bmp2");
		size_t bmp_barrels = 0;
		for (const core::gameplay::VehicleWeaponDef &w : bmp.weapons) {
			bmp_barrels += w.child_barrels.size();
		}
		CHECK(bmp_barrels == 8);
		size_t barrel_instances = 0;
		if (const core::EbxPartition *bp = db->level->db().partition_by_name("vehicles/bmp2/bmp2")) {
			for (const core::EbxInstance &inst : bp->instances_of("ChildBarrelComponentData")) {
				++barrel_instances;
				CHECK(!db->level->db().follow(inst.data(), "MovingBody").has_value());
				CHECK(!db->level->db().follow(inst.data(), "AlignmentSettings").has_value());
				const std::optional<core::EbxValue> align_camera = inst.get("EnableAlignToCamera");
				CHECK(!(align_camera && align_camera->as_bool().value_or(false)));
				const std::optional<core::EbxValue> lock = inst.get("WorldSpacePositionLock");
				CHECK(!(lock && lock->as_bool().value_or(false)));
			}
		}
		CHECK(barrel_instances == 8);

		core::Result<std::vector<core::level::VehicleSpawnerDef>> spawners =
				core::level::read_vehicle_spawners(*db->world);
		REQUIRE(spawners.ok());
		size_t nonzero = 0;
		for (const core::level::VehicleSpawnerDef &s : *spawners) {
			nonzero += s.wreck_duration != 0.0f ? 1u : 0u;
		}
		CHECK(nonzero == 0);
		core::Result<host::LevelDatabase> sdm =
				host::open_level_database(install, "MP_001", "SquadDeathMatch0", 0, nullptr);
		REQUIRE_MESSAGE(sdm.ok(), (sdm.ok() ? "" : sdm.error().message));
		core::Result<std::vector<core::level::VehicleSpawnerDef>> sdm_spawners =
				core::level::read_vehicle_spawners(*sdm->world);
		REQUIRE(sdm_spawners.ok());
		size_t bmp25 = 0, other_nonzero = 0;
		for (const core::level::VehicleSpawnerDef &s : *sdm_spawners) {
			if (s.blueprint == "vehicles/bmp2/bmp2") {
				// SOURCE: notes R23-VG-parts D1 and its checker C30: BMP-2 spawners in full_squaddeathmatch
				// override the wreck lifetime to 25 s.
				CHECK(s.wreck_duration == doctest::Approx(25.0f));
				++bmp25;
			} else if (s.wreck_duration != 0.0f) {
				++other_nonzero;
			}
		}
		std::printf("vehicle parts: MP_001 SquadDeathMatch0 %zu BMP-2 spawners with WreckDuration 25, %zu others "
					"non-zero\n",
				bmp25, other_nonzero);
		CHECK(bmp25 >= 1);
		CHECK(other_nonzero == 0);
		CHECK(core::diff_snapshots(before, reader.snapshot()).clean());
	}

	TEST_CASE("vehicle skinned meshes: load_vehicle_meshes binds the M1A2 antenna and track skeletons and prepares "
			  "skin bones and weights for every surface") {
		core::InstallReader reader;
		if (!reader.locate({})) {
			test::skip_install_case(reader.describe().c_str());
			return;
		}
		const core::InstallSnapshot before = reader.snapshot();
		const std::shared_ptr<const core::Install> install = open_install(reader, before);
		core::Result<host::LevelDatabase> db = host::open_level_database(install, "MP_001", "RushLarge0", 0, nullptr);
		REQUIRE_MESSAGE(db.ok(), (db.ok() ? "" : db.error().message));
		const core::gameplay::VehicleDef m1_def = read_def(*db, "vehicles/m1a2/m1abrams");
		const std::vector<render::VehicleMeshSpec> specs{ render::VehicleMeshSpec{ m1_def.blueprint, m1_def.mesh,
			m1_def.component_meshes, m1_def.skinned_meshes } };
		core::Result<std::unique_ptr<render::VehicleMeshSet>> set =
				render::load_vehicle_meshes(db->level->db(), db->level->mount(), specs);
		REQUIRE_MESSAGE(set.ok(), (set.ok() ? "" : set.error().message));
		const render::VehicleMeshKind *m1 = (*set)->kind("vehicles/m1a2/m1abrams");
		REQUIRE(m1 != nullptr);
		REQUIRE(m1->skinned.size() == 3);
		size_t bones_total = 0;
		for (const render::VehicleSkinnedMeshKind &sk : m1->skinned) {
			const size_t bone_count = sk.skeleton_def.local_pose.size();
			CHECK(sk.rig.size() == bone_count);
			CHECK((bone_count == 4 || bone_count == 9));
			CHECK(sk.binds.size() > 0);
			bones_total += sk.binds.size();
			for (const render::PreparedSurface &s : sk.prepared.surfaces) {
				CHECK(!s.bones.empty());
				CHECK(s.bones.size() == s.weights.size());
				CHECK(s.bones.size() == (s.positions.size() / 3) * 4);
			}
			if (sk.def.track) {
				CHECK(sk.def.scroll_factor == doctest::Approx(-0.475f));
			}
		}
		std::printf("vehicle parts: M1A2 skinned load: %zu meshes, %zu binds, prepared bones/weights on every "
					"surface\n",
				m1->skinned.size(), bones_total);
		CHECK(core::diff_snapshots(before, reader.snapshot()).clean());
	}

	TEST_CASE("vehicle tracks: the M1A2 and T90 track materials carry a uv_offset scroll uniform in their drawn shader "
			  "code, and non-track graph programs do not") {
		core::InstallReader reader;
		if (!reader.locate({})) {
			test::skip_install_case(reader.describe().c_str());
			return;
		}
		const core::InstallSnapshot before = reader.snapshot();
		const std::shared_ptr<const core::Install> install = open_install(reader, before);
		core::Result<host::LevelDatabase> db = host::open_level_database(install, "MP_007", "ConquestSmall0", 0, nullptr);
		REQUIRE_MESSAGE(db.ok(), (db.ok() ? "" : db.error().message));
		core::Result<std::shared_ptr<const host::LevelVehicles>> level = host::load_level_vehicles(*db, sim::VehicleTuning{});
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? "" : level.error().message));
		std::vector<render::VehicleMeshSpec> specs;
		for (const host::LevelVehicleKind &k : (*level)->kinds) {
			specs.push_back(render::VehicleMeshSpec{ k.blueprint, k.mesh, k.component_meshes, k.skinned_meshes });
		}
		core::Result<std::unique_ptr<render::VehicleMeshSet>> set =
				render::load_vehicle_meshes(db->level->db(), db->level->mount(), specs);
		REQUIRE_MESSAGE(set.ok(), (set.ok() ? "" : set.error().message));
		const auto code_of = [](const render::LookMaterial &p_look) -> std::string {
			if (p_look.graph) {
				return p_look.graph->translated.code;
			}
			const int mode = p_look.glass ? 2 : (p_look.blend == render::LookBlend::AlphaTest ? 1 : 0);
			return render::object_probe_look_code(mode, p_look.double_sided, false);
		};
		size_t t90_track_surfaces = 0, t90_graph_tracks = 0, m1_track_surfaces = 0, m1_fallback_tracks = 0;
		for (const char *blueprint : { "vehicles/t90/t90", "vehicles/m1a2/m1abrams" }) {
			const render::VehicleMeshKind *kind = (*set)->kind(blueprint);
			REQUIRE(kind != nullptr);
			const bool t90 = std::string(blueprint) == "vehicles/t90/t90";
			uint32_t scroll_surfaces = 0;
			for (const render::VehicleSkinnedMeshKind &sk : kind->skinned) {
				if (!sk.def.track) {
					continue;
				}
				REQUIRE(sk.mesh_index < kind->looks.size());
				const std::vector<render::LookMaterial> &looks = kind->looks[sk.mesh_index];
				for (const render::PreparedSurface &surface : sk.prepared.surfaces) {
					if (surface.material_index >= looks.size()) {
						continue;
					}
					const render::LookMaterial &look = looks[surface.material_index];
					if (!look.drawn) {
						continue;
					}
					const std::string code = code_of(look);
					const bool has = code.find("uv_offset") != std::string::npos;
					CHECK(has);
					if (has) {
						++scroll_surfaces;
					}
					if (t90) {
						++t90_track_surfaces;
						if (look.graph) {
							++t90_graph_tracks;
							CHECK(code.find("uniform vec2 uv_offset = vec2(0.0);") != std::string::npos);
							CHECK(code.find("+ uv_offset.x") != std::string::npos);
							CHECK(code.find("+ uv_offset.y") != std::string::npos);
						}
					} else {
						++m1_track_surfaces;
						if (!look.graph) {
							++m1_fallback_tracks;
						}
					}
				}
			}
			std::printf("%s: %u track surfaces draw shader code with uv_offset\n", blueprint, unsigned(scroll_surfaces));
			if (t90) {
				CHECK(scroll_surfaces == t90_track_surfaces);
			} else {
				CHECK(scroll_surfaces == m1_track_surfaces);
			}
		}
		CHECK(t90_track_surfaces >= 2u);
		CHECK(t90_graph_tracks == t90_track_surfaces);
		CHECK(m1_track_surfaces >= 2u);
		CHECK(m1_fallback_tracks == m1_track_surfaces);
		const render::VehicleMeshKind *t90 = (*set)->kind("vehicles/t90/t90");
		REQUIRE(t90 != nullptr);
		REQUIRE(t90->looks.size() > 0u);
		REQUIRE(t90->looks[0].size() > 0u);
		const render::LookMaterial &body_look = t90->looks[0][0];
		REQUIRE(body_look.graph != nullptr);
		CHECK(body_look.graph->translated.code.find("uv_offset") == std::string::npos);
		CHECK(core::diff_snapshots(before, reader.snapshot()).clean());
	}
}
