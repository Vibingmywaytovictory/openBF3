#include "bf3/core/gameplay/tree_rig.h"

#include "bf3/core/ebx_db.h"
#include "bf3/core/level/world.h"
#include "bf3/core/util/finite.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace bf3::core::gameplay {

namespace {

Result<bool> field_flag(const EbxInstance &p_tree, std::string_view p_field) {
	const std::optional<EbxValue> v = p_tree.get(p_field);
	const std::optional<bool> b = v ? v->as_bool() : std::nullopt;
	if (!b) {
		return make_error("VegetationTreeEntityData." + std::string(p_field) + " is not a boolean");
	}
	return *b;
}

Result<std::vector<Vec3>> field_translations(const EbxInstance &p_tree) {
	const std::optional<EbxValue> v = p_tree.get("BasePoseTranslations");
	const OptionalEbxArray items = v ? v->as_array() : OptionalEbxArray();
	if (!items || items->empty()) {
		return make_error("VegetationTreeEntityData.BasePoseTranslations is missing or empty");
	}
	std::vector<Vec3> out;
	for (size_t i = 0; i < items->size(); ++i) {
		const std::optional<EbxValue> item = items->get(i);
		const std::optional<Vec3> t = item ? item->as_vec3() : std::nullopt;
		if (!t || !finite(t->x) || !finite(t->y) || !finite(t->z)) {
			return make_error(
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
				// SOURCE: notes R6-VG2-bones checker S1: an R2 bone's base takes the short-base mark and its parent
				// loses it.
				rig.short_base[c] = 1;
				rig.short_base[p_parent] = 0;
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

Result<float> tree_field_number(const EbxInstance &p_tree, std::string_view p_field) {
	const std::optional<EbxValue> v = p_tree.get(p_field);
	const std::optional<float> f = v ? v->as_f32() : std::nullopt;
	if (!f || !finite(*f)) {
		return make_error("VegetationTreeEntityData." + std::string(p_field) + " is not a finite number");
	}
	return *f;
}

Result<TreeRig> build_tree_rig(const TreeRigData &p_data) {
	const size_t n = p_data.translations.size();
	if (n == 0 || p_data.parents.size() != n || p_data.locals.size() != n) {
		return make_error(
				"VegetationTreeEntityData: Hierarchy, BasePoseTransforms and BasePoseTranslations differ in count");
	}
	if (p_data.stem_bones < 1) {
		return make_error("VegetationTreeEntityData.StemBoneCount is not a positive count");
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
	rig.short_base.assign(n, 0);
	rig.descendants.resize(n);
	rig.stem[0] = 1;
	for (size_t i = 0; i < n; ++i) {
		const int32_t parent = p_data.parents[i];
		if (i == 0 ? parent != -1 : (parent < 0 || parent >= int32_t(i))) {
			return make_error("VegetationTreeEntityData.Hierarchy[" + std::to_string(i) +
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
			return make_error("VegetationTreeEntityData: bone " + std::to_string(i) + " has stiffness " +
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

Result<TreeRig> read_tree_rig(const EbxInstance &p_tree) {
	TreeRigData data;
	Result<std::vector<Vec3>> translations = field_translations(p_tree);
	if (!translations) {
		return translations.error();
	}
	data.translations = std::move(*translations);
	const std::optional<EbxValue> hierarchy = p_tree.get("Hierarchy");
	const std::optional<EbxValue> poses = p_tree.get("BasePoseTransforms");
	const OptionalEbxArray parents = hierarchy ? hierarchy->as_array() : OptionalEbxArray();
	const OptionalEbxArray locals = poses ? poses->as_array() : OptionalEbxArray();
	if (!parents || !locals) {
		return make_error("VegetationTreeEntityData: Hierarchy or BasePoseTransforms is missing");
	}
	for (size_t i = 0; i < parents->size(); ++i) {
		const std::optional<EbxValue> p = parents->get(i);
		const std::optional<int64_t> parent = p ? p->as_i64() : std::nullopt;
		if (!parent || *parent < -1 || *parent > int64_t(INT32_MAX)) {
			return make_error("VegetationTreeEntityData.Hierarchy[" + std::to_string(i) + "] is not a bone index");
		}
		data.parents.push_back(int32_t(*parent));
	}
	for (size_t i = 0; i < locals->size(); ++i) {
		const std::optional<EbxValue> l = locals->get(i);
		const std::optional<std::array<Vec3, 4>> rows = l ? l->as_transform() : std::nullopt;
		if (!rows) {
			return make_error(
					"VegetationTreeEntityData.BasePoseTransforms[" + std::to_string(i) + "] is not a LinearTransform");
		}
		data.locals.push_back(Transform::from_axes({ (*rows)[0], (*rows)[1], (*rows)[2] }, (*rows)[3]));
	}
	const std::optional<EbxValue> stem_count = p_tree.get("StemBoneCount");
	const std::optional<int64_t> stem_bones = stem_count ? stem_count->as_i64() : std::nullopt;
	if (!stem_bones || *stem_bones < 1 || *stem_bones > int64_t(UINT32_MAX)) {
		return make_error("VegetationTreeEntityData.StemBoneCount is not a positive count");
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
		Result<float> v = tree_field_number(p_tree, f.name);
		if (!v) {
			return v.error();
		}
		data.*f.value = *v;
	}
	return build_tree_rig(data);
}

Result<TreeBreakData> read_tree_break_data(const EbxInstance &p_tree) {
	TreeBreakData d;
	struct Number {
		std::string_view name;
		float TreeBreakData::*value;
	};
	constexpr Number kNumbers[8] = { { "StemHitpoints", &TreeBreakData::stem_hitpoints },
		{ "BranchHitpoints", &TreeBreakData::branch_hitpoints },
		{ "BranchL2Hitpoints", &TreeBreakData::branch_l2_hitpoints },
		{ "CollisionImpactMultiplier", &TreeBreakData::collision_impact_multiplier },
		{ "StemPhysicsWidth", &TreeBreakData::stem_physics_width },
		{ "PartsTimeToLive", &TreeBreakData::parts_time_to_live },
		{ "FallDirectionStart", &TreeBreakData::fall_direction_start },
		{ "FallDirectionEnd", &TreeBreakData::fall_direction_end } };
	for (const Number &n : kNumbers) {
		Result<float> v = tree_field_number(p_tree, n.name);
		if (!v) {
			return v.error();
		}
		d.*n.value = *v;
	}
	struct Flag {
		std::string_view name;
		bool TreeBreakData::*value;
	};
	constexpr Flag kFlags[2] = { { "ConstraintStemB1", &TreeBreakData::constraint_stem_b1 },
		{ "UsePhysicsShapes", &TreeBreakData::use_physics_shapes } };
	for (const Flag &f : kFlags) {
		Result<bool> v = field_flag(p_tree, f.name);
		if (!v) {
			return v.error();
		}
		d.*f.value = *v;
	}
	return d;
}

std::optional<uint32_t> add_level_tree(LevelTrees &r_trees, const level::PlacedObject &p_object,
		const level::LevelTransform &p_transform, size_t p_object_index) {
	if (!p_object.mesh || p_object.mesh->entity_type != level::MeshEntityType::VegetationTree ||
			!p_object.entity.is_a("VegetationTreeEntityData")) {
		return std::nullopt;
	}
	const auto seen = std::find(r_trees.entities.begin(), r_trees.entities.end(), p_object.entity);
	const size_t rig = size_t(seen - r_trees.entities.begin());
	if (seen == r_trees.entities.end()) {
		Result<TreeRig> parsed = read_tree_rig(p_object.entity);
		r_trees.entities.push_back(p_object.entity);
		r_trees.rigs.push_back(parsed ? std::make_shared<const TreeRig>(std::move(*parsed)) : nullptr);
		Result<TreeBreakData> breaks = read_tree_break_data(p_object.entity);
		r_trees.breaks.push_back(breaks ? std::optional<TreeBreakData>(*breaks) : std::nullopt);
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

LevelTrees level_trees(const level::World &p_world) {
	LevelTrees out;
	for (size_t o = 0; o < p_world.objects.size(); ++o) {
		if (const std::optional<uint32_t> tree =
						add_level_tree(out, p_world.objects[o], p_world.objects[o].transform, o)) {
			out.trees[*tree].casts_sun_shadow = level::casts_sun_shadow(p_world, p_world.objects[o]);
		}
	}
	return out;
}

// SOURCE: notes R17-VG-effects data fields and its checker: the eight EffectBlueprint references of a
// VegetationTreeEntityData, named by the partition each refers to; a null one spawns nothing.
TreeEffects read_tree_effects(const EbxResolver &p_db, const EbxInstance &p_tree) {
	const auto name = [&](std::string_view p_field) {
		const std::optional<EbxValue> v = p_tree.get(p_field);
		const std::optional<EbxRef> r = v ? v->as_ref() : std::nullopt;
		if (!r || r->is_null()) {
			return std::string();
		}
		const Guid partition = r->kind == EbxRef::Kind::External ? r->partition : p_tree.partition().guid();
		return std::string(p_db.name_of(partition).value_or(""));
	};
	TreeEffects out;
	out.collision = name("CollisionEffect");
	out.bullet_impact = name("BulletImpactEffect");
	out.splash_near = name("SplashNearEffect");
	out.splash_distant = name("SplashDistantEffect");
	out.local_wind = name("LocalWindEffect");
	out.stem_rip = name("StemRipEffect");
	out.tree_fall = name("TreeFallEffect");
	out.ground_impact = name("GroundImpactEffect");
	return out;
}

void read_level_tree_effects(LevelTrees &r_trees, const EbxResolver &p_db) {
	r_trees.effects.clear();
	for (const EbxInstance &tree : r_trees.entities) {
		r_trees.effects.push_back(read_tree_effects(p_db, tree));
	}
}
}
