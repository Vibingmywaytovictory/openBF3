#pragma once

#include "bf3/sim/logic/conquest_natives.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace bf3::host {

// SOURCE: notes R13-SO-a B (the key team x 33 + squad; per marker the issuing player; no timer).
inline constexpr uint32_t kFocusSquadKeyStride = 33;

struct FocusOrder {
	uint32_t marker = 0;
	uint8_t team = 0;
	uint8_t squad = 0;
	uint8_t issuer = 0;
	uint64_t serial = 0;
};

class SquadFocusOrders {
public:
	void reset(size_t p_markers);
	size_t markers() const { return orders_.size(); }
	bool order(uint32_t p_marker, uint8_t p_team, uint8_t p_squad, uint8_t p_issuer);
	std::optional<uint8_t> issuer(uint32_t p_marker, uint8_t p_team, uint8_t p_squad) const;
	std::optional<uint32_t> marker_of(uint8_t p_team, uint8_t p_squad) const;
	size_t count(uint32_t p_marker) const;
	const std::optional<FocusOrder> &last() const { return last_; }
	std::vector<FocusOrder> since(uint64_t p_serial) const;

private:
	std::vector<std::map<uint32_t, uint8_t>> orders_;
	std::optional<FocusOrder> last_;
	std::vector<FocusOrder> log_;
	uint64_t serial_ = 0;
};

struct FocusEvent {
	uint8_t issuer = 0;
	bool defend = false;
};

std::vector<FocusEvent> focus_events(
		std::span<const FocusOrder> p_orders, std::span<const sim::logic::ConquestPointView> p_points);
}
