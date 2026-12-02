// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/BAPInterpreter.cpp @c47317b
#include "bf3/ai/interpreter/bap_interpreter.h"

#include "bf3/ai/interpreter/boat_entries.h"
#include "bf3/ai/interpreter/heli_entries.h"
#include "bf3/ai/interpreter/infantry_entries.h"
#include "bf3/ai/interpreter/move_entries.h"
#include "bf3/ai/interpreter/plane_entries.h"
#include "bf3/ai/interpreter/turret_entries.h"
#include "bf3/ai/interpreter/vehicle_entries.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <vector>

namespace bf3::ai {

namespace {

using T = BAPStatementType;
using D = AiDomain;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AIConsole.cpp @c47317b (the 42 entries in its registration order).
// STAND-IN: the domain and body columns are openBF3's; only the marked entries have a body. Settle: port the rest.
constexpr PlanEntryKind kKinds[] = {
	{ "EntryTankMoveTo", T::MoveTo, D::Vehicle, true },
	{ "EntryTankMoveToObject", T::MoveToObject, D::Vehicle, true },
	{ "EntryTankMoveToDirection", T::MoveToDirection, D::Vehicle, true },
	{ "EntryTankResetControls", T::ResetControls, D::Vehicle, true },
	{ "EntryTankTurnTo", T::Turn, D::Vehicle, true },
	{ "EntryCarMoveTo", T::MoveTo, D::Vehicle, true },
	{ "EntryCarMoveToDirection", T::MoveToDirection, D::Vehicle, true },
	{ "EntryCarMoveToObject", T::MoveToObject, D::Vehicle, true },
	{ "EntryCarResetControls", T::ResetControls, D::Vehicle, true },
	{ "EntryPlaneMoveTo", T::MoveTo, D::Air, true },
	{ "EntryPlaneMoveToDirection", T::MoveToDirection, D::Air, true },
	{ "EntryPlaneMoveToObject", T::MoveToObject, D::Air, true },
	{ "EntryPlaneAimAt", T::AimAt, D::Air, true },
	{ "EntryPlaneResetControls", T::ResetControls, D::Air, true },
	{ "EntryBoatMoveTo", T::MoveTo, D::Vehicle, true },
	{ "EntryBoatMoveToObject", T::MoveToObject, D::Vehicle, true },
	{ "EntryBoatMoveToDirection", T::MoveToDirection, D::Vehicle, true },
	{ "EntryBoatResetControls", T::ResetControls, D::Vehicle, true },
	{ "EntryInfanteryMoveTo", T::MoveTo, D::Infantry, true },
	{ "EntryInfanteryMoveToObject", T::MoveToObject, D::Infantry, true },
	{ "EntryInfanteryMoveToDirection", T::MoveToDirection, D::Infantry, true },
	{ "EntryInfanteryResetControls", T::ResetControls, D::Infantry, true },
	{ "EntryTrigger", T::Trigger, D::Any, true },
	{ "EntryTriggerContinously", T::TriggerContinously, D::Any, true },
	{ "EntryKeyTurretAimAt", T::AimAt, D::Vehicle, true },
	{ "EntryMouseTurretAimAt", T::AimAt, D::Vehicle, true },
	{ "EntryMouseTurretLookAt", T::LookAt, D::Any, true },
	{ "EntrySense", T::Sense, D::Any, true },
	{ "EntrySoldierPose", T::SoldierPose, D::Infantry, true },
	{ "EntryMoveToMedium", T::MoveTo, D::Any },
	{ "EntryMoveToMediumBoat", T::MoveTo, D::Vehicle },
	{ "EntryMoveToMediumSoldier", T::MoveTo, D::Infantry },
	{ "EntryMoveToObjectMedium", T::MoveToObject, D::Any },
	{ "EntryMoveToObjectMediumBoat", T::MoveToObject, D::Vehicle },
	{ "EntryMoveToObjectMediumSoldier", T::MoveToObject, D::Infantry },
	{ "EntryInfoWrapper", T::InfoWrapper, D::Any, true },
	{ "EntryHeliMoveTo", T::MoveTo, D::Air, true },
	{ "EntryHeliMoveToDirection", T::MoveToDirection, D::Air, true },
	{ "EntryHeliMoveToObject", T::MoveToObject, D::Air, true },
	{ "EntryHeliAimAt", T::AimAt, D::Air, true },
	{ "EntryHeliResetControls", T::ResetControls, D::Air, true },
	{ "EntryHeliMoveAwayFromObject", T::MoveAwayFromObject, D::Air, true },
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ @c47317b: the eleven statements the infantry plans run whose
// hasDefault is true, MergeSoldierInputs for SensingAgentSoldierPattern's plan.
// INFERRED: all eleven are active at Full from the start, as BF2's .ai settings are taken to activate them.
// Settle: the activation lines of BF2's AI .ai files.
constexpr BAPStatementType kDefaultTypes[] = { T::Parallel, T::Serial, T::PlanEnd, T::If, T::Wait, T::While, T::Idle,
	T::InfoWrapper, T::FinishedWrapper, T::EvaluateCondition, T::MergeSoldierInputs };

uint64_t type_bit(BAPStatementType p_type) {
	return uint64_t(1) << unsigned(p_type);
}

bool valid(BAPStatementType p_type) {
	return int(p_type) >= 0 && int(p_type) < kBAPStatementTypeCount;
}

struct InfantryInterpreter {
	std::vector<std::unique_ptr<BAPEntry>> entries;
	BAPInterpreter interpreter;

	InfantryInterpreter() {
		const AiSettings settings;
		for (const PlanEntryKind &kind : kKinds) {
			if (kind.domain != AiDomain::Infantry && kind.domain != AiDomain::Any) {
				continue;
			}
			std::unique_ptr<BAPEntry> entry = create_plan_entry(kind.name, settings);
			if (entry != nullptr && interpreter.add_entry(*entry)) {
				entries.push_back(std::move(entry));
			}
		}
		interpreter.activate_defaults();
	}
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ @c47317b: the 27 statements whose hasDefault answers true.
constexpr BAPStatementType kSelfExecutingTypes[] = { T::Parallel, T::Serial, T::PlanEnd, T::If, T::Wait, T::While,
	T::Idle, T::InfoWrapper, T::AimingWrapper, T::FinishedWrapper, T::WeaponWrapper, T::LookAtWrapper, T::UpdateVehicle,
	T::ChangeWeapon, T::ICChangeVehicle, T::ICTurnLock, T::Evaluate, T::NotifyBot, T::PhysicsEnable,
	T::SetSensingAgentFocus, T::MergeSoldierInputs, T::SendRadioMessage, T::ForgetTarget, T::UseFlareOnMissileLock,
	T::HonkHorn, T::EvaluateCondition, T::Revive };

struct EntryFamily {
	std::string_view prefix;
	PlanVehicle vehicle;
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ @c47317b: each Entry<Family> drives its family's control
// class (TankControl, CarControl, BoatControl, HeliControl, PlaneControl, InfanteryControl).
constexpr EntryFamily kFamilies[] = { { "EntryTank", PlanVehicle::Tank }, { "EntryCar", PlanVehicle::Car },
	{ "EntryBoat", PlanVehicle::Boat }, { "EntryHeli", PlanVehicle::Heli }, { "EntryPlane", PlanVehicle::Plane },
	{ "EntryInfantery", PlanVehicle::Infantery }, { "EntrySoldierPose", PlanVehicle::Infantery } };

bool ends_with(std::string_view p_text, std::string_view p_end) {
	return p_text.size() >= p_end.size() && p_text.substr(p_text.size() - p_end.size()) == p_end;
}

bool medium_entry(std::string_view p_name) {
	return p_name.starts_with("EntryMoveToMedium") || p_name.starts_with("EntryMoveToObjectMedium") ||
			p_name.starts_with("EntryTurnToMedium");
}

// INFERRED: a Medium entry without a suffix serves the land hulls, the Boat and Soldier ones their family.
// Settle: the vehicle a BF2 .ai file registers EntryMoveToMedium for, as a rule of BF3 or of openBF3.
bool medium_entry_serves(std::string_view p_name, PlanVehicle p_vehicle) {
	if (ends_with(p_name, "Boat")) {
		return p_vehicle == PlanVehicle::Boat;
	}
	if (ends_with(p_name, "Soldier")) {
		return p_vehicle == PlanVehicle::Infantery;
	}
	return p_vehicle == PlanVehicle::Tank || p_vehicle == PlanVehicle::Car;
}

enum class EntryRank : uint8_t { Medium, Family, Free, Keyboard };

EntryRank rank_of(std::string_view p_name) {
	if (medium_entry(p_name)) {
		return EntryRank::Medium;
	}
	if (p_name.starts_with("EntryKey")) {
		return EntryRank::Keyboard;
	}
	return plan_entry_family(p_name).has_value() ? EntryRank::Family : EntryRank::Free;
}

bool serves(std::string_view p_name, PlanVehicle p_vehicle) {
	if (medium_entry(p_name)) {
		return medium_entry_serves(p_name, p_vehicle);
	}
	const std::optional<PlanVehicle> family = plan_entry_family(p_name);
	return !family.has_value() || *family == p_vehicle;
}

struct VehicleInterpreters {
	std::vector<std::unique_ptr<BAPEntry>> entries;
	std::array<BAPInterpreter, kPlanVehicleCount> interpreters;

	// INFERRED: Medium moves at Medium LOD, then the family's entries, then the free ones (mouse turret before key, as
	// BF3 seats aim with the mouse). Settle: a BF3 rule for which entry each vehicle class's statements take.
	VehicleInterpreters() {
		AiSettings settings;
		settings.enable_vehicle_ai = true;
		settings.enable_air_ai = true;
		for (size_t v = 0; v < kPlanVehicleCount; ++v) {
			const PlanVehicle vehicle = PlanVehicle(v);
			for (const EntryRank rank :
					{ EntryRank::Medium, EntryRank::Family, EntryRank::Free, EntryRank::Keyboard }) {
				for (const PlanEntryKind &kind : kKinds) {
					if (rank_of(kind.name) == rank && serves(kind.name, vehicle)) {
						add(v, kind.name, rank == EntryRank::Medium ? BotLodLevel::Medium : BotLodLevel::Full,
								settings);
					}
				}
			}
			for (const BAPStatementType type : kSelfExecutingTypes) {
				interpreters[v].activate_entry(type);
			}
		}
	}

	void add(size_t p_vehicle, std::string_view p_name, BotLodLevel p_lod, const AiSettings &p_settings) {
		std::unique_ptr<BAPEntry> entry = create_plan_entry(p_name, p_settings);
		if (entry != nullptr && interpreters[p_vehicle].add_entry(*entry, p_lod)) {
			entries.push_back(std::move(entry));
		}
	}
};
}

bool BAPInterpreter::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	if (r_bot.is_just_spawned()) {
		r_finished = false;
		r_ok = true;
		return true;
	}
	const BAPStatementType type = r_statement.id();
	const size_t lod = size_t(r_bot.lod_level());
	if (valid(type) && lod < kBotLodLevelCount && (active_[lod] & type_bit(type)) != 0) {
		const BAPEntry *const handler = entries_[size_t(type)][lod];
		if (handler == nullptr) {
			return r_statement.execute(r_bot, r_ok, r_finished);
		}
		r_bot.entry_dispatched(type);
		return handler->execute(r_statement, r_bot, r_ok, r_finished);
	}
	r_finished = true;
	r_ok = false;
	return false;
}

bool BAPInterpreter::add_entry(const BAPEntry &p_entry, BotLodLevel p_lod) {
	const BAPStatementType type = p_entry.target_id();
	if (!valid(type) || entries_[size_t(type)][size_t(p_lod)] != nullptr) {
		return false;
	}
	for (size_t level = size_t(p_lod); level < kBotLodLevelCount; ++level) {
		if (entries_[size_t(type)][level] != nullptr) {
			break;
		}
		entries_[size_t(type)][level] = &p_entry;
		active_[level] |= type_bit(type);
	}
	return true;
}

bool BAPInterpreter::remove_entry(BotLodLevel p_lod, const BAPEntry &p_entry) {
	const BAPStatementType type = p_entry.target_id();
	if (!valid(type)) {
		return false;
	}
	for (size_t level = size_t(p_lod); level < kBotLodLevelCount; ++level) {
		if (entries_[size_t(type)][level] == &p_entry) {
			entries_[size_t(type)][level] = nullptr;
			active_[level] &= ~type_bit(type);
		}
	}
	return true;
}

bool BAPInterpreter::activate_entry(BAPStatementType p_type, BotLodLevel p_lod) {
	if (!valid(p_type) || entries_[size_t(p_type)][size_t(p_lod)] != nullptr) {
		return false;
	}
	for (size_t level = size_t(p_lod); level < kBotLodLevelCount; ++level) {
		if (entries_[size_t(p_type)][level] != nullptr) {
			break;
		}
		active_[level] |= type_bit(p_type);
	}
	return true;
}

void BAPInterpreter::activate_defaults() {
	for (const BAPStatementType type : kDefaultTypes) {
		activate_entry(type);
	}
}

bool BAPInterpreter::is_active(BAPStatementType p_type, BotLodLevel p_lod) const {
	return valid(p_type) && (active_[size_t(p_lod)] & type_bit(p_type)) != 0;
}

const BAPEntry *BAPInterpreter::entry(BAPStatementType p_type, BotLodLevel p_lod) const {
	return valid(p_type) ? entries_[size_t(p_type)][size_t(p_lod)] : nullptr;
}

std::optional<PlanVehicle> plan_entry_family(std::string_view p_name) {
	for (const EntryFamily &family : kFamilies) {
		if (p_name.starts_with(family.prefix)) {
			return family.vehicle;
		}
	}
	return std::nullopt;
}

std::span<const PlanEntryKind> plan_entry_kinds() {
	return kKinds;
}

const PlanEntryKind *find_plan_entry_kind(std::string_view p_name) {
	const auto found = std::find_if(
			std::begin(kKinds), std::end(kKinds), [&](const PlanEntryKind &p_kind) { return p_kind.name == p_name; });
	return found != std::end(kKinds) ? &*found : nullptr;
}

std::unique_ptr<BAPEntry> create_plan_entry(std::string_view p_name, const AiSettings &p_settings) {
	const PlanEntryKind *const kind = find_plan_entry_kind(p_name);
	if (kind == nullptr || !kind->has_body || !p_settings.domain_enabled(kind->domain)) {
		return nullptr;
	}
	if (kind->name == "EntryInfanteryMoveTo") {
		return std::make_unique<EntryInfanteryMoveTo>();
	}
	if (kind->name == "EntryInfanteryMoveToObject") {
		return std::make_unique<EntryInfanteryMoveToObject>();
	}
	if (kind->name == "EntryInfanteryMoveToDirection") {
		return std::make_unique<EntryInfanteryMoveToDirection>();
	}
	if (kind->name == "EntryCarMoveToDirection") {
		return std::make_unique<EntryCarMoveToDirection>();
	}
	if (kind->name == "EntrySoldierPose") {
		return std::make_unique<EntrySoldierPose>();
	}
	if (kind->name == "EntryTrigger") {
		return std::make_unique<EntryTrigger>();
	}
	if (kind->name == "EntrySense") {
		return std::make_unique<EntrySense>();
	}
	if (kind->name == "EntryMouseTurretAimAt") {
		return std::make_unique<EntryMouseTurretAimAt>();
	}
	if (kind->name == "EntryMouseTurretLookAt") {
		return std::make_unique<EntryMouseTurretLookAt>();
	}
	if (kind->name == "EntryKeyTurretAimAt") {
		return std::make_unique<EntryKeyTurretAimAt>();
	}
	if (kind->name == "EntryTriggerContinously") {
		return std::make_unique<EntryTriggerContinously>();
	}
	if (kind->name == "EntryInfoWrapper") {
		return std::make_unique<EntryInfoWrapper>();
	}
	if (kind->name == "EntryTankTurnTo") {
		return std::make_unique<EntryTankTurnTo>();
	}
	if (kind->name == "EntryTankResetControls") {
		return std::make_unique<EntryTankResetControls>();
	}
	if (kind->name == "EntryCarResetControls") {
		return std::make_unique<EntryCarResetControls>();
	}
	if (kind->name == "EntryTankMoveTo") {
		return std::make_unique<EntryTankMoveTo>();
	}
	if (kind->name == "EntryCarMoveTo") {
		return std::make_unique<EntryCarMoveTo>();
	}
	if (kind->name == "EntryTankMoveToObject") {
		return std::make_unique<EntryTankMoveToObject>();
	}
	if (kind->name == "EntryCarMoveToObject") {
		return std::make_unique<EntryCarMoveToObject>();
	}
	if (kind->name == "EntryTankMoveToDirection") {
		return std::make_unique<EntryTankMoveToDirection>();
	}
	if (kind->name == "EntryBoatMoveTo") {
		return std::make_unique<EntryBoatMoveTo>();
	}
	if (kind->name == "EntryBoatMoveToObject") {
		return std::make_unique<EntryBoatMoveToObject>();
	}
	if (kind->name == "EntryBoatMoveToDirection") {
		return std::make_unique<EntryBoatMoveToDirection>();
	}
	if (kind->name == "EntryBoatResetControls") {
		return std::make_unique<EntryBoatResetControls>();
	}
	if (kind->name == "EntryHeliMoveTo") {
		return std::make_unique<EntryHeliMoveTo>();
	}
	if (kind->name == "EntryHeliMoveToDirection") {
		return std::make_unique<EntryHeliMoveToDirection>();
	}
	if (kind->name == "EntryHeliMoveToObject") {
		return std::make_unique<EntryHeliMoveToObject>();
	}
	if (kind->name == "EntryHeliMoveAwayFromObject") {
		return std::make_unique<EntryHeliMoveAwayFromObject>();
	}
	if (kind->name == "EntryHeliResetControls") {
		return std::make_unique<EntryHeliResetControls>();
	}
	if (kind->name == "EntryHeliAimAt") {
		return std::make_unique<EntryHeliAimAt>();
	}
	if (kind->name == "EntryPlaneMoveTo") {
		return std::make_unique<EntryPlaneMoveTo>();
	}
	if (kind->name == "EntryPlaneMoveToDirection") {
		return std::make_unique<EntryPlaneMoveToDirection>();
	}
	if (kind->name == "EntryPlaneMoveToObject") {
		return std::make_unique<EntryPlaneMoveToObject>();
	}
	if (kind->name == "EntryPlaneAimAt") {
		return std::make_unique<EntryPlaneAimAt>();
	}
	if (kind->name == "EntryPlaneResetControls") {
		return std::make_unique<EntryPlaneResetControls>();
	}
	if (kind->name == "EntryInfanteryResetControls") {
		return std::make_unique<EntryInfanteryResetControls>();
	}
	return nullptr;
}

const BAPInterpreter &infantry_interpreter() {
	static const InfantryInterpreter s_infantry;
	return s_infantry.interpreter;
}

const BAPInterpreter &vehicle_interpreter(PlanVehicle p_vehicle) {
	static const VehicleInterpreters s_vehicles;
	return s_vehicles.interpreters[size_t(p_vehicle)];
}
}
