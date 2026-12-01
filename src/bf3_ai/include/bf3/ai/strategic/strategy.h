// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/StrategyManager.h @c47317b (StrategyManager)
#pragma once

#include "bf3/ai/behaviour/behaviours.h"
#include "bf3/ai/bot/waypoints.h"
#include "bf3/ai/squad/squad_coordinator.h"
#include "bf3/ai/squad/squad_world.h"
#include "bf3/ai/strategic/sai.h"
#include "bf3/ai/strategic/strategic_object.h"
#include "bf3/ai/strategic/strategy_model.h"
#include "bf3/core/util/key_values.h"

#include <array>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::ai {

class SquadManager;

inline constexpr std::string_view kStrategyHunt = "Hunt";
inline constexpr std::string_view kStrategySpread = "Spread";
inline constexpr std::string_view kNoStrategies = "No Strategies";
inline constexpr std::string_view kNoPrerequisites = "No Prerequisites";
inline constexpr std::string_view kNullStrategy = "NULL";

struct StrategyTuning {
	// STAND-IN: every sai.* default to the order weights is hand-picked (the shipped bot_tuning.cfg repeats them).
	// Settle: BF2's strategy files for the period and order weights.
	uint32_t sai_period_ticks = 30;
	uint32_t squad_updates_per_tick = 2;
	float hunt_heat = 2.0f;
	float hunt_keep = 0.5f;
	std::array<float, kInfantryBehaviourCount> order{ { 1.0f, 1.0f, 1.0f, 1.0f, 1.5f, 0.4f, 1.0f, 1.0f, 0.4f, 1.0f } };

	bool operator==(const StrategyTuning &) const = default;
};

inline constexpr std::string_view kStrategySettingsPrefix = "sai.";
bool is_strategy_key(std::string_view p_key);
core::KeyOutcome parse_strategy_setting(std::string_view p_key, std::string_view p_value, StrategyTuning &r_tuning);
std::string format_strategy_tuning(const StrategyTuning &p_tuning);

struct ObjectStrategyModifier {
	std::string object_name;
	Strategy *strategy = nullptr;
	float modifier = 1.0f;
};

class StrategyManager {
public:
	explicit StrategyManager(const AIStrategicObjectManager *p_objects = nullptr) : objects_(p_objects) {}
	virtual ~StrategyManager() = default;
	StrategyManager(const StrategyManager &) = delete;
	StrategyManager &operator=(const StrategyManager &) = delete;

	virtual void reset();

	Strategy *active_strategy() const { return active_strategy_; }
	const std::string &active_strategy_name() const { return active_strategy_name_; }
	StrategyPrerequisite *active_prerequisite() const { return active_prerequisite_; }
	const std::string &active_prerequisite_name() const { return active_prerequisite_name_; }
	StrategyCondition *active_condition() const;
	std::string active_condition_name() const;
	Strategy *forced_strategy(int p_side) const { return forced_[size_t(p_side - 1)]; }

	Strategy *strategy(const std::string &p_name) const;
	StrategyCondition *condition(const std::string &p_name) const;
	StrategyPrerequisite *prerequisite(const std::string &p_name) const;
	Strategy *set_active_strategy(const std::string &p_name);
	StrategyPrerequisite *set_active_prerequisite(const std::string &p_name);
	StrategyCondition *set_active_condition(const std::string &p_name);
	bool set_prerequisite(const std::string &p_name);
	std::string force_strategy(const std::string &p_name, int p_side);
	bool create_strategy(const std::string &p_name);
	bool create_prerequisite(const std::string &p_name);
	bool add_condition(const std::string &p_name, float p_weight = 1.0f);
	bool add_specific_object_modifier(const std::string &p_name, float p_modifier);
	bool add_required_preceding_strategy(const std::string &p_name);
	bool add_prohibited_preceding_strategy(const std::string &p_name);
	void complete_strategies();
	void complete_conditions();
	std::string list_strategies() const;
	std::string list_prerequisites() const;
	std::string list_conditions() const;
	bool create_constant_condition(const std::string &p_name, StrategyCondition::CompareType p_compare_type,
			StrategyCondition::Compare p_compare, StrategyCondition::Side p_side,
			StrategyCondition::Conditional p_conditional, float p_constant);
	bool create_homogenous_condition(const std::string &p_name, StrategyCondition::CompareType p_compare_type,
			StrategyCondition::Compare p_compare, StrategyCondition::Conditional p_conditional);
	bool create_heterogeneous_condition(const std::string &p_name, StrategyCondition::CompareType p_compare_type,
			StrategyCondition::Compare p_compare, StrategyCondition::Side p_side,
			StrategyCondition::Conditional p_first, StrategyCondition::Conditional p_second);
	bool create_area_condition(const std::string &p_name, const std::string &p_area_name, StrategicStatus p_status);
	const std::list<ObjectStrategyModifier> &object_modifiers() const { return object_modifiers_; }

private:
	bool insert_condition(const std::string &p_name, std::unique_ptr<StrategyCondition> p_condition);

	const AIStrategicObjectManager *objects_ = nullptr;
	std::string active_strategy_name_{ kNoStrategies };
	Strategy *active_strategy_ = nullptr;
	std::map<std::string, std::unique_ptr<Strategy>> strategies_;
	std::list<ObjectStrategyModifier> object_modifiers_;
	std::string active_prerequisite_name_;
	StrategyPrerequisite *active_prerequisite_ = nullptr;
	std::map<std::string, std::unique_ptr<StrategyPrerequisite>> prerequisites_;
	std::map<std::string, std::unique_ptr<StrategyCondition>> conditions_;
	std::string active_condition_name_;
	std::list<SCArea *> areas_;
	std::array<Strategy *, 2> forced_{};
};

class StrategyHeat {
public:
	virtual ~StrategyHeat() = default;
	virtual float area_heat(const AIStrategicArea &p_area) const = 0;
};

class StrategicSquadArea final : public SquadArea {
public:
	explicit StrategicSquadArea(const AIStrategicArea &p_area) : area_(&p_area) {}

	int index() const override { return area_->index(); }
	int status(int p_side) const override { return int(area_->status(p_side)); }
	bool is_takeable() const override { return area_->is_area_takeable(); }
	bool control_point(Vec3 &r_position, float &r_radius) const override {
		return area_->control_point_position_and_radius(r_position, r_radius);
	}
	// INFERRED: an area made from a control point carries BF2's ControlPoint type flag, which openBF3 does not set.
	// Settle: BF2's area type flags for a Conquest flag area.
	bool is_control_point() const override { return area_->from_control_point(); }
	Vec2 position(int p_side) const override { return area_->position(p_side); }
	Vec3 order_position(int p_map) const override { return area_->order_position(p_map); }
	float size(int p_side) const override { return area_->size(p_side); }
	bool inside(const Vec3 &p_position) const override { return area_->is_inside(p_position); }
	float height() const override { return area_->height(); }
	bool order_goals(const SquadOrderRequest &p_request, AIRandom &r_random, SquadOrderGoals &r_goals,
			float &r_radius) const override;
	const AIStrategicArea &area() const { return *area_; }

private:
	const AIStrategicArea *area_;
};

class StrategicWaypointAreas final : public WaypointAreas {
public:
	StrategicWaypointAreas(const AIStrategicObjectManager &p_objects, AIRandom &r_random) :
			objects_(&p_objects), random_(&r_random) {}

	bool exists(int p_area) const override { return objects_->strategic_object(p_area) != nullptr; }
	bool owned(int p_area, int p_side) const override;
	bool inside(int p_area, const Vec3 &p_position) const override;
	float size(int p_area, int p_side) const override;
	void randomize_position(int p_area, int p_side, float p_fraction, Vec3 &r_position) const override;

private:
	const AIStrategicObjectManager *objects_;
	AIRandom *random_;
};

struct StrategyStats {
	uint64_t missions = 0;
	uint64_t hunt_missions = 0;
	uint64_t spread_missions = 0;
	uint64_t attack_missions = 0;
	uint64_t defend_missions = 0;
	uint64_t released = 0;
	uint64_t defence_withheld = 0;
};

// STAND-IN: the Hunt and Spread decisions are openBF3's own, in place of BF2's scored strategies from its AI files.
// Settle: port BF2's strategies (AIDefaultStrategies.ai) for each mode.
class StrategyDecisions final : public SaiDecisions {
public:
	StrategyDecisions(StrategyManager &r_manager, SquadManager &r_squads, AIStrategicObjectManager &r_objects,
			const StrategyHeat *p_heat, const StrategyTuning &p_tuning);

	void choose_strategy(Sai &r_sai) override;
	void modify_strategic_objects_temperatures(Sai &r_sai) override;
	void update_bot_positions(Sai &r_sai) override;
	void update_distribution(Sai &r_sai) override;
	void distribute_resources(Sai &r_sai) override;
	void distribute_defence(Sai &r_sai) override;
	void distribute_attack(Sai &r_sai) override;
	void distribute_with_no_areas(Sai &r_sai) override;
	int release_squads_from_object(Sai &r_sai, int p_object, int p_side) override;

	size_t area_count() const { return areas_.size(); }
	const StrategicSquadArea &area(size_t p_index) const { return areas_[p_index]; }
	int squad_area(int p_side, int p_squad) const;
	int hunted_area(int p_side) const { return hunted_[size_t(p_side - 1)]; }
	const Strategy *active_strategy(int p_side) const { return active_[size_t(p_side - 1)]; }
	std::string active_strategy_name(int p_side) const;
	uint64_t changes(int p_side) const { return changes_[size_t(p_side - 1)]; }
	const StrategyStats &stats() const { return stats_; }

private:
	bool free_for_mission(const SquadCoordinator &p_squad) const;
	bool led_by_bot(const SquadCoordinator &p_squad) const;
	float supply(int p_side, size_t p_area, int p_type) const;
	bool squad_position(const SquadCoordinator &p_squad, Vec3 &r_position) const;
	int nearest_area(const Vec3 &p_position, const std::vector<uint8_t> *p_skip) const;
	int least_visited_area(int p_side, const Vec3 &p_position, const std::vector<uint8_t> &p_skip) const;
	void send(Sai &r_sai, SquadCoordinator &r_squad, size_t p_area, SquadOrder p_order);
	void set_active_strategy(int p_side, std::string_view p_name);
	float heat(int p_side, size_t p_area) const;

	StrategyManager &manager_;
	SquadManager &squads_;
	const StrategyHeat *heat_;
	StrategyTuning tuning_;
	std::vector<StrategicSquadArea> areas_;
	std::vector<AIStrategicArea *> objects_;
	std::array<std::vector<int>, 2> squad_areas_;
	std::array<std::vector<uint8_t>, 2> assigned_;
	std::array<std::vector<uint32_t>, 2> visited_;
	std::array<uint32_t, 2> visit_cycle_{};
	std::array<int, 2> hunted_{ -1, -1 };
	std::array<const Strategy *, 2> active_{};
	std::array<uint64_t, 2> changes_{};
	StrategyStats stats_;
};

}
