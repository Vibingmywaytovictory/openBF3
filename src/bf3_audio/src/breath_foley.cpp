#include "bf3/audio/breath_foley.h"

#include "bf3/audio/patch_instance.h"
#include "bf3/core/audio/sound_ports.h"
#include "bf3/core/gameplay/soldier_sound.h"
#include "bf3/core/util/finite.h"
#include "bf3/core/util/splitmix64.h"

namespace bf3::audio {

namespace ssp = core::gameplay::soldier_sound_port;

namespace {

uint16_t soldier_key(const FootstepSoldier &p_s) {
	return uint16_t((uint16_t(p_s.slot) << 8) | p_s.generation);
}

}

BreathFoley::BreathFoley(std::shared_ptr<const core::audio::SoundProgram> p_program,
		std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning) :
		program_(std::move(p_program)), bank_(std::move(p_bank)), tuning_(p_tuning) {}

bool BreathFoley::post(MixerCore &r_mixer, uint32_t p_hash) {
	MixerCommand c;
	c.type = MixerCommandType::PostEvent;
	c.handle = handle_;
	c.name_hash = p_hash;
	if (!r_mixer.push(c)) {
		++stats_.push_failures;
		return false;
	}
	return true;
}

bool BreathFoley::start(MixerCore &r_mixer, const FootstepSoldier &p_own, const ListenerState &p_listener) {
	core::Result<std::unique_ptr<PatchInstance>> inst = PatchInstance::create(
			program_, bank_, tuning_, core::splitmix64(uint64_t(soldier_key(p_own)) ^ (stats_.starts << 24)), kMixRate);
	if (!inst) {
		++stats_.create_failures;
		return false;
	}
	EmitterState em;
	em.position = p_own.position;
	(*inst)->set_geometry(em, p_listener);
	(*inst)->set_parameter(uint32_t(ssp::kIsFirstPerson), p_own.first_person ? 1.0f : 0.0f);
	const InstanceHandle handle = r_mixer.next_handle();
	MixerCommand c;
	c.type = MixerCommandType::Start;
	c.handle = handle;
	c.instance = inst->get();
	if (!r_mixer.push(c)) {
		++stats_.push_failures;
		return false;
	}
	(void)inst->release();
	handle_ = handle;
	key_ = soldier_key(p_own);
	if (program_->start_event != 0) {
		(void)post(r_mixer, program_->start_event);
	}
	++stats_.starts;
	return true;
}

// SOURCE: notes R-C4 A2 and A4 (a hold's start starts the breath sound, its stop stops it).
// INFERRED: the start posts the breathe-in event and the stop the breathe-out one (notes R5-AU2 D6 name the two
// events, not which edge posts which). Settle: a note on the breath control events' posting.
void BreathFoley::step(
		MixerCore &r_mixer, const FootstepSoldier *p_own, const ListenerState &p_listener, const BreathEdges &p_edges) {
	const bool alive = p_own != nullptr && p_own->mode != sim::MoveMode::Dead && core::finite(p_own->position);
	if (handle_ != kNoInstance && (!alive || soldier_key(*p_own) != key_)) {
		stop(r_mixer);
	}
	if (!alive || !program_) {
		return;
	}
	if (!p_edges.hold_started && !p_edges.hold_stopped) {
		if (handle_ != kNoInstance) {
			MixerCommand em;
			em.type = MixerCommandType::SetEmitter;
			em.handle = handle_;
			em.emitter.position = p_own->position;
			if (!r_mixer.push(em)) {
				++stats_.push_failures;
			}
		}
		return;
	}
	if (handle_ == kNoInstance && !start(r_mixer, *p_own, p_listener)) {
		return;
	}
	if (p_edges.hold_started && post(r_mixer, kBreatheInEvent)) {
		++stats_.ins;
	}
	if (p_edges.hold_stopped && post(r_mixer, kBreatheOutEvent)) {
		++stats_.outs;
	}
}

void BreathFoley::on_cut(const MixerCutEvent &p_event) {
	const MixerCutKind k = p_event.kind;
	if (k != MixerCutKind::Finish && k != MixerCutKind::Refused && k != MixerCutKind::Cull && k != MixerCutKind::Kill &&
			k != MixerCutKind::Drop) {
		return;
	}
	if (handle_ != kNoInstance && p_event.handle == handle_) {
		handle_ = kNoInstance;
		++stats_.ended;
	}
}

void BreathFoley::stop(MixerCore &r_mixer) {
	if (handle_ == kNoInstance) {
		return;
	}
	MixerCommand c;
	c.type = MixerCommandType::Stop;
	c.handle = handle_;
	if (!r_mixer.push(c)) {
		++stats_.push_failures;
		return;
	}
	handle_ = kNoInstance;
	++stats_.stops;
}

}
