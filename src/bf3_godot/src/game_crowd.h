#pragma once

#include "game_frame.h"

#include "bf3/anim/crowd_eval.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/result.h"
#include "bf3/fx/triggers.h"
#include "bf3/render/crowd_weapons.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace godot {
class Node3D;
}

namespace bf3::godot_side {

class DynamicProbes;

struct GameCrowdStats {
	uint32_t lanes = 0;
	uint32_t soldiers = 0;
	uint32_t muzzles = 0;
	uint32_t unknown_weapons = 0;
	uint32_t weapon_instances = 0;
	uint32_t weapon_rebases = 0;
	uint32_t throwing = 0;
	uint32_t seated = 0;
	uint64_t frames = 0;
	uint64_t frozen_frames = 0;
	uint32_t catalog_added = 0;
	uint32_t catalog_failed = 0;
	uint32_t catalog_pending = 0;
	uint32_t ragdolls = 0;
	uint64_t ragdolls_started = 0;
	uint64_t ragdolls_frozen = 0;
	uint64_t ragdoll_failures = 0;
	float ragdoll_hips_height = -1.0f;
	float ragdoll_weight = 0.0f;
	uint64_t ragdoll_revives = 0;
	uint32_t lit_surfaces = 0;
	uint32_t light_pass_surfaces = 0;
	uint32_t object_probe_surfaces = 0;
};

struct GameCrowdCorpse {
	bool active = false;
	bool in_world = false;
	bool frozen = false;
	bool reviving = false;
	uint8_t clip = 0xFF;
	float age = -1.0f;
	float weight = 0.0f;
	float rise_age = -1.0f;
	float start_age = -1.0f;
	float start_speed = -1.0f;
	float start_weight = 0.0f;
	float frozen_age = -1.0f;
	float root_fraction = 1.0f;
	float root_offset = -1.0f;
	float hips_height = -1.0f;
	float hips_reach = -1.0f;
	std::string controller;
	float ragdoll_tick = -1.0f;
};

class Bf3GameCrowd {
public:
	Bf3GameCrowd();
	~Bf3GameCrowd();
	Bf3GameCrowd(const Bf3GameCrowd &) = delete;
	Bf3GameCrowd &operator=(const Bf3GameCrowd &) = delete;

	core::Status load(const GameLoadInputs &p_in);

	core::Status load_body(const core::InstallReader &p_reader, core::Cache *p_cache, const std::atomic<bool> *p_stop);
	bool loaded() const;

	void set_corpse_seconds(float p_seconds);
	void set_ragdoll_clock_lead(double p_seconds);
	bool build(godot::Node3D *p_parent, std::string *r_error);
	bool built() const;
	void set_probes(DynamicProbes *p_probes);
	void step(const GameFrame &p_frame);

	void enable_catalog(std::function<std::shared_ptr<core::Cache>()> p_cache);
	void want_weapon(uint8_t p_wire_team, uint16_t p_def);
	bool has_weapon_mesh(uint8_t p_wire_team, uint16_t p_def) const;
	void want_gear(uint8_t p_wire_team, const bf3::net::SoldierGear &p_gear);
	size_t gear_accessory_meshes(uint8_t p_wire_team, const bf3::net::SoldierGear &p_gear) const;
	size_t slot_accessory_meshes(uint8_t p_slot) const;

	std::span<const fx::MuzzleSample> muzzles() const;
	std::span<const uint8_t> foot_plants() const;
	GameCrowdStats stats() const;
	GameCrowdCorpse corpse_of(uint8_t p_slot) const;
	bool vault_of(uint8_t p_slot, uint8_t &r_kind, float &r_seconds) const;
	bool seated_hips_at(uint8_t p_slot, sim::Vec3 &r_hips) const;
	bool drawn_root(uint8_t p_slot, sim::Vec3 &r_root, bool &r_seated, bool &r_posed_seated) const;
	void shutdown();

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

}
