#pragma once

#include "bf3/core/gameplay/logic_graph.h"
#include "bf3/core/result.h"
#include "bf3/sim/logic/conquest_rules.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bf3::core::gameplay {
class LogicWorld;
}
namespace bf3::core::level {
class World;
}

namespace bf3::sim::logic {

inline constexpr size_t kMaxConquestNodes = 1024;

struct ConquestSpawnerData {
	uint32_t node = core::gameplay::kNoLogicIndex;
	bool vehicle = false;
	uint32_t level_object = core::gameplay::kNoLogicIndex;
	SpawnerGate gate;
};

struct ConquestPointData {
	uint32_t node = core::gameplay::kNoLogicIndex;
	uint32_t level_object = core::gameplay::kNoLogicIndex;
	CapturePointParams params;
	std::string location_sid;
	bool placed = false;
	std::vector<uint32_t> spawners;
};

struct ConquestCounterData {
	uint32_t node = core::gameplay::kNoLogicIndex;
	TicketCounterParams params;
};

struct ConquestAreaData {
	uint32_t node = core::gameplay::kNoLogicIndex;
	CombatAreaParams params;
	std::vector<std::array<float, 2>> polygon;
};

struct ConquestParams {
	std::vector<ConquestPointData> points;
	std::vector<ConquestCounterData> counters;
	std::vector<ConquestAreaData> areas;
	std::vector<ConquestSpawnerData> spawners;
	std::vector<MapMarkerParams> markers;
	std::vector<std::string> notes;

	const ConquestSpawnerData *spawner(uint32_t p_node) const;
};

core::Result<std::shared_ptr<const ConquestParams>> read_conquest_params(const core::gameplay::LogicWorld &p_world,
		const core::gameplay::LogicGraph &p_graph, const core::level::World *p_level);

std::optional<uint32_t> placed_logic_node(const core::gameplay::LogicGraph &p_graph, const core::level::World &p_level,
		uint32_t p_object, core::gameplay::LogicTypeId p_type);

struct PlacedLogicKey {
	core::Guid entity;
	core::Guid reference;
	std::vector<core::Guid> chain;
};

std::optional<PlacedLogicKey> placed_logic_key(const core::level::World &p_level, uint32_t p_object);
std::optional<uint32_t> logic_node_of_key(
		const core::gameplay::LogicGraph &p_graph, const PlacedLogicKey &p_key, core::gameplay::LogicTypeId p_type);
}
