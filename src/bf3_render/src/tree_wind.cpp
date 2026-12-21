#include "bf3/render/tree_wind.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace bf3::render {

namespace {

using core::Transform;
using core::Vec3;
namespace vec = core::vec;

inline Vec3 vadd(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a.x + p_b.x, p_a.y + p_b.y, p_a.z + p_b.z };
}
inline Vec3 vsub(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a.x - p_b.x, p_a.y - p_b.y, p_a.z - p_b.z };
}
inline Vec3 vscale(const Vec3 &p_a, float p_s) {
	return { p_a.x * p_s, p_a.y * p_s, p_a.z * p_s };
}
inline float vdot(const Vec3 &p_a, const Vec3 &p_b) {
	return p_a.x * p_b.x + p_a.y * p_b.y + p_a.z * p_b.z;
}
inline Vec3 vcross(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a.y * p_b.z - p_a.z * p_b.y, p_a.z * p_b.x - p_a.x * p_b.z, p_a.x * p_b.y - p_a.y * p_b.x };
}
inline float vlength(const Vec3 &p_a) {
	return std::sqrt(vdot(p_a, p_a));
}
inline Vec3 vnormalize(const Vec3 &p_a) {
	const float len = vlength(p_a);
	return len > 0.0f ? vscale(p_a, 1.0f / len) : p_a;
}
inline Vec3 xform_vec(const Transform &p_t, const Vec3 &p_v) {
	return { p_t.right.x * p_v.x + p_t.up.x * p_v.y + p_t.forward.x * p_v.z,
		p_t.right.y * p_v.x + p_t.up.y * p_v.y + p_t.forward.y * p_v.z,
		p_t.right.z * p_v.x + p_t.up.z * p_v.y + p_t.forward.z * p_v.z };
}
inline Vec3 xform_point(const Transform &p_t, const Vec3 &p_v) {
	const Vec3 u = xform_vec(p_t, p_v);
	return { u.x + p_t.trans.x, u.y + p_t.trans.y, u.z + p_t.trans.z };
}

}

// SOURCE: notes R5-VG2 A3: direction (cos a, 0, sin a) and R = (S x 0.5 + 1) x 0.5 x WindVariationRate.
// SOURCE: notes R12-VG-wind W3 and its checker: S and a are the blended WindStrength and WindDirection.
TreeWind tree_wind(const VegetationSystemSettings &p_settings, const std::optional<LevelWind> &p_level) {
	TreeWind w;
	w.variation = p_settings.wind_variation;
	if (p_level) {
		const float a = p_level->direction_degrees * core::kDegToRadF;
		w.direction = { std::cos(a), 0.0f, std::sin(a) };
		w.strength = p_level->strength;
		w.rate = (w.strength * 0.5f + 1.0f) * 0.5f * p_settings.wind_variation_rate;
	} else {
		w.direction = kTreeDefaultWindDirection;
		w.strength = p_settings.wind_strength;
		w.rate = p_settings.wind_variation_rate;
	}
	return w;
}

// SOURCE: notes R5-VG2 A4: four sines of a travelling phase, G held at V - 1 at least, and g x 0.004 x S along the wind.
Vec3 tree_gust(const TreeWind &p_wind, const Vec3 &p_tree_position, float p_clock) {
	const Vec3 p{ p_tree_position.x, p_tree_position.y + kTreeWindHeight, p_tree_position.z };
	const float u = p_wind.rate * p_clock - kTreeGustTravel * vdot(p_wind.direction, p);
	float g = 2.0f;
	for (const float f : kTreeGustFrequencies) {
		g += std::sin(f * u);
	}
	const float v = p_wind.variation;
	if (g + (1.0f - v) < 0.0f) {
		g = v - 1.0f;
	}
	return vscale(p_wind.direction, (g * v + (1.0f - v)) * kTreeForceScale * p_wind.strength);
}

TreeInfluence soldier_influence(const Vec3 &p_position) {
	return TreeInfluence{ TreeInfluenceKind::Soldier, 1.0f, kTreeSoldierRadius,
		vec::add(p_position, Vec3{ 0.0f, kTreeSoldierLift, 0.0f }) };
}

// INFERRED: the rotor's ratio is its current over its maximum speed. Settle: the two values the rotor source divides.
TreeInfluence rotor_influence(const Vec3 &p_position, float p_speed_ratio) {
	const float r2 = p_speed_ratio * p_speed_ratio;
	return TreeInfluence{ TreeInfluenceKind::Rotor, r2, kTreeRotorRadius * r2, p_position };
}

TreeInfluence explosion_influence(const Vec3 &p_position, float p_shockwave_radius, float p_shockwave_impulse) {
	return TreeInfluence{ TreeInfluenceKind::Explosion,
		p_shockwave_impulse * kTreeExplosionImpulseScale + kTreeExplosionStrengthAdd,
		kTreeExplosionRadiusScale * p_shockwave_radius + kTreeExplosionRadiusAdd, p_position };
}

// SOURCE: notes R18-VG-treerem H4 and its checker: the client missile's kind-2 record is made once at the origin
// with strength 1 and radius 0 and never updated, so radius 0 gives zero push.
TreeInfluence missile_influence() {
	return TreeInfluence{ TreeInfluenceKind::Missile, kTreeMissileStrength, kTreeMissileRadius, Vec3{} };
}

// SOURCE: notes R13-VG-nodes L3: g = max(0, 0.7 x sum of w (sin(rate x 3.9 t) + offset)).
float tree_influence_gust(float p_clock) {
	const float u = kTreeInfluenceClock * p_clock;
	float g = 0.0f;
	for (size_t i = 0; i < 3; ++i) {
		g += kTreeInfluenceGustWeights[i] * (std::sin(kTreeInfluenceGustRates[i] * u) + kTreeInfluenceGustOffsets[i]);
	}
	return std::max(0.0f, kTreeInfluenceGustScale * g);
}

// SOURCE: notes R13-VG-nodes L2 and its checker: the event subtracts the tree position from the already tree-relative
// record a second time, so a kind 4 splash is near only when |P - 2T| / R <= 0.5.
TreeInfluenceEvent tree_influence_event(const TreeInfluence &p_record, const Vec3 &p_tree_position) {
	switch (p_record.kind) {
		case TreeInfluenceKind::Rotor:
			return TreeInfluenceEvent::LocalWind;
		case TreeInfluenceKind::Explosion: {
			const float q = vec::length(vec::sub(p_record.centre, p_tree_position)) / p_record.radius;
			return q <= kTreeSplashNear ? TreeInfluenceEvent::SplashNear : TreeInfluenceEvent::SplashDistant;
		}
		default:
			return TreeInfluenceEvent::None;
	}
}

// SOURCE: notes R6-VG2-bones S0: the force is taken into the tree frame divided by the instance scale.
Vec3 tree_local_force(const core::level::LevelTransform &p_tree, const Vec3 &p_force) {
	const float scale = p_tree.axis_scales().x;
	return scale > 0.0f ? vscale(p_force, 1.0f / scale) : p_force;
}

Transform tree_root_frame(const core::level::LevelTransform &p_tree) {
	return Transform{ vec::scale(p_tree.right, p_tree.scale), vec::scale(p_tree.up, p_tree.scale),
		vec::scale(p_tree.forward, p_tree.scale), Vec3{} };
}

TreeSim::TreeSim(std::shared_ptr<const TreeRig> p_rig, const Transform &p_root) : rig_(std::move(p_rig)) {
	const size_t n = rig_->bones();
	positions_.reserve(n);
	for (const Transform &t : rig_->rest) {
		positions_.push_back(t.trans);
	}
	velocities_.assign(n, Vec3{});
	frames_ = rig_->rest_frames;
	if (n > 0) {
		frames_[0] = Transform{ p_root.right, p_root.up, p_root.forward, Vec3{} };
	}
	states_.assign(n, 0);
	stiffness_ = rig_->stiffness;
	wind_ = rig_->wind;
	rigid_ = rig_->rigid;
}

// SOURCE: notes R13-VG-nodes N3 and its checker: a torn-off node is passed over but its children are pushed, stem ones
// too even when a body came with the impact.
void TreeSim::bend_below(uint32_t p_node, float p_hit_height, const Vec3 &p_push, bool p_skip_stems) {
	const TreeRig &r = *rig_;
	for (const uint32_t c : r.children[p_node]) {
		if (has(c, kTreeNodeDetached)) {
			bend_below(c, p_hit_height, p_push, false);
			continue;
		}
		if (!(p_skip_stems && r.stem[c] != 0)) {
			const float share = kTreeBendShare * (r.height[c] - p_hit_height + 1.0f) / stiffness_[c];
			velocities_[c] = vec::add(velocities_[c], vec::scale(p_push, share));
		}
		bend_below(c, p_hit_height, p_push, p_skip_stems);
	}
}

// SOURCE: notes R13-VG-nodes N3: a branch node hit takes M D / K itself; every node below it the subtree share, but
// stem nodes when a physics body came with the impact.
void TreeSim::bend(uint32_t p_node, float p_magnitude, const Vec3 &p_direction, bool p_with_body) {
	const TreeRig &r = *rig_;
	if (p_node >= r.bones()) {
		return;
	}
	const Vec3 push = vec::scale(p_direction, p_magnitude);
	if (p_node > r.stem_bones && !has(p_node, kTreeNodeDetached)) {
		velocities_[p_node] = vec::add(velocities_[p_node], vec::scale(push, 1.0f / stiffness_[p_node]));
	}
	bend_below(p_node, r.height[p_node], push, p_with_body);
}

// SOURCE: notes R13-VG-nodes N4 and its checker: W and K scale by 0.85 and stem nodes lose their W, recursing only
// into children that have children of their own.
void TreeSim::scale_broken(uint32_t p_node) {
	const TreeRig &r = *rig_;
	stiffness_[p_node] *= kTreeBreakScale;
	wind_[p_node] = r.stem[p_node] != 0 ? 0.0f : wind_[p_node] * kTreeBreakScale;
	for (const uint32_t c : r.children[p_node]) {
		if (!r.children[c].empty()) {
			scale_broken(c);
		}
	}
}

// SOURCE: notes R15-VG-split S1c and its checker: the broken node keeps its own matrix and is driven by its falling
// part; it, its parent and every stem position from it below StemBoneCount turn rigid, one trunk on the part.
void TreeSim::break_stem(uint32_t p_node) {
	if (p_node == 0 || p_node >= rig_->bones() || has(p_node, kTreeNodePhysics)) {
		return;
	}
	states_[p_node] |= kTreeNodePhysics | kTreeNodeFrozen;
	stiffness_[p_node] = kTreeBreakStiffness;
	scale_broken(p_node);
	rigid_[p_node] = 1;
	rigid_[size_t(rig_->parents[p_node])] = 1;
	for (uint32_t i = p_node; i < rig_->stem_bones && i < rig_->bones(); ++i) {
		rigid_[i] = 1;
	}
}

// SOURCE: notes R15-VG-split S4d: a split's joint keeps its own matrix and is driven by the upper piece, and the
// parents of the old base and of the joint turn rigid.
void TreeSim::split(uint32_t p_base, uint32_t p_joint) {
	if (p_base == 0 || p_joint == 0 || p_base >= rig_->bones() || p_joint >= rig_->bones()) {
		return;
	}
	states_[p_base] |= kTreeNodePhysics | kTreeNodeFrozen;
	states_[p_joint] |= kTreeNodePhysics | kTreeNodeFrozen;
	rigid_[p_base] = 1;
	rigid_[p_joint] = 1;
	rigid_[size_t(rig_->parents[p_base])] = 1;
	rigid_[size_t(rig_->parents[p_joint])] = 1;
}

void TreeSim::drive(uint32_t p_node, const Transform &p_frame) {
	if (p_node < frames_.size() && has(p_node, kTreeNodePhysics)) {
		frames_[p_node] = p_frame;
		positions_[p_node] = p_frame.trans;
	}
}

// SOURCE: notes R13-VG-nodes N5 and its checker: an uprooted tree's node 1 is frozen, then torn off with only its own
// skin zeroed.
void TreeSim::uproot() {
	if (rig_->bones() > 1) {
		states_[1] |= kTreeNodeFrozen | kTreeNodeDetached | kTreeNodeHidden;
	}
}

// SOURCE: notes R13-VG-nodes N6 and its checker: a ripped piece and its descendants not frozen are torn off with zero
// skins.
void TreeSim::rip(uint32_t p_node) {
	if (p_node == 0 || p_node >= rig_->bones()) {
		return;
	}
	states_[p_node] |= kTreeNodeDetached | kTreeNodeHidden;
	for (const uint32_t j : rig_->descendants[p_node]) {
		if (!has(j, kTreeNodeFrozen)) {
			states_[j] |= kTreeNodeDetached | kTreeNodeHidden;
		}
	}
}

void TreeSim::hold_above_ground(uint32_t p_node) {
	if (rig_->stem[p_node] != 0 || positions_[p_node].y >= rig_->ground) {
		return;
	}
	Vec3 &v = velocities_[p_node];
	v = { v.x * kTreeGroundFriction, 0.0f, v.z * kTreeGroundFriction };
	positions_[p_node].y = rig_->ground;
	++clamps_;
}

// SOURCE: notes R6-VG2-bones S2 3d: f = dt (1 - c^2) 200 m K toward the rest direction in the parent's current frame.
void TreeSim::restore(uint32_t p_bone, const Vec3 &p_direction, const Transform &p_parent) {
	const TreeRig &r = *rig_;
	const Vec3 rest = vnormalize(xform_vec(p_parent, r.rest_directions[p_bone]));
	const float c = std::fabs(vdot(p_direction, rest));
	const float bend = 1.0f - c * c;
	if (!(bend > kTreeThreshold)) {
		return;
	}
	const Vec3 axis = vcross(p_direction, rest);
	if (vlength(axis) < kTreeThreshold) {
		return;
	}
	const Vec3 toward = vcross(axis, p_direction);
	if (vlength(toward) < kTreeThreshold) {
		return;
	}
	const Vec3 n = vnormalize(toward);
	const float f = kTreeStep * bend * kTreeRestoring * r.length[p_bone] * stiffness_[p_bone];
	const Vec3 base = frames_[p_bone].trans;
	for (const uint32_t j : r.descendants[p_bone]) {
		const float lever = vdot(vsub(frames_[j].trans, base), p_direction);
		const Vec3 d = vscale(n, lever * f * stiffness_[j]);
		velocities_[j] = vadd(velocities_[j], d);
		positions_[j] = vadd(positions_[j], vscale(d, kTreeRestoringStep));
		hold_above_ground(j);
	}
}

// SOURCE: notes R6-VG2-bones S2 3: ground clamp, tip re-projection, R2 hold, R1 snap, restoring, then the bone frame.
void TreeSim::rebuild(uint32_t p_parent) {
	const TreeRig &r = *rig_;
	const Transform parent = frames_[p_parent];
	const bool fork = r.children[p_parent].size() > 1;
	for (const uint32_t c : r.children[p_parent]) {
		const uint32_t t = r.tips[c];
		// SOURCE: notes R13-VG-nodes N7: the rebuild only passes through a torn-off node.
		if (has(c, kTreeNodeDetached)) {
			rebuild(c);
			continue;
		}
		// SOURCE: notes R13-VG-nodes N7 and R15-VG-split S1c and S1h: a node that keeps its own matrix, a broken one
		// too, keeps its frame with its tip along its up row, unrestored.
		if (has(c, kTreeNodeFrozen) || has(c, kTreeNodePhysics)) {
			positions_[c] = frames_[c].trans;
			if (t != c && !has(t, kTreeNodeDetached)) {
				positions_[t] = vadd(positions_[c], vscale(frames_[c].up, r.length[c]));
			}
			rebuild(c);
			continue;
		}
		hold_above_ground(t);
		const Vec3 reach = vsub(positions_[t], positions_[c]);
		const float reach_length = vlength(reach);
		Vec3 a = reach_length > kTreeDegenerateBone ? vscale(reach, 1.0f / reach_length) : parent.up;
		if (rigid_[t] != 0) {
			a = xform_vec(parent, r.rest_directions[c]);
			positions_[t] = vadd(positions_[c], vscale(a, r.length[c]));
		} else if (r.children[c].size() == 1) {
			positions_[t] = vadd(positions_[c], vscale(a, r.length[c]));
		}
		if (fork || rigid_[c] != 0) {
			positions_[c] = xform_point(parent, r.offsets[c]);
		}
		if (rigid_[t] == 0) {
			restore(c, a, parent);
		}
		const Vec3 side = xform_vec(parent, r.sides[c]);
		const Vec3 x = vnormalize(vcross(a, side));
		frames_[c] = Transform{ x, a, vnormalize(vcross(x, a)), positions_[c] };
		rebuild(c);
	}
}

// SOURCE: notes R13-VG-nodes L3: each free node below node 1 inside a record's sphere is pushed away from its centre
// by min(500, (R - dist) s) dt (0.5 |cos| + 0.5) 0.1 (h + 1) W / (K + 1), s = g S for kind 2 and 4 S otherwise.
void TreeSim::push_influences(std::span<const TreeInfluence> p_influences, float p_clock) {
	const TreeRig &r = *rig_;
	const float g = tree_influence_gust(p_clock);
	for (const uint32_t j : r.driven) {
		if (rigid_[j] != 0 || has(j, kTreeNodeDetached | kTreeNodePhysics)) {
			continue;
		}
		const Vec3 x = frames_[j].trans;
		for (const TreeInfluence &record : p_influences) {
			const float s = record.kind == TreeInfluenceKind::Rotor ? g * record.strength
																	: kTreeInfluenceSteady * record.strength;
			const Vec3 d = vec::sub(x, record.centre);
			const float dist = vec::length(d);
			if (dist > record.radius || !(dist > 0.0f)) {
				continue;
			}
			const Vec3 away = vec::scale(d, 1.0f / dist);
			const float pushed = std::min(kTreeInfluenceCap, (record.radius - dist) * s);
			const float aligned = 0.5f * std::fabs(vec::dot(away, frames_[j].up)) + 0.5f;
			const float push = pushed * kTreeStep * aligned * kTreeInfluenceFactor * (r.height[j] + 1.0f) * wind_[j] /
					(stiffness_[j] + 1.0f);
			velocities_[j] = vec::add(velocities_[j], vec::scale(away, push));
		}
	}
}

// SOURCE: notes R6-VG2-bones S2 1 and 2: the wind push on node 1's subtree, then the free nodes integrated.
// SOURCE: notes R13-VG-nodes L3 and its checker: the local-influence push falls between the two.
// SOURCE: notes R13-VG-nodes N7: torn-off nodes take neither push nor integration, driven ones no integration.
// SOURCE: bf3dump looks MP_007: no tree mesh's vertex program reads vegetationWiggle (notes R5-VG2 A5) or the time.
void TreeSim::step(const Vec3 &p_local_force, std::span<const TreeInfluence> p_influences, float p_clock) {
	const TreeRig &r = *rig_;
	for (const uint32_t j : r.driven) {
		if (has(j, kTreeNodeDetached)) {
			continue;
		}
		const float weight = (r.height[j] + 1.0f) * 0.5f * wind_[j] / stiffness_[j];
		velocities_[j] = vadd(velocities_[j], vscale(p_local_force, weight));
	}
	if (!p_influences.empty()) {
		push_influences(p_influences, p_clock);
	}
	for (const uint32_t j : r.driven) {
		if (rigid_[j] != 0 || has(j, kTreeNodeDetached | kTreeNodePhysics)) {
			continue;
		}
		Vec3 v = velocities_[j];
		if (j > 2) {
			v.y -= kTreeGravity;
		}
		positions_[j] = vadd(positions_[j], vscale(v, kTreeStep));
		velocities_[j] = vscale(v, 1.0f / (kTreeStep + kTreeDampingBase));
	}
	clamps_ = 0;
	if (!positions_.empty()) {
		rebuild(0);
	}
	// SOURCE: notes R15-VG-split S5 and its checker: the rebuild's ground clamps count at most 2 a step, and only
	// the GroundImpactEffect needs a tree with parts.
	ground_clamps_ += std::min(clamps_, kTreeGroundClampsPerStep);
}

void TreeSim::bone_offsets(std::vector<Transform> &r_offsets) const {
	r_offsets.assign(frames_.size(), Transform{});
	for (size_t i = 1; i < frames_.size(); ++i) {
		if (has(uint32_t(i), kTreeNodeHidden)) {
			r_offsets[i] = Transform{ Vec3{}, Vec3{}, Vec3{}, Vec3{} };
			continue;
		}
		const Transform &f = frames_[i];
		const Transform &inv = rig_->rest_frames_inverse[i];
		r_offsets[i] = Transform{ xform_vec(f, inv.right), xform_vec(f, inv.up), xform_vec(f, inv.forward),
			xform_point(f, inv.trans) };
	}
}

std::vector<Transform> TreeSim::bone_offsets() const {
	std::vector<Transform> out;
	bone_offsets(out);
	return out;
}

// SOURCE: notes R6-VG2-bones S2 3f: a bone's skin is its rest frame's inverse, its frame and the tree matrix.
// WHY: Godot poses a skeleton under the instance matrix, so the skin is taken back through its inverse.
void tree_bone_poses(const TreeSim &p_sim, const core::level::LevelTransform &p_tree, std::vector<Transform> &r_poses) {
	const float scale = p_tree.axis_scales().x;
	const Transform tree{ Vec3{ scale, 0.0f, 0.0f }, Vec3{ 0.0f, scale, 0.0f }, Vec3{ 0.0f, 0.0f, scale },
		p_tree.trans };
	const Transform instance{ vec::scale(p_tree.right, p_tree.scale), vec::scale(p_tree.up, p_tree.scale),
		vec::scale(p_tree.forward, p_tree.scale), p_tree.trans };
	const Transform back = instance.inverse().then_inner(tree);
	p_sim.bone_offsets(r_poses);
	const auto apply = [&](const Vec3 &p) {
		return Vec3{ back.right.x * p.x + back.up.x * p.y + back.forward.x * p.z,
			back.right.y * p.x + back.up.y * p.y + back.forward.y * p.z,
			back.right.z * p.x + back.up.z * p.y + back.forward.z * p.z };
	};
	for (Transform &pose : r_poses) {
		const Transform inner = pose;
		pose.right = apply(inner.right);
		pose.up = apply(inner.up);
		pose.forward = apply(inner.forward);
		const Vec3 at = apply(inner.trans);
		pose.trans = { at.x + back.trans.x, at.y + back.trans.y, at.z + back.trans.z };
	}
}

std::vector<Transform> tree_bone_poses(const TreeSim &p_sim, const core::level::LevelTransform &p_tree) {
	std::vector<Transform> out;
	tree_bone_poses(p_sim, p_tree, out);
	return out;
}


// INFERRED: a tree's bounding box for the influence intake is its rest nodes' box set in place. Settle: the box the
// intake reads (notes R13-VG-nodes L2) traced to its source.
TreeForest::TreeForest(std::vector<std::shared_ptr<const TreeRig>> p_rigs, std::vector<TreePlacement> p_trees,
		const VegetationSystemSettings &p_settings, std::span<const std::optional<TreeLocalBox>> p_boxes) :
		rigs_(std::move(p_rigs)), trees_(std::move(p_trees)), states_(trees_.size()), bounds_(trees_.size()),
		boxes_(trees_.size()), cull_(trees_.size()), settings_(p_settings) {
	for (size_t t = 0; t < trees_.size(); ++t) {
		const TreePlacement &tree = trees_[t];
		const bool has_rest =
				tree.rig < rigs_.size() && rigs_[tree.rig] != nullptr && !rigs_[tree.rig]->rest.empty();
		if (!has_rest) {
			bounds_[t] = Bounds{ tree.transform.trans, 0.0f };
		} else {
			Vec3 low{ 1e30f, 1e30f, 1e30f }, high{ -1e30f, -1e30f, -1e30f };
			Vec3 rest_low = low, rest_high = high;
			const float k = tree.transform.scale;
			const Transform placed{ vec::scale(tree.transform.right, k), vec::scale(tree.transform.up, k),
				vec::scale(tree.transform.forward, k), tree.transform.trans };
			for (const Transform &rest : rigs_[tree.rig]->rest) {
				const Vec3 p = placed.transform_point(rest.trans);
				low = { std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z) };
				high = { std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z) };
				rest_low = { std::min(rest_low.x, rest.trans.x), std::min(rest_low.y, rest.trans.y),
					std::min(rest_low.z, rest.trans.z) };
				rest_high = { std::max(rest_high.x, rest.trans.x), std::max(rest_high.y, rest.trans.y),
					std::max(rest_high.z, rest.trans.z) };
			}
			bounds_[t] = Bounds{ vec::scale(vec::add(low, high), 0.5f), 0.5f * vec::length(vec::sub(high, low)) };
			// STAND-IN: a tree given no mesh bounds box falls back to its rest nodes' local box. Settle: the runtime
			// bounds block of every tree mesh (notes R20-VG-trees C1; exact MP box numbers not in EBX).
			boxes_[t] = TreeLocalBox::from_bounds(rest_low, rest_high);
		}
		if (!has_rest) {
			boxes_[t] = TreeLocalBox::from_bounds(Vec3{}, Vec3{});
		}
		if (p_boxes.size() > t && p_boxes[t]) {
			boxes_[t] = *p_boxes[t];
		}
		// SOURCE: notes R20-VG-trees C1, C2 and checker C4: the stored local box is copied once here and the generic
		// cull sphere is the world AABB sphere built from it; nothing updates either afterwards.
		const TreeSphere sphere = tree_cull_sphere(tree.transform, boxes_[t]);
		cull_[t] = Bounds{ sphere.centre, sphere.radius };
	}
	screen_.resize(trees_.size());
	drives_.resize(trees_.size());
	uprooted_.assign(trees_.size(), 0);
	grounded_.assign(trees_.size(), 0);
}

void TreeForest::break_tree(size_t p_tree, uint32_t p_node) {
	if (p_tree >= trees_.size()) {
		return;
	}
	for (const Drive &d : drives_[p_tree]) {
		if (d.node == p_node) {
			return;
		}
	}
	drives_[p_tree].push_back(Drive{ p_node });
	if (states_[p_tree].sim != nullptr) {
		states_[p_tree].sim->break_stem(p_node);
	}
}

void TreeForest::rip_tree(size_t p_tree, uint32_t p_node) {
	if (p_tree >= trees_.size()) {
		return;
	}
	for (Drive &d : drives_[p_tree]) {
		if (d.node == p_node && !d.ripped) {
			d.ripped = true;
			if (states_[p_tree].sim != nullptr) {
				states_[p_tree].sim->rip(p_node);
			}
		}
	}
}

void TreeForest::split_tree(size_t p_tree, uint32_t p_base, uint32_t p_joint) {
	if (p_tree >= trees_.size()) {
		return;
	}
	for (const Drive &d : drives_[p_tree]) {
		if (d.node == p_joint) {
			return;
		}
	}
	drives_[p_tree].push_back(Drive{ p_joint, false, p_base });
	if (states_[p_tree].sim != nullptr) {
		states_[p_tree].sim->split(p_base, p_joint);
	}
}

void TreeForest::uproot_tree(size_t p_tree) {
	if (p_tree >= trees_.size() || uprooted_[p_tree] != 0) {
		return;
	}
	uprooted_[p_tree] = 1;
	if (states_[p_tree].sim != nullptr) {
		states_[p_tree].sim->uproot();
	}
}

// INFERRED: a restored tree is whole, its simulation set up afresh, as only re-created trees are whole (notes
// R17-VG-reset R1). Settle: notes R18-VG-treerem not found (a BF3 restart reloads or resets in place).
void TreeForest::restore() {
	for (size_t t = 0; t < trees_.size(); ++t) {
		if (drives_[t].empty() && uprooted_[t] == 0) {
			continue;
		}
		drives_[t].clear();
		uprooted_[t] = 0;
		grounded_[t] = 0;
		if (states_[t].sim != nullptr) {
			free_simulation(states_[t]);
		}
	}
}

void TreeForest::drive_tree(size_t p_tree, uint32_t p_node, const Transform &p_frame) {
	if (p_tree >= trees_.size()) {
		return;
	}
	for (Drive &d : drives_[p_tree]) {
		if (d.node == p_node && !d.ripped) {
			d.frame = p_frame;
		}
	}
}

// SOURCE: notes R13-VG-nodes N1 to N3: a client tree takes an impact at node 1 and bends its subtree, stem nodes
// skipped when a physics body came with the impact.
// STAND-IN: a tree not set up when hit is not set up for it. Settle: a set-up on hit in the forest's budget.
void TreeForest::bend_tree(size_t p_tree, float p_magnitude, const Vec3 &p_direction, bool p_with_body) {
	if (p_tree < trees_.size() && states_[p_tree].sim != nullptr) {
		states_[p_tree].sim->bend(1, p_magnitude, p_direction, p_with_body);
	}
}

// STAND-IN: a presented impact belongs to the tree whose rest nodes' sphere holds it, as presented impacts name no
// body. Settle: the impact event naming the static body it hit (notes R13-VG-nodes N1).
std::optional<size_t> TreeForest::tree_at(const Vec3 &p_point) const {
	std::optional<size_t> best;
	float best_gap = 0.0f;
	for (size_t t = 0; t < trees_.size(); ++t) {
		const float gap = vec::length(vec::sub(p_point, bounds_[t].centre)) - bounds_[t].half_diagonal;
		if (gap <= 0.0f && (!best || gap < best_gap)) {
			best = t;
			best_gap = gap;
		}
	}
	return best;
}

// SOURCE: notes R15-VG-split checker (a routine replays the stored break list without impulse or effect): a tree set
// up again takes its breaks and rips before its first step.
void TreeForest::replay(size_t p_tree) {
	TreeSim &sim = *states_[p_tree].sim;
	for (const Drive &d : drives_[p_tree]) {
		if (d.split_from) {
			sim.split(*d.split_from, d.node);
		} else {
			sim.break_stem(d.node);
		}
		if (d.ripped) {
			sim.rip(d.node);
		}
	}
	if (uprooted_[p_tree] != 0) {
		sim.uproot();
	}
}

// SOURCE: notes R15-VG-cull R3 a and K2: a sphere is out of a view when its radius is below its signed distance to
// any one of the view's six planes.
bool tree_view_sees(const TreeView &p_view, const Vec3 &p_centre, float p_radius) {
	for (const TreePlane &plane : p_view.planes) {
		if (vec::dot(plane.normal, p_centre) - plane.distance > p_radius) {
			return false;
		}
	}
	return true;
}

void TreeForest::set_screen_box(size_t p_tree, const Vec3 &p_low, const Vec3 &p_high, float p_minimum) {
	ScreenBox box;
	box.low = p_low;
	box.high = p_high;
	box.minimum = p_minimum;
	box.set = true;
	const core::level::LevelTransform &frame = trees_[p_tree].transform;
	for (int corner = 0; corner < 8; ++corner) {
		const Vec3 local{ (corner & 1) ? p_high.x : p_low.x, (corner & 2) ? p_high.y : p_low.y,
			(corner & 4) ? p_high.z : p_low.z };
		const Vec3 p = frame.transform_point(local);
		box.corners.x[corner] = p.x;
		box.corners.y[corner] = p.y;
		box.corners.z[corner] = p.z;
	}
	screen_[p_tree] = box;
}

void TreeForest::set_cull_views(const ViewCamera &p_camera, std::span<const SunCascade> p_cascades) {
	if (!views_) {
		views_.emplace();
	}
	views_->clear();
	views_->reserve(1 + p_cascades.size());
	views_->push_back(main_view(p_camera));
	for (const SunCascade &c : p_cascades) {
		views_->push_back(c.view);
	}
}

// SOURCE: notes R15-VG-cull R3 b, R4 and K11: a tree in any view reaches the callback, a shadow view only taking
// a tree whose caster bit is set.
// SOURCE: notes R17-VG-screencull Q2 to Q4: a tree small on screen keeps only its shadow views, and none when wholly
// on screen.
// STAND-IN: no depth-buffer occlusion or receiver test, as no occluder is gathered. Settle: the occluder gather built
// (notes R15-VG-cull R3 d and e).
bool TreeForest::seen(size_t p_tree) const {
	if (!views_) {
		return true;
	}
	const Bounds &sphere = cull_[p_tree];
	const Vec3 &eye = sphere.centre;
	const float reach = sphere.half_diagonal;
	const auto in_planes = [&](const TreeView &p_view) {
		for (const TreePlane &plane : p_view.planes) {
			const Vec3 &normal = plane.normal;
			if (normal.x * eye.x + normal.y * eye.y + normal.z * eye.z - plane.distance > reach) {
				return false;
			}
		}
		return true;
	};
	const bool caster = trees_[p_tree].casts_sun_shadow;
	bool main = false, shadow = false;
	for (const TreeView &v : *views_) {
		if ((v.shadow && !caster) || (v.shadow ? shadow : main)) {
			continue;
		}
		(v.shadow ? shadow : main) = in_planes(v);
		if (main && (shadow || !caster)) {
			break;
		}
	}
	const ScreenBox &box = screen_[p_tree];
	if ((!main && !shadow) || !screen_projection_ || !box.set) {
		return main || shadow;
	}
	const ScreenMeasure measure = screen_measure(*screen_projection_, box.corners, sphere.centre, sphere.half_diagonal);
	switch (screen_cull(measure, screen_scale_, box.minimum, false)) {
		case ScreenCull::Drop:
			return false;
		case ScreenCull::ShadowsOnly:
			return shadow;
		case ScreenCull::Keep:
			break;
	}
	return true;
}

// INFERRED: broken is R13-VG-nodes N1's live-break-parts bit, set by a stem break, kept through a rip and cleared by an
// uproot. Settle: the bit notes R15-VG-cull K18 and K19 test traced to the part creator and the part removal.
bool TreeForest::broken(size_t p_tree) const {
	return !drives_[p_tree].empty() && uprooted_[p_tree] == 0;
}

void TreeForest::free_simulation(State &r_state) {
	simulation_bytes_ -= kTreeSimulationHeader + kTreeSimulationPerNode * r_state.sim->rig().bones();
	r_state.sim.reset();
	r_state.posed = false;
	r_state.wants_pre_simulation = false;
	r_state.pre_simulation = 0.0f;
	r_state.held = 0;
	r_state.poses.clear();
}

// SOURCE: notes R13-VG-nodes L2 and its checker: each set-up tree takes, in source order, up to 2 sources whose sphere
// reaches its box (centre distance <= half diagonal + radius), made relative to the tree with no rotation or scale.
// STAND-IN: the frame after an explosion offers every source. Settle: the source list's order traced (the intake
// stops at an expiring explosion).
void TreeForest::take_influences(std::span<const TreeInfluence> p_sources) {
	events_.clear();
	for (size_t t = 0; t < trees_.size(); ++t) {
		State &s = states_[t];
		s.held = 0;
		if (s.sim == nullptr || !settings_.local_influences) {
			continue;
		}
		const Vec3 &at = trees_[t].transform.trans;
		for (const TreeInfluence &source : p_sources) {
			if (s.held == kTreeMaxInfluences) {
				break;
			}
			const float gap =
					vec::length(vec::sub(source.centre, bounds_[t].centre)) - bounds_[t].half_diagonal - source.radius;
			nearest_gap_ = std::min(nearest_gap_.value_or(gap), gap);
			if (gap > 0.0f) {
				continue;
			}
			TreeInfluence &record = s.influences[s.held++];
			record = source;
			record.centre = vec::sub(source.centre, at);
			const TreeInfluenceEvent event = tree_influence_event(record, at);
			// SOURCE: notes R17-VG-effects E3 and E4 with its checker: only a tree with no live parts spawns them.
			if (event != TreeInfluenceEvent::None && !broken(t)) {
				events_.emplace_back(t, event);
			}
		}
	}
}

// SOURCE: notes R15-VG-cull R8 and K22: only a set-up tree whose pre-simulation has run draws its own bones.
size_t tree_slots_without_pose(std::span<const int32_t> p_first_bone, const TreeForest &p_forest) {
	size_t held = 0;
	for (size_t t = 0; t < p_first_bone.size() && t < p_forest.trees(); ++t) {
		held += p_first_bone[t] >= 0 && (p_forest.sim(t) == nullptr || !p_forest.posed(t)) ? 1 : 0;
	}
	return held;
}

size_t TreeForest::active() const {
	return size_t(std::count_if(states_.begin(), states_.end(),
			[this](const State &p_s) { return p_s.sim != nullptr && count_ <= p_s.stamp + kTreeIdleCounts; }));
}

// SOURCE: notes R5-VG2 A1 and A2, and R6-VG2-rate rule 1 with its checker's pre-simulation budget.
// INFERRED: the activation budget's worker count is JobCount. Settle: the job system's worker count traced.
// SOURCE: notes R6-VG2-rate rules 1 and 3 and its checker: one accumulator, which every tree steps a copy of (with
// the 2.0 s pre-simulation added to a new tree's copy once), and which loses its whole steps each frame.
void TreeForest::frame(float p_dt, const Vec3 &p_camera, const TreeWind &p_wind,
		const std::function<void(size_t)> &p_posed, std::span<const TreeInfluence> p_sources) {
	++frames_;
	ground_impacts_.clear();
	const float advance = std::clamp(settings_.time_scale * p_dt, 0.0f, kTreeMaxAdvance);
	clock_ += advance;
	accumulator_ += advance;
	const float available = accumulator_;
	while (accumulator_ >= kTreeStep) {
		accumulator_ -= kTreeStep;
	}
	const bool moved = !last_camera_ || vec::length(vec::sub(p_camera, *last_camera_)) > kTreePreSimulationMove;
	last_camera_ = p_camera;
	if (!settings_.draw) {
		return;
	}
	const uint32_t budget =
			hold_rest_ ? uint32_t(trees_.size()) : (settings_.job_count + 1) * settings_.max_pre_sims_per_job;
	// STAND-IN: one pre-simulation budget for the frame (MaxPreSimsPerJob x 8), not one per job call.
	// Settle: how the job calls split the trees traced.
	const uint32_t pre_simulations = settings_.max_pre_sims_per_job * kTreeJobsPerFrame;
	take_influences(p_sources);
	// SOURCE: notes R15-VG-cull R4 and K14: the callback stamps a set-up tree that is seen within MaxActiveDistance
	// with the count, and queues one not set up while fewer than the activation budget wait.
	in_range_ = 0;
	const float active_reach = settings_.max_active_distance * settings_.max_active_distance;
	for (size_t t = 0; t < trees_.size(); ++t) {
		State &s = states_[t];
		const TreePlacement &tree = trees_[t];
		const Vec3 &at = tree.transform.trans;
		const float dx = at.x - p_camera.x, dy = at.y - p_camera.y, dz = at.z - p_camera.z;
		if (dx * dx + dy * dy + dz * dz > active_reach || tree.rig >= rigs_.size() ||
				rigs_[tree.rig] == nullptr) {
			continue;
		}
		++in_range_;
		if (!seen(t)) {
			continue;
		}
		if (s.sim != nullptr) {
			s.stamp = count_;
			s.stamped_frame = frames_;
		} else if (!s.queued && queue_.size() < budget) {
			s.queued = true;
			s.queued_on_jump = moved || hold_rest_;
			queue_.push_back(uint32_t(t));
		}
	}
	// SOURCE: notes R15-VG-cull R5 and K15: the update's body runs only in frames that take a step.
	if (available < kTreeStep) {
		return;
	}
	// SOURCE: notes R15-VG-cull R6 1 and K19: while over the budget, free the unbroken tree with the oldest stamp below
	// the count.
	const size_t memory = size_t(settings_.simulation_mem_kb_client) * 1024;
	while (simulation_bytes_ > memory) {
		size_t oldest = trees_.size();
		for (size_t t = 0; t < trees_.size(); ++t) {
			const State &s = states_[t];
			if (s.sim != nullptr && !broken(t) && s.stamp < count_ &&
					(oldest == trees_.size() || s.stamp < states_[oldest].stamp)) {
				oldest = t;
			}
		}
		if (oldest == trees_.size()) {
			break;
		}
		free_simulation(states_[oldest]);
		++evicted_;
	}
	// SOURCE: notes R15-VG-cull R6 2 and K17: a tree set up is stamped 10 counts ahead and asks for its pre-simulation,
	// which one queued on a camera jump gets at once.
	for (const uint32_t t : queue_) {
		State &s = states_[t];
		s.queued = false;
		s.sim = std::make_unique<TreeSim>(rigs_[trees_[t].rig], tree_root_frame(trees_[t].transform));
		replay(t);
		simulation_bytes_ += kTreeSimulationHeader + kTreeSimulationPerNode * s.sim->rig().bones();
		s.stamp = count_ + kTreeSetUpGrace;
		s.pre_simulation = s.queued_on_jump ? kTreePreSimulation : 0.0f;
		s.wants_pre_simulation = !s.queued_on_jump;
		s.posed = s.queued_on_jump;
	}
	queue_.clear();
	// SOURCE: notes R15-VG-cull R6 3 and K18: an unbroken tree whose stamp is more than 20 counts old is freed.
	// INFERRED: influence records never hold a tree back, as the step clears them before this test. Settle: notes
	// R15-VG-cull C5 (other record writers and the path without jobs traced).
	for (size_t t = 0; t < trees_.size(); ++t) {
		State &s = states_[t];
		if (s.sim != nullptr && !broken(t) && s.stamp + kTreeReleaseCounts < count_) {
			free_simulation(s);
			++released_;
		}
	}
	// SOURCE: notes R15-VG-cull R6 4 and K20: the count goes up by one; the step job steps a tree whose stamp is within
	// 10 of the count before it, or that holds influence records.
	const uint64_t job = count_++;
	uint32_t pre_simulated = 0;
	std::vector<uint32_t> due;
	for (size_t t = 0; t < trees_.size(); ++t) {
		State &s = states_[t];
		if (s.sim == nullptr || (job > s.stamp + kTreeIdleCounts && s.held == 0)) {
			continue;
		}
		if (s.wants_pre_simulation && pre_simulated < pre_simulations) {
			s.pre_simulation += kTreePreSimulation;
			s.wants_pre_simulation = false;
			s.posed = true;
			++pre_simulated;
		}
		s.stepped_frame = frames_;
		due.push_back(uint32_t(t));
	}
	std::vector<uint64_t> stepped(due.size(), 0);
	auto step = [&](size_t k) {
		State &s = states_[due[k]];
		const TreePlacement &tree = trees_[due[k]];
		const Vec3 force = tree_local_force(tree.transform, tree_gust(p_wind, tree.transform.trans, clock_));
		float copy = available + s.pre_simulation;
		s.pre_simulation = 0.0f;
		const std::span<const TreeInfluence> held(s.influences.data(), s.held);
		// SOURCE: notes R15-VG-split S1h: each frame before stepping, a broken node takes its frame from its part.
		for (const Drive &d : drives_[due[k]]) {
			if (d.frame && !d.ripped) {
				s.sim->drive(d.node, *d.frame);
			}
		}
		// INFERRED: the influence gust reads the frame's wind clock, as the level gust does. Settle: the clock the
		// push's t reads (notes R13-VG-nodes L3).
		if (hold_rest_) {
			s.pre_simulation = 0.0f;
		} else {
			while (copy >= kTreeStep) {
				s.sim->step(force, held, clock_);
				copy -= kTreeStep;
				++stepped[k];
			}
		}
		s.moved_frame = frames_;
		if (keep_poses_ && s.posed) {
			tree_bone_poses(*s.sim, tree.transform, s.poses);
			if (p_posed) {
				p_posed(due[k]);
			}
		}
	};
	if (due.size() > 1) {
		// WHY: every tree steps on the same frames, most frames at play rates, so the step lanes stay up between them
		// instead of starting threads on each step frame.
		if (lanes_ == nullptr) {
			lanes_ = std::make_unique<core::WorkerGroup>(kTreeLanes, "tree wind");
		}
		lanes_->kick(due.size(), step);
		lanes_->wait();
	} else if (!due.empty()) {
		step(0);
	}
	for (size_t k = 0; k < due.size(); ++k) {
		steps_ += stepped[k];
		influenced_steps_ += states_[due[k]].held > 0 ? stepped[k] : 0;
		const uint32_t t = due[k];
		if (grounded_[t] == 0 && broken(t) && states_[t].sim->ground_clamps() > kTreeGroundImpactClamps) {
			grounded_[t] = 1;
			ground_impacts_.push_back(t);
		}
	}
}

}
