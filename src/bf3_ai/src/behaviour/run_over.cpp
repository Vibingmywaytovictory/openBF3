// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBRunOverSoldier.cpp, AIBotBehaviourPattern/BBPRunOverSoldier.cpp
// and Main/BotBehaviourManager.cpp (BBCreateFunctionRunOverSoldier) @c47317b
#include "bf3/ai/behaviour/run_over.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/control_wrappers.h"
#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/bot/sensed_object.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"

#include <cmath>

namespace bf3::ai {

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBRunOverSoldier.cpp @c47317b (calculateUrgency's statics: a
// vehicle at 10 m/s or more runs over a soldier within 50 m whose direction is 0.85 or more along its heading).
constexpr float kMinSpeed = 10.0f;
constexpr float kMinDot = 0.85f;
constexpr float kMaxDistance = 50.0f;
constexpr float kRunOverUrgency = 65.0f;
constexpr float kMinLength = 0.0001f;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPRunOverSoldier.cpp @c47317b (BAPIWFire's weapon 4 and
// second -1 around the run-over).
constexpr int kFireWeapon = 4;
constexpr int kFireSecond = -1;

}

// WHY: the pin's BotScriptDebugger clear before each plan is left out, as the plan debugger is not ported.
std::unique_ptr<BAPStatement> BBPRunOverSoldier::create_plan(PatternBot &r_bot) {
	const uint32_t id = r_bot.bot_id();
	if (!initiated_.at(id)) {
		r_bot.script_context().clear();
		drop_plan(r_bot);
		return nullptr;
	}
	r_bot.script_context().clear();
	if (keeps_plan(r_bot, pattern_id_) && r_bot.plan()->id() == BAPStatementType::InfoWrapper) {
		const BAPIWFire *const fire = dynamic_cast<const BAPIWFire *>(r_bot.plan());
		if (fire != nullptr && fire->info_type() == 0 && fire->target() == target_.at(id)) {
			return nullptr;
		}
	}
	drop_plan(r_bot);
	const Information *const equipment = plan_information(r_bot, r_bot.current_equipment());
	if (equipment == nullptr || equipment->unit() == nullptr || equipment->mobile() == nullptr) {
		return nullptr;
	}
	const IPIControlInfo *const control_info = equipment->control_info();
	const AiObjectControlInfo *const controls = control_info != nullptr ? control_info->controls() : nullptr;
	// STAND-IN: equipment without drive controls builds no plan, where the pin reads them unguarded. Settle: none
	// needed while every vehicle carries its controls.
	if (controls == nullptr) {
		return nullptr;
	}
	auto run_over = std::make_unique<BAPARunOverObject>(target_.at(id), controls->drive_controls(), pattern_id_);
	auto root = std::make_unique<BAPIWFire>(
			r_bot, target_.at(id), true, false, kFireWeapon, kFireSecond, std::move(run_over), pattern_id_);
	r_bot.reset_all_controls(true, true, true);
	return root;
}

void BBPRunOverSoldier::init(uint32_t p_bot, uint32_t p_target) {
	initiated_[p_bot] = true;
	target_[p_bot] = p_target;
}

// STAND-IN: equipment without its unit or mobile part urges 0, where the pin reads them unguarded. Settle: none needed
// while every vehicle carries both.
float BBRunOverSoldier::calculate_urgency(PatternBot &r_bot, bool p_recalculate, float) {
	const uint32_t id = r_bot.bot_id();
	urgency_[id] = 0.0f;
	if (!p_recalculate) {
		return urgency_[id];
	}
	const Information *const equipment = plan_information(r_bot, r_bot.current_equipment());
	const IPIMobile *const mobile = equipment != nullptr ? equipment->mobile() : nullptr;
	if (mobile == nullptr || equipment->unit() == nullptr) {
		return urgency_[id];
	}
	const int equipment_type = equipment->unit()->equipment_type();
	if (!(kMinSpeed <= mobile->speed_magnitude())) {
		return urgency_[id];
	}
	const Vec3 &position = equipment->position();
	const std::map<uint32_t, SensedObject *> *const sensed = r_bot.sensed_objects();
	if (sensed != nullptr) {
		for (const auto &[handle, object] : *sensed) {
			const uint32_t flags = object->flags;
			if ((flags & kSenseSeen) == 0 || (flags & kSenseSided) == 0 || (flags & kSenseIndirect) != 0) {
				continue;
			}
			const Information *const info = plan_information(r_bot, object->handle);
			if (info == nullptr || !info->is_of_type(InformationType::Soldier)) {
				continue;
			}
			if (info->side() == r_bot.side() || info->side() == 0) {
				continue;
			}
			const IPIPhysical *const physical = info->physical();
			const IPIMobile *const target_mobile = info->mobile();
			if (physical == nullptr || !(physical->health() > 0.0f) || target_mobile == nullptr) {
				continue;
			}
			const Vec3 &target_position = info->position();
			Vec3 direction{ target_position.x - position.x, target_position.y - position.y,
				target_position.z - position.z };
			const float length =
					std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
			if (!(length > kMinLength)) {
				continue;
			}
			const float inverse = 1.0f / length;
			direction.x = direction.x * inverse;
			float distance = 1.0f;
			if (1.0f <= length) {
				distance = length;
			}
			direction.y = direction.y * inverse;
			direction.z = inverse * direction.z;
			const Transform &transformation = equipment->transformation();
			if (kMinDot > transformation.forward.z * direction.z + transformation.forward.x * direction.x +
							transformation.forward.y * direction.y) {
				continue;
			}
			if (distance > kMaxDistance) {
				continue;
			}
			const IPIMobile::ValidPos &target_valid = target_mobile->last_valid_position(mobile->vehicle_number());
			if (target_valid.map == kNoHandle || target_valid.polygon == ~uint64_t(0)) {
				continue;
			}
			const IPIMobile::ValidPos &valid = mobile->last_valid_position();
			if (r_bot.nav_trace(valid.position, valid.polygon, valid.map, mobile->vehicle_number(),
						target_valid.position, equipment_type)) {
				targets_[id] = handle;
				urgency_[id] = kRunOverUrgency;
				break;
			}
		}
	}
	// STAND-IN: a behaviour built without its pattern skips the init, where the pin calls it through null. Settle: none
	// needed while every behaviour file names its pattern.
	if (pattern_ != nullptr) {
		static_cast<BBPRunOverSoldier &>(*pattern_).init(id, targets_[id]);
	}
	return urgency_[id];
}

bool BBRunOverSoldier::is_applicable(const Information *, const PatternBot &p_bot) const {
	bool applicable = false;
	if (p_bot.is_alive()) {
		applicable = !p_bot.man_down();
	}
	return applicable;
}

std::unique_ptr<BBRunOverSoldier> create_run_over_soldier(int p_behaviour_id, const std::string &p_pattern, int p_mode,
		const UrgeCurve *p_curve, const float *p_weights) {
	return std::make_unique<BBRunOverSoldier>(uint8_t(p_behaviour_id), uint8_t(p_mode),
			p_pattern == "BBPRunOverSoldier" ? std::make_unique<BBPRunOverSoldier>(p_behaviour_id) : nullptr, p_curve,
			p_weights);
}

}
