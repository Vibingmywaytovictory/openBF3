#pragma once

#include "bf3/core/math.h"
#include "bf3/sim/vehicle_model.h"

namespace bf3::present {

core::Transform wheel_part_frame(const sim::VehicleWheelModel &p_wheel, float p_steer, float p_roll,
		float p_suspension_length, const core::Transform &p_rest);

}
