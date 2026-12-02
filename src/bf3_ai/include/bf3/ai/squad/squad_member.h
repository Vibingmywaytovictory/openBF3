// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.h and SquadMember.cpp @c47317b (formation distance 900, 30 m
// squared)
#pragma once

#include "bf3/ai/bot/waypoints.h"
#include "bf3/ai/squad/squad_world.h"

#include <memory>

namespace bf3::ai {

class Information;
class SquadCoordinator;

class SquadMember {
public:
	SquadMember(SquadCoordinator &r_squad, SquadPlayer &r_player, SquadBot *p_bot, int p_squad_index, int p_side,
			int p_member_index);
	~SquadMember();
	SquadMember(const SquadMember &) = delete;
	SquadMember &operator=(const SquadMember &) = delete;

	SquadPlayer &player() const { return *player_; }
	SquadCoordinator &squad() const { return *squad_; }
	int player_id() const { return player_id_; }
	bool is_bot() const { return bot_ != nullptr; }
	SquadBot *bot() const { return bot_; }
	int member_index() const { return member_index_; }
	void set_member_index(int p_index) { member_index_ = p_index; }
	void detach_bot();
	int squad_index() const { return squad_index_; }
	int side() const { return side_; }
	void set_is_squad_leader(bool p_leader) { is_squad_leader_ = p_leader; }
	bool is_squad_leader() const { return is_squad_leader_; }
	bool is_moving() const { return moved_; }
	void set_have_path(bool p_have_path);
	bool have_path() const { return have_path_; }
	float formation_distance_sq() const { return formation_distance_sq_; }
	const SquadGoal &goal() const { return goal_; }
	const WaypointList *waypoints() const { return waypoints_.get(); }
	const WaypointList *slot_waypoints() const { return slot_waypoints_.get(); }
	const Vec3 &ordered_goal() const { return ordered_; }
	bool is_avoiding_artillery() const { return avoiding_artillery_; }
	void set_is_idle(bool p_idle) { idle_ = p_idle; }
	bool is_idle() const { return idle_; }
	void set_force_path_update(bool p_force) { force_path_ = p_force; }
	bool force_path_update() const { return force_path_; }
	bool position_valid() const { return position_valid_; }
	float estimated_arrival() const { return estimated_arrival_; }
	bool is_at_formation_slot() const { return at_slot_; }
	float max_speed() const { return max_speed_; }
	void reset();
	void set_current_request_action(int p_action, uint32_t p_handle) {
		request_action_ = p_action;
		request_handle_ = p_handle;
	}
	void clear_request_action() { set_current_request_action(0, kNoHandle); }
	void current_request_action(int &r_action, uint32_t &r_handle) const {
		r_action = request_action_;
		r_handle = request_handle_;
	}
	bool is_same_request(uint32_t p_handle, int p_action) const {
		return request_handle_ == p_handle && request_action_ == p_action;
	}
	void remove_request() { clear_request_action(); }

	void update(sim::Tick p_tick);
	void update_formation_status();
	void squad_member_killed();
	bool position(Vec3 &r_position) const;
	bool is_close_to_non_owned_target() const;
	bool is_close_to_non_owned_target(float p_other_distance_sq, float p_status_one_distance_sq) const;
	bool can_damage_target(uint32_t p_target) const;
	bool is_taking_flag() const;
	bool is_allowed_in_formation() const;
	void update_member_pos();
	bool is_mobile() const;
	void move_with_formation();
	void move_to_slot_pos(const Vec3 &p_position, const SquadMember &p_dimensions);
	void move_to_assist_squad_member(const SquadMember &p_member, const Vec3 &p_position);
	Vec3 random_assist_pos(const SquadMember &p_member, const Vec3 &p_position, const Vec3 &p_direction) const;
	SquadMember *assist_firing_squad_member(Vec3 &r_position);
	const SquadMember *assist_member() const { return assist_member_; }
	void move_without_formation();
	float vehicle_radius() const;
	bool avoid_artillery(const Vec3 &p_position, int p_side);
	bool valid_position(const Vec3 &p_position) const;
	void switch_to_primary_weapon();
	bool is_of_type(InformationType p_type) const;
	const Information *object_information() const;

private:
	void hand_goal(const SquadGoal &p_goal);
	void move_to_goal_pos();
	bool valid_sa_pos(Vec3 &r_position) const;
	bool valid_sa_pos(const SquadArea &p_area, Vec3 &r_position) const;
	void follow_idle_plan();
	bool follow_squad_leader();
	void fly_to(const Vec3 &p_goal);
	void acknowledge_position(int p_message);
	bool set_waypoints(const SquadOrderGoals &p_goals, float p_radius);
	void lay(std::unique_ptr<WaypointList> &r_record, std::unique_ptr<WaypointList> p_list);
	WaypointList *followed_waypoints() const;
	WaypointBot waypoint_bot() const;
	float waypoint_urgency();
	Vec3 waypoint_goal(const Vec3 &p_fallback);

	int squad_index_ = 0;
	int member_index_ = 0;
	bool is_squad_leader_ = false;
	int player_id_ = -1;
	SquadPlayer *player_ = nullptr;
	SquadBot *bot_ = nullptr;
	SquadCoordinator *squad_ = nullptr;
	int side_ = 0;
	sim::Tick path_check_tick_ = 0;
	float estimated_arrival_ = 1.0f;
	float max_speed_ = 0.0f;
	bool at_slot_ = false;
	const SquadMember *assist_member_ = nullptr;
	bool have_path_ = false;
	Vec3 position_{};
	bool position_valid_ = false;
	float formation_distance_sq_ = 900.0f;
	bool moved_ = false;
	Vec3 path_goal_{};
	SquadGoal goal_;
	Vec3 ordered_{};
	std::unique_ptr<WaypointList> waypoints_;
	int waypoints_area_ = -1;
	std::unique_ptr<WaypointList> slot_waypoints_;
	bool avoiding_artillery_ = false;
	bool idle_ = false;
	bool idle_plan_ = false;
	bool force_path_ = false;
	int request_action_ = 0;
	uint32_t request_handle_ = kNoHandle;
	Vec3 flee_{};
};

}
