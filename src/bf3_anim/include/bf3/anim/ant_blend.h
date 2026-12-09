#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace bf3::anim {

enum class AntBlendKind : uint8_t { Instant, Accel, Bezier, Curve, TimeScale };

inline constexpr size_t kAntBlendSamples = 20;

struct AntBlendDef {
	AntBlendKind kind = AntBlendKind::Instant;
	std::string name;
	float ticks = 0.0f;
	std::array<float, kAntBlendSamples + 1> samples{};
	uint32_t curve_type = 3;
	bool sync_phase = false;
	bool weight_curves = false;
};

float ant_blend_weight(const AntBlendDef &p_blend, float p_elapsed);

struct AntBlendClock {
	AntBlendDef def;
	float elapsed = 0.0f;
	float weight = 0.0f;
	bool done = false;

	float advance(float p_ticks);
};

struct AntClipClock {
	float num_ticks = 0.0f;
	float fps_scale = 1.0f;
	uint32_t delta_trajectory = 0;
	float time = 0.0f;
	float previous = 0.0f;

	void advance(float p_ticks);
	float frame() const { return fps_scale * time; }
	float previous_frame() const { return fps_scale * previous; }
	bool emits_trajectory_delta() const { return delta_trajectory != 0; }
};

}
