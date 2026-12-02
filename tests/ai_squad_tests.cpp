#include <doctest/doctest.h>

#include "ai_bot_fake.h"
#include "ai_knowledge_fakes.h"
#include "bf3/ai/behaviour/curves.h"
#include "bf3/ai/bot/communication_agent.h"
#include "bf3/ai/commander/commander.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/information_grid.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/main/ai_settings.h"
#include "bf3/ai/main/bot.h"
#include "bf3/ai/main/event_courier.h"
#include "bf3/ai/path/cluster_graph.h"
#include "bf3/ai/path/map_properties.h"
#include "bf3/ai/squad/squad_manager.h"
#include "bf3/ai/strategic/bot_spawner.h"
#include "bf3/ai/strategic/sai.h"
#include "bf3/ai/strategic/strategy.h"
#include "bf3/ai/vehicle/aerial_height_map.h"
#include "bf3/ai/vehicle/landing_zone_manager.h"
#include "bf3/ai/vehicle/vehicle_occupancy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace bf3;
using namespace bf3::ai;

namespace {

struct Soldier final : AiObject, AiObjectMobile, AiObjectPhysical, AiObjectUnit {
	std::string label = "soldier";
	Vec3 where{};
	Vec3 velocity{};
	Vec3 spin{};
	Transform transform;
	float top_speed = 7.0f;
	float reach = 0.4f;
	int team = 1;
	bool with_unit = false;
	bool occupied = false;
	bool primary = true;
	bool bare = false;
	Soldier *owner = nullptr;
	std::vector<Soldier *> seats;
	int battle[kBattleStrengthCount] = {};
	int strategic[kStrategicStrengthCount] = { 4, 8 };
	int strength_class = 0;
	float hp = 100.0f;
	int kit = 0;
	int occupant = -1;
	std::map<int, uint32_t> handles;

	const std::string &name() const override { return label; }
	const std::string &ai_name() const override { return label; }
	const std::string &object_type_name() const override { return label; }
	AiObjectArmament *armament() const override { return nullptr; }
	AiObjectCover *cover() const override { return nullptr; }
	AiObjectMobile *mobile() const override { return bare ? nullptr : const_cast<Soldier *>(this); }
	AiObjectPhysical *physical() const override { return bare ? nullptr : const_cast<Soldier *>(this); }
	AiObjectUnit *unit() const override { return with_unit ? const_cast<Soldier *>(this) : nullptr; }
	uint32_t information(int p_side) const override {
		const auto found = handles.find(p_side);
		return found != handles.end() ? found->second : kNoHandle;
	}
	const Vec3 &position() const override { return where; }
	const Transform &transformation() const override { return transform; }
	uint32_t object_id() const override { return 1; }
	SoldierPose soldier_pose() const override { return SoldierPose::Standing; }
	int kit_type() const override { return kit; }
	bool is_primary() const override { return primary; }
	AiObject *primary_object() const override { return owner; }
	AiObject *secondary_object(int &r_iterator) const override {
		++r_iterator;
		return size_t(r_iterator) < seats.size() ? seats[size_t(r_iterator)] : nullptr;
	}
	AiObject *first_secondary_object(int &r_iterator) const override {
		r_iterator = 0;
		return seats.empty() ? nullptr : seats[0];
	}
	int first_secondary_object_iterator() const override { return -1; }
	int side() const override { return team; }
	bool object_spawner_holding() const override { return false; }
	AiObject *object_spawner() const override { return nullptr; }
	bool is_root_object() const override { return true; }
	int player_id() const override { return 0; }

	const Vec3 &speed() const override { return velocity; }
	const Vec3 &rotational_speed() const override { return spin; }
	int vehicle_number() const override { return 0; }
	float max_speed() const override { return top_speed; }
	float turn_radius() const override { return 0.0f; }
	float drag() const override { return 0.0f; }
	float cover_search_radius() const override { return 20.0f; }
	bool is_turnable() const override { return true; }
	float sound_sphere_radius() const override { return 10.0f; }
	float sound_sphere_radius_min() const override { return 5.0f; }
	float sound_sphere_radius_max() const override { return 30.0f; }
	float hearing_probability_max() const override { return 1.0f; }
	float hearing_probability_min() const override { return 0.0f; }
	float avoid_collision_look_ahead() const override { return 2.0f; }
	AiObject *sector() const override { return nullptr; }
	int last_passed_portal() const override { return -1; }
	float sprint_stamina() const override { return 1.0f; }

	float health() const override { return hp; }
	float max_health() const override { return 100.0f; }
	float mass() const override { return 80.0f; }
	float volume() const override { return 0.1f; }
	float armour(const Vec3 &) const override { return 1.0f; }
	float best_armour() const override { return 1.0f; }
	float radius() const override { return reach; }
	Vec3 sphere_local_offset() const override { return {}; }
	float smallest_radius() const override { return reach; }
	void sub_spheres_2d(std::vector<Vec2> &) const override {}
	int strength_type() const override { return strength_class; }
	bool is_touching_terrain(Vec3 &) const override { return true; }
	bool is_in_air() const override { return false; }
	bool is_in_water() const override { return false; }
	int material() const override { return 1; }
	float man_down_time_left() const override { return 0.0f; }
	float max_man_down_time() const override { return 10.0f; }
	bool man_down() const override { return false; }

	int max_ammo() const override { return 0; }
	const int *battle_strengths() const override { return battle; }
	const int *strategic_strengths() const override { return strategic; }
	int equipment_type() const override { return 0; }
	bool use_no_pathfinding_to_get_to_object() const override { return false; }
	bool has_exposed_soldier() const override { return false; }
	bool always_target_soldier() const override { return false; }
	bool is_occupied() const override { return occupied; }
	float cull_distance() const override { return 100.0f; }
	float cull_distance_sqr() const override { return 10000.0f; }
	float entry_radius() const override { return 1.0f; }
	AiObject *occupier() const override { return nullptr; }
	AiObject *occupied_object() const override { return nullptr; }
	sim::Tick last_player_possession_tick() const override { return 0; }
	int team_lock() const override { return 0; }
	bool must_borrow_armament(const AiObject *) const override { return false; }
	int occupying_player_id() const override { return occupant; }
	void set_missile_lock_status(int) override {}
	int missile_lock_status() const override { return 0; }
	const Vec3 &entry_position_of_non_mobile() const override { return where; }
};

struct Knowledge {
	InformationManager information;
	InformationFactory factory{ make() };

	KnowledgeContext make() {
		KnowledgeContext context;
		context.information = &information;
		return context;
	}

	uint32_t record(Soldier &r_object, int p_side, uint32_t p_types = 1u) {
		const uint32_t handle = factory.request_information_real(kNoHandle, &r_object, p_types, 0.5f, 0, 30);
		r_object.handles[p_side] = handle;
		factory.request_information_plug_in(handle, PlugInRequest::Physical, true);
		factory.request_information_plug_in(handle, PlugInRequest::Mobile, true);
		if (r_object.with_unit) {
			factory.request_information_plug_in(handle, PlugInRequest::Unit, true);
		}
		return handle;
	}
};

struct Player final : SquadPlayer {
	int player_id = 0;
	bool ai = true;
	bool alive = true;
	bool down = false;
	int team = 1;
	int kit = 0;
	Soldier body;
	Soldier *seat = nullptr;
	float seat_radius = 0.0f;
	int id() const override { return player_id; }
	bool is_ai() const override { return ai; }
	bool is_alive() const override { return alive; }
	bool is_man_down() const override { return down; }
	int side() const override { return team; }
	int spawn_group() const override { return 0; }
	int spawn_kit() const override { return kit; }
	AiObject *soldier() const override { return const_cast<Soldier *>(&body); }
	AiObject *current_vehicle() const override {
		return !alive ? nullptr : seat != nullptr ? static_cast<AiObject *>(seat) : const_cast<Soldier *>(&body);
	}
	float seated_vehicle_radius() const override { return seat != nullptr ? seat_radius : 0.0f; }
};

struct AllVoices final : RadioVoices {
	bool settings(int p_type, RadioMessageSettings &r_settings) const override {
		r_settings = RadioMessageSettings{ p_type, 1.0f, 30.0f, 0.0f };
		return true;
	}
};

struct RadioLog final : RadioComm {
	std::vector<std::pair<int, RadioMessage>> sent;
	void send_radio_message(int p_sender, int, const RadioMessage &p_message) override {
		sent.emplace_back(p_sender, p_message);
	}
};

struct FakeBot final : SquadBot {
	SquadMember *member = nullptr;
	int squad = 0;
	SquadGoal goal;
	int goals = 0;
	std::function<bool(int)> on_join;
	std::unique_ptr<CommunicationAgent> radio;
	uint32_t equipment = kNoHandle;
	bool firing = false;
	uint32_t target = kNoHandle;
	std::vector<std::pair<int, float>> inputs;
	CommunicationAgent *communication() const override { return radio.get(); }
	uint32_t squad_firing_target() const override { return target; }
	bool allow_fire = true;
	int holds = 0;
	void set_allow_fire(bool p_allow) override {
		allow_fire = p_allow;
		holds += p_allow ? 0 : 1;
	}
	uint32_t current_equipment() const override { return equipment; }
	bool is_firing() const override { return firing; }
	void set_input(int p_input, float p_value) override { inputs.emplace_back(p_input, p_value); }
	std::vector<uint32_t> seen;
	void seen_object(uint32_t p_handle, const Vec3 &, uint32_t, Information &) override { seen.push_back(p_handle); }
	void set_squad_member(SquadMember *p_member) override { member = p_member; }
	bool join_squad(int p_squad) override {
		squad = p_squad;
		return on_join(p_squad);
	}
	void set_squad_goal(const SquadGoal &p_goal) override {
		goal = p_goal;
		++goals;
	}
	WaypointList *list = nullptr;
	bool keeps_list = false;
	void set_waypoints(WaypointList *p_list) override { list = p_list; }
	WaypointList *waypoints() const override { return keeps_list ? list : nullptr; }
};

struct World final : SquadWorld, SquadService, SquadStrategy {
	int squads = 5;
	int members = 4;
	sim::Tick tick = 100;
	std::map<int, std::unique_ptr<Player>> players;
	std::map<int, std::unique_ptr<FakeBot>> bots;
	std::map<int, std::vector<int>> rosters;
	mutable int roster_reads = 0;
	bool commander = false;
	float invalid_x = 1.0e9f;

	Player &add(int p_id, bool p_ai, Vec3 p_where) {
		auto player = std::make_unique<Player>();
		player->player_id = p_id;
		player->ai = p_ai;
		player->body.where = p_where;
		Player &added = *player;
		players[p_id] = std::move(player);
		if (p_ai) {
			auto bot = std::make_unique<FakeBot>();
			bot->on_join = [this, &added](int p_squad) { return join_squad(p_squad, added); };
			bots[p_id] = std::move(bot);
		}
		return added;
	}

	int max_number_of_squads() const override { return squads; }
	int max_number_of_squad_members() const override { return members; }
	sim::Tick game_tick() const override { return tick; }
	SquadPlayer *player(int p_id) const override {
		const auto found = players.find(p_id);
		return found != players.end() ? found->second.get() : nullptr;
	}
	std::vector<SquadPlayer *> all_players() const override {
		++roster_reads;
		std::vector<SquadPlayer *> out;
		for (const auto &[id, player] : players) {
			out.push_back(player.get());
		}
		return out;
	}
	SquadBot *bot_from_player_id(int p_id) const override {
		const auto found = bots.find(p_id);
		return found != bots.end() ? found->second.get() : nullptr;
	}
	bool is_valid_position(const Vec3 &p_position) const override { return p_position.x < invalid_x; }

	static int roster_key(int p_squad, const SquadPlayer &p_player) {
		return p_squad + (p_player.side() == 2 ? 100 : 0);
	}
	bool join_squad(int p_squad, const SquadPlayer &p_player) override {
		rosters[roster_key(p_squad, p_player)].push_back(p_player.id());
		return true;
	}
	bool exit_squad(int p_squad, const SquadPlayer &p_player) override {
		std::vector<int> &roster = rosters[roster_key(p_squad, p_player)];
		roster.erase(std::remove(roster.begin(), roster.end(), p_player.id()), roster.end());
		return true;
	}
	bool is_squad_leader(int p_squad, const SquadPlayer &p_player) const override {
		const auto found = rosters.find(roster_key(p_squad, p_player));
		return found != rosters.end() && !found->second.empty() && found->second.front() == p_player.id();
	}
	void request_new_commander_order(int, const SquadPlayer &) override {}
	int accepted_orders = 0;
	int declined_orders = 0;
	int declined_commander_orders = 0;
	std::vector<int> issued_orders;
	void accept_squad_order(int, const SquadPlayer &) override { ++accepted_orders; }
	void decline_squad_order(int, const SquadPlayer &) override { ++declined_orders; }
	void issue_squad_order(int, int, int p_order, const Vec3 &) override { issued_orders.push_back(p_order); }
	void decline_commander_order(int, int, const SquadPlayer &) override { ++declined_commander_orders; }
	std::vector<std::tuple<int, int, int>> commander_messages;
	void send_commander_message(int p_side, int p_squad, int p_type) override {
		commander_messages.emplace_back(p_side, p_squad, p_type);
	}

	bool is_player_commander(int) const override { return commander; }
	bool own_all_takeable_control_points(int) const override { return false; }
	bool have_any_owned_and_takeable_control_points(int) const override { return enemy_takeable; }
	int bot_current_area(int, int) const override { return current_area; }
	const SquadArea *closest_area(const Vec3 &, int) const override { return closest; }
	float terrain_altitude(float, float) const override { return ground; }
	float ground = 0.0f;
	bool blocked = false;
	int material = -1;
	bool collide_line_with_world(const Vec3 &, const Vec3 &, const std::vector<AiObject *> &) const override {
		return blocked;
	}
	int navigation_material(const Vec3 &, int) const override { return material; }
	bool squad_order_position(int, int, Vec3 &r_position) const override {
		r_position = order_at;
		return true;
	}
	std::string mode;
	std::string_view game_mode() const override { return mode; }
	bool enemy_takeable = false;
	int current_area = -1;
	const SquadArea *closest = nullptr;
	Vec3 order_at{};

	SquadServices services() {
		SquadServices out;
		out.world = this;
		out.squads = this;
		out.strategy = this;
		return out;
	}
};

struct Area final : SquadArea {
	int area_index = 3;
	int owner_status = 1;
	int index() const override { return area_index; }
	int status(int) const override { return owner_status; }
	bool is_takeable() const override { return true; }
	bool control_point(Vec3 &r_position, float &r_radius) const override {
		r_position = { 50.0f, 0.0f, 50.0f };
		r_radius = 10.0f;
		return true;
	}
};

struct PatrolArea final : SquadArea {
	int owner_status = 0;
	bool control = true;
	int index() const override { return 4; }
	int status(int) const override { return owner_status; }
	bool is_takeable() const override { return true; }
	bool control_point(Vec3 &r_position, float &r_radius) const override {
		r_position = { 50.0f, 0.0f, 50.0f };
		r_radius = 10.0f;
		return true;
	}
	Vec3 order_position(int) const override { return { 50.0f, 0.0f, 50.0f }; }
	bool is_control_point() const override { return control; }
	float size(int) const override { return 8.0f; }
	bool inside(const Vec3 &p_at) const override {
		return p_at.x >= 40.0f && p_at.x <= 60.0f && p_at.z >= 40.0f && p_at.z <= 60.0f;
	}
	bool order_goals(const SquadOrderRequest &p_request, AIRandom &r_random, SquadOrderGoals &r_goals,
			float &r_radius) const override {
		++orders;
		last_request = p_request;
		const Vec3 spot{ 40.0f + 16.0f * r_random.next_float(), 0.0f, 40.0f + 16.0f * r_random.next_float() };
		r_goals.emplace_back(spot, index());
		r_radius = size(p_request.side) * 0.25f + p_request.diameter;
		return true;
	}
	mutable int orders = 0;
	mutable SquadOrderRequest last_request;
};

struct Region final : SquadArea {
	Vec3 low{};
	Vec3 high{};
	Vec3 order{};
	Vec2 centre{};
	int owner = 0;
	int index() const override { return 6; }
	int status(int) const override { return owner; }
	Vec2 position(int) const override { return centre; }
	float height() const override { return 2.0f; }
	bool is_takeable() const override { return true; }
	bool control_point(Vec3 &, float &) const override { return false; }
	Vec3 order_position(int) const override { return order; }
	bool inside(const Vec3 &p_at) const override {
		return p_at.x >= low.x && p_at.x <= high.x && p_at.z >= low.z && p_at.z <= high.z;
	}
	std::vector<std::pair<Vec3, Vec3>> flanks;
	bool closest_flanking_positions(const Vec3 &, Vec3 &r_first, Vec3 &r_second) const override {
		if (flanks.empty()) {
			return false;
		}
		r_first = flanks.front().first;
		r_second = flanks.front().second;
		return true;
	}
};

struct PatrolWaypointAreas final : WaypointAreas {
	const PatrolArea *area = nullptr;
	bool exists(int p_area) const override { return p_area == area->index(); }
	bool owned(int p_area, int p_side) const override { return exists(p_area) && area->status(p_side) == 0; }
	bool inside(int, const Vec3 &p_position) const override { return area->inside(p_position); }
	float size(int, int p_side) const override { return area->size(p_side); }
	void randomize_position(int, int, float, Vec3 &) const override {}
};

void join_bots(World &r_world, SquadCoordinator &r_squad, std::initializer_list<int> p_ids, Vec3 p_where) {
	for (const int id : p_ids) {
		Player &player = r_world.add(id, true, p_where);
		r_world.join_squad(r_squad.squad_id() + 1, player);
		r_squad.add_squad_member(player);
		r_squad.update_squad_leader();
	}
}

struct Objective final : SpawnObjective {
	int area = 0;
	Vec2 where{};
	Vec2 middle{};
	float value = 1.0f;
	int index() const override { return area; }
	Vec2 position(int) const override { return where; }
	float strategic_value(int) const override { return value; }
	Vec2 centre() const override { return middle; }
};

struct HeldGroup final : SquadPlayer {
	const Player *inner = nullptr;
	int id() const override { return inner->id(); }
	bool is_ai() const override { return true; }
	bool is_alive() const override { return true; }
	bool is_man_down() const override { return false; }
	int side() const override { return 1; }
	int spawn_group() const override { return 4; }
	int spawn_kit() const override { return 0; }
	AiObject *soldier() const override { return inner->soldier(); }
	AiObject *current_vehicle() const override { return inner->current_vehicle(); }
};

struct Spawnee final : SpawnBot {
	uint32_t id = 0;
	int team = 1;
	const SquadPlayer *body = nullptr;
	const SquadMember *member = nullptr;
	int point = -1;
	int heading_to = -1;
	int target_area = -2;
	int target_group = -2;
	int target_kit = -2;
	uint32_t bot_id() const override { return id; }
	int side() const override { return team; }
	const SquadPlayer &player() const override { return *body; }
	int spawn_point() const override { return point; }
	const SquadMember *squad_member() const override { return member; }
	int spawn_to_strategic_area_id() const override { return heading_to; }
	void set_spawn_target(int p_group, int p_kit) override {
		target_group = p_group;
		target_kit = p_kit;
	}
	void set_spawn_target(int p_area, int p_group, int p_kit) override {
		target_area = p_area;
		target_group = p_group;
		target_kit = p_kit;
	}
};

struct SpawnField final : SpawnGame {
	std::vector<int> groups;
	std::map<int, Vec3> positions;
	std::map<int, int> control_points;
	std::vector<int> invalid;
	std::vector<int> kits = { 0, 1, 2, 3, 4, 5, 6 };
	std::map<int, const Objective *> objectives;
	std::vector<int> spawns_added;
	std::map<int, std::pair<int, int>> dead;
	std::map<uint32_t, const Spawnee *> roster;
	const AIInformationGrid *grid = nullptr;

	const std::vector<int> &spawn_point_list(int) const override { return groups; }
	Vec3 spawn_point_position(int p_group) const override { return positions.at(p_group); }
	bool is_eligible_spawnpoint(int, int p_group) const override { return positions.count(p_group) != 0; }
	int control_point_id(int p_group) const override {
		const auto found = control_points.find(p_group);
		return found != control_points.end() ? found->second : -1;
	}
	const std::vector<int> &kit_templates() const override { return kits; }
	bool is_valid_position(const Vec3 &p_position) const override {
		for (const int group : invalid) {
			if (positions.at(group) == p_position) {
				return false;
			}
		}
		return true;
	}
	const SpawnObjective *strategic_object(int p_id) const override {
		const auto found = objectives.find(p_id);
		return found != objectives.end() ? found->second : nullptr;
	}
	const SpawnObjective *closest_object(const Vec3 &p_position, int) const override {
		const SpawnObjective *best = nullptr;
		float nearest = 1.0e30f;
		for (const auto &[id, objective] : objectives) {
			const float dx = objective->where.x - p_position.x;
			const float dz = objective->where.y - p_position.z;
			if (dx * dx + dz * dz < nearest) {
				nearest = dx * dx + dz * dz;
				best = objective;
			}
		}
		return best;
	}
	void add_spawn_to_point(int, int p_group) override { spawns_added.push_back(p_group); }
	const std::map<int, std::pair<int, int>> &dead_bots(int) const override { return dead; }
	const SpawnBot *bot_from_id(uint32_t p_id) const override {
		const auto found = roster.find(p_id);
		return found != roster.end() ? found->second : nullptr;
	}
	const AIInformationGrid *information_grid(int) const override { return grid; }
};

}

TEST_SUITE("ai-squad") {
	TEST_CASE("SquadFormation: a line of 4 is 2-0-1-3 at 1 m, spread by the member radius, rotated by the forward") {
		World world;
		SquadCoordinator squad(world.services(), 0, 0);
		const SquadFormation &formation = squad.formation();
		REQUIRE(formation.max_members() == 4);
		CHECK(formation.direction().x == 1.0f);
		CHECK(formation.slot(1).offset.x == 1.0f);
		CHECK(formation.slot(1).reference_slot == 0);
		CHECK(formation.slot(2).offset.x == -1.0f);
		CHECK(formation.slot(2).reference_slot == 0);
		CHECK(formation.slot(3).offset.x == 1.0f);
		CHECK(formation.slot(3).reference_slot == 1);

		join_bots(world, squad, { 10, 11, 12, 13 }, { 10.0f, 0.0f, 20.0f });
		REQUIRE(squad.number_of_squad_members() == 4);
		REQUIRE(squad.squad_leader() != nullptr);
		CHECK(squad.squad_leader()->player_id() == 10);
		for (int slot = 0; slot < 4; ++slot) {
			CHECK(formation.slot(slot).occupied);
			CHECK(formation.slot(slot).member_index == slot);
		}
		for (const auto &[id, bot] : world.bots) {
			CHECK(bot->member != nullptr);
		}

		world.players[11]->body.where = { 11.0f, 0.0f, 20.0f };
		world.players[12]->body.where = { 9.0f, 0.0f, 20.0f };
		world.players[13]->body.where = { 12.0f, 0.0f, 20.0f };
		for (int i = 0; i < 3; ++i) {
			squad.update(++world.tick);
		}
		CHECK(formation.slot_zero_position().x == 10.0f);
		CHECK(formation.slot_position(1).x == doctest::Approx(11.0f));
		CHECK(formation.slot_position(2).x == doctest::Approx(9.0f));
		CHECK(formation.slot_position(3).x == doctest::Approx(12.0f));
		CHECK(formation.slot_position(3).z == doctest::Approx(20.0f));
		const FakeBot &follower = *world.bots[13];
		CHECK(follower.goal.kind == SquadGoalKind::Slot);
		CHECK(follower.goal.position.x == doctest::Approx(12.0f));
		const FakeBot &anchor = *world.bots[10];
		CHECK(anchor.goal.kind == SquadGoalKind::None);
		CHECK(anchor.goal.max_speed == doctest::Approx(0.9f * 7.0f));
		CHECK_FALSE(anchor.goal.wait_for_members);

		world.players[10]->body.velocity = { 3.0f, 0.0f, 0.0f };
		world.players[10]->body.where = { 10.1f, 0.0f, 20.0f };
		squad.update(world.tick);
		CHECK(formation.forward().x == doctest::Approx(1.0f));
		CHECK(formation.forward().y == doctest::Approx(0.0f));
		world.players[10]->body.velocity = {};
		for (int i = 0; i < 6; ++i) {
			squad.update(++world.tick);
		}
		CHECK(formation.slot_position(1).z == doctest::Approx(20.0f - 1.0f));
		CHECK(formation.slot_position(2).z == doctest::Approx(20.0f + 1.0f));
		CHECK(formation.slot_position(3).z == doctest::Approx(20.0f - 2.0f));

		SquadCoordinator wide(world.services(), 0, 1);
		world.join_squad(2, *world.players[11]);
		world.players[11]->body.reach = 1.5f;
		wide.add_squad_member(*world.players[11]);
		Player &second = world.add(14, true, { 10.0f, 0.0f, 20.0f });
		wide.add_squad_member(second);
		Player &third = world.add(15, true, { 10.0f, 0.0f, 20.0f });
		wide.add_squad_member(third);
		wide.formation().set_line_formation();
		CHECK(wide.formation().slot(0).offset.x == 0.0f);
		CHECK(wide.formation().slot(1).offset.x == doctest::Approx(1.0f));
		CHECK(wide.formation().slot(2).offset.x == doctest::Approx(-1.0f));
		CHECK(wide.formation().slot(0).member_index == 0);
		CHECK(wide.formation().slot(3).offset.x == doctest::Approx(1.0f));
		wide.formation().leave_formation(0);
		wide.formation().join_formation(0);
		REQUIRE(wide.formation().slot_of_member(0) == 2);
		wide.formation().set_line_formation();
		CHECK(wide.formation().slot(2).offset.x == doctest::Approx(-3.0f));
	}

	TEST_CASE(
			"SquadFormation: with trailing switched on, a moving anchor lays crumbs every 6 m and the followers trail "
			"them nearest first") {
		World world;
		SquadServices services = world.services();
		CHECK_FALSE(services.formation.trail_while_moving);
		services.formation.trail_while_moving = true;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1, 2, 3 }, { 0.0f, 0.0f, 0.0f });
		world.players[1]->body.where = { 1.0f, 0.0f, 0.0f };
		world.players[2]->body.where = { 1.0f, 0.0f, -3.0f };
		world.players[3]->body.where = { 1.0f, 0.0f, -1.0f };
		squad.update(++world.tick);
		squad.update(++world.tick);
		const SquadFormation &formation = squad.formation();
		CHECK_FALSE(formation.trailing());

		for (int step = 1; step <= 3; ++step) {
			world.players[1]->body.where = { 1.0f, 0.0f, 7.0f * float(step) };
			squad.update(++world.tick);
		}
		CHECK(formation.trailing());
		CHECK(formation.slot_target(0).first);
		CHECK(formation.slot_target(0).second.z == doctest::Approx(14.0f));
		CHECK(formation.slot_target(1).first);
		CHECK(formation.slot_target(1).second.z == doctest::Approx(7.0f));
		CHECK(formation.trailing_position().z == doctest::Approx(21.0f));
		world.players[1]->body.where[2] += 0.2f;
		squad.update(++world.tick);
		CHECK(formation.trailing_position().z == doctest::Approx(21.0f));

		const int slot_of_3 = formation.slot_of_member(2);
		const int slot_of_2 = formation.slot_of_member(1);
		REQUIRE(slot_of_3 > 0);
		REQUIRE(slot_of_2 > 0);
		CHECK(formation.slot(slot_of_3).trail_index == 0);
		CHECK(formation.slot(slot_of_2).trail_index == 1);
		CHECK(world.bots[3]->goal.kind == SquadGoalKind::Slot);
		CHECK(world.bots[3]->goal.position.z == doctest::Approx(14.0f));
		CHECK(world.bots[2]->goal.position.z == doctest::Approx(7.0f));

		squad.update(++world.tick);
		CHECK_FALSE(formation.trailing());
		CHECK_FALSE(formation.slot_target(0).first);
	}

	TEST_CASE("SquadManager: each coordinator is visited once per 2xN updates, sides alternating") {
		World world;
		world.squads = 4;
		SquadManager manager(world.services());
		REQUIRE(manager.coordinator_count(1) == 3);
		REQUIRE(manager.coordinator_count(2) == 3);
		std::vector<sim::Tick> visits;
		for (sim::Tick tick = 1; tick <= 6; ++tick) {
			manager.update(tick);
		}
		for (int side = 1; side <= 2; ++side) {
			for (int squad = 1; squad <= 3; ++squad) {
				visits.push_back(manager.coordinator(side, squad).last_update());
			}
		}
		CHECK(visits == std::vector<sim::Tick>{ 1, 3, 5, 2, 4, 6 });
		CHECK(world.roster_reads == 1);
		for (sim::Tick tick = 7; tick <= 12; ++tick) {
			manager.update(tick);
		}
		CHECK(manager.coordinator(1, 1).last_update() == 7);
		CHECK(manager.coordinator(2, 3).last_update() == 12);
		CHECK(world.roster_reads == 2);
	}

	TEST_CASE("SquadManager::addSquadMember (OpenBF2 @c47317b): joins fill the least-populated squad, a fourth join "
			  "moves the third member and the joiner to the empty next squad, a removal exits the game's squad and the "
			  "leader hands over") {
		World world;
		SquadManager manager(world.services());
		for (int id = 1; id <= 4; ++id) {
			world.add(id, true, { float(id), 0.0f, 0.0f });
			manager.add_squad_member(id, 1);
		}
		CHECK(manager.coordinator(1, 1).number_of_squad_members() == 2);
		CHECK(manager.coordinator(1, 2).number_of_squad_members() == 2);
		REQUIRE(manager.squad_from_player(3, 1) == &manager.coordinator(1, 2));
		CHECK(world.bots[3]->squad == 2);
		CHECK(world.bots[4]->squad == 2);
		CHECK(world.rosters[1] == std::vector<int>{ 1, 2 });
		CHECK(world.rosters[2] == std::vector<int>{ 3, 4 });
		CHECK(manager.squad_member(1, 1)->is_squad_leader());
		CHECK(manager.squad_member(3, 1)->is_squad_leader());

		world.add(20, false, { 0.0f, 0.0f, 0.0f });
		manager.player_joins_squad(20, 2, 1);
		manager.player_joins_squad(20, 2, 1);
		CHECK(manager.coordinator(1, 2).number_of_squad_members() == 3);
		world.join_squad(2, *world.players[20]);
		manager.player_joins_squad(20, 3, 1);
		CHECK(manager.coordinator(1, 3).number_of_squad_members() == 0);

		SquadCoordinator &first = manager.coordinator(1, 1);
		REQUIRE(first.squad_leader()->player_id() == 1);
		CHECK(manager.remove_squad_member(1, 1));
		CHECK(std::find(world.rosters[1].begin(), world.rosters[1].end(), 1) == world.rosters[1].end());
		CHECK(first.number_of_squad_members() == 1);
		REQUIRE(first.squad_leader() != nullptr);
		CHECK(first.squad_leader()->player_id() == 2);
		CHECK(first.squad_member(0)->member_index() == 0);
		CHECK(first.formation().slot_of_member(0) == 0);
		CHECK(world.bots[1]->member == nullptr);
		CHECK_FALSE(manager.remove_squad_member(1, 1));
	}

	TEST_CASE("SquadManager::addSquadMember (OpenBF2 @c47317b): GSGameMode gpm_coop, in any case, splits one short of "
			  "the maximum; any other mode at 3") {
		const std::pair<const char *, bool> modes[] = { { "gpm_coop", true }, { "GPM_Coop", true },
			{ "ConquestLarge0", false }, { "", false } };
		for (const auto &[mode, coop] : modes) {
			CAPTURE(mode);
			World world;
			world.members = 6;
			world.mode = mode;
			SquadManager manager(world.services());
			for (int id = 1; id <= 5; ++id) {
				world.add(id, true, { float(id), 0.0f, 0.0f });
				manager.add_squad_member(id, 1);
			}
			CHECK(manager.coordinator(1, 1).number_of_squad_members() == (coop ? 5 : 2));
			CHECK(manager.coordinator(1, 2).number_of_squad_members() == (coop ? 0 : 3));
			world.add(6, true, { 6.0f, 0.0f, 0.0f });
			manager.add_squad_member(6, 1);
			CHECK(manager.coordinator(1, 1).number_of_squad_members() == (coop ? 4 : 3));
			CHECK(manager.coordinator(1, 2).number_of_squad_members() == (coop ? 2 : 3));
		}
	}

	TEST_CASE("SquadManager (OpenBF2 @c47317b): isInSameSquad and isInAnySquad by side, getSquadLeaderClosestTo over "
			  "both sides' positioned leaders, shotsFired with a target reaching the shooter's squad") {
		World world;
		SquadManager manager(world.services());
		for (int id = 1; id <= 4; ++id) {
			world.add(id, true, { float(id) * 10.0f, 0.0f, 0.0f });
			manager.add_squad_member(id, 1);
		}
		world.add(7, true, { 100.0f, 0.0f, 0.0f }).team = 2;
		manager.add_squad_member(7, 2);
		CHECK(manager.is_in_same_squad(1, 2, 1));
		CHECK_FALSE(manager.is_in_same_squad(1, 3, 1));
		CHECK_FALSE(manager.is_in_same_squad(1, 7, 1));
		CHECK_FALSE(manager.is_in_same_squad(1, 99, 1));
		CHECK(manager.is_in_any_squad(4, 1));
		CHECK_FALSE(manager.is_in_any_squad(4, 2));
		CHECK(manager.is_in_any_squad(7, 2));
		world.tick = 200;
		manager.coordinator(1, 1).update(world.tick);
		manager.coordinator(1, 2).update(world.tick);
		manager.coordinator(2, 1).update(world.tick);
		const SquadMember *const near_first = manager.squad_leader_closest_to({ 12.0f, 0.0f, 0.0f });
		REQUIRE(near_first != nullptr);
		CHECK(near_first->player_id() == 1);
		CHECK(manager.squad_leader_closest_to({ 28.0f, 0.0f, 0.0f })->player_id() == 3);
		CHECK(manager.squad_leader_closest_to({ 90.0f, 0.0f, 0.0f })->player_id() == 7);
	}

	TEST_CASE("SquadCoordinator::shotsFired(int, unsigned) (OpenBF2 @c47317b): every other bot of the squad sees the "
			  "target's primary object; an unknown target or one without a primary sends nothing") {
		World world;
		Knowledge knowledge;
		SquadServices services = world.services();
		services.information = &knowledge.information;
		SquadManager manager(services);
		for (int id = 1; id <= 3; ++id) {
			world.add(id, true, { float(id), 0.0f, 0.0f });
			manager.add_squad_member(id, 1);
		}
		Soldier enemy;
		const uint32_t handle = knowledge.record(enemy, 1);
		manager.shots_fired(2, 1, handle);
		for (int id = 1; id <= 3; ++id) {
			CHECK(world.bots[id]->seen.empty());
		}
		enemy.owner = &enemy;
		manager.shots_fired(2, 1, kNoHandle);
		manager.shots_fired(9, 1, handle);
		CHECK(world.bots[1]->seen.empty());
		manager.shots_fired(2, 1, handle);
		CHECK(world.bots[1]->seen == std::vector<uint32_t>{ handle });
		CHECK(world.bots[2]->seen.empty());
		CHECK(world.bots[3]->seen == std::vector<uint32_t>{ handle });
	}

	TEST_CASE("SquadManager: a human off the navigable floor is recorded once and cleared when valid again") {
		World world;
		world.squads = 2;
		SquadManager manager(world.services());
		Player &human = world.add(7, false, { 5.0f, 0.0f, 0.0f });
		world.invalid_x = 4.0f;
		manager.update(10);
		manager.update(11);
		REQUIRE(manager.player_valid_positions().count(7) == 1);
		CHECK(manager.player_valid_positions().at(7) == 11);
		manager.update(12);
		manager.update(13);
		CHECK(manager.player_valid_positions().at(7) == 11);
		human.body.where.x = 1.0f;
		manager.update(14);
		manager.update(15);
		CHECK(manager.player_valid_positions().empty());
	}

	TEST_CASE("SquadMember::isCloseToNonOwnedTarget: with an accepted mission on an area its side does not own, a "
			  "member whose squad goto lies inside its formation distance") {
		World world;
		SquadCoordinator squad(world.services(), 0, 0);
		join_bots(world, squad, { 1, 2 }, { 0.0f, 0.0f, 0.0f });
		Area area;
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Attack, SquadMissionStatus::Accepted);
		squad.update(++world.tick);
		CHECK_FALSE(squad.squad_member(0)->is_close_to_non_owned_target());
		CHECK_FALSE(squad.squad_member(1)->is_close_to_non_owned_target());
		world.players[2]->body.where = { 45.0f, 0.0f, 45.0f };
		squad.update(++world.tick);
		int index = 0;
		const SquadMember *near = squad.squad_member(2, index);
		REQUIRE(near != nullptr);
		CHECK(near->formation_distance_sq() > distance_sq({ 45.0f, 0.0f, 45.0f }, { 50.0f, 0.0f, 50.0f }));
		CHECK(near->is_close_to_non_owned_target());
		CHECK_FALSE(squad.squad_member(1, index)->is_close_to_non_owned_target());
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Attack, SquadMissionStatus::Issued);
		CHECK_FALSE(near->is_close_to_non_owned_target());
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Attack, SquadMissionStatus::Accepted);
		CHECK(near->is_close_to_non_owned_target());
		area.owner_status = 0;
		CHECK_FALSE(near->is_close_to_non_owned_target());
	}

	TEST_CASE(
			"SquadCoordinator::isSquadCloseToNonOwnedTarget: a squad on an area its side does not own with one member "
			"close to that target") {
		World world;
		SquadCoordinator squad(world.services(), 0, 0);
		join_bots(world, squad, { 1, 2 }, { 0.0f, 0.0f, 0.0f });
		CHECK_FALSE(squad.is_squad_close_to_non_owned_target());
		Area area;
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Attack, SquadMissionStatus::Accepted);
		squad.update(++world.tick);
		CHECK_FALSE(squad.is_squad_close_to_non_owned_target());
		world.players[2]->body.where = { 45.0f, 0.0f, 45.0f };
		squad.update(++world.tick);
		CHECK(squad.is_squad_close_to_non_owned_target());
		area.owner_status = 0;
		CHECK_FALSE(squad.is_squad_close_to_non_owned_target());
	}

	TEST_CASE(
			"SquadMember: a squad defending an owned area goes to the area's WPMoveTo goal (moveToGoalPos), keeps it "
			"while its urgency holds, and at a 9 s path check with the member inside the area orders again; an order "
			"within 10 m of the goal keeps it (isSameWaypointList), and within 8 m squared of the goto no order goes") {
		World world;
		AIRandom random(AIRandom::seed_for(7, 1));
		random.init();
		SquadPatrolCounts counts;
		PatrolArea area;
		PatrolWaypointAreas areas;
		areas.area = &area;
		SquadServices services = world.services();
		services.random = &random;
		services.patrol = &counts;
		services.waypoint_areas = &areas;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1 }, { 0.0f, 0.0f, 0.0f });
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		squad.update(++world.tick);
		const FakeBot &bot = *world.bots.at(1);
		REQUIRE(bot.goal.kind == SquadGoalKind::SquadTarget);
		for (int k = 0; k < 1200 && counts.spots == 0u; ++k) {
			squad.update(++world.tick);
		}
		const Vec3 first = bot.goal.position;
		CHECK(first.x >= 40.0f);
		CHECK(first.x <= 56.0f);
		CHECK(first.z >= 40.0f);
		CHECK(first.z <= 56.0f);
		CHECK(distance_sq(first, { 50.0f, 0.0f, 50.0f }) > 0.0f);
		CHECK(counts.spots == 1u);
		CHECK(area.last_request.side == 1);
		CHECK(area.last_request.diameter == doctest::Approx(0.8f));
		REQUIRE(squad.squad_member(0)->waypoints() != nullptr);
		CHECK(squad.squad_member(0)->waypoints()->radius() == doctest::Approx(2.8f));
		const sim::Tick check = sim::seconds_to_ticks(9.0f) + 1u;
		world.tick += check;
		squad.update(world.tick);
		world.tick += check;
		squad.update(world.tick);
		CHECK(distance_sq(bot.goal.position, first) == 0.0f);
		CHECK(counts.redraws == 0u);
		world.players[1]->body.where = { first.x < 50.0f ? 59.0f : 41.0f, 0.0f, 59.0f };
		squad.update(++world.tick);
		CHECK(distance_sq(bot.goal.position, first) == 0.0f);
		int checks = 0;
		while (distance_sq(bot.goal.position, first) == 0.0f && checks < 40) {
			world.tick += check;
			squad.update(world.tick);
			++checks;
		}
		CHECK(distance_sq(bot.goal.position, first) > 100.0f);
		CHECK(counts.spots == 2u);
		CHECK(counts.redraws == 1u);
		const Vec3 second = bot.goal.position;
		world.players[1]->body.where = { 50.0f, 0.0f, 51.5f };
		for (int k = 0; k < 4; ++k) {
			world.tick += check;
			squad.update(world.tick);
		}
		CHECK(distance_sq(bot.goal.position, second) == 0.0f);
		CHECK(counts.spots == 2u);

		World plain;
		SquadCoordinator held(plain.services(), 0, 0);
		join_bots(plain, held, { 1 }, { 0.0f, 0.0f, 0.0f });
		held.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		held.update(++plain.tick);
		CHECK(distance_sq(plain.bots.at(1)->goal.position, { 50.0f, 0.0f, 50.0f }) == 0.0f);
	}

	TEST_CASE("SquadCoordinator::update: a squad defending its held area keeps the order while the enemy holds no "
			  "takeable point, a defend window in which its member inside the area draws a spot there; while the enemy "
			  "holds one the squad is dropped at once and draws none") {
		World world;
		AIRandom random(AIRandom::seed_for(11, 1));
		random.init();
		SquadPatrolCounts counts;
		PatrolArea area;
		PatrolWaypointAreas areas;
		areas.area = &area;
		SquadServices services = world.services();
		services.random = &random;
		services.patrol = &counts;
		services.waypoint_areas = &areas;
		world.current_area = area.index();
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1 }, { 45.0f, 0.0f, 45.0f });
		world.enemy_takeable = true;
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		squad.update(++world.tick);
		CHECK(squad.mission_status() == SquadMissionStatus::None);
		CHECK_FALSE(squad.in_defend_window());
		CHECK(counts.windows == 0u);
		CHECK(counts.window_orders == 0u);
		CHECK(counts.spots == 0u);

		world.enemy_takeable = false;
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		for (int k = 0; k < 1200 && counts.window_spots == 0u; ++k) {
			squad.update(++world.tick);
		}
		CHECK(squad.mission_status() == SquadMissionStatus::Accepted);
		CHECK(squad.in_defend_window());
		CHECK(counts.windows == 1u);
		CHECK(counts.window_orders >= 1u);
		CHECK(counts.window_spots == counts.window_orders);
		CHECK(counts.outside_spots == 0u);
		CHECK(area.inside(world.bots.at(1)->goal.position));

		world.enemy_takeable = true;
		squad.update(++world.tick);
		CHECK(squad.mission_status() == SquadMissionStatus::None);
		CHECK_FALSE(squad.in_defend_window());
	}

	TEST_CASE(
			"SquadMember::update: at a 9 s path check a member that has not moved 0.1 m and is more than 4 m from its "
			"ordered goal drops its path and orders again; a moving member keeps it") {
		World world;
		AIRandom random(AIRandom::seed_for(5, 1));
		random.init();
		PatrolArea area;
		area.owner_status = 1;
		PatrolWaypointAreas areas;
		areas.area = &area;
		SquadServices services = world.services();
		services.random = &random;
		services.waypoint_areas = &areas;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1 }, { 0.0f, 0.0f, 0.0f });
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Attack, SquadMissionStatus::Accepted);
		const sim::Tick check = sim::seconds_to_ticks(9.0f) + 1u;
		for (int k = 0; k < 3; ++k) {
			world.tick += check;
			squad.update(world.tick);
		}
		const int still = area.orders;
		CHECK(still > 0);
		world.tick += check;
		squad.update(world.tick);
		squad.update(++world.tick);
		CHECK(area.orders == still + 1);
		Soldier &body = world.players[1]->body;
		body.where[0] += 0.2f;
		squad.update(++world.tick);
		const int moving = area.orders;
		for (int k = 0; k < 3; ++k) {
			world.tick += check;
			body.where[0] += 0.2f;
			squad.update(world.tick);
		}
		CHECK(area.orders == moving);
		world.tick += check;
		body.where[0] += 0.05f;
		squad.update(world.tick);
		squad.update(++world.tick);
		CHECK(area.orders == moving + 1);
	}

	TEST_CASE(
			"SquadMember: a seated member takes its radius from its vehicle, whose seat carries no physical or mobile "
			"part, and has moved when its seat moved over 0.1 m since the last update") {
		World world;
		SquadCoordinator squad(world.services(), 0, 0);
		join_bots(world, squad, { 1 }, { 0.0f, 0.0f, 0.0f });
		Player &player = *world.players[1];
		SquadMember *member = squad.squad_member(0);
		REQUIRE(member != nullptr);
		member->update_member_pos();
		CHECK(member->vehicle_radius() == doctest::Approx(0.4f));
		CHECK_FALSE(member->is_moving());
		Soldier seat;
		seat.bare = true;
		player.seat = &seat;
		player.seat_radius = 3.2f;
		member->update_member_pos();
		CHECK(member->vehicle_radius() == doctest::Approx(3.2f));
		CHECK_FALSE(member->is_moving());
		seat.where[2] += 0.2f;
		member->update_member_pos();
		CHECK(member->is_moving());
		member->update_member_pos();
		CHECK_FALSE(member->is_moving());
	}

	TEST_CASE("SquadMember: a member on foot within the 30 m formation distance of its accepted control point's order "
			  "position leaves the formation and orders its own WPMoveTo goal") {
		World world;
		AIRandom random(AIRandom::seed_for(9, 1));
		random.init();
		PatrolArea area;
		PatrolWaypointAreas areas;
		areas.area = &area;
		SquadServices services = world.services();
		services.random = &random;
		services.waypoint_areas = &areas;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1, 2 }, { 0.0f, 0.0f, 0.0f });
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		squad.update(++world.tick);
		squad.update(++world.tick);
		CHECK(squad.formation().is_in_formation(1));
		world.players[2]->body.where = { 50.0f, 0.0f, 50.0f - 29.0f };
		squad.update(++world.tick);
		squad.update(++world.tick);
		CHECK_FALSE(squad.formation().is_in_formation(1));
		CHECK(world.bots[2]->goal.kind == SquadGoalKind::SquadTarget);
		world.players[2]->body.where = { 50.0f, 0.0f, 50.0f - 31.0f };
		squad.update(++world.tick);
		squad.update(++world.tick);
		CHECK(squad.formation().is_in_formation(1));
		area.control = false;
		world.players[2]->body.where = { 50.0f, 0.0f, 50.0f - 29.0f };
		squad.update(++world.tick);
		squad.update(++world.tick);
		CHECK(squad.formation().is_in_formation(1));
	}

	TEST_CASE("SquadMember: an on-foot member whose soldier carries no mobile part is mobile and orders its squad's "
			  "WPMoveTo goal") {
		World world;
		AIRandom random(AIRandom::seed_for(7, 1));
		random.init();
		SquadPatrolCounts counts;
		PatrolArea area;
		PatrolWaypointAreas areas;
		areas.area = &area;
		SquadServices services = world.services();
		services.random = &random;
		services.patrol = &counts;
		services.waypoint_areas = &areas;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1 }, { 0.0f, 0.0f, 0.0f });
		world.players[1]->body.bare = true;
		SquadMember *member = squad.squad_member(0);
		REQUIRE(member != nullptr);
		CHECK(member->is_mobile());
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		for (int k = 0; k < 1200 && counts.spots == 0u; ++k) {
			squad.update(++world.tick);
		}
		CHECK(counts.spots == 1u);
		CHECK(member->waypoints() != nullptr);
	}

	TEST_CASE("SquadMember (OpenBF2 @c47317b): a list the member lays is its bot's waypoint list, its path check reads "
			  "the bot's list, so a bot put back on an empty list gets a new path, and a detached bot drops the list "
			  "and its member") {
		World world;
		AIRandom random(AIRandom::seed_for(7, 1));
		random.init();
		SquadPatrolCounts counts;
		PatrolArea area;
		PatrolWaypointAreas areas;
		areas.area = &area;
		SquadServices services = world.services();
		services.random = &random;
		services.patrol = &counts;
		services.waypoint_areas = &areas;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1 }, { 0.0f, 0.0f, 0.0f });
		FakeBot &bot = *world.bots[1];
		bot.keeps_list = true;
		SquadMember *member = squad.squad_member(0);
		REQUIRE(member != nullptr);
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		for (int k = 0; k < 1200 && counts.spots == 0u; ++k) {
			squad.update(++world.tick);
		}
		REQUIRE(member->waypoints() != nullptr);
		CHECK(bot.list == member->waypoints());

		WPEmpty fresh(Vec3{});
		bot.list = &fresh;
		for (int k = 0; k < 1200 && bot.list == &fresh; ++k) {
			squad.update(++world.tick);
		}
		CHECK(bot.list != &fresh);
		CHECK(bot.list == member->waypoints());

		member->detach_bot();
		CHECK(bot.list == nullptr);
		CHECK(bot.member == nullptr);
	}

	TEST_CASE(
			"SquadMember::moveToGoalPos: after a human leader's squad order a bot member follows to the leader's goto "
			"position, snapped to the order position of the closest area holding it, and a bot leader's is ignored") {
		World world;
		world.squads = 2;
		AIRandom random(AIRandom::seed_for(5, 1));
		random.init();
		PatrolArea area;
		PatrolWaypointAreas areas;
		areas.area = &area;
		SquadServices services = world.services();
		services.random = &random;
		services.waypoint_areas = &areas;
		SquadManager manager(services);
		world.add(1, false, { 50.0f, 0.0f, 20.0f });
		manager.add_squad_member(1, 1);
		for (const int id : { 2, 3 }) {
			world.add(id, true, { 50.0f, 0.0f, 25.0f });
			manager.add_squad_member(id, 1);
		}
		SquadCoordinator &squad = manager.coordinator(1, 1);
		REQUIRE(squad.number_of_squad_members() == 3);
		REQUIRE(squad.squad_leader() != nullptr);
		REQUIRE(squad.squad_leader()->player_id() == 1);
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		int index = 0;
		const SquadMember *const member = squad.squad_member(2, index);
		for (int k = 0; k < 4; ++k) {
			squad.update(++world.tick);
		}
		REQUIRE(member->waypoints() != nullptr);
		Vec3 goal{};
		REQUIRE(member->waypoints()->goal_point(goal));
		CHECK(area.inside(goal));
		CHECK_FALSE(squad.formation().should_leave_squad_leader());

		world.order_at = { 10.0f, 0.0f, 10.0f };
		manager.set_squad_received_order(2, 1);
		CHECK(squad.roger_that_position_message());
		CHECK(squad.squad_leader_goto_position() == Vec3{ 10.0f, 0.0f, 10.0f });
		CHECK(squad.formation().should_leave_squad_leader());
		CHECK_FALSE(member->have_path());
		for (int k = 0; k < 2; ++k) {
			squad.update(++world.tick);
		}
		REQUIRE(member->waypoints()->goal_point(goal));
		CHECK(goal == Vec3{ 10.0f, 0.0f, 10.0f });
		CHECK(member->ordered_goal() == Vec3{ 10.0f, 0.0f, 10.0f });

		Region region;
		region.low = { 0.0f, 0.0f, 0.0f };
		region.high = { 30.0f, 0.0f, 30.0f };
		region.order = { 15.0f, 0.0f, 12.0f };
		world.closest = &region;
		world.order_at = { 20.0f, 0.0f, 20.0f };
		manager.set_squad_received_order(1, 1);
		for (int k = 0; k < 2; ++k) {
			squad.update(++world.tick);
		}
		REQUIRE(member->waypoints()->goal_point(goal));
		CHECK(goal == Vec3{ 15.0f, 0.0f, 12.0f });

		world.order_at = { 50.0f, 0.0f, 45.0f };
		manager.set_squad_received_order(0, 1);
		for (int k = 0; k < 2; ++k) {
			squad.update(++world.tick);
		}
		REQUIRE(member->waypoints()->goal_point(goal));
		CHECK(area.inside(goal));

		world.order_at = { 5.0f, 0.0f, 5.0f };
		manager.set_squad_received_order(kSquadReceivedRepairOrder, 1);
		CHECK(squad.is_repair_requested());
		CHECK(squad.repair_request_position() == Vec3{ 5.0f, 0.0f, 5.0f });
		CHECK(squad.squad_leader_goto_position() == Vec3{ 50.0f, 0.0f, 45.0f });

		SquadCoordinator &bots = manager.coordinator(2, 1);
		world.add(7, true, { 0.0f, 0.0f, 0.0f });
		manager.add_squad_member(7, 2);
		world.order_at = { 1.0f, 0.0f, 1.0f };
		manager.set_squad_received_order(2, 7);
		CHECK_FALSE(bots.roger_that_position_message());
		CHECK_FALSE(bots.formation().should_leave_squad_leader());
	}

	TEST_CASE(
			"SquadMember::moveToGoalPos: a member in an aircraft flies a WPAltitudeMoveTo 70 m over the terrain under "
			"the squad goal with radius 30, in a helicopter 20 m and 5") {
		World world;
		world.ground = 12.0f;
		Knowledge knowledge;
		SquadServices services = world.services();
		services.information = &knowledge.information;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1 }, { 0.0f, 0.0f, 0.0f });
		Soldier jet;
		jet.where = { 0.0f, 100.0f, 0.0f };
		knowledge.record(jet, 1, (1u << uint32_t(InformationType::Air)) | 1u);
		world.players[1]->seat = &jet;
		squad.assign_squad(nullptr, { 100.0f, 0.0f, 200.0f }, SquadOrder::Move, SquadMissionStatus::Accepted);
		squad.update(++world.tick);
		const SquadMember *const member = squad.squad_member(0);
		REQUIRE(member->waypoints() != nullptr);
		CHECK(member->waypoints()->kind() == WaypointKind::AltitudeMoveTo);
		CHECK(member->waypoints()->radius() == doctest::Approx(30.0f));
		Vec3 goal{};
		REQUIRE(member->waypoints()->goal_point(goal));
		CHECK(goal == Vec3{ 100.0f, 82.0f, 200.0f });
		CHECK(member->ordered_goal() == Vec3{ 100.0f, 0.0f, 200.0f });
		CHECK(world.bots[1]->goal.position == Vec3{ 100.0f, 82.0f, 200.0f });

		Soldier helicopter;
		knowledge.record(helicopter, 1,
				(1u << uint32_t(InformationType::Air)) | (1u << uint32_t(InformationType::Helicopter)) | 1u);
		world.players[1]->seat = &helicopter;
		squad.update(++world.tick);
		REQUIRE(member->waypoints()->goal_point(goal));
		CHECK(goal == Vec3{ 100.0f, 32.0f, 200.0f });
		CHECK(member->waypoints()->radius() == doctest::Approx(5.0f));
	}

	TEST_CASE(
			"Squad radio: a bot answers a human leader's order once with message 6 on channel 3 2 s later or 7 when "
			"it cannot go, hears his 12 and rejoins him, and an idle bot leader asks for orders with 14 on channel 4") {
		World world;
		world.squads = 2;
		AllVoices voices;
		RadioLog log;
		AIRandom random(AIRandom::seed_for(5, 1));
		random.init();
		PatrolArea area;
		PatrolWaypointAreas areas;
		areas.area = &area;
		SquadServices services = world.services();
		services.random = &random;
		services.waypoint_areas = &areas;
		SquadManager manager(services);
		world.add(1, false, { 50.0f, 0.0f, 20.0f });
		manager.add_squad_member(1, 1);
		for (const int id : { 2, 3 }) {
			world.add(id, true, { 50.0f, 0.0f, 25.0f });
			world.bots[id]->radio = std::make_unique<CommunicationAgent>(voices, log);
			manager.add_squad_member(id, 1);
		}
		SquadCoordinator &squad = manager.coordinator(1, 1);
		REQUIRE(squad.squad_leader()->player_id() == 1);
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		for (int k = 0; k < 3; ++k) {
			squad.update(++world.tick);
		}
		CHECK(world.bots[2]->radio->queued() + world.bots[3]->radio->queued() == 0u);

		const auto drain = [&](int p_id) {
			std::vector<RadioMessage> out;
			RadioMessage message;
			while (world.bots[p_id]->radio->dequeue_radio_message(message)) {
				out.push_back(message);
			}
			return out;
		};
		world.order_at = { 10.0f, 0.0f, 10.0f };
		manager.set_squad_received_order(2, 1);
		squad.update(++world.tick);
		std::vector<RadioMessage> heard = drain(2);
		const std::vector<RadioMessage> other = drain(3);
		heard.insert(heard.end(), other.begin(), other.end());
		REQUIRE(heard.size() == 1u);
		CHECK(heard[0].type == kRadioPositionAcknowledged);
		CHECK(heard[0].channel == kRadioChannelSquad);
		CHECK(heard[0].priority == 3);
		CHECK(heard[0].send_time == doctest::Approx(double(world.tick) * double(sim::kTickSeconds) + 2.0));
		CHECK_FALSE(squad.roger_that_position_message());
		squad.update(++world.tick);
		CHECK(drain(2).empty());
		CHECK(drain(3).empty());

		world.invalid_x = 5.0f;
		world.order_at = { 20.0f, 0.0f, 12.0f };
		manager.set_squad_received_order(2, 1);
		squad.update(++world.tick);
		heard = drain(2);
		const std::vector<RadioMessage> refused = drain(3);
		heard.insert(heard.end(), refused.begin(), refused.end());
		REQUIRE(heard.size() == 1u);
		CHECK(heard[0].type == kRadioPositionUnreachable);
		world.invalid_x = 1.0e9f;

		REQUIRE(squad.formation().should_leave_squad_leader());
		RadioMessageSettings rejoin{ kRadioRejoinLeader, 1.0f, 30.0f, 0.0f };
		world.bots[2]->radio->receive_radio_message(rejoin, 1, false, double(world.tick) * double(sim::kTickSeconds));
		squad.update(++world.tick);
		CHECK_FALSE(squad.formation().should_leave_squad_leader());
		heard = drain(2);
		REQUIRE(heard.size() == 1u);
		CHECK(heard[0].type == kRadioPositionAcknowledged);

		World commanded;
		commanded.commander = true;
		SquadCoordinator bots(commanded.services(), 1, 0);
		join_bots(commanded, bots, { 7 }, { 0.0f, 0.0f, 0.0f });
		commanded.bots[7]->radio = std::make_unique<CommunicationAgent>(voices, log);
		REQUIRE(bots.squad_leader() != nullptr);
		bots.update(++commanded.tick);
		RadioMessage asked;
		CHECK_FALSE(commanded.bots[7]->radio->peek_radio_message(asked));
		commanded.tick += sim::seconds_to_ticks(21.0f);
		bots.update(commanded.tick);
		REQUIRE(commanded.bots[7]->radio->dequeue_radio_message(asked));
		CHECK(asked.type == kRadioNeedOrders);
		CHECK(asked.channel == kRadioChannelLeader);
		CHECK(asked.send_time == doctest::Approx(double(commanded.tick) * double(sim::kTickSeconds) + 1.0));
		CHECK_FALSE(commanded.bots[7]->radio->peek_radio_message(asked));
	}

	TEST_CASE("AIEventCourier::eventPlayerKilled: the dead player's squad member leaves its formation slot "
			  "(SquadMember::squadMemberKilled); a player without a member changes nothing") {
		World world;
		SquadServices services = world.services();
		SquadManager manager(services);
		for (const int id : { 1, 2 }) {
			Player &player = world.add(id, true, { float(id), 0.0f, 0.0f });
			player.team = 1;
			manager.add_squad_member(id, 1);
		}
		SquadCoordinator &squad = manager.coordinator(1, 1);
		int index = 0;
		const SquadMember *const second = squad.squad_member(2, index);
		REQUIRE(second != nullptr);
		if (!squad.formation().is_in_formation(second->member_index())) {
			squad.formation().join_formation(second->member_index());
		}
		REQUIRE(squad.formation().is_in_formation(second->member_index()));
		AIEventCourier courier;
		AiEventServices events;
		events.squads = &manager;
		courier.attach(events);
		courier.event_player_killed(7, 1);
		CHECK(squad.formation().is_in_formation(second->member_index()));
		courier.event_player_killed(2, 1);
		CHECK_FALSE(squad.formation().is_in_formation(second->member_index()));
	}
	TEST_CASE("SquadManager::reset (OpenBF2 @c47317b): both sides unassigned, strikes off, every coordinator's "
			  "order, request, fire records and timers cleared and every member's per-round state reset; removeAll and "
			  "removeAllSquads empty the squads and add the bots again") {
		World world;
		SquadServices services = world.services();
		SquadManager manager(services);
		for (const int id : { 1, 2 }) {
			Player &player = world.add(id, true, { float(id), 0.0f, 0.0f });
			player.team = 1;
			manager.add_squad_member(id, 1);
		}
		SquadCoordinator &squad = manager.coordinator(1, 1);
		REQUIRE(squad.number_of_squad_members() == 2);
		squad.assign_squad(nullptr, { 5.0f, 0.0f, 5.0f }, SquadOrder::Attack, SquadMissionStatus::Accepted);
		squad.request_mission(SquadOrder::Defend, { 9.0f, 0.0f, 9.0f }, nullptr);
		squad.shots_fired(1, { 1.0f, 0.0f, 0.0f });
		squad.shots_fired(2, { 1.0f, 0.0f, 0.0f });
		squad.request_repair({ 1.0f, 0.0f, 1.0f }, 100);
		squad.set_roger_that_position_message(true);
		manager.incoming_artillery(1, { 0.0f, 0.0f });
		REQUIRE(manager.artillery().is_incoming(1));
		int index = 0;
		SquadMember *const first = squad.squad_member(1, index);
		REQUIRE(first != nullptr);
		first->update(100);
		first->set_force_path_update(false);
		first->set_is_idle(false);
		REQUIRE(first->position_valid());
		REQUIRE(squad.fire_records().size() == 2u);
		squad.remove_squad_member_fire(*first);
		CHECK(squad.fire_records().size() == 1u);
		CHECK(squad.fire_records().front().player_id == 2);

		manager.reset(400);
		CHECK_FALSE(manager.artillery().is_incoming(1));
		CHECK(squad.mission_status() == SquadMissionStatus::None);
		CHECK(squad.order() == SquadOrder::None);
		CHECK(squad.requested_order() == SquadOrder::None);
		CHECK(squad.squad_strategic_area_assignment() == nullptr);
		CHECK(squad.fire_records().empty());
		CHECK_FALSE(squad.is_repair_requested());
		CHECK_FALSE(squad.roger_that_position_message());
		CHECK(squad.need_order_message_tick() == 400u);
		CHECK_FALSE(first->position_valid());
		CHECK(first->is_idle());
		CHECK(first->force_path_update());
		CHECK_FALSE(first->is_avoiding_artillery());

		squad.remove_all();
		CHECK(squad.number_of_squad_members() == 0);
		CHECK(world.bots[1]->member == nullptr);
		manager.remove_all_squads({ { 1, 1 }, { 2, 1 } });
		CHECK(manager.squad_member(1, 1) != nullptr);
		CHECK(manager.squad_member(2, 1) != nullptr);
	}
	TEST_CASE(
			"SquadManager::requestResponseModifier (OpenBF2 @c47317b): 1 for the member's own request; in the squad 0 "
			"when another member answers, x0.75 each for action 5; another squad 0.1 or 0.5 by its kit while nobody "
			"answers; no occupant 1 near the squad and 0 far; a human occupant doubles it") {
		World world;
		Knowledge knowledge;
		SquadServices services = world.services();
		services.information = &knowledge.information;
		SquadManager manager(services);
		for (const int id : { 1, 2, 3, 4, 5, 7, 8 }) {
			Player &player = world.add(id, true, { float(id), 0.0f, 0.0f });
			player.team = 1;
			manager.add_squad_member(id, 1);
		}
		const SquadCoordinator *const first = manager.squad_from_player(2, 1);
		REQUIRE(first != nullptr);
		REQUIRE(first->number_of_squad_members() >= 3);
		SquadMember *medic = nullptr;
		SquadMember *mate = nullptr;
		SquadMember *stranger = nullptr;
		for (const int id : { 1, 3, 4, 5, 7, 8 }) {
			SquadMember *const m = manager.squad_member(id, 1);
			REQUIRE(m != nullptr);
			if (manager.squad_from_player(id, 1) != first) {
				stranger = stranger != nullptr ? stranger : m;
			} else if (medic == nullptr) {
				medic = m;
			} else if (mate == nullptr) {
				mate = m;
			}
		}
		REQUIRE(medic != nullptr);
		REQUIRE(mate != nullptr);
		REQUIRE(stranger != nullptr);
		world.players[medic->player_id()]->kit = kKitMedic;

		Soldier &hurt = world.players[2]->body;
		hurt.with_unit = true;
		hurt.occupant = 2;
		const uint32_t handle = knowledge.record(hurt, 1);
		REQUIRE(manager.squad_member_of_object(handle, 1) == manager.squad_member(2, 1));
		CHECK(manager.request_response_modifier(*medic, handle, 1, 1) == 1.0f);
		medic->set_current_request_action(1, handle);
		CHECK(manager.is_any_squad_member_responding_to_request(handle, 1, 1));
		CHECK(manager.request_response_modifier(*medic, handle, 1, 1) == 1.0f);
		CHECK(manager.request_response_modifier(*mate, handle, 1, 1) == 0.0f);
		CHECK(manager.request_response_modifier(*stranger, handle, 1, 1) == 0.0f);
		medic->set_current_request_action(5, handle);
		CHECK(manager.request_response_modifier(*mate, handle, 5, 1) == doctest::Approx(0.75f));
		medic->clear_request_action();
		CHECK_FALSE(manager.is_any_squad_member_responding_to_request(handle, 1, 1));
		CHECK(manager.request_response_modifier(*stranger, handle, 1, 1) == doctest::Approx(0.1f));
		CHECK(manager.request_response_modifier(*stranger, handle, 2, 1) == doctest::Approx(0.5f));
		Player &human = world.add(6, false, { 3.0f, 0.0f, 0.0f });
		human.body.with_unit = true;
		human.body.occupant = 6;
		const uint32_t carried = knowledge.record(human.body, 1);
		CHECK(manager.request_response_modifier(*mate, carried, 1, 1) == doctest::Approx(2.0f));

		hurt.occupant = -1;
		CHECK(manager.request_response_modifier(*mate, handle, 1, 1) == 1.0f);
		Soldier wreck;
		wreck.with_unit = true;
		wreck.where = { 200.0f, 0.0f, 0.0f };
		const uint32_t far = knowledge.record(wreck, 1);
		CHECK(manager.request_response_modifier(*mate, far, 1, 1) == 0.0f);
		medic->set_current_request_action(1, handle);
		medic->remove_request();
		int action = -1;
		uint32_t held = 0;
		medic->current_request_action(action, held);
		CHECK(action == 0);
		CHECK(held == kNoHandle);
	}
	TEST_CASE(
			"SquadManager commander messages and repeatOrder (OpenBF2 @c47317b): one message per side and squad, sent "
			"when due as attack 0 or defend 1, dropped for a side with a player commander; repeatOrder re-requests a "
			"commander's mission with a message due in 2 s; the courier's requestNewOrders swaps its arguments") {
		World world;
		SquadServices services = world.services();
		SquadManager manager(services);
		SquadCommanderMessages &messages = manager.commander_messages();
		messages.enqueue(0, 2, 1, 30, 100);
		messages.enqueue(0, 2, 0, 10, 100);
		messages.enqueue(1, 0, 0, 60, 100);
		REQUIRE(messages.messages().size() == 2u);
		messages.update(130, &world, &world);
		CHECK(world.commander_messages.empty());
		messages.update(131, &world, &world);
		CHECK(world.commander_messages == std::vector<std::tuple<int, int, int>>{ { 1, 3, 1 } });
		world.commander = true;
		messages.update(200, &world, &world);
		CHECK(messages.messages().empty());
		CHECK(world.commander_messages.size() == 1u);
		world.commander = false;

		for (const int id : { 1, 2 }) {
			Player &player = world.add(id, true, { float(id), 0.0f, 0.0f });
			player.team = 1;
			manager.add_squad_member(id, 1);
		}
		SquadCoordinator &squad = manager.coordinator(1, 1);
		manager.repeat_order(1, 1);
		CHECK(messages.messages().empty());
		squad.request_mission(SquadOrder::Defend, { 7.0f, 0.0f, 7.0f }, nullptr);
		const SquadMissionRequest request = squad.mission_request();
		CHECK(request.commander);
		CHECK(request.order == SquadOrder::Defend);
		CHECK(request.position.x == 7.0f);
		REQUIRE(squad.mission_status() == SquadMissionStatus::Issued);
		AIEventCourier courier;
		AiEventServices events;
		events.squads = &manager;
		courier.attach(events);
		courier.event_request_new_orders(1, 1);
		REQUIRE(messages.messages().size() == 1u);
		CHECK(messages.messages().front().type == 1);
		CHECK(messages.messages().front().side_index == 0);
		CHECK(messages.messages().front().squad_index == 0);
		CHECK(messages.messages().front().due == world.tick + sim::seconds_to_ticks(2.0f));
		CHECK(squad.requested_order() == SquadOrder::Defend);
		world.commander = true;
		messages.clear();
		manager.repeat_order(1, 1);
		CHECK(messages.messages().empty());
	}
	TEST_CASE(
			"SquadCoordinator and SquadMember queries (OpenBF2 @c47317b): isFiring and anyFiring by the fire records, "
			"getBotInSquad, squadHasHumanPlayer, isSquadAvailable, isSameMission, isSameRequest, "
			"isSquadRequestedToArea, getSquadIgnoreList, isCloseToNonOwnedTarget(float, float) and canDamageTarget") {
		World world;
		SquadServices services = world.services();
		SquadManager manager(services);
		Player &human = world.add(1, false, { 1.0f, 0.0f, 0.0f });
		human.team = 1;
		manager.add_squad_member(1, 1);
		for (const int id : { 2, 3 }) {
			Player &player = world.add(id, true, { float(id), 0.0f, 0.0f });
			player.team = 1;
			manager.add_squad_member(id, 1);
		}
		SquadCoordinator &squad = *manager.squad_from_player(2, 1);
		CHECK_FALSE(squad.any_firing());
		squad.shots_fired(2, { 1.0f, 0.0f, 0.0f });
		CHECK(squad.any_firing());
		CHECK(squad.is_firing(2));
		CHECK_FALSE(squad.is_firing(3));
		REQUIRE(squad.bot_in_squad() != nullptr);
		CHECK(squad.bot_in_squad()->is_bot());
		CHECK(squad.squad_has_human_player() == (manager.squad_from_player(1, 1) == &squad));
		std::vector<AiObject *> ignore;
		squad.squad_ignore_list(ignore);
		CHECK(ignore.size() == size_t(squad.number_of_squad_members()));
		CHECK(squad.is_squad_available());
		squad.request_mission(SquadOrder::Attack, { 3.0f, 0.0f, 4.0f }, nullptr);
		CHECK(squad.is_same_request(SquadOrder::Attack, { 3.0f, 0.0f, 4.0f }));
		CHECK_FALSE(squad.is_same_request(SquadOrder::Defend, { 3.0f, 0.0f, 4.0f }));
		CHECK_FALSE(squad.is_same_request(SquadOrder::Attack, { 3.0f, 0.0f, 4.1f }));
		CHECK_FALSE(squad.is_squad_requested_to_area(4));
		CHECK_FALSE(squad.is_squad_available());
		PatrolArea area;
		area.owner_status = 1;
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Defend, SquadMissionStatus::Accepted);
		CHECK(squad.is_same_mission(SquadOrder::Defend, { 50.0f, 0.0f, 50.0f }));
		CHECK_FALSE(squad.is_same_mission(SquadOrder::Attack, { 50.0f, 0.0f, 50.0f }));

		int index = 0;
		SquadMember *const bot = squad.squad_member(2, index);
		REQUIRE(bot != nullptr);
		world.players[2]->body.where = { 50.0f, 0.0f, 60.0f };
		bot->update_member_pos();
		CHECK(bot->is_close_to_non_owned_target(50.0f, 200.0f));
		CHECK_FALSE(bot->is_close_to_non_owned_target(200.0f, 50.0f));
		area.owner_status = 2;
		CHECK(bot->is_close_to_non_owned_target(200.0f, 50.0f));
		area.owner_status = 0;
		CHECK_FALSE(bot->is_close_to_non_owned_target(200.0f, 200.0f));

		CHECK(bot->can_damage_target(kNoHandle));
		CHECK(bot->can_damage_target(7));
		world.players[2]->down = true;
		CHECK_FALSE(bot->can_damage_target(7));
		CHECK(bot->can_damage_target(kNoHandle));
	}
	TEST_CASE("SquadMember::avoidArtillery: within 40 m of its side's strike a bot flees at once to 45 m from the "
			  "impact away through itself, of the other side's only after its warning delay, a later bot takes the "
			  "side's remembered flee point, and the strike's end after 25 s ends the flight") {
		World world;
		world.squads = 2;
		world.ground = 3.0f;
		Knowledge knowledge;
		AIRandom random(AIRandom::seed_for(5, 1));
		random.init();
		PatrolArea area;
		PatrolWaypointAreas areas;
		areas.area = &area;
		SquadServices services = world.services();
		services.random = &random;
		services.waypoint_areas = &areas;
		services.information = &knowledge.information;
		SquadManager manager(services);
		const auto soldier = [&](int p_id, int p_side, Vec3 p_where) -> Player & {
			Player &player = world.add(p_id, true, p_where);
			player.team = p_side;
			player.body.with_unit = true;
			knowledge.record(player.body, p_side, 1u << uint32_t(InformationType::Soldier));
			manager.add_squad_member(p_id, p_side);
			return player;
		};
		soldier(1, 1, { 50.0f, 3.0f, 25.0f });
		Player &late = soldier(2, 1, { 60.0f, 3.0f, 30.0f });
		late.alive = false;
		soldier(5, 2, { 50.0f, 3.0f, 25.0f });
		SquadCoordinator &ours = manager.coordinator(1, 1);
		SquadCoordinator &theirs = manager.coordinator(2, 1);
		int index = 0;
		const SquadMember *const first = ours.squad_member(1, index);
		const SquadMember *const second = ours.squad_member(2, index);
		const SquadMember *const enemy = theirs.squad_member(5, index);
		REQUIRE(first != nullptr);
		REQUIRE(second != nullptr);
		REQUIRE(enemy != nullptr);

		AIEventCourier courier;
		AiEventServices events;
		events.squads = &manager;
		courier.attach(events);
		const sim::Tick start = world.tick;
		courier.event_incoming_artillery(1, Vec2{ 50.0f, 30.0f });
		CHECK(manager.artillery().is_incoming(1));
		CHECK(manager.artillery().target_position(1) == Vec3{ 50.0f, 3.0f, 30.0f });

		ours.update(++world.tick);
		theirs.update(world.tick);
		CHECK(first->is_avoiding_artillery());
		CHECK(first->have_path());
		Vec3 goal{};
		REQUIRE(first->waypoints() != nullptr);
		REQUIRE(first->waypoints()->goal_point(goal));
		CHECK(goal == Vec3{ 50.0f, 3.0f, -15.0f });
		CHECK(world.bots[1]->goal.kind == SquadGoalKind::SquadTarget);
		CHECK(world.bots[1]->goal.position == Vec3{ 50.0f, 3.0f, -15.0f });
		CHECK(world.bots[1]->goal.avoiding_artillery);
		CHECK_FALSE(second->is_avoiding_artillery());
		CHECK_FALSE(enemy->is_avoiding_artillery());

		late.alive = true;
		world.invalid_x = -1.0e9f;
		ours.update(++world.tick);
		CHECK(second->is_avoiding_artillery());
		REQUIRE(second->waypoints()->goal_point(goal));
		CHECK(goal == Vec3{ 50.0f, 3.0f, -15.0f });
		world.invalid_x = 1.0e9f;

		world.tick = start + sim::seconds_to_ticks(12.5f);
		theirs.update(world.tick);
		CHECK_FALSE(enemy->is_avoiding_artillery());
		world.tick = start + sim::seconds_to_ticks(25.0f);
		theirs.update(world.tick);
		CHECK(enemy->is_avoiding_artillery());
		REQUIRE(enemy->waypoints()->goal_point(goal));
		CHECK(goal == Vec3{ 50.0f, 3.0f, -15.0f });

		manager.update_artillery_status(world.tick);
		CHECK(manager.artillery().is_incoming(1));
		manager.update_artillery_status(++world.tick);
		CHECK_FALSE(manager.artillery().is_incoming(1));
		CHECK_FALSE(first->have_path());
		ours.update(++world.tick);
		CHECK_FALSE(first->is_avoiding_artillery());
		CHECK_FALSE(second->is_avoiding_artillery());
	}

	TEST_CASE("SquadMember::update: an idle bot soldier presses weapon slot 2's activation, not while firing or "
			  "holding it or seated, a medic (kit 5) keeps weapon type 1 at no more than 95 % health and kit 3 (BF2's "
			  "support) "
			  "type 2 while his other ammunition is at most 90 %") {
		World world;
		bf3::ai::test::Knowledge k;
		bf3::ai::test::FakeObject gear;
		bf3::ai::test::FakeWeapon third;
		third.activation = 7;
		gear.rifle.activation = 3;
		gear.arms.list = { &gear.rifle, &gear.pistol, &third };
		const uint32_t handle = k.factory.request_information_real(
				kNoHandle, &gear, 1u << uint32_t(InformationType::Soldier), 0.5f, k.timer.tick, 30);
		REQUIRE(k.factory.request_information_plug_in(handle, PlugInRequest::Physical, true));
		REQUIRE(k.factory.request_information_plug_in(handle, PlugInRequest::Armament, true));
		SquadServices services = world.services();
		services.information = &k.information;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1 }, { 0.0f, 0.0f, 0.0f });
		FakeBot &bot = *world.bots[1];
		Player &player = *world.players[1];
		const auto presses = [&]() {
			bot.inputs.clear();
			squad.update(++world.tick);
			return bot.inputs;
		};
		CHECK(presses().empty());
		player.body.handles[1] = handle;
		const std::vector<std::pair<int, float>> slot_two{ { 7, 1.0f } };
		CHECK(presses() == slot_two);
		bot.firing = true;
		CHECK(presses().empty());
		bot.firing = false;
		gear.arms.active = 2;
		CHECK(presses().empty());
		gear.arms.active = 0;

		player.kit = 5;
		gear.rifle.kind = 1;
		gear.body.hp = 95.0f;
		CHECK(presses().empty());
		gear.body.hp = 100.0f;
		CHECK(presses() == slot_two);

		player.kit = 3;
		gear.rifle.kind = 2;
		gear.pistol.rounds = 90;
		third.rounds = 81;
		CHECK(presses().empty());
		third.rounds = 82;
		CHECK(presses() == slot_two);
		player.kit = 0;
		CHECK(presses() == slot_two);
		Soldier hull;
		player.seat = &hull;
		CHECK(presses().empty());
	}

	TEST_CASE(
			"SquadCoordinator::acceptMission from SquadMember::update: a commander's attack on an owned area is "
			"declined, an order inside or near an area not owned takes it with its centre at its height, else a valid "
			"point within 30 m, else a bot answers 7 and the squad is unassigned; a bot leader answers 16, 15 or 17") {
		World world;
		AllVoices voices;
		RadioLog log;
		AIRandom random(AIRandom::seed_for(5, 1));
		random.init();
		AiSettings settings;
		settings.ignore_commander_distance_m = 30.0f;
		SquadServices services = world.services();
		services.random = &random;
		services.settings = &settings;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1, 2 }, { 0.0f, 0.0f, 0.0f });
		for (const int id : { 1, 2 }) {
			world.bots[id]->radio = std::make_unique<CommunicationAgent>(voices, log);
		}
		REQUIRE(squad.squad_leader() != nullptr);
		REQUIRE(squad.squad_leader()->player_id() == 1);
		Region region;
		region.low = { 0.0f, 0.0f, 0.0f };
		region.high = { 30.0f, 0.0f, 30.0f };
		region.centre = { 15.0f, 15.0f };
		world.closest = &region;
		const auto heard = [&](int p_id) {
			std::vector<RadioMessage> out;
			RadioMessage message;
			while (world.bots[p_id]->radio->dequeue_radio_message(message)) {
				out.push_back(message);
			}
			return out;
		};

		squad.request_mission(SquadOrder::Attack, { 10.0f, 0.0f, 10.0f }, &region);
		CHECK(squad.mission_status() == SquadMissionStatus::Issued);
		CHECK(squad.requested_order() == SquadOrder::Attack);
		squad.update(++world.tick);
		CHECK(squad.mission_status() == SquadMissionStatus::None);
		CHECK(squad.squad_strategic_area_assignment() == nullptr);
		CHECK(world.declined_orders == 1);
		CHECK(world.accepted_orders == 0);

		squad.request_mission(SquadOrder::Defend, { 10.0f, 0.0f, 10.0f }, &region);
		squad.update(++world.tick);
		CHECK(squad.mission_status() == SquadMissionStatus::Accepted);
		CHECK(squad.order() == SquadOrder::Defend);
		CHECK(squad.squad_strategic_area_assignment() == &region);
		CHECK(squad.squad_goto_position() == Vec3{ 15.0f, 2.0f, 15.0f });
		CHECK(world.accepted_orders == 1);
		REQUIRE(world.issued_orders.size() == 1u);
		CHECK(world.issued_orders[0] == int(SquadOrder::Defend));
		std::vector<RadioMessage> said = heard(1);
		REQUIRE(said.size() == 1u);
		CHECK(said[0].type == kRadioDefendAccepted);
		CHECK(said[0].channel == kRadioChannelSquad);
		CHECK(said[0].send_time == doctest::Approx(double(world.tick) * double(sim::kTickSeconds) + 2.0));
		CHECK(heard(2).empty());

		squad.un_assign_squad();
		region.owner = 1;
		squad.request_mission(SquadOrder::Attack, { 40.0f, 0.0f, 15.0f }, &region);
		squad.update(++world.tick);
		CHECK(squad.squad_strategic_area_assignment() == &region);
		CHECK(squad.squad_goto_position() == Vec3{ 15.0f, 2.0f, 15.0f });
		said = heard(1);
		REQUIRE(said.size() == 1u);
		CHECK(said[0].type == kRadioAttackAccepted);

		squad.un_assign_squad();
		squad.request_mission(SquadOrder::Move, { 60.0f, 0.0f, 15.0f }, &region);
		squad.update(++world.tick);
		CHECK(squad.mission_status() == SquadMissionStatus::Accepted);
		CHECK(squad.squad_strategic_area_assignment() == nullptr);
		CHECK(squad.squad_goto_position() == Vec3{ 60.0f, 0.0f, 15.0f });
		said = heard(1);
		REQUIRE(said.size() == 1u);
		CHECK(said[0].type == kRadioMoveAccepted);

		squad.un_assign_squad();
		world.closest = nullptr;
		world.invalid_x = -1.0e9f;
		squad.request_mission(SquadOrder::Move, { 5.0f, 0.0f, 5.0f }, nullptr);
		squad.update(++world.tick);
		CHECK(squad.mission_status() == SquadMissionStatus::None);
		CHECK(world.declined_commander_orders == 1);
		said = heard(1);
		REQUIRE(said.size() == 1u);
		CHECK(said[0].type == kRadioPositionUnreachable);
		CHECK(said[0].channel == kRadioChannelLeader);
		world.invalid_x = 1.0e9f;
	}

	TEST_CASE("SquadMember::isTakingFlag: a live member on its squad's non-owned area's control point, within the "
			  "radius squared plus 5") {
		World world;
		SquadCoordinator squad(world.services(), 0, 0);
		join_bots(world, squad, { 1, 2 }, { 0.0f, 0.0f, 0.0f });
		int index = 0;
		CHECK_FALSE(squad.squad_member(2, index)->is_taking_flag());
		Area area;
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Attack, SquadMissionStatus::Accepted);
		world.players[2]->body.where = { 60.0f, 0.0f, 51.0f };
		squad.update(++world.tick);
		const SquadMember *member = squad.squad_member(2, index);
		CHECK(distance_sq({ 60.0f, 0.0f, 51.0f }, { 50.0f, 0.0f, 50.0f }) < 10.0f * 10.0f + 5.0f);
		CHECK(member->is_taking_flag());
		CHECK_FALSE(squad.squad_member(1, index)->is_taking_flag());
		world.players[2]->body.where = { 60.0f, 0.0f, 53.0f };
		squad.update(++world.tick);
		CHECK_FALSE(member->is_taking_flag());
		world.players[2]->body.where = { 50.0f, 0.0f, 50.0f };
		squad.update(++world.tick);
		CHECK(member->is_taking_flag());
		area.owner_status = 0;
		CHECK_FALSE(member->is_taking_flag());
	}

	TEST_CASE("SquadMember::moveToSlotPos (OpenBF2 @c47317b): an idle or forced follower paths a one-goal WPMoveTo to "
			  "its slot and keeps that path while the slot moves; within sqrt(10) m it is at the slot (keeping the "
			  "path); an aircraft flies a WPAltitudeMoveTo 70 m over the terrain at the slot's (x, y), a helicopter "
			  "20 m") {
		World world;
		PatrolArea patrol;
		PatrolWaypointAreas areas;
		areas.area = &patrol;
		SquadPatrolCounts counts;
		Knowledge knowledge;
		SquadServices services = world.services();
		services.waypoint_areas = &areas;
		services.patrol = &counts;
		services.information = &knowledge.information;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1, 2 }, { 0.0f, 0.0f, 0.0f });
		for (const int id : { 1, 2 }) {
			knowledge.record(world.players[id]->body, 1);
		}
		int index = 0;
		SquadMember &follower = *squad.squad_member(2, index);
		REQUIRE(squad.formation().squad_member_index_at_slot(0) != follower.member_index());
		follower.set_force_path_update(false);
		follower.set_is_idle(false);
		world.players[1]->body.where = { 20.0f, 0.0f, 0.0f };
		for (int i = 0; i < 6; ++i) {
			squad.update(++world.tick);
		}
		CHECK(counts.slot_paths == 0u);
		CHECK(follower.slot_waypoints() == nullptr);

		follower.set_force_path_update(true);
		squad.update(++world.tick);
		CHECK(counts.slot_paths == 1u);
		CHECK_FALSE(follower.force_path_update());
		CHECK(follower.have_path());
		REQUIRE(follower.slot_waypoints() != nullptr);
		CHECK(follower.slot_waypoints()->kind() == WaypointKind::MoveTo);
		Vec3 slot{};
		REQUIRE(squad.formation().slot_world_position(follower.member_index(), slot));
		CHECK(follower.ordered_goal().x == doctest::Approx(slot.x));
		CHECK(world.bots[2]->goal.kind == SquadGoalKind::Slot);
		CHECK(world.bots[2]->goal.position.x == doctest::Approx(slot.x));
		CHECK(follower.estimated_arrival() == doctest::Approx(distance_sq(slot, Vec3{}) / 7.0f));
		CHECK(follower.max_speed() == 7.0f);

		world.players[1]->body.where = { 40.0f, 0.0f, 0.0f };
		for (int i = 0; i < 6; ++i) {
			squad.update(++world.tick);
		}
		CHECK(counts.slot_paths == 1u);
		CHECK(follower.ordered_goal().x == doctest::Approx(slot.x));
		Vec3 laid{};
		REQUIRE(follower.slot_waypoints()->goal_point(laid));
		CHECK(laid.x == doctest::Approx(slot.x));
		Vec3 live{};
		REQUIRE(squad.formation().slot_world_position(follower.member_index(), live));
		CHECK(live.x > slot.x + 10.0f);

		follower.set_is_idle(true);
		squad.update(++world.tick);
		squad.update(++world.tick);
		CHECK(counts.slot_paths == 3u);
		REQUIRE(squad.formation().slot_world_position(follower.member_index(), slot));
		CHECK(follower.ordered_goal().x == doctest::Approx(slot.x));

		follower.set_is_idle(false);
		world.players[2]->body.where = { slot.x + 3.0f, 0.0f, slot.z };
		squad.update(++world.tick);
		CHECK(follower.is_at_formation_slot());
		CHECK(follower.have_path());
		world.players[2]->body.where = { slot.x + 3.2f, 0.0f, slot.z };
		squad.update(++world.tick);
		CHECK_FALSE(follower.is_at_formation_slot());

		world.ground = 5.0f;
		Soldier jet;
		Soldier heli;
		knowledge.record(jet, 1, 1u << unsigned(InformationType::Air));
		knowledge.record(
				heli, 1, (1u << unsigned(InformationType::Air)) | (1u << unsigned(InformationType::Helicopter)));
		const Vec3 high{ 30.0f, 12.0f, 40.0f };
		world.players[1]->seat = &jet;
		follower.move_to_slot_pos(high, *squad.squad_member(1, index));
		REQUIRE(follower.slot_waypoints() != nullptr);
		REQUIRE(follower.slot_waypoints()->kind() == WaypointKind::AltitudeMoveTo);
		const auto &flight = static_cast<const WPAltitudeMoveTo &>(*follower.slot_waypoints());
		CHECK(flight.radius() == 30.0f);
		CHECK(flight.distance() == 70.0f);
		Vec3 aim{};
		REQUIRE(flight.goal_point(aim));
		CHECK(aim.y == doctest::Approx(75.0f));
		world.players[1]->seat = &heli;
		follower.move_to_slot_pos(high, *squad.squad_member(1, index));
		const auto &hover = static_cast<const WPAltitudeMoveTo &>(*follower.slot_waypoints());
		CHECK(hover.radius() == 5.0f);
		CHECK(hover.distance() == 20.0f);
		CHECK(counts.slot_paths == 5u);
	}

	TEST_CASE("SquadCoordinator::shotsFired (OpenBF2 @c47317b): a new record, or a shot turned past a 0.1 dot from the "
			  "record's re-path direction, re-paths the squad; the record keeps the latest direction, position and the "
			  "bot's firing target until the game time plus 10 s; getFiringDir answers it or (1, 0, 0); "
			  "getClosestFiringMember skips the asker, the dead and members out of formation; "
			  "SquadManager::shotsFired passes only a type-0 active weapon") {
		World world;
		Knowledge knowledge;
		SquadServices services = world.services();
		services.information = &knowledge.information;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1, 2, 3 }, { 0.0f, 0.0f, 0.0f });
		world.players[2]->body.where = { 4.0f, 0.0f, 0.0f };
		world.players[3]->body.where = { 9.0f, 0.0f, 0.0f };
		squad.update(++world.tick);
		const auto settle = [&]() {
			for (int id : { 1, 2, 3 }) {
				int index = 0;
				squad.squad_member(id, index)->set_have_path(true);
			}
		};
		int index = 0;
		SquadMember &first = *squad.squad_member(1, index);
		SquadMember &second = *squad.squad_member(2, index);
		SquadMember &third = *squad.squad_member(3, index);
		settle();
		world.bots[2]->target = 77u;
		squad.shots_fired(2, { 0.0f, 0.0f, 1.0f });
		REQUIRE(squad.fire_records().size() == 1u);
		const SquadCoordinator::SquadMemberFire &fire = squad.fire_records().front();
		CHECK(fire.expires == world.tick + kSquadFireRecordTicks);
		CHECK(fire.target == 77u);
		CHECK(fire.position.x == 4.0f);
		CHECK_FALSE(first.have_path());
		CHECK(first.force_path_update());
		world.bots[2]->target = kNoHandle;

		settle();
		world.players[2]->body.where = { 5.0f, 0.0f, 0.0f };
		squad.update(++world.tick);
		settle();
		world.tick += 3;
		squad.shots_fired(2, { 0.2f, 0.0f, 1.0f });
		CHECK(first.have_path());
		CHECK(fire.direction.x == 0.2f);
		CHECK(fire.repath_direction.x == 0.0f);
		CHECK(fire.latest_position.x == 5.0f);
		CHECK(fire.position.x == 4.0f);
		CHECK(fire.expires == world.tick + kSquadFireRecordTicks);
		squad.shots_fired(2, { 1.0f, 0.0f, 0.1f });
		CHECK_FALSE(first.have_path());
		CHECK(fire.repath_direction.x == 1.0f);
		CHECK(squad.firing_dir(second).x == 1.0f);
		CHECK(squad.firing_dir(second).z == 0.1f);
		CHECK(squad.firing_dir(first) == Vec3{ 1.0f, 0.0f, 0.0f });

		float d = -1.0f;
		CHECK(squad.closest_firing_member(second, d) == nullptr);
		CHECK(d == -1.0f);
		CHECK(squad.closest_firing_member(third, d) == &second);
		CHECK(d == doctest::Approx(16.0f));
		squad.shots_fired(3, { 1.0f, 0.0f, 0.0f });
		CHECK(squad.closest_firing_member(second, d) == &third);
		world.players[3]->alive = false;
		d = -1.0f;
		CHECK(squad.closest_firing_member(second, d) == nullptr);
		CHECK(d == -1.0f);
		world.players[3]->alive = true;
		squad.formation().leave_formation(third.member_index());
		CHECK(squad.closest_firing_member(second, d) == nullptr);

		bf3::ai::test::Knowledge k;
		bf3::ai::test::FakeObject gear;
		gear.arms.list = { &gear.rifle, &gear.pistol };
		const uint32_t handle = k.factory.request_information_real(
				kNoHandle, &gear, 1u << uint32_t(InformationType::Soldier), 0.5f, k.timer.tick, 30);
		REQUIRE(k.factory.request_information_plug_in(handle, PlugInRequest::Armament, true));
		SquadServices armed = world.services();
		armed.information = &k.information;
		SquadManager shooters(armed);
		Player &shooter = world.add(9, true, { 0.0f, 0.0f, 0.0f });
		shooter.body.handles[1] = handle;
		shooters.add_squad_member(9, 1);
		SquadCoordinator &own = *shooters.squad_from_player(9, 1);
		own.update(++world.tick);
		gear.rifle.kind = 1;
		shooters.shots_fired(9, 1, { 1.0f, 0.0f, 0.0f });
		CHECK_FALSE(own.any_firing());
		gear.rifle.kind = 0;
		shooters.shots_fired(9, 1, { 1.0f, 0.0f, 0.0f });
		CHECK(own.is_firing(9));
	}

	TEST_CASE("SquadMember assist (OpenBF2 @c47317b): a member who is not firing assists the closest other shooter "
			  "within 75 m at a valid point beside him, four of his radii along his firing direction turned 0.436 to "
			  "1.221 rad to the member's side; a new shooter drops the path, no valid point or a far shooter gives "
			  "none; moveToAssistSquadMember paths there only without a path") {
		World world;
		PatrolArea patrol;
		PatrolWaypointAreas areas;
		areas.area = &patrol;
		SquadPatrolCounts counts;
		AIRandom random(AIRandom::seed_for(3, 1));
		SquadServices services = world.services();
		services.waypoint_areas = &areas;
		services.patrol = &counts;
		services.random = &random;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1, 2, 3 }, { 0.0f, 0.0f, 0.0f });
		world.players[2]->body.where = { 10.0f, 0.0f, 0.0f };
		world.players[2]->body.reach = 0.5f;
		world.players[3]->body.where = { 16.0f, 0.0f, 0.0f };
		squad.update(++world.tick);
		int index = 0;
		SquadMember &shooter = *squad.squad_member(2, index);
		SquadMember &helper = *squad.squad_member(3, index);
		Vec3 at{};
		CHECK(helper.assist_firing_squad_member(at) == nullptr);
		squad.shots_fired(2, { 0.0f, 0.0f, 1.0f });
		CHECK(shooter.assist_firing_squad_member(at) == nullptr);
		helper.set_have_path(true);
		REQUIRE(helper.assist_firing_squad_member(at) == &shooter);
		CHECK(helper.assist_member() == &shooter);
		CHECK_FALSE(helper.have_path());
		const float along = (at.x - 10.0f) * 0.0f + at.z * 1.0f;
		const float off = at.x - 10.0f;
		const float reach = 0.5f * 4.0f;
		CHECK(std::hypot(off, at.z) >= reach - 1e-4f);
		CHECK(std::hypot(off, at.z) <= reach + 0.4f * 2.0f + 1.0f + 1e-4f);
		CHECK(off > 0.0f);
		CHECK(std::atan2(off, along) >= 0.436329991f - 1e-4f);
		CHECK(std::atan2(off, along) <= 0.436329991f + 0.785398006f + 1e-4f);

		const uint64_t laid = counts.slot_paths;
		helper.set_have_path(true);
		helper.move_to_assist_squad_member(shooter, at);
		CHECK(counts.slot_paths == laid);
		helper.set_have_path(false);
		helper.move_to_assist_squad_member(shooter, at);
		CHECK(counts.slot_paths == laid + 1u);
		CHECK(helper.have_path());
		CHECK(helper.ordered_goal() == at);

		world.invalid_x = -1.0e9f;
		CHECK(helper.random_assist_pos(shooter, { 10.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }) == Vec3{});
		CHECK(helper.assist_firing_squad_member(at) == nullptr);
		CHECK(helper.assist_member() == nullptr);
		world.invalid_x = 1.0e9f;
		world.players[3]->body.where = { 90.0f, 0.0f, 0.0f };
		squad.update(++world.tick);
		CHECK(helper.assist_firing_squad_member(at) == nullptr);
	}

	TEST_CASE(
			"SquadCoordinator maneuvers (OpenBF2 @c47317b): two bots firing on the ground within 90 m alternate fire, "
			"the first half holding 1.5 s when it faces a target beyond 40 m, then a 1 to 3 s pause and the second "
			"half; a commander's accepted mission on a status-1 area 50 to 173 m off flanks once at 65 % to the "
			"area's closest flanking pair; with no maneuver every bot may fire") {
		World world;
		Knowledge knowledge;
		SquadPatrolCounts counts;
		AIRandom random(AIRandom::seed_for(9, 1));
		SquadServices services = world.services();
		services.information = &knowledge.information;
		services.patrol = &counts;
		services.random = &random;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1, 2, 3 }, { 0.0f, 0.0f, 0.0f });
		Soldier enemy;
		enemy.where = { 0.0f, 0.0f, 60.0f };
		const uint32_t target = knowledge.record(enemy, 1);
		for (const int id : { 1, 2, 3 }) {
			Soldier &body = world.players[id]->body;
			body.where = { float(id), 0.0f, 0.0f };
			body.transform.forward = { 0.0f, 0.0f, 1.0f };
			knowledge.record(body, 1);
			world.bots[id]->target = target;
		}
		squad.update(++world.tick);
		CHECK(squad.squad_maneuver() == 0);
		world.bots[1]->firing = true;
		squad.update(++world.tick);
		CHECK(squad.squad_maneuver() == 0);
		world.bots[2]->firing = true;
		world.bots[3]->firing = true;
		squad.update(++world.tick);
		CHECK(squad.squad_maneuver() == 1);
		CHECK(counts.alternate_fire == 1u);
		CHECK(counts.fire_holds == 1u);
		int held = 0;
		for (const int id : { 1, 2, 3 }) {
			held += world.bots[id]->allow_fire ? 0 : 1;
		}
		CHECK(held == 1);
		squad.update(++world.tick);
		CHECK(counts.fire_holds == 1u);
		world.tick += sim::seconds_to_ticks(1.5f);
		squad.update(world.tick);
		for (const int id : { 1, 2, 3 }) {
			CHECK(world.bots[id]->allow_fire);
		}
		world.tick += sim::seconds_to_ticks(3.0f);
		squad.update(world.tick);
		held = 0;
		for (const int id : { 1, 2, 3 }) {
			held += world.bots[id]->allow_fire ? 0 : 1;
		}
		CHECK(held == 2);
		CHECK(counts.fire_holds == 3u);
		enemy.where = { 0.0f, 0.0f, 30.0f };
		world.tick += sim::seconds_to_ticks(8.0f);
		squad.update(world.tick);
		world.tick += sim::seconds_to_ticks(8.0f);
		squad.update(world.tick);
		CHECK(counts.fire_holds == 3u);
		for (const int id : { 1, 2, 3 }) {
			world.bots[id]->firing = false;
		}
		squad.update(++world.tick);
		CHECK(squad.squad_maneuver() == 0);
		for (const int id : { 1, 2, 3 }) {
			CHECK(world.bots[id]->allow_fire);
		}

		Region region;
		region.owner = 1;
		region.centre = { 0.0f, 100.0f };
		region.low = { -10.0f, 0.0f, 90.0f };
		region.high = { 10.0f, 0.0f, 110.0f };
		world.closest = &region;
		squad.request_mission(SquadOrder::Attack, { 0.0f, 0.0f, 100.0f }, &region);
		squad.update(++world.tick);
		REQUIRE(squad.mission_status() == SquadMissionStatus::Accepted);
		squad.update(++world.tick);
		CHECK(squad.squad_maneuver() == 2);
		CHECK(counts.flank_draws == 1u);
		CHECK(counts.flanks == 0u);
		CHECK_FALSE(squad.have_flanking_coords());
		squad.update(++world.tick);
		CHECK(counts.flank_draws == 1u);

		region.flanks.push_back({ { 20.0f, 0.0f, 50.0f }, { 20.0f, 0.0f, 90.0f } });
		int flanked = 0;
		for (int round = 0; round < 12; ++round) {
			squad.un_assign_squad();
			squad.update(++world.tick);
			squad.request_mission(SquadOrder::Attack, { 0.0f, 0.0f, 100.0f }, &region);
			squad.update(++world.tick);
			squad.update(++world.tick);
			if (squad.have_flanking_coords()) {
				++flanked;
				std::vector<Vec3> coords;
				squad.flanking_coords(coords);
				REQUIRE(coords.size() == 2u);
				CHECK(coords[0].z == 50.0f);
				CHECK(coords[1].z == 90.0f);
			}
		}
		CHECK(flanked > 0);
		CHECK(counts.flanks == uint64_t(flanked));
		CHECK(counts.flank_draws == 13u);
	}

	TEST_CASE(
			"SquadCoordinator::squadManeuverDynamicFlank (OpenBF2 @c47317b, no caller): once per flank, at 30 % (60 % "
			"out of sight) the leader gets a point half-way along the line to the goal turned 0.781 rad and one half "
			"the distance further along it, each moved within a quarter of the distance when not valid or on water; "
			"canSeePos looks 1 m above both points past the squad's objects") {
		World world;
		int flanked = 0;
		for (int seed = 1; seed <= 24; ++seed) {
			AIRandom random(AIRandom::seed_for(uint64_t(seed), 1));
			SquadServices services = world.services();
			services.random = &random;
			world.blocked = seed % 2 == 0;
			SquadCoordinator squad(services, 0, 0);
			join_bots(world, squad, { 100 + seed * 4, 101 + seed * 4 }, { 0.0f, 0.0f, 0.0f });
			squad.assign_squad(nullptr, { 0.0f, 0.0f, 80.0f }, SquadOrder::Attack, SquadMissionStatus::Accepted);
			squad.update(++world.tick);
			CHECK(squad.can_see_pos({}, { 0.0f, 0.0f, 80.0f }) == !world.blocked);
			SquadMember &leader = *squad.squad_member(squad.formation().squad_member_index_at_slot(0));
			leader.set_have_path(true);
			squad.squad_maneuver_dynamic_flank();
			if (!squad.have_flanking_coords()) {
				CHECK(leader.have_path());
				continue;
			}
			++flanked;
			CHECK_FALSE(leader.have_path());
			std::vector<Vec3> coords;
			squad.flanking_coords(coords);
			REQUIRE(coords.size() == 2u);
			CHECK(std::hypot(coords[0].x, coords[0].z) == doctest::Approx(40.0f));
			CHECK(std::fabs(std::atan2(coords[0].x, coords[0].z)) == doctest::Approx(0.781f));
			CHECK(coords[1].z - coords[0].z == doctest::Approx(40.0f));
			CHECK(coords[1].x == doctest::Approx(coords[0].x));
			const bool once = squad.have_flanking_coords();
			leader.set_have_path(true);
			squad.squad_maneuver_dynamic_flank();
			CHECK(once);
			CHECK(leader.have_path());
		}
		CHECK(flanked > 0);
		world.blocked = false;

		AIRandom random(AIRandom::seed_for(2, 1));
		SquadServices services = world.services();
		services.random = &random;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 300 }, { 0.0f, 0.0f, 0.0f });
		const SquadMember &member = *squad.squad_member(0);
		world.ground = 3.0f;
		Vec3 spot{ 5.0f, 9.0f, 5.0f };
		CHECK(squad.random_valid_flank_pos(member, 10.0f, spot));
		CHECK(spot == Vec3{ 5.0f, 9.0f, 5.0f });
		world.material = 4;
		CHECK(squad.is_pos_on_water(member, spot));
		CHECK_FALSE(squad.random_valid_flank_pos(member, 10.0f, spot));
		world.material = 1;
		world.invalid_x = 4.0f;
		CHECK(squad.random_valid_flank_pos(member, 10.0f, spot));
		CHECK(spot.x < 4.0f);
		CHECK(spot.x >= -5.0f);
		CHECK(std::fabs(spot.z - 5.0f) <= 10.0f);
		CHECK(spot.y == 3.0f);
		Vec3 target{};
		CHECK(squad.squad_mission_target_pos(target));
	}

	TEST_CASE("SquadCoordinator: orders, fire records, repair requests and strategic strength") {
		World world;
		InformationManager information;
		SquadServices services = world.services();
		services.information = &information;
		SquadCoordinator squad(services, 0, 0);
		join_bots(world, squad, { 1, 2 }, { 0.0f, 0.0f, 0.0f });

		Area area;
		squad.assign_squad(&area, { 50.0f, 0.0f, 50.0f }, SquadOrder::Attack, SquadMissionStatus::Accepted);
		CHECK(squad.is_squad_assigned_to_area(3));
		squad.update(++world.tick);
		CHECK(world.bots[1]->goal.kind == SquadGoalKind::SquadTarget);
		CHECK(world.bots[1]->goal.position.x == 50.0f);
		CHECK_FALSE(squad.is_squad_taking_flag());
		world.players[2]->body.where = { 45.0f, 0.0f, 45.0f };
		squad.update(++world.tick);
		CHECK(squad.is_squad_taking_flag());
		area.owner_status = 0;
		squad.update(++world.tick);
		CHECK_FALSE(squad.is_squad_assigned_to_any_area());
		CHECK(squad.mission_status() == SquadMissionStatus::None);
		CHECK(squad.order() == SquadOrder::None);

		squad.shots_fired(2, { 1.0f, 0.0f, 0.0f });
		squad.shots_fired(2, { 1.0f, 0.0f, 0.0f });
		REQUIRE(squad.fire_records().size() == 1);
		squad.update(++world.tick);
		CHECK(squad.fire_records().size() == 1);
		world.players[2]->body.where = { 51.0f, 0.0f, 45.0f };
		squad.update(++world.tick);
		CHECK(squad.fire_records().empty());
		CHECK(squad.squad_member(1)->force_path_update());
		squad.shots_fired(2, { 1.0f, 0.0f, 0.0f });
		world.tick += kSquadFireRecordTicks + 1;
		squad.update(world.tick);
		CHECK(squad.fire_records().empty());

		squad.request_repair({ 1.0f, 2.0f, 3.0f }, world.tick);
		squad.confirm_repair_request();
		squad.update(world.tick + kSquadRepairRequestTicks);
		CHECK(squad.is_repair_requested());
		CHECK(squad.have_confirmed_repair_request());
		squad.update(world.tick + kSquadRepairRequestTicks + 1);
		CHECK_FALSE(squad.is_repair_requested());
		CHECK_FALSE(squad.have_confirmed_repair_request());

		CHECK(squad.strategic_strength(0) == 0);
		Knowledge knowledge;
		services.information = &knowledge.information;
		SquadCoordinator strong(services, 0, 1);
		for (const int id : { 1, 2 }) {
			Soldier &body = world.players[id]->body;
			body.with_unit = true;
			knowledge.record(body, 1);
			strong.add_squad_member(*world.players[id]);
		}
		CHECK(strong.strategic_strength(0) == 8);
		CHECK(strong.strategic_strength(1) == 16);
		world.players[2]->down = true;
		CHECK(strong.strategic_strength(1) == 8);
		CHECK(strong.strategic_strength(kStrategicStrengthCount) == 0);
	}

	TEST_CASE("MaterialManager and MapProperties: OpenBF2's default costs, material names and slope limits") {
		MaterialManager materials;
		CHECK_FALSE(materials.is_valid_material(kMaterialInvalid));
		CHECK(materials.material_cost(kMaterialInvalid) == -1.0f);
		CHECK(materials.is_valid_material(kMaterialGround));
		CHECK(materials.material_cost(kMaterialRoad) == 1.0f);
		CHECK(materials.material_cost(kMaterialDangerObject) == 1000.0f);
		CHECK(materials.material_cost(kMaterialOtherDangerObject) == 1.0f);
		CHECK(materials.material_cost(kMaterialBothDangerObject) == 1000.0f);
		CHECK_FALSE(materials.is_valid_material(kMaterialCount));
		materials.set_material_cost(kMaterialShallows, -1.0f);
		CHECK_FALSE(materials.is_valid_material(kMaterialShallows));
		CHECK(parse_material("deepwater") == kMaterialDeepWater);
		CHECK(parse_material("BothDangerObject") == kMaterialBothDangerObject);
		CHECK(parse_material("NumberOfMaterials") == kMaterialCount);
		CHECK_FALSE(parse_material("Lava").has_value());

		MapProperties map;
		CHECK(map.head_clearance() == 2.0f);
		CHECK(map.allowed_height_diff() == 2.5f);
		CHECK(map.is_valid_ground_mesh({ 0.0f, 0.01f, 1.0f }, kMaterialGround));
		map.set_max_slope(0.5f);
		CHECK(map.max_slope() == doctest::Approx(0.5f));
		CHECK(map.is_valid_ground_mesh({ 0.0f, std::cos(0.4f), std::sin(0.4f) }, kMaterialGround));
		CHECK_FALSE(map.is_valid_ground_mesh({ 0.0f, std::cos(0.6f), std::sin(0.6f) }, kMaterialGround));
	}

	TEST_CASE("ClusterGraph: the cheapest cluster path weighs portal costs by the entered cluster's material") {
		std::vector<Cluster> clusters(5);
		clusters[0] = { 0, 1, 0, 2, kMaterialGround };
		clusters[1] = { 1, 1, 2, 2, kMaterialGround };
		clusters[2] = { 2, 1, 4, 2, kMaterialDangerObject };
		clusters[3] = { 3, 1, 6, 2, kMaterialRoad };
		clusters[4] = { 4, 1, 8, 0, kMaterialGround };
		std::vector<ClusterPortal> portals = {
			{ { 1, 0, 0 }, 1 },
			{ { 0, 0, 1 }, 2 },
			{ { 1, 0, 0 }, 0 },
			{ { 2, 0, 0 }, 3 },
			{ { 0, 0, 1 }, 0 },
			{ { 0, 0, 2 }, 3 },
			{ { 2, 0, 0 }, 1 },
			{ { 0, 0, 2 }, 2 },
		};
		std::vector<float> costs = { 10.0f, 4.0f, 10.0f, 10.0f, 4.0f, 4.0f, 10.0f, 4.0f };
		ClusterGraph graph;
		CHECK_FALSE(graph.assign(clusters, { 0, 1, 2, 3, 4 }, portals, { 1.0f }).ok());
		std::vector<ClusterPortal> stray = portals;
		stray[3].to_cluster = 9;
		CHECK_FALSE(graph.assign(clusters, { 0, 1, 2, 3, 4 }, stray, costs).ok());
		CHECK_FALSE(graph.assign(clusters, { 0, 1, 2 }, portals, costs).ok());
		REQUIRE(graph.assign(clusters, { 0, 1, 2, 3, 4 }, portals, costs).ok());
		CHECK(graph.number_of_clusters() == 5);
		CHECK(graph.cluster_portal(1, 1).to_cluster == 3);
		CHECK(graph.portal_cost(2, 1) == 4.0f);

		MaterialManager materials;
		ClusterNodeManager nodes;
		std::vector<uint32_t> path;
		CHECK(graph.shortest_path(0, 3, materials, nodes, path) == doctest::Approx(20.0f));
		CHECK(path == std::vector<uint32_t>{ 0, 1, 3 });
		materials.set_material_cost(kMaterialDangerObject, 1.0f);
		CHECK(graph.shortest_path(0, 3, materials, nodes, path) == doctest::Approx(8.0f));
		CHECK(path == std::vector<uint32_t>{ 0, 2, 3 });
		materials.set_material_cost(kMaterialRoad, 3.0f);
		CHECK(graph.shortest_path(0, 3, materials, nodes, path) == doctest::Approx(16.0f));
		CHECK(path == std::vector<uint32_t>{ 0, 2, 3 });
		CHECK(graph.shortest_path(3, 0, materials, nodes, path) == doctest::Approx(8.0f));
		CHECK(path == std::vector<uint32_t>{ 3, 2, 0 });
		CHECK(graph.shortest_path(0, 4, materials, nodes, path) == -1.0f);
		CHECK(path.empty());
		CHECK(graph.shortest_path(2, 2, materials, nodes, path) == 0.0f);
		CHECK(path == std::vector<uint32_t>{ 2 });
		materials.set_material_cost(kMaterialDangerObject, -1.0f);
		CHECK(graph.shortest_path(0, 3, materials, nodes, path) == doctest::Approx(40.0f));
		CHECK(path == std::vector<uint32_t>{ 0, 1, 3 });
		CHECK(graph.shortest_path(0, 2, materials, nodes, path) == -1.0f);
		graph.clean();
		CHECK(graph.number_of_clusters() == 0);
	}

	TEST_CASE("ClusterNodeManager: open and closed records hash by cluster and recycle through the free list") {
		ClusterNodeManager nodes;
		const int32_t a = nodes.new_oc_data(7);
		const int32_t b = nodes.new_oc_data(7 + int(ClusterNodeManager::kOCDataBuckets));
		const int32_t c = nodes.new_oc_data(8);
		CHECK(nodes.live_count() == 3);
		CHECK(nodes.find(7) == a);
		CHECK(nodes.find(7 + int(ClusterNodeManager::kOCDataBuckets)) == b);
		CHECK(nodes.find(8) == c);
		CHECK(nodes.find(9) == -1);
		nodes.recycle_oc_data(a);
		CHECK(nodes.find(7) == -1);
		CHECK(nodes.find(7 + int(ClusterNodeManager::kOCDataBuckets)) == b);
		CHECK(nodes.live_count() == 2);
		CHECK(nodes.new_oc_data(11) == a);
		CHECK(nodes.capacity() == 3);
		nodes.reset();
		CHECK(nodes.live_count() == 0);
		CHECK(nodes.find(8) == -1);
		nodes.new_oc_data(1);
		nodes.new_oc_data(2);
		nodes.new_oc_data(3);
		CHECK(nodes.capacity() == 3);
	}

	TEST_CASE("VehicleOccupancy: a vehicle is occupied when its primary or any seat is, resolved from a seat") {
		Knowledge knowledge;
		Soldier vehicle;
		Soldier driver;
		Soldier gunner;
		for (Soldier *part : { &vehicle, &driver, &gunner }) {
			part->with_unit = true;
		}
		vehicle.seats = { &driver, &gunner };
		driver.primary = false;
		driver.owner = &vehicle;
		const uint32_t hull = knowledge.record(vehicle, 1);
		const uint32_t seat = knowledge.record(driver, 1);
		knowledge.record(gunner, 1);
		const InformationManager &information = knowledge.information;
		CHECK_FALSE(vehicle_occupied(information, hull, 1));
		gunner.occupied = true;
		CHECK(vehicle_occupied(information, hull, 1));
		CHECK(vehicle_occupied(information, seat, 1));
		gunner.occupied = false;
		vehicle.occupied = true;
		CHECK(vehicle_occupied(information, seat, 1));
		CHECK_FALSE(vehicle_occupied(information, kNoHandle, 1));
		CHECK_FALSE(vehicle_occupied(information, 0, 1));
		Soldier wreck;
		const uint32_t bare = knowledge.record(wreck, 1);
		CHECK_FALSE(vehicle_occupied(information, bare, 1));
	}

	TEST_CASE("AerialHeightMap: every 16 m cell holds the ceiling of the field's maximum and survives a round trip") {
		struct Field final : AerialHeightSource {
			float height(float p_x, float p_z) const override {
				const float spike = (p_x == 5.0f && p_z == 21.0f) ? 50.2f : 0.0f;
				return 0.25f * (p_x + 32.0f) + 0.1f * p_z + spike;
			}
		};
		AerialHeightMap map;
		CHECK(map.empty());
		CHECK(map.ground_height(0.0f, 0.0f) == kMissingGroundHeight);
		map.create_height_map({ -32.0f, 0.0f, 64.0f, 48.0f }, Field{}, 17);
		REQUIRE(map.width() == 4);
		REQUIRE(map.height() == 3);
		CHECK(map.cell_size() == 16.0f);
		for (int cz = 0; cz < 3; ++cz) {
			for (int cx = 0; cx < 4; ++cx) {
				float highest = 0.25f * (16.0f * float(cx) + 16.0f) + 0.1f * (16.0f * float(cz) + 16.0f);
				if (cx == 2 && cz == 1) {
					highest = std::max(highest, 0.25f * 37.0f + 2.1f + 50.2f);
				}
				const float x = -32.0f + 16.0f * float(cx) + 8.0f;
				const float z = 16.0f * float(cz) + 8.0f;
				CHECK(map.ground_height(x, z) == std::ceil(highest));
			}
		}
		CHECK(map.ground_height(5.0f, 21.0f) == 62.0f);
		CHECK(map.altitude({ 5.0f, 100.0f, 21.0f }) == 38.0f);
		CHECK(map.ground_height(-40.0f, 8.0f) == kMissingGroundHeight);
		CHECK(map.ground_height(8.0f, 48.5f) == kMissingGroundHeight);

		const std::vector<uint8_t> bytes = map.serialize();
		AerialHeightMap loaded;
		REQUIRE(loaded.deserialize(bytes).ok());
		CHECK(loaded.serialize() == bytes);
		CHECK(loaded.ground_height(5.0f, 21.0f) == 62.0f);
		CHECK(loaded.origin().x == -32.0f);
		const std::vector<uint8_t> cut(bytes.begin(), bytes.end() - 1);
		CHECK_FALSE(loaded.deserialize(cut).ok());
		CHECK_FALSE(loaded.deserialize(std::vector<uint8_t>(4, 0)).ok());
		CHECK(loaded.ground_height(5.0f, 21.0f) == 62.0f);
	}

	TEST_CASE("AILandingZoneManager: zones by name, one active zone, and a reset back to none") {
		AILandingZoneManager zones;
		CHECK(zones.number_of_landing_zones() == 0);
		CHECK(zones.active_zone_name() == std::string(kNoActiveLandingZone));
		REQUIRE(zones.create_landing_zone("north", { 1.0f, 2.0f, 3.0f }, 1) != nullptr);
		CHECK(zones.create_landing_zone("north", {}, 0) == nullptr);
		REQUIRE(zones.create_landing_zone("south", { 4.0f, 5.0f, 6.0f }, 2) != nullptr);
		CHECK(zones.number_of_landing_zones() == 2);
		CHECK(zones.landing_zone("south")->position.y == 5.0f);
		CHECK(zones.landing_zone("east") == nullptr);
		CHECK_FALSE(zones.set_active_zone("east"));
		CHECK(zones.set_active_zone("south"));
		CHECK(zones.active_zone_name() == "south");
		zones.reset();
		CHECK(zones.number_of_landing_zones() == 0);
		CHECK(zones.landing_zone("north") == nullptr);
		CHECK(zones.active_zone_name() == std::string(kNoActiveLandingZone));
	}

	TEST_CASE("BotSpawner: a held spawn group stays, an empty side refuses, a squad mate spawns at the nearest valid "
			  "point") {
		World world;
		SquadManager squads(world.services());
		AIRandom random(AIRandom::seed_for(0xB07ull, 1));
		random.init();
		SpawnField field;
		BotSpawner spawner({ &field, &squads, &random, nullptr });

		Player &held = world.add(1, true, {});
		HeldGroup holder;
		holder.inner = &held;
		Spawnee keeper;
		keeper.body = &holder;
		CHECK(spawner.find_suitable_spawn_group(0, keeper));
		CHECK(keeper.target_group == -2);
		Spawnee bot;
		bot.body = &held;
		CHECK_FALSE(spawner.find_suitable_spawn_group(0, bot));
		CHECK(bot.target_group == -1);
		CHECK(bot.target_kit == kKitNone);

		field.groups = { 1, 2, 3 };
		field.positions = { { 1, { 100.0f, 0.0f, 0.0f } }, { 2, { 10.0f, 0.0f, 0.0f } }, { 3, { 20.0f, 0.0f, 0.0f } } };
		field.invalid = { 2 };
		Player &leader = world.add(2, false, { 0.5f, 0.0f, 0.0f });
		SquadCoordinator &squad = squads.coordinator(1, 1);
		world.join_squad(1, leader);
		squad.add_squad_member(leader);
		world.join_squad(1, held);
		squad.add_squad_member(held);
		squad.update_squad_leader();
		squad.update(++world.tick);
		bot.member = squads.squad_member(1, 1);
		REQUIRE(bot.member != nullptr);
		const SpawnObjective *object = nullptr;
		CHECK(spawner.find_suitable_spawn_group(1, object, bot) == 3);
		CHECK(object == nullptr);
		CHECK(field.spawns_added == std::vector<int>{ 3 });
		leader.alive = false;
		CHECK(spawner.find_suitable_spawn_group(1, object, bot) == -1);
	}

	TEST_CASE("BotSpawner: control-point groups are weighted by strategic value, free strength and squad distance") {
		World world;
		SquadManager squads(world.services());
		AIRandom random(AIRandom::seed_for(0xB07ull, 2));
		random.init();
		SpawnField field;
		BotSpawner spawner({ &field, &squads, &random, nullptr });
		Objective rich;
		rich.area = 7;
		rich.where = { 0.0f, 100.0f };
		rich.value = 60.0f;
		Objective poor;
		poor.area = 8;
		poor.where = { 300.0f, 0.0f };
		poor.value = 2.0f;
		field.objectives = { { 7, &rich }, { 8, &poor } };
		field.groups = { 1, 2, 3 };
		field.positions = { { 1, { 0.0f, 0.0f, 90.0f } }, { 2, { 290.0f, 0.0f, 0.0f } },
			{ 3, { 50.0f, 0.0f, 50.0f } } };
		field.control_points = { { 1, 0 }, { 2, 1 } };
		Player &body = world.add(1, true, {});
		Spawnee bot;
		bot.body = &body;
		int rich_picks = 0;
		for (int i = 0; i < 200; ++i) {
			const SpawnObjective *object = nullptr;
			const int group = spawner.find_suitable_spawn_group(1, object, bot);
			REQUIRE((group == 1 || group == 2));
			CHECK(object == (group == 1 ? static_cast<const SpawnObjective *>(&rich) : &poor));
			CHECK(field.spawns_added.back() == group);
			rich_picks += group == 1 ? 1 : 0;
		}
		REQUIRE(spawner.point_weights().size() == 2);
		CHECK(spawner.point_weights()[0].weight == doctest::Approx(60.0f - 10.0f));
		CHECK(spawner.point_weights()[1].weight == 1.0f);
		CHECK(rich_picks > 180);
		CHECK(rich_picks < 200);
	}

	TEST_CASE("BotSpawner: kits follow the squad's medic, enemy armour, infantry pressure and damaged friendly "
			  "vehicles") {
		World world;
		SquadManager squads(world.services());
		AIRandom random(AIRandom::seed_for(0xB07ull, 3));
		random.init();
		Knowledge knowledge;
		AIInformationGrid grid(knowledge.information, 1, 8, 8, { -64.0f, -64.0f }, { 64.0f, 64.0f });
		SpawnField field;
		field.grid = &grid;
		BotSpawner spawner({ &field, &squads, &random, &knowledge.information });

		for (int i = 0; i < 300; ++i) {
			const int kit = spawner.random_kit();
			CHECK(kit != kKitMedic);
			CHECK((kit >= 0 && kit <= kKitAntiTank));
		}
		field.kits = { -1, -1, -1, -1, -1, 5 };
		CHECK(spawner.random_kit() == kKitNone);
		field.kits = { 0, 1, 2, 3, 4, 5, 6 };

		Player &leader = world.add(1, true, {});
		Player &member = world.add(2, true, {});
		squads.add_squad_member(1, 1);
		squads.add_squad_member(2, 1);
		Spawnee bot;
		bot.id = 2;
		bot.body = &member;
		bot.member = squads.squad_member(2, 1);
		REQUIRE(bot.member != nullptr);
		REQUIRE_FALSE(bot.member->is_squad_leader());
		CHECK(spawner.find_suitable_kit(nullptr, 1, bot) == kKitMedic);
		leader.kit = kKitMedic;
		CHECK(spawner.find_suitable_kit(nullptr, 1, bot) != kKitMedic);
		member.kit = kKitMedic;
		CHECK(spawner.find_suitable_kit(nullptr, 1, bot) == kKitMedic);
		member.kit = 0;

		Objective area;
		area.area = 4;
		area.where = { 10.0f, 10.0f };
		Soldier tank;
		tank.with_unit = true;
		tank.occupied = true;
		tank.strength_class = 1;
		tank.team = 2;
		grid.add_info(knowledge.record(tank, 1));
		CHECK(spawner.find_suitable_kit(&area, 1, bot) == kKitAntiTank);
		Spawnee rocket;
		rocket.id = 9;
		rocket.heading_to = 4;
		field.roster[9] = &rocket;
		field.dead[9] = { 0, kKitAntiTank };
		int anti_tank = 0;
		for (int i = 0; i < 120; ++i) {
			anti_tank += spawner.find_suitable_kit(&area, 1, bot) == kKitAntiTank ? 1 : 0;
		}
		CHECK(anti_tank < 50);

		Soldier jeep;
		jeep.with_unit = true;
		jeep.occupied = true;
		jeep.strength_class = 2;
		jeep.team = 1;
		jeep.hp = 30.0f;
		grid.add_info(knowledge.record(jeep, 1));
		CHECK(spawner.find_suitable_kit(&area, 1, bot) == kKitEngineer);
		Spawnee wrench;
		wrench.id = 10;
		wrench.heading_to = 4;
		field.roster[10] = &wrench;
		field.dead[10] = { 0, kKitEngineer };
		std::map<int, int> relieved;
		for (int i = 0; i < 100; ++i) {
			++relieved[spawner.find_suitable_kit(&area, 1, bot)];
		}
		CHECK(relieved.count(kKitMedic) == 0);
		CHECK(relieved[kKitEngineer] < 50);

		std::vector<std::unique_ptr<Soldier>> infantry;
		for (int i = 0; i < 2; ++i) {
			auto enemy = std::make_unique<Soldier>();
			enemy->with_unit = true;
			enemy->occupied = true;
			enemy->team = 2;
			enemy->where = { float(i), 0.0f, -float(i) };
			grid.add_info(knowledge.record(*enemy, 1));
			infantry.push_back(std::move(enemy));
		}
		std::map<int, int> pressure;
		for (int i = 0; i < 400; ++i) {
			++pressure[spawner.find_suitable_kit(&area, 1, bot)];
		}
		CHECK(pressure.size() == 4);
		for (const int kit : { 0, 2, 3, kKitEngineer }) {
			CHECK(pressure[kit] > 40);
		}
	}
}

namespace {

struct ControlPoints final : StrategicGame {
	std::vector<Vec3> points;
	bool control_point_info(uint32_t p_id, Vec3 &r_position, float &r_radius, bool &r_active) const override {
		if (p_id >= points.size()) {
			return false;
		}
		r_position = points[p_id];
		r_radius = 10.0f;
		r_active = true;
		return true;
	}
	int owner_of_control_point(uint32_t) const override { return 0; }
	bool control_point_takeable(uint32_t p_id) const override { return p_id < points.size(); }
	float control_point_take_over_counter(uint32_t) const override { return 1.0f; }
	float terrain_altitude(float, float) const override { return 0.0f; }
	int number_of_maps() const override { return 1; }
	bool polygon(const Vec3 &, int, uint32_t &, uint32_t &, Vec3 &) const override { return false; }
};

struct StrategicBot final : test::NullBot {
	StrategicBot() { player = 0; }
};

struct GameClock final : AiTimer {
	sim::Tick tick = 0;
	sim::Tick game_tick() const override { return tick; }
	double tick_seconds() const override { return 1.0; }
	double update_time() const override { return 0.0; }
};

struct KitGame final : SaiGame {
	int player = 0;
	int kit = 0;
	int tickets(int) const override { return 0; }
	int number_of_control_points(int) const override { return 0; }
	int spawn_kit(int p_player_id) const override { return p_player_id == player ? kit : -1; }
};

struct CommanderLog final : Commander {
	std::vector<std::string> calls;
	bool artillery = true;
	void note(const std::string &p_call, int p_side, int p_squad) {
		calls.push_back(p_call + " " + std::to_string(p_side) + " " + std::to_string(p_squad));
	}
	void apply_as_commander(int p_player, int p_side) override { note("apply", p_side, p_player); }
	void retire_as_commander(int p_side) override { note("retire", p_side, 0); }
	void give_attack_order(const Vec3 &, int p_squad, int p_side, uint16_t) override {
		note("attack", p_side, p_squad);
	}
	void give_move_order(const Vec3 &, int p_squad, int p_side, uint16_t) override { note("move", p_side, p_squad); }
	void give_defend_order(const Vec3 &, int p_squad, int p_side, uint16_t) override {
		note("defend", p_side, p_squad);
	}
	void send_attack_message(int p_side, int p_squad) override { note("attack message", p_side, p_squad); }
	void send_defend_message(int p_side, int p_squad) override { note("defend message", p_side, p_squad); }
	void fire_artillery(int p_side, int p_squad, const Vec2 &) override { note("fire", p_side, p_squad); }
	void send_uav(int p_side, int p_squad, const Vec2 &) override { note("uav", p_side, p_squad); }
	void drop_supply(int p_side, int p_squad, const Vec2 &) override { note("supply", p_side, p_squad); }
	void drop_vehicle(int p_side, int p_squad, const Vec2 &) override { note("vehicle", p_side, p_squad); }
	void deny_artillery_request(int p_side, int p_squad) override { note("deny artillery", p_side, p_squad); }
	bool game_has_artillery(int) const override { return artillery; }
	bool any_artillery_pieces_left(int) const override { return artillery; }
	void artillery_unavailable(int p_side, int p_squad) override { note("unavailable", p_side, p_squad); }
	void deny_supply_request(int p_side, int p_squad) override { note("deny supply", p_side, p_squad); }
	void deny_vehicle_drop_request(int p_side, int p_squad) override { note("deny vehicle", p_side, p_squad); }
	void deny_uav_request(int p_side, int p_squad) override { note("deny uav", p_side, p_squad); }
};

struct CommanderGameLog final : CommanderGame {
	std::vector<std::string> calls;
	bool pieces = false;
	void apply_for_commander(int p_side, int p_player) override {
		calls.push_back("apply " + std::to_string(p_side) + " " + std::to_string(p_player));
	}
	void resign_commander(int p_side) override { calls.push_back("resign " + std::to_string(p_side)); }
	void issue_commander_order(
			int p_side, int p_squad, CommanderOrder p_order, const Vec3 &p_position, uint16_t p_target) override {
		calls.push_back("order " + std::to_string(p_side) + " " + std::to_string(p_squad) + " " +
				std::to_string(int(p_order)) + " " + std::to_string(int(p_position.x)) + " " +
				std::to_string(p_target));
	}
	void post_request(CommanderRequest p_request, int p_side, const Vec2 &p_position) override {
		calls.push_back("post " + std::to_string(int(p_request)) + " " + std::to_string(p_side) + " " +
				std::to_string(int(p_position.y)));
	}
	void clear_request(int p_side, int p_squad, CommanderRequest p_request) override {
		calls.push_back("clear " + std::to_string(p_side) + " " + std::to_string(p_squad) + " " +
				std::to_string(int(p_request)));
	}
	void play_commander_message(int p_side, std::string_view p_name) override {
		calls.push_back("say " + std::to_string(p_side) + " " + std::string(p_name));
	}
	bool has_artillery_pieces(int) const override { return pieces; }
	bool have_any_artillery(int) const override { return !pieces; }
};

struct AreaHeat final : StrategyHeat {
	std::map<int, float> heat;
	float area_heat(const AIStrategicArea &p_area) const override {
		const auto found = heat.find(p_area.index());
		return found != heat.end() ? found->second : 0.0f;
	}
};

void form_squad(World &r_world, SquadManager &r_squads, int p_squad, std::initializer_list<int> p_ids, Vec3 p_where,
		bool p_human_leader = false) {
	bool first = true;
	for (const int id : p_ids) {
		Player &player = r_world.add(id, !(first && p_human_leader), p_where);
		r_world.join_squad(p_squad, player);
		r_squads.player_joins_squad(id, p_squad, 1);
		first = false;
	}
}

void place_squad(World &r_world, SquadManager &r_squads, int p_squad, Vec3 p_where) {
	SquadCoordinator &squad = r_squads.coordinator(1, p_squad);
	for (int i = 0; i < squad.number_of_squad_members(); ++i) {
		r_world.players[squad.squad_member(i)->player_id()]->body.where = p_where;
	}
	squad.update(++r_world.tick);
}

}

TEST_SUITE("ai-strategy") {
	TEST_CASE("StrategyManager: a created strategy is the one being edited, a duplicate clears it, forced per side, "
			  "reset clears") {
		StrategyManager manager;
		CHECK(manager.active_strategy_name() == "No Strategies");
		CHECK(manager.active_strategy() == nullptr);
		CHECK(manager.create_strategy("Hunt"));
		CHECK(manager.active_strategy_name() == "Hunt");
		CHECK(manager.create_strategy("Spread"));
		CHECK_FALSE(manager.create_strategy("Hunt"));
		CHECK(manager.active_strategy() == nullptr);
		CHECK(manager.active_strategy_name() == "NULL");
		CHECK(manager.set_active_strategy("Spread") == manager.strategy("Spread"));
		CHECK(manager.set_active_strategy("Nope") == nullptr);
		CHECK(manager.active_strategy_name() == "NULL");
		CHECK(manager.list_strategies() == "Hunt\nSpread\n");
		CHECK(manager.force_strategy("Spread", 1) == "Strategy is activated : Spread");
		CHECK(manager.force_strategy("Nope", 2) == "No active strategy chosen : Nope");
		CHECK(manager.force_strategy("Spread", 3) == "Side must be 1 or 2, current side: 3");
		REQUIRE(manager.forced_strategy(1) == manager.strategy("Spread"));
		CHECK(manager.forced_strategy(2) == nullptr);
		CHECK_FALSE(manager.set_prerequisite("p"));
		CHECK_FALSE(manager.add_required_preceding_strategy("Hunt"));
		manager.set_active_strategy("Spread");
		CHECK(manager.add_required_preceding_strategy("Hunt"));
		CHECK_FALSE(manager.add_required_preceding_strategy("Hunt"));
		CHECK_FALSE(manager.add_prohibited_preceding_strategy("Nope"));
		CHECK_FALSE(manager.add_condition("c"));
		CHECK(manager.create_prerequisite("p"));
		CHECK_FALSE(manager.create_prerequisite("p"));
		CHECK(manager.active_prerequisite_name() == "p");
		CHECK(manager.create_constant_condition("c", StrategyCondition::CompareType::Crisp,
				StrategyCondition::Compare::EqualGreater, StrategyCondition::Side::Friendly, StrategyCondition::Ticket,
				10.0f));
		CHECK(manager.active_condition_name() == "c");
		CHECK_FALSE(manager.create_homogenous_condition(
				"c", StrategyCondition::CompareType::Fuzzy, StrategyCondition::Compare::Equal, StrategyCondition::Air));
		CHECK(manager.active_condition() == nullptr);
		CHECK(manager.add_condition("c", 2.0f));
		CHECK(manager.active_prerequisite()->size() == 1);
		CHECK(manager.set_prerequisite("p"));
		manager.reset();
		CHECK(manager.active_strategy_name() == "No Strategies");
		CHECK(manager.active_prerequisite_name() == "No Prerequisites");
		CHECK(manager.strategy("Hunt") == nullptr);
		CHECK(manager.condition("c") == nullptr);
		CHECK(manager.forced_strategy(1) == nullptr);
	}

	TEST_CASE("StrategyCondition: crisp answers +-1, fuzzy the signed distance, squared fuzzy keeps the sign, and a "
			  "zero divisor answers OpenBF2's constants") {
		std::array<float, 44> friendly{};
		std::array<float, 44> enemy{};
		friendly[StrategyCondition::Ticket] = 30.0f;
		enemy[StrategyCondition::Ticket] = 10.0f;
		friendly[StrategyCondition::Air] = 4.0f;
		enemy[StrategyCondition::Air] = 0.0f;
		const auto homogeneous = [&](StrategyCondition::CompareType p_type, StrategyCondition::Compare p_compare,
										 StrategyCondition::Conditional p_conditional, float p_target) {
			SCHomogeneous condition("h", p_type, p_compare, p_conditional, p_target);
			return condition.compare(friendly.data(), enemy.data(), 1);
		};
		using CT = StrategyCondition::CompareType;
		using C = StrategyCondition::Compare;
		CHECK(homogeneous(CT::Crisp, C::Equal, StrategyCondition::Ticket, 20.0f) == 1.0f);
		CHECK(homogeneous(CT::Crisp, C::Difference, StrategyCondition::Ticket, 19.0f) == -1.0f);
		CHECK(homogeneous(CT::Crisp, C::EqualGreater, StrategyCondition::Ticket, 20.0f) == 1.0f);
		CHECK(homogeneous(CT::Crisp, C::EqualSmaller, StrategyCondition::Ticket, 19.0f) == -1.0f);
		CHECK(homogeneous(CT::Crisp, C::Quotient, StrategyCondition::Ticket, 3.0f) == 1.0f);
		CHECK(homogeneous(CT::Crisp, C::QuotientGreater, StrategyCondition::Air, 100.0f) == 1.0f);
		CHECK(homogeneous(CT::Crisp, C::QuotientSmaller, StrategyCondition::Air, 100.0f) == -1.0f);
		CHECK(homogeneous(CT::Crisp, C::Quotient, StrategyCondition::Air, 0.0f) == -1.0f);
		CHECK(homogeneous(CT::Fuzzy, C::Equal, StrategyCondition::Ticket, 25.0f) == -5.0f);
		CHECK(homogeneous(CT::Fuzzy, C::EqualGreater, StrategyCondition::Ticket, 25.0f) == -5.0f);
		CHECK(homogeneous(CT::Fuzzy, C::DifferenceSmaller, StrategyCondition::Ticket, 25.0f) == 5.0f);
		CHECK(homogeneous(CT::Fuzzy, C::QuotientSmaller, StrategyCondition::Ticket, 1.0f) == -2.0f);
		CHECK(homogeneous(CT::Fuzzy, C::QuotientGreater, StrategyCondition::Air, 1.0f) == 1000.0f);
		CHECK(homogeneous(CT::Fuzzy, C::Quotient, StrategyCondition::Air, 1.0f) == -1000.0f);
		CHECK(homogeneous(CT::FuzzySqr, C::EqualGreater, StrategyCondition::Ticket, 25.0f) == -25.0f);
		CHECK(homogeneous(CT::FuzzySqr, C::EqualGreater, StrategyCondition::Ticket, 17.0f) == 9.0f);

		SCConstant constant(
				"k", CT::Crisp, C::EqualGreater, StrategyCondition::Side::Enemy, StrategyCondition::Ticket, 4.0f, 6.0f);
		CHECK(constant.kind() == StrategyCondition::Kind::Constant);
		CHECK(constant.compare(friendly.data(), enemy.data(), 1) == 1.0f);
		constant.set_target_value(7.0f);
		CHECK(constant.compare(friendly.data(), enemy.data(), 1) == -1.0f);
		SCHeterogeneous mixed("x", CT::Fuzzy, C::EqualGreater, StrategyCondition::Side::Friendly,
				StrategyCondition::Ticket, StrategyCondition::Air, 0.0f);
		CHECK(mixed.compare(friendly.data(), enemy.data(), 1) == 26.0f);
		SCHeterogeneous across("y", CT::Fuzzy, C::EqualGreater, StrategyCondition::Side::Both,
				StrategyCondition::Ticket, StrategyCondition::Ticket, 0.0f);
		CHECK(across.compare(friendly.data(), enemy.data(), 1) == 20.0f);
	}

	TEST_CASE("StrategyPrerequisite and Strategy: required conditions veto, advisory ones clamp, abort conditions "
			  "count only for the running strategy, and the preceding rules gate the score") {
		std::array<float, 44> friendly{};
		std::array<float, 44> enemy{};
		friendly[StrategyCondition::NumberOfFriendlyAreas] = 3.0f;
		using CT = StrategyCondition::CompareType;
		using C = StrategyCondition::Compare;
		using Side = StrategyCondition::Side;
		SCConstant areas("areas", CT::Fuzzy, C::EqualGreater, Side::Friendly, StrategyCondition::NumberOfFriendlyAreas,
				0.0f, 1.0f);
		SCConstant few("few", CT::Fuzzy, C::EqualSmaller, Side::Friendly, StrategyCondition::NumberOfFriendlyAreas,
				0.0f, 1.0f);
		SCConstant abort("abort", CT::Crisp, C::EqualGreater, Side::Friendly, StrategyCondition::NumberOfFriendlyAreas,
				0.0f, 0.0f);
		abort.set_abort_condition(true);
		StrategyPrerequisite prerequisite("p");
		prerequisite.add_condition(&areas, 2.0f);
		prerequisite.add_condition(nullptr, 1.0f);
		prerequisite.add_condition(&few, 1.0f);
		prerequisite.add_condition(&abort, 10.0f);
		CHECK(prerequisite.size() == 3);
		few.set_strength(StrategyCondition::Strength::AdvisoryPositive);
		CHECK(prerequisite.evaluate(friendly.data(), enemy.data(), false, 1) == 4.0f);
		CHECK(prerequisite.evaluate(friendly.data(), enemy.data(), true, 1) == 14.0f);
		few.set_strength(StrategyCondition::Strength::Advisory);
		CHECK(prerequisite.evaluate(friendly.data(), enemy.data(), false, 1) == 2.0f);
		few.set_strength(StrategyCondition::Strength::Required);
		CHECK(prerequisite.evaluate(friendly.data(), enemy.data(), false, 1) == 0.0f);
		few.set_strength(StrategyCondition::Strength::RequiredNegative);
		CHECK(prerequisite.evaluate(friendly.data(), enemy.data(), false, 1) == 2.0f);

		Strategy attack("Attack");
		Strategy defend("Defend");
		CHECK(attack.aggression() == 0.5f);
		CHECK(attack.minimum_active_time() == 1e9f);
		CHECK(attack.calculate_prerequisite(friendly.data(), enemy.data(), nullptr, 1) == 0.0f);
		attack.set_prerequisite(&prerequisite);
		attack.set_prerequisite_weight(0.5f);
		CHECK(attack.calculate_prerequisite(friendly.data(), enemy.data(), &defend, 1) == 1.0f);
		CHECK(attack.calculate_prerequisite(friendly.data(), enemy.data(), &attack, 1) == 6.0f);
		CHECK(attack.add_prohibited_preceding_strategy(&defend));
		CHECK_FALSE(attack.add_prohibited_preceding_strategy(nullptr));
		CHECK(attack.calculate_prerequisite(friendly.data(), enemy.data(), &defend, 1) == 0.0f);
		CHECK(defend.add_required_preceding_strategy(&attack));
		defend.set_prerequisite(&prerequisite);
		CHECK(defend.calculate_prerequisite(friendly.data(), enemy.data(), nullptr, 1) == 0.0f);
		CHECK(defend.calculate_prerequisite(friendly.data(), enemy.data(), &attack, 1) == 2.0f);
		attack.set_abort_level(5.0f);
		attack.set_abort_condition(&prerequisite);
		CHECK(attack.calculate_abort_condition(friendly.data(), enemy.data(), &defend, 1) == 3.0f);

		CHECK(attack.strategic_objects_modifier(AIStrategicObject::Front) == 1.0f);
		attack.set_strategic_objects_modifier(AIStrategicObject::Front, 3.0f);
		attack.set_strategic_objects_modifier(AIStrategicObject::Front, 0.0f, StrategicStatus::Neutral);
		CHECK(attack.strategic_objects_modifier(AIStrategicObject::Front) == 2.0f);
		CHECK(attack.strategic_objects_modifiers(StrategicStatus::Hostile)[AIStrategicObject::Front] == 3.0f);
		CHECK(attack.specific_strategic_object_modifier(4) == 1.0f);
		attack.set_specific_strategic_object_modifier(4, 0.25f);
		attack.set_specific_strategic_object_modifier(-1, 9.0f);
		CHECK(attack.specific_strategic_object_modifier(2) == 1.0f);
		CHECK(attack.specific_strategic_object_modifier(4) == 0.25f);
		attack.clear_all_strategic_objects_modifiers();
		CHECK(attack.strategic_objects_modifier(AIStrategicObject::Front, StrategicStatus::Owned) == 1.0f);
		attack.set_tree_modifier(40, 2.0f);
		attack.set_tree_modifier(41, 3.0f);
		attack.set_tree_modifier(3, 5, 4.0f);
		attack.set_tree_modifier(3, 6, 5.0f);
		CHECK(attack.tree_modifier(40) == 2.0f);
		CHECK(attack.tree_modifier(3, 5) == 4.0f);
		CHECK(attack.temperature_tree_modifiers().combat_strength[55][5] == 1.0f);
	}

	TEST_CASE("SCArea and StrategyManager::complete: an area condition and a specific modifier resolve their area "
			  "by name once the areas exist") {
		AIStrategicObjectManager objects{ StrategicServices{} };
		REQUIRE(objects.create("north", { -10.0f, -10.0f }, { 0.0f, 0.0f }, 0.0f, 10.0f, std::string()));
		REQUIRE(objects.create("south", { 90.0f, -10.0f }, { 100.0f, 0.0f }, 0.0f, 10.0f, std::string()));
		StrategyManager manager(&objects);
		REQUIRE(manager.create_strategy("Hold"));
		CHECK(manager.add_specific_object_modifier("south", 0.5f));
		CHECK(manager.add_specific_object_modifier("west", 2.0f));
		REQUIRE(manager.create_area_condition("south owned", "south", StrategicStatus::Owned));
		CHECK_FALSE(manager.create_area_condition("south owned", "north", StrategicStatus::Owned));
		const StrategyCondition *condition = manager.condition("south owned");
		REQUIRE(condition != nullptr);
		CHECK(condition->kind() == StrategyCondition::Kind::Area);
		CHECK(condition->compare(nullptr, nullptr, 1) == -1.0f);
		manager.complete_conditions();
		manager.complete_strategies();
		CHECK(static_cast<const SCArea *>(condition)->object() == 1);
		CHECK(manager.strategy("Hold")->specific_strategic_object_modifier(1) == 0.5f);
		objects.strategic_object(1)->set_status(1, StrategicStatus::Owned);
		CHECK(condition->compare(nullptr, nullptr, 1) == 1.0f);
		CHECK(condition->compare(nullptr, nullptr, 2) == -1.0f);
	}

	TEST_CASE("AIStrategicObject: available, present and assigned units by side, owner side, priority, vehicle "
			  "groups and the assigned part of the wanted strength") {
		AIStrategicObjectManager objects{ StrategicServices{} };
		REQUIRE(objects.create("a", { -10.0f, -10.0f }, { 0.0f, 0.0f }, 2.0f, 10.0f, std::string()));
		AIStrategicObject &a = *objects.strategic_object(0);
		CHECK(a.register_available_attacker(3, 1));
		CHECK(a.register_available_attacker(5, 1));
		CHECK(a.register_available_defender(4, 2));
		CHECK(a.number_of_available_attackers(1) == 2);
		CHECK(a.number_of_available_bots(false, 2) == 1);
		CHECK(a.unregister_available_attacker(3, 1));
		CHECK_FALSE(a.unregister_available_attacker(3, 1));
		std::set<int>::iterator it = a.available_defenders(2).begin();
		CHECK(a.unregister_available_defender(it, 2));
		CHECK(it == a.available_defenders(2).end());
		CHECK_FALSE(a.unregister_available_defender(it, 2));
		CHECK(a.unregister_all_available_attackers(1) == 1);
		CHECK(a.set_as_present_unit(7, 1));
		CHECK_FALSE(a.set_as_present_unit(7, 1));
		CHECK(a.is_present_unit(7, 1));
		CHECK_FALSE(a.is_present_unit(7, 2));
		CHECK(a.remove_as_present_unit(7, 1));
		CHECK(a.number_of_present_units(1) == 0);
		CHECK(a.side() == 0);
		a.set_side(2);
		CHECK(a.side() == 2);
		CHECK(a.status(1) == StrategicStatus::Hostile);
		a.set_status(1, StrategicStatus::Neutral);
		a.reset_status();
		CHECK(a.status(1) == StrategicStatus::Hostile);
		a.set_side(0);
		CHECK(a.side() == 0);
		CHECK(a.status(2) == StrategicStatus::Owned);
		a.set_priority(4, 2);
		CHECK(a.priority(2) == 4);
		CHECK(a.priority(1) == 0);
		CHECK(a.is_allowed_vehicle_group(7));
		a.add_allowed_vehicle_group(2);
		CHECK(a.allowed_vehicle_groups() == 4);
		CHECK_FALSE(a.is_allowed_vehicle_group(7));
		CHECK(a.allows_some_vehicle_groups(6));
		CHECK_FALSE(a.allows_some_vehicle_groups(1));
		a.add_expelled_unit(3);
		CHECK(a.is_expelled_unit(3));
		CHECK(a.expelled_vehicle_types() == 8);
		CHECK(a.assigned_part_of_wanted_strength(1) == 1.0f);
		AIRandom random(7);
		random.init();
		Vec3 spot{};
		for (int i = 0; i < 32; ++i) {
			a.randomize_pos(1, 1.0f, random, spot);
			CHECK(std::abs(spot.x) <= 10.0f);
			CHECK(std::abs(spot.z) <= 10.0f);
			CHECK(spot.y == 2.0f);
			Vec3 around{ 5.0f, 1.0f, 5.0f };
			a.randomize_controlpoint_pos(4.0f, 2.0f, random, around);
			const float reach =
					std::sqrt((around.x - 5.0f) * (around.x - 5.0f) + (around.z - 5.0f) * (around.z - 5.0f));
			CHECK(reach >= 2.0f - 1e-4f);
			CHECK(reach <= 8.0f + 1e-4f);
			CHECK(around.y == 1.0f);
		}
	}

	TEST_CASE("AIStrategicArea: a strategy scales both temperatures by flag, status and specific modifiers; "
			  "defence need, attack cost and attack value follow OpenBF2's formulas") {
		struct Squads final : StrategicSquads {
			float distance = 50.0f;
			int squad_strengths(int, int, int) const override { return 0; }
			float distance_to_closest_squad(const Vec3 &, int) const override { return distance; }
			int closest_available_squad(const AIStrategicArea &, const Vec3 &, int, bool, int &) const override {
				return 0;
			}
		};
		Squads squads;
		StrategicServices services;
		services.squads = &squads;
		AIStrategicObjectManager objects(services);
		REQUIRE(objects.create("a", { -10.0f, -10.0f }, { 0.0f, 0.0f }, 0.0f, 10.0f, std::string()));
		REQUIRE(objects.create("b", { 90.0f, -10.0f }, { 100.0f, 0.0f }, 0.0f, 20.0f, std::string()));
		REQUIRE(objects.create("c", { -10.0f, 90.0f }, { 0.0f, 100.0f }, 0.0f, 30.0f, std::string()));
		REQUIRE(objects.add_two_way_neighbour("a", "b"));
		REQUIRE(objects.add_two_way_neighbour("a", "c"));
		AIStrategicArea &a = *objects.strategic_area("a");
		AIStrategicArea &b = *objects.strategic_area("b");
		AIStrategicArea &c = *objects.strategic_area("c");
		a.set_status(1, StrategicStatus::Owned);
		b.set_status(1, StrategicStatus::Hostile);
		c.set_status(1, StrategicStatus::Neutral);
		CHECK(a.is_neighbour(&b));
		CHECK_FALSE(b.is_neighbour(&c));
		CHECK_FALSE(a.is_neighbouring_object(&b));
		a.set_object_type_flags((1 << AIStrategicObject::Flank) | (1 << AIStrategicObject::Base));
		CHECK(a.has_object_type_flags((1 << AIStrategicObject::Flank) | (1 << AIStrategicObject::Base)));
		CHECK_FALSE(a.has_object_type_flags((1 << AIStrategicObject::Flank) | (1 << AIStrategicObject::Close)));

		Strategy strategy("Push");
		strategy.set_strategic_objects_modifier(AIStrategicObject::Front, 2.0f, StrategicStatus::Owned);
		strategy.set_strategic_objects_modifier(AIStrategicObject::Safe, 7.0f, StrategicStatus::Owned);
		strategy.set_strategic_objects_modifier(AIStrategicObject::Flank, 3.0f, StrategicStatus::Owned);
		strategy.set_strategic_objects_modifier(AIStrategicObject::Base, 0.5f, StrategicStatus::Hostile);
		strategy.set_strategic_objects_modifier(AIStrategicObject::Enemy, 4.0f, StrategicStatus::Hostile);
		strategy.set_strategic_objects_modifier(AIStrategicObject::NeutralType, 0.1f, StrategicStatus::Neutral);
		strategy.set_specific_strategic_object_modifier(0, 0.25f);
		CHECK(a.update_temperature(strategy, 1) == 15.0f);
		CHECK(a.security_sum(1) == 15.0f);
		CHECK(b.update_temperature(strategy, 1) == 80.0f);
		CHECK(c.update_temperature(strategy, 1) == doctest::Approx(3.0f));

		const float need = (2.0f - SCurve::calculate(0.0f)) * 15.0f * 1.5f;
		CHECK(a.calculate_defense_need(1) == doctest::Approx(need));
		CHECK(b.calculate_defense_need(1) == 0.0f);
		CHECK(b.calculate_attack_cost(1) == 0.0f);
		CHECK(b.calculate_attack_value(1) == doctest::Approx(100.0f / 50.0f * 80.0f * 1.25f));
		CHECK(c.calculate_attack_value(1) == doctest::Approx(100.0f / 50.0f * 3.0f * 1.25f));
		const float strengths[6] = { 1.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		const int counts[6] = { 1, 1, 0, 0, 0, 0 };
		b.battle_statistics(1).sample(strengths, counts);
		CHECK(b.calculate_attack_cost(1) == 6.0f);
		squads.distance = 0.5f;
		CHECK(b.calculate_attack_value(1) == -6.0f);
		CHECK(a.calculate_attack_value(1) == 0.0f);
		CHECK(a.changed_attack_defence(1) == 0);
		CHECK(a.tactical_status(1) == 25);
		CHECK(a.tactical_status(2) == 25);
		CHECK(a.tactical_status(0) == -1);
		CHECK(a.is_inside(Vec2{ 10.0f, -10.0f }));
		CHECK(a.is_inside(Vec3{ -5.0f, 40.0f, 5.0f }));
		CHECK_FALSE(a.is_inside(Vec2{ 10.5f, 0.0f }));
	}

	TEST_CASE("AIStrategicArea: distances relax over the neighbour graph, 1.1 into neutral and 5 into hostile areas, "
			  "and keep each route back to the area") {
		AIStrategicObjectManager objects{ StrategicServices{} };
		REQUIRE(objects.create("a", { -10.0f, -10.0f }, { 0.0f, 0.0f }, 0.0f, 10.0f, std::string()));
		REQUIRE(objects.create("b", { 90.0f, -10.0f }, { 100.0f, 0.0f }, 0.0f, 10.0f, std::string()));
		REQUIRE(objects.create("c", { 90.0f, 290.0f }, { 100.0f, 300.0f }, 0.0f, 10.0f, std::string()));
		REQUIRE(objects.create("d", { -10.0f, 290.0f }, { 0.0f, 300.0f }, 0.0f, 10.0f, std::string()));
		REQUIRE(objects.add_two_way_neighbour("a", "b"));
		REQUIRE(objects.add_two_way_neighbour("b", "c"));
		REQUIRE(objects.add_two_way_neighbour("c", "d"));
		REQUIRE(objects.add_two_way_neighbour("a", "d"));
		AIStrategicArea &a = *objects.strategic_area("a");
		const AIStrategicArea &c = *objects.strategic_area("c");
		const AIStrategicArea &d = *objects.strategic_area("d");
		objects.strategic_area("b")->set_status(1, StrategicStatus::Neutral);
		objects.strategic_area("d")->set_status(1, StrategicStatus::Hostile);
		objects.strategic_area("c")->set_status(1, StrategicStatus::Owned);
		a.validate_distances(1);
		const std::list<AreaDistanceInfo> &distances = a.distances(1);
		REQUIRE(distances.size() == 4);
		std::vector<std::pair<std::string, float>> got;
		for (const AreaDistanceInfo &info : distances) {
			got.emplace_back(static_cast<const AIStrategicArea *>(info.area)->name(), info.distance);
			CHECK(info.vehicle_groups == 1);
		}
		CHECK(got[0].first == "a");
		CHECK(got[0].second == 0.0f);
		CHECK(got[1].first == "b");
		CHECK(got[1].second == doctest::Approx(110.0f));
		CHECK(got[2].first == "c");
		CHECK(got[2].second == doctest::Approx(410.0f));
		CHECK(got[3].first == "d");
		CHECK(got[3].second == doctest::Approx(910.0f));
		const std::list<const AIStrategicObject *> *route = a.route(1, 0, &d);
		REQUIRE(route != nullptr);
		CHECK(std::vector<const AIStrategicObject *>(route->begin(), route->end()) ==
				std::vector<const AIStrategicObject *>{ &d, &c, objects.strategic_area("b"), &a });
		CHECK(a.route(1, 1, &d) == nullptr);
		CHECK(a.route(2, 0, &d) == nullptr);
	}

	TEST_CASE("Sai: the strategy is scored from the state arrays and drawn by score, a forced one wins, and a change "
			  "frees the objects' available bots and restarts the strategy's clock") {
		AIStrategicObjectManager objects{ StrategicServices{} };
		REQUIRE(objects.create("a", { -10.0f, -10.0f }, { 0.0f, 0.0f }, 0.0f, 10.0f, std::string()));
		StrategyManager manager(&objects);
		using CT = StrategyCondition::CompareType;
		using C = StrategyCondition::Compare;
		REQUIRE(manager.create_constant_condition("always", CT::Fuzzy, C::EqualGreater,
				StrategyCondition::Side::Friendly, StrategyCondition::UnitConstant, 0.0f));
		REQUIRE(manager.create_constant_condition("areas", CT::Crisp, C::EqualGreater,
				StrategyCondition::Side::Friendly, StrategyCondition::NumberOfFriendlyAreas, 1.0f));
		REQUIRE(manager.create_prerequisite("strong"));
		REQUIRE(manager.add_condition("always", 3.0f));
		REQUIRE(manager.create_prerequisite("owner"));
		REQUIRE(manager.add_condition("areas", 1.0f));
		REQUIRE(manager.create_strategy("Defend"));
		REQUIRE(manager.set_prerequisite("owner"));
		REQUIRE(manager.create_strategy("Attack"));
		REQUIRE(manager.set_prerequisite("strong"));
		manager.strategy("Attack")->set_aggression(0.8f);
		GameClock clock;
		clock.tick = 100;
		AIRandom random(11);
		random.init();
		AiSettings settings;
		settings.max_bots = 4;
		SaiServices services;
		services.timer = &clock;
		services.settings = &settings;
		services.objects = &objects;
		services.strategies = &manager;
		services.random = &random;
		Sai sai(1, services);
		CHECK(sai.active_strategy() == nullptr);
		sai.choose_strategy();
		sai.add_strategy(manager.strategy("Defend"));
		sai.add_strategy(manager.strategy("Attack"));
		CHECK(sai.active_strategy() == manager.strategy("Defend"));
		CHECK(sai.list_strategies() == "0 Defend\n1 Attack\n");
		sai.choose_strategy();
		CHECK(sai.active_strategy() == manager.strategy("Attack"));
		CHECK(sai.strategy_heat(1).x == 3.0f);
		CHECK(sai.strategy_heat(1).y == 3.0f);
		CHECK(sai.strategy_heat(0).y == 0.0f);
		CHECK(sai.strategy_heat(5).x == 0.0f);
		CHECK(sai.strategies()[1].start_time == 100.0f);
		CHECK(sai.strategies()[1].rounds == 1);
		clock.tick = 200;
		sai.choose_strategy();
		CHECK(sai.active_strategy() == manager.strategy("Attack"));
		CHECK(sai.strategies()[1].rounds == 1);

		AIStrategicObject &a = *objects.strategic_object(0);
		a.register_available_attacker(2, 1);
		a.register_available_defender(3, 1);
		manager.force_strategy("Defend", 1);
		sai.choose_strategy();
		CHECK(sai.active_strategy() == manager.strategy("Defend"));
		CHECK(sai.strategies()[0].start_time == 200.0f);
		CHECK(a.number_of_available_attackers(1) == 0);
		CHECK(a.number_of_available_defenders(1) == 0);

		Strategy hot("Hot");
		hot.set_strategic_objects_modifier(AIStrategicObject::NeutralType, 2.0f);
		Sai plain(2, services);
		plain.add_strategy(&hot);
		plain.modify_strategic_objects_temperatures();
		CHECK(a.security_sum(2) == 20.0f);
	}

	TEST_CASE("Sai: a bot is placed at the closest object when alive, leaves it with its player's spawn kit recorded "
			  "when dead, moves with its equipment, and is forgotten on removal") {
		Knowledge knowledge;
		StrategicServices strategic;
		AIStrategicObjectManager objects(strategic);
		REQUIRE(objects.create("a", { -10.0f, -10.0f }, { 0.0f, 0.0f }, 0.0f, 10.0f, std::string()));
		REQUIRE(objects.create("b", { 190.0f, -10.0f }, { 200.0f, 0.0f }, 0.0f, 10.0f, std::string()));
		AIStrategicObject &a = *objects.strategic_object(0);
		AIStrategicObject &b = *objects.strategic_object(1);
		Soldier body;
		body.with_unit = true;
		body.where = { 3.0f, 0.0f, 2.0f };
		StrategicBot bot;
		bot.id = 1;
		bot.equipment = knowledge.record(body, 1);
		bot.player = 7;
		KitGame game;
		game.player = 7;
		game.kit = 4;
		GameClock clock;
		AiSettings settings;
		settings.max_bots = 4;
		SaiServices services;
		services.timer = &clock;
		services.settings = &settings;
		services.game = &game;
		services.objects = &objects;
		services.information = &knowledge.information;
		Sai sai(1, services);
		sai.add_bot(&bot);
		CHECK(sai.bot_current_pos(1) == kUnknownBotPosition);
		CHECK(sai.bot_ordered_pos(1) == kUnknownBotOrderedPosition);
		while (sai.stage() != SaiStage::StrategicObjects) {
			sai.update(1.0);
		}
		REQUIRE(sai.bot_info(1) != nullptr);
		CHECK(sai.bot_current_pos(1) == 0);
		CHECK(sai.bot_ordered_pos(1) == -1);
		CHECK(a.is_present_unit(1, 1));
		CHECK(sai.is_bot_free(1));
		CHECK_FALSE(sai.is_bot_assigned(1));

		sai.set_bot_is_dead(1);
		CHECK_FALSE(a.is_present_unit(1, 1));
		CHECK_FALSE(sai.is_bot_free(1));
		CHECK(sai.bot_current_pos(1) == -1);
		REQUIRE(sai.dead_bots().contains(1));
		CHECK(sai.dead_bots().at(1) == std::pair<int, int>(-1, 4));
		sai.set_new_bot_kit(1, 5);
		CHECK(sai.dead_bots().at(1).second == 5);
		sai.set_bot_is_alive(1);
		CHECK(sai.dead_bots().empty());
		CHECK(a.is_present_unit(1, 1));

		a.register_available_attacker(1, 1);
		body.where = { 198.0f, 0.0f, 1.0f };
		clock.tick = 30;
		sai.set_bot_has_changed_equipment(1);
		CHECK(sai.bot_current_pos(1) == 1);
		CHECK(sai.bot_last_ordered_pos(1) == -1);
		CHECK(b.is_present_unit(1, 1));
		CHECK_FALSE(a.is_present_unit(1, 1));
		CHECK(b.number_of_available_attackers(1) == 1);
		CHECK(a.number_of_available_attackers(1) == 0);

		std::set<int>::iterator it = b.available_attackers(1).find(1);
		CHECK(sai.assign_bot(it, 0, 1, true) == 1);
		CHECK(sai.bot_ordered_pos(1) == 0);
		CHECK(sai.bot_last_ordered_pos(1) == 0);
		CHECK(a.assigned_units(1).contains(1));
		CHECK(b.number_of_available_attackers(1) == 0);
		std::set<int>::iterator assigned = a.assigned_units(1).find(1);
		CHECK(sai.release_unit_from_object(0, assigned));
		CHECK(a.assigned_units(1).empty());
		CHECK(sai.bot_ordered_pos(1) == -1);
		CHECK(b.number_of_available_attackers(1) == 0);
		CHECK_FALSE(sai.is_bot_assigned(1));
		CHECK(sai.is_bot_free(1));

		sai.remove_bot(&bot);
		CHECK(sai.bot_info(1) == nullptr);
		CHECK(sai.bot_current_pos(1) == kUnknownBotPosition);
		CHECK_FALSE(b.is_present_unit(1, 1));
		CHECK_FALSE(sai.is_bot_free(1));
	}

	TEST_CASE("Sai: commander requests go through the engine commander on their timers, a refused one is denied two "
			  "to five seconds later, and a player commander takes them over") {
		GameClock clock;
		clock.tick = 0;
		AIRandom random(5);
		random.init();
		CommanderLog commander;
		commander.artillery = false;
		SaiServices services;
		services.timer = &clock;
		services.random = &random;
		services.commander = &commander;
		Sai sai(2, services);
		CHECK_FALSE(sai.player_requests_artillery(7, { 1.0f, 0.0f, 2.0f }));
		REQUIRE(sai.deny_requests().size() == 1);
		const double deadline = sai.deny_requests().front().deadline;
		CHECK(deadline >= 2.0);
		CHECK(deadline <= 5.0);
		sai.player_requests_uav(8, {});
		sai.player_requests_supply(9, {});
		sai.player_requests_vehicle_drop(6, {});
		CHECK(sai.deny_requests().size() == 4);
		CHECK(commander.calls.empty());
		clock.tick = 1;
		sai.update_request_deny_timers();
		CHECK(commander.calls.empty());
		clock.tick = 6;
		sai.update_request_deny_timers();
		CHECK(commander.calls ==
				std::vector<std::string>{ "unavailable 2 7", "deny uav 2 8", "deny supply 2 9", "deny vehicle 2 6" });
		CHECK(sai.deny_requests().empty());

		commander.calls.clear();
		commander.artillery = true;
		clock.tick = 61;
		sai.player_requests_artillery(7, {});
		sai.player_requests_artillery(7, {});
		sai.player_requests_uav(8, {});
		sai.player_requests_supply(9, {});
		sai.player_requests_vehicle_drop(6, {});
		CHECK(commander.calls == std::vector<std::string>{ "fire 2 7", "uav 2 8", "supply 2 9", "vehicle 2 6" });
		CHECK(sai.deny_requests().size() == 1);
		CHECK(sai.deny_requests().front().denial == SaiDenial::Artillery);
		sai.set_player_is_commander(true);
		CHECK(sai.is_player_commander(2));
		CHECK_FALSE(sai.is_player_commander(1));
		sai.update_request_deny_timers();
		CHECK(sai.deny_requests().empty());
		sai.player_requests_supply(9, {});
		CHECK(sai.deny_requests().empty());
		CHECK(commander.calls.size() == 4);
		sai.set_player_is_commander(false);
		sai.player_requests_supply(9, {});
		REQUIRE(sai.deny_requests().size() == 1);
		CHECK(sai.deny_requests().front().denial == SaiDenial::Supply);
	}

	TEST_CASE("Sai without decisions: free bots are assigned by the strategy's aggression, the neediest owned area "
			  "is defended and the most valuable one attacked, one squad at a time to the least supplied") {
		struct Squads final : StrategicSquads {
			std::vector<std::pair<int, int>> free;
			std::vector<std::string> asked;
			int squad_strengths(int, int, int) const override { return 0; }
			float distance_to_closest_squad(const Vec3 &, int) const override { return 50.0f; }
			int closest_available_squad(
					const AIStrategicArea &p_area, const Vec3 &, int, bool p_attack, int &r_strength) const override {
				auto &self = const_cast<Squads &>(*this);
				self.asked.push_back(p_area.name() + (p_attack ? " attack" : " defend"));
				if (free.empty()) {
					return 0;
				}
				const std::pair<int, int> squad = free.front();
				self.free.erase(self.free.begin());
				r_strength = squad.second;
				return squad.first;
			}
		};
		Squads squads;
		Knowledge knowledge;
		StrategicServices strategic;
		strategic.squads = &squads;
		AIStrategicObjectManager objects(strategic);
		REQUIRE(objects.create("a", { -10.0f, -10.0f }, { 0.0f, 0.0f }, 0.0f, 10.0f, std::string()));
		REQUIRE(objects.create("b", { 90.0f, -10.0f }, { 100.0f, 0.0f }, 0.0f, 20.0f, std::string()));
		REQUIRE(objects.add_two_way_neighbour("a", "b"));
		AIStrategicArea &a = *objects.strategic_area("a");
		AIStrategicArea &b = *objects.strategic_area("b");
		a.set_status(1, StrategicStatus::Owned);
		b.set_status(1, StrategicStatus::Hostile);
		Strategy strategy("Push");
		strategy.set_aggression(0.8f);
		strategy.set_number_of_attacks(1);
		strategy.set_number_of_defences(1);
		Soldier body;
		body.with_unit = true;
		body.where = { 2.0f, 0.0f, 1.0f };
		StrategicBot bot;
		bot.id = 1;
		bot.equipment = knowledge.record(body, 1);
		GameClock clock;
		AiSettings settings;
		settings.max_bots = 4;
		CommanderLog commander;
		SaiServices services;
		services.timer = &clock;
		services.settings = &settings;
		services.objects = &objects;
		services.information = &knowledge.information;
		services.commander = &commander;
		Sai sai(1, services);
		sai.add_strategy(&strategy);
		sai.add_bot(&bot);
		while (sai.stage() != SaiStage::StrategicObjects) {
			sai.update(1.0);
		}
		CHECK(sai.own_state()[StrategyCondition::NumberOfFriendlyAreas] == 1.0f);
		REQUIRE(sai.is_bot_free(1));
		sai.distribute_resources();
		CHECK(sai.is_bot_assigned(1));
		CHECK_FALSE(sai.is_bot_free(1));
		CHECK(a.number_of_available_attackers(1) == 1);
		CHECK(sai.attack_resources() == 4);
		CHECK(sai.idle_resources() == -6);
		CHECK_FALSE(sai.frees_attackers());
		CHECK_FALSE(sai.frees_defenders());
		CHECK(sai.bot_last_ordered_pos(1) == 0);
		sai.update_distribution();
		CHECK(sai.attack_resources() == 4);
		CHECK(sai.defence_resources() == 0);
		CHECK(sai.idle_resources() == 0);

		squads.free = { { 3, 4 } };
		sai.distribute_defence();
		CHECK(commander.calls == std::vector<std::string>{ "defend 1 3" });
		CHECK_FALSE(a.is_attack(1));
		CHECK(a.assigned_squad_strength(1) == 4);
		CHECK(squads.asked == std::vector<std::string>{ "a defend", "a defend" });
		squads.free = { { 5, 6 } };
		sai.distribute_attack();
		CHECK(commander.calls == std::vector<std::string>{ "defend 1 3", "attack 1 5" });
		CHECK(squads.asked == std::vector<std::string>{ "a defend", "a defend", "b attack", "b attack" });
		CHECK(b.is_attack(1));
		CHECK(b.assigned_squad_strength(1) == 6);

		commander.calls.clear();
		squads.free = { { 1, 2 }, { 2, 2 }, { 4, 2 } };
		sai.distribute_with_no_areas();
		CHECK(commander.calls == std::vector<std::string>{ "defend 1 1", "defend 1 2", "attack 1 4" });
		CHECK(b.assigned_squad_strength(1) == 8);
	}

	TEST_CASE("BFCommander: orders reach the game as OpenBF2's order codes, requests are posted and cleared, "
			  "denials speak the commander's message names") {
		CommanderGameLog game;
		BFCommander commander(game);
		CommanderInterface orders(&commander);
		orders.give_attack_order({ 12.0f, 0.0f, 0.0f }, 2, 3);
		orders.give_move_order({ 13.0f, 0.0f, 0.0f }, 1, 4);
		orders.give_defend_order({ 14.0f, 0.0f, 0.0f }, 1, 5);
		commander.give_attack_order({ 15.0f, 0.0f, 0.0f }, 6, 2, 40);
		commander.apply_as_commander(11, 2);
		commander.retire_as_commander(2);
		commander.send_attack_message(1, 3);
		commander.send_defend_message(2, 3);
		commander.fire_artillery(1, kNoRequestingSquad, { 0.0f, 9.0f });
		commander.fire_artillery(1, 4, { 0.0f, 8.0f });
		commander.send_uav(2, -1, { 0.0f, 7.0f });
		commander.drop_supply(2, 3, { 0.0f, 6.0f });
		commander.drop_vehicle(2, 3, { 0.0f, 5.0f });
		commander.deny_artillery_request(1, 2);
		commander.artillery_unavailable(1, 2);
		commander.deny_supply_request(1, 2);
		commander.deny_vehicle_drop_request(1, 2);
		commander.deny_uav_request(1, 2);
		CHECK(game.calls ==
				std::vector<std::string>{ "order 2 3 5 12 0", "order 1 4 4 13 0", "order 1 5 6 14 0",
						"order 2 6 5 15 40", "apply 2 11", "resign 2", "say 1 attack_position", "say 2 defend",
						"post 0 1 9", "post 0 1 8", "clear 1 4 0", "post 1 2 7", "clear 2 -1 1", "post 3 2 6",
						"clear 2 3 3", "post 2 2 5", "clear 2 3 2", "say 1 artillery_deny", "clear 1 2 0",
						"say 1 artillery_unavailable", "clear 1 2 0", "say 1 supply_deny", "clear 1 2 3",
						"say 1 vehicledrop_deny", "clear 1 2 2", "say 1 uav_deny", "clear 1 2 1" });
		CHECK_FALSE(commander.game_has_artillery(1));
		CHECK(commander.any_artillery_pieces_left(1));
		CommanderInterface none(nullptr);
		none.give_attack_order({}, 1, 1);
	}

	TEST_CASE("StrategyDecisions without areas to take: Spread sends bot-led squads to different areas, Hunt to the "
			  "hottest") {
		World world;
		world.squads = 4;
		SquadManager squads(world.services());
		AIStrategicObjectManager objects{ StrategicServices{} };
		const Vec2 centres[] = { { 0.0f, 0.0f }, { 100.0f, 0.0f }, { 0.0f, 100.0f }, { 200.0f, 200.0f } };
		for (size_t i = 0; i < 4; ++i) {
			REQUIRE(objects.create("a" + std::to_string(i), { centres[i].x - 40.0f, centres[i].y - 40.0f }, centres[i],
					0.0f, 40.0f, std::string()));
		}
		objects.post_load_init_areas();
		form_squad(world, squads, 1, { 1, 2 }, { 1.0f, 0.0f, 0.0f });
		form_squad(world, squads, 2, { 3, 4 }, { 5.0f, 0.0f, 5.0f });
		form_squad(world, squads, 3, { 5, 6 }, { 1.0f, 0.0f, 0.0f }, true);
		for (int q = 1; q <= 3; ++q) {
			squads.coordinator(1, q).update(++world.tick);
		}
		StrategyManager manager;
		AreaHeat heat;
		StrategyTuning tuning;
		StrategyDecisions decisions(manager, squads, objects, &heat, tuning);
		SaiServices services;
		services.objects = &objects;
		services.squads = &squads;
		services.decisions = &decisions;
		Sai sai(1, services);
		const auto cycle = [&] {
			decisions.choose_strategy(sai);
			decisions.modify_strategic_objects_temperatures(sai);
			decisions.update_bot_positions(sai);
			decisions.update_distribution(sai);
			decisions.distribute_with_no_areas(sai);
		};
		cycle();
		CHECK(decisions.active_strategy_name(1) == "Spread");
		const SquadCoordinator &first = squads.coordinator(1, 1);
		const SquadCoordinator &second = squads.coordinator(1, 2);
		REQUIRE(first.squad_strategic_area_assignment() != nullptr);
		REQUIRE(second.squad_strategic_area_assignment() != nullptr);
		CHECK(first.mission_status() == SquadMissionStatus::Issued);
		CHECK(first.requested_order() == SquadOrder::Move);
		CHECK(first.squad_strategic_area_assignment()->index() == 1);
		CHECK(second.squad_strategic_area_assignment()->index() == 2);
		CHECK(first.squad_goto_position().x == 100.0f);
		CHECK(squads.coordinator(1, 3).mission_status() == SquadMissionStatus::None);
		CHECK(decisions.squad_area(1, 1) == 0);
		CHECK(decisions.stats().spread_missions == 2);

		heat.heat[3] = tuning.hunt_heat + 1.0f;
		heat.heat[1] = 0.5f;
		cycle();
		CHECK(decisions.active_strategy_name(1) == "Hunt");
		CHECK(decisions.hunted_area(1) == 3);
		CHECK(first.squad_strategic_area_assignment()->index() == 3);
		CHECK(second.squad_strategic_area_assignment()->index() == 3);
		CHECK(squads.coordinator(1, 3).mission_status() == SquadMissionStatus::None);
		CHECK(decisions.stats().hunt_missions == 2);
		heat.heat[1] = 0.6f * heat.heat[3];
		cycle();
		CHECK(decisions.hunted_area(1) == 3);
		CHECK(decisions.stats().hunt_missions == 2);

		place_squad(world, squads, 1, { 200.0f, 0.0f, 200.0f });
		squads.coordinator(1, 1).un_assign_squad();
		squads.coordinator(1, 1).assign_squad(
				&decisions.area(2), { 0.0f, 0.0f, 100.0f }, SquadOrder::Move, SquadMissionStatus::Accepted);
		cycle();
		CHECK(decisions.squad_area(1, 1) == 3);
		CHECK(squads.coordinator(1, 1).mission_status() == SquadMissionStatus::None);
		CHECK(decisions.release_squads_from_object(sai, 3, 1) == 1);
		CHECK(second.mission_status() == SquadMissionStatus::None);
		SquadCoordinator &held = squads.coordinator(1, 2);
		Vec3 held_at{};
		held.squad_position(held_at);
		held.assign_squad(&decisions.area(3), held_at, SquadOrder::Attack, SquadMissionStatus::Accepted);
		REQUIRE(held.is_squad_close_to_non_owned_target());
		CHECK(decisions.release_squads_from_object(sai, 3, 1) == 0);
		CHECK(held.mission_status() == SquadMissionStatus::Accepted);
		held.un_assign_squad();
		CHECK(decisions.changes(1) == 2);
		manager.force_strategy("Spread", 1);
		cycle();
		CHECK(decisions.active_strategy_name(1) == "Spread");
		CHECK(decisions.active_strategy(2) == nullptr);
	}

	TEST_CASE(
			"StrategyDecisions, Spread: a squad walks on to the area it saw least recently, not back to the nearest") {
		World world;
		world.squads = 4;
		SquadManager squads(world.services());
		AIStrategicObjectManager objects{ StrategicServices{} };
		const Vec2 centres[] = { { 0.0f, 0.0f }, { 100.0f, 0.0f }, { 0.0f, 100.0f }, { 200.0f, 200.0f } };
		for (size_t i = 0; i < 4; ++i) {
			REQUIRE(objects.create("a" + std::to_string(i), { centres[i].x - 40.0f, centres[i].y - 40.0f }, centres[i],
					0.0f, 40.0f, std::string()));
		}
		objects.post_load_init_areas();
		form_squad(world, squads, 1, { 1, 2 }, { 1.0f, 0.0f, 0.0f });
		SquadCoordinator &squad = squads.coordinator(1, 1);
		squad.update(++world.tick);
		StrategyManager manager;
		AreaHeat heat;
		StrategyTuning tuning;
		StrategyDecisions decisions(manager, squads, objects, &heat, tuning);
		SaiServices services;
		services.objects = &objects;
		services.squads = &squads;
		services.decisions = &decisions;
		Sai sai(1, services);
		const auto next_from = [&](const Vec3 &p_at) {
			squad.un_assign_squad();
			place_squad(world, squads, 1, p_at);
			decisions.choose_strategy(sai);
			decisions.update_bot_positions(sai);
			decisions.update_distribution(sai);
			decisions.distribute_with_no_areas(sai);
			const SquadArea *const area = squad.squad_strategic_area_assignment();
			return area != nullptr ? area->index() : -1;
		};
		CHECK(next_from({ 1.0f, 0.0f, 0.0f }) == 1);
		CHECK(next_from({ 100.0f, 0.0f, 0.0f }) == 2);
		CHECK(next_from({ 0.0f, 0.0f, 100.0f }) == 3);
		CHECK(next_from({ 200.0f, 0.0f, 200.0f }) == 0);
		CHECK(next_from({ 1.0f, 0.0f, 0.0f }) == 1);
	}

	TEST_CASE("StrategyDecisions with areas to take: a free squad defends a contested owned area, the next attacks the "
			  "nearest") {
		World world;
		world.squads = 4;
		SquadManager squads(world.services());
		ControlPoints points;
		points.points = { { 0.0f, 0.0f, 0.0f }, { 150.0f, 0.0f, 0.0f }, { 400.0f, 0.0f, 0.0f } };
		StrategicServices strategic;
		strategic.game = &points;
		AIStrategicObjectManager objects{ strategic };
		for (uint32_t i = 0; i < 3; ++i) {
			REQUIRE(objects.create_from_control_point("f" + std::to_string(i), i, 10.0f, std::string()));
		}
		objects.post_load_init_areas();
		objects.strategic_object(0)->set_status(1, StrategicStatus::Owned);
		objects.strategic_object(2)->set_status(1, StrategicStatus::Hostile);
		for (uint32_t i = 0; i < 3; ++i) {
			objects.strategic_object(i)->set_resource_need(1, 1);
		}
		form_squad(world, squads, 1, { 1, 2 }, { 10.0f, 0.0f, 0.0f });
		form_squad(world, squads, 2, { 3, 4 }, { 140.0f, 0.0f, 0.0f });
		for (int q = 1; q <= 2; ++q) {
			squads.coordinator(1, q).update(++world.tick);
		}
		StrategyManager manager;
		AreaHeat heat;
		heat.heat[0] = 1.0f;
		StrategyDecisions decisions(manager, squads, objects, &heat, StrategyTuning{});
		SaiServices services;
		services.objects = &objects;
		services.squads = &squads;
		services.decisions = &decisions;
		Sai sai(1, services);
		decisions.modify_strategic_objects_temperatures(sai);
		decisions.update_bot_positions(sai);
		decisions.update_distribution(sai);
		decisions.distribute_resources(sai);
		decisions.distribute_defence(sai);
		decisions.distribute_attack(sai);
		const SquadCoordinator &first = squads.coordinator(1, 1);
		const SquadCoordinator &second = squads.coordinator(1, 2);
		REQUIRE(first.squad_strategic_area_assignment() != nullptr);
		REQUIRE(second.squad_strategic_area_assignment() != nullptr);
		CHECK(first.requested_order() == SquadOrder::Defend);
		CHECK(first.squad_strategic_area_assignment()->index() == 0);
		CHECK(second.requested_order() == SquadOrder::Attack);
		CHECK(second.squad_strategic_area_assignment()->index() == 1);
		CHECK(second.squad_goto_position().x == 150.0f);
		CHECK(decisions.stats().defend_missions == 1);
		CHECK(decisions.stats().attack_missions == 1);
		decisions.distribute_defence(sai);
		decisions.distribute_attack(sai);
		CHECK(decisions.stats().missions == 2);
	}

	TEST_CASE("StrategyDecisions reads the squads' strategic strengths: a free squad attacks the nearer area while the "
			  "squad sent there falls short of its need, and the farther one once that squad's attack strength meets "
			  "it") {
		const auto second_attacks = [](int p_attack, int p_need) {
			World world;
			world.squads = 4;
			Knowledge knowledge;
			SquadServices services = world.services();
			services.information = &knowledge.information;
			SquadManager squads(services);
			ControlPoints points;
			points.points = { { 100.0f, 0.0f, 0.0f }, { -150.0f, 0.0f, 0.0f } };
			StrategicServices strategic;
			strategic.game = &points;
			AIStrategicObjectManager objects{ strategic };
			for (uint32_t i = 0; i < 2; ++i) {
				REQUIRE(objects.create_from_control_point("f" + std::to_string(i), i, 10.0f, std::string()));
			}
			objects.post_load_init_areas();
			for (uint32_t i = 0; i < 2; ++i) {
				objects.strategic_object(i)->set_status(1, StrategicStatus::Hostile);
				objects.strategic_object(i)->set_resource_need(1, p_need);
			}
			form_squad(world, squads, 1, { 1, 2 }, { 95.0f, 0.0f, 0.0f });
			for (const int id : { 1, 2 }) {
				Soldier &body = world.players[id]->body;
				body.with_unit = true;
				body.strategic[0] = p_attack;
				knowledge.record(body, 1);
			}
			squads.coordinator(1, 1).update(++world.tick);
			StrategyManager manager;
			StrategyDecisions decisions(manager, squads, objects, nullptr, StrategyTuning{});
			SaiServices sai_services;
			sai_services.objects = &objects;
			sai_services.squads = &squads;
			sai_services.decisions = &decisions;
			Sai sai(1, sai_services);
			decisions.distribute_attack(sai);
			REQUIRE(squads.coordinator(1, 1).squad_strategic_area_assignment() != nullptr);
			CHECK(squads.coordinator(1, 1).squad_strategic_area_assignment()->index() == 0);
			form_squad(world, squads, 2, { 3, 4 }, { 1.0f, 0.0f, 0.0f });
			for (const int id : { 3, 4 }) {
				Soldier &body = world.players[id]->body;
				body.with_unit = true;
				knowledge.record(body, 1);
			}
			squads.coordinator(1, 2).update(++world.tick);
			decisions.distribute_attack(sai);
			const SquadArea *second = squads.coordinator(1, 2).squad_strategic_area_assignment();
			return second != nullptr ? second->index() : -1;
		};
		CHECK(second_attacks(0, 4) == 0);
		CHECK(second_attacks(1, 4) == 0);
		CHECK(second_attacks(2, 4) == 1);
		CHECK(second_attacks(4, 4) == 1);
		CHECK(second_attacks(4, 16) == 0);
	}

	TEST_CASE("BotSpawner: a member follows its living leader past the draw, never a leader, always a human leader") {
		World world;
		SquadManager squads(world.services());
		form_squad(world, squads, 1, { 1, 2, 3 }, { 0.0f, 0.0f, 0.0f });
		AIRandom random(7);
		random.init();
		SpawnServices services;
		services.random = &random;
		BotSpawner spawner(services);
		int followed = 0;
		for (int i = 0; i < 200; ++i) {
			followed += spawner.squad_leader_to_follow(squads.squad_member(2, 1)) != nullptr ? 1 : 0;
		}
		CHECK(followed > 120);
		CHECK(followed < 160);
		CHECK(spawner.squad_leader_to_follow(squads.squad_member(1, 1)) == nullptr);
		world.players[1]->down = true;
		for (int i = 0; i < 20; ++i) {
			CHECK(spawner.squad_leader_to_follow(squads.squad_member(3, 1)) == nullptr);
		}
		CHECK(spawner.squad_leader_to_follow(nullptr) == nullptr);
		world.players[1]->down = false;
		world.players[1]->ai = false;
		for (int i = 0; i < 20; ++i) {
			CHECK(spawner.squad_leader_to_follow(squads.squad_member(3, 1)) != nullptr);
		}
	}
}
