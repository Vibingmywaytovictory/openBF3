#include "bf3/render/level_scene.h"

#include "level_scene_internal.h"

#include "bf3/core/ebx.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/level/census.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/world.h"
#include "bf3/core/res/dx_texture.h"
#include "bf3/core/res/res_loader.h"
#include "bf3/core/res/terrain.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/core/util/text.h"
#include "bf3/render/edge_models.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <climits>
#include <cstring>
#include <iterator>
#include <map>
#include <span>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace bf3::render {

using core::EbxInstance;
using core::EbxResolver;
using core::EbxValue;
using core::level::LevelTransform;
using core::level::MeshCensus;
using core::level::ObjectKind;
using core::level::PlacedObject;
using core::level::SceneMesh;
using core::level::World;

namespace {

using Clock = std::chrono::steady_clock;
using scene_internal::Mat3;
using Vec3 = core::Vec3;

// STAND-IN: the plain look's name rules below: undrawn shader words, alpha-test and double-sided words, drawn parameters.
// Settle: the shader database read for each slot.
constexpr std::string_view kUndrawnShaders[2] = { "invisible", "ui_menu" };

constexpr std::string_view kAlphaTestWords[] = { "foliage", "vegetation", "alphatest", "alpha_test", "fence", "decal", "grass", "leaf", "leaves",
	"tree", "bush", "ivy", "hair", "cutout", "masked" };

constexpr std::string_view kAlbedoParameters[] = { "Diffuse", "MainDiffuse", "TileDiffuse", "DiffuseLeaves", "DiffuseBark", "Diffuse2" };
constexpr std::string_view kNormalParameters[] = { "Normal", "MainNormal", "TileNormal" };
constexpr std::string_view kDoubleSidedWords[] = { "foliage", "vegetation", "grass", "leaf", "leaves", "tree", "bush", "ivy", "twosided", "two_sided",
	"doublesided" };

// STAND-IN: the terrain is drawn to 256 m beyond the placed instances. Settle: the terrain's own extent and Visible read.
constexpr float kTerrainMargin = 256.0f;

// STAND-IN: the plain look's sun energy is SunColor's peak x 0.25. Settle: the plain look against retail at one exposure.
constexpr float kSunEnergyPerColor = 0.25f;
constexpr size_t kMaxTerrainChunks = 1u << 16;

using bf3::core::iequals_ascii;
using bf3::core::seconds_since;
using bf3::core::to_lower_ascii;

bool contains_any(std::string_view p_text, std::span<const std::string_view> p_words) {
	for (std::string_view w : p_words) {
		if (p_text.find(w) != std::string_view::npos) {
			return true;
		}
	}
	return false;
}

float dot(const Vec3 &p_a, const Vec3 &p_b) {
	return p_a[0] * p_b[0] + p_a[1] * p_b[1] + p_a[2] * p_b[2];
}

Vec3 cross(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a[1] * p_b[2] - p_a[2] * p_b[1], p_a[2] * p_b[0] - p_a[0] * p_b[2], p_a[0] * p_b[1] - p_a[1] * p_b[0] };
}

Vec3 normalized(const Vec3 &p_v) {
	const float len = std::sqrt(dot(p_v, p_v));
	if (!(len > 1e-20f)) {
		return p_v;
	}
	return { p_v[0] / len, p_v[1] / len, p_v[2] / len };
}

Vec3 mul(const Mat3 &p_m, const Vec3 &p_v) {
	return { dot(p_m[0], p_v), dot(p_m[1], p_v), dot(p_m[2], p_v) };
}

float det3(const Mat3 &p_m) {
	return dot(p_m[0], cross(p_m[1], p_m[2]));
}

Mat3 normal_matrix(const Mat3 &p_m) {
	const float sign = det3(p_m) < 0.0f ? -1.0f : 1.0f;
	Mat3 c = { cross(p_m[1], p_m[2]), cross(p_m[2], p_m[0]), cross(p_m[0], p_m[1]) };

	for (Vec3 &row : c) {
		for (float &v : row) {
			v *= sign;
		}
	}
	return c;
}

void recompute_aabb(PreparedSurface &r_surface) {
	const size_t n = r_surface.vertex_count();
	r_surface.aabb_min = { 0.0f, 0.0f, 0.0f };
	r_surface.aabb_max = { 0.0f, 0.0f, 0.0f };
	for (size_t i = 0; i < n; ++i) {
		for (size_t a = 0; a < 3; ++a) {
			const float v = r_surface.positions[i * 3 + a];
			if (i == 0 || v < r_surface.aabb_min[a]) {
				r_surface.aabb_min[a] = v;
			}
			if (i == 0 || v > r_surface.aabb_max[a]) {
				r_surface.aabb_max[a] = v;
			}
		}
	}
}

core::Status check_surface(const PreparedSurface &p_s, const std::string &p_mesh) {
	const size_t n = p_s.vertex_count();
	const auto bad = [&](const char *p_what) { return core::make_error("mesh " + p_mesh + " subset " + std::to_string(p_s.subset) + ": " + p_what); };
	if (p_s.positions.size() != n * 3) {
		return bad("positions are not xyz triples");
	}
	const auto sized = [&](size_t p_size, size_t p_width) { return p_size == 0 || p_size == n * p_width; };
	if (!sized(p_s.normals.size(), 3) || !sized(p_s.tangents.size(), 4) || !sized(p_s.uv0.size(), 2) ||
			!sized(p_s.uv1.size(), 2) || !sized(p_s.uv2.size(), 2) || !sized(p_s.uv_radiosity.size(), 2) ||
			!sized(p_s.colors.size(), 4) || !sized(p_s.bones.size(), 4) || !sized(p_s.weights.size(), 4) ||
			!sized(p_s.parts.size(), 1)) {
		return bad("vertex arrays of different lengths");
	}
	if (p_s.indices.size() % 3 != 0) {
		return bad("index count is not a multiple of 3");
	}
	for (int32_t i : p_s.indices) {
		if (i < 0 || size_t(i) >= n) {
			return bad("index out of range");
		}
	}
	return core::Status::success();
}

void compact_vertices(PreparedSurface &r_s, const std::vector<uint8_t> &p_keep) {
	const size_t n = r_s.vertex_count();
	std::vector<int32_t> remap(n, -1);
	int32_t next = 0;
	for (size_t i = 0; i < n; ++i) {
		if (p_keep[i] != 0) {
			remap[i] = next++;
		}
	}
	const auto squeeze = [&](auto &r_array, size_t p_width) {
		if (r_array.empty()) {
			return;
		}
		size_t out = 0;
		for (size_t i = 0; i < n; ++i) {
			if (p_keep[i] == 0) {
				continue;
			}
			for (size_t k = 0; k < p_width; ++k) {
				r_array[out * p_width + k] = r_array[i * p_width + k];
			}
			++out;
		}
		r_array.resize(out * p_width);
		r_array.shrink_to_fit();
	};
	squeeze(r_s.positions, 3);
	squeeze(r_s.normals, 3);
	squeeze(r_s.tangents, 4);
	squeeze(r_s.uv0, 2);
	squeeze(r_s.uv1, 2);
	squeeze(r_s.uv2, 2);
	squeeze(r_s.uv_radiosity, 2);
	squeeze(r_s.colors, 4);
	squeeze(r_s.bones, 4);
	squeeze(r_s.weights, 4);
	squeeze(r_s.parts, 1);
	for (int32_t &i : r_s.indices) {
		i = remap[size_t(i)];
	}
}

std::optional<Vec3> vec3_field(const EbxInstance &p_instance, std::string_view p_field) {
	const std::optional<EbxValue> v = p_instance.get(p_field);
	if (!v) {
		return std::nullopt;
	}
	Vec3 out{};
	const char *axes[3] = { "x", "y", "z" };
	for (int a = 0; a < 3; ++a) {
		const std::optional<EbxValue> c = v->get(axes[a]);
		const std::optional<float> f = c ? c->as_f32() : std::nullopt;
		if (!f || !std::isfinite(*f)) {
			return std::nullopt;
		}
		out[size_t(a)] = *f;
	}
	return out;
}

std::optional<float> float_field(const EbxInstance &p_instance, std::string_view p_field) {
	const std::optional<EbxValue> v = p_instance.get(p_field);
	const std::optional<float> f = v ? v->as_f32() : std::nullopt;
	if (!f || !std::isfinite(*f)) {
		return std::nullopt;
	}
	return f;
}

bool bool_field(const EbxInstance &p_instance, std::string_view p_field, bool p_default) {
	const std::optional<EbxValue> v = p_instance.get(p_field);
	const std::optional<bool> b = v ? v->as_bool() : std::nullopt;
	return b.value_or(p_default);
}

float max_component(const Vec3 &p_v) {
	return std::fmax(std::fmax(p_v[0], p_v[1]), p_v[2]);
}

Vec3 with_peak(const Vec3 &p_v, float p_peak) {
	const float m = max_component(p_v);
	if (!(m > 1e-6f)) {
		return p_v;
	}
	return { std::fmax(p_v[0], 0.0f) * p_peak / m, std::fmax(p_v[1], 0.0f) * p_peak / m, std::fmax(p_v[2], 0.0f) * p_peak / m };
}

SceneEnvironment read_environment(const EbxResolver &p_db, const World &p_world) {
	SceneEnvironment env;
	struct Candidate {
		EbxInstance outdoor;
		std::optional<EbxInstance> sky, fog, enlighten;
		int64_t priority = 0;
	};
	std::optional<Candidate> best;
	for (const PlacedObject &object : p_world.objects) {
		if (object.kind != ObjectKind::VisualEnvironment) {
			continue;
		}
		const EbxInstance &entity = object.entity;
		Candidate c;
		bool outdoor = false;
		size_t seen = 0;
		for (const EbxInstance &component : p_db.follow_all(entity.data(), "Components")) {
			if (++seen > 256) {
				break;
			}
			if (!bool_field(component, "Enable", true)) {
				continue;
			}
			if (component.is_a("OutdoorLightComponentData") && !outdoor) {
				c.outdoor = component;
				outdoor = true;
			} else if (component.is_a("SkyComponentData") && !c.sky) {
				c.sky = component;
			} else if (component.is_a("FogComponentData") && !c.fog) {
				c.fog = component;
			} else if (component.is_a("EnlightenComponentData") && !c.enlighten) {
				c.enlighten = component;
			}
		}
		if (!outdoor) {
			continue;
		}
		const std::optional<EbxValue> priority = entity.get("Priority");
		c.priority = priority ? priority->as_i64().value_or(0) : 0;
		if (!best || c.priority > best->priority) {
			best = c;
		}
	}
	if (!best) {
		return env;
	}
	env.from_data = true;

	// SOURCE: notes R5-VG1 2: toward the sun (sin X cos Y, sin Y, cos X cos Y), X SunRotationX and Y SunRotationY in degrees.
	// STAND-IN: 200 and 35 degrees where the fields are missing. Settle: a level without them.
	const float azimuth = float_field(best->outdoor, "SunRotationX").value_or(200.0f) * 3.14159265358979f / 180.0f;
	const float elevation = float_field(best->outdoor, "SunRotationY").value_or(35.0f) * 3.14159265358979f / 180.0f;
	const Vec3 to_sun = { std::sin(azimuth) * std::cos(elevation), std::sin(elevation), std::cos(azimuth) * std::cos(elevation) };
	env.sun_direction = normalized({ -to_sun[0], -to_sun[1], -to_sun[2] });
	if (const std::optional<Vec3> sun = vec3_field(best->outdoor, "SunColor"); sun && max_component(*sun) > 1e-6f) {
		env.sun_color = with_peak(*sun, 1.0f);
		env.sun_energy = std::clamp(max_component(*sun) * kSunEnergyPerColor, 0.0f, 16.0f);
	}

	std::optional<Vec3> sky, ground;
	if (best->enlighten) {
		sky = vec3_field(*best->enlighten, "SkyBoxSkyColor");
		ground = vec3_field(*best->enlighten, "SkyBoxGroundColor");
	}
	if (!sky || !(max_component(*sky) > 1e-6f)) {
		sky = vec3_field(best->outdoor, "SkyColor");
	}
	if (!ground || !(max_component(*ground) > 1e-6f)) {
		ground = vec3_field(best->outdoor, "GroundColor");
	}
	// STAND-IN: the plain look keeps only the hue of the sky and ground colours, at peaks 0.7 and 0.3.
	// Settle: the plain look against retail at one exposure.
	if (sky && max_component(*sky) > 1e-6f) {
		env.sky_color = with_peak(*sky, 0.7f);
	}
	if (ground && max_component(*ground) > 1e-6f) {
		env.ground_color = with_peak(*ground, 0.3f);
	}
	if (best->fog) {
		const std::optional<float> start = float_field(*best->fog, "Start");
		const std::optional<float> end = float_field(*best->fog, "End");
		if (start && end && *end > *start && *start >= 0.0f) {
			env.fog_start = *start;
			env.fog_end = *end;
			if (const std::optional<Vec3> color = vec3_field(*best->fog, "FogColor")) {
				env.fog_color = max_component(*color) > 1.0f ? with_peak(*color, 1.0f) : *color;
			}
		}
	}
	return env;
}

std::string material_key(const MaterialSlot &p_slot) {
	std::string key = p_slot.shader;
	key += '\x01';
	key += p_slot.variation_shader;
	key += '\x01';
	for (const auto &[name, texture] : p_slot.textures) {
		key += to_lower_ascii(name);
		key += '=';
		key += texture;
		key += '\x02';
	}
	key += '\x01';
	for (const auto &[name, value] : p_slot.vectors) {
		key += to_lower_ascii(name);
		key += '=';
		char bits[16];
		std::memcpy(bits, value.data(), 16);
		key.append(bits, 16);
	}
	return key;
}

void bind_engine_globals(LevelScenePlan &r_plan, const LookEnvState &p_state) {
	for (SceneMaterialPlan &m : r_plan.materials) {
		if (!m.look) {
			continue;
		}
		for (const std::string &name : bind_look_engine_constants(*m.look, p_state)) {
			r_plan.failures.emplace_back(name, "engine constant without a value");
		}
	}
}

std::string look_key(const LookMaterial &p_look) {
	std::string key;
	for (const std::optional<LookTexture> *t : { &p_look.color, &p_look.normal }) {
		key += '\x03';
		if (*t) {
			key += (*t)->name;
			key += char('0' + (*t)->channel);
			char bits[4];
			std::memcpy(bits, &(*t)->scale, 4);
			key.append(bits, 4);
		}
	}
	key += char('0' + int(p_look.blend));
	key += p_look.double_sided ? 'd' : 's';
	key += p_look.glass ? 'g' : '-';
	key += char('0' + int(p_look.program));
	key += char('0' + int(p_look.shader_transparent ? p_look.lighting : LookLighting::LightProbe));
	if (p_look.flat_colour) {
		key += p_look.flat_unlit ? 'u' : 'f';
		char bits[12];
		std::memcpy(bits, p_look.flat_colour->data(), 12);
		key.append(bits, 12);
	}
	for (const LookLayer &l : p_look.layers) {
		key += '\x05';
		key += char('0' + int(l.role));
		key += l.name;
	}
	if (p_look.graph) {
		key += '\x06';
		key += p_look.graph->translated.code;
		for (const std::string &t : p_look.graph_textures) {
			key += '\x07';
			key += t;
		}
		for (const std::array<float, 4> &c : p_look.graph_constants) {
			char bits[16];
			std::memcpy(bits, c.data(), 16);
			key.append(bits, 16);
		}
	}
	if (p_look.glow) {
		key += '\x08';
		key += p_look.glow->translated.code;
		for (const std::string &t : p_look.glow_textures) {
			key += '\x09';
			key += t;
		}
		for (const std::array<float, 4> &c : p_look.glow_constants) {
			char bits[16];
			std::memcpy(bits, c.data(), 16);
			key.append(bits, 16);
		}
	}
	return key;
}

struct PlanBuilder {
	LevelScenePlan &plan;
	std::unordered_map<std::string, uint32_t> material_by_key;
	std::unordered_map<std::string, uint32_t> texture_by_name;
	LookResolver *resolver = nullptr;
	std::unordered_set<std::string> undrawn_keys;

	uint32_t look_material(const MaterialSlot &p_slot, std::string_view p_mesh,
			LookLighting p_lighting = LookLighting::LightProbe) {
		LookMaterial look = resolver->resolve(p_slot, p_mesh, LookPrograms::Deferred, p_lighting);
		if (!look.drawn) {
			if (undrawn_keys.insert(material_key(p_slot)).second) {
				plan.undrawn.push_back(SceneUndrawnMaterial{ p_slot, look.graph_refusal });
			}
			return kSceneUndrawnMaterial;
		}
		const std::string key = material_key(p_slot) + '\x04' + look_key(look);
		const auto found = material_by_key.find(key);
		if (found != material_by_key.end()) {
			return found->second;
		}
		SceneMaterialPlan m;
		m.slot = p_slot;
		m.textures.assign(p_slot.textures.size(), -1);
		m.alpha_test = look.blend == LookBlend::AlphaTest;
		m.blend = look.blend == LookBlend::Blend;
		m.double_sided = look.double_sided;
		m.glass = look.glass;
		const auto bind = [&](const LookTexture &p_t, TextureRole p_role) {
			const int32_t at = int32_t(texture(p_t.name, p_role));
			for (size_t i = 0; i < p_slot.textures.size(); ++i) {
				if (!p_t.parameter.empty() && p_slot.textures[i].first == p_t.parameter &&
						to_lower_ascii(p_slot.textures[i].second) == p_t.name) {
					m.textures[i] = at;
				}
			}
			return at;
		};
		if (look.color) {
			m.albedo = bind(*look.color, TextureRole::Color);
			m.albedo_uv = look.color->channel;
			m.albedo_scale = look.color->scale;
		}
		if (look.normal) {
			m.normal = bind(*look.normal, TextureRole::Normal);
			m.normal_uv = look.normal->channel;
			m.normal_scale = look.normal->scale;
		}
		for (const LookLayer &l : look.layers) {
			const bool colour =
					l.role == LookLayerRole::Base || l.role == LookLayerRole::Lit || l.role == LookLayerRole::Dust;
			m.layers.push_back(int32_t(texture(l.name, colour ? TextureRole::Color : TextureRole::Data)));
		}
		if (look.graph) {
			const auto known = std::find(plan.programs.begin(), plan.programs.end(), look.graph);
			m.program = int32_t(known - plan.programs.begin());
			if (known == plan.programs.end()) {
				plan.programs.push_back(look.graph);
			}
			for (const std::string &name : look.graph_textures) {
				// WHY: an unset deferred texture parameter has no resource name; -1 keeps Godot's default texture
				// instead of planning an empty name that cannot load.
				m.program_textures.push_back(name.empty() ? -1 : int32_t(texture(name, TextureRole::Data)));
			}
		}
		if (look.glow) {
			const auto known = std::find(plan.programs.begin(), plan.programs.end(), look.glow);
			m.glow_program = int32_t(known - plan.programs.begin());
			if (known == plan.programs.end()) {
				plan.programs.push_back(look.glow);
			}
			for (const std::string &name : look.glow_textures) {
				m.glow_program_textures.push_back(int32_t(texture(name, TextureRole::Data)));
			}
		}
		m.look = std::move(look);
		const uint32_t at = uint32_t(plan.materials.size());
		plan.materials.push_back(std::move(m));
		material_by_key.emplace(key, at);
		return at;
	}

	int32_t scatter_mesh(
			const EbxResolver &p_db, const std::vector<std::string> &p_databases, const std::string &p_mesh) {
		core::Result<MeshMaterials> materials = mesh_materials(p_db, p_mesh, 0, p_databases);
		if (!materials) {
			plan.failures.emplace_back("scattering mesh " + p_mesh, materials.error().message);
			return -1;
		}
		SceneMeshPlan mesh;
		const auto placed = std::find_if(plan.requests.begin(), plan.requests.end(),
				[&](const SceneMeshRequest &p_r) { return core::to_lower_ascii(p_r.res) == p_mesh; });
		mesh.request = uint32_t(placed - plan.requests.begin());
		mesh.census_mesh = UINT32_MAX;
		if (placed == plan.requests.end()) {
			plan.requests.push_back(SceneMeshRequest{ p_mesh, MeshRequest{}, {} });
		}
		for (const MaterialSlot &slot : materials->slots) {
			mesh.surface_materials.push_back(look_material(slot, p_mesh));
		}
		plan.meshes.push_back(std::move(mesh));
		return int32_t(plan.meshes.size() - 1);
	}

	uint32_t texture(const std::string &p_name, TextureRole p_role) {
		const auto found = texture_by_name.find(p_name);
		if (found != texture_by_name.end()) {
			SceneTexturePlan &t = plan.textures[found->second];
			t.role = scene_internal::merge_role(t.role, p_role);
			return found->second;
		}
		const uint32_t at = uint32_t(plan.textures.size());
		plan.textures.push_back(SceneTexturePlan{ p_name, p_role });
		texture_by_name.emplace(p_name, at);
		return at;
	}

	uint32_t material(const MaterialSlot &p_slot) {
		const std::string key = material_key(p_slot);
		const auto found = material_by_key.find(key);
		if (found != material_by_key.end()) {
			return found->second;
		}
		SceneMaterialPlan m;
		m.slot = p_slot;
		const scene_internal::ShaderFlags flags = scene_internal::shader_flags(p_slot.shader);
		m.alpha_test = flags.alpha_test;
		m.double_sided = flags.double_sided;
		m.textures.assign(p_slot.textures.size(), -1);
		const auto [albedo, normal] = scene_internal::drawn_parameters(p_slot);
		if (albedo >= 0) {
			m.albedo = m.textures[size_t(albedo)] = int32_t(texture(p_slot.textures[size_t(albedo)].second, TextureRole::Color));
		}
		if (normal >= 0) {
			m.normal = m.textures[size_t(normal)] = int32_t(texture(p_slot.textures[size_t(normal)].second, TextureRole::Normal));
		}
		const uint32_t at = uint32_t(plan.materials.size());
		plan.materials.push_back(std::move(m));
		material_by_key.emplace(key, at);
		return at;
	}
};

struct ChunkKey {
	std::array<uint8_t, 16> bytes;
	bool operator<(const ChunkKey &p_other) const { return bytes < p_other.bytes; }
};

}

namespace scene_internal {

ParameterUse parameter_use(std::string_view p_parameter) {
	for (size_t i = 0; i < std::size(kAlbedoParameters); ++i) {
		if (iequals_ascii(p_parameter, kAlbedoParameters[i])) {
			return { TextureRole::Color, int(i) };
		}
	}
	for (size_t i = 0; i < std::size(kNormalParameters); ++i) {
		if (iequals_ascii(p_parameter, kNormalParameters[i])) {
			return { TextureRole::Normal, int(i) };
		}
	}
	const std::string name = to_lower_ascii(p_parameter);
	if (name.find("normal") != std::string::npos) {
		return { TextureRole::Normal, -1 };
	}
	if (name.find("diffuse") != std::string::npos || name.find("color") != std::string::npos || name.find("albedo") != std::string::npos) {
		return { TextureRole::Color, -1 };
	}
	return { TextureRole::Data, -1 };
}

std::pair<int32_t, int32_t> drawn_parameters(const MaterialSlot &p_slot) {
	int32_t albedo = -1, normal = -1;
	int albedo_rank = INT32_MAX, normal_rank = INT32_MAX;
	for (size_t i = 0; i < p_slot.textures.size(); ++i) {
		const ParameterUse use = parameter_use(p_slot.textures[i].first);
		if (!use.drawn() || p_slot.textures[i].second.empty()) {
			continue;
		}
		if (use.role == TextureRole::Color && use.rank < albedo_rank) {
			albedo = int32_t(i);
			albedo_rank = use.rank;
		} else if (use.role == TextureRole::Normal && use.rank < normal_rank) {
			normal = int32_t(i);
			normal_rank = use.rank;
		}
	}
	return { albedo, normal };
}

TextureRole merge_role(TextureRole p_a, TextureRole p_b) {
	const auto rank = [](TextureRole p_r) { return p_r == TextureRole::Normal ? 2 : p_r == TextureRole::Color ? 1 : 0; };
	return rank(p_a) >= rank(p_b) ? p_a : p_b;
}

ShaderFlags shader_flags(std::string_view p_shader) {
	ShaderFlags out;
	const std::string name = to_lower_ascii(p_shader);
	for (std::string_view w : kUndrawnShaders) {
		if (name.find(w) != std::string::npos) {
			out.drawn = false;
		}
	}
	out.alpha_test = contains_any(name, kAlphaTestWords);
	out.double_sided = contains_any(name, kDoubleSidedWords);
	return out;
}

bool has_triangles(const PreparedMesh &p_mesh) {
	for (const PreparedSurface &s : p_mesh.surfaces) {
		if (!s.indices.empty()) {
			return true;
		}
	}
	return false;
}

uint64_t prepared_bytes(const PreparedMesh &p_mesh) {
	uint64_t bytes = 0;
	for (const PreparedSurface &s : p_mesh.surfaces) {
		bytes += (s.positions.size() + s.normals.size() + s.tangents.size() + s.uv0.size() + s.uv1.size() +
						 s.uv2.size() + s.uv_radiosity.size() + s.weights.size()) *
				sizeof(float);
		bytes += s.colors.size() + s.parts.size() * sizeof(uint16_t) + (s.bones.size() + s.indices.size()) * sizeof(int32_t);
	}
	return bytes;
}

uint64_t prepared_bytes(const PreparedTexture &p_texture) {
	return p_texture.data.size();
}

core::Status apply_scene_variant(PreparedMesh &r_mesh, const std::vector<uint16_t> &p_hidden, const std::optional<Mat3> &p_bake,
		const std::vector<uint32_t> &p_surface_materials) {
	std::vector<PreparedSurface> kept;
	kept.reserve(r_mesh.surfaces.size());
	const bool mirror = p_bake && det3(*p_bake) < 0.0f;
	const std::optional<Mat3> normal_bake = p_bake ? std::optional<Mat3>(normal_matrix(*p_bake)) : std::nullopt;
	for (PreparedSurface &s : r_mesh.surfaces) {
		if (s.material_index >= p_surface_materials.size() || p_surface_materials[s.material_index] == kSceneUndrawnMaterial) {
			continue;
		}
		BF3_TRY(check_surface(s, r_mesh.name));
		const size_t n = s.vertex_count();
		if (!p_hidden.empty() && !s.parts.empty()) {
			const auto hidden = [&](int32_t p_index) { return std::binary_search(p_hidden.begin(), p_hidden.end(), s.parts[size_t(p_index)]); };
			std::vector<int32_t> indices;
			indices.reserve(s.indices.size());
			for (size_t t = 0; t + 2 < s.indices.size(); t += 3) {
				if (hidden(s.indices[t]) || hidden(s.indices[t + 1]) || hidden(s.indices[t + 2])) {
					continue;
				}
				indices.insert(indices.end(), { s.indices[t], s.indices[t + 1], s.indices[t + 2] });
			}
			if (indices.size() != s.indices.size()) {
				s.indices = std::move(indices);
				std::vector<uint8_t> used(n, 0);
				for (int32_t i : s.indices) {
					used[size_t(i)] = 1;
				}
				compact_vertices(s, used);
			}
		}
		if (s.indices.empty()) {
			continue;
		}
		if (p_bake) {
			const size_t m = s.vertex_count();
			for (size_t i = 0; i < m; ++i) {
				float *p = &s.positions[i * 3];
				const Vec3 q = mul(*p_bake, { p[0], p[1], p[2] });
				p[0] = q[0];
				p[1] = q[1];
				p[2] = q[2];
				if (!s.normals.empty()) {
					float *nn = &s.normals[i * 3];
					const Vec3 r = normalized(mul(*normal_bake, { nn[0], nn[1], nn[2] }));
					nn[0] = r[0];
					nn[1] = r[1];
					nn[2] = r[2];
				}
				if (!s.tangents.empty()) {
					float *t = &s.tangents[i * 4];
					const Vec3 r = normalized(mul(*p_bake, { t[0], t[1], t[2] }));
					t[0] = r[0];
					t[1] = r[1];
					t[2] = r[2];
					if (mirror) {
						t[3] = -t[3];
					}
				}
			}
			if (mirror) {
				for (size_t t = 0; t + 2 < s.indices.size(); t += 3) {
					std::swap(s.indices[t + 1], s.indices[t + 2]);
				}
			}
		}
		recompute_aabb(s);
		kept.push_back(std::move(s));
	}
	r_mesh.surfaces = std::move(kept);
	r_mesh.vertices = 0;
	r_mesh.triangles = 0;
	for (const PreparedSurface &s : r_mesh.surfaces) {
		r_mesh.vertices += s.vertex_count();
		r_mesh.triangles += s.indices.size() / 3;
	}
	return core::Status::success();
}

uint8_t terrain_depth(const core::res::HeightfieldTree &p_tree, float p_spacing) {
	if (p_tree.nodes.empty() || p_tree.samples_per_side < 2 * p_tree.border_width + 2) {
		return 0;
	}
	const core::res::HeightfieldNode &root = p_tree.nodes.front();
	const size_t cells = p_tree.interior_cells();
	const float span = std::fmax(root.bounds_max[0] - root.bounds_min[0], root.bounds_max[2] - root.bounds_min[2]);
	const uint8_t max_level = p_tree.max_level();
	uint8_t depth = 0;
	while (depth < max_level && depth < 16 && span / float(cells << depth) > p_spacing * 1.001f && (cells << (depth + 1)) < core::res::kMaxGridSide) {
		++depth;
	}
	return depth;
}

core::Result<PreparedMesh> terrain_mesh(const core::res::HeightGrid &p_grid, const LevelTransform &p_transform,
		std::string_view p_name, const std::optional<std::array<float, 4>> &p_crop_xz,
		const TerrainSurfaceOf *p_surface_of) {
	const size_t w = p_grid.width;
	const size_t h = p_grid.height;
	const std::string where = "terrain " + std::string(p_name);
	if (w < 2 || h < 2 || w > core::res::kMaxGridSide || h > core::res::kMaxGridSide) {
		return core::make_error(where + ": grid " + std::to_string(w) + " x " + std::to_string(h) + " outside 2.." + std::to_string(core::res::kMaxGridSide));
	}
	if (p_grid.heights.size() != w * h || p_grid.holes.size() != w * h) {
		return core::make_error(where + ": grid arrays do not match its size");
	}
	const float ox = p_grid.origin_xz[0];
	const float oz = p_grid.origin_xz[1];
	const float sx = p_grid.sample_spacing[0];
	const float sz = p_grid.sample_spacing[1];
	if (!(sx > 0.0f) || !(sz > 0.0f) || !std::isfinite(ox) || !std::isfinite(oz) || !std::isfinite(sx) || !std::isfinite(sz)) {
		return core::make_error(where + ": bad grid origin or spacing");
	}
	size_t x0 = 0, x1 = w - 1, z0 = 0, z1 = h - 1;
	if (p_crop_xz) {
		const auto index = [](float p_v, float p_o, float p_s, size_t p_n, bool p_up) {
			const double f = (double(p_v) - double(p_o)) / double(p_s);
			const double r = p_up ? std::ceil(f) : std::floor(f);
			if (!(r > 0.0)) {
				return size_t(0);
			}
			return r >= double(p_n - 1) ? p_n - 1 : size_t(r);
		};
		x0 = index((*p_crop_xz)[0], ox, sx, w, false);
		z0 = index((*p_crop_xz)[1], oz, sz, h, false);
		x1 = index((*p_crop_xz)[2], ox, sx, w, true);
		z1 = index((*p_crop_xz)[3], oz, sz, h, true);
	}
	PreparedMesh out;
	out.name = std::string(p_name);
	if (x1 <= x0 || z1 <= z0) {
		return out;
	}
	const size_t cw = x1 - x0 + 1;
	const size_t ch = z1 - z0 + 1;
	std::vector<uint32_t> cell_surface(cw * ch, UINT32_MAX);
	uint32_t surfaces = 0;
	for (size_t z = z0; z < z1; ++z) {
		for (size_t x = x0; x < x1; ++x) {
			if (p_grid.hole(x, z) || p_grid.hole(x + 1, z) || p_grid.hole(x, z + 1) || p_grid.hole(x + 1, z + 1)) {
				continue;
			}
			const uint32_t id = p_surface_of == nullptr
					? 0u
					: (*p_surface_of)(ox + (float(x) + 0.5f) * sx, oz + (float(z) + 0.5f) * sz);
			if (id > 0xFFFFu) {
				return core::make_error(where + ": surface " + std::to_string(id) + " out of range");
			}
			cell_surface[(x - x0) + (z - z0) * cw] = id;
			surfaces = std::max(surfaces, id + 1);
		}
	}
	const bool mirror = p_transform.determinant() < 0.0f;
	std::vector<int32_t> vertex(cw * ch, -1);
	std::vector<size_t> touched;
	for (uint32_t id = 0; id < surfaces; ++id) {
		PreparedSurface s;
		s.material_name = "terrain";
		s.material_index = id;
		for (size_t t : touched) {
			vertex[t] = -1;
		}
		touched.clear();
		const auto sample = [&](size_t p_x, size_t p_z) -> int32_t {
			const size_t at = (p_x - x0) + (p_z - z0) * cw;
			int32_t &v = vertex[at];
			if (v >= 0) {
				return v;
			}
			touched.push_back(at);
			v = int32_t(s.positions.size() / 3);
			const float lx = ox + float(p_x) * sx;
			const float lz = oz + float(p_z) * sz;
			const Vec3 p = p_transform.transform_point({ lx, p_grid.at(p_x, p_z), lz });
			s.positions.insert(s.positions.end(), { p[0], p[1], p[2] });
			if (p_surface_of != nullptr) {
				s.uv0.insert(s.uv0.end(), { lx, lz });
			}
			const size_t xa = p_x > 0 ? p_x - 1 : p_x;
			const size_t xb = p_x + 1 < w ? p_x + 1 : p_x;
			const size_t za = p_z > 0 ? p_z - 1 : p_z;
			const size_t zb = p_z + 1 < h ? p_z + 1 : p_z;
			const float dhdx = (p_grid.at(xb, p_z) - p_grid.at(xa, p_z)) / (float(xb - xa) * sx);
			const float dhdz = (p_grid.at(p_x, zb) - p_grid.at(p_x, za)) / (float(zb - za) * sz);
			const Vec3 n = normalized(p_transform.rotate(normalized({ -dhdx, 1.0f, -dhdz })));
			s.normals.insert(s.normals.end(), { n[0], n[1], n[2] });
			return v;
		};
		for (size_t z = z0; z < z1; ++z) {
			for (size_t x = x0; x < x1; ++x) {
				if (cell_surface[(x - x0) + (z - z0) * cw] != id) {
					continue;
				}
				const int32_t a = sample(x, z);
				const int32_t b = sample(x + 1, z);
				const int32_t c = sample(x, z + 1);
				const int32_t d = sample(x + 1, z + 1);
				if (mirror) {
					s.indices.insert(s.indices.end(), { a, c, b, b, c, d });
				} else {
					s.indices.insert(s.indices.end(), { a, b, c, b, d, c });
				}
			}
		}
		if (s.indices.empty()) {
			continue;
		}
		recompute_aabb(s);
		out.vertices += s.vertex_count();
		out.triangles += s.indices.size() / 3;
		out.surfaces.push_back(std::move(s));
	}
	return out;
}

}

std::vector<SceneMeshRequest> scene_mesh_requests(const MeshCensus &p_census) {
	std::vector<SceneMeshRequest> out;
	struct Shape {
		size_t lods = 0;
	};
	std::vector<Shape> shapes;
	std::unordered_map<std::string, size_t> by_name;
	for (uint32_t v = 0; v < p_census.meshes.size(); ++v) {
		const SceneMesh &m = p_census.meshes[v];
		if (!m.kept) {
			continue;
		}
		auto [it, fresh] = by_name.emplace(m.name, out.size());
		if (fresh) {
			out.push_back(SceneMeshRequest{ m.name, MeshRequest{}, {} });
			shapes.push_back(Shape{});
		}
		out[it->second].variants.push_back(v);
		Shape &shape = shapes[it->second];
		shape.lods = std::max(shape.lods, m.lods.size());
	}
	for (size_t i = 0; i < out.size(); ++i) {
		MeshRequest &request = out[i].request;
		request.lods.clear();
		const size_t lods = std::max<size_t>(shapes[i].lods, 1);
		for (size_t l = 0; l < lods; ++l) {
			request.lods.push_back(uint32_t(l));
		}
		request.filter = core::res::SubsetFilter::Drawn;
		request.lane_binds = nullptr;
	}
	return out;
}

core::Result<LevelScenePlan> plan_level_scene(const EbxResolver &p_resolver, const World &p_world, const MeshCensus &p_census, const ScenePlanOptions &p_options) {
	const Clock::time_point start = Clock::now();
	LevelScenePlan plan;
	plan.look = p_options.look;
	PlanBuilder builder{ plan, {}, {}, nullptr };
	std::unique_ptr<LookResolver> resolver;
	std::optional<core::Result<LookEnvironment>> look_environment;
	if (p_options.look == SceneLook::L1) {
		if (p_options.mount != nullptr) {
			resolver = LookResolver::open(*p_options.mount);
			look_environment.emplace(read_look_environment(p_resolver, p_world));
			for (const auto &[item, error] : resolver->failures()) {
				plan.failures.emplace_back(item, error);
			}
			builder.resolver = resolver.get();
			if (*look_environment) {
				// SOURCE: notes R17-VE-post P9 and its checker: every shader declaring a blended ShaderParams name
				// receives its value as a global constant; the shared source reaches every resolver and the viewmodel.
				LookShaderParamSource::shared()->set(
						(*look_environment)->base.shader_params, look_shader_param_names(**look_environment));
			}
		} else {
			plan.failures.emplace_back("look", "L1 materials need the level mount; M1 materials used");
		}
	}
	if (p_options.mount != nullptr) {
		if (core::Result<GlobalProbe> probe = read_global_probe(p_resolver, p_world, *p_options.mount)) {
			plan.probe = std::move(*probe);
		} else {
			plan.failures.emplace_back("global light probe", probe.error().message);
		}
		if (core::Result<ProbeField> field = read_probe_field(plan.probe, *p_options.mount)) {
			plan.probe_field = std::move(*field);
		} else {
			plan.failures.emplace_back("light probe sets", field.error().message);
		}
		if (core::Result<LightMapSet> maps = read_light_maps(p_resolver, *p_options.mount, plan.probe)) {
			plan.light_maps = std::move(*maps);
		} else {
			plan.failures.emplace_back("light maps", maps.error().message);
		}
	}
	plan.requests = scene_mesh_requests(p_census);
	std::vector<uint32_t> request_of(p_census.meshes.size(), UINT32_MAX);
	for (uint32_t r = 0; r < plan.requests.size(); ++r) {
		for (uint32_t v : plan.requests[r].variants) {
			request_of[v] = r;
		}
	}

	std::vector<uint32_t> shown(p_census.meshes.size(), 0);
	std::vector<uint8_t> instance_shown(p_census.instances.size(), 1);
	std::vector<uint32_t> instance_drivers(p_census.instances.size(), kNoSceneDrivers);
	std::map<std::tuple<uint32_t, core::Guid, int32_t>, uint32_t> driver_of;
	std::map<std::vector<uint32_t>, uint32_t> set_of;
	for (size_t i = 0; i < p_census.instances.size(); ++i) {
		const core::level::SceneInstance &inst = p_census.instances[i];
		if (inst.mesh >= p_census.meshes.size() || inst.object >= p_world.objects.size() || request_of[inst.mesh] == UINT32_MAX) {
			return core::make_error("scene plan: census instance " + std::to_string(i) + " names no kept mesh or object");
		}
		++shown[inst.mesh];
		if (p_options.include_hidden_start) {
			continue;
		}
		const core::level::PlacedObject &object = p_world.objects[inst.object];
		core::Result<std::vector<core::level::VisibilityDriver>> drivers =
				core::level::visibility_drivers(p_world, object, core::gameplay::LogicSide::Client);
		if (!drivers) {
			return core::error_at("scene plan", drivers.error());
		}
		if (drivers->empty()) {
			continue;
		}
		std::vector<uint32_t> set;
		for (const core::level::VisibilityDriver &d : *drivers) {
			const auto key = std::make_tuple(object.scope, d.source.guid(), d.port);
			auto found = driver_of.find(key);
			if (found == driver_of.end()) {
				found = driver_of.emplace(key, uint32_t(plan.drivers.size())).first;
				plan.drivers.push_back(core::level::LogicDriverRef{
						core::level::scope_path(p_world, object.scope), d.source.guid(), d.port, d.start });
			}
			set.push_back(found->second);
			instance_shown[i] = instance_shown[i] != 0 && d.start ? 1 : 0;
		}
		std::sort(set.begin(), set.end());
		set.erase(std::unique(set.begin(), set.end()), set.end());
		auto at = set_of.find(set);
		if (at == set_of.end()) {
			at = set_of.emplace(set, uint32_t(plan.driver_sets.size())).first;
			plan.driver_sets.push_back(set);
		}
		instance_drivers[i] = at->second;
	}

	std::vector<uint32_t> plan_mesh_of(p_census.meshes.size(), UINT32_MAX);
	std::unordered_map<std::string, uint32_t> neutral_material;
	for (uint32_t v = 0; v < p_census.meshes.size(); ++v) {
		const SceneMesh &m = p_census.meshes[v];
		if (!m.kept || shown[v] == 0) {
			continue;
		}
		SceneMeshPlan mesh;
		mesh.request = request_of[v];
		mesh.census_mesh = v;
		mesh.hidden_parts = m.hidden;
		std::sort(mesh.hidden_parts.begin(), mesh.hidden_parts.end());
		mesh.bake = m.bake;
		mesh.world_kind = m.world_kind;
		mesh.instances = shown[v];
		mesh.asset = m.asset.guid();
		mesh.local_box = m.local_box;
		mesh.lod = read_mesh_lod(p_resolver, m.asset, uint32_t(m.lods.size()));
		if (const std::optional<core::EbxValue> type = m.asset.get("EnlightenType")) {
			mesh.enlighten_type = EnlightenType(std::min<uint32_t>(type->as_u32().value_or(0), 2));
		}
		core::Result<MeshMaterials> materials = mesh_materials(p_resolver, m.asset, m.entry);
		if (materials) {
			mesh.surface_materials.reserve(materials->slots.size());
			// SOURCE: notes R21-EN-forward32 A3, A8 and checker 4, 5, 7: composite plain draws take only the probe
			// slot; rigid and skinned plain draws take the instance's light-map slot when set, else the probe, else None.
			mesh.composite = m.asset.is_a("CompositeMeshAsset");
			const LookLighting fallback = plan.probe_field.on ? LookLighting::LightProbe : LookLighting::None;
			const bool light_mapped = mesh.enlighten_type == EnlightenType::Static && !mesh.composite && plan.light_maps.on;
			const LookLighting base = light_mapped ? LookLighting::LightMap : fallback;
			for (const MaterialSlot &slot : materials->slots) {
				if (builder.resolver != nullptr) {
					const uint32_t base_material = builder.look_material(slot, m.name, base);
					mesh.surface_materials.push_back(base_material);
					if (light_mapped) {
						const bool forward = base_material < plan.materials.size() && plan.materials[base_material].look &&
								plan.materials[base_material].look->shader_transparent &&
								!plan.materials[base_material].look->shader_decal;
						mesh.fallback_materials.push_back(
								forward ? builder.look_material(slot, m.name, fallback) : base_material);
					}
				} else {
					mesh.surface_materials.push_back(scene_internal::shader_flags(slot.shader).drawn ? builder.material(slot) : kSceneUndrawnMaterial);
				}
			}
			if (!light_mapped) {
				mesh.fallback_materials.clear();
			}
		} else {

			plan.failures.emplace_back(m.name, materials.error().message);
			const size_t slots = std::min(p_resolver.follow_all(m.asset.data(), "Materials").size(), kMaxMaterialSlots);
			const uint32_t neutral = builder.material(MaterialSlot{});
			mesh.surface_materials.assign(std::max<size_t>(slots, 1), neutral);
		}
		plan_mesh_of[v] = uint32_t(plan.meshes.size());
		plan.meshes.push_back(std::move(mesh));
	}
	plan.instances.reserve(p_census.instances.size());
	std::vector<uint32_t> instance_of_object(p_world.objects.size(), UINT32_MAX);
	for (size_t i = 0; i < p_census.instances.size(); ++i) {
		const core::level::SceneInstance &inst = p_census.instances[i];
		const std::optional<uint32_t> tree =
				add_level_tree(plan.trees, p_world.objects[inst.object], inst.transform, inst.object);
		plan.instances.push_back(SceneInstancePlan{ plan_mesh_of[inst.mesh], inst.transform, instance_shown[i] != 0,
				instance_drivers[i], tree.value_or(kNoSceneTree) });
		if (inst.object < instance_of_object.size()) {
			instance_of_object[inst.object] = uint32_t(i);
		}
		const PlacedObject &object = p_world.objects[inst.object];
		plan.instances.back().casts_sun_shadow = core::level::casts_sun_shadow(p_world, object);
		// SOURCE: notes R17-VG-screencull checker: static, dynamic and breakable models, vehicles, bangers and trees
		// report a mesh to the screen-size cull, a static model group's members none.
		// INFERRED: a MeshProxyEntityData reports none. Settle: the proxy class's mesh accessor traced.
		using core::level::MeshEntityType;
		const MeshEntityType type = object.mesh ? object.mesh->entity_type : MeshEntityType::Other;
		plan.instances.back().screen_culled = type == MeshEntityType::StaticModel || type == MeshEntityType::Dynamic ||
				type == MeshEntityType::Breakable || type == MeshEntityType::Vehicle ||
				type == MeshEntityType::Banger || type == MeshEntityType::VegetationTree;
		if (tree) {
			plan.trees.trees[*tree].casts_sun_shadow = plan.instances.back().casts_sun_shadow;
		}
		if (tree && plan_mesh_of[inst.mesh] != UINT32_MAX) {
			plan.requests[plan.meshes[plan_mesh_of[inst.mesh]].request].request.own_skeleton = true;
		}
	}
	core::gameplay::read_level_tree_effects(plan.trees, p_resolver);
	for (const std::string &f : plan.trees.failures) {
		plan.failures.emplace_back("tree rig", f);
	}

	if (p_options.include_terrain) {
		for (uint32_t at = 0; at < p_world.objects.size(); ++at) {
			const PlacedObject &object = p_world.objects[at];
			if (object.kind != ObjectKind::Terrain) {
				continue;
			}
			const std::optional<EbxInstance> asset = p_resolver.follow(object.entity.data(), "TerrainAsset");
			const std::optional<EbxValue> name = asset ? asset->get("Name") : std::nullopt;
			const std::optional<std::string_view> text = name ? name->as_str() : std::nullopt;
			if (!text || text->empty() || text->size() > 1024) {
				plan.failures.emplace_back("terrain object " + std::to_string(at), "no TerrainAsset name");
				continue;
			}
			SceneTerrainPlan terrain;
			terrain.object = at;
			terrain.asset = std::string(*text);
			terrain.transform = object.transform;
			if (resolver != nullptr) {
				terrain.combos = plan_terrain_combos(
						*p_options.mount, resolver->shaders(), terrain.asset,
						[&](const std::string &p_name) { return int32_t(builder.texture(p_name, TextureRole::Data)); },
						plan.failures);
				core::Result<TerrainSurfaceLanes> surface = terrain_surface_lanes(resolver->shaders(), terrain.asset);
				if (surface && !surface->refusal.empty()) {
					plan.failures.emplace_back("terrain surface lanes", surface->refusal);
				}
				if (surface) {
					terrain.surface = *surface;
				} else {
					plan.failures.emplace_back("terrain surface shader of " + terrain.asset, surface.error().message);
				}
				const std::vector<std::string> databases = variation_database_names(*p_options.mount);
				terrain.scatter = plan_terrain_scatter(
						*p_options.mount, resolver->shaders(), terrain.asset,
						[&](const std::string &p_mesh) { return builder.scatter_mesh(p_resolver, databases, p_mesh); },
						plan.failures);
				terrain.decals = plan_terrain_decals(
						*p_options.mount, resolver->shaders(), terrain.asset,
						[&](const std::string &p_name) { return int32_t(builder.texture(p_name, TextureRole::Data)); },
						plan.failures);
				terrain.water = plan_terrain_water(
						*p_options.mount, resolver->shaders(), terrain.asset,
						[&](const std::string &p_name) { return int32_t(builder.texture(p_name, TextureRole::Data)); },
						plan.failures);
				const SurfaceDecalShapes shapes = surface_decal_shapes(p_resolver, terrain.asset);
				terrain.surface_decals = plan_terrain_record_shaders(
						*p_options.mount, resolver->shaders(), terrain.asset, TerrainDecalGroup::Surface,
						[&](const std::string &p_name) { return shapes.standalone.count(p_name) != 0; },
						[&](const std::string &p_name) { return int32_t(builder.texture(p_name, TextureRole::Data)); },
						plan.failures);
			}
			plan.terrains.push_back(std::move(terrain));
		}
	}
	plan.environment = read_environment(p_resolver, p_world);
	if (core::Result<SceneLightPlan> lights = plan_level_lights(p_resolver, p_world)) {
		plan.lights = std::move(*lights);
	} else {
		plan.failures.emplace_back("level lights", lights.error().message);
	}
	if (p_options.mount != nullptr) {
		// SOURCE: notes R15-EN-surfaces S1: only a mesh whose MeshAsset.EnlightenType is Static looks up a light map.
		for (SceneInstancePlan &inst : plan.instances) {
			if (inst.mesh < plan.meshes.size() && plan.meshes[inst.mesh].enlighten_type == EnlightenType::Static) {
				inst.light_map = match_light_map(plan.light_maps, plan.meshes[inst.mesh].asset, inst.transform);
			}
		}
		// SOURCE: notes R19 D1/D2 and R21 packfile layout: each placed BreakableModelEntityData with an
		// EdgeModelComponentData and EdgeModelLightMapData draws its resource slots through RigidMeshes in order.
		const auto has_edge_components = [&](const EbxInstance &entity) {
			if (!p_resolver.follow(entity.data(), "EdgeModelLightMapData")) {
				return false;
			}
			std::vector<EbxInstance> pending = p_resolver.follow_all(entity.data(), "Components");
			for (size_t seen = 0; seen < 256 && !pending.empty(); ++seen) {
				const EbxInstance current = pending.back();
				pending.pop_back();
				if (current.is_a("EdgeModelComponentData")) {
					return true;
				}
				for (const EbxInstance &child : p_resolver.follow_all(current.data(), "Components")) {
					pending.push_back(child);
				}
			}
			return false;
		};
		struct EdgeMeshRef {
			uint32_t plan_mesh = UINT32_MAX;
			uint32_t request = UINT32_MAX;
		};
		std::map<core::Guid, EdgeMeshRef> edge_mesh_of;
		std::unordered_map<std::string, uint32_t> asset_by_building;
		for (uint32_t at = 0; at < p_world.objects.size(); ++at) {
			const PlacedObject &object = p_world.objects[at];
			if (!object.entity.is_a("BreakableModelEntityData") || !has_edge_components(object.entity)) {
				continue;
			}
			core::Result<EdgeBuildingAsset> read = read_edge_building_asset(p_resolver, *p_options.mount, object.entity);
			if (!read) {
				plan.failures.emplace_back("edge building object " + std::to_string(at), read.error().message);
				continue;
			}
			// WHY: only the two read MP_007 facade edge shaders (notes R19 D6) are planned; other edge models
			// destruction shaders and their active-list/placement rules were not read.
			bool known_edge_shader = false;
			for (const EdgeRigidMesh &rm : read->rigid_meshes) {
				for (const MaterialSlot &slot : rm.materials) {
					const std::string shader = core::to_lower_ascii(slot.shader);
					known_edge_shader = known_edge_shader || shader.ends_with("/edgedec_shader_normal") ||
							shader.ends_with("/edgedec_destrvolume_shader");
				}
			}
			if (!known_edge_shader) {
				continue;
			}
			uint32_t asset_index = UINT32_MAX;
			const auto known = asset_by_building.find(read->building);
			if (known != asset_by_building.end()) {
				asset_index = known->second;
			} else {
				EdgeBuildingPlan ap;
				ap.building = read->building;
				ap.resource = read->resource;
				ap.max_instance_count = read->max_instance_count;
				ap.table = std::move(read->table);
				ap.light_map_uvs = std::move(read->light_map_uvs);
				bool built = true;
				for (const EdgeRigidMesh &rm : read->rigid_meshes) {
					auto ref = edge_mesh_of.find(rm.partition_guid);
					if (ref != edge_mesh_of.end()) {
						ap.mesh.push_back(ref->second.plan_mesh);
						continue;
					}
					std::vector<uint32_t> materials;
					bool drawable = false;
					for (const MaterialSlot &slot : rm.materials) {
						uint32_t material = kSceneUndrawnMaterial;
						if (builder.resolver != nullptr) {
							// STAND-IN: the edge MeshMaterials leave Diffuse and Normal unset (TextureParameters
							// empty); Godot's default sampler stands in. Settle: the engine's unset texture fallback.
							material = builder.look_material(slot, rm.asset, LookLighting::LightMap);
							if (material != kSceneUndrawnMaterial) {
								plan.materials[material].edge_model = true;
								if (plan.materials[material].program < 0) {
									material = kSceneUndrawnMaterial;
								}
							}
						} else if (scene_internal::shader_flags(slot.shader).drawn) {
							material = builder.material(slot);
							plan.materials[material].edge_model = true;
						}
						drawable = drawable || material != kSceneUndrawnMaterial;
						materials.push_back(material);
					}
					// WHY: an all-undrawn edge group (facade shaders outside the read set) would fail its scene mesh as
					// no LOD draws a triangle and stall the upload; skip the group instead.
					if (!drawable) {
						ap.mesh.push_back(UINT32_MAX);
						continue;
					}
					core::Result<MeshHead> head = read_mesh_head(*p_options.mount, rm.asset);
					if (!head) {
						plan.failures.emplace_back("edge mesh " + rm.asset, head.error().message);
						built = false;
						break;
					}
					const uint32_t lods = uint32_t(std::max<size_t>(head->mesh.lods.size(), 1));
					uint32_t request = UINT32_MAX;
					for (uint32_t r = 0; r < plan.requests.size(); ++r) {
						if (core::to_lower_ascii(plan.requests[r].res) == core::to_lower_ascii(rm.asset)) {
							request = r;
							break;
						}
					}
					if (request == UINT32_MAX) {
						SceneMeshRequest req;
						req.res = rm.asset;
						req.request.lods.clear();
						for (uint32_t l = 0; l < lods; ++l) {
							req.request.lods.push_back(l);
						}
						req.request.filter = core::res::SubsetFilter::Drawn;
						request = uint32_t(plan.requests.size());
						plan.requests.push_back(std::move(req));
					}
					const core::EbxPartition *mesh_part = p_resolver.partition(rm.partition_guid);
					if (mesh_part == nullptr) {
						plan.failures.emplace_back("edge mesh " + rm.asset, "no EBX partition");
						built = false;
						break;
					}
					SceneMeshPlan mesh;
					mesh.request = request;
					mesh.census_mesh = UINT32_MAX;
					mesh.instances = 0;
					mesh.asset = rm.partition_guid;
					mesh.lod = read_mesh_lod(p_resolver, mesh_part->primary(), lods);
					mesh.enlighten_type = EnlightenType::Dynamic;
					mesh.edge_model = true;
					mesh.surface_materials = std::move(materials);
					const uint32_t mesh_index = uint32_t(plan.meshes.size());
					plan.meshes.push_back(std::move(mesh));
					edge_mesh_of.emplace(rm.partition_guid, EdgeMeshRef{ mesh_index, request });
					ap.mesh.push_back(mesh_index);
				}
				if (!built) {
					continue;
				}
				asset_index = uint32_t(plan.edges.assets.size());
				plan.edges.asset_slots += ap.table.transforms.size();
				asset_by_building.emplace(ap.building, asset_index);
				plan.edges.assets.push_back(std::move(ap));
			}
			EdgePlacementPlan placement;
			placement.asset = asset_index;
			placement.instance = at < instance_of_object.size() ? instance_of_object[at] : kNoEdgeInstance;
			placement.transform = object.transform;
			if (const std::optional<EbxInstance> mesh_asset = p_resolver.follow(object.entity.data(), "Mesh")) {
				if (plan.light_maps.on) {
					placement.light_map = match_light_map(plan.light_maps, mesh_asset->guid(), object.transform);
				}
			}
			placement.visible_at_start = placement.instance != kNoEdgeInstance &&
					placement.instance < plan.instances.size() ? plan.instances[placement.instance].visible_at_start : true;
			plan.edges.placed_slots += plan.edges.assets[asset_index].table.transforms.size();
			plan.edges.placements.push_back(std::move(placement));
		}
	}
	if (resolver != nullptr) {
		plan.look_stats = resolver->stats();
		core::Result<LookEnvironment> env = std::move(*look_environment);
		if (env) {
			plan.look_environment = std::move(*env);
			LookShaderParamSource::shared()->set(
					plan.look_environment.base.shader_params, look_shader_param_names(plan.look_environment));
			decode_look_textures(*p_options.mount, plan.look_environment);
			const LookEnvState &base = plan.look_environment.base;
			bind_engine_globals(plan, base);
			// SOURCE: notes R19-EN-lm-bind Q4/T4 and checker: a cube's sRGB view[1] needs the header flag and an sRGB
			// format twin; plan.custom_envmap and each state's custom envmap record that selection below.
			const auto sky_texture = [&](const std::string &p_name) { return p_name.empty() ? -1 : int32_t(builder.texture(p_name, TextureRole::Color)); };
			std::map<std::string, bool> envmap_srgb;
			// SOURCE: notes R19-EN-lm-bind Q4/T4 and checker: g_customEnvmap is the blended VE's CustomEnvmapTexture
			// through view[1]; a header sRGB flag with an sRGB format twin decodes RGB (alpha linear), else linear.
			if (!base.custom_envmap.empty()) {
				plan.custom_envmap = plan_terrain_texture(
						*p_options.mount, 0, base.custom_envmap,
						[&](const std::string &p_name) { return int32_t(builder.texture(p_name, TextureRole::Color)); },
						envmap_srgb, plan.failures);
			}
			const auto note_envmap_srgb = [&](const std::string &p_name) {
				const std::string lower = to_lower_ascii(p_name);
				if (lower.empty() || plan.look_texture_srgb.count(lower) != 0) {
					return;
				}
				const auto known = envmap_srgb.find(lower);
				if (known != envmap_srgb.end()) {
					plan.look_texture_srgb[lower] = known->second;
					return;
				}
				bool srgb = false;
				core::Result<core::res::RawRes> raw = core::res::read_raw_res(*p_options.mount, lower);
				core::res::DxTexture header;
				if (raw && raw->res_type == core::res::kResTypeDxTexture && core::res::DxTexture::parse(raw->bytes(), header).ok()) {
					srgb = core::res::texture_srgb_view(header);
				}
				envmap_srgb[lower] = srgb;
				plan.look_texture_srgb[lower] = srgb;
			};
			if (base.sky) {
				plan.sky_panorama = sky_texture(base.panorama);
				plan.sky_panorama_alpha = sky_texture(base.panorama_alpha);
				plan.sky_gradient = sky_texture(base.gradient);
			}
			std::vector<const LookEnvState *> states{ &base };
			for (const LookArea &a : plan.look_environment.areas) {
				states.push_back(&a.state);
			}
			for (const LookLogicEnvironment &l : plan.look_environment.logic) {
				states.push_back(&l.state);
			}
			for (const LookEnvState *s : states) {
				const std::string name = to_lower_ascii(s->static_envmap);
				if (name.empty() ||
						std::any_of(plan.sky_envmaps.begin(), plan.sky_envmaps.end(),
								[&](const SceneSkyEnvmap &p_e) { return p_e.name == name; })) {
					continue;
				}
				core::Result<core::res::RawRes> raw = core::res::read_raw_res(*p_options.mount, name);
				core::res::DxTexture header;
				if (!raw || raw->res_type != core::res::kResTypeDxTexture ||
						!core::res::DxTexture::parse(raw->bytes(), header).ok() ||
						header.kind != core::res::TextureKind::Cube) {
					plan.failures.emplace_back("sky envmap " + name, "not a cube texture");
					continue;
				}
				plan.sky_envmaps.push_back(SceneSkyEnvmap{ name, int32_t(builder.texture(name, TextureRole::Data)),
						core::res::texture_srgb_view(header) });
			}
			const auto look_texture = [&](const std::string &p_name, TextureRole p_role) {
				const bool known = std::any_of(plan.look_textures.begin(), plan.look_textures.end(),
						[&](const std::pair<std::string, int32_t> &p_t) { return p_t.first == p_name; });
				if (!p_name.empty() && !known) {
					plan.look_textures.emplace_back(p_name, int32_t(builder.texture(p_name, p_role)));
				}
			};
			const auto state_textures = [&](const LookEnvState &p_state) {
				if (p_state.sky) {
					look_texture(p_state.panorama, TextureRole::Color);
					look_texture(p_state.panorama_alpha, TextureRole::Color);
					look_texture(p_state.gradient, TextureRole::Color);
					// SOURCE: notes R17-VE-blend R4 c and its checker: the Sky's StaticEnvmapTexture is taken from
					// the last visible VE with a Sky component, so the captured envmap follows the blended take.
					look_texture(p_state.static_envmap, TextureRole::Color);
					look_texture(p_state.custom_envmap, TextureRole::Color);
					note_envmap_srgb(p_state.custom_envmap);
				}
				look_texture(p_state.cloud_shadow.texture, TextureRole::Data);
				look_texture(p_state.sky_clouds.mask, TextureRole::Data);
				look_texture(p_state.post.grain_texture, TextureRole::Data);
				for (const LookCloudLayer &layer : p_state.sky_clouds.layers) {
					look_texture(layer.texture, TextureRole::Color);
				}
			};
			look_texture(std::string(kGlobalFilmGrainTexture), TextureRole::Data);
			for (const LookEnvState *s : states) {
				state_textures(*s);
			}
			for (const LookEffectEnvironment &e : plan.look_environment.effects) {
				state_textures(e.state);
			}
			const auto screen_effect = [&](const LookEnvState &p_state) {
				if (!p_state.screen || p_state.screen_effect.shader.empty()) {
					return;
				}
				const std::string &shader = p_state.screen_effect.shader;
				if (std::any_of(plan.screen_effects.begin(), plan.screen_effects.end(),
							[&](const ScreenEffectProgram &p_p) { return p_p.shader == shader; })) {
					return;
				}
				core::Result<ScreenEffectProgram> program =
						plan_screen_effect(*p_options.mount, resolver->shaders(), shader);
				if (!program) {
					plan.failures.emplace_back("screen effect " + shader, program.error().message);
					return;
				}
				for (const ScreenEffectTexture &t : program->textures) {
					look_texture(t.name, t.srgb ? TextureRole::Color : TextureRole::Data);
				}
				plan.screen_effects.push_back(std::move(*program));
			};
			screen_effect(base);
			for (const LookArea &a : plan.look_environment.areas) {
				screen_effect(a.state);
			}
			for (const LookLogicEnvironment &l : plan.look_environment.logic) {
				screen_effect(l.state);
			}
			for (const LookEffectEnvironment &e : plan.look_environment.effects) {
				screen_effect(e.state);
			}
			plan_placed_decals(
					p_resolver, p_world, *p_options.mount, resolver->shaders(), base,
					[&](const std::string &p_name) { return int32_t(builder.texture(p_name, TextureRole::Data)); },
					plan);
		} else {
			plan.failures.emplace_back("look environment", env.error().message);
		}
	}
	plan.seconds = seconds_since(start);
	return plan;
}

core::Result<LevelScenePlan> plan_level_scene(const core::level::LoadedLevel &p_level, const World &p_world, const MeshCensus &p_census,
		const ScenePlanOptions &p_options) {
	ScenePlanOptions options = p_options;
	if (options.mount == nullptr) {
		options.mount = &p_level.mount();
	}
	return plan_level_scene(p_level.db(), p_world, p_census, options);
}

core::Result<CachedMesh> load_scene_request(core::Cache *p_cache, const core::LevelMount &p_mount, const LevelScenePlan &p_plan, uint32_t p_request) {
	if (p_request >= p_plan.requests.size()) {
		return core::make_error("scene request " + std::to_string(p_request) + " out of range");
	}
	const SceneMeshRequest &request = p_plan.requests[p_request];
	core::Result<MeshHead> head = read_mesh_head(p_mount, request.res);
	if (!head) {
		return head.error();
	}
	return load_mesh_cached(p_cache, p_mount, *head, request.request);
}

core::Result<PreparedSceneMesh> prepare_scene_mesh(core::Cache *p_cache, const core::LevelMount &p_mount, const LevelScenePlan &p_plan, uint32_t p_mesh,
		const PreparedMeshSet &p_blob) {
	(void)p_cache;
	(void)p_mount;
	if (p_mesh >= p_plan.meshes.size()) {
		return core::make_error("scene mesh " + std::to_string(p_mesh) + " out of range");
	}
	const SceneMeshPlan &plan = p_plan.meshes[p_mesh];
	if (p_blob.meshes.size() != p_blob.lods.size()) {
		return core::make_error("scene mesh " + p_blob.name + ": blob LOD list and meshes differ");
	}

	std::vector<size_t> order(p_blob.meshes.size());
	for (size_t i = 0; i < order.size(); ++i) {
		order[i] = i;
	}
	std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return p_blob.lods[a] < p_blob.lods[b]; });
	PreparedSceneMesh out;
	out.mesh = p_mesh;
	bool drawn = false;
	for (size_t i : order) {
		PreparedMesh lod = p_blob.meshes[i];
		BF3_TRY(scene_internal::apply_scene_variant(lod, plan.hidden_parts, plan.bake, plan.surface_materials));
		if (!scene_internal::has_triangles(lod)) {
			continue;
		}
		if (!drawn) {
			out.lod0 = std::move(lod);
			out.lod0_index = p_blob.lods[i];
			drawn = true;
		} else {
			out.lods.emplace_back(p_blob.lods[i], std::move(lod));
		}
	}
	if (!drawn) {
		return core::make_error("scene mesh " + p_blob.name + ": no LOD draws a triangle");
	}
	return out;
}

core::Result<PreparedTexture> prepare_scene_texture(const core::LevelMount &p_mount, const LevelScenePlan &p_plan, uint32_t p_texture) {
	if (p_texture >= p_plan.textures.size()) {
		return core::make_error("scene texture " + std::to_string(p_texture) + " out of range");
	}
	const SceneTexturePlan &plan = p_plan.textures[p_texture];
	core::Result<core::res::LoadedTexture> texture = core::res::load_texture(p_mount, plan.name);
	if (!texture) {
		return texture.error();
	}
	switch (texture->texture.kind) {
		case core::res::TextureKind::Cube:
			return prepare_cube_texture(*texture, plan.role);
		case core::res::TextureKind::Array2D:
			return prepare_array_texture(*texture, plan.role);
		default:
			return prepare_texture(*texture, plan.role);
	}
}

core::Result<PreparedTerrain> prepare_scene_terrain(const core::LevelMount &p_mount, const LevelScenePlan &p_plan,
		uint32_t p_terrain, const SceneTerrainOptions &p_options) {
	if (p_terrain >= p_plan.terrains.size()) {
		return core::make_error("scene terrain " + std::to_string(p_terrain) + " out of range");
	}
	const SceneTerrainPlan &plan = p_plan.terrains[p_terrain];
	const std::string where = "terrain " + plan.asset;
	if (!(p_options.spacing > 0.0f) || !std::isfinite(p_options.spacing)) {
		return core::make_error(where + ": bad spacing");
	}
	auto terrain = p_mount.read_res(plan.asset);
	if (!terrain) {
		return core::error_at("res " + plan.asset, terrain.error());
	}
	std::string tree_name;
	core::res::ResError e = core::res::terrain_streaming_tree_name(terrain->second, tree_name);
	if (!e.ok()) {
		return core::make_error("res " + plan.asset + ": " + e.message());
	}
	auto tree_bytes = p_mount.read_res(tree_name);
	if (!tree_bytes) {
		return core::error_at("res " + tree_name, tree_bytes.error());
	}
	core::res::TerrainStreamingTree tree;
	e = core::res::TerrainStreamingTree::parse(tree_bytes->second, tree);
	if (!e.ok()) {
		return core::make_error("res " + tree_name + ": " + e.message());
	}
	if (!tree.heightfield || tree.heightfield->nodes.empty()) {
		return core::make_error("res " + tree_name + ": streaming tree without a heightfield");
	}
	const uint8_t depth = scene_internal::terrain_depth(*tree.heightfield, p_options.spacing);
	std::map<ChunkKey, std::optional<std::vector<uint8_t>>> chunks;
	const auto fetch = [&](const core::res::ChunkId &p_id) -> std::optional<std::vector<uint8_t>> {
		const ChunkKey key{ p_id.bytes };
		const auto found = chunks.find(key);
		if (found != chunks.end()) {
			return found->second;
		}
		if (chunks.size() >= kMaxTerrainChunks) {
			return std::nullopt;
		}
		core::Result<std::vector<uint8_t>> chunk = p_mount.read_chunk(core::Guid::from_bytes(p_id.bytes.data()));
		std::optional<std::vector<uint8_t>> value;
		if (chunk) {
			value = std::move(*chunk);
		}
		return chunks.emplace(key, std::move(value)).first->second;
	};
	core::res::HeightGrid grid;
	e = tree.height_grid(depth, fetch, grid);
	if (!e.ok()) {
		return core::make_error("res " + tree_name + ": " + e.message());
	}

	std::optional<std::array<float, 4>> crop;
	const LevelTransform &t = plan.transform;
	const bool axis_aligned = t.right == Vec3{ 1.0f, 0.0f, 0.0f } && t.up == Vec3{ 0.0f, 1.0f, 0.0f } && t.forward == Vec3{ 0.0f, 0.0f, 1.0f } && t.scale > 0.0f;
	if (axis_aligned && !p_plan.instances.empty()) {
		std::array<float, 4> box = { INFINITY, INFINITY, -INFINITY, -INFINITY };
		for (const SceneInstancePlan &inst : p_plan.instances) {
			const float x = (inst.transform.trans[0] - t.trans[0]) / t.scale;
			const float z = (inst.transform.trans[2] - t.trans[2]) / t.scale;
			if (!std::isfinite(x) || !std::isfinite(z)) {
				continue;
			}
			box[0] = std::fmin(box[0], x);
			box[1] = std::fmin(box[1], z);
			box[2] = std::fmax(box[2], x);
			box[3] = std::fmax(box[3], z);
		}
		if (box[0] <= box[2]) {
			const float margin = kTerrainMargin / t.scale;
			crop = std::array<float, 4>{ box[0] - margin, box[1] - margin, box[2] + margin, box[3] + margin };
		}
	}
	PreparedTerrain out;
	const auto flat_terrain = [&]() -> core::Result<PreparedTerrain> {
		core::Result<PreparedMesh> flat = scene_internal::terrain_mesh(grid, t, plan.asset, crop);
		if (!flat) {
			return flat.error();
		}
		out.mesh = std::move(*flat);
		return std::move(out);
	};
	if (plan.combos.empty() || !tree.mask) {
		return flat_terrain();
	}
	const core::res::HeightfieldNode &root = tree.heightfield->nodes.front();
	std::array<float, 4> region = { root.bounds_min[0], root.bounds_min[2], root.bounds_max[0], root.bounds_max[2] };
	if (crop) {
		region = { std::fmax(region[0], (*crop)[0]), std::fmax(region[1], (*crop)[1]), std::fmin(region[2], (*crop)[2]),
			std::fmin(region[3], (*crop)[3]) };
	}
	TerrainLookInput input;
	input.tree = &tree;
	input.heights = &grid;
	input.region = region;
	input.combos = plan.combos;
	input.fetch = fetch;
	input.surface = plan.surface;
	core::Result<TerrainLook> look = build_terrain_look(input);
	if (!look) {
		out.look_error = look.error().message;
		return flat_terrain();
	}
	const scene_internal::TerrainSurfaceOf surface_of = [&](float p_x, float p_z) {
		return look->material_at(p_x, p_z);
	};
	core::Result<PreparedMesh> mesh = scene_internal::terrain_mesh(grid, t, plan.asset, crop, &surface_of);
	if (!mesh) {
		return mesh.error();
	}
	out.mesh = std::move(*mesh);
	out.look = std::move(*look);
	out.look->patch_tile = terrain_patch_tiles(p_plan.light_maps, out.look->patch_origin, out.look->patch,
			out.look->patch_columns, out.look->patch_rows, t);
	if (!plan.scatter.types.empty()) {
		TerrainScatter::Input scatter;
		scatter.plan = &plan.scatter;
		scatter.tree = &tree;
		scatter.heights = &grid;
		scatter.crop = crop;
		scatter.fetch = fetch;
		scatter.image = [&](const std::string &p_name) { return load_scatter_image(p_mount, p_name); };
		core::Result<std::shared_ptr<const TerrainScatter>> built =
				TerrainScatter::build(scatter, out.scatter_failures);
		if (built) {
			out.scatter = std::move(*built);
		} else {
			out.scatter_failures.emplace_back(where, built.error().message);
		}
	}
	if (!plan.decals.empty() || !plan.water.empty() || !plan.surface_decals.empty()) {
		const std::string decals_name = terrain_decals_name(plan.asset);
		auto decals_res = p_mount.read_res(decals_name);
		if (!decals_res) {
			return core::error_at("res " + decals_name, decals_res.error());
		}
		core::res::TerrainDecals decals;
		e = core::res::TerrainDecals::parse(decals_res->second, decals);
		if (!e.ok()) {
			return core::make_error("res " + decals_name + ": " + e.message());
		}
		out.decals = add_terrain_decals(decals, grid, t, crop, plan.decals, *out.look, out.mesh);
		out.water = add_terrain_water(decals, plan.water, p_plan.look_environment.base, *out.look, out.mesh);
		out.surface_decals = add_terrain_surface_decals(
				decals, plan.surface_decals, p_plan.look_environment.base, *out.look, out.mesh);
	}
	if (!terrain_detail_gains(out.look->detail)) {
		return out;
	}
	std::shared_ptr<TerrainDetailSource> detail = std::make_shared<TerrainDetailSource>();
	for (auto &[key, chunk] : chunks) {
		if (chunk) {
			detail->chunks.emplace(key.bytes, std::move(*chunk));
		}
	}
	detail->tree = std::move(tree);
	out.detail = std::move(detail);
	return out;
}

uint64_t estimate_scene_bytes(const LevelScenePlan &p_plan, const core::LevelMount &p_mount) {
	uint64_t bytes = 0;
	std::vector<uint32_t> variants(p_plan.requests.size(), 0);
	for (const SceneMeshPlan &m : p_plan.meshes) {
		if (m.request < variants.size()) {
			++variants[m.request];
		}
	}

	constexpr uint64_t kVertexBytes = 60;
	for (size_t r = 0; r < p_plan.requests.size(); ++r) {
		if (variants[r] == 0) {
			continue;
		}
		core::Result<MeshHead> head = read_mesh_head(p_mount, p_plan.requests[r].res);
		if (!head || head->mesh.lods.empty()) {
			continue;
		}
		uint64_t lod = 0;
		for (const core::res::MeshSubset &s : head->mesh.lods[0].subsets) {
			lod += uint64_t(s.vertex_count) * kVertexBytes + uint64_t(s.primitive_count) * 3 * sizeof(int32_t);
		}
		bytes += lod * variants[r];
	}
	for (const SceneTexturePlan &t : p_plan.textures) {
		core::Result<core::res::RawRes> raw = core::res::read_raw_res(p_mount, t.name);
		if (!raw) {
			continue;
		}
		core::res::DxTexture texture;
		if (!core::res::DxTexture::parse(raw->bytes(), texture).ok()) {
			continue;
		}
		const int64_t level0 = core::res::texture_image_bytes(texture.format, texture.width, texture.height);
		if (level0 > 0) {
			bytes += uint64_t(level0) + uint64_t(level0) / 3;
		}
	}
	return bytes;
}

std::string gloss_residue(const LookMaterial &p_look) {
	if (p_look.graph) {
		return "program not drawn by the level plan";
	}
	if (p_look.graph_plain) {
		return "one colour texture, no lanes";
	}
	if (p_look.blend == LookBlend::Blend) {
		return "drawn blended";
	}
	if (p_look.program == LookProgram::CharacterBackdrop) {
		return "drawn as the character backdrop";
	}
	return "no program: " + p_look.graph_refusal;
}

LevelGlossCensus level_gloss_census(const LevelScenePlan &p_plan) {
	LevelGlossCensus out;
	for (const SceneMaterialPlan &m : p_plan.materials) {
		// WHY: edge decoration materials are separate Dynamic facade programs covered by the edge model rows.
		if (m.edge_model) {
			continue;
		}
		++out.materials;
		if (!m.look || !m.look->gbuffer_lanes) {
			++out.outside[!m.look						  ? "no look"
							: !m.look->shader_in_database ? "no shader in the database"
							: m.look->shader_transparent  ? "transparent shader, lit forward"
														  : "no solution writes the G-buffer"];
			continue;
		}
		++out.gbuffer;
		const bool drawn = m.program >= 0 && size_t(m.program) < p_plan.programs.size() &&
				p_plan.programs[size_t(m.program)]->translated.gloss;
		if (drawn) {
			++out.drawn;
		} else {
			const std::string why = m.program >= 0
					? "lanes refused: " + p_plan.programs[size_t(m.program)]->translated.gloss_refusal
					: gloss_residue(*m.look);
			++out.residue[why];
			out.residue_materials.emplace_back(out.materials - 1, why);
		}
	}
	return out;
}
}
