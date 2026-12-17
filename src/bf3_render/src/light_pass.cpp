#include "bf3/render/light_pass.h"

#include "bf3/render/sky_visibility.h"

#include <bit>
#include <cstdio>
#include <optional>
#include <vector>

namespace bf3::render {

namespace {

using dxbc::Instruction;
using dxbc::Op;
using dxbc::Operand;
using dxbc::OperandType;

constexpr std::string_view kNormalTarget = "g_gbufferTexture0";
constexpr uint8_t kSmoothnessLane = 3;
constexpr uint16_t kLoadMultisampled = 46;

struct Lane {
	uint32_t reg = 0;
	uint8_t lane = 0;
};

std::optional<uint8_t> single_lane(const Operand &p_dst) {
	const uint8_t mask = p_dst.write_mask();
	if (std::popcount(unsigned(mask)) != 1) {
		return std::nullopt;
	}
	return uint8_t(std::countr_zero(unsigned(mask)));
}

std::optional<Lane> destination(const Instruction &p_ins) {
	if (p_ins.operands.empty() || !p_ins.operands[0].is(OperandType::Temp)) {
		return std::nullopt;
	}
	const std::optional<uint8_t> lane = single_lane(p_ins.operands[0]);
	if (!lane) {
		return std::nullopt;
	}
	return Lane{ p_ins.operands[0].index[0], *lane };
}

bool reads(const Operand &p_src, const Lane &p_lane, uint8_t p_dst_lane) {
	return p_src.is(OperandType::Temp) && p_src.index[0] == p_lane.reg && p_src.lane(p_dst_lane) == p_lane.lane;
}

std::optional<float> immediate(const Operand &p_src, uint8_t p_dst_lane) {
	if (!p_src.is(OperandType::Immediate32)) {
		return std::nullopt;
	}
	return std::bit_cast<float>(p_src.imm[p_src.components == 1 ? 0 : p_dst_lane]);
}

std::optional<Lane> smoothness_lane(const dxbc::Program &p_program) {
	const dxbc::Binding *target = p_program.binding(dxbc::BindingType::Texture, kNormalTarget);
	if (target == nullptr) {
		return std::nullopt;
	}
	for (const Instruction &ins : p_program.code) {
		if ((!ins.is(Op::Ld) && ins.opcode != kLoadMultisampled) || ins.operands.size() < 3 ||
				!ins.operands[0].is(OperandType::Temp) || !ins.operands[2].is(OperandType::Resource) ||
				ins.operands[2].index[0] != target->bind_point) {
			continue;
		}
		const uint8_t mask = ins.operands[0].write_mask();
		for (uint8_t c = 0; c < 4; ++c) {
			if (((mask >> c) & 1u) != 0 && ins.operands[2].lane(c) == kSmoothnessLane) {
				return Lane{ ins.operands[0].index[0], c };
			}
		}
	}
	return std::nullopt;
}

std::vector<Lane> smoothness_lanes(const dxbc::Program &p_program, const Lane &p_loaded) {
	std::vector<Lane> lanes{ p_loaded };
	for (const Instruction &ins : p_program.code) {
		const std::optional<Lane> dst = destination(ins);
		if (!ins.is(Op::And) || !dst || ins.operands.size() != 3) {
			continue;
		}
		for (const Lane &l : lanes) {
			if (reads(ins.operands[1], l, dst->lane) || reads(ins.operands[2], l, dst->lane)) {
				lanes.push_back(*dst);
				break;
			}
		}
	}
	return lanes;
}

bool reads_any(const Operand &p_src, const std::vector<Lane> &p_lanes, uint8_t p_dst_lane) {
	for (const Lane &l : p_lanes) {
		if (reads(p_src, l, p_dst_lane)) {
			return true;
		}
	}
	return false;
}

std::optional<float> scaled(const Instruction &p_mul, const Lane &p_src) {
	if (!p_mul.is(Op::Mul) || p_mul.operands.size() != 3 || !p_mul.operands[0].is(OperandType::Temp)) {
		return std::nullopt;
	}
	for (uint8_t c = 0; c < 4; ++c) {
		if (((p_mul.operands[0].write_mask() >> c) & 1u) != 0 && reads(p_mul.operands[1], p_src, c)) {
			return immediate(p_mul.operands[2], c);
		}
	}
	return std::nullopt;
}

std::string where(size_t p_at) {
	return "instruction " + std::to_string(p_at);
}

}

core::Result<LightPassLobe> measure_light_pass(const dxbc::Program &p_program) {
	const std::optional<Lane> loaded = smoothness_lane(p_program);
	if (!loaded) {
		return core::make_error("no load of the G-buffer normal target's smoothness lane");
	}
	const std::vector<Lane> smooth = smoothness_lanes(p_program, *loaded);
	LightPassLobe lobe;
	const std::vector<Instruction> &code = p_program.code;
	std::optional<Lane> power;
	size_t at = 0;
	for (; at < code.size() && !power; ++at) {
		const Instruction &ins = code[at];
		const std::optional<Lane> dst = destination(ins);
		if (!ins.is(Op::Mad) || !dst || ins.operands.size() != 4 || !reads_any(ins.operands[1], smooth, dst->lane)) {
			continue;
		}
		const std::optional<float> scale = immediate(ins.operands[2], dst->lane);
		const std::optional<float> bias = immediate(ins.operands[3], dst->lane);
		if (!scale || !bias) {
			continue;
		}
		for (size_t e = at + 1; e < code.size(); ++e) {
			const std::optional<Lane> exp_dst = destination(code[e]);
			if (code[e].is(Op::Exp) && exp_dst && reads(code[e].operands[1], *dst, exp_dst->lane)) {
				lobe.power_scale = *scale;
				lobe.power_bias = *bias;
				power = exp_dst;
				at = e;
				break;
			}
		}
	}
	if (!power) {
		return core::make_error("no specular power exp2(a * smoothness + b)");
	}
	std::optional<Lane> norm;
	for (; at < code.size() && !norm; ++at) {
		const Instruction &ins = code[at];
		const std::optional<Lane> dst = destination(ins);
		if (ins.is(Op::Add) && dst && ins.operands.size() == 3 && reads(ins.operands[1], *power, dst->lane)) {
			if (const std::optional<float> add = immediate(ins.operands[2], dst->lane)) {
				lobe.norm_add = *add;
				norm = dst;
			}
		}
	}
	if (!norm) {
		return core::make_error("no normalisation power + c after the power");
	}
	std::optional<Lane> normalised;
	for (; at < code.size() && !normalised; ++at) {
		const Instruction &ins = code[at];
		const std::optional<Lane> dst = destination(ins);
		if (ins.is(Op::Mul) && dst && ins.operands.size() == 3 &&
				(reads(ins.operands[1], *norm, dst->lane) || reads(ins.operands[2], *norm, dst->lane))) {
			normalised = dst;
		}
	}
	for (; normalised && at < code.size() && lobe.norm_scale == 0.0f; ++at) {
		lobe.norm_scale = scaled(code[at], *normalised).value_or(0.0f);
	}
	if (lobe.norm_scale == 0.0f) {
		return core::make_error("no normalisation scale after " + where(at));
	}
	for (size_t i = 0; i < code.size() && lobe.envmap_mip_scale == 0.0f; ++i) {
		const std::optional<Lane> rough = destination(code[i]);
		if (!code[i].is(Op::Add) || !rough || code[i].operands.size() != 3 || !code[i].operands[1].negate ||
				!reads_any(code[i].operands[1], smooth, rough->lane) ||
				immediate(code[i].operands[2], rough->lane) != 1.0f) {
			continue;
		}
		for (size_t m = i + 1; m < code.size() && lobe.envmap_mip_scale == 0.0f; ++m) {
			lobe.envmap_mip_scale = scaled(code[m], *rough).value_or(0.0f);
		}
	}
	if (lobe.envmap_mip_scale == 0.0f) {
		return core::make_error("no envmap mip (1 - smoothness) * c");
	}
	return lobe;
}

std::string light_pass_head() {
	return "varying float bf3_smoothness;\nvarying float bf3_specular;\nvarying float bf3_cloud;\nvarying vec3 "
		   "bf3_env_sky;\nvarying vec3 bf3_env_custom;\nuniform bool " +
		   std::string(kSubsurfaceUniform) + " = false;\nglobal uniform float " +
		   std::string(kSunSpecularScaleGlobal) + ";\nglobal uniform vec3 " + std::string(kHemisphereTopGlobal) +
		   ";\nglobal uniform vec3 " + std::string(kHemisphereBottomGlobal) + ";\nglobal uniform vec3 " +
		   std::string(kHemisphereDirectionGlobal) + ";\nglobal uniform sampler2D " +
		   std::string(kCloudTextureGlobal) + " : filter_linear, repeat_enable;\nglobal uniform vec4 " +
		   std::string(kCloudScrollGlobal) + ";\nglobal uniform vec2 " + std::string(kCloudShapeGlobal) +
		   ";\nglobal uniform vec3 " + std::string(kCloudLightGlobal) + ";\n";
}

// WHY: the light pass's envmap term and lobes read bf3_smoothness and bf3_specular; Godot's material slots take
// ROUGHNESS 1 - smoothness and SPECULAR sqrt(specular) / 0.4, and the envmap term samples the captured sky cube.
std::string light_pass_gloss(std::string_view p_smoothness, std::string_view p_specular) {
	return "\tbf3_smoothness = clamp(" + std::string(p_smoothness) + ", 0.0, 1.0);\n\tbf3_specular = max(" +
			std::string(p_specular) +
			", 0.0);\n\tROUGHNESS = 1.0 - bf3_smoothness;\n\tMETALLIC = 0.0;\n\tSPECULAR = min(sqrt(bf3_specular) / "
			"0.4, 1.0);\n";
}

// SOURCE: bf3dump programs, DeferredOutdoorLight: Lambert N.L, and specular N.L x pow(N.H, power) x norm x specular x
// g_keyColor.w, no Fresnel term; notes R5-VG1 3: g_keyColor.w is OutdoorLightComponentData.SunSpecularScale.
// SOURCE: notes R17-EN-skyvis L5 and its checker: id in (1.5/255, 2.5/255) adds a saturated cubic in signed n . L x
// g_subParams.rgb x shadow; notes R17-VE-sky-clouds S4 checker: the combined shadow x cloud factor scales this sun term.
// SOURCE: notes R5-VG1 8: g_subParams.rgb = max(0, SunColor) x SubSurfaceColor.
// SOURCE: R5-VG1 8 work creation (wrs_ctor lines 492-509): SubSurfaceColor defaults to (0.2, 0.1, 0.05).
// STAND-IN: a point or spot light's specular scale is its Godot specular amount x 0.5.
// Settle: the local light programs read.
// STAND-IN: draws with no target 3 term (blended draws, effect particles) keep Godot's ambient.
// Settle: the forward and particle programs read (notes R17-EN-dynprobe-shading S6).
// INFERRED: Godot's LIGHT_COLOR carries a factor of pi, which / PI takes back. Settle: a lit frame against the program.
// SOURCE: notes R18-EN-skyenvmap E5.1-E5.2 and its checker: the sun's shadow factor scales only the sky envmap
// term, lerp(SkyEnvmapShadowScale, 1, sh x s_cloud); the custom remainder is added unshadowed.
std::string light_pass_code(bool p_envmap) {
	char lobe[256];
	std::snprintf(lobe, sizeof(lobe),
			"\tfloat power = exp2(%#.9g * bf3_smoothness + %#.9g);\n\tfloat norm = (power + %#.9g) * %#.9g;\n",
			double(kSpecularPowerScale), double(kSpecularPowerBias), double(kSpecularNormAdd),
			double(kSpecularNormScale));
	const std::string params(kEnvmapParamsGlobal);
	const std::string envmap = p_envmap ? "\tif (LIGHT_IS_DIRECTIONAL) {\n\t\tfloat bf3_env_f = " + params +
												  ".w + (1.0 - " + params +
												  ".w) * ATTENUATION * bf3_cloud;\n\t\tSPECULAR_LIGHT += bf3_env_sky * "
												  "bf3_env_f + bf3_env_custom;\n\t}\n"
										: std::string();
	return "void light() {\n" + envmap +
		   "\tfloat n_dot_l = clamp(dot(NORMAL, LIGHT), 0.0, 1.0);\n"
		   "\tfloat cloud = LIGHT_IS_DIRECTIONAL ? bf3_cloud : 1.0;\n"
		   "\tDIFFUSE_LIGHT += LIGHT_COLOR * ATTENUATION * cloud * (n_dot_l / PI);\n"
		   "\tif (" +
			std::string(kSubsurfaceUniform) +
		   " && LIGHT_IS_DIRECTIONAL) {\n"
		   "\t\tfloat bf3_sub_x = dot(NORMAL, LIGHT);\n"
		   "\t\tfloat bf3_sub = clamp(((1.14989 * bf3_sub_x - 2.14564) * bf3_sub_x + 0.841609) * bf3_sub_x + "
		   "0.154141, 0.0, 1.0);\n"
		   "\t\tDIFFUSE_LIGHT += LIGHT_COLOR * ATTENUATION * cloud * (bf3_sub / PI) * vec3(0.2, 0.1, 0.05);\n"
		   "\t}\n" +
		   std::string(lobe) +
		   "\tfloat n_dot_h = clamp(dot(NORMAL, normalize(LIGHT + VIEW)), 0.0, 1.0);\n"
		   "\tfloat scale = LIGHT_IS_DIRECTIONAL ? " +
		   std::string(kSunSpecularScaleGlobal) +
		   " : SPECULAR_AMOUNT * 0.5;\n"
		   "\tSPECULAR_LIGHT += LIGHT_COLOR * ATTENUATION * cloud * (n_dot_l * pow(n_dot_h, power) * norm * "
		   "bf3_specular * scale / PI);\n"
		   "}\n";
}
std::string light_pass_translucency_head() {
	return "global uniform vec3 " + std::string(kTranslucencyGlobal) + ";\n";
}

// SOURCE: notes R5-VG1 7, R12-VG-leaf L3 and R17-EN-skyvis L6 with its checker: the leaf translucency add is albedo
// x keyColor x TranslucencyAmbient x T (target 2 .z = target 0 .w), unshadowed, with no N.L or view term.
std::string light_pass_translucency(std::string_view p_amount) {
	return "\tEMISSION = ALBEDO * " + std::string(kTranslucencyGlobal) + " * clamp(" + std::string(p_amount) +
			", 0.0, 1.0);\n";
}

// SOURCE: notes R15-VG-gbuf3 F1 and F3, checker-confirmed: target 3 is 8-bit UNORM on every setting and stores E / 8
// over a multiplier rounded up to 1/255 (floor 1e-6), which the light pass's rgb x a x 8 decodes.
// SOURCE: notes R17-VG-leafdata L1, F3 checker-confirmed: the engine rounds nothing but the multiplier's ceil; rgb
// goes to the GPU's UNORM store.
// INFERRED: that store rounds to nearest (L1 tags the hardware rule inferred). Settle: a captured target 3.
std::string light_pass_probe_head() {
	std::string head;
	for (std::string_view row : kShProbeGlobals) {
		head += "global uniform vec4 " + std::string(row) + ";\n";
	}
	return head + sky_visibility_head() +
			"vec3 bf3_target3(vec3 e) {\n"
			"\tfloat m = ceil(255.0 * min(1.0, max(max(e.r, e.g), max(e.b, 0.000008)) / 8.0)) / 255.0;\n"
			"\treturn round(clamp(e / 8.0 / m, 0.0, 1.0) * 255.0) / 255.0 * m * 8.0;\n"
			"}\n";
}

// SOURCE: notes R12-VG-leaf L2 and L3, R14-EN-probe-vectors rule chain 3 and 4: albedo x max(0, row . (n, 1)) per
// channel through target 3's 8-bit round trip.
// SOURCE: notes R15-VG-gbuf3 F4 and checker: n is the world normal, decoded and renormalised; openBF3's world is BF3's.
// STAND-IN: n is the interpolated normal before NORMAL_MAP. Settle: the program's normal map applied first.
// WHY: the probe is this surface's whole target 3 term, so IRRADIANCE replaces Godot's sky ambient and leaves the sky
// reflection alone; Godot multiplies it by the albedo after its decals.
std::string light_pass_probe() {
	return "\tvec4 bf3_probe_normal = vec4(normalize((INV_VIEW_MATRIX * vec4(NORMAL, 0.0)).xyz), 1.0);\n"
		   "\tIRRADIANCE = vec4(bf3_target3(max(vec3(dot(" +
			std::string(kShProbeGlobals[0]) + ", bf3_probe_normal), dot(" + std::string(kShProbeGlobals[1]) +
			", bf3_probe_normal), dot(" + std::string(kShProbeGlobals[2]) +
			", bf3_probe_normal)), vec3(0.0))), 1.0);\n";
}

// SOURCE: notes R17-EN-skyvis W5, checker-confirmed: the fixup writes target 2 = (0, 4/255, target 0 .w, 4/255), so
// sky visibility 0 and the custom envmap's channel picked by the surface's own target 0 alpha.
std::string light_pass_probe_sky(std::string_view p_target0_alpha) {
	return sky_visibility_radiance("0.0",
			"bf3_target3(max(vec3(dot(" + std::string(kShProbeGlobals[0]) + ", bf3_probe_normal), dot(" +
					std::string(kShProbeGlobals[1]) + ", bf3_probe_normal), dot(" + std::string(kShProbeGlobals[2]) +
					", bf3_probe_normal)), vec3(0.0)))",
			"bf3_probe_normal.xyz", p_target0_alpha);
}

// SOURCE: notes R5-VG1 7 and R14-EN-probe-vectors rule chain 4: albedo x lerp(GroundColor, SkyColor, 0.5 + 0.5 n.H),
// unshadowed, with H as built (not renormalised).
// SOURCE: notes R15-VG-gbuf3 F4 and checker: n is the world normal; openBF3's world is BF3's.
// STAND-IN: n is the interpolated normal before NORMAL_MAP. Settle: the program's normal map applied first.
std::string light_pass_hemisphere() {
	return "\tEMISSION += ALBEDO * mix(" + std::string(kHemisphereBottomGlobal) + ", " +
			std::string(kHemisphereTopGlobal) +
			", 0.5 + 0.5 * dot(normalize((INV_VIEW_MATRIX * vec4(NORMAL, 0.0)).xyz), " +
			std::string(kHemisphereDirectionGlobal) + "));\n";
}

// SOURCE: notes R18-EN-clouds C1.3, C1.4 and its checker: uv = ((P.x + L.x H) S + O.x, (P.z + L.z H) S + O.y),
// H = P.y + camera.y, red lod-0 sample, s = saturate(tex + C)^E, C = 1 - CloudShadowCoverage; factor = sh x s.
std::string light_pass_cloud() {
	const std::string scroll(kCloudScrollGlobal), light(kCloudLightGlobal), shape(kCloudShapeGlobal);
	return "\tvec3 bf3_cloud_world = (INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;\n"
		   "\tvec3 bf3_cloud_p = bf3_cloud_world - CAMERA_POSITION_WORLD;\n"
		   "\tvec2 bf3_cloud_uv = (bf3_cloud_p.xz + " +
		   light + ".xz * bf3_cloud_world.y) * " + scroll + ".z + " + scroll + ".xy;\n\tbf3_cloud = " + scroll +
		   ".w > 0.5 ? pow(clamp(textureLod(" + std::string(kCloudTextureGlobal) +
		   ", bf3_cloud_uv, 0.0).x + " + shape + ".x, 0.0, 1.0), " + shape + ".y) : 1.0;\n";
}

std::string light_pass_envmap_no_sun() {
	const std::string params(kEnvmapParamsGlobal);
	return "\tif (" + std::string(kSunPresentGlobal) + " < 0.5) {\n\t\tfloat bf3_env_f = " + params +
			".w + (1.0 - " + params + ".w) * bf3_cloud;\n\t\tEMISSION += bf3_env_sky * bf3_env_f + "
			"bf3_env_custom;\n\t}\n";
}

bool unshaded(std::string_view p_code) {
	const size_t mode = p_code.find("render_mode ");
	return mode != std::string_view::npos &&
			p_code.substr(mode, p_code.find(';', mode) - mode).find("unshaded") != std::string_view::npos;
}

bool uses_light_pass(std::string_view p_code) {
	return p_code.find("void light() {") != std::string_view::npos;
}
}
