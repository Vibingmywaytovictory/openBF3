#pragma once

#include "bf3/core/gameplay/tree_break.h"
#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/net/protocol.h"
#include "bf3/present/presentation_events.h"
#include "bf3/render/tree_wind.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bf3::host {
struct PresentationFrame;
struct PresentedTreeContact;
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
	uint64_t collisions = 0;
	uint64_t effects = 0;
	uint64_t effects_started = 0;
	uint64_t effects_failed = 0;
	float largest_tilt_degrees = 0.0f;
};

struct TreeEffect {
	std::string_view blueprint;
	bf3::core::Transform transform;
	size_t tree = 0;
};

class TreeBreaks {
public:
	void reset(const bf3::render::LevelTrees *p_trees);
	bool take(const bf3::host::PresentationFrame &p_frame, bf3::render::TreeForest &r_forest);
	void blend(float p_dt, bf3::render::TreeForest &r_forest);
	void bend(std::span<const bf3::present::PresentEvent> p_events,
			std::span<const bf3::core::gameplay::WeaponDef> p_defs,
			std::span<const bf3::core::gameplay::WeaponDef> p_vehicle_defs, bf3::render::TreeForest &r_forest);
	void forest_effects(const bf3::render::TreeForest &p_forest);

	size_t parts() const { return parts_.size(); }
	std::optional<bf3::core::Transform> pose(uint32_t p_object, uint32_t p_node) const;
	const TreeBreakStats &stats() const { return stats_; }
	std::string describe_parts() const;
	std::span<const TreeEffect> effects() const { return effects_; }
	void clear_effects() { effects_.clear(); }
	void drain_effects(const std::function<bool(const TreeEffect &)> &p_in_range,
			const std::function<void(const TreeEffect &)> &p_spawn);
	size_t pending_effects() const { return pending_.size(); }
	void clear_pending_effects() { pending_.clear(); }
	void started(const TreeEffect &p_effect, bool p_ok);
	std::string describe_effects() const;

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

	void apply(const bf3::net::TreeBreakWire &p_wire, bool p_replay, bf3::render::TreeForest &r_forest);
	void restore(bf3::render::TreeForest &r_forest);
	void contact(const bf3::host::PresentedTreeContact &p_contact, bf3::render::TreeForest &r_forest);
	Part *find(uint32_t p_object, uint32_t p_node);
	bool live_parts(size_t p_tree) const;
	const bf3::core::gameplay::TreeEffects *names(size_t p_tree) const;
	void spawn(size_t p_tree, std::string bf3::core::gameplay::TreeEffects::*p_effect,
			const bf3::core::Transform &p_transform);
	bf3::core::Transform placement(size_t p_tree) const;
	bf3::core::Transform node_frame(size_t p_tree, uint32_t p_node, const bf3::render::TreeForest &p_forest) const;

	const bf3::render::LevelTrees *trees_ = nullptr;
	std::unordered_map<uint64_t, size_t> tree_of_object_;
	std::unordered_map<size_t, std::vector<uint8_t>> nodes_;
	std::vector<Part> parts_;
	std::vector<uint8_t> uprooted_;
	std::vector<TreeEffect> effects_;
	std::vector<TreeEffect> pending_;
	std::map<std::string, uint64_t, std::less<>> started_by_name_;
	uint32_t breaks_taken_ = 0;
	uint64_t poses_taken_ = 0;
	uint64_t contacts_taken_ = 0;
	uint32_t epoch_ = 0;
	TreeBreakStats stats_;
};

}
