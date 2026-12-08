#include "bf3/core/res/enlighten.h"

#include "bf3/core/res/res_loader.h"
#include "bf3/core/res_types.h"
#include "res_reader.h"

#include <algorithm>

namespace bf3::core::res {

namespace {

using detail::off;
using detail::Reader;

// SOURCE: notes R14-EN-probe-data D2 and its checker: the database's record block holds 48-byte records.
constexpr uint64_t kDatabaseRecordBytes = 48;
// SOURCE: bf3dump export res of all 72 EnlightenDatabase resources: the keyed list is a count and 88-byte records,
// and the probe-set count follows the last one.
constexpr uint64_t kKeyedRecordBytes = 88;
// SOURCE: bf3dump export res of every EnlightenProbeSet of the 72 databases: count at byte 180 and start at 184,
// whose ranges tile each database's probes in name order (notes R14-EN-probe-data D3).
constexpr uint64_t kProbeSetCountAt = 180;
constexpr uint64_t kProbeSetStartAt = 184;
// SOURCE: notes R15-EN-object-probe "Data fields": matrices at 0 and 64, box at 128 and 144, blend distance 160, grid
// 164, priority 176, the list and always-valid flags 188 and 189, cell table and position offsets 192 and 200.
constexpr uint64_t kProbeSetWorldToLocalAt = 64;
constexpr uint64_t kProbeSetBoxMinAt = 128;
constexpr uint64_t kProbeSetBoxMaxAt = 144;
constexpr uint64_t kProbeSetBlendAt = 160;
constexpr uint64_t kProbeSetGridAt = 164;
constexpr uint64_t kProbeSetPriorityAt = 176;
constexpr uint64_t kProbeSetListAt = 188;
constexpr uint64_t kProbeSetAlwaysValidAt = 189;
constexpr uint64_t kProbeSetCellsAt = 192;
constexpr uint64_t kProbeSetPositionsAt = 200;
constexpr uint64_t kMaxProbeSetCells = 1u << 20;
constexpr uint32_t kMaxDatabaseNames = 1u << 16;

bool skip_names(Reader &r, uint64_t &r_at, std::vector<std::string> *r_names) {
	const uint32_t count = r.u32(r_at);
	r_at = off(r_at, 4);
	if (!r.ok() || count > kMaxDatabaseNames) {
		return r.fail(ResError::malformed("name count", r_at));
	}
	for (uint32_t i = 0; i < count; ++i) {
		std::string name;
		if (!r.cstr(r_at, name)) {
			return false;
		}
		r_at = off(r_at, name.size() + 1);
		if (r_names != nullptr) {
			r_names->push_back(std::move(name));
		}
	}
	return true;
}

template <class T, class F>
bool read_records(Reader &r, uint64_t &r_at, uint64_t p_bytes, std::vector<T> &r_out, F p_read) {
	const uint32_t count = r.u32(r_at);
	r_at = off(r_at, 4);
	const uint64_t span = detail::mul(count, p_bytes);
	if (!r.has(r_at, span)) {
		return false;
	}
	r_out.resize(count);
	for (uint32_t i = 0; i < count; ++i) {
		p_read(off(r_at, uint64_t(i) * p_bytes), r_out[i]);
	}
	r_at = off(r_at, span);
	return r.ok();
}

std::array<Vec4, 4> matrix(Reader &r, uint64_t p_at) {
	return { r.vec4(p_at), r.vec4(off(p_at, 16)), r.vec4(off(p_at, 32)), r.vec4(off(p_at, 48)) };
}

template <class T> Result<T> load_typed(const LevelMount &p_mount, std::string_view p_name, uint32_t p_type) {
	Result<RawRes> raw = read_raw_res(p_mount, p_name);
	if (!raw) {
		return raw.error();
	}
	if (raw->res_type != p_type) {
		return make_error(
				"res " + raw->name + " is a " + res_type_name(raw->res_type) + ", not a " + res_type_name(p_type));
	}
	T out;
	const ResError e = T::parse(raw->bytes(), out);
	if (!e.ok()) {
		return make_error("res " + raw->name + ": " + e.message());
	}
	return out;
}

}

ResError StaticEnlightenDatabase::parse(Bytes p_payload, StaticEnlightenDatabase &r_out) {
	r_out = StaticEnlightenDatabase();
	Reader r(p_payload);
	r_out.valid = r.u8(0) != 0;
	if (!r.ok() || !r_out.valid) {
		return r.error();
	}
	r_out.size_a = r.u32(1);
	r_out.size_b = r.u32(5);
	const uint32_t count = r.u32(9);
	if (!r.ok()) {
		return r.error();
	}
	if (count > kMaxEnlightenProbes) {
		return ResError::unsupported("probe count", count);
	}
	const uint64_t records = 13;
	if (r.size() != records + uint64_t(count) * kEnlightenProbeBytes) {
		return ResError::malformed("payload size against the probe count", r.size());
	}
	r_out.probes.resize(count);
	for (uint32_t i = 0; i < count; ++i) {
		for (size_t row = 0; row < kEnlightenProbeRows; ++row) {
			r_out.probes[i][row] = r.vec4(records + uint64_t(i) * kEnlightenProbeBytes + row * 16);
		}
	}
	return r.error();
}

ResError EnlightenDatabase::parse(Bytes p_payload, EnlightenDatabase &r_out) {
	r_out = EnlightenDatabase();
	Reader r(p_payload);
	r_out.valid = r.u8(0) != 0;
	if (!r.ok() || !r_out.valid) {
		return r.error();
	}
	r_out.dynamic = r.u8(1) != 0;
	uint64_t at = 10;
	const auto tile = [&r](uint64_t p_at, EnlightenTerrainTile &r_tile) {
		r_tile.min = r.vec3(p_at);
		r_tile.max = r.vec3(off(p_at, 12));
		r_tile.uv_transform = r.vec4(off(p_at, 24));
		r_tile.uv_translation = { r.f32(off(p_at, 40)), r.f32(off(p_at, 44)) };
	};
	const auto instance = [&r](uint64_t p_at, EnlightenMeshInstance &r_instance) {
		const Bytes guid = r.slice(p_at, 16);
		if (!guid.empty()) {
			r_instance.mesh = Guid::from_bytes(guid.data());
		}
		for (size_t row = 0; row < 4; ++row) {
			r_instance.rows[row] = r.vec3(off(p_at, 16 + row * 12));
		}
		r_instance.uv_transform = r.vec4(off(p_at, 64));
		r_instance.uv_translation = { r.f32(off(p_at, 80)), r.f32(off(p_at, 84)) };
	};
	if (!skip_names(r, at, nullptr) || !read_records(r, at, kDatabaseRecordBytes, r_out.terrain_tiles, tile) ||
			!read_records(r, at, kKeyedRecordBytes, r_out.mesh_instances, instance) ||
			!skip_names(r, at, &r_out.probe_sets)) {
		return r.error();
	}
	r_out.probe_count = r.u32(at);
	if (!r.ok()) {
		return r.error();
	}
	// WHY: SP_Valley's two dynamic databases carry more data after the count (bf3dump export res); the others one byte.
	if (!r_out.dynamic && r.size() != off(at, 5)) {
		return ResError::malformed("bytes after the probe count", off(at, 4));
	}
	return ResError();
}

ResError EnlightenProbeSet::parse(Bytes p_payload, EnlightenProbeSet &r_out) {
	r_out = EnlightenProbeSet();
	Reader r(p_payload);
	r_out.local_to_world = matrix(r, 0);
	r_out.world_to_local = matrix(r, kProbeSetWorldToLocalAt);
	r_out.box_min = r.vec3(kProbeSetBoxMinAt);
	r_out.box_max = r.vec3(kProbeSetBoxMaxAt);
	r_out.blend_distance = r.f32(kProbeSetBlendAt);
	for (size_t a = 0; a < 3; ++a) {
		r_out.grid[a] = r.u32(kProbeSetGridAt + a * 4);
	}
	r_out.priority = r.i32(kProbeSetPriorityAt);
	r_out.count = r.u32(kProbeSetCountAt);
	r_out.start = r.u32(kProbeSetStartAt);
	r_out.list = r.u8(kProbeSetListAt) != 0;
	r_out.always_valid = r.u8(kProbeSetAlwaysValidAt) != 0;
	const uint64_t cells_at = r.u64(kProbeSetCellsAt);
	const uint64_t positions_at = r.u64(kProbeSetPositionsAt);
	if (!r.ok()) {
		return r.error();
	}
	if (r_out.list) {
		if (r_out.count > kMaxEnlightenProbes) {
			return ResError::unsupported("probe positions", r_out.count);
		}
		if (!r.has(positions_at, detail::mul(r_out.count, 16))) {
			return r.error();
		}
		r_out.positions.resize(r_out.count);
		for (uint32_t i = 0; i < r_out.count; ++i) {
			r_out.positions[i] = r.vec3(off(positions_at, uint64_t(i) * 16));
		}
		return r.error();
	}
	const uint64_t cells = detail::mul(detail::mul(r_out.grid[0], r_out.grid[1]), r_out.grid[2]);
	if (cells > kMaxProbeSetCells) {
		return ResError::unsupported("probe grid cells", uint32_t(std::min<uint64_t>(cells, UINT32_MAX)));
	}
	if (!r.has(cells_at, cells * 4)) {
		return r.error();
	}
	r_out.cells.resize(size_t(cells));
	for (size_t i = 0; i < r_out.cells.size(); ++i) {
		r_out.cells[i] = r.u32(off(cells_at, uint64_t(i) * 4));
		if (r_out.cells[i] >= r_out.count) {
			return ResError::malformed("probe grid cell outside the set's records", off(cells_at, uint64_t(i) * 4));
		}
	}
	return r.error();
}

Result<StaticEnlightenDatabase> load_static_enlighten_database(const LevelMount &p_mount, std::string_view p_name) {
	return load_typed<StaticEnlightenDatabase>(p_mount, p_name, res_type::kStaticEnlightenDatabase);
}

Result<EnlightenDatabase> load_enlighten_database(const LevelMount &p_mount, std::string_view p_name) {
	return load_typed<EnlightenDatabase>(p_mount, p_name, res_type::kEnlightenDatabase);
}

Result<EnlightenProbeSet> load_enlighten_probe_set(const LevelMount &p_mount, std::string_view p_name) {
	return load_typed<EnlightenProbeSet>(p_mount, p_name, res_type::kEnlightenProbeSet);
}

}
