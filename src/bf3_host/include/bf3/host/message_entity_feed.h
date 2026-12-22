#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/logic_graph.h"
#include "bf3/core/ui/hud_messages.h"
#include "bf3/sim/logic/logic_runtime.h"
#include "bf3/sim/sim_types.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bf3::host {

// SOURCE: notes R22-SS-vo Q3 fields (UIMessageEntityType enumerators; the numeric order is not read).
enum class UiMessageEntityType : uint8_t { Message = 0, Subtitle, OutOfBounds, LogLines, Tooltip, FailState, Unknown };

// SOURCE: notes R22-SS-vo Rule 3.1 and constants (output event 0xD2D7DE07, input port SendMessage 0x3DD44592).
inline constexpr int32_t kMessageEntitySendPort = 0x3DD44592;
inline constexpr int32_t kMessageEntityExpiredPort = static_cast<int32_t>(0xD2D7DE07u);
// STAND-IN: a bound on message rows kept between two HUD reads. Settle: MessageEntityFeedStats.trimmed staying 0
// over a full round.
inline constexpr size_t kMessageEntityShownCapacity = 256;

struct MessageEntityDef {
	uint32_t node = 0;
	std::string message_sid;
	std::vector<std::string> additional_messages;
	UiMessageEntityType type = UiMessageEntityType::Unknown;
	std::string type_name;
	float display_time = 0.0f;
	std::string entry_input_action;
	bool enabled = true;
};

struct MessageEntityRecord {
	uint32_t node = 0;
	uint32_t entity = 0;
	std::string sid;
	core::ui::HudMessageSource source = core::ui::HudMessageSource::None;
	float display_s = 0.0f;
	float remaining_s = 0.0f;
	sim::Tick shown_tick = 0;
	uint64_t serial = 0;
};

struct MessageEntityStats {
	size_t nodes = 0;
	size_t enabled_nodes = 0;
	size_t sends = 0;
	size_t shown = 0;
	size_t expired = 0;
	size_t ignored_disabled = 0;
	size_t unknown_types = 0;
	size_t trimmed = 0;
	size_t raise_failures = 0;
};

// INFERRED: each UIMessageEntityType maps to the UIMessageCompData source of the same name (Message to Game),
// the MESSAGE to Game pairing by name only. Settle: a note on how the HUD message sink picks its queue.
core::ui::HudMessageSource message_entity_source(UiMessageEntityType p_type);
UiMessageEntityType message_entity_type_of(std::string_view p_enum_name);

class MessageEntityFeed {
public:
	static MessageEntityFeed bind(const core::EbxResolver &p_db, const core::gameplay::LogicGraph &p_graph);
	static MessageEntityFeed from_entities(std::vector<MessageEntityDef> p_entities);

	std::vector<std::pair<uint32_t, int32_t>> watch_ports() const;
	bool event(uint32_t p_node, int32_t p_port, sim::Tick p_tick);
	// SOURCE: notes R22-SS-vo Rule 3.1 (each tick remaining time -= dt; records at or below 0 raise 0xD2D7DE07).
	size_t step(float p_dt_s, sim::logic::LogicRuntime &r_runtime);
	void reset();

	const std::vector<MessageEntityDef> &entities() const { return entities_; }
	const MessageEntityDef *entity(uint32_t p_node) const;
	std::span<const MessageEntityRecord> active() const { return active_; }
	uint64_t end() const { return first_ + shown_.size(); }
	std::span<const MessageEntityRecord> since(uint64_t p_cursor) const;
	const MessageEntityStats &stats() const { return stats_; }

private:
	std::vector<MessageEntityDef> entities_;
	std::vector<MessageEntityRecord> active_;
	std::vector<MessageEntityRecord> shown_;
	uint64_t first_ = 0;
	uint64_t next_serial_ = 1;
	MessageEntityStats stats_;
};

}
