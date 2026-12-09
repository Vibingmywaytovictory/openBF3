#include <doctest/doctest.h>

#include "gunplay_fixture.h"
#include "tdm_fixture.h"

#include "bf3/core/math.h"
#include "bf3/core/util/text.h"
#include "bf3/host/duel.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/kits.h"
#include "bf3/host/loadout.h"
#include "bf3/host/spawn_effects.h"
#include "bf3/host/squads.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/soldier_motor.h"
#include "bf3/sim/weapons/suppression.h"
#include "bf3/sim/weapons/weapon_install.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace bf3;
namespace sw = bf3::sim::weapons;
namespace tdm = bf3::test::tdm;

namespace {

uint32_t accessory_id(const host::LoadoutItem &p_item, size_t &r_part, const std::string &p_unlock) {
	for (size_t a = 0; a < host::kLoadoutAccessories; ++a) {
		for (size_t i = 0; i < p_item.accessory_unlocks[a].size(); ++i) {
			if (p_item.accessory_unlocks[a][i] == p_unlock) {
				r_part = a;
				return p_item.accessories[a][i];
			}
		}
	}
	return 0;
}

std::unique_ptr<host::Gunplay> make_gunplay(const tdm::TdmLevel &p_level) {
	host::GunplayConfig config;
	config.mechanics_cfg = OPENBF3_MECHANICS_CFG;
	core::Result<std::unique_ptr<host::Gunplay>> g = host::Gunplay::create(*p_level.shared, config);
	REQUIRE_MESSAGE(g.ok(), (g.ok() ? std::string() : g.error().message));
	return std::move(*g);
}

host::LoadoutChoice pick(const host::LoadoutItem &p_item, const std::vector<std::string> &p_accessories) {
	host::LoadoutChoice c;
	c.items[host::kLoadoutAccessoryWeapon] = p_item.identifier;
	for (const std::string &a : p_accessories) {
		size_t part = 0;
		const uint32_t id = accessory_id(p_item, part, a);
		REQUIRE_MESSAGE(id != 0, a);
		c.accessories[part] = id;
	}
	return c;
}

using tdm::specialization_id;

host::LoadoutChoice specialization(uint32_t p_identifier) {
	host::LoadoutChoice c;
	c.specialization = p_identifier;
	return c;
}

int32_t reserve_of(const host::Gunplay &p_gunplay, uint8_t p_slot, core::gameplay::WeaponSlot p_weapon) {
	return p_gunplay.weapons(p_slot).slots[size_t(p_weapon)].reserve;
}

sw::DamageEvent blast(uint8_t p_victim, sw::DamageKind p_kind) {
	sw::DamageEvent e;
	e.target = p_victim;
	e.kind = p_kind;
	e.amount = 40.0f;
	return e;
}
}

TEST_SUITE("host-gunplay-loadout") {
	TEST_CASE("loadout: a soldier spawned with picks gets the modified magazine and spread, an unpicked one the plain "
			  "def") {
		tdm::TdmLevel *level = tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		size_t variants = 0, weapons = 0;
		for (const std::vector<sw::WeaponSimDef> &v : gl.variants) {
			variants += v.size();
			weapons += v.empty() ? 0u : 1u;
		}
		std::printf("loadout variants: %zu primaries with variants, %zu variant defs, %zu resolves, kits and loadouts "
					"%.2f s\n",
				weapons, variants, gl.variant_resolves, gl.seconds_kits);
		CHECK(weapons > 0);
		std::unique_ptr<host::Gunplay> g = make_gunplay(*level);
		const sw::WeaponTable &table = g->table();

		const uint8_t support = uint8_t(host::KitRole::Support);
		const host::LoadoutKit *us_support = gl.loadouts.kit(1, support);
		REQUIRE(us_support != nullptr);
		const host::LoadoutItem *m27 = us_support->find(0, us_support->defaults[0]);
		REQUIRE(m27 != nullptr);
		CHECK(m27->unlock == "weapons/m27iar/u_m27iar");
		REQUIRE(g->select_loadout(0, 1, support, pick(*m27, { "weapons/m27iar/u_m27iar_extendedmag" })));
		g->on_spawn(0, support, 1, 100);
		REQUIRE(g->armed(0));
		const sw::WeaponSlotState &extended = g->weapons(0).slots[0];
		CHECK(extended.def == m27->def);
		CHECK(extended.magazine == 61);
		CHECK(extended.reserve == 3 * 61);
		CHECK(extended.variant != 0);
		CHECK(g->loadout(0).variants[0] == extended.variant);
		CHECK(host::loadout_gear_variant(gl.loadouts, m27->def, g->loadout(0).choice.accessories) == extended.variant);

		const uint8_t assault = uint8_t(host::KitRole::Assault);
		const host::LoadoutKit *us_assault = gl.loadouts.kit(1, assault);
		REQUIRE(us_assault != nullptr);
		const host::LoadoutItem *m16 = us_assault->find(0, us_assault->defaults[0]);
		REQUIRE(m16 != nullptr);
		REQUIRE(g->select_loadout(
				1, 1, assault, pick(*m16, { "weapons/m16a4/u_m16a4_heavybarrel", "weapons/m16a4/u_m16a4_foregrip" })));
		g->on_spawn(1, assault, 1, 100);
		REQUIRE(g->armed(1));
		const sw::WeaponSlotState &barrel = g->weapons(1).slots[0];
		REQUIRE(barrel.variant != 0);
		const sw::WeaponSimDef &plain = table.defs[m16->def];
		const sw::WeaponSimDef &used = table.def(barrel.def, barrel.variant);
		CHECK(sw::weapon_sim_def_diff(plain, used) ==
				std::vector<std::string>{ "sway", "projectile damage", "projectile suppression" });
		CHECK(barrel.magazine == plain.magazine_capacity);
		const float ads_min = plain.sway[0][1].move[0].min_angle;
		CHECK(used.sway[0][1].move[0].min_angle == doctest::Approx(ads_min * 0.25f * 1.5f));
		std::printf("M16A4 heavy barrel + foregrip: variant %u, standing ADS min spread %.4f -> %.4f deg, falloff end "
					"%.0f -> %.0f m\n",
				unsigned(barrel.variant), double(ads_min), double(used.sway[0][1].move[0].min_angle),
				double(plain.projectile.falloff_end), double(used.projectile.falloff_end));

		g->on_spawn(2, support, 1, 100);
		REQUIRE(g->armed(2));
		const sw::WeaponSlotState &unpicked = g->weapons(2).slots[0];
		CHECK(unpicked.def == m27->def);
		CHECK(unpicked.magazine == table.defs[m27->def].magazine_capacity);
		CHECK(unpicked.magazine == 46);
		CHECK(unpicked.variant == 0);
		const std::array<uint32_t, host::kLoadoutAccessories> shown = host::loadout_accessories_applied(*m16, {});
		CHECK(shown != m16->default_accessories);
		size_t no_entries = 0;
		for (size_t a = 0; a < host::kLoadoutAccessories; ++a) {
			for (size_t i = 0; i < m16->accessories[a].size(); ++i) {
				if (m16->accessories[a][i] == shown[a]) {
					CHECK(m16->accessory_unlocks[a][i].starts_with("weapons/common/no"));
					std::printf("M16A4 part %zu unpicked: %s\n", a, m16->accessory_unlocks[a][i].c_str());
					++no_entries;
				}
			}
		}
		CHECK(no_entries == host::kLoadoutAccessories);
		const std::array<uint32_t, host::kLoadoutAccessories> &picked = g->loadout(0).choice.accessories;
		const std::array<uint32_t, host::kLoadoutAccessories> applied = host::loadout_accessories_applied(*m27, picked);
		for (size_t a = 0; a < host::kLoadoutAccessories; ++a) {
			if (picked[a] != 0) {
				CHECK(applied[a] == picked[a]);
			}
		}
		size_t unpicked_variants = 0;
		for (const auto &team : gl.loadouts.kits) {
			for (const host::LoadoutKit &k : team) {
				for (const host::LoadoutItem &item : k.slots[host::kLoadoutAccessoryWeapon]) {
					unpicked_variants += host::loadout_variant(item, {}) != 0 ? 1u : 0u;
				}
			}
		}
		CHECK(unpicked_variants == 0);
		tdm::check_install_unchanged(*level);
	}

	TEST_CASE("loadout: every gadget-slot unlock the weapon catalog resolves has a weapon def, a picked C4 spawns in "
			  "its slot") {
		tdm::TdmLevel *level = tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		const auto noted = [&](const std::string &p_unlock) {
			const std::string head = "gadget " + p_unlock + ": ";
			return std::any_of(
					gl.notes.begin(), gl.notes.end(), [&](const std::string &n) { return n.starts_with(head); });
		};
		size_t with_def = 0, without_def = 0;
		for (uint8_t t = 1; t <= host::kKitTeams; ++t) {
			for (uint8_t k = 0; k < host::kKitCount; ++k) {
				const host::LoadoutKit *kit = gl.loadouts.kit(t, k);
				REQUIRE(kit != nullptr);
				for (const uint8_t s : host::kGadgetSlots) {
					for (const host::LoadoutItem &item : kit->slots[s]) {
						CAPTURE(item.unlock);
						CAPTURE(unsigned(s));
						if (item.def == sw::kNoWeapon) {
							CHECK(noted(item.unlock));
							++without_def;
							continue;
						}
						REQUIRE(item.def < gl.defs.size());
						CHECK(core::to_lower_ascii(gl.defs[item.def].variant) == item.unlock);
						++with_def;
					}
				}
			}
		}
		std::printf("gadget-slot items: %zu with a weapon def, %zu without (noted), %zu defs\n", with_def, without_def,
				gl.defs.size());
		for (const std::string &n : gl.notes) {
			if (n.starts_with("gadget ")) {
				std::printf("%s\n", n.c_str());
			}
		}
		CHECK(with_def > 0);

		const uint8_t support = uint8_t(host::KitRole::Support);
		const host::LoadoutKit *us_support = gl.loadouts.kit(1, support);
		REQUIRE(us_support != nullptr);
		const size_t gadget2 = size_t(core::gameplay::WeaponSlot::Gadget2);
		const auto c4 = std::find_if(us_support->slots[gadget2].begin(), us_support->slots[gadget2].end(),
				[](const host::LoadoutItem &i) { return i.unlock == "weapons/gadgets/c4/u_c4"; });
		REQUIRE(c4 != us_support->slots[gadget2].end());
		REQUIRE(c4->def != sw::kNoWeapon);
		std::unique_ptr<host::Gunplay> g = make_gunplay(*level);
		host::LoadoutChoice choice;
		choice.items[gadget2] = c4->identifier;
		REQUIRE(g->select_loadout(0, 1, support, choice));
		g->on_spawn(0, support, 1, 100);
		REQUIRE(g->armed(0));
		CHECK(g->weapons(0).slots[gadget2].def == c4->def);
		CHECK(g->weapons(0).slots[gadget2].magazine > 0);
		const sw::WeaponSimDef &c4_sim = g->table().defs[c4->def];
		REQUIRE_FALSE(c4_sim.unlimited_ammo);
		CHECK(g->weapons(0).slots[gadget2].reserve == c4_sim.magazines * c4_sim.magazine_capacity);
		choice.specialization = specialization_id(gl, "explosiveboostl1");
		REQUIRE(choice.specialization != 0);
		REQUIRE(g->select_loadout(1, 1, support, choice));
		g->on_spawn(1, support, 1, 100);
		REQUIRE(g->armed(1));
		CHECK(g->weapons(1).slots[gadget2].def == c4->def);
		CHECK(g->weapons(1).slots[gadget2].reserve == 2 * c4_sim.magazines * c4_sim.magazine_capacity);
		tdm::check_install_unchanged(*level);
	}

	TEST_CASE("specializations: Ammo raises the reserve magazines, Grenades adds a grenade, Flak lowers explosive "
			  "damage, and full_rounds is each weapon's spawn fill") {
		tdm::TdmLevel *level = tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		using core::gameplay::SpecializationTarget;
		using core::gameplay::WeaponSlot;
		std::printf("specializations: %zu kit entries\n", gl.specializations.entries.size());
		CHECK(gl.specializations.entries.size() == 15);
		const uint32_t ammo = specialization_id(gl, "ammoboostl1");
		const uint32_t grenades = specialization_id(gl, "grenadeboostl1");
		const uint32_t flak = specialization_id(gl, "explosiveresistl1");
		REQUIRE(ammo != 0);
		REQUIRE(grenades != 0);
		REQUIRE(flak != 0);
		CHECK(gl.specializations.find(ammo)->effects ==
				std::vector<std::pair<SpecializationTarget, float>>{ { SpecializationTarget::AmmoClips, 1.5f } });
		CHECK(gl.specializations.find(flak)->effects ==
				std::vector<std::pair<SpecializationTarget, float>>{
						{ SpecializationTarget::ExplosionDamage, 0.85f } });
		CHECK(gl.specializations.find(grenades)->effects ==
				std::vector<std::pair<SpecializationTarget, float>>{
						{ SpecializationTarget::Grenades, 1.0f }, { SpecializationTarget::UnderslungGrenades, 3.0f } });
		std::unique_ptr<host::Gunplay> g = make_gunplay(*level);
		const sw::WeaponTable &table = g->table();
		const uint8_t support = uint8_t(host::KitRole::Support);

		g->on_spawn(0, support, 1, 100);
		REQUIRE(g->select_loadout(1, 1, support, specialization(ammo)));
		g->on_spawn(1, support, 1, 100);
		REQUIRE(g->select_loadout(2, 1, support, specialization(grenades)));
		g->on_spawn(2, support, 1, 100);
		REQUIRE(g->select_loadout(3, 1, support, specialization(flak)));
		g->on_spawn(3, support, 1, 100);
		for (uint8_t s = 0; s < 4; ++s) {
			REQUIRE(g->armed(s));
		}
		for (const WeaponSlot w : { WeaponSlot::Primary, WeaponSlot::Sidearm }) {
			const sw::WeaponSlotState &x = g->weapons(0).slots[size_t(w)];
			REQUIRE(x.def != sw::kNoWeapon);
			const sw::WeaponSimDef &d = table.def(x.def, x.variant);
			CHECK(reserve_of(*g, 0, w) == d.magazines * d.magazine_capacity);
			const int32_t boosted = int32_t(std::round(d.magazines * 1.5)) * d.magazine_capacity;
			CHECK(reserve_of(*g, 1, w) == boosted);
			CHECK(reserve_of(*g, 2, w) == reserve_of(*g, 0, w));
			std::printf("Ammo, slot %u: reserve %d -> %d\n", unsigned(w), reserve_of(*g, 0, w), reserve_of(*g, 1, w));
		}
		const sw::WeaponSlotState &grenade = g->weapons(0).slots[size_t(WeaponSlot::Grenade)];
		REQUIRE(grenade.def != sw::kNoWeapon);
		const int32_t capacity = table.def(grenade.def, grenade.variant).magazine_capacity;
		CHECK(reserve_of(*g, 2, WeaponSlot::Grenade) == reserve_of(*g, 0, WeaponSlot::Grenade) + capacity);
		CHECK(reserve_of(*g, 1, WeaponSlot::Grenade) == reserve_of(*g, 0, WeaponSlot::Grenade));
		std::printf("Grenades: %d in hand, reserve %d -> %d\n", grenade.magazine,
				reserve_of(*g, 0, WeaponSlot::Grenade), reserve_of(*g, 2, WeaponSlot::Grenade));
		size_t full = 0;
		for (uint8_t s = 0; s < 3; ++s) {
			for (size_t w = 0; w < sw::kMaxWeaponSlots; ++w) {
				const sw::WeaponSlotState &x = g->weapons(s).slots[w];
				if (x.def == sw::kNoWeapon || table.def(x.def, x.variant).unlimited_ammo) {
					continue;
				}
				CAPTURE(int(s));
				CAPTURE(w);
				CHECK(host::full_rounds(table.def(x.def, x.variant), w, g->effects(s)) == x.magazine + x.reserve);
				++full;
			}
		}
		CHECK(full >= 9u);

		CHECK(g->received_damage(3, blast(3, sw::DamageKind::Blast)) == doctest::Approx(40.0f * 0.85f));
		CHECK(g->received_damage(3, blast(3, sw::DamageKind::DudBlast)) == doctest::Approx(40.0f * 0.85f));
		CHECK(g->received_damage(3, blast(3, sw::DamageKind::Bullet)) == 40.0f);
		CHECK(g->received_damage(3, blast(3, sw::DamageKind::Direct)) == 40.0f);
		CHECK(g->received_damage(0, blast(0, sw::DamageKind::Blast)) == 40.0f);
		CHECK(g->received_damage(1, blast(1, sw::DamageKind::Blast)) == 40.0f);
		tdm::check_install_unchanged(*level);
	}

	TEST_CASE("specializations: a squad variant boosts its squad's members, a personal one only its picker") {
		tdm::TdmLevel *level = tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		using core::gameplay::WeaponSlot;
		const uint32_t squad_ammo = specialization_id(gl, "ammoboostl2");
		const uint32_t squad_flak = specialization_id(gl, "explosiveresistl2");
		const uint32_t ammo = specialization_id(gl, "ammoboostl1");
		REQUIRE(squad_ammo != 0);
		REQUIRE(squad_flak != 0);
		REQUIRE(ammo != 0);
		CHECK(gl.specializations.find(squad_ammo)->squad);
		CHECK(gl.specializations.find(squad_flak)->squad);
		CHECK_FALSE(gl.specializations.find(ammo)->squad);
		std::unique_ptr<host::Gunplay> g = make_gunplay(*level);
		host::SquadTable squads;
		squads.configure(net::kMaxSlots, host::kDefaultSquadSize);
		REQUIRE(squads.assign(0, 1) == 1);
		REQUIRE(squads.assign(1, 1) == 1);
		REQUIRE(squads.create(2, 1) == host::SquadRefusal::None);
		REQUIRE(squads.join(3, 1, squads.squad_of(2)) == host::SquadRefusal::None);
		CHECK(squads.squad_of(2) != squads.squad_of(0));
		g->set_squads(&squads);
		const uint8_t support = uint8_t(host::KitRole::Support);

		g->on_spawn(5, support, 1, 100);
		const int32_t plain = reserve_of(*g, 5, WeaponSlot::Primary);
		REQUIRE(g->select_loadout(0, 1, support, specialization(squad_ammo)));
		g->on_spawn(0, support, 1, 100);
		g->on_spawn(1, support, 1, 100);
		REQUIRE(g->select_loadout(2, 1, support, specialization(ammo)));
		g->on_spawn(2, support, 1, 100);
		g->on_spawn(3, support, 1, 100);
		g->on_spawn(4, support, 1, 100);
		const sw::WeaponSlotState &x = g->weapons(5).slots[size_t(WeaponSlot::Primary)];
		const sw::WeaponSimDef &d = g->table().def(x.def, x.variant);
		const int32_t boosted = int32_t(std::round(d.magazines * 1.5)) * d.magazine_capacity;
		REQUIRE(boosted > plain);
		CHECK(reserve_of(*g, 0, WeaponSlot::Primary) == boosted);
		CHECK(reserve_of(*g, 1, WeaponSlot::Primary) == boosted);
		CHECK(reserve_of(*g, 2, WeaponSlot::Primary) == boosted);
		CHECK(reserve_of(*g, 3, WeaponSlot::Primary) == plain);
		CHECK(reserve_of(*g, 4, WeaponSlot::Primary) == plain);
		std::printf("squad Ammo: picker and mate reserve %d, other squad %d, no squad %d\n",
				reserve_of(*g, 1, WeaponSlot::Primary), reserve_of(*g, 3, WeaponSlot::Primary),
				reserve_of(*g, 4, WeaponSlot::Primary));

		REQUIRE(g->select_loadout(3, 1, support, specialization(squad_flak)));
		g->on_spawn(3, support, 1, 200);
		CHECK(g->received_damage(2, blast(2, sw::DamageKind::Blast)) == doctest::Approx(40.0f * 0.85f));
		CHECK(g->received_damage(3, blast(3, sw::DamageKind::Blast)) == doctest::Approx(40.0f * 0.85f));
		CHECK(g->received_damage(0, blast(0, sw::DamageKind::Blast)) == 40.0f);
		CHECK(g->received_damage(4, blast(4, sw::DamageKind::Blast)) == 40.0f);
		g->clear(3);
		CHECK(g->received_damage(2, blast(2, sw::DamageKind::Blast)) == 40.0f);
		tdm::check_install_unchanged(*level);
	}

	TEST_CASE("specializations: Explosives doubles the explosive and rocket magazines, Grenades adds three 40 mm "
			  "grenades to an underslung launcher") {
		tdm::TdmLevel *level = tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		using core::gameplay::SpecializationTarget;
		const uint32_t explosives = specialization_id(gl, "explosiveboostl1");
		const uint32_t grenades = specialization_id(gl, "grenadeboostl1");
		REQUIRE(explosives != 0);
		REQUIRE(grenades != 0);
		CHECK(gl.specializations.find(explosives)->effects ==
				std::vector<std::pair<SpecializationTarget, float>>{ { SpecializationTarget::Explosives, 2.0f } });
		const core::gameplay::SpecializationEffects plain = gl.specializations.defaults;
		const core::gameplay::SpecializationEffects boom =
				core::gameplay::specialization_effects(gl.specializations, explosives, {});
		const core::gameplay::SpecializationEffects nades =
				core::gameplay::specialization_effects(gl.specializations, grenades, {});
		core::Result<sw::InstallWeapons> w = sw::open_install_weapons(level->install);
		REQUIRE_MESSAGE(w.ok(), (w.ok() ? std::string() : w.error().message));
		const auto sim_def = [&](const std::string &p_variant) {
			core::Result<core::gameplay::WeaponDef> d = w->catalog->resolve(p_variant);
			REQUIRE_MESSAGE(d.ok(), (p_variant + ": " + (d.ok() ? std::string() : d.error().message)));
			core::Result<sw::WeaponSimDef> s = sw::make_weapon_sim_def(*d, *w->materials);
			REQUIRE_MESSAGE(s.ok(), (p_variant + ": " + (s.ok() ? std::string() : s.error().message)));
			return *s;
		};
		const size_t gadget = size_t(core::gameplay::WeaponSlot::Gadget1);
		for (const char *v : { "weapons/gadgets/c4/u_c4", "weapons/gadgets/claymore/u_claymore",
					 "weapons/gadgets/m15/u_m15", "weapons/smaw/u_smaw", "weapons/rpg7/u_rpg7",
					 "weapons/fgm148/u_fgm148", "weapons/fim92a/u_fim92", "weapons/sa18igla/u_sa18igla" }) {
			const sw::WeaponSimDef d = sim_def(v);
			CAPTURE(v);
			CAPTURE(d.weapon_class);
			REQUIRE(d.magazines > 0);
			CHECK(host::spawn_magazines(d, gadget, plain) == d.magazines);
			CHECK(host::spawn_magazines(d, gadget, boom) == 2 * d.magazines);
			CHECK(host::spawn_magazines(d, gadget, nades) == d.magazines);
			std::printf("Explosives: %s (%s) %d -> %d magazines\n", v, d.weapon_class.c_str(), d.magazines,
					host::spawn_magazines(d, gadget, boom));
		}
		for (const char *v : { "weapons/gadgets/m320/u_m320_he", "weapons/m16a4/u_m16a4_m320_he",
					 "weapons/aek971/u_aek971_m320_shg" }) {
			const sw::WeaponSimDef d = sim_def(v);
			CAPTURE(v);
			CHECK(d.weapon_class == "wcUgl");
			CHECK(host::spawn_magazines(d, gadget, plain) == d.magazines);
			CHECK(host::spawn_magazines(d, gadget, nades) == d.magazines + 3);
			CHECK(host::spawn_magazines(d, gadget, boom) == d.magazines);
			std::printf("Grenades: %s %d -> %d magazines\n", v, d.magazines, host::spawn_magazines(d, gadget, nades));
		}
		const sw::WeaponSimDef m16 = sim_def("weapons/m16a4/u_m16a4");
		CHECK(host::spawn_magazines(m16, 0, boom) == m16.magazines);
		CHECK(host::spawn_magazines(m16, 0, nades) == m16.magazines);
		tdm::check_install_unchanged(*level);
	}

	TEST_CASE("hit records on Metro: rifle bullets into an enemy's head, body and thigh are Bullet hits carrying the "
			  "capsule's hit reaction bone, the bullet's impact type and the shot's direction") {
		tdm::TdmLevel *level = tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		host::GunplayConfig config;
		config.mechanics_cfg = OPENBF3_MECHANICS_CFG;
		config.exact_aim = true;
		core::Result<std::unique_ptr<host::Gunplay>> made = host::Gunplay::create(*level->shared, config);
		REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
		host::Gunplay &g = **made;
		core::Result<std::unique_ptr<sim::CollisionWorld>> world =
				sim::CollisionWorld::create(level->shared->static_world);
		REQUIRE(world.ok());
		g.set_world(**world);
		const std::optional<host::DuelSite> site =
				host::find_duel_site(**world, *level->shared, 30.0f, host::kDuelLaneHalf);
		REQUIRE(site.has_value());
		sim::SoldierMotor motor;
		REQUIRE(motor.init(**world, level->shared->motor).ok());
		const uint8_t assault = uint8_t(host::KitRole::Assault);
		const uint8_t shooter = 0, target = 1;
		const sim::Tick spawn = 100;
		std::vector<sim::SoldierState> states(4);
		const auto place = [&](uint8_t p_slot, uint8_t p_team, const sim::Vec3 &p_feet, uint16_t p_yaw) {
			g.on_spawn(p_slot, assault, p_team, spawn);
			REQUIRE(g.armed(p_slot));
			states[p_slot] = motor.spawn_state(p_feet, p_yaw, 1, spawn, false);
			states[p_slot].flags = uint16_t(states[p_slot].flags | sim::soldier_flags::kGrounded);
		};
		place(shooter, 1, site->shooter, site->shooter_yaw);
		place(target, 2, site->target, site->shooter_yaw);
		const sim::Vec3 eye{ site->shooter[0], site->shooter[1] + motor.eye_height(states[shooter]), site->shooter[2] };
		struct Sink final : host::CombatEventSink {
			std::vector<net::HitEvent> hits;
			void hit(const net::HitEvent &p_hit) override { hits.push_back(p_hit); }
			void death(const net::DeathEvent &) override {}
			void detonation(const net::DetonationWire &) override {}
		} sink;
		sim::Tick tick = spawn;
		bool firing = false;
		host::ViewAim view{};
		const auto step = [&] {
			++tick;
			for (uint8_t s = 0; s < 2; ++s) {
				sim::Command c = sim::hold_command(states[s]);
				c.tick = tick;
				c.yaw = s == shooter ? sim::quantize_yaw(view.yaw) : states[s].yaw;
				c.pitch = s == shooter ? sim::quantize_pitch(view.pitch) : int16_t(0);
				c.buttons = s == shooter && firing ? sim::buttons::kFire : 0u;
				states[s].tick = tick;
				g.step_soldier(s, c, states[s], states[s]);
			}
			g.step_projectiles(tick, states);
			g.apply_rules(tick, states, sink);
		};
		const auto shoot_at = [&](float p_height) {
			const sim::Vec3 aim{ site->target[0], site->target[1] + p_height, site->target[2] };
			view = host::aim_at(eye, aim);
			for (uint32_t i = 0; i < 30; ++i) {
				step();
			}
			const uint64_t before = g.stats().shots;
			firing = true;
			for (uint32_t i = 0; i < 120 && g.stats().shots == before; ++i) {
				step();
			}
			firing = false;
			for (uint32_t i = 0; i < 30; ++i) {
				step();
			}
		};
		const uint16_t def = g.weapons(shooter).current().def;
		REQUIRE(def < gl.defs.size());
		const int32_t impact = gl.defs[def].projectile.hit_reaction_weapon_type;
		shoot_at(motor.eye_height(states[target]));
		shoot_at(1.1f);
		shoot_at(0.6f);
		REQUIRE(sink.hits.size() >= 2);
		bool head = false, legs = false, body = false;
		for (const net::HitEvent &h : sink.hits) {
			CAPTURE(int(h.zone));
			CHECK(h.kind == sim::weapons::DamageKind::Bullet);
			CHECK(int32_t(h.impact) == impact);
			const sim::Vec3 to{ site->target[0] - eye[0], 0.0f, site->target[2] - eye[2] };
			const float along = (h.direction[0] * to[0] + h.direction[2] * to[2]) / std::hypot(to[0], to[2]);
			CHECK(along > 0.95f);
			if (h.zone == sim::weapons::HitZone::Head) {
				head = true;
				CHECK(h.bone == 1);
			} else if (h.zone == sim::weapons::HitZone::Legs) {
				legs = true;
				CHECK((h.bone == 4 || h.bone == 5));
			} else {
				body = true;
				CHECK((h.bone == 0 || h.bone == 2 || h.bone == 3));
			}
		}
		std::printf("hit records: %zu hits, impact type %d, head %d, body %d, legs %d\n", sink.hits.size(), int(impact),
				int(head), int(body), int(legs));
		CHECK(head);
		CHECK((body || legs));
		CHECK(impact == 2);
		tdm::check_install_unchanged(*level);
	}

	TEST_CASE("hit records on Metro: a vehicle weapon's soldier hit takes its position and direction from the "
			  "vehicle impact or detonation; a hit with neither carries no direction") {
		tdm::TdmLevel *level = tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		host::GunplayConfig config;
		config.mechanics_cfg = OPENBF3_MECHANICS_CFG;
		core::Result<std::unique_ptr<host::Gunplay>> made = host::Gunplay::create(*level->shared, config);
		REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
		host::Gunplay &g = **made;
		core::Result<std::unique_ptr<sim::CollisionWorld>> world =
				sim::CollisionWorld::create(level->shared->static_world);
		REQUIRE(world.ok());
		g.set_world(**world);
		const std::optional<host::DuelSite> site =
				host::find_duel_site(**world, *level->shared, 30.0f, host::kDuelLaneHalf);
		REQUIRE(site.has_value());
		sim::SoldierMotor motor;
		REQUIRE(motor.init(**world, level->shared->motor).ok());
		const uint8_t assault = uint8_t(host::KitRole::Assault);
		const sim::Tick spawn = 100;
		std::vector<sim::SoldierState> states(4);
		for (uint8_t slot = 0; slot < 2; ++slot) {
			g.on_spawn(slot, assault, uint8_t(slot + 1), spawn);
			states[slot] =
					motor.spawn_state(slot == 0 ? site->shooter : site->target, site->shooter_yaw, 1, spawn, false);
			states[slot].health = 100.0f;
		}
		struct Sink final : host::CombatEventSink {
			std::vector<net::HitEvent> hits;
			void hit(const net::HitEvent &p_hit) override { hits.push_back(p_hit); }
			void death(const net::DeathEvent &) override {}
			void detonation(const net::DetonationWire &) override {}
		} sink;
		const sim::Tick tick = spawn + 1;
		sw::DamageEvent bullet;
		bullet.time = sw::tick_start(tick);
		bullet.attacker_slot = 0;
		bullet.target = 1;
		bullet.shot_index = 0x40000001u;
		bullet.kind = sw::DamageKind::Bullet;
		bullet.amount = 5.0f;
		sw::DamageEvent blast = bullet;
		blast.shot_index = 0x40000002u;
		blast.kind = sw::DamageKind::Blast;
		sw::DamageEvent lone = bullet;
		lone.shot_index = 0x40000003u;
		sw::ImpactEvent impact;
		impact.kind = sw::ImpactKind::Target;
		impact.target = 1;
		impact.player_slot = 0;
		impact.shot_index = bullet.shot_index;
		impact.position = { site->target[0], site->target[1] + 1.2f, site->target[2] };
		impact.normal = { 0.0f, 0.0f, 1.0f };
		impact.velocity = { 0.0f, 0.0f, -600.0f };
		sw::DetonationEvent detonation;
		detonation.player_slot = 0;
		detonation.shot_index = blast.shot_index;
		detonation.position = { site->target[0] + 4.0f, site->target[1], site->target[2] };
		detonation.normal = { 0.0f, 1.0f, 0.0f };
		const std::array<sw::ImpactEvent, 1> impacts{ impact };
		const std::array<sw::DetonationEvent, 1> detonations{ detonation };
		const std::array<sw::DamageEvent, 3> damage{ bullet, blast, lone };
		g.step_projectiles(tick, states);
		g.add_damage(damage);
		g.set_vehicle_hits(impacts, detonations);
		g.apply_rules(tick, states, sink);
		REQUIRE(sink.hits.size() == 3);
		const auto of = [&](uint32_t p_shot) -> const net::HitEvent & {
			const auto it = std::find_if(
					sink.hits.begin(), sink.hits.end(), [&](const net::HitEvent &h) { return h.shot_index == p_shot; });
			REQUIRE(it != sink.hits.end());
			return *it;
		};
		const net::HitEvent &b = of(bullet.shot_index);
		CHECK(b.direction[2] == doctest::Approx(-1.0f));
		CHECK(b.position[1] == doctest::Approx(impact.position[1]));
		const net::HitEvent &x = of(blast.shot_index);
		CHECK(x.direction[0] == doctest::Approx(-1.0f));
		CHECK(x.position[0] == doctest::Approx(detonation.position[0]));
		const net::HitEvent &n = of(lone.shot_index);
		CHECK(n.direction[0] == 0.0f);
		CHECK(n.direction[1] == 0.0f);
		CHECK(n.direction[2] == 0.0f);
		tdm::check_install_unchanged(*level);
	}

	TEST_CASE("suppression: near misses fill an enemy's counter by the projectile's multiplier (Q9), Cover halves it, "
			  "the shooter's Suppression at the bullet's spawn raises it (R2-A7), 0.4 enters the suppressed state") {
		tdm::TdmLevel *level = tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		const uint32_t cover = specialization_id(gl, "suppressionresistl1");
		const uint32_t boost = specialization_id(gl, "suppressionboostl1");
		REQUIRE(cover != 0);
		REQUIRE(boost != 0);
		host::GunplayConfig config;
		config.mechanics_cfg = OPENBF3_MECHANICS_CFG;
		config.exact_aim = true;
		core::Result<std::unique_ptr<host::Gunplay>> made = host::Gunplay::create(*level->shared, config);
		REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
		host::Gunplay &g = **made;
		const sim::weapons::SuppressionDef &sd = g.suppression_def();
		REQUIRE(sd.present);
		CHECK(sd.sphere_radius == 1.5f);
		CHECK(sd.decay == 0.5f);
		CHECK(sd.fall_off_delay == 2.0f);
		CHECK(sd.low_threshold == doctest::Approx(0.3f));
		core::Result<std::unique_ptr<sim::CollisionWorld>> world =
				sim::CollisionWorld::create(level->shared->static_world);
		REQUIRE(world.ok());
		g.set_world(**world);
		const std::optional<host::DuelSite> site =
				host::find_duel_site(**world, *level->shared, 30.0f, host::kDuelLaneHalf);
		REQUIRE(site.has_value());
		sim::SoldierMotor motor;
		REQUIRE(motor.init(**world, level->shared->motor).ok());

		const uint8_t assault = uint8_t(host::KitRole::Assault);
		const uint8_t shooter = 0, plain = 1, covered = 2, mate = 3, boosted = 4;
		REQUIRE(g.select_loadout(covered, 2, assault, specialization(cover)));
		REQUIRE(g.select_loadout(boosted, 1, assault, specialization(boost)));
		const sim::Tick spawn = 100;
		std::vector<sim::SoldierState> states(8);
		const float dx = site->target[0] - site->shooter[0], dz = site->target[2] - site->shooter[2];
		const float length = std::hypot(dx, dz);
		const sim::Vec3 side{ dz / length, 0.0f, -dx / length };
		const auto at = [&](float p_side, float p_along) {
			const float back = p_along / length;
			return sim::Vec3{ site->target[0] + side[0] * p_side + dx * back, site->target[1],
				site->target[2] + side[2] * p_side + dz * back };
		};
		const auto place = [&](uint8_t p_slot, uint8_t p_team, const sim::Vec3 &p_feet, uint16_t p_yaw) {
			g.on_spawn(p_slot, assault, p_team, spawn);
			REQUIRE(g.armed(p_slot));
			states[p_slot] = motor.spawn_state(p_feet, p_yaw, 1, spawn, false);
			states[p_slot].flags = uint16_t(states[p_slot].flags | sim::soldier_flags::kGrounded);
		};
		place(shooter, 1, site->shooter, site->shooter_yaw);
		place(plain, 2, at(1.0f, 0.0f), site->shooter_yaw);
		place(covered, 2, at(-1.0f, 0.0f), site->shooter_yaw);
		place(mate, 1, at(1.3f, -4.0f), site->shooter_yaw);
		place(boosted, 1, at(3.0f, -length), site->shooter_yaw);
		const sim::Vec3 aim_point{ site->target[0], site->target[1] + motor.eye_height(states[plain]),
			site->target[2] };
		const sim::Vec3 eye{ site->shooter[0], site->shooter[1] + motor.eye_height(states[shooter]), site->shooter[2] };
		const host::ViewAim view = host::aim_at(eye, aim_point);
		const sim::Vec3 boosted_eye{ states[boosted].position[0],
			states[boosted].position[1] + motor.eye_height(states[boosted]), states[boosted].position[2] };
		const host::ViewAim boosted_view = host::aim_at(boosted_eye, aim_point);

		struct Sink final : host::CombatEventSink {
			uint64_t hits = 0;
			void hit(const net::HitEvent &) override { ++hits; }
			void death(const net::DeathEvent &) override {}
			void detonation(const net::DetonationWire &) override {}
		} sink;
		sim::Tick tick = spawn;
		std::array<bool, 8> firing{};
		const auto step = [&] {
			++tick;
			for (uint8_t s = 0; s < 5; ++s) {
				sim::Command c = sim::hold_command(states[s]);
				c.tick = tick;
				const host::ViewAim &v = s == boosted ? boosted_view : view;
				c.yaw = s == shooter || s == boosted ? sim::quantize_yaw(v.yaw) : states[s].yaw;
				c.pitch = s == shooter || s == boosted ? sim::quantize_pitch(v.pitch) : int16_t(0);
				c.buttons = firing[s] ? sim::buttons::kFire : 0u;
				states[s].tick = tick;
				g.step_soldier(s, c, states[s], states[s]);
			}
			g.step_projectiles(tick, states);
			g.apply_rules(tick, states, sink);
		};
		const auto fire = [&](uint8_t p_slot, uint64_t p_rounds) {
			const uint64_t before = g.stats().shots;
			firing[p_slot] = true;
			for (uint32_t i = 0; i < 120 && g.stats().shots < before + p_rounds; ++i) {
				step();
			}
			firing[p_slot] = false;
			for (uint32_t i = 0; i < 12; ++i) {
				step();
			}
			return g.stats().shots - before;
		};
		for (uint32_t i = 0; i < 90; ++i) {
			step();
		}
		const auto counter = [&](uint8_t p_slot) { return g.suppression_counter(p_slot, tick); };
		const auto about = [](uint32_t p_value, uint32_t p_expected, uint32_t p_rounds) {
			return std::abs(int64_t(p_value) - int64_t(p_expected)) <= int64_t(2 * p_rounds);
		};
		CHECK(counter(plain) == 0);
		REQUIRE(fire(shooter, 1) == 1);
		const uint32_t per_round = counter(plain);
		const uint32_t covered_round = counter(covered);
		REQUIRE(per_round > 0);
		REQUIRE(fire(shooter, 4) == 4);
		const sim::Tick burst = g.suppression(plain).hit_tick;
		std::printf("suppression: 5 near misses at %.1f m: plain %u (%u a round), Cover %u (%u a round), team mate %u, "
					"%llu near misses, %llu hits\n",
				double(length), unsigned(counter(plain)), unsigned(per_round), unsigned(counter(covered)),
				unsigned(covered_round), unsigned(counter(mate)), (unsigned long long)g.stats().near_misses,
				(unsigned long long)sink.hits);
		CHECK(sink.hits == 0);
		CHECK(g.stats().near_misses == 10);
		CHECK(per_round > 3000);
		CHECK(per_round < 7000);
		CHECK(std::abs(int(covered_round) - int(sim::weapons::near_miss_add(per_round, 0.5f, 1.0f))) <= 1);
		CHECK(about(counter(plain), 5 * per_round, 5));
		CHECK(about(counter(covered), 5 * covered_round, 5));
		CHECK(counter(mate) == 0);
		CHECK(counter(shooter) == 0);
		CHECK_FALSE(g.suppressed(plain, tick));
		CHECK(g.suppression_scale(plain, tick) == 0.0f);
		REQUIRE(fire(shooter, 2) == 2);
		const sim::Tick seventh = g.suppression(plain).hit_tick;
		CHECK(about(counter(plain), 7 * per_round, 7));
		CHECK(float(counter(plain)) / 65535.0f >= sd.high_threshold);
		CHECK(g.suppressed(plain, tick));
		CHECK_FALSE(g.suppressed(covered, tick));
		CHECK(g.suppression_scale(plain, tick) ==
				doctest::Approx(
						std::log10(1.0f + 9.0f * sim::weapons::suppression_level(sd, g.suppression(plain), tick))));
		CHECK(g.suppression_scale(plain, tick) > 0.0f);
		CHECK(burst < seventh);

		const uint16_t stored = g.suppression(plain).counter;
		CHECK(g.suppression_counter(plain, seventh + 2 * sim::kSimHz) == stored);
		CHECK(g.suppression_counter(plain, seventh + 2 * sim::kSimHz + 30) == stored - 2500);
		while (tick < seventh + 4 * sim::kSimHz) {
			step();
		}
		CHECK(counter(plain) == 0);
		CHECK_FALSE(g.suppressed(plain, tick));

		const uint32_t boosted_round = sim::weapons::near_miss_add(per_round, 1.0f, 1.5f);
		const auto respawn = [&](uint8_t p_slot, const host::LoadoutChoice &p_choice) {
			REQUIRE(g.select_loadout(p_slot, 1, assault, p_choice));
			g.on_spawn(p_slot, assault, 1, tick);
		};
		const auto quiet = [&] {
			const sim::Tick until = tick + 3 * sim::kSimHz;
			while (tick < until) {
				step();
			}
			REQUIRE(counter(plain) == 0);
		};
		respawn(shooter, specialization(boost));
		CHECK(g.effects(shooter)[core::gameplay::SpecializationTarget::SuppressionBoost] == 1.5f);
		REQUIRE(fire(shooter, 1) == 1);
		CHECK(about(counter(plain), boosted_round, 1));
		const uint32_t boosted_first = counter(plain);
		quiet();

		firing[shooter] = true;
		const uint64_t shots = g.stats().shots;
		for (uint32_t i = 0; i < 120 && g.stats().shots == shots; ++i) {
			step();
		}
		firing[shooter] = false;
		REQUIRE(g.stats().shots == shots + 1);
		CHECK(counter(plain) == 0);
		respawn(shooter, host::LoadoutChoice{});
		CHECK(g.effects(shooter)[core::gameplay::SpecializationTarget::SuppressionBoost] == 1.0f);
		for (uint32_t i = 0; i < 12; ++i) {
			step();
		}
		CHECK(about(counter(plain), boosted_first, 1));
		quiet();
		REQUIRE(fire(shooter, 1) == 1);
		CHECK(about(counter(plain), per_round, 1));
		tdm::check_install_unchanged(*level);
	}

	TEST_CASE("pitch: the server clamps a command's pitch to the active weapon's aiming pose limits") {
		tdm::TdmLevel *level = tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const host::GunplayLevel &gl = *level->shared->gunplay;
		std::unique_ptr<host::Gunplay> g = make_gunplay(*level);
		g->on_spawn(0, uint8_t(host::KitRole::Assault), 1, 100);
		REQUIRE(g->armed(0));
		const sw::SoldierWeaponsState &w = g->weapons(0);
		REQUIRE(w.slots[w.active].def < gl.defs.size());
		const core::gameplay::WeaponAiming &aiming = gl.defs[w.slots[w.active].def].aiming;
		REQUIRE(aiming.present);
		const int16_t up = sim::quantize_pitch(85.0f * core::kDegToRadF);
		const int16_t down = sim::quantize_pitch(-70.0f * core::kDegToRadF);
		const auto pitched = [](float p_degrees) {
			sim::Command c;
			c.pitch = sim::quantize_pitch(p_degrees * core::kDegToRadF);
			return c;
		};
		for (const sim::Pose pose : { sim::Pose::Stand, sim::Pose::Crouch, sim::Pose::Prone }) {
			CAPTURE(int(pose));
			CHECK(aiming.poses[size_t(pose)].min_pitch_deg == -70.0f);
			CHECK(aiming.poses[size_t(pose)].max_pitch_deg == 85.0f);
			CHECK(g->clamp_pitch(0, pitched(89.0f), pose).pitch == up);
			CHECK(g->clamp_pitch(0, pitched(-89.0f), pose).pitch == down);
			CHECK(g->clamp_pitch(0, pitched(30.0f), pose).pitch == pitched(30.0f).pitch);
		}
		CHECK(g->clamp_pitch(5, pitched(89.0f), sim::Pose::Stand).pitch == pitched(89.0f).pitch);

		tdm::TdmRunConfig c;
		c.bots = 0;
		c.max_ticks = 900;
		c.hashes = false;
		int16_t highest = INT16_MIN, lowest = INT16_MAX;
		uint32_t alive_ticks = 0;
		c.on_tick = [&](sim::Tick p_now, host::GameServer &r_server, tdm::ScriptedPeer *p_peer) {
			if (p_peer == nullptr || p_peer->slot() < 0) {
				return;
			}
			const sim::SoldierState *own = r_server.soldier(uint32_t(p_peer->slot()));
			if (!tdm::is_alive(own)) {
				return;
			}
			++alive_ticks;
			highest = std::max(highest, own->pitch);
			lowest = std::min(lowest, own->pitch);
			sim::Command cmd = pitched((p_now / 60) % 2 == 0 ? 89.0f : -89.0f);
			cmd.yaw = own->yaw;
			cmd.pose = own->target_pose;
			p_peer->command(cmd);
		};
		core::Result<tdm::TdmRunResult> run = tdm::run_tdm(*level, c);
		REQUIRE_MESSAGE(run.ok(), (run.ok() ? std::string() : run.error().message));
		REQUIRE_MESSAGE(run->failure.empty(), run->failure);
		std::printf("pitch: %u alive ticks, server pitch %d..%d (limits %d..%d of %d)\n", alive_ticks, int(lowest),
				int(highest), int(down), int(up), int(sim::kPitchLimit));
		REQUIRE(alive_ticks > 120);
		CHECK(highest == up);
		CHECK(lowest == down);
		tdm::check_install_unchanged(*level);
	}
}
