#include <doctest/doctest.h>

#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/bot/bot_senses.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/squad/bot_squad.h"
#include "bf3/ai/squad/squad_coordinator.h"
#include "bf3/ai/squad/squad_member.h"
#include "bf3/core/thread_pool.h"
#include "bf3/core/util/percentile.h"
#include "bf3/host/ai_world.h"
#include "bf3/host/game_server.h"
#include "bf3/host/squads.h"
#include "bf3/host/tdm_brain.h"
#include "bf3/host/tdm_rules.h"
#include "bf3/sim/command.h"

#include "tdm_fixture.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace bf3;
namespace tt = bf3::test::tdm;

namespace {

constexpr size_t kSlots = 64;
constexpr float kMedianMetres = 20.0f;
constexpr double kNearShare = 0.70;
constexpr double kReachShare = 0.67;
constexpr sim::Tick kReachTicks = 60 * 60;
constexpr uint32_t kHoldSettledTicks = 60;
constexpr float kHoldStillMps = 0.5f;
constexpr int kPaceKillLimit = 5;
constexpr uint32_t kPaceTicks = 1200 * 60;
constexpr uint32_t kPaceFullTicks = 60 * 60;
constexpr int kCohesionKills = 50;
constexpr int kSquadsOffKills = 25;
constexpr uint32_t kSquadsOffTicks = 180 * 60;
constexpr float kOnMateMetres = 2.0f;

struct ActivityLog final : host::TdmBotObserver {
	std::array<host::TdmBotActivity, kSlots> activity{};
	uint64_t decisions = 0, listless = 0, move_to = 0, idle = 0;

	void commanded(sim::Tick, uint8_t p_bot, host::TdmBotActivity p_activity, const sim::Command &) override {
		if (p_bot < kSlots) {
			activity[p_bot] = p_activity;
		}
	}
	void urgencies(sim::Tick, uint8_t, const ai::BotMain &p_bot_main) override {
		const ai::WaypointList *const list = p_bot_main.waypoints();
		++decisions;
		listless += list == nullptr || list->kind() == ai::WaypointKind::Empty ? 1u : 0u;
		move_to += p_bot_main.behaviour() == ai::InfantryBehaviour::MoveTo ? 1u : 0u;
		idle += p_bot_main.behaviour() == ai::InfantryBehaviour::Idle ? 1u : 0u;
	}
};

tt::TdmRunConfig bots_only(uint64_t p_seed, int p_kill_limit) {
	tt::TdmRunConfig c;
	c.seed = p_seed;
	c.bots = 32;
	c.peer = false;
	c.rules.mode = host::MatchRulesConfig::Mode::Tdm;
	c.rules.deploy_screen = false;
	c.rules.revive = true;
	c.rules.kill_limit_override = p_kill_limit;
	c.rules.preround_override_s = 0.0f;
	c.rules.max_players = 32;
	c.after_round_ticks = 0;
	c.hashes = false;
	return c;
}

struct Cohesion {
	std::vector<float> distances;
	uint64_t decisions = 0, listless = 0, move_to = 0, idle = 0;
	uint64_t samples = 0, near = 0;
	uint32_t bots = 0, unsquadded = 0, oversized = 0;
	uint64_t squad_spawns = 0, spawns = 0, on_leader = 0, on_member = 0;
	uint64_t weapon_presses = 0;
	uint64_t slot_paths = 0;
	uint64_t alternate_fire = 0, static_flank = 0, fire_holds = 0, flank_draws = 0, flanks = 0;
	uint64_t fire_target_ticks = 0, target_shots = 0, target_shots_seen = 0;
	tt::TdmRunResult result;
	std::string error;
};

Cohesion run_cohesion(
		const tt::TdmLevel &p_level, uint64_t p_seed, bool p_squads, int p_kill_limit, uint32_t p_max_ticks = 0) {
	Cohesion out;
	tt::TdmRunConfig c = bots_only(p_seed, p_kill_limit);
	if (p_max_ticks > 0) {
		c.max_ticks = p_max_ticks;
	}
	const auto log = std::make_shared<ActivityLog>();
	const auto stats = std::make_shared<host::TdmBotStats>();
	c.configure_bots = [log, stats, p_squads](host::TdmBotConfig &r_bots) {
		r_bots.tuning_cfg = OPENBF3_BOT_TUNING_CFG;
		r_bots.observer = log;
		r_bots.squads = p_squads;
		r_bots.stats = stats;
	};
	std::array<uint8_t, kSlots> seen{};
	std::array<uint32_t, kSlots> origin_life{};
	std::array<sim::Vec3, kSlots> origin{};
	std::array<uint32_t, kSlots> spawned_life{};
	uint64_t squad_spawns_seen = 0;
	c.on_tick = [&](sim::Tick, host::GameServer &r_server, tt::ScriptedPeer *) {
		const host::TdmRules *rules = r_server.rules();
		if (rules == nullptr || rules->phase() != net::MatchPhase::InRound) {
			return;
		}
		const host::SquadTable &squads = rules->squads();
		const bool one_squad_spawn = rules->stats().squad_spawns == squad_spawns_seen + 1u;
		squad_spawns_seen = rules->stats().squad_spawns;
		std::vector<uint8_t> fresh;
		for (const net::PlayerRow &row : rules->players()) {
			const sim::SoldierState *self = row.slot < kSlots ? r_server.soldier(row.slot) : nullptr;
			if (row.bot && tt::is_alive(self) && spawned_life[row.slot] != self->life + 1u) {
				spawned_life[row.slot] = self->life + 1u;
				fresh.push_back(row.slot);
			}
		}
		if (one_squad_spawn && fresh.size() == 1u) {
			const uint8_t slot = fresh.front();
			const sim::SoldierState *self = r_server.soldier(slot);
			const std::span<const uint8_t> members = squads.members(squads.team_of(slot), squads.squad_of(slot));
			const auto beside = [&](uint8_t p_mate) {
				const sim::SoldierState *mate = r_server.soldier(p_mate);
				return p_mate != slot && tt::is_alive(mate) &&
						tt::distance(mate->position, self->position) <= kOnMateMetres;
			};
			if (!members.empty() && beside(members.front())) {
				++out.on_leader;
			} else if (members.size() > 1u && std::any_of(members.begin() + 1, members.end(), beside)) {
				++out.on_member;
			}
		}
		for (const net::PlayerRow &row : rules->players()) {
			if (!row.bot || row.slot >= kSlots || seen[row.slot] != 0) {
				continue;
			}
			seen[row.slot] = 1;
			++out.bots;
			const uint8_t squad = squads.squad_of(row.slot);
			out.unsquadded += squad == 0 ? 1u : 0u;
			out.oversized += squads.members(squads.team_of(row.slot), squad).size() > squads.squad_size() ? 1u : 0u;
		}
		for (uint8_t team = 1; team <= host::kSquadTeams; ++team) {
			for (uint8_t q = 1; q <= net::kMaxSquads; ++q) {
				const std::span<const uint8_t> members = squads.members(team, q);
				if (members.size() < 2) {
					continue;
				}
				const uint8_t leader = members.front();
				const sim::SoldierState *lead = r_server.soldier(leader);
				if (!tt::is_alive(lead)) {
					continue;
				}
				if (origin_life[leader] != lead->life + 1u) {
					origin_life[leader] = lead->life + 1u;
					origin[leader] = lead->position;
				}
				if (tt::distance(lead->position, origin[leader]) <=
						ai::kCohesionLeaderWalkedNears * host::kSquadNearMetres) {
					continue;
				}
				for (size_t i = 1; i < members.size(); ++i) {
					const sim::SoldierState *member = r_server.soldier(members[i]);
					if (!tt::is_alive(member) || log->activity[members[i]] == host::TdmBotActivity::Fight) {
						continue;
					}
					const float d = tt::distance(member->position, lead->position);
					out.distances.push_back(d);
					++out.samples;
					out.near += d <= host::kSquadNearMetres ? 1u : 0u;
				}
			}
		}
	};
	core::Result<tt::TdmRunResult> r = tt::run_tdm(p_level, c);
	if (!r) {
		out.error = r.error().message;
		return out;
	}
	out.result = std::move(*r);
	out.decisions = log->decisions;
	out.listless = log->listless;
	out.move_to = log->move_to;
	out.idle = log->idle;
	out.squad_spawns = out.result.rules.squad_spawns;
	out.spawns = out.result.rules.spawns_scored + out.result.rules.spawn_fallbacks + out.squad_spawns;
	out.weapon_presses = stats->squad_weapon_presses.load();
	out.slot_paths = stats->squad_slot_paths.load();
	out.alternate_fire = stats->squad_alternate_fire.load();
	out.static_flank = stats->squad_static_flank.load();
	out.fire_holds = stats->squad_fire_holds.load();
	out.flank_draws = stats->squad_flank_draws.load();
	out.flanks = stats->squad_flanks.load();
	out.fire_target_ticks = stats->fire_target_ticks.load();
	out.target_shots = stats->squad_target_shots.load();
	out.target_shots_seen = stats->squad_target_shots_seen.load();
	return out;
}

struct UrgencyLog final : host::TdmBotObserver {
	std::array<host::TdmBotActivity, kSlots> activity{};
	std::array<bool, kSlots> holding{};
	std::array<sim::Vec3, kSlots> position{}, target{};
	float far_m = 0.0f;
	uint64_t samples = 0, move_to_first = 0;

	void commanded(sim::Tick, uint8_t p_bot, host::TdmBotActivity p_activity, const sim::Command &) override {
		if (p_bot < kSlots) {
			activity[p_bot] = p_activity;
		}
	}
	void urgencies(sim::Tick, uint8_t p_bot, const ai::BotMain &p_bot_main) override {
		const ai::SquadMember *const member = p_bot_main.squad_member();
		// WHY: the host's table shows a squad's order for a tick after the AI drops its mission and while a new one is
		// issued; a bot whose squad holds no accepted mission idles as BF2's (the owner's 2026-12-03 decision).
		const bool mission = member != nullptr && member->squad().mission_status() == ai::SquadMissionStatus::Accepted;
		if (p_bot >= kSlots || !holding[p_bot] || !mission || activity[p_bot] == host::TdmBotActivity::Fight ||
				tt::distance(position[p_bot], target[p_bot]) < far_m) {
			return;
		}
		const float move_to = p_bot_main.weighted_urgency(ai::InfantryBehaviour::MoveTo);
		++samples;
		move_to_first += move_to > p_bot_main.weighted_urgency(ai::InfantryBehaviour::Idle) &&
						move_to > p_bot_main.weighted_urgency(ai::InfantryBehaviour::Random)
				? 1u
				: 0u;
	}
};

struct Mission {
	uint8_t team = 0, squad = 0, slot = 0;
	uint32_t life = 0;
	// WHY: a squad without a mission idles as BF2's (the owner's 2026-12-03 decision), so a member's 60 s count only
	// the ticks its squad holds the order, and a re-issued order resumes the member's mission.
	sim::Tick held = 0;
	host::SquadOrderState order;
	bool open = true, reached = false, died = false, superseded = false, late = false;
};

struct Orders {
	std::vector<Mission> missions;
	uint64_t orders = 0, resumed = 0;
	uint64_t urgency_samples = 0, move_to_first = 0;
	tt::TdmRunResult result;
	std::string error;
};

bool same_order(const host::SquadOrderState &p_a, const host::SquadOrderState &p_b) {
	return p_a.kind == p_b.kind && p_a.area == p_b.area && p_a.position[0] == p_b.position[0] &&
			p_a.position[1] == p_b.position[1] && p_a.position[2] == p_b.position[2];
}

Orders run_orders(const tt::TdmLevel &p_level, uint64_t p_seed, float p_arrive_m, float p_far_m) {
	Orders out;
	tt::TdmRunConfig c = bots_only(p_seed, 50);
	const auto log = std::make_shared<UrgencyLog>();
	log->far_m = p_far_m;
	c.configure_bots = [log](host::TdmBotConfig &r_bots) {
		r_bots.tuning_cfg = OPENBF3_BOT_TUNING_CFG;
		r_bots.observer = log;
	};
	std::array<std::array<host::SquadOrderState, net::kMaxSquads>, host::kSquadTeams> last{};
	c.on_tick = [&](sim::Tick p_tick, host::GameServer &r_server, tt::ScriptedPeer *) {
		const host::TdmRules *rules = r_server.rules();
		if (rules == nullptr) {
			return;
		}
		const host::SquadTable &squads = rules->squads();
		log->holding.fill(false);
		for (Mission &m : out.missions) {
			if (!m.open) {
				continue;
			}
			const sim::SoldierState *s = r_server.soldier(m.slot);
			const host::SquadOrderState &now = squads.order(m.team, m.squad);
			if (!tt::is_alive(s) || s->life != m.life || squads.squad_of(m.slot) != m.squad) {
				m.died = true;
			} else if (tt::distance(s->position, m.order.position) <= p_arrive_m) {
				m.reached = true;
			} else if (now.kind != net::SquadOrderKind::None && !same_order(now, m.order)) {
				m.superseded = true;
			} else if (same_order(now, m.order) && ++m.held > kReachTicks) {
				m.late = true;
			}
			m.open = !(m.died || m.reached || m.superseded || m.late);
			if (m.open && same_order(now, m.order)) {
				log->holding[m.slot] = true;
				log->position[m.slot] = s->position;
				log->target[m.slot] = m.order.position;
			}
		}
		for (uint8_t team = 1; team <= host::kSquadTeams; ++team) {
			for (uint8_t q = 1; q <= net::kMaxSquads; ++q) {
				const host::SquadOrderState &now = squads.order(team, q);
				host::SquadOrderState &was = last[team - 1u][q - 1u];
				if (same_order(now, was)) {
					continue;
				}
				was = now;
				if (now.kind == net::SquadOrderKind::None || rules->phase() != net::MatchPhase::InRound) {
					continue;
				}
				++out.orders;
				const std::span<const uint8_t> members = squads.members(team, q);
				for (size_t i = 1; i < members.size(); ++i) {
					const sim::SoldierState *s = r_server.soldier(members[i]);
					if (!tt::is_alive(s)) {
						continue;
					}
					const bool resumed = std::any_of(out.missions.begin(), out.missions.end(), [&](const Mission &p_m) {
						return p_m.open && p_m.slot == members[i] && p_m.life == s->life && same_order(p_m.order, now);
					});
					if (resumed) {
						++out.resumed;
						continue;
					}
					Mission m;
					m.team = team;
					m.squad = q;
					m.slot = members[i];
					m.life = s->life;
					m.order = now;
					out.missions.push_back(m);
				}
			}
		}
	};
	core::Result<tt::TdmRunResult> r = tt::run_tdm(p_level, c);
	if (!r) {
		out.error = r.error().message;
		return out;
	}
	out.result = std::move(*r);
	out.urgency_samples = log->samples;
	out.move_to_first = log->move_to_first;
	return out;
}

struct HoldLog final : host::TdmBotObserver {
	static constexpr uint32_t kPlanTicks = 2;
	std::array<bool, kSlots> holding{};
	std::array<uint32_t, kSlots> held_for{};
	uint64_t hold_ticks = 0, hold_moving = 0;

	void urgencies(sim::Tick, uint8_t p_bot, const ai::BotMain &p_bot_main) override {
		if (p_bot < kSlots) {
			const auto &move_to =
					static_cast<const ai::BBMoveTo &>(*p_bot_main.behaviour_of(ai::InfantryBehaviour::MoveTo));
			holding[p_bot] = p_bot_main.behaviour() == ai::InfantryBehaviour::MoveTo && move_to.holding();
		}
	}
	void commanded(sim::Tick, uint8_t p_bot, host::TdmBotActivity p_activity, const sim::Command &p_command) override {
		if (p_bot >= kSlots) {
			return;
		}
		if (!holding[p_bot] || p_activity == host::TdmBotActivity::Dead ||
				p_activity == host::TdmBotActivity::Restricted) {
			held_for[p_bot] = 0;
			return;
		}
		if (++held_for[p_bot] <= kPlanTicks) {
			return;
		}
		++hold_ticks;
		hold_moving += p_command.move_forward != 0 || p_command.move_right != 0 ||
						(p_command.buttons & sim::buttons::kSprint) != 0
				? 1u
				: 0u;
	}
};

struct Holds {
	uint64_t hold_ticks = 0, hold_moving = 0;
	uint64_t settled_ticks = 0;
	double settled_speed = 0.0;
	tt::TdmRunResult result;
	std::string error;
};

struct SenseLog final : host::TdmBotObserver {
	explicit SenseLog(const sim::MotorParams &p_motor) : motor(p_motor) {}
	const sim::MotorParams &motor;
	uint64_t samples = 0, sensing = 0, records = 0, direct = 0, max_records = 0;
	uint64_t bodies = 0, bodies_off = 0, own_radii = 0, own_radii_off = 0;
	uint64_t agents = 0, focused = 0, moving = 0, soldier_plans = 0;
	uint64_t armed = 0, reloads = 0, throttled = 0;
	uint64_t sensed_enemies = 0, gridded_enemies = 0, max_grid_enemies = 0;
	uint64_t fired_at = 0, direct_fire = 0, indirect_fire = 0;
	std::array<uint64_t, kSlots> new_enemies{};
	std::array<uint64_t, kSlots> incoming{};
	std::array<uint64_t, kSlots> warnings{};
	std::array<uint64_t, kSlots> look_plans{};
	std::array<uint64_t, kSlots> look_entries{};

	float body_radius(ai::SoldierPose p_pose) const {
		const sim::Pose pose = p_pose == ai::SoldierPose::Crouching ? sim::Pose::Crouch
				: p_pose == ai::SoldierPose::Lying					? sim::Pose::Prone
																	: sim::Pose::Stand;
		return std::max(motor.radius, 0.5f * motor.poses[size_t(pose)].height);
	}

	void urgencies(sim::Tick, uint8_t p_bot, const ai::BotMain &p_bot_main) override {
		if (p_bot >= kSlots) {
			return;
		}
		++samples;
		const ai::BotSenses *senses = p_bot_main.senses();
		if (senses == nullptr) {
			return;
		}
		++sensing;
		const uint64_t n = senses->sensed_objects().size();
		records += n;
		max_records = std::max(max_records, n);
		const ai::InformationManager &information = *senses->services().information;
		const auto *world = dynamic_cast<const host::HostAiWorld *>(senses->services().world);
		std::vector<uint32_t> in_grid;
		const ai::Information *self = information.information(p_bot_main.sense_equipment());
		const int side = self != nullptr ? self->side() : 0;
		if (world != nullptr && (side == 1 || side == 2)) {
			world->grid(side).all_information(in_grid, nullptr);
			uint64_t enemies = 0;
			for (const uint32_t h : in_grid) {
				const ai::Information *known = information.information(h);
				enemies += known != nullptr && known->side() != side ? 1u : 0u;
			}
			max_grid_enemies = std::max(max_grid_enemies, enemies);
		}
		for (const auto &[handle, object] : senses->sensed_objects()) {
			direct += (object->flags & ai::kSenseSeen) != 0 && (object->flags & ai::kSenseIndirect) == 0 ? 1u : 0u;
			const ai::Information *sensed = information.information(handle);
			const ai::AiObject *body = sensed != nullptr ? sensed->ai_object() : nullptr;
			if (sensed != nullptr && sensed->side() != side && (object->flags & ai::kSenseSeen) != 0) {
				++sensed_enemies;
				gridded_enemies += std::find(in_grid.begin(), in_grid.end(), handle) != in_grid.end() ? 1u : 0u;
			}
			if (body != nullptr && body->is_of_type(ai::InformationType::Soldier)) {
				++bodies;
				bodies_off += body->bounding_radius() != body_radius(body->soldier_pose()) ? 1u : 0u;
			}
		}
		const ai::Information *own = information.information(p_bot_main.sense_equipment());
		const ai::AiObject *own_body = own != nullptr ? own->ai_object() : nullptr;
		if (own_body != nullptr && own_body->physical() != nullptr) {
			++own_radii;
			own_radii_off += own_body->physical()->radius() != motor.radius ? 1u : 0u;
		}
		const ai::AiObjectArmament *arms = own_body != nullptr ? own_body->armament() : nullptr;
		if (arms != nullptr && arms->active_weapon() >= 0) {
			++armed;
			reloads += arms->weapons()[size_t(arms->active_weapon())]->reload_time() > 0.0f ? 1u : 0u;
		}
		throttled += p_bot_main.bound_input(ai::PlayerInputMap::Throttle) != 0.0f ? 1u : 0u;
		new_enemies[p_bot] = p_bot_main.stats().seen_new_enemies;
		incoming[p_bot] = p_bot_main.stats().incoming_projectiles;
		warnings[p_bot] = p_bot_main.stats().grenade_warnings;
		fired_at += senses->incoming_fire().empty() ? 0u : 1u;
		for (const ai::BotSenses::FireEntry &fire : senses->incoming_fire()) {
			direct_fire += fire.first->is_direct() ? 1u : 0u;
			indirect_fire += fire.first->is_direct() ? 0u : 1u;
		}
		if (const ai::SensingAgent *agent = p_bot_main.sensing()) {
			++agents;
			focused += agent->focus_quadrant() >= 0 ? 1u : 0u;
			const ai::Vec2 &move = agent->move_direction();
			moving += move.x * move.x + move.y * move.y > 0.5f ? 1u : 0u;
			look_plans[p_bot] = agent->plans_built();
			look_entries[p_bot] = p_bot_main.plan().entry_runs(ai::BAPStatementType::LookAt);
			const ai::BAPStatement *plan = agent->plan();
			soldier_plans +=
					plan != nullptr && plan->pattern_id() == p_bot_main.sensing_patterns().soldier().id() ? 1u : 0u;
		}
	}
};

struct Senses {
	uint64_t samples = 0, sensing = 0, records = 0, direct = 0, max_records = 0, new_enemies = 0;
	uint64_t bodies = 0, bodies_off = 0, own_radii = 0, own_radii_off = 0;
	uint64_t agents = 0, focused = 0, moving = 0, look_plans = 0, look_entries = 0, soldier_plans = 0;
	uint64_t spot_presses = 0, spots_applied = 0;
	uint64_t armed = 0, reloads = 0, throttled = 0;
	uint64_t sensed_enemies = 0, gridded_enemies = 0, max_grid_enemies = 0;
	uint64_t incoming = 0, fired_at = 0, direct_fire = 0, indirect_fire = 0, warnings = 0;
	tt::TdmRunResult result;
	std::string error;
};

Senses run_senses(const tt::TdmLevel &p_level, uint64_t p_seed) {
	Senses out;
	tt::TdmRunConfig c = bots_only(p_seed, 50);
	c.max_ticks = 60 * 60;
	const auto log = std::make_shared<SenseLog>(p_level.shared->motor);
	c.configure_bots = [log](host::TdmBotConfig &r_bots) {
		r_bots.tuning_cfg = OPENBF3_BOT_TUNING_CFG;
		r_bots.observer = log;
	};
	c.on_tick = [&out](sim::Tick, host::GameServer &r_server, tt::ScriptedPeer *) {
		const host::SpottingStats spotting = r_server.stats().spotting;
		out.spot_presses = spotting.presses;
		out.spots_applied = spotting.spots_applied;
	};
	core::Result<tt::TdmRunResult> r = tt::run_tdm(p_level, c);
	if (!r) {
		out.error = r.error().message;
		return out;
	}
	out.result = std::move(*r);
	out.samples = log->samples;
	out.sensing = log->sensing;
	out.records = log->records;
	out.direct = log->direct;
	out.max_records = log->max_records;
	out.bodies = log->bodies;
	out.bodies_off = log->bodies_off;
	out.own_radii = log->own_radii;
	out.own_radii_off = log->own_radii_off;
	out.agents = log->agents;
	out.focused = log->focused;
	out.moving = log->moving;
	out.armed = log->armed;
	out.reloads = log->reloads;
	out.throttled = log->throttled;
	for (const uint64_t n : log->look_plans) {
		out.look_plans += n;
	}
	for (const uint64_t n : log->look_entries) {
		out.look_entries += n;
	}
	out.soldier_plans = log->soldier_plans;
	out.sensed_enemies = log->sensed_enemies;
	out.gridded_enemies = log->gridded_enemies;
	out.max_grid_enemies = log->max_grid_enemies;
	for (const uint64_t n : log->new_enemies) {
		out.new_enemies += n;
	}
	for (const uint64_t n : log->incoming) {
		out.incoming += n;
	}
	for (const uint64_t n : log->warnings) {
		out.warnings += n;
	}
	out.fired_at = log->fired_at;
	out.direct_fire = log->direct_fire;
	out.indirect_fire = log->indirect_fire;
	return out;
}

Holds run_holds(const tt::TdmLevel &p_level, uint64_t p_seed) {
	Holds out;
	tt::TdmRunConfig c = bots_only(p_seed, 50);
	c.max_ticks = 90 * 60;
	const auto log = std::make_shared<HoldLog>();
	c.configure_bots = [log](host::TdmBotConfig &r_bots) {
		r_bots.tuning_cfg = OPENBF3_BOT_TUNING_CFG;
		r_bots.observer = log;
	};
	c.on_tick = [&](sim::Tick, host::GameServer &r_server, tt::ScriptedPeer *) {
		for (uint8_t slot = 0; slot < kSlots; ++slot) {
			const sim::SoldierState *s = r_server.soldier(slot);
			if (log->held_for[slot] >= kHoldSettledTicks && tt::is_alive(s)) {
				++out.settled_ticks;
				out.settled_speed += std::hypot(s->velocity[0], s->velocity[2]);
			}
		}
	};
	core::Result<tt::TdmRunResult> r = tt::run_tdm(p_level, c);
	if (!r) {
		out.error = r.error().message;
		return out;
	}
	out.result = std::move(*r);
	out.hold_ticks = log->hold_ticks;
	out.hold_moving = log->hold_moving;
	return out;
}
}

TEST_SUITE("host-tdm-squads") {
	TEST_CASE(
			"bots-only TDM, seeds 1-3: every bot in a squad, members keep up with a leader who left its deploy "
			"point, outside a fight, bots spawn on squad mates, and an idle member outside a fire, medic, revive or "
			"resupply plan presses weapon slot 2, and a fire plan on a seen soldier records its BAPIWFire target, the "
			"squads' copy too") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const std::vector<Cohesion> runs = core::parallel_map<Cohesion>(
				3, [&](size_t i) { return run_cohesion(*level, uint64_t(i + 1), true, kCohesionKills); }, 3);
		uint64_t presses = 0;
		uint64_t slot_paths = 0;
		uint64_t alternate_fire = 0;
		uint64_t flank_draws = 0;
		for (size_t i = 0; i < runs.size(); ++i) {
			const Cohesion &run = runs[i];
			REQUIRE_MESSAGE(run.error.empty(), run.error);
			const float median = core::nearest_rank(run.distances, 0.5);
			const double near = run.samples > 0 ? double(run.near) / double(run.samples) : 0.0;
			std::printf("host.tdm.squads seed %zu: %u bots, %u without a squad, %u in an oversized squad; %llu member "
						"ticks outside a fight with the leader away from where it deployed, "
						"median %.1f m to the leader, %.1f %% within %.0f m; spawns %llu, on a squad mate %llu (beside "
						"the leader %llu, beside another member %llu); %llu squad slot-2 presses; kills %d / %d in %u "
						"ticks\n",
					i + 1, run.bots, run.unsquadded, run.oversized, (unsigned long long)run.samples, median,
					100.0 * near, host::kSquadNearMetres, (unsigned long long)run.spawns,
					(unsigned long long)run.squad_spawns, (unsigned long long)run.on_leader,
					(unsigned long long)run.on_member, (unsigned long long)run.weapon_presses, run.result.kills[1],
					run.result.kills[2], run.result.ticks);
			CHECK(run.result.failure.empty());
			CHECK(run.result.round_over);
			CHECK(run.bots == 32u);
			CHECK(run.unsquadded == 0u);
			CHECK(run.oversized == 0u);
			CHECK(run.samples > 0u);
			CHECK(median <= kMedianMetres);
			CHECK(near >= kNearShare);
			CHECK(run.squad_spawns > 0u);
			CHECK(run.on_leader > 0u);
			CHECK(run.on_member == 0u);
			presses += run.weapon_presses;
			std::printf("host.tdm.squads seed %zu: %llu followers' slot paths (moveToSlotPos)\n", i + 1,
					(unsigned long long)run.slot_paths);
			slot_paths += run.slot_paths;
			std::printf("host.tdm.squads seed %zu: squad maneuvers: alternate fire %llu squad ticks (%llu holds), "
						"static flank %llu squad ticks (%llu draws, %llu flanks)\n",
					i + 1, (unsigned long long)run.alternate_fire, (unsigned long long)run.fire_holds,
					(unsigned long long)run.static_flank, (unsigned long long)run.flank_draws,
					(unsigned long long)run.flanks);
			alternate_fire += run.alternate_fire;
			flank_draws += run.flank_draws;
			std::printf("host.tdm.squads seed %zu: %llu bot ticks with a fire plan's BAPIWFire target\n", i + 1,
					(unsigned long long)run.fire_target_ticks);
			CHECK(run.fire_target_ticks > 0u);
			std::printf(
					"host.tdm.squads seed %zu: %llu fire plans told SquadManager::shotsFired their target, %llu squad "
					"mates shown it\n",
					i + 1, (unsigned long long)run.target_shots, (unsigned long long)run.target_shots_seen);
			CHECK(run.target_shots > 0u);
			CHECK(run.target_shots_seen > 0u);
		}
		CHECK(presses > 0u);
		CHECK(slot_paths > 0u);
		CHECK(alternate_fire > 0u);
		CHECK(flank_draws > 0u);
	}
	TEST_CASE("host-tdm-squads: install unchanged") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level != nullptr) {
			tt::check_install_unchanged(*level);
		}
	}
}

TEST_SUITE("host-tdm-squads-off") {
	TEST_CASE(
			"bots-only TDM, seed 1, the bots' squads off: every bot still in a squad, but no bot is handed a waypoint "
			"list, so none chooses BBMoveTo and each idles as BF2's bot without one; the run is bounded by its ticks") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const Cohesion run = run_cohesion(*level, 1, false, kSquadsOffKills, kSquadsOffTicks);
		REQUIRE_MESSAGE(run.error.empty(), run.error);
		std::printf(
				"host.tdm.squads_off: %u bots, %u without a squad; %llu decisions, %llu with no waypoint list, %llu "
				"BBMoveTo, %llu BBIdle; %llu member ticks with the leader away from where it deployed; kills %d / %d "
				"in %u ticks, round over %d\n",
				run.bots, run.unsquadded, (unsigned long long)run.decisions, (unsigned long long)run.listless,
				(unsigned long long)run.move_to, (unsigned long long)run.idle, (unsigned long long)run.samples,
				run.result.kills[1], run.result.kills[2], run.result.ticks, int(run.result.round_over));
		CHECK(run.result.failure.empty());
		CHECK(run.bots == 32u);
		CHECK(run.unsquadded == 0u);
		CHECK(run.decisions > 0u);
		CHECK(run.listless == run.decisions);
		CHECK(run.move_to == 0u);
		CHECK(run.idle > 0u);
	}
	TEST_CASE("host-tdm-squads-off: install unchanged") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level != nullptr) {
			tt::check_install_unchanged(*level);
		}
	}
}

namespace {

struct Pace {
	tt::TdmRunResult result;
	std::string error;
};

void check_pace(const tt::TdmLevel &p_level, uint32_t p_bots, uint32_t p_max_ticks) {
	const std::vector<Pace> runs = core::parallel_map<Pace>(
			6,
			[&](size_t i) {
				Pace pace;
				tt::TdmRunConfig c = bots_only(uint64_t(i + 1), kPaceKillLimit);
				c.bots = p_bots;
				c.peer = true;
				c.rules.deploy_screen = true;
				c.rules.min_players_override = 1;
				c.max_ticks = p_max_ticks;
				c.configure_bots = [](host::TdmBotConfig &r_bots) { r_bots.tuning_cfg = OPENBF3_BOT_TUNING_CFG; };
				core::Result<tt::TdmRunResult> r = tt::run_tdm(p_level, c);
				if (r) {
					pace.result = std::move(*r);
				} else {
					pace.error = r.error().message;
				}
				return pace;
			},
			3);
	for (size_t i = 0; i < runs.size(); ++i) {
		REQUIRE_MESSAGE(runs[i].error.empty(), runs[i].error);
		const tt::TdmRunResult &r = runs[i].result;
		std::printf("host.tdm.pace %u bots seed %zu: kills %d / %d in %.1f s, round over %d\n", p_bots, i + 1,
				r.kills[1], r.kills[2], double(r.ticks) * sim::kTickSeconds, int(r.round_over));
		CHECK(r.failure.empty());
		CHECK(r.round_over);
	}
}

}

TEST_SUITE("host-tdm-pace") {
	TEST_CASE("TDM with 4 bots and an idle player, seeds 1-6: a round to 5 kills ends inside 1200 s") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level != nullptr) {
			check_pace(*level, 4, kPaceTicks);
		}
	}
	TEST_CASE(
			"TDM with 31 bots and an idle player, godot.eor's rounds, seeds 1-6: a round to 5 kills ends inside 60 s") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level != nullptr) {
			check_pace(*level, 31, kPaceFullTicks);
		}
	}
	TEST_CASE("host-tdm-pace: install unchanged") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level != nullptr) {
			tt::check_install_unchanged(*level);
		}
	}
}

TEST_SUITE("host-tdm-hold") {
	TEST_CASE("bots-only TDM through AiBotSource, seeds 1-3, 90 s: a bot holding under a squad order sends no move "
			  "intent and stands still") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const std::vector<Holds> runs =
				core::parallel_map<Holds>(3, [&](size_t i) { return run_holds(*level, uint64_t(i + 1)); }, 3);
		for (size_t i = 0; i < runs.size(); ++i) {
			const Holds &run = runs[i];
			REQUIRE_MESSAGE(run.error.empty(), run.error);
			const double speed = run.settled_ticks > 0 ? run.settled_speed / double(run.settled_ticks) : 0.0;
			std::printf(
					"host.tdm.hold seed %zu: %llu hold ticks, %llu with a move intent; %llu ticks held over %u ticks "
					"in a row, mean speed %.2f m/s; kills %d / %d\n",
					i + 1, (unsigned long long)run.hold_ticks, (unsigned long long)run.hold_moving,
					(unsigned long long)run.settled_ticks, kHoldSettledTicks, speed, run.result.kills[1],
					run.result.kills[2]);
			CHECK(run.result.failure.empty());
			CHECK(run.hold_ticks > 0u);
			CHECK(run.hold_moving == 0u);
			CHECK(run.settled_ticks > 0u);
			CHECK(speed <= kHoldStillMps);
		}
	}
	TEST_CASE("host-tdm-hold: install unchanged") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level != nullptr) {
			tt::check_install_unchanged(*level);
		}
	}
}

TEST_SUITE("host-tdm-senses") {
	TEST_CASE("bots-only TDM through AiBotSource, seed 1, 60 s: every bot senses through BotSenses, which holds seen "
			  "enemies with contacts and reports new enemies; a sensed soldier's sphere is the one round his pose's "
			  "capsule and a bot's own physical radius is the soldier's PhysicalRadius") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		const Senses run = run_senses(*level, 1);
		REQUIRE_MESSAGE(run.error.empty(), run.error);
		std::printf(
				"host.tdm.senses: %llu decision samples, %llu with senses; %llu sensed records (%llu seen directly), "
				"at most %llu at once; %llu new enemies reported; kills %d / %d\n",
				(unsigned long long)run.samples, (unsigned long long)run.sensing, (unsigned long long)run.records,
				(unsigned long long)run.direct, (unsigned long long)run.max_records,
				(unsigned long long)run.new_enemies, run.result.kills[1], run.result.kills[2]);
		std::printf("host.tdm.senses: %llu spot presses from the bots' new enemies, %llu spots applied\n",
				(unsigned long long)run.spot_presses, (unsigned long long)run.spots_applied);
		CHECK(run.spot_presses > 0u);
		CHECK(run.result.failure.empty());
		CHECK(run.samples > 0u);
		CHECK(run.sensing == run.samples);
		CHECK(run.direct > 0u);
		CHECK(run.max_records > 0u);
		CHECK(run.new_enemies > 0u);
		std::printf(
				"host.tdm.senses: PhysicalRadius %.3f; %llu sensed soldiers (%llu off), %llu own radii (%llu off)\n",
				double(level->shared->motor.radius), (unsigned long long)run.bodies, (unsigned long long)run.bodies_off,
				(unsigned long long)run.own_radii, (unsigned long long)run.own_radii_off);
		CHECK(level->shared->motor.radius > 0.0f);
		CHECK(run.bodies > 0u);
		CHECK(run.bodies_off == 0u);
		CHECK(run.own_radii > 0u);
		CHECK(run.own_radii_off == 0u);
		std::printf("host.tdm.senses: %llu sensing agents sampled, %llu with a focus quadrant, %llu moving; %llu look "
					"plans, %llu samples holding a soldier pattern plan, %llu look entries run\n",
				(unsigned long long)run.agents, (unsigned long long)run.focused, (unsigned long long)run.moving,
				(unsigned long long)run.look_plans, (unsigned long long)run.soldier_plans,
				(unsigned long long)run.look_entries);
		CHECK(run.agents == run.samples);
		CHECK(run.focused > 0u);
		CHECK(run.moving > 0u);
		CHECK(run.look_plans > 0u);
		CHECK(run.soldier_plans > 0u);
		CHECK(run.look_entries > 0u);
		std::printf("host.tdm.senses: %llu samples with an active weapon, %llu of them with a reload time; %llu with a "
					"reported throttle\n",
				(unsigned long long)run.armed, (unsigned long long)run.reloads, (unsigned long long)run.throttled);
		CHECK(run.reloads > 0u);
		CHECK(run.throttled > 0u);
		std::printf("host.tdm.senses: %llu seen enemy records, %llu of them on the side's grid; at most %llu enemies "
					"on a side's grid\n",
				(unsigned long long)run.sensed_enemies, (unsigned long long)run.gridded_enemies,
				(unsigned long long)run.max_grid_enemies);
		CHECK(run.sensed_enemies > 0u);
		CHECK(run.gridded_enemies == run.sensed_enemies);
		CHECK(run.max_grid_enemies > 0u);
		std::printf("host.tdm.senses: %llu rounds told to the bots' senses; %llu samples under incoming fire, %llu "
					"direct and %llu indirect fire records\n",
				(unsigned long long)run.incoming, (unsigned long long)run.fired_at, (unsigned long long)run.direct_fire,
				(unsigned long long)run.indirect_fire);
		CHECK(run.incoming > 0u);
		CHECK(run.fired_at > 0u);
		CHECK(run.direct_fire > 0u);
		CHECK(run.indirect_fire > 0u);
		std::printf("host.tdm.senses: %llu grenade warnings set by the rounds\n", (unsigned long long)run.warnings);
	}
	TEST_CASE("host-tdm-senses: install unchanged") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level != nullptr) {
			tt::check_install_unchanged(*level);
		}
	}
}

TEST_SUITE("host-tdm-orders") {
	TEST_CASE(
			"bots-only TDM, seeds 4-6: members of a squad given a mission who live to a verdict reach its arrive "
			"radius within 60 s of their squad holding it, and choose MoveTo while their squad's mission is accepted") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		host::TdmBotConfig tuning;
		REQUIRE(host::load_bot_tuning(OPENBF3_BOT_TUNING_CFG, tuning).ok());
		const float arrive = tuning.behaviours.mission_arrive_m;
		const float far = tuning.behaviours.squad_far_m;
		const std::vector<Orders> runs = core::parallel_map<Orders>(
				3, [&](size_t i) { return run_orders(*level, uint64_t(i + 4), arrive, far); }, 3);
		uint64_t pooled_judged = 0, pooled_kept = 0;
		for (size_t i = 0; i < runs.size(); ++i) {
			const Orders &run = runs[i];
			REQUIRE_MESSAGE(run.error.empty(), run.error);
			uint64_t reached = 0, died = 0, superseded = 0, late = 0, open = 0;
			for (const Mission &m : run.missions) {
				reached += m.reached ? 1u : 0u;
				died += m.died ? 1u : 0u;
				superseded += m.superseded ? 1u : 0u;
				late += m.late ? 1u : 0u;
				open += m.open ? 1u : 0u;
			}
			const uint64_t judged = reached + late;
			const double share = judged > 0 ? double(reached) / double(judged) : 0.0;
			pooled_judged += judged;
			pooled_kept += reached;
			std::printf(
					"host.tdm.orders seed %zu: %llu orders passed down (%llu members' missions resumed), %zu member "
					"missions: %llu reached %.0f m, "
					"%llu late, %llu died with no verdict, "
					"%llu superseded before 60 s held, %llu open at the end; %.1f %% of the verdicts reached; "
					"MoveTo above Idle and Random in %llu of %llu decisions %.0f m or more from the target; kills "
					"%d / %d\n",
					i + 4, (unsigned long long)run.orders, (unsigned long long)run.resumed, run.missions.size(),
					(unsigned long long)reached, arrive, (unsigned long long)late, (unsigned long long)died,
					(unsigned long long)superseded, (unsigned long long)open, 100.0 * share,
					(unsigned long long)run.move_to_first, (unsigned long long)run.urgency_samples, far,
					run.result.kills[1], run.result.kills[2]);
			CHECK(run.result.failure.empty());
			CHECK(run.orders > 0u);
			CHECK(judged > 0u);
			CHECK(run.urgency_samples > 0u);
			CHECK(run.move_to_first == run.urgency_samples);
		}
		const double pooled = pooled_judged > 0 ? double(pooled_kept) / double(pooled_judged) : 0.0;
		std::printf("host.tdm.orders pooled: %llu of %llu member missions with a verdict reached, %.1f %%\n",
				(unsigned long long)pooled_kept, (unsigned long long)pooled_judged, 100.0 * pooled);
		CHECK(pooled >= kReachShare);
	}
	TEST_CASE("host-tdm-orders: install unchanged") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level != nullptr) {
			tt::check_install_unchanged(*level);
		}
	}
}
