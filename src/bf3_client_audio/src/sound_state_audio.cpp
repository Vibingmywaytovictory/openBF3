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
	out->mixers.resize(out->settings.states.size());
	core::Result<ca::MixGroupSystem> groups = ca::read_mix_group_system(db);
	if (groups) {
		out->groups = std::make_shared<const ca::MixGroupSystem>(std::move(*groups));
	} else {
		++out->failures;
		out->errors.push_back(groups.error().message);
	}
	std::vector<std::shared_ptr<const ca::SoundProgram>> programs;
	for (size_t i = 0; i < out->settings.states.size(); ++i) {
		const ca::SoundStateDef &d = out->settings.states[i];
		if (!d.mixer.empty() && out->groups) {
			core::Result<ca::MixPreset> preset = ca::read_mix_preset(db, d.mixer, *out->groups);
			if (preset) {
				out->mixers[i] = std::make_shared<const ca::MixPreset>(std::move(*preset));
			} else {
				++out->failures;
				out->errors.push_back(preset.error().message);
			}
		}
		if (d.bypass_sound.empty()) {
			continue;
		}
		core::Result<std::shared_ptr<const ca::SoundProgram>> p = compile_patch_lenient(db, d.bypass_sound);
		if (!p) {
			++out->failures;
			out->errors.push_back(d.bypass_sound + ": " + p.error().message);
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
	global_cutoff_hz_ = kSoundStateOpenHz;
	posted_cutoff_hz_ = 0.0f;
}

void SoundStateAudio::set_follower(MixerCore *p_follower) {
	if (p_follower == follower_) {
		return;
	}
	follower_ = p_follower;
	if (follower_ == nullptr) {
		return;
	}
	for (size_t i = 0; i < states_.size(); ++i) {
		if (states_[i].mixer_held && assets_->mixers[i]) {
			MixerCommand c;
			c.type = MixerCommandType::PushMixer;
			c.preset = assets_->mixers[i].get();
			stats_.push_failures += follower_->push(c) ? 0 : 1;
		}
	}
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
	State &st = states_[p_state];
	if (!program || st.bypass != kNoInstance) {
		return false;
	}
	core::Result<std::unique_ptr<PatchInstance>> inst = PatchInstance::create(program, assets_->bank, p_tuning,
			core::splitmix64(0x5307E5u ^ (uint64_t(p_state) << 32) ^ seeds_++), kMixRate);
	if (!inst) {
		++stats_.create_failures;
		return false;
	}
	EmitterState emitter;
	// INFERRED: a bypass sound sits at the listener; the retail ones play through a Direct output. Settle: notes
	// R13-SS-drone Not found (the distance and direction terms of the bypass handle).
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
	st.bypass_gain_db = 1.0f;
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

void SoundStateAudio::push_mixer(MixerCore &r_mixer, size_t p_state) {
	State &st = states_[p_state];
	const std::shared_ptr<const ca::MixPreset> &preset = assets_->mixers[p_state];
	if (st.mixer_held || !preset) {
		return;
	}
	// STAND-IN: a preset that sets a group's MixGroupState other than Normal is not pushed (only COOP_Menu's in the
	// data). Settle: notes R13-SS-states Not found (the arithmetic of MixGroupState solo / mute).
	if (preset->group_states) {
		++stats_.unsupported_mixers;
		return;
	}
	MixerCommand c;
	c.type = MixerCommandType::PushMixer;
	c.preset = preset.get();
	if (!r_mixer.push(c)) {
		++stats_.push_failures;
		return;
	}
	if (follower_ != nullptr) {
		stats_.push_failures += follower_->push(c) ? 0 : 1;
	}
	st.mixer_held = true;
	++stats_.mixer_pushes;
}

void SoundStateAudio::pop_mixer(MixerCore &r_mixer, size_t p_state) {
	State &st = states_[p_state];
	const std::shared_ptr<const ca::MixPreset> &preset = assets_->mixers[p_state];
	if (!st.mixer_held || !preset) {
		return;
	}
	MixerCommand c;
	c.type = MixerCommandType::PopMixer;
	c.name_hash = preset->key;
	if (!r_mixer.push(c)) {
		++stats_.push_failures;
		return;
	}
	if (follower_ != nullptr) {
		stats_.push_failures += follower_->push(c) ? 0 : 1;
	}
	st.mixer_held = false;
	++stats_.mixer_pops;
}

// SOURCE: notes R13-SS-states Rule 1 (a new state joins the active set and starts its bypass; every enable sets the
// fade-in rate, clears disabling and pushes the mixer if none is held; the timer is kept).
// STAND-IN: a state's own HdrSetting is not installed (only Default holds one in the data). Settle: build the switch.
bool SoundStateAudio::enable(
		MixerCore &r_mixer, std::string_view p_name, const AudioTuning &p_tuning, const ListenerState &p_listener) {
	const int i = find(p_name);
	if (i < 0) {
		++stats_.unknown_names;
		return false;
	}
	const ca::SoundStateDef &d = assets_->settings.states[size_t(i)];
	State &st = states_[size_t(i)];
	if (!st.active) {
		st.active = true;
		(void)start_bypass(r_mixer, size_t(i), p_tuning, p_listener);
	}
	st.rate_hz_per_s = d.fade_in_s > 0.0f ? (d.lp_cutoff_hz - kSoundStateOpenHz) / d.fade_in_s
										  : -std::numeric_limits<float>::infinity();
	st.disabling = false;
	push_mixer(r_mixer, size_t(i));
	++stats_.enables;
	return true;
}

// SOURCE: notes R13-SS-states Rule 1 and its Checker addition (a disable finds any state, active or not, sets the
// timer to FadeIn + Duration, the fade-out rate and disabling, and pops the mixer at once).
bool SoundStateAudio::disable(MixerCore &r_mixer, std::string_view p_name) {
	const int i = find(p_name);
	if (i < 0) {
		++stats_.unknown_names;
		return false;
	}
	State &st = states_[size_t(i)];
	if (st.disabling) {
		return false;
	}
	const ca::SoundStateDef &d = assets_->settings.states[size_t(i)];
	st.timer_s = d.fade_in_s + d.duration_s;
	st.rate_hz_per_s = d.fade_out_s > 0.0f ? (kSoundStateOpenHz - d.lp_cutoff_hz) / d.fade_out_s
										   : std::numeric_limits<float>::infinity();
	st.disabling = true;
	pop_mixer(r_mixer, size_t(i));
	++stats_.disables;
	return true;
}

// SOURCE: notes R13-SS-states Rule 2 and Rule 6 (the per-update timer, weight, cutoff ramp and finish, the FadeSound
// gain on the bypass sound, and the global cutoff as the minimum over the active states).
void SoundStateAudio::step(MixerCore &r_mixer, float p_dt) {
	if (!assets_ || !(p_dt >= 0.0f) || !std::isfinite(p_dt)) {
		return;
	}
	const float dt = p_dt == 0.0f ? kSoundStateDefaultDt : p_dt;
	float m = kSoundStateMinStart;
	for (size_t i = 0; i < states_.size(); ++i) {
		State &st = states_[i];
		if (!st.active) {
			continue;
		}
		const ca::SoundStateDef &d = assets_->settings.states[i];
		st.timer_s += dt;
		const float fi = std::max(d.fade_in_s, kSoundStateFadeFloor);
		const float fo = std::max(d.fade_out_s, kSoundStateFadeFloor);
		const float dur = d.duration_s;
		const bool ending = dur == 0.0f ? st.disabling : st.timer_s > dur + fi;
		st.weight = std::clamp(ending ? 1.0f - (st.timer_s - dur - fi) / fo : st.timer_s / fi, 0.0f, 1.0f);
		if (ending) {
			st.rate_hz_per_s = d.fade_out_s > 0.0f ? (kSoundStateOpenHz - d.lp_cutoff_hz) / d.fade_out_s
												   : std::numeric_limits<float>::infinity();
		}
		const float lp = std::min(d.lp_cutoff_hz, kSoundStateOpenHz);
		const float moved = std::isfinite(st.rate_hz_per_s) ? st.cutoff_hz + st.rate_hz_per_s * dt
															: (st.rate_hz_per_s < 0.0f ? lp : kSoundStateOpenHz);
		st.cutoff_hz = std::clamp(moved, lp, kSoundStateOpenHz);
		m = std::min(m, st.cutoff_hz);
		if (ending && st.timer_s > fi + dur + fo) {
			st.timer_s = 0.0f;
			st.disabling = false;
			st.active = false;
			stop_bypass(r_mixer, st);
			pop_mixer(r_mixer, i);
			++stats_.finishes;
			continue;
		}
		if (st.bypass != kNoInstance && d.fade_sound) {
			const float gain = kSoundStateFadeSoundDb * (1.0f - st.weight);
			if (gain != st.bypass_gain_db) {
				MixerCommand c;
				c.type = MixerCommandType::SetInstanceGain;
				c.handle = st.bypass;
				c.value = gain;
				if (r_mixer.push(c)) {
					st.bypass_gain_db = gain;
				} else {
					++stats_.push_failures;
				}
			}
		}
	}
	global_cutoff_hz_ = std::min(m, kSoundStateOpenHz);
	if (global_cutoff_hz_ != posted_cutoff_hz_) {
		MixerCommand c;
		c.type = MixerCommandType::SetStateLowPass;
		c.value = global_cutoff_hz_;
		if (r_mixer.push(c)) {
			posted_cutoff_hz_ = global_cutoff_hz_;
			++stats_.cutoff_posts;
		} else {
			++stats_.push_failures;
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
	for (size_t i = 0; i < states_.size(); ++i) {
		stop_bypass(r_mixer, states_[i]);
		pop_mixer(r_mixer, i);
		states_[i] = State{};
	}
	global_cutoff_hz_ = kSoundStateOpenHz;
}

bool SoundStateAudio::active(std::string_view p_name) const {
	const int i = find(p_name);
	return i >= 0 && states_[size_t(i)].active;
}

float SoundStateAudio::cutoff_hz(std::string_view p_name) const {
	const int i = find(p_name);
	return i >= 0 ? states_[size_t(i)].cutoff_hz : kSoundStateOpenHz;
}

float SoundStateAudio::weight(std::string_view p_name) const {
	const int i = find(p_name);
	return i >= 0 ? states_[size_t(i)].weight : 0.0f;
}

InstanceHandle SoundStateAudio::bypass_of(std::string_view p_name) const {
	const int i = find(p_name);
	return i >= 0 ? states_[size_t(i)].bypass : kNoInstance;
}

}
