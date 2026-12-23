#include "bf3/client_audio/logic_sound_audio.h"

#include "bf3/audio/audio_load.h"
#include "bf3/client_audio/game_audio_frame.h"
#include "bf3/core/audio/sound_ports.h"
#include "bf3/core/gameplay/work_budget.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace bf3::audio {

namespace ca = core::audio;
namespace cp = core::audio::port;

namespace {

// STAND-IN: plays the selected take wave through a single-sampler program in place of the dialog patch's
// DialogSampler graph (unimplemented). Settle: a DialogSamplerNodeData program for the four dialog patches.
std::shared_ptr<const ca::SoundProgram> make_wave_program(const ca::SoundWaveRef &p_wave, float p_offset_seconds) {
	ca::SoundProgram p;
	p.name = "logic-vo-wave";
	const uint16_t trig = 0;
	p.registers = 1;
	p.inputs.push_back(ca::SoundInput{ 1, trig, 0.0f, true });
	p.waves.push_back(p_wave);
	p.wave_refs.push_back(0);
	ca::SoundVoice voice;
	voice.stage = 0;
	voice.plugins_begin = 0;
	const char *ids[] = { "SnP1", "Rsp0", "Pau0", "Gai0", "Sen0" };
	for (const char *id : ids) {
		ca::SoundVoicePlugin pl;
		pl.id = (uint32_t(uint8_t(id[0])) << 24) | (uint32_t(uint8_t(id[1])) << 16) | (uint32_t(uint8_t(id[2])) << 8) |
				uint32_t(uint8_t(id[3]));
		pl.channels = 1;
		if (std::strcmp(id, "Sen0") == 0) {
			pl.connection = 0;
		}
		p.plugins.push_back(pl);
	}
	voice.plugins_count = 5;
	p.connections.push_back(ca::SoundConnection{ true, 0, ca::MasterBus::GameMixMain });
	p.voices.push_back(voice);
	p.voice_order.push_back(0);
	const ca::SoundNodeTypeInfo &info = ca::sound_node_type_info(ca::SoundNodeType::Sampler);
	ca::SoundNode n;
	n.type = ca::SoundNodeType::Sampler;
	n.option = 0;
	n.flags = 0;
	n.ports_begin = uint32_t(p.ports.size());
	n.ports_count = uint16_t(info.ports.size() + cp::extra_ports(ca::SoundNodeType::Sampler));
	p.ports.resize(p.ports.size() + n.ports_count);
	n.floats_begin = uint32_t(p.floats.size());
	n.floats_count = uint16_t(info.floats.size());
	p.floats.resize(p.floats.size() + n.floats_count, 0.0f);
	n.waves_begin = 0;
	n.waves_count = 1;
	n.plugins_begin = 0;
	n.plugins_count = 4;
	for (uint16_t k = 0; k < 4; ++k) {
		p.plugin_refs.push_back(ca::SoundPluginRef{ 0, k });
	}
	p.nodes.push_back(n);
	const uint32_t idx = uint32_t(p.nodes.size() - 1);
	p.floats[p.nodes[idx].floats_begin + cp::SmpBasePitch] = 1.0f;
	p.ports[p.nodes[idx].ports_begin + cp::SmpAmplitude] = ca::SoundPort{ ca::kNoRegister, 1.0f };
	p.ports[p.nodes[idx].ports_begin + cp::SmpPitch] = ca::SoundPort{ ca::kNoRegister, 1.0f };
	p.ports[p.nodes[idx].ports_begin + cp::SmpTrigger] = ca::SoundPort{ trig, 0.0f };
	// INFERRED: clip Offset seeks the take wave by that many seconds (it could be a start delay instead). Settle: the
	// exact per-track clip timing sequence (notes R22-SS-vo Rule 1.5 Not found).
	p.ports[p.nodes[idx].ports_begin + cp::SmpOffset] = ca::SoundPort{ ca::kNoRegister, p_offset_seconds };
	if (!ca::validate_sound_program(p)) {
		return nullptr;
	}
	return std::make_shared<const ca::SoundProgram>(std::move(p));
}

}

struct LogicSoundAudio::EntityBackend final : host::SoundEntityBackend {
	LogicSoundAudio *owner = nullptr;
	InstanceHandle handle = kNoInstance;
	std::shared_ptr<const ca::SoundProgram> program;
	bool active = true;
	bool has_emitter = false;
	EmitterState emitter;

	bool push(const MixerCommand &p_cmd) {
		return owner != nullptr && owner->mixer_ != nullptr && owner->mixer_->push(p_cmd);
	}

	bool process_event(uint32_t p_hash) override {
		if (!program) {
			return false;
		}
		bool found = false;
		for (const ca::SoundInput &in : program->inputs) {
			if (in.event && in.name_hash == p_hash) {
				found = true;
				break;
			}
		}
		if (!found) {
			return false;
		}
		MixerCommand c;
		c.type = MixerCommandType::PostEvent;
		c.handle = handle;
		c.name_hash = p_hash;
		if (push(c)) {
			++owner->stats_.entity_events_posted;
		}
		return true;
	}

	bool is_active() const override { return active; }

	// STAND-IN: the patch instance has no separate default-event input; the front-end stores the hash only. Settle: the
	// backend default-event hook.
	void set_default_event(uint32_t) override {}

	void reset_play_state(bool p_suspended) override {
		if (p_suspended) {
			set_play_state(false);
			return;
		}
		active = true;
		if (program && program->start_event != 0) {
			MixerCommand c;
			c.type = MixerCommandType::PostEvent;
			c.handle = handle;
			c.name_hash = program->start_event;
			(void)push(c);
		}
	}

	void set_play_state(bool p_on) override {
		if (p_on) {
			active = true;
			if (program && program->start_event != 0) {
				MixerCommand c;
				c.type = MixerCommandType::PostEvent;
				c.handle = handle;
				c.name_hash = program->start_event;
				(void)push(c);
			}
			return;
		}
		active = false;
		MixerCommand c;
		c.type = MixerCommandType::Stop;
		c.handle = handle;
		(void)push(c);
	}

	void update(const host::SoundEntityUpdate &p_update) override {
		EmitterState next;
		next.position = Vec3{ p_update.position.x, p_update.position.y, p_update.position.z };
		next.velocity = Vec3{ p_update.velocity.x, p_update.velocity.y, p_update.velocity.z };
		next.forward = Vec3{ 0.0f, 0.0f, 1.0f };
		if (has_emitter && next.position.x == emitter.position.x && next.position.y == emitter.position.y &&
				next.position.z == emitter.position.z && next.velocity.x == emitter.velocity.x &&
				next.velocity.y == emitter.velocity.y && next.velocity.z == emitter.velocity.z) {
			return;
		}
		emitter = next;
		has_emitter = true;
		MixerCommand c;
		c.type = MixerCommandType::SetEmitter;
		c.handle = handle;
		c.emitter = emitter;
		c.listener = owner != nullptr ? owner->listener_ : ListenerState{};
		(void)push(c);
	}

	void release() override {
		if (!active && handle == kNoInstance) {
			return;
		}
		active = false;
		MixerCommand c;
		c.type = MixerCommandType::Kill;
		c.handle = handle;
		(void)push(c);
		if (owner != nullptr) {
			owner->backends_.erase(handle);
		}
		handle = kNoInstance;
	}

	// STAND-IN: element (clip) events are not surfaced by the mixer feedback; the entity's element event list is empty.
	// Settle: mixer feedback of clip started/finished events.
	std::vector<uint32_t> take_events() override { return {}; }
};

LogicSoundAudio::LogicSoundAudio() = default;
LogicSoundAudio::~LogicSoundAudio() = default;

void LogicSoundAudio::prepare(const core::Install &p_install, const core::level::LoadedLevel &p_level, MixerCore &r_mixer,
		const AudioTuning &p_tuning, unsigned p_threads, std::vector<std::string> &r_report) {
	shutdown();
	stats_ = LogicSoundStats{};
	errors_.clear();
	install_ = &p_install;
	level_ = &p_level;
	mixer_ = &r_mixer;
	tuning_ = p_tuning;
	threads_ = p_threads;
	const core::EbxDb &db = p_level.db();
	std::vector<std::string> patch_names;
	std::unordered_set<std::string> seen;
	for (size_t pi = 0; pi < db.partition_count(); ++pi) {
		const core::EbxPartition *part = db.partition_at_index(pi);
		if (part == nullptr) {
			continue;
		}
		for (size_t ii = 0; ii < part->instance_count(); ++ii) {
			const std::optional<core::EbxInstance> inst = part->instance(ii);
			if (!inst || inst->type_name() != "SoundEntityData") {
				continue;
			}
			const std::optional<core::EbxInstance> snd = db.follow(inst->data(), "Sound");
			if (!snd) {
				continue;
			}
			if (snd->is_a("SoundPatchAsset")) {
				const std::string name(db.name_of(snd->partition().guid()).value_or(""));
				if (!name.empty() && seen.insert(name).second) {
					patch_names.push_back(name);
				}
			} else {
				for (const core::EbxInstance &a : db.follow_all(snd->data(), "Assets")) {
					if (a.is_a("SoundPatchAsset")) {
						const std::string name(db.name_of(a.partition().guid()).value_or(""));
						if (!name.empty() && seen.insert(name).second) {
							patch_names.push_back(name);
						}
					}
				}
			}
		}
	}
	std::vector<std::shared_ptr<const ca::SoundProgram>> programs;
	for (const std::string &name : patch_names) {
		core::Result<std::shared_ptr<const ca::SoundProgram>> prog = compile_patch_lenient(db, name);
		if (!prog) {
			++stats_.compile_failures;
			if (errors_.size() < 16) {
				errors_.push_back(name + ": " + prog.error().message);
			}
			continue;
		}
		++stats_.compiled_patches;
		entity_programs_.emplace(name, *prog);
		programs.push_back(*prog);
	}
	if (!programs.empty()) {
		core::Result<std::vector<ca::SoundWaveInfo>> waves = read_program_waves(db, programs);
		if (!waves) {
			errors_.push_back(std::string("logic sound waves: ") + waves.error().message);
		} else if (!waves->empty()) {
			stats_.waves += waves->size();
			ca::WaveBankOptions bo;
			bo.threads = threads_;
			bo.include_localised = true;
			core::Result<std::shared_ptr<const ca::WaveBank>> bank =
					ca::WaveBank::load(p_install, p_level.mount(), std::move(*waves), bo);
			if (!bank) {
				errors_.push_back(std::string("logic sound bank: ") + bank.error().message);
			} else {
				entity_bank_ = *bank;
			}
		}
	}
	char line[200];
	std::snprintf(line, sizeof(line), "logic sound: %zu SoundEntityData patches (%u compiled, %llu failed), %llu waves", patch_names.size(),
			unsigned(patch_names.size() - std::min<size_t>(patch_names.size(), size_t(stats_.compile_failures))),
			static_cast<unsigned long long>(stats_.compile_failures), static_cast<unsigned long long>(stats_.waves));
	r_report.push_back(line);
}

void LogicSoundAudio::shutdown() {
	for (auto &[h, b] : backends_) {
		(void)h;
		if (b != nullptr) {
			b->owner = nullptr;
		}
	}
	backends_.clear();
	for (auto &[h, id] : line_of_mixer_) {
		(void)h;
		(void)id;
	}
	line_of_mixer_.clear();
	lines_.clear();
	entity_programs_.clear();
	entity_bank_.reset();
	vo_bank_.reset();
	install_ = nullptr;
	level_ = nullptr;
	mixer_ = nullptr;
}

bool LogicSoundAudio::available() const {
	return mixer_ != nullptr;
}

host::SoundEntityBackendResult LogicSoundAudio::make_backend(const core::audio::SoundEntityAsset &p_asset,
		const host::SoundEntityUpdate &p_initial) {
	host::SoundEntityBackendResult out;
	if (mixer_ == nullptr) {
		return out;
	}
	std::string name = p_asset.patch.name;
	if (!p_asset.is_patch && !p_asset.elements.empty()) {
		name = p_asset.elements.front().name;
	}
	if (name.empty()) {
		++stats_.entity_backend_failures;
		return out;
	}
	std::shared_ptr<const ca::SoundProgram> program;
	const auto it = entity_programs_.find(name);
	if (it != entity_programs_.end()) {
		program = it->second;
	} else if (install_ != nullptr && level_ != nullptr) {
		core::Result<std::shared_ptr<const ca::SoundProgram>> prog = compile_patch_lenient(level_->db(), name);
		if (prog) {
			++stats_.compiled_patches;
			program = *prog;
			entity_programs_.emplace(name, program);
		} else {
			++stats_.compile_failures;
		}
	}
	if (!program) {
		++stats_.entity_backend_failures;
		return out;
	}
	const uint64_t seed = 0x53E001ull + stats_.entity_backends_created;
	core::Result<std::unique_ptr<PatchInstance>> inst =
			PatchInstance::create(program, entity_bank_, tuning_, seed, kMixRate);
	if (!inst) {
		++stats_.entity_backend_failures;
		return out;
	}
	EmitterState emitter;
	emitter.position = Vec3{ p_initial.position.x, p_initial.position.y, p_initial.position.z };
	emitter.velocity = Vec3{ p_initial.velocity.x, p_initial.velocity.y, p_initial.velocity.z };
	(*inst)->set_geometry(emitter, listener_);
	const InstanceHandle handle = mixer_->next_handle();
	MixerCommand start;
	start.type = MixerCommandType::Start;
	start.handle = handle;
	start.instance = inst->get();
	if (!mixer_->push(start)) {
		++stats_.entity_backend_failures;
		return out;
	}
	(void)inst->release();
	auto backend = std::make_unique<EntityBackend>();
	backend->owner = this;
	backend->handle = handle;
	backend->program = program;
	backend->emitter = emitter;
	backend->has_emitter = true;
	backends_[handle] = backend.get();
	++stats_.entity_backends_created;
	out.created = true;
	out.backend = std::move(backend);
	return out;
}

void LogicSoundAudio::on_cut(const MixerCutEvent &p_event) {
	const auto b = backends_.find(p_event.handle);
	if (b != backends_.end() && b->second != nullptr) {
		if (p_event.kind == MixerCutKind::Finish || p_event.kind == MixerCutKind::Kill || p_event.kind == MixerCutKind::Cull ||
				p_event.kind == MixerCutKind::Drop || p_event.kind == MixerCutKind::Refused) {
			b->second->active = false;
		}
	}
	const auto l = line_of_mixer_.find(p_event.handle);
	if (l != line_of_mixer_.end()) {
		const auto line = lines_.find(l->second);
		if (line != lines_.end() && line->second.alive) {
			if (p_event.kind == MixerCutKind::Finish || p_event.kind == MixerCutKind::Kill ||
					p_event.kind == MixerCutKind::Cull || p_event.kind == MixerCutKind::Drop ||
					p_event.kind == MixerCutKind::Refused) {
				line->second.alive = false;
				line->second.cut = true;
				++stats_.vo_lines_finished;
			}
		}
		line_of_mixer_.erase(l);
	}
}

void LogicSoundAudio::ensure_vo_bank() {
	if (vo_bank_ != nullptr || install_ == nullptr || level_ == nullptr) {
		return;
	}
	++stats_.vo_bank_builds;
	const core::EbxDb &db = level_->db();
	std::vector<core::audio::SoundWaveInfo> waves;
	std::unordered_set<core::Guid, core::GuidHash> seen;
	for (const core::EbxInstance &asset : db.follow_all(level_->root().data(), "VoiceOverLogic")) {
		const std::optional<std::string_view> name = db.name_of(asset.partition().guid());
		if (!name) {
			continue;
		}
		core::Result<core::audio::VoAsset> read = core::audio::read_vo_logic_asset(db, *name);
		if (!read) {
			continue;
		}
		for (const core::audio::VoDialogGroup &g : read->dialogs) {
			for (const core::audio::VoDialogTrack &t : g.tracks) {
				for (const core::audio::VoDialogClip &c : t.clips) {
					for (const core::audio::VoDialogTake &take : c.takes) {
						if (!seen.insert(take.wave_partition).second) {
							continue;
						}
						const core::EbxPartition *part = db.partition(take.wave_partition);
						if (part == nullptr) {
							continue;
						}
						core::gameplay::WorkBudget budget;
						core::Result<core::audio::SoundWaveInfo> w = core::audio::read_sound_wave(db, part->primary(), budget);
						if (w) {
							waves.push_back(std::move(*w));
						}
					}
				}
			}
		}
	}
	if (waves.empty()) {
		errors_.push_back("logic voice-over: no take waves in the level's VoiceOverLogic assets");
		return;
	}
	stats_.waves += waves.size();
	core::audio::WaveBankOptions bo;
	bo.threads = threads_;
	bo.include_localised = true;
	core::Result<std::shared_ptr<const core::audio::WaveBank>> bank =
			core::audio::WaveBank::load(*install_, level_->mount(), std::move(waves), bo);
	if (!bank) {
		errors_.push_back(std::string("logic voice-over bank: ") + bank.error().message);
		return;
	}
	vo_bank_ = *bank;
}

uint64_t LogicSoundAudio::start(const host::VoPlaybackRequest &p_request) {
	const uint64_t id = ++next_line_;
	VoLine line;
	line.id = id;
	lines_[id] = line;
	++stats_.vo_lines_started;
	ensure_vo_bank();
	if (mixer_ == nullptr || vo_bank_ == nullptr || p_request.wave_partition.is_zero()) {
		return id;
	}
	const std::optional<ca::WaveId> wave = vo_bank_->find(p_request.wave_partition);
	if (!wave || !vo_bank_->resident(*wave)) {
		return id;
	}
	std::shared_ptr<const ca::SoundProgram> program =
			make_wave_program(ca::SoundWaveRef{ p_request.wave_partition, p_request.wave }, p_request.offset);
	if (!program) {
		return id;
	}
	core::Result<std::unique_ptr<PatchInstance>> inst = PatchInstance::create(program, vo_bank_, tuning_, id * 7919ull + 17ull, kMixRate);
	if (!inst) {
		return id;
	}
	EmitterState emitter;
	emitter.position = listener_.position;
	emitter.forward = listener_.forward;
	(*inst)->set_geometry(emitter, listener_);
	const InstanceHandle handle = mixer_->next_handle();
	MixerCommand cmd;
	cmd.type = MixerCommandType::Start;
	cmd.handle = handle;
	cmd.instance = inst->get();
	if (!mixer_->push(cmd)) {
		return id;
	}
	(void)inst->release();
	MixerCommand ev;
	ev.type = MixerCommandType::PostEvent;
	ev.handle = handle;
	ev.name_hash = 1;
	(void)mixer_->push(ev);
	lines_[id].mixer = handle;
	lines_[id].alive = true;
	line_of_mixer_[handle] = id;
	return id;
}

host::VoPlaybackState LogicSoundAudio::poll(uint64_t p_handle) {
	host::VoPlaybackState state;
	const auto it = lines_.find(p_handle);
	if (it == lines_.end() || !it->second.alive) {
		return state;
	}
	state.present = true;
	state.state = 3;
	return state;
}

void LogicSoundAudio::release(uint64_t p_handle) {
	const auto it = lines_.find(p_handle);
	if (it == lines_.end()) {
		return;
	}
	if (it->second.alive && mixer_ != nullptr && it->second.mixer != kNoInstance) {
		MixerCommand kill;
		kill.type = MixerCommandType::Kill;
		kill.handle = it->second.mixer;
		(void)mixer_->push(kill);
		++stats_.vo_lines_finished;
	}
	if (it->second.mixer != kNoInstance) {
		line_of_mixer_.erase(it->second.mixer);
	}
	lines_.erase(it);
}

uint64_t LogicSoundAudio::mixer_handle(uint64_t p_playback_id) const {
	const auto it = lines_.find(p_playback_id);
	return it != lines_.end() ? it->second.mixer : kNoInstance;
}

bool LogicSoundAudio::cut_seen(uint64_t p_playback_id) const {
	const auto it = lines_.find(p_playback_id);
	return it != lines_.end() && it->second.cut;
}

}
