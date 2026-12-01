// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPConObject*, BAPConPointInFront, BAPConPointDistance and
// BAPActionInline.h @c47317b (the object and point conditions)
#pragma once

#include "bf3/ai/actionplan/statement.h"

#include <cstdint>

namespace bf3::ai {

// STAND-IN: where the pin reads the bot's own equipment or an object's physical part unguarded, a missing one answers
// false (ObjectBehind: true). Settle: none needed while every plan bot and object carries them.
class BAPConObject : public BAPCondition {
public:
	uint32_t object() const { return object_; }

protected:
	explicit BAPConObject(uint32_t p_object) : object_(p_object) {}

	uint32_t object_ = kNoHandle;
};

class BAPConObjectDistance final : public BAPConObject {
public:
	BAPConObjectDistance(uint32_t p_object, float p_max_distance, bool p_estimate, bool p_flat, bool p_outside);
	BAPConObjectDistance(uint32_t p_object, float p_min_distance, float p_max_distance, bool p_estimate, bool p_flat);

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectDistance; }
	float last_distance_sq() const { return last_distance_sq_; }

private:
	float min_distance_sq_ = 0.0f;
	float max_distance_sq_ = 0.0f;
	bool estimate_ = false;
	bool flat_ = false;
	bool outside_ = false;
	float last_distance_sq_ = 0.0f;
};

class BAPConObjectExists final : public BAPConObject {
public:
	explicit BAPConObjectExists(uint32_t p_object) : BAPConObject(p_object) {}

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectExists; }
};

class BAPConObjectHealth final : public BAPConObject {
public:
	BAPConObjectHealth(uint32_t p_object, float p_health) : BAPConObject(p_object), health_(p_health) {}

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectHealth; }

private:
	float health_ = 0.0f;
};

class BAPConObjectSpeed final : public BAPConObject {
public:
	BAPConObjectSpeed(uint32_t p_object, float p_speed) : BAPConObject(p_object), speed_(p_speed) {}

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectSpeed; }

private:
	float speed_ = 0.0f;
};

class BAPConObjectManDown final : public BAPConObject {
public:
	explicit BAPConObjectManDown(uint32_t p_object) : BAPConObject(p_object) {}

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectManDown; }
};

class BAPConObjectMoved final : public BAPConObject {
public:
	BAPConObjectMoved(uint32_t p_object, float p_distance) :
			BAPConObject(p_object), distance_sq_(p_distance * p_distance) {}

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectMoved; }

private:
	Vec3 last_position_{};
	float distance_sq_ = 0.0f;
};

class BAPConObjectInFront final : public BAPConObject {
public:
	BAPConObjectInFront(uint32_t p_object, float p_distance, float p_min_dot) :
			BAPConObject(p_object), distance_(p_distance), min_dot_(p_min_dot) {}

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectInFront; }

private:
	float distance_ = 0.0f;
	float min_dot_ = 0.0f;
};

class BAPConObjectBehind final : public BAPConObject {
public:
	BAPConObjectBehind(uint32_t p_object, float p_threshold, bool p_use_estimate) :
			BAPConObject(p_object), threshold_(p_threshold), use_estimate_(p_use_estimate) {}

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectBehind; }

private:
	float threshold_ = 0.0f;
	bool use_estimate_ = false;
};

// WHY: the pin's BAPConPointInFront answers BF2's ObjectInFront type, not a type of its own.
class BAPConPointInFront final : public BAPCondition {
public:
	BAPConPointInFront(const Vec3 &p_point, float p_distance, float p_min_dot) :
			point_(p_point), distance_(p_distance), min_dot_(p_min_dot) {}

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectInFront; }

private:
	Vec3 point_{};
	float distance_ = 0.0f;
	float min_dot_ = 0.0f;
};

class BAPConPointDistance final : public BAPCondition {
public:
	BAPConPointDistance(const Vec3 &p_point, float p_max_distance, bool p_flat);
	BAPConPointDistance(const Vec3 &p_point, float p_min_distance, float p_max_distance, bool p_flat);

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::PointDistance; }
	float last_distance_sq() const { return last_distance_sq_; }

private:
	Vec3 point_{};
	float min_distance_sq_ = 0.0f;
	float max_distance_sq_ = 0.0f;
	bool flat_ = false;
	float last_distance_sq_ = 0.0f;
};

class BAPConObjectDistanceToPoint final : public BAPConObject {
public:
	BAPConObjectDistanceToPoint(
			const Vec3 &p_point, uint32_t p_object, float p_max_distance, bool p_estimate, bool p_flat);
	BAPConObjectDistanceToPoint(const Vec3 &p_point, uint32_t p_object, float p_min_distance, float p_max_distance,
			bool p_estimate, bool p_flat);

	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectDistanceToPoint; }
	float last_distance_sq() const { return last_distance_sq_; }

private:
	Vec3 point_{};
	float min_distance_sq_ = 0.0f;
	float max_distance_sq_ = 0.0f;
	bool estimate_ = false;
	bool flat_ = false;
	float last_distance_sq_ = 0.0f;
};

}
