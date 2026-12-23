#include "bf3/host/logic_audio.h"

#include "bf3/core/gameplay/logic_types.h"
#include "bf3/core/gameplay/logic_world.h"
#include "bf3/host/logic_screen_effects.h"

#include <algorithm>
#include <array>
#include <unordered_map>
#include <utility>

namespace bf3::host {

namespace gp = core::gameplay;
namespace lg = sim::logic;
namespace ca = core::audio;

namespace {

uint32_t vo_hash(std::string_view p_name) {
	uint32_t h = 5381;
	for (const char c : p_name) {
		h = (h * 33u) ^ static_cast<uint8_t>(c);
	}
	return h;
}

std::string str_field(const core::EbxResolver &p_db, const core::EbxInstance &p_inst, std::string_view p_field) {
	const std::optional<core::EbxInstance> f = p_db.follow(p_inst.data(), p_field);
	if (!f) {
		return std::string();
	}
	const std::optional<core::EbxValue> v = f->get("Name");
	const std::optional<std::string_view> s = v ? v->as_str() : std::nullopt;
	return s ? std::string(*s) : std::string();
}

std::optional<core::EbxInstance> node_instance(const core::EbxResolver &p_db, const gp::LogicGraph &p_graph,
		const gp::LogicWorld *p_world, uint32_t p_node) {
	if (const std::optional<core::EbxInstance> inst = logic_node_instance(p_db, p_graph, p_node)) {
		return inst;
	}
	if (p_world != nullptr) {
		const gp::LogicNode &n = p_graph.nodes()[p_node];
		for (const gp::LogicObject &o : p_world->objects()) {
			if (o.scope == n.scope && o.entity.guid() == n.guid) {
				return o.entity;
			}
		}
	}
	return std::nullopt;
}

std::optional<std::array<float, 12>> transform_of(const core::EbxValue &p_value) {
	if (p_value.kind() == core::EbxValue::Kind::Struct) {
		const std::optional<std::array<core::Vec3, 4>> t = p_value.as_transform();
		if (t) {
			std::array<float, 12> m{};
			for (size_t r = 0; r < 4; ++r) {
				m[r * 3 + 0] = (*t)[r].x;
				m[r * 3 + 1] = (*t)[r].y;
				m[r * 3 + 2] = (*t)[r].z;
			}
			return m;
		}
	}
	return std::nullopt;
}

}

struct LogicAudio::Impl {
	LogicAudioStats stats;
	std::vector<SoundEntityRuntime::Entry> sound_entries;
	std::vector<VoiceOverEntityEntry> voice_entries;
	core::audio::VoSystem system;
	std::vector<core::audio::VoAsset> assets;
	std::vector<std::pair<uint32_t, int32_t>> ports;
	std::unordered_map<uint32_t, bool> is_sound;
	std::unordered_map<uint32_t, bool> is_voice;
	std::unordered_map<uint32_t, std::pair<uint32_t, int32_t>> transform_source;
	struct QueuedEvent {
		uint32_t node = 0;
		int32_t port = 0;
		lg::LogicContext context;
	};
	std::vector<QueuedEvent> queued_events;
	SoundEntityRuntime sound;
	VoiceOverManager manager;
	VoiceOverEventRuntime voice;
	SoundEntityAudioSystem *audio = nullptr;
	VoiceOverPlayback *playback = nullptr;
	bool pending_start = false;

	void init_entities() {
		sound.init(sound_entries, audio);
		sound.raise = [this](uint32_t p_node, int32_t p_port) { raise_current(p_node, p_port); };
		manager.init(system, assets, playback);
		voice.init(voice_entries, &manager);
		voice.raise = [this](uint32_t p_node, int32_t p_port) { raise_current(p_node, p_port); };
		pending_start = audio != nullptr;
	}
	lg::LogicRuntime *current_runtime = nullptr;
	void raise_current(uint32_t p_node, int32_t p_port) {
		if (current_runtime != nullptr) {
			(void)current_runtime->force_event(p_node, p_port);
		}
	}
};

LogicAudio::LogicAudio(std::unique_ptr<Impl> p_impl) : impl_(std::move(p_impl)) {}
LogicAudio::LogicAudio(LogicAudio &&) noexcept = default;
LogicAudio &LogicAudio::operator=(LogicAudio &&) noexcept = default;
LogicAudio::~LogicAudio() = default;

core::Result<LogicAudio> LogicAudio::bind(const core::EbxResolver &p_db, const gp::LogicGraph &p_graph, const core::EbxInstance *p_level_root,
		const gp::LogicWorld *p_world) {
	auto impl = std::make_unique<Impl>();
	const int32_t kTransform = gp::logic_port_id("Transform");

	std::unordered_map<uint32_t, bool> node_has_type;
	for (const uint32_t n : p_graph.nodes_of_type(gp::LogicTypeId::Sound)) {
		impl->is_sound[n] = true;
		node_has_type[n] = true;
		const std::optional<core::EbxInstance> inst = node_instance(p_db, p_graph, p_world, n);
		if (!inst) {
			++impl->stats.sound_unresolved;
			continue;
		}
		SoundEntityRuntime::Entry e;
		e.node = n;
		e.play_on_creation = inst->get("PlayOnCreation") && inst->get("PlayOnCreation")->as_bool().value_or(false);
		const std::optional<core::EbxInstance> sound_ref = p_db.follow(inst->data(), "Sound");
		if (sound_ref) {
			core::Result<core::audio::SoundEntityAsset> asset = core::audio::read_sound_entity_asset(p_db, *sound_ref);
			if (asset) {
				e.asset = std::move(*asset);
				++impl->stats.sound_assets;
			}
		}
		const std::optional<core::EbxValue> tf = inst->get("Transform");
		if (tf) {
			if (const std::optional<std::array<float, 12>> m = transform_of(*tf)) {
				e.transform = *m;
			}
		}
		impl->sound_entries.push_back(std::move(e));
	}
	for (const gp::LogicEdge &edge : p_graph.property_edges()) {
		if (edge.target_port != kTransform || !impl->is_sound.contains(edge.target)) {
			continue;
		}
		impl->transform_source[edge.target] = { edge.source, edge.source_port };
	}
	for (const uint32_t n : p_graph.nodes_of_type(gp::LogicTypeId::VoiceOverEvent)) {
		impl->is_voice[n] = true;
		node_has_type[n] = true;
		const std::optional<core::EbxInstance> inst = node_instance(p_db, p_graph, p_world, n);
		if (!inst) {
			++impl->stats.voice_unresolved;
			continue;
		}
		VoiceOverEntityEntry ve;
		ve.node = n;
		if (const std::optional<core::EbxInstance> ev = p_db.follow(inst->data(), "VoEvent")) {
			if (const std::optional<core::EbxValue> name = ev->get("Name")) {
				if (const std::optional<std::string_view> s = name->as_str()) {
					ve.event_hash = vo_hash(*s);
				}
			}
		}
		ve.event_player_param = str_field(p_db, *inst, "EventPlayer");
		ve.extra_event_player_param = str_field(p_db, *inst, "ExtraEventPlayer");
		ve.trigger_delay = inst->get("TriggerDelay") ? inst->get("TriggerDelay")->as_f32().value_or(0.0f) : 0.0f;
		ve.finished_delay = inst->get("FinishedDelay") ? inst->get("FinishedDelay")->as_f32().value_or(0.0f) : 0.0f;
		ve.run_once = inst->get("RunOnce") && inst->get("RunOnce")->as_bool().value_or(false);
		impl->voice_entries.push_back(std::move(ve));
	}
	if (p_level_root != nullptr) {
		for (const core::EbxInstance &asset : p_db.follow_all(p_level_root->data(), "VoiceOverLogic")) {
			const std::optional<std::string_view> name = p_db.name_of(asset.partition().guid());
			if (!name) {
				++impl->stats.voice_asset_failures;
				continue;
			}
			core::Result<core::audio::VoAsset> read = core::audio::read_vo_logic_asset(p_db, *name);
			if (!read) {
				++impl->stats.voice_asset_failures;
				continue;
			}
			impl->assets.push_back(std::move(*read));
		}
		core::Result<core::audio::VoSystem> sys = core::audio::read_vo_system(p_db);
		if (sys) {
			impl->system = std::move(*sys);
		}
	}
	// STAND-IN: the global default-event context value is -1 because openBF3 has no audio context source for it.
	// Settle: a note on the global default-event value.
	impl->stats.sound_entities = impl->sound_entries.size();
	impl->stats.voice_entities = impl->voice_entries.size();
	impl->stats.voice_assets = impl->assets.size();
	impl->stats.voice_events = 0;
	for (const core::audio::VoAsset &a : impl->assets) {
		impl->stats.voice_events += a.events.size();
	}
	std::vector<std::pair<uint32_t, int32_t>> ports;
	const auto add_ports = [&](std::span<const gp::LogicEdge> p_edges) {
		for (const gp::LogicEdge &e : p_edges) {
			if (e.target != gp::kNoLogicIndex && node_has_type.contains(e.target)) {
				ports.emplace_back(e.target, e.target_port);
			}
		}
	};
	add_ports(p_graph.event_edges());
	add_ports(p_graph.networked_edges());
	for (const gp::LogicEntry &e : p_graph.entries()) {
		if (node_has_type.contains(e.target)) {
			ports.emplace_back(e.target, e.target_port);
		}
	}
	std::sort(ports.begin(), ports.end());
	ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
	impl->ports = std::move(ports);
	impl->init_entities();
	return LogicAudio(std::move(impl));
}

void LogicAudio::restart() {
	impl_->sound.reset();
	impl_->queued_events.clear();
	impl_->current_runtime = nullptr;
	impl_->init_entities();
	impl_->sound.raise = [this](uint32_t p_node, int32_t p_port) { impl_->raise_current(p_node, p_port); };
	impl_->voice.raise = [this](uint32_t p_node, int32_t p_port) { impl_->raise_current(p_node, p_port); };
}

void LogicAudio::set_sound_audio(SoundEntityAudioSystem *p_audio) {
	if (impl_->audio == p_audio) {
		return;
	}
	impl_->audio = p_audio;
	impl_->sound.init(impl_->sound_entries, p_audio);
	impl_->sound.raise = [this](uint32_t p_node, int32_t p_port) { impl_->raise_current(p_node, p_port); };
	impl_->pending_start = p_audio != nullptr;
}

void LogicAudio::set_voice_playback(VoiceOverPlayback *p_playback) {
	if (impl_->playback == p_playback) {
		return;
	}
	impl_->playback = p_playback;
	impl_->manager.init(impl_->system, impl_->assets, p_playback);
	impl_->voice.init(impl_->voice_entries, &impl_->manager);
	impl_->voice.raise = [this](uint32_t p_node, int32_t p_port) { impl_->raise_current(p_node, p_port); };
}

std::vector<std::pair<uint32_t, int32_t>> LogicAudio::watch_ports() const {
	return impl_->ports;
}

bool LogicAudio::owns_node(uint32_t p_node) const {
	return impl_->is_sound.contains(p_node) || impl_->is_voice.contains(p_node);
}

void LogicAudio::event(uint32_t p_node, int32_t p_port, sim::Tick p_tick, lg::LogicContext p_context) {
	(void)p_tick;
	if (impl_->queued_events.size() < 4096) {
		impl_->queued_events.push_back(Impl::QueuedEvent{ p_node, p_port, p_context });
	}
}

void LogicAudio::tick(float p_dt, lg::LogicRuntime *p_runtime) {
	impl_->current_runtime = p_runtime;
	if (impl_->pending_start) {
		impl_->pending_start = false;
		impl_->sound.start();
	}
	const std::vector<Impl::QueuedEvent> events = std::exchange(impl_->queued_events, {});
	for (const Impl::QueuedEvent &q : events) {
		if (impl_->is_sound.contains(q.node)) {
			impl_->sound.event(q.node, static_cast<uint32_t>(q.port));
		} else if (impl_->is_voice.contains(q.node)) {
			// INFERRED: the incoming logic event's object payload is the local player's soldier, labelled Soldier and
			// US/RU from LogicContext.team (1 US, 2 RU). Settle: logic event object values (notes R22-SS-vo Rule 1.2).
			VoiceOverContext &ctx = impl_->manager.context();
			ctx.team_id = int(q.context.team);
			ctx.faction_id = int(q.context.team);
			if (ctx.local_player_object < 0) {
				VoObject o;
				o.kind = "Person";
				o.source = 0;
				ctx.local_player_object = ctx.add_object(std::move(o));
			}
			VoObject &obj = ctx.objects[size_t(ctx.local_player_object)];
			obj.labels = { "Soldier" };
			if (q.context.team == 1) {
				obj.labels.push_back("US");
			} else if (q.context.team == 2) {
				obj.labels.push_back("RU");
			}
			VoValue team;
			team.type = ca::VoValueType::Int;
			team.i = q.context.team;
			obj.fields["TeamId"] = team;
			obj.fields["FactionId"] = team;
			VoValue ov;
			ov.type = ca::VoValueType::Object;
			ov.object = ctx.local_player_object;
			VoEventParams objects;
			objects.values["Soldier"] = ov;
			objects.values["EventPlayer"] = ov;
			impl_->voice.event(q.node, static_cast<uint32_t>(q.port), &objects);
		}
	}
	if (p_runtime != nullptr) {
		for (const auto &[node, source] : impl_->transform_source) {
			const std::optional<gp::LogicValue> v = p_runtime->output(source.first, source.second);
			if (v && v->kind == gp::LogicValue::Kind::Transform) {
				impl_->sound.set_transform(node, v->m);
			}
		}
	}
	impl_->sound.tick(p_dt);
	impl_->manager.update(p_dt);
	impl_->voice.tick(p_dt);
	impl_->current_runtime = nullptr;
}

const LogicAudioStats &LogicAudio::stats() const {
	return impl_->stats;
}

SoundEntityRuntime &LogicAudio::sound_entities() {
	return impl_->sound;
}

const SoundEntityRuntime &LogicAudio::sound_entities() const {
	return impl_->sound;
}

VoiceOverManager &LogicAudio::voice_manager() {
	return impl_->manager;
}

const VoiceOverManager &LogicAudio::voice_manager() const {
	return impl_->manager;
}

VoiceOverEventRuntime &LogicAudio::voice_entities() {
	return impl_->voice;
}

const VoiceOverEventRuntime &LogicAudio::voice_entities() const {
	return impl_->voice;
}

const std::vector<SoundEntityRuntime::Entry> &LogicAudio::sound_entries() const {
	return impl_->sound_entries;
}

}
