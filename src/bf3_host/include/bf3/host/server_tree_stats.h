#pragma once

#include <cstdint>

namespace bf3::host {

struct ServerTreeStats {
	uint64_t bullet_hits = 0;
	uint64_t damaging_hits = 0;
	uint64_t missile_hits = 0;
	uint64_t explosion_hits = 0;
	uint64_t collisions = 0;
	uint64_t part_collisions = 0;
	uint64_t breaks = 0;
	uint64_t splits = 0;
	uint64_t rips = 0;
	uint64_t collision_rips = 0;
	uint64_t uproots = 0;
	uint64_t part_failures = 0;
	uint64_t messages = 0;
	uint64_t restarts = 0;
};

}
