#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/logic_graph.h"
#include "bf3/sim/sim_types.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::host {

// STAND-IN: a bound on the Enter/Exit events kept between two audio reads. Settle: SoundStateFeedStats.trimmed
// staying 0 over a full round with deaths and menus.
inline constexpr size_t kSoundStateFeedCapacity = 1024;

struct SoundStateEvent {
	uint32_t node = 0;
	bool enter = false;
	sim::Tick tick = 0;
};

struct SoundStateFeedStats {
	size_t state_nodes = 0;
	size_t unnamed_nodes = 0;
	uint64_t enters = 0;
	uint64_t exits = 0;
	uint64_t trimmed = 0;
};

class SoundStateFeed {
public:
	static SoundStateFeed bind(const core::EbxResolver &p_db, const core::gameplay::LogicGraph &p_graph);

	std::vector<std::pair<uint32_t, int32_t>> watch_ports() const;
	bool event(uint32_t p_node, int32_t p_port, sim::Tick p_tick);
	void reset();

	std::string_view state_of(uint32_t p_node) const;
	uint64_t end() const { return first_ + events_.size(); }
	std::span<const SoundStateEvent> since(uint64_t p_cursor) const;
	const SoundStateFeedStats &stats() const { return stats_; }

private:
	std::vector<std::pair<uint32_t, std::string>> nodes_;
	std::vector<SoundStateEvent> events_;
	uint64_t first_ = 0;
	SoundStateFeedStats stats_;
};

}
