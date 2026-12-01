// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.h (getInput), AIBotActionPlan/BAPActionInline.h (mappedInput) and
// Code/BF2/IO/Input/Input.h (Input's inputs, mappingFlags, setInputIsMapped and setInput) @c47317b
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <array>
#include <cstdint>

namespace bf3::ai {

class PlanInput {
public:
	void set_input(PlayerInputMap p_input, float p_value) {
		if (size_t(p_input) < kPlayerInputCount) {
			inputs_[size_t(p_input)] = p_value;
		}
	}
	float input(PlayerInputMap p_input) const {
		return size_t(p_input) < kPlayerInputCount ? inputs_[size_t(p_input)] : 0.0f;
	}
	// WHY: BF2 masks the shift count to six bits, so an index past 63 aliases a low bit.
	void set_input_is_mapped(PlayerInputMap p_input, bool p_mapped) {
		const uint64_t bit = uint64_t(1) << (unsigned(p_input) & 0x3Fu);
		mapping_flags_ = p_mapped ? mapping_flags_ | bit : mapping_flags_ & ~bit;
	}
	bool is_mapped(PlayerInputMap p_input) const {
		return size_t(p_input) < kPlayerInputCount && ((mapping_flags_ >> unsigned(p_input)) & 1u) != 0;
	}
	float mapped_input(PlayerInputMap p_input) const { return is_mapped(p_input) ? input(p_input) : 0.0f; }
	uint64_t mapping_flags() const { return mapping_flags_; }
	void clear() { inputs_.fill(0.0f); }

private:
	std::array<float, kPlayerInputCount> inputs_{};
	uint64_t mapping_flags_ = 0;
};

}
