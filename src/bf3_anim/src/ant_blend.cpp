#include "bf3/anim/ant_blend.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace bf3::anim {

namespace {

// SOURCE: notes R16-AN-eval E8 and its checker: AccelBlend and TimeScaleBlend release the outgoing subtree when at most
// 0.001 ticks remain at the start of an update, BezierBlend at 1.5e-5.
constexpr float kAccelDropTicks = 0.001f;
constexpr float kBezierDropTicks = 1.5e-5f;
// SOURCE: notes R16-AN-eval E8 checker: BlendCurve releases the outgoing subtree once its curve value is at most 0.01.
constexpr float kCurveDropValue = 0.01f;

// SOURCE: notes R16-AN-eval E8 and its checker: BlendCurve type 1's outgoing table over p = 0, 0.05, ..., 1.
// INFERRED: the note prints the table to three places. Settle: the table at full precision.
constexpr std::array<float, kAntBlendSamples + 1> kCurveS = { 1.0f, 0.973f, 0.961f, 0.943f, 0.917f, 0.881f, 0.832f,
	0.769f, 0.690f, 0.599f, 0.5f, 0.401f, 0.310f, 0.232f, 0.168f, 0.119f, 0.083f, 0.057f, 0.039f, 0.027f, 0.0f };

float table_at(const std::array<float, kAntBlendSamples + 1> &p_table, float p_progress) {
	const float f = std::clamp(p_progress, 0.0f, 1.0f) * float(kAntBlendSamples);
	const size_t i = std::min(size_t(f), kAntBlendSamples - 1);
	const float u = f - float(i);
	return p_table[i] + (p_table[i + 1] - p_table[i]) * u;
}

// SOURCE: notes R16-AN-eval E8 and its checker: types 0 and 2 are 21-sample tables of cos(p pi / 2) and
// 1 - sin(p pi / 2) read with linear interpolation; type 3 is 1 - p.
std::array<float, kAntBlendSamples + 1> curve_table(uint32_t p_type) {
	std::array<float, kAntBlendSamples + 1> t{};
	for (size_t i = 0; i <= kAntBlendSamples; ++i) {
		const double a = double(i) / double(kAntBlendSamples) * std::numbers::pi / 2.0;
		t[i] = p_type == 0 ? float(std::cos(a)) : float(1.0 - std::sin(a));
	}
	return t;
}

float curve_out(uint32_t p_type, float p_progress) {
	if (p_progress >= 1.0f) {
		return 0.0f;
	}
	static const std::array<float, kAntBlendSamples + 1> kCos = curve_table(0);
	static const std::array<float, kAntBlendSamples + 1> kSin = curve_table(2);
	switch (p_type) {
		case 0:
			return table_at(kCos, p_progress);
		case 1:
			return table_at(kCurveS, p_progress);
		case 2:
			return table_at(kSin, p_progress);
		default:
			return 1.0f - std::clamp(p_progress, 0.0f, 1.0f);
	}
}

float progress(const AntBlendDef &p_blend, float p_elapsed) {
	return p_blend.ticks > 0.0f ? std::clamp(p_elapsed / p_blend.ticks, 0.0f, 1.0f) : 1.0f;
}

}

float ant_blend_weight(const AntBlendDef &p_blend, float p_elapsed) {
	const float p = progress(p_blend, p_elapsed);
	switch (p_blend.kind) {
		case AntBlendKind::Instant:
			return 1.0f;
		case AntBlendKind::Accel:
		case AntBlendKind::TimeScale:
			return p;
		case AntBlendKind::Bezier:
			return p >= 1.0f ? 1.0f : table_at(p_blend.samples, p);
		case AntBlendKind::Curve:
			return 1.0f - curve_out(p_blend.curve_type, p);
	}
	return 1.0f;
}

// SOURCE: notes R16-AN-eval E8 and its checker: the elapsed time is advanced by dt and clamped to [0, T] before the
// weight is read, so the first update after a transition already weighs dt / T.
float AntBlendClock::advance(float p_ticks) {
	const float remaining = def.ticks - elapsed;
	elapsed = std::clamp(elapsed + std::max(p_ticks, 0.0f), 0.0f, std::max(def.ticks, 0.0f));
	weight = ant_blend_weight(def, elapsed);
	switch (def.kind) {
		case AntBlendKind::Instant:
			done = true;
			break;
		case AntBlendKind::Accel:
		case AntBlendKind::TimeScale:
			done = remaining <= kAccelDropTicks;
			break;
		case AntBlendKind::Bezier:
			// INFERRED: BezierBlend measures its remaining time at the start of the update, as AccelBlend does.
			// Settle: the Bezier release test traced (notes R16-AN-eval E8 gives only its threshold).
			done = remaining <= kBezierDropTicks;
			break;
		case AntBlendKind::Curve:
			done = curve_out(def.curve_type, progress(def, elapsed)) <= kCurveDropValue;
			break;
	}
	return weight;
}

// SOURCE: notes R16-AN-eval E4 and its checker: time advances by min(dt, NumTicks - time), clamps at NumTicks and
// never wraps; the clip is sampled at FPSScale x time and the delta trajectory between the previous and current time.
void AntClipClock::advance(float p_ticks) {
	previous = time;
	time += std::clamp(num_ticks - time, 0.0f, std::max(p_ticks, 0.0f));
}

}
