#pragma once

#include "bf3/core/gameplay/tree_break.h"
#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/net/protocol.h"
#include "bf3/present/presentation_events.h"
#include "bf3/render/tree_wind.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace bf3::host {
struct PresentationFrame;
}

namespace bf3::godot_side {

struct TreeBreakStats {
	uint64_t breaks = 0;
	uint64_t rips = 0;
	uint64_t splits = 0;
	uint64_t uproots = 0;
	uint64_t poses = 0;
	uint64_t unknown = 0;
	uint64_t bends = 0;
	uint64_t restores = 0;
	float largest_tilt_degrees = 0.0f;
};

class TreeBreaks {
public:
	void reset(const bf3::render::LevelTrees *p_trees);
	void take(const bf3::host::PresentationFrame &p_frame, bf3::render::TreeForest &r_forest);
	void blend(float p_dt, bf3::render::TreeForest &r_forest);
	void bend(std::span<const bf3::present::PresentEvent> p_events,
			std::span<const bf3::core::gameplay::WeaponDef> p_defs,
			std::span<const bf3::core::gameplay::WeaponDef> p_vehicle_defs, bf3::render::TreeForest &r_forest);

	size_t parts() const { return parts_.size(); }
	std::optional<bf3::core::Transform> pose(uint32_t p_object, uint32_t p_node) const;
	const TreeBreakStats &stats() const { return stats_; }
	std::string describe_parts() const;

private:
	struct Part {
		size_t tree = 0;
		uint32_t node = 0;
		bf3::core::gameplay::TreeBreakParts shape;
		bf3::core::Vec3 position;
		std::array<float, 4> rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
		std::optional<bf3::net::TreePartWire> target;
		bool posed = false;
		bool ripped = false;
	};

	void apply(const bf3::net::TreeBreakWire &p_wire, bf3::render::TreeForest &r_forest);
	void restore(bf3::render::TreeForest &r_forest);
	Part *find(uint32_t p_object, uint32_t p_node);

	const bf3::render::LevelTrees *trees_ = nullptr;
	std::unordered_map<uint64_t, size_t> tree_of_object_;
	std::unordered_map<size_t, std::vector<uint8_t>> nodes_;
	std::vector<Part> parts_;
	uint32_t breaks_taken_ = 0;
	uint64_t poses_taken_ = 0;
	uint32_t epoch_ = 0;
	TreeBreakStats stats_;
};

}
