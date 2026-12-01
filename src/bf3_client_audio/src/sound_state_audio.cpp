#include "bf3/client_audio/sound_state_audio.h"

#include "bf3/audio/audio_load.h"
#include "bf3/client_audio/game_audio_frame.h"
#include "bf3/core/level/level.h"
#include "bf3/core/util/splitmix64.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace bf3::audio {

namespace ca = core::audio;

core::Result<std::shared_ptr<const SoundStateAudioAssets>> load_sound_state_audio(
		const core::Install &p_install, const core::level::LoadedLevel &p_level, unsigned p_threads) {
	const core::EbxResolver &db = p_level.db();
	core::Result<ca::SoundStateSettings> settings = ca::read_sound_states(db);
	if (!settings) {
		return settings.error();
	}
	auto out = std::make_shared<SoundStateAudioAssets>();
	out->settings = std::move(*settings);
	out->bypass.resize(out->settings.states.size());
	std::vector<std::shared_ptr<const ca::SoundProgram>> programs;
	for (size_t i = 0; i < out->settings.states.size(); ++i) {
		const std::string &patch = out->settings.states[i].bypass_sound;
		if (patch.empty()) {
			continue;
		}
		core::Result<std::shared_ptr<const ca::SoundProgram>> p = compile_patch_lenient(db, patch);
		if (!p) {
			++out->failures;
			out->errors.push_back(patch + ": " + p.error().message);
			continue;
		}
		out->bypass[i] = *p;
		programs.push_back(*p);
	}
	core::Result<std::vector<ca::SoundWaveInfo>> waves = read_program_waves(db, programs);
	if (!waves) {
		return waves.error();
	}
	ca::WaveBankOptions bo;
	bo.threads = p_threads;
	core::Result<std::shared_ptr<const ca::WaveBank>> bank =
			ca::WaveBank::load(p_install, p_level.mount(), std::move(*waves), bo);
	if (!bank) {
		return bank.error();
	}
	out->bank = *bank;
	return std::shared_ptr<const SoundStateAudioAssets>(std::move(out));
}

void SoundStateAudio::set_assets(std::shared_ptr<const SoundStateAudioAssets> p_assets) {
	assets_ = std::move(p_assets);
	states_.assign(assets_ ? assets_->settings.states.size() : 0, State{});
}

int SoundStateAudio::find(std::string_view p_name) const {
	if (!assets_) {
		return -1;
	}
	for (size_t i = 0; i < assets_->settings.states.size(); ++i) {
		if (assets_->settings.states[i].name == p_name) {
			return int(i);
		}
	}
	return -1;
}

bool SoundStateAudio::start_bypass(
		MixerCore &r_mixer, size_t p_state, const AudioTuning &p_tuning, const ListenerState &p_listener) {
	const std::shared_ptr<const ca::SoundProgram> &program = assets_->bypass[p_state];
	if (!program) {
		return false;
	}
	State &st = states_[p_state];
	if (st.bypass != kNoInstance) {
		// INFERRED: a restart of a sounding bypass patch re-posts its default Start on the same handle, as notes R5-VS1
		// Rule 1 do for a re-activated engine. Settle: a note on how a state's bypass sound restarts.
		if (program->start_event != 0) {
			MixerCommand ev;
			ev.type = MixerCommandType::PostEvent;
			ev.handle = st.bypass;
			ev.name_hash = program->start_event;
			stats_.push_failures += r_mixer.push(ev) ? 0 : 1;
		}
		++stats_.bypass_restarts;
		return true;
	}
	core::Result<std::unique_ptr<PatchInstance>> inst = PatchInstance::create(program, assets_->bank, p_tuning,
			core::splitmix64(0x5307E5u ^ (uint64_t(p_state) << 32) ^ seeds_++), kMixRate);
	if (!inst) {
		++stats_.create_failures;
		return false;
	}
	EmitterState emitter;
	// INFERRED: a bypass sound sits at the listener; the retail ones play through a Direct output. Settle: a note on
	// where a sound state's bypass sound is placed.
	emitter.position = p_listener.position;
	(*inst)->set_geometry(emitter, p_listener);
	const InstanceHandle handle = r_mixer.next_handle();
	MixerCommand start;
	start.type = MixerCommandType::Start;
	start.handle = handle;
	start.instance = inst->get();
	if (!r_mixer.push(start)) {
		++stats_.push_failures;
		return false;
	}
	(void)inst->release();
	if (program->start_event != 0) {
		MixerCommand ev;
		ev.type = MixerCommandType::PostEvent;
		ev.handle = handle;
		ev.name_hash = program->start_event;
		stats_.push_failures += r_mixer.push(ev) ? 0 : 1;
	}
	st.bypass = handle;
	++stats_.bypass_starts;
	return true;
}

void SoundStateAudio::stop_bypass(MixerCore &r_mixer, State &r_state) {
	if (r_state.bypass == kNoInstance) {
		return;
	}
	MixerCommand c;
	c.type = MixerCommandType::Stop;
	c.handle = r_state.bypass;
	if (!r_mixer.push(c)) {
		++stats_.push_failures;
		return;
	}
	r_state.bypass = kNoInstance;
	++stats_.bypass_stops;
}

// SOURCE: notes R12-VS-drops Rule 3a (enable by name joins the active set, restarts the bypass patch and moves the
// cutoff from 24000 Hz toward LpCutoffFrequency at (LpCutoffFrequency - 24000) / FadeInTime per second).
bool SoundStateAudio::enable(
		MixerCore &r_mixer, std::string_view p_name, const AudioTuning &p_tuning, const ListenerState &p_listener) {
	const int i = find(p_name);
	if (i < 0) {
		++stats_.unknown_names;
		return false;
	}
	const ca::SoundStateDef &d = assets_->settings.states[size_t(i)];
	State &st = states_[size_t(i)];
	st.active = true;
	st.disabling = false;
	st.rate_hz_per_s = d.fade_in_s > 0.0f ? (d.lp_cutoff_hz - kSoundStateOpenHz) / d.fade_in_s
										  : -std::numeric_limits<float>::infinity();
	// STAND-IN: the pushed Mixer preset is counted, not applied (notes R12-VS-drops do not decode its mix groups or
	// trace its path into the level). Settle: R12-VS-drops' open Mixer question.
	if (!d.mixer.empty() && !st.mixer_held) {
		st.mixer_held = true;
		++stats_.mixer_pushes;
	}
	(void)start_bypass(r_mixer, size_t(i), p_tuning, p_listener);
	++stats_.enables;
	return true;
}

// SOURCE: notes R12-VS-drops Rule 3a (disable, ignored while disabling, moves the cutoff back at
// (24000 - LpCutoffFrequency) / FadeOutTime per second and pops the mixer).
bool SoundStateAudio::disable(std::string_view p_name) {
	const int i = find(p_name);
	if (i < 0) {
		++stats_.unknown_names;
		return false;
	}
	State &st = states_[size_t(i)];
	if (!st.active || st.disabling) {
		return false;
	}
	const ca::SoundStateDef &d = assets_->settings.states[size_t(i)];
	st.disabling = true;
	st.mixer_held = false;
	st.rate_hz_per_s = d.fade_out_s > 0.0f ? (kSoundStateOpenHz - d.lp_cutoff_hz) / d.fade_out_s
										   : std::numeric_limits<float>::infinity();
	++stats_.disables;
	return true;
}

// INFERRED: a cutoff moves at its rate within LpCutoffFrequency..24000 Hz; a disabling state back at 24000 Hz leaves
// the set and stops its bypass sound. Settle: notes R12-VS-drops' untraced per-frame state update.
void SoundStateAudio::step(MixerCore &r_mixer, float p_dt) {
	if (!assets_ || !(p_dt >= 0.0f)) {
		return;
	}
	for (size_t i = 0; i < states_.size(); ++i) {
		State &st = states_[i];
		if (!st.active) {
			continue;
		}
		const float lp = std::min(assets_->settings.states[i].lp_cutoff_hz, kSoundStateOpenHz);
		const float moved = std::isfinite(st.rate_hz_per_s) ? st.cutoff_hz + st.rate_hz_per_s * p_dt
															: (st.rate_hz_per_s < 0.0f ? lp : kSoundStateOpenHz);
		st.cutoff_hz = std::clamp(moved, lp, kSoundStateOpenHz);
		if (st.disabling && st.cutoff_hz >= kSoundStateOpenHz) {
			st.active = false;
			st.disabling = false;
			stop_bypass(r_mixer, st);
		}
	}
}

void SoundStateAudio::on_cut(const MixerCutEvent &p_event) {
	const MixerCutKind k = p_event.kind;
	if (k != MixerCutKind::Finish && k != MixerCutKind::Refused && k != MixerCutKind::Cull && k != MixerCutKind::Kill &&
			k != MixerCutKind::Drop) {
		return;
	}
	for (State &st : states_) {
		if (st.bypass != kNoInstance && st.bypass == p_event.handle) {
			st.bypass = kNoInstance;
		}
	}
}

void SoundStateAudio::stop_all(MixerCore &r_mixer) {
	for (State &st : states_) {
		stop_bypass(r_mixer, st);
		st = State{};
	}
}

bool SoundStateAudio::active(std::string_view p_name) const {
	const int i = find(p_name);
	return i >= 0 && states_[size_t(i)].active;
}

float SoundStateAudio::cutoff_hz(std::string_view p_name) const {
	const int i = find(p_name);
	return i >= 0 ? states_[size_t(i)].cutoff_hz : kSoundStateOpenHz;
}

InstanceHandle SoundStateAudio::bypass_of(std::string_view p_name) const {
	const int i = find(p_name);
	return i >= 0 ? states_[size_t(i)].bypass : kNoInstance;
}

// INFERRED: with several states on, the lowest cutoff wins. Settle: notes R12-VS-drops' untraced combination of
// enabled states.
float SoundStateAudio::low_pass_hz() const {
	float out = kSoundStateOpenHz;
	for (const State &st : states_) {
		out = st.active ? std::min(out, st.cutoff_hz) : out;
	}
	return out;
}

}
