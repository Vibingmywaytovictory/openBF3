#include "tree_hits_check.h"

#include "godot_util.h"
#include "level_session.h"

#include "bf3/core/gameplay/tree_break.h"
#include "bf3/core/gameplay/tree_rig.h"
#include "bf3/host/client_session.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/presented_vehicle.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/vehicles/vehicle_armament.h"

#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace bf3::godot_side {

namespace {

namespace gp = bf3::core::gameplay;

// WHY: the hits wait a second of play so the listen server has the client's slot and its trees set up.
constexpr double kTreeHitsDelay = 1.0;
// WHY: a hit tied to a view goes out a second before that view's shot, so the shot shows the hit's effects young.
constexpr double kTreeHitsViewLead = 1.0;
constexpr double kTreeHitsTellEvery = 1.0;
constexpr uint32_t kTreeHitsShots = 6;

float ram_angle(float p_a) {
	while (p_a > sim::kPi) {
		p_a -= sim::kTwoPi;
	}
	while (p_a < -sim::kPi) {
		p_a += sim::kTwoPi;
	}
	return p_a;
}

float ram_flat(const sim::Vec3 &p_a, const sim::Vec3 &p_b) {
	const float dx = p_a[0] - p_b[0], dz = p_a[2] - p_b[2];
	return std::sqrt(dx * dx + dz * dz);
}

float ram_speed(const sim::Vec3 &p_v) {
	return std::sqrt(p_v[0] * p_v[0] + p_v[1] * p_v[1] + p_v[2] * p_v[2]);
}

sim::Vec3 ram_offset(const sim::Vec3 &p_v, float p_x, float p_y, float p_z) {
	return sim::Vec3{ p_v[0] + p_x, p_v[1] + p_y, p_v[2] + p_z };
}

float ram_yaw(const std::array<float, 4> &p_q) {
	return std::atan2(2.0f * (p_q[0] * p_q[2] + p_q[3] * p_q[1]), 1.0f - 2.0f * (p_q[0] * p_q[0] + p_q[1] * p_q[1]));
}

const host::PresentedVehicle *ram_vehicle(const host::PresentationFrame &p_frame, uint16_t p_spawner) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		if (p_frame.vehicles[i].spawner == p_spawner) {
			return &p_frame.vehicles[i];
		}
	}
	return nullptr;
}

// WHY: the vehicle needs flat clear ground from 4 m before the tree to 8 m past it, clear of every static body but the
// tree's own and of the other parked vehicles.
bool ram_lane_clear(const sim::CollisionWorld &p_world, const sim::Vec3 &p_from, const sim::Vec3 &p_tree,
		uint32_t p_object, std::span<const sim::Vec3> p_others) {
	const float dx = p_tree[0] - p_from[0], dz = p_tree[2] - p_from[2];
	const float reach = std::sqrt(dx * dx + dz * dz);
	if (reach < 1.0f) {
		return false;
	}
	const sim::Vec3 d{ dx / reach, 0.0f, dz / reach };
	for (const sim::Vec3 &o : p_others) {
		const float along = (o[0] - p_from[0]) * d[0] + (o[2] - p_from[2]) * d[2];
		const float side = std::fabs((o[0] - p_from[0]) * d[2] - (o[2] - p_from[2]) * d[0]);
		if (along > 2.0f && along < reach + 10.0f && side < 5.0f) {
			return false;
		}
	}
	float last = p_from[1];
	for (float s = 4.0f; s <= reach + 8.0f; s += 2.0f) {
		sim::StaticHit ground;
		const sim::Vec3 at{ p_from[0] + s * d[0], p_from[1], p_from[2] + s * d[2] };
		if (!p_world.ground_below(ram_offset(at, 0.0f, 4.0f, 0.0f), 10.0f, sim::query_mask::kCollision, &ground) ||
				ground.normal[1] < 0.9f || std::fabs(ground.position[1] - last) > 0.7f) {
			return false;
		}
		last = ground.position[1];
		if (std::fabs(s - reach) < 3.0f) {
			continue;
		}
		if (ground.object == p_object ||
				p_world.overlap_box(ram_offset(ground.position, 0.0f, 1.6f, 0.0f), { 2.0f, 1.0f, 2.0f },
						std::atan2(d[0], d[2]), sim::query_mask::kCollision)) {
			return false;
		}
	}
	return true;
}

}

TreeHitsRun::TreeHitsRun(const std::string &p_spec) {
	std::stringstream ss(p_spec);
	std::string item;
	while (std::getline(ss, item, '|')) {
		const size_t at = item.find('@');
		Hit h;
		const std::string kind = at == std::string::npos ? std::string() : item.substr(0, at);
		if (kind == "shell") {
			h.kind = Kind::Shell;
		} else if (kind == "ram") {
			h.kind = Kind::Ram;
		} else if (kind == "uproot") {
			h.kind = Kind::Uproot;
		} else if (kind != "shots") {
			error_ = "--tree-hits: '" + item + "' is not shots, shell, ram or uproot";
			return;
		}
		const size_t view = item.find('>');
		if (view != std::string::npos) {
			h.view = item.substr(view + 1);
		}
		if ((view != std::string::npos && h.view.empty()) ||
				std::sscanf(item.c_str() + at + 1, "%f,%f,%f", &h.at[0], &h.at[1], &h.at[2]) != 3) {
			error_ = "--tree-hits: '" + item + "' is not shots, shell, ram or uproot @x,y,z, with an optional >view";
			return;
		}
		hits_.push_back(h);
	}
}

// WHY: the shell is the level's vehicle weapon with the strongest ShockwaveImpulse and the shots are the M416's,
// the two R15-VG-break-vectors names.
void TreeHitsRun::step(host::ClientSession *p_client, const host::PresentationFrame &p_frame,
		std::span<const gp::WeaponDef> p_defs, std::span<const gp::WeaponDef> p_vehicle_defs, double p_delta,
		const ViewClock &p_seconds_to_view) {
	if (p_client == nullptr) {
		return;
	}
	net::DebugReport report;
	while (next_hit_ > 0 && p_client->take_debug_report(report)) {
		godot::UtilityFunctions::print(to_godot("[tree hits] " + report.text));
	}
	if (sent_) {
		since_told_ += p_delta;
		if (since_told_ >= kTreeHitsTellEvery &&
				(p_frame.tree_break_total != breaks_told_ || p_frame.tree_part_total != poses_told_)) {
			since_told_ = 0.0;
			breaks_told_ = p_frame.tree_break_total;
			poses_told_ = p_frame.tree_part_total;
			std::array<uint32_t, 4> kinds{};
			const uint32_t held = std::min<uint32_t>(breaks_told_, uint32_t(host::kMaxPresentedTreeBreaks));
			for (uint32_t i = breaks_told_ - held; i < breaks_told_; ++i) {
				++kinds[size_t(p_frame.tree_breaks[i % host::kMaxPresentedTreeBreaks].kind) % kinds.size()];
			}
			godot::UtilityFunctions::print(to_godot("[tree hits] the client holds " +
					std::to_string(kinds[size_t(net::TreeBreakKind::Break)]) + " breaks, " +
					std::to_string(kinds[size_t(net::TreeBreakKind::Rip)]) + " rips, " +
					std::to_string(kinds[size_t(net::TreeBreakKind::Split)]) + " splits, " +
					std::to_string(kinds[size_t(net::TreeBreakKind::Uproot)]) + " uproots and " +
					std::to_string(poses_told_) + " part poses from the server"));
		}
		return;
	}
	// WHY: the server takes a tree hit from any joined peer, so a client that has not spawned still sends.
	if (!p_client->stats().connected) {
		return;
	}
	waited_ += p_delta;
	if (waited_ < kTreeHitsDelay) {
		return;
	}
	uint32_t shell = UINT32_MAX;
	for (size_t i = 0; i < p_vehicle_defs.size(); ++i) {
		const gp::Explosion &x = p_vehicle_defs[i].projectile.explosion;
		if (x.present &&
				(shell == UINT32_MAX ||
						x.shockwave_impulse > p_vehicle_defs[shell].projectile.explosion.shockwave_impulse)) {
			shell = uint32_t(i);
		}
	}
	uint32_t rifle = UINT32_MAX;
	for (size_t i = 0; i < p_defs.size() && rifle == UINT32_MAX; ++i) {
		if (p_defs[i].blueprint_name.find("M416") != std::string::npos) {
			rifle = uint32_t(i);
		}
	}
	for (; next_hit_ < hits_.size(); ++next_hit_) {
		const Hit &h = hits_[next_hit_];
		if (!h.view.empty()) {
			const std::optional<double> left = p_seconds_to_view ? p_seconds_to_view(h.view) : std::nullopt;
			if (!left || *left > kTreeHitsViewLead) {
				return;
			}
		}
		const bool shell_hit = h.kind == Kind::Shell;
		const bool ram = h.kind == Kind::Ram;
		const bool uproot = h.kind == Kind::Uproot;
		if ((shell_hit && shell == UINT32_MAX) || (h.kind == Kind::Shots && rifle == UINT32_MAX)) {
			godot::UtilityFunctions::print(to_godot(std::string("[tree hits] no ") + (shell_hit ? "shell" : "M416")));
			continue;
		}
		const uint32_t rounds = h.kind == Kind::Shots ? kTreeHitsShots : 1u;
		for (uint32_t round = 0; round < rounds; ++round) {
			net::DebugRequest q;
			q.kind = net::DebugKind::TreeHit;
			q.id = ++next_id_;
			q.position = h.at;
			q.index = shell_hit ? uint32_t(p_defs.size()) + shell : (ram || uproot ? 0u : rifle);
			q.yaw = shell_hit ? 0 : (ram ? 2 : (uproot ? 3 : 1));
			q.ticks = 1;
			p_client->send_debug(q);
		}
		const char *name = shell_hit ? "shell" : (ram ? "ram" : (uproot ? "uproot" : "shots"));
		godot::UtilityFunctions::print(to_godot(std::string("[tree hits] sent ") + name +
				(h.view.empty() ? std::string() : " before the view " + h.view)));
	}
	sent_ = true;
}

TreeRamRun::TreeRamRun(std::string p_shots) : shots_(std::move(p_shots)) {}

void TreeRamRun::fail(const std::string &p_why) {
	failures_ = 1;
	finished_ = true;
	phase_ = Phase::Done;
	godot::UtilityFunctions::print(to_godot("[tree ram] FAIL: " + p_why));
}

bool TreeRamRun::pick(Bf3LevelSession &r_session, const host::PresentationFrame &p_frame) {
	const std::shared_ptr<const host::SharedLevel> level = r_session.shared_level();
	const sim::CollisionWorld *world = r_session.collision_world();
	if (!level || !level->trees || !level->vehicles || world == nullptr) {
		return false;
	}
	const gp::LevelTrees &trees = *level->trees;
	const host::LevelVehicles &lv = *level->vehicles;
	float best_score = 1.0e9f;
	for (size_t vi = 0; vi < p_frame.vehicle_count && vi < p_frame.vehicles.size(); ++vi) {
		const host::PresentedVehicle &v = p_frame.vehicles[vi];
		if (v.spawner >= lv.spawners.size() || v.occupants[0] != net::kNoVehicleOccupant) {
			continue;
		}
		const host::LevelVehicleKind &kind = lv.kinds[lv.spawners[v.spawner].kind];
		if (kind.model == nullptr || !(host::land_tracked(*kind.model) || host::land_jeep(*kind.model)) ||
				sim::vehicles::hull_up_y(v.rotation) < 0.98f || ram_speed(v.linear_velocity) > 0.05f) {
			continue;
		}
		const bool tracked = host::land_tracked(*kind.model);
		std::vector<sim::Vec3> others;
		for (size_t oi = 0; oi < p_frame.vehicle_count && oi < p_frame.vehicles.size(); ++oi) {
			if (p_frame.vehicles[oi].spawner != v.spawner) {
				others.push_back(p_frame.vehicles[oi].com_position);
			}
		}
		const float yaw = ram_yaw(v.rotation);
		for (size_t t = 0; t < trees.trees.size(); ++t) {
			const gp::TreePlacement &placed = trees.trees[t];
			const std::shared_ptr<const gp::TreeRig> &rig = trees.rigs[placed.rig];
			const std::optional<gp::TreeBreakData> &data = trees.breaks[placed.rig];
			if (rig == nullptr || !data || data->constraint_stem_b1 || gp::tree_breakable_nodes(*rig).empty() ||
					placed.rig >= trees.effects.size() || trees.effects[placed.rig].collision.empty()) {
				continue;
			}
			const sim::Vec3 base = placed.transform.trans;
			const float r = ram_flat(v.com_position, base);
			if (r < 12.0f || r > 70.0f) {
				continue;
			}
			const float bearing = ram_angle(std::atan2(base[0] - v.com_position[0], base[2] - v.com_position[2]) - yaw);
			if (std::fabs(bearing) > 60.0f * bf3::core::kDegToRadF ||
					!ram_lane_clear(*world, v.com_position, base, uint32_t(trees.objects[t]), others)) {
				continue;
			}
			// WHY: the scripted throttle is frame-timed, so a tree beside the target can be clipped on some runs. The aim is
			// shifted away from the nearest side tree, and both sides must clear the hull by 2.4 m.
			const float dir_x = (base[0] - v.com_position[0]) / r;
			const float dir_z = (base[2] - v.com_position[2]) / r;
			float left = 1.0e9f, right = 1.0e9f;
			for (size_t o = 0; o < trees.trees.size(); ++o) {
				if (o == t) {
					continue;
				}
				const sim::Vec3 &other = trees.trees[o].transform.trans;
				const float dx = other[0] - v.com_position[0], dz = other[2] - v.com_position[2];
				const float along = dx * dir_x + dz * dir_z;
				if (along < r - 4.0f || along > r + 8.0f) {
					continue;
				}
				const float side = dx * dir_z - dz * dir_x;
				if (side >= 0.0f) {
					left = std::min(left, side);
				} else {
					right = std::min(right, -side);
				}
			}
			const float shift = left > 1.0e8f && right > 1.0e8f ? 0.0f : (left <= right ? -0.9f : 0.9f);
			if (left - shift < 2.4f || right + shift < 2.4f) {
				continue;
			}
			const float score = std::fabs(bearing) * 57.3f + r * 0.1f + (tracked ? 0.0f : 200.0f);
			if (score < best_score) {
				best_score = score;
				spawner_ = v.spawner;
				tree_ = t;
				tree_object_ = uint32_t(trees.objects[t]);
				target_ = base;
				aim_ = sim::Vec3{ base[0] + dir_z * shift, base[1], base[2] - dir_x * shift };
				lane_reach_ = r;
				lane_dir_ = sim::Vec3{ dir_x, 0.0f, dir_z };
				beside_ = sim::Vec3{ v.com_position[0] + 0.6f * kind.entry_radius, v.com_position[1] + 0.5f,
					v.com_position[2] };
			}
		}
	}
	if (spawner_ == 0xFFFF) {
		return false;
	}
	char line[256];
	std::snprintf(line, sizeof(line),
			"[tree ram] lane: spawner %u into tree %zu (object %u) at (%.2f %.2f %.2f), %.1f m, %.1f m clear",
			unsigned(spawner_), tree_, tree_object_, double(target_[0]), double(target_[1]), double(target_[2]),
			double(lane_reach_), double(lane_reach_));
	godot::UtilityFunctions::print(to_godot(line));
	return true;
}

void TreeRamRun::step(Bf3LevelSession &r_session, const TreeRamInputs &p_in, double p_delta) {
	if (finished_) {
		return;
	}
	t_ += p_delta;
	phase_t_ += p_delta;
	const host::PresentationFrame &f = r_session.frame();
	InputMapper &mapper = r_session.mapper();
	host::ClientSession *client = r_session.client();
	if (client == nullptr) {
		return;
	}
	if (phase_ != Phase::Capture) {
		mapper.set_free_camera(false);
	}
	mapper.set_scripted(true);
	switch (phase_) {
		case Phase::Wait: {
			if (t_ > 90.0) {
				fail("no live round within 90 s");
				return;
			}
			if (!p_in.alive || !f.valid || !f.match_valid || f.match.phase != net::MatchPhase::InRound ||
					f.vehicle_count == 0) {
				return;
			}
			mapper.release_all();
			if (!pick(r_session, f)) {
				if (t_ > 60.0) {
					fail("no parked drivable vehicle with a clear lane to a breakable tree");
				}
				return;
			}
			net::DebugRequest q;
			q.kind = net::DebugKind::Teleport;
			q.id = ++request_id_;
			q.position = beside_;
			q.yaw = sim::quantize_yaw(-0.5f * sim::kPi);
			client->send_debug(q);
			phase_ = Phase::Teleport;
			phase_t_ = 0.0;
			return;
		}
		case Phase::Teleport: {
			const sim::Vec3 &own = f.own_curr.position;
			if ((phase_t_ > 0.4 && ram_flat(own, beside_) < 1.0f) || phase_t_ > 2.0) {
				phase_ = Phase::Walk;
				phase_t_ = 0.0;
			}
			return;
		}
		case Phase::Walk: {
			const host::PresentedVehicle *v = ram_vehicle(f, spawner_);
			if (v == nullptr) {
				fail("the picked vehicle went away");
				return;
			}
			const sim::Vec3 &own = f.own_curr.position;
			mapper.script_face(sim::Vec3{ own[0], own[1] + 1.6f, own[2] }, v->com_position);
			if (f.own_enter_target && *f.own_enter_target == spawner_) {
				mapper.script_hold(InputMapper::VehicleAction::Use, true);
				use_held_ = true;
				use_hold_ = 0.0;
				phase_ = Phase::Enter;
				phase_t_ = 0.0;
				return;
			}
			if (phase_t_ > 6.0) {
				fail("no enter prompt for the picked vehicle");
			}
			return;
		}
		case Phase::Enter: {
			use_hold_ += p_delta;
			if (use_hold_ >= 0.3 && use_held_) {
				mapper.script_hold(InputMapper::VehicleAction::Use, false);
				use_held_ = false;
			}
			bool seated = false;
			for (size_t i = 0; i < f.vehicle_count && i < f.vehicles.size(); ++i) {
				const host::PresentedVehicle &v = f.vehicles[i];
				for (size_t s = 0; s < v.seat_count && s < v.occupants.size(); ++s) {
					if (v.occupants[s] == p_in.own_slot && v.spawner == spawner_) {
						seated = true;
					}
				}
			}
			if (seated && phase_t_ > 0.4) {
				mapper.script_press(InputMapper::VehicleAction::Camera);
				mapper.script_hold(InputMapper::VehicleAction::Throttle, true);
				contacts_seen_ = f.tree_contact_total;
				breaks_before_ = f.tree_break_total;
				contacts_on_tree_ = 0;
				break_seen_ = false;
				drive_time_ = 0.0;
				aligned_ = false;
				phase_ = Phase::Drive;
				phase_t_ = 0.0;
				return;
			}
			if (phase_t_ > 6.0) {
				fail("the use key did not seat the soldier");
			}
			return;
		}
		case Phase::Drive: {
			drive_time_ += p_delta;
			const host::PresentedVehicle *v = ram_vehicle(f, spawner_);
			if (v == nullptr) {
				fail("the driven vehicle went away");
				return;
			}
			bool seated = false;
			for (size_t s = 0; s < v->seat_count && s < v->occupants.size(); ++s) {
				seated = seated || v->occupants[s] == p_in.own_slot;
			}
			if (!seated) {
				fail("the soldier left the vehicle while driving");
				return;
			}
			// WHY: the ram pivots on the spot until aimed at its aim point, then drives the lane; a curved drive from
			// the parked heading otherwise sweeps wide enough to clip a tree beside the target on some runs.
			const float err = ram_angle(std::atan2(aim_[0] - v->com_position[0], aim_[2] - v->com_position[2]) -
					ram_yaw(v->rotation));
			if (!aligned_ && std::fabs(err) < 0.08f) {
				aligned_ = true;
			} else if (aligned_ && std::fabs(err) > 0.2f) {
				aligned_ = false;
			}
			mapper.script_hold(InputMapper::VehicleAction::Throttle, aligned_);
			mapper.script_hold(InputMapper::VehicleAction::SteerLeft, err > 0.02f);
			mapper.script_hold(InputMapper::VehicleAction::SteerRight, err < -0.02f);
			const uint64_t ct = f.tree_contact_total;
			if (ct > contacts_seen_) {
				const uint64_t held = std::min<uint64_t>(ct, host::kMaxPresentedTreeContacts);
				for (uint64_t i = std::max(contacts_seen_, ct - held); i < ct; ++i) {
					const host::PresentedTreeContact &k = f.tree_contacts[i % host::kMaxPresentedTreeContacts];
					if (k.object == tree_object_) {
						++contacts_on_tree_;
						contact_speed_ = std::max(contact_speed_, ram_speed(k.velocity));
					}
				}
				contacts_seen_ = ct;
			}
			for (uint32_t i = 0; i < f.tree_break_total && i < host::kMaxPresentedTreeBreaks; ++i) {
				const net::TreeBreakWire &w = f.tree_breaks[i % host::kMaxPresentedTreeBreaks];
				break_seen_ = break_seen_ || (w.object == tree_object_ && w.kind == net::TreeBreakKind::Break);
			}
			const float past =
					(v->com_position[0] - target_[0]) * lane_dir_[0] + (v->com_position[2] - target_[2]) * lane_dir_[2];
			if (contacts_on_tree_ > 0) {
				mapper.script_hold(InputMapper::VehicleAction::Throttle, false);
				mapper.script_hold(InputMapper::VehicleAction::SteerLeft, false);
				mapper.script_hold(InputMapper::VehicleAction::SteerRight, false);
				mapper.script_hold(InputMapper::VehicleAction::Brake, true);
				const sim::Vec3 side{ -lane_dir_[2], 0.0f, lane_dir_[0] };
				const sim::Vec3 eye{ target_[0] + 10.0f * side[0], target_[1] + 4.5f, target_[2] + 10.0f * side[2] };
				const float look_yaw = std::atan2(target_[0] - eye[0], target_[2] - eye[2]);
				const float look_pitch = -std::atan2(eye[1] - (target_[1] + 1.5f), 10.0f);
				mapper.set_free_camera(true);
				r_session.cameras().set_free(true);
				mapper.script_view(look_yaw, look_pitch);
				r_session.cameras().place_free(
						godot::Vector3(eye[0], eye[1], eye[2]), mapper.free_view().yaw, mapper.free_view().pitch);
				capture_frames_ = 0;
				capture_time_ = 0.0;
				phase_ = Phase::Capture;
				phase_t_ = 0.0;
				return;
			}
			if (past > 8.0f || drive_time_ > 25.0) {
				fail("drove past the tree without an own predicted vehicle contact");
			}
			return;
		}
		case Phase::Capture: {
			++capture_frames_;
			capture_time_ += p_delta;
			for (uint32_t i = 0; i < f.tree_break_total && i < host::kMaxPresentedTreeBreaks; ++i) {
				const net::TreeBreakWire &w = f.tree_breaks[i % host::kMaxPresentedTreeBreaks];
				break_seen_ = break_seen_ || (w.object == tree_object_ && w.kind == net::TreeBreakKind::Break);
			}
			if (capture_time_ >= 0.35 && !shot_saved_) {
				const std::string path = shots_ + "/tree_ram.png";
				if (!p_in.shot || !p_in.shot(path)) {
					fail("screenshot failed: " + path);
					return;
				}
				shot_saved_ = true;
			}
			if ((break_seen_ && shot_saved_ && capture_time_ >= 0.35) || capture_time_ > 4.0) {
				char line[320];
				std::snprintf(line, sizeof(line),
						"[tree ram] spawner %u hit tree %zu (object %u): %llu own contacts (fastest %.2f m/s), "
						"server break %s, shot %s",
						unsigned(spawner_), tree_, tree_object_, (unsigned long long)contacts_on_tree_,
						double(contact_speed_), break_seen_ ? "seen" : "missing",
						shot_saved_ ? "tree_ram.png" : "missing");
				godot::UtilityFunctions::print(to_godot(line));
				if (!break_seen_) {
					fail("the server sent no break wire for the contacted tree");
					return;
				}
				phase_ = Phase::Done;
				finished_ = true;
			}
			return;
		}
		case Phase::Done:
			return;
	}
}
}
