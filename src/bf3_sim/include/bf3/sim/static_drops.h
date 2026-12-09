#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bf3::sim {

class StaticDrops {
public:
	using Set = std::vector<uint32_t>;

	void drop(uint32_t p_object);
	void assign(std::span<const uint32_t> p_objects);
	void clear();
	std::shared_ptr<const Set> snapshot() const;
	uint64_t version() const { return version_.load(std::memory_order_acquire); }

	static bool holds(const Set &p_set, uint32_t p_object);

private:
	std::atomic<std::shared_ptr<const Set>> set_{ std::make_shared<const Set>() };
	std::atomic<uint64_t> version_{ 0 };
};

}
