#pragma once

#include "bf3/core/result.h"
#include "bf3/sim/sim_types.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

namespace bf3::sim {

struct LadderParams {
	bool present = false;
	float accept_angle_degrees = 0;
	float accept_pitch_degrees = 0;
	float lateral_input_scale = 0;
	float down_angle_degrees = 0;
	float attraction_velocity = 0;
	float push_away_velocity = 0;
	float climb_height_offset = 0;
	float off_vertical_distance = 0;
	float off_vertical_time = 0;
	float off_horizontal_distance = 0;
	float off_horizontal_time = 0;
};
static_assert(std::is_trivially_copyable_v<LadderParams>);

struct LadderVolume {
	Vec3 origin{};
	Vec3 right{ 1.0f, 0.0f, 0.0f };
	Vec3 up{ 0.0f, 1.0f, 0.0f };
	Vec3 out{ 0.0f, 0.0f, 1.0f };
	Vec3 min{};
	Vec3 max{};
};

LadderVolume ladder_volume(const core::Transform &p_frame, const Vec3 &p_local_min, const Vec3 &p_local_max);

class LadderSet {
public:
	static core::Result<std::shared_ptr<const LadderSet>> build(std::span<const LadderVolume> p_volumes);

	std::span<const LadderVolume> volumes() const { return volumes_; }
	uint64_t digest() const { return digest_; }

private:
	std::vector<LadderVolume> volumes_;
	uint64_t digest_ = 0;
};

namespace ladder_rules {
// SOURCE: notes R16-SM-ladder A2 (in front of the face: local z above 0.5 x PhysicalRadius).
inline constexpr float kFrontRadiusShare = 0.5f;
// SOURCE: notes R16-SM-ladder A2 (near the top: the contact less than 1.25 m below the top of the shape).
inline constexpr float kNearTop = 1.25f;
// SOURCE: notes R16-SM-ladder C (the top snap 0.5 m below the shape's y extent).
inline constexpr float kTopSnapDrop = 0.5f;
// SOURCE: notes R16-SM-ladder D8 (the top mount ends at 1.05 x ClimbOffVerticalDistance with the came-from-top flag).
inline constexpr float kTopMountEnd = 1.05f;
// SOURCE: notes R16-SM-ladder B (an air grab needs v_hat . D below 0.5; a grab from water adds 10 m/s up).
inline constexpr float kAirGrabCos = 0.5f;
inline constexpr float kWaterGrabLift = 10.0f;
}

struct LadderContact {
	size_t index = 0;
	Vec3 contact{};
};

std::optional<LadderContact> ladder_overlap(
		const LadderSet &p_set, const Vec3 &p_feet, float p_radius, float p_reach, float p_height);

struct LadderProbe {
	bool at = false;
	bool snap = false;
	bool from_top = false;
	size_t index = 0;
};

struct LadderProbeInput {
	Vec3 feet{};
	float radius = 0;
	float phantom = 0;
	float height = 0;
	Vec3 facing{ 0.0f, 0.0f, 1.0f };
	float pitch = 0;
	float forward = 0;
	bool climbing = false;
};

LadderProbe probe_ladder(const LadderSet &p_set, const LadderParams &p_params, const LadderProbeInput &p_in);

Vec3 ladder_snap_feet(const LadderVolume &p_volume, const Vec3 &p_feet, float p_radius, float p_keep, bool p_from_top);

float ladder_top(const LadderVolume &p_volume);

}
