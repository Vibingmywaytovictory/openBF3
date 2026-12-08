#include "bf3/render/tree_wind.h"

#include "bf3/core/level/world.h"
#include "bf3/core/util/finite.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace bf3::render {

namespace {

using core::EbxInstance;
using core::EbxValue;
using core::Transform;
using core::Vec3;
namespace vec = core::vec;

core::Result<float> field_number(const EbxInstance &p_tree, std::string_view p_field) {
	const std::optional<EbxValue> v = p_tree.get(p_field);
	const std::optional<float> f = v ? v->as_f32() : std::nullopt;
	if (!f || !core::finite(*f)) {
		return core::make_error("VegetationTreeEntityData." + std::string(p_field) + " is not a finite number");
	}
	return *f;
}

core::Result<std::vector<Vec3>> field_translations(const EbxInstance &p_tree) {
	const std::optional<EbxValue> v = p_tree.get("BasePoseTranslations");
	const core::OptionalEbxArray items = v ? v->as_array() : core::OptionalEbxArray();
	if (!items || items->empty()) {
		return core::make_error("VegetationTreeEntityData.BasePoseTranslations is missing or empty");
	}
	std::vector<Vec3> out;
	for (size_t i = 0; i < items->size(); ++i) {
		const std::optional<EbxValue> item = items->get(i);
		const std::optional<Vec3> t = item ? item->as_vec3() : std::nullopt;
		if (!t || !core::finite(t->x) || !core::finite(t->y) || !core::finite(t->z)) {
			return core::make_error(
					"VegetationTreeEntityData.BasePoseTranslations[" + std::to_string(i) + "] is not a finite Vec3");
		}
		out.push_back(*t);
	}
	return out;
}

// SOURCE: notes R6-VG2-bones S1: rest frames, the R1 and R2 rigid nodes, stiffness and wind by stem, branch and L2, and
// the height lever restarted at stem forks.
struct RigBuilder {
	TreeRig &rig;
	const TreeRigData &data;
	std::vector<uint8_t> short_tip;

	void visit(uint32_t p_parent, float p_height) {
		const Transform &parent = rig.rest_frames[p_parent];
		const Transform parent_inverse = rig.rest_frames_inverse[p_parent];
		float running = p_height;
		for (const uint32_t c : rig.children[p_parent]) {
			const uint32_t t = rig.children[c].size() == 1 ? rig.children[c][0] : c;
			const Vec3 base = rig.rest[c].trans;
			const Vec3 reach = vec::sub(rig.rest[t].trans, base);
			const float reach_length = vec::length(reach);
			rig.tips[c] = t;
			rig.length[c] = vec::length(data.translations[t]);
			const bool fork = rig.children[p_parent].size() > 1;
			if (fork) {
				rig.rigid[c] = 1;
			}
			if (rig.children[c].size() == 1 && rig.length[c] < data.joint_threshold) {
				rig.rigid[t] = 1;
				short_tip[t] = 1;
			}
			const Vec3 y = reach_length > kTreeDegenerateBone ? vec::scale(reach, 1.0f / reach_length) : parent.up;
			const Vec3 x = vec::normalize(vec::cross(y, parent.forward));
			const Vec3 z = vec::normalize(vec::cross(x, y));
			rig.rest_frames[c] = Transform{ x, y, z, base };
			rig.rest_frames_inverse[c] = rig.rest_frames[c].inverse();
			rig.offsets[c] = parent_inverse.transform_point(base);
			rig.rest_directions[c] = parent_inverse.transform_vector(y);
			rig.sides[c] = parent_inverse.transform_vector(z);
			if (c <= rig.stem_bones) {
				rig.stem[c] = 1;
				rig.stiffness[c] = data.stem_stiffness *
						(1.0f - (1.0f - data.stem_stiffness_spread) * float(c) / float(rig.stem_bones));
				rig.wind[c] = data.wind_stem;
			} else if (p_parent <= rig.stem_bones) {
				rig.stiffness[c] = data.branch_stiffness;
				rig.wind[c] = data.wind_branch;
			} else {
				rig.stiffness[c] = data.branch_stiffness_l2;
				rig.wind[c] = data.wind_branch_l2;
			}
			rig.height[c] = running;
			float out = std::max(0.0f, vec::dot(parent.up, y)) * reach_length + p_height;
			if (fork && short_tip[c] == 0 && p_parent <= rig.stem_bones) {
				out = 0.0f;
			}
			running = out;
			visit(c, out);
		}
	}
};
}

core::Result<TreeRig> build_tree_rig(const TreeRigData &p_data) {
	const size_t n = p_data.translations.size();
	if (n == 0 || p_data.parents.size() != n || p_data.locals.size() != n) {
		return core::make_error(
				"VegetationTreeEntityData: Hierarchy, BasePoseTransforms and BasePoseTranslations differ in count");
	}
	if (p_data.stem_bones < 1) {
		return core::make_error("VegetationTreeEntityData.StemBoneCount is not a positive count");
	}
	TreeRig rig;
	rig.stem_bones = p_data.stem_bones;
	rig.ground = p_data.ground;
	rig.children.resize(n);
	rig.tips.assign(n, 0);
	rig.rest_frames.assign(n, Transform{});
	rig.rest_frames_inverse.assign(n, Transform{});
	rig.offsets.assign(n, Vec3{});
	rig.rest_directions.assign(n, Vec3{ 0.0f, 1.0f, 0.0f });
	rig.sides.assign(n, Vec3{ 0.0f, 0.0f, 1.0f });
	rig.stiffness.assign(n, p_data.stem_stiffness);
	rig.wind.assign(n, p_data.wind_stem);
	rig.height.assign(n, 0.0f);
	rig.length.assign(n, 0.0f);
	rig.stem.assign(n, 0);
	rig.rigid.assign(n, 0);
	rig.descendants.resize(n);
	rig.stem[0] = 1;
	for (size_t i = 0; i < n; ++i) {
		const int32_t parent = p_data.parents[i];
		if (i == 0 ? parent != -1 : (parent < 0 || parent >= int32_t(i))) {
			return core::make_error("VegetationTreeEntityData.Hierarchy[" + std::to_string(i) +
					"] is not an earlier bone (the root's is not -1)");
		}
		rig.parents.push_back(parent);
		rig.rest.push_back(i == 0 ? Transform{} : rig.rest[size_t(parent)].then_inner(p_data.locals[i]));
		if (i > 0 && rig.children[size_t(parent)].size() < kTreeMaxChildren) {
			rig.children[size_t(parent)].push_back(uint32_t(i));
		}
	}
	RigBuilder builder{ rig, p_data, std::vector<uint8_t>(n, 0) };
	builder.visit(0, 0.0f);
	for (size_t i = 0; i < n; ++i) {
		if (!(rig.stiffness[i] > 0.0f)) {
			return core::make_error("VegetationTreeEntityData: bone " + std::to_string(i) + " has stiffness " +
					std::to_string(rig.stiffness[i]));
		}
		for (int32_t a = rig.parents[i]; a >= 0; a = rig.parents[size_t(a)]) {
			rig.descendants[size_t(a)].push_back(uint32_t(i));
			if (a == 1 && i >= 2) {
				rig.driven.push_back(uint32_t(i));
			}
		}
	}
	return rig;
}

core::Result<TreeRig> read_tree_rig(const EbxInstance &p_tree) {
	TreeRigData data;
	core::Result<std::vector<Vec3>> translations = field_translations(p_tree);
	if (!translations) {
		return translations.error();
	}
	data.translations = std::move(*translations);
	const std::optional<EbxValue> hierarchy = p_tree.get("Hierarchy");
	const std::optional<EbxValue> poses = p_tree.get("BasePoseTransforms");
	const core::OptionalEbxArray parents = hierarchy ? hierarchy->as_array() : core::OptionalEbxArray();
	const core::OptionalEbxArray locals = poses ? poses->as_array() : core::OptionalEbxArray();
	if (!parents || !locals) {
		return core::make_error("VegetationTreeEntityData: Hierarchy or BasePoseTransforms is missing");
	}
	for (size_t i = 0; i < parents->size(); ++i) {
		const std::optional<EbxValue> p = parents->get(i);
		const std::optional<int64_t> parent = p ? p->as_i64() : std::nullopt;
		if (!parent || *parent < -1 || *parent > int64_t(INT32_MAX)) {
			return core::make_error(
					"VegetationTreeEntityData.Hierarchy[" + std::to_string(i) + "] is not a bone index");
		}
		data.parents.push_back(int32_t(*parent));
	}
	for (size_t i = 0; i < locals->size(); ++i) {
		const std::optional<EbxValue> l = locals->get(i);
		const std::optional<std::array<Vec3, 4>> rows = l ? l->as_transform() : std::nullopt;
		if (!rows) {
			return core::make_error(
					"VegetationTreeEntityData.BasePoseTransforms[" + std::to_string(i) + "] is not a LinearTransform");
		}
		data.locals.push_back(Transform::from_axes({ (*rows)[0], (*rows)[1], (*rows)[2] }, (*rows)[3]));
	}
	const std::optional<EbxValue> stem_count = p_tree.get("StemBoneCount");
	const std::optional<int64_t> stem_bones = stem_count ? stem_count->as_i64() : std::nullopt;
	if (!stem_bones || *stem_bones < 1 || *stem_bones > int64_t(UINT32_MAX)) {
		return core::make_error("VegetationTreeEntityData.StemBoneCount is not a positive count");
	}
	data.stem_bones = uint32_t(*stem_bones);
	struct Field {
		std::string_view name;
		float TreeRigData::*value;
	};
	constexpr Field kFields[9] = { { "StemStiffness", &TreeRigData::stem_stiffness },
		{ "StemStiffnessSpread", &TreeRigData::stem_stiffness_spread },
		{ "BranchStiffness", &TreeRigData::branch_stiffness },
		{ "BranchStiffnessL2", &TreeRigData::branch_stiffness_l2 }, { "WindStem", &TreeRigData::wind_stem },
		{ "WindBranch", &TreeRigData::wind_branch }, { "WindBranchL2", &TreeRigData::wind_branch_l2 },
		{ "BreakableJointThreshold", &TreeRigData::joint_threshold }, { "ColiPlaneDepth", &TreeRigData::ground } };
	for (const Field &f : kFields) {
		core::Result<float> v = field_number(p_tree, f.name);
		if (!v) {
			return v.error();
		}
		data.*f.value = *v;
	}
	return build_tree_rig(data);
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
	const Vec3 p = vec::add(p_tree_position, Vec3{ 0.0f, kTreeWindHeight, 0.0f });
	const float u = p_wind.rate * p_clock - kTreeGustTravel * vec::dot(p_wind.direction, p);
	float g = 2.0f;
	for (const float f : kTreeGustFrequencies) {
		g += std::sin(f * u);
	}
	const float v = p_wind.variation;
	if (g + (1.0f - v) < 0.0f) {
		g = v - 1.0f;
	}
	return vec::scale(p_wind.direction, (g * v + (1.0f - v)) * kTreeForceScale * p_wind.strength);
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
	return scale > 0.0f ? vec::scale(p_force, 1.0f / scale) : p_force;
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

// SOURCE: notes R13-VG-nodes N4: the broken node is driven by its falling part from then on.
// STAND-IN: no physics part is made and no TreeFallEffect spawned; drive() sets the frame. Settle: the break's
// physics parts (notes R13-VG-nodes Not found).
void TreeSim::break_stem(uint32_t p_node) {
	if (p_node == 0 || p_node >= rig_->bones() || has(p_node, kTreeNodePhysics)) {
		return;
	}
	states_[p_node] |= kTreeNodePhysics;
	stiffness_[p_node] = kTreeBreakStiffness;
	scale_broken(p_node);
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
}

// SOURCE: notes R6-VG2-bones S2 3d: f = dt (1 - c^2) 200 m K toward the rest direction in the parent's current frame.
void TreeSim::restore(uint32_t p_bone, const Vec3 &p_direction, const Transform &p_parent) {
	const TreeRig &r = *rig_;
	const Vec3 rest = vec::normalize(p_parent.transform_vector(r.rest_directions[p_bone]));
	const float c = std::fabs(vec::dot(p_direction, rest));
	const float bend = 1.0f - c * c;
	if (!(bend > kTreeThreshold)) {
		return;
	}
	const Vec3 axis = vec::cross(p_direction, rest);
	if (vec::length(axis) < kTreeThreshold) {
		return;
	}
	const Vec3 toward = vec::cross(axis, p_direction);
	if (vec::length(toward) < kTreeThreshold) {
		return;
	}
	const Vec3 n = vec::normalize(toward);
	const float f = kTreeStep * bend * kTreeRestoring * r.length[p_bone] * stiffness_[p_bone];
	const Vec3 base = frames_[p_bone].trans;
	for (const uint32_t j : r.descendants[p_bone]) {
		const float lever = vec::dot(vec::sub(frames_[j].trans, base), p_direction);
		const Vec3 d = vec::scale(n, lever * f * stiffness_[j]);
		velocities_[j] = vec::add(velocities_[j], d);
		positions_[j] = vec::add(positions_[j], vec::scale(d, kTreeRestoringStep));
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
		// SOURCE: notes R13-VG-nodes N7: a frozen node keeps its own frame with its tip along its up row, unrestored.
		// INFERRED: a node driven by its falling part is rebuilt the same way. Settle: the driven node's rebuild read.
		if (has(c, kTreeNodeFrozen) || has(c, kTreeNodePhysics)) {
			positions_[c] = frames_[c].trans;
			if (t != c && !has(t, kTreeNodeDetached)) {
				positions_[t] = vec::add(positions_[c], vec::scale(frames_[c].up, r.length[c]));
			}
			rebuild(c);
			continue;
		}
		hold_above_ground(t);
		const Vec3 reach = vec::sub(positions_[t], positions_[c]);
		const float reach_length = vec::length(reach);
		Vec3 a = reach_length > kTreeDegenerateBone ? vec::scale(reach, 1.0f / reach_length) : parent.up;
		if (r.rigid[t] != 0) {
			a = parent.transform_vector(r.rest_directions[c]);
			positions_[t] = vec::add(positions_[c], vec::scale(a, r.length[c]));
		} else if (r.children[c].size() == 1) {
			positions_[t] = vec::add(positions_[c], vec::scale(a, r.length[c]));
		}
		if (fork || r.rigid[c] != 0) {
			positions_[c] = parent.transform_point(r.offsets[c]);
		}
		if (r.rigid[t] == 0) {
			restore(c, a, parent);
		}
		const Vec3 side = parent.transform_vector(r.sides[c]);
		const Vec3 x = vec::normalize(vec::cross(a, side));
		frames_[c] = Transform{ x, a, vec::normalize(vec::cross(x, a)), positions_[c] };
		rebuild(c);
	}
}

// SOURCE: notes R13-VG-nodes L3: each free node below node 1 inside a record's sphere is pushed away from its centre
// by min(500, (R - dist) s) dt (0.5 |cos| + 0.5) 0.1 (h + 1) W / (K + 1), s = g S for kind 2 and 4 S otherwise.
void TreeSim::push_influences(std::span<const TreeInfluence> p_influences, float p_clock) {
	const TreeRig &r = *rig_;
	const float g = tree_influence_gust(p_clock);
	for (const uint32_t j : r.driven) {
		if (r.rigid[j] != 0 || has(j, kTreeNodeDetached | kTreeNodePhysics)) {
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
		velocities_[j] = vec::add(velocities_[j], vec::scale(p_local_force, weight));
	}
	if (!p_influences.empty()) {
		push_influences(p_influences, p_clock);
	}
	for (const uint32_t j : r.driven) {
		if (r.rigid[j] != 0 || has(j, kTreeNodeDetached | kTreeNodePhysics)) {
			continue;
		}
		Vec3 v = velocities_[j];
		if (j > 2) {
			v.y -= kTreeGravity;
		}
		positions_[j] = vec::add(positions_[j], vec::scale(v, kTreeStep));
		velocities_[j] = vec::scale(v, 1.0f / (kTreeStep + kTreeDampingBase));
	}
	if (!positions_.empty()) {
		rebuild(0);
	}
}

void TreeSim::bone_offsets(std::vector<Transform> &r_offsets) const {
	r_offsets.assign(frames_.size(), Transform{});
	for (size_t i = 1; i < frames_.size(); ++i) {
		r_offsets[i] = has(uint32_t(i), kTreeNodeHidden) ? Transform{ Vec3{}, Vec3{}, Vec3{}, Vec3{} }
														 : frames_[i].then_inner(rig_->rest_frames_inverse[i]);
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
	for (Transform &pose : r_poses) {
		pose = back.then_inner(pose);
	}
}

std::vector<Transform> tree_bone_poses(const TreeSim &p_sim, const core::level::LevelTransform &p_tree) {
	std::vector<Transform> out;
	tree_bone_poses(p_sim, p_tree, out);
	return out;
}

std::optional<uint32_t> add_level_tree(LevelTrees &r_trees, const core::level::PlacedObject &p_object,
		const core::level::LevelTransform &p_transform, size_t p_object_index) {
	if (!p_object.mesh || p_object.mesh->entity_type != core::level::MeshEntityType::VegetationTree ||
			!p_object.entity.is_a("VegetationTreeEntityData")) {
		return std::nullopt;
	}
	const auto seen = std::find(r_trees.entities.begin(), r_trees.entities.end(), p_object.entity);
	const size_t rig = size_t(seen - r_trees.entities.begin());
	if (seen == r_trees.entities.end()) {
		core::Result<TreeRig> parsed = read_tree_rig(p_object.entity);
		r_trees.entities.push_back(p_object.entity);
		r_trees.rigs.push_back(parsed ? std::make_shared<const TreeRig>(std::move(*parsed)) : nullptr);
		if (!parsed) {
			r_trees.failures.push_back(parsed.error().message);
		}
	}
	if (r_trees.rigs[rig] == nullptr) {
		return std::nullopt;
	}
	r_trees.trees.push_back(TreePlacement{ uint32_t(rig), p_transform });
	r_trees.objects.push_back(p_object_index);
	return uint32_t(r_trees.trees.size() - 1);
}

LevelTrees level_trees(const core::level::World &p_world) {
	LevelTrees out;
	for (size_t o = 0; o < p_world.objects.size(); ++o) {
		(void)add_level_tree(out, p_world.objects[o], p_world.objects[o].transform, o);
	}
	return out;
}

// INFERRED: a tree's bounding box for the influence intake is its rest nodes' box set in place. Settle: the box the
// intake reads (notes R13-VG-nodes L2) traced to its source.
TreeForest::TreeForest(std::vector<std::shared_ptr<const TreeRig>> p_rigs, std::vector<TreePlacement> p_trees,
		const VegetationSystemSettings &p_settings) :
		rigs_(std::move(p_rigs)), trees_(std::move(p_trees)), states_(trees_.size()), bounds_(trees_.size()),
		settings_(p_settings) {
	for (size_t t = 0; t < trees_.size(); ++t) {
		const TreePlacement &tree = trees_[t];
		if (tree.rig >= rigs_.size() || rigs_[tree.rig] == nullptr || rigs_[tree.rig]->rest.empty()) {
			bounds_[t] = Bounds{ tree.transform.trans, 0.0f };
			continue;
		}
		Vec3 low{ 1e30f, 1e30f, 1e30f }, high{ -1e30f, -1e30f, -1e30f };
		const float k = tree.transform.scale;
		const Transform placed{ vec::scale(tree.transform.right, k), vec::scale(tree.transform.up, k),
			vec::scale(tree.transform.forward, k), tree.transform.trans };
		for (const Transform &rest : rigs_[tree.rig]->rest) {
			const Vec3 p = placed.transform_point(rest.trans);
			low = { std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z) };
			high = { std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z) };
		}
		bounds_[t] = Bounds{ vec::scale(vec::add(low, high), 0.5f), 0.5f * vec::length(vec::sub(high, low)) };
	}
	// INFERRED: until a caller gives a tree's mesh box, its cull sphere is its rest nodes' box. Settle: the local box
	// the registration reads (notes R15-VG-cull R1) traced to its mesh field.
	cull_ = bounds_;
}

// SOURCE: notes R15-VG-cull R1 and K2: the cull sphere's centre is the world box's centre and its radius half the
// box's diagonal.
void TreeForest::set_cull_box(size_t p_tree, const Vec3 &p_low, const Vec3 &p_high) {
	cull_[p_tree] = Bounds{ vec::scale(vec::add(p_low, p_high), 0.5f), 0.5f * vec::length(vec::sub(p_high, p_low)) };
}

// SOURCE: notes R15-VG-cull R3 a and K2: a sphere is out of a view when its radius is below its signed distance to
// any one of the view's six planes.
// STAND-IN: a view with a sweep holds the sphere moved anywhere along the sweep. Settle: how the sun cascades' frusta
// are fitted (notes R15-VG-cull Not found).
bool tree_view_sees(const TreeView &p_view, const Vec3 &p_centre, float p_radius) {
	const Vec3 swept = vec::add(p_centre, p_view.sweep);
	for (const TreePlane &plane : p_view.planes) {
		const float from = vec::dot(plane.normal, p_centre) - plane.distance;
		const float to = vec::dot(plane.normal, swept) - plane.distance;
		if (std::min(from, to) > p_radius) {
			return false;
		}
	}
	return true;
}

// SOURCE: notes R15-VG-cull R3 b, R4 and K11: a tree in any view, shadow views included, reaches the callback.
// INFERRED: every placed tree casts sun shadows. Settle: the caster flag's data field (notes R15-VG-cull Not found).
// STAND-IN: no screen-size or depth-buffer test, as no CullScreenArea is read and no occluder gathered. Settle: the
// tree meshes' MeshLodGroup.CullScreenArea / MeshAsset.CullScale read and the occluder gather built.
bool TreeForest::seen(size_t p_tree) const {
	if (!views_) {
		return true;
	}
	const Bounds &sphere = cull_[p_tree];
	return std::any_of(views_->begin(), views_->end(),
			[&](const TreeView &p_v) { return tree_view_sees(p_v, sphere.centre, sphere.half_diagonal); });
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
			if (event != TreeInfluenceEvent::None) {
				events_.emplace_back(t, event);
			}
		}
	}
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
	const uint32_t budget = (settings_.job_count + 1) * settings_.max_pre_sims_per_job;
	// STAND-IN: one pre-simulation budget for the frame (MaxPreSimsPerJob x 8), not one per job call.
	// Settle: how the job calls split the trees traced.
	const uint32_t pre_simulations = settings_.max_pre_sims_per_job * kTreeJobsPerFrame;
	take_influences(p_sources);
	// SOURCE: notes R15-VG-cull R4 and K14: the callback stamps a set-up tree that is seen within MaxActiveDistance
	// with the count, and queues one not set up while fewer than the activation budget wait.
	in_range_ = 0;
	for (size_t t = 0; t < trees_.size(); ++t) {
		State &s = states_[t];
		const TreePlacement &tree = trees_[t];
		if (vec::length(vec::sub(tree.transform.trans, p_camera)) > settings_.max_active_distance ||
				tree.rig >= rigs_.size() || rigs_[tree.rig] == nullptr) {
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
			s.queued_on_jump = moved;
			queue_.push_back(uint32_t(t));
		}
	}
	// SOURCE: notes R15-VG-cull R5 and K15: the update's body runs only in frames that take a step.
	if (available < kTreeStep) {
		return;
	}
	// SOURCE: notes R15-VG-cull R6 1 and K19: while over the budget, free the tree with the oldest stamp below the
	// count.
	const size_t memory = size_t(settings_.simulation_mem_kb_client) * 1024;
	while (simulation_bytes_ > memory) {
		size_t oldest = trees_.size();
		for (size_t t = 0; t < trees_.size(); ++t) {
			const State &s = states_[t];
			if (s.sim != nullptr && s.stamp < count_ && (oldest == trees_.size() || s.stamp < states_[oldest].stamp)) {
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
		simulation_bytes_ += kTreeSimulationHeader + kTreeSimulationPerNode * s.sim->rig().bones();
		s.stamp = count_ + kTreeSetUpGrace;
		s.pre_simulation = s.queued_on_jump ? kTreePreSimulation : 0.0f;
		s.wants_pre_simulation = !s.queued_on_jump;
		s.posed = s.queued_on_jump;
	}
	queue_.clear();
	// SOURCE: notes R15-VG-cull R6 3 and K18: a tree whose stamp is more than 20 counts old is freed.
	// INFERRED: influence records never hold a tree back, as the step clears them before this test. Settle: notes
	// R15-VG-cull C5 (other record writers and the path without jobs traced).
	for (State &s : states_) {
		if (s.sim != nullptr && s.stamp + kTreeReleaseCounts < count_) {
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
		// INFERRED: the influence gust reads the frame's wind clock, as the level gust does. Settle: the clock the
		// push's t reads (notes R13-VG-nodes L3).
		while (copy >= kTreeStep) {
			s.sim->step(force, held, clock_);
			copy -= kTreeStep;
			++stepped[k];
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
	}
}

}
