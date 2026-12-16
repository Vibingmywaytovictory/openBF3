#include "bf3/render/screen_effect.h"

#include "bf3/core/res/dx_texture.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/core/util/text.h"
#include "bf3/render/dxbc.h"
#include "bf3/render/shader_translate.h"
#include "bf3/render/viewmodel_set.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>

namespace bf3::render {

using bf3::core::to_lower_ascii;

namespace {

std::string float_text(float p_v) {
	if (p_v == 0.0f) {
		return "0.0";
	}
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%.9g", double(p_v));
	std::string out(buf);
	if (out.find('.') == std::string::npos && out.find('e') == std::string::npos && out.find('E') == std::string::npos) {
		out += ".0";
	}
	return out;
}

// WHY: Godot shader uniforms cannot be arrays in the simple form used here, so cbN[i] becomes cbN_i.
std::string flatten_cb(const std::string &p_code) {
	std::string out;
	size_t i = 0;
	while (i < p_code.size()) {
		if (p_code[i] == 'c' && i + 4 < p_code.size() && p_code[i + 1] == 'b' && std::isdigit(uint8_t(p_code[i + 2]))) {
			size_t at = i + 2;
			while (at < p_code.size() && std::isdigit(uint8_t(p_code[at]))) {
				++at;
			}
			if (at < p_code.size() && p_code[at] == '[') {
				++at;
				size_t end = at;
				while (end < p_code.size() && std::isdigit(uint8_t(p_code[end]))) {
					++end;
				}
				if (end < p_code.size() && p_code[end] == ']' && end > at) {
					out += p_code.substr(i, at - 1 - i) + "_" + p_code.substr(at, end - at);
					i = end + 1;
					continue;
				}
			}
		}
		out += p_code[i];
		++i;
	}
	return out;
}

struct VertexStage {
	const dxbc::Program &program;
	std::map<uint32_t, uint32_t> cb_regs;
	uint32_t max_output = 0;
	std::string lines;

	std::string cb_name(uint32_t p_slot, uint32_t p_reg) {
		const auto found = cb_regs.find(p_slot);
		if (found == cb_regs.end() || found->second <= p_reg) {
			cb_regs[p_slot] = p_reg + 1;
		}
		return "cb" + std::to_string(p_slot) + "_" + std::to_string(p_reg);
	}

	std::string glsl(const dxbc::Operand &p_op, uint8_t p_comp, std::string *r_error) {
		const uint8_t lane = p_op.components == 1 ? 0 : p_op.lane(p_comp);
		std::string base;
		switch (dxbc::OperandType(p_op.type)) {
		case dxbc::OperandType::Temp:
			base = "r" + std::to_string(p_op.index[0]) + "." + "xyzw"[lane];
			break;
		case dxbc::OperandType::Input:
			base = "vin" + std::to_string(p_op.index[0]) + "." + "xyzw"[lane];
			break;
		case dxbc::OperandType::Output:
			base = "o" + std::to_string(p_op.index[0]) + "." + "xyzw"[lane];
			break;
		case dxbc::OperandType::ConstantBuffer:
			base = cb_name(p_op.index[0], p_op.index[1]) + "." + "xyzw"[lane];
			break;
		case dxbc::OperandType::Immediate32: {
			const uint32_t bits = p_op.components == 1 ? p_op.imm[0] : p_op.imm[lane];
			base = float_text(std::bit_cast<float>(bits));
			break;
		}
		default:
			*r_error = "screen effect vertex operand type " + std::to_string(p_op.type);
			return {};
		}
		if (p_op.absolute) {
			base = "abs(" + base + ")";
		}
		if (p_op.negate) {
			base = "(-" + base + ")";
		}
		return base;
	}

	bool run(std::string *r_error) {
		for (const dxbc::Instruction &ins : program.code) {
			if (ins.is(dxbc::Op::Nop) || ins.is(dxbc::Op::Ret)) {
				continue;
			}
			const bool mov = ins.is(dxbc::Op::Mov), add = ins.is(dxbc::Op::Add), div = ins.is(dxbc::Op::Div),
					   mul = ins.is(dxbc::Op::Mul), mad = ins.is(dxbc::Op::Mad), mx = ins.is(dxbc::Op::Max),
					   mn = ins.is(dxbc::Op::Min);
			if (!mov && !add && !div && !mul && !mad && !mx && !mn) {
				*r_error = "screen effect vertex program: unsupported " + dxbc::format_instruction(ins);
				return false;
			}
			if (ins.operands.empty()) {
				*r_error = "screen effect vertex program: empty instruction";
				return false;
			}
			const dxbc::Operand &dst = ins.operands[0];
			if (!dst.is(dxbc::OperandType::Temp) && !dst.is(dxbc::OperandType::Output)) {
				*r_error = "screen effect vertex program: writes " + dxbc::format_instruction(ins);
				return false;
			}
			const bool output = dst.is(dxbc::OperandType::Output);
			if (output) {
				max_output = std::max(max_output, dst.index[0] + 1);
			}
			const std::string target = output ? "o" + std::to_string(dst.index[0]) : "r" + std::to_string(dst.index[0]);
			for (uint8_t c = 0; c < 4; ++c) {
				if (((dst.write_mask() >> c) & 1u) == 0) {
					continue;
				}
				auto src = [&](size_t p_at) { return glsl(ins.operands[p_at], c, r_error); };
				std::string value;
				if (mov) {
					value = src(1);
				} else if (add) {
					value = "(" + src(1) + ") + (" + src(2) + ")";
				} else if (div) {
					value = "(" + src(1) + ") / (" + src(2) + ")";
				} else if (mul) {
					value = "(" + src(1) + ") * (" + src(2) + ")";
				} else if (mad) {
					value = "(" + src(1) + ") * (" + src(2) + ") + (" + src(3) + ")";
				} else {
					value = std::string(mx ? "max" : "min") + "((" + src(1) + "), (" + src(2) + "))";
				}
				if (!r_error->empty()) {
					return false;
				}
				lines += "\t" + target + "." + "xyzw"[c] + " = " + value + ";\n";
			}
		}
		return true;
	}
};

ScreenEffectExternal external_kind(std::string_view p_name) {
	const std::string lower = to_lower_ascii(p_name);
	if (lower == "viewdirection") {
		return ScreenEffectExternal::ViewDirection;
	}
	if (lower == "visibility") {
		return ScreenEffectExternal::Visibility;
	}
	if (lower == "screeneffectparams" || lower == "params") {
		return ScreenEffectExternal::Params;
	}
	if (lower == "effectpos") {
		return ScreenEffectExternal::EffectPos;
	}
	return ScreenEffectExternal::Zero;
}

}

core::Result<ScreenEffectProgram> plan_screen_effect(
		const core::LevelMount &p_mount, const ShaderLookup &p_shaders, std::string_view p_shader) {
	const std::string name = to_lower_ascii(p_shader);
	const SurfaceShader *shader = p_shaders.by_name(name);
	if (shader == nullptr) {
		return core::make_error("screen effect shader " + name + " is not in the shader database");
	}
	const ShaderSolution *solution = nullptr;
	for (const ShaderSolution &s : shader->solutions) {
		if (s.pixel_program && s.vertex_program) {
			solution = &s;
			break;
		}
	}
	if (solution == nullptr) {
		return core::make_error("screen effect shader " + name + " has no pixel and vertex program");
	}
	core::Result<dxbc::Program> pixel = dxbc::parse(*solution->pixel_program);
	if (!pixel) {
		return core::error_at("screen effect shader " + name + " pixel", pixel.error());
	}
	core::Result<dxbc::Program> vertex = dxbc::parse(solution->vertex_program->bytes);
	if (!vertex) {
		return core::error_at("screen effect shader " + name + " vertex", vertex.error());
	}
	const std::vector<TextureSampler> samplers =
			solution->pixel_constants ? solution->pixel_constants->samplers : std::vector<TextureSampler>{};
	core::Result<PixelTranslation> translation = translate_pixel_program(*pixel, samplers);
	if (!translation) {
		return core::error_at("screen effect shader " + name, translation.error());
	}
	ScreenEffectProgram out;
	out.shader = name;
	out.blend = solution->blend_mode;
	const uint32_t external_slot =
			pixel->binding(dxbc::BindingType::ConstantBuffer, "externalConstants") != nullptr
			? pixel->binding(dxbc::BindingType::ConstantBuffer, "externalConstants")->bind_point
			: 1u;
	const uint32_t view_slot =
			pixel->binding(dxbc::BindingType::ConstantBuffer, "viewConstants") != nullptr
			? pixel->binding(dxbc::BindingType::ConstantBuffer, "viewConstants")->bind_point
			: 2u;
	const bool srgb_views = (solution->flags & kSolutionSrgbViews) != 0;
	std::string texture_head;
	for (const uint32_t reg : translation->textures) {
		std::string texture;
		if (solution->pixel_constants != nullptr) {
			for (const auto &[slot, tex] : solution->pixel_constants->textures) {
				if (slot == reg) {
					texture = to_lower_ascii(tex);
				}
			}
		}
		if (texture.empty()) {
			return core::make_error("screen effect shader " + name + ": texture slot " + std::to_string(reg) +
					" has no name");
		}
		bool srgb = false;
		core::Result<std::pair<core::ResInfo, std::vector<uint8_t>>> res = p_mount.read_res(texture);
		core::res::DxTexture header;
		if (res && core::res::DxTexture::parse(res->second, header).ok()) {
			srgb = header.is_srgb();
		}
		const bool clamped = std::find(translation->clamped.begin(), translation->clamped.end(), reg) !=
				translation->clamped.end();
		out.textures.push_back(ScreenEffectTexture{ reg, texture, srgb && srgb_views });
		texture_head += "uniform sampler2D t" + std::to_string(reg) + " : " +
				(srgb_views && srgb ? std::string("source_color, ") : std::string()) +
				"filter_linear, " + (clamped ? "repeat_disable" : "repeat_enable") + ";\n";
	}
	uint32_t external_regs = 0, view_regs = 0;
	for (const auto &[slot, size] : translation->constant_buffers) {
		if (slot == external_slot) {
			external_regs = std::max(external_regs, size);
		} else if (slot == view_slot) {
			view_regs = std::max(view_regs, size);
		} else {
			return core::make_error("screen effect shader " + name + ": constant buffer " + std::to_string(slot));
		}
	}
	VertexStage stage{ *vertex, {}, 0, {} };
	for (const dxbc::SignatureElement &e : vertex->inputs) {
		std::string expr;
		if (e.name == "TEXCOORD" && e.semantic_index == 0) {
			expr = "vec4(clip_point, 0.0, 0.0)";
		} else if (e.name == "TEXCOORD" && e.semantic_index == 1) {
			expr = "vec4(UV, 0.0, 0.0)";
		} else if (e.name == "TEXCOORD" && e.semantic_index == 2) {
			expr = "vec4(COLOR.r, 0.0, 0.0, 0.0)";
		} else {
			return core::make_error("screen effect shader " + name + ": vertex input " + e.name +
					std::to_string(e.semantic_index) + " is not a frame quad attribute");
		}
		stage.lines = "vec4 vin" + std::to_string(e.reg) + " = " + expr + ";\n" + stage.lines;
	}
	std::string vertex_error;
	if (!stage.run(&vertex_error)) {
		return core::make_error("screen effect shader " + name + ": " + vertex_error);
	}
	for (const auto &[slot, regs] : stage.cb_regs) {
		if (slot == external_slot) {
			external_regs = std::max(external_regs, regs);
		} else if (slot == view_slot) {
			view_regs = std::max(view_regs, regs);
		} else {
			return core::make_error("screen effect shader " + name + ": vertex constant buffer " +
					std::to_string(slot));
		}
	}
	out.external_regs = external_regs;
	out.view_regs = view_regs;
	out.external_slot = external_slot;
	out.view_slot = view_slot;
	for (const dxbc::ConstantBuffer &cb : pixel->constant_buffers) {
		if (cb.name != "externalConstants") {
			continue;
		}
		for (const dxbc::Variable &v : cb.variables) {
			std::string short_name = v.name;
			constexpr std::string_view kPrefix = "external_";
			if (short_name.rfind(kPrefix, 0) == 0) {
				short_name = short_name.substr(kPrefix.size());
			}
			out.externals.push_back(ScreenEffectExternalValue{ short_name, v.offset, v.size,
					external_kind(short_name) });
		}
	}
	std::string varying_head, vertex_varyings, fragment_inputs;
	std::set<uint32_t> varyings;
	for (const dxbc::SignatureElement &in : pixel->inputs) {
		if (in.name == "SV_Position" || in.system_value == 1) {
			fragment_inputs += "vec4 v" + std::to_string(in.reg) + " = vec4(FRAGCOORD.xyz, 1.0 / FRAGCOORD.w);\n";
			continue;
		}
		const auto match = std::find_if(vertex->outputs.begin(), vertex->outputs.end(),
				[&](const dxbc::SignatureElement &p_out) {
					return p_out.name == in.name && p_out.semantic_index == in.semantic_index;
				});
		if (match == vertex->outputs.end()) {
			return core::make_error("screen effect shader " + name + ": pixel input " + in.name +
					std::to_string(in.semantic_index) + " has no vertex output");
		}
		if (varyings.insert(match->reg).second) {
			varying_head += "varying vec4 vso" + std::to_string(match->reg) + ";\n";
			vertex_varyings += "vso" + std::to_string(match->reg) + " = o" + std::to_string(match->reg) + ";\n";
		}
		fragment_inputs += "vec4 v" + std::to_string(in.reg) + " = vso" + std::to_string(match->reg) + ";\n";
	}
	const uint32_t outputs = std::max(stage.max_output, vertex->declared_outputs);
	if (outputs < 1) {
		return core::make_error("screen effect shader " + name + ": the vertex program writes no output");
	}
	std::string head = "shader_type canvas_item;\nrender_mode unshaded, ";
	// INFERRED: the ScreenEffect blend byte uses viewmodel_blend_of's mapping (its INFERRED tag is in viewmodel_set.cpp).
	// Settle: the ScreenEffect pass's blend-state writer.
	switch (viewmodel_blend_of(out.blend)) {
	case ViewmodelBlend::Add:
		head += "blend_add;\n";
		break;
	case ViewmodelBlend::Multiply:
		head += "blend_mul;\n";
		break;
	default:
		head += "blend_mix;\n";
		break;
	}
	head += texture_head;
	for (uint32_t r = 0; r < external_regs; ++r) {
		head += "uniform vec4 cb" + std::to_string(external_slot) + "_" + std::to_string(r) + " = vec4(0.0);\n";
	}
	for (uint32_t r = 0; r < view_regs; ++r) {
		head += "uniform vec4 cb" + std::to_string(view_slot) + "_" + std::to_string(r) + " = vec4(0.0);\n";
	}
	head += "uniform vec2 screen_px = vec2(1280.0, 720.0);\n" + varying_head;
	std::string body = head;
	body += "void vertex() {\n";
	body += "\tvec2 clip_point = vec2((VERTEX.x / screen_px.x) * 2.0 - 1.0, 1.0 - (VERTEX.y / screen_px.y) * 2.0);\n";
	for (uint32_t r = 0; r < vertex->temps; ++r) {
		body += "\tvec4 r" + std::to_string(r) + " = vec4(0.0);\n";
	}
	for (uint32_t r = 0; r < outputs; ++r) {
		body += "\tvec4 o" + std::to_string(r) + " = vec4(0.0);\n";
	}
	body += "\t" + stage.lines;
	body += "\tVERTEX = vec2((o0.x * 0.5 + 0.5) * screen_px.x, (0.5 - o0.y * 0.5) * screen_px.y);\n";
	body += "\t" + vertex_varyings;
	body += "}\nvoid fragment() {\n";
	body += "\t" + fragment_inputs;
	for (uint32_t o = 0; o < translation->outputs; ++o) {
		body += "\tvec4 o" + std::to_string(o) + " = vec4(0.0);\n";
	}
	body += flatten_cb(translation->body);
	body += "\tCOLOR = o0;\n}\n";
	out.code = std::move(body);
	return out;
}

}
