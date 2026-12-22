#pragma once

#include "bf3/core/res/enlighten.h"
#include "bf3/render/surface_light.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace bf3::render {

struct EdgeLightMapUvs {
	std::array<float, 2> first{};
	std::array<float, 2> second{};
};

// SOURCE: notes R19-MT-edgedec D3 and checker: (x, y) is UV0/I_0 and (z, w) is UV1/I_1; u = T.x a + T.y b + t.x,
// v = T.z a + T.w b + t.y in double, rounded to float and stored as IEEE binary16.
std::array<uint16_t, 4> edge_light_map_uv_bits(
		const core::res::EnlightenMeshInstance &p_building, const core::res::Vec4 &p_uvs);

EdgeLightMapUvs edge_light_map_uvs(const core::res::EnlightenMeshInstance &p_building, const core::res::Vec4 &p_uvs);

std::array<float, 3> edge_irradiance(float p_luma, const std::array<float, 4> &p_chroma);

// SOURCE: notes R19-MT-edgedec D4 and checker: w is the red channel of vertex Color0 (usage 30, normalized UByte4,
// R8G8B8A8_UNORM, byte / 255); shipped Color0 is black or white only (w = 0 or 1).
std::array<float, 3> edge_blend(
		const std::array<float, 3> &p_first, const std::array<float, 3> &p_second, float p_weight);

std::array<float, 3> edge_light_map_irradiance(
		const LightMapImages &p_images, const EdgeLightMapUvs &p_uvs, float p_weight);

// SOURCE: notes R19-MT-edgedec D2 and checker: under 1024 32-byte compact entries, a ushort id map permutation
// and cumulative ushort group ends; the active mask is 1024 bytes with one byte per instance id.
inline constexpr uint32_t kEdgeMaxInstances = 1024;
inline constexpr uint32_t kEdgeRecordBytes = 96;
inline constexpr uint32_t kEdgeSlotBytes = 32;
// SOURCE: notes R19-MT-edgedec D5 and checker: GameRenderSettings.EdgeModelMaxVisibleInstanceCount defaults to
// 2048 and EdgeModelViewDistance to 50 m.
inline constexpr uint32_t kEdgeModelMaxVisibleInstanceCountDefault = 2048;
inline constexpr float kEdgeModelViewDistanceDefault = 50.0f;

// SOURCE: notes R19-MT-edgedec D2 and checker: 32-byte compact entry = quaternion (x, y, z, w) then translation
// (x, y, z) and an unused fourth lane that expansion overwrites with 1.0.
struct EdgeCompactTransform {
	std::array<float, 4> quaternion{};
	std::array<float, 4> translation{};
};
static_assert(sizeof(EdgeCompactTransform) == 32);

// WHY: the caller supplies the table arrays (read_edge_building_asset in edge_models.h parses the shipped
// packfile); the active-list source at load is untraced (notes R21-MT-edgedraw), so ranges stay a caller input.
struct EdgeModelTable {
	std::vector<EdgeCompactTransform> transforms;
	std::vector<uint16_t> id_map;
	std::vector<uint16_t> group_ends;
};

struct EdgeActiveRange {
	uint16_t start = 0;
	uint16_t length = 0;

	bool operator==(const EdgeActiveRange &) const = default;
};

// SOURCE: notes R21 L2 and checker 4-5: entries are 12-byte headers indexed by child; 48-byte records hold a
// refcounted pointer, pair pointer, ushort count at +8 and flags at +0xc (no 4-byte prefix); pairs select id_map.
// SOURCE: notes R21 checker 12: no entry creator was found; the constructor starts empty and clears are destroy paths.
struct EdgeActiveEntry {
	bool present = false;
	std::vector<EdgeActiveRange> pairs;
};

using EdgeActiveMask = std::array<uint8_t, kEdgeMaxInstances>;

// SOURCE: notes R19-MT-edgedec D2 and checker: each (start, length) range maps positions through the ushort id map
// to instance ids, setting one byte per id in the 1024-byte zeroed mask.
EdgeActiveMask edge_active_mask(const EdgeModelTable &p_table, std::span<const EdgeActiveRange> p_ranges);

// SOURCE: notes R21-MT-edgedraw L2 and checker correction 12: entries are indexed by child/part index 0..count-1,
// and present entries contribute their pair ranges to the mask while absent entries contribute nothing.
std::vector<EdgeActiveRange> edge_active_ranges(std::span<const EdgeActiveEntry> p_entries);
EdgeActiveMask edge_active_mask_entries(const EdgeModelTable &p_table, std::span<const EdgeActiveEntry> p_entries);

// SOURCE: notes R21 L2 and checker 6, 8: a transition clears only when child byte +0x0b != 1 (selected lists always),
// display +0x20 never removes an edge entry, no path re-adds one, and part destruction frees the matching index.
bool edge_transition_clears_entry(uint8_t p_child_byte_0b);
bool edge_clear_active_entry(std::span<EdgeActiveEntry> r_entries, uint32_t p_active_count, uint32_t p_child_index);

// SOURCE: notes R19-MT-edgedec D2 and checker: one 96-byte record per active instance with three 4-float rotation
// rows (lane 3 ignored by the packer), translation xyz and scale 1.0, raw LightMapUvs[id] and its group index.
struct EdgeListerRecord {
	std::array<float, 12> rotation{};
	std::array<float, 4> translation{ 0.0f, 0.0f, 0.0f, 1.0f };
	std::array<float, 4> light_map_uvs{};
	uint32_t group = 0;
	// WHY: the 96-byte lister record has 12 trailing bytes the slot packer does not read.
	std::array<uint8_t, 12> trailing{};
};
static_assert(sizeof(EdgeListerRecord) == kEdgeRecordBytes);

struct EdgeListResult {
	std::vector<EdgeListerRecord> records;
	std::vector<uint32_t> group_counts;
};

// SOURCE: notes R19-MT-edgedec D2 and checker: the lister walks groups in RigidMeshes order and emits only active
// ids of each cumulative range, raw LightMapUvs indexed by instance id.
EdgeListResult edge_list_active(const EdgeModelTable &p_table, std::span<const core::res::Vec4> p_light_map_uvs,
		std::span<const EdgeActiveRange> p_ranges);

using EdgeSlot = std::array<uint16_t, 16>;
static_assert(sizeof(EdgeSlot) == kEdgeSlotBytes);

// SOURCE: notes R19-MT-edgedec D3 and checker: slot columns (R00, R10, R20, tx), (R01, R11, R21, ty),
// (R02, R12, R22, tz) then UVs (u0, v0, u1, v1) as binary16; a null light map leaves the four UV halfs zero.
EdgeSlot edge_pack_slot(const EdgeListerRecord &p_record, const core::res::EnlightenMeshInstance *p_light_map);

// SOURCE: notes R19-MT-edgedec D5 and checker: StaticModelEnable, EdgeModelsEnable, the view-mask intersection
// with non-state-1 job views, distance <= EdgeModelViewDistance and a non-null render set gate the edge build.
struct EdgeVisibility {
	bool static_model_enable = false;
	bool edge_models_enable = false;
	uint32_t building_view_mask = 0;
	uint32_t job_views = 0;
	float camera_distance = 0.0f;
	float view_distance = kEdgeModelViewDistanceDefault;
	bool render_set = false;
};

bool edge_building_draws(const EdgeVisibility &p_visibility);

// SOURCE: notes R19-MT-edgedec D5 and checker: the shared per-view accumulator rejects the whole building when
// accumulator + count exceeds EdgeModelMaxVisibleInstanceCount and keeps the accumulator unchanged.
struct EdgeSlotBudget {
	uint32_t used = 0;
	uint32_t limit = kEdgeModelMaxVisibleInstanceCountDefault;
};

bool edge_slot_budget_commit(EdgeSlotBudget &r_budget, uint32_t p_count);

}
