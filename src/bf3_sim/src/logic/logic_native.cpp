#include "bf3/sim/logic/logic_native.h"

#include <algorithm>
#include <string>

namespace bf3::sim::logic {

namespace gp = core::gameplay;
using gp::LogicTypeClass;
using T = LogicTypeId;
using D = NativePortDir;
using M = NativePortMeaning;

namespace {

constexpr int32_t id(std::string_view p_name) {
	return gp::logic_port_id(p_name);
}

struct Row {
	T type;
	D dir;
	int32_t port;
	M meaning;
	std::string_view name;
};

constexpr Row kSpawnerRows[] = {
	{ T::Unknown, D::PropertyIn, id("Enabled"), M::Enabled, "Enabled" },
	{ T::Unknown, D::EventIn, id("Enable"), M::Enable, "Enable" },
	{ T::Unknown, D::EventIn, id("Disable"), M::Disable, "Disable" },
	{ T::Unknown, D::EventIn, id("Spawn"), M::Spawn, "Spawn" },
	{ T::Unknown, D::EventIn, id("Destroy"), M::Destroy, "Destroy" },
	{ T::Unknown, D::EventOut, id("OnSpawned"), M::OnSpawned, "OnSpawned" },
	{ T::Unknown, D::EventOut, id("OnDestroyed"), M::OnDestroyed, "OnDestroyed" },
	{ T::Unknown, D::EventOut, id("OnPlayerEnter"), M::OnPlayerEnter, "OnPlayerEnter" },
	// INFERRED: the spawner property-out Conquest flag logic negates into Enabled is never published,
	// so it reads false. Settle: the port's name and its writer.
	{ T::Unknown, D::PropertyOut, native_id::kSpawnerUnknownOut, M::Recorded, "" },
};

std::vector<NativePortBinding> build_bindings() {
	std::vector<NativePortBinding> out;
	const auto add = [&](T p_type, D p_dir, int32_t p_port, M p_meaning, std::string_view p_name) { out.push_back({ p_type, p_dir, p_port, p_meaning, p_name }); };
	for (const T spawner : { T::CharacterSpawn, T::VehicleSpawn, T::AlternateSpawn }) {
		for (const Row &r : kSpawnerRows) {
			add(spawner, r.dir, r.port, r.meaning, r.name);
		}
	}
	add(T::CapturePoint, D::PropertyIn, id("Enabled"), M::Enabled, "Enabled");
	add(T::CapturePoint, D::EventIn, id("Enable"), M::Enable, "Enable");
	add(T::CapturePoint, D::EventOut, id("OnCaptured"), M::OnCaptured, "OnCaptured");
	add(T::CapturePoint, D::EventOut, id("OnLost"), M::OnLost, "OnLost");
	add(T::CapturePoint, D::PropertyOut, id("CurrentOwnerTeam"), M::OwnerTeam, "CurrentOwnerTeam");
	add(T::CapturePoint, D::LinkOut, native_id::kCaptureCharacterSpawnLink, M::LinkedSpawner, "");
	add(T::CapturePoint, D::LinkOut, native_id::kCaptureVehicleSpawnLink, M::Recorded, "");
	for (const T model : { T::StaticModel, T::BreakableModel }) {
		add(model, D::PropertyIn, id("Enabled"), M::Enabled, "Enabled");
		add(model, D::EventIn, id("Enable"), M::Enable, "Enable");
		add(model, D::EventIn, id("Disable"), M::Disable, "Disable");
		add(model, D::EventIn, id("Destroy"), M::Destroy, "Destroy");
		add(model, D::EventOut, id("OnDestroyed"), M::OnDestroyed, "OnDestroyed");
	}
	add(T::HumanPlayer, D::EventOut, id("OnPlayerEnter"), M::OnPlayerEnter, "OnPlayerEnter");
	add(T::PreRound, D::EventOut, id("StartRound"), M::RoundStarted, "StartRound");
	add(T::RoundOver, D::EventIn, id("RoundStarted"), M::RoundStarted, "RoundStarted");
	add(T::RoundOver, D::EventOut, id("OnRoundOver"), M::OnRoundOver, "OnRoundOver");
	add(T::GameInteraction, D::EventIn, id("Enable"), M::Enable, "Enable");
	add(T::GameInteraction, D::EventIn, id("Disable"), M::Disable, "Disable");
	// INFERRED: the unnamed GameInteraction input -686199110 is its activation. Settle: that port's name.
	add(T::GameInteraction, D::EventIn, -686199110, M::Activate, "");

	add(T::KillCounter, D::PropertyOut, id("Kills"), M::Kills, "Kills");
	add(T::KillCounter, D::PropertyOut, id("KillLimit"), M::KillLimit, "KillLimit");
	add(T::RoundOver, D::EventIn, id("TeamWins"), M::TeamWins, "TeamWins");
	add(T::RoundOver, D::EventIn, id("StopTime"), M::StopTime, "StopTime");
	add(T::HumanPlayer, D::EventIn, id("UnSpawnAllSoldiers"), M::UnSpawnAllSoldiers, "UnSpawnAllSoldiers");
	add(T::HumanPlayer, D::EventOut, id("OnPlayerSpawned"), M::OnPlayerSpawned, "OnPlayerSpawned");
	add(T::HumanPlayer, D::EventOut, id("OnPlayerDied"), M::OnPlayerDied, "OnPlayerDied");
	add(T::HumanPlayer, D::EventOut, id("OnSpectatorEnter"), M::OnSpectatorEnter, "OnSpectatorEnter");
	add(T::AutoTeam, D::EventIn, id("PlayerEnter"), M::PlayerEnter, "PlayerEnter");
	add(T::AutoTeam, D::EventIn, id("DisableAllowedToSpawnOn"), M::DisableAllowedToSpawnOn, "DisableAllowedToSpawnOn");
	add(T::InputRestriction, D::EventIn, id("Activate"), M::Activate, "Activate");
	add(T::InputRestriction, D::EventIn, id("Deactivate"), M::Deactivate, "Deactivate");
	add(T::LevelControl, D::EventIn, id("RestartLevel"), M::RestartLevel, "RestartLevel");
	add(T::PreRound, D::EventOut, id("EnablePlayerMovement"), M::EnablePlayerMovement, "EnablePlayerMovement");

	for (const T t : { T::CombatAreaTrigger, T::SurroundingGeometry, T::TicketCounter, T::LifeCounter, T::KillCounter, T::AutoTeam, T::Objective,
				 T::DamageAreaTrigger, T::ClearAreaTrigger, T::GeometryTrigger, T::UnderFireTrigger, T::FriendZone, T::Predestruction, T::LevelControl,
				 T::InputRestriction }) {
		add(t, D::PropertyIn, id("Enabled"), M::Enabled, "Enabled");
		add(t, D::EventIn, id("Enable"), M::Enable, "Enable");
		add(t, D::EventIn, id("Disable"), M::Disable, "Disable");
	}
	std::sort(out.begin(), out.end(), [](const NativePortBinding &a, const NativePortBinding &b) {
		return a.type != b.type ? a.type < b.type : (a.port != b.port ? a.port < b.port : a.dir < b.dir);
	});
	return out;
}

const std::vector<NativePortBinding> &bindings() {
	static const std::vector<NativePortBinding> table = build_bindings();
	return table;
}

bool is_native(LogicTypeId p_type) {
	return gp::logic_type_info(p_type).cls == LogicTypeClass::Native;
}

}

std::span<const NativePortBinding> native_ports(LogicTypeId p_type) {
	const std::vector<NativePortBinding> &all = bindings();
	const auto lo = std::lower_bound(all.begin(), all.end(), p_type, [](const NativePortBinding &b, LogicTypeId t) { return b.type < t; });
	auto hi = lo;
	while (hi != all.end() && hi->type == p_type) {
		++hi;
	}
	return std::span<const NativePortBinding>(lo, hi);
}

std::optional<NativePortBinding> native_port(LogicTypeId p_type, NativePortDir p_dir, int32_t p_port) {
	for (const NativePortBinding &b : native_ports(p_type)) {
		if (b.port == p_port && b.dir == p_dir) {
			return b;
		}
	}
	return std::nullopt;
}

struct LogicNativeStubs::State final : LogicNativeSink {
	std::shared_ptr<const gp::LogicGraph> graph;
	std::vector<std::optional<NativeStubState>> stubs;
	std::vector<NativeTimelineEntry> timeline;
	bool timeline_full = false;
	Tick tick = 0;
	struct Pending {
		Tick tick = 0;
		uint32_t node = 0;
		bool enabled = false;
	};
	std::vector<Pending> pending;

	void note(uint32_t p_node, NativeTimelineEntry::What p_what, int64_t p_value) {
		NativeTimelineEntry e;
		e.tick = tick;
		e.node = p_node;
		e.what = p_what;
		e.value = p_value;
		if (timeline.size() >= kMaxNativeTimelineEntries) {
			timeline_full = true;
			return;
		}
		timeline.push_back(e);
	}

	void set_enabled(uint32_t p_node, bool p_enabled) {
		NativeStubState &s = *stubs[p_node];
		if (s.enabled != p_enabled) {
			s.enabled = p_enabled;
			note(p_node, NativeTimelineEntry::What::Enabled, p_enabled ? 1 : 0);
		}
	}

	// STAND-IN: a native type with no handler keeps only its Enabled, owner and ticket state; its other ports are
	// recorded and dropped (Objective, GameInteraction, LifeCounter and others). Settle: build those natives.
	core::Status native(const LogicEffect &p_effect, LogicRuntime &r_runtime) override {
		const LogicEffect &e = p_effect;
		tick = r_runtime.tick();
		const gp::LogicGraph &g = *graph;
		if (e.node >= stubs.size() || !stubs[e.node]) {
			return core::make_error(
					"logic natives: effect into node " + std::to_string(e.node) + ", which is not native");
		}
		const LogicTypeId type = g.nodes()[e.node].type;
		const D dir = e.kind == LogicEffectKind::Property ? D::PropertyIn : D::EventIn;
		const std::optional<NativePortBinding> b = native_port(type, dir, e.port);
		const M meaning = b ? b->meaning : M::Recorded;
		NativeStubState &st = *stubs[e.node];
		switch (meaning) {
			case M::Enabled: {
				const LogicValue &v = e.value;
				const bool on = v.kind == LogicValue::Kind::Bool
						? v.b
						: (v.kind == LogicValue::Kind::Float ? v.f != 0.0 : v.i != 0);
				set_enabled(e.node, on);
				break;
			}
			case M::Enable:
				set_enabled(e.node, true);
				break;
			case M::Disable:
				set_enabled(e.node, false);
				break;
			// STAND-IN: Spawn answers OnSpawned at once and spawns nothing. Settle: build the spawners.
			case M::Spawn:
				++st.spawn_requests;
				note(e.node, NativeTimelineEntry::What::Spawned, 1);
				BF3_TRY(r_runtime.force_event(e.node, id("OnSpawned"), e.context));
				break;
			case M::Destroy:
				if (!st.destroyed) {
					st.destroyed = true;
					note(e.node, NativeTimelineEntry::What::Destroyed, 1);
				}
				break;
			case M::RoundStarted:
				note(e.node, NativeTimelineEntry::What::RoundOver, 0);
				break;
			default:
				note(e.node, NativeTimelineEntry::What::Input, e.port);
				break;
		}
		if (timeline_full) {
			return core::make_error("logic natives: the timeline holds more than " +
					std::to_string(kMaxNativeTimelineEntries) + " entries");
		}
		return core::Status::success();
	}
};

LogicNativeStubs::LogicNativeStubs(std::unique_ptr<State> p_state) :
		state_(std::move(p_state)) {}
LogicNativeStubs::LogicNativeStubs(LogicNativeStubs &&) noexcept = default;
LogicNativeStubs &LogicNativeStubs::operator=(LogicNativeStubs &&) noexcept = default;
LogicNativeStubs::~LogicNativeStubs() = default;

core::Result<LogicNativeStubs> LogicNativeStubs::create(std::shared_ptr<const gp::LogicGraph> p_graph) {
	if (!p_graph) {
		return core::make_error("logic natives: no graph");
	}
	auto state = std::make_unique<State>();
	state->graph = std::move(p_graph);
	const gp::LogicGraph &g = *state->graph;
	state->stubs.resize(g.nodes().size());
	const int32_t enabled = id("Enabled");
	for (uint32_t i = 0; i < g.nodes().size(); ++i) {
		const LogicTypeId type = g.nodes()[i].type;
		if (!is_native(type)) {
			continue;
		}
		NativeStubState s;
		const std::optional<LogicValue> e = g.param(i, enabled);
		s.enabled = e ? (e->kind == LogicValue::Kind::Bool ? e->b : e->i != 0) : true;
		if (type == T::CapturePoint) {
			if (const std::optional<LogicValue> owner = g.param(i, id("InitialOwnerTeam"))) {
				s.owner = static_cast<uint8_t>(std::clamp<int64_t>(owner->i, 0, 255));
			}
		} else if (type == T::TicketCounter) {
			if (const std::optional<LogicValue> t = g.param(i, id("InitialTicketCount"))) {
				s.tickets = t->i;
			}
		} else if (type == T::LifeCounter) {
			if (const std::optional<LogicValue> t = g.param(i, id("StartingLifeCount"))) {
				s.tickets = t->i;
			}
		}
		state->stubs[i] = s;
	}
	return LogicNativeStubs(std::move(state));
}

void LogicNativeStubs::attach(LogicRuntime &r_runtime) {
	r_runtime.set_native_sink(state_.get());
}

core::Status LogicNativeStubs::native(const LogicEffect &p_effect, LogicRuntime &r_runtime) {
	return state_->native(p_effect, r_runtime);
}

void LogicNativeStubs::release(Tick p_tick) {
	State &s = *state_;
	s.tick = p_tick;
	std::vector<State::Pending> later;
	for (const State::Pending &p : s.pending) {
		if (p.tick <= p_tick) {
			s.set_enabled(p.node, p.enabled);
		} else {
			later.push_back(p);
		}
	}
	s.pending.swap(later);
}

core::Status LogicNativeStubs::player_enter(uint32_t p_human_player, LogicContext p_player, LogicRuntime &r_runtime) {
	State &s = *state_;
	if (p_human_player >= s.stubs.size() || s.graph->nodes()[p_human_player].type != T::HumanPlayer) {
		return core::make_error("logic natives: player_enter on node " + std::to_string(p_human_player) + ", which is not a HumanPlayer");
	}
	return r_runtime.force_event(p_human_player, gp::logic_port::kOnPlayerEnter, p_player);
}

core::Status LogicNativeStubs::destroy(uint32_t p_node, LogicRuntime &r_runtime) {
	State &s = *state_;
	if (p_node >= s.stubs.size() || !s.stubs[p_node]) {
		return core::make_error("logic natives: destroy on node " + std::to_string(p_node) + ", which is not native");
	}
	NativeStubState &st = *s.stubs[p_node];
	if (!st.destroyed) {
		st.destroyed = true;
		s.note(p_node, NativeTimelineEntry::What::Destroyed, 1);
	}
	return r_runtime.force_event(p_node, gp::logic_port::kOnDestroyed, LogicContext{});
}

core::Status LogicNativeStubs::capture(uint32_t p_capture_point, uint8_t p_team, LogicRuntime &r_runtime) {
	State &s = *state_;
	const gp::LogicGraph &g = *s.graph;
	if (p_capture_point >= s.stubs.size() || g.nodes()[p_capture_point].type != T::CapturePoint) {
		return core::make_error("logic natives: capture on node " + std::to_string(p_capture_point) + ", which is not a CapturePoint");
	}
	NativeStubState &st = *s.stubs[p_capture_point];
	if (st.owner == p_team) {
		return core::Status::success();
	}
	const uint8_t previous = st.owner;
	st.owner = p_team;
	s.note(p_capture_point, NativeTimelineEntry::What::Owner, p_team);
	if (previous != 0) {
		LogicContext lost;
		lost.team = previous;
		BF3_TRY(r_runtime.force_event(p_capture_point, gp::logic_port::kOnLost, lost));
	}
	LogicContext captured;
	captured.team = p_team;
	BF3_TRY(r_runtime.force_event(p_capture_point, gp::logic_port::kOnCaptured, captured));

	const int32_t team_field = id("Team");
	for (const gp::LogicEdge &e : g.links_from(p_capture_point)) {
		if (e.source_port != native_id::kCaptureCharacterSpawnLink || g.nodes()[e.target].type != T::CharacterSpawn || !s.stubs[e.target]) {
			continue;
		}
		const std::optional<LogicValue> team = g.param(e.target, team_field);
		const bool own = team && team->i == p_team;
		// STAND-IN: the stub opens the point's own character spawners of the owner's Team a tick after an owner change,
		// not by notes M-CQ3 1's LockedTeam rule at the pole's top and bottom. Settle: M-CQ3 1.
		s.pending.push_back({ s.tick + 1, e.target, own });
	}
	return core::Status::success();
}

std::optional<NativeStubState> LogicNativeStubs::state(uint32_t p_node) const {
	if (p_node >= state_->stubs.size()) {
		return std::nullopt;
	}
	return state_->stubs[p_node];
}

std::span<const NativeTimelineEntry> LogicNativeStubs::timeline() const {
	return state_->timeline;
}

}
