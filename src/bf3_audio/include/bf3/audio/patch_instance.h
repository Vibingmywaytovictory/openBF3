#pragma once

#include "bf3/audio/audio_config.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace bf3::audio {

inline constexpr uint32_t kMaxEventsPerBlock = 32;
inline constexpr uint32_t kMaxBusChannels = 2;

using Vec3 = core::Vec3;
struct EmitterState {
	Vec3 position;
	Vec3 velocity;
	Vec3 forward{ 0.0f, 0.0f, 1.0f };
	float obstruction_scale = 1.0f;
};
struct ListenerState {
	Vec3 position;
	Vec3 velocity;
	Vec3 forward{ 0.0f, 0.0f, 1.0f };
	Vec3 up{ 0.0f, 1.0f, 0.0f };
	float occlusion = 0.0f;
};

float damping_ecut(float p_amount, float p_depth);

float damping_dcut(float p_distance, float p_depth);

struct BusBuffers {
	float *channels[size_t(core::audio::MasterBus::Unknown)][kMaxBusChannels] = {};
	uint32_t frames = 0;
	uint64_t first_frame = 0;
};

inline constexpr size_t kMaxTapVoices = 16;
inline constexpr size_t kMaxVoiceTaps = 4;
class VoiceTap {
public:
	virtual ~VoiceTap() = default;
	virtual void on_voices(const float *p_mono, uint32_t p_frames, uint64_t p_first_frame) = 0;
};

enum class SamplerTraceKind : uint8_t { Trigger, Step, Advance, Tail, End };
struct SamplerTraceEntry {
	uint64_t frame = 0;
	uint32_t node = 0;
	uint8_t slot = 0;
	uint16_t segment = 0;
	SamplerTraceKind kind = SamplerTraceKind::Trigger;
	float pitch = 1.0f;

	uint64_t prev_end = 0;
	core::audio::WaveId wave = core::audio::kNoWave;
	uint32_t variation = 0;
};

struct SamplerTrace {
	std::vector<SamplerTraceEntry> entries;
	uint32_t count = 0;
	uint64_t dropped = 0;
};

enum class GraphTraceKind : uint8_t { Event, Trigger, Release };
struct GraphTraceEntry {
	uint64_t frame = 0;
	uint32_t id = 0;
	GraphTraceKind kind = GraphTraceKind::Event;
};

struct GraphTrace {
	std::vector<GraphTraceEntry> entries;
	uint32_t count = 0;
	uint64_t dropped = 0;
};

struct ReleaseOverrun {
	uint32_t node = 0;
	uint8_t slot = 0;
	uint64_t release_frame = 0;
	uint64_t end_frame = UINT64_MAX;
	bool started_after = false;
};

struct ReleaseCounts {
	uint64_t checked = 0;
	uint64_t with_trigger = 0;
};

uint64_t release_cut_frames(const AudioTuning &p_tuning, uint32_t p_rate);

std::vector<ReleaseOverrun> release_overruns(const core::audio::SoundProgram &p_program, const SamplerTrace &p_samplers,
		const GraphTrace &p_graph, uint64_t p_cut_frames, ReleaseCounts *r_counts = nullptr);

struct SamplerSlotState {
	bool playing = false;
	core::audio::WaveId wave = core::audio::kNoWave;
	uint32_t variation = 0;
	uint16_t segment = 0;
	uint32_t frame_in_segment = 0;
	float pitch = 1.0f;
	float gain = 0.0f;
};

struct PatchHaptics {
	float shake_pitch = 0.0f, shake_roll = 0.0f, shake_yaw = 0.0f;
	float rumble_low = 0.0f, rumble_high = 0.0f;
};

struct PatchInstanceStats {
	uint64_t evaluations = 0;
	uint64_t deferred_events = 0;
	uint64_t starved_slots = 0;
	uint64_t decode_errors = 0;
	uint64_t sampler_triggers = 0;
	uint64_t unknown_inputs = 0;
	uint64_t slot_takeovers = 0;
	uint64_t takeover_cuts = 0;
	float takeover_cut_max = 0.0f;
	uint64_t held_triggers = 0;
	uint64_t pan_steps = 0;
	float pan_step_max = 0.0f;
	float out_peak = 0.0f;
};

struct HdrVoiceWindow {
	bool active = false;
	bool suspended = false;
	float top_db = 0.0f;
	float headroom_db = 0.0f;
	float overshoot_db = 0.0f;
	float compress_factor = 1.0f;
};

struct OutputReading {
	bool hdr = false;
	bool bypass_headroom = false;
	float level_db = 0.0f;
	float top_db = 0.0f;
	float send_gain_db = 0.0f;
	float measured_db = 0.0f;
};

struct VoiceCullInfo {
	float loudness_db = 0.0f;
	float direct_db = -std::numeric_limits<float>::infinity();
	float flagged_db = -std::numeric_limits<float>::infinity();
	bool hdr = false;
	double hdr_power = 0.0;
	float distance_m = 0.0f;
	Vec3 position;
	float relative_velocity = 0.0f;
	uint32_t voices = 0;
};

struct InstanceEdge {
	float edge = 0.0f;
	float head = 0.0f;
	uint64_t abrupt_gain = 0;
	float abrupt_gain_max = 0.0f;
};

class PatchInstance {
public:

	static core::Result<std::unique_ptr<PatchInstance>> create(std::shared_ptr<const core::audio::SoundProgram> p_program,
			std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning, uint64_t p_seed, uint32_t p_mix_rate);
	~PatchInstance();

	void set_parameter(uint32_t p_name_hash, float p_value);
	void post_event(uint32_t p_name_hash, uint32_t p_frame_in_block);
	void audio_update(float p_seconds, uint32_t p_frame_in_block);
	uint32_t coalesce_events();
	void set_mixer_value(uint32_t p_name_hash, float p_value);
	void set_geometry(const EmitterState &p_emitter, const ListenerState &p_listener);

	void process_block(BusBuffers &r_buses);

	void evaluate(double p_seconds);

	bool finished() const;

	float value(uint16_t p_register) const;
	std::span<const float> registers() const;

	float plugin_attribute(core::audio::SoundPluginRef p_plugin, uint8_t p_attribute) const;

	float crossfader_group_amplitude(uint32_t p_node, uint32_t p_group) const;
	std::span<const SamplerSlotState> sampler_slots(uint32_t p_node) const;

	float output_gain_db(uint32_t p_output) const;
	float output_distance_gain_db(uint32_t p_output) const;
	OutputReading output_reading(uint32_t p_output) const;
	PatchHaptics haptics() const;

	void override_plugin_attribute(core::audio::SoundPluginRef p_plugin, uint8_t p_attribute, std::optional<float> p_value);

	void set_voice_tap(std::span<const uint16_t> p_voices, VoiceTap *p_tap);
	void add_voice_tap(std::span<const uint16_t> p_voices, VoiceTap *p_tap);
	bool stop_seen() const;
	void set_sampler_trace(SamplerTrace *r_trace);
	void set_graph_trace(GraphTrace *r_trace);
	const core::audio::SoundProgram &program() const;
	const PatchInstanceStats &stats() const;
	void set_hdr_window(const HdrVoiceWindow &p_window);
	void set_instance_gain_db(float p_gain_db);
	void set_mix_group(float p_gain_db, float p_pitch);
	void set_occlusion(float p_occlusion);
	void set_metering(bool p_on);
	void reset_out_peak();
	VoiceCullInfo cull_info() const;

	InstanceEdge edge() const;

	void fade_to(float p_target, uint32_t p_frames);
	void set_fade(float p_level);
	bool fade_done() const;
	float fade_level() const;

	void set_loudness_outputs(std::span<const uint16_t> p_outputs);

	void skip_stop_event();

	PatchInstance(const PatchInstance &) = delete;
	PatchInstance &operator=(const PatchInstance &) = delete;

	struct State;

private:
	PatchInstance() = default;
	void render(uint64_t p_frame, uint32_t p_offset, uint32_t p_frames, BusBuffers &r_buses);
	std::unique_ptr<State> state_;
	mutable std::vector<SamplerSlotState> slot_views_;
};

}
