#include <doctest/doctest.h>

#include "ai_knowledge_fakes.h"
#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/move_actions.h"
#include "bf3/ai/actionplan/plan_world.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/interpreter/boat_entries.h"
#include "bf3/ai/interpreter/heli_entries.h"
#include "bf3/ai/interpreter/infantry_control.h"
#include "bf3/ai/interpreter/move_entries.h"
#include "bf3/ai/interpreter/plane_entries.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/vehicle/car_control.h"

#include <cmath>

#include <memory>
#include <vector>

using namespace bf3;
using namespace bf3::ai;

namespace {

struct FakeNavigation final : PlanNavigation {
	Vec3 path_goal{};
	Vec2 next{ 4.0f, 9.0f };
	bool active = false;
	int inits = 0;
	int cleared = 0;
	std::vector<uint32_t> listed;
	bool init_pathfinding(const Vec3 &p_goal, float, float) override {
		path_goal = p_goal;
		active = true;
		++inits;
		return true;
	}
	bool update_path(Vec2 &r_point, bool &r_point_reached, bool &r_done) override {
		r_point = next;
		r_point_reached = false;
		r_done = false;
		return true;
	}
	Vec3 goal() const override { return path_goal; }
	bool search_active() const override { return active; }
	void clear_progress() override { ++cleared; }
	bool second_point(Vec2 &r_point) const override {
		r_point = next;
		return true;
	}
	bool largest_angle_diff(float &r_angle) const override {
		r_angle = 0.5f;
		return true;
	}
	float target_distance() const override { return 3.0f; }
	bool is_stuck() const override { return false; }
	Vec2 first_point_beyond(const Vec2 &p_from, float) const override { return p_from; }
	const std::vector<uint32_t> &obstacles() const override { return listed; }
	Vec3 trace(const Vec3 &, const Vec3 &) const override { return {}; }
};

struct MoveBot final : PlanBot {
	const PlanInterpreter *interpreter = nullptr;
	uint32_t equipment = kNoHandle;
	const InformationManager *known = nullptr;
	PlanInput controls;
	FakeNavigation nav;
	VehicleMoveContext *move = nullptr;
	double now = 10.0;
	double finish_check = -1000.0;
	const PlanInterpreter &plan_interpreter() const override { return *interpreter; }
	bool is_just_spawned() override { return false; }
	BotLodLevel lod_level() const override { return BotLodLevel::Full; }
	double game_time() const override { return now; }
	InfantryBody *infantry() override { return nullptr; }
	uint32_t current_equipment() const override { return equipment; }
	const InformationManager *information() const override { return known; }
	PlanInput *input() override { return &controls; }
	int side() const override { return 1; }
	double time_increase() const override { return 1.0 / 30.0; }
	PlanNavigation *navigation() override { return &nav; }
	VehicleMoveContext *vehicle_move() override { return move; }
	double last_check_move_to_finished_time() const override { return finish_check; }
	void set_last_check_move_to_finished_time(double p_time) override { finish_check = p_time; }
	bool airborne = false;
	int airborne_events = 0;
	Vec3 take_off{};
	int take_offs_set = 0;
	bool is_air_born() const override { return airborne; }
	void event_airborn() override { ++airborne_events; }
	Vec3 take_off_position() const override { return take_off; }
	void set_take_off_position(const Vec3 &p_position) override {
		take_off = p_position;
		++take_offs_set;
	}
};

struct Rig {
	test::Knowledge knowledge;
	test::FakeObject hull;
	test::FakeObject target;
	MoveBot bot;
	VehicleMoveMemory memory;
	VehicleMoveContext context;
	Rig() {
		hull.with_controls = true;
		target.where = { 0.0f, 0.0f, 10.0f };
		bot.equipment = knowledge.soldier(hull, 1);
		knowledge.soldier(target, 1);
		bot.known = &knowledge.information;
		context.memory = &memory;
		context.situation.max_speed = 7.0f;
		context.situation.forward = { 0.0f, 1.0f };
		context.situation.normal = { 1.0f, 0.0f };
		context.situation.space = { 50.0f, 50.0f, 50.0f, 50.0f };
	}
	uint32_t target_handle() const { return target.handles.at(1); }
};

}

TEST_SUITE("ai-interpreter") {
	TEST_CASE("BAPAMoveTo family: BF2's moves run only through an entry; the direct and finding moves hand out their "
			  "points, the object moves measure to the object, the 3-D moves keep their points") {
		Rig r;
		bool ok = true;
		bool finished = false;
		BAPAMoveToDirect direct(r.bot, { 3.0f, 0.0f, 8.0f }, 5.0f, 1.0f, nullptr, 0x9u, 4);
		CHECK(direct.id() == BAPStatementType::MoveTo);
		CHECK(direct.controls() == 0x9u);
		CHECK_FALSE(direct.execute(r.bot, ok, finished));
		CHECK_FALSE(ok);
		CHECK(finished);
		Vec2 point{};
		bool reached = true;
		bool done = true;
		CHECK(direct.update(point, reached, done, 0.0f) == 1);
		CHECK(point.x == 3.0f);
		CHECK(point.y == 8.0f);
		CHECK_FALSE(reached);
		CHECK_FALSE(done);
		CHECK(direct.simple_target_distance(r.bot) == doctest::Approx(std::sqrt(73.0f)));
		CHECK(direct.current_pose() == SoldierPose::Standing);

		BAPAMoveToFinding finding(r.bot, { 0.0f, 0.0f, 30.0f }, 5.0f, 1.0f, nullptr, 0u, 0, 2.0f, 0.0f);
		CHECK(finding.update(point, reached, done, 0.0f) == 1);
		CHECK(r.bot.nav.inits == 1);
		CHECK(r.bot.nav.path_goal.z == 30.0f);
		CHECK(point.x == 4.0f);
		CHECK(point.y == 9.0f);
		CHECK(finding.update(point, reached, done, 0.0f) == 1);
		CHECK(r.bot.nav.inits == 1);
		float angle = 0.0f;
		CHECK(finding.largest_angle_diff(angle));
		CHECK(angle == 0.5f);
		CHECK(finding.target_distance() == 3.0f);
		CHECK_FALSE(finding.within_distance());

		BAPAMoveToObjectDirect object(r.bot, r.target_handle(), 12.0f, 5.0f, 1.0f, nullptr, 0u, 0);
		CHECK(object.id() == BAPStatementType::MoveToObject);
		CHECK(object.object() == r.target_handle());
		CHECK(object.simple_target_distance(r.bot) == doctest::Approx(10.0f));
		CHECK(object.is_finished(r.bot));
		CHECK(r.bot.nav.cleared == 1);
		BAPAMoveToObjectDirect far(r.bot, r.target_handle(), 4.0f, 5.0f, 1.0f, nullptr, 0u, 0);
		CHECK_FALSE(far.is_finished(r.bot));
		BAPAMoveToObjectDirect chase(r.bot, r.target_handle(), 4.0f, 5.0f, 1.0f, nullptr, 0u, 0);
		CHECK(chase.current_point().y == doctest::Approx(10.0f));
		CHECK_FALSE(chase.uses_pathfinding());

		BAPAMoveTo3dDirection ahead(20.0f, 5.0f, 1.0f, nullptr, 0u, 50.0f, 0);
		CHECK(ahead.id() == BAPStatementType::MoveToDirection);
		CHECK_FALSE(ahead.execute(r.bot, ok, finished));
		CHECK(ahead.target().y == 50.0f);
		BAPAMoveTo3dObject chase3d(r.bot, r.target_handle(), 1.0f, 5.0f, 1.0f, 30.0f, nullptr, 0u, 0);
		CHECK(chase3d.first_point()->z == 10.0f);
		CHECK(chase3d.id() == BAPStatementType::MoveToObject);
		BAPAMoveAwayFrom3dObject away(r.bot, r.target_handle(), 40.0f, std::make_unique<BAPConTrue>(), 0u, 0);
		CHECK(away.id() == BAPStatementType::MoveAwayFromObject);
		CHECK(away.first_point()->z == 10.0f);
		CHECK(away.is_finished(r.bot));
		BAPAMoveToDirectionDirect turn(r.bot, { 1.0f, 0.0f, 2.0f }, { 0.0f, 0.0f, 3.0f }, 5.0f, 1.0f,
				std::make_unique<BAPConTrue>(), nullptr, 0u, 0);
		CHECK(turn.direction().z == 1.0f);
		bool flag = false;
		CHECK(turn.second_point(flag)->y == 2.0f);
		CHECK(flag);
	}

	TEST_CASE("EntryCarMoveTo and EntryTankMoveTo: the move's point steered through the action status and the turn "
			  "and approach factors; no host move context fails the step") {
		Rig r;
		EntryCarMoveTo car;
		EntryTankMoveTo tank;
		BAPAMoveToDirect move(r.bot, { 0.0f, 0.0f, 40.0f }, 5.0f, 1.0f, nullptr, 0u, 0);
		bool ok = true;
		bool finished = false;
		CHECK(car.execute(move, r.bot, ok, finished));
		CHECK_FALSE(ok);
		CHECK(finished);
		r.bot.move = &r.context;
		for (const BAPEntry *entry : { static_cast<const BAPEntry *>(&car), static_cast<const BAPEntry *>(&tank) }) {
			r.bot.controls = {};
			r.bot.finish_check = -1000.0;
			CHECK(entry->execute(move, r.bot, ok, finished));
			CHECK(ok);
			CHECK_FALSE(finished);
			CHECK(r.bot.finish_check == 10.0);
			CHECK(r.context.situation.desired.y == doctest::Approx(1.0f));
			CHECK(r.context.situation.desired_speed == doctest::Approx(40.0f));
			CHECK(r.context.command.mode != kCarArrivedMode);
			CHECK(r.bot.controls.input(PlayerInputMap::Throttle) > 0.0f);
		}
		BAPAMoveToObjectDirect chase(r.bot, r.target_handle(), 30.0f, 5.0f, 1.0f, nullptr, 0u, 0);
		EntryCarMoveToObject car_object;
		CHECK(car_object.execute(chase, r.bot, ok, finished));
		CHECK(ok);
		CHECK(finished);
		BAPAMoveToObjectDirect lost(r.bot, kNoHandle, 30.0f, 5.0f, 1.0f, nullptr, 0u, 0);
		EntryTankMoveToObject tank_object;
		CHECK(tank_object.execute(lost, r.bot, ok, finished));
		CHECK_FALSE(ok);
		CHECK(finished);
	}

	TEST_CASE("EntryTankMoveToDirection: with its condition the hull turns in place to the direction, else it drives "
			  "at the point, turning at 90 degrees past 50") {
		Rig r;
		EntryTankMoveToDirection entry;
		r.bot.controls.set_input_is_mapped(PlayerInputMap::Yaw, true);
		r.bot.controls.set_input_is_mapped(PlayerInputMap::Throttle, true);
		BAPAMoveToDirectionDirect turn(r.bot, { 0.0f, 0.0f, 20.0f }, { 1.0f, 0.0f, 0.0f }, 5.0f, 1.0f,
				std::make_unique<BAPConTrue>(), nullptr, 0u, 0);
		bool ok = false;
		bool finished = true;
		CHECK(entry.execute(turn, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(r.bot.controls.input(PlayerInputMap::Yaw) != 0.0f);
		CHECK(r.bot.controls.input(PlayerInputMap::Throttle) <= 0.0f);
		CHECK(turn.state().x == doctest::Approx(0.0f));
		r.bot.controls = {};
		r.bot.controls.set_input_is_mapped(PlayerInputMap::Yaw, true);
		BAPAMoveToDirectionDirect drive(r.bot, { 0.0f, 0.0f, 20.0f }, { 1.0f, 0.0f, 0.0f }, 5.0f, 1.0f,
				std::make_unique<BAPConFalse>(), nullptr, 0u, 0);
		CHECK(entry.execute(drive, r.bot, ok, finished));
		CHECK(ok);
		CHECK(r.bot.controls.input(PlayerInputMap::Throttle) > 0.0f);
		BAPAMoveToDirectionDirect done(
				r.bot, {}, {}, 5.0f, 1.0f, std::make_unique<BAPConFalse>(), std::make_unique<BAPConTrue>(), 0u, 0);
		CHECK(entry.execute(done, r.bot, ok, finished));
		CHECK(ok);
		CHECK(finished);
	}

	TEST_CASE("InfanteryControl: the crouch and lie toggles between poses, the obstacle ring test and the obstacle "
			  "steer point beside the nearest obstacle ahead") {
		PlanInput in;
		CHECK(infantery_pose(in, SoldierPose::Standing, SoldierPose::Crouching));
		CHECK(in.input(PlayerInputMap::Crouch) == 1.0f);
		CHECK(in.input(PlayerInputMap::Lie) == 0.0f);
		CHECK(infantery_pose(in, SoldierPose::Lying, SoldierPose::Standing));
		CHECK(in.input(PlayerInputMap::Crouch) == 0.0f);
		CHECK(in.input(PlayerInputMap::Lie) == 1.0f);
		CHECK(infantery_pose(in, SoldierPose::Crouching, SoldierPose::Crouching));
		CHECK(in.input(PlayerInputMap::Lie) == 0.0f);
		CHECK_FALSE(infantery_pose(in, SoldierPose::Swimming, SoldierPose::Standing));
		CHECK(heading_normal({ 0.0f, 1.0f }).x == 1.0f);

		Rig r;
		CHECK_FALSE(needs_update(r.bot, { 0.0f, 9.0f }, r.target_handle(), 0.5f));
		CHECK(needs_update(r.bot, { 0.0f, 0.0f }, r.target_handle(), 0.5f));
		CHECK_FALSE(needs_update(r.bot, { 0.0f, 0.0f }, kNoHandle, 0.5f));
		r.target.where = { 0.2f, 0.0f, 1.0f };
		r.bot.nav.listed = { r.target_handle() };
		InfantryObstacle found;
		CHECK_FALSE(
				update_infantry_move_to_pos_with_obstacles(r.bot, { 0.0f, 20.0f }, kNoHandle, found, nullptr, false));
		CHECK(found.handle == r.target_handle());
		CHECK(found.position.y == doctest::Approx(1.0f));
		CHECK(found.radius == doctest::Approx(0.5f));
		r.bot.nav.listed.clear();
		InfantryObstacle none;
		CHECK_FALSE(
				update_infantry_move_to_pos_with_obstacles(r.bot, { 0.0f, 20.0f }, kNoHandle, none, nullptr, false));
		CHECK(none.handle == kNoHandle);
	}

	TEST_CASE("BoatControl: the reset brakes a moving boat on a log curve and keeps the move open; the boat entries "
			  "steer through the action status and the turn circle") {
		Rig r;
		r.hull.legs.velocity = { 0.0f, 0.0f, 6.0f };
		EntryBoatResetControls reset;
		BAPAResetControls all(true, false, false, 0);
		bool ok = false;
		bool finished = true;
		CHECK(reset.execute(all, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(r.bot.controls.input(PlayerInputMap::Throttle) == doctest::Approx(-std::log10(55.0f)));
		r.hull.legs.velocity = { 0.0f, 0.0f, 0.5f };
		CHECK(reset.execute(all, r.bot, ok, finished));
		CHECK(finished);
		CHECK(r.bot.controls.input(PlayerInputMap::Throttle) == 0.0f);
		BAPAResetControls fire(PlayerInputMap::Fire, 0);
		r.bot.controls.set_input(PlayerInputMap::Fire, 1.0f);
		CHECK(reset.execute(fire, r.bot, ok, finished));
		CHECK(r.bot.controls.input(PlayerInputMap::Fire) == 0.0f);

		EntryBoatMoveTo move_entry;
		BAPAMoveToDirect move(r.bot, { 0.0f, 0.0f, 40.0f }, 5.0f, 1.0f, nullptr, 0u, 0);
		CHECK(move_entry.execute(move, r.bot, ok, finished));
		CHECK_FALSE(ok);
		r.bot.move = &r.context;
		r.memory.status = 1;
		CHECK(move_entry.execute(move, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(r.context.situation.desired_speed == doctest::Approx(40.0f));
		CHECK(move.previous_speed() == doctest::Approx(0.5f));
		EntryBoatMoveToObject object_entry;
		BAPAMoveToObjectDirect chase(r.bot, r.target_handle(), 30.0f, 5.0f, 1.0f, nullptr, 0u, 0);
		CHECK(object_entry.execute(chase, r.bot, ok, finished));
		CHECK(ok);
		CHECK(finished);

		EntryBoatMoveToDirection direction_entry;
		r.bot.controls.set_input_is_mapped(PlayerInputMap::Throttle, true);
		BAPAMoveToDirectionDirect turn(r.bot, { 30.0f, 0.0f, 30.0f }, { 1.0f, 0.0f, 0.0f }, 5.0f, 1.0f,
				std::make_unique<BAPConFalse>(), nullptr, 0u, 0);
		CHECK(direction_entry.execute(turn, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(turn.state().x == doctest::Approx(0.5f));
		CHECK(r.bot.controls.input(PlayerInputMap::Throttle) != 0.0f);
	}

	TEST_CASE("HeliControl: the height hold, the yaw turn, the reset and the Heli move entries on BF2's 3-D moves") {
		Rig r;
		r.hull.legs.velocity = {};
		PlanInput &in = r.bot.controls;
		CHECK(heli_goto_height(r.bot, 20.0f, {}));
		CHECK(in.input(PlayerInputMap::Throttle) == 1.0f);
		CHECK(heli_goto_height(r.bot, -20.0f, {}));
		CHECK(in.input(PlayerInputMap::Throttle) == 0.0f);
		CHECK(heli_turn_towards_direction(r.bot, { 1.0f, 0.0f, 0.0f }, {}) == doctest::Approx(90.0f));
		CHECK(in.input(PlayerInputMap::Yaw) == -1.0f);
		CHECK(heli_turn_towards_direction(r.bot, { 0.0f, 0.0f, 1.0f }, {}) == doctest::Approx(0.0f));
		in.set_input(PlayerInputMap::Throttle, 1.0f);
		in.set_input(PlayerInputMap::FlareFire, 1.0f);
		CHECK(heli_reset_controls(r.bot, true, false, true));
		CHECK(in.input(PlayerInputMap::Throttle) == 0.0f);
		CHECK(in.input(PlayerInputMap::FlareFire) == 0.0f);

		bool ok = false;
		bool finished = true;
		EntryHeliMoveTo move_entry;
		BAPAMoveTo3d move(r.bot, { 0.0f, 30.0f, 200.0f }, 30.0f, 5.0f, nullptr, 0u, 25.0f, 0);
		CHECK(move_entry.execute(move, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(in.input(PlayerInputMap::Throttle) == 1.0f);
		EntryHeliMoveToObject object_entry;
		BAPAMoveTo3dObject chase(
				r.bot, r.target_handle(), 1.0f, 30.0f, 5.0f, 25.0f, std::make_unique<BAPConTrue>(), 0u, 0);
		CHECK(object_entry.execute(chase, r.bot, ok, finished));
		CHECK(ok);
		CHECK(finished);
		EntryHeliMoveAwayFromObject away_entry;
		BAPAMoveAwayFrom3dObject near(r.bot, r.target_handle(), 40.0f, nullptr, 0u, 0);
		CHECK(away_entry.execute(near, r.bot, ok, finished));
		CHECK_FALSE(finished);
		BAPAMoveAwayFrom3dObject far(r.bot, r.target_handle(), 5.0f, nullptr, 0u, 0);
		CHECK(away_entry.execute(far, r.bot, ok, finished));
		CHECK(finished);
		EntryHeliMoveToDirection direction_entry;
		BAPAMoveTo3dDirection ahead(50.0f, 30.0f, 5.0f, nullptr, 0u, 40.0f, 0);
		CHECK(direction_entry.execute(ahead, r.bot, ok, finished));
		CHECK(ok);
		EntryHeliResetControls reset;
		BAPAResetControls all(true, true, true, 0);
		CHECK(reset.execute(all, r.bot, ok, finished));
		CHECK(ok);
		CHECK(finished);
	}

	TEST_CASE("EntryHeliAimAt: the Heli interpreter's aim entry keeps the hull frame, the speed and the steering it "
			  "flew, fails on a lost target and takes a point aim as a ground target") {
		const BAPInterpreter &heli = vehicle_interpreter(PlanVehicle::Heli);
		CHECK(dynamic_cast<const EntryHeliAimAt *>(heli.entry(BAPStatementType::AimAt, BotLodLevel::Full)) != nullptr);
		Rig r;
		r.hull.where = { 0.0f, 40.0f, 0.0f };
		r.hull.transform.trans = r.hull.where;
		r.target.where = { 30.0f, 0.0f, 60.0f };
		r.target.transform.trans = r.target.where;
		const EntryHeliAimAt entry;
		bool ok = false;
		bool finished = true;
		BAPAAimAtObject3d aim(r.bot, r.target_handle(), {}, std::make_unique<BAPConFalse>(), 0u, 0, 30.0f, 0.0f);
		CHECK(entry.execute(aim, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(aim.previous_velocity.x == r.hull.legs.velocity.x);
		CHECK(aim.errors[3] == doctest::Approx(40.0f));
		CHECK(aim.facing.z == doctest::Approx(1.0f));
		CHECK(aim.right.x == doctest::Approx(1.0f));
		CHECK(aim.up.y == doctest::Approx(1.0f));
		CHECK(std::sqrt(aim.previous_steer.x * aim.previous_steer.x + aim.previous_steer.y * aim.previous_steer.y +
					  aim.previous_steer.z * aim.previous_steer.z) == doctest::Approx(1.0f));
		CHECK(aim.previous_steer.x > 0.0f);

		BAPAAimAtObject3d lost(r.bot, 0x7FFFu, {}, std::make_unique<BAPConFalse>(), 0u, 0, 30.0f, 0.0f);
		CHECK(entry.execute(lost, r.bot, ok, finished));
		CHECK_FALSE(ok);
		CHECK(finished);
		CHECK(lost.errors[0] == doctest::Approx(3.1415927f));

		BAPAAimAtPoint3d point(r.bot, { -30.0f, 0.0f, 60.0f }, {}, std::make_unique<BAPConTrue>(), 0u, 0, 30.0f, 0.0f);
		CHECK(entry.execute(point, r.bot, ok, finished));
		CHECK(ok);
		CHECK(finished);
		CHECK(point.previous_steer.x < 0.0f);
	}

	TEST_CASE("PlaneControl and the Plane entries: the steering towards a direction, the take-off point, the reset on "
			  "the ground, the move, object, direction, aim and roll entries on BF2's 3-D statements") {
		Rig r;
		const AiObjectControlInfo &controls = r.hull.controls;
		PlanInput &in = r.bot.controls;
		r.hull.legs.velocity = { 0.0f, 0.0f, 43.0f };
		CHECK(plane_towards_direction({ 1.0f, 0.0f, 0.0f }, in, r.hull.transform, 0.0f, 50.0f, false,
				*plan_information(r.bot, r.bot.equipment)->mobile(), controls, 1.0f, 43.0f, false));
		CHECK(in.input(PlayerInputMap::Throttle) == 1.0f);
		CHECK(in.input(PlayerInputMap::Pitch) == 0.0f);
		CHECK(in.input(PlayerInputMap::Roll) == doctest::Approx(1.0f));
		CHECK(in.input(PlayerInputMap::Yaw) == doctest::Approx(1.0f));
		CHECK(plane_towards_direction({ 0.02f, 0.0f, 1.0f }, in, r.hull.transform, 0.0f, 50.0f, false,
				*plan_information(r.bot, r.bot.equipment)->mobile(), controls, 1.0f, 43.0f, false));
		CHECK(in.input(PlayerInputMap::Yaw) == doctest::Approx(0.15f));

		const BAPInterpreter &plane = vehicle_interpreter(PlanVehicle::Plane);
		constexpr BotLodLevel full = BotLodLevel::Full;
		CHECK(dynamic_cast<const EntryPlaneMoveTo *>(plane.entry(BAPStatementType::MoveTo, full)) != nullptr);
		CHECK(dynamic_cast<const EntryPlaneMoveToDirection *>(plane.entry(BAPStatementType::MoveToDirection, full)) !=
				nullptr);
		CHECK(dynamic_cast<const EntryPlaneMoveToObject *>(plane.entry(BAPStatementType::MoveToObject, full)) !=
				nullptr);
		CHECK(dynamic_cast<const EntryPlaneAimAt *>(plane.entry(BAPStatementType::AimAt, full)) != nullptr);
		CHECK(dynamic_cast<const EntryPlaneResetControls *>(plane.entry(BAPStatementType::ResetControls, full)) !=
				nullptr);
		CHECK(plane.entry(BAPStatementType::Roll3d, full) == nullptr);

		bool ok = false;
		bool finished = true;
		const Information &self = *plan_information(r.bot, r.bot.equipment);
		in.clear();
		in.set_input(PlayerInputMap::Throttle, 1.0f);
		in.set_input(PlayerInputMap::Fire, 1.0f);
		in.set_input(PlayerInputMap::WeaponSelect9, 1.0f);
		r.hull.legs.velocity = {};
		CHECK(plane_reset_controls(r.bot, self, in, true, false, true));
		CHECK(in.input(PlayerInputMap::Throttle) == 0.0f);
		CHECK(in.input(PlayerInputMap::Fire) == 0.0f);
		CHECK(in.input(PlayerInputMap::WeaponSelect9) == 0.0f);
		in.set_input(PlayerInputMap::Throttle, 1.0f);
		r.bot.airborne = true;
		CHECK(plane_reset_controls(r.bot, self, in, true, false, false));
		CHECK(in.input(PlayerInputMap::Throttle) == 1.0f);
		r.bot.airborne = false;

		r.hull.legs.velocity = { 0.0f, 0.0f, 43.0f };
		EntryPlaneMoveTo move_entry;
		BAPAMoveTo3d move(r.bot, { 0.0f, 300.0f, 2000.0f }, 60.0f, 60.0f, nullptr, 0u, 50.0f, 0);
		CHECK(move_entry.execute(move, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(r.bot.take_offs_set == 1);
		CHECK(r.bot.take_off.y == doctest::Approx(200.0f));
		CHECK(r.bot.take_off.z == doctest::Approx(500.0f));
		CHECK(move_entry.execute(move, r.bot, ok, finished));
		CHECK(r.bot.take_offs_set == 1);
		CHECK(move.forward().z == doctest::Approx(1.0f));
		CHECK(move.previous_height() == 0.0f);

		r.bot.airborne = true;
		EntryPlaneMoveToObject object_entry;
		BAPAMoveTo3dObject chase(
				r.bot, r.target_handle(), 0.5f, 60.0f, 30.0f, 50.0f, std::make_unique<BAPConFalse>(), 0u, 0);
		CHECK(object_entry.execute(chase, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(chase.right().z == doctest::Approx(1.0f));
		CHECK(chase.forward().x == doctest::Approx(1.0f));
		BAPAMoveTo3dObject gone(r.bot, 0x7FFFu, 0.5f, 60.0f, 30.0f, 50.0f, std::make_unique<BAPConFalse>(), 0u, 0);
		CHECK(object_entry.execute(gone, r.bot, ok, finished));
		CHECK_FALSE(ok);

		EntryPlaneMoveToDirection direction_entry;
		BAPAMoveTo3dDirection heading({ 0.0f, 100.0f, 400.0f }, 60.0f, 60.0f, { 1.0f, 0.0f, 0.0f },
				std::make_unique<BAPConFalse>(), 0u, 120.0f, 0);
		in.clear();
		CHECK(direction_entry.execute(heading, r.bot, ok, finished));
		CHECK(ok);
		CHECK(in.input(PlayerInputMap::Throttle) == 1.0f);
		CHECK(heading.forward().z == doctest::Approx(1.0f));

		EntryPlaneAimAt aim_entry;
		BAPAAimAtPoint3d point(r.bot, { 0.0f, 0.0f, 100.0f }, {}, std::make_unique<BAPConFalse>(), 0u, 0, 50.0f, 0.0f);
		CHECK(aim_entry.execute(point, r.bot, ok, finished));
		CHECK_FALSE(ok);
		CHECK(point.errors[0] == doctest::Approx(3.1415927f));
		BAPAAimAtObject3d aim(r.bot, r.target_handle(), {}, std::make_unique<BAPConFalse>(), 0u, 0, 50.0f, 0.0f);
		CHECK(aim_entry.execute(aim, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(aim.previous_velocity.z == doctest::Approx(43.0f));
		BAPAAimAtObject3d done(r.bot, r.target_handle(), {}, std::make_unique<BAPConTrue>(), 0u, 0, 50.0f, 0.0f);
		CHECK(aim_entry.execute(done, r.bot, ok, finished));
		CHECK(ok);
		CHECK(finished);

		EntryPlaneResetControls reset;
		BAPAResetControls fire(PlayerInputMap::Fire, 0);
		in.set_input(PlayerInputMap::Fire, 1.0f);
		CHECK(reset.execute(fire, r.bot, ok, finished));
		CHECK(in.input(PlayerInputMap::Fire) == 0.0f);

		EntryPlaneRoll roll_entry;
		BAPARoll3d roll(r.bot, 1, 1.0f, 60.0f, std::make_unique<BAPConFalse>(), 0u, 0);
		r.hull.where.y = 12.0f;
		CHECK(roll_entry.execute(roll, r.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(roll.previous_y == doctest::Approx(12.0f));
		CHECK(roll.forward.z == doctest::Approx(1.0f));
		CHECK(in.input(PlayerInputMap::Throttle) == 1.0f);
	}
}
