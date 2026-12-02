#include <doctest/doctest.h>

#include "ai_plan_fakes.h"
#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/control_wrappers.h"
#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/actionplan/weapon_conditions.h"
#include "bf3/ai/actionplan/world_conditions.h"
#include "bf3/ai/bot/communication_agent.h"
#include "bf3/ai/main/ai_random.h"

#include <memory>
#include <vector>

using namespace bf3;
using namespace bf3::ai;
using namespace bf3::ai::test;

TEST_SUITE("ai-actionplan") {
	TEST_CASE("BAPConWeapon*: active, ready, detonator, zoomed, heat hysteresis, magazine and total ammo, lock, and "
			  "BAPConTotalAmmo's product of fill fractions") {
		Scene s;
		WeaponInfo *const rifle = s.active();
		REQUIRE(rifle != nullptr);
		BAPVariable<WeaponInfo *> weapon(rifle);
		CHECK(BAPConWeaponIsActive(weapon).evaluate(s.bot));
		CHECK(BAPConWeaponReadyToFire(weapon).evaluate(s.bot));
		CHECK_FALSE(BAPConWeaponDetonatorIsActive(weapon).evaluate(s.bot));
		s.me.rifle.state = 1;
		CHECK(BAPConWeaponDetonatorIsActive(weapon).evaluate(s.bot));
		CHECK_FALSE(BAPConWeaponIsZoomed().evaluate(s.bot));
		s.me.rifle.zoomed = true;
		CHECK(BAPConWeaponIsZoomed().evaluate(s.bot));
		CHECK_FALSE(BAPConWeaponHasLockOnTarget(weapon, s.target).evaluate(s.bot));

		BAPConWeaponHeat heat(weapon, 0.8f, 0.2f);
		s.me.rifle.hot = 0.5f;
		CHECK(heat.evaluate(s.bot));
		s.me.rifle.hot = 0.9f;
		CHECK_FALSE(heat.evaluate(s.bot));
		s.me.rifle.hot = 0.5f;
		CHECK_FALSE(heat.evaluate(s.bot));
		s.me.rifle.hot = 0.1f;
		CHECK(heat.evaluate(s.bot));

		BAPVariable<int> count(30);
		CHECK(BAPConWeaponMagAmmo(weapon, count, false).evaluate(s.bot));
		count.value = 29;
		CHECK_FALSE(BAPConWeaponMagAmmo(weapon, count, false).evaluate(s.bot));
		CHECK(BAPConWeaponMagAmmo(weapon, count, true).evaluate(s.bot));
		BAPVariable<int> ammo(30);
		CHECK(BAPConWeaponTotalAmmo(weapon, ammo, false).evaluate(s.bot));
		CHECK_FALSE(BAPConWeaponTotalAmmo(weapon, ammo, true).evaluate(s.bot));

		CHECK(BAPConTotalAmmo(s.bot.equipment, 1.0f).evaluate(s.bot));
		s.me.rifle.rounds = 0;
		CHECK(BAPConTotalAmmo(s.bot.equipment, 0.0f).evaluate(s.bot));
		CHECK_FALSE(BAPConTotalAmmo(kNoHandle, 1.0f).evaluate(s.bot));
		CHECK(BAPConTotalAmmo(s.bot.equipment, 1.0f).condition_type() == BAPConditionType::TotalAmmo);
	}

	TEST_CASE("world conditions: fire allowed, end of path, battle zone, sprinting, line of fire, occupied, touching "
			  "land, visible, position, point at, frustum, strategic status") {
		Scene s;
		CHECK(BAPConAllowFire().evaluate(s.bot));
		s.bot.allowed = false;
		CHECK_FALSE(BAPConAllowFire().evaluate(s.bot));
		CHECK_FALSE(BAPConEndOfPath().evaluate(s.bot));
		CHECK(BAPConInsideBattleZone(150.0f).evaluate(s.bot));
		s.bot.planet.inside = false;
		CHECK_FALSE(BAPConInsideBattleZone(150.0f).evaluate(s.bot));
		CHECK_FALSE(BAPConIsSprinting().evaluate(s.bot));
		s.bot.controls.set_input(PlayerInputMap::Sprint, 1.0f);
		CHECK_FALSE(BAPConIsSprinting().evaluate(s.bot));
		s.bot.controls.set_input_is_mapped(PlayerInputMap::Sprint, true);
		CHECK(BAPConIsSprinting().evaluate(s.bot));

		CHECK(BAPConLineOfFire({ 0.0f, 0.0f, 10.0f }, false).evaluate(s.bot));
		s.bot.planet.blocked = true;
		CHECK_FALSE(BAPConLineOfFire({ 0.0f, 0.0f, 10.0f }, false, SoldierPose::Crouching).evaluate(s.bot));
		s.bot.planet.blocked = false;

		CHECK(BAPConObjectOccupied(s.target).evaluate(s.bot));
		CHECK_FALSE(BAPConObjectEnemyOccupied(s.target).evaluate(s.bot));
		s.bot.planet.occupied = true;
		CHECK_FALSE(BAPConObjectEnemyOccupied(s.target).evaluate(s.bot));
		s.them.team = 2;
		const uint32_t enemy = s.knowledge.soldier(s.them, 1);
		CHECK(BAPConObjectEnemyOccupied(enemy).evaluate(s.bot));
		CHECK(BAPConObjectTouchingLand(s.target).evaluate(s.bot));
		CHECK_FALSE(BAPConObjectInLandingZone(s.target).evaluate(s.bot));

		CHECK_FALSE(BAPConObjectVisible(s.target).evaluate(s.bot));
		s.bot.sensed = true;
		s.bot.record.flags = kSensedVisible;
		CHECK(BAPConObjectVisible(s.target).evaluate(s.bot));
		s.bot.record.flags = kSensedVisible | kSensedIndirect;
		CHECK_FALSE(BAPConObjectVisible(s.target).evaluate(s.bot));

		CHECK(BAPConPosition(Vec3{ 0.0f, 0.0f, 1.0f }, 1.0f).evaluate(s.bot));
		CHECK_FALSE(BAPConPosition(Vec2{ 0.0f, 1.0f }, 1.0f).evaluate(s.bot));
		CHECK(BAPConPosition(Vec2{ 0.0f, 0.5f }, 1.0f).evaluate(s.bot));
		CHECK(BAPConPointAt(s.target, { 0.0f, 0.0f, 0.0f }, 0.1f).evaluate(s.bot));
		CHECK_FALSE(BAPConPointAt(s.target, { 0.0f, 0.0f, -40.0f }, 0.1f).evaluate(s.bot));

		BAPConObjectInsideFrustum frustum(s.target, 0);
		CHECK(frustum.evaluate(s.bot));
		s.them.where = { 0.0f, 0.0f, -20.0f };
		CHECK_FALSE(frustum.evaluate(s.bot));
		CHECK_FALSE(BAPConObjectInsideFrustum(s.target, 1).evaluate(s.bot));
		PlanFrustum f;
		f.set_perspective(1.570796371f, 1.0f, 0.01f, 50.0f, Transform{});
		CHECK(f.inside({ 9.0f, 0.0f, 10.0f }, 0.0f));
		CHECK_FALSE(f.inside({ 11.0f, 0.0f, 10.0f }, 0.0f));
		CHECK(f.inside({ 11.0f, 0.0f, 10.0f }, 2.0f));
		CHECK_FALSE(f.inside({ 0.0f, 0.0f, 60.0f }, 0.0f));
	}

	TEST_CASE(
			"BAPConObjectLineOfFire, ValidAiming and ValidPosition, OkToThrowGrenade and SplashDamage read the sensed "
			"record, the camera checks, the friends and the world trace") {
		Scene s;
		CHECK_FALSE(BAPConObjectLineOfFire(s.target, false).evaluate(s.bot));
		s.bot.sensed = true;
		s.bot.record.flags = kSensedVisible;
		CHECK(BAPConObjectLineOfFire(s.target, false).evaluate(s.bot));
		test::FakeObject mate;
		mate.where = { 0.2f, 0.0f, 3.0f };
		mate.label = "mate";
		const uint32_t mate_handle = s.soldier_typed(mate);
		s.bot.planet.mates = { mate_handle };
		CHECK(BAPConObjectLineOfFire(s.target, false).evaluate(s.bot));

		BAPVariable<bool> valid(true);
		BAPVariable<Vec3> direction({ 0.0f, 0.0f, 1.0f });
		CHECK(BAPConObjectValidAiming(s.target, &valid, &direction, false).evaluate(s.bot));
		s.me.controls.yaw_valid = false;
		CHECK_FALSE(BAPConObjectValidYawAiming(s.target, &valid, &direction).evaluate(s.bot));
		CHECK(BAPConObjectValidPitchAiming(s.target, &valid, &direction).evaluate(s.bot));
		BAPConObjectValidAiming tracked(s.target, &valid, &direction, true);
		CHECK_FALSE(tracked.evaluate(s.bot));
		CHECK(s.bot.fire.failed_static_attack == doctest::Approx(10.0));
		s.me.controls.yaw_valid = true;
		CHECK(BAPConObjectValidAiming(s.target, nullptr, nullptr, false).evaluate(s.bot));

		CHECK(BAPConObjectValidPosition(s.bot, s.target).evaluate(s.bot));
		s.bot.planet.valid = false;
		CHECK_FALSE(BAPConObjectValidPosition(s.target, 0, 0).evaluate(s.bot));
		CHECK(BAPConObjectValidPosition(kNoHandle, 0, 0).evaluate(s.bot));

		BAPVariable<Vec3> point({ 0.0f, 0.0f, 20.0f });
		BAPVariable<Vec3> throw_direction({ 0.0f, 0.7f, 0.7f });
		s.bot.fire.failed_static_attack = -1000.0;
		CHECK(BAPConOkToThrowGrenade(s.target, point, throw_direction).evaluate(s.bot));
		s.bot.planet.blocked = true;
		s.bot.planet.hit_at = { 0.0f, 0.0f, 5.0f };
		CHECK_FALSE(BAPConOkToThrowGrenade(s.target, point, throw_direction).evaluate(s.bot));
		CHECK(s.bot.fire.failed_static_attack == doctest::Approx(10.0));
		s.bot.planet.hit_at = { 0.0f, 0.0f, 19.0f };
		s.bot.fire.failed_static_attack = -1000.0;
		CHECK(BAPConOkToThrowGrenade(s.target, point, throw_direction).evaluate(s.bot));
		s.bot.planet.mates = { mate_handle };
		mate.where = { 0.0f, 0.0f, 18.0f };
		CHECK_FALSE(BAPConOkToThrowGrenade(s.target, point, throw_direction).evaluate(s.bot));

		s.bot.planet.mates.clear();
		s.bot.record.last_seen_position = { 0.0f, 0.0f, 20.0f };
		CHECK(BAPConSplashDamage(s.target, point, nullptr, 3.0f).evaluate(s.bot));
		s.bot.planet.hit_at = { 0.0f, 0.0f, 10.0f };
		CHECK_FALSE(BAPConSplashDamage(s.target, point, nullptr, 3.0f).evaluate(s.bot));
		CHECK(s.bot.fire.failed_splash_damage_attack == doctest::Approx(10.0));
	}

	TEST_CASE(
			"aim and look actions: AimAtObject and AimAtPoint solve through the Aimer from the weapon origin, the 3-D "
			"aims keep their transform, the looks point at their target") {
		Scene s;
		s.bot.sensed = true;
		s.bot.record.flags = kSensedVisible;
		AimShot shot;
		shot.speed = 900.0f;
		shot.gravity_modifier = 0.0f;
		BAPAAimAtObject aim(s.bot, s.target, {}, std::make_unique<BAPConFalse>(), 0, 0, false);
		Vec3 dir{};
		CHECK(aim.aim_vec(shot, dir, s.bot));
		CHECK(dir.z == doctest::Approx(1.0f).epsilon(0.01));
		CHECK(aim.is_aiming_valid());
		Vec3 predicted{};
		CHECK(aim.predicted_position(predicted));
		CHECK(predicted.z == doctest::Approx(20.0f).epsilon(0.01));
		CHECK(aim.aim_at_type() == AimAtType::Object);
		CHECK(run(aim, s.bot).finished);
		BAPVariable<bool> override_valid(false);
		BAPVariable<Vec3> override_aim({ 1.0f, 0.0f, 0.0f });
		BAPAAimAtObject overridden(
				s.bot, s.target, {}, std::make_unique<BAPConFalse>(), 0, 0, false, &override_valid, &override_aim);
		CHECK_FALSE(overridden.aim_vec(shot, dir, s.bot));
		CHECK(dir.x == 1.0f);
		BAPVariable<Vec3> where({ 10.0f, 0.0f, 0.0f });
		BAPAAimAtPoint at_point(s.bot, where, {}, std::make_unique<BAPConFalse>(), 0, 0);
		CHECK(at_point.aim_vec(shot, dir, s.bot));
		CHECK(dir.x == doctest::Approx(1.0f).epsilon(0.01));
		BAPAAimAtObject3d aim3d(s.bot, s.target, {}, std::make_unique<BAPConFalse>(), 0, 0, 1.0f, 2.0f);
		CHECK(aim3d.aim_vec(shot, dir));
		CHECK(aim3d.is_aim_vec_valid());
		shot.speed = 0.05f;
		CHECK_FALSE(aim3d.aim_vec(shot, dir));
		BAPAAimAtPoint3d point3d(
				s.bot, { 0.0f, 5.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, std::make_unique<BAPConFalse>(), 0, 0, 0.0f, 0.0f);
		CHECK(point3d.point().y == 6.0f);

		bool ok = false;
		BAPALookAtPoint look_point({ 0.0f, 0.0f, 5.0f }, s.bot, 0.1f, std::make_unique<BAPConFalse>(), 0, 0);
		CHECK(look_point.look_direction(ok).z == doctest::Approx(1.0f));
		CHECK(ok);
		BAPALookAtObject look_object(s.bot, s.target, 0.1f, std::make_unique<BAPConFalse>(), 0, 0, nullptr, 1.0f);
		const Vec3 up_look = look_object.look_direction(ok);
		CHECK(ok);
		CHECK(up_look.y > 0.0f);
		BAPALookAhead ahead(s.bot, 0.1f, std::make_unique<BAPConFalse>(), 0, 0);
		CHECK(ahead.look_direction(ok).z == 1.0f);
		BAPALookInDir in_dir({ 1.0f, 0.0f, 0.0f }, 0.1f, std::make_unique<BAPConFalse>(), 0, 0);
		CHECK(in_dir.look_direction(ok).x == 1.0f);
		CHECK(in_dir.id() == BAPStatementType::LookAt);
		CHECK_FALSE(run(in_dir, s.bot).ok);

		BAPCConLookDeviation deviation(in_dir, 0.1f, false);
		CHECK_FALSE(deviation.evaluate(s.bot));
		s.bot.eye.forward = { 1.0f, 0.0f, 0.0f };
		CHECK(deviation.evaluate(s.bot));
		CHECK(BAPCConLookDeviation(in_dir, 0.1f, true).evaluate(s.bot));
	}

	TEST_CASE("precision conditions: an aim action's miss against the precision, waiting for the best shot, and the "
			  "wrapper variables' angle and vertical band") {
		Scene s;
		s.bot.sensed = true;
		s.bot.record.flags = kSensedVisible;
		AimShot shot;
		shot.speed = 900.0f;
		shot.gravity_modifier = 0.0f;
		BAPAAimAtObject aim(s.bot, s.target, {}, std::make_unique<BAPConFalse>(), 0, 0, false);
		BAPCConPrecision before(s.target, aim, 1.0f, false, false, false);
		CHECK_FALSE(before.evaluate(s.bot));
		Vec3 dir{};
		REQUIRE(aim.aim_vec(shot, dir, s.bot));
		CHECK(BAPCConPrecision(s.target, aim, 1.0f, false, false, false).evaluate(s.bot));
		CHECK(s.bot.fire.had_precision == doctest::Approx(10.0));
		BAPCConPrecision best(s.target, aim, 1.0f, true, false, false);
		CHECK_FALSE(best.evaluate(s.bot));
		CHECK(best.evaluate(s.bot));

		BAPVariable<bool> valid(true);
		BAPVariable<Vec3> forward({ 0.0f, 0.0f, 1.0f });
		BAPVariable<Vec3> at({ 0.0f, 0.0f, 20.0f });
		CHECK(BAPCConPrecision(s.target, valid, forward, at, 0.5f, false, false, false).evaluate(s.bot));
		BAPVariable<Vec3> off({ 0.2f, 0.0f, 0.98f });
		CHECK_FALSE(BAPCConPrecision(s.target, valid, off, at, 0.5f, false, false, false).evaluate(s.bot));
		valid.value = false;
		CHECK_FALSE(BAPCConPrecision(s.target, valid, forward, at, 0.5f, false, false, false).evaluate(s.bot));

		BAPAAimAtObject3d aim3d(s.bot, s.target, {}, std::make_unique<BAPConFalse>(), 0, 0, 1.0f, 2.0f);
		CHECK_FALSE(BAPCConPrecision3d(s.target, aim3d, 1.0f, false).evaluate(s.bot));
		CHECK_FALSE(BAPCConBombPrecision3d(aim3d, 1.0f, false).evaluate(s.bot));
		REQUIRE(aim3d.aim_vec(shot, dir));
		CHECK(BAPCConBombPrecision3d(aim3d, 1.0f, false).evaluate(s.bot));
	}

	TEST_CASE("misc actions: change weapon, debug, forget, horn, notify, override, physics, C4, revive, radio, focus, "
			  "update vehicle, flare on lock, and the soldier pose component") {
		Scene s;
		BAPAChangeWeapon change(s.bot, 1, 0);
		CHECK(change.controls() == (uint64_t(1) << 1));
		Result r = run(change, s.bot);
		CHECK(r.ok);
		CHECK(r.finished);
		CHECK(s.bot.controls.input(PlayerInputMap(1)) == 1.0f);

		CHECK(run(*std::make_unique<BAPADebug>(5), s.bot).ok);
		BAPAForgetTarget forget(s.target);
		run(forget, s.bot);
		CHECK(s.bot.senses.forgotten == std::vector<uint32_t>{ s.target });
		BAPAHonkHorn horn(s.target, 0);
		r = run(horn, s.bot);
		CHECK_FALSE(r.ok);
		CHECK(s.bot.horn == s.target);
		BAPVariable<int> amount(4);
		BAPVariable<uint32_t> object(s.target);
		BAPANotifyBot notify(BAPANotifyBot::Type::SensedObject, amount, object);
		run(notify, s.bot);
		CHECK(s.bot.senses.notified == 4);
		BAPAOverrideSensingAgent override_agent;
		CHECK_FALSE(run(override_agent, s.bot).returned);
		CHECK(s.bot.senses.overridden);
		CHECK(run(*std::make_unique<BAPAPhysicsEnable>(true), s.bot).ok);
		BAPAPlaceC4 place(1, nullptr, true);
		run(place, s.bot);
		CHECK(s.bot.c4_places == 1);
		s.bot.c4 = true;
		BAPAPlaceC4 remove(1, nullptr, false);
		run(remove, s.bot);
		CHECK_FALSE(s.bot.c4);

		BAPARevive revive(0);
		s.bot.controls.set_input_is_mapped(PlayerInputMap::Fire, true);
		r = run(revive, s.bot);
		CHECK(s.bot.requested == SoldierPose::Crouching);
		CHECK_FALSE(r.finished);
		CHECK(s.bot.controls.input(PlayerInputMap::Fire) == 1.0f);
		r = run(revive, s.bot);
		CHECK(r.finished);
		CHECK(s.bot.controls.input(PlayerInputMap::Fire) == 0.0f);

		CallRadioVoices voices(1.0f);
		NullHub hub;
		CommunicationAgent agent(voices, hub);
		s.bot.agent = &agent;
		BAPASendRadioMessage radio(6, 1, 2, 0.5f, 0, -1);
		CHECK(run(radio, s.bot).ok);
		RadioMessage message;
		CHECK(agent.peek_radio_message(message));
		CHECK(message.type == 6);
		BAPASetSensingAgentFocus focus(0.7f, s.target, 0, false);
		run(focus, s.bot);
		CHECK(s.bot.senses.focus_target == s.target);
		BAPASetSensingAgentFocus look_dir(0.3f, Vec3{ 1.0f, 0.0f, 0.0f }, 0, false);
		run(look_dir, s.bot);
		CHECK(s.bot.senses.focus_direction.x == 1.0f);
		BAPAUpdateVehicle update(0);
		run(update, s.bot);
		CHECK(s.bot.updated);

		BAPAUseFlareOnMissileLock flare(0, 0);
		s.bot.controls.set_input_is_mapped(PlayerInputMap::FlareFire, true);
		run(flare, s.bot);
		CHECK(s.bot.controls.input(PlayerInputMap::FlareFire) == 0.0f);
		s.me.squad_unit.lock = 1;
		run(flare, s.bot);
		CHECK(s.bot.controls.input(PlayerInputMap::FlareFire) == 1.0f);
		CHECK(s.me.squad_unit.lock == 0);

		AIRandom random(7);
		BAPAComponentSoldierPose pose(
				SoldierPose::Standing, SoldierPose::Lying, 1.0f, SoldierPose::Crouching, 2.0f, kNoHandle, 1.0f, random);
		CHECK(pose.control_threshold() == 1.0f);
		CHECK(pose.fire_objects_threshold() >= 1.0f);
		CHECK(pose.fire_objects_threshold() <= 6.0f);
		CHECK(pose.compute_current_pose(100.0f, 0.0f, 0.0, s.bot, {}) == SoldierPose::Crouching);
		CHECK(pose.compute_current_pose(0.0f, 0.0f, 0.5, s.bot, {}) == SoldierPose::Crouching);
		CHECK(pose.compute_current_pose(0.0f, 1.0f, 2.0, s.bot, {}) == SoldierPose::Standing);
		s.bot.planet.depth = 1.0f;
		CHECK(pose.compute_current_pose(100.0f, 0.0f, 4.0, s.bot, {}) == SoldierPose::Standing);
	}

	TEST_CASE("interrupt controls, info wrappers and the aiming, look-at and weapon wrappers") {
		Scene s;
		BAPICChangeVehicle change(s.target);
		run(change, s.bot);
		CHECK(s.bot.change_target == s.target);
		BAPICTurnLock lock(true);
		run(lock, s.bot);
		CHECK(s.bot.lock);
		{
			BAPIWFire fire(s.bot, s.target, false, false, 2, 0, std::make_unique<BAPADebug>(1), 9);
			CHECK(fire.info_type() == 0);
			CHECK(fire.generator_id() == 9);
			CHECK(s.bot.firing);
			CHECK(s.bot.fire_target == s.target);
		}
		CHECK_FALSE(s.bot.firing);
		CHECK(s.bot.fire_target == kNoHandle);
		BAPIWIdle idle({}, std::make_unique<BAPADebug>(1), 0, &s.bot);
		CHECK(s.bot.idle);
		CHECK(idle.info_type() == 4);
		BAPIWChange booked(s.bot, s.target, std::make_unique<BAPADebug>(1), 0, 5);
		CHECK(booked.info_type() == 8);
		CHECK(s.knowledge.information.information(s.target)->is_booked_by(5));
		CHECK(BAPIWMoveTo({}, std::make_unique<BAPADebug>(1), 0).info_type() == 2);
		CHECK(BAPIWRoam(s.target, std::make_unique<BAPADebug>(1), 0).info_type() == 5);
		CHECK(BAPIWTakeCover(s.bot, s.target, std::make_unique<BAPADebug>(1), 0).position().z == 20.0f);
		CHECK(BAPIWDefuseMines(s.bot, s.target, std::make_unique<BAPADebug>(1), 0).info_type() == 1);
		CHECK(BAPInfoWrapper(std::make_unique<BAPADebug>(1), 0).info_type() == 9);

		BAPVariable<Vec3> aim_direction({});
		BAPVariable<bool> aim_valid(false);
		BAPVariable<Vec3> aim_point({});
		BAPWrapperAiming aiming(aim_direction, aim_valid, &aim_point, s.bot.equipment, s.target, false);
		Result r = run(aiming, s.bot);
		CHECK_FALSE(aim_valid.value);
		s.bot.sensed = true;
		s.bot.record.flags = kSensedVisible;
		r = run(aiming, s.bot);
		CHECK(r.ok);
		CHECK(r.finished);
		CHECK(aim_valid.value);
		CHECK(aim_direction.value.z > 0.99f);
		CHECK(aim_point.value.z == doctest::Approx(20.0f));
		CHECK(s.bot.senses.overridden);

		BAPVariable<Vec3> look_point({});
		BAPVariable<Vec3> look_direction({});
		BAPVariable<bool> look_valid(false);
		BAPWrapperLookAt look(s.target, look_point, true, false, &look_direction, &look_valid);
		r = run(look, s.bot);
		CHECK(r.ok);
		CHECK_FALSE(r.finished);
		CHECK(look_valid.value);
		CHECK(look_point.value.z == 20.0f);
		CHECK(look_direction.value.z == doctest::Approx(1.0f));
		BAPWrapperLookAt fixed(Vec3{ 3.0f, 0.0f, 0.0f }, look_point, false, nullptr, nullptr);
		CHECK(run(fixed, s.bot).finished);
		CHECK(look_point.value.x == 3.0f);

		BAPVariable<WeaponInfo *> weapon(s.active());
		BAPVariable<int> shots(0);
		BAPWrapperWeapon read_shots(shots, weapon, true);
		r = run(read_shots, s.bot);
		CHECK(shots.value == 30);
		CHECK_FALSE(r.finished);
		BAPVariable<float> heat(1.0f);
		BAPWrapperWeapon read_heat(heat, weapon, false);
		CHECK(run(read_heat, s.bot).finished);
		CHECK(heat.value == 0.0f);
	}
}
