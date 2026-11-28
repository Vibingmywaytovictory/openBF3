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

void PatchInstance::State::evaluate_program(uint64_t p_frame) {
	const ca::SoundProgram &p = *program;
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
			case SoundNodeType::MixerReceive:
				for (uint16_t c = 0; c < n.children_count; ++c) {
					const SoundNode &e = child(n, c);
					write(port(e, cp::MixerEntryOut), mixer_values[e.aux]);
				}
				break;
			case SoundNodeType::Physics:
				// SOURCE: notes R5-AU1 data fields (PhysicsNodeData.Distance is the listener distance, R2-D5).
				// INFERRED: Azimuth and Elevation in radians, Velocity the emitter speed, RelativeVelocity the closing
				// speed along the line. Settle: a note on the Physics node's other outputs.
				write(port(n, cp::PhysDistance), geometry.distance);
				write(port(n, cp::PhysAzimuth), geometry.azimuth);
				write(port(n, cp::PhysElevation), geometry.elevation);
				write(port(n, cp::PhysVelocity), geometry.velocity);
				write(port(n, cp::PhysRelativeVelocity), geometry.relative_velocity);
				break;
			case SoundNodeType::Delta:
				// SOURCE: notes R5-VS1 Rule 10 (each DeltaGroup with both ports gives In minus the previous update's, 0 first).
				for (uint16_t g = 0; g < n.children_count; ++g) {
					const SoundNode &e = child(n, g);
					if (!port(e, cp::DeltaGroupIn).connected() || !port(e, cp::DeltaGroupDelta).connected()) {
						continue;
					}
					const GroupState &gs = groups[child_index(n, g)];
					write(port(e, cp::DeltaGroupDelta),
							gs.primed ? read(port(e, cp::DeltaGroupIn)) - gs.previous : 0.0f);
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
				// STAND-IN: a sine between Min and Max scaled by Amplitude at Hz; the Lfo law is not in the notes (R5-VS1).
				// Settle: a note on the Lfo node.
				const float mn = flt(n, cp::LfoMin), mx = flt(n, cp::LfoMax);
				const double mid = 0.5 * (double(mn) + mx), half = 0.5 * (double(mx) - mn);
				const double amp = read(port(n, cp::LfoAmplitude));
				write(port(n, cp::LfoOut), finite_or_zero(mid + amp * half * std::sin(2.0 * double(kPi) * s.phase)));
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
				write(port(n, cp::PflOut), s.value);
				break;
			}
			case SoundNodeType::Timer: {
				// STAND-IN: Start restarts, Stop halts, Tick when the time reaches Period (once for SingleShot); the Timer
				// law is not in the notes (R5-VS1). Settle: a note on the Timer node.
				float tick = s.pulse ? 1.0f : 0.0f;
				s.pulse = 0;
				if (rose(port(n, cp::TimerStart))) {
					s.mode = 1;
					s.value = 0.0f;
				}
				if (on(read(port(n, cp::TimerStop)))) {
					s.mode = 0;
				}
				const float period = read(port(n, cp::TimerPeriod));
				write(port(n, cp::TimerTick), tick);
				write(port(n, cp::TimerProgress), period > 0.0f ? std::clamp(s.value / period, 0.0f, 1.0f) : 0.0f);
				break;
			}
			case SoundNodeType::EventGate: {
				// INFERRED: an In edge passes while Enable is on and CoolDownTime has run out; the law is not in the notes.
				// Settle: a note on the EventGate node.
				bool out = false;
				if (rose(port(n, cp::GateIn)) && on(read(port(n, cp::GateEnable))) && s.value <= 0.0f) {
					out = true;
					s.value = std::max(0.0f, read(port(n, cp::GateCoolDown)));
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
				// STAND-IN: linear outputs 1 - c and c, where notes R-D2 give cos and sin of round(90 c) degrees.
				// Settle: build R-D2's Crossfader2 table.
				const float c = std::clamp(read(port(n, cp::Cf2Ctrl)), 0.0f, 1.0f);
				write(port(n, cp::Cf2Out1), 1.0f - c);
				write(port(n, cp::Cf2Out2), c);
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
				// STAND-IN: the entry whose CaseValue matches Value, else Default, else 0; the law is not in the notes.
				// Settle: a note on the ValueSelector node.
				const float value = read(port(n, cp::VsValue));
				float out = 0.0f;
				bool found = false;
				for (int pass = 0; pass < 2 && !found; ++pass) {
					const float v = pass == 0 ? value : flt(n, cp::VsDefault);
					for (uint16_t c = 0; c < n.children_count; ++c) {
						const SoundNode &e = child(n, c);
						if (std::fabs(flt(e, cp::CaseValue) - v) <= kCaseTolerance) {
							out = read(port(e, cp::VsEntryInput));
							found = true;
							break;
						}
					}
				}
				write(port(n, cp::VsOut), out);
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
				// INFERRED: the inputs read as levels; notes R5-AU1 1 give only Or, as firing when a changed input is 1.
				// Settle: a note on And, Nand and Nor.
				const ca::LogicalOp op = ca::LogicalOp(n.option);
				bool all = n.children_count > 0, any = false;
				for (uint16_t c = 0; c < n.children_count; ++c) {
					const bool v = on(read(port(child(n, c), cp::LogicEntryTrigger)));
					all = all && v;
					any = any || v;
				}
				bool out = false;
				switch (op) {
					case ca::LogicalOp::And:
						out = all;
						break;
					case ca::LogicalOp::Or:
						out = any;
						break;
					case ca::LogicalOp::Nand:
						out = !all;
						break;
					case ca::LogicalOp::Nor:
						out = !any;
						break;
					case ca::LogicalOp::Unknown:
						break;
				}
				write(port(n, cp::LogicTrigger), out ? 1.0f : 0.0f);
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
		const float metres = geometry.distance;
		float d = metres;
		// STAND-IN: the curve is read at max(d, MinDistance), where notes R2-D5 2 read it at max(0, d - MinDistance) and
		// ignore a curve of fewer than 2 points. Settle: follow R2-D5.
		if (metres < out.min_distance) {
			d = metres + (out.min_distance - metres) * tuning.min_distance_clamp;
		}
		outputs[o].curve_gain_db = out.attenuation.evaluate(d * tuning.curve_x_metres) + out.gain_db;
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
			case SoundNodeType::Lfo: {
				const double hz = read(port(n, cp::LfoHz));
				if (std::isfinite(hz)) {
					s.phase += hz * p_seconds;
					s.phase -= std::floor(s.phase);
				}
				break;
			}
			case SoundNodeType::Delta:
				for (uint16_t g = 0; g < n.children_count; ++g) {
					const SoundNode &e = child(n, g);
					GroupState &gs = groups[child_index(n, g)];
					gs.previous = read(port(e, cp::DeltaGroupIn));
					gs.primed = true;
				}
				break;
			case SoundNodeType::ParameterFilterLinear: {
				// SOURCE: notes R5-VS1 Rule 10 and R5-AU1 Rule 1 (Out moves toward In by at most AttackSpeed or
				// ReleaseSpeed x dt per update).
				const float in = read(port(n, cp::PflIn));
				if (in > s.value) {
					const float up = std::max(0.0f, read(port(n, cp::PflAttack)));
					s.value = std::min(in, s.value + up * dt);
				} else if (in < s.value) {
					const float down = std::max(0.0f, read(port(n, cp::PflRelease)));
					s.value = std::max(in, s.value - down * dt);
				}
				break;
			}
			case SoundNodeType::Timer:
				if (s.mode) {
					const float period = read(port(n, cp::TimerPeriod));
					const bool single = ca::TimerMode(n.option) == ca::TimerMode::SingleShot;
					s.value += dt;
					if ((period > 0.0f || single) && s.value >= period) {
						s.pulse = 1;
						if (single) {
							s.mode = 0;
							s.value = period;
						} else {
							s.value = std::fmod(s.value, period);
						}
					}
				}
				break;
			case SoundNodeType::EventGate:
				if (s.value > 0.0f) {
					s.value = std::max(0.0f, s.value - dt);
				}
				break;
			default:
				break;
		}
	}
}

}
