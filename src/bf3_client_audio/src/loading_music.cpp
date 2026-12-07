#include "bf3/client_audio/loading_music.h"

#include "bf3/audio/audio_load.h"
#include "bf3/core/level/level.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/core/util/splitmix64.h"
#include "bf3/core/util/text.h"

namespace bf3::audio {

namespace ca = core::audio;

namespace {

core::Error music_error(std::string_view p_level, const std::string &p_what) {
	return core::make_error("loading music of " + std::string(p_level) + ": " + p_what);
}

}

// SOURCE: notes R13-SS-loading Rule 1 (UILevelDescriptionComponent.LoadingMusicPath names a config in the level's
// loading-music bundle; an empty path plays nothing; the mode plays no part).
core::Result<std::shared_ptr<const LoadingMusicAssets>> load_loading_music(
		const core::Install &p_install, std::string_view p_level_id, unsigned p_threads, bool p_load_waves) {
	core::Result<core::LevelMount> mount = core::level::mount_level_description(p_install, p_level_id);
	if (!mount) {
		return mount.error();
	}
	core::Result<core::level::LevelInfo> info = core::level::level_info(*mount, p_level_id);
	if (!info) {
		return info.error();
	}
	if (info->loading.music_path.empty()) {
		return std::shared_ptr<const LoadingMusicAssets>();
	}
	const std::string id = core::to_lower_ascii(p_level_id);
	const std::string key = "levels/" + id + "/" + id + std::string(kLoadingMusicBundleSuffix);
	std::string bundle;
	for (const std::string &name : mount->bundle_names()) {
		if (core::bundle_key(name) == key) {
			bundle = name;
		}
	}
	if (bundle.empty()) {
		return music_error(p_level_id, "no bundle " + key);
	}
	if (const core::Status loaded = mount->load_bundles({ bundle }); !loaded) {
		return music_error(p_level_id, bundle + ": " + loaded.error().message);
	}
	core::EbxDb db;
	for (const std::string &name : mount->ebx_names()) {
		core::Result<std::vector<uint8_t>> bytes = mount->read_ebx(name);
		if (!bytes) {
			return music_error(p_level_id, name + ": " + bytes.error().message);
		}
		core::Result<bool> inserted = db.parse_insert(name, std::move(*bytes));
		if (!inserted) {
			return music_error(p_level_id, name + ": " + inserted.error().message);
		}
	}
	const std::string config = core::to_lower_ascii(info->loading.music_path);
	const core::EbxPartition *part = db.partition_by_name(config);
	if (part == nullptr) {
		return music_error(p_level_id, config + " is not in " + bundle);
	}
	core::Result<std::shared_ptr<const ca::SoundProgram>> program = compile_sound_asset(db, part->guid());
	if (!program) {
		return music_error(p_level_id, program.error().message);
	}
	auto out = std::make_shared<LoadingMusicAssets>();
	out->program = *program;
	const ca::SoundProgram &p = **program;
	LoadingMusicChoice &c = out->choice;
	c.level = std::string(p_level_id);
	c.config = config;
	c.patch = std::string(db.name_of(p.partition).value_or(std::string_view()));
	c.looping = p.is_looping;
	c.mix_group = p.mix_group;
	for (const ca::SoundInput &in : p.inputs) {
		if (in.name_hash == kHashLoadingAmplitude && !in.event) {
			c.amplitude = in.default_value;
		}
	}
	if (p.outputs.size() == 1) {
		c.output_gain_db = p.outputs.front().gain_db;
		c.output_hdr = p.outputs.front().enable_hdr;
		c.bus = p.outputs.front().main_send;
	}
	const std::shared_ptr<const ca::SoundProgram> programs[] = { *program };
	core::Result<std::vector<ca::SoundWaveInfo>> waves = read_program_waves(db, programs);
	if (!waves) {
		return music_error(p_level_id, waves.error().message);
	}
	if (waves->size() == 1 && !waves->front().variations.empty()) {
		c.wave = waves->front().name;
		for (const ca::WaveSegment &s : waves->front().variations.front().segments) {
			c.wave_seconds += s.length_seconds;
		}
	}
	core::Result<ca::MixGroupSystem> groups = ca::read_mix_group_system(db);
	if (!groups) {
		return music_error(p_level_id, groups.error().message);
	}
	out->groups = std::make_shared<const ca::MixGroupSystem>(std::move(*groups));
	if (!p_load_waves) {
		return std::shared_ptr<const LoadingMusicAssets>(std::move(out));
	}
	out->a3 = load_mixer_a3(db, programs);
	ca::WaveBankOptions bo;
	bo.threads = p_threads;
	core::Result<std::shared_ptr<const ca::WaveBank>> bank =
			ca::WaveBank::load(p_install, *mount, std::move(*waves), bo);
	if (!bank) {
		return music_error(p_level_id, bank.error().message);
	}
	out->bank = *bank;
	return std::shared_ptr<const LoadingMusicAssets>(std::move(out));
}

// SOURCE: notes R13-SS-loading Rule 2 (once the bundle is in, a handle is made from the config and its default
// event 0, Start, is posted).
bool LoadingMusic::start(
		MixerCore &r_mixer, std::shared_ptr<const LoadingMusicAssets> p_assets, const AudioTuning &p_tuning) {
	if (handle_ != kNoInstance || !p_assets || !p_assets->program || !p_assets->bank) {
		return false;
	}
	core::Result<std::unique_ptr<PatchInstance>> inst =
			PatchInstance::create(p_assets->program, p_assets->bank, p_tuning, core::splitmix64(0x10AD1u), kMixRate);
	if (!inst) {
		++stats_.create_failures;
		return false;
	}
	const InstanceHandle handle = r_mixer.next_handle();
	MixerCommand start;
	start.type = MixerCommandType::Start;
	start.handle = handle;
	start.instance = inst->get();
	if (!r_mixer.push(start)) {
		++stats_.push_failures;
		return false;
	}
	(void)inst->release();
	if (p_assets->program->start_event != 0) {
		MixerCommand ev;
		ev.type = MixerCommandType::PostEvent;
		ev.handle = handle;
		ev.name_hash = p_assets->program->start_event;
		stats_.push_failures += r_mixer.push(ev) ? 0 : 1;
	}
	assets_ = std::move(p_assets);
	handle_ = handle;
	stopped_ = false;
	++stats_.starts;
	return true;
}

// SOURCE: notes R13-SS-loading Rule 3 (on EnteredIngame a playing handle gets default event 1, Stop: the Adsr
// releases over 6 s and then releases the sampler).
bool LoadingMusic::stop(MixerCore &r_mixer) {
	if (handle_ == kNoInstance || stopped_) {
		return false;
	}
	MixerCommand c;
	c.type = MixerCommandType::Stop;
	c.handle = handle_;
	if (!r_mixer.push(c)) {
		++stats_.push_failures;
		return false;
	}
	stopped_ = true;
	++stats_.stops;
	return true;
}

void LoadingMusic::on_cut(const MixerCutEvent &p_event) {
	if (handle_ == kNoInstance || p_event.handle != handle_) {
		return;
	}
	const MixerCutKind k = p_event.kind;
	if (k == MixerCutKind::Finish || k == MixerCutKind::Refused || k == MixerCutKind::Kill || k == MixerCutKind::Drop ||
			k == MixerCutKind::Cull) {
		handle_ = kNoInstance;
		++stats_.finishes;
	}
}

}
