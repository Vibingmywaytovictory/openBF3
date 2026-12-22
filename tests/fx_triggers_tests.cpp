#include <doctest/doctest.h>

#include "fx_test_support.h"
#include "test_support.h"
#include "weapons_support.h"

#include "bf3/audio/impact_audio.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/material_grid.h"
#include "bf3/core/gameplay/soldier_decals.h"
#include "bf3/core/gameplay/vehicle_def.h"
#include "bf3/core/gameplay/weapon_blob.h"
#include "bf3/core/gameplay/weapon_catalog.h"
#include "bf3/core/gameplay/weapon_resolver.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/level/collision_soup.h"
#include "bf3/core/res/res_loader.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/core/util/text.h"
#include "bf3/fx/effect_compiler.h"
#include "bf3/fx/effect_library.h"
#include "bf3/fx/emitter_atlas.h"
#include "bf3/fx/fx_harness.h"
#include "bf3/fx/impact_table.h"
#include "bf3/fx/placed_effects.h"
#include "bf3/fx/render_prep.h"
#include "bf3/fx/simulator.h"
#include "bf3/fx/soldier_blood.h"
#include "bf3/fx/triggers.h"
#include "bf3/host/client_projectiles.h"
#include "bf3/host/client_session.h"
#include "bf3/host/client_wiring.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/level_load.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/presentation_events.h"
#include "bf3/net/protocol.h"
#include "bf3/render/effect_meshes.h"
#include "bf3/render/texture_prep.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/weapons/sim_time.h"
#include "bf3/sim_harness/shooting_range.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace bf3;
using namespace bf3::fx;
using fxt::DocBuilder;
using fxt::EffectBuilder;
using fxt::f32;
using fxt::flag;
using fxt::i32;

namespace tw = bf3::test::weapons;
namespace sw = bf3::sim::weapons;
namespace hk = bf3::host;

namespace {

constexpr uint32_t kNormTime = 1;
constexpr uint32_t kOne = 3;

constexpr const char *kMuzz1p = "fx/syn/fx_syn_muzz_1p";
constexpr const char *kMuzz3p = "fx/syn/fx_syn_muzz_3p";
constexpr const char *kShell = "fx/weapons/shells/fx_syn_shell";
constexpr const char *kTracer = "fx/syn/fx_syn_tracer";
constexpr const char *kImpactA = "fx/syn/fx_syn_impact_a";
constexpr const char *kImpactB = "fx/syn/fx_syn_impact_b";
constexpr const char *kImpactMetal = "fx/syn/fx_syn_impact_metal";
constexpr const char *kSoldier = "fx/syn/fx_syn_soldier";
constexpr const char *kWater = "fx/syn/fx_syn_water";
constexpr const char *kFrag = "fx/weapons/grenades/frag/fx_grenade_frag_01";
constexpr const char *kSounding = "fx/syn/fx_syn_sounding";
constexpr const char *kDecalConcrete = "decals/syn/decal_concrete";
constexpr const char *kDecalMetal = "decals/syn/decal_metal";
constexpr const char *kDecalScuff = "decals/syn/decal_scuff";
constexpr const char *kSoundConcrete = "sound/syn/impact_concrete";
constexpr const char *kSoundMetal = "sound/syn/impact_metal";
constexpr const char *kSoundWater = "sound/syn/impact_water";
constexpr const char *kSoundPatch = "sound/syn/effect_patch";

constexpr uint8_t kConcrete = 8, kMetal = 3, kWaterMat = 18, kScuff = 20, kEmptyMat = 200;

constexpr uint64_t kMatch = 0x5eed5eedull;

DocBuilder simple_doc(uint32_t p_seed, uint32_t p_max_count = 8, float p_rate = 10, float p_life = 1, float p_window = 0) {
	DocBuilder d(p_seed, p_max_count, p_window);
	d.proc("SpawnRateData", { { "SpawnRate", f32(p_rate) }, { "DistributeOverTime", flag(true) } }, kOne);
	d.proc("UpdateAgeData", { { "Lifetime", f32(p_life) } }, kNormTime);
	d.proc("UpdateLinearVelocityData");
	return d;
}

struct Syn {
	fxt::MemResolver db;
	std::optional<ImpactTable> impacts;
	std::unique_ptr<EffectLibrary> library;
	std::shared_ptr<FireEffectTable> fire;
	std::map<std::string, uint32_t> seeds;
};

void add_effect(Syn &r_s, const std::string &p_name, uint32_t p_seed, std::vector<float> p_probabilities, float p_cull = 0, bool p_sound = false,
		uint32_t p_instances = 64) {
	EffectBuilder e(p_seed, p_instances);
	fxt::set(e.entity(), "CullDistance", f32(p_cull));
	for (const float p : p_probabilities) {
		e.emitter(1, p);
	}
	if (p_sound) {
		e.sound(900);
	}
	REQUIRE(r_s.db.set(p_name, e.done()));
	r_s.seeds[p_name] = p_seed;
}

std::vector<uint32_t> cell_relations(fxt::Partition &r_p, Syn &r_s, std::vector<std::string> p_effects, float p_spread, bool p_mirror, const char *p_decal,
		const char *p_sound) {
	std::vector<uint32_t> out;
	fxt::Vals v{ { "ImpactEffectMaxSpreadAngle", f32(p_spread) }, { "MirrorImpactDirection", flag(p_mirror) } };
	fxt::Array a;
	for (const std::string &e : p_effects) {
		a.words.push_back(r_p.ext(r_s.seeds.at(e), 0).word);
	}
	fxt::set(v, "ImpactEffects", r_p.array(std::move(a)));
	out.push_back(r_p.ref(r_p.add({ "MaterialRelationEffectData", std::move(v) })).word);
	if (p_decal != nullptr) {
		out.push_back(r_p.ref(r_p.add({ "MaterialRelationDecalData", { { "Decal", r_p.ext(r_s.seeds.at(p_decal), 0) } } })).word);
	}
	if (p_sound != nullptr) {
		out.push_back(r_p.ref(r_p.add({ "MaterialRelationSoundData", { { "ImpactSound", r_p.ext(r_s.seeds.at(p_sound), 0) } } })).word);
	}
	return out;
}

WeaponFireEffects rifle_effects() {
	WeaponFireEffects w;
	FireEffect m1;
	m1.blueprint = kMuzz1p;
	m1.offset = fire_effect_offset({ 0, 0.028f, 0.99f }, {});
	m1.update_transform = true;
	FireEffect s1;
	s1.blueprint = kShell;
	s1.offset = fire_effect_offset({ -0.013f, 0.026f, 0.44f }, {});
	s1.shell = true;
	FireEffect m3;
	m3.blueprint = kMuzz3p;
	m3.offset = fire_effect_offset({ 0, 0.028f, 0.99f }, {});
	FireEffect s3 = s1;
	s3.offset = fire_effect_offset({ 0, 0.03f, 0.43f }, {});
	w.first_person = { m1, s1 };
	w.third_person = { m3, s3 };
	w.tracer = kTracer;
	w.trace_frequency = 1;
	w.bullet_material = 1;
	w.firearm = true;
	w.tracer_speed = 900;
	w.tracer_ttl = 1.5f;
	w.converge = 30;
	return w;
}

std::shared_ptr<FireEffectTable> small_fire_table() {
	auto t = std::make_shared<FireEffectTable>();
	t->defs.push_back(rifle_effects());
	WeaponFireEffects g;
	g.firearm = false;
	g.bullet_material = 1;
	g.detonation = kFrag;
	t->defs.push_back(g);
	WeaponFireEffects k;
	k.firearm = false;
	k.bullet_material = 1;
	t->defs.push_back(k);
	t->default_detonation = kFrag;
	return t;
}

std::unique_ptr<Syn> make_syn(std::shared_ptr<FireEffectTable> p_fire = small_fire_table()) {
	auto s = std::make_unique<Syn>();
	REQUIRE(s->db.set("fx/syn/doc", simple_doc(1).p));
	uint32_t seed = 10;
	add_effect(*s, kMuzz1p, seed++, { 1.0f, 0.75f });
	add_effect(*s, kMuzz3p, seed++, { 1.0f });
	add_effect(*s, kShell, seed++, { 1.0f });
	add_effect(*s, kTracer, seed++, { 1.0f }, 0, false, 1024);
	add_effect(*s, kImpactA, seed++, { 1.0f });
	add_effect(*s, kImpactB, seed++, { 1.0f });
	add_effect(*s, kImpactMetal, seed++, { 1.0f }, 50.0f);
	add_effect(*s, kSoldier, seed++, { 1.0f });
	add_effect(*s, kWater, seed++, { 1.0f });
	add_effect(*s, kFrag, seed++, { 1.0f });
	REQUIRE(s->db.set(kSoundPatch, fxt::target(900)));
	s->seeds[kSoundPatch] = 900;
	add_effect(*s, kSounding, seed++, { 1.0f }, 0, true);
	for (const char *t : { kDecalConcrete, kDecalMetal, kDecalScuff, kSoundConcrete, kSoundMetal, kSoundWater }) {
		REQUIRE(s->db.set(t, fxt::target(seed)));
		s->seeds[t] = seed++;
	}

	constexpr size_t kRows = 9;
	std::array<uint32_t, 256> map{};
	map[1] = 1;
	map[0] = 2;
	map[kConcrete] = 2;
	map[kMetal] = 3;
	map[kWaterMat] = 4;
	map[kSoldierBodyMaterial] = 5;
	map[kSoldierChestMaterial] = 6;
	map[kSoldierHeadMaterial] = 7;
	map[kScuff] = 8;
	fxt::Partition p;
	p.seed = 500;
	p.add({ "MaterialGridData", {} });
	fxt::Array idx{ "*i", {}, {} };
	idx.words.assign(map.begin(), map.end());
	fxt::Array rows{ "MaterialInteractionGridRow", {}, {} };
	for (size_t r = 0; r < kRows; ++r) {
		fxt::Array items{ "MaterialRelationPropertyPair", {}, {} };
		for (size_t c = 0; c < kRows; ++c) {
			fxt::Array props;
			if (r == 1) {
				switch (c) {
					case 2:
						props.words = cell_relations(p, *s, { kImpactA, kImpactB }, 30, false, kDecalConcrete, kSoundConcrete);
						break;
					case 3:
						props.words = cell_relations(p, *s, { kImpactMetal }, 0, true, kDecalMetal, kSoundMetal);
						break;
					case 4:
						props.words = cell_relations(p, *s, { kWater }, 0, false, nullptr, kSoundWater);
						break;
					case 5:
					case 6:
						props.words = cell_relations(p, *s, { kSoldier }, 90, false, nullptr, nullptr);
						break;
					case 7:
						props.words = cell_relations(p, *s, { kSoldier }, 0, false, nullptr, nullptr);
						break;
					case 8:
						props.words = { p.ref(p.add({ "MaterialRelationDecalData", { { "Decal", p.ext(s->seeds.at(kDecalScuff), 0) } } })).word };
						break;
					default:
						break;
				}
			}
			items.structs.push_back({ { "PhysicsMaterialProperties", p.array(std::move(props)) } });
		}
		rows.structs.push_back({ { "Items", p.array(std::move(items)) } });
	}
	fxt::set(p.instances[0].values, "MaterialIndexMap", p.array(std::move(idx)));
	fxt::set(p.instances[0].values, "DefaultMaterialIndex", i32(0));
	fxt::set(p.instances[0].values, "InteractionGrid", p.array(std::move(rows)));
	REQUIRE(s->db.set("fx/syn/grid", p));
	core::gameplay::WorkBudget budget;
	core::Result<ImpactTable> table = ImpactTable::load(s->db, "fx/syn/grid", budget);
	REQUIRE_MESSAGE(table.ok(), (table.ok() ? std::string() : table.error().message));
	s->impacts.emplace(std::move(*table));
	EffectLibrary::Sources src;
	src.fx.db = &s->db;
	const fxt::MemResolver *db = &s->db;
	src.fx.digest = [db](std::string_view p_name) { return db->digest(p_name); };
	src.impacts = &*s->impacts;
	s->library = std::make_unique<EffectLibrary>(src);
	s->fire = std::move(p_fire);
	return s;
}

hk::PresentClock clock_at(int64_t p_time) {
	hk::PresentClock c;
	c.predicted_valid = c.render_valid = true;
	c.predicted = c.render = p_time;
	return c;
}

hk::PresentEvent ev(hk::PresentKind p_kind, uint8_t p_slot, uint32_t p_id, uint16_t p_def, const Vec3 &p_pos, const Vec3 &p_dir, int64_t p_time = 0) {
	hk::PresentEvent e;
	e.kind = p_kind;
	e.timeline = p_kind == hk::PresentKind::OwnShot ? hk::PresentTimeline::Predicted : hk::PresentTimeline::Render;
	e.slot = p_slot;
	e.id = p_id;
	e.def = p_def;
	e.time = p_time;
	e.pos[0] = p_pos.x, e.pos[1] = p_pos.y, e.pos[2] = p_pos.z;
	e.dir[0] = p_dir.x, e.dir[1] = p_dir.y, e.dir[2] = p_dir.z;
	if (p_kind == hk::PresentKind::OwnShot || p_kind == hk::PresentKind::RemoteShot) {
		e.seed = hk::effect_seed(kMatch, p_slot, p_id);
		e.extra = 1;
		e.value = 1;
	}
	return e;
}

hk::PresentEvent impact(uint8_t p_slot, uint32_t p_id, uint8_t p_material, const Vec3 &p_pos, const Vec3 &p_normal, uint32_t p_ordinal = 0, uint8_t p_pellet = 0) {
	hk::PresentEvent e = ev(hk::PresentKind::Impact, p_slot, p_id, 0, p_pos, p_normal);
	e.material = p_material;
	e.pellet = p_pellet;
	e.extra = p_ordinal;
	e.seed = hk::impact_seed(hk::effect_seed(kMatch, p_slot, p_id), p_pellet, p_ordinal);
	return e;
}

float len(const Vec3 &a) {
	return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
}
float dot3(const Vec3 &a, const Vec3 &b) {
	return a.x * b.x + a.y * b.y + a.z * b.z;
}
Vec3 sub3(const Vec3 &a, const Vec3 &b) {
	return { a.x - b.x, a.y - b.y, a.z - b.z };
}
Vec3 cross3(const Vec3 &a, const Vec3 &b) {
	return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
bool near3(const Vec3 &a, const Vec3 &b, float p_eps = 1e-4f) {
	return len(sub3(a, b)) <= p_eps;
}
void check_frame(const Transform &p_t) {
	CHECK(std::fabs(len(p_t.right) - 1) < 1e-4f);
	CHECK(std::fabs(len(p_t.up) - 1) < 1e-4f);
	CHECK(std::fabs(len(p_t.forward) - 1) < 1e-4f);
	CHECK(std::fabs(dot3(p_t.right, p_t.up)) < 1e-4f);
	CHECK(std::fabs(dot3(p_t.up, p_t.forward)) < 1e-4f);
	CHECK(dot3(p_t.right, cross3(p_t.up, p_t.forward)) > 0.999f);
}

std::vector<const TriggerStart *> starts_of(const FxTriggers &p_t, std::string_view p_def) {
	std::vector<const TriggerStart *> out;
	for (const TriggerStart &s : p_t.starts()) {
		if (s.def != nullptr && s.def->name == p_def) {
			out.push_back(&s);
		}
	}
	return out;
}

const FxView kNear{ { 0, 1.6f, 0 }, { 0, 0, 1 } };

}

TEST_SUITE("fx-triggers-unit") {

TEST_CASE("frames, offsets, aim and fallback muzzles, seeds") {
	const Transform f = effect_frame({ 1, 2, 3 }, { 0, 0, 5 }, { 0, 1, 0 });
	check_frame(f);
	CHECK(near3(f.up, { 0, 0, 1 }));
	CHECK(near3(f.forward, { 0, 1, 0 }));
	CHECK(near3(f.trans, { 1, 2, 3 }));

	check_frame(effect_frame({}, {}, {}));
	check_frame(effect_frame({}, { 0, 1, 0 }, { 0, 1, 0 }));
	check_frame(effect_frame({}, { 0, 0, 1 }, { 0, 0, 1 }));
	check_frame(effect_frame({}, { std::nanf(""), 0, 0 }, { 0, 0, 1 }));

	Transform w;
	w.trans = { 4, 5, 6 };
	const Transform e = effect_frame_of_weapon(w);
	check_frame(e);
	CHECK(near3(e.up, { 0, 0, 1 }));
	CHECK(near3(e.forward, { 0, 1, 0 }));
	const Transform back = weapon_of_effect_frame(e);
	CHECK(near3(back.right, w.right));
	CHECK(near3(back.up, w.up));
	CHECK(near3(back.forward, w.forward));

	const Transform r = fire_effect_offset({ 0, 0, 1 }, { 0, 90, 0 });
	CHECK(near3(r.forward, { 1, 0, 0 }));
	CHECK(near3(r.trans, { 0, 0, 1 }));

	const MuzzleSample a = aim_muzzle(3, { 0, 1.6f, 0 }, { 0, 0, 2 }, {});
	REQUIRE(a.valid);
	check_frame(a.transform);
	CHECK(near3(a.transform.up, { 0, 0, 1 }));
	CHECK(a.transform.trans.z == doctest::Approx(kFallbackMuzzleForward));
	CHECK(a.transform.trans.y == doctest::Approx(1.6f + kFallbackMuzzleUp));
	CHECK(std::fabs(a.transform.trans.x) == doctest::Approx(kFallbackMuzzleRight));
	CHECK_FALSE(aim_muzzle(3, { std::nanf(""), 0, 0 }, { 0, 0, 1 }, {}).valid);
	hk::PresentedSoldier soldier;
	soldier.slot = 4;
	soldier.position = { 10, 0, 10 };
	soldier.eye_height = 1.6f;
	soldier.yaw = 0.0f;
	soldier.pitch = 0.0f;
	const MuzzleSample fb = fallback_muzzle(soldier);
	REQUIRE(fb.valid);
	CHECK(fb.slot == 4);
	CHECK(near3(fb.transform.up, { 0, 0, 1 }));
	CHECK(fb.transform.trans.y == doctest::Approx(1.6f + kFallbackMuzzleUp));

	std::set<uint64_t> seen;
	for (uint8_t p = 0; p < 8; ++p) {
		for (uint32_t i = 0; i < 4; ++i) {
			CHECK(seen.insert(trigger_seed(77, TriggerPurpose(p), i)).second);
		}
	}
	CHECK(soldier_seed(kMatch, 1, 2, 0) == hk::impact_seed(hk::effect_seed(kMatch, 1, 2), 0, kSoldierOrdinal));
	CHECK(soldier_seed(kMatch, 1, 2, 0) != soldier_seed(kMatch, 1, 2, 1));
	CHECK(detonation_seed(kMatch, 1, 2) != detonation_seed(kMatch, 1, 3));
}

TEST_CASE("decal textures and placements") {
	const std::vector<std::string> tex{ "decals/impacts/concrete/decal_concrete_s_01_d", "decals/impacts/concrete/decal_concrete_s_01_n",
		"decals/impacts/glass/decal_glass_01_d", "decals/impacts/metal/decal_metal_s_01_d", "decals/impacts/metal/decal_metalglow_01_d",
		"decals/impacts/scorch/d_scorch_01_n", "decals/impacts/scorch/decal_scorch_01_c", "decals/impacts/decal_s_01_d" };
	CHECK(pick_decal_texture("Decals/Impacts/Concrete/Decal_Concrete_S_01", tex) == "decals/impacts/concrete/decal_concrete_s_01_d");
	CHECK(pick_decal_texture("decals/impacts/glass/decal_glass_s_01", tex) == "decals/impacts/glass/decal_glass_01_d");
	CHECK(pick_decal_texture("decals/impacts/metal/decal_metalarmor_s_01", tex) == "decals/impacts/metal/decal_metal_s_01_d");
	CHECK(pick_decal_texture("decals/impacts/scorch/decal_scorchmark_m_01", tex) == "decals/impacts/scorch/decal_scorch_01_c");
	CHECK(pick_decal_texture("decals/impacts/cloth/decal_cloth_s_01", tex).empty());
	CHECK(pick_decal_texture("", tex).empty());
	DecalTemplate d;
	d.size = 0.2f;
	d.random_size = 0.16f;
	d.random_rotation = 180.0f;
	float lo = 1, hi = 0, rmin = 10, rmax = -10;
	for (uint64_t s = 0; s < 500; ++s) {
		const DecalPlacement p = decal_placement(d, splitmix64(s));
		lo = std::min(lo, p.size);
		hi = std::max(hi, p.size);
		rmin = std::min(rmin, p.rotation);
		rmax = std::max(rmax, p.rotation);
	}
	CHECK(lo >= 0.2f);
	CHECK(hi <= 0.36f);
	CHECK(hi - lo > 0.12f);
	CHECK(rmin >= -3.1416f);
	CHECK(rmax <= 3.1416f);
	CHECK(rmax - rmin > 5.5f);

	fxt::MemResolver db;
	CHECK_FALSE(load_decal_template(db, "decals/none", tex).ok());
	REQUIRE(db.set("decals/syn/target", fxt::target(3)));
	CHECK_FALSE(load_decal_template(db, "decals/syn/target", tex).ok());
}

TEST_CASE("decal keys: BC1 decode, the magenta key, the RGBA mip chain, hostile sizes") {

	const uint16_t c0 = uint16_t((31u << 11) | 31u), c1 = 0;
	const std::array<uint8_t, 8> block{ uint8_t(c0 & 0xFF), uint8_t(c0 >> 8), uint8_t(c1 & 0xFF), uint8_t(c1 >> 8), 0x00, 0x55, 0xAA, 0xFF };
	core::Result<std::vector<uint8_t>> rgba = decode_bc1(block, 4, 4);
	REQUIRE(rgba.ok());
	REQUIRE(rgba->size() == 64);
	auto texel = [&](uint32_t p_x, uint32_t p_y) {
		const uint8_t *t = rgba->data() + (size_t(p_y) * 4 + p_x) * 4;
		return std::array<int, 4>{ t[0], t[1], t[2], t[3] };
	};
	CHECK(texel(1, 0) == std::array<int, 4>{ 255, 0, 255, 255 });
	CHECK(texel(2, 1) == std::array<int, 4>{ 0, 0, 0, 255 });
	CHECK(texel(0, 2) == std::array<int, 4>{ 170, 0, 170, 255 });
	CHECK(texel(3, 3) == std::array<int, 4>{ 85, 0, 85, 255 });
	CHECK(magenta_share(*rgba) == doctest::Approx(0.25f));

	const std::array<uint8_t, 8> three{ 0, 0, uint8_t(c0 & 0xFF), uint8_t(c0 >> 8), 0xFF, 0xFF, 0xFF, 0xFF };
	core::Result<std::vector<uint8_t>> t3 = decode_bc1(three, 4, 4);
	REQUIRE(t3.ok());
	CHECK((*t3)[3] == 0);

	std::vector<uint8_t> px{ 255, 0, 255, 255, 191, 64, 191, 255, 100, 120, 90, 255, 128, 0, 255, 255 };
	unkey_magenta(px);
	CHECK(px[3] == 0);
	CHECK(px[7] == doctest::Approx(128).epsilon(0.02));
	CHECK(px[4] == doctest::Approx(127).epsilon(0.03));
	CHECK(px[5] == doctest::Approx(127).epsilon(0.03));
	CHECK(px[6] == doctest::Approx(127).epsilon(0.03));
	CHECK(std::vector<uint8_t>(px.begin() + 8, px.begin() + 12) == std::vector<uint8_t>{ 120, 120, 120, 255 });
	CHECK(px[12] == px[14]);
	CHECK(px[12] == 0);
	CHECK(px[15] == doctest::Approx(127).epsilon(0.02));

	std::vector<uint8_t> level(4 * 2 * 4, 0);
	for (size_t i = 0; i < 8; ++i) {
		level[i * 4 + 0] = 200;
		level[i * 4 + 3] = (i % 2 == 0) ? 255 : 0;
	}
	uint32_t levels = 0;
	const std::vector<uint8_t> chain = rgba_mip_chain(level, 4, 2, &levels);
	CHECK(levels == 3);
	REQUIRE(chain.size() == (8 + 2 + 1) * 4);
	CHECK(chain[32] == 200);
	CHECK(chain[35] == doctest::Approx(128).epsilon(0.02));

	CHECK_FALSE(decode_bc1(std::span<const uint8_t>(block.data(), 7), 4, 4).ok());
	CHECK_FALSE(decode_bc1(block, 8, 4).ok());
	CHECK_FALSE(decode_bc1(block, 0, 4).ok());
	CHECK_FALSE(decode_bc1(block, 5000, 4).ok());
	CHECK(rgba_mip_chain(level, 4, 4, &levels).empty());
	CHECK(levels == 0);
	CHECK(rgba_mip_chain(level, 0, 2, nullptr).empty());
	CHECK(magenta_share({}) == 0.0f);
}

TEST_CASE("decal texture rule: BC3 decode, alpha, magenta key, opaque masks refused, hostile input") {

	std::array<uint8_t, 16> bc3{};
	bc3[0] = 255;
	bc3[1] = 0;

	uint64_t abits = 0;
	for (int i = 8; i < 16; ++i) {
		abits |= uint64_t(1) << (3 * i);
	}
	for (int i = 0; i < 6; ++i) {
		bc3[size_t(2 + i)] = uint8_t(abits >> (8 * i));
	}
	bc3[8] = 0xFF;
	bc3[9] = 0xFF;
	bc3[10] = 0;
	bc3[11] = 0;
	core::Result<std::vector<uint8_t>> d3 = decode_bc3(bc3, 4, 4);
	REQUIRE(d3.ok());
	CHECK((*d3)[3] == 255);
	CHECK((*d3)[8 * 4 + 3] == 0);
	CHECK((*d3)[0] == 255);
	CHECK(transparent_share(*d3) == doctest::Approx(0.5f));
	CHECK_FALSE(decode_bc3(std::span<const uint8_t>(bc3.data(), 15), 4, 4).ok());
	CHECK_FALSE(decode_bc3(bc3, 0, 4).ok());

	core::Result<DecalTexturePrep> a = prepare_decal_texture(DecalPixelFormat::Bc3, bc3, 4, 4);
	REQUIRE(a.ok());
	CHECK(a->kind == DecalTextureKind::Alpha);
	CHECK(a->usable());
	CHECK(a->rgba_chain.empty());

	const uint16_t m0 = uint16_t((31u << 11) | 31u);
	const std::array<uint8_t, 8> keyed{ uint8_t(m0 & 0xFF), uint8_t(m0 >> 8), 0, 0, 0x00, 0x55, 0xAA, 0xFF };
	core::Result<DecalTexturePrep> k = prepare_decal_texture(DecalPixelFormat::Bc1, keyed, 4, 4);
	REQUIRE(k.ok());
	CHECK(k->kind == DecalTextureKind::MagentaKeyed);
	CHECK(k->magenta == doctest::Approx(0.25f));
	CHECK(k->transparent >= kMinDecalTransparentShare);
	CHECK(k->levels == 3);
	CHECK(k->rgba_chain.size() == (16 + 4 + 1) * 4);

	const uint16_t red = uint16_t(31u << 11), yellow = uint16_t((31u << 11) | (63u << 5));
	const std::array<uint8_t, 8> mask{ uint8_t(yellow & 0xFF), uint8_t(yellow >> 8), uint8_t(red & 0xFF), uint8_t(red >> 8), 0x05, 0x50, 0x05, 0x50 };
	core::Result<DecalTexturePrep> o = prepare_decal_texture(DecalPixelFormat::Bc1, mask, 4, 4);
	REQUIRE(o.ok());
	CHECK(o->kind == DecalTextureKind::Opaque);
	CHECK_FALSE(o->usable());
	CHECK(o->transparent == 0.0f);

	std::vector<uint8_t> rgba(4 * 4 * 4, 200);
	CHECK(prepare_decal_texture(DecalPixelFormat::Rgba8, rgba, 4, 4)->kind == DecalTextureKind::Opaque);
	for (size_t i = 0; i < 4; ++i) {
		rgba[i * 4 + 3] = 0;
	}
	CHECK(prepare_decal_texture(DecalPixelFormat::Rgba8, rgba, 4, 4)->kind == DecalTextureKind::Alpha);

	CHECK(prepare_decal_texture(DecalPixelFormat::Other, rgba, 4, 4)->kind == DecalTextureKind::Unsupported);
	CHECK(std::string(decal_texture_kind_name(DecalTextureKind::Opaque)) == "opaque");

	CHECK_FALSE(prepare_decal_texture(DecalPixelFormat::Rgba8, std::span<const uint8_t>(rgba.data(), 63), 4, 4).ok());
	CHECK_FALSE(prepare_decal_texture(DecalPixelFormat::Bc1, std::span<const uint8_t>(keyed.data(), 4), 4, 4).ok());
	CHECK_FALSE(prepare_decal_texture(DecalPixelFormat::Bc3, bc3, 8, 8).ok());
	CHECK_FALSE(prepare_decal_texture(DecalPixelFormat::Bc1, keyed, 0, 4).ok());
	CHECK_FALSE(prepare_decal_texture(DecalPixelFormat::Rgba8, rgba, 5000, 4).ok());
	CHECK(transparent_share({}) == 0.0f);
}

TEST_CASE("name lists: fire table blueprints, impact sounds, effects, decals") {
	std::unique_ptr<Syn> s = make_syn();
	const std::vector<std::string> bp = s->fire->blueprints();
	CHECK(bp == std::vector<std::string>{ kMuzz1p, kMuzz3p, kTracer, kFrag, kShell });
	CHECK(impact_sound_names(*s->impacts) == std::vector<std::string>{ kSoundConcrete, kSoundMetal, kSoundWater });
	CHECK(impact_effect_names(*s->impacts) == std::vector<std::string>{ kImpactA, kImpactB, kImpactMetal, kSoldier, kWater });
	CHECK(impact_decal_names(*s->impacts) == std::vector<std::string>{ std::string(kScorchDecal), kDecalConcrete, kDecalMetal, kDecalScuff });
	CHECK(s->library->preload(bp, 2) == 0);
	CHECK(s->library->preload(impact_effect_names(*s->impacts), 2) == 0);
}

TEST_CASE("shots: 1p and 3p muzzles, shells per firearm shot, fallbacks, knife, the 1p flash fraction") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	cfg.match_seed = kMatch;
	FxTriggers t(world, *s->library, s->fire, cfg);

	MuzzleSample own;
	own.slot = 1;
	own.valid = true;
	own.first_person = true;
	own.transform = effect_frame({ 0, 1.5f, 0.5f }, { 0, 0, 1 }, { 0, 1, 0 });
	t.on_muzzles(std::span<const MuzzleSample>(&own, 1));
	hk::PresentEvent shot = ev(hk::PresentKind::OwnShot, 1, 0, 0, { 0, 1.6f, 0 }, { 0, 0, 1 });
	t.on_events(std::span<const hk::PresentEvent>(&shot, 1), clock_at(0), kNear);
	{
		const auto m = starts_of(t, kMuzz1p);
		REQUIRE(m.size() == 1);
		CHECK(m[0]->first_person);
		CHECK(m[0]->started);
		CHECK(m[0]->purpose == TriggerPurpose::Muzzle);
		CHECK(m[0]->seed == trigger_seed(shot.seed, TriggerPurpose::Muzzle, 0));
		CHECK(m[0]->transform == own.transform);
		const auto sh = starts_of(t, kShell);
		REQUIRE(sh.size() == 1);
		CHECK(sh[0]->purpose == TriggerPurpose::Shell);
		CHECK(sh[0]->seed == trigger_seed(shot.seed, TriggerPurpose::Shell, 1));

		const Vec3 d = sub3(sh[0]->transform.trans, own.transform.trans);
		CHECK(d.z == doctest::Approx(-0.55f).epsilon(1e-3));
		CHECK(d.y == doctest::Approx(-0.002f).epsilon(1e-2));
		CHECK(std::fabs(d.x) == doctest::Approx(0.013f).epsilon(1e-2));
		check_frame(sh[0]->transform);
		CHECK(starts_of(t, kTracer).empty());
	}
	CHECK(t.stats().muzzle_starts == 1);
	CHECK(t.stats().shells == 1);
	CHECK(t.stats().firearm_shots == 1);
	CHECK(t.stats().muzzle_fallbacks == 0);

	own.transform.trans.x += 0.1f;
	t.on_muzzles(std::span<const MuzzleSample>(&own, 1));
	CHECK(t.stats().attached_updates == 1);

	hk::PresentedSoldier other;
	other.slot = 5;
	other.position = { 3, 0, 3 };
	other.yaw = 0.5f;
	MuzzleSample crowd;
	crowd.slot = 5;
	crowd.valid = true;
	crowd.first_person = false;
	crowd.transform = effect_frame({ 3.0f + 0.9f * std::sin(0.5f), 1.35f, 3.0f + 0.9f * std::cos(0.5f) },
			{ std::sin(0.5f), 0, std::cos(0.5f) }, { 0, 1, 0 });
	CHECK_FALSE(crowd.transform == fallback_muzzle(other).transform);
	t.on_muzzles(std::span<const MuzzleSample>(&crowd, 1));
	hk::PresentEvent remote = ev(hk::PresentKind::RemoteShot, 5, 9, 0, { 3, 1.6f, 3 }, { std::sin(0.5f), 0, std::cos(0.5f) });
	t.on_events(std::span<const hk::PresentEvent>(&remote, 1), clock_at(0), kNear);
	{
		const auto m = starts_of(t, kMuzz3p);
		REQUIRE(m.size() == 1);
		CHECK_FALSE(m[0]->first_person);
		CHECK(m[0]->transform == crowd.transform);
		CHECK(starts_of(t, kMuzz1p).empty());
	}
	t.on_muzzles({});
	remote.id = 10;
	remote.seed = hk::effect_seed(kMatch, 5, 10);
	t.on_events(std::span<const hk::PresentEvent>(&remote, 1), clock_at(0), kNear);
	CHECK(t.stats().muzzle_fallbacks == 1);
	CHECK(starts_of(t, kMuzz3p).size() == 1);

	hk::PresentEvent thrown = remote;
	thrown.id = 11;
	thrown.seed = hk::effect_seed(kMatch, 5, 11);
	thrown.flags = uint8_t(hk::present_flags::kNoRound | hk::present_flags::kTracer);
	t.on_events(std::span<const hk::PresentEvent>(&thrown, 1), clock_at(0), kNear);
	CHECK(t.starts().empty());
	CHECK(t.stats().no_round_shots == 1);
	CHECK(t.stats().muzzle_fallbacks == 1);
	CHECK(t.live_tracers() == 0);

	hk::PresentEvent knife = ev(hk::PresentKind::OwnShot, 1, 1, 2, { 0, 1.6f, 0 }, { 0, 0, 1 });
	t.on_events(std::span<const hk::PresentEvent>(&knife, 1), clock_at(0), kNear);
	CHECK(t.starts().empty());
	CHECK(t.stats().firearm_shots == 3);
	CHECK(t.stats().shells == 3);

	FxTriggerConfig off = cfg;
	off.shells = false;
	t.set_config(off);
	hk::PresentEvent next = ev(hk::PresentKind::OwnShot, 1, 2, 0, { 0, 1.6f, 0 }, { 0, 0, 1 });
	t.on_events(std::span<const hk::PresentEvent>(&next, 1), clock_at(0), kNear);
	CHECK(starts_of(t, kShell).empty());
	CHECK(t.stats().shells == 3);
	t.set_config(cfg);

	t.on_muzzles(std::span<const MuzzleSample>(&own, 1));
	uint32_t flash = 0, shots = 0;
	for (uint32_t i = 100; i < 1100; ++i) {
		hk::PresentEvent e = ev(hk::PresentKind::OwnShot, 1, i, 0, { 0, 1.6f, 0 }, { 0, 0, 1 });
		t.on_events(std::span<const hk::PresentEvent>(&e, 1), clock_at(0), kNear);
		for (const TriggerStart *m : starts_of(t, kMuzz1p)) {
			++shots;
			flash += fx_component_selected(*m->def, 1, m->seed, kTierHigh) ? 1 : 0;
		}
		fx_step_frame(world, 1.0f / 60.0f);
	}
	CHECK(shots == 1000);
	CHECK(flash >= 710);
	CHECK(flash <= 790);
	MESSAGE("synthetic 1p flash component present in " << flash << " of 1000 shots");
	CHECK(t.stats().double_starts == 0);
}

TEST_CASE("shots: a vehicle shot's muzzle starts at the shot's own origin and aim, not on the seated soldier's weapon, "
		  "and is not attached to that weapon") {
	std::shared_ptr<FireEffectTable> fire = small_fire_table();
	fire->defs[0].third_person[0].update_transform = true;
	std::unique_ptr<Syn> s = make_syn(fire);
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	cfg.match_seed = kMatch;
	FxTriggers t(world, *s->library, s->fire, cfg);
	MuzzleSample seated;
	seated.slot = 5;
	seated.valid = true;
	seated.first_person = false;
	seated.transform = effect_frame({ 3.5f, 1.35f, 3.8f }, { 0, 0, 1 }, { 0, 1, 0 });
	t.on_muzzles(std::span<const MuzzleSample>(&seated, 1));

	hk::PresentEvent rifle = ev(hk::PresentKind::RemoteShot, 5, 1, 0, { 3.5f, 1.6f, 3.5f }, { 0, 0, 1 });
	t.on_events(std::span<const hk::PresentEvent>(&rifle, 1), clock_at(0), kNear);
	{
		const auto m = starts_of(t, kMuzz3p);
		REQUIRE(m.size() == 1);
		CHECK(m[0]->transform == seated.transform);
	}
	t.on_muzzles(std::span<const MuzzleSample>(&seated, 1));
	const uint64_t rifle_updates = t.stats().attached_updates;
	CHECK(rifle_updates == 1);

	const Vec3 origin{ 6.0f, 2.4f, 9.0f }, aim{ 0.6f, 0.0f, 0.8f };
	hk::PresentEvent cannon = ev(hk::PresentKind::RemoteShot, 5, 2, 0, origin, aim);
	cannon.flags = uint8_t(hk::present_flags::kVehicle);
	t.on_events(std::span<const hk::PresentEvent>(&cannon, 1), clock_at(0), kNear);
	{
		const auto m = starts_of(t, kMuzz3p);
		REQUIRE(m.size() == 1);
		CHECK(m[0]->transform == aim_muzzle(5, origin, aim, {}).transform);
		CHECK_FALSE(m[0]->transform == seated.transform);
	}
	CHECK(t.stats().muzzle_fallbacks == 0);
	t.on_muzzles(std::span<const MuzzleSample>(&seated, 1));
	CHECK(t.stats().attached_updates == rifle_updates + 1);
}
TEST_CASE("tracers: from the muzzle onto the aim over the converge distance, ended by the impact or the time to live") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	FxTriggers t(world, *s->library, s->fire, cfg);
	MuzzleSample own;
	own.slot = 1;
	own.valid = true;
	own.first_person = true;
	own.transform = effect_frame({ 0.15f, 1.48f, 0.55f }, { 0, 0, 1 }, { 0, 1, 0 });
	t.on_muzzles(std::span<const MuzzleSample>(&own, 1));
	const int64_t u = sw::kTimeUnitsPerSecond;
	hk::PresentEvent shot = ev(hk::PresentKind::OwnShot, 1, 0, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 10 * u);
	shot.flags = hk::present_flags::kTracer;
	t.on_events(std::span<const hk::PresentEvent>(&shot, 1), clock_at(10 * u), kNear);
	{
		const auto tr = starts_of(t, kTracer);
		REQUIRE(tr.size() == 1);
		CHECK_FALSE(tr[0]->first_person);
		CHECK(near3(tr[0]->transform.trans, own.transform.trans));
		CHECK(near3(tr[0]->transform.up, { 0, 0, 1 }));
	}
	CHECK(t.live_tracers() == 1);
	CHECK(t.stats().tracer_shots == 1);
	CHECK(t.stats().tracers == 1);
	fx_step_frame(world, 1.0f / 60.0f);
	t.on_events({}, clock_at(10 * u + u / 10), kNear);
	CHECK(t.live_tracers() == 1);

	hk::PresentEvent hit = impact(1, 0, kConcrete, { 0, 1.6f, 120 }, { 0, 0, -1 });
	hit.timeline = hk::PresentTimeline::Predicted;
	hit.time = 10 * u + u / 8;
	t.on_events(std::span<const hk::PresentEvent>(&hit, 1), clock_at(10 * u + u / 8), kNear);
	CHECK(t.live_tracers() == 1);
	t.on_events({}, clock_at(10 * u + u / 7), kNear);
	CHECK(t.live_tracers() == 0);

	hk::PresentEvent late = ev(hk::PresentKind::OwnShot, 1, 1, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 20 * u);
	late.flags = hk::present_flags::kTracer;
	t.on_events(std::span<const hk::PresentEvent>(&late, 1), clock_at(20 * u + u / 10), kNear);
	{
		const auto tr = starts_of(t, kTracer);
		REQUIRE(tr.size() == 1);
		CHECK(near3(tr[0]->transform.trans, { 0, 1.6f, 90 }, 1e-3f));
		CHECK(tr[0]->start_age == doctest::Approx(0.1f));
	}
	t.on_events({}, clock_at(22 * u), kNear);
	CHECK(t.live_tracers() == 0);

	FxTriggerConfig off = cfg;
	off.tracers = false;
	t.set_config(off);
	hk::PresentEvent quiet = ev(hk::PresentKind::OwnShot, 1, 2, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 30 * u);
	quiet.flags = hk::present_flags::kTracer;
	t.on_events(std::span<const hk::PresentEvent>(&quiet, 1), clock_at(30 * u), kNear);
	CHECK(t.stats().tracer_shots == 3);
	CHECK(t.stats().tracers == 2);

	t.set_config(cfg);
	for (uint32_t i = 0; i < kMaxTracers + 5; ++i) {
		hk::PresentEvent e = ev(hk::PresentKind::OwnShot, 1, 100 + i, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 40 * u);
		e.flags = hk::present_flags::kTracer;
		t.on_events(std::span<const hk::PresentEvent>(&e, 1), clock_at(40 * u), kNear);
	}
	CHECK(t.live_tracers() <= kMaxTracers);
	CHECK(t.stats().tracer_steals == 5);
}

TEST_CASE("impacts: cell choice by seed, spread cone, mirror, decal and sound cues, cull distance, empty cells") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	cfg.match_seed = kMatch;
	FxTriggers t(world, *s->library, s->fire, cfg);
	const Vec3 n{ 0, 0, -1 };
	uint32_t a = 0, b = 0;
	float worst = 0;
	for (uint32_t i = 0; i < 200; ++i) {
		const hk::PresentEvent e = impact(3, i, kConcrete, { 0, 1, 10 }, n);
		t.on_events(std::span<const hk::PresentEvent>(&e, 1), clock_at(0), kNear);
		REQUIRE(t.starts().size() == 1);
		const TriggerStart &st = t.starts()[0];
		CHECK(st.seed == trigger_seed(e.seed, TriggerPurpose::ImpactEffect, 0));
		a += st.def->name == kImpactA ? 1 : 0;
		b += st.def->name == kImpactB ? 1 : 0;
		const size_t expect = std::min<size_t>(1, size_t(fx_unit(trigger_seed(e.seed, TriggerPurpose::ImpactChoice, 0)) * 2.0f));
		CHECK(st.index == expect);
		check_frame(st.transform);
		worst = std::max(worst, std::acos(std::clamp(dot3(st.transform.up, n), -1.0f, 1.0f)) * 180.0f / 3.14159265f);
		REQUIRE(t.decals().size() == 1);
		CHECK(t.decals()[0].decal == kDecalConcrete);
		CHECK(near3(t.decals()[0].transform.up, n));
		CHECK(t.decals()[0].seed == trigger_seed(e.seed, TriggerPurpose::Decal, 0));
		REQUIRE(t.sounds().size() == 1);
		CHECK(t.sounds()[0].patch == kSoundConcrete);
		CHECK(t.sounds()[0].seed == e.seed);
		CHECK(near3(t.sounds()[0].position, { 0, 1, 10 }));
	}
	CHECK(a + b == 200);
	CHECK(a >= 70);
	CHECK(b >= 70);
	CHECK(worst <= 30.01f);
	CHECK(worst >= 15.0f);
	MESSAGE("concrete cell: " << a << " / " << b << " choices over 200 seeds, widest spread " << worst << " degrees (limit 30)");

	hk::PresentEvent shot = ev(hk::PresentKind::RemoteShot, 3, 500, 0, { 0, 1, 0 }, { 0.6f, 0, 0.8f });
	t.on_events(std::span<const hk::PresentEvent>(&shot, 1), clock_at(0), kNear);
	const hk::PresentEvent metal = impact(3, 500, kMetal, { 6, 1, 8 }, { 0, 0, -1 });
	t.on_events(std::span<const hk::PresentEvent>(&metal, 1), clock_at(0), kNear);
	{
		const auto m = starts_of(t, kImpactMetal);
		REQUIRE(m.size() == 1);
		CHECK(near3(m[0]->transform.up, { 0.6f, 0, -0.8f }, 1e-3f));
		REQUIRE(t.decals().size() == 1);
		CHECK(t.decals()[0].decal == kDecalMetal);
		CHECK(t.sounds().size() == 1);
	}

	const FxView far{ { 0, 1, 500 }, { 0, 0, 1 } };
	const hk::PresentEvent culled = impact(3, 501, kMetal, { 6, 1, 8 }, { 0, 0, -1 });
	const uint64_t before = t.stats().impacts_culled;
	t.on_events(std::span<const hk::PresentEvent>(&culled, 1), clock_at(0), far);
	CHECK(t.stats().impacts_culled == before + 1);
	CHECK(t.decals().empty());
	CHECK(t.sounds().empty());
	REQUIRE(t.starts().size() == 1);
	CHECK_FALSE(t.starts()[0].started);

	const hk::PresentEvent water = impact(3, 502, kWaterMat, { 0, 0, 5 }, { 0, 1, 0 });
	t.on_events(std::span<const hk::PresentEvent>(&water, 1), clock_at(0), kNear);
	CHECK(starts_of(t, kWater).size() == 1);
	CHECK(t.decals().empty());
	CHECK(t.sounds().size() == 1);
	const hk::PresentEvent scuff = impact(3, 503, kScuff, { 0, 0, 5 }, { 0, 1, 0 });
	t.on_events(std::span<const hk::PresentEvent>(&scuff, 1), clock_at(0), kNear);
	CHECK(t.starts().empty());
	REQUIRE(t.decals().size() == 1);
	CHECK(t.decals()[0].decal == kDecalScuff);
	const uint64_t empty_before = t.stats().impacts_empty;
	const hk::PresentEvent nothing = impact(3, 504, kEmptyMat, { 0, 0, 5 }, { 0, 1, 0 });
	t.on_events(std::span<const hk::PresentEvent>(&nothing, 1), clock_at(0), kNear);
	CHECK(t.stats().impacts_empty == empty_before + 1);
	CHECK(t.starts().empty());

	FxTriggerConfig off = cfg;
	off.impacts = false;
	t.set_config(off);
	const hk::PresentEvent quiet = impact(3, 505, kConcrete, { 0, 0, 5 }, { 0, 1, 0 });
	t.on_events(std::span<const hk::PresentEvent>(&quiet, 1), clock_at(0), kNear);
	CHECK(t.starts().empty());
	CHECK(t.decals().empty());

	off = cfg;
	off.decals = false;
	t.set_config(off);
	const hk::PresentEvent no_decal = impact(3, 506, kConcrete, { 0, 0, 5 }, { 0, 1, 0 });
	t.on_events(std::span<const hk::PresentEvent>(&no_decal, 1), clock_at(0), kNear);
	CHECK(t.starts().size() == 1);
	CHECK(t.decals().empty());
	CHECK(t.sounds().size() == 1);
	CHECK(t.stats().double_starts == 0);
}

TEST_CASE(
		"impacts: MaxInstanceCount limits each shooter's lit instances, so four shooters keep four lights; a shooter's "
		"next hit ends its last one's light while its particles live out their life, and none is stuck") {
	std::unique_ptr<Syn> s = make_syn();
	DocBuilder light = simple_doc(77, 8, 240, 1, 0.2f);
	fxt::set(light.tmpl(), "ActAsPointLight", flag(true));
	fxt::set(light.tmpl(), "PointLightRadius", f32(3));
	fxt::set(light.tmpl(), "PointLightColor", fxt::v3(20, 6, 2));
	fxt::set(light.tmpl(), "PointLightMinClamp", f32(1));
	REQUIRE(s->db.set("fx/syn/light_doc", light.p));
	EffectBuilder metal(s->seeds.at(kImpactMetal), 1);
	fxt::set(metal.entity(), "CullDistance", f32(50));
	metal.emitter(77);
	REQUIRE(s->db.set(kImpactMetal, metal.done()));

	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	cfg.match_seed = kMatch;
	FxTriggers t(world, *s->library, s->fire, cfg);
	const auto lit_outputs = [&world] {
		std::set<uint32_t> effects;
		for (const EmitterOutput &o : world.outputs()) {
			if (o.light_count > 0) {
				effects.insert(o.effect.slot);
			}
		}
		return effects.size();
	};
	const auto drawn_effects = [&world] {
		std::set<uint32_t> effects;
		for (const EmitterOutput &o : world.outputs()) {
			if (o.particle_count > 0) {
				effects.insert(o.effect.slot);
			}
		}
		return effects.size();
	};
	constexpr uint8_t kShooters = 4;
	for (uint8_t k = 0; k < kShooters; ++k) {
		const hk::PresentEvent e = impact(uint8_t(2 + k), 700, kMetal, { float(k), 1, 8 }, { 0, 0, -1 });
		t.on_events(std::span<const hk::PresentEvent>(&e, 1), clock_at(0), kNear);
		REQUIRE(starts_of(t, kImpactMetal).size() == 1);
		CHECK(starts_of(t, kImpactMetal)[0]->started);
	}
	fx_step_frame(world, 1.0f / 60.0f);
	CHECK(world.stats().stolen_instances == 0);
	CHECK(world.stats().live_effects == kShooters);
	CHECK(lit_outputs() == kShooters);

	const hk::PresentEvent again = impact(2, 701, kMetal, { 0, 1, 9 }, { 0, 0, -1 });
	t.on_events(std::span<const hk::PresentEvent>(&again, 1), clock_at(0), kNear);
	fx_step_frame(world, 1.0f / 60.0f);
	CHECK(world.stats().stolen_instances == 1);
	CHECK(world.stats().lit_instances_killed == 0);
	CHECK(world.stats().reset_lit_instances == 1);
	CHECK(world.stats().live_effects == kShooters + 1);
	CHECK(drawn_effects() == kShooters + 1);
	CHECK(lit_outputs() == kShooters);
	MESSAGE("metal impacts from "
			<< int(kShooters) << " shooters and one second hit: " << world.stats().live_effects << " live, "
			<< lit_outputs() << " lit, " << world.stats().stolen_instances
			<< " reset by the same shooter's next hit, its particles living out their life without its light");

	for (int i = 0; i < 240; ++i) {
		fx_step_frame(world, 1.0f / 60.0f);
	}
	CHECK(world.stats().live_effects == 0);
	CHECK(world.lights().empty());
}

TEST_CASE("soldier cells: own contact, Hit confirmation, remote Hit, own victim, zones, seeds") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	cfg.match_seed = kMatch;
	FxTriggers t(world, *s->library, s->fire, cfg);
	auto contact = [](uint8_t p_shooter, uint32_t p_id, uint8_t p_victim, sw::HitZone p_zone) {
		hk::PresentEvent e = ev(hk::PresentKind::SoldierContact, p_shooter, p_id, 0, { 0, 1.4f, 10 }, { 0, 0, -1 });
		e.timeline = hk::PresentTimeline::Predicted;
		e.aux = p_victim;
		e.value = float(uint8_t(p_zone));
		e.seed = 0;
		return e;
	};
	auto hit = [](uint8_t p_shooter, uint32_t p_id, uint8_t p_victim, sw::HitZone p_zone, uint8_t p_flags) {
		hk::PresentEvent e = ev(hk::PresentKind::Hit, p_shooter, p_id, 0xFFFF, { 0, 1.4f, 10 }, { 0, 0, -1 });
		e.timeline = (p_flags & (hk::present_flags::kOwnShooter | hk::present_flags::kOwnVictim)) != 0 ? hk::PresentTimeline::Immediate : hk::PresentTimeline::Render;
		e.aux = p_victim;
		e.material = uint32_t(p_zone);
		e.flags = p_flags;
		e.value = 25;
		e.seed = 0;
		return e;
	};
	const hk::PresentEvent own = contact(1, 7, 5, sw::HitZone::Head);
	t.on_events(std::span<const hk::PresentEvent>(&own, 1), clock_at(0), kNear);
	{
		const auto st = starts_of(t, kSoldier);
		REQUIRE(st.size() == 1);
		CHECK(st[0]->seed == trigger_seed(soldier_seed(kMatch, 1, 7, 0), TriggerPurpose::ImpactEffect, 0));
		CHECK(near3(st[0]->transform.up, { 0, 0, -1 }));
		CHECK(t.decals().empty());
	}
	const hk::PresentEvent confirm = hit(1, 7, 5, sw::HitZone::Head, hk::present_flags::kOwnShooter);
	t.on_events(std::span<const hk::PresentEvent>(&confirm, 1), clock_at(0), kNear);
	CHECK(t.starts().empty());
	CHECK(t.stats().hits_confirmed == 1);

	const hk::PresentEvent remote_contact = contact(3, 8, 6, sw::HitZone::Chest);
	t.on_events(std::span<const hk::PresentEvent>(&remote_contact, 1), clock_at(0), kNear);
	CHECK(t.starts().empty());
	const hk::PresentEvent remote_hit = hit(3, 8, 6, sw::HitZone::Chest, 0);
	t.on_events(std::span<const hk::PresentEvent>(&remote_hit, 1), clock_at(0), kNear);
	{
		const auto st = starts_of(t, kSoldier);
		REQUIRE(st.size() == 1);
		CHECK(st[0]->seed == trigger_seed(soldier_seed(kMatch, 3, 8, 0), TriggerPurpose::ImpactEffect, 0));
		CHECK(dot3(st[0]->transform.up, { 0, 0, -1 }) >= std::cos(90.01f * 3.14159265f / 180.0f));
	}

	const hk::PresentEvent me = hit(4, 9, 1, sw::HitZone::Body, hk::present_flags::kOwnVictim);
	t.on_events(std::span<const hk::PresentEvent>(&me, 1), clock_at(0), kNear);
	CHECK(t.starts().empty());

	const hk::PresentEvent legs = contact(1, 10, 5, sw::HitZone::Legs);
	t.on_events(std::span<const hk::PresentEvent>(&legs, 1), clock_at(0), kNear);
	CHECK(starts_of(t, kSoldier).size() == 1);
	CHECK(t.stats().soldier_hits == 3);
	CHECK(t.stats().double_starts == 0);

	t.on_events(std::span<const hk::PresentEvent>(&legs, 1), clock_at(0), kNear);
	CHECK(t.stats().double_starts == 1);
}

TEST_CASE("detonations: the def's effect, the default, duds, the scorch decal") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.match_seed = kMatch;
	FxTriggers t(world, *s->library, s->fire, cfg);
	hk::PresentEvent d = ev(hk::PresentKind::Detonation, 2, 4, 1, { 5, 0.1f, 5 }, { 0, 1, 0 });
	t.on_events(std::span<const hk::PresentEvent>(&d, 1), clock_at(0), kNear);
	{
		const auto st = starts_of(t, kFrag);
		REQUIRE(st.size() == 1);
		CHECK(st[0]->seed == detonation_seed(kMatch, 2, 4));
		CHECK(near3(st[0]->transform.up, { 0, 1, 0 }));
		REQUIRE(t.decals().size() == 1);
		CHECK(t.decals()[0].decal == kScorchDecal);
	}
	hk::PresentEvent dud = d;
	dud.id = 5;
	dud.flags = hk::present_flags::kDud;
	t.on_events(std::span<const hk::PresentEvent>(&dud, 1), clock_at(0), kNear);
	CHECK(t.starts().empty());
	CHECK(t.decals().empty());
	CHECK(t.stats().duds == 1);
	hk::PresentEvent other = d;
	other.id = 6;
	other.def = 2;
	t.on_events(std::span<const hk::PresentEvent>(&other, 1), clock_at(0), kNear);
	CHECK(starts_of(t, kFrag).size() == 1);
	CHECK(t.stats().detonations == 2);
}

TEST_CASE("detonations: a detonation presented 0.2 s after its time starts its effect from the beginning, so a burst "
		  "emitter shorter than the delay (fx_40mm_smoke's 0.1 s) still spawns; its decal keeps the age") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.match_seed = kMatch;
	FxTriggers t(world, *s->library, s->fire, cfg);
	const int64_t u = sw::kTimeUnitsPerSecond;
	hk::PresentEvent d = ev(hk::PresentKind::Detonation, 2, 9, 1, { 5, 0.1f, 5 }, { 0, 1, 0 }, u);
	t.on_events(std::span<const hk::PresentEvent>(&d, 1), clock_at(u + u / 5), kNear);
	const auto st = starts_of(t, kFrag);
	REQUIRE(st.size() == 1);
	CHECK(st[0]->start_age == 0.0f);
	REQUIRE(t.decals().size() == 1);
	CHECK(t.decals()[0].start_age == doctest::Approx(0.2f));
}

TEST_CASE("timelines: pending until the clock passes, start ages, invalid clocks, Immediate, the pending bound") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	FxTriggers t(world, *s->library, s->fire, cfg);
	const int64_t u = sw::kTimeUnitsPerSecond;

	hk::PresentEvent ahead = ev(hk::PresentKind::OwnShot, 1, 0, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 5 * u);
	t.on_events(std::span<const hk::PresentEvent>(&ahead, 1), clock_at(5 * u - sw::kTimeUnitsPerTick), kNear);
	CHECK(t.pending() == 1);
	CHECK(t.starts().empty());
	t.on_events({}, clock_at(5 * u + u / 2), kNear);
	CHECK(t.pending() == 0);
	REQUIRE(starts_of(t, kMuzz3p).size() == 1);
	CHECK(starts_of(t, kMuzz3p)[0]->start_age == doctest::Approx(0.5f));

	hk::PresentClock invalid = clock_at(0);
	invalid.render_valid = false;
	hk::PresentEvent remote = ev(hk::PresentKind::RemoteShot, 4, 1, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 0);
	t.on_events(std::span<const hk::PresentEvent>(&remote, 1), invalid, kNear);
	CHECK(t.pending() == 1);
	hk::PresentEvent now = impact(4, 77, kConcrete, { 0, 0, 5 }, { 0, 1, 0 });
	now.timeline = hk::PresentTimeline::Immediate;
	now.time = 99 * u;
	t.on_events(std::span<const hk::PresentEvent>(&now, 1), invalid, kNear);
	REQUIRE(t.starts().size() == 1);
	CHECK(t.starts()[0].start_age == 0.0f);
	t.on_events({}, clock_at(u), kNear);
	CHECK(t.pending() == 0);
	REQUIRE(starts_of(t, kMuzz3p).size() == 1);
	CHECK(starts_of(t, kMuzz3p)[0]->slot == 4);
	CHECK(starts_of(t, kMuzz3p)[0]->start_age == doctest::Approx(1.0f));

	std::vector<hk::PresentEvent> many;
	for (uint32_t i = 0; i < kMaxPendingStarts + 76; ++i) {
		many.push_back(ev(hk::PresentKind::OwnShot, 1, 1000 + i, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 100 * u));
	}
	t.on_events(many, clock_at(2 * u), kNear);
	CHECK(t.pending() == kMaxPendingStarts);
	CHECK(t.stats().pending_dropped == 76);
	CHECK(t.stats().pending_now == kMaxPendingStarts);
	t.on_events({}, clock_at(101 * u), kNear);
	CHECK(t.pending() == 0);
	CHECK(starts_of(t, kMuzz3p).size() == kMaxPendingStarts);

	hk::PresentEvent old = ev(hk::PresentKind::OwnShot, 1, 5000, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 0);
	t.on_events(std::span<const hk::PresentEvent>(&old, 1), clock_at(int64_t(1.0e7) * u), kNear);
	REQUIRE(starts_of(t, kMuzz3p).size() == 1);
	CHECK(starts_of(t, kMuzz3p)[0]->start_age == kMaxStartAge);
}

hk::PresentClock joined_at(int64_t p_now, int64_t p_first_snapshot) {
	hk::PresentClock c = clock_at(p_now);
	c.join = present::PresentJoin::Joined;
	c.first_snapshot = p_first_snapshot;
	return c;
}

TEST_CASE("late join: events timed before the first snapshot start nothing and count as stale_dropped, not at a "
		  "clamped age") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	cfg.match_seed = kMatch;
	FxTriggers t(world, *s->library, s->fire, cfg);
	const int64_t u = sw::kTimeUnitsPerSecond;

	hk::PresentClock waiting = clock_at(0);
	waiting.render_valid = false;
	waiting.join = present::PresentJoin::Waiting;
	std::vector<hk::PresentEvent> lobby{ ev(hk::PresentKind::RemoteShot, 5, 1, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 10 * u),
		impact(5, 1, kConcrete, { 0, 0, 5 }, { 0, 1, 0 }) };
	lobby[1].time = 10 * u;
	hk::PresentEvent own_hit = impact(5, 2, kConcrete, { 0, 0, 6 }, { 0, 1, 0 });
	own_hit.timeline = hk::PresentTimeline::Immediate;
	lobby.push_back(own_hit);
	t.on_events(lobby, waiting, kNear);
	CHECK(t.stats().stale_dropped == 2);
	CHECK(t.pending() == 0);
	CHECK(starts_of(t, kMuzz3p).empty());
	CHECK_FALSE(t.starts().empty());

	const hk::PresentClock joined = joined_at(120 * u, 100 * u);
	std::vector<hk::PresentEvent> burst;
	for (uint32_t i = 0; i < 10; ++i) {
		const int64_t at = (i < 6 ? 40 * u : 110 * u) + int64_t(i) * sw::kTimeUnitsPerTick;
		burst.push_back(ev(hk::PresentKind::RemoteShot, 5, 10 + i, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, at));
		hk::PresentEvent hit = impact(5, 10 + i, kConcrete, { 0, 0, 5 }, { 0, 1, 0 });
		hit.time = at;
		burst.push_back(hit);
	}
	t.on_events(burst, joined, kNear);
	CHECK(t.stats().stale_dropped == 2 + 12);
	const auto muzzles = starts_of(t, kMuzz3p);
	REQUIRE(muzzles.size() == 4);
	for (const TriggerStart *m : muzzles) {
		CHECK(m->id >= 16);
		CHECK(m->start_age < 10.0f);
	}

	hk::PresentClock untracked = clock_at(0);
	untracked.render_valid = false;
	hk::PresentEvent held = ev(hk::PresentKind::RemoteShot, 6, 1, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }, 50 * u);
	t.on_events(std::span<const hk::PresentEvent>(&held, 1), untracked, kNear);
	CHECK(t.pending() == 1);
	t.on_events({}, joined, kNear);
	CHECK(t.pending() == 0);
	CHECK(t.starts().empty());
	CHECK(t.stats().stale_dropped == 2 + 12 + 1);
}

TEST_CASE("two clients: one remote burst with its surface and soldier impacts gives the same trace rows under other "
		  "clocks, cameras and muzzles") {
	std::unique_ptr<Syn> s = make_syn();
	const int64_t u = sw::kTimeUnitsPerSecond;
	std::vector<hk::PresentEvent> burst;
	for (uint32_t i = 0; i < 10; ++i) {
		const int64_t at = 30 * u + int64_t(i) * 6 * sw::kTimeUnitsPerTick;
		hk::PresentEvent shot = ev(hk::PresentKind::RemoteShot, 5, 40 + i, 0, { 2, 1.6f, 8 }, { 0, 0, -1 }, at);
		shot.flags = (i % 3) == 0 ? hk::present_flags::kTracer : uint8_t(0);
		burst.push_back(shot);
		hk::PresentEvent wall = impact(5, 40 + i, i < 5 ? kConcrete : kMetal, { 2, 1.5f, 0 }, { 0, 0, 1 });
		wall.time = at + sw::kTimeUnitsPerTick;
		burst.push_back(wall);
		if (i >= 7) {
			hk::PresentEvent hit =
					ev(hk::PresentKind::Hit, 5, 40 + i, 0, { 2, 1.2f, 4 }, { 0, 0, 1 }, at + sw::kTimeUnitsPerTick);
			hit.aux = 7;
			hit.material = 1;
			burst.push_back(hit);
		}
	}
	struct Client {
		uint8_t own = 0;
		int64_t now = 0;
		FxView view;
		bool crowd_muzzle = false;
	};
	const std::array<Client, 2> clients{ Client{ 1, 30 * u, kNear, true },
		Client{ 2, 31 * u, FxView{ { 40, 1.6f, -60 }, { 1, 0, 0 } }, false } };
	std::array<std::vector<std::string>, 2> rows;
	for (size_t c = 0; c < clients.size(); ++c) {
		FxWorld world;
		FxTriggerConfig cfg;
		cfg.own_slot = clients[c].own;
		cfg.match_seed = kMatch;
		FxTriggers t(world, *s->library, s->fire, cfg);
		if (clients[c].crowd_muzzle) {
			MuzzleSample m;
			m.slot = 5;
			m.valid = true;
			m.transform = effect_frame({ 2.2f, 1.4f, 7.5f }, { 0, 0, -1 }, { 0, 1, 0 });
			t.on_muzzles(std::span<const MuzzleSample>(&m, 1));
		}
		for (size_t i = 0; i < burst.size(); i += 3) {
			const std::span<const hk::PresentEvent> part(burst.data() + i, std::min<size_t>(3, burst.size() - i));
			t.on_events(part, joined_at(clients[c].now + int64_t(i) * sw::kTimeUnitsPerTick, 20 * u), clients[c].view);
			for (const TriggerStart &st : t.starts()) {
				rows[c].push_back(trigger_trace_row(st));
			}
		}
		t.on_events({}, joined_at(40 * u, 20 * u), clients[c].view);
		for (const TriggerStart &st : t.starts()) {
			rows[c].push_back(trigger_trace_row(st));
		}
		CHECK(t.stats().stale_dropped == 0);
		CHECK(t.stats().remote_shots == 10);
		CHECK(t.stats().soldier_hits == 3);
	}
	std::sort(rows[0].begin(), rows[0].end());
	std::sort(rows[1].begin(), rows[1].end());
	CHECK(rows[0].size() >= 10 + 4 + 10 + 3);
	CHECK(rows[0] == rows[1]);
	std::set<std::string> purposes;
	for (const std::string &r : rows[0]) {
		purposes.insert(r.substr(0, r.find(',', r.find(',') + 1)));
	}
	CHECK(purposes.count("RemoteShot,Muzzle") == 1);
	CHECK(purposes.count("RemoteShot,Tracer") == 1);
	CHECK(purposes.count("Impact,ImpactEffect") == 1);
	CHECK(purposes.count("Hit,ImpactEffect") == 1);
	REQUIRE_FALSE(rows[0].empty());
	MESSAGE("trace: " << kTriggerTraceHeader << " / " << rows[0].front());
}

TEST_CASE("duplicates: a replayed stream starts nothing twice (E8 (7) double starts counted)") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	cfg.match_seed = kMatch;
	FxTriggers t(world, *s->library, s->fire, cfg);
	std::vector<hk::PresentEvent> stream;
	for (uint32_t i = 0; i < 20; ++i) {
		hk::PresentEvent shot = ev(hk::PresentKind::OwnShot, 1, i, 0, { 0, 1.6f, 0 }, { 0, 0, 1 });
		shot.flags = (i % 2) == 0 ? hk::present_flags::kTracer : uint8_t(0);
		stream.push_back(shot);
		stream.push_back(impact(1, i, kConcrete, { 0, 1, 10 }, { 0, 0, -1 }));
	}
	t.on_events(stream, clock_at(0), kNear);
	const FxTriggerStats first = t.stats();
	CHECK(first.muzzle_starts == 20);
	CHECK(first.shells == 20);
	CHECK(first.tracer_shots == 10);
	CHECK(first.impacts == 20);
	CHECK(first.sounds == 20);
	CHECK(first.double_starts == 0);
	t.on_events(stream, clock_at(0), kNear);
	CHECK(t.starts().empty());
	CHECK(t.decals().empty());
	CHECK(t.sounds().empty());
	CHECK(t.stats().double_starts == 40);
	CHECK(t.stats().muzzle_starts == 20);

	const hk::PresentEvent second = impact(1, 0, kConcrete, { 0, 1, 12 }, { 0, 0, -1 }, 1);
	t.on_events(std::span<const hk::PresentEvent>(&second, 1), clock_at(0), kNear);
	CHECK(t.starts().size() == 1);
}

TEST_CASE("hostile events and inputs: non-finite, unknown kinds and defs, no table, no library impacts") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	FxTriggers t(world, *s->library, s->fire, {});
	std::vector<hk::PresentEvent> bad;
	hk::PresentEvent nan = ev(hk::PresentKind::OwnShot, 1, 0, 0, { std::nanf(""), 0, 0 }, { 0, 0, 1 });
	bad.push_back(nan);
	hk::PresentEvent inf = impact(1, 0, kConcrete, { 0, 0, 0 }, { 0, std::numeric_limits<float>::infinity(), 0 });
	bad.push_back(inf);
	hk::PresentEvent huge = impact(1, 1, kConcrete, { 3.0e38f, 0, 0 }, { 0, 1, 0 });
	bad.push_back(huge);
	hk::PresentEvent kind = ev(hk::PresentKind::OwnShot, 1, 2, 0, { 0, 0, 0 }, { 0, 0, 1 });
	kind.kind = hk::PresentKind(200);
	bad.push_back(kind);
	hk::PresentEvent timeline = ev(hk::PresentKind::OwnShot, 1, 3, 0, { 0, 0, 0 }, { 0, 0, 1 });
	timeline.timeline = hk::PresentTimeline(9);
	bad.push_back(timeline);
	t.on_events(bad, clock_at(0), kNear);
	CHECK(t.stats().rejected == 5);
	CHECK(t.starts().empty());

	std::vector<hk::PresentEvent> odd;
	odd.push_back(ev(hk::PresentKind::OwnShot, 255, 4, 0xFFFE, { 0, 0, 0 }, { 0, 0, 0 }));
	odd.push_back(ev(hk::PresentKind::RemoteShot, 255, 5, 0, { 0, 0, 0 }, { 0, 0, 0 }));
	odd.push_back(impact(255, 6, 255, { 0, 0, 0 }, { 0, 0, 0 }, 0xFFFFFFFFu, 255));
	hk::PresentEvent det = ev(hk::PresentKind::Detonation, 255, 7, 0xFFFE, { 0, 0, 0 }, { 0, 0, 0 });
	odd.push_back(det);
	hk::PresentEvent zone = ev(hk::PresentKind::Hit, 9, 8, 0xFFFF, { 0, 0, 0 }, { 0, 0, 0 });
	zone.material = 0xFFFFFFFFu;
	odd.push_back(zone);
	hk::PresentEvent value = ev(hk::PresentKind::SoldierContact, 0xFF, 9, 0, { 0, 0, 0 }, { 0, 0, 0 });
	value.value = std::nanf("");
	odd.push_back(value);
	t.on_events(odd, clock_at(0), kNear);
	CHECK(t.stats().unknown_defs == 2);
	CHECK(t.stats().impacts_empty >= 1);
	for (const TriggerStart &st : t.starts()) {
		check_frame(st.transform);
	}

	MuzzleSample m;
	m.valid = true;
	m.first_person = true;
	m.slot = 1;
	m.transform.trans = { std::nanf(""), 0, 0 };
	m.velocity = { std::nanf(""), 0, 0 };
	t.on_muzzles(std::span<const MuzzleSample>(&m, 1));
	const FxView nan_view{ { std::nanf(""), 0, 0 }, { 0, 0, 1 } };
	hk::PresentEvent shot = ev(hk::PresentKind::OwnShot, 1, 50, 0, { 0, 1.6f, 0 }, { 0, 0, 1 });
	t.on_events(std::span<const hk::PresentEvent>(&shot, 1), clock_at(0), nan_view);
	CHECK(t.stats().muzzle_fallbacks == 2);

	EffectLibrary::Sources none;
	EffectLibrary empty(none);
	FxTriggers bare(world, empty, nullptr, {});
	std::vector<hk::PresentEvent> all = odd;
	all.push_back(ev(hk::PresentKind::OwnShot, 1, 60, 0, { 0, 1.6f, 0 }, { 0, 0, 1 }));
	all.push_back(impact(1, 60, kConcrete, { 0, 0, 5 }, { 0, 1, 0 }));
	bare.on_muzzles({});
	bare.on_events(all, clock_at(0), kNear);
	CHECK(bare.starts().empty());
	CHECK(bare.stats().impacts_empty >= 1);

	auto broken = std::make_shared<FireEffectTable>(*small_fire_table());
	broken->defs[0].first_person[0].blueprint = "fx/syn/missing";
	broken->defs[0].third_person[0].blueprint = "fx/syn/missing";
	FxTriggers b(world, *s->library, broken, {});
	hk::PresentEvent own = ev(hk::PresentKind::OwnShot, 1, 61, 0, { 0, 1.6f, 0 }, { 0, 0, 1 });
	b.on_events(std::span<const hk::PresentEvent>(&own, 1), clock_at(0), kNear);
	CHECK(b.stats().compile_failures == 1);
	CHECK(b.stats().shells == 1);

	fxt::MemResolver nothing;
	std::vector<core::gameplay::WeaponDef> defs(3);
	defs[1].firing_data = "weapons/none/none#00000000-0000-0000-0000-000000000000";
	defs[2].firing_data = "garbage";
	core::Result<FireEffectTable> loaded = load_fire_effects(nothing, defs);
	REQUIRE(loaded.ok());
	CHECK(loaded->defs.size() == 3);
	CHECK(loaded->notes.size() == 3);
	CHECK(loaded->blueprints().empty());
}

TEST_CASE("effect sounds: a sound component's FxEvent becomes an EffectSoundCue") {
	std::unique_ptr<Syn> s = make_syn();
	FxWorld world;
	core::Result<std::shared_ptr<const EffectDef>> def = s->library->get(kSounding);
	REQUIRE(def.ok());
	EffectStart st;
	st.transform.trans = { 1, 2, 3 };
	core::Result<EffectHandle> h = world.start(*def, st);
	REQUIRE(h.ok());
	fx_step_frame(world, 1.0f / 60.0f);
	std::vector<EffectSoundCue> cues;
	effect_sound_cues(world.events(), cues);
	REQUIRE(cues.size() == 1);
	CHECK(cues[0].patch == kSoundPatch);
	CHECK(cues[0].start);
	CHECK(cues[0].effect == ((uint64_t(h->slot) << 32) | h->generation));
	CHECK(near3(cues[0].position, { 1, 2, 3 }));
	world.stop(*h, StopMode::Kill);
	fx_step_frame(world, 1.0f / 60.0f);
	cues.clear();
	effect_sound_cues(world.events(), cues);
	CHECK(std::all_of(cues.begin(), cues.end(), [](const EffectSoundCue &c) { return !c.start; }));
}

TEST_CASE("late join: two clients' event streams through two trigger instances start the same variants (E15)") {

	const std::shared_ptr<const sw::WeaponTable> table = tw::synthetic_table();
	const uint16_t rifle = tw::id_of(*table, "weapons/m16a4/u_m16a4");
	auto fire = std::make_shared<FireEffectTable>();
	fire->defs.assign(table->defs.size(), rifle_effects());
	const std::shared_ptr<const core::gameplay::CapsulePoseTable> capsules = tw::unit_capsule_table();
	const std::unique_ptr<sim::CollisionWorld> wall = tw::wall_world({ 25.0f });

	struct Client {
		std::unique_ptr<hk::ClientProjectiles> projectiles;
		std::unique_ptr<hk::PresentationEvents> ring = std::make_unique<hk::PresentationEvents>();
		std::unique_ptr<Syn> syn;
		std::unique_ptr<FxWorld> world = std::make_unique<FxWorld>();
		std::unique_ptr<FxTriggers> triggers;
		std::map<std::tuple<int, uint8_t, uint32_t, uint8_t, int, uint32_t>, std::pair<std::string, uint64_t>> log;
		std::map<std::tuple<int, uint8_t, uint32_t, uint8_t, int, uint32_t>, Vec3> where;
		uint32_t first_shot = 0;
		double step = 1.0;
	};
	Client clients[2];
	for (int k = 0; k < 2; ++k) {
		Client &cl = clients[k];
		hk::ClientProjectilesConfig pc;
		pc.own_slot = uint8_t(1 + k);
		core::Result<std::unique_ptr<hk::ClientProjectiles>> made = hk::ClientProjectiles::create(table, capsules, kMatch, pc);
		REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
		cl.projectiles = std::move(*made);
		cl.syn = make_syn(fire);
		FxTriggerConfig cfg;
		cfg.own_slot = pc.own_slot;
		cfg.match_seed = kMatch;
		cl.triggers = std::make_unique<FxTriggers>(*cl.world, *cl.syn->library, cl.syn->fire, cfg);
	}
	clients[1].first_shot = 15;
	clients[1].step = 0.37;
	constexpr uint32_t kShots = 40;
	constexpr sim::Tick kFirst = 300;
	auto shot_of = [&](uint32_t p_i) {
		net::RemoteShot r;
		r.slot = 7;
		r.shot_index = p_i;
		r.def = rifle;
		r.time = sw::tick_start(kFirst + 6 * p_i);
		r.origin = { 0.0f, 1.6f, 0.0f };
		const float yaw = 0.02f * float(int(p_i % 9) - 4);
		r.direction = { std::sin(yaw), 0.0f, std::cos(yaw) };
		r.tracer = (p_i % 2) == 0;
		r.aim = r.direction;
		return r;
	};
	for (Client &cl : clients) {
		std::vector<hk::PresentEvent> pending_shots;
		for (uint32_t i = cl.first_shot; i < kShots; ++i) {
			const net::RemoteShot r = shot_of(i);
			cl.projectiles->queue_remote(r);
			hk::PresentEvent e;
			e.kind = hk::PresentKind::RemoteShot;
			e.timeline = hk::PresentTimeline::Render;
			e.slot = r.slot;
			e.id = r.shot_index;
			e.def = r.def;
			e.pos[0] = r.origin[0], e.pos[1] = r.origin[1], e.pos[2] = r.origin[2];
			e.dir[0] = r.direction[0], e.dir[1] = r.direction[1], e.dir[2] = r.direction[2];
			e.flags = r.tracer ? hk::present_flags::kTracer : uint8_t(0);
			e.seed = hk::effect_seed(kMatch, r.slot, r.shot_index);
			e.value = r.power;
			e.extra = r.pellets;
			e.time = r.time;
			pending_shots.push_back(e);
		}
		const std::vector<net::OtherPose> others;
		std::vector<hk::PresentEvent> drained(4096);
		const double start = double(kFirst) - 2.0 + (cl.first_shot > 0 ? 6.0 * cl.first_shot : 0.0);
		for (double rt = start; rt <= double(kFirst + 6 * kShots + 60); rt += cl.step) {
			cl.projectiles->step_remote(rt, *wall, others, *cl.ring);
			std::vector<hk::PresentEvent> frame(pending_shots.begin(), pending_shots.end());
			pending_shots.clear();
			const size_t n = cl.ring->drain(drained);
			frame.insert(frame.end(), drained.begin(), drained.begin() + std::ptrdiff_t(n));
			hk::PresentClock clock;
			clock.render_valid = clock.predicted_valid = true;
			clock.render = clock.predicted = sw::SimTime(rt * double(sw::kTimeUnitsPerTick));
			cl.triggers->on_muzzles({});
			cl.triggers->on_events(frame, clock, kNear);
			for (const TriggerStart &s : cl.triggers->starts()) {
				const auto key = std::make_tuple(int(s.kind), s.slot, s.id, s.pellet, int(s.purpose), s.index);
				CHECK(cl.log.emplace(key, std::make_pair(s.def->name, s.seed)).second);
				cl.where[key] = s.transform.trans;
			}
			fx_step_frame(*cl.world, 1.0f / 60.0f);
		}
	}
	size_t common = 0, muzzles = 0, impacts = 0, tracers = 0;
	std::set<std::string> impact_variants;
	for (const auto &[key, value] : clients[1].log) {
		const auto it = clients[0].log.find(key);
		REQUIRE_MESSAGE(it != clients[0].log.end(), "late client started a variant the first one did not");
		CHECK(it->second == value);
		const TriggerPurpose p = TriggerPurpose(std::get<4>(key));
		if (p != TriggerPurpose::Tracer) {
			CHECK(near3(clients[0].where[key], clients[1].where[key], 1e-3f));
		}
		++common;
		muzzles += p == TriggerPurpose::Muzzle ? 1 : 0;
		tracers += p == TriggerPurpose::Tracer ? 1 : 0;
		if (p == TriggerPurpose::ImpactEffect) {
			++impacts;
			impact_variants.insert(value.first);
		}
	}
	const uint32_t late = kShots - clients[1].first_shot;
	CHECK(muzzles == late);
	CHECK(impacts == late);
	uint32_t flagged = 0;
	for (uint32_t i = clients[1].first_shot; i < kShots; ++i) {
		flagged += (i % 2) == 0 ? 1 : 0;
	}
	CHECK(tracers == flagged);
	CHECK(impact_variants.size() == 2);
	CHECK(clients[0].triggers->stats().double_starts == 0);
	CHECK(clients[1].triggers->stats().double_starts == 0);
	CHECK(clients[0].triggers->stats().remote_shots == kShots);
	CHECK(clients[1].triggers->stats().remote_shots == late);
	MESSAGE("late join: " << common << " starts of " << late << " shots compared, " << impacts << " impacts, " << impact_variants.size() << " impact variants");
}

}

namespace {

std::optional<core::InstallSnapshot> g_before;

struct Retail {
	core::InstallReader reader;
	std::shared_ptr<core::Install> install;
};

bool open_retail(Retail &r_r) {
	if (!r_r.reader.locate({})) {
		bf3::test::skip_install_case(r_r.reader.describe().c_str());
		return false;
	}
	if (!g_before) {
		g_before = r_r.reader.snapshot();
	}
	core::Result<std::shared_ptr<core::Install>> install = core::Install::open(r_r.reader);
	REQUIRE_MESSAGE(install.ok(), (install.ok() ? std::string() : install.error().message));
	r_r.install = *install;
	return true;
}

std::string leaf(std::string_view p_name) {
	const size_t s = p_name.rfind('/');
	return std::string(s == std::string_view::npos ? p_name : p_name.substr(s + 1));
}

using bf3::core::seconds_since;

struct LevelFx {
	std::unique_ptr<core::gameplay::WeaponSources> sources;
	std::optional<ImpactTable> impacts;
	std::unique_ptr<EffectLibrary> library;
};

std::unique_ptr<LevelFx> level_fx(const std::shared_ptr<core::Install> &p_install, std::string_view p_level, bool p_load_all) {
	const std::optional<core::Level> info = p_install->level(p_level);
	REQUIRE(info.has_value());
	auto out = std::make_unique<LevelFx>();
	core::Result<core::gameplay::WeaponSources> src = core::gameplay::open_weapon_sources(p_install, info->superbundle);
	REQUIRE_MESSAGE(src.ok(), (src.ok() ? std::string() : src.error().message));
	out->sources = std::make_unique<core::gameplay::WeaponSources>(std::move(*src));
	core::EbxLibrary &lib = *out->sources->level;
	if (p_load_all) {
		lib.load_all();
	}
	const std::optional<std::string> grid = core::gameplay::MaterialGrid::grid_of_level(lib, out->sources->level_partition);
	REQUIRE(grid.has_value());
	core::gameplay::WorkBudget budget{ kDefaultCompileWorkLimit };
	core::Result<ImpactTable> t = ImpactTable::load(lib, *grid, budget);
	REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
	out->impacts.emplace(std::move(*t));
	EffectLibrary::Sources s;
	s.fx.db = &lib;
	s.fx.digest = core::gameplay::library_partition_digest(lib);
	s.impacts = &*out->impacts;
	out->library = std::make_unique<EffectLibrary>(s);
	return out;
}

}

TEST_SUITE("fx-install-cells") {
	TEST_CASE("mesh particles: every emitter of Metro's and Caspian's effects is of a type with a drawer; every "
			  "ParticleMesh emitter is white and opaque in the data (no colour, transparency or alpha processor, Color "
			  "1 1 1), and its mesh loads with every texture its materials name") {
		Retail r;
		if (!open_retail(r)) {
			return;
		}
		for (const char *level : { "MP_Subway", "MP_007" }) {
			CAPTURE(level);
			std::unique_ptr<LevelFx> fx = level_fx(r.install, level, true);
			core::EbxLibrary &lib = *fx->sources->level;
			std::set<std::string> meshes;
			size_t emitters = 0, tinted = 0, compiled = 0, failed = 0, opaque_quads = 0, opaque_batched = 0,
				   opaque_emissive = 0;
			std::array<size_t, kEmittableTypeCount> by_type{};
			for (const core::EbxLibrary::Entry &e : lib.entries()) {
				if (e.partition == nullptr || e.partition->primary().type_name() != "EffectBlueprint") {
					continue;
				}
				core::Result<std::shared_ptr<const EffectDef>> def = fx->library->get(e.name);
				if (!def) {
					++failed;
					continue;
				}
				++compiled;
				for (const EmitterDef &m : (*def)->emitters) {
					++by_type[size_t(m.tmpl.emittable)];
					if (m.tmpl.emittable != EmittableType::ParticleMesh && (m.tmpl.flags & kEmitterOpaque) != 0) {
						++opaque_quads;
						opaque_batched += fx_batch_key(m, false).blend == FxBlend::Opaque ? 1 : 0;
						opaque_emissive += (m.tmpl.flags & kEmitterEmissive) != 0 ? 1 : 0;
					}
					if (m.tmpl.emittable != EmittableType::ParticleMesh) {
						continue;
					}
					++emitters;
					const bool coloured = m.has(ProcessorType::UpdateColor) ||
							m.has(ProcessorType::UpdateTransparency) || m.has(ProcessorType::UpdateAlphaLevelMin) ||
							m.has(ProcessorType::UpdateAlphaLevelMax) || m.has(ProcessorType::UpdateAlphaLevelScale) ||
							m.params.color.x != 1.0f || m.params.color.y != 1.0f || m.params.color.z != 1.0f;
					tinted += coloured ? 1 : 0;
					if (!m.tmpl.mesh.empty()) {
						meshes.insert(m.tmpl.mesh);
					}
				}
			}
			const std::vector<std::string> names(meshes.begin(), meshes.end());
			std::unique_ptr<render::EffectMeshSet> set = render::load_effect_meshes(lib, lib.mount(0), names);
			REQUIRE(set != nullptr);
			size_t surfaces = 0, no_diffuse = 0;
			std::set<std::string> wanted;
			std::map<std::string, size_t> shaders_without;
			for (const render::EffectMesh &m : set->meshes) {
				for (const render::PreparedSurface &s : m.prepared.surfaces) {
					++surfaces;
					REQUIRE(s.material_index < m.materials.slots.size());
					const render::MaterialSlot &slot = m.materials.slots[s.material_index];
					const std::string diffuse = slot.texture("Diffuse");
					if (diffuse.empty()) {
						++no_diffuse;
						std::string params;
						for (const auto &[param, texture] : slot.textures) {
							params += " " + param;
						}
						++shaders_without[slot.shader + ":" + params];
					} else {
						wanted.insert(diffuse);
					}
				}
			}
			size_t loaded = 0;
			for (const std::string &w : wanted) {
				loaded += set->texture(w) != nullptr ? 1 : 0;
			}
			for (const auto &[shader, n] : shaders_without) {
				MESSAGE(std::string(level) << ": " << n << " surfaces without a Diffuse texture: " << shader);
			}
			for (const std::string &n : set->notes) {
				MESSAGE(std::string(level) << ": " << n);
			}
			MESSAGE(std::string(level) << ": " << compiled << " effects, " << emitters << " ParticleMesh emitters, "
									   << tinted << " with a colour or alpha, " << names.size() << " meshes, "
									   << set->meshes.size() << " loaded, " << surfaces << " surfaces, " << no_diffuse
									   << " without a Diffuse texture, " << set->shader_textures
									   << " textures from the shader database, " << loaded << " of " << wanted.size()
									   << " Diffuse textures loaded");
			std::string types;
			size_t without_drawer = 0;
			for (size_t t = 0; t < kEmittableTypeCount; ++t) {
				types += " " + std::string(emittable_type_name(EmittableType(t))) + " " + std::to_string(by_type[t]);
				without_drawer += fx_emittable_drawn(EmittableType(t)) ? 0 : by_type[t];
			}
			MESSAGE(std::string(level) << ": emitters by type:" << types << "; " << without_drawer
									   << " of a type without a drawer, " << failed << " effects that do not compile; "
									   << opaque_quads << " Opaque quad emitters, " << opaque_batched
									   << " drawn in the opaque pass, " << opaque_emissive << " Emissive as well");
			CHECK(opaque_batched + opaque_emissive == opaque_quads);
			CHECK(without_drawer == 0);
			CHECK(failed == 0);
			CHECK(emitters > 0);
			CHECK(tinted == 0);
			CHECK(set->failed == 0);
			CHECK(set->meshes.size() == names.size());
			CHECK(no_diffuse == 0);
			CHECK(loaded == wanted.size());
		}
	}

// SOURCE: notes R22-EN-fxmesh K7 and F10 and their checker 1-8, 11, 15-16: the MP_007 template census, the glass
// shard and crossbow mesh emitters and the named lit-particle templates.
TEST_CASE("R22-EN-fxmesh: MP_007 emitter templates, the glass shard and crossbow mesh emitters, and effect mesh looks") {
	Retail r;
	if (!open_retail(r)) {
		return;
	}
	core::Result<std::unique_ptr<core::EbxLibrary>> mp7 =
			core::EbxLibrary::open(r.install, { "Win32/Levels/MP_007/MP_007" });
	REQUIRE_MESSAGE(mp7.ok(), (mp7.ok() ? std::string() : mp7.error().message));
	(*mp7)->load_all();
	size_t templates = 0, saq = 0, daq = 0, wq = 0, quad = 0, trail = 0, point = 0, mesh = 0;
	size_t emissive = 0, opaque = 0, local_space = 0;
	for (const core::EbxLibrary::Entry &e : (*mp7)->entries()) {
		if (e.partition == nullptr || e.partition->primary().type_name() != "EmitterTemplateData") {
			continue;
		}
		++templates;
		const core::EbxInstance &t = e.partition->primary();
		const std::optional<std::string_view> et = t.get("EmittableType") && t.get("EmittableType")->enum_name()
				? t.get("EmittableType")->enum_name()
				: std::nullopt;
		const std::optional<EmittableType> type = et ? emittable_type_from_name(*et) : std::nullopt;
		if (type) {
			switch (*type) {
				case EmittableType::ScreenAlignedQuad:
					++saq;
					break;
				case EmittableType::DirectionAlignedQuad:
					++daq;
					break;
				case EmittableType::WorldAlignedQuad:
					++wq;
					break;
				case EmittableType::Quad:
					++quad;
					break;
				case EmittableType::Trail:
					++trail;
					break;
				case EmittableType::Point:
					++point;
					break;
				case EmittableType::ParticleMesh:
					++mesh;
					break;
			}
		}
		emissive += t.get("Emissive") && t.get("Emissive")->as_bool().value_or(false) ? 1 : 0;
		opaque += t.get("Opaque") && t.get("Opaque")->as_bool().value_or(false) ? 1 : 0;
		local_space += t.get("LocalSpace") && t.get("LocalSpace")->as_bool().value_or(false) ? 1 : 0;
	}
	MESSAGE("MP_007 templates " << templates << ": SAQ " << saq << ", DAQ " << daq << ", WAQ " << wq << ", Quad " << quad
								<< ", Trail " << trail << ", Point " << point << ", ParticleMesh " << mesh << "; Emissive "
								<< emissive << ", Opaque " << opaque << ", LocalSpace " << local_space);
	CHECK(templates == 1247);
	CHECK(saq == 796);
	CHECK(daq == 254);
	CHECK(mesh == 188);
	CHECK(quad == 9);
	CHECK(emissive == 165);
	CHECK(opaque == 180);
	CHECK(local_space == 115);

	{
		CompileContext ctx;
		ctx.db = mp7->get();
		const core::Result<std::vector<EmitterDef>> fire = compile_emitter(
				"fx/ambient/generic/firesmoke/fire/generic/emitter_l/em_amb_generic_fire_fire_l_01", ctx);
		REQUIRE_MESSAGE(fire.ok(), (fire.ok() ? std::string() : fire.error().message));
		REQUIRE(fire->size() == 1);
		CHECK(((*fire)[0].tmpl.flags & kEmitterEmissive) != 0);
		CHECK((*fire)[0].tmpl.light_multiplier == doctest::Approx(1.0f));
		CHECK((*fire)[0].tmpl.light_wrap_around == doctest::Approx(0.5f));
		CHECK((*fire)[0].tmpl.vertex_pixel_lighting_blend == doctest::Approx(0.0f));
		CHECK((*fire)[0].tmpl.global_local_normal_blend == doctest::Approx(0.0f));
		CHECK((*fire)[0].tmpl.emittable == EmittableType::ScreenAlignedQuad);
		const core::Result<std::vector<EmitterDef>> at = compile_emitter(
				"fx/weapons/muzzleflashes/generic/emitters/em_atlauncher_muzzleflash_01_front_3p", ctx);
		REQUIRE_MESSAGE(at.ok(), (at.ok() ? std::string() : at.error().message));
		REQUIRE(at->size() == 1);
		CHECK(((*at)[0].tmpl.flags & kEmitterEmissive) != 0);
		CHECK((*at)[0].tmpl.global_local_normal_blend == doctest::Approx(1.0f));
		CHECK((*at)[0].tmpl.max_count == 2);
		CHECK((*at)[0].tmpl.emittable == EmittableType::ScreenAlignedQuad);
		const core::Result<EffectDef> glass = compile_effect(
				"fx/destruction/generic/props/glass/fx_propglass_01_m", ctx);
		REQUIRE_MESSAGE(glass.ok(), (glass.ok() ? std::string() : glass.error().message));
		size_t glass_components = 0, glass_mesh = 0;
		std::vector<uint32_t> mesh_counts;
		std::vector<std::string> mesh_names;
		for (const EffectComponentDef &c : glass->components) {
			if (c.kind != ComponentKind::Emitter) {
				continue;
			}
			++glass_components;
			const EmitterDef &em = glass->emitters[c.emitter];
			if (em.tmpl.emittable == EmittableType::ParticleMesh) {
				++glass_mesh;
				mesh_counts.push_back(em.tmpl.max_count);
				mesh_names.push_back(em.tmpl.mesh);
			}
		}
		MESSAGE("fx_propglass_01_m: " << glass_components << " emitter components, " << glass_mesh << " mesh emitters");
		CHECK(glass_components == 10);
		CHECK(glass_mesh == 4);
		CHECK(mesh_counts == std::vector<uint32_t>{ 15, 8, 8, 8 });
		REQUIRE(mesh_names.size() == 4);
		for (size_t k = 0; k < 4; ++k) {
			CHECK(mesh_names[k].find("glassshard_0" + std::to_string(k + 1)) != std::string::npos);
		}
		const core::Result<std::vector<EmitterDef>> base = compile_emitter(
				"fx/destruction/generic/props/glass/emitter_base/em_propglass_base_meshp_01", ctx);
		REQUIRE(base.ok());
		REQUIRE(base->size() == 1);
		CHECK((*base)[0].tmpl.max_count == 50);
		CHECK((*base)[0].tmpl.emittable == EmittableType::ParticleMesh);
		const core::Result<EffectDef> thick = compile_effect(
				"fx/destruction/generic/props/glass/fx_propglass_thick_01_xl", ctx);
		REQUIRE(thick.ok());
		mesh_counts.clear();
		for (const EffectComponentDef &c : thick->components) {
			if (c.kind != ComponentKind::Emitter) {
				continue;
			}
			const EmitterDef &em = thick->emitters[c.emitter];
			if (em.tmpl.emittable == EmittableType::ParticleMesh) {
				mesh_counts.push_back(em.tmpl.max_count);
			}
		}
		CHECK(mesh_counts == std::vector<uint32_t>{ 40, 30, 20, 20 });

		std::vector<std::string> mesh_list;
		collect_mesh_names(*glass, mesh_list);
		std::unique_ptr<render::EffectMeshSet> set = render::load_effect_meshes(**mp7, (*mp7)->mount(0), mesh_list);
		REQUIRE(set != nullptr);
		CHECK(set->failed == 0);
		CHECK(set->shader_textures > 0);
		REQUIRE(mesh_list.size() == 4);
		REQUIRE(set->meshes.size() == 4);
		for (const render::EffectMesh &m : set->meshes) {
			REQUIRE(m.prepared.surfaces.size() == 1);
			REQUIRE(m.looks.size() == 1);
			const render::LookMaterial &l = m.looks[0];
			CHECK(l.blend == render::LookBlend::Blend);
			CHECK(l.shader_in_database);
			CHECK(l.drawn);
			REQUIRE(l.graph != nullptr);
			CHECK_FALSE(l.glass);
			CHECK(l.lighting == render::LookLighting::LightProbe);
			CHECK(l.graph_textures.size() == 2);
			CHECK(l.graph_refusal.empty());
			const std::string &code = l.graph->translated.code;
			for (const char *row : { "bf3_object_probe_r", "bf3_object_probe_g", "bf3_object_probe_b", "bf3_object_probe_o" }) {
				CHECK_MESSAGE(code.find("instance uniform vec4 " + std::string(row)) != std::string::npos, m.name, " ", row);
				CHECK_MESSAGE(code.find(std::string(row) + ".") != std::string::npos, m.name, " ", row);
			}
			CHECK(code.find("fov_override") == std::string::npos);
			CHECK(code.find("bf3_focal") == std::string::npos);
			REQUIRE(m.viewmodel_looks.size() == 1);
			REQUIRE(m.viewmodel_looks[0].graph != nullptr);
			CHECK(m.viewmodel_looks[0].graph.get() != l.graph.get());
			const std::string &vm_code = m.viewmodel_looks[0].graph->translated.code;
			CHECK(vm_code.find("uniform float fov_override = 75.0;") != std::string::npos);
			CHECK(vm_code.find("uniform float z_clip_scale = 1.0;") != std::string::npos);
			CHECK(vm_code.find("float bf3_focal = 1.0 / tan(radians(fov_override) * 0.5);") != std::string::npos);
			CHECK(vm_code.find("POSITION.z = mix(POSITION.w, POSITION.z, z_clip_scale);") != std::string::npos);
			CHECK(vm_code.find("bf3_object_probe_r.") != std::string::npos);
		}
	}
	core::Result<std::unique_ptr<core::EbxLibrary>> mp1 =
			core::EbxLibrary::open(r.install, { "Win32/Levels/MP_001/MP_001" });
	REQUIRE_MESSAGE(mp1.ok(), (mp1.ok() ? std::string() : mp1.error().message));
	(*mp1)->load_all();
	{
		CompileContext ctx;
		ctx.db = mp1->get();
		const core::Result<EffectDef> bolt = compile_effect(
				"fx/dlc/xp4/weapons/tracers/crossbow/fx_dlc_xp4_crossbow_bolt_tracer_basic", ctx);
		REQUIRE_MESSAGE(bolt.ok(), (bolt.ok() ? std::string() : bolt.error().message));
		size_t mesh_components = 0;
		for (const EffectComponentDef &c : bolt->components) {
			if (c.kind == ComponentKind::Emitter && bolt->emitters[c.emitter].tmpl.emittable == EmittableType::ParticleMesh) {
				const EmitterDef &em = bolt->emitters[c.emitter];
				++mesh_components;
				CHECK(em.tmpl.max_count == 3);
				CHECK(em.tmpl.mesh.find("meshp_crossbow_bolt_basic_mesh") != std::string::npos);
				CHECK(em.name.find("em_dlc_xp4_crossbow_bolt_basic_meshp") != std::string::npos);
				std::vector<std::string> names;
				collect_mesh_names(*bolt, names);
				std::unique_ptr<render::EffectMeshSet> set = render::load_effect_meshes(**mp1, (*mp1)->mount(0), names);
				REQUIRE(set != nullptr);
				CHECK(set->failed == 0);
				REQUIRE(set->meshes.size() == 1);
				REQUIRE(set->meshes[0].looks.size() == 1);
				const render::LookMaterial &l = set->meshes[0].looks[0];
				CHECK(l.blend == render::LookBlend::Blend);
				CHECK(l.shader_in_database);
				REQUIRE(l.graph != nullptr);
				CHECK_FALSE(l.glass);
				CHECK(l.lighting == render::LookLighting::LightProbe);
				CHECK(l.graph_textures.size() == 2);
				CHECK(l.graph_refusal.empty());
				const std::string &code = l.graph->translated.code;
				for (const char *row : { "bf3_object_probe_r", "bf3_object_probe_g", "bf3_object_probe_b", "bf3_object_probe_o" }) {
					CHECK_MESSAGE(code.find("instance uniform vec4 " + std::string(row)) != std::string::npos, row);
					CHECK_MESSAGE(code.find(std::string(row) + ".") != std::string::npos, row);
				}
				CHECK(code.find("fov_override") == std::string::npos);
				REQUIRE(set->meshes[0].viewmodel_looks.size() == 1);
				REQUIRE(set->meshes[0].viewmodel_looks[0].graph != nullptr);
				CHECK(set->meshes[0].viewmodel_looks[0].graph.get() != l.graph.get());
				const std::string &vm_code = set->meshes[0].viewmodel_looks[0].graph->translated.code;
				CHECK(vm_code.find("uniform float fov_override = 75.0;") != std::string::npos);
				CHECK(vm_code.find("uniform float z_clip_scale = 1.0;") != std::string::npos);
				CHECK(vm_code.find("POSITION.z = mix(POSITION.w, POSITION.z, z_clip_scale);") != std::string::npos);
				CHECK(vm_code.find("bf3_object_probe_o.") != std::string::npos);
			}
		}
		CHECK(mesh_components == 1);
	}
}

TEST_CASE("cells: Metro's fire effects, preload, the 1p flash fraction, in-game cells, cues; Caspian water; an M67 on "
		  "Caspian gravel picks fx_grenade_frag_01, fx_impact_gravel_m and decal_scorchmark_m_01") {
	Retail r;
	if (!open_retail(r)) {
		return;
	}
	const auto t0 = std::chrono::steady_clock::now();

	core::Result<std::shared_ptr<const hk::GunplayLevel>> gl = hk::load_gunplay_level(r.install, "MP_Subway", "TeamDeathMatch0");
	REQUIRE_MESSAGE(gl.ok(), (gl.ok() ? std::string() : gl.error().message));
	const double s_gunplay = seconds_since(t0);
	const auto t1 = std::chrono::steady_clock::now();
	std::unique_ptr<LevelFx> metro = level_fx(r.install, "MP_Subway", true);
	const double s_fx = seconds_since(t1);
	const auto t2 = std::chrono::steady_clock::now();
	core::Result<FireEffectTable> fire = load_fire_effects(*metro->sources->level, (*gl)->defs);
	REQUIRE(fire.ok());
	const double s_fire = seconds_since(t2);
	for (const std::string &n : fire->notes) {
		MESSAGE("fire effects note: " << n);
	}
	CHECK(fire->defs.size() == (*gl)->defs.size());
	CHECK(fire->variants.empty());

	auto def_of = [&](std::string_view p_variant) -> const WeaponFireEffects * {
		for (size_t i = 0; i < (*gl)->defs.size(); ++i) {
			if ((*gl)->defs[i].variant == p_variant) {
				return &fire->defs[i];
			}
		}
		return nullptr;
	};
	const WeaponFireEffects *m16 = def_of("weapons/m16a4/u_m16a4");
	REQUIRE(m16 != nullptr);
	REQUIRE(m16->first_person.size() == 3);
	CHECK(m16->first_person[0].blueprint == "fx/weapons/muzzleflashes/generic/fx_muzz_generic_rifle_1p");
	CHECK(m16->first_person[0].offset.trans.z == doctest::Approx(0.99f));
	CHECK(m16->first_person[0].offset.trans.y == doctest::Approx(0.028f));
	CHECK(m16->first_person[0].update_transform);
	CHECK(m16->first_person[1].shell);
	CHECK(leaf(m16->first_person[1].blueprint) == "fx_shellejection_m");
	CHECK(m16->first_person[1].offset.trans.z == doctest::Approx(0.44f));
	CHECK(leaf(m16->third_person[0].blueprint) == "fx_muzz_generic_rifle_3p");
	CHECK(leaf(m16->tracer) == "fx_tracer_generic_parent");
	CHECK(m16->trace_frequency == 1);
	CHECK(m16->bullet_material == 1);
	CHECK(m16->firearm);
	CHECK(m16->converge == doctest::Approx(30.0f));
	CHECK(m16->tracer_speed > 500.0f);
	const size_t m16_index = size_t(m16 - fire->defs.data());
	const WeaponFireEffects m16_plain = *m16;
	REQUIRE(add_unlock_fire_effects(*fire, *metro->sources->level, uint16_t(m16_index), "weapons/m16a4/u_m16a4").ok());
	std::set<std::string> m16_variants;
	for (const FireEffectVariant &v : fire->variants) {
		REQUIRE(v.index < fire->defs.size());
		CHECK(v.def == m16_index);
		const WeaponFireEffects &w = fire->defs[v.index];
		m16_variants.insert(v.unlock + ": " + leaf(w.first_person.front().blueprint) + " / " +
				leaf(w.third_person.front().blueprint));
		CHECK(w.tracer == m16_plain.tracer);
	}
	for (const std::string &v : m16_variants) {
		MESSAGE("M16A4 accessory fire effects: " << v);
	}
	CHECK(m16_variants ==
			std::set<std::string>{
					"weapons/m16a4/u_m16a4_flashsuppressor: fx_muzz_generic_silencer_1p / fx_muzz_generic_silencer_3p",
					"weapons/m16a4/u_m16a4_m26_buck: fx_muzz_generic_shotgun_1p / fx_muzz_generic_shotgun_3p",
					"weapons/m16a4/u_m16a4_m26_flechette: fx_muzz_generic_shotgun_1p / fx_muzz_generic_shotgun_3p",
					"weapons/m16a4/u_m16a4_m26_frag: fx_muzz_generic_shotgun_1p / fx_muzz_generic_shotgun_3p",
					"weapons/m16a4/u_m16a4_m26_slug: fx_muzz_generic_shotgun_1p / fx_muzz_generic_shotgun_3p",
					"weapons/m16a4/u_m16a4_m320_he: fx_muzz_grenadelauncher_1p / fx_muzz_grenadelauncher_3p",
					"weapons/m16a4/u_m16a4_m320_lvg: fx_muzz_grenadelauncher_1p / fx_muzz_grenadelauncher_3p",
					"weapons/m16a4/u_m16a4_m320_shg: fx_muzz_grenadelauncher_1p / fx_muzz_grenadelauncher_3p",
					"weapons/m16a4/u_m16a4_m320_smk: fx_muzz_grenadelauncher_1p / fx_muzz_grenadelauncher_3p",
					"weapons/m16a4/u_m16a4_sound_suppressor: fx_muzz_generic_silencer_1p / "
					"fx_muzz_generic_silencer_3p" });
	m16 = &fire->defs[m16_index];
	const WeaponFireEffects *m67 = def_of("weapons/m67/u_m67");
	REQUIRE(m67 != nullptr);
	CHECK_FALSE(m67->firearm);
	CHECK(m67->first_person.empty());
	CHECK(leaf(m67->detonation) == kGrenadeEffectName);
	CHECK(leaf(fire->default_detonation) == kGrenadeEffectName);
	const WeaponFireEffects *knife = def_of("weapons/knife/u_knife");
	REQUIRE(knife != nullptr);
	CHECK_FALSE(knife->firearm);
	CHECK(knife->tracer.empty());
	{
		core::Result<std::shared_ptr<const hk::GunplayLevel>> kits =
				hk::load_gunplay_level(r.install, "MP_Subway", "TeamDeathMatch0", hk::GunplayLoadOptions{ true, true });
		REQUIRE_MESSAGE(kits.ok(), (kits.ok() ? std::string() : kits.error().message));
		std::vector<core::gameplay::WeaponDef> gadget_defs;
		for (const std::string_view w : { "weapons/gadgets/medicbag/medicbag", "weapons/gadgets/ammobag/ammobag",
					 "weapons/gadgets/radiobeacon/radio_beacon" }) {
			for (const sim::weapons::GadgetDef &g : (*kits)->gadgets) {
				if (g.weapon == w && g.def < (*kits)->defs.size()) {
					gadget_defs.push_back((*kits)->defs[g.def]);
				}
			}
		}
		REQUIRE(gadget_defs.size() == 3);
		core::Result<FireEffectTable> gadgets = load_fire_effects(*metro->sources->level, gadget_defs);
		REQUIRE(gadgets.ok());
		CHECK(gadgets->defs[0].deployed.empty());
		CHECK(gadgets->defs[1].deployed.empty());
		CHECK(gadgets->defs[2].deployed ==
				std::vector<std::string>{ "sound/weapons/handheld/radiobeacon/radiobeacon_object_sfx" });
		CHECK_FALSE(gadgets->defs[0].firearm);
		const std::vector<std::string> blueprints = gadgets->blueprints();
		CHECK(metro->library->preload(blueprints, 0) == 0);
		const std::vector<std::string> sounds = impact_sound_names(*metro->impacts, *metro->library, blueprints);
		const std::string beacon_sound = "sound/weapons/handheld/radiobeacon/radiobeacon_object";
		CHECK(std::find(sounds.begin(), sounds.end(), beacon_sound) != sounds.end());
		core::Result<std::shared_ptr<const bf3::audio::ImpactSoundCache>> beacon_cache =
				bf3::audio::ImpactSoundCache::build(*metro->sources->level, std::vector<std::string>{ beacon_sound });
		REQUIRE(beacon_cache.ok());
		CHECK((*beacon_cache)->compiled() == 1);
		CHECK((*beacon_cache)->failed() == 0);
	}
	size_t firearms = 0, with_tracer = 0;
	for (const WeaponFireEffects &w : fire->defs) {
		firearms += w.firearm ? 1 : 0;
		with_tracer += w.tracer.empty() ? 0 : 1;
	}

	const auto t3 = std::chrono::steady_clock::now();
	std::vector<std::string> names = fire->blueprints();
	const std::vector<std::string> impact_names = impact_effect_names(*metro->impacts);
	names.insert(names.end(), impact_names.begin(), impact_names.end());
	std::sort(names.begin(), names.end());
	names.erase(std::unique(names.begin(), names.end()), names.end());
	const size_t failures = metro->library->preload(names, 0);
	const double s_preload = seconds_since(t3);
	CHECK(failures == 0);
	MESSAGE("Metro: " << (*gl)->defs.size() << " defs (" << firearms << " firearms, " << with_tracer << " with a tracer), " << fire->blueprints().size()
					  << " fire blueprints + " << impact_names.size() << " impact effects = " << names.size() << " preloaded, " << failures << " failures");
	CHECK(impact_sound_names(*metro->impacts).size() > 0);
	MESSAGE("Metro: " << impact_sound_names(*metro->impacts).size() << " impact sounds, " << impact_decal_names(*metro->impacts).size() << " decals");
	{
		const std::vector<std::string> cell_sounds = impact_sound_names(*metro->impacts);
		const std::vector<std::string> all_sounds = impact_sound_names(*metro->impacts, *metro->library, names);
		std::set<std::string> component_sounds;
		size_t impact_effects_with_sound = 0, outside_cells = 0;
		for (const std::string &n : names) {
			core::Result<std::shared_ptr<const EffectDef>> def = metro->library->get(n);
			REQUIRE(def.ok());
			bool any = false, outside = false;
			for (const EffectComponentDef &c : (*def)->components) {
				if (c.kind == ComponentKind::Sound && !c.asset.empty()) {
					component_sounds.insert(c.asset);
					any = true;
					outside =
							outside || std::find(cell_sounds.begin(), cell_sounds.end(), c.asset) == cell_sounds.end();
				}
			}
			const bool impact = std::find(impact_names.begin(), impact_names.end(), n) != impact_names.end();
			impact_effects_with_sound += impact && any ? 1 : 0;
			outside_cells += impact && outside ? 1 : 0;
		}
		MESSAGE("Metro: " << impact_effects_with_sound << " of " << impact_names.size()
						  << " impact effects carry a sound component, " << outside_cells
						  << " of them outside the cells' sounds; " << component_sounds.size() << " component sounds, "
						  << all_sounds.size() << " impact sounds with them");
		CHECK(impact_effects_with_sound == 8);
		CHECK(outside_cells == 6);
		for (const std::string &s : component_sounds) {
			MESSAGE("component sound: " << s);
			CAPTURE(s);
			CHECK(std::find(all_sounds.begin(), all_sounds.end(), s) != all_sounds.end());
		}
		for (const std::string &s : cell_sounds) {
			CAPTURE(s);
			CHECK(std::find(all_sounds.begin(), all_sounds.end(), s) != all_sounds.end());
		}
		core::Result<std::shared_ptr<const bf3::audio::ImpactSoundCache>> cache =
				bf3::audio::ImpactSoundCache::build(*metro->sources->level, all_sounds);
		REQUIRE(cache.ok());
		for (const std::string &e : (*cache)->errors()) {
			MESSAGE("impact sound: " << e);
		}
		CHECK((*cache)->failed() == 0);
		CHECK((*cache)->compiled() == all_sounds.size());
	}

	std::shared_ptr<FireEffectTable> table = std::make_shared<FireEffectTable>(*fire);
	uint16_t m16_id = 0;
	for (size_t i = 0; i < (*gl)->defs.size(); ++i) {
		m16_id = (*gl)->defs[i].variant == "weapons/m16a4/u_m16a4" ? uint16_t(i) : m16_id;
	}
	FxWorld world;
	FxTriggerConfig cfg;
	cfg.own_slot = 1;
	cfg.match_seed = 0x1234;
	FxTriggers t(world, *metro->library, table, cfg);
	MuzzleSample own;
	own.slot = 1;
	own.valid = true;
	own.first_person = true;
	own.transform = effect_frame({ 0.1f, 1.5f, 0.7f }, { 0, 0, 1 }, { 0, 1, 0 });
	t.on_muzzles(std::span<const MuzzleSample>(&own, 1));
	core::Result<std::shared_ptr<const EffectDef>> muzzle = metro->library->get(m16->first_person[0].blueprint);
	REQUIRE(muzzle.ok());
	int32_t flash_component = -1;
	for (size_t c = 0; c < (*muzzle)->components.size(); ++c) {
		const EffectComponentDef &cd = (*muzzle)->components[c];
		if (cd.kind == ComponentKind::Emitter && cd.emitter < (*muzzle)->emitters.size() &&
				(*muzzle)->emitters[cd.emitter].name.find("_1p_flash") != std::string::npos) {
			flash_component = int32_t(c);
		}
	}
	REQUIRE(flash_component >= 0);
	uint32_t flash = 0, shots = 0, tracer_flags = 0;
	for (uint32_t i = 0; i < 1000; ++i) {
		hk::PresentEvent e = ev(hk::PresentKind::OwnShot, 1, i, m16_id, { 0, 1.6f, 0 }, { 0, 0, 1 }, int64_t(i) * sw::kTimeUnitsPerTick * 6);
		e.seed = hk::effect_seed(cfg.match_seed, 1, i);
		const bool tracer = m16->trace_frequency > 0 && (i % uint32_t(m16->trace_frequency)) == 0;
		e.flags = tracer ? hk::present_flags::kTracer : uint8_t(0);
		tracer_flags += tracer ? 1 : 0;
		t.on_events(std::span<const hk::PresentEvent>(&e, 1), clock_at(e.time), kNear);
		for (const TriggerStart *m : starts_of(t, m16->first_person[0].blueprint)) {
			++shots;
			flash += fx_component_selected(*m->def, uint32_t(flash_component), m->seed, kTierHigh) ? 1 : 0;
		}
		fx_step_frame(world, 0.1f);
	}
	CHECK(shots == 1000);
	CHECK(flash >= 710);
	CHECK(flash <= 790);

	CHECK(t.stats().tracers == tracer_flags);
	CHECK(t.stats().shells == 1000);
	CHECK(t.stats().firearm_shots == 1000);
	CHECK(t.stats().double_starts == 0);
	MESSAGE("E8 (3): _1p_flash present in " << flash << " of " << shots << " M16A3 OwnShots (gate [710, 790]); tracers " << t.stats().tracers
											<< " / flagged " << tracer_flags << ", shells " << t.stats().shells);

	const auto t4 = std::chrono::steady_clock::now();
	core::Result<core::level::LevelCollision> col = core::level::load_level_collision(r.install, "MP_Subway", "TeamDeathMatch0");
	REQUIRE_MESSAGE(col.ok(), (col.ok() ? std::string() : col.error().message));
	const double s_collision = seconds_since(t4);
	const sw::SurfaceMaterialTable &materials = *(*gl)->materials;
	struct Named {
		const char *name;
		uint8_t index;
		const char *effect;
		const char *decal;
	};
	const Named named[] = { { "Concrete", 8, "fx_impact_concrete_01_s_xp2", "decal_concrete_s_01" }, { "Brick", 2, "fx_impact_concrete_01_s", "decal_brick_s_01" },
		{ "Glass", 10, "fx_impact_glass_01_s", "decal_glass_s_01" }, { "Metal", 3, "fx_impact_metal_01_s", "decal_metalarmor_s_01" },
		{ "Water", 18, "fx_impact_water_s", "" } };
	std::map<uint8_t, const core::level::SoupTriangle *> by_material;
	std::map<uint8_t, size_t> triangles_of;
	for (const core::level::SoupTile &tile : col->soup.tiles) {
		for (const core::level::SoupTriangle &tri : tile.triangles) {
			const sw::SurfacePair pair = materials.static_pair(tri.material);
			if (!pair.resolved) {
				continue;
			}
			++triangles_of[pair.physics_material];
			by_material.emplace(pair.physics_material, &tri);
		}
	}
	{
		std::string census;
		for (const auto &[m, count] : triangles_of) {
			const ImpactCell *cell = metro->impacts->select(1, m);
			census += (census.empty() ? "" : ", ") + std::to_string(int(m)) + " " + std::string(metro->impacts->material_name(m)) + " " + std::to_string(count) +
					(cell != nullptr && !cell->effects.empty() ? " (" + leaf(cell->effects[0]) + ")" : " (no effect)");
		}
		MESSAGE("Metro collision triangles by PhysicsMaterialIndex: " << census);
	}
	uint32_t id = 5000;
	size_t checked = 0;
	bool metro_water = false;
	for (const Named &n : named) {
		const auto it = by_material.find(n.index);
		if (it == by_material.end()) {
			MESSAGE("Metro: no " << std::string(n.name) << " (" << int(n.index) << ") triangle");
			CHECK(std::string(n.name) == "Water");
			continue;
		}
		metro_water = metro_water || n.index == 18;
		const core::level::SoupTriangle &tri = *it->second;
		const Vec3 a{ tri.v[0][0], tri.v[0][1], tri.v[0][2] }, b{ tri.v[1][0], tri.v[1][1], tri.v[1][2] }, c{ tri.v[2][0], tri.v[2][1], tri.v[2][2] };
		const Vec3 centre{ (a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3 };
		Vec3 normal = cross3(sub3(b, a), sub3(c, a));
		const float l = len(normal);
		normal = l > 0 ? Vec3{ normal.x / l, normal.y / l, normal.z / l } : Vec3{ 0, 1, 0 };
		hk::PresentEvent e = impact(9, id, n.index, centre, normal);
		e.def = m16_id;
		e.seed = hk::impact_seed(hk::effect_seed(cfg.match_seed, 9, id), 0, 0);
		++id;
		const FxView view{ { centre.x + normal.x * 5, centre.y + normal.y * 5, centre.z + normal.z * 5 }, { -normal.x, -normal.y, -normal.z } };
		t.on_events(std::span<const hk::PresentEvent>(&e, 1), clock_at(0), view);
		REQUIRE(t.starts().size() == 1);
		CHECK(t.starts()[0].started);
		CHECK(leaf(t.starts()[0].def->name) == n.effect);
		if (n.decal[0] != 0) {
			REQUIRE(t.decals().size() == 1);
			CHECK(leaf(t.decals()[0].decal) == n.decal);
		} else {
			CHECK(t.decals().empty());
		}
		CHECK(t.sounds().size() == 1);
		++checked;
		MESSAGE("Metro " << std::string(n.name) << " (" << int(n.index) << ", " << triangles_of[n.index] << " triangles): " << leaf(t.starts()[0].def->name) << ", decal "
						 << (t.decals().empty() ? std::string("-") : leaf(t.decals()[0].decal)) << ", sound "
						 << (t.sounds().empty() ? std::string("-") : leaf(t.sounds()[0].patch)));
	}
	CHECK(checked >= 4);

	for (const sw::HitZone z : { sw::HitZone::Head, sw::HitZone::Body, sw::HitZone::Chest, sw::HitZone::Legs }) {
		hk::PresentEvent e = ev(hk::PresentKind::SoldierContact, 1, id++, m16_id, { 0, 1.4f, 10 }, { 0, 0, -1 });
		e.timeline = hk::PresentTimeline::Predicted;
		e.aux = 4;
		e.value = float(uint8_t(z));
		e.seed = 0;
		t.on_events(std::span<const hk::PresentEvent>(&e, 1), clock_at(0), kNear);
		REQUIRE(t.starts().size() == 1);
		CHECK(leaf(t.starts()[0].def->name) == "fx_impact_soldier_body_s");
		CHECK(t.decals().empty());
	}

	{
		hk::PresentEvent e = ev(hk::PresentKind::Detonation, 9, id++, 0xFFFF, { 0, 0.1f, 5 }, { 0, 1, 0 });
		t.on_events(std::span<const hk::PresentEvent>(&e, 1), clock_at(0), kNear);
		REQUIRE(t.starts().size() == 1);
		CHECK(leaf(t.starts()[0].def->name) == kGrenadeEffectName);
		REQUIRE(t.decals().size() == 1);
		CHECK(t.decals()[0].decal == kScorchDecal);
		CHECK(metro->sources->level->partition_by_name(kScorchDecal) != nullptr);
	}

	std::vector<std::string> textures;
	for (const core::EbxLibrary::Entry &e : metro->sources->level->entries()) {
		if (e.partition->primary().type_name() == "TextureAsset") {
			textures.emplace_back(e.name);
		}
	}
	size_t with_texture = 0;
	for (const std::string &d : impact_decal_names(*metro->impacts)) {
		core::Result<DecalTemplate> dt = load_decal_template(*metro->sources->level, d, textures);
		CHECK_MESSAGE(dt.ok(), (dt.ok() ? d : dt.error().message));
		if (!dt.ok()) {
			continue;
		}
		with_texture += dt->texture.empty() ? 0 : 1;
		const std::string l = leaf(d);
		if (l == "decal_concrete_s_01" || l == "decal_brick_s_01" || l == "decal_glass_s_01" || l == "decal_metalarmor_s_01" || l == "decal_scorchmark_m_01") {
			CHECK_MESSAGE(!dt->texture.empty(), d);
			CHECK_MESSAGE(metro->sources->level->partition_by_name(dt->texture) != nullptr, dt->texture);
		}
		CHECK_MESSAGE(dt->tiles_x * dt->tiles_y >= 1, d);
		MESSAGE("decal " << leaf(d) << ": size " << dt->size << " + " << dt->random_size << ", rotation " << dt->rotation << " +- " << dt->random_rotation
						 << ", tiles " << dt->tiles_x << " x " << dt->tiles_y << ", texture " << (dt->texture.empty() ? std::string("-") : leaf(dt->texture)));
	}
	MESSAGE("decals: " << with_texture << " of " << impact_decal_names(*metro->impacts).size() << " with a diffuse texture");
	CHECK(with_texture + 2 >= impact_decal_names(*metro->impacts).size());

	{
		std::map<std::string, std::vector<std::string>> texture_of;
		for (const std::string &d : impact_decal_names(*metro->impacts)) {
			core::Result<DecalTemplate> dt = load_decal_template(*metro->sources->level, d, textures);
			if (dt.ok() && !dt->texture.empty()) {
				texture_of[dt->texture].push_back(leaf(d));
			}
		}
		const auto tt = std::chrono::steady_clock::now();
		std::map<std::string, DecalTextureKind> kind_of;
		size_t usable = 0;
		for (const auto &[texture, decals] : texture_of) {
			core::Result<core::res::LoadedTexture> loaded = core::res::load_texture(metro->sources->level->mount(0), texture);
			REQUIRE_MESSAGE(loaded.ok(), texture);
			core::Result<render::PreparedTexture> prepared = render::prepare_texture(*loaded, render::TextureRole::Color);
			REQUIRE_MESSAGE(prepared.ok(), texture);
			DecalPixelFormat pf = DecalPixelFormat::Other;
			if (prepared->format == render::GpuFormat::Bc1) {
				pf = DecalPixelFormat::Bc1;
			} else if (prepared->format == render::GpuFormat::Bc3) {
				pf = DecalPixelFormat::Bc3;
			} else if (prepared->format == render::GpuFormat::Rgba8) {
				pf = DecalPixelFormat::Rgba8;
			}
			core::Result<DecalTexturePrep> rule = prepare_decal_texture(pf, prepared->data, prepared->width, prepared->height);
			REQUIRE_MESSAGE(rule.ok(), texture);
			for (const std::string &d : decals) {
				kind_of[d] = rule->kind;
			}
			if (rule->usable()) {
				++usable;
				CHECK_MESSAGE(rule->transparent >= kMinDecalTransparentShare, texture);
				CHECK_MESSAGE(rule->transparent < 0.999f, texture);
			}
			std::string named_by;
			for (const std::string &d : decals) {
				named_by += (named_by.empty() ? "" : ", ") + d;
			}
			MESSAGE("decal texture " << leaf(texture) << " (" << named_by << "): " << std::string(render::gpu_format_name(prepared->format)) << " " << prepared->width
									 << "x" << prepared->height << ", magenta " << rule->magenta << ", see-through " << rule->transparent << " -> "
									 << std::string(decal_texture_kind_name(rule->kind)));
		}
		CHECK(kind_of["decal_brick_s_01"] == DecalTextureKind::Opaque);
		for (const char *d : { "decal_concrete_s_01", "decal_glass_s_01", "decal_metalarmor_s_01", "decal_scorchmark_m_01" }) {
			CHECK_MESSAGE(kind_of.count(d) == 1, std::string(d));
			CHECK_MESSAGE((kind_of.count(d) == 1 && (kind_of[d] == DecalTextureKind::Alpha || kind_of[d] == DecalTextureKind::MagentaKeyed)), std::string(d));
		}
		MESSAGE("decal textures: " << usable << " of " << texture_of.size() << " drawn (" << kind_of.size()
								   << " decals), the rest refused, " << seconds_since(tt) << " s");
	}
	MESSAGE("Metro water: " << std::string(metro_water ? "a Water (18) triangle exists" : "no water") << " (" << triangles_of[18] << " triangles)");

	const auto t5 = std::chrono::steady_clock::now();
	std::unique_ptr<LevelFx> caspian = level_fx(r.install, "MP_007", false);
	{
		auto empty = std::make_shared<FireEffectTable>();
		FxTriggers ct(world, *caspian->library, empty, cfg);
		hk::PresentEvent e = impact(9, id++, 18, { 0, 0, 5 }, { 0, 1, 0 });
		e.def = 0xFFFF;
		ct.on_events(std::span<const hk::PresentEvent>(&e, 1), clock_at(0), kNear);
		REQUIRE(ct.starts().size() == 1);
		CHECK(ct.starts()[0].started);
		CHECK(leaf(ct.starts()[0].def->name) == "fx_impact_water_s");
		CHECK(ct.decals().empty());
		MESSAGE("Caspian water (18): " << leaf(ct.starts()[0].def->name) << ", sound "
									   << (ct.sounds().empty() ? std::string("-") : leaf(ct.sounds()[0].patch)));
	}
	{
		size_t frag = (*gl)->defs.size();
		for (size_t i = 0; i < (*gl)->defs.size(); ++i) {
			frag = core::to_lower_ascii((*gl)->defs[i].variant) == "weapons/m67/u_m67" ? i : frag;
		}
		REQUIRE(frag < (*gl)->defs.size());
		core::Result<FireEffectTable> cf = load_fire_effects(*caspian->sources->level, (*gl)->defs);
		REQUIRE(cf.ok());
		auto ctable = std::make_shared<FireEffectTable>(std::move(*cf));
		REQUIRE(ctable->defs[frag].has_explosion_material);
		const std::optional<uint8_t> gravel = caspian->impacts->material_by_name("Gravel");
		REQUIRE(gravel.has_value());
		uint32_t gravel_value = 0;
		bool found = false;
		for (uint32_t v = 0; v < (1u << 16) && !found; ++v) {
			const std::optional<uint8_t> m = caspian->impacts->surface_material(v);
			found = m.has_value() && *m == *gravel;
			gravel_value = found ? v : gravel_value;
		}
		REQUIRE(found);
		const float none[1] = { 0.0f };
		const std::vector<sim::StaticTriangle> floor =
				sw::range_wall_triangles(std::span<const float>(none, 0), 1.0f, 50.0f, 1.0f, 1.0f, gravel_value);
		core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes =
				sim::build_static_world(std::span<const sim::StaticTriangle>(floor));
		REQUIRE(shapes.ok());
		core::Result<std::unique_ptr<sim::CollisionWorld>> cw = sim::CollisionWorld::create(*shapes);
		REQUIRE(cw.ok());
		hk::PresentEvent e = ev(hk::PresentKind::Detonation, 9, id++, uint16_t(frag), { 0, 0.1f, 5 }, { 0, 1, 0 });
		hk::PresentEvent air = ev(hk::PresentKind::Detonation, 9, id++, uint16_t(frag), { 0, 20.0f, 5 }, { 0, 1, 0 });
		std::array<hk::PresentEvent, 2> both{ e, air };
		CHECK(resolve_detonation_surfaces(both, *caspian->impacts, **cw) == 1u);
		CHECK(both[0].material == (kDetonationSurface | *gravel));
		CHECK(both[1].material == 0u);
		FxTriggers ct(world, *caspian->library, ctable, cfg);
		ct.on_events(std::span<const hk::PresentEvent>(&both[0], 1), clock_at(0), kNear);
		std::vector<std::string> started;
		for (const TriggerStart &st : ct.starts()) {
			CHECK(st.started);
			started.push_back(leaf(st.def->name));
		}
		std::sort(started.begin(), started.end());
		CHECK(started == std::vector<std::string>{ "fx_grenade_frag_01", "fx_impact_gravel_m" });
		REQUIRE(ct.decals().size() == 1);
		CHECK(leaf(ct.decals()[0].decal) == "decal_scorchmark_m_01");
		MESSAGE("M67 on Caspian gravel (" << int(*gravel) << ", explosion material "
										  << int(ctable->defs[frag].explosion_material) << "): " << started.size()
										  << " effects, decal " << leaf(ct.decals()[0].decal) << ", sound "
										  << (ct.sounds().empty() ? std::string("-") : leaf(ct.sounds()[0].patch)));
	}
	const double s_caspian = seconds_since(t5);
	CHECK(t.stats().double_starts == 0);
	MESSAGE("seconds: gunplay level " << s_gunplay << ", Metro fx sources " << s_fx << ", fire effects " << s_fire
									  << ", preload " << s_preload << ", collision " << s_collision << ", Caspian "
									  << s_caspian << ", total " << seconds_since(t0));
}

TEST_CASE("install unchanged") {
	Retail r;
	if (!open_retail(r)) {
		return;
	}
	REQUIRE(g_before.has_value());
	const core::SnapshotDiff diff = core::diff_snapshots(*g_before, r.reader.snapshot());
	CHECK_MESSAGE(diff.clean(), diff.summary());
}

}

TEST_SUITE("fx-install-vehicles") {
	TEST_CASE("vehicles: every vehicle's damage-state, engine, wreck and explosion effects compile; the M1A2's health "
			  "thresholds, its engine effects and its wreck") {
		Retail r;
		if (!open_retail(r)) {
			return;
		}
		for (const std::string level : { "MP_007", "MP_001", "MP_017", "MP_012", "MP_018", "MP_013" }) {
			std::unique_ptr<LevelFx> fx = level_fx(r.install, level, true);
			core::EbxLibrary &lib = *fx->sources->level;
			std::vector<std::string> blueprints;
			for (const core::EbxLibrary::Entry &e : lib.entries()) {
				if (e.partition != nullptr && e.partition->primary().type_name() == "VehicleBlueprint") {
					blueprints.emplace_back(e.name);
				}
			}
			std::sort(blueprints.begin(), blueprints.end());
			REQUIRE_FALSE(blueprints.empty());
			size_t with_damage = 0, with_wreck = 0, with_engine = 0, compiled = 0;
			for (const std::string &b : blueprints) {
				core::Result<core::gameplay::VehicleDef> def = core::gameplay::read_vehicle_def(lib, b);
				REQUIRE_MESSAGE(def.ok(), (def.ok() ? std::string() : def.error().message));
				const core::gameplay::VehicleDamageVisualsDef &v = def->damage_visuals;
				std::vector<std::string> names;
				std::string row;
				for (const core::gameplay::VehicleDamageEffectDef &d : v.damage) {
					names.push_back(d.effect);
					row += " " + leaf(d.effect) + "@" + std::to_string(d.threshold).substr(0, 4);
				}
				for (const core::gameplay::VehicleEngineEffectDef &e : v.engine) {
					names.push_back(e.effect);
					row += " " + leaf(e.effect) +
							(e.on == core::gameplay::VehicleEngineEvent::Boost ? "@boost" : "@engine");
				}
				with_engine += v.engine.empty() ? 0 : 1;
				if (v.wreck) {
					for (const core::gameplay::VehicleWreckEffectDef &w : v.wreck->effects) {
						names.push_back(w.effect);
					}
					CHECK(lib.partition_by_name(v.wreck->mesh) != nullptr);
					row += "; wreck " + leaf(v.wreck->blueprint) + " " + std::to_string(v.wreck->effects.size()) +
							" effects, " + std::to_string(v.wreck->gates.size()) + " gates, " +
							std::to_string(int(v.wreck->time_to_live)) + " s";
				}
				if (!def->explosion_effect.empty()) {
					names.push_back(def->explosion_effect);
				}
				for (const std::string &n : names) {
					core::Result<std::shared_ptr<const EffectDef>> e = fx->library->get(n);
					CHECK_MESSAGE(e.ok(), (n + ": " + (e.ok() ? std::string() : e.error().message)));
					compiled += e.ok() ? 1 : 0;
				}
				with_damage += v.damage.empty() ? 0 : 1;
				with_wreck += v.wreck ? 1 : 0;
				MESSAGE(level << " " << b << ":" << row << " (" << v.unresolved << " unresolved)");
			}
			MESSAGE(level << ": " << blueprints.size() << " vehicles, " << with_damage << " with damage effects, "
						  << with_engine << " with engine effects, " << with_wreck << " with a wreck, " << compiled
						  << " effects compiled");
			CHECK(with_damage > 0);
			CHECK(with_wreck > 0);
			CHECK(with_engine > 0);
			if (level != "MP_007") {
				continue;
			}
			core::Result<core::gameplay::VehicleDef> m1 =
					core::gameplay::read_vehicle_def(lib, "vehicles/m1a2/m1abrams");
			REQUIRE(m1.ok());
			const core::gameplay::VehicleDamageVisualsDef &v = m1->damage_visuals;
			REQUIRE(v.damage.size() == 3);
			std::vector<std::pair<std::string, float>> damage;
			for (const core::gameplay::VehicleDamageEffectDef &d : v.damage) {
				CHECK(d.compare == core::gameplay::HealthCompare::LessOrEqual);
				damage.emplace_back(leaf(d.effect), d.threshold);
			}
			std::sort(damage.begin(), damage.end());
			CHECK(damage[0].first == "fx_healthcritical_tank");
			CHECK(damage[0].second == doctest::Approx(0.25));
			CHECK(damage[1].first == "fx_healthdisabled_tank");
			CHECK(damage[1].second == doctest::Approx(0.5));
			CHECK(damage[2].first == "fx_healthhigh_tank");
			CHECK(damage[2].second == doctest::Approx(0.85));
			CHECK(v.unresolved == 0);
			std::vector<std::tuple<std::string, core::gameplay::VehicleEngineEvent, bool>> engine;
			for (const core::gameplay::VehicleEngineEffectDef &e : v.engine) {
				engine.emplace_back(leaf(e.effect), e.on, e.stops);
			}
			std::sort(engine.begin(), engine.end());
			using core::gameplay::VehicleEngineEvent;
			CHECK(engine ==
					std::vector<std::tuple<std::string, VehicleEngineEvent, bool>>{
							{ "fx_exhaust_cloud", VehicleEngineEvent::Running, true },
							{ "fx_tankboost_01", VehicleEngineEvent::Boost, true },
							{ "fx_tankexhaust_01", VehicleEngineEvent::Running, true } });
			core::Result<core::gameplay::VehicleDef> bmp = core::gameplay::read_vehicle_def(lib, "vehicles/bmp2/bmp2");
			REQUIRE(bmp.ok());
			bool own_threshold = false;
			for (const core::gameplay::VehicleDamageEffectDef &d : bmp->damage_visuals.damage) {
				own_threshold = own_threshold ||
						(leaf(d.effect) == "fx_healthdisabled_tank" && d.threshold == doctest::Approx(0.6));
			}
			CHECK(own_threshold);
			REQUIRE(v.wreck.has_value());
			CHECK(v.wreck->blueprint == "vehicles/m1a2/m1a2wreck");
			CHECK(v.wreck->mesh == "vehicles/m1a2/m1a2wreck_mesh");
			CHECK(v.wreck->time_to_live == doctest::Approx(60));
			CHECK(v.wreck->effects.size() == 14);
			REQUIRE(v.wreck->gates.size() == 3);
			CHECK(v.wreck->gates[0].parent == -1);
			CHECK(v.wreck->gates[1].parent == 0);
			CHECK(v.wreck->gates[2].parent == 0);
			CHECK(v.wreck->gates[1].on_success != v.wreck->gates[2].on_success);
			for (const core::gameplay::VehicleWreckGateDef &g : v.wreck->gates) {
				CHECK(g.probability == doctest::Approx(50));
			}
			const size_t always = size_t(std::count_if(v.wreck->effects.begin(), v.wreck->effects.end(),
					[](const core::gameplay::VehicleWreckEffectDef &p_e) { return p_e.gate < 0; }));
			CHECK(always == 2);
			core::Result<core::gameplay::WeaponDef> smoke =
					core::gameplay::resolve_vehicle_weapon(lib, "vehicles/common/weapondata/tank_smoke_firing");
			REQUIRE_MESSAGE(smoke.ok(), (smoke.ok() ? std::string() : smoke.error().message));
			CHECK(smoke->muzzle_explosion.unspots_on_explode);
			core::Result<FireEffectTable> smoke_fx =
					load_fire_effects(lib, std::vector<core::gameplay::WeaponDef>{ *smoke });
			REQUIRE(smoke_fx.ok());
			const std::string screen = smoke_fx->defs[0].detonation;
			MESSAGE("tank smoke launcher: its muzzle blast shows " << screen);
			CHECK_FALSE(screen.empty());
			CHECK(leaf(screen) != kGrenadeEffectName);
			CHECK(fx->library->get(screen).ok());
		}
	}

	TEST_CASE("lights: the M1A2's and the BMP-2's gun shots and the levels' impacts light the scene as their lit "
			  "emitters' data says, one light "
			  "per emitter at its particles' mean intensity, never brighter than one particle") {
		Retail r;
		if (!open_retail(r)) {
			return;
		}
		struct Gun {
			const char *level;
			const char *mode;
			const char *vehicle;
		};
		size_t lit_shots = 0, lit_impacts = 0;
		for (const Gun g : { Gun{ "MP_007", "ConquestLarge0", "vehicles/m1a2/m1abrams" },
					 Gun{ "MP_003", "ConquestSmall0", "vehicles/bmp2/bmp2" } }) {
			CAPTURE(g.vehicle);
			std::unique_ptr<LevelFx> fx = level_fx(r.install, g.level, true);
			core::EbxLibrary &lib = *fx->sources->level;
			core::Result<hk::LevelDatabase> db = hk::open_level_database(r.install, g.level, g.mode, 0, nullptr);
			REQUIRE_MESSAGE(db.ok(), (db.ok() ? std::string() : db.error().message));
			core::Result<std::shared_ptr<const hk::LevelVehicles>> vehicles =
					hk::load_level_vehicles(*db, sim::VehicleTuning{});
			REQUIRE_MESSAGE(vehicles.ok(), (vehicles.ok() ? std::string() : vehicles.error().message));
			const auto kind = std::find_if((*vehicles)->kinds.begin(), (*vehicles)->kinds.end(),
					[&](const hk::LevelVehicleKind &p_k) { return p_k.blueprint == g.vehicle; });
			REQUIRE(kind != (*vehicles)->kinds.end());
			std::vector<core::gameplay::WeaponDef> defs;
			for (const uint16_t w : kind->weapon_defs) {
				REQUIRE(w < (*vehicles)->weapons.size());
				defs.push_back((*vehicles)->weapons[w]);
			}
			REQUIRE_FALSE(defs.empty());
			core::Result<FireEffectTable> table = load_fire_effects(lib, defs);
			REQUIRE_MESSAGE(table.ok(), (table.ok() ? std::string() : table.error().message));
			std::set<std::string> shots;
			for (const WeaponFireEffects &w : table->defs) {
				for (const FireEffect &e : w.third_person) {
					shots.insert(e.blueprint);
				}
			}
			core::gameplay::WorkBudget budget{ kDefaultCompileWorkLimit };
			core::Result<EmitterAtlas> atlas =
					EmitterAtlas::load(lib, lib.mount(0), EmitterAtlas::emitter_system_of(g.level), budget);
			REQUIRE_MESSAGE(atlas.ok(), (atlas.ok() ? std::string() : atlas.error().message));
			size_t impact_effects = 0;
			for (const core::EbxLibrary::Entry &e : lib.entries()) {
				if (e.partition != nullptr && e.partition->primary().type_name() == "EffectBlueprint" &&
						std::string_view(e.name).starts_with("fx/impacts/")) {
					shots.insert(std::string(e.name));
					++impact_effects;
				}
			}
			REQUIRE(impact_effects > 0);
			for (const std::string &name : shots) {
				CAPTURE(name);
				core::Result<std::shared_ptr<const EffectDef>> def = fx->library->get(name);
				REQUIRE_MESSAGE(def.ok(), (def.ok() ? std::string() : def.error().message));
				float bound = 0;
				size_t lit = 0;
				for (const EmitterDef &e : (*def)->emitters) {
					if ((e.tmpl.flags & kEmitterActAsPointLight) == 0) {
						continue;
					}
					++lit;
					const PointLightDef &l = e.tmpl.light;
					const float peak = std::max(l.color.x, std::max(l.color.y, l.color.z));
					bound = std::max(bound,
							peak * l.intensity.max_clamp * l.intensity.scale * std::max(l.random_min, l.random_max));
				}
				if (lit == 0) {
					continue;
				}
				++lit_shots;
				FxWorld world;
				EffectStart start;
				std::function<bool(uint32_t, int)> lights_below = [&](uint32_t p_emitter, int p_depth) {
					const EmitterDef &e = (*def)->emitters[p_emitter];
					if ((e.tmpl.flags & kEmitterActAsPointLight) != 0) {
						return true;
					}
					return p_depth < 8 &&
							std::any_of(
									e.children.begin(), e.children.end(),
									[&](uint32_t p_child) { return lights_below(p_child, p_depth + 1); });
				};
				const auto lit_selected = [&](uint64_t p_seed) {
					for (uint32_t c = 0; c < (*def)->components.size(); ++c) {
						const EffectComponentDef &comp = (*def)->components[c];
						if (comp.kind == ComponentKind::Emitter && lights_below(comp.emitter, 0) &&
								fx_component_selected(**def, c, p_seed, start.tier)) {
							return true;
						}
					}
					return false;
				};
				for (start.seed = 1; start.seed < 4096 && !lit_selected(start.seed); ++start.seed) {
				}
				REQUIRE(lit_selected(start.seed));
				REQUIRE(world.start(*def, start).ok());
				FxView view;
				view.camera_position = Vec3{ 0, 2, -20 };
				RenderPrep prep;
				float peak_energy = 0, last_lit = -1;
				FxLightAudit audit;
				constexpr float kDt = 1.0f / 30.0f;
				for (int f = 1; f <= 30 * 12; ++f) {
					fx_step_frame(world, kDt);
					prep.prepare(world, view, *atlas);
					for (const EmitterOutput &o : world.outputs()) {
						REQUIRE((o.light_count == 0 || o.light_count == o.particle_count));
					}
					audit_fx_lights(world, prep.lights(), audit);
					for (const FxLight &l : prep.lights()) {
						peak_energy = std::max(
								peak_energy, l.intensity * std::max(l.color.x, std::max(l.color.y, l.color.z)));
					}
					if (!prep.lights().empty()) {
						last_lit = float(f) * kDt;
					}
					if (world.stats().live_effects == 0) {
						break;
					}
				}
				lit_impacts += name.starts_with("fx/impacts/") ? 1u : 0u;
				MESSAGE(g.vehicle << " " << name << ": " << lit << " lit emitters, " << audit.particle_lights
								  << " particle lights, " << audit.lit_emitters << " emitter lights, peak energy "
								  << peak_energy << " of the data's " << bound << ", last lit at " << last_lit << " s");
				CHECK(audit.particle_lights > 0);
				CHECK(audit.off_curve == 0);
				CHECK(audit.off_mean == 0);
				CHECK(audit.unshown == 0);
				CHECK(audit.extra == 0);
				CHECK(peak_energy > 0);
				CHECK(peak_energy <= bound * 1.001f);
				CHECK(last_lit > 0);
				CHECK(last_lit < 12.0f);
			}
		}
		CHECK(lit_shots >= 2);
		CHECK(lit_impacts > 0);
	}

	TEST_CASE("install unchanged") {
		Retail r;
		if (!open_retail(r)) {
			return;
		}
		REQUIRE(g_before.has_value());
		const core::SnapshotDiff diff = core::diff_snapshots(*g_before, r.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
}

TEST_SUITE("fx-triggers-unit") {
	TEST_CASE("deployables: a GadgetDeploy starts its def's deployed effects once at the position, GadgetRemove stops "
			  "them") {
		std::unique_ptr<Syn> s = make_syn();
		auto fire = std::make_shared<FireEffectTable>(*s->fire);
		REQUIRE(fire->defs.size() >= 2);
		fire->defs[1].deployed = { kMuzz3p };
		const std::vector<std::string> names = fire->blueprints();
		CHECK(std::find(names.begin(), names.end(), std::string(kMuzz3p)) != names.end());
		FxWorld world;
		FxTriggerConfig cfg;
		cfg.match_seed = kMatch;
		FxTriggers t(world, *s->library, fire, cfg);
		hk::PresentEvent deploy = ev(hk::PresentKind::GadgetDeploy, 4, 77, 1, { 2, 0.1f, 3 }, { 0, 0, 0 });
		deploy.timeline = hk::PresentTimeline::Immediate;
		t.on_events(std::span<const hk::PresentEvent>(&deploy, 1), clock_at(0), kNear);
		const auto started = starts_of(t, kMuzz3p);
		REQUIRE(started.size() == 1);
		CHECK(started[0]->purpose == TriggerPurpose::Deployed);
		CHECK(started[0]->started);
		CHECK(started[0]->transform.trans == Vec3{ 2, 0.1f, 3 });
		CHECK(started[0]->seed == trigger_seed(hk::effect_seed(kMatch, 4, 77), TriggerPurpose::Deployed, 0));
		const EffectHandle h = started[0]->handle;
		CHECK(world.alive(h));
		t.on_events(std::span<const hk::PresentEvent>(&deploy, 1), clock_at(0), kNear);
		CHECK(t.starts().empty());
		hk::PresentEvent other = deploy;
		other.def = 0;
		other.id = 78;
		t.on_events(std::span<const hk::PresentEvent>(&other, 1), clock_at(0), kNear);
		CHECK(t.starts().empty());
		CHECK(t.stats().deployed_starts == 1);
		CHECK(t.stats().rejected == 0);
		hk::PresentEvent remove = deploy;
		remove.kind = hk::PresentKind::GadgetRemove;
		t.on_events(std::span<const hk::PresentEvent>(&remove, 1), clock_at(0), kNear);
		CHECK(t.stats().deployed_stops == 1);
		t.on_events(std::span<const hk::PresentEvent>(&deploy, 1), clock_at(0), kNear);
		CHECK(starts_of(t, kMuzz3p).size() == 1);
		CHECK(t.stats().deployed_starts == 2);
	}

	TEST_CASE("M2b cam: a Revive event is accepted and starts nothing; a kind past GadgetRemove is rejected") {
		std::unique_ptr<Syn> s = make_syn();
		FxWorld world;
		FxTriggers t(world, *s->library, s->fire, {});
		std::vector<hk::PresentEvent> events;
		hk::PresentEvent revive = ev(hk::PresentKind::Revive, 3, 0, 0, { 0, 0, 0 }, { 0, 0, 0 });
		revive.aux = 4;
		events.push_back(revive);
		hk::PresentEvent past = revive;
		past.kind = hk::PresentKind(uint8_t(hk::PresentKind::GadgetRemove) + 1);
		events.push_back(past);
		t.on_events(events, clock_at(0), kNear);
		CHECK(t.stats().events == 2);
		CHECK(t.stats().rejected == 1);
		CHECK(t.starts().empty());
		CHECK(t.decals().empty());
		CHECK(t.sounds().empty());
	}
}

namespace {

struct BloodScene {
	float wall_x = 1e9f;
	float floor_y = -1e9f;
	uint32_t rays = 0;

	BloodRay ray() {
		return [this](const Vec3 &p_from, const Vec3 &p_to) -> std::optional<BloodRayHit> {
			++rays;
			std::optional<BloodRayHit> best;
			float best_t = 2.0f;
			const Vec3 d{ p_to.x - p_from.x, p_to.y - p_from.y, p_to.z - p_from.z };
			if (d.x != 0.0f) {
				const float t = (wall_x - p_from.x) / d.x;
				if (t >= 0.0f && t <= 1.0f && t < best_t) {
					best_t = t;
					best = BloodRayHit{ { wall_x, p_from.y + d.y * t, p_from.z + d.z * t },
						{ d.x > 0.0f ? -1.0f : 1.0f, 0, 0 } };
				}
			}
			if (d.y != 0.0f) {
				const float t = (floor_y - p_from.y) / d.y;
				if (t >= 0.0f && t <= 1.0f && t < best_t) {
					best_t = t;
					best = BloodRayHit{ { p_from.x + d.x * t, floor_y, p_from.z + d.z * t }, { 0, 1, 0 } };
				}
			}
			return best;
		};
	}
};

core::gameplay::SoldierDecalDef retail_blood_def() {
	core::gameplay::SoldierDecalDef d;
	d.splash_decal = "decals/blood/decal_blood_01";
	d.splash_ray_length = 3.0f;
	d.pool_decal = "decals/blood/decal_deathblood_01";
	d.pool_ray_y_offset = 0.1f;
	d.pool_ray_length = 0.5f;
	return d;
}

std::vector<hk::PresentEvent> put_down(uint8_t p_victim, Vec3 p_hit, Vec3 p_direction) {
	std::vector<hk::PresentEvent> out(2);
	out[0].kind = hk::PresentKind::Hit;
	out[0].slot = 1;
	out[0].aux = p_victim;
	out[0].pos[0] = p_hit.x;
	out[0].pos[1] = p_hit.y;
	out[0].pos[2] = p_hit.z;
	present::set_hit_record(out[0], present::HitRecord{ sw::DamageKind::Bullet, 0, 2, p_direction, true });
	out[1].kind = hk::PresentKind::Death;
	out[1].slot = 1;
	out[1].aux = p_victim;
	return out;
}

std::vector<present::PresentedSoldier> standing_at(uint8_t p_slot, Vec3 p_feet) {
	std::vector<present::PresentedSoldier> out(1);
	out[0].slot = p_slot;
	out[0].position = p_feet;
	return out;
}

}

TEST_SUITE("fx-blood-unit") {
	TEST_CASE("notes R16-SM-blood B: a soldier put down by a horizontal shot splashes Decal_Blood_01 on a wall 2.2 m "
			  "behind him, 0.01 m in front of it; none with the wall 3.5 m away or for a shot from straight above") {
		BloodScene scene;
		scene.wall_x = 2.2f;
		SoldierBlood blood(retail_blood_def());
		std::vector<DecalCue> cues;
		const std::vector<present::PresentedSoldier> soldiers = standing_at(4, { 0.0f, 0.0f, 0.0f });
		blood.on_events(put_down(4, { 0.0f, 1.2f, 0.0f }, { 1.0f, 0.0f, 0.0f }), soldiers, scene.ray(), cues);
		REQUIRE(cues.size() == 1);
		CHECK(cues[0].decal == "decals/blood/decal_blood_01");
		CHECK(cues[0].transform.trans.x == doctest::Approx(2.19f));
		CHECK(cues[0].transform.trans.y == doctest::Approx(1.2f));
		CHECK(cues[0].transform.up.x == doctest::Approx(-1.0f));
		CHECK(blood.stats().splashes == 1);

		scene.wall_x = 3.5f;
		cues.clear();
		blood.on_events(put_down(5, { 0.0f, 1.2f, 0.0f }, { 1.0f, 0.0f, 0.0f }), soldiers, scene.ray(), cues);
		CHECK(cues.empty());
		CHECK(blood.stats().splash_misses == 1);

		scene.floor_y = 0.0f;
		blood.on_events(put_down(6, { 0.0f, 1.2f, 0.0f }, { 0.0f, -1.0f, 0.0f }), soldiers, scene.ray(), cues);
		blood.on_events(put_down(7, { 0.0f, 1.2f, 0.0f }, { 0.0f, 0.0f, 0.0f }), soldiers, scene.ray(), cues);
		CHECK(cues.empty());
		CHECK(blood.stats().splash_refused == 2);
		std::vector<hk::PresentEvent> fall(1);
		fall[0].kind = hk::PresentKind::Death;
		fall[0].aux = 8;
		blood.on_events(fall, soldiers, scene.ray(), cues);
		CHECK(cues.empty());
		CHECK(blood.stats().splash_refused == 3);
		std::vector<hk::PresentEvent> survived_then_fell = put_down(9, { 0.0f, 1.2f, 0.0f }, { 1.0f, 0.0f, 0.0f });
		survived_then_fell[1].slot = 9;
		blood.on_events(survived_then_fell, soldiers, scene.ray(), cues);
		CHECK(cues.empty());
		CHECK(blood.stats().splash_refused == 4);
	}

	TEST_CASE("a killing hit that crosses the wire without a damage direction (a vehicle weapon's without a matched "
			  "impact) casts no splash ray; the same hit with one splashes") {
		const sim::Tick tick = 5000;
		net::CombatEvents m;
		m.server_tick = tick;
		net::HitEvent h;
		h.victim = 4;
		h.shooter = 1;
		h.shot_index = 77;
		h.damage = 100.0f;
		h.position = { 0.0f, 1.2f, 0.0f };
		h.normal = { 0.0f, 1.0f, 0.0f };
		h.time = sw::tick_start(tick);
		h.bone = 0;
		h.impact = 2;
		m.hits.push_back(h);
		const net::ShotQuantization frame =
				net::shot_frame_of({ -10.0f, -10.0f, -10.0f }, { 10.0f, 10.0f, 10.0f }, 1.0f);
		const auto delivered = [&](const sim::Vec3 &p_direction) {
			m.hits[0].direction = p_direction;
			core::Result<net::CombatEvents> d = net::decode_combat_events(net::encode_combat_events(m, frame), frame);
			REQUIRE(d.ok());
			REQUIRE(d->hits.size() == 1);
			const net::HitEvent &x = d->hits[0];
			std::vector<hk::PresentEvent> events =
					put_down(x.victim, { x.position[0], x.position[1], x.position[2] }, { 0.0f, 0.0f, 0.0f });
			present::set_hit_record(events[0],
					present::HitRecord{
							x.kind, x.bone, x.impact, { x.direction[0], x.direction[1], x.direction[2] }, true });
			return events;
		};
		BloodScene scene;
		scene.wall_x = 2.2f;
		SoldierBlood blood(retail_blood_def());
		std::vector<DecalCue> cues;
		const std::vector<present::PresentedSoldier> soldiers = standing_at(4, { 0.0f, 0.0f, 0.0f });
		blood.on_events(delivered({}), soldiers, scene.ray(), cues);
		CHECK(cues.empty());
		CHECK(scene.rays == 0);
		CHECK(blood.stats().splash_refused == 1);
		blood.on_events(delivered({ 1.0f, 0.0f, 0.0f }), soldiers, scene.ray(), cues);
		CHECK(cues.size() == 1);
		CHECK(blood.stats().splashes == 1);
	}

	TEST_CASE("notes R16-SM-blood C: the pool lies 3.0 s after the death under the body if ground is within 0.4 m "
			  "below the reference point, once per death; a revive within 3 s gives none") {
		BloodScene scene;
		scene.floor_y = -0.3f;
		SoldierBlood blood(retail_blood_def());
		std::vector<DecalCue> cues;
		const std::vector<present::PresentedSoldier> soldiers = standing_at(4, { 5.0f, 0.0f, 1.0f });
		blood.on_events(put_down(4, { 5.0f, 1.2f, 1.0f }, { 0.0f, 0.0f, 1.0f }), soldiers, scene.ray(), cues);
		CHECK(cues.empty());
		for (int i = 0; i < 29; ++i) {
			blood.step(0.1f, soldiers, scene.ray(), cues);
		}
		CHECK(cues.empty());
		CHECK(blood.pool_timer(4) == doctest::Approx(0.1f).epsilon(1e-3));
		blood.step(0.1001f, soldiers, scene.ray(), cues);
		REQUIRE(cues.size() == 1);
		CHECK(cues[0].decal == "decals/blood/decal_deathblood_01");
		CHECK(cues[0].transform.trans.x == doctest::Approx(5.0f));
		CHECK(cues[0].transform.trans.y == doctest::Approx(-0.3f));
		CHECK(cues[0].transform.up.y == doctest::Approx(1.0f));
		for (int i = 0; i < 50; ++i) {
			blood.step(0.1f, soldiers, scene.ray(), cues);
		}
		CHECK(cues.size() == 1);

		scene.floor_y = -0.45f;
		blood.on_events(put_down(4, { 5.0f, 1.2f, 1.0f }, { 0.0f, 0.0f, 1.0f }), soldiers, scene.ray(), cues);
		blood.step(3.0f, soldiers, scene.ray(), cues);
		CHECK(cues.size() == 1);
		CHECK(blood.stats().pool_misses == 1);

		scene.floor_y = 0.0f;
		std::vector<hk::PresentEvent> spawn(1);
		spawn[0].kind = hk::PresentKind::Spawn;
		spawn[0].slot = 4;
		blood.on_events(spawn, soldiers, scene.ray(), cues);
		blood.on_events(put_down(4, { 5.0f, 1.2f, 1.0f }, { 0.0f, 0.0f, 1.0f }), soldiers, scene.ray(), cues);
		blood.step(2.0f, soldiers, scene.ray(), cues);
		std::vector<hk::PresentEvent> revive(1);
		revive[0].kind = hk::PresentKind::Revive;
		revive[0].slot = 1;
		revive[0].aux = 4;
		blood.on_events(revive, soldiers, scene.ray(), cues);
		CHECK(blood.pool_timer(4) == doctest::Approx(3.0f));
		blood.step(5.0f, soldiers, scene.ray(), cues);
		CHECK(cues.size() == 1);
		CHECK(blood.stats().pools == 1);
		CHECK(blood.stats().revived == 1);
	}
}

TEST_SUITE("fx-blood-install") {
	TEST_CASE("Metro's mpsoldier SoldierDecalComponentData names the two blood decals of notes R16-SM-blood with their "
			  "ray lengths, and both templates load with the note's sizes and a texture") {
		Retail r;
		if (!open_retail(r)) {
			return;
		}
		std::unique_ptr<LevelFx> metro = level_fx(r.install, "MP_Subway", false);
		core::Result<core::gameplay::SoldierDecalDef> d = core::gameplay::read_soldier_decals(*metro->sources->level);
		REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
		CHECK(core::iequals_ascii(d->splash_decal, "decals/blood/decal_blood_01"));
		CHECK(core::iequals_ascii(d->pool_decal, "decals/blood/decal_deathblood_01"));
		CHECK(d->splash_ray_length == 3.0f);
		CHECK(d->pool_ray_y_offset == doctest::Approx(0.1f));
		CHECK(d->pool_ray_length == 0.5f);
		std::vector<std::string> textures;
		for (const core::EbxLibrary::Entry &e : metro->sources->level->entries()) {
			if (e.partition->primary().type_name() == "TextureAsset") {
				textures.emplace_back(e.name);
			}
		}
		const auto check = [&](const std::string &p_name, float p_size, float p_random) {
			CAPTURE(p_name);
			core::Result<DecalTemplate> t = load_decal_template(*metro->sources->level, p_name, textures);
			REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
			CHECK(t->size == doctest::Approx(p_size));
			CHECK(t->random_size == doctest::Approx(p_random));
			CHECK(t->random_rotation == doctest::Approx(360.0f));
			CHECK(t->clip_angle == doctest::Approx(70.0f));
			CHECK(t->normal_offset == doctest::Approx(0.001f));
			CHECK_FALSE(t->texture.empty());
			MESSAGE(p_name, ": texture ", t->texture);
		};
		check(d->splash_decal, 1.0f, 0.0f);
		check(d->pool_decal, 1.25f, 0.25f);
	}

	TEST_CASE("install unchanged") {
		Retail r;
		if (!open_retail(r)) {
			return;
		}
		REQUIRE(g_before.has_value());
		const core::SnapshotDiff diff = core::diff_snapshots(*g_before, r.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
}
