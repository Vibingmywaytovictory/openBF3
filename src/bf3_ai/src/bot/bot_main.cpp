// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp, BotMemory.cpp and BotNavigation.cpp, and
// Main/BotManager.cpp @c47317b
#include "bf3/ai/bot/bot_main.h"

#include "bf3/ai/bot/bot_patterns.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/squad/squad_member.h"

#include <algorithm>
#include <vector>

namespace bf3::ai {

namespace {

inline constexpr double kRearmPeriod = 6.0;
inline constexpr float kRearmPercent = 0.125f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotNavigation.cpp @c47317b (getGrenadeWarning: 2.8 s from the time).
inline constexpr double kGrenadeWarningSeconds = 2.8;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/BotManager.cpp @c47317b (addBot's order weighs every behaviour 1).
inline constexpr std::array<float, kBotBehaviourCount> kIdleOrderWeights = [] {
	std::array<float, kBotBehaviourCount> out{};
	out.fill(1.0f);
	return out;
}();
}

// WHY: Change joins the merge as behaviour 10 only when the loaded config binds it, so a config without it keeps ten.
BotMain::BotMain(uint32_t p_bot_id, int p_player_id, int p_side, InfantryBody &r_body, const BehaviourTuning &p_tuning,
		const float *p_personality) :
		bot_id_(p_bot_id), player_id_(p_player_id), side_(p_side), body_(r_body), tuning_(p_tuning),
		behaviour_count_(p_tuning.change ? kBotBehaviourCount : kInfantryBehaviourCount), plan_(r_body) {
	for (size_t i = 0; i < behaviour_count_; ++i) {
		const BehaviourCurve &c = tuning_.curves[i];
		curves_[i] = std::make_unique<UCLinear>(c.slope, c.offset);
		basic_weights_[i] = c.weight;
	}
	const auto curve = [&](InfantryBehaviour p_kind) -> const UrgeCurve & { return *curves_[size_t(p_kind)]; };
	behaviours_[size_t(InfantryBehaviour::Revive)] =
			std::make_unique<BBRevive>(curve(InfantryBehaviour::Revive), body_);
	behaviours_[size_t(InfantryBehaviour::FireInfantery)] =
			std::make_unique<BBFireInfantery>(curve(InfantryBehaviour::FireInfantery), body_);
	behaviours_[size_t(InfantryBehaviour::TakeCoverInfantry)] =
			std::make_unique<BBTakeCoverInfantry>(curve(InfantryBehaviour::TakeCoverInfantry), body_);
	behaviours_[size_t(InfantryBehaviour::Avoid)] = std::make_unique<BBAvoid>(curve(InfantryBehaviour::Avoid), body_);
	behaviours_[size_t(InfantryBehaviour::MoveTo)] = std::make_unique<BBMoveTo>(
			curve(InfantryBehaviour::MoveTo), body_, *this, squad_goal_, tuning_, ordered_behaviour_);
	behaviours_[size_t(InfantryBehaviour::Random)] =
			std::make_unique<BBRandom>(curve(InfantryBehaviour::Random), body_, *this);
	behaviours_[size_t(InfantryBehaviour::Idle)] =
			std::make_unique<BBIdle>(curve(InfantryBehaviour::Idle), body_, *this);
	behaviours_[size_t(InfantryBehaviour::MedicAssist)] =
			std::make_unique<BBMedicAssist>(curve(InfantryBehaviour::MedicAssist), body_);
	behaviours_[size_t(InfantryBehaviour::CallForMedic)] =
			std::make_unique<BBCallForMedic>(curve(InfantryBehaviour::CallForMedic), body_);
	behaviours_[size_t(InfantryBehaviour::Resupply)] =
			std::make_unique<BBResupply>(curve(InfantryBehaviour::Resupply), body_);
	if (tuning_.change) {
		behaviours_[size_t(InfantryBehaviour::Change)] =
				std::make_unique<BBChange>(curve(InfantryBehaviour::Change), body_);
	}
	patterns_ = std::make_unique<BotPatterns>(*this, plan_);
	rebuild_merger();
	// STAND-IN: a soldier looks through the Soldier pattern, a tank through Turret and a car through none, with Null
	// as the null pattern, as the BF2 research install's AIBehaviours.ai sets them. Settle: BF3's look per class.
	sensing_patterns_.add_pattern(int(EquipmentClass::Infantry), sensing_patterns_.soldier());
	sensing_patterns_.add_pattern(int(EquipmentClass::Tank), sensing_patterns_.turret());
	sensing_patterns_.set_null_pattern(&sensing_patterns_.null());
	plan_.bind(this);
	set_personality(p_personality);
	// STAND-IN: the bot holds an empty list from construction, where the pin's has none until updateBot. Settle: give
	// waypoints() a null result once every reader checks for it.
	empty_waypoints_ = std::make_unique<WPEmpty>(Vec3{});
	reset();
}

BotMain::~BotMain() {
	plan_.bind(nullptr);
}

void BotMain::rebuild_merger() {
	std::vector<UrgencyGenerator *> generators;
	for (size_t i = 0; i < behaviour_count_; ++i) {
		generators.push_back(behaviours_[i].get());
	}
	for (const PatternSlot &slot : patterns_->slots()) {
		generators.push_back(slot.behaviour);
	}
	merger_ = std::make_unique<UrgencyMerger>(std::move(generators));
}

void BotMain::add_pattern_behaviour(PatternBehaviour &r_behaviour, float p_weight) {
	patterns_->add(r_behaviour, p_weight);
	stats_.pattern_refreshed.push_back(0);
	stats_.pattern_chosen.push_back(0);
	rebuild_merger();
	r_behaviour.reset(this);
}

void BotMain::set_pattern_hooks(const PatternHooks *p_hooks) {
	patterns_->set_hooks(p_hooks);
}

void BotMain::set_personality(const float *p_weights) {
	for (size_t i = 0; i < behaviour_count_; ++i) {
		personality_[i] = p_weights != nullptr ? p_weights[i] : 1.0f;
	}
	calculate_mods();
}

void BotMain::calculate_mods() {
	for (size_t i = 0; i < behaviour_count_; ++i) {
		// STAND-IN: the vehicle mods of the equipment class are folded into basic_weights_, where BF2 multiplies a separate
		// per-bot row in. Settle: keep BF2's four factors if a class's mods and basic weights must differ.
		// WHY: the strategies' order weights cover the ten infantry behaviours only.
		if (taking_orders_ && current_orders_ != nullptr && i < kInfantryBehaviourCount) {
			behaviour_urgencies_[i] = current_orders_[i] * basic_weights_[i] * personality_[i];
		} else {
			behaviour_urgencies_[i] = basic_weights_[i] * personality_[i];
		}
	}
}

bool BotMain::set_equipment(EquipmentClass p_class) {
	if (p_class == equipment_) {
		return false;
	}
	equipment_ = p_class;
	for (size_t i = 0; i < behaviour_count_; ++i) {
		basic_weights_[i] = p_class == EquipmentClass::Infantry ? tuning_.curves[i].weight
																: tuning_.class_weights[size_t(p_class)][i];
	}
	calculate_mods();
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/BotManager.cpp @c47317b (addBot: a reused bot gets the Idle BotOrder
// through recieveOrder, refused while not taking orders; a new bot's BotMain constructor takes it and never stores it).
void BotMain::receive_idle_order(int p_idle_behaviour) {
	receive_order(BotOrder(kIdleOrderWeights.data(), uint8_t(p_idle_behaviour)));
}

bool BotMain::receive_order(const BotOrder &p_order) {
	if (!taking_orders_) {
		return false;
	}
	current_orders_ = p_order.weights;
	ordered_behaviour_ = int(int8_t(p_order.behaviour));
	calculate_mods();
	return true;
}

void BotMain::reset() {
	for (size_t i = 0; i < behaviour_count_; ++i) {
		behaviours_[i]->reset(this);
	}
	merger_->reset(this);
	current_ = nullptr;
	pattern_ = -1;
	// STAND-IN: a reset releases the pattern side's controls as a replaced plan does; the pin resets its IAIPlayer.
	// Settle: what the engine's IAIPlayer::reset releases.
	patterns_->clear();
	chosen_urgency_ = 0.0f;
	plan_.clear(InfantryActivity::Idle);
	plan_invalid_ = true;
	has_default_plan_ = false;
	if (communication_ != nullptr) {
		communication_->reset();
	}
	decided_senses_ = InfantrySenses{};
	ordered_behaviour_ = -1;
	// STAND-IN: a new life clears both targets, where the pin's one target clears only in BAPIWFire's destructor, which
	// wraps only the plan on a seen soldier here. Settle: BBPFireInfantery's BAPIWFire on every fire plan.
	firing_target_ = kNoHandle;
	squad_firing_target_ = kNoHandle;
	if (sensing_ != nullptr) {
		sensing_->reset();
	}
	pose_test_target_ = -1;
}

void BotMain::attach_senses(const SenseServices &p_services) {
	sensing_.reset();
	senses_ = std::make_unique<BotSenses>(*this, p_services);
	sensing_ = std::make_unique<SensingAgent>(*this, *this, *senses_, p_services);
}

void BotMain::detach_senses() {
	sensing_.reset();
	senses_.reset();
}

void BotMain::set_quad_seen() {
	++stats_.quads_seen;
	if (sensing_ != nullptr) {
		sensing_->set_quad_seen();
	}
}

void BotMain::set_sensed_new_object() {
	++stats_.sensed_new_objects;
	if (sensing_ != nullptr) {
		sensing_->set_sensed_new_object();
	}
}

void BotMain::set_move_direction(const Vec2 &p_direction) {
	if (sensing_ != nullptr) {
		sensing_->set_move_direction(p_direction);
	}
}

void BotMain::set_sense_state(const SenseState &p_state) {
	sense_ = p_state;
	plan_.set_camera(sense_.camera_valid ? &sense_.camera : nullptr);
}

bool BotMain::sense_camera(Transform &r_camera) const {
	if (!sense_.camera_valid) {
		return false;
	}
	r_camera = sense_.camera;
	return true;
}

void BotMain::set_pose_status(int p_pose, uint32_t p_handle, bool p_visible, bool p_hit) {
	pose_test_target_ = int(p_handle);
	const size_t first = p_pose == int(SoldierPose::Crouching) ? 0 : 2;
	pose_test_results_[first] = p_visible;
	pose_test_results_[first + 1] = p_hit;
}

void BotMain::heard_object(uint32_t p_information) {
	if (senses_ != nullptr) {
		senses_->event_heard_object(p_information);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (event_projectile hands the round to the senses).
void BotMain::event_projectile(std::unique_ptr<FireObject> p_fire, uint32_t p_handle) {
	++stats_.incoming_projectiles;
	if (senses_ != nullptr) {
		senses_->event_projectile(std::move(p_fire), p_handle);
	}
}

// WHY: the pin's bot always has its agent; a bot the host gives none only counts the sighting.
void BotMain::set_seen_new_enemy(const Information &p_enemy) {
	++stats_.seen_new_enemies;
	if (communication_ != nullptr) {
		communication_->set_seen_new_enemy(p_enemy, player_id_, side_);
	}
}

void BotMain::attach_communication(const RadioVoices &p_voices, RadioComm &r_hub) {
	communication_ = std::make_unique<CommunicationAgent>(p_voices, r_hub);
}

void BotMain::update_communication() {
	if (communication_ != nullptr) {
		communication_->update(double(body_.tick()) * sim::kTickSeconds, player_id_, side_);
	}
}

void BotMain::call_for_medic() {
	if (communication_ != nullptr) {
		communication_->call_for_medic(double(body_.tick()) * sim::kTickSeconds, true);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (setFiringTarget: a new target stamps the game time,
// and the fire correction and tracked projectile it also resets are not ported).
void BotMain::set_firing_target(uint32_t p_handle) {
	if (firing_target_ == p_handle) {
		return;
	}
	firing_target_ = p_handle;
	firing_target_time_ = body_.tick();
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPIWFire.cpp @c47317b (a plan's wrapper sets isFiring from its
// construction to its destruction; BBPFireInfantery, BBPMedicAssist and BBPRevive build one).
// INFERRED: the port's plans of those behaviours (Resupply is MedicAssist's ammo arm) stand for the wrapped plans.
// Settle: port the patterns' BAPIWFire wrappers.
bool BotMain::is_firing() const {
	const InfantryBehaviour b = behaviour();
	return is_firing_ ||
			(has_plan() &&
					(b == InfantryBehaviour::FireInfantery || b == InfantryBehaviour::MedicAssist ||
							b == InfantryBehaviour::Revive || b == InfantryBehaviour::Resupply));
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPIdleInfantery.cpp @c47317b (the idle pattern wraps
// its plan in BAPIWIdle, which marks the squad member idle while the plan lives).
bool BotMain::is_idle() const {
	return has_plan() && current_ != nullptr && behaviour() == InfantryBehaviour::Idle;
}

void BotMain::set_input(int p_input, float p_value) {
	if (p_value > 0.0f) {
		body_.press(PlayerInputMap(p_input));
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (shotsFired(int, unsigned) hands the bot's
// senses event_seenObject, neither direct nor flag 0x40).
void BotMain::seen_object(uint32_t p_handle, const Vec3 &p_position, uint32_t p_part, Information &r_information) {
	if (senses_ != nullptr) {
		senses_->event_seen_object(p_handle, p_position, p_part, r_information, false, false);
	}
}

void BotMain::update_bot(bool p_alive, bool p_new_life) {
	alive_ = p_alive;
	if (p_new_life) {
		reset();
	}
}

// STAND-IN: the host body's perception still runs beside BotSenses and answers the behaviours' situations. Settle: the
// faithful urgencies read BotSenses alone.
void BotMain::see(double p_slice) {
	body_.see();
	if (senses_ != nullptr) {
		senses_->see(p_slice);
	}
}

// STAND-IN: a plan whose body senses changed counts as a default plan, so the unplanned queue takes the bot; BF2's
// updateSensing only forwards to the senses. Settle: drop the host perception once the behaviours read BotSenses.
void BotMain::update_sensing(double p_slice) {
	body_.update_sensing();
	if (senses_ != nullptr) {
		senses_->update_sensing(p_slice);
	}
	if (!plan_invalid_ && body_.senses() != decided_senses_) {
		has_default_plan_ = true;
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (stepMoveInclination: below 0.01 to zero, else by
// 0.8, and the decision's delta enters at 0.2).
void BotMain::step_move_inclination() {
	move_inclination_ = move_inclination_ <= 0.01f ? 0.0f : move_inclination_ * 0.8f;
	move_inclination_ = move_inclination_delta_ * 0.2f + move_inclination_;
	move_inclination_delta_ = 0.0f;
}

// STAND-IN: the queues' time-slice ageing is left out (game time stands still inside one update), and the held input is
// kept until the new plan's first run, where BF2 resets all controls. Settle: port both and compare decisions.
int BotMain::decision_making(double) {
	const sim::Tick tick = body_.tick();
	const double now = double(tick) * sim::kTickSeconds;
	const bool unplanned = plan_invalid_ || (current_ == nullptr && pattern_ < 0) || body_.senses() != decided_senses_;
	step_move_inclination();
	++stats_.decisions;
	++(unplanned ? stats_.unplanned : stats_.planned);
	calculate_mods();
	const int last = memory_.last_behaviour;
	if (plan_invalid_) {
		memory_.last_behaviour = -1;
		memory_.chosen_time = now;
	}
	std::array<float, kBotBehaviourCount> modifiers{};
	for (size_t i = 0; i < behaviour_count_; ++i) {
		modifiers[i] = behaviour_urgencies_[i];
		if (!plan_invalid_ && last != -1) {
			modifiers[i] *= memory_.modify_behaviour_urgency(*behaviours_[i], now) *
					tuning_.binding_rows[size_t(equipment_)][size_t(last)][i];
		}
		// STAND-IN: every behaviour is recalculated, so a 0 weight gives urgency 0; the pin recalculates only an urgency above
		// 0 and keeps the last one otherwise. Settle: follow decisionMaking @c47317b once weights never switch one off.
		behaviours_[i]->calculate_urgency(this, modifiers[i]);
	}
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (decisionMaking refreshes a behaviour only while
	// its weighted urgency is above 0).
	// STAND-IN: a pattern's weight is its slot's, without the personality, memory, order and last-behaviour factors or
	// the current vehicle's mod row, which cover the eleven. Settle: one behaviour index space in BotMain.
	for (size_t i = 0; i < patterns_->slots().size(); ++i) {
		const PatternSlot &slot = patterns_->slots()[i];
		if (0.0f < slot.weight) {
			slot.behaviour->calculate_urgency(*patterns_, true, slot.weight);
			++stats_.pattern_refreshed[i];
		}
	}
	bool merge = plan_invalid_ || merger_->has_changed(this, kQuotientLow, kQuotientHigh);
	BotBehaviour *winner = nullptr;
	for (size_t attempt = 0; attempt <= behaviour_count_; ++attempt) {
		if (merge) {
			merger_->update_active_urgency(this);
		}
		if (const int slot = patterns_->slot_of(merger_->chosen_generator()); slot >= 0) {
			choose_pattern(size_t(slot), merger_->active_urgency(this), now);
			return 1;
		}
		winner = static_cast<BotBehaviour *>(merger_->chosen_generator());
		float urgency = merger_->active_urgency(this);
		if (winner == nullptr) {
			// STAND-IN: with every urgency 0 the bot idles, where BF2 uses the merger's choice without a null check. Settle: BF2's
			// behaviour when no urgency is positive.
			winner = behaviours_[size_t(InfantryBehaviour::Idle)].get();
			urgency = 0.0f;
		}
		const bool was_active = winner == current_ && !plan_invalid_;
		if (winner->plan(plan_, was_active)) {
			if (current_ != nullptr && current_ != winner) {
				current_->deactivate();
			}
			current_ = winner;
			if (pattern_ >= 0) {
				pattern_ = -1;
				patterns_->clear();
			}
			chosen_urgency_ = urgency;
			plan_invalid_ = false;
			has_default_plan_ = false;
			++stats_.chosen[size_t(winner->kind())];
			break;
		}
		// STAND-IN: a behaviour whose plan is refused re-merges without it, where BF2's generatePlan returns no plan and
		// marks the plan invalid. Settle: port the behaviour patterns' plan generation.
		winner->refuse(tick);
		winner->calculate_urgency(this, modifiers[size_t(winner->kind())]);
		merge = true;
		++stats_.refusals;
	}
	memory_.last_behaviour = int(winner->kind());
	memory_.chosen_time = now;
	decided_senses_ = body_.senses();
	return 1;
}

// STAND-IN: the plan-execution body is openBF3's own; a failed plan releases the body's held input as BF2's
// resetAllControls does. Settle: port planExecution once the BAP actions drive PlayerInput.
void BotMain::plan_execution(double) {
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (planExecution deletes an invalid plan, so its
	// BAPIWFire ends the fire).
	if (plan_invalid_) {
		plan_.clear(plan_.activity());
		return;
	}
	// STAND-IN: a pattern's plan runs under the idle activity, as the host body's activities name the infantry
	// behaviours. Settle: drop the activities once every behaviour runs a ported pattern.
	body_.begin_plan(pattern_ >= 0 ? InfantryActivity::Idle : plan_.activity());
	bool executed = false;
	if (pattern_ >= 0) {
		bool pattern_ok = true;
		bool finished = false;
		patterns_->run(pattern_ok, finished);
		++stats_.pattern_plan_runs;
		executed = pattern_ok && !finished;
	} else {
		executed = plan_.execute(this);
	}
	const bool ok = body_.end_plan() && executed;
	if (!ok) {
		plan_invalid_ = true;
		if (pattern_ >= 0) {
			plan_lock_ = false;
			patterns_->reset_all_controls(true, true, true);
		}
		body_.reset_controls();
		++stats_.plan_failures;
		if (sensing_ != nullptr) {
			sensing_->clear_plan_target_information();
		}
	}
	if (sensing_ != nullptr) {
		sensing_->update();
		if (sensing_->plan() != nullptr) {
			sensing_->disallow_override(true);
			sensing_->execute_plan();
			sensing_->disallow_override(false);
		}
	}
}

// STAND-IN: only the stalled-plan count; BF2's releases of lie, fire, alt-fire and reload after 15 stalled ticks are
// left out. Settle: port them once a plan can run out of budget.
void BotMain::update_player_action(bool p_stalled) {
	stalled_plan_ticks_ = p_stalled ? stalled_plan_ticks_ + 1 : 0;
}

void BotMain::rearm(const Information &p_equipment, const WeaponInfoManager &p_weapons, double p_time_increase) {
	if (man_down_) {
		return;
	}
	rearm_timer_ += p_time_increase;
	if (rearm_timer_ <= kRearmPeriod) {
		return;
	}
	IPIArmament *const armament = p_equipment.armament();
	if (armament != nullptr) {
		const std::vector<uint32_t> weapons = armament->weapons();
		for (const uint32_t handle : weapons) {
			if (handle == kNoHandle) {
				continue;
			}
			if (WeaponInfo *const weapon = p_weapons.information(handle)) {
				armament->rearm(*weapon, kRearmPercent, side_);
			}
		}
	}
	rearm_timer_ = 0.0;
}

// STAND-IN: updateBotVehicle and updateBot are cut to the plan, memory, behaviour and ground list resets, without the
// air arm's WPAltitudeMoveTo; the host gives the equipment. Settle: port them once vehicles carry AI objects.
bool BotMain::update_bot_vehicle() {
	plan_invalid_ = true;
	has_default_plan_ = false;
	plan_lock_ = false;
	return true;
}

bool BotMain::update_bot() {
	if (current_equipment_ == kNoHandle) {
		return false;
	}
	for (size_t i = 0; i < behaviour_count_; ++i) {
		behaviours_[i]->reset(this);
	}
	for (const PatternSlot &slot : patterns_->slots()) {
		slot.behaviour->reset(this);
	}
	calculate_mods();
	merger_->update_active_urgency(this);
	memory_ = BotMemory{};
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (updateBot ends on an empty waypoint list).
	// STAND-IN: laid at the origin, where the pin lays it at the bot's position; it takes the position on its first
	// urgency read, as the host body has no state between steps. Settle: lay it at the position the body keeps.
	empty_waypoints_ = std::make_unique<WPEmpty>(Vec3{});
	squad_waypoints_ = nullptr;
	return true;
}

void BotMain::reset_assigned_areas() {
	assigned_areas_[0] = -1;
	assigned_areas_[2] = -1;
}

void BotMain::update_pathfinding(bool &r_first, bool *r_second) {
	r_first = false;
	if (r_second != nullptr) {
		*r_second = false;
	}
}

// WHY: the squad member owns the lists it lays on its bot, so a bot leaving the member drops the one it follows.
void BotMain::set_squad_member(SquadMember *p_member) {
	squad_member_ = p_member;
	if (p_member == nullptr) {
		squad_waypoints_ = nullptr;
	}
}

WaypointList *BotMain::waypoints() const {
	return squad_waypoints_ != nullptr ? squad_waypoints_ : empty_waypoints_.get();
}

// STAND-IN: a bot answers its squad member's vehicle radius and is never airborne, where the pin's getUrgency reads the
// equipment's physical radius and BotMain's airborne flag. Settle: one Information pool and an aircraft-flying bot.
WaypointBot BotMain::waypoint_bot() const {
	WaypointBot out;
	out.side = side_;
	out.smallest_radius = squad_member_ != nullptr ? squad_member_->vehicle_radius() : 0.0f;
	return out;
}

void BotMain::insert_behaviour_information(float p_weight, const Vec3 &p_position, uint8_t p_index) {
	if (sensing_ != nullptr) {
		sensing_->insert_behaviour_information(p_weight, p_position, p_index);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotNavigation.cpp @c47317b (setGrenadeWarning keeps the grenade's
// position, time and flag; getGrenadeWarning answers the time left of 2.8 s from it).
// STAND-IN: the warning lives on BotMain, as BotMain runs no BotNavigation. Settle: run BotNavigation through BotMain.
void BotMain::set_grenade_warning(const Vec3 &p_position, double p_time, bool p_flag) {
	++stats_.grenade_warnings;
	grenade_time_ = p_time;
	grenade_position_ = p_position;
	grenade_flag_ = p_flag;
}

bool BotMain::grenade_warning(Vec3 &r_position, double &r_time_left) const {
	const double now = double(body_.tick()) * sim::kTickSeconds;
	r_position = grenade_position_;
	r_time_left = kGrenadeWarningSeconds - (now - grenade_time_);
	return r_time_left > 0.0;
}

bool BotMain::join_squad(int p_squad) {
	squad_ = p_squad;
	return true;
}

InfantryBehaviour BotMain::behaviour() const {
	return current_ != nullptr ? current_->kind() : InfantryBehaviour::Idle;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (decisionMaking: an invalid plan is dropped, the
// chosen behaviour's generatePlan replaces the active one, a changed plan resets the controls and no plan is invalid).
// STAND-IN: a pattern's choice leaves the memory without a last behaviour, as the binding rows cover the eleven
// infantry behaviours. Settle: one behaviour index space in BotMain.
void BotMain::choose_pattern(size_t p_slot, float p_urgency, double p_now) {
	if (current_ != nullptr) {
		current_->deactivate();
		current_ = nullptr;
	}
	if (plan_invalid_) {
		patterns_->set_plan(nullptr);
	}
	if (pattern_ != int(p_slot) && sensing_ != nullptr) {
		sensing_->clear_plan_target_information();
	}
	const BAPStatement *const before = patterns_->plan();
	const BAPStatement *const plan = patterns_->slots()[p_slot].behaviour->generate_plan(*patterns_);
	if (plan != before) {
		patterns_->reset_all_controls(true, true, true);
	}
	pattern_ = int(p_slot);
	chosen_urgency_ = p_urgency;
	memory_.last_behaviour = -1;
	memory_.chosen_time = p_now;
	decided_senses_ = body_.senses();
	// STAND-IN: with no plan the bot stays without one, where the pin's planExecution has the
	// equipment's default behaviour generate one. Settle: port planExecution's getDefaultBehaviour plan.
	plan_invalid_ = plan == nullptr;
	if (plan != nullptr) {
		has_default_plan_ = false;
		++stats_.pattern_chosen[p_slot];
	}
}

float BotMain::weighted_urgency(InfantryBehaviour p_behaviour) const {
	return size_t(p_behaviour) < behaviour_count_ ? behaviours_[size_t(p_behaviour)]->urgency_value() : 0.0f;
}

}
