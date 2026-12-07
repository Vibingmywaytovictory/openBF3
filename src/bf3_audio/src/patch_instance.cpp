#include "bf3/audio/patch_instance.h"

#include "bf3/audio/hdr_window.h"
#include "bf3/audio/mixer_core.h"

#include "bf3/core/audio/sound_wave.h"
#include "bf3/core/util/finite.h"
#include "patch_state.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace bf3::audio {

using namespace detail;
using ca::SoundNode;
using ca::SoundNodeType;
using core::Result;

namespace {

constexpr float kPi = 3.14159265358979323846f;
// SOURCE: notes R-D3 1 (the measured VU level is floored at -640 dB).
constexpr float kVuFloorDb = -640.0f;
// SOURCE: notes R-D5 (the low-pass caps at 24000 Hz, full damping reaches 500 Hz, distance damping between 5 and 200
// m).
constexpr float kDampingMaxHz = 24000.0f;
constexpr float kDampingMinHz = 500.0f;
constexpr float kDampingNearM = 5.0f;
constexpr float kDampingFarM = 200.0f;

float dot(const Vec3 &a, const Vec3 &b) {
	return a.x * b.x + a.y * b.y + a.z * b.z;
}
Vec3 sub(const Vec3 &a, const Vec3 &b) {
	return { a.x - b.x, a.y - b.y, a.z - b.z };
}
Vec3 cross(const Vec3 &a, const Vec3 &b) {
	return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
float length(const Vec3 &a) {
	return std::sqrt(dot(a, a));
}
using bf3::core::finite;

bool one_plugin_node(SoundNodeType t) {
	return t == SoundNodeType::Gain || t == SoundNodeType::HighPassIir2 || t == SoundNodeType::LowPassIir2 ||
			t == SoundNodeType::BandPassIir2 || t == SoundNodeType::PeakingIir2 || t == SoundNodeType::HighShelfIir2 ||
			t == SoundNodeType::Delay;
}

constexpr uint32_t kMaxDelaySeconds = 4;

std::vector<uint64_t> voice_output_masks(const ca::SoundProgram &p_p);

}

PatchInstance::~PatchInstance() = default;

Result<std::unique_ptr<PatchInstance>> PatchInstance::create(std::shared_ptr<const ca::SoundProgram> p_program, std::shared_ptr<const ca::WaveBank> p_bank,
		const AudioTuning &p_tuning, uint64_t p_seed, uint32_t p_mix_rate) {
	if (!p_program) {
		return core::make_error("PatchInstance: no program");
	}
	if (p_mix_rate < 8000 || p_mix_rate > 192000) {
		return core::make_error("PatchInstance: mix rate " + std::to_string(p_mix_rate));
	}
	BF3_TRY(ca::validate_sound_program(*p_program));
	const ca::SoundProgram &p = *p_program;
	std::unique_ptr<PatchInstance> self(new PatchInstance());
	self->state_ = std::make_unique<State>();
	State &st = *self->state_;
	st.program = p_program;
	st.bank = std::move(p_bank);
	st.tuning = p_tuning;
	st.seed = p_seed;
	st.mix_rate = p_mix_rate;

	st.registers.assign(p.registers, 0.0f);
	st.previous.assign(p.registers, 0.0f);
	for (const ca::SoundInput &in : p.inputs) {
		if (in.event) {
			st.event_registers.push_back(in.reg);
		} else {
			st.registers[in.reg] = in.default_value;
		}
	}
	if (p.stop_event != 0) {
		for (const ca::SoundInput &in : p.inputs) {
			if (in.event && in.name_hash == p.stop_event) {
				st.stop_register = in.reg;
			}
		}
	}

	st.wave_ids.assign(p.waves.size(), ca::kNoWave);
	st.wave_variations.assign(p.waves.size(), { 0u, 0u });
	if (st.bank) {
		for (size_t w = 0; w < p.waves.size(); ++w) {
			const std::optional<ca::WaveId> id = st.bank->find(p.waves[w].partition);
			if (!id || !st.bank->resident(*id)) {
				continue;
			}
			// STAND-IN: localised waves always play their English variations. Settle: the game's language setting.
			const std::optional<std::pair<uint32_t, uint32_t>> range = ca::playable_variations(st.bank->waves()[*id], "English");
			if (!range || range->second == 0) {
				continue;
			}
			st.wave_ids[w] = *id;
			st.wave_variations[w] = *range;
		}
	}
	st.mixer_values.assign(p.mixer_inputs.size(), 0.0f);
	st.groups.assign(p.child_nodes.size(), GroupState{});

	st.plugins.assign(p.plugins.size(), PluginState{});
	// STAND-IN: the attribute values set below (gain 1, low-pass and shelf 24000 Hz, band and peak 1000 Hz, Q 0.7071)
	// hold until a port drives them; no note gives the plugins' defaults. Settle: a note on the plugin defaults.
	for (size_t g = 0; g < p.plugins.size(); ++g) {
		PluginState &ps = st.plugins[g];
		const uint32_t id = p.plugins[g].id;
		if (id == ca::fourcc("Gai0")) {
			ps.role = PluginRole::Gain;
			ps.attributes[0] = 1.0f;
		} else if (id == ca::fourcc("HI20")) {
			ps.role = PluginRole::HighPass;
		} else if (id == ca::fourcc("LI20")) {
			ps.role = PluginRole::LowPass;
			ps.attributes[0] = 24000.0f;
		} else if (id == ca::fourcc("BI20")) {
			ps.role = PluginRole::BandPass;
			ps.attributes[0] = 1000.0f;
		} else if (id == ca::fourcc("PI20")) {
			ps.role = PluginRole::Peaking;
			ps.attributes[0] = 1000.0f;
			ps.attributes[1] = 1.0f;
			ps.attributes[2] = 0.70710678f;
		} else if (id == ca::fourcc("HS20")) {
			ps.role = PluginRole::HighShelf;
			ps.attributes[0] = 24000.0f;
			ps.attributes[1] = 1.0f;
		} else if (id == ca::fourcc("Del0")) {
			ps.role = PluginRole::Delay;
		} else if (id == ca::fourcc("LPB0")) {
			ps.role = PluginRole::Damping;
		} else if (id == ca::fourcc("Pn21")) {
			ps.role = PluginRole::Pan;
		} else if ((id == ca::fourcc("Sen0") || id == ca::fourcc("Rou0")) && p.plugins[g].connection != ca::kNoRegister) {
			ps.role = PluginRole::Send;
			ps.index = p.plugins[g].connection;
			const ca::SoundConnection &c = p.connections[ps.index];
			ps.reverb_send = c.to_bus && c.bus == ca::MasterBus::Reverb;
		}
	}
	st.outputs.assign(p.outputs.size(), OutputState{});
	for (size_t o = 0; o < p.outputs.size(); ++o) {
		const ca::SoundOutput &out = p.outputs[o];
		if (const uint32_t g = st.global_plugin(out.main_send_plugin); g != UINT32_MAX && st.plugins[g].role == PluginRole::Send) {
			st.plugins[g].output = uint32_t(o);
			st.outputs[o].voice = out.main_send_plugin.voice;
		}
		if (const uint32_t g = st.global_plugin(out.reverb_send_plugin); g != UINT32_MAX && st.plugins[g].role == PluginRole::Send) {
			st.plugins[g].reverb_send = true;
			st.plugins[g].output = uint32_t(o);
		}
		if (const uint32_t g = st.global_plugin(out.pan); g != UINT32_MAX) {
			st.plugins[g].output = uint32_t(o);
		}
		if (const uint32_t g = st.global_plugin(out.low_pass); g != UINT32_MAX) {
			st.plugins[g].output = uint32_t(o);
		}
		if (const uint32_t g = st.global_plugin(out.vu); g != UINT32_MAX && st.plugins[g].role == PluginRole::Pass) {
			st.plugins[g].role = PluginRole::Vu;
			st.plugins[g].output = uint32_t(o);
		}
	}

	st.nodes.assign(p.nodes.size(), NodeState{});
	size_t slot_count = 0;
	size_t delay_floats = 0;
	for (const SoundNode &n : p.nodes) {
		if (n.type == SoundNodeType::Sampler) {
			slot_count += n.plugins_count / cp::kSamplerSlotPlugins;
		} else if (n.type == SoundNodeType::DivisibleLoopPlayer) {
			slot_count += n.plugins_count / cp::kLoopSlotPlugins;
		}
	}
	st.slots.assign(slot_count, SlotState{});
	slot_count = 0;
	const auto bind_slot = [&st](uint32_t p_slot, uint32_t p_sampler, ca::SoundPluginRef p_player,
								   ca::SoundPluginRef p_gain) {
		SlotState &slot = st.slots[p_slot];
		slot.voice = p_player.valid() ? p_player.voice : 0xffff;
		if (const uint32_t g = st.global_plugin(p_player); g != UINT32_MAX) {
			st.plugins[g].role = PluginRole::Slot;
			st.plugins[g].index = p_slot;
			st.plugins[g].output = p_sampler;
		}
		if (const uint32_t g = st.global_plugin(p_gain); g != UINT32_MAX) {
			st.plugins[g].role = PluginRole::SlotGain;
			st.plugins[g].index = p_slot;
			st.plugins[g].output = p_sampler;
			slot.gain_plugin = g;
		}
	};
	for (uint32_t ni = 0; ni < p.nodes.size(); ++ni) {
		const SoundNode &n = p.nodes[ni];
		NodeState &s = st.nodes[ni];
		switch (n.type) {
			case SoundNodeType::NumberGenerator:
				// STAND-IN: Y reads Min before the first Trigger. Settle: a note on the NumberGenerator's first output.
				s.value = st.flt(n, cp::NumMin);
				break;
			case SoundNodeType::Lfo:
				// SOURCE: notes R9-VS-nodes Rule 1 (the history starts at uniform(-1, 1) with StartAtRandomValue, else
				// 0).
				if (n.flags & ca::kFlagStartAtRandomValue) {
					s.history.fill(float(2.0 * uniform01(p_seed, ni, s.draws++) - 1.0));
				}
				break;
			case SoundNodeType::EventGate:
				// SOURCE: notes R9-VS-nodes Rule 3 (the cool-down clock starts at -1).
				s.value = -1.0f;
				break;
			case SoundNodeType::WaveSwitcher:
				if (n.waves_count > 0) {
					if (n.flags & ca::kFlagRandomStartIndex) {
						s.index = std::min<uint32_t>(n.waves_count - 1, uint32_t(uniform01(p_seed, ni, s.draws++) * n.waves_count));
					} else {
						const float d = std::floor(st.flt(n, cp::WsDefaultIndex));
						s.index = d <= 0.0f ? 0u : std::min<uint32_t>(n.waves_count - 1, uint32_t(d));
					}
				}
				break;
			case SoundNodeType::Sampler: {
				s.index = uint32_t(st.samplers.size());
				SamplerState sm;
				sm.node = ni;
				sm.slots_begin = uint32_t(slot_count);
				sm.slots_count = n.plugins_count / cp::kSamplerSlotPlugins;
				sm.loop = ca::SamplerLoop(n.option);
				sm.shuffle = (n.flags & ca::kFlagShuffleSegments) != 0;
				sm.step_connected = st.port(n, cp::SmpStep).connected();
				sm.last_slot = uint8_t(std::max<uint32_t>(sm.slots_count, 1) - 1);
				for (uint32_t k = 0; k < sm.slots_count; ++k) {
					const uint32_t refs = n.plugins_begin + k * cp::kSamplerSlotPlugins;
					bind_slot(uint32_t(slot_count + k), s.index, p.plugin_refs[refs + cp::SlotSndPlayer],
							p.plugin_refs[refs + cp::SlotGain]);
				}
				slot_count += sm.slots_count;
				st.samplers.push_back(sm);
				break;
			}
			case SoundNodeType::DivisibleLoopPlayer: {
				s.index = uint32_t(st.loops.size());
				LoopPlayerState lp;
				lp.node = ni;
				lp.samplers_begin = uint32_t(st.samplers.size());
				lp.samplers_count = n.plugins_count / cp::kLoopSlotPlugins;
				for (uint32_t k = 0; k < lp.samplers_count; ++k) {
					SamplerState sm;
					sm.node = ni;
					sm.slots_begin = uint32_t(slot_count + k);
					sm.slots_count = 1;
					sm.loop = ca::SamplerLoop::None;
					sm.trace_slot = uint8_t(k);
					const uint32_t refs = n.plugins_begin + k * cp::kLoopSlotPlugins;
					bind_slot(uint32_t(slot_count + k), uint32_t(st.samplers.size()),
							p.plugin_refs[refs + cp::LoopSndPlayer], p.plugin_refs[refs + cp::LoopGain]);
					st.samplers.push_back(sm);
				}
				slot_count += lp.samplers_count;
				st.loops.push_back(lp);
				break;
			}
			default:
				break;
		}
		if (one_plugin_node(n.type) && n.plugins_count == 1) {
			const uint32_t g = st.global_plugin(p.plugin_refs[n.plugins_begin]);
			if (g != UINT32_MAX) {
				for (uint8_t a = 0; a < cp::kMaxPluginAttributes; ++a) {
					const uint8_t port = cp::attribute_port(n.type, a);
					if (port != cp::kNoPort) {
						st.drives.push_back(AttributeDrive{ g, a, st.port(n, port) });
					}
				}
				if (n.type == SoundNodeType::Delay && st.plugins[g].role == PluginRole::Delay && st.plugins[g].delay_frames == 0) {
					const float max_s = std::clamp(st.flt(n, cp::DelayMax), 0.0f, float(kMaxDelaySeconds));
					st.plugins[g].delay_frames = uint32_t(max_s * float(p_mix_rate)) + 1;
					st.plugins[g].delay_begin = uint32_t(delay_floats);
					delay_floats += size_t(st.plugins[g].delay_frames) * 2;
				}
			}
		}
	}
	for (const ca::SoundPluginLink &l : p.links) {
		const uint32_t g = st.global_plugin(l.plugin);
		if (g != UINT32_MAX && l.attribute < cp::kMaxPluginAttributes) {
			st.drives.push_back(AttributeDrive{ g, l.attribute, l.port });
		}
	}
	st.delay_pool.assign(delay_floats, 0.0f);
	st.voice_buffers.assign(p.voices.size() * 2 * kMaxSubBlock, 0.0f);
	st.voice_tapped.assign(p.voices.size(), 0);
	st.voice_live.assign(p.voices.size(), 0);
	st.voice_cut.assign(p.voices.size(), 0.0f);
	st.voice_pan_step.assign(p.voices.size(), 0.0f);
	if (p.outputs.size() <= 64) {
		const std::vector<uint64_t> masks = voice_output_masks(p);
		for (SlotState &sl : st.slots) {
			if (sl.voice < masks.size()) {
				sl.outputs_mask = masks[sl.voice];
			}
		}
	}
	self->slot_views_.resize(st.slots.size());
	return self;
}

void PatchInstance::set_parameter(uint32_t p_name_hash, float p_value) {
	State &st = *state_;
	for (const ca::SoundInput &in : st.program->inputs) {
		if (in.name_hash == p_name_hash && !in.event) {
			st.registers[in.reg] = std::isfinite(p_value) ? p_value : 0.0f;
			return;
		}
	}
	++st.stats.unknown_inputs;
}

void PatchInstance::post_event(uint32_t p_name_hash, uint32_t p_frame_in_block) {
	State &st = *state_;
	for (const ca::SoundInput &in : st.program->inputs) {
		if (in.name_hash == p_name_hash && in.event) {
			const PendingEvent e{ in.reg, std::min(p_frame_in_block, kMaxSubBlock - 1), false };
			if (st.event_count < kMaxEventsPerBlock) {
				st.events[st.event_count++] = e;
			} else {
				++st.stats.deferred_events;
				if (st.deferred_count < kMaxEventsPerBlock) {
					st.deferred[st.deferred_count++] = PendingEvent{ e.reg, 0, false };
				}
			}
			return;
		}
	}
	++st.stats.unknown_inputs;
}

// SOURCE: notes R2-D1 (the audio update runs once per rendered client frame with that frame's dt).
void PatchInstance::audio_update(float p_seconds, uint32_t p_frame_in_block) {
	State &st = *state_;
	st.frame_updates = true;
	const float dt = std::isfinite(p_seconds) ? std::max(0.0f, p_seconds) : 0.0f;
	if (st.update_count < st.updates.size()) {
		st.updates[st.update_count++] = { std::min(p_frame_in_block, kMaxSubBlock - 1), dt };
	} else {
		st.updates[st.update_count - 1].second += dt;
	}
}

// STAND-IN: a parked instance's queued events keep only the last per input, all at the resume's first frame; BF3
// pauses and resumes a sound (notes R4-D3) with no such rule given. Settle: a note on events posted to a paused sound.
uint32_t PatchInstance::coalesce_events() {
	State &st = *state_;
	std::array<PendingEvent, kMaxEventsPerBlock> kept{};
	uint32_t n = 0;
	const auto keep_last = [&](const PendingEvent &p_event) {
		if (n == kMaxEventsPerBlock) {
			return;
		}
		for (uint32_t i = 0; i < n; ++i) {
			if (kept[i].reg == p_event.reg) {
				return;
			}
		}
		kept[n++] = PendingEvent{ p_event.reg, 0, false };
	};
	const uint32_t queued = st.event_count + st.deferred_count;
	for (uint32_t i = st.deferred_count; i-- > 0;) {
		keep_last(st.deferred[i]);
	}
	for (uint32_t i = st.event_count; i-- > 0;) {
		keep_last(st.events[i]);
	}
	std::reverse(kept.begin(), kept.begin() + n);
	st.events = kept;
	st.event_count = n;
	st.deferred_count = 0;
	return queued - n;
}

void PatchInstance::set_mixer_value(uint32_t p_name_hash, float p_value) {
	State &st = *state_;
	for (size_t i = 0; i < st.program->mixer_inputs.size(); ++i) {
		if (st.program->mixer_inputs[i].name_hash == p_name_hash) {
			st.mixer_values[i] = std::isfinite(p_value) ? p_value : 0.0f;
		}
	}
}

void PatchInstance::set_geometry(const EmitterState &p_emitter, const ListenerState &p_listener) {
	State &st = *state_;
	if (!finite(p_emitter.position) || !finite(p_listener.position) || !finite(p_emitter.velocity) || !finite(p_listener.velocity)) {
		return;
	}
	st.emitter_position = p_emitter.position;
	st.obstruction_scale =
			std::isfinite(p_emitter.obstruction_scale) ? std::clamp(p_emitter.obstruction_scale, 0.0f, 1.0f) : 1.0f;
	Geometry &g = st.geometry;
	const Vec3 d = sub(p_emitter.position, p_listener.position);
	g.distance = length(d);
	// SOURCE: notes R3-D5 A2 (azimuth from the source's side and forward components in the listener frame).
	// INFERRED: positive azimuth is on the right (forward x up), as R3-D5 infers. Settle: a stereo capture of retail.
	const Vec3 right = cross(p_listener.forward, p_listener.up);
	if (g.distance > 1e-6f) {
		const Vec3 n{ d.x / g.distance, d.y / g.distance, d.z / g.distance };
		g.azimuth = std::atan2(dot(n, right), dot(n, p_listener.forward));
		g.elevation = std::asin(std::clamp(dot(n, p_listener.up) / std::max(1e-6f, length(p_listener.up)), -1.0f, 1.0f));
		g.relative_velocity = dot(sub(p_emitter.velocity, p_listener.velocity), n);
		const float fl = length(p_emitter.forward);
		// SOURCE: notes R-D5 cone (the angle between the emitter's forward and the direction to the listener).
		if (fl > 1e-6f) {
			const float c = std::clamp(-dot(n, p_emitter.forward) / fl, -1.0f, 1.0f);
			g.cone_angle_deg = std::acos(c) * 180.0f / kPi;
		} else {
			g.cone_angle_deg = 0.0f;
		}
	} else {
		g.azimuth = g.elevation = g.relative_velocity = g.cone_angle_deg = 0.0f;
	}
	g.velocity = length(p_emitter.velocity);
	g.relative_speed = length(sub(p_emitter.velocity, p_listener.velocity));
	const float forward_length = length(p_emitter.forward);
	if (forward_length > 1e-6f && finite(p_emitter.forward)) {
		const Vec3 f{ p_emitter.forward.x / forward_length, p_emitter.forward.y / forward_length,
			p_emitter.forward.z / forward_length };
		g.relative_yaw_deg = std::atan2(dot(f, right), dot(f, p_listener.forward)) * 180.0f / kPi;
		g.relative_pitch_deg =
				std::asin(std::clamp(dot(f, p_listener.up) / std::max(1e-6f, length(p_listener.up)), -1.0f, 1.0f)) *
				180.0f / kPi;
	} else {
		g.relative_yaw_deg = g.relative_pitch_deg = 0.0f;
	}
}

namespace {

void sort_events(std::array<PendingEvent, kMaxEventsPerBlock> &r_events, uint32_t p_count) {
	for (uint32_t i = 1; i < p_count; ++i) {
		const PendingEvent e = r_events[i];
		uint32_t j = i;
		while (j > 0 && r_events[j - 1].frame > e.frame) {
			r_events[j] = r_events[j - 1];
			--j;
		}
		r_events[j] = e;
	}
}

void add_scaled(float *r_dst, const float *p_src, uint32_t p_frames, float p_from, float p_to) {
	if (p_from == p_to) {
		for (uint32_t i = 0; i < p_frames; ++i) {
			r_dst[i] += p_src[i] * p_to;
		}
		return;
	}
	const float step = (p_to - p_from) / float(p_frames);
	float g = p_from;
	for (uint32_t i = 0; i < p_frames; ++i) {
		g += step;
		r_dst[i] += p_src[i] * g;
	}
}

}

void PatchInstance::render(uint64_t p_frame, uint32_t p_offset, uint32_t p_frames, BusBuffers &r_buses) {
	State &st = *state_;
	const ca::SoundProgram &p = *st.program;
	const float rate = float(st.mix_rate);
	const bool tapping = st.tap_count > 0;

	const auto touch = [&](uint16_t p_v) {
		if (!st.voice_live[p_v]) {
			std::fill_n(st.voice(p_v, 0) + p_offset, p_frames, 0.0f);
			std::fill_n(st.voice(p_v, 1) + p_offset, p_frames, 0.0f);
			st.voice_live[p_v] = 1;
		}
	};
	std::fill(st.voice_live.begin(), st.voice_live.end(), uint8_t(0));
	if (tapping) {
		for (size_t v = 0; v < p.voices.size(); ++v) {
			touch(uint16_t(v));
		}
	}
	for (uint32_t t = 0; t < st.tap_count; ++t) {
		std::fill_n(st.tap_buffers[t].data(), p_frames, 0.0f);
	}
	st.edge[0] = st.edge[1] = 0.0f;
	if (p_offset == 0) {
		st.head[0] = st.head[1] = 0.0f;
	}
	const float window_db = p.loudness_db - st.tuning.window_top_db - st.tuning.window_headroom_db + st.tuning.master_gain_db;

	const float pan_scale = db_to_gain(st.tuning.pan_law_db) / 0.70710678f;
	for (uint16_t v : p.voice_order) {
		const ca::SoundVoice &voice = p.voices[v];
		float *ch[2] = { st.voice(v, 0) + p_offset, st.voice(v, 1) + p_offset };
		bool tapped = false;
		const auto tap_now = [&] {
			if (tapping && st.voice_tapped[v] && !tapped) {
				for (uint32_t t = 0; t < st.tap_count; ++t) {
					if ((st.voice_tapped[v] >> t) & 1u) {
						float *dst = st.tap_buffers[t].data();
						for (uint32_t i = 0; i < p_frames; ++i) {
							dst[i] += 0.5f * (ch[0][i] + ch[1][i]);
						}
					}
				}
			}
			tapped = true;
		};
		bool quiet = false, quiet_known = false;
		for (uint16_t k = 0; k < voice.plugins_count; ++k) {
			const uint32_t g = voice.plugins_begin + k;
			PluginState &ps = st.plugins[g];
			if (ps.role == PluginRole::Slot) {
				quiet = quiet_known = false;
			} else if (!quiet_known) {
				quiet = !tapping && st.voice_quiet(voice, k, ch[0], ch[1], st.voice_live[v] ? p_frames : 0u);
				quiet_known = true;
			}
			if (quiet) {
				st.quiet_plugin(ps, rate, window_db);
				continue;
			}
			if (ps.role != PluginRole::Slot) {
				touch(v);
			} else if (const SlotState &sl = st.slots[ps.index];
					sl.play.active || sl.pending.armed || sl.outgoing.active) {
				touch(v);
			}
			switch (ps.role) {
				case PluginRole::Slot:
					st.render_slot(st.samplers[ps.output], ps.index - st.samplers[ps.output].slots_begin, ch[0], ch[1], p_frame, p_frames);
					break;
				case PluginRole::SlotGain:
				case PluginRole::Gain: {
					float target = ps.role == PluginRole::SlotGain ? st.samplers[ps.output].amplitude : ps.attribute(0);
					target = std::isfinite(target) ? std::clamp(target, 0.0f, 16.0f) : 0.0f;
					if (!ps.gain_started) {
						ps.gain_prev = target;
						ps.gain_started = true;
					}
					apply_gain_ramp(ch[0], p_frames, ps.gain_prev, target);
					apply_gain_ramp(ch[1], p_frames, ps.gain_prev, target);
					ps.gain_prev = target;
					st.voice_cut[v] *= target;
					st.voice_pan_step[v] *= target;
					break;
				}
				case PluginRole::HighPass:
				case PluginRole::LowPass: {
					const BiquadCoefficients c = BiquadCoefficients::design(ps.role == PluginRole::HighPass ? BiquadShape::HighPass : BiquadShape::LowPass, rate,
							ps.attribute(0), st.tuning.iir2_q, 0.0f);
					process_biquad_pair(ps.biquad, ch[0], ch[1], p_frames, c);
					break;
				}
				case PluginRole::BandPass: {
					// INFERRED: attribute 0 is the centre in Hz and attribute 1 the bandwidth in Hz. Settle: a note on the band-pass plugin.
					const float f = ps.attribute(0), bw = ps.attribute(1);
					const float q = bw > 0.0f ? f / bw : 0.70710678f;
					const BiquadCoefficients c = BiquadCoefficients::design(BiquadShape::BandPass, rate, f, q, 0.0f);
					process_biquad_pair(ps.biquad, ch[0], ch[1], p_frames, c);
					break;
				}
				case PluginRole::Peaking: {
					// INFERRED: attribute 0 is the centre in Hz, 1 a linear gain and 2 the Q. Settle: a note on the peaking plugin.
					const BiquadCoefficients c =
							BiquadCoefficients::design(BiquadShape::Peaking, rate, ps.attribute(0), ps.attribute(2), gain_to_db(std::max(0.0f, ps.attribute(1))));
					process_biquad_pair(ps.biquad, ch[0], ch[1], p_frames, c);
					break;
				}
				case PluginRole::HighShelf: {
					// INFERRED: the HighShelfIir2 node's plugin is a high shelf at attribute 0 Hz with attribute 1 as a linear
					// gain. Settle: a note on the shelf plugin.
					const BiquadCoefficients c = BiquadCoefficients::design(BiquadShape::HighShelf, rate,
							ps.attribute(0), st.tuning.iir2_q, gain_to_db(std::max(0.0f, ps.attribute(1))));
					process_biquad_pair(ps.biquad, ch[0], ch[1], p_frames, c);
					break;
				}
				case PluginRole::Delay: {
					if (ps.delay_frames < 2) {
						break;
					}
					float *line = st.delay_pool.data() + ps.delay_begin;
					const uint32_t len = ps.delay_frames;
					// INFERRED: attribute 0 is the delay in seconds and attribute 1 the feedback (held under 0.95).
					// Settle: a note on the Delay plugin.
					const float t = std::isfinite(ps.attribute(0)) ? ps.attribute(0) : 0.0f;
					const uint32_t d = std::clamp<uint32_t>(uint32_t(std::max(0.0f, t) * rate), 1u, len - 1);
					const float fb = std::isfinite(ps.attribute(1)) ? std::clamp(ps.attribute(1), 0.0f, 0.95f) : 0.0f;
					for (uint32_t i = 0; i < p_frames; ++i) {
						const uint32_t r = (ps.delay_write + len - d) % len;
						for (int c = 0; c < 2; ++c) {
							const float out = line[size_t(r) * 2 + c];
							line[size_t(ps.delay_write) * 2 + c] = ch[c][i] + fb * out;
							ch[c][i] = out;
						}
						ps.delay_write = (ps.delay_write + 1) % len;
					}
					break;
				}
				// INFERRED: LPB0 is a one-pole low-pass, transparent at the 24000 Hz cap.
				// Settle: the LPB0 plugin's filter order and slope.
				case PluginRole::Damping: {
					const float cut = ps.output != UINT32_MAX ? st.damping_cutoff(ps.output) : kDampingMaxHz;
					for (int c = 0; c < 2; ++c) {
						if (cut < kDampingMaxHz) {
							ps.damping[c].set_cutoff(rate, cut);
							ps.damping[c].process(ch[c], p_frames);
						} else if (p_frames > 0) {
							ps.damping[c].y = ch[c][p_frames - 1];
						}
					}
					break;
				}
				// SOURCE: notes R-D3 1 (the output's VU meter reports the peak level its HDR measure reads).
				// INFERRED: the meter holds the peak of one mixer block at its place in the voice chain. Settle: a note
				// on the VU plugin's peak window.
				case PluginRole::Vu: {
					OutputState &o = st.outputs[ps.output];
					for (uint32_t i = 0; i < p_frames; ++i) {
						o.vu_block = std::max(o.vu_block, std::max(std::fabs(ch[0][i]), std::fabs(ch[1][i])));
					}
					o.vu_block_seen = true;
					break;
				}
				case PluginRole::Pan: {
					const ca::SoundOutput *out = ps.output != UINT32_MAX ? &p.outputs[ps.output] : nullptr;
					const StereoGains pan = pan2d_stereo(out != nullptr && out->kind == ca::OutputKind::Flat
									? flat_pan_input(out->angle)
									: positional_pan_input(st.geometry.distance, st.geometry.azimuth));
					const float gl = pan.left * pan_scale, gr = pan.right * pan_scale;
					if (!ps.pan_started) {
						ps.pan_from[0] = gl;
						ps.pan_from[1] = gr;
						ps.pan_started = true;
					} else if (p_offset == 0) {
						ps.pan_from[0] = ps.pan_prev[0];
						ps.pan_from[1] = ps.pan_prev[1];
					}
					const float block = float(std::max(p_offset + p_frames, std::min(r_buses.frames, kMaxSubBlock)));
					const float dl = gl - ps.pan_from[0], dr = gr - ps.pan_from[1];
					float peak = 0.0f;
					// STAND-IN: a stereo voice is summed to mono before it is panned; notes R3-D5 B give the panner for a mono
					// source only. Settle: a note on the panner's multichannel input.
					for (uint32_t i = 0; i < p_frames; ++i) {
						const float m = 0.5f * (ch[0][i] + ch[1][i]);
						const float t = float(p_offset + i + 1) / block;
						peak = std::max(peak, std::fabs(m));
						ch[0][i] = m * (ps.pan_from[0] + dl * t);
						ch[1][i] = m * (ps.pan_from[1] + dr * t);
					}
					st.voice_pan_step[v] =
							std::max(st.voice_pan_step[v], peak * std::max(std::fabs(dl), std::fabs(dr)) / block);
					const float done = float(p_offset + p_frames) / block;
					ps.pan_prev[0] = ps.pan_from[0] + dl * done;
					ps.pan_prev[1] = ps.pan_from[1] + dr * done;
					break;
				}
				case PluginRole::Send: {
					tap_now();
					const ca::SoundConnection &c = p.connections[ps.index];
					float target = 1.0f;
					if (ps.output != UINT32_MAX) {
						OutputState &o = st.outputs[ps.output];
						if (st.hdr.active && p.outputs[ps.output].enable_hdr) {
							target = st.hdr_send_gain(o);
						} else {
							// SOURCE: notes R9-VS-hdr Rule 2 and its Checker (EnableHdr off: G0 + D + Dir + Gain, with
							// no loudness term), so the fixed window applies to HDR outputs only.
							const float window = p.outputs[ps.output].enable_hdr ? window_db : st.tuning.master_gain_db;
							target = db_to_gain(o.curve_gain_db + o.cone_db + window + st.g0_db());
							o.send_gain = target;
						}
						// SOURCE: notes R-D5 reverb send (ReverbGain dB times the output's linear gain).
						// STAND-IN: without R-D5's 0.25 dB per metre fall-off. Settle: apply the fall-off as R-D5.
						if (ps.reverb_send) {
							target *= db_to_gain(p.outputs[ps.output].reverb_gain_db);
						}
					}
					if (c.to_bus && c.bus == ca::MasterBus::Lfe) {
						target *= db_to_gain(st.tuning.lfe_fold_db);
					}
					if (!c.to_bus && c.voice != v && c.voice < st.voice_cut.size()) {
						st.voice_cut[c.voice] = std::max(st.voice_cut[c.voice], st.voice_cut[v] * target);
					}
					if (!c.to_bus && c.voice != v && c.voice < st.voice_pan_step.size()) {
						st.voice_pan_step[c.voice] =
								std::max(st.voice_pan_step[c.voice], st.voice_pan_step[v] * target);
					}
					if (c.to_bus && st.voice_pan_step[v] * target > kAudibleStep) {
						++st.stats.pan_steps;
						st.stats.pan_step_max = std::max(st.stats.pan_step_max, st.voice_pan_step[v] * target);
					}
					if (c.to_bus && st.voice_cut[v] * target > kAudibleStep) {
						++st.stats.takeover_cuts;
						st.stats.takeover_cut_max = std::max(st.stats.takeover_cut_max, st.voice_cut[v] * target);
					}
					if (!ps.gain_started) {
						ps.gain_prev = target;
						ps.gain_started = true;
					}
					for (int chn = 0; chn < 2; ++chn) {
						float *dst = nullptr;
						if (c.to_bus) {
							if (size_t(c.bus) < size_t(ca::MasterBus::Unknown) && r_buses.channels[size_t(c.bus)][chn] != nullptr) {
								dst = r_buses.channels[size_t(c.bus)][chn] + p_offset;
							}
						} else if (c.voice != v) {
							touch(c.voice);
							dst = st.voice(c.voice, uint32_t(chn)) + p_offset;
						}
						const bool faded = c.to_bus && (st.cut_fade_left > 0 || st.cut_fade != 1.0f);
						if (dst != nullptr && !faded) {
							add_scaled(dst, ch[chn], p_frames, ps.gain_prev, target);
						}
						if (dst != nullptr && faded) {
							const float step = (target - ps.gain_prev) / float(p_frames);
							float g = ps.gain_prev;
							for (uint32_t i = 0; i < p_frames; ++i) {
								g += step;
								dst[i] += ch[chn][i] * g * st.cut_fade_at(i);
							}
						}
						if (dst != nullptr && c.to_bus && st.metering) {
							float peak = 0.0f;
							for (uint32_t i = 0; i < p_frames; ++i) {
								peak = std::max(peak, std::fabs(ch[chn][i]));
							}
							st.stats.out_peak = std::max(st.stats.out_peak, peak * std::max(ps.gain_prev, target));
						}
						if (dst != nullptr && c.to_bus) {
							const float g0 = (ps.gain_prev + (target - ps.gain_prev) / float(p_frames)) * st.cut_fade_at(0);
							st.edge[chn] += ch[chn][p_frames - 1] * target * st.cut_fade_at(p_frames - 1);
							if (p_offset == 0) {
								st.head[chn] += ch[chn][0] * g0;
							}
							const float hi = std::max(ps.gain_prev, target), lo = std::min(ps.gain_prev, target);
							if (p_frames < 64 && hi > 0.0f && lo < hi * 0.70794578f) {
								float peak = 0.0f;
								for (uint32_t i = 0; i < p_frames; ++i) {
									peak = std::max(peak, std::fabs(ch[chn][i]));
								}
								const float jump = peak * (hi - lo) / float(p_frames);
								if (jump > 1.0e-3f) {
									++st.abrupt;
									st.abrupt_max = std::max(st.abrupt_max, jump);
								}
							}
						}
					}
					ps.gain_prev = target;
					break;
				}
				case PluginRole::Pass:
					break;
			}
		}
		st.voice_cut[v] = 0.0f;
		st.voice_pan_step[v] = 0.0f;
		tap_now();
	}
	for (uint32_t t = 0; t < st.tap_count; ++t) {
		st.taps[t]->on_voices(st.tap_buffers[t].data(), p_frames, p_frame);
	}
	if (st.cut_fade_left > 0) {
		if (st.cut_fade_left <= p_frames) {
			st.cut_fade = st.cut_fade_target;
			st.cut_fade_left = 0;
			st.cut_fade_step = 0.0f;
		} else {
			st.cut_fade += st.cut_fade_step * float(p_frames);
			st.cut_fade_left -= p_frames;
		}
	}
}

void PatchInstance::process_block(BusBuffers &r_buses) {
	State &st = *state_;
	const uint32_t n = std::min(r_buses.frames, kMaxSubBlock);
	const uint64_t first = r_buses.first_frame;
	st.clock = first;
	for (OutputState &o : st.outputs) {
		o.vu_block = 0.0f;
		o.vu_block_seen = false;
	}
	sort_events(st.events, st.event_count);
	std::sort(st.updates.begin(), st.updates.begin() + st.update_count);
	uint32_t pos = 0, ei = 0, ui = 0;
	while (pos < n) {
		for (uint16_t r : st.event_registers) {
			st.registers[r] = 0.0f;
		}
		// WHY: start-type inputs read rising edges, so an event still on from the previous evaluation gets one at 0 first,
		// as BF3's changed bit fires it again in the next update (notes R-D1 4).
		const bool repeat = st.events_repeat(ei, pos);
		if (repeat) {
			st.evaluate_program(first + pos, false);
			++st.stats.evaluations;
		}
		bool fired = false;
		while (ei < st.event_count && std::min(st.events[ei].frame, n - 1) <= pos) {
			st.registers[st.events[ei].reg] = 1.0f;
			st.any_event = true;
			st.trace_event(first + pos, st.events[ei].reg);
			++ei;
			fired = true;
		}
		bool timed = !st.frame_updates;
		// WHY: two frames whose updates land on one frame of a block are one update over both frames' time.
		double frame_seconds = 0.0;
		while (ui < st.update_count && std::min(st.updates[ui].first, n - 1) <= pos) {
			frame_seconds += st.updates[ui].second;
			timed = true;
			++ui;
		}
		if (st.frame_updates && timed) {
			st.update_seconds = frame_seconds;
		}
		uint32_t next = ei < st.event_count ? std::max(pos + 1, std::min(st.events[ei].frame, n - 1)) : n;
		if (st.frame_updates && ui < st.update_count) {
			next = std::min(next, std::max(pos + 1, std::min(st.updates[ui].first, n - 1)));
		}
		const uint32_t len = next - pos;
		if (timed || fired || repeat) {
			st.evaluate_program(first + pos, timed);
			++st.stats.evaluations;
		}
		render(first + pos, pos, len, r_buses);
		st.advance(double(len) / double(st.mix_rate));
		pos = next;
	}
	st.clock = first + n;
	st.update_count = 0;
	for (OutputState &o : st.outputs) {
		o.vu_peak = o.vu_block;
		o.vu_valid = o.vu_block_seen;
	}
	st.event_count = 0;
	for (uint32_t i = 0; i < st.deferred_count; ++i) {
		st.events[st.event_count++] = st.deferred[i];
	}
	st.deferred_count = 0;
}

void PatchInstance::evaluate(double p_seconds) {
	State &st = *state_;
	for (uint16_t r : st.event_registers) {
		st.registers[r] = 0.0f;
	}
	if (st.events_repeat(0, UINT32_MAX)) {
		st.evaluate_program(st.clock, false);
		++st.stats.evaluations;
	}
	for (uint32_t i = 0; i < st.event_count; ++i) {
		st.registers[st.events[i].reg] = 1.0f;
		st.any_event = true;
		st.trace_event(st.clock, st.events[i].reg);
	}
	st.event_count = 0;
	st.evaluate_program(st.clock);
	++st.stats.evaluations;
	const double seconds = std::isfinite(p_seconds) ? std::max(0.0, p_seconds) : 0.0;
	st.advance(seconds);
	st.clock += uint64_t(std::llround(seconds * double(st.mix_rate)));
	for (uint32_t i = 0; i < st.deferred_count; ++i) {
		st.events[st.event_count++] = st.deferred[i];
	}
	st.deferred_count = 0;
}

bool PatchInstance::State::events_repeat(uint32_t p_from, uint32_t p_until_frame) const {
	if (!evaluated || p_from >= event_count || events[p_from].frame > p_until_frame) {
		return false;
	}
	for (const uint16_t r : event_registers) {
		if (previous[r] >= 0.5f) {
			return true;
		}
	}
	return false;
}

bool PatchInstance::finished() const {
	const State &st = *state_;
	if (st.stats.evaluations == 0) {
		return false;
	}
	if (st.program->stop_event != 0 && !st.stop_seen) {
		return false;
	}
	if (std::max(std::fabs(st.edge[0]), std::fabs(st.edge[1])) > kSilentEdge) {
		return false;
	}
	for (const SamplerState &s : st.samplers) {
		if (s.active || st.sampler_busy(s)) {
			return false;
		}
	}
	for (const LoopPlayerState &l : st.loops) {
		if (l.running) {
			return false;
		}
	}
	const ca::SoundProgram &p = *st.program;
	for (size_t i = 0; i < p.nodes.size(); ++i) {
		const NodeState &s = st.nodes[i];
		if (p.nodes[i].type == SoundNodeType::Adsr) {
			const AdsrPhase phase = AdsrPhase(s.mode);
			if (phase == AdsrPhase::Attack || phase == AdsrPhase::Decay || phase == AdsrPhase::Release) {
				return false;
			}
		} else if (p.nodes[i].type == SoundNodeType::Timer && (s.mode || s.pulse) &&
				ca::TimerMode(p.nodes[i].option) == ca::TimerMode::SingleShot) {
			return false;
		}
	}
	return true;
}

float PatchInstance::value(uint16_t p_register) const {
	return p_register < state_->registers.size() ? state_->registers[p_register] : 0.0f;
}

std::span<const float> PatchInstance::registers() const {
	return state_->registers;
}

float PatchInstance::plugin_attribute(ca::SoundPluginRef p_plugin, uint8_t p_attribute) const {
	const State &st = *state_;
	if (!p_plugin.valid() || p_plugin.voice >= st.program->voices.size() || p_plugin.plugin >= st.program->voices[p_plugin.voice].plugins_count ||
			p_attribute >= cp::kMaxPluginAttributes) {
		return 0.0f;
	}
	return st.plugins[st.global_plugin(p_plugin)].attribute(p_attribute);
}

float PatchInstance::crossfader_group_amplitude(uint32_t p_node, uint32_t p_group) const {
	const State &st = *state_;
	if (p_node >= st.program->nodes.size() || p_group >= st.program->nodes[p_node].children_count) {
		return 0.0f;
	}
	return st.groups[st.child_index(st.program->nodes[p_node], p_group)].amplitude;
}

std::span<const SamplerSlotState> PatchInstance::sampler_slots(uint32_t p_node) const {
	const State &st = *state_;
	if (p_node >= st.program->nodes.size() || st.program->nodes[p_node].type != SoundNodeType::Sampler) {
		return {};
	}
	const SamplerState &s = st.samplers[st.nodes[p_node].index];
	for (uint32_t k = 0; k < s.slots_count; ++k) {
		const SlotState &slot = st.slots[s.slots_begin + k];
		SamplerSlotState &view = slot_views_[s.slots_begin + k];
		view.playing = slot.play.active || slot.pending.armed;
		view.wave = slot.play.active ? slot.play.wave : (slot.pending.armed ? s.wave : ca::kNoWave);
		view.variation = slot.play.active ? slot.play.variation : s.variation;
		view.segment = slot.play.active ? slot.play.segment : slot.pending.segment;
		view.frame_in_segment = slot.play.frames_out;
		view.pitch = float(double(s.pitch) * (slot.play.active ? double(slot.play.rate) : double(st.mix_rate)) / double(st.mix_rate));
		view.gain = s.amplitude;
	}
	return std::span<const SamplerSlotState>(slot_views_.data() + s.slots_begin, s.slots_count);
}

float PatchInstance::output_gain_db(uint32_t p_output) const {
	return p_output < state_->outputs.size() ? state_->outputs[p_output].curve_gain_db : 0.0f;
}

float PatchInstance::output_distance_gain_db(uint32_t p_output) const {
	return p_output < state_->outputs.size() ? state_->outputs[p_output].distance_gain_db : 0.0f;
}

OutputReading PatchInstance::output_reading(uint32_t p_output) const {
	const State &st = *state_;
	OutputReading r;
	if (p_output >= st.outputs.size()) {
		return r;
	}
	const OutputState &o = st.outputs[p_output];
	r.hdr = st.hdr.active && st.program->outputs[p_output].enable_hdr;
	r.bypass_headroom = o.bypass_headroom;
	r.level_db = o.send_level_db;
	r.top_db = o.send_top_db;
	r.send_gain_db = gain_to_db(o.send_gain);
	r.measured_db = gain_to_db(o.vu_peak);
	return r;
}

PatchHaptics PatchInstance::haptics() const {
	return state_->haptics;
}

void PatchInstance::override_plugin_attribute(ca::SoundPluginRef p_plugin, uint8_t p_attribute, std::optional<float> p_value) {
	State &st = *state_;
	if (!p_plugin.valid() || p_plugin.voice >= st.program->voices.size() || p_plugin.plugin >= st.program->voices[p_plugin.voice].plugins_count ||
			p_attribute >= cp::kMaxPluginAttributes) {
		return;
	}
	PluginState &ps = st.plugins[st.global_plugin(p_plugin)];
	if (p_value && std::isfinite(*p_value)) {
		ps.override_mask |= 1u << p_attribute;
		ps.overrides[p_attribute] = *p_value;
	} else {
		ps.override_mask &= ~(1u << p_attribute);
	}
}

void PatchInstance::set_voice_tap(std::span<const uint16_t> p_voices, VoiceTap *p_tap) {
	State &st = *state_;
	std::fill(st.voice_tapped.begin(), st.voice_tapped.end(), uint8_t(0));
	st.taps.fill(nullptr);
	st.tap_count = 0;
	add_voice_tap(p_voices, p_tap);
}

void PatchInstance::add_voice_tap(std::span<const uint16_t> p_voices, VoiceTap *p_tap) {
	State &st = *state_;
	if (p_tap == nullptr || st.tap_count >= kMaxVoiceTaps) {
		return;
	}
	const uint32_t t = st.tap_count;
	size_t taken = 0;
	for (uint16_t v : p_voices) {
		if (v < st.voice_tapped.size() && taken < kMaxTapVoices) {
			st.voice_tapped[v] |= uint8_t(1u << t);
			++taken;
		}
	}
	if (taken > 0) {
		st.taps[t] = p_tap;
		++st.tap_count;
	}
}

bool PatchInstance::stop_seen() const {
	return state_->program->stop_event == 0 || state_->stop_seen;
}

void PatchInstance::set_sampler_trace(SamplerTrace *r_trace) {
	state_->trace = r_trace;
}

void PatchInstance::set_graph_trace(GraphTrace *r_trace) {
	state_->graph_trace = r_trace;
}

void PatchInstance::State::graph_entry(uint64_t p_frame, uint32_t p_id, GraphTraceKind p_kind) {
	if (graph_trace == nullptr) {
		return;
	}
	if (graph_trace->count >= graph_trace->entries.size()) {
		++graph_trace->dropped;
		return;
	}
	graph_trace->entries[graph_trace->count++] = GraphTraceEntry{ p_frame, p_id, p_kind };
}

void PatchInstance::State::trace_event(uint64_t p_frame, uint16_t p_register) {
	if (graph_trace == nullptr) {
		return;
	}
	for (const ca::SoundInput &in : program->inputs) {
		if (in.event && in.reg == p_register) {
			graph_entry(p_frame, in.name_hash, GraphTraceKind::Event);
			return;
		}
	}
}

const ca::SoundProgram &PatchInstance::program() const {
	return *state_->program;
}

const PatchInstanceStats &PatchInstance::stats() const {
	return state_->stats;
}

void PatchInstance::set_hdr_window(const HdrVoiceWindow &p_window) {
	state_->hdr = p_window;
}

void PatchInstance::set_instance_gain_db(float p_gain_db) {
	state_->instance_gain_db = std::isfinite(p_gain_db) ? p_gain_db : 0.0f;
}

void PatchInstance::set_mix_group(float p_gain_db, float p_pitch) {
	state_->group_gain_db = std::isfinite(p_gain_db) ? p_gain_db : 0.0f;
	state_->group_pitch = std::isfinite(p_pitch) && p_pitch > 0.0f ? p_pitch : 1.0f;
}

void PatchInstance::set_occlusion(float p_occlusion) {
	state_->occlusion = std::isfinite(p_occlusion) ? std::clamp(p_occlusion, 0.0f, 1.0f) : 0.0f;
}

void PatchInstance::set_metering(bool p_on) {
	state_->metering = p_on;
}

void PatchInstance::reset_out_peak() {
	state_->stats.out_peak = 0.0f;
}

VoiceCullInfo PatchInstance::cull_info() const {
	const State &st = *state_;
	const ca::SoundProgram &p = *st.program;
	VoiceCullInfo info;
	info.distance_m = st.geometry.distance;
	info.position = st.emitter_position;
	info.relative_velocity = st.geometry.relative_velocity;
	bool any_hdr = false;
	for (const ca::SoundOutput &out : p.outputs) {
		any_hdr = any_hdr || out.enable_hdr;
	}

	const float metres = st.geometry.distance;

	uint64_t live = 0;
	for (const SlotState &sl : st.slots) {
		const bool busy = sl.play.active || sl.pending.armed;
		info.voices += busy ? 1 : 0;
		live |= busy ? sl.outputs_mask : 0;
	}
	if (live == 0) {
		live = st.loudness_hint != 0 ? st.loudness_hint : ~uint64_t(0);
	}
	// STAND-IN: the cull loudness is Loudness plus the loudest live output's distance gain, Gain and cone, with no VU
	// term (notes R-D3 1, R2-D5 4). Settle: R-D3's P with the measured VU term.
	const auto loudest_of = [&](uint64_t p_mask) {
		float loudest = -std::numeric_limits<float>::infinity();
		for (size_t o = 0; o < p.outputs.size(); ++o) {
			const ca::SoundOutput &out = p.outputs[o];
			if ((any_hdr && !out.enable_hdr) || (o < 64 && (p_mask & (uint64_t(1) << o)) == 0)) {
				continue;
			}
			const float cone = o < st.outputs.size() ? st.outputs[o].cone_db : 0.0f;
			const float at = distance_gain_db(out, metres) + out.gain_db + cone;
			if (std::isfinite(at)) {
				loudest = std::max(loudest, at);
			}
		}
		return loudest;
	};
	float loudest = loudest_of(live);
	if (!std::isfinite(loudest) && live != ~uint64_t(0)) {
		loudest = loudest_of(~uint64_t(0));
	}
	info.hdr = any_hdr;
	info.loudness_db = p.loudness_db + (std::isfinite(loudest) ? loudest : 0.0f);
	// SOURCE: notes R-D3 culling (a non-HDR output is audible when its distance gain + Teff + cone gain >= Th).
	// INFERRED: every non-HDR output counts, playing or not (R4-D3's L asks only that some output pass).
	// Settle: whether R4-D3's L skips an output with no voice.
	for (size_t o = 0; any_hdr && o < p.outputs.size() && o < st.outputs.size(); ++o) {
		const ca::SoundOutput &out = p.outputs[o];
		if (out.enable_hdr) {
			continue;
		}
		info.direct_db = std::max(info.direct_db, distance_gain_db(out, metres) + st.outputs[o].cone_db);
	}
	// SOURCE: notes R-D3 1 (P = Loudness + distance gain + cone gain + 20 log10(VU peak) floored at -640 dB, summed
	// only for an output with a VU reading).
	// INFERRED: OutputNodeData.Gain counts in P, as if folded into L upstream (R9-VS-hdr Rule 2: the gain routine
	// reads none). Settle: R9-VS-hdr's writer of L.
	for (size_t o = 0; o < p.outputs.size() && o < st.outputs.size(); ++o) {
		const OutputState &os = st.outputs[o];
		if (!p.outputs[o].enable_hdr || !os.vu_valid) {
			continue;
		}
		const float measured = os.vu_peak > 0.0f ? std::max(kVuFloorDb, gain_to_db(os.vu_peak)) : kVuFloorDb;
		const float level = p.loudness_db + os.curve_gain_db + os.cone_db + measured;
		info.hdr_power += hdr_output_power(level);
		info.flagged_db = std::max(info.flagged_db, std::max(0.0f, level));
	}
	return info;
}

bool PatchInstance::State::voice_quiet(const ca::SoundVoice &p_voice, uint16_t p_from, const float *p_left, const float *p_right, uint32_t p_frames) const {
	for (uint16_t k = p_from; k < p_voice.plugins_count; ++k) {
		const PluginState &ps = plugins[p_voice.plugins_begin + k];
		switch (ps.role) {
			case PluginRole::Delay:
				if (ps.delay_frames >= 2) {
					return false;
				}
				break;
			case PluginRole::HighPass:
			case PluginRole::LowPass:
			case PluginRole::BandPass:
			case PluginRole::Peaking:
			case PluginRole::HighShelf:
				if (ps.biquad[0].z1 != 0.0f || ps.biquad[0].z2 != 0.0f || ps.biquad[1].z1 != 0.0f || ps.biquad[1].z2 != 0.0f) {
					return false;
				}
				break;
			case PluginRole::Slot:
				return true;
			default:
				break;
		}
	}
	for (uint32_t i = 0; i < p_frames; ++i) {
		if (p_left[i] != 0.0f || p_right[i] != 0.0f) {
			return false;
		}
	}
	return true;
}

void PatchInstance::State::quiet_plugin(PluginState &r_ps, float p_rate, float p_window_db) {
	const ca::SoundProgram &p = *program;

	const auto biquads = [&](const BiquadCoefficients &p_target) {
		for (Biquad &b : r_ps.biquad) {
			const bool id_now = b.c.b0 == 1.0f && b.c.b1 == 0.0f && b.c.b2 == 0.0f && b.c.a1 == 0.0f && b.c.a2 == 0.0f;
			const bool id_target = p_target.b0 == 1.0f && p_target.b1 == 0.0f && p_target.b2 == 0.0f && p_target.a1 == 0.0f && p_target.a2 == 0.0f;
			if (!(id_now && id_target)) {
				b.c = p_target;
			}
			b.z1 = b.z2 = 0.0f;
		}
	};
	switch (r_ps.role) {
		case PluginRole::SlotGain:
		case PluginRole::Gain: {
			float target = r_ps.role == PluginRole::SlotGain ? samplers[r_ps.output].amplitude : r_ps.attribute(0);
			target = std::isfinite(target) ? std::clamp(target, 0.0f, 16.0f) : 0.0f;
			r_ps.gain_prev = target;
			r_ps.gain_started = true;
			break;
		}
		case PluginRole::HighPass:
		case PluginRole::LowPass:
			biquads(BiquadCoefficients::design(r_ps.role == PluginRole::HighPass ? BiquadShape::HighPass : BiquadShape::LowPass, p_rate, r_ps.attribute(0),
					tuning.iir2_q, 0.0f));
			break;
		case PluginRole::BandPass: {
			const float f = r_ps.attribute(0), bw = r_ps.attribute(1);
			const float q = bw > 0.0f ? f / bw : 0.70710678f;
			biquads(BiquadCoefficients::design(BiquadShape::BandPass, p_rate, f, q, 0.0f));
			break;
		}
		case PluginRole::Peaking:
			biquads(BiquadCoefficients::design(BiquadShape::Peaking, p_rate, r_ps.attribute(0), r_ps.attribute(2), gain_to_db(std::max(0.0f, r_ps.attribute(1)))));
			break;
		case PluginRole::HighShelf:
			biquads(BiquadCoefficients::design(BiquadShape::HighShelf, p_rate, r_ps.attribute(0), tuning.iir2_q,
					gain_to_db(std::max(0.0f, r_ps.attribute(1)))));
			break;
		case PluginRole::Vu:
			outputs[r_ps.output].vu_block_seen = true;
			break;
		case PluginRole::Pan:
			r_ps.pan_started = false;
			break;
		case PluginRole::Send: {
			const ca::SoundConnection &c = p.connections[r_ps.index];
			float target = 1.0f;
			if (r_ps.output != UINT32_MAX) {
				OutputState &o = outputs[r_ps.output];
				if (hdr.active && p.outputs[r_ps.output].enable_hdr) {
					target = hdr_send_gain(o);
				} else {
					const float window = p.outputs[r_ps.output].enable_hdr ? p_window_db : tuning.master_gain_db;
					target = db_to_gain(o.curve_gain_db + o.cone_db + window + g0_db());
					o.send_gain = target;
				}
				if (r_ps.reverb_send) {
					target *= db_to_gain(p.outputs[r_ps.output].reverb_gain_db);
				}
			}
			if (c.to_bus && c.bus == ca::MasterBus::Lfe) {
				target *= db_to_gain(tuning.lfe_fold_db);
			}
			r_ps.gain_prev = target;
			r_ps.gain_started = true;
			break;
		}
		default:
			break;
	}
}

InstanceEdge PatchInstance::edge() const {
	const State &st = *state_;
	InstanceEdge e;
	e.edge = std::max(std::fabs(st.edge[0]), std::fabs(st.edge[1]));
	e.head = std::max(std::fabs(st.head[0]), std::fabs(st.head[1]));
	e.abrupt_gain = st.abrupt;
	e.abrupt_gain_max = st.abrupt_max;
	return e;
}

void PatchInstance::fade_to(float p_target, uint32_t p_frames) {
	State &st = *state_;
	const float target = std::isfinite(p_target) ? std::clamp(p_target, 0.0f, 1.0f) : 0.0f;
	st.cut_fade_target = target;
	if (p_frames == 0) {
		st.cut_fade = target;
		st.cut_fade_left = 0;
		st.cut_fade_step = 0.0f;
		return;
	}
	st.cut_fade_left = p_frames;
	st.cut_fade_step = (target - st.cut_fade) / float(p_frames);
}

void PatchInstance::set_fade(float p_level) {
	State &st = *state_;
	st.cut_fade = std::isfinite(p_level) ? std::clamp(p_level, 0.0f, 1.0f) : 0.0f;
	st.cut_fade_target = st.cut_fade;
	st.cut_fade_left = 0;
	st.cut_fade_step = 0.0f;
}

bool PatchInstance::fade_done() const {
	return state_->cut_fade_left == 0;
}

float PatchInstance::fade_level() const {
	return state_->cut_fade;
}

namespace {

std::vector<uint64_t> voice_output_masks(const ca::SoundProgram &p_p) {
	const size_t nv = p_p.voices.size();
	std::vector<uint64_t> m(nv, 0);
	for (size_t o = 0; o < p_p.outputs.size() && o < 64; ++o) {
		const ca::SoundOutput &so = p_p.outputs[o];
		const uint16_t v = so.main_send_plugin.valid() ? so.main_send_plugin.voice : so.low_pass.voice;
		if (v < nv) {
			m[v] |= uint64_t(1) << o;
		}
	}
	for (size_t pass = 0; pass < nv; ++pass) {
		bool changed = false;
		for (size_t v = 0; v < nv; ++v) {
			const ca::SoundVoice &voice = p_p.voices[v];
			for (uint32_t k = 0; k < voice.plugins_count && size_t(voice.plugins_begin) + k < p_p.plugins.size(); ++k) {
				const uint16_t c = p_p.plugins[voice.plugins_begin + k].connection;
				if (c == ca::kNoRegister || c >= p_p.connections.size() || p_p.connections[c].to_bus) {
					continue;
				}
				const uint16_t to = p_p.connections[c].voice;
				if (to < nv && (m[v] | m[to]) != m[v]) {
					m[v] |= m[to];
					changed = true;
				}
			}
		}
		if (!changed) {
			break;
		}
	}
	return m;
}

}

void PatchInstance::set_loudness_outputs(std::span<const uint16_t> p_outputs) {
	uint64_t m = 0;
	for (const uint16_t o : p_outputs) {
		m |= o < 64 ? uint64_t(1) << o : 0;
	}
	state_->loudness_hint = m;
}

void PatchInstance::skip_stop_event() {
	state_->stop_seen = true;
}

// SOURCE: notes R-D3 HDR output gain, with P = Loudness + distance gain + cone gain + max(0, measured), and notes
// R13-SS-states Rule 4c (L also holds the instance gain and the mix group's effective Gain).
// INFERRED: OutputNodeData.Gain counts in P, as if folded into L upstream. Settle: R9-VS-hdr's writer of L.
float PatchInstance::State::hdr_send_gain(detail::OutputState &r_o) const {
	const ca::SoundProgram &p = *program;
	const float measured = r_o.vu_valid && r_o.vu_peak > 1.0f ? gain_to_db(r_o.vu_peak) : 0.0f;
	r_o.send_level_db = std::max(0.0f, p.loudness_db + r_o.curve_gain_db + r_o.cone_db + measured + g0_db());
	r_o.send_top_db = hdr.top_db;
	r_o.send_gain = !r_o.bypass_headroom && hdr.suspended
			? 0.0f
			: db_to_gain(hdr_gain_db(r_o.send_level_db, hdr.top_db, hdr.compress_factor, hdr.overshoot_db,
								 hdr.headroom_db, r_o.bypass_headroom) +
					  tuning.master_gain_db);
	return r_o.send_gain;
}

// SOURCE: notes R-D5 Ecut (F = Emax - (Emax - Emin) a, g = 10^(2 (1 - o)), F + (g - 1) / 99 (Emax - F), within F ..
// Emax).
float damping_ecut(float p_amount, float p_depth) {
	const float f = kDampingMaxHz - (kDampingMaxHz - kDampingMinHz) * p_depth;
	const float g = std::pow(10.0f, 2.0f * (1.0f - p_amount));
	return std::clamp(f + (g - 1.0f) / 99.0f * (kDampingMaxHz - f), std::min(f, kDampingMaxHz), kDampingMaxHz);
}

// SOURCE: notes R-D5 Dcut (d within 5 .. 200 m, K = (Fmax - F) / (1/5 - 1/200), K / d + F - Fmax x 5 / 200).
float damping_dcut(float p_distance, float p_depth) {
	const float d = std::clamp(p_distance, kDampingNearM, kDampingFarM);
	const float f = kDampingMaxHz - (kDampingMaxHz - kDampingMinHz) * p_depth;
	const float k = (kDampingMaxHz - f) / (1.0f / kDampingNearM - 1.0f / kDampingFarM);
	return k / d + f - kDampingMaxHz * kDampingNearM / kDampingFarM;
}

// SOURCE: notes R3-D5 C (start at the cone cutoff, then obstruction, occlusion and distance, each only while the
// running value is above 0, clamped to 0 .. 24000 Hz; obstruction and occlusion depths scaled by the sound's scale).
// STAND-IN: no obstruction rays and no object-obstruction slots, so those two steps pass. Settle: R2-D5's rays.
float PatchInstance::State::damping_cutoff(uint32_t p_output) const {
	const ca::SoundOutput &out = program->outputs[p_output];
	const OutputState &o = outputs[p_output];
	float cut = kDampingMaxHz;
	if (out.kind == ca::OutputKind::Cone && out.hf_damping_angle > 0.0f) {
		cut = kDampingMaxHz - (kDampingMaxHz - kDampingMinHz) * (1.0f - o.cone) * out.hf_damping_angle;
	}
	const float occlusion_depth = out.hf_damping_occlusion * obstruction_scale;
	if (cut > 0.0f && occlusion_depth > 0.0f) {
		cut = std::min(cut, damping_ecut(occlusion, occlusion_depth));
	}
	if (cut > 0.0f && out.hf_damping_distance > 0.0f && geometry.distance > 0.0f) {
		cut = std::min(cut, damping_dcut(geometry.distance, out.hf_damping_distance));
	}
	return std::isfinite(cut) ? std::clamp(cut, 0.0f, kDampingMaxHz) : kDampingMaxHz;
}

uint64_t release_cut_frames(const AudioTuning &p_tuning, uint32_t p_rate) {
	return uint64_t(std::ceil(std::max(1.0, double(p_tuning.release_fade_ms) * 0.001 * double(p_rate)))) + 1;
}

std::vector<ReleaseOverrun> release_overruns(const ca::SoundProgram &p_program, const SamplerTrace &p_samplers,
		const GraphTrace &p_graph, uint64_t p_cut_frames, ReleaseCounts *r_counts) {
	std::vector<ReleaseOverrun> out;
	const uint32_t samples = std::min<uint32_t>(p_samplers.count, uint32_t(p_samplers.entries.size()));
	const uint32_t graphs = std::min<uint32_t>(p_graph.count, uint32_t(p_graph.entries.size()));
	for (uint32_t g = 0; g < graphs; ++g) {
		const GraphTraceEntry &r = p_graph.entries[g];
		if (r.kind != GraphTraceKind::Release || r.id >= p_program.nodes.size()) {
			continue;
		}
		const ca::SamplerLoop loop = ca::SamplerLoop(p_program.nodes[r.id].option);
		if (loop != ca::SamplerLoop::None && loop != ca::SamplerLoop::Forward) {
			continue;
		}
		const bool with_trigger =
				std::any_of(p_graph.entries.begin(), p_graph.entries.begin() + graphs, [&](const GraphTraceEntry &t) {
					return t.kind == GraphTraceKind::Trigger && t.id == r.id && t.frame == r.frame;
				});
		if (r_counts != nullptr) {
			++(with_trigger ? r_counts->with_trigger : r_counts->checked);
		}
		if (with_trigger) {
			continue;
		}
		uint64_t next_release = UINT64_MAX;
		for (uint32_t h = g + 1; h < graphs; ++h) {
			if (p_graph.entries[h].kind == GraphTraceKind::Release && p_graph.entries[h].id == r.id) {
				next_release = p_graph.entries[h].frame;
				break;
			}
		}
		std::array<bool, 256> sounding{};
		std::array<bool, 256> after{};
		std::array<uint64_t, 256> ended;
		ended.fill(UINT64_MAX);
		for (uint32_t k = 0; k < samples; ++k) {
			const SamplerTraceEntry &e = p_samplers.entries[k];
			if (e.node != r.id || e.frame >= next_release) {
				continue;
			}
			if (e.frame < r.frame) {
				sounding[e.slot] = e.kind != SamplerTraceKind::End;
			} else if (e.kind == SamplerTraceKind::End) {
				ended[e.slot] = std::min(ended[e.slot], e.frame);
			} else if (ended[e.slot] == UINT64_MAX) {
				sounding[e.slot] = after[e.slot] = true;
			}
		}
		for (size_t slot = 0; slot < sounding.size(); ++slot) {
			if (sounding[slot] && (after[slot] || ended[slot] > r.frame + p_cut_frames)) {
				out.push_back(ReleaseOverrun{ r.id, uint8_t(slot), r.frame, ended[slot], after[slot] });
			}
		}
	}
	return out;
}

}
