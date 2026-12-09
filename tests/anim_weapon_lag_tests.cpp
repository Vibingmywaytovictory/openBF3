#include "bf3/anim/weapon_lag.h"

#include <doctest/doctest.h>

#include <cmath>
#include <map>
#include <vector>

namespace {

using namespace bf3::anim;

constexpr LagPid kRifleUnzoomedYaw{ 0.4f, 1.0f, 0.0f, 0.15f, 20.0f };

std::map<int, float> step_response(int p_rate, std::vector<int> p_updates) {
	LagAxisState s;
	lag_axis_reset(s, kRifleUnzoomedYaw, 0.0f);
	std::map<int, float> out;
	const float dt = 1.0f / float(p_rate);
	const int last = p_updates.back();
	for (int u = 1; u <= last; ++u) {
		const float e = lag_axis_step(s, kRifleUnzoomedYaw, 0.1f, dt);
		out[u] = e;
	}
	return out;
}

}

TEST_SUITE("anim-viewmodel-unit") {
	TEST_CASE("weapon lag: the R16-WH-lag step vectors at 60, 30 and 120 updates per second") {
		const std::map<int, float> r60 = step_response(60, { 1, 2, 3, 5, 6, 15, 30, 60 });
		CHECK(r60.at(1) == doctest::Approx(0.015f).epsilon(1e-4));
		CHECK(r60.at(2) == doctest::Approx(0.00875f).epsilon(1e-4));
		CHECK(r60.at(3) == doctest::Approx(0.004854f).epsilon(1e-3));
		CHECK(r60.at(5) == doctest::Approx(0.000944f).epsilon(5e-3));
		CHECK(r60.at(6) == doctest::Approx(0.000033f).epsilon(0.1));
		CHECK(r60.at(15) == doctest::Approx(-0.001056f).epsilon(5e-3));
		CHECK(r60.at(30) == doctest::Approx(-0.000544f).epsilon(5e-3));
		CHECK(r60.at(60) == doctest::Approx(-0.000137f).epsilon(2e-2));
		const std::map<int, float> r30 = step_response(30, { 1, 2, 3, 5, 30 });
		CHECK(r30.at(1) == doctest::Approx(0.015f).epsilon(1e-4));
		CHECK(r30.at(2) == doctest::Approx(0.0085f).epsilon(1e-4));
		CHECK(r30.at(3) == doctest::Approx(0.004317f).epsilon(1e-3));
		CHECK(r30.at(5) == doctest::Approx(0.000015f).epsilon(0.1));
		CHECK(r30.at(15) == doctest::Approx(-0.001397f).epsilon(5e-3));
		CHECK(r30.at(30) == doctest::Approx(-0.000303f).epsilon(2e-2));
		const std::map<int, float> r120 = step_response(120, { 1, 2, 3, 5, 30 });
		CHECK(r120.at(2) == doctest::Approx(0.008875f).epsilon(1e-4));
		CHECK(r120.at(3) == doctest::Approx(0.005126f).epsilon(1e-3));
		CHECK(r120.at(5) == doctest::Approx(0.001435f).epsilon(2e-3));
		CHECK(r120.at(30) == doctest::Approx(-0.00047f).epsilon(1e-2));
	}

	TEST_CASE("weapon lag: a steady turn's lag decays through the integral, and MaxAngle 0 turns an axis off") {
		LagAxisState s;
		lag_axis_reset(s, kRifleUnzoomedYaw, 0.0f);
		std::map<int, float> e;
		for (int u = 1; u <= 240; ++u) {
			e[u] = lag_axis_step(s, kRifleUnzoomedYaw, float(u) / 60.0f, 1.0f / 60.0f);
		}
		CHECK(e.at(1) == doctest::Approx(0.0025f).epsilon(1e-3));
		CHECK(e.at(2) == doctest::Approx(0.003958f).epsilon(1e-3));
		CHECK(e.at(5) == doctest::Approx(0.005331f).epsilon(1e-3));
		CHECK(e.at(10) == doctest::Approx(0.00476f).epsilon(2e-3));
		CHECK(e.at(30) == doctest::Approx(0.001932f).epsilon(5e-3));
		CHECK(e.at(60) == doctest::Approx(0.000488f).epsilon(1e-2));
		CHECK(std::fabs(e.at(240)) < 1e-5f);
		LagAxisState off;
		LagPid none = kRifleUnzoomedYaw;
		none.max_angle_deg = 0.0f;
		lag_axis_reset(off, none, 0.0f);
		CHECK(lag_axis_step(off, none, 0.5f, 1.0f / 60.0f) == 0.0f);
		LagAxisState clamp;
		const LagPid one{ 0.3f, 0.0f, 0.0f, 1.0f, 5.0f };
		lag_axis_reset(clamp, one, 0.0f);
		CHECK(lag_axis_step(clamp, one, 0.1f, 1.0f / 60.0f) == doctest::Approx(0.087266f).epsilon(1e-4));
		CHECK(lag_axis_step(clamp, one, 0.1f, 1.0f / 60.0f) == doctest::Approx(0.061087f).epsilon(1e-4));
	}

	TEST_CASE("weapon lag: the follower resets on a new LagData and drives roll with the yaw angle") {
		LagData d;
		d.axes = { LagPid{ 0.3f, 1.0f, 0.0f, 0.15f, 30.0f }, kRifleUnzoomedYaw,
			LagPid{ 0.4f, 4.0f, 0.0f, 0.2f, 5.0f } };
		WeaponLagFollower f;
		const std::array<float, 3> first = f.step(&d, 0.3f, 1.0f, 1.0f / 60.0f);
		CHECK(first == std::array<float, 3>{ 0.0f, 0.0f, 0.0f });
		const std::array<float, 3> turned = f.step(&d, 0.3f, 1.1f, 1.0f / 60.0f);
		CHECK(turned[0] == 0.0f);
		CHECK(turned[1] == doctest::Approx(0.015f).epsilon(1e-3));
		CHECK(turned[2] == doctest::Approx(0.02f).epsilon(1e-3));
		CHECK(f.step(nullptr, 0.3f, 1.1f, 1.0f / 60.0f) == std::array<float, 3>{});
	}
}
