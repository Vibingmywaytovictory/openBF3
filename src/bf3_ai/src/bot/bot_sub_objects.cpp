// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotSubObjects.cpp @c47317b
#include "bf3/ai/bot/bot_sub_objects.h"

#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/information_factory.h"

namespace bf3::ai {

void FireCorrectionData::new_target(uint32_t p_handle, const InformationManager &p_information) {
	needs_correction = true;
	target_new = true;
	correction_shot_out = true;
	miss_time = -1.0;
	const Information *const information = p_information.information(p_handle);
	correction = {};
	shot_target = information != nullptr ? information->ai_object() : nullptr;
}

}
