#include "bf3/present/vehicle_wheels.h"

#include "turn_about.h"

namespace bf3::present {

namespace vec = core::vec;

core::Transform wheel_part_frame(const sim::VehicleWheelModel &p_wheel, float p_steer, float p_roll,
		float p_suspension_length, const core::Transform &p_rest) {
	const core::Vec3 centre = vec::sub(p_wheel.attachment, core::Vec3{ 0.0f, p_suspension_length, 0.0f });
	// WHY: the sim's wheel angle grows as the wheel rolls towards the body's +Z (spin x radius is the contact's forward
	// speed in the slip ratio), so the roll turns +Y towards +Z: about +X.
	core::Transform out = turn_about({ 0.0f, 1.0f, 0.0f }, {}, p_steer)
								  .then_inner(turn_about({ 1.0f, 0.0f, 0.0f }, {}, p_roll))
								  .then_inner(p_rest);
	out.trans = vec::add(p_rest.trans, vec::sub(centre, p_wheel.data_centre));
	return out;
}

}
