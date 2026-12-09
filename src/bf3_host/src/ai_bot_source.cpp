#include "bf3/host/ai_bot_source.h"

#include "ai_pattern_hooks.h"
#include "bf3/host/ai_debug.h"
#include "bf3/host/ai_world.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/server_view.h"
#include "bf3/sim/command.h"
#include "tdm_bot_body.h"
#include "tdm_bot_common.h"
#include "tdm_bot_shared.h"
#include "tdm_bot_support.h"
#include "tdm_strategy.h"
#include "vehicles/bot_crew.h"
#include "vehicles/bot_driver.h"
#include "vehicles/bot_gunner.h"
#include "vehicles/server_vehicles.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace bf3::host {

using namespace tdm_bot;

namespace {

std::string_view change_step_name(ai::ChangeStep p_step) {
	switch (p_step) {
		case ai::ChangeStep::None:
			return "none";
		case ai::ChangeStep::Approach:
			return "approach";
		case ai::ChangeStep::Enter:
			return "enter";
		case ai::ChangeStep::SelectSeat:
			return "select seat";
		case ai::ChangeStep::GetOut:
			return "get out";
		case ai::ChangeStep::Hold:
			return "hold";
	}
	return "none";
}

struct InfantryEntryCount {
	ai::BAPStatementType type;
	std::atomic<uint64_t> TdmBotStats::*field;
};

constexpr InfantryEntryCount kInfantryEntryCounts[] = { { ai::BAPStatementType::MoveTo,
																&TdmBotStats::infantry_move_entries },
	{ ai::BAPStatementType::MoveToObject, &TdmBotStats::infantry_move_object_entries },
	{ ai::BAPStatementType::SoldierPose, &TdmBotStats::infantry_pose_entries },
	{ ai::BAPStatementType::Trigger, &TdmBotStats::infantry_trigger_entries },
	{ ai::BAPStatementType::Sense, &TdmBotStats::infantry_sense_entries } };
}

TdmBotActivity tdm_activity(ai::InfantryActivity p_activity) {
	switch (p_activity) {
		case ai::InfantryActivity::Idle:
		case ai::InfantryActivity::Roam:
			return TdmBotActivity::Roam;
		case ai::InfantryActivity::Hunt:
			return TdmBotActivity::Hunt;
		case ai::InfantryActivity::Fight:
			return TdmBotActivity::Fight;
		case ai::InfantryActivity::Retreat:
			return TdmBotActivity::Retreat;
		case ai::InfantryActivity::RegenWait:
			return TdmBotActivity::RegenWait;
		case ai::InfantryActivity::Revive:
			return TdmBotActivity::Revive;
		case ai::InfantryActivity::Grenade:
			return TdmBotActivity::Grenade;
		case ai::InfantryActivity::Support:
			return TdmBotActivity::Support;
		case ai::InfantryActivity::CallMedic:
			return TdmBotActivity::CallMedic;
	}
	return TdmBotActivity::Roam;
}

struct AiBotSource::Impl final : ai::InfantryBody, BotSeat {
	BotBody body;
	ai::BotMain *bot = nullptr;
	sim::Tick now = 0;
	const sim::SoldierState *state = nullptr;
	bool playing = false;
	Sighting sighting;
	std::optional<BotFrame> frame;
	ai::InfantrySenses sensed;
	BotIntent intent;
	BotIntent held;
	BotCrew crew;
	BotDriver driver;
	BotGunner gunner;
	bool seat_aim = false;
	bool seat_fire_held = false;
	std::optional<sim::Vec3> drive_goal;
	std::optional<ai::ChangeChoice> last_change;
	TdmBotActivity planned = TdmBotActivity::Roam;
	bool lost = false;
	sim::Tick plan_tick = UINT32_MAX;
	uint64_t decisions = 0;
	uint16_t last_yaw = 0;
	uint64_t unplanned = 0;
	std::optional<uint8_t> pressed_slot;
	bool ladder_throttle = false;
	bool ladder_look_up = false;
	std::array<uint64_t, std::size(kInfantryEntryCounts)> entries_counted{};
	PatternCounts pattern_counts;

	const ServerView &view() const { return *body.shared->host.view; }
	const BotFrame &f() const { return *frame; }

	sim::Tick tick() const override { return now; }
	ai::Vec3 position() const override { return state->position; }

	void see() override {
		if (const std::optional<sim::Vec3> look = seat_view(*body.shared, body.slot)) {
			body.view_yaw = yaw_of((*look)[0], (*look)[2]);
			body.view_pitch = std::asin(std::clamp((*look)[1], -1.0f, 1.0f));
		}
		sighting = body.see(now, *state, view().states());
	}

	void release() {
		held = body.begin_plan(planned);
		intent = held;
	}

	bool target_held() {
		lost = lost || f().target < 0;
		return f().target >= 0;
	}

	bool corpse_held() {
		lost = lost || f().revive == nullptr;
		return f().revive != nullptr;
	}

	// STAND-IN: an ordered bot supports only mates on its way to the mission or near it, a following bot only its
	// squad mates; openBF3's own filter. Settle: BF2's support plans' target filter.
	SupportWay support_way() const {
		SupportWay way;
		const TdmStrategy *strategy = body.shared->strategy.get();
		if (strategy == nullptr) {
			return way;
		}
		way.point = strategy->mission(body.slot);
		if (way.point.has_value()) {
			way.free_within_m = body.cfg().behaviours.mission_arrive_m;
			return way;
		}
		way.following = bot->ordered_behaviour() == int(ai::InfantryBehaviour::MoveTo) &&
				bot->squad_goal().kind == ai::SquadGoalKind::Slot;
		if (way.following) {
			way.squad_mates = strategy->squad_mates(body.slot);
		}
		return way;
	}

	void update_sensing() override {
		const TdmShared &sh = *body.shared;
		frame.emplace(body.sense_revive(now, *state, view(), sighting));
		const BotFrame &fr = *frame;
		const bool seated = fr.visible && body.target_seated(fr);
		sensed.blind_fire = body.targeting.blind_until() > now;
		sensed.shot_at = fr.shot_recent;
		sensed.low_health = fr.self.health < body.cfg().retreat_below_hp;
		sensed.revive_target = fr.revive != nullptr;
		sensed.grenade_running = body.grenade.active();
		sensed.hunt_target = body.hunt.wanted(now, body.awareness.perception(), fr.self);
		sensed.hunt_near = sensed.hunt_target &&
				body.hunt.enemy_within(body.awareness.perception(), fr.self, body.cfg().behaviours.hunt_near_m);
		sensed.navigable = sh.nav != nullptr;
		const SupportSense support = body.sense_support(fr,
				fr.visible || fr.shot_recent || sensed.grenade_running || sensed.revive_target || sensed.hunt_near,
				support_way());
		sensed.heal_target = support.heal;
		sensed.supply_target = support.supply;
		sensed.call_medic = support.call;
		// WHY: a seated enemy is sensed as his vehicle, BF2's primary object, when a kit weapon scores against it.
		sensed.vehicle_visible = (!fr.visible || seated) && body.sense_vehicle(fr);
		sensed.enemy_visible = fr.visible && !(seated && sensed.vehicle_visible);
		sensed.repair_target = body.sense_repair(fr);
		const ServerVehicles *vehicles = view().server_vehicles();
		sensed.seated = vehicles != nullptr && vehicles->seated(body.slot);
		if (sensed.seated) {
			gunner.evaluate(sh, body.slot, body.awareness.perception());
		}
	}

	ai::SeatFireSense seat_fire() override { return gunner.sense(); }

	const ai::InfantrySenses &senses() const override { return sensed; }
	float repair_urgency() const override { return body.vehicles.repair_urgency(); }
	void press(ai::PlayerInputMap p_input) override {
		if (p_input == ai::PlayerInputMap::Throttle) {
			ladder_throttle = true;
		} else if (p_input == ai::PlayerInputMap::MouseLookY) {
			ladder_look_up = true;
		} else {
			pressed_slot = armament_slot_of_input(p_input);
		}
	}
	bool climbing_ladder() const override { return state != nullptr && state->mode == sim::MoveMode::Climbing; }

	// WHY: the target is the handle the bot's senses hold for him in HostAiWorld's pool, which the squads read too,
	// and a soldier the senses have not sensed has none.
	uint32_t target_information() override {
		const TdmStrategy *const strategy = body.shared->strategy.get();
		const HostAiWorld *const world = strategy != nullptr ? strategy->world() : nullptr;
		const int target = f().target;
		return target >= 0 && world != nullptr ? world->sensed_information(bot->side(), uint8_t(target))
											   : ai::kNoHandle;
	}

	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPFireInfantery.cpp @c47317b (createPlanInternal
	// tells SquadManager::shotsFired the target of each fire plan it builds, stamped by its BAPIWFire).
	void record_squad_firing_target(sim::Tick p_tick) {
		const uint32_t target = bot->firing_target();
		bot->set_squad_firing_target(target);
		if (target == ai::kNoHandle) {
			return;
		}
		body.shared->count(&TdmBotStats::fire_target_ticks);
		TdmStrategy *const strategy = body.shared->strategy.get();
		if (bot->firing_target_time() == p_tick && strategy != nullptr) {
			strategy->shots_fired(body.slot, bot->side(), target);
			body.shared->count(&TdmBotStats::squad_target_shots);
		}
	}

	ai::ChangeSense change_sense() override {
		if (state == nullptr) {
			return {};
		}
		const bool stuck = bot->bot_stuck();
		const ai::ChangeChoice c = crew.evaluate(*body.shared, body.slot, bot->bot_id(), *state, stuck,
				bot->behaviour() == ai::InfantryBehaviour::Idle, body.awareness.perception(),
				body.vehicles.sensed_enemy(*body.shared));
		last_change = c;
		if (stuck && bot->equipment() != ai::EquipmentClass::Infantry) {
			bot->set_bot_stuck(false);
		}
		if (!c.change) {
			return {};
		}
		return { c.urgency, (c.target.vehicle + 1) * int(ai::kMaxChangeSeats) + int(c.target.seat) + 1 };
	}

	bool can_throw_grenade() const override {
		const BotFrame &fr = f();
		return body.grenade.can_start(*body.shared, body.targeting, body.awareness.perception(), now, fr.self,
				fr.states, fr.arms.rounds(kSlotGrenade) > 0);
	}

	bool throw_grenade() override {
		const BotFrame &fr = f();
		return body.grenade.start(*body.shared, body.targeting, body.awareness.perception(), now, fr.self, fr.states,
				fr.arms.rounds(kSlotGrenade) > 0);
	}

	bool take_cover() override {
		const BotFrame &fr = f();
		const sim::Vec3 threat = fr.visible ? fr.states[size_t(fr.target)].position : body.awareness.shot_from();
		return body.retreat.start(*body.shared, body.navigation, now, fr.self, threat, body.rng);
	}

	void wait_in_cover() override { body.retreat.begin_wait(now); }
	bool cover_recovered(bool p_waiting) const override {
		return body.retreat.recovered(body.cfg(), p_waiting, now, state->health);
	}
	bool cover_cleared() const override { return body.retreat.cleared(now); }
	bool cover_running() const override { return body.retreat.running(now); }

	void begin_plan(ai::InfantryActivity p_activity) override {
		planned = tdm_activity(p_activity);
		if (planned == TdmBotActivity::Retreat && f().visible) {
			body.retreat.seen(now);
		}
		if (planned == TdmBotActivity::Hunt && body.activity != TdmBotActivity::Hunt) {
			body.hunt.begin(now);
		}
		body.activity = planned;
		// STAND-IN: the held input stays until the new plan's first run, where decisionMaking in OpenBF2
		// Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b resets all controls. Settle: run BF2's reset and compare.
		intent = body.begin_plan(planned);
		lost = false;
		drive_goal.reset();
		seat_aim = false;
		seat_fire_held = false;
	}

	bool move_to(ai::MoveGoal p_goal, const ai::Vec3 &p_point) override {
		switch (p_goal) {
			case ai::MoveGoal::Roam:
				body.roam(f(), intent);
				break;
			case ai::MoveGoal::Hunt:
				body.hunt_step(f(), intent);
				break;
			case ai::MoveGoal::Cover:
				body.walk_facing(f(), intent);
				break;
			case ai::MoveGoal::Medkit:
				body.medkit_or_hold(f(), intent);
				break;
			case ai::MoveGoal::Squad:
				drive_goal = p_point;
				body.navigation.set_goal(
						*body.shared, now, p_point, body.cfg().behaviours.squad_arrive_m, false, kSquadGoalMoveMetres);
				body.walk_facing(f(), intent);
				if (bot->squad_goal().kind != ai::SquadGoalKind::SquadTarget &&
						std::hypot(p_point.x - f().self.position[0], p_point.z - f().self.position[2]) >
								body.cfg().behaviours.squad_far_m) {
					intent.hold_sprint();
					intent.hold_stand();
				}
				break;
		}
		return false;
	}

	bool move_to_object(ai::ObjectGoal p_object) override {
		if (p_object == ai::ObjectGoal::Target) {
			if (!target_held()) {
				return false;
			}
			const ai::SquadGoal &goal = bot->squad_goal();
			const bool advance = bot->ordered_behaviour() == int(ai::InfantryBehaviour::MoveTo) &&
					goal.kind != ai::SquadGoalKind::None && !goal.wait_for_members &&
					std::hypot(goal.position.x - f().self.position[0], goal.position.z - f().self.position[2]) >
							body.cfg().behaviours.squad_arrive_m;
			if (advance &&
					body.navigation.set_goal(*body.shared, now, goal.position, body.cfg().behaviours.squad_arrive_m,
							false, kSquadGoalMoveMetres) &&
					body.walk(f(), intent)) {
				intent.hold_stand();
				return true;
			}
			body.move_fight(f(), intent);
			return true;
		}
		if (p_object == ai::ObjectGoal::Vehicle) {
			body.vehicle_move(f(), intent);
			return false;
		}
		if (p_object == ai::ObjectGoal::Equipment) {
			return false;
		}
		if (p_object == ai::ObjectGoal::Repair) {
			body.repair_move(f(), intent);
			return false;
		}
		if (p_object == ai::ObjectGoal::Patient || p_object == ai::ObjectGoal::SupplyMate) {
			return body.support_approach(
					f(), p_object == ai::ObjectGoal::Patient ? SupplyNeed::Health : SupplyNeed::Ammo, intent);
		}
		return corpse_held() && body.revive_approach(f(), intent);
	}

	bool soldier_pose(ai::PoseRequest p_pose) override {
		if (p_pose == ai::PoseRequest::Crouch) {
			body.crouch(intent);
		} else if (corpse_held()) {
			body.revive_pose(f(), intent);
		}
		return true;
	}

	bool trigger(ai::TriggerKind p_trigger) override {
		switch (p_trigger) {
			case ai::TriggerKind::Aimed:
				if (target_held()) {
					body.trigger_target(f(), intent);
				}
				break;
			case ai::TriggerKind::Blind:
				body.trigger_blind(intent);
				break;
			case ai::TriggerKind::Grenade:
				body.throw_step(f(), intent);
				break;
			case ai::TriggerKind::Defib:
				if (corpse_held()) {
					body.revive_trigger(f(), intent);
				}
				break;
			case ai::TriggerKind::Medkit:
				body.support_trigger(f(), SupplyNeed::Health, intent);
				break;
			case ai::TriggerKind::AmmoBag:
				body.support_trigger(f(), SupplyNeed::Ammo, intent);
				break;
			// STAND-IN: this medic call stands in for the agent's sendCallForMedic, which sends nothing while a host
			// bot's equipment has no physical part. Settle: give the equipment one and drop this call.
			case ai::TriggerKind::CallMedic:
				body.call_medic(f());
				bot->call_for_medic();
				return true;
			case ai::TriggerKind::VehicleWeapon:
				body.vehicle_trigger(f(), intent);
				return true;
			case ai::TriggerKind::Repair:
				body.repair_trigger(f(), intent);
				return true;
			case ai::TriggerKind::SeatWeapon:
				seat_fire_held = true;
				return true;
		}
		return intent.trigger != Trigger::None;
	}

	bool sense(ai::SenseFocus p_focus) override {
		switch (p_focus) {
			case ai::SenseFocus::Target:
				if (target_held()) {
					body.aim_target(f(), intent);
				}
				break;
			case ai::SenseFocus::BlindPoint:
				body.aim_blind(f(), intent);
				break;
			case ai::SenseFocus::Threat:
				body.face_threat(f(), intent);
				break;
			case ai::SenseFocus::ShotOrigin:
				body.face_shots(f(), planned, intent);
				break;
			case ai::SenseFocus::Around:
				body.look_around(f(), intent);
				break;
			case ai::SenseFocus::Vehicle:
				body.vehicle_aim(f(), intent);
				break;
			case ai::SenseFocus::Repair:
				body.repair_aim(f(), intent);
				break;
			case ai::SenseFocus::SeatTarget:
				seat_aim = true;
				break;
		}
		return true;
	}

	bool end_plan() override {
		held = intent;
		plan_tick = now;
		return !lost;
	}

	void reset_controls() override { release(); }

	BotSeatState prepare(sim::Tick p_tick, bool p_playing) override {
		frame.reset();
		state = nullptr;
		playing = p_playing;
		const std::span<const sim::SoldierState> states = view().states();
		if (body.slot >= states.size()) {
			return {};
		}
		const sim::SoldierState &s = states[body.slot];
		if (!is_alive(s)) {
			crew.drop(*body.shared, body.slot);
			return { &s, false };
		}
		if (s.life != body.life) {
			body.new_life(p_tick, s);
			crew.new_life(*body.shared, body.slot);
			driver.new_life();
			gunner.new_life();
			drive_goal.reset();
			last_change.reset();
			sensed = ai::InfantrySenses{};
			planned = TdmBotActivity::Roam;
			release();
		}
		bot->set_side(view().team(body.slot));
		if (bot->set_equipment(seat_equipment(*body.shared, body.slot))) {
			body.shared->count(&TdmBotStats::vehicle_class_switches);
		}
		if (!p_playing) {
			release();
			return { &s, true };
		}
		now = p_tick;
		state = &s;
		sighting = body.keep(p_tick, s, states);
		frame.emplace(body.hold_frame(p_tick, s, view(), sighting));
		return { &s, true };
	}

	void acted(sim::Tick p_tick) override {
		record_squad_firing_target(p_tick);
		for (size_t i = 0; i < entries_counted.size(); ++i) {
			const uint64_t runs = bot->plan().entry_runs(kInfantryEntryCounts[i].type);
			if (runs != entries_counted[i]) {
				body.shared->count(kInfantryEntryCounts[i].field, runs - entries_counted[i]);
				entries_counted[i] = runs;
			}
		}
		count_pattern_stats(*body.shared, *bot, pattern_counts);
		const ai::BotMainStats &st = bot->stats();
		if (st.decisions == decisions) {
			return;
		}
		TdmShared &sh = *body.shared;
		sh.count(&TdmBotStats::decisions, st.decisions - decisions);
		sh.count(&TdmBotStats::unplanned_decisions, st.unplanned - unplanned);
		decisions = st.decisions;
		unplanned = st.unplanned;
		if (state != nullptr) {
			crew.settle(sh, body.slot, bot->behaviour() == ai::InfantryBehaviour::Change, bot->chosen_urgency());
		}
		if (sh.observer != nullptr) {
			sh.observer->decided(p_tick, body.slot, bot->behaviour(), bot->activity());
			sh.observer->urgencies(p_tick, body.slot, *bot);
		}
	}

	// INFERRED: a bot's throttle input is its command's forward push, its yaw input the turn of its view this tick in
	// radians and its move direction the command's walk direction, as BF2's soldier inputs. Settle: BF2's PIYaw scale.
	void report_controls(const sim::Command &p_command) {
		if (bot == nullptr) {
			return;
		}
		const float yaw = sim::yaw_radians(p_command.yaw);
		const float turn = std::remainder(yaw - sim::yaw_radians(last_yaw), 2.0f * sim::kPi);
		last_yaw = p_command.yaw;
		bot->report_input(ai::PlayerInputMap::Throttle, sim::axis_value(p_command.move_forward));
		bot->report_input(ai::PlayerInputMap::Yaw, std::fabs(turn));
		const float forward = sim::axis_value(p_command.move_forward);
		const float right = sim::axis_value(p_command.move_right);
		ai::Vec2 move{ std::sin(yaw) * forward + std::cos(yaw) * right,
			std::cos(yaw) * forward - std::sin(yaw) * right };
		const float length = std::hypot(move.x, move.y);
		move = length > 0.0f ? ai::Vec2{ move.x / length, move.y / length } : ai::Vec2{};
		bot->set_move_direction(move);
	}

	sim::Command run(sim::Tick p_tick, const sim::SoldierState &p_state) {
		sim::Command cmd = sim::idle_command(p_tick, p_state.yaw, p_state.pitch, p_state.target_pose);
		cmd.flags = 0;
		if (body.slot == 0xFF || bot == nullptr || !is_alive(p_state)) {
			body.targeting.drop();
			body.set_activity(p_tick, TdmBotActivity::Dead);
			return cmd;
		}
		if (!playing || !frame.has_value() || frame->tick != p_tick) {
			body.restricted(p_tick, cmd);
			return cmd;
		}
		AiDebugChannel *const debug = body.shared->debugging();
		AiDriveRecord drive_trace;
		const auto debug_record = [&] {
			if (debug != nullptr) {
				debug->record_bot(p_tick, debug_bot(p_state, drive_trace));
			}
		};
		if (crew.command(body, *frame, cmd)) {
			if (!crew.target() &&
					driver.drive(*body.shared, body.slot, p_tick, drive_goal, body.cfg().behaviours.squad_arrive_m, cmd,
							debug != nullptr ? &drive_trace : nullptr)) {
				if (cmd.move_forward != 0) {
					body.shared->count(&TdmBotStats::vehicle_drive_ticks);
				}
				if (body.shared->observer != nullptr) {
					body.shared->observer->drove(p_tick, body.slot, driver.wants_move(), driver.mode());
				}
				if (driver.stuck()) {
					body.shared->count(&TdmBotStats::vehicle_stuck_marks);
					bot->set_bot_stuck(true);
					ban_vehicle(*body.shared, body.slot);
				}
			}
			if (!crew.target() && seat_aim) {
				gunner.command(body, p_tick, seat_fire_held, cmd);
			}
			debug_record();
			return cmd;
		}
		if (bot->has_plan()) {
			body.report_activity(p_tick, tdm_activity(bot->activity()));
		}
		if (plan_tick != p_tick) {
			body.rewalk(*frame, held);
		}
		BotIntent i = held;
		if (i.trigger == Trigger::Aimed && !frame->visible) {
			i.trigger = Trigger::None;
		}
		if (pressed_slot.has_value() && i.trigger == Trigger::None) {
			// STAND-IN: a press for the primary weapon keeps BotWeapons' sidearm while the primary is empty, the host's
			// own rule. Settle: BF2's slot-2 activation on an empty primary.
			const uint8_t slot = *pressed_slot == kSlotPrimary ? body.weapons.preferred_slot() : *pressed_slot;
			i.want_slot = slot;
			held.want_slot = slot;
			body.shared->count(&TdmBotStats::squad_weapon_presses);
		}
		pressed_slot.reset();
		const bool aligned = body.turn(*frame, i);
		body.compose(*frame, planned, i, aligned, cmd);
		climb(p_state, cmd);
		debug_record();
		return cmd;
	}

	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/BotManager.cpp @c47317b (actionExecutePlan presses full throttle
	// and look-up for a bot climbing a ladder).
	// INFERRED: the look-up press holds the pitch at least level, so the climb never turns down (notes R16-SM-ladder
	// D5a). Settle: a reading of BF2's ladder look input.
	void climb(const sim::SoldierState &p_state, sim::Command &r_cmd) {
		if (p_state.mode != sim::MoveMode::Climbing) {
			ladder_throttle = false;
			ladder_look_up = false;
			return;
		}
		if (ladder_throttle) {
			r_cmd.move_forward = sim::kAxisMax;
			r_cmd.move_right = 0;
		}
		if (ladder_look_up) {
			r_cmd.pitch = std::max<int16_t>(r_cmd.pitch, 0);
		}
	}

	AiDebugBot debug_bot(const sim::SoldierState &p_state, const AiDriveRecord &p_drive) const {
		AiDebugBot b;
		b.slot = body.slot;
		b.team = view().team(body.slot);
		b.position = p_state.position;
		b.speed = std::hypot(p_state.velocity[0], p_state.velocity[2]);
		if (const ServerVehicles *vehicles = view().server_vehicles()) {
			if (const std::optional<VehicleSeat> seat = vehicles->seat_of(body.slot)) {
				b.vehicle = int(seat->vehicle);
				b.seat = int(seat->seat);
			}
		}
		b.behaviour = std::string(ai::infantry_behaviour_kind(bot->behaviour()));
		b.behaviour_score = bot->chosen_urgency();
		if (last_change) {
			const ai::ChangeChoice &c = *last_change;
			b.change.evaluated = true;
			b.change.target_vehicle = c.best_target.vehicle;
			b.change.target_seat = c.best_target.seat;
			b.change.change = c.change;
			b.change.get_out = c.get_out;
			b.change.best = c.best;
			b.change.current = c.current;
			b.change.get_out_score = c.get_out_urgency;
			b.change.urgency = c.urgency;
		}
		if (const std::optional<ai::ChangeTarget> &booked = crew.target()) {
			b.change.booked = true;
			b.change.booked_vehicle = booked->vehicle;
			b.change.booked_seat = booked->seat;
		}
		b.drive = p_drive;
		if (crew.target() && crew.step() != ai::ChangeStep::None) {
			b.change.step = std::string(change_step_name(crew.step()));
			if (b.seat == 0) {
				b.drive.driver = true;
				b.drive.state = AiDriveState::Changing;
			}
		}
		return b;
	}
};

AiBotSource::AiBotSource(std::shared_ptr<TdmShared> p_shared, uint32_t p_index) : impl_(std::make_unique<Impl>()) {
	Impl &m = *impl_;
	m.body.attach(std::move(p_shared), p_index);
	if (m.body.shared != nullptr) {
		m.body.shared->count(&TdmBotStats::bf2_bots, uint32_t(1));
	}
}

AiBotSource::~AiBotSource() {
	TdmShared *const sh = impl_->body.shared.get();
	if (sh != nullptr) {
		impl_->crew.drop(*sh, impl_->body.slot);
	}
	if (sh != nullptr && sh->strategy != nullptr) {
		sh->strategy->remove_bot(impl_->body.slot);
	}
	if (sh != nullptr && sh->ai != nullptr) {
		sh->ai->remove(impl_->body.slot);
	}
}

sim::Command AiBotSource::command(sim::Tick p_tick, const sim::SoldierState &p_state) {
	Impl &m = *impl_;
	if (m.body.shared == nullptr) {
		return sim::idle_command(p_tick, p_state.yaw, p_state.pitch, p_state.target_pose);
	}
	TdmShared &sh = *m.body.shared;
	const uint64_t t0 = now_ns();
	sh.begin_tick(p_tick);
	if (sh.strategy != nullptr) {
		sh.strategy->step(p_tick);
	}
	if (sh.ai != nullptr) {
		sh.ai->step(p_tick);
	}
	const sim::Command c = m.run(p_tick, p_state);
	m.report_controls(c);
	sh.brains_ns += now_ns() - t0;
	if (sh.stats != nullptr) {
		sh.stats->last_perception_ns.store(sh.perception_ns, std::memory_order_relaxed);
		sh.stats->last_brains_ns.store(sh.brains_ns, std::memory_order_relaxed);
	}
	if (sh.observer != nullptr) {
		sh.observer->commanded(p_tick, m.body.slot, m.body.activity, c);
	}
	return c;
}

void AiBotSource::admitted(uint8_t p_slot) {
	Impl &m = *impl_;
	m.body.set_slot(p_slot);
	TdmShared *const sh = m.body.shared.get();
	if (sh == nullptr) {
		return;
	}
	if (sh->ai == nullptr) {
		const ai::RadioReplyTiming reply =
				sh->host.gunplay != nullptr ? radio_reply_timing(sh->host.gunplay->level().vo) : ai::RadioReplyTiming{};
		sh->ai = std::make_shared<HostAiBots>(
				*sh->host.view, sh->config->perception.max_range_m, sh->config->behaviours.call_s,
				[sh](uint8_t p_caller) { return ask_medic(*sh, p_caller); }, sh->config->ai, reply);
		if (sh->host.gunplay != nullptr) {
			sh->ai->set_max_health(sh->host.gunplay->level().max_health);
		}
		sh->ai->set_eye_heights(sh->host.eye_heights);
		if (sh->strategy != nullptr) {
			sh->strategy->set_spot_game(sh->ai.get());
		}
		// WHY: load_bot_ai has created these bindings once, so a failure here leaves the bots without them.
		auto hooks = std::make_unique<HostPatternHooks>(*sh);
		if (!sh->ai->set_pattern_behaviours(sh->config->pattern_behaviours, std::move(hooks)).ok()) {
			sh->ai->set_pattern_behaviours({}, nullptr);
		}
	}
	m.bot = sh->ai->admit(p_slot, m, m.body.cfg().behaviours, &m);
	if (m.bot == nullptr) {
		return;
	}
	m.bot->set_takes_squads(sh->strategy != nullptr && sh->config->squads);
	if (sh->strategy != nullptr) {
		sh->strategy->add_bot(p_slot, *m.bot);
	}
}

const ai::BotMain &AiBotSource::bot() const {
	return *impl_->bot;
}

ai::BotMain &AiBotSource::bot() {
	return *impl_->bot;
}

ai::SquadBot &AiBotSource::squad_bot() {
	return *impl_->bot;
}

}
