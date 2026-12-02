#include "bf3/core/ui/interaction_tag.h"

#include "ui_ebx.h"

#include <cmath>
#include <string>

namespace bf3::core::ui {

namespace {

float checked(std::optional<float> p_value, float p_default) {
	return p_value && std::isfinite(*p_value) && *p_value >= 0.0f && *p_value <= 4096.0f ? *p_value : p_default;
}

}

Result<InteractionLookAt> read_interaction_look_at(const EbxResolver &p_level, gameplay::WorkBudget *p_budget) {
	gameplay::WorkBudget local;
	gameplay::WorkBudget &budget = p_budget != nullptr ? *p_budget : local;
	BF3_TRY(budget.status());
	BF3_TRY(budget.charge_bytes(kInteractionCompPartition.size()));
	const EbxPartition *partition = p_level.partition_by_name(kInteractionCompPartition);
	if (partition == nullptr) {
		return make_error(
				std::string(kInteractionCompPartition) + ": interaction component partition does not resolve");
	}
	const EbxInstance primary = partition->primary();
	BF3_TRY(budget.charge_type(primary.data()));
	if (!primary.data().is_a("UIInteractionCompData")) {
		return make_error(std::string(kInteractionCompPartition) + ": primary instance is " +
				std::string(primary.type_name()) + ", not a UIInteractionCompData");
	}
	const EbxStruct s = primary.data();
	const InteractionLookAt d;
	InteractionLookAt out;
	out.min_look_at_threshold = checked(detail::f32(s, "MinLookAtThreshold"), d.min_look_at_threshold);
	out.max_look_at_threshold = checked(detail::f32(s, "MaxLookAtThreshold"), d.max_look_at_threshold);
	out.min_look_at_threshold_distance =
			checked(detail::f32(s, "MinLookAtThresholdDistance"), d.min_look_at_threshold_distance);
	out.from_data = true;
	return out;
}

// SOURCE: notes R12-U-hud D3 with its checker (ID_H_TO_ENTER_ localised with the vehicle's name as its first argument,
// an ID_ name localised itself; with no name ID_H_TO_ENTER_VEHICLE).
std::string vehicle_enter_text(const TranslateSid &p_translate, std::string_view p_name_sid) {
	const std::optional<std::string> name =
			p_translate && !p_name_sid.empty() ? p_translate(p_name_sid) : std::optional<std::string>();
	const std::optional<std::string> format =
			p_translate ? p_translate(kUiEnterNamedSid) : std::optional<std::string>();
	const size_t open = format ? format->find("{0") : std::string::npos;
	const size_t close = open != std::string::npos ? format->find('}', open) : std::string::npos;
	if (name && !name->empty() && close != std::string::npos) {
		return format->substr(0, open) + *name + format->substr(close + 1);
	}
	const std::optional<std::string> plain =
			p_translate ? p_translate(kUiEnterVehicleSid) : std::optional<std::string>();
	return plain.value_or(std::string(kUiEnterVehicleSid));
}

// SOURCE: notes R12-U-hud D1 and D3 (the tag gets the icon, the prompt text through updateInteractingData and the
// button's key name with HoldButton false for a vehicle that is not an EquipmentFakeVehicle).
// INFERRED: the text also goes to Label, as the AS2 updateTag hides middleTxt beside a button and only updateLabelData
// fills rightTxt. Settle: notes R12-U-hud D1's analyst question (which key carries the enter text).
HudWorldTag vehicle_interaction_tag(uint32_t p_id, const Icon3dPlacement &p_placement, bool p_looking_at,
		std::string_view p_button_text, std::string_view p_text) {
	HudWorldTag tag;
	tag.id = p_id;
	tag.component = HudTagComponent::Interaction;
	tag.x = p_placement.x;
	tag.y = p_placement.y;
	tag.scale = p_placement.scale;
	tag.alpha = p_placement.alpha;
	tag.data.push_back(HudDataEntry{ "Icons", As2Value::of(kUiInteractionVehicleIcon), true });
	tag.data.push_back(HudDataEntry{ "Interacting", As2Value::of(std::string(p_text)), true });
	tag.data.push_back(HudDataEntry{ "Label", As2Value::of(std::string(p_text)), true });
	tag.data.push_back(HudDataEntry{ "ButtonText", As2Value::of(std::string(p_button_text)), true });
	tag.data.push_back(HudDataEntry{ "HoldButton", As2Value::of(false), true });
	tag.data.push_back(HudDataEntry{ "LookingAt", As2Value::of(p_looking_at), true });
	return tag;
}

}
