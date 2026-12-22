#include <doctest/doctest.h>

#include "bf3/core/gameplay/logic_types.h"
#include "bf3/core/gameplay/logic_world.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/placed_effects.h"
#include "bf3/core/level/world.h"
#include "bf3/host/message_entity_feed.h"
#include "bf3/host/ui_flow_session.h"
#include "bf3/sim/logic/conquest_data.h"
#include "bf3/sim/logic/under_fire.h"
#include "test_support.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace bf3;
namespace lvl = bf3::core::level;
namespace gp = bf3::core::gameplay;

namespace {

constexpr uint64_t kRadioTowerCollapse = 0x4b645d9fca970719ull;
constexpr const char *kTowerRuinSequence = "e35fb039";
constexpr const char *kTowerRuinEffect = "fx_spvalley_radiotowerimpact_l";

struct Opened {
	std::unique_ptr<lvl::LoadedLevel> level;
	std::unique_ptr<lvl::World> world;
	std::unique_ptr<host::UiFlowSession> session;
	host::UiGameState state;
};

std::optional<Opened> open(const char *p_level, const char *p_mode) {
	bf3::test::Mounted *mount = bf3::test::shared_mount_or_skip();
	if (mount == nullptr) {
		return std::nullopt;
	}
	Opened o;
	core::Result<std::unique_ptr<lvl::LoadedLevel>> loaded = lvl::load_level(mount->install, p_level, p_mode);
	REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
	o.level = std::move(*loaded);
	core::Result<std::unique_ptr<lvl::World>> world = lvl::World::traverse(*o.level);
	REQUIRE(world.ok());
	o.world = std::move(*world);
	host::UiFlowSessionOptions options;
	options.initialize_screens = false;
	core::Result<std::unique_ptr<host::UiFlowSession>> session = host::UiFlowSession::create(*o.level, options);
	REQUIRE_MESSAGE(session.ok(), (session.ok() ? std::string() : session.error().message));
	o.session = std::move(*session);
	o.state.joined = true;
	o.state.phase = net::MatchPhase::InRound;
	return o;
}

}

TEST_SUITE("logic-effects") {
	TEST_CASE("logic effects: Caspian's radio tower collapse starts its 14 placed effects on the client") {
		std::optional<Opened> o = open("MP_007", "ConquestLarge0");
		if (!o) {
			return;
		}
		const gp::LogicGraph &graph = o->session->runtime().graph();
		std::vector<uint32_t> targets;
		for (const gp::LogicEdge &e : graph.networked_edges()) {
			if (e.connection == kRadioTowerCollapse && e.target != gp::kNoLogicIndex) {
				targets.push_back(e.target);
			}
		}
		REQUIRE(targets.size() == 1);
		CHECK(graph.nodes()[targets[0]].type == gp::LogicTypeId::Sequence);

		core::Result<std::vector<lvl::PlacedEffect>> placed = lvl::read_placed_effects(*o->world);
		REQUIRE(placed.ok());
		std::map<uint32_t, size_t> placement_of;
		size_t bound = 0, waiting = 0;
		for (size_t i = 0; i < placed->size(); ++i) {
			const std::optional<uint32_t> node =
					sim::logic::placed_logic_node(graph, *o->world, (*placed)[i].object, gp::LogicTypeId::Effect);
			if (node) {
				placement_of[*node] = i;
				++bound;
			}
			waiting += (*placed)[i].auto_start ? 0 : 1;
		}

		const uint64_t cursor = o->session->effect_feed().end();
		sim::logic::LogicNetworkedEvent ev;
		ev.connection = kRadioTowerCollapse;
		o->session->receive_networked(std::span<const sim::logic::LogicNetworkedEvent>(&ev, 1));
		const sim::Tick first = o->session->runtime().tick();
		for (int t = 0; t < 31 * 60; ++t) {
			REQUIRE(o->session->update(o->state).ok());
		}
		std::set<uint32_t> started;
		std::vector<double> at;
		size_t unplaced = 0;
		for (const host::LogicEffectEvent &e : o->session->effect_feed().since(cursor)) {
			if (!e.start) {
				continue;
			}
			started.insert(e.node);
			at.push_back(double(e.tick - first) / double(sim::kSimHz));
			unplaced += placement_of.count(e.node) == 0 ? 1 : 0;
		}
		std::sort(at.begin(), at.end());
		std::printf(
				"logic.effects MP_007: %zu placed effects, %zu wait for logic, %zu bound to client logic nodes; the "
				"radio tower's networked Start reached %zu effect nodes, %zu Starts from %.2f s to %.2f s, %zu "
				"without a placement\n",
				placed->size(), waiting, bound, started.size(), at.size(), at.empty() ? 0.0 : at.front(),
				at.empty() ? 0.0 : at.back(), unplaced);
		CHECK(placed->size() == 338);
		CHECK(bound == placed->size());
		CHECK(placement_of.size() == bound);
		CHECK(started.size() == 14);
		CHECK(unplaced == 0);
		for (const uint32_t n : started) {
			CHECK_FALSE((*placed)[placement_of[n]].auto_start);
		}
		CHECK(o->session->errors().empty());
	}

	TEST_CASE("logic effects: Caspian's 99 waiting placed effects by what starts them, and every server-started one "
			  "starts") {
		std::optional<Opened> o = open("MP_007", "ConquestLarge0");
		if (!o) {
			return;
		}
		const gp::LogicGraph &graph = o->session->runtime().graph();
		std::map<uint32_t, std::vector<const gp::LogicEdge *>> into;
		for (const std::span<const gp::LogicEdge> list : { graph.event_edges(), graph.networked_edges() }) {
			for (const gp::LogicEdge &e : list) {
				if (e.target != gp::kNoLogicIndex) {
					into[e.target].push_back(&e);
				}
			}
		}
		core::Result<std::vector<lvl::PlacedEffect>> placed = lvl::read_placed_effects(*o->world);
		REQUIRE(placed.ok());
		core::Result<sim::logic::LogicGhostLayout> layout = sim::logic::LogicGhostLayout::of(graph);
		REQUIRE(layout.ok());
		const std::set<uint32_t> ghosted(layout->sequences.begin(), layout->sequences.end());
		std::set<uint32_t> entered;
		for (const gp::LogicEntry &en : graph.entries()) {
			entered.insert(en.target);
		}
		enum Driver { kServer, kUnderFire, kDestruction, kGhost, kEntry, kNone, kDeadEnd, kDrivers };
		const char *const names[kDrivers] = { "a server event", "an UnderFireTrigger", "a BreakableModel",
			"a sequence the server starts through the ghost", "a prefab input nothing on the client feeds",
			"no connection", "logic nothing starts" };
		size_t counts[kDrivers] = {};
		std::set<uint64_t> server_events;
		std::map<uint32_t, Driver> driver_of;
		for (const lvl::PlacedEffect &e : *placed) {
			if (e.auto_start) {
				continue;
			}
			const std::optional<uint32_t> node =
					sim::logic::placed_logic_node(graph, *o->world, e.object, gp::LogicTypeId::Effect);
			REQUIRE(node.has_value());
			std::set<uint32_t> seen;
			std::vector<uint32_t> open_nodes{ *node };
			bool server = false, under_fire = false, destruction = false, ghost = false, entry = false, any = false;
			std::set<uint64_t> connections;
			while (!open_nodes.empty() && seen.size() < 4096) {
				const uint32_t n = open_nodes.back();
				open_nodes.pop_back();
				if (!seen.insert(n).second) {
					continue;
				}
				const gp::LogicTypeId t = graph.nodes()[n].type;
				under_fire = under_fire || t == gp::LogicTypeId::UnderFireTrigger;
				destruction = destruction || t == gp::LogicTypeId::BreakableModel;
				ghost = ghost || ghosted.count(n) != 0;
				entry = entry || entered.count(n) != 0;
				for (const gp::LogicEdge *edge : into[n]) {
					any = true;
					if (edge->source == gp::kNoLogicIndex) {
						server = true;
						connections.insert(edge->connection);
					} else {
						open_nodes.push_back(edge->source);
					}
				}
			}
			const Driver d = server ? kServer
					: under_fire	? kUnderFire
					: destruction	? kDestruction
					: ghost			? kGhost
					: entry			? kEntry
					: !any			? kNone
									: kDeadEnd;
			++counts[d];
			driver_of[*node] = d;
			if (d == kServer) {
				server_events.insert(connections.begin(), connections.end());
			}
		}
		std::string line = "logic.effects MP_007 waiting placed effects started by:";
		size_t total = 0;
		for (size_t d = 0; d < kDrivers; ++d) {
			line += std::string(" ") + names[d] + " " + std::to_string(counts[d]) + ";";
			total += counts[d];
		}
		const uint64_t cursor = o->session->effect_feed().end();
		std::vector<sim::logic::LogicNetworkedEvent> events;
		for (const uint64_t c : server_events) {
			sim::logic::LogicNetworkedEvent ev;
			ev.connection = c;
			events.push_back(ev);
		}
		o->session->receive_networked(events);
		for (int t = 0; t < 60 * 60; ++t) {
			REQUIRE(o->session->update(o->state).ok());
		}
		std::set<uint32_t> started;
		for (const host::LogicEffectEvent &e : o->session->effect_feed().since(cursor)) {
			if (e.start && driver_of.count(e.node) != 0 && driver_of[e.node] == kServer) {
				started.insert(e.node);
			}
		}
		std::printf("%s %zu server events delivered start %zu of them\n", line.c_str(), server_events.size(),
				started.size());
		CHECK(total == 99);
		CHECK(counts[kServer] == 22);
		CHECK(counts[kUnderFire] == 10);
		CHECK(counts[kDestruction] == 40);
		CHECK(counts[kGhost] == 6);
		CHECK(counts[kEntry] == 3);
		CHECK(counts[kNone] == 4);
		CHECK(counts[kDeadEnd] == 14);
		CHECK(started.size() == counts[kServer]);
		CHECK(o->session->errors().empty());
	}

	TEST_CASE("logic effects: a server-started sequence the client saw start runs its OnStarted, so the radio tower "
			  "ruin's 6 effects start; a late joiner's first ghost starts none") {
		const auto run = [](bool p_live) -> size_t {
			std::optional<Opened> o = open("MP_007", "ConquestLarge0");
			if (!o) {
				return 0;
			}
			const gp::LogicGraph &graph = o->session->runtime().graph();
			std::optional<uint32_t> ruin;
			for (const uint32_t n : graph.nodes_of_type(gp::LogicTypeId::Sequence)) {
				if (graph.nodes()[n].guid.to_string().starts_with(kTowerRuinSequence)) {
					ruin = n;
				}
			}
			REQUIRE(ruin.has_value());
			core::Result<sim::logic::LogicGhostLayout> layout = sim::logic::LogicGhostLayout::of(graph);
			REQUIRE(layout.ok());
			const auto at = std::find(layout->sequences.begin(), layout->sequences.end(), *ruin);
			REQUIRE(at != layout->sequences.end());
			const size_t index = size_t(at - layout->sequences.begin());
			REQUIRE(o->session->update(o->state).ok());
			if (p_live) {
				REQUIRE(o->session->apply_ghost(o->session->runtime().ghost()).ok());
				REQUIRE(o->session->update(o->state).ok());
			}
			const uint64_t cursor = o->session->effect_feed().end();
			sim::logic::LogicGhost started = o->session->runtime().ghost();
			started.sequence_start[index] = started.tick;
			REQUIRE(o->session->apply_ghost(started).ok());
			for (int t = 0; t < 45 * 60; ++t) {
				REQUIRE(o->session->update(o->state).ok());
			}
			core::Result<std::vector<lvl::PlacedEffect>> placed = lvl::read_placed_effects(*o->world);
			REQUIRE(placed.ok());
			std::set<uint32_t> ruin_effects;
			for (const lvl::PlacedEffect &e : *placed) {
				if (e.blueprint.ends_with(kTowerRuinEffect)) {
					const std::optional<uint32_t> node =
							sim::logic::placed_logic_node(graph, *o->world, e.object, gp::LogicTypeId::Effect);
					REQUIRE(node.has_value());
					ruin_effects.insert(*node);
				}
			}
			CHECK(ruin_effects.size() == 6);
			std::set<uint32_t> fired;
			for (const host::LogicEffectEvent &e : o->session->effect_feed().since(cursor)) {
				if (e.start && ruin_effects.count(e.node) != 0) {
					fired.insert(e.node);
				}
			}
			CHECK(o->session->errors().empty());
			return fired.size();
		};
		if (bf3::test::shared_mount_or_skip() == nullptr) {
			return;
		}
		const size_t live = run(true);
		const size_t late = run(false);
		std::printf("logic.effects MP_007: the tower ruin sequence started by the server: %zu of 6 effects start on a "
					"client that saw it start, %zu on a late joiner\n",
				live, late);
		CHECK(live == 6);
		CHECK(late == 0);
	}
	TEST_CASE(
			"logic effects: a hit inside an UnderFireTrigger's Radius fires it on the server, and its networked "
			"Start starts the 10 placed effects behind it on the client; its own Delays disable it for 25 s and re-arm "
			"it; a hit outside starts none") {
		std::optional<Opened> o = open("MP_007", "ConquestLarge0");
		if (!o) {
			return;
		}
		gp::LogicGraphOptions go;
		go.mode = o->level->mode;
		go.side = gp::LogicSide::Server;
		gp::LogicWorldOptions wo;
		wo.mode = go.mode;
		wo.expand_root_objects = true;
		core::Result<gp::LogicWorld> world = gp::LogicWorld::build(o->level->db(), o->level->root(), wo);
		REQUIRE(world.ok());
		core::Result<gp::LogicGraph> built = gp::build_logic_graph(*world, go);
		REQUIRE(built.ok());
		auto server_graph = std::make_shared<const gp::LogicGraph>(std::move(*built));
		core::Result<std::shared_ptr<const sim::logic::UnderFireParams>> params =
				sim::logic::read_under_fire_params(*server_graph, *o->world);
		REQUIRE(params.ok());
		REQUIRE_FALSE((*params)->triggers.empty());
		for (const std::string &n : (*params)->notes) {
			MESSAGE(n);
		}

		const gp::LogicGraph &client = o->session->runtime().graph();
		core::Result<std::vector<lvl::PlacedEffect>> placed = lvl::read_placed_effects(*o->world);
		REQUIRE(placed.ok());
		std::set<uint32_t> waiting;
		for (const lvl::PlacedEffect &e : *placed) {
			if (!e.auto_start) {
				const std::optional<uint32_t> node =
						sim::logic::placed_logic_node(client, *o->world, e.object, gp::LogicTypeId::Effect);
				REQUIRE(node.has_value());
				waiting.insert(*node);
			}
		}

		const auto shoot = [&](bool p_inside) -> std::pair<size_t, sim::logic::UnderFireStats> {
			sim::logic::LogicRuntimeOptions ro;
			core::Result<sim::logic::LogicRuntime> rt = sim::logic::LogicRuntime::create(server_graph, ro);
			REQUIRE(rt.ok());
			sim::logic::UnderFireNatives natives(*params);
			rt->set_native_sink(&natives);
			REQUIRE(rt->start().ok());
			std::vector<sim::logic::LogicNetworkedEvent> sent;
			for (int t = 0; t < 28 * 60; ++t) {
				REQUIRE(rt->begin_step().ok());
				std::vector<core::Vec3> points;
				if (t == 30 || t == 31 || t == 4 * 60 || t == 27 * 60) {
					for (const sim::logic::UnderFireTriggerData &d : (*params)->triggers) {
						REQUIRE(d.volume.has_value());
						core::Vec3 p = d.volume->centre();
						const float along = p_inside ? d.radius * 0.5f : d.volume->half[1] + d.radius * 1.5f;
						p = core::vec::add(p, core::vec::scale(d.volume->axes[1], along));
						REQUIRE((d.distance(p) <= d.radius) == p_inside);
						points.push_back(p);
					}
				}
				REQUIRE(natives.impacts(rt->tick(), points, *rt).ok());
				REQUIRE(rt->end_step().ok());
				for (const sim::logic::LogicNetworkedEvent &e : rt->networked()) {
					sent.push_back(e);
				}
			}
			const uint64_t cursor = o->session->effect_feed().end();
			o->session->receive_networked(sent);
			for (int t = 0; t < 30 * 60; ++t) {
				REQUIRE(o->session->update(o->state).ok());
			}
			std::set<uint32_t> started;
			for (const host::LogicEffectEvent &e : o->session->effect_feed().since(cursor)) {
				if (e.start && waiting.count(e.node) != 0) {
					started.insert(e.node);
				}
			}
			return { started.size(), natives.stats() };
		};
		const auto [outside, out_stats] = shoot(false);
		const auto [inside, in_stats] = shoot(true);
		std::printf("logic.effects MP_007: %zu UnderFireTriggers (radius %.1f, cool down %.1f s, run once %d); hits "
					"inside: fired %llu, %llu inside, %llu cooling, %llu disabled, %llu spent, %zu waiting effects "
					"started; hits outside: fired "
					"%llu, %zu started\n",
				(*params)->triggers.size(), double((*params)->triggers[0].radius),
				double((*params)->triggers[0].cool_down_s), int((*params)->triggers[0].run_once),
				(unsigned long long)in_stats.fired, (unsigned long long)in_stats.inside,
				(unsigned long long)in_stats.cooling, (unsigned long long)in_stats.disabled,
				(unsigned long long)in_stats.spent, inside, (unsigned long long)out_stats.fired, outside);
		CHECK(outside == 0);
		CHECK(out_stats.fired == 0);
		const std::span<const gp::LogicEdge> edges = server_graph->event_edges();
		size_t with_enable = 0, rearmed = 0, repeating = 0;
		for (const sim::logic::UnderFireTriggerData &d : (*params)->triggers) {
			const auto into = [&](uint32_t p_from, int32_t p_from_port, uint32_t p_to, int32_t p_to_port) {
				return std::any_of(edges.begin(), edges.end(), [&](const gp::LogicEdge &e) {
					return e.source == p_from && e.source_port == p_from_port && e.target == p_to &&
							e.target_port == p_to_port;
				});
			};
			bool enable = false, own = false;
			for (const gp::LogicEdge &e : edges) {
				if (e.target == d.node && e.target_port == gp::logic_port::kEnable) {
					enable = true;
					own = own || into(d.node, sim::logic::kUnderFireOut, e.source, gp::logic_port::kIn);
				}
			}
			with_enable += enable ? 1 : 0;
			rearmed += own ? 1 : 0;
			repeating += d.run_once ? 0 : 1;
		}
		std::printf("logic.effects MP_007: %zu of the triggers have an Enable input in the data, %zu of them from a "
					"Delay their own output starts; %zu are not RunOnce\n",
				with_enable, rearmed, repeating);
		CHECK(with_enable == 10);
		CHECK(rearmed == 9);
		CHECK(repeating == 1);
		CHECK(in_stats.fired == (*params)->triggers.size() + rearmed);
		CHECK(in_stats.cooling == repeating);
		CHECK(in_stats.spent == (*params)->triggers.size() - repeating + 2 * ((*params)->triggers.size() - rearmed));
		CHECK(inside == 10);
		CHECK(o->session->errors().empty());
	}
	TEST_CASE("logic lights: Caspian's showroom spot gets its Disable from the client logic 0.3 s after the start") {
		std::optional<Opened> o = open("MP_007", "ConquestLarge0");
		if (!o) {
			return;
		}
		const gp::LogicGraph &graph = o->session->runtime().graph();
		std::optional<uint32_t> spot;
		size_t lights = 0, bound = 0;
		for (uint32_t at = 0; at < o->world->objects.size(); ++at) {
			const lvl::PlacedObject &object = o->world->objects[at];
			if (object.kind != lvl::ObjectKind::Light) {
				continue;
			}
			++lights;
			const bool is_spot = object.entity.is_a("SpotLightEntityData");
			const std::optional<uint32_t> node = sim::logic::placed_logic_node(
					graph, *o->world, at, is_spot ? gp::LogicTypeId::SpotLight : gp::LogicTypeId::PointLight);
			bound += node ? 1 : 0;
			if (is_spot) {
				spot = node;
			}
		}
		REQUIRE(spot.has_value());
		const uint64_t cursor = o->session->light_feed().end();
		const sim::Tick first = o->session->runtime().tick();
		for (int t = 0; t < 2 * int(sim::kSimHz); ++t) {
			REQUIRE(o->session->update(o->state).ok());
		}
		std::vector<std::pair<bool, double>> switches;
		for (const host::LogicEffectEvent &e : o->session->light_feed().since(cursor)) {
			if (e.node == *spot) {
				switches.emplace_back(e.start, double(e.tick - first) / double(sim::kSimHz));
			}
		}
		std::printf(
				"logic.lights MP_007: %zu placed lights, %zu bound to client logic nodes; the showroom spot got %zu "
				"switches, the first %s at %.3f s\n",
				lights, bound, switches.size(), switches.empty() ? "-" : (switches[0].first ? "Enable" : "Disable"),
				switches.empty() ? 0.0 : switches[0].second);
		CHECK(lights == 62);
		CHECK(bound == lights);
		// SOURCE: notes R17-FX-lights TV1 and its checker: a Delay of 0.3 s fires the CompareFloat, whose A (the
		// showroom proximity, 0 away from it) is under B 0.5, so the spot is disabled.
		REQUIRE(switches.size() == 1);
		CHECK_FALSE(switches[0].first);
		CHECK(switches[0].second == doctest::Approx(0.3).epsilon(2.0 / sim::kSimHz));
		CHECK(o->session->errors().empty());
	}

	TEST_CASE("logic effects: MP_007 Conquest's client logic carries 37 MessageEntityData, 36 networked TeamFilter "
			  "triggers and 1 Delay trigger; a SendMessage shows its SID on the Game row and expires after DisplayTime") {
		std::optional<Opened> o = open("MP_007", "ConquestLarge0");
		if (!o) {
			return;
		}
		const gp::LogicGraph &graph = o->session->runtime().graph();
		const host::MessageEntityFeed &feed = o->session->message_entities();
		REQUIRE(feed.entities().size() == 37);
		size_t networked_in = 0, matching = 0, delay_out = 0;
		uint32_t chosen = gp::kNoLogicIndex;
		uint64_t chosen_connection = 0;
		std::string chosen_sid;
		for (const host::MessageEntityDef &d : feed.entities()) {
			CHECK_FALSE(d.message_sid.empty());
			CHECK(d.type == host::UiMessageEntityType::Message);
			CHECK(d.enabled);
			CHECK(d.entry_input_action == "EIAUndefined");
			CHECK(d.additional_messages.empty());
			CHECK(d.display_time > 0.0f);
		}
		for (const gp::LogicEdge &e : graph.networked_edges()) {
			if (e.target >= graph.nodes().size() || graph.nodes()[e.target].type != gp::LogicTypeId::Message ||
					e.target_port != host::kMessageEntitySendPort) {
				continue;
			}
			++networked_in;
			CHECK(e.source == gp::kNoLogicIndex);
			const int32_t match_port = gp::logic_port_id("OnTriggeredByMatchingTeam");
			const int32_t out_port = gp::logic_port_id("Out");
			if (e.source_port == match_port) {
				++matching;
			} else if (e.source_port == out_port) {
				++delay_out;
			}
			const host::MessageEntityDef *def = feed.entity(e.target);
			REQUIRE(def != nullptr);
			if (chosen == gp::kNoLogicIndex && def->display_time == 30.0f && e.source_port == match_port &&
					def->message_sid == "ID_H_MES_UI_CONQUEST_SCREENS_YOU_LOST") {
				chosen = e.target;
				chosen_connection = e.connection;
				chosen_sid = def->message_sid;
			}
		}
		CHECK(networked_in == 37);
		CHECK(matching == 36);
		CHECK(delay_out == 1);
		REQUIRE(chosen != gp::kNoLogicIndex);
		CHECK(chosen_sid == "ID_H_MES_UI_CONQUEST_SCREENS_YOU_LOST");

		const uint64_t cursor = feed.end();
		sim::logic::LogicNetworkedEvent ev;
		ev.connection = chosen_connection;
		o->session->receive_networked(std::span<const sim::logic::LogicNetworkedEvent>(&ev, 1));
		int created_at = -1, expired_at = -1;
		for (int t = 0; t < 2000 && expired_at < 0; ++t) {
			REQUIRE(o->session->update(o->state).ok());
			const host::MessageEntityFeed &f = o->session->message_entities();
			if (created_at < 0 && !f.active().empty()) {
				created_at = t;
			}
			if (created_at >= 0 && f.stats().expired > 0) {
				expired_at = t;
			}
		}
		REQUIRE(created_at >= 0);
		REQUIRE(expired_at >= 0);
		// WHY: 30.0f less 1800 float steps of 1/60 f still rounds above 0, so the record expires on step 1801.
		CHECK(expired_at - created_at == 1801);
		const std::span<const host::MessageEntityRecord> rows = o->session->message_entities().since(cursor);
		REQUIRE(rows.size() == 1);
		CHECK(rows[0].node == chosen);
		CHECK(rows[0].sid == chosen_sid);
		CHECK(rows[0].source == core::ui::HudMessageSource::Game);
		CHECK(rows[0].display_s == doctest::Approx(30.0f));
		CHECK(o->session->message_entities().active().empty());
		CHECK(o->session->errors().empty());
		std::printf("logic.messages MP_007 ConquestLarge0: %zu MessageEntityData, %zu networked SendMessage inputs (%zu "
					"OnTriggeredByMatchingTeam, %zu Out); '%s' shown at %d, Game row, 30 s -> expired at tick delta %d\n",
				feed.entities().size(), networked_in, matching, delay_out, chosen_sid.c_str(), created_at,
				expired_at - created_at);
	}

	TEST_CASE("logic effects: the client logic of MP_011 RushLarge0 carries 80 MessageEntityData and 56 networked "
			  "TeamFilter.OnTriggerOnlyForSpecifiedTeam triggers") {
		bf3::test::Mounted *mount = bf3::test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		core::Result<std::unique_ptr<lvl::LoadedLevel>> loaded = lvl::load_level(mount->install, "MP_011", "RushLarge0");
		REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
		core::Result<host::ClientLogicWorld> logic = host::build_client_logic(**loaded);
		REQUIRE_MESSAGE(logic.ok(), (logic.ok() ? std::string() : logic.error().message));
		const host::MessageEntityFeed feed = host::MessageEntityFeed::bind(loaded->get()->db(), *logic->graph);
		CHECK(feed.entities().size() == 80);
		CHECK(feed.stats().nodes == 80);
		CHECK(feed.stats().enabled_nodes == 56);
		CHECK(feed.stats().unknown_types == 0);
		size_t networked_in = 0, specified = 0, empty_sid = 0, tooltip = 0;
		for (const host::MessageEntityDef &d : feed.entities()) {
			empty_sid += d.message_sid.empty() ? 1 : 0;
			tooltip += d.type == host::UiMessageEntityType::Tooltip ? 1 : 0;
			CHECK(d.type == host::UiMessageEntityType::Tooltip);
			if (d.enabled) {
				CHECK(d.display_time > 0.0f);
			}
		}
		CHECK(tooltip == 80);
		for (const gp::LogicEdge &e : logic->graph->networked_edges()) {
			if (e.target >= logic->graph->nodes().size() ||
					logic->graph->nodes()[e.target].type != gp::LogicTypeId::Message ||
					e.target_port != host::kMessageEntitySendPort) {
				continue;
			}
			++networked_in;
			if (e.source_port == gp::logic_port_id("OnTriggerOnlyForSpecifiedTeam")) {
				++specified;
			}
		}
		CHECK(empty_sid == 0);
		CHECK(networked_in == 56);
		CHECK(specified == 56);
		std::printf("logic.messages MP_011 RushLarge0: %zu MessageEntityData (%zu Tooltip, %zu enabled), %zu networked "
					"SendMessage inputs, %zu OnTriggerOnlyForSpecifiedTeam\n",
				feed.entities().size(), tooltip, feed.stats().enabled_nodes, networked_in, specified);
	}
}
