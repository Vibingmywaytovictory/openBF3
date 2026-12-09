#pragma once

#include "bf3/audio/haptics_feed.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/patch_instance.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/result.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace bf3::test {

struct ShakeTrace {
	std::vector<bf3::audio::PatchHaptics> blocks;
	bool finished = false;

	float peak(float bf3::audio::PatchHaptics::*p_axis) const {
		float out = 0.0f;
		for (const bf3::audio::PatchHaptics &h : blocks) {
			out = std::max(out, std::fabs(h.*p_axis));
		}
		return out;
	}
	uint32_t shaking() const {
		return uint32_t(std::count_if(blocks.begin(), blocks.end(),
				[](const bf3::audio::PatchHaptics &h) { return bf3::audio::has_haptics(h); }));
	}
	size_t first_shaking() const {
		const auto it = std::find_if(blocks.begin(), blocks.end(),
				[](const bf3::audio::PatchHaptics &h) { return bf3::audio::has_haptics(h); });
		return size_t(it - blocks.begin());
	}
};

inline ShakeTrace shake_trace(const std::shared_ptr<const bf3::core::audio::SoundProgram> &p_program,
		std::shared_ptr<const bf3::core::audio::WaveBank> p_bank, const bf3::audio::EmitterState &p_emitter,
		const bf3::audio::ListenerState &p_listener, uint32_t p_max_blocks) {
	bf3::core::Result<std::unique_ptr<bf3::audio::PatchInstance>> made = bf3::audio::PatchInstance::create(
			p_program, std::move(p_bank), bf3::audio::AudioTuning{}, 11, bf3::audio::kMixRate);
	REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
	bf3::audio::PatchInstance &inst = **made;
	inst.set_geometry(p_emitter, p_listener);
	inst.post_event(p_program->start_event, 0);
	std::vector<float> storage(size_t(bf3::core::audio::MasterBus::Unknown) * 2 * bf3::audio::kBlockFrames, 0.0f);
	bf3::audio::BusBuffers buses;
	for (size_t i = 0; i < size_t(bf3::core::audio::MasterBus::Unknown); ++i) {
		buses.channels[i][0] = storage.data() + (i * 2) * bf3::audio::kBlockFrames;
		buses.channels[i][1] = storage.data() + (i * 2 + 1) * bf3::audio::kBlockFrames;
	}
	ShakeTrace out;
	for (uint32_t b = 0; b < p_max_blocks && !inst.finished(); ++b) {
		std::fill(storage.begin(), storage.end(), 0.0f);
		buses.frames = bf3::audio::kBlockFrames;
		buses.first_frame = uint64_t(b) * bf3::audio::kBlockFrames;
		inst.process_block(buses);
		out.blocks.push_back(inst.haptics());
	}
	out.finished = inst.finished();
	return out;
}

}
