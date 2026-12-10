#include "tree_breaks.h"

#include "bf3/core/ant/ant_clip.h"
#include "bf3/host/client_session.h"
#include "tree_sources.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bf3::godot_side {

namespace {

namespace gp = bf3::core::gameplay;
namespace render = bf3::render;
namespace vec = bf3::core::vec;
using bf3::core::Transform;
using bf3::core::Vec3;

}

void TreeBreaks::reset(const render::LevelTrees *p_trees) {
	trees_ = p_trees;
	tree_of_object_.clear();
	nodes_.clear();
	parts_.clear();
	breaks_taken_ = 0;
	poses_taken_ = 0;
	epoch_ = 0;
	if (trees_ == nullptr) {
		return;
	}
	for (size_t t = 0; t < trees_->objects.size(); ++t) {
		tree_of_object_.emplace(uint64_t(trees_->objects[t]), t);
	}
}

TreeBreaks::Part *TreeBreaks::find(uint32_t p_object, uint32_t p_node) {
	const auto it = tree_of_object_.find(uint64_t(p_object));
	if (it == tree_of_object_.end()) {
		return nullptr;
	}
	for (Part &p : parts_) {
		if (p.tree == it->second && p.node == p_node) {
			return &p;
		}
	}
	return nullptr;
}

// SOURCE: notes R13-VG-nodes N4 to N6, R15-VG-split S1, S3, S4d and S6: a client applies a replicated break, split,
// rip or uproot with the same flags and moves its parts only by the server's poses.
// STAND-IN: no TreeFallEffect, StemRipEffect or GroundImpactEffect is spawned. Settle: the tree's effect blueprints
// spawned through the effect system (notes R13-VG-nodes N4 and N5, R15-VG-split S1i and S5).
void TreeBreaks::apply(const bf3::net::TreeBreakWire &p_wire, render::TreeForest &r_forest) {
	const auto it = tree_of_object_.find(uint64_t(p_wire.object));
	if (it == tree_of_object_.end() || trees_ == nullptr) {
		++stats_.unknown;
		return;
	}
	const size_t t = it->second;
	if (p_wire.kind == bf3::net::TreeBreakKind::Rip) {
		if (Part *p = find(p_wire.object, p_wire.node)) {
			p->ripped = true;
		}
		r_forest.rip_tree(t, p_wire.node);
		++stats_.rips;
		return;
	}
	if (p_wire.kind == bf3::net::TreeBreakKind::Uproot) {
		r_forest.uproot_tree(t);
		++stats_.uproots;
		return;
	}
	const gp::TreePlacement &placed = trees_->trees[t];
	const std::shared_ptr<const gp::TreeRig> &rig = trees_->rigs[placed.rig];
	const std::optional<gp::TreeBreakData> &data = trees_->breaks[placed.rig];
	std::vector<uint8_t> &nodes = nodes_[t];
	if (rig != nullptr) {
		nodes.resize(rig->bones(), 0);
	}
	if (p_wire.kind == bf3::net::TreeBreakKind::Split) {
		Part *lower = find(p_wire.object, p_wire.node);
		if (rig == nullptr || !data || lower == nullptr || p_wire.joint >= rig->bones() ||
				find(p_wire.object, p_wire.joint) != nullptr) {
			++stats_.unknown;
			return;
		}
		const gp::TreeSplitParts pieces =
				gp::tree_split_parts(*rig, *data, placed.transform, p_wire.node, p_wire.joint, nodes);
		nodes[p_wire.joint] |= gp::tree_node::kKeepOwnMatrix | gp::tree_node::kPhysicsDriven;
		lower->shape = pieces.lower;
		lower->target.reset();
		lower->posed = false;
		Part upper;
		upper.tree = t;
		upper.node = p_wire.joint;
		upper.shape = pieces.upper;
		parts_.push_back(upper);
		r_forest.split_tree(t, p_wire.node, p_wire.joint);
		++stats_.splits;
		return;
	}
	if (rig == nullptr || !data || p_wire.node >= rig->bones() || find(p_wire.object, p_wire.node) != nullptr) {
		++stats_.unknown;
		return;
	}
	nodes[p_wire.node] |= gp::tree_node::kKeepOwnMatrix | gp::tree_node::kPhysicsDriven;
	Part part;
	part.tree = t;
	part.node = p_wire.node;
	part.shape = gp::tree_break_parts(*rig, *data, placed.transform, p_wire.node, nodes);
	parts_.push_back(part);
	r_forest.break_tree(t, p_wire.node);
	++stats_.breaks;
}

// INFERRED: a new tree epoch, a round restart, stands every tree whole again, as only re-created trees are whole
// (notes R17-VG-reset R1). Settle: notes R17-VG-reset Not found (a BF3 restart reloads or resets in place).
void TreeBreaks::restore(render::TreeForest &r_forest) {
	r_forest.restore();
	nodes_.clear();
	parts_.clear();
	breaks_taken_ = 0;
	++stats_.restores;
}

void TreeBreaks::take(const bf3::host::PresentationFrame &p_frame, render::TreeForest &r_forest) {
	if (p_frame.tree_epoch != epoch_) {
		restore(r_forest);
		epoch_ = p_frame.tree_epoch;
	}
	const uint32_t total = p_frame.tree_break_total;
	const uint32_t oldest =
			total > bf3::host::kMaxPresentedTreeBreaks ? total - uint32_t(bf3::host::kMaxPresentedTreeBreaks) : 0u;
	for (uint32_t i = std::max(breaks_taken_, oldest); i < total; ++i) {
		apply(p_frame.tree_breaks[i % bf3::host::kMaxPresentedTreeBreaks], r_forest);
	}
	breaks_taken_ = std::max(breaks_taken_, total);
	const uint64_t poses = p_frame.tree_part_total;
	const uint64_t first =
			poses > bf3::host::kMaxPresentedTreeParts ? poses - uint64_t(bf3::host::kMaxPresentedTreeParts) : 0u;
	for (uint64_t i = std::max(poses_taken_, first); i < poses; ++i) {
		const bf3::net::TreePartWire &w = p_frame.tree_parts[i % bf3::host::kMaxPresentedTreeParts];
		if (Part *p = find(w.object, w.node)) {
			p->target = w;
			++stats_.poses;
		}
	}
	poses_taken_ = std::max(poses_taken_, poses);
}

// SOURCE: notes R15-VG-split S2 and S1h: an unsettled part moves 7 dt of the way to its pose (slerp and lerp, no
// clamp), a settled one snaps to it; the broken node then takes its frame from the part.
// INFERRED: a part starts at the first pose it is sent. Settle: the client part's start pose (notes R15-VG-split S2).
void TreeBreaks::blend(float p_dt, render::TreeForest &r_forest) {
	if (trees_ == nullptr) {
		return;
	}
	const float k = gp::kTreePartBlendRate * p_dt;
	for (Part &p : parts_) {
		if (p.ripped) {
			continue;
		}
		if (p.target && !p.posed) {
			p.position = p.target->position;
			p.rotation = p.target->rotation;
			p.posed = true;
		} else if (p.target) {
			if (p.target->settled) {
				p.position = p.target->position;
				p.rotation = p.target->rotation;
			} else {
				p.position = vec::add(p.position, vec::scale(vec::sub(p.target->position, p.position), k));
				const bf3::core::ant::Quat q = bf3::core::ant::quat_slerp(
						bf3::core::ant::Quat{ p.rotation[0], p.rotation[1], p.rotation[2], p.rotation[3] },
						bf3::core::ant::Quat{ p.target->rotation[0], p.target->rotation[1], p.target->rotation[2],
								p.target->rotation[3] },
						k);
				p.rotation = { q.x, q.y, q.z, q.w };
			}
		}
		if (!p.posed) {
			continue;
		}
		const Transform pose = Transform::from_rotation_translation(p.rotation, p.position);
		const float up = std::clamp(vec::normalize(pose.up).y, -1.0f, 1.0f);
		stats_.largest_tilt_degrees = std::max(stats_.largest_tilt_degrees, std::acos(up) / bf3::core::kDegToRadF);
		r_forest.drive_tree(p.tree, p.node, gp::tree_node_frame(p.shape, pose, trees_->trees[p.tree].transform));
	}
}

// WHY: a part lies down once its piece has turned more than half way from upright.
std::string TreeBreaks::describe_parts() const {
	std::string list;
	size_t lying = 0, posed = 0;
	for (const Part &p : parts_) {
		if (trees_ == nullptr) {
			break;
		}
		const Transform pose = Transform::from_rotation_translation(p.rotation, p.position);
		const float tilt = std::acos(std::clamp(vec::normalize(pose.up).y, -1.0f, 1.0f)) / bf3::core::kDegToRadF;
		const bool shown = p.posed && !p.ripped;
		posed += shown ? 1 : 0;
		lying += shown && tilt > 45.0f ? 1 : 0;
		const bf3::core::Vec3 &base = trees_->trees[p.tree].transform.trans;
		char item[200];
		std::snprintf(item, sizeof(item),
				"; tree %zu node %u%s%s%s at (%.1f %.1f %.1f), %.1f m from its base, tilt %.0f", p.tree,
				unsigned(p.node), p.ripped ? " ripped" : "", p.posed ? "" : " unposed", p.target ? "" : " no target",
				double(p.position.x), double(p.position.y), double(p.position.z),
				double(vec::length(vec::sub(p.position, base))), double(tilt));
		list += item;
	}
	char head[160];
	std::snprintf(head, sizeof(head),
			"[tree parts] %zu parts, %zu posed, %zu lying; %llu splits, %llu rips, %llu uproots", parts_.size(), posed,
			lying, (unsigned long long)stats_.splits, (unsigned long long)stats_.rips,
			(unsigned long long)stats_.uproots);
	return head + list;
}

std::optional<Transform> TreeBreaks::pose(uint32_t p_object, uint32_t p_node) const {
	const auto it = tree_of_object_.find(uint64_t(p_object));
	if (it == tree_of_object_.end()) {
		return std::nullopt;
	}
	for (const Part &p : parts_) {
		if (p.tree == it->second && p.node == p_node && !p.ripped && p.posed) {
			return Transform::from_rotation_translation(p.rotation, p.position);
		}
	}
	return std::nullopt;
}

// SOURCE: notes R13-VG-nodes N1 and N3: a client tree bends from node 1 by min(8, 0.01 ImpactImpulse) for a bullet,
// 0.005 ImpactImpulse above 50 for a missile and 0.15 ShockwaveImpulse above 50 for an explosion.
// STAND-IN: no CollisionEffect, BulletImpactEffect or splash is spawned on an intact tree. Settle: the tree's effect
// blueprints spawned through the effect system (notes R13-VG-nodes N1 effects checker).
// STAND-IN: a bullet's direction is taken against its impact's surface normal, as presented impacts carry no travel
// direction. Settle: the impact event carrying the bullet's velocity.
// INFERRED: an explosion bends every tree within its largest radius, as on the server. Settle: the explosion's tree
// query (notes R15-VG-break-vectors Not found).
void TreeBreaks::bend(std::span<const bf3::present::PresentEvent> p_events, std::span<const gp::WeaponDef> p_defs,
		std::span<const gp::WeaponDef> p_vehicle_defs, render::TreeForest &r_forest) {
	for (const bf3::present::PresentEvent &e : p_events) {
		const gp::WeaponDef *def = tree_weapon_def(e.def, p_defs, p_vehicle_defs);
		if (def == nullptr) {
			continue;
		}
		const Vec3 at{ e.pos[0], e.pos[1], e.pos[2] };
		if (e.kind == bf3::present::PresentKind::Impact) {
			const std::optional<size_t> t = r_forest.tree_at(at);
			const Vec3 normal{ e.dir[0], e.dir[1], e.dir[2] };
			if (!t || !(vec::length(normal) > 0.0f)) {
				continue;
			}
			const std::optional<float> m = def->projectile.kind == gp::ProjectileKind::Missile
					? gp::tree_missile_magnitude(def->projectile.impact_impulse)
					: std::optional<float>(gp::tree_bullet_magnitude(def->projectile.impact_impulse));
			if (m) {
				r_forest.bend_tree(*t, *m, vec::scale(vec::normalize(normal), -1.0f));
				++stats_.bends;
			}
		} else if (e.kind == bf3::present::PresentKind::Detonation) {
			const bool dud = (e.flags & bf3::present::flags::kDud) != 0;
			const gp::Explosion &x = dud ? def->projectile.dud_explosion : def->projectile.explosion;
			const float reach = std::max({ x.inner_blast_radius, x.blast_radius, x.shockwave_radius });
			if (!x.present) {
				continue;
			}
			for (size_t t = 0; t < r_forest.trees(); ++t) {
				const Vec3 &tree = r_forest.placement(t).transform.trans;
				if (vec::length(vec::sub(tree, at)) > reach) {
					continue;
				}
				if (const std::optional<gp::TreeImpact> i = gp::tree_explosion_impact(at, tree, x.shockwave_impulse)) {
					r_forest.bend_tree(t, i->magnitude, i->direction);
					++stats_.bends;
				}
			}
		}
	}
}

}
