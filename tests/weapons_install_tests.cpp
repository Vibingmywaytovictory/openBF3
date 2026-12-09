#include "weapons_install_support.h"

#include "bf3/core/gameplay/kit_def.h"
#include "bf3/core/gameplay/weapon_blob.h"
#include "bf3/core/util/text.h"
#include "bf3/sim/weapons/damage.h"
#include "bf3/sim/weapons/melee.h"
#include "bf3/sim_harness/weapon_install_checks.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace bf3;
using namespace bf3::sim;
using namespace bf3::sim::weapons;
using namespace bf3::test::weapons;

namespace {

constexpr std::string_view kFuzzVariants[] = { "weapons/m16a4/u_m16a4", "weapons/remington870/u_870", "weapons/m67/u_m67", "weapons/rpg7/u_rpg7" };

std::vector<uint8_t> mutate(const std::vector<uint8_t> &p_blob, std::mt19937 &r_rng) {
	std::vector<uint8_t> b = p_blob;
	if (b.empty()) {
		return b;
	}
	const uint32_t kind = r_rng() % 8;
	const int edits = 1 + int(r_rng() % 12);
	for (int e = 0; e < edits; ++e) {
		const size_t at = r_rng() % b.size();
		switch (kind) {
			case 0:
			case 1:
			case 2:
				b[at] ^= uint8_t(1u << (r_rng() % 8));
				break;
			case 3:
				b[at] = uint8_t(r_rng());
				break;
			case 4:
				b[at] = (r_rng() & 1) ? 0xFF : 0x7F;
				break;
			case 5: {
				const size_t from = r_rng() % b.size();
				const size_t n = std::min<size_t>(1 + r_rng() % 16, std::min(b.size() - at, b.size() - from));
				std::copy_n(p_blob.begin() + std::ptrdiff_t(from), n, b.begin() + std::ptrdiff_t(at));
				break;
			}
			default:
				b[at] ^= uint8_t(r_rng());
				break;
		}
	}
	if (kind == 6 && b.size() > 1) {
		b.resize(r_rng() % b.size());
	}
	return b;
}

struct FuzzTally {
	size_t mutants = 0, decoded = 0, accepted = 0, ran = 0, violations = 0, refused_shots = 0, dropped = 0;
	std::string first_violation;
};

void fuzz_blob(const core::gameplay::WeaponDef &p_def, const SurfaceMaterialTable &p_materials, const std::shared_ptr<const SurfaceMaterialTable> &p_shared,
		size_t p_count, uint32_t p_seed, const CollisionWorld &p_world, const HitTargetProvider &p_targets, FuzzTally &r_tally) {
	const std::vector<uint8_t> blob = core::gameplay::encode_weapon_def(p_def);
	REQUIRE(core::gameplay::decode_weapon_def(blob).ok());
	std::mt19937 rng(p_seed);
	for (size_t i = 0; i < p_count; ++i) {
		const std::vector<uint8_t> m = mutate(blob, rng);
		++r_tally.mutants;
		core::Result<core::gameplay::WeaponDef> d = core::gameplay::decode_weapon_def(m);
		if (!d) {
			continue;
		}
		++r_tally.decoded;
		core::Result<WeaponSimDef> sd = make_weapon_sim_def(*d, p_materials);
		if (!sd) {
			continue;
		}
		++r_tally.accepted;
		auto table = std::make_shared<WeaponTable>();
		table->defs.push_back(std::move(*sd));
		table->materials = p_shared;
		table->hash = weapon_table_hash(*table);
		const RandomRun r = random_run(table, 0, 0, p_seed + uint32_t(i), p_world, p_targets);
		++r_tally.ran;
		r_tally.violations += r.violations;
		r_tally.refused_shots += r.refused;
		r_tally.dropped += r.dropped;
		if (r_tally.first_violation.empty() && !r.first_violation.empty()) {
			r_tally.first_violation = r.first_violation;
		}
	}
}

}

TEST_SUITE("weapons") {
	TEST_CASE("sim.weapons: MP_Subway grid pairs, surface materials, zone properties") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		const InstallWeapons &iw = w->weapons;
		CHECK(iw.grid_pairs.size() == 32'400);
		size_t resolved = 0, index_ok = 0, penetrable = 0;
		for (size_t i = 0; i < iw.grid_pairs.size(); ++i) {
			const core::gameplay::MaterialPairRef &p = iw.grid_pairs[i];
			resolved += p.resolved ? 1 : 0;
			index_ok += (p.flags_and_index & core::level::kMaterialPairMask) == i ? 1 : 0;
			penetrable += p.penetrable() ? 1 : 0;
		}
		std::printf("grid pairs: %zu, resolved %zu, index = low 24 bits %zu, penetrable %zu\n", iw.grid_pairs.size(), resolved, index_ok, penetrable);
		CHECK(resolved == iw.grid_pairs.size());
		CHECK(index_ok == iw.grid_pairs.size());
		CHECK(penetrable == 1'800);
		const SurfaceMaterialTable &mt = *iw.materials;
		CHECK(mt.has_grid());
		CHECK(mt.grid_pair_count() == 32'400);
		CHECK(mt.zone_property(HitZone::Head) == 65);
		CHECK(mt.zone_property(HitZone::Body) == 66);
		CHECK(mt.zone_property(HitZone::Chest) == 158);
		CHECK(mt.zone_property(HitZone::Legs) == 91);
		CHECK(iw.capsules.size() == 13);
		CHECK(iw.max_health == 100.0f);
		CHECK(iw.stand_eye_height == doctest::Approx(1.6f));
		CHECK(iw.sprint_recover_seconds == doctest::Approx(0.12f));

		const core::Result<WeaponCheckInputs> in = install_weapon_check_inputs(iw);
		REQUIRE_MESSAGE(in.ok(), (in.ok() ? std::string() : in.error().message));
		for (const WeaponSimDef &d : in->table->defs) {
			std::printf("  %-36s property %3u never_penetrate %d zones %.2f %.2f %.2f %.2f, explosion zones %.2f %.2f %.2f %.2f (%s)\n", d.variant.c_str(),
					unsigned(d.projectile.property), d.projectile.never_penetrate_any ? 1 : 0, double(d.projectile.zone[0].protection_multiplier),
					double(d.projectile.zone[1].protection_multiplier), double(d.projectile.zone[2].protection_multiplier),
					double(d.projectile.zone[3].protection_multiplier), double(d.projectile.explosion.zone_multiplier[0]),
					double(d.projectile.explosion.zone_multiplier[1]), double(d.projectile.explosion.zone_multiplier[2]),
					double(d.projectile.explosion.zone_multiplier[3]), d.projectile.explosion.zone_multiplier_from_data ? "data" : "default");
			for (const auto &z : d.projectile.zone) {
				CHECK(z.present);
			}
		}
		check_install_unchanged(*w);
	}

	TEST_CASE("sim.weapons: every Metro soup material value resolves to a grid pair") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		const core::Result<core::level::LevelCollision> c = core::level::load_level_collision(w->install, "MP_Subway", "TeamDeathMatch0");
		REQUIRE_MESSAGE(c.ok(), (c.ok() ? std::string() : c.error().message));
		const SurfaceMaterialTable &mt = *w->weapons.materials;
		size_t triangles = 0, unresolved = 0, terrain = 0, terrain_unresolved = 0;
		std::set<uint32_t> values, bad;
		for (const core::level::SoupTile &tile : c->soup.tiles) {
			for (const core::level::SoupTriangle &t : tile.triangles) {
				++triangles;
				values.insert(t.material);
				const bool is_terrain = (t.flags & core::level::kSoupTerrain) != 0;
				terrain += is_terrain ? 1 : 0;
				if (!mt.static_pair(t.material).resolved) {
					++unresolved;
					terrain_unresolved += is_terrain ? 1 : 0;
					bad.insert(t.material);
				}
			}
		}
		std::printf("Metro soup: %zu triangles (%zu terrain), %zu distinct material values, %zu triangles unresolved (%zu terrain), %zu distinct unresolved\n",
				triangles, terrain, values.size(), unresolved, terrain_unresolved, bad.size());
		for (const uint32_t v : bad) {
			std::printf("  unresolved material value 0x%08x\n", v);
			if (std::distance(bad.begin(), bad.find(v)) >= 16) {
				break;
			}
		}
		CHECK(triangles == c->soup.triangles);
		CHECK(unresolved == 0);
		check_install_unchanged(*w);
	}

	TEST_CASE("sim.weapons: the oracle rows on defs resolved from MP_Subway (W1 W2 W3 W5 W6 W9)") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		const core::Result<WeaponCheckInputs> in = install_weapon_check_inputs(w->weapons);
		REQUIRE_MESSAGE(in.ok(), (in.ok() ? std::string() : in.error().message));
		const std::vector<WeaponCheckRow> rows = run_weapon_checks(*in);
		std::printf("%s", format_weapon_checks(rows).c_str());
		size_t gated = 0;
		for (const WeaponCheckRow &r : rows) {
			CHECK_MESSAGE(r.pass, r.gate << " " << r.name << ": " << r.measured << " (" << r.threshold << ")");
			gated += r.reported ? 0 : 1;
		}
		CHECK(gated >= 30);
		check_install_unchanged(*w);
	}

	TEST_CASE("sim.weapons: W4 the generated table of every infantry weapon") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		const W4Table t = build_w4_table(w->weapons);
		std::printf("W4: %zu variants, %zu qualifying, %zu rows, %zu errors, %.2f s\n", t.variants, t.qualifying, t.rows.size(), t.errors, t.seconds);
		for (const W4Row &r : t.rows) {
			if (!r.error.empty()) {
				std::printf("  error %s: %s\n", r.variant.c_str(), r.error.c_str());
			}
			if (r.variant == "weapons/m16a4/u_m16a4" || r.variant == "weapons/model98b/u_m98b" || r.variant == "weapons/remington870/u_870") {
				std::printf("  %s: %.1f RPM, stk chest 0 m %d, 50 m %d, 100 m %d; head %d / %d / %d\n", r.variant.c_str(), r.rpm, r.shots_to_kill[0][2],
						r.shots_to_kill[3][2], r.shots_to_kill[5][2], r.shots_to_kill[0][0], r.shots_to_kill[3][0], r.shots_to_kill[5][0]);
			}
		}
		CHECK(t.variants == 172);
		CHECK(t.qualifying == 119);
		CHECK(t.rows.size() == 119);
		CHECK(t.errors == 0);
		const std::string tsv = format_w4_tsv(t);
		CHECK(size_t(std::count(tsv.begin(), tsv.end(), '\n')) == t.rows.size() + 1);
		check_install_unchanged(*w);
	}

	TEST_CASE("sim.weapons: accessory modifiers give variant sim defs that differ from the plain ones by exactly the "
			  "modifier fields") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		const core::EbxResolver &db = *w->weapons.catalog->sources().level;
		const core::Result<core::gameplay::UnlockProgression> progression = core::gameplay::read_unlock_progression(db);
		REQUIRE(progression.ok());
		struct Pick {
			std::string weapon;
			std::vector<std::string> accessories;
			std::vector<std::string> fields;
		};
		const std::vector<Pick> picks{
			{ "weapons/m16a4/u_m16a4", { "weapons/m16a4/u_m16a4_heavybarrel", "weapons/m16a4/u_m16a4_foregrip" },
					{ "sway", "projectile damage", "projectile suppression" } },
			{ "weapons/m27iar/u_m27iar", { "weapons/m27iar/u_m27iar_extendedmag" },
					{ "magazine_capacity", "magazines" } },
			{ "weapons/sv98/u_sv98", { "weapons/sv98/u_sv98_bipod" }, { "supported shooting", "conditional" } },
		};
		for (const Pick &p : picks) {
			CAPTURE(p.weapon);
			const core::Result<core::gameplay::WeaponDef> plain_def = w->weapons.catalog->resolve(p.weapon);
			REQUIRE(plain_def.ok());
			const core::Result<WeaponSimDef> plain = make_weapon_sim_def(*plain_def, *w->weapons.materials);
			REQUIRE(plain.ok());
			const core::Result<std::vector<core::gameplay::KitSlot>> parts_read =
					core::gameplay::read_weapon_customization(db, p.weapon, *progression);
			REQUIRE(parts_read.ok());
			std::vector<WeaponVariantPart> parts;
			std::vector<size_t> options;
			std::vector<std::string> active;
			for (const core::gameplay::KitSlot &slot : *parts_read) {
				WeaponVariantPart part;
				for (const core::gameplay::KitUnlock &u : slot.unlocks) {
					std::string name = core::to_lower_ascii(u.unlock);
					if (part.base == kNoVariantOption && name.starts_with(core::gameplay::kNoAccessoryUnlockPrefix)) {
						part.base = part.unlocks.size();
					}
					part.unlocks.push_back(std::move(name));
				}
				size_t option = part.base;
				for (size_t i = 0; i < part.unlocks.size(); ++i) {
					if (std::find(p.accessories.begin(), p.accessories.end(), part.unlocks[i]) != p.accessories.end()) {
						option = i;
					}
				}
				if (option != kNoVariantOption) {
					active.push_back(part.unlocks[option]);
				}
				options.push_back(option);
				parts.push_back(std::move(part));
			}
			for (const std::string &a : p.accessories) {
				CHECK(std::find(active.begin(), active.end(), a) != active.end());
			}
			const core::Result<WeaponVariants> v = make_weapon_variants(
					*plain, parts,
					[&](const std::vector<std::string> &p_unlocks) {
						return w->weapons.catalog->resolve(p.weapon, p_unlocks);
					},
					*w->weapons.materials);
			REQUIRE_MESSAGE(v.ok(), (v.ok() ? std::string() : v.error().message));
			const uint8_t variant = weapon_variant(v->map, options);
			REQUIRE(variant != 0);
			REQUIRE(variant <= v->defs.size());
			const WeaponSimDef &modified = v->defs[variant - 1u];
			std::string diff;
			for (const std::string &f : weapon_sim_def_diff(*plain, modified)) {
				diff += f + "; ";
			}
			std::printf("%s + %zu accessories: variant %u of %zu (%zu resolves), differs in %s\n", p.weapon.c_str(),
					p.accessories.size(), unsigned(variant), v->defs.size(), v->resolves, diff.c_str());
			CHECK(weapon_sim_def_diff(*plain, modified) == p.fields);
			const core::Result<core::gameplay::WeaponDef> direct_def = w->weapons.catalog->resolve(p.weapon, active);
			REQUIRE(direct_def.ok());
			const core::Result<WeaponSimDef> direct = make_weapon_sim_def(*direct_def, *w->weapons.materials);
			REQUIRE(direct.ok());
			CHECK(weapon_sim_def_hash(*direct) == weapon_sim_def_hash(modified));
		}
		check_install_unchanged(*w);
	}
}

TEST_SUITE("weapons") {
	TEST_CASE("sim.weapons: R16-WH-breath B2 the M98B straight-pull bolt's misc modifier (both bolt flags false) "
			  "clears UnZoomOnBoltAction and HoldBoltActionUntilZoomRelease; the silencer's (both true, the default) "
			  "leaves them set") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		const auto resolved = [&](std::vector<std::string> p_unlocks) {
			const core::Result<core::gameplay::WeaponDef> d =
					w->weapons.catalog->resolve("weapons/model98b/u_m98b", p_unlocks);
			REQUIRE(d.ok());
			return d->fire;
		};
		const core::gameplay::FireFunction plain = resolved({});
		CHECK(plain.unzoom_on_bolt_action);
		CHECK(plain.hold_bolt_action_until_zoom_release);
		const core::gameplay::FireFunction straight = resolved({ "weapons/model98b/u_m98b_straightpull" });
		CHECK_FALSE(straight.unzoom_on_bolt_action);
		CHECK_FALSE(straight.hold_bolt_action_until_zoom_release);
		const core::gameplay::FireFunction silenced = resolved({ "weapons/model98b/u_m98b_silencer" });
		CHECK(silenced.unzoom_on_bolt_action);
		CHECK(silenced.hold_bolt_action_until_zoom_release);
	}

	TEST_CASE("sim.weapons: the bipod unlock allows supported shooting and its modifier applies only while supported") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		const core::gameplay::SoldierDef &soldier = w->weapons.soldier;
		REQUIRE(soldier.supported_shooting.has_value());
		CHECK(soldier.supported_shooting->enter_action == "EIAFireCountermeasure");
		CHECK(soldier.supported_shooting->min_yaw == -45.0f);
		CHECK(soldier.supported_shooting->min_pitch == -30.0f);
		CHECK(soldier.supported_shooting->max_pitch == 15.0f);
		const core::Result<SupportedShootingParams> params = make_supported_shooting_params(soldier);
		REQUIRE(params.ok());
		CHECK(params->present);
		CHECK(params->stand == SupportRays{ 0.55f, 1.0f, -0.2f, 1.0f });
		CHECK(params->crouch == SupportRays{ 0.6f, 1.0f, -0.2f, 1.0f });
		CHECK(params->max_yaw_deg == 45.0f);
		REQUIRE(soldier.supported_shooting->disable_firing_while_deploying.has_value());
		CHECK_FALSE(params->disable_firing_while_deploying);

		const core::Result<core::gameplay::WeaponDef> plain_def = w->weapons.catalog->resolve("weapons/m16a4/u_m16a4");
		const core::Result<core::gameplay::WeaponDef> bipod_def =
				w->weapons.catalog->resolve("weapons/m16a4/u_m16a4", { "weapons/m16a4/u_m16a4_bipod" });
		REQUIRE(plain_def.ok());
		REQUIRE(bipod_def.ok());
		const core::Result<WeaponSimDef> plain = make_weapon_sim_def(*plain_def, *w->weapons.materials);
		const core::Result<WeaponSimDef> bipod = make_weapon_sim_def(*bipod_def, *w->weapons.materials);
		REQUIRE(plain.ok());
		REQUIRE(bipod.ok());
		CHECK_FALSE(plain->supported_shooting);
		CHECK(bipod->supported_shooting);
		CHECK(bipod->support_delay_stand == 0.3f);
		CHECK(bipod->support_delay_prone == 0.3f);
		REQUIRE(bipod->conditional.size() == 1);
		const WeaponSimDef::Conditional &c = bipod->conditional[0];
		CHECK(c.only_supported);
		const std::array<float, 3> unzoomed_min{ 0.123f, 0.138f, 0.158f };
		for (size_t s = 0; s < 3; ++s) {
			CAPTURE(s);
			CHECK(c.mod[s][0].min_angle == doctest::Approx(unzoomed_min[s]));
			CHECK(c.mod[s][1].min_angle == doctest::Approx(0.25f));
		}
		const core::gameplay::SwayModifier &stand_zoom = c.mod[0][1];
		CHECK(stand_zoom.recoil_magnitude == doctest::Approx(0.25f));
		CHECK(stand_zoom.recoil_angle == doctest::Approx(0.5f));
		CHECK(stand_zoom.increase_per_shot == doctest::Approx(0.5f));
		CHECK(stand_zoom.lag_yaw == 0.0f);
		CHECK(stand_zoom.lag_pitch == 0.0f);
		SwayContext zoomed;
		zoomed.zoom = Zoom::Zoom;
		SwayContext supported = zoomed;
		supported.supported = true;
		CHECK(effective_dispersion(*bipod, zoomed).min_angle == effective_dispersion(*plain, zoomed).min_angle);
		CHECK(effective_dispersion(*bipod, zoomed).increase_per_shot ==
				effective_dispersion(*plain, zoomed).increase_per_shot);
		CHECK(effective_dispersion(*bipod, supported).increase_per_shot ==
				doctest::Approx(effective_dispersion(*plain, zoomed).increase_per_shot * 0.5f));
		CHECK(effective_dispersion(*bipod, supported).min_angle ==
				doctest::Approx(effective_dispersion(*plain, zoomed).min_angle * 0.25f));
		check_install_unchanged(*w);
	}

	TEST_CASE("sim.weapons: the soldier's breath control data") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		REQUIRE(w->weapons.soldier.breath_control.has_value());
		const core::gameplay::BreathControlDef &b = *w->weapons.soldier.breath_control;
		CHECK(b.time == 4.0f);
		CHECK(b.release_time == 3.0f);
		CHECK(b.penalty_multiplier == 3.0f);
		CHECK(b.penalty_timeout == 3.0f);
		check_install_unchanged(*w);
	}

	TEST_CASE("sim.weapons: the M16A4 and its underslung M320 share an AltDeployId, so a switch between them takes "
			  "AltDeployTime") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		std::vector<core::gameplay::WeaponDef> defs;
		for (const char *v : { "weapons/m16a4/u_m16a4", "weapons/m16a4/u_m16a4_m320_he", "weapons/knife/u_knife",
					 "weapons/m16a4/u_m16a4_m26_slug" }) {
			const core::Result<core::gameplay::WeaponDef> d = w->weapons.catalog->resolve(v);
			REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
			defs.push_back(*d);
		}
		CHECK(defs[0].alt_deploy_id == 1);
		CHECK(defs[1].alt_deploy_id == 1);
		CHECK(defs[2].alt_deploy_id == -1);
		CHECK(defs[3].alt_deploy_id == 1);
		CHECK(defs[0].deploy_time == 0.67f);
		CHECK(defs[0].alt_deploy_time == 0.5f);
		CHECK(defs[1].deploy_time == 0.55f);
		CHECK(defs[1].alt_deploy_time == 0.55f);
		CHECK(defs[3].alt_deploy_time == 2.0f);
		CHECK(defs[1].fire.magazine_capacity == 1);
		CHECK(defs[1].fire.number_of_magazines == 4);
		const core::Result<std::shared_ptr<const WeaponTable>> table =
				make_weapon_table(defs, w->weapons.materials, install_table_options(w->weapons, Mechanics{}, false));
		REQUIRE(table.ok());
		SoldierWeaponsState st;
		const std::vector<uint16_t> loadout{ 0, 1, 2 };
		REQUIRE(spawn_soldier_weapons(st, **table, loadout, 0, 0).ok());
		WeaponContext ctx;
		WeaponTickOutput out;
		const auto deploy_seconds = [&](uint8_t p_slot) {
			for (int i = 0; i < 120; ++i) {
				Command c;
				c.tick = st.tick + 1;
				c.buttons = with_weapon_input(0, WeaponInput{});
				step_soldier_weapons(**table, st, c, ctx, 1, out);
			}
			Command c;
			c.tick = st.tick + 1;
			c.buttons = with_weapon_input(0, WeaponInput{ .select_slot = p_slot });
			step_soldier_weapons(**table, st, c, ctx, 1, out);
			REQUIRE(st.active == p_slot);
			return double(st.current().phase_end - st.current().phase_start) / double(kTimeUnitsPerSecond);
		};
		CHECK(deploy_seconds(1) == doctest::Approx(0.55));
		CHECK(deploy_seconds(0) == doctest::Approx(0.5));
		CHECK(deploy_seconds(2) == doctest::Approx(defs[2].deploy_time));
		CHECK(deploy_seconds(0) == doctest::Approx(0.67));
		check_install_unchanged(*w);
	}

	TEST_CASE("sim.weapons: the soldier's melee settings and the knife's slash reach") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		const core::Result<MeleeParams> m = make_melee_params(w->weapons.soldier);
		REQUIRE(m.ok());
		CHECK(m->present);
		CHECK(m->trigger_delay == 0.0f);
		CHECK(m->defend_window == 0.0f);
		CHECK(m->kill_delay == 1.0f);
		CHECK(m->end_delay == 4.0f);
		CHECK(m->invalid_zone_deg == 150.0f);
		CHECK(m->attack_distance == 2.7f);
		CHECK(m->max_height_difference == 1.2f);
		CHECK(m->kill_damage == 100.0f);
		CHECK(m->enable_abort);
		const core::Result<core::gameplay::WeaponDef> knife = w->weapons.catalog->resolve("weapons/knife/u_knife");
		REQUIRE(knife.ok());
		CHECK(knife->projectile.start_damage == 100.0f);
		CHECK(slash_radius(knife->projectile.time_to_live, knife->fire.initial_speed) == doctest::Approx(1.8f));
		check_install_unchanged(*w);
	}
}

TEST_SUITE("weapons-fuzz") {
	TEST_CASE("sim.weapons.fuzz: mutated synthetic blobs (no data)") {
		const auto materials = std::make_shared<const SurfaceMaterialTable>();
		const std::unique_ptr<CollisionWorld> world = wall_world({ 40.0f, 300.0f });
		const StaticTargets targets(random_run_targets());
		FuzzTally tally;
		uint32_t seed = 7001;
		for (const Synthetic &s : synthetic_gate_weapons()) {
			fuzz_blob(s.def, *materials, materials, 60, seed++, *world, targets, tally);
		}
		std::printf("fuzz (synthetic): %zu mutants, %zu decoded, %zu accepted, %zu ran 600 ticks, %zu violations\n", tally.mutants, tally.decoded, tally.accepted,
				tally.ran, tally.violations);
		CHECK_MESSAGE(tally.violations == 0, tally.first_violation);
		CHECK(tally.refused_shots == 0);
		CHECK(tally.dropped == 0);
		CHECK(tally.ran > 0);
	}

	TEST_CASE("sim.weapons.fuzz: 2,000 mutated retail blobs (M16A3, 870, M67, RPG-7)") {
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		const std::unique_ptr<CollisionWorld> world = wall_world({ 40.0f, 300.0f });
		const StaticTargets targets(random_run_targets());
		FuzzTally tally;
		uint32_t seed = 20261015;
		for (const std::string_view v : kFuzzVariants) {
			core::Result<core::gameplay::WeaponDef> d = w->weapons.catalog->resolve(v);
			REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
			fuzz_blob(*d, *w->weapons.materials, w->weapons.materials, 500, seed, *world, targets, tally);
			seed += 1000;
		}
		std::printf("fuzz (retail): %zu mutants, %zu decoded, %zu accepted, %zu ran 600 ticks, %zu violations\n", tally.mutants, tally.decoded, tally.accepted,
				tally.ran, tally.violations);
		CHECK(tally.mutants == 2'000);
		CHECK_MESSAGE(tally.violations == 0, tally.first_violation);
		CHECK(tally.refused_shots == 0);
		CHECK(tally.dropped == 0);
		check_install_unchanged(*w);
	}
}

TEST_SUITE("weapons-perf") {
	TEST_CASE("sim.weapons.perf: W11 64 shooters full auto on Metro (wall clock, noisy)") {
#if defined(__SANITIZE_ADDRESS__)

		std::printf("W11: not measured under AddressSanitizer (the gate is the dev preset)\n");
		bf3::test::skip_install_case("asan build");
		return;
#endif
		std::string lock;
		{
			char *v = nullptr;
			size_t n = 0;
			if (_dupenv_s(&v, &n, "OPENBF3_QUIET_LOCK") == 0 && v != nullptr) {
				lock = v;
				std::free(v);
			}
		}
		if (!lock.empty()) {
			std::error_code ec;
			if (std::filesystem::exists(std::filesystem::path(lock), ec)) {
				std::printf("quiet lock %s exists: not measuring on a busy machine\n", lock.c_str());
				bf3::test::skip_install_case("quiet lock present");
				return;
			}
		}
		WeaponsInstall *w = weapons_install();
		if (w == nullptr) {
			return;
		}
		MetroWorld *m = metro_world(*w);
		const std::string_view variant[1] = { "weapons/m16a4/u_m16a4" };
		core::Result<std::shared_ptr<const WeaponTable>> table = install_weapon_table(w->weapons, variant, install_table_options(w->weapons, {}, true));
		REQUIRE_MESSAGE(table.ok(), (table.ok() ? std::string() : table.error().message));
		core::Result<RangePerfResult> r = run_range_perf(**table, *m->world, m->points, w->weapons.stand_eye_height, 0, 64, 600, 1);
		REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
		std::printf("W11: %u shooters x 600 ticks, %zu shots, peak %zu live projectiles, mean lane %.1f m; per tick mean %.3f ms, p50 %.3f ms, p99 %.3f ms, "
					"max %.3f ms (threshold p99 <= 2.0 ms; wall clock, noisy)\n",
				r->shooters, r->shots, r->peak_live_projectiles, double(r->mean_lane_length), r->mean_ms, r->p50_ms, r->p99_ms, r->max_ms);
		CHECK(r->shooters == 64);
		CHECK(r->tick_ms.size() == 600);
		CHECK(r->p99_ms <= 2.0);
		check_install_unchanged(*w);
	}
}
