#include "bf3/sim/static_drops.h"

#include <algorithm>

namespace bf3::sim {

void StaticDrops::drop(uint32_t p_object) {
	const std::shared_ptr<const Set> now = set_.load(std::memory_order_acquire);
	if (holds(*now, p_object)) {
		return;
	}
	auto next = std::make_shared<Set>(*now);
	next->insert(std::lower_bound(next->begin(), next->end(), p_object), p_object);
	set_.store(std::move(next), std::memory_order_release);
	version_.fetch_add(1, std::memory_order_acq_rel);
}

void StaticDrops::assign(std::span<const uint32_t> p_objects) {
	auto next = std::make_shared<Set>(p_objects.begin(), p_objects.end());
	std::sort(next->begin(), next->end());
	next->erase(std::unique(next->begin(), next->end()), next->end());
	set_.store(std::move(next), std::memory_order_release);
	version_.fetch_add(1, std::memory_order_acq_rel);
}

void StaticDrops::clear() {
	assign({});
}

std::shared_ptr<const StaticDrops::Set> StaticDrops::snapshot() const {
	return set_.load(std::memory_order_acquire);
}

bool StaticDrops::holds(const Set &p_set, uint32_t p_object) {
	return std::binary_search(p_set.begin(), p_set.end(), p_object);
}

}
