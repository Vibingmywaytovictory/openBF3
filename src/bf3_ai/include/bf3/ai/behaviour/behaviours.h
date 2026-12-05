// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BotBehaviour.h and BotBehaviour.cpp @c47317b
#pragma once

#include "bf3/ai/behaviour/curves.h"
#include "bf3/ai/behaviour/urgency_merger.h"
#include "bf3/ai/bot/infantry.h"
#include "bf3/core/util/key_values.h"
#include "bf3/sim/sim_types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace bf3::ai {

class BotMain;
class BotPlan;
class Information;
struct SquadGoal;

enum class InfantryBehaviour : uint8_t {
	Revive,
	FireInfantery,
	TakeCoverInfantry,
	Avoid,
	MoveTo,
	Random,
	Idle,
	MedicAssist,
	CallForMedic,
	Resupply,
	Change
};
inline constexpr size_t kInfantryBehaviourCount = 10;
inline constexpr size_t kBotBehaviourCount = 11;
std::string_view infantry_behaviour_kind(InfantryBehaviour p_behaviour);

// STAND-IN: three fixed equipment classes, where BF2's are the vehicles its AI files name for setVehicleMods.
// Settle: follow OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AIConsole.cpp @c47317b once BF3 vehicle kinds are named.
enum class EquipmentClass : uint8_t { Infantry, Tank, Car };
inline constexpr size_t kEquipmentClassCount = 3;
inline constexpr std::array<std::string_view, kEquipmentClassCount> kEquipmentClassNames = { "Infantry", "Tank",
	"Car" };

struct BehaviourCurve {
	float weight = 0.0f;
	float slope = 0.0f;
	float offset = 0.0f;

	bool operator==(const BehaviourCurve &) const = default;
};

using BehaviourRow = std::array<float, kBotBehaviourCount>;

constexpr std::array<std::array<BehaviourRow, kBotBehaviourCount>, kEquipmentClassCount> unit_binding_rows() {
	std::array<std::array<BehaviourRow, kBotBehaviourCount>, kEquipmentClassCount> out{};
	for (auto &k : out) {
		for (BehaviourRow &row : k) {
			row.fill(1.0f);
		}
	}
	return out;
}

struct BehaviourTuning {
	std::array<BehaviourCurve, kBotBehaviourCount> curves{};
	std::array<BehaviourRow, kEquipmentClassCount> class_weights{};
	std::array<std::array<BehaviourRow, kBotBehaviourCount>, kEquipmentClassCount> binding_rows = unit_binding_rows();
	bool change = false;
	// STAND-IN: every bb.* default from here to order_detour_m is hand-picked (the shipped bot_tuning.cfg repeats them).
	// Settle: values from BF2's AI files or retail bot footage.
	float squad_far_m = 15.0f;
	float squad_arrive_m = 3.0f;
	float mission_arrive_m = 10.0f;
	float hunt_near_m = 30.0f;
	float assist_radius_m = 15.0f;
	float assist_below_hp = 80.0f;
	float call_below_hp = 50.0f;
	float call_radius_m = 40.0f;
	float call_s = 8.0f;
	float assist_s = 8.0f;
	float rethrow_s = 3.0f;
	float throw_m = 2.0f;
	uint32_t resupply_used_mags = 1;
	float order_detour_m = 0.0f;

	bool operator==(const BehaviourTuning &) const = default;
};

inline constexpr std::string_view kBehaviourSettingsPrefix = "bb.";
bool is_behaviour_key(std::string_view p_key);
core::KeyOutcome parse_behaviour_setting(std::string_view p_key, std::string_view p_value, BehaviourTuning &r_tuning);
std::string format_behaviour_tuning(const BehaviourTuning &p_tuning);

class BotBehaviour : public UrgencyGenerator {
public:
	BotBehaviour(InfantryBehaviour p_kind, const UrgeCurve &p_curve, InfantryBody &r_body);

	InfantryBehaviour kind() const { return kind_; }
	float situation_value() const { return situation_; }
	float urgency_value() const { return urgency_; }
	const UrgeCurve &urge_curve() const { return curve_; }

	float urgency(Bot *p_bot) override;
	float active_urgency(Bot *p_bot) override;
	float update_active_urgency(Bot *p_bot) override;
	bool has_changed_target(Bot *p_bot) override;
	bool quotient_changed(Bot *p_bot, float p_low, float p_high) override;
	bool has_changed(Bot *p_bot, float p_low, float p_high) override;
	UrgencyGenerator *chosen_generator() override { return this; }
	void reset(Bot *p_bot) override;
	virtual float calculate_urgency(Bot *p_bot, float p_modifier);

	void refuse(sim::Tick p_tick) { refused_tick_ = p_tick; }
	virtual bool plan(BotPlan &r_script, bool p_was_active) = 0;
	virtual void deactivate() {}

protected:
	virtual float situation() = 0;
	virtual int target() const { return 0; }

	InfantryBehaviour kind_;
	const UrgeCurve &curve_;
	InfantryBody &body_;
	float situation_ = 0.0f;
	float urgency_ = 0.0f;
	float active_urgency_ = 1e-5f;
	bool target_changed_ = true;
	int target_ = 0;
	sim::Tick refused_tick_ = UINT32_MAX;
};

class BBRevive final : public BotBehaviour {
public:
	BBRevive(const UrgeCurve &p_curve, InfantryBody &r_body) :
			BotBehaviour(InfantryBehaviour::Revive, p_curve, r_body) {}
	bool plan(BotPlan &r_script, bool p_was_active) override;

protected:
	float situation() override;
};

class BBFireInfantery final : public BotBehaviour {
public:
	enum class Mode : uint8_t { None, Throwing, Sight, Throw, Blind, Vehicle, Seat };

	BBFireInfantery(const UrgeCurve &p_curve, InfantryBody &r_body) :
			BotBehaviour(InfantryBehaviour::FireInfantery, p_curve, r_body) {}
	bool plan(BotPlan &r_script, bool p_was_active) override;
	Mode mode() const { return mode_; }

protected:
	float situation() override;
	int target() const override { return int(mode_); }

private:
	Mode mode_ = Mode::None;
};

class BBTakeCoverInfantry final : public BotBehaviour {
public:
	enum class Phase : uint8_t { None, Move, Wait };
	enum class Want : uint8_t { None, Start, Move, WaitFromMove, Wait };

	BBTakeCoverInfantry(const UrgeCurve &p_curve, InfantryBody &r_body) :
			BotBehaviour(InfantryBehaviour::TakeCoverInfantry, p_curve, r_body) {}
	bool plan(BotPlan &r_script, bool p_was_active) override;
	void deactivate() override { phase_ = Phase::None; }
	void reset(Bot *p_bot) override;
	Phase phase() const { return phase_; }

protected:
	float situation() override;
	int target() const override { return int(want_); }

private:
	Phase phase_ = Phase::None;
	Want want_ = Want::None;
};

class BBAvoid final : public BotBehaviour {
public:
	BBAvoid(const UrgeCurve &p_curve, InfantryBody &r_body) : BotBehaviour(InfantryBehaviour::Avoid, p_curve, r_body) {}
	bool plan(BotPlan &r_script, bool p_was_active) override;

protected:
	float situation() override;
};

class BBMoveTo final : public BotBehaviour {
public:
	BBMoveTo(const UrgeCurve &p_curve, InfantryBody &r_body, const BotMain &p_bot, const SquadGoal &p_goal,
			const BehaviourTuning &p_tuning, const int &p_ordered) :
			BotBehaviour(InfantryBehaviour::MoveTo, p_curve, r_body), bot_(p_bot), goal_(p_goal), tuning_(p_tuning),
			ordered_(p_ordered) {}
	bool plan(BotPlan &r_script, bool p_was_active) override;
	bool following_squad() const { return squad_; }
	bool following_list() const { return list_; }
	bool holding() const { return squad_ && hold_; }

protected:
	float situation() override;
	int target() const override { return (squad_ ? 1 : 0) | (hold_ ? 2 : 0) | (list_ ? 4 : 0) | (list_serial_ << 3); }

private:
	const BotMain &bot_;
	const SquadGoal &goal_;
	const BehaviourTuning &tuning_;
	const int &ordered_;
	bool squad_ = false;
	bool hold_ = false;
	bool list_ = false;
	int list_serial_ = 0;
	Vec3 list_goal_{};
};

class BBRandom final : public BotBehaviour {
public:
	BBRandom(const UrgeCurve &p_curve, InfantryBody &r_body, BotMain &r_bot) :
			BotBehaviour(InfantryBehaviour::Random, p_curve, r_body), bot_(r_bot) {}
	float calculate_urgency(Bot *p_bot, float p_modifier) override;
	float calculate_urgency(bool p_active);
	bool plan(BotPlan &r_script, bool p_was_active) override;
	void reset(Bot *p_bot) override;
	bool is_initiated() const { return initiated_; }
	bool grenade_warning() const { return grenade_warning_; }

protected:
	float situation() override { return situation_; }

private:
	BotMain &bot_;
	bool initiated_ = false;
	bool grenade_warning_ = false;
	double warning_time_ = 0.0;
	double grenade_time_ = 0.0;
	Vec3 grenade_position_{};
};

class BBIdle final : public BotBehaviour {
public:
	BBIdle(const UrgeCurve &p_curve, InfantryBody &r_body, BotMain &r_bot) :
			BotBehaviour(InfantryBehaviour::Idle, p_curve, r_body), bot_(r_bot) {
		reset(nullptr);
	}
	float calculate_urgency(Bot *p_bot, float p_modifier) override;
	bool plan(BotPlan &r_script, bool p_was_active) override;
	void reset(Bot *p_bot) override;
	double wait_start_time() const { return wait_start_time_; }
	bool waiting_for_pickup() const { return waiting_for_pickup_; }
	float health_at_wait_start() const { return health_at_wait_start_; }
	int pickup_player() const { return pickup_player_; }

protected:
	float situation() override { return situation_; }

private:
	void wait_for_pickup(const Information &p_equipment, bool p_moving, float p_modifier, float &r_urgency,
			int &r_pickup_player, bool &r_active);
	bool free_position(uint32_t p_equipment, int p_side) const;

	BotMain &bot_;
	double wait_start_time_ = 0.0;
	bool waiting_for_pickup_ = false;
	float health_at_wait_start_ = 0.0f;
	int pickup_player_ = -1;
};

class BBMedicAssist final : public BotBehaviour {
public:
	BBMedicAssist(const UrgeCurve &p_curve, InfantryBody &r_body) :
			BotBehaviour(InfantryBehaviour::MedicAssist, p_curve, r_body) {}
	bool plan(BotPlan &r_script, bool p_was_active) override;
	bool repairing() const { return repair_; }

protected:
	float situation() override;
	int target() const override { return repair_ ? 1 : 0; }

private:
	bool repair_ = false;
};

class BBCallForMedic final : public BotBehaviour {
public:
	BBCallForMedic(const UrgeCurve &p_curve, InfantryBody &r_body) :
			BotBehaviour(InfantryBehaviour::CallForMedic, p_curve, r_body) {}
	bool plan(BotPlan &r_script, bool p_was_active) override;

protected:
	float situation() override;
};

// STAND-IN: BBResupply (support's ammo bag) is a separate behaviour, where BF2's BBMedicAssist also scores the support
// kit's ammo targets by ammo ratio and distance. Settle: follow OpenBF2 AIBotBehaviour/BBMedicAssist.cpp @c47317b.
class BBResupply final : public BotBehaviour {
public:
	BBResupply(const UrgeCurve &p_curve, InfantryBody &r_body) :
			BotBehaviour(InfantryBehaviour::Resupply, p_curve, r_body) {}
	bool plan(BotPlan &r_script, bool p_was_active) override;

protected:
	float situation() override;
};

class BBChange final : public BotBehaviour {
public:
	BBChange(const UrgeCurve &p_curve, InfantryBody &r_body) :
			BotBehaviour(InfantryBehaviour::Change, p_curve, r_body) {}
	bool plan(BotPlan &r_script, bool p_was_active) override;

protected:
	float situation() override;
	int target() const override { return choice_; }

private:
	int choice_ = 0;
};

}
