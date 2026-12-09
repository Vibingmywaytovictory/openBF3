#include "audio_shake_support.h"
#include "test_support.h"
#include "weapons_support.h"

#include "bf3/audio/audio_analysis.h"
#include "bf3/audio/audio_check.h"
#include "bf3/audio/audio_config.h"
#include "bf3/audio/audio_load.h"
#include "bf3/audio/flyby_audio.h"
#include "bf3/audio/game_audio_check.h"
#include "bf3/audio/impact_audio.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/patch_instance.h"
#include "bf3/audio/voice_cull.h"
#include "bf3/audio/wav_io.h"
#include "bf3/audio/weapon_audio.h"
#include "bf3/audio/weapon_sound.h"
#include "bf3/client_audio/game_audio_frame.h"
#include "bf3/client_audio/kit_audio.h"
#include "bf3/client_audio/soldier_audio.h"
#include "bf3/client_audio/sound_fate_ledger.h"
#include "bf3/core/audio/sound_ports.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/sound_stream.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/gameplay/material_grid.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/level/level.h"
#include "bf3/core/path_guard.h"
#include "bf3/core/util/text.h"
#include "bf3/fx/effect_compiler.h"
#include "bf3/fx/effect_library.h"
#include "bf3/fx/impact_table.h"
#include "bf3/fx/triggers.h"
#include "bf3/host/client_projectiles.h"
#include "bf3/host/client_session.h"
#include "bf3/host/client_wiring.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/kits.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/weapons/weapon_sim.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace bf3::core;
using namespace bf3::core::audio;
namespace cp = bf3::core::audio::port;
namespace ba = bf3::audio;
using bf3::test::shake_trace;
using bf3::test::ShakeTrace;
namespace host = bf3::host;
namespace present = bf3::present;
namespace sw = bf3::sim::weapons;
namespace sim = bf3::sim;
namespace net = bf3::net;
namespace tw = bf3::test::weapons;
using ba::SamplerTraceEntry;
using ba::SamplerTraceKind;

namespace {

void put_be24(std::vector<uint8_t> &r, uint32_t v) {
	r.push_back(uint8_t(v >> 16));
	r.push_back(uint8_t(v >> 8));
	r.push_back(uint8_t(v));
}
void put_be32(std::vector<uint8_t> &r, uint32_t v) {
	r.push_back(uint8_t(v >> 24));
	put_be24(r, v & 0xffffff);
}
void header_block(std::vector<uint8_t> &r, uint8_t p_codec, uint32_t p_channels, uint32_t p_rate, uint32_t p_frames) {
	r.push_back(0x48);
	put_be24(r, 12);
	r.push_back(p_codec);
	r.push_back(uint8_t(((p_channels - 1) << 2) | ((p_rate >> 16) & 3)));
	r.push_back(uint8_t(p_rate >> 8));
	r.push_back(uint8_t(p_rate));
	put_be32(r, p_frames);
}
std::vector<uint8_t> pcm_stream(const std::vector<int16_t> &p_samples, uint32_t p_channels, uint32_t p_rate) {
	std::vector<uint8_t> r;
	const uint32_t frames = uint32_t(p_samples.size() / p_channels);
	header_block(r, 2, p_channels, p_rate, frames);
	r.push_back(0x44);
	put_be24(r, uint32_t(8 + p_samples.size() * 2));
	put_be32(r, frames);
	for (int16_t s : p_samples) {
		r.push_back(uint8_t(uint16_t(s) >> 8));
		r.push_back(uint8_t(uint16_t(s)));
	}
	r.push_back(0x45);
	put_be24(r, 4);
	return r;
}

struct Builder {
	SoundProgram p;
	Builder() {
		p.name = "test";
	}
	uint16_t reg() {
		return uint16_t(p.registers++);
	}
	uint16_t input(uint32_t p_hash, bool p_event, float p_default = 0.0f) {
		const uint16_t r = reg();
		p.inputs.push_back(SoundInput{ p_hash, r, p_default, p_event });
		return r;
	}
	static SoundPort R(uint16_t p_reg) {
		return SoundPort{ p_reg, 0.0f };
	}
	static SoundPort C(float p_value) {
		return SoundPort{ kNoRegister, p_value };
	}
	SoundNode make(SoundNodeType p_type, uint8_t p_option, uint8_t p_flags) {
		const SoundNodeTypeInfo &info = sound_node_type_info(p_type);
		SoundNode n;
		n.type = p_type;
		n.option = p_option;
		n.flags = p_flags;
		n.ports_begin = uint32_t(p.ports.size());
		n.ports_count = uint16_t(info.ports.size() + cp::extra_ports(p_type));
		p.ports.resize(p.ports.size() + n.ports_count);
		n.floats_begin = uint32_t(p.floats.size());
		n.floats_count = uint16_t(info.floats.size());
		p.floats.resize(p.floats.size() + n.floats_count, 0.0f);
		return n;
	}
	uint32_t node(SoundNodeType p_type, uint8_t p_option = 0, uint8_t p_flags = 0) {
		SoundNode n = make(p_type, p_option, p_flags);
		n.children_begin = uint32_t(p.children.size());
		n.children_count = 0;
		p.nodes.push_back(n);
		return uint32_t(p.nodes.size() - 1);
	}
	void set(uint32_t p_node, uint32_t p_port, SoundPort p_value) {
		p.ports[p.nodes[p_node].ports_begin + p_port] = p_value;
	}
	void setf(uint32_t p_node, uint32_t p_index, float p_value) {
		p.floats[p.nodes[p_node].floats_begin + p_index] = p_value;
	}
	uint16_t sampler_voice() {
		SoundVoice v;
		v.stage = 0;
		v.plugins_begin = uint32_t(p.plugins.size());
		for (const char *id : { "SnP1", "Rsp0", "Pau0", "Gai0", "Sen0" }) {
			SoundVoicePlugin pl;
			pl.id = (uint32_t(uint8_t(id[0])) << 24) | (uint32_t(uint8_t(id[1])) << 16) | (uint32_t(uint8_t(id[2])) << 8) | uint32_t(uint8_t(id[3]));
			pl.channels = 1;
			if (std::strcmp(id, "Sen0") == 0) {
				pl.connection = uint16_t(p.connections.size());
				p.connections.push_back(SoundConnection{ true, 0, MasterBus::GameMixMain });
			}
			p.plugins.push_back(pl);
		}
		v.plugins_count = 5;
		p.voices.push_back(v);
		p.voice_order.push_back(uint16_t(p.voices.size() - 1));
		return uint16_t(p.voices.size() - 1);
	}
	uint32_t sampler(uint32_t p_slots, uint16_t p_wave, SamplerLoop p_loop, uint8_t p_flags = 0) {
		SoundNode n = make(SoundNodeType::Sampler, uint8_t(p_loop), p_flags);
		n.waves_begin = uint32_t(p.wave_refs.size());
		n.waves_count = 1;
		p.wave_refs.push_back(p_wave);
		n.plugins_begin = uint32_t(p.plugin_refs.size());
		n.plugins_count = uint16_t(p_slots * cp::kSamplerSlotPlugins);
		for (uint32_t s = 0; s < p_slots; ++s) {
			const uint16_t v = sampler_voice();
			for (uint16_t k = 0; k < 4; ++k) {
				p.plugin_refs.push_back(SoundPluginRef{ v, k });
			}
		}
		p.nodes.push_back(n);
		const uint32_t idx = uint32_t(p.nodes.size() - 1);
		setf(idx, cp::SmpBasePitch, 1.0f);
		set(idx, cp::SmpAmplitude, C(1.0f));
		set(idx, cp::SmpPitch, C(1.0f));
		return idx;
	}
	std::shared_ptr<const SoundProgram> build() {
		REQUIRE_MESSAGE(validate_sound_program(p).ok(), (validate_sound_program(p).ok() ? std::string() : validate_sound_program(p).error().message));
		return std::make_shared<SoundProgram>(p);
	}
};

struct TestWave {
	std::shared_ptr<const WaveBank> bank;
	Guid partition;
};

TestWave make_wave(uint32_t p_segments, uint32_t p_frames, int16_t p_first_loop, int16_t p_last_loop) {
	SoundWaveInfo w;
	w.name = "test_wave";
	static const uint8_t kPartition[16] = { 0x11, 0x11, 0x11, 0x11, 0x22, 0x22, 0x33, 0x33, 0x44, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55 };
	w.partition = Guid::from_bytes(kPartition);
	w.channels = 1;
	std::vector<uint8_t> chunk;
	WaveVariation var;
	var.chunk_index = 0;
	var.first_loop_segment = p_first_loop;
	var.last_loop_segment = p_last_loop;
	for (uint32_t s = 0; s < p_segments; ++s) {
		std::vector<int16_t> samples(p_frames, 0);
		samples[0] = int16_t(1000 * (s + 1));
		WaveSegment seg;
		seg.samples_offset = uint32_t(chunk.size());
		seg.length_seconds = float(p_frames) / 48000.0f;
		const std::vector<uint8_t> st = pcm_stream(samples, 1, 48000);
		chunk.insert(chunk.end(), st.begin(), st.end());
		var.segments.push_back(seg);
	}
	w.chunks.push_back(WaveChunkRef{ Guid{}, uint32_t(chunk.size()) });
	w.variations.push_back(var);
	std::vector<SoundWaveInfo> waves{ w };
	std::vector<std::vector<std::vector<uint8_t>>> bytes{ { chunk } };
	Result<std::shared_ptr<const WaveBank>> bank = WaveBank::from_memory(std::move(waves), std::move(bytes));
	REQUIRE_MESSAGE(bank.ok(), (bank.ok() ? std::string() : bank.error().message));
	return TestWave{ *bank, w.partition };
}

constexpr uint32_t kStepHash = 0x51e90001u;
constexpr uint32_t kStopHash = 0x57090001u;
constexpr uint32_t kEnableStepHash = 0xe5ab1e01u;
constexpr uint32_t kImpactStart = 0x1a9ac701u;
constexpr uint32_t kRate = 48000;
constexpr uint32_t kFramesPerTick = 800;
constexpr sw::SimTime kTick = sw::kTimeUnitsPerTick;
constexpr int64_t kBias = 2048;
constexpr uint32_t kIntervalFrames = 3600;
constexpr sw::SimTime kRenderDelay = 6 * kTick;

struct WeaponProgram {
	std::shared_ptr<const SoundProgram> program;
	uint16_t dist = 0, first_person = 0, enable_step = 0;
};
WeaponProgram weapon_program(const TestWave &w) {
	Builder b;
	WeaponProgram out;
	const uint16_t fire = b.input(ba::kHashFire, true), step = b.input(kStepHash, true), stop = b.input(kStopHash, true);
	out.enable_step = b.input(kEnableStepHash, false, 0.0f);
	out.first_person = b.input(ba::kHashIsFirstPerson, false, 0.0f);
	const uint16_t reload = b.input(ba::kHashReload, true);
	b.p.start_event = ba::kHashFire;
	b.p.stop_event = kStopHash;
	b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
	const uint32_t s = b.sampler(2, 0, SamplerLoop::Release);
	b.set(s, cp::SmpTrigger, Builder::R(fire));
	b.set(s, cp::SmpStep, Builder::R(step));
	b.set(s, cp::SmpRelease, Builder::R(stop));
	b.set(s, cp::SmpEnableStep, Builder::R(out.enable_step));
	const uint32_t r = b.sampler(1, 0, SamplerLoop::None);
	b.set(r, cp::SmpTrigger, Builder::R(reload));
	const uint32_t phys = b.node(SoundNodeType::Physics);
	out.dist = b.reg();
	b.set(phys, cp::PhysDistance, Builder::R(out.dist));
	out.program = b.build();
	return out;
}

std::shared_ptr<const SoundProgram> one_shot_program(const TestWave &w, uint32_t p_event, bool p_as_start) {
	Builder b;
	const uint16_t trig = b.input(p_event, true);
	b.input(kStopHash, true);
	if (p_as_start) {
		b.p.start_event = p_event;
	}
	b.p.stop_event = kStopHash;
	b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
	const uint32_t s = b.sampler(1, 0, SamplerLoop::None);
	b.set(s, cp::SmpTrigger, Builder::R(trig));
	return b.build();
}

enum Def : uint16_t { kAuto = 0, kSingle = 1, kKnife = 2, kNone = 3, kGrenade = 4, kAuto2 = 5 };

std::shared_ptr<ba::WeaponAudioTable> make_table(const TestWave &w, const WeaponProgram &p_weapon) {
	auto t = std::make_shared<ba::WeaponAudioTable>();
	t->defs.resize(6);
	const auto driver = [&](ba::WeaponAudioDef &d, ba::WeaponFireMode p_mode, double p_interval) {
		d.form = ba::WeaponAudioForm::Driver;
		d.patch = "test/weapon";
		d.program = p_weapon.program;
		d.fire_mode = p_mode;
		d.shot_interval_s = p_interval;
		d.has_reload = true;
		d.foley = ba::read_weapon_foley(*p_weapon.program);
		Result<ba::WeaponSoundBinding> b = ba::bind_weapon_sound(p_weapon.program, p_interval, kRate);
		REQUIRE(b.ok());
		d.binding = *b;
	};
	driver(t->defs[kAuto], ba::WeaponFireMode::Automatic, 0.075);
	driver(t->defs[kSingle], ba::WeaponFireMode::Single, 0.2);
	driver(t->defs[kAuto2], ba::WeaponFireMode::Automatic, 0.075);
	ba::WeaponAudioDef &knife = t->defs[kKnife];
	knife.form = ba::WeaponAudioForm::OneShot;
	knife.program = one_shot_program(w, ba::kHashMelee, false);
	knife.one_shot_event = ba::one_shot_event_of(*knife.program);
	ba::WeaponAudioDef &gren = t->defs[kGrenade];
	gren.form = ba::WeaponAudioForm::OneShot;
	gren.program = one_shot_program(w, ba::kHashFire, false);
	gren.one_shot_event = ba::one_shot_event_of(*gren.program);
	gren.explosion = one_shot_program(w, kImpactStart, true);
	t->defs[kNone].error = "no sound partition";
	t->compiled = 5;
	t->failed = 0;
	return t;
}

struct Seen {
	uint8_t slot = 0;
	uint64_t seed = 0;
	uint64_t first = 0;
	uint64_t stop = 0;
	bool up = false;
	float distance = -1.0f, first_person = -1.0f, enable_step = -1.0f;
	ba::SamplerTrace trace;
};

struct Recorder final : ba::WeaponAudioObserver {
	WeaponProgram weapon;
	std::deque<Seen> seen;
	void on_driver_instance(uint8_t p_slot, uint64_t p_seed, uint64_t p_first, ba::PatchInstance &r_instance) override {
		Seen &s = seen.emplace_back();
		s.slot = p_slot;
		s.seed = p_seed;
		s.first = p_first;
		s.trace.entries.resize(512);
		r_instance.set_sampler_trace(&s.trace);
		r_instance.evaluate(0.0);
		s.distance = r_instance.value(weapon.dist);
		s.first_person = r_instance.value(weapon.first_person);
		s.enable_step = r_instance.value(weapon.enable_step);
	}
	void on_trigger_up(uint8_t p_slot, uint64_t p_seed, uint64_t p_stop) override {
		for (auto it = seen.rbegin(); it != seen.rend(); ++it) {
			if (it->slot == p_slot && it->seed == p_seed && !it->up) {
				it->up = true;
				it->stop = p_stop;
				return;
			}
		}
		FAIL("trigger up without an instance");
	}
	size_t of(uint8_t p_slot) const {
		return size_t(std::count_if(seen.begin(), seen.end(), [&](const Seen &s) { return s.slot == p_slot; }));
	}
};

struct Capture final : ba::MixTap {
	std::vector<float> samples;
	void on_block(const float *p, uint32_t p_frames, uint64_t) override {
		samples.insert(samples.end(), p, p + size_t(p_frames) * 2);
	}
};

std::vector<SamplerTraceEntry> entries(const ba::SamplerTrace &p_trace) {
	return std::vector<SamplerTraceEntry>(p_trace.entries.begin(), p_trace.entries.begin() + std::min<size_t>(p_trace.count, p_trace.entries.size()));
}
std::vector<uint64_t> frames_of(const ba::SamplerTrace &p_trace, SamplerTraceKind p_kind) {
	std::vector<uint64_t> out;
	for (const SamplerTraceEntry &e : entries(p_trace)) {
		if (e.kind == p_kind) {
			out.push_back(e.frame);
		}
	}
	return out;
}

struct Rig {
	TestWave wave = make_wave(5, 6000, 1, 3);
	WeaponProgram weapon = weapon_program(wave);
	std::shared_ptr<ba::WeaponAudioTable> table = make_table(wave, weapon);
	Recorder recorder;
	Capture capture;
	std::unique_ptr<ba::MixerCore> mixer;
	std::unique_ptr<ba::OneShotPool> pool;
	std::unique_ptr<ba::SimMixerClock> clock;
	std::unique_ptr<ba::WeaponAudioRouter> router;
	std::unique_ptr<ba::ImpactAudio> impacts;
	ba::ListenerState listener;
	sw::SimTime predicted = 1000 * kTick, render = 994 * kTick;
	present::PresentJoin join = present::PresentJoin::Untracked;
	sw::SimTime first_snapshot = 0;
	uint64_t clock_at_events = 0;
	std::vector<float> buffer = std::vector<float>(size_t(kFramesPerTick) * 2);

	explicit Rig(ba::WeaponAudioConfig p_config = {}, uint32_t p_pool = ba::GameMixerSizes{}.one_shots) {
		recorder.weapon = weapon;
		ba::MixerConfig mc;
		mc.max_instances = ba::GameMixerSizes{}.instances;
		mc.command_capacity = 8192;
		mixer = std::make_unique<ba::MixerCore>(mc);
		mixer->set_tap(&capture);
		pool = std::make_unique<ba::OneShotPool>(p_pool);
		ba::SimMixerClockConfig cc;
		cc.bias_frames = kBias;
		clock = std::make_unique<ba::SimMixerClock>(*mixer, cc);
		router = std::make_unique<ba::WeaponAudioRouter>(*mixer, table, wave.bank, ba::AudioTuning{}, *pool, p_config);
		router->set_observer(&recorder);
		router->set_own_slot(0);
		std::vector<std::pair<std::string, std::shared_ptr<const SoundProgram>>> ps{ { "impact/concrete", one_shot_program(wave, kImpactStart, true) } };
		impacts = std::make_unique<ba::ImpactAudio>(*mixer, ba::ImpactSoundCache::from_programs(ps), wave.bank, ba::AudioTuning{}, *pool);
	}
	~Rig() {
		router.reset();
		impacts.reset();
	}

	uint64_t expect(sw::SimTime p_time, host::PresentTimeline p_tl) const {
		const sw::SimTime now = p_tl == host::PresentTimeline::Predicted ? predicted : render;
		return uint64_t(int64_t(clock_at_events) + (p_time - now) / 1250 + kBias);
	}
	void begin() {
		host::PresentClock now;
		now.predicted_valid = now.render_valid = true;
		now.predicted = predicted;
		now.render = render;
		now.join = join;
		now.first_snapshot = first_snapshot;
		clock->set_now(now);
		router->set_listener(listener);
		impacts->set_listener(listener);
		clock_at_events = mixer->clock();
	}
	void frame(std::span<const host::PresentEvent> p_events = {}, std::span<const host::PresentedSoldier> p_soldiers = {},
			std::span<const host::PresentedOtherWeapon> p_weapons = {}, std::span<const ba::MuzzlePoint> p_muzzles = {},
			const std::vector<host::PresentedOtherWeapon> *p_newest = nullptr) {
		begin();
		if (p_newest != nullptr) {
			router->set_others_newest(*p_newest, sw::SimTime((render + kRenderDelay) / kTick + 1) * kTick);
		}
		router->on_events(p_events, *clock);
		router->on_others(p_soldiers, p_weapons, p_muzzles, *clock);
		end();
	}
	void end() {
		router->update(0);
		mixer->mix(buffer.data(), kFramesPerTick);
		predicted += kTick;
		render += kTick;
	}
	void idle(int p_frames) {
		for (int i = 0; i < p_frames; ++i) {
			frame();
		}
	}
};

host::PresentEvent own_shot(uint16_t p_def, uint32_t p_id, sw::SimTime p_time) {
	host::PresentEvent e;
	e.kind = host::PresentKind::OwnShot;
	e.timeline = host::PresentTimeline::Predicted;
	e.slot = 0;
	e.def = p_def;
	e.id = p_id;
	e.time = p_time;
	return e;
}

host::PresentEvent remote_shot(uint8_t p_slot, uint16_t p_def, uint32_t p_id, sw::SimTime p_time, const ba::Vec3 &p_pos) {
	host::PresentEvent e;
	e.kind = host::PresentKind::RemoteShot;
	e.timeline = host::PresentTimeline::Render;
	e.slot = p_slot;
	e.def = p_def;
	e.id = p_id;
	e.time = p_time;
	e.pos[0] = p_pos.x;
	e.pos[1] = p_pos.y;
	e.pos[2] = p_pos.z;
	return e;
}

struct Shooter {
	uint8_t slot = 5;
	uint8_t generation = 1;
	uint16_t def = kAuto;
	ba::Vec3 feet{ 0.0f, 0.0f, 50.0f };
	float yaw = 3.14159265f;
	std::vector<sw::SimTime> shots;
	std::vector<uint32_t> ids;
	std::vector<bool> delivered;
	std::vector<bool> sent;
	uint8_t reload_seq = 0;
	static uint32_t tick_of(sw::SimTime p_t) {
		return uint32_t(p_t / kTick);
	}
	bool shots_in_tick(uint32_t p_tick) const {
		return std::any_of(shots.begin(), shots.end(), [&](sw::SimTime t) { return tick_of(t) == p_tick; });
	}
	uint8_t burst_seq_at(uint32_t p_tick) const {
		uint32_t n = 0;
		uint32_t prev = std::numeric_limits<uint32_t>::max();
		for (sw::SimTime t : shots) {
			const uint32_t k = tick_of(t);
			if (k > p_tick || k == prev) {
				continue;
			}
			if (prev == std::numeric_limits<uint32_t>::max() || k != prev + 1 || !shots_in_tick(k - 1)) {
				++n;
			}
			prev = k;
		}
		return uint8_t(n & 0x0F);
	}
	bool firing_at(uint32_t p_sample) const {
		return std::any_of(shots.begin(), shots.end(), [&](sw::SimTime t) { return tick_of(t) + 2 > p_sample && tick_of(t) <= p_sample; });
	}
	void burst(sw::SimTime p_first, uint32_t p_first_id, uint32_t p_rounds, double p_interval_s = 0.075) {
		for (uint32_t k = 0; k < p_rounds; ++k) {
			shots.push_back(p_first + sw::SimTime(std::llround(double(k) * p_interval_s * double(sw::kTimeUnitsPerSecond))));
			ids.push_back(p_first_id + k);
			delivered.push_back(true);
			sent.push_back(false);
		}
	}
	ba::Vec3 eye() const {
		return { feet.x, feet.y + 1.6f, feet.z };
	}

	void events(sw::SimTime p_render, std::vector<host::PresentEvent> &r_out) {
		for (size_t i = 0; i < shots.size(); ++i) {
			if (!sent[i] && tick_of(shots[i]) <= tick_of(p_render + kRenderDelay)) {
				sent[i] = true;
				if (delivered[i]) {
					r_out.push_back(remote_shot(slot, def, ids[i], shots[i], eye()));
				}
			}
		}
	}
	host::PresentedSoldier soldier() const {
		host::PresentedSoldier s;
		s.slot = slot;
		s.generation = generation;
		s.position = { feet.x, feet.y, feet.z };
		s.yaw = yaw;
		s.eye_height = 1.6f;
		return s;
	}
	host::PresentedOtherWeapon weapon(sw::SimTime p_render) const {
		host::PresentedOtherWeapon w;
		w.valid = true;
		w.slot = slot;
		w.generation = generation;
		w.def = def;
		const uint32_t sample = (tick_of(p_render) / 2) * 2;
		w.sample_tick = sample;
		w.firing = firing_at(sample);
		w.burst_seq = burst_seq_at(sample);
		w.reload_seq = reload_seq;
		return w;
	}
};

void run(Rig &r, std::vector<Shooter> &p_shooters, int p_frames, std::span<const ba::MuzzlePoint> p_muzzles = {}, bool p_newest = true) {
	for (int f = 0; f < p_frames; ++f) {
		std::vector<host::PresentEvent> ev;
		std::vector<host::PresentedSoldier> soldiers;
		std::vector<host::PresentedOtherWeapon> weapons, newest;
		for (Shooter &s : p_shooters) {
			s.events(r.render, ev);
			soldiers.push_back(s.soldier());
			weapons.push_back(s.weapon(r.render));
			newest.push_back(s.weapon(r.render + kRenderDelay));
		}
		r.frame(ev, soldiers, weapons, p_muzzles, p_newest ? &newest : nullptr);
	}
}

void check_grid(const Seen &p_seen, uint32_t p_rounds, uint32_t p_interval_frames = kIntervalFrames) {
	const std::vector<uint64_t> trig = frames_of(p_seen.trace, SamplerTraceKind::Trigger);
	const std::vector<uint64_t> steps = frames_of(p_seen.trace, SamplerTraceKind::Step);
	REQUIRE(trig.size() >= 1);
	CHECK(trig[0] == p_seen.first);
	REQUIRE(steps.size() == p_rounds - 1);
	for (uint32_t k = 1; k < p_rounds; ++k) {
		CHECK_MESSAGE(steps[k - 1] == p_seen.first + uint64_t(k) * p_interval_frames, "round ", k);
	}
}

}

TEST_SUITE("audio-router") {
	TEST_CASE("SimMixerClock: the two timelines, the latency, the bias, late clamps, hostile times") {
		ba::MixerCore mixer(ba::MixerConfig{});
		std::vector<float> buf(2 * 4096);
		mixer.mix(buf.data(), 4096);
		ba::SimMixerClock clock(mixer, ba::SimMixerClockConfig{ kRate, 0 });
		host::PresentClock now;
		now.predicted_valid = now.render_valid = true;
		now.predicted = 100 * kTick;
		now.render = 90 * kTick;
		clock.set_now(now);
		const uint64_t heard = 4096 - mixer.output_delay_frames();
		CHECK(clock.heard_frame() == heard);
		CHECK(clock.frame_of(0, host::PresentTimeline::Immediate) == mixer.earliest_frame());
		CHECK(clock.late() == 0);

		CHECK(clock.frame_of(now.render + sw::kTimeUnitsPerSecond / 2, host::PresentTimeline::Render) == heard + 24000);
		CHECK(clock.frame_of(now.predicted + sw::kTimeUnitsPerSecond / 2, host::PresentTimeline::Predicted) ==
				heard + 24000);

		CHECK(clock.frame_of(100 * kTick + sw::kTimeUnitsPerSecond, host::PresentTimeline::Render) -
						clock.frame_of(100 * kTick + sw::kTimeUnitsPerSecond, host::PresentTimeline::Predicted) ==
				8000);

		clock.set_output_latency_frames(1000);
		CHECK(clock.heard_frame() == heard - 1000);
		CHECK(clock.frame_of(now.render + sw::kTimeUnitsPerSecond, host::PresentTimeline::Render) ==
				heard - 1000 + 48000);
		clock.set_output_latency_frames(100000);
		CHECK(clock.heard_frame() == 0);
		clock.set_output_latency_frames(0);

		clock.set_bias_frames(2048);
		CHECK(clock.bias_frames() == 2048);
		CHECK(clock.frame_of(now.predicted, host::PresentTimeline::Predicted) == heard + 2048);
		clock.set_bias_frames(0);

		CHECK(clock.frame_of(now.predicted - sw::kTimeUnitsPerSecond, host::PresentTimeline::Predicted) == mixer.earliest_frame());
		CHECK(clock.late() == 1);
		CHECK(clock.max_late_frames() == mixer.earliest_frame() + 48000 - heard);

		host::PresentClock half = now;
		half.render_valid = false;
		clock.set_now(half);
		CHECK(clock.frame_of(now.render, host::PresentTimeline::Render) == mixer.earliest_frame());
		CHECK(clock.late() == 2);
		clock.set_now(now);

		CHECK(clock.frame_of(std::numeric_limits<sw::SimTime>::max(), host::PresentTimeline::Render) > mixer.earliest_frame());
		CHECK(clock.frame_of(std::numeric_limits<sw::SimTime>::min(), host::PresentTimeline::Render) == mixer.earliest_frame());
		CHECK(clock.late() == 3);
		CHECK(clock.rate() == kRate);
		CHECK(clock.earliest_frame() == mixer.earliest_frame());
	}

	TEST_CASE("own shots: one 1p burst per trigger hold on the shot-index grid; trigger up, a gap and a def change end it") {
		Rig r;

		const sw::SimTime t0 = r.predicted + 3 * kTick / 10;
		std::vector<sw::SimTime> times;
		for (uint32_t k = 0; k < 10; ++k) {
			times.push_back(t0 + sw::SimTime(k) * 4500000);
		}
		r.router->set_own_trigger(true);
		size_t next = 0;
		uint64_t expected_first = 0;
		for (int f = 0; f < 60; ++f) {
			std::vector<host::PresentEvent> ev;
			while (next < times.size() && times[next] <= r.predicted + kTick) {
				ev.push_back(own_shot(kAuto, 40 + uint32_t(next), times[next]));
				++next;
			}
			if (next == times.size() && f > 0 && ev.empty()) {
				r.router->set_own_trigger(false);
			}
			r.begin();
			if (!ev.empty() && ev.front().id == 40) {
				expected_first = r.expect(t0, host::PresentTimeline::Predicted);
			}
			r.router->on_events(ev, *r.clock);
			r.end();
		}
		REQUIRE(r.recorder.seen.size() == 1);
		const Seen &s = r.recorder.seen[0];
		CHECK(s.first == expected_first);
		CHECK(s.first_person == 1.0f);
		CHECK(s.enable_step == 1.0f);
		CHECK(s.distance == doctest::Approx(0.0f));
		CHECK(s.seed == ba::sound_seed(0, 0));
		check_grid(s, 10);
		REQUIRE(s.up);
		CHECK(s.stop == s.first + 9 * kIntervalFrames + kIntervalFrames / 2);

		CHECK(!frames_of(s.trace, SamplerTraceKind::Tail).empty());
		const ba::WeaponAudioStats &st = r.router->stats();
		CHECK(st.bursts == 1);
		CHECK(st.own_bursts == 1);
		CHECK(st.rounds == 9);
		CHECK(st.event_rounds == 10);
		CHECK(st.trigger_ups == 1);
		CHECK(st.weapon_voices == 0);
		CHECK(r.clock->late() == 0);
		CHECK(r.mixer->stats().late_commands.load() == 0);

		Rig q;
		const sw::SimTime a = q.predicted + kTick;
		std::vector<host::PresentEvent> plan;
		for (uint32_t k = 0; k < 3; ++k) {
			plan.push_back(own_shot(kAuto, 10 + k, a + sw::SimTime(k) * 4500000));
		}
		for (uint32_t k = 0; k < 3; ++k) {
			plan.push_back(own_shot(kAuto, 13 + k, a + sw::SimTime(12 + k) * 4500000));
		}
		for (uint32_t k = 0; k < 2; ++k) {
			plan.push_back(own_shot(kAuto2, 16 + k, a + sw::SimTime(15 + k) * 4500000));
		}
		size_t i = 0;
		for (int f = 0; f < 150; ++f) {
			std::vector<host::PresentEvent> ev;
			while (i < plan.size() && plan[i].time <= q.predicted) {
				ev.push_back(plan[i++]);
			}
			q.frame(ev);
		}
		REQUIRE(q.recorder.seen.size() == 3);
		CHECK(q.recorder.seen[0].seed == ba::sound_seed(0, 0));
		CHECK(q.recorder.seen[1].seed == ba::sound_seed(0, 1));
		CHECK(q.recorder.seen[2].seed == ba::sound_seed(0, 2));
		for (const Seen &s2 : q.recorder.seen) {
			CHECK(s2.up);
		}
		check_grid(q.recorder.seen[0], 3);
		check_grid(q.recorder.seen[1], 3);
		check_grid(q.recorder.seen[2], 2);
		CHECK(q.router->stats().trigger_ups == 3);

		Rig fc;
		fc.router->set_own_first_person(false);
		fc.frame(std::vector<host::PresentEvent>{ own_shot(kAuto, 1, fc.predicted) });
		fc.idle(20);
		REQUIRE(fc.recorder.seen.size() == 1);
		CHECK(fc.recorder.seen[0].first_person == 0.0f);
	}

	TEST_CASE("own single fire: one burst per shot, released at once, EnableStep 0, each shot joining the instance the "
			  "last one still sounds on") {
		Rig r;
		std::vector<host::PresentEvent> plan;
		for (uint32_t k = 0; k < 3; ++k) {
			plan.push_back(own_shot(kSingle, 7 + k, r.predicted + sw::SimTime(k) * 12 * kTick));
		}
		size_t i = 0;
		for (int f = 0; f < 80; ++f) {
			std::vector<host::PresentEvent> ev;
			while (i < plan.size() && plan[i].time <= r.predicted) {
				ev.push_back(plan[i++]);
			}
			r.frame(ev);
		}
		REQUIRE(r.recorder.seen.size() == 3);
		for (const Seen &s : r.recorder.seen) {
			CHECK(s.up);
			CHECK(s.enable_step == 0.0f);
			CHECK(s.stop == s.first + 1);
		}
		const std::vector<uint64_t> triggers = frames_of(r.recorder.seen[0].trace, SamplerTraceKind::Trigger);
		REQUIRE(triggers.size() == 3);
		for (size_t k = 0; k < 3; ++k) {
			CHECK(triggers[k] == r.recorder.seen[k].first);
		}
		CHECK(frames_of(r.recorder.seen[1].trace, SamplerTraceKind::Trigger).empty());
		CHECK(frames_of(r.recorder.seen[2].trace, SamplerTraceKind::Trigger).empty());
		CHECK(r.router->stats().joins == 2);
		CHECK(r.router->stats().rounds == 0);
		CHECK(r.router->stats().weapon_voices == 0);
	}

	TEST_CASE(
			"slot sounds: a slot's accessory sound plays its def's shots with that entry's patch and binding, and only "
			"for that def") {
		Rig r;
		r.router->set_slot_sound(0, kAuto, kSingle);
		std::vector<host::PresentEvent> plan;
		for (uint32_t k = 0; k < 3; ++k) {
			plan.push_back(own_shot(kAuto, 7 + k, r.predicted + sw::SimTime(k) * 12 * kTick));
		}
		plan.push_back(own_shot(kAuto2, 10, r.predicted + 40 * kTick));
		size_t i = 0;
		for (int f = 0; f < 100; ++f) {
			std::vector<host::PresentEvent> ev;
			while (i < plan.size() && plan[i].time <= r.predicted) {
				ev.push_back(plan[i++]);
			}
			r.frame(ev);
		}
		REQUIRE(r.recorder.seen.size() == 4);
		for (size_t k = 0; k < 3; ++k) {
			CHECK(r.recorder.seen[k].enable_step == 0.0f);
			CHECK(r.recorder.seen[k].stop == r.recorder.seen[k].first + 1);
		}
		CHECK(r.recorder.seen[3].enable_step == 1.0f);
		CHECK(r.router->stats().accessory_sounds == 3);
		r.router->set_slot_sound(0, kAuto, kAuto);
		r.frame(std::vector<host::PresentEvent>{ own_shot(kAuto, 20, r.predicted) });
		r.idle(20);
		REQUIRE(r.recorder.seen.size() == 5);
		CHECK(r.recorder.seen[4].enable_step == 1.0f);
		CHECK(r.router->stats().accessory_sounds == 3);
	}

	TEST_CASE("vehicles: a RemoteShot flagged kVehicle plays for the gunner's own slot too, and from the shot's own "
			  "origin, not from the seated soldier the slot tracks") {
		Rig r;
		const ba::Vec3 at_rifle{ 0.0f, 1.6f, 10.0f };
		host::PresentEvent rifle = remote_shot(0, kSingle, 1, r.render, at_rifle);
		r.frame(std::span<const host::PresentEvent>(&rifle, 1));
		r.idle(4);
		CHECK(r.recorder.seen.empty());

		host::PresentEvent own_cannon = remote_shot(0, kSingle, 2, r.render, { 0.0f, 2.0f, 30.0f });
		own_cannon.flags = uint8_t(host::present_flags::kVehicle);
		r.frame(std::span<const host::PresentEvent>(&own_cannon, 1));
		r.idle(4);
		REQUIRE(r.recorder.seen.size() == 1);
		CHECK(r.recorder.seen[0].slot == 0);
		CHECK(r.recorder.seen[0].distance == doctest::Approx(std::sqrt(2.0 * 2.0 + 30.0 * 30.0)).epsilon(1e-4));

		Shooter seated;
		seated.def = kSingle;
		const std::vector<host::PresentedSoldier> soldiers{ seated.soldier() };
		r.frame({}, soldiers, std::vector<host::PresentedOtherWeapon>{ seated.weapon(r.render) });
		host::PresentEvent cannon = remote_shot(seated.slot, kSingle, 7, r.render, { 40.0f, 3.0f, 0.0f });
		cannon.flags = uint8_t(host::present_flags::kVehicle);
		r.frame(std::span<const host::PresentEvent>(&cannon, 1), soldiers,
				std::vector<host::PresentedOtherWeapon>{ seated.weapon(r.render) });
		r.frame({}, soldiers, std::vector<host::PresentedOtherWeapon>{ seated.weapon(r.render) });
		host::PresentEvent shot = remote_shot(seated.slot, kSingle, 8, r.render, { 40.0f, 3.0f, 0.0f });
		r.frame(std::span<const host::PresentEvent>(&shot, 1), soldiers,
				std::vector<host::PresentedOtherWeapon>{ seated.weapon(r.render) });
		r.idle(4);
		REQUIRE(r.recorder.seen.size() == 3);
		CHECK(r.recorder.seen[1].slot == seated.slot);
		CHECK(r.recorder.seen[1].distance == doctest::Approx(std::sqrt(40.0 * 40.0 + 3.0 * 3.0)).epsilon(1e-4));
		CHECK(r.recorder.seen[2].slot == seated.slot);
		CHECK(r.recorder.seen[2].distance == doctest::Approx(std::sqrt(1.6 * 1.6 + 49.5 * 49.5)).epsilon(1e-4));
	}
	TEST_CASE("others: RemoteShots start the burst on its frame and place its rounds, the records keep it, the hold ends it") {
		Rig r;
		std::vector<Shooter> shooters(1);
		Shooter &sh = shooters[0];
		const sw::SimTime t0 = r.render + 20 * kTick + kTick / 4;
		sh.burst(t0, 300, 10);
		run(r, shooters, 120);
		REQUIRE(r.recorder.seen.size() == 1);
		const Seen &s = r.recorder.seen[0];
		CHECK(s.slot == 5);
		CHECK(s.first_person == 0.0f);
		CHECK(s.enable_step == 1.0f);

		CHECK(s.distance == doctest::Approx(std::sqrt(1.6 * 1.6 + 49.5 * 49.5)).epsilon(1e-4));

		CHECK(s.seed == ba::sound_seed(5, sh.burst_seq_at(Shooter::tick_of(t0))));
		check_grid(s, 10);
		REQUIRE(s.up);
		CHECK(s.stop == s.first + 9 * kIntervalFrames + kIntervalFrames / 2);
		const ba::WeaponAudioStats &st = r.router->stats();
		CHECK(st.bursts == 1);
		CHECK(st.event_rounds == 10);
		CHECK(st.state_rounds == 0);
		CHECK(r.clock->late() == 0);

		Rig q;
		std::vector<Shooter> lossy(1);
		lossy[0].burst(q.render + 20 * kTick, 50, 10);
		for (size_t k : { 2u, 6u, 9u }) {
			lossy[0].delivered[k] = false;
		}
		run(q, lossy, 120);
		REQUIRE(q.recorder.seen.size() == 1);
		check_grid(q.recorder.seen[0], 10);
		CHECK(q.router->stats().state_rounds == 3);
		CHECK(q.recorder.seen[0].up);

		Rig late;
		std::vector<Shooter> plain(1);
		plain[0].burst(late.render + 20 * kTick, 50, 10);
		run(late, plain, 120, {}, false);
		REQUIRE(late.recorder.seen.size() == 1);
		check_grid(late.recorder.seen[0], 10);
		CHECK(late.recorder.seen[0].stop > late.recorder.seen[0].first + 9 * kIntervalFrames + kIntervalFrames / 2);

		Rig z;
		std::vector<Shooter> silent(1);
		silent[0].burst(z.render + 20 * kTick, 80, 10);
		std::fill(silent[0].delivered.begin(), silent[0].delivered.end(), false);
		run(z, silent, 120);
		REQUIRE(z.recorder.seen.size() == 1);
		CHECK(z.recorder.seen[0].up);
		CHECK(z.router->stats().state_rounds >= 8);
		CHECK(z.recorder.seen[0].seed == ba::sound_seed(5, silent[0].burst_seq_at(Shooter::tick_of(silent[0].shots[0]) + 1)));

		Rig d;
		std::vector<Shooter> two(1);
		two[0].burst(d.render + 20 * kTick, 10, 5);
		two[0].burst(d.render + 80 * kTick, 15, 5);
		run(d, two, 160);
		CHECK(d.recorder.seen.size() == 2);
		CHECK(d.recorder.seen[0].seed != d.recorder.seen[1].seed);
		for (const Seen &x : d.recorder.seen) {
			CHECK(x.up);
			check_grid(x, 5);
		}

		Rig sg;
		std::vector<Shooter> single(1);
		single[0].def = kSingle;
		single[0].burst(sg.render + 20 * kTick, 1, 5, 0.2);
		run(sg, single, 160);
		CHECK(sg.recorder.seen.size() == 5);
		CHECK(sg.router->stats().bursts == 5);
		CHECK(sg.router->stats().state_rounds == 0);
		for (size_t i = 0; i < sg.recorder.seen.size(); ++i) {
			CHECK(sg.recorder.seen[i].up);
			if (i > 0) {

				const int64_t gap = int64_t(sg.recorder.seen[i].first) - int64_t(sg.recorder.seen[i - 1].first);
				CHECK(std::llabs(gap - 9600) <= int64_t(ba::kBlockFrames));
			}
		}
		Rig k;
		std::vector<Shooter> dead(1);
		dead[0].burst(k.render + 10 * kTick, 1, 30);
		run(k, dead, 30);
		host::PresentEvent death;
		death.kind = host::PresentKind::Death;
		death.timeline = host::PresentTimeline::Render;
		death.aux = 5;
		k.frame(std::vector<host::PresentEvent>{ death });
		REQUIRE(k.recorder.seen.size() == 1);
		CHECK(k.recorder.seen[0].up);
	}

	TEST_CASE("late join: a burst held across the join plays once from its post-join rounds; pre-join rounds, "
			  "detonations and impacts request nothing") {
		Rig r;
		r.join = present::PresentJoin::Joined;
		r.first_snapshot = r.render;
		std::vector<Shooter> shooters(1);
		shooters[0].burst(r.render - 60 * kTick, 500, 30);
		const size_t before = size_t(std::count_if(shooters[0].shots.begin(), shooters[0].shots.end(),
				[&](sw::SimTime t) { return t < r.first_snapshot; }));
		REQUIRE(before > 10);
		host::PresentEvent boom;
		boom.kind = host::PresentKind::Detonation;
		boom.timeline = host::PresentTimeline::Render;
		boom.def = kGrenade;
		boom.slot = 6;
		boom.time = r.render - 2 * kTick;
		boom.pos[2] = 20.0f;
		r.frame(std::vector<host::PresentEvent>{ boom });
		ba::ImpactSoundRequest hit;
		hit.patch = "impact/concrete";
		hit.position = { 0.0f, 0.0f, 10.0f };
		hit.time = r.first_snapshot - kTick;
		hit.timeline = host::PresentTimeline::Render;
		r.begin();
		r.impacts->play_impact(hit, *r.clock);
		r.end();
		run(r, shooters, 120);
		const ba::WeaponAudioStats &st = r.router->stats();
		CHECK(st.stale_dropped == before + 1);
		CHECK(st.detonations == 0);
		CHECK(st.one_shots == 0);
		CHECK(r.impacts->stats().stale_dropped == 1);
		CHECK(r.impacts->stats().impacts == 0);
		CHECK(r.clock->late() == 0);
		REQUIRE(r.recorder.seen.size() == 1);
		CHECK(r.recorder.seen[0].up);
		CHECK(st.bursts == 1);
		CHECK(st.event_rounds + st.state_rounds > 0);

		Rig w;
		w.join = present::PresentJoin::Waiting;
		std::vector<Shooter> lobby(1);
		lobby[0].burst(w.render + 2 * kTick, 50, 5);
		run(w, lobby, 3, {}, false);
		CHECK(w.router->stats().stale_dropped > 0);
		CHECK(w.router->stats().event_rounds == 0);
		CHECK(w.clock->late() == 0);
	}

	TEST_CASE("trace: two clients at other render times and listeners record the same burst, one-shot and detonation "
			  "seeds") {
		std::array<std::vector<std::string>, 2> rows;
		for (size_t c = 0; c < rows.size(); ++c) {
			Rig r;
			r.render += sw::SimTime(c) * 5 * kTick;
			r.listener.position = { c == 0 ? 0.0f : 12.0f, 0.0f, c == 0 ? 0.0f : 30.0f };
			r.router->set_trace(true);
			const sw::SimTime t0 = 1020 * kTick;
			std::vector<Shooter> shooters(1);
			shooters[0].burst(t0, 300, 10);
			shooters[0].burst(t0 + 60 * kTick, 310, 6);
			host::PresentEvent knife = remote_shot(6, kKnife, 9, t0 + 3 * kTick, { 0.0f, 1.6f, 5.0f });
			host::PresentEvent boom;
			boom.kind = host::PresentKind::Detonation;
			boom.timeline = host::PresentTimeline::Render;
			boom.def = kGrenade;
			boom.slot = 6;
			boom.id = 4;
			boom.time = t0 + kTick;
			boom.pos[2] = 20.0f;
			r.frame(std::vector<host::PresentEvent>{ knife, boom });
			run(r, shooters, 160);
			std::vector<ba::WeaponSoundStart> starts;
			r.router->take_starts(starts);
			for (const ba::WeaponSoundStart &st : starts) {
				rows[c].push_back(ba::weapon_sound_trace_row(st));
			}
			std::vector<ba::WeaponSoundStart> again;
			r.router->take_starts(again);
			CHECK(again.empty());
			CHECK(r.router->stats().trace_dropped == 0);
			REQUIRE(r.recorder.seen.size() == 2);
			CHECK(std::count_if(starts.begin(), starts.end(),
						  [&](const ba::WeaponSoundStart &st) { return st.seed == r.recorder.seen[0].seed; }) == 1);
		}
		std::sort(rows[0].begin(), rows[0].end());
		std::sort(rows[1].begin(), rows[1].end());
		CHECK(rows[0].size() == 4);
		CHECK(rows[0] == rows[1]);
		CHECK(std::any_of(rows[0].begin(), rows[0].end(),
				[](const std::string &r) { return r.rfind("RemoteOneShot,6,", 0) == 0; }));
		CHECK(std::any_of(
				rows[0].begin(), rows[0].end(), [](const std::string &r) { return r.rfind("Detonation,6,", 0) == 0; }));
		MESSAGE(ba::kWeaponSoundTraceHeader << ": " << rows[0].front());
	}

	TEST_CASE("others by distance: the crowd muzzle, the cull past max distance, the listener re-send") {
		Rig r;
		std::vector<Shooter> shooters(2);
		shooters[0].slot = 3;
		shooters[0].feet = { 0.0f, 0.0f, 100.0f };
		shooters[0].burst(r.render + 20 * kTick, 1, 4);
		shooters[1].slot = 4;
		shooters[1].feet = { 0.0f, 0.0f, 1200.0f };
		shooters[1].burst(r.render + 20 * kTick, 1, 4);
		std::vector<ba::MuzzlePoint> muzzles(2);
		muzzles[0].valid = true;
		muzzles[0].position = { 3.0f, 1.2f, 99.0f };
		run(r, shooters, 26, muzzles);
		REQUIRE(r.recorder.seen.size() == 1);
		CHECK(r.recorder.seen[0].slot == 3);
		CHECK(r.recorder.seen[0].distance == doctest::Approx(std::sqrt(9.0 + 1.44 + 99.0 * 99.0)).epsilon(1e-4));
		CHECK(r.router->stats().culled >= 1);

		const uint32_t live = r.router->stats().weapon_voices;
		REQUIRE(live == 1);
		const uint64_t before = r.router->stats().emitter_updates;
		r.listener.position = { 0.0f, 0.0f, 10.0f };
		run(r, shooters, 1, muzzles);
		CHECK(r.router->stats().emitter_updates >= before + live);
		run(r, shooters, 60, muzzles);
		CHECK(r.recorder.seen[0].up);
	}

	TEST_CASE("a released burst's tail keeps following its shooter, and not a new soldier in the slot") {
		Rig r;
		std::vector<Shooter> shooters(1);
		shooters[0].slot = 3;
		shooters[0].feet = { 0.0f, 0.0f, 20.0f };
		shooters[0].burst(r.render + 20 * kTick, 1, 4);
		int frames = 0;
		while (frames < 200 && (r.recorder.seen.empty() || !r.recorder.seen[0].up)) {
			run(r, shooters, 1);
			++frames;
		}
		REQUIRE(r.recorder.seen.size() == 1);
		REQUIRE(r.recorder.seen[0].up);
		REQUIRE(r.router->stats().weapon_voices == 1);
		uint64_t before = r.router->stats().emitter_updates;
		shooters[0].feet = { 6.0f, 0.0f, 20.0f };
		run(r, shooters, 1);
		REQUIRE(r.router->stats().weapon_voices == 1);
		CHECK(r.router->stats().emitter_updates == before + 1);
		before = r.router->stats().emitter_updates;
		shooters[0].generation = 2;
		shooters[0].feet = { -30.0f, 0.0f, 5.0f };
		run(r, shooters, 1);
		REQUIRE(r.router->stats().weapon_voices == 1);
		CHECK(r.router->stats().emitter_updates == before);
	}

	TEST_CASE("reloads and one-shots: own OwnTimed, others' reload_seq, knife Melee, the M67 detonation") {
		Rig r;
		host::PresentEvent reload;
		reload.kind = host::PresentKind::OwnTimed;
		reload.timeline = host::PresentTimeline::Predicted;
		reload.def = kAuto;
		reload.id = sw::weapon_events::kReloadStarted;
		reload.time = r.predicted;
		host::PresentEvent knife = own_shot(kKnife, 3, r.predicted);
		host::PresentEvent other_knife = remote_shot(6, kKnife, 9, r.render + 3 * kTick, { 0.0f, 1.6f, 5.0f });
		host::PresentEvent boom;
		boom.kind = host::PresentKind::Detonation;
		boom.timeline = host::PresentTimeline::Render;
		boom.def = kGrenade;
		boom.slot = 6;
		boom.time = r.render + kTick;
		boom.pos[2] = 20.0f;
		host::PresentEvent none = own_shot(kNone, 1, r.predicted);
		r.frame(std::vector<host::PresentEvent>{ reload, knife, other_knife, boom, none });
		std::vector<Shooter> shooters(1);
		shooters[0].slot = 6;
		run(r, shooters, 2);
		shooters[0].reload_seq = 1;
		run(r, shooters, 2);
		const ba::WeaponAudioStats &st = r.router->stats();
		CHECK(st.reloads == 2);
		CHECK(st.detonations == 1);
		CHECK(st.one_shots == 5);
		CHECK(st.unbound_defs == 1);
		CHECK(st.bursts == 0);
		CHECK(r.pool->started() == 5);
		CHECK(ba::one_shot_event_of(*r.table->defs[kKnife].program) == ba::kHashMelee);
		CHECK(ba::one_shot_event_of(*r.table->defs[kGrenade].program) == ba::kHashFire);
		CHECK(ba::one_shot_event_of(*r.table->defs[kGrenade].explosion) == kImpactStart);

		r.idle(int(ba::kOneShotStopAfterSeconds * 60.0) + 30);
		CHECK(std::any_of(r.capture.samples.begin(), r.capture.samples.end(), [](float v) { return v != 0.0f; }));
		CHECK(r.pool->live() == 0);
	}

	TEST_CASE("one-shots of one emitter join its sounding instance of the patch; detonations never join") {
		Rig r;
		r.mixer->record_cuts(true);
		std::vector<host::PresentEvent> plan;
		for (uint32_t k = 0; k < 3; ++k) {
			plan.push_back(own_shot(kKnife, 30 + k, r.predicted + sw::SimTime(k) * 6 * kTick));
			plan.push_back(
					remote_shot(6, kKnife, 40 + k, r.render + sw::SimTime(3 + 6 * k) * kTick, { 0.0f, 1.6f, 5.0f }));
			host::PresentEvent boom;
			boom.kind = host::PresentKind::Detonation;
			boom.timeline = host::PresentTimeline::Render;
			boom.def = kGrenade;
			boom.slot = 6;
			boom.id = 50 + k;
			boom.time = r.render + sw::SimTime(2 + 6 * k) * kTick;
			boom.pos[2] = 20.0f;
			plan.push_back(boom);
		}
		std::vector<ba::MixerCutEvent> cuts;
		size_t i = 0;
		for (int f = 0; f < 40; ++f) {
			std::vector<host::PresentEvent> ev;
			while (i < plan.size()) {
				const host::PresentEvent &e = plan[i];
				const sw::SimTime now = e.timeline == host::PresentTimeline::Predicted ? r.predicted : r.render;
				if (e.time > now + 2 * kTick) {
					break;
				}
				ev.push_back(plan[i++]);
			}
			r.frame(ev);
			std::array<ba::MixerCutEvent, 256> batch;
			for (size_t n = r.mixer->poll_cuts(batch); n > 0; n = r.mixer->poll_cuts(batch)) {
				cuts.insert(cuts.end(), batch.begin(), batch.begin() + std::ptrdiff_t(n));
			}
		}
		REQUIRE(i == plan.size());
		const ba::WeaponAudioStats &st = r.router->stats();
		CHECK(st.one_shots == 9);
		CHECK(st.detonations == 3);
		CHECK(r.pool->join_requests() == 4);
		CHECK(std::count_if(cuts.begin(), cuts.end(),
					  [](const ba::MixerCutEvent &e) { return e.kind == ba::MixerCutKind::Join; }) == 4);
		CHECK(r.mixer->stats().starved_voices.load() == 0);
		r.idle(int(ba::kOneShotForgetSeconds * 60.0) + 60);
		CHECK(r.pool->live() == 0);
		CHECK(r.pool->forgotten() == 0);
	}

	TEST_CASE("sound fate ledger: categories from the weapon table, every fate and drop reason, a full table") {
		auto table = std::make_shared<ba::WeaponAudioTable>();
		table->defs.resize(3);
		auto named = [](std::string p_name) {
			auto p = std::make_shared<SoundProgram>();
			p->name = std::move(p_name);
			return std::shared_ptr<const SoundProgram>(p);
		};
		table->defs[0].program = named("sound/weapons/handheld/m16a3/weapon_assaultrifle_m16a4_02");
		table->defs[1].program = named("sound/weapons/handheld/m67/m67");
		table->defs[1].explosion = named("sound/explosions/handgrenade/explosion_handgrenade");
		table->defs[1].explosive = true;
		table->defs[2].program = named("sound/weapons/handheld/m320/weapon_m320");
		table->defs[2].explosion = named("sound/explosions/m320/explosion_m320");
		ba::SoundCategoryTable cats;
		cats.add_weapons(*table);
		CHECK(cats.category("sound/weapons/handheld/m67/m67", "", 20.0f) == ba::SoundCategory::Explosion);
		CHECK(cats.category("sound/explosions/handgrenade/explosion_handgrenade", "", 20.0f) ==
				ba::SoundCategory::Explosion);
		CHECK(cats.category("sound/weapons/handheld/m16a3/weapon_assaultrifle_m16a4_02", "", 20.0f) ==
				ba::SoundCategory::BotGun);
		CHECK(cats.category("sound/weapons/handheld/m16a3/weapon_assaultrifle_m16a4_02", "", 0.0f) ==
				ba::SoundCategory::OwnGun);
		CHECK(cats.category("sound/bullet_craft/bullet_impacts/concrete", "", 3.0f) ==
				ba::SoundCategory::ImpactSurface);
		CHECK(cats.category("sound/bullet_craft/bullet_impacts/soldier_body", "", 3.0f) ==
				ba::SoundCategory::ImpactSoldier);
		CHECK(cats.category("sound/weapons/handheld/other/unknown", "", 3.0f) == ba::SoundCategory::Other);
		CHECK(cats.category("sound/weapons/handheld/m320/weapon_m320", "", 20.0f) == ba::SoundCategory::BotGun);
		CHECK(cats.category("sound/explosions/m320/explosion_m320", "", 20.0f) == ba::SoundCategory::Explosion);
		CHECK(cats.category("SOUND/BULLET_CRAFT/BULLET_IMPACTS/SOLDIER_BODY", "", 3.0f) ==
				ba::SoundCategory::ImpactSoldier);

		ba::SoundFateLedger ledger(64);
		ledger.set_categories(&cats);
		const auto ev = [&](ba::MixerCutKind p_kind, ba::InstanceHandle p_handle, uint8_t p_reason = 0,
								uint32_t p_count = 0) {
			ba::MixerCutEvent e;
			e.kind = p_kind;
			e.handle = p_handle;
			e.reason = p_reason;
			e.count = p_count;
			e.distance_m = 20.0f;
			std::snprintf(
					e.program, sizeof(e.program), "%s", "sound/weapons/handheld/m16a3/weapon_assaultrifle_m16a4_02");
			ledger.note(e, "");
		};
		using K = ba::MixerCutKind;
		const uint8_t cap = uint8_t(ba::CullVerdict::Cap), pre = uint8_t(ba::CullVerdict::Precull),
					  scope = uint8_t(ba::CullVerdict::Scope), pending = uint8_t(ba::CullVerdict::Pending);
		for (ba::InstanceHandle h = 1; h <= 12; ++h) {
			ev(K::Request, h);
		}
		ev(K::Start, 1);
		ev(K::Finish, 1);
		ev(K::Cull, 2, pre);
		ev(K::Cull, 3, cap);
		ev(K::Park, 4, cap);
		ev(K::Resume, 4);
		ev(K::Finish, 4);
		ev(K::Refused, 5);
		ev(K::Start, 6);
		ev(K::Kill, 6);
		ev(K::Start, 8);
		ev(K::Join, 8, 0, 9);
		ev(K::Park, 10, scope);
		ev(K::Cull, 10, pending);
		ev(K::Start, 11);
		ev(K::Coalesce, 11, 0, 3);
		ev(K::Coalesce, 11, 0, 2);
		ev(K::Cull, 12, scope);
		ev(K::Finish, 99);
		const ba::SoundFateTotals t = ledger.totals();
		const ba::SoundFateCounts &c = t.categories[size_t(ba::SoundCategory::BotGun)];
		CHECK(c.requested == 12);
		CHECK(c.started == 6);
		CHECK(c.finished == 2);
		CHECK(c.joined == 1);
		CHECK(c.data_drops == 3);
		CHECK(c.other_drops == 6);
		CHECK(c.reasons[size_t(ba::SoundDropReason::BelowWindow)] == 1);
		CHECK(c.reasons[size_t(ba::SoundDropReason::Scope)] == 1);
		CHECK(c.reasons[size_t(ba::SoundDropReason::VoiceCap)] == 1);
		CHECK(c.reasons[size_t(ba::SoundDropReason::ParkedAtVoiceCap)] == 1);
		CHECK(c.reasons[size_t(ba::SoundDropReason::StoppedParkedByData)] == 1);
		CHECK(c.reasons[size_t(ba::SoundDropReason::Refused)] == 1);
		CHECK(c.reasons[size_t(ba::SoundDropReason::Killed)] == 1);
		CHECK(c.reasons[size_t(ba::SoundDropReason::CoalescedEvents)] == 5);
		CHECK(c.reasons[size_t(ba::SoundDropReason::NeverStarted)] == 1);
		CHECK(t.other_drops() == 6);
		CHECK(t.data_drops() == 3);
		CHECK(ledger.untracked() == 1);
		CHECK(ledger.format(t).find("6 outside the data's rules, 3 by the data's rules, of 12 requested, 6 started") !=
				std::string::npos);
		ba::MixerCutEvent late;
		late.kind = K::Request;
		late.handle = 50;
		late.frame = 1000;
		ledger.note(late, "");
		CHECK(ledger.totals(1500, 1000).other_drops() == 6);
		CHECK(ledger.totals(2000, 1000).other_drops() == 7);
		CHECK(ledger.totals().other_drops() == 7);

		ba::SoundFateLedger small(1);
		small.set_categories(&cats);
		for (ba::InstanceHandle h = 16; h <= 16 * 9; h += 16) {
			ba::MixerCutEvent e;
			e.kind = K::Request;
			e.handle = h;
			small.note(e, "");
		}
		CHECK(small.overflows() == 1);
		ba::MixerCutEvent fin;
		fin.kind = K::Finish;
		fin.handle = 32;
		small.note(fin, "");
		for (ba::InstanceHandle h : { 48u, 64u, 128u }) {
			ba::MixerCutEvent s;
			s.kind = K::Start;
			s.handle = h;
			small.note(s, "");
		}
		CHECK(small.untracked() == 0);
		CHECK(small.totals().categories[size_t(ba::SoundCategory::Other)].started == 3);
		ba::SoundFateLedger aging(1);
		for (ba::InstanceHandle h = 1; h <= 8; ++h) {
			ba::MixerCutEvent e;
			e.kind = K::Request;
			e.handle = h;
			aging.note(e, "");
		}
		ba::MixerCutEvent fresh;
		fresh.kind = K::Request;
		fresh.handle = 9;
		fresh.frame = ba::kSoundFateForgetFrames + 1;
		aging.note(fresh, "");
		CHECK(aging.expired() == 8);
		CHECK(aging.overflows() == 0);
		CHECK(aging.totals().requested() == 9);
		CHECK(aging.format(aging.totals()).find("8 requests forgotten") != std::string::npos);

		ba::SoundFateLedger held(64);
		const auto hev = [&](ba::MixerCutKind p_kind, ba::InstanceHandle p_handle, uint8_t p_reason = 0) {
			ba::MixerCutEvent e;
			e.kind = p_kind;
			e.handle = p_handle;
			e.reason = p_reason;
			held.note(e, "");
		};
		for (ba::InstanceHandle h = 1; h <= 4; ++h) {
			hev(K::Request, h);
			hev(K::Park, h, pre);
		}
		hev(K::Cull, 2, pending);
		hev(K::Start, 3);
		hev(K::Finish, 3);
		hev(K::Start, 4);
		hev(K::Park, 4, pre);
		const ba::SoundFateTotals ht = held.totals();
		CHECK(ht.held() == 1);
		CHECK(ht.cancelled() == 1);
		CHECK(ht.data_drops() == 1);
		CHECK(ht.started() == 2);
		CHECK(ht.other_drops() == 0);
		CHECK(ht.categories[size_t(ba::SoundCategory::Other)].reasons[size_t(ba::SoundDropReason::ParkedByData)] == 1);
		CHECK(held.format(ht).find(
					  "0 outside the data's rules, 1 by the data's rules, of 4 requested, 2 started; not dropped: 1 "
					  "loops held unstarted below the window, 1 stopped by their owner before they started") !=
				std::string::npos);
	}

	TEST_CASE("voice limit: running bursts are never stolen, the farthest released tail is, the rest are culled") {
		ba::WeaponAudioConfig cfg;
		cfg.max_weapon_voices = 3;
		Rig r(cfg, 2);
		std::vector<Shooter> s(4);
		for (uint8_t i = 0; i < 4; ++i) {
			s[i].slot = uint8_t(10 + i);
			s[i].feet = { 0.0f, 0.0f, 20.0f + 20.0f * float(i) };
		}

		for (uint8_t i = 0; i < 3; ++i) {
			s[i].burst(r.render + 10 * kTick, 1, i == 1 ? 3 : 40);
		}
		s[3].burst(r.render + 14 * kTick, 1, 1);
		run(r, s, 30);
		CHECK(r.recorder.of(13) == 0);
		CHECK(r.router->stats().culled >= 1);

		s[3].burst(r.render + 8 * kTick, 10, 3);
		run(r, s, 20);
		CHECK(r.router->stats().stolen == 1);
		CHECK(r.recorder.of(13) == 1);
		CHECK(r.router->stats().peak_weapon_voices == 3);
		run(r, s, 120);

		std::vector<host::PresentEvent> knives;
		for (uint32_t k = 0; k < 3; ++k) {
			knives.push_back(own_shot(kKnife, 100 + k, r.predicted));
		}
		r.frame(knives);
		CHECK(r.pool->stolen() == 1);
		CHECK(r.pool->peak() == 2);
		CHECK(r.router->stats().mixer_refusals == 0);
		CHECK(r.mixer->stats().starved_voices.load() == 0);
	}

	TEST_CASE("impacts and effect sounds: known patches at their frame, unknown counted, out of earshot dropped, stop by key") {
		Rig r;
		r.begin();
		ba::ImpactSoundRequest hit;
		hit.patch = "impact/concrete";
		hit.position = { 0.0f, 0.0f, 10.0f };
		hit.seed = 77;
		hit.time = r.render + 2 * kTick;
		hit.timeline = host::PresentTimeline::Render;
		r.impacts->play_impact(hit, *r.clock);
		ba::ImpactSoundRequest unknown = hit;
		unknown.patch = "impact/none";
		r.impacts->play_impact(unknown, *r.clock);
		ba::ImpactSoundRequest far = hit;
		far.position = { 0.0f, 0.0f, 900.0f };
		r.impacts->play_impact(far, *r.clock);
		ba::ImpactSoundRequest nan = hit;
		nan.position.x = std::numeric_limits<float>::quiet_NaN();
		r.impacts->play_impact(nan, *r.clock);
		ba::EffectSoundRequest fx;
		fx.patch = "impact/concrete";
		fx.effect = (uint64_t(7) << 32) | 1;
		fx.component = 2;
		fx.position = { 1.0f, 0.0f, 1.0f };
		r.impacts->on_effect_sound(fx, *r.clock);
		r.end();
		r.idle(2);
		r.begin();
		ba::EffectSoundRequest stop = fx;
		stop.start = false;
		r.impacts->on_effect_sound(stop, *r.clock);
		r.impacts->on_effect_sound(stop, *r.clock);
		r.end();
		r.idle(int(ba::kOneShotStopAfterSeconds * 60.0) + 30);
		const ba::ImpactAudioStats &st = r.impacts->stats();
		CHECK(st.impacts == 1);
		CHECK(st.unknown_patches == 1);
		CHECK(st.effect_sounds == 1);
		CHECK(st.effect_stops == 1);
		CHECK(st.refused == 0);
		CHECK(r.pool->live() == 0);
		CHECK(std::any_of(r.capture.samples.begin(), r.capture.samples.end(), [](float v) { return v != 0.0f; }));

		std::vector<std::pair<std::string, std::shared_ptr<const SoundProgram>>> ps{ { "b", r.weapon.program }, { "a", r.weapon.program }, { "", r.weapon.program },
			{ "c", nullptr } };
		std::shared_ptr<const ba::ImpactSoundCache> cache = ba::ImpactSoundCache::from_programs(ps);
		CHECK(cache->compiled() == 2);
		CHECK(cache->programs().size() == 2);
		CHECK(cache->find("a") != nullptr);
		CHECK(cache->find("c") == nullptr);
	}

	TEST_CASE("fly-bys: one start per bullet inside the radius, none outside, none under the speed, none past a wall") {
		Rig r;
		constexpr uint64_t kMatch = 0x5eed;
		std::vector<ba::FlyBySound> sounds(2);
		sounds[0] = ba::FlyBySound{ one_shot_program(r.wave, kImpactStart, true), 15.0f, 20.0f };
		auto bullet = [&](uint8_t p_slot, uint32_t p_shot, uint8_t p_pellet, uint16_t p_def, float p_x, float p_z,
							  float p_speed) {
			host::PresentedBullet b;
			b.slot = p_slot;
			b.shot_index = p_shot;
			b.pellet = p_pellet;
			b.def = p_def;
			b.origin = { p_x, 0.0f, -300.0f };
			b.position = { p_x, 0.0f, p_z };
			b.speed = p_speed;
			b.spawn_time = r.render - 30 * kTick;
			b.time = b.spawn_time +
					sw::SimTime(std::llround(double(p_z + 300.0f) / double(p_speed) * double(sw::kTimeUnitsPerSecond)));
			return b;
		};
		{
			ba::FlyByAudio fb(*r.mixer, sounds, r.wave.bank, ba::AudioTuning{}, *r.pool);
			const uint64_t started = r.pool->started();
			for (float z = -295.0f; z <= 295.0f; z += 10.0f) {
				const std::vector<host::PresentedBullet> frame{ bullet(3, 10, 0, 0, 4.0f, z, 600.0f),
					bullet(3, 11, 0, 0, 3.0f, z, 600.0f), bullet(3, 11, 1, 0, -3.0f, z, 600.0f),
					bullet(4, 12, 0, 0, 16.0f, z, 600.0f), bullet(4, 13, 0, 0, 2.0f, z, 10.0f),
					bullet(4, 14, 0, 1, 1.0f, z, 600.0f), bullet(4, 15, 0, 9, 1.0f, z, 600.0f) };
				for (int twice = 0; twice < 2; ++twice) {
					r.begin();
					fb.set_listener(r.listener);
					fb.on_bullets(frame, kMatch, *r.clock);
					r.end();
				}
			}
			for (int k = 0; k < 4; ++k) {
				host::PresentedBullet away = bullet(6, 30, 0, 0, 0.0f, 5.0f + 10.0f * float(k), 600.0f);
				away.origin = { 0.0f, 0.0f, 5.0f };
				host::PresentedBullet across = bullet(6, 31, 0, 0, 10.0f * float(k), 4.0f, 600.0f);
				across.origin = { 0.0f, 0.0f, 4.0f };
				const std::vector<host::PresentedBullet> near_shooter{ away, across };
				r.begin();
				fb.set_listener(r.listener);
				fb.on_bullets(near_shooter, kMatch, *r.clock);
				r.end();
			}
			host::PresentedBullet ended = bullet(5, 20, 0, 0, 5.0f, 40.0f, 600.0f);
			ended.origin = { 5.0f, 0.0f, -50.0f };
			ended.ended = true;
			host::PresentedBullet wild = ended;
			wild.shot_index = 21;
			wild.position[0] = std::numeric_limits<float>::quiet_NaN();
			const std::vector<host::PresentedBullet> last{ ended, wild };
			r.begin();
			fb.on_bullets(last, kMatch, *r.clock);
			r.end();
			r.idle(2);
			const ba::FlyByAudioStats &st = fb.stats();
			CHECK(st.starts == 4);
			CHECK(r.pool->started() - started == 4);
			CHECK(st.bullets == 8);
			CHECK(st.receding == 2);
			CHECK(st.slow == 1);
			CHECK(st.silent == 2);
			CHECK(st.refused == 0);
			CHECK(st.untracked == 0);
			CHECK(st.farthest_start_m == doctest::Approx(5.0f));
			CHECK(std::any_of(r.capture.samples.begin(), r.capture.samples.end(), [](float v) { return v != 0.0f; }));
			CHECK(ba::closest_fraction({ 0, 0, 0 }, { 0, 0, 10 }, { 3, 0, 4 }) == doctest::Approx(0.4f));
			CHECK(ba::closest_fraction({ 0, 0, 0 }, { 0, 0, 0 }, { 3, 0, 4 }) == 0.0f);
		}

		const std::shared_ptr<const sw::WeaponTable> table = tw::synthetic_table();
		const uint16_t rifle = tw::id_of(*table, "weapons/m16a4/u_m16a4");
		std::vector<ba::FlyBySound> rifle_sounds(table->defs.size());
		rifle_sounds[rifle] = sounds[0];
		const std::shared_ptr<const gameplay::CapsulePoseTable> capsules = tw::unit_capsule_table();
		struct Flown {
			uint64_t starts = 0;
			float farthest_m = 0.0f;
			size_t ended_publishes = 0;
			float ended_z = 0.0f;
			uint64_t unpresented = 0;
			uint64_t receding = 0;
		};
		const auto fly = [&](const sim::CollisionWorld &p_world) {
			Rig q;
			q.listener.position = { 24.0f, 1.6f, 100.0f };
			host::ClientProjectilesConfig pc;
			pc.own_slot = 0;
			Result<std::unique_ptr<host::ClientProjectiles>> made =
					host::ClientProjectiles::create(table, capsules, kMatch, pc);
			REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
			ba::FlyByAudio fb(*q.mixer, rifle_sounds, q.wave.bank, ba::AudioTuning{}, *q.pool);
			const sw::SimTime at = q.render + 2 * kTick;
			const auto shot = [&](uint32_t p_index, float p_x, float p_dx) {
				net::RemoteShot s;
				s.slot = 5;
				s.shot_index = p_index;
				s.def = rifle;
				s.time = at;
				s.origin = { p_x, 1.6f, 0.0f };
				const float n = std::sqrt(p_dx * p_dx + 1.0f);
				s.direction = { p_dx / n, 0.0f, 1.0f / n };
				s.aim = s.direction;
				return s;
			};
			(*made)->queue_remote(shot(1, 28.0f, 0.0f));
			(*made)->queue_remote(shot(2, 45.0f, 0.0f));
			(*made)->queue_remote(shot(3, 17.0f, 0.045f));
			net::RemoteShot behind = shot(4, 24.0f, 0.0f);
			behind.origin[2] = 105.0f;
			(*made)->queue_remote(behind);
			auto ring = std::make_unique<host::PresentationEvents>();
			std::vector<host::PresentEvent> drained(host::kPresentationEventCapacity);
			std::vector<host::PresentedBullet> bullets(host::kMaxPresentedBullets);
			Flown out;
			for (int f = 0; f < 120; ++f) {
				(*made)->step_remote(double(q.render) / double(kTick), p_world, {}, *ring);
				const size_t n = (*made)->present_bullets(bullets);
				for (size_t k = 0; k < n; ++k) {
					if (bullets[k].ended && bullets[k].shot_index == 3) {
						++out.ended_publishes;
						out.ended_z = bullets[k].position[2];
					}
				}
				q.begin();
				fb.set_listener(q.listener);
				fb.on_bullets(std::span<const host::PresentedBullet>(bullets.data(), n), kMatch, *q.clock);
				q.end();
				(void)ring->drain(drained);
			}
			out.starts = fb.stats().starts;
			out.farthest_m = fb.stats().farthest_start_m;
			out.unpresented = (*made)->stats().bullets_unpresented;
			out.receding = fb.stats().receding;
			CHECK((*made)->stats().remote_spawned == 4);
			return out;
		};
		const Flown walled = fly(*tw::wall_world({ 60.0f }));
		CHECK(walled.starts == 1);
		CHECK(walled.farthest_m == doctest::Approx(4.0f).epsilon(0.02));
		CHECK(walled.ended_publishes == host::kEndedBulletPublishes);
		CHECK(walled.ended_z == doctest::Approx(60.0f).epsilon(0.01));
		CHECK(walled.unpresented == 0);
		CHECK(walled.receding == 1);
		const Flown open = fly(*tw::wall_world({}));
		CHECK(open.starts == 2);
		CHECK(open.receding == 1);
		CHECK(open.farthest_m < 15.0f);
	}

	TEST_CASE("the shake table: an entry is {pitch, yaw, roll, life 0.5 s} per source, weighted 2 x life x "
			  "ShakeFactor, applied yaw then pitch then roll as rotations in table order, removed after its life ran "
			  "below 0 (R-C1)") {
		const auto write = [](ba::HapticsFeed &r_feed, ba::InstanceHandle p_source, float p_pitch, float p_yaw) {
			ba::MixerFeedback fb;
			fb.handle = p_source;
			fb.frame = 512;
			fb.haptics.shake_pitch = p_pitch;
			fb.haptics.shake_yaw = p_yaw;
			r_feed.note(fb);
		};
		ba::HapticsFeed once;
		write(once, 7, 0.01f, 0.0f);
		std::vector<float> weights;
		for (int frame = 1; frame <= 32; ++frame) {
			weights.push_back(once.step(1.0f / 60.0f, 1.0f).pitch / 0.01f);
		}
		CHECK(weights[0] == doctest::Approx(1.0f));
		CHECK(weights[1] == doctest::Approx(0.9667f).epsilon(1e-3));
		CHECK(weights[14] == doctest::Approx(0.5333f).epsilon(1e-3));
		CHECK(weights[29] == doctest::Approx(0.0333f).epsilon(1e-2));
		CHECK(std::fabs(weights[30]) < 1e-4f);
		CHECK(weights[31] == 0.0f);
		CHECK(once.sources() == 0);

		ba::HapticsFeed held;
		for (int frame = 0; frame < 10; ++frame) {
			write(held, 3, 0.02f, 0.0f);
			CHECK(held.step(1.0f / 60.0f, 1.0f).pitch == doctest::Approx(0.02f));
		}
		write(held, 3, 0.02f, 0.0f);
		CHECK(held.step(1.0f / 60.0f, 0.5f).pitch == doctest::Approx(0.01f));
		write(held, 3, 0.02f, 0.0f);
		CHECK(held.step(1.0f / 60.0f, 0.0f).pitch == 0.0f);
		CHECK(held.sources() == 1);

		ba::HapticsFeed two;
		write(two, 1, 0.01f, 0.0f);
		write(two, 2, 0.0f, 0.02f);
		const ba::CameraShake both = two.step(1.0f / 60.0f, 1.0f);
		CHECK(both.sources == 2);
		CHECK(both.pitch == doctest::Approx(std::asin(std::sin(0.01f) * std::cos(0.02f))).epsilon(1e-4));
		CHECK(both.roll == doctest::Approx(std::sin(0.01f) * std::sin(0.02f)).epsilon(1e-2));
	}

	TEST_CASE("a fly-by step plays only when the bullet passes abeam of the listener inside the step, inside "
			  "FlyBySoundRadius and at or above FlyBySoundSpeed over the step, with no angle test (R-D6)") {
		const double dt = 1.0 / 60.0;
		const ba::FlyByCheck abeam = ba::check_fly_by_step({ 0, 0, -10 }, { 0, 0, 10 }, dt, { 1, 0, 0 }, 3.0f, 100.0f);
		CHECK(abeam.step == ba::FlyByStep::Plays);
		CHECK(abeam.fraction == doctest::Approx(0.5f));
		CHECK(abeam.distance_m == doctest::Approx(1.0f));
		CHECK(abeam.point.x == 0.0f);
		CHECK(abeam.point.z == doctest::Approx(0.0f));
		CHECK(ba::check_fly_by_step({ 0, 0, -10 }, { 0, 0, 10 }, dt, { 5, 0, 0 }, 3.0f, 100.0f).step ==
				ba::FlyByStep::Outside);
		CHECK(ba::check_fly_by_step({ 0, 0, -30 }, { 0, 0, -10 }, dt, { 1, 0, 0 }, 3.0f, 100.0f).step ==
				ba::FlyByStep::Ahead);
		CHECK(ba::check_fly_by_step({ 0, 0, -0.5f }, { 0, 0, 0.5f }, dt, { 1, 0, 0 }, 3.0f, 100.0f).step ==
				ba::FlyByStep::Slow);
		CHECK(ba::check_fly_by_step({ 0, 0, 10 }, { 0, 0, 30 }, dt, { 1, 0, 0 }, 3.0f, 100.0f).step ==
				ba::FlyByStep::Behind);
		CHECK(ba::check_fly_by_step({ 0, 0, -10 }, { 0, 0, 10 }, 0.0, { 1, 0, 0 }, 3.0f, 100.0f).step ==
				ba::FlyByStep::Still);
		CHECK(ba::check_fly_by_step({ 0, 0, -10 }, { 0, 0, 10 }, dt, { 1, 0, 0 }, 0.0f, 100.0f).step ==
				ba::FlyByStep::Still);
		CHECK(ba::check_fly_by_step({ 0, 0, -10 }, { 0, 0, 0 }, dt, { 1, 0, 0 }, 3.0f, 100.0f).step ==
				ba::FlyByStep::Ahead);
		CHECK(ba::check_fly_by_step({ 0, 0, -10 }, { 0, 0, 10 }, dt, { 0, 2.9f, 0 }, 3.0f, 1000.0f).step ==
				ba::FlyByStep::Plays);
	}

	TEST_CASE("fly-bys: the patch's CameraShake values reach the router's shake table, one entry per instance, and "
			  "fade out over 0.5 s after the instance ends; the same patch started as a plain one-shot shakes too") {
		Rig r;
		constexpr uint64_t kMatch = 0x5eed;
		Builder b;
		const uint16_t trig = b.input(kImpactStart, true);
		b.input(kStopHash, true);
		b.p.start_event = kImpactStart;
		b.p.stop_event = kStopHash;
		b.p.waves.push_back(SoundWaveRef{ r.wave.partition, "test_wave" });
		const uint32_t smp = b.sampler(1, 0, SamplerLoop::None);
		b.set(smp, cp::SmpTrigger, Builder::R(trig));
		const uint32_t shake = b.node(SoundNodeType::CameraShake);
		b.set(shake, cp::ShakePitch, Builder::C(0.4f));
		b.set(shake, cp::ShakeYaw, Builder::C(-0.8f));
		b.set(shake, cp::ShakeRoll, Builder::C(0.2f));
		const std::shared_ptr<const SoundProgram> shaking = b.build();
		std::vector<ba::FlyBySound> sounds(1);
		sounds[0] = ba::FlyBySound{ shaking, 15.0f, 20.0f };
		ba::FlyByAudio fb(*r.mixer, sounds, r.wave.bank, ba::AudioTuning{}, *r.pool);
		CHECK(r.router->haptics().sources() == 0);
		std::vector<host::PresentedBullet> frame(2);
		for (uint32_t i = 0; i < 2; ++i) {
			host::PresentedBullet &x = frame[i];
			x.slot = 3;
			x.def = 0;
			x.shot_index = 40 + i;
			x.origin = { 1.0f + float(i), 0.0f, -300.0f };
			x.position = { 1.0f + float(i), 0.0f, 50.0f };
			x.speed = 600.0f;
			x.spawn_time = r.render - 30 * kTick;
			x.time = r.render;
		}
		r.begin();
		fb.set_listener(r.listener);
		fb.on_bullets(frame, kMatch, *r.clock);
		ba::EmitterState near_em;
		near_em.position = { 0.5f, 0.0f, 0.0f };
		REQUIRE(r.pool->start(
				*r.mixer, shaking, r.wave.bank, ba::AudioTuning{}, 7, near_em, r.listener, r.clock->earliest_frame()));
		r.end();
		r.idle(4);
		CHECK(r.pool->started() == 3);
		CHECK(fb.stats().starts == 2);
		CHECK(r.router->haptics().sources() == 3);
		const ba::CameraShake all = r.router->haptics().step(0.0f, 1.0f);
		MESSAGE("shake: pitch ", all.pitch, ", yaw ", all.yaw, ", roll ", all.roll, " from ", all.sources,
				" instances");
		CHECK(all.sources == 3);
		CHECK(all.pitch == doctest::Approx(0.80812f).epsilon(1e-4));
		CHECK(all.yaw == doctest::Approx(-3.08738f).epsilon(1e-4));
		CHECK(all.roll == doctest::Approx(-0.67097f).epsilon(1e-4));
		CHECK(r.router->haptics().blocks() > 0);
		r.idle(int(ba::kOneShotStopAfterSeconds * 60.0) + 60);
		CHECK(r.pool->live() == 0);
		for (int f = 0; f < 32; ++f) {
			r.router->haptics().step(1.0f / 60.0f, 1.0f);
		}
		CHECK(r.router->haptics().sources() == 0);
		CHECK(r.router->haptics().peak() == doctest::Approx(0.8f));
	}

	TEST_CASE(
			"fly-bys: none for a round that hits the own soldier, none for a round stopped short of its closest pass") {
		Rig r;
		constexpr uint64_t kMatch = 0x5eed;
		std::vector<ba::FlyBySound> sounds(1);
		sounds[0] = ba::FlyBySound{ one_shot_program(r.wave, kImpactStart, true), 15.0f, 20.0f };
		ba::FlyByAudio fb(*r.mixer, sounds, r.wave.bank, ba::AudioTuning{}, *r.pool);
		auto bullet = [&](uint8_t p_slot, uint32_t p_shot, uint8_t p_pellet, float p_x, float p_z_from, float p_z_to,
							  bool p_ended) {
			host::PresentedBullet b;
			b.slot = p_slot;
			b.shot_index = p_shot;
			b.pellet = p_pellet;
			b.def = 0;
			b.origin = { p_x, 0.0f, p_z_from };
			b.position = { p_x, 0.0f, p_z_to };
			b.speed = 600.0f;
			b.spawn_time = r.render - 30 * kTick;
			b.time = r.render;
			b.ended = p_ended;
			return b;
		};
		host::PresentEvent own;
		own.kind = host::PresentKind::Hit;
		own.flags = host::present_flags::kOwnVictim;
		own.slot = 3;
		own.id = 10;
		own.pellet = 1;
		host::PresentEvent mate = own;
		mate.flags = 0;
		mate.id = 11;
		mate.pellet = 0;
		const std::vector<host::PresentEvent> events{ own, own, mate };
		fb.on_events(events);
		const uint64_t started = r.pool->started();
		const std::vector<host::PresentedBullet> frame{ bullet(3, 10, 1, 0.5f, -300.0f, 50.0f, false),
			bullet(3, 10, 0, 1.0f, -300.0f, 50.0f, false), bullet(3, 11, 0, 2.0f, -300.0f, 50.0f, false),
			bullet(5, 20, 0, 1.0f, -50.0f, -5.0f, true), bullet(5, 21, 0, 1.0f, -50.0f, 3.0f, true),
			bullet(5, 22, 0, 1.0f, -50.0f, -0.5f, true) };
		r.begin();
		fb.set_listener(r.listener);
		fb.on_bullets(frame, kMatch, *r.clock);
		r.end();
		r.idle(2);
		const ba::FlyByAudioStats &st = fb.stats();
		MESSAGE("fly-bys: ", st.starts, " started, ", st.own_hits, " hit the own soldier, ", st.stopped,
				" stopped short, ", st.receding, " receding");
		CHECK(st.bullets == 6);
		CHECK(st.own_hits == 1);
		CHECK(st.stopped == 2);
		CHECK(st.starts == 3);
		CHECK(r.pool->started() - started == 3);
		CHECK(st.refused == 0);
	}

	TEST_CASE("one-shot pool aging: a one-shot that never finishes is stopped, then killed and forgotten") {
		Rig r;

		Builder b;
		b.input(kStopHash, true);
		b.p.stop_event = 0;
		const std::shared_ptr<const SoundProgram> mute = b.build();
		r.begin();
		ba::EmitterState em;
		REQUIRE(r.pool->start(*r.mixer, mute, r.wave.bank, ba::AudioTuning{}, 1, em, r.listener, r.clock->earliest_frame()));
		r.end();
		const int frames = int(ba::kOneShotForgetSeconds * 60.0) + 30;
		r.idle(frames);
		CHECK(r.pool->live() == 0);
	}

	TEST_CASE("determinism: the same session twice mixes bit-identical output with identical counters") {
		const auto session = [](Rig &r) {
			std::vector<Shooter> s(3);
			for (uint8_t i = 0; i < 3; ++i) {
				s[i].slot = uint8_t(20 + i);
				s[i].feet = { 10.0f * float(i), 0.0f, 30.0f + 15.0f * float(i) };
				s[i].burst(r.render + sw::SimTime(10 + 7 * i) * kTick + kTick / 3, 1, 8);
			}
			std::vector<host::PresentEvent> own;
			for (uint32_t k = 0; k < 6; ++k) {
				own.push_back(own_shot(kAuto, k, r.predicted + 5 * kTick + sw::SimTime(k) * 4500000));
			}
			size_t i = 0;
			for (int f = 0; f < 140; ++f) {
				std::vector<host::PresentEvent> ev;
				while (i < own.size() && own[i].time <= r.predicted) {
					ev.push_back(own[i++]);
				}
				std::vector<host::PresentedSoldier> soldiers;
				std::vector<host::PresentedOtherWeapon> weapons;
				for (Shooter &x : s) {
					x.events(r.render, ev);
					soldiers.push_back(x.soldier());
					weapons.push_back(x.weapon(r.render));
				}
				r.listener.position = { 0.01f * float(f), 0.0f, 0.0f };
				r.frame(ev, soldiers, weapons);
			}
		};
		Rig a, b;
		session(a);
		session(b);
		REQUIRE(a.capture.samples.size() == b.capture.samples.size());
		CHECK(std::memcmp(a.capture.samples.data(), b.capture.samples.data(), a.capture.samples.size() * sizeof(float)) == 0);
		CHECK(std::memcmp(&a.router->stats(), &b.router->stats(), sizeof(ba::WeaponAudioStats)) == 0);
		CHECK(a.router->stats().bursts == 4);
		CHECK(std::any_of(a.capture.samples.begin(), a.capture.samples.end(), [](float v) { return v != 0.0f; }));
		REQUIRE(a.recorder.seen.size() == b.recorder.seen.size());
		for (size_t i = 0; i < a.recorder.seen.size(); ++i) {
			CHECK(a.recorder.seen[i].seed == b.recorder.seen[i].seed);
			CHECK(a.recorder.seen[i].first == b.recorder.seen[i].first);
		}
	}

	TEST_CASE("hostile input: NaN geometry, unknown defs, slot 255, huge ids and times are counted, never a crash") {
		Rig r;
		std::vector<host::PresentEvent> ev;
		host::PresentEvent bad = remote_shot(255, 999, 0xFFFFFFFFu, std::numeric_limits<int64_t>::max(), { 0, 0, 0 });
		ev.push_back(bad);
		host::PresentEvent nan = remote_shot(7, kAuto, 1, r.render + kTick, { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f });
		nan.dir[0] = std::numeric_limits<float>::infinity();
		ev.push_back(nan);
		ev.push_back(own_shot(0xFFFF, 1, std::numeric_limits<int64_t>::min()));
		host::PresentEvent wrap = remote_shot(7, kAuto, 0, r.render + kTick, { 0, 0, 5 });
		ev.push_back(wrap);
		host::PresentEvent death;
		death.kind = host::PresentKind::Death;
		death.aux = 255;
		ev.push_back(death);
		host::PresentEvent spawn;
		spawn.kind = host::PresentKind::Spawn;
		spawn.slot = 255;
		ev.push_back(spawn);
		host::PresentedSoldier s;
		s.slot = 9;
		s.position = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
		s.yaw = std::numeric_limits<float>::infinity();
		host::PresentedOtherWeapon w;
		w.valid = true;
		w.slot = 9;
		w.def = 40000;
		w.firing = true;
		w.sample_tick = 0xFFFFFFFFu;
		std::vector<host::PresentedSoldier> soldiers{ s };
		std::vector<host::PresentedOtherWeapon> weapons{ w };
		for (int f = 0; f < 40; ++f) {
			r.frame(f == 0 ? std::span<const host::PresentEvent>(ev) : std::span<const host::PresentEvent>(), soldiers, weapons);
		}
		const ba::WeaponAudioStats &st = r.router->stats();
		CHECK(st.unbound_defs >= 3);
		CHECK(st.mixer_refusals == 0);
		CHECK(r.router->stats().weapon_voices <= 2);

		std::vector<host::PresentedOtherWeapon> extra{ w, w, w };
		r.frame({}, {}, extra);
		r.idle(60);
		CHECK(r.router->stats().weapon_voices == 0);
	}

	TEST_CASE("game check bookkeeping: the script, windows from the observer, step_done, the guarded WAV") {
		const ba::GameCheckScript script = ba::game_check_script();
		REQUIRE(script.steps.size() >= 7);
		for (size_t i = 0; i < ba::kGameCheckDistances.size(); ++i) {
			CHECK(script.steps[i].distance_m == ba::kGameCheckDistances[i]);
			CHECK(script.steps[i].bursts == 2);
			CHECK(!script.steps[i].audition);
		}
		CHECK(script.steps[6].pin_distance_hpfs);
		size_t auditions = 0;
		for (const ba::GameCheckStep &s : script.steps) {
			auditions += s.audition ? 1 : 0;
			if (s.audition) {
				CHECK(!s.patch.empty());
				CHECK(!s.bands.empty());
			}
		}
		CHECK(auditions == 10);
		ba::GameCheckScript small;
		small.steps = { script.steps[0] };
		small.timeout_s = 4.0;
		ba::GameAudioCheck check(small, kRate, 0);
		Rig r;
		struct Fan final : ba::MixTap {
			ba::MixTap *a, *b;
			void on_block(const float *p, uint32_t n, uint64_t f) override {
				a->on_block(p, n, f);
				b->on_block(p, n, f);
			}
		} fan;
		fan.a = &r.capture;
		fan.b = &check;
		r.mixer->set_tap(&fan);
		struct Both final : ba::WeaponAudioObserver {
			ba::WeaponAudioObserver *a, *b;
			void on_driver_instance(uint8_t p_slot, uint64_t p_seed, uint64_t p_first, ba::PatchInstance &r_i) override {
				a->on_driver_instance(p_slot, p_seed, p_first, r_i);
				b->on_driver_instance(p_slot, p_seed, p_first, r_i);
			}
			void on_trigger_up(uint8_t p_slot, uint64_t p_seed, uint64_t p_stop) override {
				a->on_trigger_up(p_slot, p_seed, p_stop);
				b->on_trigger_up(p_slot, p_seed, p_stop);
			}
		} both;
		both.a = &r.recorder;
		both.b = &check;
		r.router->set_observer(&both);
		check.set_shooter(5);
		std::vector<Shooter> s(1);
		s[0].feet = { 0.0f, 0.0f, 5.0f };
		s[0].burst(r.render + 10 * kTick, 1, 10);
		run(r, s, 5);
		check.begin_step(0, 5.0f);
		s[0].burst(r.render + 80 * kTick, 20, 10);
		s[0].burst(r.render + 140 * kTick, 40, 10);
		s[0].burst(r.render + 200 * kTick, 60, 10);
		run(r, s, 260);
		const std::span<const ba::GameCheckWindow> w = check.windows();
		REQUIRE(w.size() == 2);
		CHECK(w[0].stopped);
		CHECK(w[1].stopped);
		CHECK(w[0].stop_frame == w[0].first_frame + 9 * kIntervalFrames + kIntervalFrames / 2);
		CHECK(w[0].listener_distance_m == 5.0f);
		CHECK(w[0].probe_pitch >= 0.0f);
		CHECK(check.step_done(0) == (check.recorded_until() >= w[1].first_frame + uint64_t(4.0 * kRate)));
		CHECK(check.step_done(5));
		CHECK(check.recorded_until() > 0);
		CHECK(check.total_frames() == 4 * kRate);
		CHECK(check.dropped_frames() > 0);

		CHECK(!check.write_wav(std::filesystem::path("unused.wav")).ok());
		const ba::CheckReport rep = ba::analyse_game_check(small, check, ba::GameCheckCounters{}, ba::AudioTuning{}, kRate);
		CHECK(!rep.rows.empty());
		CHECK(rep.table().find("windows.d5") != std::string::npos);
		CHECK(rep.table().find("mixer.late_blocks") != std::string::npos);

		{
			ba::GameAudioCheck skipping(small, kRate, 0);
			skipping.begin_step(0, 5.0f);
			CHECK(!skipping.step_done(0));
			skipping.skip_step(0, "no such patch");
			skipping.skip_step(0, "twice");
			skipping.skip_step(9, "out of range");
			CHECK(skipping.step_done(0));
			REQUIRE(skipping.skipped().size() == 1);
			CHECK(skipping.skipped()[0].reason == "no such patch");
			const ba::CheckReport sr = ba::analyse_game_check(small, skipping, ba::GameCheckCounters{}, ba::AudioTuning{}, kRate);
			bool skipped_failed = false, windows_failed = false;
			for (const ba::CheckRow &row : sr.rows) {
				skipped_failed = skipped_failed || (row.name == "skipped.d5" && !row.pass);
				windows_failed = windows_failed || (row.name == "windows.d5" && !row.pass);
			}
			CHECK(skipped_failed);
			CHECK(windows_failed);
		}
		r.router->set_observer(nullptr);
		r.mixer->set_tap(&r.capture);
	}
}

namespace {

constexpr const char *kM16Patch = "sound/weapons/handheld/m16a3/weapon_assaultrifle_m16a4_02";
constexpr double kNsPerTick = 1e9 / 60.0;

struct GameFixture {
	InstallReader reader;
	InstallSnapshot before;
	std::shared_ptr<Install> install;
	std::unique_ptr<level::LoadedLevel> metro;
	std::shared_ptr<const host::GunplayLevel> gunplay;
	std::vector<std::string> impact_names;
	std::vector<std::string> effect_sound_names;
	std::map<uint16_t, std::vector<std::string>> detonation_sounds;
	std::string impact_note;
	ba::GameAudioAssets assets;
	ba::AudioTuning tuning;
	double load_seconds = 0.0;
};

GameFixture *game_fixture() {
	static std::unique_ptr<GameFixture> f;
	static bool tried = false;
	if (tried) {
		return f.get();
	}
	tried = true;
	auto made = std::make_unique<GameFixture>();
	if (!made->reader.locate({})) {
		return nullptr;
	}
	const auto t0 = std::chrono::steady_clock::now();
	made->before = made->reader.snapshot();
	Result<std::shared_ptr<Install>> install = Install::open(made->reader);
	REQUIRE_MESSAGE(install.ok(), (install.ok() ? std::string() : install.error().message));
	made->install = *install;
	Result<std::unique_ptr<level::LoadedLevel>> lvl = level::load_level(made->install, "MP_Subway", "TeamDeathMatch0");
	REQUIRE_MESSAGE(lvl.ok(), (lvl.ok() ? std::string() : lvl.error().message));
	made->metro = std::move(*lvl);
	const std::string id = made->metro->info.id.empty() ? made->metro->root_name : made->metro->info.id;
	Result<std::shared_ptr<const host::GunplayLevel>> g = host::load_gunplay_level(made->install, id, "TeamDeathMatch0");
	REQUIRE_MESSAGE(g.ok(), (g.ok() ? std::string() : g.error().message));
	made->gunplay = *g;

	const std::optional<std::string> grid = gameplay::MaterialGrid::grid_of_level(made->metro->db(), made->metro->root_name);
	if (grid) {
		gameplay::WorkBudget budget{ bf3::fx::kDefaultCompileWorkLimit };
		Result<bf3::fx::ImpactTable> table = bf3::fx::ImpactTable::load(made->metro->db(), *grid, budget);
		if (table) {
			made->impact_names = bf3::fx::impact_sound_names(*table);
			bf3::fx::EffectLibrary::Sources es;
			es.fx.db = &made->metro->db();
			es.impacts = &*table;
			bf3::fx::EffectLibrary library(es);
			Result<bf3::fx::FireEffectTable> fire = bf3::fx::load_fire_effects(made->metro->db(), made->gunplay->defs);
			REQUIRE_MESSAGE(fire.ok(), (fire.ok() ? std::string() : fire.error().message));
			std::vector<std::string> blueprints = fire->blueprints();
			for (std::string &n : bf3::fx::impact_effect_names(*table)) {
				blueprints.push_back(std::move(n));
			}
			std::sort(blueprints.begin(), blueprints.end());
			blueprints.erase(std::unique(blueprints.begin(), blueprints.end()), blueprints.end());
			library.preload(blueprints, 0);
			for (const std::string &n : bf3::fx::impact_sound_names(*table, library, blueprints)) {
				if (std::find(made->impact_names.begin(), made->impact_names.end(), n) == made->impact_names.end()) {
					made->effect_sound_names.push_back(n);
				}
			}
			for (size_t d = 0; d < fire->defs.size(); ++d) {
				if (fire->defs[d].detonation.empty()) {
					continue;
				}
				const Result<std::shared_ptr<const bf3::fx::EffectDef>> det = library.get(fire->defs[d].detonation);
				if (!det || !*det) {
					continue;
				}
				for (const bf3::fx::EffectComponentDef &c : (*det)->components) {
					if (c.kind == bf3::fx::ComponentKind::Sound && !c.asset.empty()) {
						made->detonation_sounds[uint16_t(d)].push_back(c.asset);
					}
				}
			}
		} else {
			made->impact_note = "impact table: " + table.error().message;
		}
	} else {
		made->impact_note = "impact table: no material grid for " + made->metro->root_name;
	}
	std::vector<std::string> sounds = made->impact_names;
	sounds.insert(sounds.end(), made->effect_sound_names.begin(), made->effect_sound_names.end());
	Result<ba::GameAudioAssets> a = ba::load_game_audio_assets(made->install, *made->metro, *made->gunplay, sounds, 0);
	REQUIRE_MESSAGE(a.ok(), (a.ok() ? std::string() : a.error().message));
	made->assets = std::move(*a);
	std::ifstream cfg(OPENBF3_AUDIO_TUNING_CFG, std::ios::binary);
	REQUIRE(cfg.good());
	std::stringstream text;
	text << cfg.rdbuf();
	Result<ba::AudioTuning> tuning = ba::parse_audio_tuning(text.str());
	REQUIRE_MESSAGE(tuning.ok(), (tuning.ok() ? std::string() : tuning.error().message));
	made->tuning = *tuning;
	made->load_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	f = std::move(made);
	return f.get();
}

GameFixture *need_game_install() {
	GameFixture *f = game_fixture();
	if (f == nullptr) {
		bf3::test::skip_install_case("no BF3 install found");
	}
	return f;
}

void check_game_unchanged(const GameFixture &p_fixture) {
	const SnapshotDiff diff = diff_snapshots(p_fixture.before, p_fixture.reader.snapshot());
	CHECK_MESSAGE(diff.clean(), diff.summary());
}

std::string env_value(const char *p_name) {
	char *v = nullptr;
	size_t n = 0;
	if (_dupenv_s(&v, &n, p_name) != 0 || v == nullptr) {
		return {};
	}
	std::string out(v);
	std::free(v);
	return out;
}

std::filesystem::path au3_shots_dir(const char *p_row) {
	const std::string env = env_value("OPENBF3_AU3_SHOTS");
	return env.empty() ? std::filesystem::path(OPENBF3_AU3_SHOTS) / p_row : std::filesystem::path(env);
}

PathGuard install_guard(const GameFixture &p_fixture) {
	PathGuard g;
	REQUIRE(g.add_protected_root(p_fixture.reader.root()));
	return g;
}

void write_text(const PathGuard &p_guard, const std::filesystem::path &p_path, const std::string &p_text) {
	REQUIRE(p_guard.allows_write(p_path));
	std::ofstream out(p_path, std::ios::binary | std::ios::trunc);
	out << p_text;
	CHECK(out.good());
}

uint16_t def_of_patch(const ba::WeaponAudioTable &p_table, std::string_view p_patch) {
	for (size_t i = 0; i < p_table.defs.size(); ++i) {
		if (p_table.defs[i].patch == p_patch && p_table.defs[i].form == ba::WeaponAudioForm::Driver) {
			return uint16_t(i);
		}
	}
	return sw::kNoWeapon;
}

struct NetShooter {
	uint8_t slot = 1;
	uint16_t def = sw::kNoWeapon;
	sim::SoldierState state;
	std::vector<sw::SimTime> shots;
	std::vector<uint32_t> ids;
	size_t next_tick_scan = 0;
	size_t next_sent = 0;
	uint32_t burst_count = 0;
	uint32_t reload_count = 0;
	int64_t last_shot_tick = -100;
	bool previous_tick_shots = false;
	uint32_t next_id = 1;
	std::deque<net::TimedOther> received;
	void burst(sw::SimTime p_first, uint32_t p_rounds, sw::SimTime p_interval) {
		for (uint32_t k = 0; k < p_rounds; ++k) {
			shots.push_back(p_first + sw::SimTime(k) * p_interval);
			ids.push_back(next_id++);
		}
	}

	void server_tick(uint32_t p_tick) {
		bool any = false;
		while (next_tick_scan < shots.size() && sim::Tick(sw::tick_containing(shots[next_tick_scan])) <= p_tick) {
			any = any || sw::tick_containing(shots[next_tick_scan]) == p_tick;
			++next_tick_scan;
		}
		if (any) {
			if (!previous_tick_shots) {
				++burst_count;
			}
			last_shot_tick = p_tick;
		}
		previous_tick_shots = any;
	}
	net::OtherSoldier record(uint32_t p_tick) const {
		net::OtherSoldier o = net::quantize_other(slot, state);
		const bool firing = last_shot_tick > int64_t(p_tick) - 2 && last_shot_tick <= int64_t(p_tick);
		net::set_other_weapon(o, def, sw::WeaponPhase::Ready, firing, false, reload_count, burst_count);
		net::set_other_team(o, 2);
		return o;
	}
	sim::Vec3 eye() const {
		return { state.position[0], state.position[1] + 1.6f, state.position[2] };
	}
};

struct NetStream {
	double latency_ticks = 2.5;
	double delay_ticks = 4.0;
	uint32_t server_ran = 0;
	struct Pending {
		double arrive = 0.0;
		uint32_t tick = 0;
	};
	std::deque<Pending> in_flight;
	uint32_t newest_tick = 0;
	std::unique_ptr<host::PresentationFrame> frame = std::make_unique<host::PresentationFrame>();

	void advance(double p_t, std::vector<NetShooter> &r_shooters, std::vector<host::PresentEvent> &r_events) {
		while (double(server_ran + 1) <= p_t) {
			++server_ran;
			for (NetShooter &s : r_shooters) {
				s.server_tick(server_ran);
			}
			if (server_ran % 2 == 0) {
				in_flight.push_back(Pending{ double(server_ran) + latency_ticks, server_ran });
				for (NetShooter &s : r_shooters) {
					s.received.push_back(net::TimedOther{ server_ran, s.record(server_ran) });
				}
			}
		}
		while (!in_flight.empty() && in_flight.front().arrive <= p_t) {
			const uint32_t tick = in_flight.front().tick;
			in_flight.pop_front();
			newest_tick = tick;
			if (frame->first_snapshot_tick == 0) {
				frame->first_snapshot_tick = tick;
			}
			for (NetShooter &s : r_shooters) {
				while (s.next_sent < s.shots.size() && sim::Tick(sw::tick_containing(s.shots[s.next_sent])) <= tick) {
					host::PresentEvent e;
					e.kind = host::PresentKind::RemoteShot;
					e.timeline = host::PresentTimeline::Render;
					e.slot = s.slot;
					e.def = s.def;
					e.id = s.ids[s.next_sent];
					e.time = s.shots[s.next_sent];
					const sim::Vec3 eye = s.eye();
					e.pos[0] = eye[0];
					e.pos[1] = eye[1];
					e.pos[2] = eye[2];
					r_events.push_back(e);
					++s.next_sent;
				}
			}
		}
	}

	void publish(double p_t, uint64_t p_now_ns, const std::vector<NetShooter> &p_shooters) {
		host::PresentationFrame &f = *frame;
		f.valid = true;
		++f.serial;
		f.tick = sim::Tick(std::floor(p_t)) + 3;
		f.tick_fraction = p_t - std::floor(p_t);
		f.publish_ns = p_now_ns;
		f.render_ticks_at_publish = p_t - latency_ticks - delay_ticks;
		f.newest_tick = newest_tick;
		f.other_count = 0;
		for (const NetShooter &s : p_shooters) {
			if (f.other_count >= f.others.size()) {
				break;
			}
			host::OtherTrack &t = f.others[f.other_count];
			t.slot = s.slot;
			t.count = 0;

			size_t last = 0;
			bool any = false;
			for (size_t i = 0; i < s.received.size(); ++i) {
				if (s.received[i].server_tick <= newest_tick) {
					last = i;
					any = true;
				}
			}
			if (!any) {
				continue;
			}
			size_t first = 0;
			for (size_t i = 0; i <= last; ++i) {
				if (double(s.received[i].server_tick) <= f.render_ticks_at_publish) {
					first = i;
				}
			}
			for (size_t i = first; i <= last && t.count < host::kOtherSamples; ++i) {
				t.samples[t.count++] = s.received[i];
			}
			t.track_newest_tick = s.received[last].server_tick;
			++f.other_count;
		}
	}
	void trim(std::vector<NetShooter> &r_shooters) {
		for (NetShooter &s : r_shooters) {
			while (s.received.size() > 12) {
				s.received.pop_front();
			}
		}
	}
};

struct GameRig {
	const GameFixture &fx;
	std::unique_ptr<ba::MixerCore> mixer;
	std::unique_ptr<ba::OneShotPool> pool;
	std::unique_ptr<ba::SimMixerClock> clock;
	std::unique_ptr<ba::WeaponAudioRouter> router;
	std::unique_ptr<ba::ImpactAudio> impacts;
	std::unique_ptr<ba::GameAudioDriver> driver = std::make_unique<ba::GameAudioDriver>();
	std::vector<host::PresentedSoldier> soldiers = std::vector<host::PresentedSoldier>(net::kMaxSlots);
	std::vector<host::PresentedOtherWeapon> weapons = std::vector<host::PresentedOtherWeapon>(net::kMaxSlots);
	std::vector<float> buffer = std::vector<float>(size_t(kFramesPerTick) * 2);
	ba::ListenerState listener;
	host::PresentClock now;
	size_t presented = 0;

	GameRig(const GameFixture &p_fx, ba::MixTap *p_tap) :
			fx(p_fx) {
		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(p_fx.tuning);
		ba::MixerConfig mc = ba::game_mixer_config(p_fx.tuning, sizes, 8192);
		mixer = std::make_unique<ba::MixerCore>(mc);
		mixer->set_tap(p_tap);
		pool = std::make_unique<ba::OneShotPool>(sizes.one_shots);
		ba::SimMixerClockConfig cc;
		cc.bias_frames = int64_t(mc.schedule_lead_blocks) * int64_t(ba::kBlockFrames) + 2 * int64_t(ba::kBlockFrames) + 800;
		clock = std::make_unique<ba::SimMixerClock>(*mixer, cc);
		router = std::make_unique<ba::WeaponAudioRouter>(*mixer, p_fx.assets.table, p_fx.assets.bank, p_fx.tuning, *pool);
		impacts = std::make_unique<ba::ImpactAudio>(*mixer, p_fx.assets.impacts, p_fx.assets.bank, p_fx.tuning, *pool);
	}
	~GameRig() {
		router.reset();
		impacts.reset();
	}

	void frame(const host::PresentationFrame &p_frame, uint64_t p_now_ns, std::span<const host::PresentEvent> p_events,
			uint8_t p_own_slot, std::span<const ba::ImpactSoundRequest> p_impacts = {},
			std::span<const ba::EffectSoundRequest> p_effects = {}) {
		now = host::present_clock(p_frame, p_now_ns);
		clock->set_now(now);
		presented = host::present_others(p_frame, p_now_ns, soldiers);
		const size_t nw = host::present_other_weapons(p_frame, host::present_render_ticks(p_frame, p_now_ns), weapons);
		ba::GameAudioInputs in;
		in.frame = &p_frame;
		in.now_ns = p_now_ns;
		in.events = p_events;
		in.others = std::span<const host::PresentedSoldier>(soldiers.data(), presented);
		in.other_weapons = std::span<const host::PresentedOtherWeapon>(weapons.data(), nw);
		in.listener = listener;
		in.own_slot = p_own_slot;
		in.own_first_person = true;
		driver->step(*router, impacts.get(), *clock, in, p_impacts, p_effects);
		mixer->mix(buffer.data(), kFramesPerTick);
	}
	const host::PresentedSoldier *soldier(uint8_t p_slot) const {
		for (size_t i = 0; i < presented; ++i) {
			if (soldiers[i].slot == p_slot) {
				return &soldiers[i];
			}
		}
		return nullptr;
	}
};

void use_game_mixer(GameRig &r_rig, ba::MixTap *p_tap, const ba::AudioTuning *p_tuning = nullptr) {
	const GameFixture &fx = r_rig.fx;
	const ba::AudioTuning &tuning = p_tuning != nullptr ? *p_tuning : fx.tuning;
	std::vector<std::shared_ptr<const SoundProgram>> programs;
	for (const ba::WeaponAudioDef &d : fx.assets.table->defs) {
		programs.push_back(d.program);
		programs.push_back(d.explosion);
	}
	const std::vector<std::shared_ptr<const SoundProgram>> more = fx.assets.impacts->programs();
	programs.insert(programs.end(), more.begin(), more.end());
	const ba::MixerA3Assets a3 = ba::load_mixer_a3(fx.metro->db(), programs);
	REQUIRE_MESSAGE(a3.hdr.has_value(), a3.notes);
	REQUIRE_MESSAGE(a3.scopes != nullptr, a3.notes);
	REQUIRE_MESSAGE(a3.master != nullptr, a3.notes);
	MESSAGE("A3: " << a3.scopes->scopes.size() << " scopes, " << a3.scoped_patches << " of " << programs.size()
				   << " programs scoped");
	r_rig.router.reset();
	r_rig.impacts.reset();
	r_rig.clock.reset();
	r_rig.pool.reset();
	const ba::GameMixerSizes sizes = ba::game_mixer_sizes(tuning);
	ba::MixerConfig mc = ba::game_mixer_config(tuning, sizes, 8192);
	ba::apply_mixer_a3(a3, mc);
	if (const std::string fade = env_value("OPENBF3_PT1_CUT_FADE"); !fade.empty()) {
		mc.cut_fade_frames = uint32_t(std::clamp(std::atoi(fade.c_str()), 0, 4800));
	}
	if (env_value("OPENBF3_PT1_CAP_HOLD") == "0") {
		mc.cap_hold_db = 0.0f;
		mc.voice_hold_blocks = 0;
		mc.resume_margin = 0;
	}
	if (env_value("OPENBF3_PT1_LIMIT") == "0") {
		mc.limit_ceiling = 0.0f;
	}
	if (const std::string m = env_value("OPENBF3_PT1_RESUME_MARGIN"); !m.empty()) {
		mc.resume_margin = uint32_t(std::clamp(std::atoi(m.c_str()), 0, 128));
	}
	r_rig.mixer = std::make_unique<ba::MixerCore>(mc);
	r_rig.mixer->set_tap(p_tap);
	r_rig.pool = std::make_unique<ba::OneShotPool>(sizes.one_shots);
	ba::SimMixerClockConfig cc;
	cc.bias_frames = int64_t(mc.schedule_lead_blocks) * int64_t(ba::kBlockFrames) + 2 * int64_t(ba::kBlockFrames) + 800;
	r_rig.clock = std::make_unique<ba::SimMixerClock>(*r_rig.mixer, cc);
	ba::WeaponAudioConfig wc;
	wc.max_weapon_voices = sizes.weapon_voices;
	r_rig.router = std::make_unique<ba::WeaponAudioRouter>(
			*r_rig.mixer, fx.assets.table, fx.assets.bank, fx.tuning, *r_rig.pool, wc);
	r_rig.impacts =
			std::make_unique<ba::ImpactAudio>(*r_rig.mixer, fx.assets.impacts, fx.assets.bank, fx.tuning, *r_rig.pool);
}

ba::Vec3 standin_muzzle(const host::PresentedSoldier &p_s) {
	const float cp = std::cos(p_s.pitch), spi = std::sin(p_s.pitch), cy = std::cos(p_s.yaw), sy = std::sin(p_s.yaw);
	const float f = ba::WeaponAudioConfig{}.standin_muzzle_forward_m;
	return { p_s.position[0] + sy * cp * f, p_s.position[1] + p_s.eye_height + spi * f, p_s.position[2] + cy * cp * f };
}

float distance(const ba::Vec3 &p_a, const ba::Vec3 &p_b) {
	const float dx = p_a.x - p_b.x, dy = p_a.y - p_b.y, dz = p_a.z - p_b.z;
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool gate_late_blocks() {
	return env_value("OPENBF3_AU3_GATE_LATE") == "1";
}

struct GodotCameraBasis {
	ba::Vec3 x, y, z;
};

GodotCameraBasis godot_view_basis(float p_yaw) {
	const float a = p_yaw + 3.14159265358979323846f;
	return { { std::cos(a), 0.0f, -std::sin(a) }, { 0.0f, 1.0f, 0.0f }, { std::sin(a), 0.0f, std::cos(a) } };
}

ba::ListenerState listener_of(const GodotCameraBasis &p_basis, const ba::Vec3 &p_eye) {
	ba::ListenerState l;
	l.position = p_eye;
	l.forward = { -p_basis.z.x, -p_basis.z.y, -p_basis.z.z };
	l.up = p_basis.y;
	return l;
}

uint16_t yaw16_towards(const ba::Vec3 &p_from, const ba::Vec3 &p_to) {
	const double a = std::atan2(double(p_to.x - p_from.x), double(p_to.z - p_from.z));
	return uint16_t(int64_t(std::llround(a / (2.0 * 3.14159265358979323846) * 65536.0)) & 0xffff);
}

struct ChannelEnergy {
	double left_db = -300.0, right_db = -300.0;
};

ChannelEnergy channel_energy(std::span<const float> p_mix, uint64_t p_first, uint64_t p_end) {
	double l = 0.0, r = 0.0;
	const uint64_t end = std::min<uint64_t>(p_end, p_mix.size() / 2);
	for (uint64_t i = p_first; i < end; ++i) {
		l += double(p_mix[size_t(i) * 2]) * double(p_mix[size_t(i) * 2]);
		r += double(p_mix[size_t(i) * 2 + 1]) * double(p_mix[size_t(i) * 2 + 1]);
	}
	const double n = double(std::max<uint64_t>(end > p_first ? end - p_first : 0, 1));
	return { 10.0 * std::log10(l / n + 1e-30), 10.0 * std::log10(r / n + 1e-30) };
}

struct WholeMix final : ba::MixTap {
	std::vector<float> mix;
	void on_block(const float *p, uint32_t n, uint64_t) override { mix.insert(mix.end(), p, p + size_t(n) * 2); }
};

void drain_cuts(ba::MixerCore &r_mixer, std::vector<ba::MixerCutEvent> &r_cuts) {
	std::array<ba::MixerCutEvent, 512> batch;
	for (size_t n = r_mixer.poll_cuts(batch); n > 0; n = r_mixer.poll_cuts(batch)) {
		r_cuts.insert(r_cuts.end(), batch.begin(), batch.begin() + std::ptrdiff_t(n));
	}
}

void check_clean_mix(const std::string &p_what, GameRig &r_rig, const WholeMix &p_tap,
		std::span<const ba::MixerCutEvent> p_cuts, double p_wall_s) {
	INFO(p_what);
	const ba::MixerStats &ms = r_rig.mixer->stats();
	const ba::MixerCutStats &cs = r_rig.mixer->cut_stats();
	uint64_t non_finite = 0, overs = 0;
	float peak = 0.0f;
	for (const float x : p_tap.mix) {
		if (!std::isfinite(x)) {
			++non_finite;
			continue;
		}
		peak = std::max(peak, std::fabs(x));
		overs += std::fabs(x) > 1.0f ? 1u : 0u;
	}
	std::map<std::string, uint64_t> audible_by_kind;
	for (const ba::MixerCutEvent &e : p_cuts) {
		if (e.step > ba::kAudibleStep && e.kind != ba::MixerCutKind::Start && e.kind != ba::MixerCutKind::Fade &&
				e.kind != ba::MixerCutKind::LateBlock && e.kind != ba::MixerCutKind::CallGap) {
			++audible_by_kind[std::string(ba::mixer_cut_kind_name(e.kind)) + " " + e.program];
		}
	}
	MESSAGE(p_what << ": " << double(p_tap.mix.size() / 2) / double(ba::kMixRate) << " s mixed in " << p_wall_s
				   << " s; mix peak " << peak << ", samples over 0 dBFS " << overs << ", non-finite " << non_finite);
	MESSAGE(p_what << " mixer: " << ba::format_mixer_profile(ba::read_mixer_profile(ms)) << "; late blocks "
				   << ms.late_blocks.load() << ", max block " << double(ms.max_block_ns.load()) / 1e6 << " ms of "
				   << 1000.0 * double(ba::kBlockFrames) / double(ba::kMixRate) << " ms; peak instances "
				   << ms.peak_instances.load() << ", starved " << ms.starved_voices.load() << "; pool peak "
				   << r_rig.pool->peak() << ", started " << r_rig.pool->started() << ", stolen "
				   << r_rig.pool->stolen());
	MESSAGE(p_what << " " << ba::format_mixer_cuts(cs));
	for (const auto &[what, n] : audible_by_kind) {
		MESSAGE(p_what << " audible cut: " << what << " x" << n);
	}
	CHECK(non_finite == 0);
	CHECK(overs == 0);
	CHECK(cs.overs_out.load() == 0);
	CHECK(cs.limit_edge_steps.load() == 0);
	CHECK(cs.abrupt_gain.load() == 0);
	CHECK(cs.takeover_cuts.load() == 0);
	CHECK(cs.held_triggers.load() == 0);
	CHECK(cs.pan_steps.load() == 0);
	CHECK(cs.event_drops.load() == 0);
	CHECK(audible_by_kind.empty());
	CHECK(ms.starved_voices.load() == 0);
	CHECK(ms.ring_overflows.load() == 0);
	CHECK(ms.late_commands.load() == 0);
	CHECK(ms.decode_errors.load() == 0);
	CHECK(r_rig.pool->failed() == 0);
	if (gate_late_blocks()) {
		CHECK(ms.late_blocks.load() == 0);
		CHECK(ba::mix_share_quantile(ms, 0.99) <= 0.10);
	}
}
}

TEST_SUITE("audio-game") {
	TEST_CASE("kit items: Metro TDM's kit patches compile strict and bind (E7 item 1), impacts and auditions load") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const ba::GameAudioAssets &a = f->assets;
		std::string report;
		for (const std::string &line : a.report) {
			report += "  " + line + "\n";
		}
		MESSAGE("load ", f->load_seconds, " s (branch, unlocked, shared machine: indicative only)\n", report, f->impact_note);
		uint32_t drivers = 0, one_shots = 0, none = 0, compiled = 0;
		for (const ba::KitAudioItem &item : a.kits.items) {
			REQUIRE(item.def < a.table->defs.size());
			const ba::WeaponAudioDef &d = a.table->defs[item.def];
			drivers += d.form == ba::WeaponAudioForm::Driver ? 1 : 0;
			one_shots += d.form == ba::WeaponAudioForm::OneShot ? 1 : 0;
			none += d.form == ba::WeaponAudioForm::None ? 1 : 0;
			compiled += d.program ? 1 : 0;
			CHECK_MESSAGE(d.form != ba::WeaponAudioForm::None, item.variant, ": ", d.error);
			CHECK((d.one_shot_event != 0 || d.form != ba::WeaponAudioForm::OneShot));
			const bool is_one_shot = d.form == ba::WeaponAudioForm::OneShot;
			CHECK(item.one_shot == is_one_shot);
		}
		CHECK(a.kits.items.size() == 12);
		CHECK(drivers == 10);
		CHECK(one_shots == 2);
		CHECK(none == 0);
		CHECK(compiled == 12);
		CHECK(a.table->failed == 0);
		const uint16_t m16 = def_of_patch(*a.table, kM16Patch);
		REQUIRE(m16 != sw::kNoWeapon);
		CHECK(a.table->defs[m16].fire_mode == ba::WeaponFireMode::Automatic);
		CHECK(std::fabs(a.table->defs[m16].shot_interval_s - 0.075) < 1e-6);
		CHECK(!f->impact_names.empty());
		CHECK(a.impacts->compiled() > 0);
		CHECK(a.bank);
		CHECK(a.waves_missing == 0);

		for (const ba::GameAuditionItem &item : ba::game_audition_items()) {
			const auto it = a.auditions.find(item.patch);
			REQUIRE_MESSAGE(it != a.auditions.end(), item.name, " not loaded");
			CHECK(it->second.program);
			REQUIRE(it->second.bank);
			CHECK(it->second.bank->stats().resident_waves > 0);
		}
		CHECK(a.audition_failures.empty());
		CHECK(a.audition_waves_missing == 0);
		const auto m1a2 = a.auditions.find(std::string_view("sound/vehicles/land/m1a2_abrams/m1a2_abrams"));
		REQUIRE(m1a2 != a.auditions.end());
		CHECK(m1a2->second.source == ba::kAuditionSuperbundles);
		CHECK(m1a2->second.bank != a.bank);
		check_game_unchanged(*f);
	}

	TEST_CASE(
			"catalog audio: every CUSTOMIZE weapon of Metro TDM's loadout catalog gets a weapon audio entry; a weapon "
			"patch with no DefaultStartEvent plays the first of Fire, Step and Melee its graph receives once per shot, "
			"Step for the seven shotguns, and that shot is heard") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const std::string id = f->metro->info.id.empty() ? f->metro->root_name : f->metro->info.id;
		Result<std::shared_ptr<const host::GunplayLevel>> g =
				host::load_gunplay_level(f->install, id, "TeamDeathMatch0", host::GunplayLoadOptions{ true, true });
		REQUIRE_MESSAGE(g.ok(), (g.ok() ? std::string() : g.error().message));
		const host::GunplayLevel &level = **g;
		REQUIRE_FALSE(level.loadouts.empty());
		Result<ba::GameAudioAssets> a = ba::load_game_audio_assets(f->install, *f->metro, level, f->impact_names, 0);
		REQUIRE_MESSAGE(a.ok(), (a.ok() ? std::string() : a.error().message));
		std::set<uint16_t> catalog;
		for (const auto &team : level.loadouts.kits) {
			for (const host::LoadoutKit &k : team) {
				for (const uint8_t slot : host::kKitSlots) {
					for (const host::LoadoutItem &item : k.slots[slot]) {
						if (item.def < level.defs.size()) {
							catalog.insert(item.def);
						}
					}
				}
			}
		}
		std::set<uint16_t> listed;
		std::set<std::string> unbound;
		for (const ba::KitAudioItem &item : a->kits.items) {
			listed.insert(item.def);
			if (a->table->defs[item.def].form == ba::WeaponAudioForm::None) {
				unbound.insert(item.variant);
			}
		}
		MESSAGE("catalog weapons ", catalog.size(), ", audio items ", a->kits.items.size(), ", unbound ",
				unbound.size(), ", waves missing ", a->waves_missing);
		CHECK(catalog.size() == 92);
		for (const uint16_t d : catalog) {
			CHECK_MESSAGE(listed.count(d) == 1, level.defs[d].variant);
		}
		CHECK(unbound.empty());
		CHECK(a->table->failed == 0);
		CHECK(a->waves_missing == 0);
		std::set<std::string> variant_sounds, other_form;
		const ba::KitAudioVariant *m16_suppressor = nullptr;
		for (const ba::KitAudioVariant &v : a->kits.variants) {
			REQUIRE(v.source < a->table->defs.size());
			REQUIRE(v.def < level.defs.size());
			const ba::WeaponAudioDef &d = a->table->defs[v.source];
			CHECK_MESSAGE(d.form != ba::WeaponAudioForm::None, v.unlock, " [", v.sound, "]: ", d.error);
			if (d.form != a->table->defs[v.def].form) {
				other_form.insert(v.unlock);
			}
			CHECK(d.program);
			CHECK(v.sound != level.defs[v.def].sound);
			variant_sounds.insert(v.sound);
			if (v.unlock.ends_with("/u_m16a4_sound_suppressor")) {
				m16_suppressor = &v;
			}
			bf3::net::SoldierGear gear;
			gear.def = v.def;
			gear.accessories = { 0, 0, v.accessory, 0 };
			CHECK(ba::accessory_sound_source(a->kits.variants, gear) != v.def);
		}
		MESSAGE("accessory sounds: ", a->kits.variants.size(), " (def, accessory) variants, ", variant_sounds.size(),
				" distinct patches",
				m16_suppressor != nullptr ? ", M16A4 suppressor " + m16_suppressor->sound : std::string());
		CHECK(a->kits.variants.size() == 68);
		CHECK(other_form ==
				std::set<std::string>{ "weapons/m1014/u_m1014_silencer", "weapons/remington870/u_870_silencer",
						"weapons/saiga20k/u_saiga_20k_silencer", "weapons/usas-12/u_usas-12_silencer",
						"weapons/xp2_spas12/u_spas12_silencer", "weapons/dao-12/u_dao-12_silencer",
						"weapons/xp1_jackhammer/u_jackhammer_silencer" });
		REQUIRE(m16_suppressor != nullptr);
		CHECK(m16_suppressor->sound.find("silenced") != std::string::npos);
		bf3::net::SoldierGear plain;
		plain.def = m16_suppressor->def;
		CHECK(ba::accessory_sound_source(a->kits.variants, plain) == plain.def);
		std::set<std::string> stepped;
		ba::MixerConfig mc;
		mc.max_instances = 4;
		for (const ba::KitAudioItem &item : a->kits.items) {
			const ba::WeaponAudioDef &d = a->table->defs[item.def];
			if (d.form != ba::WeaponAudioForm::OneShot || d.program->start_event != 0 || item.one_shot) {
				continue;
			}
			CHECK_MESSAGE(ba::event_reaches_graph(*d.program, d.one_shot_event), item.variant);
			if (d.one_shot_event != ba::kHashStep) {
				continue;
			}
			stepped.insert(item.variant);
			CHECK_MESSAGE(!ba::event_reaches_graph(*d.program, ba::kHashFire), item.variant);
			ba::MixerCore mixer(mc);
			ba::OneShotPool pool(1);
			ba::OneShotOptions o;
			o.event = d.one_shot_event;
			o.set_first_person = true;
			o.first_person = true;
			REQUIRE(pool.start(mixer, d.program, a->bank, f->tuning, 7, ba::EmitterState{}, ba::ListenerState{}, 0, o));
			std::vector<float> block(2 * ba::kBlockFrames);
			float peak = 0.0f;
			for (uint32_t b = 0; b < ba::kMixRate / 2 / ba::kBlockFrames; ++b) {
				mixer.mix(block.data(), ba::kBlockFrames);
				for (const float v : block) {
					peak = std::max(peak, std::fabs(v));
				}
			}
			MESSAGE(item.variant, " Step shot peak ", peak);
			CHECK_MESSAGE(peak > 1e-3f, item.variant);
		}
		CHECK(stepped ==
				std::set<std::string>{ "weapons/m1014/u_m1014", "weapons/remington870/u_870",
						"weapons/saiga20k/u_saiga_20k", "weapons/usas-12/u_usas-12", "weapons/xp2_spas12/u_spas12",
						"weapons/dao-12/u_dao-12", "weapons/xp1_jackhammer/u_jackhammer" });
		check_game_unchanged(*f);
	}

	TEST_CASE("E7 rehearsal: an M16A3 shooter through the cl presentation stream, GameAudioCheck, analyse_game_check") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const auto t0 = std::chrono::steady_clock::now();
		const ba::WeaponAudioTable &table = *f->assets.table;
		const uint16_t m16 = def_of_patch(table, kM16Patch);
		REQUIRE(m16 != sw::kNoWeapon);

		ba::GameCheckScript script = ba::game_check_script();
		std::string skips;
		script.analysis.shot_interval_s = table.defs[m16].shot_interval_s;
		script.analysis.expected_spacing_frames = table.defs[m16].shot_interval_s * double(ba::kMixRate);
		const sw::SimTime interval = sw::SimTime(std::llround(table.defs[m16].shot_interval_s * double(sw::kTimeUnitsPerSecond)));
		ba::GameAudioCheck check(script, ba::kMixRate, 0);
		const PathGuard guard = install_guard(*f);
		check.set_guard(guard);
		GameRig rig(*f, &check);
		use_game_mixer(rig, &check);
		rig.router->set_observer(&check);
		constexpr uint8_t kOwn = 0, kShooter = 1;
		check.set_shooter(kShooter);
		std::vector<NetShooter> shooters(1);
		NetShooter &sh = shooters[0];
		sh.slot = kShooter;
		sh.def = m16;
		sh.state.life = 1;
		sh.state.position = { 0.0f, 0.0f, 0.0f };
		sh.state.yaw = 0;
		NetStream net;
		const double t_start = 600.25;
		const uint32_t settle_frames = uint32_t(std::llround(script.settle_s * 60.0));
		const uint32_t start_frames = uint32_t(std::llround(script.analysis.start_s * 60.0));
		const uint32_t period_frames = uint32_t(std::llround(script.burst_period_s * 60.0));
		uint64_t f_index = 0;
		int64_t step = -1;
		uint64_t step_frame = 0;
		bool audition_started = false;
		uint32_t auditions = 0;
		const uint64_t max_frames = uint64_t(script.timeout_s * 60.0) + 600;
		std::vector<host::PresentEvent> events;
		std::vector<std::string> placed;
		bool done = false;
		for (; f_index < max_frames && !done; ++f_index) {
			const double t = t_start + double(f_index);
			const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
			events.clear();
			net.advance(t, shooters, events);
			net.publish(t, now_ns, shooters);

			if ((step < 0 && f_index >= 60) || (step >= 0 && check.step_done(uint32_t(step)))) {
				++step;
				if (size_t(step) >= script.steps.size()) {
					done = true;
					break;
				}
				const ba::GameCheckStep &st = script.steps[size_t(step)];
				const host::PresentedSoldier *s = rig.soldier(kShooter);
				REQUIRE(s != nullptr);
				const ba::Vec3 muzzle = standin_muzzle(*s);
				rig.listener.position = { muzzle.x, muzzle.y, muzzle.z + st.distance_m };
				rig.listener.forward = { 0.0f, 0.0f, -1.0f };
				rig.listener.up = { 0.0f, 1.0f, 0.0f };
				const float d = distance(rig.listener.position, muzzle);
				check.begin_step(uint32_t(step), d);
				step_frame = f_index;
				audition_started = false;
				placed.push_back(st.name + " " + std::to_string(d));
				if (!st.audition) {
					for (uint32_t b = 0; b < st.bursts; ++b) {
						const double first = t + double(settle_frames + start_frames + b * period_frames);
						sh.burst(sw::SimTime(std::llround(first * double(sw::kTimeUnitsPerTick))), script.rounds, interval);
					}
				}
			}
			rig.frame(*net.frame, now_ns, events, kOwn);
			if (step >= 0 && script.steps[size_t(step)].audition && !audition_started && f_index >= step_frame + settle_frames) {
				const ba::GameCheckStep &st = script.steps[size_t(step)];
				const host::PresentedSoldier *s = rig.soldier(kShooter);
				REQUIRE(s != nullptr);
				const uint64_t seed = ba::sound_seed(0xA0D1u, auditions);
				const auto it = f->assets.auditions.find(st.patch);
				if (it == f->assets.auditions.end()) {
					check.skip_step(uint32_t(step), "not loaded");
					skips += " " + st.name;
				} else {
					CHECK(ba::start_audition(*rig.pool, *rig.mixer, it->second.program, it->second.bank, f->tuning, rig.listener, standin_muzzle(*s), seed,
							rig.clock->earliest_frame(), &check));
					++auditions;
				}
				audition_started = true;
			}
			net.trim(shooters);
		}
		const double run_s = double(f_index) / 60.0;
		CHECK(done);

		const ba::MixerStats &ms = rig.mixer->stats();
		ba::GameCheckCounters counters;
		counters.short_blocks = ms.short_blocks.load();
		counters.late_blocks = ms.late_blocks.load();
		counters.late_commands = ms.late_commands.load();
		counters.mixer_refusals = rig.router->stats().mixer_refusals;
		const ba::CheckReport rep = ba::analyse_game_check(script, check, counters, f->tuning, ba::kMixRate);
		const double wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		std::string table_text = rep.table();
		MESSAGE("E7 rehearsal: ", run_s, " s of game time, ", rep.rows.size(), " rows, audition skips:", (skips.empty() ? " none" : skips), "; wall ",
				wall_s, " s (branch, unlocked, shared machine: indicative only)\n", table_text);
		size_t failed = 0;
		for (const ba::CheckRow &r : rep.rows) {
			if (r.name == "mixer.late_blocks" && !gate_late_blocks()) {
				continue;
			}
			if (!r.pass) {
				++failed;
				MESSAGE("FAIL ", r.name, " ", r.value, " ", r.rule);
			}
		}
		CHECK(failed == 0);
		CHECK(skips.empty());
		CHECK(check.skipped().empty());
		CHECK(auditions == 10);
		CHECK(run_s <= script.timeout_s);
		CHECK(check.dropped_frames() == 0);
		CHECK(rig.router->stats().mixer_refusals == 0);
		CHECK(ms.ring_overflows.load() == 0);
		CHECK(ms.starved_voices.load() == 0);

		const std::filesystem::path dir = au3_shots_dir("audio.game");
		std::error_code ec;
		REQUIRE(guard.allows_write(dir));
		std::filesystem::create_directories(dir, ec);
		const Status wav = check.write_wav(dir / "e7_rehearsal.wav");
		CHECK_MESSAGE(wav.ok(), (wav.ok() ? std::string() : wav.error().message));
		std::string placed_text;
		for (const std::string &p : placed) {
			placed_text += p + "\n";
		}
		placed_text += "windows (step, seed, first frame, stop frame; relative to the WAV start):\n";
		for (const ba::GameCheckWindow &w : check.windows()) {
			placed_text += script.steps[w.step].name + " " + std::to_string(w.seed) + " " + std::to_string(w.first_frame - check.start_frame()) + " " +
					std::to_string(w.stop_frame - check.start_frame()) + "\n";
		}
		write_text(guard, dir / "e7_rehearsal.txt", table_text + "\nsteps (name, listener distance m):\n" + placed_text);
		check_game_unchanged(*f);
	}

	TEST_CASE("a scene for the ear: own fire and reload, the M16A3 at 15 / 80 / 250 m, an SVD, impacts (gate 4 offline)") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const ba::WeaponAudioTable &table = *f->assets.table;
		const uint16_t m16 = def_of_patch(table, kM16Patch);
		REQUIRE(m16 != sw::kNoWeapon);
		uint16_t svd = sw::kNoWeapon;
		for (const ba::KitAudioItem &item : f->assets.kits.items) {
			if (item.sound.find("svd") != std::string::npos && table.defs[item.def].form == ba::WeaponAudioForm::Driver) {
				svd = item.def;
			}
		}
		REQUIRE(svd != sw::kNoWeapon);
		struct Whole final : ba::MixTap {
			std::vector<float> mix;
			void on_block(const float *p, uint32_t n, uint64_t) override {
				mix.insert(mix.end(), p, p + size_t(n) * 2);
			}
		} tap;
		struct Starts final : ba::WeaponAudioObserver {
			std::vector<std::pair<uint8_t, uint64_t>> first;
			void on_driver_instance(uint8_t p_slot, uint64_t, uint64_t p_first, ba::PatchInstance &) override {
				first.push_back({ p_slot, p_first });
			}
			void on_trigger_up(uint8_t, uint64_t, uint64_t) override {}
		} starts;
		GameRig rig(*f, &tap);
		use_game_mixer(rig, &tap);
		rig.router->set_observer(&starts);
		rig.listener.position = { 0.0f, 1.6f, 0.0f };
		rig.listener.forward = { 0.0f, 0.0f, 1.0f };
		const double t_start = 600.25;
		const auto at = [&](double p_s) { return sw::SimTime(std::llround((t_start + p_s * 60.0) * double(sw::kTimeUnitsPerTick))); };
		const sw::SimTime m16_iv = sw::SimTime(std::llround(table.defs[m16].shot_interval_s * double(sw::kTimeUnitsPerSecond)));

		std::vector<NetShooter> shooters(4);
		const float dist[3] = { 15.0f, 80.0f, 250.0f };
		for (int i = 0; i < 3; ++i) {
			shooters[i].slot = uint8_t(1 + i);
			shooters[i].def = m16;
			shooters[i].state.life = 1;
			shooters[i].state.position = { 0.0f, 0.0f, dist[i] + 0.5f };
			shooters[i].state.yaw = 32768;
			shooters[i].burst(at(4.0 + 3.0 * i), 10, m16_iv);
		}
		shooters[3].slot = 4;
		shooters[3].def = svd;
		shooters[3].state.life = 1;
		shooters[3].state.position = { 40.0f, 0.0f, 0.0f };
		shooters[3].state.yaw = 49152;
		for (int k = 0; k < 3; ++k) {
			shooters[3].burst(at(13.0 + 0.5 * k), 1, m16_iv);
		}

		std::vector<sw::SimTime> own;
		for (int k = 0; k < 8; ++k) {
			own.push_back(at(1.0) + sw::SimTime(k) * m16_iv);
		}
		for (int k = 0; k < 8; ++k) {
			own.push_back(at(18.0) + sw::SimTime(k) * m16_iv);
		}
		const sw::SimTime own_reload = at(2.2);
		bool reload_sent = false;
		std::vector<std::string_view> impact_names;
		for (const std::string &n : f->impact_names) {
			if (f->assets.impacts->find(n)) {
				impact_names.push_back(n);
			}
		}
		REQUIRE(!impact_names.empty());
		NetStream net;
		std::vector<host::PresentEvent> events;
		std::vector<ba::ImpactSoundRequest> impacts;
		size_t own_next = 0;
		uint32_t own_id = 1;
		std::vector<uint64_t> impact_frames;
		const uint64_t frames = 24 * 60;
		for (uint64_t fi = 0; fi < frames; ++fi) {
			const double t = t_start + double(fi);
			const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
			events.clear();
			impacts.clear();
			net.advance(t, shooters, events);
			net.publish(t, now_ns, shooters);
			const host::PresentClock c = host::present_clock(*net.frame, now_ns);
			while (own_next < own.size() && own[own_next] <= c.predicted) {
				host::PresentEvent e;
				e.kind = host::PresentKind::OwnShot;
				e.timeline = host::PresentTimeline::Predicted;
				e.def = m16;
				e.id = own_id++;
				e.time = own[own_next++];
				events.push_back(e);
			}
			if (!reload_sent && own_reload <= c.predicted) {
				host::PresentEvent e;
				e.kind = host::PresentKind::OwnTimed;
				e.timeline = host::PresentTimeline::Predicted;
				e.def = m16;
				e.id = sw::weapon_events::kReloadStarted;
				e.time = own_reload;
				events.push_back(e);
				reload_sent = true;
			}
			const bool trigger = own_next > 0 && own_next < own.size() && own[own_next] - own[own_next - 1] <= m16_iv;
			net.frame->own_weapons_valid = true;
			net.frame->own_weapons_curr.timers[0].flags = trigger ? sw::slot_flags::kTriggerDown : 0;

			if (fi >= 16 * 60 && fi < 16 * 60 + 90 && (fi - 16 * 60) % 18 == 0) {
				ba::ImpactSoundRequest r;
				r.patch = impact_names[(fi / 18) % impact_names.size()];
				r.position = { -2.0f + 0.8f * float((fi - 16 * 60) / 18), 0.0f, 3.0f + float((fi - 16 * 60) / 18) };
				r.seed = fi;
				r.time = c.render;
				r.timeline = host::PresentTimeline::Render;
				impacts.push_back(r);
				impact_frames.push_back(rig.clock->frame_of(c.render, host::PresentTimeline::Render));
			}
			rig.frame(*net.frame, now_ns, events, 0, impacts);
			net.trim(shooters);
		}
		const ba::WeaponAudioStats &ws = rig.router->stats();
		CHECK(ws.own_bursts == 2);
		CHECK(ws.reloads == 1);
		CHECK(ws.bursts == 2 + 3 + 3);
		CHECK(ws.mixer_refusals == 0);
		CHECK(ws.state_rounds == 0);
		CHECK(rig.impacts->stats().impacts == 5);

		const auto loudest = [&](uint64_t p_first, double p_seconds) {
			const uint64_t len = uint64_t(0.02 * ba::kMixRate);
			double best = -300.0;
			const uint64_t end = std::min<uint64_t>(p_first + uint64_t(p_seconds * ba::kMixRate), tap.mix.size() / 2);
			for (uint64_t a = p_first; a + len <= end; a += len / 2) {
				best = std::max(best, double(ba::rms_db(tap.mix, 2, a, len)));
			}
			return best;
		};
		double own_db = -300.0, at_db[4] = { -300.0, -300.0, -300.0, -300.0 };
		bool own_seen = false;
		for (const auto &[slot, first] : starts.first) {
			const double db = loudest(first, 1.0);
			if (slot == 0 && !own_seen) {
				own_db = db;
				own_seen = true;
			} else if (slot >= 1 && slot <= 4 && at_db[slot - 1] == -300.0) {
				at_db[slot - 1] = db;
			}
		}
		REQUIRE(!impact_frames.empty());
		const double impacts_db = loudest(impact_frames.front(), 1.5);
		char line[400];
		std::snprintf(line, sizeof(line),
				"scene: own M16A3 (1p) %.1f, M16A3 at 15 m %.1f, 80 m %.1f, 250 m %.1f, SVD at 40 m %.1f, impacts %.1f dBFS (loudest 20 ms, unity master)",
				own_db, at_db[0], at_db[1], at_db[2], at_db[3], impacts_db);
		MESSAGE(line);
		CHECK(own_db > at_db[1]);
		CHECK(at_db[0] > at_db[1]);
		CHECK(at_db[1] > at_db[2]);
		for (double db : { own_db, at_db[0], at_db[1], at_db[2], at_db[3], impacts_db }) {
			CHECK(db >= -110.0);
		}

		const PathGuard guard = install_guard(*f);
		const std::filesystem::path dir = au3_shots_dir("audio.game");
		REQUIRE(guard.allows_write(dir));
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		const Status wav = ba::write_wav(guard, dir / "scene.wav", tap.mix, 2, ba::kMixRate);
		CHECK_MESSAGE(wav.ok(), (wav.ok() ? std::string() : wav.error().message));
		write_text(guard, dir / "scene.txt",
				std::string(line) + "\n0-1 s silence; 1 s own burst (8); 2.2 s own reload; 4 / 7 / 10 s M16A3 at 15 / 80 / 250 m (10 rounds);"
				" 13 s SVD at 40 m (3 shots); 16 s five impacts 3-8 m; 18 s own burst (8)\n");
		rig.router->set_observer(nullptr);
		check_game_unchanged(*f);
	}

	TEST_CASE("stereo: in the Godot camera's pose an M16A3 shooter and an impact on the camera's x side are louder on "
			  "the right channel, on its -x side on the left") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const ba::WeaponAudioTable &table = *f->assets.table;
		const uint16_t m16 = def_of_patch(table, kM16Patch);
		REQUIRE(m16 != sw::kNoWeapon);
		std::string impact;
		for (const std::string &n : f->impact_names) {
			if (f->assets.impacts->find(n)) {
				impact = n;
				break;
			}
		}
		REQUIRE(!impact.empty());
		const double t_start = 600.25;
		const auto at = [&](double p_s) {
			return sw::SimTime(std::llround((t_start + p_s * 60.0) * double(sw::kTimeUnitsPerTick)));
		};
		const sw::SimTime m16_iv =
				sw::SimTime(std::llround(table.defs[m16].shot_interval_s * double(sw::kTimeUnitsPerSecond)));
		const uint64_t shots_end = uint64_t(2.6 * ba::kMixRate), impact_first = uint64_t(2.8 * ba::kMixRate),
					   impact_end = uint64_t(4.4 * ba::kMixRate);
		for (const float yaw : { 0.0f, 1.1f, -2.4f }) {
			const GodotCameraBasis cam = godot_view_basis(yaw);
			for (const float side : { 1.0f, -1.0f }) {
				WholeMix tap;
				GameRig rig(*f, &tap);
				const ba::Vec3 eye{ 0.0f, 1.6f, 0.0f };
				rig.listener = listener_of(cam, eye);
				std::vector<NetShooter> shooters(1);
				NetShooter &s = shooters[0];
				s.slot = 1;
				s.def = m16;
				s.state.life = 1;
				const ba::Vec3 feet{ eye.x + side * 12.0f * cam.x.x, 0.0f, eye.z + side * 12.0f * cam.x.z };
				s.state.position = { feet.x, feet.y, feet.z };
				s.state.yaw = yaw16_towards(feet, eye);
				s.burst(at(1.0), 6, m16_iv);
				NetStream net;
				std::vector<host::PresentEvent> events;
				std::vector<ba::ImpactSoundRequest> impacts;
				bool impact_sent = false;
				for (uint64_t fi = 0; fi < uint64_t(4.5 * 60); ++fi) {
					const double t = t_start + double(fi);
					const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
					events.clear();
					impacts.clear();
					net.advance(t, shooters, events);
					net.publish(t, now_ns, shooters);
					const host::PresentClock c = host::present_clock(*net.frame, now_ns);
					if (!impact_sent && fi >= uint64_t(3.0 * 60)) {
						ba::ImpactSoundRequest r;
						r.patch = impact;
						r.position = { eye.x + side * 5.0f * cam.x.x, 0.0f, eye.z + side * 5.0f * cam.x.z };
						r.seed = 7;
						r.time = c.render;
						r.timeline = host::PresentTimeline::Render;
						impacts.push_back(r);
						impact_sent = true;
					}
					rig.frame(*net.frame, now_ns, events, 0, impacts);
					net.trim(shooters);
				}
				CHECK(rig.router->stats().bursts == 1);
				CHECK(rig.impacts->stats().impacts == 1);
				const ChannelEnergy shots = channel_energy(tap.mix, 0, shots_end);
				const ChannelEnergy hit = channel_energy(tap.mix, impact_first, impact_end);
				const double shots_lean = shots.right_db - shots.left_db, hit_lean = hit.right_db - hit.left_db;
				MESSAGE("yaw " << yaw << " side " << side << ": M16A3 at 12 m right - left " << shots_lean << " dB ("
							   << shots.left_db << " / " << shots.right_db << "), " << impact << " at 5 m " << hit_lean
							   << " dB");
				CHECK(std::max(shots.left_db, shots.right_db) > -70.0);
				CHECK(std::max(hit.left_db, hit.right_db) > -70.0);
				CHECK(side * shots_lean > 6.0);
				CHECK(side * hit_lean > 6.0);
			}
		}
		const WaveBank &bank = *f->assets.bank;
		std::map<uint32_t, size_t> by_channels;
		for (WaveId w = 0; w < WaveId(bank.waves().size()); ++w) {
			for (const WaveVariation &var : bank.waves()[w].variations) {
				const std::span<const uint8_t> chunk = bank.chunk(w, var.chunk_index);
				StreamDecoder d;
				if (!chunk.empty() && !var.segments.empty() && d.open(chunk, var.segments[0].samples_offset).ok()) {
					++by_channels[d.header().channels];
					break;
				}
			}
		}
		std::string census;
		for (const auto &[channels, n] : by_channels) {
			census += " " + std::to_string(n) + " with " + std::to_string(channels);
		}
		MESSAGE("Metro TDM bank waves by channel count:" << census);
		check_game_unchanged(*f);
	}

	TEST_CASE("fly-bys: Metro TDM's bullets name their FlyBySound, the patch compiles with its waves in the bank, and "
			  "the data scopes it") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const std::vector<ba::FlyBySound> &fly = f->assets.flybys;
		REQUIRE(fly.size() == f->gunplay->defs.size());
		std::vector<std::shared_ptr<const SoundProgram>> programs;
		std::string table;
		size_t named = 0, bound = 0, m556 = 0;
		for (size_t i = 0; i < fly.size(); ++i) {
			const gameplay::ProjectileDef &p = f->gunplay->defs[i].projectile;
			if (p.fly_by_sound.empty()) {
				CHECK(!fly[i].program);
				continue;
			}
			++named;
			bound += fly[i].program ? 1 : 0;
			CHECK_MESSAGE(fly[i].program, f->gunplay->defs[i].variant, ": ", p.fly_by_sound);
			CHECK(fly[i].radius_m == p.fly_by_radius);
			CHECK(fly[i].min_speed == p.fly_by_speed);
			if (p.fly_by_sound == "sound/bullet_craft/bullet_flybys/bullet_flyby_556") {
				++m556;
				CHECK(fly[i].radius_m == 15.0f);
				CHECK(fly[i].min_speed == 20.0f);
			}
			if (fly[i].program && std::find(programs.begin(), programs.end(), fly[i].program) == programs.end()) {
				programs.push_back(fly[i].program);
				table += "  " + p.fly_by_sound + " radius " + std::to_string(p.fly_by_radius) + " speed " +
						std::to_string(p.fly_by_speed) + "\n";
			}
		}
		CHECK(named > 0);
		CHECK(bound == named);
		CHECK(m556 > 0);
		CHECK(f->assets.waves_missing == 0);
		const ba::MixerA3Assets a3 = ba::load_mixer_a3(f->metro->db(), programs);
		REQUIRE(a3.scopes != nullptr);
		for (const std::shared_ptr<const SoundProgram> &p : programs) {
			const uint16_t s = a3.scopes->scope_of(p->partition);
			REQUIRE_MESSAGE(s != kNoScope, p->name);
			const SoundScope &scope = a3.scopes->scopes[s];
			table += "  " + p->name + ": " + scope.name + " closest " + std::to_string(scope.closest) + "\n";
			if (iequals_ascii(p->name, "sound/bullet_craft/bullet_flybys/bullet_flyby_556")) {
				CHECK(scope.name == "Bullet_Flyby_Standard_Scope");
				CHECK(scope.closest == 5);
			} else if (iequals_ascii(p->name, "sound/bullet_craft/bullet_flybys/bullet_flyby_sniper")) {
				CHECK(scope.name == "Bullet_Flyby_Important_Scope");
				CHECK(scope.closest == 2);
			}
		}
		CHECK(named == 10);
		CHECK(programs.size() == 2);
		MESSAGE(named, " defs name a fly-by, ", programs.size(), " patches:\n", table);
		for (const std::shared_ptr<const SoundProgram> &p : programs) {
			CHECK(std::count_if(p->nodes.begin(), p->nodes.end(),
						  [](const SoundNode &n) { return n.type == SoundNodeType::CameraShake; }) == 1);
			for (const float distance : { 0.5f, 2.0f }) {
				ba::EmitterState em;
				em.position = ba::Vec3{ distance, 0.0f, 0.0f };
				const ShakeTrace s = shake_trace(p, f->assets.bank, em, ba::ListenerState{}, 400);
				const float pitch = s.peak(&ba::PatchHaptics::shake_pitch);
				MESSAGE(p->name, " passing at ", distance, " m: CameraShake peaks pitch ", pitch, ", yaw ",
						s.peak(&ba::PatchHaptics::shake_yaw), ", roll ", s.peak(&ba::PatchHaptics::shake_roll),
						" over ", s.shaking(), " of ", s.blocks.size(), " blocks");
				CHECK(s.finished);
				if (distance < 1.0f) {
					CHECK(s.shaking() > 0);
					CHECK(pitch > 0.0f);
					CHECK(pitch < 0.1f);
				} else {
					CHECK(s.shaking() == 0);
				}
			}
		}
		check_game_unchanged(*f);
	}

	TEST_CASE("camera shake from explosions: Metro's hand grenade patch shakes within the R16-WH-shake D falloff, "
			  "delayed by distance, none from 45 m, and an explosion 5 m away reaches the router's shake table") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		std::string_view grenade;
		for (const auto &[def, names] : f->detonation_sounds) {
			for (const std::string &n : names) {
				if (n.find("explosion_handgrenade") != std::string::npos && f->assets.impacts->find(n)) {
					grenade = n;
				}
			}
		}
		REQUIRE_MESSAGE(!grenade.empty(), "no detonation names explosion_handgrenade");
		const std::shared_ptr<const SoundProgram> program = f->assets.impacts->find(grenade);
		const double update_s = double(ba::kBlockFrames) / double(ba::kMixRate);
		const auto near = [](float p_d) { return (std::clamp(p_d, 5.0f, 45.0f) - 5.0f) / 40.0f; };
		std::vector<float> yaw_peaks;
		for (const float d : { 5.0f, 10.0f, 20.0f, 30.0f, 40.0f, 45.0f, 60.0f }) {
			ba::EmitterState em;
			em.position = ba::Vec3{ d, 0.0f, 0.0f };
			const ShakeTrace s = shake_trace(program, f->assets.bank, em, ba::ListenerState{}, 400);
			const double g = std::pow(1.0 - double(near(d)), 4.0);
			const double release = 0.8 - 0.5 * double(near(d));
			const double delay = 3.0 * (std::clamp(double(d), 20.0, 1020.0) - 20.0) / 1000.0;
			MESSAGE(grenade, " at ", d, " m: peaks pitch ", s.peak(&ba::PatchHaptics::shake_pitch), ", yaw ",
					s.peak(&ba::PatchHaptics::shake_yaw), ", roll ", s.peak(&ba::PatchHaptics::shake_roll), " over ",
					s.shaking(), " of ", s.blocks.size(), " blocks, first at ", double(s.first_shaking()) * update_s,
					" s; G ", g, ", release ", release, " s, delay ", delay, " s");
			yaw_peaks.push_back(s.peak(&ba::PatchHaptics::shake_yaw));
			if (g == 0.0) {
				CHECK(s.shaking() == 0);
				continue;
			}
			CHECK(s.shaking() > 0);
			// WHY: the Timer ticks on the first update past its period and the envelopes follow on the next one; notes
			// R16-WH-shake let each node of a graph pass lag by up to one audio update.
			const double onset = double(s.first_shaking()) * update_s;
			CHECK(onset >= delay);
			CHECK(onset <= delay + 2.0 * update_s + 1e-9);
			for (size_t b = s.first_shaking(); b < s.blocks.size(); ++b) {
				const double since = double(b - s.first_shaking()) * update_s - update_s;
				const double e1 = std::clamp(1.0 - since / release, 0.0, 1.0);
				const double amp = g * e1 * e1 * e1;
				const ba::PatchHaptics &h = s.blocks[b];
				CHECK_MESSAGE(std::fabs(h.shake_yaw) <= 0.125 * amp + 1e-6, "block ", b, " yaw ", h.shake_yaw);
				CHECK_MESSAGE(std::fabs(h.shake_roll) <= 0.06 * amp + 1e-6, "block ", b, " roll ", h.shake_roll);
				CHECK_MESSAGE(std::fabs(h.shake_pitch) <= 0.8 * amp + 1e-6, "block ", b, " pitch ", h.shake_pitch);
			}
		}
		for (size_t i = 1; i < 5; ++i) {
			CHECK(yaw_peaks[i] < yaw_peaks[i - 1]);
		}

		std::array<float, 2> router_yaw{};
		std::array<uint32_t, 2> router_sources{};
		for (const int i : { 0, 1 }) {
			GameRig rig(*f, nullptr);
			rig.listener.position = { 0.0f, 0.0f, 0.0f };
			std::vector<NetShooter> nobody;
			NetStream net;
			std::vector<host::PresentEvent> events;
			std::vector<ba::EffectSoundRequest> effects;
			const double t_start = 600.25;
			for (uint64_t fi = 0; fi < uint64_t(3 * 60); ++fi) {
				const double t = t_start + double(fi);
				const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
				events.clear();
				effects.clear();
				net.advance(t, nobody, events);
				net.publish(t, now_ns, nobody);
				if (fi == 30) {
					ba::EffectSoundRequest q;
					q.patch = grenade;
					q.effect = 1;
					q.position = { i == 0 ? 5.0f : 50.0f, 0.0f, 0.0f };
					effects.push_back(q);
				}
				rig.frame(*net.frame, now_ns, events, 0, {}, effects);
				const ba::CameraShake c = rig.router->haptics().step(1.0f / 60.0f, 1.0f);
				router_yaw[size_t(i)] = std::max(router_yaw[size_t(i)], std::fabs(c.yaw));
				router_sources[size_t(i)] = std::max(router_sources[size_t(i)], c.sources);
				net.trim(nobody);
			}
			CHECK(rig.impacts->stats().effect_sounds == 1);
		}
		MESSAGE("router: grenade at 5 m yaw peak ", router_yaw[0], " from ", router_sources[0], " sources; at 50 m ",
				router_yaw[1], " from ", router_sources[1]);
		CHECK(router_sources[0] == 1);
		CHECK(router_yaw[0] > 0.0f);
		CHECK(router_yaw[0] <= 0.125f + 1e-6f);
		CHECK(router_sources[1] == 0);
		check_game_unchanged(*f);
	}

	TEST_CASE("camera shake from an own hit: OwnHitAudio on the game's mixer and pool starts BulletImpact for a bullet "
			  "hit, whose CameraShake reaches the router's table; a blast hit starts nothing and shakes nothing") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		std::vector<std::string> report;
		Result<ba::SoldierAudioAssets> soldier = ba::load_soldier_audio(f->metro->db(), *f->gunplay->materials, report);
		REQUIRE_MESSAGE(soldier.ok(), (soldier.ok() ? std::string() : soldier.error().message));
		REQUIRE(soldier->own_hit);
		std::array<uint32_t, 2> sources{};
		std::array<float, 2> pitch{};
		for (const int i : { 0, 1 }) {
			GameRig rig(*f, nullptr);
			rig.listener.position = { 0.0f, 1.6f, 0.0f };
			ba::OwnHitAudio own(*rig.mixer, soldier->own_hit, f->assets.bank, f->tuning, *rig.pool);
			std::vector<NetShooter> nobody;
			NetStream net;
			std::vector<host::PresentEvent> events;
			const double t_start = 600.25;
			for (uint64_t fi = 0; fi < uint64_t(2 * 60); ++fi) {
				const double t = t_start + double(fi);
				const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
				events.clear();
				net.advance(t, nobody, events);
				net.publish(t, now_ns, nobody);
				if (fi == 30) {
					host::PresentEvent e;
					e.kind = host::PresentKind::Hit;
					e.timeline = host::PresentTimeline::Immediate;
					e.flags = host::present_flags::kOwnVictim;
					e.slot = 3;
					e.aux = 0;
					e.id = 9;
					e.extra = 5000;
					e.pos[1] = 1.3f;
					bf3::present::set_hit_record(e,
							bf3::present::HitRecord{ i == 0 ? sw::DamageKind::Bullet : sw::DamageKind::Blast, 0, 2,
									{ 0.0f, 0.0f, 1.0f }, true });
					own.on_events(
							std::span<const host::PresentEvent>(&e, 1), {}, rig.listener, rig.mixer->earliest_frame());
				}
				rig.frame(*net.frame, now_ns, events, 0);
				const ba::CameraShake c = rig.router->haptics().step(1.0f / 60.0f, 1.0f);
				sources[size_t(i)] = std::max(sources[size_t(i)], c.sources);
				pitch[size_t(i)] = std::max(pitch[size_t(i)], std::fabs(c.pitch));
				net.trim(nobody);
			}
			CHECK(own.stats().starts == (i == 0 ? 1u : 0u));
		}
		MESSAGE("own hit: bullet shakes from ", sources[0], " sources, pitch peak ", pitch[0], "; blast ", sources[1]);
		CHECK(sources[0] == 1);
		CHECK(pitch[0] > 0.0f);
		CHECK(pitch[0] <= 0.05f + 0.02f);
		CHECK(sources[1] == 0);
		check_game_unchanged(*f);
	}

	TEST_CASE("camera shake from firing: no gun patch of Metro's weapon table carries a CameraShake node, only the "
			  "launchers notes R16-WH-shake E lists may") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const std::array<std::string_view, 5> launchers{ "m136", "at4", "smaw", "m224", "tow" };
		std::set<std::string> shaking, all;
		for (const ba::WeaponAudioDef &d : f->assets.table->defs) {
			if (!d.program) {
				continue;
			}
			all.insert(d.program->name);
			if (std::any_of(d.program->nodes.begin(), d.program->nodes.end(),
						[](const SoundNode &n) { return n.type == SoundNodeType::CameraShake; })) {
				shaking.insert(d.program->name);
			}
		}
		std::string list;
		for (const std::string &n : shaking) {
			list += " " + n;
			CHECK_MESSAGE(std::any_of(launchers.begin(), launchers.end(),
								  [&](std::string_view l) { return to_lower_ascii(n).find(l) != std::string::npos; }),
					n);
		}
		MESSAGE(all.size(), " weapon patches, with a CameraShake node:", list);
		CHECK(all.contains(kM16Patch));
		CHECK_FALSE(shaking.contains(kM16Patch));
		check_game_unchanged(*f);
	}

	TEST_CASE("sound categories from Metro's weapon table: the M67 is an explosive, the M16A3 a gun") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		ba::SoundCategoryTable cats;
		cats.add_weapons(*f->assets.table);
		const ba::WeaponAudioDef *m67 = nullptr;
		for (const ba::WeaponAudioDef &d : f->assets.table->defs) {
			if (d.program && d.program->name == "sound/weapons/handheld/m67/m67") {
				m67 = &d;
			}
		}
		REQUIRE(m67 != nullptr);
		CHECK(m67->explosive);
		CHECK(cats.category(m67->program->name, "", 25.0f) == ba::SoundCategory::Explosion);
		CHECK(cats.category(kM16Patch, "", 25.0f) == ba::SoundCategory::BotGun);
		CHECK(cats.category(kM16Patch, "", 0.0f) == ba::SoundCategory::OwnGun);
		size_t explosives = 0;
		for (const ba::WeaponAudioDef &d : f->assets.table->defs) {
			explosives += d.explosive ? 1u : 0u;
		}
		MESSAGE(explosives << " explosive defs in Metro TDM's weapon audio table");
		CHECK(explosives >= 1);
	}

	TEST_CASE("tuning max_voices 64 caps the cull at 64") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		std::ifstream cfg(OPENBF3_AUDIO_TUNING_CFG, std::ios::binary);
		REQUIRE(cfg.good());
		std::stringstream text;
		text << cfg.rdbuf();
		std::string edited = text.str();
		const size_t key = edited.find("max_voices = 128");
		REQUIRE(key != std::string::npos);
		edited.replace(key, std::strlen("max_voices = 128"), "max_voices = 64");
		const Result<ba::AudioTuning> tuned = ba::parse_audio_tuning(edited);
		REQUIRE(tuned.ok());
		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(*tuned);
		CHECK(sizes == ba::GameMixerSizes{ 64, 64, 64, 128 });
		CHECK(ba::game_mixer_sizes(*tuned, 8, 48) == ba::GameMixerSizes{ 8, 8, 8, 48 });
		CHECK(ba::game_mixer_config(*tuned, sizes, 8192).max_voices == 64);
		CHECK(ba::game_mixer_config(*tuned, sizes, 8192).max_instances == 128);
		const ba::WeaponAudioTable &table = *f->assets.table;
		std::vector<uint16_t> automatic;
		for (const ba::KitAudioItem &item : f->assets.kits.items) {
			const ba::WeaponAudioDef &d = table.defs[item.def];
			if (!item.one_shot && d.form == ba::WeaponAudioForm::Driver && d.fire_mode != ba::WeaponFireMode::Single &&
					std::find(automatic.begin(), automatic.end(), item.def) == automatic.end()) {
				automatic.push_back(item.def);
			}
		}
		REQUIRE(automatic.size() >= 4);
		const auto crowd = [&](const ba::AudioTuning &p_tuning) {
			WholeMix tap;
			GameRig rig(*f, &tap);
			use_game_mixer(rig, &tap, &p_tuning);
			const ba::Vec3 eye{ 0.0f, 1.6f, 0.0f };
			rig.listener = listener_of(godot_view_basis(0.0f), eye);
			const double t_start = 600.25;
			constexpr uint32_t kShooters = 40;
			std::vector<NetShooter> shooters(kShooters);
			for (uint32_t i = 0; i < kShooters; ++i) {
				NetShooter &s = shooters[i];
				s.slot = uint8_t(1 + i);
				s.def = automatic[i % automatic.size()];
				s.state.life = 1;
				const float a = 6.2831853f * float(i) / float(kShooters);
				const float r = 4.0f + 1.5f * float(i);
				const ba::Vec3 feet{ r * std::sin(a), 0.0f, r * std::cos(a) };
				s.state.position = { feet.x, feet.y, feet.z };
				s.state.yaw = yaw16_towards(feet, eye);
				const double iv = std::max(0.05, table.defs[s.def].shot_interval_s);
				s.burst(sw::SimTime(std::llround((t_start + 30.0 + double(i)) * double(sw::kTimeUnitsPerTick))), 30u,
						sw::SimTime(std::llround(iv * double(sw::kTimeUnitsPerSecond))));
			}
			rig.mixer->record_cuts(true);
			std::vector<ba::MixerCutEvent> cuts;
			NetStream net;
			std::vector<host::PresentEvent> events;
			for (uint64_t fi = 0; fi < uint64_t(4 * 60); ++fi) {
				const double t = t_start + double(fi);
				const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
				events.clear();
				net.advance(t, shooters, events);
				net.publish(t, now_ns, shooters);
				rig.frame(*net.frame, now_ns, events, 0);
				drain_cuts(*rig.mixer, cuts);
				net.trim(shooters);
			}
			const ba::MixerProfile prof = ba::read_mixer_profile(rig.mixer->stats());
			const uint64_t cap =
					prof.culled_cap + uint64_t(std::count_if(cuts.begin(), cuts.end(), [](const ba::MixerCutEvent &e) {
						return e.kind == ba::MixerCutKind::Park && e.reason == uint8_t(ba::CullVerdict::Cap);
					}));
			MESSAGE("max_voices " << p_tuning.max_voices << ": live voices max " << prof.live_voices_max << ", " << cap
								  << " cap culls and parks, " << prof.culled_precull << " below the window");
			return std::pair{ prof.live_voices_max, cap };
		};
		const auto [live64, cap64] = crowd(*tuned);
		const auto [live128, cap128] = crowd(f->tuning);
		CHECK(live64 <= 64);
		CHECK(cap64 > 0);
		CHECK(live128 > 64);
		CHECK(cap128 < cap64);
		check_game_unchanged(*f);
	}

	TEST_CASE("a burst: twelve shooters with eight weapons 4 to 30 m around the listener and the own M16A3 fire "
			  "together in quick succession; no click, clip or late block") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const ba::WeaponAudioTable &table = *f->assets.table;
		const uint16_t m16 = def_of_patch(table, kM16Patch);
		REQUIRE(m16 != sw::kNoWeapon);
		std::vector<uint16_t> automatic, other;
		for (const ba::KitAudioItem &item : f->assets.kits.items) {
			const ba::WeaponAudioDef &d = table.defs[item.def];
			if (item.one_shot || d.form == ba::WeaponAudioForm::None || item.def == m16) {
				continue;
			}
			std::vector<uint16_t> &to =
					d.form == ba::WeaponAudioForm::Driver && d.fire_mode != ba::WeaponFireMode::Single ? automatic
																									   : other;
			if (std::find(to.begin(), to.end(), item.def) == to.end()) {
				to.push_back(item.def);
			}
		}
		REQUIRE(automatic.size() >= 5);
		REQUIRE(other.size() >= 3);
		std::vector<uint16_t> weapons(automatic.begin(), automatic.begin() + 5);
		weapons.insert(weapons.end(), other.begin(), other.begin() + 3);
		WholeMix tap;
		GameRig rig(*f, &tap);
		use_game_mixer(rig, &tap);
		const ba::Vec3 eye{ 0.0f, 1.6f, 0.0f };
		rig.listener = listener_of(godot_view_basis(0.3f), eye);
		const double t_start = 600.25;
		const auto at = [&](double p_s) {
			return sw::SimTime(std::llround((t_start + p_s * 60.0) * double(sw::kTimeUnitsPerTick)));
		};
		constexpr uint32_t kShooters = 12;
		const float dist[kShooters] = { 4.0f, 6.0f, 8.0f, 10.0f, 12.0f, 15.0f, 18.0f, 21.0f, 24.0f, 27.0f, 30.0f,
			5.0f };
		std::vector<NetShooter> shooters(kShooters);
		for (uint32_t i = 0; i < kShooters; ++i) {
			NetShooter &s = shooters[i];
			s.slot = uint8_t(1 + i);
			s.def = weapons[i % weapons.size()];
			s.state.life = 1;
			const float a = 6.2831853f * float(i) / float(kShooters);
			const ba::Vec3 feet{ dist[i] * std::sin(a), 0.0f, dist[i] * std::cos(a) };
			s.state.position = { feet.x, feet.y, feet.z };
			s.state.yaw = yaw16_towards(feet, eye);
			const ba::WeaponAudioDef &d = table.defs[s.def];
			const bool automatic_fire =
					d.form == ba::WeaponAudioForm::Driver && d.fire_mode != ba::WeaponFireMode::Single;
			const double iv = automatic_fire ? std::max(0.05, d.shot_interval_s) : std::max(0.15, d.shot_interval_s);
			const sw::SimTime interval = sw::SimTime(std::llround(iv * double(sw::kTimeUnitsPerSecond)));
			for (const double volley : { 1.0, 4.0, 7.0 }) {
				s.burst(at(volley + 0.04 * double(i)), automatic_fire ? 25u : 6u, interval);
			}
		}
		const sw::SimTime m16_iv =
				sw::SimTime(std::llround(table.defs[m16].shot_interval_s * double(sw::kTimeUnitsPerSecond)));
		std::vector<sw::SimTime> own;
		for (const double volley : { 1.5, 4.5, 7.5 }) {
			for (int k = 0; k < 20; ++k) {
				own.push_back(at(volley) + sw::SimTime(k) * m16_iv);
			}
		}
		rig.mixer->record_cuts(true);
		std::vector<ba::MixerCutEvent> cuts;
		NetStream net;
		std::vector<host::PresentEvent> events;
		size_t own_next = 0;
		uint32_t own_id = 1;
		const auto t0 = std::chrono::steady_clock::now();
		for (uint64_t fi = 0; fi < uint64_t(12 * 60); ++fi) {
			const double t = t_start + double(fi);
			const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
			events.clear();
			net.advance(t, shooters, events);
			net.publish(t, now_ns, shooters);
			const host::PresentClock c = host::present_clock(*net.frame, now_ns);
			while (own_next < own.size() && own[own_next] <= c.predicted) {
				host::PresentEvent e;
				e.kind = host::PresentKind::OwnShot;
				e.timeline = host::PresentTimeline::Predicted;
				e.def = m16;
				e.id = own_id++;
				e.time = own[own_next++];
				events.push_back(e);
			}
			const bool trigger = own_next > 0 && own_next < own.size() && own[own_next] - own[own_next - 1] <= m16_iv;
			net.frame->own_weapons_valid = true;
			net.frame->own_weapons_curr.timers[0].flags = trigger ? sw::slot_flags::kTriggerDown : 0;
			rig.frame(*net.frame, now_ns, events, 0);
			drain_cuts(*rig.mixer, cuts);
			net.trim(shooters);
		}
		const double wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		const ba::WeaponAudioStats &ws = rig.router->stats();
		MESSAGE("burst: " << kShooters << " shooters, " << weapons.size() << " weapons, own M16A3");
		MESSAGE("burst router: bursts " << ws.bursts << ", own bursts " << ws.own_bursts << ", rounds "
										<< ws.event_rounds << ", culled " << ws.culled << ", stolen " << ws.stolen
										<< ", refusals " << ws.mixer_refusals << ", peak weapon voices "
										<< ws.peak_weapon_voices);
		check_clean_mix("burst", rig, tap, cuts, wall_s);
		CHECK(ws.bursts >= kShooters * 3);
		CHECK(ws.own_bursts == 3);
		CHECK(ws.mixer_refusals == 0);
		check_game_unchanged(*f);
	}

	TEST_CASE("a burst of surface impacts: every material's impact sound 1 to 15 m round a still, then a turning "
			  "listener, and bots' misses landing round it; no click, clip or late block") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		std::vector<std::string_view> patches;
		for (const std::string &n : f->impact_names) {
			if (f->assets.impacts->find(n)) {
				patches.push_back(n);
			}
		}
		REQUIRE(!patches.empty());
		const ba::WeaponAudioTable &table = *f->assets.table;
		std::vector<uint16_t> automatic;
		for (const ba::KitAudioItem &item : f->assets.kits.items) {
			const ba::WeaponAudioDef &d = table.defs[item.def];
			if (!item.one_shot && d.form == ba::WeaponAudioForm::Driver && d.fire_mode != ba::WeaponFireMode::Single &&
					std::find(automatic.begin(), automatic.end(), item.def) == automatic.end()) {
				automatic.push_back(item.def);
			}
		}
		REQUIRE(automatic.size() >= 3);
		const ba::Vec3 eye{ 0.0f, 1.6f, 0.0f };
		const double t_start = 600.25;
		const auto at = [&](double p_s) {
			return sw::SimTime(std::llround((t_start + p_s * 60.0) * double(sw::kTimeUnitsPerTick)));
		};
		std::mt19937_64 rng(0x1A9ACu);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		std::vector<uint64_t> played(patches.size(), 0);
		size_t next_patch = 0;
		const auto request = [&](float p_near, float p_far, float p_height, sw::SimTime p_time) {
			ba::ImpactSoundRequest r;
			r.patch = patches[next_patch];
			++played[next_patch];
			next_patch = (next_patch + 1) % patches.size();
			const float a = 6.2831853f * unit(rng), d = p_near + (p_far - p_near) * unit(rng);
			r.position = { eye.x + d * std::sin(a), p_height * unit(rng), eye.z + d * std::cos(a) };
			r.seed = rng();
			r.time = p_time;
			r.timeline = host::PresentTimeline::Render;
			return r;
		};
		for (const bool misses : { false, true }) {
			const std::string what = misses ? "misses" : "surfaces";
			WholeMix tap;
			GameRig rig(*f, &tap);
			use_game_mixer(rig, &tap);
			rig.listener = listener_of(godot_view_basis(0.3f), eye);
			std::vector<NetShooter> shooters(misses ? 10 : 0);
			for (uint32_t i = 0; i < shooters.size(); ++i) {
				NetShooter &s = shooters[i];
				s.slot = uint8_t(1 + i);
				s.def = automatic[i % automatic.size()];
				s.state.life = 1;
				const float a = 6.2831853f * float(i) / float(shooters.size()), r = 8.0f + 3.0f * float(i);
				const ba::Vec3 feet{ r * std::sin(a), 0.0f, r * std::cos(a) };
				s.state.position = { feet.x, feet.y, feet.z };
				s.state.yaw = yaw16_towards(feet, eye);
				const double iv = std::max(0.05, table.defs[s.def].shot_interval_s);
				const sw::SimTime interval = sw::SimTime(std::llround(iv * double(sw::kTimeUnitsPerSecond)));
				for (const double volley : { 1.0, 4.0, 7.0, 10.0 }) {
					s.burst(at(volley + 0.07 * double(i)), 25u, interval);
				}
			}
			rig.mixer->record_cuts(true);
			std::vector<ba::MixerCutEvent> cuts;
			NetStream net;
			std::vector<host::PresentEvent> events;
			std::vector<ba::ImpactSoundRequest> impacts;
			uint64_t sent = 0;
			const auto t0 = std::chrono::steady_clock::now();
			for (uint64_t fi = 0; fi < uint64_t(14 * 60); ++fi) {
				const double t = t_start + double(fi);
				const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
				events.clear();
				impacts.clear();
				net.advance(t, shooters, events);
				net.publish(t, now_ns, shooters);
				const host::PresentClock c = host::present_clock(*net.frame, now_ns);
				if (fi >= 5 * 60) {
					rig.listener =
							listener_of(godot_view_basis(0.3f + 0.9f * float(std::sin(double(fi) / 60.0 * 1.3))), eye);
				}
				if (misses) {
					for (const host::PresentEvent &e : events) {
						if (e.kind == host::PresentKind::RemoteShot) {
							impacts.push_back(request(0.5f, 4.0f, 2.5f, e.time));
						}
					}
				} else if ((fi >= 60 && fi < 4 * 60) || (fi >= 5 * 60 && fi < 9 * 60) ||
						(fi >= 10 * 60 && fi < 13 * 60)) {
					const uint32_t per_frame = fi < 5 * 60 ? 1u : (fi < 10 * 60 ? 2u : 4u);
					for (uint32_t k = 0; k < per_frame; ++k) {
						impacts.push_back(request(1.0f, 15.0f, 3.0f, c.render));
					}
				}
				sent += impacts.size();
				rig.frame(*net.frame, now_ns, events, 0, impacts);
				drain_cuts(*rig.mixer, cuts);
				net.trim(shooters);
			}
			const double wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
			const ba::ImpactAudioStats &is = rig.impacts->stats();
			const ba::WeaponAudioStats &ws = rig.router->stats();
			MESSAGE(what << ": " << patches.size() << " impact patches, " << sent << " impacts sent, " << is.impacts
						 << " played, refused " << is.refused << ", unknown " << is.unknown_patches << "; bursts "
						 << ws.bursts << ", rounds " << ws.event_rounds << ", refusals " << ws.mixer_refusals);
			check_clean_mix(what, rig, tap, cuts, wall_s);
			std::map<ba::InstanceHandle, std::string> sounding;
			for (const ba::MixerCutEvent &e : cuts) {
				if (e.kind == ba::MixerCutKind::Start &&
						e.frame + uint64_t(2 * ba::kMixRate) < uint64_t(tap.mix.size() / 2) &&
						bf3::core::to_lower_ascii(e.program).find("bullet_impacts") != std::string::npos) {
					sounding[e.handle] = e.program;
				} else if (e.kind == ba::MixerCutKind::Finish || e.kind == ba::MixerCutKind::Drop ||
						e.kind == ba::MixerCutKind::Kill || e.kind == ba::MixerCutKind::Fade ||
						e.kind == ba::MixerCutKind::Cull) {
					sounding.erase(e.handle);
				}
			}
			for (const auto &[h, program] : sounding) {
				MESSAGE(what << ": impact " << h << " " << program
							 << " started more than 2 s before the end and still sounds");
			}
			CHECK(sounding.empty());
			CHECK(sent > 0);
			CHECK(is.impacts == sent);
			CHECK(is.refused == 0);
			CHECK(is.unknown_patches == 0);
			CHECK(ws.mixer_refusals == 0);
			CHECK(ws.bursts >= shooters.size() * 4);
		}
		CHECK(std::count(played.begin(), played.end(), uint64_t(0)) == 0);
		check_game_unchanged(*f);
	}

	TEST_CASE("24 soldiers for 60 s with grenades bursting 3 to 60 m away: every sound ends by the data's rules, none "
			  "killed by the one-shot pool or the router") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const ba::WeaponAudioTable &table = *f->assets.table;
		std::vector<uint16_t> drivers, one_shots;
		for (const ba::KitAudioItem &item : f->assets.kits.items) {
			const ba::WeaponAudioForm form = table.defs[item.def].form;
			(form == ba::WeaponAudioForm::Driver ? drivers : one_shots).push_back(item.def);
		}
		REQUIRE(!drivers.empty());
		std::vector<uint16_t> grenades;
		std::string grenade_line;
		for (const auto &[def, names] : f->detonation_sounds) {
			const bool known = std::all_of(names.begin(), names.end(),
					[&](const std::string &n) { return f->assets.impacts->find(n) != nullptr; });
			if (def < table.defs.size() && table.defs[def].explosive && known) {
				grenades.push_back(def);
				grenade_line += " " + std::to_string(def) + ":";
				for (const std::string &n : names) {
					grenade_line += " " + n;
				}
			}
		}
		MESSAGE("detonations with effect sounds:" << grenade_line);
		REQUIRE(!grenades.empty());
		GameRig rig(*f, nullptr);
		use_game_mixer(rig, nullptr);
		rig.listener.position = { 0.0f, 1.6f, 0.0f };
		rig.mixer->record_cuts(true);
		ba::SoundCategoryTable categories;
		categories.add_weapons(table);
		ba::SoundFateLedger ledger;
		ledger.set_categories(&categories);
		std::mt19937_64 rng(0x24u);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		const double t_start = 600.25;
		constexpr int kSeconds = 60;
		constexpr uint32_t kShooters = 23;
		std::vector<NetShooter> shooters(kShooters);
		for (uint32_t i = 0; i < kShooters; ++i) {
			NetShooter &s = shooters[i];
			s.slot = uint8_t(1 + i);
			s.state.life = 1;
			const float r = 3.0f + 97.0f * unit(rng);
			const float a = 6.2831853f * unit(rng);
			s.state.position = { r * std::sin(a), 0.0f, r * std::cos(a) };
			s.state.yaw = uint16_t(rng());
			const bool one_shot = !one_shots.empty() && i % 9 == 4;
			s.def = one_shot ? one_shots[i % one_shots.size()] : drivers[i % drivers.size()];
			const double iv = one_shot ? 1.0 : std::max(0.06, table.defs[s.def].shot_interval_s);
			const sw::SimTime interval = sw::SimTime(std::llround(iv * double(sw::kTimeUnitsPerSecond)));
			for (double t = t_start + 30.0 + 120.0 * unit(rng); t < t_start + kSeconds * 60.0 - 120.0;) {
				const bool automatic = table.defs[s.def].fire_mode != ba::WeaponFireMode::Single;
				const uint32_t rounds = one_shot
						? 1u
						: (automatic ? 5u + uint32_t(unit(rng) * 30.0f) : 1u + uint32_t(unit(rng) * 10.0f));
				s.burst(sw::SimTime(std::llround(t * double(sw::kTimeUnitsPerTick))), rounds, interval);
				t += double(rounds) * iv * 60.0 + 60.0 + 180.0 * unit(rng);
			}
		}
		std::vector<std::string_view> impact_names;
		for (const std::string &n : f->impact_names) {
			if (f->assets.impacts->find(n)) {
				impact_names.push_back(n);
			}
		}
		NetStream net;
		std::vector<host::PresentEvent> events;
		std::vector<ba::ImpactSoundRequest> impacts;
		std::vector<ba::EffectSoundRequest> effects;
		std::array<ba::MixerCutEvent, 512> cuts;
		const auto drain_cuts = [&] {
			for (size_t n = rig.mixer->poll_cuts(cuts); n > 0; n = rig.mixer->poll_cuts(cuts)) {
				for (size_t k = 0; k < n; ++k) {
					ledger.note(cuts[k], {});
				}
			}
		};
		uint32_t detonation_id = 1;
		uint64_t near_detonations = 0, effect_requests = 0;
		const uint64_t frames = uint64_t(kSeconds) * 60;
		for (uint64_t fi = 0; fi < frames + 6 * 60; ++fi) {
			const double t = t_start + double(fi);
			const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
			events.clear();
			impacts.clear();
			effects.clear();
			net.advance(t, shooters, events);
			net.publish(t, now_ns, shooters);
			const host::PresentClock c = host::present_clock(*net.frame, now_ns);
			if (fi < frames && !impact_names.empty() && fi % 6 == 0) {
				ba::ImpactSoundRequest r;
				r.patch = impact_names[size_t(rng() % impact_names.size())];
				r.position = { 60.0f * (unit(rng) - 0.5f), 0.0f, 60.0f * (unit(rng) - 0.5f) };
				r.seed = rng();
				r.time = c.render;
				r.timeline = host::PresentTimeline::Render;
				impacts.push_back(r);
			}
			if (fi < frames && fi % 90 == 45 && c.valid(host::PresentTimeline::Render)) {
				const bool near = (fi / 90) % 2 == 0;
				const float r = near ? 3.0f + 17.0f * unit(rng) : 20.0f + 40.0f * unit(rng);
				const float a = 6.2831853f * unit(rng);
				const uint16_t def = grenades[(fi / 90) % grenades.size()];
				host::PresentEvent e;
				e.kind = host::PresentKind::Detonation;
				e.timeline = host::PresentTimeline::Render;
				e.slot = shooters[(fi / 90) % kShooters].slot;
				e.def = def;
				e.id = detonation_id;
				e.time = c.render;
				e.pos[0] = r * std::sin(a);
				e.pos[1] = 0.0f;
				e.pos[2] = r * std::cos(a);
				events.push_back(e);
				const std::vector<std::string> &names = f->detonation_sounds.at(def);
				for (size_t k = 0; k < names.size(); ++k) {
					ba::EffectSoundRequest q;
					q.patch = names[k];
					q.effect = detonation_id;
					q.component = uint32_t(k);
					q.position = { e.pos[0], e.pos[1], e.pos[2] };
					effects.push_back(q);
					++effect_requests;
				}
				++detonation_id;
				near_detonations += near ? 1u : 0u;
			}
			rig.frame(*net.frame, now_ns, events, 0, impacts, effects);
			drain_cuts();
			net.trim(shooters);
		}
		const ba::WeaponAudioStats &ws = rig.router->stats();
		const ba::ImpactAudioStats &is = rig.impacts->stats();
		const ba::SoundFateTotals fates = ledger.totals(rig.mixer->clock(), ba::kMixRate);
		MESSAGE(ledger.format(fates));
		MESSAGE("router: bursts " << ws.bursts << " forgotten " << ws.forgotten << " stolen " << ws.stolen
								  << "; effect sounds " << is.effect_sounds << " (" << near_detonations << " of "
								  << detonation_id - 1 << " detonations within 20 m); pool: peak " << rig.pool->peak()
								  << " stolen " << rig.pool->stolen() << " forgotten " << rig.pool->forgotten() << "; "
								  << ba::format_mixer_cuts(rig.mixer->cut_stats()));
		CHECK(fates.other_drops() == 0);
		CHECK(fates.data_drops() > 0);
		CHECK(fates.categories[size_t(ba::SoundCategory::Other)].requested > 0);
		CHECK(fates.categories[size_t(ba::SoundCategory::Explosion)].requested > 0);
		CHECK(ledger.untracked() == 0);
		CHECK(ledger.overflows() == 0);
		CHECK(rig.pool->forgotten() == 0);
		CHECK(rig.pool->stolen() == 0);
		CHECK(rig.pool->failed() == 0);
		CHECK(ws.forgotten == 0);
		CHECK(ws.stolen == 0);
		CHECK(ws.mixer_refusals == 0);
		CHECK(ws.bursts > 50);
		CHECK(is.effect_sounds == effect_requests);
		CHECK(near_detonations >= 15);
		check_game_unchanged(*f);
	}

	TEST_CASE("64 shooters for 60 s: the voice limit, the one-shot pool and impacts under load, no refusal or overflow") {
		GameFixture *f = need_game_install();
		if (f == nullptr) {
			return;
		}
		const ba::WeaponAudioTable &table = *f->assets.table;
		std::vector<uint16_t> drivers, one_shots;
		for (const ba::KitAudioItem &item : f->assets.kits.items) {
			const ba::WeaponAudioForm form = table.defs[item.def].form;
			(form == ba::WeaponAudioForm::Driver ? drivers : one_shots).push_back(item.def);
		}
		REQUIRE(!drivers.empty());
		const uint16_t m16 = def_of_patch(table, kM16Patch);
		REQUIRE(m16 != sw::kNoWeapon);
		std::vector<std::string_view> impact_names;
		for (const std::string &n : f->impact_names) {
			if (f->assets.impacts->find(n)) {
				impact_names.push_back(n);
			}
		}
		struct Silent final : ba::MixTap {
			double sum = 0.0;
			uint64_t frames = 0, non_finite = 0;
			float peak = 0.0f;
			void on_block(const float *p, uint32_t n, uint64_t) override {
				for (uint32_t i = 0; i < n * 2; ++i) {
					if (!std::isfinite(p[i])) {
						++non_finite;
						continue;
					}
					sum += double(p[i]) * double(p[i]);
					peak = std::max(peak, std::fabs(p[i]));
				}
				frames += n;
			}
		} tap;
		GameRig rig(*f, &tap);
		use_game_mixer(rig, &tap);
		rig.listener.position = { 0.0f, 1.6f, 0.0f };
		std::mt19937_64 rng(0xA03u);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		const double t_start = 600.25;
		constexpr int kSeconds = 60;
		constexpr uint32_t kShooters = 63;
		std::vector<NetShooter> shooters(kShooters);
		for (uint32_t i = 0; i < kShooters; ++i) {
			NetShooter &s = shooters[i];
			s.slot = uint8_t(1 + i);
			s.state.life = 1;

			const float r = i % 2 == 0 ? 3.0f + 97.0f * unit(rng) : 100.0f + 800.0f * unit(rng);
			const float a = 6.2831853f * unit(rng);
			s.state.position = { r * std::sin(a), 0.0f, r * std::cos(a) };
			s.state.yaw = uint16_t(rng());

			const bool one_shot = !one_shots.empty() && i % 9 == 4;
			s.def = one_shot ? one_shots[i % one_shots.size()] : drivers[i % drivers.size()];
			const double iv = one_shot ? 1.0 : std::max(0.06, table.defs[s.def].shot_interval_s);
			const sw::SimTime interval = sw::SimTime(std::llround(iv * double(sw::kTimeUnitsPerSecond)));
			double t = t_start + 30.0 + 120.0 * unit(rng);
			while (t < t_start + kSeconds * 60.0 - 120.0) {

				const bool automatic = table.defs[s.def].fire_mode != ba::WeaponFireMode::Single;
				const uint32_t rounds = one_shot ? 1u : (automatic ? 5u + uint32_t(unit(rng) * 50.0f) : 1u + uint32_t(unit(rng) * 20.0f));
				s.burst(sw::SimTime(std::llround(t * double(sw::kTimeUnitsPerTick))), rounds, interval);
				t += double(rounds) * iv * 60.0 + 12.0 + 50.0 * unit(rng);
			}
		}

		std::vector<sw::SimTime> own_shots;
		for (double t = t_start + 40.0; t < t_start + kSeconds * 60.0 - 120.0;) {
			const uint32_t rounds = 3 + uint32_t(unit(rng) * 15.0f);
			for (uint32_t k = 0; k < rounds; ++k) {
				own_shots.push_back(sw::SimTime(std::llround((t + double(k) * 4.5) * double(sw::kTimeUnitsPerTick))));
			}
			t += double(rounds) * 4.5 + 30.0 + 90.0 * unit(rng);
		}

		rig.mixer->record_cuts(true);
		std::vector<ba::MixerCutEvent> pt1_cuts;
		const auto drain_cuts = [&] {
			std::array<ba::MixerCutEvent, 512> batch;
			for (size_t n = rig.mixer->poll_cuts(batch); n > 0; n = rig.mixer->poll_cuts(batch)) {
				pt1_cuts.insert(pt1_cuts.end(), batch.begin(), batch.begin() + std::ptrdiff_t(n));
			}
		};
		NetStream net;
		std::vector<host::PresentEvent> events;
		std::vector<ba::ImpactSoundRequest> impacts;
		size_t own_next = 0;
		uint32_t own_id = 1;
		uint64_t reloads = 0;
		const auto t0 = std::chrono::steady_clock::now();
		const uint64_t frames = uint64_t(kSeconds) * 60;
		for (uint64_t fi = 0; fi < frames; ++fi) {
			const double t = t_start + double(fi);
			const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
			events.clear();
			impacts.clear();

			if (fi % 97 == 0) {
				NetShooter &s = shooters[(fi / 97) % kShooters];
				++s.reload_count;
				++reloads;
			}
			net.advance(t, shooters, events);
			net.publish(t, now_ns, shooters);

			const host::PresentClock c = host::present_clock(*net.frame, now_ns);
			bool trigger = false;
			while (own_next < own_shots.size() && own_shots[own_next] <= c.predicted) {
				host::PresentEvent e;
				e.kind = host::PresentKind::OwnShot;
				e.timeline = host::PresentTimeline::Predicted;
				e.slot = 0;
				e.def = m16;
				e.id = own_id++;
				e.time = own_shots[own_next];
				events.push_back(e);
				++own_next;
			}
			if (own_next < own_shots.size() && own_next > 0 && own_shots[own_next] - own_shots[own_next - 1] < 5 * sw::kTimeUnitsPerTick) {
				trigger = true;
			}
			net.frame->own_weapons_valid = true;
			net.frame->own_weapons_curr.timers[0].flags = trigger ? sw::slot_flags::kTriggerDown : 0;

			if (!impact_names.empty() && fi % 3 == 0) {
				ba::ImpactSoundRequest r;
				r.patch = impact_names[size_t(rng() % impact_names.size())];
				r.position = { 60.0f * (unit(rng) - 0.5f), 0.0f, 60.0f * (unit(rng) - 0.5f) };
				r.seed = rng();
				r.time = c.render;
				r.timeline = host::PresentTimeline::Render;
				impacts.push_back(r);
			}
			rig.frame(*net.frame, now_ns, events, 0, impacts);
			drain_cuts();
			net.trim(shooters);
		}

		for (uint64_t fi = frames; fi < frames + 6 * 60; ++fi) {
			const double t = t_start + double(fi);
			const uint64_t now_ns = uint64_t(std::llround(t * kNsPerTick));
			events.clear();
			net.advance(t, shooters, events);
			net.publish(t, now_ns, shooters);
			net.frame->own_weapons_curr.timers[0].flags = 0;
			rig.frame(*net.frame, now_ns, events, 0);
			drain_cuts();
		}
		const double wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		const ba::MixerStats &ms = rig.mixer->stats();
		const ba::WeaponAudioStats &ws = rig.router->stats();
		const ba::ImpactAudioStats &is = rig.impacts->stats();
		const double rms_db = tap.frames > 0 ? 10.0 * std::log10(std::max(1e-30, tap.sum / double(tap.frames * 2))) : -999.0;
		char line[1200];
		std::snprintf(line, sizeof(line),
				"64 shooters, %d s + 6 s tails: wall %.2f s, %.1fx real time, max block %.3f ms of %.3f ms, late_blocks %llu (branch, unlocked, shared "
				"machine: indicative only)\n  mixer: blocks %llu short %llu late_commands %llu ring_overflows %llu starved %llu decode_errors %llu "
				"feedback_drops %llu peak_instances %u\n  router: bursts %llu culled %llu stolen %llu event_rounds %llu state_rounds %llu reloads %llu "
				"one_shots %llu refusals %llu\n  pool: peak %u stolen %llu failed %llu; impacts %llu unknown %llu; reload records %llu\n  mix: rms %.1f dBFS "
				"peak %.3f non-finite %llu",
				kSeconds, wall_s, double(kSeconds + 6) / std::max(1e-9, wall_s), double(ms.max_block_ns.load()) / 1e6, 512.0 / 48.0,
				(unsigned long long)ms.late_blocks.load(), (unsigned long long)ms.blocks.load(), (unsigned long long)ms.short_blocks.load(),
				(unsigned long long)ms.late_commands.load(), (unsigned long long)ms.ring_overflows.load(), (unsigned long long)ms.starved_voices.load(),
				(unsigned long long)ms.decode_errors.load(), (unsigned long long)ms.feedback_drops.load(), unsigned(ms.peak_instances.load()),
				(unsigned long long)ws.bursts, (unsigned long long)ws.culled, (unsigned long long)ws.stolen, (unsigned long long)ws.event_rounds,
				(unsigned long long)ws.state_rounds, (unsigned long long)ws.reloads, (unsigned long long)ws.one_shots, (unsigned long long)ws.mixer_refusals,
				unsigned(rig.pool->peak()), (unsigned long long)rig.pool->stolen(), (unsigned long long)rig.pool->failed(), (unsigned long long)is.impacts,
				(unsigned long long)is.unknown_patches, (unsigned long long)reloads, rms_db, double(tap.peak), (unsigned long long)tap.non_finite);
		MESSAGE(line);
		MESSAGE(ba::format_mixer_cuts(rig.mixer->cut_stats()));

		std::map<ba::InstanceHandle, std::vector<std::pair<uint64_t, bool>>> pt1_per;
		for (const ba::MixerCutEvent &e : pt1_cuts) {
			if (e.kind == ba::MixerCutKind::Pend || e.kind == ba::MixerCutKind::Resume) {
				pt1_per[e.handle].emplace_back(e.frame, e.kind == ba::MixerCutKind::Pend);
			}
		}
		uint64_t pt1_parks = 0, pt1_short_parks = 0, pt1_flaps = 0;
		size_t pt1_flapping = 0;
		for (const auto &[h, v] : pt1_per) {
			uint64_t mine = 0;
			for (size_t i = 0; i < v.size(); ++i) {
				pt1_parks += v[i].second ? 1 : 0;
				if (v[i].second && i + 1 < v.size() && !v[i + 1].second && v[i + 1].first - v[i].first < ba::kMixRate / 4) {
					++pt1_short_parks;
				}
				if (v[i].second && i >= 2 && !v[i - 1].second && v[i - 2].second && v[i].first - v[i - 2].first < ba::kMixRate) {
					++mine;
				}
			}
			pt1_flaps += mine;
			pt1_flapping += mine > 0 ? 1 : 0;
		}
		MESSAGE("PT1 snd: " << pt1_cuts.size() << " cuts recorded; " << pt1_parks << " parks of " << pt1_per.size() << " loops, " << pt1_short_parks
							<< " parked for < 0.25 s, " << pt1_flaps << " re-parks within 1 s on " << pt1_flapping << " loops");
		if (env_value("OPENBF3_PT1_CUT_FADE").empty() && env_value("OPENBF3_PT1_CAP_HOLD").empty() && env_value("OPENBF3_PT1_RESUME_MARGIN").empty() &&
				env_value("OPENBF3_PT1_LIMIT").empty()) {
			const ba::MixerCutStats &cs = rig.mixer->cut_stats();
			for (const ba::MixerCutKind k : { ba::MixerCutKind::Drop, ba::MixerCutKind::Pend, ba::MixerCutKind::Kill, ba::MixerCutKind::Finish, ba::MixerCutKind::Resume }) {
				INFO(ba::mixer_cut_kind_name(k));
				CHECK(cs.audible[size_t(k)].load() == 0);
			}
			CHECK(pt1_parks > 0);
			CHECK(pt1_short_parks * 20 <= pt1_parks);
			CHECK(pt1_flaps * 20 <= pt1_parks);
			CHECK(cs.event_drops.load() == 0);
			CHECK(cs.overs_out.load() == 0);
		}
		CHECK(ms.short_blocks.load() == 0);
		CHECK(ms.late_commands.load() == 0);
		CHECK(ms.ring_overflows.load() == 0);
		CHECK(ms.starved_voices.load() == 0);
		CHECK(ms.decode_errors.load() == 0);
		CHECK(ms.feedback_drops.load() == 0);
		CHECK(ms.peak_instances.load() <= ba::game_mixer_sizes(f->tuning).instances);
		CHECK(ws.mixer_refusals == 0);
		CHECK(ws.bursts > 100);

		CHECK(ws.culled + ms.culled_precull.load() + ms.culled_scope.load() + ms.culled_cap.load() > 0);
		CHECK(ws.reloads > 0);
		CHECK(is.impacts > 0);
		CHECK(rig.pool->failed() == 0);
		CHECK(tap.non_finite == 0);
		CHECK(tap.frames >= uint64_t(kSeconds) * ba::kMixRate);
		CHECK(rms_db > -60.0);
		if (gate_late_blocks()) {
			CHECK(ms.late_blocks.load() == 0);
		}

		{
			const ba::MixerProfile prof = ba::read_mixer_profile(ms);
			uint64_t hist_blocks = 0;
			for (const std::atomic<uint64_t> &h : ms.mix_ns_hist) {
				hist_blocks += h.load();
			}
			char a3line[700];
			std::snprintf(a3line, sizeof(a3line),
					"E11 (A3): %s\n  blocks %llu (histogram %llu), mix p99 share < %.2f (gate <= 0.10: %s), live voices max %u (gate <= 128), culled pre %llu / scope "
					"%llu / cap %llu, window now %.1f .. %.1f dB",
					ba::format_mixer_profile(prof).c_str(), (unsigned long long)prof.blocks, (unsigned long long)hist_blocks, prof.share_p99,
					gate_late_blocks() ? "gated" : "branch, indicative only", prof.live_voices_max, (unsigned long long)prof.culled_precull,
					(unsigned long long)prof.culled_scope, (unsigned long long)prof.culled_cap, double(prof.window_bottom_db), double(prof.window_top_db));
			MESSAGE(a3line);
			CHECK(hist_blocks == prof.blocks);
			CHECK(prof.live_voices_max <= ba::game_mixer_sizes(f->tuning).voices);
			CHECK(prof.live_voices_max > 0);
			CHECK(prof.culled_precull > 0);
			if (gate_late_blocks()) {
				CHECK(prof.share_p99 <= 0.10);
			}
		}
		check_game_unchanged(*f);
	}
}
