#include "bf3/present/hit_reactions.h"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <vector>

namespace bp = bf3::present;
namespace sw = bf3::sim::weapons;

namespace {

bp::HitRecord bullet(uint8_t p_bone, uint8_t p_impact, bf3::core::Vec3 p_direction) {
	return bp::HitRecord{ sw::DamageKind::Bullet, p_bone, p_impact, p_direction, true };
}

bp::HitReactionInput input(const bp::HitRecord &p_record, float p_health, bf3::core::Vec3 p_shooter) {
	bp::HitReactionInput in;
	in.record = p_record;
	in.health_after = p_health;
	in.victim_position = { 0.0f, 0.0f, 0.0f };
	in.event_position = p_shooter;
	return in;
}

}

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

	TEST_CASE("notes R3-C1 TV3: the direction quadrant of (x, z)") {
		CHECK(bp::hit_reaction_direction(0.3f, -0.8f) == 0);
		CHECK(bp::hit_reaction_direction(0.9f, 0.2f) == 1);
		CHECK(bp::hit_reaction_direction(-0.9f, 0.2f) == 2);
		CHECK(bp::hit_reaction_direction(0.1f, 0.7f) == 3);
		CHECK(bp::hit_reaction_direction(0.5f, -0.5f) == 0);
		CHECK(bp::hit_reaction_direction(0.0f, 0.0f) == 0);
	}

	TEST_CASE("notes R16-SM-hitreact A: a rifle bullet in the left thigh from 35 m sets BoneType 5, ImpactType 2, "
			  "FiringDistance 35 and, in the inferred frame (+x the victim's right), Direction 1; the camera is "
			  "untouched (no camera output exists)") {
		bp::HitReactions h;
		h.begin_frame();
		CHECK(h.binding(4).impact_type == 3);
		CHECK(h.on_hit(4, input(bullet(5, 2, { 1.0f, 0.0f, 0.2f }), 60.0f, { 35.0f, 0.0f, 0.0f })));
		const bp::HitReactionBinding &b = h.binding(4);
		CHECK(b.hit);
		CHECK(b.bone_type == 5);
		CHECK(b.impact_type == 2);
		CHECK(b.direction == 1);
		CHECK(b.firing_distance == doctest::Approx(35.0f));
		CHECK(b.random_animation_index == 0);
		CHECK(b.events == 1);
		CHECK(h.counter() == 1);
	}

	TEST_CASE(
			"notes R16-SM-hitreact checker: several hits in one frame each send the event and advance the counter, "
			"and all carry the first hit's inputs; the next frame fills again from the counter before its increment") {
		bp::HitReactions h;
		h.begin_frame();
		CHECK(h.on_hit(9, input(bullet(1, 5, { 0.0f, 0.0f, -1.0f }), 50.0f, { 0.0f, 0.0f, 10.0f })));
		CHECK(h.on_hit(9, input(bullet(4, 2, { 1.0f, 0.0f, 0.0f }), 30.0f, { 0.0f, 0.0f, 20.0f })));
		CHECK(h.on_hit(9, input(bullet(2, 1, { -1.0f, 0.0f, 0.0f }), 10.0f, { 0.0f, 0.0f, 30.0f })));
		CHECK(h.binding(9).events == 3);
		CHECK(h.binding(9).bone_type == 1);
		CHECK(h.binding(9).impact_type == 5);
		CHECK(h.binding(9).direction == 0);
		CHECK(h.binding(9).firing_distance == doctest::Approx(10.0f));
		CHECK(h.counter() == 3);
		for (int i = 0; i < 4; ++i) {
			h.begin_frame();
			CHECK(h.on_hit(2, input(bullet(0, 3, { 0.0f, 0.0f, 1.0f }), 90.0f, {})));
		}
		CHECK(h.counter() == 7);
		h.begin_frame();
		CHECK(h.on_hit(9, input(bullet(4, 2, { 1.0f, 0.0f, 0.0f }), 5.0f, {})));
		CHECK(h.binding(9).random_animation_index == 2);
		h.begin_frame();
		CHECK(h.on_hit(9, input(bullet(4, 2, { 1.0f, 0.0f, 0.0f }), 5.0f, {})));
		CHECK(h.binding(9).random_animation_index == 3);
		for (int i = 0; i < 3; ++i) {
			h.begin_frame();
			CHECK(h.on_hit(2, input(bullet(0, 3, { 0.0f, 0.0f, 1.0f }), 90.0f, {})));
		}
		h.begin_frame();
		CHECK(h.on_hit(9, input(bullet(4, 2, { 1.0f, 0.0f, 0.0f }), 5.0f, {})));
		CHECK(h.binding(9).random_animation_index == 2);
		CHECK(h.binding(9).bone_type == 4);
		CHECK(h.binding(9).direction == 1);
	}

	TEST_CASE("notes R3-C1 TV5 and R16-RQ-impacttype: bone 7 reads 0; a killing hit, a blast or an unknown record "
			  "change nothing; a vehicle bullet without an impact type keeps the last one") {
		bp::HitReactions h;
		h.begin_frame();
		CHECK(h.on_hit(3, input(bullet(4, 4, { 0.0f, 0.0f, 1.0f }), 80.0f, {})));
		CHECK(h.binding(3).bone_type == 4);
		CHECK(h.binding(3).impact_type == 4);
		h.begin_frame();
		CHECK(h.on_hit(3, input(bullet(7, bp::kNoHitRecordImpact, { 0.0f, 0.0f, 1.0f }), 60.0f, {})));
		CHECK(h.binding(3).bone_type == 0);
		CHECK(h.binding(3).impact_type == 4);
		h.begin_frame();
		CHECK_FALSE(h.on_hit(3, input(bullet(1, 2, { 0.0f, 0.0f, 1.0f }), 0.0f, {})));
		bp::HitRecord blast = bullet(0, 6, { 0.0f, 0.0f, 1.0f });
		blast.kind = sw::DamageKind::Blast;
		CHECK_FALSE(h.on_hit(3, input(blast, 40.0f, {})));
		CHECK_FALSE(h.on_hit(3, input(bp::HitRecord{}, 40.0f, {})));
		CHECK(h.binding(3).events == 2);
		CHECK(h.binding(3).impact_type == 4);
		CHECK(h.counter() == 2);
		CHECK(h.ignored() == 3);
	}

	TEST_CASE("a hit without a damage direction packs as none and keeps the last Direction") {
		bp::PresentEvent e;
		e.kind = bp::PresentKind::Hit;
		bp::set_hit_record(e, bullet(2, 2, {}));
		const bp::HitRecord none = bp::hit_record_of(e);
		CHECK(none.valid);
		CHECK_FALSE(bp::has_direction(none));
		bp::set_hit_record(e, bullet(2, 2, { 0.0f, 0.0f, -1.0f }));
		CHECK(bp::has_direction(bp::hit_record_of(e)));
		bp::HitReactions h;
		h.begin_frame();
		CHECK(h.on_hit(6, input(bullet(2, 2, { -1.0f, 0.0f, 0.1f }), 70.0f, {})));
		CHECK(h.binding(6).direction == 2);
		h.begin_frame();
		CHECK(h.on_hit(6, input(none, 50.0f, {})));
		CHECK(h.binding(6).direction == 2);
		CHECK(h.binding(6).events == 2);
	}

	TEST_CASE("Hit events: the victim and the shooter come from the presented soldiers, health from the event") {
		std::array<bp::PresentedSoldier, 2> soldiers{};
		soldiers[0].slot = 7;
		soldiers[0].position = { 10.0f, 0.0f, 0.0f };
		soldiers[0].yaw = 1.5707964f;
		soldiers[1].slot = 2;
		soldiers[1].position = { 10.0f, 0.0f, 25.0f };
		std::vector<bp::PresentEvent> events(3);
		for (bp::PresentEvent &e : events) {
			e.kind = bp::PresentKind::Hit;
			e.slot = 2;
			e.aux = 7;
			e.extra = 4000;
			bp::set_hit_record(e, bullet(3, 1, { 0.0f, 0.0f, -1.0f }));
		}
		events[1].aux = 30;
		events[2].extra = 0;
		bp::HitReactions h;
		h.begin_frame();
		h.on_events(events, soldiers);
		const bp::HitReactionBinding &b = h.binding(7);
		CHECK(b.events == 1);
		CHECK(b.bone_type == 3);
		CHECK(b.impact_type == 1);
		CHECK(b.firing_distance == doctest::Approx(25.0f));
		CHECK(b.direction == 1);
		CHECK(h.ignored() == 2);
	}
}
