#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/logic_types.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::gameplay {

namespace vehicle_sound_port {
inline constexpr int32_t kStart = logic_port_id("Start");
inline constexpr int32_t kStop = logic_port_id("Stop");
inline constexpr int32_t kThrottle = logic_port_id("Throttle");
inline constexpr int32_t kRpm = logic_port_id("RPM");
inline constexpr int32_t kGear = logic_port_id("Gear");
inline constexpr int32_t kLoad = logic_port_id("Load");
inline constexpr int32_t kVelocity = logic_port_id("Velocity");
inline constexpr int32_t kAngularVelocity = logic_port_id("AngularVelocity");
inline constexpr int32_t kRelativeVelocity = logic_port_id("RelativeVelocity");
inline constexpr int32_t kSlip = logic_port_id("Slip");
inline constexpr int32_t kTilt = logic_port_id("Tilt");
inline constexpr int32_t kContact = logic_port_id("Contact");
inline constexpr int32_t kBoost = logic_port_id("Boost");
inline constexpr int32_t kSpringCompression = logic_port_id("SpringCompression");
inline constexpr int32_t kInteriorCam = logic_port_id("InteriorCam");
inline constexpr int32_t kLocalPlayerInVehicle = logic_port_id("LocalPlayerInVehicle");
inline constexpr int32_t kHealth = logic_port_id("Health");
inline constexpr int32_t kDisabledDamageThreshold = logic_port_id("DisabledDamageThreshold");
inline constexpr int32_t kInDriverPos = logic_port_id("InDriverPos");
inline constexpr int32_t kRoll = logic_port_id("Roll");
inline constexpr int32_t kGForce = logic_port_id("GForce");
}

inline constexpr int32_t kUseFirstPersonSoundsField = logic_port_id("UseFirstPersonSounds");
// SOURCE: notes R5-UI1 A1 (0xfff52c2c, the camera component's ACTIVE output; its name is unknown).
inline constexpr int32_t kCameraViewActiveField = int32_t(4294257708u);

struct VehicleEngineSound {
	std::string patch;
	std::string surface_patch;
	Transform transform;
	bool first_person_sounds = false;
	std::vector<uint32_t> first_person_cameras;
};

struct VehicleTurretSound {
	std::string patch;
	Vec3 position{};
	int8_t turret = -1;
	float start_rpm = 0;
	float stop_rpm = 0;
};

struct VehicleSoundField {
	std::string field;
	std::string patch;
	uint32_t component = 0;
};

struct VehicleSoundDef {
	std::string blueprint;
	std::vector<VehicleEngineSound> engines;
	std::vector<VehicleTurretSound> turrets;
	std::string bullet_impact;
	std::vector<VehicleSoundField> others;
	// SOURCE: notes R22-SS-drivers2 Rule 4a (the warning sounds spawn at the WarningSystemComponentData's transform,
	// whose PlayerType selects lock-event players as Rule 4c).
	bool warning_present = false;
	Transform warning_transform{};
	int32_t warning_player_type = -1;
};

class UnlockGrants;

Result<VehicleSoundDef> read_vehicle_sounds(const EbxResolver &p_db, std::string_view p_blueprint,
		WorkBudget *p_budget = nullptr, const UnlockGrants *p_unlocks = nullptr);
}
