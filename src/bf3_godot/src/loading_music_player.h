#pragma once

#include "bf3/audio/audio_config.h"
#include "bf3/client_audio/loading_music.h"
#include "bf3/core/install.h"

#include <atomic>
#include <memory>
#include <string>
#include <thread>

#include <godot_cpp/classes/ref.hpp>

namespace godot {
class AudioStreamPlayer;
class Node;
}

namespace bf3::godot_side {

class Bf3AudioStream;

struct LoadingMusicFacts {
	double requested_s = -1.0;
	double started_s = -1.0;
	double stop_s = -1.0;
	double finished_s = -1.0;
	std::string config;
	std::string wave;
	float wave_seconds = 0.0f;
	float amplitude = 0.0f;
	double bus_rms_db = -999.0;
	std::string error;
};

class LoadingMusicPlayer {
public:
	LoadingMusicPlayer() = default;
	LoadingMusicPlayer(const LoadingMusicPlayer &) = delete;
	LoadingMusicPlayer &operator=(const LoadingMusicPlayer &) = delete;
	~LoadingMusicPlayer();

	void request(godot::Node *p_parent, std::shared_ptr<const bf3::core::Install> p_install, std::string p_level,
			double p_now_s);
	void update(double p_now_s);
	void entered_ingame(double p_now_s);
	void shutdown();

	bool requested() const { return requested_; }
	bool playing() const { return music_.playing(); }
	bf3::audio::MixerCore *mixer() const { return mixer_.get(); }
	const LoadingMusicFacts &facts() const { return facts_; }
	std::string report() const;

private:
	void build(double p_now_s);
	void join();

	godot::Node *parent_ = nullptr;
	bool requested_ = false;
	bool ingame_ = false;
	std::thread worker_;
	std::atomic<bool> worker_done_{ false };
	bf3::core::Result<std::shared_ptr<const bf3::audio::LoadingMusicAssets>> loaded_{
		std::shared_ptr<const bf3::audio::LoadingMusicAssets>()
	};
	std::shared_ptr<const bf3::audio::LoadingMusicAssets> assets_;
	bf3::audio::AudioTuning tuning_;
	std::shared_ptr<bf3::audio::MixerCore> mixer_;
	godot::Ref<Bf3AudioStream> stream_;
	godot::AudioStreamPlayer *player_ = nullptr;
	bf3::audio::LoadingMusic music_;
	LoadingMusicFacts facts_;
};

}
