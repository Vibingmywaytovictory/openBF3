#include "bf3/host/logic_effect_feed.h"

#include "bf3/core/gameplay/logic_types.h"

#include <algorithm>

namespace bf3::host {

namespace gp = core::gameplay;

namespace {

constexpr int32_t kStart = gp::logic_port_id("Start");
constexpr int32_t kStop = gp::logic_port_id("Stop");

}

LogicEffectFeed LogicEffectFeed::bind(const gp::LogicGraph &p_graph) {
	constexpr gp::LogicTypeId kEffects[] = { gp::LogicTypeId::Effect };
	return bind(p_graph, kEffects, kStart, kStop);
}

LogicEffectFeed LogicEffectFeed::bind(const gp::LogicGraph &p_graph, std::span<const gp::LogicTypeId> p_types,
		int32_t p_on_port, int32_t p_off_port) {
	LogicEffectFeed out;
	out.on_port_ = p_on_port;
	out.off_port_ = p_off_port;
	for (const gp::LogicTypeId type : p_types) {
		const std::span<const uint32_t> nodes = p_graph.nodes_of_type(type);
		out.nodes_.insert(out.nodes_.end(), nodes.begin(), nodes.end());
	}
	std::sort(out.nodes_.begin(), out.nodes_.end());
	out.stats_.effect_nodes = out.nodes_.size();
	return out;
}

std::vector<std::pair<uint32_t, int32_t>> LogicEffectFeed::watch_ports() const {
	std::vector<std::pair<uint32_t, int32_t>> out;
	out.reserve(nodes_.size() * 2);
	for (const uint32_t n : nodes_) {
		out.emplace_back(n, on_port_);
		out.emplace_back(n, off_port_);
	}
	return out;
}

bool LogicEffectFeed::event(uint32_t p_node, int32_t p_port, sim::Tick p_tick) {
	if ((p_port != on_port_ && p_port != off_port_) || !std::binary_search(nodes_.begin(), nodes_.end(), p_node)) {
		return false;
	}
	if (events_.size() >= kLogicEffectFeedCapacity) {
		const size_t drop = kLogicEffectFeedCapacity / 2;
		events_.erase(events_.begin(), events_.begin() + ptrdiff_t(drop));
		first_ += drop;
		stats_.trimmed += drop;
	}
	events_.push_back(LogicEffectEvent{ p_node, p_port == on_port_, p_tick });
	++(p_port == on_port_ ? stats_.starts : stats_.stops);
	return true;
}

void LogicEffectFeed::reset() {
	first_ += events_.size();
	events_.clear();
	++generation_;
}

std::span<const LogicEffectEvent> LogicEffectFeed::since(uint64_t p_cursor) const {
	const uint64_t from = std::max(p_cursor, first_);
	if (from >= end()) {
		return {};
	}
	return std::span<const LogicEffectEvent>(events_).subspan(size_t(from - first_));
}

}
