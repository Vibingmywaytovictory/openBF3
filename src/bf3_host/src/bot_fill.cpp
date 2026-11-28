#include "bf3/host/bot_fill.h"

#include "bot_director.h"
#include "bot_weapon_templates.h"
#include "strategic_map.h"
#include "vehicles/vehicle_nav.h"

#include "bf3/core/cache/disk_cache.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/mode_areas.h"
#include "bf3/core/level/source_digest.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/host/ai_level_config.h"
#include "bf3/host/level_load.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/soldier_motor.h"
#include "bf3/sim/spawn.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

namespace bf3::host {

namespace {

using Clock = std::chrono::steady_clock;

using bf3::core::ms_since;
using bf3::core::seconds_since;

sim::bots::BotGoal::Kind goal_kind(BotPointRow::Kind p_kind) {
	switch (p_kind) {
		case BotPointRow::Kind::Flag:
			return sim::bots::BotGoal::Kind::Flag;
		case BotPointRow::Kind::Hq:
			return sim::bots::BotGoal::Kind::Hq;
		case BotPointRow::Kind::Mcom:
			return sim::bots::BotGoal::Kind::Mcom;
		default:
			return sim::bots::BotGoal::Kind::Spawn;
	}
}

class BotSource final : public CommandSource {
public:
	BotSource(BotDirector *p_director, uint32_t p_index) :
			director_(p_director), index_(p_index) {}
	sim::Command command(sim::Tick p_tick, const sim::SoldierState &p_state) override {
		return director_->command(index_, p_tick, p_state);
	}

private:
	BotDirector *director_ = nullptr;
	uint32_t index_ = 0;
};

}

// STAND-IN: hand-picked reach (m) within which a spawn, MCOM or flag counts as on the nav mesh, and the vertical
// reach below. Settle: the objectives' own radii from their trigger volumes.
float bot_point_radius(BotPointRow::Kind p_kind) {
	switch (p_kind) {
		case BotPointRow::Kind::Spawn:
			return 1.0f;
		case BotPointRow::Kind::Mcom:
			return 2.0f;
		default:
			return 5.0f;
	}
}

float bot_point_vertical(BotPointRow::Kind p_kind) {
	return p_kind == BotPointRow::Kind::Spawn ? 1.0f : 3.0f;
}

uint32_t mode_main_component(const sim::NavWorld &p_nav, const sim::NavComponents &p_components, std::span<const core::level::CombatAreaDef> p_areas) {
	if (p_areas.empty() || p_components.area.empty()) {
		return p_components.largest;
	}
	const auto inside = [&](float p_x, float p_z) {
		for (const core::level::CombatAreaDef &a : p_areas) {
			bool in = false;
			const size_t n = a.polygon.size();
			for (size_t i = 0, j = n - 1; n >= 3 && i < n; j = i++) {
				const float xi = a.polygon[i][0], zi = a.polygon[i][1];
				const float xj = a.polygon[j][0], zj = a.polygon[j][1];
				if ((zi > p_z) != (zj > p_z) && p_x < (xj - xi) * (p_z - zi) / (zj - zi) + xi) {
					in = !in;
				}
			}
			if (in) {
				return true;
			}
		}
		return false;
	};
	const std::vector<double> in = sim::nav_component_area_in(p_nav, p_components, inside);
	uint32_t best = p_components.largest;
	double most = 0.0;
	for (uint32_t c = 0; c < in.size(); ++c) {
		if (in[c] > most) {
			most = in[c];
			best = c;
		}
	}
	return best;
}

uint32_t main_weak_component(const sim::NavComponents &p_components, uint32_t p_main) {
	for (size_t i = 0; i < p_components.component.size() && i < p_components.weak_component.size(); ++i) {
		if (p_components.component[i] == p_main) {
			return p_components.weak_component[i];
		}
	}
	return UINT32_MAX;
}

core::Result<std::shared_ptr<const BotLevel>> load_bot_level(const LevelDatabase &p_db, const SharedLevel &p_shared, const BotLoadOptions &p_options,
		LoadProgress *p_progress) {
	(void)p_progress;
	if (p_db.level == nullptr || p_db.world == nullptr || p_shared.static_world == nullptr) {
		return core::make_error("load_bot_level: no level database or static world");
	}
	auto out = std::make_shared<BotLevel>();
	out->level = p_shared.level;
	out->mode = p_shared.mode;
	sim::NavParams params = p_options.params;
	if (p_options.params_from_motor) {
		const sim::NavParams soldier = sim::nav_params_from_motor(p_shared.motor);
		params.agent_radius = soldier.agent_radius;
		params.agent_height = soldier.agent_height;
		params.crouch_height = soldier.crouch_height;
		params.agent_climb = soldier.agent_climb;
		params.max_slope_degrees = soldier.max_slope_degrees;
	}

	Clock::time_point clock = Clock::now();
	std::optional<core::level::LevelCombatTiles> own_combat;
	const core::level::LevelCombatTiles *combat = p_options.combat;
	if (combat == nullptr) {
		core::Result<core::level::LevelCombatTiles> c =
				core::level::mode_combat_tiles(*p_db.level, *p_db.world, params.region_margin);
		if (!c) {
			return core::error_at("load_bot_level: combat areas", c.error());
		}
		own_combat = std::move(*c);
		combat = &*own_combat;
	}
	out->seconds_areas = seconds_since(clock);
	if (combat->tiles.empty()) {
		return core::make_error("load_bot_level: " + p_shared.level + " has no combat-area tile");
	}
	out->region.assign(combat->tiles.begin(), combat->tiles.end());

	clock = Clock::now();
	sim::NavLoadOptions nav_options;
	nav_options.bake.params = params;
	nav_options.bake.threads = p_options.threads;
	nav_options.bake.link_shapes = p_shared.static_world;
	nav_options.bake.layer_mask = p_options.layer_mask;
	nav_options.world.build.threads = p_options.threads;
	nav_options.world.soup_threads = p_options.threads;
	nav_options.bake.water = combat->water;
	// STAND-IN: each water mesh triangle is a flat water plane at its highest corner, besides the LakeData outlines,
	// so a deep river bed is unwalkable as a lake's is. Settle: BF3's water depth rule for soldiers on water meshes.
	if (p_shared.water != nullptr) {
		for (size_t b = 0; b < p_shared.water->body_count(); ++b) {
			for (const std::array<sim::Vec3, 3> &t : p_shared.water->body_triangles(b)) {
				core::level::WaterPlane plane;
				plane.y = std::max({ t[0][1], t[1][1], t[2][1] });
				plane.polygon = { { t[0][0], t[0][2] }, { t[1][0], t[1][2] }, { t[2][0], t[2][2] } };
				nav_options.bake.water.push_back(std::move(plane));
			}
		}
	}
	nav_options.region = out->region;
	core::Result<std::shared_ptr<const sim::NavWorld>> nav =
			sim::load_nav_world_cached(p_options.cache, *p_db.level, *p_db.world, nullptr, *p_shared.static_world, nav_options);
	if (!nav) {
		return core::error_at("load_bot_level: nav", nav.error());
	}
	out->nav = std::move(*nav);
	out->seconds_nav = seconds_since(clock);
	if (p_options.vehicle_nav && p_shared.vehicles != nullptr) {
		clock = Clock::now();
		for (size_t c = 0; c < kHullClasses; ++c) {
			const std::optional<sim::NavParams> vehicle = vehicle_nav_params(params, *p_shared.vehicles, HullClass(c));
			if (!vehicle) {
				continue;
			}
			sim::NavLoadOptions vehicle_options = nav_options;
			vehicle_options.bake.params = *vehicle;
			core::Result<std::shared_ptr<const sim::NavWorld>> baked = sim::load_nav_world_cached(
					p_options.cache, *p_db.level, *p_db.world, nullptr, *p_shared.static_world, vehicle_options);
			if (!baked) {
				return core::error_at("load_bot_level: vehicle nav", baked.error());
			}
			out->vehicle_navs[c] = std::move(*baked);
			out->vehicle_components[c] = sim::nav_components(*out->vehicle_navs[c]);
		}
		out->seconds_vehicle_nav = seconds_since(clock);
	}

	clock = Clock::now();
	core::Result<core::level::ModeAreas> areas = core::level::read_mode_areas(*p_db.world);
	if (!areas) {
		return core::error_at("load_bot_level: mode areas", areas.error());
	}
	out->components = sim::nav_components(*out->nav);
	out->main_component = mode_main_component(*out->nav, out->components, areas->combat_areas);
	out->seconds_components = seconds_since(clock);
	core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(p_shared.static_world);
	if (!world) {
		return core::error_at("load_bot_level: settle world", world.error());
	}
	sim::SoldierMotor motor;
	BF3_TRY(motor.init(**world, p_shared.motor));
	BotRowsResult rows = bot_point_rows(*out->nav, out->components, out->main_component, areas->objectives, p_shared.spawns, motor, **world, true);
	out->main_component = rows.main;
	out->points = std::move(rows.points);
	out->objectives = std::move(rows.objectives);

	core::Result<std::unique_ptr<sim::NavQuery>> query = sim::NavQuery::create(out->nav);
	if (!query) {
		return core::error_at("load_bot_level: query", query.error());
	}
	out->spawns = make_bot_spawns(out->points, p_shared.spawns, out->components, out->main_component, **query, motor, **world, p_options.synthetic_spawns,
			p_options.seed);
	clock = Clock::now();
	BF3_TRY(build_strategic_map(*out, areas->objectives));
	core::Sha256Digest install{};
	if (p_options.cache != nullptr && p_options.cache->is_open()) {
		core::Result<core::level::SourceDigest> digest = core::level::level_source_digest(*p_db.level);
		if (digest && digest->digest) {
			install = *digest->digest;
		}
	}
	core::Result<CachedAiAreas> ai_areas = cached_strategic_areas(p_options.cache, install, out->level, *out);
	if (!ai_areas) {
		return core::error_at("load_bot_level", ai_areas.error());
	}
	out->ai_areas = std::move(ai_areas->text);
	if (p_shared.gunplay != nullptr) {
		core::Result<CachedWeaponTemplates> weapons = cached_weapon_templates(
				p_options.cache, install, out->level, out->mode, *p_shared.gunplay, p_shared.vehicles.get());
		if (!weapons) {
			return core::error_at("load_bot_level", weapons.error());
		}
		out->ai_weapons = std::move(weapons->templates);
	}
	out->seconds_strategic = seconds_since(clock);
	return std::shared_ptr<const BotLevel>(std::move(out));
}

BotRowsResult bot_point_rows(const sim::NavWorld &p_nav, const sim::NavComponents &p_components, uint32_t p_main,
		std::span<const core::level::ModeObjectiveDef> p_objectives, std::span<const sim::SpawnPoint> p_spawns, const sim::SoldierMotor &p_motor,
		const sim::CollisionWorld &p_world, bool p_main_from_rows) {
	BotRowsResult out;
	for (size_t i = 0; i < p_objectives.size(); ++i) {
		const core::level::ModeObjectiveDef &o = p_objectives[i];
		BotPointRow row;
		row.kind = o.kind == core::level::ModeObjectiveDef::Kind::Hq ? BotPointRow::Kind::Hq
				: o.kind == core::level::ModeObjectiveDef::Kind::Mcom	 ? BotPointRow::Kind::Mcom
																		 : BotPointRow::Kind::Flag;
		row.index = uint32_t(i);
		row.point = { float(o.position[0]), float(o.position[1]), float(o.position[2]) };
		out.points.push_back(row);
	}
	for (size_t i = 0; i < p_spawns.size(); ++i) {
		BotPointRow row;
		row.kind = BotPointRow::Kind::Spawn;
		row.index = uint32_t(i);
		const sim::SettleResult r = sim::settle_spawn(p_motor, p_world, p_spawns[i], 1, 0);
		row.settled = r.ok;
		row.point = r.ok ? r.state.position : p_spawns[i].position;
		out.points.push_back(row);
	}
	for (BotPointRow &row : out.points) {
		const float radius = bot_point_radius(row.kind);
		const float vertical = bot_point_vertical(row.kind);
		row.check = sim::nav_check_point(p_nav, p_components, row.point, { radius + 1.0f, vertical + 1.0f, radius + 1.0f });
		row.on_mesh = row.check.poly != 0 && row.check.horizontal <= radius && std::fabs(row.check.vertical) <= vertical;
	}
	uint32_t main = p_main;
	if (p_main_from_rows) {
		std::vector<uint32_t> held(p_components.area.size(), 0);
		for (const BotPointRow &row : out.points) {
			if (row.on_mesh && row.check.component < held.size()) {
				++held[row.check.component];
			}
		}

		const auto better = [&](uint32_t a, uint32_t b) {
			if (held[a] != held[b]) {
				return held[a] > held[b];
			}
			if ((a == p_main) != (b == p_main)) {
				return a == p_main;
			}
			return p_components.area[a] > p_components.area[b];
		};
		uint32_t best = UINT32_MAX;
		for (uint32_t c = 0; c < held.size(); ++c) {
			if (held[c] > 0 && (best == UINT32_MAX || better(c, best))) {
				best = c;
			}
		}
		if (best != UINT32_MAX) {
			main = best;
		}
	}
	out.main = main;
	const uint32_t main_weak = main_weak_component(p_components, main);
	const std::vector<uint8_t> reaching = sim::nav_components_reaching(p_nav, p_components, main);
	for (BotPointRow &row : out.points) {
		row.in_main = row.on_mesh && row.check.component == main;
		row.in_main_weak = row.on_mesh && main_weak != UINT32_MAX && row.check.weak_component == main_weak;
		row.reaches_main = row.on_mesh && row.check.component < reaching.size() && reaching[row.check.component] != 0;
		if (row.in_main) {
			sim::bots::BotGoal g;
			g.kind = goal_kind(row.kind);
			g.position = row.check.nearest;
			g.poly = row.check.poly;
			g.index = row.index;
			out.objectives.push_back(g);
		}
	}
	return out;
}

BotSpawns make_bot_spawns(std::span<const BotPointRow> p_rows, std::span<const sim::SpawnPoint> p_spawns, const sim::NavComponents &p_components,
		uint32_t p_main, sim::NavQuery &p_query, const sim::SoldierMotor &p_motor, const sim::CollisionWorld &p_world, uint32_t p_synthetic, uint64_t p_seed) {
	BotSpawns out;
	out.level_points = uint32_t(p_spawns.size());

	for (const BotPointRow &row : p_rows) {
		if (row.kind == BotPointRow::Kind::Spawn && row.in_main && row.index < p_spawns.size()) {
			out.points.push_back(p_spawns[row.index]);
		}
	}
	out.in_main = uint32_t(out.points.size());
	out.excluded = out.level_points - out.in_main;

	const auto has_team = [&](int p_team) {
		for (const sim::SpawnPoint &p : out.points) {
			if (p.team == p_team || p.team == 0) {
				return true;
			}
		}
		return false;
	};
	// STAND-IN: a side without a spawn on the main nav island shares the other's, and with none at all the bots spawn at
	// random settled points on it. Settle: spawn the bots through the mode's own spawn rules only.
	if (!out.points.empty() && (!has_team(1) || !has_team(2))) {
		out.teams_merged = true;
		for (sim::SpawnPoint &p : out.points) {
			p.team = 0;
		}
	}

	if (out.points.empty()) {
		uint64_t rng = p_seed ^ 0x5DEECE66Dull;
		uint32_t made = 0;
		for (uint32_t attempts = 0; made < p_synthetic && attempts < p_synthetic * 8u; ++attempts) {
			sim::NavPolyRef poly = 0;
			sim::Vec3 at{};
			if (!p_query.random_point(rng, p_components, p_main, &poly, &at)) {
				break;
			}
			sim::SpawnPoint sp;
			sp.position = at;
			sp.yaw = uint16_t(rng >> 48);
			sp.team = 0;
			sp.index = UINT32_MAX - made;
			const sim::SettleResult r = sim::settle_spawn(p_motor, p_world, sp, 1, 0);
			if (!r.ok) {
				continue;
			}
			out.points.push_back(sp);
			++made;
		}
		out.synthetic = made;
	}
	return out;
}

core::Result<std::unique_ptr<BotDirector>> BotDirector::create(std::shared_ptr<const BotFillConfig> p_config, uint64_t p_seed) {
	if (p_config == nullptr || p_config->level == nullptr || p_config->level->nav == nullptr) {
		return core::make_error("bots: no bot level");
	}
	std::unique_ptr<BotDirector> d(new BotDirector());
	d->config_ = std::move(p_config);
	core::Result<std::unique_ptr<sim::NavQuery>> query = sim::NavQuery::create(d->config_->level->nav, d->config_->query);
	if (!query) {
		return core::error_at("bots", query.error());
	}
	d->query_ = std::move(*query);
	d->paths_ = std::make_unique<sim::bots::PathService>(*d->query_, d->config_->paths);
	d->brains_.reserve(d->config_->count);
	for (uint32_t i = 0; i < d->config_->count; ++i) {
		d->brains_.emplace_back(i, p_seed, d->config_->walker);
	}
	return d;
}

BotDirector::~BotDirector() = default;

uint32_t BotDirector::count() const {
	return uint32_t(brains_.size());
}

std::unique_ptr<CommandSource> BotDirector::source(uint32_t p_index) {
	return std::make_unique<BotSource>(this, p_index);
}

sim::Command BotDirector::command(uint32_t p_index, sim::Tick p_tick, const sim::SoldierState &p_state) {
	const Clock::time_point start = Clock::now();
	if (p_tick != run_tick_) {
		run_tick_ = p_tick;
		brains_ms_ = 0.0;
		thinks_tick_ = 0;
		paths_->run();
		paths_ms_ = ms_since(start);
	}
	if (p_index >= brains_.size()) {
		sim::Command c;
		c.tick = p_tick;
		return c;
	}
	sim::bots::WalkerBrain &brain = brains_[p_index];
	const BotLevel &level = *config_->level;
	sim::bots::WalkerView view;
	view.tick = p_tick;
	view.slot = p_index;
	view.self = &p_state;
	view.objectives = level.objectives;
	view.components = &level.components;
	view.main_component = level.main_component;
	view.query = query_.get();
	view.paths = paths_.get();
	const uint64_t thinks = brain.stats().thinks;
	const sim::Command c = brain.command(view);
	thinks_tick_ += uint32_t(brain.stats().thinks - thinks);
	brains_ms_ += ms_since(start);
	return c;
}

BotFillStats BotDirector::stats() const {
	BotFillStats s;
	s.bots = uint32_t(brains_.size());
	s.thinks_last_tick = thinks_tick_;
	s.path_iterations_last_tick = paths_->stats().iterations_last;
	s.paths_pending = uint32_t(paths_->pending());
	s.last_brains_ms = brains_ms_;
	s.last_paths_ms = paths_ms_;
	for (const sim::bots::WalkerBrain &b : brains_) {
		s.walkers.add(b.stats());
	}
	s.paths = paths_->stats();
	s.query = query_->stats();
	return s;
}

double BotDirector::paths_ms_total() const {
	return paths_->stats().ms_run;
}

const sim::bots::WalkerBrain &BotDirector::brain(uint32_t p_index) const {
	return brains_[p_index];
}

}

namespace bf3::host {

void BotNav::run_once(sim::Tick p_tick) {
	if (p_tick == run_tick || paths == nullptr) {
		return;
	}
	run_tick = p_tick;
	const Clock::time_point start = Clock::now();
	paths->run();
	for (const std::unique_ptr<sim::bots::PathService> &vehicle : vehicle_paths) {
		if (vehicle != nullptr) {
			vehicle->run();
		}
	}
	paths_ms += ms_since(start);
}

sim::bots::WalkerView BotNav::view(sim::Tick p_tick, uint32_t p_slot, const sim::SoldierState &p_self, std::span<const sim::bots::BotGoal> p_objectives,
		float p_stand_eye_height) {
	sim::bots::WalkerView v;
	v.tick = p_tick;
	v.slot = p_slot;
	v.self = &p_self;
	v.stand_eye_height = p_stand_eye_height;
	v.objectives = p_objectives;
	if (level != nullptr) {
		v.components = &level->components;
		v.main_component = level->main_component;
	}
	v.query = query.get();
	v.paths = paths.get();
	return v;
}

core::Result<std::unique_ptr<BotNav>> make_bot_nav(std::shared_ptr<const BotLevel> p_level, const sim::bots::PathService::Options &p_paths,
		const sim::NavQueryOptions &p_query) {
	if (p_level == nullptr || p_level->nav == nullptr) {
		return core::make_error("bot nav: no bot level");
	}
	auto out = std::make_unique<BotNav>();
	out->level = std::move(p_level);
	core::Result<std::unique_ptr<sim::NavQuery>> query = sim::NavQuery::create(out->level->nav, p_query);
	if (!query) {
		return core::error_at("bot nav", query.error());
	}
	out->query = std::move(*query);
	out->paths = std::make_unique<sim::bots::PathService>(*out->query, p_paths);
	for (size_t c = 0; c < kHullClasses; ++c) {
		if (out->level->vehicle_navs[c] == nullptr) {
			continue;
		}
		core::Result<std::unique_ptr<sim::NavQuery>> vehicle =
				sim::NavQuery::create(out->level->vehicle_navs[c], p_query);
		if (!vehicle) {
			return core::error_at("bot nav: vehicle", vehicle.error());
		}
		out->vehicle_queries[c] = std::move(*vehicle);
		out->vehicle_paths[c] = std::make_unique<sim::bots::PathService>(*out->vehicle_queries[c], p_paths);
	}
	return out;
}

}
