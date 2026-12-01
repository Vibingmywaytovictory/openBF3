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

// SOURCE: notes R12-U-hud D1 and D3 (the tag gets the icon, the prompt text through updateInteractingData and the
// button's key name with HoldButton false for a vehicle that is not an EquipmentFakeVehicle).
// INFERRED: the client pushes LookingAt for the tag as it does for the other 3D icons. Settle: the tag builder's
// LookingAt and IsClose pushes.
HudWorldTag vehicle_interaction_tag(
		uint32_t p_id, const Icon3dPlacement &p_placement, bool p_looking_at, std::string_view p_button_text) {
	HudWorldTag tag;
	tag.id = p_id;
	tag.component = HudTagComponent::Interaction;
	tag.x = p_placement.x;
	tag.y = p_placement.y;
	tag.scale = p_placement.scale;
	tag.alpha = p_placement.alpha;
	tag.data.push_back(HudDataEntry{ "Icons", As2Value::of(kUiInteractionVehicleIcon), true });
	tag.data.push_back(HudDataEntry{ "Interacting", As2Value::of(std::string(kUiEnterVehicleSid)), true });
	tag.data.push_back(HudDataEntry{ "ButtonText", As2Value::of(std::string(p_button_text)), true });
	tag.data.push_back(HudDataEntry{ "HoldButton", As2Value::of(false), true });
	tag.data.push_back(HudDataEntry{ "LookingAt", As2Value::of(p_looking_at), true });
	return tag;
}

}
