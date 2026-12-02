#include "squad_focus_orders.h"

namespace bf3::host {

namespace {

uint32_t squad_key(uint8_t p_team, uint8_t p_squad) {
	return uint32_t(p_team) * kFocusSquadKeyStride + uint32_t(p_squad);
}

}

void SquadFocusOrders::reset(size_t p_markers) {
	orders_.assign(p_markers, {});
	last_.reset();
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
	return true;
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
