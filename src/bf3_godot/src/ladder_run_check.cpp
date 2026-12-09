#include "ladder_run_check.h"

#include "level_session.h"

#include "bf3/core/util/format.h"
#include "bf3/host/client_session.h"
#include "bf3/host/level_load.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/command.h"
#include "bf3/sim/ladder.h"
#include "bf3/sim/vault.h"

#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>

namespace bf3::godot_side {

using namespace godot;
using bf3::core::fmt;
using bf3::core::vec::horizontal_distance;

namespace {

constexpr double kAliveTimeout = 90.0;
constexpr double kArriveTimeout = 10.0;
constexpr double kClimbTimeout = 15.0;
constexpr double kSprintTimeout = 4.0;
constexpr double kDiveTimeout = 4.0;
constexpr float kArriveXz = 0.25f;
constexpr float kArriveY = 0.5f;
constexpr float kStartOut = 1.5f;
constexpr float kTopReach = 0.2f;
constexpr float kDiveLeast = 2.9f;
constexpr float kShotAt[] = { 0.3f, 0.7f };
}

LadderRunCheck::LadderRunCheck(std::string p_shots) : shots_(std::move(p_shots)) {}

void LadderRunCheck::row(const std::string &p_name, bool p_pass, const std::string &p_detail) {
	++rows_;
	failures_ += p_pass ? 0 : 1;
	UtilityFunctions::print(
			String::utf8(("LADDER RUN ROW " + p_name + " " + (p_pass ? "PASS" : "FAIL") + " " + p_detail).c_str()));
}

void LadderRunCheck::teleport(host::ClientSession &r_client, float p_yaw) {
	net::DebugRequest q;
	q.kind = net::DebugKind::Teleport;
	q.id = ++request_id_;
	q.position = start_;
	q.yaw = sim::quantize_yaw(p_yaw);
	r_client.send_debug(q);
}

bool LadderRunCheck::arrived(const sim::Vec3 &p_at) const {
	return horizontal_distance(p_at, start_) <= kArriveXz && std::fabs(p_at[1] - start_[1]) <= kArriveY;
}

void LadderRunCheck::shoot(const LadderRunInputs &p_in, const char *p_name) {
	if (!shots_.empty() && p_in.shot) {
		(void)p_in.shot(shots_ + "/" + p_name + ".png");
	}
}

bool LadderRunCheck::step(Bf3LevelSession &r_session, const LadderRunInputs &p_in, double p_delta) {
	const host::PresentationFrame &f = r_session.frame();
	InputMapper &mapper = r_session.mapper();
	const sim::SoldierState &own = f.own_curr;
	switch (phase_) {
		case Phase::WaitAlive: {
			waited_ += p_delta;
			const bool in_round = f.match_valid && f.match.phase == net::MatchPhase::InRound;
			const sim::CollisionWorld *world = r_session.collision_world();
			const std::shared_ptr<const host::SharedLevel> level = r_session.shared_level();
			if (!p_in.alive || !in_round || world == nullptr || level == nullptr) {
				if (waited_ > kAliveTimeout) {
					row("alive_in_round", false, fmt("after %.0f s: not alive in a round", kAliveTimeout));
					phase_ = Phase::Done;
					return true;
				}
				return false;
			}
			const size_t count = level->ladders != nullptr ? level->ladders->volumes().size() : 0;
			row("ladders", count > 0, fmt("%zu ladders on the level", count));
			if (count == 0) {
				phase_ = Phase::Done;
				return true;
			}
			const sim::LadderVolume &v = level->ladders->volumes()[0];
			const float reach = level->motor.radius + 0.5f * (v.max[2] - v.min[2]) + kStartOut;
			sim::Vec3 probe = v.origin;
			for (size_t k = 0; k < 3; ++k) {
				probe[k] += v.out[k] * reach + v.up[k] * (v.min[1] + 1.0f);
			}
			sim::StaticHit hit;
			const bool ground = world->ground_below(probe, 3.0f, sim::query_mask::kMovement, &hit);
			row("start", ground,
					fmt("ground in front of the ladder at (%.2f, %.2f, %.2f)", double(probe[0]), double(probe[1]),
							double(probe[2])));
			if (!ground) {
				phase_ = Phase::Done;
				return true;
			}
			start_ = hit.position;
			start_[1] += level->motor.tuning.character_padding;
			yaw_ = std::atan2(-v.out[0], -v.out[2]);
			top_ = sim::ladder_top(v);
			base_ = start_[1];
			mapper.set_scripted(true);
			mapper.release_all();
			mapper.set_free_camera(false);
			r_session.cameras().set_free(false);
			t_ = 0.0;
			phase_ = Phase::Arrive;
			return false;
		}
		case Phase::Arrive:
		case Phase::Return: {
			t_ += p_delta;
			const float yaw = phase_ == Phase::Arrive ? yaw_ : yaw_ + sim::kPi;
			mapper.script_view(yaw, 0.0f);
			if (host::ClientSession *client = r_session.client()) {
				teleport(*client, yaw);
			}
			if (!arrived(own.position) || own.mode != sim::MoveMode::OnGround) {
				if (t_ > kArriveTimeout) {
					row(phase_ == Phase::Arrive ? "placed" : "returned", false,
							fmt("%.2f m from the start after %.0f s", double(horizontal_distance(own.position, start_)),
									kArriveTimeout));
					phase_ = Phase::Done;
					return true;
				}
				return false;
			}
			t_ = 0.0;
			phase_ = phase_ == Phase::Arrive ? Phase::Climb : Phase::Sprint;
			return false;
		}
		case Phase::Climb: {
			t_ += p_delta;
			mapper.script_view(yaw_, 0.0f);
			mapper.script_hold(InputAction::Forward, true);
			climb_frames_ += own.mode == sim::MoveMode::Climbing ? 1 : 0;
			const float share = (own.position[1] - base_) / std::max(top_ - base_, 0.01f);
			if (climb_shots_ < std::size(kShotAt) && own.mode == sim::MoveMode::Climbing &&
					share >= kShotAt[climb_shots_]) {
				shoot(p_in, climb_shots_ == 0 ? "climb_low" : "climb_high");
				++climb_shots_;
			}
			const bool top =
					own.mode == sim::MoveMode::OnGround && climb_frames_ > 0 && own.position[1] >= top_ - kTopReach;
			if (!top && t_ <= kClimbTimeout) {
				return false;
			}
			mapper.script_hold(InputAction::Forward, false);
			shoot(p_in, "climb_top");
			row("climbs", climb_frames_ > 0, fmt("%u frames in the Climbing move mode", climb_frames_));
			row("reaches_top", top,
					fmt("after %.1f s: move mode %u, feet at %.2f m, the ladder top at %.2f m", t_, unsigned(own.mode),
							double(own.position[1]), double(top_)));
			t_ = 0.0;
			phase_ = Phase::Return;
			return false;
		}
		case Phase::Sprint: {
			t_ += p_delta;
			mapper.script_view(yaw_ + sim::kPi, 0.0f);
			mapper.script_hold(InputAction::Forward, true);
			mapper.script_hold(InputAction::Sprint, true);
			const bool sprinting = (own.flags & sim::soldier_flags::kSprinting) != 0 &&
					std::hypot(own.velocity[0], own.velocity[2]) >= 6.0f;
			if (sprinting) {
				press_at_ = own.position;
				mapper.script_press(InputAction::Prone);
				t_ = 0.0;
				phase_ = Phase::Dive;
				return false;
			}
			if (t_ > kSprintTimeout) {
				row("sprints", false, fmt("no full sprint after %.0f s", kSprintTimeout));
				phase_ = Phase::Done;
				return true;
			}
			return false;
		}
		case Phase::Dive: {
			t_ += p_delta;
			mapper.script_view(yaw_ + sim::kPi, 0.0f);
			mapper.script_hold(InputAction::Forward, false);
			mapper.script_hold(InputAction::Sprint, false);
			const bool diving =
					own.mode == sim::MoveMode::AnimationControlled && own.vault.kind == sim::kSprintToProneMove;
			dive_frames_ += diving ? 1 : 0;
			if (diving && !dive_shot_) {
				shoot(p_in, "dive");
				dive_shot_ = true;
			}
			const float moved = horizontal_distance(own.position, press_at_);
			const bool done = dive_frames_ > 0 && own.mode == sim::MoveMode::OnGround &&
					std::hypot(own.velocity[0], own.velocity[2]) <= 0.0f;
			if (!done && t_ <= kDiveTimeout) {
				return false;
			}
			shoot(p_in, "dive_end");
			row("dives", dive_frames_ > 0 && own.pose == sim::Pose::Prone && moved >= kDiveLeast,
					fmt("%u frames diving, pose %u, %.2f m from the prone press", dive_frames_, unsigned(own.pose),
							double(moved)));
			mapper.script_press(InputAction::Prone);
			phase_ = Phase::Done;
			return true;
		}
		case Phase::Done:
			return true;
	}
	return true;
}

}
