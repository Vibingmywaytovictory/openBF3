#include "bf3/audio/own_soldier_patch.h"

#include "bf3/core/audio/sound_ports.h"
#include "bf3/core/gameplay/soldier_sound.h"
#include "bf3/core/util/splitmix64.h"

namespace bf3::audio {

namespace ssp = core::gameplay::soldier_sound_port;

bool ends_instance(MixerCutKind p_kind) {
	return p_kind == MixerCutKind::Finish || p_kind == MixerCutKind::Refused || p_kind == MixerCutKind::Cull ||
			p_kind == MixerCutKind::Kill || p_kind == MixerCutKind::Drop;
}

uint32_t vault_event_hash() {
	return uint32_t(core::gameplay::logic_port_id("Vault"));
}

OwnSoldierPatch::OwnSoldierPatch(std::shared_ptr<const core::audio::SoundProgram> p_program,
		std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning) :
		program_(std::move(p_program)), bank_(std::move(p_bank)), tuning_(p_tuning) {}

bool OwnSoldierPatch::orphaned(const FootstepSoldier *p_alive_own) const {
	return handle_ != kNoInstance && (p_alive_own == nullptr || soldier_key(*p_alive_own) != key_);
}

bool OwnSoldierPatch::start(MixerCore &r_mixer, const FootstepSoldier &p_own, const ListenerState &p_listener,
		std::span<const PatchParameter> p_parameters, SamplerTrace *r_trace) {
	core::Result<std::unique_ptr<PatchInstance>> inst = PatchInstance::create(program_, bank_, tuning_,
			core::splitmix64(uint64_t(soldier_key(p_own)) ^ (counters_.starts << 24)), kMixRate);
	if (!inst) {
		++counters_.create_failures;
		return false;
	}
	EmitterState em;
	em.position = p_own.position;
	(*inst)->set_geometry(em, p_listener);
	for (const PatchParameter &p : p_parameters) {
		(*inst)->set_parameter(p.port, p.value);
	}
	(*inst)->set_parameter(uint32_t(ssp::kIsFirstPerson), p_own.first_person ? 1.0f : 0.0f);
	(*inst)->set_sampler_trace(r_trace);
	const InstanceHandle handle = r_mixer.next_handle();
	MixerCommand c;
	c.type = MixerCommandType::Start;
	c.handle = handle;
	c.instance = inst->get();
	if (!r_mixer.push(c)) {
		++counters_.push_failures;
		return false;
	}
	(void)inst->release();
	handle_ = handle;
	key_ = soldier_key(p_own);
	if (program_->start_event != 0) {
		(void)push(r_mixer, MixerCommandType::PostEvent, program_->start_event, 0.0f);
	}
	++counters_.starts;
	return true;
}

bool OwnSoldierPatch::push(MixerCore &r_mixer, MixerCommandType p_type, uint32_t p_hash, float p_value) {
	MixerCommand c;
	c.type = p_type;
	c.handle = handle_;
	c.name_hash = p_hash;
	c.value = p_value;
	if (!r_mixer.push(c)) {
		++counters_.push_failures;
		return false;
	}
	return true;
}

void OwnSoldierPatch::place(MixerCore &r_mixer, const Vec3 &p_position) {
	MixerCommand em;
	em.type = MixerCommandType::SetEmitter;
	em.handle = handle_;
	em.emitter.position = p_position;
	if (!r_mixer.push(em)) {
		++counters_.push_failures;
	}
}

void OwnSoldierPatch::on_cut(const MixerCutEvent &p_event) {
	if (ends_instance(p_event.kind) && handle_ != kNoInstance && p_event.handle == handle_) {
		handle_ = kNoInstance;
		++counters_.ended;
	}
}

void OwnSoldierPatch::stop(MixerCore &r_mixer) {
	if (handle_ == kNoInstance) {
		return;
	}
	MixerCommand c;
	c.type = MixerCommandType::Stop;
	c.handle = handle_;
	if (!r_mixer.push(c)) {
		++counters_.push_failures;
		return;
	}
	handle_ = kNoInstance;
	++counters_.stops;
}

}
