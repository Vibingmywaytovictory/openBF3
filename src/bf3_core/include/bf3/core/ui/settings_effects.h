#pragma once

#include "bf3/core/audio/sound_program.h"
#include "bf3/core/ui/key_bindings.h"
#include "bf3/core/ui/settings_store.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::ui {

struct ActionConcept {
	std::string_view action;
	std::string_view map;
	std::string_view concept_id;
	bool negative = false;
};

// INFERRED: the InputConcept behind each action, paired by name; bf3_gadget and bf3_use as ConceptSwitchToStaticGadget
// and ConceptChangeVehicle are picked. Settle: footage of the retail keys for the gadget and vehicle entry.
inline constexpr ActionConcept kActionConcepts[] = {
	{ "bf3_forward", "infantry", "ConceptMoveFB", false },
	{ "bf3_back", "infantry", "ConceptMoveFB", true },
	{ "bf3_left", "infantry", "ConceptMoveLR", true },
	{ "bf3_right", "infantry", "ConceptMoveLR", false },
	{ "bf3_sprint", "infantry", "ConceptSprint", false },
	{ "bf3_breath", "infantry", "ConceptBreathControl", false },
	{ "bf3_jump", "infantry", "ConceptJump", false },
	{ "bf3_crouch", "infantry", "ConceptCrouch", false },
	{ "bf3_crouch_hold", "infantry", "ConceptCrouchOnHold", false },
	{ "bf3_prone", "infantry", "ConceptProne", false },
	{ "bf3_fire", "infantry", "ConceptFire", false },
	{ "bf3_ads", "infantry", "ConceptZoom", false },
	{ "bf3_reload", "infantry", "ConceptReload", false },
	{ "bf3_primary", "infantry", "ConceptSelectInventoryItem1", false },
	{ "bf3_sidearm", "infantry", "ConceptSelectInventoryItem2", false },
	{ "bf3_gadget", "infantry", "ConceptSwitchToStaticGadget", false },
	{ "bf3_grenade", "infantry", "ConceptThrowGrenade", false },
	{ "bf3_knife", "infantry", "ConceptMeleeAttack", false },
	{ "bf3_fire_mode", "infantry", "ConceptCycleFireMode", false },
	{ "bf3_weapon_light", "infantry", "ConceptToggleWeaponLight", false },
	{ "bf3_scoreboard", "default", "ConceptScoreboard", false },
	{ "bf3_use", "infantry", "ConceptChangeVehicle", false },
	{ "bf3_vehicle_exit", "vehicle", "ConceptChangeVehicle", false },
	{ "bf3_seat_1", "vehicle", "ConceptSelectPosition1", false },
	{ "bf3_seat_2", "vehicle", "ConceptSelectPosition2", false },
	{ "bf3_seat_3", "vehicle", "ConceptSelectPosition3", false },
	{ "bf3_seat_4", "vehicle", "ConceptSelectPosition4", false },
	{ "bf3_seat_5", "vehicle", "ConceptSelectPosition5", false },
	{ "bf3_seat_6", "vehicle", "ConceptSelectPosition6", false },
	{ "bf3_vehicle_camera", "vehicle", "ConceptToggleCamera", false },
	{ "bf3_vehicle_throttle", "vehicle", "ConceptMoveFB", false },
	{ "bf3_vehicle_brake", "vehicle", "ConceptBrake", false },
	{ "bf3_vehicle_steer_left", "vehicle", "ConceptYaw", true },
	{ "bf3_vehicle_steer_right", "vehicle", "ConceptYaw", false },
	{ "bf3_vehicle_countermeasure", "vehicle", "ConceptFireCountermeasure", false },
	{ "bf3_vehicle_sprint", "vehicle", "ConceptSprint", false },
	{ "bf3_vehicle_crawl", "vehicle", "ConceptCrawl", false },
	{ "bf3_vehicle_switch_primary", "vehicle", "ConceptSwitchInventoryItem", false },
};

const ActionConcept *action_concept(std::string_view p_action);
std::vector<std::string> action_inputs(const KeyBindingTable &p_table, const ActionConcept &p_action);

inline constexpr std::string_view kVolumeOption = "Volume";
inline constexpr std::string_view kMusicVolumeOption = "MusicVolume";
inline constexpr std::string_view kDialogueVolumeOption = "DialogueVolume";
inline constexpr std::string_view kSoundSystemOption = "YourSoundSystem";
inline constexpr std::string_view kStereoModeOption = "StereoMode";
inline constexpr std::string_view kMouseSensitivityOption = "MouseSensitivity";
inline constexpr std::string_view kFlipLookOption = "Scheme0FlipY";
inline constexpr std::string_view kHoldToZoomOption = "HoldButtonToZoom";
inline constexpr std::string_view kHoldForBreathOption = "HoldForBreathControl";
inline constexpr std::string_view kFullscreenOption = "FullscreenEnabled";
inline constexpr std::string_view kMonitorOption = "FullscreenScreen";
inline constexpr std::string_view kVSyncOption = "VSync";
inline constexpr std::string_view kFieldOfViewOption = "FieldOfView";
inline constexpr std::string_view kShadowQualityOption = "ShadowQuality";
inline constexpr std::string_view kSafeAreaWidthOption = "ScreenSafeAreaWidth";
inline constexpr std::string_view kSafeAreaHeightOption = "ScreenSafeAreaHeight";

inline constexpr size_t kMasterBusCount = size_t(audio::MasterBus::Unknown);

struct VideoEffects {
	bool fullscreen = false;
	uint32_t monitor = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	bool vsync = false;
	bool operator==(const VideoEffects &) const = default;
};

struct SettingsEffects {
	std::array<float, kMasterBusCount> bus_gains{};
	uint32_t sound_system = 0;
	uint32_t stereo_mode = 0;
	float look_scale = 1.0f;
	float hip_fov_deg = 70.0f;
	uint8_t shadow_quality = 0;
	double safe_width = 0.95;
	double safe_height = 0.95;
	bool invert_look = false;
	bool hold_to_zoom = true;
	bool hold_for_breath = true;
	VideoEffects video;
};

SettingsEffects settings_effects(const SettingsStore &p_store);

// STAND-IN: look radians per mouse count at MouseSensitivity 0.5; the install holds no counts-to-angle factor.
// Settle: retail footage of a measured mouse sweep.
inline constexpr float kBaseLookRadiansPerCount = 0.0022f;

struct LookMultipliers {
	float zoom = 1.0f;
	float pose = 1.0f;
	float sprint = 1.0f;
};

float look_radians_per_count(float p_look_scale, const LookMultipliers &p_look);
}
