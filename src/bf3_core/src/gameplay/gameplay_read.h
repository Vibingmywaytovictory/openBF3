#pragma once

#include "bf3/core/ebx.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/result.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::gameplay::detail {

inline std::optional<double> number(const EbxValue &p_value) {
	if (const std::optional<double> f = p_value.as_f64()) {
		return f;
	}
	if (p_value.kind() == EbxValue::Kind::Enum) {
		return std::nullopt;
	}
	if (const std::optional<int64_t> i = p_value.as_i64()) {
		return static_cast<double>(*i);
	}
	if (const std::optional<uint64_t> u = p_value.as_u64()) {
		return static_cast<double>(*u);
	}
	return std::nullopt;
}

inline std::optional<double> number(const EbxStruct &p_object, std::string_view p_path) {
	const std::optional<EbxValue> v = p_object.get_path(p_path);
	return v ? number(*v) : std::nullopt;
}

inline double number_or(const EbxStruct &p_object, std::string_view p_path, double p_fallback) {
	return number(p_object, p_path).value_or(p_fallback);
}

inline int32_t enum_or(const EbxStruct &p_object, std::string_view p_path, int32_t p_fallback) {
	const std::optional<EbxValue> v = p_object.get_path(p_path);
	if (!v) {
		return p_fallback;
	}
	if (const std::optional<int32_t> e = v->enum_value()) {
		return *e;
	}
	const std::optional<int64_t> n = v->as_i64();
	return n && *n >= INT32_MIN && *n <= INT32_MAX ? int32_t(*n) : p_fallback;
}

inline std::optional<bool> boolean(const EbxStruct &p_object, std::string_view p_path) {
	const std::optional<EbxValue> v = p_object.get_path(p_path);
	return v ? v->as_bool() : std::nullopt;
}

inline std::string_view text_view(const EbxValue &p_value) {
	if (const std::optional<std::string_view> s = p_value.as_str()) {
		return *s;
	}
	if (const std::optional<std::string_view> e = p_value.enum_name()) {
		return *e;
	}
	return {};
}

inline std::string_view text_view(const EbxStruct &p_object, std::string_view p_path) {
	const std::optional<EbxValue> v = p_object.get_path(p_path);
	return v ? text_view(*v) : std::string_view();
}

inline std::optional<core::Vec3> vec3(const EbxStruct &p_object, std::string_view p_path) {
	const std::optional<EbxValue> v = p_object.get_path(p_path);
	return v ? v->as_vec3() : std::nullopt;
}

inline Result<level::LevelTransform> component_transform(const EbxInstance &p_component) {
	const std::optional<EbxValue> t = p_component.get("Transform");
	const std::optional<std::array<core::Vec3, 4>> rows = t ? t->as_transform() : std::nullopt;
	if (!rows) {
		return level::LevelTransform::identity();
	}
	for (const core::Vec3 &row : *rows) {
		for (const float c : row) {
			if (!std::isfinite(c) || std::fabs(c) > 1e30f) {
				return make_error("non-finite or out-of-range component Transform");
			}
		}
	}
	return level::LevelTransform::from_rows(*rows);
}

inline constexpr size_t kMaxVehicleComponents = 8192;
inline constexpr size_t kMaxVehicleComponentDepth = 32;

// STAND-IN: an UnlockComponentData subtree counts only with InvertUnlockTest, as for a player who owns no unlock; no
// vehicle loadout chooses one. Settle: a vehicle loadout with the unlock test.
inline bool active_component(const EbxInstance &p_component) {
	if (!p_component.is_a("ComponentData") || boolean(p_component.data(), "Excluded").value_or(false)) {
		return false;
	}
	return !p_component.is_a("UnlockComponentData") || boolean(p_component.data(), "InvertUnlockTest").value_or(false);
}

inline std::string copy_text(WorkBudget &r_budget, std::string_view p_text) {
	if (!r_budget.take(1 + p_text.size() / WorkBudget::kBytesPerUnit)) {
		return {};
	}
	return std::string(p_text);
}

inline std::string text(WorkBudget &r_budget, const EbxStruct &p_object, std::string_view p_path) {
	return copy_text(r_budget, text_view(p_object, p_path));
}

inline size_t array_cost(const EbxArray &p_array) {
	return p_array.size();
}

inline OptionalEbxArray array_of(WorkBudget &r_budget, const std::optional<EbxValue> &p_value) {
	const OptionalEbxArray out = p_value ? p_value->as_array() : OptionalEbxArray();
	if (!out) {
		return OptionalEbxArray();
	}
	if (!r_budget.take(array_cost(*out))) {
		return OptionalEbxArray();
	}
	return out;
}

inline OptionalEbxArray array_of(WorkBudget &r_budget, const EbxStruct &p_object, std::string_view p_path) {
	return array_of(r_budget, p_object.get_path(p_path));
}

inline std::vector<EbxInstance> follow_all(WorkBudget &r_budget, const EbxResolver &p_db, const EbxStruct &p_object, std::string_view p_field) {
	std::vector<EbxInstance> out;
	const OptionalEbxArray list = array_of(r_budget, p_object.get(p_field));
	if (!list) {
		return out;
	}
	out.reserve(list->size());
	for (const EbxValue element : *list) {
		const std::optional<EbxRef> r = element.as_ref();
		if (r) {
			if (const std::optional<EbxInstance> i = p_db.resolve(p_object.partition(), *r)) {

				if (!r_budget.take_type(i->data())) {
					return out;
				}
				out.push_back(*i);
			}
		}
	}
	return out;
}

inline std::string partition_name(WorkBudget &r_budget, const EbxResolver &p_db, const EbxInstance &p_instance) {
	return copy_text(r_budget, p_db.name_of(p_instance.partition().guid()).value_or(std::string_view()));
}

inline std::string ref_name(WorkBudget &r_budget, const EbxResolver &p_db, const EbxStruct &p_object, std::string_view p_field) {
	const std::optional<EbxInstance> target = p_db.follow(p_object, p_field);
	return target ? partition_name(r_budget, p_db, *target) : std::string();
}

inline AiWeaponStrengths ai_weapon_strengths(const EbxResolver &p_db, const EbxStruct &p_weapon) {
	AiWeaponStrengths out;
	const std::optional<EbxInstance> ai = p_db.follow(p_weapon, "AIData");
	if (!ai || !ai->is_a("AIWeaponData")) {
		return out;
	}
	const EbxStruct d = ai->data();
	// INFERRED: a profile is authored when it is a named AIWeaponData asset; a weapon's own unnamed instance is the
	// type's default. Settle: how BF3's AI treats an unnamed AIData.
	out.authored = !text_view(d, "Name").empty();
	out.infantry = static_cast<float>(number_or(d, "Strengths.Infantry", 0));
	out.light_armour = static_cast<float>(number_or(d, "Strengths.LightArmour", 0));
	out.heavy_armour = static_cast<float>(number_or(d, "Strengths.HeavyArmour", 0));
	out.helicopter = static_cast<float>(number_or(d, "Strengths.Helicopter", 0));
	return out;
}

inline std::vector<std::pair<std::string, double>> scalars(WorkBudget &r_budget, const EbxInstance &p_object) {
	std::vector<std::pair<std::string, double>> out;
	if (!r_budget.charge_fields(p_object.data()).ok()) {
		return out;
	}
	for (const EbxField &f : p_object.fields()) {
		if (f.name == "IndexInBlueprint" || f.name == "IsEventConnectionTarget" || f.name == "IsPropertyConnectionTarget" ||
				f.name == "RuntimeComponentCount") {
			continue;
		}
		if (const std::optional<bool> b = f.value.as_bool()) {
			out.emplace_back(copy_text(r_budget, f.name), *b ? 1.0 : 0.0);
		} else if (const std::optional<double> n = number(f.value)) {
			out.emplace_back(copy_text(r_budget, f.name), *n);
		}
	}
	return out;
}

}
