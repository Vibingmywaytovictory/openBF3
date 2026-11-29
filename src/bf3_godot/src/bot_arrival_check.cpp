#include "bot_arrival_check.h"

#include "level_session.h"

#include "bf3/core/util/format.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/logic/conquest_data.h"
#include "bf3/sim/logic/conquest_rules.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/vehicles/vehicle_armament.h"

#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

namespace bf3::godot_side {

using namespace godot;
using bf3::core::fmt;

namespace {

constexpr double kArrivalTimeout = 300.0;
constexpr double kOutTimeout = 60.0;
constexpr double kFrameSeconds = 1.5;
constexpr float kCameraBack = 12.0f;
constexpr float kCameraUp = 6.0f;
constexpr float kSoldierCameraBack = 5.0f;
constexpr float kSoldierCameraUp = 2.0f;
constexpr float kSoldierChest = 1.2f;
constexpr int kSoldierCameraTries = 8;
// WHY: the drive rows' bound on a tracked hull's drive; a vehicle taken at a flag's edge has not driven to it.
constexpr float kDrivenMetres = 25.0f;
// WHY: a bot drive watched over time, with a shot every 3 s, shows whether the hull goes back and forth.
constexpr double kSequenceSeconds = 12.0;
constexpr double kSequenceShotSeconds = 3.0;
// STAND-IN: a hull on its way covers at least 20 m in the watched 12 s and turns its travel at most once (one
// backing manoeuvre). Settle: the retail footage of a bot-driven hull on Caspian.
constexpr float kSequenceMetres = 20.0f;
constexpr uint32_t kSequenceReversals = 1;
constexpr float kTravelSpeed = 0.5f;
constexpr const char *kClassNames[2] = { "tank", "jeep" };
constexpr size_t kTankClass = 0;
// SOURCE: VehicleEntityData HudData.MinimapIcon, by bf3dump vehicle: the Abrams and the T90 UIHudIcon_Tank, the
// Tunguska and the LAV-AD UIHudIcon_TankAA, the Growler and the VDV buggy UIHudIcon_Car.
constexpr const char *kClassIcons[2] = { "UIHudIcon_Tank", "UIHudIcon_Car" };

int flag_at(const sim::logic::ConquestParams &p_conquest, const sim::Vec3 &p_at) {
	for (size_t i = 0; i < p_conquest.points.size(); ++i) {
		const sim::logic::CapturePointParams &p = p_conquest.points[i].params;
		if (p.type != sim::logic::CapturableType::UnableToChangeTeam && sim::logic::capture_point_contains(p, p_at)) {
			return int(i);
		}
	}
	return -1;
}

const net::PlayerRow *player_row(const host::PresentationFrame &p_frame, uint8_t p_slot) {
	for (size_t i = 0; i < p_frame.player_count && i < p_frame.players.size(); ++i) {
		if (p_frame.players[i].slot == p_slot) {
			return &p_frame.players[i];
		}
	}
	return nullptr;
}

bool is_bot(const host::PresentationFrame &p_frame, uint8_t p_slot) {
	const net::PlayerRow *const row = player_row(p_frame, p_slot);
	return row != nullptr && row->bot;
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

BotArrivalCheck::BotArrivalCheck(std::string p_shots) : shots_(std::move(p_shots)) {}

void BotArrivalCheck::row(const std::string &p_name, bool p_pass, const std::string &p_detail) {
	++rows_;
	failures_ += p_pass ? 0 : 1;
	UtilityFunctions::print(
			String::utf8(("BOT ARRIVAL ROW " + p_name + " " + (p_pass ? "PASS" : "FAIL") + " " + p_detail).c_str()));
}

void BotArrivalCheck::aim(Bf3LevelSession &r_session) const {
	const float sy = std::sin(heading_), cy = std::cos(heading_);
	const float pitch = -std::atan2(kCameraUp, kCameraBack);
	r_session.mapper().script_view(heading_, pitch);
	r_session.cameras().set_free(true);
	r_session.cameras().place_free(
			Vector3(at_[0] - sy * kCameraBack, at_[1] + kCameraUp, at_[2] - cy * kCameraBack), heading_, pitch);
}

void BotArrivalCheck::aim_at_soldier(Bf3LevelSession &r_session) {
	const sim::CollisionWorld *const world = r_session.collision_world();
	const sim::Vec3 chest{ at_[0], at_[1] + kSoldierChest, at_[2] };
	float heading = heading_;
	for (int k = 0; k < kSoldierCameraTries; ++k) {
		const float yaw = heading_ + float(k) * 2.0f * std::numbers::pi_v<float> / float(kSoldierCameraTries);
		const sim::Vec3 eye{ at_[0] - std::sin(yaw) * kSoldierCameraBack, at_[1] + kSoldierCameraUp,
			at_[2] - std::cos(yaw) * kSoldierCameraBack };
		if (world == nullptr ||
				!world->ray_any(eye, { chest[0] - eye[0], chest[1] - eye[1], chest[2] - eye[2] },
						sim::query_mask::kProjectile)) {
			heading = yaw;
			break;
		}
	}
	const float pitch = -std::atan2(kSoldierCameraUp - kSoldierChest, kSoldierCameraBack);
	r_session.mapper().script_view(heading, pitch);
	r_session.cameras().set_free(true);
	r_session.cameras().place_free(Vector3(at_[0] - std::sin(heading) * kSoldierCameraBack, at_[1] + kSoldierCameraUp,
										   at_[2] - std::cos(heading) * kSoldierCameraBack),
			heading, pitch);
}

bool BotArrivalCheck::follow(const host::PresentationFrame &p_frame) {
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

bool BotArrivalCheck::face_exit(const host::PresentationFrame &p_frame) {
	const sim::Vec3 hull = at_;
	for (size_t i = 0; i < p_frame.other_count && i < p_frame.others.size(); ++i) {
		const host::OtherTrack &o = p_frame.others[i];
		if (int(o.slot) != out_slot_ || o.count == 0) {
			continue;
		}
		const host::OtherSample *newest = &o.samples[0];
		for (uint8_t k = 1; k < o.count && k < o.samples.size(); ++k) {
			newest = o.samples[k].server_tick > newest->server_tick ? &o.samples[k] : newest;
		}
		at_ = newest->soldier.position;
		const float dx = hull[0] - at_[0], dz = hull[2] - at_[2];
		if (dx * dx + dz * dz > 0.01f) {
			heading_ = std::atan2(dx, dz);
		}
		return true;
	}
	return false;
}

void BotArrivalCheck::tank_driver(const host::PresentationFrame &p_frame, const BotArrivalInputs &p_in) const {
	const host::LevelVehicleKind *kind = p_in.vehicles != nullptr && spawner_ < p_in.vehicles->spawners.size()
			? &p_in.vehicles->kinds[p_in.vehicles->spawners[spawner_].kind]
			: nullptr;
	bool armed = false;
	for (size_t w = 0; kind != nullptr && kind->armament != nullptr && w < kind->armament->weapons.size(); ++w) {
		armed = armed || kind->armament->weapons[w].seat == 0;
	}
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		if (v.spawner == spawner_ && v.seat_count > 0) {
			UtilityFunctions::print(String::utf8(fmt("BOT ARRIVAL: %s at flag %d: driver slot %u in seat 0, the "
													 "driver's seat %s; the pin keeps an armed "
													 "driver seated while his side owns a point",
					kind != nullptr ? kind->blueprint.c_str() : "?", flag_, unsigned(v.occupants[0]),
					armed ? "armed" : "unarmed")
							.c_str()));
		}
	}
}

int BotArrivalCheck::hull_class(const BotArrivalInputs &p_in, uint16_t p_spawner) const {
	if (p_in.vehicles == nullptr || p_spawner >= p_in.vehicles->spawners.size()) {
		return -1;
	}
	const host::LevelVehicleKind &kind = p_in.vehicles->kinds[p_in.vehicles->spawners[p_spawner].kind];
	for (size_t c = 0; c < std::size(kClassIcons); ++c) {
		if (kind.minimap_icon == kClassIcons[c]) {
			return int(c);
		}
	}
	return -1;
}

std::string BotArrivalCheck::shot_path(const char *p_what) const {
	return shots_ + "/" +
			fmt("%s_%s_arrival%u_spawner%u_flag%d.png", kClassNames[class_], p_what, arrivals_, unsigned(spawner_),
					flag_);
}

bool BotArrivalCheck::find_arrival(const host::PresentationFrame &p_frame, const BotArrivalInputs &p_in, bool p_lock) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		const uint8_t driver = v.seat_count > 0 ? v.occupants[0] : net::kNoVehicleOccupant;
		if (driver == net::kNoVehicleOccupant || !is_bot(p_frame, driver)) {
			start_flag_.erase(v.spawner);
			start_at_.erase(v.spawner);
			continue;
		}
		const int flag = flag_at(*p_in.conquest, v.com_position);
		const auto [start, fresh] = start_flag_.try_emplace(v.spawner, flag);
		start_at_.try_emplace(v.spawner, v.com_position);
		const int cls = hull_class(p_in, v.spawner);
		const sim::Vec3 &from = start_at_[v.spawner];
		const float driven = std::hypot(v.com_position[0] - from[0], v.com_position[2] - from[2]);
		if (!p_lock || fresh || cls < 0 || done_[size_t(cls)] || flag < 0 || flag == start->second ||
				!(driven > kDrivenMetres)) {
			continue;
		}
		class_ = cls;
		flag_ = flag;
		spawner_ = v.spawner;
		driven_m_ = driven;
		crew_.clear();
		for (size_t k = 0; k < v.seat_count && k < v.occupants.size(); ++k) {
			if (v.occupants[k] != net::kNoVehicleOccupant && is_bot(p_frame, v.occupants[k])) {
				crew_.push_back(v.occupants[k]);
			}
		}
		return true;
	}
	return false;
}

int BotArrivalCheck::find_exit(const host::PresentationFrame &p_frame, const BotArrivalInputs &p_in) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		if (v.spawner != spawner_) {
			continue;
		}
		for (const uint8_t slot : crew_) {
			const net::PlayerRow *const row = player_row(p_frame, slot);
			if (row != nullptr && row->alive && !seated_anywhere(p_frame, slot) &&
					flag_at(*p_in.conquest, v.com_position) >= 0) {
				return slot;
			}
		}
		for (size_t k = 0; k < v.seat_count && k < v.occupants.size(); ++k) {
			const uint8_t slot = v.occupants[k];
			if (slot != net::kNoVehicleOccupant && is_bot(p_frame, slot) &&
					std::find(crew_.begin(), crew_.end(), slot) == crew_.end()) {
				crew_.push_back(slot);
			}
		}
		crew_.erase(std::remove_if(crew_.begin(), crew_.end(),
							[&](uint8_t p_slot) {
								const net::PlayerRow *const row = player_row(p_frame, p_slot);
								return row == nullptr || !row->alive;
							}),
				crew_.end());
		return -1;
	}
	return -2;
}

bool BotArrivalCheck::drive_sequence(Bf3LevelSession &r_session, const BotArrivalInputs &p_in, double p_delta) {
	const host::PresentationFrame &f = r_session.frame();
	if (!sequencing_) {
		for (size_t i = 0; i < f.vehicle_count && i < f.vehicles.size(); ++i) {
			const host::PresentedVehicle &v = f.vehicles[i];
			const auto from = start_at_.find(v.spawner);
			if (from == start_at_.end() || hull_class(p_in, v.spawner) < 0 ||
					flag_at(*p_in.conquest, v.com_position) >= 0 ||
					!(std::hypot(v.com_position[0] - from->second[0], v.com_position[2] - from->second[2]) >
							kDrivenMetres)) {
				continue;
			}
			sequencing_ = true;
			spawner_ = v.spawner;
			class_ = hull_class(p_in, v.spawner);
			sequence_t_ = 0.0;
			sequence_shots_ = 0;
			sequence_from_ = v.com_position;
			sequence_last_ = v.com_position;
			sequence_travel_ = 0;
			sequence_reversals_ = 0;
			sequence_path_m_ = 0.0f;
			break;
		}
		if (!sequencing_) {
			return false;
		}
	}
	if (!follow(f)) {
		sequencing_ = false;
		return false;
	}
	const sim::Vec3 step{ at_[0] - sequence_last_[0], 0.0f, at_[2] - sequence_last_[2] };
	const float along =
			p_delta > 0.0 ? float((step[0] * std::sin(heading_) + step[2] * std::cos(heading_)) / p_delta) : 0.0f;
	const int travel = along > kTravelSpeed ? 1 : (-kTravelSpeed > along ? -1 : 0);
	sequence_reversals_ += travel != 0 && sequence_travel_ != 0 && travel != sequence_travel_ ? 1u : 0u;
	sequence_travel_ = travel != 0 ? travel : sequence_travel_;
	sequence_path_m_ += std::hypot(step[0], step[2]);
	sequence_last_ = at_;
	aim(r_session);
	sequence_t_ += p_delta;
	if (sequence_t_ < double(sequence_shots_ + 1u) * kSequenceShotSeconds) {
		return true;
	}
	++sequence_shots_;
	if (!shots_.empty() && p_in.shot) {
		const std::string path = shots_ + "/" +
				fmt("%s_drive%u_spawner%u_%04.1fs.png", kClassNames[class_], sequence_shots_, unsigned(spawner_),
						sequence_t_);
		row(std::string(kClassNames[class_]) + "_drive_shot", p_in.shot(path), path);
	}
	if (sequence_t_ < kSequenceSeconds) {
		return true;
	}
	const float net = std::hypot(at_[0] - sequence_from_[0], at_[2] - sequence_from_[2]);
	row(std::string(kClassNames[class_]) + "_drive_sequence",
			net >= kSequenceMetres && sequence_reversals_ <= kSequenceReversals,
			fmt("spawner %u watched %.1f s: %.1f m from where the watch began, %.1f m driven, %u travel reversals",
					unsigned(spawner_), sequence_t_, double(net), double(sequence_path_m_), sequence_reversals_));
	sequencing_ = false;
	sequence_done_ = true;
	return false;
}

bool BotArrivalCheck::step(Bf3LevelSession &r_session, const BotArrivalInputs &p_in, double p_delta) {
	const host::PresentationFrame &f = r_session.frame();
	t_ += p_delta;
	if (p_in.conquest == nullptr) {
		row("conquest", false, "the level has no Conquest capture points");
		phase_ = Phase::Done;
		return true;
	}
	if (phase_ != Phase::Done && t_ > kArrivalTimeout) {
		for (size_t c = 0; c < done_.size(); ++c) {
			if (!done_[c]) {
				row(std::string(kClassNames[c]) + (c == kTankClass ? "_at_flag" : "_crew_out"), false,
						fmt(c == kTankClass ? "no bot-driven %s reached a flag within %.0f s"
											: "no bot-driven %s reached a flag and let a bot out there within %.0f s",
								kClassNames[c], kArrivalTimeout));
			}
		}
		phase_ = Phase::Done;
		return true;
	}
	if (phase_ == Phase::Watch && !sequence_done_) {
		find_arrival(f, p_in, false);
		if (drive_sequence(r_session, p_in, p_delta)) {
			return false;
		}
	}
	const bool watching = phase_ == Phase::Watch;
	if (find_arrival(f, p_in, watching) && watching) {
		follow(f);
		aim(r_session);
		framed_ = 0.0;
		++arrivals_;
		phase_ = Phase::Arrive;
		return false;
	}
	switch (phase_) {
		case Phase::Watch:
			return false;
		case Phase::Arrive: {
			const bool live = follow(f);
			aim(r_session);
			framed_ += p_delta;
			if (live && framed_ < kFrameSeconds) {
				return false;
			}
			const std::string name = std::string(kClassNames[class_]) + "_at_flag";
			row(name, live,
					fmt("spawner %u in capture point %d after %.1f s, %.1f m from where its bot driver took it, with "
						"%zu "
						"bots aboard, at %.1f %.1f %.1f",
							unsigned(spawner_), flag_, t_, double(driven_m_), crew_.size(), double(at_[0]),
							double(at_[1]), double(at_[2])));
			if (!shots_.empty() && p_in.shot) {
				const std::string path = shot_path("at_flag");
				row(name + "_shot", p_in.shot(path), path);
			}
			waited_ = 0.0;
			if (live && class_ == int(kTankClass)) {
				tank_driver(f, p_in);
				done_[kTankClass] = true;
				phase_ = done_[0] && done_[1] ? Phase::Done : Phase::Watch;
				return phase_ == Phase::Done;
			}
			phase_ = live ? Phase::Out : Phase::Watch;
			return false;
		}
		case Phase::Out: {
			follow(f);
			aim(r_session);
			waited_ += p_delta;
			const int slot = find_exit(f, p_in);
			if (slot >= 0) {
				row(std::string(kClassNames[class_]) + "_crew_out", true,
						fmt("bot slot %d left spawner %u on foot in capture point %d, %.1f s after arriving", slot,
								unsigned(spawner_), flag_at(*p_in.conquest, at_), waited_));
				done_[size_t(class_)] = true;
				out_slot_ = slot;
				framed_ = 0.0;
				phase_ = Phase::OutFrame;
				return false;
			}
			if (slot == -2 || waited_ > kOutTimeout) {
				UtilityFunctions::print(
						String::utf8(fmt("BOT ARRIVAL: spawner %u let no bot out within %.1f s; watching "
										 "again",
								unsigned(spawner_), waited_)
										.c_str()));
				phase_ = Phase::Watch;
			}
			return false;
		}
		case Phase::OutFrame: {
			follow(f);
			face_exit(f);
			aim_at_soldier(r_session);
			framed_ += p_delta;
			if (framed_ < kFrameSeconds) {
				return false;
			}
			const std::string name = std::string(kClassNames[class_]) + "_crew_out_shot";
			if (!shots_.empty() && p_in.shot) {
				const std::string path = shot_path("crew_out");
				row(name, p_in.shot(path), path);
			}
			phase_ = done_[0] && done_[1] ? Phase::Done : Phase::Watch;
			return phase_ == Phase::Done;
		}
		case Phase::Done:
			return true;
	}
	return true;
}

}
