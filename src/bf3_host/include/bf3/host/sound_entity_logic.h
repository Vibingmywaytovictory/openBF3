#pragma once

#include "bf3/core/audio/sound_entity.h"
#include "bf3/core/math.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace bf3::host {

inline constexpr int32_t kSoundEntityEventActive = 0xEA9D6CD9;
inline constexpr int32_t kSoundEntityEventAborted = 0x47385838;
inline constexpr int32_t kSoundEntityEventBuffered = 0x3F99BD64;
inline constexpr int32_t kSoundEntityEventBuffer = static_cast<int32_t>(0xA02584C5u);

struct SoundEntityUpdate {
	std::array<float, 12> transform{ 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
	core::Vec3 position{ 0.0f, 0.0f, 0.0f };
	core::Vec3 velocity{ 0.0f, 0.0f, 0.0f };
	float dt = 0.0f;
};

class SoundEntityBackend {
public:
	virtual ~SoundEntityBackend() = default;
	virtual bool process_event(uint32_t p_hash) = 0;
	virtual bool is_active() const = 0;
	virtual void set_default_event(uint32_t p_hash) = 0;
	virtual void reset_play_state(bool p_suspended) = 0;
	// INFERRED: a running backend follows the handle's matched start/stop names through this hook, standing in for the
	// engine's backend play-state read. Settle: the backend play-state contract (notes R22-SS-vo Rule 2.1).
	virtual void set_play_state(bool p_active) = 0;
	virtual void update(const SoundEntityUpdate &p_update) = 0;
	virtual void release() = 0;
	virtual std::vector<uint32_t> take_events() = 0;
};

struct SoundEntityBackendResult {
	bool created = false;
	std::unique_ptr<SoundEntityBackend> backend;
};

class SoundEntityAudioSystem {
public:
	virtual ~SoundEntityAudioSystem() = default;
	virtual bool available() const = 0;
	virtual SoundEntityBackendResult make_backend(const core::audio::SoundEntityAsset &p_asset, const SoundEntityUpdate &p_initial) = 0;
};

class SoundEntityHandle {
public:
	SoundEntityHandle(const core::audio::SoundEntityAsset &p_asset, std::unique_ptr<SoundEntityBackend> p_backend);

	bool process_event(uint32_t p_hash);
	bool is_active() const;
	void set_default_event(uint32_t p_hash);
	void reset_play_state(bool p_suspended);
	void update(const SoundEntityUpdate &p_update);
	std::vector<uint32_t> take_events();
	void release();

	bool looping() const { return looping_; }
	uint32_t start_event() const { return start_event_; }
	uint32_t stop_event() const { return stop_event_; }
	uint32_t default_event() const { return default_event_; }
	bool start_pending() const { return start_pending_; }
	bool inactive() const { return inactive_; }
	bool has_backend() const { return backend_ != nullptr; }
	const std::vector<uint32_t> &element_events() const { return element_events_; }

private:
	bool looping_ = false;
	uint32_t start_event_ = 0;
	uint32_t stop_event_ = 0;
	uint32_t default_event_ = 0xffffffffu;
	bool start_pending_ = false;
	bool inactive_ = false;
	std::unique_ptr<SoundEntityBackend> backend_;
	std::vector<uint32_t> element_events_;
};

struct SoundEntityStats {
	uint32_t entities = 0;
	uint64_t handles_created = 0;
	uint64_t creation_failures = 0;
	uint64_t events = 0;
	uint64_t buffered_raised = 0;
	uint64_t active_raised = 0;
	uint64_t aborted_raised = 0;
	uint64_t releases = 0;
	uint64_t outputs = 0;
};

class SoundEntityRuntime {
public:
	struct Entry {
		uint32_t node = 0;
		core::audio::SoundEntityAsset asset;
		bool play_on_creation = false;
		std::array<float, 12> transform{ 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };
	};

	void init(std::vector<Entry> p_entries, SoundEntityAudioSystem *p_audio);
	void start();
	void event(uint32_t p_node, uint32_t p_event_hash);
	void set_transform(uint32_t p_node, const std::array<float, 12> &p_transform);
	void set_default_event_value(uint32_t p_node, int64_t p_value);
	void tick(float p_dt);
	void reset();

	std::function<void(uint32_t p_node, int32_t p_port)> raise;
	std::function<bool(uint32_t p_node)> audible;

	const SoundEntityStats &stats() const { return stats_; }
	bool handle_exists(uint32_t p_node) const;
	float timer_of(uint32_t p_node) const;
	bool buffered_flag_of(uint32_t p_node) const;
	bool pending_of(uint32_t p_node) const;
	const SoundEntityHandle *handle_of(uint32_t p_node) const;

private:
	struct State {
		Entry entry;
		std::optional<SoundEntityHandle> handle;
		float timer = -1.0f;
		bool buffered_flag = false;
		int64_t default_value = -1;
		int64_t last_default = -1;
		bool pending = false;
		bool has_previous = false;
		core::Vec3 previous_position{ 0.0f, 0.0f, 0.0f };
	};
	State *find(uint32_t p_node);
	const State *find(uint32_t p_node) const;
	SoundEntityUpdate update_for(const State &p_state, float p_dt) const;
	bool create_handle(State &r_state);
	void emit(uint32_t p_node, int32_t p_port);

	SoundEntityAudioSystem *audio_ = nullptr;
	std::vector<State> entities_;
	SoundEntityStats stats_;
};

}
