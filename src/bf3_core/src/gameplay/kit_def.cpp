#include "bf3/core/gameplay/kit_def.h"

#include "bf3/core/ids.h"
#include "gameplay_read.h"

namespace bf3::core::gameplay {

using namespace detail;

namespace {

struct ProgressionTable {
	const char *partition;
	UnlockGate gate;
};
constexpr ProgressionTable kProgressionTables[] = {
	{ "persistence/ranks/rankparams", UnlockGate::Rank },
	{ "persistence/unlocks/mpstaticunlocks", UnlockGate::Licence },
	{ "persistence/awards/awards", UnlockGate::Award },
	{ "persistence/scoring/scoring", UnlockGate::ScoringBucket },
};

void add_unlock_info(
		WorkBudget &r_budget, UnlockProgression &r_progression, const EbxValue &p_info, UnlockGate p_gate) {
	const std::optional<EbxValue> guid = p_info.get("UnlockGuid");
	if (const std::optional<Guid> g = guid ? guid->as_guid() : std::nullopt) {
		r_progression.gates.emplace(*g, p_gate);
		if (const OptionalEbxArray licences = array_of(r_budget, p_info.get("Licenses"));
				licences && licences->size() > 0) {
			r_progression.licensed.insert(*g);
		}
	}
}

void add_instance(WorkBudget &r_budget, UnlockProgression &r_progression, const EbxInstance &p_instance, UnlockGate p_gate) {
	if (const OptionalEbxArray array = array_of(r_budget, p_instance.get("UnlockInfos"))) {
		for (const EbxValue info : *array) {
			add_unlock_info(r_budget, r_progression, info, p_gate);
		}
	}
	if (const OptionalEbxArray array = array_of(r_budget, p_instance.get("Unlocks"))) {
		for (const EbxValue entry : *array) {
			if (const std::optional<EbxValue> info = entry.get("UnlockInfo")) {
				add_unlock_info(r_budget, r_progression, *info, p_gate);
			}
		}
	}
}

KitUnlock read_unlock(WorkBudget &r_budget, const EbxResolver &p_db, const EbxInstance &p_unlock, const UnlockProgression &p_progression) {
	KitUnlock out;
	out.unlock = partition_name(r_budget, p_db, p_unlock);
	out.type = copy_text(r_budget, p_unlock.type_name());
	if (p_unlock.is_a("SoldierWeaponUnlockAsset")) {
		out.weapon = ref_name(r_budget, p_db, p_unlock.data(), "Weapon");
	}
	if (const std::optional<double> id = number(p_unlock.data(), "Identifier");
			id && *id >= 0.0 && *id <= double(UINT32_MAX)) {
		out.identifier = uint32_t(*id);
	}
	out.gate = p_progression.gate(p_unlock.guid());
	const std::optional<EbxValue> extra = p_unlock.get("Extra");
	const std::optional<EbxRef> extra_ref = extra ? extra->as_ref() : std::nullopt;
	out.variant = extra_ref && !extra_ref->is_null();
	return out;
}

std::vector<KitSlot> read_table(WorkBudget &r_budget, const EbxResolver &p_db, const EbxStruct &p_kit, std::string_view p_field,
		const UnlockProgression &p_progression) {
	std::vector<KitSlot> out;
	const std::optional<EbxInstance> table = p_db.follow(p_kit, p_field);
	if (!table || !r_budget.take_type(table->data())) {
		return out;
	}
	for (const EbxInstance &part : follow_all(r_budget, p_db, table->data(), "UnlockParts")) {
		KitSlot slot;
		slot.ui_category_sid = text(r_budget, part.data(), "UICategorySid");
		for (const EbxInstance &unlock : follow_all(r_budget, p_db, part.data(), "SelectableUnlocks")) {
			slot.unlocks.push_back(read_unlock(r_budget, p_db, unlock, p_progression));
		}
		out.push_back(std::move(slot));
	}
	return out;
}

}

const char *weapon_slot_name(WeaponSlot p_slot) {
	switch (p_slot) {
		case WeaponSlot::Primary:
			return "primary";
		case WeaponSlot::Sidearm:
			return "sidearm";
		case WeaponSlot::Gadget1:
			return "gadget1";
		case WeaponSlot::Unused3:
			return "slot3";
		case WeaponSlot::KitItem:
			return "kit_item";
		case WeaponSlot::Gadget2:
			return "gadget2";
		case WeaponSlot::Grenade:
			return "grenade";
		case WeaponSlot::Knife:
			return "knife";
	}
	return "?";
}

const KitSlot *KitDef::slot(WeaponSlot p_slot) const {
	const size_t at = static_cast<size_t>(p_slot);
	return at < weapon_slots.size() ? &weapon_slots[at] : nullptr;
}

const char *unlock_gate_name(UnlockGate p_gate) {
	switch (p_gate) {
		case UnlockGate::Free:
			return "free";
		case UnlockGate::Rank:
			return "rank";
		case UnlockGate::Licence:
			return "licence";
		case UnlockGate::Award:
			return "award";
		case UnlockGate::ScoringBucket:
			return "scoring";
	}
	return "?";
}

UnlockGate UnlockProgression::gate(const Guid &p_unlock) const {
	const auto it = gates.find(p_unlock);
	return it == gates.end() ? UnlockGate::Free : it->second;
}

Result<UnlockProgression> read_unlock_progression(const EbxResolver &p_db, WorkBudget *p_budget) {
	WorkBudget own;
	WorkBudget &budget = p_budget != nullptr ? *p_budget : own;
	UnlockProgression out;
	for (const ProgressionTable &table : kProgressionTables) {
		const EbxPartition *partition = p_db.partition_by_name(table.partition);
		if (!partition) {
			continue;
		}
		++out.tables;
		BF3_TRY(budget.charge(partition->instance_count()));
		for (size_t i = 0; i < partition->instance_count(); ++i) {
			if (const std::optional<EbxInstance> instance = partition->instance(i)) {
				BF3_TRY(budget.charge_type(instance->data()));
				add_instance(budget, out, *instance, table.gate);
			}
		}
	}
	if (const Status spent = budget.status(); !spent) {
		return error_at("unlock progression", spent.error());
	}
	return out;
}

namespace {

// INFERRED: a slot's default is its first unlock that no rank, licence, award or scoring table gates and that has no
// Extra. Settle: a note on a fresh profile's default loadout.
const KitUnlock *first_free(const std::vector<KitUnlock> &p_unlocks) {
	for (const KitUnlock &u : p_unlocks) {
		if (u.gate == UnlockGate::Free && !u.variant) {
			return &u;
		}
	}
	return nullptr;
}

}

const KitUnlock *KitSlot::default_unlock() const {
	return first_free(unlocks);
}

const KitUnlock *KitDef::default_unlock(WeaponSlot p_slot) const {
	const KitSlot *s = slot(p_slot);
	return s != nullptr && progression_known ? s->default_unlock() : nullptr;
}

const KitUnlock *KitDef::default_specialization() const {
	return progression_known ? first_free(specializations) : nullptr;
}

Result<KitDef> read_kit_def(const EbxResolver &p_db, std::string_view p_asset, const UnlockProgression *p_progression, WorkBudget *p_budget) {
	WorkBudget own_budget;
	WorkBudget &budget = p_budget != nullptr ? *p_budget : own_budget;
	const std::string name = to_lower_ascii(p_asset);
	const EbxPartition *partition = p_db.partition_by_name(name);
	if (!partition) {
		return make_error("kit: no partition `" + name + "`");
	}
	const EbxInstance kit = partition->primary();
	if (!kit.is_a("VeniceSoldierCustomizationAsset")) {
		return make_error("kit: `" + name + "` is a " + std::string(kit.type_name()) + ", not a VeniceSoldierCustomizationAsset");
	}
	UnlockProgression own;
	if (!p_progression) {
		Result<UnlockProgression> read = read_unlock_progression(p_db, &budget);
		if (!read) {
			return error_at("kit " + name, read.error());
		}
		own = std::move(*read);
		p_progression = &own;
	}
	KitDef out;
	out.asset = name;
	BF3_TRY(budget.charge_type(kit.data()));
	out.label_sid = text(budget, kit.data(), "LabelSid");
	out.hud_icon = text(budget, kit.data(), "UIHudIcon");
	if (const std::optional<EbxValue> icon = kit.data().get_path("UIHudIcon")) {
		out.hud_icon_value = icon->enum_value().value_or(0);
	}
	out.progression_known = p_progression->known();
	out.weapon_slots = read_table(budget, p_db, kit.data(), "WeaponTable", *p_progression);
	for (KitSlot &slot : read_table(budget, p_db, kit.data(), "SpecializationTable", *p_progression)) {
		if (out.specialization_category_sid.empty()) {
			out.specialization_category_sid = slot.ui_category_sid;
		}
		for (KitUnlock &u : slot.unlocks) {
			out.specializations.push_back(std::move(u));
		}
	}
	for (const KitSlot &slot : read_table(budget, p_db, kit.data(), "VisualTable", *p_progression)) {
		out.visual_unlocks += slot.unlocks.size();
	}
	if (const Status spent = budget.status(); !spent) {
		return error_at("kit " + name, spent.error());
	}
	return out;
}

Result<std::vector<KitSlot>> read_weapon_customization(const EbxResolver &p_db, std::string_view p_weapon_unlock,
		const UnlockProgression &p_progression, WorkBudget *p_budget) {
	WorkBudget own;
	WorkBudget &budget = p_budget != nullptr ? *p_budget : own;
	const std::string name = to_lower_ascii(p_weapon_unlock);
	const std::string where = "weapon customization " + name;
	const EbxPartition *partition = p_db.partition_by_name(name);
	if (!partition) {
		return make_error(where + ": no partition");
	}
	const EbxInstance unlock = partition->primary();
	if (!unlock.is_a("SoldierWeaponUnlockAsset")) {
		return make_error(where + ": " + std::string(unlock.type_name()) + " is not a SoldierWeaponUnlockAsset");
	}
	const std::optional<EbxInstance> blueprint = p_db.follow(unlock.data(), "Weapon");
	if (!blueprint || !blueprint->is_a("SoldierWeaponBlueprint")) {
		return make_error(where + ": no SoldierWeaponBlueprint");
	}
	const std::optional<EbxInstance> weapon = p_db.follow(blueprint->data(), "Object");
	if (!weapon || !weapon->is_a("SoldierWeaponData")) {
		return make_error(where + ": the blueprint has no SoldierWeaponData");
	}
	BF3_TRY(budget.charge_type(weapon->data()));
	std::vector<KitSlot> out;
	if (const std::optional<EbxInstance> asset = p_db.follow(weapon->data(), "Customization")) {
		if (!asset->is_a("SoldierWeaponCustomizationAsset")) {
			return make_error(where + ": Customization is a " + std::string(asset->type_name()));
		}
		out = read_table(budget, p_db, asset->data(), "Customization", p_progression);
	}
	if (const Status spent = budget.status(); !spent) {
		return error_at(where, spent.error());
	}
	return out;
}

Result<TeamDef> read_team_data(const EbxResolver &p_db, const EbxInstance &p_team_data, WorkBudget *p_budget) {
	WorkBudget own;
	WorkBudget &budget = p_budget != nullptr ? *p_budget : own;
	if (!p_team_data.is_a("TeamData")) {
		return make_error("team: " + std::string(p_team_data.type_name()) + " is not a TeamData");
	}
	BF3_TRY(budget.charge_type(p_team_data.data()));
	TeamDef out;
	const EbxStruct t = p_team_data.data();
	out.team_data = partition_name(budget, p_db, p_team_data);
	out.faction = text(budget, t, "Faction");
	out.soldier = ref_name(budget, p_db, t, "Soldier");
	for (const EbxInstance &kit : follow_all(budget, p_db, t, "SoldierCustomization")) {
		out.kits.push_back(partition_name(budget, p_db, kit));
	}
	for (const EbxInstance &v : follow_all(budget, p_db, t, "VehicleCustomization")) {
		out.vehicle_customizations.push_back(partition_name(budget, p_db, v));
	}
	BF3_TRY(budget.status());
	return out;
}

}
