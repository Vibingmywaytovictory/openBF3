#include <doctest/doctest.h>

#include "bf3/core/util/splitmix64.h"
#include "bf3/net/bit_stream.h"
#include "bf3/net/protocol.h"
#include "bf3/net/weapons_wire.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace net = bf3::net;
namespace sim = bf3::sim;
namespace sw = bf3::sim::weapons;

namespace {

constexpr size_t kMutations = 600000;
constexpr size_t kRandoms = 300000;

struct Rng {
	uint64_t s;
	explicit Rng(uint64_t p_seed) :
			s(p_seed) {}
	uint64_t next() { return bf3::core::splitmix64_next(s); }
	uint32_t below(uint32_t p_n) { return p_n == 0 ? 0 : uint32_t(next() % p_n); }
	float uniform(float p_lo, float p_hi) { return p_lo + (p_hi - p_lo) * float(double(next() >> 11) / 9007199254740992.0); }
};

const net::ShotQuantization kFrame{ { -2048.0f, -512.0f, -2048.0f } };

constexpr std::array<net::MessageType, 40> kTypes = {
	net::MessageType::Snapshot,
	net::MessageType::CommandPacket,
	net::MessageType::SnapshotOthers,
	net::MessageType::ShotEvents,
	net::MessageType::Hello,
	net::MessageType::MatchInfo,
	net::MessageType::Ready,
	net::MessageType::Spawned,
	net::MessageType::Loading,
	net::MessageType::Kick,
	net::MessageType::Bye,
	net::MessageType::CombatEvents,
	net::MessageType::KitSelect,
	net::MessageType::Debug,
	net::MessageType::DebugReport,
	net::MessageType::MatchState,
	net::MessageType::PlayerList,
	net::MessageType::SpawnRequest,
	net::MessageType::SuicideRequest,
	net::MessageType::LoadoutRequest,
	net::MessageType::SoldierGear,
	net::MessageType::Mismatch,
	net::MessageType::RoundOverInfo,
	net::MessageType::Prepare,
	net::MessageType::LevelChange,
	net::MessageType::LogicEvents,
	net::MessageType::FullSync,
	net::MessageType::LogicDelta,
	net::MessageType::SquadRequest,
	net::MessageType::SquadOrder,
	net::MessageType::Deployables,
	net::MessageType::SpotRequest,
	net::MessageType::OrderRequest,
	net::MessageType::SpotStates,
	net::MessageType::OrderNotice,
	net::MessageType::ConquestState,
	net::MessageType::SpawnAnswer,
	net::MessageType::VehicleStates,
	net::MessageType::FocusPointRequest,
	net::MessageType::TreeStates,
};

const char *type_name(net::MessageType p_type) {
	switch (p_type) {
		case net::MessageType::Snapshot:
			return "Snapshot";
		case net::MessageType::CommandPacket:
			return "CommandPacket";
		case net::MessageType::SnapshotOthers:
			return "SnapshotOthers";
		case net::MessageType::ShotEvents:
			return "ShotEvents";
		case net::MessageType::Hello:
			return "Hello";
		case net::MessageType::MatchInfo:
			return "MatchInfo";
		case net::MessageType::Ready:
			return "Ready";
		case net::MessageType::Spawned:
			return "Spawned";
		case net::MessageType::Loading:
			return "Loading";
		case net::MessageType::Kick:
			return "Kick";
		case net::MessageType::Bye:
			return "Bye";
		case net::MessageType::CombatEvents:
			return "CombatEvents";
		case net::MessageType::KitSelect:
			return "KitSelect";
		case net::MessageType::Debug:
			return "Debug";
		case net::MessageType::DebugReport:
			return "DebugReport";
		case net::MessageType::MatchState:
			return "MatchState";
		case net::MessageType::PlayerList:
			return "PlayerList";
		case net::MessageType::SpawnRequest:
			return "SpawnRequest";
		case net::MessageType::SuicideRequest:
			return "SuicideRequest";
		case net::MessageType::LoadoutRequest:
			return "LoadoutRequest";
		case net::MessageType::SoldierGear:
			return "SoldierGear";
		case net::MessageType::Mismatch:
			return "Mismatch";
		case net::MessageType::RoundOverInfo:
			return "RoundOverInfo";
		case net::MessageType::Prepare:
			return "Prepare";
		case net::MessageType::LevelChange:
			return "LevelChange";
		case net::MessageType::LogicEvents:
			return "LogicEvents";
		case net::MessageType::FullSync:
			return "FullSync";
		case net::MessageType::LogicDelta:
			return "LogicDelta";
		case net::MessageType::SquadRequest:
			return "SquadRequest";
		case net::MessageType::SquadOrder:
			return "SquadOrder";
		case net::MessageType::Deployables:
			return "Deployables";
		case net::MessageType::SpotRequest:
			return "SpotRequest";
		case net::MessageType::OrderRequest:
			return "OrderRequest";
		case net::MessageType::SpotStates:
			return "SpotStates";
		case net::MessageType::OrderNotice:
			return "OrderNotice";
		case net::MessageType::ConquestState:
			return "ConquestState";
		case net::MessageType::SpawnAnswer:
			return "SpawnAnswer";
		case net::MessageType::VehicleStates:
			return "VehicleStates";
		case net::MessageType::FocusPointRequest:
			return "FocusPointRequest";
		case net::MessageType::TreeStates:
			return "TreeStates";
	}
	return "?";
}

size_t type_index(net::MessageType p_type) {
	for (size_t i = 0; i < kTypes.size(); ++i) {
		if (kTypes[i] == p_type) {
			return i;
		}
	}
	return kTypes.size();
}

enum class Verdict { Refused, Stable, Unstable };

template <class Decode, class Encode>
Verdict check(std::span<const uint8_t> p_bytes, Decode &&p_decode, Encode &&p_encode) {
	auto a = p_decode(p_bytes);
	if (!a) {
		return Verdict::Refused;
	}
	bool lossless = true;
	const std::vector<uint8_t> e1 = p_encode(*a, lossless);
	auto b = p_decode(e1);
	if (!b || !lossless) {
		return Verdict::Unstable;
	}
	bool again = true;
	const std::vector<uint8_t> e2 = p_encode(*b, again);
	return e1 == e2 && again ? Verdict::Stable : Verdict::Unstable;
}

Verdict decode_as(net::MessageType p_type, std::span<const uint8_t> p_bytes) {
	switch (p_type) {
		case net::MessageType::Snapshot:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_snapshot(p); },
					[&](const net::Snapshot &p_m, bool &r_lossless) {
						size_t dropped = 0;
						std::vector<uint8_t> e = net::encode_snapshot(p_m, &dropped);

						r_lossless = dropped == 0 || p_bytes.size() > net::kMaxDatagramBytes;
						return e;
					});
		case net::MessageType::CommandPacket:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_command_packet(p); },
					[](const net::CommandPacket &p_m, bool &) { return net::encode_command_packet(p_m); });
		case net::MessageType::SnapshotOthers:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_snapshot_others(p); },
					[](const net::SnapshotOthers &p_m, bool &r_lossless) {
						size_t dropped = 0;
						std::vector<uint8_t> e = net::encode_snapshot_others(p_m, &dropped);
						r_lossless = dropped == 0;
						return e;
					});
		case net::MessageType::ShotEvents:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_shot_events(p, kFrame); },
					[](const net::ShotEvents &p_m, bool &r_lossless) {
						size_t dropped = 0;
						const net::ShotQuantization frame{ kFrame.origin_min, p_m.position_bits };
						std::vector<uint8_t> e = net::encode_shot_events(p_m, frame, { 3.0f, 60.0f, -7.0f }, &dropped);
						r_lossless = dropped == 0;
						return e;
					});
		case net::MessageType::Hello:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_hello(p); },
					[](const net::Hello &p_m, bool &) { return net::encode_hello(p_m); });
		case net::MessageType::MatchInfo:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_match_info(p); },
					[](const net::MatchInfo &p_m, bool &) { return net::encode_match_info(p_m); });
		case net::MessageType::Ready:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_ready(p); },
					[](const net::Ready &p_m, bool &) { return net::encode_ready(p_m); });
		case net::MessageType::Spawned:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_spawned(p); },
					[](const net::Spawned &p_m, bool &) { return net::encode_spawned(p_m); });
		case net::MessageType::Loading:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_loading(p); },
					[](const net::Loading &p_m, bool &) { return net::encode_loading(p_m); });
		case net::MessageType::Kick:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_kick(p); },
					[](const net::Kick &p_m, bool &) { return net::encode_kick(p_m); });
		case net::MessageType::Bye:

			return p_bytes.size() == 1 && p_bytes[0] == uint8_t(net::MessageType::Bye) ? Verdict::Stable : Verdict::Refused;
		case net::MessageType::CombatEvents:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_combat_events(p, kFrame); },
					[](const net::CombatEvents &p_m, bool &r_lossless) {
						size_t clamped = 0;
						const net::ShotQuantization frame{ kFrame.origin_min, p_m.position_bits };
						std::vector<uint8_t> e = net::encode_combat_events(p_m, frame, &clamped);
						r_lossless = clamped == 0;
						return e;
					});
		case net::MessageType::KitSelect:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_kit_select(p); },
					[](const net::KitSelect &p_m, bool &) { return net::encode_kit_select(p_m); });
		case net::MessageType::Debug:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_debug(p); },
					[](const net::DebugRequest &p_m, bool &) { return net::encode_debug(p_m); });
		case net::MessageType::DebugReport:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_debug_report(p); },
					[](const net::DebugReport &p_m, bool &) { return net::encode_debug_report(p_m); });
		case net::MessageType::MatchState:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_match_state(p); },
					[](const net::MatchState &p_m, bool &) { return net::encode_match_state(p_m); });
		case net::MessageType::PlayerList:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_player_list(p); },
					[](const net::PlayerList &p_m, bool &r_lossless) {
						size_t clamped = 0;
						std::vector<uint8_t> e = net::encode_player_list(p_m, &clamped);
						r_lossless = clamped == 0;
						return e;
					});
		case net::MessageType::SpawnRequest:
			return check(p_bytes, [](std::span<const uint8_t> p) { return net::decode_spawn_request(p); },
					[](const net::SpawnRequest &p_m, bool &) { return net::encode_spawn_request(p_m); });
		case net::MessageType::SuicideRequest:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_suicide_request(p); },
					[](const net::SuicideRequest &, bool &) { return net::encode_suicide_request(); });
		case net::MessageType::LoadoutRequest:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_loadout_request(p); },
					[](const net::LoadoutRequest &p_m, bool &) { return net::encode_loadout_request(p_m); });
		case net::MessageType::SoldierGear:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_soldier_gear(p); },
					[](const net::SoldierGear &p_m, bool &) { return net::encode_soldier_gear(p_m); });
		case net::MessageType::Mismatch:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_mismatch(p); },
					[](const net::Mismatch &p_m, bool &) { return net::encode_mismatch(p_m); });
		case net::MessageType::RoundOverInfo:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_round_over_info(p); },
					[](const net::RoundOverInfo &p_m, bool &) { return net::encode_round_over_info(p_m); });
		case net::MessageType::Prepare:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_prepare(p); },
					[](const net::Prepare &p_m, bool &) { return net::encode_prepare(p_m); });
		case net::MessageType::LevelChange:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_level_change(p); },
					[](const net::LevelChange &p_m, bool &) { return net::encode_level_change(p_m); });
		case net::MessageType::LogicEvents:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_logic_events(p); },
					[](const net::LogicEvents &p_m, bool &r_lossless) {
						size_t dropped = 0;
						std::vector<uint8_t> e = net::encode_logic_events(p_m, &dropped);
						r_lossless = dropped == 0;
						return e;
					});
		case net::MessageType::FullSync:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_full_sync(p); },
					[](const net::FullSync &p_m, bool &) { return net::encode_full_sync(p_m); });
		case net::MessageType::LogicDelta:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_logic_delta(p); },
					[](const net::LogicDelta &p_m, bool &r_lossless) {
						size_t dropped = 0;
						std::vector<uint8_t> e = net::encode_logic_delta(p_m, &dropped);
						r_lossless = dropped == 0;
						return e;
					});
		case net::MessageType::SquadRequest:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_squad_request(p); },
					[](const net::SquadRequest &p_m, bool &) { return net::encode_squad_request(p_m); });
		case net::MessageType::SquadOrder:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_squad_order(p); },
					[](const net::SquadOrder &p_m, bool &) { return net::encode_squad_order(p_m); });
		case net::MessageType::Deployables:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_deployables(p); },
					[](const net::Deployables &p_m, bool &) { return net::encode_deployables(p_m); });
		case net::MessageType::SpotRequest:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_spot_request(p); },
					[](const net::SpotRequest &p_m, bool &) { return net::encode_spot_request(p_m); });
		case net::MessageType::OrderRequest:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_order_request(p); },
					[](const net::OrderRequest &p_m, bool &) { return net::encode_order_request(p_m); });
		case net::MessageType::SpotStates:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_spot_states(p); },
					[](const net::SpotStates &p_m, bool &) { return net::encode_spot_states(p_m); });
		case net::MessageType::OrderNotice:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_order_notice(p); },
					[](const net::OrderNotice &p_m, bool &) { return net::encode_order_notice(p_m); });
		case net::MessageType::ConquestState:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_conquest_state(p); },
					[](const net::ConquestState &p_m, bool &) { return net::encode_conquest_state(p_m); });
		case net::MessageType::SpawnAnswer:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_spawn_answer(p); },
					[](const net::SpawnAnswer &p_m, bool &) { return net::encode_spawn_answer(p_m); });
		case net::MessageType::VehicleStates:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_vehicle_states(p); },
					[](const net::VehicleStates &p_m, bool &) { return net::encode_vehicle_states(p_m); });
		case net::MessageType::FocusPointRequest:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_focus_point_request(p); },
					[](const net::FocusPointRequest &p_m, bool &) { return net::encode_focus_point_request(p_m); });
		case net::MessageType::TreeStates:
			return check(
					p_bytes, [](std::span<const uint8_t> p) { return net::decode_tree_states(p); },
					[](const net::TreeStates &p_m, bool &) { return net::encode_tree_states(p_m); });
	}
	return Verdict::Refused;
}

sim::Vec3 unit_vector(Rng &r_rng) {
	for (;;) {
		const float x = r_rng.uniform(-1, 1), y = r_rng.uniform(-1, 1), z = r_rng.uniform(-1, 1);
		const float n = std::sqrt(x * x + y * y + z * z);
		if (n > 0.1f && n <= 1.0f) {
			return { x / n, y / n, z / n };
		}
	}
}

sim::SoldierState sample_state(Rng &r_rng, sim::Tick p_tick) {
	sim::SoldierState s;
	s.tick = p_tick;
	s.life = r_rng.below(1000) + 1;
	s.position = { r_rng.uniform(-300, 300), r_rng.uniform(50, 80), r_rng.uniform(-300, 300) };
	s.velocity = { r_rng.uniform(-7, 7), r_rng.uniform(-20, 4), r_rng.uniform(-7, 7) };
	s.ground_normal = { 0.0f, 1.0f, 0.0f };
	s.yaw = uint16_t(r_rng.next());
	s.pitch = int16_t(int32_t(r_rng.below(2 * 8191 + 1)) - 8191);
	s.pose = sim::Pose(r_rng.below(3));
	s.target_pose = sim::Pose(r_rng.below(3));
	s.mode = sim::MoveMode(r_rng.below(uint32_t(sim::kMoveModeCount)));
	s.flags = uint16_t(r_rng.below(64));
	s.health = r_rng.uniform(0, 100);
	return s;
}

net::WeaponsWire sample_weapons(Rng &r_rng) {
	net::WeaponsWire w;
	w.next_shot_index = uint32_t(r_rng.next());
	w.active = 1;
	w.pending = 6;
	w.events = uint32_t(r_rng.below(1u << 16));
	w.sprint_recover_until = net::kWeaponsWireTimeZero;
	for (uint8_t i : { uint8_t(0), uint8_t(1), uint8_t(6), uint8_t(7) }) {
		w.slots[i].def = uint16_t(r_rng.below(40));
		w.slots[i].magazine = int32_t(r_rng.below(31));
		w.slots[i].reserve = int32_t(r_rng.below(200));
		net::WeaponTimersWire &t = i == 1 ? w.timers[0] : i == 6 ? w.timers[1] : w.idle[i];
		t.slot = i;
		t.phase = sw::WeaponPhase(r_rng.below(8));
		t.phase_start = -int32_t(r_rng.below(1000000));
		t.phase_end = int32_t(r_rng.below(1000000));
		t.next_shot_time = net::kWeaponsWireTimeZero;
		t.hold_start = -int32_t(r_rng.below(100000));
		t.sway.dispersion = r_rng.uniform(0, 4);
		const float pitch = r_rng.uniform(-1, 1);
		const float yaw = r_rng.uniform(-1, 1);
		if (i == 1) {
			t.sway.recoil_pitch = pitch * 0.05f;
			t.sway.recoil_yaw = yaw * 0.05f;
		}
	}
	return w;
}

net::OtherSoldier sample_other(Rng &r_rng, uint8_t p_slot, sim::Tick p_tick) {
	net::OtherSoldier o = net::quantize_other(p_slot, sample_state(r_rng, p_tick));
	net::set_other_weapon(o, uint16_t(r_rng.below(260)), sw::WeaponPhase(r_rng.below(8)), (r_rng.next() & 1) != 0, (r_rng.next() & 1) != 0,
			uint32_t(r_rng.next()), uint32_t(r_rng.next()));
	return o;
}

net::RemoteShot sample_shot(Rng &r_rng, uint8_t p_slot, uint32_t p_index, sim::Tick p_tick) {
	net::RemoteShot s;
	s.slot = p_slot;
	s.shot_index = p_index;
	s.def = uint16_t(r_rng.below(net::kMaxWireDefs));
	s.time = sw::tick_start(p_tick - 1) + int64_t(r_rng.next() % uint64_t(2 * sw::kTimeUnitsPerTick));
	s.origin = { r_rng.uniform(-300, 300), r_rng.uniform(-50, 120), r_rng.uniform(-300, 300) };
	s.direction = unit_vector(r_rng);
	s.pellets = r_rng.below(3) == 0 ? uint8_t(1 + r_rng.below(64)) : uint8_t(1);
	s.tracer = r_rng.below(2) == 0;
	if (s.tracer) {
		s.aim = unit_vector(r_rng);
	}
	if (s.pellets > 1) {
		s.pellet_cone = r_rng.uniform(0, 90);
	}
	if (r_rng.below(3) == 0) {
		s.power = r_rng.uniform(0, 10);
	}
	return s;
}

struct Sample {
	net::MessageType type;
	std::string name;
	std::vector<uint8_t> bytes;
};

std::vector<Sample> samples() {
	Rng rng(0x5EED);
	std::vector<Sample> out;
	const sim::Tick tick = 54321;
	{
		net::Snapshot s;
		s.seq = 777;
		s.server_tick = tick;
		s.applied_sequence = 999;
		s.own = sample_state(rng, tick);
		s.own_weapons = sample_weapons(rng);
		for (uint8_t i = 1; i <= 10; ++i) {
			s.others.push_back(sample_other(rng, i, tick));
		}
		out.push_back({ net::MessageType::Snapshot, "Snapshot", net::encode_snapshot(s) });
		s.own.reset();
		s.own_weapons.reset();
		out.push_back({ net::MessageType::Snapshot, "Snapshot (no own)", net::encode_snapshot(s) });
		s.removed = { 11, 40, 127 };
		out.push_back({ net::MessageType::Snapshot, "Snapshot (v5 removed)", net::encode_snapshot(s) });
	}
	{
		net::CommandPacket p;
		p.newest_snapshot = 777;
		p.snapshot_ack_bits = 0xF0F0F0F0u;
		p.others_ack_bits = 0x0F0F0F0Fu;
		p.count = 4;
		for (uint32_t i = 0; i < 4; ++i) {
			sim::Command &c = p.commands[i];
			c.tick = 5000 - i;
			c.sequence = 900 - i;
			c.buttons = uint32_t(rng.next()) & sim::buttons::kWireMask;
			c.yaw = uint16_t(rng.next());
			c.view_back_q8 = uint16_t(rng.next());
			c.view_quality = uint8_t(rng.below(4));
			c.view_seq8 = uint8_t(rng.next());
		}
		p.commands[2] = p.commands[1];
		p.commands[2].tick = 4998;
		p.commands[2].sequence = 898;
		out.push_back({ net::MessageType::CommandPacket, "CommandPacket", net::encode_command_packet(p) });
	}
	{
		net::SnapshotOthers so;
		so.seq = 778;
		so.server_tick = tick;
		for (uint8_t i = 50; i < 70; ++i) {
			so.others.push_back(sample_other(rng, i, tick));
		}
		out.push_back({ net::MessageType::SnapshotOthers, "SnapshotOthers", net::encode_snapshot_others(so) });
	}
	{
		net::ShotEvents se;
		se.server_tick = tick;
		for (uint32_t i = 0; i < 24; ++i) {
			se.shots.push_back(sample_shot(rng, uint8_t(1 + i % 5), 100 + i * (i % 7 == 6 ? 30 : 1), tick));
		}
		out.push_back({ net::MessageType::ShotEvents, "ShotEvents", net::encode_shot_events(se, kFrame, {}) });
	}
	out.push_back({ net::MessageType::Hello, "Hello",
			net::encode_hello({ net::kProtocolVersion, 0x5EED5EED5EED5EEDull, "fuzz\xC3\xA9" }) });
	{
		net::MatchInfo mi;
		mi.level = "MP_Subway";
		mi.mode = "TeamDeathMatch0";
		mi.slot = 5;
		mi.server_tick = tick;
		mi.source_digest = bf3::core::Sha256Digest{};
		mi.motor_hash = rng.next();
		mi.match_seed = rng.next();
		mi.weapon_hash = rng.next();
		mi.weapon_flags = net::weapon_flags::kInfiniteMagazine;
		mi.kit_hash = rng.next();
		mi.max_rewind_ticks = 21;
		out.push_back({ net::MessageType::MatchInfo, "MatchInfo", net::encode_match_info(mi) });
		mi.logic_digest = rng.next();
		mi.rules_flags = net::rules_flags::kTdm | net::rules_flags::kDeployScreen | net::rules_flags::kRevive;
		out.push_back({ net::MessageType::MatchInfo, "MatchInfo (v3 rules)", net::encode_match_info(mi) });
		out.push_back({ net::MessageType::Ready, "Ready", net::encode_ready({ mi.source_digest }) });
		mi.phase = net::MatchPhase::LevelChange;
		mi.sim_digest = 0x0123456789ABCDEFull;
		mi.round_id = 9;
		mi.next = net::NextLevel{ "MP_011", "TeamDeathMatch0", mi.source_digest, 0xFEDCBA9876543210ull };
		out.push_back({ net::MessageType::MatchInfo, "MatchInfo (v4 next)", net::encode_match_info(mi) });
		out.push_back({ net::MessageType::Ready, "Ready (v4 digests)",
				net::encode_ready({ mi.source_digest, net::ComponentDigests{ 11, 12, 13, 14, 15, 16 } }) });
	}
	{
		net::Spawned sp{ 5, 17, sample_state(rng, tick) };
		sp.kit = 3;
		sp.team = 2;
		out.push_back({ net::MessageType::Spawned, "Spawned", net::encode_spawned(sp) });
		sp.revived = true;
		out.push_back({ net::MessageType::Spawned, "Spawned (revived)", net::encode_spawned(sp) });
	}
	out.push_back(
			{ net::MessageType::Loading, "Loading", net::encode_loading({ 2, 4, 500, net::LoadWarmth::Cold, 40 }) });
	out.push_back({ net::MessageType::Kick, "Kick", net::encode_kick({ "protocol 3 (server 4)" }) });
	out.push_back({ net::MessageType::Kick, "Kick (v4 reason)",
			net::encode_kick({ "weapon table mismatch", net::KickReason::Weapon }) });
	out.push_back({ net::MessageType::Bye, "Bye", net::encode_bye() });
	{
		net::CombatEvents c;
		c.server_tick = tick;
		for (uint32_t i = 0; i < 6; ++i) {
			net::HitEvent h;
			h.victim = uint8_t(rng.below(128));
			h.shooter = uint8_t(rng.below(128));
			h.shot_index = uint32_t(rng.next());
			h.pellet = uint8_t(rng.below(64));
			h.zone = sw::HitZone(rng.below(4));
			h.damage = rng.uniform(0, 100);
			h.health_after = rng.uniform(0, 100);
			h.position = { rng.uniform(-100, 100), rng.uniform(0, 100), rng.uniform(-100, 100) };
			h.normal = unit_vector(rng);
			h.time = sw::tick_start(tick - rng.below(3)) + 77;
			c.hits.push_back(h);
		}
		net::DeathEvent d;
		d.victim = 3;
		d.killer = 3;
		d.time = sw::tick_start(tick);
		c.deaths.push_back(d);
		d.def = 7;
		d.killer = 9;
		d.headshot = true;
		c.deaths.push_back(d);
		net::DetonationWire det;
		det.shooter = 9;
		det.shot_index = 1234;
		det.def = 12;
		det.time = sw::tick_start(tick) + 5;
		det.position = { 1, 2, 3 };
		det.normal = { 0, 1, 0 };
		c.detonations.push_back(det);
		out.push_back({ net::MessageType::CombatEvents, "CombatEvents", net::encode_combat_events(c, kFrame) });
		c.deaths[1].respawn_tick = tick + 600;
		c.deaths[1].revive_until = tick + 300;
		c.deaths[1].killer_health = 42.5f;
		c.revives.push_back({ 9, 3, tick });
		c.revives.push_back({ 11, 12, tick - 2 });
		out.push_back({ net::MessageType::CombatEvents, "CombatEvents (v3)", net::encode_combat_events(c, kFrame) });
	}
	out.push_back({ net::MessageType::KitSelect, "KitSelect", net::encode_kit_select({ 2, 1 }) });
	{
		net::DebugRequest dr;
		dr.kind = net::DebugKind::SpawnTarget;
		dr.id = 9;
		dr.position = { 1.5f, 70.25f, -20.0f };
		dr.yaw = 16384;
		dr.slot = 33;
		dr.pose = sim::Pose::Crouch;
		out.push_back({ net::MessageType::Debug, "Debug", net::encode_debug(dr) });
	}
	{
		net::DebugReport rep;
		rep.id = 9;
		rep.ok = true;
		rep.text = "trace";
		rep.sweep.push_back({ 0, true, { 1, 2, 3 }, { 1, 2.01f, 3 }, 0.01f, 0.0f, 0.02f, true, false });
		net::TargetInfoRow row;
		row.slot = 4;
		row.target.capsule_count = 2;
		row.target.bound_radius = 1;
		row.target.capsules[1].radius = 0.2f;
		rep.targets.push_back(row);
		for (uint32_t i = 0; i < 3; ++i) {
			rep.trace.push_back(sample_state(rng, 7000 + i));
			net::TraceGunplayTick g;
			g.tick = 7000 + i;
			sw::ShotEvent s;
			s.shot_index = i;
			s.player_slot = 5;
			s.direction = { 0, 0, 1 };
			g.shots.push_back(s);
			g.projectiles.push_back({ 1, 2, 3 });
			g.projectile_shots.push_back(i);
			sw::DamageEvent dmg;
			dmg.amount = 20;
			g.damage.push_back(dmg);
			g.detonations.push_back({});
			g.deaths.push_back({ 1, 5, i });
			rep.trace_gunplay.push_back(g);
		}
		rep.trace_dropped = 3;
		out.push_back({ net::MessageType::DebugReport, "DebugReport", net::encode_debug_report(rep) });
	}

	{
		net::MatchState m;
		m.phase = net::MatchPhase::InRound;
		m.round_start_tick = tick - 600;
		m.kills = { 17, 23 };
		m.kill_limit = 100;
		m.unspawn_tick = tick + 9000;
		m.restrict_until_tick = tick - 300;
		m.restrict_mask = net::restrict_bits::kYaw | net::restrict_bits::kPitch | net::restrict_bits::kJump;
		m.players_needed = 3;
		out.push_back({ net::MessageType::MatchState, "MatchState", net::encode_match_state(m) });
		net::PlayerList pl;
		pl.server_tick = tick;
		pl.full = true;
		for (uint8_t s = 0; s < 20; ++s) {
			net::PlayerRow row;
			row.slot = uint8_t(s * 3);
			row.team = uint8_t(1 + s % 2);
			row.kit = uint8_t(s % 4);
			row.bot = s % 5 != 0;
			row.alive = s % 3 != 0;
			row.squad = uint8_t(s % 7 == 0 ? 0 : 1 + s % 5);
			row.leader = row.squad != 0 && s % 2 == 0;
			row.ping_ms = uint16_t(rng.below(400));
			row.kills = uint16_t(rng.below(50));
			row.deaths = uint16_t(rng.below(50));
			row.score = int32_t(rng.below(5000)) - 100;
			net::set_player_name(row, s % 4 == 0 ? std::string("fuzz\xC3\xA9") + std::to_string(s) : "bot" + std::to_string(s));
			pl.rows.push_back(row);
		}
		out.push_back({ net::MessageType::PlayerList, "PlayerList (full)", net::encode_player_list(pl) });
		pl.full = false;
		pl.rows.resize(3);
		pl.removed = { 1, 2, 63 };
		out.push_back({ net::MessageType::PlayerList, "PlayerList (delta)", net::encode_player_list(pl) });
		out.push_back({ net::MessageType::SpawnRequest, "SpawnRequest", net::encode_spawn_request({ 1, 0 }) });
		out.push_back({ net::MessageType::SuicideRequest, "SuicideRequest", net::encode_suicide_request() });
		net::LoadoutRequest loadout;
		loadout.kit = 1;
		loadout.items[0] = 2580429694u;
		loadout.accessories[0] = 3011272554u;
		out.push_back({ net::MessageType::LoadoutRequest, "LoadoutRequest", net::encode_loadout_request(loadout) });
	}
	out.push_back({ net::MessageType::SoldierGear, "SoldierGear",
			net::encode_soldier_gear({ 9, 31, { 3011272554u, 0u, 7u, 0u } }) });
	{
		out.push_back({ net::MessageType::Mismatch, "Mismatch",
				net::encode_mismatch({ net::mismatch_bits::kSource | net::mismatch_bits::kRules }) });
		net::NextLevel next;
		next.level = "MP_Subway";
		next.mode = "TeamDeathMatch0";
		next.source_digest = bf3::core::Sha256Digest{};
		next.source_digest->bytes[9] = 0x77;
		next.logic_digest = rng.next();
		out.push_back(
				{ net::MessageType::RoundOverInfo, "RoundOverInfo", net::encode_round_over_info({ 1, next, 30 }) });
		net::Prepare prepare;
		prepare.round_id = 3;
		prepare.next_source_digest = next.source_digest;
		prepare.state = net::PrepareState::Ready;
		prepare.permille = 1000;
		out.push_back({ net::MessageType::Prepare, "Prepare", net::encode_prepare(prepare) });
		out.push_back({ net::MessageType::LevelChange, "LevelChange",
				net::encode_level_change({ "MP_Subway", "TeamDeathMatch0", 4, 120 }) });
		net::LogicEvents events;
		events.server_tick = tick;
		for (uint32_t i = 0; i < 6; ++i) {
			bf3::sim::logic::LogicNetworkedEvent e;
			e.tick = tick - i * 3;
			e.connection = rng.next();
			e.source = uint32_t(rng.below(5000));
			e.source_port = int32_t(uint32_t(rng.next()));
			e.context.player = int32_t(rng.below(40)) - 1;
			e.context.team = uint8_t(rng.below(3));
			events.events.push_back(e);
		}
		out.push_back({ net::MessageType::LogicEvents, "LogicEvents", net::encode_logic_events(events) });
		net::FullSync sync;
		sync.ghost.tick = tick;
		sync.ghost.bool_count = 41;
		sync.ghost.bool_bits = { rng.next() & ((uint64_t(1) << 41) - 1) };
		sync.ghost.transforms.push_back({ 1, 0, 0, 0, 1, 0, 0, 0, 1, 10, 20, 30 });
		sync.ghost.sequence_start = { bf3::sim::logic::LogicGhost::kNoStart, tick - 100 };
		out.push_back({ net::MessageType::FullSync, "FullSync", net::encode_full_sync(sync) });
		net::LogicDelta delta;
		delta.tick = tick;
		delta.rows = { { 1, true }, { 7, false }, { 40, true } };
		out.push_back({ net::MessageType::LogicDelta, "LogicDelta", net::encode_logic_delta(delta) });
		out.push_back({ net::MessageType::SquadRequest, "SquadRequest",
				net::encode_squad_request({ net::SquadOp::Join, 5, 0 }) });
		out.push_back({ net::MessageType::SquadOrder, "SquadOrder",
				net::encode_squad_order({ 1, 5, net::SquadOrderKind::Attack, 3, { -120.0f, 66.5f, 48.0f } }) });
		net::Deployables dp;
		dp.server_tick = tick;
		dp.added = { { 4, 90, 3, 1, { 12.0f, 60.5f, -8.0f } } };
		dp.removed = { 2 };
		out.push_back({ net::MessageType::Deployables, "Deployables", net::encode_deployables(dp) });
		out.push_back({ net::MessageType::SpotRequest, "SpotRequest", net::encode_spot_request({ 1, { 3, 9, 127 }, { 4, 1023 } }) });
	out.push_back({ net::MessageType::SpotRequest, "SpotRequest (vehicles)", net::encode_spot_request({ 2, {}, { 700 } }) });
		out.push_back({ net::MessageType::OrderRequest, "OrderRequest",
				net::encode_order_request({ bf3::sim::commo::OrderType::RequestHeal, 6 }) });
		net::SpotStates ss;
		ss.server_tick = tick;
		ss.rows = { { 2, bf3::sim::spotting::SpotState::Active, 5, false },
			{ 9, bf3::sim::spotting::SpotState::None, bf3::sim::spotting::kNoSpotter, true } };
		out.push_back({ net::MessageType::SpotStates, "SpotStates", net::encode_spot_states(ss) });
		out.push_back({ net::MessageType::OrderNotice, "OrderNotice",
				net::encode_order_notice({ bf3::sim::commo::OrderType::RequestAmmo, 11 }) });
		net::ConquestState cq;
		cq.server_tick = tick;
		cq.tickets = { 120, 87 };
		cq.initial_tickets = { 150, 150 };
		cq.bleeding = { false, true };
		cq.point_count = 3;
		cq.points[0] = { 1, 1, net::kConquestProgressMax, 0, true, false };
		cq.points[1] = { 2, 1, 5000, -670, true, true };
		cq.points[2] = { 0, 0, 0, 0, false, false };
		cq.return_by_tick = tick + 300;
		cq.strike(7);
		out.push_back({ net::MessageType::ConquestState, "ConquestState", net::encode_conquest_state(cq) });
		out.push_back({ net::MessageType::SpawnAnswer, "SpawnAnswer",
				net::encode_spawn_answer({ net::SpawnAnswerKind::NoSpawnPoint, net::kSpawnChoiceFlag }) });
		net::VehicleStates vs;
		vs.server_tick = tick;
		net::VehicleWire vw;
		vw.spawner = 3;
		vw.generation = 2;
		vw.team = 1;
		vw.seat_count = 4;
		vw.occupants[0] = 7;
		vw.state.wheel_count = 4;
		vw.state.body.com_position = { 120.5f, 64.25f, -300.0f };
		vw.state.body.linear_velocity = { 3.0f, 0.0f, 12.0f };
		vw.state.wheels[1].angular_velocity = 25.0f;
		vw.state.driver.engine_rpm = 2400.0f;
		vw.state.driver.gearbox.gear = -1;
		vw.state.driver.gearbox.phase = bf3::sim::vehicles::GearPhase::Wait;
		vw.state.driver.gearbox.pending = 1;
		vs.vehicles.push_back(vw);
		out.push_back({ net::MessageType::VehicleStates, "VehicleStates", net::encode_vehicle_states(vs) });
		out.push_back({ net::MessageType::FocusPointRequest, "FocusPointRequest",
				net::encode_focus_point_request({ uint16_t(tick % 7) }) });
		net::TreeStates ts;
		ts.server_tick = tick;
		ts.first_break = tick % 5;
		ts.breaks.push_back({ tick, 3, net::TreeBreakKind::Break, { 1.0f, 2.0f, 3.0f }, { 150.0f, 0.0f, 0.0f } });
		ts.parts.push_back({ tick, 3, (tick & 1) != 0, { 1.0f, 2.5f, 3.0f }, { 0.0f, 0.0f, 0.0f, 1.0f } });
		out.push_back({ net::MessageType::TreeStates, "TreeStates", net::encode_tree_states(ts) });
	}
	return out;
}

struct Tally {
	size_t stable = 0;
	size_t refused = 0;
	size_t unstable = 0;
};

}

TEST_SUITE("net-proto-fuzz") {
	TEST_CASE("net.proto.fuzz: every sample of every type decodes and is stable") {
		const std::vector<Sample> all = samples();
		std::array<bool, kTypes.size()> covered{};
		for (const Sample &s : all) {
			INFO(s.name);
			REQUIRE_FALSE(s.bytes.empty());
			REQUIRE(net::peek_type(s.bytes) == s.type);
			CHECK(decode_as(s.type, s.bytes) == Verdict::Stable);
			covered[type_index(s.type)] = true;
			std::printf("net.proto.fuzz: sample %-18s %6zu bytes\n", s.name.c_str(), s.bytes.size());
		}
		for (size_t i = 0; i < kTypes.size(); ++i) {
			INFO(type_name(kTypes[i]));
			CHECK(covered[i]);
		}
	}

	TEST_CASE("net.proto.fuzz: the structured malformed cases are all refused and counted") {
		const std::vector<Sample> all = samples();
		size_t cases = 0, refused = 0;
		for (const Sample &s : all) {
			INFO(s.name);
			size_t here = 0, here_refused = 0;
			const bool reasoned_kick =
					s.type == net::MessageType::Kick && net::decode_kick(s.bytes)->code != net::KickReason::Protocol;

			for (size_t n = 0; n < s.bytes.size(); ++n) {
				if (reasoned_kick && n + 1 == s.bytes.size()) {
					CHECK(decode_as(s.type, std::span<const uint8_t>(s.bytes.data(), n)) == Verdict::Stable);
					continue;
				}
				++here;
				here_refused += decode_as(s.type, std::span<const uint8_t>(s.bytes.data(), n)) == Verdict::Refused ? 1 : 0;
			}

			for (const uint8_t extra : { uint8_t(0), uint8_t(0x5A), uint8_t(0xFF) }) {
				std::vector<uint8_t> longer = s.bytes;
				longer.push_back(extra);
				++here;
				here_refused += decode_as(s.type, longer) == Verdict::Refused ? 1 : 0;
			}

			for (const net::MessageType other : kTypes) {
				if (other != s.type) {
					++here;
					here_refused += decode_as(other, s.bytes) == Verdict::Refused ? 1 : 0;
				}
			}
			std::printf("net.proto.fuzz: malformed %-18s %5zu / %5zu refused\n", s.name.c_str(), here_refused, here);
			CHECK(here_refused == here);
			cases += here;
			refused += here_refused;
		}
		std::printf("net.proto.fuzz: structured malformed cases: %zu / %zu refused\n", refused, cases);
		CHECK(refused == cases);
	}

	TEST_CASE("net.proto.fuzz: seeded mutations and random bytes never crash; whatever decodes is stable") {
		const std::vector<Sample> all = samples();
		std::array<Tally, kTypes.size()> tally{};
		Rng rng(0xF0225EEDull);
		const auto run = [&](const std::vector<uint8_t> &p_bytes) {
			const std::optional<net::MessageType> type = net::peek_type(p_bytes);
			if (!type) {
				return;
			}
			Tally &t = tally[type_index(*type)];
			switch (decode_as(*type, p_bytes)) {
				case Verdict::Stable:
					++t.stable;
					break;
				case Verdict::Refused:
					++t.refused;
					break;
				case Verdict::Unstable:
					++t.unstable;
					if (t.unstable <= 3) {
						std::string hex;
						for (size_t i = 0; i < std::min<size_t>(p_bytes.size(), 64); ++i) {
							char b[4];
							std::snprintf(b, sizeof(b), "%02X", p_bytes[i]);
							hex += b;
						}
						std::printf("net.proto.fuzz: UNSTABLE %s (%zu bytes): %s\n", type_name(*type), p_bytes.size(), hex.c_str());
					}
					break;
			}
		};
		for (size_t i = 0; i < kMutations; ++i) {
			const Sample &s = all[rng.below(uint32_t(all.size()))];
			std::vector<uint8_t> b = s.bytes;
			const uint32_t edits = 1 + rng.below(6);
			for (uint32_t e = 0; e < edits && !b.empty(); ++e) {
				switch (rng.below(6)) {
					case 0:
					case 1:
						b[rng.below(uint32_t(b.size()))] ^= uint8_t(1u << rng.below(8));
						break;
					case 2:
						b[rng.below(uint32_t(b.size()))] = uint8_t(rng.next());
						break;
					case 3:
						b.resize(rng.below(uint32_t(b.size()) + 1));
						break;
					case 4:
						b.insert(b.begin() + rng.below(uint32_t(b.size()) + 1), uint8_t(rng.next()));
						break;
					default: {

						const Sample &o = all[rng.below(uint32_t(all.size()))];
						const size_t head = rng.below(uint32_t(b.size()) + 1);
						const size_t from = rng.below(uint32_t(o.bytes.size()) + 1);
						b.resize(std::max<size_t>(head, 1));
						b.insert(b.end(), o.bytes.begin() + std::ptrdiff_t(from), o.bytes.end());
						break;
					}
				}
			}
			run(b);
		}
		for (size_t i = 0; i < kRandoms; ++i) {
			const net::MessageType type = kTypes[rng.below(uint32_t(kTypes.size()))];
			const bool reliable = uint8_t(type) >= 16;
			std::vector<uint8_t> b(1 + rng.below(reliable && rng.below(8) == 0 ? 8192 : 1400));
			for (uint8_t &x : b) {
				x = uint8_t(rng.next());
			}
			b[0] = uint8_t(type);
			run(b);
			if (rng.below(4) == 0) {
				b[0] = uint8_t(rng.next());
				run(b);
			}
		}
		size_t stable = 0, refused = 0, unstable = 0;
		for (size_t i = 0; i < kTypes.size(); ++i) {
			std::printf("net.proto.fuzz: %-15s %7zu decoded+stable %7zu refused %3zu unstable\n", type_name(kTypes[i]), tally[i].stable, tally[i].refused,
					tally[i].unstable);
			stable += tally[i].stable;
			refused += tally[i].refused;
			unstable += tally[i].unstable;
			INFO(type_name(kTypes[i]));
			CHECK(tally[i].unstable == 0);
			CHECK(tally[i].refused > 0);
		}
		std::printf("net.proto.fuzz: total %zu decoded+stable, %zu refused, %zu unstable\n", stable, refused, unstable);
		CHECK(unstable == 0);
		CHECK(stable > 0);
	}

	TEST_CASE("net.proto.fuzz: v5 deltas against a baseline store: mutations never crash; whatever decodes re-encodes "
			  "absolute to the same message") {
		Rng rng(0xDE17A5EEDull);
		const uint16_t seq = 9000;
		const sim::Tick tick = 700000;
		net::SnapshotBaselines store;
		net::SnapshotBases bases;
		std::vector<net::OtherSoldier> others;
		for (uint8_t slot = 1; slot < 40; ++slot) {
			net::OtherBaseline b;
			b.back = uint8_t(1 + rng.below(net::kMaxBaselineBack));
			b.tick = tick - 2u * b.back;
			b.record = sample_other(rng, slot, b.tick);
			net::SnapshotOthers canon{ 1, b.tick, { b.record } };
			b.record = net::decode_snapshot_others(net::encode_snapshot_others(canon))->others[0];
			store.keep(uint16_t(seq - b.back), b.tick, std::nullopt, std::nullopt,
					std::span<const net::OtherSoldier>(&b.record, 1));
			net::OtherSoldier cur = b.record;
			cur.position[0] += rng.uniform(-0.2f, 0.2f);
			cur.yaw = uint16_t(cur.yaw + rng.below(200));
			others.push_back(cur);
			bases.others.push_back(b);
		}
		net::Snapshot base_snap;
		base_snap.server_tick = tick - 2;
		base_snap.own = sample_state(rng, tick - 2);
		base_snap.own_weapons = sample_weapons(rng);
		const bf3::core::Result<net::Snapshot> own_base = net::decode_snapshot(net::encode_snapshot(base_snap));
		REQUIRE(own_base);
		bases.own = { 1, tick - 2, *own_base->own, own_base->own_weapons };
		store.keep(uint16_t(seq - 1), tick - 2, own_base->own, own_base->own_weapons, {});

		net::Snapshot snap;
		snap.seq = seq;
		snap.server_tick = tick;
		snap.own = *own_base->own;
		snap.own->tick = tick;
		snap.own->position[1] += 0.5f;
		snap.own_weapons = own_base->own_weapons;
		snap.own_weapons->next_shot_index += 3;
		snap.others = others;
		snap.removed = { 50, 51, 99 };
		net::SnapshotSize size;
		const std::vector<uint8_t> main = net::encode_snapshot(snap, nullptr, &bases, net::kMaxDatagramBytes, &size);
		REQUIRE(size.own_delta);
		REQUIRE(size.delta_others == others.size());
		net::SnapshotOthers so{ seq, tick, others };
		net::SnapshotSize so_size;
		const std::vector<uint8_t> extra = net::encode_snapshot_others(so, nullptr, bases.others, &so_size);
		REQUIRE(so_size.delta_others == others.size());

		Tally main_tally, extra_tally;
		size_t tail_dropped = 0;
		const auto same = [](const net::Snapshot &p_a, const net::Snapshot &p_b) {
			return p_a.seq == p_b.seq && p_a.server_tick == p_b.server_tick &&
					p_a.applied_sequence == p_b.applied_sequence && p_a.applied_repeated == p_b.applied_repeated &&
					p_a.command_buffer_ticks == p_b.command_buffer_ticks && p_a.sequence_echo == p_b.sequence_echo &&
					p_a.echo_hold_100us == p_b.echo_hold_100us && p_a.own_events == p_b.own_events &&
					p_a.own == p_b.own && p_a.others == p_b.others && p_a.own_weapons == p_b.own_weapons &&
					p_a.removed == p_b.removed;
		};
		const auto run = [&](const std::vector<uint8_t> &p_bytes) {
			const std::optional<net::MessageType> type = net::peek_type(p_bytes);
			if (type == net::MessageType::Snapshot) {
				const bf3::core::Result<net::Snapshot> d = net::decode_snapshot(p_bytes, &store);
				if (!d) {
					++main_tally.refused;
					return;
				}
				size_t dropped = 0;
				const bf3::core::Result<net::Snapshot> again = net::decode_snapshot(net::encode_snapshot(*d, &dropped));
				// WHY: a delta can carry more others than their absolute form fits in one datagram (a mutated mode can
				// add an other's vault fields); the absolute encode then drops whole others from the tail.
				net::Snapshot kept = *d;
				kept.others.resize(kept.others.size() - std::min(dropped, kept.others.size()));
				(again && same(kept, *again) ? main_tally.stable : main_tally.unstable)++;
				tail_dropped += again && same(kept, *again) && dropped > 0 ? 1u : 0u;
			} else if (type == net::MessageType::SnapshotOthers) {
				const bf3::core::Result<net::SnapshotOthers> d = net::decode_snapshot_others(p_bytes, &store);
				if (!d) {
					++extra_tally.refused;
					return;
				}
				size_t dropped = 0;
				const bf3::core::Result<net::SnapshotOthers> again =
						net::decode_snapshot_others(net::encode_snapshot_others(*d, &dropped));
				(again && dropped == 0 && again->seq == d->seq && again->server_tick == d->server_tick &&
										again->others == d->others
								? extra_tally.stable
								: extra_tally.unstable)++;
			}
		};
		run(main);
		run(extra);
		REQUIRE(main_tally.stable == 1);
		REQUIRE(extra_tally.stable == 1);
		for (size_t i = 0; i < kMutations / 4; ++i) {
			std::vector<uint8_t> b = (i & 1) != 0 ? main : extra;
			const uint32_t edits = 1 + rng.below(4);
			for (uint32_t e = 0; e < edits && !b.empty(); ++e) {
				switch (rng.below(4)) {
					case 0:
					case 1:
						b[1 + rng.below(uint32_t(b.size() - 1))] ^= uint8_t(1u << rng.below(8));
						break;
					case 2:
						b[1 + rng.below(uint32_t(b.size() - 1))] = uint8_t(rng.next());
						break;
					default:
						b.resize(1 + rng.below(uint32_t(b.size())));
						break;
				}
			}
			run(b);
		}
		std::printf("net.proto.fuzz: v5 deltas: Snapshot %zu stable (%zu with others cut from the tail) %zu refused "
					"%zu unstable; SnapshotOthers %zu "
					"stable %zu refused %zu unstable\n",
				main_tally.stable, tail_dropped, main_tally.refused, main_tally.unstable, extra_tally.stable,
				extra_tally.refused, extra_tally.unstable);
		CHECK(main_tally.unstable == 0);
		CHECK(extra_tally.unstable == 0);
		CHECK(main_tally.stable > 1);
		CHECK(extra_tally.stable > 1);
		CHECK(main_tally.refused > 0);
		CHECK(extra_tally.refused > 0);
	}
}
