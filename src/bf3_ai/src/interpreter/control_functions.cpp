// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ControlFunctions.cpp @c47317b
#include "bf3/ai/interpreter/control_functions.h"

#include <cmath>

namespace bf3::ai {

namespace {

float &axis_of(Vec2 &r_v, int p_axis) {
	return p_axis == 0 ? r_v.x : r_v.y;
}

float axis_of(const Vec2 &p_v, int p_axis) {
	return p_axis == 0 ? p_v.x : p_v.y;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ControlFunctions.cpp @c47317b (a NaN fails the <= 0 test and
// reads as 1; the clamp sends a NaN to -1).
float sign_of(float p_v) {
	if (p_v <= 0.0f) {
		return 0.0f <= p_v ? 0.0f : -1.0f;
	}
	return 1.0f;
}

float clamp_unit(float p_v) {
	if (!(-1.0f <= p_v)) {
		return -1.0f;
	}
	return 1.0f < p_v ? 1.0f : p_v;
}

bool box_axis_intersection(const Vec2 &p_a_min, const Vec2 &p_a_max, const Vec2 &p_b_min, const Vec2 &p_b_max,
		int p_axis, float &r_lo, float &r_hi, bool &r_spans, float &r_other) {
	const int o = 1 - p_axis;
	const float a_max = axis_of(p_a_max, p_axis);
	const float b_max = axis_of(p_b_max, p_axis);
	r_spans = false;
	r_other = 0.0f;
	if (b_max <= a_max) {
		const float a_min = axis_of(p_a_min, p_axis);
		if (a_max != b_max) {
			if (b_max < a_min) {
				return false;
			}
			if (a_min != b_max) {
				const float b_min = axis_of(p_b_min, p_axis);
				if (a_min < b_min) {
					r_spans = true;
					r_other = axis_of(p_a_max, o);
					if (axis_of(p_b_max, o) <= r_other) {
						r_other = axis_of(p_a_min, o);
					}
					r_lo = b_min;
					r_hi = b_max;
					return true;
				}
			}
			r_lo = a_min;
			r_hi = b_max;
			return true;
		}
		r_lo = axis_of(p_b_min, p_axis);
		if (r_lo <= a_min) {
			r_lo = a_min;
		}
		r_hi = b_max;
		return true;
	}
	const float b_min = axis_of(p_b_min, p_axis);
	if (!(b_min <= a_max)) {
		return false;
	}
	if (a_max != b_min) {
		const float a_min = axis_of(p_a_min, p_axis);
		if (!(a_min < b_min)) {
			r_spans = true;
			r_other = axis_of(p_b_max, o);
			if (axis_of(p_a_max, o) <= r_other) {
				r_other = axis_of(p_b_min, o);
			}
			r_lo = a_min;
			r_hi = a_max;
			return true;
		}
	}
	r_lo = b_min;
	r_hi = a_max;
	return true;
}

}

int get_intersection(
		const Vec2 &p_box_min, const Vec2 &p_box_max, const Vec2 &p_normal, const Vec2 &p_point, Vec2 &r_out) {
	const float px = p_point.x;
	const float py = p_point.y;
	const float x0 = p_box_min.x;
	const float x1 = p_box_max.x;
	const float y0 = p_box_min.y;
	const float y1 = p_box_max.y;
	if (px < x0 || x1 < px || py < y0 || y1 < py) {
		return 0;
	}
	const float dx = x1 - x0;
	const float dy = y1 - y0;
	if (dx == 0.0f || dy == 0.0f) {
		r_out = p_point;
		return 1;
	}
	const float ny = p_normal.y;
	const float nx = p_normal.x;
	const float mnx = -nx;
	const float c = -(ny * px + py * mnx);
	const float at0 = ny * x0 + mnx * y0 + c;
	const float at1 = ny * x1 + mnx * y1 + c;
	if (ny <= 0.0f) {
		if (ny < 0.0f) {
			const float t = -at0 / (dx * ny);
			if (0.0f <= t && t <= 1.0f) {
				r_out = { x0 + dx * t, y0 };
				return 1;
			}
		}
	} else {
		const float t = at1 / (dx * ny);
		if (0.0f <= t && t <= 1.0f) {
			r_out = { x1 - dx * t, y1 };
			return 1;
		}
	}
	if (0.0f <= nx) {
		if (nx <= 0.0f) {
			return 0;
		}
		const float t = at1 / (dy * mnx);
		if (t < 0.0f || 1.0f < t) {
			return 0;
		}
		r_out = { x1, y1 - t * dy };
	} else {
		const float t = -at0 / (dy * mnx);
		if (t < 0.0f || 1.0f < t) {
			return 0;
		}
		r_out = { x0, t * dy + y0 };
	}
	return 1;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ControlFunctions.cpp @c47317b (updateLinear's steps 0.02,
// 0.27, 0.55 and 1 at 1, 5, 10 and 40 percent of the target in units of the scale).
void update_linear(float p_target, float p_current, float p_previous, float &r_control, float p_gain,
		float p_look_ahead, float p_scale, float p_dt) {
	const float rate = (p_current - p_previous) / p_dt;
	float error = p_target - (p_look_ahead * rate + p_current);
	const float sign = sign_of(error);
	if (error < 0.0f) {
		error = -error;
	}
	const float relative = p_target != 0.0f ? error / std::fabs(p_target) : error;
	float step = 1.0f;
	if (0.0f < rate * sign) {
		if (relative < p_scale * 0.01f) {
			step = 0.02f;
		} else if (relative < p_scale * 0.05f) {
			step = 0.27f;
		} else {
			step = relative < p_scale * 0.1f ? 0.55f : 1.0f;
		}
	} else {
		if (relative < p_scale * 0.01f) {
			return;
		}
		if (relative < p_scale * 0.05f) {
			step = 0.02f;
		} else if (relative < p_scale * 0.1f) {
			step = 0.27f;
		} else {
			step = relative < p_scale * 0.4f ? 0.55f : 1.0f;
		}
	}
	r_control = clamp_unit(r_control - step * p_dt * sign * p_gain * error);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ControlFunctions.cpp @c47317b (updateAngle's thresholds 0.5,
// 1, 2 and 4 degrees times the scale and gains 0.01 to 1.5 times 180 / pi).
void update_angle(float p_angle, float p_angle_change, float &r_control, float p_gain, float p_look_ahead,
		float p_scale, float p_dt) {
	const float rate = p_angle_change / p_dt;
	float error = rate * p_look_ahead + p_angle;
	const float sign = sign_of(error);
	if (error < 0.0f) {
		error = -error;
	}
	float k = 0.0f;
	if (0.0f < rate * sign) {
		if (error < p_scale * 0.0174532924f) {
			k = 28.6478882f;
		} else {
			k = p_scale * 0.0349065848f <= error ? 85.9436646f : 57.2957764f;
		}
	} else {
		if (error < p_scale * 0.00872664619f) {
			return;
		}
		if (error < p_scale * 0.0174532924f) {
			k = 0.572957754f;
		} else if (error < p_scale * 0.0349065848f) {
			k = 11.4591551f;
		} else {
			k = p_scale * 0.0698131695f <= error ? 57.2957764f : 45.8366203f;
		}
	}
	r_control = clamp_unit(r_control - sign * p_gain * p_dt * error * k);
}

int get_line_intersections(const Vec2 &p_a, const Vec2 &p_b, const Vec2 &p_c, const Vec2 &p_d, Vec2 &r_out1,
		Vec2 &r_out2, bool &r_is_segment, int p_axis, int p_line_axis) {
	if (p_axis != p_line_axis) {
		const float fixed = axis_of(p_a, p_line_axis);
		if (fixed < axis_of(p_c, p_line_axis) || axis_of(p_d, p_line_axis) < fixed) {
			return 0;
		}
		const float v = axis_of(p_c, p_axis);
		if (v < axis_of(p_a, p_axis) || axis_of(p_b, p_axis) < v) {
			return 0;
		}
		axis_of(r_out1, p_axis) = v;
		axis_of(r_out1, p_line_axis) = axis_of(p_a, p_line_axis);
		r_is_segment = false;
		return 1;
	}
	const int o = (p_axis + 1) % 2;
	if (axis_of(p_d, o) != axis_of(p_c, o)) {
		return 0;
	}
	const float dv = axis_of(p_d, p_axis);
	if (dv <= axis_of(p_a, p_axis)) {
		return 0;
	}
	const float bv = axis_of(p_b, p_axis);
	if (bv < axis_of(p_c, p_axis)) {
		return 0;
	}
	r_out1 = axis_of(p_c, p_axis) <= axis_of(p_a, p_axis) ? p_a : p_c;
	r_out2 = dv <= bv ? p_d : p_b;
	r_is_segment = true;
	return 1;
}

int get_box_intersections(const Vec2 &p_a_min, const Vec2 &p_a_max, const Vec2 &p_b_min, const Vec2 &p_b_max,
		Vec2 &r_out_min, Vec2 &r_out_max) {
	float lo = 0.0f;
	float hi = 0.0f;
	float other = 0.0f;
	bool spans = false;
	if (!box_axis_intersection(p_a_min, p_a_max, p_b_min, p_b_max, 0, lo, hi, spans, other)) {
		return 0;
	}
	r_out_min.x = lo;
	r_out_max.x = hi;
	if (spans) {
		r_out_min.y = other;
		r_out_max.y = other;
		return 1;
	}
	if (!box_axis_intersection(p_a_min, p_a_max, p_b_min, p_b_max, 1, lo, hi, spans, other)) {
		return 0;
	}
	r_out_min.y = lo;
	r_out_max.y = hi;
	if (spans) {
		r_out_min.x = other;
		r_out_max.x = other;
	}
	return 1;
}

bool is_in_box(const Vec2 &p_point, const Vec2 &p_box_min, const Vec2 &p_box_max) {
	return p_box_min.x <= p_point.x && p_box_min.y <= p_point.y && p_point.x <= p_box_max.x && p_point.y <= p_box_max.y;
}

void update_angle_outer_limit(float p_angle, float p_angle_change, float &r_control, float p_gain, float p_look_ahead,
		float p_limit_degrees, float p_limit_value, float p_limit_range, float p_dt) {
	const float rate = p_angle_change / p_dt;
	const float error = rate * p_look_ahead + p_angle;
	const float sign = error <= 0.0f ? (error < 0.0f ? -1.0f : 0.0f) : 1.0f;
	const float ratio = error / (p_limit_degrees * 0.0174532924f);
	const float level =
			std::fabs(p_limit_value) / p_limit_range <= ratio ? ratio : std::fabs(p_limit_value) / p_limit_range;
	internal_angle(error, level, sign * p_gain * p_dt, rate, r_control);
}

void update_angle_acceleration_limit(float p_angle, float p_angle_change, float &r_control, float p_gain,
		float p_look_ahead, float p_limit_degrees, float p_max_rate, float p_dt) {
	const float rate = p_angle_change / p_dt;
	const float error = rate * p_look_ahead + p_angle;
	const float sign = error <= 0.0f ? (error < 0.0f ? -1.0f : 0.0f) : 1.0f;
	const float ratio = error / (p_limit_degrees * 0.0174532924f);
	const float level = std::fabs(rate) / p_max_rate <= ratio ? ratio : std::fabs(rate) / p_max_rate;
	internal_angle(error, level, sign * p_gain * p_dt, rate, r_control);
}

void internal_angle(float p_error, float p_level, float p_factor, float p_rate, float &r_control) {
	const float sign = sign_of(p_error);
	const float error = p_error < 0.0f ? -p_error : p_error;
	float k = 0.0f;
	if (0.0f < sign * p_rate) {
		k = p_level < 1.0f ? 28.6478882f : (p_level < 2.0f ? 57.2957764f : 85.9436646f);
	} else {
		if (p_level < 0.5f) {
			return;
		}
		if (p_level < 1.0f) {
			k = 0.572957754f;
		} else if (p_level < 2.0f) {
			k = 11.4591551f;
		} else {
			k = p_level < 4.0f ? 45.8366203f : 57.2957764f;
		}
	}
	r_control = clamp_unit(r_control - p_factor * error * k);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ControlFunctions.cpp @c47317b (the response gain low-passed
// 0.8 / 0.2, taken only below twice the estimate or while it is near zero).
void regulator(float p_target, float p_current, float &r_previous_value, float &r_previous_rate,
		float &r_control_change, float &r_gain, float p_strength, float &r_control, float p_dt) {
	const float rate = (r_previous_value - p_current) / p_dt;
	float g = r_gain;
	if (r_control_change != 0.0f) {
		const float measured = ((rate - r_previous_rate) / p_dt) / r_control_change;
		if (std::fabs(measured) < std::fabs(g) + std::fabs(g) || g < 1e-06f) {
			g = g * 0.8f + measured * 0.2f;
			r_gain = g;
		}
	}
	const float diff = p_target - p_current;
	const float sign = sign_of(diff);
	const float time = rate / std::fabs(g);
	const float travel = -sign * g * time * time + rate * time;
	const float remaining = p_target - (p_current + travel);
	if (remaining != 0.0f) {
		float next = 0.0f;
		if (sign != sign_of(remaining)) {
			r_control_change = p_strength * sign + r_control;
			next = -sign * p_strength;
		} else {
			if (std::fabs(travel) * 10.0f <= std::fabs(diff)) {
				r_control_change = r_control - sign * p_strength;
				r_control = sign * p_strength;
				r_previous_value = p_current;
				r_previous_rate = rate;
				return;
			}
			next = (((rate * time + std::fabs(diff)) * -2.0f) / (time * time)) * p_strength * sign;
			r_control_change = r_control - next;
		}
		r_control = next;
	}
	r_previous_value = p_current;
	r_previous_rate = rate;
}

// WHY: BF2 retired changeReg; it clamps the value and reports an error, which openBF3 has no use for.
void change_reg(float p_value, float &r_control) {
	r_control = clamp_unit(p_value);
}

void simple_reg(float p_target, float p_current, float &r_control) {
	const float diff = p_target - p_current;
	r_control = -1.0f > diff ? -1.0f : (diff > 1.0f ? 1.0f : diff);
}

float signed_angle_xz(const Vec3 &p_from, const Vec3 &p_to) {
	return std::atan2(p_from.z * p_to.x - p_from.x * p_to.z, p_from.x * p_to.x + p_from.z * p_to.z);
}

float signed_angle_yz(const Vec3 &p_from, const Vec3 &p_to) {
	return std::atan2(p_from.z * p_to.y - p_from.y * p_to.z, p_from.y * p_to.y + p_from.z * p_to.z);
}

}
