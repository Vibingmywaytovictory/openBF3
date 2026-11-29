#include "bot_strategic_strengths.h"

#include "bf3/host/gunplay.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/server_view.h"
#include "bf3/sim/weapons/weapon_sim_def.h"
#include "tdm_bot_shared.h"
#include "vehicles/server_vehicles.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace bf3::host {

namespace {

constexpr int kMostStrategicScale = 64;
constexpr float kWhole = 1.0e-4f;

// STAND-IN: each BF2 kit's attack and defence in soldiers (kitTemplate over the soldier template, vanilla BF2's Kits
// AI), with the weapon classes that mark it. Settle: BF3 multiplayer AI strategic strengths, not in the install.
constexpr std::array<Bf2KitRelation, 7> kBf2Kits{ {
		{ "assault", { StrengthClass::GrenadeLauncher, StrengthClass::None }, { 2.0f, 3.0f } },
		{ "medic", { StrengthClass::Medkit, StrengthClass::Defibrillator }, { 1.0f, 2.0f } },
		{ "support", { StrengthClass::Lmg, StrengthClass::AmmoKit }, { 2.0f, 3.0f } },
		{ "engineer", { StrengthClass::RepairTool, StrengthClass::None }, { 1.0f, 2.0f } },
		{ "anti-tank", { StrengthClass::AtLauncher, StrengthClass::None }, { 2.0f, 2.0f } },
		{ "sniper", { StrengthClass::Sniper, StrengthClass::None }, { 2.0f, 1.0f } },
		{ "special-forces", { StrengthClass::Explosive, StrengthClass::None }, { 2.0f, 2.0f } },
} };
// STAND-IN: BF2's soldier template, its wheeled land hulls (jeeps and APCs), its tracked hulls (tanks and AA) and every
// land crew seat, in soldiers, from vanilla BF2's AI templates. Settle: as above.
constexpr StrategicRelation kSoldier{ 1.0f, 1.0f };
constexpr StrategicRelation kWheeledHull{ 1.0f, 0.0f };
constexpr StrategicRelation kTrackedHull{ 3.0f, 3.0f };
constexpr StrategicRelation kCrewSeat{ 1.0f, 1.0f };

bool marks(const Bf2KitRelation &p_kit, StrengthClass p_class) {
	return p_class != StrengthClass::None &&
			std::find(p_kit.signature.begin(), p_kit.signature.end(), p_class) != p_kit.signature.end();
}

bool whole(float p_value) {
	return std::fabs(p_value - std::round(p_value)) < kWhole;
}

StrategicRow scaled(const StrategicRelation &p_relation, int p_scale) {
	StrategicRow out{};
	for (size_t i = 0; i < out.size(); ++i) {
		out[i] = int(std::lround(p_relation[i] * float(p_scale)));
	}
	return out;
}

void add_class(std::vector<StrengthClass> &r_classes, const sim::weapons::WeaponTable &p_table,
		const GunplayLevel &p_gunplay, std::span<const LevelVehicleKind> p_kinds, uint16_t p_def) {
	if (p_def >= p_table.defs.size()) {
		return;
	}
	const StrengthClass c = soldier_strength_class(p_gunplay, p_def, p_table.defs[p_def], p_kinds);
	if (std::find(r_classes.begin(), r_classes.end(), c) == r_classes.end()) {
		r_classes.push_back(c);
	}
}

// WHY: the loadout catalog lists every weapon a kit may pick; the default loadouts stand in when it is not loaded.
std::vector<StrengthClass> kit_classes(const sim::weapons::WeaponTable &p_table, const GunplayLevel &p_gunplay,
		std::span<const LevelVehicleKind> p_kinds, uint8_t p_kit) {
	std::vector<StrengthClass> out;
	for (size_t team = 0; team < kKitTeams; ++team) {
		if (!p_gunplay.loadouts.empty()) {
			for (const std::vector<LoadoutItem> &slot : p_gunplay.loadouts.kits[team][p_kit].slots) {
				for (const LoadoutItem &item : slot) {
					add_class(out, p_table, p_gunplay, p_kinds, item.def);
				}
			}
			continue;
		}
		for (const KitLoadout &kit : p_gunplay.kits.loadouts[team]) {
			if (kit.kit != p_kit) {
				continue;
			}
			for (const uint16_t def : kit.defs) {
				add_class(out, p_table, p_gunplay, p_kinds, def);
			}
		}
	}
	return out;
}

}

std::span<const Bf2KitRelation> bf2_kit_relations() {
	return kBf2Kits;
}

const StrategicRelation &soldier_strategic_relation() {
	return kSoldier;
}

const StrategicRelation &wheeled_hull_strategic_relation() {
	return kWheeledHull;
}

const StrategicRelation &tracked_hull_strategic_relation() {
	return kTrackedHull;
}

const StrategicRelation &crew_seat_strategic_relation() {
	return kCrewSeat;
}

// INFERRED: a BF3 kit relates as the mean of the BF2 kits whose marking weapon classes it carries (its own merged
// roles), else as the soldier template. Settle: BF3 multiplayer AI kit templates.
StrategicRelation kit_strategic_relation(std::span<const StrengthClass> p_kit_classes, uint8_t &r_matches) {
	StrategicRelation sum{};
	r_matches = 0;
	for (const Bf2KitRelation &kit : kBf2Kits) {
		if (std::none_of(p_kit_classes.begin(), p_kit_classes.end(),
					[&](StrengthClass p_class) { return marks(kit, p_class); })) {
			continue;
		}
		++r_matches;
		for (size_t i = 0; i < sum.size(); ++i) {
			sum[i] += kit.relation[i];
		}
	}
	if (r_matches == 0) {
		return kSoldier;
	}
	for (float &v : sum) {
		v /= float(r_matches);
	}
	return sum;
}

// INFERRED: the strategic strengths are the relations times the smallest whole scale at which every row is whole, as
// the pin stores them as ints. Settle: BF3 multiplayer AI strategic strengths.
StrategicStrengths derive_strategic_strengths(const sim::weapons::WeaponTable &p_table, const GunplayLevel &p_gunplay,
		std::span<const LevelVehicleKind> p_kinds) {
	StrategicStrengths out;
	for (uint8_t k = 0; k < kKitCount; ++k) {
		const std::vector<StrengthClass> classes = kit_classes(p_table, p_gunplay, p_kinds, k);
		out.kit_relations[k] = kit_strategic_relation(classes, out.kit_matches[k]);
	}
	std::vector<StrategicRelation> rows(out.kit_relations.begin(), out.kit_relations.end());
	rows.insert(rows.end(), { kSoldier, kWheeledHull, kTrackedHull, kCrewSeat });
	for (out.scale = 1; out.scale < kMostStrategicScale; ++out.scale) {
		const bool all_whole = std::all_of(rows.begin(), rows.end(), [&](const StrategicRelation &p_row) {
			return std::all_of(
					p_row.begin(), p_row.end(), [&](float p_value) { return whole(p_value * float(out.scale)); });
		});
		if (all_whole) {
			break;
		}
	}
	for (uint8_t k = 0; k < kKitCount; ++k) {
		out.kits[k] = scaled(out.kit_relations[k], out.scale);
	}
	out.soldier = scaled(kSoldier, out.scale);
	out.wheeled_hull = scaled(kWheeledHull, out.scale);
	out.tracked_hull = scaled(kTrackedHull, out.scale);
	out.crew_seat = scaled(kCrewSeat, out.scale);
	return out;
}

// INFERRED: a BF3 hull relates as BF2's of its running gear, as BF2's carriers are all wheeled and its armour all
// tracked. Settle: BF3 multiplayer AI hull templates.
StrategicRow StrategicStrengths::seat(const LevelVehicleKind &p_kind, size_t p_seat) const {
	if (p_seat != 0) {
		return crew_seat;
	}
	return p_kind.model != nullptr && land_tracked(*p_kind.model) ? tracked_hull : wheeled_hull;
}

std::string format_strategic_strengths(const StrategicStrengths &p_strengths) {
	std::string out;
	char line[160];
	std::snprintf(line, sizeof(line), "scale %d\n", p_strengths.scale);
	out += line;
	for (uint8_t k = 0; k < kKitCount; ++k) {
		std::snprintf(line, sizeof(line), "kit %s: %u BF2 kits, relation %.2f %.2f, strengths %d %d\n",
				kit_role_name(KitRole(k)), unsigned(p_strengths.kit_matches[k]),
				double(p_strengths.kit_relations[k][0]), double(p_strengths.kit_relations[k][1]),
				p_strengths.kits[k][0], p_strengths.kits[k][1]);
		out += line;
	}
	const std::pair<const char *, const StrategicRow *> fixed[] = { { "soldier", &p_strengths.soldier },
		{ "wheeled hull", &p_strengths.wheeled_hull }, { "tracked hull", &p_strengths.tracked_hull },
		{ "crew seat", &p_strengths.crew_seat } };
	for (const auto &[name, row] : fixed) {
		std::snprintf(line, sizeof(line), "%s: strengths %d %d\n", name, (*row)[0], (*row)[1]);
		out += line;
	}
	return out;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/AIObjectUnit.cpp @c47317b (a soldier's strategic strengths are
// his kit template's, any other unit's its own template's; each seat of a vehicle is its own unit).
StrategicRow unit_strategic_strengths(const TdmShared &p_shared, uint8_t p_slot) {
	const StrategicStrengths &s = p_shared.strategic_strengths;
	const ServerVehicles *vehicles = p_shared.host.view != nullptr ? p_shared.host.view->server_vehicles() : nullptr;
	if (const std::optional<VehicleSeat> seat = vehicles != nullptr ? vehicles->seat_of(p_slot) : std::nullopt) {
		return s.seat(vehicles->level()->kinds[vehicles->level()->spawners[seat->vehicle].kind], seat->seat);
	}
	const uint8_t kit = p_shared.host.view != nullptr ? p_shared.host.view->kit(p_slot) : kKitCount;
	return kit < kKitCount ? s.kits[kit] : s.soldier;
}

}
