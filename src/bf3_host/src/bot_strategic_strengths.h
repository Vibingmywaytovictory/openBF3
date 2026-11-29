#pragma once

#include "bf3/ai/knowledge/knowledge_context.h"
#include "bf3/host/kits.h"
#include "bot_weapon_relations.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace bf3::sim::weapons {
struct WeaponTable;
}

namespace bf3::host {

struct GunplayLevel;
struct LevelVehicleKind;
struct TdmShared;

using StrategicRow = std::array<int, ai::kStrategicStrengthCount>;
using StrategicRelation = std::array<float, ai::kStrategicStrengthCount>;

struct Bf2KitRelation {
	const char *name;
	std::array<StrengthClass, 2> signature;
	StrategicRelation relation;
};

std::span<const Bf2KitRelation> bf2_kit_relations();
const StrategicRelation &soldier_strategic_relation();
const StrategicRelation &wheeled_hull_strategic_relation();
const StrategicRelation &tracked_hull_strategic_relation();
const StrategicRelation &crew_seat_strategic_relation();

struct StrategicStrengths {
	int scale = 0;
	std::array<StrategicRelation, kKitCount> kit_relations{};
	std::array<uint8_t, kKitCount> kit_matches{};
	std::array<StrategicRow, kKitCount> kits{};
	StrategicRow soldier{};
	StrategicRow wheeled_hull{};
	StrategicRow tracked_hull{};
	StrategicRow crew_seat{};

	StrategicRow seat(const LevelVehicleKind &p_kind, size_t p_seat) const;
};

StrategicRelation kit_strategic_relation(std::span<const StrengthClass> p_kit_classes, uint8_t &r_matches);
StrategicStrengths derive_strategic_strengths(const sim::weapons::WeaponTable &p_table, const GunplayLevel &p_gunplay,
		std::span<const LevelVehicleKind> p_kinds);
std::string format_strategic_strengths(const StrategicStrengths &p_strengths);
StrategicRow unit_strategic_strengths(const TdmShared &p_shared, uint8_t p_slot);

}
