#include "bf3/host/sound_state_feed.h"

#include "bf3/core/gameplay/logic_types.h"
#include "bf3/host/logic_screen_effects.h"

#include <algorithm>

namespace bf3::host {

namespace gp = core::gameplay;

namespace {

// SOURCE: notes R12-VS-drops Rule 3b (a SoundStateEntity's events Enter and Exit enable and disable its state).
constexpr int32_t kEnter = gp::logic_port_id("Enter");
constexpr int32_t kExit = gp::logic_port_id("Exit");

}

SoundStateFeed SoundStateFeed::bind(const core::EbxResolver &p_db, const gp::LogicGraph &p_graph) {
	SoundStateFeed out;
	for (const uint32_t n : p_graph.nodes_of_type(gp::LogicTypeId::SoundState)) {
		std::string name;
		if (const std::optional<core::EbxInstance> inst = logic_node_instance(p_db, p_graph, n)) {
			if (const std::optional<core::EbxInstance> state = p_db.follow(inst->data(), "SoundState")) {
				const std::optional<core::EbxValue> v = state->get("Name");
				name = std::string(v ? v->as_str().value_or("") : std::string_view());
			}
		}
		out.stats_.unnamed_nodes += name.empty() ? 1 : 0;
		out.nodes_.emplace_back(n, std::move(name));
	}
	std::sort(out.nodes_.begin(), out.nodes_.end());
	out.stats_.state_nodes = out.nodes_.size();
	return out;
}

std::vector<std::pair<uint32_t, int32_t>> SoundStateFeed::watch_ports() const {
	std::vector<std::pair<uint32_t, int32_t>> out;
	out.reserve(nodes_.size() * 2);
	for (const auto &[n, name] : nodes_) {
		out.emplace_back(n, kEnter);
		out.emplace_back(n, kExit);
	}
	return out;
}

std::string_view SoundStateFeed::state_of(uint32_t p_node) const {
	const auto it = std::lower_bound(nodes_.begin(), nodes_.end(), p_node,
			[](const std::pair<uint32_t, std::string> &a, uint32_t b) { return a.first < b; });
	return it != nodes_.end() && it->first == p_node ? std::string_view(it->second) : std::string_view();
}

bool SoundStateFeed::event(uint32_t p_node, int32_t p_port, sim::Tick p_tick) {
	if ((p_port != kEnter && p_port != kExit) || state_of(p_node).empty()) {
		return false;
	}
	if (events_.size() >= kSoundStateFeedCapacity) {
		const size_t drop = kSoundStateFeedCapacity / 2;
		events_.erase(events_.begin(), events_.begin() + ptrdiff_t(drop));
		first_ += drop;
		stats_.trimmed += drop;
	}
	events_.push_back(SoundStateEvent{ p_node, p_port == kEnter, p_tick });
	++(p_port == kEnter ? stats_.enters : stats_.exits);
	return true;
}

void SoundStateFeed::reset() {
	first_ += events_.size();
	events_.clear();
}

std::span<const SoundStateEvent> SoundStateFeed::since(uint64_t p_cursor) const {
	const uint64_t from = std::max(p_cursor, first_);
	if (from >= end()) {
		return {};
	}
	return std::span<const SoundStateEvent>(events_).subspan(size_t(from - first_));
}

}
