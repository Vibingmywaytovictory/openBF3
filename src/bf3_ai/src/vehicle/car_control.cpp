// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/CarControl.cpp, TankControl.cpp, CommonControls.cpp,
// EntryCarMoveTo.cpp, EntryTankMoveTo.cpp and AIBot/BotNavigation.cpp (checkProgress) @c47317b
#include "bf3/ai/vehicle/car_control.h"

#include "bf3/ai/actionplan/action_inline.h"

#include "bf3/core/math.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace bf3::ai {

namespace {

constexpr float kSpaceTweak = 1.3f;
constexpr float kMinSpeed = 2.0f;
constexpr float kStartAngle = 0.2f;
constexpr float kTurnSpeedScale = 0.8f;
constexpr float kMaxResetThrottle = 0.7f;
constexpr float kAngleTimeStep = 2.0f;
constexpr float kProgressRadius = 4.0f;
constexpr double kProgressSeconds = 20.0;
constexpr double kStillSeconds = 0.5;

float sign_of(float p_value) {
	return p_value > 0.0f ? 1.0f : (0.0f > p_value ? -1.0f : 0.0f);
}

float dot2(const Vec2 &p_a, const Vec2 &p_b) {
	return p_a.x * p_b.x + p_a.y * p_b.y;
}

float unsigned_angle(const Vec2 &p_from, const Vec2 &p_to) {
	return std::atan2(std::fabs(p_from.x * p_to.y - p_from.y * p_to.x), dot2(p_from, p_to));
}

// WHY: the pin's getNormal turns a heading onto its normal; the host's normal side is measured, so the turn follows it.
Vec2 normal_of(const CarSituation &p_situation, const Vec2 &p_v) {
	const Vec2 &f = p_situation.forward;
	const Vec2 &n = p_situation.normal;
	const float handedness = f.y * n.x - f.x * n.y >= 0.0f ? 1.0f : -1.0f;
	return { handedness * p_v.y, -handedness * p_v.x };
}

float signed_angle_to(const CarSituation &p_situation, const Vec2 &p_from, const Vec2 &p_to) {
	return car_signed_angle(p_from, normal_of(p_situation, p_from), p_to);
}

const VehicleObstacle *find_obstacle(std::span<const VehicleObstacle> p_obstacles, uint32_t p_handle) {
	if (p_handle == kNoHandle) {
		return nullptr;
	}
	for (const VehicleObstacle &o : p_obstacles) {
		if (o.handle == p_handle) {
			return &o;
		}
	}
	return nullptr;
}

float length_squared(const Vec3 &p_v) {
	return core::vec::dot(p_v, p_v);
}

}

bool VehicleMoveMemory::set_avoid_side(int p_side) {
	const bool switched = avoid_side_changed && p_side != avoid_side && p_side != 0;
	if (p_side == 0) {
		avoid_side_changed = false;
	} else if (avoid_side != p_side && avoid_side != 0) {
		avoid_side_changed = true;
	}
	avoid_side = p_side;
	return switched;
}

void vehicle_space_with_obstacles(std::span<const VehicleObstacle> p_obstacles, uint32_t p_self, const Vec3 &p_origin,
		const Vec3 &p_direction, float &r_front, float &r_back, uint32_t p_ignore) {
	for (const VehicleObstacle &o : p_obstacles) {
		if (o.handle == p_ignore || o.handle == p_self || o.soldier) {
			continue;
		}
		const float radius = o.smallest_radius;
		const Vec3 offset = core::vec::sub(o.position, p_origin);
		const float along = core::vec::dot(p_direction, offset);
		const bool ahead = along > 0.0f;
		const float &space = ahead ? r_front : r_back;
		const float reach = ahead ? along : -along;
		if (reach > radius + space) {
			continue;
		}
		const float distance = core::vec::length(core::vec::sub(offset, core::vec::scale(p_direction, along)));
		if (distance > radius) {
			continue;
		}
		const float limit = reach - std::sqrt(radius * radius - distance * distance);
		float &r_space = ahead ? r_front : r_back;
		if (!(limit > r_space)) {
			r_space = limit;
		}
	}
}

VehicleCollision vehicle_check_collisions(
		const CarSituation &p_situation, uint32_t &r_collided, int p_side, float p_speed_sign, bool p_tight) {
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/CommonControls.cpp @c47317b (checkCollisions' obstacle
	// radius 0.8 and out-of-our-way 0.7 tweaks, the 1 s look-ahead).
	constexpr float kObstacleRadiusTweak = 0.8f;
	constexpr float kOutOfOurWayTweak = 0.7f;
	constexpr float kLookAheadSeconds = 1.0f;
	const CarSituation &s = p_situation;
	VehicleCollision out;
	const Vec2 &forward = s.forward;
	const Vec2 &direction = s.desired;
	const float speed = s.desired_speed;
	const Vec2 velocity{ direction.x * speed, direction.y * speed };
	float best_distance_sq = 99999.0f;
	uint32_t best = kNoHandle;
	for (const VehicleObstacle &o : s.obstacles) {
		if (r_collided != kNoHandle && r_collided == o.handle) {
			out.collided_seen = true;
		}
		if (0.0f > p_speed_sign) {
			continue;
		}
		if (o.handle == s.self || o.soldier) {
			continue;
		}
		const float combined = o.radius + s.radius;
		const Vec3 offset = core::vec::sub(o.position, s.position);
		const Vec2 offset2{ offset[0], offset[2] };
		const float distance_sq = length_squared(offset);
		const float reach =
				core::vec::dot(s.facing, s.velocity) * kLookAheadSeconds + std::max(s.radius, 5.0f) + combined;
		if (distance_sq > reach * reach) {
			continue;
		}
		if (distance_sq > speed * speed) {
			const Vec2 predicted{ offset2.x - velocity.x, offset2.y - velocity.y };
			if (dot2(predicted, predicted) > combined * combined) {
				continue;
			}
		}
		const float along = dot2(forward, offset2);
		if (0.0f > along) {
			continue;
		}
		const float cosine = along / std::sqrt(dot2(offset2, offset2));
		const Vec2 perpendicular{ offset2.x - forward.x * along, offset2.y - forward.y * along };
		const float perpendicular_sq = dot2(perpendicular, perpendicular);
		if (perpendicular_sq > combined * combined) {
			continue;
		}
		if (0.5f > cosine && r_collided != o.handle && r_collided != kNoHandle) {
			continue;
		}
		if (best_distance_sq > perpendicular_sq) {
			best_distance_sq = perpendicular_sq;
			best = o.handle;
		}
	}
	if (best == kNoHandle && out.collided_seen && find_obstacle(s.obstacles, r_collided) != nullptr) {
		best = r_collided;
	}
	if (best == kNoHandle) {
		return out;
	}
	const VehicleObstacle *const target = find_obstacle(s.obstacles, best);
	const float avoid_radius = target->radius * kObstacleRadiusTweak + s.radius;
	const float avoid_radius_sq = avoid_radius * avoid_radius;
	const Vec2 own{ s.position[0], s.position[2] };
	const Vec2 at{ target->position[0], target->position[2] };
	Vec2 to_target{ at.x - own.x, at.y - own.y };
	const float distance = std::sqrt(dot2(to_target, to_target));
	if (1e-05f > distance) {
		return out;
	}
	to_target = { to_target.x / distance, to_target.y / distance };
	out.dot_forward = dot2(to_target, forward);
	out.touching = target->radius + s.radius > distance;
	const float ahead_seconds = p_tight ? 0.25f : 0.5f;
	const Vec2 ahead{ ahead_seconds * s.velocity[0] + own.x, ahead_seconds * s.velocity[2] + own.y };
	Vec2 to_target_ahead{ at.x - ahead.x, at.y - ahead.y };
	const float ahead_distance = std::sqrt(dot2(to_target_ahead, to_target_ahead));
	to_target_ahead = { to_target_ahead.x / ahead_distance, to_target_ahead.y / ahead_distance };
	if (avoid_radius > ahead_distance) {
		const Vec2 side_normal = normal_of(s, to_target_ahead);
		const Vec2 side_direction = p_side == 2 ? side_normal : Vec2{ -side_normal.x, -side_normal.y };
		out.avoid_angle = signed_angle_to(s, forward, side_direction);
		out.tangent_angle = -666.0f;
	} else {
		const float tangent = std::asin(std::clamp(avoid_radius / ahead_distance, -1.0f, 1.0f));
		const float angle = signed_angle_to(s, forward, to_target_ahead);
		out.tangent_angle = angle;
		out.avoid_angle = p_side == 2 ? angle + tangent : angle - tangent;
	}
	const Vec2 heading_point{ forward.x * out.dot_forward * distance + own.x,
		out.dot_forward * forward.y * distance + own.y };
	const Vec2 heading_miss{ heading_point.x - at.x, heading_point.y - at.y };
	out.out_of_our_way = dot2(heading_miss, heading_miss) > avoid_radius_sq * kOutOfOurWayTweak;
	const float along_desired = dot2(to_target, direction);
	const Vec2 desired_point{ direction.x * along_desired * distance + own.x,
		direction.y * along_desired * distance + own.y };
	const Vec2 desired_miss{ desired_point.x - at.x, desired_point.y - at.y };
	out.passing = dot2(desired_miss, desired_miss) > avoid_radius_sq || (-0.1f > along_desired && p_speed_sign > 0.0f);
	if (0.0f > dot2(to_target, direction) && dot2(forward, direction) > 0.0f) {
		r_collided = kNoHandle;
		out.passing = true;
		out.out_of_our_way = true;
		return out;
	}
	out.angle_to_obstacle = std::fabs(dot2(forward, direction)) > 0.85f ? signed_angle_to(s, direction, to_target)
																		: signed_angle_to(s, forward, to_target);
	out.obstacle = best;
	out.collision = true;
	return out;
}

VehicleSlowDown vehicle_check_slow_down(
		VehicleMoveMemory &r_memory, const CarSituation &p_situation, uint32_t p_change_vehicle) {
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/CommonControls.cpp @c47317b (checkSlowDown's maxDist 8 m).
	constexpr float kMaxDistance = 8.0f;
	const CarSituation &s = p_situation;
	VehicleSlowDown out;
	const float facing_dot = core::vec::dot(s.facing, s.velocity);
	const float speed = core::vec::length(s.velocity) * (facing_dot >= 0.0f ? 1.0f : -1.0f);
	if (2.0f >= speed) {
		return out;
	}
	const Vec3 heading = core::vec::scale(s.facing, sign_of(facing_dot));
	uint32_t lowest_handle = kNoHandle;
	for (const VehicleObstacle &o : s.obstacles) {
		if (o.handle == s.self || !o.mobile || (o.soldier && !o.alive)) {
			continue;
		}
		if (p_change_vehicle != kNoHandle && p_change_vehicle == o.handle) {
			continue;
		}
		// STAND-IN: the sphere's centre is the object's position, as the host gives no sphere offset. Settle: the
		// sphere offset of BF3's vehicle collision data.
		const Vec3 &centre = o.position;
		Vec3 to_centre = core::vec::sub(centre, s.position);
		float distance = core::vec::length(to_centre);
		const float radii = o.smallest_radius + s.smallest_radius;
		if (distance > 1e-05f) {
			to_centre = core::vec::scale(to_centre, 1.0f / distance);
		}
		distance -= radii;
		if (distance > 15.0f) {
			continue;
		}
		const float other_speed = core::vec::length(o.velocity);
		const float along = core::vec::dot(heading, to_centre);
		const Vec3 projected = core::vec::add(core::vec::scale(heading, along * (distance + radii)), s.position);
		if (length_squared(core::vec::sub(centre, projected)) > radii * radii) {
			continue;
		}
		if (o.soldier) {
			continue;
		}
		if (0.75f > along && (!(2.0f > distance) || !(along > 0.0f) || !(other_speed > 2.0f))) {
			continue;
		}
		const bool moving = other_speed > 0.5f;
		float rating = std::max(core::vec::dot(heading, o.velocity) - 1.0f, 0.0f);
		const Vec3 other_direction = moving ? core::vec::scale(o.velocity, 1.0f / other_speed) : o.velocity;
		const bool fast_approach = length_squared(core::vec::sub(o.velocity, s.velocity)) > 100.0f;
		if (fast_approach && r_memory.status == 0) {
			rating = -20.0f;
			out.stop = true;
		}
		if (distance > kMaxDistance && !fast_approach) {
			continue;
		}
		const float other_dot = core::vec::dot(other_direction, heading);
		if (moving && 0.6f > other_dot && other_dot > -0.75f && !fast_approach) {
			continue;
		}
		if (r_memory.ignore_obstacles && r_memory.collided == o.handle && !fast_approach) {
			continue;
		}
		if (out.limit > rating) {
			out.limit = rating;
			lowest_handle = o.handle;
		}
	}
	r_memory.slow_down_target = lowest_handle;
	return out;
}

// SOURCE: OpenBF2 Code/BF2/Math/Vec3.cpp @c47317b (getSignedDiffAngleToDirWithNormal: negative where the target lies
// against the normal).
float tank_turn_factor(float p_speed_magnitude, std::optional<float> p_largest_angle) {
	if (!(std::fabs(p_speed_magnitude) > 3.0f) || !p_largest_angle) {
		return 1.0f;
	}
	const float excess = std::max(std::fabs(*p_largest_angle) - 0.35f, 0.0f);
	return 1.0f - std::min(excess * 2.5f, 1.0f) * 0.7f;
}

// WHY: the pin's tank entry takes the squared distance less the smallest radius against a squared fall-off.
float tank_approach_factor(float p_remaining, float p_smallest_radius) {
	constexpr float kFallOffSquared = 196.0f;
	const float gap = p_remaining * p_remaining - p_smallest_radius - 0.5f;
	if (!(gap < kFallOffSquared)) {
		return 1.0f;
	}
	return std::max(gap / kFallOffSquared, 0.35f);
}

// STAND-IN: atan2 of the cross and dot products, where the pin folds pi/2 - acos(to . normal); a target straight behind
// gives pi here and 0 there. Settle: follow getSignedDiffAngleToDirWithNormal @c47317b.
float car_signed_angle(const Vec2 &p_from, const Vec2 &p_normal, const Vec2 &p_to) {
	const float angle = unsigned_angle(p_from, p_to);
	return dot2(p_normal, p_to) < 0.0f ? -angle : angle;
}

void car_reverse_angle(float &r_angle) {
	const float magnitude = std::fabs(r_angle);
	if (!(magnitude > std::numbers::pi_v<float> * 0.5f)) {
		return;
	}
	r_angle = sign_of(r_angle) * (std::numbers::pi_v<float> - magnitude);
}

float car_trace_length(float p_radius) {
	return p_radius + 10.0f;
}

float car_space_radius(float p_radius) {
	return p_radius * kSpaceTweak;
}

CarControls car_control_towards_direction(
		const Vec2 &p_velocity, const Vec3 &p_rotational_speed, float p_speed, const CarCommand &p_command) {
	CarControls out;
	const float velocity = std::sqrt(dot2(p_velocity, p_velocity));
	float angle = p_command.angle;
	if (p_command.mode != 0.0f && p_command.speed_sign != p_command.mode && velocity > 1.0f) {
		angle = -angle;
	}
	if (p_command.mode == 0.0f) {
		out.turn = std::min(std::fabs(angle * 3.0f), 1.0f) * -sign_of(angle);
		return out;
	}
	out.turn = std::clamp(angle * 3.0f, -1.0f, 1.0f);
	float speed = p_speed * p_command.mode;
	// INFERRED: the angular velocity is in the hull frame (z roll, x pitch). Settle: BF2's frame for the vehicle's rotational
	// speed.
	const float tilt = std::max(std::fabs(p_rotational_speed[2]), std::fabs(p_rotational_speed[0]));
	if (tilt > 0.15f) {
		speed = (1.0f - std::min((tilt - 0.15f) / 0.7f, 1.0f) * 0.8f) * speed;
	}
	if (std::fabs(speed) > p_command.speed_limit) {
		speed = sign_of(speed) * p_command.speed_limit;
	}
	const float response = std::min((speed - velocity * p_command.speed_sign) / 3.0f, 1.0f) + speed / 15.0f;
	out.throttle = std::clamp(response, -1.0f, 1.0f);
	if (out.throttle != 0.0f && !(1.5f <= velocity)) {
		out.throttle = sign_of(out.throttle);
	}
	return out;
}

CarControls tank_control_towards_direction(const Vec2 &p_velocity, float p_speed, const CarCommand &p_command) {
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/TankControl.cpp @c47317b (controlTowardsDirection's
	// minVelocity 1 m/s and maxSpeed 2 m/s).
	constexpr float kTurnMinVelocity = 1.0f;
	constexpr float kTurnFullVelocity = 2.0f;
	CarControls out;
	const float velocity = std::sqrt(dot2(p_velocity, p_velocity));
	float angle = p_command.angle;
	if (p_command.mode != 0.0f && p_command.speed_sign != p_command.mode && velocity > 1.0f) {
		angle = -angle;
	}
	const float ratio = std::min(velocity / kTurnFullVelocity, 1.0f);
	if (velocity < kTurnMinVelocity) {
		angle = 0.0f;
	}
	const float scaled = ratio * ratio * angle;
	if (p_command.mode == 0.0f) {
		out.turn = sign_of(scaled) * std::min(std::fabs(scaled) * 3.0f, 1.0f);
		return out;
	}
	out.turn = std::clamp(scaled * 3.0f, -1.0f, 1.0f);
	float speed = p_speed * p_command.mode;
	if (std::fabs(speed) > p_command.speed_limit) {
		speed = sign_of(speed) * p_command.speed_limit;
	}
	const float response = std::min((speed - velocity * p_command.speed_sign) / 3.0f, 1.0f);
	out.throttle = std::clamp(speed / 15.0f + sign_of(response) * response * response, -1.0f, 1.0f);
	if (out.throttle != 0.0f && !(1.5f <= velocity)) {
		out.throttle = sign_of(out.throttle);
	}
	return out;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/TankControl.cpp @c47317b (turnTowardsDirection: rotationTweak
// 2, maxOffsetAngle 0.6, the angle's 0.05 bias, tweak_velocityLimitModifier 0.3, tweak_lowThrottle 0.5 and High 1).
TankTurn tank_turn_towards_direction(float p_angle, bool p_forward, const Vec2 &p_velocity) {
	constexpr float kRotationTweak = 2.0f;
	constexpr float kMaxOffsetAngle = 0.6f;
	constexpr float kOffsetBias = 0.05f;
	constexpr float kVelocityLimitModifier = 0.3f;
	constexpr float kLowThrottle = 0.5f;
	constexpr float kHighThrottle = 1.0f;
	TankTurn out;
	const float velocity = std::sqrt(dot2(p_velocity, p_velocity));
	const float direction = p_forward ? 1.0f : -1.0f;
	const float velocity_limit = std::min(p_angle * p_angle * kVelocityLimitModifier, 1.0f);
	out.controls.turn = -sign_of(p_angle) * direction;
	const float offset = std::min((std::fabs(p_angle) + kOffsetBias) / kMaxOffsetAngle, 1.0f);
	out.rotational_speed = offset * out.controls.turn * kRotationTweak;
	out.controls.throttle = direction * (velocity > velocity_limit ? kLowThrottle : kHighThrottle);
	return out;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryTankTurnTo.cpp @c47317b (execute: the angle off the
// right axis less a quarter turn, clamped, a half turn added behind; its turn above the turn speed, else a brake).
float tank_turn_to_angle(Vec2 p_forward, Vec2 p_right, Vec2 p_direction) {
	constexpr float kHalfPi = 1.570796371f;
	constexpr float kPi = 3.141592741f;
	normalize(p_direction);
	normalize(p_forward);
	normalize(p_right);
	const float cosine = std::clamp(p_right.x * p_direction.x + p_right.y * p_direction.y, -1.0f, 1.0f);
	float angle = std::clamp(std::acos(cosine) - kHalfPi, -kHalfPi, kHalfPi);
	if (p_forward.x * p_direction.x + p_forward.y * p_direction.y < 0.0f) {
		angle = angle == 0.0f ? kPi : angle + sign_of(angle) * kHalfPi;
	}
	return angle;
}

TankTurnTo tank_turn_to(const Vec2 &p_forward, const Vec2 &p_right, const Vec2 &p_direction, float p_turn_speed,
		const Vec2 &p_velocity, float p_forward_speed) {
	TankTurnTo out;
	const float angle = tank_turn_to_angle(p_forward, p_right, p_direction);
	if (std::fabs(angle) > p_turn_speed) {
		out.turn = tank_turn_towards_direction(angle, true, p_velocity);
		out.turning = true;
	} else {
		out.turn.controls.throttle = car_reset_throttle(p_forward_speed);
	}
	return out;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryTankTurnTo.cpp @c47317b (getCentreOfFacingSide: the
// two lowest-scored corners' midpoint; a corner ahead scores its squared distance, one behind -1).
Vec2 tank_centre_of_facing_side(
		const Vec2 &p_origin, const Vec2 &p_minimum, const Vec2 &p_maximum, const Vec2 &p_facing) {
	std::array<Vec2, 4> corners{ p_minimum, Vec2{ p_minimum.x, p_maximum.y }, Vec2{ p_maximum.x, p_minimum.y },
		p_maximum };
	const float dx = p_facing.x - p_origin.x;
	const float dy = p_facing.y - p_origin.y;
	std::array<float, 4> scores{};
	for (size_t i = 0; i < corners.size(); ++i) {
		corners[i].x -= p_origin.x;
		corners[i].y -= p_origin.y;
		scores[i] = dx * corners[i].x + dy * corners[i].y > 0.0f
				? corners[i].x * corners[i].x + corners[i].y * corners[i].y
				: -1.0f;
	}
	size_t first = 0;
	size_t second = 1;
	if (scores[0] > scores[1]) {
		first = 1;
		second = 0;
	}
	for (size_t i = 2; i < corners.size(); ++i) {
		if (scores[first] > scores[i]) {
			second = first;
			first = i;
		} else if (scores[second] > scores[i]) {
			second = i;
		}
	}
	Vec2 centre = corners[first];
	centre.x = centre.x + corners[second].x;
	centre.y = centre.y + corners[second].y;
	centre.x = centre.x * 0.5f;
	centre.y = centre.y * 0.5f;
	return centre;
}

float car_reset_throttle(float p_forward_speed) {
	const float brake = -std::clamp(p_forward_speed, -kMaxResetThrottle, kMaxResetThrottle);
	if (!(std::fabs(brake) > 0.05f)) {
		return 0.0f;
	}
	return sign_of(brake) * std::max(std::fabs(brake), 0.4f);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/CarControl.cpp @c47317b (resetControls: move releases inputs
// 0, 2 and 1 and brakes input 3; look releases 4 and 5; trigger releases 8, 31, 14..30, 38, 37, 10 and 32).
bool car_reset_controls(PlanInput &r_input, bool p_move, bool p_look, bool p_trigger, float p_forward_speed) {
	if (p_move) {
		r_input.set_input(PlayerInputMap::Yaw, 0.0f);
		r_input.set_input(PlayerInputMap::Roll, 0.0f);
		r_input.set_input(PlayerInputMap::Pitch, 0.0f);
		r_input.set_input(PlayerInputMap::Throttle, car_reset_throttle(p_forward_speed));
	}
	if (p_look) {
		r_input.set_input(PlayerInputMap::MouseLookX, 0.0f);
		r_input.set_input(PlayerInputMap::MouseLookY, 0.0f);
	}
	if (p_trigger) {
		r_input.set_input(PlayerInputMap::Fire, 0.0f);
		r_input.set_input(PlayerInputMap::AltFire, 0.0f);
		for (unsigned i = unsigned(PlayerInputMap::WeaponSelect1); i <= unsigned(PlayerInputMap::PositionSelect8);
				++i) {
			r_input.set_input(PlayerInputMap(i), 0.0f);
		}
		r_input.set_input(PlayerInputMap::Crouch, 0.0f);
		r_input.set_input(PlayerInputMap::Lie, 0.0f);
		r_input.set_input(PlayerInputMap::Use, 0.0f);
		r_input.set_input(PlayerInputMap::Reload, 0.0f);
	}
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/TankControl.cpp @c47317b (resetControls is the car's body with
// its own 0.7 maxThrottle).
bool tank_reset_controls(PlanInput &r_input, bool p_move, bool p_look, bool p_trigger, float p_forward_speed) {
	return car_reset_controls(r_input, p_move, p_look, p_trigger, p_forward_speed);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/TankControl.cpp @c47317b (turnTowardsDirection writes the turn
// and the throttle on the drive controls).
void tank_apply_turn(const TankTurn &p_turn, const AiObjectControlInfo &p_controls, PlanInput &r_input) {
	r_input.set_input(p_controls.drive_turn_control(), p_turn.controls.turn);
	r_input.set_input(p_controls.drive_throttle_control(), p_turn.controls.throttle);
}

float car_turn_factor(float p_speed_magnitude, std::optional<float> p_largest_angle) {
	if (!(std::fabs(p_speed_magnitude) > 1.0f) || !p_largest_angle) {
		return 1.0f;
	}
	const float excess = std::max(std::fabs(*p_largest_angle) - kStartAngle, 0.0f);
	return 1.0f - std::min(excess * 1.8f, 1.0f) * kTurnSpeedScale;
}

float car_approach_factor(float p_remaining, float p_smallest_radius) {
	const float gap = std::max(p_remaining - p_smallest_radius - 0.5f, 0.0f);
	if (!(gap * gap < 225.0f)) {
		return 1.0f;
	}
	return std::max(gap * gap / 225.0f, 0.2f);
}

CarCommand car_action_status(VehicleMoveMemory &r_memory, const CarSituation &p_situation) {
	CarCommand out;
	const CarSituation &s = p_situation;
	const float radius = s.radius;
	const float near_distance = radius * (s.tracked ? 5.0f : 10.0f);
	const float dot = dot2(s.desired, s.forward);
	out.angle = car_signed_angle(s.forward, s.normal, s.desired);
	const bool angle_negative = 0.0f > out.angle;
	out.speed_sign = s.forward_speed >= 0.0f ? 1.0f : -1.0f;
	out.mode = 1.0f;
	int status = r_memory.status;
	const bool reversing = status > 7;
	const float trace_length = car_trace_length(radius);
	CarSpace space = s.space;
	for (const Vec3 &axis : s.back_axes) {
		float front_unused = trace_length;
		vehicle_space_with_obstacles(s.obstacles, s.self, s.space_origin, axis, front_unused, space.back, kNoHandle);
	}
	const float space_radius = car_space_radius(radius);

	uint32_t collided = r_memory.collided;
	int avoid_side = r_memory.avoid_side;
	const VehicleCollision hit = vehicle_check_collisions(s, collided, avoid_side, out.speed_sign, !s.tracked);
	bool collision = hit.collision;
	uint32_t obstacle = hit.obstacle;
	if (collided != kNoHandle && !hit.collided_seen) {
		collision = false;
	}
	if (collision) {
		const VehicleObstacle *const o = find_obstacle(s.obstacles, obstacle);
		const float limit_sq = r_memory.ignore_obstacles ? 2.5f * 2.5f : 1.0f;
		if (obstacle == collided && obstacle != kNoHandle) {
			if (o != nullptr && length_squared(core::vec::sub(o->position, r_memory.collided_at)) > limit_sq) {
				collision = false;
			}
		} else if (o != nullptr) {
			r_memory.collided_at = o->position;
		}
	}
	if (!collision) {
		r_memory.collided = kNoHandle;
		obstacle = kNoHandle;
		collided = kNoHandle;
	}
	bool too_close = false;
	if (collision) {
		r_memory.collided = obstacle;
		collided = obstacle;
		if (avoid_side == 0) {
			const VehicleObstacle *const other = find_obstacle(s.obstacles, collided);
			const float clearance = other != nullptr ? radius + other->smallest_radius * 0.5f : radius;
			const VehicleSideRoom room = other != nullptr && other->mobile && s.side_room
					? s.side_room(*other, clearance + 0.5f)
					: VehicleSideRoom{};
			if (!room.on_nav) {
				avoid_side = 1;
			} else {
				float room_right = room.right;
				float room_left = room.left;
				bool first_side = room_right < room_left;
				const Vec3 right{ s.normal.x, 0.0f, s.normal.y };
				vehicle_space_with_obstacles(s.obstacles, s.self, room.at, right, room_right, room_left, collided);
				const float smaller = std::min(room_left, room_right);
				const float larger = std::max(room_left, room_right);
				too_close = clearance > larger;
				if (smaller > clearance) {
					const Vec2 side_normal = normal_of(s, s.desired);
					const Vec2 to_other{ room.at[0] - s.position[0], room.at[2] - s.position[2] };
					first_side = dot2(to_other, side_normal) > 0.0f;
				} else if (!(clearance * 0.7f > larger)) {
					first_side = room_right < room_left;
				}
				avoid_side = first_side ? 1 : 2;
			}
			if (r_memory.set_avoid_side(avoid_side) && !r_memory.ignore_obstacles) {
				status = 0;
				r_memory.status = 0;
				r_memory.ignore_obstacles = true;
			}
		}
	} else {
		r_memory.set_avoid_side(0);
	}

	bool has_collided = collided != kNoHandle;
	if (has_collided) {
		const VehicleObstacle *const other = find_obstacle(s.obstacles, collided);
		if (other == nullptr) {
			has_collided = false;
			collided = kNoHandle;
		} else {
			const Vec2 other_at{ other->position[0], other->position[2] };
			const Vec2 goal_offset{ s.goal.x - other_at.x, s.goal.y - other_at.y };
			if (other->radius * other->radius > dot2(goal_offset, goal_offset)) {
				const Vec2 to_other{ other_at.x - s.position[0], other_at.y - s.position[2] };
				const float reach = other->radius + radius + 3.0f;
				if (reach * reach > dot2(to_other, to_other)) {
					out.mode = kCarArrivedMode;
					out.angle = 0.0f;
					return out;
				}
			}
		}
	} else {
		avoid_side = 0;
		r_memory.set_avoid_side(0);
	}

	const bool obstacle_angle_negative = 0.0f > hit.angle_to_obstacle;
	const bool wide_space = space.left + space.right > radius * 2.7f && space.front + space.back > radius * 2.7f;
	const bool very_wide_space = space.left + space.right > radius * 3.0f && space.front + space.back > radius * 3.0f;
	const float back_ratio = (space.back - space_radius) / (trace_length - space_radius);
	const float front_ratio = (space.front - space_radius) / (trace_length - space_radius);
	bool stuck = false;
	if (space.front == 0.0f && space.back == 0.0f) {
		stuck = true;
		status = !(dot > 0.0f) ? 8 : 0;
	}
	if (s.tracked) {
		const float ratio = reversing ? back_ratio : front_ratio;
		out.speed_limit = s.max_speed - (1.0f - ratio) * (s.max_speed - s.max_speed * 0.5f);
	} else if (!reversing) {
		out.speed_limit = 0.95f > front_ratio ? 5.0f - (1.0f - front_ratio) * (5.0f - kMinSpeed)
											  : s.max_speed - (1.0f - front_ratio) * (s.max_speed - kMinSpeed);
	} else {
		out.speed_limit = 5.0f - (1.0f - back_ratio) * (5.0f - kMinSpeed);
	}
	if (too_close) {
		out.speed_limit = std::min(out.speed_limit, 7.0f);
	}
	if (!has_collided) {
		r_memory.ignore_obstacles = false;
		r_memory.set_avoid_side(0);
	}
	bool ignoring = r_memory.ignore_obstacles;
	if (ignoring) {
		if (has_collided) {
			const VehicleObstacle *const other = find_obstacle(s.obstacles, collided);
			ignoring = other == nullptr || !other->human_driver;
		}
		if (ignoring && (unsigned(status - 4) <= 2u || status == 13 || status == 14)) {
			status = 0;
			r_memory.status = 0;
		}
	}
	const bool blocking = hit.dot_forward > 0.5f && has_collided && !hit.out_of_our_way && !ignoring;
	const bool pass_blocked = hit.touching && (!s.tracked || hit.dot_forward > 0.8f);
	const float pass_turn =
			s.tracked ? std::min(std::fabs(core::vec::length(s.velocity) * out.speed_sign), 1.0f) * 0.2f : 2.0f;

	switch (status) {
		case 0:
			if (stuck) {
				out.mode = 1.0f;
				out.speed_limit = s.max_speed * 0.5f;
				break;
			}
			if (!(0.0f > dot) && !(space_radius > space.front)) {
				if (collision && !ignoring) {
					r_memory.status = 6;
				} else {
					out.mode = 1.0f;
				}
				break;
			}
			if (near_distance >= s.goal_distance && -0.6f > dot && space.back > space_radius) {
				r_memory.status = 8;
				break;
			}
			if (0.0f > dot && !wide_space) {
				r_memory.status = 12;
				break;
			}
			r_memory.status = angle_negative ? 9 : 11;
			break;
		case 2:
			if (angle_negative) {
				r_memory.status = dot > 0.0f ? 3 : 9;
				break;
			}
			if (dot > 0.9f) {
				r_memory.status = 0;
				break;
			}
			if (space_radius > space.front || blocking) {
				r_memory.status = 11;
				break;
			}
			out.mode = 1.0f;
			out.angle = std::fabs(out.angle);
			break;
		case 3:
			if (!angle_negative) {
				r_memory.status = dot > 0.0f ? 2 : 11;
				break;
			}
			if (dot > 0.9f) {
				r_memory.status = 0;
				break;
			}
			if (space_radius > space.front || blocking) {
				r_memory.status = 9;
				break;
			}
			out.mode = 1.0f;
			out.angle = -std::fabs(out.angle);
			break;
		case 4:
			if (!has_collided || (hit.out_of_our_way && !obstacle_angle_negative)) {
				r_memory.status = 6;
			} else if (space_radius > space.front || pass_blocked) {
				r_memory.status = 13;
			} else {
				out.mode = 1.0f;
				out.angle = -pass_turn;
			}
			break;
		case 5:
			if (!has_collided || (hit.out_of_our_way && obstacle_angle_negative)) {
				r_memory.status = 6;
			} else if (space_radius > space.front || pass_blocked) {
				r_memory.status = 14;
			} else {
				out.mode = 1.0f;
				out.angle = pass_turn;
			}
			break;
		case 6:
			if (!has_collided || (hit.passing && 0.3f > hit.dot_forward)) {
				r_memory.status = 0.0f > out.angle ? 3 : 2;
				break;
			}
			if (hit.touching && !hit.out_of_our_way && hit.dot_forward > 0.0f) {
				r_memory.status = avoid_side == 2 ? 14 : 13;
				break;
			}
			if (space.front >= space_radius) {
				out.angle = hit.avoid_angle;
				break;
			}
			if (r_memory.set_avoid_side(avoid_side == 2 ? 1 : 2) && !r_memory.ignore_obstacles) {
				r_memory.status = 0;
				r_memory.ignore_obstacles = true;
			} else {
				r_memory.status = avoid_side == 2 ? 13 : 14;
			}
			break;
		case 8:
			if (stuck) {
				out.mode = -1.0f;
				out.angle = -out.angle;
				car_reverse_angle(out.angle);
				break;
			}
			if (dot > -0.5f || s.goal_distance > near_distance + 5.0f || space_radius > space.back) {
				r_memory.status = 0;
				out.mode = 1.0f;
				break;
			}
			if (-0.6f > hit.dot_forward && has_collided) {
				r_memory.status = obstacle_angle_negative ? 3 : 2;
				break;
			}
			out.mode = -1.0f;
			car_reverse_angle(out.angle);
			break;
		case 9:
			if (!angle_negative) {
				r_memory.status = dot > 0.0f ? 2 : 11;
				break;
			}
			if (dot > 0.9f && space.front > space_radius) {
				r_memory.status = 0;
			} else if (space_radius > space.back) {
				r_memory.status = 3;
			} else {
				out.mode = -1.0f;
				out.angle = std::fabs(out.angle);
			}
			break;
		case 11:
			if (angle_negative) {
				r_memory.status = dot > 0.0f ? 3 : 9;
				break;
			}
			if (dot > 0.9f && (s.tracked || space.front > space_radius)) {
				r_memory.status = 0;
			} else if (space_radius > space.back) {
				r_memory.status = 2;
			} else {
				out.mode = -1.0f;
				out.angle = -std::fabs(out.angle);
			}
			break;
		case 12:
			if (dot > 0.0f) {
				r_memory.status = 0;
			} else if (near_distance >= s.goal_distance && -0.6f > dot && space.back > space_radius) {
				r_memory.status = 8;
			} else if (very_wide_space) {
				r_memory.status = (s.tracked ? space.right > space.left : angle_negative) ? 9 : 11;
			} else {
				out.mode = -1.0f;
				car_reverse_angle(out.angle);
			}
			break;
		case 13:
			if (!has_collided || (hit.out_of_our_way && !obstacle_angle_negative)) {
				r_memory.status = 6;
			} else if (space_radius > space.back) {
				r_memory.status = 4;
			}
			out.mode = -1.0f;
			out.angle = pass_turn;
			break;
		case 14:
			if (!has_collided || (hit.out_of_our_way && obstacle_angle_negative)) {
				r_memory.status = 6;
			} else if (space_radius > space.back) {
				r_memory.status = 5;
			}
			out.mode = -1.0f;
			out.angle = -pass_turn;
			break;
		default:
			break;
	}
	if (out.speed_limit > s.slow_down) {
		out.speed_limit = s.slow_down;
	}
	if (s.slow_down_stop) {
		out.angle = -2.0f;
	}
	return out;
}

float CarAngleDiff::largest(
		double p_now, const Vec3 &p_position, const Vec2 &p_facing, float p_speed, std::span<const Vec3> p_points) {
	if (!(p_now - last_test_ >= kCarAngleTestSeconds) || p_points.empty()) {
		return largest_;
	}
	last_test_ = p_now;
	const auto length = [](const Vec3 &p_a, const Vec3 &p_b) {
		const float dx = p_a[0] - p_b[0], dy = p_a[1] - p_b[1], dz = p_a[2] - p_b[2];
		return std::sqrt(dx * dx + dy * dy + dz * dz);
	};
	float covered = length(p_position, p_points.front());
	const float range = std::max(p_speed * kAngleTimeStep, 3.0f);
	float out = 0.0f;
	for (size_t i = 0; covered < range && i < p_points.size(); ++i) {
		const Vec3 &from = i == 0 ? p_position : p_points[i - 1];
		const Vec3 &to = p_points[i];
		covered += length(from, to);
		Vec2 leg{ to[0] - from[0], to[2] - from[2] };
		normalize(leg);
		out = std::max(out, unsigned_angle(p_facing, leg));
	}
	largest_ = out;
	return out;
}

bool CarProgress::left(const Vec3 &p_position) const {
	const float dx = anchor_[0] - p_position[0], dy = anchor_[1] - p_position[1], dz = anchor_[2] - p_position[2];
	return dx * dx + dy * dy + dz * dz > kProgressRadius * kProgressRadius;
}

void CarProgress::clear(double p_now) {
	no_throttle_ = p_now;
	no_progress_ = p_now;
	anchor_ = {};
	direction_ = 0;
	direction_turns_ = 0;
}

void CarProgress::resume(double p_paused_seconds) {
	no_throttle_ += p_paused_seconds;
	no_progress_ += p_paused_seconds;
}

void CarProgress::commanded(int p_direction) {
	if (p_direction == 0) {
		return;
	}
	direction_turns_ += direction_ != 0 && p_direction != direction_ ? 1u : 0u;
	direction_ = p_direction;
}

bool CarProgress::check(double p_now, const Vec3 &p_position, float p_throttle, float p_turn) {
	// STAND-IN: reverse throttle is move input; checkProgress's max(throttle, sprint, yaw) restamps a reversing
	// hull, which can then back and fill in place for good. Settle: BF2's progress rule for a reversing hull.
	const float move = std::max(std::fabs(p_throttle), p_turn);
	if (std::fabs(move) <= 0.1f) {
		if (kStillSeconds < p_now - no_throttle_) {
			no_progress_ = p_now;
			return true;
		}
	} else {
		no_throttle_ = p_now;
	}
	const float dx = anchor_[0] - p_position[0], dy = anchor_[1] - p_position[1], dz = anchor_[2] - p_position[2];
	if (dx * dx + dy * dy + dz * dz <= kProgressRadius * kProgressRadius) {
		return p_now - no_progress_ < kProgressSeconds && direction_turns_ <= kMostDirectionTurnsInPlace;
	}
	anchor_ = p_position;
	no_progress_ = p_now;
	direction_turns_ = 0;
	return true;
}

}
