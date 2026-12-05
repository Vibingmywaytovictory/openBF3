#include <doctest/doctest.h>

#include "ai_bot_fake.h"
#include "ai_knowledge_fakes.h"
#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/flow_control.h"
#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/ai_world.h"
#include "bf3/ai/bot/bot_senses.h"
#include "bf3/ai/bot/bot_sub_objects.h"
#include "bf3/ai/bot/cover_detection.h"
#include "bf3/ai/bot/sensed_object.h"
#include "bf3/ai/bot/sensing_agent.h"
#include "bf3/ai/interpreter/bap_interpreter.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/main/collision_handler.h"

#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <vector>

using namespace bf3;
using namespace bf3::ai;
using bf3::ai::test::FakeArmament;
using bf3::ai::test::FakeControlInfo;
using bf3::ai::test::FakeMobile;
using bf3::ai::test::FakeObject;
using bf3::ai::test::FakePhysical;
using bf3::ai::test::FakeUnit;
using bf3::ai::test::Knowledge;

namespace {

constexpr uint32_t kSoldierType = 1u << uint32_t(InformationType::Soldier);

struct Soldier final : AiObject {
	std::string label = "soldier";
	FakePhysical body;
	FakeUnit squad_unit;
	FakeMobile legs;
	FakeArmament arms;
	FakeControlInfo controls;
	bool with_controls = true;
	Vec3 where{};
	Transform transform;
	int team = 1;
	float radius = 0.5f;
	std::map<int, uint32_t> handles;

	const std::string &name() const override { return label; }
	const std::string &ai_name() const override { return label; }
	const std::string &object_type_name() const override { return label; }
	AiObjectArmament *armament() const override { return const_cast<FakeArmament *>(&arms); }
	AiObjectCover *cover() const override { return nullptr; }
	AiObjectMobile *mobile() const override { return const_cast<FakeMobile *>(&legs); }
	AiObjectPhysical *physical() const override { return const_cast<FakePhysical *>(&body); }
	AiObjectUnit *unit() const override { return const_cast<FakeUnit *>(&squad_unit); }
	AiObjectControlInfo *control_info() const override {
		return with_controls ? const_cast<FakeControlInfo *>(&controls) : nullptr;
	}
	uint32_t information(int p_side) const override {
		const auto found = handles.find(p_side);
		return found != handles.end() ? found->second : kNoHandle;
	}
	const Vec3 &position() const override { return where; }
	const Transform &transformation() const override { return transform; }
	uint32_t object_id() const override { return 9; }
	SoldierPose soldier_pose() const override { return SoldierPose::Standing; }
	int kit_type() const override { return 0; }
	bool is_primary() const override { return true; }
	AiObject *primary_object() const override { return const_cast<Soldier *>(this); }
	AiObject *secondary_object(int &r_iterator) const override {
		r_iterator = -1;
		return nullptr;
	}
	AiObject *first_secondary_object(int &r_iterator) const override {
		r_iterator = -1;
		return nullptr;
	}
	int first_secondary_object_iterator() const override { return -1; }
	int side() const override { return team; }
	bool object_spawner_holding() const override { return false; }
	AiObject *object_spawner() const override { return nullptr; }
	bool is_root_object() const override { return true; }
	int player_id() const override { return 4; }
	bool is_of_type(InformationType p_type) const override { return p_type == InformationType::Soldier; }
	float bounding_radius() const override { return radius; }
};

struct Owner final : SensesOwner {
	int team = 1;
	uint32_t equipment = kNoHandle;
	Transform camera;
	float view = 200.0f;
	double last_fire = -100.0;
	int quad_seen = 0;
	int sensed_new = 0;
	int new_enemies = 0;
	int side() const override { return team; }
	uint32_t sense_equipment() const override { return equipment; }
	bool sense_camera(Transform &r_camera) const override {
		r_camera = camera;
		return true;
	}
	float sense_view_distance() const override { return view; }
	double time_of_last_fire() const override { return last_fire; }
	int requested_soldier_pose() const override { return int(SoldierPose::Standing); }
	uint32_t firing_target() const override { return kNoHandle; }
	void set_pose_status(int, uint32_t, bool, bool) override {}
	bool going_for_flag() const override { return false; }
	void set_seen_new_enemy(const Information &) override { ++new_enemies; }
	void set_quad_seen() override { ++quad_seen; }
	void set_sensed_new_object() override { ++sensed_new; }
};

struct Environment final : AiObjectEnvironment, SenseWorld {
	std::vector<AiObject *> objects;
	bool blocked = false;
	int rays = 0;
	std::map<const AiObject *, BotSenses *> senses;
	int grid_adds = 0;

	void world_player_ids(std::vector<int> &) const override {}
	AiObject *player_object(int) const override { return nullptr; }
	bool collide_line_with_world(const Vec3 &, const Vec3 &, Vec3 *) const override { return blocked; }
	void world_player_occupied_objects(
			std::vector<AiObject *> &r_out, const AiObjectPredicate *p_filter) const override {
		for (AiObject *const o : objects) {
			if (p_filter == nullptr || p_filter->predicate(*o)) {
				r_out.push_back(o);
			}
		}
	}
	bool collide_line_with_world(const Vec3 &, const Vec3 &, std::span<const AiObject *const>, bool, float, bool,
			bool &r_hit) const override {
		++const_cast<Environment *>(this)->rays;
		r_hit = true;
		return blocked;
	}
	void pick_random_sense_position(Vec3 &r_position, Vec3 &r_local, const Vec3 &, const AiObject &p_object) override {
		r_position = p_object.position();
		r_local = {};
	}
	bool pick_soldier_random_sense_position(
			Vec3 &r_position, Vec3 &r_local, const AiObject &p_object, uint32_t &) override {
		r_position = p_object.position();
		r_local = { 0.0f, 1.6f, 0.0f };
		return true;
	}
	bool soldier_sense_position(Vec3 &r_position, Vec3 &r_local, const AiObject &p_object, uint32_t) override {
		r_position = p_object.position();
		r_local = { 0.0f, 1.6f, 0.0f };
		return true;
	}
	uint32_t force_information(AiObject &r_object, int p_side, bool) override { return r_object.information(p_side); }
	BotSenses *senses_of(const AiObject &p_object) const override {
		const auto found = senses.find(&p_object);
		return found != senses.end() ? found->second : nullptr;
	}
	bool is_active_bot(const AiObject &) const override { return false; }
	void add_information_to_grid(const AiObject &, int) override { ++grid_adds; }
};

struct LookBot final : PlanBot {
	const InformationManager *known = nullptr;
	uint32_t equipment = kNoHandle;
	Transform view;
	bool has_view = true;
	PlanInput controls;
	std::array<uint64_t, kBAPStatementTypeCount> dispatched{};
	const PlanInterpreter &plan_interpreter() const override { return infantry_interpreter(); }
	bool is_just_spawned() override { return false; }
	BotLodLevel lod_level() const override { return BotLodLevel::Full; }
	double game_time() const override { return 2.5; }
	InfantryBody *infantry() override { return nullptr; }
	uint32_t current_equipment() const override { return equipment; }
	const InformationManager *information() const override { return known; }
	PlanInput *input() override { return &controls; }
	const Transform *camera() const override { return has_view ? &view : nullptr; }
	void entry_dispatched(BAPStatementType p_type) override { ++dispatched[size_t(p_type)]; }
};

struct Looker final : SensingBot {
	bool down = false;
	float throttle = 0.0f;
	float yaw = 0.0f;
	mutable SensingAgentPatterns patterns;
	LookBot plan_bot;
	Looker() { patterns.add_pattern(0, patterns.soldier()); }
	bool man_down() const override { return down; }
	bool is_fire_allowed() const override { return true; }
	float bound_input(PlayerInputMap p_input) const override {
		return p_input == PlayerInputMap::Throttle ? throttle : p_input == PlayerInputMap::Yaw ? yaw : 0.0f;
	}
	SensingAgentPatterns &sensing_patterns() const override { return patterns; }
	PlanBot &sensing_plan_bot() override { return plan_bot; }
};

BAPALookInDir *soldier_look(const BAPStatement *p_plan) {
	const auto *parallel = dynamic_cast<const BAPCombinerParallel *>(p_plan);
	const BAPStatement *look = parallel != nullptr && parallel->size() == 2 ? &parallel->statement(0) : nullptr;
	return dynamic_cast<BAPALookInDir *>(const_cast<BAPStatement *>(look));
}

struct Scene {
	Knowledge k;
	Soldier self;
	Soldier enemy;
	Environment env;
	Owner owner;
	AIRandom random{ AIRandom::seed_for(5, 1) };
	std::unique_ptr<BotSenses> senses;
	uint32_t enemy_info = kNoHandle;

	Scene() {
		k.timer.step = 0.0;
		random.init();
		self.team = 1;
		enemy.team = 2;
		enemy.where = { 0.0f, 0.0f, 30.0f };
		const uint32_t own = k.factory.request_information_real(kNoHandle, &self, kSoldierType, 0.5f, k.timer.tick, 0);
		self.handles[1] = own;
		k.factory.request_information_plug_in(own, PlugInRequest::Physical, true);
		k.factory.request_information_plug_in(own, PlugInRequest::Mobile, true);
		k.factory.request_information_plug_in(own, PlugInRequest::Armament, true);
		k.factory.request_information_plug_in(own, PlugInRequest::ControlInfo, true);
		enemy_info =
				k.factory.request_information_known(kNoHandle, &enemy, kSoldierType, k.timer.tick, 10.0f, 0.5f, 0, 1);
		enemy.handles[1] = enemy_info;
		k.factory.request_information_plug_in(enemy_info, PlugInRequest::Physical, false);
		k.factory.request_information_plug_in(enemy_info, PlugInRequest::Mobile, false);
		k.factory.request_information_plug_in(enemy_info, PlugInRequest::Unit, false);
		owner.equipment = own;
		env.objects = { &self, &enemy };
		SenseServices services;
		services.information = &k.information;
		services.timer = &k.timer;
		services.objects = &env;
		services.world = &env;
		services.random = &random;
		senses = std::make_unique<BotSenses>(owner, services);
		env.senses[&self] = senses.get();
	}

	void advance(double p_seconds) { k.timer.tick += sim::Tick(std::llround(p_seconds * 60.0)); }
	Information &enemy_known() { return *k.information.information(enemy_info); }
};

}

TEST_SUITE("ai-senses") {
	TEST_CASE("SensingAgent: a position's two quadrants round the camera, the quadrant in focus, and a quadrant plan "
			  "on the seen enemy's quadrant that holds until the period runs out") {
		Scene s;
		s.k.factory.request_information_plug_in(s.owner.equipment, PlugInRequest::Unit, true);
		Looker bot;
		bot.plan_bot.known = &s.k.information;
		bot.plan_bot.equipment = s.owner.equipment;
		SenseServices services = s.senses->services();
		SensingAgent agent(s.owner, bot, *s.senses, services);
		CHECK(agent.current_period() >= 0.5f);
		CHECK(agent.current_period() < 1.0f);
		int q[2] = { -1, -1 };
		REQUIRE(agent.compute_quadrants_from_position({ 0.0f, 0.0f, 30.0f }, q));
		CHECK((q[0] == 0 && q[1] == 4));
		REQUIRE(agent.compute_quadrants_from_position({ 30.0f, 0.0f, 0.0f }, q));
		CHECK((q[0] == 1 && q[1] == 4));
		REQUIRE(agent.compute_quadrants_from_position({ 0.0f, 0.0f, -30.0f }, q));
		CHECK((q[0] == 2 && q[1] == 5));
		CHECK_FALSE(agent.compute_quadrants_from_position({ 0.0f, 5.0f, 0.0f }, q));
		CHECK(agent.quad_in_focus(0));
		CHECK_FALSE(agent.quad_in_focus(4));
		CHECK(agent.is_forward(0, { 0.0f, 1.0f }));
		CHECK_FALSE(agent.is_forward(4, { 0.0f, 1.0f }));
		CHECK(agent.is_behind(4, { 0.0f, 1.0f }));

		s.senses->see(1.0);
		agent.update();
		REQUIRE(agent.plan() != nullptr);
		CHECK(agent.quadrant_plan());
		CHECK(agent.focus_quadrant() == 0);
		REQUIRE(agent.sensed_focus().size() == 1);
		CHECK(agent.plans_built() == 1);
		BAPALookInDir *const look = soldier_look(agent.plan());
		REQUIRE(look != nullptr);
		bool direction_ok = false;
		CHECK(look->look_direction(direction_ok).z == doctest::Approx(1.0f));
		CHECK(agent.current_period() >= 1.5f);
		CHECK(agent.current_period() < 2.0f);
		agent.execute_plan();
		CHECK(bot.plan_bot.dispatched[size_t(BAPStatementType::LookAt)] == 1);
		CHECK_FALSE(agent.plan_invalid());
		agent.update();
		CHECK(agent.plans_built() == 1);
		s.advance(4.0);
		agent.update();
		CHECK(agent.plans_built() == 1);
		CHECK(agent.plan() != nullptr);

		agent.set_sensed_new_object();
		agent.update();
		CHECK(agent.plans_built() == 2);
		agent.set_quad_seen();
		CHECK(agent.quadrant_weights()[0] == 0.0f);
		bot.down = true;
		agent.set_sensed_new_object();
		agent.update();
		CHECK(agent.plans_built() == 2);
	}

	TEST_CASE(
			"SensingAgent patterns: the soldier's look in parallel with the merged inputs, the turret's 5 degree look "
			"that keeps its own plan, the mouse free-look's held MouseLook and the null pattern's look reset") {
		Scene s;
		s.k.factory.request_information_plug_in(s.owner.equipment, PlugInRequest::Unit, true);
		Looker bot;
		bot.plan_bot.known = &s.k.information;
		bot.plan_bot.equipment = s.owner.equipment;
		SensingAgentPatterns &patterns = bot.patterns;
		patterns.add_pattern(1, patterns.turret());
		patterns.add_pattern(3, patterns.mouse_free_look());
		patterns.set_null_pattern(&patterns.null());
		SensingAgent agent(s.owner, bot, *s.senses, s.senses->services());
		CHECK(patterns.soldier().id() == 0);
		CHECK(patterns.turret().id() == 1);
		CHECK(patterns.mouse_free_look().id() == 2);
		CHECK(patterns.pattern(0) == &patterns.soldier());
		CHECK(patterns.pattern(2) == nullptr);
		const Vec3 ahead{ 0.0f, 0.0f, 1.0f };
		const uint64_t look_controls = s.self.controls.look_controls();

		agent.bap_context().add(1.0f);
		agent.create_dir_plan(ahead, patterns.soldier());
		CHECK(agent.bap_context().size() == 0u);
		const auto *soldier = dynamic_cast<const BAPCombinerParallel *>(agent.plan());
		REQUIRE(soldier != nullptr);
		CHECK(soldier->pattern_id() == 0);
		REQUIRE(soldier->size() == 2u);
		const auto *look = dynamic_cast<const BAPALookInDir *>(&soldier->statement(0));
		REQUIRE(look != nullptr);
		CHECK(look->look_speed() == 0.0f);
		CHECK(look->controls() == look_controls);
		CHECK(look->end_condition().condition_type() == BAPConditionType::False);
		CHECK(soldier->statement(1).id() == BAPStatementType::MergeSoldierInputs);
		const BAPStatement *const first = agent.plan();
		agent.create_dir_plan(ahead, patterns.soldier());
		CHECK(agent.plan() != first);
		CHECK(agent.plans_built() == 2);
		agent.execute_plan();
		CHECK(bot.plan_bot.dispatched[size_t(BAPStatementType::LookAt)] == 1);
		CHECK_FALSE(agent.plan_invalid());

		agent.create_dir_plan(ahead, patterns.turret());
		const auto *turret = dynamic_cast<const BAPALookInDir *>(agent.plan());
		REQUIRE(turret != nullptr);
		CHECK(turret->pattern_id() == 1);
		CHECK(turret->look_speed() == doctest::Approx(0.08726646f));
		CHECK(turret->controls() == look_controls);
		const BAPStatement *const kept = agent.plan();
		agent.create_dir_plan({ 1.0f, 0.0f, 0.0f }, patterns.turret());
		CHECK(agent.plan() == kept);
		CHECK(agent.plans_built() == 3);

		agent.create_dir_plan(ahead, patterns.mouse_free_look());
		const auto *free_look = dynamic_cast<const BAPCombinerParallel *>(agent.plan());
		REQUIRE(free_look != nullptr);
		REQUIRE(free_look->size() == 2u);
		const auto *held = dynamic_cast<const BAPATriggerContinously *>(&free_look->statement(0));
		REQUIRE(held != nullptr);
		CHECK(held->input() == PlayerInputMap::MouseLook);
		CHECK(held->controls() == kMouseLookControls);
		CHECK(held->end_time() == doctest::Approx(2.5));
		CHECK(held->start_condition().condition_type() == BAPConditionType::True);
		const auto *free_dir = dynamic_cast<const BAPALookInDir *>(&free_look->statement(1));
		REQUIRE(free_dir != nullptr);
		CHECK(free_dir->look_speed() == doctest::Approx(0.08726646f));

		agent.create_null_plan();
		const auto *reset = dynamic_cast<const BAPAResetControls *>(agent.plan());
		REQUIRE(reset != nullptr);
		CHECK_FALSE(reset->move());
		CHECK(reset->look());
		CHECK_FALSE(reset->trigger());
		CHECK(agent.plans_built() == 5);

		s.self.controls.camera.trans = { 2.0f, 1.6f, 4.0f };
		const Vec3 seen = s.enemy_known().position();
		Vec3 toward{ seen.x - 2.0f, seen.y - 1.6f, seen.z - 4.0f };
		normalize(toward);
		const auto looks_at_target = [&](const BAPStatement *p_look) {
			auto *at = dynamic_cast<BAPALookAtObject *>(const_cast<BAPStatement *>(p_look));
			REQUIRE(at != nullptr);
			bool ok = false;
			const Vec3 direction = at->look_direction(ok);
			CHECK(ok);
			CHECK(direction.x == doctest::Approx(toward.x));
			CHECK(direction.y == doctest::Approx(toward.y));
			CHECK(direction.z == doctest::Approx(toward.z));
		};
		agent.delete_plan();
		const std::unique_ptr<BAPStatement> soldier_at =
				patterns.soldier().create_plan(agent, bot.plan_bot, s.enemy_info);
		const auto *soldier_parallel = dynamic_cast<const BAPCombinerParallel *>(soldier_at.get());
		REQUIRE(soldier_parallel != nullptr);
		REQUIRE(soldier_parallel->size() == 2u);
		looks_at_target(&soldier_parallel->statement(0));
		const std::unique_ptr<BAPStatement> turret_at =
				patterns.turret().create_plan(agent, bot.plan_bot, s.enemy_info);
		REQUIRE(turret_at != nullptr);
		CHECK(turret_at->pattern_id() == patterns.turret().id());
		looks_at_target(turret_at.get());
		const std::unique_ptr<BAPStatement> free_at =
				patterns.mouse_free_look().create_plan(agent, bot.plan_bot, s.enemy_info);
		const auto *free_parallel = dynamic_cast<const BAPCombinerParallel *>(free_at.get());
		REQUIRE(free_parallel != nullptr);
		REQUIRE(free_parallel->size() == 2u);
		looks_at_target(&free_parallel->statement(1));

		s.self.with_controls = false;
		agent.delete_plan();
		agent.create_dir_plan(ahead, patterns.soldier());
		CHECK(agent.plan() == nullptr);
		agent.create_dir_plan(ahead, patterns.turret());
		CHECK(agent.plan() == nullptr);
		agent.create_null_plan();
		CHECK(agent.plan() != nullptr);
	}
	TEST_CASE("SensedObject: a seen record is SEEN, a heard one "
			  "HEARD|INDIRECT|HEARD_NOW, a sided one SIDED; the last sense is SEEN and no attack is known") {
		const SensedObject seen(3, true, false);
		CHECK(seen.flags == kSenseSeen);
		CHECK(seen.last_sense == int(kSenseSeen));
		CHECK(seen.last_attack_time == -1000.0);
		CHECK_FALSE(seen.has_contact);
		const SensedObject heard(4, false, true);
		CHECK(heard.flags == (kSenseHeard | kSenseSided | kSenseIndirect | kSenseHeardNow));
		SensedObject marked(5, true, true);
		marked.set(kSenseFlag40);
		CHECK(marked.flags == (kSenseSeen | kSenseSided | kSenseFlag40));
		CHECK(marked.last_sense == int(kSenseFlag40));
	}

	TEST_CASE("FireCorrectionData: a new target arms the correction, clears the correction vector and names the "
			  "target's object") {
		Knowledge k;
		FakeObject target;
		const uint32_t handle = k.soldier(target, 2);
		FireCorrectionData data;
		data.correction = { 1.0f, 2.0f, 3.0f };
		data.needs_correction = false;
		data.target_new = false;
		data.new_target(handle, k.information);
		CHECK(data.needs_correction);
		CHECK(data.target_new);
		CHECK(data.correction_shot_out);
		CHECK(data.miss_time == -1.0);
		CHECK(data.correction.x == 0.0f);
		CHECK(data.shot_target == &target);
		data.new_target(kNoHandle, k.information);
		CHECK(data.shot_target == nullptr);
	}

	TEST_CASE("BotSenses::see: an enemy in the frustum with a clear ray becomes a seen record with a contact; the "
			  "scan, sort and test states end in the done state, which marks the quadrants seen next call") {
		Scene s;
		s.senses->see(1.0);
		CHECK(s.senses->see_state() == 3);
		REQUIRE(s.senses->sensed_object(s.enemy_info) != nullptr);
		const SensedObject &o = *s.senses->sensed_object(s.enemy_info);
		CHECK((o.flags & kSenseSeen) != 0);
		CHECK((o.flags & kSenseIndirect) == 0);
		CHECK(o.has_contact);
		CHECK(s.enemy_known().has_contact());
		CHECK(s.owner.new_enemies == 1);
		CHECK(s.senses->seen_count() == 1);
		CHECK(s.env.grid_adds >= 1);
		s.senses->see(1.0);
		CHECK(s.owner.quad_seen == 1);
	}

	TEST_CASE("BotSenses::see: a blocked ray, an enemy behind the camera or beyond the view distance is not seen") {
		Scene blocked;
		blocked.env.blocked = true;
		blocked.senses->see(1.0);
		CHECK(blocked.senses->sensed_objects().empty());
		CHECK(blocked.env.rays == 1);
		Scene behind;
		behind.enemy.where = { 0.0f, 0.0f, -30.0f };
		behind.senses->see(1.0);
		CHECK(behind.senses->sensed_objects().empty());
		CHECK(behind.env.rays == 0);
		Scene close;
		close.enemy.where = { 0.0f, 0.0f, -1.0f };
		close.senses->see(1.0);
		CHECK(close.senses->sensed_objects().size() == 1);
		Scene far;
		far.owner.view = 20.0f;
		far.senses->see(1.0);
		CHECK(far.senses->sensed_objects().empty());
	}

	TEST_CASE("BotSenses::updateSeeing: a lost enemy turns indirect, drops its contact after 2 s and is forgotten "
			  "after 60 s; seen again it is direct") {
		Scene s;
		s.senses->see(1.0);
		REQUIRE(s.senses->seen_count() == 1);
		s.env.blocked = true;
		s.advance(0.5);
		s.senses->update_seeing(1.0);
		const SensedObject *o = s.senses->sensed_object(s.enemy_info);
		REQUIRE(o != nullptr);
		CHECK((o->flags & kSenseIndirect) != 0);
		CHECK(o->has_contact);
		s.advance(2.5);
		s.senses->update_seeing(1.0);
		CHECK_FALSE(o->has_contact);
		CHECK_FALSE(s.enemy_known().has_contact());
		s.env.blocked = false;
		s.advance(1.0);
		s.senses->update_seeing(1.0);
		CHECK((o->flags & kSenseIndirect) == 0);
		CHECK(o->has_contact);
		s.env.blocked = true;
		s.senses->update_seeing(1.0);
		s.advance(61.0);
		s.senses->update_seeing(1.0);
		CHECK(s.senses->sensed_objects().empty());
		CHECK(s.senses->seen_count() == 0);
	}

	TEST_CASE("BotSenses: hearing needs 1.5 s since the bot's own shot and the sound radius; a heard record expires "
			  "after 30 s unheard") {
		Scene s;
		s.enemy.where = { 0.0f, 0.0f, -5.0f };
		s.enemy_known().set_time(s.k.timer.tick);
		s.owner.last_fire = game_time(&s.k.timer) - 1.0;
		s.senses->event_heard_object(s.enemy_info);
		CHECK(s.senses->sensed_objects().empty());
		s.owner.last_fire = -100.0;
		s.senses->event_heard_object(s.enemy_info);
		REQUIRE(s.senses->sensed_object(s.enemy_info) != nullptr);
		CHECK((s.senses->sensed_object(s.enemy_info)->flags & kSenseHeard) != 0);
		CHECK(s.senses->heard_count() == 1);
		CHECK(s.owner.sensed_new == 1);
		s.enemy.where = { 0.0f, 0.0f, -50.0f };
		s.advance(1.0);
		s.senses->update_hearing(1.0);
		CHECK(s.senses->heard_count() == 1);
		s.advance(29.0);
		s.senses->update_hearing(1.0);
		CHECK(s.senses->heard_count() == 1);
		s.advance(2.0);
		s.senses->update_hearing(1.0);
		CHECK(s.senses->heard_count() == 0);
		CHECK(s.senses->sensed_objects().empty());
	}

	TEST_CASE("BotSenses: a shot from an enemy is incoming fire, its shooter an attacker and seen; old shots age out") {
		Scene s;
		const std::array<float, kBattleStrengthCount> strengths{ 2.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		s.senses->event_projectile(
				std::make_unique<FireObject>(s.enemy.where, Vec3{}, strengths, true, s.k.timer.tick, 30.0f),
				s.enemy_info);
		CHECK(s.senses->seen_count() == 1);
		REQUIRE(s.senses->sensed_object(s.enemy_info) != nullptr);
		CHECK((s.senses->sensed_object(s.enemy_info)->flags & kSenseIndirect) != 0);
		s.senses->update_fire_objects(1.0);
		CHECK(s.senses->incoming_fire_total_strength() > 0.0f);
		CHECK(s.senses->attacker_strength() > 0.0f);
		double when = 0.0;
		CHECK(s.senses->is_attacking(s.enemy_info, when));
		s.advance(20.0);
		s.senses->update_fire_objects(1.0);
		CHECK(s.senses->is_attacking(s.enemy_info, when));
		CHECK(s.senses->incoming_fire().size() == 1);
		s.advance(11.0);
		s.senses->update_fire_objects(1.0);
		CHECK_FALSE(s.senses->is_attacking(s.enemy_info, when));
		CHECK(when == -1000.0);
		CHECK(s.senses->incoming_fire().size() == 1);
		s.senses->update_fire_objects(1.0);
		CHECK(s.senses->incoming_fire().empty());
	}

	TEST_CASE("AIVectorMath::objFireLineDist (OpenBF2 @c47317b): the distance to the segment's nearer end before or "
			  "past it, square to it between, and 0 for a segment shorter than 0.001") {
		const Vec3 from{ 0.0f, 0.0f, 0.0f };
		const Vec3 to{ 0.0f, 0.0f, 10.0f };
		CHECK(obj_fire_line_dist({ 3.0f, 0.0f, 5.0f }, from, to) == doctest::Approx(3.0f));
		CHECK(obj_fire_line_dist({ 0.0f, 4.0f, -3.0f }, from, to) == doctest::Approx(5.0f));
		CHECK(obj_fire_line_dist({ 0.0f, 3.0f, 14.0f }, from, to) == doctest::Approx(5.0f));
		CHECK(obj_fire_line_dist({ 7.0f, 0.0f, 0.0f }, from, { 0.0f, 0.0f, 0.0005f }) == 0.0f);
	}

	TEST_CASE("AICollisionHandler::victimUpdate and updateBotsOnProjectile (OpenBF2 @c47317b): a hit bot takes direct "
			  "fire from the shooter; a live enemy bot within 10 m of the round's line takes indirect fire; a thrown "
			  "explosive warns any live bot near its landing") {
		Scene s;
		const uint32_t own = s.owner.equipment;
		test::NullBot near_bot;
		near_bot.team = 1;
		near_bot.equipment = own;
		ProjectileServices services;
		services.information = &s.k.information;
		services.weapons = &s.k.weapons;
		services.objects = &s.env;
		services.timer = &s.k.timer;
		s.k.timer.tick = 600;

		CHECK(victim_update(&near_bot, &s.enemy, { 0.0f, 1.0f, 0.0f }, services));
		REQUIRE(near_bot.fire.size() == 1);
		CHECK(near_bot.fire[0].second == s.enemy_info);
		CHECK(near_bot.fire[0].first->is_direct());
		CHECK(near_bot.fire[0].first->time() == 600u);
		CHECK(near_bot.fire[0].first->origin().z == 30.0f);
		CHECK(near_bot.fire[0].first->target().y == 1.0f);
		near_bot.deactivated = true;
		CHECK_FALSE(victim_update(&near_bot, &s.enemy, { 0.0f, 1.0f, 0.0f }, services));
		near_bot.deactivated = false;
		near_bot.fire.clear();

		test::NullBot far_bot;
		far_bot.team = 1;
		far_bot.equipment = own;
		test::NullBot dead_bot;
		dead_bot.team = 1;
		dead_bot.equipment = own;
		dead_bot.dead = true;
		test::NullBot mate;
		mate.team = 2;
		mate.equipment = own;
		const std::array<Bot *, 3> bots{ &near_bot, &dead_bot, &mate };
		update_bots_on_projectile(bots, &s.enemy, { 9.0f, 0.0f, 0.0f }, services);
		REQUIRE(near_bot.fire.size() == 1);
		CHECK_FALSE(near_bot.fire[0].first->is_direct());
		CHECK(near_bot.fire[0].second == s.enemy_info);
		CHECK(near_bot.fire[0].first->target().x == 9.0f);
		CHECK(dead_bot.fire.empty());
		CHECK(mate.fire.empty());
		const std::array<Bot *, 1> far{ &far_bot };
		update_bots_on_projectile(far, &s.enemy, { 11.0f, 0.0f, 30.0f }, services);
		CHECK(far_bot.fire.empty());

		bf3::ai::test::FakeWeapon frag;
		frag.thrown = true;
		frag.blast = 5.0f;
		s.enemy.arms.list = { &frag };
		s.enemy.arms.active = 0;
		const uint32_t thrower =
				s.k.factory.request_information_real(kNoHandle, &s.enemy, kSoldierType, 0.5f, s.k.timer.tick, 0);
		s.enemy.handles[2] = thrower;
		s.k.factory.request_information_plug_in(thrower, PlugInRequest::Armament, true);
		update_bots_on_projectile(far, &s.enemy, { 0.0f, 0.0f, 4.0f }, services);
		CHECK(far_bot.grenade_warnings == 1);
		CHECK(far_bot.grenade_at.z == 4.0f);
		update_bots_on_projectile(bots, &s.enemy, { 0.0f, 0.0f, 4.0f }, services);
		CHECK(mate.grenade_warnings == 1);
		CHECK(dead_bot.grenade_warnings == 0);
	}

	TEST_CASE("BotSenses::reset drops every record and releases its contacts") {
		Scene s;
		s.senses->see(1.0);
		REQUIRE(s.enemy_known().has_contact());
		s.senses->reset();
		CHECK(s.senses->sensed_objects().empty());
		CHECK_FALSE(s.enemy_known().has_contact());
		CHECK(s.senses->see_state() == 0);
	}

	TEST_CASE("hasCoverObjects: a wall across both extreme sight lines to the object's box covers it fully, across "
			  "one a quarter, across none not at all") {
		const Vec3 object{ 0.0f, 0.0f, 20.0f };
		const Vec3 box_min{ -0.5f, 0.0f, 19.5f };
		const Vec3 box_max{ 0.5f, 2.0f, 20.5f };
		const Vec3 eye{};
		const PlanePolygon across({ { -1.0f, 9.0f }, { 1.0f, 9.0f }, { 1.0f, 10.0f }, { -1.0f, 10.0f } });
		CHECK(has_cover_objects(object, box_min, box_max, eye, across) == 1.0f);
		const PlanePolygon half({ { 0.1f, 9.0f }, { 2.0f, 9.0f }, { 2.0f, 10.0f }, { 0.1f, 10.0f } });
		CHECK(has_cover_objects(object, box_min, box_max, eye, half) == 0.25f);
		const PlanePolygon aside({ { 5.0f, 9.0f }, { 7.0f, 9.0f }, { 7.0f, 10.0f }, { 5.0f, 10.0f } });
		CHECK(has_cover_objects(object, box_min, box_max, eye, aside) == 0.0f);
		CHECK_FALSE(PlanePolygon().intersects({ 0.0f, 1.0f }, {}));
	}
}
