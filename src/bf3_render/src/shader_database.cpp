#include "bf3/render/shader_database.h"

#include "bf3/core/ebx.h"
#include "bf3/core/res/mesh_set.h"
#include "bf3/core/util/text.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <set>

namespace bf3::render {

namespace {

constexpr size_t kSolutionBytes = 64;
constexpr size_t kSolutionStateBytes = 32;
constexpr size_t kSolutionStatePassAt = 12;
constexpr size_t kSolutionStateLightingAt = 16;
constexpr size_t kDeclarationBytes = 80;
constexpr size_t kInputElementBytes = 24;
constexpr size_t kTextureConstantBytes = 0x98;
constexpr size_t kTextureNameBytes = 0x80;
constexpr size_t kValueConstantBytes = 0x3C;
constexpr size_t kValueNameBytes = 0x20;
constexpr size_t kValueDefaultAt = 0x2C;
constexpr size_t kSolutionVertexShaderAt = 24;
constexpr size_t kSolutionPixelShaderAt = 32;
constexpr size_t kElementFormatAt = 4;
constexpr size_t kSolutionConstantsAt = 56;
constexpr size_t kTexturesAt = 0x10;
constexpr size_t kValuesAt = 0x18;
constexpr size_t kTextureCountAt = 0x35;
constexpr size_t kValueCountAt = 0x36;
constexpr size_t kSamplersAt = 0x28;
// SOURCE: bf3dump measurement of the install (render.programs): the third (list position, count) pair of a pixel
// constant block, 40-byte entries of a 32-byte name, its parameter hash and a register word.
constexpr size_t kParametersAt = 0x20;
constexpr size_t kParameterCountAt = 0x37;
constexpr size_t kParameterBytes = 40;
constexpr size_t kParameterNameBytes = 32;
constexpr size_t kSamplerCountAt = 0x38;
constexpr size_t kSamplerBytes = 64;
constexpr size_t kSamplerAddressAt = 8;
constexpr size_t kSamplerBorderAt = 32;

constexpr size_t kMinShaderBytes = 4 + 4 + 1 + 35 + 4 + 4 + 4;

using bf3::core::iequals_ascii;

uint16_t rd16(const uint8_t *p) {
	return uint16_t(p[0] | (p[1] << 8));
}
uint32_t rd32(const uint8_t *p) {
	uint32_t v;
	std::memcpy(&v, p, 4);
	return v;
}
uint64_t rd64(const uint8_t *p) {
	uint64_t v;
	std::memcpy(&v, p, 8);
	return v;
}
float rdf(const uint8_t *p) {
	float v;
	std::memcpy(&v, p, 4);
	return v;
}

constexpr size_t kElementSlotAt = 8;
constexpr size_t kElementOffsetAt = 12;
constexpr size_t kElementClassAt = 16;
constexpr size_t kDeclarationElementsAt = 4;
constexpr size_t kDeclarationCountAt = 4 + 0x48;
constexpr size_t kDeclarationElements = 16;
constexpr uint8_t kPositionSignLane = 3;

enum class LaneKind : uint8_t {
	None,
	Float,
	Half,
	UNorm,
	SNorm,
	UInt,
	SInt,
};

struct LaneLayout {
	LaneKind kind = LaneKind::None;
	uint8_t bytes = 0;
	uint8_t count = 0;
	std::array<uint8_t, 4> order{ 0, 1, 2, 3 };
};

LaneLayout dxgi_layout(uint32_t p_format) {
	struct Entry {
		uint32_t format;
		LaneLayout layout;
	};
	static constexpr Entry kFormats[] = { { 2, { LaneKind::Float, 4, 4 } }, { 6, { LaneKind::Float, 4, 3 } },
		{ 10, { LaneKind::Half, 2, 4 } }, { 11, { LaneKind::UNorm, 2, 4 } }, { 12, { LaneKind::UInt, 2, 4 } },
		{ 13, { LaneKind::SNorm, 2, 4 } }, { 16, { LaneKind::Float, 4, 2 } }, { 28, { LaneKind::UNorm, 1, 4 } },
		{ 30, { LaneKind::UInt, 1, 4 } }, { 31, { LaneKind::SNorm, 1, 4 } }, { 34, { LaneKind::Half, 2, 2 } },
		{ 35, { LaneKind::UNorm, 2, 2 } }, { 37, { LaneKind::SNorm, 2, 2 } }, { 41, { LaneKind::Float, 4, 1 } },
		{ 54, { LaneKind::Half, 2, 1 } }, { 87, { LaneKind::UNorm, 1, 4, { 2, 1, 0, 3 } } } };
	for (const Entry &e : kFormats) {
		if (e.format == p_format) {
			return e.layout;
		}
	}
	return {};
}

LaneLayout declared_layout(core::res::VertexFormat p_format) {
	using core::res::VertexFormat;
	const uint8_t f = uint8_t(p_format);
	if (f >= uint8_t(VertexFormat::Float) && f <= uint8_t(VertexFormat::Float4)) {
		return { LaneKind::Float, 4, uint8_t(f - uint8_t(VertexFormat::Float) + 1) };
	}
	if (f >= uint8_t(VertexFormat::Half) && f <= uint8_t(VertexFormat::Half4)) {
		return { LaneKind::Half, 2, uint8_t(f - uint8_t(VertexFormat::Half) + 1) };
	}
	if (f >= uint8_t(VertexFormat::Short) && f <= uint8_t(VertexFormat::Short4)) {
		return { LaneKind::SInt, 2, uint8_t(f - uint8_t(VertexFormat::Short) + 1) };
	}
	if (f >= uint8_t(VertexFormat::ShortN) && f <= uint8_t(VertexFormat::Short4N)) {
		return { LaneKind::SNorm, 2, uint8_t(f - uint8_t(VertexFormat::ShortN) + 1) };
	}
	switch (p_format) {
		case VertexFormat::Byte4:
			return { LaneKind::SInt, 1, 4 };
		case VertexFormat::Byte4N:
			return { LaneKind::SNorm, 1, 4 };
		case VertexFormat::UByte4:
			return { LaneKind::UInt, 1, 4 };
		case VertexFormat::UByte4N:
			return { LaneKind::UNorm, 1, 4 };
		case VertexFormat::UShort2:
			return { LaneKind::UInt, 2, 2 };
		case VertexFormat::UShort4:
			return { LaneKind::UInt, 2, 4 };
		case VertexFormat::UShort2N:
			return { LaneKind::UNorm, 2, 2 };
		case VertexFormat::UShort4N:
			return { LaneKind::UNorm, 2, 4 };
		default:
			return {};
	}
}

core::res::VertexDeclaration read_declaration(const uint8_t *p_bytes) {
	core::res::VertexDeclaration d;
	for (size_t i = 0; i < kDeclarationElements; ++i) {
		const uint8_t *e = p_bytes + kDeclarationElementsAt + 4 * i;
		d.elements[i] =
				core::res::VertexElement{ core::res::VertexUsage(e[0]), core::res::VertexFormat(e[1]), e[2], e[3] };
	}
	d.element_count = p_bytes[kDeclarationCountAt];
	return d;
}

struct InputElement {
	uint32_t format = 0;
	uint32_t slot = 0;
	uint32_t offset = 0;
	bool per_instance = false;
};

std::optional<std::vector<VertexInputLanes>> lanes_in(
		const std::vector<InputElement> &p_inputs, const core::res::VertexDeclaration &p_declaration) {
	std::vector<VertexInputLanes> out(p_inputs.size());
	uint8_t instance_slot = 0;
	for (size_t i = 0; i < p_inputs.size(); ++i) {
		if (p_inputs[i].per_instance) {
			for (uint8_t c = 0; c < 4; ++c) {
				out[i][c] = VertexInputLane{ 0, c, true, instance_slot };
			}
			++instance_slot;
			continue;
		}
		const LaneLayout in = dxgi_layout(p_inputs[i].format);
		if (in.kind == LaneKind::None) {
			return std::nullopt;
		}
		for (uint8_t c = 0; c < in.count; ++c) {
			const uint32_t byte = p_inputs[i].offset + uint32_t(in.order[c]) * in.bytes;
			bool found = false;
			for (size_t k = 0; k < p_declaration.used_count() && !found; ++k) {
				const core::res::VertexElement &e = p_declaration.elements[k];
				const LaneLayout d = declared_layout(e.format);
				if (e.stream != p_inputs[i].slot || d.kind != in.kind || d.bytes != in.bytes || byte < e.offset ||
						byte >= uint32_t(e.offset) + uint32_t(d.bytes) * d.count || (byte - e.offset) % d.bytes != 0) {
					continue;
				}
				const uint8_t lane = uint8_t((byte - e.offset) / d.bytes);
				// INFERRED: a four-lane Position's w is the binormal sign. Settle: a mesh whose Position w is not +1.
				const bool sign = e.usage == core::res::VertexUsage::Position && lane == kPositionSignLane;
				out[i][c] = sign ? VertexInputLane{ uint8_t(core::res::VertexUsage::BinormalSign), 0 }
								 : VertexInputLane{ uint8_t(e.usage), lane };
				found = true;
			}
			if (!found) {
				return std::nullopt;
			}
		}
	}
	return out;
}

std::vector<VertexInputLanes> resolve_lanes(
		const std::vector<InputElement> &p_inputs, const std::vector<core::res::VertexDeclaration> &p_declarations) {
	std::optional<std::vector<VertexInputLanes>> out;
	for (const core::res::VertexDeclaration &d : p_declarations) {
		std::optional<std::vector<VertexInputLanes>> lanes = lanes_in(p_inputs, d);
		if (!lanes) {
			continue;
		}
		if (!out) {
			out = std::move(lanes);
			continue;
		}
		for (size_t i = 0; i < out->size(); ++i) {
			for (size_t c = 0; c < 4; ++c) {
				const VertexInputLane a = (*out)[i][c], b = (*lanes)[i][c];
				if (a.usage != b.usage || a.lane != b.lane || a.instance != b.instance) {
					(*out)[i][c] = VertexInputLane{};
				}
			}
		}
	}
	return out ? std::move(*out) : std::vector<VertexInputLanes>(p_inputs.size());
}

class Cursor {
public:
	explicit Cursor(std::span<const uint8_t> p_data) :
			data_(p_data) {}
	size_t at() const { return at_; }
	size_t left() const { return data_.size() - at_; }

	core::Error fail(const char *p_what) const { return core::make_error(std::string(p_what) + " at " + std::to_string(at_)); }

	core::Result<std::span<const uint8_t>> take(uint64_t p_size, const char *p_what) {
		if (p_size > left()) {
			return fail(p_what);
		}
		std::span<const uint8_t> out = data_.subspan(at_, size_t(p_size));
		at_ += size_t(p_size);
		return out;
	}
	core::Result<uint32_t> u32(const char *p_what) {
		core::Result<std::span<const uint8_t>> b = take(4, p_what);
		if (!b) {
			return b.error();
		}
		return rd32(b->data());
	}
	core::Result<uint8_t> u8(const char *p_what) {
		core::Result<std::span<const uint8_t>> b = take(1, p_what);
		if (!b) {
			return b.error();
		}
		return (*b)[0];
	}
	core::Result<std::string> cstr(const char *p_what) {
		const uint8_t *begin = data_.data() + at_;
		const void *nul = std::memchr(begin, 0, left());
		if (nul == nullptr) {
			return fail(p_what);
		}
		const size_t length = size_t(static_cast<const uint8_t *>(nul) - begin);
		std::string out(reinterpret_cast<const char *>(begin), length);
		at_ += length + 1;
		return out;
	}

	core::Result<uint32_t> count(size_t p_min_bytes, const char *p_what) {
		core::Result<uint32_t> n = u32(p_what);
		if (!n) {
			return n;
		}
		if (p_min_bytes > 0 && uint64_t(*n) * p_min_bytes > left()) {
			return fail(p_what);
		}
		return n;
	}

private:
	std::span<const uint8_t> data_;
	size_t at_ = 0;
};

#define SDB_TRY_ASSIGN(var, expr) \
	auto var##_r = (expr); \
	if (!var##_r) { \
		return var##_r.error(); \
	} \
	auto var = *var##_r

std::string fixed_str(const uint8_t *p, size_t p_size) {
	const void *nul = std::memchr(p, 0, p_size);
	const size_t n = nul == nullptr ? p_size : size_t(static_cast<const uint8_t *>(nul) - p);
	return std::string(reinterpret_cast<const char *>(p), n);
}

struct ConstantBlock {
	std::vector<std::string> textures;
	std::vector<uint32_t> texture_slots;
	std::vector<ShaderValue> values;
	std::vector<TextureSampler> samplers;
	std::vector<ShaderParameterBinding> parameters;
};

core::Result<ConstantBlock> parse_block(std::span<const uint8_t> p_block, size_t p_at) {
	const auto bad = [&](const char *p_what) { return core::make_error(std::string(p_what) + " in constant block at " + std::to_string(p_at)); };
	if (p_block.size() < kSamplerCountAt + 1) {
		return bad("short constant block");
	}
	ConstantBlock out;
	const auto entries = [&](size_t p_offset_at, size_t p_count_at, size_t p_stride, size_t p_need, auto &&p_each) -> core::Status {
		const uint64_t offset = rd64(p_block.data() + p_offset_at);
		const size_t n = p_block[p_count_at];
		for (size_t e = 0; e < n; ++e) {
			const uint64_t at = offset + uint64_t(p_stride) * e;
			if (offset > p_block.size() || at > p_block.size() || p_need > p_block.size() - at) {
				return bad("constant entry out of range");
			}
			p_each(p_block.data() + at);
		}
		return core::Status::success();
	};
	BF3_TRY(entries(kTexturesAt, kTextureCountAt, kTextureConstantBytes, 8 + kTextureNameBytes, [&](const uint8_t *p) {
		out.textures.push_back(fixed_str(p + 8, kTextureNameBytes));
		out.texture_slots.push_back(rd32(p));
	}));
	BF3_TRY(entries(kValuesAt, kValueCountAt, kValueConstantBytes, kValueDefaultAt + 16, [&](const uint8_t *p) {
		ShaderValue v;
		v.name = fixed_str(p, kValueNameBytes);
		for (size_t c = 0; c < 4; ++c) {
			v.value[c] = rdf(p + kValueDefaultAt + 4 * c);
		}
		out.values.push_back(std::move(v));
	}));
	BF3_TRY(entries(kParametersAt, kParameterCountAt, kParameterBytes, kParameterBytes, [&](const uint8_t *p) {
		ShaderParameterBinding b;
		b.name = fixed_str(p, kParameterNameBytes);
		b.hash = rd32(p + kParameterNameBytes);
		const uint32_t word = rd32(p + kParameterNameBytes + 4);
		b.reg = word & 0xFFFFu;
		b.flags = word >> 16;
		out.parameters.push_back(std::move(b));
	}));
	BF3_TRY(entries(kSamplersAt, kSamplerCountAt, kSamplerBytes, kSamplerBytes, [&](const uint8_t *p) {
		TextureSampler sampler;
		sampler.slot = rd32(p);
		for (size_t a = 0; a < 3; ++a) {
			sampler.address[a] = rd32(p + kSamplerAddressAt + 4 * a);
		}
		for (size_t c = 0; c < 4; ++c) {
			sampler.border[c] = rdf(p + kSamplerBorderAt + 4 * c);
		}
		out.samplers.push_back(sampler);
	}));
	return out;
}

core::Status skip_blob(Cursor &r_r, const char *p_what) {
	BF3_TRY(r_r.take(16, p_what));
	SDB_TRY_ASSIGN(size, r_r.u32(p_what));
	BF3_TRY(r_r.take(size, p_what));
	return core::Status::success();
}

core::Result<ShaderDatabase> parse_path(std::span<const uint8_t> p_body, uint32_t p_render_path, uint64_t &r_work,
		uint64_t p_limit, bool p_keep_programs) {
	Cursor r(p_body);
	ShaderDatabase out;
	out.render_path = p_render_path;
	SDB_TRY_ASSIGN(version, r.u32("shader database version"));
	if (version != kShaderDatabaseVersion) {
		return core::make_error("shader database version " + std::to_string(version) + " (expected " + std::to_string(kShaderDatabaseVersion) + ")");
	}
	BF3_TRY(r.u32("shader database header"));
	SDB_TRY_ASSIGN(constant_count, r.count(4, "shader constant count"));
	std::vector<ConstantBlock> constants;
	constants.reserve(constant_count);
	for (uint32_t i = 0; i < constant_count; ++i) {
		const size_t start = r.at();
		SDB_TRY_ASSIGN(size, r.u32("shader constant size"));
		if (size < 4) {
			return r.fail("shader constant size");
		}
		BF3_TRY(r.take(size - 4, "shader constant block"));
		SDB_TRY_ASSIGN(block, parse_block(p_body.subspan(start, size), start));
		constants.push_back(std::move(block));
	}
	SDB_TRY_ASSIGN(n1, r.count(4, "constant list count"));
	for (uint32_t i = 0; i < n1; ++i) {
		SDB_TRY_ASSIGN(head, r.take(4, "constant list"));
		BF3_TRY(r.take(8ull * rd16(head.data()), "constant list"));
	}
	SDB_TRY_ASSIGN(n2, r.count(4, "texture list count"));
	for (uint32_t i = 0; i < n2; ++i) {
		SDB_TRY_ASSIGN(textures, r.u32("texture list"));
		BF3_TRY(r.take(4ull * textures, "texture list"));
	}
	SDB_TRY_ASSIGN(vertex_shaders, r.count(4, "vertex shader count"));
	std::vector<std::shared_ptr<ShaderVertexProgram>> vertex_programs;
	std::vector<std::vector<InputElement>> vertex_inputs;
	for (uint32_t i = 0; i < vertex_shaders; ++i) {
		BF3_TRY(r.take(16, "vertex shader"));
		SDB_TRY_ASSIGN(vertex_size, r.u32("vertex shader"));
		SDB_TRY_ASSIGN(vertex_bytes, r.take(vertex_size, "vertex shader"));
		BF3_TRY(r.take(12, "vertex shader"));
		SDB_TRY_ASSIGN(signature, r.u32("vertex shader signature"));
		BF3_TRY(r.take(signature, "vertex shader signature"));
		SDB_TRY_ASSIGN(elements, r.u32("vertex shader elements"));
		SDB_TRY_ASSIGN(element_bytes, r.take(uint64_t(kInputElementBytes) * elements, "vertex shader elements"));
		if (p_keep_programs) {
			auto program = std::make_shared<ShaderVertexProgram>();
			program->bytes.assign(vertex_bytes.begin(), vertex_bytes.end());
			std::vector<InputElement> inputs;
			for (uint32_t e = 0; e < elements; ++e) {
				const uint8_t *element = element_bytes.data() + size_t(e) * kInputElementBytes;
				program->element_formats.push_back(rd32(element + kElementFormatAt));
				inputs.push_back(InputElement{ rd32(element + kElementFormatAt), rd32(element + kElementSlotAt),
						rd32(element + kElementOffsetAt), rd32(element + kElementClassAt) != 0 });
			}
			vertex_programs.push_back(std::move(program));
			vertex_inputs.push_back(std::move(inputs));
		}
		SDB_TRY_ASSIGN(names, r.u32("vertex shader element names"));
		if (names != elements) {
			return r.fail("vertex shader element names");
		}
		for (uint32_t n = 0; n < names; ++n) {
			BF3_TRY(r.cstr("vertex shader element name"));
		}
		BF3_TRY(r.u32("vertex shader"));
	}
	SDB_TRY_ASSIGN(pixel_shaders, r.count(36, "pixel shader count"));
	std::vector<std::shared_ptr<const std::vector<uint8_t>>> pixel_programs;
	for (uint32_t i = 0; i < pixel_shaders; ++i) {
		BF3_TRY(r.take(16, "pixel shader"));
		SDB_TRY_ASSIGN(size, r.u32("pixel shader size"));
		SDB_TRY_ASSIGN(pixel_bytes, r.take(size, "pixel shader"));
		BF3_TRY(r.take(16, "pixel shader"));
		if (p_keep_programs) {
			pixel_programs.push_back(
					std::make_shared<const std::vector<uint8_t>>(pixel_bytes.begin(), pixel_bytes.end()));
		}
	}
	std::vector<std::shared_ptr<const ShaderConstants>> kept_constants;
	if (p_keep_programs) {
		for (const ConstantBlock &block : constants) {
			auto kept = std::make_shared<ShaderConstants>();
			for (size_t t = 0; t < block.textures.size(); ++t) {
				kept->textures.emplace_back(block.texture_slots[t], block.textures[t]);
			}
			kept->values = block.values;
			kept->samplers = block.samplers;
			kept->parameters = block.parameters;
			kept_constants.push_back(std::move(kept));
		}
	}
	SDB_TRY_ASSIGN(n3, r.count(24, "shader blob count"));
	for (uint32_t i = 0; i < n3; ++i) {
		BF3_TRY(skip_blob(r, "shader blob"));
		BF3_TRY(r.u32("shader blob"));
	}
	SDB_TRY_ASSIGN(solution_count, r.count(kSolutionBytes, "shader solution count"));
	std::vector<ShaderSolution> solutions;
	std::vector<std::optional<size_t>> pixel_constants;
	solutions.reserve(solution_count);
	pixel_constants.reserve(solution_count);
	for (uint32_t i = 0; i < solution_count; ++i) {
		SDB_TRY_ASSIGN(b, r.take(kSolutionBytes, "shader solution"));
		ShaderSolution s;
		s.state_hash = rd64(b.data());
		s.flags = b[8];
		s.surface_type = surface_shader_type(b[9]);
		s.blend_mode = b[10];
		solutions.push_back(std::move(s));
		const int64_t index = int64_t(rd64(b.data() + kSolutionConstantsAt));
		pixel_constants.push_back(index >= 0 && uint64_t(index) < constants.size() ? std::optional<size_t>(size_t(index)) : std::nullopt);
		if (p_keep_programs) {
			const int64_t pixel = int64_t(rd64(b.data() + kSolutionPixelShaderAt));
			const int64_t vertex = int64_t(rd64(b.data() + kSolutionVertexShaderAt));
			if (pixel >= 0 && uint64_t(pixel) < pixel_programs.size()) {
				solutions.back().pixel_program = pixel_programs[size_t(pixel)];
			}
			if (vertex >= 0 && uint64_t(vertex) < vertex_programs.size()) {
				solutions.back().vertex_program = vertex_programs[size_t(vertex)];
			}
			if (pixel_constants.back()) {
				solutions.back().pixel_constants = kept_constants[*pixel_constants.back()];
			}
		}
	}
	SDB_TRY_ASSIGN(states, r.u32("shader solution state count"));
	if (states != solution_count) {
		return r.fail("shader solution state count");
	}
	SDB_TRY_ASSIGN(state_bytes, r.take(uint64_t(kSolutionStateBytes) * states, "shader solution states"));
	for (uint32_t i = 0; i < solution_count; ++i) {
		const uint8_t *state = state_bytes.data() + size_t(i) * kSolutionStateBytes;
		solutions[size_t(i)].pass = state[kSolutionStatePassAt];
		solutions[size_t(i)].object_lighting = state[kSolutionStateLightingAt];
	}
	SDB_TRY_ASSIGN(declarations, r.u32("declaration count"));
	SDB_TRY_ASSIGN(declaration_bytes, r.take(uint64_t(kDeclarationBytes) * declarations, "declarations"));
	if (p_keep_programs) {
		std::vector<core::res::VertexDeclaration> declared;
		for (uint32_t d = 0; d < declarations; ++d) {
			declared.push_back(read_declaration(declaration_bytes.data() + size_t(d) * kDeclarationBytes));
		}
		for (size_t v = 0; v < vertex_programs.size(); ++v) {
			vertex_programs[v]->element_lanes = resolve_lanes(vertex_inputs[v], declared);
		}
	}

	SDB_TRY_ASSIGN(shader_count, r.count(kMinShaderBytes, "shader count"));
	out.shaders.reserve(shader_count);
	for (uint32_t i = 0; i < shader_count; ++i) {
		SurfaceShader s;
		SDB_TRY_ASSIGN(hash, r.u32("shader"));
		SDB_TRY_ASSIGN(type, r.u32("shader"));
		SDB_TRY_ASSIGN(flags, r.u8("shader"));
		s.name_hash = hash;
		s.surface_type = surface_shader_type(type);
		s.flags = flags;
		BF3_TRY(r.take(3 + 4 * 8, "shader"));
		SDB_TRY_ASSIGN(texture_count, r.count(13, "shader texture count"));
		s.textures.reserve(texture_count);
		for (uint32_t t = 0; t < texture_count; ++t) {
			ShaderTexture tex;
			SDB_TRY_ASSIGN(name, r.cstr("shader texture name"));
			SDB_TRY_ASSIGN(b, r.take(12, "shader texture"));
			tex.name = std::move(name);
			tex.coord_type = rd32(b.data());
			tex.vertex_usage = rd32(b.data() + 4);
			tex.factor = rdf(b.data() + 8);
			s.textures.push_back(std::move(tex));
		}
		SDB_TRY_ASSIGN(parameter_count, r.count(17, "shader texture parameter count"));
		s.texture_parameters.reserve(parameter_count);
		for (uint32_t t = 0; t < parameter_count; ++t) {
			ShaderTextureParameter p;
			SDB_TRY_ASSIGN(name, r.cstr("shader texture parameter name"));
			SDB_TRY_ASSIGN(b, r.take(16, "shader texture parameter"));
			p.name = std::move(name);
			p.id = rd32(b.data());
			p.coord_type = rd32(b.data() + 4);
			p.vertex_usage = rd32(b.data() + 8);
			p.factor = rdf(b.data() + 12);
			s.texture_parameters.push_back(std::move(p));
		}
		SDB_TRY_ASSIGN(used, r.count(2, "shader solution list"));
		std::set<std::string> seen_textures, seen_values;
		s.solutions.reserve(used);
		for (uint32_t u = 0; u < used; ++u) {
			SDB_TRY_ASSIGN(b, r.take(2, "shader solution index"));
			const size_t index = rd16(b.data());
			if (index >= solutions.size()) {
				return r.fail("shader solution index");
			}
			s.solutions.push_back(solutions[index]);
			r_work += 1;
			if (!pixel_constants[index]) {
				continue;
			}
			const ConstantBlock &block = constants[*pixel_constants[index]];
			r_work += block.textures.size() + block.values.size();
			if (r_work > p_limit) {
				return core::make_error("shader database work budget of " + std::to_string(p_limit) + " units exhausted at " + std::to_string(r.at()));
			}
			for (size_t k = 0; k < block.textures.size(); ++k) {
				if (seen_textures.insert(block.textures[k]).second) {
					s.sampled_textures.push_back(block.textures[k]);
					s.texture_slots.emplace_back(block.texture_slots[k], block.textures[k]);
				}
			}
			for (const ShaderValue &v : block.values) {
				if (seen_values.insert(v.name).second) {
					s.values.push_back(v);
				}
			}
		}
		out.shaders.push_back(std::move(s));
	}
	return out;
}

}

SurfaceShaderType surface_shader_type(uint32_t p_value) {
	return p_value <= 4 ? SurfaceShaderType(p_value) : SurfaceShaderType::Other;
}

bool SurfaceShader::double_sided() const {
	return std::any_of(solutions.begin(), solutions.end(),
			[](const ShaderSolution &s) { return (s.flags & kSolutionCullNone) != 0; });
}

uint32_t shader_parameter_hash(std::string_view p_name) {
	uint32_t x = 5381;
	for (const char ch : p_name) {
		const uint8_t c = uint8_t(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
		x = (x * 33u) ^ c;
	}
	return x;
}

const ShaderTextureParameter *SurfaceShader::parameter(std::string_view p_name) const {
	for (const ShaderTextureParameter &p : texture_parameters) {
		if (iequals_ascii(p.name, p_name)) {
			return &p;
		}
	}
	return nullptr;
}

const ShaderValue *SurfaceShader::value(std::string_view p_name) const {
	for (const ShaderValue &v : values) {
		if (iequals_ascii(v.name, p_name)) {
			return &v;
		}
	}
	return nullptr;
}

core::Result<std::vector<ShaderDatabase>> parse_shader_database(
		std::span<const uint8_t> p_res, uint64_t *r_work, bool p_keep_programs) {
	Cursor r(p_res);
	const uint64_t limit = kShaderWorkBase + kShaderWorkPerByte * uint64_t(p_res.size());
	uint64_t work = 0;
	std::vector<ShaderDatabase> out;
	SDB_TRY_ASSIGN(paths, r.count(8, "shader database render path count"));
	for (uint32_t i = 0; i < paths; ++i) {
		SDB_TRY_ASSIGN(render_path, r.u32("render path"));
		SDB_TRY_ASSIGN(size, r.u32("render path size"));
		SDB_TRY_ASSIGN(body, r.take(size, "render path body"));
		core::Result<ShaderDatabase> db = parse_path(body, render_path, work, limit, p_keep_programs && i == 0);
		if (!db) {
			if (r_work != nullptr) {
				*r_work = work;
			}
			return core::make_error("shader database render path " + std::to_string(i) + ": " + db.error().message);
		}
		out.push_back(std::move(*db));
	}
	if (r_work != nullptr) {
		*r_work = work;
	}
	return out;
}

ShaderDatabase merge_first_wins(std::vector<std::vector<SurfaceShader>> p_lists) {
	ShaderDatabase out;
	std::set<uint32_t> seen;
	for (std::vector<SurfaceShader> &list : p_lists) {
		for (SurfaceShader &s : list) {
			if (seen.insert(s.name_hash).second) {
				out.shaders.push_back(std::move(s));
			}
		}
	}
	return out;
}

ShaderLookup::ShaderLookup(ShaderDatabase p_database) :
		database_(std::move(p_database)) {
	by_hash_.reserve(database_.shaders.size());
	for (size_t i = 0; i < database_.shaders.size(); ++i) {
		by_hash_.emplace_back(database_.shaders[i].name_hash, i);
	}
	std::sort(by_hash_.begin(), by_hash_.end());
}

const SurfaceShader *ShaderLookup::by_name(std::string_view p_partition) const {
	const std::string lower = core::to_lower_ascii(p_partition);
	const uint32_t hash = core::ebx_name_hash(lower);
	const auto found = std::lower_bound(by_hash_.begin(), by_hash_.end(), std::pair<uint32_t, size_t>(hash, 0));
	return found == by_hash_.end() || found->first != hash ? nullptr : &database_.shaders[found->second];
}

}
