#include "loading_music_player.h"

#include "audio_stream.h"
#include "godot_util.h"

#include "bf3/audio/weapon_audio.h"

#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/audio_stream_player.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <array>
#include <cmath>
#include <cstdio>

using namespace godot;

namespace bf3::godot_side {

namespace ba = bf3::audio;

namespace {

// STAND-IN: the loading music's own small mixer holds 8 instances and 256 commands. Settle: none needed; it plays
// one sound.
constexpr uint32_t kLoadingMusicInstances = 8;
constexpr uint32_t kLoadingMusicCommands = 256;

}

LoadingMusicPlayer::~LoadingMusicPlayer() {
	shutdown();
}

void LoadingMusicPlayer::request(
		Node *p_parent, std::shared_ptr<const bf3::core::Install> p_install, std::string p_level, double p_now_s) {
	if (requested_ || p_parent == nullptr || !p_install) {
		return;
	}
	requested_ = true;
	parent_ = p_parent;
	facts_.requested_s = p_now_s;
	worker_ = std::thread([this, install = std::move(p_install), level = std::move(p_level)]() {
		loaded_ = ba::load_loading_music(*install, level, 1);
		worker_done_.store(true, std::memory_order_release);
	});
}

void LoadingMusicPlayer::join() {
	if (worker_.joinable()) {
		worker_.join();
	}
}

void LoadingMusicPlayer::build(double p_now_s) {
	join();
	if (!loaded_) {
		facts_.error = loaded_.error().message;
		UtilityFunctions::print(to_godot("[audio] loading music: NOT LOADED (" + facts_.error + ")"));
		return;
	}
	assets_ = *loaded_;
	if (!assets_) {
		facts_.error = "the level names no loading music";
		UtilityFunctions::print(to_godot("[audio] loading music: none (" + facts_.error + ")"));
		return;
	}
	const String cfg = FileAccess::get_file_as_string("res://config/audio_tuning.cfg");
	bf3::core::Result<ba::AudioTuning> tuning = ba::parse_audio_tuning(to_std(cfg));
	if (!tuning) {
		facts_.error = "res://config/audio_tuning.cfg: " + tuning.error().message;
		UtilityFunctions::print(to_godot("[audio] loading music: NOT STARTED (" + facts_.error + ")"));
		return;
	}
	tuning_ = *tuning;
	ba::GameMixerSizes sizes = ba::game_mixer_sizes(tuning_, 0, kLoadingMusicInstances);
	ba::MixerConfig mc = ba::game_mixer_config(tuning_, sizes, kLoadingMusicCommands);
	ba::apply_mixer_a3(assets_->a3, mc);
	mc.mix_groups = assets_->groups;
	mixer_ = std::make_shared<ba::MixerCore>(mc);
	mixer_->record_cuts(true);
	mixer_->meter(true);
	if (!music_.start(*mixer_, assets_, tuning_)) {
		facts_.error = "the loading music did not start";
		UtilityFunctions::print(to_godot("[audio] loading music: NOT STARTED (" + facts_.error + ")"));
		mixer_.reset();
		return;
	}
	stream_.instantiate();
	stream_->set_mixer(mixer_);
	player_ = memnew(AudioStreamPlayer);
	player_->set_name("Bf3LoadingMusic");
	player_->set_bus("Master");
	player_->set_stream(stream_);
	parent_->add_child(player_);
	player_->play();
	const ba::LoadingMusicChoice &c = assets_->choice;
	facts_.started_s = p_now_s;
	facts_.config = c.config;
	facts_.wave = c.wave;
	facts_.wave_seconds = c.wave_seconds;
	facts_.amplitude = c.amplitude;
	char line[512];
	std::snprintf(line, sizeof(line),
			"[audio] loading music: %s started %.3f s after the load request (%s, %.3f s loop, amplitude %.2f, output "
			"%.1f dB on %s)",
			c.config.c_str(), p_now_s - facts_.requested_s, c.wave.c_str(), double(c.wave_seconds), double(c.amplitude),
			double(c.output_gain_db), std::string(bf3::core::audio::kMasterBusNames[size_t(c.bus)]).c_str());
	UtilityFunctions::print(line);
	if (!assets_->a3.notes.empty()) {
		UtilityFunctions::print(to_godot("[audio] loading music mixer: " + assets_->a3.notes));
	}
	if (ingame_) {
		entered_ingame(p_now_s);
	}
}

void LoadingMusicPlayer::update(double p_now_s) {
	if (!requested_) {
		return;
	}
	if (!assets_ && facts_.error.empty() && worker_done_.load(std::memory_order_acquire)) {
		build(p_now_s);
	}
	if (!mixer_) {
		return;
	}
	std::array<ba::MixerCutEvent, 64> batch;
	for (size_t n = mixer_->poll_cuts(batch); n > 0; n = mixer_->poll_cuts(batch)) {
		for (size_t i = 0; i < n; ++i) {
			music_.on_cut(batch[i]);
		}
	}
	if (!music_.playing() && facts_.finished_s < 0.0) {
		facts_.finished_s = p_now_s;
		const ba::MixerLevels levels = mixer_->levels();
		const size_t bus = size_t(bf3::core::audio::MasterBus::LoadingMusic);
		const double frames = double(levels.blocks) * double(ba::kBlockFrames) * 2.0;
		const double rms = frames > 0.0 ? std::sqrt(levels.bus_energy[bus] / frames) : 0.0;
		facts_.bus_rms_db = rms > 0.0 ? 20.0 * std::log10(rms) : -999.0;
		char line[320];
		std::snprintf(line, sizeof(line),
				"[audio] loading music: %s silent %.3f s after the stop (stop %.3f s after the load request); "
				"LoadingMusic bus rms %.1f dBFS over %llu blocks",
				facts_.config.c_str(), facts_.stop_s >= 0.0 ? p_now_s - facts_.stop_s : -1.0,
				facts_.stop_s >= 0.0 ? facts_.stop_s - facts_.requested_s : -1.0, facts_.bus_rms_db,
				(unsigned long long)levels.blocks);
		UtilityFunctions::print(line);
		shutdown();
	}
}

// INFERRED: the client's EnteredIngame is the end of the level load, when the loading screen goes. Settle: notes
// R13-SS-loading Checker Rule 3 (EnteredIngame = loading screen gone: unconfirmed).
void LoadingMusicPlayer::entered_ingame(double p_now_s) {
	ingame_ = true;
	if (!mixer_ || facts_.stop_s >= 0.0) {
		return;
	}
	if (music_.stop(*mixer_)) {
		facts_.stop_s = p_now_s;
		char line[256];
		std::snprintf(line, sizeof(line), "[audio] loading music: %s stopped %.3f s after the load request",
				facts_.config.c_str(), p_now_s - facts_.requested_s);
		UtilityFunctions::print(line);
	}
}

void LoadingMusicPlayer::shutdown() {
	join();
	if (player_ != nullptr) {
		Ref<AudioStreamPlayback> playback = player_->get_stream_playback();
		player_->stop();
		AudioServer::get_singleton()->lock();
		if (Bf3AudioPlayback *ours = Object::cast_to<Bf3AudioPlayback>(playback.ptr())) {
			ours->set_mixer(nullptr);
		}
		AudioServer::get_singleton()->unlock();
		if (Node *parent = player_->get_parent()) {
			parent->remove_child(player_);
		}
		player_->queue_free();
		player_ = nullptr;
	}
	if (stream_.is_valid()) {
		stream_->set_mixer(nullptr);
		stream_.unref();
	}
	mixer_.reset();
}

std::string LoadingMusicPlayer::report() const {
	char line[512];
	std::snprintf(line, sizeof(line),
			"[audio] loading music: %s, requested at %.3f s, started at %.3f s, stopped at %.3f s, silent at %.3f "
			"s%s%s",
			facts_.config.empty() ? "(none)" : facts_.config.c_str(), facts_.requested_s, facts_.started_s,
			facts_.stop_s, facts_.finished_s, facts_.error.empty() ? "" : "; ", facts_.error.c_str());
	return line;
}

}
