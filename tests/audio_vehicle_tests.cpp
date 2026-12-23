#include "test_support.h"

#include "bf3/audio/audio_analysis.h"
#include "bf3/audio/audio_config.h"
#include "bf3/audio/audio_load.h"
#include "bf3/audio/hdr_window.h"
#include "bf3/audio/impact_audio.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/vehicle_audio.h"
#include "bf3/audio/voice_cull.h"
#include "bf3/audio/weapon_audio.h"
#include "bf3/client_audio/game_audio_frame.h"
#include "bf3/client_audio/kit_audio.h"
#include "bf3/client_audio/vehicle_sounds.h"
#include "bf3/client_audio/vehicle_trigger_sounds.h"
#include "bf3/core/audio/sound_ports.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/gameplay/material_grid.h"
#include "bf3/core/gameplay/vehicle_sound.h"
#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/core/util/finite.h"
#include "bf3/fx/effect_compiler.h"
#include "bf3/fx/effect_library.h"
#include "bf3/fx/impact_table.h"
#include "bf3/fx/triggers.h"
#include "bf3/host/gadgets.h"
#include "bf3/host/client_session.h"
#include "bf3/host/level_load.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/presented_vehicle.h"
#include "bf3/sim/vehicles/vehicle_armament.h"
#include "bf3/sim/vehicles/vehicle_damage.h"
#include "bf3/sim/weapons/guidance.h"
#include "client_events.h"
#include "client_gunplay.h"
#include "sim_world_support.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace bf3;
namespace ba = bf3::audio;
namespace ca = bf3::core::audio;
namespace cg = bf3::core::gameplay;
using P = ba::VehicleSoundParam;

namespace {

constexpr uint32_t kFrames = 800;

struct VehicleFixture {
	test::Mounted mount;
	std::unique_ptr<host::LevelDatabase> db;
	std::shared_ptr<const host::LevelVehicles> level;
	ba::VehicleAudioAssets assets;
	std::shared_ptr<const ca::WaveBank> bank;
	ba::AudioTuning tuning;
	ba::MixerA3Assets a3;
	std::vector<std::string> report;
};

VehicleFixture *vehicle_fixture(const std::string &p_level) {
	static std::map<std::string, std::unique_ptr<VehicleFixture>> fixtures;
	const auto known = fixtures.find(p_level);
	if (known != fixtures.end()) {
		return known->second.get();
	}
	std::unique_ptr<VehicleFixture> &f = fixtures[p_level];
	auto made = std::make_unique<VehicleFixture>();
	if (!test::open_install(made->mount)) {
		return nullptr;
	}
	core::Result<host::LevelDatabase> db =
			host::open_level_database(made->mount.install, p_level, "ConquestSmall0", 0, nullptr);
	REQUIRE_MESSAGE(db.ok(), (db.ok() ? std::string() : db.error().message));
	made->db = std::make_unique<host::LevelDatabase>(std::move(*db));
	core::Result<std::shared_ptr<const host::LevelVehicles>> level =
			host::load_level_vehicles(*made->db, sim::VehicleTuning{});
	REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
	made->level = *level;
	core::Result<ba::VehicleAudioAssets> assets =
			ba::load_vehicle_audio(made->db->level->db(), *made->level, made->report);
	REQUIRE_MESSAGE(assets.ok(), (assets.ok() ? std::string() : assets.error().message));
	made->assets = std::move(*assets);
	core::Result<std::vector<ca::SoundWaveInfo>> waves =
			ba::read_program_waves(made->db->level->db(), made->assets.programs);
	REQUIRE_MESSAGE(waves.ok(), (waves.ok() ? std::string() : waves.error().message));
	core::Result<std::shared_ptr<const ca::WaveBank>> bank = ca::WaveBank::load(
			*made->mount.install, made->db->level->mount(), std::move(*waves), ca::WaveBankOptions{});
	REQUIRE_MESSAGE(bank.ok(), (bank.ok() ? std::string() : bank.error().message));
	made->bank = *bank;
	std::ifstream cfg(OPENBF3_AUDIO_TUNING_CFG, std::ios::binary);
	REQUIRE(cfg.good());
	std::stringstream text;
	text << cfg.rdbuf();
	core::Result<ba::AudioTuning> tuning = ba::parse_audio_tuning(text.str());
	REQUIRE_MESSAGE(tuning.ok(), (tuning.ok() ? std::string() : tuning.error().message));
	made->tuning = *tuning;
	made->a3 = ba::load_mixer_a3(made->db->level->db(), made->assets.programs);
	f = std::move(made);
	return f.get();
}

VehicleFixture *need_install(const std::string &p_level = "MP_007") {
	VehicleFixture *f = vehicle_fixture(p_level);
	if (f == nullptr) {
		test::skip_install_case("no BF3 install found");
	}
	return f;
}

void check_unchanged(const VehicleFixture &p_f) {
	const core::SnapshotDiff diff = core::diff_snapshots(p_f.mount.before, p_f.mount.reader.snapshot());
	CHECK_MESSAGE(diff.clean(), diff.summary());
}

std::string connected_inputs(const ca::SoundProgram &p_program) {
	std::string out;
	for (size_t i = 0; i < ba::kVehicleSoundParams; ++i) {
		if (p_program.input_register(ba::vehicle_sound_param_hash(P(i))).has_value()) {
			out += (out.empty() ? "" : ",") + std::to_string(i);
		}
	}
	return out;
}

std::string other_inputs(const ca::SoundProgram &p_program) {
	std::string out;
	for (const ca::SoundInput &in : p_program.inputs) {
		bool known = in.name_hash == uint32_t(cg::vehicle_sound_port::kStart) ||
				in.name_hash == uint32_t(cg::vehicle_sound_port::kStop);
		for (size_t i = 0; i < ba::kVehicleSoundParams; ++i) {
			known = known || in.name_hash == ba::vehicle_sound_param_hash(P(i));
		}
		if (!known) {
			char hex[16];
			std::snprintf(hex, sizeof hex, "%08x%s", in.name_hash, in.event ? " event" : "");
			out += (out.empty() ? "" : ",") + std::string(hex);
		}
	}
	return out;
}

std::optional<uint16_t> kind_of(const host::LevelVehicles &p_level, std::string_view p_blueprint) {
	for (size_t i = 0; i < p_level.kinds.size(); ++i) {
		if (p_level.kinds[i].blueprint == p_blueprint) {
			return uint16_t(i);
		}
	}
	return std::nullopt;
}

std::optional<uint16_t> spawner_of(const host::LevelVehicles &p_level, uint16_t p_kind) {
	for (size_t i = 0; i < p_level.spawners.size(); ++i) {
		if (p_level.spawners[i].kind == p_kind) {
			return uint16_t(i);
		}
	}
	return std::nullopt;
}

struct DriveRig {
	struct Whole final : ba::MixTap {
		std::vector<float> mix;
		void on_block(const float *p, uint32_t n, uint64_t) override { mix.insert(mix.end(), p, p + size_t(n) * 2); }
	} tap;
	std::unique_ptr<ba::MixerCore> mixer;
	std::unique_ptr<ba::VehicleAudio> audio;
	std::vector<float> buffer = std::vector<float>(size_t(kFrames) * 2);
	std::vector<ba::VehicleSoundSource> sources;
	ba::VehicleSoundMemory memory;
	std::vector<ba::MixerCutEvent> cuts;
	uint64_t frame_index = 0;
	float interior_cam = -1.0f;
	core::audio::HdrSetting hdr_setting;
	float window_min_top() const { return hdr_setting.window_min_top_db; }
	float headroom() const { return hdr_setting.headroom_db; }

	explicit DriveRig(const VehicleFixture &p_f, bool p_hdr = true) {
		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(p_f.tuning);
		ba::MixerConfig mc = ba::game_mixer_config(p_f.tuning, sizes, 8192);
		ba::apply_mixer_a3(p_f.a3, mc);
		REQUIRE(mc.hdr.has_value());
		hdr_setting = *mc.hdr;
		if (!p_hdr) {
			mc.hdr.reset();
		}
		mixer = std::make_unique<ba::MixerCore>(mc);
		mixer->set_tap(&tap);
		mixer->record_cuts(true);
		audio = std::make_unique<ba::VehicleAudio>(p_f.assets.programs, p_f.bank, p_f.tuning);
	}

	void frame(const VehicleFixture &p_f, const host::PresentedVehicle &p_v, const ba::VehicleListenerView &p_view) {
		const host::PresentedVehicle one[1] = { p_v };
		ba::vehicle_sound_sources(one, *p_f.level, p_f.assets, p_view, memory, sources);
		if (interior_cam >= 0.0f) {
			for (ba::VehicleSoundSource &s : sources) {
				s.params[size_t(P::InteriorCam)] = interior_cam;
			}
		}
		ba::MixerCommand listen;
		listen.type = ba::MixerCommandType::SetListener;
		listen.listener = p_view.listener;
		REQUIRE(mixer->push(listen));
		audio->step(*mixer, sources, p_view.listener, float(kFrames) / float(ba::kMixRate));
		mixer->mix(buffer.data(), kFrames);
		std::array<ba::MixerCutEvent, 64> batch;
		for (size_t n = mixer->poll_cuts(batch); n > 0; n = mixer->poll_cuts(batch)) {
			for (size_t i = 0; i < n; ++i) {
				audio->on_cut(batch[i]);
				cuts.push_back(batch[i]);
			}
		}
		++frame_index;
	}

	double rms(double p_from_s, double p_to_s) const {
		const uint64_t a = uint64_t(p_from_s * ba::kMixRate);
		const uint64_t b = std::min<uint64_t>(uint64_t(p_to_s * ba::kMixRate), tap.mix.size() / 2);
		return b > a ? double(ba::rms_db(tap.mix, 2, a, b - a)) : -300.0;
	}

	double finished_s() const {
		for (const ba::MixerCutEvent &e : cuts) {
			if (e.kind == ba::MixerCutKind::Finish) {
				return double(e.frame) / double(ba::kMixRate);
			}
		}
		return -1.0;
	}

	double band(double p_from_s, double p_to_s, float p_low, float p_high) const {
		const uint64_t a = uint64_t(p_from_s * ba::kMixRate);
		const uint64_t b = std::min<uint64_t>(uint64_t(p_to_s * ba::kMixRate), tap.mix.size() / 2);
		return double(ba::band_energy_db(tap.mix, 2, ba::kMixRate, a, b - a, p_low, p_high));
	}
};

host::PresentedVehicle parked(const host::LevelVehicles &p_level, uint16_t p_spawner) {
	const sim::VehicleModel &model = *p_level.kinds[p_level.spawners[p_spawner].kind].model;
	host::PresentedVehicle v;
	v.spawner = p_spawner;
	v.generation = 1;
	v.seat_count = uint8_t(std::min<size_t>(p_level.kinds[p_level.spawners[p_spawner].kind].seats, v.occupants.size()));
	v.occupants.fill(net::kNoVehicleOccupant);
	v.com_position = { 0.0f, 100.0f, 0.0f };
	v.wheel_count = model.wheel_count;
	for (size_t i = 0; i < model.wheel_count; ++i) {
		v.suspension_length[i] = 0.5f * (model.wheels[i].suspension_min + model.wheels[i].suspension_max);
		v.wheel_contact |= uint8_t(1u << i);
	}
	return v;
}

uint32_t sound_view_camera(const VehicleFixture &p_f, uint16_t p_kind, size_t p_seat) {
	const std::vector<uint32_t> &wired = p_f.assets.defs[p_kind].engines.front().first_person_cameras;
	for (const cg::VehicleCameraDef &c : p_f.level->kinds[p_kind].seat_defs.at(p_seat).cameras) {
		if (std::find(wired.begin(), wired.end(), c.instance) != wired.end()) {
			return c.instance;
		}
	}
	return cg::kNoVehicleCamera;
}

void drive(host::PresentedVehicle &r_v, const sim::VehicleModel &p_model, float p_speed, float p_throttle) {
	r_v.linear_velocity = { 0.0f, 0.0f, p_speed };
	r_v.throttle = p_throttle;
	for (size_t i = 0; i < p_model.wheel_count; ++i) {
		r_v.wheel_spin[i] = p_model.wheels[i].radius > 0.0f ? p_speed / p_model.wheels[i].radius : 0.0f;
	}
}

}

TEST_SUITE("audio-vehicles-install") {
	TEST_CASE("Caspian Conquest Small's vehicles: engine patches, engine positions and the inputs they declare") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		for (const std::string &line : f->report) {
			std::printf("%s\n", line.c_str());
		}
		struct Expect {
			const char *blueprint;
			const char *engine;
			const char *child;
			const char *bullet_impact;
			const char *inputs;
		};
		const Expect expect[] = {
			{ "vehicles/growleritv/growleritv", "sound/vehicles/land/growler/growler_noboost",
					"sound/weapons/stationary/common/manual_turret_spin",
					"sound/bullet_craft/bullet_impacts/vehicle_interior/lightvehicle_interior_projectile_impact",
					"0,1,2,3,4,5,6,7,8,9,10,11,12,13,16" },
			{ "vehicles/vdv_buggy/vdv_buggy", "sound/vehicles/land/vdv_buggy/vdv_buggy_noboost",
					"sound/weapons/stationary/common/manual_turret_spin",
					"sound/bullet_craft/bullet_impacts/vehicle_interior/lightvehicle_interior_projectile_impact",
					"0,1,2,3,4,5,6,7,8,9,10,11,12,13,16" },
			{ "vehicles/m1a2/m1abrams", "sound/vehicles/land/m1a2_abrams/m1a2_abrams", "",
					"sound/bullet_craft/bullet_impacts/vehicle_interior/vehicle_interior_projectile_impact",
					"0,1,2,3,4,5,7,8,9,10,11,12,14,15,16" },
			{ "vehicles/t90/t90", "sound/vehicles/land/t90/t90", "",
					"sound/bullet_craft/bullet_impacts/vehicle_interior/vehicle_interior_projectile_impact",
					"0,1,2,3,4,5,7,8,9,10,11,12,14,15,16" },
		};
		REQUIRE(f->level->kinds.size() == 4);
		std::vector<uint16_t> engine_and_turret(f->assets.engine_program.begin(), f->assets.engine_program.end());
		for (const auto &turrets : f->assets.turret_programs) {
			for (const auto &[turret, program] : turrets) {
				engine_and_turret.push_back(program);
			}
		}
		std::sort(engine_and_turret.begin(), engine_and_turret.end());
		engine_and_turret.erase(
				std::unique(engine_and_turret.begin(), engine_and_turret.end()), engine_and_turret.end());
		CHECK(engine_and_turret.size() == 5);
		for (const Expect &e : expect) {
			const std::optional<uint16_t> kind = kind_of(*f->level, e.blueprint);
			REQUIRE_MESSAGE(kind.has_value(), e.blueprint);
			const cg::VehicleSoundDef &def = f->assets.defs[*kind];
			REQUIRE(def.engines.size() == 1);
			const cg::VehicleEngineSound &engine = def.engines.front();
			const uint16_t program = f->assets.engine_program[*kind];
			REQUIRE(program < f->assets.programs.size());
			const std::string inputs = connected_inputs(*f->assets.programs[program]);
			std::printf("%s: engine %s at (%.4f, %.4f, %.4f), first person sounds %d, surface `%s`, %zu turret sounds "
						"(first `%s`), impact %s, %zu other sound fields, inputs [%s], disabled fraction %.3f\n",
					e.blueprint, engine.patch.c_str(), double(engine.transform.trans.x),
					double(engine.transform.trans.y), double(engine.transform.trans.z), int(engine.first_person_sounds),
					engine.surface_patch.c_str(), def.turrets.size(),
					def.turrets.empty() ? "" : def.turrets.front().patch.c_str(), def.bullet_impact.c_str(),
					def.others.size(), inputs.c_str(), double(f->assets.disabled_fraction[*kind]));
			CHECK(engine.patch == e.engine);
			CHECK(inputs == e.inputs);
			CHECK(engine.surface_patch.empty());
			CHECK_FALSE(engine.first_person_sounds);
			CHECK(def.bullet_impact == e.bullet_impact);
			CHECK((def.turrets.empty() ? std::string() : def.turrets.front().patch) == e.child);
			for (const cg::VehicleTurretSound &c : def.turrets) {
				const host::LevelVehicleKind &k = f->level->kinds[*kind];
				REQUIRE(k.armament != nullptr);
				REQUIRE(c.turret >= 0);
				REQUIRE(size_t(c.turret) < k.armament->turrets.size());
				std::printf("  turret sound %s on turret %d (seat %d, of %zu turrets) at (%.3f, %.3f, %.3f)\n",
						c.patch.c_str(), int(c.turret), int(k.armament->turrets[size_t(c.turret)].seat),
						k.armament->turrets.size(), double(c.position.x), double(c.position.y), double(c.position.z));
				CHECK(k.armament->turrets[size_t(c.turret)].seat > 0);
			}
			CHECK(f->assets.programs[program]->start_event == uint32_t(cg::vehicle_sound_port::kStart));
			CHECK(f->assets.programs[program]->stop_event == uint32_t(cg::vehicle_sound_port::kStop));
		}
		check_unchanged(*f);
	}

	TEST_CASE("every land vehicle kind of other maps' Conquest Large: its engine patch compiles, declares its inputs "
			  "and gives a running source for a driver") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		struct Expect {
			const char *blueprint;
			const char *engine;
			const char *inputs;
			const char *others;
			size_t turrets;
		};
		const char *jeep = "0,1,2,3,4,5,6,7,8,9,10,11,12,13,16";
		const char *tracked = "0,1,2,3,4,5,7,8,9,10,11,12,14,15,16";
		const Expect expect[] = {
			{ "vehicles/humveearmored/humveearmored", "sound/vehicles/land/humvee/humvee_noboost", jeep, "", 0 },
			{ "vehicles/bmp2/bmp2", "sound/vehicles/land/bmp2/bmp2_02", tracked, "", 0 },
			{ "vehicles/m1a2/m1abrams", "sound/vehicles/land/m1a2_abrams/m1a2_abrams", tracked, "", 0 },
			{ "vehicles/t90/t90", "sound/vehicles/land/t90/t90", tracked, "", 0 },
			{ "vehicles/growleritv/growleritv", "sound/vehicles/land/growler/growler_noboost", jeep, "", 1 },
			{ "vehicles/vdv_buggy/vdv_buggy", "sound/vehicles/land/vdv_buggy/vdv_buggy_noboost", jeep, "", 1 },
			{ "vehicles/9k22_tunguska_m/9k22_tunguska_m", "sound/vehicles/land/tunguska/tunguska", tracked, "", 0 },
			{ "vehicles/aav-7a1/aav-7a1", "sound/vehicles/land/aav-7a1/aav-7a1", tracked, "", 0 },
			{ "vehicles/xpack01/dpv/dpv", "sound/vehicles/land/dpv_faav/dpv_faav_noboost", jeep, "", 1 },
			{ "vehicles/xpack01/skidloader/skidloader", "sound/vehicles/land/constructionloader/constructionloader",
					"0,1,2,3,4,5,7,8,9,10,11,12,16", "", 0 },
			{ "vehicles/xp3/quadbike/quadbike", "sound/vehicles/land/atv_quadbike/atv_quadbike", jeep, "", 0 },
			{ "vehicles/xp3/2s25-sprut-sd/2s25_sprut-sd", "sound/vehicles/land/bmp2/bmp2_02", tracked, "", 0 },
			{ "vehicles/xp4/humveemodified/humveemodified", "sound/vehicles/land/humvee/humvee_noboost_xp4", jeep, "",
					2 },
			{ "vehicles/xp4/vodnikmodified/vodnikmodified_v2", "sound/vehicles/land/vodnik/vodnik_03_noboost_xp4", jeep,
					"", 2 },
			{ "vehicles/xp4/vanmodified/vanmodified", "sound/vehicles/land/van_xp4/van_xp4", jeep, "", 1 },
			{ "vehicles/xp5/humvee_asrad/humvee_asrad", "sound/vehicles/land/xp5/humvee_asrad_xp5_noboost", jeep,
					"3ea2059a event,1163a458 event", 0 },
			{ "vehicles/xp5/bmp2_paradrop/bmp2_paradrop", "sound/vehicles/land/bmp2/bmp2_02", tracked, "", 0 },
			{ "vehicles/lav25/lav25", "sound/vehicles/land/lav_25/lav_25", tracked, "", 0 },
			{ "vehicles/lav25/lav_ad", "sound/vehicles/land/lav_25/lav_25", tracked, "", 0 },
			{ "vehicles/xp5/lav_paradrop/lav25_paradrop", "sound/vehicles/land/lav_25/lav_25", tracked, "", 0 },
			{ "vehicles/xp3/m1128-stryker/m1128-stryker", "sound/vehicles/land/lav_25/lav_25", tracked, "", 0 },
			{ "vehicles/xpack01/btr-90/btr90", "sound/vehicles/land/btr90/btr90", tracked, "", 0 },
			{ "vehicles/gaz-3937_vodnik/gaz-3937_vodnik", "sound/vehicles/land/vodnik/vodnik_03_noboost", jeep, "", 0 },
			{ "vehicles/xp5/vodnikphoenix/vodnikphoenix", "sound/vehicles/land/xp5/vodnikphoenix_xp5", jeep,
					"3ea2059a event,1163a458 event", 0 },
			{ "vehicles/xp3/star_1466/star_1466", "sound/vehicles/land/bm23/bm23",
					"0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16", "", 1 },
			{ "vehicles/xp3/himars/himars", "sound/vehicles/land/himars/himars",
					"0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16", "", 1 },
			{ "vehicles/xp5/klr650/klr650", "sound/vehicles/land/motorcycle/dirtbike", jeep,
					"40db8171,255c4d9f event,d19f5904 event", 0 },
		};
		const char *levels[] = { "MP_001", "MP_012", "MP_017", "XP1_002", "XP3_Desert", "XP4_Quake", "XP5_001" };
		std::vector<std::string> seen;
		for (const char *name : levels) {
			CAPTURE(name);
			core::Result<host::LevelDatabase> db =
					host::open_level_database(f->mount.install, name, "ConquestLarge0", 0, nullptr);
			REQUIRE_MESSAGE(db.ok(), (db.ok() ? std::string() : db.error().message));
			core::Result<std::shared_ptr<const host::LevelVehicles>> level =
					host::load_level_vehicles(*db, sim::VehicleTuning{});
			REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
			std::vector<std::string> report;
			core::Result<ba::VehicleAudioAssets> assets = ba::load_vehicle_audio(db->level->db(), **level, report);
			REQUIRE_MESSAGE(assets.ok(), (assets.ok() ? std::string() : assets.error().message));
			for (const std::string &line : report) {
				std::printf("%s ConquestLarge0 %s\n", name, line.c_str());
				CHECK(line.find("NOT COMPILED") == std::string::npos);
			}
			for (size_t k = 0; k < (*level)->kinds.size(); ++k) {
				const host::LevelVehicleKind &kind = (*level)->kinds[k];
				CAPTURE(kind.blueprint);
				const Expect *e = std::find_if(std::begin(expect), std::end(expect),
						[&](const Expect &p_x) { return kind.blueprint == p_x.blueprint; });
				REQUIRE_MESSAGE(e != std::end(expect), kind.blueprint);
				const cg::VehicleSoundDef &def = assets->defs[k];
				REQUIRE(def.engines.size() == 1);
				const uint16_t program = assets->engine_program[k];
				REQUIRE(program < assets->programs.size());
				const std::string inputs = connected_inputs(*assets->programs[program]);
				const std::string others = other_inputs(*assets->programs[program]);
				CHECK(def.engines.front().patch == e->engine);
				CHECK(inputs == e->inputs);
				CHECK(others == e->others);
				CHECK(def.turrets.size() == e->turrets);
				CHECK(def.engines.front().surface_patch.empty());
				const uint16_t spawner = spawner_of(**level, uint16_t(k)).value();
				host::PresentedVehicle v = parked(**level, spawner);
				v.occupants[0] = 3;
				ba::VehicleListenerView view;
				view.listener.position = { 10.0f, 101.6f, 0.0f };
				ba::VehicleSoundMemory memory;
				std::vector<ba::VehicleSoundSource> sources;
				const host::PresentedVehicle one[1] = { v };
				ba::vehicle_sound_sources(one, **level, *assets, view, memory, sources);
				REQUIRE(sources.size() == 1);
				CHECK(sources.front().program == program);
				CHECK(sources.front().running);
				CHECK(core::finite(sources.front().emitter.position));
				if (std::find(seen.begin(), seen.end(), kind.blueprint) == seen.end()) {
					seen.push_back(kind.blueprint);
					std::printf("%s: %s, inputs [%s], other inputs [%s], %zu turret sounds\n", kind.blueprint.c_str(),
							def.engines.front().patch.c_str(), inputs.c_str(), others.c_str(), def.turrets.size());
				}
			}
		}
		CHECK(seen.size() == std::size(expect));
		check_unchanged(*f);
	}
}

TEST_SUITE("audio-vehicles-weapons") {
	TEST_CASE("vehicle weapons: every MP_007 ConquestSmall0 vehicle weapon gets a sound source after the soldier "
			  "sources, and its fire sound compiles to a voice") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::vector<core::gameplay::WeaponDef> &weapons = f->level->weapons;
		REQUIRE(!weapons.empty());
		ba::KitAudioSources kits;
		kits.sources.resize(3);
		ba::add_vehicle_weapon_sounds(kits, weapons);
		REQUIRE(kits.sources.size() == 3 + weapons.size());
		core::Result<ba::WeaponAudioTable> table = ba::load_weapon_audio(f->db->level->db(), kits.sources, 48000);
		REQUIRE_MESSAGE(table.ok(), (table.ok() ? std::string() : table.error().message));
		size_t voiced = 0;
		for (size_t i = 0; i < weapons.size(); ++i) {
			const ba::WeaponAudioDef &d = table->defs[3 + i];
			std::printf("vehicle weapon %s [%s]: %s\n", weapons[i].variant.c_str(), weapons[i].sound.c_str(),
					d.form == ba::WeaponAudioForm::None ? "no voice" : d.patch.c_str());
			CHECK(kits.sources[3 + i].sound == weapons[i].sound);
			voiced += !weapons[i].sound.empty() && d.form != ba::WeaponAudioForm::None ? 1u : 0u;
		}
		std::printf("vehicle weapons: %zu of %zu voiced\n", voiced, weapons.size());
		CHECK(voiced == weapons.size());
		CHECK(table->failed == 0);
	}
}
TEST_SUITE("audio-vehicles-drive") {
	TEST_CASE("a scripted Growler drive: engine off parked, started by a driver, louder under throttle and speed, "
			  "the interior camera, stopped when the driver leaves") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		const sim::VehicleModel &model = *f->level->kinds[*kind].model;
		DriveRig rig(*f);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		ba::VehicleListenerView outside;
		outside.listener.position = { 10.0f, 101.6f, 0.0f };
		outside.listener.forward = { -1.0f, 0.0f, 0.0f };
		outside.own_slot = 7;
		for (int i = 0; i < 60; ++i) {
			rig.frame(*f, v, outside);
		}
		CHECK(rig.audio->stats().starts == 0);
		const double parked_db = rig.rms(0.0, 1.0);
		v.occupants[0] = 3;
		for (int i = 0; i < 120; ++i) {
			rig.frame(*f, v, outside);
		}
		CHECK(rig.audio->stats().starts == 1);
		const double idle_db = rig.rms(2.0, 3.0);
		for (int i = 0; i < 180; ++i) {
			const float t = float(i) / 180.0f;
			drive(v, model, 15.0f * t, 1.0f);
			v.com_position.z = 4.0f * t;
			rig.frame(*f, v, outside);
		}
		const double drive_db = rig.rms(5.0, 6.0);
		const ba::VehicleAudioStats driving = rig.audio->stats();
		CHECK(driving.peak_velocity > 14.0f);
		CHECK(driving.peak_throttle == doctest::Approx(1.0f));
		CHECK(driving.updates > 0);
		const double outside_high = rig.band(5.0, 6.0, 2000.0f, 8000.0f);
		ba::VehicleListenerView inside = outside;
		const core::Transform rot = core::Transform::from_rotation_translation(v.rotation, core::Vec3{});
		const core::Vec3 origin = core::vec::sub(v.com_position, rot.transform_vector(model.center_of_mass));
		inside.listener.position = core::vec::add(origin, f->level->kinds[*kind].box.centre);
		inside.listener.forward = { 0.0f, 0.0f, 1.0f };
		inside.own_camera = sound_view_camera(*f, *kind, 0);
		REQUIRE(inside.own_camera != cg::kNoVehicleCamera);
		for (int i = 0; i < 30; ++i) {
			rig.frame(*f, v, inside);
		}
		CHECK(rig.audio->stats().interior_frames == 0);
		const double exterior_high = rig.band(6.25, 6.5, 2000.0f, 8000.0f);
		const double exterior_db = rig.rms(6.25, 6.5);
		v.occupants[0] = 7;
		for (int i = 0; i < 30; ++i) {
			rig.frame(*f, v, inside);
		}
		const double inside_high = rig.band(6.75, 7.0, 2000.0f, 8000.0f);
		const double inside_db = rig.rms(6.75, 7.0);
		std::printf("growler at the hull centre, someone else driving: %.1f dB (2-8 kHz %.1f dB); the own soldier "
					"driving, interior camera: %.1f dB (2-8 kHz %.1f dB)\n",
				exterior_db, exterior_high, inside_db, inside_high);
		CHECK(rig.audio->stats().interior_frames >= 29);
		CHECK(rig.audio->stats().starts == 1);
		rig.interior_cam = 0.0f;
		for (int i = 0; i < 30; ++i) {
			rig.frame(*f, v, inside);
		}
		rig.interior_cam = -1.0f;
		const double camera_off_high = rig.band(7.25, 7.5, 2000.0f, 8000.0f);
		const double camera_off_db = rig.rms(7.25, 7.5);
		std::printf("growler at the hull centre, the own soldier driving, InteriorCam alone set to 0: %.1f dB (2-8 kHz "
					"%.1f dB)\n",
				camera_off_db, camera_off_high);
		CHECK(std::fabs(camera_off_db - inside_db) > 1.0);
		v.occupants[0] = net::kNoVehicleOccupant;
		drive(v, model, 0.0f, 0.0f);
		for (int i = 0; i < 1200; ++i) {
			rig.frame(*f, v, outside);
		}
		const ba::VehicleAudioStats end = rig.audio->stats();
		for (int second = 8; second < 27; second += 2) {
			std::printf("growler after the driver left, %d..%d s: %.1f dB\n", second, second + 1,
					rig.rms(double(second), double(second + 1)));
		}
		std::printf("growler engine finished %.2f s after the driver left\n", rig.finished_s() - 7.5);
		CHECK(end.stops == 1);
		CHECK(end.ended == 1);
		CHECK(rig.finished_s() > 7.5);
		CHECK(end.live == 0);
		CHECK(end.push_failures == 0);
		CHECK(end.create_failures == 0);
		const double tail_db = rig.rms(26.5, 27.5);
		std::printf("growler drive: parked %.1f dB, idle %.1f dB, 15 m/s full throttle %.1f dB (2-8 kHz %.1f dB), "
					"interior %.1f dB (2-8 kHz %.1f dB), after the driver left %.1f dB; %llu starts, %llu updates, "
					"%llu stops, %llu ended, %llu interior frames\n",
				parked_db, idle_db, drive_db, outside_high, inside_db, inside_high, tail_db,
				(unsigned long long)end.starts, (unsigned long long)end.updates, (unsigned long long)end.stops,
				(unsigned long long)end.ended, (unsigned long long)end.interior_frames);
		CHECK(parked_db < -100.0);
		CHECK(idle_db > -60.0);
		CHECK(drive_db > idle_db + 3.0);
		CHECK(tail_db < -100.0);
		check_unchanged(*f);
	}

	TEST_CASE("the Growler's gunner turret: its traverse sound starts while it turns, manned or not, reads its speed "
			  "as RPM and stops when it stops") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		REQUIRE(f->assets.turret_programs[*kind].size() == 1);
		const auto [turret, program] = f->assets.turret_programs[*kind].front();
		DriveRig rig(*f);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.turret_count = uint8_t(f->level->kinds[*kind].armament->turrets.size());
		ba::VehicleListenerView view;
		view.listener.position = { 3.0f, 101.6f, 0.0f };
		view.listener.forward = { -1.0f, 0.0f, 0.0f };
		const uint32_t key = ba::vehicle_sound_key(*spawner, v.generation, 1u + uint32_t(turret));
		for (int i = 0; i < 30; ++i) {
			v.tick = sim::Tick(100 + i);
			v.turret_angle[size_t(turret)] = float(i - 30) * (std::numbers::pi_v<float> / 60.0f);
			rig.frame(*f, v, view);
		}
		CHECK(rig.audio->stats().starts == 1);
		const double still_db = rig.rms(0.0, 0.5);
		const int8_t seat = f->level->kinds[*kind].armament->turrets[size_t(turret)].seat;
		REQUIRE(seat > 0);
		v.occupants[size_t(seat)] = 5;
		float peak_rpm = 0.0f;
		for (int i = 0; i < 60; ++i) {
			v.tick = sim::Tick(130 + i);
			v.turret_angle[size_t(turret)] = float(i) * (std::numbers::pi_v<float> / 60.0f);
			rig.frame(*f, v, view);
			for (const ba::VehicleSoundSource &src : rig.sources) {
				if (src.key == key) {
					peak_rpm = std::max(peak_rpm, src.params[size_t(P::Rpm)]);
				}
			}
		}
		CHECK(rig.audio->handle_of(key, program) != ba::kNoInstance);
		CHECK(rig.audio->stats().starts == 1);
		const double turning_db = rig.rms(1.0, 1.5);
		for (int i = 0; i < 900; ++i) {
			v.tick = sim::Tick(190 + i);
			rig.frame(*f, v, view);
		}
		const ba::VehicleAudioStats end = rig.audio->stats();
		std::printf("growler turret finished %.2f s after it stopped turning\n", rig.finished_s() - 1.5);
		const double after_db = rig.rms(15.5, 16.5);
		std::printf("growler turret: unmanned %.1f dB, turning at %.2f rpm %.1f dB, stopped %.1f dB; %llu starts, %llu "
					"stops, %llu ended\n",
				still_db, double(peak_rpm), turning_db, after_db, (unsigned long long)end.starts,
				(unsigned long long)end.stops, (unsigned long long)end.ended);
		CHECK(peak_rpm == doctest::Approx(30.0f).epsilon(0.001));
		CHECK(end.stops == 1);
		CHECK(end.ended == 1);
		CHECK(rig.finished_s() > 1.5);
		CHECK(still_db > -70.0);
		CHECK(turning_db > -70.0);
		CHECK(after_db < -100.0);
		check_unchanged(*f);
	}
}

TEST_SUITE("audio-vehicles-drive") {
	TEST_CASE("the M1A2 and the T-90 at idle heard from their hull centres: the engine sets the HDR top, and the own "
			  "driver's interior camera brings in the interior chain") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		for (const char *blueprint : { "vehicles/m1a2/m1abrams", "vehicles/t90/t90" }) {
			CAPTURE(blueprint);
			const std::optional<uint16_t> kind = kind_of(*f->level, blueprint);
			REQUIRE(kind.has_value());
			const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
			REQUIRE(spawner.has_value());
			const sim::VehicleModel &model = *f->level->kinds[*kind].model;
			// WHY: the chains are compared on the fixed window; the HDR window shows where the engine puts the top
			// (notes R9-VS-vectors C and D).
			DriveRig rig(*f, false);
			DriveRig hdr(*f, true);
			host::PresentedVehicle v = parked(*f->level, *spawner);
			v.occupants[0] = 3;
			ba::VehicleListenerView view;
			const core::Transform rot = core::Transform::from_rotation_translation(v.rotation, core::Vec3{});
			const core::Vec3 origin = core::vec::sub(v.com_position, rot.transform_vector(model.center_of_mass));
			view.listener.position = core::vec::add(origin, f->level->kinds[*kind].box.centre);
			view.own_slot = 7;
			view.own_camera = sound_view_camera(*f, *kind, 0);
			REQUIRE(view.own_camera != cg::kNoVehicleCamera);
			for (int i = 0; i < 120; ++i) {
				rig.frame(*f, v, view);
				hdr.frame(*f, v, view);
			}
			const double exterior_db = rig.rms(1.0, 2.0);
			const float exterior_top = hdr.mixer->stats().window_top_db.load();
			v.occupants[0] = 7;
			for (int i = 0; i < 120; ++i) {
				rig.frame(*f, v, view);
				hdr.frame(*f, v, view);
			}
			const double interior_db = rig.rms(3.0, 4.0);
			const float interior_top = hdr.mixer->stats().window_top_db.load();
			rig.interior_cam = 0.0f;
			for (int i = 0; i < 120; ++i) {
				rig.frame(*f, v, view);
			}
			const double camera_off_db = rig.rms(5.0, 6.0);
			std::printf("%s idle at the hull centre: another driver %.1f dB (HDR top %.1f dB), the own soldier driving "
						"%.1f dB (HDR top %.1f dB), InteriorCam alone set to 0 %.1f dB\n",
					blueprint, exterior_db, double(exterior_top), interior_db, double(interior_top), camera_off_db);
			CHECK(rig.audio->stats().starts == 1);
			CHECK(rig.audio->stats().interior_frames >= 119);
			CHECK(exterior_top > hdr.window_min_top());
			CHECK(interior_top > hdr.window_min_top());
			CHECK(interior_db > exterior_db);
			CHECK(camera_off_db < interior_db);
		}
		check_unchanged(*f);
	}

	TEST_CASE("the engine and turret sounds take the presented vehicle's health as their Health input") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[0] = 3;
		ba::VehicleListenerView view;
		view.own_slot = 7;
		ba::VehicleSoundMemory memory;
		std::vector<ba::VehicleSoundSource> sources;
		for (const float health : { 1.0f, 0.4f, 0.0f }) {
			CAPTURE(health);
			v.health = health;
			const host::PresentedVehicle one[1] = { v };
			ba::vehicle_sound_sources(one, *f->level, f->assets, view, memory, sources);
			REQUIRE_FALSE(sources.empty());
			for (const ba::VehicleSoundSource &s : sources) {
				CHECK(s.params[size_t(P::Health)] == health);
			}
		}
		check_unchanged(*f);
	}

	TEST_CASE("present_vehicle keeps the wire's throttle filter and a bit per wheel in contact") {
		net::VehicleWire w;
		w.state.wheel_count = 4;
		w.state.wheels[0].in_contact = 1;
		w.state.wheels[2].in_contact = 1;
		w.state.wheels[3].in_contact = 1;
		w.state.driver.throttle_filter = -0.75f;
		const host::PresentedVehicle v = host::present_vehicle(w, 40);
		CHECK(v.throttle == -0.75f);
		CHECK(v.wheel_contact == 0b1101);
	}
}

namespace {

std::optional<float> patch_input(const ba::VehicleSoundSource &p_source, std::string_view p_name) {
	const uint32_t hash = uint32_t(cg::logic_port_id(p_name));
	for (size_t i = 0; i < ba::kVehicleSoundParams; ++i) {
		if (ba::vehicle_sound_param_hash(P(i)) == hash) {
			return p_source.params[i];
		}
	}
	return std::nullopt;
}

struct InputVector {
	const char *name;
	float value;
};

void check_inputs(const ba::VehicleSoundSource &p_source, std::initializer_list<InputVector> p_vector) {
	for (const InputVector &e : p_vector) {
		CAPTURE(e.name);
		const std::optional<float> got = patch_input(p_source, e.name);
		std::printf(
				"  %s = %s (notes %.6g)\n", e.name, got ? std::to_string(*got).c_str() : "not sent", double(e.value));
		REQUIRE(got.has_value());
		CHECK(*got == doctest::Approx(e.value).epsilon(1e-4).scale(1.0));
	}
}

std::array<float, 4> axis_rotation(int p_axis, float p_radians) {
	std::array<float, 4> q{ 0.0f, 0.0f, 0.0f, std::cos(0.5f * p_radians) };
	q[size_t(p_axis)] = std::sin(0.5f * p_radians);
	return q;
}

const ba::VehicleSoundSource &engine_source(const std::vector<ba::VehicleSoundSource> &p_sources, uint32_t p_key) {
	const auto it = std::find_if(
			p_sources.begin(), p_sources.end(), [&](const ba::VehicleSoundSource &s) { return s.key == p_key; });
	REQUIRE(it != p_sources.end());
	return *it;
}

void set_spring(host::PresentedVehicle &r_v, const sim::VehicleModel &p_model, float p_compression) {
	for (size_t i = 0; i < p_model.wheel_count; ++i) {
		r_v.suspension_length[i] = p_model.wheels[i].suspension_max * (1.0f - p_compression);
	}
}

void roll_wheels(host::PresentedVehicle &r_v, const sim::VehicleModel &p_model, float p_speed) {
	for (size_t i = 0; i < p_model.wheel_count; ++i) {
		r_v.wheel_spin[i] = p_model.wheels[i].radius > 0.0f ? p_speed / p_model.wheels[i].radius : 0.0f;
	}
}

}

TEST_SUITE("audio-vehicles-inputs") {
	TEST_CASE(
			"R5-VS4 A: the M1A2's engine patch inputs for its own driver at idle and climbing 10 degrees at 20 km/h") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		const sim::VehicleModel &model = *f->level->kinds[*kind].model;
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[0] = 7;
		set_spring(v, model, 0.2f);
		const host::LevelVehicleKind &tank = f->level->kinds[*kind];
		const std::vector<uint32_t> &wired = f->assets.defs[*kind].engines.front().first_person_cameras;
		std::printf("M1A2 cameras feeding UseFirstPersonSounds:");
		for (const uint32_t c : wired) {
			std::printf(" %u", c);
		}
		std::printf("\n");
		CHECK(wired.size() == 4);
		uint32_t driver_view = cg::kNoVehicleCamera, driver_chase = cg::kNoVehicleCamera;
		uint32_t gunner_view = cg::kNoVehicleCamera;
		uint8_t gunner_seat = 0;
		for (size_t s = 0; s < tank.seat_defs.size(); ++s) {
			for (const cg::VehicleCameraDef &c : tank.seat_defs[s].cameras) {
				const bool feeds = std::find(wired.begin(), wired.end(), c.instance) != wired.end();
				std::printf("  seat %zu camera %u %s, %s\n", s, c.instance, c.first_person ? "first person" : "chase",
						feeds ? "feeds the engine" : "does not feed the engine");
				CHECK(feeds == c.first_person);
				if (s == 0 && c.first_person && driver_view == cg::kNoVehicleCamera) {
					driver_view = c.instance;
				}
				if (s == 0 && !c.first_person && driver_chase == cg::kNoVehicleCamera) {
					driver_chase = c.instance;
				}
				if (s > 0 && feeds && gunner_view == cg::kNoVehicleCamera) {
					gunner_view = c.instance;
					gunner_seat = uint8_t(s);
				}
			}
		}
		REQUIRE(driver_view != cg::kNoVehicleCamera);
		REQUIRE(driver_chase != cg::kNoVehicleCamera);
		REQUIRE(gunner_view != cg::kNoVehicleCamera);
		ba::VehicleListenerView view;
		view.own_slot = 7;
		view.own_camera = driver_view;
		const core::Transform rot = core::Transform::from_rotation_translation(v.rotation, core::Vec3{});
		view.listener.position =
				core::vec::add(core::vec::sub(v.com_position, rot.transform_vector(model.center_of_mass)),
						f->level->kinds[*kind].box.centre);
		ba::VehicleSoundMemory memory;
		std::vector<ba::VehicleSoundSource> sources;
		const uint32_t key = ba::vehicle_sound_key(*spawner, v.generation, ba::kVehicleEngineSound);
		for (int i = 0; i < 60; ++i) {
			v.tick = sim::Tick(100 + i);
			const host::PresentedVehicle one[1] = { v };
			ba::vehicle_sound_sources(one, *f->level, f->assets, view, memory, sources);
		}
		std::printf("M1A2 A1 idle, own driver in the first-person view:\n");
		check_inputs(engine_source(sources, key),
				{ { "Velocity", 0.0f }, { "Throttle", 0.0f }, { "Load", 0.0f }, { "Gear", 0.0f }, { "RPM", 0.0f },
						{ "Slip", 0.0f }, { "SpringCompression", 0.2f }, { "Contact", 1.0f },
						{ "AngularVelocity", 0.0f }, { "Roll", 0.0f }, { "Tilt", 0.0f }, { "GForce", 1.0f },
						{ "Health", 1.0f }, { "DisabledDamageThreshold", 0.5f }, { "InDriverPos", 1.0f },
						{ "LocalPlayerInVehicle", 1.0f }, { "InteriorCam", 1.0f }, { "RelativeVelocity", 0.0f },
						{ "Boost", 0.0f } });
		const auto one_view = [&](uint32_t p_camera) {
			view.own_camera = p_camera;
			const host::PresentedVehicle one[1] = { v };
			ba::vehicle_sound_sources(one, *f->level, f->assets, view, memory, sources);
			return engine_source(sources, key);
		};
		std::printf("M1A2, the same driver in the chase camera:\n");
		check_inputs(one_view(driver_chase), { { "InteriorCam", 0.0f }, { "LocalPlayerInVehicle", 1.0f } });
		v.occupants[0] = 3;
		v.occupants[gunner_seat] = 7;
		std::printf(
				"M1A2, the own soldier in seat %u's first-person view, someone else driving:\n", unsigned(gunner_seat));
		check_inputs(one_view(gunner_view),
				{ { "InteriorCam", 1.0f }, { "LocalPlayerInVehicle", 1.0f }, { "InDriverPos", 1.0f } });
		v.occupants[gunner_seat] = net::kNoVehicleOccupant;
		v.occupants[0] = 7;
		view.own_camera = driver_view;
		const float pitch = 10.0f * std::numbers::pi_v<float> / 180.0f;
		v.rotation = axis_rotation(0, -pitch);
		const core::Transform climb = core::Transform::from_rotation_translation(v.rotation, core::Vec3{});
		const float speed = 20.0f / 3.6f;
		v.linear_velocity = core::vec::scale(climb.forward, speed);
		view.listener.velocity = v.linear_velocity;
		roll_wheels(v, model, speed);
		v.throttle = 1.0f;
		v.gear = 1;
		v.engine_rpm = 700.0f;
		for (int i = 0; i < 60; ++i) {
			v.tick = sim::Tick(200 + i);
			const host::PresentedVehicle one[1] = { v };
			ba::vehicle_sound_sources(one, *f->level, f->assets, view, memory, sources);
		}
		std::printf("M1A2 A5 full throttle, 20 km/h, climbing 10 degrees:\n");
		check_inputs(engine_source(sources, key),
				{ { "Velocity", speed }, { "Throttle", 1.0f }, { "Gear", 1.0f }, { "RPM", 700.0f },
						{ "Tilt", std::sin(pitch) }, { "Roll", 0.5f * (1.0f - std::cos(pitch)) },
						{ "Load", std::asin(std::sin(pitch)) * 4.0f / std::numbers::pi_v<float> }, { "Slip", 0.0f },
						{ "Contact", 1.0f }, { "GForce", 1.0f }, { "RelativeVelocity", 0.0f } });
		check_unchanged(*f);
	}

	TEST_CASE("R5-VS4 B: the Growler's engine patch inputs with wheels in the air, yawing on its side, and passing an "
			  "outside listener") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		const sim::VehicleModel &model = *f->level->kinds[*kind].model;
		REQUIRE(model.wheel_count == 4);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[0] = 3;
		set_spring(v, model, 0.25f);
		ba::VehicleListenerView view;
		view.listener.position = { 30.0f, 100.0f, 0.0f };
		view.own_slot = 7;
		ba::VehicleSoundMemory memory;
		std::vector<ba::VehicleSoundSource> sources;
		const uint32_t key = ba::vehicle_sound_key(*spawner, v.generation, ba::kVehicleEngineSound);
		const auto run = [&](sim::Tick p_from) {
			for (int i = 0; i < 60; ++i) {
				v.tick = p_from + sim::Tick(i);
				const host::PresentedVehicle one[1] = { v };
				ba::vehicle_sound_sources(one, *f->level, f->assets, view, memory, sources);
			}
			return engine_source(sources, key);
		};
		float speed = 30.0f / 3.6f;
		v.linear_velocity = { 0.0f, 0.0f, speed };
		roll_wheels(v, model, speed);
		v.throttle = 0.5f;
		v.wheel_contact = 0b1110;
		std::printf("Growler B5, one wheel in the air at 30 km/h, someone else driving:\n");
		check_inputs(run(100),
				{ { "Contact", 1.0f }, { "Slip", 1.0f }, { "SpringCompression", 0.25f }, { "InDriverPos", 1.0f },
						{ "LocalPlayerInVehicle", 0.0f }, { "InteriorCam", 0.0f },
						{ "DisabledDamageThreshold", 0.6f } });
		speed = 50.0f / 3.6f;
		v.linear_velocity = { 0.0f, 0.0f, speed };
		roll_wheels(v, model, speed);
		v.wheel_contact = 0;
		std::printf("Growler B6, all four wheels in the air at 50 km/h:\n");
		check_inputs(run(200), { { "Contact", 0.0f }, { "Slip", 4.0f } });
		const float roll = 20.0f * std::numbers::pi_v<float> / 180.0f;
		v.rotation = axis_rotation(2, roll);
		v.linear_velocity = {};
		roll_wheels(v, model, 0.0f);
		v.angular_velocity = { 0.0f, 0.5f, 0.0f };
		v.wheel_contact = 0b1111;
		std::printf("Growler on its side by 20 degrees, yawing at 0.5 rad/s:\n");
		check_inputs(run(300),
				{ { "AngularVelocity", 0.5f }, { "Roll", 0.5f * (1.0f - std::cos(roll)) }, { "Tilt", 0.0f },
						{ "Slip", 0.0f } });
		v.rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
		v.angular_velocity = {};
		speed = 60.0f / 3.6f;
		v.linear_velocity = { 0.0f, 0.0f, speed };
		roll_wheels(v, model, speed);
		std::printf("Growler B7, passing a standing outside listener at 60 km/h:\n");
		check_inputs(run(400),
				{ { "RelativeVelocity", speed }, { "Velocity", speed }, { "InteriorCam", 0.0f },
						{ "LocalPlayerInVehicle", 0.0f }, { "InDriverPos", 1.0f } });
		check_unchanged(*f);
	}

	TEST_CASE("R5-VS1 Rule 1: the engine sound lives from the driver's entry to the end of its stop sound; a re-entry "
			  "in the tail posts Start on the same sound, and every input change is sent") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		const sim::VehicleModel &model = *f->level->kinds[*kind].model;
		DriveRig rig(*f);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		ba::VehicleListenerView outside;
		outside.listener.position = { 10.0f, 101.6f, 0.0f };
		outside.own_slot = 7;
		v.occupants[0] = 3;
		for (int i = 0; i < 120; ++i) {
			rig.frame(*f, v, outside);
		}
		CHECK(rig.audio->stats().starts == 1);
		const uint64_t updates = rig.audio->stats().updates;
		drive(v, model, 1.0f, 0.5f);
		rig.frame(*f, v, outside);
		const uint64_t moved = rig.audio->stats().updates;
		v.linear_velocity.z += 0.01f;
		rig.frame(*f, v, outside);
		std::printf("Growler inputs sent: %llu at idle, %llu after a 1 m/s move, %llu after a further 0.01 m/s\n",
				(unsigned long long)updates, (unsigned long long)moved, (unsigned long long)rig.audio->stats().updates);
		CHECK(rig.audio->stats().updates > moved);
		v.occupants[0] = net::kNoVehicleOccupant;
		for (int i = 0; i < 6; ++i) {
			rig.frame(*f, v, outside);
		}
		CHECK(rig.audio->stats().stops == 1);
		v.occupants[0] = 3;
		for (int i = 0; i < 60; ++i) {
			rig.frame(*f, v, outside);
		}
		std::printf("Growler engine after a re-entry 0.1 s into its stop sound: %llu sounds started, %llu stops, %llu "
					"ended, %u live\n",
				(unsigned long long)rig.audio->stats().starts, (unsigned long long)rig.audio->stats().stops,
				(unsigned long long)rig.audio->stats().ended, rig.audio->stats().live);
		CHECK(rig.audio->stats().starts == 1);
		CHECK(rig.audio->stats().live == 1);
		check_unchanged(*f);
	}

	TEST_CASE("R5-VS1 Rule 7: the Growler mount's spin sound starts when it turns at 0.1 rpm or more and stops when it "
			  "slows below 0.1 rpm, manned or not") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		REQUIRE(f->assets.turret_programs[*kind].size() == 1);
		const auto [turret, program] = f->assets.turret_programs[*kind].front();
		DriveRig rig(*f);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.turret_count = uint8_t(f->level->kinds[*kind].armament->turrets.size());
		ba::VehicleListenerView view;
		view.listener.position = { 3.0f, 101.6f, 0.0f };
		const uint32_t key = ba::vehicle_sound_key(*spawner, v.generation, 1u + uint32_t(turret));
		float angle = 0.0f;
		const auto turn = [&](float p_rpm, int p_ticks, sim::Tick p_from) {
			float rpm = 0.0f;
			for (int i = 0; i < p_ticks; ++i) {
				v.tick = p_from + sim::Tick(i);
				angle += p_rpm / 9.549296f / float(sim::kSimHz);
				v.turret_angle[size_t(turret)] = angle;
				rig.frame(*f, v, view);
				for (const ba::VehicleSoundSource &src : rig.sources) {
					if (src.key == key) {
						rpm = src.params[size_t(P::Rpm)];
					}
				}
			}
			return rpm;
		};
		turn(0.05f, 30, 100);
		const uint64_t slow = rig.audio->stats().starts;
		const float rpm = turn(0.5f, 30, 130);
		std::printf("Growler mount, unmanned: 0.05 rpm gives %llu starts; 0.5 rpm gives %llu starts, RPM input %.4f\n",
				(unsigned long long)slow, (unsigned long long)rig.audio->stats().starts, double(rpm));
		CHECK(slow == 0);
		CHECK(rig.audio->stats().starts == 1);
		CHECK(rig.audio->handle_of(key, program) != ba::kNoInstance);
		CHECK(rpm == doctest::Approx(0.5f).epsilon(0.01));
		turn(0.0f, 10, 160);
		CHECK(rig.audio->stats().stops == 1);
		check_unchanged(*f);
	}

	TEST_CASE("an engine instance the mixer culls while its driver is in is made again and Started; one that finished "
			  "is not") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		DriveRig rig(*f);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[0] = 3;
		ba::VehicleListenerView view;
		view.own_slot = 7;
		view.listener.position = { 10.0f, 101.6f, 0.0f };
		for (int i = 0; i < 30; ++i) {
			rig.frame(*f, v, view);
		}
		const uint32_t key = ba::vehicle_sound_key(*spawner, v.generation, ba::kVehicleEngineSound);
		const uint16_t program = f->assets.engine_program[*kind];
		const auto lose = [&](ba::MixerCutKind p_kind) {
			ba::MixerCutEvent e;
			e.kind = p_kind;
			e.handle = rig.audio->handle_of(key, program);
			REQUIRE(e.handle != ba::kNoInstance);
			rig.audio->on_cut(e);
			for (int i = 0; i < 3; ++i) {
				rig.frame(*f, v, view);
			}
			return rig.audio->handle_of(key, program) != ba::kNoInstance;
		};
		CHECK(lose(ba::MixerCutKind::Cull));
		CHECK(rig.audio->stats().starts == 2);
		CHECK(rig.audio->stats().start_events == 2);
		CHECK_FALSE(lose(ba::MixerCutKind::Finish));
		CHECK(rig.audio->stats().starts == 2);
		check_unchanged(*f);
	}

	TEST_CASE("R5-AU1 Rule 1: a Growler engine started with the listener 2 km away is heard once the listener comes to "
			  "10 m, its unlocked distance crossfader groups starting as they come into range") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		const auto heard = [&](float p_start_m) {
			DriveRig rig(*f);
			host::PresentedVehicle v = parked(*f->level, *spawner);
			v.occupants[0] = 3;
			ba::VehicleListenerView view;
			view.own_slot = 7;
			view.listener.position = core::vec::add(v.com_position, core::Vec3{ p_start_m, 0.0f, 0.0f });
			for (int i = 0; i < 30; ++i) {
				rig.frame(*f, v, view);
			}
			view.listener.position = core::vec::add(v.com_position, core::Vec3{ 10.0f, 0.0f, 0.0f });
			for (int i = 0; i < 90; ++i) {
				rig.frame(*f, v, view);
			}
			CHECK(rig.audio->stats().starts == 1);
			float peak = 0.0f;
			for (size_t s = size_t(ba::kMixRate) * 2; s < rig.tap.mix.size(); ++s) {
				peak = std::max(peak, std::fabs(rig.tap.mix[s]));
			}
			std::printf("Growler idle started with the listener %.0f m away, then heard at 10 m: peak %.4f, %.1f dB\n",
					double(p_start_m), double(peak), rig.rms(1.0, 1.5));
			return peak;
		};
		CHECK(heard(10.0f) > ba::kAudibleStep);
		CHECK(heard(2000.0f) > ba::kAudibleStep);
	}

	TEST_CASE("the M1A2 engine patch's DeltaGroup reads 0.4 the update SpringCompression steps from 0.2 to 0.6") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::shared_ptr<const ca::SoundProgram> &program = f->assets.programs[f->assets.engine_program[*kind]];
		std::vector<uint16_t> deltas;
		for (const ca::SoundNode &n : program->nodes) {
			if (n.type != ca::SoundNodeType::Delta) {
				continue;
			}
			for (uint16_t c = 0; c < n.children_count; ++c) {
				const ca::SoundNode &g = program->child_nodes[program->children[n.children_begin + c]];
				deltas.push_back(program->ports[g.ports_begin + ca::port::DeltaGroupDelta].reg);
			}
		}
		REQUIRE(deltas.size() == 1);
		REQUIRE(deltas.front() != ca::kNoRegister);
		core::Result<std::unique_ptr<ba::PatchInstance>> inst =
				ba::PatchInstance::create(program, f->bank, f->tuning, 1, ba::kMixRate);
		REQUIRE(inst.ok());
		const uint32_t spring = ba::vehicle_sound_param_hash(P::SpringCompression);
		(*inst)->set_parameter(spring, 0.2f);
		(*inst)->evaluate(1.0 / 60.0);
		(*inst)->evaluate(1.0 / 60.0);
		const float before = (*inst)->value(deltas.front());
		(*inst)->set_parameter(spring, 0.6f);
		(*inst)->evaluate(1.0 / 60.0);
		const float step = (*inst)->value(deltas.front());
		std::printf(
				"M1A2 engine patch Delta: %.3f at rest, %.3f on the 0.2 -> 0.6 update\n", double(before), double(step));
		CHECK(before == 0.0f);
		CHECK(step == doctest::Approx(0.4f));
	}

	TEST_CASE("the M1A2 engine patch's body impact: a SpringCompression step from 0.2 to 0.6 is heard at 10 m through "
			  "Delta, Condition, the locked MultiCrossfader, EventGate and the impact samplers") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		const sim::VehicleModel &model = *f->level->kinds[*kind].model;
		const auto compress = [&](host::PresentedVehicle &r_v, float p_compression) {
			for (size_t i = 0; i < model.wheel_count; ++i) {
				r_v.suspension_length[i] = model.wheels[i].suspension_max * (1.0f - p_compression);
			}
		};
		for (const float speed : { 0.0f, 10.0f }) {
			CAPTURE(speed);
			DriveRig still(*f), bumped(*f);
			host::PresentedVehicle v = parked(*f->level, *spawner);
			v.occupants[0] = 3;
			drive(v, model, speed, speed > 0.0f ? 1.0f : 0.0f);
			ba::VehicleListenerView view;
			view.own_slot = 7;
			view.listener.position = core::vec::add(v.com_position, core::Vec3{ 10.0f, 0.0f, 0.0f });
			compress(v, 0.2f);
			constexpr int kSettle = 60, kAfter = 30;
			for (int i = 0; i < kSettle; ++i) {
				still.frame(*f, v, view);
				bumped.frame(*f, v, view);
			}
			host::PresentedVehicle bump = v;
			compress(bump, 0.6f);
			for (int i = 0; i < kAfter; ++i) {
				still.frame(*f, v, view);
				bumped.frame(*f, bump, view);
			}
			REQUIRE(still.tap.mix.size() == bumped.tap.mix.size());
			const size_t step_at = size_t(kSettle) * kFrames * 2;
			float before = 0.0f, after = 0.0f, engine = 0.0f;
			for (size_t s = 0; s < still.tap.mix.size(); ++s) {
				const float d = std::fabs(bumped.tap.mix[s] - still.tap.mix[s]);
				(s < step_at ? before : after) = std::max(s < step_at ? before : after, d);
				engine = std::max(engine, std::fabs(still.tap.mix[s]));
			}
			std::printf("M1A2 at %.0f m/s heard at 10 m: the 0.2 -> 0.6 SpringCompression step adds a peak of %.4f in "
						"0.5 s (engine alone peaks at %.4f)\n",
					double(speed), double(after), double(engine));
			CHECK(before == 0.0f);
			CHECK(after > ba::kAudibleStep);
		}
		check_unchanged(*f);
	}
}
namespace {

using Op = ba::WeaponSoundOp;
using OpKind = ba::WeaponSoundOpKind;

Op post_op(uint32_t p_hash) {
	return Op{ OpKind::Post, p_hash, 0.0f };
}

Op set_op(uint32_t p_hash, float p_value) {
	return Op{ OpKind::Set, p_hash, p_value };
}

std::vector<uint32_t> posts(const std::vector<Op> &p_ops) {
	std::vector<uint32_t> out;
	for (const Op &o : p_ops) {
		if (o.kind == OpKind::Post) {
			out.push_back(o.hash);
		}
	}
	return out;
}

std::optional<float> set_value(const std::vector<Op> &p_ops, uint32_t p_hash) {
	std::optional<float> v;
	for (const Op &o : p_ops) {
		if (o.kind == OpKind::Set && o.hash == p_hash) {
			v = o.value;
		}
	}
	return v;
}

bool has_kind(const std::vector<Op> &p_ops, OpKind p_kind) {
	return std::any_of(p_ops.begin(), p_ops.end(), [&](const Op &o) { return o.kind == p_kind; });
}

std::vector<Op> step(ba::WeaponSoundState &r_s, bool p_playing) {
	std::vector<Op> out;
	r_s.update(p_playing, out);
	return out;
}

std::vector<Op> playing_inputs(float p_logic, bool p_p, bool p_a, bool p_b, float p_heat = 0.0f) {
	return { set_op(ba::kHashFireLogicType, p_logic), set_op(ba::kHashIsFirstPerson, p_p ? 1.0f : 0.0f),
		set_op(ba::kHashOwnerSameTeam, p_a ? 1.0f : 0.0f), set_op(ba::kHashOwnerLocal, p_b ? 1.0f : 0.0f),
		set_op(ba::kHashOverheatLevel, p_heat), set_op(ba::kHashLockAmount, 0.0f), set_op(ba::kHashWeaponFlag, 1.0f) };
}

std::vector<Op> joined(std::vector<Op> p_a, const std::vector<Op> &p_b) {
	p_a.insert(p_a.end(), p_b.begin(), p_b.end());
	return p_a;
}

}

namespace {

struct WeaponRig {
	struct Peak final : ba::MixTap {
		float peak = 0.0f;
		void on_block(const float *p, uint32_t n, uint64_t) override {
			for (size_t i = 0; i < size_t(n) * 2; ++i) {
				peak = std::max(peak, std::fabs(p[i]));
			}
		}
	} tap;
	ba::KitAudioSources kits;
	std::shared_ptr<const ba::WeaponAudioTable> table;
	std::shared_ptr<const ca::WaveBank> bank;
	std::unique_ptr<ba::MixerCore> mixer;
	std::unique_ptr<ba::OneShotPool> pool;
	std::unique_ptr<ba::SimMixerClock> clock;
	std::unique_ptr<ba::WeaponAudioRouter> router;
	ba::ListenerState listener;
	sim::weapons::SimTime render = 2000 * sim::weapons::kTimeUnitsPerTick;
	std::vector<float> buffer = std::vector<float>(size_t(ba::kMixRate / sim::kSimHz) * 2);
	std::vector<ba::MixerCutEvent> cuts;
	bool crews = false;
	uint8_t own_team = 0;
	std::vector<uint32_t> vehicles;
	std::vector<ba::VehicleCrewSeat> seats;
	std::vector<ba::VehicleWeaponPose> poses;
	std::vector<ba::VehicleWeaponOp> ops;

	explicit WeaponRig(const VehicleFixture &p_f) {
		kits.sources.resize(3);
		ba::add_vehicle_weapon_sounds(kits, p_f.level->weapons);
		core::Result<ba::WeaponAudioTable> t = ba::load_weapon_audio(p_f.db->level->db(), kits.sources, ba::kMixRate);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		table = std::make_shared<const ba::WeaponAudioTable>(std::move(*t));
		std::vector<std::shared_ptr<const ca::SoundProgram>> programs;
		for (const ba::WeaponAudioDef &d : table->defs) {
			if (d.program) {
				programs.push_back(d.program);
			}
		}
		core::Result<std::vector<ca::SoundWaveInfo>> waves = ba::read_program_waves(p_f.db->level->db(), programs);
		REQUIRE_MESSAGE(waves.ok(), (waves.ok() ? std::string() : waves.error().message));
		core::Result<std::shared_ptr<const ca::WaveBank>> b = ca::WaveBank::load(
				*p_f.mount.install, p_f.db->level->mount(), std::move(*waves), ca::WaveBankOptions{});
		REQUIRE_MESSAGE(b.ok(), (b.ok() ? std::string() : b.error().message));
		bank = *b;
		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(p_f.tuning);
		ba::MixerConfig mc = ba::game_mixer_config(p_f.tuning, sizes, 8192);
		mixer = std::make_unique<ba::MixerCore>(mc);
		mixer->set_tap(&tap);
		mixer->record_cuts(true);
		pool = std::make_unique<ba::OneShotPool>(sizes.one_shots);
		clock = std::make_unique<ba::SimMixerClock>(*mixer);
		router = std::make_unique<ba::WeaponAudioRouter>(*mixer, table, bank, p_f.tuning, *pool);
		listener.position = { 0.0f, 101.6f, 0.0f };
	}
	~WeaponRig() { router.reset(); }

	uint16_t def_of(const VehicleFixture &p_f, std::string_view p_variant) const {
		for (size_t i = 0; i < p_f.level->weapons.size(); ++i) {
			if (p_f.level->weapons[i].variant == p_variant) {
				return uint16_t(3 + i);
			}
		}
		FAIL("no vehicle weapon " << p_variant);
		return 0;
	}

	present::PresentEvent shot(uint8_t p_slot, uint16_t p_def, uint32_t p_id) const {
		present::PresentEvent e;
		e.kind = present::PresentKind::RemoteShot;
		e.timeline = present::PresentTimeline::Render;
		e.flags = present::flags::kVehicle;
		e.slot = p_slot;
		e.def = p_def;
		e.id = p_id;
		e.time = render;
		e.pos[0] = 0.0f;
		e.pos[1] = 102.0f;
		e.pos[2] = 20.0f;
		e.dir[2] = 1.0f;
		return e;
	}

	void frame(std::span<const present::PresentEvent> p_events = {}) {
		present::PresentClock now;
		now.predicted_valid = now.render_valid = true;
		now.predicted = render;
		now.render = render;
		clock->set_now(now);
		router->set_listener(listener);
		if (crews) {
			router->set_vehicle_crews(own_team, vehicles, seats, poses);
		}
		router->on_events(p_events, *clock);
		router->on_others({}, {}, {}, *clock);
		router->update(0);
		router->take_vehicle_weapon_ops(ops);
		mixer->mix(buffer.data(), uint32_t(buffer.size() / 2));
		std::array<ba::MixerCutEvent, 64> batch;
		for (size_t n = mixer->poll_cuts(batch); n > 0; n = mixer->poll_cuts(batch)) {
			cuts.insert(cuts.end(), batch.begin(), batch.begin() + std::ptrdiff_t(n));
		}
		render += sim::weapons::kTimeUnitsPerTick;
	}

	std::vector<Op> ops_of(uint8_t p_slot, uint16_t p_def) {
		std::vector<Op> out;
		for (const ba::VehicleWeaponOp &o : ops) {
			if (o.slot == p_slot && o.def == p_def) {
				out.push_back(o.op);
			}
		}
		return out;
	}

	std::vector<Op> take(uint8_t p_slot, uint16_t p_def) {
		std::vector<Op> out = ops_of(p_slot, p_def);
		ops.clear();
		return out;
	}

	size_t requests(std::string_view p_program) const {
		return size_t(std::count_if(cuts.begin(), cuts.end(), [&](const ba::MixerCutEvent &e) {
			return e.kind == ba::MixerCutKind::Request &&
					std::string_view(e.program).find(p_program) != std::string_view::npos;
		}));
	}
};

}

TEST_SUITE("audio-vehicles-weapon-events") {
	TEST_CASE("R5-VS3 Rule 2: one update posts Reload, ReloadEnd, Action, Fire, Bolt, one ShotFired, LockOn and "
			  "FireStopped in that order, then sets the playing inputs") {
		ba::WeaponSoundState s;
		const ba::WeaponSoundOwner own{ true, true, true };
		s.reload_start(true, true);
		s.reload_end();
		s.action(ba::kFireModeAction, 0.0f, 0);
		s.fire_start(own);
		s.bolt();
		s.shot();
		s.lock_on(own, 0.25f);
		s.fire_end();
		REQUIRE(s.wants_handle());
		const std::vector<Op> ops = step(s, true);
		const std::vector<Op> expect =
				joined({ set_op(ba::kHashIsShortReload, 1.0f), post_op(ba::kHashReload), post_op(ba::kHashReloadEnd),
							   set_op(ba::kHashActionType, 6.0f), set_op(ba::kHashZoomLevel, 0.0f),
							   post_op(ba::kHashAction), post_op(ba::kHashFire), post_op(ba::kHashBolt),
							   post_op(ba::kHashShotFired), post_op(ba::kHashLockOn), post_op(ba::kHashFireStopped) },
						{ set_op(ba::kHashFireLogicType, 0.0f), set_op(ba::kHashIsFirstPerson, 1.0f),
								set_op(ba::kHashOwnerSameTeam, 1.0f), set_op(ba::kHashOwnerLocal, 1.0f),
								set_op(ba::kHashOverheatLevel, 0.0f), set_op(ba::kHashLockAmount, 0.25f),
								set_op(ba::kHashWeaponFlag, 1.0f) });
		CHECK(ops == expect);
		CHECK_FALSE(s.wants_handle());
		CHECK(posts(step(s, true)).empty());
	}

	TEST_CASE("R5-VS3 test vector: the M1A2 cannon fired once by its local gunner in first person posts Fire, "
			  "ShotFired and FireStopped in one update; a reload reports short only in first person") {
		ba::WeaponSoundState s;
		CHECK_FALSE(s.wants_handle());
		s.set_fire_logic(0);
		s.fire_start({ true, true, true });
		s.shot();
		s.fire_end();
		CHECK(s.queued_shots() == 1);
		const std::vector<Op> ops = step(s, true);
		CHECK(ops ==
				joined({ post_op(ba::kHashFire), post_op(ba::kHashShotFired), post_op(ba::kHashFireStopped) },
						playing_inputs(0.0f, true, true, true)));
		CHECK_FALSE(s.firing());
		s.reload_start(true, true);
		CHECK(step(s, true) ==
				joined({ set_op(ba::kHashIsShortReload, 1.0f), post_op(ba::kHashReload) },
						playing_inputs(0.0f, true, true, true)));
		s.reload_start(false, true);
		CHECK(set_value(step(s, true), ba::kHashIsShortReload) == 0.0f);
		s.reload_end();
		CHECK(posts(step(s, true)) == std::vector<uint32_t>{ ba::kHashReloadEnd });
	}

	TEST_CASE("R5-VS3 test vector: a remote coax with three shots before one update and a trigger release spreads "
			  "one ShotFired per update and posts FireStopped after the last") {
		ba::WeaponSoundState s;
		const ba::WeaponSoundOwner remote{ false, true, false };
		s.fire_start(remote);
		s.shot();
		s.shot();
		s.shot();
		s.trigger_release();
		CHECK(s.ending());
		CHECK(posts(step(s, true)) == std::vector<uint32_t>{ ba::kHashFire, ba::kHashShotFired });
		CHECK(s.queued_shots() == 2);
		CHECK(posts(step(s, true)) == std::vector<uint32_t>{ ba::kHashShotFired });
		const std::vector<Op> last = step(s, true);
		CHECK(posts(last) == std::vector<uint32_t>{ ba::kHashShotFired, ba::kHashFireStopped });
		CHECK(set_value(last, ba::kHashFireLogicType) == 2.0f);
		CHECK(set_value(last, ba::kHashOwnerLocal) == 0.0f);
		CHECK(posts(step(s, true)).empty());
	}

	TEST_CASE("R5-VS3 test vector: the local gunner's own coax is not ended by the trigger release once it fired; "
			  "the fire end does, and FireStopped follows once every ShotFired is out") {
		ba::WeaponSoundState s;
		s.fire_start({ true, true, true });
		s.shot();
		s.shot();
		s.trigger_release();
		CHECK_FALSE(s.ending());
		CHECK(posts(step(s, true)) == std::vector<uint32_t>{ ba::kHashFire, ba::kHashShotFired });
		s.fire_end();
		CHECK(posts(step(s, true)) == std::vector<uint32_t>{ ba::kHashShotFired, ba::kHashFireStopped });
		s.fire_start({ true, true, true });
		s.trigger_release();
		CHECK(s.ending());
		CHECK(posts(step(s, true)) == std::vector<uint32_t>{ ba::kHashFire, ba::kHashFireStopped });
	}

	TEST_CASE("R5-VS3 test vector: a remote enemy HMG sends P, A and B as 0 and gives its handle up once it stops "
			  "playing; the local gunner keeps his; a destroyed weapon still playing posts FireStopped and its end "
			  "event and plays out detached") {
		ba::WeaponSoundState enemy;
		enemy.fire_start({ false, false, false });
		enemy.shot();
		enemy.trigger_release();
		const std::vector<Op> ops = step(enemy, true);
		CHECK(ops ==
				joined({ post_op(ba::kHashFire), post_op(ba::kHashShotFired), post_op(ba::kHashFireStopped) },
						playing_inputs(2.0f, false, false, false)));
		CHECK(step(enemy, false) == std::vector<Op>{ Op{ OpKind::Release, 0, 0.0f } });
		ba::WeaponSoundState own;
		own.fire_start({ false, true, true });
		CHECK(step(own, false) == std::vector<Op>{ post_op(ba::kHashFire) });
		ba::WeaponSoundState gone;
		gone.fire_start({ false, true, false });
		gone.shot();
		std::vector<Op> out;
		gone.destroyed(true, out);
		CHECK(out ==
				std::vector<Op>{
						post_op(ba::kHashFireStopped), post_op(ba::kHashWeaponGone), Op{ OpKind::Detach, 0, 0.0f } });
		CHECK(gone.queued_shots() == 0);
		CHECK_FALSE(gone.firing());
		out.clear();
		gone.destroyed(false, out);
		CHECK(out == std::vector<Op>{ Op{ OpKind::Release, 0, 0.0f } });
	}

	TEST_CASE("R5-VS3 through the router: the local gunner's remote HMG keeps one patch instance across three bursts "
			  "fired while its tail plays") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		WeaponRig rig(*f);
		const uint16_t hmg = rig.def_of(*f, "vehicles/common/weapondata/tank_remote_hmg_firing");
		rig.router->set_own_slot(4);
		rig.router->set_own_first_person(true);
		const int every = std::max(1, int(std::lround(rig.table->defs[hmg].shot_interval_s * double(sim::kSimHz))));
		uint32_t id = 100;
		for (int burst = 0; burst < 3; ++burst) {
			for (int round = 0; round < 5; ++round) {
				const present::PresentEvent e = rig.shot(4, hmg, id++);
				rig.frame(std::span<const present::PresentEvent>(&e, 1));
				for (int i = 1; i < every; ++i) {
					rig.frame();
				}
			}
			for (int i = 0; i < int(sim::kSimHz) / 2; ++i) {
				rig.frame();
			}
		}
		std::printf("remote HMG instance requests over three bursts: %zu\n", rig.requests("hmg_remotegun"));
		CHECK(rig.requests("hmg_remotegun") == 1);
	}

	TEST_CASE("R5-VS3 through the router: P, A and B from the crews, the data's fire logic, one ShotFired per update, "
			  "FireStopped after the queue drains, the release after the tail and a destroyed vehicle's detached "
			  "handle") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		WeaponRig rig(*f);
		const uint16_t cannon = rig.def_of(*f, "vehicles/common/weapondata/mbt_cannon_firing");
		const uint16_t hmg = rig.def_of(*f, "vehicles/common/weapondata/tank_remote_hmg_firing");
		const float cannon_logic = float(uint8_t(f->level->weapons[cannon - 3].fire.logic));
		const float hmg_logic = float(uint8_t(f->level->weapons[hmg - 3].fire.logic));
		std::printf("M1A2 cannon FireLogicType %.0f, remote HMG %.0f\n", double(cannon_logic), double(hmg_logic));
		REQUIRE(cannon_logic == 0.0f);
		REQUIRE(hmg_logic == 2.0f);
		for (const core::gameplay::WeaponDef &w : f->level->weapons) {
			CHECK_MESSAGE(w.fire.logic != core::gameplay::FireLogic::SingleWithBoltAction, w.variant);
			CHECK_MESSAGE(!w.locking.present, w.variant);
			CHECK_MESSAGE(!w.fire.hold_off_reload_until_fire_release, w.variant);
		}
		rig.router->set_trace(true);
		rig.router->set_own_slot(4);
		rig.router->set_own_first_person(false);
		const uint32_t ours = ba::vehicle_crew_key(10, 1), theirs = ba::vehicle_crew_key(11, 1);
		rig.crews = true;
		rig.own_team = 1;
		rig.vehicles = { ours, theirs };
		rig.seats = { { 4, 1, ours }, { 6, 1, ours }, { 9, 2, theirs } };
		rig.frame();
		rig.ops.clear();

		const present::PresentEvent shell = rig.shot(6, cannon, 1);
		rig.frame(std::span<const present::PresentEvent>(&shell, 1));
		const uint64_t fired = rig.ops.empty() ? 0 : rig.ops.back().update;
		const std::vector<Op> first = rig.take(6, cannon);
		CHECK(first ==
				joined({ post_op(ba::kHashFire), post_op(ba::kHashShotFired), post_op(ba::kHashFireStopped) },
						playing_inputs(cannon_logic, false, true, false)));
		CHECK(rig.router->stats().vehicle_instances == 1);
		CHECK(rig.router->stats().vehicle_events == 3);
		int frames = 0;
		std::vector<ba::VehicleWeaponOp> tail;
		while (rig.router->stats().vehicle_releases == 0 && frames < 30 * 30) {
			rig.frame();
			tail.insert(tail.end(), rig.ops.begin(), rig.ops.end());
			rig.ops.clear();
			++frames;
		}
		std::printf("M1A2 cannon shot released after %d updates\n", frames);
		CHECK(rig.router->stats().vehicle_releases == 1);
		const auto update_of = [&](OpKind p_kind, uint32_t p_hash) -> int64_t {
			for (const ba::VehicleWeaponOp &o : tail) {
				if (o.slot == 6 && o.def == cannon && o.op.kind == p_kind && o.op.hash == p_hash) {
					return int64_t(o.update) - int64_t(fired);
				}
			}
			return -1;
		};
		const core::gameplay::FireFunction &cannon_fire = f->level->weapons[cannon - 3].fire;
		const int64_t interval = std::llround(core::gameplay::shot_interval(cannon_fire) * double(sim::kSimHz));
		const int64_t reload = std::llround(
				(double(cannon_fire.reload_delay) + double(cannon_fire.reload_time)) * double(sim::kSimHz));
		std::printf("M1A2 cannon: Reload %lld updates after the shot (interval %lld), ReloadEnd %lld (reload %lld)\n",
				(long long)update_of(OpKind::Post, ba::kHashReload), (long long)interval,
				(long long)update_of(OpKind::Post, ba::kHashReloadEnd), (long long)reload);
		CHECK(update_of(OpKind::Post, ba::kHashReload) == interval);
		CHECK(update_of(OpKind::Set, ba::kHashIsShortReload) == interval);
		CHECK(update_of(OpKind::Post, ba::kHashReloadEnd) == interval + reload);
		const auto short_reload = std::find_if(tail.begin(), tail.end(), [](const ba::VehicleWeaponOp &o) {
			return o.op.kind == OpKind::Set && o.op.hash == ba::kHashIsShortReload;
		});
		CHECK((short_reload != tail.end() && short_reload->op.value == 0.0f));
		CHECK(std::any_of(tail.begin(), tail.end(), [&](const ba::VehicleWeaponOp &o) {
			return o.slot == 6 && o.def == cannon && o.op.kind == OpKind::Release;
		}));

		std::vector<present::PresentEvent> burst;
		for (uint32_t i = 0; i < 3; ++i) {
			burst.push_back(rig.shot(9, hmg, 50 + i));
		}
		rig.frame(burst);
		CHECK(posts(rig.ops_of(9, hmg)) == std::vector<uint32_t>{ ba::kHashFire, ba::kHashShotFired });
		const std::vector<Op> enemy = rig.take(9, hmg);
		CHECK(set_value(enemy, ba::kHashIsFirstPerson) == 0.0f);
		CHECK(set_value(enemy, ba::kHashOwnerSameTeam) == 0.0f);
		CHECK(set_value(enemy, ba::kHashOwnerLocal) == 0.0f);
		CHECK(set_value(enemy, ba::kHashFireLogicType) == hmg_logic);
		CHECK(set_value(enemy, ba::kHashWeaponFlag) == 1.0f);
		rig.frame();
		CHECK(posts(rig.take(9, hmg)) == std::vector<uint32_t>{ ba::kHashShotFired });
		rig.frame();
		CHECK(posts(rig.take(9, hmg)) == std::vector<uint32_t>{ ba::kHashShotFired });
		bool stopped = false;
		for (int i = 0; i < 30 && !stopped; ++i) {
			rig.frame();
			const std::vector<uint32_t> p = posts(rig.take(9, hmg));
			CHECK((p.empty() || p == std::vector<uint32_t>{ ba::kHashFireStopped }));
			stopped = !p.empty();
		}
		CHECK(stopped);
		for (int i = 0; i < 30 * 30 && rig.router->stats().vehicle_releases < 2; ++i) {
			rig.frame();
		}
		CHECK(rig.router->stats().vehicle_releases == 2);

		const present::PresentEvent again = rig.shot(9, hmg, 60);
		rig.frame(std::span<const present::PresentEvent>(&again, 1));
		rig.ops.clear();
		rig.vehicles = { ours };
		rig.seats = { { 4, 1, ours }, { 6, 1, ours } };
		rig.frame();
		CHECK(posts(rig.ops_of(9, hmg)) == std::vector<uint32_t>{ ba::kHashFireStopped, ba::kHashWeaponGone });
		CHECK(has_kind(rig.take(9, hmg), OpKind::Detach));
		CHECK(rig.router->stats().vehicle_detached == 1);

		const ba::WeaponAudioDef &own_hmg = rig.table->defs[hmg];
		for (const bool first_person : { false, true }) {
			rig.router->set_own_first_person(first_person);
			std::vector<present::PresentEvent> own;
			for (uint32_t i = 0; i < 4; ++i) {
				own.push_back(rig.shot(4, hmg, (first_person ? 300 : 200) + i));
			}
			rig.frame(own);
			const std::vector<Op> mine = rig.take(4, hmg);
			CHECK(set_value(mine, ba::kHashIsFirstPerson) == (first_person ? 1.0f : 0.0f));
			CHECK(set_value(mine, ba::kHashOwnerSameTeam) == 1.0f);
			CHECK(set_value(mine, ba::kHashOwnerLocal) == 1.0f);
			const float heat = set_value(mine, ba::kHashOverheatLevel).value_or(-1.0f);
			std::printf("own remote HMG OverheatLevel after 4 rounds (%.4f per round): %.4f\n",
					double(own_hmg.heat.heat_per_bullet), double(heat));
			if (!first_person) {
				CHECK(heat == doctest::Approx(std::min(1.0f, 4.0f * own_hmg.heat.heat_per_bullet)));
			}
			CHECK(heat >= std::min(1.0f, 4.0f * own_hmg.heat.heat_per_bullet) - 1e-6f);
			CHECK(heat <= 1.0f);
			for (int i = 0; i < 40; ++i) {
				rig.frame();
			}
			rig.ops.clear();
		}
	}

	TEST_CASE("R5-VS3 Rule 2 step 12 through the router: a vehicle weapon's handle sits at its weapon's muzzle and "
			  "follows it") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		WeaponRig rig(*f);
		struct Last final : ba::WeaponAudioObserver {
			ba::PatchInstance *instance = nullptr;
			void on_driver_instance(uint8_t, uint64_t, uint64_t, ba::PatchInstance &r_instance) override {
				instance = &r_instance;
			}
			void on_trigger_up(uint8_t, uint64_t, uint64_t) override {}
		} last;
		rig.router->set_observer(&last);
		const uint16_t hmg = rig.def_of(*f, "vehicles/common/weapondata/tank_remote_hmg_firing");
		rig.router->set_own_slot(4);
		const uint32_t ours = ba::vehicle_crew_key(10, 1);
		rig.crews = true;
		rig.own_team = 1;
		rig.vehicles = { ours };
		rig.seats = { { 4, 1, ours } };
		rig.poses = { { ours, hmg, { 30.0f, 103.0f, 40.0f }, { 0.0f, 0.0f, 1.0f } } };
		const present::PresentEvent round = rig.shot(4, hmg, 1);
		rig.frame(std::span<const present::PresentEvent>(&round, 1));
		REQUIRE(last.instance != nullptr);
		CHECK(last.instance->cull_info().position.x == doctest::Approx(30.0f));
		CHECK(last.instance->cull_info().position.z == doctest::Approx(40.0f));
		for (int i = 1; i <= 5; ++i) {
			rig.poses[0].position.x = 30.0f + float(i);
			rig.frame();
		}
		CHECK(last.instance->cull_info().position.x == doctest::Approx(35.0f));
		CHECK(last.instance->cull_info().position.y == doctest::Approx(103.0f));
	}

	TEST_CASE("R5-VS3 Rule 2 step 13 through the router: a destroyed vehicle's detached weapon handle keeps the "
			  "weapon's last transform and gets zero velocity") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		WeaponRig rig(*f);
		struct Last final : ba::WeaponAudioObserver {
			ba::PatchInstance *instance = nullptr;
			void on_driver_instance(uint8_t, uint64_t, uint64_t, ba::PatchInstance &r_instance) override {
				instance = &r_instance;
			}
			void on_trigger_up(uint8_t, uint64_t, uint64_t) override {}
		} last;
		rig.router->set_observer(&last);
		const uint16_t hmg = rig.def_of(*f, "vehicles/common/weapondata/tank_remote_hmg_firing");
		rig.router->set_own_slot(4);
		const uint32_t ours = ba::vehicle_crew_key(10, 1), theirs = ba::vehicle_crew_key(11, 1);
		rig.crews = true;
		rig.own_team = 1;
		rig.vehicles = { ours, theirs };
		rig.seats = { { 4, 1, ours }, { 9, 2, theirs } };
		rig.poses = { { theirs, hmg, { 30.0f, 103.0f, 40.0f }, { 0.0f, 0.0f, 1.0f } } };
		for (uint32_t i = 0; i < 4; ++i) {
			rig.poses[0].position.x = 30.0f + float(i);
			const present::PresentEvent round = rig.shot(9, hmg, 1 + i);
			rig.frame(std::span<const present::PresentEvent>(&round, 1));
		}
		REQUIRE(last.instance != nullptr);
		const float moving = last.instance->cull_info().relative_velocity;
		std::printf(
				"remote HMG on a moving tank: relative velocity %.2f m/s before the tank is gone\n", double(moving));
		CHECK(std::fabs(moving) > 1.0f);
		const uint64_t emitters_before = rig.router->stats().emitter_updates;
		rig.vehicles = { ours };
		rig.seats = { { 4, 1, ours } };
		rig.poses.clear();
		rig.frame();
		rig.frame();
		REQUIRE(rig.router->stats().vehicle_detached == 1);
		const bool finished = std::any_of(rig.cuts.begin(), rig.cuts.end(), [](const ba::MixerCutEvent &e) {
			return e.kind == ba::MixerCutKind::Finish &&
					std::string_view(e.program).find("remotegun") != std::string_view::npos;
		});
		REQUIRE_FALSE(finished);
		const ba::VoiceCullInfo detached = last.instance->cull_info();
		std::printf("detached remote HMG tail: relative velocity %.2f m/s at x %.2f, %llu emitter updates after the "
					"detach\n",
				double(detached.relative_velocity), double(detached.position.x),
				(unsigned long long)(rig.router->stats().emitter_updates - emitters_before));
		CHECK(rig.router->stats().emitter_updates > emitters_before);
		CHECK(detached.relative_velocity == 0.0f);
		CHECK(detached.position.x == doctest::Approx(33.0f));
		CHECK(detached.position.y == doctest::Approx(103.0f));
		CHECK(detached.position.z == doctest::Approx(40.0f));
	}

	TEST_CASE("the own view is first person on foot and in a vehicle only through a camera whose IsFirstPerson is "
			  "set: the M1A2 driver's first-person and chase cameras") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[0] = 4;
		const host::PresentedVehicle one[1] = { v };
		uint32_t first_person = cg::kNoVehicleCamera, chase = cg::kNoVehicleCamera;
		for (const cg::VehicleCameraDef &c : f->level->kinds[*kind].seat_defs.at(0).cameras) {
			(c.first_person ? first_person : chase) = c.instance;
		}
		REQUIRE(first_person != cg::kNoVehicleCamera);
		REQUIRE(chase != cg::kNoVehicleCamera);
		CHECK(ba::own_view_first_person(one, f->level.get(), 4, first_person));
		CHECK_FALSE(ba::own_view_first_person(one, f->level.get(), 4, chase));
		CHECK_FALSE(ba::own_view_first_person(one, f->level.get(), 4, cg::kNoVehicleCamera));
		CHECK(ba::own_view_first_person(one, f->level.get(), 5, chase));
		CHECK(ba::own_view_first_person({}, f->level.get(), 4, cg::kNoVehicleCamera));
	}

	TEST_CASE("the crews the router gets: each occupant's team from the player rows and each vehicle weapon at its "
			  "muzzle from the presented hull and turret angles") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		const host::LevelVehicleKind &k = f->level->kinds[*kind];
		REQUIRE(k.armament != nullptr);
		auto frame = std::make_unique<host::PresentationFrame>();
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.team = 1;
		v.occupants[1] = 5;
		v.turret_count = uint8_t(std::min<size_t>(k.armament->turrets.size(), v.turret_angle.size()));
		frame->vehicle_count = 1;
		frame->vehicles[0] = v;
		frame->player_count = 1;
		frame->players[0].slot = 5;
		frame->players[0].team = 2;
		ba::VehicleCrews crews;
		ba::vehicle_crews(*frame, f->level.get(), 3, crews);
		const uint32_t key = ba::vehicle_crew_key(*spawner, v.generation);
		CHECK(crews.vehicles == std::vector<uint32_t>{ key });
		REQUIRE(crews.seats.size() == 1);
		CHECK(crews.seats[0].slot == 5);
		CHECK(crews.seats[0].team == 2);
		REQUIRE(!crews.poses.empty());
		const size_t w = 0;
		REQUIRE(k.weapon_defs.size() > w);
		const uint16_t def = uint16_t(3 + k.weapon_defs[w]);
		const auto pose_of = [&](const ba::VehicleCrews &p_c) {
			const auto it = std::find_if(p_c.poses.begin(), p_c.poses.end(),
					[&](const ba::VehicleWeaponPose &p) { return p.vehicle == key && p.def == def; });
			REQUIRE(it != p_c.poses.end());
			return *it;
		};
		const core::Transform rot = core::Transform::from_rotation_translation(v.rotation, core::Vec3{});
		const core::Transform hull = sim::vehicles::hull_transform(
				v.rotation, core::vec::sub(v.com_position, rot.transform_vector(k.model->center_of_mass)));
		const core::Vec3 muzzle = sim::vehicles::weapon_muzzle(*k.armament, sim::vehicles::ArmamentState{}, hull, w);
		const ba::VehicleWeaponPose rest = pose_of(crews);
		std::printf("M1A2 weapon %zu (%s) muzzle at %.3f %.3f %.3f, hull centre of mass at %.3f %.3f %.3f\n", w,
				f->level->weapons[k.weapon_defs[w]].variant.c_str(), double(rest.position.x), double(rest.position.y),
				double(rest.position.z), double(v.com_position.x), double(v.com_position.y), double(v.com_position.z));
		CHECK(rest.position.x == doctest::Approx(muzzle.x));
		CHECK(rest.position.y == doctest::Approx(muzzle.y));
		CHECK(rest.position.z == doctest::Approx(muzzle.z));
		frame->vehicles[0].com_position.x += 10.0f;
		ba::vehicle_crews(*frame, f->level.get(), 3, crews);
		CHECK(pose_of(crews).position.x == doctest::Approx(rest.position.x + 10.0f));
		CHECK(pose_of(crews).position.z == doctest::Approx(rest.position.z));
		if (k.armament->weapons[w].frame_turret >= 0) {
			frame->vehicles[0].turret_angle[size_t(k.armament->weapons[w].frame_turret)] = 0.5f;
			ba::vehicle_crews(*frame, f->level.get(), 3, crews);
			CHECK(pose_of(crews).position.z != doctest::Approx(rest.position.z));
		}
	}

	TEST_CASE("every vehicle weapon of MP_007's and MP_003's Conquest Small is heard through the router, fired by the "
			  "local gunner in first person and by a remote enemy 20 m away: one Fire per pull and one ShotFired per "
			  "round where its patch reads ShotFired") {
		for (const char *level : { "MP_007", "MP_003" }) {
			VehicleFixture *f = need_install(level);
			if (f == nullptr) {
				return;
			}
			WeaponRig rig(*f);
			rig.router->set_own_slot(4);
			rig.router->set_own_first_person(true);
			uint32_t id = 1;
			const auto quiet = [&] {
				for (int i = 0; i < int(sim::kSimHz) * 60; ++i) {
					rig.tap.peak = 0.0f;
					rig.frame();
					if (rig.tap.peak < ba::kAudibleStep) {
						return true;
					}
				}
				return false;
			};
			size_t heard = 0;
			for (size_t w = 0; w < f->level->weapons.size(); ++w) {
				const core::gameplay::WeaponDef &def = f->level->weapons[w];
				const uint16_t d = uint16_t(3 + w);
				const ba::WeaponAudioDef &sound = rig.table->defs[d];
				REQUIRE_MESSAGE(sound.program, def.variant);
				const bool reads_shots = std::any_of(sound.program->inputs.begin(), sound.program->inputs.end(),
						[](const ca::SoundInput &in) { return in.event && in.name_hash == ba::kHashShotFired; });
				const int rounds = def.fire.logic == core::gameplay::FireLogic::Automatic ? 5 : 1;
				const int every = std::max(1, int(std::lround(sound.shot_interval_s * double(sim::kSimHz))));
				for (const uint8_t slot : { uint8_t(4), uint8_t(9) }) {
					REQUIRE(quiet());
					rig.tap.peak = 0.0f;
					const ba::WeaponAudioStats before = rig.router->stats();
					for (int r = 0; r < rounds; ++r) {
						const present::PresentEvent e = rig.shot(slot, d, id++);
						rig.frame(std::span<const present::PresentEvent>(&e, 1));
						for (int i = 1; i < every; ++i) {
							rig.frame();
						}
					}
					for (int i = 0; i < int(sim::kSimHz); ++i) {
						rig.frame();
					}
					const ba::WeaponAudioStats &after = rig.router->stats();
					std::printf("%s %s %s: %d rounds, Fire %llu, ShotFired %llu, peak %.4f\n", level,
							def.variant.c_str(), slot == 4 ? "own 1P" : "remote", rounds,
							(unsigned long long)(after.vehicle_fires - before.vehicle_fires),
							(unsigned long long)(after.vehicle_shot_posts - before.vehicle_shot_posts),
							double(rig.tap.peak));
					CHECK_MESSAGE(after.vehicle_shots - before.vehicle_shots == uint64_t(rounds), def.variant);
					CHECK_MESSAGE(after.vehicle_fires - before.vehicle_fires == 1u, def.variant);
					CHECK_MESSAGE(after.vehicle_shot_posts - before.vehicle_shot_posts ==
									(reads_shots ? uint64_t(rounds) : 0u),
							def.variant);
					CHECK_MESSAGE(after.unbound_defs == before.unbound_defs, def.variant);
					CHECK_MESSAGE(rig.tap.peak > ba::kAudibleStep, def.variant);
					heard += rig.tap.peak > ba::kAudibleStep ? 1u : 0u;
				}
			}
			std::printf("%s: %zu of %zu vehicle weapon pulls heard\n", level, heard, 2 * f->level->weapons.size());
			CHECK(heard == 2 * f->level->weapons.size());
		}
	}
}

namespace {

constexpr uint32_t kTickFrames = ba::kMixRate / sim::kSimHz;
constexpr uint32_t kBinFrames = 480;
constexpr uint8_t kOwnSlot = 7;
constexpr uint8_t kBotSlot = 8;
constexpr uint8_t kRifleSlot = 20;

core::Vec3 yaw_forward(float p_yaw) {
	return { std::sin(p_yaw), 0.0f, std::cos(p_yaw) };
}

std::array<float, 4> yaw_rotation(float p_yaw) {
	return { 0.0f, std::sin(0.5f * p_yaw), 0.0f, std::cos(0.5f * p_yaw) };
}

struct GameMixRig {
	struct Meter final : ba::MixTap {
		std::vector<double> bins;
		void on_block(const float *p, uint32_t n, uint64_t p_first) override {
			for (uint32_t i = 0; i < n; ++i) {
				const size_t b = size_t((p_first + i) / kBinFrames);
				if (b >= bins.size()) {
					bins.resize(b + 1, 0.0);
				}
				bins[b] += double(p[2 * i]) * double(p[2 * i]) + double(p[2 * i + 1]) * double(p[2 * i + 1]);
			}
		}
	} meter;
	ba::KitAudioSources kits;
	std::shared_ptr<const ba::WeaponAudioTable> table;
	std::shared_ptr<const ca::WaveBank> bank;
	std::unique_ptr<ba::MixerCore> mixer;
	std::unique_ptr<ba::OneShotPool> pool;
	std::unique_ptr<ba::SimMixerClock> clock;
	std::unique_ptr<ba::WeaponAudioRouter> router;
	std::unique_ptr<ba::VehicleAudio> engines;
	ba::GameAudioDriver driver;
	std::unique_ptr<host::PresentationFrame> frame = std::make_unique<host::PresentationFrame>();
	ba::VehicleSoundMemory memory;
	std::vector<ba::VehicleSoundSource> sources;
	std::vector<float> buffer = std::vector<float>(size_t(kTickFrames) * 2);
	sim::weapons::SimTime render = 2000 * sim::weapons::kTimeUnitsPerTick;
	uint64_t ticks = 0;
	uint16_t rifle = UINT16_MAX;
	bool engines_on = true;
	std::map<ba::InstanceHandle, std::string> live;
	struct Gun {
		uint8_t slot = 0;
		ba::PatchInstance *instance = nullptr;
	};
	struct OwnGuns final : ba::WeaponAudioObserver {
		std::vector<Gun> made;
		std::map<ba::InstanceHandle, Gun> live;
		void on_driver_instance(uint8_t p_slot, uint64_t, uint64_t, ba::PatchInstance &r_instance) override {
			if (p_slot == kOwnSlot || p_slot == kBotSlot) {
				made.push_back(Gun{ p_slot, &r_instance });
			}
		}
		void on_trigger_up(uint8_t, uint64_t, uint64_t) override {}
		void on_cut(const ba::MixerCutEvent &p_event) {
			if (p_event.kind == ba::MixerCutKind::Request) {
				const auto m = std::find_if(made.begin(), made.end(), [&](const Gun &g) {
					return std::string_view(p_event.program) ==
							std::string_view(g.instance->program().name).substr(0, sizeof(p_event.program) - 1);
				});
				if (m != made.end()) {
					live[p_event.handle] = *m;
					made.erase(m);
				}
			} else if (p_event.kind == ba::MixerCutKind::Join) {
				const auto kept = live.find(p_event.handle);
				if (kept != live.end()) {
					live[ba::InstanceHandle(p_event.count)] = kept->second;
					live.erase(kept);
				} else {
					live.erase(ba::InstanceHandle(p_event.count));
				}
			} else if (p_event.kind == ba::MixerCutKind::Finish || p_event.kind == ba::MixerCutKind::Kill ||
					p_event.kind == ba::MixerCutKind::Drop || p_event.kind == ba::MixerCutKind::Cull ||
					p_event.kind == ba::MixerCutKind::Refused) {
				live.erase(p_event.handle);
			}
		}
		float take_peak() {
			float peak = 0.0f;
			for (const auto &[handle, gun] : live) {
				if (gun.slot == kOwnSlot) {
					peak = std::max(peak, gun.instance->stats().out_peak);
					gun.instance->reset_out_peak();
				}
			}
			return peak;
		}
	} own_guns;

	GameMixRig(const VehicleFixture &p_f, const host::GunplayLevel &p_gunplay) {
		kits = ba::kit_audio_sources(p_gunplay);
		ba::add_vehicle_weapon_sounds(kits, p_f.level->weapons);
		core::Result<ba::WeaponAudioTable> t = ba::load_weapon_audio(p_f.db->level->db(), kits.sources, ba::kMixRate);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		table = std::make_shared<const ba::WeaponAudioTable>(std::move(*t));
		std::vector<std::shared_ptr<const ca::SoundProgram>> programs;
		for (const ba::WeaponAudioDef &d : table->defs) {
			programs.push_back(d.program);
			programs.push_back(d.explosion);
		}
		std::erase(programs, nullptr);
		core::Result<std::vector<ca::SoundWaveInfo>> waves = ba::read_program_waves(p_f.db->level->db(), programs);
		REQUIRE_MESSAGE(waves.ok(), (waves.ok() ? std::string() : waves.error().message));
		core::Result<std::shared_ptr<const ca::WaveBank>> b = ca::WaveBank::load(
				*p_f.mount.install, p_f.db->level->mount(), std::move(*waves), ca::WaveBankOptions{});
		REQUIRE_MESSAGE(b.ok(), (b.ok() ? std::string() : b.error().message));
		bank = *b;
		programs.insert(programs.end(), p_f.assets.programs.begin(), p_f.assets.programs.end());
		const ba::MixerA3Assets a3 = ba::load_mixer_a3(p_f.db->level->db(), programs);
		REQUIRE_MESSAGE(a3.hdr.has_value(), a3.notes);
		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(p_f.tuning);
		ba::MixerConfig mc = ba::game_mixer_config(p_f.tuning, sizes, 8192);
		ba::apply_mixer_a3(a3, mc);
		mixer = std::make_unique<ba::MixerCore>(mc);
		mixer->set_tap(&meter);
		mixer->record_cuts(true);
		pool = std::make_unique<ba::OneShotPool>(sizes.one_shots);
		clock = std::make_unique<ba::SimMixerClock>(*mixer);
		router = std::make_unique<ba::WeaponAudioRouter>(*mixer, table, bank, p_f.tuning, *pool);
		router->set_observer(&own_guns);
		engines = std::make_unique<ba::VehicleAudio>(p_f.assets.programs, p_f.bank, p_f.tuning);
		for (const ba::KitAudioItem &item : kits.items) {
			if (item.sound.find("m16a4") != std::string::npos && table->defs[item.def].program) {
				rifle = item.def;
				break;
			}
		}
		frame->own_team = 1;
		frame->player_count = 3;
		frame->players[0].slot = kOwnSlot;
		frame->players[0].team = 1;
		frame->players[1].slot = kBotSlot;
		frame->players[1].team = 1;
		frame->players[2].slot = kRifleSlot;
		frame->players[2].team = 2;
	}
	~GameMixRig() { router.reset(); }

	present::PresentEvent shot(
			uint8_t p_slot, uint16_t p_def, uint32_t p_id, const core::Vec3 &p_at, bool p_vehicle) const {
		present::PresentEvent e;
		e.kind = present::PresentKind::RemoteShot;
		e.timeline = present::PresentTimeline::Render;
		e.flags = p_vehicle ? present::flags::kVehicle : uint8_t(0);
		e.slot = p_slot;
		e.def = p_def;
		e.id = p_id;
		e.time = render;
		e.pos[0] = p_at.x;
		e.pos[1] = p_at.y;
		e.pos[2] = p_at.z;
		e.dir[2] = 1.0f;
		return e;
	}

	void step(const VehicleFixture &p_f, const ba::ListenerState &p_listener, uint32_t p_camera,
			std::span<const present::PresentEvent> p_events) {
		present::PresentClock now;
		now.predicted_valid = now.render_valid = true;
		now.predicted = render;
		now.render = render;
		clock->set_now(now);
		const std::span<const host::PresentedVehicle> presented(frame->vehicles.data(), frame->vehicle_count);
		ba::ListenerState listener = p_listener;
		listener.occlusion = ba::own_camera_occlusion(presented, p_f.level.get(), kOwnSlot, p_camera);
		ba::GameAudioInputs in;
		in.frame = frame.get();
		in.now_ns = ticks * 1000000000ull / sim::kSimHz;
		in.events = p_events;
		in.listener = listener;
		in.own_slot = kOwnSlot;
		in.own_first_person = ba::own_view_first_person(presented, p_f.level.get(), kOwnSlot, p_camera);
		in.vehicles = p_f.level.get();
		in.vehicle_weapon_base = kits.vehicle_base;
		driver.step(*router, nullptr, *clock, in);
		ba::VehicleListenerView view;
		view.listener = listener;
		view.own_slot = kOwnSlot;
		view.own_camera = p_camera;
		ba::vehicle_sound_sources(presented, *p_f.level, p_f.assets, view, memory, sources);
		if (!engines_on) {
			sources.clear();
		}
		engines->step(*mixer, sources, listener, float(kTickFrames) / float(ba::kMixRate));
		mixer->mix(buffer.data(), kTickFrames);
		std::array<ba::MixerCutEvent, 64> batch;
		for (size_t n = mixer->poll_cuts(batch); n > 0; n = mixer->poll_cuts(batch)) {
			for (size_t i = 0; i < n; ++i) {
				engines->on_cut(batch[i]);
				own_guns.on_cut(batch[i]);
				const ba::MixerCutKind k = batch[i].kind;
				if (k == ba::MixerCutKind::Request) {
					live[batch[i].handle] = batch[i].program;
				} else if (k == ba::MixerCutKind::Join) {
					live.erase(batch[i].handle);
				} else if (k == ba::MixerCutKind::Finish || k == ba::MixerCutKind::Kill ||
						k == ba::MixerCutKind::Drop || k == ba::MixerCutKind::Cull || k == ba::MixerCutKind::Refused) {
					live.erase(batch[i].handle);
				}
			}
		}
		render += sim::weapons::kTimeUnitsPerTick;
		++ticks;
	}

	double seconds() const { return double(ticks) / double(sim::kSimHz); }

	double energy_db(double p_from_s, double p_to_s) const {
		const size_t a = size_t(p_from_s * ba::kMixRate / kBinFrames);
		const size_t b = std::min(meter.bins.size(), size_t(p_to_s * ba::kMixRate / kBinFrames));
		double e = 0.0;
		for (size_t i = a; i < b; ++i) {
			e += meter.bins[i];
		}
		return b > a && e > 0.0 ? 10.0 * std::log10(e / double((b - a) * kBinFrames * 2)) : -300.0;
	}
};

struct Driven {
	uint16_t spawner = 0;
	uint16_t kind = 0;
	float yaw = 0.0f;
	float speed = 0.0f;
};

void place(GameMixRig &r_rig, const VehicleFixture &p_f, size_t p_index, const Driven &p_d, float p_throttle,
		float p_yaw_rate) {
	host::PresentedVehicle &v = r_rig.frame->vehicles[p_index];
	const sim::VehicleModel &model = *p_f.level->kinds[p_d.kind].model;
	v.rotation = yaw_rotation(p_d.yaw);
	const core::Vec3 fwd = yaw_forward(p_d.yaw);
	v.linear_velocity = core::vec::scale(fwd, p_d.speed);
	v.angular_velocity = { 0.0f, p_yaw_rate, 0.0f };
	v.throttle = p_throttle;
	for (size_t i = 0; i < model.wheel_count; ++i) {
		v.wheel_spin[i] = model.wheels[i].radius > 0.0f ? p_d.speed / model.wheels[i].radius : 0.0f;
	}
}

uint16_t seat_weapon(const VehicleFixture &p_f, const GameMixRig &p_rig, uint16_t p_kind, size_t p_seat, size_t p_nth) {
	const host::LevelVehicleKind &k = p_f.level->kinds[p_kind];
	if (p_seat >= k.seat_defs.size() || p_nth >= k.seat_defs[p_seat].weapons.size()) {
		return UINT16_MAX;
	}
	const int w = k.seat_defs[p_seat].weapons[p_nth];
	if (w < 0 || size_t(w) >= k.weapon_defs.size() || k.weapon_defs[size_t(w)] == host::kNoVehicleWeapon) {
		return UINT16_MAX;
	}
	return uint16_t(p_rig.kits.vehicle_base + k.weapon_defs[size_t(w)]);
}

uint32_t seat_camera(const VehicleFixture &p_f, uint16_t p_kind, size_t p_seat, bool p_first_person) {
	for (const cg::VehicleCameraDef &c : p_f.level->kinds[p_kind].seat_defs.at(p_seat).cameras) {
		if (c.first_person == p_first_person) {
			return c.instance;
		}
	}
	return cg::kNoVehicleCamera;
}

}

TEST_SUITE("audio-vehicles-mix") {
	TEST_CASE("the owner's drive through the game's audio path: an M1A2 and a Growler driven for minutes with their "
			  "guns firing, then left; the HDR window top and a reference rifle shot come back to their pre-drive "
			  "values, and the guns are ducked under the engine no more than R-D3's gain places them") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		core::Result<std::shared_ptr<const host::GunplayLevel>> gunplay =
				host::load_gunplay_level(f->mount.install, "MP_007", "ConquestSmall0");
		REQUIRE_MESSAGE(gunplay.ok(), (gunplay.ok() ? std::string() : gunplay.error().message));
		const std::optional<uint16_t> tank_kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		const std::optional<uint16_t> jeep_kind = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(tank_kind.has_value());
		REQUIRE(jeep_kind.has_value());

		size_t hdr_outputs = 0, metered = 0;
		for (const std::shared_ptr<const ca::SoundProgram> &p : f->assets.programs) {
			for (const ca::SoundOutput &out : p->outputs) {
				hdr_outputs += out.enable_hdr ? 1u : 0u;
				const bool vu = out.vu.valid() &&
						p->plugins[p->voices[out.vu.voice].plugins_begin + out.vu.plugin].id == ca::fourcc("VuM0");
				metered += out.enable_hdr && vu ? 1u : 0u;
			}
		}
		std::printf(
				"vehicle sound outputs: %zu with EnableHdr, %zu of them with a VuM0 VuPlugin\n", hdr_outputs, metered);
		CHECK(hdr_outputs > 0);
		CHECK(metered == hdr_outputs);
		const auto camera_occlusion = [&](uint16_t p_kind, size_t p_seat, uint32_t p_camera) {
			for (const cg::VehicleCameraDef &c : f->level->kinds[p_kind].seat_defs.at(p_seat).cameras) {
				if (c.instance == p_camera) {
					return c.sound_occlusion;
				}
			}
			return -1.0f;
		};

		struct ShotMark {
			double at = 0.0;
			uint32_t id = 0;
			double db = 0.0;
			float top = 0.0f;
		};
		struct GunMark {
			double at = 0.0;
			size_t tick = 0;
			const char *gun = "";
			bool chase = false;
			float top = 0.0f;
			double db = 0.0;
		};
		struct GunRead {
			size_t tick = 0;
			uint8_t slot = 0;
			size_t program = 0;
			uint32_t output = 0;
			ca::OutputKind kind = ca::OutputKind::Flat;
			ba::OutputReading r;
		};
		struct Run {
			std::vector<GunRead> reads;
			std::vector<std::string> programs;
			std::vector<ShotMark> rifle;
			std::vector<GunMark> guns;
			std::vector<float> tops;
			std::vector<std::pair<uint32_t, float>> occlusion;
			std::vector<std::pair<uint32_t, float>> first_person;
			size_t tank_exit = 0, jeep_exit = 0;
		};

		const auto run = [&](bool p_engines) {
			GameMixRig rig(*f, **gunplay);
			REQUIRE(rig.rifle != UINT16_MAX);
			rig.engines_on = p_engines;
			rig.router->set_trace(true);
			std::vector<ba::VehicleWeaponOp> ops;
			uint32_t fire_camera = cg::kNoVehicleCamera;
			rig.mixer->meter(true);
			Driven tank{ *spawner_of(*f->level, *tank_kind), *tank_kind };
			Driven jeep{ *spawner_of(*f->level, *jeep_kind), *jeep_kind };
			rig.frame->vehicle_count = 2;
			rig.frame->vehicles[0] = parked(*f->level, tank.spawner);
			rig.frame->vehicles[1] = parked(*f->level, jeep.spawner);
			rig.frame->vehicles[0].com_position = { 0.0f, 100.0f, 0.0f };
			rig.frame->vehicles[1].com_position = { 40.0f, 100.0f, 0.0f };
			rig.frame->vehicles[0].team = 1;
			rig.frame->vehicles[1].team = 1;
			const uint16_t cannon = seat_weapon(*f, rig, tank.kind, 0, 0);
			const uint16_t hmg = seat_weapon(*f, rig, tank.kind, 1, 0);
			const uint16_t jeep_gun = seat_weapon(*f, rig, jeep.kind, 1, 0);
			REQUIRE(cannon != UINT16_MAX);
			REQUIRE(hmg != UINT16_MAX);
			REQUIRE(jeep_gun != UINT16_MAX);
			const uint32_t tank_1p = seat_camera(*f, tank.kind, 0, true);
			const uint32_t tank_3p = seat_camera(*f, tank.kind, 0, false);
			const uint32_t jeep_1p = seat_camera(*f, jeep.kind, 1, true);
			if (p_engines) {
				std::printf("game mix rig: rifle def %u (%s), M1A2 cannon %u remote HMG %u, Growler gun %u; cameras "
							"%u/%u/%u\n",
						unsigned(rig.rifle), rig.kits.sources[rig.rifle].sound.c_str(), unsigned(cannon), unsigned(hmg),
						unsigned(jeep_gun), tank_1p, tank_3p, jeep_1p);
			}
			Run out;
			uint32_t ids = 1000;
			float top_max = 0.0f, level_max = 0.0f;
			uint32_t instances_max = 0;
			std::vector<float> tops, gun_peaks;
			const auto foot_listener = [&](const core::Vec3 &p_at) {
				ba::ListenerState l;
				l.position = { p_at.x, p_at.y + 1.6f, p_at.z };
				l.forward = { 0.0f, 0.0f, 1.0f };
				return l;
			};
			const auto step = [&](const char *p_phase, const ba::ListenerState &p_l, uint32_t p_camera,
									  std::span<const present::PresentEvent> p_events) {
				rig.step(*f, p_l, p_camera, p_events);
				const ba::MixerStats &s = rig.mixer->stats();
				tops.push_back(s.window_top_db.load());
				for (const auto &[handle, gun] : rig.own_guns.live) {
					const ca::SoundProgram &prog = gun.instance->program();
					const size_t name = size_t(
							std::find(out.programs.begin(), out.programs.end(), prog.name) - out.programs.begin());
					if (name == out.programs.size()) {
						out.programs.push_back(prog.name);
					}
					for (uint32_t o = 0; o < prog.outputs.size(); ++o) {
						out.reads.push_back(GunRead{ size_t(rig.ticks - 1), gun.slot, name, o, prog.outputs[o].kind,
								gun.instance->output_reading(o) });
					}
				}
				gun_peaks.push_back(rig.own_guns.take_peak());
				out.occlusion.emplace_back(p_camera, s.listener_occlusion.load());
				ops.clear();
				rig.router->take_vehicle_weapon_ops(ops);
				for (const ba::VehicleWeaponOp &o : ops) {
					if (o.slot == kOwnSlot && o.op.kind == OpKind::Set && o.op.hash == ba::kHashIsFirstPerson) {
						out.first_person.emplace_back(fire_camera, o.op.value);
					}
				}
				top_max = std::max(top_max, s.window_top_db.load());
				level_max = std::max(level_max, s.window_level_db.load());
				instances_max = std::max(instances_max, s.active_instances.load());
				if (!p_engines || rig.ticks % sim::kSimHz != 0) {
					return;
				}
				const ba::VehicleAudioStats &e = rig.engines->stats();
				const ba::MixerCutStats &c = rig.mixer->cut_stats();
				std::printf(
						"%6.1f s %-8s level %6.2f (max %6.2f) top %6.2f (max %6.2f) bottom %6.2f energy %6.2f release "
						"%5.3f s instances %3u (max %3u) suspended %2u engines %u (starts %llu) mix %7.2f dBFS limiter "
						"min %.3f overs %llu main bus %.2f\n",
						rig.seconds(), p_phase, double(s.window_level_db.load()), double(level_max),
						double(s.window_top_db.load()), double(top_max), double(s.window_bottom_db.load()),
						double(s.window_energy.load()), double(s.window_release_s.load()), s.active_instances.load(),
						instances_max, s.suspended.load(), e.live, (unsigned long long)e.starts,
						rig.energy_db(rig.seconds() - 1.0, rig.seconds()), double(c.limit_min_gain.load()),
						(unsigned long long)c.overs_in.load(), double(rig.mixer->bus_gain(ca::MasterBus::GameMixMain)));
				top_max = level_max = 0.0f;
				instances_max = 0;
			};
			const auto on_foot = [&](const char *p_phase, const core::Vec3 &p_at, int p_seconds) {
				const ba::ListenerState l = foot_listener(p_at);
				uint32_t id = 1;
				for (int t = 0; t < p_seconds * int(sim::kSimHz); ++t) {
					std::vector<present::PresentEvent> ev;
					if (t % (2 * int(sim::kSimHz)) == int(sim::kSimHz)) {
						out.rifle.push_back(
								ShotMark{ rig.seconds(), id, 0.0, rig.mixer->stats().window_top_db.load() });
						ev.push_back(rig.shot(kRifleSlot, rig.rifle, id++,
								core::Vec3{ l.position.x + 15.0f, l.position.y, l.position.z }, false));
					}
					step(p_phase, l, cg::kNoVehicleCamera, ev);
				}
				if (p_engines) {
					std::string names;
					for (const auto &[handle, program] : rig.live) {
						names += " " + program;
					}
					std::printf("%6.1f s %-8s live instances:%s\n", rig.seconds(), p_phase, names.c_str());
				}
			};

			on_foot("before", core::Vec3{ 4.0f, 100.0f, 0.0f }, 20);

			const auto drive_for = [&](const char *p_phase, size_t p_index, Driven &r_d, int p_seconds,
										   bool p_own_drives) {
				host::PresentedVehicle &v = rig.frame->vehicles[p_index];
				const sim::VehicleModel &model = *f->level->kinds[r_d.kind].model;
				const float dt = 1.0f / float(sim::kSimHz);
				for (int t = 0; t < p_seconds * int(sim::kSimHz); ++t) {
					const float s = float(t) * dt;
					const float cycle = std::fmod(s, 30.0f);
					const bool stopped = cycle >= 24.0f;
					const float yaw_rate = stopped ? 0.0f : 0.35f * std::sin(s * 0.4f);
					const float top_speed = p_own_drives ? 11.0f : 20.0f;
					r_d.speed = stopped ? std::max(0.0f, r_d.speed - 6.0f * dt)
										: std::min(top_speed, r_d.speed + 3.0f * dt);
					r_d.yaw += yaw_rate * dt;
					v.com_position =
							core::vec::add(v.com_position, core::vec::scale(yaw_forward(r_d.yaw), r_d.speed * dt));
					place(rig, *f, p_index, r_d, stopped ? 0.0f : 1.0f, yaw_rate);
					const core::Transform rot = core::Transform::from_rotation_translation(v.rotation, core::Vec3{});
					const core::Vec3 origin =
							core::vec::sub(v.com_position, rot.transform_vector(model.center_of_mass));
					const bool chase = p_own_drives && cycle >= 12.0f && cycle < 24.0f;
					const core::Vec3 fwd = yaw_forward(r_d.yaw);
					ba::ListenerState l;
					if (chase) {
						const float swing = 2.0f * std::sin(s * 1.3f);
						l.position = core::vec::add(origin,
								core::Vec3{ -8.0f * fwd.x + swing * fwd.z, 3.0f + 0.5f * std::sin(s * 0.7f),
										-8.0f * fwd.z - swing * fwd.x });
					} else {
						l.position = core::vec::add(origin, rot.transform_vector(f->level->kinds[r_d.kind].box.centre));
					}
					l.forward = fwd;
					l.velocity = v.linear_velocity;
					uint32_t camera = jeep_1p;
					std::vector<present::PresentEvent> ev;
					const auto mark = [&](const char *p_gun) {
						out.guns.push_back(GunMark{ rig.seconds(), size_t(rig.ticks), p_gun, chase });
					};
					if (p_own_drives) {
						camera = chase ? tank_3p : tank_1p;
						if (t % (6 * int(sim::kSimHz)) == 3 * int(sim::kSimHz)) {
							mark("M1A2 cannon");
							fire_camera = camera;
							ev.push_back(rig.shot(kOwnSlot, cannon, ids++, l.position, true));
						}
						if (std::fmod(s, 10.0f) < 2.0f && t % 3 == 0) {
							ev.push_back(rig.shot(kBotSlot, hmg, ids++, l.position, true));
						}
					} else if (std::fmod(s, 8.0f) < 3.0f && t % 4 == 0) {
						if (std::fmod(s, 8.0f) < dt) {
							mark("Growler gun");
						}
						fire_camera = camera;
						ev.push_back(rig.shot(kOwnSlot, jeep_gun, ids++, l.position, true));
					}
					if (t % (10 * int(sim::kSimHz)) == 5 * int(sim::kSimHz)) {
						ev.push_back(rig.shot(kRifleSlot, rig.rifle, ids++,
								core::Vec3{ l.position.x + 15.0f, l.position.y, l.position.z }, false));
					}
					step(p_phase, l, camera, ev);
				}
			};

			rig.frame->vehicles[0].occupants[0] = kOwnSlot;
			rig.frame->vehicles[0].occupants[1] = kBotSlot;
			drive_for("m1a2", 0, tank, 120, true);
			const core::Vec3 tank_at = rig.frame->vehicles[0].com_position;
			rig.frame->vehicles[0].occupants[0] = net::kNoVehicleOccupant;
			rig.frame->vehicles[0].occupants[1] = net::kNoVehicleOccupant;
			place(rig, *f, 0, Driven{ tank.spawner, tank.kind, tank.yaw, 0.0f }, 0.0f, 0.0f);
			out.tank_exit = out.rifle.size();
			on_foot("left", core::Vec3{ tank_at.x + 4.0f, tank_at.y, tank_at.z }, 20);

			rig.frame->vehicles[1].occupants[0] = kBotSlot;
			rig.frame->vehicles[1].occupants[1] = kOwnSlot;
			drive_for("growler", 1, jeep, 90, false);
			const core::Vec3 jeep_at = rig.frame->vehicles[1].com_position;
			rig.frame->vehicles[1].occupants[0] = net::kNoVehicleOccupant;
			rig.frame->vehicles[1].occupants[1] = net::kNoVehicleOccupant;
			place(rig, *f, 1, Driven{ jeep.spawner, jeep.kind, jeep.yaw, 0.0f }, 0.0f, 0.0f);
			out.jeep_exit = out.rifle.size();
			on_foot("left", core::Vec3{ jeep_at.x + 4.0f, jeep_at.y, jeep_at.z }, 20);
			for (int i = 0; i < int(sim::kSimHz); ++i) {
				step("left", foot_listener(jeep_at), cg::kNoVehicleCamera, {});
			}
			for (ShotMark &m : out.rifle) {
				m.db = rig.energy_db(m.at, m.at + 0.6);
			}
			for (GunMark &m : out.guns) {
				float peak = 0.0f;
				for (size_t k = m.tick; k < std::min(tops.size(), m.tick + size_t(sim::kSimHz) / 4); ++k) {
					m.top = std::max(m.top, tops[k]);
					peak = std::max(peak, gun_peaks[k]);
				}
				m.db = peak > 0.0f ? 20.0 * std::log10(double(peak)) : -300.0;
			}
			out.tops = tops;
			if (p_engines) {
				const ba::MixerLevels lv = rig.mixer->levels();
				std::printf("master compressor min %.2f dB, limiter min gain %.3f, overs in %llu\n",
						double(lv.master_compressor_min_db), double(rig.mixer->cut_stats().limit_min_gain.load()),
						(unsigned long long)rig.mixer->cut_stats().overs_in.load());
			}
			return out;
		};

		const Run driven = run(true);
		const Run quiet = run(false);
		const uint32_t tank_1p = seat_camera(*f, *tank_kind, 0, true);
		const uint32_t tank_3p = seat_camera(*f, *tank_kind, 0, false);
		const uint32_t jeep_1p = seat_camera(*f, *jeep_kind, 1, true);
		std::printf("camera SoundOcclusion: M1A2 driver 1P %.2f, chase %.2f; Growler gunner 1P %.2f\n",
				double(camera_occlusion(*tank_kind, 0, tank_1p)), double(camera_occlusion(*tank_kind, 0, tank_3p)),
				double(camera_occlusion(*jeep_kind, 1, jeep_1p)));
		CHECK(camera_occlusion(*tank_kind, 0, tank_1p) == doctest::Approx(0.9f));
		CHECK(camera_occlusion(*tank_kind, 0, tank_3p) == 0.0f);
		size_t occluded_ticks = 0;
		for (const auto &[camera, occlusion] : driven.occlusion) {
			const float expect = camera == tank_1p ? camera_occlusion(*tank_kind, 0, tank_1p)
					: camera == tank_3p			   ? camera_occlusion(*tank_kind, 0, tank_3p)
					: camera == jeep_1p			   ? camera_occlusion(*jeep_kind, 1, jeep_1p)
												   : 0.0f;
			occluded_ticks += occlusion > 0.0f ? 1u : 0u;
			CHECK(occlusion == expect);
		}
		CHECK(occluded_ticks > 0);
		size_t own_1p = 0, own_chase = 0;
		// SOURCE: notes R5-VS3 1 and 2 (P is stored at the fire start and sent as IsFirstPerson while the handle
		// plays).
		for (const auto &[camera, value] : driven.first_person) {
			CAPTURE(camera);
			CHECK(value == (camera == tank_3p ? 0.0f : 1.0f));
			own_1p += camera == tank_1p ? 1u : 0u;
			own_chase += camera == tank_3p ? 1u : 0u;
		}
		std::printf("own vehicle gun IsFirstPerson: %zu updates after a shot fired in the M1A2 1P view, %zu in its "
					"chase view, %zu in all\n",
				own_1p, own_chase, driven.first_person.size());
		CHECK(own_1p > 0);
		CHECK(own_chase > 0);
		CHECK(driven.occlusion.back().second == 0.0f);
		REQUIRE(driven.rifle.size() == driven.jeep_exit + 10);
		REQUIRE(driven.guns.size() == quiet.guns.size());
		for (const ShotMark &m : driven.rifle) {
			std::printf("rifle shot %u at %6.1f s: %7.2f dBFS (top %.2f dB)\n", m.id, m.at, m.db, double(m.top));
		}
		// WHY: the rifle's held patch instance draws its variations from its own running generator, so single shots
		// differ by a few tenths of a dB; the mean of eight does not.
		const auto mean_db = [&](size_t p_first) {
			double sum = 0.0;
			for (size_t k = 2; k < 10; ++k) {
				sum += driven.rifle[p_first + k].db;
			}
			return sum / 8.0;
		};
		const core::audio::HdrSetting h = f->a3.hdr.value_or(core::audio::retail_hdr_setting());
		const double rifle_before = mean_db(0);
		for (const size_t exit : { size_t(0), driven.tank_exit, driven.jeep_exit }) {
			for (size_t k = 2; k < 10; ++k) {
				CAPTURE(driven.rifle[exit + k].at);
				CHECK(driven.rifle[exit + k].top == doctest::Approx(h.window_min_top_db).epsilon(1e-4));
			}
			std::printf("rifle shots 3..10 from %.0f s: %.2f dBFS against %.2f dBFS before the drive\n",
					driven.rifle[exit].at, mean_db(exit), rifle_before);
			CHECK(std::fabs(mean_db(exit) - rifle_before) < 0.25);
		}

		for (size_t i = 0; i < driven.guns.size(); ++i) {
			const GunMark &on = driven.guns[i];
			const GunMark &off = quiet.guns[i];
			const double ducked = off.db - on.db;
			double raised = 0.0;
			for (size_t k = on.tick; k < std::min(driven.tops.size(), on.tick + size_t(sim::kSimHz) / 4); ++k) {
				raised = std::max(raised, double(driven.tops[k]) - double(quiet.tops[k]));
			}
			const double allowed = double(h.compress_factor) * raised;
			std::printf(
					"%-12s at %6.1f s %s: %7.2f dBFS with the engine (top %.2f dB), %7.2f dBFS without (top %.2f dB): "
					"ducked %5.2f dB, R-D3 allows %5.2f dB\n",
					on.gun, on.at, on.chase ? "chase" : "1p   ", on.db, double(on.top), off.db, double(off.top), ducked,
					allowed);
			CAPTURE(on.at);
			CHECK(on.db > -100.0);
			CHECK(ducked <= allowed + 0.01);
		}

		// SOURCE: notes R9-VS-hdr Rule 3 (a vehicle gun's HDR outputs bypass headroom by owner-local x IsFirstPerson)
		// and R-D3 (the gain CompressFactor x min(P - top, AllowedOvershoot), less Headroom without the bypass).
		size_t bypassed = 0, headroom = 0, bot_reads = 0;
		for (const GunMark &m : driven.guns) {
			for (const GunRead &g : driven.reads) {
				if (g.slot != kOwnSlot || !g.r.hdr || g.r.measured_db <= -144.0f || g.tick <= m.tick ||
						g.tick >= m.tick + size_t(sim::kSimHz) / 4) {
					continue;
				}
				CAPTURE(m.at);
				CAPTURE(g.output);
				CHECK(g.r.bypass_headroom == !m.chase);
				CHECK(g.r.send_gain_db ==
						doctest::Approx(ba::hdr_gain_db(g.r.level_db, g.r.top_db, h.compress_factor,
												h.allowed_overshoot_db, h.headroom_db, !m.chase))
								.epsilon(1e-4)
								.scale(1.0));
				bypassed += m.chase ? 0u : 1u;
				headroom += m.chase ? 1u : 0u;
			}
		}
		for (const GunRead &g : driven.reads) {
			if (g.slot == kBotSlot && g.r.hdr && g.r.measured_db > -144.0f) {
				CHECK_FALSE(g.r.bypass_headroom);
				CHECK(g.r.send_gain_db ==
						doctest::Approx(ba::hdr_gain_db(g.r.level_db, g.r.top_db, h.compress_factor,
												h.allowed_overshoot_db, h.headroom_db, false))
								.epsilon(1e-4)
								.scale(1.0));
				++bot_reads;
			}
		}
		std::printf(
				"vehicle gun HDR outputs: %zu readings of the own gun in 1P with bypass, %zu in chase and %zu of the "
				"bot gunner's HMG with Headroom\n",
				bypassed, headroom, bot_reads);
		CHECK(bypassed > 0);
		CHECK(headroom > 0);
		CHECK(bot_reads > 0);
		for (const GunMark &m : driven.guns) {
			std::map<std::pair<size_t, uint32_t>, const GunRead *> loudest;
			for (const GunRead &g : driven.reads) {
				if (g.slot != kOwnSlot || g.tick < m.tick || g.tick >= m.tick + size_t(sim::kSimHz) / 4) {
					continue;
				}
				const GunRead *&l = loudest[{ g.program, g.output }];
				if (l == nullptr || g.r.send_gain_db + g.r.measured_db > l->r.send_gain_db + l->r.measured_db) {
					l = &g;
				}
			}
			for (const auto &[key, g] : loudest) {
				std::printf("%-12s at %6.1f s %s: %s output %u (%s, %s) P %6.2f top %6.2f VU %7.2f dB send %7.2f dB, "
							"bypass %d\n",
						m.gun, m.at, m.chase ? "chase" : "1p   ", driven.programs[g->program].c_str(), g->output,
						g->kind == ca::OutputKind::Cone			  ? "cone"
								: g->kind == ca::OutputKind::Flat ? "flat"
																  : "direct",
						g->r.hdr ? "HDR" : "no HDR", double(g->r.level_db), double(g->r.top_db),
						double(g->r.measured_db), double(g->r.send_gain_db), int(g->r.bypass_headroom));
			}
		}
		check_unchanged(*f);
	}
}

namespace {

struct EngineRig {
	std::shared_ptr<const ca::SoundProgram> program;
	uint16_t program_index = 0;
	DriveRig drive;
	ba::PatchInstance *inst = nullptr;
	ba::SamplerTrace trace;
	ba::GraphTrace graph;
	ba::VehicleSoundSource last;

	EngineRig(const VehicleFixture &p_f, uint16_t p_kind) : drive(p_f) {
		program_index = p_f.assets.engine_program[p_kind];
		program = p_f.assets.programs[program_index];
		trace.entries.resize(65536);
		drive.audio->set_sampler_trace(&trace);
		graph.entries.resize(65536);
		drive.audio->set_graph_trace(&graph);
	}

	void frame(const VehicleFixture &p_f, const host::PresentedVehicle &p_v, const ba::VehicleListenerView &p_view) {
		drive.frame(p_f, p_v, p_view);
		const uint32_t key = ba::vehicle_sound_key(p_v.spawner, p_v.generation, ba::kVehicleEngineSound);
		const auto it = std::find_if(drive.sources.begin(), drive.sources.end(),
				[&](const ba::VehicleSoundSource &s) { return s.key == key; });
		REQUIRE(it != drive.sources.end());
		last = *it;
		inst = drive.audio->instance_of(key, program_index);
		REQUIRE(trace.count < trace.entries.size());
		REQUIRE(graph.count < graph.entries.size());
	}

	std::vector<uint32_t> samplers(std::string_view p_wave) const {
		std::vector<uint32_t> out;
		for (uint32_t ni = 0; ni < program->nodes.size(); ++ni) {
			const ca::SoundNode &n = program->nodes[ni];
			if (n.type != ca::SoundNodeType::Sampler) {
				continue;
			}
			for (uint32_t k = 0; k < n.waves_count; ++k) {
				const uint16_t w = program->wave_refs[n.waves_begin + k];
				if (w < program->waves.size() && program->waves[w].name.find(p_wave) != std::string::npos) {
					out.push_back(ni);
					break;
				}
			}
		}
		return out;
	}

	std::pair<float, float> layer(std::string_view p_wave) const {
		const std::vector<uint32_t> nodes = samplers(p_wave);
		REQUIRE_MESSAGE(nodes.size() == 1, p_wave);
		REQUIRE(inst != nullptr);
		const std::span<const ba::SamplerSlotState> slots = inst->sampler_slots(nodes.front());
		REQUIRE_FALSE(slots.empty());
		float pitch = -1.0f;
		for (const ba::SamplerSlotState &s : slots) {
			if (!s.playing) {
				pitch = s.pitch;
			}
		}
		return { slots.front().gain, pitch };
	}

	std::vector<uint32_t> decided(const VehicleFixture &p_f, std::string_view p_wave, uint32_t p_from) const {
		std::vector<uint32_t> out;
		for (uint32_t i = p_from; i < graph.count; ++i) {
			const ba::GraphTraceEntry &e = graph.entries[i];
			if (e.kind != ba::GraphTraceKind::Trigger) {
				continue;
			}
			for (const ba::SamplerSlotState &slot : inst->sampler_slots(e.id)) {
				if (slot.playing && slot.wave < p_f.bank->waves().size() &&
						p_f.bank->waves()[slot.wave].name.find(p_wave) != std::string::npos) {
					out.push_back(i);
					break;
				}
			}
		}
		return out;
	}

	std::vector<uint32_t> triggers(const VehicleFixture &p_f, std::string_view p_wave, uint32_t p_from) const {
		std::vector<uint32_t> out;
		for (uint32_t i = p_from; i < trace.count; ++i) {
			const ba::SamplerTraceEntry &e = trace.entries[i];
			if (e.kind == ba::SamplerTraceKind::Trigger && e.wave < p_f.bank->waves().size() &&
					p_f.bank->waves()[e.wave].name.find(p_wave) != std::string::npos) {
				out.push_back(i);
			}
		}
		return out;
	}
};

void check_bypass(const EngineRig &p_rig, ca::OutputKind p_kind, float p_min_distance, bool p_bypass) {
	const ca::SoundProgram &p = *p_rig.program;
	const auto at = std::find_if(p.outputs.begin(), p.outputs.end(),
			[&](const ca::SoundOutput &s) { return s.kind == p_kind && s.min_distance == p_min_distance; });
	REQUIRE(at != p.outputs.end());
	const ba::OutputReading r = p_rig.inst->output_reading(uint32_t(at - p.outputs.begin()));
	std::printf("  output %td (%s, MinDistance %.0f): BypassHeadroom %d (notes %d)\n", at - p.outputs.begin(),
			p_kind == ca::OutputKind::Cone ? "cone" : "flat", double(p_min_distance), int(r.bypass_headroom),
			int(p_bypass));
	CHECK(r.bypass_headroom == p_bypass);
}

// SOURCE: notes R9-VS-vectors C on R9-VS-hdr Rule 1 and 2 (an HDR output's gain is 0.5 x min(Pg - Teff, 3) minus
// the 5 dB Headroom unless bypassed, Pg = max(0, Loudness + distance gain + Dir + max(0, M)), Teff at least 80).
void check_placement(const EngineRig &p_rig, ca::OutputKind p_kind, float p_min_distance, bool p_flat) {
	const ca::SoundProgram &p = *p_rig.program;
	const auto at = std::find_if(p.outputs.begin(), p.outputs.end(),
			[&](const ca::SoundOutput &s) { return s.kind == p_kind && s.min_distance == p_min_distance; });
	REQUIRE(at != p.outputs.end());
	REQUIRE(p_rig.inst != nullptr);
	const uint32_t o = uint32_t(at - p.outputs.begin());
	const ba::OutputReading r = p_rig.inst->output_reading(o);
	const float teff = std::max(r.top_db, 80.0f);
	const float want = 0.5f * std::min(r.level_db - teff, 3.0f) - (r.bypass_headroom ? 0.0f : 5.0f);
	std::printf("  output %u: Pg %.2f dB, top %.2f dB, gain %.2f dB (law %.2f), bypass %d\n", o, double(r.level_db),
			double(r.top_db), double(r.send_gain_db), double(want), int(r.bypass_headroom));
	CHECK(r.hdr);
	CHECK(r.send_gain_db == doctest::Approx(want).epsilon(1e-4).scale(1.0));
	if (p_flat) {
		// INFERRED: Gain counted in Pg (notes R2-D5 4; R9-VS-vectors C leaves it out). Settle: R9-VS-hdr's writer of L.
		const float pg = std::max(0.0f,
				p.loudness_db + p_rig.inst->output_distance_gain_db(o) + at->gain_db + std::max(0.0f, r.measured_db));
		CHECK(r.level_db == doctest::Approx(pg).epsilon(1e-4).scale(1.0));
	}
}

float shelf_hz(const EngineRig &p_rig) {
	const ca::SoundProgram &p = *p_rig.program;
	for (const ca::SoundPluginLink &l : p.links) {
		if (l.node < p.nodes.size() && p.nodes[l.node].type == ca::SoundNodeType::HighShelfIir2) {
			return p_rig.inst->plugin_attribute(l.plugin, 0);
		}
	}
	FAIL("no HighShelfIir2 in ", p.name);
	return 0.0f;
}

void check_layer(const EngineRig &p_rig, std::string_view p_wave, float p_gain, float p_pitch) {
	CAPTURE(p_wave);
	const auto [gain, pitch] = p_rig.layer(p_wave);
	std::printf("  %-32.*s gain %.4f (notes %.4f), pitch %.4f (notes %.4f)\n", int(p_wave.size()), p_wave.data(),
			double(gain), double(p_gain), double(pitch), double(p_pitch));
	CHECK(gain == doctest::Approx(p_gain).epsilon(0.005).scale(1.0));
	if (p_pitch > 0.0f) {
		CHECK(pitch == doctest::Approx(p_pitch).epsilon(0.005).scale(1.0));
	}
}

ba::VehicleListenerView driver_view(const VehicleFixture &p_f, uint16_t p_kind, const host::PresentedVehicle &p_v) {
	ba::VehicleListenerView view;
	view.own_slot = 7;
	view.own_camera = sound_view_camera(p_f, p_kind, 0);
	ba::VehicleSoundMemory memory;
	std::vector<ba::VehicleSoundSource> sources;
	const host::PresentedVehicle one[1] = { p_v };
	ba::vehicle_sound_sources(one, *p_f.level, p_f.assets, view, memory, sources);
	REQUIRE_FALSE(sources.empty());
	view.listener.position = core::vec::add(sources.front().emitter.position, core::Vec3{ 0.0f, 0.0f, 1.0f });
	return view;
}

void set_tyre(net::VehicleWire &r_w, size_t p_wheel, uint8_t p_contact, uint8_t p_grip, float p_ratio) {
	r_w.state.wheels[p_wheel].in_contact = p_contact;
	r_w.state.driver.tyres[p_wheel].grip = p_grip;
	r_w.state.driver.tyres[p_wheel].slip_ratio_sum = p_ratio * 4.0f;
	r_w.state.driver.tyres[p_wheel].slip_ratio_samples = 4;
}

}

TEST_SUITE("audio-vehicles-sound") {
	TEST_CASE("R9-VS-surface Rule 2: Contact and Slip from the replicated tyre grip state and averaged slip ratios") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		const sim::VehicleModel &model = *f->level->kinds[*kind].model;
		REQUIRE(model.wheel_count == 4);
		ba::VehicleListenerView view;
		view.listener.position = { 30.0f, 100.0f, 0.0f };
		struct Case {
			const char *what;
			float kmh;
			std::array<uint8_t, 4> contact, grip;
			std::array<float, 4> ratio;
			float expect_contact, expect_slip;
		};
		const Case cases[] = {
			{ "all four gripping at 30 km/h", 30.0f, { 1, 1, 1, 1 }, { 1, 1, 1, 1 }, { 0.05f, 0.05f, 0.1f, 0.1f }, 1.0f,
					0.3f },
			{ "power slide: front gripping, rear sliding", 30.0f, { 1, 1, 1, 1 }, { 1, 1, 2, 2 },
					{ 0.0f, 0.0f, 0.4f, 0.4f }, 1.0f, 1.8f },
			{ "all four sliding", 30.0f, { 1, 1, 1, 1 }, { 2, 2, 2, 2 }, { 0.3f, 0.3f, 0.3f, 0.3f }, 2.0f, 3.2f },
			{ "two in the air, two gripping at 20 km/h", 20.0f, { 0, 0, 1, 1 }, { 0, 0, 1, 1 },
					{ 0.0f, 0.0f, 0.1f, 0.1f }, 1.0f, 2.2f },
			{ "all in the air", 20.0f, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0.0f, 0.0f, 0.0f, 0.0f }, 0.0f, 4.0f },
			{ "reversing, all gripping with negative slip ratios", 10.0f, { 1, 1, 1, 1 }, { 1, 1, 1, 1 },
					{ -0.2f, -0.2f, -0.1f, -0.1f }, 1.0f, -0.6f },
			{ "in contact before the first tyre step", 0.0f, { 1, 1, 1, 1 }, { 0, 0, 0, 0 }, { 0.0f, 0.0f, 0.0f, 0.0f },
					1.0f, 0.0f },
		};
		for (const Case &c : cases) {
			CAPTURE(c.what);
			net::VehicleWire w;
			w.spawner = *spawner;
			w.generation = 1;
			w.seat_count = 1;
			w.occupants[0] = 3;
			w.state.body.com_position = { 0.0f, 100.0f, 0.0f };
			w.state.body.rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
			w.state.body.linear_velocity = { 0.0f, 0.0f, c.kmh / 3.6f };
			w.state.wheel_count = 4;
			for (size_t i = 0; i < 4; ++i) {
				w.state.wheels[i].suspension_length = model.wheels[i].suspension_max;
				set_tyre(w, i, c.contact[i], c.grip[i], c.ratio[i]);
			}
			const host::PresentedVehicle v = host::present_vehicle(w, 40);
			ba::VehicleSoundMemory memory;
			std::vector<ba::VehicleSoundSource> sources;
			const host::PresentedVehicle one[1] = { v };
			ba::vehicle_sound_sources(one, *f->level, f->assets, view, memory, sources);
			const uint32_t key = ba::vehicle_sound_key(*spawner, 1, ba::kVehicleEngineSound);
			std::printf("Growler, %s:\n", c.what);
			check_inputs(engine_source(sources, key), { { "Contact", c.expect_contact }, { "Slip", c.expect_slip } });
		}
		check_unchanged(*f);
	}

	TEST_CASE("R9-VS-vectors A and B: the M1A2's and the Growler's layer gains and pitches through the client input "
			  "path at idle, full throttle, a pivot and a full-lock turn") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> tank = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		const std::optional<uint16_t> jeep = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(tank.has_value());
		REQUIRE(jeep.has_value());
		{
			const sim::VehicleModel &model = *f->level->kinds[*tank].model;
			host::PresentedVehicle v = parked(*f->level, *spawner_of(*f->level, *tank));
			v.occupants[0] = 7;
			set_spring(v, model, 0.2f);
			ba::VehicleListenerView view = driver_view(*f, *tank, v);
			EngineRig rig(*f, *tank);
			for (int i = 0; i < 300; ++i) {
				rig.frame(*f, v, view);
			}
			std::printf("M1A2 A1, idle, own driver in 1P:\n");
			check_layer(rig, "m1a2_start_idle_stop_wave", 0.40f, 1.0f);
			check_layer(rig, "m1a2_interior_wave", 0.10f, 0.9f);
			std::printf("M1A2 outputs, own driver in 1P (R9-VS-hdr Rule 3: Engine and Interior bypass by the flag):\n");
			check_bypass(rig, ca::OutputKind::Cone, 15.0f, true);
			check_bypass(rig, ca::OutputKind::Cone, 12.0f, false);
			check_bypass(rig, ca::OutputKind::Flat, 10.0f, true);
			// SOURCE: the M1A2 patch m1a2_abrams (bf3dump): InteriorCam through a ScaleClamp 0..1 -> 24000..3800 sets
			// the Frequency of its HighShelfIir2.
			CHECK(shelf_hz(rig) == doctest::Approx(3800.0f));
			std::printf("M1A2 output placement, own driver in 1P:\n");
			check_placement(rig, ca::OutputKind::Cone, 15.0f, false);
			check_placement(rig, ca::OutputKind::Cone, 12.0f, false);
			check_placement(rig, ca::OutputKind::Flat, 10.0f, true);
			view.own_camera = seat_camera(*f, *tank, 0, false);
			for (int i = 0; i < 30; ++i) {
				rig.frame(*f, v, view);
			}
			std::printf("M1A2 outputs, own driver in the chase view:\n");
			check_bypass(rig, ca::OutputKind::Cone, 15.0f, false);
			check_bypass(rig, ca::OutputKind::Cone, 12.0f, false);
			check_bypass(rig, ca::OutputKind::Flat, 10.0f, false);
			CHECK(shelf_hz(rig) == doctest::Approx(24000.0f));
			view.own_camera = sound_view_camera(*f, *tank, 0);
			drive(v, model, 11.03f, 1.0f);
			view.listener.velocity = v.linear_velocity;
			for (int i = 0; i < 300; ++i) {
				rig.frame(*f, v, view);
			}
			std::printf("M1A2 A2, full throttle at 39.7 km/h, own driver in 1P:\n");
			check_layer(rig, "m1a2_start_idle_stop_wave", 0.0f, -1.0f);
			check_layer(rig, "treads_01_wave", 0.675f, 1.129f);
			check_layer(rig, "t90_interior_strain_wave", 1.0f, 1.036f);
			drive(v, model, 0.5f, 0.0f);
			v.angular_velocity = { 0.0f, 0.6f, 0.0f };
			view.listener.velocity = v.linear_velocity;
			for (int i = 0; i < 300; ++i) {
				rig.frame(*f, v, view);
			}
			std::printf("M1A2 A3, pivot at 0.6 rad/s and 0.5 m/s, throttle 0, own driver in 1P:\n");
			check_layer(rig, "m1a2_start_idle_stop_wave", 0.64f, 1.5f);
			check_layer(rig, "treads_01_wave", 0.742f, 0.902f);
		}
		{
			const sim::VehicleModel &model = *f->level->kinds[*jeep].model;
			const uint16_t spawner = *spawner_of(*f->level, *jeep);
			host::PresentedVehicle v = parked(*f->level, spawner);
			v.occupants[0] = 7;
			set_spring(v, model, 0.25f);
			ba::VehicleListenerView view = driver_view(*f, *jeep, v);
			EngineRig rig(*f, *jeep);
			for (int i = 0; i < 300; ++i) {
				rig.frame(*f, v, view);
			}
			std::printf("Growler B1, idle, own driver in 1P:\n");
			check_layer(rig, "growler_start_idle_stop_wave", 0.70f, -1.0f);
			std::printf("Growler outputs, own driver in 1P (R9-VS-hdr Rule 3: 1p Flat by the flag, 3p Cone never):\n");
			check_bypass(rig, ca::OutputKind::Flat, 4.0f, true);
			check_bypass(rig, ca::OutputKind::Cone, 8.0f, false);
			net::VehicleWire w;
			w.spawner = spawner;
			w.generation = v.generation;
			w.seat_count = v.seat_count;
			w.occupants = v.occupants;
			w.state.body.com_position = v.com_position;
			w.state.body.rotation = v.rotation;
			w.state.body.linear_velocity = { 0.0f, 0.0f, 22.2f };
			w.state.driver.throttle_filter = 1.0f;
			w.state.wheel_count = 4;
			for (size_t i = 0; i < 4; ++i) {
				w.state.wheels[i].suspension_length = v.suspension_length[i];
				w.state.wheels[i].angular_velocity = 22.2f / model.wheels[i].radius;
				set_tyre(w, i, 1, 1, 0.125f);
			}
			host::PresentedVehicle fast = host::present_vehicle(w, 400);
			view.listener.velocity = fast.linear_velocity;
			for (int i = 0; i < 300; ++i) {
				fast.tick = sim::Tick(400 + i);
				rig.frame(*f, fast, view);
			}
			std::printf("Growler B2, full throttle at 80 km/h, slip 0.5, own driver in 1P:\n");
			check_layer(rig, "growler_start_idle_stop_wave", 0.0f, -1.0f);
			check_layer(rig, "off_road_slip_wave", 0.195f, 0.6f);
			check_layer(rig, "jeep_interior_strain_wave", 0.80f, 1.113f);
			drive(v, model, 4.0f, 0.3f);
			v.angular_velocity = { 0.0f, 0.8f, 0.0f };
			view.listener.velocity = v.linear_velocity;
			for (int i = 0; i < 300; ++i) {
				rig.frame(*f, v, view);
			}
			std::printf("Growler B3, full-lock turn at 0.8 rad/s and 4 m/s, throttle 0.3, own driver in 1P:\n");
			check_layer(rig, "wheel_strain_wave", 0.112f, -1.0f);
		}
		check_unchanged(*f);
	}

	TEST_CASE("R9-VS-vectors data and R2-D5: each engine output's distance gain is its curve at max(0, d - "
			  "MinDistance)") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		constexpr float kNone = -1000.0f;
		struct Output {
			ca::OutputKind kind;
			float min_distance;
			std::array<float, 7> db;
		};
		struct Vehicle {
			const char *blueprint;
			std::vector<Output> outputs;
		};
		const float distances[7] = { 1.0f, 5.0f, 10.0f, 20.0f, 30.0f, 50.0f, 100.0f };
		const Vehicle vehicles[] = {
			{ "vehicles/m1a2/m1abrams",
					{ { ca::OutputKind::Cone, 15.0f, { 0.0f, 0.0f, 0.0f, -6.90f, -19.06f, -32.94f, -45.74f } },
							{ ca::OutputKind::Cone, 12.0f, { 0.0f, 0.0f, 0.0f, -20.95f, -35.26f, -46.19f, -58.65f } },
							{ ca::OutputKind::Flat, 10.0f, { 8.43f, 8.43f, 8.43f, -79.06f, kNone, kNone, kNone } } } },
			{ "vehicles/growleritv/growleritv",
					{ { ca::OutputKind::Cone, 8.0f, { 0.0f, 0.0f, -1.54f, -11.13f, -24.35f, -43.33f, -59.06f } },
							{ ca::OutputKind::Flat, 4.0f, { 8.43f, -0.32f, -44.1f, kNone, kNone, kNone, kNone } } } },
		};
		for (const Vehicle &veh : vehicles) {
			CAPTURE(veh.blueprint);
			const std::optional<uint16_t> kind = kind_of(*f->level, veh.blueprint);
			REQUIRE(kind.has_value());
			host::PresentedVehicle v = parked(*f->level, *spawner_of(*f->level, *kind));
			v.occupants[0] = 3;
			for (size_t d = 0; d < 7; ++d) {
				ba::VehicleListenerView view = driver_view(*f, *kind, v);
				view.own_slot = 9;
				view.listener.position.z += distances[d] - 1.0f;
				// WHY: a law of the output stage, read on a standalone instance; on the game path the Growler at 100 m
				// is not level-audible and never starts (notes R4-D3 2).
				const uint16_t program = f->assets.engine_program[*kind];
				ba::VehicleSoundMemory memory;
				std::vector<ba::VehicleSoundSource> sources;
				const host::PresentedVehicle one[1] = { v };
				ba::vehicle_sound_sources(one, *f->level, f->assets, view, memory, sources);
				const auto src = std::find_if(sources.begin(), sources.end(),
						[&](const ba::VehicleSoundSource &s) { return s.program == program; });
				REQUIRE(src != sources.end());
				core::Result<std::unique_ptr<ba::PatchInstance>> inst =
						ba::PatchInstance::create(f->assets.programs[program], f->bank, f->tuning, 1, ba::kMixRate);
				REQUIRE(inst.ok());
				(*inst)->set_geometry(src->emitter, view.listener);
				(*inst)->evaluate(1.0 / 60.0);
				const ca::SoundProgram &p = *f->assets.programs[program];
				for (const Output &o : veh.outputs) {
					if (o.db[d] == kNone) {
						continue;
					}
					const auto at = std::find_if(p.outputs.begin(), p.outputs.end(), [&](const ca::SoundOutput &s) {
						return s.kind == o.kind && s.min_distance == o.min_distance;
					});
					REQUIRE(at != p.outputs.end());
					const float got = (*inst)->output_distance_gain_db(uint32_t(at - p.outputs.begin()));
					std::printf("%s output %td (MinDistance %.0f, Gain %.0f) at %.0f m: %.2f dB (notes %.2f)\n",
							veh.blueprint, at - p.outputs.begin(), double(o.min_distance), double(at->gain_db),
							double(distances[d]), double(got), double(o.db[d]));
					CHECK(got == doctest::Approx(o.db[d]).epsilon(0.002).scale(1.0));
				}
			}
		}
		check_unchanged(*f);
	}

	TEST_CASE(
			"R9-VS-other Rule 1a: an M1A2 stopping from 12 m/s in 0.1 s through VehicleAudio and the mixer, one audio "
			"update per 1/60 s frame (R2-D1), fires the body impact at the second update and the metal crunch at the "
			"fifth, each once") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const sim::VehicleModel &model = *f->level->kinds[*kind].model;
		host::PresentedVehicle v = parked(*f->level, *spawner_of(*f->level, *kind));
		v.occupants[0] = 3;
		set_spring(v, model, 0.2f);
		ba::VehicleListenerView view = driver_view(*f, *kind, v);
		view.own_slot = 9;
		view.listener.position.x += 10.0f;
		DriveRig rig(*f);
		ba::SamplerTrace trace;
		trace.entries.resize(65536);
		rig.audio->set_sampler_trace(&trace);
		const auto fired = [&](std::string_view p_wave, uint32_t p_from) {
			for (uint32_t i = p_from; i < trace.count && i < trace.entries.size(); ++i) {
				const ba::SamplerTraceEntry &e = trace.entries[i];
				if (e.kind == ba::SamplerTraceKind::Trigger && e.wave < f->bank->waves().size() &&
						f->bank->waves()[e.wave].name.find(p_wave) != std::string::npos) {
					return true;
				}
			}
			return false;
		};
		drive(v, model, 12.0f, 1.0f);
		for (int i = 0; i < 180; ++i) {
			rig.frame(*f, v, view);
		}
		REQUIRE(trace.count < trace.entries.size());
		std::vector<int> impact_at, crunch_at;
		const float speeds[] = { 12.0f, 10.0f, 8.0f, 6.0f, 4.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		for (int k = 0; k < 10; ++k) {
			drive(v, model, speeds[k], k == 0 ? 1.0f : 0.0f);
			const uint32_t before = trace.count;
			rig.frame(*f, v, view);
			if (fired("vehicle_body_impact", before)) {
				impact_at.push_back(k);
			}
			if (fired("bullet_impact_metal_car", before)) {
				crunch_at.push_back(k);
			}
		}
		std::printf("M1A2 stopping from 12 m/s through VehicleAudio and the mixer: body impact at updates");
		for (const int k : impact_at) {
			std::printf(" %d", k);
		}
		std::printf(", metal crunch at updates");
		for (const int k : crunch_at) {
			std::printf(" %d", k);
		}
		std::printf(" (notes 2 and 5)\n");
		CHECK(impact_at == std::vector<int>{ 2 });
		CHECK(crunch_at == std::vector<int>{ 5 });
		check_unchanged(*f);
	}

	TEST_CASE("R9-VS-other Rule 1e: the M1A2's enter/exit one-shot plays on the driver's entry and again on the exit, "
			  "with the start segment and the stop tail; the Growler's patch has no such one-shot") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		host::PresentedVehicle v = parked(*f->level, *spawner_of(*f->level, *kind));
		ba::VehicleListenerView view = driver_view(*f, *kind, v);
		view.own_slot = 9;
		view.listener.position.x += 5.0f;
		EngineRig rig(*f, *kind);
		for (int i = 0; i < 30; ++i) {
			rig.frame(*f, v, view);
		}
		v.occupants[0] = 3;
		std::vector<int> enter_at;
		int start_segment_at = -1;
		for (int i = 0; i < 300; ++i) {
			const uint32_t before = rig.trace.count;
			rig.frame(*f, v, view);
			enter_at.insert(enter_at.end(), rig.triggers(*f, "t90_enter_wave", before).size(), i);
			if (start_segment_at < 0 && !rig.triggers(*f, "m1a2_start_idle_stop_wave", before).empty()) {
				start_segment_at = i;
			}
		}
		v.occupants[0] = net::kNoVehicleOccupant;
		std::vector<int> exit_at;
		bool tail = false;
		for (int i = 0; i < 300; ++i) {
			const uint32_t before = rig.trace.count;
			rig.frame(*f, v, view);
			exit_at.insert(exit_at.end(), rig.triggers(*f, "t90_enter_wave", before).size(), i);
			for (uint32_t e = before; e < rig.trace.count; ++e) {
				tail = tail || rig.trace.entries[e].kind == ba::SamplerTraceKind::Tail;
			}
		}
		std::printf("M1A2 enter/exit one-shot: %zu on entry (first at update %d), %zu on exit (first at update %d); "
					"start/idle/stop triggered at update %d after the entry; stop tail %s\n",
				enter_at.size(), enter_at.empty() ? -1 : enter_at.front(), exit_at.size(),
				exit_at.empty() ? -1 : exit_at.front(), start_segment_at, tail ? "played" : "not played");
		CHECK(enter_at == std::vector<int>{ 0 });
		CHECK(exit_at == std::vector<int>{ 0 });
		CHECK(start_segment_at >= 0);
		CHECK(tail);

		const std::optional<uint16_t> jeep = kind_of(*f->level, "vehicles/growleritv/growleritv");
		REQUIRE(jeep.has_value());
		const ca::SoundProgram &growler = *f->assets.programs[f->assets.engine_program[*jeep]];
		CHECK(std::none_of(growler.nodes.begin(), growler.nodes.end(),
				[](const ca::SoundNode &n) { return n.type == ca::SoundNodeType::LogicalExpression; }));
		check_unchanged(*f);
	}

	TEST_CASE("R5-VS1 Rule 2 item 16: the M1A2's engine patch takes Boost 1 while the presented engine boosts and 0 "
			  "once the driver seat empties; its boost layers sound only while it does") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const sim::VehicleModel &model = *f->level->kinds[*kind].model;
		host::PresentedVehicle v = parked(*f->level, *spawner_of(*f->level, *kind));
		v.occupants[0] = 7;
		const ba::VehicleListenerView view = driver_view(*f, *kind, v);
		const float speed = 40.0f / 3.6f;
		v.linear_velocity =
				core::vec::scale(core::Transform::from_rotation_translation(v.rotation, core::Vec3{}).forward, speed);
		roll_wheels(v, model, speed);
		v.throttle = 1.0f;
		v.gear = 2;
		v.engine_rpm = 1500.0f;
		EngineRig plain(*f, *kind), boosted(*f, *kind);
		host::PresentedVehicle b = v;
		b.boosting = true;
		for (int i = 0; i < 120; ++i) {
			v.tick = b.tick = sim::Tick(300 + i);
			plain.frame(*f, v, view);
			boosted.frame(*f, b, view);
		}
		const float boost_in = boosted.last.params[size_t(P::Boost)];
		const float plain_in = plain.last.params[size_t(P::Boost)];
		uint32_t differing = 0;
		std::string names;
		for (uint32_t ni = 0; ni < boosted.program->nodes.size(); ++ni) {
			const ca::SoundNode &n = boosted.program->nodes[ni];
			if (n.type != ca::SoundNodeType::Sampler) {
				continue;
			}
			const std::span<const ba::SamplerSlotState> on = boosted.inst->sampler_slots(ni);
			const std::span<const ba::SamplerSlotState> off = plain.inst->sampler_slots(ni);
			bool differs = on.size() != off.size();
			for (size_t s = 0; !differs && s < on.size(); ++s) {
				differs = on[s].playing != off[s].playing || std::fabs(on[s].gain - off[s].gain) > 1e-4f;
			}
			if (differs) {
				++differing;
				const uint16_t w = n.waves_count > 0 ? boosted.program->wave_refs[n.waves_begin] : uint16_t(0xFFFF);
				names += (names.empty() ? "" : ", ") +
						(w < boosted.program->waves.size() ? boosted.program->waves[w].name : std::string("?"));
			}
		}
		b.occupants[0] = net::kNoVehicleOccupant;
		b.tick = sim::Tick(420);
		boosted.frame(*f, b, view);
		std::printf("M1A2 at 40 km/h, throttle 1: Boost input %.0f boosting, %.0f not; %u sampler nodes differ (%s); "
					"Boost %.0f once the driver seat empties\n",
				double(boost_in), double(plain_in), differing, names.c_str(),
				double(boosted.last.params[size_t(P::Boost)]));
		CHECK(boost_in == 1.0f);
		CHECK(plain_in == 0.0f);
		CHECK(differing > 0u);
		CHECK(boosted.last.params[size_t(P::Boost)] == 0.0f);
		check_unchanged(*f);
	}

	TEST_CASE("R9-VS-other Rule 1c: the M1A2's damage beeps repeat every 1.2 s below 0.88 health and every 0.4 s "
			  "below 0.649, at 0.5 in the driver's 1P view and silent in the chase view") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		host::PresentedVehicle v = parked(*f->level, *spawner_of(*f->level, *kind));
		v.occupants[0] = 7;
		ba::VehicleListenerView view = driver_view(*f, *kind, v);
		EngineRig rig(*f, *kind);
		for (int i = 0; i < 60; ++i) {
			rig.frame(*f, v, view);
		}
		const auto beeps = [&](float p_health, int p_updates) {
			v.health = p_health;
			std::vector<int> at;
			for (int i = 0; i < p_updates; ++i) {
				const uint32_t before = rig.trace.count;
				rig.frame(*f, v, view);
				if (!rig.triggers(*f, "vehicle_damage_warning", before).empty()) {
					at.push_back(i);
				}
			}
			return at;
		};
		const std::vector<int> slow = beeps(0.70f, 300);
		const float slow_gain = rig.layer("vehicle_damage_warning").first;
		const std::vector<int> fast = beeps(0.60f, 120);
		const float fast_gain = rig.layer("vehicle_damage_warning").first;
		std::printf("M1A2 damage beeps at health 0.70:");
		for (const int k : slow) {
			std::printf(" %d", k);
		}
		std::printf(" (gain %.3f); at 0.60:", double(slow_gain));
		for (const int k : fast) {
			std::printf(" %d", k);
		}
		std::printf(" (gain %.3f)\n", double(fast_gain));
		const auto check_period = [](const std::vector<int> &p_at, int p_updates) {
			REQUIRE(p_at.size() >= 3);
			for (size_t i = 2; i < p_at.size(); ++i) {
				CHECK(p_at[i] - p_at[i - 1] >= p_updates);
				CHECK(p_at[i] - p_at[i - 1] <= p_updates + 1);
			}
			CHECK(std::abs(p_at.back() - p_at[1] - p_updates * int(p_at.size() - 2)) <= 1);
		};
		check_period(slow, 72);
		check_period(fast, 24);
		CHECK(fast_gain == doctest::Approx(0.5f).epsilon(0.005));
		view.own_camera = seat_camera(*f, *kind, 0, false);
		(void)beeps(0.60f, 60);
		CHECK(rig.layer("vehicle_damage_warning").first == 0.0f);
		check_unchanged(*f);
	}
}

TEST_SUITE("audio-vehicles-census") {
	TEST_CASE("the land-vehicle sound census: every engine, mount and seat-weapon patch input and every other sound "
			  "field of the vehicles on each shipped level's first large mode (Conquest Large, Conquest Assault Large "
			  "or Rush Large) is driven, or unplayed with its note gap named") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const auto name_of = [](uint32_t p_hash) -> std::string {
			for (size_t i = 0; i < ba::kVehicleSoundParams; ++i) {
				if (ba::vehicle_sound_param_hash(P(i)) == p_hash) {
					static const char *const kNames[] = { "Throttle", "RPM", "Gear", "Load", "Velocity",
						"AngularVelocity", "RelativeVelocity", "Slip", "Tilt", "Contact", "Boost", "SpringCompression",
						"InteriorCam", "LocalPlayerInVehicle", "Health", "DisabledDamageThreshold", "InDriverPos",
						"Roll", "GForce" };
					return kNames[i];
				}
			}
			char hex[16];
			std::snprintf(hex, sizeof hex, "#%u", p_hash);
			return hex;
		};
		// SOURCE: notes R9-VS-nodes "Not found" (five engine inputs no code sets; they keep their DefaultValue).
		const uint32_t engine_gaps[] = { 626806175u, 3516881156u, 1088127345u, 1050805658u, 291742808u };
		const uint32_t engine_events[] = { uint32_t(cg::vehicle_sound_port::kStart),
			uint32_t(cg::vehicle_sound_port::kStop) };
		const std::pair<P, const char *> stand_ins[] = { { P::Rpm, "no tank-steer fake rpm (R5-VS1 Rule 3)" },
			{ P::Load, "the engine load recomputed from the presented wheels (R5-VS1 Rule 2 item 15)" } };
		const uint32_t weapon_inputs[] = { ba::kHashFire, ba::kHashStep, ba::kHashFireStopped, ba::kHashReloadEnd,
			ba::kHashLockOn, ba::kHashWeaponGone, ba::kHashFireLogicType, ba::kHashOverheatLevel, ba::kHashLockAmount,
			ba::kHashZoomLevel, ba::kHashOwnerSameTeam, ba::kHashOwnerLocal, ba::kHashWeaponFlag,
			ba::kHashIsFirstPerson, ba::kHashReload, ba::kHashAreaType, ba::kHashAction, ba::kHashActionType,
			ba::kHashBolt, ba::kHashIsShortReload, ba::kHashMelee };
		const std::pair<const char *, const char *> field_played[] = {
			{ "VehicleSoundData.BulletImpact",
					"on the local occupant's health drop (R12-VS-triggers Rule 1; its orientation a STAND-IN)" },
			{ "CameraComponentSoundData.",
					"on the alternate-view toggle (R12-VS-triggers Rule 4; the dispatch per zoom toggle INFERRED)" },
			{ "WarningSystemComponentData.MissileWarnSoundEffect",
					"on a client guided missile's Missile (type 1) request (R22-SS-drivers2 Rule 4b; target wiring INFERRED)" },
			{ "WarningSystemComponentData.LockingWarnSoundEffect",
					"while a locking weapon's Locking (type 2) request reaches the target's local occupant (R22 Rule 4b)" },
			{ "WarningSystemComponentData.LockedWarnSoundEffect",
					"while a locking weapon's Locked (type 3) request reaches the target's local occupant (R22 Rule 4b)" },
		};
		// SOURCE: notes R22-SS-drivers2 Rule 4b and 4d (Aim type 0 has no request source; LowHealth is null on all 38
		// warning components and the data feeds no other field).
		const std::pair<const char *, const char *> field_gaps[] = {
			{ "EntryComponentSoundData",
					"R12-VS-triggers Rule 3: the callers of the stance-change virtual not found; no seat stances" },
			{ "WarningSystemComponentData.AimWarnSoundEffect",
					"R22-SS-drivers2 Rule 4b: no request source for Aim (type 0); only A-10 and SU-25TM carry the field" },
		};
		const char *levels[] = { "MP_001", "MP_003", "MP_007", "MP_011", "MP_012", "MP_013", "MP_017", "MP_018",
			"XP1_001", "XP1_002", "XP1_003", "XP1_004", "XP3_Desert", "XP3_Alborz", "XP3_Shield", "XP3_Valley",
			"XP4_Quake", "XP4_FD", "XP4_Parl", "XP4_Rubble", "XP5_001", "XP5_002", "XP5_003", "XP5_004" };
		std::vector<std::string> blueprints, engine_patches, weapon_patches;
		size_t driven = 0, stand_in = 0, gaps = 0, silent = 0, played = 0;
		uint16_t warning_mix_group = 0;
		std::vector<std::pair<const char *, const char *>> level_modes;
		for (const char *name : levels) {
			for (const char *mode : { "ConquestLarge0", "ConquestAssaultLarge0", "RushLarge0" }) {
				level_modes.emplace_back(name, mode);
			}
		}
		size_t opened = 0;
		std::vector<std::string_view> done;
		for (const auto &[name, mode] : level_modes) {
			CAPTURE(name);
			CAPTURE(mode);
			if (std::find(done.begin(), done.end(), std::string_view(name)) != done.end()) {
				continue;
			}
			core::Result<host::LevelDatabase> db = host::open_level_database(f->mount.install, name, mode, 0, nullptr);
			if (!db) {
				continue;
			}
			done.push_back(name);
			++opened;
			core::Result<std::shared_ptr<const host::LevelVehicles>> level =
					host::load_level_vehicles(*db, sim::VehicleTuning{});
			REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
			std::vector<std::string> report;
			core::Result<ba::VehicleAudioAssets> assets = ba::load_vehicle_audio(db->level->db(), **level, report);
			REQUIRE_MESSAGE(assets.ok(), (assets.ok() ? std::string() : assets.error().message));
			for (size_t k = 0; k < (*level)->kinds.size(); ++k) {
				const host::LevelVehicleKind &kind = (*level)->kinds[k];
				if (std::find(blueprints.begin(), blueprints.end(), kind.blueprint) != blueprints.end()) {
					continue;
				}
				blueprints.push_back(kind.blueprint);
				const cg::VehicleSoundDef &def = assets->defs[k];
				std::printf("%s (%s %s):\n", kind.blueprint.c_str(), name, mode);
				const uint16_t program = assets->engine_program[k];
				if (program != ba::kNoVehicleProgram) {
					const ca::SoundProgram &p = *assets->programs[program];
					if (std::find(engine_patches.begin(), engine_patches.end(), p.name) == engine_patches.end()) {
						engine_patches.push_back(p.name);
					}
					std::printf(
							"  engine %s: events Start/Stop posted on the driver's entry and exit (R5-VS1 Rule 1)\n",
							p.name.c_str());
					CHECK(p.start_event == engine_events[0]);
					CHECK(p.stop_event == engine_events[1]);
					for (const ca::SoundInput &in : p.inputs) {
						if (std::find(std::begin(engine_events), std::end(engine_events), in.name_hash) !=
								std::end(engine_events)) {
							continue;
						}
						bool ours = false;
						const char *how = "driven";
						for (size_t i = 0; i < ba::kVehicleSoundParams; ++i) {
							ours = ours || ba::vehicle_sound_param_hash(P(i)) == in.name_hash;
						}
						for (const auto &[param, why] : stand_ins) {
							how = ba::vehicle_sound_param_hash(param) == in.name_hash ? why : how;
						}
						const bool gap = std::find(std::begin(engine_gaps), std::end(engine_gaps), in.name_hash) !=
								std::end(engine_gaps);
						std::printf("    %-24s %s\n", name_of(in.name_hash).c_str(),
								ours ? (std::string(how) == "driven" ? "driven"
																	 : (std::string("stand-in: ") + how).c_str())
									 : (gap ? "not set, keeps its DefaultValue (gap: R9-VS-nodes Not found)"
											: "SILENT"));
						driven += ours && std::string(how) == "driven" ? 1 : 0;
						stand_in += ours && std::string(how) != "driven" ? 1 : 0;
						gaps += gap ? 1 : 0;
						silent += !ours && !gap ? 1 : 0;
						CHECK_MESSAGE((ours || gap), p.name, " input ", in.name_hash);
					}
				} else {
					std::printf("  no engine patch\n");
				}
				for (const auto &[turret, mount] : assets->turret_programs[k]) {
					const ca::SoundProgram &p = *assets->programs[mount];
					std::printf("  mount %s on turret %d: Start/Stop at SoundEffectStartRpm/StopRpm, RPM driven "
								"(R5-VS1 Rule 7)\n",
							p.name.c_str(), int(turret));
					for (const ca::SoundInput &in : p.inputs) {
						const bool ours = in.name_hash == uint32_t(cg::vehicle_sound_port::kRpm) ||
								in.name_hash == p.start_event || in.name_hash == p.stop_event;
						silent += ours ? 0 : 1;
						CHECK_MESSAGE(ours, p.name, " input ", in.name_hash);
					}
				}
				const auto gap_of = [&](const std::string &p_field) -> const char * {
					for (const auto &[prefix, why] : field_gaps) {
						if (p_field.rfind(prefix, 0) == 0) {
							return why;
						}
					}
					return nullptr;
				};
				std::vector<cg::VehicleSoundField> fields = def.others;
				if (!def.bullet_impact.empty()) {
					fields.push_back(cg::VehicleSoundField{ "VehicleSoundData.BulletImpact", def.bullet_impact, 0 });
				}
				const auto played_by = [&](const cg::VehicleSoundField &p_field) -> const char * {
					for (const auto &[prefix, how] : field_played) {
						if (p_field.field.rfind(prefix, 0) != 0) {
							continue;
						}
						if (p_field.field == "VehicleSoundData.BulletImpact") {
							return assets->bullet_impact_program[k] != ba::kNoVehicleProgram ? how : nullptr;
						}
						if (p_field.field.rfind("WarningSystemComponentData.", 0) == 0) {
							size_t slot = SIZE_MAX;
							if (p_field.field == "WarningSystemComponentData.MissileWarnSoundEffect") {
								slot = 1;
							} else if (p_field.field == "WarningSystemComponentData.LockingWarnSoundEffect") {
								slot = 2;
							} else if (p_field.field == "WarningSystemComponentData.LockedWarnSoundEffect") {
								slot = 3;
							}
							if (slot == SIZE_MAX || slot >= assets->warning_programs[k].size()) {
								return nullptr;
							}
							const uint16_t p = assets->warning_programs[k][slot];
							return p != ba::kNoVehicleProgram && assets->programs[p]->name == p_field.patch ? how
																											: nullptr;
						}
						const bool alternate = p_field.field == "CameraComponentSoundData.SwitchToAlternateViewSound";
						for (const ba::VehicleViewSounds &v : assets->view_sounds[k]) {
							const uint16_t p = alternate ? v.alternate : v.normal;
							if (v.camera == p_field.component && p != ba::kNoVehicleProgram &&
									assets->programs[p]->name == p_field.patch) {
								return how;
							}
						}
						return nullptr;
					}
					return nullptr;
				};
				for (const cg::VehicleSoundField &s : fields) {
					if (const char *how = played_by(s)) {
						std::printf("  %s %s: played %s\n", s.field.c_str(), s.patch.c_str(), how);
						++played;
						continue;
					}
					const char *why = gap_of(s.field);
					std::printf("  %s %s: not played (gap: %s)\n", s.field.c_str(), s.patch.c_str(),
							why != nullptr ? why : "NONE");
					gaps += why != nullptr ? 1 : 0;
					CHECK_MESSAGE(why != nullptr, s.field);
				}
				// SOURCE: notes R22-SS-drivers2 Rules 4b, 4d and the data census (inbound/tracking/locked on all except
				// the old humvee; A-10/SU-25TM Locking = locked and Aim = tracking; LowHealth null on all 38; WPT list).
				const std::array<uint16_t, 5> &warn = assets->warning_programs[k];
				const bool old_humvee = kind.blueprint.find("_old/humvee") != std::string::npos;
				const bool attack_plane = kind.blueprint.find("a-10_thunderbolt") != std::string::npos ||
						kind.blueprint.find("su-25tm") != std::string::npos;
				const auto wname = [&](uint16_t p) {
					return p == ba::kNoVehicleProgram ? std::string("-") : assets->programs[p]->name;
				};
				CHECK(warn[4] == ba::kNoVehicleProgram);
				if (old_humvee) {
					CHECK(kind.warning_present);
					for (size_t slot = 0; slot < 4; ++slot) {
						CHECK(warn[slot] == ba::kNoVehicleProgram);
					}
				} else if (attack_plane) {
					CHECK(wname(warn[0]).find("warning_missile_tracking") != std::string::npos);
					CHECK(wname(warn[1]).find("warning_missile_inbound") != std::string::npos);
					CHECK(wname(warn[2]).find("warning_missile_locked") != std::string::npos);
					CHECK(wname(warn[3]).find("warning_missile_locked") != std::string::npos);
				} else if (kind.warning_present) {
					CHECK(warn[0] == ba::kNoVehicleProgram);
					CHECK(wname(warn[1]).find("warning_missile_inbound") != std::string::npos);
					CHECK(wname(warn[2]).find("warning_missile_tracking") != std::string::npos);
					CHECK(wname(warn[3]).find("warning_missile_locked") != std::string::npos);
				}
				if (kind.warning_present) {
					CHECK(kind.warning_player_type >= 0);
					CHECK(kind.warning_player_type <= 1);
					CHECK(def.warning_player_type == kind.warning_player_type);
					const bool inflictor = old_humvee || kind.blueprint.find("aav-7a1") != std::string::npos ||
							kind.blueprint.find("gaz-3937_vodnik") != std::string::npos ||
							kind.blueprint.find("humveearmored") != std::string::npos ||
							kind.blueprint.find("humveemodified") != std::string::npos ||
							kind.blueprint.find("vodnikmodified") != std::string::npos ||
							kind.blueprint.find("humvee_asrad") != std::string::npos ||
							kind.blueprint.find("vodnikphoenix") != std::string::npos ||
							kind.blueprint.find("gadgets/mav/") != std::string::npos;
					const int32_t expected_player_type = inflictor ? 1 : 0;
					CHECK(kind.warning_player_type == expected_player_type);
				}
				for (size_t slot = 1; slot <= 3; ++slot) {
					if (warn[slot] == ba::kNoVehicleProgram) {
						continue;
					}
					const ca::SoundProgram &p = *assets->programs[warn[slot]];
					CHECK(p.loudness_db == (slot == 1 ? 57.0f : 90.0f));
					CHECK(p.is_looping);
					CHECK_FALSE(p.is_persistent);
					CHECK(p.mix_group != 0);
					if (warning_mix_group == 0) {
						warning_mix_group = p.mix_group;
					} else {
						CHECK(p.mix_group == warning_mix_group);
					}
				}
			}
			ba::KitAudioSources kits;
			kits.sources.resize(3);
			ba::add_vehicle_weapon_sounds(kits, (*level)->weapons);
			core::Result<ba::WeaponAudioTable> table =
					ba::load_weapon_audio(db->level->db(), kits.sources, ba::kMixRate);
			REQUIRE_MESSAGE(table.ok(), (table.ok() ? std::string() : table.error().message));
			for (const ba::WeaponAudioDef &d : table->defs) {
				if (!d.program ||
						std::find(weapon_patches.begin(), weapon_patches.end(), d.program->name) !=
								weapon_patches.end()) {
					continue;
				}
				weapon_patches.push_back(d.program->name);
				std::string unset;
				for (const ca::SoundInput &in : d.program->inputs) {
					const bool ours = std::find(std::begin(weapon_inputs), std::end(weapon_inputs), in.name_hash) !=
									std::end(weapon_inputs) ||
							in.name_hash == d.program->start_event || in.name_hash == d.program->stop_event;
					if (!ours) {
						unset += " " + name_of(in.name_hash);
					}
					silent += ours ? 0 : 1;
					CHECK_MESSAGE(ours, d.program->name, " input ", in.name_hash);
				}
				std::printf("seat weapon %s: %zu inputs, set by the weapon router (R5-VS3, R9-VS-weapon)%s%s\n",
						d.program->name.c_str(), d.program->inputs.size(),
						unset.empty() ? "" : "; SILENT:", unset.c_str());
			}
		}
		std::printf(
				"census over %zu levels (the first of their Conquest Large, Conquest Assault Large and Rush Large "
				"modes): %zu land-vehicle blueprints, %zu engine patches, %zu seat-weapon "
				"patches; engine inputs %zu "
				"driven, %zu driven by a stand-in, %zu note gaps, %zu silent; %zu other sound fields played on their "
				"triggers\n",
				opened, blueprints.size(), engine_patches.size(), weapon_patches.size(), driven, stand_in, gaps, silent,
				played);
		CHECK(silent == 0);
		CHECK(played > 0);
		check_unchanged(*f);
	}
}

TEST_SUITE("audio-vehicles-sound") {
	TEST_CASE("R9-VS-other: the M1A2's destruction and burning sounds are effect sounds; the game's effect sound list "
			  "holds them and they compile") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const host::LevelVehicleKind &tank = f->level->kinds[*kind];
		std::vector<std::string> effects;
		if (!tank.explosion_effect.empty()) {
			effects.push_back(tank.explosion_effect);
		}
		for (const cg::VehicleDamageEffectDef &d : tank.damage_visuals.damage) {
			effects.push_back(d.effect);
		}
		if (tank.damage_visuals.wreck) {
			for (const cg::VehicleWreckEffectDef &w : tank.damage_visuals.wreck->effects) {
				effects.push_back(w.effect);
			}
		}
		std::sort(effects.begin(), effects.end());
		effects.erase(std::unique(effects.begin(), effects.end()), effects.end());
		const core::EbxResolver &db = f->db->level->db();
		const std::optional<std::string> grid = cg::MaterialGrid::grid_of_level(db, f->db->level->root_name);
		REQUIRE(grid.has_value());
		cg::WorkBudget budget{ fx::kDefaultCompileWorkLimit };
		core::Result<fx::ImpactTable> table = fx::ImpactTable::load(db, *grid, budget);
		REQUIRE_MESSAGE(table.ok(), (table.ok() ? std::string() : table.error().message));
		fx::EffectLibrary::Sources es;
		es.fx.db = &db;
		es.impacts = &*table;
		fx::EffectLibrary library(es);
		library.preload(effects, 0);
		const std::vector<std::string> sounds = fx::impact_sound_names(*table, library, effects);
		std::printf(
				"M1A2 explosion `%s`, %zu damage and wreck effects\n", tank.explosion_effect.c_str(), effects.size());
		const auto has = [&](std::string_view p_patch) {
			return std::any_of(sounds.begin(), sounds.end(),
					[&](const std::string &s) { return s.find(p_patch) != std::string::npos; });
		};
		for (const std::string &e : effects) {
			const core::Result<std::shared_ptr<const fx::EffectDef>> def = library.get(e);
			REQUIRE_MESSAGE(def.ok(), e);
			for (const fx::EffectComponentDef &c : (*def)->components) {
				if (c.kind == fx::ComponentKind::Sound) {
					std::printf("  %s: sound %s\n", e.c_str(), c.asset.c_str());
				}
			}
		}
		CHECK(tank.explosion_effect.find("fx_vdest_tank") != std::string::npos);
		CHECK(has("sound/explosions/modularmodel/explosion_tank_destruction"));
		CHECK(has("sound/gamesounds/fires/fire_burn_medium"));
		std::vector<std::string> wanted;
		for (const std::string &s : sounds) {
			if (s.find("explosion_tank_destruction") != std::string::npos ||
					s.find("fire_burn_medium") != std::string::npos) {
				wanted.push_back(s);
			}
		}
		core::Result<std::shared_ptr<const ba::ImpactSoundCache>> cache = ba::ImpactSoundCache::build(db, wanted);
		REQUIRE_MESSAGE(cache.ok(), (cache.ok() ? std::string() : cache.error().message));
		CHECK((*cache)->failed() == 0);
		for (const std::string &s : wanted) {
			const std::shared_ptr<const ca::SoundProgram> p = (*cache)->find(s);
			REQUIRE_MESSAGE(p != nullptr, s);
			std::printf("  %s compiles: %zu outputs, Loudness %.0f\n", s.c_str(), p->outputs.size(),
					double(p->loudness_db));
			CHECK_FALSE(p->outputs.empty());
		}
		check_unchanged(*f);
	}
}

namespace {

struct TriggerRig {
	std::unique_ptr<ba::MixerCore> mixer;
	ba::OneShotPool pool;
	std::unique_ptr<ba::VehicleTriggerSounds> triggers;
	std::vector<float> buffer = std::vector<float>(size_t(kFrames) * 2);
	std::vector<ba::MixerCutEvent> cuts;

	explicit TriggerRig(const VehicleFixture &p_f) {
		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(p_f.tuning);
		ba::MixerConfig mc = ba::game_mixer_config(p_f.tuning, sizes, 8192);
		ba::apply_mixer_a3(p_f.a3, mc);
		mixer = std::make_unique<ba::MixerCore>(mc);
		mixer->record_cuts(true);
		triggers = std::make_unique<ba::VehicleTriggerSounds>(p_f.assets.programs, p_f.bank, p_f.tuning, pool);
	}

	void frame(const VehicleFixture &p_f, const host::PresentedVehicle &p_v, const ba::VehicleTriggerView &p_view) {
		const host::PresentedVehicle one[1] = { p_v };
		triggers->step(*mixer, one, *p_f.level, p_f.assets, p_view, mixer->clock());
		mixer->mix(buffer.data(), kFrames);
		std::array<ba::MixerFeedback, 64> fb;
		for (size_t n = mixer->poll_feedback(fb); n > 0; n = mixer->poll_feedback(fb)) {
			for (size_t i = 0; i < n; ++i) {
				if (fb[i].finished) {
					pool.on_finished(fb[i].handle);
				}
			}
		}
		pool.update(*mixer);
		std::array<ba::MixerCutEvent, 64> batch;
		for (size_t n = mixer->poll_cuts(batch); n > 0; n = mixer->poll_cuts(batch)) {
			for (size_t i = 0; i < n; ++i) {
				triggers->on_cut(batch[i]);
				cuts.push_back(batch[i]);
			}
		}
	}

	std::vector<std::string> requests() const {
		std::vector<std::string> out;
		for (const ba::MixerCutEvent &e : cuts) {
			if (e.kind == ba::MixerCutKind::Request) {
				out.emplace_back(e.program);
			}
		}
		return out;
	}
};

ba::VehicleTriggerView trigger_view(const host::PresentedVehicle &p_v, uint8_t p_own_slot) {
	ba::VehicleTriggerView view;
	view.own_slot = p_own_slot;
	view.listener.position = p_v.com_position;
	return view;
}

}

TEST_SUITE("audio-vehicles-triggers") {
	TEST_CASE("R12-VS-triggers Rule 1: the M1A2's BulletImpact plays on each presented health drop for its local "
			  "occupant with the health points lost, at the vehicle; a rise, a remote vehicle and a player outside "
			  "play nothing") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		REQUIRE(*kind < f->assets.bullet_impact_program.size());
		const uint16_t program = f->assets.bullet_impact_program[*kind];
		REQUIRE(program != ba::kNoVehicleProgram);
		const ca::SoundProgram &patch = *f->assets.programs[program];
		CHECK(patch.name.find("vehicle_interior_projectile_impact") != std::string::npos);
		CHECK(patch.input_register(ba::kHashBulletImpactAmount).has_value());
		const float full = sim::vehicles::full_vehicle_health(f->level->kinds[*kind].damage);
		REQUIRE(full > 0.0f);

		TriggerRig rig(*f);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[1] = 7;
		const ba::VehicleTriggerView inside = trigger_view(v, 7);
		const ba::VehicleTriggerView outside = trigger_view(v, 9);
		const auto health = [&](float p_ratio, const ba::VehicleTriggerView &p_view) {
			v.health = p_ratio;
			rig.frame(*f, v, p_view);
		};
		health(1.0f, inside);
		health(1.0f, inside);
		CHECK(rig.triggers->stats().bullet_impacts == 0);
		health(0.975f, inside);
		CHECK(rig.triggers->stats().bullet_impacts == 1);
		CHECK(rig.triggers->stats().last_impact_hp == doctest::Approx(0.025f * full).epsilon(1e-4));
		health(1.0f, inside);
		CHECK(rig.triggers->stats().bullet_impacts == 1);
		health(0.99f, inside);
		health(0.9f, inside);
		CHECK(rig.triggers->stats().bullet_impacts == 3);
		CHECK(rig.triggers->stats().last_impact_hp == doctest::Approx(0.09f * full).epsilon(1e-3));
		health(0.8f, outside);
		CHECK(rig.triggers->stats().bullet_impacts == 3);
		for (int i = 0; i < 240; ++i) {
			health(0.8f, inside);
		}
		const std::vector<std::string> requests = rig.requests();
		CHECK(requests.size() == 3);
		for (const std::string &r : requests) {
			CHECK(r == patch.name);
		}
		CHECK(rig.triggers->stats().releases == 3);
		CHECK(rig.triggers->stats().live == 0);
		std::printf(
				"audio.vehicles.triggers: M1A2 full health %.0f HP; %llu BulletImpact sounds, the last for %.1f HP\n",
				double(full), (unsigned long long)rig.triggers->stats().bullet_impacts,
				double(rig.triggers->stats().last_impact_hp));
		check_unchanged(*f);
	}

	TEST_CASE(
			"R12-VS-triggers Rule 2 and R16-GD-lock B: an enemy lock on the M1A2 plays warning_missile_tracking while "
			"its Locking requests arrive, warning_missile_locked once it locks, both end within 1 s of the last "
			"request; the same lock with the player outside plays nothing") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		REQUIRE(*kind < f->assets.warning_programs.size());
		const std::array<uint16_t, 5> programs = f->assets.warning_programs[*kind];
		REQUIRE(programs[1] != ba::kNoVehicleProgram);
		REQUIRE(programs[2] != ba::kNoVehicleProgram);
		REQUIRE(programs[3] != ba::kNoVehicleProgram);
		CHECK(programs[0] == ba::kNoVehicleProgram);
		CHECK(programs[4] == ba::kNoVehicleProgram);
		CHECK(f->assets.programs[programs[1]]->name.find("warning_missile_inbound") != std::string::npos);
		CHECK(f->assets.programs[programs[2]]->name.find("warning_missile_tracking") != std::string::npos);
		CHECK(f->assets.programs[programs[3]]->name.find("warning_missile_locked") != std::string::npos);
		TriggerRig rig(*f);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[0] = 7;
		const float dt = float(kFrames) / float(ba::kMixRate);
		ba::VehicleTriggerView inside = trigger_view(v, 7);
		inside.dt = dt;
		ba::VehicleTriggerView outside = trigger_view(v, 9);
		outside.dt = dt;
		const auto frames = [&](uint8_t p_warning, float p_seconds, const ba::VehicleTriggerView &p_view) {
			v.lock_warning = p_warning;
			for (float t = 0.0f; t < p_seconds; t += dt) {
				rig.frame(*f, v, p_view);
			}
		};
		frames(1, 1.0f, outside);
		CHECK(rig.triggers->stats().warnings_started[2] == 0);
		CHECK(rig.triggers->stats().warnings_started[3] == 0);
		frames(0, 1.5f, outside);
		frames(1, 1.0f, inside);
		CHECK(rig.triggers->stats().warnings_started[2] >= 1);
		CHECK(rig.triggers->stats().warnings_started[3] == 0);
		CHECK(rig.triggers->stats().warning_playing == 2);
		frames(2, 1.0f, inside);
		CHECK(rig.triggers->stats().warnings_started[3] >= 1);
		CHECK(rig.triggers->stats().warning_playing == 3);
		frames(0, 0.4f, inside);
		CHECK(rig.triggers->stats().warning_playing == 3);
		frames(0, 0.7f, inside);
		CHECK(rig.triggers->stats().warning_playing == 0);
		const std::vector<std::string> requests = rig.requests();
		REQUIRE_FALSE(requests.empty());
		CHECK(requests.front() == f->assets.programs[programs[2]]->name);
		CHECK(requests.back() == f->assets.programs[programs[3]]->name);
		std::printf("audio.vehicles.triggers: lock warnings: %llu tracking and %llu locked starts, %zu requests\n",
				(unsigned long long)rig.triggers->stats().warnings_started[2],
				(unsigned long long)rig.triggers->stats().warnings_started[3], requests.size());
		check_unchanged(*f);
	}

	TEST_CASE("R12-VS-triggers Rule 1: forty BulletImpact sounds for hits of 1 to 9 HP each end, and the mixer holds "
			  "none "
			  "of them afterwards") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		TriggerRig rig(*f);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[0] = 7;
		const ba::VehicleTriggerView inside = trigger_view(v, 7);
		rig.frame(*f, v, inside);
		for (int i = 0; i < 40; ++i) {
			v.health -= float(1 + i % 9) / 1000.0f;
			rig.frame(*f, v, inside);
		}
		CHECK(rig.triggers->stats().bullet_impacts == 40);
		for (int i = 0; i < 600; ++i) {
			rig.frame(*f, v, inside);
		}
		std::printf("audio.vehicles.triggers: 40 small hits: %llu released, %u live, %u mixer instances\n",
				(unsigned long long)rig.triggers->stats().releases, rig.triggers->stats().live,
				rig.mixer->stats().active_instances.load());
		CHECK(rig.triggers->stats().releases == 40);
		CHECK(rig.triggers->stats().live == 0);
		CHECK(rig.mixer->stats().active_instances.load() == 0);
		check_unchanged(*f);
	}

	TEST_CASE(
			"R9-VS-other Rule 3: the local occupant's alternate-view toggle plays SwitchToAlternateViewSound into the "
			"alternate view and SwitchToNormalViewSound out of it; a camera change and a remote occupant play "
			"nothing") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		REQUIRE(*kind < f->assets.view_sounds.size());
		const ba::VehicleViewSounds *viewed = nullptr;
		for (const ba::VehicleViewSounds &s : f->assets.view_sounds[*kind]) {
			const auto name = [&](uint16_t p) {
				return p == ba::kNoVehicleProgram ? std::string("-") : f->assets.programs[p]->name;
			};
			std::printf("M1A2 camera %u: alternate %s, normal %s\n", s.camera, name(s.alternate).c_str(),
					name(s.normal).c_str());
			viewed = s.alternate != ba::kNoVehicleProgram && s.normal != ba::kNoVehicleProgram ? &s : viewed;
		}
		REQUIRE(viewed != nullptr);
		CHECK(f->assets.programs[viewed->alternate]->name.find("stancesandweaponviews") != std::string::npos);
		CHECK(f->assets.programs[viewed->normal]->name.find("stancesandweaponviews") != std::string::npos);
		size_t seat = SIZE_MAX;
		uint32_t other_camera = cg::kNoVehicleCamera;
		for (size_t s = 0; s < f->level->kinds[*kind].seat_defs.size(); ++s) {
			for (const cg::VehicleCameraDef &c : f->level->kinds[*kind].seat_defs[s].cameras) {
				seat = c.instance == viewed->camera ? s : seat;
			}
		}
		REQUIRE(seat != SIZE_MAX);
		for (const cg::VehicleCameraDef &c : f->level->kinds[*kind].seat_defs[seat].cameras) {
			other_camera = c.instance != viewed->camera ? c.instance : other_camera;
		}

		TriggerRig rig(*f);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[seat] = 7;
		ba::VehicleTriggerView view = trigger_view(v, 7);
		view.own_camera = viewed->camera;
		const auto toggle = [&](bool p_alternate) {
			view.own_alternate_view = p_alternate;
			rig.frame(*f, v, view);
		};
		toggle(false);
		toggle(true);
		toggle(true);
		toggle(false);
		CHECK(rig.triggers->stats().view_switches == 2);
		const std::vector<std::string> requests = rig.requests();
		REQUIRE(requests.size() == 2);
		CHECK(requests[0] == f->assets.programs[viewed->alternate]->name);
		CHECK(requests[1] == f->assets.programs[viewed->normal]->name);
		CHECK(rig.triggers->stats().view_cuts == 1);
		if (other_camera != cg::kNoVehicleCamera) {
			view.own_camera = other_camera;
			toggle(true);
			CHECK(rig.triggers->stats().view_switches == 2);
		}
		view.own_camera = viewed->camera;
		view.own_slot = 9;
		toggle(false);
		toggle(true);
		CHECK(rig.triggers->stats().view_switches == 2);
		check_unchanged(*f);
	}

	TEST_CASE("R22-SS-drivers2 Rule 4b: the client guided missile warning requests Missile (type 1) after 0.25 s, "
			  "0.5 on a lock target, 1.5 x accumulated on the first vehicle within a 500 m forward ray, resets a "
			  "failed look-ahead and stays silent for mode 3") {
		using namespace sim::weapons;
		const auto target = [](uint32_t p_id, bool p_warning, float p_z, float p_x = 0.0f) {
			MissileWarningTarget t;
			t.id = p_id;
			t.has_warning = p_warning;
			t.box.centre = { p_x, 0.0f, p_z };
			t.box.half = { 2.0f, 1.0f, 2.0f };
			return t;
		};
		const DVec3 origin{ 0.0, 0.0, 0.0 };
		const DVec3 forward{ 0.0, 0.0, 100.0 };
		const std::array<MissileWarningTarget, 1> locked{ target(100, true, 200.0f) };
		MissileWarningState state;
		MissileWarningRequest r = step_missile_warning(
				MissileWarnMode::LockedTarget, 100, origin, forward, state, 0.2, locked);
		CHECK_FALSE(r.requested);
		r = step_missile_warning(MissileWarnMode::LockedTarget, 100, origin, forward, state, 0.05, locked);
		CHECK(r.requested);
		CHECK(r.type == 1);
		CHECK(r.target == 100u);
		CHECK(r.value == doctest::Approx(0.5f));
		r = step_missile_warning(MissileWarnMode::LockedTarget, 100, origin, forward, state, 0.3, locked);
		CHECK(r.requested);
		CHECK(r.value == doctest::Approx(0.5f));
		CHECK(state.accumulated == doctest::Approx(0.55));
		const std::array<MissileWarningTarget, 1> no_warning{ target(100, false, 200.0f) };
		MissileWarningState cold;
		r = step_missile_warning(MissileWarnMode::LockedTarget, 100, origin, forward, cold, 0.3, no_warning);
		CHECK_FALSE(r.requested);
		CHECK(cold.accumulated == doctest::Approx(0.3));
		r = step_missile_warning(MissileWarnMode::LockedTarget, 100, origin, forward, cold, 0.0, locked);
		CHECK(r.requested);
		CHECK(r.value == doctest::Approx(0.5f));

		MissileWarningState look;
		const std::array<MissileWarningTarget, 2> two{ target(1, true, 100.0f), target(2, true, 200.0f) };
		r = step_missile_warning(MissileWarnMode::LookAhead, kNoLockTarget, origin, forward, look, 0.2, two);
		CHECK_FALSE(r.requested);
		r = step_missile_warning(MissileWarnMode::LookAhead, kNoLockTarget, origin, forward, look, 0.05, two);
		CHECK(r.requested);
		CHECK(r.target == 1u);
		CHECK(r.value == doctest::Approx(1.5f * 0.25f));
		r = step_missile_warning(MissileWarnMode::LookAhead, kNoLockTarget, origin, forward, look, 0.1, two);
		CHECK(r.value == doctest::Approx(1.5f * 0.35f));
		const std::array<MissileWarningTarget, 1> outside{ target(9, true, 510.0f) };
		r = step_missile_warning(MissileWarnMode::LookAhead, kNoLockTarget, origin, forward, look, 0.1, outside);
		CHECK_FALSE(r.requested);
		CHECK(look.accumulated == doctest::Approx(0.0));
		const std::array<MissileWarningTarget, 1> edge{ target(10, true, 499.0f) };
		r = step_missile_warning(MissileWarnMode::LookAhead, kNoLockTarget, origin, forward, look, 0.2, edge);
		CHECK_FALSE(r.requested);
		r = step_missile_warning(MissileWarnMode::LookAhead, kNoLockTarget, origin, forward, look, 0.05, edge);
		CHECK(r.requested);
		CHECK(r.target == 10u);
		CHECK(r.value == doctest::Approx(1.5f * 0.25f));
		const std::array<MissileWarningTarget, 2> blocked{ target(1, false, 100.0f), target(2, true, 200.0f) };
		r = step_missile_warning(MissileWarnMode::LookAhead, kNoLockTarget, origin, forward, look, 0.1, blocked);
		CHECK_FALSE(r.requested);
		CHECK(look.accumulated == doctest::Approx(0.0));
		const std::array<MissileWarningTarget, 1> off_axis{ target(3, true, 100.0f, 20.0f) };
		r = step_missile_warning(MissileWarnMode::LookAhead, kNoLockTarget, origin, forward, look, 0.3, off_axis);
		CHECK_FALSE(r.requested);
		CHECK(look.accumulated == doctest::Approx(0.0));
		CHECK(missile_look_ahead_target(origin, forward, two) == 1u);
		CHECK(missile_look_ahead_target(origin, DVec3{ 0.0, 0.0, -100.0 }, two) == kNoLockTarget);

		MissileWarningState silent;
		r = step_missile_warning(MissileWarnMode::Silent, 100, origin, forward, silent, 1.0, locked);
		CHECK_FALSE(r.requested);
		CHECK(silent.accumulated == doctest::Approx(0.0));
		r = step_missile_warning(MissileWarnMode::None, 100, origin, forward, silent, 1.0, locked);
		CHECK_FALSE(r.requested);
		ProjectileSimDef def;
		MissileGuide guide;
		CHECK(missile_warn_mode(def, guide) == MissileWarnMode::None);
		def.guidance.present = true;
		def.guidance.warn_vehicles = true;
		guide.target = 100;
		CHECK(missile_warn_mode(def, guide) == MissileWarnMode::LockedTarget);
		guide.target = kNoLockTarget;
		CHECK(missile_warn_mode(def, guide) == MissileWarnMode::LookAhead);
		def.guidance.warn_vehicles = false;
		CHECK(missile_warn_mode(def, guide) == MissileWarnMode::None);
	}

	TEST_CASE("R22-SS-drivers2 Rule 4a: warning requests are keyed by key alone, a same-key request overwrites type, "
			  "value and life, expire after 0.5 s and choose any Missile first, then type 5, else the largest value "
			  "with a later tie") {
		ba::WarningRequests requests;
		CHECK(requests.choose() == SIZE_MAX);
		requests.request(ba::kWarningLocking, 1, 0.5f);
		CHECK(requests.choose() == 0);
		requests.request(ba::kWarningLocked, 2, 0.6f);
		CHECK(requests.choose() == 1);
		requests.request(ba::kWarningLocked, 2, 0.4f);
		CHECK(requests.choose() == 0);
		CHECK(requests.all().size() == 2);
		requests.expire(0.3f);
		CHECK(requests.all()[1].remaining == doctest::Approx(0.2f));
		requests.request(ba::kWarningLocking, 2, 0.2f);
		CHECK(requests.all().size() == 2);
		CHECK(requests.all()[1].type == ba::kWarningLocking);
		CHECK(requests.all()[1].value == doctest::Approx(0.2f));
		CHECK(requests.all()[1].remaining == doctest::Approx(0.5f));
		CHECK(requests.choose() == 0);
		requests.request(ba::kWarningLocked, 2, 0.9f);
		CHECK(requests.all().size() == 2);
		CHECK(requests.all()[1].type == ba::kWarningLocked);
		CHECK(requests.all()[1].key == 2);
		CHECK(requests.choose() == 1);
		CHECK(requests.all()[0].key == 1);
		CHECK(requests.all()[0].type == ba::kWarningLocking);
		requests.clear();
		requests.request(ba::kWarningLocking, 1, 0.5f);
		requests.request(ba::kWarningLocked, 2, 0.5f);
		CHECK(requests.choose() == 1);
		requests.request(5, 3, 0.1f);
		CHECK(requests.choose() == 2);
		requests.request(ba::kWarningMissile, 4, 0.01f);
		CHECK(requests.choose() == 3);
		requests.expire(0.3f);
		CHECK(requests.all().size() == 4);
		CHECK(requests.all().front().remaining == doctest::Approx(0.2f));
		requests.request(ba::kWarningMissile, 4, 0.02f);
		CHECK(requests.all().back().remaining == doctest::Approx(0.5f));
		requests.expire(0.3f);
		CHECK(requests.all().size() == 1);
		CHECK(requests.all().front().type == ba::kWarningMissile);
		requests.expire(0.2f);
		CHECK(requests.all().empty());
	}

	TEST_CASE("R22-SS-drivers2 Rule 4c: the lock-event player is the caller for WPTVictim 0, the first-entry "
			  "occupant for WPTInflictor 1 and none for any other value") {
		const std::array<uint8_t, 4> occupied{ 3, 5, net::kNoVehicleOccupant, net::kNoVehicleOccupant };
		CHECK(host::select_lock_warning_player(0, 7, occupied) == 7);
		CHECK(host::select_lock_warning_player(1, 7, occupied) == 3);
		const std::array<uint8_t, 4> empty{ net::kNoVehicleOccupant, 5, net::kNoVehicleOccupant, net::kNoVehicleOccupant };
		CHECK(host::select_lock_warning_player(1, 7, empty) == net::kNoVehicleOccupant);
		CHECK(host::select_lock_warning_player(1, 7, std::span<const uint8_t>{}) == net::kNoVehicleOccupant);
		CHECK(host::select_lock_warning_player(2, 7, occupied) == net::kNoVehicleOccupant);
		CHECK(host::select_lock_warning_player(-1, 7, occupied) == net::kNoVehicleOccupant);
	}

	TEST_CASE("R22-SS-drivers2 Rule 4a-b: a local occupant in any seat gets the missile inbound warning (Missile wins "
			  "over Locked), Locked takes over at once and the stale Locking slot ends within 0.5 s, and an outsider "
			  "plays nothing") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		REQUIRE(*kind < f->assets.warning_programs.size());
		const std::array<uint16_t, 5> &programs = f->assets.warning_programs[*kind];
		REQUIRE(programs[1] != ba::kNoVehicleProgram);
		REQUIRE(programs[2] != ba::kNoVehicleProgram);
		REQUIRE(programs[3] != ba::kNoVehicleProgram);
		CHECK(programs[4] == ba::kNoVehicleProgram);
		const float dt = float(kFrames) / float(ba::kMixRate);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		REQUIRE(v.seat_count >= 2);
		v.occupants[1] = 7;
		ba::VehicleTriggerView seat_view = trigger_view(v, 7);
		seat_view.dt = dt;
		ba::VehicleTriggerView outside = trigger_view(v, 9);
		outside.dt = dt;
		TriggerRig rig(*f);
		const auto frames = [&](float p_seconds, const ba::VehicleTriggerView &p_view) {
			for (float t = 0.0f; t < p_seconds; t += dt) {
				rig.frame(*f, v, p_view);
			}
		};
		v.lock_warning = 2;
		v.missile_warning = 0.5f;
		rig.frame(*f, v, outside);
		CHECK(rig.triggers->stats().warnings_started[1] == 0);
		rig.frame(*f, v, seat_view);
		CHECK(rig.triggers->stats().warnings_started[1] >= 1);
		CHECK(rig.triggers->stats().warnings_started[3] == 0);
		CHECK(rig.triggers->stats().warning_playing == 1);
		CHECK(rig.requests().back() == f->assets.programs[programs[1]]->name);
		v.missile_warning = 0.0f;
		v.lock_warning = 2;
		frames(0.6f, seat_view);
		CHECK(rig.triggers->stats().warnings_started[3] >= 1);
		CHECK(rig.triggers->stats().warning_playing == 3);
		v.lock_warning = 0;
		frames(1.1f, seat_view);
		CHECK(rig.triggers->stats().warning_playing == 0);

		v.lock_warning = 1;
		frames(0.6f, seat_view);
		CHECK(rig.triggers->stats().warning_playing == 2);
		const uint64_t locked_before = rig.triggers->stats().warnings_started[3];
		const uint64_t stopped_before = rig.triggers->stats().warnings_stopped;
		v.lock_warning = 2;
		rig.frame(*f, v, seat_view);
		CHECK(rig.triggers->stats().warnings_started[3] > locked_before);
		CHECK(rig.triggers->stats().warning_playing == 3);
		frames(0.6f, seat_view);
		CHECK(rig.triggers->stats().warnings_stopped > stopped_before);
		CHECK(rig.triggers->stats().warning_playing == 3);
		v.lock_warning = 0;
		frames(1.1f, seat_view);
		CHECK(rig.triggers->stats().warning_playing == 0);
		std::printf(
				"audio.vehicles.triggers: warnings started inbound %llu tracking %llu locked %llu, stopped %llu\n",
				(unsigned long long)rig.triggers->stats().warnings_started[1],
				(unsigned long long)rig.triggers->stats().warnings_started[2],
				(unsigned long long)rig.triggers->stats().warnings_started[3],
				(unsigned long long)rig.triggers->stats().warnings_stopped);
		check_unchanged(*f);
	}

	TEST_CASE("R22-SS-drivers2 Rule 4a: a same-key lock change from Locked to Locking within 0.5 s replaces the Locked "
			  "request, stops its slot refresh and plays Locking") {
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		REQUIRE(*kind < f->assets.warning_programs.size());
		const std::array<uint16_t, 5> &programs = f->assets.warning_programs[*kind];
		REQUIRE(programs[2] != ba::kNoVehicleProgram);
		REQUIRE(programs[3] != ba::kNoVehicleProgram);
		const float dt = float(kFrames) / float(ba::kMixRate);
		host::PresentedVehicle v = parked(*f->level, *spawner);
		v.occupants[0] = 7;
		ba::VehicleTriggerView view = trigger_view(v, 7);
		view.dt = dt;
		TriggerRig rig(*f);
		const auto frames = [&](float p_seconds) {
			for (float t = 0.0f; t < p_seconds; t += dt) {
				rig.frame(*f, v, view);
			}
		};
		v.lock_warning = 2;
		frames(0.1f);
		const uint64_t locked_started = rig.triggers->stats().warnings_started[3];
		REQUIRE(locked_started > 0);
		CHECK(rig.triggers->stats().warning_playing == 3);
		const uint64_t stopped_before = rig.triggers->stats().warnings_stopped;
		v.lock_warning = 1;
		rig.frame(*f, v, view);
		CHECK(rig.triggers->stats().warnings_started[2] > 0);
		CHECK(rig.triggers->stats().warnings_started[3] == locked_started);
		CHECK(rig.requests().back() == f->assets.programs[programs[2]]->name);
		frames(0.6f);
		CHECK(rig.triggers->stats().warnings_started[3] == locked_started);
		CHECK(rig.triggers->stats().warnings_stopped > stopped_before);
		CHECK(rig.triggers->stats().warning_playing == 2);
		std::printf(
				"audio.vehicles.triggers: same-key Locked to Locking: locked starts %llu, tracking starts %llu, "
				"stopped %llu\n",
				(unsigned long long)rig.triggers->stats().warnings_started[3],
				(unsigned long long)rig.triggers->stats().warnings_started[2],
				(unsigned long long)rig.triggers->stats().warnings_stopped);
		check_unchanged(*f);
	}

	TEST_CASE("a client guided missile through ClientProjectiles and ClientGunplay sets "
			  "PresentedVehicle.missile_warning (locked 0.5 after 0.25 s, look-ahead 1.5 x accumulated on the first "
			  "chassis-box hit within 500 m), VehicleTriggerSounds starts MissileWarnSoundEffect slot 1 for a local "
			  "occupant in any seat, gates outsiders and expires, and the wire Locking/Locked state overwrites "
			  "same-key requests") {
		namespace sw = sim::weapons;
		VehicleFixture *f = need_install();
		if (f == nullptr) {
			return;
		}
		const std::optional<uint16_t> kind = kind_of(*f->level, "vehicles/m1a2/m1abrams");
		REQUIRE(kind.has_value());
		const std::optional<uint16_t> spawner = spawner_of(*f->level, *kind);
		REQUIRE(spawner.has_value());
		const host::LevelVehicleKind &tank_kind = f->level->kinds[*kind];
		REQUIRE(tank_kind.model != nullptr);
		REQUIRE(tank_kind.warning_present);
		REQUIRE(*kind < f->assets.warning_programs.size());
		const std::array<uint16_t, 5> &programs = f->assets.warning_programs[*kind];
		REQUIRE(programs[1] != ba::kNoVehicleProgram);
		REQUIRE(programs[2] != ba::kNoVehicleProgram);
		REQUIRE(programs[3] != ba::kNoVehicleProgram);
		REQUIRE(f->assets.programs[programs[1]]->name.find("warning_missile_inbound") != std::string::npos);

		core::Result<std::shared_ptr<const host::GunplayLevel>> gunplay_level = host::load_gunplay_level(
				f->mount.install, "MP_007", "ConquestSmall0", host::GunplayLoadOptions{ true, true });
		REQUIRE_MESSAGE(gunplay_level.ok(), (gunplay_level.ok() ? std::string() : gunplay_level.error().message));
		std::vector<sim::StaticTriangle> tris;
		sim_world_test::add_floor(tris, -2000.0f, -2000.0f, 2000.0f, 2000.0f, 0.0f);
		core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes =
				sim::build_static_world(std::span<const sim::StaticTriangle>(tris));
		REQUIRE_MESSAGE(shapes.ok(), (shapes.ok() ? std::string() : shapes.error().message));
		host::SharedLevel shared;
		shared.level = "MP_007";
		shared.mode = "ConquestSmall0";
		shared.static_world = *shapes;
		shared.gunplay = *gunplay_level;
		shared.vehicles = f->level;
		core::Result<std::shared_ptr<const host::ClientGunplayInputs>> plain = host::client_gunplay_inputs(shared);
		REQUIRE_MESSAGE(plain.ok(), (plain.ok() ? std::string() : plain.error().message));
		auto inputs = std::make_shared<host::ClientGunplayInputs>(**plain);
		auto table = std::make_shared<sw::WeaponTable>(*inputs->table);
		uint16_t javelin = sw::kNoWeapon;
		for (size_t i = 0; i < table->defs.size(); ++i) {
			if (table->defs[i].variant == "weapons/fgm148/u_fgm148") {
				javelin = uint16_t(i);
			}
		}
		REQUIRE(javelin != sw::kNoWeapon);
		REQUIRE(javelin < net::kMaxWireDefs);
		REQUIRE(table->defs[javelin].projectile.guidance.present);
		REQUIRE(table->defs[javelin].projectile.guidance.warn_vehicles);
		sw::WeaponSimDef missile = table->defs[javelin];
		missile.projectile.guidance.use_static = false;
		missile.projectile.guidance.use_target = false;
		missile.projectile.gravity_when_guided = false;
		missile.projectile.gravity = 0.0f;
		missile.projectile.drag = 0.0f;
		missile.projectile.launch_velocity = { 0.0f, 0.0f, 50.0f };
		table->defs[javelin] = missile;
		table->hash = sw::weapon_table_hash(*table);
		inputs->table = table;
		core::Result<std::shared_ptr<const sw::WeaponTable>> built =
				host::build_client_weapon_table(*inputs, OPENBF3_MECHANICS_CFG, 0);
		REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));

		const uint8_t own_slot = 3;
		host::ClientSessionConfig config;
		config.gunplay = inputs;
		config.mechanics_cfg = OPENBF3_MECHANICS_CFG;
		host::ClientEvents events(own_slot);
		const host::MonotonicClock clock = [] { return uint64_t(0); };
		const std::array<net::SoldierGear, net::kMaxSlots> gear{};
		host::ClientGunplay client(config, events, own_slot, clock, gear);
		net::MatchInfo match;
		match.level = shared.level;
		match.mode = shared.mode;
		match.slot = own_slot;
		match.match_seed = 131;
		match.weapon_hash = host::client_weapon_hash(**built, *inputs->capsules);
		match.kit_hash = 0;
		match.weapon_flags = 0;
		match.max_rewind_ticks = 64;
		const std::optional<host::GunplayRefusal> refused = client.match_info(match, shared);
		if (refused.has_value()) {
			FAIL(refused->detail);
		}

		auto frame = std::make_unique<host::PresentationFrame>();
		frame->valid = true;
		frame->serial = 1;
		frame->tick = 1;
		host::PresentedVehicle tank = parked(*f->level, *spawner);
		tank.occupants[0] = own_slot;
		tank.rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
		tank.com_position = { 0.0f, 100.0f, 0.0f };
		frame->vehicle_count = 1;
		frame->vehicles[0] = tank;
		sim::Vec3 hull_origin = tank.com_position;
		for (size_t k = 0; k < 3; ++k) {
			hull_origin[k] -= tank_kind.model->center_of_mass[k];
		}
		const sim::Vec3 box_centre{ hull_origin[0] + tank_kind.box.centre[0], hull_origin[1] + tank_kind.box.centre[1],
			hull_origin[2] + tank_kind.box.centre[2] };

		net::ShotEvents shots;
		shots.server_tick = 2;
		net::RemoteShot locked;
		locked.slot = 9;
		locked.shot_index = 1;
		locked.def = javelin;
		locked.time = sw::tick_start(2);
		locked.origin = { 0.0f, 100.0f, 0.0f };
		locked.direction = { 0.0f, 0.0f, 1.0f };
		locked.lock_target = sim::vehicles::kVehicleTargetIdBase + uint32_t(*spawner);
		shots.shots.push_back(locked);
		net::RemoteShot looking = locked;
		looking.slot = 10;
		looking.shot_index = 2;
		looking.lock_target = sw::kNoLockTarget;
		looking.origin = { box_centre[0], box_centre[1], box_centre[2] - 100.0f };
		shots.shots.push_back(looking);
		const std::vector<uint8_t> bytes =
				net::encode_shot_events(shots, inputs->shot_frame, sim::Vec3{ 0.0f, 101.6f, 0.0f });
		REQUIRE_FALSE(bytes.empty());
		net::NetSim::Datagram datagram;
		datagram.bytes = bytes;
		client.shot_events(datagram);

		core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(shared.static_world);
		REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error().message));
		constexpr int kTicks = 60;
		std::array<float, kTicks + 1> warn{};
		for (int t = 1; t <= kTicks; ++t) {
			frame->tick = sim::Tick(t);
			frame->render_ticks_at_publish = double(t);
			client.publish(*frame, {}, **world);
			client.guide_vehicles(*frame);
			warn[size_t(t)] = frame->vehicles[0].missile_warning;
		}
		int first = -1;
		for (int t = 1; t <= kTicks; ++t) {
			if (warn[size_t(t)] > 0.0f) {
				first = t;
				break;
			}
		}
		MESSAGE("missile warning values: ", warn[first > 0 ? size_t(first) : 0], " ", warn[20], " ", warn[25], " ",
				warn[30], " ", warn[40], " first tick ", first);
		REQUIRE(first > 0);
		CHECK(first >= 15);
		CHECK(first <= 18);
		for (int t = 1; t < first; ++t) {
			CHECK(warn[size_t(t)] == 0.0f);
		}
		CHECK(warn[size_t(first + 4)] == doctest::Approx(0.5f));
		CHECK(warn[size_t(first + 8)] > 0.5f);
		const double gain = double(warn[size_t(first + 24)]) - double(warn[size_t(first + 14)]);
		CHECK(gain == doctest::Approx(1.5 * 10.0 / 60.0).epsilon(0.02));
		CHECK(warn[size_t(first + 24)] > warn[size_t(first + 14)]);

		TriggerRig rig(*f);
		const float dt = float(kFrames) / float(ba::kMixRate);
		ba::VehicleTriggerView inside = trigger_view(tank, own_slot);
		inside.dt = dt;
		ba::VehicleTriggerView outside = trigger_view(tank, 9);
		outside.dt = dt;
		host::PresentedVehicle v = frame->vehicles[0];
		v.missile_warning = 0.0f;
		rig.frame(*f, v, inside);
		CHECK(rig.triggers->stats().warnings_started[1] == 0);
		v.missile_warning = warn[size_t(first)];
		rig.frame(*f, v, outside);
		CHECK(rig.triggers->stats().warnings_started[1] == 0);
		CHECK(rig.requests().empty());
		rig.frame(*f, v, inside);
		CHECK(rig.triggers->stats().warnings_started[1] == 1);
		CHECK(rig.triggers->stats().warning_playing == 1);
		CHECK(rig.triggers->last_handle() != ba::kNoInstance);
		CHECK(rig.pool.contains(rig.triggers->last_handle()));
		REQUIRE_FALSE(rig.requests().empty());
		CHECK(rig.requests().back() == f->assets.programs[programs[1]]->name);
		CHECK(rig.mixer->stats().active_instances.load() > 0);
		for (int t = first + 1; t <= first + 10 && t <= kTicks; ++t) {
			v.missile_warning = warn[size_t(t)];
			rig.frame(*f, v, inside);
		}
		CHECK(rig.triggers->stats().warnings_started[1] == 1);
		CHECK(rig.triggers->stats().warning_playing == 1);
		const uint64_t stopped_before = rig.triggers->stats().warnings_stopped;
		v.missile_warning = 0.0f;
		int expired = -1;
		for (int i = 1; i <= 120; ++i) {
			rig.frame(*f, v, inside);
			if (rig.triggers->stats().warning_playing == 0) {
				expired = i;
				break;
			}
		}
		REQUIRE(expired > 0);
		const double expired_s = double(expired) * double(dt);
		CHECK(expired_s > 0.9);
		CHECK(expired_s <= 1.1);
		CHECK(rig.triggers->stats().warnings_stopped > stopped_before);

		net::VehicleWire wire;
		wire.spawner = *spawner;
		wire.generation = 1;
		wire.team = tank.team;
		wire.seat_count = tank.seat_count;
		wire.occupants = tank.occupants;
		wire.state.body.com_position = tank.com_position;
		wire.state.body.rotation = tank.rotation;
		wire.health = net::kVehicleHealthFull;
		wire.lock_warning = 1;
		TriggerRig lock_rig(*f);
		ba::VehicleTriggerView lock_inside = trigger_view(tank, own_slot);
		lock_inside.dt = dt;
		host::PresentedVehicle wire_presented = host::present_vehicle(wire, 1);
		CHECK(wire_presented.lock_warning == 1);
		lock_rig.frame(*f, wire_presented, lock_inside);
		CHECK(lock_rig.triggers->stats().warnings_started[2] == 1);
		CHECK(lock_rig.triggers->stats().warning_playing == 2);
		REQUIRE_FALSE(lock_rig.requests().empty());
		CHECK(lock_rig.requests().back() == f->assets.programs[programs[2]]->name);
		for (int i = 0; i < 10; ++i) {
			lock_rig.frame(*f, wire_presented, lock_inside);
		}
		const uint64_t tracking_starts = lock_rig.triggers->stats().warnings_started[2];
		CHECK(tracking_starts == 1);
		wire.lock_warning = 2;
		wire_presented = host::present_vehicle(wire, 2);
		CHECK(wire_presented.lock_warning == 2);
		const uint64_t lock_stopped = lock_rig.triggers->stats().warnings_stopped;
		lock_rig.frame(*f, wire_presented, lock_inside);
		CHECK(lock_rig.triggers->stats().warnings_started[3] == 1);
		CHECK(lock_rig.triggers->stats().warning_playing == 3);
		CHECK(lock_rig.requests().back() == f->assets.programs[programs[3]]->name);
		for (int i = 0; i < 70; ++i) {
			lock_rig.frame(*f, wire_presented, lock_inside);
		}
		CHECK(lock_rig.triggers->stats().warnings_started[2] == tracking_starts);
		CHECK(lock_rig.triggers->stats().warnings_started[3] == 1);
		CHECK(lock_rig.triggers->stats().warnings_stopped > lock_stopped);
		CHECK(lock_rig.triggers->stats().warning_playing == 3);
		wire.lock_warning = 0;
		wire_presented = host::present_vehicle(wire, 3);
		for (int i = 0; i < 70; ++i) {
			lock_rig.frame(*f, wire_presented, lock_inside);
		}
		CHECK(lock_rig.triggers->stats().warning_playing == 0);
		std::printf(
				"audio.vehicles.triggers: end-to-end missile warning first at tick %d (%.3f), values %.3f -> %.3f; "
				"missing sound stopped %llu; wire Locking starts %llu, Locked starts %llu, stopped %llu\n", first,
				double(first) / 60.0, double(warn[size_t(first + 4)]), double(warn[size_t(first + 8)]),
				(unsigned long long)rig.triggers->stats().warnings_stopped,
				(unsigned long long)lock_rig.triggers->stats().warnings_started[2],
				(unsigned long long)lock_rig.triggers->stats().warnings_started[3],
				(unsigned long long)lock_rig.triggers->stats().warnings_stopped);
		check_unchanged(*f);
	}
}
