#pragma once

#include "bf3/core/audio/sound_entity.h"
#include "bf3/core/audio/vo_logic.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/logic_graph.h"
#include "bf3/core/result.h"
#include "bf3/host/sound_entity_logic.h"
#include "bf3/host/voice_over_logic.h"
#include "bf3/sim/logic/logic_runtime.h"
#include "bf3/sim/sim_types.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace bf3::core {
class EbxInstance;
}
namespace bf3::core::gameplay {
class LogicWorld;
}

namespace bf3::host {

struct LogicAudioStats {
	size_t sound_entities = 0;
	size_t sound_assets = 0;
	size_t sound_unresolved = 0;
	size_t voice_events = 0;
	size_t voice_entities = 0;
	size_t voice_unresolved = 0;
	size_t voice_assets = 0;
	size_t voice_asset_failures = 0;
};

class LogicAudio {
public:
	static core::Result<LogicAudio> bind(const core::EbxResolver &p_db, const core::gameplay::LogicGraph &p_graph,
			const core::EbxInstance *p_level_root, const core::gameplay::LogicWorld *p_world = nullptr);
	LogicAudio(LogicAudio &&) noexcept;
	LogicAudio &operator=(LogicAudio &&) noexcept;
	~LogicAudio();
	LogicAudio(const LogicAudio &) = delete;
	LogicAudio &operator=(const LogicAudio &) = delete;

	void restart();
	void set_sound_audio(SoundEntityAudioSystem *p_audio);
	void set_voice_playback(VoiceOverPlayback *p_playback);
	void set_local_actor(const VoActor &p_actor);
	void set_speaker_actor(const VoActor &p_actor);
	std::vector<std::pair<uint32_t, int32_t>> watch_ports() const;
	bool owns_node(uint32_t p_node) const;
	void event(uint32_t p_node, int32_t p_port, sim::Tick p_tick, sim::logic::LogicContext p_context = {});
	void tick(float p_dt, sim::logic::LogicRuntime *p_runtime);

	const LogicAudioStats &stats() const;
	SoundEntityRuntime &sound_entities();
	const SoundEntityRuntime &sound_entities() const;
	VoiceOverManager &voice_manager();
	const VoiceOverManager &voice_manager() const;
	VoiceOverEventRuntime &voice_entities();
	const VoiceOverEventRuntime &voice_entities() const;
	const std::vector<SoundEntityRuntime::Entry> &sound_entries() const;

private:
	struct Impl;
	explicit LogicAudio(std::unique_ptr<Impl> p_impl);
	std::unique_ptr<Impl> impl_;
};

}
