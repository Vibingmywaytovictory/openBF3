#pragma once

#include "bf3/core/gameplay/tree_break.h"
#include "bf3/core/gameplay/tree_rig.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/static_drops.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/vehicle_world.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace bf3::host {

class ClientTreeCollision {
public:
	void configure(std::shared_ptr<const core::gameplay::LevelTrees> p_trees, const sim::StaticWorldShapes *p_shapes);
	void attach(sim::CollisionWorld *p_world, sim::VehicleWorld *p_vehicles);
	void apply(std::span<const net::TreeBreakWire> p_breaks, uint32_t p_epoch = 0);

	const std::shared_ptr<sim::StaticDrops> &drops() const { return drops_; }
	size_t applied() const { return applied_; }
	size_t stumps() const;

private:
	void place_stump(size_t p_tree, const core::gameplay::TreePartBox &p_box);
	void clear_stump(size_t p_tree);

	std::shared_ptr<const core::gameplay::LevelTrees> trees_;
	std::vector<std::optional<core::gameplay::TreeDamage>> damage_;
	std::vector<sim::SurfaceTag> trunk_tags_;
	std::vector<std::optional<core::gameplay::TreePartBox>> stumps_;
	std::unordered_map<uint32_t, size_t> tree_of_object_;
	std::shared_ptr<sim::StaticDrops> drops_ = std::make_shared<sim::StaticDrops>();
	sim::CollisionWorld *world_ = nullptr;
	sim::VehicleWorld *vehicles_ = nullptr;
	size_t applied_ = 0;
	uint32_t epoch_ = 0;
};

}
