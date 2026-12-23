#pragma once

#include "bf3/audio/patch_instance.h"
#include "bf3/audio/vehicle_audio.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/vehicle_def.h"
#include "bf3/core/gameplay/vehicle_sound.h"
#include "bf3/core/result.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/presented_vehicle.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bf3::audio {

struct VehicleViewSounds {
	uint32_t camera = core::gameplay::kNoVehicleCamera;
	uint16_t alternate = kNoVehicleProgram;
	uint16_t normal = kNoVehicleProgram;
};

struct VehicleAudioAssets {
	std::vector<core::gameplay::VehicleSoundDef> defs;
	std::vector<std::shared_ptr<const core::audio::SoundProgram>> programs;
	std::vector<uint16_t> engine_program;
	std::vector<float> disabled_fraction;
	std::vector<std::vector<std::pair<int8_t, uint16_t>>> turret_programs;
	std::vector<uint16_t> bullet_impact_program;
	std::vector<std::vector<VehicleViewSounds>> view_sounds;
	// SOURCE: notes R22-SS-drivers2 Rule 4a and data (warning slots 0 Aim, 1 Missile, 2 Locking, 3 Locked, 4 LowHealth
	// from the five WarningSystemComponentData sound fields; LowHealth is null on all install components).
	std::vector<std::array<uint16_t, 5>> warning_programs;
};

core::Result<VehicleAudioAssets> load_vehicle_audio(
		const core::EbxResolver &p_db, const host::LevelVehicles &p_level, std::vector<std::string> &r_report);

// SOURCE: notes R5-VS1 Rule 4 (the GForce target is 1.0 while the chassis is nearly still).
// INFERRED: GForce also starts at 1.0 (R5-VS1 did not read the start value). Settle: a note on the start value.
inline constexpr float kVehicleRestGForce = 1.0f;

struct VehicleTurretMotion {
	uint32_t key = 0;
	sim::Tick tick = 0;
	float angle = 0.0f;
	float speed = 0.0f;
	float previous_rpm = 0.0f;
	float rpm = 0.0f;
	bool seen = false;
};

struct VehicleChassisMotion {
	uint32_t key = 0;
	sim::Tick tick = 0;
	core::Vec3 velocity{};
	float g_force = kVehicleRestGForce;
	bool seen = false;
};

struct VehicleSoundMemory {
	std::vector<VehicleTurretMotion> turrets;
	std::vector<VehicleChassisMotion> chassis;
};

float vehicle_g_force_step(float p_g_force, const core::Vec3 &p_previous_velocity, const core::Vec3 &p_velocity,
		const core::Vec3 &p_up, float p_dt);

struct VehicleWheelContact {
	float contact = 0.0f;
	float slip_ratio_sum = 0.0f;
	uint32_t off_ground = 0;
	uint32_t sliding = 0;
};

VehicleWheelContact vehicle_wheel_contact(const host::PresentedVehicle &p_v, size_t p_wheels);

float vehicle_slip_input(
		float p_slip_ratio_sum, uint32_t p_wheels_off_ground, uint32_t p_wheels_in_second_contact, float p_speed);

inline constexpr uint32_t kVehicleEngineSound = 0;

constexpr uint32_t vehicle_sound_key(uint16_t p_spawner, uint8_t p_generation, uint32_t p_sound) {
	return (uint32_t(p_spawner) << 16) | (uint32_t(p_generation) << 8) | (p_sound & 0xFFu);
}

struct VehicleListenerView {
	ListenerState listener;
	uint8_t own_slot = 0xFF;
	uint32_t own_camera = core::gameplay::kNoVehicleCamera;
};

void vehicle_sound_sources(std::span<const host::PresentedVehicle> p_vehicles, const host::LevelVehicles &p_level,
		const VehicleAudioAssets &p_assets, const VehicleListenerView &p_view, VehicleSoundMemory &r_memory,
		std::vector<VehicleSoundSource> &r_out);

bool own_view_first_person(std::span<const host::PresentedVehicle> p_vehicles, const host::LevelVehicles *p_level,
		uint8_t p_own_slot, uint32_t p_camera);

float own_camera_occlusion(std::span<const host::PresentedVehicle> p_vehicles, const host::LevelVehicles *p_level,
		uint8_t p_own_slot, uint32_t p_camera);
}
