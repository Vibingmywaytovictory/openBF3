// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensingAgent.cpp @c47317b
#include "bf3/ai/bot/sensing_agent.h"

#include "bf3/ai/knowledge/fire_object.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/main/ai_random.h"

#include <algorithm>
#include <cmath>

namespace bf3::ai {

namespace {

constexpr float kDiagonal = 0.70710677f;
constexpr double kOverrideWait = 2.0;
constexpr float kForwardAngle = 0.34906584f;
constexpr float kBehindAngle = 1.5707964f;
constexpr float kFocusDot = 0.9848f;

bool normalise_xz(float &r_x, float &r_y, bool p_zero_is_false) {
	const float length_sq = r_y * r_y + r_x * r_x;
	if (std::fabs(length_sq - 1.0f) >= 1.1920929e-07f) {
		if (std::fabs(length_sq) < 1.4210855e-14f) {
			if (p_zero_is_false) {
				return false;
			}
			r_x = 0.0f;
			r_y = 0.0f;
			return true;
		}
		const float inverse = 1.0f / std::sqrt(length_sq);
		r_x = r_x * inverse;
		r_y = inverse * r_y;
	}
	return true;
}

void normalise3(Vec3 &r_v) {
	const float length_sq = r_v.x * r_v.x + r_v.y * r_v.y + r_v.z * r_v.z;
	if (std::fabs(length_sq - 1.0f) >= 1.1920929e-07f) {
		if (std::fabs(length_sq) >= 1.1920929e-07f) {
			const float inverse = 1.0f / std::sqrt(length_sq);
			r_v.x = r_v.x * inverse;
			r_v.y = r_v.y * inverse;
			r_v.z = inverse * r_v.z;
		} else {
			r_v = {};
		}
	}
}

float angle_to_quadrant(int p_quadrant, const Vec2 &p_direction) {
	Vec2 q;
	SensingAgent::quad_position(p_quadrant, q);
	return std::acos(std::clamp(p_direction.x * q.x + p_direction.y * q.y, -1.0f, 1.0f));
}

}

SensingAgent::SensingAgent(
		SensesOwner &r_owner, SensingBot &r_bot, BotSenses &r_senses, const SenseServices &p_services) :
		owner_(r_owner), bot_(r_bot), senses_(r_senses), services_(p_services), quadrant_weights_(8, 0.0f) {
	reset();
}

double SensingAgent::now() const {
	return services_.timer != nullptr ? services_.timer->update_time() : 0.0;
}

const Information *SensingAgent::equipment() const {
	return services_.information != nullptr ? services_.information->information(owner_.sense_equipment()) : nullptr;
}

float SensingAgent::random_between(float p_lo, float p_hi) {
	return (p_hi - p_lo) * services_.random->next_float() + p_lo;
}

int SensingAgent::random_quadrant() {
	const double r = double(services_.random->next());
	return int(float(std::floor(r * double(2.3283064e-10f) * 7.0 + 0.5)));
}

void SensingAgent::delete_plan() {
	plan_.reset();
	plan_invalid_ = true;
}

void SensingAgent::clear_plan_target_information() {
	plan_target_ = 0;
	plan_weight_ = 0.0f;
}

void SensingAgent::reset() {
	sensed_new_ = false;
	enemy_fire_booked_ = false;
	last_update_ = 0.0;
	override_ = false;
	override_disallowed_ = false;
	plan_invalid_ = true;
	focus_ahead_of_move_ = false;
	bot_.sensing_patterns().reset_ids();
	delete_plan();
	focus_quadrant_ = -1;
	focus_weight_ = 0.0f;
	focus_seen_ = false;
	quadrant_plan_ = true;
	move_direction_ = {};
	std::fill(quadrant_weights_.begin(), quadrant_weights_.end(), 0.0f);
	clear_plan_target_information();
	last_update_ = now();
	override_time_ = 0.0;
	current_period_ = 0.5f + services_.random->next_float() * (1.0f - 0.5f);
	senses_.reset();
}

void SensingAgent::set_override(bool p_value) {
	if (!override_disallowed_) {
		override_ = p_value;
		override_time_ = now();
	}
}

void SensingAgent::set_quad_seen() {
	Transform camera;
	if (!owner_.sense_camera(camera)) {
		return;
	}
	const Vec3 ahead{ camera.forward.x + camera.trans.x, camera.forward.y + camera.trans.y,
		camera.forward.z + camera.trans.z };
	int quadrants[2];
	if (!compute_quadrants_from_position(ahead, quadrants)) {
		return;
	}
	for (const int q : quadrants) {
		if (quad_in_focus(q)) {
			quadrant_weights_[size_t(q)] = 0.0f;
			if (plan_ != nullptr && quadrant_plan_ && q == focus_quadrant_) {
				focus_seen_ = true;
			}
		}
	}
}

bool SensingAgent::compute_quadrants_from_position(const Vec3 &p_position, int *r_quadrants) const {
	Transform camera;
	if (!owner_.sense_camera(camera)) {
		return false;
	}
	float x = p_position.x - camera.trans.x;
	float y = p_position.z - camera.trans.z;
	if (!normalise_xz(x, y, true)) {
		return false;
	}
	const float b = y * -kDiagonal + x * kDiagonal;
	if (0.0f <= x * kDiagonal + y * kDiagonal) {
		r_quadrants[0] = 0.0f <= b ? 1 : 0;
	} else {
		r_quadrants[0] = (b < 0.0f ? 1 : 0) + 2;
	}
	const float d = y * 0.0f + x * 1.0f;
	if (0.0f <= x * 0.0f + y * 1.0f) {
		r_quadrants[1] = (d < 0.0f ? 1 : 0) * 3 + 4;
	} else {
		r_quadrants[1] = (d < 0.0f ? 1 : 0) + 5;
	}
	return true;
}

bool SensingAgent::quad_in_focus(int p_quadrant) const {
	Transform camera;
	if (p_quadrant < 0 || !owner_.sense_camera(camera)) {
		return false;
	}
	float x = camera.forward.x;
	float y = camera.forward.z;
	normalise_xz(x, y, false);
	Vec2 direction;
	quad_position(p_quadrant, direction);
	return kFocusDot < x * direction.x + y * direction.y;
}

bool SensingAgent::quad_position(int p_quadrant, Vec2 &r_position) {
	switch (p_quadrant) {
		case 0:
			r_position = { 0.0f, 1.0f };
			return true;
		case 1:
			r_position = { 1.0f, 0.0f };
			return true;
		case 2:
			r_position = { 0.0f, -1.0f };
			return true;
		case 3:
			r_position = { -1.0f, 0.0f };
			return true;
		case 4:
			r_position = { kDiagonal, kDiagonal };
			return true;
		case 5:
			r_position = { kDiagonal, -kDiagonal };
			return true;
		case 6:
			r_position = { -kDiagonal, -kDiagonal };
			return true;
		case 7:
			r_position = { -kDiagonal, kDiagonal };
			return true;
		default:
			return false;
	}
}

void SensingAgent::disallow_override(bool p_disallow) {
	override_ = false;
	override_disallowed_ = p_disallow;
}

// WHY: the pin runs the plan unguarded; an agent without one counts as having failed it.
void SensingAgent::execute_plan() {
	bool ok = false;
	bool finished = false;
	if (plan_ != nullptr) {
		PlanBot &bot = bot_.sensing_plan_bot();
		bot.plan_interpreter().execute(*plan_, bot, ok, finished);
	}
	plan_invalid_ = finished || !ok;
	if (plan_invalid_) {
		clear_plan_target_information();
	}
}

// WHY: the senses' equipment stands for the player's current vehicle, whose forward BF2 turns by the controls' DOF
// rotation offset.
Vec3 SensingAgent::camera_forward(const Information &p_equipment) const {
	const AiObject *const object = p_equipment.ai_object();
	const AiObjectControlInfo *const controls = object != nullptr ? object->control_info() : nullptr;
	const float offset = controls != nullptr ? controls->camera_relative_dof_rotation_offset() : 0.0f;
	Vec3 forward = p_equipment.transformation().forward;
	if (0.0f < offset) {
		// INFERRED: setRotateYDeg is a row-major rotation about Y (m[0] cos, m[2] -sin, m[8] sin, m[10] cos).
		// Settle: OpenBF2 Code/BF2/Math/Mat4.cpp setRotateYDeg.
		const float c = std::cos(offset);
		const float s = std::sin(offset);
		const Vec3 f = forward;
		forward.x = f.z * s + f.x * c;
		forward.z = f.x * -s + f.z * c;
	}
	return forward;
}

void SensingAgent::update() {
	const Information *const current = equipment();
	if (current == nullptr || bot_.man_down()) {
		return;
	}
	SensingAgentPattern *const pattern =
			bot_.sensing_patterns().pattern(current->unit() != nullptr ? current->unit()->equipment_type() : 0);
	if (pattern == nullptr) {
		delete_plan();
		return;
	}
	if (override_) {
		delete_plan();
	}
	const double time = now();
	if (override_) {
		if (time - override_time_ > kOverrideWait) {
			override_ = false;
		}
		return;
	}
	if (time < last_update_) {
		last_update_ = time;
	}
	const double elapsed = time - last_update_;
	bool turned_away = false;
	if (current->is_of_type(InformationType::Soldier) && focus_ahead_of_move_ &&
			!is_forward(focus_quadrant_, move_direction_)) {
		turned_away = true;
	}
	if (!(elapsed >= double(current_period_) || sensed_new_ || plan_invalid_) && !turned_away) {
		return;
	}
	if (turned_away) {
		focus_ahead_of_move_ = false;
	}
	const int pose = int(current->soldier_pose());
	const bool look_along_move =
			(pose == int(SoldierPose::Lying) && !sensed_new_) || pose == int(SoldierPose::Swimming);
	if (!bot_.is_fire_allowed() || look_along_move) {
		const Vec3 direction{ move_direction_.x, current->transformation().forward.y, move_direction_.y };
		create_dir_plan(direction, *pattern);
		return;
	}
	Vec2 direction;
	if (!sensed_new_) {
		update_quad_time_urgencies(direction, turned_away);
	}
	QuadrantInformation quadrant;
	calc_target_quad_from_objects(quadrant);
	calculate_current_period(quadrant, *current, direction);
	if (sensed_new_) {
		delete_plan();
	} else {
		enemy_fire_booked_ = false;
	}
	sensed_new_ = false;
	last_update_ = time;
	check_for_plan_invalidation(quadrant, turned_away);
	if (plan_invalid_) {
		create_plan(*pattern, quadrant);
	}
	clear_information();
}

void SensingAgent::update_quad_time_urgencies(Vec2 &r_direction, bool p_turned_away) {
	const Information *const current = equipment();
	if (current == nullptr) {
		return;
	}
	if (!current->is_of_type(InformationType::Soldier)) {
		const Information *const primary = services_.information->information(current->primary_object(owner_.side()));
		if (primary == nullptr) {
			return;
		}
		r_direction.x = -primary->transformation().forward.x;
		r_direction.y = -primary->transformation().forward.z;
	} else {
		const Vec2 move = move_direction_;
		if (move.x * move.x + move.y * move.y < 0.01f) {
			return;
		}
		r_direction.x = -move.x;
		r_direction.y = -move.y;
	}
	const bool clear_behind =
			!current->is_of_type(InformationType::Soldier) && current->has_mobile() && current->is_primary();
	for (int q = 0; q < 8; ++q) {
		float &weight = quadrant_weights_[size_t(q)];
		if (clear_behind && is_behind(q, r_direction)) {
			weight = 0.0f;
			continue;
		}
		const Vec2 ahead{ -r_direction.x, -r_direction.y };
		if (!is_forward(q, ahead)) {
			weight = weight + 0.0125f;
		} else if (p_turned_away) {
			weight = weight + 0.25f;
		} else {
			weight = weight + 0.05f;
		}
	}
}

void SensingAgent::calc_target_quad_from_objects(QuadrantInformation &r_info) {
	evaluate_sensed_objects();
	evaluate_fire_objects();
	QuadrantWeights weights(8, { 0.0f, { Vec3{}, 0u } });
	get_quadrant_weights(weights);
	compute_target_quadrant(weights, r_info);
}

void SensingAgent::evaluate_sensed_objects() {
	sensed_focus_.clear();
	for (const auto &[handle, object] : senses_.sensed_objects()) {
		const Information *const info = services_.information->information(object->handle);
		if (info == nullptr) {
			continue;
		}
		const IPIPhysical *const physical = info->physical();
		if (physical != nullptr && !(0.0f < physical->health())) {
			continue;
		}
		float weight = 0.0f;
		const uint32_t flags = object->flags;
		if ((flags & kSenseSeen) == 0) {
			if ((flags & kSenseHeard) != 0) {
				weight = 0.3f;
			}
			if ((flags & kSenseFireRated) != 0) {
				weight = weight + 0.25f;
			}
		} else if ((flags & kSenseIndirect) != 0) {
			if ((flags & kSenseFireRated) != 0 || (flags & kSenseHeard) != 0) {
				weight = weight + 0.25f;
			}
		} else {
			weight = 0.5f;
		}
		sensed_focus_.push_back({ weight * info->security(), info->position() });
	}
}

void SensingAgent::evaluate_fire_objects() {
	fire_focus_.clear();
	const double time = now();
	const double tick_seconds = services_.timer != nullptr ? services_.timer->tick_seconds() : 0.0;
	for (const BotSenses::FireEntry &entry : senses_.incoming_fire()) {
		const Information *const info = services_.information->information(entry.second);
		if (info == nullptr) {
			continue;
		}
		const FireObject &shot = *entry.first;
		FocusInformation focus;
		float weight = 0.5f;
		if (info->side() == owner_.side()) {
			focus.position = shot.target();
		} else {
			if (!enemy_fire_booked_) {
				sensed_new_ = true;
				enemy_fire_booked_ = true;
			}
			if (time - double(shot.time()) * tick_seconds < 5.0) {
				weight = 0.7f;
			}
			focus.position = info->position();
		}
		focus.weight = info->security() * weight;
		fire_focus_.push_back(focus);
	}
}

void SensingAgent::get_quadrant_weights(QuadrantWeights &r_weights) const {
	for (const std::vector<FocusInformation> *list : { &sensed_focus_, &fire_focus_ }) {
		for (const FocusInformation &focus : *list) {
			int quadrants[2];
			if (!compute_quadrants_from_position(focus.position, quadrants)) {
				continue;
			}
			for (const int q : quadrants) {
				auto &w = r_weights[size_t(q)];
				w.first = focus.weight + w.first;
				w.second.first.x = focus.position.x + w.second.first.x;
				w.second.first.y = focus.position.y + w.second.first.y;
				w.second.first.z = focus.position.z + w.second.first.z;
				w.second.second = w.second.second + 1;
			}
		}
	}
	for (size_t q = 0; q < 8; ++q) {
		auto &w = r_weights[q];
		w.first = quadrant_weights_[q] + w.first;
		if (w.second.second != 0) {
			const float inverse = 1.0f / float(w.second.second);
			w.second.first.x = w.second.first.x * inverse;
			w.second.first.y = w.second.first.y * inverse;
			w.second.first.z = inverse * w.second.first.z;
		}
	}
}

void SensingAgent::compute_target_quadrant(const QuadrantWeights &p_weights, QuadrantInformation &r_info) {
	r_info.quadrant = -1;
	r_info.weight = 0.0f;
	float best = 0.0f;
	for (size_t q = 0; q < p_weights.size(); ++q) {
		if (best < p_weights[q].first && target_feasible(int(q))) {
			best = p_weights[q].first;
			r_info.weight = best;
			r_info.quadrant = int(q);
			r_info.position = p_weights[q].second.first;
		}
	}
	if (r_info.quadrant < 0) {
		unsigned int tries = 0;
		r_info.quadrant = random_quadrant();
		while (!target_feasible(r_info.quadrant) && tries <= 5) {
			++tries;
			r_info.quadrant = random_quadrant();
		}
		r_info.weight = 0.1f;
		r_info.position = {};
	}
}

void SensingAgent::check_for_plan_invalidation(const QuadrantInformation &p_info, bool p_force) {
	const Information *const current = equipment();
	if (current == nullptr) {
		return;
	}
	const bool flying = current->is_of_type(InformationType::Helicopter) || current->is_of_type(InformationType::Air);
	// WHY: the pin reads the equipment's unit unguarded; a host equipment without one borrows no armament.
	if ((current->unit() != nullptr && current->unit()->must_borrow_armament()) || flying) {
		delete_plan();
		return;
	}
	bool invalid = !target_feasible(focus_quadrant_);
	if (quadrant_plan_) {
		if (p_info.quadrant != focus_quadrant_) {
			focus_seen_ = false;
			invalid = true;
		}
	} else if (senses_.sensed_objects().find(plan_target_) != senses_.sensed_objects().end()) {
		invalid = true;
	}
	if (current->soldier_pose() == SoldierPose::Lying && bot_.bound_input(PlayerInputMap::Throttle) < 0.0f) {
		invalid = true;
	}
	if (p_force) {
		invalid = true;
	}
	if (plan_ != nullptr && invalid) {
		delete_plan();
	}
}

bool SensingAgent::target_feasible(int p_quadrant) const {
	Vec2 direction;
	if (p_quadrant < 0) {
		const Information *const target = services_.information->information(plan_target_);
		if (target == nullptr) {
			return false;
		}
		direction = { target->position().x, target->position().z };
	} else {
		quad_position(p_quadrant, direction);
	}
	return within_cam_view(direction);
}

bool SensingAgent::is_forward(int p_quadrant, const Vec2 &p_direction) const {
	if (p_direction.y * p_direction.y + p_direction.x * p_direction.x < 0.01f || p_quadrant < 0) {
		return false;
	}
	return angle_to_quadrant(p_quadrant, p_direction) < kForwardAngle;
}

bool SensingAgent::is_behind(int p_quadrant, const Vec2 &p_direction) const {
	if (p_direction.y * p_direction.y + p_direction.x * p_direction.x < 0.01f || p_quadrant < 0) {
		return false;
	}
	return angle_to_quadrant(p_quadrant, p_direction) < kBehindAngle;
}

// WHY: the pin reads the equipment's control part unguarded; a host equipment without one turns its camera freely,
// as a soldier's zero rotation limits do.
bool SensingAgent::within_cam_view(const Vec2 &p_direction) const {
	const Information *const current = equipment();
	if (current == nullptr) {
		return false;
	}
	const Vec3 forward = camera_forward(*current);
	float x = forward.x;
	float y = forward.z;
	normalise_xz(x, y, false);
	const float angle = std::acos(std::clamp(y * p_direction.y + x * p_direction.x, -1.0f, 1.0f));
	const AiObject *const object = current->ai_object();
	const AiObjectControlInfo *const controls = object != nullptr ? object->control_info() : nullptr;
	if (controls == nullptr) {
		return true;
	}
	const Vec3 &max_rotation = controls->camera_relative_max_rotation();
	const Vec3 &min_rotation = controls->camera_relative_min_rotation();
	if (max_rotation.x == 0.0f && min_rotation.x == 0.0f) {
		return true;
	}
	if (y * p_direction.x - x * p_direction.y <= 0.0f) {
		return min_rotation.x <= -angle;
	}
	return angle <= max_rotation.x;
}

void SensingAgent::clear_information() {
	clear_plan_target_information();
	for (FocusInformation &focus : sensed_focus_) {
		focus.weight = 0.0f;
	}
	for (FocusInformation &focus : fire_focus_) {
		focus.weight = 0.0f;
	}
}

void SensingAgent::calculate_current_period(
		const QuadrantInformation &p_info, const Information &p_equipment, const Vec2 &p_direction) {
	if (p_equipment.unit() == nullptr) {
		return;
	}
	if (p_equipment.unit()->must_borrow_armament() || p_equipment.is_of_type(InformationType::Helicopter) ||
			p_equipment.is_of_type(InformationType::Air)) {
		current_period_ = random_between(1.0f, 1.5f);
		return;
	}
	Vec2 look = p_direction;
	if (!(0.01f <= look.y * look.y + look.x * look.x)) {
		current_period_ = random_between(1.5f, 2.0f);
		return;
	}
	const bool soldier = p_equipment.is_of_type(InformationType::Soldier);
	if (bot_.bound_input(PlayerInputMap::Throttle) < 0.01f && bot_.bound_input(PlayerInputMap::Yaw) < 0.01f) {
		current_period_ = soldier ? random_between(3.0f, 4.0f) : random_between(7.0f, 10.0f);
		return;
	}
	look.x = -look.x;
	look.y = -look.y;
	if (is_forward(p_info.quadrant, look)) {
		current_period_ = random_between(7.0f, 10.0f);
	} else if (soldier) {
		current_period_ = random_between(1.5f, 2.0f);
	} else {
		current_period_ = random_between(5.0f, 7.0f);
	}
}

void SensingAgent::create_plan(SensingAgentPattern &r_pattern, const QuadrantInformation &p_info) {
	const Information *const current = equipment();
	if (current == nullptr) {
		return;
	}
	const bool flying = current->is_of_type(InformationType::Helicopter) || current->is_of_type(InformationType::Air);
	if ((current->unit() != nullptr && current->unit()->must_borrow_armament()) || flying) {
		const Vec3 forward = camera_forward(*current);
		if (flying) {
			const Vec3 down{ forward.x, current->is_of_type(InformationType::Air) ? -0.4f : -0.7f, forward.z };
			create_dir_plan(down, r_pattern);
		} else {
			create_dir_plan(forward, r_pattern);
		}
		focus_ahead_of_move_ = false;
		return;
	}
	if (0.01f <= move_direction_.y * move_direction_.y + move_direction_.x * move_direction_.x ||
			plan_weight_ <= p_info.weight) {
		if (p_info.quadrant < 0) {
			return;
		}
		const Transform &transformation = current->transformation();
		Vec3 direction;
		if (p_info.position.y != 0.0f) {
			direction = { p_info.position.x - transformation.trans.x, p_info.position.y - transformation.trans.y,
				p_info.position.z - transformation.trans.z };
		} else {
			Vec2 q;
			quad_position(p_info.quadrant, q);
			direction = { q.x, transformation.forward.y, q.y };
		}
		normalise3(direction);
		focus_quadrant_ = p_info.quadrant;
		focus_weight_ = p_info.weight;
		adopt(r_pattern.create_plan(*this, bot_.sensing_plan_bot(), direction));
		quadrant_plan_ = true;
		focus_position_ = p_info.position;
		focus_ahead_of_move_ = is_forward(focus_quadrant_, move_direction_);
	} else {
		if (plan_target_ == owner_.sense_equipment()) {
			Vec3 direction = plan_direction_;
			normalise3(direction);
			adopt(r_pattern.create_plan(*this, bot_.sensing_plan_bot(), direction));
		} else {
			adopt(r_pattern.create_plan(*this, bot_.sensing_plan_bot(), plan_target_));
			focus_quadrant_ = -1;
			focus_weight_ = 0.0f;
		}
		quadrant_plan_ = false;
		focus_ahead_of_move_ = false;
	}
}

void SensingAgent::create_dir_plan(const Vec3 &p_direction, SensingAgentPattern &r_pattern) {
	adopt(r_pattern.create_plan(*this, bot_.sensing_plan_bot(), p_direction));
}

// WHY: the pin's settings script names the null pattern; a bot given none builds no null plan.
void SensingAgent::create_null_plan() {
	if (SensingAgentPattern *const pattern = bot_.sensing_patterns().null_pattern()) {
		adopt(pattern->create_plan(*this, bot_.sensing_plan_bot(), 0u));
	}
}

std::unique_ptr<BAPStatement> SensingAgent::release_plan() {
	plan_kept_ = true;
	return std::move(plan_);
}

void SensingAgent::adopt(std::unique_ptr<BAPStatement> p_plan) {
	if (p_plan != nullptr && !plan_kept_) {
		++plans_built_;
	}
	plan_kept_ = false;
	plan_ = std::move(p_plan);
}

void SensingAgent::insert_plan_direction_information(float p_weight, const Vec3 &p_direction, bool p_flag) {
	plan_direction_ = p_direction;
	plan_target_ = owner_.sense_equipment();
	plan_weight_ = p_weight;
	sensed_new_ = p_flag;
}

}
