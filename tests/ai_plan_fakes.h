#pragma once

#include "ai_knowledge_fakes.h"
#include "bf3/ai/actionplan/statement.h"
#include "bf3/ai/actionplan/weapon_conditions.h"
#include "bf3/ai/bot/communication_agent.h"

#include <vector>

namespace bf3::ai::test {

struct FakeWorld final : PlanWorld {
	float g = -9.81f;
	bool inside = true;
	bool blocked = false;
	Vec3 hit_at{};
	std::vector<uint32_t> mates;
	bool occupied = false;
	bool valid = true;
	bool has_soldier = true;
	float depth = 0.0f;
	float ground = 0.0f;
	mutable int collisions = 0;
	float gravity() const override { return g; }
	bool inside_combat_area(int) const override { return inside; }
	bool collide_line(const Vec3 &, const Vec3 &, const AiObject *, Vec3 &r_hit) const override {
		++collisions;
		r_hit = hit_at;
		return blocked;
	}
	void side_equipment(int, std::vector<uint32_t> &r_out) const override { r_out = mates; }
	bool vehicle_occupied(uint32_t, int) const override { return occupied; }
	bool is_valid_position(int, int, const Vec3 &) const override { return valid; }
	bool player_has_soldier(int) const override { return has_soldier; }
	float water_depth(const Vec3 &) const override { return depth; }
	float terrain_height(float, float) const override { return ground; }
};

struct FakeSensing final : PlanSensing {
	std::vector<uint32_t> forgotten;
	bool overridden = false;
	float weight = 0.0f;
	uint32_t focus_target = kNoHandle;
	Vec3 focus_direction{};
	Vec2 move{};
	int notified = 0;
	void forget_object(uint32_t p_handle) override { forgotten.push_back(p_handle); }
	void set_override(bool p_override) override { overridden = p_override; }
	void insert_plan_target(float p_weight, uint32_t p_target, bool) override {
		weight = p_weight;
		focus_target = p_target;
	}
	void insert_plan_direction(float p_weight, const Vec3 &p_direction, bool) override {
		weight = p_weight;
		focus_direction = p_direction;
	}
	Vec2 move_direction() const override { return move; }
	uint32_t sprint_focus_target() const override { return kNoHandle; }
	Vec3 sprint_focus() const override { return {}; }
	void notify(uint32_t, int p_amount) override { notified += p_amount; }
};

struct NullHub final : RadioComm {
	void send_radio_message(int, int, const RadioMessage &) override {}
};

struct DirectInterpreter final : PlanInterpreter {
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override {
		return r_statement.execute(r_bot, r_ok, r_finished);
	}
};

struct WorldBot final : PlanBot {
	DirectInterpreter direct;
	const PlanInterpreter *interpreter = &direct;
	uint32_t equipment = kNoHandle;
	const InformationManager *known = nullptr;
	PlanInput controls;
	FakeWorld planet;
	FakeSensing senses;
	PlanFireState fire;
	PlanSensed record;
	bool sensed = false;
	bool allowed = true;
	Transform eye;
	bool has_camera = true;
	double now = 10.0;
	int team = 1;
	int kit = 0;
	float skill = 0.5f;
	uint32_t change_target = 0;
	bool lock = false;
	bool firing = false;
	uint32_t fire_target = kNoHandle;
	bool idle = false;
	SoldierPose requested = SoldierPose::NotAvailable;
	bool c4 = false;
	int c4_places = 0;
	bool updated = false;
	uint32_t horn = 0;
	CommunicationAgent *agent = nullptr;
	const PlanInterpreter &plan_interpreter() const override { return *interpreter; }
	bool is_just_spawned() override { return false; }
	BotLodLevel lod_level() const override { return BotLodLevel::Full; }
	double game_time() const override { return now; }
	InfantryBody *infantry() override { return nullptr; }
	uint32_t current_equipment() const override { return equipment; }
	const InformationManager *information() const override { return known; }
	PlanInput *input() override { return &controls; }
	int side() const override { return team; }
	double time_increase() const override { return 1.0 / 60.0; }
	int player_id() const override { return 3; }
	const PlanWorld *world() const override { return &planet; }
	const PlanSensed *sensed_object(uint32_t) const override { return sensed ? &record : nullptr; }
	PlanFireState *fire_state() override { return &fire; }
	bool fire_allowed() const override { return allowed; }
	const Transform *camera() const override { return has_camera ? &eye : nullptr; }
	float view_distance() const override { return 100.0f; }
	int spawn_kit() const override { return kit; }
	PlanSensing *sensing() override { return &senses; }
	CommunicationAgent *communication() override { return agent; }
	bool request_soldier_pose(SoldierPose p_pose, bool) override {
		requested = p_pose;
		return true;
	}
	bool c4_placed() const override { return c4; }
	void place_c4(int, const Vec3 &, const AIStrategicObject *) override { ++c4_places; }
	void remove_c4() override { c4 = false; }
	void set_update_current_equipment() override { updated = true; }
	void honk_horn(uint32_t p_object) override { horn = p_object; }
	void set_change_target(uint32_t p_target) override { change_target = p_target; }
	void set_plan_lock(bool p_lock) override { lock = p_lock; }
	void set_is_firing(bool p_firing) override { firing = p_firing; }
	void set_firing_target(uint32_t p_target) override { fire_target = p_target; }
	void set_squad_member_idle(bool p_idle) override { idle = p_idle; }
	float bot_skill() const override { return skill; }
	uint32_t firing_target() const override { return fire_target; }
};

struct Scene {
	Knowledge knowledge;
	FakeObject me;
	FakeObject them;
	WorldBot bot;
	uint32_t target = kNoHandle;
	Scene() {
		me.with_controls = true;
		them.where = { 0.0f, 0.0f, 20.0f };
		them.transform.trans = them.where;
		bot.equipment = knowledge.soldier(me, 1);
		bot.known = &knowledge.information;
		target = knowledge.soldier(them, 1);
	}
	WeaponInfo *active() { return plan_active_weapon(bot); }
	uint32_t soldier_typed(FakeObject &r_object) {
		const uint32_t handle = knowledge.factory.request_information_real(
				kNoHandle, &r_object, 1u << unsigned(InformationType::Soldier), 0.5f, knowledge.timer.tick, 30);
		r_object.handles[1] = handle;
		knowledge.factory.request_information_plug_in(handle, PlugInRequest::Physical, true);
		return handle;
	}
};

struct Result {
	bool ok = false;
	bool finished = false;
	bool returned = false;
};

inline Result run(BAPStatement &r_statement, PlanBot &r_bot) {
	Result r;
	r.returned = r_statement.execute(r_bot, r.ok, r.finished);
	return r;
}

}
