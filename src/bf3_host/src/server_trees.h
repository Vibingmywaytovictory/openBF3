#pragma once

#include "bf3/core/gameplay/tree_break.h"
#include "bf3/core/gameplay/tree_rig.h"
#include "bf3/core/result.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/tree_parts.h"
#include "bf3/sim/weapons/ballistics.h"
#include "bf3/sim/weapons/weapon_sim_def.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace bf3::host {

struct ServerTreeStats {
	uint64_t bullet_hits = 0;
	uint64_t damaging_hits = 0;
	uint64_t missile_hits = 0;
	uint64_t explosion_hits = 0;
	uint64_t breaks = 0;
	uint64_t rips = 0;
	uint64_t part_failures = 0;
	uint64_t messages = 0;
};

struct TreeMessage {
	std::vector<uint8_t> bytes;
	bool reliable = false;
};

class ServerTrees {
public:
	core::Status configure(std::shared_ptr<const core::gameplay::LevelTrees> p_trees,
			std::shared_ptr<const sim::StaticWorldShapes> p_shapes, size_t p_slots);
	bool on() const { return parts_ != nullptr; }

	void take(const sim::weapons::ProjectileStepOutput &p_out, const sim::weapons::WeaponTable &p_table);
	std::optional<core::gameplay::TreeBreak> hit(size_t p_tree, const core::gameplay::TreeImpact &p_impact);
	void step(sim::Tick p_tick);
	void reset(size_t p_slot);
	std::vector<TreeMessage> messages(size_t p_slot, sim::Tick p_tick);

	std::optional<size_t> tree_at(const sim::Vec3 &p_point) const;
	sim::Vec3 stem_point(size_t p_tree) const;
	size_t trees() const { return damage_.size(); }
	const core::gameplay::TreeDamage *damage(size_t p_tree) const {
		return damage_[p_tree] ? &*damage_[p_tree] : nullptr;
	}
	size_t object(size_t p_tree) const { return trees_->objects[p_tree]; }
	std::span<const net::TreeBreakWire> breaks() const { return wires_; }
	std::optional<sim::TreePartPose> part_pose(size_t p_entry) const;
	const ServerTreeStats &stats() const { return stats_; }

private:
	struct Box {
		sim::Vec3 low{};
		sim::Vec3 high{};
	};
	struct Entry {
		size_t tree = 0;
		uint32_t node = 0;
		uint32_t part = 0;
		float age = 0.0f;
		bool ripped = false;
		bool settled = false;
		bool moved = false;
	};
	struct Viewer {
		uint32_t sent = 0;
		bool posed = false;
	};

	void impact(const sim::weapons::ImpactEvent &p_impact, const sim::weapons::WeaponTable &p_table);
	void detonation(const sim::weapons::DetonationEvent &p_detonation, const sim::weapons::WeaponTable &p_table);
	net::TreePartWire part_wire(const Entry &p_entry) const;

	std::shared_ptr<const core::gameplay::LevelTrees> trees_;
	std::vector<std::optional<core::gameplay::TreeDamage>> damage_;
	std::vector<Box> boxes_;
	std::unique_ptr<sim::TreePartWorld> parts_;
	std::vector<Entry> entries_;
	std::vector<net::TreeBreakWire> wires_;
	std::vector<Viewer> viewers_;
	sim::Tick last_step_ = 0;
	ServerTreeStats stats_;
};

}
