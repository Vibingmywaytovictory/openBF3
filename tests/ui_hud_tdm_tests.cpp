#include <doctest/doctest.h>

#include "test_support.h"

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/death_timeline.h"
#include "bf3/core/gameplay/eor_timeline.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/ui/hud_icons.h"
#include "bf3/core/ui/hud_model.h"
#include "bf3/core/ui/hud_widgets.h"
#include "bf3/core/ui/text_db.h"
#include "bf3/host/client_session.h"
#include "bf3/host/hud_feed.h"
#include "bf3/host/kits.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/presentation_events.h"
#include "bf3/host/vehicle_hud_flow.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/weapons/sim_time.h"
#include "bf3/sim/weapons/weapon_install.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ui = bf3::core::ui;
namespace gp = bf3::core::gameplay;
namespace sw = bf3::sim::weapons;
namespace host = bf3::host;
namespace net = bf3::net;

namespace {

void row(const std::string &p_name, bool p_pass, const std::string &p_detail) {
	std::printf("TDM ROW %s %s %s\n", p_name.c_str(), p_pass ? "PASS" : "FAIL", p_detail.c_str());
	std::fflush(stdout);
}

net::PlayerRow player(uint8_t p_slot, uint8_t p_team, const char *p_name, int32_t p_score = 0, uint16_t p_kills = 0, bool p_bot = true) {
	net::PlayerRow r;
	r.slot = p_slot;
	r.team = p_team;
	r.bot = p_bot;
	r.alive = true;
	r.score = p_score;
	r.kills = p_kills;
	const size_t n = std::min(std::strlen(p_name), r.name.size());
	std::memcpy(r.name.data(), p_name, n);
	r.name_bytes = uint8_t(n);
	return r;
}

std::string name_of(const ui::HudPlayerName &p_name) {
	return std::string(p_name.data(), size_t(std::find(p_name.begin(), p_name.end(), '\0') - p_name.begin()));
}

host::HudStatic make_static() {
	host::HudStatic st;
	for (uint32_t d = 0; d < 6; ++d) {
		host::HudStaticRow r;
		r.item_id = 1000 + d;
		r.name_sid_hash = 2000 + d;
		st.rows.push_back(r);
	}
	return st;
}

host::PresentEvent death(uint8_t p_killer, uint8_t p_victim, uint16_t p_def, uint8_t p_flags = 0, bf3::sim::Tick p_tick = 0) {
	host::PresentEvent e;
	e.kind = host::PresentKind::Death;
	e.timeline = host::PresentTimeline::Render;
	e.slot = p_killer;
	e.aux = p_victim;
	e.def = p_def;
	e.flags = p_flags;
	e.time = sw::tick_end(p_tick);
	return e;
}

host::PresentEvent spawn_event(uint8_t p_slot) {
	host::PresentEvent e;
	e.kind = host::PresentKind::Spawn;
	e.timeline = host::PresentTimeline::Predicted;
	e.slot = p_slot;
	return e;
}

}

TEST_SUITE("ui-hud-tdm-unit") {

TEST_CASE("a recorded round: pre-round, deploy, kills, own death, kill card, spawn screen, round end, restart") {
	const host::HudStatic st = make_static();
	std::vector<net::PlayerRow> rows{ player(1, 2, "Bot RU 1", 300, 3), player(2, 1, "Bot US 1", 200, 2), player(3, 1, "Me", 0, 0, false),
		player(4, 2, "Bot RU 2", 100, 1), player(6, 2, "Bot RU 3", 300, 3), player(9, 1, "Bot US 2", 500, 5) };
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::PreRound;
	in.match.kill_limit = 100;
	in.match.countdown_end_tick = 600;
	in.match.restrict_until_tick = 600;
	in.players = rows;
	in.own_slot = 3;
	in.own_team = 1;
	in.alive = false;
	in.own_unspawned = false;
	in.spawned_this_round = false;
	in.spawn_kit = 2;
	const bf3::core::gameplay::DeathTimeline timeline{ 1.0f, 4.0f };
	in.death = &timeline;
	host::HudTdmFeedState state;
	ui::HudModel m;
	const double dt = 1.0 / 60.0;
	uint64_t frames = 0;
	uint64_t deaths_sent = 0;
	uint64_t mismatches = 0;
	const auto frame = [&](bf3::sim::Tick p_tick, std::span<const host::PresentEvent> p_events) {
		in.server_tick = p_tick;
		in.now_s = double(p_tick) * dt;
		const uint64_t serial = m.serial;
		host::fill_hud_tdm(in, p_events, st, state, m);
		++frames;
		for (const host::PresentEvent &e : p_events) {
			deaths_sent += e.kind == host::PresentKind::Death ? 1 : 0;
		}

		bool ok = m.serial == serial;
		ok = ok && m.kill_counter.team1_kills == in.match.kills[0] && m.kill_counter.team2_kills == in.match.kills[1];
		ok = ok && m.kill_counter.team1_max_kills == in.match.kill_limit;
		ok = ok && m.messages.kill_message.newest_serial == deaths_sent && state.deaths_fed == deaths_sent;
		ok = ok && m.pre_round.visible == (in.match.phase == net::MatchPhase::PreRound);
		ok = ok && m.end_of_round.visible == (in.match.phase == net::MatchPhase::RoundOver);
		ok = ok && !(m.spawn_screen.visible && m.kill_card.visible) && !(m.spawn_screen.visible && m.end_of_round.visible);
		ok = ok && (!m.spawn_screen.visible || !in.alive || in.own_unspawned);
		ok = ok && m.local_player == 3 && m.players[3].local && m.player_count == 10;
		if (!ok) {
			++mismatches;
		}
	};

	frame(100, {});
	CHECK(m.pre_round.visible);
	CHECK(m.pre_round.counting_down);
	CHECK(m.pre_round.seconds_left == doctest::Approx(500.0f / 60.0f));
	CHECK(m.pre_round.input_restricted);
	CHECK(m.spawn_screen.visible);
	CHECK(m.spawn_screen.at_join);
	CHECK(m.spawn_screen.can_deploy);
	CHECK(m.spawn_screen.seconds_to_deploy == 0.0f);
	CHECK(!m.spawn_screen.revive_possible);
	CHECK(m.spawn_screen.selected_kit == 2);
	CHECK(!m.kill_card.visible);
	CHECK(m.team.friendly_team == 1);
	CHECK(m.team.enemy_team1 == 2);

	in.alive = true;
	in.spawned_this_round = true;
	const host::PresentEvent own_spawn = spawn_event(3);
	frame(200, std::span<const host::PresentEvent>(&own_spawn, 1));
	CHECK(!m.spawn_screen.visible);
	CHECK(m.pre_round.input_restricted);

	in.match.phase = net::MatchPhase::InRound;
	in.match.countdown_end_tick = 0;
	frame(600, {});
	CHECK(!m.pre_round.visible);
	CHECK(!m.pre_round.input_restricted);

	const std::array<host::PresentEvent, 4> kills{ death(1, 2, 0, host::present_flags::kHeadshot, 700), death(9, 4, 1, 0, 701), death(4, 6, 2, 0, 702),
		death(6, 6, sw::kNoWeapon, 0, 703) };
	in.match.kills = { 1, 1 };
	frame(705, kills);
	CHECK(m.messages.kill_message.newest_serial == 4);
	const ui::HudKill &hs = m.messages.kill_message.lines[1 % ui::kHudKillFeedSize];
	CHECK(hs.serial == 1);
	CHECK(hs.killer == 1);
	CHECK(hs.victim == 2);
	CHECK(hs.item_id == 1000);
	CHECK(hs.weapon_name_sid_hash == 2000);
	CHECK(hs.headshot);
	CHECK(!hs.team_kill);
	CHECK(m.messages.kill_message.lines[3].team_kill);
	const ui::HudKill &fall = m.messages.kill_message.lines[4];
	CHECK(fall.suicide);
	CHECK(fall.item_id == 0);
	CHECK(fall.weapon_name_sid_hash == 0);
	CHECK(m.messages.local_kill_message.newest_serial == 0);
	CHECK(state.unknown_defs == 0);

	const host::PresentEvent own_kill = death(3, 1, 3, host::present_flags::kOwnShooter, 900);
	in.match.kills = { 2, 1 };
	frame(901, std::span<const host::PresentEvent>(&own_kill, 1));
	CHECK(m.messages.local_kill_message.newest_serial == 1);
	CHECK(m.messages.local_kill_message.lines[1].victim == 1);
	CHECK(m.kill_counter.player_team_kills == 2);
	CHECK(m.kill_counter.enemy_team_kills == 1);
	CHECK(m.kill_counter.leading_by_kills == 1);
	CHECK(m.kill_counter.player_team_position == 1);

	rows[4].kit = 2;
	host::PresentEvent own_death = death(6, 3, 4, host::present_flags::kOwnVictim | host::present_flags::kHeadshot, 1000);
	own_death.value = 37.5f;
	own_death.extra = 1300;
	own_death.seed = 1780;
	in.alive = false;
	in.own_respawn_tick = 1300;
	in.own_revive_until = 1780;
	in.kill_card_source.killer_seen = true;
	in.kill_card_source.distance_m = 23.4f;
	in.match.kills = { 2, 2 };
	frame(1002, std::span<const host::PresentEvent>(&own_death, 1));
	CHECK(!m.kill_card.visible);
	CHECK(m.kill_card.serial == 1);
	CHECK(m.kill_card.killer == 6);
	CHECK(m.kill_card.killer_kit == 2);
	CHECK(m.kill_card.headshot);
	CHECK(!m.kill_card.suicide);
	CHECK(m.kill_card.item_id == 1004);
	CHECK(m.kill_card.weapon_name_sid_hash == 2004);
	CHECK(m.kill_card.killer_health == doctest::Approx(37.5f));
	CHECK(m.kill_card.distance_m == doctest::Approx(23.4f));
	CHECK(m.kill_card.seconds_left == 0.0f);
	CHECK(!m.spawn_screen.visible);
	CHECK(m.soldier.show_medic_revive);
	CHECK(m.spawn_logic.start_time_to_respawn == doctest::Approx(5.0f));

	in.kill_card_source = {};
	const double card_from = 1002 * dt + timeline.kill_card_s;
	const double card_until = 1002 * dt + timeline.spawn_screens_s;
	uint32_t card_frames = 0;
	uint32_t expected_frames = 0;
	uint32_t early_screens = 0;
	float first_seconds_left = -1.0f;
	bf3::sim::Tick t = 1003;
	const bf3::sim::Tick screens_tick = 1002 + bf3::sim::Tick(std::ceil(timeline.spawn_screens_s / dt));
	for (; t < screens_tick + 8; ++t) {
		frame(t, {});
		const double now = double(t) * dt;
		expected_frames += now >= card_from && now < card_until ? 1 : 0;
		card_frames += m.kill_card.visible ? 1 : 0;
		early_screens += now < card_until && m.spawn_screen.visible ? 1 : 0;
		if (m.kill_card.visible && first_seconds_left < 0.0f) {
			first_seconds_left = m.kill_card.seconds_left;
		}
	}
	CHECK(card_frames == expected_frames);
	CHECK(expected_frames >= 3 * 60 - 1);
	CHECK(expected_frames <= 3 * 60 + 1);
	CHECK(early_screens == 0);
	CHECK(first_seconds_left ==
			doctest::Approx(timeline.kill_card_lifetime_s()).epsilon(dt / timeline.kill_card_lifetime_s()));
	CHECK(!m.kill_card.visible);
	CHECK(m.spawn_screen.visible);
	CHECK(!m.spawn_screen.at_join);
	CHECK(!m.spawn_screen.can_deploy);
	CHECK(m.spawn_screen.seconds_to_deploy == doctest::Approx(float(1300 - (t - 1)) / 60.0f));
	CHECK(m.spawn_screen.revive_possible);
	CHECK(m.spawn_screen.seconds_revive_left == doctest::Approx(float(1780 - (t - 1)) / 60.0f));
	CHECK(m.spawn_logic.time_to_respawn == m.spawn_screen.seconds_to_deploy);

	frame(1299, {});
	CHECK(!m.spawn_screen.can_deploy);
	frame(1300, {});
	CHECK(m.spawn_screen.can_deploy);
	CHECK(m.spawn_screen.seconds_to_deploy == 0.0f);

	frame(1780, {});
	CHECK(!m.spawn_screen.revive_possible);
	CHECK(!m.soldier.show_medic_revive);

	in.alive = true;
	frame(1790, std::span<const host::PresentEvent>(&own_spawn, 1));
	CHECK(!m.spawn_screen.visible);

	host::PresentEvent own_death2 = death(1, 3, 0, host::present_flags::kOwnVictim, 2000);
	own_death2.extra = 2300;
	own_death2.seed = 2780;
	in.alive = false;
	in.own_respawn_tick = 2300;
	in.own_revive_until = 2780;
	frame(2001, std::span<const host::PresentEvent>(&own_death2, 1));
	CHECK(!m.kill_card.visible);
	frame(2001 + bf3::sim::Tick(std::ceil(timeline.kill_card_s / dt)) + 1, {});
	CHECK(m.kill_card.visible);
	CHECK(m.kill_card.serial == 2);
	CHECK(m.kill_card.distance_m < 0.0f);
	in.alive = true;
	frame(2100, std::span<const host::PresentEvent>(&own_spawn, 1));
	CHECK(!m.kill_card.visible);
	CHECK(!m.spawn_screen.visible);

	in.match.phase = net::MatchPhase::RoundOver;
	in.match.kills = { 97, 100 };
	in.match.winner = 2;
	in.match.round_end_tick = 9000;
	in.match.restart_tick = 9000 + 3600;
	in.alive = false;
	frame(9001, {});
	CHECK(m.end_of_round.visible);
	CHECK(m.end_of_round.winner == 2);
	CHECK(!m.end_of_round.local_won);
	CHECK(m.end_of_round.team_kills == std::array<int32_t, 2>{ 97, 100 });
	CHECK(m.end_of_round.kill_limit == 100);
	CHECK(m.end_of_round.seconds_to_next_round == doctest::Approx(3599.0f / 60.0f));
	CHECK(m.end_of_round.top_players == std::array<uint8_t, 3>{ 9, 1, 6 });
	CHECK(m.team.enemy_team1_is_winner);
	CHECK(!m.team.friendly_team_is_winner);
	CHECK(!m.spawn_screen.visible);
	CHECK(!m.pre_round.visible);

	in.match = {};
	in.match.phase = net::MatchPhase::PreRound;
	in.match.kill_limit = 100;
	in.match.countdown_end_tick = 0;
	in.match.players_needed = 2;
	in.spawned_this_round = false;
	in.own_respawn_tick = 0;
	in.own_revive_until = 0;
	frame(12600, {});
	CHECK(m.pre_round.visible);
	CHECK(!m.pre_round.counting_down);
	CHECK(m.pre_round.players_needed == 2);
	CHECK(m.pre_round.count_left == 2);
	in.match.players_needed = 0;
	in.match.countdown_end_tick = 12600 + 600;
	frame(12601, {});
	CHECK(m.pre_round.count_left == 10);
	CHECK(!m.end_of_round.visible);
	CHECK(m.pre_round.visible);
	CHECK(m.spawn_screen.visible);
	CHECK(m.spawn_screen.at_join);
	CHECK(m.kill_counter.team1_kills == 0);
	CHECK(m.end_of_round.winner == 0);
	CHECK(state.own_deaths == 2);
	CHECK(state.bad_inputs == 0);
	CHECK(mismatches == 0);
	row("unit.round", mismatches == 0 && state.bad_inputs == 0,
			std::to_string(frames) + " frames, " + std::to_string(deaths_sent) + " deaths = " + std::to_string(state.deaths_fed) + " feed lines, " +
					std::to_string(state.own_deaths) + " kill cards (" + std::to_string(card_frames) + " frames for 4 s), " + std::to_string(mismatches) +
					" mismatching frames");
}

TEST_CASE("players by slot and the sorted team lists") {
	const host::HudStatic st;

	std::vector<net::PlayerRow> rows{ player(40, 2, "Forty", 100, 1), player(5, 1, "Five", 200, 2), player(7, 2, "Seven", 200, 2),
		player(2, 1, "Two", 200, 3), player(63, 0, "Spectator", 900, 9), player(11, 2, "Me", 50, 0, false) };
	rows[1].kit = 3;
	rows[1].deaths = 4;
	rows[1].ping_ms = 35;
	rows[1].alive = false;
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.match.kills = { 10, 20 };
	in.match.kill_limit = 50;
	in.players = rows;
	in.own_slot = 11;
	in.own_team = 2;
	in.alive = true;
	in.scoreboard_held = true;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.player_count == 64);
	CHECK(name_of(m.players[5].name) == "Five");
	CHECK(m.players[5].kit == 3);
	CHECK(m.players[5].deaths == 4);
	CHECK(m.players[5].ping_ms == 35);
	CHECK(!m.players[5].alive);
	CHECK(m.players[5].bot);
	CHECK(!m.players[11].bot);
	CHECK(m.players[11].local);
	CHECK(m.players[12].name[0] == '\0');
	CHECK(m.local_team == 2);
	CHECK(m.team.scoreboard_enabled);
	CHECK(m.team.friendly_team == 2);
	CHECK(m.team.enemy_team1 == 1);
	REQUIRE(m.team.team1_players.count == 2);
	CHECK(m.team.team1_players.index[0] == 2);
	CHECK(m.team.team1_players.index[1] == 5);
	REQUIRE(m.team.team2_players.count == 3);
	CHECK(m.team.team2_players.index[0] == 7);
	CHECK(m.team.team2_players.index[1] == 40);
	CHECK(m.team.team2_players.index[2] == 11);
	CHECK(m.team.friendly_team_players.count == 3);
	CHECK(m.team.friendly_team_players.index[0] == 7);
	CHECK(m.team.enemy_team1_players.index[0] == 2);
	REQUIRE(m.team.sorted_players.count == 6);
	CHECK(m.team.sorted_players.index[0] == 63);
	CHECK(name_of(m.team.top_player1_name) == "Spectator");
	CHECK(name_of(m.team.top_player2_name) == "Two");
	CHECK(name_of(m.team.top_player3_name) == "Five");
	CHECK(m.team.team1_name == ui::text_hash("ID_M_US"));
	CHECK(m.team.friendly_team_name == ui::text_hash("ID_M_RU"));
	CHECK(m.kill_counter.player_team == 2);
	CHECK(m.kill_counter.player_team_kills == 20);
	CHECK(m.kill_counter.enemy_team_kills == 10);
	CHECK(m.kill_counter.leading_team_kills == 20);
	CHECK(m.kill_counter.team_kills_list.count == 2);
	CHECK(state.bad_inputs == 0);

	rows = std::vector<net::PlayerRow>{ rows[1] };
	in.players = rows;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.player_count == 6);
	CHECK(m.players[40].name[0] == '\0');
	CHECK(m.team.team2_players.count == 0);
	CHECK(m.team.friendly_team_players.count == 0);
}

TEST_CASE("the own team is the own roster row's, so a rotated restart before the next spawn keeps the lists and the "
		  "result together") {
	const host::HudStatic st;
	const std::vector<net::PlayerRow> rows{ player(1, 1, "Bot US", 310, 3), player(2, 2, "Bot RU", 200, 2),
		player(3, 2, "Me", 0, 0, false) };
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::RoundOver;
	in.match.winner = 1;
	in.match.kills = { 5, 3 };
	in.players = rows;
	in.own_slot = 3;
	in.own_team = 1;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.local_team == 2);
	CHECK(m.team.friendly_team == 2);
	REQUIRE(m.team.friendly_team_players.count == 2);
	CHECK(m.team.friendly_team_players.index[1] == 3);
	REQUIRE(m.team.enemy_team1_players.count == 1);
	CHECK(m.team.enemy_team1_players.index[0] == 1);
	CHECK_FALSE(m.team.friendly_team_is_winner);
	CHECK_FALSE(m.end_of_round.local_won);
	CHECK_FALSE(m.end_of_round.local_player_in_winning_team);
	CHECK(m.end_of_round.player_team_index == 2);
	const std::vector<net::PlayerRow> without_own{ rows[0], rows[1] };
	in.players = without_own;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.local_team == 1);
	CHECK(m.end_of_round.local_won);
	CHECK(state.bad_inputs == 0);
}

TEST_CASE("the kill-feed ring keeps the newest 8; unknown defs are counted") {
	const host::HudStatic st = make_static();
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 0;
	in.own_team = 1;
	in.alive = true;
	host::HudTdmFeedState state;
	ui::HudModel m;
	std::vector<host::PresentEvent> events;
	for (uint8_t i = 0; i < 20; ++i) {
		events.push_back(death(uint8_t(10 + i), uint8_t(40 + i), uint16_t(i % 7), i % 5 == 0 ? host::present_flags::kOwnShooter : uint8_t(0)));
	}
	host::fill_hud_tdm(in, events, st, state, m);
	CHECK(m.messages.kill_message.newest_serial == 20);
	for (uint32_t serial = 13; serial <= 20; ++serial) {
		const ui::HudKill &l = m.messages.kill_message.lines[serial % ui::kHudKillFeedSize];
		CHECK(l.serial == serial);
		CHECK(l.killer == 10 + (serial - 1));
		CHECK(l.victim == 40 + (serial - 1));
		const uint16_t def = uint16_t((serial - 1) % 7);
		CHECK(l.item_id == (def < 6 ? 1000u + def : 0u));
	}
	CHECK(state.unknown_defs == 2);
	CHECK(m.messages.local_kill_message.newest_serial == 4);
	CHECK(state.deaths_fed == 20);
	CHECK(state.own_deaths == 0);
	CHECK(!m.kill_card.visible);
}

TEST_CASE(
		"a death with no killer feeds the kill line with no killer and is no bad input; a killer that is no slot is") {
	const host::HudStatic st = make_static();
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 0;
	in.own_team = 1;
	in.alive = true;
	host::HudTdmFeedState state;
	ui::HudModel m;
	const std::vector<host::PresentEvent> none{ death(net::kNoKiller, 12, sw::kNoWeapon) };
	host::fill_hud_tdm(in, none, st, state, m);
	REQUIRE(m.messages.kill_message.newest_serial == 1);
	const ui::HudKill &l = m.messages.kill_message.lines[1];
	CHECK(l.killer == ui::kHudNoPlayer);
	CHECK(l.victim == 12);
	CHECK(l.suicide);
	CHECK(state.bad_inputs == 0);
	const std::vector<host::PresentEvent> bad{ death(100, 12, sw::kNoWeapon) };
	host::fill_hud_tdm(in, bad, st, state, m);
	CHECK(state.bad_inputs == 1);
}

TEST_CASE("the UI flow's killscreen drives the kill card while it runs; a revive ends the card") {
	const host::HudStatic st = make_static();
	std::vector<net::PlayerRow> rows{ player(3, 1, "Me", 0, 0, false), player(6, 2, "Bot RU 3", 300, 3) };
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.match.kill_limit = 100;
	in.players = rows;
	in.own_slot = 3;
	in.own_team = 1;
	in.alive = true;
	in.spawned_this_round = true;
	const bf3::core::gameplay::DeathTimeline timeline{ 1.0f, 4.0f };
	in.death = &timeline;
	host::HudTdmFeedState state;
	ui::HudModel m;
	const double dt = 1.0 / 60.0;
	const auto frame = [&](bf3::sim::Tick p_tick, std::span<const host::PresentEvent> p_events) {
		in.server_tick = p_tick;
		in.now_s = double(p_tick) * dt;
		host::fill_hud_tdm(in, p_events, st, state, m);
	};
	host::PresentEvent revive;
	revive.kind = host::PresentKind::Revive;
	revive.timeline = host::PresentTimeline::Render;
	revive.slot = 6;
	revive.aux = 3;
	frame(100, {});
	host::PresentEvent own_death = death(6, 3, 0, host::present_flags::kOwnVictim, 100);
	own_death.extra = 1000;
	own_death.seed = 2000;
	in.alive = false;
	in.own_respawn_tick = 1000;
	in.own_revive_until = 2000;
	in.kill_screen_up = false;
	frame(101, std::span<const host::PresentEvent>(&own_death, 1));
	CHECK(!m.kill_card.visible);
	frame(101 + 70, {});
	CHECK(!m.kill_card.visible);
	CHECK(!m.spawn_screen.visible);
	in.kill_screen_up = true;
	frame(101 + 71, {});
	CHECK(m.kill_card.visible);
	CHECK(m.kill_card.seconds_left > 0.0f);
	CHECK(!m.spawn_screen.visible);
	in.alive = true;
	in.kill_screen_up = false;
	frame(200, std::span<const host::PresentEvent>(&revive, 1));
	CHECK(!m.kill_card.visible);
	CHECK(!m.spawn_screen.visible);

	in.kill_screen_up.reset();
	host::PresentEvent own_death2 = death(6, 3, 0, host::present_flags::kOwnVictim, 300);
	own_death2.extra = 1300;
	own_death2.seed = 2300;
	in.alive = false;
	frame(301, std::span<const host::PresentEvent>(&own_death2, 1));
	frame(301 + 61, {});
	CHECK(m.kill_card.visible);
	in.alive = true;
	frame(400, std::span<const host::PresentEvent>(&revive, 1));
	CHECK(!m.kill_card.visible);
	CHECK(!m.spawn_screen.visible);
	frame(401, {});
	CHECK(!m.kill_card.visible);
}

TEST_CASE("round stats: a replayed kill log gives the kill matrix, streaks, nemesis, best weapon and the round-end "
		  "page") {
	host::HudStatic st = make_static();
	st.rows[5].weapon_class = host::hud_weapon_class("wcKnife");
	std::vector<net::PlayerRow> rows;
	for (uint8_t s = 0; s < 8; ++s) {
		rows.push_back(player(s, uint8_t(1 + s % 2), s == 2 ? "Me" : "Bot", int32_t(s) * 10, 0, s != 2));
	}
	rows[2].score = 1500;
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.match.round_start_tick = 600;
	in.match.kill_limit = 100;
	in.players = rows;
	in.own_slot = 2;
	in.own_team = 1;
	in.alive = true;
	in.own_position = { 0.0f, 0.0f, 0.0f };
	std::vector<bf3::present::PresentedSoldier> others;
	for (uint8_t s = 0; s < 8; ++s) {
		bf3::present::PresentedSoldier p;
		p.slot = s;
		p.position = { float(s) * 3.0f, 0.0f, float(s) * 4.0f };
		others.push_back(p);
	}
	in.others = others;
	host::HudTdmFeedState state;
	ui::HudModel m;

	struct Kill {
		uint8_t killer;
		uint8_t victim;
		uint16_t def;
		bool headshot;
	};
	std::vector<Kill> log;
	uint64_t seed = 0x9E3779B97F4A7C15ull;
	const auto next = [&](uint32_t p_n) {
		seed = seed * 6364136223846793005ull + 1442695040888963407ull;
		return uint32_t((seed >> 33) % p_n);
	};
	for (int i = 0; i < 400; ++i) {
		const uint8_t victim = uint8_t(next(8));
		const uint32_t k = next(10);
		const uint8_t killer = k == 9 ? uint8_t(200) : k == 8 ? victim : uint8_t(next(8));
		log.push_back({ killer, victim, uint16_t(next(6)), next(3) == 0 });
	}
	for (int i = 0; i < 6; ++i) {
		log.push_back({ 2, 1, 5, i == 3 });
	}

	std::array<std::array<uint32_t, 8>, 8> kills{};
	std::array<std::array<uint32_t, 8>, 8> run{};
	std::array<uint32_t, 6> by_def{};
	uint32_t own_kills = 0, own_deaths = 0, streak = 0, longest = 0, nemesis = 0, dogtags = 0, unknown_killers = 0;
	float headshot = 0.0f;
	const auto team = [](uint8_t p_slot) { return 1 + p_slot % 2; };
	bf3::sim::Tick tick = 700;
	for (const Kill &k : log) {
		const bool suicide = k.killer == k.victim || k.killer >= 8;
		const bool tk = !suicide && team(k.killer) == team(k.victim);
		unknown_killers += k.killer >= 8 ? 1 : 0;
		if (!suicide && !tk) {
			++kills[k.killer][k.victim];
			++run[k.killer][k.victim];
			run[k.victim][k.killer] = 0;
		}
		if (k.victim == 2) {
			++own_deaths;
			streak = 0;
		} else if (k.killer == 2 && !suicide && !tk) {
			++own_kills;
			++by_def[k.def];
			dogtags += k.def == 5 ? 1 : 0;
			longest = std::max(longest, ++streak);
			nemesis = std::max(nemesis, run[2][k.victim]);
			if (k.headshot) {
				headshot = std::max(headshot,
						std::sqrt(
								float(k.victim * 3) * float(k.victim * 3) + float(k.victim * 4) * float(k.victim * 4)));
			}
		}
		uint8_t flags = k.headshot ? host::present_flags::kHeadshot : uint8_t(0);
		flags |= k.killer == 2 ? host::present_flags::kOwnShooter : uint8_t(0);
		flags |= k.victim == 2 ? host::present_flags::kOwnVictim : uint8_t(0);
		const host::PresentEvent e = death(k.killer, k.victim, k.def, flags, tick);
		in.server_tick = ++tick;
		in.now_s = double(tick) / 60.0;
		host::fill_hud_tdm(in, std::span<const host::PresentEvent>(&e, 1), st, state, m);
		if (k.victim == 2 && !suicide) {
			CHECK(m.kill_card.killer_player_kills == int32_t(kills[k.killer][2]));
			CHECK(m.kill_card.player_killer_kills == int32_t(kills[2][k.killer]));
			CHECK(name_of(m.kill_card.killer_name) == "Bot");
			CHECK(m.kill_card.killer_score == int32_t(k.killer) * 10);
		}
	}
	uint32_t mismatched = 0;
	for (uint8_t a = 0; a < 8; ++a) {
		for (uint8_t b = 0; b < 8; ++b) {
			mismatched += host::round_stats_kills(state.stats, a, b) != kills[a][b] ? 1 : 0;
			mismatched += host::round_stats_nemesis(state.stats, a, b) != run[a][b] ? 1 : 0;
		}
	}
	CHECK(mismatched == 0);
	CHECK(state.stats.own_kills == own_kills);
	CHECK(state.stats.own_deaths == own_deaths);
	CHECK(state.stats.longest_streak == longest);
	CHECK(state.stats.longest_nemesis_streak == nemesis);
	CHECK(state.stats.longest_headshot_m == doctest::Approx(headshot));
	CHECK(state.stats.deaths_seen == log.size());
	CHECK(own_kills >= 6);
	const uint16_t best_def = uint16_t(std::max_element(by_def.begin(), by_def.end()) - by_def.begin());

	in.match.phase = net::MatchPhase::RoundOver;
	in.match.round_end_tick = 600 + 60 * 300;
	in.match.winner = 1;
	in.match.kills = { 100, 87 };
	in.server_tick = in.match.round_end_tick + 30;
	host::fill_hud_tdm(in, {}, st, state, m);
	const ui::HudEndOfRound &e = m.end_of_round;
	CHECK(e.visible);
	CHECK(e.kills == int32_t(own_kills));
	CHECK(e.deaths == int32_t(own_deaths));
	CHECK(e.kill_death_ratio == doctest::Approx(double(own_kills) / double(own_deaths)));
	CHECK(e.best_weapon_info.item_id == 1000u + best_def);
	CHECK(e.best_weapon_info.kills == int32_t(by_def[best_def]));
	CHECK(e.dogtags_taken == int32_t(dogtags));
	CHECK(e.round_duration == doctest::Approx(300.0f));
	CHECK(e.kills_per_minute == doctest::Approx(double(own_kills) / 5.0));
	CHECK(e.total_playtime == 0.0f);
	CHECK(e.score_per_minute == doctest::Approx(1500.0));
	CHECK(e.best_vehicle_info.kills == 0);
	CHECK(e.total_score == 1500);
	CHECK(e.longest_streak == int32_t(longest));
	CHECK(e.longest_nemesis_streak == int32_t(nemesis));
	CHECK(e.longest_headshot == doctest::Approx(headshot));
	CHECK(name_of(e.name) == "Me");
	CHECK(e.winning_team == 1);
	CHECK(e.local_player_in_winning_team);
	CHECK(e.team_results == std::array<int32_t, 2>{ 100, 87 });
	CHECK(e.player_team_index == 1);
	CHECK(e.in_match);
	CHECK(!e.is_ranked);
	CHECK(e.stage == ui::HudEorStage::None);

	bf3::core::gameplay::EorTimeline timeline;
	timeline.fade_s = 1.0f;
	timeline.scoreboard_delay_s = 4.0f;
	timeline.request_eor_delay_s = 9.0f;
	timeline.pre_eor_s = 12.0f;
	timeline.eor_s = 48.0f;
	timeline.restart_delay_s = 60.0f;
	in.eor = &timeline;
	in.match.unspawn_tick = in.match.round_end_tick + 60;
	in.match.restart_tick = in.match.unspawn_tick + 60 * 60;
	const std::array<std::pair<double, ui::HudEorStage>, 9> stages{ { { 0.0, ui::HudEorStage::Fade },
			{ 0.5, ui::HudEorStage::Fade }, { 1.0, ui::HudEorStage::PreEor }, { 4.5, ui::HudEorStage::PreEor },
			{ 5.0, ui::HudEorStage::Scoreboard }, { 11.5, ui::HudEorStage::Scoreboard }, { 12.0, ui::HudEorStage::Eor },
			{ 30.0, ui::HudEorStage::Eor }, { 59.5, ui::HudEorStage::Eor } } };
	const std::array<double, 4> starts{ 0.0, 1.0, 5.0, 12.0 };
	size_t stage_misses = 0;
	for (const auto &[at, stage] : stages) {
		in.server_tick = in.match.unspawn_tick + bf3::sim::Tick(at * 60.0);
		host::fill_hud_tdm(in, {}, st, state, m);
		const double since = at - starts[size_t(stage) - 1];
		const bool hit = m.end_of_round.stage == stage && std::abs(m.end_of_round.stage_seconds - since) < 1e-4 &&
				std::abs(m.end_of_round.time_until_level_change - (60.0 - at)) < 1e-4;
		stage_misses += hit ? 0 : 1;
	}
	CHECK(stage_misses == 0);
	in.server_tick = in.match.unspawn_tick - 1;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.end_of_round.stage == ui::HudEorStage::None);
	const bf3::sim::Tick unspawn = in.match.unspawn_tick;
	in.match.unspawn_tick = in.match.round_end_tick - 1;
	in.server_tick = in.match.round_end_tick + 60 * 30;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.end_of_round.stage == ui::HudEorStage::None);
	in.match.unspawn_tick = unspawn;
	in.eor = nullptr;

	in.match.phase = net::MatchPhase::PreRound;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(state.stats.own_kills == 0);
	CHECK(host::round_stats_kills(state.stats, 2, 1) == 0);
	CHECK(state.bad_inputs == unknown_killers);
	row("unit.round_stats", mismatched == 0 && state.stats.own_kills == 0 && stage_misses == 0,
			std::to_string(log.size()) + " deaths replayed, " + std::to_string(own_kills) + " own kills, " +
					std::to_string(own_deaths) + " own deaths, streak " + std::to_string(longest) + ", nemesis " +
					std::to_string(nemesis) + ", best def " + std::to_string(best_def));
}

TEST_CASE("the EOR page opens with EorTime left: PreEorTime + EorTime is the server's restart delay") {
	const host::HudStatic st = make_static();
	std::vector<net::PlayerRow> rows{ player(1, 2, "Bot RU 1"), player(2, 1, "Me", 0, 0, false) };
	gp::EorTimeline timeline;
	timeline.fade_s = 1.0f;
	timeline.scoreboard_delay_s = 4.0f;
	timeline.request_eor_delay_s = 9.0f;
	timeline.pre_eor_s = 12.0f;
	timeline.eor_s = 48.0f;
	timeline.restart_delay_s = 60.0f;
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.players = rows;
	in.own_slot = 2;
	in.own_team = 1;
	in.eor = &timeline;
	in.match.phase = net::MatchPhase::RoundOver;
	in.match.round_start_tick = 600;
	in.match.round_end_tick = 600 + 60 * 120;
	in.match.winner = 2;
	in.match.unspawn_tick = in.match.round_end_tick + 60;
	in.match.restart_tick =
			in.match.unspawn_tick + bf3::sim::Tick(std::lround(double(timeline.restart_delay_s) * 60.0));
	host::HudTdmFeedState state;
	ui::HudModel m;
	in.server_tick = in.match.unspawn_tick + bf3::sim::Tick(std::lround(double(timeline.pre_eor_s) * 60.0));
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.end_of_round.stage == ui::HudEorStage::Eor);
	CHECK(m.end_of_round.stage_seconds == doctest::Approx(0.0));
	CHECK(m.end_of_round.time_until_level_change == doctest::Approx(double(timeline.eor_s)));
	CHECK(ui::hud_eor_seconds_left(m.end_of_round.time_until_level_change) == int32_t(timeline.eor_s));
	in.server_tick = in.match.restart_tick;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.end_of_round.stage == ui::HudEorStage::Eor);
	CHECK(m.end_of_round.stage_seconds == doctest::Approx(double(timeline.eor_s)));
	CHECK(m.end_of_round.time_until_level_change == doctest::Approx(0.0));
}

TEST_CASE("the end of round is the match's round-end unspawn; the own soldier reads alive only on a predicted frame") {
	net::MatchState ms;
	ms.phase = net::MatchPhase::RoundOver;
	ms.round_end_tick = 900;
	CHECK_FALSE(host::match_end_of_round_at(true, ms, 1000));
	ms.unspawn_tick = 960;
	CHECK_FALSE(host::match_end_of_round_at(true, ms, 959));
	CHECK(host::match_end_of_round_at(true, ms, 960));
	CHECK_FALSE(host::match_end_of_round_at(false, ms, 960));
	ms.unspawn_tick = 400;
	CHECK_FALSE(host::match_end_of_round_at(true, ms, 1000));
	net::MatchState restarted;
	restarted.phase = net::MatchPhase::PreRound;
	restarted.unspawn_tick = 4600;
	CHECK_FALSE(host::match_end_of_round_at(true, restarted, 4700));

	host::PresentationFrame f;
	f.valid = true;
	f.stats.spawned = true;
	f.own_curr.life = 3;
	f.own_curr.flags = bf3::sim::soldier_flags::kAlive;
	CHECK(host::present_own_alive(f));
	f.own_curr.mode = bf3::sim::MoveMode::Dead;
	CHECK_FALSE(host::present_own_alive(f));
	f.own_curr.mode = bf3::sim::MoveMode{};
	CHECK(host::present_own_alive(f));
	f.valid = false;
	CHECK_FALSE(host::present_own_alive(f));
	f.valid = true;
	f.own_unspawned = true;
	CHECK_FALSE(host::present_own_alive(f));
}

TEST_CASE("own kills raise the scoring table's kill and headshot score messages") {
	const host::HudStatic st = make_static();
	std::vector<net::PlayerRow> rows{ player(1, 2, "Bot RU 1", 300, 3), player(2, 1, "Bot US 1", 200, 2), player(3, 1, "Me", 0, 0, false) };
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.players = rows;
	in.own_slot = 3;
	in.own_team = 1;
	in.alive = true;
	in.score_kill = 100;
	in.score_headshot = 10;
	host::HudTdmFeedState state;
	ui::HudModel m;
	const std::array<host::PresentEvent, 4> events{ death(3, 1, 0, host::present_flags::kOwnShooter), death(3, 1, 0, host::present_flags::kOwnShooter | host::present_flags::kHeadshot),
		death(3, 2, 0, host::present_flags::kOwnShooter), death(2, 1, 0) };
	host::fill_hud_tdm(in, events, st, state, m);
	const ui::HudScoreFeed &f = m.messages.score_message;
	REQUIRE(f.newest_serial == 3);
	CHECK(f.events[1].sid_hash == ui::text_hash("ID_SCORE_KILL"));
	CHECK(f.events[1].points == 100);
	CHECK(f.events[2].sid_hash == ui::text_hash("ID_SCORE_KILL"));
	CHECK(f.events[3].sid_hash == ui::text_hash("ID_SCORE_HEADSHOT"));
	CHECK(f.events[3].points == 10);
	CHECK(m.messages.local_kill_message.newest_serial == 3);
	CHECK(m.messages.local_kill_message.lines[3].team_kill);
}

TEST_CASE("the kit bar: the own team's loadouts in slots 0, 1, 2, 6, 7") {
	const host::HudStatic st = make_static();
	host::KitTable kits;
	for (uint8_t team = 0; team < host::kKitTeams; ++team) {
		for (uint8_t k = 0; k < host::kKitCount; ++k) {
			host::KitLoadout &l = kits.loadouts[team][k];
			l.kit = k;
			l.team = uint8_t(team + 1);
			l.defs.fill(sw::kNoWeapon);
			l.defs[0] = uint16_t(team == 0 ? 0 : 1);
			l.defs[1] = 2;
			l.defs[6] = 3;
			l.defs[7] = 4;
			l.hud_icon = int32_t(70 + 2 * k + team);
		}
		kits.loadouts[team][0].defs[host::kKitGadgetSlot] = 5;
	}
	kits.loadouts[1][3].defs[1] = 6;
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 1;
	in.own_team = 2;
	in.alive = false;
	in.kits = &kits;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.spawn_screen.visible);
	CHECK(m.spawn_screen.kit_items[0] == std::array<uint32_t, 5>{ 1001, 1002, 1005, 1003, 1004 });
	CHECK(m.spawn_screen.kit_items[1] == std::array<uint32_t, 5>{ 1001, 1002, 0, 1003, 1004 });
	CHECK(m.spawn_screen.kit_items[3] == std::array<uint32_t, 5>{ 1001, 0, 0, 1003, 1004 });
	std::vector<net::PlayerRow> rows{ player(1, 2, "Own"), player(4, 1, "Other"), player(6, 0, "Unassigned") };
	rows[0].kit = 3;
	rows[1].kit = 1;
	rows[2].kit = 2;
	in.players = rows;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.players[1].kit_icon == 77);
	CHECK(m.players[4].kit_icon == 72);
	CHECK(m.players[6].kit_icon == 0);
	in.players = {};
	in.own_team = 0;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.spawn_screen.kit_items[0][0] == 1000);
	CHECK(state.bad_inputs == 0);
}

TEST_CASE("the deploy list: one row per enabled spawner of the own team, labelled by its LocationTextSid") {
	const host::HudStatic st = make_static();
	std::vector<bf3::core::level::CharacterSpawnerDef> spawners(4);
	spawners[0].team = 2;
	spawners[0].location_text_sid = "ID_H_MP_DM_RANDOMSPAWN";
	spawners[1].team = 1;
	spawners[1].location_text_sid = "ID_H_MP_DM_RANDOMSPAWN";
	spawners[2].team = 2;
	spawners[2].enabled = false;
	spawners[2].location_text_sid = "ID_DISABLED";
	spawners[3].team = 2;
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 1;
	in.own_team = 2;
	in.alive = false;
	in.spawners = spawners;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	const ui::HudSpawnPointList &list = m.spawn_points.spawn_points;
	REQUIRE(list.count == 1);
	CHECK(list.points[0].kind == ui::HudSpawnKind::Hq);
	CHECK(list.points[0].team == 2);
	CHECK(list.points[0].available);
	CHECK(list.points[0].label_sid_hash == ui::text_hash("ID_H_MP_DM_RANDOMSPAWN"));
	CHECK(list.points[0].player == ui::kHudNoPlayer);
	CHECK(m.spawn_points.has_valid_spawn);
	in.match_valid = false;
	host::fill_hud_tdm(in, {}, st, state, m);
	REQUIRE(list.count == 1);
	CHECK_FALSE(list.points[0].available);
	in.match_valid = true;
	in.own_team = 0;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(list.count == 0);
	std::vector<bf3::core::level::CharacterSpawnerDef> many(ui::kHudMaxSpawnPoints + 3, spawners[0]);
	in.own_team = 2;
	in.spawners = many;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(list.count == ui::kHudMaxSpawnPoints);
	CHECK(state.rows_dropped == 3);
	in.spawners = {};
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(list.count == 0);
	CHECK(state.bad_inputs == 0);
}

TEST_CASE("conquest: tickets, the capture points by team, the flag under the own soldier and a deploy row per "
		  "spawnable flag in SpawnMenuListOrdinal order, open while the own team controls it") {
	namespace lg = bf3::sim::logic;
	const host::HudStatic st = make_static();
	lg::ConquestParams params;
	const auto point = [&](lg::CapturableType p_type, int32_t p_ordinal, float p_x, bool p_spawner) {
		lg::ConquestPointData d;
		d.node = uint32_t(params.points.size());
		d.params.type = p_type;
		d.params.spawn_menu_list_ordinal = p_ordinal;
		d.params.position = { p_x, 0.0f, 100.0f };
		d.params.capture_radius = 10.0f;
		if (p_spawner) {
			lg::ConquestSpawnerData sp;
			sp.node = 100u + d.node;
			params.spawners.push_back(sp);
			d.spawners.push_back(sp.node);
		}
		params.points.push_back(d);
	};
	point(lg::CapturableType::UnableToChangeTeam, 0, 0.0f, true);
	point(lg::CapturableType::Default, 3, 100.0f, true);
	point(lg::CapturableType::Default, 1, 200.0f, true);
	point(lg::CapturableType::Default, 2, 300.0f, false);
	point(lg::CapturableType::UnableToChangeTeam, 0, 400.0f, true);
	net::ConquestState c;
	c.tickets = { 120, 87 };
	c.initial_tickets = { 150, 150 };
	c.point_count = 5;
	c.points[0] = { 1, 1, net::kConquestProgressMax, 0, true, false };
	c.points[1] = { 2, 1, 5000, -670, true, true };
	c.points[2] = { 2, 2, net::kConquestProgressMax, 0, true, false };
	c.points[3] = { 0, 0, 0, 0, false, false };
	c.points[4] = { 2, 2, net::kConquestProgressMax, 0, true, false };
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 1;
	in.own_team = 2;
	in.alive = true;
	in.own_position = { 102.0f, 0.0f, 101.0f };
	in.conquest_valid = true;
	in.conquest = c;
	in.conquest_params = &params;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.tickets.friendly_team_tickets == 87);
	CHECK(m.tickets.enemy_team_tickets == 120);
	CHECK(m.tickets.team1_tickets == 120);
	CHECK(m.tickets.friendly_team_max_tickets == 150);
	CHECK(m.capture_points.total_capturepoints == 3);
	CHECK(m.capture_points.friendly_capturepoints == 2);
	CHECK(m.capture_points.enemy_capturepoints == 0);
	CHECK(m.capture_points.neutral_capturepoints == 1);
	REQUIRE(m.capture_points.capturepoints_status_data.count == 5);
	CHECK(m.capture_points.capturepoints_status_data.points[0].hq);
	CHECK(m.capture_points.capturepoints_status_data.points[0].owner == 2);
	CHECK(m.capture_points.capturepoints_status_data.points[2].x == 200.0f);
	CHECK(m.capture_points.capturepoints_status_data.points[4].x == 100.0f);
	CHECK(m.capture_points.capturepoints_status_data.points[4].contested);
	CHECK(m.capture_points.capturepoints_status_data.points[4].attacker == 2);
	CHECK(m.capture_points.capturepoints_status_data.points[4].progress == doctest::Approx(0.5f));
	CHECK(m.capture_points.active_capturepoints == 1);
	CHECK(m.capture_points.capture_in_progress);
	CHECK(m.capture_points.captured_by_team == 1);
	CHECK(m.capture_points.capture_progress == doctest::Approx(0.5f));
	CHECK(m.capture_points.minimap_capturepoints_status_data.count == 5);
	const ui::HudSpawnPointList &list = m.spawn_points.spawn_points;
	REQUIRE(list.count == 2);
	CHECK(list.points[0].kind == ui::HudSpawnKind::Flag);
	CHECK(list.points[0].flag_letter == 'A');
	CHECK(list.points[0].x == 200.0f);
	CHECK(list.points[0].available);
	CHECK(list.points[1].flag_letter == 'C');
	CHECK(list.points[1].x == 100.0f);
	CHECK(list.points[1].available);
	CHECK(host::conquest_spawn_choice(list.points[0], params) == net::kSpawnChoiceFlag + 2);
	CHECK(host::conquest_spawn_choice(list.points[1], params) == net::kSpawnChoiceFlag + 1);
	in.own_team = 1;
	host::fill_hud_tdm(in, {}, st, state, m);
	REQUIRE(list.count == 2);
	CHECK_FALSE(list.points[0].available);
	CHECK_FALSE(list.points[1].available);
	CHECK(m.tickets.friendly_team_tickets == 120);
	in.conquest.point_count = 4;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.capture_points.total_capturepoints == 0);
	CHECK(state.bad_inputs == 1);
	in.conquest_params = nullptr;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(list.count == 0);
	CHECK(m.tickets.friendly_team_tickets == 0);
}

TEST_CASE("conquest: the out-of-bounds countdown in whole seconds from the own return tick, the objective bar's "
		  "flags lettered from A by SpawnMenuListOrdinal with the own team's colours, and the minimap's flags") {
	namespace lg = bf3::sim::logic;
	const host::HudStatic st = make_static();
	lg::ConquestParams params;
	const auto point = [&](lg::CapturableType p_type, int32_t p_ordinal, float p_x) {
		lg::ConquestPointData d;
		d.node = uint32_t(params.points.size());
		d.params.type = p_type;
		d.params.spawn_menu_list_ordinal = p_ordinal;
		d.params.position = { p_x, 12.0f, 100.0f };
		d.params.capture_radius = 10.0f;
		params.points.push_back(d);
	};
	point(lg::CapturableType::UnableToChangeTeam, 0, 0.0f);
	point(lg::CapturableType::Default, 2, 100.0f);
	point(lg::CapturableType::Default, 1, 200.0f);
	net::ConquestState c;
	c.tickets = { 120, 87 };
	c.initial_tickets = { 150, 150 };
	c.point_count = 3;
	c.points[0] = { 1, 1, net::kConquestProgressMax, 0, true, false };
	c.points[1] = { 2, 1, 5000, -670, true, true };
	c.points[2] = { 0, 0, 0, 0, false, false };
	c.return_by_tick = 1000 + 7 * bf3::sim::kSimHz - 10;
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 1;
	in.own_team = 1;
	in.alive = true;
	in.server_tick = 1000;
	in.conquest_valid = true;
	in.conquest = c;
	in.conquest_params = &params;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.combat_area.outside);
	CHECK(m.combat_area.seconds_left == 7);
	in.server_tick = c.return_by_tick + 30;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.combat_area.outside);
	CHECK(m.combat_area.seconds_left == 0);
	in.alive = false;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK_FALSE(m.combat_area.outside);
	in.alive = true;
	in.conquest.return_by_tick = 0;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK_FALSE(m.combat_area.outside);
	REQUIRE(m.capture_points.capturepoints_status_data.count == 3);
	CHECK(m.capture_point_y[1] == 12.0f);

	const ui::As2Value status = ui::hud_objective_status(m.capture_points.capturepoints_status_data);
	REQUIRE(status.size() == 2);
	CHECK(status.at(0).field("Label").to_string() == "A");
	CHECK(status.at(0).field("Icon").to_number() == double(ui::kUiHudIconNeutralFlag));
	CHECK_FALSE(status.at(0).field("IsAttacked").truthy());
	CHECK(status.at(1).field("Label").to_string() == "B");
	CHECK(status.at(1).field("Icon").to_number() == double(ui::kUiHudIconEnemyFlag));
	CHECK(status.at(1).field("IsAttacked").truthy());

	const std::vector<ui::HudFlagIcon> flags =
			ui::hud_minimap_flags(m.capture_points.minimap_capturepoints_status_data);
	REQUIRE(flags.size() == 3);
	CHECK(flags[0].icon.icon == "UIHudIcon_Base");
	CHECK(flags[0].icon.state == ui::HudIconState::Friendly);
	CHECK(flags[0].letter == 0);
	CHECK(flags[1].letter == 'A');
	CHECK(flags[1].x == 200.0f);
	CHECK(flags[1].icon.icon == "UIHudIcon_NeutralFlag");
	CHECK(flags[2].letter == 'B');
	CHECK(flags[2].icon.icon == "UIHudIcon_EnemyFlag");
	CHECK(flags[2].icon.state == ui::HudIconState::Enemy);
}

TEST_CASE("squads: the own squad's members by slot with its leader, the team's squads, and a deploy row per living "
		  "mate at its presented position") {
	const host::HudStatic st = make_static();
	std::vector<bf3::core::level::CharacterSpawnerDef> spawners(1);
	spawners[0].team = 2;
	spawners[0].location_text_sid = "ID_H_MP_DM_RANDOMSPAWN";
	std::vector<net::PlayerRow> rows{ player(1, 2, "Me"), player(2, 2, "Other"), player(3, 1, "Enemy"),
		player(4, 2, "Leader"), player(6, 2, "Down") };
	rows[0].squad = 3;
	rows[1].squad = 5;
	rows[2].squad = 3;
	rows[3].squad = 3;
	rows[3].leader = true;
	rows[4].squad = 3;
	rows[4].alive = false;
	std::vector<bf3::present::PresentedSoldier> others(2);
	others[0].slot = 4;
	others[0].position = { 10.0f, 1.0f, 20.0f };
	others[0].yaw = 0.5f;
	others[1].slot = 6;
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 1;
	in.own_team = 2;
	in.alive = false;
	in.spawners = spawners;
	in.players = rows;
	in.others = others;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.players[4].squad == 3);
	CHECK(m.players[2].squad == 5);
	CHECK(m.players[3].squad == 3);
	const ui::HudSquad &q = m.squad;
	CHECK(q.local_player_has_squad);
	CHECK_FALSE(q.local_player_is_squad_leader);
	CHECK(q.squad_name == 3);
	CHECK(q.squad_length == 3);
	CHECK_FALSE(q.squad_is_empty);
	REQUIRE(q.local_squad_members.count == 3);
	CHECK(q.local_squad_members.index[0] == 1);
	CHECK(q.local_squad_members.index[1] == 4);
	CHECK(q.local_squad_members.index[2] == 6);
	CHECK(q.local_squad_members.leader == 4);
	REQUIRE(q.available_squads.count == 2);
	CHECK(q.available_squads.squads[0].squad == 3);
	CHECK(q.available_squads.squads[0].members == 3);
	CHECK(q.available_squads.squads[0].open);
	CHECK(q.available_squads.squads[1].squad == 5);
	CHECK(q.available_squads.squads[1].members == 1);
	const ui::HudSpawnPointList &list = m.spawn_points.spawn_points;
	REQUIRE(list.count == 3);
	CHECK(list.points[0].kind == ui::HudSpawnKind::Hq);
	CHECK(list.points[1].kind == ui::HudSpawnKind::SquadMate);
	CHECK(list.points[1].player == 4);
	CHECK(list.points[1].available);
	CHECK(list.points[1].x == 10.0f);
	CHECK(list.points[1].z == 20.0f);
	CHECK(list.points[2].player == 6);
	CHECK_FALSE(list.points[2].available);
	CHECK(state.bad_inputs == 0);
	CHECK(m.squad_leaders[4]);
	CHECK_FALSE(m.squad_leaders[1]);

	const std::vector<std::string> join{ "join" };
	const std::vector<std::string> create{ "create" };
	const std::vector<std::string> kick{ "kick" };
	std::optional<net::SquadRequest> r = host::squad_flow_request(join, rows, 1, "5", std::nullopt);
	REQUIRE(r);
	CHECK(r->op == net::SquadOp::Join);
	CHECK(r->squad == 5);
	r = host::squad_flow_request(join, rows, 1, "3", std::nullopt);
	REQUIRE(r);
	CHECK(r->op == net::SquadOp::Leave);
	CHECK_FALSE(host::squad_flow_request(join, rows, 1, "0", std::nullopt));
	CHECK_FALSE(host::squad_flow_request(join, rows, 1, "33", std::nullopt));
	CHECK_FALSE(host::squad_flow_request(join, rows, 1, std::nullopt, std::nullopt));
	r = host::squad_flow_request(create, rows, 1, std::nullopt, std::nullopt);
	REQUIRE(r);
	CHECK(r->op == net::SquadOp::Leave);
	CHECK(r->squad == 0);
	CHECK_FALSE(host::squad_flow_request(kick, rows, 1, std::nullopt, "Leader"));
	r = host::squad_flow_request(kick, rows, 4, std::nullopt, "Me");
	REQUIRE(r);
	CHECK(r->op == net::SquadOp::Kick);
	CHECK(r->target == 1);
	CHECK_FALSE(host::squad_flow_request(kick, rows, 4, std::nullopt, "Enemy"));
	CHECK_FALSE(host::squad_flow_request(kick, rows, 4, std::nullopt, "Leader"));
	CHECK_FALSE(host::squad_flow_request(create, rows, 9, std::nullopt, std::nullopt));
	CHECK_FALSE(host::squad_flow_request({}, rows, 1, "5", std::nullopt));

	rows[0].squad = 0;
	r = host::squad_flow_request(create, rows, 1, std::nullopt, std::nullopt);
	REQUIRE(r);
	CHECK(r->op == net::SquadOp::Create);
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK_FALSE(m.squad.local_player_has_squad);
	CHECK(m.squad.local_squad_members.count == 0);
	CHECK(m.spawn_points.spawn_points.count == 1);
	rows[0].squad = 40;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(state.bad_inputs == 1);
}

TEST_CASE("squads: with OnlySquadLeaderSpawn a mate's deploy row is open only when the local player or that mate leads "
		  "the squad (notes M-CQ3 4)") {
	const host::HudStatic st = make_static();
	std::vector<bf3::core::level::CharacterSpawnerDef> spawners(1);
	spawners[0].team = 2;
	spawners[0].location_text_sid = "ID_H_MP_DM_RANDOMSPAWN";
	std::vector<net::PlayerRow> rows{ player(1, 2, "Me"), player(4, 2, "Leader"), player(5, 2, "Member") };
	for (net::PlayerRow &r : rows) {
		r.squad = 3;
	}
	rows[1].leader = true;
	std::vector<bf3::present::PresentedSoldier> others(2);
	others[0].slot = 4;
	others[1].slot = 5;
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 1;
	in.own_team = 2;
	in.spawners = spawners;
	in.players = rows;
	in.others = others;
	const auto open = [&](uint8_t p_rules) {
		in.rules_flags = p_rules;
		host::HudTdmFeedState state;
		ui::HudModel m;
		host::fill_hud_tdm(in, {}, st, state, m);
		const ui::HudSpawnPointList &list = m.spawn_points.spawn_points;
		REQUIRE(list.count == 3);
		REQUIRE(list.points[1].player == 4);
		REQUIRE(list.points[2].player == 5);
		return std::pair{ list.points[1].available, list.points[2].available };
	};
	const uint8_t leader_only = net::rules_flags::kTdm | net::rules_flags::kOnlySquadLeaderSpawn;
	CHECK(open(net::rules_flags::kTdm) == std::pair{ true, true });
	CHECK(open(leader_only) == std::pair{ true, false });
	rows[1].leader = false;
	rows[0].leader = true;
	CHECK(open(leader_only) == std::pair{ true, true });
}

TEST_CASE("squad orders: the own squad's standing order is the one shown; other squads', the other team's and None are "
		  "not") {
	std::vector<net::PlayerRow> rows{ player(1, 2, "Me"), player(2, 1, "Enemy"), player(3, 2, "Loner") };
	rows[0].squad = 3;
	rows[1].squad = 3;
	std::array<std::array<net::SquadOrder, net::kMaxSquads>, 2> orders{};
	CHECK_FALSE(host::own_squad_order(orders, rows, 1));
	net::SquadOrder enemy;
	enemy.team = 1;
	enemy.squad = 3;
	enemy.kind = net::SquadOrderKind::Attack;
	enemy.position = { 1.0f, 2.0f, 3.0f };
	orders[0][2] = enemy;
	CHECK_FALSE(host::own_squad_order(orders, rows, 1));
	REQUIRE(host::own_squad_order(orders, rows, 2));
	net::SquadOrder other = enemy;
	other.team = 2;
	other.squad = 4;
	orders[1][3] = other;
	CHECK_FALSE(host::own_squad_order(orders, rows, 1));
	net::SquadOrder mine = other;
	mine.squad = 3;
	mine.kind = net::SquadOrderKind::Defend;
	mine.area = 5;
	mine.position = { 10.0f, 0.5f, -20.0f };
	orders[1][2] = mine;
	const std::optional<net::SquadOrder> got = host::own_squad_order(orders, rows, 1);
	REQUIRE(got);
	CHECK(got->kind == net::SquadOrderKind::Defend);
	CHECK(got->area == 5);
	CHECK(got->position[2] == -20.0f);
	CHECK_FALSE(host::own_squad_order(orders, rows, 3));
	CHECK_FALSE(host::own_squad_order(orders, rows, 9));
	orders[1][2].kind = net::SquadOrderKind::None;
	CHECK_FALSE(host::own_squad_order(orders, rows, 1));
	rows[0].squad = 40;
	CHECK_FALSE(host::own_squad_order(orders, rows, 1));
	CHECK(host::hud_squad_order(net::SquadOrderKind::Attack) == ui::HudSquadOrder::Attack);
	CHECK(host::hud_squad_order(net::SquadOrderKind::Defend) == ui::HudSquadOrder::Defend);
	CHECK(host::hud_squad_order(net::SquadOrderKind::Move) == ui::HudSquadOrder::Move);
	CHECK(host::hud_squad_order(net::SquadOrderKind::None) == ui::HudSquadOrder::None);
	CHECK(host::hud_squad_order(net::SquadOrderKind(9)) == ui::HudSquadOrder::None);
}

TEST_CASE("kit items: GADGET 1 is the kit item slot when the kit has one, else gadget slot 1; GADGET 2 then also "
		  "offers gadget slot 1; the labels are gadget slot 1's and 2's categories; a pick clears the item's other "
		  "slots") {
	host::LoadoutKit kit;
	const auto item = [](uint32_t p_id) {
		host::LoadoutItem i;
		i.identifier = p_id;
		return i;
	};
	kit.slots[0] = { item(10), item(11) };
	kit.slots[1] = { item(20) };
	kit.slots[2] = { item(30), item(31) };
	kit.slots[4] = { item(40) };
	kit.slots[5] = { item(50), item(51) };
	kit.defaults = { 10, 20, 0, 0, 40, 51, 0, 0 };
	kit.category_sid_hashes[2] = 0x2222u;
	kit.category_sid_hashes[4] = 0x4444u;
	kit.category_sid_hashes[5] = 0x5555u;
	kit.specializations = { 60, 61 };
	kit.default_specialization = 61;
	kit.specialization_sid_hash = 0x6666u;
	using host::LoadoutKitItem;
	using host::LoadoutOption;
	CHECK(host::loadout_item_slots(kit, LoadoutKitItem::Gadget1) == std::vector<uint8_t>{ 4 });
	CHECK(host::loadout_item_slots(kit, LoadoutKitItem::Gadget2) == std::vector<uint8_t>{ 2, 5 });
	CHECK(host::loadout_item_slots(kit, LoadoutKitItem::Specialization) ==
			std::vector<uint8_t>{ host::kLoadoutSpecializationSlot });
	CHECK(host::loadout_item_options(kit, LoadoutKitItem::Gadget2) ==
			std::vector<LoadoutOption>{ { 2, 30 }, { 2, 31 }, { 5, 50 }, { 5, 51 } });
	CHECK(host::loadout_item_category_sid(kit, LoadoutKitItem::Gadget1) == 0x2222u);
	CHECK(host::loadout_item_category_sid(kit, LoadoutKitItem::Gadget2) == 0x5555u);
	kit.category_sid_hashes[2] = 0;
	CHECK(host::loadout_item_category_sid(kit, LoadoutKitItem::Gadget1) == 0x4444u);
	kit.category_sid_hashes[2] = 0x2222u;
	CHECK(host::loadout_item_category_sid(kit, LoadoutKitItem::Specialization) == 0x6666u);
	host::LoadoutChoice choice;
	CHECK(host::loadout_item_current(kit, choice, LoadoutKitItem::Gadget1) == LoadoutOption{ 4, 40 });
	CHECK(host::loadout_item_current(kit, choice, LoadoutKitItem::Gadget2) == LoadoutOption{ 5, 51 });
	CHECK(host::loadout_item_current(kit, choice, LoadoutKitItem::Specialization) ==
			LoadoutOption{ host::kLoadoutSpecializationSlot, 61 });
	REQUIRE(host::set_loadout_item(kit, LoadoutKitItem::Gadget2, 31, choice));
	CHECK(choice.items[2] == 31);
	CHECK(choice.items[5] == 0);
	CHECK(host::loadout_item_current(kit, choice, LoadoutKitItem::Gadget2) == LoadoutOption{ 2, 31 });
	REQUIRE(host::set_loadout_item(kit, LoadoutKitItem::Gadget2, 50, choice));
	CHECK(choice.items[2] == 0);
	CHECK(choice.items[5] == 50);
	CHECK(host::loadout_item_current(kit, choice, LoadoutKitItem::Gadget2) == LoadoutOption{ 5, 50 });
	REQUIRE(host::set_loadout_item(kit, LoadoutKitItem::Specialization, 60, choice));
	CHECK(choice.specialization == 60);
	CHECK_FALSE(host::set_loadout_item(kit, LoadoutKitItem::Gadget1, 30, choice));
	CHECK_FALSE(host::set_loadout_item(kit, LoadoutKitItem::Primary, 20, choice));
	kit.slots[4].clear();
	CHECK(host::loadout_item_slots(kit, LoadoutKitItem::Gadget1) == std::vector<uint8_t>{ 2 });
	CHECK(host::loadout_item_slots(kit, LoadoutKitItem::Gadget2) == std::vector<uint8_t>{ 5 });
}

TEST_CASE("the loadout screens: kit and customization from the catalog and the own choices; the menu, user, settings "
		  "and level") {
	const host::HudStatic st = make_static();
	host::KitTable kits;
	for (uint8_t team = 0; team < host::kKitTeams; ++team) {
		for (uint8_t k = 0; k < host::kKitCount; ++k) {
			host::KitLoadout &l = kits.loadouts[team][k];
			l.kit = k;
			l.team = uint8_t(team + 1);
			l.defs.fill(sw::kNoWeapon);
			l.defs[0] = 0;
			l.defs[1] = 2;
			l.defs[6] = 3;
			l.defs[7] = 4;
			l.hud_icon = int32_t(70 + 2 * k + team);
		}
		kits.loadouts[team][0].defs[host::kKitGadgetSlot] = 5;
	}
	host::LoadoutCatalog catalog;
	host::LoadoutKit &assault = catalog.kits[0][0];
	const auto item = [](uint32_t p_id, uint16_t p_def, std::vector<uint32_t> p_optics = {}) {
		host::LoadoutItem i;
		i.identifier = p_id;
		i.unlock = "u_" + std::to_string(p_id);
		i.def = p_def;
		i.accessories[0] = std::move(p_optics);
		return i;
	};
	assault.slots[0] = { item(1000, 0, { 201, 202 }), item(1001, 1, { 203 }) };
	assault.slots[0][0].accessory_unlocks[0] = { "weapons/common/nooptics", "weapons/u_1000/u_1000_rds" };
	assault.slots[0][0].default_accessories[0] = 202;
	assault.slots[1] = { item(1002, 2) };
	assault.slots[2] = { item(401, sw::kNoWeapon), item(402, sw::kNoWeapon) };
	assault.slots[5] = { item(501, sw::kNoWeapon) };
	assault.slots[6] = { item(1003, 3) };
	assault.slots[7] = { item(1004, 4) };
	assault.defaults = { 1000, 1002, 1005, 0, 0, 0, 1003, 1004 };
	assault.specializations = { 301, 302 };
	assault.label_sid_hash = ui::text_hash("ID_M_ASSAULT");
	catalog.items = 8;
	std::vector<net::PlayerRow> rows{ player(1, 1, "Own"), player(4, 2, "Other") };
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.players = rows;
	in.own_slot = 1;
	in.own_team = 1;
	in.alive = false;
	in.kits = &kits;
	in.loadouts = &catalog;
	in.game_mode = "TeamDeathMatch0";
	in.level_name_sid_hash = 0x90111346u;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	const ui::HudCustomization &c = m.customization;
	CHECK(m.spawn_screen.kit_items[0] == std::array<uint32_t, 5>{ 1000, 1002, 1005, 1003, 1004 });
	CHECK(m.kit.selected_kit == 0);
	CHECK(m.kit.number_of_kits == 4);
	CHECK(m.kit.selected_kit_name == ui::text_hash("ID_M_ASSAULT"));
	CHECK(c.customization_team == 1);
	CHECK(c.kits_data[0].name_sid_hash == ui::text_hash("ID_M_ASSAULT"));
	CHECK(c.kits_data[0].hud_icon == 70);
	CHECK(c.kits_data[2].hud_icon == 74);
	CHECK(c.kits_data[0].items[0].item_id == 1000);
	CHECK(c.kits_data[0].items[2].item_id == 1005);
	CHECK(c.kit_primary_weapon.item_id == 1000);
	CHECK(c.kit_secondary_weapon.item_id == 1002);
	CHECK(c.kit_gadget1.item_id == 1005);
	CHECK(c.kit_gadget2.item_id == 0);
	CHECK(c.kit_specialization.item_id == 0);
	CHECK(c.weapon_accessory_main.item_id == 1000);
	CHECK(c.kit_grid_data[0].count == 2);
	CHECK(c.kit_grid_data[0].items[1].item_id == 1001);
	CHECK(c.kit_grid_selected[0] == 0);
	CHECK(c.kit_grid_data[2].count == 2);
	CHECK(c.kit_grid_selected[2] == -1);
	CHECK(c.kit_grid_data[3].count == 1);
	CHECK(c.kit_grid_data[3].items[0].item_id == 501);
	CHECK(c.kit_grid_selected[3] == -1);
	CHECK(c.kit_grid_data[4].count == 2);
	CHECK(c.kit_grid_data[4].items[1].item_id == 302);
	CHECK(c.kit_grid_selected[4] == -1);
	CHECK(c.accessory_grid[0].count == 2);
	CHECK(c.accessory_grid[0].items[1].item_id == 202);
	CHECK(c.accessory_selected[0] == 0);
	CHECK(c.weapon_accessory1.item_id == 201);
	CHECK(c.weapon_accessory2.item_id == 0);
	CHECK(c.accessory_grid[1].count == 0);
	CHECK(state.bad_inputs == 0);

	host::LoadoutChoice pick;
	pick.items[0] = 1001;
	pick.items[2] = 402;
	pick.items[5] = 501;
	pick.accessories[0] = 203;
	pick.specialization = 302;
	in.loadout_choices[0] = pick;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(m.spawn_screen.kit_items[0] == std::array<uint32_t, 5>{ 1001, 1002, 0, 1003, 1004 });
	CHECK(c.kits_data[0].items[0].item_id == 1001);
	CHECK(c.kits_data[0].items[2].item_id == 402);
	CHECK(c.kit_primary_weapon.item_id == 1001);
	CHECK(c.kit_gadget1.item_id == 402);
	CHECK(c.kit_gadget2.item_id == 501);
	CHECK(c.kit_specialization.item_id == 302);
	CHECK(c.weapon_accessory_main.item_id == 1001);
	CHECK(c.weapon_accessory1.item_id == 203);
	CHECK(c.weapon_accessory2.item_id == 0);
	CHECK(c.kit_grid_selected[0] == 1);
	CHECK(c.kit_grid_selected[2] == 1);
	CHECK(c.accessory_grid[0].count == 1);
	CHECK(c.accessory_selected[0] == 0);
	CHECK(state.bad_inputs == 0);
	in.loadout_choices[0].items[0] = 999;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(state.bad_inputs == 1);
	CHECK(c.kit_primary_weapon.item_id == 1000);
	CHECK(m.spawn_screen.kit_items[0][0] == 1000);
	in.loadout_choices[0] = pick;

	const ui::HudMenuList &menu = m.ingame_menu.menu_entries;
	REQUIRE(menu.count == host::kHudMenuSids.size());
	for (size_t i = 0; i < menu.count; ++i) {
		CHECK(menu.entries[i].label_sid_hash == ui::text_hash(host::kHudMenuSids[i]));
		CHECK(menu.entries[i].action == ui::HudMenuAction(i));
	}
	const auto entry = [&](ui::HudMenuAction p_action) { return menu.entries[size_t(p_action)]; };
	CHECK(entry(ui::HudMenuAction::Resume).enabled);
	CHECK(entry(ui::HudMenuAction::Scoreboard).enabled);
	CHECK(entry(ui::HudMenuAction::Squad).enabled);
	CHECK_FALSE(entry(ui::HudMenuAction::Suicide).enabled);
	CHECK(entry(ui::HudMenuAction::Options).enabled);
	CHECK(entry(ui::HudMenuAction::Quit).enabled);
	in.alive = true;
	in.in_menu = true;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(entry(ui::HudMenuAction::Suicide).enabled);
	CHECK(entry(ui::HudMenuAction::Squad).enabled);
	CHECK(entry(ui::HudMenuAction::Options).enabled);
	CHECK(m.user.is_in_menu);
	CHECK(m.user.is_ingame);
	CHECK(std::string(m.user.user_name.data()) == "Own");
	CHECK(std::string(m.settings.current_game_mode.data()) == "TeamDeathMatch0");
	CHECK(m.settings.current_game_mode_name == ui::text_hash(host::kHudTdmModeSid));
	CHECK(m.settings.is_pc);
	CHECK(m.level.current_level == 0x90111346u);
	in.match.phase = net::MatchPhase::RoundOver;
	in.in_menu = false;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK_FALSE(entry(ui::HudMenuAction::Suicide).enabled);
	CHECK_FALSE(m.user.is_in_menu);
	in.match_valid = false;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK_FALSE(m.user.is_ingame);
	CHECK_FALSE(entry(ui::HudMenuAction::Suicide).enabled);
	CHECK(state.bad_inputs == 1);
	CHECK(state.rows_dropped == 0);
	in.match_valid = true;
	for (uint32_t id = 600; assault.slots[2].size() < ui::kHudGridItems + 2; ++id) {
		assault.slots[2].push_back(item(id, sw::kNoWeapon));
	}
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK(c.kit_grid_data[2].count == ui::kHudGridItems);
	CHECK(c.kit_grid_selected[2] == 1);
	CHECK(state.rows_dropped == 2);
	row("unit.loadout_screens", state.bad_inputs == 1 && c.kit_primary_weapon.item_id == 1001,
			"kit, customization grids and accessories from a 8-item catalog, a bad stored choice falls back to the "
			"defaults, 5 menu entries");
}

TEST_CASE("vehicle: a seated soldier's vehicle health in percent, its disabled state and one passenger row per seat "
		  "(own and squad rows squad, other mates friend, empty seats neutral; the driver seat Driver, a weapon seat "
		  "Turret, the rest Idle); on foot or dead nothing") {
	const host::HudStatic st = make_static();
	std::vector<net::PlayerRow> rows{ player(1, 2, "Me"), player(2, 2, "Mate"), player(3, 2, "Stranger") };
	rows[0].squad = 4;
	rows[1].squad = 4;
	rows[2].squad = 7;
	host::LevelVehicles level;
	level.kinds.resize(1);
	level.kinds[0].seat_defs.resize(4);
	level.kinds[0].seat_defs[1].weapons = { 0 };
	level.spawners.resize(3);
	level.spawners[2].kind = 0;
	std::vector<host::PresentedVehicle> vehicles(2);
	vehicles[0].spawner = 1;
	vehicles[0].seat_count = 2;
	vehicles[0].occupants.fill(net::kNoVehicleOccupant);
	vehicles[1].spawner = 2;
	vehicles[1].seat_count = 4;
	vehicles[1].occupants.fill(net::kNoVehicleOccupant);
	vehicles[1].occupants[0] = 2;
	vehicles[1].occupants[1] = 1;
	vehicles[1].occupants[3] = 3;
	vehicles[1].health = 0.4372f;
	vehicles[1].condition = bf3::sim::vehicles::VehicleCondition::Disabled;
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 1;
	in.own_team = 2;
	in.alive = true;
	in.players = rows;
	in.vehicles = vehicles;
	in.level_vehicles = &level;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	const ui::HudVehicle &v = m.vehicle;
	CHECK(v.in_vehicle);
	CHECK(v.health == doctest::Approx(43.72f));
	CHECK(v.damage_state_disabled);
	REQUIRE(v.passenger_list.count == 4);
	const auto &p = v.passenger_list.passengers;
	CHECK(name_of(p[0].name) == "Mate");
	CHECK(p[0].team_state == 0);
	CHECK_FALSE(p[0].is_player);
	CHECK(p[0].seat == ui::HudPassengerSeat::Driver);
	CHECK(name_of(p[1].name) == "Me");
	CHECK(p[1].team_state == 0);
	CHECK(p[1].is_player);
	CHECK(p[1].seat == ui::HudPassengerSeat::Turret);
	CHECK(name_of(p[2].name).empty());
	CHECK(p[2].team_state == 2);
	CHECK(p[2].seat == ui::HudPassengerSeat::Idle);
	CHECK(name_of(p[3].name) == "Stranger");
	CHECK(p[3].team_state == 1);
	const ui::As2Value list = ui::hud_passenger_list(v.passenger_list);
	REQUIRE(list.size() == 4);
	CHECK(list.at(1).field("Name").to_string() == "Me");
	CHECK(list.at(1).field("isPlayer").truthy());
	CHECK(list.at(1).field("seat").to_number() == 1.0);
	CHECK(list.at(3).field("teamState").to_number() == 1.0);
	CHECK_FALSE(list.at(4).defined());

	vehicles[1].condition = bf3::sim::vehicles::VehicleCondition::Healthy;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK_FALSE(m.vehicle.damage_state_disabled);
	vehicles[1].occupants[1] = net::kNoVehicleOccupant;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK_FALSE(m.vehicle.in_vehicle);
	CHECK(m.vehicle.passenger_list.count == 0);
	vehicles[1].occupants[1] = 1;
	in.alive = false;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK_FALSE(m.vehicle.in_vehicle);
}

TEST_CASE("vehicle: the seat's speed in km/h, the vehicle's NameSid, entries 0 and 1's first 1P camera yaw beside the "
		  "hull's, the seat weapon's item hash and the camera Hud's UseWeaponOrientations (R5-UI2 B3)") {
	const host::HudStatic st = make_static();
	std::vector<net::PlayerRow> rows{ player(1, 2, "Me") };
	host::LevelVehicles level;
	level.kinds.resize(1);
	host::LevelVehicleKind &kind = level.kinds[0];
	kind.name_sid = "M1A2";
	kind.seat_defs.resize(2);
	gp::VehicleCameraDef chase;
	gp::VehicleCameraDef driver;
	driver.first_person = true;
	driver.hud.use_weapon_orientations = true;
	driver.transform.right = { 0.0f, 0.0f, -1.0f };
	driver.transform.forward = { 1.0f, 0.0f, 0.0f };
	gp::VehicleCameraDef gunner;
	gunner.first_person = true;
	kind.seat_defs[0].cameras = { chase, driver };
	kind.seat_defs[0].weapons = { 0 };
	kind.seat_defs[1].cameras = { gunner };
	kind.weapons.resize(1);
	kind.weapons[0].item_hash = 545678042u;
	level.spawners.resize(1);
	std::vector<host::PresentedVehicle> vehicles(1);
	vehicles[0].seat_count = 2;
	vehicles[0].occupants.fill(net::kNoVehicleOccupant);
	vehicles[0].occupants[0] = 1;
	const float half = 0.5f * 30.0f * bf3::core::kDegToRadF;
	vehicles[0].rotation = { 0.0f, std::sin(half), 0.0f, std::cos(half) };
	vehicles[0].linear_velocity = { 10.0f, 0.0f, 0.2f };
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::InRound;
	in.own_slot = 1;
	in.own_team = 2;
	in.alive = true;
	in.players = rows;
	in.vehicles = vehicles;
	in.level_vehicles = &level;
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, {}, st, state, m);
	const ui::HudVehicle &v = m.vehicle;
	CHECK(v.speed_kmh == 36);
	CHECK(name_of(v.short_name) == "M1A2");
	CHECK(v.hull_yaw_deg == doctest::Approx(30.0f));
	CHECK(v.entry_yaw_deg[0] == doctest::Approx(120.0f));
	CHECK(v.entry_yaw_deg[1] == doctest::Approx(30.0f));
	CHECK(v.weapon_item == 545678042u);
	CHECK(v.weapon_orientations);
	CHECK_FALSE(v.primary_pitch_deg.has_value());
	in.vehicle_camera = 1;
	host::fill_hud_tdm(in, {}, st, state, m);
	CHECK_FALSE(m.vehicle.weapon_orientations);
}

TEST_CASE("vehicle HUD switches: a prefab input is the OR of its cameras' outputs, fires its events only on a change, "
		  "and every on switch fires its off events when the seat is left (R5-UI1 A4, B)") {
	using Event = gp::VehicleHudGraphEvent;
	gp::VehicleHudDef def;
	gp::VehicleHudSwitch hud;
	hud.terms = { { 0, false }, { 1, false } };
	hud.on_true = { Event{ "g/tank", "UIGraphPriority_Low", false, 1 } };
	hud.on_false = { Event{ "g/tank", "UIGraphPriority_Low", false, 2 } };
	gp::VehicleHudSwitch zoom;
	zoom.terms = { { 0, true } };
	zoom.on_true = { Event{ "g/data", "UIGraphPriority_Normal", false, 3 } };
	zoom.on_false = { Event{ "g/data", "UIGraphPriority_Normal", false, 4 } };
	def.switches = { hud, zoom };
	host::VehicleHudSwitches s;
	const auto step = [&](const gp::VehicleHudDef *p_def, uint64_t p_vehicle, int p_camera, bool p_zoom) {
		std::vector<int32_t> out;
		for (const Event &e : s.step(host::VehicleHudView{ p_def, p_vehicle, p_camera, p_zoom })) {
			out.push_back(e.event);
		}
		return out;
	};
	using Ids = std::vector<int32_t>;
	CHECK(step(&def, 7, 0, false) == Ids{ 1 });
	CHECK(step(&def, 7, 1, false).empty());
	CHECK(step(&def, 7, 1, true).empty());
	CHECK(step(&def, 7, 0, true) == Ids{ 3 });
	CHECK(step(&def, 7, 2, false) == Ids{ 2, 4 });
	CHECK(step(&def, 7, 0, true) == Ids{ 1, 3 });
	CHECK(step(nullptr, 0, -1, false) == Ids{ 2, 4 });
	CHECK(step(&def, 8, 1, false) == Ids{ 1 });
	CHECK(step(&def, 9, 1, false) == Ids{ 2, 1 });
}

TEST_CASE("hostile inputs are skipped or clamped and counted") {
	const host::HudStatic st = make_static();
	std::vector<net::PlayerRow> rows{ player(200, 1, "Spectator slot"), player(3, 9, "Bad team"), player(4, 1, "Bad kit") };
	rows[2].kit = 77;
	rows[0].name_bytes = 200;
	net::PlayerRow long_name = player(5, 1, "SixteenCharsName");
	long_name.name_bytes = 250;
	rows.push_back(long_name);
	host::HudFeedInput in;
	in.tdm = true;
	in.match_valid = true;
	in.match.phase = net::MatchPhase(7);
	in.match.winner = 9;
	in.match.kills = { -5, 3 };
	in.match.kill_limit = -1;
	in.players = rows;
	in.own_slot = 70;
	in.own_team = 5;
	in.spawn_kit = 9;
	in.alive = false;
	in.now_s = std::numeric_limits<double>::quiet_NaN();
	in.server_tick = 10;
	in.own_respawn_tick = std::numeric_limits<uint32_t>::max();
	in.own_revive_until = std::numeric_limits<uint32_t>::max();
	in.kill_card_source.killer_seen = true;
	in.kill_card_source.distance_m = std::numeric_limits<float>::infinity();
	std::vector<host::PresentEvent> events{ death(1, 99, 0), death(250, 3, 0, host::present_flags::kOwnVictim), death(1, 2, 0xFFFE) };
	events[1].value = std::numeric_limits<float>::quiet_NaN();
	host::HudTdmFeedState state;
	ui::HudModel m;
	host::fill_hud_tdm(in, events, st, state, m);
	CHECK(state.bad_inputs >= 10);
	CHECK(m.player_count == 6);
	CHECK(m.players[3].team == 0);
	CHECK(m.players[4].kit == 0);
	CHECK(name_of(m.players[5].name) == "SixteenCharsName");
	CHECK(m.local_player == ui::kHudNoPlayer);
	CHECK(m.local_team == 0);
	CHECK(m.kill_counter.team1_kills == 0);
	CHECK(m.kill_counter.team1_max_kills == 0);
	CHECK(m.messages.kill_message.newest_serial == 2);
	CHECK(state.unknown_defs == 1);
	CHECK(m.kill_card.serial == 1);
	CHECK(m.kill_card.killer == ui::kHudNoPlayer);
	CHECK(m.kill_card.killer_health == 0.0f);
	CHECK(m.kill_card.distance_m < 0.0f);
	CHECK(!m.end_of_round.visible);
	CHECK(!m.pre_round.visible);
	CHECK(m.end_of_round.winner == 0);
	CHECK(m.spawn_screen.selected_kit == 0);
	CHECK(!m.spawn_screen.can_deploy);
	CHECK(std::isfinite(m.spawn_screen.seconds_to_deploy));
	CHECK(m.spawn_screen.seconds_to_deploy <= 3600.0f);
	CHECK(m.spawn_screen.seconds_revive_left <= 3600.0f);
	CHECK(std::isfinite(m.kill_card.seconds_left));

	const host::PresentEvent odd = spawn_event(255);
	host::fill_hud_tdm(in, std::span<const host::PresentEvent>(&odd, 1), st, state, m);
	CHECK(state.frames == 2);
}

TEST_CASE("m2b off: every M2b screen hidden and the M2a part of the model untouched") {
	const host::HudStatic st = make_static();
	ui::HudModel m;
	m.serial = 41;
	m.weapon.active_weapon_ammo = 17;
	m.soldier.health = 55.0f;
	m.kill_card.visible = true;
	m.spawn_screen.visible = true;
	m.pre_round.visible = true;
	m.end_of_round.visible = true;
	std::vector<uint8_t> before(offsetof(ui::HudModel, kill_card));
	std::memcpy(before.data(), &m, before.size());
	host::HudFeedInput in;
	in.match_valid = true;
	in.match.phase = net::MatchPhase::RoundOver;
	const host::PresentEvent d = death(1, 2, 0);
	host::HudTdmFeedState state;
	host::fill_hud_tdm(in, std::span<const host::PresentEvent>(&d, 1), st, state, m);
	CHECK(!m.kill_card.visible);
	CHECK(!m.spawn_screen.visible);
	CHECK(!m.pre_round.visible);
	CHECK(!m.end_of_round.visible);
	CHECK(std::memcmp(&m, before.data(), before.size()) == 0);
	CHECK(state.deaths_fed == 0);
}
}

namespace {

struct TdmInstall {
	bf3::core::InstallReader reader;
	bf3::core::InstallSnapshot before;
	std::shared_ptr<bf3::core::Install> install;
};

TdmInstall *tdm_install() {
	static TdmInstall *s = [] {
		TdmInstall *h = new TdmInstall();
		if (!h->reader.locate({})) {
			return h;
		}
		h->before = h->reader.snapshot();
		bf3::core::Result<std::shared_ptr<bf3::core::Install>> opened = bf3::core::Install::open(h->reader);
		if (opened) {
			h->install = *opened;
		}
		return h;
	}();
	if (s->install == nullptr) {
		bf3::test::skip_install_case(s->reader.describe().c_str());
		return nullptr;
	}
	return s;
}

struct KitItem {
	std::string_view variant;
	std::string_view name;
};
constexpr KitItem kTdmKitItems[] = {
	{ "weapons/m16a4/u_m16a4", "M16A3" },
	{ "weapons/m4a1/u_m4a1", "M4A1" },
	{ "weapons/m27iar/u_m27iar", "M27 IAR" },
	{ "weapons/mk11/u_mk11", "MK11 MOD 0" },
	{ "weapons/ak74m/u_ak74m", "AK-74M" },
	{ "weapons/aks74u/u_aks74u", "AKS-74u" },
	{ "weapons/rpk/u_rpk-74m", "RPK-74M" },
	{ "weapons/svd/u_svd", "SVD" },
	{ "weapons/m9/u_m9", "M9" },
	{ "weapons/mp443/u_mp443", "MP443" },
	{ "weapons/knife/u_knife", "KNIFE" },
	{ "weapons/m67/u_m67", "M67 GRENADE" },
	{ host::kTdmAssaultGadget, "DEFIBRILLATOR" },
};

}

TEST_SUITE("ui-hud-tdm-install") {

TEST_CASE("every string resolves to its recorded English") {
	TdmInstall *ti = tdm_install();
	if (ti == nullptr) {
		return;
	}
	bf3::core::Result<ui::TextDatabase> text = ui::open_text_database(ti->install);
	REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
	struct FeedText {
		std::string_view sid;
		std::string_view english;
	};
	constexpr FeedText kFeedTexts[] = {
		{ host::kHudMenuSids[0], "RESUME" },
		{ host::kHudMenuSids[1], "SCOREBOARD" },
		{ host::kHudMenuSids[2], "SQUAD & TEAM" },
		{ host::kHudMenuSids[3], "SUICIDE" },
		{ host::kHudMenuSids[4], "OPTIONS" },
		{ host::kHudMenuSids[5], "QUIT" },
		{ host::kHudTdmModeSid, "TEAM DEATHMATCH" },
		{ "ID_H_MP_DM_RANDOMSPAWN", "RANDOM SPAWN POINT" },
		{ "ID_M_LEVELNAME_MP_SUBWAY", "OPERATION M\xC3\x89TRO" },
	};
	for (const FeedText &e : kFeedTexts) {
		const std::optional<std::string_view> t = text->find_sid(e.sid);
		const bool pass = t.has_value() && *t == e.english && text->resolves(e.sid);
		row(std::string("text.") + std::string(e.sid), pass,
				"'" + (t ? std::string(*t) : std::string("absent")) + "' (want '" + std::string(e.english) + "')");
		CHECK_MESSAGE(pass, std::string(e.sid));
	}
}

TEST_CASE("the kill card's default dogtags are TextureAssets of Win32/UI") {
	TdmInstall *ti = tdm_install();
	if (ti == nullptr) {
		return;
	}
	bf3::core::Result<std::unique_ptr<bf3::core::EbxLibrary>> ebx =
			bf3::core::EbxLibrary::open(ti->install, { "Win32/UI" });
	REQUIRE_MESSAGE(ebx.ok(), (ebx.ok() ? std::string() : ebx.error().message));
	for (const std::string_view path : { host::kDefaultBasicDogtag, host::kDefaultAdvancedDogtag }) {
		const bf3::core::EbxPartition *p = (*ebx)->partition_by_name(path);
		const std::string type = p != nullptr ? std::string(p->primary().type_name()) : std::string("absent");
		row(std::string("dogtag.") + std::string(path), type == "TextureAsset", type);
		CHECK_MESSAGE(type == "TextureAsset", std::string(path));
	}
}

TEST_CASE("the 13 TDM kit items: names and _small icons") {
	TdmInstall *ti = tdm_install();
	if (ti == nullptr) {
		return;
	}
	bf3::core::Result<sw::InstallWeapons> weapons = sw::open_install_weapons(ti->install);
	REQUIRE_MESSAGE(weapons.ok(), (weapons.ok() ? std::string() : weapons.error().message));
	bf3::core::Result<std::unique_ptr<bf3::core::EbxLibrary>> ebx = bf3::core::EbxLibrary::open(ti->install, { "Win32/UI" });
	REQUIRE_MESSAGE(ebx.ok(), (ebx.ok() ? std::string() : ebx.error().message));
	bf3::core::Result<ui::ItemIconIndex> items = ui::ItemIconIndex::read(**ebx);
	REQUIRE_MESSAGE(items.ok(), (items.ok() ? std::string() : items.error().message));
	bf3::core::Result<ui::TextDatabase> text = ui::open_text_database(ti->install);
	REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
	host::HudStatic table;
	const size_t table_items = host::apply_item_table(table, *items);
	CHECK(table_items > std::size(kTdmKitItems));
	size_t ok = 0;
	size_t pathed = 0;
	size_t arted = 0;
	for (const KitItem &k : kTdmKitItems) {
		bf3::core::Result<gp::WeaponDef> d = weapons->catalog->resolve(std::string(k.variant));
		REQUIRE_MESSAGE(d.ok(), (std::string(k.variant) + ": " + (d.ok() ? std::string() : d.error().message)));
		const ui::ItemIcon *icon = items->find(d->unlock_identifier);

		uint32_t name_hash = d->name_sid_hash;
		if (name_hash == 0 && icon != nullptr && !icon->name_sid.empty()) {
			name_hash = ui::text_hash(icon->name_sid);
		}
		const std::optional<std::string_view> name = text->find(name_hash);
		const bool name_ok = name.has_value() && !name->empty() && *name != "<MISSING>" && (k.name.empty() || *name == k.name);
		bool icon_ok = icon != nullptr && icon->res_name.ends_with("_small");
		std::string icon_detail = icon != nullptr ? icon->res_name : std::string("no description");
		if (icon_ok) {
			bf3::core::Result<ui::ItemIconImage> img = ui::load_item_icon((*ebx)->mount(0), *icon);
			icon_ok = img.ok() && img->width > 0 && img->height > 0 && !img->data.empty();
			icon_detail += img.ok() ? " " + std::to_string(img->width) + "x" + std::to_string(img->height) : ": " + img.error().message;
		}
		const ui::HudItem item = host::hud_item(table, d->unlock_identifier);
		const bool path_ok = icon != nullptr && !icon->path.empty() &&
				std::string_view(item.image_path.data()) == icon->path.substr(0, item.image_path.size() - 1);
		pathed += path_ok ? 1 : 0;
		CHECK_MESSAGE(path_ok, std::string(k.variant));
		const host::HudStaticItem *listed = table.item(d->unlock_identifier);
		bool art_ok = icon != nullptr && !icon->texture_path.empty() && listed != nullptr &&
				std::string_view(listed->texture_path.data()) == icon->texture_path;
		std::string art_detail = icon != nullptr ? icon->texture_path : std::string("no description");
		if (art_ok) {
			ui::ItemIcon art = *icon;
			art.res_name = ui::item_res_name(icon->texture_path);
			bf3::core::Result<ui::ItemIconImage> img = ui::load_item_icon((*ebx)->mount(0), art);
			art_ok = img.ok() && img->width == 256 && img->height == 64;
			art_detail += img.ok() ? " " + std::to_string(img->width) + "x" + std::to_string(img->height)
								   : ": " + img.error().message;
		}
		arted += art_ok ? 1 : 0;
		row("kit_art." + std::string(k.variant), art_ok, art_detail);
		CHECK_MESSAGE(art_ok, std::string(k.variant));
		ok += name_ok && icon_ok ? 1 : 0;
		row("kit." + std::string(k.variant), name_ok && icon_ok,
				"item " + std::to_string(d->unlock_identifier) + ", name '" + (name ? std::string(*name) : std::string("?")) + "', icon " + icon_detail);
		CHECK_MESSAGE(name_ok, std::string(k.variant));
		CHECK_MESSAGE(icon_ok, std::string(k.variant));
	}
	row("kit.all", ok == std::size(kTdmKitItems), std::to_string(ok) + "/" + std::to_string(std::size(kTdmKitItems)) + " kit items with a name and an icon");
	row("kit.item_table", pathed == std::size(kTdmKitItems),
			std::to_string(table_items) + " items in the HUD item table, " + std::to_string(pathed) + "/" +
					std::to_string(std::size(kTdmKitItems)) + " kit items with their image path");
	row("kit.item_art", arted == std::size(kTdmKitItems),
			std::to_string(arted) + "/" + std::to_string(std::size(kTdmKitItems)) +
					" kit items with their 256x64 TexturePath art");
}

TEST_CASE("install.unchanged") {
	TdmInstall *ti = tdm_install();
	if (ti == nullptr) {
		return;
	}
	const bf3::core::SnapshotDiff d = bf3::core::diff_snapshots(ti->before, ti->reader.snapshot());
	row("install.unchanged", ti->before.valid && d.clean(), std::to_string(ti->before.files.size()) + " index files" + (d.clean() ? "" : ": " + d.summary()));
	CHECK(ti->before.valid);
	CHECK(d.clean());
}

}
