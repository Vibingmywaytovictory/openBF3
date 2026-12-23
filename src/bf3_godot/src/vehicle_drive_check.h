#pragma once

#include <godot_cpp/variant/transform3d.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace godot {
class Camera3D;
}

namespace bf3::host {
struct PresentationFrame;
}

namespace bf3::godot_side {

class Bf3LevelSession;
class Bf3NativeHud;
class Bf3Viewmodel;
class InputMapper;
class EorFlash;
class GameVehicles;
class UiScreenRecords;
struct CommoStats;

struct VehicleWeaponSounds {
	uint64_t shots = 0;
	uint64_t instances = 0;
	uint64_t fires = 0;
	uint64_t shot_fired = 0;
};

struct VehicleDriveInputs {
	bool alive = false;
	bool spawn_screen = false;
	uint8_t own_slot = 0xFF;
	const GameVehicles *vehicles = nullptr;
	const Bf3Viewmodel *own_vm = nullptr;
	Bf3NativeHud *hud = nullptr;
	const godot::Camera3D *camera = nullptr;
	uint32_t camera_counter = 0;
	uint64_t own_shots = 0;
	bool audio = false;
	VehicleWeaponSounds weapon_sounds;
	const EorFlash *flash = nullptr;
	float vehicle_black = 0.0f;
	std::function<void()> deploy;
	std::function<bool(const std::string &)> shot;
	const UiScreenRecords *screens = nullptr;
	const CommoStats *commo = nullptr;
};

class VehicleDriveRun {
public:
	VehicleDriveRun(std::string p_shots, bool p_zoom, bool p_ifv, bool p_boost = false, std::string p_jeep = {},
			bool p_commander = false) :
			shots_(std::move(p_shots)), zoom_(p_zoom), ifv_(p_ifv), boost_(p_boost), jeep_(std::move(p_jeep)),
			commander_(p_commander) {}
	bool step(Bf3LevelSession &r_session, const VehicleDriveInputs &p_in, double p_delta);
	int exit_code() const { return failures_ == 0 && rows_ > 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t {
		WaitScreen,
		Deploying,
		ArmFire,
		ArmSettle,
		Parked,
		ParkedLook,
		Pick,
		Walk,
		Enter,
		Settle,
		Drive,
		ThirdPerson,
		Stop,
		Seat,
		Exit,
		ExitFire,
		ExitFired,
		ExitSwitch,
		TankPick,
		TankWalk,
		TankEnter,
		Zoom,
		Unzoom,
		TankDrive,
		TankTurn,
		TurretTurn,
		TankChase,
		GunPick,
		GunWalk,
		GunEnter,
		GunBoost,
		GunFire,
		GunFired,
		GunSeat,
		CommanderView,
		CommanderSeat,
		CommanderTurn,
		Done
	};

	void row(const std::string &p_name, bool p_pass, const std::string &p_detail);
	void enter(Phase p_phase);
	bool fail(const std::string &p_name, const std::string &p_detail);
	const char *jeep() const;
	void shoot(const VehicleDriveInputs &p_in, const char *p_name);
	void hud_row(const VehicleDriveInputs &p_in, uint8_t p_seat);
	std::optional<std::string> enter_prompt(const VehicleDriveInputs &p_in) const;
	void vehicle_screen_row(const VehicleDriveInputs &p_in, const std::string &p_name, std::string_view p_expected);
	void sample_seat_weapon(const VehicleDriveInputs &p_in, const bf3::host::PresentationFrame &p_frame);
	void seat_weapon_row(const std::string &p_name, float p_heat_per_bullet, bool p_one_per_reload, bool p_magazine);
	void turret_rows(Bf3LevelSession &r_session, const VehicleDriveInputs &p_in);
	void track_fade(const VehicleDriveInputs &p_in);
	bool after_exit(InputMapper &r_mapper, const VehicleDriveInputs &p_in);
	bool guns(Bf3LevelSession &r_session, const VehicleDriveInputs &p_in);
	bool commander(Bf3LevelSession &r_session, const VehicleDriveInputs &p_in);
	std::vector<bool> citv_parts_shown(const VehicleDriveInputs &p_in) const;
	void hold_boost(InputMapper &r_mapper, bool p_held);
	void sample_boost(const bf3::host::PresentationFrame &p_frame);
	void boost_row(
			const VehicleDriveInputs &p_in, const bf3::host::PresentationFrame &p_frame, const std::string &p_name);

	std::string shots_;
	bool zoom_ = false;
	bool ifv_ = false;
	bool boost_ = false;
	std::string jeep_;
	bool commander_ = false;
	uint32_t camera_presses_ = 0;
	float citv_yaw_ = 0.0f;
	uint8_t citv_turret_ = 0;
	uint32_t boost_frames_ = 0;
	uint32_t boost_seen_ = 0;
	uint8_t gun_seat_ = 0;
	uint64_t gun_before_ = 0;
	VehicleWeaponSounds sounds_before_;
	uint32_t seat_weapon_frames_ = 0;
	float seat_weapon_heat_peak_ = 0.0f;
	bool seat_weapon_reloaded_ = false;
	int32_t seat_weapon_ammo_min_ = 0;
	int32_t seat_weapon_ammo_max_ = 0;
	float wire_heat_peak_ = 0.0f;
	int32_t wire_ammo_min_ = 0;
	float regular_fov_ = 0.0f;
	float turn_ = 0.0f;
	float shown_black_ = 0.0f;
	uint32_t fade_frames_ = 0;
	uint32_t fade_misses_ = 0;
	Phase phase_ = Phase::WaitScreen;
	double t_ = 0.0;
	double next_press_ = 0.0;
	double prompt_since_ = -1.0;
	uint16_t spawner_ = 0xFFFF;
	uint32_t request_id_ = 0;
	float start_x_ = 0, start_z_ = 0, heading_x_ = 0, heading_z_ = 0;
	float first_wheel_angle_ = 0;
	float start_heading_ = 0;
	godot::Transform3D last_wheel_;
	uint32_t wheel_frames_ = 0;
	uint32_t wheel_turns_ = 0;
	uint32_t wheel_roll_frames_ = 0;
	uint32_t wheel_rolls_back_ = 0;
	int32_t spawn_mode_ = -1;
	int32_t spawn_magazine_ = 0;
	int32_t armed_magazine_ = 0;
	int32_t exit_magazine_ = 0;
	uint64_t exit_shots_ = 0;
	uint64_t armed_shots_ = 0;
	std::vector<uint8_t> visits_;
	size_t visit_ = 0;
	double held_for_ = 0.0;
	double last_t_ = 0.0;
	uint64_t own_shots_ = 0;
	const bf3::host::PresentationFrame *frame_ = nullptr;
	uint32_t rows_ = 0;
	uint32_t failures_ = 0;
};

}
