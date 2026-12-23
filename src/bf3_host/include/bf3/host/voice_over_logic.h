#pragma once

#include "bf3/core/audio/vo_logic.h"
#include "bf3/core/math.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace bf3::host {

inline constexpr int32_t kVoEventTrigger = static_cast<int32_t>(0x9B59CEBDu);
inline constexpr int32_t kVoEventBuffer = static_cast<int32_t>(0xA02584C5u);
inline constexpr int32_t kVoEventCancel = static_cast<int32_t>(0xA1E48BE3u);
inline constexpr int32_t kVoEventFinished = static_cast<int32_t>(0x48F12F37u);
inline constexpr int32_t kVoEventCancelled = static_cast<int32_t>(0x5418DBCEu);

struct VoValue {
	core::audio::VoValueType type = core::audio::VoValueType::None;
	bool b = false;
	int64_t i = 0;
	double f = 0.0;
	std::array<float, 4> v{ 1.0f, 1.0f, 1.0f, 1.0f };
	int object = -1;
};

struct VoObject {
	std::string kind;
	std::vector<std::string> labels;
	std::map<std::string, VoValue, std::less<>> fields;
	int source = -1;
	int weapon_object = -1;
	int vehicle_object = -1;
};

struct VoEventParams {
	std::map<std::string, VoValue, std::less<>> values;
};

// SOURCE: notes R3-D7 Rule B and the R22-SS-vo Q1 vo_system fields (Person.Position, TeamId, Vehicle,
// CurrentWeapon, Weapon.Ammo, Squad, SquadLeader, Health, plus the EBX label lists).
struct VoActor {
	int32_t slot = -1;
	int32_t team = 0;
	int32_t faction = 0;
	std::string soldier_asset = "characters/soldiers/mpsoldier";
	std::string spawn_template_asset;
	std::string kit_asset;
	std::string vehicle_asset;
	std::string weapon_asset;
	bool has_position = false;
	std::array<float, 3> position{};
	bool has_ammo = false;
	int32_t ammo = 0;
	bool has_squad = false;
	int32_t squad = 0;
	bool squad_leader = false;
	bool has_health = false;
	float health = 0.0f;
};

struct VoActorState {
	int32_t team = 0;
	int32_t faction = 0;
	std::vector<std::string> labels;
	std::vector<std::string> weapon_labels;
	std::vector<std::string> vehicle_labels;
	bool has_position = false;
	std::array<float, 3> position{};
	bool has_weapon = false;
	bool has_ammo = false;
	int32_t ammo = 0;
	bool has_vehicle = false;
	bool has_squad = false;
	int32_t squad = 0;
	bool squad_leader = false;
	bool has_health = false;
	float health = 0.0f;
};

struct VoiceOverContext {
	double now = 0.0;
	int team_id = 0;
	int faction_id = 0;
	int local_player_object = -1;
	std::map<std::string, VoValue, std::less<>> named_values;
	std::vector<VoObject> objects;

	int add_object(VoObject p_object);
	int set_actor(int p_object, const VoActorState &p_actor);
	void reset_objects();
};

struct VoPlaybackRequest {
	std::string patch;
	uint32_t wave_param_hash = 0;
	core::Guid wave_partition;
	std::string wave;
	float offset = 0.0f;
	std::string queue_group;
	int32_t queue_priority = 0;
	int32_t track_index = 0;
	int32_t sequence_index = 0;
	int32_t take_index = 0;
	int32_t take_count = 0;
	int32_t source_object = -1;
	bool has_source = false;
};

struct VoPlaybackState {
	bool present = false;
	int state = 0;
	uint32_t value_hash = 0;
};

class VoiceOverPlayback {
public:
	virtual ~VoiceOverPlayback() = default;
	virtual uint64_t start(const VoPlaybackRequest &p_request) = 0;
	virtual VoPlaybackState poll(uint64_t p_handle) = 0;
	virtual void release(uint64_t p_handle) = 0;
};

struct VoPoll {
	bool present = false;
	int state = 0;
	uint32_t value = 0;
};

inline constexpr int kVoRecordPending = 1;
inline constexpr int kVoRecordDone = 2;
inline constexpr int kVoRecordPlaying = 3;
inline constexpr int kVoRecordMissing = 4;

struct VoiceOverManagerStats {
	size_t assets = 0;
	size_t events_indexed = 0;
	size_t listeners = 0;
	uint64_t events_fired = 0;
	uint64_t items_queued = 0;
	uint64_t items_started = 0;
	uint64_t items_finished = 0;
	uint64_t items_dropped = 0;
	uint64_t items_interrupted = 0;
	uint64_t lines_started = 0;
	uint64_t handles_created = 0;
};

class VoiceOverManager {
public:
	void init(core::audio::VoSystem p_system, std::vector<core::audio::VoAsset> p_assets, VoiceOverPlayback *p_playback);
	void update(double p_dt);

	const core::audio::VoEventDef *find_event(uint32_t p_event_hash) const;
	uint64_t submit_event(uint32_t p_event_hash, const VoEventParams &p_params, bool p_buffered);
	void mark_go(uint64_t p_handle);
	void cancel_handle(uint64_t p_handle);
	void release_handle(uint64_t p_handle);
	VoPoll poll_handle(uint64_t p_handle);

	VoiceOverContext &context() { return context_; }
	const VoiceOverContext &context() const { return context_; }
	double now() const { return context_.now; }
	const VoiceOverManagerStats &stats() const { return stats_; }
	const std::vector<VoPlaybackRequest> &started_requests() const { return started_requests_; }
	const std::vector<core::audio::VoAsset> &assets() const { return assets_; }
	const core::audio::VoSystem &system() const { return system_; }
	size_t pending_count() const;
	size_t playing_count() const;
	size_t item_count() const { return items_.size(); }
	size_t record_count() const { return records_.size(); }
	bool interval_stamped(const std::string &p_name) const;
	double interval_time(const std::string &p_name) const;

private:
	struct Listener {
		int32_t asset = -1;
		int32_t flow = -1;
		int32_t node = -1;
	};
	struct Item {
		int32_t asset = -1;
		int32_t node = -1;
		int32_t flow = -1;
		int32_t priority = 0;
		double relevancy = 0.0;
		double queued_at = 0.0;
		core::audio::VoInterruptMode interrupt = core::audio::VoInterruptMode::Disallow;
		core::audio::VoQueueMode queue_mode = core::audio::VoQueueMode::Always;
		int state = 0;
		uint64_t record = 0;
		uint64_t sequence = 0;
		uint64_t playback = 0;
		VoPlaybackRequest request;
		VoEventParams params;
		int source = -1;
		int dialog = -1;
		std::string queue_group;
		int track_count = 1;
		int last_sequence_index = 0;
		int current_step = 0;
		bool started = false;
		struct Line {
			int track = 0;
			int clip = 0;
			int sequence = 0;
			uint64_t playback = 0;
			bool started = false;
			bool finished = false;
			VoPlaybackRequest request;
		};
		std::vector<Line> lines;
	};
	// INFERRED: poll states are pending/held 1, playing 3, done 2 and missing 4; the entity releases done, clears
	// missing, waits on pending/playing. Settle: engine VO record states (notes R22-SS-vo Rule 1.2 b).
	struct Record {
		bool active = true;
		bool held = false;
		bool cancelled = false;
		int state = kVoRecordPending;
		uint32_t value = 0;
	};
	struct PendingTrigger {
		int32_t asset = -1;
		int32_t node = -1;
		int32_t flow = -1;
		double due = 0.0;
		VoEventParams params;
		uint64_t record = 0;
	};

	uint64_t next_item_sequence() { return ++item_sequence_; }
	uint64_t next_record_id();
	void fire_hash(uint32_t p_hash, const VoEventParams &p_params, uint64_t p_record, int p_depth);
	void fire_trigger(int32_t p_asset, int32_t p_flow, int32_t p_node, const VoEventParams &p_params, uint64_t p_record, int p_depth);
	void visit(int32_t p_asset, int32_t p_flow, int32_t p_node, const VoEventParams &p_params, uint64_t p_record, int p_depth);
	void visit_rels(int32_t p_asset, int32_t p_flow, const std::vector<int32_t> &p_rels, core::audio::VoFlowMode p_mode,
			const VoEventParams &p_params, uint64_t p_record, int p_depth);
	bool eval_conn(int32_t p_asset, const core::audio::VoValueConn &p_conn, const VoEventParams &p_params, VoValue &r_out, int p_depth);
	bool eval_condition_list(int32_t p_asset, const core::audio::VoNode &p_node, const std::vector<core::audio::VoValueConn> &p_conns,
			const VoEventParams &p_params, int p_depth);
	bool cond(int32_t p_asset, const core::audio::VoNode &p_node, const VoEventParams &p_params, int p_depth);
	double roll_100();
	int draw_index(int p_count);
	void stamp_interval(const std::string &p_name);
	void process_queue();
	void start_item(std::size_t p_index);
	void start_step(Item &r_item);
	bool step_done(const Item &p_item, int p_step) const;
	void advance_item(Item &r_item);
	void release_item_lines(Item &r_item);
	void finish_item(Item &r_item, bool p_interrupted);
	void drop_item(Item &r_item, bool p_expired);
	void interrupt_item(std::size_t p_index);
	bool held_record(uint64_t p_record) const;
	void prune_items();
	void update_records();
	const core::audio::VoQueueGroup *queue_group_of(const std::string &p_name) const;
	std::string default_group_for(const std::string &p_patch) const;

	core::audio::VoSystem system_;
	std::vector<core::audio::VoAsset> assets_;
	VoiceOverPlayback *playback_ = nullptr;
	VoiceOverContext context_;
	std::unordered_map<uint32_t, std::vector<Listener>> listeners_;
	std::unordered_map<uint32_t, std::pair<int32_t, int32_t>> event_first_;
	std::vector<Item> items_;
	std::vector<PendingTrigger> triggers_;
	std::unordered_map<std::string, double> intervals_;
	std::unordered_map<uint64_t, Record> records_;
	std::unordered_map<uint64_t, VoPlaybackRequest> record_requests_;
	std::vector<VoPlaybackRequest> started_requests_;
	uint64_t next_record_ = 0;
	uint64_t item_sequence_ = 0;
	uint64_t current_record_ = 0;
	uint64_t generator_state_ = 1973272912ull;
	VoiceOverManagerStats stats_;
};

struct VoiceOverEntityEntry {
	uint32_t node = 0;
	uint32_t event_hash = 0;
	std::string event_player_param;
	std::string extra_event_player_param;
	float trigger_delay = 0.0f;
	float finished_delay = 0.0f;
	bool run_once = false;
};

struct VoiceOverEntityStats {
	uint32_t entities = 0;
	uint64_t triggers = 0;
	uint64_t buffered_events = 0;
	uint64_t cancels = 0;
	uint64_t fired = 0;
	uint64_t finished = 0;
	uint64_t cancelled = 0;
	uint64_t value_events = 0;
};

class VoiceOverEventRuntime {
public:
	void init(std::vector<VoiceOverEntityEntry> p_entries, VoiceOverManager *p_manager);
	void event(uint32_t p_node, uint32_t p_event_hash, const VoEventParams *p_objects = nullptr);
	void tick(float p_dt);
	void reset();

	std::function<void(uint32_t p_node, int32_t p_port)> raise;
	std::function<VoValue(const std::string &p_name, core::audio::VoValueType p_type)> scope_value;

	const VoiceOverEntityStats &stats() const { return stats_; }
	bool active(uint32_t p_node) const;
	uint32_t state_bits(uint32_t p_node) const;
	uint64_t playback_handle(uint32_t p_node) const;
	float trigger_delay_left(uint32_t p_node) const;
	float finished_delay_left(uint32_t p_node) const;
	bool bound_event_player(uint32_t p_node) const;

private:
	enum : uint32_t { kRunOnceConsumed = 2, kBufferedBit = 4, kCancelledBit = 8 };
	struct Entity {
		VoiceOverEntityEntry entry;
		uint64_t handle = 0;
		uint32_t bits = 0;
		float trigger_delay_left = 0.0f;
		float finished_delay_left = 0.0f;
		std::optional<VoValue> event_player;
		std::optional<VoValue> extra_event_player;
		VoEventParams bound;
		bool active = false;
		bool remove_queued = false;
	};
	Entity *find(uint32_t p_node);
	const Entity *find(uint32_t p_node) const;
	void start_path(Entity &r_entity, const VoEventParams *p_objects);
	void fire_now(Entity &r_entity);
	void queue_active(Entity &r_entity);
	void emit(uint32_t p_node, int32_t p_port);

	VoiceOverManager *manager_ = nullptr;
	std::vector<Entity> entities_;
	std::vector<uint32_t> active_nodes_;
	VoiceOverEntityStats stats_;
};

}
