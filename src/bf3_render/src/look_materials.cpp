#include "bf3/render/look_materials.h"

#include "bf3/core/res/res_loader.h"
#include "bf3/core/res/res_types.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/core/util/text.h"
#include "bf3/render/dxbc.h"
#include "bf3/render/surface_light.h"
#include "bf3/render/terrain_page.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstring>
#include <iterator>
#include <span>
#include <tuple>

namespace bf3::render {

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint8_t kColor = 0, kNormal = 1, kSpecular = 2, kEmissive = 3;
// SOURCE: notes R13-VG-leaf-srgb and its checker: no bundle holds a ShaderSystemSettings, so
// TextureGammaCorrectionEnable keeps its default, on.
constexpr bool kTextureGammaCorrectionEnable = true;
constexpr uint32_t kGbufferSpecularTarget = 1;

// STAND-IN: slot parameter names ranked best first per role (colour, normal, specular, emissive), a hand-made list.
// Settle: each shader graph's own use of its parameters.
constexpr std::string_view kColorParameters[] = { "diffuse", "maindiffuse", "color", "difusealpha", "paintingdiffuse", "topdiffuse", "bottomdiffuse",
	"maintexture", "mat1_d", "mat2_d", "diffuseleaves", "diffuseatlas", "frame_d", "awningtexture", "tilediffuse", "detaildiffuse", "background",
	"diffuse2", "dirtdiffuse", "diffusebark", "texture2", "texture3", "camo", "decal", "decaltexture", "brandtexture", "logo", "detailtexture",
	"interiortexture", "enginetexture" };
constexpr std::string_view kNormalParameters[] = { "normal", "mainnormal", "normalmap", "paintingnormal", "mat1_n", "mat2_n_unique", "mat2_n_detail",
	"normalatlas", "frame_n", "tilenormal", "detailnormal", "tilenormaltexcoord1", "masknormal" };
constexpr std::string_view kSpecularParameters[] = { "specular", "spec", "frame_s", "detailspecular" };
constexpr std::string_view kEmissiveParameters[] = { "emissive", "emissivetexture", "emissivemap", "selfillumination" };

// STAND-IN: the suffix and word lists below classify textures and shaders by name, not by what the programs sample.
// Settle: every slot's shader programs translated.
constexpr std::string_view kColorSuffixes[] = { "d", "c", "df", "da", "color", "diffuse" };
constexpr std::string_view kNormalSuffixes[] = { "n", "nm", "normal" };
constexpr std::string_view kMaskSuffixes[] = { "m", "rgb" };
constexpr std::string_view kSpecularSuffixes[] = { "s", "spec", "specular" };
constexpr std::string_view kEmissiveSuffixes[] = { "e", "em", "emissive" };
constexpr size_t kSuffixReach = 3;
constexpr uint8_t kUnnamedQuality = 2;
constexpr std::string_view kUnnamedNotColour[] = { "mask", "dirt", "grime", "soot", "ao", "occ", "occlusion", "heatmap", "gradient", "lookup",
	"cubemap", "envmap", "baked" };
constexpr std::string_view kPlaceholderWords[] = { "black", "white", "whitetexel", "noise", "perlin" };
constexpr std::string_view kPlaceholderPrefix = "default";
constexpr std::string_view kTileStrips[] = { "horizontaltile", "verticaltile" };
constexpr std::string_view kOverlayWords[] = { "puddle", "waterpuddle" };
constexpr std::string_view kFoliageWords[] = { "vegetation", "foliage", "leaf", "leaves", "bush", "grass", "ivy", "vine" };
constexpr std::string_view kBackdropWords[] = { "backdrop" };
constexpr std::string_view kGlassWords[] = { "glass", "window" };
constexpr std::string_view kUndrawnShaders[] = { "invisible", "ui_menu" };
constexpr std::string_view kCharacterBackdropWords[] = { "charbackdrop" };
constexpr std::string_view kLightConeWords[] = { "lightcone" };
constexpr std::string_view kDustWords[] = { "lightdust" };
constexpr LookLayerRole kCharacterBackdropRoles[] = { LookLayerRole::Base, LookLayerRole::Lit, LookLayerRole::Noise,
	LookLayerRole::Flow, LookLayerRole::Mask };
constexpr LookLayerRole kLightConeRoles[] = { LookLayerRole::Base, LookLayerRole::Dust };

constexpr std::string_view kNameAlphaWords[] = { "foliage", "vegetation", "alphatest", "alpha_test", "fence", "decal", "grass", "leaf", "leaves",
	"tree", "bush", "ivy", "hair", "cutout", "masked" };

using bf3::core::to_lower_ascii;

std::string_view last_part(std::string_view p_name) {
	const size_t at = p_name.rfind('/');
	return at == std::string_view::npos ? p_name : p_name.substr(at + 1);
}

std::string parent(std::string_view p_name) {
	const size_t at = p_name.rfind('/');
	return at == std::string_view::npos ? std::string() : std::string(p_name.substr(0, at));
}

std::vector<std::string> words(std::string_view p_name) {
	std::vector<std::string> out;
	std::string w;
	for (char c : p_name) {
		if (std::isalpha(uint8_t(c))) {
			w += char(std::tolower(uint8_t(c)));
		} else if (!w.empty()) {
			out.push_back(std::move(w));
			w.clear();
		}
	}
	if (!w.empty()) {
		out.push_back(std::move(w));
	}
	return out;
}

bool has_word(std::string_view p_name, std::span<const std::string_view> p_stems) {
	for (const std::string &w : words(p_name)) {
		for (std::string_view s : p_stems) {
			if (w.rfind(s, 0) == 0) {
				return true;
			}
		}
	}
	return false;
}

bool contains_any(std::string_view p_text, std::span<const std::string_view> p_words) {
	for (std::string_view w : p_words) {
		if (p_text.find(w) != std::string_view::npos) {
			return true;
		}
	}
	return false;
}

template <size_t N>
bool listed(std::string_view p_value, const std::string_view (&p_list)[N]) {
	return std::find(std::begin(p_list), std::end(p_list), p_value) != std::end(p_list);
}

std::optional<std::pair<uint8_t, size_t>> parameter_role(std::string_view p_lower_name) {
	const auto find = [&](std::span<const std::string_view> p_list) -> std::optional<size_t> {
		const auto it = std::find(p_list.begin(), p_list.end(), p_lower_name);
		return it == p_list.end() ? std::nullopt : std::optional<size_t>(size_t(it - p_list.begin()));
	};
	if (auto r = find(kColorParameters)) {
		return std::pair<uint8_t, size_t>(kColor, *r);
	}
	if (auto r = find(kNormalParameters)) {
		return std::pair<uint8_t, size_t>(kNormal, *r);
	}
	if (auto r = find(kSpecularParameters)) {
		return std::pair<uint8_t, size_t>(kSpecular, *r);
	}
	if (auto r = find(kEmissiveParameters)) {
		return std::pair<uint8_t, size_t>(kEmissive, *r);
	}
	return std::nullopt;
}

bool has_alpha(core::res::TextureFormat p_format) {
	using F = core::res::TextureFormat;
	return p_format == F::Dxt3 || p_format == F::Dxt5 || p_format == F::Argb8888 || p_format == F::Argb1555 || p_format == F::Argb4444;
}

struct Sampling {
	uint32_t coord_type = 1;
	uint32_t usage = kUsageTexCoord0;
	float factor = 1.0f;
};

struct Rank {
	LookTier tier = LookTier::Parameter;
	uint8_t quality = 0;
	size_t graph = 0;
	bool resident = false;
	size_t order = 0;
};

struct Candidate {
	uint8_t role = kColor;
	Rank rank;
	LookTexture texture;
};

bool same_uv(const LookTexture &p_a, const LookTexture &p_b) {
	return p_a.channel == p_b.channel && p_a.scale == p_b.scale;
}

bool tiled(const LookTexture &p_t) {
	return p_t.scale != 1.0f || contains_any(last_part(p_t.name), kTileStrips);
}

// STAND-IN: a role's texture is ranked by tier, off the overlay UV set, quality, graph, untiled, streamed, then authored
// order. Settle: each slot's shader programs translated.
auto rank_key(const Candidate &p_c) {
	return std::make_tuple(uint8_t(p_c.rank.tier), p_c.texture.channel == kLookUvOverlay, p_c.rank.quality, p_c.rank.graph, tiled(p_c.texture),
			p_c.rank.resident, p_c.rank.order);
}

const Candidate *best(uint8_t p_role, const std::vector<Candidate> &p_candidates) {
	const Candidate *out = nullptr;
	for (const Candidate &c : p_candidates) {
		if (c.role == p_role && (out == nullptr || rank_key(c) < rank_key(*out))) {
			out = &c;
		}
	}
	return out;
}

template <class Header>
std::optional<Candidate> make_candidate(Header &&p_header, std::string_view p_name, uint8_t p_role, Rank p_rank, Sampling p_sampling,
		const std::string &p_parameter) {
	LookTexture t;
	float factor = p_sampling.factor;
	if (p_sampling.coord_type == kCoordWorld) {
		t.channel = kLookUvProjected;
	} else if (p_sampling.usage == kUsageTexCoord0) {
		t.channel = kLookUv0;
	} else if (p_sampling.usage == kUsageTexCoord1) {
		t.channel = kLookUv1;
	} else if (p_sampling.usage == kUsageTexCoord2) {
		t.channel = kLookUvOverlay;
		factor = 1.0f;
	} else {
		return std::nullopt;
	}
	t.name = to_lower_ascii(p_name);
	if (t.name.empty() || placeholder_texture(t.name)) {
		return std::nullopt;
	}
	const LookResolver::HeaderInfo *h = p_header(t.name);
	if (h == nullptr || h->kind != core::res::TextureKind::Texture2D) {
		return std::nullopt;
	}
	uint8_t role = p_role;
	if ((role == kColor || role == kSpecular) && core::res::texture_format_is_normal_map(h->format)) {
		role = kNormal;
	}
	if (role == kColor && has_word(last_part(t.name), kOverlayWords)) {
		p_rank.quality = std::max<uint8_t>(p_rank.quality, 1);
	}
	t.scale = factor > 0.0f && factor != 1.0f && std::isfinite(factor) ? std::clamp(1.0f / factor, 1.0f / 256.0f, 64.0f) : 1.0f;
	t.tier = p_rank.tier;
	t.quality = p_rank.quality;
	t.parameter = p_parameter;
	return Candidate{ role, p_rank, std::move(t) };
}

size_t shared_prefix(std::string_view p_a, std::string_view p_b) {
	size_t n = 0;
	while (n < p_a.size() && n < p_b.size() && p_a[n] == p_b[n]) {
		++n;
	}
	return n;
}

constexpr size_t kNeighbourClasses = 8;
std::optional<size_t> neighbour_class(const Candidate &p_c) {
	if (p_c.role != kColor && p_c.role != kNormal) {
		return std::nullopt;
	}
	return size_t(p_c.role == kNormal ? 4 : 0) + size_t(std::min<uint8_t>(p_c.rank.quality, 1) * 2) + size_t(tiled(p_c.texture) ? 1 : 0);
}

LookLayerRole layer_role(std::string_view p_name, bool p_first_colour) {
	const std::vector<std::string> w = words(last_part(p_name));
	const auto named = [&](std::string_view p_word) { return std::find(w.begin(), w.end(), p_word) != w.end(); };
	if (named("flow")) {
		return LookLayerRole::Flow;
	}
	if (named("mask")) {
		return LookLayerRole::Mask;
	}
	if (named("perlin") || named("noise")) {
		return LookLayerRole::Noise;
	}
	if (has_word(last_part(p_name), kDustWords)) {
		return LookLayerRole::Dust;
	}
	return p_first_colour ? LookLayerRole::Base : LookLayerRole::Lit;
}

template <size_t N>
std::vector<LookLayer> program_layers(const SurfaceShader &p_shader, const LookLayerRole (&p_roles)[N]) {
	std::vector<LookLayer> out;
	bool first_colour = true;
	for (const std::string &sampled : p_shader.sampled_textures) {
		const std::string name = to_lower_ascii(sampled);
		const LookLayerRole role = layer_role(name, first_colour);
		if (role == LookLayerRole::Base || role == LookLayerRole::Lit) {
			first_colour = false;
		}
		out.push_back(LookLayer{ role, name });
	}
	for (LookLayerRole r : p_roles) {
		if (std::count_if(out.begin(), out.end(), [&](const LookLayer &p_l) { return p_l.role == r; }) != 1) {
			return {};
		}
	}
	if (out.size() != N) {
		return {};
	}
	return out;
}

}

struct LookResolver::GraphInfo {
	std::vector<std::pair<std::string, size_t>> parameters;
	std::vector<Candidate> candidates;
	bool double_sided = false;
};

struct ProgramBinding {
	std::string name;
	std::string parameter;
	bool unlisted = false;
};

struct LookResolver::ProgramInfo {
	std::string refusal;
	ProgramTarget target = ProgramTarget::Deferred;
	const SurfaceShader *shader = nullptr;
	const ShaderSolution *solution = nullptr;
	dxbc::Program pixel;
	dxbc::Program vertex;
	std::map<uint32_t, ProgramBinding> bindings;
	std::vector<ShaderValue> defaults;
	std::vector<uint32_t> used;
	std::vector<uint32_t> cubes;
	std::vector<uint32_t> arrays;
	std::map<uint64_t, std::shared_ptr<const GraphProgram>> variants;
	ProgramAnalysis analysis;
	std::vector<ProgramBinding> mask_bindings;
	std::optional<std::array<float, 3>> flat_colour;
	bool flat_unlit = false;
	std::optional<float> alpha_cut;
	ProgramBinding alpha_cut_texture;
	bool light_map_variant = false;
	bool emissive = false;
	LookLighting lighting = LookLighting::LightProbe;
	bool glow = false;
	bool edge_decoration = false;
	bool viewmodel = false;
	bool uv_scroll = false;
};

namespace {

// INFERRED: the (1, 0, 0, 1) every shader's one-target depth and shadow solutions write is not a colour.
// Settle: those solutions' passes read.
constexpr std::array<float, 4> kDepthPassOutput{ 1.0f, 0.0f, 0.0f, 1.0f };

std::optional<std::pair<float, uint32_t>> discard_cut(const dxbc::Program &p_pixel) {
	const auto written = [&](size_t p_before, uint32_t p_reg, uint8_t p_lane) -> const dxbc::Instruction * {
		for (size_t i = p_before; i-- > 0;) {
			const dxbc::Instruction &ins = p_pixel.code[i];
			if (!ins.operands.empty() && ins.operands[0].is(dxbc::OperandType::Temp) &&
					ins.operands[0].index[0] == p_reg && ((ins.operands[0].write_mask() >> p_lane) & 1u) != 0) {
				return &ins;
			}
		}
		return nullptr;
	};
	const auto immediate = [](const dxbc::Operand &p_op, uint8_t p_lane) -> std::optional<float> {
		if (!p_op.is(dxbc::OperandType::Immediate32)) {
			return std::nullopt;
		}
		float f;
		std::memcpy(&f, &p_op.imm[p_op.components == 1 ? 0 : p_op.lane(p_lane)], 4);
		return p_op.negate ? -f : f;
	};
	for (size_t i = 0; i < p_pixel.code.size(); ++i) {
		const dxbc::Instruction &discard = p_pixel.code[i];
		if (!discard.is(dxbc::Op::Discard) || !discard.nonzero || discard.operands.empty() ||
				!discard.operands[0].is(dxbc::OperandType::Temp)) {
			continue;
		}
		const dxbc::Operand &flag = discard.operands[0];
		const dxbc::Instruction *test = written(i, flag.index[0], flag.lane(0));
		if (test == nullptr || !test->is(dxbc::Op::Lt) || test->operands.size() != 3 ||
				immediate(test->operands[2], 0) != 0.0f || !test->operands[1].is(dxbc::OperandType::Temp)) {
			continue;
		}
		const dxbc::Operand &value = test->operands[1];
		const dxbc::Instruction *shift = written(size_t(test - p_pixel.code.data()), value.index[0], value.lane(0));
		if (shift == nullptr || !shift->is(dxbc::Op::Add) || shift->operands.size() != 3) {
			continue;
		}
		const std::optional<float> offset = immediate(shift->operands[2], 0);
		const dxbc::Operand &alpha = shift->operands[1];
		if (!offset || !alpha.is(dxbc::OperandType::Temp)) {
			continue;
		}
		const dxbc::Instruction *source = written(size_t(shift - p_pixel.code.data()), alpha.index[0], alpha.lane(0));
		if (source != nullptr && source->is(dxbc::Op::Add) && source->operands.size() == 3 &&
				source->operands[1].is(dxbc::OperandType::Temp) && source->operands[2].is(dxbc::OperandType::Input)) {
			source = written(
					size_t(source - p_pixel.code.data()), source->operands[1].index[0], source->operands[1].lane(0));
		}
		if (source == nullptr || !source->is(dxbc::Op::Sample) || source->operands.size() < 3 ||
				!source->operands[2].is(dxbc::OperandType::Resource)) {
			continue;
		}
		return std::pair<float, uint32_t>(-*offset, source->operands[2].index[0]);
	}
	return std::nullopt;
}

bool writes_target(const dxbc::Program &p_pixel, uint32_t p_register) {
	return std::any_of(p_pixel.outputs.begin(), p_pixel.outputs.end(),
			[&](const dxbc::SignatureElement &p_e) { return p_e.name == "SV_Target" && p_e.reg == p_register; });
}

std::optional<std::array<float, 4>> constant_target(const dxbc::Program &p_pixel, uint32_t p_register) {
	std::array<float, 4> value{};
	uint8_t written = 0;
	for (const dxbc::Instruction &i : p_pixel.code) {
		if (i.operands.empty() || !i.operands[0].is(dxbc::OperandType::Output) ||
				i.operands[0].index[0] != p_register) {
			continue;
		}
		if (!i.is(dxbc::Op::Mov) || i.operands.size() != 2 || !i.operands[1].is(dxbc::OperandType::Immediate32)) {
			return std::nullopt;
		}
		const uint8_t mask = i.operands[0].write_mask();
		for (uint8_t lane = 0; lane < 4; ++lane) {
			if ((mask & (1u << lane)) == 0) {
				continue;
			}
			const uint32_t bits = i.operands[1].imm[i.operands[1].lane(lane)];
			std::memcpy(&value[lane], &bits, 4);
			written |= uint8_t(1u << lane);
		}
	}
	if ((written & 7u) != 7u || !std::isfinite(value[0]) || !std::isfinite(value[1]) || !std::isfinite(value[2])) {
		return std::nullopt;
	}
	return value;
}

struct FlatOutputs {
	bool gbuffer = false;
	std::optional<std::array<float, 4>> albedo;
	std::optional<std::array<float, 4>> emitted;

	void note(const dxbc::Program &p_pixel) {
		// INFERRED: a shader with no colour texture draws target 1's constant as a lit albedo, else a one-target solution's
		// colour unlit. Settle: such a shader drawn against retail.
		if (writes_target(p_pixel, 1)) {
			if (!gbuffer) {
				albedo = constant_target(p_pixel, 1);
			}
			gbuffer = true;
			return;
		}
		if (emitted || !writes_target(p_pixel, 0)) {
			return;
		}
		const std::optional<std::array<float, 4>> colour = constant_target(p_pixel, 0);
		if (colour && *colour != kDepthPassOutput) {
			emitted = colour;
		}
	}
};

}

struct LookResolver::FolderIndex {

	std::array<std::vector<std::pair<std::string, Candidate>>, kNeighbourClasses> classes;
};

const char *look_program_name(LookProgram p_program) {
	switch (p_program) {
		case LookProgram::Standard:
			return "standard";
		case LookProgram::CharacterBackdrop:
			return "character backdrop";
		case LookProgram::LightCone:
			return "light cone";
	}
	return "?";
}

const char *look_layer_role_name(LookLayerRole p_role) {
	switch (p_role) {
		case LookLayerRole::Base:
			return "base";
		case LookLayerRole::Lit:
			return "lit";
		case LookLayerRole::Noise:
			return "noise";
		case LookLayerRole::Flow:
			return "flow";
		case LookLayerRole::Mask:
			return "mask";
		case LookLayerRole::Dust:
			return "dust";
	}
	return "?";
}

const char *look_tier_name(LookTier p_tier) {
	switch (p_tier) {
		case LookTier::Parameter:
			return "parameter";
		case LookTier::Graph:
			return "graph";
		case LookTier::Neighbour:
			return "neighbour";
	}
	return "?";
}

std::optional<NameRole> suffix_role(std::string_view p_name) {
	size_t at = p_name.find_last_of("_/");
	std::string_view suffix = at == std::string_view::npos ? p_name : p_name.substr(at + 1);
	while (!suffix.empty() && std::isdigit(uint8_t(suffix.back()))) {
		suffix.remove_suffix(1);
	}
	if (listed(suffix, kMaskSuffixes)) {
		return NameRole{ kColor, 1 };
	}
	if (listed(suffix, kColorSuffixes)) {
		return NameRole{ kColor, 0 };
	}
	if (listed(suffix, kNormalSuffixes)) {
		return NameRole{ kNormal, 0 };
	}
	if (listed(suffix, kSpecularSuffixes)) {
		return NameRole{ kSpecular, 0 };
	}
	if (listed(suffix, kEmissiveSuffixes)) {
		return NameRole{ kEmissive, 0 };
	}
	return std::nullopt;
}

std::optional<NameRole> graph_role(std::string_view p_name) {
	if (std::optional<NameRole> r = suffix_role(p_name)) {
		return r;
	}

	std::string_view rest = last_part(p_name);
	for (size_t part = 0; part < kSuffixReach && !rest.empty(); ++part) {
		const size_t at = rest.rfind('_');
		const std::string_view piece = at == std::string_view::npos ? rest : rest.substr(at + 1);
		if (part > 0) {
			if (std::optional<NameRole> r = suffix_role(piece)) {
				return r;
			}
		}
		if (at == std::string_view::npos) {
			break;
		}
		rest = rest.substr(0, at);
	}
	for (const std::string &w : words(last_part(p_name))) {
		for (std::string_view stem : kUnnamedNotColour) {
			if (w == stem || (stem.size() > 3 && w.find(stem) != std::string::npos)) {
				return std::nullopt;
			}
		}
	}
	return NameRole{ kColor, kUnnamedQuality };
}

bool placeholder_texture(std::string_view p_name) {
	const std::vector<std::string> w = words(last_part(p_name));
	if (w.empty()) {
		return false;
	}
	return w.front().rfind(kPlaceholderPrefix, 0) == 0 || listed(std::string_view(w.front()), kPlaceholderWords);
}

bool mask_texture(std::string_view p_name) {
	const std::optional<NameRole> suffix = suffix_role(p_name);
	if (suffix && suffix->role == kColor && suffix->quality == 1) {
		return true;
	}
	const std::vector<std::string> w = words(last_part(p_name));
	return std::any_of(
			w.begin(), w.end(), [](const std::string &p_word) { return p_word.find("mask") != std::string::npos; });
}

bool shader_writes_subsurface(std::string_view p_shader) {
	const std::string name = to_lower_ascii(p_shader);
	return name.find("/characterroot_skin") != std::string::npos ||
			name.find("/characterroot_eye") != std::string::npos;
}

std::unique_ptr<LookResolver> LookResolver::open(const core::LevelMount &p_mount) {
	const Clock::time_point start = Clock::now();
	std::unique_ptr<LookResolver> out(new LookResolver());
	out->mount_ = &p_mount;
	std::vector<std::string> databases;
	for (const std::string &name : p_mount.res_names()) {
		const std::optional<core::ResInfo> info = p_mount.res_info(name);
		if (!info) {
			continue;
		}
		if (info->res_type == core::res::kResTypeDxTexture) {
			out->texture_names_.push_back(to_lower_ascii(name));
		} else if (info->res_type == kShaderDatabaseResType) {
			const std::string l = to_lower_ascii(name);
			if (l.size() >= 9 && l.compare(l.size() - 9, 9, "/shaderdb") == 0) {
				databases.push_back(name);
			}
		}
	}
	std::sort(out->texture_names_.begin(), out->texture_names_.end());
	out->texture_names_.erase(std::unique(out->texture_names_.begin(), out->texture_names_.end()), out->texture_names_.end());
	std::sort(databases.begin(), databases.end());
	std::vector<std::vector<SurfaceShader>> paths;
	for (const std::string &name : databases) {
		core::Result<std::pair<core::ResInfo, std::vector<uint8_t>>> res = p_mount.read_res(name);
		if (!res) {
			out->failures_.emplace_back(name, res.error().message);
			continue;
		}
		uint64_t work = 0;
		core::Result<std::vector<ShaderDatabase>> parsed = parse_shader_database(res->second, &work, true);
		out->stats_.shader_work += work;
		if (!parsed) {
			out->failures_.emplace_back(name, parsed.error().message);
			continue;
		}
		++out->stats_.shader_databases;
		if (parsed->empty()) {
			continue;
		}

		paths.push_back(std::move(parsed->front().shaders));
	}
	ShaderDatabase merged = merge_first_wins(std::move(paths));
	out->stats_.shaders = merged.shaders.size();
	out->shaders_ = ShaderLookup(std::move(merged));
	out->stats_.seconds_database = std::chrono::duration<double>(Clock::now() - start).count();
	return out;
}

LookResolver::LookResolver() : shader_params_(LookShaderParamSource::shared()) {
}
LookResolver::~LookResolver() = default;

LookResolver::LookResolver(ShaderLookup p_shaders, std::map<std::string, HeaderInfo> p_headers, std::vector<std::string> p_texture_names) :
		shaders_(std::move(p_shaders)), shader_params_(LookShaderParamSource::shared()),
		texture_names_(std::move(p_texture_names)) {
	for (auto &[name, info] : p_headers) {
		headers_.emplace(to_lower_ascii(name), info);
	}
	std::sort(texture_names_.begin(), texture_names_.end());
}

const LookResolver::HeaderInfo *LookResolver::header(const std::string &p_name) {
	const auto found = headers_.find(p_name);
	if (found != headers_.end()) {
		return found->second ? &*found->second : nullptr;
	}
	std::optional<HeaderInfo> info;
	if (mount_ != nullptr) {
		++stats_.texture_headers;
		core::Result<core::res::RawRes> raw = core::res::read_raw_res(*mount_, p_name);
		core::res::DxTexture texture;
		if (raw && raw->res_type == core::res::kResTypeDxTexture && core::res::DxTexture::parse(raw->bytes(), texture).ok()) {
			info = HeaderInfo{ texture.kind, texture.format, texture.is_srgb() };
		} else {
			++stats_.texture_headers_failed;
		}
	}
	const auto inserted = headers_.emplace(p_name, info).first;
	return inserted->second ? &*inserted->second : nullptr;
}

const std::vector<std::string> &LookResolver::folder(const std::string &p_folder) {
	if (!folders_built_) {
		folders_built_ = true;
		for (const std::string &name : texture_names_) {
			folders_[parent(name)].push_back(name);
		}
	}
	static const std::vector<std::string> kNone;
	const auto found = folders_.find(p_folder);
	return found == folders_.end() ? kNone : found->second;
}

const LookResolver::GraphInfo &LookResolver::graph_info(const SurfaceShader &p_shader) {
	const auto found = graphs_.find(&p_shader);
	if (found != graphs_.end()) {
		return *found->second;
	}
	auto info = std::make_unique<GraphInfo>();
	const SurfaceShader &s = p_shader;
	const auto hdr = [this](const std::string &p_name) { return header(p_name); };
	info->parameters.reserve(s.texture_parameters.size());
	for (size_t i = 0; i < s.texture_parameters.size(); ++i) {
		info->parameters.emplace_back(to_lower_ascii(s.texture_parameters[i].name), i);
	}
	std::stable_sort(info->parameters.begin(), info->parameters.end(), [](const auto &p_a, const auto &p_b) { return p_a.first < p_b.first; });
	std::vector<std::string> streamed;
	streamed.reserve(s.textures.size());
	for (size_t order = 0; order < s.textures.size(); ++order) {
		std::string name = to_lower_ascii(s.textures[order].name);
		if (const std::optional<NameRole> role = graph_role(name)) {
			std::optional<Candidate> c = make_candidate(hdr, name, role->role, Rank{ LookTier::Graph, role->quality, 0, false, order },
					Sampling{ s.textures[order].coord_type, s.textures[order].vertex_usage, s.textures[order].factor }, std::string());
			if (c && (c->role == kColor || c->role == kNormal)) {
				info->candidates.push_back(std::move(*c));
			}
		}
		streamed.push_back(std::move(name));
	}
	std::sort(streamed.begin(), streamed.end());
	for (size_t order = 0; order < s.sampled_textures.size(); ++order) {
		const std::string name = to_lower_ascii(s.sampled_textures[order]);
		if (std::binary_search(streamed.begin(), streamed.end(), name)) {
			continue;
		}
		if (const std::optional<NameRole> role = graph_role(name)) {
			std::optional<Candidate> c = make_candidate(hdr, name, role->role, Rank{ LookTier::Graph, role->quality, 0, true, order }, Sampling{}, std::string());
			if (c && (c->role == kColor || c->role == kNormal)) {
				info->candidates.push_back(std::move(*c));
			}
		}
	}
	stats_.resolve_work += s.texture_parameters.size() + s.textures.size() + s.sampled_textures.size() + s.solutions.size();
	stats_.graph_candidates_max = std::max(stats_.graph_candidates_max, info->candidates.size());
	if (info->candidates.size() > kLookMaxGraphCandidates) {
		stats_.graph_candidates_dropped += info->candidates.size() - kLookMaxGraphCandidates;
		info->candidates.resize(kLookMaxGraphCandidates);
	}
	info->double_sided = s.double_sided();
	return *graphs_.emplace(&p_shader, std::move(info)).first->second;
}

const LookResolver::FolderIndex &LookResolver::folder_index(const std::string &p_folder) {
	const auto found = folder_indices_.find(p_folder);
	if (found != folder_indices_.end()) {
		return *found->second;
	}
	auto index = std::make_unique<FolderIndex>();
	const auto hdr = [this](const std::string &p_name) { return header(p_name); };
	const std::vector<std::string> &names = folder(p_folder);
	for (const std::string &name : names) {
		const std::optional<NameRole> role = suffix_role(name);
		if (!role || role->quality != 0) {
			continue;
		}
		std::optional<Candidate> c = make_candidate(hdr, name, role->role, Rank{ LookTier::Neighbour, 0, 0, false, 0 }, Sampling{}, std::string());
		if (!c) {
			continue;
		}
		if (const std::optional<size_t> k = neighbour_class(*c)) {
			index->classes[*k].emplace_back(std::string(last_part(c->texture.name)), std::move(*c));
		}
	}
	for (auto &list : index->classes) {
		std::stable_sort(list.begin(), list.end(), [](const auto &p_a, const auto &p_b) { return p_a.first < p_b.first; });
	}
	stats_.resolve_work += names.size();
	return *folder_indices_.emplace(p_folder, std::move(index)).first->second;
}

namespace {

// SOURCE: notes R21-EN-forward32 A6, A7, B4 and checker 1, 2, 16: a pass-0 forward solution carries the key's
// object-lighting byte (0 None, 1 LightProbe, 2 LightMap); the matching variant is preferred over any other.
// STAND-IN: exact before instanced, then state-less heuristics, then mismatched variants; Settle: every shader
// database parsed with its solution states and every exact variant translated.
int forward_solution_rank(const ShaderSolution &p_solution, LookLighting p_lighting) {
	if (!p_solution.pixel_program || !p_solution.vertex_program) {
		return 99;
	}
	const core::Result<dxbc::Program> pixel = dxbc::parse(*p_solution.pixel_program);
	const core::Result<dxbc::Program> vertex = dxbc::parse(p_solution.vertex_program->bytes);
	if (!pixel || !vertex) {
		return 99;
	}
	const int late =
			vertex->binding(dxbc::BindingType::Texture, std::string_view("instanceVectorBuffer")) != nullptr ? 50 : 0;
	if (p_solution.pass != 0xFF) {
		if (p_solution.pass != 0) {
			return 90 + late;
		}
		const LookLighting got = LookLighting(std::min<uint8_t>(p_solution.object_lighting, 2));
		if (got == p_lighting) {
			return late;
		}
		const bool near = (got == LookLighting::LightProbe && p_lighting == LookLighting::LightMap) ||
				(got == LookLighting::None && p_lighting == LookLighting::LightProbe) ||
				(got == LookLighting::LightProbe && p_lighting == LookLighting::None);
		return 70 + (late != 0 ? 10 : 0) + (near ? 0 : 2);
	}
	const bool light_map = pixel->binding(dxbc::BindingType::Texture, kLightMapLumaBinding) != nullptr;
	if (late != 0 || (light_map && p_lighting != LookLighting::LightMap)) {
		return 64;
	}
	if (light_map) {
		return 60;
	}
	const bool probe = std::any_of(
			pixel->constant_buffers.begin(), pixel->constant_buffers.end(), [](const dxbc::ConstantBuffer &p_cb) {
				return std::any_of(p_cb.variables.begin(), p_cb.variables.end(),
						[](const dxbc::Variable &p_v) { return p_v.name == "lightProbeShR"; });
			});
	return probe == (p_lighting != LookLighting::None) ? 61 : 62;
}

// SOURCE: notes R21-EN-forward32 B2 and checker 16: the pass-5 additive glow solution is surface type 4,
// TransparentDecal, blend Additive, object-lighting 0; the rigid/skinned solutions precede the instanced ones.
int glow_solution_rank(const ShaderSolution &p_solution) {
	if (!p_solution.pixel_program || !p_solution.vertex_program) {
		return 99;
	}
	if (p_solution.pass != 5 || p_solution.surface_type != SurfaceShaderType::TransparentDecal ||
			p_solution.blend_mode != 1 || p_solution.object_lighting != 0) {
		return 98;
	}
	const core::Result<dxbc::Program> vertex = dxbc::parse(p_solution.vertex_program->bytes);
	if (!vertex) {
		return 99;
	}
	return vertex->binding(dxbc::BindingType::Texture, std::string_view("instanceVectorBuffer")) != nullptr ? 4 : 0;
}

}

LookResolver::ProgramInfo &LookResolver::program_info(const SurfaceShader &p_shader, LookLighting p_lighting,
		bool p_glow, bool p_viewmodel, bool p_uv_scroll) {
	// SOURCE: notes R19-MT-edgedec D6: the two MP_007 facade edge shaders are edgedec_shader_normal (name hash
	// 0xd8cc688b) and edgedec_destrvolume_shader (0x7f376da4), both with an English LightMap solution.
	constexpr uint32_t kEdgeNormalShaderHash = 0xd8cc688bu;
	constexpr uint32_t kEdgeDestrvolumeShaderHash = 0x7f376da4u;
	const bool edge = p_shader.name_hash == kEdgeNormalShaderHash || p_shader.name_hash == kEdgeDestrvolumeShaderHash;
	const bool decal = p_shader.surface_type == SurfaceShaderType::TransparentDecal;
	// SOURCE: notes R17-EN-lm-decals D1, D2 and TV1, checker-confirmed: a decal keeps the target 3 under it, so its
	// translated program is a deferred decal lit by the instance's light map or probe instead of unshaded.
	const ProgramTarget target = p_glow ? ProgramTarget::Forward
			: decal ? ProgramTarget::DeferredDecal
			: is_transparent(p_shader.surface_type) ? ProgramTarget::Forward : ProgramTarget::Deferred;
	const bool forward = target == ProgramTarget::Forward;
	const uint8_t variant_key = forward && !p_glow ? uint8_t(p_lighting) : 0;
	const auto key = std::make_tuple(&p_shader, variant_key, p_glow, p_viewmodel, p_uv_scroll);
	const auto found = programs_.find(key);
	if (found != programs_.end()) {
		return *found->second;
	}
	const Clock::time_point start = Clock::now();
	auto info = std::make_unique<ProgramInfo>();
	info->target = target;
	info->shader = &p_shader;
	info->lighting = p_lighting;
	info->glow = p_glow;
	info->viewmodel = p_viewmodel;
	info->uv_scroll = p_uv_scroll;
	info->edge_decoration = edge;
	info->light_map_variant = info->target == ProgramTarget::Deferred
			? (edge || has_light_map_variant(p_shader))
			: info->target == ProgramTarget::DeferredDecal;
	const uint32_t target_register =
			info->target == ProgramTarget::Deferred || info->target == ProgramTarget::DeferredDecal ? 1u : 0u;
	const auto finish = [&]() -> ProgramInfo & {
		++(info->refusal.empty() ? stats_.programs_translated : stats_.programs_refused);
		stats_.seconds_programs += std::chrono::duration<double>(Clock::now() - start).count();
		return *programs_.emplace(key, std::move(info)).first->second;
	};
	constexpr std::string_view kTexturePrefix = "texture_";
	constexpr std::string_view kNoTexturedSolution = "no solution draws its target with a texture";
	constexpr std::string_view kNoTargetSolution = "no solution writes its target";
	std::string last(kNoTexturedSolution);
	std::optional<TranslatedProgram> probe;
	FlatOutputs flat;
	const auto finish_flat = [&]() {
		if (info->target != ProgramTarget::Deferred) {
			return;
		}
		const std::optional<std::array<float, 4>> &colour = flat.gbuffer ? flat.albedo : flat.emitted;
		if (colour) {
			info->flat_colour = std::array<float, 3>{ (*colour)[0], (*colour)[1], (*colour)[2] };
			info->flat_unlit = !flat.gbuffer;
		}
	};
	std::vector<const ShaderSolution *> order;
	for (const ShaderSolution &s : p_shader.solutions) {
		order.push_back(&s);
	}
	if (info->target == ProgramTarget::Forward) {
		std::vector<int> rank;
		for (const ShaderSolution *s : order) {
			rank.push_back(info->glow ? glow_solution_rank(*s) : forward_solution_rank(*s, p_lighting));
		}
		std::vector<size_t> at(order.size());
		for (size_t i = 0; i < at.size(); ++i) {
			at[i] = i;
		}
		std::stable_sort(at.begin(), at.end(), [&](size_t p_a, size_t p_b) { return rank[p_a] < rank[p_b]; });
		std::vector<const ShaderSolution *> sorted;
		for (size_t i : at) {
			if (rank[i] < 90) {
				sorted.push_back(order[i]);
			}
		}
		order = std::move(sorted);
	}
	// SOURCE: notes R21-EN-forward32 A6, A7 and B4: the sorter looks up the pass and object-lighting bytes in the
	// shader's solution table, so the matching solution is chosen; a draw without a matching key draws nothing.
	// STAND-IN: when no exact solution translates, the nearest variant is tried; state-less solutions take the first.
	// Settle: every shader database parsed with its solution states and the exact variant's vertex inputs mapped.
	for (const ShaderSolution *solution : order) {
		const ShaderSolution &s = *solution;
		if (!s.pixel_program || !s.vertex_program) {
			continue;
		}
		core::Result<dxbc::Program> pixel = dxbc::parse(*s.pixel_program);
		if (!pixel) {
			last = pixel.error().message;
			continue;
		}
		if (edge) {
			// SOURCE: notes R19-MT-edgedec D6 and checker: the LightMap solution binds the luma (t4) and chroma (t3)
			// light-map textures with the four per-instance half4 vertex inputs; the other solutions are probe passes.
			bool luma = false;
			for (const dxbc::Binding &b : pixel->bindings) {
				luma = luma || (b.type == uint32_t(dxbc::BindingType::Texture) &&
									   core::iequals_ascii(b.name, "texture_lightmapIrradianceLuma"));
			}
			if (!luma) {
				continue;
			}
		}
		flat.note(*pixel);
		if (!info->alpha_cut && writes_target(*pixel, target_register)) {
			if (const std::optional<std::pair<float, uint32_t>> cut = discard_cut(*pixel)) {
				info->alpha_cut = cut->first;
				if (s.pixel_constants) {
					for (const auto &[slot, name] : s.pixel_constants->textures) {
						if ((slot & kTextureSlotRegister) == cut->second) {
							info->alpha_cut_texture = ProgramBinding{ to_lower_ascii(name), std::string() };
						}
					}
				}
				const dxbc::Binding *bound = pixel->binding(dxbc::BindingType::Texture, cut->second);
				if (info->alpha_cut_texture.name.empty() && bound != nullptr &&
						bound->name.rfind(kTexturePrefix, 0) == 0 &&
						p_shader.parameter(bound->name.substr(kTexturePrefix.size())) != nullptr) {
					info->alpha_cut_texture =
							ProgramBinding{ std::string(), bound->name.substr(kTexturePrefix.size()) };
				}
			}
		}
		const bool target_written =
				std::any_of(pixel->outputs.begin(), pixel->outputs.end(), [&](const dxbc::SignatureElement &p_e) {
					return p_e.name == "SV_Target" && p_e.reg == target_register;
				});
		const bool samples = std::any_of(pixel->code.begin(), pixel->code.end(),
				[](const dxbc::Instruction &p_i) { return p_i.is(dxbc::Op::Sample); });
		// SOURCE: notes R17-MT-programs P6 and its checker: a G-buffer shader whose solution writes only target 0 is
		// unlit emission (LED signs, runway lights).
		const bool emissive = !target_written && info->target == ProgramTarget::Deferred && !writes_gbuffer(p_shader) &&
				samples &&
				std::all_of(pixel->outputs.begin(), pixel->outputs.end(),
						[](const dxbc::SignatureElement &p_e) { return p_e.name != "SV_Target" || p_e.reg == 0; }) &&
				std::any_of(pixel->outputs.begin(), pixel->outputs.end(),
						[](const dxbc::SignatureElement &p_e) { return p_e.name == "SV_Target" && p_e.reg == 0; });
		if (!target_written && !emissive) {
			last = last == kNoTexturedSolution ? kNoTargetSolution : last;
			continue;
		}
		info->emissive = emissive;
		// INFERRED: a forward solution that samples nothing and writes a constant is a depth or shadow pass's.
		// Settle: those solutions' passes read.
		if (!info->glow && !samples && info->target != ProgramTarget::Deferred && constant_target(*pixel, 0)) {
			continue;
		}
		core::Result<dxbc::Program> vertex = dxbc::parse(s.vertex_program->bytes);
		if (!vertex) {
			last = vertex.error().message;
			continue;
		}
		info->solution = &s;
		if (info->target == ProgramTarget::Forward && !info->glow && s.pass != 0xFF) {
			info->lighting = LookLighting(std::min<uint8_t>(s.object_lighting, 2));
		}
		info->pixel = std::move(*pixel);
		info->vertex = std::move(*vertex);
		info->bindings.clear();
		info->defaults.clear();
		if (s.pixel_constants) {
			for (const auto &[slot, name] : s.pixel_constants->textures) {
				info->bindings[slot & kTextureSlotRegister] = ProgramBinding{ to_lower_ascii(name), std::string() };
			}
			info->defaults = s.pixel_constants->values;
			// SOURCE: notes R17-MT-programs P0 and its checker: the parameter list binds a material texture to its
			// register; the program's own resource names (texture_Texture) are not parameter names.
			for (const ShaderParameterBinding &p : s.pixel_constants->parameters) {
				const dxbc::Binding *bound = info->pixel.binding(dxbc::BindingType::Texture, p.reg);
				if (p.flags == 0 && bound != nullptr && info->bindings.count(p.reg) == 0 &&
						p_shader.parameter(p.name) != nullptr) {
					info->bindings[p.reg] = ProgramBinding{ std::string(), p_shader.parameter(p.name)->name };
				}
			}
		}
		for (const dxbc::Binding &b : info->pixel.bindings) {
			if (b.type != uint32_t(dxbc::BindingType::Texture) || info->bindings.count(b.bind_point) != 0 ||
					b.name.rfind(kTexturePrefix, 0) != 0 || terrain_page_atlas(b.name) >= 0) {
				continue;
			}
			const std::string parameter = b.name.substr(kTexturePrefix.size());
			const bool global = b.name == kSkyEnvmapBinding ||
					std::any_of(kLightMapBindings.begin(), kLightMapBindings.end(),
							[&](const auto &p_global) { return b.name == p_global.first; });
			if (p_shader.parameter(parameter) != nullptr) {
				info->bindings[b.bind_point] = ProgramBinding{ std::string(), parameter };
			} else if ((info->target == ProgramTarget::Forward || info->target == ProgramTarget::DeferredDecal) &&
					!global) {
				info->bindings[b.bind_point] = ProgramBinding{ std::string(), parameter, true };
			}
		}
		ProgramAnalysis analysis;
		core::Result<TranslatedProgram> t = translate(*info, 0, &analysis);
		if (analysis.sliced && (t || !info->analysis.sliced)) {
			info->analysis = analysis;
			info->mask_bindings.clear();
			for (uint32_t reg : analysis.mask_only) {
				const auto b = info->bindings.find(reg);
				if (b != info->bindings.end()) {
					info->mask_bindings.push_back(b->second);
				}
			}
		}
		if (t) {
			probe = std::move(*t);
			break;
		}
		last = t.error().message;
	}
	finish_flat();
	if (!probe) {
		info->solution = nullptr;
		info->refusal = last;
		return finish();
	}
	info->used = probe->textures;
	info->cubes = probe->cubes;
	info->arrays = probe->arrays;
	info->variants.emplace(0, std::make_shared<GraphProgram>(GraphProgram{ std::move(*probe) }));
	return finish();
}

void LookResolver::set_shader_params(std::vector<LookShaderParam> p_params) {
	// WHY: every resolver reads the one shared source, so a level's entries reach vehicles, viewmodels and effects too.
	shader_params_->set(std::move(p_params), std::vector<std::string>());
}

core::Result<TranslatedProgram> LookResolver::translate(
		const ProgramInfo &p_info, uint64_t p_srgb, ProgramAnalysis *r_analysis) {
	std::vector<uint32_t> registers;
	for (const auto &[reg, binding] : p_info.bindings) {
		registers.push_back(reg);
	}
	ProgramRequest request;
	request.pixel = &p_info.pixel;
	request.vertex = &p_info.vertex;
	request.vertex_formats = p_info.solution->vertex_program->element_formats;
	request.vertex_lanes = p_info.solution->vertex_program->element_lanes;
	request.bound_textures = registers;
	request.target = p_info.target;
	request.blend = solution_program_blend(p_info.solution->blend_mode);
	request.transparent_list = p_info.target == ProgramTarget::Forward;
	if (request.transparent_list) {
		request.engine_globals = {};
	}
	// SOURCE: notes R13-VG-leaf-srgb S1 and S2: an sRGB texture is sampled through its sRGB view when the solution's
	// flags ask for sRGB views and TextureGammaCorrectionEnable is on.
	request.sky_envmap_srgb_views = kTextureGammaCorrectionEnable && (p_info.solution->flags & kSolutionSrgbViews) != 0;
	request.double_sided = (p_info.solution->flags & kSolutionCullNone) != 0;
	request.light_map_variant = p_info.light_map_variant;
	request.viewmodel = p_info.viewmodel;
	request.emissive = p_info.emissive;
	request.edge_decoration = p_info.edge_decoration;
	request.decal_surface_light = p_info.target == ProgramTarget::DeferredDecal;
	request.uv_offset = p_info.uv_scroll;
	// SOURCE: notes R15-VG-stencil S1 and S2, checker-confirmed: the Simple geometry pass alone writes stencil 1, and
	// the fixup lights those pixels' targets 2 and 3 (R15-VG-gbuf3 F2).
	// INFERRED: the Simple pass draws the OpaqueAlphaTestSimple surfaces (pass mask 8, inferred-strong in S4).
	// Settle: the pass category mask's consumer read (notes R15-VG-stencil and R17-VG-leafdata Not found).
	// SOURCE: notes R5-VG1 5: TranslucencyLightingEnable is on unless a settings file turns it off.
	request.translucent = p_info.shader->surface_type == SurfaceShaderType::OpaqueAlphaTestSimple;
	request.texture_usage = [&](uint32_t p_reg) -> uint32_t {
		const auto b = p_info.bindings.find(p_reg);
		if (b == p_info.bindings.end()) {
			return 0;
		}
		if (!b->second.parameter.empty()) {
			const ShaderTextureParameter *parameter = p_info.shader->parameter(b->second.parameter);
			return parameter != nullptr && parameter->coord_type != kCoordWorld ? parameter->vertex_usage : 0;
		}
		for (const ShaderTexture &t : p_info.shader->textures) {
			if (core::iequals_ascii(t.name, b->second.name)) {
				return t.coord_type != kCoordWorld ? t.vertex_usage : 0;
			}
		}
		return 0;
	};
	const std::vector<uint32_t> &used = p_info.used;
	request.srgb = [&](uint32_t p_reg) {
		const auto at = std::find(used.begin(), used.end(), p_reg);
		return at != used.end() && ((p_srgb >> size_t(at - used.begin())) & 1u) != 0;
	};
	request.analysis = r_analysis;
	use_shader_param_globals(request, shader_params_);
	return translate_program(request);
}

void use_shader_param_globals(ProgramRequest &r_request, const std::shared_ptr<LookShaderParamSource> &p_source) {
	r_request.external_global = [p_source](std::string_view p_name) -> std::string {
		if (p_source == nullptr || !p_source->declares(p_name)) {
			return std::string();
		}
		return look_shader_param_global_name(p_name);
	};
}

void LookResolver::attach_program(LookMaterial &r_out, const SurfaceShader &p_shader, const MaterialSlot &p_slot,
		LookPrograms p_programs, LookLighting p_lighting, bool p_viewmodel, bool p_uv_scroll) {
	const bool deferred = p_programs == LookPrograms::Deferred;
	ProgramInfo &info = program_info(p_shader, p_lighting, false, p_viewmodel, p_uv_scroll);
	r_out.light_map_variant = info.light_map_variant;
	// SOURCE: notes R21-EN-forward32 A6: the object-lighting variant is a forward-key field; G-buffer and decal
	// programs carry both variants in one translated program.
	r_out.lighting = info.target == ProgramTarget::Forward && !info.glow ? info.lighting : LookLighting::LightProbe;
	if (!r_out.color) {
		r_out.flat_colour = info.flat_colour;
		r_out.flat_unlit = info.flat_colour && info.flat_unlit;
	}
	const ProgramBinding &cut = info.alpha_cut_texture;
	const std::string cut_name = cut.parameter.empty() ? cut.name : to_lower_ascii(p_slot.texture(cut.parameter));
	if (info.alpha_cut && r_out.color && !cut_name.empty() && r_out.color->name == cut_name) {
		r_out.alpha_cut = info.alpha_cut;
	}
	if (!info.refusal.empty()) {
		r_out.graph_refusal = info.refusal;
		for (const ProgramBinding &b : info.mask_bindings) {
			const std::string name = b.parameter.empty() ? b.name : to_lower_ascii(p_slot.texture(b.parameter));
			r_out.graph_mask_colour = r_out.graph_mask_colour || (r_out.color && r_out.color->name == name);
		}
		return;
	}
	std::vector<std::string> textures;
	std::vector<std::string> parameters;
	// SOURCE: notes R13-VG-leaf-srgb S1 and S2: a texture whose header says sRGB is sampled through its sRGB view only
	// when the solution's flags ask for sRGB views and TextureGammaCorrectionEnable is on; otherwise raw.
	const bool srgb_views = kTextureGammaCorrectionEnable && info.solution != nullptr &&
			(info.solution->flags & kSolutionSrgbViews) != 0;
	uint64_t srgb = 0;
	uint64_t header_srgb = 0;
	for (size_t i = 0; i < info.used.size(); ++i) {
		const ProgramBinding &b = info.bindings.at(info.used[i]);
		parameters.push_back(b.parameter.empty() ? b.name : b.parameter);
		std::string name = b.parameter.empty() ? b.name : to_lower_ascii(p_slot.texture(b.parameter));
		const bool cube = std::find(info.cubes.begin(), info.cubes.end(), info.used[i]) != info.cubes.end();
		const bool array = std::find(info.arrays.begin(), info.arrays.end(), info.used[i]) != info.arrays.end();
		// SOURCE: notes R22-EN-fxmesh checker 22: cenvmap's Texture7 binds the material's one unlisted slot texture
		// EnvMapTofARGB8888 (MP_Subway levels/mp_subway/lighting/env_02_256_d) at point 4 or 8 with the cube env sample.
		if (name.empty() && b.unlisted) {
			std::vector<std::string> unclaimed;
			for (const auto &[parameter, texture] : p_slot.textures) {
				const bool claimed = std::any_of(info.bindings.begin(), info.bindings.end(), [&](const auto &p_bound) {
					return core::iequals_ascii(p_bound.second.parameter, parameter) ||
							(!p_bound.second.name.empty() && p_bound.second.name == to_lower_ascii(texture));
				});
				if (!claimed && !texture.empty()) {
					unclaimed.push_back(to_lower_ascii(texture));
				}
			}
			name = unclaimed.size() == 1 ? unclaimed.front() : std::string();
		}
		// INFERRED: a texture parameter the slot leaves unset binds zero. Settle: such a slot drawn against retail.
		if (deferred && name.empty() && !b.parameter.empty() && !b.unlisted && !cube) {
			textures.push_back(name);
			continue;
		}
		const HeaderInfo *h = name.empty() ? nullptr : header(name);
		const core::res::TextureKind kind = cube ? core::res::TextureKind::Cube
				: array && info.target == ProgramTarget::DeferredDecal ? core::res::TextureKind::Array2D
																		 : core::res::TextureKind::Texture2D;
		if (h == nullptr || h->kind != kind) {
			const auto kind_name = [](core::res::TextureKind p_kind) -> const char * {
				switch (p_kind) {
				case core::res::TextureKind::Cube:
					return "cube";
				case core::res::TextureKind::Volume:
					return "3D volume";
				case core::res::TextureKind::Array2D:
					return "2D array";
				case core::res::TextureKind::Array1D:
					return "1D array";
				case core::res::TextureKind::Texture1D:
					return "1D";
				case core::res::TextureKind::CubeArray:
					return "cube array";
				case core::res::TextureKind::Texture2D:
					break;
				}
				return "2D";
			};
			r_out.graph_refusal = "texture " + (b.parameter.empty() ? name : b.parameter + " " + name) + " is a " +
					(h != nullptr ? kind_name(h->kind) : "missing") + " texture, not a " + kind_name(kind) + " texture";
			return;
		}
		srgb |= h->srgb && srgb_views ? uint64_t(1) << i : 0;
		header_srgb |= h->srgb ? uint64_t(1) << i : 0;
		textures.push_back(name);
	}
	bool mask_colour = false;
	for (const ProgramBinding &b : info.mask_bindings) {
		const std::string name = b.parameter.empty() ? b.name : to_lower_ascii(p_slot.texture(b.parameter));
		mask_colour = mask_colour || (r_out.color && r_out.color->name == name);
	}
	const bool pages = !info.variants.empty() && info.variants.begin()->second->translated.terrain_pages;
	const bool lanes = deferred && (r_out.blend != LookBlend::AlphaTest || info.alpha_cut);
	// WHY: the plain look decodes its colour as the header says, so a raw view of an sRGB texture keeps the program.
	if (info.target == ProgramTarget::Deferred && !info.emissive && !mask_colour && !pages && !lanes &&
			textures.size() == 1 && srgb == header_srgb && r_out.color && textures.front() == r_out.color->name) {
		r_out.graph_plain = true;
		return;
	}
	if (info.target == ProgramTarget::Deferred && !mask_colour && !pages && !deferred) {
		return;
	}
	auto variant = info.variants.find(srgb);
	if (variant == info.variants.end()) {
		core::Result<TranslatedProgram> t = translate(info, srgb);
		if (!t) {
			r_out.graph_refusal = t.error().message;
			return;
		}
		variant = info.variants.emplace(srgb, std::make_shared<GraphProgram>(GraphProgram{ std::move(*t) })).first;
	}
	std::vector<std::array<float, 4>> constants;
	for (const ProgramConstant &c : variant->second->translated.constants) {
		std::array<float, 4> v{};
		for (size_t lane = 0; lane < 4; ++lane) {
			const ProgramConstantLane &l = c.lanes[lane];
			if (l.value.empty() || l.engine) {
				continue;
			}
			const std::array<float, 4> *given = p_slot.vector(l.value);
			// SOURCE: notes R17-VE-post P9 and its checker: a ShaderParams entry is a global shader constant set
			// every frame, so a shader declaring external_<name> takes it from the global (translated above).
			const std::vector<LookShaderParam> params = shader_params_ != nullptr ? shader_params_->params() : std::vector<LookShaderParam>();
			const auto param = std::find_if(params.begin(), params.end(),
					[&](const LookShaderParam &p_p) { return core::iequals_ascii(p_p.name, l.value); });
			const auto fallback = std::find_if(info.defaults.begin(), info.defaults.end(),
					[&](const ShaderValue &p_v) { return core::iequals_ascii(p_v.name, l.value); });
			if (given == nullptr && param == params.end() && fallback == info.defaults.end()) {
				r_out.graph_refusal = "constant " + l.value + " has no value";
				return;
			}
			v[lane] = given != nullptr				? (*given)[l.component]
					: param != params.end()			? param->value[l.component]
													: fallback->value[l.component];
		}
		constants.push_back(v);
	}
	r_out.graph = variant->second;
	r_out.graph_textures = std::move(textures);
	r_out.graph_parameters = std::move(parameters);
	r_out.graph_constants = std::move(constants);
}

// SOURCE: notes R21-EN-forward32 B1 to B4 and checker 15 to 23: an opaque shader with a pass-5 additive type-4
// solution draws a second, unshaded, unfogged additive pass; constants and textures come from that solution.
void LookResolver::attach_glow(
		LookMaterial &r_out, const SurfaceShader &p_shader, const MaterialSlot &p_slot, bool p_viewmodel) {
	if (is_transparent(p_shader.surface_type)) {
		return;
	}
	const bool eligible = std::any_of(p_shader.solutions.begin(), p_shader.solutions.end(),
			[](const ShaderSolution &p_s) {
				return p_s.pass == 5 && p_s.surface_type == SurfaceShaderType::TransparentDecal &&
						p_s.blend_mode == 1;
			});
	if (!eligible) {
		return;
	}
	ProgramInfo &info = program_info(p_shader, LookLighting::LightProbe, true, p_viewmodel);
	if (!info.refusal.empty() || info.solution == nullptr || info.variants.empty()) {
		r_out.glow_refusal = info.refusal.empty() ? "no pass-5 additive solution translated" : info.refusal;
		return;
	}
	std::vector<std::string> textures;
	std::vector<std::array<float, 4>> constants;
	const bool srgb_views = kTextureGammaCorrectionEnable && (info.solution->flags & kSolutionSrgbViews) != 0;
	uint64_t srgb = 0;
	for (size_t i = 0; i < info.used.size(); ++i) {
		const ProgramBinding &b = info.bindings.at(info.used[i]);
		std::string name = b.parameter.empty() ? b.name : to_lower_ascii(p_slot.texture(b.parameter));
		if (name.empty() && b.unlisted) {
			std::vector<std::string> unclaimed;
			for (const auto &[parameter, texture] : p_slot.textures) {
				const bool claimed = std::any_of(info.bindings.begin(), info.bindings.end(), [&](const auto &p_bound) {
					return core::iequals_ascii(p_bound.second.parameter, parameter) ||
							(!p_bound.second.name.empty() && p_bound.second.name == to_lower_ascii(texture));
				});
				if (!claimed && !texture.empty()) {
					unclaimed.push_back(to_lower_ascii(texture));
				}
			}
			name = unclaimed.size() == 1 ? unclaimed.front() : std::string();
		}
		const HeaderInfo *h = name.empty() ? nullptr : header(name);
		const bool cube = std::find(info.cubes.begin(), info.cubes.end(), info.used[i]) != info.cubes.end();
		const core::res::TextureKind kind = cube ? core::res::TextureKind::Cube : core::res::TextureKind::Texture2D;
		if (h == nullptr || h->kind != kind) {
			r_out.glow_refusal = "glow texture " + (b.parameter.empty() ? name : b.parameter + " " + name) +
					" is missing or the wrong kind";
			return;
		}
		srgb |= h->srgb && srgb_views ? uint64_t(1) << i : 0;
		textures.push_back(name);
	}
	for (const ProgramConstant &c : info.variants.begin()->second->translated.constants) {
		std::array<float, 4> v{};
		for (size_t lane = 0; lane < 4; ++lane) {
			const ProgramConstantLane &l = c.lanes[lane];
			if (l.value.empty() || l.engine) {
				continue;
			}
			const std::array<float, 4> *given = p_slot.vector(l.value);
			const std::vector<LookShaderParam> params =
					shader_params_ != nullptr ? shader_params_->params() : std::vector<LookShaderParam>();
			const auto param = std::find_if(params.begin(), params.end(),
					[&](const LookShaderParam &p_p) { return core::iequals_ascii(p_p.name, l.value); });
			const auto fallback = std::find_if(info.defaults.begin(), info.defaults.end(),
					[&](const ShaderValue &p_v) { return core::iequals_ascii(p_v.name, l.value); });
			if (given == nullptr && param == params.end() && fallback == info.defaults.end()) {
				r_out.glow_refusal = "glow constant " + l.value + " has no value";
				return;
			}
			v[lane] = given != nullptr				? (*given)[l.component]
					: param != params.end()			? param->value[l.component]
													: fallback->value[l.component];
		}
		constants.push_back(v);
	}
	auto variant = info.variants.find(srgb);
	if (variant == info.variants.end()) {
		core::Result<TranslatedProgram> t = translate(info, srgb);
		if (!t) {
			r_out.glow_refusal = t.error().message;
			return;
		}
		variant = info.variants.emplace(srgb, std::make_shared<GraphProgram>(GraphProgram{ std::move(*t) })).first;
	}
	r_out.glow = variant->second;
	r_out.glow_textures = std::move(textures);
	r_out.glow_constants = std::move(constants);
}

bool LookResolver::writes_gbuffer(const SurfaceShader &p_shader) {
	const auto known = gbuffer_writers_.find(&p_shader);
	if (known != gbuffer_writers_.end()) {
		return known->second;
	}
	bool writes = false;
	for (const ShaderSolution &s : p_shader.solutions) {
		if (!s.pixel_program) {
			continue;
		}
		const core::Result<dxbc::Program> pixel = dxbc::parse(*s.pixel_program);
		if (pixel && writes_target(*pixel, kGbufferSpecularTarget)) {
			writes = true;
			break;
		}
	}
	gbuffer_writers_[&p_shader] = writes;
	return writes;
}

LookMaterial LookResolver::resolve(const MaterialSlot &p_slot, std::string_view p_mesh, LookPrograms p_programs,
		LookLighting p_lighting, bool p_viewmodel, bool p_uv_scroll) {
	const Clock::time_point start = Clock::now();
	const bool viewmodel = p_viewmodel || viewmodel_;
	LookMaterial out;
	std::vector<std::string> shader_names;
	for (const std::string *name : { &p_slot.variation_shader, &p_slot.shader }) {
		if (!name->empty() && (shader_names.empty() || shader_names.back() != to_lower_ascii(*name))) {
			shader_names.push_back(to_lower_ascii(*name));
		}
	}
	for (const std::string &name : shader_names) {
		if (contains_any(name, kUndrawnShaders)) {
			out.drawn = false;
			return out;
		}
	}
	std::vector<const SurfaceShader *> graphs;
	for (const std::string &name : shader_names) {
		graphs.push_back(shaders_.by_name(name));
	}
	const SurfaceShader *shader = nullptr;
	for (const SurfaceShader *g : graphs) {
		if (g != nullptr) {
			shader = g;
			break;
		}
	}
	out.shader_in_database = shader != nullptr;
	const std::string shader_name = shader_names.empty() ? std::string() : shader_names.front();

	std::vector<Candidate> candidates;
	const auto hdr = [this](const std::string &p_name) { return header(p_name); };
	const GraphInfo *shader_info = shader != nullptr ? &graph_info(*shader) : nullptr;

	for (const auto &[parameter, texture] : p_slot.textures) {
		const std::string name = to_lower_ascii(parameter);
		const std::optional<std::pair<uint8_t, size_t>> role = parameter_role(name);
		if (!role) {
			continue;
		}
		Sampling sampling;
		if (shader_info != nullptr) {
			const auto known = std::lower_bound(shader_info->parameters.begin(), shader_info->parameters.end(), name,
					[](const std::pair<std::string, size_t> &p_e, const std::string &p_name) { return p_e.first < p_name; });
			if (known != shader_info->parameters.end() && known->first == name) {
				const ShaderTextureParameter &p = shader->texture_parameters[known->second];
				sampling = Sampling{ p.coord_type, p.vertex_usage, p.factor };
			}
		}
		if (std::optional<Candidate> c = make_candidate(hdr, texture, role->first, Rank{ LookTier::Parameter, 0, 0, false, role->second }, sampling, parameter)) {
			candidates.push_back(std::move(*c));
		}
		++stats_.resolve_work;
	}

	for (size_t g = 0; g < graphs.size(); ++g) {
		if (graphs[g] == nullptr) {
			continue;
		}
		for (const Candidate &c : graph_info(*graphs[g]).candidates) {
			candidates.push_back(c);
			candidates.back().rank.graph = g;
			++stats_.resolve_work;
		}
	}

	// STAND-IN: for a shader the database lacks, the colour is a texture named like the mesh in the shader's or the mesh's
	// folder. Settle: those shaders found in a database.
	const bool missing_graph = graphs.empty() || std::any_of(graphs.begin(), graphs.end(), [](const SurfaceShader *g) { return g == nullptr; });
	if (missing_graph && std::none_of(candidates.begin(), candidates.end(), [](const Candidate &c) { return c.role == kColor; })) {
		std::vector<std::string> folders;
		for (const std::string &name : shader_names) {
			folders.push_back(parent(name));
		}
		folders.push_back(parent(to_lower_ascii(p_mesh)));
		folders.erase(std::unique(folders.begin(), folders.end()), folders.end());
		const std::string mesh = to_lower_ascii(p_mesh);
		const std::string_view stem = last_part(mesh);

		const auto before = [](const std::pair<std::string, Candidate> &p_e, std::string_view p_s) { return std::string_view(p_e.first) < p_s; };
		for (size_t tier = 0; tier < folders.size(); ++tier) {
			if (folders[tier].empty()) {
				continue;
			}
			for (const auto &list : folder_index(folders[tier]).classes) {
				if (list.empty()) {
					continue;
				}
				const auto at = std::lower_bound(list.begin(), list.end(), stem, before);
				size_t shared = 0;
				if (at != list.end()) {
					shared = shared_prefix(at->first, stem);
				}
				if (at != list.begin()) {
					shared = std::max(shared, shared_prefix(std::prev(at)->first, stem));
				}
				const auto first = shared == 0 ? list.begin() : std::lower_bound(list.begin(), list.end(), stem.substr(0, shared), before);
				candidates.push_back(first->second);
				candidates.back().rank.graph = tier;
				candidates.back().rank.order = SIZE_MAX - shared;
				++stats_.resolve_work;
			}
		}
	}

	for (const Candidate &c : candidates) {
		out.color_candidates += c.role == kColor ? 1 : 0;
		out.normal_candidates += c.role == kNormal ? 1 : 0;
	}

	std::optional<LookTexture> color;
	if (const Candidate *chosen = best(kColor, candidates)) {
		color = chosen->texture;
		// STAND-IN: an untiled graph colour without a normal map, in a masked graph, gives way to a tiled colour layer that
		// has one. Settle: the graph's program translated.
		if (chosen->rank.tier == LookTier::Graph && chosen->texture.scale == 1.0f) {
			std::vector<std::pair<uint8_t, float>> normal_uvs;
			for (const Candidate &c : candidates) {
				if (c.role == kNormal) {
					normal_uvs.emplace_back(c.texture.channel, c.texture.scale);
				}
			}
			std::sort(normal_uvs.begin(), normal_uvs.end());
			const auto shaded = [&](const LookTexture &p_t) {
				return std::binary_search(normal_uvs.begin(), normal_uvs.end(), std::pair<uint8_t, float>(p_t.channel, p_t.scale));
			};
			const bool masked = std::any_of(candidates.begin(), candidates.end(),
					[](const Candidate &c) { return c.role == kColor && c.rank.tier == LookTier::Graph && c.rank.quality == 1; });
			if (masked && !shaded(chosen->texture)) {
				std::vector<Candidate> layers;
				for (const Candidate &c : candidates) {
					if (c.role == kColor && c.rank.tier == LookTier::Graph && c.rank.quality == 0 && c.texture.scale != 1.0f &&
							c.texture.name != chosen->texture.name && shaded(c.texture)) {
						layers.push_back(c);
					}
				}
				if (const Candidate *layer = best(kColor, layers)) {
					color = layer->texture;
				}
			}
		}
	}
	std::optional<LookTexture> uv_owner = color;
	if (!uv_owner) {
		if (const Candidate *n = best(kNormal, candidates)) {
			uv_owner = n->texture;
		}
	}

	{
		// STAND-IN: the normal map is the best one on the colour's UV set and tiling, else the best on a mesh UV set.
		// Settle: each slot's shader programs translated.
		std::vector<Candidate> paired, meshed;
		for (const Candidate &c : candidates) {
			if (c.role != kNormal) {
				continue;
			}
			if (!uv_owner || same_uv(*uv_owner, c.texture)) {
				paired.push_back(c);
			} else if (c.texture.channel == kLookUv0 || c.texture.channel == kLookUv1) {
				meshed.push_back(c);
			}
		}
		if (const Candidate *n = best(kNormal, paired)) {
			out.normal = n->texture;
		} else if (const Candidate *m = best(kNormal, meshed)) {
			out.normal = m->texture;
		}
	}

	const bool foliage = has_word(shader_name, kFoliageWords);
	const HeaderInfo *color_header = color ? header(color->name) : nullptr;
	const bool color_alpha = color_header != nullptr && has_alpha(color_header->format);
	if (shader != nullptr && is_alpha_tested(shader->surface_type)) {
		out.blend = LookBlend::AlphaTest;
	} else if (shader != nullptr && is_transparent(shader->surface_type)) {
		out.blend = LookBlend::Blend;
	} else if (shader == nullptr && color_alpha && (foliage || contains_any(shader_name, kNameAlphaWords))) {
		out.blend = LookBlend::AlphaTest;
	} else if (color_alpha && has_word(shader_name, kBackdropWords)) {
		out.blend = LookBlend::AlphaTest;
	}
	if (out.blend == LookBlend::Blend && !color_alpha && color && mask_texture(color->name)) {
		if (!has_word(shader_name, kGlassWords)) {
			if (shader != nullptr) {
				attach_program(out, *shader, p_slot, LookPrograms::Masks, LookLighting::LightProbe, viewmodel, p_uv_scroll);
			} else {
				out.graph_refusal = "shader not in the database";
			}
			if (!out.graph) {
				out.drawn = false;
				return out;
			}
		}
		color.reset();
	}
	out.double_sided = shader_info != nullptr ? shader_info->double_sided : foliage;

	// STAND-IN: a glass or window shader with no colour of its own is drawn as a tint at a fixed opacity.
	// Settle: the glass programs' opacity (OpacityMul, Fresnel) translated.
	const bool glass_named =
			has_word(shader_name, kGlassWords) && (!color || (out.blend == LookBlend::Blend && !color_alpha));
	out.glass = glass_named && (shader == nullptr || is_transparent(shader->surface_type));
	if (out.glass) {
		out.blend = LookBlend::Blend;
	}
	out.color = std::move(color);
	if (shader != nullptr && !out.graph && (out.blend != LookBlend::Blend || is_transparent(shader->surface_type)) &&
			!contains_any(shader_name, kCharacterBackdropWords)) {
		attach_program(out, *shader, p_slot, p_programs, p_lighting, viewmodel, p_uv_scroll);
	}
	if (shader != nullptr) {
		attach_glow(out, *shader, p_slot, viewmodel);
	}
	// WHY: the 1p weapons and effect meshes do not draw programs, so their glass keeps the glass look.
	if (out.graph && p_programs == LookPrograms::Deferred) {
		out.glass = false;
	}
	if (glass_named && !out.glass && !out.graph) {
		out.glass = true;
		out.blend = LookBlend::Blend;
	}
	if (shader != nullptr) {
		out.shader_transparent = is_transparent(shader->surface_type);
		out.shader_decal = shader->surface_type == SurfaceShaderType::TransparentDecal;
		out.gbuffer_lanes = !out.shader_transparent && writes_gbuffer(*shader);
		// STAND-IN: the first solution's blend byte stands for the shader's. Settle: the solution choice per pass read.
		if (!shader->solutions.empty()) {
			out.solution_blend = shader->solutions.front().blend_mode;
		}
		out.values = shader->values;
		if (contains_any(shader_name, kCharacterBackdropWords)) {
			out.layers = program_layers(*shader, kCharacterBackdropRoles);
			out.program = out.layers.empty() ? LookProgram::Standard : LookProgram::CharacterBackdrop;
		} else if (contains_any(shader_name, kLightConeWords) && out.blend == LookBlend::Blend) {
			out.layers = program_layers(*shader, kLightConeRoles);
			out.program = out.layers.empty() ? LookProgram::Standard : LookProgram::LightCone;
		}
	}
	stats_.seconds_resolve += std::chrono::duration<double>(Clock::now() - start).count();
	return out;
}

}
