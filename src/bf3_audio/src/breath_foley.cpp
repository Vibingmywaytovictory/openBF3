#include "bf3/audio/breath_foley.h"

#include "bf3/core/util/finite.h"

namespace bf3::audio {

BreathFoley::BreathFoley(std::shared_ptr<const core::audio::SoundProgram> p_program,
		std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning) :
		patch_(std::move(p_program), std::move(p_bank), p_tuning) {}

BreathFoleyStats BreathFoley::stats() const {
	BreathFoleyStats out;
	static_cast<OwnPatchCounters &>(out) = patch_.counters();
	out.ins = ins_;
	out.outs = outs_;
	return out;
}

// SOURCE: notes R-C4 A2 and A4 (a hold's start starts the breath sound, its stop stops it).
// INFERRED: the start posts the breathe-in event and the stop the breathe-out one (notes R5-AU2 D6 name the two
// events, not which edge posts which). Settle: a note on the breath control events' posting.
void BreathFoley::step(
		MixerCore &r_mixer, const FootstepSoldier *p_own, const ListenerState &p_listener, const BreathEdges &p_edges) {
	const bool alive = p_own != nullptr && p_own->mode != sim::MoveMode::Dead && core::finite(p_own->position);
	if (patch_.orphaned(alive ? p_own : nullptr)) {
		stop(r_mixer);
	}
	if (!alive || !patch_.playable()) {
		return;
	}
	if (!p_edges.hold_started && !p_edges.hold_stopped) {
		if (patch_.handle() != kNoInstance) {
			patch_.place(r_mixer, p_own->position);
		}
		return;
	}
	if (patch_.handle() == kNoInstance && !patch_.start(r_mixer, *p_own, p_listener, {})) {
		return;
	}
	if (p_edges.hold_started && patch_.push(r_mixer, MixerCommandType::PostEvent, kBreatheInEvent, 0.0f)) {
		++ins_;
	}
	if (p_edges.hold_stopped && patch_.push(r_mixer, MixerCommandType::PostEvent, kBreatheOutEvent, 0.0f)) {
		++outs_;
	}
}

}
