#include "bf3/audio/hdr_window.h"

#include <algorithm>
#include <cmath>

namespace bf3::audio {

namespace {

// SOURCE: notes R-D3 3 (every window time is clamped to at least 1e-6 s).
constexpr float kMinTimeS = 1.0e-6f;
// SOURCE: notes R-D3 2 (the power sum starts at 1e-6).
constexpr double kPowerFloor = 1.0e-6;
// STAND-IN: a new sound more than 3 dB under the window bottom is not started. Settle: notes R4-D3's start and
// suspend rule (a new sound gets 3 s before it may be suspended).
constexpr float kPrecullMarginDb = 3.0f;

float finite_or(float p_v, float p_fallback) {
	return std::isfinite(p_v) ? p_v : p_fallback;
}

float step_fraction(float p_dt, float p_time_s) {
	return std::min(1.0f, p_dt / std::max(p_time_s, kMinTimeS));
}

}

// SOURCE: notes R-D3 2 (Lsum = max(0, 10 log10(sum))).
float hdr_level_db(double p_power_sum) {
	const double sum = kPowerFloor + (std::isfinite(p_power_sum) ? std::max(0.0, p_power_sum) : 0.0);
	return std::max(0.0f, float(10.0 * std::log10(sum)));
}

// SOURCE: notes R-D3 1 (an output adds 10^(P/10) with P floored at 0 dB).
double hdr_output_power(float p_level_db) {
	return std::pow(10.0, double(std::max(0.0f, finite_or(p_level_db, 0.0f))) / 10.0);
}

void HdrWindow::configure(const core::audio::HdrSetting &p_setting, uint32_t p_mix_rate) {
	setting_ = p_setting;
	mix_rate_ = std::max<uint32_t>(p_mix_rate, 1);
	reset();
}

void HdrWindow::reset() {
	top_db_ = setting_.window_min_top_db;
	bottom_db_ = setting_.window_min_bottom_db;
	energy_ = energy_peak_ = 0.0f;
	level_db_ = 0.0f;
	release_s_ = setting_.top_min_release_s;
	releasing_ = false;
}

// SOURCE: notes R-D3 3 and 4 (the energy integrator, the attack and the curve-timed release of the top, the bottom
// following Lsum - WindowSize), stepped once per mixer block.
// STAND-IN: dt is the 512-frame mixer block, where notes R4-D1 step the audio once per rendered frame with the clamped
// frame dt. Settle: drive the window from the frame dt.
void HdrWindow::step(float p_level_db, uint32_t p_frames) {
	const core::audio::HdrSetting &h = setting_;
	const float dt = float(p_frames) / float(mix_rate_);
	const float level = std::max(0.0f, finite_or(p_level_db, 0.0f));
	level_db_ = level;
	energy_ = std::min(h.max_allowed_energy, energy_ + std::max(0.0f, level - h.window_min_top_db) * dt);
	float top = top_db_;
	if (level >= top_db_) {
		top = top_db_ + step_fraction(dt, h.top_attack_s) * (level - top_db_);
		releasing_ = false;
	} else {
		if (!releasing_) {
			releasing_ = true;
			energy_peak_ = energy_;
		} else {
			energy_peak_ = std::max(energy_peak_, energy_);
			energy_ = std::max(0.0f, energy_ - (top_db_ - level) * h.discharge_factor * dt);
		}
		// WHY: the peak is 0 only while the top has never left WindowMinTop, where the release moves nothing.
		const float r = energy_peak_ > 0.0f ? std::clamp((energy_peak_ - energy_) / energy_peak_, 0.0f, 1.0f) : 1.0f;
		const float c = std::clamp(finite_or(h.top_release_curve.evaluate(r), 0.0f), 0.0f, 1.0f);
		release_s_ = (1.0f - c) * h.top_min_release_s + c * h.top_max_release_s;
		top = top_db_ + step_fraction(dt, release_s_) * (std::max(level, h.window_min_top_db) - top_db_);
	}
	top_db_ = std::max(h.window_min_top_db, top);
	const float x = (level - h.window_size_db) - std::max(bottom_db_, h.window_min_bottom_db);
	const float k = step_fraction(dt, x >= 0.0f ? h.bottom_attack_s : h.bottom_release_s);
	bottom_db_ = std::max(h.window_min_bottom_db, bottom_db_ + k * x);
}

// SOURCE: notes R-D3 HDR output gain (CompressFactor x min(P - top, AllowedOvershoot) - Headroom, no Headroom with
// BypassHeadroom).
float hdr_gain_db(float p_level_db, float p_top_db, float p_compress_factor, float p_overshoot_db, float p_headroom_db,
		bool p_bypass_headroom) {
	const float over = std::min(finite_or(p_level_db, 0.0f) - p_top_db, p_overshoot_db);
	return p_compress_factor * over - (p_bypass_headroom ? 0.0f : p_headroom_db);
}

// SOURCE: notes R-D3 5 (the effective top is at least WindowMinTop).
float HdrWindow::gain_db(float p_level_db, bool p_bypass_headroom) const {
	return hdr_gain_db(p_level_db, std::max(top_db_, setting_.window_min_top_db), setting_.compress_factor,
			setting_.allowed_overshoot_db, setting_.headroom_db, p_bypass_headroom);
}

// SOURCE: notes R-D3 culling and R4-D3's L (a sound under the threshold fails the sound-level test).
// STAND-IN: the threshold is the window bottom, where R-D3 7 take max(bottom, the MaxAudibleSoundCount cutoff).
// Settle: build R-D3's count cutoff.
bool HdrWindow::suspended(float p_loudness_db) const {
	return !(p_loudness_db >= bottom_db_);
}

float HdrWindow::precull_db() const {
	return bottom_db_ - kPrecullMarginDb;
}

}
