// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotSenses.cpp @c47317b
#include "bf3/ai/bot/bot_senses.h"

#include "bf3/ai/ai_world.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/squad/squad_world.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>

namespace bf3::ai {

namespace {

struct FrustumUpdateAngle {
	float angle;
	float threshold;
};

const std::array<std::array<FrustumUpdateAngle, 3>, 2> kFrustumUpdateAngle = { {
		{ { { 1.7453293f, std::cos(0.436332315f) }, { 1.0471976f, std::cos(0.261799395f) },
				{ 0.5235988f, std::cos(0.130899698f) } } },
		{ { { 1.3089969f, std::cos(0.327249229f) }, { 0.7853982f, std::cos(0.196349546f) },
				{ 0.2617994f, std::cos(0.065449849f) } } },
} };

class SideFilter final : public AiObjectPredicate {
public:
	SideFilter(int p_side, const Vec3 &p_position, float p_radius_sq, bool p_vehicle_sight) :
			side_(p_side), position_(p_position), radius_sq_(p_radius_sq), vehicle_sight_(p_vehicle_sight) {}

	bool predicate(const AiObject &p_object) const override {
		const int side = p_object.side();
		if (side == 0) {
			return radius_sq_ > distance_sq(p_object.position(), position_);
		}
		if (side == side_) {
			return false;
		}
		if (p_object.is_of_type(InformationType::Soldier)) {
			if (p_object.physical() == nullptr) {
				return false;
			}
			if (0.0f >= p_object.physical()->health()) {
				return false;
			}
		}
		const float d = distance_sq(p_object.position(), position_);
		if (p_object.unit() != nullptr && !vehicle_sight_) {
			if (!(radius_sq_ > d)) {
				return false;
			}
			return p_object.unit()->cull_distance_sqr() > d;
		}
		if (!vehicle_sight_) {
			return radius_sq_ > d;
		}
		if (!(radius_sq_ > d)) {
			return false;
		}
		return 90000.0f > d;
	}

private:
	int side_;
	Vec3 position_;
	float radius_sq_;
	bool vehicle_sight_;
};

void soldier_centre(Vec3 &r_centre, Vec3 &r_offset, const Information &p_information) {
	if (p_information.soldier_pose() == SoldierPose::Lying) {
		r_offset = { 0.0f, -0.7f, 0.0f };
	} else if (p_information.soldier_pose() == SoldierPose::Crouching ||
			p_information.soldier_pose() == SoldierPose::Standing) {
		r_offset = {};
	}
	const Vec3 &position = p_information.position();
	r_centre = { r_offset.x + position.x, r_offset.y + position.y, r_offset.z + position.z };
}

void probe_pose(SensesOwner &r_owner, const AiObjectEnvironment &p_environment, const Vec3 &p_eye, const Vec3 &p_point,
		std::span<const AiObject *const> p_ignore, bool p_active_bot, float p_width, SoldierPose p_pose,
		int p_requested, uint32_t p_handle) {
	Vec3 probe = p_eye;
	if (p_requested == int(SoldierPose::Crouching)) {
		probe.y = p_pose == SoldierPose::Standing ? p_eye.y - 0.53f : p_eye.y + 0.38f;
	} else if (p_requested == int(SoldierPose::Lying)) {
		probe.y = p_eye.y - (p_pose == SoldierPose::Standing ? 0.91f : 0.38f);
	} else {
		return;
	}
	bool hit = false;
	const bool blocked =
			p_environment.collide_line_with_world(probe, p_point, p_ignore, p_active_bot, p_width, true, hit);
	r_owner.set_pose_status(p_requested, p_handle, !blocked, hit);
}

Vec3 transform_point(const Transform &p_matrix, const Vec3 &p_local) {
	return { p_matrix.forward.x * p_local.z + p_matrix.right.x * p_local.x + p_matrix.up.x * p_local.y +
				p_matrix.trans.x,
		p_matrix.right.y * p_local.x + p_matrix.up.y * p_local.y + p_matrix.forward.y * p_local.z + p_matrix.trans.y,
		p_local.y * p_matrix.up.z + p_matrix.right.z * p_local.x + p_local.z * p_matrix.forward.z + p_matrix.trans.z };
}

bool vehicle_sight(const Information &p_equipment) {
	return p_equipment.is_of_type(InformationType::Air) || p_equipment.is_of_type(InformationType::Helicopter);
}

}

void SenseFrustum::set_perspective(
		float p_angle, float p_aspect, float p_near, float p_far, const Transform &p_camera) {
	transformation_ = p_camera;
	tan_half_ = std::tan(p_angle * 0.5f);
	aspect_ = p_aspect;
	near_ = p_near;
	far_ = p_far;
}

bool SenseFrustum::inside(const Vec3 &p_position, float p_radius) const {
	const Vec3 d{ p_position.x - transformation_.trans.x, p_position.y - transformation_.trans.y,
		p_position.z - transformation_.trans.z };
	const float z = d.x * transformation_.forward.x + d.y * transformation_.forward.y + d.z * transformation_.forward.z;
	const float x = d.x * transformation_.right.x + d.y * transformation_.right.y + d.z * transformation_.right.z;
	const float y = d.x * transformation_.up.x + d.y * transformation_.up.y + d.z * transformation_.up.z;
	if (z < near_ - p_radius || z > far_ + p_radius) {
		return false;
	}
	const float h = tan_half_ * aspect_;
	const float v = tan_half_;
	const float side_h = 1.0f / std::sqrt(1.0f + h * h);
	const float side_v = 1.0f / std::sqrt(1.0f + v * v);
	if ((std::fabs(x) - h * z) * side_h > p_radius) {
		return false;
	}
	return (std::fabs(y) - v * z) * side_v <= p_radius;
}

BotSenses::BotSenses(SensesOwner &r_owner, const SenseServices &p_services) : owner_(r_owner), services_(p_services) {
	cursor_ = seen_.end();
}

BotSenses::~BotSenses() {
	reset();
}

double BotSenses::now() const {
	return game_time(services_.timer);
}

sim::Tick BotSenses::tick() const {
	return services_.timer != nullptr ? services_.timer->game_tick() : 0;
}

double BotSenses::update_time() const {
	return services_.timer != nullptr ? services_.timer->update_time() : 0.0;
}

Information *BotSenses::information(uint32_t p_handle) const {
	return services_.information != nullptr ? services_.information->information(p_handle) : nullptr;
}

void BotSenses::to_grid(Information &r_information, int p_side) {
	if (services_.world != nullptr && r_information.ai_object() != nullptr) {
		services_.world->add_information_to_grid(*r_information.ai_object(), p_side);
	}
}

void BotSenses::reset() {
	for (auto it = sensed_objects_.begin(); it != sensed_objects_.end();) {
		if (it->second->has_contact) {
			if (Information *const known = information(it->second->handle)) {
				known->remove_contact();
			}
		}
		delete it->second;
		it = sensed_objects_.erase(it);
	}
	seen_index_.clear();
	seen_.clear();
	cursor_ = seen_.end();
	sort_buffer_.clear();
	see_index_ = 0;
	see_state_ = 0;
	frustum_step_ = 0;
	collect_time_ = -1000000.0;
	heard_set_.clear();
	heard_.clear();
	fire_.clear();
	fire_total_strength_ = 0.0f;
	fire_total_strength_against_self_ = 0.0f;
	attackers_.clear();
}

void BotSenses::update_sensing(double p_slice) {
	const double start = update_time();
	update_hearing(p_slice * 0.1);
	update_fire_objects(p_slice * 0.3);
	update_seeing((start + p_slice) - update_time());
}

SensedObject *BotSenses::sensed_object(uint32_t p_handle) const {
	const auto found = sensed_objects_.find(p_handle);
	return found == sensed_objects_.end() ? nullptr : found->second;
}

void BotSenses::see(double p_slice) {
	const double start = update_time();
	Information *const equipment = information(owner_.sense_equipment());
	Transform camera;
	if (equipment == nullptr || services_.objects == nullptr || !owner_.sense_camera(camera)) {
		// WHY: the pin uses the equipment and the camera unchecked; a bot without either sees nothing this tick.
		return;
	}
	view_mode_ = equipment->is_of_type(InformationType::ObstructedView) ? 1 : 0;
	if (see_state_ == 3) {
		owner_.set_quad_seen();
		see_state_ = 0;
		const Transform &previous = frustum_.transformation();
		const float turn = camera.forward.x * previous.forward.x + camera.forward.y * previous.forward.y +
				camera.forward.z * previous.forward.z;
		if (frustum_step_ == 1) {
			frustum_step_ = 2;
		} else if (frustum_step_ == 0) {
			frustum_step_ = 1;
		} else {
			frustum_step_ = 0;
		}
		if (turn <= kFrustumUpdateAngle[size_t(view_mode_)][size_t(frustum_step_)].threshold) {
			frustum_step_ = 0;
		}
	}
	const float view_distance = owner_.sense_view_distance();
	frustum_.set_perspective(kFrustumUpdateAngle[size_t(view_mode_)][0].angle, 1.0f, 0.01f, view_distance, camera);
	AiObjectEnvironment &environment = *services_.objects;
	const int side = owner_.side();
	const Vec3 own = equipment->position();
	if (see_state_ == 0) {
		candidates_.clear();
		const bool sight = vehicle_sight(*equipment);
		const SideFilter filter(side, own, view_distance * view_distance, sight);
		const float own_radius = equipment->physical() != nullptr ? equipment->physical()->radius() : 0.0f;
		environment.world_player_occupied_objects(candidates_, &filter);
		sort_buffer_.clear();
		const float close_sq = float(double(own_radius) * 3.0 * own_radius * 3.0);
		for (AiObject *const object : candidates_) {
			const Information *const known = information(object->information(side));
			bool take = frustum_.inside(object->position(), object->bounding_radius());
			if (!take) {
				if (!equipment->is_of_type(InformationType::Soldier) &&
						(known == nullptr || known->is_of_type(InformationType::Soldier))) {
					take = sight && is_close_and_in_front(*equipment, object);
				} else {
					take = distance_sq(object->position(), own) <= close_sq;
				}
			}
			if (!take) {
				continue;
			}
			sort_buffer_.emplace_back(
					distance_sq(own, object->position()), environment.force_information(*object, side, false));
			// WHY: the pin logs an object without a unit as an error and goes on; nothing is logged here.
			if (AiObjectUnit *const unit = object->unit()) {
				if (unit->has_exposed_soldier() && unit->is_occupied() && unit->occupier() != nullptr) {
					AiObject *const occupier = unit->occupier();
					sort_buffer_.emplace_back(distance_sq(own, occupier->position()),
							environment.force_information(*occupier, side, false));
				}
			}
			int iterator = -1;
			for (AiObject *secondary = object->first_secondary_object(iterator); secondary != nullptr;
					secondary = object->secondary_object(iterator)) {
				AiObjectUnit *const unit = secondary->unit();
				if (unit == nullptr || !unit->has_exposed_soldier() || !unit->is_occupied()) {
					continue;
				}
				AiObject *const occupier = unit->occupier();
				if (occupier == nullptr) {
					continue;
				}
				sort_buffer_.emplace_back(
						distance_sq(own, occupier->position()), environment.force_information(*occupier, side, false));
			}
		}
		see_index_ = 0;
		collect_time_ = now();
		see_state_ = 1;
		if (p_slice < update_time() - start) {
			return;
		}
	}
	if (see_state_ == 1) {
		std::sort(sort_buffer_.begin(), sort_buffer_.end(),
				[](const std::pair<float, uint32_t> &p_a, const std::pair<float, uint32_t> &p_b) {
					return p_a.first < p_b.first;
				});
		see_state_ = 2;
		if (p_slice < update_time() - start) {
			return;
		}
	}
	if (see_state_ != 2) {
		return;
	}
	std::array<const AiObject *, 3> ignore{
		equipment->ai_object() != nullptr ? equipment->ai_object()->primary_object() : nullptr, nullptr, nullptr
	};
	size_t ignored = 3;
	double elapsed = update_time() - start;
	bool finished = true;
	while (see_index_ < int(sort_buffer_.size())) {
		if (p_slice <= elapsed) {
			finished = false;
			break;
		}
		const uint32_t handle = sort_buffer_[size_t(see_index_)].second;
		Information *const target = seen_index_.find(handle) == seen_index_.end() ? information(handle) : nullptr;
		if (target != nullptr && target->is_root_object() && target->ai_object() != nullptr) {
			AiObject *const target_object = target->ai_object();
			const bool active_bot = services_.world != nullptr && services_.world->is_active_bot(*target_object);
			ignore[1] = target_object;
			const AiObject *rider = nullptr;
			bool keep_rider = false;
			if (IPIUnit *const unit = target->unit()) {
				if (!target->is_of_type(InformationType::Soldier)) {
					if (unit->has_exposed_soldier()) {
						if (Information *const occupier = information(unit->occupier(side))) {
							rider = occupier->ai_object();
							keep_rider = true;
						}
					}
				} else if (Information *const occupied = information(unit->occupied_object(side))) {
					if (occupied->unit() != nullptr && occupied->unit()->has_exposed_soldier()) {
						rider = occupied->ai_object();
						keep_rider = true;
					}
				}
			}
			// WHY: the pin keeps a rider only while its ignore list still holds three entries; a list shrunk by an
			// earlier target keeps two.
			if (keep_rider) {
				if (ignored > 2) {
					ignore[2] = rider;
				}
			} else {
				ignored = 2;
			}
			const Vec3 eye{ camera.trans.x, camera.trans.y - 0.1f, camera.trans.z };
			const float distance = std::sqrt(distance_sq(own, target_object->position()));
			const double ratio =
					0.0f < distance ? double(target_object->bounding_radius()) * 30.0 / double(distance) : 1e14;
			int samples = ratio >= 2147483648.0 || ratio <= -2147483649.0 ? INT_MIN : int(ratio);
			samples = std::clamp(samples, 1, 10);
			uint32_t part = UINT32_MAX;
			const bool soldier = target->is_of_type(InformationType::Soldier);
			const std::span<const AiObject *const> ignore_span(ignore.data(), ignored);
			for (int k = 0; k < samples; ++k) {
				Vec3 point{};
				Vec3 normal{};
				if (!soldier && k == 0 && samples != 1) {
					point = target_object->position();
				} else if (!soldier) {
					environment.pick_random_sense_position(point, normal, eye, *target_object);
				} else {
					environment.pick_soldier_random_sense_position(point, normal, *target_object, part);
				}
				bool hit = false;
				const bool blocked =
						environment.collide_line_with_world(eye, point, ignore_span, active_bot, 0.8f, true, hit);
				if (blocked) {
					continue;
				}
				Information *self = equipment;
				if (!equipment->is_primary()) {
					self = information(equipment->primary_object(side));
				}
				if (self != nullptr) {
					tell_riders(*self, handle, normal, part, *target, hit, true);
				}
				break;
			}
		}
		++see_index_;
		elapsed = update_time() - start;
	}
	if (finished) {
		see_state_ = 3;
		see_index_ = 0;
	}
}

void BotSenses::tell_riders(Information &r_self, uint32_t p_handle, const Vec3 &p_position, uint32_t p_part,
		Information &r_target, bool p_hit, bool p_direct_for_self) {
	if (services_.world == nullptr) {
		return;
	}
	const auto tell = [&](const Information *p_rider) {
		if (p_rider == nullptr || p_rider->ai_object() == nullptr) {
			return;
		}
		BotSenses *const viewer = services_.world->senses_of(*p_rider->ai_object());
		if (viewer == nullptr) {
			return;
		}
		if (!p_direct_for_self && viewer == this) {
			return;
		}
		viewer->event_seen_object(p_handle, p_position, p_part, r_target, p_direct_for_self && viewer == this, p_hit);
	};
	tell(&r_self);
	int iterator = -1;
	for (Information *secondary = information(r_self.first_secondary_object(iterator, owner_.side()));
			secondary != nullptr; secondary = information(r_self.secondary_object(iterator, owner_.side()))) {
		tell(secondary);
	}
}

void BotSenses::update_hearing(double p_slice) {
	const double t = now();
	if (!(t - owner_.time_of_last_fire() >= 1.5)) {
		return;
	}
	const double start = update_time();
	if (information(owner_.sense_equipment()) == nullptr) {
		return;
	}
	const size_t count = heard_.size();
	const int side = owner_.side();
	for (size_t i = 0; i < count && update_time() < start + p_slice; ++i) {
		SensedObject *const object = heard_.front().second;
		heard_.pop_front();
		const uint32_t handle = object->handle;
		Information *known = information(handle);
		const auto drop = [&] {
			heard_set_.erase(handle);
			const uint32_t flags = object->flags;
			object->flags = flags & ~uint32_t(kSenseHeard);
			if ((flags & kSenseSeen) == 0) {
				sensed_objects_.erase(object->handle);
				delete object;
			}
		};
		if (known == nullptr || (known->mobile() == nullptr && known->armament() == nullptr)) {
			drop();
			continue;
		}
		const float strength = hear(handle, *known);
		if (0.0f < strength) {
			object->set(kSenseHeardNow);
			object->last_sensed_time = t;
			known = information(known->primary_object(side));
			// WHY: the pin uses the primary's information unchecked; one without it is kept and heard again later.
			if (known == nullptr) {
				heard_.emplace_back(t, object);
				continue;
			}
			const float weight = 0.1f <= strength ? strength : 0.1f;
			if (known->set_time(tick(), weight)) {
				to_grid(*known, side);
			}
			int iterator = -1;
			for (Information *secondary = information(known->first_secondary_object(iterator, side));
					secondary != nullptr; secondary = information(known->secondary_object(iterator, side))) {
				secondary->set_time(tick(), strength < 0.1f ? 0.1f : strength);
			}
		} else if ((object->flags & kSenseHeardNow) == 0) {
			if (30.0 < t - object->last_sensed_time) {
				drop();
				continue;
			}
		} else {
			object->flags &= ~uint32_t(kSenseHeardNow);
			object->last_sensed_time = t;
		}
		heard_.emplace_back(t, object);
	}
}

void BotSenses::update_fire_objects(double) {
	fire_total_strength_ = 0.0f;
	fire_total_strength_against_self_ = 0.0f;
	const Information *const equipment = information(owner_.sense_equipment());
	const IPIPhysical *const physical = equipment != nullptr ? equipment->physical() : nullptr;
	const int own_type = physical != nullptr ? physical->strength_type() : 0;
	const AiTimer &timer = *services_.timer;
	float divisor = float(uint32_t(fire_.size()));
	if (divisor < 1.0f) {
		divisor = 1.0f;
	}
	const float window = 5.0f < 60.0f / divisor ? 5.0f : 60.0f / divisor;
	const double t = now();
	const double seconds = timer.tick_seconds();
	for (auto it = fire_.begin(); it != fire_.end();) {
		FireObject *const fire = it->first.get();
		const float weight = fire->is_direct() ? 10.0f : 1.0f;
		for (int type = 0; type < kBattleStrengthCount; ++type) {
			fire_total_strength_ = fire->battle_strength(type, timer) * weight + fire_total_strength_;
		}
		if (physical != nullptr) {
			fire_total_strength_against_self_ =
					fire->battle_strength(own_type, timer) * weight + fire_total_strength_against_self_;
		}
		const double fired = double(fire->time()) * seconds;
		if (t - fired <= double(window)) {
			const auto inserted = attackers_.insert({ it->second, fire });
			if (inserted.second || inserted.first->second->time() < fire->time()) {
				inserted.first->second = fire;
			} else if (inserted.first->second != fire) {
				it = fire_.erase(it);
				continue;
			}
			++it;
		} else {
			const auto held = attackers_.find(it->second);
			if (held != attackers_.end() && held->second == fire) {
				++it;
				continue;
			}
			it = fire_.erase(it);
		}
	}
	attacker_strength_ = 0.0f;
	const float attackers = 1.0f <= float(uint32_t(attackers_.size())) ? float(uint32_t(attackers_.size())) : 1.0f;
	const float memory = 30.0f / attackers <= 15.0f ? 15.0f : 30.0f / attackers;
	for (auto it = attackers_.begin(); it != attackers_.end();) {
		if (double(memory) <= t - double(it->second->time()) * seconds) {
			it = attackers_.erase(it);
		} else {
			attacker_strength_ = it->second->battle_strength(own_type, timer) + attacker_strength_;
			++it;
		}
	}
}

bool BotSenses::is_attacking(uint32_t p_handle, double &r_time) const {
	const auto found = attackers_.find(p_handle);
	if (found == attackers_.end()) {
		r_time = -1000.0;
		return false;
	}
	r_time = double(found->second->time()) * (services_.timer != nullptr ? services_.timer->tick_seconds() : 0.0);
	return true;
}

void BotSenses::event_projectile(std::unique_ptr<FireObject> p_fire, uint32_t p_handle) {
	fire_.emplace_back(std::move(p_fire), p_handle);
	Information *known = information(p_handle);
	if (known == nullptr || known->side() == owner_.side()) {
		return;
	}
	const uint32_t primary = known->primary_object(owner_.side());
	known = information(primary);
	if (known == nullptr) {
		return;
	}
	event_seen_object(primary, Vec3{}, UINT32_MAX, *known, false, true);
	const auto seen = seen_index_.find(p_handle);
	if (seen != seen_index_.end()) {
		seen->second->second->last_attack_time = now();
	}
}

void BotSenses::event_seen_object(uint32_t p_handle, const Vec3 &p_position, uint32_t p_part,
		Information &r_information, bool p_direct, bool p_not_flag40) {
	const int side = owner_.side();
	const double t = now();
	if (r_information.set_time(tick())) {
		to_grid(r_information, side);
	}
	const auto listed = seen_index_.find(p_handle);
	if (listed == seen_index_.end()) {
		SensedObject *object = sensed_object(p_handle);
		if (object == nullptr) {
			object = new SensedObject(p_handle, true, r_information.side() != 0);
			object->set(kSenseIndirect);
			object->first_seen_time = t;
			sensed_objects_.emplace(p_handle, object);
		}
		object->set(kSenseSeen);
		object->last_position = r_information.position();
		object->last_position_time = t;
		object->last_seen_position = r_information.position();
		object->last_seen_time = t;
		if (p_direct) {
			object->flags &= ~uint32_t(kSenseIndirect);
			if (!object->has_contact) {
				if (!r_information.has_contact()) {
					owner_.set_seen_new_enemy(r_information);
				}
				r_information.add_contact();
				object->has_contact = true;
			}
		} else {
			owner_.set_sensed_new_object();
		}
		if (!p_not_flag40) {
			object->set(kSenseFlag40);
		}
		object->last_sensed_time = t;
		object->seen_position = p_position;
		object->seen_part = p_part;
		seen_.emplace_back(t, object);
		seen_index_[p_handle] = std::prev(seen_.end());
		return;
	}
	const TimedList::iterator entry = listed->second;
	SensedObject *const object = entry->second;
	if ((object->flags & kSenseIndirect) != 0 && p_direct) {
		if (cursor_ == entry) {
			++cursor_;
		}
		seen_.erase(entry);
		if (!object->has_contact) {
			r_information.add_contact();
			object->has_contact = true;
		}
		object->seen_position = p_position;
		object->seen_part = p_part;
		object->last_position = r_information.position();
		object->last_position_time = t;
		object->last_seen_position = r_information.position();
		object->flags &= ~uint32_t(kSenseIndirect);
		object->last_seen_time = t;
		seen_.emplace_back(t, object);
		listed->second = std::prev(seen_.end());
	}
}

void BotSenses::event_heard_object(uint32_t p_handle) {
	Information *const equipment = information(owner_.sense_equipment());
	if (equipment == nullptr) {
		return;
	}
	const double t = now();
	if (!(1.5 <= t - owner_.time_of_last_fire())) {
		return;
	}
	if (p_handle == owner_.sense_equipment()) {
		return;
	}
	Information *const known = information(p_handle);
	if (known == nullptr || known->side() == owner_.side()) {
		return;
	}
	if (!equipment->is_of_type(InformationType::Soldier) && known->is_of_type(InformationType::Soldier)) {
		return;
	}
	const float strength = hear(p_handle, *known);
	if (!(0.0f < strength)) {
		return;
	}
	const int side = owner_.side();
	const float weight = 0.1f <= strength ? strength : 0.1f;
	if (!heard_set_.insert(p_handle).second) {
		// WHY: the pin uses the record unchecked; a handle in the heard set always has one.
		SensedObject *const object = sensed_object(p_handle);
		if (object == nullptr) {
			return;
		}
		object->set(kSenseHeard);
		object->last_position = known->position();
		object->last_position_time = t;
		object->last_sensed_time = t;
		// WHY: the pin uses the primary's information unchecked; without one only the record is refreshed.
		if (Information *const primary = information(known->primary_object(side))) {
			primary->set_time(tick(), weight);
		}
		return;
	}
	to_grid(*known, known->side());
	SensedObject *object = sensed_object(p_handle);
	if (object == nullptr) {
		object = new SensedObject(p_handle, false, known->side() != 0);
		sensed_objects_.emplace(p_handle, object);
		owner_.set_sensed_new_object();
	} else {
		object->set(kSenseHeard);
	}
	object->handle = p_handle;
	object->set(kSenseHeard);
	object->last_sensed_time = t;
	object->last_position = known->position();
	object->last_position_time = t;
	if (Information *const primary = information(known->primary_object(side))) {
		if (primary->set_time(tick(), weight)) {
			to_grid(*primary, side);
		}
	}
	heard_.emplace_back(t, object);
}

float BotSenses::hear(uint32_t, Information &r_information) {
	const Information *const equipment = information(owner_.sense_equipment());
	if (equipment == nullptr) {
		return 0.0f;
	}
	const double t = now();
	if (1.5 > t - owner_.time_of_last_fire()) {
		return 0.0f;
	}
	if (const IPIPhysical *const physical = r_information.physical()) {
		if (0.0f >= physical->health()) {
			return 0.0f;
		}
	}
	const IPIMobile *const mobile = r_information.mobile();
	const IPIArmament *const armament = r_information.armament();
	if (armament == nullptr && mobile == nullptr) {
		return 0.0f;
	}
	if (r_information.ai_object() != nullptr && r_information.ai_object()->physical() != nullptr &&
			0.0f >= r_information.ai_object()->physical()->health()) {
		return 0.0f;
	}
	const IPIMobile *const listener = equipment->mobile();
	float mobile_radius = mobile != nullptr ? mobile->sound_sphere_radius() : 0.0f;
	float weapon_radius = 0.0f;
	if (armament != nullptr) {
		if (const WeaponInfo *const weapon = armament->last_fired_weapon()) {
			const double fired = double(weapon->time_of_firing()) * services_.timer->tick_seconds();
			if (5.0 > t - fired) {
				weapon_radius = weapon->sound_sphere_radius();
			}
		}
	}
	if (r_information.is_of_type(InformationType::Soldier)) {
		const int pose = int(r_information.soldier_pose());
		if (pose != 1 && !(pose < 1) && pose <= 3) {
			mobile_radius = 0.0f;
		}
	}
	const float radius = weapon_radius <= mobile_radius ? mobile_radius : weapon_radius;
	float moving = 0.0f;
	if (listener != nullptr) {
		moving = listener->speed_magnitude() / listener->max_speed();
		if (moving <= 1.0f) {
			moving = 1.0f;
		}
	}
	const Vec3 &target =
			r_information.ai_object() != nullptr ? r_information.ai_object()->position() : r_information.position();
	const float distance = std::sqrt(distance_sq(equipment->position(), target));
	if (distance > radius) {
		return 0.0f;
	}
	// STAND-IN: an object heard by its weapon alone answers its weapon's radius as the maximum, where the pin reads the
	// absent mobile unchecked. Settle: the shipped hearing of an immobile armed object.
	const float radius_max = mobile != nullptr ? mobile->sound_sphere_radius_max() : radius;
	const float fraction = distance / radius_max;
	const float probability = listener != nullptr
			? (1.0f - fraction) * listener->hearing_probability_min() + listener->hearing_probability_max() * fraction
			: 1.0f;
	const float threshold = (1.0f - moving) * probability;
	// WHY: without a generator every draw passes, so the senses hear what is in range.
	const float draw = services_.random != nullptr ? services_.random->next_float() : 1.0f;
	return draw > threshold ? probability : 0.0f;
}

void BotSenses::forget_object(uint32_t p_handle) {
	Information *const known = information(p_handle);
	if (known == nullptr) {
		return;
	}
	Information *const primary = information(known->primary_object(owner_.side()));
	const auto listed = seen_index_.find(p_handle);
	if (listed == seen_index_.end()) {
		return;
	}
	SensedObject *const object = listed->second->second;
	if (cursor_ != seen_.end() && cursor_->second == object) {
		cursor_ = seen_.end();
	}
	seen_.erase(listed->second);
	seen_index_.erase(listed);
	if (object->has_contact) {
		if (primary != nullptr) {
			primary->remove_contact();
		}
		object->has_contact = false;
	}
	const uint32_t flags = object->flags;
	object->flags = flags & ~uint32_t(kSenseSeen);
	if ((flags & kSenseHeard) == 0) {
		sensed_objects_.erase(p_handle);
		delete object;
	}
}

bool BotSenses::is_close_and_in_front(const Information &p_information, const AiObject *p_object) const {
	const Information *const primary = information(p_information.primary_object(owner_.side()));
	if (primary == nullptr || p_object == nullptr) {
		return false;
	}
	const Transform &transformation = primary->transformation();
	const Information *const other = information(p_object->information(p_information.side()));
	if (other == nullptr || !other->is_primary()) {
		return false;
	}
	const Vec3 &position = p_object->position();
	const float dx = position.x - transformation.trans.x;
	const float dy = position.y - transformation.trans.y;
	const float dz = position.z - transformation.trans.z;
	return dx * dx + dy * dy + dz * dz < 40000.0f &&
			0.0f < dx * transformation.forward.x + dy * transformation.forward.y + dz * transformation.forward.z;
}

void BotSenses::drop_seen(SensedObject *p_object) {
	const uint32_t flags = p_object->flags;
	p_object->flags = flags & ~uint32_t(kSenseSeen);
	if ((flags & kSenseHeard) == 0) {
		sensed_objects_.erase(p_object->handle);
		delete p_object;
	}
}

void BotSenses::update_seeing(double p_slice) {
	const double start = update_time();
	const double t = now();
	if (seen_.empty()) {
		return;
	}
	Information *const equipment = information(owner_.sense_equipment());
	Transform camera;
	if (equipment == nullptr || services_.objects == nullptr || !owner_.sense_camera(camera)) {
		// WHY: the pin uses the equipment and the camera unchecked; a bot without either keeps its records this tick.
		return;
	}
	AiObjectEnvironment &environment = *services_.objects;
	const int side = owner_.side();
	const bool own_soldier = equipment->is_of_type(InformationType::Soldier);
	const float own_radius3 = (equipment->physical() != nullptr ? equipment->physical()->radius() : 0.0f) * 3.0f;
	std::array<const AiObject *, 3> ignore{
		equipment->ai_object() != nullptr ? equipment->ai_object()->primary_object() : nullptr, nullptr, nullptr
	};
	const Vec3 eye{ camera.trans.x, camera.trans.y - 0.1f, camera.trans.z };
	const TimedList::iterator stop = cursor_;
	bool stop_valid = true;
	double elapsed = 0.0;
	// STAND-IN: a pass senses each record at most once, where the pin runs until its start record comes round again
	// or its wall-clock slice is spent. Settle: BF2's sensing budget per bot.
	size_t budget = seen_.size();
	do {
		if (cursor_ == seen_.end()) {
			cursor_ = seen_.begin();
		}
		const TimedList::iterator current = cursor_++;
		SensedObject *const object = current->second;
		const uint32_t handle = object->handle;
		Information *const known = information(handle);
		const bool drop = known == nullptr || known->ai_object() == nullptr || !known->is_root_object() ||
				known->side() == side || known->side() == 0 ||
				(known->physical() != nullptr && known->physical()->health() <= 0.0f);
		bool forget = false;
		if (!drop) {
			AiObject *const target = known->ai_object();
			const bool primary = known->is_primary();
			const bool soldier = known->is_of_type(InformationType::Soldier);
			const float radius = target->bounding_radius();
			const float dist_sq = distance_sq(target->position(), eye);
			bool in_view = false;
			if (primary || soldier) {
				in_view = true;
				if (5.0 < t - object->last_attack_time) {
					const float close = radius + radius + own_radius3;
					if (!own_soldier || close * close < dist_sq) {
						if (!frustum_.inside(target->position(), radius) ||
								(known->unit() != nullptr && known->unit()->cull_distance_sqr() < dist_sq)) {
							in_view = false;
						}
					}
				}
			}
			const bool consider = in_view || (vehicle_sight(*equipment) && is_close_and_in_front(*equipment, target));
			bool visible = consider;
			Vec3 point{};
			Vec3 sense{};
			const bool active_bot = services_.world != nullptr && services_.world->is_active_bot(*target);
			uint32_t part = UINT32_MAX;
			bool hit = false;
			if (consider) {
				ignore[1] = target;
				if (IPIUnit *const unit = known->unit()) {
					if (!soldier) {
						if (unit->has_exposed_soldier()) {
							if (Information *const occupier = information(unit->occupier(side))) {
								ignore[2] = occupier->ai_object();
							}
						}
					} else if (Information *const occupied = information(unit->occupied_object(side))) {
						if (occupied->unit() != nullptr && occupied->unit()->has_exposed_soldier()) {
							ignore[2] = occupied->ai_object();
						}
					}
				}
				const std::span<const AiObject *const> ignore_span(ignore.data(), ignore.size());
				const SoldierPose pose = equipment->soldier_pose();
				const int requested = owner_.requested_soldier_pose();
				if (soldier) {
					if (!active_bot) {
						visible = false;
					} else {
						soldier_centre(point, sense, *known);
						visible = !environment.collide_line_with_world(
								eye, point, ignore_span, active_bot, 0.75f, true, hit);
						if (visible && int(pose) != requested && pose != SoldierPose::Swimming &&
								owner_.firing_target() == handle) {
							probe_pose(owner_, environment, eye, point, ignore_span, active_bot, 0.75f, pose, requested,
									handle);
						}
					}
				} else {
					sense = {};
					point = target->position();
					visible =
							!environment.collide_line_with_world(eye, point, ignore_span, active_bot, 0.75f, true, hit);
				}
				if (!visible && !active_bot) {
					if (!soldier) {
						sense = object->seen_position;
						point = transform_point(target->transformation(), sense);
						visible =
								!environment.collide_line_with_world(eye, point, ignore_span, false, 0.75f, true, hit);
					} else {
						const bool sensed =
								environment.soldier_sense_position(point, sense, *target, object->seen_part);
						part = object->seen_part;
						if (sensed) {
							visible = !environment.collide_line_with_world(
									eye, point, ignore_span, false, 0.75f, true, hit);
							if (visible && int(pose) != requested && owner_.firing_target() == handle) {
								probe_pose(owner_, environment, eye, point, ignore_span, false, 0.8f, pose, requested,
										handle);
							}
						}
					}
				}
				if (!visible && !active_bot) {
					if (soldier) {
						environment.pick_soldier_random_sense_position(point, sense, *target, part);
						object->seen_part = part;
					} else {
						environment.pick_random_sense_position(point, sense, eye, *target);
					}
					visible = !environment.collide_line_with_world(eye, point, ignore_span, false, 0.75f, true, hit);
					if (visible && requested != int(pose) && owner_.firing_target() == handle) {
						probe_pose(owner_, environment, eye, point, ignore_span, false, 0.8f, pose, requested, handle);
					}
				}
			}
			if (visible) {
				known->set_time(tick());
				if ((object->flags & kSenseIndirect) != 0) {
					if (!object->has_contact) {
						known->add_contact();
						object->has_contact = true;
					}
					object->flags &= ~uint32_t(kSenseIndirect);
				}
				object->last_position = point;
				object->last_position_time = t;
				object->last_seen_position = point;
				object->last_seen_time = t;
				object->seen_position = sense;
				if (!hit) {
					object->set(kSenseFlag40);
				} else {
					object->flags &= ~uint32_t(kSenseFlag40);
				}
				Information *self = equipment;
				if (!equipment->is_primary()) {
					self = information(equipment->primary_object(side));
				}
				if (self != nullptr) {
					tell_riders(*self, handle, object->seen_position, part, *known, hit, false);
				}
			} else if ((object->flags & kSenseIndirect) == 0) {
				object->set(kSenseIndirect);
				object->first_seen_time = t;
			} else {
				const double unseen = t - object->first_seen_time;
				if (2.0 < unseen && object->has_contact) {
					object->has_contact = false;
					known->remove_contact();
					int iterator = -1;
					for (Information *secondary = information(known->first_secondary_object(iterator, side));
							secondary != nullptr; secondary = information(known->secondary_object(iterator, side))) {
						secondary->remove_contact();
					}
				}
				const IPIArmament *const armament = equipment->armament();
				const bool can_engage = armament != nullptr && known->is_of_type(InformationType::Air) &&
						0 < armament->is_anti_aircraft();
				if (60.0 < unseen || !primary || (equipment->mobile() == nullptr && 5.0 < unseen) ||
						(can_engage && 5.0 < unseen) || (owner_.going_for_flag() && 5.0 < unseen)) {
					forget = true;
				}
			}
		}
		if (drop || forget) {
			if (current == stop) {
				stop_valid = false;
			}
			seen_.erase(current);
			seen_index_.erase(handle);
			drop_seen(object);
		} else {
			current->first = t;
			seen_.splice(seen_.end(), seen_, current);
			seen_index_[handle] = std::prev(seen_.end());
		}
		elapsed = update_time() - start;
		--budget;
	} while ((!stop_valid || cursor_ != stop) && elapsed < p_slice && !seen_.empty() && budget > 0);
}

}
