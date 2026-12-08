#include "bf3/core/gameplay/tree_break.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>

namespace bf3::core::gameplay {

namespace {

// SOURCE: notes R15-VG-split S0: hit points and their losses are 16-bit integers cut by truncation, so a loss over
// 32767 wraps.
int16_t to_hit_points(double p_value) {
	const double t = std::trunc(p_value);
	if (!std::isfinite(t)) {
		return 0;
	}
	const int64_t whole = int64_t(std::clamp(t, -9.0e18, 9.0e18));
	return int16_t(uint16_t(uint64_t(whole) & 0xFFFFu));
}

float placed_scale(const level::LevelTransform &p_placement) {
	return p_placement.axis_scales().x;
}

Transform placed_rotation(const level::LevelTransform &p_placement) {
	return Transform{ vec::normalize(p_placement.right), vec::normalize(p_placement.up),
		vec::normalize(p_placement.forward), Vec3{} };
}

Transform placed_frame(const level::LevelTransform &p_placement) {
	const Transform r = placed_rotation(p_placement);
	const float s = placed_scale(p_placement);
	return Transform{ vec::scale(r.right, s), vec::scale(r.up, s), vec::scale(r.forward, s), p_placement.trans };
}

}

// SOURCE: notes R15-VG-billboard H1 and its checker: node 0 keeps 1; stem nodes take StemHitpoints, first-level
// branches BranchHitpoints and deeper ones BranchL2Hitpoints.
std::vector<int16_t> tree_hit_points(const TreeRig &p_rig, const TreeBreakData &p_data) {
	std::vector<int16_t> out(p_rig.bones(), 1);
	for (size_t c = 1; c < p_rig.bones(); ++c) {
		const float value = c <= p_rig.stem_bones				? p_data.stem_hitpoints
				: uint32_t(p_rig.parents[c]) > p_rig.stem_bones ? p_data.branch_l2_hitpoints
																: p_data.branch_hitpoints;
		out[c] = to_hit_points(double(value));
	}
	return out;
}

// SOURCE: notes R15-VG-split data fields and R15-VG-break-vectors: a stem break can only start at a short-base
// stem position from 2 up to StemBoneCount - 1.
std::vector<uint32_t> tree_breakable_nodes(const TreeRig &p_rig) {
	std::vector<uint32_t> out;
	for (uint32_t c = 2; c < p_rig.stem_bones && c < p_rig.bones(); ++c) {
		if (p_rig.short_base[c] != 0) {
			out.push_back(c);
		}
	}
	return out;
}

float tree_bullet_magnitude(float p_impact_impulse) {
	return std::min(kTreeBulletCap, kTreeBulletScale * p_impact_impulse);
}

float tree_damaging_bullet_magnitude(float p_impact_impulse) {
	return kTreeDamagingBulletScale * p_impact_impulse;
}

std::optional<float> tree_missile_magnitude(float p_impact_impulse) {
	if (!(p_impact_impulse > kTreeImpulseGate)) {
		return std::nullopt;
	}
	return kTreeMissileScale * p_impact_impulse;
}

std::optional<float> tree_explosion_magnitude(float p_shockwave_impulse) {
	if (!(p_shockwave_impulse > kTreeImpulseGate)) {
		return std::nullopt;
	}
	return kTreeExplosionScale * p_shockwave_impulse;
}

std::optional<float> tree_collision_magnitude(
		float p_multiplier, float p_other_mass, float p_relative_speed, bool p_client) {
	if (!(p_relative_speed > kTreeCollisionSpeedFloor)) {
		return std::nullopt;
	}
	const float mass = p_other_mass <= kTreeCollisionMassFloor ? kTreeCollisionMassFallback : p_other_mass;
	const float base = mass * p_relative_speed * kTreeCollisionScale;
	return p_multiplier * (p_client ? std::min(kTreeClientCollisionCap, base) : base);
}

// SOURCE: notes R13-VG-nodes N1 checker: an explosion hits along the centre-to-tree direction at the centre moved by
// that distance, the tree's position.
std::optional<TreeImpact> tree_explosion_impact(
		const Vec3 &p_centre, const Vec3 &p_tree_position, float p_shockwave_impulse) {
	const std::optional<float> m = tree_explosion_magnitude(p_shockwave_impulse);
	const Vec3 to = vec::sub(p_tree_position, p_centre);
	const float distance = vec::length(to);
	if (!m || !(distance > 0.0f)) {
		return std::nullopt;
	}
	const Vec3 d = vec::scale(to, 1.0f / distance);
	return TreeImpact{ vec::add(p_centre, vec::scale(d, distance)), d, *m, std::nullopt, true };
}

TreeDamage::TreeDamage(std::shared_ptr<const TreeRig> p_rig, const TreeBreakData &p_data,
		const level::LevelTransform &p_placement) : rig_(std::move(p_rig)), data_(p_data), placement_(p_placement) {
	hit_points_ = tree_hit_points(*rig_, data_);
	nodes_.assign(rig_->bones(), 0);
	for (size_t i = 0; i < rig_->bones(); ++i) {
		if (rig_->short_base[i] != 0) {
			nodes_[i] |= tree_node::kShortBase;
		}
	}
}

Vec3 TreeDamage::model_point(const Vec3 &p_world) const {
	return placed_frame(placement_).inverse().transform_point(p_world);
}

// SOURCE: notes R13-VG-nodes N2 and its checker: node 1 unless a stem position from 1 below StemBoneCount, up to a
// node that keeps its own matrix, is nearer the hit; with the collision flag only short-base nodes count.
// STAND-IN: distances are to the rest nodes, as the server does not simulate its trees' bending. Settle: the server
// instance's TreeSim stepped with its hits.
uint32_t TreeDamage::chosen_node(const Vec3 &p_point, bool p_collision) const {
	const Vec3 p = model_point(p_point);
	uint32_t best = 1;
	float best_distance = 0.0f;
	bool found = false;
	for (uint32_t i = 1; i < rig_->stem_bones && i < rig_->bones(); ++i) {
		if ((nodes_[i] & tree_node::kKeepOwnMatrix) != 0) {
			break;
		}
		if (p_collision && (nodes_[i] & tree_node::kShortBase) == 0) {
			continue;
		}
		const Vec3 d = vec::sub(rig_->rest[i].trans, p);
		const float distance = vec::dot(d, d);
		if (!found || distance < best_distance) {
			best = i;
			best_distance = distance;
			found = true;
		}
	}
	return best;
}

// SOURCE: notes R13-VG-nodes N4 and its checker: with the collision flag a stem, short-base node that is not node 1
// nor driven loses trunc(damage) or trunc(50 M) hit points while no hinge holds the tree, and breaks below 1.
std::optional<TreeBreak> TreeDamage::impact(const TreeImpact &p_impact) {
	if (!p_impact.collision || hinged_ || rig_->bones() < 2) {
		return std::nullopt;
	}
	const uint32_t c = chosen_node(p_impact.point, true);
	if (c == 1 || c > rig_->stem_bones || (nodes_[c] & tree_node::kShortBase) == 0 ||
			(nodes_[c] & tree_node::kPhysicsDriven) != 0) {
		return std::nullopt;
	}
	const int16_t loss = p_impact.damage ? to_hit_points(double(*p_impact.damage))
										 : to_hit_points(double(kTreeHitPointsPerMagnitude) * p_impact.magnitude);
	hit_points_[c] = int16_t(uint16_t(uint32_t(uint16_t(hit_points_[c])) - uint32_t(uint16_t(loss))));
	if (hit_points_[c] >= 1) {
		return std::nullopt;
	}
	nodes_[c] &= uint8_t(~tree_node::kShortBase);
	const float push = std::min(kTreeBreakImpulseCap, kTreeBreakImpulseScale * p_impact.magnitude);
	const TreeBreak b{ c, p_impact.point, vec::scale(p_impact.direction, push) };
	apply_break(c);
	breaks_.push_back(b);
	return b;
}

// SOURCE: notes R15-VG-split S1a and S1c: the hinge is decided before the flags; the broken node then keeps its own
// matrix and is driven by its part.
void TreeDamage::apply_break(uint32_t p_node) {
	if (p_node == 0 || p_node >= rig_->bones()) {
		return;
	}
	hinged_ = hinged_ || tree_break_hinged(*rig_, data_, p_node, nodes_);
	nodes_[p_node] |= tree_node::kKeepOwnMatrix | tree_node::kPhysicsDriven;
}

bool tree_break_hinged(
		const TreeRig &p_rig, const TreeBreakData &p_data, uint32_t p_node, std::span<const uint8_t> p_nodes) {
	if (!(p_node < kTreeHingeBelowNode) || !p_data.constraint_stem_b1) {
		return false;
	}
	for (uint32_t i = 1; i < p_rig.stem_bones && i < p_nodes.size(); ++i) {
		if ((p_nodes[i] & tree_node::kKeepOwnMatrix) != 0) {
			return false;
		}
	}
	return true;
}

// SOURCE: notes R15-VG-split S1d to S1h and its checker: the upright stump box from node 1 to the broken node, and the
// falling box on the broken node's rest frame up to the tip of the top stem bone, half width StemPhysicsWidth x s.
// INFERRED: heights are taken from the true rest positions, which the note allows in place of the code's own
// construction (h 2.3725 against 2.4588 on the beech). Settle: the rest position construction re-read.
TreeBreakParts tree_break_parts(const TreeRig &p_rig, const TreeBreakData &p_data,
		const level::LevelTransform &p_placement, uint32_t p_node, std::span<const uint8_t> p_nodes) {
	TreeBreakParts out;
	const uint32_t c = p_node;
	const float s = placed_scale(p_placement);
	const Transform rotation = placed_rotation(p_placement);
	const Vec3 &at = p_placement.trans;
	std::vector<uint8_t> prior(p_nodes.begin(), p_nodes.end());
	if (c < prior.size()) {
		prior[c] &= uint8_t(~(tree_node::kKeepOwnMatrix | tree_node::kPhysicsDriven));
	}
	out.hinge = tree_break_hinged(p_rig, p_data, c, prior);
	const float r = p_data.stem_physics_width * s;

	float span = s * (p_rig.rest[c].trans.y - p_rig.rest[1].trans.y);
	if (out.hinge && span > kTreeHingeStumpDrop) {
		span -= kTreeHingeStumpDrop;
	}
	const float h0 = 0.5f * span;
	const Vec3 stump_centre = vec::add(vec::scale(p_rig.rest[1].trans, s), Vec3{ 0.0f, h0, 0.0f });
	out.stump.frame = Transform{ rotation.right, rotation.up, rotation.forward,
		vec::add(at, rotation.transform_vector(stump_centre)) };
	out.stump.half_extents = Vec3{ r, h0, r };

	uint32_t top = c;
	for (uint32_t i = c + 1; i < p_rig.stem_bones && i < p_rig.bones(); ++i) {
		if (i < p_nodes.size() && (p_nodes[i] & tree_node::kKeepOwnMatrix) != 0) {
			break;
		}
		top = i;
	}
	const Transform &rest = p_rig.rest_frames[c];
	const Vec3 base{ 0.0f, out.hinge ? kTreeHingePartBase : kTreePartBase, 0.0f };
	const Vec3 lift{ 0.0f, out.hinge ? kTreeHingeBaseLift : 0.0f, 0.0f };
	const float top_y = vec::dot(vec::sub(p_rig.rest[p_rig.tips[top]].trans, p_rig.rest[c].trans), rest.up);
	const float base_y = vec::dot(vec::sub(lift, base), rest.up);
	const float h = s * 0.5f * (top_y - base_y);
	const Vec3 up = rotation.transform_vector(rest.up);
	const Vec3 origin = vec::add(at, rotation.transform_vector(vec::scale(vec::add(p_rig.rest[c].trans, base), s)));
	out.falling.frame = Transform{ rotation.transform_vector(rest.right), up, rotation.transform_vector(rest.forward),
		vec::add(origin, vec::scale(up, h)) };
	out.falling.half_extents = Vec3{ r, h, r };
	out.falling.mass = kTreePartMass;
	out.falling.centre_of_mass = Vec3{ 0.0f, -(out.hinge ? kTreeHingePartMassShift : kTreePartMassShift) * h, 0.0f };
	out.falling.max_angular_velocity = h > 0.0f
			? std::clamp(kTreePartAngularReach / h, kTreePartAngularLow, kTreePartAngularHigh)
			: kTreePartAngularHigh;
	out.falling.linear_damping = kTreePartLinearDamping;
	out.falling.angular_damping = out.hinge ? kTreeHingePartAngularDamping : kTreePartAngularDamping;
	if (!out.hinge) {
		out.falling.spin = kTreePartSpin;
	}
	out.falling.simulated = true;

	const Transform node_rest{ rotation.transform_vector(rest.right), up, rotation.transform_vector(rest.forward),
		vec::add(at, rotation.transform_vector(vec::scale(p_rig.rest[c].trans, s))) };
	out.node_from_part = out.falling.frame.inverse().then_inner(node_rest);
	return out;
}

// SOURCE: notes R15-VG-split S1h: the driven node's frame is its part's pose with the stored offset removed, less the
// instance position, the translation divided by the instance scale.
Transform tree_node_frame(
		const TreeBreakParts &p_parts, const Transform &p_part_pose, const level::LevelTransform &p_placement) {
	const Transform node = p_part_pose.then_inner(p_parts.node_from_part);
	const float s = placed_scale(p_placement);
	const Vec3 local = vec::sub(node.trans, p_placement.trans);
	return Transform{ node.right, node.up, node.forward, s > 0.0f ? vec::scale(local, 1.0f / s) : local };
}

}
