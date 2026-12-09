#include "bf3/present/presentation_events.h"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <vector>

namespace bp = bf3::present;
namespace sw = bf3::sim::weapons;

TEST_SUITE("present-hit-reactions-unit") {
	TEST_CASE("hit record: kind, bone, impact and the unit direction survive the Hit event's packing") {
		bp::PresentEvent e;
		e.kind = bp::PresentKind::Hit;
		CHECK_FALSE(bp::hit_record_of(e).valid);
		const bf3::core::Vec3 d{ 0.6f, -0.48f, 0.64f };
		bp::set_hit_record(e, bp::HitRecord{ sw::DamageKind::DudBlast, 5, 8, d, true });
		const bp::HitRecord r = bp::hit_record_of(e);
		CHECK(r.valid);
		CHECK(r.kind == sw::DamageKind::DudBlast);
		CHECK(r.bone == 5);
		CHECK(r.impact == 8);
		CHECK(r.direction.x == doctest::Approx(d.x).epsilon(1e-4));
		CHECK(r.direction.y == doctest::Approx(d.y).epsilon(1e-4));
		CHECK(r.direction.z == doctest::Approx(d.z).epsilon(1e-4));
		bp::set_hit_record(e, bp::HitRecord{ sw::DamageKind::Bullet, 200, 200, { 2.0f, NAN, -3.0f }, true });
		const bp::HitRecord clamped = bp::hit_record_of(e);
		CHECK(clamped.bone == bp::kNoHitRecordBone);
		CHECK(clamped.impact == bp::kNoHitRecordImpact);
		CHECK(clamped.direction.x == 1.0f);
		CHECK(clamped.direction.y == 0.0f);
		CHECK(clamped.direction.z == -1.0f);
		e.kind = bp::PresentKind::Death;
		CHECK_FALSE(bp::hit_record_of(e).valid);
	}
}
