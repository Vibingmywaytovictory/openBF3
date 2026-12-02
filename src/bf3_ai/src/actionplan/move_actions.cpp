// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ the BAPAMoveTo*, BAPAMoveTo3d* and BAPAMoveAwayFrom3dObject
// .cpp @c47317b
#include "bf3/ai/actionplan/move_actions.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/plan_world.h"
#include "bf3/ai/interpreter/infantry_control.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/main/ai_random.h"

#include <algorithm>
#include <cmath>

namespace bf3::ai {

namespace {

Vec2 xz(const Vec3 &p_v) {
	return { p_v.x, p_v.z };
}

float length2(float p_x, float p_y) {
	return std::sqrt(p_x * p_x + p_y * p_y);
}

// STAND-IN: a plan bot without its own generator draws from one fixed-seed generator. Settle: every plan bot owning
// the AIRandom BotMain keeps.
AIRandom &random_of(PlanBot &r_bot) {
	static AIRandom s_fallback(0);
	AIRandom *const random = r_bot.random();
	return random != nullptr ? *random : s_fallback;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAMoveTo.cpp @c47317b (the constructor's fire threshold,
// rnd * 2^-32 * 14 + 1).
float random_fire_threshold(PlanBot &r_bot) {
	return float(double(random_of(r_bot).next()) * double(2.3283064e-10f) * 14.0 + 1.0);
}

float distance_sqr(const Vec3 &p_a, const Vec3 &p_b) {
	const double dz = double(p_a.z) - p_b.z;
	const double dx = double(p_a.x) - p_b.x;
	const double dy = double(p_a.y) - p_b.y;
	return float(dz * dz + dx * dx + dy * dy);
}

bool fail_direct(bool &r_ok, bool &r_finished) {
	r_ok = false;
	r_finished = true;
	return false;
}

Vec3 object_point(const PlanBot &p_bot, uint32_t p_object, bool p_mobile, const Vec3 &p_previous) {
	const Information *const info = plan_information(p_bot, p_object);
	if (info == nullptr) {
		return p_previous;
	}
	if (!p_mobile || info->mobile() == nullptr) {
		return info->position();
	}
	Vec3 estimate{};
	info->mobile()->position_estimate(estimate);
	return estimate;
}

}

BAPAMoveTo::BAPAMoveTo(PlanBot &r_bot) :
		BAPAction(0), BAPAComponentSoldierPose(SoldierPose::Standing, SoldierPose::Lying, random_fire_threshold(r_bot),
							  SoldierPose::Crouching, 0.0f, kNoHandle, 10.0f, random_of(r_bot)) {
	r_bot.set_move_to_status(0);
}

bool BAPAMoveTo::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	return fail_direct(r_ok, r_finished);
}

int BAPAMoveTo::update(Vec2 &, bool &, bool &, float) {
	return 0;
}

bool BAPAMoveTo::is_finished(PlanBot &r_bot) {
	return end_condition_ != nullptr && end_condition_->evaluate(r_bot);
}

bool BAPAMoveTo::second_point(Vec2 &) {
	return false;
}

bool BAPAMoveTo::largest_angle_diff(float &) {
	return false;
}

float BAPAMoveTo::target_distance() {
	return 0.0f;
}

float BAPAMoveTo::simple_target_distance(PlanBot &r_bot) {
	return std::sqrt(BAPAMoveTo::simple_target_distance_sqr(r_bot));
}

float BAPAMoveTo::simple_target_distance_sqr(PlanBot &r_bot) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	return self != nullptr ? distance_sqr(self->position(), coordinate_) : 0.0f;
}

bool BAPAMoveTo::is_stuck() {
	return false;
}

void BAPAMoveTo::set_is_sprinting(PlanBot &r_bot, bool p_sprinting, const Vec3 &p_point, uint32_t p_target) {
	sprinting_ = p_sprinting;
	PlanSensing *const sensing = r_bot.sensing();
	if (!p_sprinting || sensing == nullptr) {
		return;
	}
	sensing->set_sprint_focus(p_target == kNoHandle ? p_point : Vec3{}, p_target);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAMoveTo.cpp @c47317b (getTargetDir: the direction to walk,
// steering round one obstacle; the cache is always due, so every call recomputes).
bool BAPAMoveTo::target_dir(PlanBot &r_bot, Vec2 p_target, Vec2 &r_dir, Information *p_target_info, bool p_flag) {
	const double now = r_bot.game_time();
	if (now < next_dir_time_) {
		r_dir = cached_dir_;
		return cached_result_;
	}
	cached_result_ = true;
	next_dir_time_ = now;
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (self == nullptr) {
		return true;
	}
	const Vec2 pos = xz(self->position());
	PlanNavigation *const navigation = r_bot.navigation();
	if (uses_pathfinding() && navigation != nullptr &&
			(obstacle_ == kNoHandle || needs_update(r_bot, avoid_point_, obstacle_, obstacle_radius_))) {
		const Vec2 ahead = navigation->first_point_beyond(pos, 10.0f);
		InfantryObstacle found;
		found.handle = obstacle_;
		found.avoid_point = avoid_point_;
		found.position = obstacle_position_;
		found.radius = obstacle_radius_;
		found.damaged = avoiding_;
		const bool took =
				update_infantry_move_to_pos_with_obstacles(r_bot, ahead, object(), found, p_target_info, p_flag);
		obstacle_ = found.handle;
		avoid_point_ = found.avoid_point;
		avoid_distance_ = found.avoid_offset;
		obstacle_position_ = found.position;
		obstacle_radius_ = found.radius;
		avoiding_ = found.damaged;
		if (took) {
			return true;
		}
	}
	r_dir = { p_target.x - pos.x, p_target.y - pos.y };
	float dist = std::sqrt(r_dir.y * r_dir.y + r_dir.x * r_dir.x);
	bool passing = false;
	const Information *const obstacle = plan_information(r_bot, obstacle_);
	if (obstacle == nullptr) {
		obstacle_ = kNoHandle;
	} else {
		const float to_x = obstacle_position_.x - pos.x;
		const float to_y = obstacle_position_.y - pos.y;
		const float obs_dist_sqr = to_y * to_y + to_x * to_x;
		uint32_t current = obstacle_;
		if ((obstacle_radius_ + 1.0f) * (obstacle_radius_ + 1.0f) < obs_dist_sqr) {
			current = kNoHandle;
			obstacle_ = kNoHandle;
		}
		bool own_target = false;
		if (current != kNoHandle) {
			uint32_t change = r_bot.change_target();
			if (const Information *ci = plan_information(r_bot, change); ci != nullptr && !ci->is_primary()) {
				change = ci->primary_object(r_bot.side());
			}
			uint32_t repair = r_bot.repair_target();
			if (const Information *ri = plan_information(r_bot, repair); ri != nullptr && !ri->is_primary()) {
				repair = ri->primary_object(r_bot.side());
			}
			own_target = obstacle_ == repair || obstacle_ == change;
		}
		passing = own_target;
		if (current != kNoHandle) {
			if (!own_target && !avoiding_) {
				passing = to_y * r_dir.y + to_x * r_dir.x < 0.0f;
				if (!passing && p_target_info != nullptr && dist * dist <= to_x * to_x + to_y * to_y) {
					passing = true;
				}
			}
			const Vec2 obs_pos = xz(obstacle->position());
			const float drift_x = obstacle_position_.x - obs_pos.x;
			const float drift_y = obstacle_position_.y - obs_pos.y;
			if (drift_y * drift_y + drift_x * drift_x < 0.25f) {
				const Vec2 goal = xz(coordinate_);
				const float to_goal_x = goal.x - pos.x;
				const float to_goal_y = goal.y - pos.y;
				const float goal_to_obs = length2(obs_pos.x - goal.x, obs_pos.y - goal.y);
				const float r = obstacle_radius_;
				const float reach = (r - goal_to_obs) + 0.8f;
				const bool goal_close = to_goal_y * to_goal_y + to_goal_x * to_goal_x < reach * reach;
				if ((avoiding_ && goal_to_obs <= r &&
							(goal_close || (avoid_distance_ < r && obs_dist_sqr <= (r + 1.0f) * (r + 1.0f)))) ||
						((!passing || own_target) && goal_to_obs <= r && goal_close)) {
					cached_dir_ = r_dir;
					return true;
				}
				p_target = avoid_point_;
				r_dir = { p_target.x - pos.x, p_target.y - pos.y };
				dist = length2(r_dir.x, r_dir.y);
			} else {
				obstacle_ = kNoHandle;
			}
		}
	}
	if (is_sprinting() && kNormaliseEpsilon < std::fabs(p_target.y) + std::fabs(p_target.x)) {
		set_is_sprinting(r_bot, true, { p_target.x, 0.0f, p_target.y }, kNoHandle);
	}
	bool straight = true;
	if (obstacle_ != kNoHandle) {
		if (dist < kMoveObstacleClear) {
			obstacle_ = kNoHandle;
		}
		if (obstacle_ != kNoHandle && !passing && kMoveObstacleSteer < dist) {
			straight = false;
			Vec2 to_avoid{ avoid_point_.x - pos.x, avoid_point_.y - pos.y };
			normalize(to_avoid);
			Vec2 to_obs{ obstacle_position_.x - pos.x, obstacle_position_.y - pos.y };
			normalize(to_obs);
			if (to_avoid.y * to_obs.y + to_avoid.x * to_obs.x <= 0.05f) {
				r_dir.x *= 1.0f / dist;
				r_dir.y *= 1.0f / dist;
			} else {
				Vec2 out{ (pos.x + to_avoid.x) - obstacle_position_.x, (pos.y + to_avoid.y) - obstacle_position_.y };
				normalize(out);
				r_dir = { (out.x * avoid_distance_ + obstacle_position_.x) - pos.x,
					(avoid_distance_ * out.y + obstacle_position_.y) - pos.y };
				normalize(r_dir);
			}
		}
	}
	if (straight) {
		if (0.001f < dist) {
			r_dir.x *= 1.0f / dist;
			r_dir.y *= 1.0f / dist;
		} else {
			r_dir = { 1.0f, 0.0f };
		}
	}
	cached_dir_ = r_dir;
	cached_result_ = false;
	return false;
}

BAPAMoveToDirect::BAPAMoveToDirect(PlanBot &r_bot, const Vec3 &p_coordinate, float p_max_speed,
		float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls,
		int p_pattern_id) : BAPAMoveTo(r_bot) {
	pattern_id_ = p_pattern_id;
	coordinate_ = p_coordinate;
	max_speed_ = p_max_speed;
	max_arrive_speed_ = p_max_arrive_speed;
	take_end_condition(std::move(p_end_condition));
	path_valid_ = true;
	goal_ = xz(p_coordinate);
	controls_ = p_controls;
}

int BAPAMoveToDirect::update(Vec2 &r_point, bool &r_reached, bool &r_done, float) {
	r_point = goal_;
	r_reached = false;
	r_done = false;
	return 1;
}

BAPAMoveToFinding::BAPAMoveToFinding(PlanBot &r_bot, const Vec3 &p_coordinate, float p_max_speed,
		float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id,
		float p_max_distance, float p_min_distance) :
		BAPAMoveTo(r_bot), bot_(r_bot), max_distance_(p_max_distance), min_distance_(p_min_distance),
		max_distance_sqr_(p_max_distance * p_max_distance), min_distance_sqr_(p_min_distance * p_min_distance) {
	pattern_id_ = p_pattern_id;
	coordinate_ = p_coordinate;
	max_speed_ = p_max_speed;
	max_arrive_speed_ = p_max_arrive_speed;
	take_end_condition(std::move(p_end_condition));
	path_valid_ = true;
	controls_ = p_controls;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAMoveToFinding.cpp @c47317b (update gives the next path point,
// a ring point in 0.5 rad steps inside min + 1 of the goal, and stops at an artillery zone ahead).
int BAPAMoveToFinding::update(Vec2 &r_point, bool &r_reached, bool &r_done, float) {
	const Information *const self = plan_information(bot_, bot_.current_equipment());
	PlanNavigation *const navigation = bot_.navigation();
	if (self == nullptr || navigation == nullptr) {
		return 0;
	}
	const IPIPhysical *const physical = self->physical();
	if (bot_.should_wait_for_repairs() || (physical != nullptr && physical->is_in_air() && !physical->is_in_water())) {
		r_reached = false;
		r_done = true;
		return 1;
	}
	bool restart = !path_started_;
	if (!restart) {
		const Vec3 goal = navigation->goal();
		const bool same = std::fabs(coordinate_.x - goal.x) <= kNormaliseEpsilon &&
				std::fabs(coordinate_.y - goal.y) <= kNormaliseEpsilon &&
				std::fabs(coordinate_.z - goal.z) <= kNormaliseEpsilon;
		restart = !same || !navigation->search_active();
	}
	if (restart) {
		path_started_ = true;
		path_valid_ = navigation->init_pathfinding(coordinate_, 0.0f, max_distance_);
	}
	bool result = false;
	if (path_valid_ && navigation->update_path(current_point_, path_done_, r_done)) {
		result = true;
		r_point = current_point_;
		r_reached = path_done_;
	}
	const float distance = simple_target_distance(bot_);
	bool finish = false;
	if (!(min_distance_ + 1.0f > distance) || !(min_distance_ > 1.0f)) {
		if (r_done) {
			finish = true;
		} else if (is_finished(bot_)) {
			path_valid_ = true;
			r_reached = true;
			path_done_ = true;
			r_point = current_point_;
			result = true;
		}
	} else {
		if (kNormaliseEpsilon < std::fabs(alternative_.y) + std::fabs(alternative_.x)) {
			const PlanWorld *const world = bot_.world();
			const int vehicle = self->mobile() != nullptr ? self->mobile()->vehicle_number() : 0;
			const int equipment = self->unit() != nullptr ? self->unit()->equipment_type() : 0;
			float angle = 0.0f;
			bool valid = false;
			do {
				const float r = min_distance_ + 1.0f;
				const Vec3 p{ std::sin(angle) * r + coordinate_.x, r * 0.0f + coordinate_.y,
					r * std::cos(angle) + coordinate_.z };
				valid = world != nullptr && world->is_valid_position(vehicle, equipment, p);
				if (valid) {
					alternative_ = xz(p);
				}
				angle += 0.5f;
				if (6.2831855f <= angle) {
					if (!valid) {
						return 0;
					}
					break;
				}
			} while (!valid);
		}
		r_point = alternative_;
	}
	if (!finish && !r_done) {
		const Vec3 target{ r_point.x, self->position().y, r_point.y };
		if (!self->is_of_type(InformationType::Air) && bot_.in_artillery_danger_zone(target) &&
				!bot_.in_artillery_danger_zone(self->position())) {
			r_done = true;
		} else if (self->is_of_type(InformationType::Soldier) && bot_.in_artillery_danger_zone(self->position()) &&
				bot_.avoiding_artillery()) {
			set_is_sprinting(bot_, true, target, kNoHandle);
		}
	}
	if (!result) {
		path_started_ = false;
	}
	return result ? 1 : 0;
}

bool BAPAMoveToFinding::is_finished(PlanBot &r_bot) {
	if ((end_condition_ == nullptr || !end_condition_->evaluate(r_bot)) && !within_distance()) {
		return false;
	}
	if (PlanNavigation *const navigation = r_bot.navigation()) {
		navigation->clear_progress();
	}
	return true;
}

bool BAPAMoveToFinding::second_point(Vec2 &r_point) {
	PlanNavigation *const navigation = bot_.navigation();
	return navigation != nullptr && navigation->second_point(r_point);
}

bool BAPAMoveToFinding::largest_angle_diff(float &r_angle) {
	PlanNavigation *const navigation = bot_.navigation();
	return navigation != nullptr && navigation->largest_angle_diff(r_angle);
}

float BAPAMoveToFinding::target_distance() {
	PlanNavigation *const navigation = bot_.navigation();
	return navigation != nullptr ? navigation->target_distance() : 0.0f;
}

bool BAPAMoveToFinding::within_distance() {
	const float d = simple_target_distance_sqr(bot_);
	return d <= max_distance_sqr_ && min_distance_sqr_ <= d;
}

bool BAPAMoveToFinding::is_stuck() {
	PlanNavigation *const navigation = bot_.navigation();
	return navigation != nullptr && navigation->is_stuck();
}

BAPAMoveToObject::BAPAMoveToObject(PlanBot &r_bot, uint32_t p_object, float p_distance, float p_max_speed,
		float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls,
		int p_pattern_id) :
		BAPAMoveTo(r_bot), object_(p_object), distance_(p_distance), distance_sqr_(p_distance * p_distance) {
	max_speed_ = p_max_speed;
	max_arrive_speed_ = p_max_arrive_speed;
	controls_ = p_controls;
	pattern_id_ = p_pattern_id;
	take_end_condition(std::move(p_end_condition));
}

bool BAPAMoveToObject::is_finished(PlanBot &r_bot) {
	if ((end_condition_ == nullptr || !end_condition_->evaluate(r_bot)) &&
			distance_sqr_ <= simple_target_distance_sqr(r_bot)) {
		return false;
	}
	if (PlanNavigation *const navigation = r_bot.navigation()) {
		navigation->clear_progress();
	}
	return true;
}

float BAPAMoveToObject::simple_target_distance(PlanBot &r_bot) {
	return std::sqrt(BAPAMoveToObject::simple_target_distance_sqr(r_bot));
}

// STAND-IN: a missing equipment or object reads as zero distance, where the pin reads both unguarded. Settle: none
// needed while every move's bot has an equipment.
float BAPAMoveToObject::simple_target_distance_sqr(PlanBot &r_bot) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	const Information *const object = plan_information(r_bot, object_);
	return self != nullptr && object != nullptr ? distance_sqr(self->position(), object->position()) : 0.0f;
}

BAPAMoveToObjectDirect::BAPAMoveToObjectDirect(PlanBot &r_bot, uint32_t p_object, float p_distance, float p_max_speed,
		float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls,
		int p_pattern_id) :
		BAPAMoveToObject(r_bot, p_object, p_distance, p_max_speed, p_max_arrive_speed, std::move(p_end_condition),
				p_controls, p_pattern_id),
		bot_(r_bot) {
	const Information *const info = plan_information(r_bot, p_object);
	mobile_ = info != nullptr && info->mobile() != nullptr;
}

Vec2 &BAPAMoveToObjectDirect::current_point() {
	if (plan_information(bot_, object_) != nullptr) {
		current_point_ = xz(object_point(bot_, object_, mobile_, {}));
	}
	return current_point_;
}

BAPAMoveToObjectFinding::BAPAMoveToObjectFinding(PlanBot &r_bot, uint32_t p_object, float p_distance, float p_max_speed,
		float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id,
		std::unique_ptr<BAPCondition> p_replan_condition, float p_min_distance, int p_index) :
		BAPAMoveToObject(r_bot, p_object, p_distance, p_max_speed, p_max_arrive_speed, std::move(p_end_condition),
				p_controls, p_pattern_id),
		bot_(r_bot), replan_condition_(std::move(p_replan_condition)),
		min_distance_(std::min(p_min_distance, p_distance)), min_distance_sqr_(min_distance_ * min_distance_),
		index_(p_index) {
	path_valid_ = true;
}

// INFERRED: initObjectFinding aims the path at the object's position, or at the flank point when the move flanks.
// Settle: BAPAMoveToObjectFinding::initObjectFinding @c47317b's object-side offsets, which this port leaves out.
void BAPAMoveToObjectFinding::init_object_finding(float p_distance, const Vec3 &, const Vec3 &p_object_position,
		uint32_t, uint32_t, const Vec3 &p_flank, bool p_flanking) {
	last_init_time_ = bot_.game_time();
	moving_away_ = p_flanking;
	coordinate_ = p_flanking ? p_flank : p_object_position;
	PlanNavigation *const navigation = bot_.navigation();
	path_valid_ = navigation != nullptr && navigation->init_pathfinding(coordinate_, 0.0f, p_distance);
	path_started_ = true;
}

// STAND-IN: the move replans on its replan condition or once the object leaves the path goal by its distance, where
// the pin's update also flanks, repairs and keeps a vehicle's seat. Settle: BAPAMoveToObjectFinding::update @c47317b.
int BAPAMoveToObjectFinding::update(Vec2 &r_point, bool &r_reached, bool &r_done, float) {
	const Information *const self = plan_information(bot_, bot_.current_equipment());
	const Information *const object = plan_information(bot_, object_);
	PlanNavigation *const navigation = bot_.navigation();
	if (self == nullptr || object == nullptr || navigation == nullptr) {
		return 0;
	}
	const Vec3 at = object_point(bot_, object_, true, object->position());
	const bool replan = !path_started_ || !navigation->search_active() ||
			(replan_condition_ != nullptr && replan_condition_->evaluate(bot_)) ||
			distance_sqr(navigation->goal(), at) > distance_sqr_;
	if (replan) {
		init_object_finding(distance_, self->position(), at, object_, object->primary_object(bot_.side()), {}, false);
	}
	if (!path_valid_ || !navigation->update_path(current_point_, path_done_, r_done)) {
		path_started_ = false;
		return 0;
	}
	r_point = current_point_;
	r_reached = path_done_;
	return 1;
}

bool BAPAMoveToObjectFinding::is_finished(PlanBot &r_bot) {
	if ((end_condition_ == nullptr || !end_condition_->evaluate(r_bot)) && !within_distance()) {
		return false;
	}
	if (PlanNavigation *const navigation = r_bot.navigation()) {
		navigation->clear_progress();
	}
	return true;
}

bool BAPAMoveToObjectFinding::largest_angle_diff(float &r_angle) {
	PlanNavigation *const navigation = bot_.navigation();
	return navigation != nullptr && navigation->largest_angle_diff(r_angle);
}

float BAPAMoveToObjectFinding::target_distance() {
	PlanNavigation *const navigation = bot_.navigation();
	return navigation != nullptr ? navigation->target_distance() : 0.0f;
}

float BAPAMoveToObjectFinding::simple_target_distance(PlanBot &r_bot) {
	return std::sqrt(simple_target_distance_sqr(r_bot));
}

float BAPAMoveToObjectFinding::simple_target_distance_sqr(PlanBot &r_bot) {
	return BAPAMoveToObject::simple_target_distance_sqr(r_bot);
}

bool BAPAMoveToObjectFinding::within_distance() {
	const float d = simple_target_distance_sqr(bot_);
	return d <= distance_sqr_ && min_distance_sqr_ <= d;
}

bool BAPAMoveToObjectFinding::is_at_coordinate() {
	const Information *const self = plan_information(bot_, bot_.current_equipment());
	return self != nullptr && distance_sqr(self->position(), coordinate_) <= distance_sqr_;
}

BAPAMoveToDirection::BAPAMoveToDirection(PlanBot &r_bot, const Vec3 &p_point, const Vec3 &p_direction,
		float p_max_speed, float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_condition,
		std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id) :
		BAPAction(p_pattern_id, p_controls), BAPAComponentSoldierPose(SoldierPose::Standing, SoldierPose::Lying, 1.0f,
													 SoldierPose::Crouching, 0.0f, kNoHandle, 5.0f, random_of(r_bot)),
		point_(p_point), max_speed_(p_max_speed), max_arrive_speed_(p_max_arrive_speed), direction_(p_direction),
		end_condition_(std::move(p_end_condition)), condition_(std::move(p_condition)) {
	normalize(direction_);
}

bool BAPAMoveToDirection::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	return fail_direct(r_ok, r_finished);
}

int BAPAMoveToDirection::update(Vec2 &r_point, bool &) {
	r_point = xz(point_);
	return 1;
}

bool BAPAMoveToDirection::is_finished(PlanBot &r_bot) {
	return end_condition_ != nullptr && end_condition_->evaluate(r_bot);
}

BAPAMoveToDirectionDirect::BAPAMoveToDirectionDirect(PlanBot &r_bot, const Vec3 &p_point, const Vec3 &p_direction,
		float p_max_speed, float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_condition,
		std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id) :
		BAPAMoveToDirection(r_bot, p_point, p_direction, p_max_speed, p_max_arrive_speed, std::move(p_condition),
				std::move(p_end_condition), p_controls, p_pattern_id),
		first_point_(xz(p_point)) {}

Vec2 *BAPAMoveToDirectionDirect::second_point(bool &r_flag) {
	r_flag = flag_;
	return &first_point_;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAMoveToDirectionFinding.cpp @c47317b (the shipped
// constructor discards its path queries; neither stored point is ever written).
BAPAMoveToDirectionFinding::BAPAMoveToDirectionFinding(PlanBot &r_bot, const Vec3 &p_point, const Vec3 &p_direction,
		float p_max_speed, float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_condition,
		std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id) :
		BAPAMoveToDirection(r_bot, p_point, p_direction, p_max_speed, p_max_arrive_speed, std::move(p_condition),
				std::move(p_end_condition), p_controls, p_pattern_id) {}

Vec2 *BAPAMoveToDirectionFinding::second_point(bool &r_flag) {
	r_flag = flag_;
	return &second_point_;
}

BAPAMoveTo3d::BAPAMoveTo3d(PlanBot &r_bot, const Vec3 &p_point, float p_max_speed, float p_max_arrive_speed,
		std::unique_ptr<BAPCondition> p_break_condition, uint64_t p_controls, float p_distance, int p_pattern_id) :
		BAPAction(p_pattern_id, p_controls), max_speed_(p_max_speed), max_arrive_speed_(p_max_arrive_speed),
		break_condition_(std::move(p_break_condition)), point_(p_point), distance_(p_distance) {
	if (const Information *const self = plan_information(r_bot, r_bot.current_equipment())) {
		const IPIMobile *const mobile = self->mobile();
		altitude_ = mobile != nullptr ? self->altitude(mobile->speed()) : self->altitude();
		forward_ = self->transformation().forward;
		right_ = self->transformation().right;
		up_ = self->transformation().up;
	}
}

bool BAPAMoveTo3d::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	return fail_direct(r_ok, r_finished);
}

bool BAPAMoveTo3d::is_finished(PlanBot &r_bot) {
	return break_condition_ != nullptr && break_condition_->evaluate(r_bot);
}

BAPAMoveTo3dDirection::BAPAMoveTo3dDirection(const Vec3 &p_target, float p_max_speed, float p_max_arrive_speed,
		const Vec3 &p_direction, std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, float p_altitude,
		int p_pattern_id) :
		BAPAction(p_pattern_id, p_controls), max_speed_(p_max_speed), max_arrive_speed_(p_max_arrive_speed),
		altitude_(p_altitude), target_(p_target), direction_(p_direction), end_condition_(std::move(p_condition)) {}

BAPAMoveTo3dDirection::BAPAMoveTo3dDirection(float p_distance, float p_max_speed, float p_max_arrive_speed,
		std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, float p_altitude, int p_pattern_id) :
		BAPAction(p_pattern_id, p_controls), max_speed_(p_max_speed), max_arrive_speed_(p_max_arrive_speed),
		altitude_(p_altitude), end_condition_(std::move(p_condition)), distance_(p_distance), initialize_(true) {}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAMoveTo3dDirection.cpp @c47317b (a distance-built move
// takes its target ahead of the bot at the altitude on its first run, then fails as every move run directly does).
bool BAPAMoveTo3dDirection::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	if (initialize_) {
		initialize_ = false;
		if (const Information *const self = plan_information(r_bot, r_bot.current_equipment())) {
			const Transform &t = self->transformation();
			target_ = core::vec::add(core::vec::scale(t.forward, distance_), t.trans);
			target_.y = altitude_;
			Vec3 direction{ t.forward.x, 0.0f, t.forward.z };
			normalize(direction);
			direction_ = direction;
		}
	}
	return fail_direct(r_ok, r_finished);
}

bool BAPAMoveTo3dDirection::is_finished(PlanBot &r_bot) {
	return end_condition_ != nullptr && end_condition_->evaluate(r_bot);
}

BAPAMoveTo3dObject::BAPAMoveTo3dObject(PlanBot &r_bot, uint32_t p_object, float p_lead, float p_max_speed,
		float p_max_arrive_speed, float p_distance, std::unique_ptr<BAPCondition> p_break_condition,
		uint64_t p_controls, int p_pattern_id) :
		BAPAction(p_pattern_id, p_controls), bot_(r_bot), object_(p_object), lead_(p_lead), max_speed_(p_max_speed),
		max_arrive_speed_(p_max_arrive_speed), distance_(p_distance), break_condition_(std::move(p_break_condition)) {
	const Information *const info = plan_information(r_bot, p_object);
	object_mobile_ = info != nullptr && info->mobile() != nullptr;
}

bool BAPAMoveTo3dObject::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	return fail_direct(r_ok, r_finished);
}

bool BAPAMoveTo3dObject::is_finished(PlanBot &r_bot) {
	return break_condition_ != nullptr && break_condition_->evaluate(r_bot);
}

Vec3 *BAPAMoveTo3dObject::first_point() {
	point_ = object_point(bot_, object_, object_mobile_, point_);
	return &point_;
}

BAPAMoveAwayFrom3dObject::BAPAMoveAwayFrom3dObject(PlanBot &r_bot, uint32_t p_object, float p_distance,
		std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, int p_pattern_id) :
		BAPAction(p_pattern_id, p_controls), bot_(r_bot), condition_(std::move(p_condition)), object_(p_object),
		distance_(p_distance) {
	const Information *const info = plan_information(r_bot, p_object);
	mobile_ = info != nullptr && info->mobile() != nullptr;
}

bool BAPAMoveAwayFrom3dObject::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	return fail_direct(r_ok, r_finished);
}

bool BAPAMoveAwayFrom3dObject::is_finished(PlanBot &r_bot) {
	return condition_ != nullptr && condition_->evaluate(r_bot);
}

Vec3 *BAPAMoveAwayFrom3dObject::first_point() {
	point_ = object_point(bot_, object_, mobile_, point_);
	return &point_;
}

}
