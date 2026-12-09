#include "bf3/sim/weapons/melee.h"

#include <doctest/doctest.h>

#include <cmath>
#include <vector>

namespace {

namespace sw = bf3::sim::weapons;
using bf3::sim::Vec3;

sw::MeleeParams retail_melee() {
	sw::MeleeParams p;
	p.present = true;
	p.kill_delay = 1.0f;
	p.end_delay = 4.0f;
	p.invalid_zone_deg = 150.0f;
	p.attack_distance = 2.7f;
	p.max_height_difference = 1.2f;
	p.kill_damage = 100.0f;
	p.enable_abort = true;
	return p;
}

sw::MeleeSoldier soldier(Vec3 p_feet, float p_yaw_deg, uint8_t p_team) {
	sw::MeleeSoldier s;
	s.feet = p_feet;
	const float a = p_yaw_deg * 0.017453292f;
	s.forward = { std::sin(a), 0.0f, std::cos(a) };
	s.team = p_team;
	return s;
}

bool takedown(const sw::MeleeSoldier &p_a, const sw::MeleeSoldier &p_v) {
	const sw::MeleeParams p = retail_melee();
	return sw::takedown_candidate(p, p_a, p_v) && sw::takedown_resolves(p, p_a, p_v);
}

}

TEST_SUITE("weapons-unit") {
	TEST_CASE("melee: TV1 to TV4 the takedown target is behind or beside an enemy within 2.7 m") {
		const sw::MeleeSoldier attacker = soldier({ 0, 0, 0 }, 0.0f, 1);
		CHECK(takedown(attacker, soldier({ 0, 0, 2.0f }, 0.0f, 2)));
		CHECK_FALSE(takedown(attacker, soldier({ 0, 0, 2.0f }, 180.0f, 2)));
		CHECK(takedown(attacker, soldier({ 0, 0, 1.5f }, 180.0f - 80.0f, 2)));
		CHECK_FALSE(takedown(attacker, soldier({ 0, 0, 1.5f }, 180.0f - 70.0f, 2)));
		CHECK_FALSE(takedown(attacker, soldier({ 0, 0, 2.8f }, 0.0f, 2)));
		CHECK_FALSE(takedown(attacker, soldier({ 0, 0, 2.0f }, 0.0f, 1)));
		CHECK(takedown(attacker, soldier({ 0, 1.1f, 2.0f }, 0.0f, 2)));
		CHECK_FALSE(takedown(attacker, soldier({ 0, 1.3f, 2.0f }, 0.0f, 2)));
		CHECK_FALSE(takedown(attacker, soldier({ 1.5f, 0, 1.0f }, 0.0f, 2)));
		sw::MeleeSoldier prone = attacker;
		prone.prone = true;
		CHECK_FALSE(takedown(prone, soldier({ 0, 0, 2.0f }, 0.0f, 2)));
		sw::MeleeSoldier airborne = soldier({ 0, 0, 2.0f }, 0.0f, 2);
		airborne.on_ground = false;
		CHECK_FALSE(takedown(attacker, airborne));
		const sw::MeleeParams p = retail_melee();
		CHECK(sw::takedown_in_server_range(p, { 0, 1, 0 }, { 0, 1, 3.2f }));
		CHECK_FALSE(sw::takedown_in_server_range(p, { 0, 1, 0 }, { 0, 1, 3.21f }));
	}

	TEST_CASE("melee: TV1 and TV5 the takedown kills after KillDelay, ends after MeleeEndDelay, aborts on a death") {
		const sw::MeleeParams p = retail_melee();
		sw::MeleeAction a;
		int kill_at = 0;
		int end_at = 0;
		for (int u = 1; u <= 200 && end_at == 0; ++u) {
			const sw::MeleeStep s = sw::step_melee_action(a, p, 1.0f / 30.0f, true, true);
			if (u == 1) {
				CHECK(s.triggered);
			}
			if (s.kill) {
				kill_at = u;
			}
			if (s.ended) {
				end_at = u;
			}
		}
		CHECK(kill_at >= 30);
		CHECK(kill_at <= 31);
		CHECK(end_at >= 150);
		CHECK(end_at <= 151);
		sw::MeleeAction b;
		bool aborted = false;
		bool killed = false;
		for (int u = 1; u <= 40 && !aborted; ++u) {
			const sw::MeleeStep s = sw::step_melee_action(b, p, 1.0f / 30.0f, u < 18, true);
			aborted = s.aborted;
			killed = killed || s.kill;
		}
		CHECK(aborted);
		CHECK_FALSE(killed);
	}

	TEST_CASE("melee: TV2 the slash takes the first enemy within 1.8 m and the 60 degree cone whose ray reaches it") {
		const float r = sw::slash_radius(1.0f, { 0, 0, 1.8f });
		CHECK(r == doctest::Approx(1.8f));
		const float off = 50.0f * 0.017453292f;
		const std::vector<sw::SlashCandidate> candidates{
			{ 1, 1, { 0, 0, 1.0f } },
			{ 2, 2, { 0, 0, 1.9f } },
			{ 3, 2, { 1.5f * std::sin(1.1f), 0, 1.5f * std::cos(1.1f) } },
			{ 4, 2, { 1.5f * std::sin(off), 0, 1.5f * std::cos(off) } },
			{ 5, 2, { 0, 0, 1.0f } },
		};
		const auto all = [](uint32_t, const Vec3 &, const Vec3 &) { return true; };
		CHECK(sw::slash_victim({ 0, 0, 0 }, { 0, 0, 1 }, r, 1, candidates, all) == std::optional<uint32_t>(4));
		const auto not_four = [](uint32_t p_id, const Vec3 &, const Vec3 &) { return p_id != 4; };
		CHECK(sw::slash_victim({ 0, 0, 0 }, { 0, 0, 1 }, r, 1, candidates, not_four) == std::optional<uint32_t>(5));
		CHECK_FALSE(sw::slash_victim({ 0, 0, 0 }, { 0, 0, -1 }, r, 1, candidates, all).has_value());
	}
}
