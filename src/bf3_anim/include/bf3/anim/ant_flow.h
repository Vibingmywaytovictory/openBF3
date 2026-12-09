#pragma once

#include "bf3/anim/ant_blend.h"
#include "bf3/anim/ant_graph.h"
#include "bf3/anim/move_group.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bf3::anim {

using AntSubjectResolver = std::function<core::Result<AntClipRoute>(const AntNodeDef &)>;

struct AntActiveNode {
	uint32_t node = 0;
	AntBlendClock blend;
	float ticks = 0.0f;
	float start_phase = 0.0f;
	std::optional<AntClipRoute> route;
	AntClipClock clip;
};

class AntFlowRunner {
public:
	AntFlowRunner(const AntFlowDef &p_flow, const AntSignals &p_signals, AntSubjectResolver p_resolver = {});

	core::Status start(const AntSignalValues &p_values);
	core::Status update(float p_ticks, const AntSignalValues &p_values);

	std::span<const AntActiveNode> active() const { return active_; }
	const AntActiveNode &current() const { return active_.back(); }
	const AntNodeDef &current_node() const { return flow_->nodes[active_.back().node]; }
	float weight(uint32_t p_node) const;
	float weight(std::string_view p_node) const;
	const AntTransitionDef *last_transition() const { return last_; }

private:
	core::Result<bool> enterable(uint32_t p_node, const AntSignalValues &p_values) const;
	core::Result<bool> eligible(
			const AntTransitionDef &p_t, const AntActiveNode &p_from, const AntSignalValues &p_values) const;
	core::Result<const AntTransitionDef *> first_exit(
			const AntActiveNode &p_from, const AntSignalValues &p_values) const;
	core::Status enter(const AntTransitionDef *p_via, uint32_t p_node, const AntSignalValues &p_values,
			const AntBlendClock *p_conduit = nullptr);

	const AntFlowDef *flow_ = nullptr;
	const AntSignals *signals_ = nullptr;
	AntSubjectResolver resolver_;
	std::vector<AntActiveNode> active_;
	const AntTransitionDef *last_ = nullptr;
};

}
