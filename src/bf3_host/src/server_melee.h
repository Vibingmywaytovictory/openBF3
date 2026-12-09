#pragma once

#include "bf3/host/lag_comp.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/soldier_motor.h"
#include "bf3/sim/soldier_state.h"
#include "bf3/sim/weapons/damage.h"
#include "bf3/sim/weapons/melee.h"
#include "bf3/sim/weapons/weapon_sim.h"

#include <cstdint>
#include <span>
#include <vector>

namespace bf3::host {

struct ServerMeleeStats {
	uint64_t takedowns = 0;
	uint64_t takedown_kills = 0;
	uint64_t takedown_aborts = 0;
	uint64_t slashes = 0;
	uint64_t slash_misses = 0;
};

struct ServerMeleeAction {
	uint32_t attacker = 0;
	uint32_t victim = 0;
	uint16_t def = sim::weapons::kNoWeapon;
	sim::weapons::MeleeAction action;
};

class ServerMelee {
public:
	explicit ServerMelee(const sim::weapons::MeleeParams &p_params) : params_(p_params) {}

	static bool handles(const sim::weapons::WeaponSimDef &p_def);
	void queue(const sim::weapons::ShotEvent &p_shot);

	void step(sim::Tick p_tick, std::span<const sim::SoldierState> p_states, std::span<const uint8_t> p_teams,
			const sim::MotorParams &p_motor, const sim::CollisionWorld &p_world,
			const sim::weapons::WeaponTable &p_table, std::vector<sim::weapons::DamageEvent> &r_damage,
			std::vector<sim::weapons::ShotEvent> &r_fire);

	void set_rewind(const RewindProvider *p_rewind) { rewind_ = p_rewind; }
	bool in_melee(uint32_t p_slot) const;
	std::span<const ServerMeleeAction> actions() const { return actions_; }
	const ServerMeleeStats &stats() const { return stats_; }

private:
	RewoundSoldier victim_view(
			const sim::weapons::ShotEvent &p_shot, uint32_t p_victim, const sim::SoldierState &p_present) const;
	bool start_takedown(const sim::weapons::ShotEvent &p_shot, std::span<const sim::SoldierState> p_states,
			std::span<const uint8_t> p_teams, const sim::MotorParams &p_motor, const sim::CollisionWorld &p_world,
			const sim::weapons::Mechanics &p_mechanics);

	sim::weapons::MeleeParams params_;
	const RewindProvider *rewind_ = nullptr;
	std::vector<sim::weapons::ShotEvent> queued_;
	std::vector<ServerMeleeAction> actions_;
	ServerMeleeStats stats_;
};

}
