#include "audio_shake_support.h"
#include "test_scratch.h"
#include "test_support.h"

#include "bf3/audio/audio_load.h"
#include "bf3/audio/breath_foley.h"
#include "bf3/audio/footstep_driver.h"
#include "bf3/audio/ir_reverb.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/movement_foley.h"
#include "bf3/audio/patch_instance.h"
#include "bf3/audio/voice_cull.h"
#include "bf3/client_audio/area_beds.h"
#include "bf3/client_audio/area_wave_observer.h"
#include "bf3/client_audio/soldier_audio.h"
#include "bf3/core/audio/impulse_response.h"
#include "bf3/core/audio/mixer_asset.h"
#include "bf3/core/audio/sound_ports.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/sound_stream.h"
#include "bf3/core/audio/sound_types.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/cache/cached_convert.h"
#include "bf3/core/cache/disk_cache.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/material_grid.h"
#include "bf3/core/gameplay/material_sound.h"
#include "bf3/core/gameplay/soldier_sound.h"
#include "bf3/core/gameplay/sound_area.h"
#include "bf3/core/gameplay/weapon_blob.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/level/level.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/host/client_session.h"
#include "bf3/host/ui_flow_session.h"
#include "bf3/present/presented.h"
#include "bf3/sim/logic/ir_reverb_natives.h"
#include "bf3/sim/logic/sound_area_natives.h"
#include "bf3/sim/weapons/weapon_install.h"
#include "bf3/sim_harness/sound_area_probe.h"
#include "sim_world_support.h"

#include <doctest/doctest.h>

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <vector>

using namespace bf3::core;
using namespace bf3::core::audio;
namespace cp = bf3::core::audio::port;
namespace ba = bf3::audio;
using bf3::test::shake_trace;
using bf3::test::ShakeTrace;
namespace fs = std::filesystem;
using ba::SamplerTraceEntry;
using ba::SamplerTraceKind;
using Names = std::set<std::string>;

namespace {

constexpr const char *kM16 = "sound/weapons/handheld/m16a3/weapon_assaultrifle_m16a4_02";
constexpr const char *kM98b = "sound/weapons/handheld/m98_b/weapon_sniper_m98_b_02";
constexpr const char *kRpg7 = "sound/weapons/handheld/rpg-7/weapon_at_rpg7";
constexpr const char *kM1a2 = "sound/vehicles/land/m1a2_abrams/m1a2_abrams";

constexpr uint32_t kFire = 2088671869u;
constexpr uint32_t kStop = 1920007028u;
constexpr uint32_t kStep = 1968287961u;
constexpr uint32_t kIsFirstPerson = 824639024u;
constexpr uint32_t kEnableStep = 4198762218u;

struct PatchWithBank {
	std::shared_ptr<const SoundProgram> program;
	std::vector<SoundWaveInfo> waves;
	std::shared_ptr<const WaveBank> bank;
};

PatchWithBank patch_with_bank(const Install &p_install, const level::LoadedLevel &p_level, const char *p_patch) {
	PatchWithBank out;
	Result<std::shared_ptr<const SoundProgram>> prog = ba::compile_patch(p_level.db(), p_patch);
	REQUIRE_MESSAGE(prog.ok(), (prog.ok() ? std::string() : prog.error().message));
	out.program = *prog;
	size_t missing = 0;
	Result<std::vector<SoundWaveInfo>> waves = ba::read_program_waves(
			p_level.db(), std::span<const std::shared_ptr<const SoundProgram>>(&out.program, 1), &missing);
	REQUIRE(waves.ok());
	REQUIRE(missing == 0);
	out.waves = *waves;
	Result<std::shared_ptr<const WaveBank>> bank =
			WaveBank::load(p_install, p_level.mount(), *waves, WaveBankOptions{});
	REQUIRE_MESSAGE(bank.ok(), (bank.ok() ? std::string() : bank.error().message));
	out.bank = *bank;
	return out;
}

struct Fixture {
	InstallReader reader;
	InstallSnapshot before;
	std::shared_ptr<Install> install;
	std::unique_ptr<level::LoadedLevel> metro;
	std::shared_ptr<const SoundProgram> m16;
	std::vector<SoundWaveInfo> m16_waves;
	std::shared_ptr<const WaveBank> m16_bank;
	std::unique_ptr<EbxLibrary> all_mp;
};

Fixture *fixture() {
	static std::unique_ptr<Fixture> f;
	static bool tried = false;
	if (tried) {
		return f.get();
	}
	tried = true;
	auto made = std::make_unique<Fixture>();
	if (!made->reader.locate({})) {
		return nullptr;
	}
	made->before = made->reader.snapshot();
	Result<std::shared_ptr<Install>> install = Install::open(made->reader);
	REQUIRE_MESSAGE(install.ok(), (install.ok() ? std::string() : install.error().message));
	made->install = *install;
	Result<std::unique_ptr<level::LoadedLevel>> lvl = level::load_level(made->install, "MP_Subway", "TeamDeathMatch0");
	REQUIRE_MESSAGE(lvl.ok(), (lvl.ok() ? std::string() : lvl.error().message));
	made->metro = std::move(*lvl);
	PatchWithBank m16 = patch_with_bank(*made->install, *made->metro, kM16);
	made->m16 = m16.program;
	made->m16_waves = m16.waves;
	made->m16_bank = m16.bank;
	Result<std::unique_ptr<EbxLibrary>> lib = EbxLibrary::open(made->install, expand_superbundles(*made->install, "@all-mp"));
	REQUIRE_MESSAGE(lib.ok(), (lib.ok() ? std::string() : lib.error().message));
	made->all_mp = std::move(*lib);
	f = std::move(made);
	return f.get();
}

Fixture *need_install() {
	Fixture *f = fixture();
	if (f == nullptr) {
		bf3::test::skip_install_case("no BF3 install found");
	}
	return f;
}

void check_unchanged_snapshot(const InstallSnapshot &p_before, const InstallReader &p_reader) {
	const SnapshotDiff diff = diff_snapshots(p_before, p_reader.snapshot());
	CHECK_MESSAGE(diff.clean(), diff.summary());
}

void check_unchanged(const Fixture &p_fixture) {
	check_unchanged_snapshot(p_fixture.before, p_fixture.reader);
}

std::unique_ptr<ba::PatchInstance> instance(std::shared_ptr<const SoundProgram> p_prog, std::shared_ptr<const WaveBank> p_bank, uint64_t p_seed) {
	Result<std::unique_ptr<ba::PatchInstance>> r = ba::PatchInstance::create(std::move(p_prog), std::move(p_bank), ba::AudioTuning{}, p_seed, 48000);
	REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
	return std::move(*r);
}

void place(ba::PatchInstance &r_inst, float p_metres) {
	ba::EmitterState e;
	e.position = ba::Vec3{ 0.0f, 0.0f, p_metres };
	r_inst.set_geometry(e, ba::ListenerState{});
}

void at(ba::PatchInstance &r_inst, float p_metres) {
	place(r_inst, p_metres);
	r_inst.evaluate(0.0);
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
	void block(ba::PatchInstance &r_inst, uint64_t p_first) {
		std::fill(storage.begin(), storage.end(), 0.0f);
		b.frames = 512;
		b.first_frame = p_first;
		r_inst.process_block(b);
	}
};

struct Band {
	uint32_t node = 0, group = 0;
	float begin = 0.0f, end = 0.0f;
};
std::vector<Band> crossfader_bands(const SoundProgram &p_prog) {
	std::vector<Band> out;
	for (uint32_t ni = 0; ni < p_prog.nodes.size(); ++ni) {
		const SoundNode &n = p_prog.nodes[ni];
		if (n.type != SoundNodeType::MultiCrossfader) {
			continue;
		}
		for (uint32_t g = 0; g < n.children_count; ++g) {
			const SoundNode &c = p_prog.child_nodes[p_prog.children[n.children_begin + g]];
			out.push_back(Band{ ni, g, p_prog.floats[c.floats_begin + cp::GroupFadeBegin], p_prog.floats[c.floats_begin + cp::GroupFadeEnd] });
		}
	}
	return out;
}
bool has_band(const std::vector<Band> &p_bands, float p_begin, float p_end) {
	return std::any_of(p_bands.begin(), p_bands.end(), [&](const Band &b) { return b.begin == p_begin && b.end == p_end; });
}

size_t check_bands(const char *p_name, std::shared_ptr<const SoundProgram> p_prog) {
	const std::vector<Band> bands = crossfader_bands(*p_prog);
	auto inst = instance(p_prog, nullptr, 1);
	constexpr size_t kSteps = 1601;
	std::map<std::pair<uint32_t, uint32_t>, std::vector<float>> amp;
	for (size_t i = 0; i < kSteps; ++i) {
		at(*inst, 0.25f * float(i));
		for (const Band &b : bands) {
			amp[{ b.node, b.group }].push_back(inst->crossfader_group_amplitude(b.node, b.group));
		}
	}
	size_t checked = 0;
	for (size_t k = 0; k < bands.size(); ++k) {
		const Band &b = bands[k];
		const std::vector<float> &a = amp[{ b.node, b.group }];
		std::vector<std::pair<float, float>> fades;
		std::vector<int> dirs;
		if (b.group > 0) {
			fades.push_back({ bands[k - 1].begin, bands[k - 1].end });
			dirs.push_back(+1);
		}
		fades.push_back({ b.begin, b.end });
		dirs.push_back(-1);
		bool ok = true;
		std::string why;
		float first_partial = -1.0f, last_partial = -1.0f;
		for (size_t i = 0; i < kSteps; ++i) {
			const float d = 0.25f * float(i);
			const bool inside = std::any_of(fades.begin(), fades.end(), [&](const auto &f) { return d > f.first && d < f.second; });
			if (a[i] != 0.0f && a[i] != 1.0f) {
				if (first_partial < 0.0f) {
					first_partial = d;
				}
				last_partial = d;
				if (!inside) {
					ok = false;
					why = "partial amplitude " + std::to_string(a[i]) + " outside the bands at " + std::to_string(d) + " m";
				}
			}
		}
		for (size_t fi = 0; fi < fades.size(); ++fi) {
			const size_t i0 = size_t(std::lround(fades[fi].first / 0.25f));
			const size_t i1 = std::min(kSteps - 1, size_t(std::lround(fades[fi].second / 0.25f)));
			for (size_t i = i0 + 1; i <= i1; ++i) {
				if ((dirs[fi] > 0 && a[i] < a[i - 1]) || (dirs[fi] < 0 && a[i] > a[i - 1])) {
					ok = false;
					why = "not monotonic at " + std::to_string(0.25f * float(i)) + " m";
				}
			}
			const float swing = a[i1] - a[i0];
			if (std::fabs(swing) != 1.0f) {
				ok = false;
				why = "swing " + std::to_string(swing) + " over [" + std::to_string(fades[fi].first) + ", " + std::to_string(fades[fi].second) + "]";
			}
		}
		if (first_partial >= 0.0f) {
			const float lo = fades.front().first, hi = fades.back().second;
			if (first_partial < lo - 0.25f || last_partial > hi + 0.25f) {
				ok = false;
				why = "changes from " + std::to_string(first_partial) + " to " + std::to_string(last_partial) + " m";
			}
		}
		CHECK_MESSAGE(ok, p_name, " node ", b.node, " group ", b.group, " [", b.begin, ", ", b.end, "]: ", why);
		++checked;
	}
	return checked;
}

std::shared_ptr<const SoundProgram> compile_all_mp(const Fixture &p_f, const char *p_name, bool p_allow_unimplemented) {
	CompileOptions o;
	o.allow_unimplemented = p_allow_unimplemented;
	Result<std::shared_ptr<const SoundProgram>> r = ba::compile_patch(*p_f.all_mp, p_name, o);
	REQUIRE_MESSAGE(r.ok(), p_name, ": ", (r.ok() ? std::string() : r.error().message));
	return *r;
}

const std::map<uint16_t, std::string> &m16_sampler_names() {
	static const std::map<uint16_t, std::string> names{ { 28, "corebassclose" }, { 26, "corebassdistant" }, { 18, "hifi_lmg" }, { 15, "noise_close" },
		{ 22, "noise_distant" }, { 20, "noise_far" }, { 24, "lfe" }, { 9, "rattle" }, { 7, "reflections_close" }, { 8, "reflections_far" },
		{ 17, "reload" }, { 13, "handling" }, { 12, "shell_casings" } };
	return names;
}
std::string sampler_name(const SoundProgram &p_prog, uint32_t p_node) {
	const SoundNode &n = p_prog.nodes[p_node];
	const uint16_t voice = n.plugins_count ? p_prog.plugin_refs[n.plugins_begin].voice : kNoRegister;
	const auto it = m16_sampler_names().find(voice);
	return it == m16_sampler_names().end() ? "node" + std::to_string(p_node) : it->second;
}

struct StartedSets {
	std::set<std::string> before_stop, at_stop;
	uint64_t starved = 0;
};

StartedSets started(const Fixture &p_f, float p_metres, bool p_first_person) {
	auto inst = instance(p_f.m16, p_f.m16_bank, 0x5eed);
	ba::SamplerTrace trace;
	trace.entries.resize(4096);
	inst->set_sampler_trace(&trace);
	inst->set_parameter(kEnableStep, 1.0f);
	inst->set_parameter(kIsFirstPerson, p_first_person ? 1.0f : 0.0f);
	place(*inst, p_metres);
	Buses buses;
	StartedSets out;
	const uint64_t stop_frame = 36000;
	inst->post_event(kFire, 0);
	bool stopped = false;
	for (uint64_t frame = 0; frame < stop_frame + 72000; frame += 512) {
		for (uint64_t k = 1; k <= 9; ++k) {
			const uint64_t s = k * 3600;
			if (s >= frame && s < frame + 512) {
				inst->post_event(kStep, uint32_t(s - frame));
			}
		}
		if (!stopped && stop_frame >= frame && stop_frame < frame + 512) {
			inst->post_event(kStop, uint32_t(stop_frame - frame));
			stopped = true;
		}
		buses.block(*inst, frame);
	}
	for (uint32_t i = 0; i < trace.count; ++i) {
		const SamplerTraceEntry &e = trace.entries[i];
		if (e.kind == SamplerTraceKind::Trigger) {
			(e.frame < stop_frame ? out.before_stop : out.at_stop).insert(sampler_name(*p_f.m16, e.node));
		}
	}
	CHECK(trace.dropped == 0);
	out.starved = inst->stats().starved_slots;
	return out;
}

std::string join(const std::set<std::string> &p_set) {
	std::string s;
	for (const std::string &x : p_set) {
		s += (s.empty() ? "" : ",") + x;
	}
	return s;
}

using Bytes = std::vector<uint8_t>;

size_t fuzz_iters(size_t p_default) {
	char buf[32] = {};
	size_t len = 0;
	if (getenv_s(&len, buf, sizeof(buf), "OPENBF3_FUZZ_ITERS") == 0 && len > 1) {
		const long v = std::strtol(buf, nullptr, 10);
		if (v > 0) {
			return size_t(v);
		}
	}
	return p_default;
}

void mutate(Bytes &r_bytes, std::mt19937_64 &r_rng, size_t p_hot = 0x200) {
	if (r_bytes.empty()) {
		return;
	}
	const unsigned mode = unsigned(r_rng() % 5);
	if (mode == 0) {
		r_bytes.resize(size_t(r_rng() % r_bytes.size()));
		return;
	}
	const unsigned count = 1 + unsigned(r_rng() % 8);
	for (unsigned i = 0; i < count; ++i) {
		const size_t at = (r_rng() % 3 == 0) ? size_t(r_rng() % std::min<size_t>(r_bytes.size(), p_hot)) : size_t(r_rng() % r_bytes.size());
		if (mode == 1) {
			r_bytes[at] ^= uint8_t(1u << (r_rng() % 8));
		} else if (mode == 2) {
			r_bytes[at] = uint8_t(r_rng());
		} else if (mode == 3 && at + 4 <= r_bytes.size()) {
			const uint32_t v = (r_rng() % 2) ? 0xFFFFFFFFu : uint32_t(r_rng());
			std::memcpy(r_bytes.data() + at, &v, 4);
		} else {
			r_bytes[at] = 0;
		}
	}
}

void run_program(SoundProgram p_prog, std::shared_ptr<const WaveBank> p_bank) {
	REQUIRE(validate_sound_program(p_prog).ok());
	auto prog = std::make_shared<SoundProgram>(std::move(p_prog));
	Result<std::unique_ptr<ba::PatchInstance>> inst = ba::PatchInstance::create(prog, std::move(p_bank), ba::AudioTuning{}, 3, 48000);
	if (!inst.ok()) {
		return;
	}
	Buses buses;
	place(**inst, 10.0f);
	(*inst)->set_parameter(kEnableStep, 1.0f);
	(*inst)->post_event(kFire, 0);
	for (uint64_t fr = 0; fr < 8 * 512; fr += 512) {
		if (fr == 2048) {
			(*inst)->post_event(kStep, 5);
			(*inst)->post_event(kStop, 300);
		}
		buses.block(**inst, fr);
	}
}

struct ScratchCache {
	bf3::test::ScratchDir dir{ "audio-cache" };
	fs::path base = dir.path();
};

}

TEST_SUITE("audio-oracles") {
	TEST_CASE("G5.2 M16A3 bands under reading R; the 301 m Fire gate") {
		Fixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::vector<Band> bands = crossfader_bands(*f->m16);
		const std::vector<std::pair<float, float>> want{ { 300.0f, 301.0f }, { 1.0f, 19.0f }, { 5.0f, 35.0f }, { 250.0f, 300.0f }, { 1.0f, 5.0f },
			{ 20.0f, 50.0f }, { 3.0f, 15.0f }, { 1.0f, 17.0f }, { 0.0f, 20.0f }, { 1.0f, 15.0f } };
		for (auto [b, e] : want) {
			CHECK_MESSAGE(has_band(bands, b, e), "band ", b, "-", e);
		}
		CHECK(bands.size() == 12);
		CHECK(check_bands(kM16, f->m16) == 12);
		auto inst = instance(f->m16, nullptr, 1);
		const auto v = [&](uint16_t r) { return inst->value(r); };
		at(*inst, 0.0f);
		CHECK(v(68) == 1.0f);
		for (float d : { 20.0f, 25.0f, 100.0f }) {
			at(*inst, d);
			CHECK(v(68) == 0.0f);
		}

		for (auto [node, edge] : { std::pair{ 74u, 15.0f }, std::pair{ 61u, 17.0f }, std::pair{ 6u, 19.0f } }) {
			at(*inst, edge - 1.0f);
			CHECK(inst->crossfader_group_amplitude(node, 0) > 0.0f);
			for (float d : { edge, edge + 0.25f, 200.0f }) {
				at(*inst, d);
				CHECK_MESSAGE(inst->crossfader_group_amplitude(node, 0) == 0.0f, "node ", node, " at ", d);
			}
		}

		size_t close_groups = 0, far_groups = 0;
		const auto cosine_band = [&](const Band &p_b, std::initializer_list<float> p_at) {
			for (float d : p_at) {
				at(*inst, d);
				const float t = (d - p_b.begin) / (p_b.end - p_b.begin);
				const float want = 0.5f + 0.5f * std::cos(3.14159265f * t);
				const float got = inst->crossfader_group_amplitude(p_b.node, p_b.group);
				CHECK_MESSAGE(std::fabs(got - want) <= 1e-4f, p_b.begin, "-", p_b.end, " m group (node ", p_b.node, " group ", p_b.group, ") at ", d,
						" m: ", got, ", cosine ", want);
			}
		};
		for (const Band &b : bands) {
			if (b.begin == 0.0f && b.end == 20.0f) {
				++close_groups;
				cosine_band(b, { 2.5f, 5.0f, 10.0f, 15.0f, 17.5f });
			}
			if (b.begin == 250.0f && b.end == 300.0f) {
				++far_groups;
				cosine_band(b, { 255.0f, 262.5f, 275.0f, 287.5f, 295.0f });
			}
		}
		CHECK(close_groups == 1);
		CHECK(far_groups == 3);

		const std::pair<float, float> v87[] = { { 20.0f, 0.0f }, { 35.0f, 0.5f }, { 50.0f, 1.0f }, { 250.0f, 1.0f }, { 275.0f, 0.5f }, { 300.0f, 0.0f } };
		for (auto [d, want87] : v87) {
			at(*inst, d);
			CHECK_MESSAGE(std::fabs(v(87) - want87) <= 1e-5f, "v87 at ", d, " m: ", v(87));
		}

		for (auto [d, expect] : { std::pair{ 302.0f, false }, std::pair{ 299.0f, true } }) {
			auto g = instance(f->m16, f->m16_bank, 2);
			ba::SamplerTrace trace;
			trace.entries.resize(256);
			g->set_sampler_trace(&trace);
			g->set_parameter(kEnableStep, 1.0f);
			place(*g, d);
			Buses buses;
			g->post_event(kFire, 0);
			for (uint64_t fr = 0; fr < 48000; fr += 512) {
				buses.block(*g, fr);
			}
			CHECK_MESSAGE((g->stats().sampler_triggers > 0) == expect, "at ", d, " m: ", g->stats().sampler_triggers, " triggers");
			CHECK((trace.count > 0) == expect);
		}
		check_unchanged(*f);
	}

	TEST_CASE("G5.3 M16A3 pitch per burst, the Lfo, and the two distance HPFs") {
		Fixture *f = need_install();
		if (f == nullptr) {
			return;
		}

		float lo = 10.0f, hi = -10.0f;
		size_t bursts = 0, changed = 0;
		for (uint64_t seed = 1; seed <= 100; ++seed) {
			auto inst = instance(f->m16, nullptr, seed);
			inst->set_parameter(kEnableStep, 1.0f);
			place(*inst, 10.0f);
			inst->evaluate(0.01);
			for (int b = 0; b < 100; ++b) {
				inst->post_event(kFire, 0);
				inst->evaluate(0.075);
				const float v28 = inst->value(28);
				lo = std::min(lo, v28);
				hi = std::max(hi, v28);
				for (int s = 0; s < 9; ++s) {
					inst->post_event(kStep, 0);
					inst->evaluate(0.075);
					changed += inst->value(28) != v28 ? 1 : 0;
				}
				inst->post_event(kStop, 0);
				inst->evaluate(0.5);
				++bursts;
			}
		}
		CHECK(bursts == 10000);
		CHECK(changed == 0);
		CHECK(lo >= 1.21f);
		CHECK(hi <= 1.262f);
		CHECK(lo <= 1.21f * 1.005f);
		CHECK(hi >= 1.262f * 0.995f);
		MESSAGE("v28 over 10,000 bursts: [", lo, ", ", hi, "]");

		{
			auto inst = instance(f->m16, nullptr, 9);
			inst->set_parameter(kEnableStep, 1.0f);
			place(*inst, 10.0f);
			inst->evaluate(0.0);
			inst->post_event(kFire, 0);
			const double dt = 0.0005;
			double t = 0.0;
			float mn = 10.0f, mx = -10.0f;
			bool product_ok = true;
			for (int i = 0; i < 6000; ++i) {
				inst->evaluate(dt);
				t += dt;
				const float v29 = inst->value(29);
				product_ok = product_ok && inst->value(30) == inst->value(28) * v29;
				if (inst->value(75) >= 1.0f) {
					mn = std::min(mn, v29);
					mx = std::max(mx, v29);
				}
			}
			CHECK(product_ok);
			CHECK(mn >= 0.96f - 1e-6f);
			CHECK(mx <= 1.0f + 1e-6f);
			CHECK(mn < 0.98f);
			CHECK(mx > 0.98f);
		}

		auto inst = instance(f->m16, nullptr, 1);
		const SoundPluginRef hpf14{ 14, 2 }, hpf6{ 6, 1 };
		const std::pair<float, float> v14[] = { { 0.0f, 0.0f }, { 17.0f, 0.0f }, { 108.5f, 155.0f }, { 150.0f, 225.30f }, { 200.0f, 310.0f }, { 300.0f, 310.0f } };
		for (auto [d, hz] : v14) {
			at(*inst, d);
			CHECK_MESSAGE(std::fabs(inst->plugin_attribute(hpf14, 0) - hz) <= 0.01f, "voice 14 HPF at ", d, " m: ", inst->plugin_attribute(hpf14, 0));
		}
		const std::pair<float, float> v6[] = { { 0.0f, 80.0f }, { 17.0f, 119.15f }, { 150.0f, 230.0f } };
		for (auto [d, hz] : v6) {
			at(*inst, d);
			CHECK_MESSAGE(std::fabs(inst->plugin_attribute(hpf6, 0) - hz) <= 0.01f, "voice 6 HPF at ", d, " m: ", inst->plugin_attribute(hpf6, 0));
		}
		inst->set_parameter(kIsFirstPerson, 1.0f);
		at(*inst, 17.0f);
		CHECK_MESSAGE(std::fabs(inst->plugin_attribute(hpf6, 0) - 83.90f) <= 0.01f, "first person: ", inst->plugin_attribute(hpf6, 0));
		check_unchanged(*f);
	}

	TEST_CASE("G5.4 other bands: M98B, RPG-7, M1A2") {
		Fixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::shared_ptr<const SoundProgram> m98b = compile_all_mp(*f, kM98b, false);
		const std::shared_ptr<const SoundProgram> rpg7 = compile_all_mp(*f, kRpg7, false);

		const std::shared_ptr<const SoundProgram> m1a2 = compile_all_mp(*f, kM1a2, true);
		CHECK(has_band(crossfader_bands(*m98b), 300, 350));
		CHECK(has_band(crossfader_bands(*m98b), 300, 351));
		CHECK(has_band(crossfader_bands(*rpg7), 45, 90));
		CHECK(has_band(crossfader_bands(*m1a2), 15, 50));
		CHECK(has_band(crossfader_bands(*m1a2), 80, 100));
		const size_t n98 = check_bands(kM98b, m98b), nrpg = check_bands(kRpg7, rpg7), nm1 = check_bands(kM1a2, m1a2);
		MESSAGE("groups checked: M98B ", n98, ", RPG-7 ", nrpg, ", M1A2 ", nm1);
		CHECK(n98 == 13);
		CHECK(nrpg == 11);
		CHECK(nm1 == 7);
		check_unchanged(*f);
	}

	TEST_CASE("G5.5 the Cone curve: Y + Gain at MinDistance plus its X (R2-D5), monotonic between") {
		Fixture *f = need_install();
		if (f == nullptr) {
			return;
		}

		REQUIRE(f->m16->outputs.size() == 5);
		const SoundOutput &cone = f->m16->outputs[4];
		CHECK(cone.kind == OutputKind::Cone);
		CHECK(cone.gain_db == 0.0f);
		REQUIRE(cone.attenuation.points.size() == 6);
		auto inst = instance(f->m16, nullptr, 1);
		const std::pair<float, float> pts[] = { { 19.766f, -17.917f }, { 54.614f, -34.566f }, { 91.156f, -41.149f }, { 120.438f, -46.957f },
			{ 179.002f, -67.091f } };
		for (auto [x, y] : pts) {
			at(*inst, x + cone.min_distance);
			CHECK_MESSAGE(std::fabs(inst->output_gain_db(4) - (y + cone.gain_db)) <= 0.01f, "at ", x,
					" m past MinDistance: ", inst->output_gain_db(4));
		}
		float prev = 1e9f;
		bool monotonic = true;
		for (int i = 0; i <= 800; ++i) {
			at(*inst, 0.25f * float(i));
			const float g = inst->output_gain_db(4);
			monotonic = monotonic && g <= prev + 1e-4f;
			prev = g;
		}
		CHECK(monotonic);
		check_unchanged(*f);
	}

	TEST_CASE("G5.6 M16A3 routing and audible sets (third person), first-person lfe and rattle") {
		Fixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const SoundProgram &p = *f->m16;
		const auto sends = [&](uint16_t voice) {
			std::vector<SoundConnection> out;
			const SoundVoice &sv = p.voices[voice];
			for (uint32_t k = 0; k < sv.plugins_count; ++k) {
				const SoundVoicePlugin &pl = p.plugins[sv.plugins_begin + k];
				if (pl.connection != kNoRegister) {
					out.push_back(p.connections[pl.connection]);
				}
			}
			return out;
		};
		const std::vector<SoundConnection> s4 = sends(4), s14 = sends(14);
		REQUIRE(s4.size() == 1);
		CHECK(s4[0].to_bus);
		CHECK(s4[0].bus == MasterBus::Lfe);
		REQUIRE(s14.size() == 2);
		CHECK((!s14[0].to_bus && !s14[1].to_bus));
		CHECK((std::set<uint16_t>{ s14[0].voice, s14[1].voice } == std::set<uint16_t>{ 1, 5 }));

		const StartedSets close = started(*f, 0.5f, false);
		CHECK_MESSAGE((close.before_stop == Names{ "corebassclose", "hifi_lmg", "noise_close" }), join(close.before_stop));
		CHECK_MESSAGE((close.at_stop == Names{ "reflections_close", "shell_casings" }), join(close.at_stop));
		for (float d : { 60.0f, 150.0f }) {
			const StartedSets away = started(*f, d, false);
			CHECK_MESSAGE((away.before_stop == Names{ "corebassdistant", "noise_far" }), d, " m: ", join(away.before_stop));
			if (d == 150.0f) {
				CHECK_MESSAGE((away.at_stop == Names{ "reflections_far" }), join(away.at_stop));
			}
			CHECK(away.starved == 0);
		}
		const StartedSets fp = started(*f, 0.5f, true);
		CHECK_MESSAGE(fp.before_stop.count("lfe") == 1, join(fp.before_stop));
		CHECK_MESSAGE(fp.before_stop.count("rattle") == 1, join(fp.before_stop));
		CHECK(close.before_stop.count("lfe") + close.before_stop.count("rattle") == 0);

		auto inst = instance(f->m16, nullptr, 1);
		at(*inst, 150.0f);
		CHECK(inst->plugin_attribute(SoundPluginRef{ 3, 1 }, 0) == 0.0f);
		CHECK(inst->plugin_attribute(SoundPluginRef{ 5, 1 }, 0) == doctest::Approx(0.5));
		at(*inst, 0.5f);
		CHECK(inst->plugin_attribute(SoundPluginRef{ 5, 1 }, 0) == 0.0f);
		check_unchanged(*f);
	}

	TEST_CASE("G5.7 fire mode: EnableStep 0 releases with the Fire, 1 only with the stop") {
		Fixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		for (float mode : { 0.0f, 1.0f }) {
			auto inst = instance(f->m16, nullptr, 1);
			inst->set_parameter(kEnableStep, mode);
			at(*inst, 10.0f);
			inst->post_event(kFire, 0);
			inst->evaluate(0.01);
			CHECK(inst->value(97) == 1.0f);
			CHECK(inst->value(100) == (mode == 0.0f ? 1.0f : 0.0f));
			inst->evaluate(0.01);
			CHECK(inst->value(100) == 0.0f);
			inst->post_event(kStop, 0);
			inst->evaluate(0.01);
			if (mode == 1.0f) {
				CHECK(inst->value(100) == 1.0f);
			}
		}
		check_unchanged(*f);
	}
}

TEST_SUITE("audio-cache") {
	TEST_CASE("compiled programs: cold, warm, patched patch, patched dependency") {
		Fixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const EbxPartition *part = f->metro->db().partition_by_name(kM16);
		REQUIRE(part != nullptr);
		gameplay::WorkBudget budget;
		CompileStats stats;
		Result<SoundProgram> direct = compile_sound_patch(f->metro->db(), *part, CompileOptions{}, budget, &stats);
		REQUIRE(direct.ok());
		REQUIRE(!stats.dependencies.empty());
		const std::vector<uint8_t> want = encode_sound_program(*direct);
		CHECK(want == encode_sound_program(*f->m16));

		ScratchCache scratch;
		const PathGuard guard = f->reader.write_guard();
		const gameplay::PartitionDigest real = gameplay::mount_partition_digest(f->metro->mount());
		std::string patched_name;
		const gameplay::PartitionDigest patched = [&](std::string_view p_name) -> std::optional<Sha1> {
			std::optional<Sha1> d = real(p_name);
			if (d && p_name == patched_name) {
				d->bytes[0] ^= 0xA5;
			}
			return d;
		};
		SoundProgramSources sources;
		sources.db = &f->metro->db();
		sources.digest = patched;
		const auto run = [&](CacheOutcome p_expect, const char *p_step) {
			Cache cache;
			CacheOptions o;
			o.root = scratch.base;
			o.guard = guard;
			REQUIRE(cache.open(o) == CacheStatus::Ok);
			Result<CachedSoundProgram> r = compile_sound_patch_cached(&cache, sources, kM16, CompileOptions{});
			REQUIRE_MESSAGE(r.ok(), p_step, ": ", (r.ok() ? std::string() : r.error().message));
			CHECK_MESSAGE(r->item.outcome == p_expect, p_step, ": ", std::string(cache_outcome_name(r->item.outcome)), " ", r->item.cache_error);
			CHECK_MESSAGE(encode_sound_program(r->program) == want, p_step);
		};
		run(CacheOutcome::Converted, "cold");
		run(CacheOutcome::Hit, "warm");
		patched_name = kM16;
		run(CacheOutcome::Converted, "patched patch");
		run(CacheOutcome::Hit, "patched patch, warm");
		patched_name = stats.dependencies.front();
		MESSAGE("patched dependency: ", patched_name);
		run(CacheOutcome::Converted, "patched dependency");
		run(CacheOutcome::Hit, "patched dependency, warm");
		patched_name.clear();
		run(CacheOutcome::Hit, "original again");
		check_unchanged(*f);
	}
}

TEST_SUITE("audio-fuzz") {
	TEST_CASE("mutated XAS chunks, the M16A3 patch partition and its program blob") {
		Fixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const size_t iters = fuzz_iters(250);
		std::mt19937_64 rng(0xA0D10F22u);

		size_t chunks = 0, streams_ok = 0, streams_failed = 0;
		uint64_t frames = 0;
		for (size_t w = 0; w < f->m16_waves.size() && chunks < 3; ++w) {
			const SoundWaveInfo &info = f->m16_waves[w];
			if (info.chunks.empty() || info.variations.empty() || info.localised()) {
				continue;
			}
			const WaveVariation &var = info.variations.front();
			if (var.chunk_index >= info.chunks.size()) {
				continue;
			}
			Result<Bytes> chunk = f->metro->mount().read_chunk(info.chunks[var.chunk_index].id);
			REQUIRE_MESSAGE(chunk.ok(), info.name);
			++chunks;
			for (size_t i = 0; i < iters; ++i) {
				Bytes b = *chunk;
				mutate(b, rng, 0x400);
				for (const WaveSegment &seg : var.segments) {
					Result<StreamScan> scan = scan_stream(b, seg.samples_offset, true);
					StreamDecoder dec;
					if (!dec.open(b, seg.samples_offset).ok()) {
						++streams_failed;
						continue;
					}
					std::vector<float> buf(size_t(256) * dec.header().channels);
					bool failed = false;

					for (uint32_t calls = 0; calls < (dec.header().total_frames / 256) + 2; ++calls) {
						Result<uint32_t> n = dec.read(buf.data(), 256);
						if (!n.ok()) {
							failed = true;
							break;
						}
						frames += *n;
						if (*n == 0) {
							break;
						}
					}
					(failed || !scan.ok() ? streams_failed : streams_ok) += 1;
				}
			}
		}
		CHECK(chunks == 3);
		MESSAGE("xas: ", chunks, " chunks x ", iters, " mutants: ", streams_ok, " streams decoded, ", streams_failed, " refused, ", frames, " frames");

		Result<Bytes> plain = f->metro->mount().read_ebx(kM16);
		REQUIRE(plain.ok());
		size_t parsed = 0, compiled = 0, refused = 0;
		for (size_t i = 0; i < iters; ++i) {
			Bytes b = *plain;
			mutate(b, rng);
			Result<EbxPartition> part = EbxPartition::parse(std::move(b));
			if (!part.ok()) {
				++refused;
				continue;
			}
			++parsed;
			for (bool allow : { false, true }) {
				gameplay::WorkBudget budget;
				CompileOptions o;
				o.allow_unimplemented = allow;
				Result<SoundProgram> prog = compile_sound_patch(f->metro->db(), *part, o, budget);
				if (prog.ok()) {
					++compiled;
					run_program(std::move(*prog), f->m16_bank);
				} else {
					CHECK_FALSE(prog.error().message.empty());
				}
			}
		}
		MESSAGE("patch: ", iters, " mutants: ", refused, " refused by the parser, ", parsed, " parsed, ", compiled, " compiles ran");

		const Bytes blob = encode_sound_program(*f->m16);
		size_t decoded = 0;
		for (size_t i = 0; i < iters * 4; ++i) {
			Bytes b = blob;
			mutate(b, rng, blob.size());
			Result<SoundProgram> d = decode_sound_program(b);
			if (d.ok()) {
				++decoded;
				run_program(std::move(*d), f->m16_bank);
			}
		}
		MESSAGE("blob: ", iters * 4, " mutants of ", blob.size(), " bytes: ", decoded, " decoded and ran");
		check_unchanged(*f);
	}
}

namespace {

namespace gp = bf3::core::gameplay;
namespace lg = bf3::sim::logic;
namespace ca = bf3::core::audio;

constexpr const char *kAreaTypeMixer = "sound/mixers/areatype_mixer";
constexpr float kOpenFieldFloor = 0.7f;
constexpr std::array<float, 2> kListenerLifts{ 0.3f, 1.8f };

std::string name_tail(std::string_view p_name) {
	const size_t slash = p_name.rfind('/');
	return std::string(slash == std::string_view::npos ? p_name : p_name.substr(slash + 1));
}

struct AreaWeight {
	uint32_t input;
	const char *name;
	float weight;
};

constexpr std::array<AreaWeight, 6> kAreaWeights{ {
		{ 219107215u, "Urban", 1.3f },
		{ 1980168092u, "Indoor_Garage", 1.5f },
		{ 112616077u, "Urban_Alley", 1.4f },
		{ 2594707284u, "Desert", 1.2f },
		{ 2533070940u, "Forest", 1.1f },
		{ 2174540754u, "input 2174540754", 1.6f },
} };

struct AreaPoint {
	const char *name;
	bf3::core::Vec3 feet;
	int area_type;
	const char *shellcasings;
	const char *reflections;
};

constexpr std::array<AreaPoint, 4> kMetroPoints{ {
		{ "garage", { -167.966f, 64.625f, -465.812f }, 2, "shellcasings_762_indoor_wave",
				"reflections_close_indoor_garage_wave" },
		{ "street", { -280.845f, 60.062f, -567.190f }, 1, "shellcasings_762_outdoor_tarmac",
				"reflections_close_urban_wave" },
		{ "open ground", { -232.100f, 64.400f, -484.950f }, 0, "shellcasings_762_outdoor_wave",
				"reflections_close_openfield" },
		{ "room", { -212.340f, 64.750f, -479.360f }, 6, "shellcasings_762_indoor_wave",
				"reflections_close_indoor_small_wave" },
} };

constexpr std::array<AreaPoint, 3> kSeinePoints{ {
		{ "room", { 39.100f, 1.250f, -49.670f }, 6, "shellcasings_762_indoor_wave",
				"reflections_close_indoor_small_wave" },
		{ "open ground", { 159.301f, 5.120f, -115.258f }, 0, "shellcasings_762_outdoor_wave",
				"reflections_close_openfield" },
		{ "alley", { -15.000f, 1.270f, 81.000f }, 3, "shellcasings_762_outdoor_tarmac",
				"reflections_close_urban_alley_wave" },
} };

struct AreaLevel {
	std::unique_ptr<level::LoadedLevel> level;
	std::unique_ptr<bf3::host::ClientLogicWorld> logic;
	std::unique_ptr<lg::SoundAreaProbe> probe;
};

struct AreasFixture {
	InstallReader reader;
	InstallSnapshot before;
	std::shared_ptr<Install> install;
	AreaLevel metro;
	AreaLevel seine;
	PatchWithBank m16;
};

AreaLevel area_level(const std::shared_ptr<Install> &p_install, const char *p_level) {
	AreaLevel out;
	Result<std::unique_ptr<level::LoadedLevel>> lvl = level::load_level(p_install, p_level, "TeamDeathMatch0");
	REQUIRE_MESSAGE(lvl.ok(), (lvl.ok() ? std::string() : lvl.error().message));
	out.level = std::move(*lvl);
	Result<bf3::host::ClientLogicWorld> logic = bf3::host::build_client_logic(*out.level);
	REQUIRE_MESSAGE(logic.ok(), (logic.ok() ? std::string() : logic.error().message));
	out.logic = std::make_unique<bf3::host::ClientLogicWorld>(std::move(*logic));
	Result<lg::SoundAreaProbe> probe = lg::SoundAreaProbe::create(out.logic->world, out.logic->graph);
	REQUIRE_MESSAGE(probe.ok(), (probe.ok() ? std::string() : probe.error().message));
	out.probe = std::make_unique<lg::SoundAreaProbe>(std::move(*probe));
	return out;
}

AreasFixture *areas_fixture() {
	static std::unique_ptr<AreasFixture> f;
	static bool tried = false;
	if (tried) {
		if (f == nullptr) {
			bf3::test::skip_install_case("no BF3 install found");
		}
		return f.get();
	}
	tried = true;
	auto made = std::make_unique<AreasFixture>();
	if (!made->reader.locate({})) {
		bf3::test::skip_install_case("no BF3 install found");
		return nullptr;
	}
	made->before = made->reader.snapshot();
	Result<std::shared_ptr<Install>> install = Install::open(made->reader);
	REQUIRE_MESSAGE(install.ok(), (install.ok() ? std::string() : install.error().message));
	made->install = *install;
	made->metro = area_level(made->install, "MP_Subway");
	made->seine = area_level(made->install, "MP_011");
	made->m16 = patch_with_bank(*made->install, *made->metro.level, kM16);
	f = std::move(made);
	return f.get();
}

size_t mixer_index(const gp::SoundAreaData &p_data, const char *p_name) {
	for (size_t m = 0; m < p_data.mixers.size(); ++m) {
		if (p_data.mixers[m].name == p_name) {
			return m;
		}
	}
	FAIL("no mixer ", p_name);
	return 0;
}

std::optional<float> logic_number(const std::optional<gp::LogicValue> &p_v) {
	if (!p_v || p_v->kind != gp::LogicValue::Kind::Float) {
		return std::nullopt;
	}
	return float(p_v->f);
}

float area_type_formula(std::span<const float> p_inputs, const AreaLevel &p_level) {
	const gp::SoundAreaData &data = p_level.probe->natives().data();
	const ca::MixerAsset &asset = data.mixers[mixer_index(data, kAreaTypeMixer)];
	float best = kOpenFieldFloor;
	int index = 0;
	for (size_t k = 0; k < kAreaWeights.size(); ++k) {
		const std::optional<size_t> in = asset.input_of(kAreaWeights[k].input);
		REQUIRE(in.has_value());
		const float v = p_inputs[*in] * kAreaWeights[k].weight;
		if (v > best) {
			best = v;
			index = int(k + 1);
		}
	}
	return float(index);
}

std::vector<float> oracle_inputs(const AreaLevel &p_level) {
	const lg::SoundAreaNatives &n = p_level.probe->natives();
	const lg::LogicRuntime &rt = p_level.probe->runtime();
	const gp::LogicGraph &g = *p_level.logic->graph;
	const gp::SoundAreaData &data = n.data();
	const size_t m = mixer_index(data, kAreaTypeMixer);
	const ca::MixerAsset &asset = data.mixers[m];
	std::vector<std::vector<float>> contributions(asset.inputs.size());
	for (const gp::MixerEntityDef &e : data.mixer_entities) {
		if (e.mixer != m) {
			continue;
		}
		for (const gp::LogicEdge &edge : g.property_edges()) {
			const std::optional<size_t> in =
					edge.target == e.node ? asset.input_of(uint32_t(edge.target_port)) : std::nullopt;
			const std::optional<float> v = in ? logic_number(rt.output(edge.source, edge.source_port)) : std::nullopt;
			if (!v) {
				continue;
			}
			contributions[*in].push_back(*v);
			if (g.nodes()[edge.source].type != gp::LogicTypeId::MathOp) {
				continue;
			}
			float sum = 0.0f;
			for (const gp::LogicEdge &into : g.property_edges()) {
				if (into.target == edge.source) {
					sum += logic_number(rt.output(into.source, into.source_port)).value_or(0.0f);
				}
			}
			CHECK_MESSAGE(*v == doctest::Approx(sum).epsilon(1e-5), "MathOp ", edge.source, " is ", *v,
					", the sum of its inputs is ", sum);
		}
	}
	std::vector<float> out(asset.inputs.size());
	for (size_t i = 0; i < out.size(); ++i) {
		out[i] = asset.inputs[i].default_value;
		for (size_t c = 0; c < contributions[i].size(); ++c) {
			out[i] = c == 0 ? contributions[i][c] : std::max(out[i], contributions[i][c]);
		}
	}
	return out;
}

struct IrPoint {
	const char *name;
	bf3::core::Vec3 feet;
	const char *impulse;
	float amplitude;
};

void check_ir_points(const AreaLevel &p_level, const char *p_level_name, std::span<const IrPoint> p_points) {
	Result<lg::IrReverbNatives> natives = lg::IrReverbNatives::create(p_level.logic->world, p_level.logic->graph);
	REQUIRE_MESSAGE(natives.ok(), (natives.ok() ? std::string() : natives.error().message));
	const lg::IrReverbNativeStats &stats = natives->stats();
	MESSAGE(std::string(p_level_name), ": ", stats.zones, " IrReverb zones, ", stats.without_impulse,
			" without an impulse response, ", stats.unfed, " with no Volume source");
	CHECK(stats.zones > 0);
	CHECK(stats.without_impulse == 0);
	CHECK(stats.unfed == 0);
	for (const lg::IrReverbDef &z : natives->zones()) {
		REQUIRE(z.sources.size() == 1);
		CHECK(p_level.logic->graph->nodes()[z.sources[0].node].type == gp::LogicTypeId::SoundArea);
		CHECK(z.sources[0].port == gp::kSoundAreaProximity);
		CHECK(z.gain_db <= 0.0f);
	}
	for (const IrPoint &p : p_points) {
		const std::string point_name = p.name;
		CAPTURE(point_name);
		REQUIRE(p_level.probe->at(bf3::core::Vec3{ p.feet.x, p.feet.y + kListenerLifts[1], p.feet.z }).ok());
		natives->update(p_level.probe->runtime());
		REQUIRE(natives->updated());
		std::map<std::string, float> loudest;
		for (size_t i = 0; i < natives->zones().size(); ++i) {
			float &a = loudest[name_tail(natives->zones()[i].impulse_name)];
			a = std::max(a, natives->values()[i].amplitude);
		}
		std::string best;
		float best_amplitude = 0.0f;
		std::string list;
		for (const auto &[name, a] : loudest) {
			list += " " + name + "=" + std::to_string(a);
			if (a > best_amplitude) {
				best = name;
				best_amplitude = a;
			}
		}
		MESSAGE(std::string(p_level_name), " ", point_name, ":", list);
		CHECK(best == p.impulse);
		CHECK(std::fabs(best_amplitude - p.amplitude) < 1e-5f);
	}
}

void check_points(const AreasFixture &p_f, const AreaLevel &p_level, const char *p_level_name,
		std::span<const AreaPoint> p_points) {
	lg::SoundAreaProbe &probe = *p_level.probe;
	for (const AreaPoint &p : p_points) {
		for (const float lift : kListenerLifts) {
			const bf3::core::Vec3 at{ p.feet.x, p.feet.y + lift, p.feet.z };
			const std::string level_name = p_level_name;
			const std::string point_name = p.name;
			CAPTURE(level_name);
			CAPTURE(point_name);
			CAPTURE(lift);
			REQUIRE(probe.at(at).ok());
			const std::vector<float> inputs = oracle_inputs(p_level);
			const gp::SoundAreaData &data = probe.natives().data();
			const std::span<const float> natives_inputs =
					probe.natives().mixer_inputs(mixer_index(data, kAreaTypeMixer));
			REQUIRE(natives_inputs.size() == inputs.size());
			for (size_t i = 0; i < inputs.size(); ++i) {
				CHECK(natives_inputs[i] == inputs[i]);
			}
			const float formula = area_type_formula(inputs, p_level);
			CHECK(formula == float(p.area_type));
			CHECK(probe.natives().area_type() == formula);
			MESSAGE(std::string(p_level_name), " ", std::string(p.name), " +", lift, " m: AreaType ",
					probe.natives().area_type());
		}
		Result<std::vector<std::string>> waves =
				ba::observe_area_waves(p_f.m16.program, p_f.m16.bank, ba::AudioTuning{}, float(p.area_type), kFire);
		REQUIRE_MESSAGE(waves.ok(), (waves.ok() ? std::string() : waves.error().message));
		std::string list;
		for (const std::string &w : *waves) {
			list += " " + w;
		}
		MESSAGE(std::string(p_level_name), " ", std::string(p.name), " AreaType ", p.area_type, " M16A3 Fire plays",
				list);
		CHECK_MESSAGE(list.find(std::string("/") + p.shellcasings) != std::string::npos, "want ",
				std::string(p.shellcasings));
		CHECK_MESSAGE(
				list.find(std::string("/") + p.reflections) != std::string::npos, "want ", std::string(p.reflections));
	}
}

struct BedPass {
	size_t sounding = 0;
	double energy = 0.0;
	float peak = 0.0f;
};

BedPass bed_pass(ba::MixerCore &r_mixer, ba::AreaBeds &r_beds, const lg::SoundAreaNatives &p_areas, uint32_t p_blocks) {
	BedPass out;
	std::array<float, 2 * ba::kBlockFrames> block{};
	std::array<ba::MixerCutEvent, 256> cuts;
	const ba::AudioTuning tuning;
	ba::ListenerState listener;
	listener.position = p_areas.listener();
	for (uint32_t b = 0; b < p_blocks; ++b) {
		r_beds.step(r_mixer, &p_areas, tuning, listener);
		REQUIRE(r_mixer.mix(block.data(), ba::kBlockFrames) == ba::kBlockFrames);
		for (float x : block) {
			REQUIRE(std::isfinite(x));
			out.energy += double(x) * x;
			out.peak = std::max(out.peak, std::fabs(x));
		}
		r_mixer.reclaim();
		for (size_t n = r_mixer.poll_cuts(cuts); n > 0; n = r_mixer.poll_cuts(cuts)) {
			for (size_t i = 0; i < n; ++i) {
				r_beds.on_cut(cuts[i]);
			}
		}
	}
	for (const ba::AreaBed &bed : r_beds.beds()) {
		out.sounding += bed.handle != ba::kNoInstance ? 1u : 0u;
	}
	return out;
}

void check_beds(const AreasFixture &p_f, const AreaLevel &p_level, const char *p_level_name,
		std::span<const AreaPoint> p_points, size_t p_with_sound, size_t p_sounds) {
	lg::SoundAreaProbe &probe = *p_level.probe;
	const gp::SoundAreaData &data = probe.natives().data();
	Result<std::shared_ptr<const ba::AreaBedAssets>> assets = ba::load_area_beds(*p_f.install, *p_level.level, data, 4);
	REQUIRE_MESSAGE(assets.ok(), (assets.ok() ? std::string() : assets.error().message));
	const ba::AreaBedAssets &a = **assets;
	for (const std::string &e : a.errors) {
		MESSAGE(e);
	}
	MESSAGE(std::string(p_level_name), ": ", a.areas_with_sound, " of ", a.areas, " areas have a bed, ",
			a.sounds.size(), " sounds, ", a.bank->stats().resident_waves, " resident waves, ",
			double(a.bank->stats().resident_bytes) / double(1 << 20), " MiB");
	CHECK(a.failures == 0);
	CHECK(a.waves_missing == 0);
	CHECK(a.areas_with_sound == p_with_sound);
	CHECK(a.sounds.size() == p_sounds);
	for (const ba::AreaBedSound &s : a.sounds) {
		CAPTURE(s.program->name);
		CHECK(std::any_of(s.program->nodes.begin(), s.program->nodes.end(),
				[](const ca::SoundNode &n) { return n.type == ca::SoundNodeType::DivisibleLoopPlayer; }));
		CHECK(s.program->is_looping);
		CHECK(std::any_of(s.program->inputs.begin(), s.program->inputs.end(),
				[](const ca::SoundInput &in) { return in.name_hash == ba::kHashBedAmplitude && !in.event; }));
		CHECK(s.amplitude > 0.0f);
	}
	std::vector<std::shared_ptr<const ca::SoundProgram>> programs;
	for (const ba::AreaBedSound &s : a.sounds) {
		programs.push_back(s.program);
	}
	const ba::MixerA3Assets a3 = ba::load_mixer_a3(p_level.level->db(), programs);
	REQUIRE(a3.hdr.has_value());
	CHECK(a3.skipped_patches == 0);
	ba::MixerConfig mc;
	mc.max_instances = 256;
	ba::apply_mixer_a3(a3, mc);
	ba::MixerCore mixer(mc);
	mixer.record_cuts(true);
	ba::AreaBeds beds;
	beds.set_assets(*assets);
	size_t points_sounding = 0;
	for (const AreaPoint &p : p_points) {
		const std::string point_name = p.name;
		CAPTURE(point_name);
		REQUIRE(probe.at(bf3::core::Vec3{ p.feet.x, p.feet.y + kListenerLifts[1], p.feet.z }).ok());
		const BedPass pass = bed_pass(mixer, beds, probe.natives(), 94);
		size_t want = 0;
		for (const ba::AreaBed &bed : beds.beds()) {
			const lg::SoundAreaValue &v = probe.natives().areas()[bed.area];
			const float proximity = v.published ? v.proximity : 0.0f;
			CAPTURE(bed.area);
			CHECK((bed.handle != ba::kNoInstance) == (proximity > 0.0f));
			CHECK(bed.amplitude == proximity * a.sounds[bed.sound].amplitude);
			want += proximity > 0.0f ? 1u : 0u;
		}
		CHECK(pass.sounding == want);
		CHECK(mixer.stats().active_instances.load() == want);
		points_sounding += want > 0 ? 1u : 0u;
		MESSAGE(std::string(p_level_name), " ", point_name, ": ", want, " beds sound, peak ", pass.peak, ", rms ",
				std::sqrt(pass.energy / (94.0 * 2.0 * ba::kBlockFrames)));
		if (want > 0) {
			CHECK(pass.energy > 0.0);
		}
		CHECK(pass.peak < 1.0f);
	}
	CHECK(points_sounding > 0);
	CHECK(beds.stats().ended == 0);
	CHECK(beds.stats().create_failures == 0);
	CHECK(beds.stats().push_failures == 0);

	ba::AreaBeds joiner;
	joiner.set_assets(*assets);
	ba::MixerCore fresh(mc);
	fresh.record_cuts(true);
	(void)bed_pass(fresh, joiner, probe.natives(), 1);
	for (size_t i = 0; i < joiner.beds().size(); ++i) {
		CHECK((joiner.beds()[i].handle != ba::kNoInstance) == (beds.beds()[i].handle != ba::kNoInstance));
	}
}

}

TEST_SUITE("audio-areas") {
	TEST_CASE("census: shaped areas, mixer assets and mixer entities on Metro and Seine TDM") {
		AreasFixture *f = areas_fixture();
		const lg::SoundAreaNativeStats &metro = f->metro.probe->natives().stats();
		const lg::SoundAreaNativeStats &seine = f->seine.probe->natives().stats();
		MESSAGE("Metro: ", metro.areas, " areas, ", metro.unshaped, " unshaped, ", metro.mixers, " mixers, ",
				metro.mixer_entities, " mixer entities");
		MESSAGE("Seine: ", seine.areas, " areas, ", seine.unshaped, " unshaped, ", seine.mixers, " mixers, ",
				seine.mixer_entities, " mixer entities");
		CHECK(metro.areas == 65);
		CHECK(metro.unshaped == 0);
		CHECK(metro.mixers == 2);
		CHECK(metro.mixer_entities == 23);
		CHECK(seine.areas == 151);
		CHECK(seine.unshaped == 1);
		CHECK(seine.mixers == 2);
		CHECK(seine.mixer_entities == 66);
		for (const AreaLevel *l : { &f->metro, &f->seine }) {
			const gp::SoundAreaData &d = l->probe->natives().data();
			CHECK(d.open_paths == 0);
			CHECK(d.curved_paths == 0);
			CHECK(d.tilted_normals == 0);
			CHECK(d.mixers_without_asset == 0);
		}
		check_unchanged_snapshot(f->before, f->reader);
	}

	TEST_CASE("areatype_mixer: inputs weighted by the data's Multiply constants, arg-max against 0.7 open field") {
		AreasFixture *f = areas_fixture();
		const gp::SoundAreaData &data = f->metro.probe->natives().data();
		const ca::MixerAsset &asset = data.mixers[mixer_index(data, kAreaTypeMixer)];
		REQUIRE(asset.inputs.size() == kAreaWeights.size());
		REQUIRE(asset.outputs.size() == 1);
		CHECK(asset.outputs[0].name_hash == lg::kMixerAreaType);
		const ca::MixerAssetNode *selector = nullptr;
		for (const ca::MixerAssetNode &n : asset.nodes) {
			if (n.kind == ca::MixerNodeKind::MinMaxValueSelector) {
				selector = &n;
			}
		}
		REQUIRE(selector != nullptr);
		REQUIRE(selector->entries_count == kAreaWeights.size() + 1);
		const std::span<const SoundPort> choices(
				asset.entries.data() + selector->entries_begin, selector->entries_count);
		CHECK_FALSE(choices[0].connected());
		CHECK(choices[0].constant == kOpenFieldFloor);
		CHECK(asset.outputs[0].value.reg == selector->out[0]);
		for (size_t k = 0; k < kAreaWeights.size(); ++k) {
			const std::string input_name = kAreaWeights[k].name;
			CAPTURE(input_name);
			const std::optional<size_t> in = asset.input_of(kAreaWeights[k].input);
			REQUIRE(in.has_value());
			CHECK(asset.inputs[*in].accumulate == ca::MixerAccumulate::Max);
			CHECK(asset.inputs[*in].default_value == 0.0f);
			const ca::MixerAssetNode *scale = nullptr;
			for (const ca::MixerAssetNode &n : asset.nodes) {
				if (n.kind == ca::MixerNodeKind::SimpleTransform && n.in[0].reg == asset.inputs[*in].out) {
					scale = &n;
				}
			}
			REQUIRE(scale != nullptr);
			CHECK(scale->option == uint8_t(SimpleTransformOp::Multiply));
			CHECK_FALSE(scale->in[1].connected());
			CHECK(scale->in[1].constant == kAreaWeights[k].weight);
			CHECK(choices[k + 1].reg == scale->out[0]);
		}
		for (const AreaLevel *l : { &f->metro, &f->seine }) {
			const gp::SoundAreaData &d = l->probe->natives().data();
			const ca::MixerAsset &other = d.mixers[mixer_index(d, kAreaTypeMixer)];
			CHECK(other.partition == asset.partition);
			CHECK(other.nodes.size() == asset.nodes.size());
		}
	}

	TEST_CASE("fixed points: Metro TDM garage, street, open ground, room; Seine TDM room, open ground, alley") {
		AreasFixture *f = areas_fixture();
		check_points(*f, f->metro, "Metro", kMetroPoints);
		check_points(*f, f->seine, "Seine", kSeinePoints);
		check_unchanged_snapshot(f->before, f->reader);
	}

	TEST_CASE("IrReverb zones: each fed by its SoundArea's Proximity; the loudest impulse response at fixed points") {
		AreasFixture *f = areas_fixture();
		const std::array<IrPoint, 4> metro{ {
				{ "garage", kMetroPoints[0].feet, "IR_Indoor_Garage", 0.0562341f },
				{ "street", kMetroPoints[1].feet, "", 0.0f },
				{ "open ground", kMetroPoints[2].feet, "", 0.0f },
				{ "room", kMetroPoints[3].feet, "IR_Indoor_Big_Room", 0.1f },
		} };
		const std::array<IrPoint, 3> seine{ {
				{ "room", kSeinePoints[0].feet, "IR_Indoor_Big_Room", 0.200951f },
				{ "open ground", kSeinePoints[1].feet, "", 0.0f },
				{ "alley", kSeinePoints[2].feet, "IR_Outdoor_Alley", 0.177828f },
		} };
		check_ir_points(f->metro, "Metro", metro);
		check_ir_points(f->seine, "Seine", seine);
		check_unchanged_snapshot(f->before, f->reader);
	}

	TEST_CASE("the M16A3's ReverbSend feeds the Reverb bus") {
		AreasFixture *f = areas_fixture();
		auto inst = instance(f->m16.program, f->m16.bank, 0x5eed);
		inst->set_parameter(kEnableStep, 1.0f);
		place(*inst, 10.0f);
		Buses buses;
		inst->post_event(kFire, 0);
		double reverb = 0.0, direct = 0.0;
		for (uint64_t frame = 0; frame < 48000; frame += 512) {
			buses.block(*inst, frame);
			for (size_t b = 0; b < size_t(MasterBus::Unknown); ++b) {
				for (size_t c = 0; c < 2; ++c) {
					for (size_t i = 0; i < 512; ++i) {
						const double x = buses.b.channels[b][c][i];
						(b == size_t(MasterBus::Reverb) ? reverb : direct) += x * x;
					}
				}
			}
		}
		MESSAGE("M16A3 Fire at 10 m: Reverb bus energy ", reverb, ", the other buses ", direct, ", ratio ",
				10.0 * std::log10(reverb / direct), " dB");
		CHECK(reverb > 0.0);
		CHECK(reverb < direct);
	}

	TEST_CASE("beds: each SoundArea's Sound loops at the area's proximity, from the listener alone") {
		CHECK(bf3::core::ebx_name_hash("Amplitude") == ba::kHashBedAmplitude);
		AreasFixture *f = areas_fixture();
		check_beds(*f, f->metro, "Metro", kMetroPoints, 54, 24);
		check_beds(*f, f->seine, "Seine", kSeinePoints, 133, 22);
		check_unchanged_snapshot(f->before, f->reader);
	}

	TEST_CASE("prism: Height rises from the lowest point, the volume the look's areas measure") {
		const std::array<Vec3, 4> uneven{ Vec3{ 0, 0, 0 }, Vec3{ 10, 2, 0 }, Vec3{ 10, 2, 10 }, Vec3{ 0, 0, 10 } };
		gp::AreaDef a;
		a.shape = gp::AreaVolume::prism(uneven, Vec3{ 0, 1, 0 }, 5.0f);
		a.curve = gp::AreaFadeCurve::LinearAmplitude;
		a.fade_width = 4.0f;
		CHECK(a.proximity(Vec3{ 5, 4, 5 }, 1.0f) == 1.0f);
		CHECK(a.proximity(Vec3{ 5, 7, 5 }, 1.0f) == doctest::Approx(0.5f));
		CHECK(a.proximity(Vec3{ 5, -2, 5 }, 1.0f) == doctest::Approx(0.5f));
		CHECK(a.proximity(Vec3{ 12, 4, 5 }, 1.0f) == doctest::Approx(0.5f));
		CHECK(a.proximity(Vec3{ 5, 4, 5 }, 0.5f) == 0.5f);
	}
}

namespace {

struct CensusImpulse {
	const char *name;
	uint32_t frames;
	size_t bytes;
	float peak;
	double energy[2];
};

constexpr std::array<CensusImpulse, 17> kCensusImpulses{ {
		{ "ir_indoor_big_room", 30327, 108528, 0.592708f, { 10.715367, 9.878445 } },
		{ "ir_indoor_factory_hall_02", 58080, 206160, 0.791582f, { 12.729421, 12.698075 } },
		{ "ir_indoor_factory_hall_03", 95680, 339952, 0.652060f, { 49.144493, 41.763697 } },
		{ "ir_indoor_factory_hall_04", 54132, 191696, 0.754006f, { 11.415291, 11.186657 } },
		{ "ir_indoor_garage", 47153, 170000, 0.480332f, { 8.303995, 9.195576 } },
		{ "ir_indoor_small_room", 17887, 65136, 0.753904f, { 12.495633, 13.332268 } },
		{ "ir_indoor_xp_large_room_ 03", 47220, 170000, 0.744115f, { 282.969618, 260.526656 } },
		{ "ir_indoor_xp_medium_room_ 01", 40983, 148304, 0.916846f, { 221.993944, 220.263110 } },
		{ "ir_indoor_xp_medium_room_ 04", 28116, 101296, 0.878538f, { 29.430207, 37.778472 } },
		{ "ir_indoor_xp_small_room_ 03", 24246, 86832, 0.792024f, { 109.893714, 116.514422 } },
		{ "ir_indoor_xp_small_room_ 04", 25542, 90448, 0.818196f, { 24.550282, 24.399287 } },
		{ "ir_outdoor_alley", 24508, 86832, 0.163687f, { 1.124867, 1.211780 } },
		{ "ir_outdoor_downtown", 33172, 119376, 0.231001f, { 1.776709, 2.270255 } },
		{ "ir_outdoor_forest_big", 47355, 170000, 0.372319f, { 1.666720, 2.438262 } },
		{ "ir_outdoor_forest_small", 33172, 119376, 0.231001f, { 1.776709, 2.270255 } },
		{ "ir_outdoor_openfield", 24780, 90448, 0.172657f, { 0.321390, 0.582716 } },
		{ "ir_outdoor_townsquare", 30485, 108528, 0.286086f, { 4.280326, 3.073948 } },
} };

struct IrFixture {
	InstallReader reader;
	InstallSnapshot before;
	std::shared_ptr<Install> install;
	std::unique_ptr<EbxLibrary> all_mp;
	std::vector<LibraryImpulse> census;
};

IrFixture *ir_fixture() {
	static std::unique_ptr<IrFixture> f;
	static bool tried = false;
	if (!tried) {
		tried = true;
		auto made = std::make_unique<IrFixture>();
		if (made->reader.locate({})) {
			made->before = made->reader.snapshot();
			Result<std::shared_ptr<Install>> install = Install::open(made->reader);
			REQUIRE_MESSAGE(install.ok(), (install.ok() ? std::string() : install.error().message));
			made->install = *install;
			Result<std::unique_ptr<EbxLibrary>> lib =
					EbxLibrary::open(made->install, expand_superbundles(*made->install, "@all-mp"));
			REQUIRE_MESSAGE(lib.ok(), (lib.ok() ? std::string() : lib.error().message));
			made->all_mp = std::move(*lib);
			(void)made->all_mp->load_all();
			made->census = read_library_impulses(*made->all_mp);
			f = std::move(made);
		}
	}
	if (f == nullptr) {
		bf3::test::skip_install_case("no BF3 install found");
	}
	return f.get();
}

const ImpulseResponse *census_impulse(const IrFixture &p_f, std::string_view p_tail) {
	for (const LibraryImpulse &e : p_f.census) {
		if (name_tail(e.name) == p_tail && e.ir) {
			return &*e.ir;
		}
	}
	return nullptr;
}

}

TEST_SUITE("audio-ir") {
	TEST_CASE("the 17 census impulse responses decode to the header's frames, 48 kHz stereo, peaks and energies held") {
		IrFixture *f = ir_fixture();
		REQUIRE(f->census.size() == kCensusImpulses.size());
		for (const LibraryImpulse &e : f->census) {
			REQUIRE_MESSAGE(e.ir.ok(), e.name, ": ", (e.ir.ok() ? std::string() : e.ir.error().message));
		}
		for (const CensusImpulse &want : kCensusImpulses) {
			const ImpulseResponse *ir = census_impulse(*f, want.name);
			REQUIRE_MESSAGE(ir != nullptr, want.name);
			INFO(want.name);
			CHECK(ir->header.version == 1);
			CHECK(ir->channels == 2);
			CHECK(ir->rate == 48000);
			CHECK(ir->header.block == 1024);
			CHECK(ir->header.bins == 448);
			CHECK(ir->header.bin_values == 896);
			CHECK(ir->frames == want.frames);
			CHECK(ir->header.frames == want.frames);
			CHECK(ir->header.chunk_bytes() == want.bytes);
			CHECK(want.bytes == kIrfHeaderBytes + size_t((want.frames + 1023) / 1024) * 3616);
			CHECK(ir->samples.size() == size_t(2) * want.frames);
			float peak = 0.0f;
			for (uint32_t c = 0; c < 2; ++c) {
				double energy = 0.0;
				for (const float x : ir->channel(c)) {
					peak = std::max(peak, std::fabs(x));
					energy += double(x) * double(x);
				}
				CHECK(std::fabs(energy - want.energy[c]) < 1e-4 * std::max(1.0, want.energy[c]));
			}
			CHECK(std::fabs(peak - want.peak) < 1e-5f);
		}
		check_unchanged_snapshot(f->before, f->reader);
	}

	TEST_CASE("every send to the Reverb bus in the census patches is an output's ReverbSend") {
		IrFixture *f = ir_fixture();
		size_t patches = 0, compiled = 0, reverb_sends = 0, owned = 0;
		std::vector<std::string> unowned;
		for (const EbxLibrary::Entry &e : f->all_mp->entries()) {
			if (e.partition->primary().type_name() != "SoundPatchAsset") {
				continue;
			}
			++patches;
			CompileOptions options;
			options.allow_unimplemented = true;
			gameplay::WorkBudget budget;
			Result<SoundProgram> prog = compile_sound_patch(*f->all_mp, *e.partition, options, budget);
			if (!prog) {
				continue;
			}
			++compiled;
			for (size_t g = 0; g < prog->plugins.size(); ++g) {
				const SoundVoicePlugin &pl = prog->plugins[g];
				if ((pl.id != fourcc("Sen0") && pl.id != fourcc("Rou0")) || pl.connection == kNoRegister) {
					continue;
				}
				const SoundConnection &c = prog->connections[pl.connection];
				if (!c.to_bus || c.bus != MasterBus::Reverb) {
					continue;
				}
				++reverb_sends;
				const bool mine = std::any_of(prog->outputs.begin(), prog->outputs.end(), [&](const SoundOutput &o) {
					return o.reverb_send_plugin.valid() &&
							prog->voices[o.reverb_send_plugin.voice].plugins_begin + o.reverb_send_plugin.plugin == g;
				});
				owned += mine ? 1 : 0;
				if (!mine && unowned.size() < 8) {
					unowned.push_back(std::string(e.name));
				}
			}
		}
		MESSAGE("@all-mp: ", patches, " patches, ", compiled, " compiled, ", reverb_sends, " sends to the Reverb bus, ",
				owned, " of them an output's ReverbSend");
		CHECK(compiled == patches);
		CHECK(reverb_sends > 0);
		CHECK_MESSAGE(owned == reverb_sends, (unowned.empty() ? std::string() : unowned.front()));
		check_unchanged_snapshot(f->before, f->reader);
	}

	TEST_CASE("every impulse response on Metro and Seine TDM decodes and equals its census decode") {
		IrFixture *f = ir_fixture();
		for (const char *level_name : { "MP_Subway", "MP_011" }) {
			INFO(level_name);
			Result<std::unique_ptr<level::LoadedLevel>> lvl =
					level::load_level(f->install, level_name, "TeamDeathMatch0");
			REQUIRE_MESSAGE(lvl.ok(), (lvl.ok() ? std::string() : lvl.error().message));
			const EbxDb &db = (*lvl)->db();
			size_t count = 0;
			for (size_t i = 0; i < db.size(); ++i) {
				const EbxInstance primary = db.partition_at(i).primary();
				if (!primary.is_a("ImpulseResponseAsset")) {
					continue;
				}
				++count;
				INFO(db.name_at(i));
				Result<ImpulseResponse> ir = read_impulse_response(primary, (*lvl)->mount());
				REQUIRE_MESSAGE(ir.ok(), (ir.ok() ? std::string() : ir.error().message));
				CHECK(ir->frames == ir->header.frames);
				CHECK(ir->samples.size() == size_t(ir->channels) * ir->header.frames);
				const ImpulseResponse *census = census_impulse(*f, name_tail(db.name_at(i)));
				REQUIRE(census != nullptr);
				CHECK(census->frames == ir->frames);
				CHECK(census->samples == ir->samples);
			}
			MESSAGE(std::string(level_name), ": ", count, " impulse responses");
			CHECK(count > 0);
			ba::ImpulseBankLoad load;
			const auto started = std::chrono::steady_clock::now();
			Result<ba::ImpulseBank> bank = ba::load_impulse_bank(db, (*lvl)->mount(), 2.0f, 48000, &load);
			MESSAGE(std::string(level_name), ": the impulse bank loads in ", ms_since(started), " ms");
			REQUIRE_MESSAGE(bank.ok(), (bank.ok() ? std::string() : bank.error().message));
			CHECK_MESSAGE(load.failed == 0, load.notes);
			CHECK(load.assets == count);
			CHECK(bank->impulses.size() == count);
			CHECK(bank->max_partitions == 188);
		}
		check_unchanged_snapshot(f->before, f->reader);
	}
}

namespace {

namespace ssp = bf3::core::gameplay::soldier_sound_port;

std::map<std::string, float> named_sound_ids(const EbxResolver &p_db, std::string_view p_level) {
	const std::optional<std::string> grid = gp::MaterialGrid::grid_of_level(p_db, p_level);
	REQUIRE(grid.has_value());
	Result<gp::MaterialGrid> g = gp::MaterialGrid::load(p_db, *grid);
	REQUIRE_MESSAGE(g.ok(), (g.ok() ? std::string() : g.error().message));
	Result<gp::MaterialSounds> s = gp::read_material_sounds(p_db, *grid);
	REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
	CHECK(s->by_material.size() == g->material_names().size());
	std::map<std::string, float> out;
	for (size_t i = 0; i < s->by_material.size() && i < 256; ++i) {
		if (const std::optional<float> id = s->sound_id(uint8_t(i)); id && out.count(g->material_names()[i]) == 0) {
			out.emplace(g->material_names()[i], *id);
		}
	}
	MESSAGE(p_level, ": ", s->rows, " grid rows, ", s->rows_with_sound, " with a MaterialPropertySoundData, ",
			out.size(), " named materials with a MaterialSoundId");
	return out;
}

struct StepPatch {
	std::shared_ptr<const SoundProgram> program;
	std::shared_ptr<const WaveBank> bank;
	size_t missing = 0;
};

StepPatch step_patch(const Install &p_install, const level::LoadedLevel &p_level, const std::string &p_patch) {
	StepPatch out;
	Result<std::shared_ptr<const SoundProgram>> prog = ba::compile_patch(p_level.db(), p_patch);
	REQUIRE_MESSAGE(prog.ok(), (prog.ok() ? std::string() : prog.error().message));
	out.program = *prog;
	Result<std::vector<SoundWaveInfo>> waves = ba::read_program_waves(
			p_level.db(), std::span<const std::shared_ptr<const SoundProgram>>(&out.program, 1), &out.missing);
	REQUIRE(waves.ok());
	Result<std::shared_ptr<const WaveBank>> bank =
			WaveBank::load(p_install, p_level.mount(), *waves, WaveBankOptions{});
	REQUIRE_MESSAGE(bank.ok(), (bank.ok() ? std::string() : bank.error().message));
	out.bank = *bank;
	return out;
}

struct SteppedWaves {
	std::set<std::string> names;
	float peak = 0.0f;
};

SteppedWaves stepped(const StepPatch &p_patch, uint32_t p_speed_input, float p_material, float p_speed,
		uint32_t p_event, float p_first_person) {
	Result<std::unique_ptr<ba::PatchInstance>> made =
			ba::PatchInstance::create(p_patch.program, p_patch.bank, ba::AudioTuning{}, 7, ba::kMixRate);
	REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
	ba::PatchInstance &inst = **made;
	ba::SamplerTrace trace;
	trace.entries.resize(4096);
	inst.set_sampler_trace(&trace);
	inst.set_parameter(uint32_t(ssp::kSoundMaterialId), p_material);
	inst.set_parameter(uint32_t(ssp::kPose), 0.0f);
	inst.set_parameter(uint32_t(ssp::kIsFirstPerson), p_first_person);
	inst.set_parameter(p_speed_input, p_speed);
	ba::EmitterState emitter;
	emitter.position = ba::Vec3{ 0.0f, 0.0f, 2.0f };
	inst.set_geometry(emitter, ba::ListenerState{});
	Buses b;
	if (p_patch.program->start_event != 0) {
		inst.post_event(p_patch.program->start_event, 0);
	}
	if (p_event != 0) {
		inst.post_event(p_event, 0);
	}
	SteppedWaves out;
	for (uint32_t block = 0; block < 96; ++block) {
		b.block(inst, uint64_t(block) * ba::kBlockFrames);
		for (const float v : b.storage) {
			out.peak = std::max(out.peak, std::fabs(v));
		}
	}
	std::set<std::string> &names = out.names;
	for (uint32_t i = 0; i < trace.count; ++i) {
		const SamplerTraceEntry &e = trace.entries[i];
		if (e.kind != SamplerTraceKind::Trigger && e.kind != SamplerTraceKind::Step) {
			continue;
		}
		for (const SoundWaveRef &w : p_patch.program->waves) {
			const std::optional<WaveId> id = p_patch.bank->find(w.partition);
			if (id && *id == e.wave) {
				names.insert(w.name);
			}
		}
	}
	return out;
}

std::set<std::string> stepped_waves(const StepPatch &p_patch, uint32_t p_speed_input, float p_material, float p_speed) {
	return stepped(p_patch, p_speed_input, p_material, p_speed, uint32_t(ssp::kFootPlantLeft), 0.0f).names;
}

std::set<std::string> material_waves(const std::set<std::string> &p_names) {
	std::set<std::string> out;
	for (const std::string &n : p_names) {
		if (n.rfind("sound/character/footsteps/", 0) == 0 && n.find("/indoor/") == std::string::npos &&
				n.find("/landing/") == std::string::npos && n.find("/scufflestep") == std::string::npos) {
			out.insert(n);
		}
	}
	return out;
}

void collect_fates(ba::MixerCore &r_mixer, std::vector<ba::MixerCutEvent> &r_cuts,
		std::map<ba::InstanceHandle, ba::MixerCutKind> &r_fates) {
	for (size_t n = r_mixer.poll_cuts(r_cuts); n > 0; n = r_mixer.poll_cuts(r_cuts)) {
		for (size_t i = 0; i < n; ++i) {
			const ba::MixerCutKind k = r_cuts[i].kind;
			if (k == ba::MixerCutKind::Finish || k == ba::MixerCutKind::Refused || k == ba::MixerCutKind::Kill ||
					k == ba::MixerCutKind::Cull || k == ba::MixerCutKind::Join) {
				r_fates[r_cuts[i].handle] = k;
			}
		}
	}
}

}

TEST_SUITE("audio-footsteps") {
	TEST_CASE("Metro and Caspian TDM: each physics material's MaterialSoundId through the grid's MaterialIndexMap and "
			  "MaterialProperties") {
		Fixture *f = need_install();
		const std::map<std::string, float> metro = named_sound_ids(f->metro->db(), f->metro->root_name);
		const std::map<std::string, float> want_metro{ { "Default", 0.0f }, { "Brick", 1.0f }, { "Metal", 5.0f },
			{ "Concrete", 1.0f }, { "Glass", 1.0f }, { "Gravel", 4.0f }, { "Sand", 7.0f }, { "Wood", 9.0f },
			{ "Cloth", 12.0f }, { "Grass", 2.0f }, { "Water", 8.0f }, { "Foliage", 2.0f }, { "Forest", 10.0f },
			{ "Dirt", 0.0f } };
		for (const auto &[name, id] : want_metro) {
			CAPTURE(name);
			REQUIRE(metro.count(name) == 1);
			CHECK(metro.at(name) == id);
		}
		CHECK(metro.count("Bullet") == 0);
		CHECK(metro.count("Head") == 0);
		const std::map<std::string, float> caspian = named_sound_ids(*f->all_mp, "levels/mp_007/mp_007");
		std::set<float> caspian_ids;
		std::string line;
		for (const auto &[name, id] : caspian) {
			caspian_ids.insert(id);
			line += " " + name + "=" + std::to_string(int(id));
		}
		MESSAGE("Caspian:", line);
		REQUIRE(caspian.count("Water") == 1);
		CHECK(caspian.at("Water") == 8.0f);
		CHECK(caspian.at("Grass") == 2.0f);
		CHECK(caspian.at("Concrete") == 1.0f);
		CHECK(caspian_ids == std::set<float>{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12 });
		check_unchanged(*f);
	}

	TEST_CASE("mpsoldier: SoldierSoundComponentData thresholds and periods, the footsteps' OnStart/OnStop compares and "
			  "speed input, SoldierSoundData") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
		CHECK(d->footsteps == "sound/character/soldier_movement_footsteps");
		CHECK(d->walk_velocity_threshold == 1.0f);
		CHECK(d->run_velocity_threshold == 5.5f);
		CHECK(d->walk_period == 0.3f);
		CHECK(d->run_period == 0.2f);
		CHECK(d->start_above == 0.012f);
		CHECK(d->stop_at_or_below == 0.01f);
		CHECK(d->speed_scale == 50.0f);
		CHECK(d->speed_input == 258270452u);
		CHECK(d->bullet_impact == "sound/bullet_craft/bullet_impacts/bullet_impact_1pplayer");
		CHECK(d->movement == "sound/character/soldier_movement_sounds_mp");
		CHECK(d->death == "sound/character/death_screams/us/death_screams_us");
		CHECK(d->local_player_closes_period);
		std::map<int32_t, uint32_t> ant;
		for (const gp::SoldierAntStep &a : d->ant_steps) {
			ant.emplace(a.tag, a.event);
		}
		CHECK(d->ant_steps.size() == 4);
		CHECK(ant ==
				std::map<int32_t, uint32_t>{ { -35609206, 2672540575u }, { -1008111485, 623859716u },
						{ 339947722, 2300644978u }, { 409850175, 2937376969u } });
		const StepPatch steps = step_patch(*f->install, *f->metro, d->footsteps);
		const ba::FootstepParams p = ba::footstep_params(*d, *steps.program);
		MESSAGE("footsteps: ", steps.program->outputs.size(), " outputs, audible to ", p.radius_m, " m, ",
				steps.missing, " waves not on Metro");
		CHECK(p.radius_m == doctest::Approx(46.8f).epsilon(0.01));
		for (const uint32_t h :
				{ uint32_t(ssp::kSoundMaterialId), uint32_t(ssp::kPose), uint32_t(ssp::kIsFirstPerson), d->speed_input,
						uint32_t(ssp::kFootPlantLeft), uint32_t(ssp::kFootPlantRight), uint32_t(ssp::kOnStart),
						uint32_t(ssp::kOnStop), uint32_t(ssp::kOnJump), uint32_t(ssp::kOnLand) }) {
			CAPTURE(h);
			CHECK(steps.program->input_register(h).has_value());
		}
		Result<std::shared_ptr<const SoundProgram>> hit = ba::compile_patch(f->metro->db(), d->bullet_impact);
		CHECK_MESSAGE(hit.ok(), (hit.ok() ? std::string() : hit.error().message));
	}

	TEST_CASE("the footsteps' WaveSwitchers: SoundMaterialId 8 steps on walk_water/run_water, 15 on glass, 1 on "
			  "sprint_tarmac") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const StepPatch steps = step_patch(*f->install, *f->metro, d->footsteps);
		const auto heard = [&](float p_id) {
			std::set<std::string> all;
			for (const float speed : { 2.0f, 7.0f }) {
				const std::set<std::string> w = material_waves(stepped_waves(steps, d->speed_input, p_id, speed));
				all.insert(w.begin(), w.end());
			}
			std::string line;
			for (const std::string &n : all) {
				line += " " + n;
			}
			MESSAGE("SoundMaterialId ", p_id, ":", line);
			return all;
		};
		const std::set<std::string> water = heard(8.0f);
		CHECK(water.count("sound/character/footsteps/water/walk_water_wave") == 1);
		CHECK(water.count("sound/character/footsteps/water/run_water_wave") == 1);
		for (const std::string &n : water) {
			CAPTURE(n);
			CHECK(n.find("/water/") != std::string::npos);
		}
		const std::set<std::string> glass = heard(15.0f);
		CHECK_FALSE(glass.empty());
		for (const std::string &n : glass) {
			CAPTURE(n);
			CHECK(n.find("/glass/") != std::string::npos);
		}
		const std::set<std::string> tarmac = heard(1.0f);
		CHECK(tarmac == std::set<std::string>{ "sound/character/footsteps/tarmac/sprint_tarmac_wave" });
	}

	TEST_CASE("FootstepDriver: the own soldier walks then sprints from concrete onto water, bots at 30 m and 60 m; "
			  "every step finishes") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const StepPatch steps = step_patch(*f->install, *f->metro, d->footsteps);
		const ba::FootstepParams p = ba::footstep_params(*d, *steps.program);
		ba::MixerConfig mc;
		mc.max_instances = 256;
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::OneShotPool pool(64);
		ba::FootstepDriver driver(mixer, steps.program, steps.bank, ba::AudioTuning{}, pool, p,
				[](const ba::Vec3 &p_feet) { return std::optional<float>(p_feet.x < 0.0f ? 1.0f : 8.0f); });
		std::vector<float> out(2 * 800);
		std::vector<ba::MixerCutEvent> cuts(256);
		std::array<ba::MixerFeedback, 128> fb;
		std::map<ba::InstanceHandle, ba::MixerCutKind> fates;
		std::array<size_t, 3> slot_steps{};
		size_t far_posts = 0;
		ba::Vec3 own{ -4.0f, 0.0f, 0.0f };
		const ba::ListenerState listener{};
		for (int frame = 0; frame < 300; ++frame) {
			const float speed = frame < 10 ? 0.0f : frame < 180 ? 2.0f : frame < 240 ? 7.0f : 0.0f;
			own.x += speed / 64.0f;
			std::array<ba::FootstepSoldier, 3> soldiers{};
			soldiers[0].slot = 0;
			soldiers[0].position = own;
			soldiers[0].velocity = ba::Vec3{ speed, 0.0f, 0.0f };
			soldiers[0].first_person = true;
			soldiers[1].slot = 1;
			soldiers[1].position = ba::Vec3{ -1.0f, 0.0f, 30.0f };
			soldiers[1].velocity = ba::Vec3{ 2.0f, 0.0f, 0.0f };
			soldiers[2].slot = 2;
			soldiers[2].position = ba::Vec3{ -1.0f, 0.0f, 60.0f };
			soldiers[2].velocity = ba::Vec3{ 2.0f, 0.0f, 0.0f };
			driver.step(soldiers, listener, 1.0 / 64.0, mixer.earliest_frame());
			for (const ba::FootstepPost &x : driver.last_posts()) {
				far_posts += x.slot == 2 ? 1u : 0u;
				if (x.event == ba::FootstepEvent::Left || x.event == ba::FootstepEvent::Right) {
					++slot_steps[std::min<size_t>(x.slot, 2)];
				}
			}
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_feedback(fb); n > 0; n = mixer.poll_feedback(fb)) {
				for (size_t i = 0; i < n; ++i) {
					if (fb[i].finished) {
						pool.on_finished(fb[i].handle);
					}
				}
			}
			pool.update(mixer);
			collect_fates(mixer, cuts, fates);
		}
		for (int tail = 0; tail < 180; ++tail) {
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_feedback(fb); n > 0; n = mixer.poll_feedback(fb)) {
				for (size_t i = 0; i < n; ++i) {
					if (fb[i].finished) {
						pool.on_finished(fb[i].handle);
					}
				}
			}
			pool.update(mixer);
			collect_fates(mixer, cuts, fates);
		}
		const ba::FootstepStats &st = driver.stats();
		const uint64_t all_steps =
				st.posts[size_t(ba::FootstepEvent::Left)] + st.posts[size_t(ba::FootstepEvent::Right)];
		size_t finished = 0, other = 0;
		for (const auto &[h, k] : fates) {
			const bool ok = k == ba::MixerCutKind::Finish || k == ba::MixerCutKind::Join;
			finished += ok ? 1u : 0u;
			other += ok ? 0u : 1u;
		}
		MESSAGE("footsteps: ", all_steps, " steps, ", slot_steps[0], " own, ", slot_steps[1], " from the bot at 30 m (",
				st.by_material[1], " posts on SoundMaterialId 1, ", st.by_material[8], " on 8), ",
				st.posts[size_t(ba::FootstepEvent::Start)], " starts, ", st.posts[size_t(ba::FootstepEvent::Stop)],
				" stops, ", st.joined, " joined, ", st.refused, " refused, farthest ", st.farthest_m,
				" m; fates: ", finished, " finished or joined, ", other, " other; peak ",
				mixer.stats().peak_instances.load(), " instances");
		CHECK(all_steps == slot_steps[0] + slot_steps[1]);
		CHECK(slot_steps[1] == 14);
		CHECK(slot_steps[0] >= 8 + 4);
		CHECK(st.by_material[1] > 0);
		CHECK(st.by_material[8] > 0);
		CHECK(st.posts[size_t(ba::FootstepEvent::Start)] == 1);
		CHECK(st.posts[size_t(ba::FootstepEvent::Stop)] == 1);
		CHECK(st.refused == 0);
		CHECK(st.no_ground == 0);
		CHECK(far_posts == 0);
		CHECK(st.farthest_m <= p.radius_m);
		CHECK(st.farthest_m >= 30.0f);
		CHECK(other == 0);
		CHECK(finished > 0);
		CHECK(mixer.stats().active_instances.load() == 0);
		CHECK(pool.live() == 0);
		check_unchanged(*f);
	}

	TEST_CASE("running: the own soldier's 1p animation steps post the footsteps' animation events and the period is "
			  "closed for the local player; clothes_vest_ru at 4.0 m/s, clothes_vest_sp at 6.5 m/s") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const StepPatch steps = step_patch(*f->install, *f->metro, d->footsteps);
		const ba::FootstepParams p = ba::footstep_params(*d, *steps.program);
		const std::optional<uint32_t> left = ba::animated_step_event(p, -35609206);
		const std::optional<uint32_t> right = ba::animated_step_event(p, -1008111485);
		REQUIRE(left.has_value());
		REQUIRE(right.has_value());
		CHECK(*left == 2672540575u);
		CHECK(*right == 623859716u);
		CHECK(p.local_player_closes_period);

		const auto has = [](const std::set<std::string> &p_names, std::string_view p_part) {
			return std::any_of(p_names.begin(), p_names.end(),
					[&](const std::string &n) { return n.find(p_part) != std::string::npos; });
		};
		std::map<int, SteppedWaves> heard;
		for (const float speed : { 4.0f, 6.5f }) {
			const SteppedWaves w = stepped(steps, d->speed_input, 1.0f, speed, *left, 1.0f);
			std::string line;
			for (const std::string &n : w.names) {
				line += " " + n;
			}
			MESSAGE("animation step at ", speed, " m/s on SoundMaterialId 1, 1p, peak ", w.peak, ":", line);
			heard[int(speed * 10.0f)] = w;
		}
		CHECK(heard[40].names.count("sound/character/footsteps/tarmac/sprint_tarmac_wave") == 1);
		CHECK(heard[65].names.count("sound/character/footsteps/tarmac/sprint_tarmac_wave") == 1);
		CHECK(has(heard[40].names, "clothing/clothes_vest_ru"));
		CHECK_FALSE(has(heard[40].names, "clothing/clothes_vest_sp"));
		CHECK(has(heard[65].names, "clothing/clothes_vest_sp"));
		CHECK_FALSE(has(heard[65].names, "clothing/clothes_vest_ru"));
		CHECK(heard[40].peak > heard[65].peak);

		ba::MixerConfig mc;
		mc.max_instances = 256;
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::OneShotPool pool(64);
		ba::FootstepDriver driver(mixer, steps.program, steps.bank, ba::AudioTuning{}, pool, p,
				[](const ba::Vec3 &) { return std::optional<float>(1.0f); });
		std::vector<float> out(2 * 800);
		std::vector<ba::MixerCutEvent> cuts(256);
		std::array<ba::MixerFeedback, 128> fb;
		std::map<ba::InstanceHandle, ba::MixerCutKind> fates;
		const ba::ListenerState listener{};
		size_t own_tags = 0, own_animated = 0, own_period = 0, bot_steps = 0;
		bool left_next = true;
		const auto drain = [&] {
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_feedback(fb); n > 0; n = mixer.poll_feedback(fb)) {
				for (size_t i = 0; i < n; ++i) {
					if (fb[i].finished) {
						pool.on_finished(fb[i].handle);
					}
				}
			}
			pool.update(mixer);
			collect_fates(mixer, cuts, fates);
		};
		for (int frame = 0; frame < 480; ++frame) {
			const bool sprint = frame >= 180;
			const bool animated = frame < 360;
			const int every = sprint ? 18 : 17;
			std::array<ba::FootstepSoldier, 2> soldiers{};
			soldiers[0].slot = 0;
			soldiers[0].velocity = ba::Vec3{ 0.0f, 0.0f, sprint ? 6.5f : 4.0f };
			soldiers[0].first_person = true;
			soldiers[0].local_player = true;
			soldiers[0].animated = animated;
			if (animated && frame % every == every - 1) {
				soldiers[0].tags[0] = left_next ? -35609206 : -1008111485;
				soldiers[0].tag_count = 1;
				left_next = !left_next;
				++own_tags;
			}
			soldiers[1].slot = 1;
			soldiers[1].position = ba::Vec3{ 0.0f, 0.0f, 20.0f };
			soldiers[1].velocity = ba::Vec3{ 6.5f, 0.0f, 0.0f };
			driver.step(soldiers, listener, 1.0 / 60.0, mixer.earliest_frame());
			for (const ba::FootstepPost &x : driver.last_posts()) {
				const bool step = x.event == ba::FootstepEvent::Left || x.event == ba::FootstepEvent::Right;
				if (x.slot == 0) {
					own_animated += x.event == ba::FootstepEvent::Animated ? 1u : 0u;
					own_period += step ? 1u : 0u;
					if (x.event == ba::FootstepEvent::Animated) {
						CHECK((x.hash == *left || x.hash == *right));
					}
				} else {
					bot_steps += step ? 1u : 0u;
					CHECK(x.event != ba::FootstepEvent::Animated);
				}
			}
			drain();
		}
		for (int tail = 0; tail < 180; ++tail) {
			drain();
		}
		const ba::FootstepStats &st = driver.stats();
		MESSAGE("own soldier: ", own_tags, " animation tags, ", own_animated, " animation steps, ", own_period,
				" period steps once the animation stops; the bot sprinting at 20 m: ", bot_steps,
				" period steps in 8 s; ", st.local_period, " own period steps started, ", st.refused, " refused");
		CHECK(own_animated == own_tags);
		CHECK(own_tags == 10 + 10);
		CHECK(own_period == 9);
		CHECK(st.local_period == own_period);
		CHECK(bot_steps == 36);
		CHECK(st.unknown_tags == 0);
		CHECK(st.refused == 0);
		size_t other = 0;
		for (const auto &[h, k] : fates) {
			other += k == ba::MixerCutKind::Finish || k == ba::MixerCutKind::Join ? 0u : 1u;
		}
		CHECK(other == 0);
		CHECK(pool.live() == 0);
		check_unchanged(*f);
	}

	TEST_CASE("movement: soldier_movement_sounds_mp breathes from 5.6 m/s in 1p, not at 4.0 or 5.5 m/s and not in 3p") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const auto has = [](const std::set<std::string> &p_names, std::string_view p_part) {
			return std::any_of(p_names.begin(), p_names.end(),
					[&](const std::string &n) { return n.find(p_part) != std::string::npos; });
		};
		const StepPatch moves = step_patch(*f->install, *f->metro, d->movement);
		CHECK(moves.program->start_event != 0);
		std::map<int, SteppedWaves> breath;
		for (const float speed : { 4.0f, 5.5f, 6.5f }) {
			for (const float person : { 0.0f, 1.0f }) {
				const SteppedWaves w = stepped(moves, uint32_t(ssp::kSpeed), 0.0f, speed, 0, person);
				std::string line;
				for (const std::string &n : w.names) {
					line += " " + n;
				}
				MESSAGE("movement at ", speed, " m/s, first person ", person, ", peak ", w.peak, ":", line);
				breath[int(speed * 10.0f) * 2 + int(person)] = w;
			}
		}
		CHECK_FALSE(has(breath[81].names, "/breathing/"));
		CHECK_FALSE(has(breath[111].names, "/breathing/"));
		CHECK(has(breath[131].names, "/breathing/"));
		CHECK(breath[131].peak > 0.0f);
		CHECK(breath[130].peak == 0.0f);
		check_unchanged(*f);
	}

	TEST_CASE("MovementFoley: one looping soldier_movement_sounds_mp for the own soldier, fed its speed; stopped on "
			  "death, it finishes") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const StepPatch moves = step_patch(*f->install, *f->metro, d->movement);
		ba::MixerConfig mc;
		mc.max_instances = 16;
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::MovementFoley foley(moves.program, moves.bank, ba::AudioTuning{});
		std::vector<float> out(2 * 800);
		std::vector<ba::MixerCutEvent> cuts(256);
		const ba::ListenerState listener{};
		const auto drain = [&] {
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_cuts(cuts); n > 0; n = mixer.poll_cuts(cuts)) {
				for (size_t i = 0; i < n; ++i) {
					foley.on_cut(cuts[i]);
				}
			}
		};
		double jog_energy = 0.0, sprint_energy = 0.0;
		for (int frame = 0; frame < 600; ++frame) {
			ba::FootstepSoldier own;
			own.slot = 3;
			own.local_player = true;
			own.first_person = true;
			own.velocity = ba::Vec3{ 0.0f, 0.0f, frame < 120 ? 4.0f : 6.5f };
			own.mode = frame >= 480 ? bf3::sim::MoveMode::Dead
					: frame == 300	? bf3::sim::MoveMode::Jumping
									: bf3::sim::MoveMode::OnGround;
			foley.step(mixer, &own, listener);
			drain();
			double e = 0.0;
			for (const float v : out) {
				e += double(v) * double(v);
			}
			if (frame < 120) {
				jog_energy += e;
			} else if (frame < 480) {
				sprint_energy += e;
			}
		}
		for (int tail = 0; tail < 600 && foley.stats().ended == 0; ++tail) {
			drain();
		}
		const ba::MovementFoleyStats &st = foley.stats();
		MESSAGE("movement foley: ", st.starts, " starts, ", st.updates, " speed updates, ", st.jumps, " jumps, ",
				st.stops, " stops, ", st.ended, " ended; energy jogging ", jog_energy, ", sprinting ", sprint_energy);
		CHECK(st.starts == 1);
		CHECK(st.updates == 1);
		CHECK(st.jumps == 1);
		CHECK(st.stops == 1);
		CHECK(st.push_failures == 0);
		CHECK(st.create_failures == 0);
		CHECK(foley.handle() == ba::kNoInstance);
		CHECK(jog_energy == 0.0);
		CHECK(sprint_energy > 0.0);
		CHECK(mixer.stats().active_instances.load() == 0);
		check_unchanged(*f);
	}

	TEST_CASE("BreathFoley: a breath hold's start plays the BreathControl patch's breathe-in and its stop the "
			  "breathe-out (notes R-C4 A2, A4 and R5-AU2 D6); nothing sounds before the hold") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		REQUIRE_FALSE(d->breath_control.empty());
		const StepPatch breath = step_patch(*f->install, *f->metro, d->breath_control);
		ba::MixerConfig mc;
		mc.max_instances = 16;
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::BreathFoley foley(breath.program, breath.bank, ba::AudioTuning{});
		std::vector<float> out(2 * 800);
		std::vector<ba::MixerCutEvent> cuts(256);
		const ba::ListenerState listener{};
		ba::FootstepSoldier own;
		own.slot = 3;
		own.local_player = true;
		own.first_person = true;
		std::array<double, 3> energy{};
		for (int frame = 0; frame < 360; ++frame) {
			ba::BreathEdges edges;
			edges.hold_started = frame == 60;
			edges.hold_stopped = frame == 200;
			foley.step(mixer, &own, listener, edges);
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_cuts(cuts); n > 0; n = mixer.poll_cuts(cuts)) {
				for (size_t i = 0; i < n; ++i) {
					foley.on_cut(cuts[i]);
				}
			}
			double e = 0.0;
			for (const float v : out) {
				e += double(v) * double(v);
			}
			energy[frame < 60 ? 0 : frame < 200 ? 1 : 2] += e;
		}
		const ba::BreathFoleyStats &st = foley.stats();
		MESSAGE("breath foley: ", st.starts, " starts, ", st.ins, " in, ", st.outs, " out, ", st.ended,
				" ended; energy before ", energy[0], ", holding ", energy[1], ", after ", energy[2]);
		CHECK(st.ins == 1);
		CHECK(st.outs == 1);
		CHECK(st.push_failures == 0);
		CHECK(st.create_failures == 0);
		CHECK(energy[0] == 0.0);
		CHECK(energy[1] > 0.0);
		CHECK(energy[2] > 0.0);
		check_unchanged(*f);
	}

	TEST_CASE("MovementFoley: sprint-jumps that dip the speed under the breathing Trigger and back restart the one "
			  "breathing loop on its first slot at every rising edge; each release plays its tail on the second slot") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const StepPatch moves = step_patch(*f->install, *f->metro, d->movement);
		const std::optional<ba::SpeedLoop> loop = ba::speed_triggered_loop(*moves.program);
		REQUIRE(loop.has_value());
		constexpr float kSprint = 6.5f, kAirborne = 5.0f, kStill = 0.0f;
		CHECK(ba::speed_loop_on(*loop, kSprint));
		CHECK_FALSE(ba::speed_loop_on(*loop, kAirborne));
		ba::MixerConfig mc;
		mc.max_instances = 16;
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::MovementFoley foley(moves.program, moves.bank, ba::AudioTuning{});
		ba::SamplerTrace trace;
		trace.entries.resize(4096);
		foley.trace_next(&trace);
		std::vector<float> out(2 * 800);
		std::vector<ba::MixerCutEvent> cuts(256);
		const ba::ListenerState listener{};
		const auto drain = [&] {
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_cuts(cuts); n > 0; n = mixer.poll_cuts(cuts)) {
				for (size_t i = 0; i < n; ++i) {
					foley.on_cut(cuts[i]);
				}
			}
		};
		struct Leg {
			float speed;
			int frames;
		};
		const std::array<Leg, 10> legs{ { { kSprint, 120 }, { kAirborne, 24 }, { kSprint, 60 }, { kAirborne, 24 },
				{ kSprint, 60 }, { kAirborne, 24 }, { kSprint, 90 }, { kStill, 60 }, { kSprint, 90 },
				{ kAirborne, 24 } } };
		uint64_t edges = 0, frames = 0;
		bool was_on = false;
		for (const Leg &l : legs) {
			for (int i = 0; i < l.frames; ++i) {
				ba::FootstepSoldier own;
				own.slot = 3;
				own.local_player = true;
				own.first_person = true;
				own.velocity = ba::Vec3{ 0.0f, 0.0f, l.speed };
				foley.step(mixer, &own, listener);
				const bool on = ba::speed_loop_on(*loop, foley.speed());
				edges += on && !was_on ? 1u : 0u;
				was_on = on;
				drain();
				frames += 800;
			}
		}
		ba::FootstepSoldier dead;
		dead.slot = 3;
		dead.local_player = true;
		dead.mode = bf3::sim::MoveMode::Dead;
		foley.step(mixer, &dead, listener);
		for (int tail = 0; tail < 600 && !foley.trace_closed(); ++tail) {
			drain();
			frames += 800;
		}
		REQUIRE(foley.trace_closed());
		const ba::LoopVoices v = ba::loop_voices(trace, loop->node, frames);
		const uint64_t fade_frames =
				uint64_t(std::ceil(ba::AudioTuning{}.release_fade_ms * 0.001f * float(ba::kMixRate)));
		MESSAGE("breathing loop on node ", loop->node, " (", loop->slots, " slots, Trigger at Speed op ", int(loop->op),
				" ", loop->threshold, "): ", edges, " rising edges of its Trigger, ", v.starts, " starts, at most ",
				v.max_busy, " slots busy, ", v.stacked_frames, " frames with two loops, the longest ",
				v.longest_stack_frames, " (release fade ", fade_frames, "); trace ", trace.count, " entries, ",
				trace.dropped, " dropped");
		CHECK(trace.dropped == 0);
		CHECK(edges == 5);
		CHECK(v.starts == edges);
		uint32_t tails = 0;
		for (uint32_t i = 0; i < std::min<size_t>(trace.count, trace.entries.size()); ++i) {
			const ba::SamplerTraceEntry &x = trace.entries[i];
			CHECK((x.node != loop->node || x.kind != ba::SamplerTraceKind::Trigger || x.slot == 0));
			if (x.node == loop->node && x.kind == ba::SamplerTraceKind::Tail) {
				++tails;
				CHECK(x.slot == 1);
				CHECK(x.segment == 1);
			}
		}
		CHECK(tails == 2);
		CHECK(v.max_busy <= loop->slots);
		CHECK(v.longest_stack_frames <= fade_frames);
		check_unchanged(*f);
	}

	TEST_CASE(
			"MovementFoley: a vault posts the movement patch's Vault event once, which sounds while the soldier stands "
			"still") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const StepPatch moves = step_patch(*f->install, *f->metro, d->movement);
		ba::MixerConfig mc;
		mc.max_instances = 16;
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::MovementFoley foley(moves.program, moves.bank, ba::AudioTuning{});
		std::vector<float> out(2 * 800);
		std::vector<ba::MixerCutEvent> cuts(256);
		const ba::ListenerState listener{};
		double before = 0.0, after = 0.0;
		for (int frame = 0; frame < 240; ++frame) {
			ba::FootstepSoldier own;
			own.slot = 3;
			own.local_player = true;
			own.first_person = true;
			own.mode = frame >= 100 && frame < 130 ? bf3::sim::MoveMode::AnimationControlled
												   : bf3::sim::MoveMode::OnGround;
			foley.step(mixer, &own, listener);
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_cuts(cuts); n > 0; n = mixer.poll_cuts(cuts)) {
				for (size_t i = 0; i < n; ++i) {
					foley.on_cut(cuts[i]);
				}
			}
			double e = 0.0;
			for (const float v : out) {
				e += double(v) * double(v);
			}
			(frame < 100 ? before : after) += e;
		}
		const ba::MovementFoleyStats &st = foley.stats();
		MESSAGE("movement foley: ", st.vaults, " Vault events, ", st.jumps, " jumps; energy standing ", before,
				", from the vault on ", after);
		CHECK(st.vaults == 1);
		CHECK(st.jumps == 0);
		CHECK(st.push_failures == 0);
		CHECK(before == 0.0);
		CHECK(after > 0.0);
		check_unchanged(*f);
	}

	TEST_CASE("RemoteVaultAudio: another soldier's vault starts the movement patch's Vault event once, at its position, "
			  "from the presented vault state; the own slot, a first-seen mid-vault soldier and the frames inside "
			  "one vault start nothing, and the patch ends") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const StepPatch moves = step_patch(*f->install, *f->metro, d->movement);
		ba::MixerConfig mc;
		mc.max_instances = 16;
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::OneShotPool pool(16);
		ba::RemoteVaultAudio audio(mixer, moves.program, moves.bank, ba::AudioTuning{}, pool);
		std::vector<float> out(2 * 800);
		std::vector<ba::MixerCutEvent> cuts(256);
		std::array<ba::MixerFeedback, 64> fb;
		const ba::ListenerState listener{};
		std::vector<bf3::host::PresentedSoldier> others;
		double before = 0.0, after = 0.0;
		for (int frame = 0; frame < 420; ++frame) {
			others.clear();
			bf3::host::PresentedSoldier own;
			own.slot = 3;
			own.position = { 1.0f, 0.0f, 0.0f };
			own.vault = 1;
			own.vault_seconds = float(frame) / 60.0f;
			others.push_back(own);
			bf3::host::PresentedSoldier other;
			other.slot = 9;
			other.generation = 2;
			other.position = { 0.0f, 0.0f, -5.0f };
			if (frame >= 100 && frame < 160) {
				other.vault = 1;
				other.vault_seconds = float(frame - 100) / 60.0f;
			} else if (frame >= 200 && frame < 260) {
				other.vault = 2;
				other.vault_seconds = float(frame - 200) / 60.0f;
			} else if (frame >= 300 && frame < 360) {
				other.vault = 1;
				other.vault_seconds = float(frame - 300) / 60.0f;
			}
			others.push_back(other);
			if (frame >= 150) {
				bf3::host::PresentedSoldier late;
				late.slot = 11;
				late.position = { 2.0f, 0.0f, -6.0f };
				late.vault = frame == 150 ? 1 : bf3::present::kNoPresentedVault;
				late.vault_seconds = 0.4f;
				others.push_back(late);
			}
			audio.step(others, 3, listener, mixer.earliest_frame());
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_feedback(fb); n > 0; n = mixer.poll_feedback(fb)) {
				for (size_t i = 0; i < n; ++i) {
					if (fb[i].finished) {
						pool.on_finished(fb[i].handle);
					}
				}
			}
			pool.update(mixer);
			while (mixer.poll_cuts(cuts) > 0) {
			}
			double e = 0.0;
			for (const float v : out) {
				e += double(v) * double(v);
			}
			(frame < 100 ? before : after) += e;
		}
		for (int tail = 0; tail < 900 && pool.live() > 0; ++tail) {
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_feedback(fb); n > 0; n = mixer.poll_feedback(fb)) {
				for (size_t i = 0; i < n; ++i) {
					if (fb[i].finished) {
						pool.on_finished(fb[i].handle);
					}
				}
			}
			pool.update(mixer);
		}
		const ba::RemoteVaultStats &st = audio.stats();
		MESSAGE("remote vaults: ", st.vaults, " vaults, ", st.starts, " starts, ", st.refused, " refused; energy before ",
				before, ", after ", after);
		CHECK(st.vaults == 3);
		CHECK(st.starts == 3);
		CHECK(st.refused == 0);
		CHECK(before == 0.0);
		CHECK(after > 0.0);
		CHECK(pool.live() == 0);
		CHECK(mixer.stats().active_instances.load() == 0);
		check_unchanged(*f);
	}

	TEST_CASE("load_soldier_audio; FootstepGroundProbe over Metro's Concrete and Water pairs; footstep_soldiers") {
		Fixture *f = need_install();
		Result<bf3::sim::weapons::InstallWeapons> w = bf3::sim::weapons::open_install_weapons(f->install);
		REQUIRE_MESSAGE(w.ok(), (w.ok() ? std::string() : w.error().message));
		std::vector<std::string> report;
		Result<ba::SoldierAudioAssets> a = ba::load_soldier_audio(f->metro->db(), *w->materials, report);
		REQUIRE_MESSAGE(a.ok(), (a.ok() ? std::string() : a.error().message));
		REQUIRE(report.size() == 1);
		MESSAGE(report.front());
		REQUIRE(a->footsteps);
		REQUIRE(a->own_hit);
		REQUIRE(a->movement);
		CHECK(a->movement->input_register(uint32_t(ssp::kSpeed)).has_value());
		CHECK(a->movement->input_register(uint32_t(ssp::kIsFirstPerson)).has_value());
		CHECK(a->params.ant_step_count == 4);
		CHECK(a->params.local_player_closes_period);
		CHECK(a->materials.rows_with_sound == 34);
		CHECK(a->params.radius_m == doctest::Approx(46.8f).epsilon(0.01));

		const bf3::sim::weapons::SurfaceMaterialTable &surfaces = *w->materials;
		std::optional<uint32_t> concrete, water;
		for (uint32_t i = 0; i < surfaces.grid_pair_count(); ++i) {
			const bf3::sim::weapons::SurfacePair sp = surfaces.static_pair(i);
			const std::string_view name = sp.resolved ? surfaces.grid().material_name(sp.physics_material) : "";
			if (name == "Concrete" && !concrete) {
				concrete = i;
			}
			if (name == "Water" && !water) {
				water = i;
			}
		}
		REQUIRE(concrete.has_value());
		REQUIRE(water.has_value());
		std::vector<bf3::sim::StaticTriangle> tris;
		sim_world_test::add_floor(tris, -20.0f, -20.0f, 0.0f, 20.0f, 0.0f, sim_world_test::tag_of(*concrete, 0));
		sim_world_test::add_floor(tris, 0.0f, -20.0f, 20.0f, 20.0f, 0.0f, sim_world_test::tag_of(*water, 0));
		Result<std::shared_ptr<const bf3::sim::StaticWorldShapes>> shapes =
				bf3::sim::build_static_world(std::span<const bf3::sim::StaticTriangle>(tris));
		REQUIRE_MESSAGE(shapes.ok(), (shapes.ok() ? std::string() : shapes.error().message));
		Result<std::shared_ptr<ba::FootstepGroundProbe>> probe =
				ba::FootstepGroundProbe::create(*shapes, w->materials, a->materials);
		REQUIRE_MESSAGE(probe.ok(), (probe.ok() ? std::string() : probe.error().message));
		CHECK((*probe)->sound_id(ba::Vec3{ -5.0f, 0.02f, 3.0f }) == std::optional<float>(1.0f));
		CHECK((*probe)->sound_id(ba::Vec3{ 5.0f, -0.3f, 3.0f }) == std::optional<float>(8.0f));
		CHECK((*probe)->sound_id(ba::Vec3{ 5.0f, 1.4f, 3.0f }) == std::optional<float>(8.0f));
		CHECK_FALSE((*probe)->sound_id(ba::Vec3{ 5.0f, 1.7f, 3.0f }).has_value());
		CHECK_FALSE((*probe)->sound_id(ba::Vec3{ 30.0f, 0.0f, 3.0f }).has_value());
		CHECK_FALSE((*probe)->sound_id(ba::Vec3{ std::nanf(""), 0.0f, 0.0f }).has_value());

		auto frame = std::make_unique<bf3::host::PresentationFrame>();
		frame->valid = true;
		frame->own_curr.life = 3;
		frame->own_curr.flags = bf3::sim::soldier_flags::kAlive;
		frame->own_curr.position = { 1.0f, 2.0f, 3.0f };
		frame->own_curr.velocity = { 4.0f, 0.0f, 0.0f };
		frame->own_curr.pose = bf3::sim::Pose::Crouch;
		std::array<bf3::host::PresentedSoldier, 2> others{};
		others[0].slot = 7;
		others[1].slot = 9;
		others[1].generation = 2;
		others[1].position = { 0.0f, 0.0f, -20.0f };
		others[1].velocity = { 0.0f, 0.0f, 2.0f };
		others[1].eye_height = 1.5f;
		others[1].mode = bf3::sim::MoveMode::InAir;
		std::vector<ba::FootstepSoldier> soldiers;
		const std::array<int32_t, 2> own_tags{ -35609206, 5 };
		std::array<uint8_t, 16> plants{};
		plants[7] = ba::kFootPlantsAnimatedBit | ba::kFootPlantLeftBit;
		plants[9] = ba::kFootPlantsAnimatedBit | ba::kFootPlantRightBit;
		ba::footstep_soldiers(frame.get(), others, 7, true, ba::OwnStepTags{ own_tags, true }, plants, soldiers);
		REQUIRE(soldiers.size() == 2);
		CHECK(soldiers[0].slot == 7);
		CHECK(soldiers[0].plants == 0);
		CHECK(soldiers[1].animated);
		CHECK(soldiers[1].plants == ba::kFootPlantRightBit);
		CHECK(soldiers[0].local_player);
		CHECK(soldiers[0].animated);
		CHECK(soldiers[0].tag_count == 2);
		CHECK(soldiers[0].tags[0] == -35609206);
		CHECK_FALSE(soldiers[1].local_player);
		CHECK(soldiers[1].tag_count == 0);
		CHECK(soldiers[0].generation == 3);
		CHECK(soldiers[0].first_person);
		CHECK(soldiers[0].pose == uint8_t(bf3::sim::Pose::Crouch));
		CHECK(soldiers[0].position.z == 3.0f);
		CHECK(soldiers[0].velocity.x == 4.0f);
		CHECK(soldiers[1].slot == 9);
		CHECK(soldiers[1].generation == 2);
		CHECK_FALSE(soldiers[1].first_person);
		CHECK(soldiers[1].mode == bf3::sim::MoveMode::InAir);
		CHECK(soldiers[1].velocity.z == 2.0f);
		ba::footstep_soldiers(frame.get(), others, 7, false, ba::OwnStepTags{ own_tags, true }, {}, soldiers);
		REQUIRE(soldiers.size() == 2);
		CHECK(soldiers[0].local_player);
		CHECK_FALSE(soldiers[0].animated);
		CHECK(soldiers[0].tag_count == 0);
		frame->own_curr.flags = 0;
		ba::footstep_soldiers(frame.get(), others, 7, true, ba::OwnStepTags{}, {}, soldiers);
		REQUIRE(soldiers.size() == 1);
		CHECK(soldiers[0].slot == 9);
		CHECK_FALSE(soldiers[0].animated);
		ba::footstep_soldiers(nullptr, others, 0xFF, false, ba::OwnStepTags{}, {}, soldiers);
		CHECK(soldiers.size() == 2);
		check_unchanged(*f);
	}

	TEST_CASE("OwnHitAudio: bullet_impact_1pplayer starts at the hit point once per bullet that hits the own soldier, "
			  "facing its travel or from the shooter's eye to the hit; blasts start none") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		std::array<bf3::host::PresentedSoldier, 2> others{};
		others[0].slot = 7;
		others[1].slot = 9;
		others[1].position = { 0.0f, 0.0f, -20.0f };
		others[1].eye_height = 1.5f;

		const auto hit = [](uint8_t p_shooter, uint32_t p_shot, uint8_t p_pellet, uint8_t p_flags) {
			bf3::host::PresentEvent e;
			e.kind = bf3::host::PresentKind::Hit;
			e.flags = p_flags;
			e.slot = p_shooter;
			e.aux = 7;
			e.id = p_shot;
			e.pellet = p_pellet;
			e.pos[0] = 0.0f;
			e.pos[1] = 1.5f;
			e.pos[2] = 0.0f;
			e.dir[1] = 1.0f;
			bf3::present::set_hit_record(e,
					bf3::present::HitRecord{ bf3::sim::weapons::DamageKind::Bullet, 0, 2, { 0.0f, 0.0f, 1.0f }, true });
			return e;
		};
		const ba::Vec3 forward = ba::own_hit_forward(hit(9, 1, 0, 0), others).value_or(ba::Vec3{});
		CHECK(forward.x == doctest::Approx(0.0f));
		CHECK(forward.y == doctest::Approx(0.0f));
		CHECK(forward.z == doctest::Approx(1.0f));
		CHECK_FALSE(ba::own_hit_forward(hit(4, 1, 0, 0), others).has_value());

		const StepPatch own = step_patch(*f->install, *f->metro, d->bullet_impact);
		ba::MixerConfig mc;
		mc.max_instances = 64;
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::OneShotPool pool(16);
		ba::OwnHitAudio audio(mixer, own.program, own.bank, ba::AudioTuning{}, pool);
		const uint8_t victim = bf3::host::present_flags::kOwnVictim;
		bf3::host::PresentEvent death = hit(9, 3, 0, victim);
		death.kind = bf3::host::PresentKind::Death;
		bf3::host::PresentEvent blast = hit(9, 6, 0, victim);
		bf3::present::set_hit_record(blast,
				bf3::present::HitRecord{ bf3::sim::weapons::DamageKind::Blast, 7, 6, { 1.0f, 0.0f, 0.0f }, true });
		bf3::host::PresentEvent no_record = hit(9, 7, 0, victim);
		no_record.seed = 0;
		const std::array<bf3::host::PresentEvent, 8> events{ hit(9, 1, 0, victim), hit(9, 1, 1, victim),
			hit(9, 2, 0, victim), hit(4, 1, 0, victim), hit(9, 5, 0, bf3::host::present_flags::kOwnShooter), death,
			blast, no_record };
		ba::ListenerState listener;
		listener.position = ba::Vec3{ 0.0f, 1.5f, 0.0f };
		audio.on_events(events, others, listener, mixer.earliest_frame());
		CHECK(audio.stats().hits == 6);
		CHECK(audio.stats().not_bullets == 2);
		CHECK(audio.stats().starts == 3);
		CHECK(audio.stats().refused == 0);
		std::vector<float> out(2 * 800);
		std::vector<ba::MixerCutEvent> cuts(256);
		std::array<ba::MixerFeedback, 64> fb;
		std::map<ba::InstanceHandle, ba::MixerCutKind> fates;
		for (int block = 0; block < 600 && (block == 0 || pool.live() > 0); ++block) {
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (size_t n = mixer.poll_feedback(fb); n > 0; n = mixer.poll_feedback(fb)) {
				for (size_t i = 0; i < n; ++i) {
					if (fb[i].finished) {
						pool.on_finished(fb[i].handle);
					}
				}
			}
			pool.update(mixer);
			collect_fates(mixer, cuts, fates);
		}
		size_t finished = 0;
		for (const auto &[h, k] : fates) {
			finished += k == ba::MixerCutKind::Finish ? 1u : 0u;
		}
		CHECK(finished == 3);
		CHECK(fates.size() == 3);
		CHECK(pool.live() == 0);
		CHECK(audio.stats().undirected == 0);
		bf3::host::PresentEvent undirected = hit(9, 8, 0, victim);
		bf3::present::set_hit_record(
				undirected, bf3::present::HitRecord{ bf3::sim::weapons::DamageKind::Bullet, 0, 2, {}, true });
		audio.on_events(
				std::span<const bf3::host::PresentEvent>(&undirected, 1), others, listener, mixer.earliest_frame());
		CHECK(audio.stats().starts == 4);
		CHECK(audio.stats().undirected == 1);
		check_unchanged(*f);
	}

	TEST_CASE("own-hit camera shake: bullet_impact_1pplayer's CameraShake follows notes R16-WH-shake C for a hit at "
			  "relative yaw 0, 90 and 180 degrees, within one audio update and the noise envelope, gone by 0.7 s") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const StepPatch own = step_patch(*f->install, *f->metro, d->bullet_impact);
		const double dt = double(ba::kBlockFrames) / double(ba::kMixRate);
		const auto a1 = [](double t) { return std::clamp(1.0 - t / 0.35, 0.0, 1.0); };
		const auto a2 = [](double t) {
			return t < 0.2 ? std::max(t, 0.0) / 0.2 : std::clamp(1.0 - (t - 0.2) / 0.5, 0.0, 1.0);
		};
		const auto base = [&](double t_amp, double t_freq, double t_timer) {
			const double freq = 4.0 + 2.0 * (std::clamp(a1(t_freq), 0.5, 1.0) - 0.5) / 0.5;
			return std::pow(a1(t_amp), 2.5) * std::sin(6.28 * std::max(t_timer, 0.0) * freq);
		};
		struct Axis {
			float ba::PatchHaptics::*field;
			double scale;
		};
		for (const float psi : { 0.0f, 90.0f, 180.0f }) {
			const double front = psi <= 22.0f ? 1.0 : (psi >= 157.0f ? -1.0 : 0.0);
			const double side = psi >= 23.0f && psi <= 156.0f ? 1.0 : 0.0;
			const std::array<Axis, 3> axes{ Axis{ &ba::PatchHaptics::shake_pitch, -0.05 * front },
				Axis{ &ba::PatchHaptics::shake_yaw, 0.05 * side }, Axis{ &ba::PatchHaptics::shake_roll, 0.02 * side } };
			ba::ListenerState listener;
			listener.position = ba::Vec3{ 0.0f, 1.5f, 0.0f };
			ba::EmitterState em;
			em.position = ba::Vec3{ 0.0f, 1.3f, 0.1f };
			const float r = psi * 3.14159265f / 180.0f;
			em.forward = ba::Vec3{ -std::sin(r), 0.0f, std::cos(r) };
			const ShakeTrace s = shake_trace(own.program, own.bank, em, listener, 200);
			MESSAGE("psi ", psi, ": peaks pitch ", s.peak(&ba::PatchHaptics::shake_pitch), ", yaw ",
					s.peak(&ba::PatchHaptics::shake_yaw), ", roll ", s.peak(&ba::PatchHaptics::shake_roll), " over ",
					s.shaking(), " of ", s.blocks.size(), " blocks");
			REQUIRE(s.blocks.size() > size_t(0.8 / dt));
			for (const Axis &axis : axes) {
				for (size_t b = 0; b < s.blocks.size(); ++b) {
					const double tb = double(b) * dt;
					double lo = 1e9, hi = -1e9, noise = 0.0;
					// WHY: notes R16-WH-shake let the Timer and each Adsr lag by up to one audio update on their own.
					for (int k = 0; k <= 20; ++k) {
						const double t = tb - dt + 2.0 * dt * double(k) / 20.0;
						for (int lags = 0; lags < 8; ++lags) {
							const double v = axis.scale *
									base(std::max(t - dt * double(lags & 1), 0.0),
											std::max(t - dt * double((lags >> 1) & 1), 0.0),
											t - dt * double((lags >> 2) & 1));
							lo = std::min(lo, v);
							hi = std::max(hi, v);
						}
						noise = std::max(noise, 0.02 * std::pow(a2(t), 3.5));
					}
					const double got = double(s.blocks[b].*axis.field);
					CHECK_MESSAGE(
							got >= lo - noise - 1e-6, "psi ", psi, " block ", b, ": ", got, " below ", lo - noise);
					CHECK_MESSAGE(
							got <= hi + noise + 1e-6, "psi ", psi, " block ", b, ": ", got, " above ", hi + noise);
				}
			}
		}
		check_unchanged(*f);
	}

	TEST_CASE("DeathScreamAudio: the SoldierSoundData Death patch starts once per death, at the presented victim's "
			  "head or at the listener for the own soldier") {
		Fixture *f = need_install();
		Result<gp::SoldierSoundDef> d = gp::read_soldier_sounds(f->metro->db());
		REQUIRE(d.ok());
		const StepPatch death = step_patch(*f->install, *f->metro, d->death);
		MESSAGE("death [", d->death, "]: ", death.missing, " waves not on Metro");
		CHECK(death.missing == 0);
		std::array<bf3::host::PresentedSoldier, 2> others{};
		others[0].slot = 7;
		others[1].slot = 9;
		others[1].position = { 0.0f, 0.0f, -10.0f };
		others[1].eye_height = 1.5f;
		const auto died = [](uint8_t p_victim, int64_t p_time) {
			bf3::host::PresentEvent e;
			e.kind = bf3::host::PresentKind::Death;
			e.slot = 3;
			e.aux = p_victim;
			e.time = p_time;
			return e;
		};
		bf3::host::PresentEvent hit = died(9, 5);
		hit.kind = bf3::host::PresentKind::Hit;
		const std::array<bf3::host::PresentEvent, 5> events{ died(9, 1), died(9, 1), died(7, 2), died(4, 3), hit };
		ba::MixerConfig mc;
		mc.max_instances = 64;
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::OneShotPool pool(16);
		ba::DeathScreamAudio audio(mixer, death.program, death.bank, ba::AudioTuning{}, pool);
		ba::ListenerState listener;
		listener.position = ba::Vec3{ 0.0f, 1.5f, 0.0f };
		audio.on_events(events, others, 7, listener, mixer.earliest_frame());
		CHECK(audio.stats().deaths == 4);
		CHECK(audio.stats().starts == 2);
		CHECK(audio.stats().unplaced == 1);
		CHECK(audio.stats().refused == 0);
		std::vector<float> out(2 * 800);
		std::vector<ba::MixerCutEvent> cuts(256);
		std::array<ba::MixerFeedback, 64> fb;
		std::map<ba::InstanceHandle, ba::MixerCutKind> fates;
		float peak = 0.0f;
		for (int block = 0; block < 900 && (block == 0 || pool.live() > 0); ++block) {
			REQUIRE(mixer.mix(out.data(), 800) == 800);
			for (const float v : out) {
				peak = std::max(peak, std::fabs(v));
			}
			for (size_t n = mixer.poll_feedback(fb); n > 0; n = mixer.poll_feedback(fb)) {
				for (size_t i = 0; i < n; ++i) {
					if (fb[i].finished) {
						pool.on_finished(fb[i].handle);
					}
				}
			}
			pool.update(mixer);
			collect_fates(mixer, cuts, fates);
		}
		MESSAGE("two death screams, at 10 m and at the listener: peak ", peak);
		CHECK(peak > ba::kAudibleStep);
		size_t finished = 0;
		for (const auto &[h, k] : fates) {
			finished += k == ba::MixerCutKind::Finish ? 1u : 0u;
		}
		CHECK(finished == 2);
		CHECK(fates.size() == 2);
		CHECK(pool.live() == 0);
		check_unchanged(*f);
	}
}
