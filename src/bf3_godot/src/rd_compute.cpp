#include "rd_compute.h"

#include "godot_util.h"

#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>

namespace bf3::godot_side {

using namespace godot;

Ref<RDUniform> rd_uniform(
		RenderingDevice::UniformType p_type, int32_t p_binding, const RID &p_first, const RID &p_second) {
	Ref<RDUniform> u;
	u.instantiate();
	u->set_uniform_type(p_type);
	u->set_binding(p_binding);
	u->add_id(p_first);
	if (p_second.is_valid()) {
		u->add_id(p_second);
	}
	return u;
}

std::string rd_compute_pipeline(
		RenderingDevice &r_rd, const std::string &p_code, const char *p_name, RID &r_shader, RID &r_pipeline) {
	Ref<RDShaderSource> source;
	source.instantiate();
	source->set_language(RenderingDevice::SHADER_LANGUAGE_GLSL);
	source->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE, to_godot(p_code));
	const Ref<RDShaderSPIRV> spirv = r_rd.shader_compile_spirv_from_source(source);
	if (spirv.is_null()) {
		return std::string(p_name) + ": no SPIR-V";
	}
	const String compile_error = spirv->get_stage_compile_error(RenderingDevice::SHADER_STAGE_COMPUTE);
	if (!compile_error.is_empty()) {
		return std::string(p_name) + ": " + to_std(compile_error);
	}
	r_shader = r_rd.shader_create_from_spirv(spirv, to_godot(p_name));
	if (!r_shader.is_valid()) {
		return std::string(p_name) + ": shader_create_from_spirv failed";
	}
	r_pipeline = r_rd.compute_pipeline_create(r_shader);
	return r_pipeline.is_valid() ? std::string() : std::string(p_name) + ": compute_pipeline_create failed";
}

}
