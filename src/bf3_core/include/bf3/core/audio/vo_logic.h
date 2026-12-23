#pragma once

#include "bf3/core/audio/sound_entity.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/ids.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::audio {

enum class VoValueType : uint8_t { None, Bool, Int, Float, Vector, Object };
enum class VoCompareOp : uint8_t { Equals, Differs, Greater, Less, GreaterOrEquals, LessOrEquals };
enum class VoConditionMode : uint8_t { All, Any };
enum class VoFlowMode : uint8_t { All, One };
enum class VoInterruptMode : uint8_t { Disallow, Allow, AllowSame };
enum class VoQueueMode : uint8_t { Always, Never, SamePriority };
enum class VoLabelCompareMode : uint8_t { Any, All, One };
enum class VoLabelSourceMode : uint8_t { Combined, Shared };
enum class VoQueuePolyphonyMode : uint8_t { Sources, Conversations };
enum class VoArithmeticOp : uint8_t { Add, Subtract, Multiply, Divide, Difference };
enum class VoOutputRole : uint8_t { Primary, True, False, Distance, Time };
enum class VoNodeKind : uint8_t {
	Event,
	Trigger,
	Container,
	Conversation,
	Probability,
	Interval,
	Compare,
	Distance,
	Label,
	Constant,
	Variable,
	Global,
	Info,
	Arithmetic,
};

struct VoNamedValue {
	std::string name;
	VoValueType type = VoValueType::None;
};

struct VoEventDef {
	std::string name;
	uint32_t name_hash = 0;
	std::vector<VoNamedValue> parameters;
};

struct VoQueueGroup {
	std::string name;
	int32_t polyphony = 0;
	VoQueuePolyphonyMode mode = VoQueuePolyphonyMode::Conversations;
};

struct VoDialogTake {
	std::string wave;
	Guid wave_partition;
};

struct VoDialogClip {
	float offset = 0.0f;
	int32_t sequence_index = 0;
	std::vector<VoDialogTake> takes;
};

struct VoValueConn {
	int32_t node = -1;
	VoOutputRole role = VoOutputRole::Primary;
};

struct VoDialogTrack {
	bool has_queue_group = false;
	std::string queue_group;
	std::vector<VoDialogClip> clips;
	bool has_source = false;
	VoValueConn source;
	bool has_take_control = false;
	std::string take_control;
	std::vector<int32_t> take_index_mapping;
	std::string take_switching;
	bool take_switching_on_resume = false;
	int32_t parent_track_index = 0;
	bool has_sampler_node = false;
	bool has_output = false;
};

struct VoDialogGroup {
	std::string patch;
	SoundPatchInfo patch_info;
	std::vector<VoDialogTrack> tracks;
};

struct VoValueRedirect {
	std::string source;
	std::string target;
};

struct VoNode {
	VoNodeKind kind = VoNodeKind::Constant;
	VoFlowMode flow_mode = VoFlowMode::All;
	std::vector<VoValueConn> conditions;
	VoConditionMode condition_mode = VoConditionMode::All;
	double probability = 100.0;
	std::string interval;
	std::vector<int32_t> rel_true;
	std::vector<int32_t> rel_false;
	std::vector<VoValueRedirect> redirects;
	std::vector<int32_t> groups;
	int32_t priority = 0;
	double relevancy = 0.0;
	VoInterruptMode interrupt_mode = VoInterruptMode::Disallow;
	VoQueueMode queue_mode = VoQueueMode::Always;
	int32_t track_count = 1;
	int32_t last_sequence_index = 0;
	std::vector<int32_t> finished_rel;
	std::vector<int32_t> blocked_rel;
	int32_t event = -1;
	double delay = 0.0;
	std::vector<VoValueConn> trigger_params;
	VoCompareOp op = VoCompareOp::Equals;
	VoValueConn a;
	VoValueConn b;
	VoValueConn threshold;
	VoValueType value_type = VoValueType::None;
	bool bool_value = false;
	int64_t int_value = 0;
	double float_value = 0.0;
	float vector_value[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	std::string field;
	std::string object_name;
	std::vector<std::string> wanted_labels;
	std::vector<std::string> unwanted_labels;
	VoLabelCompareMode wanted_mode = VoLabelCompareMode::Any;
	VoLabelCompareMode unwanted_mode = VoLabelCompareMode::Any;
	VoLabelSourceMode source_mode = VoLabelSourceMode::Combined;
	std::vector<VoValueConn> sources;
	VoArithmeticOp arithmetic = VoArithmeticOp::Add;
};

struct VoAsset {
	struct Flow {
		std::string name;
		int32_t group = -1;
		std::string group_name;
		int32_t group_priority = 0;
		std::vector<int32_t> roots;
	};
	std::string name;
	std::vector<VoEventDef> events;
	std::vector<VoDialogGroup> dialogs;
	std::vector<VoNode> nodes;
	std::vector<Flow> flows;
	std::vector<std::string> groups;
};

struct VoSystem {
	std::vector<VoQueueGroup> queue_groups;
	std::string default_positioned;
	std::string default_unpositioned;
	std::vector<std::string> labels;
	std::vector<std::string> intervals;
};

// SOURCE: notes R22-SS-vo Q1 Rule 1.1/1.5 and the checker-corrected dialog patch and track data.
Result<VoSystem> read_vo_system(const EbxResolver &p_db);
Result<VoAsset> read_vo_logic_asset(const EbxResolver &p_db, std::string_view p_partition_name);
// SOURCE: notes R3-D7 Rule B and R22-SS-vo Q1 (EntityVoiceOverInfo.Labels on entity data, VoiceOverLabels lists).
// INFERRED: the linked spawn-template and kit lists are identified by their unique field layout. Settle: a naming note.
std::vector<std::string> read_voice_over_labels(const EbxResolver &p_db, const EbxInstance &p_owner);
std::vector<std::string> read_partition_voice_over_labels(const EbxResolver &p_db, std::string_view p_partition_name);
std::vector<std::string> read_soldier_voice_over_labels(const EbxResolver &p_db, std::string_view p_soldier_partition,
		std::string_view p_spawn_template_partition, std::string_view p_kit_partition);

}
