#include "tree_hits_check.h"

#include "bf3/host/client_session.h"
#include "godot_util.h"

#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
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

}

TreeHitsRun::TreeHitsRun(const std::string &p_spec) {
	std::stringstream ss(p_spec);
	std::string item;
	while (std::getline(ss, item, '|')) {
		const size_t at = item.find('@');
		Hit h;
		const std::string kind = at == std::string::npos ? std::string() : item.substr(0, at);
		h.shell = kind == "shell";
		const size_t view = item.find('>');
		if (view != std::string::npos) {
			h.view = item.substr(view + 1);
		}
		if ((kind != "shell" && kind != "shots") || (view != std::string::npos && h.view.empty()) ||
				std::sscanf(item.c_str() + at + 1, "%f,%f,%f", &h.at[0], &h.at[1], &h.at[2]) != 3) {
			error_ = "--tree-hits: '" + item + "' is not shell@x,y,z or shots@x,y,z, with an optional >view";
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
		if ((h.shell && shell == UINT32_MAX) || (!h.shell && rifle == UINT32_MAX)) {
			godot::UtilityFunctions::print(to_godot(std::string("[tree hits] no ") + (h.shell ? "shell" : "M416")));
			continue;
		}
		for (uint32_t round = 0; round < (h.shell ? 1u : kTreeHitsShots); ++round) {
			net::DebugRequest q;
			q.kind = net::DebugKind::TreeHit;
			q.id = ++next_id_;
			q.position = h.at;
			q.index = h.shell ? uint32_t(p_defs.size()) + shell : rifle;
			q.yaw = h.shell ? 0 : 1;
			q.ticks = 1;
			p_client->send_debug(q);
		}
		godot::UtilityFunctions::print(to_godot(std::string("[tree hits] sent ") + (h.shell ? "shell" : "shots") +
				(h.view.empty() ? std::string() : " before the view " + h.view)));
	}
	sent_ = true;
}
}
