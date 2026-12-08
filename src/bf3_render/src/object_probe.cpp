#include "bf3/render/object_probe.h"

#include "bf3/core/superbundle_mount.h"
#include "bf3/core/util/text.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace bf3::render {

namespace {

using core::Vec3;
using core::res::EnlightenProbeSet;
using core::res::Vec4;

// SOURCE: notes R15-EN-object-probe P5 and its checker C7: the walk starts at previous priority 100000 and maximum
// priority -1.
constexpr int32_t kFirstPreviousPriority = 100000;
constexpr int32_t kNoPriority = -1;
// SOURCE: notes R15-EN-object-probe P7 and its checker C9: the nearest authored probe is taken below 10 m^2.
constexpr float kNearestSquaredDistance = 10.0f;

Vec3 transform_point(const std::array<Vec4, 4> &p_rows, const Vec3 &p_p) {
	Vec3 out;
	for (size_t a = 0; a < 3; ++a) {
		out[a] = p_p.x * p_rows[0][a] + p_p.y * p_rows[1][a] + p_p.z * p_rows[2][a] + p_rows[3][a];
	}
	return out;
}

bool inside_box(const EnlightenProbeSet &p_set, const Vec3 &p_q) {
	for (size_t a = 0; a < 3; ++a) {
		if (p_q[a] < p_set.box_min[a] || p_q[a] > p_set.box_max[a]) {
			return false;
		}
	}
	return true;
}

void add_scaled(ProbeRows &r_sum, const ProbeRows &p_rows, float p_w) {
	for (size_t row = 0; row < r_sum.size(); ++row) {
		for (size_t c = 0; c < 4; ++c) {
			r_sum[row][c] += p_rows[row][c] * p_w;
		}
	}
}

const ProbeRows *record(const ProbeField &p_field, const ProbeVolume &p_volume, uint32_t p_index) {
	const uint64_t at = uint64_t(p_volume.records) + p_volume.set.start + p_index;
	return at < p_field.records.size() ? &p_field.records[size_t(at)] : nullptr;
}

// SOURCE: notes R15-EN-object-probe P6 and its checker C8: trilinear over the cell centres, g = n (q - min) /
// (max - min) - 0.5 raised to 0, the lower cell floor(g) and the upper one cell up, both held to n - 1.
ProbeRows sample_volume(const ProbeField &p_field, const ProbeVolume &p_volume, const Vec3 &p_q) {
	const EnlightenProbeSet &s = p_volume.set;
	std::array<uint32_t, 3> lo{}, hi{};
	std::array<float, 3> f{};
	for (size_t a = 0; a < 3; ++a) {
		const uint32_t n = std::max<uint32_t>(s.grid[a], 1);
		const float extent = s.box_max[a] - s.box_min[a];
		const float g = std::max(extent > 0.0f ? float(n) * (p_q[a] - s.box_min[a]) / extent - 0.5f : 0.0f, 0.0f);
		const float floor_g = std::floor(g);
		lo[a] = uint32_t(std::min(floor_g, float(n - 1)));
		hi[a] = std::min(lo[a] + 1, n - 1);
		f[a] = g - floor_g;
	}
	ProbeRows out{};
	for (uint32_t corner = 0; corner < 8; ++corner) {
		std::array<uint32_t, 3> cell{};
		float w = 1.0f;
		for (size_t a = 0; a < 3; ++a) {
			const bool up = ((corner >> a) & 1u) != 0;
			cell[a] = up ? hi[a] : lo[a];
			w *= up ? f[a] : 1.0f - f[a];
		}
		const size_t index = (size_t(cell[2]) * s.grid[1] + cell[1]) * s.grid[0] + cell[0];
		if (w == 0.0f || index >= s.cells.size()) {
			continue;
		}
		if (const ProbeRows *r = record(p_field, p_volume, s.cells[index])) {
			add_scaled(out, *r, w);
		}
	}
	return out;
}

}

core::Result<ProbeField> read_probe_field(const GlobalProbe &p_global, const core::LevelMount &p_mount) {
	ProbeField out;
	if (!p_global.on) {
		return out;
	}
	out.global = p_global.rows;
	for (const ProbeDatabase &d : p_global.databases) {
		// WHY: only a database paired with a static one has its probes filled; an unpaired one is the runtime solve's.
		if (d.partner.empty()) {
			continue;
		}
		core::Result<core::res::EnlightenDatabase> database = core::res::load_enlighten_database(p_mount, d.database);
		if (!database) {
			return database.error();
		}
		core::Result<core::res::StaticEnlightenDatabase> records =
				core::res::load_static_enlighten_database(p_mount, d.partner);
		if (!records) {
			return records.error();
		}
		const uint32_t base = uint32_t(out.records.size());
		out.records.insert(out.records.end(), records->probes.begin(), records->probes.end());
		for (const std::string &name : database->probe_sets) {
			const std::string lower = core::to_lower_ascii(name);
			core::Result<EnlightenProbeSet> set = core::res::load_enlighten_probe_set(p_mount, lower);
			if (!set) {
				return set.error();
			}
			if (uint64_t(set->start) + set->count > records->probes.size()) {
				return core::make_error(lower + ": records " + std::to_string(set->start) + " + " +
						std::to_string(set->count) + " outside " + d.partner);
			}
			out.volumes.push_back(ProbeVolume{ lower, std::move(*set), base });
		}
	}
	// SOURCE: notes R15-EN-object-probe P5 step 1 and its checker C10: candidates in descending priority, equal
	// priorities in set order.
	std::stable_sort(out.volumes.begin(), out.volumes.end(),
			[](const ProbeVolume &p_a, const ProbeVolume &p_b) { return p_a.set.priority > p_b.set.priority; });
	out.on = true;
	return out;
}

// SOURCE: notes R15-EN-object-probe P5 and checker C7: inside 1, or max(1 - W, 0) below the top priority; outside
// 1 - d / blend from the clamped point; stop below the previous priority after an inside hit; global fills W to 1.
// INFERRED: every volume is a candidate in place of the level's XZ cell lists (notes R15-EN-object-probe TV1: a set
// outside a cell cannot contribute). Settle: the acceleration grid's build read.
ProbeSample sample_probe_field(const ProbeField &p_field, const Vec3 &p_position) {
	ProbeSample out;
	if (!p_field.on) {
		return out;
	}
	ProbeRows sum{};
	float total = 0.0f;
	int32_t highest = kNoPriority;
	int32_t previous = kFirstPreviousPriority;
	bool inside_hit = false;
	for (size_t v = 0; v < p_field.volumes.size(); ++v) {
		const ProbeVolume &volume = p_field.volumes[v];
		const EnlightenProbeSet &s = volume.set;
		if (s.list) {
			continue;
		}
		if (inside_hit && s.priority < previous) {
			break;
		}
		previous = s.priority;
		const Vec3 q = transform_point(s.world_to_local, p_position);
		float w = 0.0f;
		const bool inside = inside_box(s, q);
		if (inside) {
			inside_hit = true;
			w = s.priority < highest ? std::max(1.0f - total, 0.0f) : 1.0f;
		} else {
			Vec3 clamped;
			for (size_t a = 0; a < 3; ++a) {
				clamped[a] = std::clamp(q[a], s.box_min[a], s.box_max[a]);
			}
			const Vec3 back = transform_point(s.local_to_world, clamped);
			const float d = std::sqrt((back.x - p_position.x) * (back.x - p_position.x) +
					(back.y - p_position.y) * (back.y - p_position.y) +
					(back.z - p_position.z) * (back.z - p_position.z));
			w = s.blend_distance > 0.0f ? 1.0f - d / s.blend_distance : 0.0f;
			if (w <= 0.0f) {
				continue;
			}
		}
		add_scaled(sum, sample_volume(p_field, volume, q), w);
		total += w;
		highest = std::max(highest, s.priority);
		out.weights.push_back(ProbeWeight{ uint32_t(v), w, inside });
	}
	if (total <= 0.0f) {
		out.rows = p_field.global;
		out.global_weight = 1.0f;
		return out;
	}
	if (total < 1.0f) {
		out.global_weight = 1.0f - total;
		add_scaled(sum, p_field.global, out.global_weight);
		total = 1.0f;
	}
	add_scaled(out.rows, sum, 1.0f / total);
	return out;
}

// SOURCE: notes R15-EN-object-probe P7 and its checker C9: the nearest authored probe of the list sets below 10 m^2,
// else the global record.
ProbeRows nearest_authored_probe(const ProbeField &p_field, const Vec3 &p_position) {
	if (!p_field.on) {
		return ProbeRows{};
	}
	const ProbeRows *best = nullptr;
	float best_d2 = kNearestSquaredDistance;
	for (const ProbeVolume &volume : p_field.volumes) {
		if (!volume.set.list) {
			continue;
		}
		for (uint32_t i = 0; i < volume.set.positions.size(); ++i) {
			const Vec3 &at = volume.set.positions[i];
			const float d2 = (at.x - p_position.x) * (at.x - p_position.x) +
					(at.y - p_position.y) * (at.y - p_position.y) + (at.z - p_position.z) * (at.z - p_position.z);
			if (d2 < best_d2) {
				if (const ProbeRows *r = record(p_field, volume, i)) {
					best = r;
					best_d2 = d2;
				}
			}
		}
	}
	return best != nullptr ? *best : p_field.global;
}

std::array<float, 3> probe_irradiance(const ProbeRows &p_rows, const Vec3 &p_normal) {
	std::array<float, 3> e{};
	for (size_t c = 0; c < 3; ++c) {
		const Vec4 &row = p_rows[c];
		e[c] = std::max(0.0f, row[0] * p_normal.x + row[1] * p_normal.y + row[2] * p_normal.z + row[3]);
	}
	return e;
}

}
