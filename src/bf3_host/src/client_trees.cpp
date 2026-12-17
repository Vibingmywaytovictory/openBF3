#include "client_trees.h"

#include <algorithm>

namespace bf3::host {

namespace gp = core::gameplay;

void ClientTreeCollision::configure(
		std::shared_ptr<const gp::LevelTrees> p_trees, const sim::StaticWorldShapes *p_shapes) {
	trees_ = std::move(p_trees);
	damage_.clear();
	trunk_tags_.clear();
	stumps_.clear();
	tree_of_object_.clear();
	drops_->clear();
	applied_ = 0;
	epoch_ = 0;
	if (trees_ == nullptr) {
		return;
	}
	for (size_t t = 0; t < trees_->trees.size(); ++t) {
		const gp::TreePlacement &tree = trees_->trees[t];
		const std::shared_ptr<const gp::TreeRig> &rig = trees_->rigs[tree.rig];
		const std::optional<gp::TreeBreakData> &d = trees_->breaks[tree.rig];
		tree_of_object_.emplace(uint32_t(trees_->objects[t]), t);
		damage_.push_back(rig != nullptr && d ? std::optional<gp::TreeDamage>(gp::TreeDamage(rig, *d, tree.transform))
											  : std::nullopt);
	}
	trunk_tags_.assign(damage_.size(), sim::SurfaceTag{});
	stumps_.assign(damage_.size(), std::nullopt);
	if (p_shapes == nullptr) {
		return;
	}
	// STAND-IN: a stump box takes the first Collision-body tag of its tree's own triangles. Settle: the stump part's
	// material from the part creator (notes R15-VG-split S1d).
	std::vector<uint8_t> tagged(damage_.size(), 0);
	for (size_t i = 0; i < p_shapes->tile_count(); ++i) {
		for (uint32_t t = 0; t < p_shapes->tile(i).tags; ++t) {
			const auto it = tree_of_object_.find(p_shapes->object(i, t));
			const sim::SurfaceTag &tag = p_shapes->tag(i, t);
			if (it != tree_of_object_.end() && tagged[it->second] == 0 &&
					tag.body == uint8_t(sim::StaticLayer::Collision)) {
				trunk_tags_[it->second] = tag;
				tagged[it->second] = 1;
			}
		}
	}
}

// SOURCE: notes R13-VG-nodes N0 and R15-VG-split S1b and S6: a client applies the replicated breaks with the same
// routines, so its own worlds lose the broken tree's body and hold its stump until an uproot.
void ClientTreeCollision::attach(sim::CollisionWorld *p_world, sim::VehicleWorld *p_vehicles) {
	world_ = p_world;
	vehicles_ = p_vehicles;
	if (world_ != nullptr) {
		world_->set_drops(drops_);
	}
	if (vehicles_ != nullptr) {
		vehicles_->set_drops(drops_);
	}
}

// INFERRED: a new tree epoch, a round restart, stands every tree whole again (notes R17-VG-reset R1). Settle: notes
// R18-VG-treerem not found (a BF3 restart reloads or resets in place).
void ClientTreeCollision::apply(std::span<const net::TreeBreakWire> p_breaks, uint32_t p_epoch) {
	if (p_epoch != epoch_) {
		epoch_ = p_epoch;
		applied_ = 0;
		drops_->clear();
		for (size_t t = 0; t < damage_.size(); ++t) {
			clear_stump(t);
			if (damage_[t]) {
				const gp::TreePlacement &placed = trees_->trees[t];
				damage_[t].emplace(trees_->rigs[placed.rig], *trees_->breaks[placed.rig], placed.transform);
			}
		}
	}
	for (; applied_ < p_breaks.size(); ++applied_) {
		const net::TreeBreakWire &w = p_breaks[applied_];
		const auto it = tree_of_object_.find(w.object);
		if (it == tree_of_object_.end() || !damage_[it->second]) {
			continue;
		}
		const size_t t = it->second;
		gp::TreeDamage &tree = *damage_[t];
		if (w.kind == net::TreeBreakKind::Break && w.node < tree.rig().bones()) {
			tree.apply_break(w.node);
			const gp::TreeBreakParts parts =
					gp::tree_break_parts(tree.rig(), tree.data(), tree.placement(), w.node, tree.nodes());
			drops_->drop(w.object);
			clear_stump(t);
			place_stump(t, parts.stump);
		} else if (w.kind == net::TreeBreakKind::Split && w.node < tree.rig().bones() && w.joint < tree.rig().bones()) {
			tree.apply_split(w.node, w.joint);
		} else if (w.kind == net::TreeBreakKind::Uproot) {
			clear_stump(t);
		}
	}
}

void ClientTreeCollision::place_stump(size_t p_tree, const gp::TreePartBox &p_box) {
	stumps_[p_tree] = p_box;
	if (world_ != nullptr) {
		(void)world_->add_box(uint32_t(p_tree), p_box.frame, p_box.half_extents, trunk_tags_[p_tree],
				uint32_t(trees_->objects[p_tree]));
	}
	if (vehicles_ != nullptr) {
		(void)vehicles_->add_box(uint32_t(p_tree), p_box.frame, p_box.half_extents);
	}
}

void ClientTreeCollision::clear_stump(size_t p_tree) {
	if (!stumps_[p_tree]) {
		return;
	}
	if (world_ != nullptr) {
		world_->remove_box(uint32_t(p_tree));
	}
	if (vehicles_ != nullptr) {
		vehicles_->remove_box(uint32_t(p_tree));
	}
	stumps_[p_tree].reset();
}

size_t ClientTreeCollision::stumps() const {
	return size_t(std::count_if(stumps_.begin(), stumps_.end(), [](const auto &p_s) { return p_s.has_value(); }));
}

}
