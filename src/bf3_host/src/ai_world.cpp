#include "ai_world.h"

#include "bot_control_info.h"
#include "squad_focus_orders.h"
#include "tdm_bot_shared.h"
#include "vehicles/bot_crew.h"
#include "vehicles/server_vehicles.h"
#include "vehicles/vehicle_nav.h"

#include "bf3/ai/behaviour/weapon_choice.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/strategic/bot_spawner.h"
#include "bf3/host/kits.h"
#include "bf3/host/server_view.h"
#include "bf3/host/tdm_rules.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/command.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>

namespace bf3::host {

namespace {

constexpr size_t kMaxAiSlots = 64;
constexpr float kProbeAbove = 200.0f;
constexpr float kProbeBelow = 400.0f;
// STAND-IN: a perceived enemy's Information faces yaw 0, as the perception keeps no orientation.
// Settle: keep the seen yaw in the perception.
constexpr uint16_t kUnperceivedYaw = 0;
// STAND-IN: a sensed soldier's knowledge degenerates over the senses' 60 s memory, where BF2 reads the time from
// the AI template. Settle: BF3's knowledge degeneration time.
constexpr float kSensedDegenerationSeconds = 60.0f;
// STAND-IN: hand-picked nav search box (m) for a position's polygon. Settle: BF2's polygon lookup tolerance.
const sim::Vec3 kPolygonExtents{ 2.0f, 4.0f, 2.0f };

}

float area_heat(std::span<const float> p_heat, int p_cells, const sim::Vec3 &p_origin, float p_cell_m,
		const sim::Vec3 &p_centre, float p_radius) {
	if (p_cells <= 0 || p_heat.size() < size_t(p_cells) * size_t(p_cells) || !(p_cell_m > 0.0f)) {
		return 0.0f;
	}
	const float reach = p_radius + 0.5f * p_cell_m;
	const int own_x = int(std::floor((p_centre.x - p_origin.x) / p_cell_m));
	const int own_z = int(std::floor((p_centre.z - p_origin.z) / p_cell_m));
	float sum = 0.0f;
	for (int z = 0; z < p_cells; ++z) {
		for (int x = 0; x < p_cells; ++x) {
			const float cx = p_origin.x + (float(x) + 0.5f) * p_cell_m - p_centre.x;
			const float cz = p_origin.z + (float(z) + 0.5f) * p_cell_m - p_centre.z;
			if ((x == own_x && z == own_z) || cx * cx + cz * cz <= reach * reach) {
				sum += p_heat[size_t(z) * size_t(p_cells) + size_t(x)];
			}
		}
	}
	return sum;
}

float tdm_area_temperature(TdmShared &r_shared, const BotStrategicArea &p_area, sim::Tick p_tick) {
	for (int cell = 0; cell < tdm_bot::kHeatCells * tdm_bot::kHeatCells; ++cell) {
		r_shared.heat_at(cell, p_tick);
	}
	return area_heat(r_shared.heat, tdm_bot::kHeatCells, r_shared.host.heat_origin,
			std::max(r_shared.config->heat_cell_m, 1.0f), p_area.centre, p_area.radius);
}

std::optional<uint8_t> armament_slot_of_input(ai::PlayerInputMap p_input) {
	const int index = int(p_input) - int(ai::PlayerInputMap::WeaponSelect1);
	if (index < 0 || size_t(index) >= kBf2ArmamentSlots.size()) {
		return std::nullopt;
	}
	return kBf2ArmamentSlots[size_t(index)];
}

// INFERRED: BF2's kit bins for BF3's kits: Assault (medkit) the medic 5, Engineer 4, Support (ammo box) 3, Recon the
// sniper 1. Settle: BF2's kit list order and the kit each BF3 kit stands for.
int bf2_kit_bin(uint8_t p_bf3_kit) {
	constexpr int kSupportBin = 3;
	constexpr int kSniperBin = 1;
	switch (KitRole(p_bf3_kit)) {
		case KitRole::Assault:
			return ai::kKitMedic;
		case KitRole::Engineer:
			return ai::kKitEngineer;
		case KitRole::Support:
			return kSupportBin;
		case KitRole::Recon:
			return kSniperBin;
	}
	return ai::kKitNone;
}

namespace {

using BattleRow = std::array<int, ai::kBattleStrengthCount>;
using StrategicRow = std::array<int, ai::kStrategicStrengthCount>;

// INFERRED: BF2's one reload time is the reload from the weapon's magazine now, to the first shell for a shell reload,
// as the gunplay times it. Settle: BF3's AI reload time.
float reload_seconds(const sim::weapons::WeaponSimDef &p_def, int32_t p_magazine) {
	return float(sim::weapons::units_to_seconds(
			p_def.reload_delay + (p_magazine > 0 ? p_def.reload_tactical : p_def.reload_empty)));
}

// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/WeaponObject.cpp @c47317b (1 without a projectile).
// INFERRED: ProjectileData.Gravity is the round's signed fall, read against the AI world's gravity. Settle: BF3's AI.
float gravity_modifier(const sim::weapons::WeaponSimDef &p_def, float p_world_gravity) {
	if (!sim::weapons::fires_round(p_def.projectile) || !(p_world_gravity > 0.0f)) {
		return 1.0f;
	}
	return -p_def.projectile.gravity / p_world_gravity;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/AIObjectUnit.cpp @c47317b (a living soldier is a unit his
// player occupies; every unit's entry radius is 10).
class SlotUnit final : public ai::AiObjectUnit {
public:
	void set(uint8_t p_slot, int p_side, const BattleRow &p_battle, const StrategicRow &p_strategic) {
		slot_ = p_slot;
		side_ = p_side;
		battle_ = p_battle;
		strategic_ = p_strategic;
	}

	// WHY: the host soldier carries no AI armament, so IPIUnit never divides its ammunition by this.
	int max_ammo() const override { return -1; }
	const int *battle_strengths() const override { return battle_.data(); }
	const int *strategic_strengths() const override { return strategic_.data(); }
	int equipment_type() const override { return int(ai::EquipmentClass::Infantry); }
	bool use_no_pathfinding_to_get_to_object() const override { return false; }
	bool has_exposed_soldier() const override { return false; }
	bool always_target_soldier() const override { return false; }
	bool is_occupied() const override { return true; }
	void set_cull_distance(float p_metres) { cull_ = p_metres; }
	float cull_distance() const override { return cull_; }
	float cull_distance_sqr() const override { return cull_ * cull_; }
	float entry_radius() const override { return 10.0f; }
	ai::AiObject *occupier() const override { return nullptr; }
	ai::AiObject *occupied_object() const override { return nullptr; }
	sim::Tick last_player_possession_tick() const override { return 0; }
	int team_lock() const override { return side_; }
	bool must_borrow_armament(const ai::AiObject *) const override { return false; }
	int occupying_player_id() const override { return slot_; }
	void set_missile_lock_status(int p_status) override { missile_lock_ = p_status; }
	int missile_lock_status() const override { return missile_lock_; }
	const ai::Vec3 &entry_position_of_non_mobile() const override { return entry_; }

private:
	uint8_t slot_ = 0;
	int side_ = 0;
	int missile_lock_ = 0;
	float cull_ = 0.0f;
	BattleRow battle_{};
	StrategicRow strategic_{};
	ai::Vec3 entry_{};
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIStrategic/SAI.cpp @c47317b (the SAI counts each occupied unit under its
// physical strength type, so a seated soldier counts under his vehicle's).
class SlotPhysical final : public ai::AiObjectPhysical {
public:
	void set_strength_type(int p_type) { strength_type_ = p_type; }
	void set_health(float p_share) { health_ = p_share; }
	void set_radius(float p_radius) { radius_ = p_radius; }

	// INFERRED: BF2's physical health is a share of the maximum, as IPIPhysicalReal's strength curve takes it unscaled.
	// Settle: BF2's AIObjectPhysical health range.
	float health() const override { return health_; }
	float max_health() const override { return 1.0f; }
	// STAND-IN: a host soldier's body has no mass, volume or armour. Settle: the soldier's collision and armour data.
	float mass() const override { return 0.0f; }
	float volume() const override { return 0.0f; }
	float armour(const ai::Vec3 &) const override { return 0.0f; }
	float best_armour() const override { return 0.0f; }
	// INFERRED: a soldier's physical radius is his CharacterPhysicsData PhysicalRadius, where BF2's is its physics
	// object's. Settle: a note on the radius BF3's AI reads for a soldier.
	float radius() const override { return radius_; }
	ai::Vec3 sphere_local_offset() const override { return {}; }
	float smallest_radius() const override { return 0.0f; }
	void sub_spheres_2d(std::vector<ai::Vec2> &) const override {}
	int strength_type() const override { return strength_type_; }
	bool is_touching_terrain(ai::Vec3 &) const override { return false; }
	bool is_in_air() const override { return false; }
	bool is_in_water() const override { return false; }
	int material() const override { return 0; }
	float man_down_time_left() const override { return 0.0f; }
	float max_man_down_time() const override { return 0.0f; }
	bool man_down() const override { return false; }

private:
	int strength_type_ = int(ai::CombatStrengthType::Infantry);
	float health_ = 1.0f;
	float radius_ = 0.0f;
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (update reads a soldier's weapons' activation
// input, type and ammunition).
class SlotWeapon final : public ai::AiWeapon {
public:
	void set(int p_activate, int p_type, int p_ammo, int p_max_ammo) {
		activate_ = p_activate;
		type_ = p_type;
		ammo_ = p_ammo;
		max_ammo_ = p_max_ammo;
	}
	void set_ballistics(float p_reload_seconds, float p_gravity_modifier) {
		reload_time_ = p_reload_seconds;
		gravity_modifier_ = p_gravity_modifier;
	}

	const ai::Transform &absolute_transformation() const override { return transform_; }
	const ai::Vec3 &position() const override { return transform_.trans; }
	const ai::Transform &projectile_origin() const override { return transform_; }
	int weapon_activate() const override { return activate_; }
	int weapon_fire() const override { return int(ai::PlayerInputMap::Fire); }
	int weapon_zoom() const override { return int(ai::PlayerInputMap::None); }
	int weapon_alt_fire() const override { return int(ai::PlayerInputMap::AltFire); }
	bool is_zoomed() const override { return false; }
	int weapon_state() const override { return 0; }
	float drag() const override { return 0.0f; }
	float gravity_modifier() const override { return gravity_modifier_; }
	float exit_velocity() const override { return 0.0f; }
	float min_range() const override { return 0.0f; }
	float max_range() const override { return 0.0f; }
	float optimal_range_percentage() const override { return 0.0f; }
	ai::SoldierPose firing_pose() const override { return ai::SoldierPose::Standing; }
	float allowed_deviation() const override { return 0.0f; }
	bool fires_through_transparent() const override { return false; }
	const int *strengths() const override { return nullptr; }
	int strength(int) const override { return 0; }
	float explosion_radius() const override { return 0.0f; }
	bool is_thrown() const override { return false; }
	bool use_aimer_only() const override { return false; }
	int fire_rate() const override { return 0; }
	int ammo() const override { return ammo_; }
	int current_ammo() const override { return ammo_; }
	int ammo_in_mag(int) const override { return ammo_; }
	int max_ammo() const override { return max_ammo_; }
	int max_ammo_in_mag() const override { return max_ammo_; }
	int number_of_mags() const override { return 1; }
	bool has_auto_reload() const override { return true; }
	float reload_time() const override { return reload_time_; }
	int weapon_type() const override { return type_; }
	int weapon_guiding_system() const override { return 0; }
	sim::Tick time_of_firing() const override { return 0; }
	bool burst() const override { return false; }
	bool indirect() const override { return false; }
	float heat() const override { return 0.0f; }
	bool has_heat() const override { return false; }
	bool uses_heat() const override { return false; }
	bool is_ready_to_fire() const override { return true; }
	bool set_fake_fire(bool) override { return false; }
	float sound_sphere_radius() const override { return 0.0f; }
	int projectile_material() const override { return 0; }
	float replenish_radius() const override { return 0.0f; }
	void set_bot_skill(float, sim::Tick, float) override {}
	bool set_target(uint32_t) override { return false; }
	bool has_target_locked() const override { return false; }
	ai::AiObject *locked_target() const override { return nullptr; }
	const std::string &name() const override { return name_; }

private:
	ai::Transform transform_{};
	std::string name_ = "slot_weapon";
	int activate_ = int(ai::PlayerInputMap::None);
	int type_ = 0;
	int ammo_ = -1;
	int max_ammo_ = 0;
	float reload_time_ = 0.0f;
	float gravity_modifier_ = 1.0f;
};

class SlotArmament final : public ai::AiObjectArmament {
public:
	SlotArmament() {
		for (size_t i = 0; i < weapons_.size(); ++i) {
			list_.push_back(&weapons_[i]);
		}
	}

	SlotWeapon &weapon(size_t p_index) { return weapons_[p_index]; }
	void set_active(int p_index) { active_ = p_index; }

	int is_anti_aircraft() const override { return 0; }
	int active_weapon() const override { return active_; }
	void set_active_weapon(int, int) override {}
	ai::AiWeapon *last_fired_weapon() const override { return nullptr; }
	const std::vector<ai::AiWeapon *> &weapons() const override { return list_; }
	int weapon_id_from_activation_id(int p_activation, int) const override {
		for (size_t i = 0; i < weapons_.size(); ++i) {
			if (weapons_[i].weapon_activate() == p_activation) {
				return int(i);
			}
		}
		return -1;
	}
	// STAND-IN: the AI's periodic rearm leaves a BF3 soldier's ammunition alone. Settle: BF3 resupply rules for bots.
	bool rearm(ai::AiWeapon *, float, int) override { return false; }
	bool projectile_position(ai::Vec3 &) const override { return false; }
	bool projectile_speed(ai::Vec3 &) const override { return false; }

private:
	std::array<SlotWeapon, kBf2ArmamentSlots.size()> weapons_;
	std::vector<ai::AiWeapon *> list_;
	int active_ = -1;
};

class SlotObject final : public ai::AiObject {
public:
	void set_slot(uint8_t p_slot, bool p_perceived) {
		slot_ = p_slot;
		name_ = (p_perceived ? "perceived_" : "soldier_") + std::to_string(p_slot);
	}
	void set_unit(const BattleRow &p_battle, int p_strength_type, const StrategicRow &p_strategic) {
		unit_.set(slot_, side_, p_battle, p_strategic);
		physical_.set_strength_type(p_strength_type);
	}
	// WHY: a seat object answers no physical part, so SquadMember::vehicle_radius keeps reading the seated radius.
	void set_has_physical(bool p_has) { has_physical_ = p_has; }
	void set_camera(const ai::Transform &p_camera) { controls_.camera = p_camera; }
	void place(const sim::Vec3 &p_position, uint16_t p_yaw, sim::Pose p_pose) {
		position_ = p_position;
		const float yaw = sim::yaw_radians(p_yaw);
		transform_.forward = { std::sin(yaw), 0.0f, std::cos(yaw) };
		transform_.right = { std::cos(yaw), 0.0f, -std::sin(yaw) };
		transform_.trans = p_position;
		pose_ = p_pose == sim::Pose::Crouch	 ? ai::SoldierPose::Crouching
				: p_pose == sim::Pose::Prone ? ai::SoldierPose::Lying
											 : ai::SoldierPose::Standing;
	}
	void set_side(int p_side) { side_ = p_side; }
	void set_kit(int p_kit) { kit_ = p_kit; }
	void set_health(float p_share) { physical_.set_health(p_share); }
	void set_sensed_body(bool p_soldier, float p_radius, float p_cull_distance) {
		soldier_ = p_soldier;
		radius_ = p_radius;
		unit_.set_cull_distance(p_cull_distance);
	}
	void set_physical_radius(float p_radius) { physical_.set_radius(p_radius); }
	uint32_t &handle(int p_side) { return handles_[size_t(std::clamp(p_side, 1, 2) - 1)]; }

	const std::string &name() const override { return name_; }
	const std::string &ai_name() const override { return name_; }
	const std::string &object_type_name() const override { return type_name_; }
	void set_armament(SlotArmament *p_armament) { armament_ = p_armament; }
	ai::AiObjectArmament *armament() const override { return armament_; }
	ai::AiObjectCover *cover() const override { return nullptr; }
	ai::AiObjectMobile *mobile() const override { return nullptr; }
	ai::AiObjectPhysical *physical() const override { return has_physical_ ? &physical_ : nullptr; }
	ai::AiObjectUnit *unit() const override { return &unit_; }
	ai::AiObjectControlInfo *control_info() const override { return &controls_; }
	uint32_t information(int p_side) const override {
		return p_side == 1 || p_side == 2 ? handles_[size_t(p_side - 1)] : ai::kNoHandle;
	}
	const ai::Vec3 &position() const override { return position_; }
	const ai::Transform &transformation() const override { return transform_; }
	uint32_t object_id() const override { return slot_; }
	ai::SoldierPose soldier_pose() const override { return pose_; }
	int kit_type() const override { return kit_; }
	bool is_primary() const override { return true; }
	ai::AiObject *primary_object() const override { return const_cast<SlotObject *>(this); }
	ai::AiObject *secondary_object(int &r_iterator) const override {
		r_iterator = -1;
		return nullptr;
	}
	ai::AiObject *first_secondary_object(int &r_iterator) const override {
		r_iterator = -1;
		return nullptr;
	}
	int first_secondary_object_iterator() const override { return -1; }
	int side() const override { return side_; }
	bool object_spawner_holding() const override { return false; }
	ai::AiObject *object_spawner() const override { return nullptr; }
	bool is_root_object() const override { return true; }
	int player_id() const override { return slot_; }
	bool is_of_type(ai::InformationType p_type) const override {
		return soldier_ && p_type == ai::InformationType::Soldier;
	}
	float bounding_radius() const override { return radius_; }

private:
	uint8_t slot_ = 0;
	bool soldier_ = false;
	float radius_ = 0.0f;
	std::string name_;
	std::string type_name_ = "Soldier";
	ai::Vec3 position_{};
	ai::Transform transform_{};
	ai::SoldierPose pose_ = ai::SoldierPose::Standing;
	int side_ = 0;
	int kit_ = 0;
	std::array<uint32_t, 2> handles_{ ai::kNoHandle, ai::kNoHandle };
	mutable SlotUnit unit_;
	mutable SlotPhysical physical_;
	// STAND-IN: a soldier aims and looks with the yaw and pitch inputs and walks with throttle and yaw; no host part
	// reads them. Settle: BF3's soldier look controller.
	mutable BotControlInfo controls_{ BotControlInfo::inputs(ai::PlayerInputMap::Yaw, ai::PlayerInputMap::Pitch),
		ai::PlayerInputMap::Pitch, ai::PlayerInputMap::Yaw };
	bool has_physical_ = false;
	SlotArmament *armament_ = nullptr;
};

class SlotPlayer final : public ai::SquadPlayer {
public:
	void bind(uint8_t p_slot, SlotObject *p_soldier) {
		slot_ = p_slot;
		soldier_ = p_soldier;
	}
	void set(int p_side, bool p_alive, bool p_down, int p_kit) {
		side_ = p_side;
		alive_ = p_alive;
		down_ = p_down;
		kit_ = p_kit;
	}
	void set_ai(bool p_ai) { ai_ = p_ai; }
	void set_vehicle(SlotObject *p_vehicle) { vehicle_ = p_vehicle; }
	void set_vehicle_body(float p_radius, int p_map) {
		vehicle_radius_ = p_radius;
		vehicle_map_ = p_map;
	}

	int id() const override { return slot_; }
	bool is_ai() const override { return ai_; }
	bool is_alive() const override { return alive_; }
	bool is_man_down() const override { return down_; }
	int side() const override { return side_; }
	// STAND-IN: every player is in spawn group 0, the mode's default spawn. Settle: BF3's squad spawn groups.
	int spawn_group() const override { return 0; }
	int spawn_kit() const override { return bf2_kit_bin(uint8_t(kit_)); }
	ai::AiObject *soldier() const override { return alive_ ? soldier_ : nullptr; }
	ai::AiObject *current_vehicle() const override { return alive_ && vehicle_ != nullptr ? vehicle_ : soldier(); }
	float seated_vehicle_radius() const override { return vehicle_radius_; }
	int vehicle_number() const override { return vehicle_map_; }

private:
	uint8_t slot_ = 0;
	SlotObject *soldier_ = nullptr;
	SlotObject *vehicle_ = nullptr;
	float vehicle_radius_ = 0.0f;
	int vehicle_map_ = kInfantryNavMap;
	int side_ = 0;
	bool alive_ = false;
	bool down_ = false;
	bool ai_ = false;
	int kit_ = 0;
};
}

// STAND-IN: the senses' slice clock stands still inside a tick, so each sensing call finishes its pass, where BF2
// spends a wall-clock slice. Settle: BF2's sensing budget per bot.
class SenseClock final : public ai::AiTimer {
public:
	explicit SenseClock(const ai::AiTimer &p_game) : game_(p_game) {}
	sim::Tick game_tick() const override { return game_.game_tick(); }
	double tick_seconds() const override { return game_.tick_seconds(); }
	double update_time() const override { return double(game_.game_tick()) * game_.tick_seconds(); }

private:
	const ai::AiTimer &game_;
};

// INFERRED: a soldier's bounding sphere is the one round his pose's capsule (PhysicalRadius and the pose's height),
// where BF2's comes from its mesh. Settle: a note on the bounds BF3's AI reads for a soldier.
float sensed_soldier_radius(const AiWorldConfig &p_config, sim::Pose p_pose) {
	return std::max(p_config.soldier_radius, 0.5f * p_config.pose_heights[size_t(p_pose)]);
}

// STAND-IN: a soldier's camera is his eye looking level along his yaw. Settle: his camera's pitch.
ai::Transform soldier_eye_camera(const sim::SoldierState &p_state, const float (&p_eye_heights)[3]) {
	const float yaw = sim::yaw_radians(p_state.yaw);
	const float eye = p_eye_heights[std::min<size_t>(size_t(p_state.pose), 2)];
	ai::Transform camera;
	camera.forward = { std::sin(yaw), 0.0f, std::cos(yaw) };
	camera.right = { std::cos(yaw), 0.0f, -std::sin(yaw) };
	camera.up = { 0.0f, 1.0f, 0.0f };
	camera.trans = { p_state.position.x, p_state.position.y + eye, p_state.position.z };
	return camera;
}

struct HostAiWorld::Impl {
	AiWorldConfig config;
	std::unique_ptr<sim::CollisionWorld> owned_collision;
	const sim::CollisionWorld *collision = nullptr;
	std::unique_ptr<sim::NavQuery> query;
	std::unique_ptr<sim::NavQuery> vehicle_query;
	int vehicle_mesh = -1;
	ai::WeaponInfoManager weapons;
	ai::InformationManager information;
	std::unique_ptr<ai::InformationFactory> factory;
	std::array<std::unique_ptr<ai::AIInformationGrid>, 2> grids;
	std::array<SlotObject, kMaxAiSlots> soldiers;
	std::array<std::array<SlotObject, kMaxAiSlots>, 2> perceived;
	std::array<SlotPlayer, kMaxAiSlots> players;
	std::array<SlotObject, kMaxAiSlots> seats;
	std::array<SlotArmament, kMaxAiSlots> armaments;
	std::array<ai::SquadBot *, kMaxAiSlots> squad_bots{};
	std::array<BattleRow, kMaxAiSlots> battle_rows{};
	std::array<int, kMaxAiSlots> strength_types{};
	std::array<StrategicRow, kMaxAiSlots> strategic_rows{};
	size_t slots = 0;
	std::array<uint8_t, kMaxAiSlots> alive{};
	std::array<uint8_t, kMaxAiSlots> teams{};
	std::vector<uint8_t> bots;
	std::array<std::unique_ptr<sim::bots::Perception>, kMaxAiSlots> perceptions;
	std::array<const sim::bots::Perception *, kMaxAiSlots> perception_sources{};
	std::array<ai::BotMain *, kMaxAiSlots> sensing{};
	std::array<std::unique_ptr<ai::AIRandom>, kMaxAiSlots> sense_randoms;
	std::array<sim::Tick, kMaxAiSlots> last_fire{};
	std::array<uint8_t, kMaxAiSlots> fired{};
	std::unique_ptr<SenseClock> sense_clock;
	std::unique_ptr<ai::CommunicationHub> spot_hub;

	const sim::bots::Perception *perception_of(uint8_t p_slot) const {
		return perceptions[p_slot] != nullptr ? perceptions[p_slot].get() : perception_sources[p_slot];
	}
	std::unique_ptr<ai::AIStrategicObjectManager> strategic;
	std::vector<ai::AIStrategicArea *> areas;
	std::vector<int> owners;
	std::vector<float> take_over;
	std::vector<ai::AiShot> shots;
	sim::Tick tick = 0;
	uint32_t perception_ticks = 0;
	std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

	void forget(int p_side, SlotObject &r_object) {
		uint32_t &h = r_object.handle(p_side);
		if (h != ai::kNoHandle) {
			grids[size_t(p_side - 1)]->remove_info(h);
			information.free_information(h);
			h = ai::kNoHandle;
		}
	}

	void arm(size_t p_slot, const sim::weapons::SoldierWeaponsState &p_weapons, bool p_alive) {
		constexpr uint8_t kKnifeSlot = 7;
		SlotArmament &arms = armaments[p_slot];
		arms.set_active(-1);
		for (size_t i = 0; i < kBf2ArmamentSlots.size(); ++i) {
			const uint8_t slot = kBf2ArmamentSlots[i];
			const sim::weapons::WeaponSlotState &w = p_weapons.slots[slot];
			const bool held = p_alive && w.def != sim::weapons::kNoWeapon;
			const int type = held && config.weapon_type ? config.weapon_type(w.def) : 0;
			const bool counted = held && slot != kKnifeSlot && type != int(ai::WeaponType::Heal) &&
					type != int(ai::WeaponType::Ammo);
			const int32_t full =
					counted && config.full_rounds ? config.full_rounds(uint8_t(p_slot), slot, w.def, w.variant) : -1;
			const int32_t rounds = full >= 0 ? std::max(w.magazine, 0) + std::max(w.reserve, 0) : -1;
			arms.weapon(i).set(int(ai::PlayerInputMap::WeaponSelect1) + int(i), type, rounds, std::max(full, 0));
			const sim::weapons::WeaponSimDef *def =
					held && config.weapon_def ? config.weapon_def(w.def, w.variant) : nullptr;
			arms.weapon(i).set_ballistics(def != nullptr ? reload_seconds(*def, w.magazine) : 0.0f,
					def != nullptr ? gravity_modifier(*def, config.gravity) : 1.0f);
			if (held && slot == p_weapons.active) {
				arms.set_active(int(i));
			}
		}
	}

	void know(int p_side, SlotObject &r_object) {
		uint32_t &h = r_object.handle(p_side);
		if (h == ai::kNoHandle) {
			// WHY: the squad's slot-2 rule asks the soldier's own Information for the soldier type, as BF2 types it.
			const uint32_t types = r_object.armament() != nullptr ? 1u << uint32_t(ai::InformationType::Soldier) : 0u;
			h = factory->request_information_real(ai::kNoHandle, &r_object, types, 1.0f, tick, 0);
			if (h != ai::kNoHandle) {
				factory->request_information_plug_in(h, ai::PlugInRequest::Unit, true);
				factory->request_information_plug_in(h, ai::PlugInRequest::Physical, true);
				if (r_object.armament() != nullptr) {
					factory->request_information_plug_in(h, ai::PlugInRequest::Armament, true);
				}
				grids[size_t(p_side - 1)]->add_info(h);
			}
			return;
		}
		grids[size_t(p_side - 1)]->update_position(h);
		// WHY: the pin re-reads a unit's strengths whenever its object changes (AIObjectUnit::update); a host soldier
		// changes them by boarding or leaving a seat, which no event reports.
		if (ai::Information *known = information.information(h); known != nullptr && known->unit() != nullptr) {
			known->unit()->calculate_strengths();
		}
	}
};

HostAiWorld::HostAiWorld(std::unique_ptr<Impl> p_impl) : impl_(std::move(p_impl)) {}

HostAiWorld::~HostAiWorld() = default;

core::Result<std::unique_ptr<HostAiWorld>> HostAiWorld::create(const AiWorldConfig &p_config) {
	if (p_config.level == nullptr || p_config.level->nav == nullptr || p_config.level->clusters == nullptr) {
		return core::make_error("ai world: no bot level with nav and clusters");
	}
	if (p_config.static_world == nullptr && p_config.world == nullptr) {
		return core::make_error("ai world: no static world");
	}
	auto impl = std::make_unique<Impl>();
	impl->config = p_config;
	if (p_config.world != nullptr) {
		impl->collision = p_config.world;
	} else {
		core::Result<std::unique_ptr<sim::CollisionWorld>> collision =
				sim::CollisionWorld::create(p_config.static_world);
		if (!collision) {
			return core::error_at("ai world: collision", collision.error());
		}
		impl->owned_collision = std::move(*collision);
		impl->collision = impl->owned_collision.get();
	}
	core::Result<std::unique_ptr<sim::NavQuery>> query = sim::NavQuery::create(p_config.level->nav);
	if (!query) {
		return core::error_at("ai world: nav query", query.error());
	}
	impl->query = std::move(*query);
	impl->vehicle_mesh = ai_vehicle_mesh(*p_config.level);
	if (impl->vehicle_mesh >= 0) {
		core::Result<std::unique_ptr<sim::NavQuery>> vehicle =
				sim::NavQuery::create(p_config.level->vehicle_navs[size_t(impl->vehicle_mesh)]);
		if (!vehicle) {
			return core::error_at("ai world: vehicle nav query", vehicle.error());
		}
		impl->vehicle_query = std::move(*vehicle);
	}
	std::unique_ptr<HostAiWorld> world(new HostAiWorld(std::move(impl)));
	Impl &m = *world->impl_;
	m.sense_clock = std::make_unique<SenseClock>(*world);
	ai::KnowledgeContext context;
	context.information = &m.information;
	context.weapons = &m.weapons;
	context.timer = world.get();
	context.altitude = world.get();
	m.factory = std::make_unique<ai::InformationFactory>(context);
	const sim::Vec3 lo = p_config.level->nav->min();
	const sim::Vec3 hi = p_config.level->nav->max();
	const int dim = int(std::max<uint32_t>(p_config.grid_dimension, 1));
	for (int side = 1; side <= 2; ++side) {
		m.grids[size_t(side - 1)] = std::make_unique<ai::AIInformationGrid>(
				m.information, side, dim, dim, ai::Vec2{ lo.x, lo.z }, ai::Vec2{ hi.x, hi.z });
	}
	for (uint8_t s = 0; s < kMaxAiSlots; ++s) {
		m.soldiers[s].set_slot(s, false);
		m.seats[s].set_slot(s, false);
		m.perceived[0][s].set_slot(s, true);
		m.soldiers[s].set_has_physical(true);
		m.soldiers[s].set_armament(&m.armaments[s]);
		m.perceived[0][s].set_has_physical(true);
		m.perceived[1][s].set_has_physical(true);
		m.perceived[1][s].set_slot(s, true);
		m.players[s].bind(s, &m.soldiers[s]);
	}
	ai::StrategicServices services;
	services.game = world.get();
	services.information = &m.information;
	services.grids = { m.grids[0].get(), m.grids[1].get() };
	m.strategic = std::make_unique<ai::AIStrategicObjectManager>(services);
	const std::vector<BotStrategicArea> &areas = p_config.level->areas;
	if (p_config.areas.size() != areas.size()) {
		return core::make_error("ai world: " + std::to_string(p_config.areas.size()) +
				" strategic areas for the level's " + std::to_string(areas.size()));
	}
	m.owners.resize(areas.size(), 0);
	m.take_over.resize(areas.size(), 1.0f);
	std::vector<const ai::StrategicAreaDef *> defs(areas.size());
	for (size_t i = 0; i < areas.size(); ++i) {
		const auto found = std::find_if(p_config.areas.begin(), p_config.areas.end(),
				[&](const ai::StrategicAreaDef &p_def) { return p_def.name == areas[i].name; });
		if (found == p_config.areas.end() || (found->from_control_point && found->control_point != i)) {
			return core::make_error("ai world: the level's strategic area " + std::to_string(i) + " '" + areas[i].name +
					"' has no area of its name and control point");
		}
		const ai::StrategicAreaDef &d = *found;
		defs[i] = &d;
		m.owners[i] = areas[i].team;
		if (d.from_control_point) {
			m.strategic->create_from_control_point(d.name, d.control_point, d.radius, d.category);
		} else {
			m.strategic->create(d.name, ai::Vec2{ d.corner[0], d.corner[1] }, ai::Vec2{ d.centre[0], d.centre[1] },
					d.height, d.radius, d.category);
		}
		ai::AIStrategicArea *area = m.strategic->strategic_area(d.name);
		area->set_side(d.side);
		for (size_t side = 0; side < d.takeable.size(); ++side) {
			area->set_takeable(int(side + 1), d.takeable[side]);
		}
		m.areas.push_back(area);
	}
	for (size_t i = 0; i < defs.size(); ++i) {
		for (const std::string &n : defs[i]->neighbours) {
			ai::AIStrategicArea *other = m.strategic->strategic_area(n);
			const auto &list = m.areas[i]->neighbours();
			if (other != nullptr && std::find(list.begin(), list.end(), other) == list.end()) {
				m.areas[i]->add_neighbour(other);
			}
		}
	}
	m.strategic->post_load_init_areas();
	return world;
}

ai::AiWorld HostAiWorld::world() {
	ai::AiWorld w;
	w.timer = this;
	w.physics = this;
	w.terrain = this;
	w.objects = this;
	w.collisions = this;
	w.graphs = this;
	w.strategic = this;
	w.squads = this;
	return w;
}

void HostAiWorld::add_bot(uint8_t p_slot, bool p_perceive) {
	Impl &m = *impl_;
	if (p_slot >= kMaxAiSlots || m.perceptions[p_slot] != nullptr ||
			std::find(m.bots.begin(), m.bots.end(), p_slot) != m.bots.end()) {
		return;
	}
	if (p_perceive) {
		m.perceptions[p_slot] = std::make_unique<sim::bots::Perception>(m.config.perception);
	}
	m.players[p_slot].set_ai(true);
	m.bots.push_back(p_slot);
	std::sort(m.bots.begin(), m.bots.end());
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotSenses.cpp @c47317b (what a bot senses is added to its side's
// information grid, which the SAI and the strategic areas read).
void HostAiWorld::set_perception_source(uint8_t p_slot, const sim::bots::Perception *p_perception) {
	if (p_slot < kMaxAiSlots) {
		impl_->perception_sources[p_slot] = p_perception;
	}
}

void HostAiWorld::step(const ServerView &p_view, std::span<const sim::bots::HeardShot> p_shots,
		std::span<const uint8_t> p_firing, sim::Tick p_tick) {
	Impl &m = *impl_;
	m.tick = p_tick;
	const std::span<const sim::SoldierState> states = p_view.states();
	const size_t n = std::min(states.size(), kMaxAiSlots);
	m.slots = n;
	std::array<uint8_t, kMaxAiSlots> down{};
	for (const DownedSoldier &d : p_view.downed()) {
		if (d.slot < kMaxAiSlots) {
			down[d.slot] = 1;
		}
	}
	for (size_t s = 0; s < n; ++s) {
		const uint8_t slot = uint8_t(s);
		m.alive[s] = p_view.alive(slot) && std::isfinite(states[s].position.x) ? 1 : 0;
		const uint8_t team = p_view.team(slot);
		if (team != m.teams[s]) {
			for (int side = 1; side <= 2; ++side) {
				m.forget(side, m.soldiers[s]);
			}
			m.teams[s] = team;
		}
		SlotObject &own = m.soldiers[s];
		own.set_side(team);
		own.set_kit(p_view.kit(slot));
		own.set_health(m.alive[s] != 0 && m.config.max_health > 0.0f
						? std::clamp(states[s].health / m.config.max_health, 0.0f, 1.0f)
						: 0.0f);
		m.arm(s, p_view.weapons(slot), m.alive[s] != 0);
		own.set_unit(m.battle_rows[s], m.strength_types[s], m.strategic_rows[s]);
		own.place(states[s].position, states[s].yaw, states[s].pose);
		// STAND-IN: a soldier's unit cull distance is the host perception's range, where BF2 reads it from the object's
		// template. Settle: BF3's soldier view range.
		own.set_sensed_body(true, sensed_soldier_radius(m.config, states[s].pose), m.config.perception.max_range_m);
		own.set_physical_radius(m.config.soldier_radius);
		m.seats[s].set_sensed_body(false, 0.0f, m.config.perception.max_range_m);
		m.players[s].set(team, m.alive[s] != 0, down[s] != 0, p_view.kit(slot));
		const bool seated = p_view.server_vehicles() != nullptr && p_view.server_vehicles()->seated(slot);
		// INFERRED: a seated player's current vehicle is a per-slot seat object carrying his soldier's Information, as
		// host vehicles carry no AI unit. Settle: give each vehicle its own Information.
		m.seats[s].set_side(team);
		m.seats[s].place(states[s].position, states[s].yaw, states[s].pose);
		m.players[s].set_vehicle(seated ? &m.seats[s] : nullptr);
		m.players[s].set_vehicle_body(0.0f, kInfantryNavMap);
		if (const std::optional<VehicleSeat> in = seated ? p_view.server_vehicles()->seat_of(slot) : std::nullopt) {
			const ServerVehicles &vehicles = *p_view.server_vehicles();
			// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (updateMemberPos reads the primary
			// object's position, so every seat of a vehicle stands where its hull does).
			m.seats[s].place(vehicles.world()->state(sim::VehicleSlot(in->vehicle)).body.com_position, states[s].yaw,
					states[s].pose);
			const LevelVehicleKind &kind = vehicles.level()->kinds[vehicles.level()->spawners[in->vehicle].kind];
			m.players[s].set_vehicle_body(
					change_vehicle_radius(kind), m.vehicle_query != nullptr ? kVehicleNavMap : kInfantryNavMap);
			m.seats[s].set_sensed_body(false, change_vehicle_radius(kind), m.config.perception.max_range_m);
		}
		for (int side = 1; side <= 2; ++side) {
			// WHY: the other side's information of a living soldier is what its bots' senses made of him, kept until he
			// dies or changes side.
			if (m.alive[s] != 0 && team == side) {
				m.know(side, own);
			} else if (team == side || m.alive[s] == 0) {
				m.forget(side, own);
			}
			m.seats[s].handle(side) = own.handle(side);
		}
		if (s < p_firing.size() && p_firing[s] != 0) {
			m.last_fire[s] = p_tick;
			m.fired[s] = 1;
		}
	}
	for (size_t s = 0; s < n; ++s) {
		ai::BotMain *const bot = m.sensing[s];
		if (bot == nullptr) {
			continue;
		}
		ai::SenseState sense;
		const int team = int(m.teams[s]);
		if (m.alive[s] != 0 && (team == 1 || team == 2)) {
			const sim::SoldierState &self = states[s];
			sense.camera = soldier_eye_camera(self, m.config.eye_heights);
			sense.camera_valid = true;
			sense.equipment = m.soldiers[s].handle(team);
			sense.requested_pose = self.target_pose == sim::Pose::Crouch ? int(ai::SoldierPose::Crouching)
					: self.target_pose == sim::Pose::Prone				 ? int(ai::SoldierPose::Lying)
																		 : int(ai::SoldierPose::Standing);
		}
		sense.view_distance = m.config.perception.max_range_m;
		sense.last_fire = m.fired[s] != 0 ? double(m.last_fire[s]) * double(sim::kTickSeconds) : -1000.0;
		bot->set_sense_state(sense);
	}
	m.shots.clear();
	for (const sim::bots::HeardShot &shot : p_shots) {
		m.shots.push_back({ int(shot.shooter), shot.origin, shot.tick });
	}
	for (const uint8_t bot : m.bots) {
		if (bot >= n || m.alive[bot] == 0 || m.perceptions[bot] == nullptr ||
				!sim::bots::perception_tick(bot, p_tick, m.config.perception.update_ticks)) {
			continue;
		}
		const sim::SoldierState &self = states[bot];
		sim::bots::PerceptionInput in;
		in.self = bot;
		in.team = m.teams[bot];
		in.tick = p_tick;
		const size_t pose = std::min<size_t>(size_t(self.pose), 2);
		in.eye = { self.position.x, self.position.y + m.config.eye_heights[pose], self.position.z };
		in.yaw = self.yaw;
		in.pitch = self.pitch;
		in.states = states.first(n);
		in.teams = std::span<const uint8_t>(m.teams.data(), n);
		in.alive = std::span<const uint8_t>(m.alive.data(), n);
		in.firing = p_firing.size() >= n ? p_firing.first(n) : std::span<const uint8_t>();
		in.shots = p_shots;
		in.world = &p_view.world();
		in.vehicles = p_view.vehicle_targets();
		in.seed = m.config.seed ^ (uint64_t(bot) << 32) ^ p_tick;
		for (size_t i = 0; i < 3; ++i) {
			in.eye_heights[i] = m.config.eye_heights[i];
		}
		m.perceptions[bot]->update(in);
		++m.perception_ticks;
	}
	for (int side = 1; side <= 2; ++side) {
		std::array<const sim::bots::PerceivedEnemy *, kMaxAiSlots> freshest{};
		for (const uint8_t bot : m.bots) {
			const sim::bots::Perception *const perception = m.perception_of(bot);
			if (m.teams[bot] != side || perception == nullptr) {
				continue;
			}
			for (const sim::bots::PerceivedEnemy &e : perception->enemies()) {
				if (!e.detected || e.slot >= kMaxAiSlots) {
					continue;
				}
				if (freshest[e.slot] == nullptr || e.last_seen > freshest[e.slot]->last_seen) {
					freshest[e.slot] = &e;
				}
			}
		}
		for (size_t s = 0; s < kMaxAiSlots; ++s) {
			SlotObject &proxy = m.perceived[size_t(side - 1)][s];
			if (freshest[s] == nullptr || s >= n || m.teams[s] == side) {
				m.forget(side, proxy);
				continue;
			}
			proxy.set_side(m.teams[s]);
			proxy.set_unit(m.battle_rows[s], m.strength_types[s], m.strategic_rows[s]);
			proxy.place(freshest[s]->last_position, kUnperceivedYaw, sim::Pose::Stand);
			m.know(side, proxy);
		}
	}
}

void HostAiWorld::set_area_temperature(size_t p_area, float p_temperature) {
	if (p_area < impl_->areas.size() && impl_->areas[p_area] != nullptr) {
		impl_->areas[p_area]->set_temperature(1, p_temperature);
		impl_->areas[p_area]->set_temperature(2, p_temperature);
	}
}

void HostAiWorld::set_control_point(size_t p_area, int p_owner, float p_take_over) {
	if (p_area < impl_->owners.size()) {
		impl_->owners[p_area] = p_owner;
		impl_->take_over[p_area] = p_take_over;
	}
}

void HostAiWorld::set_battle_strengths(
		uint8_t p_slot, const std::array<int, ai::kBattleStrengthCount> &p_strengths, int p_strength_type) {
	if (p_slot < kMaxAiSlots) {
		impl_->battle_rows[p_slot] = p_strengths;
		impl_->strength_types[p_slot] = p_strength_type;
	}
}

void HostAiWorld::set_strategic_strengths(
		uint8_t p_slot, const std::array<int, ai::kStrategicStrengthCount> &p_strengths) {
	if (p_slot < kMaxAiSlots) {
		impl_->strategic_rows[p_slot] = p_strengths;
	}
}

const ai::InformationManager &HostAiWorld::information() const {
	return impl_->information;
}

const ai::AIInformationGrid &HostAiWorld::grid(int p_side) const {
	return *impl_->grids[size_t(std::clamp(p_side, 1, 2) - 1)];
}

uint32_t HostAiWorld::information_of(int p_side, uint8_t p_slot) const {
	if (p_slot < kMaxAiSlots && (p_side == 1 || p_side == 2) && int(impl_->teams[p_slot]) != p_side) {
		return impl_->perceived[size_t(p_side - 1)][p_slot].information(p_side);
	}
	if (p_slot >= kMaxAiSlots || (p_side != 1 && p_side != 2)) {
		return ai::kNoHandle;
	}
	const uint32_t own = impl_->soldiers[p_slot].information(p_side);
	return own != ai::kNoHandle ? own : impl_->perceived[size_t(p_side - 1)][p_slot].information(p_side);
}

// WHY: a bot's senses name a soldier by his own object's Information (force_information), not the side's proxy.
uint32_t HostAiWorld::sensed_information(int p_side, uint8_t p_slot) const {
	if (p_slot >= kMaxAiSlots || (p_side != 1 && p_side != 2)) {
		return ai::kNoHandle;
	}
	return impl_->soldiers[p_slot].information(p_side);
}

const ai::Vec3 *HostAiWorld::known_enemy(int p_side, uint8_t p_slot) const {
	if (p_slot >= kMaxAiSlots || (p_side != 1 && p_side != 2)) {
		return nullptr;
	}
	const SlotObject &proxy = impl_->perceived[size_t(p_side - 1)][p_slot];
	return proxy.information(p_side) != ai::kNoHandle ? &proxy.position() : nullptr;
}

const sim::bots::Perception *HostAiWorld::perception(uint8_t p_slot) const {
	return p_slot < kMaxAiSlots ? impl_->perceptions[p_slot].get() : nullptr;
}

std::span<const uint8_t> HostAiWorld::bots() const {
	return impl_->bots;
}

ai::AIStrategicObjectManager &HostAiWorld::strategic() {
	return *impl_->strategic;
}

const ai::AIStrategicObjectManager &HostAiWorld::strategic() const {
	return *impl_->strategic;
}

ai::AIStrategicArea *HostAiWorld::area(size_t p_index) const {
	return p_index < impl_->areas.size() ? impl_->areas[p_index] : nullptr;
}

uint32_t HostAiWorld::perception_ticks() const {
	return impl_->perception_ticks;
}

sim::Tick HostAiWorld::game_tick() const {
	return impl_->tick;
}

double HostAiWorld::tick_seconds() const {
	return double(sim::kTickSeconds);
}

double HostAiWorld::update_time() const {
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - impl_->start).count();
}

float HostAiWorld::gravity() const {
	return impl_->config.gravity;
}

float HostAiWorld::altitude(const ai::Vec3 &p_position) const {
	sim::StaticHit hit;
	if (impl_->collision->ray(p_position, { 0.0f, -kProbeBelow, 0.0f }, sim::query_mask::kMovement, &hit)) {
		return p_position.y - hit.position.y;
	}
	return p_position.y - terrain_altitude(p_position.x, p_position.z);
}

float HostAiWorld::height(float p_x, float p_z) const {
	return terrain_altitude(p_x, p_z);
}

float HostAiWorld::terrain_altitude(float p_x, float p_z) const {
	const float top = impl_->config.level->nav->max().y + kProbeAbove;
	sim::StaticHit hit;
	if (impl_->collision->ray({ p_x, top, p_z },
				{ 0.0f, -(top - impl_->config.level->nav->min().y + kProbeBelow), 0.0f }, sim::query_mask::kMovement,
				&hit)) {
		return hit.position.y;
	}
	return impl_->config.level->nav->min().y;
}

ai::Vec2 HostAiWorld::world_min() const {
	const sim::Vec3 lo = impl_->config.level->nav->min();
	return { lo.x, lo.z };
}

ai::Vec2 HostAiWorld::world_max() const {
	const sim::Vec3 hi = impl_->config.level->nav->max();
	return { hi.x, hi.z };
}

// STAND-IN: inside the combat area means on the bots' main nav island; the CombatAreaTrigger volumes are not tested.
// Settle: test the mode's combat-area volumes.
bool HostAiWorld::inside_combat_area(const ai::Vec3 &p_position) const {
	uint32_t poly = 0;
	uint32_t island = 0;
	ai::Vec3 on{};
	return polygon(p_position, 0, poly, island, on) && island == impl_->config.level->main_component;
}

void HostAiWorld::world_player_ids(std::vector<int> &r_out) const {
	r_out.clear();
	for (size_t s = 0; s < kMaxAiSlots; ++s) {
		if (impl_->alive[s] != 0) {
			r_out.push_back(int(s));
		}
	}
}

ai::AiObject *HostAiWorld::player_object(int p_player_id) const {
	if (p_player_id < 0 || size_t(p_player_id) >= kMaxAiSlots || impl_->alive[size_t(p_player_id)] == 0) {
		return nullptr;
	}
	return &impl_->soldiers[size_t(p_player_id)];
}

bool HostAiWorld::collide_line_with_world(const ai::Vec3 &p_from, const ai::Vec3 &p_to, ai::Vec3 *r_hit) const {
	sim::StaticHit hit;
	const sim::Vec3 delta{ p_to.x - p_from.x, p_to.y - p_from.y, p_to.z - p_from.z };
	if (!impl_->collision->ray(p_from, delta, sim::query_mask::kProjectile, &hit)) {
		return false;
	}
	if (r_hit != nullptr) {
		*r_hit = hit.position;
	}
	return true;
}

// STAND-IN: the occupied objects are the living soldiers, a seated one as his seat object, where BF2 lists each
// vehicle's primary object once. Settle: give each host vehicle its own AI object.
void HostAiWorld::world_player_occupied_objects(
		std::vector<ai::AiObject *> &r_out, const ai::AiObjectPredicate *p_filter) const {
	Impl &m = *impl_;
	for (size_t s = 0; s < m.slots; ++s) {
		if (m.alive[s] == 0) {
			continue;
		}
		ai::AiObject *const object = m.players[s].current_vehicle();
		if (object != nullptr && (p_filter == nullptr || p_filter->predicate(*object))) {
			r_out.push_back(object);
		}
	}
}

// STAND-IN: the sight ray is the host's projectile ray through the static world, so the ignore list, the bot flag and
// the width go unused and no hit part is reported. Settle: BF2's collideLineWithObjects over the host's bodies.
bool HostAiWorld::collide_line_with_world(const ai::Vec3 &p_from, const ai::Vec3 &p_to,
		std::span<const ai::AiObject *const>, bool, float, bool, bool &r_hit) const {
	r_hit = false;
	return collide_line_with_world(p_from, p_to, nullptr);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/BFObjectEnvironment.cpp @c47317b (an object without a collision
// mesh is sensed at its position).
void HostAiWorld::pick_random_sense_position(
		ai::Vec3 &r_position, ai::Vec3 &r_local, const ai::Vec3 &, const ai::AiObject &p_object) {
	r_local = {};
	r_position = p_object.position();
}

// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/BFObjectEnvironment.cpp @c47317b (a soldier is sensed at his
// first camera, whatever the part).
bool HostAiWorld::pick_soldier_random_sense_position(
		ai::Vec3 &r_position, ai::Vec3 &r_local, const ai::AiObject &p_object, uint32_t &r_part) {
	return soldier_sense_position(r_position, r_local, p_object, r_part);
}

bool HostAiWorld::soldier_sense_position(
		ai::Vec3 &r_position, ai::Vec3 &r_local, const ai::AiObject &p_object, uint32_t) {
	if (!p_object.is_of_type(ai::InformationType::Soldier)) {
		return false;
	}
	const ai::SoldierPose pose = p_object.soldier_pose();
	const size_t index = pose == ai::SoldierPose::Lying ? 2 : pose == ai::SoldierPose::Crouching ? 1 : 0;
	r_local = { 0.0f, impl_->config.eye_heights[index], 0.0f };
	const ai::Vec3 &at = p_object.position();
	r_position = { at.x, at.y + r_local.y, at.z };
	return true;
}

uint32_t HostAiWorld::force_information(ai::AiObject &r_object, int p_side, bool p_add_to_grid) {
	Impl &m = *impl_;
	const uint32_t id = r_object.object_id();
	const uint32_t known = r_object.information(p_side);
	if (known != ai::kNoHandle || (p_side != 1 && p_side != 2) || id >= m.slots ||
			(&r_object != &m.soldiers[id] && &r_object != &m.seats[id])) {
		return known;
	}
	SlotObject &soldier = m.soldiers[id];
	const uint32_t types = 1u << uint32_t(ai::InformationType::Soldier);
	// STAND-IN: a sensed soldier's knowledge takes the host soldiers' basic temperature and time difference, where
	// BF2 reads both from the AI template. Settle: BF3 values.
	const uint32_t handle = m.factory->request_information_known(
			ai::kNoHandle, &soldier, types, m.tick, kSensedDegenerationSeconds, 1.0f, 0, p_side);
	if (handle == ai::kNoHandle) {
		return handle;
	}
	m.factory->request_information_plug_in(handle, ai::PlugInRequest::Unit, false);
	m.factory->request_information_plug_in(handle, ai::PlugInRequest::Physical, false);
	soldier.handle(p_side) = handle;
	m.seats[id].handle(p_side) = handle;
	if (p_add_to_grid) {
		add_information_to_grid(soldier, p_side);
	}
	return handle;
}

void HostAiWorld::set_sensing_bot(uint8_t p_slot, ai::BotMain *p_bot) {
	Impl &m = *impl_;
	if (p_slot >= kMaxAiSlots) {
		return;
	}
	if (m.sensing[p_slot] != nullptr && m.sensing[p_slot] != p_bot) {
		m.sensing[p_slot]->detach_senses();
		if (ai::CommunicationAgent *const agent = m.sensing[p_slot]->communication()) {
			agent->set_spot_hub(nullptr);
		}
	}
	m.sensing[p_slot] = p_bot;
	if (p_bot == nullptr) {
		return;
	}
	if (m.sense_randoms[p_slot] == nullptr) {
		// STAND-IN: each bot's senses draw from their own generator, where BF2's draw from the one AIRandom, so the
		// senses leave the other AI draws as they were. Settle: one generator once nothing pins the draw order.
		m.sense_randoms[p_slot] = std::make_unique<ai::AIRandom>(ai::AIRandom::seed_for(m.config.seed, p_slot));
		m.sense_randoms[p_slot]->init();
	}
	ai::SenseServices services;
	services.information = &m.information;
	services.timer = m.sense_clock.get();
	services.objects = this;
	services.world = this;
	services.random = m.sense_randoms[p_slot].get();
	p_bot->attach_senses(services);
	if (ai::CommunicationAgent *const agent = p_bot->communication()) {
		agent->set_spot_hub(m.spot_hub.get());
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/CommunicationHub.cpp @c47317b (enemySpottedByAI reads the sighting's
// Information and the strategic areas, then tells the game).
// WHY: the senses' Information and the strategic areas live in this world, so the spotting hub is built over them.
void HostAiWorld::set_spot_game(ai::AiGame *p_game) {
	Impl &m = *impl_;
	if (p_game == nullptr) {
		m.spot_hub.reset();
		return;
	}
	ai::CommunicationHubServices services;
	services.timer = m.sense_clock.get();
	services.game = p_game;
	services.information = &m.information;
	services.objects = m.strategic.get();
	m.spot_hub = std::make_unique<ai::CommunicationHub>(services);
	m.spot_hub->reset();
	for (ai::BotMain *const bot : m.sensing) {
		ai::CommunicationAgent *const agent = bot != nullptr ? bot->communication() : nullptr;
		if (agent != nullptr) {
			agent->set_spot_hub(m.spot_hub.get());
		}
	}
}

ai::BotSenses *HostAiWorld::senses_of(const ai::AiObject &p_object) const {
	const Impl &m = *impl_;
	const uint32_t id = p_object.object_id();
	if (id >= kMaxAiSlots || m.sensing[id] == nullptr || (&p_object != &m.soldiers[id] && &p_object != &m.seats[id])) {
		return nullptr;
	}
	return m.sensing[id]->senses();
}

// WHY: every host bot runs at the full level of detail, which BotSenses does not count as an active bot.
bool HostAiWorld::is_active_bot(const ai::AiObject &) const {
	return false;
}

// STAND-IN: the side's grid keeps the host perception's proxies, so BotSenses' sightings are not added to it.
// Settle: the proxies give way to BotSenses' knowledge.
void HostAiWorld::add_information_to_grid(const ai::AiObject &, int) {}

std::span<const ai::AiShot> HostAiWorld::recent_shots() const {
	return impl_->shots;
}

const ai::NavClusterMap *HostAiWorld::create_graph() const {
	return impl_->config.level->clusters.get();
}

bool HostAiWorld::control_point_info(uint32_t p_id, ai::Vec3 &r_position, float &r_radius, bool &r_active) const {
	const std::vector<BotStrategicArea> &areas = impl_->config.level->areas;
	if (p_id >= areas.size() || areas[p_id].kind == BotStrategicArea::Kind::TdmCluster) {
		return false;
	}
	r_position = areas[p_id].centre;
	r_radius = areas[p_id].radius;
	r_active = true;
	return true;
}

int HostAiWorld::owner_of_control_point(uint32_t p_id) const {
	return p_id < impl_->owners.size() ? impl_->owners[p_id] : 0;
}

bool HostAiWorld::control_point_takeable(uint32_t p_id) const {
	const std::vector<BotStrategicArea> &areas = impl_->config.level->areas;
	return p_id < areas.size() && areas[p_id].takeable;
}

float HostAiWorld::control_point_take_over_counter(uint32_t p_id) const {
	return p_id < impl_->take_over.size() ? impl_->take_over[p_id] : 1.0f;
}

int HostAiWorld::number_of_maps() const {
	return impl_->vehicle_query != nullptr ? kVehicleNavMap + 1 : kInfantryNavMap + 1;
}

bool HostAiWorld::polygon(
		const ai::Vec3 &p_position, int p_map, uint32_t &r_polygon, uint32_t &r_island, ai::Vec3 &r_on) const {
	const BotLevel &level = *impl_->config.level;
	const bool vehicle = p_map == kVehicleNavMap && impl_->vehicle_query != nullptr;
	if (p_map != kInfantryNavMap && !vehicle) {
		return false;
	}
	sim::NavQuery &query = vehicle ? *impl_->vehicle_query : *impl_->query;
	const size_t mesh = size_t(std::max(impl_->vehicle_mesh, 0));
	const sim::NavWorld &nav = vehicle ? *level.vehicle_navs[mesh] : *level.nav;
	sim::NavPolyRef ref = 0;
	sim::Vec3 on{};
	if (!query.nearest(p_position, kPolygonExtents, &ref, &on) || ref == 0) {
		return false;
	}
	r_polygon = sim::nav_poly_index(nav, ref);
	r_island = sim::nav_poly_component(nav, vehicle ? level.vehicle_components[mesh] : level.components, ref);
	r_on = on;
	return true;
}

int HostAiWorld::number_of_control_points(int p_side) const {
	int count = 0;
	for (size_t i = 0; i < impl_->owners.size(); ++i) {
		count += impl_->config.level->areas[i].kind != BotStrategicArea::Kind::TdmCluster && impl_->owners[i] == p_side
				? 1
				: 0;
	}
	return count;
}

// INFERRED: the count includes squad 0, so the 32 squads give 33, where OpenBF2
// Code/BF2/AI/AIInterface/BFKnowledge/BFGame.cpp @c47317b gives 10. Settle: the squad port's index range.
int HostAiWorld::max_number_of_squads() const {
	return int(net::kMaxSquads) + 1;
}

int HostAiWorld::max_number_of_squad_members() const {
	return impl_->config.squad_size != 0 ? int(impl_->config.squad_size) : int(kDefaultSquadSize);
}

ai::SquadPlayer *HostAiWorld::player(int p_player_id) const {
	if (p_player_id < 0 || size_t(p_player_id) >= impl_->slots || impl_->teams[size_t(p_player_id)] == 0) {
		return nullptr;
	}
	return &impl_->players[size_t(p_player_id)];
}

std::vector<ai::SquadPlayer *> HostAiWorld::all_players() const {
	std::vector<ai::SquadPlayer *> out;
	for (size_t s = 0; s < impl_->slots; ++s) {
		if (impl_->teams[s] != 0) {
			out.push_back(&impl_->players[s]);
		}
	}
	return out;
}

ai::SquadBot *HostAiWorld::bot_from_player_id(int p_player_id) const {
	return p_player_id >= 0 && size_t(p_player_id) < kMaxAiSlots ? impl_->squad_bots[size_t(p_player_id)] : nullptr;
}

bool HostAiWorld::is_valid_position(const ai::Vec3 &p_position) const {
	return inside_combat_area(p_position);
}

bool HostAiWorld::is_valid_position_on(const ai::Vec3 &p_position, int p_map) const {
	if (p_map == kInfantryNavMap) {
		return is_valid_position(p_position);
	}
	uint32_t poly = 0;
	uint32_t island = 0;
	ai::Vec3 on{};
	return inside_combat_area(p_position) && polygon(p_position, p_map, poly, island, on);
}

void HostAiWorld::set_squad_bot(uint8_t p_slot, ai::SquadBot *p_bot) {
	if (p_slot < kMaxAiSlots) {
		impl_->squad_bots[p_slot] = p_bot;
	}
}

namespace {

bool squad_slot(const TdmRules &p_rules, int p_squad, const ai::SquadPlayer &p_player, uint8_t &r_slot) {
	const int id = p_player.id();
	if (id < 0 || id >= int(net::kMaxPlayerRows) || p_squad < 1 || p_squad > int(net::kMaxSquads)) {
		return false;
	}
	r_slot = uint8_t(id);
	return p_player.side() == int(p_rules.team_of(r_slot));
}

bool lands_in_created(const SquadTable &p_squads, uint8_t p_slot, uint8_t p_team, uint8_t p_squad) {
	if (!p_squads.members(p_team, p_squad).empty()) {
		return false;
	}
	for (uint8_t q = 1; q < p_squad; ++q) {
		const std::span<const uint8_t> members = p_squads.members(p_team, q);
		if (members.empty() || (members.size() == 1 && members.front() == p_slot)) {
			return false;
		}
	}
	return true;
}

}

// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/BFSquad.cpp @c47317b (joinSquad and isSquadLeader).
// STAND-IN: a join creates a squad only as the side's lowest empty one. Settle: BF3's squad create rule.
bool RulesSquadService::join_squad(int p_squad, const ai::SquadPlayer &p_player) {
	uint8_t slot = 0;
	if (!squad_slot(rules_, p_squad, p_player, slot)) {
		return false;
	}
	const SquadTable &squads = rules_.squads();
	const uint8_t squad = uint8_t(p_squad);
	if (squads.squad_of(slot) == squad) {
		return true;
	}
	net::SquadRequest request;
	request.squad = squad;
	if (squads.members(squads.team_of(slot), squad).empty()) {
		if (!lands_in_created(squads, slot, squads.team_of(slot), squad)) {
			return false;
		}
		request.op = net::SquadOp::Create;
	}
	return rules_.request_squad(slot, request) == SquadRefusal::None && squads.squad_of(slot) == squad;
}

// STAND-IN: the leave is openBF3's own, over the server's squad table. Settle: BF3's squad leave rule.
bool RulesSquadService::exit_squad(int p_squad, const ai::SquadPlayer &p_player) {
	uint8_t slot = 0;
	if (!squad_slot(rules_, p_squad, p_player, slot) || rules_.squads().squad_of(slot) != uint8_t(p_squad)) {
		return false;
	}
	net::SquadRequest request;
	request.op = net::SquadOp::Leave;
	return rules_.request_squad(slot, request) == SquadRefusal::None;
}

bool RulesSquadService::is_squad_leader(int p_squad, const ai::SquadPlayer &p_player) const {
	uint8_t slot = 0;
	return squad_slot(rules_, p_squad, p_player, slot) && rules_.squads().squad_of(slot) == uint8_t(p_squad) &&
			rules_.squads().leader(slot);
}

// INFERRED: a focus-point marker's aim point is its flag's position (notes R13-SO-a A4: the attached entity's bounding
// box centre). Settle: the capture point entity's bounds.
bool RulesSquadService::squad_order_position(int p_side, int p_squad, ai::Vec3 &r_position) const {
	const std::optional<uint32_t> marker = rules_.focus_orders().marker_of(uint8_t(p_side), uint8_t(p_squad));
	const sim::logic::ConquestNatives *conquest = rules_.natives().conquest();
	if (!marker.has_value() || conquest == nullptr || *marker >= conquest->points().size()) {
		return false;
	}
	r_position = conquest->points()[*marker].position;
	return true;
}

// INFERRED: a bot leader's issued order is his order on the flag whose focus radius holds its position (notes R13-SO-a
// B). Settle: how a BF3 squad leader picks the flag, A4, for a leader without a view.
void RulesSquadService::issue_squad_order(int p_squad, int p_side, int, const ai::Vec3 &p_position) {
	const sim::logic::ConquestNatives *conquest = rules_.natives().conquest();
	const std::span<const uint8_t> members = rules_.squads().members(uint8_t(p_side), uint8_t(p_squad));
	if (conquest == nullptr || members.empty()) {
		return;
	}
	const std::span<const sim::logic::ConquestPointView> points = conquest->points();
	for (size_t i = 0; i < points.size(); ++i) {
		const sim::logic::FocusPointMarker &f = points[i].focus;
		const float dx = points[i].position.x - p_position.x, dz = points[i].position.z - p_position.z;
		if (sim::logic::pickable_focus_point(f) && dx * dx + dz * dz <= f.radius * f.radius) {
			rules_.focus_order(members.front(), uint32_t(i));
			return;
		}
	}
}

// WHY: BF3 multiplayer has no commander to ask for an order.
void RulesSquadService::request_new_commander_order(int p_squad, const ai::SquadPlayer &p_player) {
	(void)p_squad;
	(void)p_player;
}

struct HostAiBots::Impl {
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CommunicationAgent.cpp @c47317b (the agent reads its bot's
	// equipment, the Information pool, the bot's input and the players' AI flags and agents).
	struct SeatRadio final : ai::RadioOwner {
		Impl *impl = nullptr;
		uint8_t slot = 0;

		const ai::Information *radio_information(uint32_t p_handle) const override {
			return impl->information.information(p_handle);
		}
		uint32_t radio_equipment() const override { return impl->seats[slot].equipment; }
		// STAND-IN: a host soldier is never airborne, as the host keeps no fall or parachute state for the AI.
		// Settle: the soldier's airborne state once the host reports one.
		bool radio_air_born() const override { return false; }
		void radio_input(ai::PlayerInputMap p_input, float p_value) override {
			if (ai::BotMain *const bot = impl->seats[slot].bot) {
				bot->set_input(int(p_input), p_value);
			}
		}
		bool radio_player_is_ai(int p_player_id, bool &r_is_ai) const override {
			if (!impl->valid(p_player_id)) {
				return false;
			}
			r_is_ai = impl->view.bot(uint8_t(p_player_id));
			return true;
		}
		ai::CommunicationAgent *radio_bot_agent(const ai::AiObject &p_object) const override {
			const int player = p_object.player_id();
			if (player < 0 || size_t(player) >= kMaxAiSlots || impl->seats[size_t(player)].bot == nullptr) {
				return nullptr;
			}
			return impl->seats[size_t(player)].bot->communication();
		}
	};

	struct Seat {
		SeatRadio radio;
		ai::BotMain *bot = nullptr;
		ai::InfantryBody *body = nullptr;
		BotSeat *host = nullptr;
		const ai::BehaviourTuning *tuning = nullptr;
		uint32_t equipment = ai::kNoHandle;
		uint32_t life = UINT32_MAX;
		int personality_side = 0;
		bool alive = false;
		bool down = false;
		uint64_t order_serial = 0;
	};

	Impl(const ServerView &r_view, float p_call_seconds, MedicCall p_medic_call, ai::RadioReplyTiming p_reply) :
			view(r_view), voices(p_call_seconds, p_reply), medic_call(std::move(p_medic_call)) {}

	const ServerView &view;
	ai::CallRadioVoices voices;
	MedicCall medic_call;
	float view_distance = 0.0f;
	float max_health = 100.0f;
	// SOURCE: bf3dump soldier (stand, crouch and prone eye 1.6, 1.0 and 0.3 m), kept until set_eye_heights gives the
	// motor's.
	float eye_heights[3] = { 1.6f, 1.0f, 0.3f };
	sim::Tick tick = 0;
	sim::Tick stepped = UINT32_MAX;
	ai::AiSettings settings;
	ai::InformationManager information;
	std::unique_ptr<ai::InformationFactory> factory;
	std::array<SlotObject, kMaxAiSlots> soldiers;
	std::array<Seat, kMaxAiSlots> seats;
	ai::AIEventCourier events;
	// WHY: the bots AIMain owns point at these, so they are declared first and destroyed last.
	std::unique_ptr<ai::BotBehaviourManager> behaviours;
	std::vector<ai::PatternSlot> patterns;
	std::unique_ptr<ai::PatternHooks> pattern_hooks;
	std::unique_ptr<ai::AIMain> main;
	std::unique_ptr<ai::CommunicationHub> hub;

	bool valid(int p_player_id) const { return p_player_id >= 0 && size_t(p_player_id) < view.states().size(); }

	bool down(uint8_t p_slot) const {
		const std::span<const DownedSoldier> downed = view.downed();
		return std::any_of(downed.begin(), downed.end(), [&](const DownedSoldier &d) { return d.slot == p_slot; });
	}

	// SOURCE: notes R13-SO-b B1 and B2 (a rose command reaches every teammate's soldier, stored with its issuer).
	// INFERRED: a human's FollowMe is the pin's radio 12, which updateIncomingMessages hears. Settle: BF2's name of 12.
	void hear_rose_command(uint8_t p_slot) {
		Seat &seat = seats[p_slot];
		const StoredOrder order = view.stored_order(p_slot);
		if (seat.bot == nullptr || order.serial <= seat.order_serial) {
			return;
		}
		seat.order_serial = order.serial;
		ai::RadioMessageSettings settings;
		if (order.type == sim::commo::OrderType::FollowMe && valid(order.issuer) && !view.bot(order.issuer) &&
				voices.settings(ai::kRadioRejoinLeader, settings)) {
			events.event_radio_message(settings, order.issuer, p_slot);
		}
	}
};

// SOURCE: notes R2-E2 B (a rose command shows on its receiver for 10.0 s).
// STAND-IN: a bot keeps a heard yes or no that long and sends one no more often than its listeners' VO interval
// (sound/vo/vo_system IntervalDefault, notes R13-SO-b C). Settle: BF3 has no bot; a playtest of the replies.
ai::RadioReplyTiming radio_reply_timing(const core::audio::VoGlobalConstants &p_vo) {
	constexpr float kRoseCommandShownSeconds = 10.0f;
	const std::optional<float> interval = p_vo.number("IntervalDefault");
	if (!interval.has_value() || *interval < 0.0f) {
		return {};
	}
	return ai::RadioReplyTiming{ kRoseCommandShownSeconds, *interval };
}

HostAiBots::HostAiBots(const ServerView &r_view, float p_view_distance, float p_call_seconds, MedicCall p_medic_call,
		const ai::AiSettings &p_settings, ai::RadioReplyTiming p_reply) :
		impl_(std::make_unique<Impl>(r_view, p_call_seconds, std::move(p_medic_call), p_reply)) {
	Impl &m = *impl_;
	m.view_distance = p_view_distance;
	m.settings = p_settings;
	m.settings.max_bots = -1;
	m.settings.max_bots_include_humans = false;
	ai::KnowledgeContext context;
	context.information = &m.information;
	context.timer = this;
	m.factory = std::make_unique<ai::InformationFactory>(context);
	for (uint8_t s = 0; s < kMaxAiSlots; ++s) {
		m.soldiers[s].set_slot(s, false);
	}
	ai::AiMainServices services;
	services.settings = &m.settings;
	services.timer = this;
	services.information = &m.information;
	services.game = this;
	services.factory = this;
	m.main = std::make_unique<ai::AIMain>(services);
	m.settings.max_bots = int32_t(kMaxAiSlots);
	ai::CommunicationHubServices hub;
	hub.radio = this;
	hub.voices = &m.voices;
	hub.timer = this;
	hub.game = this;
	hub.bots = &m.main->bot_manager();
	hub.information = &m.information;
	m.hub = std::make_unique<ai::CommunicationHub>(hub);
	ai::AiEventServices events;
	events.main = m.main.get();
	events.hub = m.hub.get();
	events.information = &m.information;
	m.events.attach(events);
}

HostAiBots::~HostAiBots() = default;

ai::BotMain *HostAiBots::admit(
		uint8_t p_slot, ai::InfantryBody &r_body, const ai::BehaviourTuning &p_tuning, BotSeat *p_seat) {
	Impl &m = *impl_;
	if (p_slot >= kMaxAiSlots || m.seats[p_slot].bot != nullptr) {
		return nullptr;
	}
	Impl::Seat &seat = m.seats[p_slot];
	seat.body = &r_body;
	seat.host = p_seat;
	seat.tuning = &p_tuning;
	const int side = m.valid(p_slot) ? int(m.view.team(p_slot)) : 0;
	m.soldiers[p_slot].set_side(side);
	if (seat.equipment == ai::kNoHandle) {
		seat.equipment = m.factory->request_information_real(ai::kNoHandle, &m.soldiers[p_slot], 0, 1.0f, m.tick, 0);
		m.factory->request_information_plug_in(seat.equipment, ai::PlugInRequest::ControlInfo, true);
	}
	m.events.event_player_created(true);
	if (!m.main->add_unspawned_bot(p_slot, side, m.settings.personality(side))) {
		seat.body = nullptr;
		return nullptr;
	}
	seat.personality_side = side;
	seat.bot = static_cast<ai::BotMain *>(m.main->bot_manager().bot_from_player_id(p_slot));
	seat.bot->set_in_transition_phase(true);
	seat.bot->attach_communication(m.voices, *m.hub);
	seat.radio.impl = &m;
	seat.radio.slot = p_slot;
	seat.bot->communication()->set_owner(&seat.radio);
	return seat.bot;
}

void HostAiBots::remove(uint8_t p_slot) {
	Impl &m = *impl_;
	if (p_slot >= kMaxAiSlots || m.seats[p_slot].bot == nullptr) {
		return;
	}
	m.seats[p_slot].bot->update_bot(false, false);
	m.events.event_player_disconnect(p_slot);
	m.seats[p_slot].bot = nullptr;
	m.seats[p_slot].body = nullptr;
	m.seats[p_slot].host = nullptr;
}

void HostAiBots::step(sim::Tick p_tick) {
	Impl &m = *impl_;
	if (m.stepped == p_tick) {
		return;
	}
	m.stepped = p_tick;
	m.tick = p_tick;
	const bool playing = !m.view.input_restricted() && m.view.phase() == net::MatchPhase::InRound;
	for (uint8_t s = 0; s < kMaxAiSlots; ++s) {
		Impl::Seat &seat = m.seats[s];
		if (seat.bot == nullptr || seat.host == nullptr) {
			continue;
		}
		const BotSeatState prepared = seat.host->prepare(p_tick, playing);
		if (prepared.state != nullptr) {
			observe(s, *prepared.state, prepared.alive, p_tick);
		}
	}
	for (uint8_t s = 0; s < kMaxAiSlots; ++s) {
		m.hear_rose_command(s);
	}
	if (playing) {
		m.main->action();
	}
	for (Impl::Seat &seat : m.seats) {
		if (seat.bot != nullptr && seat.host != nullptr) {
			seat.host->acted(p_tick);
		}
	}
}

void HostAiBots::set_max_health(float p_max_health) {
	impl_->max_health = p_max_health;
}

void HostAiBots::set_eye_heights(const float (&p_heights)[3]) {
	std::copy(std::begin(p_heights), std::end(p_heights), std::begin(impl_->eye_heights));
}

void HostAiBots::observe(uint8_t p_slot, const sim::SoldierState &p_state, bool p_alive, sim::Tick p_tick) {
	Impl &m = *impl_;
	m.tick = p_tick;
	if (p_slot >= kMaxAiSlots || m.seats[p_slot].bot == nullptr) {
		return;
	}
	Impl::Seat &seat = m.seats[p_slot];
	ai::BotMain &bot = *seat.bot;
	SlotObject &soldier = m.soldiers[p_slot];
	const int side = int(m.view.team(p_slot));
	soldier.set_side(side);
	soldier.place(p_state.position, p_state.yaw, p_state.pose);
	soldier.set_camera(soldier_eye_camera(p_state, m.eye_heights));
	soldier.set_health(p_alive && m.max_health > 0.0f ? std::clamp(p_state.health / m.max_health, 0.0f, 1.0f) : 0.0f);
	if (side != seat.personality_side) {
		seat.personality_side = side;
		bot.set_personality(m.settings.personality(side));
	}
	if (!p_alive) {
		bot.update_bot(false, false);
		if (seat.alive && m.down(p_slot)) {
			seat.down = true;
			m.events.event_man_down(p_slot, soldier);
		} else if (seat.alive || (seat.down && !m.down(p_slot))) {
			seat.down = false;
			m.events.event_player_killed(p_slot, side);
		}
		seat.alive = false;
		return;
	}
	const bool revived = !seat.alive && seat.down && p_state.life == seat.life;
	const bool spawned = !revived && p_state.life != seat.life;
	if (spawned && seat.life != UINT32_MAX && !bot.in_transition_phase()) {
		m.events.event_player_killed(p_slot, side);
	}
	bot.update_bot(true, false);
	if (revived) {
		m.events.event_revived(p_slot);
	} else if (spawned) {
		bot.set_current_equipment(seat.equipment);
		m.events.event_player_spawned(p_slot);
	}
	seat.alive = true;
	seat.down = false;
	seat.life = p_state.life;
}

const ai::AIMain &HostAiBots::main() const {
	return *impl_->main;
}

core::Status HostAiBots::set_pattern_behaviours(
		std::span<const ai::PatternBinding> p_bindings, std::unique_ptr<ai::PatternHooks> p_hooks) {
	Impl &m = *impl_;
	m.pattern_hooks = std::move(p_hooks);
	m.behaviours = std::make_unique<ai::BotBehaviourManager>(m.settings);
	return ai::create_pattern_behaviours(*m.behaviours, p_bindings, m.patterns);
}

sim::Tick HostAiBots::game_tick() const {
	return impl_->tick;
}

double HostAiBots::tick_seconds() const {
	return double(sim::kTickSeconds);
}

double HostAiBots::update_time() const {
	return double(impl_->tick) * double(sim::kTickSeconds);
}

bool HostAiBots::is_playing() const {
	return impl_->view.phase() == net::MatchPhase::InRound;
}

int HostAiBots::max_number_of_players() const {
	return int(std::min(impl_->view.states().size(), kMaxAiSlots));
}

bool HostAiBots::is_valid_player_id(int p_player_id) const {
	return impl_->valid(p_player_id) && size_t(p_player_id) < kMaxAiSlots;
}

int HostAiBots::player_side(int p_player_id) const {
	return is_valid_player_id(p_player_id) ? int(impl_->view.team(uint8_t(p_player_id))) : 0;
}

bool HostAiBots::player_is_ai(int p_player_id) const {
	return is_valid_player_id(p_player_id) && impl_->view.bot(uint8_t(p_player_id));
}

// WHY: the host admits, damages, respawns, names, sides and scores its soldiers, so these game calls do nothing.
bool HostAiBots::add_bot(int &, int &, std::string &) {
	return false;
}

void HostAiBots::terminate_player(int) {}

void HostAiBots::give_damage(ai::AiObject *, int, int, float) {}

float HostAiBots::recommended_view_distance() const {
	return impl_->view_distance;
}

void HostAiBots::respawn_bot(int) {}

void HostAiBots::set_bot_name_unused(const std::string &) {}

ai::AiObject *HostAiBots::player_vehicle(int p_player_id) const {
	return is_valid_player_id(p_player_id) && impl_->seats[size_t(p_player_id)].alive
			? &impl_->soldiers[size_t(p_player_id)]
			: nullptr;
}

ai::AiObject *HostAiBots::player_default_vehicle(int p_player_id) const {
	return player_vehicle(p_player_id);
}

void HostAiBots::occupied_objects(std::vector<std::pair<int, ai::AiObject *>> &r_out) const {
	for (size_t s = 0; s < kMaxAiSlots; ++s) {
		if (impl_->seats[s].alive) {
			r_out.push_back({ int(s), &impl_->soldiers[s] });
		}
	}
}

uint32_t HostAiBots::force_information(ai::AiObject &r_object, int p_side, bool) {
	return r_object.information(p_side);
}

// STAND-IN: a player's camera is his soldier's feet transform facing his yaw. Settle: the soldier's eye and pitch.
bool HostAiBots::player_camera(int p_player_id, ai::Transform &r_camera) const {
	const ai::AiObject *const soldier = player_vehicle(p_player_id);
	if (soldier == nullptr) {
		return false;
	}
	r_camera = soldier->transformation();
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/BFGame.cpp @c47317b (enemySpottedByAI: the engine sends the
// spotter's spotted message for the object).
void HostAiBots::enemy_spotted_by_ai(int p_spotter, const ai::AiObject &) {
	if (p_spotter >= 0 && size_t(p_spotter) < kMaxAiSlots) {
		impl_->view.post_spot_press(uint8_t(p_spotter));
	}
}

int HostAiBots::player_score(int) const {
	return 0;
}

void HostAiBots::set_player_side(int, int) {}

std::unique_ptr<ai::Bot> HostAiBots::create_bot(
		int p_player_id, uint32_t p_bot_id, const float *p_personality, int p_side) {
	if (p_player_id < 0 || size_t(p_player_id) >= kMaxAiSlots) {
		return nullptr;
	}
	const Impl::Seat &seat = impl_->seats[size_t(p_player_id)];
	if (seat.body == nullptr || seat.tuning == nullptr) {
		return nullptr;
	}
	auto bot = std::make_unique<ai::BotMain>(p_bot_id, p_player_id, p_side, *seat.body, *seat.tuning, p_personality);
	bot->set_plan_information(&impl_->information);
	for (const ai::PatternSlot &slot : impl_->patterns) {
		bot->add_pattern_behaviour(*slot.behaviour, slot.weight);
	}
	bot->set_pattern_hooks(impl_->pattern_hooks.get());
	return bot;
}

namespace {

std::optional<sim::commo::OrderType> radio_rose_command(int p_type) {
	switch (p_type) {
		case ai::kRadioPositionAcknowledged:
		case ai::kRadioAttackAccepted:
		case ai::kRadioDefendAccepted:
		case ai::kRadioMoveAccepted:
			return sim::commo::OrderType::RogerThat;
		case ai::kRadioPositionUnreachable:
			return sim::commo::OrderType::Negative;
		default:
			return std::nullopt;
	}
}

}

void HostAiBots::send_radio_message(int p_sender, int, const ai::RadioMessage &p_message) {
	Impl &m = *impl_;
	if (p_sender < 0 || size_t(p_sender) >= kMaxAiSlots) {
		return;
	}
	// INFERRED: a bot's yes or no is the rose command a player would choose, sent to every teammate with a soldier
	// (notes R13-SO-b B1); BF3 raises no reply of its own (R13-SO-b A). Settle: BF2's names of the pin's types.
	if (const std::optional<sim::commo::OrderType> rose = radio_rose_command(p_message.type)) {
		const uint8_t sender = uint8_t(p_sender);
		const size_t slots = std::min(m.view.states().size(), kMaxAiSlots);
		for (size_t t = 0; t < slots; ++t) {
			if (t != sender && m.view.team(uint8_t(t)) == m.view.team(sender) && m.view.alive(uint8_t(t))) {
				m.view.post_order(sender, net::OrderRequest{ *rose, uint8_t(t) });
			}
		}
		return;
	}
	if (p_message.type != ai::kRadioCallForMedic || !m.medic_call) {
		return;
	}
	const std::optional<uint8_t> medic = m.medic_call(uint8_t(p_sender));
	ai::RadioMessageSettings settings;
	if (medic.has_value() && m.voices.settings(p_message.type, settings)) {
		m.events.event_radio_message(settings, p_sender, *medic);
	}
}

}
