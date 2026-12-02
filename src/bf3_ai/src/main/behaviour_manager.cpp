// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/BotBehaviourManager.cpp @c47317b (the 26 create functions in its registration
// order)
#include "bf3/ai/main/behaviour_manager.h"

#include "bf3/ai/behaviour/c4.h"
#include "bf3/ai/behaviour/move_to_fixed.h"
#include "bf3/ai/behaviour/run_over.h"
#include "bf3/ai/behaviour/suicide.h"
#include "bf3/ai/behaviour/triggerable.h"
#include "bf3/ai/interpreter/bap_interpreter.h"
#include "bf3/core/util/text.h"

#include <algorithm>

namespace bf3::ai {

namespace {

using D = AiDomain;

using PortedCreate = std::unique_ptr<PatternBehaviour> (*)(
		int, const std::string &, int, const UrgeCurve *, const float *);

class PortedCreateFunction final : public BBCreateFunction {
public:
	PortedCreateFunction(BotBehaviourManager &r_manager, PortedCreate p_create) :
			manager_(r_manager), create_(p_create) {}
	int operator()(int p_behaviour_id, const std::string &p_name, int p_mode, const UrgeCurve *p_urge_curve,
			const float *p_weights) override {
		manager_.keep_created(create_(p_behaviour_id, p_name, p_mode, p_urge_curve, p_weights));
		return 1;
	}

private:
	BotBehaviourManager &manager_;
	PortedCreate create_;
};

struct PortedKind {
	std::string_view name;
	PortedCreate create;
};

const PortedKind kPorted[] = {
	{ "BBMoveToFixed",
			[](int p_id, const std::string &, int p_mode, const UrgeCurve *, const float *)
					-> std::unique_ptr<PatternBehaviour> { return create_move_to_fixed(p_id, p_mode); } },
	{ "BBSuicide",
			[](int p_id, const std::string &p_name, int p_mode, const UrgeCurve *p_curve,
					const float *p_weights) -> std::unique_ptr<PatternBehaviour> {
				return create_suicide(p_id, p_name, p_mode, p_curve, p_weights);
			} },
	{ "BBC4",
			[](int p_id, const std::string &p_name, int p_mode, const UrgeCurve *p_curve,
					const float *p_weights) -> std::unique_ptr<PatternBehaviour> {
				return create_c4(p_id, p_name, p_mode, p_curve, p_weights);
			} },
	{ "BBRunOverSoldier",
			[](int p_id, const std::string &p_name, int p_mode, const UrgeCurve *p_curve,
					const float *p_weights) -> std::unique_ptr<PatternBehaviour> {
				return create_run_over_soldier(p_id, p_name, p_mode, p_curve, p_weights);
			} },
	{ "BBTriggerable",
			[](int p_id, const std::string &p_name, int p_mode, const UrgeCurve *p_curve,
					const float *p_weights) -> std::unique_ptr<PatternBehaviour> {
				return create_triggerable(p_id, p_name, p_mode, p_curve, p_weights);
			} },
};

// STAND-IN: each kind's domain (vehicle and air ones off unless enabled) is openBF3's. Settle: port the create functions.
constexpr BehaviourKind kKinds[] = {
	{ "BBAvoid", D::Any },
	{ "BBMoveTo", D::Any },
	{ "BBMoveToFixed", D::Any },
	{ "BBMedicAssist", D::Infantry },
	{ "BBIdle", D::Any },
	{ "BBFire", D::Vehicle },
	{ "BBFire3d", D::Air },
	{ "BBFireInfantery", D::Infantry },
	{ "BBFireUnarmed", D::Infantry },
	{ "BBFireLargeBore", D::Vehicle },
	{ "BBTakeCover", D::Vehicle },
	{ "BBTakeCoverInfantry", D::Infantry },
	{ "BBFireDriver", D::Vehicle },
	{ "BBChange", D::Vehicle },
	{ "BBChangeLandingCraft", D::Vehicle },
	{ "BBChangeTeleport", D::Vehicle },
	{ "BBSuicide", D::Any },
	{ "BBCallForMedic", D::Infantry },
	{ "BBRevive", D::Infantry },
	{ "BBTakeCover3d", D::Air },
	{ "BBC4", D::Infantry },
	{ "BBRunOverSoldier", D::Vehicle },
	{ "BBBridgeRepair", D::Infantry },
	{ "BBDefuseMines", D::Infantry },
	{ "BBRandom", D::Any },
	{ "BBTriggerable", D::Any },
};

}

std::span<const BehaviourKind> behaviour_kinds() {
	return kKinds;
}

bool BotBehaviourManager::NoCase::operator()(std::string_view p_a, std::string_view p_b) const {
	return std::lexicographical_compare(p_a.begin(), p_a.end(), p_b.begin(), p_b.end(),
			[](char p_x, char p_y) { return core::to_lower_ascii(p_x) < core::to_lower_ascii(p_y); });
}

BotBehaviourManager::BotBehaviourManager(const AiSettings &p_settings) : settings_(p_settings) {
	for (const BehaviourKind &kind : kKinds) {
		create_functions_[std::string(kind.name)] = Registration{ kind.domain, nullptr };
	}
	for (const PortedKind &kind : kPorted) {
		ported_functions_.push_back(std::make_unique<PortedCreateFunction>(*this, kind.create));
		set_create_function(kind.name, ported_functions_.back().get());
	}
}

BotBehaviourManager::~BotBehaviourManager() = default;

bool BotBehaviourManager::reset() {
	created_.clear();
	behaviour_ids_.clear();
	urge_curves_.clear();
	behaviour_names_.clear();
	return true;
}

void BotBehaviourManager::set_behaviour_name(int p_id, const std::string &p_name) {
	behaviour_names_.resize(size_t(p_id) + 1);
	behaviour_names_[size_t(p_id)] = p_name;
	behaviour_ids_[p_name] = p_id;
}

int BotBehaviourManager::behaviour_id(std::string_view p_name) const {
	const auto found = behaviour_ids_.find(p_name);
	return found != behaviour_ids_.end() ? found->second : -1;
}

std::string BotBehaviourManager::behaviour_name(int p_id) const {
	if (p_id >= 0 && size_t(p_id) < behaviour_names_.size()) {
		return behaviour_names_[size_t(p_id)];
	}
	return "";
}

bool BotBehaviourManager::set_create_function(std::string_view p_kind, BBCreateFunction *p_function) {
	const auto found = create_functions_.find(p_kind);
	if (found == create_functions_.end()) {
		return false;
	}
	found->second.function = p_function;
	return true;
}

bool BotBehaviourManager::is_registered(std::string_view p_kind) const {
	return create_functions_.find(p_kind) != create_functions_.end();
}

bool BotBehaviourManager::is_enabled(std::string_view p_kind) const {
	const auto found = create_functions_.find(p_kind);
	return found != create_functions_.end() && settings_.domain_enabled(found->second.domain);
}

int BotBehaviourManager::create(const std::string &p_behaviour_name, const std::string &p_create_function_name,
		const std::string &p_name, int p_mode, const std::string &p_urge_curve_name, const float *p_weights,
		std::string &r_message) {
	const int id = behaviour_id(p_behaviour_name);
	if (id == -1) {
		r_message = "'" + p_behaviour_name + "' doesn't exist";
		return 0;
	}
	const auto function = create_functions_.find(p_create_function_name);
	if (function == create_functions_.end()) {
		r_message = "'" + p_create_function_name + "' is not a behaviour kind";
		return 0;
	}
	if (!settings_.domain_enabled(function->second.domain)) {
		r_message = "'" + p_create_function_name + "' is off (ai.enable_vehicle_ai / ai.enable_air_ai)";
		return 0;
	}
	if (function->second.function == nullptr) {
		r_message = "'" + p_create_function_name + "' has no create function";
		return 0;
	}
	return (*function->second.function)(id, p_name, p_mode, urge_curve(p_urge_curve_name), p_weights);
}

std::string BotBehaviourManager::create_uc_constant(const std::string &p_name, float p_value) {
	urge_curves_[p_name] = std::make_unique<UCConstant>(p_value);
	return "UCConstant created";
}

std::string BotBehaviourManager::create_uc_linear(const std::string &p_name, float p_slope, float p_offset) {
	urge_curves_[p_name] = std::make_unique<UCLinear>(p_slope, p_offset);
	return "UCLinear created";
}

std::string BotBehaviourManager::create_uc_x_inverse(
		const std::string &p_name, float p_numerator, float p_offset, float p_slope, float p_bias) {
	urge_curves_[p_name] = std::make_unique<UCXInverse>(p_numerator, p_offset, p_slope, p_bias);
	return "UCXInverse created";
}

const UrgeCurve *BotBehaviourManager::urge_curve(const std::string &p_name) const {
	const auto found = urge_curves_.find(p_name);
	return found != urge_curves_.end() ? found->second.get() : nullptr;
}

std::unique_ptr<BAPEntry> BotBehaviourManager::create_plan_entry(std::string_view p_name) const {
	return ai::create_plan_entry(p_name, settings_);
}

PatternBehaviour *BotBehaviourManager::last_created() const {
	return created_.empty() ? nullptr : created_.back().get();
}

void BotBehaviourManager::keep_created(std::unique_ptr<PatternBehaviour> p_behaviour) {
	if (p_behaviour != nullptr) {
		created_.push_back(std::move(p_behaviour));
	}
}

}
