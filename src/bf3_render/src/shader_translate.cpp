#include "bf3/render/shader_translate.h"

#include "bf3/core/res/mesh_set.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/look_shader.h"
#include "bf3/render/shader_database.h"
#include "bf3/render/sky_visibility.h"
#include "bf3/render/surface_light.h"
#include "bf3/render/terrain_page.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <set>

namespace bf3::render {

float pixel_lighting_model_id(const dxbc::Program &p_program) {
	for (size_t i = p_program.code.size(); i-- > 0;) {
		const dxbc::Instruction &ins = p_program.code[i];
		if (ins.operands.empty() || !ins.operands[0].is(dxbc::OperandType::Output) ||
				ins.operands[0].index[0] != 2 || ((ins.operands[0].write_mask() >> 3) & 1u) == 0) {
			continue;
		}
		if (!ins.is(dxbc::Op::Mov) || ins.operands.size() < 2 ||
				!ins.operands[1].is(dxbc::OperandType::Immediate32) || ins.operands[1].negate) {
			return 0.0f;
		}
		const dxbc::Operand &s = ins.operands[1];
		const uint32_t bits = s.imm[s.components == 1 ? 0 : 3];
		float out = 0.0f;
		std::memcpy(&out, &bits, sizeof out);
		return out;
	}
	return 0.0f;
}

bool lighting_model_is_subsurface(float p_id) {
	return p_id > 1.5f / 255.0f && p_id < 2.5f / 255.0f;
}

namespace {

using dxbc::Instruction;
using dxbc::Op;
using dxbc::Operand;
using dxbc::OperandType;

constexpr char kLanes[] = "xyzw";
constexpr uint32_t kSystemPosition = 1;
// SOURCE: bf3dump programs, DeferredOutdoorLight: g_gbufferTexture0 holds the normal x 0.5 + 0.5 and smoothness in w,
// g_gbufferTexture1 a colour whose square is the albedo and w squared the specular; notes R5-VG1 7.
constexpr uint32_t kGbufferAlbedo = 1;
constexpr uint32_t kGbufferNormal = 0;
constexpr uint16_t kImad = 35;
constexpr uint16_t kItof = 43;
constexpr uint16_t kSincos = 77;
constexpr uint16_t kSin = 0x401;
constexpr uint16_t kCos = 0x402;
constexpr uint8_t kGlossLane = 3;
constexpr const char *kViewConstants = "viewConstants";
constexpr const char *kExternalPrefix = "external_";
constexpr const char *kDepthTexture = "texture_depthBufferTexture";

core::Error refuse(const std::string &p_why) {
	return core::make_error(p_why);
}

uint64_t lane_key(uint8_t p_type, uint32_t p_index, uint8_t p_lane) {
	return uint64_t(p_type) << 40 | uint64_t(p_index) << 8 | p_lane;
}

float as_float(uint32_t p_bits) {
	float f;
	std::memcpy(&f, &p_bits, 4);
	return f;
}

std::optional<std::string> float_text(float p_value) {
	if (!std::isfinite(p_value)) {
		return std::nullopt;
	}
	char buf[48];
	const auto r = std::to_chars(buf, buf + sizeof(buf), p_value);
	std::string s(buf, r.ptr);
	const size_t e = s.find('e');
	if (s.find('.') == std::string::npos) {
		s.insert(e == std::string::npos ? s.size() : e, ".0");
	}
	return p_value < 0.0f ? "(" + s + ")" : s;
}

bool componentwise(uint16_t p_opcode) {
	if (p_opcode == kItof || p_opcode == kSin || p_opcode == kCos) {
		return true;
	}
	switch (Op(p_opcode)) {
		case Op::Add:
		case Op::And:
		case Op::DerivRtx:
		case Op::DerivRty:
		case Op::Div:
		case Op::Eq:
		case Op::Exp:
		case Op::Frc:
		case Op::Ge:
		case Op::Iadd:
		case Op::Ieq:
		case Op::Log:
		case Op::Lt:
		case Op::Mad:
		case Op::Min:
		case Op::Max:
		case Op::Mov:
		case Op::Movc:
		case Op::Mul:
		case Op::Ne:
		case Op::RoundNe:
		case Op::RoundNi:
		case Op::RoundPi:
		case Op::RoundZ:
		case Op::Rsq:
		case Op::Sqrt:
			return true;
		default:
			return false;
	}
}

uint8_t dot_width(uint16_t p_opcode) {
	return p_opcode == uint16_t(Op::Dp2)	? 2
			: p_opcode == uint16_t(Op::Dp3) ? 3
			: p_opcode == uint16_t(Op::Dp4) ? 4
											: 0;
}

bool sampling(uint16_t p_opcode) {
	return p_opcode == uint16_t(Op::Sample) || p_opcode == uint16_t(Op::SampleL) || p_opcode == uint16_t(Op::SampleB) ||
			p_opcode == uint16_t(Op::SampleD);
}

bool comparison(uint16_t p_opcode) {
	return p_opcode == uint16_t(Op::Lt) || p_opcode == uint16_t(Op::Ge) || p_opcode == uint16_t(Op::Eq) ||
			p_opcode == uint16_t(Op::Ne);
}

enum class ConstantNames : uint8_t {
	Arrays,
	Locals,
};

class Emitter {
public:
	explicit Emitter(ConstantNames p_names) : names_(p_names) {}

	std::optional<uint32_t> depth_register;
	std::set<uint32_t> cubes;
	std::set<uint32_t> arrays;
	std::set<uint32_t> inputs;
	std::set<uint32_t> textures;
	std::map<uint32_t, uint32_t> buffers;
	std::map<uint32_t, TextureSampler> samplers;
	std::set<uint32_t> clamped;
	std::map<uint32_t, std::string> functions;
	std::map<uint32_t, std::string> globals;
	std::map<uint32_t, std::pair<std::string, std::string>> srgb_globals;
	std::function<std::string(uint32_t)> sampler_global;

	core::Result<std::string> operand(const Operand &p_op) {
		std::string base;
		if (p_op.is(OperandType::Immediate32)) {
			base = "vec4(";
			for (uint8_t c = 0; c < 4; ++c) {
				const std::optional<std::string> f = float_text(as_float(p_op.imm[c]));
				if (!f) {
					return refuse("non-finite literal");
				}
				base += (c == 0 ? "" : ", ") + *f;
			}
			base += ")";
		} else {
			core::Result<std::string> r = reg(p_op);
			if (!r) {
				return r.error();
			}
			base = std::move(*r);
			if (p_op.components == 1) {
				base += ".xxxx";
			} else if (p_op.components != 4) {
				return refuse("operand without components");
			} else if (p_op.mode != 0) {
				base += ".";
				for (uint8_t c = 0; c < 4; ++c) {
					base += kLanes[p_op.swizzle[c]];
				}
			}
		}
		if (p_op.absolute) {
			base = "abs(" + base + ")";
		}
		if (p_op.negate) {
			base = "(-" + base + ")";
		}
		return base;
	}

	core::Result<std::string> statement(const Instruction &p_ins) {
		if (p_ins.offset != std::array<int8_t, 3>{}) {
			return refuse("sample offsets in " + dxbc::format_instruction(p_ins));
		}
		if (p_ins.is(Op::Else) || p_ins.is(Op::EndIf) || p_ins.is(Op::If)) {
			mask_lanes_.clear();
			int_lanes_.clear();
		}
		if (p_ins.is(Op::Else)) {
			return std::string("} else {");
		}
		if (p_ins.is(Op::EndIf)) {
			return std::string("}");
		}
		if (p_ins.is(Op::If) || p_ins.is(Op::Discard)) {
			if (p_ins.operands.size() != 1) {
				return refuse("instruction " + dxbc::format_instruction(p_ins));
			}
			core::Result<std::string> e = operand(p_ins.operands[0]);
			if (!e) {
				return e.error();
			}
			const std::string test = "((" + *e + ").x " + (p_ins.nonzero ? "!=" : "==") + " 0.0)";
			return p_ins.is(Op::If) ? "if " + test + " {" : "if " + test + " { discard; }";
		}
		if (p_ins.operands.empty()) {
			return refuse("instruction " + dxbc::format_instruction(p_ins));
		}
		std::vector<std::string> src;
		for (size_t s = 1; s < p_ins.operands.size(); ++s) {
			if (sampling(p_ins.opcode) && (s == 2 || s == 3)) {
				src.emplace_back();
				continue;
			}
			core::Result<std::string> e = operand(p_ins.operands[s]);
			if (!e) {
				return e.error();
			}
			src.push_back(std::move(*e));
		}
		const auto need = [&](size_t p_count) { return src.size() == p_count; };
		std::string value;
		const uint16_t op = p_ins.opcode;
		const uint8_t dot = dot_width(op);
		if (dot > 0 && need(2)) {
			const std::string part = dot == 2 ? ".xy" : dot == 3 ? ".xyz" : "";
			value = "vec4(dot((" + src[0] + ")" + part + ", (" + src[1] + ")" + part + "))";
		} else if (sampling(op) && p_ins.operands.size() > 2) {
			const Operand &res = p_ins.operands[2];
			if (!res.is(OperandType::Resource)) {
				return refuse("sample without a resource");
			}
			std::string swizzle = ".";
			for (uint8_t c = 0; c < 4; ++c) {
				swizzle += kLanes[res.lane(c)];
			}
			std::string tex = "t" + std::to_string(res.index[0]);
			if (sampler_global) {
				const std::string named = sampler_global(res.index[0]);
				if (!named.empty()) {
					tex = named;
				}
			}
			const auto function = functions.find(res.index[0]);
			const auto global = globals.find(res.index[0]);
			if (depth_register && res.index[0] == *depth_register) {
				tex = "depth_tex";
			} else if (global != globals.end()) {
				tex = global->second;
			} else if (function == functions.end()) {
				textures.insert(res.index[0]);
			}
			const std::string at = cubes.count(res.index[0]) != 0 || arrays.count(res.index[0]) != 0 ? ").xyz"
																								  : ").xy";
			if (function != functions.end()) {
				if (!p_ins.is(Op::Sample) || !need(3)) {
					return refuse("terrain atlas read by " + dxbc::format_instruction(p_ins));
				}
				value = function->second + "((" + src[0] + at + ")" + swizzle;
			} else if (clamped.count(res.index[0]) != 0) {
				core::Result<std::string> addressed = addressed_sample(p_ins, tex, "(" + src[0] + at, src);
				if (!addressed) {
					return addressed.error();
				}
				value = *addressed + swizzle;
			} else if (p_ins.is(Op::Sample) && need(3)) {
				value = "texture(" + tex + ", (" + src[0] + at + ")" + swizzle;
			} else if (p_ins.is(Op::SampleL) && need(4)) {
				value = "textureLod(" + tex + ", (" + src[0] + at + ", (" + src[3] + ").x)" + swizzle;
			} else if (p_ins.is(Op::SampleB) && need(4)) {
				value = "texture(" + tex + ", (" + src[0] + at + ", (" + src[3] + ").x)" + swizzle;
			} else if (p_ins.is(Op::SampleD) && need(5)) {
				value = "textureGrad(" + tex + ", (" + src[0] + at + ", (" + src[3] + at + ", (" + src[4] + at + ")" +
						swizzle;
			}
			// WHY: one global cube serves every environment, sRGB or not, so the program reads both views and
			// weighs them by the bound texture's sRGB flag.
			const auto view = srgb_globals.find(res.index[0]);
			if (view != srgb_globals.end() && !value.empty()) {
				const std::string raw = "(" + tex + ", ";
				std::string decoded = value;
				const size_t at_raw = decoded.find(raw);
				if (at_raw == std::string::npos) {
					return refuse("sRGB view of " + dxbc::format_instruction(p_ins));
				}
				decoded.replace(at_raw, raw.size(), "(" + view->second.first + ", ");
				value = "mix(" + value + ", " + decoded + ", " + view->second.second + ")";
			}
		} else if (p_ins.is(Op::Ieq) && need(2)) {
			const Operand &a = p_ins.operands[1], &b = p_ins.operands[2];
			const bool zero_b = b.is(OperandType::Immediate32) && b.imm == std::array<uint32_t, 4>{};
			const Operand &tested = zero_b ? a : b;
			const Operand &zero = zero_b ? b : a;
			if (!zero.is(OperandType::Immediate32) || zero.imm != std::array<uint32_t, 4>{} ||
					!holds_masks(tested, p_ins)) {
				return refuse("ieq of what is not a comparison mask and zero: " + dxbc::format_instruction(p_ins));
			}
			value = "vec4(equal(" + src[zero_b ? 0 : 1] + ", vec4(0.0)))";
		} else if (comparison(op) && need(2)) {
			const char *fn = p_ins.is(Op::Lt) ? "lessThan"
					: p_ins.is(Op::Ge)		  ? "greaterThanEqual"
					: p_ins.is(Op::Eq)		  ? "equal"
											  : "notEqual";
			value = std::string("vec4(") + fn + "(" + src[0] + ", " + src[1] + "))";
		} else if (p_ins.is(Op::And) && need(2)) {
			for (size_t s = 1; s <= 2; ++s) {
				if (!p_ins.operands[s].is(OperandType::Immediate32)) {
					continue;
				}
				for (uint32_t bits : p_ins.operands[s].imm) {
					const float f = as_float(bits);
					if (f != 0.0f && !std::isnormal(f)) {
						return refuse("and with the integer mask " + std::to_string(bits));
					}
				}
			}
			const bool first = p_ins.operands[1].is(OperandType::Immediate32);
			value = "mix(vec4(0.0), " + src[first ? 0 : 1] + ", notEqual(" + src[first ? 1 : 0] + ", vec4(0.0)))";
		} else if (p_ins.is(Op::Iadd) && need(2)) {
			if (!mask_lanes(p_ins.operands[1], p_ins) || !mask_lanes(p_ins.operands[2], p_ins)) {
				return refuse("iadd of what is not two comparison masks: " + dxbc::format_instruction(p_ins));
			}
			value = "(-(" + src[0] + ") - (" + src[1] + "))";
		} else if (op == kItof && need(1)) {
			if (!int_lanes(p_ins.operands[1], p_ins)) {
				return refuse("itof of what is not a sum of comparison masks: " + dxbc::format_instruction(p_ins));
			}
			value = src[0];
		} else if ((op == kSin || op == kCos) && need(1)) {
			value = std::string(op == kSin ? "sin(" : "cos(") + src[0] + ")";
		} else if (p_ins.is(Op::Movc) && need(3)) {
			value = "mix(" + src[2] + ", " + src[1] + ", notEqual(" + src[0] + ", vec4(0.0)))";
		} else if (p_ins.is(Op::Mad) && need(3)) {
			value = "(" + src[0] + " * " + src[1] + " + " + src[2] + ")";
		} else if (need(2)) {
			static const std::map<uint16_t, const char *> kBinary = { { uint16_t(Op::Add), "+" },
				{ uint16_t(Op::Mul), "*" }, { uint16_t(Op::Div), "/" } };
			static const std::map<uint16_t, const char *> kCall = { { uint16_t(Op::Min), "min" },
				{ uint16_t(Op::Max), "max" } };
			if (const auto b = kBinary.find(op); b != kBinary.end()) {
				value = "(" + src[0] + " " + b->second + " " + src[1] + ")";
			} else if (const auto f = kCall.find(op); f != kCall.end()) {
				value = std::string(f->second) + "(" + src[0] + ", " + src[1] + ")";
			}
		} else if (need(1)) {
			static const std::map<uint16_t, const char *> kUnary = { { uint16_t(Op::Mov), "" },
				{ uint16_t(Op::Sqrt), "sqrt" }, { uint16_t(Op::Rsq), "inversesqrt" }, { uint16_t(Op::Exp), "exp2" },
				{ uint16_t(Op::Log), "log2" }, { uint16_t(Op::Frc), "fract" }, { uint16_t(Op::RoundNi), "floor" },
				{ uint16_t(Op::RoundPi), "ceil" }, { uint16_t(Op::RoundZ), "trunc" },
				{ uint16_t(Op::RoundNe), "roundEven" }, { uint16_t(Op::DerivRtx), "dFdx" },
				{ uint16_t(Op::DerivRty), "dFdy" } };
			if (const auto u = kUnary.find(op); u != kUnary.end()) {
				value = std::string(u->second) + "(" + src[0] + ")";
			}
		}
		if (value.empty()) {
			return refuse("instruction " + dxbc::format_instruction(p_ins));
		}
		if (p_ins.saturate) {
			value = "clamp(" + value + ", 0.0, 1.0)";
		}
		const Operand &d = p_ins.operands[0];
		if (!d.is(OperandType::Temp) && !d.is(OperandType::Output) && !d.is(OperandType::IndexableTemp)) {
			return refuse("destination " + dxbc::format_instruction(p_ins));
		}
		std::string mask;
		for (uint8_t c = 0; c < 4; ++c) {
			if ((d.write_mask() >> c) & 1u) {
				mask += kLanes[c];
			}
		}
		if (mask.empty()) {
			return std::string();
		}
		core::Result<std::string> r = reg(d);
		if (!r) {
			return r.error();
		}
		if (d.is(OperandType::Temp)) {
			const bool masks = comparison(op) || p_ins.is(Op::Ieq);
			for (uint8_t c = 0; c < 4; ++c) {
				if (((d.write_mask() >> c) & 1u) == 0) {
					continue;
				}
				if (masks) {
					mask_lanes_.insert(lane(d.index[0], c));
				} else {
					mask_lanes_.erase(lane(d.index[0], c));
				}
				if (p_ins.is(Op::Iadd)) {
					int_lanes_.insert(lane(d.index[0], c));
				} else {
					int_lanes_.erase(lane(d.index[0], c));
				}
			}
		}
		return *r + "." + mask + " = (" + value + ")." + mask + ";";
	}

	core::Result<std::string> addressed_sample(const Instruction &p_ins, const std::string &p_texture,
			const std::string &p_coord, const std::vector<std::string> &p_src) const {
		if (p_ins.operands.size() < 4) {
			return refuse("addressed " + dxbc::format_instruction(p_ins));
		}
		const Operand &sampler = p_ins.operands[3];
		const auto state = samplers.find(sampler.index[0]);
		if (!sampler.is(OperandType::Sampler) || state == samplers.end()) {
			return refuse("sample through s" + std::to_string(sampler.index[0]) + " without a sampler state");
		}
		std::array<std::string, 2> lanes;
		std::string inside;
		bool identity = true;
		for (uint8_t a = 0; a < 2; ++a) {
			const std::string c = p_coord + "." + kLanes[a];
			switch (TextureAddress(state->second.address[a])) {
				case TextureAddress::Wrap:
					lanes[a] = "fract(" + c + ")";
					break;
				case TextureAddress::Mirror:
					lanes[a] = "(1.0 - abs(mod(" + c + ", 2.0) - 1.0))";
					break;
				case TextureAddress::MirrorOnce:
					lanes[a] = "abs(" + c + ")";
					break;
				case TextureAddress::Border:
					inside += std::string(inside.empty() ? "" : " && ") + c + " >= 0.0 && " + c + " <= 1.0";
					lanes[a] = c;
					break;
				case TextureAddress::Clamp:
					lanes[a] = c;
					break;
				default:
					return refuse("s" + std::to_string(sampler.index[0]) + " address mode " +
							std::to_string(state->second.address[a]));
			}
			identity = identity && lanes[a] == c && inside.empty();
		}
		const std::string uv = identity ? p_coord : "vec2(" + lanes[0] + ", " + lanes[1] + ")";
		std::string sample;
		if (p_ins.is(Op::Sample) && p_src.size() == 3) {
			sample = identity
					? "texture(" + p_texture + ", " + uv + ")"
					: "textureGrad(" + p_texture + ", " + uv + ", dFdx(" + p_coord + "), dFdy(" + p_coord + "))";
		} else if (p_ins.is(Op::SampleL) && p_src.size() == 4) {
			sample = "textureLod(" + p_texture + ", " + uv + ", (" + p_src[3] + ").x)";
		} else if (p_ins.is(Op::SampleD) && p_src.size() == 5) {
			sample = "textureGrad(" + p_texture + ", " + uv + ", (" + p_src[3] + ").xy, (" + p_src[4] + ").xy)";
		} else {
			return refuse("addressed " + dxbc::format_instruction(p_ins));
		}
		if (inside.empty()) {
			return sample;
		}
		std::string border = "vec4(";
		for (uint8_t c = 0; c < 4; ++c) {
			const std::optional<std::string> f = float_text(state->second.border[c]);
			if (!f) {
				return refuse("s" + std::to_string(sampler.index[0]) + " has a non-finite border colour");
			}
			border += (c == 0 ? "" : ", ") + *f;
		}
		return "((" + inside + ") ? " + sample + " : " + border + "))";
	}

private:
	static uint64_t lane(uint32_t p_reg, uint8_t p_lane) { return uint64_t(p_reg) << 8 | p_lane; }

	bool holds_masks(const Operand &p_op, const Instruction &p_ins) const {
		if (!p_op.is(OperandType::Temp) || p_op.negate || p_op.absolute) {
			return false;
		}
		for (uint8_t c = 0; c < 4; ++c) {
			if (((p_ins.operands[0].write_mask() >> c) & 1u) != 0 &&
					mask_lanes_.count(lane(p_op.index[0], p_op.lane(c))) == 0) {
				return false;
			}
		}
		return true;
	}

	bool mask_lanes(const Operand &p_op, const Instruction &p_ins) const { return lanes_in(p_op, p_ins, mask_lanes_); }

	bool int_lanes(const Operand &p_op, const Instruction &p_ins) const { return lanes_in(p_op, p_ins, int_lanes_); }

	static bool lanes_in(const Operand &p_op, const Instruction &p_ins, const std::set<uint64_t> &p_set) {
		if (!p_op.is(OperandType::Temp) || p_op.absolute) {
			return false;
		}
		for (uint8_t c = 0; c < 4; ++c) {
			if (((p_ins.operands[0].write_mask() >> c) & 1u) != 0 &&
					p_set.count(lane(p_op.index[0], p_op.lane(c))) == 0) {
				return false;
			}
		}
		return true;
	}

	std::set<uint64_t> mask_lanes_;
	std::set<uint64_t> int_lanes_;

	core::Result<std::string> reg(const Operand &p_op) {
		if (p_op.relative) {
			return refuse("relative addressing");
		}
		if (p_op.is(OperandType::Temp)) {
			return "r" + std::to_string(p_op.index[0]);
		}
		if (p_op.is(OperandType::Input)) {
			inputs.insert(p_op.index[0]);
			return "v" + std::to_string(p_op.index[0]);
		}
		if (p_op.is(OperandType::Output)) {
			return "o" + std::to_string(p_op.index[0]);
		}
		if (p_op.is(OperandType::IndexableTemp) && p_op.dims == 2) {
			return "x" + std::to_string(p_op.index[0]) + "[" + std::to_string(p_op.index[1]) + "]";
		}
		if (p_op.is(OperandType::ConstantBuffer) && p_op.dims == 2) {
			uint32_t &size = buffers[p_op.index[0]];
			size = std::max(size, p_op.index[1] + 1);
			return "cb" + std::to_string(p_op.index[0]) +
					(names_ == ConstantNames::Arrays ? "[" + std::to_string(p_op.index[1]) + "]"
													 : "_" + std::to_string(p_op.index[1]));
		}
		return refuse("operand type " + std::to_string(p_op.type));
	}

	ConstantNames names_;
};

struct Read {
	size_t operand = 0;
	uint8_t lane = 0;
};

std::vector<Read> reads_for(const Instruction &p_ins, uint8_t p_dest_lane, uint8_t p_coordinate_lanes = 2) {
	std::vector<Read> out;
	const uint8_t dot = dot_width(p_ins.opcode);
	if (componentwise(p_ins.opcode)) {
		for (size_t s = 1; s < p_ins.operands.size(); ++s) {
			out.push_back({ s, p_ins.operands[s].lane(p_dest_lane) });
		}
	} else if (dot > 0) {
		for (size_t s = 1; s < p_ins.operands.size(); ++s) {
			for (uint8_t l = 0; l < dot; ++l) {
				out.push_back({ s, p_ins.operands[s].lane(l) });
			}
		}
	} else if (sampling(p_ins.opcode)) {
		for (uint8_t l = 0; l < p_coordinate_lanes; ++l) {
			out.push_back({ 1, p_ins.operands[1].lane(l) });
		}
		if (p_ins.is(Op::SampleD)) {
			for (size_t s = 4; s < p_ins.operands.size(); ++s) {
				for (uint8_t l = 0; l < p_coordinate_lanes; ++l) {
					out.push_back({ s, p_ins.operands[s].lane(l) });
				}
			}
		} else if (p_ins.operands.size() > 4) {
			out.push_back({ 4, p_ins.operands[4].lane(0) });
		}
	}
	return out;
}

struct Origin {
	enum class Kind : uint8_t {
		Unknown,
		Element,
		Clip,
	};
	Kind kind = Kind::Unknown;
	uint32_t element = 0;
	uint8_t lane = 0;
	float scale = 1.0f;
	float offset = 0.0f;
	uint64_t id = 0;
};

class VertexOrigins {
public:
	VertexOrigins(const dxbc::Program &p_vs) {
		uint64_t next_id = 1;
		for (const Instruction &ins : p_vs.code) {
			if (ins.is(Op::Ret)) {
				break;
			}
			if (ins.operands.empty()) {
				continue;
			}
			const Operand &d = ins.operands[0];
			if (!d.is(OperandType::Temp) && !d.is(OperandType::Output)) {
				continue;
			}
			for (uint8_t c = 0; c < 4; ++c) {
				if (((d.mask >> c) & 1u) == 0) {
					continue;
				}
				Origin o = evaluate(p_vs, ins, c);
				if (o.id == 0) {
					o.id = next_id++;
				}
				values_[lane_key(d.type, d.index[0], c)] = o;
			}
		}
		for (const dxbc::SignatureElement &e : p_vs.outputs) {
			if (e.system_value != kSystemPosition) {
				continue;
			}
			for (uint8_t c = 0; c < 4; ++c) {
				const auto found = values_.find(lane_key(uint8_t(OperandType::Output), e.reg, c));
				if (found != values_.end()) {
					clip_ids_[found->second.id] = c;
				}
			}
		}
	}

	Origin output(uint32_t p_reg, uint8_t p_lane) const {
		const auto found = values_.find(lane_key(uint8_t(OperandType::Output), p_reg, p_lane));
		if (found == values_.end()) {
			return {};
		}
		Origin o = found->second;
		const auto clip = clip_ids_.find(o.id);
		if (o.kind == Origin::Kind::Unknown && clip != clip_ids_.end()) {
			o.kind = Origin::Kind::Clip;
			o.lane = clip->second;
		}
		return o;
	}

private:
	Origin source(const dxbc::Program &p_vs, const Operand &p_op, uint8_t p_lane) const {
		if (p_op.absolute) {
			return {};
		}
		Origin o;
		const uint8_t l = p_op.lane(p_lane);
		if (p_op.is(OperandType::Input)) {
			for (const dxbc::SignatureElement &e : p_vs.inputs) {
				if (e.reg == p_op.index[0] && ((e.mask >> l) & 1u) != 0 && e.name == "TEXCOORD" &&
						e.system_value == 0) {
					o.kind = Origin::Kind::Element;
					o.element = e.semantic_index;
					o.lane = l;
					o.id = lane_key(uint8_t(OperandType::Input), p_op.index[0], l) | (uint64_t(1) << 62);
				}
			}
		} else if (p_op.is(OperandType::Temp)) {
			const auto found = values_.find(lane_key(uint8_t(OperandType::Temp), p_op.index[0], l));
			if (found != values_.end()) {
				o = found->second;
			}
		} else {
			return {};
		}
		if (p_op.negate) {
			o.scale = -o.scale;
			o.offset = -o.offset;
		}
		return o;
	}

	static std::optional<float> literal(const Operand &p_op, uint8_t p_lane) {
		if (!p_op.is(OperandType::Immediate32)) {
			return std::nullopt;
		}
		float v = as_float(p_op.imm[p_op.lane(p_lane)]);
		if (p_op.absolute) {
			v = std::fabs(v);
		}
		return p_op.negate ? -v : v;
	}

	Origin evaluate(const dxbc::Program &p_vs, const Instruction &p_ins, uint8_t p_lane) const {
		const auto affine = [](Origin p_o, float p_scale, float p_offset) {
			if (p_o.kind != Origin::Kind::Element) {
				return Origin{};
			}
			p_o.scale *= p_scale;
			p_o.offset = p_o.offset * p_scale + p_offset;
			p_o.id = 0;
			return p_o;
		};
		const std::vector<Operand> &ops = p_ins.operands;
		if (p_ins.saturate) {
			return {};
		}
		if (p_ins.is(Op::Mov) && ops.size() == 2) {
			return source(p_vs, ops[1], p_lane);
		}
		if (p_ins.is(Op::Mul) && ops.size() == 3) {
			if (const std::optional<float> k = literal(ops[2], p_lane)) {
				return affine(source(p_vs, ops[1], p_lane), *k, 0.0f);
			}
			if (const std::optional<float> k = literal(ops[1], p_lane)) {
				return affine(source(p_vs, ops[2], p_lane), *k, 0.0f);
			}
		}
		if (p_ins.is(Op::Add) && ops.size() == 3) {
			if (const std::optional<float> k = literal(ops[2], p_lane)) {
				return affine(source(p_vs, ops[1], p_lane), 1.0f, *k);
			}
			if (const std::optional<float> k = literal(ops[1], p_lane)) {
				return affine(source(p_vs, ops[2], p_lane), 1.0f, *k);
			}
		}
		if (p_ins.is(Op::Mad) && ops.size() == 4) {
			const std::optional<float> add = literal(ops[3], p_lane);
			if (add) {
				if (const std::optional<float> k = literal(ops[2], p_lane)) {
					return affine(source(p_vs, ops[1], p_lane), *k, *add);
				}
				if (const std::optional<float> k = literal(ops[1], p_lane)) {
					return affine(source(p_vs, ops[2], p_lane), *k, *add);
				}
			}
		}
		return {};
	}

	std::map<uint64_t, Origin> values_;
	std::map<uint64_t, uint8_t> clip_ids_;
};

constexpr uint32_t kSystemInstanceId = 8;
constexpr const char *kGlobals = "$Globals";
constexpr const char *kWorldMatrix = "worldMatrix";
constexpr const char *kInstanceOffsets = "dxVectorBufferOffsets";
constexpr const char *kInstanceVectors = "instanceVectorBuffer";
constexpr const char *kPartVectors = "boneVectors";
constexpr uint32_t kWorldRows = 3;

constexpr const char *kCameraViewProjection = "crViewProjMatrix";
constexpr const char *kTransparentFade = "transparentStartAndEndAndClamp";

std::string clip_w_lane(uint32_t p_lane) {
	const auto row = [](uint32_t p_column) {
		return "(PROJECTION_MATRIX * VIEW_MATRIX)[" + std::to_string(p_column) + "][3]";
	};
	if (p_lane < 3) {
		return row(p_lane);
	}
	return "dot(vec4(CAMERA_POSITION_WORLD, 1.0), vec4(" + row(0) + ", " + row(1) + ", " + row(2) + ", " + row(3) +
			"))";
}

std::string model_row(uint32_t p_row) {
	const std::string k = std::to_string(p_row);
	return "vec4(MODEL_MATRIX[0][" + k + "], MODEL_MATRIX[1][" + k + "], MODEL_MATRIX[2][" + k + "], MODEL_MATRIX[3][" +
			k + "])";
}

std::optional<std::string> attribute_lane(VertexInputLane p_lane) {
	using core::res::VertexUsage;
	struct Attribute {
		VertexUsage usage;
		const char *name;
		uint8_t lanes;
	};
	static constexpr Attribute kAttributes[] = { { VertexUsage::Position, "VERTEX", 3 },
		{ VertexUsage::Normal, "NORMAL", 3 }, { VertexUsage::Tangent, "TANGENT", 3 },
		{ VertexUsage::Binormal, "BINORMAL", 3 }, { VertexUsage::Color0, "COLOR", 4 },
		{ VertexUsage::TexCoord0, "UV", 2 }, { VertexUsage(uint8_t(VertexUsage::TexCoord0) + 1), "UV2", 2 },
		{ VertexUsage(uint8_t(VertexUsage::TexCoord0) + 2), "CUSTOM0", 2 },
		{ VertexUsage::RadiosityTexCoord, "CUSTOM1", 2 } };
	if (p_lane.usage == uint8_t(VertexUsage::BinormalSign) && p_lane.lane == 0) {
		return std::string("(dot(BINORMAL, cross(NORMAL, TANGENT)) < 0.0 ? -1.0 : 1.0)");
	}
	for (const Attribute &a : kAttributes) {
		if (uint8_t(a.usage) == p_lane.usage && p_lane.lane < a.lanes) {
			return std::string(a.name) + "." + kLanes[p_lane.lane];
		}
	}
	return std::nullopt;
}

class VertexStage {
public:
	VertexStage(const dxbc::Program &p_vs, std::span<const VertexInputLanes> p_lanes, bool p_edge, bool p_viewmodel,
			bool p_uv_offset) :
			vs_(p_vs), source_temps_(p_vs.temps), lanes_(p_lanes), edge_(p_edge), viewmodel_(p_viewmodel),
			uv_offset_(p_uv_offset) {}

	std::string lane(uint32_t p_reg, uint8_t p_lane) {
		wanted_.insert(lane_key(uint8_t(OperandType::Output), p_reg, p_lane));
		return "vso" + std::to_string(p_reg) + "." + kLanes[p_lane];
	}

	bool empty() const { return wanted_.empty(); }

	bool reads_fade() const { return fade_; }

	std::string varyings() const {
		std::string out;
		for (uint32_t reg : outputs()) {
			out += "varying vec4 vso" + std::to_string(reg) + ";\n";
		}
		return out;
	}

	core::Result<std::string> body() {
		BF3_TRY(flatten());
		bone_rows();
		BF3_TRY(trace_instance_rows());
		BF3_TRY(slice());
		Emitter emitter{ ConstantNames::Locals };
		std::string code;
		for (size_t i = 0; i < vs_.code.size(); ++i) {
			if (!needed_[i]) {
				continue;
			}
			const Instruction &ins = vs_.code[i];
			const auto instance_row = instance_rows_.find(i);
			core::Result<std::string> line = instance_row != instance_rows_.end()
					? instance_row_line(ins.operands[0], instance_row->second)
					: ins.is(Op::Ld) ? load_row(i)
									 : emitter.statement(ins);
			if (!line) {
				return refuse("vertex program: " + line.error().message);
			}
			code += "\t" + *line + "\n";
		}
		std::string locals;
		for (const auto &[reg, lanes] : inputs_) {
			core::Result<std::string> l = input_local(reg, lanes);
			if (!l) {
				return l.error();
			}
			locals += *l;
		}
		for (const auto &[key, lanes] : constants_) {
			core::Result<std::string> l = constant_local(uint32_t(key >> 32), uint32_t(key & 0xFFFFFFFFu), lanes);
			if (!l) {
				return l.error();
			}
			locals += *l;
		}
		for (uint32_t r = 0; r < vs_.temps; ++r) {
			locals += "\tvec4 r" + std::to_string(r) + " = " +
					(r < source_temps_ ? std::string("vec4(0.0)") : model_row(r - source_temps_)) + ";\n";
		}
		std::string tail;
		for (uint32_t reg : outputs()) {
			locals += "\tvec4 o" + std::to_string(reg) + " = vec4(0.0);\n";
			tail += "\tvso" + std::to_string(reg) + " = o" + std::to_string(reg) + ";\n";
		}
		return locals + code + tail;
	}

private:
	// INFERRED: a part's boneVectors rows are the model matrix's, as the level and vehicles draw each part at its own
	// transform. Settle: a destructible mesh drawn against retail.
	void bone_rows() {
		for (Instruction &ins : vs_.code) {
			for (size_t s = 1; s < ins.operands.size(); ++s) {
				Operand &op = ins.operands[s];
				uint32_t component = 0;
				const dxbc::ConstantBuffer *cb = op.is(OperandType::ConstantBuffer) && op.dims == 2 && op.relative
						? vs_.constant_buffer(op.index[0])
						: nullptr;
				const dxbc::Variable *v = cb != nullptr ? variable_at(op.index[0], op.index[1], 0, component) : nullptr;
				if (cb == nullptr || cb->name != kGlobals || v == nullptr || v->name != kPartVectors) {
					continue;
				}
				const uint32_t row = op.index[1] - v->offset / 16;
				if (row >= kWorldRows) {
					continue;
				}
				op.type = uint8_t(OperandType::Temp);
				op.dims = 1;
				op.relative = false;
				op.index = { source_temps_ + row, 0, 0 };
				vs_.temps = std::max(vs_.temps, source_temps_ + row + 1);
			}
		}
	}

	// STAND-IN: a destruction part's shown-test is taken as passed, as the level draws every part.
	// Settle: destruction states built.
	bool part_shown(size_t p_if) const {
		const Instruction &branch = vs_.code[p_if];
		if (!branch.nonzero || branch.operands.size() != 1 || !branch.operands[0].is(OperandType::Temp)) {
			return false;
		}
		const Operand &test = branch.operands[0];
		const uint8_t lane = test.lane(0);
		for (size_t j = p_if; j-- > 0;) {
			const Instruction &ins = vs_.code[j];
			if (ins.operands.empty() || !ins.operands[0].is(OperandType::Temp) ||
					ins.operands[0].index[0] != test.index[0] || ((ins.operands[0].write_mask() >> lane) & 1u) == 0) {
				continue;
			}
			if (!ins.is(Op::Lt) || ins.saturate || ins.operands.size() != 3 ||
					!ins.operands[1].is(OperandType::Immediate32) ||
					ins.operands[1].imm[ins.operands[1].lane(lane)] != 0) {
				return false;
			}
			const Operand &vector = ins.operands[2];
			if (vector.is(OperandType::Temp) && !vector.negate && !vector.absolute) {
				const std::optional<size_t> w = writer_before(j, vector.index[0], uint8_t(1u << vector.lane(lane)));
				const Instruction *load = w ? &vs_.code[*w] : nullptr;
				const dxbc::Binding *b = load != nullptr && load->is(Op::Ld) && load->operands.size() == 3 &&
								load->operands[2].is(OperandType::Resource)
						? vs_.binding(dxbc::BindingType::Texture, load->operands[2].index[0])
						: nullptr;
				return b != nullptr && b->name == kInstanceVectors;
			}
			uint32_t component = 0;
			const dxbc::ConstantBuffer *cb = vector.is(OperandType::ConstantBuffer) && vector.dims == 2 &&
							vector.relative && !vector.negate && !vector.absolute
					? vs_.constant_buffer(vector.index[0])
					: nullptr;
			const dxbc::Variable *v = cb != nullptr
					? variable_at(vector.index[0], vector.index[1], vector.lane(lane), component)
					: nullptr;
			return cb != nullptr && cb->name == kGlobals && v != nullptr && v->name == kPartVectors;
		}
		return false;
	}

	core::Status flatten() {
		removed_.assign(vs_.code.size(), false);
		struct Block {
			size_t at_if = 0;
			std::optional<size_t> at_else;
		};
		std::vector<Block> open;
		for (size_t i = 0; i < vs_.code.size(); ++i) {
			const Instruction &ins = vs_.code[i];
			if (ins.is(Op::If)) {
				if (!part_shown(i)) {
					return refuse("vertex program branches on " + dxbc::format_instruction(ins));
				}
				open.push_back(Block{ i, std::nullopt });
				removed_[i] = true;
			} else if (ins.is(Op::Else)) {
				if (open.empty() || open.back().at_else) {
					return refuse("vertex program else outside if");
				}
				open.back().at_else = i;
			} else if (ins.is(Op::EndIf)) {
				if (open.empty()) {
					return refuse("vertex program endif outside if");
				}
				const Block b = open.back();
				open.pop_back();
				for (size_t k = b.at_else.value_or(i); k <= i; ++k) {
					removed_[k] = true;
				}
			}
		}
		if (!open.empty()) {
			return refuse("vertex program if without endif");
		}
		return core::Status::success();
	}

	std::set<uint32_t> outputs() const {
		std::set<uint32_t> out;
		for (uint64_t key : wanted_) {
			out.insert(uint32_t((key >> 8) & 0xFFFFFFFFu));
		}
		return out;
	}

	const dxbc::Variable *variable_at(uint32_t p_cb, uint32_t p_reg, uint8_t p_lane, uint32_t &r_component) const {
		const dxbc::ConstantBuffer *cb = vs_.constant_buffer(p_cb);
		if (cb == nullptr) {
			return nullptr;
		}
		const uint32_t at = p_reg * 16 + p_lane * 4;
		for (const dxbc::Variable &v : cb->variables) {
			if (at >= v.offset && at < v.offset + v.size) {
				r_component = (at - v.offset) / 4;
				return &v;
			}
		}
		return nullptr;
	}

	bool instance_offset(const Operand &p_op, uint8_t p_lane, uint32_t p_component) const {
		uint32_t component = 0;
		const dxbc::ConstantBuffer *cb = p_op.is(OperandType::ConstantBuffer) && p_op.dims == 2 && !p_op.relative &&
						!p_op.negate && !p_op.absolute
				? vs_.constant_buffer(p_op.index[0])
				: nullptr;
		if (cb == nullptr || cb->name != kGlobals) {
			return false;
		}
		const dxbc::Variable *v = variable_at(p_op.index[0], p_op.index[1], p_op.lane(p_lane), component);
		return v != nullptr && v->name == kInstanceOffsets && component == p_component;
	}

	bool instance_id(const Operand &p_op, uint8_t p_lane) const {
		if (!p_op.is(OperandType::Input) || p_op.negate || p_op.absolute) {
			return false;
		}
		for (const dxbc::SignatureElement &e : vs_.inputs) {
			if (e.reg == p_op.index[0] && e.system_value == kSystemInstanceId && p_op.lane(p_lane) == 0) {
				return true;
			}
		}
		return false;
	}

	std::optional<int64_t> symbol(const Operand &p_op, uint8_t p_lane) const {
		if (!p_op.is(OperandType::Temp) || p_op.negate || p_op.absolute) {
			return std::nullopt;
		}
		const auto found = symbols_.find(lane_key(p_op.type, p_op.index[0], p_op.lane(p_lane)));
		return found == symbols_.end() ? std::nullopt : std::optional<int64_t>(found->second);
	}

	static constexpr int64_t kInstanceIndex = -1;

	core::Status trace_instance_rows() {
		for (size_t i = 0; i < vs_.code.size(); ++i) {
			const Instruction &ins = vs_.code[i];
			if (removed_[i] || ins.operands.empty() || !ins.operands[0].is(OperandType::Temp)) {
				continue;
			}
			if (ins.is(Op::Ld)) {
				rows_[i] = ins.operands.size() == 3 ? symbol(ins.operands[1], 0) : std::nullopt;
			}
			const Operand &d = ins.operands[0];
			std::array<std::optional<int64_t>, 4> values;
			for (uint8_t c = 0; c < 4; ++c) {
				if (((d.write_mask() >> c) & 1u) == 0) {
					continue;
				}
				std::optional<int64_t> &value = values[c];
				const std::vector<Operand> &ops = ins.operands;
				if (ins.is(Op::Utof) && ops.size() == 2 && instance_id(ops[1], c)) {
					value = kInstanceIndex;
				} else if (ins.is(Op::Mad) && ops.size() == 4 && symbol(ops[1], c) == kInstanceIndex &&
						instance_offset(ops[2], c, 1) && instance_offset(ops[3], c, 0) && !ins.saturate) {
					value = 0;
				} else if (ins.is(Op::Ftou) && ops.size() == 2) {
					const std::optional<int64_t> row = symbol(ops[1], c);
					if (row && *row >= 0) {
						value = row;
					}
				} else if (ins.opcode == kImad && ops.size() == 4 && ops[1].is(OperandType::Input) &&
						ops[2].is(OperandType::Immediate32)) {
					const std::optional<int64_t> row = symbol(ops[3], c);
					if (row && *row >= 0) {
						value = row;
					}
				} else if (ins.is(Op::Iadd) && ops.size() == 3) {
					const std::optional<int64_t> row = symbol(ops[1], c);
					if (row && *row >= 0 && ops[2].is(OperandType::Immediate32) && !ops[2].negate) {
						value = *row + int64_t(int32_t(ops[2].imm[ops[2].lane(c)]));
					}
				}
			}
			for (uint8_t c = 0; c < 4; ++c) {
				if (((d.write_mask() >> c) & 1u) == 0) {
					continue;
				}
				const uint64_t key = lane_key(d.type, d.index[0], c);
				if (values[c]) {
					symbols_[key] = *values[c];
				} else {
					symbols_.erase(key);
				}
			}
		}
		find_world_base();
		return core::Status::success();
	}

	// INFERRED: three consecutive instanceVectorBuffer rows dp4'd with one register are the instance's world matrix.
	// Settle: the instancing solutions' vertex programs drawn against retail.
	void find_world_base() {
		std::map<uint32_t, int64_t> loaded;
		std::map<uint64_t, std::set<int64_t>> by_other;
		for (size_t i = 0; i < vs_.code.size(); ++i) {
			const Instruction &ins = vs_.code[i];
			if (removed_[i] || ins.operands.empty()) {
				continue;
			}
			if (dot_width(ins.opcode) == 4 && ins.operands.size() == 3) {
				for (size_t s = 1; s < 3; ++s) {
					const Operand &a = ins.operands[s];
					const Operand &b = ins.operands[3 - s];
					const auto row = a.is(OperandType::Temp) ? loaded.find(a.index[0]) : loaded.end();
					if (row != loaded.end() && !(b.is(OperandType::Temp) && loaded.count(b.index[0]) != 0)) {
						by_other[lane_key(b.type, b.index[0], 0)].insert(row->second);
					}
				}
			}
			const Operand &d = ins.operands[0];
			if (!d.is(OperandType::Temp)) {
				continue;
			}
			const auto row = rows_.find(i);
			if (row != rows_.end() && row->second && d.write_mask() == 0xF) {
				loaded[d.index[0]] = *row->second;
			} else {
				loaded.erase(d.index[0]);
			}
		}
		for (const auto &[other, rows] : by_other) {
			for (int64_t r : rows) {
				if (rows.count(r + 1) != 0 && rows.count(r + 2) != 0) {
					world_base_ = r;
					return;
				}
			}
		}
		find_instance_input_rows();
	}

	bool instance_input(const Operand &p_op) const {
		if (!p_op.is(OperandType::Input)) {
			return false;
		}
		for (const dxbc::SignatureElement &e : vs_.inputs) {
			if (e.reg == p_op.index[0] && e.system_value == 0 && e.name == "TEXCOORD" &&
					e.semantic_index < lanes_.size()) {
				return lanes_[e.semantic_index][0].instance;
			}
		}
		return false;
	}

	std::optional<size_t> writer_before(size_t p_at, uint32_t p_reg, uint8_t p_lanes = 0xF) const {
		for (size_t j = p_at; j-- > 0;) {
			const Instruction &ins = vs_.code[j];
			if (!removed_[j] && !ins.operands.empty() && ins.operands[0].is(OperandType::Temp) &&
					ins.operands[0].index[0] == p_reg && (ins.operands[0].write_mask() & p_lanes) != 0) {
				return j;
			}
		}
		return std::nullopt;
	}

	bool reads_instance_input(size_t p_at, int p_depth) const {
		const Instruction &ins = vs_.code[p_at];
		for (size_t s = 1; s < ins.operands.size(); ++s) {
			const Operand &op = ins.operands[s];
			if (instance_input(op)) {
				return true;
			}
			if (p_depth > 0 && op.is(OperandType::Temp)) {
				const std::optional<size_t> w = writer_before(p_at, op.index[0]);
				if (w && reads_instance_input(*w, p_depth - 1)) {
					return true;
				}
			}
		}
		return false;
	}

	// INFERRED: the registers a per-instance vertex stream builds and the position is dp4'd with are the instance's world
	// matrix rows. Settle: the proppreset instancing solutions drawn against retail.
	void find_instance_input_rows() {
		std::map<std::pair<uint64_t, uint64_t>, std::map<uint8_t, std::set<size_t>>> groups;
		for (size_t i = 0; i < vs_.code.size(); ++i) {
			const Instruction &ins = vs_.code[i];
			if (removed_[i] || dot_width(ins.opcode) != 4 || ins.operands.size() != 3 ||
					!ins.operands[0].is(OperandType::Temp)) {
				continue;
			}
			const Operand &d = ins.operands[0];
			uint8_t lane = 4;
			for (uint8_t c = 0; c < 4; ++c) {
				if (d.write_mask() == (1u << c)) {
					lane = c;
				}
			}
			if (lane >= kWorldRows) {
				continue;
			}
			for (size_t s = 1; s < 3; ++s) {
				const Operand &a = ins.operands[s];
				const Operand &b = ins.operands[3 - s];
				if (!a.is(OperandType::Temp) || a.negate || a.absolute) {
					continue;
				}
				std::set<size_t> defs;
				bool instance = false;
				bool whole = true;
				for (uint8_t c = 0; c < 4 && whole; ++c) {
					const std::optional<size_t> def = writer_before(i, a.index[0], uint8_t(1u << c));
					whole = def && !vs_.code[*def].is(Op::Ld);
					if (whole) {
						defs.insert(*def);
						instance = instance || reads_instance_input(*def, 4);
					}
				}
				if (whole && instance) {
					groups[{ lane_key(d.type, d.index[0], 0), lane_key(b.type, b.index[0], 0) }][lane] = defs;
				}
			}
		}
		for (const auto &[key, rows] : groups) {
			if (rows.size() != kWorldRows) {
				continue;
			}
			for (const auto &[row, defs] : rows) {
				for (size_t def : defs) {
					instance_rows_[def] = row;
				}
			}
			return;
		}
	}

	core::Status slice() {
		std::set<uint64_t> live = wanted_;
		needed_.assign(vs_.code.size(), false);
		for (size_t i = vs_.code.size(); i-- > 0;) {
			const Instruction &ins = vs_.code[i];
			if (removed_[i]) {
				continue;
			}
			if (ins.is(Op::Ret)) {
				if (i + 1 != vs_.code.size()) {
					return refuse("vertex program returns early");
				}
				continue;
			}
			if (ins.is(Op::If) || ins.is(Op::Else) || ins.is(Op::EndIf) || ins.is(Op::Discard)) {
				return refuse("vertex program branches: " + dxbc::format_instruction(ins));
			}
			if (ins.operands.empty()) {
				continue;
			}
			const Operand &d = ins.operands[0];
			if (!d.is(OperandType::Temp) && !d.is(OperandType::Output)) {
				continue;
			}
			std::vector<uint8_t> written;
			for (uint8_t c = 0; c < 4; ++c) {
				if (((d.write_mask() >> c) & 1u) == 0) {
					continue;
				}
				const auto it = live.find(lane_key(d.type, d.index[0], c));
				if (it != live.end()) {
					live.erase(it);
					written.push_back(c);
				}
			}
			if (written.empty()) {
				continue;
			}
			needed_[i] = true;
			if (instance_rows_.count(i) != 0) {
				continue;
			}
			if (ins.is(Op::Ld)) {
				const auto row = rows_.find(i);
				const dxbc::Binding *b = ins.operands.size() == 3 && ins.operands[2].is(OperandType::Resource)
						? vs_.binding(dxbc::BindingType::Texture, ins.operands[2].index[0])
						: nullptr;
				if (b == nullptr || b->name != kInstanceVectors || row == rows_.end() || !row->second ||
						*row->second < world_base_ || *row->second >= world_base_ + int64_t(kWorldRows)) {
					return refuse(
							"vertex program loads what is not a world matrix row: " + dxbc::format_instruction(ins));
				}
				continue;
			}
			if (!componentwise(ins.opcode) && dot_width(ins.opcode) == 0) {
				return refuse("vertex program instruction " + dxbc::format_instruction(ins));
			}
			for (uint8_t c : written) {
				for (const Read &r : reads_for(ins, c)) {
					const Operand &op = ins.operands[r.operand];
					if (op.is(OperandType::Temp) && op.index[0] >= source_temps_) {
						continue;
					}
					if (op.is(OperandType::Temp)) {
						live.insert(lane_key(op.type, op.index[0], r.lane));
					} else if (op.is(OperandType::Input)) {
						inputs_[op.index[0]] |= uint8_t(1u << r.lane);
					} else if (op.is(OperandType::ConstantBuffer) && op.dims == 2 && !op.relative) {
						constants_[uint64_t(op.index[0]) << 32 | op.index[1]] |= uint8_t(1u << r.lane);
					} else if (!op.is(OperandType::Immediate32)) {
						return refuse("vertex program operand " + dxbc::format_instruction(ins));
					}
				}
			}
		}
		if (!live.empty()) {
			return refuse("vertex program reads or outputs a value no instruction writes");
		}
		return core::Status::success();
	}

	static core::Result<std::string> instance_row_line(const Operand &p_dest, uint32_t p_row) {
		std::string mask;
		for (uint8_t c = 0; c < 4; ++c) {
			if ((p_dest.write_mask() >> c) & 1u) {
				mask += kLanes[c];
			}
		}
		return "r" + std::to_string(p_dest.index[0]) + "." + mask + " = " + model_row(p_row) + "." + mask + ";";
	}

	core::Result<std::string> load_row(size_t p_index) const {
		const Instruction &ins = vs_.code[p_index];
		const Operand &res = ins.operands[2];
		std::string swizzle;
		for (uint8_t c = 0; c < 4; ++c) {
			swizzle += kLanes[res.lane(c)];
		}
		const Operand &d = ins.operands[0];
		std::string mask;
		for (uint8_t c = 0; c < 4; ++c) {
			if ((d.write_mask() >> c) & 1u) {
				mask += kLanes[c];
			}
		}
		return "r" + std::to_string(d.index[0]) + "." + mask + " = (" +
				model_row(uint32_t(*rows_.at(p_index) - world_base_)) + "." + swizzle + ")." + mask + ";";
	}

	core::Result<std::string> input_local(uint32_t p_reg, uint8_t p_lanes) const {
		const dxbc::SignatureElement *element = nullptr;
		for (const dxbc::SignatureElement &e : vs_.inputs) {
			if (e.reg == p_reg) {
				element = &e;
			}
		}
		const std::string where = "vertex input v" + std::to_string(p_reg);
		if (element == nullptr || element->system_value != 0 || element->name != "TEXCOORD") {
			return refuse(where + " is not a vertex element");
		}
		const uint32_t index = element->semantic_index;
		if (index >= lanes_.size()) {
			return refuse(where + " has no element usage");
		}
		std::string l = "\tvec4 v" + std::to_string(p_reg) + " = vec4(";
		for (uint8_t c = 0; c < 4; ++c) {
			std::string lane = "0.0";
			if ((p_lanes >> c) & 1u) {
				const VertexInputLane in = lanes_[index][c];
				if (edge_ && in.instance) {
					// SOURCE: notes R19 D1/D5 and checker: the edge LightMap stream has three per-instance half4
					// columns then a UV pair; MODEL_MATRIX is combined world-times-instance, INSTANCE_CUSTOM the UVs.
					if (in.instance_slot < 3) {
						lane = "MODEL_MATRIX[" + std::to_string(c) + "][" + std::to_string(in.instance_slot) + "]";
					} else {
						lane = std::string("INSTANCE_CUSTOM.") + kLanes[c];
					}
				} else {
					const std::optional<std::string> a = attribute_lane(in);
					if (!a) {
						return refuse(where + "." + kLanes[c] +
								(in.instance ? std::string(" reads per-instance data")
											 : " reads usage " + std::to_string(in.usage) + " lane " +
														std::to_string(in.lane)));
					}
					lane = uv_offset_ && (in.usage == kUsageTexCoord0 || in.usage == kUsageTexCoord1)
							? "(" + *a + " + uv_offset." + kLanes[in.lane & 1u] + ")"
							: *a;
				}
			}
			l += (c == 0 ? "" : ", ") + lane;
		}
		return l + ");\n";
	}

	core::Result<std::string> constant_local(uint32_t p_cb, uint32_t p_reg, uint8_t p_lanes) const {
		const dxbc::ConstantBuffer *cb = vs_.constant_buffer(p_cb);
		if (cb == nullptr) {
			return refuse("vertex constant buffer cb" + std::to_string(p_cb) + " is not described");
		}
		std::array<std::string, 4> lanes{ "0.0", "0.0", "0.0", "0.0" };
		for (uint8_t c = 0; c < 4; ++c) {
			if (((p_lanes >> c) & 1u) == 0) {
				continue;
			}
			uint32_t component = 0;
			const dxbc::Variable *var = variable_at(p_cb, p_reg, c, component);
			if (var == nullptr) {
				return refuse(
						"vertex " + cb->name + " offset " + std::to_string(p_reg * 16 + c * 4) + " is no variable");
			}
			if (cb->name == kGlobals && var->name == kWorldMatrix && component < 16) {
				// WHY: an edge decoration's combined world-times-instance rows already arrive in MODEL_MATRIX, so
				// its vertex program's worldMatrix operand is the identity and its per-instance columns pick rows.
				lanes[c] = edge_ ? ((component == 0 || component == 5 || component == 10) ? "1.0" : "0.0")
								 : "MODEL_MATRIX[" + std::to_string(component % 4) + "][" +
										   std::to_string(component / 4) + "]";
			} else if (cb->name == kViewConstants && var->name == "cameraPos" && component < 3) {
				lanes[c] = std::string("CAMERA_POSITION_WORLD.") + kLanes[component];
			} else if (cb->name == kViewConstants && var->name == "time" && component == 0) {
				lanes[c] = "TIME";
			} else if (cb->name == kViewConstants && var->name == kCameraViewProjection && component >= 12 &&
					component < 16) {
				lanes[c] = clip_w_lane(component - 12);
			} else if (cb->name == kViewConstants && var->name == kTransparentFade && component < 3) {
				if (viewmodel_) {
					// SOURCE: notes R22-EN-fxmesh C2 and checker 21: the 1p foreground transparent state keeps the
					// constant default fade (0, 0.1, 0), whose clamp 0 evaluates to no camera-distance fade.
					lanes[c] = component == 0 ? "0.0" : (component == 1 ? "0.1" : "0.0");
				} else {
					lanes[c] = std::string(kTransparentFadeGlobal) + "." + kLanes[component];
					fade_ = true;
				}
			} else {
				return refuse("vertex program reads " + cb->name + "." + var->name);
			}
		}
		return "\tvec4 cb" + std::to_string(p_cb) + "_" + std::to_string(p_reg) + " = vec4(" + lanes[0] + ", " +
				lanes[1] + ", " + lanes[2] + ", " + lanes[3] + ");\n";
	}

	dxbc::Program vs_;
	uint32_t source_temps_ = 0;
	std::span<const VertexInputLanes> lanes_;
	std::set<uint64_t> wanted_;
	std::map<uint64_t, int64_t> symbols_;
	std::map<size_t, std::optional<int64_t>> rows_;
	std::map<size_t, uint32_t> instance_rows_;
	int64_t world_base_ = 0;
	std::vector<bool> needed_;
	std::vector<bool> removed_;
	std::map<uint32_t, uint8_t> inputs_;
	std::map<uint64_t, uint8_t> constants_;
	mutable bool fade_ = false;
	bool edge_ = false;
	bool viewmodel_ = false;
	bool uv_offset_ = false;
};

bool two_channel(uint32_t p_format) {
	return p_format == kDxgiR32G32Float || p_format == kDxgiR16G16Float || p_format == kDxgiR16G16Unorm ||
			p_format == kDxgiR16G16Snorm;
}

bool colour_channel(uint32_t p_format) {
	return p_format == kDxgiR8G8B8A8Unorm || p_format == kDxgiB8G8R8A8Unorm;
}

// SOURCE: notes R22-EN-fxmesh F3 and its checker 18: opcode 77 is a two-destination sin/cos (destination 0 sin,
// destination 1 cos, a null operand allowed) over one shared source, cosine before sine when destination 0 aliases it.
dxbc::Program split_sincos(const dxbc::Program &p_program) {
	dxbc::Program out = p_program;
	out.code.clear();
	for (const Instruction &ins : p_program.code) {
		if (ins.opcode != kSincos || ins.operands.size() != 3) {
			out.code.push_back(ins);
			continue;
		}
		const Operand &source = ins.operands[2];
		const bool sin = !ins.operands[0].is(OperandType::Null);
		const bool cos = !ins.operands[1].is(OperandType::Null);
		const bool clobbers = sin && cos && source.is(OperandType::Temp) && ins.operands[0].is(OperandType::Temp) &&
				ins.operands[0].index[0] == source.index[0];
		if (clobbers) {
			// WHY: both results read the old source, so the cosine into its own register must run before the sine
			// overwrites the source register.
			for (const size_t d : { size_t(1), size_t(0) }) {
				if (!(d == 0 ? sin : cos)) {
					continue;
				}
				Instruction part = ins;
				part.opcode = d == 0 ? kSin : kCos;
				part.operands = { ins.operands[d], source };
				out.code.push_back(std::move(part));
			}
			continue;
		}
		for (size_t d = 0; d < 2; ++d) {
			if (!(d == 0 ? sin : cos)) {
				continue;
			}
			Instruction part = ins;
			part.opcode = d == 0 ? kSin : kCos;
			part.operands = { ins.operands[d], source };
			out.code.push_back(std::move(part));
		}
	}
	return out;
}

class Translator {
public:
	Translator(const ProgramRequest &p_request, bool p_gloss) :
			request_(p_request), ps_(split_sincos(*p_request.pixel)),
			gloss_(p_gloss && p_request.target == ProgramTarget::Deferred) {
		for (const dxbc::Binding &b : ps_.bindings) {
			if (b.type == uint32_t(dxbc::BindingType::Texture) && b.dimension == dxbc::kDimensionTextureCube) {
				emitter_.cubes.insert(b.bind_point);
			}
			if (b.type == uint32_t(dxbc::BindingType::Texture) && b.dimension == dxbc::kDimensionTexture2DArray) {
				emitter_.arrays.insert(b.bind_point);
			}
			// SOURCE: notes R17-EN-forward-params "Per object": a light-mapped forward draw binds the light-map
			// database's chroma, luma, direction and sky-visibility textures as the G-buffer draws do.
			if (request_.transparent_list && b.type == uint32_t(dxbc::BindingType::Texture)) {
				for (const auto &[binding, global] : kLightMapBindings) {
					if (b.name == binding) {
						emitter_.globals[b.bind_point] = std::string(global);
					}
				}
			}
			// SOURCE: notes R17-EN-forward-params P5 and checker C7: the forward draws of a view bind the renderer's
			// sky envmap, one texture for the view.
			if (request_.transparent_list && b.type == uint32_t(dxbc::BindingType::Texture) &&
					b.dimension == dxbc::kDimensionTextureCube && b.name == kSkyEnvmapBinding) {
				emitter_.globals[b.bind_point] = std::string(kSkyEnvmapGlobal);
				if (request_.sky_envmap_srgb_views) {
					emitter_.srgb_globals[b.bind_point] = { std::string(kSkyEnvmapSrgbGlobal),
						std::string(kSkyEnvmapSrgbWeightGlobal) };
				}
			}
		}
		emitter_.sampler_global = request_.sampler_global;
	}

	core::Result<TranslatedProgram> run() {
		const core::Status sliced = slice();
		if (walked_ && request_.analysis != nullptr) {
			analyse(*request_.analysis);
		}
		BF3_TRY(sliced);
		trace_coordinates();
		std::string body;
		for (size_t i = 0; i < ps_.code.size(); ++i) {
			if (!needed_[i]) {
				continue;
			}
			core::Result<std::string> line = emitter_.statement(ps_.code[i]);
			if (!line) {
				return line.error();
			}
			body += "\t" + *line + "\n";
			++out_.instructions;
		}
		std::string head;
		for (uint32_t reg : textures_) {
			const bool srgb = request_.srgb && request_.srgb(reg);
			const bool cube = emitter_.cubes.count(reg) != 0;
			const bool array = emitter_.arrays.count(reg) != 0;
			const std::string named = request_.sampler_global ? request_.sampler_global(reg) : std::string();
			if (!named.empty()) {
				head += std::string("global uniform ") + (cube ? "samplerCube " : "sampler2D ") + named +
						(srgb ? " : source_color," : " :") +
						(cube ? " filter_linear_mipmap;\n" : " filter_linear_mipmap_anisotropic, repeat_enable;\n");
				continue;
			}
			head += std::string(cube ? "uniform samplerCube t" : array ? "uniform sampler2DArray t" : "uniform sampler2D t") +
					std::to_string(reg) + (srgb ? " : source_color," : " :") +
					(cube ? " filter_linear_mipmap;\n" : " filter_linear_mipmap_anisotropic, repeat_enable;\n");
			out_.textures.push_back(reg);
			if (cube) {
				out_.cubes.push_back(reg);
			}
			if (array) {
				out_.arrays.push_back(reg);
			}
		}
		if (request_.uv_offset) {
			// INFERRED: track materials get a per-material uv_offset uniform that shifts their texture coordinates.
			// Settle: the retail track shader's UV channel, scroll axis and uniform binding.
			head += "uniform vec2 uv_offset = vec2(0.0);\n";
		}
		if (depth_) {
			head += "uniform sampler2D depth_tex : hint_depth_texture, filter_nearest;\n";
		}
		std::set<std::string> globals;
		for (const auto &[reg, global] : emitter_.globals) {
			if (!globals.insert(global).second) {
				continue;
			}
			if (emitter_.cubes.count(reg) == 0) {
				head += "global uniform sampler2D " + global + " : filter_linear, repeat_disable;\n";
				continue;
			}
			head += "global uniform samplerCube " + global + " : filter_linear_mipmap;\n";
			const auto view = emitter_.srgb_globals.find(reg);
			if (view != emitter_.srgb_globals.end()) {
				head += "global uniform samplerCube " + view->second.first +
						" : source_color, filter_linear_mipmap;\n" + "global uniform float " + view->second.second +
						";\n";
			}
		}
		std::string locals;
		for (const auto &[reg, lanes] : inputs_) {
			std::string l = "\tvec4 v" + std::to_string(reg) + " = vec4(";
			for (uint8_t c = 0; c < 4; ++c) {
				core::Result<std::string> e =
						((lanes >> c) & 1u) ? input_lane(reg, c) : core::Result<std::string>(std::string("0.0"));
				if (!e) {
					return e.error();
				}
				l += (c == 0 ? "" : ", ") + *e;
			}
			locals += l + ");\n";
		}
		for (const auto &[key, lanes] : constants_) {
			core::Result<std::string> l = constant_local(uint32_t(key >> 32), uint32_t(key & 0xFFFFFFFFu), lanes, head);
			if (!l) {
				return l.error();
			}
			locals += *l;
		}
		if (pages_) {
			head += terrain_page_sampling();
			out_.terrain_pages = true;
		}
		for (uint32_t r = 0; r < ps_.temps; ++r) {
			locals += "\tvec4 r" + std::to_string(r) + " = vec4(0.0);\n";
		}
		for (uint32_t o : outputs_used_) {
			locals += "\tvec4 o" + std::to_string(o) + " = vec4(0.0);\n";
		}
		core::Result<std::string> vertex = vertex_stage();
		if (!vertex) {
			return vertex.error();
		}
		const std::string receiver_decls = placed_decal() ? "//BF3_DECAL_RECEIVER_DECLS\n" : std::string();
		const std::string receiver_fragment = placed_decal()
				? "//BF3_DECAL_RECEIVER_FRAGMENT_BEGIN\n"
				  "\tfloat decal_receiver_smoothness = clamp(decal_receiver_fallback_smoothness, 0.0, 1.0);\n"
				  "\tfloat decal_receiver_specular = max(decal_receiver_fallback_specular, 0.0);\n"
				  "\tvec3 decal_receiver_albedo = decal_receiver_fallback_albedo;\n"
				  "//BF3_DECAL_RECEIVER_FRAGMENT_END\n"
				: std::string();
		out_.code = header() + receiver_decls + head + common_uniforms() + *vertex + "void fragment() {\n" +
				(face_blind() ? std::string(kFaceBlindNormal) : std::string()) +
				(request_.page_hidden ? terrain_page_hidden() : std::string()) +
				(lit() ? light_pass_cloud() : std::string()) + receiver_fragment + locals + body + tail() +
				(lit() ? light_pass_hemisphere() : std::string()) +
				(lit() && (request_.target != ProgramTarget::DeferredDecal || terrain_decal_target3() ||
						 request_.decal_surface_light)
						? light_pass_envmap_no_sun()
						: std::string()) +
				"}\n" +
				(lit() ? light_pass_code(request_.target != ProgramTarget::DeferredDecal || terrain_decal_target3() ||
					request_.decal_surface_light) : std::string());
		if (request_.uv_offset) {
			const std::string from = "(normal_uv == 1 ? UV2 : UV) * normal_scale";
			const std::string to = "((normal_uv == 1 ? UV2 : UV) * normal_scale + uv_offset)";
			for (size_t at = out_.code.find(from); at != std::string::npos; at = out_.code.find(from, at + to.size())) {
				out_.code.replace(at, from.size(), to);
			}
		}
		out_.gloss = gloss_;
		out_.emissive = emissive();
		out_.translucent = translucent_;
		out_.lighting_model_id = request_.pixel != nullptr ? pixel_lighting_model_id(*request_.pixel) : 0.0f;
		out_.subsurface = lighting_model_is_subsurface(out_.lighting_model_id);
		out_.probe = probe_;
		return out_;
	}

private:
	core::Status slice() {
		std::set<uint64_t> live;
		if ((request_.target == ProgramTarget::Deferred || request_.target == ProgramTarget::DeferredDecal) &&
				!emissive()) {
			bool albedo = false;
			for (const dxbc::SignatureElement &e : ps_.outputs) {
				albedo = albedo || (e.reg == kGbufferAlbedo && e.name == "SV_Target");
			}
			if (!albedo) {
				return refuse("no albedo target o1");
			}
			const uint8_t lanes = request_.target == ProgramTarget::DeferredDecal ? 4 : 3;
			for (uint8_t c = 0; c < lanes; ++c) {
				live.insert(lane_key(uint8_t(OperandType::Output), kGbufferAlbedo, c));
			}
			outputs_used_.insert(kGbufferAlbedo);
			const bool atlas = std::any_of(ps_.bindings.begin(), ps_.bindings.end(), [](const dxbc::Binding &p_b) {
				return p_b.type == uint32_t(dxbc::BindingType::Texture) && terrain_page_atlas(p_b.name) >= 0;
			});
			const bool normal =
					std::any_of(ps_.outputs.begin(), ps_.outputs.end(), [](const dxbc::SignatureElement &p_e) {
						return p_e.reg == kGbufferNormal && p_e.name == "SV_Target";
					});
			if (atlas && normal) {
				page_normal_ = true;
				for (uint8_t c = 0; c < 3; ++c) {
					live.insert(lane_key(uint8_t(OperandType::Output), kGbufferNormal, c));
				}
				outputs_used_.insert(kGbufferNormal);
			}
			for (const dxbc::SignatureElement &e : ps_.outputs) {
				if (request_.target == ProgramTarget::DeferredDecal && e.reg == kGbufferNormal &&
						e.name == "SV_Target") {
					for (uint8_t c = 0; c < 4; ++c) {
						live.insert(lane_key(uint8_t(OperandType::Output), kGbufferNormal, c));
					}
					outputs_used_.insert(kGbufferNormal);
				}
			}
			if (gloss_) {
				live.insert(lane_key(uint8_t(OperandType::Output), kGbufferAlbedo, kGlossLane));
			}
			if (gloss_ && normal) {
				live.insert(lane_key(uint8_t(OperandType::Output), kGbufferNormal, kGlossLane));
				outputs_used_.insert(kGbufferNormal);
			}
			// SOURCE: notes R12-VG-leaf L1 and its checker: a simple surface writes two targets, T in target 0's alpha.
			// SOURCE: notes R15-VG-gbuf3 F2 and its checker: the fixup draws into targets 2 and 3, so that T becomes
			// the light pass's translucency (R12-VG-leaf L2).
			const bool two_targets =
					std::none_of(ps_.outputs.begin(), ps_.outputs.end(), [](const dxbc::SignatureElement &p_e) {
						return p_e.name == "SV_Target" && p_e.reg != kGbufferNormal && p_e.reg != kGbufferAlbedo;
					});
			// SOURCE: notes R13-VG-leaf-probe P4: the fixup gives every stencil-1 pixel the global probe at its normal.
			probe_ = request_.target == ProgramTarget::Deferred && request_.translucent && normal && two_targets;
			if (request_.target == ProgramTarget::Deferred && request_.translucent && normal && two_targets &&
					!page_normal_) {
				translucent_ = true;
				live.insert(lane_key(uint8_t(OperandType::Output), kGbufferNormal, kGlossLane));
				outputs_used_.insert(kGbufferNormal);
			}
		} else {
			for (uint8_t c = 0; c < 4; ++c) {
				live.insert(lane_key(uint8_t(OperandType::Output), 0, c));
			}
			outputs_used_.insert(0);
		}
		needed_.assign(ps_.code.size(), false);
		struct Branch {
			std::set<uint64_t> after;
			std::optional<std::set<uint64_t>> else_live;
			size_t else_at = SIZE_MAX;
			size_t endif_at = 0;
		};
		std::vector<Branch> branches;
		for (size_t i = ps_.code.size(); i-- > 0;) {
			const Instruction &ins = ps_.code[i];
			if (ins.is(Op::Ret)) {
				if (i + 1 != ps_.code.size()) {
					return refuse("early ret");
				}
				continue;
			}
			if (ins.is(Op::EndIf)) {
				branches.push_back({ live, std::nullopt, SIZE_MAX, i });
				continue;
			}
			if (ins.is(Op::Else)) {
				if (branches.empty() || branches.back().else_live) {
					return refuse("else outside if");
				}
				branches.back().else_live = std::move(live);
				branches.back().else_at = i;
				live = branches.back().after;
				continue;
			}
			if (ins.is(Op::If)) {
				if (branches.empty() || ins.operands.size() != 1) {
					return refuse("if without endif");
				}
				Branch b = std::move(branches.back());
				branches.pop_back();
				const std::set<uint64_t> &other = b.else_live ? *b.else_live : b.after;
				live.insert(other.begin(), other.end());
				if (std::any_of(needed_.begin() + ptrdiff_t(i) + 1, needed_.begin() + ptrdiff_t(b.endif_at),
							[](bool p_needed) { return p_needed; })) {
					needed_[i] = needed_[b.endif_at] = true;
					if (b.else_at != SIZE_MAX) {
						needed_[b.else_at] = true;
					}
					note_read(ins.operands[0], ins.operands[0].lane(0), live);
				}
				continue;
			}
			if (ins.is(Op::Discard)) {
				needed_[i] = true;
				note_read(ins.operands[0], ins.operands[0].lane(0), live);
				continue;
			}
			const bool known = componentwise(ins.opcode) || dot_width(ins.opcode) > 0 || sampling(ins.opcode);
			if (!known) {
				defer("instruction " + dxbc::format_instruction(ins));
			}
			if (ins.operands.empty()) {
				if (!known) {
					continue;
				}
				return refuse("instruction without operands");
			}
			const Operand &d = ins.operands[0];
			if (!d.is(OperandType::Temp) && !d.is(OperandType::Output)) {
				if (!known) {
					continue;
				}
				return refuse("destination " + dxbc::format_instruction(ins));
			}
			bool any = false;
			std::vector<uint8_t> written;
			for (uint8_t c = 0; c < 4; ++c) {
				if (((d.mask >> c) & 1u) == 0) {
					continue;
				}
				const auto it = live.find(lane_key(d.type, d.index[0], c));
				if (it != live.end()) {
					any = true;
					live.erase(it);
					written.push_back(c);
				}
			}
			if (!any) {
				continue;
			}
			needed_[i] = true;
			if (d.is(OperandType::Output)) {
				outputs_used_.insert(d.index[0]);
			}
			if (!known) {
				for (size_t s = 1; s < ins.operands.size(); ++s) {
					for (uint8_t l = 0; l < 4; ++l) {
						note_read(ins.operands[s], ins.operands[s].lane(l), live);
					}
				}
				continue;
			}
			for (uint8_t c : written) {
				for (const Read &r : reads_for(ins, c, coordinate_lanes(ins))) {
					note_read(ins.operands[r.operand], r.lane, live);
				}
			}
			if (sampling(ins.opcode)) {
				note_texture(ins.operands[2]);
			}
		}
		if (!branches.empty()) {
			return refuse("endif without if");
		}
		walked_ = true;
		for (uint64_t key : live) {
			const uint8_t type = uint8_t(key >> 40);
			if (type != uint8_t(OperandType::Output)) {
				defer("reads a value no instruction writes");
			}
		}
		return pending_.empty() ? core::Status::success() : core::Status(refuse(pending_));
	}

	uint8_t coordinate_lanes(const Instruction &p_ins) const {
		return sampling(p_ins.opcode) && p_ins.operands.size() > 2 && p_ins.operands[2].is(OperandType::Resource) &&
						(emitter_.cubes.count(p_ins.operands[2].index[0]) != 0 ||
								emitter_.arrays.count(p_ins.operands[2].index[0]) != 0)
				? 3
				: 2;
	}

	void defer(const std::string &p_why) {
		if (pending_.empty()) {
			pending_ = p_why;
		}
	}

	void analyse(ProgramAnalysis &r_out) const {
		std::map<uint64_t, uint32_t> origin;
		std::set<uint32_t> vector_use, scalar_use;
		int depth = 0;
		for (size_t i = 0; i < ps_.code.size(); ++i) {
			if (!needed_[i]) {
				continue;
			}
			const Instruction &ins = ps_.code[i];
			depth += ins.is(Op::If) ? 1 : ins.is(Op::EndIf) ? -1 : 0;
			const bool tests = ins.is(Op::Discard) || ins.is(Op::If);
			const Operand *d = ins.operands.empty() || tests ? nullptr : &ins.operands[0];
			std::vector<uint8_t> lanes;
			for (uint8_t c = 0; c < 4; ++c) {
				if (d != nullptr && ((d->mask >> c) & 1u) != 0) {
					lanes.push_back(c);
				}
			}
			if (tests) {
				lanes.push_back(0);
			}
			for (size_t s = tests ? 0 : 1; s < ins.operands.size(); ++s) {
				const Operand &op = ins.operands[s];
				if (!op.is(OperandType::Temp)) {
					continue;
				}
				std::map<uint32_t, std::set<uint8_t>> read;
				const uint8_t width = dot_width(ins.opcode);
				const auto note = [&](uint8_t p_lane) {
					const auto o = origin.find(lane_key(op.type, op.index[0], p_lane));
					if (o != origin.end()) {
						read[o->second].insert(p_lane);
					}
				};
				if (width > 0) {
					for (uint8_t l = 0; l < width; ++l) {
						note(op.lane(l));
					}
				} else if (!componentwise(ins.opcode) && !sampling(ins.opcode) && !tests) {
					for (uint8_t l = 0; l < 4; ++l) {
						note(op.lane(l));
					}
				} else {
					for (uint8_t c : lanes) {
						note(op.lane(c));
					}
				}
				for (const auto &[texture, used] : read) {
					(used.size() > 1 || (width > 0 && op.lane(0) != op.lane(width - 1)) ? vector_use : scalar_use)
							.insert(texture);
				}
			}
			if (d == nullptr || !d->is(OperandType::Temp)) {
				continue;
			}
			for (uint8_t c : lanes) {
				const uint64_t key = lane_key(d->type, d->index[0], c);
				if (sampling(ins.opcode) && ins.operands[2].is(OperandType::Resource)) {
					origin[key] = ins.operands[2].index[0];
				} else if (depth == 0) {
					origin.erase(key);
				}
			}
		}
		r_out.sliced = true;
		r_out.textures = textures_;
		r_out.mask_only.clear();
		for (uint32_t t : scalar_use) {
			if (vector_use.count(t) == 0) {
				r_out.mask_only.push_back(t);
			}
		}
	}

	void trace_coordinates() {
		std::map<uint64_t, std::set<uint64_t>> deps;
		const auto lane_deps = [&](const Operand &p_op, uint8_t p_lane) {
			std::set<uint64_t> out;
			if (p_op.is(OperandType::Input)) {
				out.insert(lane_key(p_op.type, p_op.index[0], p_lane));
			} else if (p_op.is(OperandType::Temp)) {
				const auto found = deps.find(lane_key(p_op.type, p_op.index[0], p_lane));
				if (found != deps.end()) {
					out = found->second;
				}
			}
			return out;
		};
		int depth = 0;
		for (const Instruction &ins : ps_.code) {
			depth += ins.is(Op::If) ? 1 : ins.is(Op::EndIf) ? -1 : 0;
			if (ins.operands.empty() || ins.is(Op::If)) {
				continue;
			}
			if (sampling(ins.opcode) && request_.texture_usage && ins.operands.size() > 2 &&
					ins.operands[2].is(OperandType::Resource) && coordinate_lanes(ins) == 2) {
				const uint32_t usage = request_.texture_usage(ins.operands[2].index[0]);
				for (uint8_t l = 0; l < 2; ++l) {
					for (uint64_t input : lane_deps(ins.operands[1], ins.operands[1].lane(l))) {
						if (usage != 0) {
							input_usage_[input].insert(usage);
						}
					}
				}
			}
			const Operand &d = ins.operands[0];
			if (!d.is(OperandType::Temp)) {
				continue;
			}
			for (uint8_t c = 0; c < 4; ++c) {
				if (((d.mask >> c) & 1u) == 0) {
					continue;
				}
				std::set<uint64_t> merged;
				for (const Read &r : reads_for(ins, c, coordinate_lanes(ins))) {
					const std::set<uint64_t> from = lane_deps(ins.operands[r.operand], r.lane);
					merged.insert(from.begin(), from.end());
				}
				std::set<uint64_t> &into = deps[lane_key(d.type, d.index[0], c)];
				if (depth > 0) {
					into.insert(merged.begin(), merged.end());
				} else {
					into = std::move(merged);
				}
			}
		}
	}

	void note_read(const Operand &p_op, uint8_t p_lane, std::set<uint64_t> &r_live) {
		if (p_op.is(OperandType::Temp) || p_op.is(OperandType::Output)) {
			r_live.insert(lane_key(p_op.type, p_op.index[0], p_lane));
		} else if (p_op.is(OperandType::Input)) {
			inputs_[p_op.index[0]] |= uint8_t(1u << p_lane);
		} else if (p_op.is(OperandType::ConstantBuffer) && p_op.dims == 2) {
			constants_[uint64_t(p_op.index[0]) << 32 | p_op.index[1]] |= uint8_t(1u << p_lane);
		}
	}

	void note_texture(const Operand &p_resource) {
		if (!p_resource.is(OperandType::Resource)) {
			defer("sample without a resource");
			return;
		}
		const uint32_t reg = p_resource.index[0];
		const dxbc::Binding *b = ps_.binding(dxbc::BindingType::Texture, reg);
		if (b != nullptr && b->name == kDepthTexture) {
			depth_ = true;
			emitter_.depth_register = reg;
			return;
		}
		if (const int32_t atlas = b != nullptr ? terrain_page_atlas(b->name) : -1; atlas >= 0) {
			pages_ = true;
			emitter_.functions[reg] = terrain_page_function(atlas);
			return;
		}
		if (emitter_.globals.count(reg) != 0) {
			return;
		}
		if (std::find(request_.bound_textures.begin(), request_.bound_textures.end(), reg) ==
				request_.bound_textures.end()) {
			defer("texture t" + std::to_string(reg) + (b != nullptr ? " (" + b->name + ")" : std::string()) +
					" is not a material texture");
			return;
		}
		if (std::find(textures_.begin(), textures_.end(), reg) == textures_.end()) {
			textures_.push_back(reg);
			std::sort(textures_.begin(), textures_.end());
		}
	}

	core::Result<std::string> input_lane(uint32_t p_reg, uint8_t p_lane) {
		const dxbc::SignatureElement *element = nullptr;
		for (const dxbc::SignatureElement &e : ps_.inputs) {
			if (e.reg == p_reg && ((e.mask >> p_lane) & 1u) != 0) {
				element = &e;
			}
		}
		const std::string where = "interpolant v" + std::to_string(p_reg) + "." + kLanes[p_lane];
		if (element == nullptr) {
			return refuse(where + " is not declared");
		}
		if (element->system_value == kSystemPosition) {
			static const char *kFrag[] = { "FRAGCOORD.x", "FRAGCOORD.y", "FRAGCOORD.z", "(1.0 / FRAGCOORD.w)" };
			return std::string(kFrag[p_lane]);
		}
		if (request_.vertex == nullptr) {
			return refuse(where + " without a vertex program");
		}
		const dxbc::SignatureElement *out = nullptr;
		for (const dxbc::SignatureElement &e : request_.vertex->outputs) {
			if (e.name == element->name && e.semantic_index == element->semantic_index) {
				out = &e;
			}
		}
		if (out == nullptr) {
			return refuse(where + " has no vertex output");
		}
		if (!origins_) {
			origins_.emplace(*request_.vertex);
		}
		const Origin o = origins_->output(out->reg, p_lane);
		if (o.kind == Origin::Kind::Clip) {
			clip_ = true;
			return std::string("clip_pos.") + kLanes[o.lane];
		}
		if (o.kind != Origin::Kind::Element || o.element >= request_.vertex_formats.size()) {
			return computed_lane(out->reg, p_lane);
		}
		const uint32_t format = request_.vertex_formats[o.element];
		std::string attribute;
		const auto usage = input_usage_.find(lane_key(uint8_t(OperandType::Input), p_reg, p_lane));
		const bool four = format == kDxgiR16G16B16A16Float || format == kDxgiR32G32B32A32Float;
		// INFERRED: an interpolant's UV set is its texture's database vertex usage, else the order of the two-channel elements
		// (first UV, second UV2). Settle: every element's declared usage read.
		if ((two_channel(format) || (four && o.element > 0)) && usage != input_usage_.end() &&
				usage->second.size() == 1) {
			const uint32_t set = *usage->second.begin();
			if (set != kUsageTexCoord0 && set != kUsageTexCoord1) {
				return refuse(where + " samples with vertex usage " + std::to_string(set));
			}
			attribute = std::string(set == kUsageTexCoord0 ? "UV." : "UV2.") + kLanes[o.lane & 1u];
		} else if (two_channel(format) && o.lane < 2) {
			size_t rank = 0;
			for (uint32_t e = 0; e < o.element; ++e) {
				rank += two_channel(request_.vertex_formats[e]) ? 1 : 0;
			}
			if (rank > 1) {
				return refuse(where + " reads a third texture coordinate set");
			}
			attribute = std::string(rank == 0 ? "UV." : "UV2.") + kLanes[o.lane];
		} else if (colour_channel(format)) {
			static const char kBgra[] = "zyxw";
			attribute = std::string("COLOR.") + (format == kDxgiB8G8R8A8Unorm ? kBgra[o.lane] : kLanes[o.lane]);
		} else {
			return computed_lane(out->reg, p_lane);
		}
		const std::optional<std::string> scale = float_text(o.scale), offset = float_text(o.offset);
		if (!scale || !offset) {
			return refuse(where + " has a non-finite scale");
		}
		std::string uv = "(" + attribute + " * " + *scale + " + " + *offset;
		if (request_.uv_offset && (attribute.find("UV.") == 0 || attribute.find("UV2.") == 0)) {
			uv += " + uv_offset.";
			uv += kLanes[o.lane & 1u];
		}
		return uv + ")";
	}

	std::string computed_lane(uint32_t p_reg, uint8_t p_lane) {
		if (!stage_) {
			stage_.emplace(*request_.vertex, request_.vertex_lanes, request_.edge_decoration, request_.viewmodel,
					request_.uv_offset);
		}
		return stage_->lane(p_reg, p_lane);
	}

	core::Result<std::string> constant_local(uint32_t p_cb, uint32_t p_reg, uint8_t p_lanes, std::string &r_head) {
		const dxbc::ConstantBuffer *cb = ps_.constant_buffer(p_cb);
		if (cb == nullptr) {
			return refuse("constant buffer cb" + std::to_string(p_cb) + " is not described");
		}
		std::array<std::string, 4> lanes{ "0.0", "0.0", "0.0", "0.0" };
		ProgramConstant external;
		external.uniform = "x" + std::to_string(p_cb) + "_" + std::to_string(p_reg);
		bool uses_external = false;
		for (uint8_t c = 0; c < 4; ++c) {
			if (((p_lanes >> c) & 1u) == 0) {
				continue;
			}
			const uint32_t at = p_reg * 16 + c * 4;
			const dxbc::Variable *var = nullptr;
			for (const dxbc::Variable &v : cb->variables) {
				if (at >= v.offset && at < v.offset + v.size) {
					var = &v;
				}
			}
			if (var == nullptr) {
				return refuse(cb->name + " offset " + std::to_string(at) + " is no variable");
			}
			const uint8_t component = uint8_t((at - var->offset) / 4);
			if (var->name == kTerrainPageUv && component < 4) {
				pages_ = true;
				lanes[c] = std::string(kTerrainPageUvUniform) + "." + kLanes[component];
				continue;
			}
			if (var->name.rfind(kExternalPrefix, 0) == 0) {
				if (component >= 4) {
					return refuse(var->name + " is wider than a vector");
				}
				const std::string name = var->name.substr(std::strlen(kExternalPrefix));
				const std::string global = request_.external_global ? request_.external_global(name) : std::string();
				if (!global.empty()) {
					if (global_external_.insert(global).second) {
						r_head += "global uniform vec4 " + global + ";\n";
					}
					lanes[c] = global + "." + kLanes[c];
					continue;
				}
				external.lanes[c] = ProgramConstantLane{ name, component };
				lanes[c] = external.uniform + "." + kLanes[c];
				uses_external = true;
				continue;
			}
			if (request_.transparent_list && cb->name == kGlobals && component < 4) {
				if (std::optional<std::string> lane = transparent_list_lane(var->name, component, r_head)) {
					lanes[c] = std::move(*lane);
					continue;
				}
			}
			if (cb->name == kGlobals && component < 4 &&
					std::find(request_.engine_globals.begin(), request_.engine_globals.end(), var->name) !=
							request_.engine_globals.end()) {
				const std::string global = request_.engine_global ? request_.engine_global(var->name) : std::string();
				if (!global.empty()) {
					if (global_engine_.insert(global).second) {
						r_head += "global uniform float " + global + ";\n";
					}
					lanes[c] = "(vec4(" + global + ", 0.0, 0.0, 0.0)." + kLanes[c] + ")";
					continue;
				}
				external.lanes[c] = ProgramConstantLane{ var->name, component, true };
				lanes[c] = external.uniform + "." + kLanes[c];
				uses_external = true;
				continue;
			}
			if (cb->name != kViewConstants) {
				return refuse(cb->name + "." + var->name);
			}
			core::Result<std::string> view = view_constant(var->name, component);
			if (!view) {
				return view.error();
			}
			lanes[c] = *view;
		}
		if (uses_external) {
			r_head += "uniform vec4 " + external.uniform + ";\n";
			out_.constants.push_back(std::move(external));
		}
		return "\tvec4 cb" + std::to_string(p_cb) + "_" + std::to_string(p_reg) + " = vec4(" + lanes[0] + ", " +
				lanes[1] + ", " + lanes[2] + ", " + lanes[3] + ");\n";
	}

	// SOURCE: notes R17-EN-forward-params P3 and checker C3: the forward block's top and bottom are the light pass's,
	// zeroed by the same Enlighten test.
	// INFERRED: its hemisphere direction is the light pass's (R5-VG1 rule 4). Settle: notes R17-EN-forward-params C9.
	// WHY: the light pass's globals differ only by SkyVisibilityEnvmapScalingEnable, which no data sets.
	// SOURCE: notes R15-EN-vertex-sh V2: a non-instanced draw reads its object's probe record from draw constants.
	std::optional<std::string> transparent_list_lane(
			const std::string &p_name, uint8_t p_component, std::string &r_head) {
		static constexpr std::array<std::pair<std::string_view, std::string_view>, 3> kHemisphere{ {
				{ "outdoorLightHemisphereDir", kHemisphereDirectionGlobal },
				{ "outdoorLightTopColor", kHemisphereTopGlobal },
				{ "outdoorLightBottomColor", kHemisphereBottomGlobal },
		} };
		const auto declare = [&](std::string_view p_line) {
			if (declared_.insert(std::string(p_line)).second) {
				r_head += std::string(p_line) + "\n";
			}
		};
		// WHY: Godot indexes an instance's uniforms by declaration order, and surface_light_head puts the O row before
		// the light-map rows; a mesh mixing both shader kinds needs one row order for the shared names.
		const auto declare_rows = [&]() {
			for (std::string_view row : { kObjectProbeInstance[0], kObjectProbeInstance[1], kObjectProbeInstance[2] }) {
				declare("instance uniform vec4 " + std::string(row) + ";");
			}
			// WHY: an object without a probe record draws the None variant, zero radiance at visibility 1 (notes
			// R17-EN-forward-programs F3), which these rows give the probe variant.
			declare("instance uniform vec4 " + std::string(kObjectProbeVisibilityInstance) +
					" = vec4(0.0, 0.0, 0.0, 1.0);");
			for (std::string_view row : { kLightMapUvInstance, kLightMapOffsetInstance }) {
				declare("instance uniform vec4 " + std::string(row) + ";");
			}
		};
		if (p_name == "lightMapUvTransform" || p_name == "lightMapUvTranslation") {
			const std::string instance(p_name == "lightMapUvTransform" ? kLightMapUvInstance : kLightMapOffsetInstance);
			declare_rows();
			return p_name == "lightMapUvTransform" || p_component < 2 ? instance + "." + kLanes[p_component]
																	  : std::string("0.0");
		}
		static constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kProbe{ {
				{ "lightProbeShR", kObjectProbeInstance[0] },
				{ "lightProbeShG", kObjectProbeInstance[1] },
				{ "lightProbeShB", kObjectProbeInstance[2] },
				{ "lightProbeShO", kObjectProbeVisibilityInstance },
		} };
		for (const auto &[name, global] : kHemisphere) {
			if (p_name == name) {
				declare("global uniform vec3 " + std::string(global) + ";");
				return p_component < 3 ? std::string(global) + "." + kLanes[p_component] : std::string("0.0");
			}
		}
		for (const auto &[name, global] : kOutdoorBlockGlobals) {
			if (p_name == name) {
				declare("global uniform vec4 " + std::string(global) + ";");
				return std::string(global) + "." + kLanes[p_component];
			}
		}
		for (const auto &[name, instance] : kProbe) {
			if (p_name != name) {
				continue;
			}
			declare_rows();
			return std::string(instance) + "." + kLanes[p_component];
		}
		return std::nullopt;
	}

	core::Result<std::string> view_constant(const std::string &p_name, uint8_t p_component) {
		if (p_name == "time" && p_component == 0) {
			return std::string("TIME");
		}
		if (p_name == "cameraPos" && p_component < 3) {
			return std::string("CAMERA_POSITION_WORLD.") + kLanes[p_component];
		}
		if (p_name == "screenSize") {
			static const char *kScreen[] = { "VIEWPORT_SIZE.x", "VIEWPORT_SIZE.y", "(1.0 / VIEWPORT_SIZE.x)",
				"(1.0 / VIEWPORT_SIZE.y)" };
			return std::string(kScreen[p_component & 3u]);
		}
		// INFERRED: viewportZMinMaxKzKw is (0, 1, -P[2][2], P[3][2]) of Godot's projection P. Settle: the engine's own values.
		if (p_name == "viewportZMinMaxKzKw") {
			static const char *kDepth[] = { "0.0", "1.0", "(-PROJECTION_MATRIX[2][2])", "PROJECTION_MATRIX[3][2]" };
			return std::string(kDepth[p_component & 3u]);
		}
		return refuse(std::string(kViewConstants) + "." + p_name);
	}

	// SOURCE: notes R17-MT-programs P6 and its checker: an emissive-only solution writes one target, unlit colour
	// drawn after the light pass with no G-buffer write.
	bool emissive() const { return request_.emissive && request_.target == ProgramTarget::Deferred; }

	std::string header() const {
		std::string code = "shader_type spatial;\nrender_mode ";
		if (emissive()) {
			// INFERRED: the emission pass draws opaque and writes depth. Settle: the worldMainOpaqueEmissive pass's
			// blend and depth states read (R17-MT-programs P6 does not state them).
			code += "blend_mix, depth_draw_opaque, unshaded";
		} else if (request_.target == ProgramTarget::Deferred) {
			code += "blend_mix, depth_draw_opaque, diffuse_burley, specular_schlick_ggx, " +
					std::string(kLightPassRenderMode);
		} else if (request_.target == ProgramTarget::DeferredDecal) {
			code += "blend_mix, depth_draw_never, diffuse_burley, specular_schlick_ggx, " +
					std::string(kLightPassRenderMode);
			code += request_.view_pull > 0.0f ? ", skip_vertex_transform" : "";
		} else {
			code += request_.blend == ProgramBlend::Add				? "blend_add"
					: request_.blend == ProgramBlend::Multiply		? "blend_mul"
					: request_.blend == ProgramBlend::Premultiplied ? "blend_premul_alpha"
																	: "blend_mix";
			code += ", depth_draw_never, unshaded";
			// INFERRED: with MultisampleCount 1 the fog is drawn before worldMainTransparent and no forward shader fogs
			// (notes R17-EN-forward-programs C13, inferred-strong). Settle: the settings' MultisampleCount read.
			code += request_.transparent_list ? ", fog_disabled" : "";
		}
		code += request_.double_sided ? ", cull_disabled;\n" : ", cull_back;\n";
		return code;
	}

	bool lit() const {
		return !emissive() &&
				(request_.target == ProgramTarget::Deferred || request_.target == ProgramTarget::DeferredDecal);
	}

	bool placed_decal() const {
		return request_.target == ProgramTarget::DeferredDecal && request_.decal_blend_mode != 255;
	}

	// SOURCE: notes R15-EN-surfaces S3 and checker C1: every full (four-target) mesh program has the probe variant
	// and the light-map-capable ones the light map too; simple surfaces take the fixup's global probe instead.
	bool full_surface() const {
		return lit() && request_.target == ProgramTarget::Deferred && !probe_ && !page_normal_;
	}

	// SOURCE: notes R15-EN-object-probe P9 and checker C13: the terrain module's mesh pass binds the global probe.
	// INFERRED: the terrain-atlas-normal programs that are not simple surfaces are that pass's scatter meshes.
	// Settle: the meshes the terrain module's pass draws, named (notes R15-EN-object-probe C13).
	bool page_surface() const { return lit() && request_.target == ProgramTarget::Deferred && !probe_ && page_normal_; }

	// SOURCE: the terrain's surface decal programs write SV_Target0 and SV_Target1 only, so the terrain's target 3
	// (notes R15-EN-surfaces S6) stays under them and is their pixels' whole ambient in the skyVis pass (S10).
	bool terrain_decal_target3() const {
		return request_.target == ProgramTarget::DeferredDecal && request_.decal_on_terrain &&
				std::none_of(ps_.outputs.begin(), ps_.outputs.end(), [](const dxbc::SignatureElement &p_e) {
					return p_e.name == "SV_Target" && p_e.reg != kGbufferNormal && p_e.reg != kGbufferAlbedo;
				});
	}

	// INFERRED: a simple-surface program that writes no target 0 leaves its alpha 0 for the fixup to copy.
	// Settle: the G-buffer clear value of target 0 read.
	std::string fixup_alpha() const {
		return outputs_used_.count(kGbufferNormal) != 0 ? "o" + std::to_string(kGbufferNormal) + ".w" : "0.0";
	}

	bool face_blind() const {
		return lit() && request_.target == ProgramTarget::Deferred && request_.double_sided && !page_normal_ &&
				std::none_of(ps_.inputs.begin(), ps_.inputs.end(),
						[](const dxbc::SignatureElement &p_e) { return p_e.name == "SV_IsFrontFace"; });
	}

	// STAND-IN: roughness 0.6 where a program's lanes do not slice. Settle: every G-buffer program's lanes translated.
	std::string common_uniforms() const {
		if (request_.target == ProgramTarget::DeferredDecal) {
			// STAND-IN: fallback receiver gloss and stored-squared albedo defaults for a decal without a translated
			// receiver program. Settle: each receiver material's gloss and albedo lanes bound for its decal.
			return light_pass_head() +
					(terrain_decal_target3() || request_.decal_surface_light
									? surface_light_head(placed_decal(), terrain_decal_target3())
									: std::string()) +
					(placed_decal() ? "uniform float decal_receiver_fallback_smoothness = 0.4;\n"
									  "uniform float decal_receiver_fallback_specular = 0.04;\n"
									  "uniform vec3 decal_receiver_fallback_albedo = vec3(0.3025);\n"
									  "uniform float decal_light_base = 0.0;\n"
									: std::string());
		}
		if (request_.target != ProgramTarget::Deferred || emissive()) {
			return std::string();
		}
		return light_pass_head() + (translucent_ ? light_pass_translucency_head() : std::string()) +
				(probe_ ? light_pass_probe_head() : std::string()) +
				(request_.edge_decoration ? edge_light_map_head()
										  : (full_surface() || page_surface() ? surface_light_head() : std::string())) +
				R"(uniform sampler2D normal_tex : hint_normal, filter_linear_mipmap_anisotropic, repeat_enable;
uniform bool has_normal = false;
uniform int normal_uv = 0;
uniform float normal_scale = 1.0;
uniform float roughness_value = 0.6;
)";
	}

	core::Result<std::string> vertex_stage() {
		std::string declarations, body;
		if (placed_decal()) {
			body += "\t//BF3_DECAL_RECEIVER_VERTEX\n";
			if (request_.decal_surface_light) {
				body += decal_surface_light_vertex();
			}
		}
		if (request_.edge_decoration) {
			body += "\tbf3_edge_uv = INSTANCE_CUSTOM;\n\tbf3_edge_weight = COLOR.r;\n";
		} else if (full_surface() || page_surface() ||
				(request_.target == ProgramTarget::DeferredDecal && request_.decal_surface_light &&
						!placed_decal())) {
			body += surface_light_vertex();
		}
		if (clip_) {
			declarations += "varying vec4 clip_pos;\n";
			body += "\tclip_pos = PROJECTION_MATRIX * (VIEW_MATRIX * (MODEL_MATRIX * vec4(VERTEX, 1.0)));\n";
		}
		if (stage_ && !stage_->empty()) {
			core::Result<std::string> computed = stage_->body();
			if (!computed) {
				return computed.error();
			}
			declarations += stage_->varyings();
			if (stage_->reads_fade()) {
				declarations += "global uniform vec3 " + std::string(kTransparentFadeGlobal) + ";\n";
			}
			body += *computed;
		}
		if (request_.target == ProgramTarget::DeferredDecal && request_.view_pull > 0.0f) {
			body += "\tVERTEX = (MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz * " +
					std::to_string(1.0f - request_.view_pull) +
					";\n\tNORMAL = normalize((MODELVIEW_MATRIX * vec4(NORMAL, 0.0)).xyz);\n"
					"\tTANGENT = normalize((MODELVIEW_MATRIX * vec4(TANGENT, 0.0)).xyz);\n"
					"\tBINORMAL = normalize((MODELVIEW_MATRIX * vec4(BINORMAL, 0.0)).xyz);\n";
		}
		if (request_.viewmodel) {
			declarations += viewmodel_projection_uniforms();
			body += viewmodel_projection();
		}
		if (body.empty()) {
			return std::string();
		}
		return declarations + "void vertex() {\n" + body + "}\n";
	}

	std::string tail() const {
		if (emissive()) {
			return "\tALBEDO = o0.rgb;\n";
		}
		const std::string gloss = gloss_ ? light_pass_gloss("o0.w", "o1.w * o1.w")
										 : light_pass_gloss("1.0 - roughness_value", std::to_string(kLookSpecular));
		if (request_.edge_decoration) {
			return "\tALBEDO = o1.xyz * o1.xyz;\n" + gloss +
					R"(	if (has_normal) {
		NORMAL_MAP = vec3(texture(normal_tex, (normal_uv == 1 ? UV2 : UV) * normal_scale).rg, 1.0);
	}
)" + edge_light_map_fragment();
		}
		if (request_.target == ProgramTarget::Deferred && page_normal_) {
			return "\tALBEDO = o1.xyz * o1.xyz;\n" + gloss +
					"\tNORMAL = normalize((VIEW_MATRIX * vec4(o0.xyz * 2.0 - 1.0, 0.0)).xyz);\n" +
					(probe_ ? light_pass_probe() + light_pass_probe_sky(fixup_alpha()) : std::string()) +
					(page_surface() ? surface_light_fragment("NORMAL", false) : std::string());
		}
		// SOURCE: notes R15-EN-surfaces S5 and S7, checker C2: target 3 takes the per-pixel normal after normal
		// mapping.
		// WHY: Godot maps NORMAL_MAP after fragment(), so the term forms the same mapped normal itself.
		if (full_surface()) {
			return "\tALBEDO = o1.xyz * o1.xyz;\n" + gloss +
					(translucent_ ? light_pass_translucency("o0.w") : std::string()) + "\tvec3 " +
					std::string(kSurfaceLightNormal) + R"( = NORMAL;
	if (has_normal) {
		vec2 bf3_nm = texture(normal_tex, (normal_uv == 1 ? UV2 : UV) * normal_scale).rg;
		NORMAL_MAP = vec3(bf3_nm, 1.0);
		vec2 bf3_nm_xy = bf3_nm * 2.0 - 1.0;
		)" + std::string(kSurfaceLightNormal) +
					R"( = normalize(TANGENT * bf3_nm_xy.x + BINORMAL * bf3_nm_xy.y +
				NORMAL * sqrt(max(0.0, 1.0 - dot(bf3_nm_xy, bf3_nm_xy))));
	}
)" + surface_light_fragment(kSurfaceLightNormal, request_.light_map_variant, {}, true);
		}
		if (request_.target == ProgramTarget::Deferred) {
			return "\tALBEDO = o1.xyz * o1.xyz;\n" + gloss +
					(translucent_ ? light_pass_translucency("o0.w") : std::string()) +
					(probe_ ? light_pass_probe() + light_pass_probe_sky(fixup_alpha()) : std::string()) +
					R"(	if (has_normal) {
		NORMAL_MAP = vec3(texture(normal_tex, (normal_uv == 1 ? UV2 : UV) * normal_scale).rg, 1.0);
	}
)";
		}
		// SOURCE: notes R17-MT-decals D7 and its checker: a decal's o1 is its colour times its cover o1.w and o0 its
		// normal; the target alpha channels carry the receiver's smoothness and specular as the blend mode specifies.
		if (request_.target == ProgramTarget::DeferredDecal) {
			std::string code;
			if (placed_decal()) {
				const uint8_t mode = request_.decal_blend_mode;
				const bool no_spec = mode == 4 || mode == 8;
				const std::string smooth =
						no_spec ? "(decal_receiver_smoothness * (1.0 - decal_alpha))" : "decal_receiver_smoothness";
				const std::string spec =
						no_spec ? "(decal_receiver_specular * (1.0 - decal_alpha))" : "decal_receiver_specular";
				code = "\tfloat decal_cover = max(o1.w, 0.0001);\n\tvec3 decal_colour = o1.xyz / decal_cover;\n"
					   "\tfloat decal_alpha = clamp(o1.w, 0.0, 1.0);\n";
				if (mode == 5) {
					code += "\tALBEDO = decal_receiver_albedo;\n\tALPHA = 1.0;\n";
				} else if (mode == 6) {
					code += "\tALBEDO = decal_receiver_albedo * decal_colour * decal_colour;\n\tALPHA = 1.0;\n";
				} else {
					code += "\tALBEDO = decal_colour * decal_colour;\n\tALPHA = decal_alpha;\n";
				}
				code += light_pass_gloss(smooth, spec);
			} else {
				code = "\tfloat decal_cover = max(o1.w, 0.0001);\n\tvec3 decal_colour = o1.xyz / decal_cover;\n"
					   "\tALBEDO = decal_colour * decal_colour;\n\tALPHA = clamp(o1.w, 0.0, 1.0);\n" +
						light_pass_gloss("0.0", "0.0");
			}
			// INFERRED: the decal mesh's own normal, draped on the terrain, stands for the terrain normal under it.
			// Settle: the terrain's per-pixel normal at a surface decal read.
			if (terrain_decal_target3()) {
				code += "\tvec3 bf3_decal_terrain_n = (INV_VIEW_MATRIX * vec4(NORMAL, 0.0)).xyz;\n";
			}
			// SOURCE: notes R17-MT-decals and its checker: a decal writes targets 0 and 1 only, so target 3 stays its
			// surface's, lit at that surface's normal (notes R15-EN-surfaces S5).
			// INFERRED: the received triangle's vertex normal stands for the surface's mapped normal under the decal.
			// Settle: the decal pass drawn against retail over a normal-mapped wall.
			if (request_.decal_surface_light) {
				code += "\tvec3 bf3_decal_surface_n = NORMAL;\n";
			}
			if (outputs_used_.count(kGbufferNormal) != 0 && request_.decal_writes_normal) {
				code += "\tNORMAL = normalize((VIEW_MATRIX * vec4(o0.xyz / max(o0.w, 0.0001) * 2.0 - 1.0, "
						"0.0)).xyz);\n";
			}
			if (terrain_decal_target3()) {
				code += terrain_light_fragment("bf3_decal_terrain_n");
				if (!request_.decal_surface_light) {
					code += terrain_sky_envmap_radiance("bf3_decal_terrain_n");
				}
			}
			if (request_.decal_surface_light) {
				if (placed_decal()) {
					code += decal_surface_light_fragment();
				}
				code += surface_light_fragment("bf3_decal_surface_n", true, "", false, placed_decal());
			}
			return code;
		}
		if (request_.blend == ProgramBlend::Mix || request_.blend == ProgramBlend::Premultiplied) {
			return "\tALBEDO = o0.rgb;\n\tALPHA = o0.a;\n";
		}
		return "\tALBEDO = o0.rgb;\n\tALPHA = 1.0;\n";
	}

	const ProgramRequest &request_;
	const dxbc::Program ps_;
	std::vector<bool> needed_;
	std::map<uint32_t, uint8_t> inputs_;
	std::map<uint64_t, std::set<uint32_t>> input_usage_;
	std::map<uint64_t, uint8_t> constants_;
	std::set<uint32_t> outputs_used_;
	bool gloss_ = false;
	bool translucent_ = false;
	bool probe_ = false;
	std::vector<uint32_t> textures_;
	Emitter emitter_{ ConstantNames::Locals };
	bool depth_ = false;
	bool pages_ = false;
	bool page_normal_ = false;
	bool clip_ = false;
	std::set<std::string> global_engine_;
	std::set<std::string> global_external_;
	bool walked_ = false;
	std::string pending_;
	std::optional<VertexOrigins> origins_;
	std::optional<VertexStage> stage_;
	std::set<std::string> declared_;
	TranslatedProgram out_;
};

}

// SOURCE: notes R17-EN-forward-programs F7 and checker C11: Lerp (0) and LerpPremultiplied (3) blend
// ONE / INV_SRC_ALPHA, Additive (1) ONE / ONE and Multiply (2) DEST_COLOR / ZERO.
// INFERRED: the decal modes 4 to 8 mix. Settle: those solutions' blend states read.
ProgramBlend solution_program_blend(uint8_t p_blend_mode) {
	switch (p_blend_mode) {
		case 0:
		case 3:
			return ProgramBlend::Premultiplied;
		case 1:
			return ProgramBlend::Add;
		case 2:
			return ProgramBlend::Multiply;
		default:
			return ProgramBlend::Mix;
	}
}

core::Result<PixelTranslation> translate_pixel_program(
		const dxbc::Program &p_program, std::span<const TextureSampler> p_samplers) {
	if (p_program.kind != dxbc::kPixelProgram) {
		return refuse("not a pixel program");
	}
	const dxbc::Program program = split_sincos(p_program);
	Emitter emitter(ConstantNames::Arrays);
	PixelTranslation out;
	for (const TextureSampler &sampler : p_samplers) {
		emitter.samplers.emplace(sampler.slot, sampler);
	}
	for (const Instruction &ins : program.code) {
		if (p_samplers.empty() || !sampling(ins.opcode) || ins.operands.size() < 4) {
			continue;
		}
		const Operand &res = ins.operands[2], &sampler = ins.operands[3];
		const auto state = emitter.samplers.find(sampler.index[0]);
		if (!sampler.is(OperandType::Sampler) || state == emitter.samplers.end()) {
			return refuse("sample through s" + std::to_string(sampler.index[0]) + " without a sampler state");
		}
		// WHY: Godot's sampler hints give repeat or clamp only, so a sampler that does not wrap folds its coordinate here.
		if (state->second.address[0] != uint32_t(TextureAddress::Wrap) ||
				state->second.address[1] != uint32_t(TextureAddress::Wrap)) {
			emitter.clamped.insert(res.index[0]);
		}
	}
	out.temps = program.temps;
	out.outputs = program.declared_outputs;
	std::string code;
	int depth = 0;
	bool returned = false;
	for (const Instruction &ins : program.code) {
		if (returned) {
			return refuse("code after return");
		}
		++out.instructions;
		if (ins.is(Op::Nop)) {
			continue;
		}
		if (ins.is(Op::Ret)) {
			if (depth != 0) {
				return refuse("conditional return");
			}
			returned = true;
			continue;
		}
		if ((ins.is(Op::Else) || ins.is(Op::EndIf)) && depth <= 0) {
			return refuse(dxbc::format_instruction(ins) + " outside if");
		}
		depth += ins.is(Op::If) ? 1 : ins.is(Op::EndIf) ? -1 : 0;
		core::Result<std::string> line = emitter.statement(ins);
		if (!line) {
			return line.error();
		}
		if (!line->empty()) {
			code += *line + "\n";
		}
	}
	if (depth != 0) {
		return refuse("unbalanced if");
	}
	std::string head;
	for (uint32_t i = 0; i < out.temps; ++i) {
		head += "vec4 r" + std::to_string(i) + " = vec4(0.0);\n";
	}
	for (const auto &[reg, size] : program.indexable_temps) {
		head += "vec4 x" + std::to_string(reg) + "[" + std::to_string(size) + "];\n";
	}
	out.body = head + code;
	out.textures.assign(emitter.textures.begin(), emitter.textures.end());
	out.clamped.assign(emitter.clamped.begin(), emitter.clamped.end());
	out.inputs.assign(emitter.inputs.begin(), emitter.inputs.end());
	out.constant_buffers.assign(emitter.buffers.begin(), emitter.buffers.end());
	return out;
}

core::Result<TranslatedProgram> translate_program(const ProgramRequest &p_request) {
	if (p_request.pixel == nullptr || p_request.pixel->kind != dxbc::kPixelProgram) {
		return refuse("no pixel program");
	}
	Translator albedo(p_request, false);
	core::Result<TranslatedProgram> base = albedo.run();
	if (!base && p_request.translucent) {
		ProgramRequest opaque = p_request;
		opaque.translucent = false;
		core::Result<TranslatedProgram> without = translate_program(opaque);
		if (without) {
			without->translucency_refusal = base.error().message;
		}
		return without;
	}
	if (!base || p_request.target != ProgramTarget::Deferred || p_request.emissive) {
		return base;
	}
	ProgramRequest gloss_request = p_request;
	gloss_request.analysis = nullptr;
	Translator gloss(gloss_request, true);
	core::Result<TranslatedProgram> glossy = gloss.run();
	if (glossy) {
		return glossy;
	}
	base->gloss_refusal = glossy.error().message;
	return base;
}

std::string hold_shader_time(std::string_view p_code, std::string_view p_held) {
	constexpr std::string_view kTime = "TIME";
	const auto word = [](char p_c) {
		return std::isalnum(static_cast<unsigned char>(p_c)) != 0 || p_c == '_';
	};
	std::string out;
	out.reserve(p_code.size());
	size_t from = 0;
	for (size_t at = p_code.find(kTime); at != std::string_view::npos;
			at = p_code.find(kTime, at + kTime.size())) {
		const size_t end = at + kTime.size();
		if ((at > 0 && word(p_code[at - 1])) || (end < p_code.size() && word(p_code[end]))) {
			continue;
		}
		out.append(p_code.substr(from, at - from));
		out.append(p_held);
		from = end;
	}
	out.append(p_code.substr(from));
	return out;
}

}
