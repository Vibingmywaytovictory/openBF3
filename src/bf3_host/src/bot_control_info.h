#pragma once

#include "bf3/ai/knowledge/plug_ins.h"

#include <cstdint>

namespace bf3::host {

// STAND-IN: a bot's controller constants are BF2's neutral 1 and 0 and every camera direction is valid; the plan's
// look and aim entries read them, and no host part reads their inputs. Settle: BF3's seat and soldier controllers.
class BotControlInfo final : public ai::AiObjectControlInfo {
public:
	// WHY: a hull and a soldier differ only in the inputs they aim and look with, which are the same pair for both.
	BotControlInfo(uint64_t p_look_controls, ai::PlayerInputMap p_vertical, ai::PlayerInputMap p_horizontal) :
			look_controls_(p_look_controls), vertical_(p_vertical), horizontal_(p_horizontal) {}

	static constexpr uint64_t inputs(ai::PlayerInputMap p_a, ai::PlayerInputMap p_b) {
		return (uint64_t(1) << unsigned(p_a)) | (uint64_t(1) << unsigned(p_b));
	}

	core::Transform camera;

	uint64_t drive_controls() const override { return inputs(ai::PlayerInputMap::Yaw, ai::PlayerInputMap::Throttle); }
	ai::PlayerInputMap drive_throttle_control() const override { return ai::PlayerInputMap::Throttle; }
	ai::PlayerInputMap drive_turn_control() const override { return ai::PlayerInputMap::Yaw; }
	ai::PlayerInputMap drive_roll_control() const override { return ai::PlayerInputMap::Roll; }
	ai::PlayerInputMap drive_pitch_control() const override { return ai::PlayerInputMap::Pitch; }
	uint64_t aim_controls() const override { return look_controls_; }
	ai::PlayerInputMap aim_vertical_control() const override { return vertical_; }
	ai::PlayerInputMap aim_horizontal_control() const override { return horizontal_; }
	ai::PlayerInputMap aim_throttle_control() const override { return ai::PlayerInputMap::None; }
	ai::PlayerInputMap aim_roll_control() const override { return ai::PlayerInputMap::None; }
	uint64_t look_controls() const override { return look_controls_; }
	ai::PlayerInputMap look_vertical_control() const override { return vertical_; }
	ai::PlayerInputMap look_horizontal_control() const override { return horizontal_; }
	float throttle_sensitivity() const override { return 1.0f; }
	float pitch_sensitivity() const override { return 1.0f; }
	float roll_sensitivity() const override { return 1.0f; }
	float yaw_sensitivity() const override { return 1.0f; }
	float look_vertical_sensitivity() const override { return 1.0f; }
	float look_horizontal_sensitivity() const override { return 1.0f; }
	float proportional_constant() const override { return 1.0f; }
	float derivative_constant() const override { return 0.0f; }
	float angle_speed_constant() const override { return 1.0f; }
	float throttle_look_ahead() const override { return 0.0f; }
	float pitch_look_ahead() const override { return 0.0f; }
	float roll_look_ahead() const override { return 0.0f; }
	float yaw_look_ahead() const override { return 0.0f; }
	float look_vertical_look_ahead() const override { return 0.0f; }
	float look_horizontal_look_ahead() const override { return 0.0f; }
	float throttle_scale() const override { return 1.0f; }
	float pitch_scale() const override { return 1.0f; }
	float roll_scale() const override { return 1.0f; }
	float yaw_scale() const override { return 1.0f; }
	float look_vertical_scale() const override { return 1.0f; }
	float look_horizontal_scale() const override { return 1.0f; }
	float max_speed_bumpiness_fall_off() const override { return 0.0f; }
	float max_climb_angle() const override { return 0.0f; }
	float max_roll_angle() const override { return 0.0f; }
	float camera_relative_dof_rotation_offset() const override { return 0.0f; }
	const ai::Vec3 &camera_relative_min_rotation() const override { return zero_; }
	const ai::Vec3 &camera_relative_max_rotation() const override { return zero_; }
	ai::Vec3 camera_relative_rotation() const override { return {}; }
	const core::Transform &camera_transformation() const override { return camera; }
	core::Transform camera_base_transformation() const override { return camera; }
	bool validate_camera_direction(const ai::Vec3 &) const override { return true; }
	bool validate_camera_direction_yaw(const ai::Vec3 &) const override { return true; }
	bool validate_camera_direction_pitch(const ai::Vec3 &) const override { return true; }
	bool validate_camera_direction_by_pos(const ai::Vec3 &) const override { return true; }

private:
	uint64_t look_controls_;
	ai::PlayerInputMap vertical_;
	ai::PlayerInputMap horizontal_;
	ai::Vec3 zero_{};
};

}
