#include "patch_state.h"

#include "bf3/core/util/finite.h"

#include <algorithm>
#include <cmath>

namespace bf3::audio {

using namespace detail;
using ca::SoundNode;
using ca::SoundNodeType;
using core::finite_or_zero;

namespace detail {

// STAND-IN: per-instance hashed draws stand in for the audio system's generator (notes R3-D7 E: s = 630360016 s mod
// 2^31 - 1, seeded 1973272912). Settle: draw from that generator in BF3's call order.
double uniform01(uint64_t p_seed, uint32_t p_node, uint32_t p_draw) {
	const uint64_t h = splitmix64(splitmix64(p_seed ^ (uint64_t(p_node) << 32)) ^ uint64_t(p_draw));
	return double(h >> 11) * (1.0 / 9007199254740992.0);
}

}

namespace {

constexpr float kPi = 3.14159265358979323846f;
// STAND-IN: Equal and the case values match within 0.001, where notes R5-AU1 1 and R5-AU2 B compare exactly.
// Settle: compare exactly as the notes read.
constexpr float kCaseTolerance = 0.001f;

// STAND-IN: the Cosine fade is a raised cosine and a group fades in by 1 minus the previous group's fade-out, where
// notes R-D2 use cos and sin of round(90 t) degrees. Settle: build R-D2's quantised equal-power law.
float fade_out(ca::FaderType p_type, float p_t) {
	const float t = std::clamp(p_t, 0.0f, 1.0f);
	if (p_type == ca::FaderType::Cosine) {
		return 0.5f + 0.5f * std::cos(kPi * t);
	}
	return 1.0f - t;
}

float band_t(float p_control, float p_begin, float p_end) {
	if (p_end <= p_begin) {
		return p_control < p_begin ? 0.0f : 1.0f;
	}
	return (p_control - p_begin) / (p_end - p_begin);
}

}

namespace detail {

// SOURCE: notes R2-D5 1 and 2 (the curve at max(0, d - MinDistance), d 0 for a Listener-sourced output, 0 dB for a
// curve of fewer than 2 points).
// STAND-IN: an Output-sourced output is measured from the sound, without its own transform. Settle: output transforms.
float distance_gain_db(const ca::SoundOutput &p_output, float p_metres) {
	if (p_output.attenuation.points.size() < 2) {
		return 0.0f;
	}
	const float d = p_output.transform == ca::OutputTransformSource::Listener ? 0.0f : p_metres;
	return p_output.attenuation.evaluate(std::max(0.0f, d - p_output.min_distance));
}

// SOURCE: notes R5-AU2 B (Less X < Y, Greater X > Y, LessOrEqual, GreaterOrEqual, Equal X = Y).
bool condition(ca::ConditionOp p_op, float x, float y) {
	switch (p_op) {
		case ca::ConditionOp::And:
			return on(x) && on(y);
		case ca::ConditionOp::Or:
			return on(x) || on(y);
		case ca::ConditionOp::XOr:
			return on(x) != on(y);
		case ca::ConditionOp::Equal:
			return std::fabs(x - y) <= kCaseTolerance;
		case ca::ConditionOp::Less:
			return x < y;
		case ca::ConditionOp::Greater:
			return x > y;
		case ca::ConditionOp::LessOrEqual:
			return x <= y;
		case ca::ConditionOp::GreaterOrEqual:
			return x >= y;
		case ca::ConditionOp::Unknown:
			return false;
	}
	return false;
}

}

void PatchInstance::State::evaluate_program(uint64_t p_frame, bool p_timed) {
	const ca::SoundProgram &p = *program;
	// SOURCE: notes R2-D1 (one audio update per client frame with its dt) for an instance its owner updates per frame.
	// STAND-IN: any other instance takes each mixer sub-block, split at events, as an update. Settle: frame updates.
	const float dt = p_timed ? float(update_seconds) : 0.0f;
	if (p_timed) {
		update_seconds = 0.0;
	}
	haptics = PatchHaptics{};
	if (stop_register != ca::kNoRegister && on(registers[stop_register])) {
		stop_seen = true;
	}
	for (uint32_t ni = 0; ni < p.nodes.size(); ++ni) {
		const SoundNode &n = p.nodes[ni];
		NodeState &s = nodes[ni];
		switch (n.type) {
			case SoundNodeType::Receive:
				for (uint16_t c = 0; c < n.children_count; ++c) {
					const SoundNode &e = child(n, c);
					write(port(e, cp::ReceiveOut), read(port(e, cp::ReceiveSource)));
				}
				break;
			case SoundNodeType::Send:
				// SOURCE: notes R13-SS-drone Checker (Send copies its In into the target parameter's value slot, which
				// a Receive reads on the next update).
				for (uint16_t c = 0; c < n.children_count; ++c) {
					const SoundNode &e = child(n, c);
					write(port(e, cp::SendTarget), read(port(e, cp::SendIn)));
				}
				break;
			case SoundNodeType::MixerReceive:
				for (uint16_t c = 0; c < n.children_count; ++c) {
					const SoundNode &e = child(n, c);
					write(port(e, cp::MixerEntryOut), mixer_values[e.aux]);
				}
				break;
			case SoundNodeType::Physics:
				// SOURCE: notes R9-VS-nodes Rule 6 (Distance, Velocity, RelativeVelocity as magnitudes; the angles
				// in degrees, two-argument arctangents times -180/pi).
				// INFERRED: our azimuth and elevation are the arctangents' operands. Settle: the axis convention.
				write(port(n, cp::PhysDistance), geometry.distance);
				write(port(n, cp::PhysAzimuth), geometry.azimuth * -180.0f / kPi);
				write(port(n, cp::PhysElevation), geometry.elevation * -180.0f / kPi);
				write(port(n, cp::PhysVelocity), geometry.velocity);
				write(port(n, cp::PhysRelativeVelocity), geometry.relative_speed);
				break;
			case SoundNodeType::Delta:
				// SOURCE: notes R5-VS1 Rule 10 (each DeltaGroup with both ports gives In minus the previous update's, 0 first).
				for (uint16_t g = 0; g < n.children_count; ++g) {
					const SoundNode &e = child(n, g);
					if (!port(e, cp::DeltaGroupIn).connected() || !port(e, cp::DeltaGroupDelta).connected()) {
						continue;
					}
					GroupState &gs = groups[child_index(n, g)];
					const float in = read(port(e, cp::DeltaGroupIn));
					write(port(e, cp::DeltaGroupDelta), gs.primed ? in - gs.previous : 0.0f);
					if (frame_updates && p_timed) {
						gs.previous = in;
						gs.primed = true;
					}
				}
				break;
			case SoundNodeType::Orientation:
				// INFERRED: ListenerRelativeYaw and Pitch in degrees of the emitter's forward in the listener's frame, Roll 0.
				// Settle: a note on the Orientation node.
				write(port(n, cp::OriYaw), geometry.relative_yaw_deg);
				write(port(n, cp::OriPitch), geometry.relative_pitch_deg);
				write(port(n, cp::OriRoll), 0.0f);
				break;
			case SoundNodeType::MultiCrossfader: {
				// SOURCE: notes R5-AU1 Rule 1 and the R-D2 checker (in range when prevBegin < x < FadeEnd, -1e7 first; a
				// node Start re-fires every group in range; unlocked groups start on entry only while the node is started).
				const bool start = rose(port(n, cp::McfStart));
				const bool stop = on(read(port(n, cp::McfStop)));
				const float live = read(port(n, cp::McfControl));
				const bool lock = (n.flags & ca::kFlagLockControlValue) != 0;
				if (lock && start) {
					s.latched = live;
					s.mode = 1;
				}
				const float control = (lock && s.mode) ? s.latched : live;

				for (uint16_t g = 0; g < n.children_count; ++g) {
					const SoundNode &e = child(n, g);
					const ca::FaderType type = ca::FaderType(e.option);
					float amp = fade_out(type, band_t(control, flt(e, cp::GroupFadeBegin), flt(e, cp::GroupFadeEnd)));
					if (g > 0) {
						const SoundNode &prev = child(n, g - 1);
						const float t = band_t(control, flt(prev, cp::GroupFadeBegin), flt(prev, cp::GroupFadeEnd));
						amp *= 1.0f - fade_out(ca::FaderType(prev.option), t);
					}
					amp *= flt(e, cp::GroupFadeAmplitude);
					GroupState &gs = groups[child_index(n, g)];
					gs.amplitude = finite_or_zero(amp);
					write(port(e, cp::GroupAmplitude), gs.amplitude);
					const float lower = g > 0 ? flt(child(n, g - 1), cp::GroupFadeBegin) : -1.0e7f;
					const bool in_range = lower < control && control < flt(e, cp::GroupFadeEnd);
					bool start_out = false, stop_out = false;
					if (start && in_range) {
						start_out = true;
						gs.started = true;
					} else if (!start && !lock && in_range != gs.in_range) {
						start_out = in_range && s.pulse != 0;
						stop_out = !in_range;
						gs.started = start_out;
					}
					gs.in_range = in_range;
					if (stop && gs.started) {
						stop_out = true;
						gs.started = false;
					}
					write(port(e, cp::GroupStart), start_out ? 1.0f : 0.0f);
					write(port(e, cp::GroupStop), stop_out ? 1.0f : 0.0f);
				}
				s.pulse = stop ? 0 : (start ? 1 : s.pulse);
				break;
			}
			case SoundNodeType::Adsr: {
				// SOURCE: notes R-D1 Adsr (linear attack to 1 over A, decay to S over D, release to 0 over R, Finished at 0).
				// STAND-IN: a re-trigger and a release start from the current value, where R-D1 restarts at 0 and releases
				// from S after A + D. Settle: follow R-D1's stages.
				const float a = read(port(n, cp::AdsrA)), d = read(port(n, cp::AdsrD)), sus = std::clamp(read(port(n, cp::AdsrS)), 0.0f, 1.0f);
				const float r = read(port(n, cp::AdsrR));
				float finished = s.pulse ? 1.0f : 0.0f;
				s.pulse = 0;
				if (rose(port(n, cp::AdsrTrigger))) {
					s.mode = uint8_t(AdsrPhase::Attack);
					if (!(a > 0.0f)) {
						s.value = 1.0f;
						s.mode = uint8_t(AdsrPhase::Decay);
					}
				}
				if (s.mode == uint8_t(AdsrPhase::Decay) && !(d > 0.0f)) {
					s.value = sus;
					s.mode = uint8_t(AdsrPhase::Sustain);
				}
				// INFERRED: with no Release input a held Trigger level sustains and the release starts once it reads off,
				// where notes R-D1 3 release right after A + D. Settle: a note on an Adsr triggered by a held level.
				const bool gate_closed = !port(n, cp::AdsrRelease).connected() && !on(read(port(n, cp::AdsrTrigger))) &&
						s.mode == uint8_t(AdsrPhase::Sustain);
				if ((on(read(port(n, cp::AdsrRelease))) || gate_closed) && s.mode != uint8_t(AdsrPhase::Idle) &&
						s.mode != uint8_t(AdsrPhase::Release)) {
					if (r > 0.0f) {
						s.mode = uint8_t(AdsrPhase::Release);
						s.release_rate = s.value / r;
					} else {
						s.value = 0.0f;
						s.mode = uint8_t(AdsrPhase::Idle);
						finished = 1.0f;
					}
				}
				write(port(n, cp::AdsrValue), s.value);
				write(port(n, cp::AdsrFinished), finished);
				break;
			}
			case SoundNodeType::Lfo: {
				// SOURCE: notes R9-VS-nodes Rule 1 (rate clamped to 10..100 Hz, f = Hz / rate, noise u (0.25/fc +
				// 0.5) through an RBJ two-pole at w = f below 0.5; Out = Min + h + h y Amplitude).
				std::array<float, 4> &hist = s.history;
				if (dt > 0.0f) {
					const double rate = std::clamp(1.0 / std::max(double(dt), 1.0e-6), 10.0, 100.0);
					const double f = double(read(port(n, cp::LfoHz))) / rate;
					const double fc = std::clamp(f, 1.0e-6, 0.5);
					const double noise = (2.0 * uniform01(seed, ni, s.draws++) - 1.0) * (0.25 / fc + 0.5);
					double y = noise;
					if (f < 0.5) {
						const double c = std::cos(f), sn = std::sin(f), a0 = 1.0 + sn;
						const double a1 = -2.0 * c / a0, a2 = (1.0 - sn) / a0, b1 = (1.0 - c) / a0, b0 = b1 * 0.5;
						y = std::clamp(
								b0 * noise + b1 * hist[0] + b0 * hist[1] - a1 * hist[2] - a2 * hist[3], -1.0, 1.0);
					}
					hist = { float(noise), hist[0], float(finite_or_zero(y)), hist[2] };
				}
				const float mn = flt(n, cp::LfoMin), mx = flt(n, cp::LfoMax);
				const double half = 0.5 * (double(mx) - mn);
				write(port(n, cp::LfoOut),
						finite_or_zero(mn + half + half * double(hist[2]) * read(port(n, cp::LfoAmplitude))));
				break;
			}
			case SoundNodeType::NumberGenerator:
				// SOURCE: notes R5-AU1 Rule 1 (on Trigger, Y = uniform(Min, Max); Y holds otherwise).
				if (rose(port(n, cp::NumTrigger))) {
					const float mn = flt(n, cp::NumMin), mx = flt(n, cp::NumMax);
					s.value = finite_or_zero(mn + (double(mx) - mn) * uniform01(seed, ni, s.draws++));
				}
				write(port(n, cp::NumY), s.value);
				break;
			case SoundNodeType::ParameterFilterLinear: {
				const float in = read(port(n, cp::PflIn));
				// STAND-IN: the first evaluation sets Out to In; the notes give no starting Out. Settle: a note on the starting Out.
				if (!s.mode) {
					s.value = in;
					s.mode = 1;
				}
				// SOURCE: notes R5-VS1 Rule 10 (Out moves toward In by at most AttackSpeed or ReleaseSpeed x dt in the
				// update and is written in that update).
				if (in > s.value) {
					s.value = std::min(in, s.value + std::max(0.0f, read(port(n, cp::PflAttack))) * dt);
				} else if (in < s.value) {
					s.value = std::max(in, s.value - std::max(0.0f, read(port(n, cp::PflRelease))) * dt);
				}
				write(port(n, cp::PflOut), s.value);
				break;
			}
			case SoundNodeType::Timer: {
				// SOURCE: notes R9-VS-nodes Rule 2 (unconnected or fired Start restarts, fired Stop halts, t >
				// max(Period, dt) ticks keeping the rest; SingleShot stops; Progress t / max(Period, dt)).
				const ca::SoundPort &start = port(n, cp::TimerStart);
				if (!start.connected() || rose(start)) {
					s.mode = 1;
					s.value = 0.0f;
				}
				if (rose(port(n, cp::TimerStop))) {
					s.mode = 0;
				}
				float tick = 0.0f, progress = 0.0f;
				if (s.mode) {
					s.value += dt;
					const float period = std::max(read(port(n, cp::TimerPeriod)), dt);
					if (period > 0.0f) {
						if (s.value > period) {
							s.value -= std::floor(s.value / period) * period;
							tick = 1.0f;
							if (ca::TimerMode(n.option) == ca::TimerMode::SingleShot) {
								s.mode = 0;
							}
						}
						progress = s.value / period;
					}
				}
				write(port(n, cp::TimerTick), tick);
				write(port(n, cp::TimerProgress), progress);
				break;
			}
			case SoundNodeType::EventGate: {
				// SOURCE: notes R9-VS-nodes Rule 3 (the clock falls by dt to at least -1; a fired In passes at or below
				// 0 with Enable not 0 and restarts the clock at CoolDownTime; events while cooling are dropped).
				s.value = std::max(s.value - dt, -1.0f);
				bool out = false;
				if (rose(port(n, cp::GateIn)) && s.value <= 0.0f && read(port(n, cp::GateEnable)) != 0.0f) {
					out = true;
					s.value = read(port(n, cp::GateCoolDown));
				}
				write(port(n, cp::GateOut), out ? 1.0f : 0.0f);
				break;
			}
			case SoundNodeType::ScaleClamp:
				write(port(n, cp::ScOut),
						ca::scale_clamp(read(port(n, cp::ScIn)), read(port(n, cp::ScInMin)), read(port(n, cp::ScInMax)),
								read(port(n, cp::ScOutMin)), read(port(n, cp::ScOutMax))));
				break;
			case SoundNodeType::SimpleTransform:
				write(port(n, cp::StZ), ca::simple_transform(n.option, read(port(n, cp::StX)), read(port(n, cp::StY))));
				break;
			case SoundNodeType::Crossfader2: {
				// SOURCE: notes R9-VS-nodes Rule 5 (k = trunc(90 clamp(Ctrl, 0, 1)) whole degrees; cos k and sin k,
				// each clamped to 0..1).
				const float c = std::clamp(read(port(n, cp::Cf2Ctrl)), 0.0f, 1.0f);
				const double k = std::trunc(90.0 * double(c)) * double(kPi) / 180.0;
				write(port(n, cp::Cf2Out1), float(std::clamp(std::cos(k), 0.0, 1.0)));
				write(port(n, cp::Cf2Out2), float(std::clamp(std::sin(k), 0.0, 1.0)));
				break;
			}
			case SoundNodeType::SimpleValueSelector: {
				// SOURCE: notes R5-AU1 Rule 1 (Out = OutValues[index], an index past the end gives the last entry).
				// STAND-IN: floor in place of truncation, and an index at or below -1 gives the first entry where the R5-AU1
				// checker gives the last. Settle: follow the R5-AU1 checker.
				const uint32_t count = n.floats_count;
				float out = 0.0f;
				if (count > 0) {
					const float idx = std::floor(read(port(n, cp::SvsIndex)));
					const uint32_t i = idx <= 0.0f ? 0u : (idx >= float(count - 1) ? count - 1 : uint32_t(idx));
					out = flt(n, i);
				}
				write(port(n, cp::SvsOut), out);
				break;
			}
			case SoundNodeType::Switcher: {
				// SOURCE: notes R5-AU1 Rule 1 (on Trigger, the CaseTrigger of the entry whose CaseValue equals Value fires).
				// STAND-IN: with no case matched the Default value is tried. Settle: a note on the Switcher's Default.
				const bool trigger = rose(port(n, cp::SwTrigger));
				const float value = read(port(n, cp::SwValue));
				int32_t hit = -1;
				if (trigger) {
					for (int pass = 0; pass < 2 && hit < 0; ++pass) {
						const float v = pass == 0 ? value : flt(n, cp::SwDefault);
						for (uint16_t c = 0; c < n.children_count; ++c) {
							if (std::fabs(flt(child(n, c), cp::CaseValue) - v) <= kCaseTolerance) {
								hit = c;
								break;
							}
						}
					}
				}
				for (uint16_t c = 0; c < n.children_count; ++c) {
					write(port(child(n, c), cp::SwitchCaseTrigger), int32_t(c) == hit ? 1.0f : 0.0f);
				}
				break;
			}
			case SoundNodeType::ValueSelector: {
				// SOURCE: notes R9-VS-nodes Rule 7 (the first entry whose CaseValue equals Value exactly, else the last
				// entry whose CaseValue equals DefaultCaseValue, else Out keeps its value).
				const float value = read(port(n, cp::VsValue));
				int32_t hit = -1;
				for (uint16_t c = 0; c < n.children_count && hit < 0; ++c) {
					hit = flt(child(n, c), cp::CaseValue) == value ? int32_t(c) : -1;
				}
				const bool matched = hit >= 0;
				for (uint16_t c = 0; c < n.children_count && !matched; ++c) {
					hit = flt(child(n, c), cp::CaseValue) == flt(n, cp::VsDefault) ? int32_t(c) : hit;
				}
				if (hit >= 0) {
					write(port(n, cp::VsOut), read(port(child(n, uint32_t(hit)), cp::VsEntryInput)));
				}
				break;
			}
			case SoundNodeType::DeMux: {
				// SOURCE: notes R5-AU1 Rule 1 (output trunc(Value) fires on Trigger; WrapValue takes it mod the outputs).
				// STAND-IN: floor, and without WrapValue a past-end index fires the last output where R5-AU1 fires none.
				// Settle: follow R5-AU1.
				const bool trigger = rose(port(n, cp::DeMuxTrigger));
				int64_t hit = -1;
				if (trigger && n.children_count > 0) {
					const double v = std::floor(double(read(port(n, cp::DeMuxValue))));
					const int64_t count = n.children_count;
					if (n.flags & ca::kFlagWrapValue) {
						hit = int64_t(std::fmod(std::fmod(v, double(count)) + double(count), double(count)));
					} else {
						hit = v <= 0.0 ? 0 : (v >= double(count - 1) ? count - 1 : int64_t(v));
					}
				}
				for (uint16_t c = 0; c < n.children_count; ++c) {
					write(port(child(n, c), cp::DeMuxOutTrigger), int64_t(c) == hit ? 1.0f : 0.0f);
				}
				break;
			}
			case SoundNodeType::LogicalExpression: {
				// SOURCE: notes R9-VS-nodes Rule 4 (only the inputs that changed this update take part; operator 2
				// folds their negations with And and operator 3 with Or; with no change the output does not fire).
				// INFERRED: a posted event changes when it fires, other inputs when their value changes; no change
				// reads 0 (no fire). Settle: a note on a float port's changed bit.
				const ca::LogicalOp op = ca::LogicalOp(n.option);
				if (op == ca::LogicalOp::Unknown) {
					break;
				}
				const bool negate = op == ca::LogicalOp::Nand || op == ca::LogicalOp::Nor;
				const bool conjunction = op == ca::LogicalOp::And || op == ca::LogicalOp::Nand;
				bool changed = false, out = false;
				for (uint16_t c = 0; c < n.children_count; ++c) {
					const ca::SoundPort &in = port(child(n, c), cp::LogicEntryTrigger);
					const bool posted =
							std::find(event_registers.begin(), event_registers.end(), in.reg) != event_registers.end();
					if (!in.connected() || (posted ? !rose(in) : read(in) == read_previous(in))) {
						continue;
					}
					const bool term = on(read(in)) != negate;
					out = !changed ? term : (conjunction ? out && term : out || term);
					changed = true;
				}
				write(port(n, cp::LogicTrigger), changed && out ? 1.0f : 0.0f);
				break;
			}
			case SoundNodeType::Condition:
				for (uint16_t c = 0; c < n.children_count; ++c) {
					const SoundNode &e = child(n, c);
					write(port(e, cp::CondTrue), condition(ca::ConditionOp(e.option), read(port(e, cp::CondX)), read(port(e, cp::CondY))) ? 1.0f : 0.0f);
				}
				break;
			case SoundNodeType::WaveSwitcher: {
				// SOURCE: notes R5-AU1 Rule 1 (the Index port picks the wave, truncated).
				// STAND-IN: floor, a past-end index gives the last wave where R5-AU1 gives DefaultIndex, and Advance (IsRandom
				// never repeats) is not in the notes. Settle: follow R5-AU1 and a note on Advance.
				const uint32_t count = n.waves_count;
				bool changed = false;
				if (count > 0) {
					const ca::SoundPort &index_port = port(n, cp::WsIndex);
					uint32_t idx = s.index;
					if (index_port.connected()) {
						const float v = std::floor(read(index_port));
						idx = v <= 0.0f ? 0u : (v >= float(count - 1) ? count - 1 : uint32_t(v));
					} else if (rose(port(n, cp::WsAdvance))) {
						if ((n.flags & ca::kFlagIsRandom) && count > 1) {
							idx = (idx + 1 + uint32_t(uniform01(seed, ni, s.draws++) * double(count - 1))) % count;
						} else {
							idx = (idx + 1) % count;
						}
					}
					changed = idx != s.index;
					s.index = idx;
					const uint16_t w = p.wave_refs[n.waves_begin + s.index];
					write(port(n, cp::WsWave), w == ca::kNoRegister ? 0.0f : float(w) + 1.0f);
				} else {
					write(port(n, cp::WsWave), 0.0f);
				}
				write(port(n, cp::WsIndexChanged), changed ? 1.0f : 0.0f);
				break;
			}
			case SoundNodeType::CameraShake:
				// SOURCE: notes R-C1 A (the node hands Pitch, Yaw and Roll to the camera, one entry per playing instance).
				// STAND-IN: several shake nodes of one instance add, where R-C1's entry keeps the last write. Settle: follow R-C1.
				haptics.shake_pitch += read(port(n, cp::ShakePitch));
				haptics.shake_roll += read(port(n, cp::ShakeRoll));
				haptics.shake_yaw += read(port(n, cp::ShakeYaw));
				break;
			case SoundNodeType::PadRumble:
				haptics.rumble_low += read(port(n, cp::RumbleLow));
				haptics.rumble_high += read(port(n, cp::RumbleHigh));
				break;
			case SoundNodeType::Sampler:
				sampler_events(ni, n, p_frame);
				break;
			case SoundNodeType::DivisibleLoopPlayer:
				loop_player_events(ni, n, p_frame);
				break;
			default:
				break;
		}
	}
	for (const AttributeDrive &d : drives) {
		plugins[d.plugin].attributes[d.attribute] = read(d.port);
	}
	std::copy(registers.begin(), registers.end(), previous.begin());
	evaluated = true;

	for (size_t o = 0; o < p.outputs.size(); ++o) {
		const ca::SoundOutput &out = p.outputs[o];
		outputs[o].distance_gain_db = distance_gain_db(out, geometry.distance);
		// INFERRED: OutputNodeData.Gain enters the level L, as notes R2-D5 4 sum Gain with the loudness terms
		// (R9-VS-hdr Rule 2: the HDR gain routine reads none). Settle: R9-VS-hdr's writer of L.
		outputs[o].curve_gain_db = outputs[o].distance_gain_db + out.gain_db;
		float cone = 0.0f;
		float inside = 1.0f;
		// SOURCE: notes R-D5 cone (full angles clamped to 0..360; OutsideGain x (1 - cone), linear between Inner and Outer).
		if (out.kind == ca::OutputKind::Cone) {
			const SoundNode &n = p.nodes[out.node];
			const float inner = std::clamp(read(port(n, cp::ConeInnerAngle)), 0.0f, 360.0f) * 0.5f;
			const float outer = std::clamp(read(port(n, cp::ConeOuterAngle)), 0.0f, 360.0f) * 0.5f;
			const float a = geometry.cone_angle_deg;
			if (inner < 180.0f || outer < 180.0f) {
				inside = a <= inner ? 1.0f : a >= outer || outer <= inner ? 0.0f : 1.0f - (a - inner) / (outer - inner);
			}
			if (a > inner) {
				cone = a >= outer || outer <= inner ? out.outside_gain_db : out.outside_gain_db * (a - inner) / (outer - inner);
			}
		}
		outputs[o].cone_db = cone;
		outputs[o].cone = inside;

		// SOURCE: notes R9-VS-hdr Rule 2 (no Headroom while the BypassHeadroom port value is non-zero).
		static_assert(cp::ConeBypassHeadroom == 0);
		outputs[o].bypass_headroom = out.node < p.nodes.size() && p.nodes[out.node].ports_count > 0 &&
				p.nodes[out.node].ports_begin < p.ports.size() && read(port(p.nodes[out.node], 0)) != 0.0f;
	}
}

void PatchInstance::State::advance(double p_seconds) {
	const ca::SoundProgram &p = *program;
	const float dt = float(p_seconds);
	if (!(dt > 0.0f)) {
		return;
	}
	update_seconds += p_seconds;
	for (uint32_t ni = 0; ni < p.nodes.size(); ++ni) {
		const SoundNode &n = p.nodes[ni];
		NodeState &s = nodes[ni];
		switch (n.type) {
			case SoundNodeType::Adsr: {
				const float a = read(port(n, cp::AdsrA)), d = read(port(n, cp::AdsrD)), sus = std::clamp(read(port(n, cp::AdsrS)), 0.0f, 1.0f);
				switch (AdsrPhase(s.mode)) {
					case AdsrPhase::Attack:
						s.value = a > 0.0f ? s.value + dt / a : 1.0f;
						if (s.value >= 1.0f) {
							s.value = 1.0f;
							s.mode = uint8_t(AdsrPhase::Decay);
						}
						break;
					case AdsrPhase::Decay:
						s.value = d > 0.0f ? s.value - (1.0f - sus) * dt / d : sus;
						if (s.value <= sus) {
							s.value = sus;
							s.mode = uint8_t(AdsrPhase::Sustain);
						}
						break;
					case AdsrPhase::Release:
						s.value -= s.release_rate * dt;
						if (!(s.value > 0.0f)) {
							s.value = 0.0f;
							s.mode = uint8_t(AdsrPhase::Idle);
							s.pulse = 1;
						}
						break;
					default:
						break;
				}
				break;
			}
			case SoundNodeType::Delta:
				for (uint16_t g = 0; g < n.children_count && !frame_updates; ++g) {
					const SoundNode &e = child(n, g);
					GroupState &gs = groups[child_index(n, g)];
					gs.previous = read(port(e, cp::DeltaGroupIn));
					gs.primed = true;
				}
				break;
			default:
				break;
		}
	}
}

}
