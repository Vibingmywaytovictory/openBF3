#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/ids.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bf3::core::audio {

struct SoundPatchInfo {
	std::string name;
	bool looping = false;
	bool persistent = false;
	float loudness_db = 0.0f;
	uint32_t default_start_event = 0;
	uint32_t default_stop_event = 0;
	std::vector<uint32_t> public_parameters;
};

Result<SoundPatchInfo> read_sound_patch_info(const EbxResolver &p_db, const EbxInstance &p_patch);

struct SoundEntityElement {
	std::string name;
	uint32_t start_event = 0;
	uint32_t stop_event = 0;
};

struct SoundEntityAsset {
	bool valid = false;
	bool is_patch = false;
	SoundPatchInfo patch;
	std::vector<SoundEntityElement> elements;
};

// SOURCE: notes R22-SS-vo Q2 Data fields and Rule 2.1 (SoundPatchAsset or the wrapper with an asset list).
Result<SoundEntityAsset> read_sound_entity_asset(const EbxResolver &p_db, const EbxInstance &p_sound);

}
