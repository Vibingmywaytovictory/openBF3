#pragma once

#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <string>

namespace bf3::godot_side {

godot::Ref<godot::RDUniform> rd_uniform(godot::RenderingDevice::UniformType p_type, int32_t p_binding,
		const godot::RID &p_first, const godot::RID &p_second = godot::RID());

std::string rd_compute_pipeline(godot::RenderingDevice &r_rd, const std::string &p_code, const char *p_name,
		godot::RID &r_shader, godot::RID &r_pipeline);

}
