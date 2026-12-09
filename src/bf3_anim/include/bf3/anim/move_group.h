#pragma once

#include "bf3/anim/pose_math.h"
#include "bf3/core/ant/ant_library.h"
#include "bf3/core/ant/ant_package.h"
#include "bf3/core/ant/gd_archive.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/result.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::anim {

// INFERRED: an Ant tick is 1/60 s (FPS 30 and NumTicks = 2 x EndFrame, research/probes/ant-animation-probe.md 5),
// and move group velocities are metres per tick. Settle: a note on the Ant tick rate.
inline constexpr float kAntTicksPerSecond = 60.0f;
inline constexpr uint32_t kMaxAntRouteDepth = 8;
inline constexpr uint32_t kMaxMoveGroupDirections = 16;
inline constexpr uint32_t kMaxMoveGroupEntries = 8;
inline constexpr uint32_t kMaxMoveGroupClips = 32;
inline constexpr size_t kMaxMoveGroupTerms = 4;
inline constexpr float kMaxMoveGroupAngle = 25.2f;
// STAND-IN: a moving entry's speed is its clip's measured root speed times ItemSpeed, not the entry's X.
// Settle: a note on what the speed entries' X measures.
inline constexpr bool kMoveGroupVelocityFromRoot = true;

enum class AntWeaponType : uint8_t { Rifle = 0, Hand = 1, Bags = 2, LMG = 3, AT = 4, Pistol = 5, SniperRifle = 6, Shotgun = 7, Unarmed = 8 };

struct ChooserIndices {
	uint32_t weapon_type = uint32_t(AntWeaponType::Rifle);
	int64_t specific_weapon = -1;
};

struct AntBranchTag {
	std::string type;
	float time = 0.0f, length = 0.0f;
	bool branch_in = false;
};

struct AntEventTag {
	int32_t id = 0;
	float tick = 0.0f;
};

inline constexpr size_t kMaxAntEventTags = 32;

inline constexpr size_t kMaxAntFloatStateTags = 256;

inline constexpr size_t kMaxAntSplineSamples = 256;

struct AntFloatStateTag {
	std::string signal;
	float tick = 0.0f, ticks = 0.0f, value = 0.0f;
	std::vector<uint8_t> spline;

	float at(float p_tick) const;
};

struct AntClipRoute {
	uint32_t clip_controller = 0;
	std::string controller;
	const core::ant::AntPackage *controller_package = nullptr;
	uint32_t anim_index = 0;
	uint32_t num_ticks = 0;
	float fps = 30.0f, fps_scale = 0.5f;
	uint32_t delta_trajectory = 0;

	float start_in_tick = 0.0f, end_in_tick = 0.0f;
	float sequence_scale = 1.0f;
	bool sequence = false;
	bool looping = false;
	std::vector<std::string> path;
	std::vector<AntBranchTag> branches;
	float loop_end_tick = 0.0f;
	std::vector<AntEventTag> event_tags;
	std::vector<AntFloatStateTag> float_tags;
};

core::Result<core::ant::GdStruct> find_static(const core::ant::AntLibrary &p_library, std::string_view p_type,
		std::string_view p_name, core::gameplay::WorkBudget &r_budget);

core::Result<core::ant::GdStruct> find_ant_ref(const core::ant::AntLibrary &p_library, uint32_t p_ant_ref_asset_id);

core::Result<AntClipRoute> route_ant_controller(const core::ant::AntLibrary &p_library, const core::ant::AntPackage &p_from, const core::ant::GdGuid &p_controller,
		const ChooserIndices &p_indices);

core::Result<AntClipRoute> route_ant_controller(const core::ant::AntLibrary &p_library, std::string_view p_type, std::string_view p_name,
		const ChooserIndices &p_indices);

core::Result<uint32_t> weapon_type_index(const core::ant::AntLibrary &p_library, uint32_t p_ant_ref_asset_id);

inline constexpr std::string_view kVmWeaponHandlingWrapper = "1P_WeaponHandlingWrapper";
inline constexpr std::string_view kHoldAndReleaseSignal = "Game.Weapon.FireHoldAndRelease";

inline constexpr std::string_view kSkipUndeploySignal = "1P_SkipUndeploy";

struct AntBoolStateTag {
	bool found = false, value = false;
	float time = 0.0f, duration = 0.0f;
};

struct AntHoldReleaseFlow {
	std::string name;
	AntClipRoute idle, start, hold, release, deploy;
	float release_from_tick = 0.0f, release_until_tick = 0.0f, release_in_tick = 0.0f;
	float hold_from_tick = 0.0f;
	float release_end_tick = 0.0f;
	float deploy_end_tick = 0.0f;
	AntBoolStateTag skip_undeploy;
};

core::Result<AntHoldReleaseFlow> read_hold_release_flow(
		const core::ant::AntLibrary &p_library, std::string_view p_wrapper, const ChooserIndices &p_indices);

inline constexpr std::string_view k3pWeaponHandlingFlow = "3P_Master_WepHandlingStateFlow";

struct AntThrowFlow3p {
	std::string in_node, release_node;
	AntClipRoute in, release;
	float in_end_tick = 0.0f, release_length_tick = 0.0f;
	std::string leave_type, leave_node;
	float release_end_tick = 0.0f, release_end_window_ticks = 0.0f;
};

inline constexpr std::string_view kDeathProneNode = "General_ProneDeathNode";
inline constexpr std::string_view kDeathCrouchNode = "General_CrouchDeathNode";
inline constexpr std::string_view kDeathFlowEntry = "DeathNode";
inline constexpr size_t kMaxDeathNodes = 8;

struct AntDeathNode {
	std::string name;
	std::vector<std::string> requires_true;
	std::vector<std::string> requires_false;
	std::string subject;
	float blend_in_ticks = 0.0f;
};

struct AntLinearPick {
	float threshold = 0.0f;
	uint32_t source = 0;
	AntClipRoute route;
};

inline constexpr std::string_view kDeathStandNode = "General_StandDeathNode";
inline constexpr std::string_view kDeathExplosionNode = "General_ExplosionDeathNode";
inline constexpr size_t kMaxContextFields = 16;

enum class AntContextFieldType : uint8_t { Bool = 0, Bitmap = 2, Range = 3 };

struct AntContextField {
	std::string name;
	std::string signal;
	AntContextFieldType type = AntContextFieldType::Bool;
	float min = 0.0f, max = 0.0f;
	float fallback = 0.0f;
};

struct AntContextCell {
	int64_t value = 0;
	float low = 0.0f, high = 0.0f;
};

struct AntLinearChoice {
	std::string name;
	std::string signal;
	std::vector<AntLinearPick> picks;
};

struct AntContextRow {
	std::vector<AntContextCell> cells;
	AntLinearChoice choice;
};

struct AntSignalValue {
	std::string_view signal;
	float value = 0.0f;
};

struct AntContextTable {
	std::string name;
	std::vector<AntContextField> fields;
	std::vector<AntContextRow> rows;

	float value_of(const AntContextField &p_field, std::span<const AntSignalValue> p_values) const;
	bool matches(size_t p_row, std::span<const AntSignalValue> p_values) const;
	size_t pick(std::span<const AntSignalValue> p_values) const;
};

struct AntDeathFlow {
	std::vector<AntDeathNode> nodes;
	AntClipRoute prone;
	std::string crouch_signal;
	std::vector<AntLinearPick> crouch;
	AntContextTable stand;
	AntContextTable explosion;
};

core::Result<AntDeathFlow> read_death_flow(const core::ant::AntLibrary &p_library, const ChooserIndices &p_indices);

// SOURCE: notes R16-AN-eval E6 and its checker: the policy's best distance starts at 1e35.
inline constexpr float kLinearSignalNoDistance = 1e35f;

size_t linear_signal_entry(size_t p_count, float p_signal, const std::function<float(size_t)> &p_threshold);

const AntLinearPick *linear_pick(std::span<const AntLinearPick> p_picks, float p_signal);

core::Result<AntThrowFlow3p> read_throw_flow_3p(
		const core::ant::AntLibrary &p_library, std::string_view p_flow, const ChooserIndices &p_indices);

struct MoveGroupEntry {
	float velocity = 0.0f;
	float item_speed = 1.0f;
	float start_phase = 0.0f;
	float achieved_angle = 0.0f;
	uint32_t clip = 0;
};
struct MoveGroupDirection {
	float x = 0.0f;
	std::vector<MoveGroupEntry> entries;
};
struct MoveGroupDef {
	std::string name;
	std::vector<MoveGroupDirection> directions;
	float x_min = 0.0f, x_max = 0.0f;
	std::vector<AntClipRoute> clips;
	float one_to_one_speed = 0.0f, min_speed = 0.0f, master_length = 100.0f, direction_tolerance = 0.0f;
};

core::Result<MoveGroupDef> read_move_group(const core::ant::AntLibrary &p_library, std::string_view p_name, const ChooserIndices &p_indices);

struct MoveGroupClipTiming {
	float seconds = 0.0f;
	float root_velocity = 0.0f;
};
struct MoveGroupOptions {
	bool velocity_from_root = kMoveGroupVelocityFromRoot;
};
struct MoveGroupTerm {
	uint32_t clip = 0;
	float weight = 0.0f;
	float rate = 1.0f;
	float start_phase = 0.0f;
};
struct MoveGroupWeights {
	std::array<MoveGroupTerm, kMaxMoveGroupTerms> terms{};
	uint32_t count = 0;
	uint32_t moving = 0;
	float cycles_per_second = 0.0f;
	float x = 0.0f;
	float velocity = 0.0f;
	bool below_min_speed = false;
};

MoveGroupWeights move_group_weights(const MoveGroupDef &p_def, std::span<const MoveGroupClipTiming> p_timing, float p_x, float p_speed,
		const MoveGroupOptions &p_options = {});

float move_group_x(const Vec3 &p_local, float p_x_sign);

}
