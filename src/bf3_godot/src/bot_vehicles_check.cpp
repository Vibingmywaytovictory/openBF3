#include "bot_vehicles_check.h"

#include "level_session.h"

#include "bf3/core/math.h"
#include "bf3/core/util/format.h"
#include "bf3/host/client_session.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/vehicles/vehicle_armament.h"

#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>

namespace bf3::godot_side {

using namespace godot;
using bf3::core::fmt;

namespace {

constexpr double kSeatedTimeout = 120.0;
constexpr double kFrameSeconds = 1.5;
constexpr float kCameraBack = 9.0f;
constexpr float kCameraUp = 4.0f;
constexpr double kDriveTimeout = 90.0;
constexpr float kMovedMetres = 4.0f;
constexpr float kSeatHipsMetres = 0.001f;
constexpr float kSideBack = 4.0f;
constexpr float kSideUp = 1.0f;
constexpr double kSideSeconds = 0.5;
constexpr float kQuarterTurn = 1.5707964f;
constexpr double kCrewTimeout = 120.0;
constexpr double kEnemyTimeout = 120.0;
constexpr double kEnemyRetry = 1.0;
// WHY: the server searches for the enter target every 0.2 s (notes R10-E-entry C2), so Use waits past a search after
// the teleport lands.
constexpr double kEnemyPressAfter = 0.6;
constexpr double kEnemyKeyHold = 0.3;
constexpr double kEnemySettle = 0.6;
constexpr float kEnemyReachShare = 0.6f;
constexpr float kEnemyReachSlack = 1.0f;
constexpr uint32_t kEnemyAttempts = 6;
constexpr double kLeaveTimeout = 10.0;

uint8_t slot_team(const host::PresentationFrame &p_frame, uint8_t p_slot) {
	for (size_t i = 0; i < p_frame.player_count && i < p_frame.players.size(); ++i) {
		if (p_frame.players[i].slot == p_slot) {
			return p_frame.players[i].team;
		}
	}
	return 0;
}

bool bot_slot(const host::PresentationFrame &p_frame, uint8_t p_slot) {
	for (size_t i = 0; i < p_frame.player_count && i < p_frame.players.size(); ++i) {
		if (p_frame.players[i].slot == p_slot) {
			return p_frame.players[i].bot;
		}
	}
	return false;
}

const host::PresentedVehicle *presented(const host::PresentationFrame &p_frame, uint16_t p_spawner) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		if (p_frame.vehicles[i].spawner == p_spawner) {
			return &p_frame.vehicles[i];
		}
	}
	return nullptr;
}

bool held_by_enemy(const host::PresentationFrame &p_frame, uint16_t p_spawner) {
	const host::PresentedVehicle *v = presented(p_frame, p_spawner);
	if (v == nullptr || v->exploded || v->team == 0 || v->team == p_frame.own_team) {
		return false;
	}
	for (size_t k = 0; k < v->seat_count && k < v->occupants.size(); ++k) {
		const uint8_t slot = v->occupants[k];
		if (slot != net::kNoVehicleOccupant && slot_team(p_frame, slot) != 0 &&
				slot_team(p_frame, slot) != p_frame.own_team) {
			return true;
		}
	}
	return false;
}

bool seated_anywhere(const host::PresentationFrame &p_frame, uint8_t p_slot) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		for (size_t k = 0; k < v.seat_count && k < v.occupants.size(); ++k) {
			if (v.occupants[k] == p_slot) {
				return true;
			}
		}
	}
	return false;
}
}

BotVehiclesCheck::BotVehiclesCheck(std::string p_shots) : shots_(std::move(p_shots)) {}

void BotVehiclesCheck::row(const std::string &p_name, bool p_pass, const std::string &p_detail) {
	++rows_;
	failures_ += p_pass ? 0 : 1;
	UtilityFunctions::print(
			String::utf8(("BOT VEHICLES ROW " + p_name + " " + (p_pass ? "PASS" : "FAIL") + " " + p_detail).c_str()));
}

void BotVehiclesCheck::aim(Bf3LevelSession &r_session) const {
	const float heading = heading_ + side_;
	const float back = side_ != 0.0f ? kSideBack : kCameraBack, up = side_ != 0.0f ? kSideUp : kCameraUp;
	const float sy = std::sin(heading), cy = std::cos(heading);
	const float pitch = -std::atan2(up, back);
	r_session.mapper().script_view(heading, pitch);
	r_session.cameras().set_free(true);
	r_session.cameras().place_free(Vector3(at_[0] - sy * back, at_[1] + up, at_[2] - cy * back), heading, pitch);
}

bool BotVehiclesCheck::follow(const host::PresentationFrame &p_frame) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		if (v.spawner != spawner_) {
			continue;
		}
		at_ = v.com_position;
		const core::Transform hull = sim::vehicles::hull_transform(v.rotation, {});
		heading_ = std::atan2(hull.forward[0], hull.forward[2]);
		return true;
	}
	return false;
}

void BotVehiclesCheck::see_drawn(const host::PresentationFrame &p_frame, const BotVehiclesInputs &p_in, int p_only) {
	for (const SeatedSoldierRoot &r : last_roots_) {
		sim::Vec3 at{};
		if ((p_only >= 0 && r.slot != p_only) || !p_in.drawn_seated || !bot_slot(p_frame, r.slot) ||
				!p_in.drawn_seated(r.slot, at)) {
			continue;
		}
		++drawn_;
		drawn_off_ = float(r.root.origin.distance_to(Vector3(at[0], at[1], at[2])));
		worst_off_ = std::max(worst_off_, drawn_off_);
		on_entry_ += drawn_off_ < kSeatHipsMetres ? 1u : 0u;
	}
	last_roots_.assign(p_in.seat_roots.begin(), p_in.seat_roots.end());
}

// WHY: on a bot's first logically seated frame the crowd still draws his walking pose, so the drawn root must be the
// last on-foot root, not the seat's.
void BotVehiclesCheck::see_boarding(const host::PresentationFrame &p_frame, const BotVehiclesInputs &p_in) {
	if (!p_in.drawn_root) {
		return;
	}
	for (size_t i = 0; i < p_frame.player_count && i < p_frame.players.size(); ++i) {
		const uint8_t slot = p_frame.players[i].slot;
		sim::Vec3 root{};
		bool seated = false, posed_seated = false;
		if (!p_frame.players[i].bot || slot >= foot_seen_.size()) {
			continue;
		}
		if (!p_in.drawn_root(slot, root, seated, posed_seated)) {
			foot_seen_[slot] = 0;
			continue;
		}
		if (!seated && !posed_seated) {
			foot_root_[slot] = root;
			foot_seen_[slot] = 1;
			continue;
		}
		if (seated && !posed_seated && foot_seen_[slot] != 0) {
			++boardings_;
			const float off = core::vec::length(core::vec::sub(root, foot_root_[slot]));
			boarding_worst_ = std::max(boarding_worst_, off);
			boarding_held_ += off < kSeatHipsMetres ? 1u : 0u;
		}
		foot_seen_[slot] = 0;
	}
}

bool BotVehiclesCheck::find_crew(const host::PresentationFrame &p_frame, const BotVehiclesInputs &p_in) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		for (size_t k = 1; k < v.seat_count && k < v.occupants.size(); ++k) {
			const uint8_t slot = v.occupants[k];
			if (slot == net::kNoVehicleOccupant || !bot_slot(p_frame, slot) ||
					std::none_of(p_in.seat_roots.begin(), p_in.seat_roots.end(),
							[&](const SeatedSoldierRoot &p_r) { return p_r.slot == slot; })) {
				continue;
			}
			crew_slot_ = slot;
			crew_seat_ = k;
			spawner_ = v.spawner;
			return true;
		}
	}
	return false;
}

bool BotVehiclesCheck::find_enemy_hull(const host::PresentationFrame &p_frame) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		bool enemy_crew = false, free_seat = false;
		for (size_t k = 0; k < v.seat_count && k < v.occupants.size(); ++k) {
			const uint8_t slot = v.occupants[k];
			free_seat = free_seat || slot == net::kNoVehicleOccupant;
			enemy_crew = enemy_crew ||
					(slot != net::kNoVehicleOccupant && slot_team(p_frame, slot) != 0 &&
							slot_team(p_frame, slot) != p_frame.own_team);
		}
		if (!v.exploded && enemy_crew && free_seat && v.team != 0 && v.team != p_frame.own_team) {
			spawner_ = v.spawner;
			return true;
		}
	}
	return false;
}

bool BotVehiclesCheck::find_friendly_hull(const host::PresentationFrame &p_frame) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		const bool free_seat = std::any_of(v.occupants.begin(),
				v.occupants.begin() + std::min<size_t>(v.seat_count, v.occupants.size()),
				[](uint8_t p_slot) { return p_slot == net::kNoVehicleOccupant; });
		if (!v.exploded && free_seat && v.team == p_frame.own_team) {
			spawner_ = v.spawner;
			return true;
		}
	}
	return false;
}

bool BotVehiclesCheck::board_enemy_hull(Bf3LevelSession &r_session, const BotVehiclesInputs &p_in, double p_delta) {
	const host::PresentationFrame &f = r_session.frame();
	InputMapper &mapper = r_session.mapper();
	const char *name = friendly_ ? "friendly_hull_entered" : "enemy_hull_refused";
	enemy_wait_ += p_delta;
	enemy_step_ += p_delta;
	const bool live = follow(f);
	aim(r_session);
	// WHY: aim() turns the view along the hull for the free camera, and Use enters only a hull the soldier faces
	// (notes R10-E-entry C2, C4), so a refusal is the team gate's alone.
	mapper.script_face(f.own_curr.position, at_);
	const host::LevelVehicles *lv = p_in.vehicles != nullptr ? p_in.vehicles->level() : nullptr;
	host::ClientSession *client = r_session.client();
	if (!live || lv == nullptr || client == nullptr || spawner_ >= lv->spawners.size()) {
		mapper.script_hold(InputMapper::VehicleAction::Use, false);
		row(name, false, !live ? "the hull went away" : "no level vehicles or client");
		phase_ = Phase::Done;
		return true;
	}
	const float reach = lv->kinds[lv->spawners[spawner_].kind].entry_radius;
	const float near = std::hypot(f.own_curr.position[0] - at_[0], f.own_curr.position[2] - at_[2]);
	if (phase_ == Phase::Enemy) {
		mapper.set_scripted(true);
		if (!p_in.alive) {
			request_id_ = 0;
			return false;
		}
		if (!friendly_ && !held_by_enemy(f, spawner_)) {
			request_id_ = 0;
			return false;
		}
		if (request_id_ != 0 && near < reach - kEnemyReachSlack && enemy_step_ > kEnemyPressAfter) {
			mapper.script_hold(InputMapper::VehicleAction::Use, true);
			enemy_near_ = true;
			enemy_press_near_ = near;
			enemy_held_ = true;
			enemy_step_ = 0.0;
			phase_ = Phase::EnemyUse;
			return false;
		}
		if (enemy_wait_ > kEnemyTimeout) {
			row(name, false,
					fmt("never within %.1f m of spawner %u in %.0f s", double(reach), unsigned(spawner_),
							kEnemyTimeout));
			phase_ = Phase::Done;
			return true;
		}
		if (request_id_ == 0 || enemy_step_ >= kEnemyRetry) {
			net::DebugRequest q;
			q.kind = net::DebugKind::Teleport;
			q.id = ++request_id_;
			const float side = kEnemyReachShare * reach;
			q.position = { at_[0] + side * std::cos(heading_), at_[1] + 0.5f, at_[2] - side * std::sin(heading_) };
			q.yaw = sim::quantize_yaw(heading_ - kQuarterTurn);
			client->send_debug(q);
			enemy_step_ = 0.0;
		}
		return false;
	}
	if (enemy_step_ >= kEnemyKeyHold) {
		mapper.script_hold(InputMapper::VehicleAction::Use, false);
	}
	enemy_held_ = enemy_held_ && held_by_enemy(f, spawner_);
	if (!p_in.alive) {
		mapper.script_hold(InputMapper::VehicleAction::Use, false);
		++enemy_deaths_;
		request_id_ = 0;
		enemy_near_ = false;
		phase_ = Phase::Enemy;
		return false;
	}
	if (enemy_step_ < kEnemySettle) {
		return false;
	}
	bool aboard = false, enemy_crew = false;
	uint8_t team = 0;
	for (size_t i = 0; i < f.vehicle_count && i < f.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = f.vehicles[i];
		const bool target = v.spawner == spawner_;
		team = target ? v.team : team;
		for (size_t k = 0; k < v.seat_count && k < v.occupants.size(); ++k) {
			aboard = aboard || v.occupants[k] == p_in.own_slot;
			enemy_crew = enemy_crew ||
					(target && v.occupants[k] != net::kNoVehicleOccupant && slot_team(f, v.occupants[k]) != f.own_team);
		}
	}
	const std::string detail =
			fmt("use key %.1f m from spawner %u, %.1f m at the check (entry radius %.1f m, hull team %u, enemy crew "
				"%s, own team %u), alive %.1f s after it (%u deaths before, %u inconclusive attempts): %s",
					double(enemy_press_near_), unsigned(spawner_), double(near), double(reach), unsigned(team),
					enemy_crew ? "yes" : "no", unsigned(f.own_team), enemy_step_, enemy_deaths_, enemy_inconclusive_,
					aboard ? "seated" : "still on foot");
	// WHY: bots leave hulls at any time, so a refusal proves the team gate only while an enemy crew held the hull on
	// every frame from the press to the check; otherwise the attempt proves nothing and is made again.
	if (!friendly_ && !enemy_held_) {
		return enemy_inconclusive(p_in, aboard, detail);
	}
	const bool pass = friendly_ ? enemy_near_ && aboard && team == f.own_team
								: enemy_near_ && enemy_crew && !aboard && p_in.own_slot != 0xFF;
	row(name, pass, detail);
	if (!shots_.empty() && p_in.shot) {
		const std::string shot = shots_ + "/" + name + ".png";
		row(friendly_ ? "friendly_shot" : "enemy_shot", p_in.shot(shot), shot);
	}
	mapper.script_hold(InputMapper::VehicleAction::Use, false);
	if (friendly_) {
		phase_ = Phase::Done;
		return true;
	}
	friendly_ = true;
	request_id_ = 0;
	enemy_wait_ = 0.0;
	enemy_near_ = false;
	enemy_deaths_ = 0;
	phase_ = Phase::Enemy;
	return false;
}

bool BotVehiclesCheck::enemy_inconclusive(const BotVehiclesInputs &p_in, bool p_aboard, const std::string &p_detail) {
	++enemy_inconclusive_;
	UtilityFunctions::print(String::utf8(
			("BOT VEHICLES ATTEMPT enemy_hull_refused inconclusive, the enemy crew left before the check: " + p_detail)
					.c_str()));
	if (enemy_inconclusive_ >= kEnemyAttempts) {
		row("enemy_hull_refused", false,
				fmt("every one of %u attempts lost its enemy crew between the press and the check; last: %s",
						enemy_inconclusive_, p_detail.c_str()));
		phase_ = Phase::Done;
		return true;
	}
	request_id_ = 0;
	enemy_wait_ = 0.0;
	enemy_step_ = 0.0;
	enemy_near_ = false;
	leave_wait_ = 0.0;
	phase_ = p_aboard && p_in.own_slot != 0xFF ? Phase::EnemyLeave : Phase::Enemy;
	return false;
}

bool BotVehiclesCheck::leave_emptied_hull(Bf3LevelSession &r_session, const BotVehiclesInputs &p_in, double p_delta) {
	InputMapper &mapper = r_session.mapper();
	leave_wait_ += p_delta;
	enemy_step_ += p_delta;
	if (!p_in.alive || !seated_anywhere(r_session.frame(), p_in.own_slot)) {
		mapper.script_hold(InputMapper::VehicleAction::Use, false);
		phase_ = Phase::Enemy;
		return false;
	}
	if (leave_wait_ > kLeaveTimeout) {
		mapper.script_hold(InputMapper::VehicleAction::Use, false);
		row("enemy_hull_refused", false,
				fmt("still seated in spawner %u %.0f s after an inconclusive attempt", unsigned(spawner_),
						kLeaveTimeout));
		phase_ = Phase::Done;
		return true;
	}
	mapper.script_hold(InputMapper::VehicleAction::Use, enemy_step_ >= kEnemySettle);
	if (enemy_step_ >= kEnemySettle + kEnemyKeyHold) {
		enemy_step_ = 0.0;
	}
	return false;
}

bool BotVehiclesCheck::step(Bf3LevelSession &r_session, const BotVehiclesInputs &p_in, double p_delta) {
	const host::PresentationFrame &f = r_session.frame();
	t_ += p_delta;
	see_boarding(f, p_in);
	switch (phase_) {
		case Phase::WaitSeated: {
			seated_ = 0;
			vehicles_ = 0;
			for (size_t i = 0; i < f.vehicle_count && i < f.vehicles.size(); ++i) {
				const host::PresentedVehicle &v = f.vehicles[i];
				uint32_t bots = 0;
				for (size_t k = 0; k < v.seat_count && k < v.occupants.size(); ++k) {
					bots += v.occupants[k] != net::kNoVehicleOccupant && bot_slot(f, v.occupants[k]) ? 1u : 0u;
				}
				if (bots == 0) {
					continue;
				}
				if (vehicles_ == 0) {
					spawner_ = v.spawner;
					at_ = v.com_position;
					const core::Transform hull = sim::vehicles::hull_transform(v.rotation, {});
					heading_ = std::atan2(hull.forward[0], hull.forward[2]);
				}
				seated_ += bots;
				++vehicles_;
			}
			if (vehicles_ > 0) {
				phase_ = Phase::Frame;
				framed_ = 0.0;
				aim(r_session);
				return false;
			}
			if (t_ > kSeatedTimeout) {
				row("bots_seated", false, fmt("no bot sat in a vehicle within %.0f s", kSeatedTimeout));
				phase_ = Phase::Done;
				return true;
			}
			return false;
		}
		case Phase::Frame:
			follow(f);
			aim(r_session);
			see_drawn(f, p_in);
			framed_ += p_delta;
			if (framed_ < kFrameSeconds) {
				return false;
			}
			row("bots_seated", true,
					fmt("%u bots in %u vehicles after %.1f s; framed spawner %u at %.1f %.1f %.1f", seated_, vehicles_,
							t_ - framed_, unsigned(spawner_), double(at_[0]), double(at_[1]), double(at_[2])));
			row("bot_drawn_seated", on_entry_ > 0 && on_entry_ == drawn_,
					fmt("%u of %u bot-frames seated with the hips on the entry; last %.4f m, worst %.4f m off",
							on_entry_, drawn_, double(drawn_off_), double(worst_off_)));
			row("bot_drawn_boarding", boardings_ > 0 && boarding_held_ == boardings_,
					fmt("%u of %u boardings drew the last on-foot root on the first seated frame; worst %.4f m off",
							boarding_held_, boardings_, double(boarding_worst_)));
			if (!shots_.empty() && p_in.shot) {
				row("shot", p_in.shot(shots_ + "/bots_in_vehicle.png"), shots_ + "/bots_in_vehicle.png");
			}
			side_ = kQuarterTurn;
			framed_ = 0.0;
			phase_ = Phase::Sides;
			return false;
		case Phase::Sides: {
			follow(f);
			aim(r_session);
			framed_ += p_delta;
			if (framed_ < kSideSeconds) {
				return false;
			}
			const std::string name = side_ > 0.0f ? "/bot_seated_side_a.png" : "/bot_seated_side_b.png";
			if (!shots_.empty() && p_in.shot) {
				row("side_shot", p_in.shot(shots_ + name), shots_ + name);
			}
			framed_ = 0.0;
			if (side_ > 0.0f) {
				side_ = -kQuarterTurn;
				return false;
			}
			side_ = 0.0f;
			boarded_ = at_;
			driving_ = 0.0;
			phase_ = Phase::Drive;
			return false;
		}
		case Phase::Drive: {
			driving_ += p_delta;
			const bool live = follow(f);
			aim(r_session);
			const float moved = std::hypot(at_[0] - boarded_[0], at_[2] - boarded_[2]);
			if (live && moved > kMovedMetres) {
				row("bot_driving", true,
						fmt("spawner %u moved %.1f m in %.1f s, now at %.1f %.1f %.1f", unsigned(spawner_),
								double(moved), driving_, double(at_[0]), double(at_[1]), double(at_[2])));
				if (!shots_.empty() && p_in.shot) {
					row("drive_shot", p_in.shot(shots_ + "/bot_driving.png"), shots_ + "/bot_driving.png");
				}
				phase_ = Phase::Crew;
				crew_wait_ = 0.0;
				return false;
			}
			if (!live || driving_ > kDriveTimeout) {
				row("bot_driving", false,
						fmt("spawner %u %s, moved %.1f m in %.1f s", unsigned(spawner_), live ? "live" : "gone",
								double(moved), driving_));
				phase_ = Phase::Done;
				return true;
			}
			return false;
		}
		case Phase::Crew: {
			crew_wait_ += p_delta;
			if (crew_slot_ < 0) {
				if (find_crew(f, p_in)) {
					follow(f);
					framed_ = 0.0;
					drawn_ = 0;
					on_entry_ = 0;
					drawn_off_ = -1.0f;
					worst_off_ = 0.0f;
					side_ = kQuarterTurn;
					last_roots_.assign(p_in.seat_roots.begin(), p_in.seat_roots.end());
				} else if (crew_wait_ > kCrewTimeout) {
					row("bot_drawn_crew", false,
							fmt("no bot sat in a shown gunner or passenger entry within %.0f s", kCrewTimeout));
					phase_ = Phase::Done;
					return true;
				}
				return false;
			}
			const bool live = follow(f);
			aim(r_session);
			see_drawn(f, p_in, crew_slot_);
			framed_ += p_delta;
			if (live && framed_ < kFrameSeconds) {
				return false;
			}
			row("bot_drawn_crew", live && on_entry_ > 0 && on_entry_ == drawn_,
					fmt("slot %d in seat %zu of spawner %u: %u of %u bot-frames seated with the hips on the entry; "
						"last %.4f m, worst %.4f m off",
							crew_slot_, crew_seat_, unsigned(spawner_), on_entry_, drawn_, double(drawn_off_),
							double(worst_off_)));
			framed_ = 0.0;
			phase_ = Phase::CrewSides;
			return false;
		}
		case Phase::CrewSides: {
			follow(f);
			aim(r_session);
			framed_ += p_delta;
			if (framed_ < kSideSeconds) {
				return false;
			}
			const std::string name = side_ > 0.0f ? "/bot_crew_side_a.png" : "/bot_crew_side_b.png";
			if (!shots_.empty() && p_in.shot) {
				row("crew_shot", p_in.shot(shots_ + name), shots_ + name);
			}
			framed_ = 0.0;
			if (side_ > 0.0f) {
				side_ = -kQuarterTurn;
				return false;
			}
			enemy_wait_ = 0.0;
			phase_ = Phase::Enemy;
			return false;
		}
		case Phase::Enemy:
		case Phase::EnemyUse:
			if (phase_ == Phase::Enemy && request_id_ == 0 &&
					!(friendly_ ? find_friendly_hull(f) : find_enemy_hull(f))) {
				enemy_wait_ += p_delta;
				if (enemy_wait_ > kEnemyTimeout) {
					row(friendly_ ? "friendly_hull_entered" : "enemy_hull_refused", false,
							fmt("no %s within %.0f s",
									friendly_ ? "own-team vehicle with a free seat"
											  : "vehicle with an enemy crew and a free seat",
									kEnemyTimeout));
					phase_ = Phase::Done;
					return true;
				}
				return false;
			}
			return board_enemy_hull(r_session, p_in, p_delta);
		case Phase::EnemyLeave:
			return leave_emptied_hull(r_session, p_in, p_delta);
		case Phase::Done:
			return true;
	}
	return true;
}

}
