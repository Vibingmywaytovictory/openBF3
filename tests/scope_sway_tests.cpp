#include "bf3/sim/weapons/scope_sway.h"

#include <doctest/doctest.h>

#include <cmath>
#include <utility>

namespace {

namespace sw = bf3::sim::weapons;

sw::BreathParams retail_breath() {
	sw::BreathParams p;
	p.present = true;
	p.time = 4.0f;
	p.release_time = 3.0f;
	p.penalty_multiplier = 3.0f;
	p.penalty_timeout = 3.0f;
	return p;
}

sw::BreathInput aimed(bool p_button) {
	sw::BreathInput in;
	in.button = p_button;
	in.aimed = true;
	in.allowed = true;
	in.dt = 1.0f / 30.0f;
	return in;
}

}

TEST_SUITE("weapons-unit") {
	TEST_CASE("breath control: TV1 a hold runs out at 4 s, then the penalty speeds the sway up to 3 x") {
		const sw::BreathParams p = retail_breath();
		sw::BreathState st;
		const sw::BreathEvents first = sw::step_breath(st, p, aimed(true));
		CHECK(first.started);
		CHECK(st.timer == doctest::Approx(3.967f).epsilon(0.001));
		CHECK(sw::breath_factor(st, p) == doctest::Approx(0.933f).epsilon(0.001));
		int update = 1;
		int ran_out_at = 0;
		while (update < 200 && ran_out_at == 0) {
			++update;
			const sw::BreathEvents ev = sw::step_breath(st, p, aimed(true));
			if (update == 8) {
				CHECK(st.blend == doctest::Approx(0.467f).epsilon(0.005));
			}
			if (update == 15) {
				CHECK(st.blend <= 1e-6f);
			}
			if (ev.ran_out) {
				ran_out_at = update;
			}
		}
		CHECK(ran_out_at == 121);
		CHECK(st.timer == doctest::Approx(3.0f));
		CHECK(st.penalty_timer == doctest::Approx(2.967f).epsilon(0.001));
		CHECK(st.penalty == doctest::Approx(1.2f).epsilon(0.001));
		CHECK(sw::breath_factor(st, p) == doctest::Approx(0.08f).epsilon(0.01));
		const auto advance = [&](int p_updates, bool p_button) {
			for (int i = 0; i < p_updates; ++i) {
				sw::step_breath(st, p, aimed(p_button));
			}
		};
		advance(1, true);
		CHECK(st.penalty == doctest::Approx(1.4f).epsilon(0.001));
		advance(8, true);
		CHECK(st.penalty == doctest::Approx(3.0f));
		CHECK(sw::breath_factor(st, p) == doctest::Approx(2.0f).epsilon(0.01));
		int held_at_three = 0;
		while (st.penalty == 3.0f && held_at_three < 200) {
			advance(1, true);
			++held_at_three;
		}
		CHECK(held_at_three >= 64);
		CHECK(held_at_three <= 66);
		CHECK(st.penalty_timer <= 0.5f);
		CHECK(st.penalty_timer > 0.45f);
		CHECK(st.penalty == doctest::Approx(2.8f).epsilon(0.001));
		advance(8, true);
		CHECK(st.penalty > 1.0f);
		advance(1, true);
		CHECK(st.penalty == doctest::Approx(1.0f));
		CHECK_FALSE(st.holding);
		advance(1, false);
		advance(1, true);
		CHECK_FALSE(st.holding);
		advance(10, false);
		CHECK(st.timer == 0.0f);
		advance(1, true);
		CHECK(st.holding);
	}

	TEST_CASE("breath control: TV2 an early release gives a cooldown of R x the used share, without a penalty") {
		const sw::BreathParams p = retail_breath();
		for (const auto &[release_update, cooldown] : { std::pair{ 60, 1.5f }, std::pair{ 30, 0.75f } }) {
			CAPTURE(release_update);
			sw::BreathState st;
			for (int u = 1; u < release_update; ++u) {
				sw::step_breath(st, p, aimed(true));
			}
			const sw::BreathEvents ev = sw::step_breath(st, p, aimed(false));
			CHECK(ev.stopped);
			CHECK_FALSE(ev.ran_out);
			CHECK(st.timer == doctest::Approx(cooldown).epsilon(0.002));
			CHECK(st.penalty_timer == 0.0f);
			CHECK(st.penalty == 1.0f);
		}
	}

	TEST_CASE("breath control: a hold needs a fresh press, the aim, the weapon's flag and a still soldier") {
		const sw::BreathParams p = retail_breath();
		const auto starts = [&](sw::BreathInput p_in) {
			sw::BreathState st;
			return sw::step_breath(st, p, p_in).started;
		};
		CHECK(starts(aimed(true)));
		sw::BreathInput in = aimed(true);
		in.aimed = false;
		CHECK_FALSE(starts(in));
		in = aimed(true);
		in.allowed = false;
		CHECK_FALSE(starts(in));
		in = aimed(true);
		in.speed = 0.2f;
		CHECK_FALSE(starts(in));
		sw::BreathParams none = p;
		none.present = false;
		sw::BreathState st;
		CHECK_FALSE(sw::step_breath(st, none, aimed(true)).started);
		CHECK(sw::breath_factor(st, none) == 1.0f);
		sw::BreathState toggled;
		sw::BreathInput toggle = aimed(true);
		toggle.hold_mode = false;
		CHECK(sw::step_breath(toggled, p, toggle).started);
		toggle.button = false;
		CHECK_FALSE(sw::step_breath(toggled, p, toggle).stopped);
		toggle.button = true;
		CHECK(sw::step_breath(toggled, p, toggle).stopped);
	}

	TEST_CASE("scope sway: the R-C4 vector, hip, the supported freeze and suppression") {
		sw::ScopeSwayLevel level;
		level.sway_yaw = 0.004f;
		level.sway_pitch = 0.006f;
		level.time_yaw = 0.03f;
		level.time_pitch = 0.1f;
		sw::ScopeSwayState st;
		sw::ScopeSwayInput in;
		in.dt = 1.0f / 60.0f;
		in.level = &level;
		double yaw = 0;
		double pitch = 0;
		for (int u = 1; u <= 600; ++u) {
			const sw::ScopeSwayDelta d = sw::step_scope_sway(st, in);
			yaw += d.yaw;
			pitch += d.pitch;
			CAPTURE(u);
			if (u == 1) {
				CHECK(st.phase == doctest::Approx(0.1667).epsilon(0.001));
				CHECK(yaw == doctest::Approx(0.000020).epsilon(0.02));
				CHECK(pitch == doctest::Approx(0.005999).epsilon(0.001));
			} else if (u == 60) {
				CHECK(yaw == doctest::Approx(0.001182).epsilon(0.002));
				CHECK(pitch == doctest::Approx(0.003242).epsilon(0.002));
			} else if (u == 300) {
				CHECK(yaw == doctest::Approx(0.003990).epsilon(0.002));
				CHECK(pitch == doctest::Approx(0.001702).epsilon(0.005));
			} else if (u == 600) {
				CHECK(yaw == doctest::Approx(0.000564).epsilon(0.01));
				CHECK(pitch == doctest::Approx(-0.005034).epsilon(0.002));
			}
		}
		sw::ScopeSwayInput hip = in;
		hip.level = nullptr;
		sw::step_scope_sway(st, hip);
		CHECK(st.yaw == 0.0f);
		CHECK(st.pitch == 0.0f);

		level.supported_sway_yaw = 0.015f;
		level.supported_sway_pitch = 0.0075f;
		sw::ScopeSwayInput supported = in;
		supported.supported = true;
		sw::ScopeSwayState frozen;
		sw::step_scope_sway(frozen, supported);
		const float y0 = frozen.yaw;
		const float p0 = frozen.pitch;
		for (int i = 0; i < 120; ++i) {
			const sw::ScopeSwayDelta d = sw::step_scope_sway(frozen, supported);
			CHECK(d.yaw == 0.0f);
			CHECK(d.pitch == 0.0f);
		}
		CHECK(frozen.yaw == y0);
		CHECK(p0 == doctest::Approx(0.0075f));
		supported.suppression = 0.3f;
		sw::step_scope_sway(frozen, supported);
		CHECK(frozen.phase_yaw == doctest::Approx(0.1667).epsilon(0.001));

		sw::ScopeSwayInput held = in;
		held.breath = 0.0f;
		sw::ScopeSwayState still;
		sw::step_scope_sway(still, held);
		CHECK(still.phase == 0.0);
		held.suppression = 0.1f;
		sw::step_scope_sway(still, held);
		CHECK(still.phase == doctest::Approx(0.1667).epsilon(0.001));
	}
}
