#include "smoke_sight_check.h"

#include "level_session.h"

#include "bf3/core/gameplay/kit_def.h"
#include "bf3/core/util/format.h"
#include "bf3/core/util/text.h"
#include "bf3/fx/simulator.h"
#include "bf3/host/client_session.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/kits.h"
#include "bf3/host/level_load.h"
#include "bf3/host/loadout.h"
#include "bf3/host/presentation_weapon.h"
#include "bf3/net/loopback_ping.h"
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
constexpr double kMoveTimeout = 10.0;
constexpr double kSelectTimeout = 10.0;
constexpr double kPlaceSettle = 0.5;
constexpr double kFireHold = 0.3;
constexpr std::array<double, 3> kCaptureAt{ 1.5, 3.0, 4.5 };
constexpr size_t kGatedCapture = 1;
constexpr double kCloudSeconds = 5.0;
constexpr float kAimAhead = 7.0f;
constexpr float kMateAhead = 9.0f;
constexpr float kEnemyAhead = 12.0f;
constexpr float kChestHeight = 1.2f;
constexpr float kInPlace = 0.75f;
constexpr float kEyeHeight = 1.6f;
constexpr float kLaneLength = 13.0f;
constexpr float kLaneHalfWidth = 1.5f;
constexpr std::array<float, 2> kLaneHeights{ 0.1f, 1.2f };
constexpr int kLaneHeadings = 8;
constexpr uint32_t kHoldTicks = net::kMaxTraceTicks;
constexpr uint8_t kAssault = uint8_t(host::KitRole::Assault);
constexpr size_t kGadget1 = size_t(core::gameplay::WeaponSlot::Gadget1);

float horizontal(const sim::Vec3 &p_a, const sim::Vec3 &p_b) {
	return std::hypot(p_a[0] - p_b[0], p_a[2] - p_b[2]);
}

float segment_distance(const sim::Vec3 &p_from, const sim::Vec3 &p_to, const sim::Vec3 &p_point, float &r_along) {
	const sim::Vec3 d{ p_to[0] - p_from[0], p_to[1] - p_from[1], p_to[2] - p_from[2] };
	const sim::Vec3 w{ p_point[0] - p_from[0], p_point[1] - p_from[1], p_point[2] - p_from[2] };
	const float dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
	r_along = dd > 0.0f ? (w[0] * d[0] + w[1] * d[1] + w[2] * d[2]) / dd : 0.0f;
	const float t = std::clamp(r_along, 0.0f, 1.0f);
	const sim::Vec3 c{ p_from[0] + d[0] * t - p_point[0], p_from[1] + d[1] * t - p_point[1],
		p_from[2] + d[2] * t - p_point[2] };
	return std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
}

std::string numbered(const std::string &p_path, size_t p_index) {
	const size_t dot = p_path.rfind('.');
	const std::string tail = "_" + std::to_string(p_index + 1);
	return dot == std::string::npos ? p_path + tail : p_path.substr(0, dot) + tail + p_path.substr(dot);
}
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

sim::Vec3 SmokeSightRun::ahead(float p_metres) const {
	return { feet_[0] + std::sin(yaw_) * p_metres, feet_[1], feet_[2] + std::cos(yaw_) * p_metres };
}

sim::Vec3 SmokeSightRun::on_floor(const SmokeSightInputs &p_in, sim::Vec3 p_at) const {
	sim::StaticHit floor;
	if (p_in.world != nullptr &&
			p_in.world->ray(
					{ p_at[0], p_at[1] + 1.5f, p_at[2] }, { 0.0f, -4.0f, 0.0f }, sim::query_mask::kMovement, &floor)) {
		p_at[1] = p_at[1] + 1.5f - 4.0f * floor.fraction;
	}
	return p_at;
}

bool SmokeSightRun::clear_lane(const SmokeSightInputs &p_in, const sim::Vec3 &p_feet, float p_yaw) const {
	if (p_in.world == nullptr) {
		return false;
	}
	const sim::Vec3 d{ std::sin(p_yaw) * kLaneLength, 0.0f, std::cos(p_yaw) * kLaneLength };
	const sim::Vec3 side{ std::cos(p_yaw) * kLaneHalfWidth, 0.0f, -std::sin(p_yaw) * kLaneHalfWidth };
	for (const float h : kLaneHeights) {
		for (const float s : { -1.0f, 0.0f, 1.0f }) {
			const sim::Vec3 from{ p_feet[0] + side[0] * s, p_feet[1] + h, p_feet[2] + side[2] * s };
			if (p_in.world->ray(from, d, sim::query_mask::kCollision, nullptr)) {
				return false;
			}
		}
	}
	sim::StaticHit floor;
	const float lane_end = kLaneLength - 0.5f;
	const sim::Vec3 end{ p_feet[0] + std::sin(p_yaw) * lane_end, p_feet[1] + 1.0f,
		p_feet[2] + std::cos(p_yaw) * lane_end };
	return p_in.world->ray(end, { 0.0f, -2.0f, 0.0f }, sim::query_mask::kMovement, &floor);
}

bool SmokeSightRun::choose_lane(const SmokeSightInputs &p_in) {
	if (p_in.level == nullptr) {
		return false;
	}
	for (const sim::SpawnPoint &p : p_in.level->spawns) {
		for (int k = 0; k < kLaneHeadings; ++k) {
			const float yaw = float(k) * 6.2831853f / float(kLaneHeadings);
			if (clear_lane(p_in, p.position, yaw)) {
				spawn_index_ = p.index;
				feet_ = p.position;
				yaw_ = yaw;
				return true;
			}
		}
	}
	return false;
}

void SmokeSightRun::send(
		Bf3LevelSession &r_session, uint8_t p_kind, uint8_t p_slot, const sim::Vec3 &p_at, float p_yaw) {
	host::ClientSession *client = r_session.client();
	if (client == nullptr) {
		return;
	}
	net::DebugRequest q;
	q.kind = net::DebugKind(p_kind);
	q.id = ++request_id_;
	q.slot = p_slot;
	q.position = p_at;
	q.yaw = uint16_t(sim::quantize_yaw(p_yaw));
	q.pose = sim::Pose::Stand;
	q.ticks = kHoldTicks;
	client->send_debug(q);
}

SmokeCloud SmokeSightRun::cloud(const SmokeSightInputs &p_in, const sim::Vec3 &p_eye) const {
	SmokeCloud c;
	const fx::FxWorld *world = p_in.fx_world ? p_in.fx_world() : nullptr;
	if (world == nullptr || smoke_effect_.empty()) {
		return c;
	}
	const std::span<const fx::ParticleVertex> all = world->particles();
	const sim::Vec3 mate{ mate_at_[0], mate_at_[1] + kChestHeight, mate_at_[2] };
	const sim::Vec3 enemy{ enemy_at_[0], enemy_at_[1] + kChestHeight, enemy_at_[2] };
	c.low = { 1e9f, 1e9f, 1e9f };
	c.high = { -1e9f, -1e9f, -1e9f };
	for (const fx::EmitterOutput &o : world->outputs()) {
		if (o.def == nullptr || !core::iequals_ascii(o.def->name, smoke_effect_)) {
			continue;
		}
		for (uint32_t i = 0; i < o.particle_count && o.first_particle + i < all.size(); ++i) {
			const fx::ParticleVertex &v = all[o.first_particle + i];
			const sim::Vec3 at{ v.position.x, v.position.y, v.position.z };
			++c.particles;
			const float alpha = v.color.w * v.alpha_scale;
			c.visible += alpha > 0.0f ? 1u : 0u;
			c.max_alpha = std::max(c.max_alpha, alpha);
			c.max_size = std::max(c.max_size, std::max(v.size.x, v.size.y));
			for (size_t a = 0; a < 3; ++a) {
				c.low[a] = std::min(c.low[a], at[a]);
				c.high[a] = std::max(c.high[a], at[a]);
			}
			if (!(alpha > 0.0f)) {
				continue;
			}
			const float radius = 0.5f * std::max(v.size.x, v.size.y);
			float along = 0.0f;
			c.mate_cover +=
					segment_distance(p_eye, mate, at, along) <= radius && along > 0.0f && along < 1.0f ? 1u : 0u;
			c.enemy_cover +=
					segment_distance(p_eye, enemy, at, along) <= radius && along > 0.0f && along < 1.0f ? 1u : 0u;
		}
	}
	return c;
}

bool SmokeSightRun::bots_in_place(Bf3LevelSession &r_session, std::string &r_detail) const {
	const host::PresentationFrame &f = r_session.frame();
	std::array<host::PresentedSoldier, net::kMaxSlots> others{};
	const size_t n = host::present_others(f, net::monotonic_ns(), others);
	bool ok = true;
	r_detail.clear();
	for (const auto &[slot, at] : { std::pair{ mate_, mate_at_ }, std::pair{ enemy_, enemy_at_ } }) {
		bool alive = false;
		for (size_t i = 0; i < f.player_count && i < f.players.size(); ++i) {
			alive = alive || (f.players[i].slot == slot && f.players[i].alive);
		}
		float off = -1.0f;
		for (size_t i = 0; i < n; ++i) {
			off = others[i].slot == slot ? horizontal(others[i].position, at) : off;
		}
		const bool here = alive && off >= 0.0f && off <= kInPlace;
		ok = ok && here;
		r_detail += fmt(
				"bot %u %s, %.2f m from where it was placed; ", unsigned(slot), alive ? "alive" : "dead", double(off));
	}
	return ok;
}

// SOURCE: notes R18-GD-smoke A3, C6, C8 and checker C1: retail MP has no smoke sight or LOS test; the only smoke
// volume registry is the single-player BFAI 4-slot firing filter, never filled in MP, so bots seeing through is retail.
void SmokeSightRun::capture(Bf3LevelSession &r_session, const SmokeSightInputs &p_in, size_t p_index) {
	const sim::Vec3 eye = p_in.camera_eye ? p_in.camera_eye() : sim::Vec3{ feet_[0], feet_[1] + kEyeHeight, feet_[2] };
	const SmokeCloud c = cloud(p_in, eye);
	std::string bots;
	const bool placed = bots_in_place(r_session, bots);
	const std::string path = numbered(shot_, p_index);
	const bool saved = !shot_.empty() && p_in.shot && p_in.shot(path);
	const std::string tag = fmt("capture%zu", p_index + 1);
	const std::string seen = fmt("%s: %u particles (%u with alpha > 0, max alpha %.3f, max size %.2f m) between "
								 "(%.1f, %.1f, %.1f) and (%.1f, %.1f, %.1f); %u cover the teammate's chest ray, %u "
								 "the enemy's; %s",
			smoke_effect_.c_str(), c.particles, c.visible, double(c.max_alpha), double(c.max_size), double(c.low[0]),
			double(c.low[1]), double(c.low[2]), double(c.high[0]), double(c.high[1]), double(c.high[2]), c.mate_cover,
			c.enemy_cover, bots.c_str());
	UtilityFunctions::print(String::utf8(("SMOKE SIGHT " + tag + " " + seen).c_str()));
	row(tag, saved, saved ? "saved to " + path : "no capture saved (path '" + path + "')");
	if (p_index != kGatedCapture) {
		return;
	}
	row("bots", placed, bots);
	row("cloud", c.visible > 0 && c.mate_cover > 0 && c.enemy_cover > 0, seen);
}

bool SmokeSightRun::step(Bf3LevelSession &r_session, const SmokeSightInputs &p_in, double p_delta) {
	const host::PresentationFrame &f = r_session.frame();
	InputMapper &mapper = r_session.mapper();
	t_ += p_delta;
	if (host::ClientSession *client = r_session.client()) {
		net::DebugReport report;
		while (client->take_debug_report(report)) {
			++reports_;
			confirmed_ += report.ok ? 1u : 0u;
			if (!report.ok) {
				UtilityFunctions::print(String::utf8(("SMOKE SIGHT refused: " + report.text).c_str()));
			}
		}
	}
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
			smoke_effect_ = p_in.detonation_effect ? p_in.detonation_effect(smoke_def_) : std::string();
			if (smoke_effect_.empty()) {
				return fail(
						"loadout", fmt("the smoke round (def %u) names no detonation effect", unsigned(smoke_def_)));
			}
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
			bot_count_ = 0;
			for (size_t i = 0; i < f.player_count && i < f.players.size(); ++i) {
				const net::PlayerRow &p = f.players[i];
				if (!p.bot || p.slot == p_in.own_slot) {
					continue;
				}
				if (bot_count_ < bots_.size()) {
					bots_[bot_count_++] = p.slot;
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
			if (!choose_lane(p_in)) {
				return fail("lane",
						fmt("no spawn point of %zu with a heading of %d clear to %.0f m", p_in.level->spawns.size(),
								kLaneHeadings, double(kLaneLength)));
			}
			UtilityFunctions::print(String::utf8(fmt("SMOKE SIGHT lane: spawn point %u at (%.2f, %.2f, %.2f), yaw %.3f",
					unsigned(spawn_index_), double(feet_[0]), double(feet_[1]), double(feet_[2]), double(yaw_))
							.c_str()));
			confirmed_ = 0;
			for (uint8_t k = 0; k < bot_count_; ++k) {
				send(r_session, uint8_t(net::DebugKind::Hold), bots_[k], feet_, yaw_);
			}
			send(r_session, uint8_t(net::DebugKind::Teleport), p_in.own_slot, feet_, yaw_);
			enter(Phase::Moving);
			return false;
		}
		case Phase::Moving: {
			const bool there = horizontal(f.own_curr.position, feet_) <= kInPlace;
			if (!there || confirmed_ < uint32_t(bot_count_) + 1u) {
				return t_ > kMoveTimeout
						? fail("move",
								  fmt("%u of %u holds and teleport confirmed, %.2f m from the lane start", confirmed_,
										  unsigned(bot_count_) + 1u, double(horizontal(f.own_curr.position, feet_))))
						: false;
			}
			aim_ = on_floor(p_in, ahead(kAimAhead));
			mapper.script_face({ feet_[0], feet_[1] + kEyeHeight, feet_[2] }, aim_);
			mapper.script_select(uint8_t(kGadget1));
			enter(Phase::Select);
			return false;
		}
		case Phase::Select: {
			mapper.script_face({ feet_[0], feet_[1] + kEyeHeight, feet_[2] }, aim_);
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
			mate_at_ = on_floor(p_in, ahead(kMateAhead));
			enemy_at_ = on_floor(p_in, ahead(kEnemyAhead));
			confirmed_ = 0;
			send(r_session, uint8_t(net::DebugKind::SpawnTarget), mate_, mate_at_, yaw_ + 3.1415927f);
			send(r_session, uint8_t(net::DebugKind::SpawnTarget), enemy_, enemy_at_, yaw_ + 3.1415927f);
			enter(Phase::Place);
			return false;
		}
		case Phase::Place: {
			mapper.script_face({ feet_[0], feet_[1] + kEyeHeight, feet_[2] }, aim_);
			if (t_ < kPlaceSettle) {
				return false;
			}
			std::string bots;
			if (confirmed_ < 2 || !bots_in_place(r_session, bots)) {
				return t_ > kSelectTimeout ? fail("place",
													 fmt("%u of 2 bot placements confirmed (%u reports); %s",
															 confirmed_, reports_, bots.c_str()))
										   : false;
			}
			detonations_before_ = p_in.fx_detonations ? p_in.fx_detonations() : 0;
			mapper.script_hold(InputMapper::WeaponAction::Fire, true);
			enter(Phase::Fire);
			return false;
		}
		case Phase::Fire: {
			mapper.script_face({ feet_[0], feet_[1] + kEyeHeight, feet_[2] }, aim_);
			if (t_ < kFireHold) {
				return false;
			}
			mapper.script_hold(InputMapper::WeaponAction::Fire, false);
			enter(Phase::Cloud);
			return false;
		}
		case Phase::Cloud: {
			mapper.script_face({ feet_[0], feet_[1] + kEyeHeight, feet_[2] }, aim_);
			unspotted_ = unspotted_ || f.spots[mate_].state == sim::spotting::SpotState::Unspottable;
			enemy_unspotted_ = enemy_unspotted_ || f.spots[enemy_].state == sim::spotting::SpotState::Unspottable;
			if (captures_ < kCaptureAt.size() && t_ >= kCaptureAt[captures_]) {
				capture(r_session, p_in, captures_);
				++captures_;
			}
			if (t_ < kCloudSeconds) {
				return false;
			}
			const uint64_t detonations = p_in.fx_detonations ? p_in.fx_detonations() : 0;
			row("effect", detonations > detonations_before_,
					fmt("%llu detonation effects started on the client since the shot",
							(unsigned long long)(detonations - detonations_before_)));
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
