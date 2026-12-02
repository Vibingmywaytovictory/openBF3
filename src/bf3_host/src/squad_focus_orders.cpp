#include "squad_focus_orders.h"

namespace bf3::host {

namespace {

constexpr size_t kFocusLogCap = 256;

uint32_t squad_key(uint8_t p_team, uint8_t p_squad) {
	return uint32_t(p_team) * kFocusSquadKeyStride + uint32_t(p_squad);
}

}

void SquadFocusOrders::reset(size_t p_markers) {
	orders_.assign(p_markers, {});
	last_.reset();
	log_.clear();
}

// SOURCE: notes R13-SO-a B2 and B3 (every marker's entry for the key is erased when team and squad are both set, then
// the key is inserted on the chosen marker; no leader, range or rate test on the server).
bool SquadFocusOrders::order(uint32_t p_marker, uint8_t p_team, uint8_t p_squad, uint8_t p_issuer) {
	if (p_marker >= orders_.size()) {
		return false;
	}
	const uint32_t key = squad_key(p_team, p_squad);
	if (p_team != 0 && p_squad != 0) {
		for (std::map<uint32_t, uint8_t> &marker : orders_) {
			marker.erase(key);
		}
	}
	orders_[p_marker][key] = p_issuer;
	last_ = FocusOrder{ p_marker, p_team, p_squad, p_issuer, ++serial_ };
	if (log_.size() >= kFocusLogCap) {
		log_.erase(log_.begin(), log_.begin() + ptrdiff_t(kFocusLogCap / 2));
	}
	log_.push_back(*last_);
	return true;
}

std::vector<FocusOrder> SquadFocusOrders::since(uint64_t p_serial) const {
	std::vector<FocusOrder> out;
	for (const FocusOrder &o : log_) {
		if (o.serial > p_serial) {
			out.push_back(o);
		}
	}
	return out;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (setSquadReceivedOrder finds the order's squad
// from any of its players), notes R13-SO-a B1 (the server takes any player's order, with no leader test).
// STAND-IN: an order on a flag the issuer's team holds reaches the AI as a defend, else as an attack; BF3's record
// holds no type (R13-SO-a B4). Settle: R13-SO-a C2's marker-team getter and capture-point flag, and D's TeamId source.
// WHY: requestMission's squad-leader arm at c47317b reads no order type, so the choice moves no squad differently.
std::vector<FocusEvent> focus_events(
		std::span<const FocusOrder> p_orders, std::span<const sim::logic::ConquestPointView> p_points) {
	std::vector<FocusEvent> out;
	for (const FocusOrder &o : p_orders) {
		if (o.marker < p_points.size()) {
			out.push_back(FocusEvent{ o.issuer, p_points[o.marker].team == o.team });
		}
	}
	return out;
}

std::optional<uint8_t> SquadFocusOrders::issuer(uint32_t p_marker, uint8_t p_team, uint8_t p_squad) const {
	if (p_marker >= orders_.size()) {
		return std::nullopt;
	}
	const auto found = orders_[p_marker].find(squad_key(p_team, p_squad));
	return found != orders_[p_marker].end() ? std::optional<uint8_t>(found->second) : std::nullopt;
}

std::optional<uint32_t> SquadFocusOrders::marker_of(uint8_t p_team, uint8_t p_squad) const {
	for (size_t i = 0; i < orders_.size(); ++i) {
		if (orders_[i].contains(squad_key(p_team, p_squad))) {
			return uint32_t(i);
		}
	}
	return std::nullopt;
}

size_t SquadFocusOrders::count(uint32_t p_marker) const {
	return p_marker < orders_.size() ? orders_[p_marker].size() : 0;
}

}
