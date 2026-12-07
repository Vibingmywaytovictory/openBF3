#include "bf3/core/res/enlighten.h"

#include "bf3/core/res/res_loader.h"
#include "bf3/core/res_types.h"
#include "res_reader.h"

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

bool skip_records(Reader &r, uint64_t &r_at, uint64_t p_bytes) {
	const uint32_t count = r.u32(r_at);
	r_at = off(r_at, 4);
	const uint64_t span = detail::mul(count, p_bytes);
	if (!r.has(r_at, span)) {
		return false;
	}
	r_at = off(r_at, span);
	return true;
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
	if (!skip_names(r, at, nullptr) || !skip_records(r, at, kDatabaseRecordBytes) ||
			!skip_records(r, at, kKeyedRecordBytes) || !skip_names(r, at, &r_out.probe_sets)) {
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
	r_out.count = r.u32(kProbeSetCountAt);
	r_out.start = r.u32(kProbeSetStartAt);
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
