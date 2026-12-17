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

// SOURCE: notes R15-VG-split S1e and S4d: a piece is a box on its base node's rest frame, from the base plus b up to
// the tip node, half width StemPhysicsWidth x s, and the base node rides its stored offset from the box.
// INFERRED: heights are taken from the true rest positions, which the note allows in place of the code's own
// construction (h 2.3725 against 2.4588 on the beech). Settle: the rest position construction re-read.
void piece_box(const TreeRig &p_rig, const TreeBreakData &p_data, const level::LevelTransform &p_placement,
		uint32_t p_base, uint32_t p_tip, bool p_hinge, TreePartBox &r_box, Transform &r_node_from_part) {
	const float s = placed_scale(p_placement);
	const Transform rotation = placed_rotation(p_placement);
	const Vec3 &at = p_placement.trans;
	const float r = p_data.stem_physics_width * s;
	const Transform &rest = p_rig.rest_frames[p_base];
	const Vec3 base{ 0.0f, p_hinge ? kTreeHingePartBase : kTreePartBase, 0.0f };
	const Vec3 lift{ 0.0f, p_hinge ? kTreeHingeBaseLift : 0.0f, 0.0f };
	const float top_y = vec::dot(vec::sub(p_rig.rest[p_tip].trans, p_rig.rest[p_base].trans), rest.up);
	const float base_y = vec::dot(vec::sub(lift, base), rest.up);
	const float h = s * 0.5f * (top_y - base_y);
	const Vec3 up = rotation.transform_vector(rest.up);
	const Vec3 origin =
			vec::add(at, rotation.transform_vector(vec::scale(vec::add(p_rig.rest[p_base].trans, base), s)));
	r_box.frame = Transform{ rotation.transform_vector(rest.right), up, rotation.transform_vector(rest.forward),
		vec::add(origin, vec::scale(up, h)) };
	r_box.half_extents = Vec3{ r, h, r };
	r_box.max_angular_velocity = h > 0.0f
			? std::clamp(kTreePartAngularReach / h, kTreePartAngularLow, kTreePartAngularHigh)
			: kTreePartAngularHigh;
	r_box.linear_damping = kTreePartLinearDamping;
	r_box.simulated = true;
	const Transform node_rest{ rotation.transform_vector(rest.right), up, rotation.transform_vector(rest.forward),
		vec::add(at, rotation.transform_vector(vec::scale(p_rig.rest[p_base].trans, s))) };
	r_node_from_part = r_box.frame.inverse().then_inner(node_rest);
}

uint32_t top_stem(const TreeRig &p_rig, uint32_t p_from, std::span<const uint8_t> p_nodes) {
	uint32_t top = p_from;
	for (uint32_t i = p_from + 1; i < p_rig.stem_bones && i < p_rig.bones(); ++i) {
		if (i < p_nodes.size() && (p_nodes[i] & tree_node::kKeepOwnMatrix) != 0) {
			break;
		}
		top = i;
	}
	return top;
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

// SOURCE: notes R17-VG-impact I1 and its checker, in that order: the speed gate, m v 0.0005, the direction, a flagged
// body's 1 m drop and quarter tested on the original contact, the client cap, then CollisionImpactMultiplier.
std::optional<TreeImpact> tree_collision_impact(const TreeContact &p_contact, float p_multiplier, bool p_client) {
	if (!(p_contact.relative_speed > kTreeCollisionSpeedFloor)) {
		return std::nullopt;
	}
	const float mass = p_contact.mass <= kTreeCollisionMassFloor ? kTreeCollisionMassFallback : p_contact.mass;
	float m0 = mass * p_contact.relative_speed * kTreeCollisionScale;
	const float speed = vec::length(p_contact.velocity);
	const Vec3 d = speed > kTreeCollisionDirectionFloor ? vec::scale(p_contact.velocity, 1.0f / speed) : Vec3{};
	Vec3 point = p_contact.point;
	if (p_contact.flagged) {
		point.y -= kTreeFlaggedDrop;
		if (p_contact.point.y + kTreeFlaggedMargin < p_contact.reference_y) {
			m0 *= kTreeFlaggedQuarter;
		}
	}
	if (p_client) {
		m0 = std::min(m0, kTreeClientCollisionCap);
	}
	return TreeImpact{ point, d, p_multiplier * m0, std::nullopt, true };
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

// SOURCE: notes R15-VG-split S4b and its checker: the short-base stem node nearest the hit above a single-child stem
// base, the record copy's quirk, and the joint's validity tests.
std::optional<uint32_t> TreeDamage::split_joint(uint32_t p_base, const Vec3 &p_model_point) const {
	const TreeRig &r = *rig_;
	if (p_base == 0 || p_base >= r.bones() || r.stem[p_base] == 0 || r.children[p_base].size() > 1 ||
			r.children[p_base].empty()) {
		return std::nullopt;
	}
	uint32_t end = r.stem_bones;
	for (uint32_t i = p_base + 1; i < r.stem_bones && i < r.bones(); ++i) {
		if ((nodes_[i] & tree_node::kKeepOwnMatrix) != 0) {
			end = i;
			break;
		}
	}
	uint32_t joint = r.children[p_base][0];
	float best = kTreeJointSearchStart;
	for (uint32_t i = joint; i + 1 < end && i < r.bones(); ++i) {
		if ((nodes_[i] & tree_node::kShortBase) == 0) {
			continue;
		}
		const Vec3 d = vec::sub(r.rest[i].trans, p_model_point);
		const float distance = vec::dot(d, d);
		if (distance < best) {
			best = distance;
			joint = i;
		}
	}
	if (r.children[joint].size() == 1) {
		const uint32_t child = r.children[joint][0];
		if ((nodes_[child] & tree_node::kShortBase) != 0 && (nodes_[child] & tree_node::kKeepOwnMatrix) == 0 &&
				child < r.stem_bones) {
			joint = child;
		}
	}
	const bool valid = (nodes_[joint] & tree_node::kPhysicsDriven) == 0 && r.stem[joint] != 0 &&
			(nodes_[joint] & tree_node::kShortBase) != 0 && !r.children[joint].empty() && joint != p_base &&
			joint + 1 < r.stem_bones;
	return valid ? std::optional<uint32_t>(joint) : std::nullopt;
}

// SOURCE: notes R13-VG-nodes N6 checker: the count is 0 unless the piece's base is a STEM node with one child, else the
// stem positions after it up to StemBoneCount - 1 or a frozen node; a rip needs fewer than 5.
// INFERRED: StemBoneCount - 1 itself counts. Settle: the helper's bound re-read.
bool TreeDamage::rip_allowed(uint32_t p_base) const {
	const TreeRig &r = *rig_;
	if (p_base >= r.bones()) {
		return false;
	}
	uint32_t count = 0;
	if (r.stem[p_base] != 0 && r.children[p_base].size() == 1) {
		for (uint32_t i = p_base + 1; i < r.stem_bones && i < r.bones(); ++i) {
			if ((nodes_[i] & tree_node::kKeepOwnMatrix) != 0) {
				break;
			}
			++count;
		}
	}
	return count < kTreeRipStemLimit;
}

// SOURCE: notes R15-VG-split S4d: the joint keeps its own matrix and is driven by the upper piece.
void TreeDamage::apply_split(uint32_t p_base, uint32_t p_joint) {
	if (p_base >= rig_->bones() || p_joint >= rig_->bones()) {
		return;
	}
	nodes_[p_base] |= tree_node::kKeepOwnMatrix | tree_node::kPhysicsDriven;
	nodes_[p_joint] |= tree_node::kKeepOwnMatrix | tree_node::kPhysicsDriven;
}

// SOURCE: notes R13-VG-nodes N5 and R15-VG-split S6: a tree with break parts whose root part is hit uproots once:
// node 1 keeps its own matrix and any hinge lets go.
bool TreeDamage::uproot() {
	if (uprooted_ || breaks_.empty() || rig_->bones() < 2 || (nodes_[1] & tree_node::kKeepOwnMatrix) != 0) {
		return false;
	}
	nodes_[1] |= tree_node::kKeepOwnMatrix;
	hinged_ = false;
	uprooted_ = true;
	return true;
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

	// SOURCE: notes R15-VG-split Short answer and checker: UsePhysicsShapes is false on all 25 MP types, so a piece is
	// always the computed box and the asset's shapes are not read.
	const uint32_t top = top_stem(p_rig, c, p_nodes);
	piece_box(p_rig, p_data, p_placement, c, p_rig.tips[top], out.hinge, out.falling, out.node_from_part);
	const float h = out.falling.half_extents.y;
	out.falling.mass = kTreePartMass;
	out.falling.centre_of_mass = Vec3{ 0.0f, -(out.hinge ? kTreeHingePartMassShift : kTreePartMassShift) * h, 0.0f };
	out.falling.angular_damping = out.hinge ? kTreeHingePartAngularDamping : kTreePartAngularDamping;
	if (!out.hinge) {
		out.falling.spin = kTreePartSpin;
	}
	return out;
}

// SOURCE: notes R15-VG-split S1i and R17-VG-effects E5: TreeFallEffect for a stem node of at most one child, none above
// it keeping its own matrix, at or below the second short-base stem position (0 below two); else StemRipEffect.
TreeBreakEffect tree_break_effect(const TreeRig &p_rig, uint32_t p_node, std::span<const uint8_t> p_nodes) {
	if (p_node >= p_rig.bones() || p_rig.stem[p_node] == 0 || p_rig.children[p_node].size() > 1) {
		return TreeBreakEffect::StemRip;
	}
	const uint32_t child = p_rig.children[p_node].empty() ? p_rig.stem_bones : p_rig.children[p_node][0];
	for (uint32_t i = child; i < p_rig.stem_bones && i < p_rig.bones(); ++i) {
		if (i < p_nodes.size() && (p_nodes[i] & tree_node::kKeepOwnMatrix) != 0) {
			return TreeBreakEffect::StemRip;
		}
	}
	uint32_t seen = 0, second = 0;
	for (uint32_t i = 0; i < p_rig.stem_bones && i < p_rig.bones() && seen < 2; ++i) {
		if (p_rig.short_base[i] != 0 && ++seen == 2) {
			second = i;
		}
	}
	return p_node <= second ? TreeBreakEffect::TreeFall : TreeBreakEffect::StemRip;
}

// SOURCE: notes R17-VG-hinge H2 and H3, R18-VG-treerem H1 and their checkers: the joint holds the falling box at
// (0, -h - 0.15 s, 0); twist axis world up, plane axis world +X, planes limits rad(FallDirectionStart/End).
std::optional<TreeHinge> tree_break_hinge(
		const TreeBreakParts &p_parts, const TreeBreakData &p_data, const level::LevelTransform &p_placement) {
	if (!p_parts.hinge) {
		return std::nullopt;
	}
	const float s = placed_scale(p_placement);
	TreeHinge out;
	out.pivot = p_parts.falling.frame.transform_point(
			Vec3{ 0.0f, -p_parts.falling.half_extents.y - kTreeHingePartBase * s, 0.0f });
	out.twist_min = -0.5f * kTreeHingeTwistRange;
	out.twist_max = 0.5f * kTreeHingeTwistRange;
	out.cone_max = kTreeHingeConeMax;
	// SOURCE: notes R17-VG-hinge checker: degrees become radians through a double pi / 180.
	out.planes_min = float(double(p_data.fall_direction_start) * kDegToRad);
	out.planes_max = float(double(p_data.fall_direction_end) * kDegToRad);
	return out;
}

// SOURCE: notes R15-VG-split S4d: the lower piece from the old base to the tip of the joint's bone, the upper from the
// joint to the top stem bone's tip, each 200 with spin and stem damping, no centre-of-mass shift and no hinge.
TreeSplitParts tree_split_parts(const TreeRig &p_rig, const TreeBreakData &p_data,
		const level::LevelTransform &p_placement, uint32_t p_base, uint32_t p_joint, std::span<const uint8_t> p_nodes) {
	TreeSplitParts out;
	if (p_base >= p_rig.bones() || p_joint >= p_rig.bones()) {
		return out;
	}
	std::vector<uint8_t> prior(p_nodes.begin(), p_nodes.end());
	if (p_joint < prior.size()) {
		prior[p_joint] &= uint8_t(~(tree_node::kKeepOwnMatrix | tree_node::kPhysicsDriven));
	}
	piece_box(p_rig, p_data, p_placement, p_base, p_rig.tips[p_joint], false, out.lower.falling,
			out.lower.node_from_part);
	piece_box(p_rig, p_data, p_placement, p_joint, p_rig.tips[top_stem(p_rig, p_joint, prior)], false,
			out.upper.falling, out.upper.node_from_part);
	for (TreePartBox *b : { &out.lower.falling, &out.upper.falling }) {
		b->mass = kTreeSplitPartMass;
		b->angular_damping = kTreePartAngularDamping;
		b->spin = kTreePartSpin;
	}
	return out;
}

TreeHingeAngle tree_hinge_angle(const Vec3 &p_a, const Vec3 &p_b, bool p_perpendicular) {
	TreeHingeAngle out;
	const Vec3 cr = vec::cross(p_a, p_b);
	const float s2 = vec::dot(cr, cr);
	if (s2 < kTreeHingeAngleEps) {
		return out;
	}
	const float root = std::sqrt(s2);
	const float theta = std::atan2(root, vec::dot(p_a, p_b));
	out.skipped = false;
	out.phi = p_perpendicular ? kTreeHingePerpendicularOffset - theta : theta;
	const Vec3 unit = vec::scale(cr, 1.0f / root);
	out.axis = p_perpendicular ? unit : vec::scale(unit, -1.0f);
	return out;
}

float tree_stabilise_factor(float p_max_inertia, float p_inverse_mass, float p_pivot_distance) {
	const float x = kTreeStabiliseAmount * p_max_inertia * p_pivot_distance;
	if (x <= kTreeStabiliseEps) {
		return 1.0f;
	}
	return std::min(1.0f, p_inverse_mass / x);
}

Vec3 tree_stabilise_inertia(const Vec3 &p_diagonal, float p_factor) {
	if (!(double(p_factor) < kTreeStabiliseThreshold)) {
		return p_diagonal;
	}
	const float highest = std::max({ p_diagonal.x, p_diagonal.y, p_diagonal.z });
	const float limit = highest > kTreeStabiliseEps ? highest * p_factor : kTreeStabiliseEps;
	return Vec3{ std::min(p_diagonal.x, limit), std::min(p_diagonal.y, limit), std::min(p_diagonal.z, limit) };
}

uint8_t tree_dirty_sections(uint8_t p_record_bits) {
	uint8_t out = 0;
	if ((p_record_bits & kTreeDirtyBreak) != 0) {
		out |= kTreeSectionBreaks;
	}
	if ((p_record_bits & kTreeDirtyPose) != 0) {
		out |= kTreeSectionPoses;
	}
	if ((p_record_bits & kTreeDirtyRip) != 0) {
		out |= kTreeSectionRip;
	}
	if ((p_record_bits & kTreeDirtyUproot) != 0) {
		out |= kTreeSectionUproot;
	}
	if ((p_record_bits & kTreeDirtySplit) != 0) {
		out |= kTreeSectionSplits;
	}
	return out;
}

uint8_t tree_dirty_flush(uint8_t &r_record_bits, std::span<uint32_t> r_dirty_words, uint32_t p_slice_offset) {
	const uint8_t marks = tree_dirty_sections(r_record_bits);
	if (marks != 0 && p_slice_offset < 32) {
		const uint32_t slice = (uint32_t(marks) & 0x1Fu) << p_slice_offset;
		for (uint32_t &word : r_dirty_words) {
			word |= slice;
		}
	}
	r_record_bits = 0;
	return marks;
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
