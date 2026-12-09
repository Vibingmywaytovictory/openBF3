#include "smoke_sight_check.h"

#include "level_session.h"

#include "bf3/core/gameplay/kit_def.h"
#include "bf3/core/util/format.h"
#include "bf3/host/client_session.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/kits.h"
#include "bf3/host/level_load.h"
#include "bf3/host/loadout.h"
#include "bf3/host/presentation_weapon.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/command.h"
#include "bf3/sim/spotting.h"
#include "bf3/sim/weapons/weapon_sim.h"

#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace bf3::godot_side {

using namespace godot;
using bf3::core::fmt;
namespace sw = bf3::sim::weapons;

namespace {

constexpr std::string_view kSmokeRound = "weapons/gadgets/m320/u_m320_smk";
constexpr double kScreenTimeout = 60.0;
constexpr double kDeployTimeout = 30.0;
constexpr double kFirstDeployPress = 1.0;
constexpr double kDeployPressEvery = 2.0;
constexpr double kSelectTimeout = 10.0;
constexpr double kPlaceSettle = 0.2;
constexpr double kFireHold = 0.3;
constexpr double kCaptureAfter = 3.0;
constexpr double kCloudSeconds = 4.0;
constexpr float kAimAhead = 7.0f;
constexpr float kMateAhead = 9.0f;
constexpr float kEnemyAhead = 12.0f;
constexpr float kEyeHeight = 1.6f;
constexpr float kLaneLength = 13.0f;
constexpr std::array<float, 2> kLaneHeights{ 0.1f, 1.2f };
constexpr int kLaneHeadings = 8;
constexpr uint8_t kAssault = uint8_t(host::KitRole::Assault);
constexpr size_t kGadget1 = size_t(core::gameplay::WeaponSlot::Gadget1);

}

SmokeSightRun::SmokeSightRun(std::string p_shot) : shot_(std::move(p_shot)) {}

void SmokeSightRun::row(const std::string &p_name, bool p_pass, const std::string &p_detail) {
	++rows_;
	failures_ += p_pass ? 0 : 1;
	UtilityFunctions::print(
			String::utf8(("SMOKE SIGHT ROW " + p_name + " " + (p_pass ? "PASS" : "FAIL") + " " + p_detail).c_str()));
}

void SmokeSightRun::enter(Phase p_phase) {
	phase_ = p_phase;
	t_ = 0.0;
	next_press_ = 0.0;
}

bool SmokeSightRun::fail(const std::string &p_name, const std::string &p_detail) {
	row(p_name, false, p_detail);
	phase_ = Phase::Done;
	return true;
}

bool SmokeSightRun::clear_lane(const SmokeSightInputs &p_in, float p_yaw) const {
	if (p_in.world == nullptr) {
		return false;
	}
	const sim::Vec3 d{ std::sin(p_yaw) * kLaneLength, 0.0f, std::cos(p_yaw) * kLaneLength };
	return std::none_of(kLaneHeights.begin(), kLaneHeights.end(), [&](float p_h) {
		return p_in.world->ray({ feet_[0], feet_[1] + p_h, feet_[2] }, d, sim::query_mask::kCollision, nullptr);
	});
}

void SmokeSightRun::place(Bf3LevelSession &r_session, const SmokeSightInputs &p_in, uint8_t p_slot, float p_ahead) {
	host::ClientSession *client = r_session.client();
	if (client == nullptr) {
		return;
	}
	net::DebugRequest q;
	q.kind = net::DebugKind::SpawnTarget;
	q.id = ++request_id_;
	q.slot = p_slot;
	q.position = { feet_[0] + std::sin(yaw_) * p_ahead, feet_[1], feet_[2] + std::cos(yaw_) * p_ahead };
	sim::StaticHit floor;
	if (p_in.world != nullptr &&
			p_in.world->ray({ q.position[0], q.position[1] + 1.5f, q.position[2] }, { 0.0f, -4.0f, 0.0f },
					sim::query_mask::kMovement, &floor)) {
		q.position[1] = q.position[1] + 1.5f - 4.0f * floor.fraction;
	}
	q.yaw = uint16_t(sim::quantize_yaw(yaw_));
	q.pose = sim::Pose::Stand;
	client->send_debug(q);
}

bool SmokeSightRun::step(Bf3LevelSession &r_session, const SmokeSightInputs &p_in, double p_delta) {
	const host::PresentationFrame &f = r_session.frame();
	InputMapper &mapper = r_session.mapper();
	t_ += p_delta;
	switch (phase_) {
		case Phase::WaitScreen: {
			const bool in_round = f.match_valid && f.match.phase == net::MatchPhase::InRound;
			if (!in_round || !p_in.spawn_screen || p_in.alive) {
				return t_ > kScreenTimeout ? fail("spawn_screen", fmt("no spawn screen after %.0f s", kScreenTimeout))
										   : false;
			}
			uint8_t team = f.own_team;
			for (size_t i = 0; i < f.player_count && i < f.players.size() && team == 0; ++i) {
				team = f.players[i].slot == f.stats.slot ? f.players[i].team : uint8_t(0);
			}
			if (team == 0) {
				return t_ > kScreenTimeout
						? fail("loadout",
								  fmt("no team for own slot %u after %.0f s", unsigned(f.stats.slot), kScreenTimeout))
						: false;
			}
			host::ClientSession *client = r_session.client();
			const host::LoadoutKit *kit = p_in.level != nullptr && p_in.level->gunplay != nullptr
					? p_in.level->gunplay->loadouts.kit(team, kAssault)
					: nullptr;
			if (client == nullptr || kit == nullptr) {
				return fail("loadout", fmt("no client or no assault kit for team %u", unsigned(team)));
			}
			const auto item = std::find_if(kit->slots[kGadget1].begin(), kit->slots[kGadget1].end(),
					[](const host::LoadoutItem &i) { return i.unlock == kSmokeRound; });
			if (item == kit->slots[kGadget1].end()) {
				return fail("loadout", "the assault kit's gadget slot offers no M320 smoke round");
			}
			smoke_def_ = item->def;
			team_ = team;
			mapper.set_scripted(true);
			mapper.release_all();
			mapper.script_press(InputMapper::TdmAction(uint8_t(InputMapper::TdmAction::Kit1) + kAssault));
			net::LoadoutRequest request;
			request.kit = kAssault;
			request.items[kGadget1] = item->identifier;
			client->send_loadout_request(request);
			enter(Phase::Deploying);
			next_press_ = kFirstDeployPress;
			return false;
		}
		case Phase::Deploying: {
			if (!p_in.alive) {
				if (p_in.spawn_screen && t_ >= next_press_) {
					p_in.deploy();
					next_press_ = t_ + kDeployPressEvery;
				}
				return t_ > kDeployTimeout ? fail("deploy", fmt("not alive %.0f s after the kit", kDeployTimeout))
										   : false;
			}
			for (size_t i = 0; i < f.player_count && i < f.players.size(); ++i) {
				const net::PlayerRow &p = f.players[i];
				if (!p.bot || p.slot == p_in.own_slot) {
					continue;
				}
				if (p.team == team_ && mate_ == 0xFF) {
					mate_ = p.slot;
				} else if (p.team != team_ && p.team != 0 && enemy_ == 0xFF) {
					enemy_ = p.slot;
				}
			}
			if (mate_ == 0xFF || enemy_ == 0xFF) {
				return t_ > kDeployTimeout ? fail("bots", "no teammate bot and enemy bot in the player list") : false;
			}
			feet_ = f.own_curr.position;
			yaw_ = mapper.view().yaw;
			bool lane = false;
			for (int k = 0; k < kLaneHeadings && !lane; ++k) {
				const float yaw = yaw_ + float(k) * 6.2831853f / float(kLaneHeadings);
				if (clear_lane(p_in, yaw)) {
					yaw_ = yaw;
					lane = true;
				}
			}
			if (!lane) {
				return fail("lane",
						fmt("no heading of %d with clear rays to %.0f m at the spawn", kLaneHeadings,
								double(kLaneLength)));
			}
			const sim::Vec3 dir{ std::sin(yaw_), 0.0f, std::cos(yaw_) };
			eye_ = { feet_[0], feet_[1] + kEyeHeight, feet_[2] };
			aim_ = { feet_[0] + dir[0] * kAimAhead, feet_[1], feet_[2] + dir[2] * kAimAhead };
			mapper.script_face(eye_, aim_);
			mapper.script_select(uint8_t(kGadget1));
			enter(Phase::Select);
			return false;
		}
		case Phase::Select: {
			mapper.script_face(eye_, aim_);
			const bool held = p_in.weapon != nullptr && p_in.weapon->valid && p_in.weapon->def == smoke_def_ &&
					p_in.weapon->phase == sw::WeaponPhase::Ready;
			if (!held) {
				return t_ > kSelectTimeout
						? fail("select",
								  fmt("the M320 smoke round (def %u) is not held and ready %.0f s after "
									  "selecting the gadget slot",
										  unsigned(smoke_def_), kSelectTimeout))
						: false;
			}
			place(r_session, p_in, mate_, kMateAhead);
			place(r_session, p_in, enemy_, kEnemyAhead);
			enter(Phase::Place);
			return false;
		}
		case Phase::Place: {
			mapper.script_face(eye_, aim_);
			if (host::ClientSession *client = r_session.client()) {
				net::DebugReport report;
				while (client->take_debug_report(report)) {
					++reports_;
					placed_ok_ += report.ok ? 1u : 0u;
				}
			}
			if (t_ < kPlaceSettle) {
				return false;
			}
			if (placed_ok_ < 2) {
				return t_ > kSelectTimeout
						? fail("place", fmt("%u of 2 bot placements confirmed (%u reports)", placed_ok_, reports_))
						: false;
			}
			detonations_before_ = p_in.fx_detonations ? p_in.fx_detonations() : 0;
			particles_before_ = p_in.fx_particles ? p_in.fx_particles() : 0;
			mapper.script_hold(InputMapper::WeaponAction::Fire, true);
			enter(Phase::Fire);
			return false;
		}
		case Phase::Fire: {
			mapper.script_face(eye_, aim_);
			if (t_ < kFireHold) {
				return false;
			}
			mapper.script_hold(InputMapper::WeaponAction::Fire, false);
			enter(Phase::Cloud);
			return false;
		}
		case Phase::Cloud: {
			unspotted_ = unspotted_ || f.spots[mate_].state == sim::spotting::SpotState::Unspottable;
			enemy_unspotted_ = enemy_unspotted_ || f.spots[enemy_].state == sim::spotting::SpotState::Unspottable;
			if (t_ >= kCaptureAfter && next_press_ == 0.0) {
				next_press_ = t_;
				const bool saved = !shot_.empty() && p_in.shot && p_in.shot(shot_);
				row("capture", saved,
						saved ? "the view 3 s after the shot, on the impact point with the bots placed behind it, "
								"saved to " +
										shot_
							  : "no capture saved (path '" + shot_ + "')");
			}
			mapper.script_face(eye_, aim_);
			if (t_ < kCloudSeconds) {
				return false;
			}
			const uint64_t detonations = p_in.fx_detonations ? p_in.fx_detonations() : 0;
			row("effect", detonations > detonations_before_,
					fmt("%llu detonation effects started on the client since the shot; live particles %u before, %u "
						"now",
							(unsigned long long)(detonations - detonations_before_), particles_before_,
							p_in.fx_particles ? p_in.fx_particles() : 0u));
			row("unspot", unspotted_ && !enemy_unspotted_,
					fmt("teammate bot %u %s Unspottable, enemy bot %u %s, after the smoke round landed %.0f m ahead "
						"(notes R16-GD-smoke B)",
							unsigned(mate_), unspotted_ ? "went" : "never went", unsigned(enemy_),
							enemy_unspotted_ ? "went Unspottable" : "kept his state", double(kAimAhead)));
			mapper.release_all();
			phase_ = Phase::Done;
			return true;
		}
		case Phase::Done:
			return true;
	}
	return true;
}

}
