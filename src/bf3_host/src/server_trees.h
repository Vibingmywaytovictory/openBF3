#pragma once

#include "bf3/core/gameplay/tree_break.h"
#include "bf3/core/gameplay/tree_rig.h"
#include "bf3/core/result.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/static_drops.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/tree_parts.h"
#include "bf3/sim/vehicle_world.h"
#include "bf3/sim/weapons/ballistics.h"
#include "bf3/sim/weapons/weapon_sim_def.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace bf3::host {

struct ServerTreeStats {
	uint64_t bullet_hits = 0;
	uint64_t damaging_hits = 0;
	uint64_t missile_hits = 0;
	uint64_t explosion_hits = 0;
	uint64_t collisions = 0;
	uint64_t part_collisions = 0;
	uint64_t breaks = 0;
	uint64_t splits = 0;
	uint64_t rips = 0;
	uint64_t collision_rips = 0;
	uint64_t uproots = 0;
	uint64_t part_failures = 0;
	uint64_t messages = 0;
};

struct TreeMessage {
	std::vector<uint8_t> bytes;
	bool reliable = false;
};

struct TreeMover {
	uint32_t slot = 0;
	std::shared_ptr<const sim::VehicleModel> model;
	sim::TreePartMover pose;
};

class ServerTrees {
public:
	core::Status configure(std::shared_ptr<const core::gameplay::LevelTrees> p_trees,
			std::shared_ptr<const sim::StaticWorldShapes> p_shapes, size_t p_slots);
	bool on() const { return parts_ != nullptr; }

	void attach(sim::CollisionWorld *p_world, sim::VehicleWorld *p_vehicles);
	void take(const sim::weapons::ProjectileStepOutput &p_out, const sim::weapons::WeaponTable &p_table);
	void collide(std::span<const sim::VehicleObjectContact> p_contacts);
	bool passes(const sim::VehicleObjectContact &p_contact) const;
	void move(std::span<const TreeMover> p_movers);
	std::optional<core::gameplay::TreeBreak> hit(size_t p_tree, const core::gameplay::TreeImpact &p_impact);
	void step(sim::Tick p_tick);
	void reset(size_t p_slot);
	std::vector<TreeMessage> messages(size_t p_slot, sim::Tick p_tick);

	std::optional<size_t> tree_of(uint32_t p_object) const;
	std::optional<size_t> tree_near(const sim::Vec3 &p_point) const;
	sim::Vec3 stem_point(size_t p_tree) const;
	size_t trees() const { return damage_.size(); }
	const core::gameplay::TreeDamage *damage(size_t p_tree) const {
		return damage_[p_tree] ? &*damage_[p_tree] : nullptr;
	}
	size_t object(size_t p_tree) const { return trees_->objects[p_tree]; }
	std::span<const net::TreeBreakWire> breaks() const { return wires_; }
	std::optional<sim::TreePartPose> part_pose(size_t p_entry) const;
	std::optional<sim::TreePartPose> node_pose(size_t p_tree, uint32_t p_node) const;
	const std::shared_ptr<sim::StaticDrops> &drops() const { return drops_; }
	bool stump(size_t p_tree) const;
	bool moving() const;
	const ServerTreeStats &stats() const { return stats_; }

private:
	struct Entry {
		size_t tree = 0;
		uint32_t node = 0;
		uint32_t part = 0;
		core::gameplay::TreeBreakParts shape;
		float age = 0.0f;
		bool ripped = false;
		bool settled = false;
		bool moved = false;
	};
	struct Viewer {
		uint32_t sent = 0;
		bool posed = false;
	};
	struct Stump {
		uint32_t part = 0;
		core::gameplay::TreePartBox box;
	};

	void impact(const sim::weapons::ImpactEvent &p_impact, const sim::weapons::WeaponTable &p_table);
	void detonation(const sim::weapons::DetonationEvent &p_detonation, const sim::weapons::WeaponTable &p_table);
	void touch(const sim::TreePartContact &p_contact);
	void split(size_t p_entry, uint32_t p_joint, const sim::Vec3 &p_point);
	void rip(size_t p_entry, bool p_collision);
	void uproot(size_t p_tree, const sim::Vec3 &p_point);
	void place_stump(size_t p_tree, const core::gameplay::TreePartBox &p_box);
	void clear_stump(size_t p_tree);
	sim::TreePartSpec spec(const core::gameplay::TreePartBox &p_box) const;
	std::optional<core::gameplay::TreeImpact> collision_impact(
			const sim::VehicleObjectContact &p_contact, size_t p_tree) const;
	net::TreePartWire part_wire(const Entry &p_entry) const;

	std::shared_ptr<const core::gameplay::LevelTrees> trees_;
	std::vector<std::optional<core::gameplay::TreeDamage>> damage_;
	std::vector<sim::SurfaceTag> trunk_tags_;
	std::unordered_map<uint32_t, size_t> tree_of_object_;
	std::unique_ptr<sim::TreePartWorld> parts_;
	std::shared_ptr<sim::StaticDrops> drops_;
	sim::CollisionWorld *world_ = nullptr;
	sim::VehicleWorld *vehicles_ = nullptr;
	std::vector<std::optional<Stump>> stumps_;
	std::vector<Entry> entries_;
	std::vector<net::TreeBreakWire> wires_;
	std::vector<Viewer> viewers_;
	std::vector<uint32_t> movers_;
	uint32_t next_part_ = 0;
	sim::Tick last_step_ = 0;
	ServerTreeStats stats_;
};

}
