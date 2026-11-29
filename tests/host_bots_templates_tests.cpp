#include <doctest/doctest.h>

#include "bf3/core/cache/disk_cache.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/tdm_brain.h"
#include "bf3/sim/soldier_motor.h"
#include "bf3/sim/weapons/surface_materials.h"

#include "bot_strategic_strengths.h"
#include "bot_weapon_templates.h"
#include "tdm_fixture.h"
#include "test_scratch.h"
#include "vehicles/vehicle_hits.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <system_error>

using namespace bf3;
namespace tt = bf3::test::tdm;

namespace {

using Strengths = std::array<int32_t, ai::kCombatStrengthTypeCount>;

constexpr std::string_view kAk = "weapons/ak74m/u_ak74m";
constexpr std::string_view kM16 = "weapons/m16a4/u_m16a4";
constexpr std::string_view kRpg = "weapons/rpg7/u_rpg7";
constexpr std::string_view kC4 = "weapons/gadgets/c4/u_c4";
constexpr std::string_view kM320 = "weapons/gadgets/m320/u_m320_he";
constexpr std::string_view kGrenade = "weapons/m67/u_m67";

const ai::WeaponTemplate &named(const host::WeaponTemplates &p_templates, std::string_view p_name) {
	const auto found = p_templates.find(p_name);
	REQUIRE_MESSAGE(found != p_templates.end(), std::string(p_name));
	return found->second;
}

uint16_t def_of(const host::GunplayLevel &p_level, std::string_view p_variant) {
	for (size_t d = 0; d < p_level.defs.size(); ++d) {
		if (p_level.defs[d].variant == p_variant) {
			return uint16_t(d);
		}
	}
	FAIL("no def " << std::string(p_variant));
	return sim::weapons::kNoWeapon;
}

std::filesystem::path scratch_dir(std::string_view p_tag) {
	return bf3::test::process_scratch(p_tag);
}

Strengths class_row(const host::GunplayLevel &p_level, host::StrengthClass p_class) {
	Strengths out{};
	const host::StrengthRelation &relation = host::strength_relation(p_class);
	for (size_t c = 0; c < out.size(); ++c) {
		out[c] = int32_t(std::lround(relation[c] * host::rifle_strength(p_level)));
	}
	return out;
}

void print_template(std::string_view p_name, const ai::WeaponTemplate &p_template) {
	const Strengths &s = p_template.strengths;
	std::printf("weapon templates: %s: strengths %d %d %d %d %d %d, range %.1f..%.1f m, explosion %.1f m%s\n",
			std::string(p_name).c_str(), s[0], s[1], s[2], s[3], s[4], s[5], double(p_template.min_range),
			double(p_template.max_range), double(p_template.explosion_radius), p_template.is_thrown ? ", thrown" : "");
}

}

TEST_SUITE("host-bots-templates") {
	TEST_CASE("weapon templates: MP_007 ConquestSmall0: every weapon of the level gets a template whose strengths are "
			  "its BF2 counterpart class's relation in rifles against infantry, ranges from the projectile, cached by "
			  "level and install") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		const host::LevelVehicles *vehicles = level->shared->vehicles.get();
		REQUIRE(vehicles != nullptr);
		const host::WeaponTemplates &loaded = level->bots->ai_weapons;
		core::Result<std::shared_ptr<const sim::weapons::WeaponTable>> table =
				host::make_match_table(gl, sim::weapons::Mechanics{}, false, false);
		REQUIRE(table.ok());
		for (const sim::weapons::WeaponSimDef &d : (*table)->defs) {
			CHECK_MESSAGE(loaded.find(d.variant) != loaded.end(), d.variant);
		}
		for (const auto &[name, w] : loaded) {
			CHECK(w.deviation == ai::WeaponTemplate{}.deviation);
			CHECK(w.deviation_correction_time == ai::WeaponTemplate{}.deviation_correction_time);
		}

		for (const auto &team : gl.kits.loadouts) {
			for (const host::KitLoadout &kit : team) {
				std::string carried;
				for (const uint8_t s : host::kGadgetSlots) {
					carried += " " + (kit.defs[s] < gl.defs.size() ? gl.defs[kit.defs[s]].variant : std::string("-"));
				}
				std::printf("weapon templates: team %u %s gadgets:%s\n", unsigned(kit.team),
						host::kit_role_name(host::KitRole(kit.kit)), carried.c_str());
			}
		}
		size_t heavy = 0, light = 0;
		for (const host::LevelVehicleKind &k : vehicles->kinds) {
			const ai::CombatStrengthType t = host::vehicle_strength_type(k);
			heavy += t == ai::CombatStrengthType::HeavyArmour ? 1u : 0u;
			light += t == ai::CombatStrengthType::LightArmour ? 1u : 0u;
			std::printf("weapon templates: %s is %s\n", k.blueprint.c_str(),
					t == ai::CombatStrengthType::HeavyArmour ? "HeavyArmour (tracked)" : "LightArmour (wheeled)");
		}
		CHECK(heavy == 2u);
		CHECK(light == 2u);

		const ai::WeaponTemplate &ak = named(loaded, kAk);
		const ai::WeaponTemplate &m16 = named(loaded, kM16);
		const ai::WeaponTemplate &rpg = named(loaded, kRpg);
		const ai::WeaponTemplate &c4 = named(loaded, kC4);
		const ai::WeaponTemplate &m320 = named(loaded, kM320);
		const ai::WeaponTemplate &grenade = named(loaded, kGrenade);
		for (const auto &[name, w] : { std::pair{ kAk, &ak }, std::pair{ kM16, &m16 }, std::pair{ kRpg, &rpg },
					 std::pair{ kC4, &c4 }, std::pair{ kM320, &m320 }, std::pair{ kGrenade, &grenade } }) {
			print_template(name, *w);
		}
		CHECK(ak.strengths == class_row(gl, host::StrengthClass::Rifle));
		CHECK(ak.min_range == 0.0f);
		CHECK(ak.max_range == doctest::Approx(900.0f));
		CHECK(ak.explosion_radius == 0.0f);
		CHECK(m16.strengths == class_row(gl, host::StrengthClass::Rifle));
		CHECK(rpg.strengths == class_row(gl, host::StrengthClass::AtLauncher));
		CHECK(rpg.min_range == doctest::Approx(20.0f));
		CHECK(rpg.max_range == doctest::Approx(1000.0f));
		CHECK(rpg.explosion_radius == doctest::Approx(4.0f));
		CHECK(c4.strengths == class_row(gl, host::StrengthClass::Explosive));
		CHECK(c4.max_range == doctest::Approx(4.0f * 4.0f / sim::weapons::kGadgetGravity).epsilon(0.02));
		CHECK(c4.explosion_radius == doctest::Approx(5.0f));
		CHECK(m320.strengths == class_row(gl, host::StrengthClass::GrenadeLauncher));
		CHECK(m320.min_range == doctest::Approx(22.5f).epsilon(0.01));
		CHECK(m320.max_range == doctest::Approx(45.0f * 45.0f / 7.2f).epsilon(0.01));
		CHECK(grenade.is_thrown);
		CHECK_FALSE(m320.is_thrown);
		CHECK_FALSE(ak.is_thrown);
		CHECK(ak.strength(ai::CombatStrengthType::Infantry) > rpg.strength(ai::CombatStrengthType::Infantry));
		CHECK(ak.strength(ai::CombatStrengthType::HeavyArmour) == 0);
		CHECK(rpg.strength(ai::CombatStrengthType::HeavyArmour) > 0);

		core::Result<host::WeaponTemplates> derived = host::derive_weapon_templates(gl, vehicles);
		REQUIRE(derived.ok());
		CHECK(*derived == loaded);
		core::Result<host::WeaponTemplates> reread =
				host::read_weapon_templates(host::format_weapon_templates(loaded), "reread");
		REQUIRE(reread.ok());
		CHECK(*reread == loaded);

		const std::filesystem::path root = scratch_dir("ai-weapons");
		{
			core::Cache cache;
			core::CacheOptions co;
			co.root = root;
			co.guard = level->reader->write_guard();
			std::string detail;
			REQUIRE_MESSAGE(cache.open(std::move(co), &detail) == core::CacheStatus::Ok, detail);
			core::Sha256Digest install{};
			install.bytes[0] = 1;
			core::Sha256Digest other = install;
			other.bytes[0] = 2;
			const auto cached = [&](const core::Sha256Digest &p_install, std::string_view p_level) {
				core::Result<host::CachedWeaponTemplates> got =
						host::cached_weapon_templates(&cache, p_install, p_level, "ConquestSmall0", gl, vehicles);
				REQUIRE_MESSAGE(got.ok(), (got.ok() ? std::string() : got.error().message));
				return *got;
			};
			const host::CachedWeaponTemplates first = cached(install, "MP_007");
			const host::CachedWeaponTemplates again = cached(install, "MP_007");
			const host::CachedWeaponTemplates elsewhere = cached(other, "MP_007");
			const host::CachedWeaponTemplates level_two = cached(install, "MP_001");
			CHECK(first.outcome == core::CacheOutcome::Converted);
			CHECK(again.outcome == core::CacheOutcome::Hit);
			CHECK(elsewhere.outcome == core::CacheOutcome::Converted);
			CHECK(level_two.outcome == core::CacheOutcome::Converted);
			CHECK(first.templates == loaded);
			CHECK(again.templates == loaded);
			std::printf("weapon templates: %zu templates, %zu bytes; cache %s, %s\n", loaded.size(),
					host::format_weapon_templates(loaded).size(), core::cache_outcome_name(first.outcome),
					core::cache_outcome_name(again.outcome));
		}
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
	}

	TEST_CASE("weapon templates: MP_007 ConquestSmall0: each vehicle seat's battle strengths are the most of its "
			  "stance-0 weapons' rows per strength type, as AIObjectArmament::init takes its weapons' templates; the "
			  "jeeps' drivers are unarmed and their gunners armed, the tanks' drivers armed") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		const host::LevelVehicles &vehicles = *level->shared->vehicles;
		core::Result<host::VehicleSeatArms> arms = host::derive_seat_arms(*level->shared->gunplay, vehicles);
		REQUIRE_MESSAGE(arms.ok(), (arms.ok() ? std::string() : arms.error().message));
		REQUIRE(arms->size() == vehicles.kinds.size());
		core::Result<host::VehicleWeaponTemplates> weapons =
				host::derive_vehicle_weapon_templates(*level->shared->gunplay, vehicles);
		REQUIRE(weapons.ok());
		REQUIRE(weapons->size() == vehicles.kinds.size());
		for (size_t k = 0; k < vehicles.kinds.size(); ++k) {
			const host::LevelVehicleKind &kind = vehicles.kinds[k];
			for (size_t s = 0; s < kind.seats; ++s) {
				const host::SeatArms &a = (*arms)[k][s];
				float reach = 0.0f;
				for (size_t w = 0; w < (*weapons)[k].size(); ++w) {
					const std::optional<ai::WeaponTemplate> &t = (*weapons)[k][w];
					if (!t || size_t(kind.armament->weapons[w].seat) != s ||
							std::none_of(
									t->strengths.begin(), t->strengths.end(), [](int32_t p_s) { return p_s > 0; })) {
						continue;
					}
					CHECK(a.armed);
					CHECK(t->max_range <= a.max_range);
					CHECK(t->min_range >= a.min_range);
					reach = std::max(reach, t->max_range);
					for (size_t c = 0; c < ai::kCombatStrengthTypeCount; ++c) {
						CHECK(float(t->strengths[c]) <= a.strengths[c]);
					}
				}
				CHECK(reach == a.max_range);
			}
		}
		const size_t infantry = size_t(ai::CombatStrengthType::Infantry);
		const size_t heavy = size_t(ai::CombatStrengthType::HeavyArmour);
		size_t jeeps = 0, tanks = 0;
		for (size_t k = 0; k < vehicles.kinds.size(); ++k) {
			const host::LevelVehicleKind &kind = vehicles.kinds[k];
			const std::vector<host::SeatArms> &seats = (*arms)[k];
			REQUIRE(seats.size() == kind.seats);
			for (size_t s = 0; s < seats.size(); ++s) {
				const host::SeatArms &a = seats[s];
				std::printf("weapon templates: %s seat %zu: %s, strengths %.0f %.0f %.0f %.0f %.0f %.0f, range "
							"%.1f..%.1f m\n",
						kind.blueprint.c_str(), s, a.armed ? "armed" : "unarmed", double(a.strengths[0]),
						double(a.strengths[1]), double(a.strengths[2]), double(a.strengths[3]), double(a.strengths[4]),
						double(a.strengths[5]), double(a.min_range), double(a.max_range));
				CHECK(a.armed == (a.max_range > 0.0f));
				for (size_t w = 0;
						kind.armament != nullptr && w < kind.armament->weapons.size() && w < kind.weapon_defs.size();
						++w) {
					const uint16_t def = kind.weapon_defs[w];
					if (size_t(kind.armament->weapons[w].seat) == s && def < vehicles.weapons.size()) {
						std::printf("weapon templates: %s seat %zu weapon %s\n", kind.blueprint.c_str(), s,
								vehicles.weapons[def].variant.c_str());
					}
				}
			}
			if (host::land_jeep(*kind.model)) {
				++jeeps;
				CHECK_FALSE(seats[0].armed);
				CHECK(std::any_of(seats.begin(), seats.end(),
						[&](const host::SeatArms &p_a) { return p_a.armed && p_a.strengths[infantry] > 0.0f; }));
			}
			if (host::land_tracked(*kind.model)) {
				++tanks;
				CHECK(seats[0].armed);
				CHECK(seats[0].strengths[heavy] > 0.0f);
			}
		}
		CHECK(jeeps == 2u);
		CHECK(tanks == 2u);
	}

	TEST_CASE("weapon templates: MP_007 ConquestSmall0: a hit on a vehicle is rated as the server damages it, "
			  "through VehicleDamageSource under the weapon's def, variants included") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		namespace sw = sim::weapons;
		const host::GunplayLevel &gl = *level->shared->gunplay;
		core::Result<host::TemplateSource> source = host::template_source(gl, level->shared->vehicles.get());
		REQUIRE(source.ok());
		const sw::WeaponTable &t = *source->table;
		host::VehicleDamageSource server;
		server.configure(t, gl.defs);
		size_t own_property = 0, rated = 0;
		const auto check = [&](uint16_t p_def, const sw::WeaponSimDef &p_weapon) {
			const sw::ProjectileSimDef &p = p_weapon.projectile;
			if (p.kind == core::gameplay::ProjectileKind::None) {
				return;
			}
			const bool missile = p.kind == core::gameplay::ProjectileKind::Missile;
			sw::DamageEvent direct;
			direct.def = p_def;
			direct.kind = missile || p.explosion.present ? sw::DamageKind::Direct : sw::DamageKind::Bullet;
			direct.base = !sw::fires_round(p) ? 0.0f : missile ? p.direct_damage : p.start_damage;
			sw::DamageEvent blast;
			blast.def = p_def;
			blast.kind = sw::DamageKind::Blast;
			blast.base = p.explosion.blast_damage;
			own_property += p.property != t.defs[p_def].projectile.property ? 1u : 0u;
			for (const host::StrengthTarget &target : source->targets) {
				if (target.soldier) {
					continue;
				}
				const float hit = server.amount(direct, target.property) * float(std::max(p_weapon.pellets, 1)) +
						(p.explosion.present ? server.amount(blast, target.property) : 0.0f);
				CHECK_MESSAGE(host::hit_damage(*source, p_def, p_weapon, target) ==
								doctest::Approx(hit / target.armor).epsilon(0.001),
						p_weapon.variant);
				++rated;
			}
		};
		for (size_t d = 0; d < t.defs.size() && d < size_t(sw::kNoWeapon); ++d) {
			check(uint16_t(d), t.defs[d]);
			if (d < t.variants.size()) {
				for (const sw::WeaponSimDef &v : t.variants[d]) {
					check(uint16_t(d), v);
				}
			}
		}
		std::printf("weapon templates: %zu vehicle hits rated, %zu variants with a projectile property of their own\n",
				rated, own_property);
		CHECK(own_property > 0u);
	}

	TEST_CASE("weapon templates: MP_007 ConquestSmall0: choseWeapon over an engineer's kit picks the rifle at a "
			  "soldier and the RPG-7 at a tank or a jeep from the generated templates alone; the defibrillator, the "
			  "medkit and the repair tool are chosen by type") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		const host::WeaponTemplates &loaded = level->bots->ai_weapons;
		const std::array<std::string_view, 7> kit{ kAk, "weapons/m9/u_m9", kRpg,
			"weapons/gadgets/repairtool/u_repairtool", kGrenade, "weapons/knife/u_knife",
			"weapons/gadgets/medicbag/u_medkit" };
		const auto choices = [&](ai::CombatStrengthType p_type) {
			std::array<ai::WeaponChoice, 8> out{};
			for (size_t s = 0; s < kit.size(); ++s) {
				const uint16_t d = def_of(gl, kit[s]);
				out[s] = host::template_choice(
						named(loaded, kit[s]), p_type, host::weapon_type_of(gl, gl.kits.defib_def, d), 5);
			}
			out[7] = host::template_choice(named(loaded, "weapons/gadgets/defibrillator/u_defib"), p_type,
					host::weapon_type_of(gl, gl.kits.defib_def, def_of(gl, "weapons/gadgets/defibrillator/u_defib")),
					1);
			return out;
		};
		using ai::CombatStrengthType;
		const auto infantry = choices(CombatStrengthType::Infantry);
		const auto heavy = choices(CombatStrengthType::HeavyArmour);
		const auto light = choices(CombatStrengthType::LightArmour);
		CHECK(ai::chose_weapon(infantry, -1, 50.0f, false, false, false, false) == 0);
		CHECK(ai::chose_weapon(infantry, 0, 1.0f, false, false, false, false) == 0);
		CHECK(ai::chose_weapon(infantry, 5, 1.0f, false, false, false, false) == 0);
		CHECK(ai::chose_weapon(heavy, -1, 50.0f, false, false, false, false) == 2);
		CHECK(ai::chose_weapon(heavy, 0, 10.0f, false, false, false, false) == 4);
		CHECK(ai::chose_weapon(light, -1, 50.0f, false, false, false, false) == 2);
		CHECK(ai::chose_weapon(infantry, -1, 0.0f, false, false, true, false) == 7);
		CHECK(ai::chose_weapon(infantry, -1, 0.0f, false, true, false, false) == 6);
		CHECK(ai::chose_weapon(heavy, -1, 0.0f, false, true, false, false) == 3);
		std::array<ai::WeaponChoice, 8> empty = infantry;
		empty[0].ammo = 0;
		CHECK(ai::chose_weapon(empty, 0, 50.0f, false, false, false, false) == 1);
	}

	TEST_CASE("weapon templates: MP_007 ConquestSmall0: a hand-written Weapons/*.ai template beside the AI scripts "
			  "replaces the generated one of its name through load_bot_ai; the rest stay generated") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		const host::WeaponTemplates &generated = level->bots->ai_weapons;
		const std::filesystem::path shipped = OPENBF3_AI_DIR;
		const std::filesystem::path root = scratch_dir("ai-weapons-hand");
		std::filesystem::create_directories(root / ai::kWeaponTemplatesDir);
		std::filesystem::copy_file(shipped / ai::kAiDefaultScript, root / ai::kAiDefaultScript);
		std::filesystem::copy_file(shipped / ai::kAiBehavioursScript, root / ai::kAiBehavioursScript);
		std::ofstream(root / ai::kWeaponTemplatesDir / "rpg7.ai", std::ios::binary)
				<< "weaponTemplate.create " << kRpg << "\nweaponTemplate.minRange 5\n"
				<< "weaponTemplate.setStrength HeavyArmour 9\n";
		host::TdmBotConfig config;
		const core::Status st = host::load_bot_ai(root, "MP_007", level->bots->ai_areas, config, generated);
		REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
		const ai::WeaponTemplate &rpg = named(config.weapon_templates, kRpg);
		CHECK(rpg.strengths == Strengths{ 0, 0, 9, 0, 0, 0 });
		CHECK(rpg.min_range == 5.0f);
		CHECK(rpg.max_range == 0.0f);
		CHECK(named(config.weapon_templates, kAk) == named(generated, kAk));
		CHECK(config.weapon_templates.size() == generated.size());

		host::TdmBotConfig none;
		std::filesystem::remove_all(root / ai::kWeaponTemplatesDir);
		REQUIRE(host::load_bot_ai(root, "MP_007", level->bots->ai_areas, none, generated).ok());
		CHECK(none.weapon_templates == generated);
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
	}

	TEST_CASE("weapon templates: MP_007 ConquestSmall0: the bots' per-def table takes a config's template by name in "
			  "any case, generates the missing ones, and maps each hull material to its kind's class") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		const host::LevelVehicles *vehicles = level->shared->vehicles.get();
		const host::WeaponTemplates &loaded = level->bots->ai_weapons;
		core::Result<std::shared_ptr<const sim::weapons::WeaponTable>> table =
				host::make_match_table(gl, sim::weapons::Mechanics{}, false, false);
		REQUIRE(table.ok());
		uint16_t ak = sim::weapons::kNoWeapon, rpg = sim::weapons::kNoWeapon;
		for (size_t d = 0; d < (*table)->defs.size(); ++d) {
			ak = (*table)->defs[d].variant == kAk ? uint16_t(d) : ak;
			rpg = (*table)->defs[d].variant == kRpg ? uint16_t(d) : rpg;
		}
		REQUIRE(ak != sim::weapons::kNoWeapon);
		REQUIRE(rpg != sim::weapons::kNoWeapon);

		host::WeaponTemplates hand = loaded;
		ai::WeaponTemplate unarmed = named(loaded, kRpg);
		unarmed.strengths[size_t(ai::CombatStrengthType::HeavyArmour)] = 0;
		hand.erase(hand.find(kRpg));
		hand.emplace("WEAPONS/RPG7/U_RPG7", unarmed);
		core::Result<std::shared_ptr<const host::BotWeaponTemplates>> by_hand =
				host::BotWeaponTemplates::create(**table, gl, hand, vehicles);
		REQUIRE(by_hand.ok());
		CHECK((*by_hand)->of(rpg, 0) == unarmed);
		CHECK((*by_hand)->of(ak, 0) == named(loaded, kAk));

		core::Result<std::shared_ptr<const host::BotWeaponTemplates>> generated =
				host::BotWeaponTemplates::create(**table, gl, {}, vehicles);
		REQUIRE(generated.ok());
		CHECK((*generated)->of(rpg, 0) == named(loaded, kRpg));
		CHECK((*generated)->of(ak, 0) == named(loaded, kAk));
		CHECK((*generated)->of(sim::weapons::kNoWeapon, 0) == ai::WeaponTemplate{});
		for (const host::LevelVehicleKind &k : vehicles->kinds) {
			const sim::weapons::SurfacePair pair = gl.materials->pair_of(k.material);
			REQUIRE(pair.resolved);
			CHECK((*generated)->vehicle_type(pair.property) == host::vehicle_strength_type(k));
		}
	}

	TEST_CASE("weapon templates: MP_007 ConquestSmall0: the cached templates hold each vehicle seat weapon's own "
			  "template under its vehicle and weapon, and the bots' seat weapons are read from them") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		const host::LevelVehicles &vehicles = *level->shared->vehicles;
		const host::WeaponTemplates &loaded = level->bots->ai_weapons;
		core::Result<host::VehicleWeaponTemplates> derived = host::derive_vehicle_weapon_templates(gl, vehicles);
		REQUIRE(derived.ok());
		core::Result<std::shared_ptr<const sim::weapons::WeaponTable>> table =
				host::make_match_table(gl, sim::weapons::Mechanics{}, false, false);
		REQUIRE(table.ok());
		core::Result<std::shared_ptr<const host::BotWeaponTemplates>> cached =
				host::BotWeaponTemplates::create(**table, gl, loaded, &vehicles);
		REQUIRE(cached.ok());
		host::WeaponTemplates tampered = loaded;
		size_t named = 0;
		for (size_t k = 0; k < derived->size(); ++k) {
			for (size_t w = 0; w < (*derived)[k].size(); ++w) {
				const std::string name = host::vehicle_weapon_template_name(vehicles.kinds[k].blueprint, w);
				CAPTURE(name);
				const auto found = loaded.find(name);
				const std::optional<ai::WeaponTemplate> &want = (*derived)[k][w];
				CHECK((found != loaded.end()) == want.has_value());
				if (!want || found == loaded.end()) {
					CHECK((*cached)->seat_weapon(uint16_t(k), w) == nullptr);
					continue;
				}
				++named;
				CHECK(found->second == *want);
				REQUIRE((*cached)->seat_weapon(uint16_t(k), w) != nullptr);
				CHECK(*(*cached)->seat_weapon(uint16_t(k), w) == *want);
				tampered[name].max_range = want->max_range + 1.0f;
			}
		}
		CHECK(named > 0u);
		core::Result<std::shared_ptr<const host::BotWeaponTemplates>> read =
				host::BotWeaponTemplates::create(**table, gl, tampered, &vehicles);
		REQUIRE(read.ok());
		for (size_t k = 0; k < derived->size(); ++k) {
			for (size_t w = 0; w < (*derived)[k].size(); ++w) {
				if ((*derived)[k][w]) {
					REQUIRE((*read)->seat_weapon(uint16_t(k), w) != nullptr);
					CHECK((*read)->seat_weapon(uint16_t(k), w)->max_range == (*derived)[k][w]->max_range + 1.0f);
				}
			}
		}
	}

	TEST_CASE("weapon templates: MP_007 ConquestSmall0: a bot fires at a vehicle only what it can fire (a gun, a "
			  "launcher, the C4) and at a soldier a gun or launcher; a thrown grenade or another pack is left out, "
			  "so an engineer 25 m from a jeep takes the RPG-7, not a grenade rated higher") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		const host::WeaponTemplates &loaded = level->bots->ai_weapons;
		const auto fires = [&](std::string_view p_variant, bool p_vehicle) {
			return host::fires_at(gl, def_of(gl, p_variant), named(loaded, p_variant), p_vehicle);
		};
		for (const bool vehicle : { false, true }) {
			CHECK(fires(kAk, vehicle));
			CHECK(fires(kRpg, vehicle));
			CHECK(fires(kM320, vehicle));
			CHECK_FALSE(fires(kGrenade, vehicle));
			CHECK_FALSE(fires("weapons/gadgets/claymore/u_claymore", vehicle));
			CHECK_FALSE(fires("weapons/gadgets/m15/u_m15", vehicle));
			CHECK_FALSE(fires("weapons/gadgets/medicbag/u_medkit", vehicle));
		}
		CHECK(fires(kC4, true));
		CHECK_FALSE(fires(kC4, false));

		const std::array<std::string_view, 3> kit{ kAk, kRpg, kGrenade };
		std::array<ai::WeaponChoice, 3> rated{}, fired{};
		for (size_t s = 0; s < kit.size(); ++s) {
			const uint16_t d = def_of(gl, kit[s]);
			rated[s] = host::template_choice(named(loaded, kit[s]), ai::CombatStrengthType::LightArmour,
					host::weapon_type_of(gl, gl.kits.defib_def, d), 3);
		}
		// WHY: BF2's relations rate the RPG above the grenade against light armour, so the grenade is raised past it
		// to show that fires_at, not the rating, keeps a thrown weapon off a vehicle.
		rated[2].strength = rated[1].strength + 1;
		for (size_t s = 0; s < kit.size(); ++s) {
			fired[s] = rated[s];
			fired[s].strength =
					host::fires_at(gl, def_of(gl, kit[s]), named(loaded, kit[s]), true) ? rated[s].strength : 0;
		}
		CHECK(ai::chose_weapon(rated, -1, 25.0f, false, false, false, false) == 2);
		CHECK(ai::chose_weapon(fired, -1, 25.0f, false, false, false, false) == 1);
	}

	TEST_CASE("weapon templates: MP_007 ConquestSmall0 and ConquestLarge0: a crew seat's basic strength is its hull's "
			  "times the seat-to-hull relation of the hull's strength type, the hull seat's its hull's") {
		CHECK(host::seat_basic_relation(ai::CombatStrengthType::LightArmour) == doctest::Approx(0.75893f));
		CHECK(host::seat_basic_relation(ai::CombatStrengthType::HeavyArmour) == doctest::Approx(0.38333f));
		for (tt::TdmLevel *level : { tt::load_conquest_bots_level_once(), tt::load_conquest_large_bots_level_once() }) {
			if (level == nullptr) {
				return;
			}
			const float soldier = level->shared->gunplay->max_health;
			for (const host::LevelVehicleKind &kind : level->shared->vehicles->kinds) {
				const float hull = host::vehicle_basic_strength(kind, soldier);
				const float relation = host::seat_basic_relation(host::vehicle_strength_type(kind));
				std::printf("basic strengths: %s: %s hull %.3f, crew seat %.3f (%u seats)\n",
						level->bots->mode.c_str(), kind.blueprint.c_str(), double(hull),
						double(host::seat_basic_strength(kind, 1, soldier)), unsigned(kind.seats));
				CHECK(hull > 0.0f);
				CHECK(host::seat_basic_strength(kind, 0, soldier) == hull);
				for (size_t k = 1; k < kind.seats; ++k) {
					CHECK(host::seat_basic_strength(kind, k, soldier) == doctest::Approx(hull * relation));
					CHECK(host::seat_basic_strength(kind, k, soldier) < hull);
				}
			}
		}
	}

	TEST_CASE("weapon templates: MP_007 ConquestSmall0 and ConquestLarge0: the strength table: every weapon's row is "
			  "its BF2 counterpart class's relation in rifles against infantry, a rifle rates the soldier's top "
			  "speed, and only the main guns' driver seats rate as BF2's MBT driver with its coaxial MG") {
		using host::StrengthClass;
		using Type = ai::CombatStrengthType;
		const auto relation = [](StrengthClass p_class, Type p_type) {
			return host::strength_relation(p_class)[size_t(p_type)];
		};
		const struct {
			StrengthClass type;
			Type target;
			float rifles;
		} kStated[] = {
			{ StrengthClass::Rifle, Type::Infantry, 1.0f },
			{ StrengthClass::Rifle, Type::LightArmour, 0.2f },
			{ StrengthClass::Lmg, Type::Infantry, 1.4f },
			{ StrengthClass::Sniper, Type::Infantry, 1.2f },
			{ StrengthClass::AtLauncher, Type::Infantry, 0.0f },
			{ StrengthClass::AtLauncher, Type::LightArmour, 1.6f },
			{ StrengthClass::AtLauncher, Type::HeavyArmour, 0.8f },
			{ StrengthClass::TankCannon, Type::Infantry, 0.4f },
			{ StrengthClass::TankCannon, Type::LightArmour, 1.4f },
			{ StrengthClass::TankCannon, Type::HeavyArmour, 0.4f },
			{ StrengthClass::HeavyMachineGun, Type::Infantry, 2.6f },
			{ StrengthClass::HeavyMachineGun, Type::LightArmour, 1.2f },
			{ StrengthClass::HeavyMachineGun, Type::HeavyArmour, 0.0f },
			{ StrengthClass::CoaxialMachineGun, Type::Infantry, 2.4f },
		};
		for (const auto &s : kStated) {
			CHECK_MESSAGE(relation(s.type, s.target) == doctest::Approx(s.rifles), host::strength_class_name(s.type));
		}
		CHECK(relation(StrengthClass::HeavyMachineGun, Type::Infantry) >
				relation(StrengthClass::CoaxialMachineGun, Type::Infantry));
		CHECK(relation(StrengthClass::CoaxialMachineGun, Type::Infantry) >
				relation(StrengthClass::Lmg, Type::Infantry));
		CHECK(relation(StrengthClass::Rifle, Type::Infantry) > relation(StrengthClass::TankCannon, Type::Infantry));

		for (tt::TdmLevel *level : { tt::load_conquest_bots_level_once(), tt::load_conquest_large_bots_level_once() }) {
			if (level == nullptr) {
				return;
			}
			const host::GunplayLevel &gl = *level->shared->gunplay;
			const host::LevelVehicles &lv = *level->shared->vehicles;
			const host::WeaponTemplates &loaded = level->bots->ai_weapons;
			const float rifle = host::rifle_strength(gl);
			std::printf("strength table: %s: a rifle against infantry rates %.3f, the soldier's run speed %.3f m/s\n",
					level->bots->mode.c_str(), double(rifle), double(sim::run_speed(level->shared->motor)));
			CHECK(rifle > 0.0f);
			CHECK(rifle == doctest::Approx(sim::run_speed(level->shared->motor)));
			core::Result<std::shared_ptr<const sim::weapons::WeaponTable>> table =
					host::make_match_table(gl, sim::weapons::Mechanics{}, false, false);
			REQUIRE(table.ok());
			std::map<std::string, StrengthClass> classes;
			for (size_t d = 0; d < (*table)->defs.size(); ++d) {
				const auto add = [&](const sim::weapons::WeaponSimDef &p_weapon) {
					classes.emplace(
							p_weapon.variant, host::soldier_strength_class(gl, uint16_t(d), p_weapon, lv.kinds));
				};
				add((*table)->defs[d]);
				for (size_t v = 0; d < (*table)->variants.size() && v < (*table)->variants[d].size(); ++v) {
					add((*table)->variants[d][v]);
				}
			}
			for (const auto &[variant, type] : classes) {
				const ai::WeaponTemplate &t = named(loaded, variant);
				const host::StrengthRelation &r = host::strength_relation(type);
				const Strengths &s = t.strengths;
				std::printf("strength table: %s: %s %s: %d %d %d %d %d %d\n", level->bots->mode.c_str(),
						variant.c_str(), host::strength_class_name(type), s[0], s[1], s[2], s[3], s[4], s[5]);
				for (size_t c = 0; c < s.size(); ++c) {
					CHECK_MESSAGE(std::fabs(float(s[c]) - r[c] * rifle) <= 0.5f, variant);
				}
			}
			for (const auto &team : gl.kits.loadouts) {
				for (const host::KitLoadout &kit : team) {
					const auto class_of = [&](size_t p_slot) {
						const uint16_t d = kit.defs[p_slot];
						REQUIRE(d < gl.defs.size());
						return classes.at(gl.defs[d].variant);
					};
					const host::KitRole role = host::KitRole(kit.kit);
					const StrengthClass primary = role == host::KitRole::Support ? StrengthClass::Lmg
							: role == host::KitRole::Recon						 ? StrengthClass::Sniper
																				 : StrengthClass::Rifle;
					CHECK(class_of(size_t(core::gameplay::WeaponSlot::Primary)) == primary);
					CHECK(class_of(size_t(core::gameplay::WeaponSlot::Sidearm)) == StrengthClass::Pistol);
					CHECK(class_of(size_t(core::gameplay::WeaponSlot::Grenade)) == StrengthClass::HandGrenade);
					CHECK(class_of(size_t(core::gameplay::WeaponSlot::Knife)) == StrengthClass::Knife);
				}
			}
			core::Result<host::VehicleWeaponClasses> seat_classes = host::vehicle_weapon_classes(gl, lv);
			REQUIRE(seat_classes.ok());
			core::Result<host::VehicleSeatArms> arms = host::derive_seat_arms(gl, lv);
			REQUIRE(arms.ok());
			core::Result<host::VehicleWeaponTemplates> weapons = host::derive_vehicle_weapon_templates(gl, lv);
			REQUIRE(weapons.ok());
			size_t drivers = 0, tanks = 0;
			for (size_t k = 0; k < lv.kinds.size(); ++k) {
				const host::LevelVehicleKind &kind = lv.kinds[k];
				const bool tank = kind.minimap_icon == "UIHudIcon_Tank";
				tanks += tank ? 1u : 0u;
				for (size_t w = 0; w < (*seat_classes)[k].size(); ++w) {
					std::printf("strength table: %s: %s seat %u weapon %zu %s\n", level->bots->mode.c_str(),
							kind.blueprint.c_str(), unsigned(kind.armament->weapons[w].seat), w,
							host::strength_class_name((*seat_classes)[k][w]));
				}
				for (size_t s = 0; s < kind.seats; ++s) {
					const StrengthClass extra = host::unlocked_stance_class(kind, s, (*seat_classes)[k]);
					if (extra == StrengthClass::None) {
						continue;
					}
					++drivers;
					CHECK(tank);
					CHECK(s == 0u);
					CHECK(extra == StrengthClass::CoaxialMachineGun);
					const float infantry = (*arms)[k][s].strengths[size_t(Type::Infantry)];
					CHECK(std::fabs(infantry - relation(StrengthClass::CoaxialMachineGun, Type::Infantry) * rifle) <=
							0.5f);
					for (size_t w = 0; w < (*weapons)[k].size(); ++w) {
						if ((*weapons)[k][w] && size_t(kind.armament->weapons[w].seat) == s) {
							const float own = float((*weapons)[k][w]->strength(Type::Infantry));
							CHECK(std::fabs(own - relation(StrengthClass::TankCannon, Type::Infantry) * rifle) <= 0.5f);
						}
					}
					std::printf("strength table: %s: %s seat %zu rates as BF2's MBT driver: Infantry %.0f\n",
							level->bots->mode.c_str(), kind.blueprint.c_str(), s, double(infantry));
				}
			}
			CHECK(tanks == 2u);
			CHECK(drivers == tanks);
		}
	}
	TEST_CASE(
			"strategic strengths: MP_007 ConquestSmall0 and ConquestLarge0: each kit relates as the mean of the BF2 "
			"kits whose weapon classes it carries, a hull as BF2's wheeled or tracked hull, a crew seat as a soldier, "
			"all times the smallest whole scale") {
		using host::StrengthClass;
		const struct {
			const char *kit;
			float attack, defence;
		} kStated[] = { { "assault", 2.0f, 3.0f }, { "medic", 1.0f, 2.0f }, { "support", 2.0f, 3.0f },
			{ "engineer", 1.0f, 2.0f }, { "anti-tank", 2.0f, 2.0f }, { "sniper", 2.0f, 1.0f },
			{ "special-forces", 2.0f, 2.0f } };
		const std::span<const host::Bf2KitRelation> bf2 = host::bf2_kit_relations();
		REQUIRE(bf2.size() == std::size(kStated));
		for (size_t i = 0; i < bf2.size(); ++i) {
			CHECK(std::string(bf2[i].name) == kStated[i].kit);
			CHECK(bf2[i].relation[0] == doctest::Approx(kStated[i].attack));
			CHECK(bf2[i].relation[1] == doctest::Approx(kStated[i].defence));
		}
		CHECK(host::soldier_strategic_relation() == host::StrategicRelation{ 1.0f, 1.0f });
		CHECK(host::wheeled_hull_strategic_relation() == host::StrategicRelation{ 1.0f, 0.0f });
		CHECK(host::tracked_hull_strategic_relation() == host::StrategicRelation{ 3.0f, 3.0f });
		CHECK(host::crew_seat_strategic_relation() == host::StrategicRelation{ 1.0f, 1.0f });
		uint8_t matches = 0;
		const StrengthClass medic_and_assault[] = { StrengthClass::Rifle, StrengthClass::GrenadeLauncher,
			StrengthClass::Medkit };
		const host::StrategicRelation merged = host::kit_strategic_relation(medic_and_assault, matches);
		CHECK(matches == 2u);
		CHECK(merged[0] == doctest::Approx(1.5f));
		CHECK(merged[1] == doctest::Approx(2.5f));
		const StrengthClass plain[] = { StrengthClass::Rifle, StrengthClass::Pistol };
		CHECK(host::kit_strategic_relation(plain, matches) == host::soldier_strategic_relation());
		CHECK(matches == 0u);

		for (tt::TdmLevel *level : { tt::load_conquest_bots_level_once(), tt::load_conquest_large_bots_level_once() }) {
			if (level == nullptr) {
				return;
			}
			const host::GunplayLevel &gl = *level->shared->gunplay;
			const host::LevelVehicles &lv = *level->shared->vehicles;
			core::Result<std::shared_ptr<const sim::weapons::WeaponTable>> table =
					host::make_match_table(gl, sim::weapons::Mechanics{}, false, false);
			REQUIRE(table.ok());
			const host::StrategicStrengths s = host::derive_strategic_strengths(**table, gl, lv.kinds);
			std::printf("strategic strengths: %s:\n%s", level->bots->mode.c_str(),
					host::format_strategic_strengths(s).c_str());
			REQUIRE(s.scale > 0);
			const auto check_row = [&](const host::StrategicRow &p_row, const host::StrategicRelation &p_relation) {
				for (size_t i = 0; i < p_row.size(); ++i) {
					CHECK(float(p_row[i]) == doctest::Approx(p_relation[i] * float(s.scale)));
				}
			};
			for (int smaller = 1; smaller < s.scale; ++smaller) {
				bool all_whole = true;
				for (const host::StrategicRelation &r : s.kit_relations) {
					for (const float v : r) {
						all_whole = all_whole && std::fabs(v * float(smaller) - std::round(v * float(smaller))) < 1e-4f;
					}
				}
				CHECK_FALSE(all_whole);
			}
			for (uint8_t k = 0; k < host::kKitCount; ++k) {
				CHECK(s.kit_matches[k] >= 1u);
				check_row(s.kits[k], s.kit_relations[k]);
			}
			const host::StrategicRelation &assault = s.kit_relations[uint8_t(host::KitRole::Assault)];
			CHECK(assault[0] == doctest::Approx(1.5f));
			CHECK(assault[1] == doctest::Approx(2.5f));
			check_row(s.soldier, host::soldier_strategic_relation());
			check_row(s.wheeled_hull, host::wheeled_hull_strategic_relation());
			check_row(s.tracked_hull, host::tracked_hull_strategic_relation());
			check_row(s.crew_seat, host::crew_seat_strategic_relation());
			for (const host::LevelVehicleKind &kind : lv.kinds) {
				const bool tracked = kind.model != nullptr && host::land_tracked(*kind.model);
				std::printf("strategic strengths: %s: %s seat 0 %d %d\n", level->bots->mode.c_str(),
						kind.blueprint.c_str(), s.seat(kind, 0)[0], s.seat(kind, 0)[1]);
				CHECK(s.seat(kind, 0) == (tracked ? s.tracked_hull : s.wheeled_hull));
				if (kind.seats > 1) {
					CHECK(s.seat(kind, 1) == s.crew_seat);
				}
			}
		}
	}
}
