#pragma once

#include "bf3/core/audio/mix_groups.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace bf3::audio {

// STAND-IN: a bound on the mixers pushed at once (the retail states push at most three). Settle: a note on the
// active mixer list's size.
inline constexpr size_t kMaxPushedMixers = 16;

class MixGroupMix {
public:
	void set_system(const core::audio::MixGroupSystem *p_system);
	bool push(const core::audio::MixPreset &p_preset);
	bool pop(uint32_t p_key);
	void step(float p_dt);

	float gain_db(uint16_t p_group) const;
	float pitch(uint16_t p_group) const;
	float own_gain_db(uint16_t p_group) const;
	size_t pushed() const { return mixer_count_; }
	uint32_t pushes_refused() const { return refused_; }

private:
	struct Entry {
		uint16_t group = core::audio::kNoMixGroup;
		float gain_db = 0.0f, pitch = 1.0f, attack_s = 0.0f, release_s = 0.0f;
		bool dominant = false;
	};
	struct Pushed {
		uint32_t key = 0;
		uint32_t references = 0;
		uint32_t entries = 0;
		std::array<Entry, core::audio::kMaxPresetGroups> entry{};
	};
	struct Group {
		uint16_t parent = core::audio::kNoMixGroup;
		bool touched = false;
		float gain = 0.0f, pitch = 1.0f;
		float target_gain = 0.0f, target_pitch = 1.0f;
		float gain_rate = 0.0f, pitch_rate = 0.0f;
		float attack_s = 0.0f, release_s = 0.0f;
		float effective_gain = 0.0f, effective_pitch = 1.0f;
	};

	std::array<Group, core::audio::kMaxMixGroups> groups_{};
	std::array<uint16_t, core::audio::kMaxMixGroups> order_{};
	size_t order_count_ = 0;
	std::array<Pushed, kMaxPushedMixers> mixers_{};
	size_t mixer_count_ = 0;
	uint32_t refused_ = 0;
};

}
