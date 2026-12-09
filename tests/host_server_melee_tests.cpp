#include "server_melee.h"
#include "sim_world_support.h"

#include <doctest/doctest.h>

#include <cmath>
#include <vector>

namespace {

namespace sw = bf3::sim::weapons;
using bf3::sim::SoldierState;
using bf3::sim::Vec3;

constexpr float kEye = 1.6f;

struct Arena {
	sw::MeleeParams params;
	bf3::sim::MotorParams motor;
	std::unique_ptr<bf3::sim::CollisionWorld> world;
	sw::WeaponTable table;
	std::vector<SoldierState> states;
	std::vector<uint8_t> teams{ 1, 2 };

	Arena() {
		params.present = true;
		params.kill_delay = 1.0f;
		params.end_delay = 4.0f;
		params.invalid_zone_deg = 150.0f;
		params.attack_distance = 2.7f;
		params.max_height_difference = 1.2f;
		params.kill_damage = 100.0f;
		params.enable_abort = true;
		for (auto &p : motor.poses) {
			p.eye_height = kEye;
		}
		std::vector<bf3::sim::StaticTriangle> tris;
		sim_world_test::add_floor(tris, -20.0f, -20.0f, 20.0f, 20.0f, 0.0f);
		world = sim_world_test::world_of(sim_world_test::build(tris));
		sw::WeaponSimDef knife;
		knife.melee_canned_animation = true;
		knife.melee_sphere_damage = true;
		knife.projectile.kind = sw::ProjectileKind::Bullet;
		knife.projectile.time_to_live = sw::kTimeUnitsPerSecond;
		knife.projectile.launch_velocity = { 0.0f, 0.0f, 1.8f };
		knife.projectile.start_damage = 100.0f;
		knife.projectile.end_damage = 100.0f;
		for (auto &z : knife.projectile.zone) {
			z.present = true;
			z.protection_multiplier = 1.0f;
		}
		table.defs.push_back(knife);
		states.resize(2);
		for (SoldierState &s : states) {
			s.flags = bf3::sim::soldier_flags::kAlive | bf3::sim::soldier_flags::kGrounded;
			s.life = 1;
			s.mode = bf3::sim::MoveMode::OnGround;
			s.health = 100.0f;
		}
	}

	void place(uint32_t p_slot, Vec3 p_feet, float p_yaw_deg) {
		states[p_slot].position = p_feet;
		states[p_slot].yaw = bf3::sim::quantize_yaw(p_yaw_deg * 0.017453292f);
	}

	sw::ShotEvent slash() const {
		sw::ShotEvent e;
		e.player_slot = 0;
		e.def = 0;
		e.origin = { states[0].position.x, states[0].position.y + kEye, states[0].position.z };
		const float yaw = bf3::sim::yaw_radians(states[0].yaw);
		e.aim = { std::sin(yaw), 0.0f, std::cos(yaw) };
		return e;
	}
};

}

TEST_SUITE("host-melee-unit") {
	TEST_CASE(
			"server melee: a takedown from behind kills after KillDelay with health + KillDamage and ends after 5 s") {
		Arena a;
		a.place(0, { 0, 0, 0 }, 0.0f);
		a.place(1, { 0, 0, 2.0f }, 0.0f);
		bf3::host::ServerMelee melee(a.params);
		melee.queue(a.slash());
		std::vector<sw::DamageEvent> damage;
		std::vector<sw::ShotEvent> fire;
		melee.step(1, a.states, a.teams, a.motor, *a.world, a.table, damage, fire);
		CHECK(melee.stats().takedowns == 1);
		CHECK(melee.in_melee(0));
		CHECK(melee.in_melee(1));
		CHECK(damage.empty());
		CHECK(fire.empty());
		int kill_tick = 0;
		int end_tick = 0;
		for (int t = 2; t < 400 && end_tick == 0; ++t) {
			damage.clear();
			melee.step(bf3::sim::Tick(t), a.states, a.teams, a.motor, *a.world, a.table, damage, fire);
			if (!damage.empty()) {
				kill_tick = t;
				CHECK(damage[0].target == 1);
				CHECK(damage[0].amount == 200.0f);
			}
			if (!melee.in_melee(0)) {
				end_tick = t;
			}
		}
		CHECK(kill_tick >= 61);
		CHECK(kill_tick <= 62);
		CHECK(end_tick >= 301);
		CHECK(end_tick <= 302);
	}

	TEST_CASE("server melee: face to face slashes within 1.8 m; 2.8 m behind finds nobody and fires the knife round") {
		Arena a;
		a.place(0, { 0, 0, 0 }, 0.0f);
		a.place(1, { 0, 0, 1.0f }, 180.0f);
		bf3::host::ServerMelee melee(a.params);
		melee.queue(a.slash());
		std::vector<sw::DamageEvent> damage;
		std::vector<sw::ShotEvent> fire;
		melee.step(1, a.states, a.teams, a.motor, *a.world, a.table, damage, fire);
		CHECK(melee.stats().takedowns == 0);
		REQUIRE(damage.size() == 1);
		CHECK(damage[0].target == 1);
		CHECK(damage[0].amount == doctest::Approx(100.0f));
		CHECK(fire.empty());

		a.place(1, { 0, 0, 2.8f }, 0.0f);
		damage.clear();
		melee.queue(a.slash());
		melee.step(2, a.states, a.teams, a.motor, *a.world, a.table, damage, fire);
		CHECK(damage.empty());
		CHECK(fire.size() == 1);
		CHECK(melee.stats().slash_misses == 1);
	}

	TEST_CASE("server melee: a knife round during a takedown neither slashes nor starts another takedown") {
		Arena a;
		a.place(0, { 0, 0, 0 }, 0.0f);
		a.place(1, { 0, 0, 2.0f }, 0.0f);
		bf3::host::ServerMelee melee(a.params);
		std::vector<sw::DamageEvent> damage;
		std::vector<sw::ShotEvent> fire;
		melee.queue(a.slash());
		melee.step(1, a.states, a.teams, a.motor, *a.world, a.table, damage, fire);
		REQUIRE(melee.in_melee(0));
		a.place(1, { 0, 0, 1.0f }, 180.0f);
		melee.queue(a.slash());
		melee.step(2, a.states, a.teams, a.motor, *a.world, a.table, damage, fire);
		CHECK(damage.empty());
		CHECK(fire.empty());
		CHECK(melee.stats().takedowns == 1);
		CHECK(melee.stats().slashes == 0);
	}

	TEST_CASE("server melee: TV5 the attacker's death during KillDelay aborts the takedown without a kill") {
		Arena a;
		a.place(0, { 0, 0, 0 }, 0.0f);
		a.place(1, { 0, 0, 2.0f }, 0.0f);
		bf3::host::ServerMelee melee(a.params);
		melee.queue(a.slash());
		std::vector<sw::DamageEvent> damage;
		std::vector<sw::ShotEvent> fire;
		melee.step(1, a.states, a.teams, a.motor, *a.world, a.table, damage, fire);
		REQUIRE(melee.in_melee(0));
		for (int t = 2; t < 120; ++t) {
			if (t == 37) {
				a.states[0].flags = 0;
			}
			melee.step(bf3::sim::Tick(t), a.states, a.teams, a.motor, *a.world, a.table, damage, fire);
		}
		CHECK(damage.empty());
		CHECK_FALSE(melee.in_melee(1));
		CHECK(melee.stats().takedown_aborts == 1);
	}
}
