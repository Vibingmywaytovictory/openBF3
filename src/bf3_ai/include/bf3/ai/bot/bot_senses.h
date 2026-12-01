// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotSenses.h @c47317b
#pragma once

#include "bf3/ai/bot/sensed_object.h"
#include "bf3/ai/knowledge/fire_object.h"
#include "bf3/ai/knowledge/knowledge_context.h"

#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

namespace bf3::ai {

class AIRandom;
class AiObjectEnvironment;
class BotSenses;
class Information;
class InformationManager;

// INFERRED: a symmetric perspective frustum whose angle is the full field of view at aspect 1, tested against a
// bounding sphere. Settle: OpenBF2's Code/BF2/Math/Frustum, which lies outside the ported AI tree.
class SenseFrustum {
public:
	void set_perspective(float p_angle, float p_aspect, float p_near, float p_far, const Transform &p_camera);
	bool inside(const Vec3 &p_position, float p_radius) const;
	const Transform &transformation() const { return transformation_; }

private:
	Transform transformation_;
	float tan_half_ = 1.0f;
	float aspect_ = 1.0f;
	float near_ = 0.01f;
	float far_ = 0.0f;
};

class SensesOwner {
public:
	virtual ~SensesOwner() = default;
	virtual int side() const = 0;
	virtual uint32_t sense_equipment() const = 0;
	virtual bool sense_camera(Transform &r_camera) const = 0;
	virtual float sense_view_distance() const = 0;
	virtual double time_of_last_fire() const = 0;
	virtual int requested_soldier_pose() const = 0;
	virtual uint32_t firing_target() const = 0;
	virtual void set_pose_status(int p_pose, uint32_t p_handle, bool p_visible, bool p_hit) = 0;
	virtual bool going_for_flag() const = 0;
	virtual void set_seen_new_enemy(const Information &p_information) = 0;
	virtual void set_quad_seen() = 0;
	virtual void set_sensed_new_object() = 0;
};

class SenseWorld {
public:
	virtual ~SenseWorld() = default;
	virtual BotSenses *senses_of(const AiObject &p_object) const = 0;
	virtual bool is_active_bot(const AiObject &p_object) const = 0;
	virtual void add_information_to_grid(const AiObject &p_object, int p_side) = 0;
};

struct SenseServices {
	InformationManager *information = nullptr;
	const AiTimer *timer = nullptr;
	AiObjectEnvironment *objects = nullptr;
	SenseWorld *world = nullptr;
	AIRandom *random = nullptr;
};

class BotSenses {
public:
	using FireEntry = std::pair<std::unique_ptr<FireObject>, uint32_t>;

	BotSenses(SensesOwner &r_owner, const SenseServices &p_services);
	~BotSenses();
	BotSenses(const BotSenses &) = delete;
	BotSenses &operator=(const BotSenses &) = delete;

	void reset();
	const std::map<uint32_t, SensedObject *> &sensed_objects() const { return sensed_objects_; }
	const SenseServices &services() const { return services_; }
	SensedObject *sensed_object(uint32_t p_handle) const;

	void see(double p_slice);
	void update_sensing(double p_slice);
	void update_hearing(double p_slice);
	void update_fire_objects(double p_slice);
	void update_seeing(double p_slice);

	bool is_attacking(uint32_t p_handle, double &r_time) const;
	void event_projectile(std::unique_ptr<FireObject> p_fire, uint32_t p_handle);
	void event_seen_object(uint32_t p_handle, const Vec3 &p_position, uint32_t p_part, Information &r_information,
			bool p_direct, bool p_not_flag40);
	void event_heard_object(uint32_t p_handle);
	float hear(uint32_t p_handle, Information &r_information);
	void forget_object(uint32_t p_handle);
	bool is_close_and_in_front(const Information &p_information, const AiObject *p_object) const;

	const std::list<FireEntry> &incoming_fire() const { return fire_; }
	float incoming_fire_total_strength() const { return fire_total_strength_; }
	float incoming_fire_total_strength_against_self() const { return fire_total_strength_against_self_; }
	float attacker_strength() const { return attacker_strength_; }
	const std::map<uint32_t, FireObject *> &attackers() const { return attackers_; }
	size_t seen_count() const { return seen_.size(); }
	size_t heard_count() const { return heard_.size(); }
	int see_state() const { return see_state_; }
	const SenseFrustum &frustum() const { return frustum_; }

private:
	using TimedObject = std::pair<double, SensedObject *>;
	using TimedList = std::list<TimedObject>;

	double now() const;
	sim::Tick tick() const;
	double update_time() const;
	Information *information(uint32_t p_handle) const;
	void to_grid(Information &r_information, int p_side);
	void drop_seen(SensedObject *p_object);
	void tell_riders(Information &r_self, uint32_t p_handle, const Vec3 &p_position, uint32_t p_part,
			Information &r_target, bool p_hit, bool p_direct_for_self);

	SensesOwner &owner_;
	SenseServices services_;
	SenseFrustum frustum_;
	int view_mode_ = 0;
	double collect_time_ = -1000000.0;
	std::vector<std::pair<float, uint32_t>> sort_buffer_;
	int frustum_step_ = 0;
	int see_state_ = 0;
	int see_index_ = 0;
	std::map<uint32_t, TimedList::iterator> seen_index_;
	TimedList seen_;
	TimedList::iterator cursor_;
	std::set<uint32_t> heard_set_;
	TimedList heard_;
	std::list<FireEntry> fire_;
	float fire_total_strength_ = 0.0f;
	float fire_total_strength_against_self_ = 0.0f;
	float attacker_strength_ = 0.0f;
	std::map<uint32_t, FireObject *> attackers_;
	std::map<uint32_t, SensedObject *> sensed_objects_;
	std::vector<AiObject *> candidates_;
};

}
