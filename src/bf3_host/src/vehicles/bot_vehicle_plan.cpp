#include "bot_vehicle_plan.h"

#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"

#include <string>
#include <vector>

namespace bf3::host {

namespace {

class HullMobile final : public ai::AiObjectMobile {
public:
	sim::Vec3 velocity{};
	sim::Vec3 spin{};
	float top_speed = 0.0f;

	const ai::Vec3 &speed() const override { return velocity; }
	const ai::Vec3 &rotational_speed() const override { return spin; }
	int vehicle_number() const override { return 0; }
	float max_speed() const override { return top_speed; }
	float turn_radius() const override { return 0.0f; }
	float drag() const override { return 0.0f; }
	float cover_search_radius() const override { return 0.0f; }
	// INFERRED: a BF3 land hull turns on its own drive, as BF2's tanks and cars do. Settle: a BF3 hull that cannot.
	bool is_turnable() const override { return true; }
	float sound_sphere_radius() const override { return 0.0f; }
	float sound_sphere_radius_min() const override { return 0.0f; }
	float sound_sphere_radius_max() const override { return 0.0f; }
	float hearing_probability_max() const override { return 0.0f; }
	float hearing_probability_min() const override { return 0.0f; }
	float avoid_collision_look_ahead() const override { return 0.0f; }
	ai::AiObject *sector() const override { return nullptr; }
	int last_passed_portal() const override { return -1; }
	float sprint_stamina() const override { return 0.0f; }
};

class HullPhysical final : public ai::AiObjectPhysical {
public:
	float reach = 0.0f;
	float smallest = 0.0f;

	// STAND-IN: a hull plan reads its hull at full health, unarmoured and massless; the drive and turn entries read
	// only its radii. Settle: the hull's health and armour once a plan entry reads them.
	float health() const override { return 1.0f; }
	float max_health() const override { return 1.0f; }
	float mass() const override { return 0.0f; }
	float volume() const override { return 0.0f; }
	float armour(const ai::Vec3 &) const override { return 0.0f; }
	float best_armour() const override { return 0.0f; }
	float radius() const override { return reach; }
	ai::Vec3 sphere_local_offset() const override { return {}; }
	float smallest_radius() const override { return smallest; }
	void sub_spheres_2d(std::vector<ai::Vec2> &) const override {}
	int strength_type() const override { return 0; }
	bool is_touching_terrain(ai::Vec3 &) const override { return true; }
	bool is_in_air() const override { return false; }
	bool is_in_water() const override { return false; }
	int material() const override { return 0; }
	float man_down_time_left() const override { return 0.0f; }
	float max_man_down_time() const override { return 0.0f; }
	bool man_down() const override { return false; }
};

// INFERRED: a BF3 driver's steer and throttle stand for BF2's drive turn (PIYaw) and throttle (PIThrottle), the
// inputs CarControl's and TankControl's resets release. Settle: a BF2 vehicle template's drive control mapping.
// STAND-IN: the aim and look controls and the controller constants are BF2's neutral 1 and 0; no hull entry reads
// them. Settle: a BF3 seat's aim controller once a turret entry runs on a hull plan.
class HullControls final : public ai::AiObjectControlInfo {
public:
	core::Transform camera;

	uint64_t drive_controls() const override {
		return (uint64_t(1) << unsigned(ai::PlayerInputMap::Yaw)) |
				(uint64_t(1) << unsigned(ai::PlayerInputMap::Throttle));
	}
	ai::PlayerInputMap drive_throttle_control() const override { return ai::PlayerInputMap::Throttle; }
	ai::PlayerInputMap drive_turn_control() const override { return ai::PlayerInputMap::Yaw; }
	ai::PlayerInputMap drive_roll_control() const override { return ai::PlayerInputMap::Roll; }
	ai::PlayerInputMap drive_pitch_control() const override { return ai::PlayerInputMap::Pitch; }
	uint64_t aim_controls() const override { return 0; }
	ai::PlayerInputMap aim_vertical_control() const override { return ai::PlayerInputMap::MouseLookY; }
	ai::PlayerInputMap aim_horizontal_control() const override { return ai::PlayerInputMap::MouseLookX; }
	ai::PlayerInputMap aim_throttle_control() const override { return ai::PlayerInputMap::None; }
	ai::PlayerInputMap aim_roll_control() const override { return ai::PlayerInputMap::None; }
	uint64_t look_controls() const override { return 0; }
	ai::PlayerInputMap look_vertical_control() const override { return ai::PlayerInputMap::MouseLookY; }
	ai::PlayerInputMap look_horizontal_control() const override { return ai::PlayerInputMap::MouseLookX; }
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
	ai::Vec3 zero_{};
};

}

class HullObject final : public ai::AiObject {
public:
	HullMobile mobile_part;
	HullPhysical physical_part;
	HullControls controls_part;
	core::Transform transform;
	int team = 0;
	uint32_t handle = ai::kNoHandle;

	const std::string &name() const override { return name_; }
	const std::string &ai_name() const override { return name_; }
	const std::string &object_type_name() const override { return name_; }
	ai::AiObjectArmament *armament() const override { return nullptr; }
	ai::AiObjectCover *cover() const override { return nullptr; }
	ai::AiObjectMobile *mobile() const override { return const_cast<HullMobile *>(&mobile_part); }
	ai::AiObjectPhysical *physical() const override { return const_cast<HullPhysical *>(&physical_part); }
	ai::AiObjectUnit *unit() const override { return nullptr; }
	ai::AiObjectControlInfo *control_info() const override { return const_cast<HullControls *>(&controls_part); }
	uint32_t information(int) const override { return handle; }
	const ai::Vec3 &position() const override { return transform.trans; }
	const core::Transform &transformation() const override { return transform; }
	uint32_t object_id() const override { return 0; }
	ai::SoldierPose soldier_pose() const override { return ai::SoldierPose::NotAvailable; }
	int kit_type() const override { return 0; }
	bool is_primary() const override { return true; }
	ai::AiObject *primary_object() const override { return const_cast<HullObject *>(this); }
	ai::AiObject *secondary_object(int &r_iterator) const override {
		r_iterator = -1;
		return nullptr;
	}
	ai::AiObject *first_secondary_object(int &r_iterator) const override {
		r_iterator = -1;
		return nullptr;
	}
	int first_secondary_object_iterator() const override { return -1; }
	int side() const override { return team; }
	bool object_spawner_holding() const override { return false; }
	ai::AiObject *object_spawner() const override { return nullptr; }
	bool is_root_object() const override { return true; }
	int player_id() const override { return -1; }

private:
	std::string name_ = "hull";
};

VehiclePlanBot::VehiclePlanBot() :
		hull_(std::make_unique<HullObject>()), interpreter_(&ai::vehicle_interpreter(vehicle_)) {
	ai::KnowledgeContext context;
	context.information = &information_;
	context.timer = this;
	factory_ = std::make_unique<ai::InformationFactory>(context);
	equipment_ = factory_->request_information_real(ai::kNoHandle, hull_.get(), 0, 1.0f, tick_, 0);
	for (const ai::PlugInRequest p :
			{ ai::PlugInRequest::Mobile, ai::PlugInRequest::Physical, ai::PlugInRequest::ControlInfo }) {
		factory_->request_information_plug_in(equipment_, p, true);
	}
	hull_->handle = equipment_;
}

VehiclePlanBot::~VehiclePlanBot() = default;

// WHY: a positive steer turns the hull away from its right axis, so the plan reads -right as BF2's right axis, as
// BotDriver hands CarControl -right for its normal.
void VehiclePlanBot::place(ai::PlanVehicle p_vehicle, sim::Tick p_tick, const Hull &p_hull) {
	vehicle_ = p_vehicle;
	interpreter_ = &ai::vehicle_interpreter(p_vehicle);
	tick_ = p_tick;
	hull_->transform = p_hull.transform;
	hull_->transform.right = core::vec::scale(p_hull.transform.right, -1.0f);
	hull_->controls_part.camera = hull_->transform;
	hull_->mobile_part.velocity = p_hull.velocity;
	hull_->mobile_part.spin = p_hull.angular_velocity;
	hull_->mobile_part.top_speed = p_hull.max_speed;
	hull_->physical_part.reach = p_hull.radius;
	hull_->physical_part.smallest = p_hull.smallest_radius;
	hull_->team = p_hull.side;
}

bool VehiclePlanBot::run(ai::BAPStatement &r_statement, bool &r_ok, bool &r_finished) {
	return interpreter_->execute(r_statement, *this, r_ok, r_finished);
}

void VehiclePlanBot::drive(sim::Command &r_cmd) const {
	r_cmd.move_forward = sim::quantize_axis(input_.input(ai::PlayerInputMap::Throttle));
	r_cmd.move_right = sim::quantize_axis(input_.input(ai::PlayerInputMap::Yaw));
}

double VehiclePlanBot::game_time() const {
	return double(tick_) * sim::kTickSeconds;
}

int VehiclePlanBot::side() const {
	return hull_->team;
}

}
