#pragma once

#include "bf3/core/audio/hdr_setting.h"

#include <cstdint>

namespace bf3::audio {

float hdr_level_db(double p_power_sum);

double hdr_output_power(float p_level_db);

float hdr_gain_db(float p_level_db, float p_top_db, float p_compress_factor, float p_overshoot_db, float p_headroom_db,
		bool p_bypass_headroom);

class HdrWindow {
public:
	HdrWindow() = default;
	void configure(const core::audio::HdrSetting &p_setting, uint32_t p_mix_rate);
	void reset();

	void step(float p_level_db, uint32_t p_frames);
	float top_db() const { return top_db_; }
	float bottom_db() const { return bottom_db_; }
	float energy() const { return energy_; }
	float level_db() const { return level_db_; }
	float release_s() const { return release_s_; }
	bool releasing() const { return releasing_; }
	float gain_db(float p_level_db, bool p_bypass_headroom = false) const;
	bool suspended(float p_loudness_db) const;
	float precull_db() const;
	const core::audio::HdrSetting &setting() const { return setting_; }

private:
	core::audio::HdrSetting setting_;
	uint32_t mix_rate_ = 48000;
	float top_db_ = 80.0f;
	float bottom_db_ = 35.0f;
	float energy_ = 0.0f;
	float energy_peak_ = 0.0f;
	float level_db_ = 0.0f;
	float release_s_ = 0.0f;
	bool releasing_ = false;
};

}
