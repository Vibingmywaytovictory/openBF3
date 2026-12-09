#pragma once

#include "bf3/core/audio/vo_constants.h"
#include "bf3/core/gameplay/capsule_pose_table.h"
#include "bf3/core/gameplay/material_grid.h"
#include "bf3/core/gameplay/soldier_def.h"
#include "bf3/core/gameplay/specializations.h"
#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/core/gameplay/weapon_switching.h"
#include "bf3/core/result.h"
#include "bf3/host/gadgets.h"
#include "bf3/host/kits.h"
#include "bf3/host/lag_comp.h"
#include "bf3/host/level_load.h"
#include "bf3/host/loadout.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/command.h"
#include "bf3/sim/soldier_state.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/vehicles/vehicle_targets.h"
#include "bf3/sim/weapons/ballistics.h"
#include "bf3/sim/weapons/gadgets.h"
#include "bf3/sim/weapons/mechanics_tuning.h"
#include "bf3/sim/weapons/suppression.h"
#include "bf3/sim/weapons/surface_materials.h"
#include "bf3/sim/weapons/weapon_sim.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace bf3::core {
class Install;
}

namespace bf3::host {

class SquadTable;

class GunplayObserver {
public:
	virtual ~GunplayObserver() = default;

	virtual void weapon_tick(uint8_t p_slot, const sim::Command &p_command, const sim::weapons::SoldierWeaponsState &p_after,
			const sim::weapons::WeaponTickOutput &p_out) {
		(void)p_slot, (void)p_command, (void)p_after, (void)p_out;
	}

	virtual void projectiles(uint32_t p_tick, const sim::weapons::ProjectileStepOutput &p_out, std::span<const sim::weapons::Projectile> p_live) {
		(void)p_tick, (void)p_out, (void)p_live;
	}

	virtual void damage(uint32_t p_tick, const sim::weapons::DamageEvent &p_event, bool p_applied, float p_health_after) {
		(void)p_tick, (void)p_event, (void)p_applied, (void)p_health_after;
	}

	virtual bool wants_rewind_rows() const { return false; }
	virtual void rewind_rows(uint32_t p_tick, std::span<const RewindTraceRow> p_rows) { (void)p_tick, (void)p_rows; }
};

struct GunplayConfig {
	std::string mechanics_cfg = std::string(sim::weapons::kMechanicsTuningPath);
	uint64_t match_seed = 0;
	LagCompConfig lag;

	bool exact_aim = false;
	bool infinite_magazine = false;

	bool friendly_fire = false;

	uint32_t target_bots = 0;
	uint8_t target_team = 2;

	uint8_t player_kit = 0;
	uint8_t player_team = 0;
	std::shared_ptr<GunplayObserver> observer;

	uint16_t defib_def = sim::weapons::kNoWeapon;
};

struct GunplayStats {
	double weapons_ms = 0, projectiles_ms = 0, rewind_ms = 0;
	uint64_t shots = 0, hits = 0, deaths = 0, damage_dropped = 0;
	uint64_t weapon_precondition_failures = 0;
	uint64_t melee_takedowns = 0, melee_takedown_kills = 0, melee_slashes = 0, melee_slash_misses = 0;
	LagCompStats lag;

	uint64_t slot_field_clamped = 0;
	uint64_t slot_select_empty = 0;
	uint64_t fire_mode_changes = 0;
	uint64_t view_refused = 0;
	uint64_t no_ack_state = 0;
	uint64_t team_damage_dropped = 0;
	uint64_t dead_victim_dropped = 0;
	uint64_t protected_refused = 0;
	uint64_t blast_protected = 0;
	uint64_t projectiles_refused = 0;
	uint64_t budget_exhausted = 0;
	uint64_t kit_select = 0, kit_select_refused = 0, team_change_refused = 0;
	uint64_t loadout_select = 0, loadout_refused = 0, loadout_dropped = 0;
	uint64_t shot_events_dropped = 0, combat_events_clamped = 0, others_dropped = 0;
	uint64_t trace_dropped = 0;
	uint64_t near_misses = 0;
	uint32_t live_projectiles = 0;
	double tick_weapons_ms_max = 0;
};
static_assert(std::is_trivially_copyable_v<GunplayStats>);

class CombatEventSink {
public:
	virtual ~CombatEventSink() = default;
	virtual void hit(const net::HitEvent &p_event) = 0;
	virtual void death(const net::DeathEvent &p_event) = 0;
	virtual void detonation(const net::DetonationWire &p_event) = 0;

	virtual void revive(const net::ReviveEvent &p_event) { (void)p_event; }
};

class RespawnPolicy {
public:
	virtual ~RespawnPolicy() = default;
	virtual std::optional<uint32_t> respawn_tick(uint8_t p_slot, uint32_t p_death_tick) = 0;
};

struct GunplayLevel {
	std::vector<core::gameplay::WeaponDef> defs;
	std::shared_ptr<const sim::weapons::SurfaceMaterialTable> materials;
	core::gameplay::SoldierDef soldier;
	std::vector<core::gameplay::HitCapsule> capsules;
	core::gameplay::CapsulePoseTable capsule_table;
	bool capsule_standin = false;
	std::vector<std::string> notes;
	KitTable kits;
	LoadoutCatalog loadouts;
	core::gameplay::SpecializationTable specializations;
	std::vector<std::vector<sim::weapons::WeaponSimDef>> variants;
	size_t variant_resolves = 0;
	std::vector<sim::weapons::GadgetDef> gadgets;
	std::vector<sim::weapons::AmmoPickupDef> ammo_pickups;
	core::gameplay::WeaponSwitching switching;
	float sprint_recover_seconds = 0.12f;
	float max_health = 100.0f;
	core::audio::VoGlobalConstants vo;
	uint64_t level_hash = 0;
	double seconds_weapons = 0, seconds_kits = 0, seconds_capsules = 0;
};

uint64_t gunplay_level_hash(std::string_view p_level, std::string_view p_mode);

uint64_t derive_match_seed(uint64_t p_server_seed, uint64_t p_level_hash);

core::Result<std::shared_ptr<const GunplayLevel>> load_gunplay_level(std::shared_ptr<const core::Install> p_install, std::string_view p_level_id,
		std::string_view p_mode);

struct GunplayLoadOptions {
	bool tdm_kits = false;
	bool loadouts = false;
};
core::Result<std::shared_ptr<const GunplayLevel>> load_gunplay_level(std::shared_ptr<const core::Install> p_install, std::string_view p_level_id,
		std::string_view p_mode, const GunplayLoadOptions &p_options);

core::Result<core::gameplay::CapsulePoseTable> standin_capsule_table(const core::gameplay::SoldierDef &p_soldier,
		std::span<const core::gameplay::HitCapsule> p_capsules, const sim::weapons::SurfaceMaterialTable &p_materials);

core::Result<sim::weapons::Mechanics> load_mechanics_cfg(const std::string &p_path);

core::Result<std::shared_ptr<const sim::weapons::WeaponTable>> make_match_table(const GunplayLevel &p_level, const sim::weapons::Mechanics &p_mechanics,
		bool p_exact_aim, bool p_infinite_magazine);

uint64_t match_weapon_hash(const sim::weapons::WeaponTable &p_table, const core::gameplay::CapsulePoseTable &p_capsules);
uint8_t match_weapon_flags(bool p_exact_aim, bool p_infinite_magazine);

void set_hit_reaction(net::HitEvent &r_hit, const sim::weapons::DamageEvent &p_damage, const sim::Vec3 &p_direction,
		const GunplayLevel &p_level);

inline constexpr float kShotFrameMargin = 64.0f;
net::ShotQuantization shot_frame(const sim::StaticWorldShapes &p_world);

sim::Command clamp_command_pitch(const sim::Command &p_command, const core::gameplay::AimingPose &p_pose);

using LoadoutChoices = std::array<std::array<std::optional<LoadoutChoice>, kKitCount>, kKitTeams>;

class Gunplay {
public:
	static core::Result<std::unique_ptr<Gunplay>> create(const SharedLevel &p_level, const GunplayConfig &p_config);
	~Gunplay();
	Gunplay(const Gunplay &) = delete;
	Gunplay &operator=(const Gunplay &) = delete;

	void on_spawn(uint8_t p_slot, uint8_t p_kit, uint8_t p_team, uint32_t p_tick);
	bool select_loadout(uint8_t p_slot, uint8_t p_team, uint8_t p_kit, const LoadoutChoice &p_choice);
	void refuse_loadout();
	void forget_loadouts(uint8_t p_slot);
	const Loadout &loadout(uint8_t p_slot) const;
	LoadoutChoices loadout_choices(uint8_t p_slot) const;
	void step_soldier(uint8_t p_slot, const sim::Command &p_command, const sim::SoldierState &p_before, const sim::SoldierState &p_after);
	void hold_soldier(uint8_t p_slot, sim::Tick p_tick);
	void step_projectiles(uint32_t p_tick, std::span<const sim::SoldierState> p_states);
	void apply_rules(uint32_t p_tick, std::span<sim::SoldierState> p_states, CombatEventSink &r_sink);
	void add_damage(std::span<const sim::weapons::DamageEvent> p_events);
	void set_pack_vehicles(std::span<const sim::weapons::PackVehicle> p_vehicles);
	void set_vehicle_hits(std::span<const sim::weapons::ImpactEvent> p_impacts,
			std::span<const sim::weapons::DetonationEvent> p_detonations);
	void set_lock_candidates(std::span<const sim::weapons::LockCandidate> p_candidates);
	void set_seat_painters(std::span<const sim::weapons::PainterSource> p_seats);
	void set_seat_sweeps(std::span<const sim::weapons::SweepSource> p_seats);
	void set_vehicle_sweep_subjects(std::span<const sim::weapons::SweepSubject> p_vehicles);
	const sim::weapons::LaserPainters &painters() const;
	const sim::weapons::WeaponLockState &lock_state(uint8_t p_slot) const;
	void set_vehicle_targets(std::span<const sim::vehicles::VehicleTarget> p_targets);
	void take_damage_if(const std::function<bool(const sim::weapons::DamageEvent &)> &p_take,
			std::vector<sim::weapons::DamageEvent> &r_taken);
	const sim::weapons::ProjectileStepOutput &step_output() const;
	sim::Tick step_tick() const;
	const sim::weapons::SoldierWeaponsState &weapons(uint8_t p_slot) const;
	uint64_t weapon_hash() const;
	uint64_t match_seed() const;
	uint8_t weapon_flags() const;
	const GunplayStats &stats() const;

	const GunplayConfig &config() const;
	const GunplayLevel &level() const;
	const sim::weapons::WeaponTable &table() const;
	uint64_t kit_hash() const;
	LagHistory &history();
	const RewindProvider &rewind() const;

	void clear(uint8_t p_slot);
	void left(uint8_t p_slot);
	void clear_deployables();

	void set_world(const sim::CollisionWorld &p_world);
	void set_match_seed(uint64_t p_seed);
	void set_squads(const SquadTable *p_squads);
	core::gameplay::SpecializationEffects effects(uint8_t p_slot) const;
	uint32_t specialization_mask(uint8_t p_slot) const;
	uint32_t spawn_specializations(uint8_t p_slot) const;
	sim::Command clamp_pitch(uint8_t p_slot, const sim::Command &p_command, sim::Pose p_pose) const;
	const sim::weapons::SuppressionDef &suppression_def() const;
	sim::weapons::SuppressionState suppression(uint8_t p_slot) const;
	uint16_t suppression_counter(uint8_t p_slot, uint32_t p_tick) const;
	bool suppressed(uint8_t p_slot, uint32_t p_tick) const;
	float suppression_scale(uint8_t p_slot, uint32_t p_tick) const;
	float received_damage(uint8_t p_victim, const sim::weapons::DamageEvent &p_event) const;
	bool armed(uint8_t p_slot) const;
	std::span<const sim::weapons::Deployable> deployables() const;
	uint64_t deployables_revision() const;
	const GadgetStats &gadget_stats() const;
	std::vector<sim::weapons::SweepHit> take_sweep_hits();
	std::vector<LockWarned> take_lock_warnings();
	std::span<const sim::weapons::BlastReachEvent> tick_spot_reach() const;
	std::optional<sim::Vec3> squad_beacon(uint8_t p_slot, uint8_t p_team) const;
	uint8_t team(uint8_t p_slot) const;
	uint8_t kit(uint8_t p_slot) const;

	void note_command(uint8_t p_slot, const sim::Command &p_command, const AckState &p_ack);

	net::OtherSoldier other_record(uint8_t p_slot, const sim::SoldierState &p_state) const;

	void end_snapshot_interval();

	std::span<const sim::weapons::ShotEvent> interval_shots() const;

	net::TraceGunplayTick trace_tick(uint8_t p_slot, uint32_t p_tick, uint32_t &r_dropped) const;

	std::optional<net::TargetInfoRow> target_info(uint8_t p_slot, const sim::SoldierState &p_state) const;
	void count_kit_select(bool p_ok, bool p_team_refused);
	void count_others_dropped(size_t p_count);
	void count_shot_events_dropped(size_t p_count);
	void count_combat_clamped(size_t p_count);
	void count_trace_dropped(uint32_t p_count);

private:
	Gunplay();
	void suppress(uint32_t p_tick, std::span<const sim::SoldierState> p_states);
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

}
