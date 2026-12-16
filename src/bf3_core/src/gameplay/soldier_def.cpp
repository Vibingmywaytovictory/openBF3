#include "bf3/core/gameplay/soldier_def.h"

#include "bf3/core/gameplay/logic_world.h"
#include "bf3/core/ids.h"
#include "bf3/core/ui/key_bindings.h"
#include "gameplay_read.h"

#include <algorithm>
#include <unordered_set>

namespace bf3::core::gameplay {

using namespace detail;

namespace {

constexpr size_t kComponentDepth = 16;
constexpr size_t kComponentLimit = 4096;
constexpr size_t kHubHops = 4;

std::vector<CurvePoint> read_vec2_curve(WorkBudget &r_budget, const EbxStruct &p_object, std::string_view p_field) {
	std::vector<CurvePoint> out;
	const OptionalEbxArray array = array_of(r_budget, p_object.get(p_field));
	if (!array) {
		return out;
	}
	for (const EbxValue point : *array) {
		const std::optional<EbxValue> x = point.get("x");
		const std::optional<EbxValue> y = point.get("y");
		if (x && y && x->as_f32() && y->as_f32()) {
			out.push_back({ *x->as_f32(), *y->as_f32() });
		}
	}
	return out;
}

std::vector<CurvePoint> read_value_at_x(WorkBudget &r_budget, const EbxStruct &p_object, std::string_view p_field) {
	std::vector<CurvePoint> out;
	const OptionalEbxArray array = array_of(r_budget, p_object.get(p_field));
	if (!array) {
		return out;
	}
	for (const EbxValue point : *array) {
		const std::optional<EbxValue> x = point.get("X");
		const std::optional<EbxValue> y = point.get("Value");
		const std::optional<double> nx = x ? number(*x) : std::nullopt;
		const std::optional<double> ny = y ? number(*y) : std::nullopt;
		if (nx && ny) {
			out.push_back({ static_cast<float>(*nx), static_cast<float>(*ny) });
		}
	}
	return out;
}

std::vector<MoveKeyDef> read_move_keys(WorkBudget &r_budget, const EbxStruct &p_move, std::string_view p_field) {
	std::vector<MoveKeyDef> out;
	const OptionalEbxArray array = array_of(r_budget, p_move.get(p_field));
	if (!array) {
		return out;
	}
	for (const EbxValue point : *array) {
		const std::optional<EbxStruct> s = point.as_struct();
		if (!s) {
			continue;
		}
		const std::optional<core::Vec3> value = vec3(*s, "Value");
		const std::optional<double> time = number(*s, "Time");
		if (value && time) {
			out.push_back({ *value, static_cast<float>(*time) });
		}
	}
	return out;
}

std::optional<SoldierPose> move_pose(const EbxStruct &p_move, std::string_view p_field) {
	return soldier_pose_from_name(text_view(p_move, p_field));
}

std::optional<EbxStruct> move_state(
		WorkBudget &r_budget, const EbxResolver &p_db, const EbxStruct &p_owner, std::string_view p_field) {
	const std::optional<EbxValue> value = p_owner.get(p_field);
	std::optional<EbxStruct> state = value ? value->as_struct() : std::nullopt;
	if (!state) {
		if (const std::optional<EbxInstance> target = p_db.follow(p_owner, p_field)) {
			state = target->data();
		}
	}
	if (!state || !r_budget.take_type(*state)) {
		return std::nullopt;
	}
	return state;
}

SupportRaysDef read_support_rays(const EbxStruct &p_common, std::string_view p_field) {
	SupportRaysDef out;
	const std::optional<EbxValue> value = p_common.get(p_field);
	const std::optional<EbxStruct> rays = value ? value->as_struct() : std::nullopt;
	if (rays) {
		out.above_offset = static_cast<float>(number_or(*rays, "RayAboveGunHeightOffset", 0));
		out.above_length = static_cast<float>(number_or(*rays, "RayAboveLength", 0));
		out.below_offset = static_cast<float>(number_or(*rays, "RayBelowGunHeightOffset", 0));
		out.below_length = static_cast<float>(number_or(*rays, "RayBelowLength", 0));
	}
	return out;
}

std::optional<SupportedShootingDef> read_supported_shooting(
		WorkBudget &r_budget, const EbxResolver &p_db, const EbxInstance &p_component) {
	const std::optional<EbxInstance> common = p_db.follow(p_component.data(), "CommonData");
	if (!common || !common->is_a("SupportedShootingCommonData") || !r_budget.take_type(common->data())) {
		return std::nullopt;
	}
	const EbxStruct c = common->data();
	SupportedShootingDef out;
	out.stand = read_support_rays(c, "Stand");
	out.crouch = read_support_rays(c, "Crouch");
	if (const std::optional<EbxValue> value = c.get("AimingConstraints")) {
		if (const std::optional<EbxStruct> aim = value->as_struct()) {
			out.min_yaw = static_cast<float>(number_or(*aim, "MinYaw", 0));
			out.max_yaw = static_cast<float>(number_or(*aim, "MaxYaw", 0));
			out.min_pitch = static_cast<float>(number_or(*aim, "MinPitch", 0));
			out.max_pitch = static_cast<float>(number_or(*aim, "MaxPitch", 0));
		}
	}
	out.enter_action = copy_text(r_budget, text_view(c, "EnterSupportedShootingAction"));
	if (const EbxPartition *input = p_db.partition_by_name(ui::kInputConfigurationPartition)) {
		if (const EbxInstance root = input->primary(); root.is_a("InputConfigurationAsset")) {
			out.disable_firing_while_deploying = boolean(root.data(), "DisableFiringWhileDeployingBipod");
		}
	}
	return out;
}

std::optional<BreathControlDef> read_breath_control(
		WorkBudget &r_budget, const EbxResolver &p_db, const EbxStruct &p_entity) {
	for (const EbxInstance &b : follow_all(r_budget, p_db, p_entity, "BreathControl")) {
		if (!b.is_a("BreathControlData")) {
			continue;
		}
		const EbxStruct d = b.data();
		BreathControlDef out;
		out.time = static_cast<float>(number_or(d, "BreathControlTime", 0));
		out.release_time = static_cast<float>(number_or(d, "BreathControlReleaseTime", 0));
		out.penalty_multiplier = static_cast<float>(number_or(d, "BreathControlPenaltyMultiplier", 0));
		out.penalty_timeout = static_cast<float>(number_or(d, "BreathControlPenaltyTimeout", 0));
		return out;
	}
	return std::nullopt;
}

std::optional<MeleeDef> read_melee(WorkBudget &r_budget, const EbxResolver &p_db, const EbxPartition &p_blueprint) {
	if (!r_budget.take(p_blueprint.instance_count())) {
		return std::nullopt;
	}
	for (size_t i = 0; i < p_blueprint.instance_count(); ++i) {
		const std::optional<EbxInstance> entity = p_blueprint.instance(i);
		if (!entity || !entity->is_a("MeleeEntityData")) {
			continue;
		}
		const std::optional<EbxInstance> common = p_db.follow(entity->data(), "CommonData");
		if (!common || !common->is_a("MeleeEntityCommonData") || !r_budget.take_type(common->data())) {
			return std::nullopt;
		}
		const EbxStruct d = common->data();
		MeleeDef out;
		out.trigger_delay = static_cast<float>(number_or(d, "TriggerDelay", 0));
		out.defend_window = static_cast<float>(number_or(d, "DefendWindow", 0));
		out.kill_delay = static_cast<float>(number_or(d, "KillDelay", 0));
		out.end_delay = static_cast<float>(number_or(d, "MeleeEndDelay", 0));
		out.invalid_zone_deg = static_cast<float>(number_or(d, "InvalidMeleeAttackZone", 0));
		out.attack_distance = static_cast<float>(number_or(d, "MeleeAttackDistance", 0));
		out.max_height_difference = static_cast<float>(number_or(d, "MaxAttackHeightDifference", 0));
		out.kill_damage = static_cast<float>(number_or(d, "KillDamage", 0));
		out.enable_abort = boolean(d, "EnableAbortPossibility").value_or(false);
		return out;
	}
	return std::nullopt;
}

SpecialMoveDef read_special_move(WorkBudget &r_budget, const EbxStruct &p_move) {
	SpecialMoveDef out;
	const EbxStruct &d = p_move;
	out.motion = read_move_keys(r_budget, d, "MotionPoints");
	out.gravity = read_move_keys(r_budget, d, "GravityPoints");
	out.optimum_distance = static_cast<float>(number_or(d, "OptimumDistanceFromObject", 0));
	out.optimum_height = static_cast<float>(number_or(d, "OptimumHeightOfObject", 0));
	out.optimum_length = static_cast<float>(number_or(d, "OptimumLengthOfObject", 0));
	out.min_distance_scale = static_cast<float>(number_or(d, "MinDistanceScale", 1));
	out.max_distance_scale = static_cast<float>(number_or(d, "MaxDistanceScale", 1));
	out.min_height_scale = static_cast<float>(number_or(d, "MinHeightScale", 1));
	out.max_height_scale = static_cast<float>(number_or(d, "MaxHeightScale", 1));
	out.min_length_scale = static_cast<float>(number_or(d, "MinObjectLengthScale", 1));
	out.max_length_scale = static_cast<float>(number_or(d, "MaxObjectLengthScale", 1));
	out.scale_with_distance = boolean(d, "ScaleWithDistanceToObject").value_or(false);
	out.keep_initial_direction = boolean(d, "KeepInitialSoldierDirection").value_or(false);
	out.exit_velocity = static_cast<float>(number_or(d, "ExitAnimationDrivenStateVelocity", 0));
	out.override_pose = move_pose(d, "OverridePose");
	out.reset_pose = move_pose(d, "ResetPose");
	return out;
}

SpecialMovesDef read_special_moves(WorkBudget &r_budget, const EbxResolver &p_db, const EbxInstance &p_component) {
	SpecialMovesDef out;
	const EbxStruct c = p_component.data();
	for (size_t k = 0; k < kVaultStateCount; ++k) {
		if (const std::optional<EbxStruct> state = move_state(r_budget, p_db, c, kVaultStateFields[k])) {
			out.vault[k] = read_special_move(r_budget, *state);
		}
		const OptionalEbxArray list = array_of(r_budget, c.get(kVaultVariantFields[k]));
		if (!list) {
			continue;
		}
		for (const EbxValue element : *list) {
			const std::optional<EbxStruct> s = element.as_struct();
			const std::optional<EbxStruct> state =
					s ? move_state(r_budget, p_db, *s, "SpecialMoveState") : std::nullopt;
			if (!state) {
				continue;
			}
			VaultVariantDef v;
			v.distance = static_cast<float>(number_or(*s, "DistToObject", 0));
			v.distance_tolerance = static_cast<float>(number_or(*s, "DistToObjectTolerance", 0));
			v.height = static_cast<float>(number_or(*s, "HeightOfObject", 0));
			v.height_tolerance = static_cast<float>(number_or(*s, "HeightOfObjectTolerance", 0));
			v.length = static_cast<float>(number_or(*s, "LengthOfObject", 0));
			v.length_tolerance = static_cast<float>(number_or(*s, "LengthOfObjectTolerance", 0));
			v.move = read_special_move(r_budget, *state);
			out.vault_variants[k].push_back(std::move(v));
		}
	}
	if (const std::optional<EbxStruct> state = move_state(r_budget, p_db, c, "SprintToProneState")) {
		out.sprint_to_prone = read_special_move(r_budget, *state);
	}
	return out;
}

PoseDef read_pose(WorkBudget &r_budget, const EbxInstance &p_pose) {
	PoseDef out;
	const EbxStruct d = p_pose.data();
	out.pose = soldier_pose_from_name(text_view(d, "PoseType")).value_or(SoldierPose::Stand);
	out.height = static_cast<float>(number_or(d, "Height", 0));
	out.eye_height = static_cast<float>(number_or(d, "EyePosition.y", 0));
	out.step_height = static_cast<float>(number_or(d, "StepHeight", 0));
	out.collision_type = text(r_budget, d, "CollisionType");
	out.box_min_expand = vec3(d, "CollisionBoxMinExpand").value_or(core::Vec3{});
	out.box_max_expand = vec3(d, "CollisionBoxMaxExpand").value_or(core::Vec3{});
	out.min_look_yaw = static_cast<float>(number_or(d, "LookConstraints.MinLookYaw", 0));
	out.max_look_yaw = static_cast<float>(number_or(d, "LookConstraints.MaxLookYaw", 0));
	out.min_look_pitch = static_cast<float>(number_or(d, "LookConstraints.MinLookPitch", 0));
	out.max_look_pitch = static_cast<float>(number_or(d, "LookConstraints.MaxLookPitch", 0));
	out.throttle_curve = read_vec2_curve(r_budget, d, "ThrottleModifierCurve");
	if (const OptionalEbxArray array = array_of(r_budget, d.get("TransitionTimes"))) {
		for (const EbxValue t : *array) {
			const std::optional<EbxStruct> s = t.as_struct();
			if (!s) {
				continue;
			}
			const std::optional<SoldierPose> to = soldier_pose_from_name(text_view(*s, "ToPose"));
			const std::optional<double> time = number(*s, "TransitionTime");
			if (to && time) {
				out.transition_to[static_cast<size_t>(*to)] = static_cast<float>(*time);
			}
		}
	}
	return out;
}

StatePoseSpeed read_state_pose(const EbxInstance &p_info) {
	StatePoseSpeed out;
	const EbxStruct d = p_info.data();
	out.pose = soldier_pose_from_name(text_view(d, "PoseType")).value_or(SoldierPose::Stand);
	out.velocity = static_cast<float>(number_or(d, "Velocity", 0));
	out.forward = static_cast<float>(number_or(d, "SpeedModifier.ForwardConstant", 1));
	out.backward = static_cast<float>(number_or(d, "SpeedModifier.BackwardConstant", 1));
	out.left = static_cast<float>(number_or(d, "SpeedModifier.LeftConstant", 1));
	out.right = static_cast<float>(number_or(d, "SpeedModifier.RightConstant", 1));
	out.acceleration_gain = static_cast<float>(number_or(d, "AccelerationGain", 0));
	out.deceleration_gain = static_cast<float>(number_or(d, "DecelerationGain", 0));
	out.sprint_gain = static_cast<float>(number_or(d, "SprintGain", 0));
	out.sprint_multiplier = static_cast<float>(number_or(d, "SprintMultiplier", 0));
	return out;
}

void collect_components(WorkBudget &r_budget, const EbxResolver &p_db, const EbxInstance &p_object, size_t p_depth, std::vector<EbxInstance> &r_out) {
	if (p_depth > kComponentDepth) {
		return;
	}
	for (const EbxInstance &c : follow_all(r_budget, p_db, p_object.data(), "Components")) {
		if (r_out.size() >= kComponentLimit) {
			return;
		}
		r_out.push_back(c);
		collect_components(r_budget, p_db, c, p_depth + 1, r_out);
	}
}

std::optional<EbxInstance> first_of(WorkBudget &r_budget, const std::vector<EbxInstance> &p_components, std::string_view p_type) {
	if (!r_budget.take(p_components.size())) {
		return std::nullopt;
	}
	for (const EbxInstance &c : p_components) {
		if (c.is_a(p_type)) {
			return c;
		}
	}
	return std::nullopt;
}

std::string_view field_name_of(const EbxInstance &p_target, int32_t p_field) {
	const EbxPartition &partition = p_target.partition();
	const EbxPartition::Lookup *found = partition.lookup(p_target.data().complex(), static_cast<uint32_t>(p_field));
	return found != nullptr ? partition.field_name(found->first_field) : std::string_view();
}

struct UnlockTarget {
	std::string type;
	std::string field;
};

std::vector<UnlockTarget> unlock_targets(WorkBudget &r_budget, const LogicConnections &p_connections, const EbxInstance &p_unlock) {
	std::vector<UnlockTarget> out;
	std::unordered_set<InstanceKey, InstanceKeyHash> frontier{ InstanceKey::of(p_unlock) };
	for (size_t hop = 0; hop < kHubHops && !frontier.empty(); ++hop) {
		if (!r_budget.take(p_connections.property.size())) {
			return out;
		}
		std::unordered_set<InstanceKey, InstanceKeyHash> next;
		for (const LogicConnection &c : p_connections.property) {
			if (!frontier.contains(InstanceKey::of(c.source))) {
				continue;
			}
			if (c.target.type_name().ends_with("HubEntityData")) {
				next.insert(InstanceKey::of(c.target));
				continue;
			}
			if (!r_budget.take_type(c.target.data())) {
				return out;
			}
			UnlockTarget target;
			target.type = copy_text(r_budget, c.target.type_name());
			target.field = copy_text(r_budget, field_name_of(c.target, c.target_field));
			out.push_back(std::move(target));
		}
		frontier = std::move(next);
	}
	return out;
}

size_t common_prefix(std::string_view p_a, std::string_view p_b) {
	size_t n = 0;
	while (n < p_a.size() && n < p_b.size() && to_lower_ascii(p_a[n]) == to_lower_ascii(p_b[n])) {
		++n;
	}
	return n;
}

}

std::optional<SoldierPose> soldier_pose_from_name(std::string_view p_name) {
	if (p_name.ends_with("_Stand") || p_name == "Stand") {
		return SoldierPose::Stand;
	}
	if (p_name.ends_with("_Crouch") || p_name == "Crouch") {
		return SoldierPose::Crouch;
	}
	if (p_name.ends_with("_Prone") || p_name == "Prone") {
		return SoldierPose::Prone;
	}
	return std::nullopt;
}

const char *soldier_pose_name(SoldierPose p_pose) {
	switch (p_pose) {
		case SoldierPose::Stand:
			return "stand";
		case SoldierPose::Crouch:
			return "crouch";
		case SoldierPose::Prone:
			return "prone";
	}
	return "?";
}

// INFERRED: a Vec2 curve (ThrottleModifierCurve, the fall damage curves) is linear between points and flat past its
// ends. Settle: a note on the curve evaluation.
float eval_curve(const std::vector<CurvePoint> &p_points, float p_x) {
	if (p_points.empty()) {
		return 0;
	}
	if (p_x <= p_points.front().x) {
		return p_points.front().y;
	}
	for (size_t i = 1; i < p_points.size(); ++i) {
		const CurvePoint &a = p_points[i - 1];
		const CurvePoint &b = p_points[i];
		if (p_x <= b.x) {
			const float span = b.x - a.x;
			if (!(span > 0)) {
				return b.y;
			}
			return a.y + (b.y - a.y) * ((p_x - a.x) / span);
		}
	}
	return p_points.back().y;
}

const StatePoseSpeed *MovementStateDef::pose(SoldierPose p_pose) const {
	for (const StatePoseSpeed &p : poses) {
		if (p.pose == p_pose) {
			return &p;
		}
	}
	return nullptr;
}

std::optional<double> scalar_field(std::span<const std::pair<std::string, double>> p_scalars, std::string_view p_name) {
	for (const auto &[name, value] : p_scalars) {
		if (name == p_name) {
			return value;
		}
	}
	return std::nullopt;
}

std::optional<double> MovementStateDef::scalar(std::string_view p_name) const {
	return scalar_field(scalars, p_name);
}

const PoseDef *SoldierDef::pose(SoldierPose p_pose) const {
	for (const PoseDef &p : poses) {
		if (p.pose == p_pose) {
			return &p;
		}
	}
	return nullptr;
}

const MovementStateDef *SoldierDef::state(std::string_view p_type) const {
	for (const MovementStateDef &s : states) {
		if (s.type == p_type) {
			return &s;
		}
	}
	return nullptr;
}

std::optional<float> SoldierDef::ground_speed(SoldierPose p_pose) const {
	const MovementStateDef *s = state("OnGroundStateData");
	const StatePoseSpeed *p = s ? s->pose(p_pose) : nullptr;
	return p ? std::optional<float>(p->velocity * p->forward) : std::nullopt;
}

std::optional<float> SoldierDef::sprint_speed() const {
	const MovementStateDef *s = state("OnGroundStateData");
	const StatePoseSpeed *p = s ? s->pose(SoldierPose::Stand) : nullptr;
	return p ? std::optional<float>(p->velocity * p->forward * p->sprint_multiplier) : std::nullopt;
}

std::optional<float> SoldierDef::jump_height() const {
	const MovementStateDef *s = state("JumpStateData");
	const std::optional<double> h = s ? s->scalar("JumpHeight") : std::nullopt;
	return h ? std::optional<float>(static_cast<float>(*h)) : std::nullopt;
}

const SpecializationDef *SoldierDef::specialization(std::string_view p_id) const {
	for (const SpecializationDef &s : specializations) {
		if (iequals_ascii(s.id, p_id)) {
			return &s;
		}
	}
	return nullptr;
}

Result<SoldierDef> read_soldier_def(const EbxResolver &p_db, std::string_view p_blueprint, WorkBudget *p_budget) {
	WorkBudget own;
	WorkBudget &budget = p_budget != nullptr ? *p_budget : own;
	const std::string name = to_lower_ascii(p_blueprint);
	const EbxPartition *partition = p_db.partition_by_name(name);
	if (!partition) {
		return make_error("soldier: no partition `" + name + "`");
	}
	const EbxInstance blueprint = partition->primary();
	BF3_TRY(budget.charge_type(blueprint.data()));
	const std::optional<EbxInstance> entity = p_db.follow(blueprint.data(), "Object");
	if (!entity || !entity->is_a("SoldierEntityData")) {
		return make_error("soldier: `" + name + "` has no SoldierEntityData (primary " + std::string(blueprint.type_name()) + ")");
	}

	BF3_TRY(budget.charge_type(entity->data()));
	SoldierDef out;
	out.blueprint = name;
	const EbxStruct e = entity->data();
	out.max_health = static_cast<float>(number_or(e, "MaxHealth", 0));
	out.low_health_threshold = static_cast<float>(number_or(e, "LowHealthThreshold", 0));
	out.explosion_damage_modifier = static_cast<float>(number_or(e, "ExplosionDamageModifier", 1));
	out.regeneration_delay_modifier = static_cast<float>(number_or(e, "RegenerationDelayModifier", 1));
	out.use_prediction = boolean(e, "UsePrediction").value_or(false);
	out.character_lighting_enable = boolean(e, "CharacterLightingEnable").value_or(false);

	if (const std::optional<EbxInstance> health = p_db.follow(e, "HealthModule"); health && budget.take_type(health->data())) {
		const EbxStruct h = health->data();
		out.regeneration_delay = static_cast<float>(number_or(h, "RegenerationDelay", 0));
		out.regeneration_rate = static_cast<float>(number_or(h, "RegenerationRate", 0));
		out.immortal_time_after_spawn = static_cast<float>(number_or(h, "ImmortalTimeAfterSpawn", 0));
		out.man_down_time = static_cast<float>(number_or(h, "ManDownStateTime", 0));
		out.man_down_health_points = static_cast<float>(number_or(h, "ManDownStateHealthPoints", 0));
		out.post_revive_health = static_cast<float>(number_or(h, "PostReviveHealth", 0));
		out.time_for_corpse = static_cast<float>(number_or(h, "TimeForCorpse", 0));
		out.interactive_man_down = boolean(h, "InteractiveManDown").value_or(false);
		if (const OptionalEbxArray array = array_of(budget, h.get("AbortSpawnImmortalityInputs"))) {
			for (const EbxValue v : *array) {
				if (const std::optional<int32_t> i = v.as_i32()) {
					out.abort_spawn_immortality_inputs.push_back(*i);
				}
			}
		}
	}

	if (const std::optional<EbxInstance> physics = p_db.follow(e, "CharacterPhysics"); physics && budget.take_type(physics->data())) {
		const EbxStruct p = physics->data();
		out.physics = partition_name(budget, p_db, *physics);
		out.mass = static_cast<float>(number_or(p, "Mass", 0));
		out.radius = static_cast<float>(number_or(p, "PhysicalRadius", 0));
		out.max_ascend_angle = static_cast<float>(number_or(p, "MaxAscendAngle", 0));
		out.water_depth_limit = static_cast<float>(number_or(p, "WaterDepthLimit", 0));
		out.jump_penalty_time = static_cast<float>(number_or(p, "JumpPenaltyTime", 0));
		out.jump_penalty_factor = static_cast<float>(number_or(p, "JumpPenaltyFactor", 0));
		out.ladder_accept_angle = static_cast<float>(number_or(p, "LadderAcceptAngle", 0));
		out.ladder_accept_angle_pitch = static_cast<float>(number_or(p, "LadderAcceptAnglePitch", 0));
		out.input_acceleration = static_cast<float>(number_or(p, "InputAcceleration", 0));
		out.radius_to_predict_collision_on_characters = static_cast<float>(number_or(p, "RadiusToPredictCollisionOnCharacters", 0));
		out.allow_pose_change_during_transition = boolean(p, "AllowPoseChangeDuringTransition").value_or(false);
		out.default_state = text(budget, p, "DefaultState");
		if (const std::optional<EbxInstance> sprint = p_db.follow(p, "Sprint"); sprint && budget.take_type(sprint->data())) {
			const EbxStruct s = sprint->data();
			out.continuous_sprint = boolean(s, "AllowContinousSprinting").value_or(false);
			out.sprint_power_decrease_per_second = static_cast<float>(number_or(s, "SprintPowerDecreasePerSecond", 0));
			out.sprint_power_increase_per_second = static_cast<float>(number_or(s, "SprintPowerIncreasePerSecond", 0));
			out.sprint_minimum_power = static_cast<float>(number_or(s, "SprintMinimumPower", 0));
		}
		for (const EbxInstance &pose : follow_all(budget, p_db, p, "Poses")) {
			out.poses.push_back(read_pose(budget, pose));
		}
		for (const EbxInstance &state : follow_all(budget, p_db, p, "States")) {
			MovementStateDef def;
			def.type = copy_text(budget, state.type_name());
			for (const EbxInstance &info : follow_all(budget, p_db, state.data(), "PoseInfo")) {
				def.poses.push_back(read_state_pose(info));
			}
			def.scalars = scalars(budget, state);
			out.states.push_back(std::move(def));
		}
	}

	if (const std::optional<EbxInstance> collision = p_db.follow(e, "CollisionInfo"); collision && budget.take_type(collision->data())) {
		out.fall_damage_vertical = read_value_at_x(budget, collision->data(), "DamageAtVerticalVelocity");
		out.fall_damage_horizontal = read_value_at_x(budget, collision->data(), "DamageAtHorizVelocity");
	}
	if (const std::optional<EbxInstance> sprint = p_db.follow(e, "SprintSettings")) {
		out.sprint_settings = scalars(budget, *sprint);
	}

	std::vector<EbxInstance> components;
	collect_components(budget, p_db, *entity, 0, components);
	if (const std::optional<EbxInstance> body = first_of(budget, components, "SoldierBodyComponentData")) {
		out.body_sprint_multiplier = static_cast<float>(number_or(body->data(), "SprintMultiplier", 1));
	}
	if (const std::optional<EbxInstance> c = first_of(budget, components, "SoldierSuppressionComponentData")) {
		out.suppression = scalars(budget, *c);
		if (const std::optional<EbxValue> reaction = c->get("ReactionToSuppression"); reaction && reaction->as_struct()) {
			for (const char *f : { "SuppressionLowThreshold", "SuppressionHighThreshold", "SuppressionUIThreshold" }) {
				if (const std::optional<double> v = number(*reaction->as_struct(), f)) {
					out.suppression.emplace_back(f, *v);
				}
			}
		}
	}
	if (const std::optional<EbxInstance> c = first_of(budget, components, "SpottingComponentData")) {
		out.spotting = scalars(budget, *c);
	}
	if (const std::optional<EbxInstance> c = first_of(budget, components, "SpottingTargetComponentData")) {
		out.spotting_target = scalars(budget, *c);
	}
	if (const std::optional<EbxInstance> c = first_of(budget, components, "SpecialMovesComponentData")) {
		out.special_moves = read_special_moves(budget, p_db, *c);
	}
	if (const std::optional<EbxInstance> c = first_of(budget, components, "SupportedShootingComponentData")) {
		out.supported_shooting = read_supported_shooting(budget, p_db, *c);
	}
	out.breath_control = read_breath_control(budget, p_db, e);
	out.melee = read_melee(budget, p_db, *partition);
	if (const std::optional<EbxInstance> c = first_of(budget, components, "RagdollComponentData")) {
		if (const std::optional<EbxInstance> asset = p_db.follow(c->data(), "RagdollAsset");
				asset && budget.take_type(asset->data())) {
			out.ragdoll_asset = to_lower_ascii(text(budget, asset->data(), "Name"));
		}
	}

	Result<LogicConnections> wiring = LogicConnections::of(p_db, blueprint, budget);
	if (!wiring) {
		return error_at("soldier " + name, wiring.error());
	}
	const LogicConnections &connections = *wiring;
	BF3_TRY(budget.charge(components.size()));
	for (const EbxInstance &unlock : components) {
		if (!unlock.is_a("UnlockComponentData")) {
			continue;
		}
		const std::optional<EbxInstance> asset = p_db.follow(unlock.data(), "UnlockAsset");
		if (!asset || !asset->is_a("ValueUnlockAsset")) {
			continue;
		}
		BF3_TRY(budget.charge_type(asset->data()));
		bool squad = false;
		if (const std::optional<EbxInstance> user = p_db.follow(asset->data(), "UnlockUserData"); user && budget.take_type(user->data())) {
			squad = boolean(user->data(), "CheckSquad").value_or(false);
		}
		const std::vector<UnlockTarget> targets = unlock_targets(budget, connections, unlock);
		const std::vector<EbxInstance> pairs = follow_all(budget, p_db, asset->data(), "UnlockValues");
		for (size_t i = 0; i < pairs.size(); ++i) {
			SpecializationDef spec;
			spec.unlock = partition_name(budget, p_db, *asset);
			spec.id = text(budget, pairs[i].data(), "Id");
			spec.value = number_or(pairs[i].data(), "UnlockedValue", 0);
			spec.default_value = number_or(pairs[i].data(), "DefaultValue", 0);
			spec.squad = squad;
			// STAND-IN: a value goes to the wired field whose name shares the longest prefix with its Id, else the
			// i-th target. Settle: the data link from an UnlockValues entry to its field.
			if (!targets.empty()) {
				size_t pick = std::min(i, targets.size() - 1);
				size_t best = 0;
				for (size_t t = 0; t < targets.size() && targets.size() > 1; ++t) {

					BF3_TRY(budget.charge_bytes(std::min(spec.id.size(), targets[t].field.size())));
					const size_t n = common_prefix(spec.id, targets[t].field);
					if (n > best) {
						best = n;
						pick = t;
					}
				}

				BF3_TRY(budget.charge_bytes(targets[pick].type.size() + targets[pick].field.size()));
				spec.target_type = targets[pick].type;
				spec.target_field = targets[pick].field;
			}
			out.specializations.push_back(std::move(spec));
		}
	}
	if (const Status spent = budget.status(); !spent) {
		return error_at("soldier " + name, spent.error());
	}
	return out;
}

}
