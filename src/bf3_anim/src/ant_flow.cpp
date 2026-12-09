#include "bf3/anim/ant_flow.h"

#include <algorithm>

namespace bf3::anim {

AntFlowRunner::AntFlowRunner(const AntFlowDef &p_flow, const AntSignals &p_signals, AntSubjectResolver p_resolver) :
		flow_(&p_flow), signals_(&p_signals), resolver_(std::move(p_resolver)) {}

core::Result<bool> AntFlowRunner::enterable(uint32_t p_node, const AntSignalValues &p_values) const {
	const AntNodeDef &n = flow_->nodes[p_node];
	for (const uint32_t s : n.entry_true) {
		core::Result<bool> v = p_values.truth(*signals_, s);
		if (!v || !*v) {
			return v;
		}
	}
	for (const uint32_t s : n.entry_false) {
		core::Result<bool> v = p_values.truth(*signals_, s);
		if (!v) {
			return v;
		}
		if (*v) {
			return false;
		}
	}
	return true;
}

core::Result<bool> AntFlowRunner::eligible(
		const AntTransitionDef &p_t, const AntActiveNode &p_from, const AntSignalValues &p_values) const {
	if (!p_t.branch_window.empty()) {
		if (!p_from.route) {
			return core::make_error(p_t.name + ": needs the branch windows of " + flow_->nodes[p_from.node].name +
					", whose subject has no clip route");
		}
		bool open = false;
		// INFERRED: a branch window of Time and Length is open over [Time, Time + Length) of the source's clock.
		// Settle: the branch-window check traced (notes R16-AN-eval E7 leaves it inferred).
		for (const AntBranchTag &w : p_from.route->branches) {
			open = open ||
					(!w.branch_in && w.type == p_t.branch_window && p_from.ticks >= w.time &&
							p_from.ticks < w.time + w.length);
		}
		if (!open) {
			return false;
		}
	}
	for (const uint32_t s : p_t.require_true) {
		core::Result<bool> v = p_values.truth(*signals_, s);
		if (!v || !*v) {
			return v;
		}
	}
	for (const uint32_t s : p_t.require_false) {
		core::Result<bool> v = p_values.truth(*signals_, s);
		if (!v) {
			return v;
		}
		if (*v) {
			return false;
		}
	}
	return enterable(p_t.to, p_values);
}

// INFERRED: a node's transitions are tested in list order and the first eligible one is taken.
// Settle: the state-flow transition test traced (notes R16-AN-eval E7).
core::Result<const AntTransitionDef *> AntFlowRunner::first_exit(
		const AntActiveNode &p_from, const AntSignalValues &p_values) const {
	for (const AntTransitionDef &t : flow_->nodes[p_from.node].transitions) {
		core::Result<bool> ok = eligible(t, p_from, p_values);
		if (!ok) {
			return ok.error();
		}
		if (*ok) {
			return &t;
		}
	}
	return static_cast<const AntTransitionDef *>(nullptr);
}

core::Status AntFlowRunner::enter(const AntTransitionDef *p_via, uint32_t p_node, const AntSignalValues &p_values,
		const AntBlendClock *p_conduit) {
	AntActiveNode a;
	a.node = p_node;
	if (p_conduit != nullptr && p_via != nullptr && !p_via->blend_read && p_via->blend_unread == kNoOverrideBlend) {
		// INFERRED: a conduit exit without an OverrideBlend keeps the blend the conduit was entered by.
		// Settle: what a transition without an OverrideBlend blends by (no note reads it).
		a.blend = *p_conduit;
		a.start_phase = p_via->branch_in_phase ? p_via->destination_phase : 0.0f;
	} else if (p_via != nullptr) {
		if (!p_via->blend_read) {
			return core::make_error(flow_->name + ": " + p_via->name + ": " + p_via->blend_unread);
		}
		a.blend.def = p_via->blend;
		a.start_phase = p_via->branch_in_phase ? p_via->destination_phase : 0.0f;
	} else {
		a.blend.done = true;
		a.blend.weight = 1.0f;
	}
	const AntNodeDef &n = flow_->nodes[p_node];
	if (n.conduit) {
		core::Result<const AntTransitionDef *> exit = first_exit(a, p_values);
		if (!exit) {
			return exit.error();
		}
		// INFERRED: a conduit holds no pose, so the node it passes to takes its place with the conduit exit's blend.
		// Settle: the conduit hand-over traced (notes R16-AN-death D1 calls it one hand-over, inferred).
		if (*exit != nullptr && (*exit)->to != p_node) {
			last_ = *exit;
			return enter(*exit, (*exit)->to, p_values, &a.blend);
		}
	}
	if (resolver_ && !n.conduit && !n.transparent && !n.subject.is_null()) {
		core::Result<AntClipRoute> r = resolver_(n);
		if (r) {
			a.route = std::move(*r);
			a.clip.num_ticks = float(a.route->num_ticks);
			a.clip.fps_scale = a.route->fps_scale;
			a.clip.delta_trajectory = a.route->delta_trajectory;
			// INFERRED: BranchInPhase starts the target's clip at DestinationPhase of its length.
			// Settle: the phase law traced (notes R16-AN-eval E10b).
			a.clip.time = a.start_phase * a.clip.num_ticks;
			a.clip.previous = a.clip.time;
		}
	}
	active_.push_back(std::move(a));
	// INFERRED: past MaxActiveNodes the oldest blending-out node is released. Settle: notes R16-AN-eval E7 (data only).
	if (flow_->max_active > 0 && active_.size() > flow_->max_active) {
		active_.erase(active_.begin(), active_.end() - std::ptrdiff_t(flow_->max_active));
	}
	return {};
}

core::Status AntFlowRunner::start(const AntSignalValues &p_values) {
	active_.clear();
	last_ = nullptr;
	return enter(nullptr, flow_->start, p_values);
}

core::Status AntFlowRunner::update(float p_ticks, const AntSignalValues &p_values) {
	if (active_.empty()) {
		return core::make_error(flow_->name + ": update before start");
	}
	core::Result<const AntTransitionDef *> exit = first_exit(active_.back(), p_values);
	if (!exit) {
		return exit.error();
	}
	if (*exit != nullptr) {
		last_ = *exit;
		BF3_TRY(enter(*exit, (*exit)->to, p_values));
	}
	size_t keep_from = 0;
	for (size_t i = 0; i < active_.size(); ++i) {
		AntActiveNode &a = active_[i];
		a.ticks += p_ticks;
		// INFERRED: a sequence plays its clip at the SequenceAnimation's Scale. Settle: notes R16-AN-eval E5 timing
		// law.
		a.clip.advance(p_ticks * (a.route ? a.route->sequence_scale : 1.0f));
		a.blend.advance(p_ticks);
		if (i > 0 && a.blend.done) {
			keep_from = i;
		}
	}
	active_.erase(active_.begin(), active_.begin() + std::ptrdiff_t(keep_from));
	return {};
}

float AntFlowRunner::weight(uint32_t p_node) const {
	float total = 0.0f, above = 1.0f;
	for (size_t i = active_.size(); i-- > 0;) {
		const float w = i == 0 ? 1.0f : active_[i].blend.weight;
		if (active_[i].node == p_node) {
			total += w * above;
		}
		above *= 1.0f - w;
	}
	return total;
}

float AntFlowRunner::weight(std::string_view p_node) const {
	const std::optional<uint32_t> n = flow_->node(p_node);
	return n ? weight(*n) : 0.0f;
}

}
