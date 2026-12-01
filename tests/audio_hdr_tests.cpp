#include "test_support.h"

#include "bf3/audio/audio_load.h"
#include "bf3/audio/dsp.h"
#include "bf3/audio/hdr_window.h"
#include "bf3/audio/master_mix.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/patch_instance.h"
#include "bf3/audio/voice_cull.h"
#include "bf3/core/audio/hdr_setting.h"
#include "bf3/core/audio/master_patch.h"
#include "bf3/core/audio/sound_ports.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/sound_scope.h"
#include "bf3/core/audio/sound_wave.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace bf3::core;
using namespace bf3::core::audio;
namespace cp = bf3::core::audio::port;
namespace ba = bf3::audio;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kStartHash = 1;
constexpr uint32_t kStopHash = 2;
constexpr double kBlockSeconds = double(ba::kBlockFrames) / double(ba::kMixRate);
// SOURCE: notes R4-D3 (a new sound never flagged audible keeps the 3 s blocked grace, then is suspended on the next
// update).
const int kBlockedGraceBlocks = int(std::ceil(3.0 / kBlockSeconds)) + 2;
constexpr int16_t kTonePeak = 16000;
constexpr size_t kToneFrames = 4800;

void put_be24(std::vector<uint8_t> &r, uint32_t v) {
	r.push_back(uint8_t(v >> 16));
	r.push_back(uint8_t(v >> 8));
	r.push_back(uint8_t(v));
}
void put_be32(std::vector<uint8_t> &r, uint32_t v) {
	r.push_back(uint8_t(v >> 24));
	put_be24(r, v & 0xffffff);
}
std::vector<uint8_t> pcm_stream(const std::vector<int16_t> &p_samples, uint32_t p_rate) {
	std::vector<uint8_t> r;
	const uint32_t frames = uint32_t(p_samples.size());
	r.push_back(0x48);
	put_be24(r, 12);
	r.push_back(2);
	r.push_back(uint8_t((p_rate >> 16) & 3));
	r.push_back(uint8_t(p_rate >> 8));
	r.push_back(uint8_t(p_rate));
	put_be32(r, frames);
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

struct ToneWave {
	std::shared_ptr<const WaveBank> bank;
	Guid partition;
};
ToneWave tone_wave() {
	SoundWaveInfo w;
	w.name = "a3_tone";
	static const uint8_t kPartition[16] = { 0xA3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
	w.partition = Guid::from_bytes(kPartition);
	w.channels = 1;
	std::vector<int16_t> samples(kToneFrames);
	for (size_t i = 0; i < samples.size(); ++i) {
		samples[i] = int16_t(std::lrint(double(kTonePeak) * std::sin(2.0 * kPi * 1000.0 * double(i) / 48000.0)));
	}
	const std::vector<uint8_t> chunk = pcm_stream(samples, 48000);
	WaveVariation var;
	var.chunk_index = 0;
	var.first_loop_segment = 0;
	var.last_loop_segment = 0;
	WaveSegment seg;
	seg.samples_offset = 0;
	seg.length_seconds = 4800.0f / 48000.0f;
	var.segments.push_back(seg);
	w.chunks.push_back(WaveChunkRef{ Guid{}, uint32_t(chunk.size()) });
	w.variations.push_back(var);
	std::vector<SoundWaveInfo> waves{ w };
	std::vector<std::vector<std::vector<uint8_t>>> bytes{ { chunk } };
	Result<std::shared_ptr<const WaveBank>> bank = WaveBank::from_memory(std::move(waves), std::move(bytes));
	REQUIRE_MESSAGE(bank.ok(), (bank.ok() ? std::string() : bank.error().message));
	return ToneWave{ *bank, w.partition };
}

struct Source {
	float loudness_db = 71.0f;
	bool enable_hdr = true;
	bool looping = true;
	uint8_t id = 1;
	float slope_db_per_m = 0.0f;
	float hf_occlusion = 0.0f;
	float obstruction_scale = 1.0f;
	float bypass = 0.0f;
	int8_t patch_looping = -1;
	bool persistent = false;
};

std::shared_ptr<const SoundProgram> source_program(const ToneWave &p_wave, const Source &p_src) {
	SoundProgram p;
	p.name = "a3_source";
	uint8_t guid[16] = { 0xA3, 0xA3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, p_src.id };
	p.partition = Guid::from_bytes(guid);
	p.loudness_db = p_src.loudness_db;
	p.is_looping = p_src.patch_looping < 0 ? p_src.looping : p_src.patch_looping != 0;
	p.is_persistent = p_src.persistent;
	p.start_event = kStartHash;
	p.stop_event = kStopHash;
	const uint16_t trig = uint16_t(p.registers++);
	p.inputs.push_back(SoundInput{ kStartHash, trig, 0.0f, true });
	const uint16_t stop = uint16_t(p.registers++);
	p.inputs.push_back(SoundInput{ kStopHash, stop, 0.0f, true });
	p.waves.push_back(SoundWaveRef{ p_wave.partition, "a3_tone" });
	const auto make = [&](SoundNodeType p_type, uint8_t p_option) {
		const SoundNodeTypeInfo &info = sound_node_type_info(p_type);
		SoundNode n;
		n.type = p_type;
		n.option = p_option;
		n.ports_begin = uint32_t(p.ports.size());
		n.ports_count = uint16_t(info.ports.size() + cp::extra_ports(p_type));
		p.ports.resize(p.ports.size() + n.ports_count);
		n.floats_begin = uint32_t(p.floats.size());
		n.floats_count = uint16_t(info.floats.size());
		p.floats.resize(p.floats.size() + n.floats_count, 0.0f);
		return n;
	};

	SoundVoice v;
	v.plugins_begin = uint32_t(p.plugins.size());
	for (const char *id : { "SnP1", "Rsp0", "Pau0", "Gai0", "LPB0", "VuM0", "Sen0" }) {
		SoundVoicePlugin pl;
		pl.id = (uint32_t(uint8_t(id[0])) << 24) | (uint32_t(uint8_t(id[1])) << 16) | (uint32_t(uint8_t(id[2])) << 8) | uint32_t(uint8_t(id[3]));
		pl.channels = 1;
		if (std::strcmp(id, "Sen0") == 0) {
			pl.connection = uint16_t(p.connections.size());
			p.connections.push_back(SoundConnection{ true, 0, MasterBus::GameMixMain });
		}
		p.plugins.push_back(pl);
	}
	v.plugins_count = 7;
	p.voices.push_back(v);
	p.voice_order.push_back(0);

	SoundNode s = make(SoundNodeType::Sampler, uint8_t(p_src.looping ? SamplerLoop::Forward : SamplerLoop::None));
	s.waves_begin = uint32_t(p.wave_refs.size());
	s.waves_count = 1;
	p.wave_refs.push_back(0);
	s.plugins_begin = uint32_t(p.plugin_refs.size());
	s.plugins_count = cp::kSamplerSlotPlugins;
	for (uint16_t k = 0; k < 4; ++k) {
		p.plugin_refs.push_back(SoundPluginRef{ 0, k });
	}
	p.floats[s.floats_begin + cp::SmpBasePitch] = 1.0f;
	p.ports[s.ports_begin + cp::SmpAmplitude] = SoundPort{ kNoRegister, 1.0f };
	p.ports[s.ports_begin + cp::SmpPitch] = SoundPort{ kNoRegister, 1.0f };
	p.ports[s.ports_begin + cp::SmpTrigger] = SoundPort{ trig, 0.0f };
	p.nodes.push_back(s);

	SoundNode o = make(SoundNodeType::FlatOutput, 0);
	o.output = 0;
	o.plugins_begin = uint32_t(p.plugin_refs.size());
	o.plugins_count = cp::kOutputPlugins;
	for (uint16_t k = 0; k < cp::kOutputPlugins; ++k) {
		p.plugin_refs.push_back(k == cp::OutMainSend ? SoundPluginRef{ 0, 6 }
						: k == cp::OutVu			 ? SoundPluginRef{ 0, 5 }
						: k == cp::OutLowPass		 ? SoundPluginRef{ 0, 4 }
													 : SoundPluginRef{});
	}
	p.ports[o.ports_begin] = SoundPort{ kNoRegister, p_src.bypass };
	p.nodes.push_back(o);
	SoundOutput out;
	out.node = uint32_t(p.nodes.size() - 1);
	out.kind = OutputKind::Flat;
	out.main_send = MasterBus::GameMixMain;
	out.main_send_plugin = SoundPluginRef{ 0, 6 };
	out.vu = SoundPluginRef{ 0, 5 };
	out.low_pass = SoundPluginRef{ 0, 4 };
	out.hf_damping_occlusion = p_src.hf_occlusion;
	out.enable_hdr = p_src.enable_hdr;
	if (p_src.slope_db_per_m != 0.0f) {
		out.attenuation.points = { { 0.0f, 0.0f, -p_src.slope_db_per_m }, { 1000.0f, -1000.0f * p_src.slope_db_per_m, -p_src.slope_db_per_m } };
	}
	p.outputs.push_back(out);
	REQUIRE_MESSAGE(validate_sound_program(p).ok(), (validate_sound_program(p).ok() ? std::string() : validate_sound_program(p).error().message));
	return std::make_shared<const SoundProgram>(std::move(p));
}

struct Recorder final : ba::MixTap {
	std::vector<float> left;
	void on_block(const float *p, uint32_t n, uint64_t) override {
		for (uint32_t i = 0; i < n; ++i) {
			left.push_back(p[size_t(i) * 2]);
		}
	}
	double rms_db(size_t p_from, size_t p_to) const {
		double sum = 0.0;
		p_to = std::min(p_to, left.size());
		for (size_t i = p_from; i < p_to; ++i) {
			sum += double(left[i]) * double(left[i]);
		}
		return p_to > p_from ? 10.0 * std::log10(std::max(1e-30, sum / double(p_to - p_from))) : -300.0;
	}
};

struct Rig {
	ToneWave wave = tone_wave();
	std::unique_ptr<ba::MixerCore> mixer;
	Recorder rec;
	std::vector<float> buf = std::vector<float>(size_t(ba::kBlockFrames) * 2);
	std::vector<ba::MixerFeedback> finished;

	explicit Rig(ba::MixerConfig p_config) {
		mixer = std::make_unique<ba::MixerCore>(p_config);
		mixer->set_tap(&rec);
	}
	~Rig() { mixer.reset(); }

	ba::InstanceHandle start(const Source &p_src, float p_distance = 1.0f, float p_x = 0.0f) {
		return start_program(source_program(wave, p_src), ba::kNoInstance, p_distance, p_x, p_src.obstruction_scale);
	}
	ba::InstanceHandle start_program(std::shared_ptr<const SoundProgram> p_program, ba::InstanceHandle p_join,
			float p_distance = 1.0f, float p_x = 0.0f, float p_obstruction_scale = 1.0f) {
		Result<std::unique_ptr<ba::PatchInstance>> inst =
				ba::PatchInstance::create(std::move(p_program), wave.bank, ba::AudioTuning{}, 7, ba::kMixRate);
		REQUIRE_MESSAGE(inst.ok(), (inst.ok() ? std::string() : inst.error().message));
		ba::EmitterState e;
		e.position = { p_x, 0.0f, p_distance };
		e.obstruction_scale = p_obstruction_scale;
		(*inst)->set_geometry(e, ba::ListenerState{});
		ba::MixerCommand c;
		c.type = ba::MixerCommandType::Start;
		c.handle = mixer->next_handle();
		c.instance = inst->get();
		c.join = p_join;
		REQUIRE(mixer->push(c));
		(void)inst->release();
		ba::MixerCommand ev;
		ev.type = ba::MixerCommandType::PostEvent;
		ev.handle = c.handle;
		ev.name_hash = kStartHash;
		REQUIRE(mixer->push(ev));
		return c.handle;
	}
	void kill(ba::InstanceHandle p_handle) {
		ba::MixerCommand c;
		c.type = ba::MixerCommandType::Kill;
		c.handle = p_handle;
		REQUIRE(mixer->push(c));
	}
	void step(int p_blocks = 1) {
		for (int i = 0; i < p_blocks; ++i) {
			mixer->mix(buf.data(), ba::kBlockFrames);
			mixer->reclaim();
			std::array<ba::MixerFeedback, 64> fb{};
			const size_t n = mixer->poll_feedback(fb);
			for (size_t k = 0; k < n; ++k) {
				if (fb[k].finished) {
					finished.push_back(fb[k]);
				}
			}
		}
	}
	bool was_finished(ba::InstanceHandle p_handle) const {
		return std::any_of(finished.begin(), finished.end(), [&](const ba::MixerFeedback &f) { return f.handle == p_handle; });
	}
	float top() const { return mixer->stats().window_top_db.load(); }
	float level() const { return mixer->stats().window_level_db.load(); }
	float bottom() const { return mixer->stats().window_bottom_db.load(); }
	size_t frames() const { return rec.left.size(); }
};

ba::MixerConfig hdr_config() {
	ba::MixerConfig c;
	c.hdr = retail_hdr_setting();
	return c;
}

std::pair<double, float> steady_level(const Source &p_src) {
	Rig rig(hdr_config());
	rig.start(p_src);
	rig.step(40);
	return { rig.rec.rms_db(rig.frames() - 10 * ba::kBlockFrames, rig.frames()), rig.top() };
}

ba::CullVoice voice(float p_loudness, float p_distance = 1.0f, bool p_starting = true, uint16_t p_scope = kNoScope, uint64_t p_start = 0, bool p_looping = false) {
	ba::CullVoice v;
	v.loudness_db = p_loudness;
	v.distance_m = p_distance;
	v.position[2] = p_distance;
	v.starting = p_starting;
	v.scope = p_scope;
	v.start_frame = p_start;
	v.looping = p_looping;
	return v;
}

ScopeTable e10_scopes() {
	ScopeTable t;
	SoundScope impact;
	impact.name = "Bullet_Impact_Scope";
	impact.duplicate_radius_m = 1.0f;
	impact.duplicate_time_s = 0.4f;
	impact.closest = 5;
	SoundScope scream;
	scream.name = "Death_Scream_Scope";
	scream.latest = 4;
	t.scopes = { impact, scream };
	return t;
}

std::vector<ba::CullVerdict> cull(const std::vector<ba::CullVoice> &p_voices, const ScopeTable *p_scopes, float p_precull, uint32_t p_cap, ba::CullCounts &r_counts) {
	std::vector<ba::CullVerdict> out(p_voices.size(), ba::CullVerdict::Keep);
	ba::cull_voices(p_voices, p_scopes, p_precull, p_cap, 0, ba::kMixRate, out, r_counts);
	return out;
}

size_t count(const std::vector<ba::CullVerdict> &p_v, ba::CullVerdict p_what) {
	return size_t(std::count(p_v.begin(), p_v.end(), p_what));
}

}

TEST_SUITE("audio-hdr") {
	TEST_CASE("R-D3 test vectors: the power sums, the window trace of 6 updates at 100 dB then 6 at 70 dB, the gains") {
		CHECK(ba::hdr_level_db(ba::hdr_output_power(90.0f) + ba::hdr_output_power(80.0f) +
					  ba::hdr_output_power(70.0f)) == doctest::Approx(90.4532).epsilon(1e-6));
		CHECK(ba::hdr_level_db(2.0 * ba::hdr_output_power(60.0f)) == doctest::Approx(63.0103).epsilon(1e-6));
		CHECK(ba::hdr_level_db(0.0) == 0.0f);
		CHECK(ba::hdr_output_power(-20.0f) == 1.0);

		HdrSetting s;
		s.window_min_top_db = 60.0f;
		s.window_min_bottom_db = 20.0f;
		s.top_attack_s = 0.05f;
		s.top_min_release_s = 0.5f;
		s.top_max_release_s = 4.0f;
		s.bottom_attack_s = 0.1f;
		s.bottom_release_s = 1.0f;
		s.window_size_db = 40.0f;
		s.discharge_factor = 1.0f;
		s.max_allowed_energy = 50.0f;
		s.top_release_curve.points = { { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f } };
		ba::HdrWindow w;
		w.configure(s, 60);
		CHECK(w.top_db() == 60.0f);
		CHECK(w.bottom_db() == 20.0f);
		struct Row {
			float level, top, bottom, energy;
		};
		const Row rows[] = {
			{ 100.0f, 73.3333f, 26.6667f, 0.6667f },
			{ 100.0f, 82.2222f, 32.2222f, 1.3333f },
			{ 100.0f, 88.1481f, 36.8519f, 2.0f },
			{ 100.0f, 92.0988f, 40.7099f, 2.6667f },
			{ 100.0f, 94.7325f, 43.9249f, 3.3333f },
			{ 100.0f, 96.4883f, 46.6041f, 4.0f },
			{ 70.0f, 95.6054f, 46.3273f, 4.1667f },
			{ 70.0f, 95.1002f, 46.0552f, 3.9066f },
			{ 70.0f, 94.7010f, 45.7876f, 3.6549f },
			{ 70.0f, 94.3705f, 45.5245f, 3.4099f },
			{ 70.0f, 94.0883f, 45.2658f, 3.1704f },
			{ 70.0f, 93.8419f, 45.0113f, 2.9356f },
		};
		for (const Row &r : rows) {
			w.step(r.level, 1);
			CAPTURE(r.top);
			CHECK(std::fabs(w.top_db() - r.top) < 1e-4f);
			CHECK(std::fabs(w.bottom_db() - r.bottom) < 1e-4f);
			CHECK(std::fabs(w.energy() - r.energy) < 1e-4f);
		}

		CHECK(ba::hdr_gain_db(95.0f, 100.0f, 1.0f, 6.0f, 6.0f, false) == doctest::Approx(-11.0f));
		CHECK(ba::hdr_gain_db(110.0f, 100.0f, 1.0f, 6.0f, 6.0f, false) == doctest::Approx(0.0f));
		CHECK(ba::hdr_gain_db(110.0f, 100.0f, 1.0f, 6.0f, 6.0f, true) == doctest::Approx(6.0f));
	}

	TEST_CASE("the retail HdrSetting through R-D3: 71 dB keeps 80 / 35 at half the dB under the top, 110 dB lifts the "
			  "window to 110 / 65, the top falls back to 80 and a long loud spell releases slower than a short one") {
		const HdrSetting retail = retail_hdr_setting();
		REQUIRE(retail.compress_factor == 0.5f);
		ba::HdrWindow w;
		w.configure(retail, ba::kMixRate);
		CHECK(w.top_db() == 80.0f);
		CHECK(w.bottom_db() == 35.0f);
		for (int i = 0; i < 50; ++i) {
			w.step(71.0f, ba::kBlockFrames);
		}
		CHECK(w.top_db() == 80.0f);
		CHECK(w.bottom_db() == 35.0f);
		CHECK(w.energy() == 0.0f);
		CHECK(w.gain_db(71.0f) == doctest::Approx(0.5f * (71.0f - 80.0f) - 5.0f));
		CHECK(w.gain_db(71.0f, true) == doctest::Approx(0.5f * (71.0f - 80.0f)));
		CHECK(w.gain_db(120.0f) == doctest::Approx(0.5f * 3.0f - 5.0f));

		const auto release_blocks = [&](double p_loud_s) {
			ba::HdrWindow r;
			r.configure(retail, ba::kMixRate);
			const int loud = int(std::lround(p_loud_s / kBlockSeconds));
			float prev = r.top_db();
			for (int i = 0; i < loud; ++i) {
				r.step(110.0f, ba::kBlockFrames);
				CHECK(r.top_db() >= prev);
				prev = r.top_db();
			}
			CHECK(r.top_db() == doctest::Approx(110.0f).epsilon(1e-5));
			CHECK(r.bottom_db() == doctest::Approx(65.0f));
			CHECK(r.energy() == doctest::Approx(std::min(110.0, 30.0 * double(loud) * kBlockSeconds)).epsilon(1e-4));
			CHECK(r.suspended(63.0f));
			CHECK_FALSE(r.suspended(71.0f));
			CHECK(r.gain_db(110.0f) == doctest::Approx(-5.0f).epsilon(2e-4));
			CHECK(r.precull_db() == doctest::Approx(62.0f));
			int n = 0;
			while (r.top_db() > 80.01f && n < 100000) {
				r.step(71.0f, ba::kBlockFrames);
				CHECK(r.top_db() <= prev);
				CHECK(r.top_db() >= 80.0f);
				prev = r.top_db();
				++n;
			}
			for (int i = 0; i < 400; ++i) {
				r.step(71.0f, ba::kBlockFrames);
			}
			CHECK(r.top_db() == doctest::Approx(80.0f).epsilon(1e-6));
			CHECK(r.bottom_db() == 35.0f);
			CHECK(r.energy() == 0.0f);
			return n;
		};
		const int brief = release_blocks(0.5);
		const int saturated = release_blocks(60.0);
		MESSAGE("110 -> 80 dB release: " << brief << " blocks after 0.5 s at 110 dB, " << saturated << " after 60 s");
		CHECK(saturated > brief);
	}

	TEST_CASE("R-D3 through MixerCore: the VU-measured power sum moves the window, the gain at half the dB under the "
			  "top, suspension, pre-cull, pending, the release") {
		const HdrSetting retail = retail_hdr_setting();
		const float tone_db = 20.0f * std::log10(float(kTonePeak) / 32768.0f);
		Rig rig(hdr_config());

		const ba::InstanceHandle foot = rig.start(Source{ 71.0f, true, true, 1 });
		rig.step(20);
		CHECK(rig.level() == doctest::Approx(71.0f + tone_db).epsilon(1e-4));
		CHECK(rig.top() == doctest::Approx(80.0f));
		CHECK(rig.bottom() == doctest::Approx(35.0f));
		CHECK(rig.mixer->stats().suspended.load() == 0);
		const double foot_hdr_db = rig.rec.rms_db(rig.frames() - 10 * ba::kBlockFrames, rig.frames());

		{
			Rig fixed{ ba::MixerConfig{} };
			fixed.start(Source{ 71.0f, true, true, 1 });
			fixed.step(20);
			const double foot_fixed_db = fixed.rec.rms_db(fixed.frames() - 10 * ba::kBlockFrames, fixed.frames());
			MESSAGE("71 dB footstep: " << foot_hdr_db << " dBFS on the HDR window, " << foot_fixed_db << " dBFS on the fixed 115 / 6 window");
			const double hdr_gain = retail.compress_factor * (71.0 - 80.0) - retail.headroom_db;
			CHECK(foot_hdr_db - foot_fixed_db == doctest::Approx(hdr_gain - (71.0 - 115.0 - 6.0)).epsilon(0.003));
		}

		const ba::InstanceHandle shot = rig.start(Source{ 110.0f, true, true, 2 });
		int blocks = 0;
		while (rig.level() < 100.0f && blocks < 10) {
			rig.step();
			++blocks;
		}
		const float shot_level = 110.0f + tone_db;
		CHECK(rig.level() == doctest::Approx(shot_level).epsilon(1e-4));
		const float k = float(kBlockSeconds) / retail.top_attack_s;
		for (int i = 0; i < 8; ++i) {
			const float before = rig.top();
			rig.step();
			CHECK(rig.top() == doctest::Approx(before + k * (rig.level() - before)).epsilon(1e-5));
		}
		rig.step(60);
		CHECK(rig.top() == doctest::Approx(shot_level).epsilon(1e-5));
		CHECK(rig.bottom() == doctest::Approx(shot_level - 45.0f).epsilon(1e-5));
		CHECK(rig.mixer->stats().suspended.load() == 0);

		const ba::InstanceHandle quiet = rig.start(Source{ 57.0f, true, true, 3 });
		rig.step(3);
		CHECK(rig.mixer->stats().suspended.load() == 0);
		rig.step(kBlockedGraceBlocks - 5);
		CHECK(rig.mixer->stats().suspended.load() == 0);
		rig.step(2);
		CHECK(rig.mixer->stats().suspended.load() == 1);
		CHECK_FALSE(rig.was_finished(quiet));
		CHECK(rig.mixer->stats().active_instances.load() == 3);

		const uint64_t pre0 = rig.mixer->stats().culled_precull.load();
		const ba::InstanceHandle drop = rig.start(Source{ 50.0f, true, false, 4 });
		const ba::InstanceHandle park = rig.start(Source{ 50.0f, true, true, 5 });
		rig.step(2);
		CHECK(rig.mixer->stats().culled_precull.load() == pre0 + 1);
		CHECK(rig.was_finished(drop));
		CHECK_FALSE(rig.was_finished(park));
		CHECK(rig.mixer->stats().active_instances.load() == 3);

		const ba::InstanceHandle direct = rig.start(Source{ 40.0f, false, false, 6 });
		rig.step(1);
		CHECK_FALSE(rig.was_finished(direct));
		CHECK(rig.mixer->stats().suspended.load() == 1);

		rig.kill(shot);
		rig.kill(direct);
		int rel = 0;
		float prev = rig.top();
		while (rig.top() > 80.0f + 1e-3f && rel < 200) {
			rig.step();
			++rel;
			CHECK(rig.top() <= prev);
			prev = rig.top();
		}
		MESSAGE("MixerCore release " << shot_level << " -> 80 dB: " << rel
									 << " blocks = " << double(rel) * kBlockSeconds * 1000.0 << " ms");
		CHECK(rig.top() <= 80.0f + 1e-3f);
		rig.step(2);
		CHECK(rig.top() == doctest::Approx(80.0f));
		CHECK(rig.bottom() == doctest::Approx(35.0f));
		CHECK(rig.mixer->stats().suspended.load() == 0);
		CHECK(rig.mixer->stats().active_instances.load() == 3);
		CHECK(rig.mixer->stats().live_voices_max.load() >= 3);
		rig.kill(foot);
		rig.kill(quiet);
		rig.kill(park);
		rig.step(2);
		CHECK(rig.mixer->stats().active_instances.load() == 0);
	}

	TEST_CASE("R-D3 gain: a source suspended after R4-D3's blocked grace is silent; the shot sits CompressFactor x "
			  "min(P - "
			  "top, AllowedOvershoot) - Headroom from the footstep; the overshoot clamps the first block") {
		const HdrSetting retail = retail_hdr_setting();
		Rig alone(hdr_config());
		alone.start(Source{ 110.0f, true, true, 2 });
		alone.step(16 + kBlockedGraceBlocks);
		Rig both(hdr_config());
		both.start(Source{ 110.0f, true, true, 2 });
		both.step(8);
		both.start(Source{ 57.0f, true, true, 3 });
		both.step(8 + kBlockedGraceBlocks);
		REQUIRE(alone.frames() == both.frames());
		CHECK(both.mixer->stats().suspended.load() == 1);
		double diff = 0.0;
		for (size_t i = alone.frames() - ba::kBlockFrames; i < alone.frames(); ++i) {
			diff = std::max(diff, double(std::fabs(alone.rec.left[i] - both.rec.left[i])));
		}
		CHECK(diff == 0.0);

		Rig foot(hdr_config());
		foot.start(Source{ 71.0f, true, true, 1 });
		foot.step(16 + kBlockedGraceBlocks);
		const size_t last = alone.frames() - ba::kBlockFrames;
		const double shot_db = alone.rec.rms_db(last, last + 480);
		const double foot_db = foot.rec.rms_db(last, last + 480);
		const double shot_gain = ba::hdr_gain_db(
				110.0f, alone.top(), retail.compress_factor, retail.allowed_overshoot_db, retail.headroom_db, false);
		const double foot_gain = ba::hdr_gain_db(
				71.0f, 80.0f, retail.compress_factor, retail.allowed_overshoot_db, retail.headroom_db, false);
		CHECK(110.0f - alone.top() > retail.allowed_overshoot_db);
		CHECK(shot_db - foot_db == doctest::Approx(shot_gain - foot_gain).epsilon(0.002));

		const size_t delay = alone.mixer->output_delay_frames();
		const double first_db = alone.rec.rms_db(32 + delay, 32 + delay + 480);
		MESSAGE("shot: first block " << first_db << " dBFS, steady " << shot_db << " dBFS; footstep " << foot_db << " dBFS");
		CHECK(std::fabs(first_db - shot_db) < 0.03);
	}

	TEST_CASE("R12-VS-drops Rule 1: past R4-D3's blocked grace under a loud loop only a quiet looping, non-persistent "
			  "patch is suspended; a quiet one-shot patch and a quiet persistent loop keep sounding") {
		const auto suspended_with = [](Source p_quiet) {
			Rig rig(hdr_config());
			rig.start(Source{ 110.0f, true, true, 2 });
			rig.step(8);
			p_quiet.id = 3;
			rig.start(p_quiet);
			rig.step(8 + kBlockedGraceBlocks);
			CHECK(rig.mixer->stats().active_instances.load() == 2);
			return rig.mixer->stats().suspended.load();
		};
		Source loop{ 57.0f, true, true };
		Source one_shot = loop;
		one_shot.patch_looping = 0;
		Source persistent = loop;
		persistent.persistent = true;
		CHECK(suspended_with(loop) == 1);
		CHECK(suspended_with(one_shot) == 0);
		CHECK(suspended_with(persistent) == 0);
	}

	TEST_CASE("R12-VS-drops Checker: a fresh one-shot below the window is dropped at its first update, a loop is held "
			  "unstarted, a persistent loop is started at once") {
		const auto first_update = [](Source p_src) {
			Rig rig(hdr_config());
			rig.mixer->record_cuts(true);
			p_src.slope_db_per_m = 1.0f;
			const ba::InstanceHandle h = rig.start(p_src, 400.0f);
			rig.step(4);
			std::array<ba::MixerCutEvent, 64> cuts{};
			const size_t n = rig.mixer->poll_cuts(cuts);
			std::string kinds;
			for (size_t i = 0; i < n; ++i) {
				if (cuts[i].handle == h && cuts[i].kind != ba::MixerCutKind::Request) {
					kinds += std::string(kinds.empty() ? "" : ",") + ba::mixer_cut_kind_name(cuts[i].kind);
				}
			}
			return kinds;
		};
		Source loop{ 57.0f, true, true };
		Source one_shot = loop;
		one_shot.patch_looping = 0;
		Source persistent = loop;
		persistent.persistent = true;
		CHECK(first_update(one_shot) == "cull");
		CHECK(first_update(loop) == "park");
		CHECK(first_update(persistent) == "start");
	}

	TEST_CASE(
			"R-D5 and R3-D5 low-pass: the Ecut and Dcut vectors; the camera's SoundOcclusion low-passes a sound by its "
			"HFDampingOcclusion, not a sound of scale 0, and clears when the camera's occlusion goes") {
		CHECK(ba::damping_ecut(0.0f, 1.0f) == doctest::Approx(24000.0f));
		CHECK(ba::damping_ecut(0.25f, 1.0f) == doctest::Approx(7769.04f).epsilon(1e-5));
		CHECK(ba::damping_ecut(0.5f, 1.0f) == doctest::Approx(2636.36f).epsilon(1e-5));
		CHECK(ba::damping_ecut(1.0f, 1.0f) == doctest::Approx(500.0f));
		CHECK(ba::damping_ecut(1.0f, 0.5f) == doctest::Approx(12250.0f));
		CHECK(ba::damping_dcut(1.0f, 1.0f) == doctest::Approx(24002.56f).epsilon(1e-5));
		CHECK(ba::damping_dcut(50.0f, 1.0f) == doctest::Approx(2310.26f).epsilon(1e-5));
		CHECK(ba::damping_dcut(400.0f, 1.0f) == doctest::Approx(502.56f).epsilon(1e-4));
		CHECK(ba::damping_dcut(5.0f, 0.5f) == doctest::Approx(23701.28f).epsilon(1e-5));
		CHECK(ba::damping_dcut(50.0f, 0.5f) == doctest::Approx(12855.13f).epsilon(1e-5));

		const auto occlude = [](Rig &r_rig, float p_occlusion) {
			ba::MixerCommand l;
			l.type = ba::MixerCommandType::SetListener;
			l.listener.occlusion = p_occlusion;
			REQUIRE(r_rig.mixer->push(l));
		};
		const auto level = [&](float p_occlusion, float p_scale) {
			Rig rig{ ba::MixerConfig{} };
			occlude(rig, p_occlusion);
			Source src{ 90.0f, false, true, 1 };
			src.hf_occlusion = 1.0f;
			src.obstruction_scale = p_scale;
			rig.start(src);
			rig.step(40);
			CHECK(rig.mixer->stats().listener_occlusion.load() == p_occlusion);
			return rig.rec.rms_db(rig.frames() - kToneFrames, rig.frames());
		};
		const double open = level(0.0f, 1.0f);
		const double occluded = level(0.9f, 1.0f);
		const double own = level(0.9f, 0.0f);
		const double cut = ba::damping_ecut(0.9f, 1.0f);
		const double a = 1.0 - std::exp(-2.0 * kPi * cut / double(ba::kMixRate));
		const double w = 2.0 * kPi * 1000.0 / double(ba::kMixRate);
		const double one_pole_db =
				20.0 * std::log10(a / std::abs(std::complex<double>(1.0, 0.0) - (1.0 - a) * std::polar(1.0, -w)));
		MESSAGE("1 kHz tone: " << open << " dBFS open, " << occluded << " dBFS under occlusion 0.9 (cutoff " << cut
							   << " Hz), " << own << " dBFS at obstruction scale 0");
		CHECK(occluded - open == doctest::Approx(one_pole_db).epsilon(0.01));
		CHECK(own == doctest::Approx(open).epsilon(1e-9));

		Rig rig{ ba::MixerConfig{} };
		occlude(rig, 0.9f);
		Source src{ 90.0f, false, true, 1 };
		src.hf_occlusion = 1.0f;
		rig.start(src);
		rig.step(40);
		occlude(rig, 0.0f);
		rig.step(40);
		CHECK(rig.rec.rms_db(rig.frames() - kToneFrames, rig.frames()) == doctest::Approx(open).epsilon(1e-6));
	}

	TEST_CASE("R9-VS-hdr Rule 2 and R-D3: a non-zero BypassHeadroom drops the Headroom term from a shot that sets the "
			  "top itself and from a footstep under the floor, on the same top") {
		const HdrSetting retail = retail_hdr_setting();
		for (const float loudness : { 110.0f, 71.0f }) {
			for (const float port : { 1.0f, 0.25f }) {
				Source plain{ loudness, true, true, 2 };
				Source bypass = plain;
				bypass.bypass = port;
				const auto [plain_db, plain_top] = steady_level(plain);
				const auto [bypass_db, bypass_top] = steady_level(bypass);
				MESSAGE(loudness << " dB source: " << plain_db << " dBFS, " << bypass_db << " dBFS with BypassHeadroom "
								 << port << ", top " << plain_top << " / " << bypass_top << " dB");
				CHECK(bypass_top == plain_top);
				CHECK(bypass_db - plain_db == doctest::Approx(retail.headroom_db).epsilon(0.002));
			}
		}
	}

	TEST_CASE("the non-HDR path is unchanged: an HdrSetting does not touch a patch without EnableHdr outputs") {
		Rig fixed{ ba::MixerConfig{} };
		Rig hdr(hdr_config());
		for (Rig *r : { &fixed, &hdr }) {
			r->start(Source{ 95.0f, false, true, 1 }, 3.0f);
			r->start(Source{ 80.0f, false, false, 2 }, 9.0f);
			r->step(12);
		}
		REQUIRE(fixed.frames() == hdr.frames());
		CHECK(std::equal(fixed.rec.left.begin(), fixed.rec.left.end(), hdr.rec.left.begin()));
		CHECK(hdr.mixer->stats().culled_precull.load() == 0);
		CHECK(hdr.top() == doctest::Approx(80.0f));
	}

	TEST_CASE("scopes: DuplicateSpawn 1 m / 0.4 s, Bullet_Impact keeps the closest 5, Death_Scream at most 4, loops pending") {
		const ScopeTable t = e10_scopes();
		const uint32_t rate = ba::kMixRate;
		{

			std::vector<ba::CullVoice> v = { voice(88.0f, 5.0f, true, 0, 100), voice(88.0f, 5.5f, true, 0, 120), voice(88.0f, 7.0f, true, 0, 130) };
			ba::CullCounts c;
			const auto out = cull(v, &t, -1000.0f, 128, c);
			CHECK(out[0] == ba::CullVerdict::Keep);
			CHECK(out[1] == ba::CullVerdict::Scope);
			CHECK(out[2] == ba::CullVerdict::Keep);
			CHECK(c.scope == 1);
		}
		{

			std::vector<ba::CullVoice> v = { voice(88.0f, 5.0f, false, 0, 0), voice(88.0f, 5.2f, true, 0, uint64_t(0.3 * rate)) };
			ba::CullCounts c;
			CHECK(cull(v, &t, -1000.0f, 128, c)[1] == ba::CullVerdict::Scope);
			v[1].start_frame = uint64_t(0.5 * rate);
			ba::CullCounts c2;
			CHECK(cull(v, &t, -1000.0f, 128, c2)[1] == ba::CullVerdict::Keep);
		}
		{

			std::vector<ba::CullVoice> v;
			for (int i = 0; i < 8; ++i) {
				ba::CullVoice x = voice(88.0f, 2.0f + 2.0f * float((i * 5) % 8), true, 0, uint64_t(i));
				v.push_back(x);
			}
			ba::CullCounts c;
			const auto out = cull(v, &t, -1000.0f, 128, c);
			CHECK(count(out, ba::CullVerdict::Keep) == 5);
			CHECK(count(out, ba::CullVerdict::Scope) == 3);
			for (size_t i = 0; i < v.size(); ++i) {
				CHECK((out[i] == ba::CullVerdict::Keep) == (v[i].distance_m <= 10.0f));
			}
		}
		{

			std::vector<ba::CullVoice> v;
			for (int i = 0; i < 6; ++i) {
				v.push_back(voice(95.0f, 10.0f, i >= 4, 1, uint64_t(100 * i)));
			}
			ba::CullCounts c;
			const auto out = cull(v, &t, -1000.0f, 128, c);
			CHECK(count(out, ba::CullVerdict::Keep) == 4);
			CHECK(out[0] == ba::CullVerdict::Scope);
			CHECK(out[1] == ba::CullVerdict::Scope);

			ScopeTable oldest = t;
			oldest.scopes[1].latest = 0;
			oldest.scopes[1].max_instances = 4;
			ba::CullCounts c2;
			const auto out2 = cull(v, &oldest, -1000.0f, 128, c2);
			CHECK(out2[4] == ba::CullVerdict::Scope);
			CHECK(out2[5] == ba::CullVerdict::Scope);
			CHECK(count(out2, ba::CullVerdict::Keep) == 4);
		}
		{

			std::vector<ba::CullVoice> v;
			for (int i = 0; i < 6; ++i) {
				v.push_back(voice(95.0f, 10.0f, false, 1, uint64_t(100 * i), true));
			}
			v.push_back(voice(95.0f, 10.0f, true, 77, 0));
			ba::CullCounts c;
			const auto out = cull(v, &t, -1000.0f, 128, c);
			CHECK(count(out, ba::CullVerdict::Pending) == 2);
			CHECK(c.pending == 2);
			CHECK(c.scope == 0);
			CHECK(out[6] == ba::CullVerdict::Keep);
		}
	}

	TEST_CASE("pre-cull and the 128-voice cap: the quietest go, loops pend, ties drop the newer; hostile spans") {
		{
			std::vector<ba::CullVoice> v = { voice(60.0f), voice(60.0f, 1.0f, false), voice(60.0f, 1.0f, true, kNoScope, 0, true), voice(70.0f) };
			v.push_back(voice(50.0f));
			v.back().hdr = false;
			ba::CullCounts c;
			const auto out = cull(v, nullptr, 62.0f, 128, c);
			CHECK(out[0] == ba::CullVerdict::Precull);
			CHECK(out[1] == ba::CullVerdict::Keep);
			CHECK(out[2] == ba::CullVerdict::Pending);
			CHECK(out[3] == ba::CullVerdict::Keep);
			CHECK(out[4] == ba::CullVerdict::Keep);
			CHECK(c.precull == 1);
			CHECK(c.pending == 1);
		}
		{
			std::vector<ba::CullVoice> v;
			for (int i = 0; i < 130; ++i) {
				v.push_back(voice(100.0f - 0.1f * float(i), 1.0f, false, kNoScope, uint64_t(i), i == 129));
			}
			v.push_back(voice(10.0f));
			v.back().loudness_db = std::nanf("");
			ba::CullCounts c;
			const auto out = cull(v, nullptr, -1000.0f, 128, c);
			CHECK(count(out, ba::CullVerdict::Keep) == 128);
			CHECK(out[129] == ba::CullVerdict::Pending);
			CHECK(out[128] == ba::CullVerdict::Cap);
			CHECK(out[130] == ba::CullVerdict::Precull);
			CHECK(c.cap == 1);

			std::vector<ba::CullVoice> eq = { voice(80.0f, 1.0f, false, kNoScope, 5), voice(80.0f, 1.0f, false, kNoScope, 1), voice(80.0f, 1.0f, false, kNoScope, 9) };
			ba::CullCounts c2;
			const auto out2 = cull(eq, nullptr, -1000.0f, 2, c2);
			CHECK(out2[2] == ba::CullVerdict::Cap);
			CHECK(out2[0] == ba::CullVerdict::Keep);
		}
		{

			std::vector<ba::CullVoice> w = { voice(100.0f, 1.0f, false, kNoScope, 1), voice(95.0f, 1.0f, false, kNoScope, 2),
				voice(90.0f, 1.0f, false, kNoScope, 3, true), voice(85.0f, 1.0f, false, kNoScope, 4) };
			w[0].voices = 50;
			w[1].voices = 50;
			w[2].voices = 50;
			w[3].voices = 20;
			ba::CullCounts c;
			const auto out = cull(w, nullptr, -1000.0f, 128, c);
			CHECK(out[0] == ba::CullVerdict::Keep);
			CHECK(out[1] == ba::CullVerdict::Keep);
			CHECK(out[2] == ba::CullVerdict::Pending);
			CHECK(out[3] == ba::CullVerdict::Cap);
			CHECK(c.cap == 1);
			CHECK(c.pending == 1);

			w[2].voices = 8;
			ba::CullCounts c2;
			CHECK(count(cull(w, nullptr, -1000.0f, 128, c2), ba::CullVerdict::Keep) == 4);
			w[2].voices = 9;
			ba::CullCounts c3;
			CHECK(cull(w, nullptr, -1000.0f, 128, c3)[3] == ba::CullVerdict::Cap);
			std::vector<ba::CullVoice> zero(200, voice(70.0f, 1.0f, false));
			for (ba::CullVoice &z : zero) {
				z.voices = 0;
			}
			zero[0].voices = 0xFFFFFFFFu;
			zero[0].loudness_db = 10.0f;
			ba::CullCounts c4;
			const auto out4 = cull(zero, nullptr, -1000.0f, 128, c4);
			CHECK(out4[0] == ba::CullVerdict::Cap);
			CHECK(count(out4, ba::CullVerdict::Keep) == 128);
		}
		{

			std::vector<ba::CullVoice> big(ba::kMaxCullVoices + 1, voice(10.0f));
			ba::CullCounts c;
			const auto out = cull(big, nullptr, 62.0f, 4, c);
			CHECK(count(out, ba::CullVerdict::Keep) == big.size());
			CHECK(c.precull + c.cap + c.scope + c.pending == 0);
			std::vector<ba::CullVerdict> short_out(2, ba::CullVerdict::Cap);
			std::vector<ba::CullVoice> three(3, voice(10.0f));
			ba::cull_voices(three, nullptr, 62.0f, 1, 0, ba::kMixRate, short_out, c);
			CHECK(short_out[0] == ba::CullVerdict::Keep);
			CHECK(short_out[1] == ba::CullVerdict::Keep);
		}
	}

	TEST_CASE("scopes and the cap through MixerCore: dropped one-shots come back finished, pending loops resume") {
		{
			ba::MixerConfig cfg = hdr_config();
			auto scopes = std::make_shared<ScopeTable>(e10_scopes());

			for (uint8_t id = 10; id < 18; ++id) {
				uint8_t g[16] = { 0xA3, 0xA3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, id };
				scopes->patch_scopes.emplace_back(Guid::from_bytes(g), uint16_t(0));
			}
			std::sort(scopes->patch_scopes.begin(), scopes->patch_scopes.end());
			cfg.scopes = scopes;
			Rig rig(cfg);
			std::vector<ba::InstanceHandle> h;
			for (uint8_t i = 0; i < 8; ++i) {
				h.push_back(rig.start(Source{ 88.0f, true, false, uint8_t(10 + i) }, 2.0f + 2.0f * float(i)));
			}
			rig.step(1);
			CHECK(rig.mixer->stats().culled_scope.load() == 3);
			CHECK(rig.mixer->stats().active_instances.load() == 5);
			for (size_t i = 0; i < h.size(); ++i) {
				CHECK(rig.was_finished(h[i]) == (i >= 5));
			}
		}
		{
			ba::MixerConfig cfg;
			cfg.max_voices = 4;
			cfg.max_instances = 8;
			Rig rig(cfg);
			std::vector<ba::InstanceHandle> loops;
			for (int i = 0; i < 6; ++i) {
				Source s{ 90.0f, false, true, uint8_t(20 + i), 1.0f };
				loops.push_back(rig.start(s, 1.0f + 5.0f * float(i)));
			}
			rig.step(2);
			CHECK(rig.mixer->stats().active_instances.load() == 4);
			CHECK(rig.mixer->stats().live_voices_max.load() == 4);
			CHECK(rig.mixer->stats().culled_cap.load() == 0);
			CHECK(rig.finished.empty());
			rig.kill(loops[0]);
			rig.step(2);
			CHECK(rig.mixer->stats().active_instances.load() == 4);

			Source quiet{ 90.0f, false, false, 30, 1.0f };
			const ba::InstanceHandle q = rig.start(quiet, 200.0f);
			rig.step(1);
			CHECK(rig.mixer->stats().culled_cap.load() == 1);
			CHECK(rig.was_finished(q));

			ba::MixerCommand stop;
			stop.type = ba::MixerCommandType::Stop;
			stop.handle = loops[5];
			REQUIRE(rig.mixer->push(stop));
			rig.step(1);
			CHECK(rig.was_finished(loops[5]));
		}
	}

	TEST_CASE("the profiler: one histogram entry per block, quantiles from the edges, the readout") {
		ba::MixerStats s;
		CHECK(ba::mix_share_quantile(s, 0.99) == 0.0);
		const uint64_t block_ns = uint64_t(ba::kBlockFrames) * 1000000000ull / ba::kMixRate;
		for (int i = 0; i < 98; ++i) {
			ba::record_mix_ns(s, block_ns / 200, block_ns);
		}
		ba::record_mix_ns(s, block_ns / 11, block_ns);
		ba::record_mix_ns(s, block_ns * 2, block_ns);
		CHECK(s.mix_ns_hist[0].load() == 98);
		CHECK(s.mix_ns_hist[7].load() == 1);
		CHECK(s.mix_ns_hist[15].load() == 1);
		CHECK(ba::mix_share_quantile(s, 0.50) == doctest::Approx(0.01));
		CHECK(ba::mix_share_quantile(s, 0.99) == doctest::Approx(0.10));
		CHECK(ba::mix_share_quantile(s, 0.99) <= 0.10);
		CHECK(std::isinf(ba::mix_share_quantile(s, 1.0)));
		CHECK(s.mix_ns_max.load() == block_ns * 2);
		CHECK(s.mix_ns_last.load() == block_ns * 2);
		Rig rig(hdr_config());
		rig.start(Source{ 71.0f, true, true, 1 });
		rig.step(30);
		const ba::MixerStats &ms = rig.mixer->stats();
		uint64_t sum = 0;
		for (const auto &h : ms.mix_ns_hist) {
			sum += h.load();
		}
		CHECK(sum == ms.blocks.load());
		const ba::MixerProfile p = ba::read_mixer_profile(ms);
		CHECK(p.blocks == 30);
		CHECK(p.live_instances == 1);
		CHECK(p.live_voices_max == 1);
		CHECK(p.window_top_db == doctest::Approx(80.0f));
		const std::string text = ba::format_mixer_profile(p);
		MESSAGE(text);
		CHECK(text.find("audio A3") == 0);
	}

	TEST_CASE("hostile HdrSettings are refused; the retail defaults validate") {
		CHECK(validate_hdr_setting(retail_hdr_setting()).ok());
		CHECK(validate_hdr_setting(HdrSetting{}).ok());
		HdrSetting h = retail_hdr_setting();
		h.window_size_db = 0.0f;
		CHECK_FALSE(validate_hdr_setting(h).ok());
		h = retail_hdr_setting();
		h.window_min_top_db = std::nanf("");
		CHECK_FALSE(validate_hdr_setting(h).ok());
		h = retail_hdr_setting();
		h.top_min_release_s = 2.0f;
		CHECK_FALSE(validate_hdr_setting(h).ok());
		h = retail_hdr_setting();
		h.bottom_release_s = -1.0f;
		CHECK_FALSE(validate_hdr_setting(h).ok());
		h = retail_hdr_setting();
		std::swap(h.top_release_curve.points[0], h.top_release_curve.points[3]);
		CHECK_FALSE(validate_hdr_setting(h).ok());
		h = retail_hdr_setting();
		h.top_release_curve.points.assign(kMaxCurvePoints + 1, AudioCurvePoint{});
		CHECK_FALSE(validate_hdr_setting(h).ok());
		h = retail_hdr_setting();
		h.top_release_curve.points[2].k = std::numeric_limits<float>::infinity();
		CHECK_FALSE(validate_hdr_setting(h).ok());

		HdrSetting instant = retail_hdr_setting();
		instant.top_attack_s = 0.0f;
		instant.top_min_release_s = instant.top_max_release_s = 0.0f;
		instant.bottom_release_s = 0.0f;
		ba::HdrWindow w;
		w.configure(instant, ba::kMixRate);
		w.step(120.0f, ba::kBlockFrames);
		CHECK(w.top_db() == 120.0f);
		CHECK(w.bottom_db() == 75.0f);
		w.step(0.0f, ba::kBlockFrames);
		CHECK(w.top_db() == 80.0f);
		CHECK(w.bottom_db() == 35.0f);
	}
}

namespace {

struct InstallFixture {
	InstallReader reader;
	std::optional<InstallSnapshot> before;
	std::shared_ptr<Install> install;
	std::unique_ptr<EbxLibrary> subway;
};

InstallFixture *install_fixture() {
	static std::unique_ptr<InstallFixture> f;
	static bool tried = false;
	if (tried) {
		return f.get();
	}
	tried = true;
	auto made = std::make_unique<InstallFixture>();
	if (!made->reader.locate({})) {
		std::fprintf(stderr, "audio-hdr-install: %s\n", made->reader.describe().c_str());
		return nullptr;
	}
	made->before = made->reader.snapshot();
	Result<std::shared_ptr<Install>> install = Install::open(made->reader);
	REQUIRE_MESSAGE(install.ok(), (install.ok() ? std::string() : install.error().message));
	made->install = *install;
	Result<std::unique_ptr<EbxLibrary>> lib = EbxLibrary::open(made->install, { "Win32/Levels/MP_Subway/MP_Subway" });
	REQUIRE_MESSAGE(lib.ok(), (lib.ok() ? std::string() : lib.error().message));
	made->subway = std::move(*lib);
	f = std::move(made);
	return f.get();
}

InstallFixture *need_install() {
	InstallFixture *f = install_fixture();
	if (f == nullptr) {
		bf3::test::skip_install_case("no BF3 install found");
	}
	return f;
}

const SoundScope *scope_named(const ScopeTable &p_t, std::string_view p_name) {
	for (const SoundScope &s : p_t.scopes) {
		if (s.name == p_name) {
			return &s;
		}
	}
	return nullptr;
}

}

TEST_SUITE("audio-hdr-install") {
	TEST_CASE("the retail HdrSetting (sound/soundstates on MP_Subway)") {
		InstallFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		gameplay::WorkBudget budget;
		Result<HdrSetting> h = read_hdr_setting(*f->subway, &budget);
		REQUIRE_MESSAGE(h.ok(), (h.ok() ? std::string() : h.error().message));
		char line[400];
		std::snprintf(line, sizeof(line),
				"HdrSetting: size %.3f, min top %.3f, min bottom %.3f, top attack %.3f, release %.3f .. %.3f (%zu curve points), bottom %.3f / %.3f, headroom "
				"%.3f, overshoot %.3f, compress %.3f, discharge %.3f, max energy %.3f; %zu budget units",
				h->window_size_db, h->window_min_top_db, h->window_min_bottom_db, h->top_attack_s, h->top_min_release_s, h->top_max_release_s,
				h->top_release_curve.points.size(), h->bottom_attack_s, h->bottom_release_s, h->headroom_db, h->allowed_overshoot_db, h->compress_factor,
				h->discharge_factor, h->max_allowed_energy, budget.used());
		MESSAGE(line);
		const HdrSetting d = retail_hdr_setting();
		CHECK(h->window_size_db == d.window_size_db);
		CHECK(h->window_min_top_db == d.window_min_top_db);
		CHECK(h->window_min_bottom_db == d.window_min_bottom_db);
		CHECK(h->top_attack_s == d.top_attack_s);
		CHECK(h->top_min_release_s == d.top_min_release_s);
		CHECK(h->top_max_release_s == d.top_max_release_s);
		CHECK(h->bottom_attack_s == d.bottom_attack_s);
		CHECK(h->bottom_release_s == d.bottom_release_s);
		CHECK(h->headroom_db == d.headroom_db);
		CHECK(h->allowed_overshoot_db == d.allowed_overshoot_db);
		CHECK(h->compress_factor == d.compress_factor);
		CHECK(h->discharge_factor == d.discharge_factor);
		CHECK(h->max_allowed_energy == d.max_allowed_energy);
		REQUIRE(h->top_release_curve.points.size() == d.top_release_curve.points.size());
		for (size_t i = 0; i < d.top_release_curve.points.size(); ++i) {
			CHECK(h->top_release_curve.points[i].x == d.top_release_curve.points[i].x);
			CHECK(h->top_release_curve.points[i].y == d.top_release_curve.points[i].y);
			CHECK(h->top_release_curve.points[i].k == d.top_release_curve.points[i].k);
		}

		gameplay::WorkBudget tiny(3);
		CHECK_FALSE(read_hdr_setting(*f->subway, &tiny).ok());
		const SnapshotDiff diff = diff_snapshots(*f->before, f->reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("the retail master mix (sound/master): presets, the HiFi chain's numbers and its output on tones") {
		InstallFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const Result<float> low_pass = read_sound_state_low_pass(*f->subway, "Default");
		REQUIRE(low_pass.ok());
		CHECK(*low_pass == 24000.0f);
		const Result<MasterMixData> m = read_master_mix(*f->subway, *low_pass, 2, 0);
		REQUIRE_MESSAGE(m.ok(), (m.ok() ? std::string() : m.error().message));
		CHECK(m->presets ==
				std::vector<std::string>{ "Wartapes", "TV", "HiFi (default)", "Home Cinema (flat)", "Headphones" });
		CHECK(m->default_preset == 2);
		CHECK(m->default_stereo_mode == 0);
		const MasterMixPlan *surround = m->plan(0, 2);
		const MasterMixPlan *stereo = m->plan(1, 2);
		REQUIRE(surround != nullptr);
		REQUIRE(stereo != nullptr);
		CHECK(surround->speakers == 6);
		CHECK(stereo->speakers == 2);
		const auto steps_of = [](const MasterMixPlan &p_plan, MasterStepKind p_kind) {
			std::vector<const MasterStep *> out;
			for (const MasterVoice &v : p_plan.voices) {
				for (const MasterStep &s : v.steps) {
					if (s.kind == p_kind) {
						out.push_back(&s);
					}
				}
			}
			return out;
		};
		const std::vector<const MasterStep *> comps = steps_of(*stereo, MasterStepKind::Compressor);
		REQUIRE(comps.size() == 1);
		CHECK(comps[0]->values[0] == doctest::Approx(-12.259f));
		CHECK(comps[0]->values[1] == doctest::Approx(11.875f));
		CHECK(comps[0]->values[2] == doctest::Approx(30.0f));
		CHECK(comps[0]->values[3] == doctest::Approx(50.0f));
		const std::vector<const MasterStep *> clips = steps_of(*stereo, MasterStepKind::Clip);
		REQUIRE(clips.size() == 2);
		std::vector<float> clip_levels{ clips[0]->values[0], clips[1]->values[0] };
		std::sort(clip_levels.begin(), clip_levels.end());
		CHECK(clip_levels[0] == doctest::Approx(0.25f));
		CHECK(clip_levels[1] == doctest::Approx(2.0f));
		std::vector<float> gains;
		for (const MasterStep *s : steps_of(*stereo, MasterStepKind::Gain)) {
			gains.push_back(s->values[0]);
		}
		const auto has_gain = [&](float p_gain) {
			return std::any_of(gains.begin(), gains.end(), [&](float g) { return std::fabs(g - p_gain) < 1.0e-4f; });
		};
		CHECK(has_gain(std::pow(10.0f, -2.0f / 20.0f)));
		CHECK(has_gain(std::pow(10.0f, -4.0f / 20.0f)));
		CHECK(has_gain(std::pow(10.0f, -10.0f / 20.0f)));
		CHECK(has_gain(0.6f));
		CHECK(std::none_of(gains.begin(), gains.end(), [](float g) { return std::fabs(g - 0.55f) < 1.0e-4f; }));
		const std::vector<const MasterStep *> shelves = steps_of(*stereo, MasterStepKind::HighShelf);
		CHECK(std::any_of(shelves.begin(), shelves.end(), [](const MasterStep *s) {
			return s->values[0] == 1200.0f && std::fabs(s->values[1] - std::pow(10.0f, 1.5f / 20.0f)) < 1.0e-4f;
		}));
		CHECK(m->max_reverb_seconds == 2.0f);
		CHECK(steps_of(*stereo, MasterStepKind::IrReverb).size() == 1);
		CHECK(steps_of(*surround, MasterStepKind::IrReverb).size() == 1);

		const auto render = [&](uint32_t p_stereo, MasterBus p_bus, float p_amp, float p_hz,
									std::vector<float> &r_out) {
			auto data = std::make_shared<const MasterMixData>(*m);
			ba::MasterMixer mixer;
			mixer.configure(data, 48000, 0.70710678f);
			REQUIRE(mixer.select(p_stereo, 2));
			std::vector<float> storage(size_t(MasterBus::Unknown) * ba::kMaxBusChannels * 512, 0.0f);
			ba::BusBuffers buses;
			for (size_t b = 0; b < size_t(MasterBus::Unknown); ++b) {
				for (size_t c = 0; c < ba::kMaxBusChannels; ++c) {
					buses.channels[b][c] = storage.data() + (b * ba::kMaxBusChannels + c) * 512;
				}
			}
			buses.frames = 512;
			const std::array<float, size_t(MasterBus::Unknown)> gain = [] {
				std::array<float, size_t(MasterBus::Unknown)> g{};
				g.fill(1.0f);
				return g;
			}();
			r_out.clear();
			std::vector<float> block(1024);
			for (uint32_t k = 0; k < 200; ++k) {
				for (uint32_t i = 0; i < 512; ++i) {
					const float x = p_amp *
							float(std::sin(
									2.0 * 3.14159265358979323846 * double(p_hz) * double(k * 512 + i) / 48000.0));
					buses.channels[size_t(p_bus)][0][i] = x;
					buses.channels[size_t(p_bus)][1][i] = x;
				}
				mixer.process(buses, gain.data(), block.data(), 512);
				r_out.insert(r_out.end(), block.begin(), block.end());
			}
			return mixer.stats();
		};
		const auto rms_tail = [](const std::vector<float> &p_x) {
			double e = 0.0;
			const size_t from = p_x.size() / 2;
			for (size_t i = from; i < p_x.size(); ++i) {
				e += double(p_x[i]) * double(p_x[i]);
			}
			return std::sqrt(e / double(p_x.size() - from));
		};
		const auto response = [](const ba::BiquadCoefficients &p_c, double p_hz) {
			const std::complex<double> z1 = std::polar(1.0, -2.0 * 3.14159265358979323846 * p_hz / 48000.0);
			return (double(p_c.b0) + double(p_c.b1) * z1 + double(p_c.b2) * z1 * z1) /
					(1.0 + double(p_c.a1) * z1 + double(p_c.a2) * z1 * z1);
		};
		const double hz = 1000.0;
		const std::complex<double> dist =
				response(ba::BiquadCoefficients::design(ba::BiquadShape::LowPass, 48000.0f, 4000.0f, 0.70710678f, 0.0f),
						hz) *
				response(ba::BiquadCoefficients::design(ba::BiquadShape::HighPass, 48000.0f, 50.0f, 0.70710678f, 0.0f),
						hz) *
				response(ba::BiquadCoefficients::design(
								 ba::BiquadShape::Peaking, 48000.0f, 1400.0f, 0.5f, ba::gain_to_db(2.0f)),
						hz) *
				std::pow(10.0, -10.0 / 20.0);
		const std::complex<double> shelf = response(
				ba::BiquadCoefficients::design(ba::BiquadShape::HighShelf, 48000.0f, 1200.0f, 0.70710678f, 1.5f), hz);
		const double expected =
				std::abs((2.0 + dist) * shelf) * std::pow(10.0, -2.0 / 20.0) * std::pow(10.0, -4.0 / 20.0) * 0.6;
		std::vector<float> out;
		const float quiet = 0.01f;
		const ba::MasterMixStats q = render(1, MasterBus::GameMixMain, quiet, float(hz), out);
		MESSAGE("HiFi stereo: a -40 dBFS 1 kHz tone comes out at "
				<< 20.0 * std::log10(rms_tail(out) / (quiet / std::sqrt(2.0))) << " dB, the data's chain predicts "
				<< 20.0 * std::log10(expected) << " dB");
		CHECK(rms_tail(out) / (double(quiet) / std::sqrt(2.0)) == doctest::Approx(expected).epsilon(0.01));
		CHECK(q.compressor_min_db > -0.01f);
		CHECK(q.ceiling_clipped_samples == 0);
		CHECK(q.other_clipped_samples == 0);
		const ba::MasterMixStats loud = render(1, MasterBus::GameMixMain, 4.0f, 200.0f, out);
		float peak = 0.0f;
		for (const float x : out) {
			peak = std::max(peak, std::fabs(x));
		}
		MESSAGE("HiFi stereo: a +12 dBFS tone peaks at " << peak << ", compressor down to " << loud.compressor_min_db
														 << " dB");
		CHECK(peak <= 2.0f * std::pow(10.0f, -4.0f / 20.0f) * 0.6f * 1.0001f);
		CHECK(peak >= 2.0f * std::pow(10.0f, -4.0f / 20.0f) * 0.6f * 0.99f);
		CHECK(loud.ceiling_clipped_samples > 0);
		CHECK(loud.other_clipped_samples > 0);
		CHECK(loud.compressor_min_db < -15.0f);
		render(1, MasterBus::Lfe, 0.5f, 60.0f, out);
		CHECK(std::all_of(out.begin(), out.end(), [](float x) { return x == 0.0f; }));
		render(0, MasterBus::GameMixMain, quiet, float(hz), out);
		CHECK(rms_tail(out) / (double(quiet) / std::sqrt(2.0)) == doctest::Approx(expected * 0.55 / 0.6).epsilon(0.01));
		const SnapshotDiff diff = diff_snapshots(*f->before, f->reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("the 33 retail scopes and the patch -> scope map of Metro patches") {
		InstallFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		gameplay::WorkBudget budget;
		Result<ScopeTable> t = read_scopes(*f->subway, &budget);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		std::string table = "scopes (" + std::to_string(t->scopes.size()) + ", " + std::to_string(budget.used()) + " budget units):\n";
		for (const SoundScope &s : t->scopes) {
			char line[300];
			std::snprintf(line, sizeof(line), "  %-32s %-30s closest %u latest %u max %u duplicate %.2f m / %.2f s%s\n", s.name.c_str(), s.strategy.c_str(),
					unsigned(s.closest), unsigned(s.latest), unsigned(s.max_instances), double(s.duplicate_radius_m), double(s.duplicate_time_s),
					s.group_types ? " (GroupTypes)" : "");
			table += line;
		}
		MESSAGE(table);
		CHECK(t->scopes.size() == 33);
		const SoundScope *impact = scope_named(*t, "Bullet_Impact_Scope");
		REQUIRE(impact != nullptr);
		CHECK(impact->duplicate_radius_m == doctest::Approx(1.0f));
		CHECK(impact->duplicate_time_s == doctest::Approx(0.4f));
		CHECK(impact->closest == 5);
		const SoundScope *expl = scope_named(*t, "Explosion_Scope");
		REQUIRE(expl != nullptr);
		CHECK(expl->closest == 10);
		const SoundScope *scream = scope_named(*t, "Death_Scream_Scope");
		REQUIRE(scream != nullptr);
		CHECK(scream->latest == 4);
		CHECK(scream->max_instances == 0);
		const SoundScope *ui = scope_named(*t, "UI_Scope");
		REQUIRE(ui != nullptr);
		CHECK(ui->latest == 1);

		const char *kImpact = "sound/bullet_craft/bullet_impacts/bullet_impact_concrete";
		const char *kM16 = "sound/weapons/handheld/m16a3/weapon_assaultrifle_m16a4_02";
		std::vector<Guid> patches;
		for (const char *name : { kImpact, kM16 }) {
			const EbxPartition *p = f->subway->partition_by_name(name);
			REQUIRE_MESSAGE(p != nullptr, name);
			patches.push_back(p->guid());
		}
		patches.push_back(Guid{});
		size_t skipped = 0;
		REQUIRE(map_patch_scopes(*f->subway, patches, *t, nullptr, &skipped).ok());
		CHECK(skipped == 1);
		REQUIRE(t->patch_scopes.size() == 1);
		const uint16_t s = t->scope_of(patches[0]);
		REQUIRE(s != kNoScope);
		CHECK(t->scopes[s].name == "Bullet_Impact_Scope");
		CHECK(t->scope_of(patches[1]) == kNoScope);

		std::vector<std::shared_ptr<const SoundProgram>> programs;
		for (const char *name : { kImpact, kM16 }) {
			Result<std::shared_ptr<const SoundProgram>> p = ba::compile_patch(*f->subway, name);
			REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
			programs.push_back(*p);
		}
		const ba::MixerA3Assets a3 = ba::load_mixer_a3(*f->subway, programs);
		CHECK_MESSAGE(a3.notes.empty(), a3.notes);
		CHECK(a3.hdr.has_value());
		REQUIRE(a3.scopes != nullptr);
		CHECK(a3.scoped_patches == 1);
		MESSAGE("M16A3 loudness " << programs[1]->loudness_db << " dB, impact " << programs[0]->loudness_db << " dB; HDR outputs "
								  << std::count_if(programs[1]->outputs.begin(), programs[1]->outputs.end(), [](const SoundOutput &o) { return o.enable_hdr; }) << " of "
								  << programs[1]->outputs.size() << " (M16A3), is_looping " << programs[1]->is_looping);

		std::string outs = "M16A3 outputs (kind, EnableHdr, Gain, MinDistance; curve + Gain at 10 / 100 / 300 / 900 m):\n";
		for (const SoundOutput &o : programs[1]->outputs) {
			char line[200];
			std::snprintf(line, sizeof(line), "  %d %d %.1f %.1f; %.1f / %.1f / %.1f / %.1f dB (%zu points)\n", int(o.kind), int(o.enable_hdr), double(o.gain_db),
					double(o.min_distance), double(o.attenuation.evaluate(10.0f) + o.gain_db), double(o.attenuation.evaluate(100.0f) + o.gain_db),
					double(o.attenuation.evaluate(300.0f) + o.gain_db), double(o.attenuation.evaluate(900.0f) + o.gain_db), o.attenuation.points.size());
			outs += line;
		}
		MESSAGE(outs);
		ba::MixerConfig mc;
		ba::apply_mixer_a3(a3, mc);
		CHECK(mc.hdr.has_value());
		CHECK(mc.scopes == a3.scopes);
		gameplay::WorkBudget tiny(5);
		CHECK_FALSE(read_scopes(*f->subway, &tiny).ok());
		const SnapshotDiff diff = diff_snapshots(*f->before, f->reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
}

namespace {

constexpr double kToneSlope = 2.0 * kPi * 1000.0 / 48000.0;

double max_step(const std::vector<float> &p_x) {
	double m = 0.0;
	for (size_t i = 1; i < p_x.size(); ++i) {
		m = std::max(m, double(std::fabs(p_x[i] - p_x[i - 1])));
	}
	return m;
}

double peak_of(const std::vector<float> &p_x, size_t p_from, size_t p_to) {
	double m = 0.0;
	for (size_t i = p_from; i < std::min(p_to, p_x.size()); ++i) {
		m = std::max(m, double(std::fabs(p_x[i])));
	}
	return m;
}

ba::MixerConfig cut_config(uint32_t p_fade, uint32_t p_voices, bool p_hold = true) {
	ba::MixerConfig c;
	c.max_voices = p_voices;
	c.max_instances = 8;
	c.cut_fade_frames = p_fade;
	if (!p_hold) {
		c.cap_hold_db = 0.0f;
		c.voice_hold_blocks = 0;
		c.resume_margin = 0;
	}
	return c;
}

}

TEST_SUITE("audio-cuts") {
	TEST_CASE("PT1 snd: a Kill fades the voice out over one block instead of a step") {
		for (const uint32_t fade : { 0u, 512u }) {
			Rig rig(cut_config(fade, 128));
			const ba::InstanceHandle h = rig.start(Source{ 90.0f, false, true, 1 });
			rig.step(4);
			const double peak = peak_of(rig.rec.left, rig.frames() - ba::kBlockFrames, rig.frames());
			REQUIRE(peak > 0.01);
			rig.kill(h);
			rig.step(3);
			const double ratio = max_step(rig.rec.left) / peak;
			const ba::MixerCutStats &cs = rig.mixer->cut_stats();
			const size_t kill = size_t(ba::MixerCutKind::Kill), fd = size_t(ba::MixerCutKind::Fade);
			MESSAGE("fade " << fade << ": peak " << peak << ", largest step / peak " << ratio << " (tone " << kToneSlope << "), kill step "
							<< cs.step_max[kill].load());
			CHECK(rig.mixer->stats().active_instances.load() == 0);
			CHECK(cs.events[kill].load() == 1);
			if (fade == 0) {
				CHECK(ratio > 0.5);
				CHECK(cs.audible[kill].load() == 1);
				CHECK(cs.events[fd].load() == 0);
			} else {
				CHECK(ratio < kToneSlope * 1.05);
				CHECK(cs.step_max[kill].load() < 1.0e-4f);
				CHECK(cs.events[fd].load() == 1);
				CHECK(cs.step_max[fd].load() > 0.01f);
			}
		}
	}

	TEST_CASE("PT1 snd: the cap parks a sounding loop with a fade out and resumes it with a fade in") {
		for (const uint32_t fade : { 0u, 512u }) {
			Rig rig(cut_config(fade, 1, false));
			rig.start(Source{ 90.0f, false, true, 1, 1.0f }, 1.0f);
			rig.step(4);
			const double pa = peak_of(rig.rec.left, rig.frames() - ba::kBlockFrames, rig.frames());
			const ba::InstanceHandle b = rig.start(Source{ 91.0f, false, true, 2, 1.0f }, 1.0f);
			rig.step(4);
			const double pb = peak_of(rig.rec.left, rig.frames() - ba::kBlockFrames, rig.frames());
			CHECK(rig.mixer->stats().live_voices_max.load() <= 1);
			rig.kill(b);
			rig.step(6);
			CHECK(rig.mixer->stats().live_voices_max.load() <= 1);
			CHECK(rig.mixer->stats().active_instances.load() == 1);
			const double pa2 = peak_of(rig.rec.left, rig.frames() - ba::kBlockFrames, rig.frames());
			CHECK(pa2 == doctest::Approx(pa).epsilon(0.02));
			const double ratio = max_step(rig.rec.left) / (pa + pb);
			const ba::MixerCutStats &cs = rig.mixer->cut_stats();
			MESSAGE("fade " << fade << ": peaks " << pa << " / " << pb << ", largest step / (sum of peaks) " << ratio << ", pend "
							<< cs.events[size_t(ba::MixerCutKind::Pend)].load() << " (max step " << cs.step_max[size_t(ba::MixerCutKind::Pend)].load()
							<< "), resume max step " << cs.step_max[size_t(ba::MixerCutKind::Resume)].load());
			CHECK(cs.events[size_t(ba::MixerCutKind::Pend)].load() == 1);
			CHECK(cs.events[size_t(ba::MixerCutKind::Resume)].load() == 1);
			if (fade == 0) {
				CHECK(ratio > 0.3);
			} else {
				CHECK(ratio < kToneSlope * 1.05);
				CHECK(cs.step_max[size_t(ba::MixerCutKind::Pend)].load() < 1.0e-4f);
				CHECK(cs.step_max[size_t(ba::MixerCutKind::Resume)].load() < 0.01f * float(pa));
			}
		}
	}

	TEST_CASE("PT1 snd: a playing one-shot dropped by the cap comes back finished at once and fades out") {
		for (const uint32_t fade : { 0u, 512u }) {
			Rig rig(cut_config(fade, 1, false));
			const ba::InstanceHandle a = rig.start(Source{ 90.0f, false, false, 1, 1.0f }, 1.0f);
			rig.step(2);
			const double pa = peak_of(rig.rec.left, rig.frames() - ba::kBlockFrames, rig.frames());
			rig.start(Source{ 91.0f, false, false, 2, 1.0f }, 1.0f);
			rig.step(1);
			CHECK(rig.was_finished(a));
			CHECK(rig.mixer->stats().culled_cap.load() == 1);
			rig.step(3);
			const double pb = peak_of(rig.rec.left, rig.frames() - ba::kBlockFrames, rig.frames());
			const double ratio = max_step(rig.rec.left) / (pa + pb);
			const ba::MixerCutStats &cs = rig.mixer->cut_stats();
			MESSAGE("fade " << fade << ": largest step / (sum of peaks) " << ratio << ", drop max step " << cs.step_max[size_t(ba::MixerCutKind::Drop)].load());
			CHECK(cs.events[size_t(ba::MixerCutKind::Drop)].load() == 1);
			CHECK(rig.mixer->stats().live_voices_max.load() <= 1);
			if (fade == 0) {
				CHECK(ratio > 0.3);
			} else {
				CHECK(ratio < kToneSlope * 1.05);
				CHECK(cs.step_max[size_t(ba::MixerCutKind::Drop)].load() < 1.0e-4f);
			}
		}
	}

	TEST_CASE("PT1 snd: the cap's hold keeps a sounding loop against a newcomer less than cap_hold_db louder") {

		for (const bool hold : { false, true }) {
			Rig rig(cut_config(512, 1, hold));
			rig.start(Source{ 90.0f, false, true, 1, 1.0f }, 1.0f);
			rig.step(4);
			const double pa = peak_of(rig.rec.left, rig.frames() - ba::kBlockFrames, rig.frames());
			rig.start(Source{ 91.0f, false, true, 2, 1.0f }, 1.0f);
			rig.step(4);
			const double p1 = peak_of(rig.rec.left, rig.frames() - ba::kBlockFrames, rig.frames());
			const ba::MixerCutStats &cs = rig.mixer->cut_stats();
			const uint64_t parks = cs.events[size_t(ba::MixerCutKind::Pend)].load();
			MESSAGE("hold " << hold << ": A " << pa << ", after B started " << p1 << ", parks " << parks);
			CHECK(rig.mixer->stats().live_voices_max.load() <= 1);
			if (hold) {
				CHECK(p1 == doctest::Approx(pa).epsilon(0.02));
				CHECK(parks == 0);
				rig.start(Source{ 95.0f, false, true, 3, 1.0f }, 1.0f);
				rig.step(4);
				CHECK(cs.events[size_t(ba::MixerCutKind::Pend)].load() == 1);
				const double p2 = peak_of(rig.rec.left, rig.frames() - ba::kBlockFrames, rig.frames());
				CHECK(p2 > pa * 1.4);
			} else {
				CHECK(p1 > pa * 1.05);
				CHECK(parks == 1);
			}
		}
	}

	TEST_CASE("PT1 snd: a parked voice resumes only with its resume margin free") {

		std::vector<ba::CullVoice> v(4);
		for (size_t i = 0; i < v.size(); ++i) {
			v[i].handle = ba::InstanceHandle(i + 1);
			v[i].loudness_db = 80.0f - float(i);
			v[i].hdr = false;
			v[i].looping = true;
			v[i].start_frame = i;
		}
		ba::CullCounts c;
		CHECK(count(cull(v, nullptr, 0.0f, 4, c), ba::CullVerdict::Keep) == 4);
		v[3].resume_margin = 1;
		std::vector<ba::CullVerdict> r = cull(v, nullptr, 0.0f, 4, c);
		CHECK(count(r, ba::CullVerdict::Keep) == 3);
		CHECK(r[3] != ba::CullVerdict::Keep);
		CHECK(count(cull(v, nullptr, 0.0f, 5, c), ba::CullVerdict::Keep) == 4);
		v[0].resume_margin = 4000000000u;
		r = cull(v, nullptr, 0.0f, 5, c);
		CHECK(r[0] != ba::CullVerdict::Keep);
		CHECK(count(r, ba::CullVerdict::Keep) == 3);
	}

	TEST_CASE("the cap counts busy slots now; a held peak only gates a parked loop's resume") {
		std::vector<ba::CullVoice> v(3);
		for (size_t i = 0; i < v.size(); ++i) {
			v[i].handle = ba::InstanceHandle(i + 1);
			v[i].loudness_db = 80.0f - float(i);
			v[i].hdr = false;
			v[i].looping = true;
			v[i].start_frame = i;
		}
		v[0].voices = 2;
		v[0].held_voices = 8;
		v[0].hold_db = 3.0f;
		v[1].voices = 7;
		v[1].starting = true;
		v[2].voices = 1;
		v[2].parked = true;
		v[2].held_voices = 1;
		ba::CullCounts c;
		std::vector<ba::CullVerdict> r = cull(v, nullptr, 0.0f, 10, c);
		CHECK(r[0] == ba::CullVerdict::Keep);
		CHECK(r[1] == ba::CullVerdict::Keep);
		CHECK(r[2] == ba::CullVerdict::Pending);
		r = cull(v, nullptr, 0.0f, 16, c);
		CHECK(count(r, ba::CullVerdict::Keep) == 3);
		v[2].parked = false;
		r = cull(v, nullptr, 0.0f, 10, c);
		CHECK(count(r, ba::CullVerdict::Keep) == 3);
	}

	TEST_CASE("PT1 snd: the output limiter keeps the mix under its ceiling and leaves a quiet mix untouched") {

		for (const float ceiling : { 0.0f, 0.966f }) {
			ba::MixerConfig c = cut_config(512, 128);
			c.output_gain_db = 45.0f;
			c.limit_ceiling = ceiling;
			Rig rig(c);
			const ba::InstanceHandle h = rig.start(Source{ 90.0f, false, true, 1 });
			rig.step(8);
			const double peak = peak_of(rig.rec.left, 0, rig.frames());
			const double step = max_step(rig.rec.left);
			const ba::MixerCutStats &cs = rig.mixer->cut_stats();
			MESSAGE("ceiling " << ceiling << ": peak " << peak << ", largest step " << step << ", over 0 dBFS " << cs.overs_in.load() << " / "
								<< cs.overs_out.load() << ", " << ba::format_mixer_cuts(cs).substr(ba::format_mixer_cuts(cs).find("; limiter")));
			CHECK(cs.overs_in.load() > 0);
			if (ceiling == 0.0f) {
				CHECK(peak > 2.0);
				CHECK(cs.overs_out.load() == cs.overs_in.load());
			} else {
				CHECK(peak <= 0.966 + 1e-6);
				CHECK(cs.overs_out.load() == 0);
				CHECK(cs.limit_blocks.load() > 0);
				CHECK(step < 2.45 * kToneSlope);
				const std::vector<float> held(rig.rec.left.begin() + 2 * ba::kBlockFrames, rig.rec.left.end());
				CHECK(max_step(held) < 0.966 * kToneSlope * 1.05);
				CHECK(cs.limit_edge_steps.load() <= 1);
			}
			rig.kill(h);
			rig.step(60);
		}

		std::vector<float> on, off;
		for (const float ceiling : { 0.0f, 0.966f }) {
			ba::MixerConfig c = cut_config(512, 128);
			c.limit_ceiling = ceiling;
			Rig rig(c);
			rig.start(Source{ 90.0f, false, true, 1 });
			rig.step(6);
			(ceiling == 0.0f ? off : on) = rig.rec.left;
			CHECK(rig.mixer->cut_stats().limit_blocks.load() == 0);
		}
		CHECK(on == off);

		ba::MixerConfig c = cut_config(512, 128);
		c.output_gain_db = 45.0f;
		c.limit_ceiling = std::numeric_limits<float>::quiet_NaN();
		c.limit_attack_frames = 0;
		c.limit_release_ms = -1.0f;
		Rig rig(c);
		rig.start(Source{ 90.0f, false, true, 1 });
		rig.step(4);
		CHECK(rig.mixer->cut_stats().limit_blocks.load() == 0);
		c.limit_ceiling = 0.5f;
		Rig rig2(c);
		rig2.start(Source{ 90.0f, false, true, 1 });
		rig2.step(4);
		CHECK(peak_of(rig2.rec.left, 0, rig2.frames()) <= 0.5 + 1e-6);
	}

	TEST_CASE("a slot freed by a finished voice starts clean: a voice culled at its start there renders nothing") {
		Rig rig(cut_config(512, 1, false));
		rig.mixer->record_cuts(true);
		const ba::InstanceHandle a = rig.start(Source{ 90.0f, false, false, 1, 1.0f }, 1.0f);
		ba::MixerCommand stop;
		stop.type = ba::MixerCommandType::Stop;
		stop.handle = a;
		REQUIRE(rig.mixer->push(stop));
		for (int i = 0; i < 40 && !rig.was_finished(a); ++i) {
			rig.step(1);
		}
		REQUIRE(rig.was_finished(a));
		rig.step(1);
		const ba::InstanceHandle c = rig.start(Source{ 80.0f, false, false, 3, 1.0f }, 1.0f);
		const ba::InstanceHandle b = rig.start(Source{ 91.0f, false, true, 2, 1.0f }, 1.0f);
		rig.step(3);
		std::array<ba::MixerCutEvent, 64> ev{};
		const size_t n = rig.mixer->poll_cuts(ev);
		const auto count = [&](ba::MixerCutKind p_kind, ba::InstanceHandle p_handle) {
			return std::count_if(ev.begin(), ev.begin() + std::ptrdiff_t(n),
					[&](const ba::MixerCutEvent &e) { return e.kind == p_kind && e.handle == p_handle; });
		};
		CHECK(count(ba::MixerCutKind::Cull, c) == 1);
		CHECK(count(ba::MixerCutKind::Fade, c) == 0);
		CHECK(count(ba::MixerCutKind::Start, c) == 0);
		CHECK(count(ba::MixerCutKind::Start, b) == 1);
		CHECK(rig.was_finished(c));
	}

	TEST_CASE("sound fates: the event ring names each request, why the cap parks or culls it, and a refused start") {
		Rig rig(cut_config(512, 1, false));
		rig.mixer->record_cuts(true);
		const ba::InstanceHandle a = rig.start(Source{ 90.0f, false, true, 1, 1.0f }, 1.0f);
		rig.step(2);
		const ba::InstanceHandle b = rig.start(Source{ 91.0f, false, true, 2, 1.0f }, 1.0f);
		const ba::InstanceHandle d = rig.start(Source{ 80.0f, false, false, 3, 1.0f }, 1.0f);
		rig.step(2);
		for (uint8_t i = 0; i < 8; ++i) {
			rig.start(Source{ 70.0f, false, false, uint8_t(4 + i), 1.0f }, 1.0f);
		}
		rig.step(1);
		std::array<ba::MixerCutEvent, 64> ev{};
		const size_t n = rig.mixer->poll_cuts(ev);
		const auto has = [&](ba::MixerCutKind p_kind, ba::InstanceHandle p_handle, ba::CullVerdict p_reason) {
			return std::any_of(ev.begin(), ev.begin() + std::ptrdiff_t(n), [&](const ba::MixerCutEvent &e) {
				return e.kind == p_kind && e.handle == p_handle &&
						(p_kind == ba::MixerCutKind::Request || e.reason == uint8_t(p_reason));
			});
		};
		CHECK(has(ba::MixerCutKind::Request, a, ba::CullVerdict::Keep));
		CHECK(has(ba::MixerCutKind::Request, b, ba::CullVerdict::Keep));
		CHECK(has(ba::MixerCutKind::Park, a, ba::CullVerdict::Cap));
		CHECK(has(ba::MixerCutKind::Cull, d, ba::CullVerdict::Cap));
		CHECK(std::count_if(ev.begin(), ev.begin() + std::ptrdiff_t(n),
					  [](const ba::MixerCutEvent &e) { return e.kind == ba::MixerCutKind::Refused; }) == 2);
		CHECK(rig.mixer->stats().starved_voices.load() == 2);
	}

	TEST_CASE("a start that names a sounding instance of its program joins it: the old handle finishes, the new one "
			  "owns it") {
		Rig rig(cut_config(512, 128));
		rig.mixer->record_cuts(true);
		const std::shared_ptr<const SoundProgram> gun = source_program(rig.wave, Source{ 90.0f, false, true, 1 });
		const ba::InstanceHandle a = rig.start_program(gun, ba::kNoInstance);
		rig.step(2);
		const ba::InstanceHandle b = rig.start_program(gun, a);
		rig.step(1);
		CHECK(rig.was_finished(a));
		CHECK_FALSE(rig.was_finished(b));
		rig.kill(a);
		ba::MixerCommand stop;
		stop.type = ba::MixerCommandType::Stop;
		stop.handle = a;
		REQUIRE(rig.mixer->push(stop));
		rig.step(2);
		CHECK_FALSE(rig.was_finished(b));
		CHECK(rig.mixer->stats().active_instances.load() == 1);
		const ba::InstanceHandle c = rig.start_program(source_program(rig.wave, Source{ 90.0f, false, true, 1 }), b);
		rig.step(1);
		CHECK(rig.mixer->stats().active_instances.load() == 2);
		rig.kill(b);
		rig.kill(c);
		rig.step(3);
		const ba::InstanceHandle d = rig.start_program(gun, b);
		rig.step(1);
		CHECK(rig.mixer->stats().active_instances.load() == 1);
		std::array<ba::MixerCutEvent, 64> ev{};
		const size_t n = rig.mixer->poll_cuts(ev);
		const auto count = [&](ba::MixerCutKind p_kind, ba::InstanceHandle p_handle) {
			return std::count_if(ev.begin(), ev.begin() + std::ptrdiff_t(n),
					[&](const ba::MixerCutEvent &e) { return e.kind == p_kind && e.handle == p_handle; });
		};
		CHECK(count(ba::MixerCutKind::Request, b) == 1);
		CHECK(count(ba::MixerCutKind::Join, a) == 1);
		CHECK(std::any_of(ev.begin(), ev.begin() + std::ptrdiff_t(n), [&](const ba::MixerCutEvent &e) {
			return e.kind == ba::MixerCutKind::Join && e.handle == a && e.count == b;
		}));
		CHECK(count(ba::MixerCutKind::Kill, a) == 0);
		CHECK(count(ba::MixerCutKind::Join, b) == 0);
		CHECK(count(ba::MixerCutKind::Start, c) == 1);
		CHECK(count(ba::MixerCutKind::Start, d) == 1);
		CHECK(count(ba::MixerCutKind::Join, ba::kNoInstance) == 0);
	}

	TEST_CASE("PT1 snd: the cut readout, the event ring and hostile fades") {
		Rig rig(cut_config(512, 128));
		rig.mixer->record_cuts(true);
		const ba::InstanceHandle h = rig.start(Source{ 90.0f, false, true, 1 });
		rig.step(2);
		rig.kill(h);
		rig.kill(h);
		rig.step(2);
		std::array<ba::MixerCutEvent, 16> ev{};
		const size_t n = rig.mixer->poll_cuts(ev);
		REQUIRE(n == 4);
		CHECK(ev[0].kind == ba::MixerCutKind::Request);
		CHECK(ev[0].handle == h);
		CHECK(ev[1].kind == ba::MixerCutKind::Start);
		CHECK(ev[2].kind == ba::MixerCutKind::Fade);
		CHECK(ev[3].kind == ba::MixerCutKind::Kill);
		CHECK(ev[3].frame == ev[2].frame);
		CHECK(std::string(ev[2].program) == "a3_source");
		const std::string line = ba::format_mixer_cuts(rig.mixer->cut_stats());
		MESSAGE(line);
		CHECK(line.find("kill 1/0/0/") != std::string::npos);
		CHECK(line.find("fade 1/1/1/") != std::string::npos);

		Result<std::unique_ptr<ba::PatchInstance>> inst =
				ba::PatchInstance::create(source_program(rig.wave, Source{}), rig.wave.bank, ba::AudioTuning{}, 7, ba::kMixRate);
		REQUIRE(inst.ok());
		(*inst)->fade_to(std::numeric_limits<float>::quiet_NaN(), 10);
		CHECK_FALSE((*inst)->fade_done());
		(*inst)->fade_to(5.0f, 0);
		CHECK((*inst)->fade_done());
		CHECK((*inst)->fade_level() == 1.0f);
		(*inst)->set_fade(-3.0f);
		CHECK((*inst)->fade_level() == 0.0f);
	}
}
