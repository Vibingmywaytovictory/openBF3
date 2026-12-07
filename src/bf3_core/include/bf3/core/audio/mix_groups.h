#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/ids.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::audio {

inline constexpr std::string_view kMixerSystemPartition = "sound/mixersystem";
// STAND-IN: bounds on a mixer system's GroupIndex (1..88 in MP_007's) and on the groups one preset touches (seven in
// spawnmenu_soundstate_mixer). Settle: the largest of each over every level, read with bf3dump.
inline constexpr uint16_t kMaxMixGroups = 256;
inline constexpr size_t kMaxPresetGroups = 64;
inline constexpr uint16_t kNoMixGroup = 0;

struct MixGroupDef {
	std::string name;
	uint16_t index = kNoMixGroup;
	uint16_t parent = kNoMixGroup;
	Guid instance;
};

struct MixGroupSystem {
	std::vector<MixGroupDef> groups;

	std::optional<uint16_t> index_of(const Guid &p_instance) const;
	std::optional<uint16_t> index_named(std::string_view p_name) const;
};

Result<MixGroupSystem> read_mix_group_system(const EbxResolver &p_db);

struct MixPresetGroup {
	uint16_t group = kNoMixGroup;
	float gain_db = 0.0f;
	float pitch = 1.0f;
	float attack_s = 0.0f;
	float release_s = 0.0f;
	bool dominant = false;
};

struct MixPreset {
	std::string mixer;
	uint32_t key = 0;
	bool group_states = false;
	std::vector<MixPresetGroup> groups;
};

uint32_t mix_preset_key(std::string_view p_mixer);

Result<MixPreset> read_mix_preset(const EbxResolver &p_db, std::string_view p_mixer, const MixGroupSystem &p_system);

Result<uint16_t> read_patch_mix_group(const EbxResolver &p_db, const EbxStruct &p_patch);

}
