// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensingAgentPatterns.h and SensingAgentPatternPrologue.h @c47317b
#pragma once

#include "bf3/ai/actionplan/statement.h"

#include <cstdint>
#include <map>
#include <memory>

namespace bf3::ai {

class AiObjectControlInfo;
class BAPALook;
class SensingAgent;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensingAgentTurretPattern.cpp @c47317b (5 degrees, the turret and
// mouse free-look patterns' look tolerance).
inline constexpr float kSensingLookTolerance = 0.08726646f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensingAgentPatternPrologue.h @c47317b (holdMouseLook's control mask).
inline constexpr uint64_t kMouseLookControls = 0x800;

class SensingAgentPattern {
public:
	virtual ~SensingAgentPattern() = default;
	virtual void reset(int p_id) { id_ = p_id; }
	virtual std::unique_ptr<BAPStatement> create_plan(
			SensingAgent &r_agent, PlanBot &r_bot, const Vec3 &p_direction) = 0;
	virtual std::unique_ptr<BAPStatement> create_plan(SensingAgent &r_agent, PlanBot &r_bot, uint32_t p_target) = 0;
	int id() const { return id_; }

protected:
	std::unique_ptr<BAPStatement> keep_or_drop(SensingAgent &r_agent) const;
	static const AiObjectControlInfo *current_controls(PlanBot &r_bot);

	// STAND-IN: an id no plan carries until reset gives one, where the pin leaves it uninitialised.
	// Settle: the pin's id of a pattern no vehicle maps.
	int id_ = -1;
};

class SensingAgentTurretPattern final : public SensingAgentPattern {
public:
	std::unique_ptr<BAPStatement> create_plan(SensingAgent &r_agent, PlanBot &r_bot, const Vec3 &p_direction) override;
	std::unique_ptr<BAPStatement> create_plan(SensingAgent &r_agent, PlanBot &r_bot, uint32_t p_target) override;
};

class SensingAgentMouseFreeLookPattern final : public SensingAgentPattern {
public:
	std::unique_ptr<BAPStatement> create_plan(SensingAgent &r_agent, PlanBot &r_bot, const Vec3 &p_direction) override;
	std::unique_ptr<BAPStatement> create_plan(SensingAgent &r_agent, PlanBot &r_bot, uint32_t p_target) override;
};

class SensingAgentSoldierPattern final : public SensingAgentPattern {
public:
	std::unique_ptr<BAPStatement> create_plan(SensingAgent &r_agent, PlanBot &r_bot, const Vec3 &p_direction) override;
	std::unique_ptr<BAPStatement> create_plan(SensingAgent &r_agent, PlanBot &r_bot, uint32_t p_target) override;
	bool init_plan(SensingAgent &r_agent, PlanBot &r_bot, const AiObjectControlInfo *&r_control) const;
	std::unique_ptr<BAPStatement> end_plan(std::unique_ptr<BAPALook> p_look) const;
};

class SensingAgentNullPattern final : public SensingAgentPattern {
public:
	std::unique_ptr<BAPStatement> create_plan(SensingAgent &r_agent, PlanBot &r_bot, const Vec3 &p_direction) override;
	std::unique_ptr<BAPStatement> create_plan(SensingAgent &r_agent, PlanBot &r_bot, uint32_t p_target) override;
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AIConsole.cpp and AISettings.cpp @c47317b (the four named patterns, the
// equipment's pattern map and the null pattern).
// WHY: the pin's patterns are shared through the settings; a bot holds its own here, as a pattern keeps only its id.
class SensingAgentPatterns {
public:
	void add_pattern(int p_equipment_type, SensingAgentPattern &r_pattern) {
		by_equipment_[p_equipment_type] = &r_pattern;
	}
	SensingAgentPattern *pattern(int p_equipment_type) const;
	void set_null_pattern(SensingAgentPattern *p_pattern) { null_ = p_pattern; }
	SensingAgentPattern *null_pattern() const { return null_; }
	void reset_ids();

	SensingAgentTurretPattern &turret() { return turret_; }
	SensingAgentMouseFreeLookPattern &mouse_free_look() { return mouse_free_look_; }
	SensingAgentSoldierPattern &soldier() { return soldier_; }
	SensingAgentNullPattern &null() { return null_pattern_; }

private:
	SensingAgentTurretPattern turret_;
	SensingAgentMouseFreeLookPattern mouse_free_look_;
	SensingAgentSoldierPattern soldier_;
	SensingAgentNullPattern null_pattern_;
	std::map<int, SensingAgentPattern *> by_equipment_;
	SensingAgentPattern *null_ = nullptr;
};

}
