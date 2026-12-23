#include "test_support.h"

#include "bf3/core/audio/sound_entity.h"
#include "bf3/core/audio/vo_logic.h"
#include "bf3/core/gameplay/logic_graph.h"
#include "bf3/core/gameplay/logic_types.h"
#include "bf3/core/gameplay/logic_world.h"
#include "bf3/core/level/level.h"
#include "bf3/host/logic_audio.h"
#include "bf3/host/ui_flow_session.h"
#include "bf3/host/logic_screen_effects.h"
#include "bf3/host/sound_entity_logic.h"
#include "bf3/host/voice_over_logic.h"
#include "bf3/sim/logic/logic_runtime.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/client_audio/game_audio_frame.h"
#include "bf3/client_audio/logic_sound_audio.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace bf3;
namespace ba = bf3::audio;
namespace ca = bf3::core::audio;
namespace host_ns = bf3::host;

namespace {

uint32_t port_hash(std::string_view p_name) {
	uint32_t h = 5381;
	for (const char c : p_name) {
		h = (h * 33u) ^ static_cast<uint8_t>(c);
	}
	return h;
}

std::array<float, 12> transform_at(float p_x, float p_y, float p_z) {
	std::array<float, 12> m{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
	m[9] = p_x;
	m[10] = p_y;
	m[11] = p_z;
	return m;
}

ca::SoundEntityAsset make_sound_asset(std::string_view p_name, uint32_t p_start, uint32_t p_stop, bool p_looping = false) {
	ca::SoundEntityAsset a;
	a.valid = true;
	a.is_patch = true;
	a.patch.name = std::string(p_name);
	a.patch.default_start_event = p_start;
	a.patch.default_stop_event = p_stop;
	a.patch.looping = p_looping;
	return a;
}

struct FakeBackend final : host_ns::SoundEntityBackend {
	uint32_t id = 0;
	bool active = true;
	bool released = false;
	uint32_t default_event = 0xffffffffu;
	bool reset_called = false;
	bool reset_arg = false;
	bool last_play_state = true;
	int play_state_calls = 0;
	std::vector<uint32_t> posted;
	std::vector<host_ns::SoundEntityUpdate> updates;
	std::vector<uint32_t> element_events;
	int *released_counter = nullptr;

	bool process_event(uint32_t p_hash) override {
		posted.push_back(p_hash);
		return p_hash == 0x4242u;
	}
	bool is_active() const override { return active; }
	void set_default_event(uint32_t p_hash) override { default_event = p_hash; }
	void reset_play_state(bool p_arg) override {
		reset_called = true;
		reset_arg = p_arg;
		active = !p_arg;
	}
	void set_play_state(bool p_active) override {
		last_play_state = p_active;
		++play_state_calls;
		active = p_active;
	}
	void update(const host_ns::SoundEntityUpdate &p_update) override { updates.push_back(p_update); }
	void release() override {
		released = true;
		active = false;
		if (released_counter != nullptr) {
			++*released_counter;
		}
	}
	std::vector<uint32_t> take_events() override { return std::exchange(element_events, {}); }
};

struct FakeSoundSystem final : host_ns::SoundEntityAudioSystem {
	bool avail = true;
	bool create_ok = true;
	bool with_backend = false;
	int created = 0;
	int failed = 0;
	int released = 0;
	std::vector<std::unique_ptr<FakeBackend>> owned;
	std::vector<FakeBackend *> backends;
	ca::SoundEntityAsset last_asset;

	bool available() const override { return avail; }
	host_ns::SoundEntityBackendResult make_backend(const ca::SoundEntityAsset &p_asset, const host_ns::SoundEntityUpdate &) override {
		last_asset = p_asset;
		host_ns::SoundEntityBackendResult out;
		if (!create_ok) {
			++failed;
			return out;
		}
		++created;
		out.created = true;
		if (with_backend) {
			auto b = std::make_unique<FakeBackend>();
			b->id = static_cast<uint32_t>(created);
			b->released_counter = &released;
			backends.push_back(b.get());
			out.backend = std::move(b);
		}
		return out;
	}
};

ca::SoundEntityAsset asset_with(std::string_view p_name, uint32_t p_start, uint32_t p_stop) {
	return make_sound_asset(p_name, p_start, p_stop);
}

std::vector<ca::VoEventDef> one_event(std::string_view p_name) {
	ca::VoEventDef e;
	e.name = std::string(p_name);
	e.name_hash = port_hash(p_name);
	return { e };
}

int add_dialog(ca::VoAsset &r_a, const std::string &p_patch, const std::string &p_wave, float p_offset = 0.0f,
		const std::string &p_queue_group = std::string()) {
	ca::VoDialogGroup g;
	g.patch = p_patch;
	g.patch_info.name = p_patch;
	ca::VoDialogTrack t;
	t.has_queue_group = !p_queue_group.empty();
	t.queue_group = p_queue_group;
	ca::VoDialogClip c;
	c.offset = p_offset;
	c.sequence_index = 0;
	ca::VoDialogTake take;
	take.wave = p_wave;
	take.wave_partition = core::Guid{};
	c.takes.push_back(take);
	t.clips.push_back(c);
	g.tracks.push_back(t);
	r_a.dialogs.push_back(std::move(g));
	return static_cast<int>(r_a.dialogs.size() - 1);
}

ca::VoNode make_conversation(int p_dialog, int p_priority = 0, double p_relevancy = 10.0,
		ca::VoInterruptMode p_interrupt = ca::VoInterruptMode::Disallow, ca::VoQueueMode p_queue = ca::VoQueueMode::Always,
		const std::string &p_interval = std::string()) {
	ca::VoNode n;
	n.kind = ca::VoNodeKind::Conversation;
	n.priority = p_priority;
	n.relevancy = p_relevancy;
	n.interrupt_mode = p_interrupt;
	n.queue_mode = p_queue;
	n.interval = p_interval;
	n.probability = 100.0;
	n.condition_mode = ca::VoConditionMode::All;
	n.flow_mode = ca::VoFlowMode::All;
	if (p_dialog >= 0) {
		n.groups.push_back(p_dialog);
	}
	return n;
}

ca::VoSystem make_system() {
	ca::VoSystem s;
	s.default_positioned = "Positioned";
	s.default_unpositioned = "Unpositioned";
	s.queue_groups.push_back(ca::VoQueueGroup{ "Positioned", 0, ca::VoQueuePolyphonyMode::Sources });
	s.queue_groups.push_back(ca::VoQueueGroup{ "Unpositioned", 0, ca::VoQueuePolyphonyMode::Conversations });
	s.queue_groups.push_back(ca::VoQueueGroup{ "GameMode", 1, ca::VoQueuePolyphonyMode::Conversations });
	s.queue_groups.push_back(ca::VoQueueGroup{ "Self", 1, ca::VoQueuePolyphonyMode::Conversations });
	s.queue_groups.push_back(ca::VoQueueGroup{ "RadioChatter", 1, ca::VoQueuePolyphonyMode::Conversations });
	return s;
}

ca::VoAsset line_asset(std::string_view p_event, const std::string &p_patch = "sound/vo/vo_talk_mp",
		const std::string &p_wave = "wave_line", const std::string &p_queue = std::string(), float p_offset = 0.0f,
		ca::VoInterruptMode p_interrupt = ca::VoInterruptMode::Disallow, ca::VoQueueMode p_queue_mode = ca::VoQueueMode::Always,
		int p_priority = 0, double p_relevancy = 10.0) {
	ca::VoAsset a;
	a.name = "synthetic/" + std::string(p_event);
	a.events = one_event(p_event);
	const int dialog = add_dialog(a, p_patch, p_wave, p_offset, p_queue);
	ca::VoNode ev;
	ev.kind = ca::VoNodeKind::Event;
	ev.event = 0;
	ev.rel_true = { 1 };
	a.nodes.push_back(ev);
	a.nodes.push_back(make_conversation(dialog, p_priority, p_relevancy, p_interrupt, p_queue_mode));
	ca::VoAsset::Flow f;
	f.name = std::string(p_event);
	f.roots = { 0 };
	a.flows.push_back(f);
	return a;
}

struct FakeVoPlayback final : host_ns::VoiceOverPlayback {
	uint64_t next = 1;
	std::vector<host_ns::VoPlaybackRequest> starts;
	std::vector<uint64_t> released;
	std::map<uint64_t, bool> active;
	std::map<uint64_t, uint32_t> values;
	uint64_t start(const host_ns::VoPlaybackRequest &p_request) override {
		const uint64_t id = next++;
		starts.push_back(p_request);
		active[id] = true;
		return id;
	}
	host_ns::VoPlaybackState poll(uint64_t p_handle) override {
		host_ns::VoPlaybackState s;
		const auto it = active.find(p_handle);
		if (it == active.end() || !it->second) {
			return s;
		}
		s.present = true;
		s.state = 3;
		s.value_hash = values[p_handle];
		values[p_handle] = 0;
		return s;
	}
	void release(uint64_t p_handle) override {
		released.push_back(p_handle);
		active.erase(p_handle);
	}
	void finish(uint64_t p_handle) { active[p_handle] = false; }
	void finish_all() {
		for (auto &kv : active) {
			kv.second = false;
		}
	}
};

struct VoRig {
	ca::VoSystem system = make_system();
	std::vector<ca::VoAsset> assets;
	FakeVoPlayback playback;
	host_ns::VoiceOverManager manager;
	std::vector<host_ns::VoiceOverEntityEntry> entries;
	host_ns::VoiceOverEventRuntime entities;
	std::vector<std::pair<uint32_t, int32_t>> outputs;

	void build() {
		manager.init(system, assets, &playback);
		entities.init(entries, &manager);
		entities.raise = [this](uint32_t p_node, int32_t p_port) { outputs.emplace_back(p_node, p_port); };
	}
	void step(float p_dt) {
		manager.update(p_dt);
		entities.tick(p_dt);
	}
	bool has_output(uint32_t p_node, int32_t p_port) const {
		return std::find(outputs.begin(), outputs.end(), std::make_pair(p_node, p_port)) != outputs.end();
	}
	size_t count_output(uint32_t p_node, int32_t p_port) const {
		size_t n = 0;
		for (const auto &o : outputs) {
			if (o.first == p_node && o.second == p_port) {
				++n;
			}
		}
		return n;
	}
};

host_ns::VoiceOverEntityEntry vo_entry(uint32_t p_node, uint32_t p_event_hash, float p_trigger = 0.0f, float p_finished = 0.0f,
		bool p_run_once = false) {
	host_ns::VoiceOverEntityEntry e;
	e.node = p_node;
	e.event_hash = p_event_hash;
	e.trigger_delay = p_trigger;
	e.finished_delay = p_finished;
	e.run_once = p_run_once;
	return e;
}

void add_interval_condition(ca::VoAsset &r_a, int p_conversation, const std::string &p_interval, float p_threshold) {
	ca::VoNode constant;
	constant.kind = ca::VoNodeKind::Constant;
	constant.value_type = ca::VoValueType::Float;
	constant.float_value = p_threshold;
	const int const_idx = static_cast<int>(r_a.nodes.size());
	r_a.nodes.push_back(constant);
	ca::VoNode interval;
	interval.kind = ca::VoNodeKind::Interval;
	interval.interval = p_interval;
	interval.threshold.node = const_idx;
	interval.threshold.role = ca::VoOutputRole::Primary;
	const int interval_idx = static_cast<int>(r_a.nodes.size());
	r_a.nodes.push_back(interval);
	ca::VoValueConn c;
	c.node = interval_idx;
	c.role = ca::VoOutputRole::True;
	r_a.nodes[static_cast<size_t>(p_conversation)].conditions.push_back(c);
	r_a.nodes[static_cast<size_t>(p_conversation)].interval = p_interval;
}

}

TEST_SUITE("audio-entities-unit") {
	TEST_CASE("handle front-end: start/stop names, active without backend, default event and reset") {
		const ca::SoundEntityAsset asset = make_sound_asset("sound/test", 0x1111u, 0x2222u);
		host_ns::SoundEntityHandle h(asset, nullptr);
		CHECK(h.looping() == false);
		CHECK(h.start_event() == 0x1111u);
		CHECK(h.stop_event() == 0x2222u);
		CHECK(h.is_active());
		CHECK_FALSE(h.has_backend());
		CHECK_FALSE(h.process_event(0x3333u));
		CHECK(h.start_pending() == false);
		CHECK(h.inactive() == false);
		CHECK(h.process_event(0x1111u));
		CHECK(h.start_pending());
		CHECK(h.inactive() == false);
		CHECK(h.is_active());
		CHECK(h.process_event(0x2222u));
		CHECK_FALSE(h.start_pending());
		CHECK(h.inactive());
		CHECK_FALSE(h.is_active());
		CHECK(h.process_event(0x1111u));
		CHECK(h.start_pending());
		CHECK_FALSE(h.inactive());
		CHECK(h.is_active());
		h.set_default_event(0x7777u);
		CHECK(h.default_event() == 0x7777u);
		h.reset_play_state(false);
		CHECK(h.start_pending());
		CHECK_FALSE(h.inactive());
		h.reset_play_state(true);
		CHECK_FALSE(h.start_pending());
		CHECK(h.inactive());
		CHECK_FALSE(h.is_active());
	}

	TEST_CASE("handle front-end forwards other hashes to the backend and follows its play state") {
		const ca::SoundEntityAsset asset = make_sound_asset("sound/test", 0x1111u, 0x2222u);
		auto backend = std::make_unique<FakeBackend>();
		FakeBackend *raw = backend.get();
		host_ns::SoundEntityHandle h(asset, std::move(backend));
		CHECK(h.has_backend());
		CHECK(h.is_active());
		CHECK(h.process_event(0x4242u));
		CHECK(raw->posted == std::vector<uint32_t>{ 0x4242u });
		CHECK_FALSE(h.process_event(0x9999u));
		raw->active = false;
		CHECK_FALSE(h.is_active());
		h.set_default_event(0x8888u);
		CHECK(raw->default_event == 0x8888u);
		h.reset_play_state(true);
		CHECK(raw->reset_called);
		CHECK(raw->reset_arg);
		CHECK_FALSE(h.is_active());
		CHECK(h.process_event(0x1111u));
		CHECK(h.start_pending());
		CHECK(raw->last_play_state);
		CHECK(raw->active);
		CHECK_FALSE(h.is_active());
		h.reset_play_state(false);
		CHECK_FALSE(h.inactive());
		CHECK(h.is_active());
		CHECK(h.process_event(0x2222u));
		CHECK_FALSE(raw->last_play_state);
		CHECK_FALSE(raw->active);
		CHECK_FALSE(h.is_active());
	}

	TEST_CASE("PlayOnCreation creates a handle and raises active; creation failure raises active then aborted") {
		host_ns::SoundEntityRuntime rt;
		FakeSoundSystem sys;
		sys.with_backend = false;
		host_ns::SoundEntityRuntime::Entry e;
		e.node = 7;
		e.asset = make_sound_asset("sound/a", 0u, 0u);
		e.play_on_creation = true;
		std::vector<std::pair<uint32_t, int32_t>> out;
		rt.init({ e }, &sys);
		rt.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt.start();
		CHECK(rt.handle_exists(7));
		CHECK(sys.created == 1);
		REQUIRE(out.size() == 1);
		CHECK(out[0] == std::make_pair(7u, host_ns::kSoundEntityEventActive));
		CHECK(rt.handle_of(7)->is_active());

		out.clear();
		FakeSoundSystem failing;
		failing.create_ok = false;
		host_ns::SoundEntityRuntime rt2;
		rt2.init({ e }, &failing);
		rt2.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt2.start();
		CHECK_FALSE(rt2.handle_exists(7));
		REQUIRE(out.size() == 2);
		CHECK(out[0].second == host_ns::kSoundEntityEventActive);
		CHECK(out[1].second == host_ns::kSoundEntityEventAborted);
	}

	TEST_CASE("SoundEntityData event path: lazy handle, forwarded hash, active transition and failure pair") {
		host_ns::SoundEntityRuntime rt;
		FakeSoundSystem sys;
		sys.with_backend = true;
		host_ns::SoundEntityRuntime::Entry e;
		e.node = 3;
		e.asset = make_sound_asset("sound/b", 0u, 0u);
		std::vector<std::pair<uint32_t, int32_t>> out;
		rt.init({ e }, &sys);
		rt.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt.event(3, 0x0DC0EFA5u);
		CHECK(sys.created == 1);
		CHECK(rt.handle_exists(3));
		REQUIRE(out.size() == 1);
		CHECK(out[0].second == host_ns::kSoundEntityEventActive);
		REQUIRE(sys.backends.size() == 1);
		CHECK(sys.backends[0]->posted == std::vector<uint32_t>{ 0x0DC0EFA5u });
		rt.event(3, 0x0DC0EFA5u);
		CHECK(out.size() == 1);
		CHECK(sys.backends[0]->posted.size() == 2);

		out.clear();
		FakeSoundSystem failing;
		failing.create_ok = false;
		host_ns::SoundEntityRuntime rt2;
		rt2.init({ e }, &failing);
		rt2.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt2.event(3, 0x0DC0EFA5u);
		CHECK_FALSE(rt2.handle_exists(3));
		REQUIRE(out.size() == 2);
		CHECK(out[0].second == host_ns::kSoundEntityEventActive);
		CHECK(out[1].second == host_ns::kSoundEntityEventAborted);

		out.clear();
		FakeSoundSystem unavailable;
		unavailable.avail = false;
		host_ns::SoundEntityRuntime rt3;
		rt3.init({ e }, &unavailable);
		rt3.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt3.event(3, 0x0DC0EFA5u);
		CHECK_FALSE(rt3.handle_exists(3));
		CHECK(unavailable.created == 0);
		CHECK(out.empty());
	}

	TEST_CASE("DefaultStartEvent and DefaultStopEvent hashes drive the inactive mark and the active output") {
		host_ns::SoundEntityRuntime rt;
		FakeSoundSystem sys;
		host_ns::SoundEntityRuntime::Entry e;
		e.node = 5;
		e.asset = make_sound_asset("sound/ev", 0x1111u, 0x2222u);
		std::vector<std::pair<uint32_t, int32_t>> out;
		rt.init({ e }, &sys);
		rt.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt.event(5, 0x2222u);
		CHECK(rt.handle_exists(5));
		CHECK(out.empty());
		CHECK(rt.handle_of(5)->inactive());
		CHECK_FALSE(rt.handle_of(5)->start_pending());
		rt.event(5, 0x0DC0EFA5u);
		CHECK(out.empty());
		CHECK(rt.handle_of(5)->inactive());
		rt.event(5, 0x1111u);
		REQUIRE(out.size() == 1);
		CHECK(out[0].second == host_ns::kSoundEntityEventActive);
		CHECK(rt.handle_of(5)->start_pending());
		CHECK_FALSE(rt.handle_of(5)->inactive());
		rt.event(5, 0x1111u);
		CHECK(out.size() == 1);
		rt.event(5, 0x2222u);
		rt.event(5, 0x1111u);
		REQUIRE(out.size() == 2);
		CHECK(out[1].second == host_ns::kSoundEntityEventActive);
	}

	TEST_CASE("Buffer arms a 5 s timer that raises Buffered once and re-arms on a second Buffer") {
		host_ns::SoundEntityRuntime rt;
		FakeSoundSystem sys;
		host_ns::SoundEntityRuntime::Entry e;
		e.node = 9;
		e.asset = make_sound_asset("sound/buf", 0u, 0u);
		e.play_on_creation = true;
		std::vector<std::pair<uint32_t, int32_t>> out;
		rt.init({ e }, &sys);
		rt.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt.start();
		out.clear();
		rt.event(9, static_cast<uint32_t>(host_ns::kSoundEntityEventBuffer));
		CHECK(rt.timer_of(9) == doctest::Approx(5.0f));
		CHECK_FALSE(rt.buffered_flag_of(9));
		for (int i = 0; i < 4; ++i) {
			rt.tick(1.0f);
			CHECK(out.empty());
			CHECK_FALSE(rt.buffered_flag_of(9));
		}
		rt.tick(1.0f);
		REQUIRE(out.size() == 1);
		CHECK(out[0].second == host_ns::kSoundEntityEventBuffered);
		CHECK(rt.buffered_flag_of(9));
		CHECK(rt.timer_of(9) == doctest::Approx(0.0f));
		rt.tick(1.0f);
		CHECK(out.size() == 1);
		CHECK(rt.timer_of(9) == doctest::Approx(-1.0f));
		rt.tick(5.0f);
		CHECK(rt.timer_of(9) == doctest::Approx(-1.0f));
		CHECK(out.size() == 1);
		rt.event(9, static_cast<uint32_t>(host_ns::kSoundEntityEventBuffer));
		CHECK(rt.timer_of(9) == doctest::Approx(5.0f));
		CHECK_FALSE(rt.buffered_flag_of(9));
		for (int i = 0; i < 4; ++i) {
			rt.tick(1.0f);
		}
		CHECK(out.size() == 1);
		rt.tick(1.0f);
		REQUIRE(out.size() == 2);
		CHECK(out[1].second == host_ns::kSoundEntityEventBuffered);
		CHECK(rt.buffered_flag_of(9));
	}

	TEST_CASE("stop-name event with no backend goes inactive; next tick releases and raises aborted; later event recreates") {
		host_ns::SoundEntityRuntime rt;
		FakeSoundSystem sys;
		host_ns::SoundEntityRuntime::Entry e;
		e.node = 4;
		e.asset = make_sound_asset("sound/stop", 0x1111u, 0x2222u);
		std::vector<std::pair<uint32_t, int32_t>> out;
		rt.init({ e }, &sys);
		rt.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt.event(4, 0x1111u);
		out.clear();
		rt.event(4, 0x2222u);
		CHECK(rt.handle_exists(4));
		CHECK(rt.handle_of(4)->inactive());
		CHECK(out.empty());
		rt.tick(1.0f / 60.0f);
		CHECK_FALSE(rt.handle_exists(4));
		REQUIRE(out.size() == 1);
		CHECK(out[0].second == host_ns::kSoundEntityEventAborted);
		CHECK(sys.released == 0);
		out.clear();
		rt.event(4, 0x1111u);
		CHECK(sys.created == 2);
		REQUIRE(out.size() == 1);
		CHECK(out[0].second == host_ns::kSoundEntityEventActive);
	}

	TEST_CASE("tick pushes transform and velocity, forwards default-event changes and raises element events") {
		host_ns::SoundEntityRuntime rt;
		FakeSoundSystem sys;
		sys.with_backend = true;
		host_ns::SoundEntityRuntime::Entry e;
		e.node = 12;
		e.asset = make_sound_asset("sound/tick", 0u, 0u);
		e.transform = transform_at(1.0f, 2.0f, 3.0f);
		std::vector<std::pair<uint32_t, int32_t>> out;
		rt.init({ e }, &sys);
		rt.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt.event(12, 0x5555u);
		REQUIRE(sys.backends.size() == 1);
		FakeBackend *backend = sys.backends[0];
		backend->updates.clear();
		out.clear();
		rt.set_transform(12, transform_at(4.0f, 6.0f, 9.0f));
		rt.set_default_event_value(12, 77);
		backend->element_events = { static_cast<uint32_t>(host_ns::kSoundEntityEventBuffered), 0xABCu };
		rt.tick(0.5f);
		REQUIRE(backend->updates.size() == 1);
		CHECK(backend->updates[0].position.x == doctest::Approx(4.0f));
		CHECK(backend->updates[0].position.z == doctest::Approx(9.0f));
		CHECK(backend->updates[0].velocity.x == doctest::Approx(6.0f));
		CHECK(backend->updates[0].velocity.y == doctest::Approx(8.0f));
		CHECK(backend->updates[0].velocity.z == doctest::Approx(12.0f));
		CHECK(backend->updates[0].dt == doctest::Approx(0.5f));
		CHECK(backend->default_event == 77u);
		CHECK(rt.buffered_flag_of(12));
		REQUIRE(out.size() == 2);
		CHECK(out[0].second == host_ns::kSoundEntityEventBuffered);
		CHECK(out[1].second == 0xABCu);
		rt.set_default_event_value(12, -1);
		rt.tick(0.5f);
		CHECK(backend->default_event == 77u);
		CHECK(backend->updates.size() == 2);
	}

	TEST_CASE("inaudible pending entry is dropped when the handle goes inactive") {
		host_ns::SoundEntityRuntime rt;
		FakeSoundSystem sys;
		host_ns::SoundEntityRuntime::Entry e;
		e.node = 2;
		e.asset = make_sound_asset("sound/pending", 0x1111u, 0x2222u);
		e.play_on_creation = true;
		std::vector<std::pair<uint32_t, int32_t>> out;
		rt.init({ e }, &sys);
		rt.audible = [](uint32_t) { return false; };
		rt.raise = [&](uint32_t p_node, int32_t p_port) { out.emplace_back(p_node, p_port); };
		rt.start();
		CHECK(rt.pending_of(2));
		rt.event(2, 0x2222u);
		CHECK(rt.pending_of(2));
		rt.tick(1.0f / 60.0f);
		CHECK_FALSE(rt.pending_of(2));
		CHECK_FALSE(rt.handle_exists(2));
		CHECK(out.back().second == host_ns::kSoundEntityEventAborted);
	}
}

TEST_SUITE("audio-vo-unit") {
	TEST_CASE("VoiceOverEventEntityData: unbuffered trigger delay fires once, no Finished output") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(10, port_hash("Line"), 1.0f, 0.0f, false));
		rig.build();
		rig.entities.event(10, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.entities.active(10));
		CHECK(rig.playback.starts.empty());
		for (int i = 0; i < 29; ++i) {
			rig.step(1.0f / 30.0f);
		}
		CHECK(rig.playback.starts.empty());
		CHECK(rig.entities.active(10));
		rig.step(1.0f / 30.0f);
		CHECK(rig.playback.starts.size() == 1);
		CHECK(rig.playback.starts[0].patch == "sound/vo/vo_talk_mp");
		for (int i = 0; i < 10; ++i) {
			rig.step(1.0f / 30.0f);
		}
		CHECK(rig.playback.starts.size() == 1);
		CHECK(rig.outputs.empty());
		CHECK_FALSE(rig.entities.active(10));
	}

	TEST_CASE("VoiceOverEventEntityData: RunOnce ignores a second trigger") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(11, port_hash("Line"), 0.0f, 0.0f, true));
		rig.build();
		rig.entities.event(11, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.playback.starts.size() == 1);
		CHECK((rig.entities.state_bits(11) & 2u) != 0u);
		rig.entities.event(11, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.playback.starts.size() == 1);
		CHECK(rig.outputs.empty());
	}

	TEST_CASE("VoiceOverEventEntityData: Buffer holds, Trigger delay goes, playback finishes and Finished is raised") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(12, port_hash("Line"), 0.5f, 0.25f, false));
		rig.build();
		rig.entities.event(12, static_cast<uint32_t>(host_ns::kVoEventBuffer));
		CHECK((rig.entities.state_bits(12) & 4u) != 0u);
		CHECK(rig.entities.active(12));
		CHECK(rig.entities.playback_handle(12) != 0);
		CHECK(rig.playback.starts.empty());
		rig.entities.event(12, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.entities.trigger_delay_left(12) == doctest::Approx(0.5f));
		CHECK(rig.playback.starts.empty());
		for (int i = 0; i < 5; ++i) {
			rig.step(0.1f);
		}
		CHECK(rig.playback.starts.empty());
		CHECK((rig.entities.state_bits(12) & 4u) != 0u);
		rig.step(0.1f);
		CHECK((rig.entities.state_bits(12) & 4u) == 0u);
		CHECK(rig.playback.starts.size() == 1);
		CHECK(rig.entities.playback_handle(12) != 0);
		for (int i = 0; i < 3; ++i) {
			rig.step(0.1f);
		}
		CHECK(rig.outputs.empty());
		rig.playback.finish_all();
		rig.step(0.1f);
		CHECK(rig.entities.playback_handle(12) == 0);
		CHECK(rig.entities.active(12));
		CHECK(rig.outputs.empty());
		rig.step(0.1f);
		CHECK(rig.outputs.empty());
		rig.step(0.1f);
		REQUIRE(rig.count_output(12, host_ns::kVoEventFinished) == 1);
		CHECK(rig.count_output(12, host_ns::kVoEventCancelled) == 0);
		CHECK_FALSE(rig.entities.active(12));
	}

	TEST_CASE("VoiceOverEventEntityData: Cancel during a held event raises Cancelled instead of Finished") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(13, port_hash("Line"), 0.0f, 0.0f, false));
		rig.build();
		rig.entities.event(13, static_cast<uint32_t>(host_ns::kVoEventBuffer));
		rig.entities.event(13, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.playback.starts.size() == 1);
		rig.entities.event(13, static_cast<uint32_t>(host_ns::kVoEventCancel));
		CHECK((rig.entities.state_bits(13) & 8u) != 0u);
		CHECK(rig.entities.trigger_delay_left(13) == 0.0f);
		CHECK(rig.entities.finished_delay_left(13) == 0.0f);
		rig.step(0.1f);
		REQUIRE(rig.count_output(13, host_ns::kVoEventCancelled) == 1);
		CHECK(rig.count_output(13, host_ns::kVoEventFinished) == 0);
		CHECK_FALSE(rig.entities.active(13));
		CHECK((rig.entities.state_bits(13) & 12u) == 0u);
	}

	TEST_CASE("VoiceOverEventEntityData: buffered FinishedDelay expires before go with no output") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(14, port_hash("Line"), 0.0f, 0.5f, false));
		rig.build();
		rig.entities.event(14, static_cast<uint32_t>(host_ns::kVoEventBuffer));
		CHECK(rig.entities.active(14));
		CHECK(rig.playback.starts.empty());
		for (int i = 0; i < 3; ++i) {
			rig.step(0.125f);
			CHECK(rig.outputs.empty());
			CHECK(rig.entities.active(14));
		}
		rig.step(0.125f);
		CHECK(rig.outputs.empty());
		CHECK_FALSE(rig.entities.active(14));
		CHECK((rig.entities.state_bits(14) & 12u) == 0u);
		CHECK(rig.playback.starts.empty());
		CHECK(rig.manager.item_count() == 0);
		CHECK(rig.manager.record_count() == 0);
	}

	TEST_CASE("VoiceOverEventEntityData: Buffer then Trigger with TriggerDelay 0 goes at once") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(15, port_hash("Line"), 0.0f, 0.0f, false));
		rig.build();
		rig.entities.event(15, static_cast<uint32_t>(host_ns::kVoEventBuffer));
		rig.entities.event(15, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK((rig.entities.state_bits(15) & 4u) == 0u);
		CHECK(rig.playback.starts.size() == 1);
		rig.playback.finish_all();
		rig.step(0.1f);
		REQUIRE(rig.count_output(15, host_ns::kVoEventFinished) == 1);
	}

	TEST_CASE("VoiceOverEventEntityData: two entities on one event, the second is filtered by the interval condition") {
		ca::VoAsset asset = line_asset("Line");
		add_interval_condition(asset, 1, "Cooldown", 10.0f);
		VoRig rig;
		rig.assets.push_back(asset);
		rig.entries.push_back(vo_entry(21, port_hash("Line")));
		rig.entries.push_back(vo_entry(22, port_hash("Line")));
		rig.build();
		rig.manager.update(100.0);
		rig.entities.event(21, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.playback.starts.size() == 1);
		CHECK(rig.manager.interval_stamped("Cooldown"));
		rig.entities.event(22, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.playback.starts.size() == 1);
		rig.manager.update(10.0);
		rig.entities.event(22, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.playback.starts.size() == 1);
		rig.manager.update(0.01);
		rig.entities.event(22, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.playback.starts.size() == 2);
	}

	TEST_CASE("VoiceOverEventEntityData: Cancel while playing marks the record cancelled and stops the line") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(16, port_hash("Line")));
		rig.build();
		rig.entities.event(16, static_cast<uint32_t>(host_ns::kVoEventBuffer));
		rig.entities.event(16, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.playback.starts.size() == 1);
		rig.entities.event(16, static_cast<uint32_t>(host_ns::kVoEventCancel));
		CHECK(rig.playback.released.size() == 1);
		rig.step(0.1f);
		REQUIRE(rig.count_output(16, host_ns::kVoEventCancelled) == 1);
		CHECK(rig.count_output(16, host_ns::kVoEventFinished) == 0);
	}

	TEST_CASE("VO manager: Park-Miller generator rolls and deterministic probability branches") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		for (float prob : { 100.0f, 40.0f }) {
			ca::VoAsset a;
			a.name = "prob/" + std::to_string(prob);
			a.events = one_event(prob == 100.0f ? "Warm" : "Roll");
			const int d_yes = add_dialog(a, "sound/vo/vo_talk_mp", "yes");
			const int d_no = add_dialog(a, "sound/vo/vo_talk_self", "no");
			ca::VoNode ev;
			ev.kind = ca::VoNodeKind::Event;
			ev.event = 0;
			ev.rel_true = { 1 };
			a.nodes.push_back(ev);
			ca::VoNode container;
			container.kind = ca::VoNodeKind::Container;
			container.probability = prob;
			container.condition_mode = ca::VoConditionMode::All;
			container.rel_true = { 2 };
			container.rel_false = { 3 };
			a.nodes.push_back(container);
			a.nodes.push_back(make_conversation(d_yes));
			a.nodes.push_back(make_conversation(d_no));
			ca::VoAsset::Flow f;
			f.name = "Flow";
			f.roots = { 0 };
			a.flows.push_back(f);
			manager.init(sys, { a }, &playback);
			manager.submit_event(port_hash(prob == 100.0f ? "Warm" : "Roll"), {}, false);
		}
		REQUIRE(playback.starts.size() == 2);
		CHECK(playback.starts[0].wave == "yes");
		CHECK(playback.starts[1].wave == "no");

		FakeVoPlayback p2;
		host_ns::VoiceOverManager m2;
		ca::VoAsset b;
		b.name = "prob40";
		b.events = one_event("Roll40");
		const int dy = add_dialog(b, "sound/vo/vo_talk_mp", "yes");
		const int dn = add_dialog(b, "sound/vo/vo_talk_self", "no");
		ca::VoNode ev;
		ev.kind = ca::VoNodeKind::Event;
		ev.event = 0;
		ev.rel_true = { 1 };
		b.nodes.push_back(ev);
		ca::VoNode c;
		c.kind = ca::VoNodeKind::Container;
		c.probability = 40.0;
		c.condition_mode = ca::VoConditionMode::All;
		c.rel_true = { 2 };
		c.rel_false = { 3 };
		b.nodes.push_back(c);
		b.nodes.push_back(make_conversation(dy));
		b.nodes.push_back(make_conversation(dn));
		ca::VoAsset::Flow f;
		f.roots = { 0 };
		b.flows.push_back(f);
		m2.init(sys, { b }, &p2);
		m2.submit_event(b.events[0].name_hash, {}, false);
		REQUIRE(p2.starts.size() == 1);
		CHECK(p2.starts[0].wave == "no");
	}

	TEST_CASE("VO manager: FlowMode One draws one target index and records the interval time") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a;
		a.name = "one";
		a.events = one_event("Choose");
		const int d0 = add_dialog(a, "sound/vo/vo_talk_mp", "zero");
		const int d1 = add_dialog(a, "sound/vo/vo_talk_self", "one");
		const int d2 = add_dialog(a, "sound/vo/vo_radio_mp", "two");
		ca::VoNode ev;
		ev.kind = ca::VoNodeKind::Event;
		ev.event = 0;
		ev.flow_mode = ca::VoFlowMode::One;
		ev.rel_true = { 1, 2, 3 };
		a.nodes.push_back(ev);
		a.nodes.push_back(make_conversation(d0));
		a.nodes.push_back(make_conversation(d1));
		a.nodes.push_back(make_conversation(d2));
		ca::VoAsset::Flow f;
		f.roots = { 0 };
		a.flows.push_back(f);
		manager.init(sys, { a }, &playback);
		manager.submit_event(port_hash("Choose"), {}, false);
		REQUIRE(playback.starts.size() == 1);
		CHECK(playback.starts[0].wave == "one");
	}

	TEST_CASE("VO manager: label node Combined and Shared modes with wanted/unwanted count rules") {
		const auto run_label = [](const std::vector<std::vector<std::string>> &p_sources, const std::vector<std::string> &p_wanted,
									   const std::vector<std::string> &p_unwanted, ca::VoLabelCompareMode p_wmode,
									   ca::VoLabelCompareMode p_umode, ca::VoLabelSourceMode p_smode) {
			ca::VoSystem sys = make_system();
			FakeVoPlayback playback;
			host_ns::VoiceOverManager manager;
			ca::VoAsset a;
			a.name = "label";
			a.events = one_event("Check");
			const int d_yes = add_dialog(a, "sound/vo/vo_talk_mp", "yes");
			const int d_no = add_dialog(a, "sound/vo/vo_talk_self", "no");
			ca::VoNode ev;
			ev.kind = ca::VoNodeKind::Event;
			ev.event = 0;
			ev.rel_true = { 1 };
			a.nodes.push_back(ev);
			ca::VoNode conv = make_conversation(d_yes);
			conv.finished_rel = {};
			a.nodes.push_back(conv);
			ca::VoNode label;
			label.kind = ca::VoNodeKind::Label;
			label.source_mode = p_smode;
			label.wanted_labels = p_wanted;
			label.unwanted_labels = p_unwanted;
			label.wanted_mode = p_wmode;
			label.unwanted_mode = p_umode;
			for (size_t i = 0; i < p_sources.size(); ++i) {
				ca::VoNode var;
				var.kind = ca::VoNodeKind::Variable;
				var.field = "P" + std::to_string(i);
				var.value_type = ca::VoValueType::Object;
				const int vi = static_cast<int>(a.nodes.size());
				a.nodes.push_back(var);
				ca::VoValueConn c;
				c.node = vi;
				label.sources.push_back(c);
			}
			const int li = static_cast<int>(a.nodes.size());
			a.nodes.push_back(label);
			ca::VoValueConn cond;
			cond.node = li;
			cond.role = ca::VoOutputRole::True;
			a.nodes[1].conditions.push_back(cond);
			ca::VoAsset::Flow f;
			f.roots = { 0 };
			a.flows.push_back(f);
			manager.init(sys, { a }, &playback);
			host_ns::VoiceOverContext &ctx = manager.context();
			host_ns::VoEventParams params;
			for (size_t i = 0; i < p_sources.size(); ++i) {
				host_ns::VoObject obj;
				obj.labels = p_sources[i];
				host_ns::VoValue v;
				v.type = ca::VoValueType::Object;
				v.object = ctx.add_object(obj);
				params.values["P" + std::to_string(i)] = v;
			}
			manager.submit_event(port_hash("Check"), params, false);
			return !playback.starts.empty() && playback.starts[0].wave == "yes";
		};
		CHECK(run_label({ { "Soldier", "RU", "Assault" } }, { "RU" }, {}, ca::VoLabelCompareMode::One, ca::VoLabelCompareMode::Any,
				ca::VoLabelSourceMode::Combined));
		CHECK_FALSE(run_label({ { "Soldier", "US", "Assault" } }, { "RU" }, {}, ca::VoLabelCompareMode::One,
				ca::VoLabelCompareMode::Any, ca::VoLabelSourceMode::Combined));
		CHECK(run_label({ { "Soldier", "US", "Recon" } }, { "US", "Recon" }, {}, ca::VoLabelCompareMode::All,
				ca::VoLabelCompareMode::Any, ca::VoLabelSourceMode::Combined));
		CHECK_FALSE(run_label({ { "Soldier", "US", "Assault" } }, { "US", "Recon" }, {}, ca::VoLabelCompareMode::All,
				ca::VoLabelCompareMode::Any, ca::VoLabelSourceMode::Combined));
		CHECK(run_label({ { "Soldier", "RU", "Assault" }, { "Soldier", "US", "Assault" } }, { "Assault" }, {},
				ca::VoLabelCompareMode::Any, ca::VoLabelCompareMode::Any, ca::VoLabelSourceMode::Shared));
		CHECK_FALSE(run_label({ { "Soldier", "RU", "Assault" }, { "Soldier", "US", "Assault" } }, { "RU" }, {},
				ca::VoLabelCompareMode::Any, ca::VoLabelCompareMode::Any, ca::VoLabelSourceMode::Shared));
		CHECK_FALSE(run_label({ { "Soldier", "RU", "Assault" } }, {}, { "RU", "US" }, ca::VoLabelCompareMode::Any,
				ca::VoLabelCompareMode::One, ca::VoLabelSourceMode::Combined));
		CHECK(run_label({ { "Soldier", "RU", "Assault" } }, {}, {}, ca::VoLabelCompareMode::Any, ca::VoLabelCompareMode::Any,
				ca::VoLabelSourceMode::Combined));
	}

	TEST_CASE("VO manager: compare float equality threshold and vector all-four greater") {
		const auto compare = [](ca::VoCompareOp p_op, ca::VoValueType p_type, const std::array<float, 4> &p_a, float p_a_scalar,
									   const std::array<float, 4> &p_b, float p_b_scalar) {
			ca::VoSystem sys = make_system();
			FakeVoPlayback playback;
			host_ns::VoiceOverManager manager;
			ca::VoAsset a;
			a.name = "cmp";
			a.events = one_event("Cmp");
			const int dy = add_dialog(a, "sound/vo/vo_talk_mp", "yes");
			const int dn = add_dialog(a, "sound/vo/vo_talk_self", "no");
			ca::VoNode ev;
			ev.kind = ca::VoNodeKind::Event;
			ev.event = 0;
			ev.rel_true = { 1 };
			a.nodes.push_back(ev);
			ca::VoNode conv = make_conversation(dy);
			a.nodes.push_back(conv);
			ca::VoNode ca_node;
			ca_node.kind = ca::VoNodeKind::Constant;
			ca_node.value_type = p_type;
			ca_node.float_value = p_a_scalar;
			for (size_t k = 0; k < 4; ++k) {
				ca_node.vector_value[k] = p_a[k];
			}
			ca::VoNode cb_node = ca_node;
			cb_node.float_value = p_b_scalar;
			for (size_t k = 0; k < 4; ++k) {
				cb_node.vector_value[k] = p_b[k];
			}
			const int ai = static_cast<int>(a.nodes.size());
			a.nodes.push_back(ca_node);
			const int bi = static_cast<int>(a.nodes.size());
			a.nodes.push_back(cb_node);
			ca::VoNode cmp;
			cmp.kind = ca::VoNodeKind::Compare;
			cmp.op = p_op;
			cmp.a.node = ai;
			cmp.b.node = bi;
			const int ci = static_cast<int>(a.nodes.size());
			a.nodes.push_back(cmp);
			ca::VoNode branch;
			branch.kind = ca::VoNodeKind::Container;
			branch.probability = 100.0;
			branch.condition_mode = ca::VoConditionMode::All;
			branch.rel_true = { 1 };
			branch.rel_false = { 2 };
			a.nodes.push_back(branch);
			a.nodes[0].rel_true = { static_cast<int32_t>(a.nodes.size() - 1) };
			a.nodes[5].conditions.push_back(ca::VoValueConn{ ci, ca::VoOutputRole::True });
			a.nodes[5].rel_false = { static_cast<int32_t>(a.nodes.size()) };
			a.nodes.push_back(make_conversation(dn));
			ca::VoAsset::Flow f;
			f.roots = { 0 };
			a.flows.push_back(f);
			manager.init(sys, { a }, &playback);
			manager.submit_event(port_hash("Cmp"), {}, false);
			return !playback.starts.empty() && playback.starts[0].wave == "yes";
		};
		const std::array<float, 4> z{ 2.0f, 2.0f, 2.0f, 2.0f };
		CHECK(compare(ca::VoCompareOp::Equals, ca::VoValueType::Float, z, 2.0000005f, z, 2.0f));
		CHECK(compare(ca::VoCompareOp::Greater, ca::VoValueType::Float, z, 2.0000005f, z, 2.0f));
		CHECK(compare(ca::VoCompareOp::GreaterOrEquals, ca::VoValueType::Float, z, 2.0000005f, z, 2.0f));
		CHECK_FALSE(compare(ca::VoCompareOp::Less, ca::VoValueType::Float, z, 2.0000005f, z, 2.0f));
		CHECK_FALSE(compare(ca::VoCompareOp::LessOrEquals, ca::VoValueType::Float, z, 2.0000005f, z, 2.0f));
		CHECK_FALSE(compare(ca::VoCompareOp::Greater, ca::VoValueType::Float, z, 2.0f, z, 2.0f));
		CHECK(compare(ca::VoCompareOp::LessOrEquals, ca::VoValueType::Float, z, 2.0f, z, 2.0f));
		const std::array<float, 4> a4{ 2.0f, 2.0f, 2.0f, 2.0f };
		const std::array<float, 4> b4{ 1.0f, 1.0f, 1.0f, 3.0f };
		CHECK_FALSE(compare(ca::VoCompareOp::Greater, ca::VoValueType::Vector, a4, 0.0f, b4, 0.0f));
		const std::array<float, 4> b4b{ 1.0f, 1.0f, 1.0f, 1.0f };
		CHECK(compare(ca::VoCompareOp::Greater, ca::VoValueType::Vector, a4, 0.0f, b4b, 0.0f));
	}

	TEST_CASE("VO manager: playback mapping uses the four dialog patches, wave parameters, offset and queue group") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a;
		a.name = "mapping";
		a.events = one_event("Map");
		const int d0 = add_dialog(a, "sound/vo/vo_talk_mp", "w0", 1.5f);
		const int d1 = add_dialog(a, "sound/vo/vo_talk_self", "w1", 0.7f, "GameMode");
		const int d2 = add_dialog(a, "sound/vo/vo_radio_mp", "w2", 2.0f);
		const int d3 = add_dialog(a, "sound/vo/vo_radio_mp_self", "w3", 1.1f, "Self");
		ca::VoNode ev;
		ev.kind = ca::VoNodeKind::Event;
		ev.event = 0;
		ev.flow_mode = ca::VoFlowMode::All;
		ev.rel_true = { 1, 2, 3, 4 };
		a.nodes.push_back(ev);
		a.nodes.push_back(make_conversation(d0));
		a.nodes.push_back(make_conversation(d1));
		a.nodes.push_back(make_conversation(d2));
		a.nodes.push_back(make_conversation(d3));
		ca::VoAsset::Flow f;
		f.roots = { 0 };
		a.flows.push_back(f);
		manager.init(sys, { a }, &playback);
		manager.submit_event(port_hash("Map"), {}, false);
		REQUIRE(playback.starts.size() == 4);
		CHECK(playback.starts[0].patch == "sound/vo/vo_talk_mp");
		CHECK(playback.starts[0].wave_param_hash == 0xB2CBD1BEu);
		CHECK(playback.starts[0].wave == "w0");
		CHECK(playback.starts[0].offset == doctest::Approx(1.5f));
		CHECK(playback.starts[0].queue_group == "Positioned");
		CHECK(playback.starts[1].patch == "sound/vo/vo_talk_self");
		CHECK(playback.starts[1].wave_param_hash == 0xB2CBD1BEu);
		CHECK(playback.starts[1].wave == "w1");
		CHECK(playback.starts[1].offset == doctest::Approx(0.7f));
		CHECK(playback.starts[1].queue_group == "GameMode");
		CHECK(playback.starts[2].patch == "sound/vo/vo_radio_mp");
		CHECK(playback.starts[2].wave_param_hash == 0x40BEC982u);
		CHECK(playback.starts[2].wave == "w2");
		CHECK(playback.starts[2].offset == doctest::Approx(2.0f));
		CHECK(playback.starts[2].queue_group == "Unpositioned");
		CHECK(playback.starts[3].patch == "sound/vo/vo_radio_mp_self");
		CHECK(playback.starts[3].wave_param_hash == 0x40BEC982u);
		CHECK(playback.starts[3].wave == "w3");
		CHECK(playback.starts[3].offset == doctest::Approx(1.1f));
		CHECK(playback.starts[3].queue_group == "Self");
	}

	TEST_CASE("VO manager: queue priority, interrupt rules, queue modes and polyphony") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a;
		a.name = "queue";
		// WHY: one flow per case, each event has one conversation with its own dialog wave name.
		const auto add_flow = [&](std::string_view event, std::string_view wave, int priority,
				ca::VoInterruptMode interrupt, ca::VoQueueMode queue, std::string_view queue_group) {
			const int dialog = add_dialog(a, "sound/vo/vo_talk_mp", std::string(wave), 0.0f, std::string(queue_group));
			ca::VoEventDef e;
			e.name = std::string(event);
			e.name_hash = port_hash(event);
			const int event_idx = static_cast<int>(a.events.size());
			a.events.push_back(e);
			const int evn = static_cast<int>(a.nodes.size());
			ca::VoNode ev;
			ev.kind = ca::VoNodeKind::Event;
			ev.event = event_idx;
			ev.rel_true = { evn + 1 };
			a.nodes.push_back(ev);
			a.nodes.push_back(make_conversation(dialog, priority, 10.0, interrupt, queue));
			ca::VoAsset::Flow f;
			f.name = std::string(event);
			f.roots = { evn };
			a.flows.push_back(f);
		};
		add_flow("DisallowBase", "disallow", 5, ca::VoInterruptMode::Disallow, ca::VoQueueMode::Always, "GameMode");
		add_flow("Base", "base", 5, ca::VoInterruptMode::Allow, ca::VoQueueMode::Always, "GameMode");
		add_flow("Six", "six", 6, ca::VoInterruptMode::Allow, ca::VoQueueMode::Always, "GameMode");
		add_flow("SameFive", "samefive", 5, ca::VoInterruptMode::AllowSame, ca::VoQueueMode::Always, "GameMode");
		add_flow("SameModeP5", "samep5", 5, ca::VoInterruptMode::Allow, ca::VoQueueMode::SamePriority, "GameMode");
		add_flow("SameModeP6", "samep6", 6, ca::VoInterruptMode::Allow, ca::VoQueueMode::SamePriority, "GameMode");
		add_flow("NeverSix", "neversix", 6, ca::VoInterruptMode::Allow, ca::VoQueueMode::Never, "GameMode");
		manager.init(sys, { a }, &playback);
		manager.submit_event(port_hash("DisallowBase"), {}, false);
		REQUIRE(playback.starts.size() == 1);
		CHECK(playback.starts[0].wave == "disallow");
		manager.submit_event(port_hash("NeverSix"), {}, false);
		CHECK(playback.starts.size() == 1);
		CHECK(manager.pending_count() == 0);
		CHECK(manager.stats().items_dropped == 1);
		manager.submit_event(port_hash("SameModeP5"), {}, false);
		CHECK(manager.pending_count() == 1);
		manager.submit_event(port_hash("SameModeP6"), {}, false);
		CHECK(manager.pending_count() == 1);
		CHECK(manager.stats().items_dropped == 2);
		playback.finish_all();
		manager.update(0.1);
		REQUIRE(playback.starts.size() == 2);
		CHECK(playback.starts[1].wave == "samep5");
		playback.finish_all();
		manager.update(0.1);
		manager.submit_event(port_hash("Base"), {}, false);
		REQUIRE(playback.starts.size() == 3);
		CHECK(playback.starts[2].wave == "base");
		manager.submit_event(port_hash("SameFive"), {}, false);
		CHECK(playback.starts.size() == 3);
		manager.submit_event(port_hash("Six"), {}, false);
		REQUIRE(playback.starts.size() == 4);
		CHECK(playback.starts[3].wave == "six");
		CHECK(manager.playing_count() == 1);
		CHECK(manager.pending_count() == 1);
		CHECK(manager.stats().items_interrupted == 1);
		playback.finish_all();
		manager.update(0.1);
		REQUIRE(playback.starts.size() == 5);
		CHECK(playback.starts[4].wave == "samefive");
		manager.submit_event(port_hash("SameModeP5"), {}, false);
		REQUIRE(playback.starts.size() == 6);
		CHECK(playback.starts[5].wave == "samep5");
		CHECK(manager.stats().items_interrupted == 2);
	}

	TEST_CASE("VO manager: queue priority sort puts higher priority first and smaller remaining relevancy first") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a;
		a.name = "sort";
		const auto add_flow = [&](std::string_view event, std::string_view wave, int priority, double relevancy) {
			const int dialog = add_dialog(a, "sound/vo/vo_talk_mp", std::string(wave), 0.0f, "GameMode");
			ca::VoEventDef e;
			e.name = std::string(event);
			e.name_hash = port_hash(event);
			const int event_idx = static_cast<int>(a.events.size());
			a.events.push_back(e);
			const int evn = static_cast<int>(a.nodes.size());
			ca::VoNode ev;
			ev.kind = ca::VoNodeKind::Event;
			ev.event = event_idx;
			ev.rel_true = { evn + 1 };
			a.nodes.push_back(ev);
			a.nodes.push_back(make_conversation(dialog, priority, relevancy, ca::VoInterruptMode::Disallow, ca::VoQueueMode::Always));
			ca::VoAsset::Flow f;
			f.name = std::string(event);
			f.roots = { evn };
			a.flows.push_back(f);
		};
		add_flow("Blocker", "blocker", 1, 100.0);
		add_flow("P3Two", "p3two", 3, 2.0);
		add_flow("P5Nine", "p5nine", 5, 9.0);
		add_flow("P3One", "p3one", 3, 1.0);
		manager.init(sys, { a }, &playback);
		manager.submit_event(port_hash("Blocker"), {}, false);
		manager.submit_event(port_hash("P3Two"), {}, false);
		manager.submit_event(port_hash("P5Nine"), {}, false);
		manager.submit_event(port_hash("P3One"), {}, false);
		CHECK(manager.playing_count() == 1);
		CHECK(manager.pending_count() == 3);
		playback.finish_all();
		manager.update(0.1);
		REQUIRE(playback.starts.size() == 2);
		CHECK(playback.starts[1].wave == "p5nine");
		playback.finish_all();
		manager.update(0.1);
		REQUIRE(playback.starts.size() == 3);
		CHECK(playback.starts[2].wave == "p3one");
		playback.finish_all();
		manager.update(0.1);
		REQUIRE(playback.starts.size() == 4);
		CHECK(playback.starts[3].wave == "p3two");
	}

	TEST_CASE("VO manager: Event node Redirects map event parameters to flow locals for Label conditions") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a;
		a.name = "redirect";
		a.events = one_event("Redirect");
		a.events[0].parameters.push_back(ca::VoNamedValue{ "Sender", ca::VoValueType::Object });
		const int dialog = add_dialog(a, "sound/vo/vo_talk_mp", "wave_redirect");
		ca::VoNode ev;
		ev.kind = ca::VoNodeKind::Event;
		ev.event = 0;
		ev.rel_true = { 1 };
		ev.redirects.push_back(ca::VoValueRedirect{ "Sender", "Soldier" });
		a.nodes.push_back(ev);
		a.nodes.push_back(make_conversation(dialog));
		ca::VoNode var;
		var.kind = ca::VoNodeKind::Variable;
		var.field = "Soldier";
		var.value_type = ca::VoValueType::Object;
		const int vi = static_cast<int>(a.nodes.size());
		a.nodes.push_back(var);
		ca::VoNode label;
		label.kind = ca::VoNodeKind::Label;
		label.wanted_labels = { "RU" };
		label.wanted_mode = ca::VoLabelCompareMode::One;
		label.source_mode = ca::VoLabelSourceMode::Combined;
		label.sources.push_back(ca::VoValueConn{ vi, ca::VoOutputRole::Primary });
		const int li = static_cast<int>(a.nodes.size());
		a.nodes.push_back(label);
		a.nodes[1].conditions.push_back(ca::VoValueConn{ li, ca::VoOutputRole::True });
		ca::VoAsset::Flow f;
		f.name = "Redirect";
		f.roots = { 0 };
		a.flows.push_back(f);
		manager.init(sys, { a }, &playback);
		host_ns::VoiceOverContext &ctx = manager.context();
		host_ns::VoObject obj;
		obj.labels = { "Soldier", "RU" };
		host_ns::VoValue ov;
		ov.type = ca::VoValueType::Object;
		ov.object = ctx.add_object(obj);
		host_ns::VoEventParams params;
		params.values["Sender"] = ov;
		manager.submit_event(port_hash("Redirect"), params, false);
		REQUIRE(playback.starts.size() == 1);
		if (!playback.starts.empty()) {
			CHECK(playback.starts[0].wave == "wave_redirect");
		}
	}

	TEST_CASE("VoiceOverEventEntityData: buffered event survives ticks before Trigger and then plays and finishes") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(17, port_hash("Line"), 0.0f, 5.0f, false));
		rig.build();
		rig.entities.event(17, static_cast<uint32_t>(host_ns::kVoEventBuffer));
		CHECK(rig.entities.active(17));
		CHECK(rig.playback.starts.empty());
		CHECK(rig.manager.record_count() == 1);
		CHECK(rig.manager.item_count() == 1);
		for (int i = 0; i < 3; ++i) {
			rig.step(0.1f);
			CHECK(rig.playback.starts.empty());
			CHECK(rig.manager.record_count() == 1);
			CHECK(rig.manager.item_count() == 1);
			CHECK(rig.entities.active(17));
		}
		rig.entities.event(17, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		REQUIRE(rig.playback.starts.size() == 1);
		if (!rig.playback.starts.empty()) {
			CHECK(rig.playback.starts[0].patch == "sound/vo/vo_talk_mp");
		}
		CHECK(rig.manager.record_count() == 1);
		CHECK(rig.manager.item_count() == 1);
		rig.playback.finish_all();
		rig.step(0.1f);
		CHECK(rig.manager.record_count() == 0);
		CHECK(rig.manager.item_count() == 0);
		for (int i = 0; i < 60 && rig.entities.active(17); ++i) {
			rig.step(0.1f);
		}
		CHECK_FALSE(rig.entities.active(17));
		CHECK(rig.count_output(17, host_ns::kVoEventFinished) == 1);
		CHECK(rig.count_output(17, host_ns::kVoEventCancelled) == 0);
		CHECK(rig.manager.item_count() == 0);
		CHECK(rig.manager.record_count() == 0);
	}

	TEST_CASE("VoiceOverEventEntityData: Cancelling a held event frees its record and item and raises Cancelled once") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(18, port_hash("Line")));
		rig.build();
		rig.entities.event(18, static_cast<uint32_t>(host_ns::kVoEventBuffer));
		CHECK(rig.manager.record_count() == 1);
		CHECK(rig.manager.item_count() == 1);
		rig.entities.event(18, static_cast<uint32_t>(host_ns::kVoEventCancel));
		rig.step(0.1f);
		CHECK(rig.manager.record_count() == 0);
		CHECK(rig.manager.item_count() == 0);
		CHECK(rig.count_output(18, host_ns::kVoEventCancelled) == 1);
		CHECK(rig.count_output(18, host_ns::kVoEventFinished) == 0);
		CHECK_FALSE(rig.entities.active(18));
		CHECK(rig.playback.starts.empty());
	}

	TEST_CASE("VO manager: more than 4096 finished unbuffered events keep playing and leave no items or records") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a = line_asset("Cycle");
		manager.init(sys, { a }, &playback);
		const uint32_t hash = port_hash("Cycle");
		for (int i = 0; i < 4100; ++i) {
			manager.submit_event(hash, {}, false);
			playback.finish_all();
			manager.update(0.01);
		}
		REQUIRE(playback.starts.size() == 4100);
		CHECK(manager.pending_count() == 0);
		CHECK(manager.playing_count() == 0);
		CHECK(manager.item_count() == 0);
		CHECK(manager.record_count() == 0);
		CHECK(manager.stats().items_queued == 4100);
		CHECK(manager.stats().items_started == 4100);
		CHECK(manager.stats().items_finished == 4100);
		manager.submit_event(hash, {}, false);
		CHECK(playback.starts.size() == 4101);
		CHECK(manager.item_count() == 1);
		playback.finish_all();
		manager.update(0.01);
		CHECK(manager.item_count() == 0);
	}

	TEST_CASE("VoiceOverEventEntityData: more than 4096 buffered finished cycles keep playing and prune records") {
		VoRig rig;
		rig.assets.push_back(line_asset("Line"));
		rig.entries.push_back(vo_entry(19, port_hash("Line")));
		rig.build();
		for (int i = 0; i < 4100; ++i) {
			rig.entities.event(19, static_cast<uint32_t>(host_ns::kVoEventBuffer));
			rig.entities.event(19, static_cast<uint32_t>(host_ns::kVoEventTrigger));
			if (rig.playback.starts.size() != static_cast<size_t>(i + 1)) {
				break;
			}
			rig.playback.finish_all();
			rig.step(0.01f);
		}
		REQUIRE(rig.playback.starts.size() == 4100);
		CHECK(rig.manager.item_count() == 0);
		CHECK(rig.manager.record_count() == 0);
		CHECK(rig.count_output(19, host_ns::kVoEventFinished) == 4100);
		rig.entities.event(19, static_cast<uint32_t>(host_ns::kVoEventBuffer));
		rig.entities.event(19, static_cast<uint32_t>(host_ns::kVoEventTrigger));
		CHECK(rig.playback.starts.size() == 4101);
	}

	TEST_CASE("VO manager: Info Position, CurrentWeapon, Ammo, Distance and weapon Label conditions with actor fields") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a;
		a.name = "fields";
		a.events = one_event("Fields");
		const int d_yes = add_dialog(a, "sound/vo/vo_talk_mp", "yes");
		ca::VoNode ev;
		ev.kind = ca::VoNodeKind::Event;
		ev.event = 0;
		a.nodes.push_back(ev);
		a.nodes.push_back(make_conversation(d_yes));
		a.nodes[0].rel_true = { 1 };
		const auto add_node = [&](ca::VoNode p_node) {
			a.nodes.push_back(std::move(p_node));
			return static_cast<int>(a.nodes.size() - 1);
		};
		ca::VoNode var_soldier;
		var_soldier.kind = ca::VoNodeKind::Variable;
		var_soldier.field = "Soldier";
		var_soldier.value_type = ca::VoValueType::Object;
		const int soldier = add_node(var_soldier);
		ca::VoNode info_weapon;
		info_weapon.kind = ca::VoNodeKind::Info;
		info_weapon.field = "CurrentWeapon";
		info_weapon.value_type = ca::VoValueType::Object;
		info_weapon.a = ca::VoValueConn{ soldier, ca::VoOutputRole::Primary };
		const int weapon = add_node(info_weapon);
		ca::VoNode info_ammo;
		info_ammo.kind = ca::VoNodeKind::Info;
		info_ammo.field = "Ammo";
		info_ammo.value_type = ca::VoValueType::Int;
		info_ammo.a = ca::VoValueConn{ weapon, ca::VoOutputRole::Primary };
		const int ammo = add_node(info_ammo);
		ca::VoNode zero;
		zero.kind = ca::VoNodeKind::Constant;
		zero.value_type = ca::VoValueType::Int;
		zero.int_value = 0;
		const int c_zero = add_node(zero);
		ca::VoNode ammo_eq;
		ammo_eq.kind = ca::VoNodeKind::Compare;
		ammo_eq.op = ca::VoCompareOp::Equals;
		ammo_eq.a = ca::VoValueConn{ ammo, ca::VoOutputRole::Primary };
		ammo_eq.b = ca::VoValueConn{ c_zero, ca::VoOutputRole::Primary };
		const int cmp_ammo = add_node(ammo_eq);
		ca::VoNode global_local;
		global_local.kind = ca::VoNodeKind::Global;
		global_local.field = "LocalPlayer";
		global_local.object_name = "GameState";
		global_local.value_type = ca::VoValueType::Object;
		const int local = add_node(global_local);
		ca::VoNode info_local_pos;
		info_local_pos.kind = ca::VoNodeKind::Info;
		info_local_pos.field = "Position";
		info_local_pos.value_type = ca::VoValueType::Vector;
		info_local_pos.a = ca::VoValueConn{ local, ca::VoOutputRole::Primary };
		const int local_pos = add_node(info_local_pos);
		ca::VoNode info_speaker_pos = info_local_pos;
		info_speaker_pos.a = ca::VoValueConn{ soldier, ca::VoOutputRole::Primary };
		const int speaker_pos = add_node(info_speaker_pos);
		ca::VoNode ten;
		ten.kind = ca::VoNodeKind::Constant;
		ten.value_type = ca::VoValueType::Float;
		ten.float_value = 10.0;
		const int c_ten = add_node(ten);
		ca::VoNode dist;
		dist.kind = ca::VoNodeKind::Distance;
		dist.op = ca::VoCompareOp::Less;
		dist.a = ca::VoValueConn{ local_pos, ca::VoOutputRole::Primary };
		dist.b = ca::VoValueConn{ speaker_pos, ca::VoOutputRole::Primary };
		dist.threshold = ca::VoValueConn{ c_ten, ca::VoOutputRole::Primary };
		const int distance = add_node(dist);
		ca::VoNode label;
		label.kind = ca::VoNodeKind::Label;
		label.source_mode = ca::VoLabelSourceMode::Combined;
		label.wanted_labels = { "AssaultRifle" };
		label.wanted_mode = ca::VoLabelCompareMode::Any;
		label.unwanted_mode = ca::VoLabelCompareMode::Any;
		label.sources.push_back(ca::VoValueConn{ weapon, ca::VoOutputRole::Primary });
		const int weapon_label = add_node(label);
		a.nodes[1].conditions = { ca::VoValueConn{ cmp_ammo, ca::VoOutputRole::True },
			ca::VoValueConn{ distance, ca::VoOutputRole::True }, ca::VoValueConn{ weapon_label, ca::VoOutputRole::True } };
		ca::VoAsset::Flow f;
		f.name = "Fields";
		f.roots = { 0 };
		a.flows.push_back(f);
		manager.init(sys, { a }, &playback);
		host_ns::VoiceOverContext &ctx = manager.context();
		host_ns::VoActorState local_state;
		local_state.team = 1;
		local_state.faction = 1;
		local_state.labels = { "Soldier", "US", "Assault" };
		local_state.has_position = true;
		local_state.position = { 0.0f, 0.0f, 0.0f };
		local_state.has_weapon = true;
		local_state.weapon_labels = { "AssaultRifle" };
		local_state.has_ammo = true;
		local_state.ammo = 5;
		ctx.team_id = 1;
		ctx.faction_id = 1;
		ctx.local_player_object = ctx.set_actor(-1, local_state);
		host_ns::VoActorState speaker = local_state;
		speaker.team = 2;
		speaker.faction = 2;
		speaker.labels = { "Soldier", "RU", "Assault" };
		speaker.position = { 5.0f, 0.0f, 0.0f };
		speaker.ammo = 0;
		const int speaker_id = ctx.set_actor(-1, speaker);
		const host_ns::VoObject &speaker_object = ctx.objects[static_cast<size_t>(speaker_id)];
		REQUIRE(speaker_object.fields.count("CurrentWeapon") == 1);
		const int weapon_object = speaker_object.fields.at("CurrentWeapon").object;
		REQUIRE(weapon_object >= 0);
		CHECK(ctx.objects[static_cast<size_t>(weapon_object)].fields.at("Ammo").i == 0);
		host_ns::VoEventParams params;
		host_ns::VoValue soldier_value;
		soldier_value.type = ca::VoValueType::Object;
		soldier_value.object = speaker_id;
		params.values["Soldier"] = soldier_value;
		manager.submit_event(port_hash("Fields"), params, false);
		REQUIRE(playback.starts.size() == 1);
		CHECK(playback.starts[0].wave == "yes");
		speaker.ammo = 5;
		ctx.set_actor(speaker_id, speaker);
		manager.submit_event(port_hash("Fields"), params, false);
		CHECK(playback.starts.size() == 1);
		speaker.ammo = 0;
		speaker.position = { 50.0f, 0.0f, 0.0f };
		ctx.set_actor(speaker_id, speaker);
		manager.submit_event(port_hash("Fields"), params, false);
		CHECK(playback.starts.size() == 1);
		speaker.position = { 5.0f, 0.0f, 0.0f };
		speaker.weapon_labels = { "MG" };
		ctx.set_actor(speaker_id, speaker);
		manager.submit_event(port_hash("Fields"), params, false);
		CHECK(playback.starts.size() == 1);
	}

	TEST_CASE("VO manager: TrackCount and LastSequenceIndex advance step lines in order across tracks") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a;
		a.name = "sequence";
		a.events = one_event("Seq");
		ca::VoDialogGroup g;
		g.patch = "sound/vo/vo_talk_mp";
		g.patch_info.name = g.patch;
		g.patch_info.public_parameters = { 0xB2CBD1BEu };
		ca::VoDialogTrack t0;
		ca::VoDialogClip a0;
		a0.sequence_index = 0;
		a0.offset = 0.5f;
		a0.takes.push_back(ca::VoDialogTake{ "a0", core::Guid{} });
		ca::VoDialogClip a1;
		a1.sequence_index = 1;
		a1.offset = 1.25f;
		a1.takes.push_back(ca::VoDialogTake{ "a1", core::Guid{} });
		t0.clips = { a0, a1 };
		ca::VoDialogTrack t1;
		ca::VoDialogClip b0;
		b0.sequence_index = 0;
		b0.offset = 0.25f;
		b0.takes.push_back(ca::VoDialogTake{ "b0", core::Guid{} });
		t1.clips = { b0 };
		g.tracks = { t0, t1 };
		a.dialogs.push_back(g);
		ca::VoNode ev;
		ev.kind = ca::VoNodeKind::Event;
		ev.event = 0;
		a.nodes.push_back(ev);
		ca::VoNode conv = make_conversation(0);
		conv.track_count = 2;
		conv.last_sequence_index = 1;
		a.nodes.push_back(conv);
		a.nodes[0].rel_true = { 1 };
		ca::VoAsset::Flow f;
		f.name = "Seq";
		f.roots = { 0 };
		a.flows.push_back(f);
		manager.init(sys, { a }, &playback);
		manager.submit_event(port_hash("Seq"), {}, false);
		REQUIRE(playback.starts.size() == 2);
		CHECK(playback.starts[0].wave == "a0");
		CHECK(playback.starts[0].offset == doctest::Approx(0.5f));
		CHECK(playback.starts[0].track_index == 0);
		CHECK(playback.starts[0].sequence_index == 0);
		CHECK(playback.starts[0].take_count == 1);
		CHECK(playback.starts[0].patch == "sound/vo/vo_talk_mp");
		CHECK(playback.starts[0].wave_param_hash == 0xB2CBD1BEu);
		CHECK(playback.starts[1].wave == "b0");
		CHECK(playback.starts[1].offset == doctest::Approx(0.25f));
		CHECK(playback.starts[1].track_index == 1);
		CHECK(playback.starts[1].sequence_index == 0);
		playback.finish(1);
		manager.update(0.1);
		CHECK(playback.starts.size() == 2);
		CHECK(manager.playing_count() == 1);
		playback.finish(2);
		manager.update(0.1);
		REQUIRE(playback.starts.size() == 3);
		CHECK(playback.starts[2].wave == "a1");
		CHECK(playback.starts[2].offset == doctest::Approx(1.25f));
		CHECK(playback.starts[2].sequence_index == 1);
		CHECK(playback.starts[2].track_index == 0);
		CHECK(manager.playing_count() == 1);
		playback.finish(3);
		manager.update(0.1);
		CHECK(manager.playing_count() == 0);
		CHECK(manager.item_count() == 0);
		CHECK(manager.stats().items_finished == 1);
	}

	TEST_CASE("VO manager: pending relevancy expiry drops an unstarted item while a started multi-step item plays on") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a;
		a.name = "expiry";
		const int hold_dialog = add_dialog(a, "sound/vo/vo_talk_mp", "hold");
		const int expire_dialog = add_dialog(a, "sound/vo/vo_talk_mp", "expire");
		for (const int d : { hold_dialog, expire_dialog }) {
			a.dialogs[static_cast<size_t>(d)].tracks[0].has_queue_group = true;
			a.dialogs[static_cast<size_t>(d)].tracks[0].queue_group = "GameMode";
		}
		ca::VoDialogGroup long_group;
		long_group.patch = "sound/vo/vo_talk_mp";
		long_group.patch_info.name = long_group.patch;
		ca::VoDialogTrack long_track;
		long_track.has_queue_group = true;
		long_track.queue_group = "GameMode";
		for (const auto &[p_wave, p_seq] : std::vector<std::pair<std::string, int32_t>>{ { "long0", 0 }, { "long1", 1 } }) {
			ca::VoDialogClip clip;
			clip.sequence_index = p_seq;
			clip.takes.push_back(ca::VoDialogTake{ p_wave, core::Guid{} });
			long_track.clips.push_back(clip);
		}
		long_group.tracks.push_back(long_track);
		a.dialogs.push_back(long_group);
		const int long_dialog = static_cast<int>(a.dialogs.size() - 1);
		const auto add_flow = [&](std::string_view p_event, int p_dialog, double p_relevancy, int p_last_seq) {
			ca::VoEventDef e;
			e.name = std::string(p_event);
			e.name_hash = port_hash(p_event);
			const int event_idx = static_cast<int>(a.events.size());
			a.events.push_back(e);
			const int ev_node = static_cast<int>(a.nodes.size());
			ca::VoNode ev;
			ev.kind = ca::VoNodeKind::Event;
			ev.event = event_idx;
			a.nodes.push_back(ev);
			ca::VoNode conv = make_conversation(p_dialog, 0, p_relevancy, ca::VoInterruptMode::Disallow, ca::VoQueueMode::Always);
			conv.last_sequence_index = p_last_seq;
			conv.track_count = 1;
			const int conv_node = static_cast<int>(a.nodes.size());
			a.nodes.push_back(conv);
			a.nodes[static_cast<size_t>(ev_node)].rel_true = { conv_node };
			ca::VoAsset::Flow f;
			f.name = std::string(p_event);
			f.roots = { ev_node };
			a.flows.push_back(f);
		};
		add_flow("Hold", hold_dialog, 100.0, 0);
		add_flow("Expire", expire_dialog, 2.0, 0);
		add_flow("Long", long_dialog, 2.0, 1);
		manager.init(sys, { a }, &playback);
		manager.submit_event(port_hash("Hold"), {}, false);
		manager.submit_event(port_hash("Expire"), {}, false);
		CHECK(manager.playing_count() == 1);
		CHECK(manager.pending_count() == 1);
		manager.update(2.5);
		CHECK(manager.pending_count() == 0);
		CHECK(manager.stats().items_dropped == 1);
		CHECK(playback.starts.size() == 1);
		playback.finish(1);
		manager.update(0.1);
		CHECK(manager.playing_count() == 0);
		manager.submit_event(port_hash("Long"), {}, false);
		REQUIRE(playback.starts.size() == 2);
		CHECK(playback.starts[1].wave == "long0");
		manager.update(5.0);
		CHECK(manager.playing_count() == 1);
		CHECK(manager.stats().items_dropped == 1);
		playback.finish(2);
		manager.update(0.1);
		REQUIRE(playback.starts.size() == 3);
		CHECK(playback.starts[2].wave == "long1");
		manager.update(5.0);
		CHECK(manager.playing_count() == 1);
		playback.finish(3);
		manager.update(0.1);
		CHECK(manager.playing_count() == 0);
		CHECK(manager.stats().items_finished == 2);
	}

	TEST_CASE("VO manager: clip takes select the first take and carry take index and count") {
		ca::VoSystem sys = make_system();
		FakeVoPlayback playback;
		host_ns::VoiceOverManager manager;
		ca::VoAsset a;
		a.name = "takes";
		a.events = one_event("Take");
		const int d = add_dialog(a, "sound/vo/vo_talk_mp", "take0", 0.5f);
		// INFERRED: multi-take selection is not in the notes; the clip's first take is used. Settle: the take choice rule.
		a.dialogs[static_cast<size_t>(d)].tracks[0].clips[0].takes.push_back(ca::VoDialogTake{ "take1", core::Guid{} });
		ca::VoNode ev;
		ev.kind = ca::VoNodeKind::Event;
		ev.event = 0;
		a.nodes.push_back(ev);
		a.nodes.push_back(make_conversation(d));
		a.nodes[0].rel_true = { 1 };
		ca::VoAsset::Flow f;
		f.name = "Take";
		f.roots = { 0 };
		a.flows.push_back(f);
		manager.init(sys, { a }, &playback);
		manager.submit_event(port_hash("Take"), {}, false);
		REQUIRE(playback.starts.size() == 1);
		CHECK(playback.starts[0].wave == "take0");
		CHECK(playback.starts[0].take_index == 0);
		CHECK(playback.starts[0].take_count == 2);
		CHECK(playback.starts[0].offset == doctest::Approx(0.5f));
	}
}
namespace {

std::vector<core::gameplay::LogicEdge> all_edges(const core::gameplay::LogicGraph &p_graph) {
	std::vector<core::gameplay::LogicEdge> out(p_graph.event_edges().begin(), p_graph.event_edges().end());
	for (const core::gameplay::LogicEdge &e : p_graph.networked_edges()) {
		const auto it = std::find_if(out.begin(), out.end(), [&](const core::gameplay::LogicEdge &o) {
			return o.source == e.source && o.source_port == e.source_port && o.target == e.target && o.target_port == e.target_port &&
					o.connection == e.connection && o.target_type == e.target_type;
		});
		if (it == out.end()) {
			out.push_back(e);
		}
	}
	return out;
}

std::string type_name(const core::gameplay::LogicGraph &p_graph, uint32_t p_node) {
	return std::string(p_graph.text(p_graph.nodes()[p_node].type_name));
}

bool node_is(const core::gameplay::LogicGraph &p_graph, uint32_t p_node, core::gameplay::LogicTypeId p_type) {
	return p_graph.nodes()[p_node].type == p_type;
}

std::string vo_event_name(const core::EbxResolver &p_db, const core::gameplay::LogicGraph &p_graph, uint32_t p_node) {
	const std::optional<core::EbxInstance> inst = host_ns::logic_node_instance(p_db, p_graph, p_node);
	if (!inst) {
		return std::string();
	}
	const std::optional<core::EbxInstance> ev = p_db.follow(inst->data(), "VoEvent");
	if (!ev) {
		return std::string();
	}
	const std::optional<core::EbxValue> name = ev->get("Name");
	const std::optional<std::string_view> s = name ? name->as_str() : std::nullopt;
	return s ? std::string(*s) : std::string();
}

struct LevelRun {
	test::Mounted *mount = nullptr;
	std::unique_ptr<core::level::LoadedLevel> level;
	core::Result<host::ClientLogicWorld> logic = core::make_error("unset");
};

LevelRun load_client(const char *p_level, const char *p_mode) {
	LevelRun r;
	r.mount = test::shared_mount_or_skip();
	REQUIRE(r.mount != nullptr);
	core::Result<std::unique_ptr<core::level::LoadedLevel>> loaded = core::level::load_level(r.mount->install, p_level, p_mode);
	REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
	r.level = std::move(*loaded);
	r.logic = host::build_client_logic(*r.level);
	REQUIRE_MESSAGE(r.logic.ok(), (r.logic.ok() ? std::string() : r.logic.error().message));
	return r;
}

}

TEST_SUITE("audio-entities-install") {
	TEST_CASE("MP_007 Conquest client: 38 SoundEntityData, 27 VoiceOverEventEntityData, autotriggers_mp only") {
		LevelRun run = load_client("MP_007", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		const core::EbxInstance root = run.level->root();
		core::Result<host_ns::LogicAudio> audio_bind = host_ns::LogicAudio::bind(db, *run.logic->graph, &root, &run.logic->world);
		if (!audio_bind.ok()) {
			std::printf("logic audio bind failed: %s\n", audio_bind.error().message.c_str());
		}
		REQUIRE(audio_bind.ok());
		const host_ns::LogicAudioStats &st = audio_bind->stats();
		std::printf("audio.entities.install MP_007 CQ: sound %zu assets %zu unresolved %zu, voice entities %zu unresolved %zu assets %zu events %zu failures %zu\n",
				st.sound_entities, st.sound_assets, st.sound_unresolved, st.voice_entities, st.voice_unresolved, st.voice_assets,
				st.voice_events, st.voice_asset_failures);
		CHECK(st.sound_entities == 38);
		CHECK(st.sound_assets == 38);
		CHECK(st.sound_unresolved == 0);
		CHECK(st.voice_entities == 27);
		CHECK(st.voice_unresolved == 0);
		CHECK(st.voice_assets == 1);
		CHECK(st.voice_events == 14);
		REQUIRE(audio_bind->voice_manager().assets().size() == 1);
		CHECK(audio_bind->voice_manager().assets()[0].name == "sound/vo/logic/autotriggers_mp");
		CHECK(audio_bind->voice_manager().assets()[0].dialogs.size() == 80);
		size_t conversations = 0;
		for (const ca::VoNode &n : audio_bind->voice_manager().assets()[0].nodes) {
			conversations += n.kind == ca::VoNodeKind::Conversation ? 1 : 0;
		}
		CHECK(conversations == 80);
		CHECK(audio_bind->voice_manager().assets()[0].flows.size() == 17);
		const auto edges = all_edges(*run.logic->graph);
		size_t vo_in = 0, vo_out = 0;
		std::map<uint32_t, size_t> capture_into;
		std::map<uint32_t, size_t> source_kinds;
		for (const core::gameplay::LogicEdge &e : edges) {
			if (e.source != core::gameplay::kNoLogicIndex && node_is(*run.logic->graph, e.source, core::gameplay::LogicTypeId::VoiceOverEvent)) {
				++vo_out;
			}
			if (e.target != core::gameplay::kNoLogicIndex && node_is(*run.logic->graph, e.target, core::gameplay::LogicTypeId::VoiceOverEvent)) {
				if (e.target_type == core::gameplay::LogicEventTarget::NetworkedClient) {
					++vo_in;
				}
				if (e.source != core::gameplay::kNoLogicIndex && type_name(*run.logic->graph, e.source) == "CapturePointEntityData") {
					++capture_into[e.target];
				}
				source_kinds[e.source]++;
			}
		}
		std::printf("audio.entities.install MP_007 CQ: VO edges in %zu out %zu, capture targets", vo_in, vo_out);
		for (const auto &[node, count] : capture_into) {
			std::printf(" %u:%zu", node, count);
		}
		std::printf("\n");
		CHECK(vo_out == 0);
		CHECK(vo_in == 22);
		CHECK(capture_into.size() == 2);
		size_t five = 0;
		for (const auto &[node, count] : capture_into) {
			(void)node;
			five += count == 5 ? 1 : 0;
		}
		CHECK(five == 2);
		CHECK(run.logic->graph->nodes_of_type(core::gameplay::LogicTypeId::Sound).size() == 38);
		CHECK(run.logic->graph->nodes_of_type(core::gameplay::LogicTypeId::VoiceOverEvent).size() == 27);
	}

	TEST_CASE("autotriggers_mp: 20 redirect nodes (26 redirects, 10 renames), OutOfAmmo Soldier Label picks RU and US waves") {
		LevelRun run = load_client("MP_007", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		const core::EbxInstance root = run.level->root();
		core::Result<host_ns::LogicAudio> audio_bind = host_ns::LogicAudio::bind(db, *run.logic->graph, &root, &run.logic->world);
		if (!audio_bind.ok()) {
			std::printf("logic audio bind failed: %s\n", audio_bind.error().message.c_str());
		}
		REQUIRE(audio_bind.ok());
		const ca::VoAsset &asset = audio_bind->voice_manager().assets()[0];
		std::map<std::string, std::vector<std::pair<std::string, std::string>>> by_flow;
		size_t redirect_nodes = 0, total_redirects = 0, renamed = 0;
		for (const ca::VoAsset::Flow &flow : asset.flows) {
			for (const int32_t r : flow.roots) {
				REQUIRE(r >= 0);
				const ca::VoNode &n = asset.nodes[static_cast<size_t>(r)];
				if (n.redirects.empty()) {
					continue;
				}
				++redirect_nodes;
				for (const ca::VoValueRedirect &redir : n.redirects) {
					CHECK_FALSE(redir.source.empty());
					CHECK_FALSE(redir.target.empty());
					by_flow[flow.name].emplace_back(redir.source, redir.target);
					++total_redirects;
					if (redir.source != redir.target) {
						++renamed;
					}
				}
			}
		}
		std::printf("audio.entities.install autotriggers_mp redirects: nodes %zu total %zu renamed %zu flows %zu\n", redirect_nodes,
				total_redirects, renamed, by_flow.size());
		CHECK(redirect_nodes == 20);
		CHECK(total_redirects == 26);
		CHECK(renamed == 10);
		CHECK(by_flow.size() == 16);
		CHECK(by_flow["OutOfAmmo"] == std::vector<std::pair<std::string, std::string>>{ { "Sender", "Soldier" } });
		CHECK(by_flow["SoldierReloading"] == std::vector<std::pair<std::string, std::string>>{ { "Sender", "Soldier" } });
		CHECK(by_flow["SoldierSuppressed"] == std::vector<std::pair<std::string, std::string>>{ { "Sender", "Soldier" } });
		CHECK(by_flow["ManDown"] == std::vector<std::pair<std::string, std::string>>{ { "Victim", "Soldier" } });
		CHECK(by_flow["IncomingGrenade"] == std::vector<std::pair<std::string, std::string>>{ { "Victim", "Soldier" } });
		CHECK(by_flow["LeavingArea"] == std::vector<std::pair<std::string, std::string>>{ { "Soldier", "Soldier" } });
		CHECK(by_flow["ExplosionClose"] == std::vector<std::pair<std::string, std::string>>{ { "Soldier", "Soldier" } });
		const std::vector<std::pair<std::string, std::string>> fire_redirects{ { "Inflictor", "Soldier" }, { "Inflictor", "Soldier" },
			{ "Inflictor", "Soldier" } };
		CHECK(by_flow["SoldierFire"] == fire_redirects);
		const std::vector<std::pair<std::string, std::string>> self_ru = by_flow["SoldierFireSelfRU"];
		REQUIRE(self_ru.size() == 3);
		CHECK(std::find(self_ru.begin(), self_ru.end(), std::make_pair(std::string("Inflictor"), std::string("C4PlacingInflictor"))) !=
				self_ru.end());
		CHECK(std::find(self_ru.begin(), self_ru.end(), std::make_pair(std::string("Inflictor"), std::string("C4DetonatingInflictor"))) !=
				self_ru.end());
		CHECK(std::find(self_ru.begin(), self_ru.end(), std::make_pair(std::string("Inflictor"), std::string("Inflictor"))) != self_ru.end());
		CHECK(by_flow["SoldierHit"] == std::vector<std::pair<std::string, std::string>>{ { "Victim", "Victim" } });
		for (const char *name : { "AlertFriendlyFire", "AlertHMG", "AlertRPG", "AlertSniper" }) {
			REQUIRE(by_flow.count(name) == 1);
			CHECK(by_flow[name] == std::vector<std::pair<std::string, std::string>>{ { "Inflictor", "Inflictor" }, { "Victim", "Victim" } });
		}
		for (const char *name : { "DefibrillatorInitiated", "DefibrillatorAccepted" }) {
			REQUIRE(by_flow.count(name) == 1);
			CHECK(by_flow[name] == std::vector<std::pair<std::string, std::string>>{ { "Inflictor", "Inflictor" }, { "Victim", "Victim" } });
		}

		FakeVoPlayback playback;
		host_ns::VoiceOverManager &mgr = audio_bind->voice_manager();
		const uint32_t out_of_ammo = port_hash("OutOfAmmo");
		for (const int team : { 2, 1 }) {
			const std::string faction = team == 2 ? "RU" : "US";
			const std::string expected = team == 2 ? "sound/vo/common/ru/autotriggers/inform/vo_ru_mp_inform_outofammo"
												   : "sound/vo/en/mp/autotriggers/inform/vo_us_mp_inform_outofammo";
			playback = FakeVoPlayback{};
			mgr.init(mgr.system(), mgr.assets(), &playback);
			host_ns::VoiceOverContext &ctx = mgr.context();
			ctx.team_id = team;
			ctx.faction_id = team;
			host_ns::VoObject local;
			local.kind = "Person";
			local.labels = { "Soldier", faction };
			ctx.local_player_object = ctx.add_object(local);
			host_ns::VoObject sender;
			sender.kind = "Person";
			sender.labels = { "Soldier", faction };
			const int sender_id = ctx.add_object(sender);
			host_ns::VoEventParams params;
			host_ns::VoValue sender_value;
			sender_value.type = ca::VoValueType::Object;
			sender_value.object = sender_id;
			params.values["Sender"] = sender_value;
			for (int attempt = 0; attempt < 512 && playback.starts.empty(); ++attempt) {
				mgr.submit_event(out_of_ammo, params, false);
			}
			std::printf("audio.entities.install OutOfAmmo team %d (%s): starts %zu wave %s\n", team, faction.c_str(), playback.starts.size(),
					playback.starts.empty() ? "" : playback.starts[0].wave.c_str());
			REQUIRE(playback.starts.size() == 1);
			if (!playback.starts.empty()) {
				CHECK(playback.starts[0].wave == expected);
				CHECK(playback.starts[0].patch == "sound/vo/vo_talk_mp");
				CHECK(playback.starts[0].wave_param_hash == 0xB2CBD1BEu);
			}
		}
		const std::span<const uint32_t> out_of_ammo_nodes =
				run.logic->graph->nodes_of_type(core::gameplay::LogicTypeId::VoiceOverEvent);
		REQUIRE(!out_of_ammo_nodes.empty());
		const uint32_t vo_node = out_of_ammo_nodes.empty() ? 0u : out_of_ammo_nodes.front();
		FakeVoPlayback logic_playback;
		audio_bind->set_voice_playback(&logic_playback);
		for (const int team : { 2, 1, 0 }) {
			audio_bind->restart();
			audio_bind->event(vo_node, host_ns::kVoEventTrigger, 0, sim::logic::LogicContext{ 0, static_cast<uint8_t>(team) });
			audio_bind->tick(1.0f / 60.0f, nullptr);
			const host_ns::VoiceOverContext &logic_ctx = audio_bind->voice_manager().context();
			CHECK(logic_ctx.team_id == team);
			REQUIRE(logic_ctx.local_player_object >= 0);
			if (logic_ctx.local_player_object >= 0 && static_cast<size_t>(logic_ctx.local_player_object) < logic_ctx.objects.size()) {
				const host_ns::VoObject &lo = logic_ctx.objects[static_cast<size_t>(logic_ctx.local_player_object)];
				CHECK(std::find(lo.labels.begin(), lo.labels.end(), "Soldier") != lo.labels.end());
				CHECK((std::find(lo.labels.begin(), lo.labels.end(), "RU") != lo.labels.end()) == (team == 2));
				CHECK((std::find(lo.labels.begin(), lo.labels.end(), "US") != lo.labels.end()) == (team == 1));
				const auto tid = lo.fields.find("TeamId");
				REQUIRE(tid != lo.fields.end());
				if (tid != lo.fields.end()) {
					CHECK(tid->second.i == team);
				}
				const auto fid = lo.fields.find("FactionId");
				REQUIRE(fid != lo.fields.end());
				if (fid != lo.fields.end()) {
					CHECK(fid->second.i == team);
				}
			}
		}
	}

	TEST_CASE("MP_011 Rush: 104 SoundEntityData with 49 Start inputs; 56 VoiceOverEventEntityData; Start plays through the backend") {
		LevelRun run = load_client("MP_011", "RushLarge0");
		const core::EbxResolver &db = run.level->db();
		const core::EbxInstance root = run.level->root();
		core::Result<host_ns::LogicAudio> audio_bind = host_ns::LogicAudio::bind(db, *run.logic->graph, &root, &run.logic->world);
		if (!audio_bind.ok()) {
			std::printf("logic audio bind failed: %s\n", audio_bind.error().message.c_str());
		}
		REQUIRE(audio_bind.ok());
		const host_ns::LogicAudioStats &st = audio_bind->stats();
		std::printf("audio.entities.install MP_011 Rush: sound %zu assets %zu unresolved %zu, voice %zu assets %zu events %zu failures %zu\n",
				st.sound_entities, st.sound_assets, st.sound_unresolved, st.voice_entities, st.voice_assets, st.voice_events,
				st.voice_asset_failures);
		CHECK(st.sound_entities == 104);
		CHECK(st.sound_assets == 104);
		CHECK(st.sound_unresolved == 0);
		CHECK(st.voice_entities == 56);
		CHECK(st.voice_unresolved == 0);
		CHECK(st.voice_assets == 6);
		CHECK(st.voice_events == 14 + 29 + 5 + 7 + 6 + 29);
		CHECK(audio_bind->voice_manager().assets().size() == 6);
		CHECK(audio_bind->voice_manager().assets()[0].name == "sound/vo/logic/autotriggers_mp");
		CHECK(audio_bind->voice_manager().assets()[1].name == "sound/vo/logic/comrose");
		CHECK(audio_bind->voice_manager().assets()[2].name == "sound/vo/logic/gm_generic");
		CHECK(audio_bind->voice_manager().assets()[3].name == "sound/vo/logic/gm_rush");
		CHECK(audio_bind->voice_manager().assets()[4].name == "sound/vo/logic/gm_conquest");
		CHECK(audio_bind->voice_manager().assets()[5].name == "sound/vo/logic/gm_sdm");
		const int32_t kStart = core::gameplay::logic_port_id("Start");
		const int32_t kStop = core::gameplay::logic_port_id("Stop");
		const auto edges = all_edges(*run.logic->graph);
		size_t start_in = 0, stop_in = 0, vo_in = 0, geom_start = 0, interaction_start = 0;
		uint32_t chosen = core::gameplay::kNoLogicIndex;
		for (const core::gameplay::LogicEdge &e : edges) {
			if (e.target_type != core::gameplay::LogicEventTarget::NetworkedClient) {
				continue;
			}
			if (e.target != core::gameplay::kNoLogicIndex && node_is(*run.logic->graph, e.target, core::gameplay::LogicTypeId::Sound)) {
				if (e.target_port == kStart) {
					++start_in;
					if (e.source != core::gameplay::kNoLogicIndex && type_name(*run.logic->graph, e.source) == "GeometryTriggerEntityData") {
						++geom_start;
					}
					if (e.source != core::gameplay::kNoLogicIndex && type_name(*run.logic->graph, e.source) == "GameInteractionEntityData") {
						++interaction_start;
						if (chosen == core::gameplay::kNoLogicIndex) {
							chosen = e.target;
						}
					}
				}
				if (e.target_port == kStop) {
					++stop_in;
				}
			}
			if (e.target != core::gameplay::kNoLogicIndex && node_is(*run.logic->graph, e.target, core::gameplay::LogicTypeId::VoiceOverEvent)) {
				++vo_in;
			}
		}
		std::printf("audio.entities.install MP_011 Rush: Start %zu (interaction %zu, geometry %zu) Stop %zu VO in %zu\n", start_in, interaction_start,
				geom_start, stop_in, vo_in);
		CHECK(start_in == 49);
		CHECK(stop_in == 39);
		CHECK(interaction_start == 20);
		CHECK(geom_start == 9);
		CHECK(vo_in == 56);
		REQUIRE(chosen != core::gameplay::kNoLogicIndex);

		FakeSoundSystem fake;
		fake.with_backend = true;
		audio_bind->set_sound_audio(&fake);
		sim::logic::LogicRuntimeOptions ro;
		ro.immediate_properties = true;
		core::Result<sim::logic::LogicRuntime> rt = sim::logic::LogicRuntime::create(run.logic->graph, ro);
		REQUIRE(rt.ok());
		for (const auto &[node, port] : audio_bind->watch_ports()) {
			REQUIRE(rt->watch(node, port, sim::logic::LogicWatchKind::EventIn).ok());
		}
		const int32_t out_active = static_cast<int32_t>(host_ns::kSoundEntityEventActive);
		REQUIRE(rt->watch(chosen, out_active, sim::logic::LogicWatchKind::EventOut).ok());
		REQUIRE(rt->watch(chosen, kStart, sim::logic::LogicWatchKind::EventIn).ok());
		REQUIRE(rt->start().ok());
		audio_bind->restart();
		const sim::logic::LogicContext ctx{ 0, 1 };
		REQUIRE(rt->deliver_event(chosen, kStart, ctx).ok());
		bool saw_active = false;
		for (int i = 0; i < 4; ++i) {
			REQUIRE(rt->step().ok());
			for (const sim::logic::LogicWatchHit &h : rt->watched()) {
				if (h.kind == sim::logic::LogicWatchKind::EventIn) {
					audio_bind->event(h.node, h.port, h.tick, h.context);
				} else if (h.node == chosen && h.port == out_active) {
					saw_active = true;
				}
			}
			audio_bind->tick(1.0f / 60.0f, &*rt);
		}
		CHECK(fake.created >= 1);
		REQUIRE(!fake.backends.empty());
		CHECK_FALSE(fake.last_asset.patch.name.empty());
		bool posted_start = false;
		for (const FakeBackend *b : fake.backends) {
			posted_start = posted_start || std::find(b->posted.begin(), b->posted.end(), static_cast<uint32_t>(kStart)) != b->posted.end();
		}
		const bool matched_start = fake.last_asset.patch.default_start_event == static_cast<uint32_t>(kStart) ||
				fake.last_asset.patch.default_stop_event == static_cast<uint32_t>(kStart);
		std::printf("audio.entities.install MP_011 Rush Start target %u patch %s start_event %08x stop_event %08x posted %d matched %d\n",
				chosen, fake.last_asset.patch.name.c_str(), fake.last_asset.patch.default_start_event, fake.last_asset.patch.default_stop_event,
				posted_start ? 1 : 0, matched_start ? 1 : 0);
		CHECK(audio_bind->sound_entities().handle_exists(chosen));
		const bool handled_start = posted_start || matched_start;
		CHECK(handled_start);
		CHECK(saw_active);
		CHECK(audio_bind->sound_entities().stats().handles_created >= 1);
	}

	TEST_CASE("MP_011 Conquest: capture point trigger drives ObjectiveTaken VoiceOverEventEntityData into a radio line") {
		LevelRun run = load_client("MP_011", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		const core::EbxInstance root = run.level->root();
		core::Result<host_ns::LogicAudio> audio_bind = host_ns::LogicAudio::bind(db, *run.logic->graph, &root, &run.logic->world);
		if (!audio_bind.ok()) {
			std::printf("logic audio bind failed: %s\n", audio_bind.error().message.c_str());
		}
		REQUIRE(audio_bind.ok());
		const host_ns::LogicAudioStats &st = audio_bind->stats();
		std::printf("audio.entities.install MP_011 CQ: sound %zu assets %zu, voice %zu assets %zu events %zu failures %zu\n", st.sound_entities,
				st.sound_assets, st.voice_entities, st.voice_assets, st.voice_events, st.voice_asset_failures);
		CHECK(st.sound_entities == 65);
		CHECK(st.voice_entities == 25);
		CHECK(st.voice_assets == 6);
		CHECK(audio_bind->voice_manager().assets().size() == 6);
		CHECK(audio_bind->voice_manager().assets()[0].name == "sound/vo/logic/autotriggers_mp");
		CHECK(audio_bind->voice_manager().assets()[1].name == "sound/vo/logic/comrose");
		CHECK(audio_bind->voice_manager().assets()[2].name == "sound/vo/logic/gm_generic");
		CHECK(audio_bind->voice_manager().assets()[3].name == "sound/vo/logic/gm_rush");
		CHECK(audio_bind->voice_manager().assets()[4].name == "sound/vo/logic/gm_conquest");
		CHECK(audio_bind->voice_manager().assets()[5].name == "sound/vo/logic/gm_sdm");
		const int32_t kTrigger = host_ns::kVoEventTrigger;
		uint32_t target = core::gameplay::kNoLogicIndex;
		const auto edges = all_edges(*run.logic->graph);
		for (const core::gameplay::LogicEdge &e : edges) {
			if (e.target == core::gameplay::kNoLogicIndex || e.target_port != kTrigger ||
					!node_is(*run.logic->graph, e.target, core::gameplay::LogicTypeId::VoiceOverEvent)) {
				continue;
			}
			if (e.source == core::gameplay::kNoLogicIndex || type_name(*run.logic->graph, e.source) != "CapturePointEntityData") {
				continue;
			}
			const std::string ev = vo_event_name(db, *run.logic->graph, e.target);
			if (ev == "ObjectiveTaken" || ev == "ObjectiveLost") {
				target = e.target;
				break;
			}
		}
		REQUIRE(target != core::gameplay::kNoLogicIndex);
		std::printf("audio.entities.install MP_011 CQ: trigger target %u event %s\n", target, vo_event_name(db, *run.logic->graph, target).c_str());
		FakeVoPlayback playback;
		audio_bind->set_voice_playback(&playback);
		sim::logic::LogicRuntimeOptions ro;
		ro.immediate_properties = true;
		core::Result<sim::logic::LogicRuntime> rt = sim::logic::LogicRuntime::create(run.logic->graph, ro);
		REQUIRE(rt.ok());
		for (const auto &[node, port] : audio_bind->watch_ports()) {
			REQUIRE(rt->watch(node, port, sim::logic::LogicWatchKind::EventIn).ok());
		}
		REQUIRE(rt->start().ok());
		audio_bind->restart();
		const sim::logic::LogicContext ctx{ 0, 1 };
		REQUIRE(rt->deliver_event(target, kTrigger, ctx).ok());
		for (int i = 0; i < 4; ++i) {
			REQUIRE(rt->step().ok());
			for (const sim::logic::LogicWatchHit &h : rt->watched()) {
				if (h.kind == sim::logic::LogicWatchKind::EventIn) {
					audio_bind->event(h.node, h.port, h.tick, h.context);
				}
			}
			audio_bind->tick(1.0f / 60.0f, &*rt);
		}
		REQUIRE(playback.starts.size() >= 1);
		const host_ns::VoiceOverContext &vo_ctx = audio_bind->voice_manager().context();
		CHECK(vo_ctx.team_id == 1);
		REQUIRE(vo_ctx.local_player_object >= 0);
		if (vo_ctx.local_player_object >= 0 && static_cast<size_t>(vo_ctx.local_player_object) < vo_ctx.objects.size()) {
			const std::vector<std::string> &labels = vo_ctx.objects[static_cast<size_t>(vo_ctx.local_player_object)].labels;
			CHECK(std::find(labels.begin(), labels.end(), "Soldier") != labels.end());
			CHECK(std::find(labels.begin(), labels.end(), "US") != labels.end());
		}
		const host_ns::VoPlaybackRequest &req = playback.starts[0];
		std::printf("audio.entities.install MP_011 CQ: line patch %s wave %s offset %.2f queue %s\n", req.patch.c_str(), req.wave.c_str(),
				req.offset, req.queue_group.c_str());
		CHECK(req.patch == "sound/vo/vo_radio_mp");
		CHECK(req.wave_param_hash == 0x40BEC982u);
		CHECK_FALSE(req.wave.empty());
		CHECK_FALSE(req.wave_partition.is_zero());
		CHECK(audio_bind->voice_manager().stats().events_fired >= 1);
		CHECK(audio_bind->voice_manager().stats().items_started >= 1);
	}

	TEST_CASE("MP_011 Rush: VoiceOverEventEntityData triggers a GM_Rush radio line") {
		LevelRun run = load_client("MP_011", "RushLarge0");
		const core::EbxResolver &db = run.level->db();
		const core::EbxInstance root = run.level->root();
		core::Result<host_ns::LogicAudio> audio_bind = host_ns::LogicAudio::bind(db, *run.logic->graph, &root, &run.logic->world);
		if (!audio_bind.ok()) {
			std::printf("logic audio bind failed: %s\n", audio_bind.error().message.c_str());
		}
		REQUIRE(audio_bind.ok());
		uint32_t target = core::gameplay::kNoLogicIndex;
		for (const uint32_t n : run.logic->graph->nodes_of_type(core::gameplay::LogicTypeId::VoiceOverEvent)) {
			const std::string ev = vo_event_name(db, *run.logic->graph, n);
			if (ev.rfind("GM_Rush", 0) == 0) {
				target = n;
				break;
			}
		}
		REQUIRE(target != core::gameplay::kNoLogicIndex);
		const std::string ev = vo_event_name(db, *run.logic->graph, target);
		std::printf("audio.entities.install MP_011 Rush VO: target %u event %s\n", target, ev.c_str());
		FakeVoPlayback playback;
		audio_bind->set_voice_playback(&playback);
		sim::logic::LogicRuntimeOptions ro;
		ro.immediate_properties = true;
		core::Result<sim::logic::LogicRuntime> rt = sim::logic::LogicRuntime::create(run.logic->graph, ro);
		REQUIRE(rt.ok());
		for (const auto &[node, port] : audio_bind->watch_ports()) {
			REQUIRE(rt->watch(node, port, sim::logic::LogicWatchKind::EventIn).ok());
		}
		REQUIRE(rt->start().ok());
		audio_bind->restart();
		const sim::logic::LogicContext ctx{ 0, 1 };
		REQUIRE(rt->deliver_event(target, host_ns::kVoEventTrigger, ctx).ok());
		for (int i = 0; i < 4; ++i) {
			REQUIRE(rt->step().ok());
			for (const sim::logic::LogicWatchHit &h : rt->watched()) {
				if (h.kind == sim::logic::LogicWatchKind::EventIn) {
					audio_bind->event(h.node, h.port, h.tick, h.context);
				}
			}
			audio_bind->tick(1.0f / 60.0f, &*rt);
		}
		REQUIRE(playback.starts.size() >= 1);
		CHECK(playback.starts[0].patch == "sound/vo/vo_radio_mp");
		CHECK(playback.starts[0].wave_param_hash == 0x40BEC982u);
		CHECK_FALSE(playback.starts[0].wave.empty());
	}

	TEST_CASE("VO logic assets: inventories, dialog groups, patches, queue groups and offsets from MP_011 Conquest") {
		LevelRun run = load_client("MP_011", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		const core::EbxInstance root = run.level->root();
		core::Result<host_ns::LogicAudio> audio_bind = host_ns::LogicAudio::bind(db, *run.logic->graph, &root, &run.logic->world);
		REQUIRE(audio_bind.ok());
		const auto &assets = audio_bind->voice_manager().assets();
		std::map<std::string, std::array<size_t, 4>> by_name;
		for (const ca::VoAsset &a : assets) {
			size_t conv = 0;
			for (const ca::VoNode &n : a.nodes) {
				conv += n.kind == ca::VoNodeKind::Conversation ? 1 : 0;
			}
			by_name[a.name] = { a.events.size(), a.flows.size(), conv, a.dialogs.size() };
			std::printf("audio.vo.install %s: events %zu flows %zu conversations %zu dialogs %zu\n", a.name.c_str(), a.events.size(), a.flows.size(),
					conv, a.dialogs.size());
		}
		CHECK((by_name["sound/vo/logic/autotriggers_mp"] == std::array<size_t, 4>{ 14, 17, 80, 80 }));
		CHECK((by_name["sound/vo/logic/gm_conquest"] == std::array<size_t, 4>{ 6, 6, 14, 14 }));
		CHECK((by_name["sound/vo/logic/gm_rush"] == std::array<size_t, 4>{ 7, 7, 20, 20 }));
		CHECK((by_name["sound/vo/logic/gm_generic"] == std::array<size_t, 4>{ 5, 5, 10, 10 }));
		CHECK((by_name["sound/vo/logic/gm_sdm"] == std::array<size_t, 4>{ 29, 29, 74, 74 }));
		CHECK(by_name["sound/vo/logic/comrose"][0] == 29);
		CHECK(by_name["sound/vo/logic/comrose"][1] == 36);
		CHECK(by_name["sound/vo/logic/comrose"][2] == 197);
		CHECK(by_name["sound/vo/logic/comrose"][3] == 197);
		std::map<std::string, size_t> patches;
		size_t dialogs = 0, explicit_qg = 0, nonzero_offsets = 0, one_track = 0, one_clip = 0, one_take = 0;
		size_t conversations = 0, track_count_one = 0, last_seq_zero = 0, clip_seq_zero = 0;
		size_t source_tracks = 0, take_control_tracks = 0, switching_start = 0, switching_on_resume = 0, mapping_entries = 0,
				parent_zero = 0, total_tracks = 0;
		std::vector<float> offsets;
		for (const ca::VoAsset &a : assets) {
			for (const ca::VoNode &n : a.nodes) {
				if (n.kind == ca::VoNodeKind::Conversation) {
					++conversations;
					if (n.track_count == 1) {
						++track_count_one;
					}
					if (n.last_sequence_index == 0) {
						++last_seq_zero;
					}
				}
			}
			for (const ca::VoDialogGroup &g : a.dialogs) {
				++dialogs;
				++patches[g.patch];
				if (g.tracks.size() == 1) {
					++one_track;
				}
				for (const ca::VoDialogTrack &t : g.tracks) {
					++total_tracks;
					if (t.has_queue_group) {
						++explicit_qg;
					}
					if (t.has_source) {
						++source_tracks;
					}
					if (t.has_take_control) {
						++take_control_tracks;
					}
					if (t.take_switching == "VoiceOverDialogTakeBehavior_Start") {
						++switching_start;
					}
					if (t.take_switching_on_resume) {
						++switching_on_resume;
					}
					mapping_entries += t.take_index_mapping.size();
					if (t.parent_track_index == 0) {
						++parent_zero;
					}
					if (t.clips.size() == 1) {
						++one_clip;
					}
					for (const ca::VoDialogClip &c : t.clips) {
						if (c.sequence_index == 0) {
							++clip_seq_zero;
						}
						if (c.offset != 0.0f) {
							++nonzero_offsets;
							offsets.push_back(c.offset);
						}
						if (c.takes.size() == 1) {
							++one_take;
						}
						for (const ca::VoDialogTake &take : c.takes) {
							CHECK_FALSE(take.wave.empty());
							CHECK_FALSE(take.wave_partition.is_zero());
						}
					}
				}
			}
		}
		std::printf("audio.vo.install totals: dialogs %zu patches talk_mp %zu talk_self %zu radio_mp %zu radio_mp_self %zu explicit_qg %zu offsets %zu\n",
				dialogs, patches["sound/vo/vo_talk_mp"], patches["sound/vo/vo_talk_self"], patches["sound/vo/vo_radio_mp"],
				patches["sound/vo/vo_radio_mp_self"], explicit_qg, nonzero_offsets);
		std::printf("audio.vo.install sequencing: conversations %zu track1 %zu lastseq0 %zu clipseq0 %zu tracks %zu source %zu "
					"takecontrol %zu switching %zu resume %zu mapping %zu parent0 %zu\n",
				conversations, track_count_one, last_seq_zero, clip_seq_zero, total_tracks, source_tracks, take_control_tracks,
				switching_start, switching_on_resume, mapping_entries, parent_zero);
		CHECK(conversations == 395);
		CHECK(track_count_one == 395);
		CHECK(last_seq_zero == 395);
		CHECK(clip_seq_zero == 395);
		CHECK(total_tracks == 395);
		CHECK(source_tracks == 384);
		CHECK(take_control_tracks == 0);
		CHECK(switching_start == 395);
		CHECK(switching_on_resume == 0);
		CHECK(mapping_entries == 0);
		CHECK(parent_zero == 395);
		CHECK(dialogs == 395);
		CHECK(patches["sound/vo/vo_talk_mp"] == 110);
		CHECK(patches["sound/vo/vo_talk_self"] == 70);
		CHECK(patches["sound/vo/vo_radio_mp"] == 201);
		CHECK(patches["sound/vo/vo_radio_mp_self"] == 14);
		CHECK(explicit_qg == 241);
		CHECK(one_track == 395);
		CHECK(one_clip == 395);
		CHECK(one_take == 395);
		CHECK(nonzero_offsets == 19);
		std::sort(offsets.begin(), offsets.end());
		CHECK(std::count(offsets.begin(), offsets.end(), 0.7f) >= 2);
		CHECK(std::count(offsets.begin(), offsets.end(), 1.0f) >= 6);
		CHECK(std::count(offsets.begin(), offsets.end(), 1.1f) >= 4);
		CHECK(std::count(offsets.begin(), offsets.end(), 1.5f) >= 4);
		CHECK(std::count(offsets.begin(), offsets.end(), 2.0f) >= 2);
		CHECK(std::count(offsets.begin(), offsets.end(), 7.0f) == 1);
		std::map<std::string, ca::SoundPatchInfo> infos;
		for (const ca::VoAsset &a : assets) {
			for (const ca::VoDialogGroup &g : a.dialogs) {
				infos.emplace(g.patch, g.patch_info);
			}
		}
		for (const char *name : { "sound/vo/vo_talk_mp", "sound/vo/vo_talk_self", "sound/vo/vo_radio_mp", "sound/vo/vo_radio_mp_self" }) {
			REQUIRE(infos.count(name) == 1);
			const ca::SoundPatchInfo &i = infos[name];
			std::printf("audio.vo.install patch %s looping %d persistent %d loudness %.1f start %08x stop %08x params %zu\n", name, i.looping,
					i.persistent, i.loudness_db, i.default_start_event, i.default_stop_event, i.public_parameters.size());
		}
		CHECK_FALSE(infos["sound/vo/vo_talk_mp"].looping);
		CHECK(infos["sound/vo/vo_talk_mp"].default_start_event == 0u);
		CHECK(infos["sound/vo/vo_talk_mp"].default_stop_event == 0u);
		CHECK(infos["sound/vo/vo_talk_mp"].loudness_db == doctest::Approx(114.0f));
		CHECK_FALSE(infos["sound/vo/vo_talk_self"].looping);
		CHECK(infos["sound/vo/vo_talk_self"].default_start_event == 0u);
		CHECK(infos["sound/vo/vo_talk_self"].default_stop_event == 0u);
		CHECK(infos["sound/vo/vo_talk_self"].loudness_db == doctest::Approx(93.0f));
		CHECK(infos["sound/vo/vo_radio_mp"].looping);
		CHECK(infos["sound/vo/vo_radio_mp"].default_start_event == 0u);
		CHECK(infos["sound/vo/vo_radio_mp"].default_stop_event == 0x7C89BB7Du);
		CHECK(infos["sound/vo/vo_radio_mp"].loudness_db == doctest::Approx(83.0f));
		CHECK(infos["sound/vo/vo_radio_mp_self"].looping);
		CHECK(infos["sound/vo/vo_radio_mp_self"].default_stop_event == 0x7C89BB7Du);
		const auto has_param = [](const ca::SoundPatchInfo &i, uint32_t h) {
			return std::find(i.public_parameters.begin(), i.public_parameters.end(), h) != i.public_parameters.end();
		};
		CHECK(has_param(infos["sound/vo/vo_talk_mp"], 0xB2CBD1BEu));
		CHECK(has_param(infos["sound/vo/vo_talk_self"], 0xB2CBD1BEu));
		CHECK(has_param(infos["sound/vo/vo_radio_mp"], 0x40BEC982u));
		CHECK(has_param(infos["sound/vo/vo_radio_mp_self"], 0x40BEC982u));
	}

	TEST_CASE("VO EBX labels: soldier, kit, vehicle and weapon VoiceOverInfo and label lists") {
		LevelRun run = load_client("MP_007", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		CHECK(ca::read_partition_voice_over_labels(db, "characters/soldiers/mpsoldier") == std::vector<std::string>{ "Soldier" });
		const std::vector<std::pair<std::string, std::vector<std::string>>> kits{
			{ "gameplay/kits/ruassault", { "RU", "Assault" } }, { "gameplay/kits/ruengineer", { "RU", "Engineer" } },
			{ "gameplay/kits/rurecon", { "RU", "Recon" } }, { "gameplay/kits/rusupport", { "RU", "Support" } },
			{ "gameplay/kits/usassault", { "US", "Assault" } }, { "gameplay/kits/usengineer", { "US", "Engineer" } },
			{ "gameplay/kits/usrecon", { "US", "Recon" } }, { "gameplay/kits/ussupport", { "US", "Support" } },
		};
		for (const auto &[p_asset, p_expected] : kits) {
			CHECK(ca::read_partition_voice_over_labels(db, p_asset) == p_expected);
			std::vector<std::string> merged = { "Soldier" };
			merged.insert(merged.end(), p_expected.begin(), p_expected.end());
			CHECK(ca::read_soldier_voice_over_labels(db, "characters/soldiers/mpsoldier", "", p_asset) == merged);
			std::printf("audio.vo.install label %s: %s\n", p_asset.c_str(), ca::read_partition_voice_over_labels(db, p_asset).empty() ? "" : "read");
		}
		CHECK(ca::read_partition_voice_over_labels(db, "vehicles/t90/t90") == std::vector<std::string>{ "Tank" });
		CHECK(ca::read_partition_voice_over_labels(db, "weapons/m16a4/m16a4") == std::vector<std::string>{ "AssaultRifle" });
		CHECK(ca::read_partition_voice_over_labels(db, "no/such_partition").empty());
	}

	TEST_CASE("VO manager: EBX kit and weapon labels with actor fields drive OutOfAmmo line selection") {
		LevelRun run = load_client("MP_007", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		core::Result<ca::VoSystem> sys = ca::read_vo_system(db);
		REQUIRE(sys.ok());
		core::Result<ca::VoAsset> asset = ca::read_vo_logic_asset(db, "sound/vo/logic/autotriggers_mp");
		REQUIRE(asset.ok());
		const std::vector<std::string> us_labels =
				ca::read_soldier_voice_over_labels(db, "characters/soldiers/mpsoldier", "", "gameplay/kits/usassault");
		const std::vector<std::string> ru_labels =
				ca::read_soldier_voice_over_labels(db, "characters/soldiers/mpsoldier", "", "gameplay/kits/ruassault");
		const std::vector<std::string> rifle_labels = ca::read_partition_voice_over_labels(db, "weapons/m16a4/m16a4");
		struct Outcome {
			std::vector<host_ns::VoPlaybackRequest> starts;
			host_ns::VoiceOverContext ctx;
			int speaker_id = -1;
		};
		const auto run_case = [&](const std::vector<std::string> &p_speaker_labels, std::array<float, 3> p_speaker_pos,
				int p_ammo, int p_attempts) {
			FakeVoPlayback playback;
			host_ns::VoiceOverManager manager;
			manager.init(*sys, { *asset }, &playback);
			host_ns::VoiceOverContext &ctx = manager.context();
			host_ns::VoActorState local;
			local.team = 1;
			local.faction = 1;
			local.labels = us_labels;
			local.has_position = true;
			local.position = { 0.0f, 0.0f, 0.0f };
			local.has_squad = true;
			local.squad = 1;
			ctx.team_id = 1;
			ctx.faction_id = 1;
			ctx.local_player_object = ctx.set_actor(-1, local);
			host_ns::VoActorState speaker;
			speaker.team = 2;
			speaker.faction = 2;
			speaker.labels = p_speaker_labels;
			speaker.has_position = true;
			speaker.position = p_speaker_pos;
			speaker.has_weapon = true;
			speaker.weapon_labels = rifle_labels;
			speaker.has_ammo = true;
			speaker.ammo = p_ammo;
			const int speaker_id = ctx.set_actor(-1, speaker);
			host_ns::VoEventParams params;
			host_ns::VoValue sender;
			sender.type = ca::VoValueType::Object;
			sender.object = speaker_id;
			params.values["Sender"] = sender;
			for (int i = 0; i < p_attempts && playback.starts.empty(); ++i) {
				manager.submit_event(port_hash("OutOfAmmo"), params, false);
			}
			Outcome out;
			out.starts = playback.starts;
			out.ctx = ctx;
			out.speaker_id = speaker_id;
			return out;
		};
		const Outcome ru = run_case(ru_labels, { 10.0f, 0.0f, 0.0f }, 0, 256);
		REQUIRE(ru.starts.size() == 1);
		CHECK(ru.starts[0].wave == "sound/vo/common/ru/autotriggers/inform/vo_ru_mp_inform_outofammo");
		CHECK(ru.starts[0].patch == "sound/vo/vo_talk_mp");
		CHECK(ru.starts[0].wave_param_hash == 0xB2CBD1BEu);
		REQUIRE(ru.ctx.local_player_object >= 0);
		const host_ns::VoObject &local_obj = ru.ctx.objects[static_cast<size_t>(ru.ctx.local_player_object)];
		CHECK(local_obj.labels == us_labels);
		REQUIRE(local_obj.fields.count("Position") == 1);
		CHECK(local_obj.fields.at("Position").v[0] == doctest::Approx(0.0f));
		CHECK(ru.speaker_id != ru.ctx.local_player_object);
		const host_ns::VoObject &sp_obj = ru.ctx.objects[static_cast<size_t>(ru.speaker_id)];
		CHECK(sp_obj.labels == ru_labels);
		CHECK(sp_obj.fields.at("TeamId").i == 2);
		CHECK(sp_obj.fields.at("Position").v[0] == doctest::Approx(10.0f));
		REQUIRE(sp_obj.fields.count("CurrentWeapon") == 1);
		const int weapon_id = sp_obj.fields.at("CurrentWeapon").object;
		REQUIRE(weapon_id >= 0);
		const host_ns::VoObject &weapon_obj = ru.ctx.objects[static_cast<size_t>(weapon_id)];
		CHECK(weapon_obj.labels == rifle_labels);
		REQUIRE(weapon_obj.fields.count("Ammo") == 1);
		CHECK(weapon_obj.fields.at("Ammo").i == 0);
		const Outcome us = run_case(us_labels, { 10.0f, 0.0f, 0.0f }, 0, 256);
		REQUIRE(us.starts.size() == 1);
		CHECK(us.starts[0].wave == "sound/vo/en/mp/autotriggers/inform/vo_us_mp_inform_outofammo");
		const Outcome ammo = run_case(ru_labels, { 10.0f, 0.0f, 0.0f }, 5, 160);
		CHECK(ammo.starts.empty());
		const Outcome far = run_case(ru_labels, { 500.0f, 0.0f, 0.0f }, 0, 160);
		CHECK(far.starts.empty());
	}

	TEST_CASE("VO logic audio: gm_conquest ObjectiveTaken uses the speaker team against the local player team and faction") {
		LevelRun run = load_client("MP_011", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		const core::EbxInstance root = run.level->root();
		core::Result<host_ns::LogicAudio> audio_bind = host_ns::LogicAudio::bind(db, *run.logic->graph, &root, &run.logic->world);
		REQUIRE(audio_bind.ok());
		uint32_t node = core::gameplay::kNoLogicIndex;
		for (const uint32_t n : run.logic->graph->nodes_of_type(core::gameplay::LogicTypeId::VoiceOverEvent)) {
			if (vo_event_name(db, *run.logic->graph, n) == "ObjectiveTaken") {
				node = n;
				break;
			}
		}
		REQUIRE(node != core::gameplay::kNoLogicIndex);
		FakeVoPlayback playback;
		audio_bind->set_voice_playback(&playback);
		const auto run_case = [&](int p_local_team, uint8_t p_ctx_team) {
			playback.starts.clear();
			playback.released.clear();
			playback.active.clear();
			playback.values.clear();
			playback.next = 1;
			audio_bind->restart();
			host_ns::VoActor local;
			local.slot = 5;
			local.team = p_local_team;
			local.faction = p_local_team;
			local.kit_asset = p_local_team == 1 ? "gameplay/kits/usassault" : "gameplay/kits/ruassault";
			local.has_position = true;
			local.position = { 0.0f, 0.0f, 0.0f };
			local.weapon_asset = "weapons/m16a4/m16a4";
			local.has_ammo = true;
			local.ammo = 0;
			local.has_squad = true;
			local.squad = 2;
			local.squad_leader = true;
			audio_bind->set_local_actor(local);
			audio_bind->event(node, host_ns::kVoEventTrigger, 0, sim::logic::LogicContext{ -1, p_ctx_team });
			audio_bind->tick(1.0f / 60.0f, nullptr);
		};
		run_case(1, 1);
		REQUIRE(playback.starts.size() == 1);
		CHECK(playback.starts[0].wave == "sound/vo/en/mp/gamemode/conquest/radio/vo_us_mp_gm_conquest_inform_objective_taken_r");
		const host_ns::VoiceOverContext &us_ctx = audio_bind->voice_manager().context();
		REQUIRE(us_ctx.local_player_object >= 0);
		int us_speaker = -1;
		for (size_t i = 0; i < us_ctx.objects.size(); ++i) {
			if (static_cast<int>(i) != us_ctx.local_player_object && us_ctx.objects[i].kind == "Person") {
				us_speaker = static_cast<int>(i);
				break;
			}
		}
		REQUIRE(us_speaker >= 0);
		CHECK(us_speaker != us_ctx.local_player_object);
		CHECK(us_ctx.objects[static_cast<size_t>(us_speaker)].fields.at("TeamId").i == 1);
		CHECK(us_ctx.objects[static_cast<size_t>(us_ctx.local_player_object)].fields.at("TeamId").i == 1);
		CHECK(us_ctx.objects[static_cast<size_t>(us_speaker)].labels ==
				std::vector<std::string>{ "Soldier", "US", "Assault" });
		run_case(2, 2);
		REQUIRE(playback.starts.size() == 1);
		CHECK(playback.starts[0].wave == "sound/vo/common/ru/gamemode/conquest/radio/vo_ru_mp_gm_conquest_inform_objective_taken_r");
		run_case(1, 2);
		CHECK(playback.starts.empty());
		const host_ns::VoiceOverContext &cross_ctx = audio_bind->voice_manager().context();
		int cross_speaker = -1;
		for (size_t i = 0; i < cross_ctx.objects.size(); ++i) {
			if (static_cast<int>(i) != cross_ctx.local_player_object && cross_ctx.objects[i].kind == "Person") {
				cross_speaker = static_cast<int>(i);
				break;
			}
		}
		REQUIRE(cross_speaker >= 0);
		CHECK(cross_speaker != cross_ctx.local_player_object);
		const host_ns::VoObject &cross_sp = cross_ctx.objects[static_cast<size_t>(cross_speaker)];
		CHECK(cross_sp.fields.at("TeamId").i == 2);
		CHECK(cross_sp.labels == std::vector<std::string>{ "Soldier", "RU", "Assault" });
		REQUIRE(cross_sp.fields.count("CurrentWeapon") == 1);
		const int cross_weapon = cross_sp.fields.at("CurrentWeapon").object;
		REQUIRE(cross_weapon >= 0);
		const host_ns::VoObject &cross_w = cross_ctx.objects[static_cast<size_t>(cross_weapon)];
		CHECK(cross_w.labels == std::vector<std::string>{ "AssaultRifle" });
		REQUIRE(cross_w.fields.count("Ammo") == 1);
		CHECK(cross_w.fields.at("Ammo").i == 0);
		const host_ns::VoObject &cross_local = cross_ctx.objects[static_cast<size_t>(cross_ctx.local_player_object)];
		CHECK(cross_local.fields.at("TeamId").i == 1);
		CHECK(cross_local.labels == std::vector<std::string>{ "Soldier", "US", "Assault" });
		CHECK(cross_local.fields.at("Squad").i == 2);
		CHECK(cross_local.fields.at("SquadLeader").b);
		CHECK(cross_local.fields.at("Position").v[0] == doctest::Approx(0.0f));
	}

	TEST_CASE("VO manager: comrose ReplyYes selects self, spoken and vehicle branches from EBX labels and positions") {
		LevelRun run = load_client("MP_011", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		core::Result<ca::VoSystem> sys = ca::read_vo_system(db);
		REQUIRE(sys.ok());
		core::Result<ca::VoAsset> comrose = ca::read_vo_logic_asset(db, "sound/vo/logic/comrose");
		REQUIRE(comrose.ok());
		const std::vector<std::string> us_labels =
				ca::read_soldier_voice_over_labels(db, "characters/soldiers/mpsoldier", "", "gameplay/kits/usassault");
		const std::vector<std::string> ru_labels =
				ca::read_soldier_voice_over_labels(db, "characters/soldiers/mpsoldier", "", "gameplay/kits/ruassault");
		const std::vector<std::string> tank_labels = ca::read_partition_voice_over_labels(db, "vehicles/t90/t90");
		const auto run_case = [&](const std::vector<std::string> &p_local_labels, std::array<float, 3> p_local_pos,
				const std::vector<std::string> &p_speaker_labels, std::array<float, 3> p_speaker_pos,
				const std::vector<std::string> &p_vehicle_labels, bool p_same_actor, int p_local_team, int p_speaker_team) {
			FakeVoPlayback playback;
			host_ns::VoiceOverManager manager;
			manager.init(*sys, { *comrose }, &playback);
			host_ns::VoiceOverContext &ctx = manager.context();
			host_ns::VoActorState local;
			local.team = p_local_team;
			local.faction = p_local_team;
			local.labels = p_local_labels;
			local.has_position = true;
			local.position = p_local_pos;
			if (!p_vehicle_labels.empty()) {
				local.has_vehicle = true;
				local.vehicle_labels = p_vehicle_labels;
			}
			ctx.team_id = p_local_team;
			ctx.faction_id = p_local_team;
			ctx.local_player_object = ctx.set_actor(-1, local);
			int speaker_id = ctx.local_player_object;
			if (!p_same_actor) {
				host_ns::VoActorState speaker = local;
				speaker.team = p_speaker_team;
				speaker.faction = p_speaker_team;
				speaker.labels = p_speaker_labels;
				speaker.position = p_speaker_pos;
				speaker_id = ctx.set_actor(-1, speaker);
			}
			host_ns::VoEventParams params;
			host_ns::VoValue soldier;
			soldier.type = ca::VoValueType::Object;
			soldier.object = speaker_id;
			params.values["Soldier"] = soldier;
			manager.submit_event(port_hash("Comrose_ReplyYes"), params, false);
			return playback.starts.empty() ? std::string() : playback.starts[0].wave;
		};
		const std::array<float, 3> origin{ 0.0f, 0.0f, 0.0f };
		const std::array<float, 3> near{ 50.0f, 0.0f, 0.0f };
		const std::array<float, 3> far{ 200.0f, 0.0f, 0.0f };
		CHECK(run_case(us_labels, origin, us_labels, near, {}, false, 1, 1) == "sound/vo/en/mp/comrose/vo_us_mp_comrose_reply_yes");
		CHECK(run_case(us_labels, origin, ru_labels, near, {}, false, 1, 2) == "sound/vo/common/ru/comrose/vo_ru_mp_comrose_reply_yes");
		CHECK(run_case(us_labels, origin, us_labels, far, {}, false, 1, 1).empty());
		CHECK(run_case(ru_labels, origin, ru_labels, origin, {}, true, 2, 2) ==
				"sound/vo/en/mp/self/comrose/ru/vo_us_mp_self_ru_comrose_reply_yes");
		CHECK(run_case(ru_labels, origin, ru_labels, far, tank_labels, false, 2, 2) ==
				"sound/vo/en/mp/self/comrose/ru/vo_us_mp_self_ru_comrose_reply_yes");
		CHECK(run_case(ru_labels, origin, ru_labels, far, tank_labels, false, 2, 1).empty());
	}

	TEST_CASE("MP_007 Conquest: EndMusic SoundEntityData event creates a handle and forwards its hash") {
		LevelRun run = load_client("MP_007", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		const core::EbxInstance root = run.level->root();
		core::Result<host_ns::LogicAudio> audio_bind = host_ns::LogicAudio::bind(db, *run.logic->graph, &root, &run.logic->world);
		REQUIRE(audio_bind.ok());
		const uint32_t end_music_hash = 0xEE3CA4EBu;
		const int32_t port = static_cast<int32_t>(end_music_hash);
		uint32_t target = core::gameplay::kNoLogicIndex;
		for (const core::gameplay::LogicEdge &e : all_edges(*run.logic->graph)) {
			if (e.target != core::gameplay::kNoLogicIndex && e.target_port == port &&
					node_is(*run.logic->graph, e.target, core::gameplay::LogicTypeId::Sound)) {
				target = e.target;
				break;
			}
		}
		REQUIRE(target != core::gameplay::kNoLogicIndex);
		FakeSoundSystem fake;
		fake.with_backend = true;
		audio_bind->set_sound_audio(&fake);
		sim::logic::LogicRuntimeOptions ro;
		ro.immediate_properties = true;
		core::Result<sim::logic::LogicRuntime> rt = sim::logic::LogicRuntime::create(run.logic->graph, ro);
		REQUIRE(rt.ok());
		for (const auto &[node, p] : audio_bind->watch_ports()) {
			REQUIRE(rt->watch(node, p, sim::logic::LogicWatchKind::EventIn).ok());
		}
		REQUIRE(rt->watch(target, port, sim::logic::LogicWatchKind::EventIn).ok());
		const int32_t out_active = static_cast<int32_t>(host_ns::kSoundEntityEventActive);
		REQUIRE(rt->watch(target, out_active, sim::logic::LogicWatchKind::EventOut).ok());
		REQUIRE(rt->start().ok());
		audio_bind->restart();
		REQUIRE(rt->deliver_event(target, port, sim::logic::LogicContext{ 0, 1 }).ok());
		bool saw_active = false;
		for (int i = 0; i < 4; ++i) {
			REQUIRE(rt->step().ok());
			for (const sim::logic::LogicWatchHit &h : rt->watched()) {
				if (h.kind == sim::logic::LogicWatchKind::EventIn) {
					audio_bind->event(h.node, h.port, h.tick, h.context);
				} else if (h.node == target && h.port == out_active) {
					saw_active = true;
				}
			}
			audio_bind->tick(1.0f / 60.0f, &*rt);
		}
		REQUIRE(fake.created >= 1);
		REQUIRE(!fake.backends.empty());
		std::printf("audio.entities.install MP_007 CQ EndMusic target %u patch %s\n", target, fake.last_asset.patch.name.c_str());
		CHECK_FALSE(fake.last_asset.patch.name.empty());
		bool posted_end = false;
		for (const FakeBackend *b : fake.backends) {
			posted_end = posted_end || std::find(b->posted.begin(), b->posted.end(), end_music_hash) != b->posted.end();
		}
		CHECK(posted_end);
		CHECK(saw_active);
	}

	TEST_CASE("LogicSoundAudio prepares entity patches and plays a take wave through the mixer") {
		LevelRun run = load_client("MP_007", "ConquestLarge0");
		ba::MixerCore mixer(ba::MixerConfig{});
		ba::LogicSoundAudio audio;
		std::vector<std::string> report;
		audio.prepare(*run.mount->install, *run.level, mixer, ba::AudioTuning{}, 0, report);
		REQUIRE(!report.empty());
		std::printf("audio.vo.install %s\n", report.back().c_str());
		CHECK(audio.available());
		CHECK(audio.stats().compiled_patches > 0);
		CHECK(audio.stats().waves > 0);
		const core::EbxPartition *patch_part = run.level->db().partition_by_name("sound/ui/gameplay/hud_capping_flag");
		REQUIRE(patch_part != nullptr);
		core::Result<core::audio::SoundPatchInfo> info = core::audio::read_sound_patch_info(run.level->db(), patch_part->primary());
		REQUIRE(info.ok());
		core::audio::SoundEntityAsset asset;
		asset.valid = true;
		asset.is_patch = true;
		asset.patch = *info;
		host_ns::SoundEntityUpdate initial;
		initial.position = core::Vec3{ 1.0f, 2.0f, 3.0f };
		host_ns::SoundEntityBackendResult made = audio.make_backend(asset, initial);
		CHECK(made.created);
		REQUIRE(made.backend != nullptr);
		made.backend->update(initial);
		(void)made.backend->process_event(0x0DC0EFA5u);
		made.backend->set_play_state(false);
		made.backend->release();
		std::vector<float> mix(1600 * 2, 0.0f);
		mixer.mix(mix.data(), 1600);
		core::Result<core::audio::VoAsset> asset_read = core::audio::read_vo_logic_asset(run.level->db(), "sound/vo/logic/autotriggers_mp");
		REQUIRE(asset_read.ok());
		REQUIRE(!asset_read->dialogs.empty());
		const core::audio::VoDialogGroup &dg = asset_read->dialogs[0];
		REQUIRE(!dg.tracks.empty());
		REQUIRE(!dg.tracks[0].clips.empty());
		REQUIRE(!dg.tracks[0].clips[0].takes.empty());
		const core::audio::VoDialogTake &take = dg.tracks[0].clips[0].takes[0];
		host_ns::VoPlaybackRequest req;
		req.patch = dg.patch;
		req.wave_param_hash = dg.patch.find("radio") != std::string::npos ? 0x40BEC982u : 0xB2CBD1BEu;
		req.wave = take.wave;
		req.wave_partition = take.wave_partition;
		const uint64_t line = audio.start(req);
		const uint64_t mixer_handle_id = audio.mixer_handle(line);
		std::printf("audio.vo.install take wave %s mixer handle %llu bank %d\n", take.wave.c_str(), static_cast<unsigned long long>(mixer_handle_id),
				audio.vo_bank_ready() ? 1 : 0);
		CHECK(audio.vo_bank_ready());
		CHECK(mixer_handle_id != ba::kNoInstance);
		host_ns::VoPlaybackState state = audio.poll(line);
		CHECK(state.present);
		CHECK(state.state == 3);
		ba::MixerCutEvent cut;
		cut.handle = static_cast<ba::InstanceHandle>(mixer_handle_id);
		cut.kind = ba::MixerCutKind::Finish;
		audio.on_cut(cut);
		state = audio.poll(line);
		CHECK_FALSE(state.present);
		CHECK(audio.cut_seen(line));
		audio.release(line);
	}

	TEST_CASE("compiled patches expose their PublicEvents and PublicParameters as sound program inputs") {
		LevelRun run = load_client("MP_011", "ConquestLarge0");
		const core::EbxResolver &db = run.level->db();
		for (const char *name : { "sound/vo/vo_talk_mp", "sound/vo/vo_radio_mp", "sound/ui/gameplay/hud_capping_flag" }) {
			const core::EbxPartition *part = db.partition_by_name(name);
			REQUIRE(part != nullptr);
			core::Result<std::shared_ptr<const ca::SoundProgram>> compiled = ba::compile_patch_lenient(db, name);
			if (!compiled.ok()) {
				std::printf("compile %s failed: %s\n", name, compiled.error().message.c_str());
			}
			REQUIRE(compiled.ok());
			const std::shared_ptr<const ca::SoundProgram> &program = *compiled;
			const core::EbxInstance primary = part->primary();
			const std::optional<core::EbxInstance> graph = db.follow(primary.data(), "Graph");
			REQUIRE(graph.has_value());
			size_t public_events = 0, public_params = 0;
			for (const core::EbxInstance &ev : db.follow_all(graph->data(), "PublicEvents")) {
				const uint32_t hash = static_cast<uint32_t>(ev.get("NameHash") ? ev.get("NameHash")->as_i64().value_or(0) : 0);
				const bool found = std::any_of(program->inputs.begin(), program->inputs.end(),
						[&](const ca::SoundInput &in) { return in.event && in.name_hash == hash; });
				CHECK(found);
				++public_events;
			}
			for (const core::EbxInstance &prm : db.follow_all(graph->data(), "PublicParameters")) {
				const uint32_t hash = static_cast<uint32_t>(prm.get("NameHash") ? prm.get("NameHash")->as_i64().value_or(0) : 0);
				const bool found = std::any_of(program->inputs.begin(), program->inputs.end(),
						[&](const ca::SoundInput &in) { return !in.event && in.name_hash == hash; });
				CHECK(found);
				++public_params;
			}
			std::printf("audio.vo.install compiled %s: %zu inputs, %zu public events, %zu public parameters\n", name,
					program->inputs.size(), public_events, public_params);
			if (std::string_view(name).find("vo_") != std::string_view::npos) {
				CHECK(public_params >= 1);
				CHECK(public_events >= 1);
			}
		}
	}
}
