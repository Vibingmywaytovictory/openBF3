#include "bf3/render/edge_models.h"

#include "bf3/core/superbundle_mount.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace bf3::render {

namespace {

constexpr uint32_t kPackMagic0 = 0x57e0e057u;
constexpr uint32_t kPackMagic1 = 0x10c0c010u;
constexpr uint32_t kPackLayout32 = 0x01000104u;
constexpr uint32_t kPackFileVersion = 8;
constexpr uint32_t kSectionHeaderBytes = 0x30;
constexpr uint32_t kSectionCount = 3;
constexpr uint32_t kContentsSection = 2;
constexpr uint32_t kObjectBytes = 0x5c;
constexpr uint32_t kRawArrayCapFlag = 0x80000000u;
constexpr uint32_t kMaxPrefixBytes = 1u << 20;
constexpr const char *kDecorationClassName = "hkdDecorateFractureFaceActionGlobalDecorationData";
constexpr std::array<uint8_t, 16> kPackVersion{ 'h', 'k', '_', '2', '0', '1', '0', '.', '2', '.', '0', '-', 'r', '1', 0, 0xff };

uint32_t align16(uint32_t p_value) {
	return (p_value + 15u) & ~15u;
}

bool read_u16(core::res::Bytes p_bytes, uint64_t p_at, uint16_t &r_value) {
	if (p_at > p_bytes.size() || p_bytes.size() - p_at < 2) {
		return false;
	}
	r_value = uint16_t(p_bytes[size_t(p_at)]) | uint16_t(uint16_t(p_bytes[size_t(p_at) + 1]) << 8);
	return true;
}

bool read_u32(core::res::Bytes p_bytes, uint64_t p_at, uint32_t &r_value) {
	if (p_at > p_bytes.size() || p_bytes.size() - p_at < 4) {
		return false;
	}
	r_value = uint32_t(p_bytes[size_t(p_at)]) | (uint32_t(p_bytes[size_t(p_at) + 1]) << 8) |
			(uint32_t(p_bytes[size_t(p_at) + 2]) << 16) | (uint32_t(p_bytes[size_t(p_at) + 3]) << 24);
	return true;
}

bool read_i32(core::res::Bytes p_bytes, uint64_t p_at, int32_t &r_value) {
	uint32_t raw = 0;
	if (!read_u32(p_bytes, p_at, raw)) {
		return false;
	}
	r_value = static_cast<int32_t>(raw);
	return true;
}

bool read_f32(core::res::Bytes p_bytes, uint64_t p_at, float &r_value) {
	uint32_t raw = 0;
	if (!read_u32(p_bytes, p_at, raw)) {
		return false;
	}
	std::memcpy(&r_value, &raw, sizeof(raw));
	return true;
}

bool read_section_tag(core::res::Bytes p_bytes, uint64_t p_at, std::string_view p_want) {
	if (p_at > p_bytes.size() || p_bytes.size() - p_at < 19) {
		return false;
	}
	const std::string_view tag(reinterpret_cast<const char *>(p_bytes.data() + p_at), 19);
	const size_t nul = tag.find('\0');
	return (nul == std::string_view::npos ? tag : tag.substr(0, nul)) == p_want;
}

bool zero_range(core::res::Bytes p_bytes, uint64_t p_at, uint64_t p_len) {
	if (p_at > p_bytes.size() || p_len > p_bytes.size() - p_at) {
		return false;
	}
	for (uint64_t i = 0; i < p_len; ++i) {
		if (p_bytes[size_t(p_at + i)] != 0) {
			return false;
		}
	}
	return true;
}

struct SectionFields {
	int32_t absolute_data_start = 0;
	int32_t local_fixups = 0;
	int32_t global_fixups = 0;
	int32_t virtual_fixups = 0;
	int32_t exports = 0;
	int32_t imports = 0;
	int32_t end = 0;
};

bool read_section(core::res::Bytes p_bytes, uint64_t p_at, SectionFields &r_fields) {
	if (p_at > p_bytes.size() || p_bytes.size() - p_at < kSectionHeaderBytes) {
		return false;
	}
	return read_i32(p_bytes, p_at + 20, r_fields.absolute_data_start) &&
			read_i32(p_bytes, p_at + 24, r_fields.local_fixups) && read_i32(p_bytes, p_at + 28, r_fields.global_fixups) &&
			read_i32(p_bytes, p_at + 32, r_fields.virtual_fixups) && read_i32(p_bytes, p_at + 36, r_fields.exports) &&
			read_i32(p_bytes, p_at + 40, r_fields.imports) && read_i32(p_bytes, p_at + 44, r_fields.end);
}

core::Result<uint32_t> locate_packfile(core::res::Bytes p_payload) {
	uint64_t at = 0;
	const uint64_t limit = std::min<uint64_t>(p_payload.size(), kMaxPrefixBytes);
	for (at = 0; at + 8 <= limit; ++at) {
		uint32_t a = 0, b = 0;
		if (read_u32(p_payload, at, a) && read_u32(p_payload, at + 4, b) && a == kPackMagic0 && b == kPackMagic1) {
			return uint32_t(at);
		}
	}
	return core::make_error("edge packfile: no hk_2010.2.0-r1 magic pair in the payload prefix");
}

}

core::Result<EdgeModelTable> parse_edge_decoration(core::res::Bytes p_payload, EdgeDecorationSource *r_source) {
	core::Result<uint32_t> found = locate_packfile(p_payload);
	if (!found) {
		return found.error();
	}
	const uint32_t prefix = *found;
	if (uint64_t(prefix) + 0x40 > p_payload.size()) {
		return core::make_error("edge packfile: truncated header");
	}
	for (size_t i = 0; i < kPackVersion.size(); ++i) {
		if (p_payload[prefix + 40 + i] != kPackVersion[i]) {
			return core::make_error("edge packfile: contents version is not hk_2010.2.0-r1");
		}
	}
	int32_t file_version = 0, section_count = 0, contents_section = 0;
	uint32_t layout = 0;
	if (!read_i32(p_payload, uint64_t(prefix) + 0x0c, file_version) ||
			!read_u32(p_payload, uint64_t(prefix) + 0x10, layout) ||
			!read_i32(p_payload, uint64_t(prefix) + 0x14, section_count) ||
			!read_i32(p_payload, uint64_t(prefix) + 0x18, contents_section)) {
		return core::make_error("edge packfile: truncated header fields");
	}
	if (file_version != int32_t(kPackFileVersion)) {
		return core::make_error("edge packfile: file version " + std::to_string(file_version));
	}
	if (layout != kPackLayout32) {
		return core::make_error("edge packfile: layout rules are not the 32-bit copy 1 layout");
	}
	if (section_count != int32_t(kSectionCount) || contents_section != int32_t(kContentsSection)) {
		return core::make_error("edge packfile: section count or contents section differs");
	}
	const uint64_t section_at = uint64_t(prefix) + 0x40;
	if (section_at + uint64_t(kSectionHeaderBytes) * kSectionCount > p_payload.size()) {
		return core::make_error("edge packfile: truncated section table");
	}
	if (!read_section_tag(p_payload, section_at, "__classnames__") ||
			!read_section_tag(p_payload, section_at + kSectionHeaderBytes * 2, "__data__")) {
		return core::make_error("edge packfile: section tags are not classnames then data");
	}
	SectionFields classnames, data;
	if (!read_section(p_payload, section_at, classnames) || !read_section(p_payload, section_at + kSectionHeaderBytes * 2, data)) {
		return core::make_error("edge packfile: malformed section header");
	}
	if (classnames.absolute_data_start < 0 || classnames.end < 0 || data.absolute_data_start < 0 ||
			data.local_fixups < 0 || data.virtual_fixups < 0 || data.exports < 0 || data.imports < 0 || data.end < 0) {
		return core::make_error("edge packfile: negative section offset");
	}
	const uint64_t class_start = uint64_t(prefix) + uint64_t(classnames.absolute_data_start);
	const uint64_t class_end = class_start + uint64_t(classnames.end);
	if (class_end > p_payload.size()) {
		return core::make_error("edge packfile: classnames section beyond the payload");
	}
	bool have_class = false;
	uint32_t class_offset = 0;
	for (uint64_t at = class_start; at + 5 <= class_end;) {
		if (p_payload[size_t(at + 4)] != 0x09) {
			break;
		}
		const uint64_t name_at = at + 5;
		uint64_t stop = name_at;
		while (stop < class_end && p_payload[size_t(stop)] != 0) {
			++stop;
		}
		if (stop >= class_end) {
			return core::make_error("edge packfile: unterminated class name");
		}
		const std::string_view name(reinterpret_cast<const char *>(p_payload.data() + name_at), size_t(stop - name_at));
		if (name == kDecorationClassName) {
			if (have_class) {
				return core::make_error("edge packfile: duplicate GlobalDecorationData class name");
			}
			have_class = true;
			class_offset = uint32_t(name_at - class_start);
		}
		at = stop + 1;
	}
	if (!have_class) {
		return core::make_error("edge packfile: no GlobalDecorationData class name");
	}
	const uint64_t data_at = uint64_t(prefix) + uint64_t(data.absolute_data_start);
	const uint64_t data_end = data_at + uint64_t(data.end);
	if (data_at > p_payload.size() || data_end > p_payload.size()) {
		return core::make_error("edge packfile: data section beyond the payload");
	}
	const uint64_t virtual_at = uint64_t(data.virtual_fixups);
	const uint64_t virtual_limit = uint64_t(std::min({ data.exports, data.imports, data.end }));
	if (virtual_at > virtual_limit || data_end - data_at < virtual_limit) {
		return core::make_error("edge packfile: virtual fixup table outside the data section");
	}
	const uint64_t table_at = data_at + virtual_at;
	const uint64_t table_end = data_at + virtual_limit;
	bool have_object = false;
	uint32_t object_offset = 0;
	for (uint64_t at = table_at; at + 12 <= table_end; at += 12) {
		int32_t object = 0, second = 0, class_name = 0;
		if (!read_i32(p_payload, at, object) || !read_i32(p_payload, at + 4, second) ||
				!read_i32(p_payload, at + 8, class_name)) {
			return core::make_error("edge packfile: truncated virtual fixup entry");
		}
		if (object == -1) {
			break;
		}
		if (object < 0 || second != 0 || class_name < 0) {
			return core::make_error("edge packfile: malformed virtual fixup entry");
		}
		if (uint32_t(class_name) == class_offset) {
			if (have_object) {
				return core::make_error("edge packfile: duplicate GlobalDecorationData object");
			}
			have_object = true;
			object_offset = uint32_t(object);
		}
	}
	if (!have_object) {
		return core::make_error("edge packfile: virtual fixups hold no GlobalDecorationData object");
	}
	if (uint64_t(object_offset) + kObjectBytes > data_end - data_at) {
		return core::make_error("edge packfile: GlobalDecorationData object beyond the data section");
	}
	const uint64_t object_at = data_at + object_offset;
	if (!zero_range(p_payload, object_at, 8)) {
		return core::make_error("edge packfile: GlobalDecorationData header is not zero");
	}
	const std::array<uint32_t, 7> member_offsets{ 0x08, 0x14, 0x20, 0x2c, 0x38, 0x44, 0x50 };
	std::array<uint32_t, 7> sizes{};
	for (size_t i = 0; i < member_offsets.size(); ++i) {
		uint32_t ptr = 0, size = 0, cap = 0;
		if (!read_u32(p_payload, object_at + member_offsets[i], ptr) ||
				!read_u32(p_payload, object_at + member_offsets[i] + 4, size) ||
				!read_u32(p_payload, object_at + member_offsets[i] + 8, cap)) {
			return core::make_error("edge packfile: truncated array header");
		}
		if (ptr != 0 || cap != (kRawArrayCapFlag | size)) {
			return core::make_error("edge packfile: array header is not a zero pointer with the fixed-cap flag");
		}
		sizes[i] = size;
	}
	const uint32_t groups = sizes[0];
	const uint32_t count = sizes[2];
	if (sizes[1] != 0 || sizes[3] != 0 || sizes[4] != 0) {
		return core::make_error("edge packfile: bounding boxes, half transforms or compressed placements are not empty");
	}
	if (sizes[5] != count || sizes[6] != groups) {
		return core::make_error("edge packfile: indexBuffer or graphicsRanges size differs from the object counts");
	}
	if (count == 0 || count >= kEdgeMaxInstances || groups == 0 || groups > count) {
		return core::make_error("edge packfile: instance or group count out of range");
	}
	const uint64_t templates_at = align16(object_offset + kObjectBytes);
	const uint64_t raw_at = align16(templates_at + 4ull * groups);
	const uint64_t map_at = raw_at + 32ull * count;
	const uint64_t ends_at = align16(map_at + 2ull * count);
	const uint64_t arrays_end = ends_at + 2ull * groups;
	if (arrays_end > data_end - data_at) {
		return core::make_error("edge packfile: decoration arrays beyond the data section");
	}
	if (!zero_range(p_payload, object_at + kObjectBytes, templates_at - (object_offset + kObjectBytes)) ||
			!zero_range(p_payload, data_at + templates_at + 4ull * groups, raw_at - (templates_at + 4ull * groups)) ||
			!zero_range(p_payload, data_at + map_at + 2ull * count, ends_at - (map_at + 2ull * count))) {
		return core::make_error("edge packfile: non-zero alignment padding in the decoration arrays");
	}
	EdgeModelTable table;
	table.transforms.reserve(count);
	for (uint32_t i = 0; i < count; ++i) {
		EdgeCompactTransform entry;
		float values[8]{};
		for (size_t k = 0; k < 8; ++k) {
			if (!read_f32(p_payload, data_at + raw_at + 32ull * i + 4 * k, values[k])) {
				return core::make_error("edge packfile: truncated transform entry");
			}
			if (!std::isfinite(values[k])) {
				return core::make_error("edge packfile: non-finite transform value");
			}
		}
		entry.quaternion = { values[0], values[1], values[2], values[3] };
		entry.translation = { values[4], values[5], values[6], values[7] };
		const double norm = double(values[0]) * values[0] + double(values[1]) * values[1] +
				double(values[2]) * values[2] + double(values[3]) * values[3];
		if (std::fabs(norm - 1.0) > 1e-3) {
			return core::make_error("edge packfile: transform " + std::to_string(i) + " quaternion is not unit length");
		}
		if (values[7] != 1.0f) {
			return core::make_error("edge packfile: transform " + std::to_string(i) + " translation w is not 1");
		}
		table.transforms.push_back(entry);
	}
	table.id_map.resize(count);
	std::vector<uint8_t> seen(count, 0);
	for (uint32_t i = 0; i < count; ++i) {
		uint16_t id = 0;
		if (!read_u16(p_payload, data_at + map_at + 2ull * i, id) || id >= count) {
			return core::make_error("edge packfile: indexBuffer entry is not an instance id");
		}
		if (seen[id] != 0) {
			return core::make_error("edge packfile: indexBuffer repeats an instance id");
		}
		seen[id] = 1;
		table.id_map[i] = id;
	}
	table.group_ends.resize(groups);
	for (uint32_t i = 0; i < groups; ++i) {
		uint16_t end = 0;
		if (!read_u16(p_payload, data_at + ends_at + 2ull * i, end) || end > count) {
			return core::make_error("edge packfile: graphicsRanges entry beyond the instance count");
		}
		if (i > 0 && end <= table.group_ends[i - 1]) {
			return core::make_error("edge packfile: graphicsRanges are not strictly increasing");
		}
		table.group_ends[i] = end;
	}
	if (table.group_ends.back() != count) {
		return core::make_error("edge packfile: graphicsRanges does not end at the instance count");
	}
	if (r_source != nullptr) {
		*r_source = EdgeDecorationSource{ prefix, uint32_t(data.absolute_data_start), object_offset,
			uint32_t(raw_at), uint32_t(map_at), uint32_t(ends_at), uint32_t(data.virtual_fixups) };
	}
	return table;
}

namespace {

std::string partition_basename(std::string_view p_path) {
	const size_t slash = p_path.rfind('/');
	std::string_view name = slash == std::string_view::npos ? p_path : p_path.substr(slash + 1);
	return std::string(name);
}

std::string building_name_of(const core::EbxResolver &p_db, const core::EbxInstance &p_entity) {
	const std::optional<core::EbxInstance> mesh = p_db.follow(p_entity.data(), "Mesh");
	if (!mesh) {
		return {};
	}
	const std::optional<std::string_view> path = p_db.name_of(mesh->partition().guid());
	if (!path) {
		return {};
	}
	std::string name = partition_basename(*path);
	constexpr std::string_view suffix = "_destruction_mesh";
	if (name.size() > suffix.size() && name.ends_with(suffix)) {
		name.resize(name.size() - suffix.size());
	}
	return name;
}

std::optional<std::array<float, 4>> ebx_vec4(const core::EbxValue &p_value) {
	const std::optional<core::EbxValue> x = p_value.get("x"), y = p_value.get("y"), z = p_value.get("z"),
			w = p_value.get("w");
	if (!x || !y || !z || !w) {
		return std::nullopt;
	}
	const std::optional<float> fx = x->as_f32(), fy = y->as_f32(), fz = z->as_f32(), fw = w->as_f32();
	if (!fx || !fy || !fz || !fw) {
		return std::nullopt;
	}
	return std::array<float, 4>{ *fx, *fy, *fz, *fw };
}

std::string asset_name_of(const core::EbxInstance &p_asset) {
	if (const std::optional<core::EbxValue> value = p_asset.get("Name")) {
		if (const std::optional<std::string_view> text = value->as_str(); text && !text->empty()) {
			return std::string(*text);
		}
	}
	return {};
}

}

core::Result<EdgeBuildingAsset> read_edge_building_asset(
		const core::EbxResolver &p_db, const core::LevelMount &p_mount, const core::EbxInstance &p_entity) {
	EdgeBuildingAsset out;
	out.building = building_name_of(p_db, p_entity);
	if (out.building.empty()) {
		return core::make_error("edge building: entity has no destruction mesh name");
	}
	std::optional<core::EbxInstance> component;
	std::vector<core::EbxInstance> pending = p_db.follow_all(p_entity.data(), "Components");
	for (size_t seen = 0; seen < 256 && !pending.empty() && !component; ++seen) {
		const core::EbxInstance current = pending.back();
		pending.pop_back();
		if (current.is_a("EdgeModelComponentData")) {
			component = current;
			break;
		}
		for (const core::EbxInstance &child : p_db.follow_all(current.data(), "Components")) {
			pending.push_back(child);
		}
	}
	if (!component) {
		return core::make_error("edge building " + out.building + ": no EdgeModelComponentData");
	}
	const std::optional<core::EbxInstance> light_map = p_db.follow(p_entity.data(), "EdgeModelLightMapData");
	if (!light_map) {
		return core::make_error("edge building " + out.building + ": no EdgeModelLightMapData");
	}
	const std::optional<core::EbxValue> uvs_value = light_map->get("LightMapUvs");
	const core::OptionalEbxArray uvs = uvs_value ? uvs_value->as_array() : core::OptionalEbxArray();
	if (!uvs) {
		return core::make_error("edge building " + out.building + ": LightMapUvs is not an array");
	}
	out.light_map_uvs.reserve(uvs->size());
	for (const core::EbxValue value : *uvs) {
		const std::optional<std::array<float, 4>> v = ebx_vec4(value);
		if (!v) {
			return core::make_error("edge building " + out.building + ": malformed LightMapUvs entry");
		}
		out.light_map_uvs.push_back(*v);
	}
	out.max_instance_count = component->get("MaxInstanceCount")
			? component->get("MaxInstanceCount")->as_u32().value_or(0)
			: 0;
	const std::vector<core::EbxInstance> meshes = p_db.follow_all(component->data(), "RigidMeshes");
	out.rigid_meshes.reserve(meshes.size());
	for (const core::EbxInstance &mesh : meshes) {
		EdgeRigidMesh row;
		row.partition_guid = mesh.partition().guid();
		const std::optional<std::string_view> path = p_db.name_of(mesh.partition().guid());
		row.partition = path ? std::string(*path) : std::string();
		row.asset = asset_name_of(mesh);
		if (row.asset.empty()) {
			row.asset = partition_basename(row.partition);
		}
		core::Result<MeshMaterials> materials = mesh_materials(p_db, mesh, std::nullopt);
		if (!materials) {
			return core::make_error("edge building " + out.building + " " + row.partition + ": " + materials.error().message);
		}
		row.materials = std::move(materials->slots);
		out.rigid_meshes.push_back(std::move(row));
	}
	const std::optional<core::EbxInstance> physics = p_db.follow(p_entity.data(), "PhysicsData");
	if (!physics) {
		return core::make_error("edge building " + out.building + ": no PhysicsData");
	}
	std::string resource;
	if (const std::optional<core::EbxInstance> asset = p_db.follow(physics->data(), "Asset")) {
		resource = asset_name_of(*asset);
	}
	if (resource.empty()) {
		for (const core::EbxInstance &asset : p_db.follow_all(physics->data(), "ScaledAssets")) {
			resource = asset_name_of(asset);
			if (!resource.empty()) {
				break;
			}
		}
	}
	if (resource.empty()) {
		return core::make_error("edge building " + out.building + ": PhysicsData names no Havok asset");
	}
	out.resource = resource;
	core::Result<std::pair<core::ResInfo, std::vector<uint8_t>>> res = p_mount.read_res(resource);
	if (!res) {
		return core::make_error("edge building " + out.building + " res " + resource + ": " + res.error().message);
	}
	if (res->first.res_type != core::res::kResTypeHavokDestructionPhysicsData) {
		return core::make_error("edge building " + out.building + " res " + resource + ": not a HavokDestructionPhysicsData");
	}
	core::Result<EdgeModelTable> table = parse_edge_decoration(core::res::Bytes(res->second.data(), res->second.size()));
	if (!table) {
		return core::make_error("edge building " + out.building + " res " + resource + ": " + table.error().message);
	}
	out.table = std::move(*table);
	const uint32_t count = uint32_t(out.table.transforms.size());
	if (out.max_instance_count != count) {
		return core::make_error("edge building " + out.building + ": MaxInstanceCount differs from rawTransforms count");
	}
	if (out.light_map_uvs.size() != count) {
		return core::make_error("edge building " + out.building + ": LightMapUvs count differs from rawTransforms count");
	}
	if (out.rigid_meshes.size() != out.table.group_ends.size()) {
		return core::make_error("edge building " + out.building + ": RigidMeshes count differs from graphicsRanges count");
	}
	return out;
}

bool edge_pass_draws(uint8_t p_pass, bool p_cast_shadows) {
	return p_pass == 0 || p_pass == 4 || (p_pass == 3 && p_cast_shadows);
}

}
