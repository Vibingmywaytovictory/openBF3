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

void append_labels(std::vector<std::string> &r_out, const std::vector<std::string> &p_labels) {
	for (const std::string &label : p_labels) {
		if (!label.empty() && std::find(r_out.begin(), r_out.end(), label) == r_out.end()) {
			r_out.push_back(label);
		}
	}
}

std::vector<std::string> intersect_labels(const std::vector<std::string> &p_a, const std::vector<std::string> &p_b) {
	std::vector<std::string> out;
	for (const std::string &label : p_a) {
		if (std::find(p_b.begin(), p_b.end(), label) != p_b.end()) {
			out.push_back(label);
		}
	}
	return out;
}

std::vector<std::string> team_faction_labels(const core::EbxResolver &p_db, int p_team) {
	if (p_team != 1 && p_team != 2) {
		return {};
	}
	const std::string prefix = p_team == 1 ? "gameplay/kits/us" : "gameplay/kits/ru";
	std::vector<std::string> common;
	bool first = true;
	for (const char *role : { "assault", "engineer", "support", "recon" }) {
		const std::vector<std::string> labels = core::audio::read_partition_voice_over_labels(p_db, prefix + role);
		if (first) {
			common = labels;
			first = false;
		} else {
			common = intersect_labels(common, labels);
		}
	}
	return common;
}

std::string remap_kit_asset(std::string_view p_asset, int p_team) {
	const size_t slash = p_asset.rfind('/');
	const std::string_view tail = slash == std::string_view::npos ? p_asset : p_asset.substr(slash + 1);
	if (tail.size() <= 2 || (tail.rfind("us", 0) != 0 && tail.rfind("ru", 0) != 0)) {
		return std::string();
	}
	return std::string("gameplay/kits/") + (p_team == 1 ? "us" : "ru") + std::string(tail.substr(2));
}

VoActorState resolve_actor_state(const core::EbxResolver *p_db, const VoActor &p_actor, int p_team) {
	VoActorState out;
	out.team = p_actor.team != 0 ? p_actor.team : p_team;
	out.faction = p_actor.faction != 0 ? p_actor.faction : out.team;
	if (p_db != nullptr) {
		const std::string soldier = p_actor.soldier_asset.empty() ? std::string("characters/soldiers/mpsoldier") : p_actor.soldier_asset;
		const std::vector<std::string> kit_labels = core::audio::read_partition_voice_over_labels(*p_db, p_actor.kit_asset);
		out.labels = core::audio::read_soldier_voice_over_labels(*p_db, soldier, p_actor.spawn_template_asset, p_actor.kit_asset);
		if (kit_labels.empty()) {
			append_labels(out.labels, team_faction_labels(*p_db, out.team));
		}
		out.weapon_labels = core::audio::read_partition_voice_over_labels(*p_db, p_actor.weapon_asset);
		out.vehicle_labels = core::audio::read_partition_voice_over_labels(*p_db, p_actor.vehicle_asset);
	}
	if (out.labels.empty()) {
		// STAND-IN: when the level data lacks the soldier and kit partitions, labels fall back to the retail MP note
		// values. Settle: the mounted soldier/kit partitions on every level.
		out.labels.push_back("Soldier");
		if (out.team == 1) {
			out.labels.push_back("US");
		} else if (out.team == 2) {
			out.labels.push_back("RU");
		}
	}
	out.has_position = p_actor.has_position;
	out.position = p_actor.position;
	out.has_weapon = !p_actor.weapon_asset.empty() || p_actor.has_ammo;
	out.has_ammo = p_actor.has_ammo;
	out.ammo = p_actor.ammo;
	out.has_vehicle = !p_actor.vehicle_asset.empty();
	out.has_squad = p_actor.has_squad;
	out.squad = p_actor.squad;
	out.squad_leader = p_actor.squad_leader;
	out.has_health = p_actor.has_health;
	out.health = p_actor.health;
	return out;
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
	std::unordered_map<uint32_t, uint32_t> voice_event_hash;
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
	const core::EbxResolver *db = nullptr;
	VoActor local_actor;
	VoActor speaker_actor;
	VoActor cached_local;
	bool has_local_actor = false;
	bool has_speaker_actor = false;
	bool local_state_ready = false;
	VoActorState local_state;
	uint8_t fallback_team = 0;
	std::map<std::pair<int32_t, uint8_t>, int> speakers;

	void init_entities() {
		sound.init(sound_entries, audio);
		sound.raise = [this](uint32_t p_node, int32_t p_port) { raise_current(p_node, p_port); };
		manager.init(system, assets, playback);
		speakers.clear();
		voice_event_hash.clear();
		for (const VoiceOverEntityEntry &e : voice_entries) {
			voice_event_hash[e.node] = e.event_hash;
		}
		local_state_ready = false;
		apply_local(fallback_team);
		voice.init(voice_entries, &manager);
		voice.raise = [this](uint32_t p_node, int32_t p_port) { raise_current(p_node, p_port); };
		pending_start = audio != nullptr;
	}

	void apply_local(int p_event_team) {
		if (p_event_team != 0 && local_actor.team == 0) {
			fallback_team = static_cast<uint8_t>(p_event_team);
		}
		const int team = local_actor.team != 0 ? local_actor.team : int(fallback_team);
		const bool same_labels = local_state_ready && local_state.team == team && cached_local.team == local_actor.team &&
				cached_local.faction == local_actor.faction && cached_local.soldier_asset == local_actor.soldier_asset &&
				cached_local.spawn_template_asset == local_actor.spawn_template_asset && cached_local.kit_asset == local_actor.kit_asset;
		const bool same_weapons = local_state_ready && cached_local.weapon_asset == local_actor.weapon_asset;
		const bool same_vehicles = local_state_ready && cached_local.vehicle_asset == local_actor.vehicle_asset;
		if (!same_labels) {
			local_state = resolve_actor_state(db, local_actor, team);
			cached_local = local_actor;
		} else {
			if (!same_weapons) {
				local_state.weapon_labels = db != nullptr ? core::audio::read_partition_voice_over_labels(*db, local_actor.weapon_asset)
														  : std::vector<std::string>{};
			}
			if (!same_vehicles) {
				local_state.vehicle_labels = db != nullptr ? core::audio::read_partition_voice_over_labels(*db, local_actor.vehicle_asset)
														   : std::vector<std::string>{};
			}
			cached_local = local_actor;
			local_state.has_position = local_actor.has_position;
			local_state.position = local_actor.position;
			local_state.has_weapon = !local_actor.weapon_asset.empty() || local_actor.has_ammo;
			local_state.has_ammo = local_actor.has_ammo;
			local_state.ammo = local_actor.ammo;
			local_state.has_vehicle = !local_actor.vehicle_asset.empty();
			local_state.has_squad = local_actor.has_squad;
			local_state.squad = local_actor.squad;
			local_state.squad_leader = local_actor.squad_leader;
			local_state.has_health = local_actor.has_health;
			local_state.health = local_actor.health;
		}
		local_state_ready = true;
		VoiceOverContext &ctx = manager.context();
		ctx.local_player_object = ctx.set_actor(ctx.local_player_object, local_state);
		ctx.team_id = local_state.team;
		ctx.faction_id = local_state.faction;
	}

	int apply_speaker(const lg::LogicContext &p_ctx) {
		VoiceOverContext &ctx = manager.context();
		const int local_team = local_actor.team != 0 ? local_actor.team : int(fallback_team);
		// INFERRED: a logic event whose player slot equals the local actor's slot is the local player's own event, so
		// its speaker is the local player object. Settle: the logic event object payload identity.
		if (!has_speaker_actor && local_actor.slot >= 0 && p_ctx.player >= 0 && p_ctx.player == local_actor.slot) {
			return ctx.local_player_object;
		}
		VoActor spec = has_speaker_actor ? speaker_actor : local_actor;
		const int event_team = int(p_ctx.team);
		if (has_speaker_actor) {
			if (spec.team == 0) {
				spec.team = event_team != 0 ? event_team : local_team;
			}
			if (spec.faction == 0) {
				spec.faction = spec.team;
			}
		} else {
			if (event_team != 0) {
				if (local_actor.team != 0 && event_team != local_actor.team) {
					const std::string remapped = remap_kit_asset(spec.kit_asset, event_team);
					if (!remapped.empty()) {
						spec.kit_asset = remapped;
					}
				}
				spec.team = event_team;
				spec.faction = event_team;
			} else if (spec.team == 0) {
				spec.team = local_team;
				if (spec.faction == 0) {
					spec.faction = spec.team;
				}
			}
		}
		const std::pair<int32_t, uint8_t> key{ p_ctx.player, static_cast<uint8_t>(spec.team) };
		int id = -1;
		const auto found = speakers.find(key);
		if (found != speakers.end()) {
			id = found->second;
		}
		const VoActorState state = resolve_actor_state(db, spec, spec.team);
		const bool created = id < 0;
		id = ctx.set_actor(id, state);
		if (created) {
			speakers[key] = id;
		}
		return id;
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
	impl->db = &p_db;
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
	impl_->fallback_team = 0;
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
	impl_->speakers.clear();
	impl_->local_state_ready = false;
	impl_->apply_local(impl_->fallback_team);
	impl_->voice.init(impl_->voice_entries, &impl_->manager);
	impl_->voice.raise = [this](uint32_t p_node, int32_t p_port) { impl_->raise_current(p_node, p_port); };
}

void LogicAudio::set_local_actor(const VoActor &p_actor) {
	impl_->local_actor = p_actor;
	impl_->has_local_actor = true;
	if (impl_->db != nullptr) {
		impl_->apply_local(impl_->fallback_team);
	}
}

void LogicAudio::set_speaker_actor(const VoActor &p_actor) {
	impl_->speaker_actor = p_actor;
	impl_->has_speaker_actor = true;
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
	if (impl_->db != nullptr) {
		impl_->apply_local(impl_->fallback_team);
	}
	if (impl_->pending_start) {
		impl_->pending_start = false;
		impl_->sound.start();
	}
	const std::vector<Impl::QueuedEvent> events = std::exchange(impl_->queued_events, {});
	for (const Impl::QueuedEvent &q : events) {
		if (impl_->is_sound.contains(q.node)) {
			impl_->sound.event(q.node, static_cast<uint32_t>(q.port));
		} else if (impl_->is_voice.contains(q.node)) {
			if (impl_->local_actor.team == 0) {
				impl_->fallback_team = q.context.team;
			}
			impl_->apply_local(impl_->fallback_team);
			const int speaker = impl_->apply_speaker(q.context);
			VoValue ov;
			ov.type = ca::VoValueType::Object;
			ov.object = speaker;
			VoEventParams objects;
			uint32_t event_hash = 0;
			const auto hash_it = impl_->voice_event_hash.find(q.node);
			if (hash_it != impl_->voice_event_hash.end()) {
				event_hash = hash_it->second;
			}
			const ca::VoEventDef *def = impl_->manager.find_event(event_hash);
			if (def != nullptr) {
				for (const ca::VoNamedValue &param : def->parameters) {
					if (param.type == ca::VoValueType::Object) {
						objects.values[param.name] = ov;
					}
				}
			} else {
				// INFERRED: without the event definition, object parameters are bound by the common payload names.
				// Settle: the VoEvent parameter table for missing event defs.
				for (const char *name : { "Soldier", "EventPlayer", "ExtraEventPlayer", "Sender", "Inflictor", "Victim" }) {
					objects.values[name] = ov;
				}
			}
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
