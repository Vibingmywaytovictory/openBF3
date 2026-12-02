#include "tdm_strategy.h"

#include "ai_world.h"
#include "squad_focus_orders.h"
#include "tdm_bot_shared.h"
#include "tdm_bot_weapons_vehicles.h"
#include "vehicles/bot_crew.h"

#include "bf3/core/util/format.h"
#include "bf3/host/ai_debug.h"
#include "bf3/host/game_server.h"
#include "bf3/host/server_view.h"
#include "bf3/host/spawn_effects.h"
#include "bf3/host/squads.h"
#include "bf3/host/tdm_rules.h"

#include <algorithm>
#include <cmath>

namespace bf3::host {

namespace {

net::SquadOrderKind wire_order(ai::SquadOrder p_order) {
	switch (p_order) {
		case ai::SquadOrder::Attack:
			return net::SquadOrderKind::Attack;
		case ai::SquadOrder::Defend:
			return net::SquadOrderKind::Defend;
		case ai::SquadOrder::Move:
			return net::SquadOrderKind::Move;
		case ai::SquadOrder::None:
			break;
	}
	return net::SquadOrderKind::None;
}

const char *order_name(ai::SquadOrder p_order) {
	switch (p_order) {
		case ai::SquadOrder::Attack:
			return "attack";
		case ai::SquadOrder::Defend:
			return "defend";
		case ai::SquadOrder::Move:
			return "move";
		case ai::SquadOrder::None:
			break;
	}
	return "none";
}

const char *status_name(ai::StrategicStatus p_status) {
	switch (p_status) {
		case ai::StrategicStatus::Owned:
			return "owned";
		case ai::StrategicStatus::Hostile:
			return "hostile";
		case ai::StrategicStatus::Neutral:
			return "neutral";
		case ai::StrategicStatus::Unknown:
			break;
	}
	return "unknown";
}
}

ControlPointState control_point_state(const sim::logic::ConquestPointView &p_point) {
	ControlPointState state;
	state.owner = p_point.controlled ? int(p_point.team) : 0;
	state.take_over = p_point.controlled ? std::clamp(p_point.progress / sim::logic::kFlagTop, 0.0f, 1.0f) : 1.0f;
	return state;
}

std::vector<int> match_control_points(
		std::span<const BotStrategicArea> p_areas, std::span<const sim::logic::ConquestPointView> p_points) {
	std::vector<int> matched(p_areas.size(), -1);
	for (size_t i = 0; i < p_areas.size(); ++i) {
		const BotStrategicArea &area = p_areas[i];
		if ((area.kind != BotStrategicArea::Kind::Flag && area.kind != BotStrategicArea::Kind::Hq) ||
				area.level_object == UINT32_MAX) {
			continue;
		}
		for (size_t p = 0; p < p_points.size(); ++p) {
			if (p_points[p].level_object == area.level_object) {
				matched[i] = int(p);
				break;
			}
		}
	}
	return matched;
}

TdmStrategy::TdmStrategy(GameServer &r_server, TdmShared &r_shared) : server_(r_server), shared_(r_shared) {}

TdmStrategy::~TdmStrategy() = default;

core::Result<std::unique_ptr<TdmStrategy>> TdmStrategy::create(GameServer &r_server, TdmShared &r_shared) {
	TdmRules *rules = r_server.rules();
	const std::shared_ptr<const BotLevel> &level = r_shared.host.nav;
	if (rules == nullptr || level == nullptr || level->nav == nullptr || level->clusters == nullptr) {
		return core::make_error("tdm strategy: needs the TDM rules and a bot level with nav and clusters");
	}
	std::unique_ptr<TdmStrategy> s(new TdmStrategy(r_server, r_shared));
	s->rules_ = rules;
	s->tuning_ = r_shared.config->strategy;
	s->settings_ = r_shared.config->ai;
	s->settings_.max_bots = int32_t(net::kMaxPlayerRows);
	AiWorldConfig config;
	config.level = level;
	config.world = &r_server.view().world();
	config.squad_size = rules->squads().squad_size();
	config.seed = r_shared.host.match_seed;
	config.areas = r_shared.config->strategic_areas;
	if (const Gunplay *gunplay = r_shared.host.gunplay) {
		config.weapon_type = [gunplay](uint16_t p_def) { return int(tdm_bot::weapon_type(*gunplay, p_def)); };
		config.full_rounds = [gunplay](uint8_t p_slot, uint8_t p_weapon_slot, uint16_t p_def, uint8_t p_variant) {
			return full_rounds(gunplay->table().def(p_def, p_variant), p_weapon_slot, gunplay->effects(p_slot));
		};
		config.max_health = gunplay->level().max_health;
		config.weapon_def = [gunplay](uint16_t p_def, uint8_t p_variant) {
			return &gunplay->table().def(p_def, p_variant);
		};
	}
	for (size_t i = 0; i < 3; ++i) {
		config.eye_heights[i] = r_shared.host.eye_heights[i];
		config.pose_heights[i] = r_shared.host.pose_heights[i];
	}
	config.soldier_radius = r_shared.host.soldier_radius;
	core::Result<std::unique_ptr<HostAiWorld>> world = HostAiWorld::create(config);
	if (!world) {
		return core::error_at("tdm strategy", world.error());
	}
	s->world_ = std::move(*world);
	s->service_ = std::make_unique<RulesSquadService>(*rules);
	// STAND-IN: the squads' order positions draw from their own stream, where the pin has one AIRandom for the AI.
	// Settle: share the spawner's stream once every AIRandom draw of the pin is ported in its order.
	s->squad_random_ = std::make_unique<ai::AIRandom>(ai::AIRandom::seed_for(r_shared.host.match_seed, 0x5351u));
	s->squad_random_->init();
	ai::SquadServices squad_services;
	squad_services.world = s->world_.get();
	squad_services.random = s->squad_random_.get();
	s->waypoint_areas_ = std::make_unique<ai::StrategicWaypointAreas>(s->world_->strategic(), *s->squad_random_);
	squad_services.waypoint_areas = s->waypoint_areas_.get();
	squad_services.patrol = &s->patrol_counts_;
	squad_services.squads = s->service_.get();
	squad_services.strategy = s.get();
	squad_services.information = &s->world_->information();
	squad_services.settings = &s->settings_;
	s->squads_ = std::make_unique<ai::SquadManager>(squad_services);
	ai::AiEventServices events;
	events.squads = s->squads_.get();
	s->courier_.attach(events);
	s->decisions_ = std::make_unique<ai::StrategyDecisions>(
			s->manager_, *s->squads_, s->world_->strategic(), s.get(), s->tuning_);
	if (rules->natives().conquest() != nullptr) {
		s->command_ = std::make_unique<ai::SquadCommanderGame>(*s->squads_, *s->decisions_);
		s->commander_ = std::make_unique<ai::BFCommander>(*s->command_);
	}
	for (int side = 1; side <= 2; ++side) {
		ai::SaiServices services;
		services.timer = s.get();
		services.settings = &s->settings_;
		services.game = s.get();
		services.objects = &s->world_->strategic();
		services.information = &s->world_->information();
		services.grid = &s->world_->grid(side);
		services.squads = s->squads_.get();
		services.decisions = s->decisions_.get();
		services.commander = s->commander_.get();
		s->sai_[size_t(side - 1)] = std::make_unique<ai::Sai>(side, services);
		// STAND-IN: the two sides' SAI cycles start half a period apart. Settle: a playtest of the TDM strategy.
		s->next_cycle_[size_t(side - 1)] = sim::Tick(side - 1) * (s->tuning_.sai_period_ticks / 2u);
	}
	s->orders_ = std::make_unique<ai::SquadOrders>(
			*s->squads_, s.get(), r_shared.config->behaviours, squad_services.formation.max_wait_s);
	s->random_ = std::make_unique<ai::AIRandom>(ai::AIRandom::seed_for(r_shared.host.match_seed, 0x5357u));
	s->random_->init();
	ai::SpawnServices spawn_services;
	spawn_services.squads = s->squads_.get();
	spawn_services.random = s->random_.get();
	spawn_services.information = &s->world_->information();
	s->spawner_ = std::make_unique<ai::BotSpawner>(spawn_services);
	s->heat_.assign(level->areas.size(), 0.0f);
	return s;
}

void TdmStrategy::add_bot(uint8_t p_slot, ai::BotMain &r_bot, const sim::bots::Perception *p_perception) {
	if (p_slot >= bots_.size() || bots_[p_slot] != nullptr) {
		return;
	}
	world_->add_bot(p_slot, false);
	world_->set_perception_source(p_slot, p_perception);
	world_->set_sensing_bot(p_slot, &r_bot);
	if (!shared_.config->squads) {
		return;
	}
	world_->set_squad_bot(p_slot, &r_bot);
	bots_[p_slot] = std::make_unique<ai::BotSquad>(r_bot, *world_, service_.get(), tuning_);
	orders_->add_bot(p_slot, *bots_[p_slot]);
	sync_units();
	world_->step(server_.view(), shared_.heard, shared_.firing, server_.current_tick());
	sync_squads();
	draw_spawn(p_slot);
}

void TdmStrategy::remove_bot(uint8_t p_slot) {
	world_->set_perception_source(p_slot, nullptr);
	world_->set_sensing_bot(p_slot, nullptr);
	if (p_slot >= bots_.size() || bots_[p_slot] == nullptr) {
		return;
	}
	orders_->remove_bot(p_slot);
	for (int side = 1; side <= 2; ++side) {
		if (ai::SquadMember *const member = squads_->squad_member(p_slot, side)) {
			member->detach_bot();
		}
	}
	world_->set_squad_bot(p_slot, nullptr);
	bots_[p_slot].reset();
	spawn_life_[p_slot] = 0;
}

std::optional<sim::Vec3> TdmStrategy::mission(uint8_t p_slot) const {
	if (p_slot >= bots_.size() || bots_[p_slot] == nullptr || bots_[p_slot]->has_no_order()) {
		return std::nullopt;
	}
	for (int side = 1; side <= 2; ++side) {
		const ai::SquadCoordinator *squad = squads_->squad_from_player(p_slot, side);
		// WHY: a squad whose commander's order waits for acceptMission already shows the order's goto, so its bots keep
		// heading for it, as when the order was taken in the tick it was given.
		if (squad != nullptr && squad->mission_status() != ai::SquadMissionStatus::None) {
			return squad->squad_goto_position();
		}
	}
	return std::nullopt;
}

const ai::SquadMember *TdmStrategy::squad_member(uint8_t p_slot) const {
	for (int side = 1; side <= 2; ++side) {
		if (const ai::SquadMember *member = squads_->squad_member(p_slot, side)) {
			return member;
		}
	}
	return nullptr;
}

uint64_t TdmStrategy::squad_mates(uint8_t p_slot) const {
	const SquadTable &table = rules_->squads();
	uint64_t mates = 0;
	for (const uint8_t m : table.members(table.team_of(p_slot), table.squad_of(p_slot))) {
		mates |= m < 64 && m != p_slot ? uint64_t(1) << m : 0u;
	}
	return mates;
}

void TdmStrategy::shots_fired(uint8_t p_slot, int p_side, uint32_t p_target) {
	squads_->shots_fired(int(p_slot), p_side, p_target);
}

float TdmStrategy::area_heat(const ai::AIStrategicArea &p_area) const {
	for (size_t i = 0; i < heat_.size(); ++i) {
		if (world_->area(i) == &p_area) {
			return heat_[i];
		}
	}
	return 0.0f;
}

void TdmStrategy::squad_order(int p_side, int p_squad, ai::SquadOrder p_order, int p_area, const ai::Vec3 &p_position) {
	SquadOrderState order;
	order.kind = wire_order(p_order);
	order.area = p_area >= 0 && p_area < int(net::kNoSquadArea) ? uint16_t(p_area) : net::kNoSquadArea;
	order.position = p_position;
	(void)server_.set_squad_order(uint8_t(p_side), uint8_t(p_squad), order);
	shared_.count(&TdmBotStats::squad_orders, uint64_t(p_order != ai::SquadOrder::None ? 1u : 0u));
	if (AiDebugChannel *debug = shared_.debugging()) {
		debug->record_event(
				tick_, 0xFF, AiDebugEventKind::Strategy, order_text(p_side, p_squad, p_order, p_area, p_position));
	}
}

std::string TdmStrategy::order_text(
		int p_side, int p_squad, ai::SquadOrder p_order, int p_area, const ai::Vec3 &p_position) const {
	std::string out = core::fmt("side %d squad %d %s at (%.0f, %.0f)", p_side, p_squad, order_name(p_order),
			double(p_position.x), double(p_position.z));
	if (p_side != 1 && p_side != 2) {
		return out;
	}
	for (const ai::AIStrategicObject *object : world_->strategic().strategic_objects()) {
		const auto *const area = object->type() == 0 ? static_cast<const ai::AIStrategicArea *>(object) : nullptr;
		if (area == nullptr || area->index() != p_area) {
			continue;
		}
		out += core::fmt(
				": area %d %s, %s, %s, priority %d, temperature %.2f, battle strength friendly %.1f enemy %.1f, "
				"need %d, assigned strength %d, assigned part of wanted %.2f",
				p_area, area->name().c_str(), status_name(area->status(p_side)),
				area->is_attack(p_side) ? "attack side" : "defend side", area->priority(p_side),
				double(area->temperature(p_side)), double(area->friendly_battle_strength(p_side)),
				double(area->enemy_battle_strength(p_side)), area->resource_need(p_side),
				area->assigned_squad_strength(p_side), double(area->assigned_part_of_wanted_strength(p_side)));
		break;
	}
	return out;
}

int TdmStrategy::tickets(int p_side) const {
	if (const sim::logic::ConquestNatives *conquest = rules_->natives().conquest()) {
		return int(std::clamp<int64_t>(conquest->tickets(uint8_t(p_side)), 0, INT32_MAX));
	}
	// STAND-IN: TDM has no tickets, so a side's SAI reads the kills its enemy still needs to win. Settle: a playtest of
	// the TDM strategy.
	const net::MatchState &ms = rules_->match_state();
	const int enemy = p_side == 1 ? 1 : 0;
	return std::max(0, int(ms.kill_limit) - int(ms.kills[size_t(enemy)]));
}

int TdmStrategy::number_of_control_points(int p_side) const {
	return world_->number_of_control_points(p_side);
}

int TdmStrategy::spawn_kit(int p_player_id) const {
	const ai::SquadPlayer *player = world_->player(p_player_id);
	return player != nullptr ? player->spawn_kit() : ai::kDeadBotKit;
}

bool TdmStrategy::is_player_commander(int) const {
	return false;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIStrategicEntity/AIStrategicObjectManager.cpp @c47317b (getClosestObject: the
// object of most gravity, read as an area).
const ai::SquadArea *TdmStrategy::closest_area(const ai::Vec3 &p_position, int p_side) const {
	const ai::AIStrategicObject *const closest = world_->strategic().closest_object(p_position, p_side);
	for (size_t i = 0; decisions_ != nullptr && closest != nullptr && i < decisions_->area_count(); ++i) {
		if (static_cast<const ai::AIStrategicObject *>(&decisions_->area(i).area()) == closest) {
			return &decisions_->area(i);
		}
	}
	return nullptr;
}

// STAND-IN: the control-point area holding the bot (most gravity first) stands for the SAI's present-unit tracking
// (getBotCurrentPos), else none; these SAIs hold no bots. Settle: add the bots to the SAIs (SAI::addBot).
int TdmStrategy::bot_current_area(int p_player_id, int p_side) const {
	const ai::SquadPlayer *const player = world_->player(p_player_id);
	const ai::AiObject *const at = player != nullptr && player->is_alive() ? player->current_vehicle() : nullptr;
	if (at == nullptr) {
		return -1;
	}
	int best = -1;
	float best_gravity = 0.0f;
	for (const ai::AIStrategicObject *object : world_->strategic().strategic_objects()) {
		const auto *const area = object->type() == 0 ? static_cast<const ai::AIStrategicArea *>(object) : nullptr;
		if (area == nullptr || !area->from_control_point() || !area->is_inside(at->position())) {
			continue;
		}
		const float gravity = area->gravity(at->position(), p_side);
		if (best < 0 || gravity > best_gravity) {
			best = area->index();
			best_gravity = gravity;
		}
	}
	return best;
}

bool TdmStrategy::own_all_takeable_control_points(int p_side) const {
	return sai_[0] != nullptr && sai_[0]->own_all_takeable_control_points(p_side);
}

bool TdmStrategy::have_any_owned_and_takeable_control_points(int p_side) const {
	return sai_[0] != nullptr && sai_[0]->have_any_owned_and_takeable_control_points(p_side);
}

void TdmStrategy::sync_units() {
	const size_t slots = server_.view().states().size();
	for (size_t slot = 0; slot < slots && slot <= UINT8_MAX; ++slot) {
		world_->set_battle_strengths(uint8_t(slot), unit_battle_strengths(shared_, uint8_t(slot)),
				unit_strength_type(shared_, uint8_t(slot)));
		world_->set_strategic_strengths(uint8_t(slot), unit_strategic_strengths(shared_, uint8_t(slot)));
	}
}

void TdmStrategy::sync_squads() {
	const SquadTable &table = rules_->squads();
	if (table.revision() == revision_) {
		return;
	}
	revision_ = table.revision();
	for (int side = 1; side <= 2; ++side) {
		for (int q = 1; q <= squads_->coordinator_count(side); ++q) {
			ai::SquadCoordinator &squad = squads_->coordinator(side, q);
			const std::span<const uint8_t> wanted = table.members(uint8_t(side), uint8_t(q));
			for (int i = squad.number_of_squad_members() - 1; i >= 0; --i) {
				const int id = squad.squad_member(i)->player_id();
				if (std::find(wanted.begin(), wanted.end(), uint8_t(id)) != wanted.end()) {
					continue;
				}
				squad.remove_squad_member(id);
				if (size_t(id) < bots_.size() && bots_[size_t(id)] != nullptr) {
					bots_[size_t(id)]->clear_order();
					bots_[size_t(id)]->bot().set_squad_goal(ai::SquadGoal{});
				}
			}
		}
	}
	for (int side = 1; side <= 2; ++side) {
		for (int q = 1; q <= squads_->coordinator_count(side); ++q) {
			for (const uint8_t slot : table.members(uint8_t(side), uint8_t(q))) {
				if (squads_->squad_member(slot, side) == nullptr) {
					squads_->player_joins_squad(slot, q, side);
					if (slot < bots_.size() && bots_[slot] != nullptr) {
						bots_[slot]->join_squad(q);
					}
				}
			}
			squads_->new_squad_leader(side, q);
		}
	}
}

void TdmStrategy::sync_control_points() {
	const sim::logic::ConquestNatives *conquest = rules_->natives().conquest();
	if (conquest == nullptr) {
		return;
	}
	const std::span<const sim::logic::ConquestPointView> points = conquest->points();
	const std::vector<BotStrategicArea> &areas = shared_.host.nav->areas;
	if (matched_points_ != points.size() || control_points_.size() != areas.size()) {
		control_points_ = match_control_points(areas, points);
		matched_points_ = points.size();
	}
	for (size_t i = 0; i < control_points_.size(); ++i) {
		if (control_points_[i] >= 0) {
			const ControlPointState state = control_point_state(points[size_t(control_points_[i])]);
			world_->set_control_point(i, state.owner, state.take_over);
		}
	}
}

void TdmStrategy::draw_spawn(uint8_t p_slot) {
	const std::span<const sim::SoldierState> states = server_.view().states();
	if (p_slot >= states.size()) {
		return;
	}
	spawn_life_[p_slot] = states[p_slot].life + 1u;
	orders_->deployed(p_slot);
	const SquadTable &table = rules_->squads();
	const uint8_t team = table.team_of(p_slot);
	const ai::SquadMember *const member = team != 0 ? squads_->squad_member(int(p_slot), team) : nullptr;
	uint8_t choice = 0;
	const ai::SquadMember *const leader = spawner_->squad_leader_to_follow(member);
	for (uint8_t i = 0; leader != nullptr && i < table.squad_size(); ++i) {
		if (table.mate(p_slot, i) == leader->player_id()) {
			choice = uint8_t(i + 1u);
			break;
		}
	}
	rules_->set_spawn_choice(p_slot, choice);
}

// STAND-IN: a bot's squad spawn is drawn as it joins and after each spawn, where OpenBF2's SAI draws it once the bot is
// dead. Settle: a playtest of the bots' squad spawns.
void TdmStrategy::choose_spawns() {
	const std::span<const sim::SoldierState> states = server_.view().states();
	for (size_t slot = 0; slot < bots_.size() && slot < states.size(); ++slot) {
		if (bots_[slot] != nullptr && spawn_life_[slot] != states[slot].life + 1u) {
			draw_spawn(uint8_t(slot));
		}
	}
}

void TdmStrategy::step(sim::Tick p_tick) {
	if (stepped_ == p_tick) {
		return;
	}
	stepped_ = p_tick;
	tick_ = p_tick;
	TdmShared &sh = shared_;
	sync_units();
	world_->step(server_.view(), sh.heard, sh.firing, p_tick);
	sync_control_points();
	sync_squads();
	reset_on_restart(p_tick);
	take_focus_orders();
	notify_deaths();
	choose_spawns();
	for (uint32_t i = 0; i < tuning_.squad_updates_per_tick; ++i) {
		squads_->update(p_tick);
	}
	for (int side = 1; side <= 2; ++side) {
		ai::Sai &sai = *sai_[size_t(side - 1)];
		sim::Tick &next = next_cycle_[size_t(side - 1)];
		if (sai.stage() == ai::SaiStage::Done) {
			if (p_tick < next) {
				continue;
			}
			next = p_tick + tuning_.sai_period_ticks;
			if (heat_tick_ != p_tick) {
				heat_tick_ = p_tick;
				for (size_t i = 0; i < heat_.size(); ++i) {
					heat_[i] = tdm_area_temperature(sh, sh.host.nav->areas[i], p_tick);
				}
			}
		}
		sai.update(tick_seconds());
	}
	ai::SquadCohesion cohesion;
	orders_->update(p_tick, kSquadNearMetres, cohesion);
	sh.count(&TdmBotStats::squad_samples, cohesion.samples);
	sh.count(&TdmBotStats::squad_near, cohesion.near);
	sh.count(&TdmBotStats::squad_patrol_spots, patrol_counts_.spots);
	sh.count(&TdmBotStats::squad_patrol_redraws, patrol_counts_.redraws);
	sh.count(&TdmBotStats::squad_routed_orders, patrol_counts_.routed);
	sh.count(&TdmBotStats::squad_defend_windows, patrol_counts_.windows);
	sh.count(&TdmBotStats::squad_window_orders, patrol_counts_.window_orders);
	sh.count(&TdmBotStats::squad_window_spots, patrol_counts_.window_spots);
	sh.count(&TdmBotStats::squad_window_drops, patrol_counts_.window_drops);
	sh.count(&TdmBotStats::squad_outside_spots, patrol_counts_.outside_spots);
	sh.count(&TdmBotStats::squad_slot_paths, patrol_counts_.slot_paths);
	sh.count(&TdmBotStats::squad_alternate_fire, patrol_counts_.alternate_fire);
	sh.count(&TdmBotStats::squad_static_flank, patrol_counts_.static_flank);
	sh.count(&TdmBotStats::squad_fire_holds, patrol_counts_.fire_holds);
	sh.count(&TdmBotStats::squad_flank_draws, patrol_counts_.flank_draws);
	sh.count(&TdmBotStats::squad_flanks, patrol_counts_.flanks);
	sh.count(&TdmBotStats::squad_target_shots_seen, patrol_counts_.target_shots_seen);
	patrol_counts_ = {};
	if (sh.stats != nullptr) {
		for (size_t b = 0; b < cohesion.metres.size(); ++b) {
			if (cohesion.metres[b] != 0) {
				sh.stats->squad_metres[b].fetch_add(cohesion.metres[b], std::memory_order_relaxed);
			}
		}
	}
}

void TdmStrategy::take_focus_orders() {
	const sim::logic::ConquestNatives *conquest = rules_->natives().conquest();
	const std::vector<FocusOrder> orders = rules_->focus_orders().since(focus_serial_);
	if (orders.empty() || conquest == nullptr) {
		return;
	}
	focus_serial_ = orders.back().serial;
	if (shared_.stats != nullptr) {
		shared_.stats->squad_focus_serial.store(focus_serial_, std::memory_order_relaxed);
	}
	for (const FocusEvent &e : focus_events(orders, conquest->points())) {
		shared_.count(&TdmBotStats::squad_focus_orders);
		if (e.defend) {
			courier_.event_recieved_defend_squad_order(e.issuer);
		} else {
			courier_.event_recieved_attack_squad_order(e.issuer);
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIStrategic/SAI.cpp @c47317b (the SAI's round reset resets the SquadManager).
void TdmStrategy::reset_on_restart(sim::Tick p_tick) {
	const uint64_t restarts = rules_->stats().restarts;
	if (restarts == restarts_seen_) {
		return;
	}
	restarts_seen_ = restarts;
	squads_->reset(p_tick);
	shared_.count(&TdmBotStats::squad_resets);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AIEventCourier.cpp @c47317b (eventPlayerKilled reaches the squad member's
// squadMemberKilled on a death; a man down is its own event).
void TdmStrategy::notify_deaths() {
	constexpr uint8_t kDead = 0, kAlive = 1, kDown = 2;
	const ServerView &view = server_.view();
	std::array<uint8_t, 64> down{};
	for (const DownedSoldier &d : view.downed()) {
		if (d.slot < down.size()) {
			down[d.slot] = 1;
		}
	}
	const size_t n = std::min(view.states().size(), lives_.size());
	for (size_t s = 0; s < n; ++s) {
		const uint8_t slot = uint8_t(s);
		const uint8_t now = view.alive(slot) ? kAlive : down[s] != 0 ? kDown : kDead;
		if (now == kDead && lives_[s] != kDead) {
			courier_.event_player_killed(int(slot), int(view.team(slot)));
		}
		lives_[s] = now;
	}
}
}
