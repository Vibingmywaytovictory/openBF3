// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPConObject*, BAPConPointInFront, BAPConPointDistance and
// BAPActionInline.h @c47317b (the object and point conditions)
#include "bf3/ai/actionplan/object_conditions.h"

#include "bf3/ai/actionplan/action_inline.h"

#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/plug_ins.h"

#include <cmath>

namespace bf3::ai {

namespace {

const Information *info(const PlanBot &p_bot, uint32_t p_handle) {
	const InformationManager *const information = p_bot.information();
	if (information == nullptr || (p_handle & kHandleIndexMask) == 0) {
		return nullptr;
	}
	return information->information(p_handle);
}

Vec3 estimate_or_position(const Information &p_object) {
	const IPIMobile *const mobile = p_object.mobile();
	if (mobile == nullptr) {
		return p_object.position();
	}
	Vec3 out{};
	mobile->position_estimate(out);
	return out;
}

bool in_front(const Information &p_self, const Vec3 &p_target, float p_distance, float p_min_dot, bool p_self_first) {
	const Vec3 &forward = p_self.transformation().forward;
	const Vec3 &position = p_self.position();
	const Vec3 ahead{ forward.x * p_distance, forward.y * p_distance, forward.z * p_distance };
	const Vec3 front = p_self_first ? Vec3{ position.x + ahead.x, position.y + ahead.y, position.z + ahead.z }
									: Vec3{ ahead.x + position.x, ahead.y + position.y, ahead.z + position.z };
	Vec3 direction{ p_target.x - front.x, p_target.y - front.y, p_target.z - front.z };
	normalize(direction);
	return core::vec::dot(forward, direction) > p_min_dot;
}

}

BAPConObjectDistance::BAPConObjectDistance(
		uint32_t p_object, float p_max_distance, bool p_estimate, bool p_flat, bool p_outside) :
		BAPConObject(p_object), max_distance_sq_(p_max_distance * p_max_distance), estimate_(p_estimate), flat_(p_flat),
		outside_(p_outside) {}

BAPConObjectDistance::BAPConObjectDistance(
		uint32_t p_object, float p_min_distance, float p_max_distance, bool p_estimate, bool p_flat) :
		BAPConObject(p_object), min_distance_sq_(p_min_distance * p_min_distance),
		max_distance_sq_(p_max_distance * p_max_distance), estimate_(p_estimate), flat_(p_flat) {}

bool BAPConObjectDistance::evaluate(PlanBot &r_bot) {
	const Information *const object = info(r_bot, object_);
	if (object == nullptr) {
		return true;
	}
	const Information *const self = info(r_bot, r_bot.current_equipment());
	if (self == nullptr) {
		return false;
	}
	const Vec3 o = estimate_ ? estimate_or_position(*object) : object->position();
	const Vec3 &s = self->position();
	float a = 0.0f;
	float b = 0.0f;
	if (!flat_) {
		const float dx = o.x - s.x;
		const float dy = o.y - s.y;
		const float dz = o.z - s.z;
		b = dz * dz;
		a = dx * dx + dy * dy;
	} else if (estimate_) {
		const float dx = o.x - s.x;
		const float dz = o.z - s.z;
		b = dx * dx;
		a = dz * dz;
	} else {
		b = (o.x - s.x) * (o.x - s.x);
		a = (o.z - s.z) * (o.z - s.z);
	}
	const float d = a + b;
	last_distance_sq_ = d;
	if (!outside_) {
		return min_distance_sq_ <= d && d <= max_distance_sq_;
	}
	return max_distance_sq_ < d;
}

bool BAPConObjectExists::evaluate(PlanBot &r_bot) {
	return info(r_bot, object_) != nullptr;
}

bool BAPConObjectHealth::evaluate(PlanBot &r_bot) {
	const Information *const object = info(r_bot, object_);
	return object != nullptr && object->physical() != nullptr && object->physical()->health() <= health_;
}

bool BAPConObjectSpeed::evaluate(PlanBot &r_bot) {
	const Information *const object = info(r_bot, object_);
	if (object == nullptr) {
		return false;
	}
	const IPIMobile *const mobile = object->mobile();
	return mobile == nullptr || mobile->speed_magnitude() < speed_;
}

bool BAPConObjectManDown::evaluate(PlanBot &r_bot) {
	const Information *const object = info(r_bot, object_);
	return object != nullptr && object->physical() != nullptr && object->physical()->man_down();
}

bool BAPConObjectMoved::evaluate(PlanBot &r_bot) {
	const Information *const object = info(r_bot, object_);
	if (object == nullptr) {
		return false;
	}
	const Vec3 &at = object->position();
	const Vec3 delta{ at.x - last_position_.x, at.y - last_position_.y, at.z - last_position_.z };
	if (!(distance_sq_ < core::vec::dot(delta, delta))) {
		return false;
	}
	last_position_ = at;
	return true;
}

bool BAPConObjectInFront::evaluate(PlanBot &r_bot) {
	const Information *const target = info(r_bot, object_);
	const Information *const self = target != nullptr ? info(r_bot, r_bot.current_equipment()) : nullptr;
	return self != nullptr && in_front(*self, target->position(), distance_, min_dot_, false);
}

bool BAPConObjectBehind::evaluate(PlanBot &r_bot) {
	const Information *const object = info(r_bot, object_);
	if (object == nullptr) {
		return true;
	}
	const Information *const equipment = info(r_bot, r_bot.current_equipment());
	if (equipment == nullptr) {
		return true;
	}
	const Vec3 at = use_estimate_ ? estimate_or_position(*object) : object->position();
	const Vec3 &bot = equipment->position();
	Vec2 forward{ object->transformation().forward.x, object->transformation().forward.z };
	normalize(forward);
	Vec2 direction{ bot.x - at.x, bot.z - at.z };
	normalize(direction);
	return direction.x * forward.x + direction.y * forward.y <= threshold_;
}

bool BAPConPointInFront::evaluate(PlanBot &r_bot) {
	const Information *const self = info(r_bot, r_bot.current_equipment());
	return self != nullptr && in_front(*self, point_, distance_, min_dot_, true);
}

BAPConPointDistance::BAPConPointDistance(const Vec3 &p_point, float p_max_distance, bool p_flat) :
		point_(p_point), max_distance_sq_(p_max_distance * p_max_distance), flat_(p_flat) {}

BAPConPointDistance::BAPConPointDistance(const Vec3 &p_point, float p_min_distance, float p_max_distance, bool p_flat) :
		point_(p_point), min_distance_sq_(p_min_distance * p_min_distance),
		max_distance_sq_(p_max_distance * p_max_distance), flat_(p_flat) {}

bool BAPConPointDistance::evaluate(PlanBot &r_bot) {
	const Information *const self = info(r_bot, r_bot.current_equipment());
	if (self == nullptr) {
		return false;
	}
	const Vec3 &p = self->position();
	float a = 0.0f;
	float b = 0.0f;
	if (!flat_) {
		b = (point_.z - p.z) * (point_.z - p.z);
		a = (point_.x - p.x) * (point_.x - p.x) + (point_.y - p.y) * (point_.y - p.y);
	} else {
		const float dz = point_.z - p.z;
		a = (point_.x - p.x) * (point_.x - p.x);
		b = dz * dz;
	}
	const float d = a + b;
	last_distance_sq_ = d;
	return min_distance_sq_ <= d && d <= max_distance_sq_;
}

BAPConObjectDistanceToPoint::BAPConObjectDistanceToPoint(
		const Vec3 &p_point, uint32_t p_object, float p_max_distance, bool p_estimate, bool p_flat) :
		BAPConObject(p_object), point_(p_point), max_distance_sq_(p_max_distance * p_max_distance),
		estimate_(p_estimate), flat_(p_flat) {}

BAPConObjectDistanceToPoint::BAPConObjectDistanceToPoint(const Vec3 &p_point, uint32_t p_object, float p_min_distance,
		float p_max_distance, bool p_estimate, bool p_flat) :
		BAPConObject(p_object), point_(p_point), min_distance_sq_(p_min_distance * p_min_distance),
		max_distance_sq_(p_max_distance * p_max_distance), estimate_(p_estimate), flat_(p_flat) {}

bool BAPConObjectDistanceToPoint::evaluate(PlanBot &r_bot) {
	const Information *const object = info(r_bot, object_);
	if (object == nullptr) {
		return true;
	}
	const Vec3 at = estimate_ ? estimate_or_position(*object) : object->position();
	const float dx = at.x - point_.x;
	const float dy = at.y - point_.y;
	const float dz = at.z - point_.z;
	const float d = flat_ ? dx * dx + dz * dz : dx * dx + dy * dy + dz * dz;
	last_distance_sq_ = d;
	return min_distance_sq_ <= d && d <= max_distance_sq_;
}

}
