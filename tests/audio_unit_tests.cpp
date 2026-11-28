#include "test_support.h"

#include "bf3/audio/audio_analysis.h"
#include "bf3/audio/dsp.h"
#include "bf3/audio/footstep_driver.h"
#include "bf3/audio/ir_reverb.h"
#include "bf3/audio/master_mix.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/patch_instance.h"
#include "bf3/audio/weapon_audio.h"
#include "bf3/core/audio/master_patch.h"
#include "bf3/core/audio/sound_ports.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/sound_stream.h"
#include "bf3/core/audio/wave_bank.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

using namespace bf3::core;
using namespace bf3::core::audio;
namespace cp = bf3::core::audio::port;
namespace ba = bf3::audio;
using ba::SamplerTraceEntry;
using ba::SamplerTraceKind;

namespace {

constexpr double kPi = 3.14159265358979323846;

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

std::array<int16_t, 128> reference_xas(const uint8_t *f) {
	static const int k[4][2] = { { 0, 0 }, { 240, 0 }, { 460, -208 }, { 392, -220 } };
	std::array<int16_t, 128> out{};
	for (int g = 0; g < 4; ++g) {
		const uint32_t h = uint32_t(f[4 * g]) | uint32_t(f[4 * g + 1]) << 8 | uint32_t(f[4 * g + 2]) << 16 | uint32_t(f[4 * g + 3]) << 24;
		const int c1 = k[h & 3][0], c2 = k[h & 3][1];
		int s0 = int16_t(h & 0xfff0), s1 = int16_t((h >> 16) & 0xfff0);
		const int shift = 20 - int((h >> 16) & 0xf);
		out[g * 32] = int16_t(s0);
		out[g * 32 + 1] = int16_t(s1);
		int prev2 = s0, prev1 = s1;
		for (int r = 0; r < 15; ++r) {
			const uint8_t b = f[16 + r * 4 + g];
			for (int half = 0; half < 2; ++half) {
				int nib = half == 0 ? (b >> 4) : (b & 0xf);
				if (nib >= 8) {
					nib -= 16;
				}
				int v = (nib * (1 << shift) + prev1 * c1 + prev2 * c2 + 128) >> 8;
				v = std::clamp(v, -32768, 32767);
				out[g * 32 + 2 + r * 2 + half] = int16_t(v);
				prev2 = prev1;
				prev1 = v;
			}
		}
	}
	return out;
}

std::vector<uint8_t> random_xas_frame(std::mt19937 &r_rng, uint32_t p_coef) {
	std::vector<uint8_t> f(76);
	for (uint8_t &b : f) {
		b = uint8_t(r_rng());
	}
	for (int g = 0; g < 4; ++g) {
		f[4 * g] = uint8_t((f[4 * g] & 0xf0) | p_coef);
		f[4 * g + 2] = uint8_t((f[4 * g + 2] & 0xf0) | (8 + (r_rng() % 8)));
	}
	return f;
}

std::vector<uint8_t> xas_stream(std::mt19937 &r_rng, uint32_t p_channels, uint32_t p_blocks, uint32_t p_groups, std::vector<std::vector<int16_t>> &r_lanes,
		uint32_t p_total = 0, bool p_end_block = true) {
	std::vector<uint8_t> r;
	const uint32_t frames = p_blocks * p_groups * 128;
	header_block(r, 4, p_channels, 48000, p_total ? p_total : frames);
	r_lanes.assign(p_channels, {});
	for (uint32_t b = 0; b < p_blocks; ++b) {
		r.push_back(0x44);
		put_be24(r, 8 + p_groups * p_channels * 76);
		put_be32(r, p_groups * 128);
		for (uint32_t g = 0; g < p_groups; ++g) {
			for (uint32_t c = 0; c < p_channels; ++c) {
				const std::vector<uint8_t> f = random_xas_frame(r_rng, (b + g + c) % 4);
				r.insert(r.end(), f.begin(), f.end());
				const std::array<int16_t, 128> ref = reference_xas(f.data());
				r_lanes[c].insert(r_lanes[c].end(), ref.begin(), ref.end());
			}
		}
	}
	if (p_end_block) {
		r.push_back(0x45);
		put_be24(r, 4);
	}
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
	uint32_t node(SoundNodeType p_type, uint8_t p_option = 0, uint8_t p_flags = 0, std::vector<uint32_t> p_children = {}) {
		SoundNode n = make(p_type, p_option, p_flags);
		n.children_begin = uint32_t(p.children.size());
		n.children_count = uint16_t(p_children.size());
		p.children.insert(p.children.end(), p_children.begin(), p_children.end());
		p.nodes.push_back(n);
		return uint32_t(p.nodes.size() - 1);
	}
	uint32_t child(SoundNodeType p_type, uint8_t p_option = 0) {
		p.child_nodes.push_back(make(p_type, p_option, 0));
		return uint32_t(p.child_nodes.size() - 1);
	}
	void set(uint32_t p_node, uint32_t p_port, SoundPort p_value) {
		p.ports[p.nodes[p_node].ports_begin + p_port] = p_value;
	}
	void cset(uint32_t p_child, uint32_t p_port, SoundPort p_value) {
		p.ports[p.child_nodes[p_child].ports_begin + p_port] = p_value;
	}
	void setf(uint32_t p_node, uint32_t p_index, float p_value) {
		p.floats[p.nodes[p_node].floats_begin + p_index] = p_value;
	}
	void csetf(uint32_t p_child, uint32_t p_index, float p_value) {
		p.floats[p.child_nodes[p_child].floats_begin + p_index] = p_value;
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
	uint32_t loop_player(uint32_t p_slots, uint16_t p_wave, float p_crossfade_seconds, uint8_t p_flags = 0) {
		SoundNode n = make(SoundNodeType::DivisibleLoopPlayer, 0, p_flags);
		n.waves_begin = uint32_t(p.wave_refs.size());
		n.waves_count = 1;
		p.wave_refs.push_back(p_wave);
		n.plugins_begin = uint32_t(p.plugin_refs.size());
		n.plugins_count = uint16_t(p_slots * cp::kLoopSlotPlugins);
		for (uint32_t s = 0; s < p_slots; ++s) {
			const uint16_t v = sampler_voice();
			for (uint16_t k : { 0, 2, 3, 1 }) {
				p.plugin_refs.push_back(SoundPluginRef{ v, k });
			}
		}
		p.nodes.push_back(n);
		const uint32_t idx = uint32_t(p.nodes.size() - 1);
		setf(idx, cp::DlpCrossFadeLength, p_crossfade_seconds);
		set(idx, cp::DlpAmplitude, C(1.0f));
		return idx;
	}
	std::shared_ptr<const SoundProgram> build() {
		REQUIRE_MESSAGE(validate_sound_program(p).ok(), (validate_sound_program(p).ok() ? std::string() : validate_sound_program(p).error().message));
		return std::make_shared<SoundProgram>(p);
	}
};

std::unique_ptr<ba::PatchInstance> instance(std::shared_ptr<const SoundProgram> p_prog, std::shared_ptr<const WaveBank> p_bank = nullptr, uint64_t p_seed = 1) {
	Result<std::unique_ptr<ba::PatchInstance>> r = ba::PatchInstance::create(std::move(p_prog), std::move(p_bank), ba::AudioTuning{}, p_seed, 48000);
	REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
	return std::move(*r);
}

struct Buses {
	std::vector<float> storage = std::vector<float>(size_t(MasterBus::Unknown) * 2 * 512, 0.0f);
	ba::BusBuffers b;
	Buses() {
		for (size_t i = 0; i < size_t(MasterBus::Unknown); ++i) {
			b.channels[i][0] = storage.data() + (i * 2) * 512;
			b.channels[i][1] = storage.data() + (i * 2 + 1) * 512;
		}
	}
	void block(ba::PatchInstance &r_inst, uint64_t p_first, uint32_t p_frames = 512) {
		std::fill(storage.begin(), storage.end(), 0.0f);
		b.frames = p_frames;
		b.first_frame = p_first;
		r_inst.process_block(b);
	}
	float left(uint32_t i) const {
		return b.channels[size_t(MasterBus::GameMixMain)][0][i];
	}
};

struct TestWave {
	std::shared_ptr<const WaveBank> bank;
	Guid partition;
};
TestWave make_wave(uint32_t p_segments, uint32_t p_frames, int16_t p_first_loop, int16_t p_last_loop,
		uint32_t p_rate = 48000, bool p_sine = false, uint32_t p_channels = 1, uint32_t p_sounding_channel = 0) {
	SoundWaveInfo w;
	w.name = "test_wave";
	static const uint8_t kPartition[16] = { 0x11, 0x11, 0x11, 0x11, 0x22, 0x22, 0x33, 0x33, 0x44, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55 };
	w.partition = Guid::from_bytes(kPartition);
	w.channels = uint8_t(p_channels);
	std::vector<uint8_t> chunk;
	WaveVariation var;
	var.chunk_index = 0;
	var.first_loop_segment = p_first_loop;
	var.last_loop_segment = p_last_loop;
	for (uint32_t s = 0; s < p_segments; ++s) {
		std::vector<int16_t> samples(size_t(p_frames) * p_channels, 0);
		if (p_sine) {
			for (uint32_t i = 0; i < p_frames; ++i) {
				samples[size_t(i) * p_channels + p_sounding_channel] =
						int16_t(std::lrint(16000.0 * std::sin(2.0 * kPi * 1000.0 * double(i) / double(p_rate))));
			}
		} else {
			samples[p_sounding_channel] = int16_t(1000 * (s + 1));
		}
		WaveSegment seg;
		seg.samples_offset = uint32_t(chunk.size());
		seg.length_seconds = float(p_frames) / float(p_rate);
		const std::vector<uint8_t> st = pcm_stream(samples, p_channels, p_rate);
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

TestWave make_pieces(uint32_t p_pieces, uint32_t p_frames, std::string p_selection) {
	SoundWaveInfo w;
	w.name = "test_pieces";
	static const uint8_t kPartition[16] = { 0x66, 0x66, 0x66, 0x66, 0x22, 0x22, 0x33, 0x33, 0x44, 0x44, 0x55, 0x55,
		0x55, 0x55, 0x55, 0x66 };
	w.partition = Guid::from_bytes(kPartition);
	w.channels = 1;
	w.selection = std::move(p_selection);
	std::vector<std::vector<uint8_t>> chunks;
	for (uint32_t k = 0; k < p_pieces; ++k) {
		const std::vector<int16_t> samples(p_frames, int16_t(1000 * (k + 1)));
		const std::vector<uint8_t> chunk = pcm_stream(samples, 1, 48000);
		WaveVariation var;
		var.chunk_index = uint16_t(k);
		var.first_loop_segment = 0;
		var.last_loop_segment = 0;
		var.segments.push_back(WaveSegment{ 0, float(p_frames) / 48000.0f });
		w.variations.push_back(var);
		w.chunks.push_back(WaveChunkRef{ Guid{}, uint32_t(chunk.size()) });
		chunks.push_back(chunk);
	}
	std::vector<SoundWaveInfo> waves{ w };
	std::vector<std::vector<std::vector<uint8_t>>> bytes{ chunks };
	Result<std::shared_ptr<const WaveBank>> bank = WaveBank::from_memory(std::move(waves), std::move(bytes));
	REQUIRE_MESSAGE(bank.ok(), (bank.ok() ? std::string() : bank.error().message));
	return TestWave{ *bank, w.partition };
}

std::vector<SamplerTraceEntry> entries(const ba::SamplerTrace &p_trace) {
	return std::vector<SamplerTraceEntry>(p_trace.entries.begin(), p_trace.entries.begin() + p_trace.count);
}

}

TEST_SUITE("audio-xas") {
	TEST_CASE("frames match the reference decoder for every coefficient pair") {
		std::mt19937 rng(7);
		for (uint32_t coef = 0; coef < 4; ++coef) {
			for (int trial = 0; trial < 64; ++trial) {
				const std::vector<uint8_t> f = random_xas_frame(rng, coef);
				std::array<int16_t, 128> got{};
				decode_xas_frame(std::span<const uint8_t, 76>(f.data(), 76), got);
				CHECK(got == reference_xas(f.data()));
			}
		}
	}
	TEST_CASE("header fields") {
		std::vector<uint8_t> s;
		header_block(s, 4, 6, 44100, 1000);
		s.resize(s.size() + 76 * 6 * 8 + 8, 0);
		Result<SoundStreamHeader> h = parse_stream_header(s, 0);
		REQUIRE(h.ok());
		CHECK(h->codec == SoundCodec::EaXas);
		CHECK(h->channels == 6);
		CHECK(h->sample_rate == 44100);
		CHECK(h->total_frames == 1000);
		CHECK(h->header_bytes == 12);
		std::vector<uint8_t> hi;
		header_block(hi, 4, 1, 96000 + 65536, 10);
		hi.resize(hi.size() + 200, 0);
		REQUIRE(parse_stream_header(hi, 0).ok());
		CHECK(parse_stream_header(hi, 0)->sample_rate == 96000 + 65536);
	}
	TEST_CASE("multi-block streams: decode_stream, StreamDecoder reads and skip_to") {
		std::mt19937 rng(11);
		for (uint32_t channels : { 1u, 2u, 4u }) {
			std::vector<std::vector<int16_t>> lanes;
			const std::vector<uint8_t> s = xas_stream(rng, channels, 3, 2, lanes);
			Result<DecodedStream> d = decode_stream(s, 0);
			REQUIRE(d.ok());
			REQUIRE(d->frames() == 3 * 2 * 128);
			bool same = true;
			for (uint32_t f = 0; f < d->frames(); ++f) {
				for (uint32_t c = 0; c < channels; ++c) {
					same = same && d->samples[size_t(f) * channels + c] == lanes[c][f];
				}
			}
			CHECK(same);
			Result<StreamScan> scan = scan_stream(s, 0, true);
			REQUIRE(scan.ok());
			CHECK(scan->decoded_frames == d->frames());
			CHECK(scan->data_blocks == 3);
			CHECK(scan->ended_by_end_block);
			CHECK(scan->stream_bytes == s.size());

			StreamDecoder dec;
			REQUIRE(dec.open(s, 0).ok());
			std::vector<float> got;
			std::vector<float> buf(97 * channels);
			for (;;) {
				Result<uint32_t> n = dec.read(buf.data(), 97);
				REQUIRE(n.ok());
				if (*n == 0) {
					break;
				}
				got.insert(got.end(), buf.begin(), buf.begin() + ptrdiff_t(*n * channels));
			}
			REQUIRE(got.size() == d->samples.size());
			bool exact = true;
			for (size_t i = 0; i < got.size(); ++i) {
				exact = exact && got[i] == float(d->samples[i]) / 32768.0f;
			}
			CHECK(exact);
			CHECK(dec.finished());

			for (uint32_t at : { 0u, 1u, 127u, 128u, 300u, 767u }) {
				StreamDecoder sk;
				REQUIRE(sk.open(s, 0).ok());
				REQUIRE(sk.skip_to(at).ok());
				CHECK(sk.position() == at);
				std::vector<float> one(channels);
				Result<uint32_t> n = sk.read(one.data(), 1);
				REQUIRE(n.ok());
				REQUIRE(*n == 1);
				CHECK(one[0] == float(d->samples[size_t(at) * channels]) / 32768.0f);
			}
		}
	}
	TEST_CASE("PCM16 big-endian streams") {
		std::vector<int16_t> samples{ 1, -2, 32767, -32768, 1234, -4321 };
		const std::vector<uint8_t> s = pcm_stream(samples, 2, 22050);
		Result<DecodedStream> d = decode_stream(s, 0);
		REQUIRE(d.ok());
		CHECK(d->header.codec == SoundCodec::Pcm16Be);
		CHECK(d->samples == samples);
	}
	TEST_CASE("hostile streams fail with an error") {
		std::mt19937 rng(3);
		std::vector<std::vector<int16_t>> lanes;
		const std::vector<uint8_t> good = xas_stream(rng, 1, 2, 2, lanes);
		const auto fails = [](const std::vector<uint8_t> &s) {
			Result<DecodedStream> d = decode_stream(s, 0);
			Result<StreamScan> sc = scan_stream(s, 0, true);
			return !d.ok() && !sc.ok();
		};

		CHECK(fails(std::vector<uint8_t>(good.begin(), good.begin() + 12 + 8 + 100)));

		{
			std::vector<uint8_t> s = good;
			s[12 + 1] = s[12 + 2] = s[12 + 3] = 0;
			CHECK(fails(s));
		}

		{
			std::vector<uint8_t> s = good;
			s[12 + 1] = 0x7f;
			CHECK(fails(s));
		}

		{
			std::vector<uint8_t> s = good;
			s[5] = uint8_t((8 << 2) | (s[5] & 3));
			CHECK(!parse_stream_header(s, 0).ok());
		}

		{
			std::vector<uint8_t> s = good;
			s[5] &= 0xfc;
			s[6] = 0;
			s[7] = 10;
			CHECK(!parse_stream_header(s, 0).ok());
		}

		{
			std::vector<uint8_t> s = good;
			s[4] = 7;
			CHECK(!parse_stream_header(s, 0).ok());
		}

		{
			std::vector<uint8_t> s = good;
			s[8] = 0x0f;
			CHECK(!parse_stream_header(s, 0).ok());
		}

		{
			std::vector<uint8_t> s = good;
			s[12 + 4 + 2] = 0x40;
			CHECK(fails(s));
		}

		{
			std::vector<uint8_t> s = good;
			s[12] = 0x50;
			CHECK(fails(s));
		}

		{
			std::vector<std::vector<int16_t>> l2;
			const std::vector<uint8_t> s = xas_stream(rng, 1, 2, 2, l2, 300);
			Result<DecodedStream> d = decode_stream(s, 0);
			REQUIRE(d.ok());
			CHECK(d->frames() == 300);
		}

		{
			std::vector<std::vector<int16_t>> l3;
			const std::vector<uint8_t> s = xas_stream(rng, 1, 1, 1, l3, 0, false);
			Result<StreamScan> sc = scan_stream(s, 0, false);
			REQUIRE(sc.ok());
			CHECK_FALSE(sc->ended_by_end_block);
			CHECK(sc->decoded_frames == 128);
		}

		{
			std::vector<uint8_t> s(good.begin(), good.begin() + 12 + 8 + 76 * 2 + 8 + 76);
			s[12 + 8 + 76 * 2 + 1] = 0;
			s[12 + 8 + 76 * 2 + 2] = 0;
			s[12 + 8 + 76 * 2 + 3] = 8 + 76 * 2;
			StreamDecoder dec;
			if (dec.open(s, 0).ok()) {
				std::vector<float> buf(1024);
				bool failed = false;
				for (int i = 0; i < 16 && !failed; ++i) {
					Result<uint32_t> n = dec.read(buf.data(), 64);
					failed = !n.ok();
					if (n.ok() && *n == 0) {
						break;
					}
				}
				CHECK(failed);
			}
		}
	}
}

TEST_SUITE("audio-patch") {
	TEST_CASE(
			"R2-D1 test vectors: an AudioCurve extrapolates with its end slopes, a two-point curve is the line through "
			"its first point, one point is its Y") {
		const AudioCurve three{ { { 0.0f, 0.0f, -1.0f }, { 10.0f, -10.0f, -0.5f }, { 30.0f, -20.0f, 0.0f } } };
		const std::pair<float, float> at[] = { { -5.0f, 5.0f }, { 0.0f, 0.0f }, { 5.0f, -5.625f }, { 10.0f, -10.0f },
			{ 20.0f, -16.25f }, { 30.0f, -20.0f }, { 40.0f, -20.0f } };
		for (const auto &[x, y] : at) {
			CAPTURE(x);
			CHECK(three.evaluate(x) == doctest::Approx(y).epsilon(1e-5));
		}
		const AudioCurve two{ { { 0.0f, 0.0f, -2.0f }, { 50.0f, -60.0f, 0.0f } } };
		CHECK(two.evaluate(10.0f) == doctest::Approx(-20.0f));
		CHECK(two.evaluate(50.0f) == doctest::Approx(-100.0f));
		CHECK(two.evaluate(100.0f) == doctest::Approx(-200.0f));
		const AudioCurve one{ { { 0.0f, -6.0f, 0.0f } } };
		CHECK(one.evaluate(123.0f) == -6.0f);
		CHECK(AudioCurve{}.evaluate(5.0f) == 0.0f);
	}

	TEST_CASE("ScaleClamp, SimpleTransform, Crossfader2 at edge values") {
		Builder b;
		const uint16_t x = b.input(1, false), y = b.input(2, false);
		const uint16_t sc = b.reg(), step = b.reg(), cf1 = b.reg(), cf2 = b.reg();
		uint32_t n = b.node(SoundNodeType::ScaleClamp);
		b.set(n, cp::ScIn, Builder::R(x));
		b.set(n, cp::ScInMin, Builder::C(17));
		b.set(n, cp::ScInMax, Builder::C(200));
		b.set(n, cp::ScOutMin, Builder::C(0));
		b.set(n, cp::ScOutMax, Builder::C(310));
		b.set(n, cp::ScOut, Builder::R(sc));
		n = b.node(SoundNodeType::ScaleClamp);
		b.set(n, cp::ScIn, Builder::R(x));
		b.set(n, cp::ScInMin, Builder::C(5));
		b.set(n, cp::ScInMax, Builder::C(5));
		b.set(n, cp::ScOutMin, Builder::C(-1));
		b.set(n, cp::ScOutMax, Builder::C(1));
		b.set(n, cp::ScOut, Builder::R(step));
		n = b.node(SoundNodeType::Crossfader2);
		b.set(n, cp::Cf2Ctrl, Builder::R(y));
		b.set(n, cp::Cf2Out1, Builder::R(cf1));
		b.set(n, cp::Cf2Out2, Builder::R(cf2));
		std::vector<uint16_t> ops;
		for (uint8_t op = 0; op < uint8_t(SimpleTransformOp::Unknown); ++op) {
			const uint16_t z = b.reg();
			ops.push_back(z);
			n = b.node(SoundNodeType::SimpleTransform, op);
			b.set(n, cp::StX, Builder::R(x));
			b.set(n, cp::StY, Builder::R(y));
			b.set(n, cp::StZ, Builder::R(z));
		}
		auto inst = instance(b.build());
		const auto eval = [&](float vx, float vy) {
			inst->set_parameter(1, vx);
			inst->set_parameter(2, vy);
			inst->evaluate(0.0);
		};
		eval(150, 0.25f);
		CHECK(inst->value(sc) == doctest::Approx(225.30).epsilon(1e-5));
		CHECK(inst->value(cf1) == doctest::Approx(0.92718).epsilon(1e-4));
		CHECK(inst->value(cf2) == doctest::Approx(0.37461).epsilon(1e-4));
		eval(0, 2.0f);
		CHECK(inst->value(sc) == 0.0f);
		CHECK(inst->value(step) == -1.0f);
		CHECK(inst->value(cf2) == 1.0f);
		eval(1000, -1.0f);
		CHECK(inst->value(sc) == 310.0f);
		CHECK(inst->value(step) == -1.0f);
		CHECK(inst->value(cf1) == 1.0f);
		CHECK(scale_clamp(12.5f, 0.0f, 20.0f, 0.0f, 1.0f) == doctest::Approx(0.625f));
		CHECK(scale_clamp(25.0f, 0.0f, 20.0f, 0.0f, 1.0f) == 1.0f);
		CHECK(scale_clamp(0.5f, 1.0f, 0.0f, 2.0f, 4.0f) == 4.0f);
		CHECK(scale_clamp(-3.0f, 1.0f, 0.0f, 2.0f, 4.0f) == 4.0f);

		eval(2, 3);
		const auto z = [&](SimpleTransformOp op) { return inst->value(ops[size_t(op)]); };
		CHECK(z(SimpleTransformOp::Add) == 5.0f);
		CHECK(z(SimpleTransformOp::Subtract) == -1.0f);
		CHECK(z(SimpleTransformOp::Multiply) == 6.0f);
		CHECK(z(SimpleTransformOp::Divide) == doctest::Approx(2.0 / 3.0));
		CHECK(z(SimpleTransformOp::Power) == 8.0f);
		CHECK(z(SimpleTransformOp::Modulus) == 2.0f);
		CHECK(z(SimpleTransformOp::Sine) == doctest::Approx(std::sin(6.0)));
		CHECK(z(SimpleTransformOp::Cosine) == doctest::Approx(std::cos(6.0)));
		CHECK(z(SimpleTransformOp::SquareRoot) == doctest::Approx(std::sqrt(2.0)));
		eval(-4, 0);
		CHECK(z(SimpleTransformOp::Divide) == doctest::Approx(-4.0e6));
		CHECK(z(SimpleTransformOp::Modulus) == doctest::Approx(std::fmod(-4.0, 1e-6)));
		CHECK(z(SimpleTransformOp::SquareRoot) == 0.0f);
		CHECK(z(SimpleTransformOp::Log) == 0.0f);
		CHECK(z(SimpleTransformOp::Log10) == 0.0f);
		CHECK(z(SimpleTransformOp::ArcSine) == 0.0f);
		CHECK(z(SimpleTransformOp::ArcCosine) == 0.0f);
		CHECK(z(SimpleTransformOp::Absolute) == 4.0f);
		CHECK(z(SimpleTransformOp::Floor) == -4.0f);
		eval(-2, 0.5f);
		CHECK(z(SimpleTransformOp::Power) == 0.0f);
		eval(-2.5f, -1e-7f);
		CHECK(z(SimpleTransformOp::Round) == -2.0f);
		CHECK(z(SimpleTransformOp::Divide) == doctest::Approx(-2.5e6));
		eval(1000, 1);
		CHECK(z(SimpleTransformOp::Exp) == 0.0f);
	}

	TEST_CASE("Delta: each DeltaGroup's output is its input minus the previous update's, 0 on the first update, "
			  "not divided by the time step (R5-VS1 Rule 10)") {
		Builder b;
		const uint16_t x = b.input(1, false);
		const uint16_t d = b.reg();
		const uint32_t g = b.child(SoundNodeType::DeltaGroup);
		b.cset(g, cp::DeltaGroupIn, Builder::R(x));
		b.cset(g, cp::DeltaGroupDelta, Builder::R(d));
		b.node(SoundNodeType::Delta, 0, 0, { g });
		auto inst = instance(b.build());
		const auto update = [&](float p_in, double p_seconds) {
			inst->set_parameter(1, p_in);
			inst->evaluate(p_seconds);
			return inst->value(d);
		};
		CHECK(update(0.20f, 1.0 / 60.0) == 0.0f);
		CHECK(update(0.35f, 1.0 / 60.0) == doctest::Approx(0.15f));
		CHECK(update(0.35f, 1.0 / 60.0) == 0.0f);
		CHECK(update(0.05f, 1.0 / 30.0) == doctest::Approx(-0.30f));
	}

	TEST_CASE("Orientation: ListenerRelativeYaw and Pitch of the emitter's forward in the listener frame, in degrees") {
		Builder b;
		const uint16_t pitch = b.reg(), roll = b.reg(), yaw = b.reg();
		const uint32_t n = b.node(SoundNodeType::Orientation);
		b.set(n, cp::OriPitch, Builder::R(pitch));
		b.set(n, cp::OriRoll, Builder::R(roll));
		b.set(n, cp::OriYaw, Builder::R(yaw));
		auto inst = instance(b.build());
		const auto eval = [&](ba::Vec3 p_forward) {
			ba::EmitterState e;
			e.position = ba::Vec3{ 0.0f, 0.0f, 5.0f };
			e.forward = p_forward;
			inst->set_geometry(e, ba::ListenerState{});
			inst->evaluate(0.0);
		};
		eval(ba::Vec3{ 0.0f, 0.0f, 1.0f });
		CHECK(inst->value(yaw) == doctest::Approx(0.0));
		CHECK(inst->value(pitch) == doctest::Approx(0.0));
		eval(ba::Vec3{ -2.0f, 0.0f, 0.0f });
		CHECK(inst->value(yaw) == doctest::Approx(90.0));
		eval(ba::Vec3{ 1.0f, 0.0f, 0.0f });
		CHECK(inst->value(yaw) == doctest::Approx(-90.0));
		eval(ba::Vec3{ 0.0f, 1.0f, 1.0f });
		CHECK(inst->value(yaw) == doctest::Approx(0.0));
		CHECK(inst->value(pitch) == doctest::Approx(45.0));
		CHECK(inst->value(roll) == 0.0f);
		eval(ba::Vec3{ 0.0f, 0.0f, 0.0f });
		CHECK(inst->value(yaw) == 0.0f);
		CHECK(inst->value(pitch) == 0.0f);
	}

	TEST_CASE("Condition, LogicalExpression, DeMux, Switcher, ValueSelector, SimpleValueSelector") {
		Builder b;
		const uint16_t x = b.input(1, false), y = b.input(2, false), ev = b.input(3, true);
		std::vector<uint16_t> cond_out;
		std::vector<uint32_t> groups;
		for (uint8_t op = 0; op < uint8_t(ConditionOp::Unknown); ++op) {
			const uint32_t c = b.child(SoundNodeType::ConditionGroup, op);
			const uint16_t o = b.reg();
			b.cset(c, cp::CondX, Builder::R(x));
			b.cset(c, cp::CondY, Builder::R(y));
			b.cset(c, cp::CondTrue, Builder::R(o));
			groups.push_back(c);
			cond_out.push_back(o);
		}
		b.node(SoundNodeType::Condition, 0, 0, groups);
		std::vector<uint16_t> logic_out;
		for (uint8_t op = 0; op < uint8_t(LogicalOp::Unknown); ++op) {
			const uint32_t e1 = b.child(SoundNodeType::LogicalExpressionEntry), e2 = b.child(SoundNodeType::LogicalExpressionEntry);
			b.cset(e1, cp::LogicEntryTrigger, Builder::R(x));
			b.cset(e2, cp::LogicEntryTrigger, Builder::R(y));
			const uint16_t o = b.reg();
			const uint32_t n = b.node(SoundNodeType::LogicalExpression, op, 0, { e1, e2 });
			b.set(n, cp::LogicTrigger, Builder::R(o));
			logic_out.push_back(o);
		}
		std::vector<uint16_t> demux_clamp, demux_wrap;
		for (int wrap = 0; wrap < 2; ++wrap) {
			std::vector<uint32_t> outs;
			for (int i = 0; i < 3; ++i) {
				const uint32_t c = b.child(SoundNodeType::DeMuxOutput);
				const uint16_t o = b.reg();
				b.cset(c, cp::DeMuxOutTrigger, Builder::R(o));
				outs.push_back(c);
				(wrap ? demux_wrap : demux_clamp).push_back(o);
			}
			const uint32_t n = b.node(SoundNodeType::DeMux, 0, wrap ? kFlagWrapValue : 0, outs);
			b.set(n, cp::DeMuxTrigger, Builder::R(ev));
			b.set(n, cp::DeMuxValue, Builder::R(x));
		}
		std::vector<uint16_t> sw_out;
		{
			std::vector<uint32_t> cases;
			for (float cv : { 0.0f, 1.0f, -1.0f }) {
				const uint32_t c = b.child(SoundNodeType::SwitcherEntry);
				b.csetf(c, cp::CaseValue, cv);
				const uint16_t o = b.reg();
				b.cset(c, cp::SwitchCaseTrigger, Builder::R(o));
				cases.push_back(c);
				sw_out.push_back(o);
			}
			const uint32_t n = b.node(SoundNodeType::Switcher, 0, 0, cases);
			b.set(n, cp::SwTrigger, Builder::R(ev));
			b.set(n, cp::SwValue, Builder::R(x));
			b.setf(n, cp::SwDefault, -1.0f);
		}
		const uint16_t vs_out = b.reg();
		{
			std::vector<uint32_t> cases;
			for (std::pair<float, float> cv : { std::pair{ 0.0f, 10.0f }, std::pair{ 1.0f, 20.0f } }) {
				const uint32_t c = b.child(SoundNodeType::ValueSelectorEntry);
				b.csetf(c, cp::CaseValue, cv.first);
				b.cset(c, cp::VsEntryInput, Builder::C(cv.second));
				cases.push_back(c);
			}
			const uint32_t n = b.node(SoundNodeType::ValueSelector, 0, 0, cases);
			b.set(n, cp::VsValue, Builder::R(x));
			b.set(n, cp::VsOut, Builder::R(vs_out));
			b.setf(n, cp::VsDefault, 1.0f);
		}
		const uint16_t svs_out = b.reg();
		{
			SoundNode n = b.make(SoundNodeType::SimpleValueSelector, 0, 0);
			for (float v : { 0.0f, 1.9f, 3.0f }) {
				b.p.floats.push_back(v);
			}
			n.floats_count = 3;
			b.p.nodes.push_back(n);
			const uint32_t idx = uint32_t(b.p.nodes.size() - 1);
			b.set(idx, cp::SvsIndex, Builder::R(x));
			b.set(idx, cp::SvsOut, Builder::R(svs_out));
		}
		auto inst = instance(b.build());
		const auto eval = [&](float vx, float vy, bool event) {
			inst->set_parameter(1, vx);
			inst->set_parameter(2, vy);
			if (event) {
				inst->post_event(3, 0);
			}
			inst->evaluate(0.0);
		};

		const float xs[] = { 0, 1, 0, 1 }, ys[] = { 0, 0, 1, 1 };
		const bool expect_and[] = { 0, 0, 0, 1 }, expect_or[] = { 0, 1, 1, 1 }, expect_xor[] = { 0, 1, 1, 0 };
		std::array<float, 4> logic_expect{};
		float x_prev = 0.0f, y_prev = 0.0f;
		for (int i = 0; i < 4; ++i) {
			eval(xs[i], ys[i], false);
			CHECK(inst->value(cond_out[0]) == float(expect_and[i]));
			CHECK(inst->value(cond_out[1]) == float(expect_or[i]));
			CHECK(inst->value(cond_out[2]) == float(expect_xor[i]));
			std::vector<bool> changed;
			if (xs[i] != x_prev) {
				changed.push_back(xs[i] != 0.0f);
			}
			if (ys[i] != y_prev) {
				changed.push_back(ys[i] != 0.0f);
			}
			x_prev = xs[i];
			y_prev = ys[i];
			logic_expect = {};
			if (!changed.empty()) {
				bool all = true, any = false, none = true, not_all = false;
				for (const bool v : changed) {
					all = all && v;
					any = any || v;
					none = none && !v;
					not_all = not_all || !v;
				}
				logic_expect = { float(all), float(any), float(none), float(not_all) };
			}
			for (size_t op = 0; op < logic_expect.size(); ++op) {
				CAPTURE(op);
				CHECK(inst->value(logic_out[op]) == logic_expect[op]);
			}
		}
		eval(2, 3, false);
		CHECK(inst->value(cond_out[3]) == 0.0f);
		CHECK(inst->value(cond_out[4]) == 1.0f);
		CHECK(inst->value(cond_out[5]) == 0.0f);
		CHECK(inst->value(cond_out[6]) == 1.0f);
		CHECK(inst->value(cond_out[7]) == 0.0f);
		eval(3.0005f, 3, false);
		CHECK(inst->value(cond_out[3]) == 1.0f);

		eval(1.7f, 0, true);
		CHECK(inst->value(demux_clamp[1]) == 1.0f);
		CHECK(inst->value(demux_clamp[0]) + inst->value(demux_clamp[2]) == 0.0f);
		eval(1.7f, 0, false);
		CHECK(inst->value(demux_clamp[1]) == 0.0f);
		eval(7.2f, 0, true);
		CHECK(inst->value(demux_clamp[2]) == 1.0f);
		CHECK(inst->value(demux_wrap[1]) == 1.0f);
		eval(-1.5f, 0, true);
		CHECK(inst->value(demux_clamp[0]) == 1.0f);
		CHECK(inst->value(demux_wrap[1]) == 1.0f);

		eval(1, 0, true);
		CHECK(inst->value(sw_out[1]) == 1.0f);
		CHECK(inst->value(sw_out[0]) + inst->value(sw_out[2]) == 0.0f);
		eval(5, 0, true);
		CHECK(inst->value(sw_out[2]) == 1.0f);
		eval(0, 0, false);
		CHECK(inst->value(sw_out[0]) == 0.0f);

		eval(0, 0, false);
		CHECK(inst->value(vs_out) == 10.0f);
		eval(9, 0, false);
		CHECK(inst->value(vs_out) == 20.0f);

		eval(1.99f, 0, false);
		CHECK(inst->value(svs_out) == doctest::Approx(1.9));
		eval(-3, 0, false);
		CHECK(inst->value(svs_out) == 0.0f);
		eval(42, 0, false);
		CHECK(inst->value(svs_out) == 3.0f);
	}

	TEST_CASE("R9-VS-nodes Rules 4 to 7: Crossfader2 in whole degrees, LogicalExpression over the inputs that changed, "
			  "ValueSelector exact or keeping its Out, Physics speeds as magnitudes") {
		Builder b;
		const uint16_t ctrl = b.input(1, false), a = b.input(2, false), bb = b.input(3, false),
					   value = b.input(4, false);
		const uint16_t start = b.input(5, true), stop = b.input(6, true);
		const uint16_t cf1 = b.reg(), cf2 = b.reg();
		uint32_t n = b.node(SoundNodeType::Crossfader2);
		b.set(n, cp::Cf2Ctrl, Builder::R(ctrl));
		b.set(n, cp::Cf2Out1, Builder::R(cf1));
		b.set(n, cp::Cf2Out2, Builder::R(cf2));
		std::vector<uint16_t> logic;
		for (uint8_t op = 0; op < uint8_t(LogicalOp::Unknown); ++op) {
			const uint32_t e1 = b.child(SoundNodeType::LogicalExpressionEntry),
						   e2 = b.child(SoundNodeType::LogicalExpressionEntry);
			b.cset(e1, cp::LogicEntryTrigger, Builder::R(a));
			b.cset(e2, cp::LogicEntryTrigger, Builder::R(bb));
			const uint16_t o = b.reg();
			n = b.node(SoundNodeType::LogicalExpression, op, 0, { e1, e2 });
			b.set(n, cp::LogicTrigger, Builder::R(o));
			logic.push_back(o);
		}
		const uint16_t start_stop = b.reg();
		{
			const uint32_t e1 = b.child(SoundNodeType::LogicalExpressionEntry),
						   e2 = b.child(SoundNodeType::LogicalExpressionEntry);
			b.cset(e1, cp::LogicEntryTrigger, Builder::R(start));
			b.cset(e2, cp::LogicEntryTrigger, Builder::R(stop));
			n = b.node(SoundNodeType::LogicalExpression, uint8_t(LogicalOp::Or), 0, { e1, e2 });
			b.set(n, cp::LogicTrigger, Builder::R(start_stop));
		}
		const uint16_t vs_out = b.reg();
		{
			std::vector<uint32_t> cases;
			for (std::pair<float, float> cv : { std::pair{ 0.0f, 10.0f }, std::pair{ 1.0f, 20.0f } }) {
				const uint32_t c = b.child(SoundNodeType::ValueSelectorEntry);
				b.csetf(c, cp::CaseValue, cv.first);
				b.cset(c, cp::VsEntryInput, Builder::C(cv.second));
				cases.push_back(c);
			}
			n = b.node(SoundNodeType::ValueSelector, 0, 0, cases);
			b.set(n, cp::VsValue, Builder::R(value));
			b.set(n, cp::VsOut, Builder::R(vs_out));
			b.setf(n, cp::VsDefault, 5.0f);
		}
		const uint16_t dist = b.reg(), speed = b.reg(), rel = b.reg();
		n = b.node(SoundNodeType::Physics);
		b.set(n, cp::PhysDistance, Builder::R(dist));
		b.set(n, cp::PhysVelocity, Builder::R(speed));
		b.set(n, cp::PhysRelativeVelocity, Builder::R(rel));
		auto inst = instance(b.build());
		const auto eval = [&](float p_ctrl, float p_a, float p_b, float p_value) {
			inst->set_parameter(1, p_ctrl);
			inst->set_parameter(2, p_a);
			inst->set_parameter(3, p_b);
			inst->set_parameter(4, p_value);
			inst->evaluate(1.0 / 60.0);
		};

		const std::pair<float, std::pair<double, double>> fades[] = { { 0.25f, { 0.92718, 0.37461 } },
			{ 0.999f, { 0.01745, 0.99985 } }, { -3.0f, { 1.0, 0.0 } }, { 0.333f, { 0.87462, 0.48481 } },
			{ 0.5f, { 0.70711, 0.70711 } }, { 1.0f, { 0.0, 1.0 } } };
		for (const auto &[c, out] : fades) {
			CAPTURE(c);
			eval(c, 0, 0, 0);
			CHECK(inst->value(cf1) == doctest::Approx(out.first).epsilon(1e-4));
			CHECK(inst->value(cf2) == doctest::Approx(out.second).epsilon(1e-4));
		}

		eval(0, 0, 1, 0);
		eval(0, 1, 1, 0);
		CHECK(inst->value(logic[size_t(LogicalOp::And)]) == 1.0f);
		CHECK(inst->value(logic[size_t(LogicalOp::Or)]) == 1.0f);
		CHECK(inst->value(logic[size_t(LogicalOp::Nand)]) == 0.0f);
		CHECK(inst->value(logic[size_t(LogicalOp::Nor)]) == 0.0f);
		eval(0, 0, 1, 0);
		CHECK(inst->value(logic[size_t(LogicalOp::And)]) == 0.0f);
		CHECK(inst->value(logic[size_t(LogicalOp::Or)]) == 0.0f);
		CHECK(inst->value(logic[size_t(LogicalOp::Nand)]) == 1.0f);
		CHECK(inst->value(logic[size_t(LogicalOp::Nor)]) == 1.0f);
		eval(0, 0, 0, 0);
		eval(0, 1, 0, 0);
		CHECK(inst->value(logic[size_t(LogicalOp::And)]) == 1.0f);
		CHECK(inst->value(logic[size_t(LogicalOp::Nand)]) == 0.0f);
		eval(0, 1, 0, 0);
		CHECK(inst->value(logic[size_t(LogicalOp::And)]) == 0.0f);
		CHECK(inst->value(logic[size_t(LogicalOp::Or)]) == 0.0f);

		uint32_t fired = 0;
		for (int i = 0; i < 6; ++i) {
			if (i == 1) {
				inst->post_event(5, 0);
			}
			if (i == 3) {
				inst->post_event(6, 0);
			}
			eval(0, 1, 0, 0);
			fired += inst->value(start_stop) == 1.0f && (i == 1 || i == 3) ? 1u : 0u;
			if (i == 2 || i == 4) {
				CHECK(inst->value(start_stop) == 0.0f);
			}
		}
		CHECK(fired == 2);

		eval(0, 0, 0, 0);
		CHECK(inst->value(vs_out) == 10.0f);
		eval(0, 0, 0, 1.0005f);
		CHECK(inst->value(vs_out) == 10.0f);
		eval(0, 0, 0, 1.0f);
		CHECK(inst->value(vs_out) == 20.0f);
		eval(0, 0, 0, 7.0f);
		CHECK(inst->value(vs_out) == 20.0f);

		ba::EmitterState e;
		e.position = ba::Vec3{ 0.0f, 0.0f, 10.0f };
		e.velocity = ba::Vec3{ 3.0f, 0.0f, 4.0f };
		ba::ListenerState l;
		l.velocity = ba::Vec3{ 0.0f, 0.0f, 4.0f };
		inst->set_geometry(e, l);
		eval(0, 0, 0, 0);
		CHECK(inst->value(dist) == doctest::Approx(10.0));
		CHECK(inst->value(speed) == doctest::Approx(5.0));
		CHECK(inst->value(rel) == doctest::Approx(3.0));
	}

	TEST_CASE(
			"R9-VS-nodes Rules 1 to 3: the Timer ticks strictly past its period with the remainder carried, the "
			"EventGate drops events while cooling, the Lfo is filtered noise whose wander depends on the update rate") {
		Builder b;
		const uint16_t start = b.input(1, true), stop = b.input(2, true), in = b.input(3, true);
		const uint16_t tick = b.reg(), progress = b.reg(), gated = b.reg();
		uint32_t n = b.node(SoundNodeType::Timer, uint8_t(TimerMode::Repeating));
		b.set(n, cp::TimerStart, Builder::R(start));
		b.set(n, cp::TimerStop, Builder::R(stop));
		b.set(n, cp::TimerPeriod, Builder::C(1.26f));
		b.set(n, cp::TimerTick, Builder::R(tick));
		b.set(n, cp::TimerProgress, Builder::R(progress));
		n = b.node(SoundNodeType::EventGate);
		b.set(n, cp::GateIn, Builder::R(in));
		b.set(n, cp::GateEnable, Builder::C(1.0f));
		b.set(n, cp::GateCoolDown, Builder::C(0.7f));
		b.set(n, cp::GateOut, Builder::R(gated));
		std::vector<uint16_t> lfo;
		for (float hz : { 3.0f, 4.0f, 0.8f, 0.0f }) {
			const uint16_t o = b.reg();
			n = b.node(SoundNodeType::Lfo);
			b.setf(n, cp::LfoMin, -1.0f);
			b.setf(n, cp::LfoMax, 1.0f);
			b.set(n, cp::LfoAmplitude, Builder::C(1.0f));
			b.set(n, cp::LfoHz, Builder::C(hz));
			b.set(n, cp::LfoOut, Builder::R(o));
			lfo.push_back(o);
		}
		const std::shared_ptr<const SoundProgram> prog = b.build();

		auto inst = instance(prog);
		const double dt = 1.0 / 60.0;
		inst->evaluate(dt);
		inst->post_event(1, 0);
		inst->post_event(3, 0);
		std::vector<int> ticks;
		std::vector<int> passed;
		for (int k = 0; k < 160; ++k) {
			if (k == 10 || k == 43 || k == 44) {
				inst->post_event(3, 0);
			}
			if (k > 0) {
				inst->evaluate(dt);
			} else {
				inst->evaluate(dt);
				CHECK(inst->value(progress) == doctest::Approx(dt / 1.26).epsilon(1e-4));
			}
			if (inst->value(tick) == 1.0f) {
				ticks.push_back(k);
			}
			if (inst->value(gated) == 1.0f) {
				passed.push_back(k);
			}
		}
		CHECK(ticks == std::vector<int>{ 75, 151 });
		CHECK(passed == std::vector<int>{ 0, 43 });
		inst->post_event(1, 0);
		inst->post_event(2, 0);
		inst->evaluate(dt);
		CHECK(inst->value(progress) == 0.0f);
		for (int k = 0; k < 200; ++k) {
			inst->evaluate(dt);
			CHECK(inst->value(tick) == 0.0f);
		}

		const auto wander = [&](double p_fps, size_t p_lfo, double p_seconds, double &r_clipped) {
			auto run = instance(prog, nullptr, 7);
			double sum = 0.0, sum2 = 0.0;
			size_t count = 0, clipped = 0;
			const int updates = int(p_seconds * p_fps);
			for (int i = 0; i < updates; ++i) {
				run->evaluate(1.0 / p_fps);
				const double y = run->value(lfo[p_lfo]);
				sum += y;
				sum2 += y * y;
				clipped += std::fabs(y) >= 1.0 ? 1u : 0u;
				++count;
			}
			const double mean = sum / double(count);
			r_clipped = double(clipped) / double(count);
			return std::sqrt(std::max(0.0, sum2 / double(count) - mean * mean));
		};
		double clipped = 0.0;
		const double sd3 = wander(60.0, 0, 600.0, clipped);
		MESSAGE("Lfo Hz 3 at 60 updates/s: sd ", sd3, ", clipped ", clipped);
		CHECK(sd3 == doctest::Approx(0.357).epsilon(0.1));
		CHECK(clipped < 0.01);
		const double sd4 = wander(60.0, 1, 600.0, clipped);
		const double sd08 = wander(60.0, 2, 600.0, clipped);
		const double sd4_30 = wander(30.0, 1, 600.0, clipped);
		MESSAGE("Lfo Hz 4 / 0.8 at 60 updates/s: sd ", sd4, " / ", sd08, "; Hz 4 at 30 updates/s: ", sd4_30);
		CHECK(sd4 == doctest::Approx(0.320).epsilon(0.1));
		CHECK(sd08 == doctest::Approx(0.514).epsilon(0.1));
		CHECK(sd4_30 == doctest::Approx(0.253).epsilon(0.1));
		CHECK(wander(60.0, 3, 10.0, clipped) == 0.0);
	}

	TEST_CASE("R2-D1 frame updates: an instance given audio updates steps its graph only at them, by their dt, two in "
			  "one block at different frames twice and two at one frame once over both") {
		Builder b;
		const uint16_t start = b.input(1, true);
		const uint16_t progress = b.reg(), tick = b.reg();
		const uint32_t n = b.node(SoundNodeType::Timer, uint8_t(TimerMode::Repeating));
		b.set(n, cp::TimerStart, Builder::R(start));
		b.set(n, cp::TimerPeriod, Builder::C(10.0f));
		b.set(n, cp::TimerTick, Builder::R(tick));
		b.set(n, cp::TimerProgress, Builder::R(progress));
		auto inst = instance(b.build());
		Buses buses;
		const double frame = 1.0 / 60.0;
		inst->post_event(1, 0);
		inst->audio_update(float(frame), 0);
		buses.block(*inst, 0);
		CHECK(inst->value(progress) == doctest::Approx(frame / 10.0).epsilon(1e-4));
		buses.block(*inst, 512);
		CHECK(inst->value(progress) == doctest::Approx(frame / 10.0).epsilon(1e-4));
		inst->audio_update(float(frame / 2.0), 0);
		inst->audio_update(float(frame / 2.0), 200);
		buses.block(*inst, 1024);
		CHECK(inst->value(progress) == doctest::Approx(2.0 * frame / 10.0).epsilon(1e-4));
		inst->audio_update(float(frame / 2.0), 0);
		inst->audio_update(float(frame / 2.0), 0);
		buses.block(*inst, 1536);
		CHECK(inst->value(progress) == doctest::Approx(3.0 * frame / 10.0).epsilon(1e-4));
	}

	TEST_CASE("Adsr, Lfo, NumberGenerator, ParameterFilterLinear, Timer, EventGate over time") {
		Builder b;
		const uint16_t trig = b.input(1, true), rel = b.input(2, true), in = b.input(3, false), gate_en = b.input(4, false, 1.0f);
		const uint16_t adsr = b.reg(), fin = b.reg(), lfo = b.reg(), num = b.reg(), pfl = b.reg(), tick = b.reg(), progress = b.reg(), gated = b.reg();
		uint32_t n = b.node(SoundNodeType::Adsr);
		b.set(n, cp::AdsrA, Builder::C(0.1f));
		b.set(n, cp::AdsrD, Builder::C(0.1f));
		b.set(n, cp::AdsrS, Builder::C(0.5f));
		b.set(n, cp::AdsrR, Builder::C(0.2f));
		b.set(n, cp::AdsrTrigger, Builder::R(trig));
		b.set(n, cp::AdsrRelease, Builder::R(rel));
		b.set(n, cp::AdsrValue, Builder::R(adsr));
		b.set(n, cp::AdsrFinished, Builder::R(fin));
		n = b.node(SoundNodeType::Lfo);
		b.setf(n, cp::LfoMin, 0.96f);
		b.setf(n, cp::LfoMax, 1.0f);
		b.set(n, cp::LfoAmplitude, Builder::C(1.0f));
		b.set(n, cp::LfoHz, Builder::C(4.0f));
		b.set(n, cp::LfoOut, Builder::R(lfo));
		n = b.node(SoundNodeType::NumberGenerator);
		b.setf(n, cp::NumMin, 1.21f);
		b.setf(n, cp::NumMax, 1.262f);
		b.set(n, cp::NumTrigger, Builder::R(trig));
		b.set(n, cp::NumY, Builder::R(num));
		n = b.node(SoundNodeType::ParameterFilterLinear);
		b.set(n, cp::PflIn, Builder::R(in));
		b.set(n, cp::PflAttack, Builder::C(10.0f));
		b.set(n, cp::PflRelease, Builder::C(0.5f));
		b.set(n, cp::PflOut, Builder::R(pfl));
		n = b.node(SoundNodeType::Timer, uint8_t(TimerMode::Repeating));
		b.set(n, cp::TimerStart, Builder::R(trig));
		b.set(n, cp::TimerStop, Builder::R(rel));
		b.set(n, cp::TimerPeriod, Builder::C(0.25f));
		b.set(n, cp::TimerTick, Builder::R(tick));
		b.set(n, cp::TimerProgress, Builder::R(progress));
		n = b.node(SoundNodeType::EventGate);
		b.set(n, cp::GateIn, Builder::R(trig));
		b.set(n, cp::GateEnable, Builder::R(gate_en));
		b.set(n, cp::GateCoolDown, Builder::C(0.5f));
		b.set(n, cp::GateOut, Builder::R(gated));
		const std::shared_ptr<const SoundProgram> prog = b.build();
		auto inst = instance(prog, nullptr, 5);
		const double dt = 0.001;
		inst->evaluate(dt);
		CHECK(inst->value(num) == doctest::Approx(1.21f));
		CHECK(inst->value(adsr) == 0.0f);
		inst->post_event(1, 0);
		inst->evaluate(dt);
		CHECK(inst->value(gated) == 1.0f);
		const float drawn = inst->value(num);
		CHECK(drawn >= 1.21f);
		CHECK(drawn <= 1.262f);
		double t = 0.0;
		float lfo_min = 10, lfo_max = -10;
		uint32_t ticks = 0;
		bool reached_one = false;
		for (int i = 0; i < 400; ++i) {
			inst->evaluate(dt);
			t += dt;
			reached_one = reached_one || inst->value(adsr) >= 0.999f;
			lfo_min = std::min(lfo_min, inst->value(lfo));
			lfo_max = std::max(lfo_max, inst->value(lfo));
			ticks += inst->value(tick) == 1.0f ? 1 : 0;
			if (i == 50) {
				inst->post_event(1, 0);
			}
			if (i == 51) {
				CHECK(inst->value(gated) == 0.0f);
			}
		}
		CHECK(reached_one);
		CHECK(inst->value(adsr) == doctest::Approx(0.5f));
		CHECK(lfo_min >= 0.96f);
		CHECK(lfo_max <= 1.0f);
		CHECK(lfo_max > lfo_min);
		CHECK(ticks == 1);

		inst->post_event(2, 0);
		inst->evaluate(dt);
		bool finished = false;
		for (int i = 0; i < 300 && !finished; ++i) {
			inst->evaluate(dt);
			finished = inst->value(fin) == 1.0f;
		}
		CHECK(finished);
		CHECK(inst->value(adsr) == 0.0f);

		inst->set_parameter(3, 1.0f);
		inst->evaluate(0.05);
		inst->evaluate(0.0);
		CHECK(inst->value(pfl) == doctest::Approx(0.51f));
		inst->evaluate(1.0);
		inst->evaluate(0.0);
		CHECK(inst->value(pfl) == 1.0f);
		inst->set_parameter(3, 0.0f);
		inst->evaluate(1.0);
		inst->evaluate(0.0);
		CHECK(inst->value(pfl) == doctest::Approx(0.5f));

		auto same = instance(prog, nullptr, 5), other = instance(prog, nullptr, 6);
		for (auto *p : { same.get(), other.get() }) {
			p->evaluate(dt);
			p->post_event(1, 0);
			p->evaluate(dt);
		}
		CHECK(same->value(num) == drawn);
		CHECK(other->value(num) != drawn);
	}

	TEST_CASE("an Adsr with no Release input releases over R once its Trigger reads off: an event pulse plays the "
			  "envelope out, a level holds it, a connected Release still holds") {
		Builder b;
		const uint16_t pulse = b.input(1, true), level = b.input(2, false), rel = b.input(3, true);
		const uint16_t step = b.reg(), step_done = b.reg(), held = b.reg(), latched = b.reg();
		const auto adsr = [&](uint16_t p_trigger, std::optional<uint16_t> p_release, float p_r, uint16_t p_value,
								  std::optional<uint16_t> p_finished) {
			const uint32_t n = b.node(SoundNodeType::Adsr);
			b.set(n, cp::AdsrA, Builder::C(0.0f));
			b.set(n, cp::AdsrD, Builder::C(0.0f));
			b.set(n, cp::AdsrS, Builder::C(1.0f));
			b.set(n, cp::AdsrR, Builder::C(p_r));
			b.set(n, cp::AdsrTrigger, Builder::R(p_trigger));
			if (p_release) {
				b.set(n, cp::AdsrRelease, Builder::R(*p_release));
			}
			b.set(n, cp::AdsrValue, Builder::R(p_value));
			if (p_finished) {
				b.set(n, cp::AdsrFinished, Builder::R(*p_finished));
			}
		};
		adsr(pulse, std::nullopt, 0.5f, step, step_done);
		adsr(level, std::nullopt, 0.2f, held, std::nullopt);
		adsr(pulse, rel, 0.2f, latched, std::nullopt);
		auto inst = instance(b.build());
		const double dt = 0.01;
		inst->evaluate(dt);
		inst->post_event(1, 0);
		inst->set_parameter(2, 1.0f);
		inst->evaluate(dt);
		CHECK(inst->value(step) == 1.0f);
		CHECK(inst->value(held) == 1.0f);
		CHECK(inst->value(latched) == 1.0f);
		inst->evaluate(dt);
		inst->evaluate(0.0);
		CHECK(inst->value(step) == doctest::Approx(0.98f));
		float at_300ms = -1.0f;
		bool finished = false;
		for (int i = 0; i < 60; ++i) {
			inst->evaluate(dt);
			at_300ms = i == 29 ? inst->value(step) : at_300ms;
			finished = finished || inst->value(step_done) == 1.0f;
		}
		MESSAGE("a pulse-triggered Adsr with R 0.5 s and no Release input: ", at_300ms, " at 0.3 s");
		CHECK(at_300ms == doctest::Approx(0.4f).epsilon(0.03));
		CHECK(inst->value(step) == 0.0f);
		CHECK(finished);
		CHECK(inst->value(held) == 1.0f);
		CHECK(inst->value(latched) == 1.0f);
		inst->set_parameter(2, 0.0f);
		for (int i = 0; i < 30; ++i) {
			inst->evaluate(dt);
		}
		CHECK(inst->value(held) == 0.0f);
		CHECK(inst->value(latched) == 1.0f);
		inst->post_event(3, 0);
		for (int i = 0; i < 30; ++i) {
			inst->evaluate(dt);
		}
		CHECK(inst->value(latched) == 0.0f);
	}

	TEST_CASE("an Adsr whose Release input reads a held level releases once, linearly over R, and finishes") {
		Builder b;
		const uint16_t pulse = b.input(1, true), level = b.input(2, false);
		const uint16_t value = b.reg(), done = b.reg();
		const uint32_t n = b.node(SoundNodeType::Adsr);
		b.set(n, cp::AdsrA, Builder::C(0.0f));
		b.set(n, cp::AdsrD, Builder::C(0.0f));
		b.set(n, cp::AdsrS, Builder::C(1.0f));
		b.set(n, cp::AdsrR, Builder::C(0.5f));
		b.set(n, cp::AdsrTrigger, Builder::R(pulse));
		b.set(n, cp::AdsrRelease, Builder::R(level));
		b.set(n, cp::AdsrValue, Builder::R(value));
		b.set(n, cp::AdsrFinished, Builder::R(done));
		auto inst = instance(b.build());
		const double dt = 0.01;
		inst->evaluate(dt);
		inst->post_event(1, 0);
		inst->evaluate(dt);
		CHECK(inst->value(value) == 1.0f);
		inst->set_parameter(2, 1.0f);
		float at_250ms = -1.0f;
		bool finished = false;
		for (int i = 0; i < 60; ++i) {
			inst->evaluate(dt);
			at_250ms = i == 25 ? inst->value(value) : at_250ms;
			finished = finished || inst->value(done) == 1.0f;
		}
		MESSAGE("an Adsr with R 0.5 s under a held Release: ", at_250ms, " at 0.25 s, ", inst->value(value),
				" at 0.6 s");
		CHECK(at_250ms == doctest::Approx(0.5f).epsilon(0.05));
		CHECK(inst->value(value) == 0.0f);
		CHECK(finished);
		CHECK(inst->finished());
	}

	TEST_CASE("a SingleShot Timer whose Period reads 0 ticks once at its first step: the modular explosions' 20 to "
			  "1020 m "
			  "delay, 0 s within 20 m, triggers its Adsr and the instance finishes") {
		Builder b;
		const uint16_t start = b.input(1, true);
		const uint16_t dist = b.reg(), period = b.reg(), tick = b.reg(), env = b.reg(), done = b.reg();
		uint32_t n = b.node(SoundNodeType::Physics);
		b.set(n, cp::PhysDistance, Builder::R(dist));
		n = b.node(SoundNodeType::ScaleClamp);
		b.set(n, cp::ScIn, Builder::R(dist));
		b.set(n, cp::ScInMin, Builder::C(20.0f));
		b.set(n, cp::ScInMax, Builder::C(1020.0f));
		b.set(n, cp::ScOutMin, Builder::C(0.0f));
		b.set(n, cp::ScOutMax, Builder::C(3.0f));
		b.set(n, cp::ScOut, Builder::R(period));
		n = b.node(SoundNodeType::Timer, uint8_t(TimerMode::SingleShot));
		b.set(n, cp::TimerStart, Builder::R(start));
		b.set(n, cp::TimerPeriod, Builder::R(period));
		b.set(n, cp::TimerTick, Builder::R(tick));
		n = b.node(SoundNodeType::Adsr);
		b.set(n, cp::AdsrA, Builder::C(0.01f));
		b.set(n, cp::AdsrD, Builder::C(0.01f));
		b.set(n, cp::AdsrS, Builder::C(0.0f));
		b.set(n, cp::AdsrR, Builder::C(0.01f));
		b.set(n, cp::AdsrTrigger, Builder::R(tick));
		b.set(n, cp::AdsrValue, Builder::R(env));
		b.set(n, cp::AdsrFinished, Builder::R(done));
		const std::shared_ptr<const SoundProgram> prog = b.build();
		struct Run {
			uint32_t ticks = 0;
			int first_tick = -1;
			int finished_at = -1;
			float env_peak = 0.0f;
		};
		const auto run = [&](float p_distance) {
			auto inst = instance(prog);
			ba::EmitterState e;
			e.position = ba::Vec3{ 0.0f, 0.0f, p_distance };
			inst->set_geometry(e, ba::ListenerState{});
			const double dt = 0.005;
			inst->evaluate(dt);
			inst->post_event(1, 0);
			Run r;
			for (int i = 0; i < 1000 && r.finished_at < 0; ++i) {
				inst->evaluate(dt);
				if (inst->value(tick) == 1.0f) {
					++r.ticks;
					r.first_tick = r.first_tick < 0 ? i : r.first_tick;
				}
				r.env_peak = std::max(r.env_peak, inst->value(env));
				if (i > 0 && inst->finished()) {
					r.finished_at = i;
				}
			}
			return r;
		};
		for (const float d : { 0.0f, 5.0f, 20.0f }) {
			CAPTURE(d);
			const Run r = run(d);
			CHECK(r.ticks == 1);
			CHECK(r.first_tick >= 0);
			CHECK(r.first_tick <= 2);
			CHECK(r.env_peak > 0.9f);
			CHECK(r.finished_at >= 0);
			CHECK(r.finished_at < 20);
		}
		const Run far = run(520.0f);
		CHECK(far.ticks == 1);
		CHECK(far.first_tick >= 298);
		CHECK(far.first_tick <= 302);
		CHECK(far.env_peak > 0.9f);
		CHECK(far.finished_at > far.first_tick);
	}

	TEST_CASE("MultiCrossfader reading R: bands, Start/Stop gating, LockControlValue") {
		Builder b;
		const uint16_t d = b.input(1, false), start = b.input(2, true), stop = b.input(3, true);
		struct G {
			float begin, end;
			FaderType type;
			uint16_t amp, s, e;
		};
		std::vector<G> gs{ { 1, 5, FaderType::Linear, 0, 0, 0 }, { 20, 50, FaderType::Cosine, 0, 0, 0 }, { 250, 300, FaderType::Cosine, 0, 0, 0 } };
		std::vector<uint32_t> kids;
		for (G &g : gs) {
			const uint32_t c = b.child(SoundNodeType::MultiCrossfaderGroup, uint8_t(g.type));
			g.amp = b.reg();
			g.s = b.reg();
			g.e = b.reg();
			b.csetf(c, cp::GroupFadeAmplitude, 1.0f);
			b.csetf(c, cp::GroupFadeBegin, g.begin);
			b.csetf(c, cp::GroupFadeEnd, g.end);
			b.cset(c, cp::GroupAmplitude, Builder::R(g.amp));
			b.cset(c, cp::GroupStart, Builder::R(g.s));
			b.cset(c, cp::GroupStop, Builder::R(g.e));
			kids.push_back(c);
		}
		const uint32_t mcf = b.node(SoundNodeType::MultiCrossfader, 0, 0, kids);
		b.set(mcf, cp::McfControl, Builder::R(d));
		b.set(mcf, cp::McfStart, Builder::R(start));
		b.set(mcf, cp::McfStop, Builder::R(stop));

		const uint32_t gc = b.child(SoundNodeType::MultiCrossfaderGroup, uint8_t(FaderType::Linear));
		const uint16_t gate_start = b.reg(), gate_stop = b.reg();
		b.csetf(gc, cp::GroupFadeAmplitude, 1.0f);
		b.csetf(gc, cp::GroupFadeBegin, 300);
		b.csetf(gc, cp::GroupFadeEnd, 301);
		b.cset(gc, cp::GroupStart, Builder::R(gate_start));
		b.cset(gc, cp::GroupStop, Builder::R(gate_stop));
		const uint32_t gate = b.node(SoundNodeType::MultiCrossfader, 0, kFlagLockControlValue, { gc });
		b.set(gate, cp::McfControl, Builder::R(d));
		b.set(gate, cp::McfStart, Builder::R(start));
		b.set(gate, cp::McfStop, Builder::R(stop));
		auto inst = instance(b.build());
		const auto at = [&](float metres) {
			inst->set_parameter(1, metres);
			inst->evaluate(0.0);
		};
		at(0);
		CHECK(inst->value(gs[0].amp) == 1.0f);
		CHECK(inst->value(gs[1].amp) == 0.0f);
		at(3);
		CHECK(inst->value(gs[0].amp) == doctest::Approx(0.5f));
		CHECK(inst->value(gs[1].amp) == doctest::Approx(0.5f));
		at(10);
		CHECK(inst->value(gs[0].amp) == 0.0f);
		CHECK(inst->value(gs[1].amp) == 1.0f);
		at(35);
		CHECK(inst->value(gs[1].amp) == doctest::Approx(0.5f));
		CHECK(inst->value(gs[2].amp) == doctest::Approx(0.5f));
		at(100);
		CHECK(inst->value(gs[2].amp) == 1.0f);
		at(275);
		CHECK(inst->value(gs[2].amp) == doctest::Approx(0.5f));
		at(310);
		CHECK(inst->value(gs[2].amp) == 0.0f);
		CHECK(inst->crossfader_group_amplitude(mcf, 2) == 0.0f);

		inst->set_parameter(1, 302);
		inst->post_event(2, 0);
		inst->evaluate(0.0);
		CHECK(inst->value(gate_start) == 0.0f);
		inst->set_parameter(1, 299);
		inst->post_event(2, 0);
		inst->evaluate(0.0);
		CHECK(inst->value(gate_start) == 1.0f);
		CHECK(inst->value(gs[2].s) == 1.0f);
		CHECK(inst->value(gs[0].s) == 0.0f);

		inst->set_parameter(1, 10);
		inst->evaluate(0.0);
		CHECK(inst->value(gs[1].s) == 1.0f);
		CHECK(inst->value(gs[2].e) == 1.0f);
		CHECK(inst->value(gs[0].s) == 0.0f);
		CHECK(inst->value(gs[0].e) == 0.0f);
		inst->set_parameter(1, 400);
		inst->evaluate(0.0);
		CHECK(inst->value(gs[1].e) == 1.0f);
		CHECK(inst->value(gs[2].s) == 0.0f);
		CHECK(inst->crossfader_group_amplitude(gate, 0) == 1.0f);
		CHECK(inst->value(gate_start) == 0.0f);
		inst->post_event(3, 0);
		inst->evaluate(0.0);
		CHECK(inst->value(gate_stop) == 1.0f);
		CHECK(inst->value(gs[1].e) == 0.0f);
		CHECK(inst->value(gs[2].e) == 0.0f);
		inst->set_parameter(1, 10);
		inst->evaluate(0.0);
		CHECK(inst->value(gs[1].s) == 0.0f);
	}

	TEST_CASE("Sampler: stepped steps on their frames on alternating slots, Delay latched, Release plays the tail") {
		const TestWave w = make_wave(5, 1000, 1, 3);
		Builder b;
		const uint16_t trig = b.input(1, true), step = b.input(2, true), rel = b.input(3, true), es = b.input(4, false, 1.0f);
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		const uint32_t s = b.sampler(2, 0, SamplerLoop::Release);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		b.set(s, cp::SmpStep, Builder::R(step));
		b.set(s, cp::SmpRelease, Builder::R(rel));
		b.set(s, cp::SmpEnableStep, Builder::R(es));
		b.set(s, cp::SmpDelay, Builder::C(0.01f));
		auto inst = instance(b.build(), w.bank);
		ba::SamplerTrace trace;
		trace.entries.resize(64);
		inst->set_sampler_trace(&trace);
		Buses buses;
		inst->post_event(1, 100);
		buses.block(*inst, 0);
		inst->post_event(2, 300);
		buses.block(*inst, 512);
		buses.block(*inst, 1024);
		inst->post_event(2, 7);
		buses.block(*inst, 1536);
		inst->post_event(3, 0);
		for (uint64_t f = 2048; f < 8192; f += 512) {
			buses.block(*inst, f);
		}
		const std::vector<SamplerTraceEntry> e = entries(trace);
		REQUIRE(e.size() >= 5);
		CHECK(e[0].kind == SamplerTraceKind::Trigger);
		CHECK(e[0].frame == 100 + 480);
		CHECK(e[0].segment == 0);
		CHECK(e[1].kind == SamplerTraceKind::Step);
		CHECK(e[1].frame == 812 + 480);
		CHECK(e[1].slot != e[0].slot);
		CHECK(e[1].segment == 1);

		bool slot0_end = false, tail = false;
		uint64_t step2 = 0;
		uint8_t step2_slot = 0;
		for (const SamplerTraceEntry &x : e) {
			slot0_end = slot0_end || (x.kind == SamplerTraceKind::End && x.slot == e[0].slot && x.frame >= 580 + 1000 && x.frame <= 580 + 1003);
			if (x.kind == SamplerTraceKind::Step && x.frame == 1543 + 480) {
				step2 = x.frame;
				step2_slot = x.slot;
			}
			if (x.kind == SamplerTraceKind::Tail) {
				tail = true;
				CHECK(x.segment == 4);
				CHECK(x.slot == step2_slot);
				CHECK(x.prev_end == x.frame);
			}
		}
		CHECK(slot0_end);
		CHECK(step2 == 1543 + 480);
		CHECK(tail);
		CHECK(e.back().kind == SamplerTraceKind::End);
		CHECK(inst->finished());

		Buses again;
		auto second = instance(std::make_shared<SoundProgram>(inst->program()), w.bank);
		second->post_event(1, 100);
		again.block(*second, 0);
		again.block(*second, 512);
		CHECK(again.left(100 + 480 - 512 - 1) == 0.0f);
		CHECK(again.left(100 + 480 - 512) == doctest::Approx(1000.0f / 32768.0f));
	}

	TEST_CASE("an instance finishes only once the tail of a filter after its sampler has rung out on the bus") {
		const TestWave w = make_pieces(1, 1000, "");
		Builder b;
		const uint16_t trig = b.input(1, true);
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_pieces" });
		const uint32_t s = b.sampler(1, 0, SamplerLoop::None);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		SoundVoicePlugin hp;
		hp.id = fourcc("HI20");
		hp.channels = 1;
		b.p.plugins.insert(b.p.plugins.begin() + 4, hp);
		b.p.voices[0].plugins_count = 6;
		b.p.links.push_back(SoundPluginLink{ s, SoundPluginRef{ 0, 4 }, 0, false, Builder::C(20.0f) });
		auto inst = instance(b.build(), w.bank);
		ba::SamplerTrace trace;
		trace.entries.resize(16);
		inst->set_sampler_trace(&trace);
		Buses buses;
		inst->post_event(1, 0);
		uint64_t first = 0, end_frame = 0;
		float edge_at_end = 0.0f;
		for (; first < 512 * 200; first += 512) {
			buses.block(*inst, first);
			for (const SamplerTraceEntry &e : entries(trace)) {
				if (e.kind == SamplerTraceKind::End && end_frame == 0) {
					end_frame = e.frame;
					edge_at_end = inst->edge().edge;
				}
			}
			if (inst->finished()) {
				break;
			}
		}
		REQUIRE(end_frame > 0);
		CHECK(edge_at_end > ba::kAudibleStep);
		REQUIRE(inst->finished());
		CHECK(inst->edge().edge <= ba::kSilentEdge);
		CHECK(first + 512 - end_frame < 48000 / 4);
	}

	TEST_CASE("a sound that wakes a quiet voice pans from where it is, not from where the voice's last sound was") {
		const TestWave w = make_wave(1, 4800, -1, -1, 48000, true);
		Builder b;
		const uint16_t trig = b.input(1, true);
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		const uint32_t s = b.sampler(1, 0, SamplerLoop::None);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		SoundVoicePlugin pan;
		pan.id = fourcc("Pn21");
		pan.channels = 1;
		b.p.plugins.insert(b.p.plugins.begin() + 4, pan);
		b.p.voices[0].plugins_count = 6;
		auto inst = instance(b.build(), w.bank);
		ba::EmitterState emitter;
		emitter.position = ba::Vec3{ -10.0f, 0.0f, 0.0f };
		inst->set_geometry(emitter, ba::ListenerState{});
		Buses buses;
		inst->post_event(1, 0);
		uint64_t first = 0;
		for (; first < 512 * 16; first += 512) {
			buses.block(*inst, first);
		}
		CHECK(inst->stats().pan_steps == 0);
		emitter.position = ba::Vec3{ 10.0f, 0.0f, 0.0f };
		inst->set_geometry(emitter, ba::ListenerState{});
		buses.block(*inst, first);
		first += 512;
		inst->post_event(1, 454);
		buses.block(*inst, first);
		float left = 0.0f, right = 0.0f;
		for (uint32_t i = 454; i < 512; ++i) {
			left = std::max(left, std::fabs(buses.b.channels[size_t(MasterBus::GameMixMain)][0][i]));
			right = std::max(right, std::fabs(buses.b.channels[size_t(MasterBus::GameMixMain)][1][i]));
		}
		CHECK(std::max(left, right) > 0.01f);
		CHECK(inst->stats().pan_steps == 0);
	}

	TEST_CASE("a pan change ramps over the whole block even when an event splits the block early") {
		const TestWave w = make_wave(1, 48000, -1, -1, 48000, true);
		Builder b;
		const uint16_t trig = b.input(1, true);
		(void)b.input(2, true);
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		const uint32_t s = b.sampler(1, 0, SamplerLoop::None);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		SoundVoicePlugin pan;
		pan.id = fourcc("Pn21");
		pan.channels = 1;
		b.p.plugins.insert(b.p.plugins.begin() + 4, pan);
		b.p.voices[0].plugins_count = 6;
		auto inst = instance(b.build(), w.bank);
		ba::EmitterState emitter;
		emitter.position = ba::Vec3{ 5.0f, 0.0f, 8.66f };
		inst->set_geometry(emitter, ba::ListenerState{});
		Buses buses;
		inst->post_event(1, 0);
		buses.block(*inst, 0);
		buses.block(*inst, 512);
		const float *l = buses.b.channels[size_t(MasterBus::GameMixMain)][0];
		const float *r = buses.b.channels[size_t(MasterBus::GameMixMain)][1];
		float left_before = 0.0f, right_before = 0.0f;
		for (uint32_t i = 464; i < 512; ++i) {
			left_before = std::max(left_before, std::fabs(l[i]));
			right_before = std::max(right_before, std::fabs(r[i]));
		}
		emitter.position = ba::Vec3{ -5.0f, 0.0f, 8.66f };
		inst->set_geometry(emitter, ba::ListenerState{});
		inst->post_event(2, 6);
		buses.block(*inst, 1024);
		float left_after = 0.0f, right_after = 0.0f;
		for (uint32_t i = 464; i < 512; ++i) {
			left_after = std::max(left_after, std::fabs(l[i]));
			right_after = std::max(right_after, std::fabs(r[i]));
		}
		CHECK(left_before > 0.1f);
		CHECK(left_before > right_before * 1.5f);
		CHECK(right_after == doctest::Approx(left_before).epsilon(0.05));
		CHECK(left_after == doctest::Approx(right_before).epsilon(0.05));
		CHECK(inst->stats().pan_steps == 0);
	}

	TEST_CASE("a source within the 2.5 m pan near zone plays centred and does not swing as it passes the listener") {
		const TestWave w = make_wave(1, 48000, -1, -1, 48000, true);
		Builder b;
		const uint16_t trig = b.input(1, true);
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		const uint32_t s = b.sampler(1, 0, SamplerLoop::None);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		SoundVoicePlugin pan;
		pan.id = fourcc("Pn21");
		pan.channels = 1;
		b.p.plugins.insert(b.p.plugins.begin() + 4, pan);
		b.p.voices[0].plugins_count = 6;
		auto inst = instance(b.build(), w.bank);
		const auto peaks = [](const Buses &p_buses) {
			const float *l = p_buses.b.channels[size_t(MasterBus::GameMixMain)][0];
			const float *r = p_buses.b.channels[size_t(MasterBus::GameMixMain)][1];
			float left = 0.0f, right = 0.0f;
			for (uint32_t i = 0; i < 512; ++i) {
				left = std::max(left, std::fabs(l[i]));
				right = std::max(right, std::fabs(r[i]));
			}
			return std::pair{ left, right };
		};
		ba::EmitterState emitter;
		emitter.position = ba::Vec3{ 0.5f, 0.0f, 0.27f };
		inst->set_geometry(emitter, ba::ListenerState{});
		Buses buses;
		inst->post_event(1, 0);
		buses.block(*inst, 0);
		buses.block(*inst, 512);
		const auto [left_before, right_before] = peaks(buses);
		emitter.position = ba::Vec3{ -0.5f, 0.0f, 0.27f };
		inst->set_geometry(emitter, ba::ListenerState{});
		buses.block(*inst, 1024);
		const auto [left_during, right_during] = peaks(buses);
		buses.block(*inst, 1536);
		const auto [left_after, right_after] = peaks(buses);
		REQUIRE(left_before > 0.1f);
		CHECK(left_before == doctest::Approx(right_before).epsilon(1e-3));
		CHECK(left_during == doctest::Approx(left_before).epsilon(1e-3));
		CHECK(right_during == doctest::Approx(right_before).epsilon(1e-3));
		CHECK(left_after == doctest::Approx(left_before).epsilon(1e-3));
		CHECK(right_after == doctest::Approx(right_before).epsilon(1e-3));
		CHECK(inst->stats().pan_steps == 0);
	}

	TEST_CASE("Sampler: a slot stepped twice within a block or across a block edge fades every old play out") {
		const TestWave w = make_wave(5, 4800, 1, 3, 48000, true);
		Builder b;
		const uint16_t trig = b.input(1, true), step = b.input(2, true);
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		const uint32_t s = b.sampler(1, 0, SamplerLoop::Release);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		b.set(s, cp::SmpStep, Builder::R(step));
		b.set(s, cp::SmpEnableStep, Builder::C(1.0f));
		auto inst = instance(b.build(), w.bank);
		Buses buses;
		std::vector<float> out;
		const auto block = [&](uint64_t p_first) {
			buses.block(*inst, p_first);
			out.insert(out.end(), buses.b.channels[size_t(MasterBus::GameMixMain)][0],
					buses.b.channels[size_t(MasterBus::GameMixMain)][0] + 512);
		};
		inst->post_event(1, 0);
		block(0);
		inst->post_event(2, 100);
		inst->post_event(2, 160);
		block(512);
		inst->post_event(2, 500);
		block(1024);
		inst->post_event(2, 20);
		block(1536);
		block(2048);
		float largest = 0.0f, loudest = 0.0f;
		for (size_t i = 1; i < out.size(); ++i) {
			largest = std::max(largest, std::fabs(out[i] - out[i - 1]));
			loudest = std::max(loudest, std::fabs(out[i]));
		}
		const float sine_step = 16000.0f / 32768.0f * float(2.0 * kPi * 1000.0 / 48000.0);
		MESSAGE("largest sample step " << largest << ", sine step " << sine_step << ", peak " << loudest);
		CHECK(loudest > 0.4f);
		CHECK(largest < 2.5f * sine_step);
		CHECK(inst->stats().slot_takeovers == 4);
		CHECK(inst->stats().takeover_cuts == 0);
	}

	TEST_CASE("Sampler: unstepped LtRelease plays loop segments back to back; Trigger and Release together play intro then tail") {
		const TestWave w = make_wave(5, 1000, 1, 3);
		Builder b;
		const uint16_t trig = b.input(1, true), rel = b.input(3, true);
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		const uint32_t s = b.sampler(2, 0, SamplerLoop::Release);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		b.set(s, cp::SmpRelease, Builder::R(rel));
		const std::shared_ptr<const SoundProgram> prog = b.build();
		{
			auto inst = instance(prog, w.bank);
			ba::SamplerTrace trace;
			trace.entries.resize(64);
			inst->set_sampler_trace(&trace);
			Buses buses;
			inst->post_event(1, 0);
			uint64_t f = 0;
			for (; f < 6000; f += 512) {
				buses.block(*inst, f);
			}
			inst->post_event(3, 0);
			for (; f < 12000; f += 512) {
				buses.block(*inst, f);
			}
			const std::vector<SamplerTraceEntry> e = entries(trace);
			REQUIRE(e.size() >= 8);
			CHECK(e[0].kind == SamplerTraceKind::Trigger);
			for (size_t i = 1; i + 1 < e.size(); ++i) {
				CHECK(e[i].slot == e[0].slot);
				CHECK(e[i].frame == e[i - 1].frame + 1000);
				CHECK(e[i].prev_end == e[i].frame);
			}

			CHECK(e[1].segment == 1);
			CHECK(e[3].segment == 3);
			CHECK(e[4].segment == 1);
			const SamplerTraceEntry &tail = e[e.size() - 2];
			CHECK(tail.kind == SamplerTraceKind::Tail);
			CHECK(tail.segment == 4);
			CHECK(tail.frame == 7000);
			CHECK(e.back().kind == SamplerTraceKind::End);
		}
		{

			auto inst = instance(prog, w.bank);
			ba::SamplerTrace trace;
			trace.entries.resize(16);
			inst->set_sampler_trace(&trace);
			Buses buses;
			inst->post_event(1, 10);
			inst->post_event(3, 10);
			for (uint64_t f = 0; f < 4096; f += 512) {
				buses.block(*inst, f);
			}
			const std::vector<SamplerTraceEntry> e = entries(trace);
			REQUIRE(e.size() == 3);
			CHECK(e[0].segment == 0);
			CHECK(e[1].kind == SamplerTraceKind::Tail);
			CHECK(e[1].segment == 4);
			CHECK(e[1].frame == 1010);
			CHECK(e[2].kind == SamplerTraceKind::End);
			CHECK(inst->finished());
		}
	}

	TEST_CASE("Sampler: resampler is bit-exact at ratio 1 and clean at 0.5 and 2") {
		const TestWave w = make_wave(1, 48000, -1, -1, 48000, true);
		for (float pitch : { 1.0f, 0.5f, 2.0f }) {
			Builder b;
			const uint16_t trig = b.input(1, true);
			b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
			const uint32_t s = b.sampler(1, 0, SamplerLoop::None);
			b.set(s, cp::SmpTrigger, Builder::R(trig));
			b.set(s, cp::SmpPitch, Builder::C(pitch));
			auto inst = instance(b.build(), w.bank);
			Buses buses;
			inst->post_event(1, 0);
			std::vector<float> out;
			for (uint64_t f = 0; f < 16384; f += 512) {
				buses.block(*inst, f);
				out.insert(out.end(), buses.b.channels[size_t(MasterBus::GameMixMain)][0], buses.b.channels[size_t(MasterBus::GameMixMain)][0] + 512);
			}
			if (pitch == 1.0f) {
				bool exact = true;
				for (uint32_t i = 0; i < 16384; ++i) {
					const float want = float(int16_t(std::lrint(16000.0 * std::sin(2.0 * kPi * 1000.0 * double(i) / 48000.0)))) / 32768.0f;
					exact = exact && out[i] == want;
				}
				CHECK(exact);
			} else {

				std::vector<std::complex<double>> x(8192);
				for (size_t i = 0; i < x.size(); ++i) {
					const double a = 2.0 * kPi * double(i) / 8192.0;
					const double win = 0.35875 - 0.48829 * std::cos(a) + 0.14128 * std::cos(2 * a) - 0.01168 * std::cos(3 * a);
					x[i] = out[4096 + i] * win;
				}

				double fund = 0.0, rest = 0.0;
				const double f0 = 1000.0 * pitch;
				for (int k = 1; k < 4096; k += 1) {
					const double hz = k * 48000.0 / 8192.0;
					if (hz > 12000.0) {
						break;
					}
					std::complex<double> acc = 0.0;
					for (size_t i = 0; i < x.size(); i += 1) {
						acc += x[i] * std::polar(1.0, -2.0 * kPi * double(k) * double(i) / 8192.0);
					}
					(std::fabs(hz - f0) < 60.0 ? fund : rest) += std::norm(acc);
				}
				CHECK(10.0 * std::log10(rest / fund) < -60.0);
			}
		}
	}

	TEST_CASE("the M16A3 fire-mode network: EnableStep 0 releases on every Fire, 1 only on the stop (until 3 s after it falls)") {
		Builder b;
		const uint16_t fire = b.input(10, true), stop = b.input(11, true), enable = b.input(12, false), extra = b.input(13, false);
		const uint16_t v118 = b.reg(), v119 = b.reg(), v101 = b.reg(), v120 = b.reg(), v102 = b.reg(), v100 = b.reg();
		uint32_t n = b.node(SoundNodeType::SimpleTransform, uint8_t(SimpleTransformOp::Add));
		b.set(n, cp::StX, Builder::R(extra));
		b.set(n, cp::StY, Builder::R(enable));
		b.set(n, cp::StZ, Builder::R(v118));
		{
			SoundNode svs = b.make(SoundNodeType::SimpleValueSelector, 0, 0);
			for (float v : { 0.0f, 1.9f, 1.9f, 1.9f, 1.9f }) {
				b.p.floats.push_back(v);
			}
			svs.floats_count = 5;
			b.p.nodes.push_back(svs);
			n = uint32_t(b.p.nodes.size() - 1);
			b.set(n, cp::SvsIndex, Builder::R(v118));
			b.set(n, cp::SvsOut, Builder::R(v119));
		}
		{
			const uint32_t o0 = b.child(SoundNodeType::DeMuxOutput), o1 = b.child(SoundNodeType::DeMuxOutput);
			b.cset(o0, cp::DeMuxOutTrigger, Builder::R(v101));
			n = b.node(SoundNodeType::DeMux, 0, 0, { o0, o1 });
			b.set(n, cp::DeMuxTrigger, Builder::R(fire));
			b.set(n, cp::DeMuxValue, Builder::R(v119));
		}
		n = b.node(SoundNodeType::ParameterFilterLinear);
		b.set(n, cp::PflIn, Builder::R(v119));
		b.set(n, cp::PflAttack, Builder::C(10000.0f));
		b.set(n, cp::PflRelease, Builder::C(0.3f));
		b.set(n, cp::PflOut, Builder::R(v120));
		{
			const uint32_t o0 = b.child(SoundNodeType::DeMuxOutput), o1 = b.child(SoundNodeType::DeMuxOutput);
			b.cset(o1, cp::DeMuxOutTrigger, Builder::R(v102));
			n = b.node(SoundNodeType::DeMux, 0, 0, { o0, o1 });
			b.set(n, cp::DeMuxTrigger, Builder::R(stop));
			b.set(n, cp::DeMuxValue, Builder::R(v120));
		}
		{
			const uint32_t e1 = b.child(SoundNodeType::LogicalExpressionEntry), e2 = b.child(SoundNodeType::LogicalExpressionEntry);
			b.cset(e1, cp::LogicEntryTrigger, Builder::R(v101));
			b.cset(e2, cp::LogicEntryTrigger, Builder::R(v102));
			n = b.node(SoundNodeType::LogicalExpression, uint8_t(LogicalOp::Or), 0, { e1, e2 });
			b.set(n, cp::LogicTrigger, Builder::R(v100));
		}
		const std::shared_ptr<const SoundProgram> prog = b.build();
		{
			auto single = instance(prog);
			single->set_parameter(12, 0.0f);
			single->evaluate(0.01);
			single->post_event(10, 0);
			single->evaluate(0.01);
			CHECK(single->value(v100) == 1.0f);
		}
		{
			auto automatic = instance(prog);
			automatic->set_parameter(12, 1.0f);
			automatic->evaluate(0.01);
			automatic->post_event(10, 0);
			automatic->evaluate(0.01);
			CHECK(automatic->value(v100) == 0.0f);
			automatic->post_event(11, 0);
			automatic->evaluate(0.01);
			CHECK(automatic->value(v100) == 1.0f);
		}
		for (double after : { 2.9, 3.1 }) {
			auto inst = instance(prog);
			inst->set_parameter(12, 1.0f);
			inst->evaluate(0.0);
			inst->set_parameter(12, 0.0f);
			inst->evaluate(after);
			inst->post_event(11, 0);
			inst->evaluate(0.0);
			CHECK(inst->value(v100) == (after < 3.0 ? 1.0f : 0.0f));
		}
	}

	TEST_CASE("events pulse for one evaluation and split the block at their frames") {
		const TestWave w = make_wave(2, 4000, -1, -1);
		Builder b;
		const uint16_t trig = b.input(1, true);
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		const uint32_t s = b.sampler(2, 0, SamplerLoop::None);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		auto inst = instance(b.build(), w.bank);
		ba::SamplerTrace trace;
		trace.entries.resize(16);
		inst->set_sampler_trace(&trace);
		Buses buses;
		inst->post_event(1, 37);
		inst->post_event(1, 411);
		buses.block(*inst, 1024);
		CHECK(inst->stats().evaluations == 4);
		CHECK(inst->value(trig) == 1.0f);
		buses.block(*inst, 1536);
		CHECK(inst->value(trig) == 0.0f);
		const std::vector<SamplerTraceEntry> e = entries(trace);
		REQUIRE(e.size() >= 2);
		CHECK(e[0].frame == 1024 + 37);
		CHECK(e[1].frame == 1024 + 411);
		CHECK(e[0].slot == 0);
		CHECK(e[1].slot == 0);
	}

	TEST_CASE("trigger inputs fire on a rising edge: a Condition held true by a drawn number starts its sampler once") {
		const TestWave w = make_wave(1, 4000, -1, -1);
		Builder b;
		const uint16_t trig = b.input(1, true);
		const uint16_t drawn = b.reg(), held = b.reg();
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		uint32_t n = b.node(SoundNodeType::NumberGenerator);
		b.setf(n, cp::NumMin, 0.9f);
		b.setf(n, cp::NumMax, 0.9f);
		b.set(n, cp::NumTrigger, Builder::R(trig));
		b.set(n, cp::NumY, Builder::R(drawn));
		const uint32_t c = b.child(SoundNodeType::ConditionGroup, uint8_t(ConditionOp::GreaterOrEqual));
		b.cset(c, cp::CondX, Builder::R(drawn));
		b.cset(c, cp::CondY, Builder::C(0.6f));
		b.cset(c, cp::CondTrue, Builder::R(held));
		b.node(SoundNodeType::Condition, 0, 0, { c });
		const uint32_t s = b.sampler(2, 0, SamplerLoop::None);
		b.set(s, cp::SmpTrigger, Builder::R(held));
		auto inst = instance(b.build(), w.bank);
		Buses buses;
		inst->post_event(1, 0);
		for (uint64_t f = 0; f < 40 * 512; f += 512) {
			buses.block(*inst, f);
		}
		CHECK(inst->value(held) == 1.0f);
		CHECK(inst->stats().sampler_triggers == 1);
		CHECK(inst->stats().held_triggers == 0);
		CHECK(inst->finished());
	}

	TEST_CASE("Sampler: an LtRelease release without a tail ends with the playing segment; an LtNone or LtForward "
			  "release cuts its voice at once (R5-AU2 A6)") {
		const TestWave w = make_wave(3, 1000, 1, 2);
		for (SamplerLoop loop : { SamplerLoop::Release, SamplerLoop::None, SamplerLoop::Forward }) {
			Builder b;
			const uint16_t trig = b.input(1, true), rel = b.input(3, true);
			b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
			const uint32_t s = b.sampler(1, 0, loop);
			b.set(s, cp::SmpTrigger, Builder::R(trig));
			b.set(s, cp::SmpRelease, Builder::R(rel));
			auto inst = instance(b.build(), w.bank);
			ba::SamplerTrace trace;
			trace.entries.resize(32);
			inst->set_sampler_trace(&trace);
			Buses buses;
			inst->post_event(1, 0);
			buses.block(*inst, 0);
			buses.block(*inst, 512);
			inst->post_event(3, 100);
			for (uint64_t f = 1024; f < 8192; f += 512) {
				buses.block(*inst, f);
			}
			const std::vector<SamplerTraceEntry> e = entries(trace);
			REQUIRE(e.size() == 3);
			CHECK(e[0].kind == SamplerTraceKind::Trigger);
			CHECK(e[1].segment == 1);
			CHECK(e[1].frame == 1000);
			CHECK(e[2].kind == SamplerTraceKind::End);
			if (loop == SamplerLoop::Release) {
				CHECK(e[2].frame == 2000);
			} else {
				CHECK(e[2].frame > 1124);
				CHECK(e[2].frame <= 1124 + ba::release_cut_frames(ba::AudioTuning{}, ba::kMixRate));
			}
			CHECK(inst->finished());
		}
	}

	TEST_CASE("Sampler: a segment that nothing follows fades into its last sample, one that runs on into the next "
			  "segment does not") {
		constexpr uint32_t kFrames = 1012;
		const auto sine = [](uint32_t i) {
			return double(std::lrint(16000.0 * std::sin(2.0 * kPi * 1000.0 * double(i) / 48000.0))) / 32768.0;
		};
		for (const uint32_t segments : { 1u, 2u }) {
			CAPTURE(segments);
			const TestWave w = make_wave(segments, kFrames, -1, -1, 48000, true);
			Builder b;
			const uint16_t trig = b.input(1, true);
			b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
			const uint32_t s = b.sampler(1, 0, SamplerLoop::None);
			b.set(s, cp::SmpTrigger, Builder::R(trig));
			auto inst = instance(b.build(), w.bank);
			Buses buses;
			std::vector<float> out;
			inst->post_event(1, 0);
			for (uint64_t f = 0; f < 4096; f += 512) {
				buses.block(*inst, f);
				for (uint32_t i = 0; i < 512; ++i) {
					out.push_back(buses.left(i));
				}
			}
			const double gain = double(out[5]) / sine(5);
			REQUIRE(std::fabs(gain) > 0.1);
			const uint32_t last = segments * kFrames - 1;
			float end_step = 0.0f, after = 0.0f;
			for (uint32_t i = last; i < out.size(); ++i) {
				end_step = std::max(end_step, std::fabs(i == last ? out[i] : out[i] - out[i - 1]));
				after = i > last ? std::max(after, std::fabs(out[i])) : after;
			}
			const double data_end = std::fabs(gain * sine(kFrames - 1));
			MESSAGE(segments, " segment(s): the data's last sample ", data_end, ", the played step into silence ",
					end_step, ", 2 ms before the end ", out[last - 96]);
			CHECK(data_end > 0.15);
			CHECK(end_step < ba::kAudibleStep);
			CHECK(after == 0.0f);
			CHECK(std::fabs(out[last - 200] - gain * sine(kFrames - 201)) < 1e-6);
			if (segments == 2) {
				CHECK(std::fabs(out[kFrames - 1] - gain * sine(kFrames - 1)) < 1e-6);
			}
			CHECK(inst->finished());
		}
	}

	TEST_CASE("DivisibleLoopPlayer: pieces in order on alternating slots, crossfades, FreezeSegment, Stop") {
		constexpr uint32_t kPieces = 4, kFrames = 4800, kCrossfade = 960;
		const TestWave w = make_pieces(kPieces, kFrames, "SwvsSequential");
		struct Run {
			std::vector<SamplerTraceEntry> starts;
			std::vector<float> left;
			bool finished = false;
		};
		const auto run = [&](float p_freeze, float p_amplitude, uint64_t p_stop_at, uint8_t p_flags) {
			Builder b;
			const uint16_t start = b.input(1, true), stop = b.input(2, true), amp = b.input(3, false, p_amplitude);
			b.p.waves.push_back(SoundWaveRef{ w.partition, "test_pieces" });
			const uint32_t n = b.loop_player(2, 0, float(kCrossfade) / 48000.0f, p_flags);
			b.set(n, cp::DlpStart, Builder::R(start));
			b.set(n, cp::DlpStop, Builder::R(stop));
			b.set(n, cp::DlpAmplitude, Builder::R(amp));
			b.set(n, cp::DlpFreezeSegment, Builder::C(p_freeze));
			auto inst = instance(b.build(), w.bank, 7);
			ba::SamplerTrace trace;
			trace.entries.resize(256);
			inst->set_sampler_trace(&trace);
			Buses buses;
			Run r;
			inst->post_event(1, 0);
			for (uint64_t f = 0; f < 24000; f += 512) {
				if (f == p_stop_at) {
					inst->post_event(2, 0);
				}
				buses.block(*inst, f);
				for (uint32_t i = 0; i < 512; ++i) {
					r.left.push_back(buses.left(i));
				}
			}
			for (const SamplerTraceEntry &e : entries(trace)) {
				if (e.kind != SamplerTraceKind::End) {
					r.starts.push_back(e);
				}
			}
			r.finished = inst->finished();
			return r;
		};
		const float unit = 1000.0f / 32768.0f;

		const Run seq = run(0.0f, 1.0f, UINT64_MAX, 0);
		REQUIRE(seq.starts.size() >= 6);
		CHECK(seq.starts[0].kind == SamplerTraceKind::Trigger);
		CHECK(seq.starts[0].frame == 0);
		for (size_t i = 0; i < seq.starts.size(); ++i) {
			CAPTURE(i);
			CHECK(seq.starts[i].variation == i % kPieces);
			CHECK(seq.starts[i].slot == i % 2);
			if (i > 0) {
				CHECK(seq.starts[i].kind == SamplerTraceKind::Advance);
				const uint64_t gap = seq.starts[i].frame - seq.starts[i - 1].frame;
				CHECK(gap <= kFrames - kCrossfade);
				CHECK(gap + 512 >= kFrames - kCrossfade);
			}
		}
		CHECK(seq.left[2000] == doctest::Approx(1.0f * unit).epsilon(1e-4));
		CHECK(seq.left[seq.starts[1].frame + kCrossfade + 100] == doctest::Approx(2.0f * unit).epsilon(1e-4));
		CHECK(seq.left[seq.starts[2].frame + kCrossfade + 100] == doctest::Approx(3.0f * unit).epsilon(1e-4));
		CHECK(seq.left[seq.starts[1].frame + kCrossfade / 2] > 1.0f * unit);
		CHECK(seq.left[seq.starts[1].frame + kCrossfade / 2] < 2.0f * unit);
		float step = 0.0f;
		for (size_t i = 513; i < seq.left.size(); ++i) {
			step = std::max(step, std::fabs(seq.left[i] - seq.left[i - 1]));
		}
		CHECK(step < 0.05f * unit);
		CHECK_FALSE(seq.finished);

		const Run frozen = run(1.0f, 1.0f, UINT64_MAX, 0);
		REQUIRE(frozen.starts.size() >= 4);
		for (size_t i = 0; i < frozen.starts.size(); ++i) {
			CHECK(frozen.starts[i].variation == 0);
			CHECK(frozen.starts[i].slot == i % 2);
		}
		CHECK(frozen.left[frozen.starts[2].frame + kCrossfade / 2] == doctest::Approx(1.0f * unit).epsilon(1e-3));

		const Run half = run(0.0f, 0.5f, UINT64_MAX, 0);
		CHECK(half.left[2000] == doctest::Approx(0.5f * unit).epsilon(1e-4));

		const Run stopped = run(0.0f, 1.0f, 6144, 0);
		for (const SamplerTraceEntry &e : stopped.starts) {
			CHECK(e.frame < 6144);
		}
		CHECK(stopped.left[6144 + kCrossfade + 512] == 0.0f);
		CHECK(stopped.left.back() == 0.0f);
		float stop_step = 0.0f;
		for (size_t i = 6144; i < 6144 + kCrossfade + 512; ++i) {
			stop_step = std::max(stop_step, std::fabs(stopped.left[i] - stopped.left[i - 1]));
		}
		CHECK(stop_step < 0.05f * unit);
		CHECK(stopped.finished);

		const Run randomised = run(0.0f, 1.0f, UINT64_MAX, kFlagStartAtRandomPosition);
		REQUIRE(randomised.starts.size() >= 3);
		const uint32_t first = randomised.starts[0].variation;
		CHECK(first < kPieces);
		CHECK(randomised.starts[1].variation == (first + 1) % kPieces);
		CHECK(randomised.starts[2].variation == (first + 2) % kPieces);
		CHECK(randomised.starts[1].frame + 512 >= kCrossfade);
		CHECK(randomised.starts[1].frame <= kFrames - kCrossfade);
	}

	TEST_CASE("node order: register dependencies, stable ties, a cycle is one feedback edge, hostile input") {
		using Regs = std::vector<std::vector<uint16_t>>;
		const auto order = [](const Regs &p_reads, const Regs &p_writes, uint32_t p_regs, size_t &r_feedback, size_t p_budget = 1000) {
			bf3::core::gameplay::WorkBudget budget(p_budget);
			return order_by_register_dependencies(p_reads, p_writes, p_regs, budget, r_feedback);
		};
		size_t fb = 0;

		Result<std::vector<uint32_t>> r = order({ { 2 }, { 3 }, {} }, { { 1 }, { 2 }, { 3 } }, 4, fb);
		REQUIRE(r.ok());
		CHECK(*r == std::vector<uint32_t>{ 2, 1, 0 });
		CHECK(fb == 0);

		fb = 0;
		r = order({ { 1 }, {}, { 5 } }, { { 1 }, { 4 }, { 5 } }, 6, fb);
		REQUIRE(r.ok());
		CHECK(*r == std::vector<uint32_t>{ 0, 1, 2 });
		CHECK(fb == 0);

		fb = 0;
		r = order({ { 1 }, { 2 }, { 1, 2 } }, { { 2 }, { 1 }, {} }, 3, fb);
		REQUIRE(r.ok());
		CHECK(*r == std::vector<uint32_t>{ 0, 1, 2 });
		CHECK(fb == 1);

		fb = 0;
		r = order({ { 3 }, { 1 }, { 2 } }, { { 1 }, { 2 }, { 3 } }, 4, fb);
		REQUIRE(r.ok());
		CHECK(*r == std::vector<uint32_t>{ 0, 1, 2 });
		CHECK(fb == 1);

		fb = 0;
		CHECK_FALSE(order({ { 9 } }, { {} }, 4, fb).ok());
		CHECK_FALSE(order({ {} }, { { 9 } }, 4, fb).ok());
		CHECK_FALSE(order({ {}, {} }, { {} }, 4, fb).ok());
		Regs reads(200, std::vector<uint16_t>{ 1 }), writes(200, std::vector<uint16_t>{ 1 });
		CHECK_FALSE(order(reads, writes, 2, fb, 1000).ok());
	}
	TEST_CASE("program blob: round trip, corrupted bytes, connection misreads") {
		const TestWave w = make_wave(5, 1000, 1, 3);
		Builder b;
		const uint16_t trig = b.input(1, true);
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		const uint32_t s = b.sampler(2, 0, SamplerLoop::Release, kFlagShuffleSegments);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		const uint32_t sc = b.node(SoundNodeType::ScaleClamp);
		b.set(sc, cp::ScIn, Builder::R(trig));
		b.set(sc, cp::ScOut, Builder::R(b.reg()));
		const std::shared_ptr<const SoundProgram> prog = b.build();
		const std::vector<uint8_t> blob = encode_sound_program(*prog);
		Result<SoundProgram> back = decode_sound_program(blob);
		REQUIRE(back.ok());
		CHECK(encode_sound_program(*back) == blob);

		std::mt19937 rng(9);
		size_t refused = 0, accepted = 0;
		for (size_t i = 0; i < blob.size(); ++i) {
			std::vector<uint8_t> bad = blob;
			bad[i] ^= uint8_t(1u << (rng() % 8));
			Result<SoundProgram> d = decode_sound_program(bad);
			if (!d.ok()) {
				++refused;
				continue;
			}
			++accepted;
			REQUIRE(validate_sound_program(*d).ok());
			Result<std::unique_ptr<ba::PatchInstance>> inst =
					ba::PatchInstance::create(std::make_shared<SoundProgram>(std::move(*d)), w.bank, ba::AudioTuning{}, 1, 48000);
			if (inst.ok()) {
				Buses buses;
				(*inst)->post_event(1, 0);
				buses.block(**inst, 0);
				buses.block(**inst, 512);
			}
		}
		CHECK(refused > 0);
		MESSAGE("blob " << blob.size() << " bytes: " << refused << " corruptions refused, " << accepted << " decoded to valid programs");
		for (size_t cut = 0; cut < blob.size(); cut += 7) {
			CHECK_FALSE(decode_sound_program(std::span<const uint8_t>(blob.data(), cut)).ok());
		}
		std::vector<uint8_t> trailing = blob;
		trailing.push_back(0);
		CHECK_FALSE(decode_sound_program(trailing).ok());

		SoundProgram p = *prog;
		const auto sen0 = [&](size_t k) -> SoundVoicePlugin & {
			size_t seen = 0;
			for (SoundVoicePlugin &pl : p.plugins) {
				if (pl.connection != kNoRegister && seen++ == k) {
					return pl;
				}
			}
			return p.plugins.front();
		};
		sen0(1).connection = uint16_t(p.connections.size());
		CHECK_FALSE(validate_sound_program(p).ok());
		p = *prog;
		sen0(1).connection = sen0(0).connection;
		CHECK_FALSE(validate_sound_program(p).ok());
		p = *prog;
		p.connections.push_back(SoundConnection{ true, 0, MasterBus::GameMixMain });
		CHECK_FALSE(validate_sound_program(p).ok());
		p = *prog;
		p.ports[0].reg = uint16_t(p.registers);
		CHECK_FALSE(validate_sound_program(p).ok());
		CHECK_FALSE(ba::PatchInstance::create(std::make_shared<SoundProgram>(p), w.bank, ba::AudioTuning{}, 1, 48000).ok());
	}
}

TEST_SUITE("audio-dsp") {

	double magnitude_db(const ba::BiquadCoefficients &c, double p_hz, double p_rate) {
		const double w = 2.0 * kPi * p_hz / p_rate;
		const std::complex<double> z1 = std::polar(1.0, -w), z2 = std::polar(1.0, -2.0 * w);
		const std::complex<double> h = (double(c.b0) + double(c.b1) * z1 + double(c.b2) * z2) / (1.0 + double(c.a1) * z1 + double(c.a2) * z2);
		return 20.0 * std::log10(std::abs(h));
	}
	double measured_db(ba::BiquadShape p_shape, double p_fc, double p_hz, double p_q, double p_gain) {
		const double rate = 48000.0;
		const ba::BiquadCoefficients c = ba::BiquadCoefficients::design(p_shape, float(rate), float(p_fc), float(p_q), float(p_gain));
		ba::Biquad bq;
		bq.c = c;
		std::vector<float> x(48000);
		for (size_t i = 0; i < x.size(); ++i) {
			x[i] = float(0.5 * std::sin(2.0 * kPi * p_hz * double(i) / rate));
		}
		bq.process(x.data(), uint32_t(x.size()), c);
		double peak = 0.0;
		for (size_t i = 24000; i < x.size(); ++i) {
			peak = std::max(peak, double(std::fabs(x[i])));
		}
		return 20.0 * std::log10(peak / 0.5);
	}

	TEST_CASE("biquad magnitudes at fc, fc/2 and 2 fc within 0.1 dB of the analytic response") {
		for (ba::BiquadShape shape : { ba::BiquadShape::LowPass, ba::BiquadShape::HighPass, ba::BiquadShape::BandPass, ba::BiquadShape::Peaking }) {
			const double fc = 1000.0, q = 0.70710678, gain = 6.0;
			const ba::BiquadCoefficients c = ba::BiquadCoefficients::design(shape, 48000.0f, float(fc), float(q), float(gain));
			for (double hz : { fc, fc / 2, fc * 2 }) {
				CHECK(std::fabs(measured_db(shape, fc, hz, q, gain) - magnitude_db(c, hz, 48000.0)) < 0.1);
			}
		}

		CHECK(magnitude_db(ba::BiquadCoefficients::design(ba::BiquadShape::LowPass, 48000, 1000, 0.70710678f, 0), 1000, 48000) == doctest::Approx(-3.0103).epsilon(0.003));
		CHECK(magnitude_db(ba::BiquadCoefficients::design(ba::BiquadShape::HighPass, 48000, 1000, 0.70710678f, 0), 1000, 48000) == doctest::Approx(-3.0103).epsilon(0.003));
		CHECK(magnitude_db(ba::BiquadCoefficients::design(ba::BiquadShape::Peaking, 48000, 1000, 1.0f, 6), 1000, 48000) == doctest::Approx(6.0).epsilon(0.003));
		CHECK(std::fabs(magnitude_db(ba::BiquadCoefficients::design(ba::BiquadShape::BandPass, 48000, 1000, 2.0f, 0), 1000, 48000)) < 0.01);
	}
	TEST_CASE("a 0 Hz high-pass is the bit-exact identity; coefficient ramps are continuous") {
		std::mt19937 rng(1);
		std::uniform_real_distribution<float> u(-1.0f, 1.0f);
		std::vector<float> x(4096), y;
		for (float &v : x) {
			v = u(rng);
		}
		y = x;
		ba::Biquad bq;
		const ba::BiquadCoefficients zero = ba::BiquadCoefficients::design(ba::BiquadShape::HighPass, 48000, 0, 0.707f, 0);
		bq.c = zero;
		for (size_t i = 0; i < y.size(); i += 512) {
			bq.process(y.data() + i, 512, zero);
		}
		CHECK(std::memcmp(x.data(), y.data(), x.size() * sizeof(float)) == 0);

		std::vector<float> s(512 * 94);
		for (size_t i = 0; i < s.size(); ++i) {
			s[i] = float(std::sin(2.0 * kPi * 3000.0 * double(i) / 48000.0));
		}
		ba::Biquad r;
		r.c = ba::BiquadCoefficients::design(ba::BiquadShape::HighPass, 48000, 100, 0.707f, 0);
		for (size_t i = 0; i < s.size(); i += 512) {
			const float f = 100.0f + 1900.0f * float(i) / float(s.size());
			r.process(s.data() + i, 512, ba::BiquadCoefficients::design(ba::BiquadShape::HighPass, 48000, f, 0.707f, 0));
		}
		float worst = 0.0f;
		for (size_t i = 1; i < s.size(); ++i) {
			worst = std::max(worst, std::fabs(s[i] - s[i - 1]));
		}
		CHECK(worst < 0.45f);
	}

	TEST_CASE("a high-pass whose cutoff moves near 10 Hz block after block stays stable, single and paired") {
		const std::pair<float, float> cutoffs[] = { { 10.174751f, 7.6397793f }, { 10.484704f, 9.2802942f },
			{ 10.5f, 10.0f } };
		for (const auto &[fa, fb] : cutoffs) {
			const ba::BiquadCoefficients a =
					ba::BiquadCoefficients::design(ba::BiquadShape::HighPass, 48000, fa, 0.70710678f, 0);
			const ba::BiquadCoefficients b =
					ba::BiquadCoefficients::design(ba::BiquadShape::HighPass, 48000, fb, 0.70710678f, 0);
			ba::Biquad single;
			ba::Biquad pair[2];
			single.c = pair[0].c = pair[1].c = a;
			float peak_single = 0.0f, peak_pair = 0.0f;
			std::vector<float> x(512), l(512), r(512);
			for (int k = 0; k < 60; ++k) {
				for (uint32_t i = 0; i < 512; ++i) {
					x[i] = (i / 64) % 2 == 0 ? 0.5f : -0.5f;
				}
				l = x;
				r = x;
				const ba::BiquadCoefficients &target = k % 2 == 0 ? b : a;
				single.process(x.data(), 512, target);
				ba::process_biquad_pair(pair, l.data(), r.data(), 512, target);
				for (uint32_t i = 0; i < 512; ++i) {
					peak_single = std::max(peak_single, std::fabs(x[i]));
					peak_pair = std::max(peak_pair, std::max(std::fabs(l[i]), std::fabs(r[i])));
				}
			}
			MESSAGE("high-pass " << fa << " / " << fb << " Hz: peak " << peak_single << " single, " << peak_pair
								 << " paired");
			CHECK(peak_single < 1.0f);
			CHECK(peak_pair < 1.0f);
		}
	}
	TEST_CASE("one-pole cutoff, gain ramp, pan law") {
		ba::OnePoleLowPass lp;
		lp.set_cutoff(48000, 1000);
		std::vector<float> x(48000);
		for (size_t i = 0; i < x.size(); ++i) {
			x[i] = float(std::sin(2.0 * kPi * 1000.0 * double(i) / 48000.0));
		}
		lp.process(x.data(), uint32_t(x.size()));
		float peak = 0.0f;
		for (size_t i = 24000; i < x.size(); ++i) {
			peak = std::max(peak, std::fabs(x[i]));
		}
		CHECK(20.0 * std::log10(peak) == doctest::Approx(-3.0).epsilon(0.1));
		std::vector<float> g(4, 1.0f);
		ba::apply_gain_ramp(g.data(), 4, 0.0f, 1.0f);
		CHECK(g[0] == doctest::Approx(0.25));
		CHECK(g[3] == doctest::Approx(1.0));
		CHECK(ba::db_to_gain(-6.0206f) == doctest::Approx(0.5).epsilon(1e-4));
		CHECK(ba::gain_to_db(0.0f) == -144.0f);
	}
	TEST_CASE("pan: the R3-D5 inputs and the Pan2D1 stereo gains of a mono source") {
		const auto pan_at = [](float p_distance, float p_azimuth_deg) {
			return ba::pan2d_stereo(ba::positional_pan_input(p_distance, p_azimuth_deg * float(kPi) / 180.0f));
		};
		struct Vector {
			float distance, azimuth_deg, left, right;
		};
		for (const Vector &v : { Vector{ 10.0f, 0.0f, 0.7071f, 0.7071f }, Vector{ 10.0f, 30.0f, 0.0f, 1.0f },
					 Vector{ 10.0f, -30.0f, 1.0f, 0.0f }, Vector{ 10.0f, 90.0f, 0.2694f, 0.9630f },
					 Vector{ 10.0f, -90.0f, 0.9630f, 0.2694f }, Vector{ 10.0f, 180.0f, 0.7071f, 0.7071f },
					 Vector{ 10.0f, 135.0f, 0.4948f, 0.8690f }, Vector{ 3.0f, 90.0f, 0.4507f, 0.8927f },
					 Vector{ 3.25f, 90.0f, 0.3367f, 0.9416f }, Vector{ 2.0f, 90.0f, 0.7071f, 0.7071f } }) {
			const ba::StereoGains g = pan_at(v.distance, v.azimuth_deg);
			INFO("d " << v.distance << " m, A " << v.azimuth_deg << " deg: " << g.left << " / " << g.right);
			CHECK(g.left == doctest::Approx(v.left).epsilon(2e-4));
			CHECK(g.right == doctest::Approx(v.right).epsilon(2e-4));
		}
		const ba::PanInput near = ba::positional_pan_input(0.57f, float(kPi) / 2.0f);
		CHECK(near.angle_deg == 0.0f);
		CHECK(near.distance == 0.0f);
		const ba::PanInput flat = ba::flat_pan_input(0.0f);
		CHECK(flat.angle_deg == 0.0f);
		CHECK(flat.distance == doctest::Approx(100.0f));
		const ba::StereoGains flat_gains = ba::pan2d_stereo(flat);
		CHECK(flat_gains.left == doctest::Approx(0.70710678f));
		CHECK(flat_gains.right == doctest::Approx(0.70710678f));
		CHECK(ba::flat_pan_input(90.0f).distance == doctest::Approx(0.0f).epsilon(1e-5));
	}
	TEST_CASE("onsets: a 75 ms click train over a noise bed 20 dB down gives exactly the clicks, each within 2 frames") {
		std::mt19937 rng(4);
		std::normal_distribution<float> noise(0.0f, 0.05f);
		std::vector<float> x(48000 * 2);
		for (float &v : x) {
			v = noise(rng);
		}
		std::vector<uint64_t> clicks;
		for (uint64_t c = 4800; c + 2000 < x.size(); c += 3600) {
			clicks.push_back(c);
			for (int i = 0; i < 400; ++i) {
				x[c + i] += float(0.5 * std::exp(-double(i) / 80.0) * (i % 2 ? -1 : 1));
			}
		}
		const std::vector<uint64_t> on = ba::detect_onsets(x, 1, 48000, ba::OnsetOptions{});
		REQUIRE(on.size() == clicks.size());
		for (size_t i = 0; i < on.size(); ++i) {
			CHECK(std::llabs(int64_t(on[i]) - int64_t(clicks[i])) <= 2);
		}
		const ba::OnsetSpacing sp = ba::onset_spacing(on, ba::BurstWindow{ 0, x.size() }, 3600.0);
		CHECK(sp.count == clicks.size());
		CHECK(sp.max_deviation_frames <= 4.0);
	}
	TEST_CASE("integrated loudness (BS.1770): a -20 dBFS 997 Hz sine reads -23.0 LUFS on one channel, -20.0 on two") {
		const auto sine = [](float p_amp, bool p_left, bool p_right, double p_seconds) {
			std::vector<float> x(size_t(p_seconds * 48000.0) * 2);
			for (size_t i = 0; i < x.size() / 2; ++i) {
				const float v = p_amp * float(std::sin(2.0 * 3.14159265358979323846 * 997.0 * double(i) / 48000.0));
				x[i * 2] = p_left ? v : 0.0f;
				x[i * 2 + 1] = p_right ? v : 0.0f;
			}
			return x;
		};
		CHECK(ba::integrated_loudness_lufs(sine(0.1f, true, false, 5.0)) == doctest::Approx(-23.01).epsilon(0.004));
		CHECK(ba::integrated_loudness_lufs(sine(0.1f, true, true, 5.0)) == doctest::Approx(-20.0).epsilon(0.005));
		std::vector<float> gated = sine(0.1f, true, false, 5.0);
		const std::vector<float> quiet = sine(0.001f, true, false, 5.0);
		gated.insert(gated.end(), quiet.begin(), quiet.end());
		const double with_quiet = ba::integrated_loudness_lufs(gated);
		CHECK(with_quiet > -23.3);
		CHECK(with_quiet < -23.0);
		CHECK(ba::integrated_loudness_lufs(std::vector<float>(48000 * 2, 0.0f)) == ba::kNoLoudness);
		CHECK(ba::integrated_loudness_lufs(std::vector<float>(100, 0.5f)) == ba::kNoLoudness);
	}

	TEST_CASE("band energy of sines and the high-pass prediction on white noise") {
		std::vector<float> lo(48000), hi(48000);
		for (size_t i = 0; i < lo.size(); ++i) {
			lo[i] = float(std::sin(2.0 * kPi * 60.0 * double(i) / 48000.0));
			hi[i] = float(std::sin(2.0 * kPi * 1000.0 * double(i) / 48000.0));
		}
		const float in_band = ba::band_energy_db(lo, 1, 48000, 0, lo.size(), 20, 100);
		const float out_band = ba::band_energy_db(hi, 1, 48000, 0, hi.size(), 20, 100);
		CHECK(in_band - out_band > 60.0f);
		CHECK(ba::rms_db(lo, 1, 0, lo.size()) == doctest::Approx(-3.0103).epsilon(0.01));
		CHECK(ba::peak_db(lo, 1, 0, lo.size()) == doctest::Approx(0.0).epsilon(0.01));
		std::mt19937 rng(8);
		std::normal_distribution<float> n(0.0f, 0.1f);
		std::vector<float> white(48000 * 4);
		for (float &v : white) {
			v = n(rng);
		}
		std::vector<float> filtered = white;
		ba::Biquad bq;
		const ba::BiquadCoefficients c = ba::BiquadCoefficients::design(ba::BiquadShape::HighPass, 48000, 225.3f, 0.70710678f, 0);
		bq.c = c;
		bq.process(filtered.data(), uint32_t(filtered.size()), c);
		const float measured = ba::band_energy_db(filtered, 1, 48000, 8192, white.size() - 8192, 20, 100);
		const float predicted = ba::predicted_highpass_band_db(white, 1, 48000, 8192, white.size() - 8192, 20, 100, 225.3f, 0.70710678f);
		CHECK(std::fabs(measured - predicted) < 0.5f);
	}
}

TEST_SUITE("audio-mixer") {
	struct CountingTap final : ba::MixTap {
		uint64_t frames = 0, next = 0;
		bool contiguous = true;
		void on_block(const float *, uint32_t p_frames, uint64_t p_first) override {
			contiguous = contiguous && p_first == next;
			next = p_first + p_frames;
			frames += p_frames;
		}
	};

	std::shared_ptr<const SoundProgram> one_shot_program(const TestWave &w, uint32_t p_slots = 2) {
		Builder b;
		const uint16_t trig = b.input(1, true);
		b.input(2, true);
		b.p.start_event = 1;
		b.p.stop_event = 2;
		b.p.waves.push_back(SoundWaveRef{ w.partition, "test_wave" });
		const uint32_t s = b.sampler(p_slots, 0, SamplerLoop::None);
		b.set(s, cp::SmpTrigger, Builder::R(trig));
		return b.build();
	}

	TEST_CASE("silence when idle; the tap sees every frame once; earliest_frame") {
		ba::MixerConfig cfg;
		ba::MixerCore mixer(cfg);
		CountingTap tap;
		mixer.set_tap(&tap);
		std::vector<float> buf(2 * 1000, 1.0f);
		CHECK(mixer.mix(buf.data(), 1000) == 1000);
		CHECK(std::all_of(buf.begin(), buf.end(), [](float v) { return v == 0.0f; }));
		CHECK(mixer.clock() == 1024);
		CHECK(mixer.earliest_frame() == 1024 + 2 * 512);
		CHECK(tap.contiguous);
		CHECK(tap.frames == 1024);
		CHECK(mixer.stats().short_blocks.load() == 0);
	}
	TEST_CASE("frame placement, late commands, ring overflow, ownership, return and reclaim, bank epoch") {
		const TestWave w = make_wave(1, 2000, -1, -1);
		const std::shared_ptr<const SoundProgram> prog = one_shot_program(w);
		ba::MixerConfig cfg;
		cfg.command_capacity = 4;
		ba::MixerCore mixer(cfg);
		std::vector<float> buf(2 * 512);
		mixer.mix(buf.data(), 512);
		auto inst = instance(prog, w.bank);
		ba::SamplerTrace trace;
		trace.entries.resize(16);
		inst->set_sampler_trace(&trace);
		ba::MixerCommand start;
		start.type = ba::MixerCommandType::Start;
		start.handle = mixer.next_handle();
		start.instance = inst.get();
		start.at_frame = 1100;
		ba::MixerCommand ev;
		ev.type = ba::MixerCommandType::PostEvent;
		ev.handle = start.handle;
		ev.name_hash = 1;
		ev.at_frame = 1300;
		REQUIRE(mixer.push(start));
		(void)inst.release();
		REQUIRE(mixer.push(ev));
		ba::MixerCommand bank;
		bank.type = ba::MixerCommandType::SetBank;
		bank.epoch = 7;
		REQUIRE(mixer.push(bank));
		ba::MixerCommand late = ev;
		late.at_frame = 100;
		REQUIRE(mixer.push(late));

		auto spare = instance(prog, w.bank);
		ba::MixerCommand refused = start;
		refused.instance = spare.get();
		CHECK_FALSE(mixer.push(refused));
		CHECK(mixer.stats().ring_overflows.load() == 1);
		spare.reset();

		mixer.mix(buf.data(), 512);
		CHECK(mixer.stats().late_commands.load() == 1);
		mixer.mix(buf.data(), 512);
		CHECK(mixer.stats().acked_epoch.load() == 7);
		CHECK(mixer.stats().late_commands.load() == 1);
		REQUIRE(trace.count >= 2);
		CHECK(trace.entries[0].frame == 1100);
		CHECK(trace.entries[1].frame == 1300);

		ba::MixerCommand stop;
		stop.type = ba::MixerCommandType::Stop;
		stop.handle = start.handle;
		stop.at_frame = 2000;
		REQUIRE(mixer.push(stop));
		for (int i = 0; i < 16; ++i) {
			mixer.mix(buf.data(), 512);
			mixer.reclaim();
		}
		CHECK(mixer.stats().active_instances.load() == 0);
		std::array<ba::MixerFeedback, 8> fb{};
		const size_t n = mixer.poll_feedback(fb);
		REQUIRE(n >= 1);
		CHECK(fb[n - 1].finished);
		CHECK(fb[n - 1].handle == start.handle);
	}
	TEST_CASE("a command stamped 0 for a handle whose Start is stamped later waits for the Start") {
		const TestWave w = make_wave(1, 2000, -1, -1);
		const std::shared_ptr<const SoundProgram> prog = one_shot_program(w);
		ba::MixerCore mixer(ba::MixerConfig{});
		std::vector<float> buf(2 * 512);
		auto inst = instance(prog, w.bank);
		ba::SamplerTrace trace;
		trace.entries.resize(16);
		inst->set_sampler_trace(&trace);
		ba::MixerCommand start;
		start.type = ba::MixerCommandType::Start;
		start.handle = mixer.next_handle();
		start.instance = inst.get();
		start.at_frame = 1700;
		REQUIRE(mixer.push(start));
		(void)inst.release();
		ba::MixerCommand param;
		param.type = ba::MixerCommandType::SetParameter;
		param.handle = start.handle;
		param.name_hash = 0x1234;
		param.value = 1.0f;
		REQUIRE(mixer.push(param));
		ba::MixerCommand ev;
		ev.type = ba::MixerCommandType::PostEvent;
		ev.handle = start.handle;
		ev.name_hash = 1;
		REQUIRE(mixer.push(ev));
		for (int i = 0; i < 3; ++i) {
			mixer.mix(buf.data(), 512);
			CHECK(trace.count == 0);
			CHECK(mixer.stats().active_instances.load() == 0);
		}
		mixer.mix(buf.data(), 512);
		REQUIRE(trace.count >= 1);
		CHECK(trace.entries[0].frame == 1700);
		CHECK(mixer.stats().late_commands.load() == 0);
		CHECK(mixer.stats().active_instances.load() == 1);
	}
	TEST_CASE("mix() with odd and varying call sizes gives the samples of 512-frame calls") {
		const TestWave w = make_wave(1, 3000, -1, -1, 48000, true);
		const std::shared_ptr<const SoundProgram> prog = one_shot_program(w);
		std::vector<std::vector<float>> outs;
		for (const std::vector<uint32_t> &sizes : { std::vector<uint32_t>{ 512 }, std::vector<uint32_t>{ 37, 1000, 1, 4096, 480 } }) {
			ba::MixerCore mixer(ba::MixerConfig{});
			auto inst = instance(prog, w.bank);
			ba::MixerCommand start;
			start.type = ba::MixerCommandType::Start;
			start.handle = mixer.next_handle();
			start.instance = inst.get();
			start.at_frame = 600;
			REQUIRE(mixer.push(start));
			(void)inst.release();
			ba::MixerCommand ev;
			ev.type = ba::MixerCommandType::PostEvent;
			ev.handle = start.handle;
			ev.name_hash = 1;
			ev.at_frame = 1777;
			REQUIRE(mixer.push(ev));
			std::vector<float> all, buf(2 * 4096);
			size_t k = 0;
			while (all.size() < 2 * 8192) {
				const uint32_t n = sizes[k++ % sizes.size()];
				mixer.mix(buf.data(), n);
				all.insert(all.end(), buf.begin(), buf.begin() + 2 * n);
			}
			all.resize(2 * 8192);
			outs.push_back(all);
		}
		CHECK(outs[0] == outs[1]);
		CHECK(std::any_of(outs[0].begin(), outs[0].end(), [](float v) { return v != 0.0f; }));
	}
	TEST_CASE("a stereo wave's first channel plays on the left output channel and its second on the right") {
		for (uint32_t sounding = 0; sounding < 2; ++sounding) {
			const TestWave w = make_wave(1, 3000, -1, -1, 48000, true, 2, sounding);
			const std::shared_ptr<const SoundProgram> prog = one_shot_program(w);
			ba::MixerCore mixer(ba::MixerConfig{});
			auto inst = instance(prog, w.bank);
			ba::MixerCommand start;
			start.type = ba::MixerCommandType::Start;
			start.handle = mixer.next_handle();
			start.instance = inst.get();
			start.at_frame = 600;
			REQUIRE(mixer.push(start));
			(void)inst.release();
			ba::MixerCommand ev;
			ev.type = ba::MixerCommandType::PostEvent;
			ev.handle = start.handle;
			ev.name_hash = 1;
			ev.at_frame = 700;
			REQUIRE(mixer.push(ev));
			std::vector<float> buf(2 * 512);
			double energy[2] = { 0.0, 0.0 };
			for (int b = 0; b < 8; ++b) {
				mixer.mix(buf.data(), 512);
				for (size_t i = 0; i < 512; ++i) {
					energy[0] += double(buf[i * 2]) * double(buf[i * 2]);
					energy[1] += double(buf[i * 2 + 1]) * double(buf[i * 2 + 1]);
				}
			}
			CHECK(energy[sounding] > 100.0);
			CHECK(energy[1 - sounding] == 0.0);
		}
	}

	TEST_CASE("a bus gain scales only that bus's share of the output and reads back once applied") {
		const TestWave w = make_wave(1, 3000, -1, -1, 48000, true);
		const std::shared_ptr<const SoundProgram> prog = one_shot_program(w);
		const auto render = [&](MasterBus p_bus, float p_gain, float &r_seen) {
			ba::MixerCore mixer(ba::MixerConfig{});
			CHECK(mixer.bus_gain(p_bus) == 1.0f);
			ba::MixerCommand gain;
			gain.type = ba::MixerCommandType::SetBusGain;
			gain.name_hash = uint32_t(p_bus);
			gain.value = p_gain;
			REQUIRE(mixer.push(gain));
			ba::MixerCommand bad = gain;
			bad.name_hash = uint32_t(MasterBus::Unknown);
			REQUIRE(mixer.push(bad));
			auto inst = instance(prog, w.bank);
			ba::MixerCommand start;
			start.type = ba::MixerCommandType::Start;
			start.handle = mixer.next_handle();
			start.instance = inst.get();
			start.at_frame = 600;
			REQUIRE(mixer.push(start));
			(void)inst.release();
			ba::MixerCommand ev;
			ev.type = ba::MixerCommandType::PostEvent;
			ev.handle = start.handle;
			ev.name_hash = 1;
			ev.at_frame = 700;
			REQUIRE(mixer.push(ev));
			std::vector<float> all, buf(2 * 512);
			while (all.size() < 2 * 4096) {
				mixer.mix(buf.data(), 512);
				all.insert(all.end(), buf.begin(), buf.end());
			}
			r_seen = mixer.bus_gain(p_bus);
			return all;
		};
		float seen = 0.0f;
		const std::vector<float> full = render(MasterBus::GameMixMain, 1.0f, seen);
		const std::vector<float> half = render(MasterBus::GameMixMain, 0.5f, seen);
		CHECK(seen == 0.5f);
		const std::vector<float> muted = render(MasterBus::GameMixMain, 0.0f, seen);
		const std::vector<float> other = render(MasterBus::Music, 0.0f, seen);
		CHECK(seen == 0.0f);
		REQUIRE(full.size() == half.size());
		float peak = 0.0f;
		for (size_t i = 0; i < full.size(); ++i) {
			peak = std::max(peak, std::fabs(full[i]));
			CHECK(half[i] == doctest::Approx(full[i] * 0.5f).epsilon(1e-6));
		}
		CHECK(peak > 0.1f);
		CHECK(std::all_of(muted.begin(), muted.end(), [](float v) { return v == 0.0f; }));
		CHECK(other == full);
	}

	TEST_CASE("a mixer value reads back once a block applies it, and a later one replaces it") {
		ba::MixerCore mixer(ba::MixerConfig{});
		std::vector<float> buf(2 * 512);
		const auto set = [&](uint32_t p_hash, float p_value) {
			ba::MixerCommand c;
			c.type = ba::MixerCommandType::SetMixerValue;
			c.name_hash = p_hash;
			c.value = p_value;
			REQUIRE(mixer.push(c));
		};
		CHECK_FALSE(mixer.mixer_value(ba::kHashAreaType).has_value());
		set(ba::kHashAreaType, 2.0f);
		CHECK_FALSE(mixer.mixer_value(ba::kHashAreaType).has_value());
		mixer.mix(buf.data(), 512);
		CHECK(mixer.mixer_value(ba::kHashAreaType) == std::optional<float>(2.0f));
		set(7u, 0.5f);
		set(ba::kHashAreaType, 6.0f);
		mixer.mix(buf.data(), 512);
		CHECK(mixer.mixer_value(ba::kHashAreaType) == std::optional<float>(6.0f));
		CHECK(mixer.mixer_value(7u) == std::optional<float>(0.5f));
		CHECK_FALSE(mixer.mixer_value(8u).has_value());
		for (uint32_t h = 100; h < 100 + ba::kMixerValueSlots; ++h) {
			set(h, 1.0f);
		}
		mixer.mix(buf.data(), 512);
		CHECK(mixer.mixer_value(100u + uint32_t(ba::kMixerValueSlots) - 3u) == std::optional<float>(1.0f));
		CHECK_FALSE(mixer.mixer_value(100u + uint32_t(ba::kMixerValueSlots) - 2u).has_value());
		set(ba::kHashAreaType, 0.0f);
		mixer.mix(buf.data(), 512);
		CHECK(mixer.mixer_value(ba::kHashAreaType) == std::optional<float>(0.0f));
	}

	TEST_CASE("a master mix replaces the bus sum, and SetMasterPreset picks its preset at a block edge") {
		auto data = std::make_shared<MasterMixData>();
		data->presets = { "loud", "quiet" };
		for (uint32_t stereo = 0; stereo < 2; ++stereo) {
			for (const float gain : { 0.5f, 0.25f }) {
				MasterMixPlan plan;
				plan.speakers = 2;
				plan.voices.resize(2);
				plan.voices[0].stage = -2;
				plan.voices[0].bus = MasterBus::GameMixMain;
				plan.voices[0].channels = 2;
				MasterStep pass;
				MasterStep g;
				g.kind = MasterStepKind::Gain;
				g.values[0] = gain;
				MasterStep send;
				send.kind = MasterStepKind::Send;
				send.values[0] = 1.0f;
				send.to_voice = 1;
				send.map.fill(-1);
				send.map[size_t(SpeakerRole::L)] = int8_t(SpeakerRole::L);
				send.map[size_t(SpeakerRole::R)] = int8_t(SpeakerRole::R);
				plan.voices[0].steps = { pass, g, send };
				plan.voices[1].stage = -1;
				plan.voices[1].channels = 2;
				plan.voices[1].steps = { pass };
				plan.order = { 0, 1 };
				plan.output_voice = 1;
				data->plans[stereo].push_back(plan);
			}
		}
		const TestWave w = make_wave(1, 48000, -1, -1, 48000, true);
		const std::shared_ptr<const SoundProgram> prog = one_shot_program(w);
		const auto render = [&](std::shared_ptr<const MasterMixData> p_data, int p_preset, uint32_t &r_seen) {
			ba::MixerConfig cfg;
			cfg.master = p_data;
			ba::MixerCore mixer(cfg);
			if (p_preset >= 0) {
				ba::MixerCommand c;
				c.type = ba::MixerCommandType::SetMasterPreset;
				c.name_hash = uint32_t(p_preset);
				c.value = 1.0f;
				REQUIRE(mixer.push(c));
			}
			auto inst = instance(prog, w.bank);
			ba::MixerCommand start;
			start.type = ba::MixerCommandType::Start;
			start.handle = mixer.next_handle();
			start.instance = inst.get();
			start.at_frame = 600;
			REQUIRE(mixer.push(start));
			(void)inst.release();
			ba::MixerCommand ev;
			ev.type = ba::MixerCommandType::PostEvent;
			ev.handle = start.handle;
			ev.name_hash = 1;
			ev.at_frame = 700;
			REQUIRE(mixer.push(ev));
			mixer.meter(true);
			std::vector<float> all, buf(2 * 512);
			while (all.size() < 2 * 4096) {
				mixer.mix(buf.data(), 512);
				all.insert(all.end(), buf.begin(), buf.end());
			}
			r_seen = uint32_t(mixer.levels().master_preset);
			return all;
		};
		uint32_t seen = 0;
		const std::vector<float> plain = render(nullptr, -1, seen);
		CHECK(seen == uint32_t(-1));
		const std::vector<float> loud = render(data, -1, seen);
		CHECK(seen == 0);
		const std::vector<float> quiet = render(data, 1, seen);
		CHECK(seen == 1);
		REQUIRE(plain.size() == loud.size());
		float peak = 0.0f;
		for (size_t i = 0; i < plain.size(); ++i) {
			peak = std::max(peak, std::fabs(plain[i]));
			CHECK(loud[i] == doctest::Approx(plain[i] * 0.5f).epsilon(1e-5));
			CHECK(quiet[i] == doctest::Approx(plain[i] * 0.25f).epsilon(1e-5));
		}
		CHECK(peak > 0.1f);
	}

	ImpulseResponse test_impulse(uint32_t p_frames, uint32_t p_seed) {
		ImpulseResponse ir;
		ir.name = "test_ir_" + std::to_string(p_seed);
		ir.partition.bytes[0] = uint8_t(p_seed);
		ir.channels = 2;
		ir.rate = 48000;
		ir.frames = p_frames;
		ir.samples.resize(size_t(2) * p_frames);
		std::mt19937 rng(p_seed);
		std::uniform_real_distribution<float> u(-1.0f, 1.0f);
		for (uint32_t c = 0; c < 2; ++c) {
			for (uint32_t i = 0; i < p_frames; ++i) {
				ir.samples[size_t(c) * p_frames + i] = u(rng) * std::exp(-4.0f * float(i) / float(p_frames));
			}
		}
		return ir;
	}

	std::shared_ptr<const ba::ImpulseBank> test_bank(std::span<const ImpulseResponse> p_irs, uint32_t p_partitions) {
		auto bank = std::make_shared<ba::ImpulseBank>();
		bank->max_partitions = p_partitions;
		const ba::Fft fft(ba::kIrFftSize);
		for (const ImpulseResponse &ir : p_irs) {
			Result<ba::PreparedImpulse> prepared = ba::prepare_impulse(ir, p_partitions, fft);
			REQUIRE_MESSAGE(prepared.ok(), (prepared.ok() ? std::string() : prepared.error().message));
			bank->impulses.push_back(std::move(*prepared));
		}
		return bank;
	}

	std::shared_ptr<const MasterMixData> reverb_master() {
		auto data = std::make_shared<MasterMixData>();
		data->presets = { "only" };
		data->max_reverb_seconds = 2.0f;
		for (uint32_t stereo = 0; stereo < 2; ++stereo) {
			MasterMixPlan plan;
			plan.speakers = 2;
			plan.voices.resize(2);
			plan.voices[0].stage = -2;
			plan.voices[0].bus = MasterBus::Reverb;
			plan.voices[0].channels = 2;
			MasterStep pass;
			MasterStep convolve;
			convolve.kind = MasterStepKind::IrReverb;
			MasterStep send;
			send.kind = MasterStepKind::Send;
			send.values[0] = 1.0f;
			send.to_voice = 1;
			send.map.fill(-1);
			send.map[size_t(SpeakerRole::L)] = int8_t(SpeakerRole::L);
			send.map[size_t(SpeakerRole::R)] = int8_t(SpeakerRole::R);
			plan.voices[0].steps = { pass, convolve, send };
			plan.voices[1].stage = -1;
			plan.voices[1].channels = 2;
			plan.voices[1].steps = { pass };
			plan.order = { 0, 1 };
			plan.output_voice = 1;
			data->plans[stereo].push_back(plan);
		}
		return data;
	}

	struct ReverbRig {
		ba::MasterMixer master;
		ba::IrReverb reverb;
		std::vector<float> storage = std::vector<float>(size_t(MasterBus::Unknown) * ba::kMaxBusChannels * 512, 0.0f);
		ba::BusBuffers buses;
		std::array<float, size_t(MasterBus::Unknown)> gain{};

		explicit ReverbRig(std::shared_ptr<const ba::ImpulseBank> p_bank) {
			master.configure(reverb_master(), 48000, 0.70710678f);
			reverb.configure(std::move(p_bank));
			master.attach_reverb(&reverb);
			for (size_t b = 0; b < size_t(MasterBus::Unknown); ++b) {
				for (size_t c = 0; c < ba::kMaxBusChannels; ++c) {
					buses.channels[b][c] = storage.data() + (b * ba::kMaxBusChannels + c) * 512;
				}
			}
			buses.frames = 512;
			gain.fill(1.0f);
		}
		std::vector<float> run(const std::vector<float> &p_left, const std::vector<float> &p_right, uint32_t p_blocks,
				const std::function<void(uint32_t)> &p_before_block = {}) {
			std::vector<float> out;
			std::vector<float> block(1024);
			for (uint32_t k = 0; k < p_blocks; ++k) {
				if (p_before_block) {
					p_before_block(k);
				}
				for (uint32_t i = 0; i < 512; ++i) {
					const size_t at = size_t(k) * 512 + i;
					buses.channels[size_t(MasterBus::Reverb)][0][i] = at < p_left.size() ? p_left[at] : 0.0f;
					buses.channels[size_t(MasterBus::Reverb)][1][i] = at < p_right.size() ? p_right[at] : 0.0f;
				}
				master.process(buses, gain.data(), block.data(), 512);
				out.insert(out.end(), block.begin(), block.end());
			}
			return out;
		}
	};

	TEST_CASE("the Reverb bus convolves with its slot's impulse response: equal to direct convolution to 1e-5") {
		const std::array<ImpulseResponse, 1> irs{ test_impulse(2900, 7) };
		ReverbRig rig(test_bank(irs, ba::max_reverb_partitions(2.0f, 48000)));
		REQUIRE(rig.reverb.set_slot(0, 0, 0.5f));
		const uint32_t lead = ba::kIrCrossfadeBlocks * 512;
		std::vector<float> left(lead + 12 * 512, 0.0f), right(left.size(), 0.0f);
		left[lead + 100] = 1.0f;
		right[lead + 700] = 1.0f;
		std::mt19937 rng(3);
		std::uniform_real_distribution<float> u(-0.05f, 0.05f);
		for (uint32_t i = lead + 3000; i < lead + 3600; ++i) {
			left[i] += u(rng);
			right[i] += u(rng);
		}
		const std::vector<float> out = rig.run(left, right, uint32_t(left.size() / 512) + 8);
		double worst = 0.0, peak = 0.0;
		for (uint32_t c = 0; c < 2; ++c) {
			const std::vector<float> &x = c == 0 ? left : right;
			const std::span<const float> h = irs[0].channel(c);
			for (size_t n = 0; n < out.size() / 2; ++n) {
				double want = 0.0;
				for (size_t m = 0; m < h.size() && m <= n; ++m) {
					want += n - m < x.size() ? double(h[m]) * double(x[n - m]) : 0.0;
				}
				want *= 0.5;
				peak = std::max(peak, std::fabs(want));
				worst = std::max(worst, std::fabs(want - double(out[n * 2 + c])));
			}
		}
		MESSAGE("largest difference from direct convolution: ", worst, " of a peak ", peak);
		CHECK(peak > 0.4);
		CHECK(worst < 1e-5);
		CHECK(rig.reverb.stats().lane_blocks > 0);
	}

	TEST_CASE("a delay line of 4 partitions wraps ten times and still equals direct convolution to 1e-5") {
		const uint32_t partitions = 4;
		const std::array<ImpulseResponse, 1> irs{ test_impulse(partitions * 512 - 37, 9) };
		ReverbRig rig(test_bank(irs, partitions));
		REQUIRE(rig.reverb.set_slot(0, 0, 0.5f));
		const uint32_t lead = ba::kIrCrossfadeBlocks * 512;
		const uint32_t blocks = ba::kIrCrossfadeBlocks + 10 * partitions;
		std::vector<float> left(size_t(blocks) * 512, 0.0f), right(left.size(), 0.0f);
		std::mt19937 rng(17);
		std::uniform_real_distribution<float> u(-0.1f, 0.1f);
		for (size_t i = lead; i < left.size(); ++i) {
			left[i] = u(rng);
			right[i] = u(rng);
		}
		const std::vector<float> out = rig.run(left, right, blocks);
		double worst = 0.0, peak = 0.0;
		for (uint32_t c = 0; c < 2; ++c) {
			const std::vector<float> &x = c == 0 ? left : right;
			const std::span<const float> h = irs[0].channel(c);
			for (size_t n = 0; n < out.size() / 2; ++n) {
				double want = 0.0;
				for (size_t m = 0; m < h.size() && m <= n; ++m) {
					want += double(h[m]) * double(x[n - m]);
				}
				want *= 0.5;
				peak = std::max(peak, std::fabs(want));
				worst = std::max(worst, std::fabs(want - double(out[n * 2 + c])));
			}
		}
		MESSAGE("after ten wraps: largest difference from direct convolution ", worst, " of a peak ", peak);
		CHECK(peak > 0.1);
		CHECK(worst < 1e-5);
	}

	TEST_CASE("a slot switched under a running tail crossfades: no step above -60 dBFS") {
		const std::array<ImpulseResponse, 2> irs{ test_impulse(3000, 11), test_impulse(2000, 12) };
		const auto bank = test_bank(irs, ba::max_reverb_partitions(2.0f, 48000));
		const uint32_t blocks = 28, at = 11, fade = ba::kIrCrossfadeBlocks;
		const float amp = 0.3f;
		std::vector<float> left(blocks * 512, 0.0f), right(left.size(), 0.0f);
		std::mt19937 rng(5);
		std::uniform_real_distribution<float> u(-0.02f, 0.02f);
		for (uint32_t i = 8 * 512; i < 11 * 512; ++i) {
			left[i] = u(rng);
			right[i] = u(rng);
		}
		ReverbRig rig(bank);
		REQUIRE(rig.reverb.set_slot(0, 0, amp));
		const std::vector<float> out = rig.run(left, right, blocks, [&](uint32_t k) {
			if (k == at) {
				REQUIRE(rig.reverb.set_slot(0, 1, amp));
			}
		});
		CHECK(rig.reverb.stats().switches == 2);
		CHECK(rig.reverb.stats().steals == 0);
		const auto gain = [&](bool p_in, size_t p_n) {
			const size_t k = p_n / 512, i = p_n % 512;
			const auto edge = [&](size_t p_block) {
				const float t = std::clamp(float(int64_t(p_block) - int64_t(at)) / float(fade), 0.0f, 1.0f);
				return amp * (p_in ? t : 1.0f - t);
			};
			const float g0 = edge(k), g1 = edge(k + 1);
			return double(g0 + (g1 - g0) * float(i + 1) / 512.0f);
		};
		double worst = 0.0, step = 0.0, hard = 0.0, peak = 0.0;
		for (uint32_t c = 0; c < 2; ++c) {
			const std::vector<float> &x = c == 0 ? left : right;
			for (size_t n = 1; n < out.size() / 2; ++n) {
				double ya = 0.0, yb = 0.0;
				for (size_t m = 0; m <= n && m < irs[0].frames; ++m) {
					ya += double(irs[0].channel(c)[m]) * double(x[n - m]);
				}
				for (size_t m = 0; m <= n && m < irs[1].frames; ++m) {
					yb += double(irs[1].channel(c)[m]) * double(x[n - m]);
				}
				const double want = gain(false, n) * ya + gain(true, n) * yb;
				peak = std::max(peak, std::fabs(want));
				worst = std::max(worst, std::fabs(want - double(out[n * 2 + c])));
				step = std::max(step, std::fabs(gain(false, n) - gain(false, n - 1)) * std::fabs(ya));
				step = std::max(step, std::fabs(gain(true, n) - gain(true, n - 1)) * std::fabs(yb));
				hard = n == size_t(at) * 512 ? std::max(hard, double(amp) * std::max(std::fabs(ya), std::fabs(yb)))
											 : hard;
			}
		}
		MESSAGE("crossfade: largest difference ", worst, " of a peak ", peak, "; largest step ", step,
				"; a switch with no crossfade would step by ", hard);
		CHECK(peak > 0.05);
		CHECK(worst < 1e-5);
		CHECK(step < 1e-3);
		CHECK(hard > 1e-3);
	}

	TEST_CASE("the reverb controller holds the two loudest impulse responses in stable slots") {
		ba::IrReverbController c;
		const std::array<ba::IrZone, 4> a{ { { 3, 0.1f }, { 5, 0.4f }, { 3, 0.2f }, { 7, 0.05f } } };
		std::array<ba::IrSlot, ba::kIrSlots> s = c.choose(a);
		CHECK(s[0] == ba::IrSlot{ 5, 0.4f });
		CHECK(s[1] == ba::IrSlot{ 3, 0.2f });
		const std::array<ba::IrZone, 3> b{ { { 3, 0.6f }, { 7, 0.3f }, { 5, 0.0f } } };
		s = c.choose(b);
		CHECK(s[0] == ba::IrSlot{ 7, 0.3f });
		CHECK(s[1] == ba::IrSlot{ 3, 0.6f });
		s = c.choose({});
		CHECK(s[0].impulse == ba::kNoImpulse);
		CHECK(s[1].impulse == ba::kNoImpulse);
	}

	TEST_CASE("a SetReverbSlot command reaches the mixer's convolution and reads back") {
		const std::array<ImpulseResponse, 1> irs{ test_impulse(1000, 21) };
		ba::MixerConfig cfg;
		cfg.master = reverb_master();
		cfg.impulses = test_bank(irs, ba::max_reverb_partitions(2.0f, 48000));
		ba::MixerCore mixer(cfg);
		CHECK(mixer.reverb_slot(0).impulse == ba::kNoImpulse);
		ba::MixerCommand c;
		c.type = ba::MixerCommandType::SetReverbSlot;
		c.name_hash = 1;
		c.impulse = 0;
		c.value = 0.1f;
		REQUIRE(mixer.push(c));
		std::vector<float> buf(2 * 512);
		mixer.mix(buf.data(), 512);
		CHECK(mixer.reverb_slot(1) == ba::IrSlot{ 0, 0.1f });
		CHECK(mixer.reverb_slot(0).impulse == ba::kNoImpulse);
	}

	TEST_CASE("a Start refused with every instance slot full yields one finished feedback") {
		const TestWave w = make_wave(1, 48000, -1, -1, 48000, true);
		const std::shared_ptr<const SoundProgram> prog = one_shot_program(w);
		ba::MixerConfig cfg;
		cfg.max_instances = 1;
		ba::MixerCore mixer(cfg);
		mixer.record_cuts(true);
		ba::OneShotPool pool(8);
		ba::EmitterState emitter;
		ba::ListenerState listener;
		REQUIRE(pool.start(mixer, prog, w.bank, ba::AudioTuning{}, 1, emitter, listener, 600));
		const ba::InstanceHandle sounding = pool.last_handle();
		REQUIRE(pool.start(mixer, prog, w.bank, ba::AudioTuning{}, 2, emitter, listener, 700));
		const ba::InstanceHandle refused = pool.last_handle();
		CHECK(pool.live() == 2);
		std::vector<float> buf(2 * 512);
		std::vector<ba::MixerFeedback> feedback;
		for (int b = 0; b < 4; ++b) {
			mixer.mix(buf.data(), 512);
			mixer.reclaim();
			std::array<ba::MixerFeedback, 16> fb{};
			const size_t n = mixer.poll_feedback(fb);
			for (size_t i = 0; i < n; ++i) {
				feedback.push_back(fb[i]);
				if (fb[i].finished) {
					pool.on_finished(fb[i].handle);
				}
			}
		}
		CHECK(mixer.stats().starved_voices.load() == 1);
		std::array<ba::MixerCutEvent, 64> cuts{};
		const size_t nc = mixer.poll_cuts(cuts);
		const auto cut_count = [&](ba::MixerCutKind p_kind) {
			return std::count_if(cuts.begin(), cuts.begin() + std::ptrdiff_t(nc),
					[&](const ba::MixerCutEvent &e) { return e.kind == p_kind && e.handle == refused; });
		};
		CHECK(cut_count(ba::MixerCutKind::Request) == 1);
		CHECK(cut_count(ba::MixerCutKind::Refused) == 1);
		CHECK(std::count_if(feedback.begin(), feedback.end(),
					  [&](const ba::MixerFeedback &f) { return f.handle == refused && f.finished; }) == 1);
		CHECK(std::none_of(feedback.begin(), feedback.end(),
				[&](const ba::MixerFeedback &f) { return f.handle == sounding && f.finished; }));
		CHECK(pool.live() == 1);
		CHECK(pool.contains(sounding));
		CHECK_FALSE(pool.contains(refused));
		CHECK(mixer.stats().active_instances.load() == 1);
	}
}

namespace {

ba::FootstepParams unit_footstep_params() {
	ba::FootstepParams p;
	p.walk_threshold = 1.0f;
	p.run_threshold = 5.5f;
	p.walk_period = 0.3f;
	p.run_period = 0.2f;
	p.start_above = 0.012f;
	p.stop_at_or_below = 0.01f;
	p.speed_scale = 50.0f;
	p.speed_input = 1u;
	p.radius_m = 46.8f;
	return p;
}

ba::FootstepSoldier walker(
		uint8_t p_slot, float p_x, float p_speed, bf3::sim::MoveMode p_mode = bf3::sim::MoveMode::OnGround) {
	ba::FootstepSoldier s;
	s.slot = p_slot;
	s.position = ba::Vec3{ p_x, 0.0f, 0.0f };
	s.velocity = ba::Vec3{ p_speed, 0.0f, 0.0f };
	s.mode = p_mode;
	return s;
}

size_t count_events(std::span<const ba::FootstepPost> p_posts, ba::FootstepEvent p_event, uint8_t p_slot = 0xFF) {
	return size_t(std::count_if(p_posts.begin(), p_posts.end(),
			[&](const ba::FootstepPost &p) { return p.event == p_event && (p_slot == 0xFF || p.slot == p_slot); }));
}

}

TEST_SUITE("audio-footsteps") {
	TEST_CASE("steps alternate left and right every WalkPeriod above the walk threshold, every RunPeriod above the run "
			  "threshold") {
		const ba::FootstepParams p = unit_footstep_params();
		for (const float speed : { 0.9f, 2.0f, 5.5f, 7.0f }) {
			CAPTURE(speed);
			ba::FootstepScheduler s(p);
			std::vector<ba::FootstepPost> posts;
			const std::array<ba::FootstepSoldier, 1> one{ walker(3, 0.0f, speed) };
			for (int f = 0; f <= 120; ++f) {
				s.step(one, ba::Vec3{}, 1.0 / 64.0, posts);
			}
			const size_t left = count_events(posts, ba::FootstepEvent::Left),
						 right = count_events(posts, ba::FootstepEvent::Right);
			const size_t want = speed > p.run_threshold ? 9u : speed > p.walk_threshold ? 6u : 0u;
			CHECK(left + right == want);
			CHECK(left >= right);
			CHECK(left - right <= 1u);
			const std::vector<ba::FootstepPost> steps = [&] {
				std::vector<ba::FootstepPost> out;
				std::copy_if(posts.begin(), posts.end(), std::back_inserter(out), [](const ba::FootstepPost &x) {
					return x.event == ba::FootstepEvent::Left || x.event == ba::FootstepEvent::Right;
				});
				return out;
			}();
			for (size_t i = 1; i < steps.size(); ++i) {
				CHECK(steps[i].event != steps[i - 1].event);
			}
		}
	}

	TEST_CASE("the step timer fires once it exceeds the period and restarts at 0, the remainder dropped; it is frozen "
			  "at or below the walk threshold; the first step is the left foot (R2-D2, R4-D2)") {
		const ba::FootstepParams p = unit_footstep_params();
		const auto frames_to_steps = [&](float p_speed, double p_dt, int p_frames) {
			ba::FootstepScheduler s(p);
			std::vector<ba::FootstepPost> posts;
			std::vector<int> at;
			const std::array<ba::FootstepSoldier, 1> one{ walker(3, 0.0f, p_speed) };
			s.step(one, ba::Vec3{}, p_dt, posts);
			for (int f = 1; f <= p_frames; ++f) {
				const size_t before = posts.size();
				s.step(one, ba::Vec3{}, p_dt, posts);
				for (size_t i = before; i < posts.size(); ++i) {
					if (posts[i].event == ba::FootstepEvent::Left || posts[i].event == ba::FootstepEvent::Right) {
						at.push_back(posts[i].event == ba::FootstepEvent::Left ? f : -f);
					}
				}
			}
			return at;
		};
		CHECK(frames_to_steps(3.0f, 1.0 / 60.0, 60) == std::vector<int>{ 18, -36, 54 });
		CHECK(frames_to_steps(6.0f, 1.0 / 60.0, 60) == std::vector<int>{ 13, -26, 39, -52 });
		CHECK(frames_to_steps(3.0f, 1.0 / 30.0, 30) == std::vector<int>{ 10, -20, 30 });
		CHECK(frames_to_steps(0.9f, 1.0 / 60.0, 60).empty());

		ba::FootstepScheduler paused(p);
		std::vector<ba::FootstepPost> posts;
		const std::array<ba::FootstepSoldier, 1> walking{ walker(3, 0.0f, 3.0f) };
		const std::array<ba::FootstepSoldier, 1> standing{ walker(3, 0.0f, 0.9f) };
		for (int f = 0; f <= 15; ++f) {
			paused.step(walking, ba::Vec3{}, 1.0 / 60.0, posts);
		}
		for (int f = 0; f < 30; ++f) {
			paused.step(standing, ba::Vec3{}, 1.0 / 60.0, posts);
		}
		int first = 0;
		for (int f = 1; f <= 20 && first == 0; ++f) {
			paused.step(walking, ba::Vec3{}, 1.0 / 60.0, posts);
			first = count_events(posts, ba::FootstepEvent::Left) > 0 ? f : 0;
		}
		CHECK(first == 3);
	}

	TEST_CASE("OnStart above start_above x speed_scale, OnStop at stop_at_or_below x speed_scale; jump and land on "
			  "motor edges") {
		const ba::FootstepParams p = unit_footstep_params();
		ba::FootstepScheduler s(p);
		std::vector<ba::FootstepPost> posts;
		const auto run = [&](float p_speed, bf3::sim::MoveMode p_mode) {
			posts.clear();
			const std::array<ba::FootstepSoldier, 1> one{ walker(1, 0.0f, p_speed, p_mode) };
			s.step(one, ba::Vec3{}, 1.0 / 60.0, posts);
		};
		run(0.0f, bf3::sim::MoveMode::OnGround);
		CHECK(posts.empty());
		run(0.59f, bf3::sim::MoveMode::OnGround);
		CHECK(count_events(posts, ba::FootstepEvent::Start) == 0);
		run(0.61f, bf3::sim::MoveMode::OnGround);
		CHECK(count_events(posts, ba::FootstepEvent::Start) == 1);
		run(0.55f, bf3::sim::MoveMode::OnGround);
		CHECK(posts.empty());
		run(0.5f, bf3::sim::MoveMode::OnGround);
		CHECK(count_events(posts, ba::FootstepEvent::Stop) == 1);
		run(0.0f, bf3::sim::MoveMode::Jumping);
		CHECK(count_events(posts, ba::FootstepEvent::Jump) == 1);
		run(0.0f, bf3::sim::MoveMode::InAir);
		CHECK(posts.empty());
		run(0.0f, bf3::sim::MoveMode::OnGround);
		CHECK(count_events(posts, ba::FootstepEvent::Land) == 1);
		run(0.0f, bf3::sim::MoveMode::Falling);
		CHECK(count_events(posts, ba::FootstepEvent::EnterAir) == 1);
		CHECK(posts.size() == 1);
		run(0.0f, bf3::sim::MoveMode::OnGround);
		CHECK(count_events(posts, ba::FootstepEvent::Land) == 1);
		CHECK(count_events(posts, ba::FootstepEvent::Jump) == 0);
	}

	TEST_CASE("the speed fed is the velocity's length; OnLand carries the speed before the landing, OnEnterAir posts "
			  "when the ground drops away") {
		const ba::FootstepParams p = unit_footstep_params();
		ba::FootstepScheduler s(p);
		std::vector<ba::FootstepPost> posts;
		const auto run = [&](ba::Vec3 p_v, bf3::sim::MoveMode p_mode) {
			posts.clear();
			ba::FootstepSoldier one = walker(2, 0.0f, 0.0f, p_mode);
			one.velocity = p_v;
			s.step(std::span<const ba::FootstepSoldier>(&one, 1), ba::Vec3{}, 1.0 / 60.0, posts);
		};
		run(ba::Vec3{}, bf3::sim::MoveMode::OnGround);
		run(ba::Vec3{ 3.0f, 0.0f, 4.0f }, bf3::sim::MoveMode::OnGround);
		REQUIRE(count_events(posts, ba::FootstepEvent::Start) == 1);
		CHECK(posts.front().speed == doctest::Approx(5.0f));
		CHECK(posts.front().hash == ba::footstep_event_hash(ba::FootstepEvent::Start));
		run(ba::Vec3{ 3.0f, -1.0f, 4.0f }, bf3::sim::MoveMode::Falling);
		REQUIRE(count_events(posts, ba::FootstepEvent::EnterAir) == 1);
		CHECK(posts.front().hash == uint32_t(bf3::core::gameplay::soldier_sound_port::kOnEnterAir));
		run(ba::Vec3{ 0.0f, -15.0f, 0.0f }, bf3::sim::MoveMode::Falling);
		CHECK(posts.empty());
		run(ba::Vec3{ 0.0f, 0.0f, 0.0f }, bf3::sim::MoveMode::OnGround);
		REQUIRE(count_events(posts, ba::FootstepEvent::Land) == 1);
		const auto land = std::find_if(posts.begin(), posts.end(),
				[](const ba::FootstepPost &x) { return x.event == ba::FootstepEvent::Land; });
		CHECK(land->speed == doctest::Approx(15.0f));
		CHECK(land->hash == ba::footstep_event_hash(ba::FootstepEvent::Land));
	}

	TEST_CASE("the local player: the data closes the period gates, its 1p animation tags post the patch's events; with "
			  "no animation tags it steps on the period, flagged") {
		ba::FootstepParams p = unit_footstep_params();
		p.ant_steps[0] = bf3::core::gameplay::SoldierAntStep{ -35609206, 2672540575u };
		p.ant_steps[1] = bf3::core::gameplay::SoldierAntStep{ -1008111485, 623859716u };
		p.ant_step_count = 2;
		p.local_player_closes_period = true;
		CHECK(ba::animated_step_event(p, -35609206) == std::optional<uint32_t>(2672540575u));
		CHECK_FALSE(ba::animated_step_event(p, 77).has_value());
		ba::FootstepScheduler s(p);
		std::vector<ba::FootstepPost> posts;
		size_t tags = 0;
		for (int f = 0; f < 240; ++f) {
			std::array<ba::FootstepSoldier, 2> two{ walker(0, 0.0f, 6.5f), walker(1, 3.0f, 6.5f) };
			two[0].local_player = true;
			two[0].first_person = true;
			two[0].animated = f < 120;
			if (two[0].animated && f % 18 == 9) {
				two[0].tags[0] = (tags++ % 2) == 0 ? -35609206 : -1008111485;
				two[0].tags[1] = 77;
				two[0].tag_count = 2;
			}
			s.step(two, ba::Vec3{}, 1.0 / 64.0, posts);
			if (f == 119) {
				CHECK(count_events(posts, ba::FootstepEvent::Animated, 0) == tags);
				CHECK(count_events(posts, ba::FootstepEvent::Left, 0) +
								count_events(posts, ba::FootstepEvent::Right, 0) ==
						0);
				CHECK(count_events(posts, ba::FootstepEvent::Left, 1) +
								count_events(posts, ba::FootstepEvent::Right, 1) ==
						9);
			}
		}
		CHECK(tags == 7);
		CHECK(s.unknown_tags() == 7);
		size_t left = 0, right = 0, own_period = 0, flagged = 0;
		for (const ba::FootstepPost &x : posts) {
			left += x.slot == 0 && x.hash == 2672540575u ? 1u : 0u;
			right += x.slot == 0 && x.hash == 623859716u ? 1u : 0u;
			const bool period = x.event == ba::FootstepEvent::Left || x.event == ba::FootstepEvent::Right;
			own_period += x.slot == 0 && period ? 1u : 0u;
			flagged += x.local_period ? 1u : 0u;
			CHECK(x.local_period == (period && x.slot == 0));
		}
		CHECK(left == 4);
		CHECK(right == 3);
		CHECK(own_period == 9);
		CHECK(flagged == own_period);
	}

	TEST_CASE("a remote soldier on its 3p animation plants Left and Right on its foot touchdowns, never on the period, "
			  "and none in the air; without the animation it steps on the period again") {
		ba::FootstepScheduler s(unit_footstep_params());
		std::vector<ba::FootstepPost> posts;
		size_t plants = 0, plants_in_air = 0;
		for (int f = 0; f < 240; ++f) {
			std::array<ba::FootstepSoldier, 1> one{ walker(1, 3.0f, 6.5f) };
			one[0].animated = f < 120;
			const bool in_air = f >= 60 && f < 80;
			one[0].mode = in_air ? bf3::sim::MoveMode::InAir : bf3::sim::MoveMode::OnGround;
			if (one[0].animated && f % 17 == 5) {
				one[0].plants = (f / 17) % 2 == 0 ? ba::kFootPlantLeftBit : ba::kFootPlantRightBit;
				plants += in_air ? 0u : 1u;
				plants_in_air += in_air ? 1u : 0u;
			}
			s.step(one, ba::Vec3{}, 1.0 / 64.0, posts);
			if (f == 119) {
				size_t on_plants = 0;
				for (const ba::FootstepPost &x : posts) {
					const bool step = x.event == ba::FootstepEvent::Left || x.event == ba::FootstepEvent::Right;
					on_plants += step && x.animated_plant ? 1u : 0u;
					CHECK((!step || x.animated_plant));
				}
				CHECK(on_plants == plants);
				CHECK(count_events(posts, ba::FootstepEvent::Left, 1) +
								count_events(posts, ba::FootstepEvent::Right, 1) ==
						plants);
			}
		}
		CHECK(plants == 6);
		CHECK(plants_in_air == 1);
		size_t period = 0;
		for (const ba::FootstepPost &x : posts) {
			const bool step = x.event == ba::FootstepEvent::Left || x.event == ba::FootstepEvent::Right;
			period += step && !x.animated_plant ? 1u : 0u;
		}
		CHECK(period == 9);
	}

	TEST_CASE("a foot plants on the period's Left and Right and on the 1p animation's tags, at the soldier's speed; "
			  "Start, Stop, Jump, Land and EnterAir plant none") {
		CHECK(ba::footstep_plant(ba::FootstepEvent::Left));
		CHECK(ba::footstep_plant(ba::FootstepEvent::Right));
		CHECK(ba::footstep_plant(ba::FootstepEvent::Animated));
		for (const ba::FootstepEvent e : { ba::FootstepEvent::Start, ba::FootstepEvent::Stop, ba::FootstepEvent::Jump,
					 ba::FootstepEvent::Land, ba::FootstepEvent::EnterAir }) {
			CHECK_FALSE(ba::footstep_plant(e));
		}
		ba::FootstepParams p = unit_footstep_params();
		p.ant_steps[0] = bf3::core::gameplay::SoldierAntStep{ -35609206, 2672540575u };
		p.ant_steps[1] = bf3::core::gameplay::SoldierAntStep{ -1008111485, 623859716u };
		p.ant_step_count = 2;
		p.local_player_closes_period = true;
		ba::FootstepScheduler s(p);
		std::vector<ba::FootstepPost> posts;
		size_t tags = 0, planted = 0, at_speed = 0;
		for (int f = 0; f < 240; ++f) {
			const float speed = f < 120 ? 4.0f : 6.5f;
			ba::FootstepSoldier own = walker(0, 0.0f, speed);
			own.local_player = true;
			own.first_person = true;
			own.animated = true;
			if (f % 17 == 8) {
				own.tags[0] = (tags++ % 2) == 0 ? -35609206 : -1008111485;
				own.tag_count = 1;
			}
			posts.clear();
			s.step(std::span<const ba::FootstepSoldier>(&own, 1), ba::Vec3{}, 1.0 / 64.0, posts);
			for (const ba::FootstepPost &x : posts) {
				planted += ba::footstep_plant(x.event) ? 1u : 0u;
				at_speed += ba::footstep_plant(x.event) && x.speed == doctest::Approx(speed) ? 1u : 0u;
			}
		}
		CHECK(tags == 14);
		CHECK(planted == tags);
		CHECK(at_speed == tags);
	}

	TEST_CASE("nothing beyond the audible radius, from the dead, in the air, or from non-finite soldiers; stale tracks "
			  "are dropped") {
		const ba::FootstepParams p = unit_footstep_params();
		ba::FootstepScheduler s(p);
		std::vector<ba::FootstepPost> posts;
		const float nan = std::numeric_limits<float>::quiet_NaN();
		const std::array<ba::FootstepSoldier, 5> many{ walker(1, 46.0f, 2.0f), walker(2, 47.0f, 2.0f),
			walker(3, 5.0f, 2.0f, bf3::sim::MoveMode::Dead), walker(4, 5.0f, 2.0f, bf3::sim::MoveMode::InAir),
			walker(5, nan, 2.0f) };
		for (int f = 0; f <= 60; ++f) {
			s.step(many, ba::Vec3{}, 1.0 / 60.0, posts);
		}
		CHECK(count_events(posts, ba::FootstepEvent::Left, 1) + count_events(posts, ba::FootstepEvent::Right, 1) == 3);
		for (const ba::FootstepPost &x : posts) {
			CHECK(x.slot == 1);
			CHECK(x.distance_m <= p.radius_m);
		}
		CHECK(s.tracked() == 2);
		const std::array<ba::FootstepSoldier, 0> none{};
		for (int f = 0; f <= 31; ++f) {
			s.step(none, ba::Vec3{}, 1.0 / 60.0, posts);
		}
		CHECK(s.tracked() == 0);
	}
}
