#include "shake_check.h"

#include "bf3/core/util/format.h"

#include <algorithm>
#include <cmath>

namespace bf3::godot_side {

namespace {

float largest(float p_pitch, float p_yaw, float p_roll) {
	return std::max({ std::fabs(p_pitch), std::fabs(p_yaw), std::fabs(p_roll) });
}

}

void ShakeTally::frame(
		const ShakeFrame &p_frame, const Classify &p_classify, const Shot &p_shot, const std::string &p_dir) {
	if (!p_frame.presented) {
		return;
	}
	++presented_;
	const float off = std::max(
			{ std::fabs(p_frame.camera[0] - p_frame.applied.yaw), std::fabs(p_frame.camera[1] - p_frame.applied.pitch),
					std::fabs(p_frame.camera[2] - p_frame.applied.roll) });
	if (!(off <= kShakeCameraToleranceRad)) {
		++mismatches_;
		worst_mismatch_ = std::isfinite(off) ? std::max(worst_mismatch_, off) : 1.0e9f;
	}
	const float camera = largest(p_frame.camera[1], p_frame.camera[0], p_frame.camera[2]);
	std::array<float, kShakeSourceKinds> peak{};
	for (const audio::ShakeEntry &e : p_frame.entries) {
		const float w = std::max(0.0f, e.life) * audio::kShakeWeightPerLife;
		const float v = largest(e.pitch, e.yaw, e.roll) * w;
		const size_t k = size_t(p_classify(e.source));
		peak[k] = std::max(peak[k], v);
	}
	size_t live = 0;
	for (const float v : peak) {
		live += v > kShakeSeenRad ? 1u : 0u;
	}
	for (size_t k = 0; k < kShakeSourceKinds; ++k) {
		if (!(peak[k] > kShakeSeenRad)) {
			continue;
		}
		ShakeKindTally &t = kinds_[k];
		++t.frames;
		t.alone += live == 1 ? 1u : 0u;
		t.peak_entry = std::max(t.peak_entry, peak[k]);
		if (camera > kShakeSeenRad) {
			++t.camera_frames;
			t.peak_camera = std::max(t.peak_camera, camera);
		}
		const bool wanted =
				ShakeSourceKind(k) == ShakeSourceKind::Explosion || ShakeSourceKind(k) == ShakeSourceKind::OwnHit;
		if (wanted && t.shot.empty() && camera >= kShakeShotRad && p_shot && !p_dir.empty()) {
			const std::string name =
					ShakeSourceKind(k) == ShakeSourceKind::Explosion ? "shake_explosion.png" : "shake_own_hit.png";
			const std::string path = p_dir + "/" + name;
			if (p_shot(path)) {
				t.shot = path;
			}
		}
	}
}

std::string ShakeTally::summary() const {
	std::string out =
			core::fmt("%u presented frames, %u where the camera turned other than the table asked (worst %.5f rad)",
					presented_, mismatches_, double(worst_mismatch_));
	for (size_t k = 0; k < kShakeSourceKinds; ++k) {
		const ShakeKindTally &t = kinds_[k];
		out += core::fmt(
				"; %s: %u frames in the table (%u alone), %u with the camera turned, entry peak %.4f rad, camera "
				"peak %.4f rad%s",
				std::string(kShakeSourceNames[k]).c_str(), t.frames, t.alone, t.camera_frames, double(t.peak_entry),
				double(t.peak_camera), t.shot.empty() ? "" : (", capture " + t.shot).c_str());
	}
	return out;
}

}
