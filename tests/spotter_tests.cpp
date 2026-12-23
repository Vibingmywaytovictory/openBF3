#include "bf3/host/client_session.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/spotter.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/commo.h"
#include "bf3/sim/spotting.h"
#include "bf3/sim/static_world.h"
#include "server_spotting.h"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace bf3;
namespace sp = bf3::sim::spotting;
namespace cm = bf3::sim::commo;

sp::SpotterDef retail() {
	sp::SpotterDef d;
	d.fov_deg = 4.0f;
	d.team_order_fov_deg = 15.0f;
	d.distance = 1200.0f;
	d.passive_interval = 1.0f;
	d.passive_required = 1.0f;
	d.cooldown_history_time = 3.0f;
	d.cooldown_allowed = 3;
	d.order_heal_percent = 60.0f;
	d.order_need_ammo_percent = 50.0f;
	d.order_repair_percent = 75.0f;
	d.pickup_order_distance = 50.0f;
	d.ammo_order_distance = 30.0f;
	d.repair_order_distance = 50.0f;
	return d;
}

core::gameplay::SoldierDef soldier() {
	core::gameplay::SoldierDef d;
	d.radius = 0.35f;
	for (const auto &[pose, height] : { std::pair{ core::gameplay::SoldierPose::Stand, 1.8f },
				 std::pair{ core::gameplay::SoldierPose::Crouch, 1.15f },
				 std::pair{ core::gameplay::SoldierPose::Prone, 0.3f } }) {
		core::gameplay::PoseDef p;
		p.pose = pose;
		p.height = height;
		d.poses.push_back(p);
	}
	return d;
}

host::SpotSubject subject(uint8_t p_slot, uint8_t p_team, float p_x, float p_z, sim::Pose p_pose = sim::Pose::Stand) {
	host::SpotSubject s;
	s.slot = p_slot;
	s.team = p_team;
	REQUIRE(host::place_spot_body(s, soldier(), p_pose, { p_x, 0.1f, p_z }));
	s.party.position = s.centre;
	s.party.health = 100.0f;
	s.party.max_health = 100.0f;
	return s;
}

sp::SpottingDef server_def() {
	sp::SpottingDef def;
	def.spotter_present = true;
	def.target_present = true;
	def.spotter = retail();
	def.target.active_time = 7.0f;
	def.target.passive_time = 1.5f;
	return def;
}

std::unique_ptr<sim::CollisionWorld> wall_world() {
	const sim::Vec3 a{ -3.0f, 0.0f, 20.0f };
	const sim::Vec3 b{ 3.0f, 0.0f, 20.0f };
	const sim::Vec3 c{ 3.0f, 4.0f, 20.0f };
	const sim::Vec3 d{ -3.0f, 4.0f, 20.0f };
	std::vector<sim::StaticTriangle> t(4);
	t[0].v = { a, b, c };
	t[1].v = { a, c, d };
	t[2].v = { a, c, b };
	t[3].v = { a, d, c };
	core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes =
			sim::build_static_world(std::span<const sim::StaticTriangle>(t));
	REQUIRE(shapes.ok());
	core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(*shapes);
	REQUIRE(world.ok());
	return std::move(*world);
}

host::SpotterInput input(const std::vector<host::SpotSubject> &p_subjects, double p_clock, bool p_pressed) {
	host::SpotterInput in;
	in.clock = p_clock;
	in.dt = 1.0f / 60.0f;
	in.pressed = p_pressed;
	in.own_slot = 0;
	in.own_team = 1;
	in.eye = { 0.0f, 1.0f, 0.0f };
	in.view = { 0.0f, 0.0f, 1.0f };
	in.me.position = in.eye;
	in.me.health = 100.0f;
	in.me.max_health = 100.0f;
	in.subjects = p_subjects;
	return in;
}

}

TEST_SUITE("spotting-unit") {
	TEST_CASE("spotter: a spot body is the soldier's PhysicalRadius capsule over the current pose's height") {
		const host::SpotSubject stand = subject(3, 2, 0.0f, 40.0f);
		CHECK(stand.body.radius == 0.35f);
		CHECK(stand.body.a[1] == doctest::Approx(0.45f));
		CHECK(stand.body.b[1] == doctest::Approx(1.55f));
		CHECK(stand.centre[1] == doctest::Approx(1.0f));
		const host::SpotSubject crouch = subject(3, 2, 0.0f, 40.0f, sim::Pose::Crouch);
		CHECK(crouch.body.b[1] == doctest::Approx(0.9f));
		CHECK(crouch.centre[1] == doctest::Approx(0.675f));
		const host::SpotSubject prone = subject(3, 2, 0.0f, 40.0f, sim::Pose::Prone);
		CHECK(prone.body.a[1] == doctest::Approx(0.45f));
		CHECK(prone.body.b[1] == doctest::Approx(0.45f));
		CHECK(prone.centre[1] == doctest::Approx(0.45f));
		const std::vector<host::SpotSubject> lying{ prone };
		CHECK(host::spot_ray_hits({ -5.0f, 0.5f, 40.0f }, { 5.0f, 0.5f, 40.0f }, lying, 0, nullptr).size() == 1u);
		CHECK(host::spot_ray_hits({ -5.0f, 0.9f, 40.0f }, { 5.0f, 0.9f, 40.0f }, lying, 0, nullptr).empty());
		CHECK(host::spot_ray_hits({ -5.0f, 0.9f, 40.0f }, { 5.0f, 0.9f, 40.0f },
					  std::vector<host::SpotSubject>{ crouch }, 0, nullptr)
						.size() == 1u);
		host::SpotSubject none;
		core::gameplay::SoldierDef no_poses;
		no_poses.radius = 0.35f;
		CHECK_FALSE(host::place_spot_body(none, no_poses, sim::Pose::Stand, {}));
	}

	TEST_CASE("spotter: a press spots the enemy the crosshair ray meets first, a teammate in front is skipped") {
		const std::vector<host::SpotSubject> subjects{ subject(0, 1, 0.0f, 0.0f), subject(2, 1, 0.0f, 10.0f),
			subject(3, 2, 0.0f, 40.0f), subject(4, 2, 30.0f, 40.0f) };
		host::Spotter s(retail());
		const host::SpotterOutput out = s.update(input(subjects, 0.0, true));
		REQUIRE(out.spot.has_value());
		CHECK(out.spot->type == uint8_t(sp::SpotType::Active));
		CHECK(out.spot->targets == std::vector<uint8_t>{ 3 });
		CHECK_FALSE(out.refused);
		CHECK_FALSE(out.order.has_value());
	}

	TEST_CASE("spotter: presses beyond CoolDownAllowedSpotsWithinHistory inside CoolDownHistoryTime are refused") {
		const std::vector<host::SpotSubject> subjects{ subject(3, 2, 0.0f, 40.0f) };
		host::Spotter s(retail());
		for (int i = 0; i < 3; ++i) {
			CHECK(s.update(input(subjects, 0.5 * i, true)).spot.has_value());
		}
		const host::SpotterOutput refused = s.update(input(subjects, 1.6, true));
		CHECK(refused.refused);
		CHECK_FALSE(refused.spot.has_value());
		CHECK(s.update(input(subjects, 4.7, true)).spot.has_value());
	}

	TEST_CASE("spotter: the passive scan sends a Passive spot two updates after the scan at the retail 1 s / 1 s") {
		const std::vector<host::SpotSubject> subjects{ subject(3, 2, 0.0f, 40.0f) };
		host::Spotter s(retail());
		const host::SpotterOutput scan = s.update(input(subjects, 0.0, false));
		CHECK(scan.scanned);
		CHECK_FALSE(scan.spot.has_value());
		const host::SpotterOutput sent = s.update(input(subjects, 1.0 / 60.0, false));
		REQUIRE(sent.spot.has_value());
		CHECK(sent.spot->type == uint8_t(sp::SpotType::Passive));
		CHECK(sent.spot->targets == std::vector<uint8_t>{ 3 });
		CHECK_FALSE(s.update(input(subjects, 2.0 / 60.0, false)).spot.has_value());
	}

	TEST_CASE("spotter: the press also gives the teammate nearest the crosshair inside TeamOrderFov the contextual "
			  "order") {
		std::vector<host::SpotSubject> subjects{ subject(5, 1, 2.0f, 20.0f), subject(6, 1, 0.5f, 20.0f) };
		subjects[1].party.supplies.heals = true;
		subjects[0].party.supplies.heals = true;
		host::Spotter s(retail());
		host::SpotterInput in = input(subjects, 0.0, true);
		in.me.health = 40.0f;
		const host::SpotterOutput out = s.update(in);
		REQUIRE(out.order.has_value());
		CHECK(out.order->order == cm::OrderType::RequestHeal);
		CHECK(out.order->target == 6);
		CHECK(host::order_teammate(retail(), in) == std::optional<uint8_t>(6));
		in.view = { 1.0f, 0.0f, 0.0f };
		CHECK_FALSE(host::order_teammate(retail(), in).has_value());
	}
}

TEST_SUITE("spotting-unit") {
	TEST_CASE("spotter: an entry's own SpottingComponentData makes its spotter: the M1A2 commander's 5 deg cone "
			  "passively "
			  "spots an enemy the soldier's 4 deg cone misses, after its 2 s (notes R2-E1 E, R12-U-seat A1)") {
		std::vector<std::pair<std::string, double>> scalars{ { "SpottingFov", 5.0 }, { "TeamOrderFov", 15.0 },
			{ "SpottingDistance", 1200.0 }, { "PassiveSpottingTimeInterval", 1.0 },
			{ "TimeRequiredToPassiveSpot", 2.0 }, { "CoolDownHistoryTime", 3.0 },
			{ "CoolDownAllowedSpotsWithinHistory", 3.0 }, { "OnlyAllowedToHaveOneSpottedPlayer", 0.0 },
			{ "OrderNeedAmmoPercentage", 50.0 }, { "OrderHealPercentage", 60.0 }, { "OrderRepairPercentage", 75.0 },
			{ "PickupOrderDistance", 50.0 }, { "HealOrderDistance", 30.0 }, { "AmmoOrderDistance", 30.0 },
			{ "RepairOrderDistance", 50.0 } };
		const core::Result<sp::SpotterDef> seat = sp::make_spotter_def(scalars);
		REQUIRE(seat.ok());
		CHECK(seat->fov_deg == 5.0f);
		CHECK(seat->distance == 1200.0f);
		CHECK(seat->passive_required == 2.0f);
		CHECK(seat->passive_interval == 1.0f);
		scalars.pop_back();
		CHECK_FALSE(sp::make_spotter_def(scalars).ok());

		const float off = 400.0f * std::tan(4.5f * 3.1415927f / 180.0f);
		const std::vector<host::SpotSubject> subjects{ subject(3, 2, off, 400.0f) };
		const auto first_passive = [&](const sp::SpotterDef &p_def) -> std::optional<double> {
			host::Spotter s(p_def);
			for (int i = 0; i < 4 * 60; ++i) {
				const host::SpotterOutput out = s.update(input(subjects, i / 60.0, false));
				if (out.spot && out.spot->type == uint8_t(sp::SpotType::Passive)) {
					return i / 60.0;
				}
			}
			return std::nullopt;
		};
		const std::optional<double> soldier_spot = first_passive(retail());
		const std::optional<double> seat_spot = first_passive(*seat);
		MESSAGE("enemy 4.5 deg off at 400 m: soldier ", soldier_spot.value_or(-1.0), " s, commander seat ",
				seat_spot.value_or(-1.0), " s");
		CHECK_FALSE(soldier_spot.has_value());
		REQUIRE(seat_spot.has_value());
		const std::vector<host::SpotSubject> ahead{ subject(3, 2, 0.0f, 400.0f) };
		host::Spotter soldier_spotter(retail());
		host::Spotter seat_spotter(*seat);
		std::optional<double> soldier_ahead, seat_ahead;
		for (int i = 0; i < 4 * 60; ++i) {
			const host::SpotterOutput a = soldier_spotter.update(input(ahead, i / 60.0, false));
			const host::SpotterOutput b = seat_spotter.update(input(ahead, i / 60.0, false));
			soldier_ahead = !soldier_ahead && a.spot ? std::optional<double>(i / 60.0) : soldier_ahead;
			seat_ahead = !seat_ahead && b.spot ? std::optional<double>(i / 60.0) : seat_ahead;
		}
		MESSAGE("enemy dead ahead: soldier ", soldier_ahead.value_or(-1.0), " s, commander seat ",
				seat_ahead.value_or(-1.0), " s");
		REQUIRE(soldier_ahead.has_value());
		REQUIRE(seat_ahead.has_value());
		CHECK(*seat_ahead > *soldier_ahead);
		CHECK(*seat_spot == doctest::Approx(*seat_ahead));
	}

	TEST_CASE("spotter: bots press spot while an enemy stands in their cone and not Active, through the server's spot "
			  "rule") {
		host::ServerSpotting server;
		server.configure(8, server_def());
		const std::vector<host::SpotSubject> subjects{ subject(0, 1, 0.0f, 0.0f), subject(3, 2, 0.0f, 40.0f),
			subject(4, 2, 30.0f, 0.0f) };
		const std::vector<uint8_t> alive{ 1, 0, 0, 1, 1, 0, 0, 0 };
		const std::vector<host::BotEye> eyes{ { 0, 1, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } } };
		server.step_bots(0.0, 1.0f / 60.0f, eyes, subjects, nullptr, alive);
		CHECK(server.target(3).state == sp::SpotState::Active);
		CHECK(server.target(3).spotter == 0);
		CHECK(server.target(4).state == sp::SpotState::None);
		CHECK(server.stats().spots_applied == 1u);
		server.step_bots(1.0 / 60.0, 1.0f / 60.0f, eyes, subjects, nullptr, alive);
		CHECK(server.stats().spot_requests == 1u);

		server.queue_order(3, net::OrderRequest{ cm::OrderType::RequestHeal, 4 });
		const auto queued = server.take_queued_orders();
		REQUIRE(queued.size() == 1u);
		const std::optional<host::OrderDelivery> d = server.order(queued[0].first, queued[0].second, alive);
		REQUIRE(d.has_value());
		CHECK(d->target == 4);
		CHECK(d->notice.issuer == 3);
		CHECK(server.stored_order(4).type == cm::OrderType::RequestHeal);
		CHECK(server.stored_order(4).serial == 1u);
		CHECK_FALSE(server.order(3, net::OrderRequest{ cm::OrderType::RequestHeal, 1 }, alive).has_value());
		CHECK(server.stats().orders_refused == 1u);
	}

	TEST_CASE("spotter: a bot presses spot only on an enemy it can see, so an enemy behind a wall does not use up its "
			  "presses") {
		host::ServerSpotting server;
		server.configure(8, server_def());
		const std::unique_ptr<sim::CollisionWorld> world = wall_world();
		std::vector<host::SpotSubject> subjects{ subject(0, 1, 0.0f, 0.0f), subject(3, 2, 0.0f, 40.0f) };
		const std::vector<uint8_t> alive{ 1, 0, 0, 1, 1, 0, 0, 0 };
		const std::vector<host::BotEye> eyes{ { 0, 1, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } } };
		const float dt = 1.0f / 60.0f;
		int tick = 0;
		for (; tick < 240; ++tick) {
			server.step_bots(double(tick) * dt, dt, eyes, subjects, world.get(), alive);
		}
		CHECK(server.target(3).state == sp::SpotState::None);
		CHECK(server.stats().spots_applied == 0u);
		subjects.push_back(subject(4, 2, 0.0f, 10.0f));
		server.step_bots(double(tick) * dt, dt, eyes, subjects, world.get(), alive);
		++tick;
		CHECK(server.target(4).state == sp::SpotState::Active);
		CHECK(server.target(4).spotter == 0);
		for (; tick < 480; ++tick) {
			server.step_bots(double(tick) * dt, dt, eyes, subjects, world.get(), alive);
		}
		CHECK(server.target(3).state == sp::SpotState::None);
		CHECK(server.stats().spots_applied == 1u);
	}

	TEST_CASE("spotter: friendly M320 smoke makes the shooter's teammates in its affected list Unspottable for 4 s "
			  "(notes R16-GD-smoke B and test vectors 1-3): spots on them are refused, an Active spot ends at once, "
			  "the enemy in the list and teammates outside it keep their state, and 121 updates later they are "
			  "spottable") {
		host::ServerSpotting server;
		server.configure(8, server_def());
		const std::vector<host::SpotReached> reached{ { 1, 1 }, { 2, 1 }, { 3, 2 } };
		const std::vector<uint8_t> alive{ 1, 1, 1, 1, 1, 1, 0, 0 };
		server.spot(5, net::SpotRequest{ uint8_t(sp::SpotType::Active), { 2 } }, alive);
		REQUIRE(server.target(2).state == sp::SpotState::Active);

		host::SpotBlast smoke;
		smoke.shooter = 0;
		smoke.team = 1;
		smoke.spotting = sp::ExplosionSpotting{ true, false, 10.0f };
		server.blast(smoke, reached, alive);
		CHECK(server.target(1).state == sp::SpotState::Unspottable);
		CHECK(server.target(1).remaining == 4.0f);
		CHECK(server.target(2).state == sp::SpotState::Unspottable);
		CHECK(server.target(2).spotter == sp::kNoSpotter);
		CHECK(server.row(2).state == sp::SpotState::Unspottable);
		CHECK(server.target(3).state == sp::SpotState::None);
		CHECK(server.target(4).state == sp::SpotState::None);
		CHECK(server.stats().blast_unspots == 2u);

		server.spot(5, net::SpotRequest{ uint8_t(sp::SpotType::Active), { 1, 3 } }, alive);
		CHECK(server.target(1).state == sp::SpotState::Unspottable);
		CHECK(server.target(3).state == sp::SpotState::Active);
		server.radar(1, 5, alive);
		CHECK(server.target(1).state == sp::SpotState::Unspottable);

		uint32_t updates = 0;
		while (server.target(1).state == sp::SpotState::Unspottable && updates < 1000) {
			server.step(1.0f / 30.0f, alive);
			++updates;
		}
		CHECK(updates >= 120u);
		CHECK(updates <= 122u);
		CHECK(server.target(1).state == sp::SpotState::None);
		server.spot(5, net::SpotRequest{ uint8_t(sp::SpotType::Active), { 1 } }, alive);
		CHECK(server.target(1).state == sp::SpotState::Active);

		host::SpotBlast ownerless = smoke;
		ownerless.shooter = sp::kNoSpotter;
		server.blast(ownerless, reached, alive);
		CHECK(server.target(1).state == sp::SpotState::Active);
		host::SpotBlast enemy_smoke = smoke;
		enemy_smoke.shooter = 3;
		enemy_smoke.team = 2;
		server.blast(enemy_smoke, reached, alive);
		CHECK(server.target(1).state == sp::SpotState::Active);
		CHECK(server.target(3).state == sp::SpotState::Unspottable);
	}

	TEST_CASE("spotter: a SpotsOnExplode blast (the crossbow's scan bolt) Active-spots the shooter's enemies in its "
			  "affected list, not an Active or Unspottable one and not his team (notes R16-GD-smoke B3 and its "
			  "checker)") {
		host::ServerSpotting server;
		server.configure(8, server_def());
		const std::vector<uint8_t> alive{ 1, 1, 1, 1, 1, 1, 0, 0 };
		host::SpotBlast unspot;
		unspot.shooter = 3;
		unspot.team = 2;
		unspot.spotting = sp::ExplosionSpotting{ true, false, 7.0f };
		server.blast(unspot, std::vector<host::SpotReached>{ { 3, 2 } }, alive);
		REQUIRE(server.target(3).state == sp::SpotState::Unspottable);

		host::SpotBlast scan;
		scan.shooter = 1;
		scan.team = 1;
		scan.spotting = sp::ExplosionSpotting{ false, true, 1.0f };
		server.blast(scan, std::vector<host::SpotReached>{ { 1, 1 }, { 2, 2 }, { 3, 2 }, { 4, 2 } }, alive);
		CHECK(server.target(1).state == sp::SpotState::None);
		CHECK(server.target(2).state == sp::SpotState::Active);
		CHECK(server.target(2).spotter == 1);
		CHECK(server.target(2).remaining == 7.0f);
		CHECK(server.target(3).state == sp::SpotState::Unspottable);
		CHECK(server.target(4).state == sp::SpotState::Active);
		CHECK(server.target(5).state == sp::SpotState::None);
		CHECK(server.stats().blast_spots == 2u);
	}

	TEST_CASE("spotter: a press the bots' AI asks for is taken once on the bot's next update and runs through its cone "
			  "and rays, so an enemy behind a wall stays unspotted and one in sight is spotted") {
		host::ServerSpotting server;
		server.configure(8, server_def());
		const std::unique_ptr<sim::CollisionWorld> world = wall_world();
		std::vector<host::SpotSubject> subjects{ subject(0, 1, 0.0f, 0.0f), subject(3, 2, 0.0f, 40.0f) };
		const std::vector<uint8_t> alive{ 1, 0, 0, 1, 1, 0, 0, 0 };
		const std::vector<host::BotEye> eyes{ { 0, 1, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } } };
		const float dt = 1.0f / 60.0f;
		server.queue_press(9);
		server.queue_press(0);
		server.step_bots(0.0, dt, eyes, subjects, world.get(), alive);
		CHECK(server.ai_presses() == 1u);
		CHECK(server.target(3).state == sp::SpotState::None);
		server.step_bots(double(dt), dt, eyes, subjects, world.get(), alive);
		CHECK(server.ai_presses() == 1u);
		subjects.push_back(subject(4, 2, 0.0f, 10.0f));
		server.queue_press(0);
		server.step_bots(2.0 * double(dt), dt, eyes, subjects, world.get(), alive);
		CHECK(server.ai_presses() == 2u);
		CHECK(server.target(4).state == sp::SpotState::Active);
		CHECK(server.target(4).spotter == 0);
	}

	TEST_CASE("spotter: the cool-down is ready while fewer than CoolDownAllowedSpotsWithinHistory presses lie inside "
			  "CoolDownHistoryTime") {
		const sp::SpotterDef def = retail();
		sp::SpotCooldown c;
		for (int i = 0; i < 3; ++i) {
			CHECK(c.ready(0.5 * i, def));
			CHECK(c.press(0.5 * i, def));
		}
		CHECK_FALSE(c.ready(1.5, def));
		CHECK_FALSE(c.ready(3.0, def));
		CHECK(c.ready(3.01, def));
	}
}

TEST_SUITE("spotting-vehicles-unit") {
	TEST_CASE("spotter: a press sends an occupied enemy vehicle as a vehicle target, and skips an unoccupied or friendly "
			  "one (notes R2-E1 E)") {
		sp::SpotterDef def = retail();
		def.fov_deg = 10.0f;
		def.distance = 100.0f;
		const auto press = [&](const std::vector<host::SpotVehicle> &p_vehicles, const sp::SpotterDef &p_def) {
			host::Spotter spotter(p_def);
			host::SpotterInput in;
			in.clock = 0.0;
			in.dt = 1.0f / 60.0f;
			in.pressed = true;
			in.own_slot = 0;
			in.own_team = 1;
			in.eye = { 0.0f, 1.0f, 0.0f };
			in.view = { 0.0f, 0.0f, 1.0f };
			in.vehicles = p_vehicles;
			return spotter.update(in);
		};
		const host::SpotVehicle target = [] {
			host::SpotVehicle v;
			v.spawner = 4;
			v.team = 2;
			v.occupied = true;
			v.centre = { 0.0f, 1.0f, 40.0f };
			v.box_centre = v.centre;
			v.box_half = { 1.0f, 1.0f, 2.0f };
			return v;
		}();
		const host::SpotterOutput hit = press({ target }, def);
		REQUIRE(hit.spot.has_value());
		CHECK(hit.spot->type == uint8_t(sp::SpotType::Active));
		CHECK(hit.spot->vehicles == std::vector<uint16_t>{ 4 });
		CHECK(hit.spot->targets.empty());
		host::SpotVehicle empty = target;
		empty.occupied = false;
		CHECK_FALSE(press({ empty }, def).spot.has_value());
		host::SpotVehicle mate = target;
		mate.team = 1;
		CHECK_FALSE(press({ mate }, def).spot.has_value());
	}

	TEST_CASE("spotter: the 1.5 x cone takes an occupied vehicle at 14 degrees off the crosshair but not a soldier or "
			  "an unoccupied vehicle, and a wall blocks the ray (notes R2-E1 E and R-E1 3)") {
		sp::SpotterDef def = retail();
		def.fov_deg = 10.0f;
		def.distance = 100.0f;
		const float rad = 14.0f * 3.1415927f / 180.0f;
		const sim::Vec3 at{ 40.0f * std::sin(rad), 1.0f, 40.0f * std::cos(rad) };
		host::SpotVehicle vehicle;
		vehicle.spawner = 9;
		vehicle.team = 2;
		vehicle.occupied = true;
		vehicle.centre = at;
		vehicle.box_centre = at;
		vehicle.box_half = { 1.0f, 1.0f, 2.0f };
		const auto press = [&](const std::vector<host::SpotSubject> &p_subjects,
								   const std::vector<host::SpotVehicle> &p_vehicles, const sim::CollisionWorld *p_world) {
			host::Spotter spotter(def);
			host::SpotterInput in;
			in.clock = 0.0;
			in.dt = 1.0f / 60.0f;
			in.pressed = true;
			in.own_slot = 0;
			in.own_team = 1;
			in.eye = { 0.0f, 1.0f, 0.0f };
			in.view = { 0.0f, 0.0f, 1.0f };
			in.subjects = p_subjects;
			in.vehicles = p_vehicles;
			in.world = p_world;
			return spotter.update(in);
		};
		const host::SpotterOutput wide = press({}, { vehicle }, nullptr);
		REQUIRE(wide.spot.has_value());
		CHECK(wide.spot->vehicles == std::vector<uint16_t>{ 9 });
		const host::SpotSubject soldier = subject(3, 2, at[0], at[2]);
		CHECK_FALSE(press({ soldier }, {}, nullptr).spot.has_value());
		host::SpotVehicle empty = vehicle;
		empty.occupied = false;
		CHECK_FALSE(press({}, { empty }, nullptr).spot.has_value());
		host::SpotVehicle front = vehicle;
		front.centre = { 0.0f, 1.0f, 40.0f };
		front.box_centre = front.centre;
		REQUIRE(press({}, { front }, nullptr).spot.has_value());
		const std::unique_ptr<sim::CollisionWorld> world = wall_world();
		CHECK_FALSE(press({}, { front }, world.get()).spot.has_value());
	}

	TEST_CASE("spotter: an Active vehicle spot of the local player blocks a one-spotted press (notes R-E1 4b)") {
		sp::SpotterDef def = retail();
		def.one_spotted = true;
		host::Spotter spotter(def);
		host::SpotterInput in;
		in.clock = 0.0;
		in.dt = 1.0f / 60.0f;
		in.own_slot = 0;
		in.own_team = 1;
		const std::vector<net::VehicleSpotRow> mine{ { 4, sp::SpotState::Active, 0 } };
		in.vehicle_states = mine;
		CHECK(spotter.blocked(in));
		const std::vector<net::VehicleSpotRow> theirs{ { 4, sp::SpotState::Active, 1 } };
		in.vehicle_states = theirs;
		CHECK_FALSE(spotter.blocked(in));
		const std::vector<net::VehicleSpotRow> passive{ { 4, sp::SpotState::Passive, 0 } };
		in.vehicle_states = passive;
		CHECK_FALSE(spotter.blocked(in));
	}

	TEST_CASE("spotter: client_spot_vehicles presents only an occupied, team-owned spottable vehicle with the hull box "
			  "centre") {
		auto frame = std::make_unique<host::PresentationFrame>();
		host::LevelVehicles level;
		host::LevelVehicleKind kind;
		kind.box.centre = { 0.0f, 1.0f, 0.0f };
		kind.box.half = { 1.0f, 1.0f, 2.0f };
		kind.spot_target = sp::TargetDef{ 5.0f, 2.0f };
		level.kinds.push_back(kind);
		host::LevelVehicleSpawner spawner;
		spawner.kind = 0;
		level.spawners.push_back(spawner);
		host::PresentedVehicle v;
		v.spawner = 0;
		v.team = 2;
		v.seat_count = 2;
		v.occupants.fill(net::kNoVehicleOccupant);
		v.occupants[1] = 5;
		v.com_position = { 0.0f, 0.0f, 40.0f };
		v.window_count = 1;
		v.window[0].pose.com_position = v.com_position;
		frame->vehicles[0] = v;
		frame->vehicle_count = 1;
		std::array<host::SpotVehicle, 4> out{};
		REQUIRE(host::client_spot_vehicles(*frame, 0, &level, out) == 1);
		CHECK(out[0].spawner == 0);
		CHECK(out[0].team == 2);
		CHECK(out[0].occupied);
		CHECK(out[0].centre[1] == doctest::Approx(1.0f));
		CHECK(out[0].centre[2] == doctest::Approx(40.0f));
		frame->vehicles[0].occupants.fill(net::kNoVehicleOccupant);
		CHECK(host::client_spot_vehicles(*frame, 0, &level, out) == 0);
		frame->vehicles[0].occupants[0] = 5;
		level.kinds[0].spot_target.reset();
		CHECK(host::client_spot_vehicles(*frame, 0, &level, out) == 0);
	}

	TEST_CASE("spotter: a player's vehicle spot request sets the vehicle's Active state and spotter, does not refresh "
			  "an Active one, resets on Passive, expires, and refuses a dead or untargetable vehicle (notes Q11 A-C)") {
		host::ServerSpotting server;
		server.configure(8, server_def());
		sp::TargetDef vd;
		vd.active_time = 1.0f;
		vd.passive_time = 0.5f;
		std::vector<std::optional<sp::TargetDef>> defs{ vd, vd, std::nullopt, vd };
		server.configure_vehicles(defs);
		const std::vector<uint8_t> alive{ 1, 1, 1, 1, 1, 1, 0, 0 };
		const std::vector<uint8_t> live{ 1, 1, 1, 0 };
		net::SpotRequest active;
		active.type = uint8_t(sp::SpotType::Active);
		active.vehicles = { 0 };
		server.spot(5, active, alive, live);
		REQUIRE(server.vehicle_row(0).state == sp::SpotState::Active);
		CHECK(server.vehicle_row(0).spotter == 5);
		CHECK(server.vehicle_row(0).vehicle == 0);
		CHECK(server.stats().spots_applied == 1u);
		server.step_vehicles(1.0f / 30.0f, live);
		active.vehicles = { 0, 2, 3, 9 };
		const uint32_t applied_before = server.stats().spots_applied;
		server.spot(5, active, alive, live);
		CHECK(server.stats().spots_applied == applied_before);
		CHECK(server.stats().spot_targets_refused == 3u);
		CHECK(server.vehicle_row(2).state == sp::SpotState::None);
		CHECK(server.vehicle_row(3).state == sp::SpotState::None);
		net::SpotRequest passive;
		passive.type = uint8_t(sp::SpotType::Passive);
		passive.vehicles = { 1 };
		server.spot(5, passive, alive, live);
		REQUIRE(server.vehicle_row(1).state == sp::SpotState::Passive);
		CHECK(server.vehicle_row(1).spotter == 5);
		passive.vehicles = { 0 };
		server.spot(5, passive, alive, live);
		CHECK(server.vehicle_row(0).state == sp::SpotState::Active);
		uint32_t updates = 0;
		while (server.vehicle_row(0).state != sp::SpotState::None && updates < 100) {
			server.step_vehicles(1.0f / 30.0f, live);
			++updates;
		}
		CHECK(updates == 31u);
		net::SpotRequest dead;
		dead.type = uint8_t(sp::SpotType::Active);
		dead.vehicles = { 3, 9, 2 };
		server.spot(6, dead, alive, live);
		CHECK(server.vehicle_row(3).state == sp::SpotState::None);
	}
}

TEST_SUITE("spotting-unit") {
	TEST_CASE("spotter: the rose's Attack item picks the focus marker nearest the crosshair inside SpottingFov and "
			  "SpottingDistance, strictly better from 0, and runs the spot cool-down first (notes R13-SO-a A2, A4, "
			  "TV1 and TV3)") {
		const sp::SpotterDef def = retail();
		const sim::Vec3 eye{ 0.0f, 0.0f, 0.0f };
		const sim::Vec3 view{ 0.0f, 0.0f, 1.0f };
		const auto off = [](float p_degrees, float p_distance) {
			const float r = p_degrees * 3.1415927f / 180.0f;
			return sim::Vec3{ p_distance * std::sin(r), 0.0f, p_distance * std::cos(r) };
		};
		std::vector<host::FocusCandidate> markers{ { off(2.0f, 300.0f), true } };
		CHECK(host::pick_focus_point(def, eye, view, markers) == std::optional<uint32_t>(0));
		markers[0].position = off(5.0f, 300.0f);
		CHECK_FALSE(host::pick_focus_point(def, eye, view, markers).has_value());
		markers[0].position = off(2.0f, 1300.0f);
		CHECK_FALSE(host::pick_focus_point(def, eye, view, markers).has_value());
		markers[0].position = { 0.0f, 0.0f, 1200.0f };
		CHECK(host::pick_focus_point(def, eye, view, markers) == std::optional<uint32_t>(0));
		markers = { { off(3.0f, 100.0f), true }, { off(1.0f, 900.0f), true }, { off(0.5f, 50.0f), false },
			{ off(1.0f, 400.0f), true } };
		CHECK(host::pick_focus_point(def, eye, view, markers) == std::optional<uint32_t>(1));
		markers[1].pickable = false;
		CHECK(host::pick_focus_point(def, eye, view, markers) == std::optional<uint32_t>(3));

		host::Spotter spotter(def);
		CHECK(spotter.focus_press(10.0));
		CHECK(spotter.focus_press(10.5));
		CHECK(spotter.focus_press(11.0));
		CHECK_FALSE(spotter.focus_press(11.5));
		CHECK(spotter.focus_press(15.0));
	}
}
