#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/res/res_types.h"
#include "bf3/core/result.h"
#include "bf3/render/edge_light_map.h"
#include "bf3/render/material_lookup.h"

#include <string>
#include <vector>

namespace bf3::core {
class LevelMount;
}

namespace bf3::render {

// SOURCE: notes R21-MT-edgedraw Data fields and packfile layout, with checker corrections 1-3: instance count is
// rawTransforms.size (under 1024), selector byte 1, view distance 50 m and slot limit 2048.
inline constexpr uint32_t kEdgeModelSelector = 1;
inline constexpr bool kEdgeModelStaticEnableDefault = true;
inline constexpr bool kEdgeModelEnableDefault = true;
inline constexpr bool kEdgeModelUseMainLodDefault = false;
inline constexpr bool kEdgeModelCastShadowsDefault = false;
inline constexpr float kEdgeModelLodScaleDefault = 1.0f;

struct EdgeDecorationSource {
	uint32_t prefix = 0;
	uint32_t data_start = 0;
	uint32_t object = 0;
	uint32_t raw_transforms = 0;
	uint32_t index_buffer = 0;
	uint32_t graphics_ranges = 0;
	uint32_t virtual_fixups = 0;
};

// SOURCE: notes R21-MT-edgedraw packfile layout and checker corrections 1-3: copy 1 (rules 0x01000104) holds
// GlobalDecorationData via the virtual fixups; arrays follow at aligned offsets and malformed data is an error.
core::Result<EdgeModelTable> parse_edge_decoration(
		core::res::Bytes p_payload, EdgeDecorationSource *r_source = nullptr);

struct EdgeRigidMesh {
	std::string asset;
	std::string partition;
	core::Guid partition_guid;
	std::vector<MaterialSlot> materials;
};

struct EdgeBuildingAsset {
	std::string building;
	std::string resource;
	uint32_t max_instance_count = 0;
	EdgeModelTable table;
	std::vector<core::res::Vec4> light_map_uvs;
	std::vector<EdgeRigidMesh> rigid_meshes;
};

// SOURCE: notes R19 D1/D2 and R21 Data fields: Mesh names the building, LightMapUvs one Vec4 per slot,
// RigidMeshes the mesh group order, MaxInstanceCount equals the table count and PhysicsData names the resource.
core::Result<EdgeBuildingAsset> read_edge_building_asset(
		const core::EbxResolver &p_db, const core::LevelMount &p_mount, const core::EbxInstance &p_entity);

// SOURCE: notes R19-MT-edgedec D5 and R21-MT-edgedraw Q4: selector 1 draws on pass ids 0, 3 and 4, and pass 3 only
// when GameRenderSettings.EdgeModelCastShadowsEnable is on (default off).
bool edge_pass_draws(uint8_t p_pass, bool p_cast_shadows);

}
