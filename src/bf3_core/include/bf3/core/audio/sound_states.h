#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/result.h"

#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::audio {

// STAND-IN: a bound on the states one soundstates asset may list. Settle: the largest SoundStates count over every
// level, read with bf3dump.
inline constexpr size_t kMaxSoundStates = 64;

struct SoundStateDef {
	std::string name;
	float lp_cutoff_hz = 0.0f;
	float duration_s = 0.0f;
	float fade_in_s = 0.0f;
	float fade_out_s = 0.0f;
	bool fade_sound = false;
	bool hdr_setting = false;
	std::string bypass_sound;
	std::string mixer;
};

struct SoundStateSettings {
	std::vector<SoundStateDef> states;
	float impaired_hearing_impulse_threshold = 0.0f;
	float supression_threshold = 0.0f;

	const SoundStateDef *find(std::string_view p_name) const;
};

Result<SoundStateSettings> read_sound_states(const EbxResolver &p_db);

}
