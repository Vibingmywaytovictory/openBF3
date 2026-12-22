#include "bf3/render/edge_light_map.h"

#include "bf3/core/res/res_types.h"

#include <algorithm>
#include <cmath>

namespace bf3::render {

namespace {

// SOURCE: notes R19-MT-edgedec D4 and checker (R17-EN-lm-multi M7 e): I = 16 luma (c.g, 1 - c.g - c.r, c.r),
// with no direction factor.
constexpr float kEdgeLumaScale = 16.0f;

std::array<float, 2> edge_uv(const core::res::EnlightenMeshInstance &p_building, float p_a, float p_b) {
	const core::res::Vec4 &t = p_building.uv_transform;
	const core::res::Vec2 &o = p_building.uv_translation;
	const double u = double(t[0]) * double(p_a) + double(t[1]) * double(p_b) + double(o[0]);
	const double v = double(t[2]) * double(p_a) + double(t[3]) * double(p_b) + double(o[1]);
	return { static_cast<float>(u), static_cast<float>(v) };
}

// SOURCE: notes R19-MT-edgedec D2 and checker: the quaternion is normalised and expanded to three rotation rows
// with the packed scale; translation xyz is copied with w forced to 1.0.
// INFERRED: row signs use the right-handed column-vector convention. Settle: a non-identity shipped transform.
std::array<float, 12> edge_rotation_rows(const std::array<float, 4> &p_quaternion) {
	const double x = p_quaternion[0], y = p_quaternion[1], z = p_quaternion[2], w = p_quaternion[3];
	const double norm = x * x + y * y + z * z + w * w;
	const double inv = norm > 0.0 ? 1.0 / std::sqrt(norm) : 0.0;
	const double nx = x * inv, ny = y * inv, nz = z * inv, nw = w * inv;
	std::array<float, 12> rows{};
	rows[0] = float(1.0 - 2.0 * (ny * ny + nz * nz));
	rows[1] = float(2.0 * (nx * ny - nz * nw));
	rows[2] = float(2.0 * (nx * nz + ny * nw));
	rows[4] = float(2.0 * (nx * ny + nz * nw));
	rows[5] = float(1.0 - 2.0 * (nx * nx + nz * nz));
	rows[6] = float(2.0 * (ny * nz - nx * nw));
	rows[8] = float(2.0 * (nx * nz - ny * nw));
	rows[9] = float(2.0 * (ny * nz + nx * nw));
	rows[10] = float(1.0 - 2.0 * (nx * nx + ny * ny));
	return rows;
}

}

std::array<uint16_t, 4> edge_light_map_uv_bits(
		const core::res::EnlightenMeshInstance &p_building, const core::res::Vec4 &p_uvs) {
	const std::array<float, 2> uv0 = edge_uv(p_building, p_uvs[0], p_uvs[1]);
	const std::array<float, 2> uv1 = edge_uv(p_building, p_uvs[2], p_uvs[3]);
	return { core::res::half_bits(uv0[0]), core::res::half_bits(uv0[1]), core::res::half_bits(uv1[0]),
		core::res::half_bits(uv1[1]) };
}

EdgeLightMapUvs edge_light_map_uvs(
		const core::res::EnlightenMeshInstance &p_building, const core::res::Vec4 &p_uvs) {
	const std::array<uint16_t, 4> bits = edge_light_map_uv_bits(p_building, p_uvs);
	return { std::array<float, 2>{ core::res::half_to_f32(bits[0]), core::res::half_to_f32(bits[1]) },
		std::array<float, 2>{ core::res::half_to_f32(bits[2]), core::res::half_to_f32(bits[3]) } };
}

std::array<float, 3> edge_irradiance(float p_luma, const std::array<float, 4> &p_chroma) {
	const float l = kEdgeLumaScale * p_luma;
	return { l * p_chroma[1], l * (1.0f - p_chroma[1] - p_chroma[0]), l * p_chroma[0] };
}

std::array<float, 3> edge_blend(
		const std::array<float, 3> &p_first, const std::array<float, 3> &p_second, float p_weight) {
	return { p_second[0] + p_weight * (p_first[0] - p_second[0]), p_second[1] + p_weight * (p_first[1] - p_second[1]),
		p_second[2] + p_weight * (p_first[2] - p_second[2]) };
}

// STAND-IN: bilinear clamp fetch for the edge light-map sampler; both edge materials sample anisotropic + clamp
// (notes R19 D6: block 726 slot 1, block 796 slot 4, minLod -FLT_MAX, global bias/max-aniso). Settle: GPU sampler.
std::array<float, 3> edge_light_map_irradiance(
		const LightMapImages &p_images, const EdgeLightMapUvs &p_uvs, float p_weight) {
	const auto at = [&](const std::array<float, 2> &p_uv) {
		return edge_irradiance(sample_light_map(p_images.luma, p_uv[0], p_uv[1])[0],
				sample_light_map(p_images.chroma, p_uv[0], p_uv[1]));
	};
	return edge_blend(at(p_uvs.first), at(p_uvs.second), p_weight);
}

EdgeActiveMask edge_active_mask(const EdgeModelTable &p_table, std::span<const EdgeActiveRange> p_ranges) {
	EdgeActiveMask mask{};
	for (const EdgeActiveRange &range : p_ranges) {
		// SOURCE: notes R21-MT-edgedraw L2 and checker: the engine admits a pair only when start < (start+length)
		// in 16-bit wrap arithmetic, then maps positions start+j through id_map.
		const uint16_t end = uint16_t(range.start + range.length);
		if (range.start >= end) {
			continue;
		}
		for (uint32_t k = 0; k < range.length; ++k) {
			const uint16_t position = uint16_t(range.start + k);
			if (position >= p_table.id_map.size()) {
				break;
			}
			const uint16_t id = p_table.id_map[position];
			if (id < kEdgeMaxInstances) {
				mask[id] = 1;
			}
		}
	}
	return mask;
}

std::vector<EdgeActiveRange> edge_active_ranges(std::span<const EdgeActiveEntry> p_entries) {
	std::vector<EdgeActiveRange> out;
	for (const EdgeActiveEntry &entry : p_entries) {
		if (!entry.present) {
			continue;
		}
		out.insert(out.end(), entry.pairs.begin(), entry.pairs.end());
	}
	return out;
}

EdgeActiveMask edge_active_mask_entries(const EdgeModelTable &p_table, std::span<const EdgeActiveEntry> p_entries) {
	const std::vector<EdgeActiveRange> ranges = edge_active_ranges(p_entries);
	return edge_active_mask(p_table, ranges);
}

bool edge_transition_clears_entry(uint8_t p_child_byte_0b) {
	return p_child_byte_0b != 1;
}

bool edge_clear_active_entry(std::span<EdgeActiveEntry> r_entries, uint32_t p_active_count, uint32_t p_child_index) {
	if (p_child_index >= r_entries.size() || p_child_index >= p_active_count || !r_entries[p_child_index].present) {
		return false;
	}
	r_entries[p_child_index] = EdgeActiveEntry{};
	return true;
}

EdgeListResult edge_list_active(const EdgeModelTable &p_table, std::span<const core::res::Vec4> p_light_map_uvs,
		std::span<const EdgeActiveRange> p_ranges) {
	EdgeListResult out;
	out.group_counts.assign(p_table.group_ends.size(), 0);
	const uint32_t count = std::min<uint32_t>(uint32_t(p_table.transforms.size()), kEdgeMaxInstances);
	if (count == 0) {
		return out;
	}
	const EdgeActiveMask mask = edge_active_mask(p_table, p_ranges);
	uint32_t start = 0;
	for (size_t g = 0; g < p_table.group_ends.size(); ++g) {
		const uint32_t end = std::min<uint32_t>(p_table.group_ends[g], count);
		for (uint32_t id = start; id < end; ++id) {
			if (mask[id] == 0) {
				continue;
			}
			EdgeListerRecord record;
			record.rotation = edge_rotation_rows(p_table.transforms[id].quaternion);
			const std::array<float, 4> &t = p_table.transforms[id].translation;
			record.translation = { t[0], t[1], t[2], 1.0f };
			if (id < p_light_map_uvs.size()) {
				record.light_map_uvs = p_light_map_uvs[id];
			}
			record.group = uint32_t(g);
			out.records.push_back(record);
			++out.group_counts[g];
		}
		start = std::max(start, end);
	}
	return out;
}

EdgeSlot edge_pack_slot(const EdgeListerRecord &p_record, const core::res::EnlightenMeshInstance *p_light_map) {
	EdgeSlot slot{};
	const std::array<float, 12> values = { p_record.rotation[0], p_record.rotation[4], p_record.rotation[8],
		p_record.translation[0], p_record.rotation[1], p_record.rotation[5], p_record.rotation[9],
		p_record.translation[1], p_record.rotation[2], p_record.rotation[6], p_record.rotation[10],
		p_record.translation[2] };
	for (size_t i = 0; i < values.size(); ++i) {
		slot[i] = core::res::half_bits(values[i]);
	}
	if (p_light_map != nullptr) {
		const std::array<uint16_t, 4> uv = edge_light_map_uv_bits(*p_light_map, p_record.light_map_uvs);
		for (size_t i = 0; i < uv.size(); ++i) {
			slot[12 + i] = uv[i];
		}
	}
	return slot;
}

bool edge_building_draws(const EdgeVisibility &p_visibility) {
	return p_visibility.static_model_enable && p_visibility.edge_models_enable &&
			(p_visibility.building_view_mask & p_visibility.job_views) != 0 &&
			p_visibility.camera_distance <= p_visibility.view_distance && p_visibility.render_set;
}

bool edge_slot_budget_commit(EdgeSlotBudget &r_budget, uint32_t p_count) {
	if (uint64_t(r_budget.used) + p_count > r_budget.limit) {
		return false;
	}
	r_budget.used += p_count;
	return true;
}

}
