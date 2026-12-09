#include "bf3/sim/soldier_motor.h"

#include "bf3/core/gameplay/soldier_def.h"
#include "bf3/core/util/finite.h"
#include "bf3/core/util/key_values.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace bf3::sim {

static_assert(uint8_t(core::gameplay::SoldierPose::Stand) == uint8_t(Pose::Stand));
static_assert(uint8_t(core::gameplay::SoldierPose::Crouch) == uint8_t(Pose::Crouch));
static_assert(uint8_t(core::gameplay::SoldierPose::Prone) == uint8_t(Pose::Prone));
static_assert(core::gameplay::kSoldierPoseCount == kPoseCount);

namespace {

constexpr std::string_view kGainModels[] = { "fraction_per_reference_tick", "linear", "instant" };
static_assert(std::size(kGainModels) == size_t(GainModel::Instant) + 1 && sizeof(GainModel) == 1);

using Key = core::KeyDef<MotorTuning>;
using core::KeyKind;

#define BF3_TUNING_FIELD(f) [](MotorTuning &t) -> void * { return &t.f; }

const Key kKeys[] = {
	{ "gravity", KeyKind::Float, 0.01f, 100.0f, BF3_TUNING_FIELD(gravity) },
	{ "reference_hz", KeyKind::Float, 1.0f, 1000.0f, BF3_TUNING_FIELD(reference_hz) },
	{ "acceleration_model", KeyKind::Choice, 0, 0, BF3_TUNING_FIELD(acceleration_model), kGainModels },
	{ "deceleration_model", KeyKind::Choice, 0, 0, BF3_TUNING_FIELD(deceleration_model), kGainModels },
	{ "sprint_model", KeyKind::Choice, 0, 0, BF3_TUNING_FIELD(sprint_model), kGainModels },
	{ "air_control_scale", KeyKind::Float, 0.0f, 100.0f, BF3_TUNING_FIELD(air_control_scale) },
	{ "transition_uses_slower_pose", KeyKind::Bool, 0, 0, BF3_TUNING_FIELD(transition_uses_slower_pose) },
	{ "jump_penalty_scales_height", KeyKind::Bool, 0, 0, BF3_TUNING_FIELD(jump_penalty_scales_height) },
	{ "sprint_stands_up", KeyKind::Bool, 0, 0, BF3_TUNING_FIELD(sprint_stands_up) },
	{ "prone_footprint_check", KeyKind::Bool, 0, 0, BF3_TUNING_FIELD(prone_footprint_check) },
	{ "prone_footprint_height", KeyKind::Float, 0.01f, 2.0f, BF3_TUNING_FIELD(prone_footprint_height) },
	{ "character_padding", KeyKind::Float, 0.001f, 0.2f, BF3_TUNING_FIELD(character_padding) },
	{ "predictive_contact_distance", KeyKind::Float, 0.001f, 1.0f, BF3_TUNING_FIELD(predictive_contact_distance) },
	{ "penetration_recovery_speed", KeyKind::Float, 0.0f, 1.0f, BF3_TUNING_FIELD(penetration_recovery_speed) },
	{ "pose_change_max_penetration", KeyKind::Float, 0.0f, 0.5f, BF3_TUNING_FIELD(pose_change_max_penetration) },
	{ "max_collision_iterations", KeyKind::U32, 1, 64, BF3_TUNING_FIELD(max_collision_iterations) },
	{ "max_constraint_iterations", KeyKind::U32, 1, 256, BF3_TUNING_FIELD(max_constraint_iterations) },
	{ "enhanced_internal_edge_removal", KeyKind::Bool, 0, 0, BF3_TUNING_FIELD(enhanced_internal_edge_removal) },
	{ "min_landing_speed", KeyKind::Float, 0.0f, 100.0f, BF3_TUNING_FIELD(min_landing_speed) },
};

#undef BF3_TUNING_FIELD

const core::KeyValueGrammar<MotorTuning> kGrammar{ "motor tuning", kKeys, kMaxMotorTuningBytes, kMaxMotorTuningLines };

using core::float_text;

void hash_bytes(uint64_t &r_hash, const void *p_data, size_t p_size) {
	const unsigned char *b = static_cast<const unsigned char *>(p_data);
	for (size_t i = 0; i < p_size; ++i) {
		r_hash ^= b[i];
		r_hash *= 0x100000001B3ull;
	}
}

template <typename T>
void hash_value(uint64_t &r_hash, const T &p_value) {
	static_assert(std::is_trivially_copyable_v<T>);
	unsigned char bytes[sizeof(T)];
	std::memcpy(bytes, &p_value, sizeof(T));
	hash_bytes(r_hash, bytes, sizeof(T));
}

void hash_curve(uint64_t &r_hash, const Curve &p_curve) {
	for (const CurvePoint &p : p_curve.points) {
		hash_value(r_hash, p.x);
		hash_value(r_hash, p.y);
	}
	hash_value(r_hash, p_curve.count);
}

void hash_speed(uint64_t &r_hash, const StateSpeed &p_s) {
	for (const float f : { p_s.velocity, p_s.forward, p_s.backward, p_s.left, p_s.right, p_s.acceleration_gain, p_s.deceleration_gain, p_s.sprint_gain,
				 p_s.sprint_multiplier, p_s.acceleration_factor, p_s.deceleration_factor, p_s.sprint_factor }) {
		hash_value(r_hash, f);
	}
}

void hash_tuning(uint64_t &r_hash, const MotorTuning &p_t) {
	hash_value(r_hash, p_t.gravity);
	hash_value(r_hash, p_t.reference_hz);
	hash_value(r_hash, p_t.acceleration_model);
	hash_value(r_hash, p_t.deceleration_model);
	hash_value(r_hash, p_t.sprint_model);
	hash_value(r_hash, p_t.air_control_scale);
	hash_value(r_hash, p_t.transition_uses_slower_pose);
	hash_value(r_hash, p_t.jump_penalty_scales_height);
	hash_value(r_hash, p_t.sprint_stands_up);
	hash_value(r_hash, p_t.prone_footprint_check);
	hash_value(r_hash, p_t.prone_footprint_height);
	hash_value(r_hash, p_t.character_padding);
	hash_value(r_hash, p_t.predictive_contact_distance);
	hash_value(r_hash, p_t.penetration_recovery_speed);
	hash_value(r_hash, p_t.pose_change_max_penetration);
	hash_value(r_hash, p_t.max_collision_iterations);
	hash_value(r_hash, p_t.max_constraint_iterations);
	hash_value(r_hash, p_t.enhanced_internal_edge_removal);
	hash_value(r_hash, p_t.min_landing_speed);
}

core::Status validate_tuning(const MotorTuning &p_tuning) {
	MotorTuning t = p_tuning;
	for (const Key &k : kKeys) {
		void *field = k.field(t);
		if (k.kind == KeyKind::Float) {
			const float v = *static_cast<float *>(field);
			if (!(double(v) >= k.min && double(v) <= k.max)) {
				return core::make_error("motor tuning: " + std::string(k.name) + " = " + float_text(v) +
						" is outside " + float_text(float(k.min)) + ".." + float_text(float(k.max)));
			}
		} else if (k.kind == KeyKind::U32) {
			const uint32_t v = *static_cast<uint32_t *>(field);
			if (double(float(v)) < k.min || double(float(v)) > k.max) {
				return core::make_error("motor tuning: " + std::string(k.name) + " = " + std::to_string(v) +
						" is outside " + float_text(float(k.min)) + ".." + float_text(float(k.max)));
			}
		} else if (k.kind == KeyKind::Choice) {
			const uint8_t v = *static_cast<uint8_t *>(field);
			if (v >= k.choices.size()) {
				return core::make_error("motor tuning: " + std::string(k.name) + " has no model " + std::to_string(v));
			}
		}
	}
	return core::Status::success();
}

// INFERRED: a gain is per BF3 30 Hz tick (R-A0), compounded over the sim's 60 Hz ticks, where notes R-B1 G assumed
// a 1/60 s tick. Settle: R-B1 G with the 30 Hz tick.
float gain_factor(GainModel p_model, float p_gain, float p_reference_hz) {
	switch (p_model) {
		case GainModel::FractionPerReferenceTick: {
			const float g = std::fmin(std::fmax(std::fabs(p_gain), 0.0f), 1.0f);
			return float(1.0 - std::pow(1.0 - double(g), double(p_reference_hz) * double(kTickSeconds)));
		}
		case GainModel::Linear:
			return std::fabs(p_gain) * kTickSeconds;
		case GainModel::Instant:
			return 1.0f;
	}
	return 1.0f;
}

core::Result<Curve> to_curve(const std::vector<core::gameplay::CurvePoint> &p_points, const char *p_what) {
	Curve c;
	if (p_points.size() > kMaxCurvePoints) {
		return core::make_error(std::string("motor params: ") + p_what + " has " + std::to_string(p_points.size()) + " points (at most " +
				std::to_string(kMaxCurvePoints) + ")");
	}
	for (size_t i = 0; i < p_points.size(); ++i) {
		if (!std::isfinite(p_points[i].x) || !std::isfinite(p_points[i].y)) {
			return core::make_error(std::string("motor params: ") + p_what + " has a non-finite point");
		}
		c.points[i] = { p_points[i].x, p_points[i].y };
	}
	c.count = uint8_t(p_points.size());
	return c;
}

StateSpeed to_speed(const core::gameplay::StatePoseSpeed &p_s) {
	StateSpeed s;
	s.velocity = p_s.velocity;
	s.forward = p_s.forward;
	s.backward = p_s.backward;
	s.left = p_s.left;
	s.right = p_s.right;
	s.acceleration_gain = p_s.acceleration_gain;
	s.deceleration_gain = p_s.deceleration_gain;
	s.sprint_gain = p_s.sprint_gain;
	s.sprint_multiplier = p_s.sprint_multiplier;
	return s;
}

bool speed_finite(const StateSpeed &p_s) {
	for (const float f : { p_s.velocity, p_s.forward, p_s.backward, p_s.left, p_s.right, p_s.acceleration_gain, p_s.deceleration_gain, p_s.sprint_gain,
				 p_s.sprint_multiplier }) {
		if (!std::isfinite(f) || std::fabs(f) > 1000.0f) {
			return false;
		}
	}
	return p_s.velocity >= 0.0f;
}

void set_factors(StateSpeed &r_s, const MotorTuning &p_t, float p_accel_scale) {
	r_s.acceleration_factor = gain_factor(p_t.acceleration_model, r_s.acceleration_gain * p_accel_scale, p_t.reference_hz);
	r_s.deceleration_factor = gain_factor(p_t.deceleration_model, r_s.deceleration_gain, p_t.reference_hz);
	r_s.sprint_factor = gain_factor(p_t.sprint_model, r_s.sprint_gain * p_accel_scale, p_t.reference_hz);
}

core::Status to_keys(const std::vector<core::gameplay::MoveKeyDef> &p_keys, std::array<MoveKey, kMaxMoveKeys> &r_keys,
		uint8_t &r_count) {
	if (p_keys.size() > kMaxMoveKeys) {
		return core::make_error("motor params: a special move has " + std::to_string(p_keys.size()) +
				" keys (at most " + std::to_string(kMaxMoveKeys) + ")");
	}
	for (size_t i = 0; i < p_keys.size(); ++i) {
		if (!core::finite(p_keys[i].value) || !std::isfinite(p_keys[i].time) ||
				(i > 0 && p_keys[i].time < p_keys[i - 1].time)) {
			return core::make_error("motor params: a special move key is not finite or not in time order");
		}
		r_keys[i] = { p_keys[i].value, p_keys[i].time };
	}
	r_count = uint8_t(p_keys.size());
	return core::Status::success();
}

uint8_t move_pose(const std::optional<core::gameplay::SoldierPose> &p_pose) {
	return p_pose ? uint8_t(*p_pose) : kNoMovePose;
}

core::Result<SpecialMoveParams> to_move(const core::gameplay::SpecialMoveDef &p_def) {
	SpecialMoveParams m;
	BF3_TRY(to_keys(p_def.motion, m.motion, m.motion_count));
	BF3_TRY(to_keys(p_def.gravity, m.gravity, m.gravity_count));
	m.override_pose = move_pose(p_def.override_pose);
	m.reset_pose = move_pose(p_def.reset_pose);
	m.scale_with_distance = p_def.scale_with_distance;
	m.keep_initial_direction = p_def.keep_initial_direction;
	m.optimum_distance = p_def.optimum_distance;
	m.optimum_height = p_def.optimum_height;
	m.optimum_length = p_def.optimum_length;
	m.min_distance_scale = p_def.min_distance_scale;
	m.max_distance_scale = p_def.max_distance_scale;
	m.min_height_scale = p_def.min_height_scale;
	m.max_height_scale = p_def.max_height_scale;
	m.min_length_scale = p_def.min_length_scale;
	m.max_length_scale = p_def.max_length_scale;
	m.exit_velocity = p_def.exit_velocity;
	for (const float f :
			{ m.optimum_distance, m.optimum_height, m.optimum_length, m.min_distance_scale, m.max_distance_scale,
					m.min_height_scale, m.max_height_scale, m.min_length_scale, m.max_length_scale, m.exit_velocity }) {
		if (!std::isfinite(f)) {
			return core::make_error("motor params: a special move value is not finite");
		}
	}
	return m;
}

core::Result<VaultParams> to_vault(const core::gameplay::SpecialMovesDef &p_def) {
	VaultParams v;
	for (size_t k = 0; k < kVaultKindCount; ++k) {
		if (!p_def.vault[k]) {
			return core::make_error(std::string("motor params: SpecialMovesComponentData has no ") +
					core::gameplay::kVaultStateFields[k]);
		}
		core::Result<SpecialMoveParams> plain = to_move(*p_def.vault[k]);
		BF3_TRY(plain);
		v.plain[k] = *plain;
		const std::vector<core::gameplay::VaultVariantDef> &variants = p_def.vault_variants[k];
		if (variants.size() > kMaxVaultVariants) {
			return core::make_error(std::string("motor params: ") + core::gameplay::kVaultVariantFields[k] + " has " +
					std::to_string(variants.size()) + " entries (at most " + std::to_string(kMaxVaultVariants) + ")");
		}
		for (size_t i = 0; i < variants.size(); ++i) {
			const core::gameplay::VaultVariantDef &d = variants[i];
			VaultVariant &out = v.variants[k][i];
			out.distance = d.distance;
			out.distance_tolerance = d.distance_tolerance;
			out.height = d.height;
			out.height_tolerance = d.height_tolerance;
			out.length = d.length;
			out.length_tolerance = d.length_tolerance;
			core::Result<SpecialMoveParams> move = to_move(d.move);
			BF3_TRY(move);
			out.move = *move;
		}
		v.variant_count[k] = uint8_t(variants.size());
	}
	if (p_def.sprint_to_prone) {
		core::Result<SpecialMoveParams> dive = to_move(*p_def.sprint_to_prone);
		BF3_TRY(dive);
		v.sprint_to_prone = *dive;
		v.dive = true;
	}
	v.present = true;
	return v;
}

void hash_keys(uint64_t &r_hash, const std::array<MoveKey, kMaxMoveKeys> &p_keys, uint8_t p_count) {
	hash_value(r_hash, p_count);
	for (size_t i = 0; i < std::min<size_t>(p_count, kMaxMoveKeys); ++i) {
		for (const float f : p_keys[i].value) {
			hash_value(r_hash, f);
		}
		hash_value(r_hash, p_keys[i].time);
	}
}

void hash_move(uint64_t &r_hash, const SpecialMoveParams &p_m) {
	hash_keys(r_hash, p_m.motion, p_m.motion_count);
	hash_keys(r_hash, p_m.gravity, p_m.gravity_count);
	hash_value(r_hash, p_m.override_pose);
	hash_value(r_hash, p_m.reset_pose);
	hash_value(r_hash, p_m.scale_with_distance);
	hash_value(r_hash, p_m.keep_initial_direction);
	for (const float f : { p_m.optimum_distance, p_m.optimum_height, p_m.optimum_length, p_m.min_distance_scale,
				 p_m.max_distance_scale, p_m.min_height_scale, p_m.max_height_scale, p_m.min_length_scale,
				 p_m.max_length_scale, p_m.exit_velocity }) {
		hash_value(r_hash, f);
	}
}

void hash_vault(uint64_t &r_hash, const VaultParams &p_v) {
	for (size_t k = 0; k < kVaultKindCount; ++k) {
		hash_move(r_hash, p_v.plain[k]);
		hash_value(r_hash, p_v.variant_count[k]);
		for (size_t i = 0; i < std::min<size_t>(p_v.variant_count[k], kMaxVaultVariants); ++i) {
			const VaultVariant &x = p_v.variants[k][i];
			for (const float f :
					{ x.distance, x.distance_tolerance, x.height, x.height_tolerance, x.length, x.length_tolerance }) {
				hash_value(r_hash, f);
			}
			hash_move(r_hash, x.move);
		}
	}
	if (p_v.dive) {
		hash_move(r_hash, p_v.sprint_to_prone);
	}
}

std::optional<float> scalar_of(const core::gameplay::SoldierDef &p_def, std::string_view p_state, std::string_view p_name) {
	const core::gameplay::MovementStateDef *s = p_def.state(p_state);
	const std::optional<double> v = s ? s->scalar(p_name) : std::nullopt;
	if (!v || !std::isfinite(*v)) {
		return std::nullopt;
	}
	return float(*v);
}

core::Result<LadderParams> to_ladder(
		const core::gameplay::SoldierDef &p_def, const core::gameplay::MovementStateDef &p_climbing) {
	LadderParams l;
	const auto field = [&](std::string_view p_name, float p_min, float p_max, float &r_out) -> core::Status {
		const std::optional<double> v = p_climbing.scalar(p_name);
		if (!v || !std::isfinite(*v) || *v < p_min || *v > p_max) {
			return core::make_error(
					"motor params: ClimbingStateData." + std::string(p_name) + " is missing or unusable");
		}
		r_out = float(*v);
		return core::Status::success();
	};
	BF3_TRY(field("LateralInputScale", 0.0f, 10.0f, l.lateral_input_scale));
	BF3_TRY(field("DownAngleLimit", 0.0f, 90.0f, l.down_angle_degrees));
	BF3_TRY(field("AttractionVelocity", 0.0f, 100.0f, l.attraction_velocity));
	BF3_TRY(field("PushAwayVelocity", 0.0f, 100.0f, l.push_away_velocity));
	BF3_TRY(field("ClimbHeightOffset", -10.0f, 10.0f, l.climb_height_offset));
	BF3_TRY(field("ClimbOffVerticalDistance", 0.0f, 10.0f, l.off_vertical_distance));
	BF3_TRY(field("ClimbOffVerticalTime", 1e-3f, 10.0f, l.off_vertical_time));
	BF3_TRY(field("ClimbOffHorizontalDistance", 0.0f, 10.0f, l.off_horizontal_distance));
	BF3_TRY(field("ClimbOffHorizontalTime", 1e-3f, 10.0f, l.off_horizontal_time));
	if (!(std::isfinite(p_def.ladder_accept_angle) && p_def.ladder_accept_angle >= 0.0f &&
				p_def.ladder_accept_angle <= 180.0f && std::isfinite(p_def.ladder_accept_angle_pitch) &&
				std::fabs(p_def.ladder_accept_angle_pitch) <= 90.0f)) {
		return core::make_error("motor params: LadderAcceptAngle or LadderAcceptAnglePitch is unusable");
	}
	l.accept_angle_degrees = p_def.ladder_accept_angle;
	l.accept_pitch_degrees = p_def.ladder_accept_angle_pitch;
	l.present = true;
	return l;
}

core::Result<ParachuteParams> to_parachute(const core::gameplay::MovementStateDef &p_chute) {
	ParachuteParams c;
	const auto field = [&](std::string_view p_name, float p_min, float p_max, float &r_out) -> core::Status {
		const std::optional<double> v = p_chute.scalar(p_name);
		if (!v || !std::isfinite(*v) || *v < p_min || *v > p_max) {
			return core::make_error(
					"motor params: ParachuteStateData." + std::string(p_name) + " is missing or unusable");
		}
		r_out = float(*v);
		return core::Status::success();
	};
	BF3_TRY(field("DeployTime", 0.0f, 60.0f, c.deploy_time));
	BF3_TRY(field("TerminalVelocity", 1e-3f, 1000.0f, c.terminal_velocity));
	BF3_TRY(field("ForwardDragCoefficient", 0.0f, 100.0f, c.forward_drag));
	BF3_TRY(field("AngleOfAttack", -90.0f, 90.0f, c.angle_of_attack_degrees));
	BF3_TRY(field("BankOffset", -100.0f, 100.0f, c.bank_offset));
	BF3_TRY(field("ThrottleOffset", -100.0f, 100.0f, c.throttle_offset));
	BF3_TRY(field("BrakeOffset", -100.0f, 100.0f, c.brake_offset));
	BF3_TRY(field("MaxRollVelocity", 0.0f, 3600.0f, c.max_roll_degrees));
	BF3_TRY(field("MaxPitchVelocity", 0.0f, 3600.0f, c.max_pitch_degrees));
	BF3_TRY(field("MaxYawVelocity", 0.0f, 3600.0f, c.max_yaw_degrees));
	c.present = true;
	return c;
}
}

core::Result<MotorTuning> parse_motor_tuning(std::string_view p_text) {
	return core::parse_key_values(p_text, kGrammar);
}

std::string format_motor_tuning(const MotorTuning &p_tuning) {
	return core::format_key_values(p_tuning, kKeys);
}

float eval(const Curve &p_curve, float p_x) {
	const size_t n = std::min<size_t>(p_curve.count, kMaxCurvePoints);
	if (n == 0) {
		return 0;
	}
	if (p_x <= p_curve.points[0].x) {
		return p_curve.points[0].y;
	}
	for (size_t i = 1; i < n; ++i) {
		const CurvePoint &a = p_curve.points[i - 1];
		const CurvePoint &b = p_curve.points[i];
		if (p_x <= b.x) {
			const float span = b.x - a.x;
			if (!(span > 0)) {
				return b.y;
			}
			return a.y + (b.y - a.y) * ((p_x - a.x) / span);
		}
	}
	return p_curve.points[n - 1].y;
}

core::Result<MotorParams> make_motor_params(const core::gameplay::SoldierDef &p_def, const MotorTuning &p_tuning) {
	using core::gameplay::SoldierPose;
	BF3_TRY(validate_tuning(p_tuning));
	MotorParams p;
	p.tuning = p_tuning;
	auto finite_positive = [](float p_v) { return std::isfinite(p_v) && p_v > 0.0f && p_v < 1000.0f; };
	if (!finite_positive(p_def.radius)) {
		return core::make_error("motor params: PhysicalRadius " + float_text(p_def.radius) + " is not a usable radius");
	}
	p.radius = p_def.radius;
	p.mass = finite_positive(p_def.mass) ? p_def.mass : 100.0f;
	if (!(std::isfinite(p_def.max_ascend_angle) && p_def.max_ascend_angle > 0.0f && p_def.max_ascend_angle < 90.0f)) {
		return core::make_error(
				"motor params: MaxAscendAngle " + float_text(p_def.max_ascend_angle) + " is outside 0..90");
	}
	p.max_ascend_degrees = p_def.max_ascend_angle;
	if (const std::optional<float> d = scalar_of(p_def, "OnGroundStateData", "AllowedDistanceFromGround"); d && *d >= 0.0f && *d <= 10.0f) {
		p.allowed_distance_from_ground = *d;
	}
	if (const std::optional<float> h = scalar_of(p_def, "OnGroundStateData", "GroundHugging")) {
		p.ground_hugging = *h != 0.0f;
	}
	const std::optional<float> jump = p_def.jump_height();
	if (!jump || !(*jump >= 0.0f && *jump <= 100.0f)) {
		return core::make_error("motor params: no JumpStateData.JumpHeight");
	}
	p.jump_height = *jump;
	if (std::isfinite(p_def.jump_penalty_time) && p_def.jump_penalty_time >= 0.0f && p_def.jump_penalty_time <= 60.0f) {
		p.jump_penalty_ticks = uint16_t(seconds_to_ticks(p_def.jump_penalty_time));
	}
	if (std::isfinite(p_def.jump_penalty_factor) && p_def.jump_penalty_factor >= 0.0f && p_def.jump_penalty_factor <= 1.0f) {
		p.jump_penalty_factor = p_def.jump_penalty_factor;
	}
	if (const std::optional<float> f = scalar_of(p_def, "InAirStateData", "FreeFallVelocity"); f && *f > 0.0f && *f < 1000.0f) {
		p.free_fall_velocity = *f;
	}
	if (finite_positive(p_def.body_sprint_multiplier)) {
		p.body_sprint_multiplier = p_def.body_sprint_multiplier;
	}
	if (finite_positive(p_def.max_health)) {
		p.max_health = p_def.max_health;
	}
	if (std::isfinite(p_def.immortal_time_after_spawn) && p_def.immortal_time_after_spawn >= 0.0f && p_def.immortal_time_after_spawn <= 600.0f) {
		p.immortal_ticks = uint16_t(seconds_to_ticks(p_def.immortal_time_after_spawn));
	}
	if (p_def.fall_damage_vertical.empty()) {
		return core::make_error("motor params: no CollisionData fall-damage curve");
	}
	core::Result<Curve> vertical = to_curve(p_def.fall_damage_vertical, "the vertical fall-damage curve");
	BF3_TRY(vertical);
	p.fall_damage_vertical = *vertical;
	core::Result<Curve> horizontal = to_curve(p_def.fall_damage_horizontal, "the horizontal fall-damage curve");
	BF3_TRY(horizontal);
	p.fall_damage_horizontal = *horizontal;

	const core::gameplay::MovementStateDef *on_ground = p_def.state("OnGroundStateData");
	const core::gameplay::StatePoseSpeed *stand_ground = on_ground ? on_ground->pose(SoldierPose::Stand) : nullptr;
	if (stand_ground == nullptr) {
		return core::make_error("motor params: no OnGroundStateData speed for Stand");
	}
	const core::gameplay::MovementStateDef *in_air = p_def.state("InAirStateData");
	const core::gameplay::MovementStateDef *falling = p_def.state("FallingStateData");
	const core::gameplay::MovementStateDef *jumping = p_def.state("JumpStateData");
	const core::gameplay::MovementStateDef *swimming = p_def.state("SwimmingStateData");
	const core::gameplay::MovementStateDef *climbing = p_def.state("ClimbingStateData");
	const core::gameplay::MovementStateDef *sliding = p_def.state("SlidingStateData");
	// SOURCE: notes R-B1 G and its checker C8 (a positive gain closes that fraction of the gap per tick; only OnGround
	// has the negative-gain branch), so the Sliding gains are fractions whatever the tuning's models.
	MotorTuning fraction_tuning = p.tuning;
	fraction_tuning.acceleration_model = GainModel::FractionPerReferenceTick;
	fraction_tuning.deceleration_model = GainModel::FractionPerReferenceTick;
	fraction_tuning.sprint_model = GainModel::FractionPerReferenceTick;
	for (size_t i = 0; i < kPoseCount; ++i) {
		const SoldierPose pose = SoldierPose(i);
		const core::gameplay::PoseDef *def = p_def.pose(pose);
		if (def == nullptr) {
			return core::make_error(std::string("motor params: no CharacterPoseData for ") + core::gameplay::soldier_pose_name(pose));
		}
		PoseParams &pp = p.poses[i];
		if (!(std::isfinite(def->height) && def->height > 0.0f && def->height < 10.0f)) {
			return core::make_error(std::string("motor params: pose ") + core::gameplay::soldier_pose_name(pose) +
					" height " + float_text(def->height) + " is unusable");
		}
		pp.height = def->height;
		pp.eye_height = std::isfinite(def->eye_height) ? def->eye_height : def->height;
		pp.step_height = std::isfinite(def->step_height) && def->step_height >= 0.0f && def->step_height <= 2.0f ? def->step_height : 0.0f;
		pp.box_min_expand = def->box_min_expand;
		pp.box_max_expand = def->box_max_expand;
		for (float &f : pp.box_min_expand) {
			f = std::isfinite(f) ? std::fmin(std::fabs(f), 10.0f) : 0.0f;
		}
		for (float &f : pp.box_max_expand) {
			f = std::isfinite(f) ? std::fmin(std::fabs(f), 10.0f) : 0.0f;
		}
		pp.min_look_pitch = def->min_look_pitch;
		pp.max_look_pitch = def->max_look_pitch;
		if (def->throttle_curve.empty()) {
			pp.throttle.points[0] = { 0.0f, 0.0f };
			pp.throttle.points[1] = { 1.0f, 1.0f };
			pp.throttle.count = 2;
		} else {
			core::Result<Curve> throttle = to_curve(def->throttle_curve, "a throttle curve");
			BF3_TRY(throttle);
			pp.throttle = *throttle;
		}
		for (size_t q = 0; q < kPoseCount; ++q) {
			const std::optional<float> &seconds = def->transition_to[q];
			if (q != i && seconds && std::isfinite(*seconds) && *seconds >= 0.0f && *seconds <= 60.0f) {
				pp.transition_ticks[q] = uint16_t(seconds_to_ticks(*seconds));
			}
		}
		const core::gameplay::StatePoseSpeed *ground = on_ground->pose(pose);
		pp.on_ground = to_speed(ground != nullptr ? *ground : *stand_ground);

		auto state_speed = [&](const core::gameplay::MovementStateDef *p_state) {
			const core::gameplay::StatePoseSpeed *s = p_state ? p_state->pose(pose) : nullptr;
			// INFERRED: a pose the state lists no PoseInfo for uses its Stand row. Settle: a note on a missing pose row.
			if (s == nullptr && p_state != nullptr) {
				s = p_state->pose(SoldierPose::Stand);
			}
			if (s != nullptr) {
				return to_speed(*s);
			}
			// STAND-IN: a state with no PoseInfo row moves at the on-ground speeds without gains. Settle: a note on missing rows.
			StateSpeed fallback = pp.on_ground;
			fallback.acceleration_gain = 0;
			fallback.deceleration_gain = 0;
			fallback.sprint_gain = 0;
			fallback.sprint_multiplier = 0;
			return fallback;
		};
		pp.in_air = state_speed(in_air);
		pp.falling = state_speed(falling);
		pp.jumping = state_speed(jumping);
		pp.swimming = state_speed(swimming);
		pp.climbing = state_speed(climbing);
		pp.sliding = state_speed(sliding);
		for (const StateSpeed *s :
				{ &pp.on_ground, &pp.in_air, &pp.falling, &pp.jumping, &pp.swimming, &pp.climbing, &pp.sliding }) {
			if (!speed_finite(*s)) {
				return core::make_error(std::string("motor params: a speed of pose ") + core::gameplay::soldier_pose_name(pose) + " is not finite");
			}
		}
		set_factors(pp.on_ground, p.tuning, 1.0f);
		set_factors(pp.in_air, p.tuning, p.tuning.air_control_scale);
		set_factors(pp.falling, p.tuning, p.tuning.air_control_scale);
		set_factors(pp.jumping, p.tuning, p.tuning.air_control_scale);
		set_factors(pp.swimming, p.tuning, 1.0f);
		set_factors(pp.climbing, p.tuning, 1.0f);
		set_factors(pp.sliding, fraction_tuning, 1.0f);
	}
	const std::optional<float> under = scalar_of(p_def, "SwimmingStateData", "BodyUnderWater");
	if (swimming != nullptr && under && *under >= 0.0f && *under <= 10.0f && std::isfinite(p_def.water_depth_limit) &&
			p_def.water_depth_limit > 0.0f && p_def.water_depth_limit <= 10.0f) {
		p.swim.present = true;
		p.swim.depth_limit = p_def.water_depth_limit;
		p.swim.body_under_water = *under;
		p.swim.pose_change_during_transition = p_def.allow_pose_change_during_transition;
	}
	if (climbing != nullptr) {
		core::Result<LadderParams> ladder = to_ladder(p_def, *climbing);
		BF3_TRY(ladder);
		p.ladder = *ladder;
	}
	const std::optional<float> input_scale = scalar_of(p_def, "SlidingStateData", "HorizontalInputScale");
	const std::optional<float> gravity_scale = scalar_of(p_def, "SlidingStateData", "GravityScale");
	if (sliding != nullptr && input_scale && gravity_scale && *input_scale >= 0.0f && *input_scale <= 10.0f &&
			*gravity_scale >= 0.0f && *gravity_scale <= 10.0f) {
		p.slide.present = true;
		p.slide.horizontal_input_scale = *input_scale;
		p.slide.gravity_scale = *gravity_scale;
	}
	if (const core::gameplay::MovementStateDef *chute = p_def.state("ParachuteStateData")) {
		core::Result<ParachuteParams> parachute = to_parachute(*chute);
		BF3_TRY(parachute);
		p.parachute = *parachute;
	}
	if (p.poses[size_t(Pose::Stand)].height < 2.0f * p.radius || p.poses[size_t(Pose::Crouch)].height < 2.0f * p.radius) {
		return core::make_error("motor params: the stand or crouch height is below the capsule diameter");
	}
	if (p_def.special_moves) {
		core::Result<VaultParams> vault = to_vault(*p_def.special_moves);
		BF3_TRY(vault);
		p.vault = *vault;
	}
	return p;
}

uint64_t motor_params_hash(const MotorParams &p_params) {
	uint64_t h = 0xCBF29CE484222325ull;
	hash_value(h, p_params.radius);
	hash_value(h, p_params.mass);
	hash_value(h, p_params.max_ascend_degrees);
	hash_value(h, p_params.allowed_distance_from_ground);
	hash_value(h, p_params.ground_hugging);
	hash_value(h, p_params.jump_height);
	hash_value(h, p_params.jump_penalty_ticks);
	hash_value(h, p_params.jump_penalty_factor);
	hash_value(h, p_params.free_fall_velocity);
	hash_value(h, p_params.body_sprint_multiplier);
	hash_value(h, p_params.max_health);
	hash_value(h, p_params.immortal_ticks);
	hash_curve(h, p_params.fall_damage_vertical);
	hash_curve(h, p_params.fall_damage_horizontal);
	for (const PoseParams &pp : p_params.poses) {
		hash_value(h, pp.height);
		hash_value(h, pp.eye_height);
		hash_value(h, pp.step_height);
		for (const float f : pp.box_min_expand) {
			hash_value(h, f);
		}
		for (const float f : pp.box_max_expand) {
			hash_value(h, f);
		}
		hash_value(h, pp.min_look_pitch);
		hash_value(h, pp.max_look_pitch);
		hash_curve(h, pp.throttle);
		for (const uint16_t t : pp.transition_ticks) {
			hash_value(h, t);
		}
		hash_speed(h, pp.on_ground);
		hash_speed(h, pp.in_air);
		hash_speed(h, pp.falling);
		hash_speed(h, pp.jumping);
	}
	hash_tuning(h, p_params.tuning);

	if (p_params.protect_abort_buttons != 0 || p_params.protect_abort_move) {
		hash_value(h, p_params.protect_abort_buttons);
		hash_value(h, uint8_t(p_params.protect_abort_move ? 1 : 0));
	}
	if (p_params.vault.present) {
		hash_vault(h, p_params.vault);
	}
	if (p_params.swim.present) {
		hash_value(h, p_params.swim.depth_limit);
		hash_value(h, p_params.swim.body_under_water);
		hash_value(h, uint8_t(p_params.swim.pose_change_during_transition ? 1 : 0));
		for (const PoseParams &pp : p_params.poses) {
			hash_speed(h, pp.swimming);
		}
	}
	if (p_params.ladder.present) {
		const LadderParams &l = p_params.ladder;
		for (const float f : { l.accept_angle_degrees, l.accept_pitch_degrees, l.lateral_input_scale,
					 l.down_angle_degrees, l.attraction_velocity, l.push_away_velocity, l.climb_height_offset,
					 l.off_vertical_distance, l.off_vertical_time, l.off_horizontal_distance, l.off_horizontal_time }) {
			hash_value(h, f);
		}
		for (const PoseParams &pp : p_params.poses) {
			hash_speed(h, pp.climbing);
		}
	}
	if (p_params.parachute.present) {
		const ParachuteParams &c = p_params.parachute;
		for (const float f : { c.deploy_time, c.terminal_velocity, c.forward_drag, c.angle_of_attack_degrees,
					 c.bank_offset, c.throttle_offset, c.brake_offset, c.max_roll_degrees, c.max_pitch_degrees,
					 c.max_yaw_degrees }) {
			hash_value(h, f);
		}
	}
	if (p_params.slide.present) {
		hash_value(h, p_params.slide.horizontal_input_scale);
		hash_value(h, p_params.slide.gravity_scale);
		for (const PoseParams &pp : p_params.poses) {
			hash_speed(h, pp.sliding);
		}
	}
	return h;
}

}
