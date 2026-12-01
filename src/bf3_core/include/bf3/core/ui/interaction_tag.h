#pragma once

#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/result.h"
#include "bf3/core/ui/hud_widgets.h"
#include "bf3/core/ui/icon3d_placement.h"

#include <cstdint>
#include <string_view>

namespace bf3::core {
class EbxResolver;
}

namespace bf3::core::ui {

inline constexpr std::string_view kInteractionCompPartition = "ui/uicomponents/uiinteractioncomp";

// SOURCE: notes R12-U-hud D3 (a vehicle target that is not an EquipmentFakeVehicle shows icon type 9, and with no
// name from the client's item table the text ID_H_TO_ENTER_VEHICLE).
inline constexpr int32_t kUiInteractionVehicleIcon = 9;
inline constexpr std::string_view kUiEnterVehicleSid = "ID_H_TO_ENTER_VEHICLE";

// SOURCE: bf3dump of MP_007's ui/uicomponents/uiinteractioncomp: every default in this block is that
// UIInteractionCompData's value.
struct InteractionLookAt {
	float min_look_at_threshold = 200.0f;
	float max_look_at_threshold = 500.0f;
	float min_look_at_threshold_distance = 5.0f;
	bool from_data = false;
};

Result<InteractionLookAt> read_interaction_look_at(
		const EbxResolver &p_level, gameplay::WorkBudget *p_budget = nullptr);

HudWorldTag vehicle_interaction_tag(
		uint32_t p_id, const Icon3dPlacement &p_placement, bool p_looking_at, std::string_view p_button_text);

}
