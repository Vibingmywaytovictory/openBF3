// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.h and SquadCoordinator.cpp @c47317b (10 s, 60 s and 20 s)
#pragma once

#include "bf3/ai/squad/squad_formation.h"
#include "bf3/ai/squad/squad_member.h"
#include "bf3/ai/squad/squad_world.h"

#include <array>
#include <list>
#include <memory>
#include <vector>

namespace bf3::ai {

enum class SquadOrder : int { Attack = 0, Defend = 1, Move = 2, None = 4 };

enum class SquadMissionStatus : int { None = 0, Issued = 1, Accepted = 2 };

inline constexpr sim::Tick kSquadFireRecordTicks = sim::seconds_to_ticks(10.0f);
inline constexpr sim::Tick kSquadRepairRequestTicks = sim::seconds_to_ticks(60.0f);
inline constexpr sim::Tick kSquadNeedOrdersTicks = sim::seconds_to_ticks(20.0f);

struct SquadMissionRequest {
	const SquadArea *area = nullptr;
	Vec3 position{};
	SquadOrder order = SquadOrder::None;
	sim::Tick tick = 0;
	bool commander = false;
};

class SquadCoordinator {
public:
	struct SquadMemberFire {
		sim::Tick expires = 0;
		Vec3 direction{};
		Vec3 repath_direction{};
		int player_id = -1;
		Vec3 latest_position{};
		Vec3 position{};
		uint32_t target = kNoHandle;
	};

	SquadCoordinator(const SquadServices &p_services, int p_side, int p_squad_index);
	SquadCoordinator(const SquadCoordinator &) = delete;
	SquadCoordinator &operator=(const SquadCoordinator &) = delete;

	void update(sim::Tick p_tick);
	void update_squad_position();
	void update_shots_fired();
	void update_repair_request(sim::Tick p_tick);
	void update_need_orders_message(sim::Tick p_tick);
	void update_incoming_messages();
	bool is_squad_taking_flag() const;
	void update_squad_paths();
	int side() const { return side_; }
	SquadMissionStatus mission_status() const { return mission_status_; }
	SquadOrder order() const { return order_; }
	bool in_defend_window() const { return defend_window_; }
	bool is_squad_assigned_to_area(int p_area_index) const;
	bool is_squad_close_to_non_owned_target() const;
	int strategic_strength(int p_type) const;
	void squad_position(Vec3 &r_position) const { r_position = squad_position_; }
	SquadMember *squad_leader() const;
	int number_of_squad_members() const { return int(members_.size()); }
	int squad_id() const { return squad_index_; }
	bool squad_has_position() const;
	SquadFormation &formation() { return *formation_; }
	const SquadFormation &formation() const { return *formation_; }
	const Vec3 &squad_goto_position() const { return goto_position_; }
	const Vec3 &squad_leader_goto_position() const { return leader_goto_position_; }
	bool roger_that_position_message() const { return roger_that_position_message_; }
	void set_roger_that_position_message(bool p_roger) { roger_that_position_message_ = p_roger; }
	void request_squad_leader_mission(const Vec3 &p_position);
	void request_mission(SquadOrder p_order, const Vec3 &p_position, const SquadArea *p_target);
	SquadMissionRequest mission_request() const;
	bool accept_mission(SquadMember &r_member);
	bool random_valid_position(const SquadMember &p_member, Vec3 &r_position, float p_radius);
	SquadOrder requested_order() const { return request_order_; }
	const Vec3 &requested_position() const { return request_position_; }
	void add_squad_member(SquadPlayer &r_player);
	bool remove_squad_member(int p_player_id);
	void update_squad_leader();
	void un_assign_squad();
	void assign_squad(const SquadArea *p_area, const Vec3 &p_goto, SquadOrder p_order, SquadMissionStatus p_status);
	SquadMember *squad_member(int p_index) const { return members_[size_t(p_index)].get(); }
	SquadMember *squad_member(int p_player_id, int &r_index) const;
	bool has_member_with_kit(int p_kit) const;
	bool is_squad_assigned_to_any_area() const { return area_ != nullptr; }
	const SquadArea *squad_strategic_area_assignment() const { return area_; }
	void reset_need_order_message_timer(sim::Tick p_tick) { need_order_message_tick_ = p_tick; }
	sim::Tick need_order_message_tick() const { return need_order_message_tick_; }
	sim::Tick last_update() const { return now_; }
	void shots_fired(int p_player_id, const Vec3 &p_direction);
	void shots_fired(int p_player_id, uint32_t p_target);
	SquadMember *closest_firing_member(const SquadMember &p_member, float &r_distance_sq) const;
	Vec3 firing_dir(const SquadMember &p_member) const;
	void reset(sim::Tick p_tick);
	bool any_firing() const { return !fires_.empty(); }
	bool is_firing(int p_player_id) const;
	bool is_same_mission(SquadOrder p_order, const Vec3 &p_position) const;
	bool is_same_request(SquadOrder p_order, const Vec3 &p_position) const;
	SquadMember *bot_in_squad() const;
	bool squad_has_human_player() const;
	bool is_squad_available() const { return mission_status_ == SquadMissionStatus::None; }
	bool is_squad_requested_to_area(int p_area_index) const;
	void squad_ignore_list(std::vector<AiObject *> &r_ignore) const;
	bool is_any_squad_member_responding_to_request(uint32_t p_handle, int p_action) const;
	void remove_all();
	void remove_squad_member_fire(const SquadMember &p_member);
	const std::list<SquadMemberFire> &fire_records() const { return fires_; }
	void request_repair(const Vec3 &p_position, sim::Tick p_tick);
	void confirm_repair_request() { repair_confirmed_ = repair_requested_; }
	bool is_repair_requested() const { return repair_requested_; }
	bool have_confirmed_repair_request() const { return repair_confirmed_; }
	const Vec3 &repair_request_position() const { return repair_position_; }
	const SquadServices &services() const { return services_; }
	void update_squad_maneuver();
	int choose_squad_maneuver();
	void squad_maneuver_alternate_fire();
	void squad_maneuver_static_flank();
	void squad_maneuver_dynamic_flank();
	bool can_see_pos(const Vec3 &p_from, const Vec3 &p_to) const;
	void flanking_coords(std::vector<Vec3> &r_coords) const { r_coords.assign(flank_.begin(), flank_.end()); }
	bool have_flanking_coords() const { return flanked_; }
	bool random_valid_flank_pos(const SquadMember &p_member, float p_radius, Vec3 &r_position);
	bool is_pos_on_water(const SquadMember &p_member, const Vec3 &p_position) const;
	bool squad_mission_target_pos(Vec3 &r_position) const;
	int squad_maneuver() const { return maneuver_; }

private:
	void allow_all_bots_fire();

	void on_leader_changed();
	bool defend_window_now() const;
	void set_defend_window(bool p_window);

	SquadServices services_;
	std::vector<std::unique_ptr<SquadMember>> members_;
	std::list<SquadMemberFire> fires_;
	int squad_index_ = 0;
	int side_ = 0;
	const SquadArea *area_ = nullptr;
	Vec3 goto_position_{};
	SquadOrder order_ = SquadOrder::None;
	int leader_index_ = -1;
	std::unique_ptr<SquadFormation> formation_;
	Vec3 squad_position_{};
	SquadMissionStatus mission_status_ = SquadMissionStatus::None;
	bool defend_window_ = false;
	sim::Tick now_ = 0;
	bool repair_requested_ = false;
	Vec3 repair_position_{};
	sim::Tick repair_deadline_ = 0;
	bool repair_confirmed_ = false;
	sim::Tick need_order_message_tick_ = 0;
	Vec3 leader_goto_position_{};
	bool roger_that_position_message_ = false;
	Vec3 request_position_{};
	SquadOrder request_order_ = SquadOrder::None;
	sim::Tick request_tick_ = 0;
	bool request_commander_ = false;
	const SquadArea *requested_area_ = nullptr;
	bool accepted_commander_ = false;
	int maneuver_ = 0;
	int fire_phase_ = 0;
	double fire_switch_time_ = 0.0;
	bool flanked_ = false;
	bool flank_tried_ = false;
	std::array<Vec3, 2> flank_{};
};

}
