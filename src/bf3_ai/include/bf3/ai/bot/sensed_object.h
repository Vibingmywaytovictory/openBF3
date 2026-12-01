// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensedObject.h and SensedObject.cpp @c47317b
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <cstdint>

namespace bf3::ai {

enum SenseFlag : uint32_t {
	kSenseHeard = 0x01,
	kSenseSeen = 0x02,
	kSenseSided = 0x04,
	kSenseIndirect = 0x08,
	kSenseHeardNow = 0x10,
	kSenseFireRated = 0x20,
	kSenseFlag40 = 0x40,
};

struct SensedObject {
	SensedObject(uint32_t p_handle, bool p_seen, bool p_sided) :
			handle(p_handle), flags((p_seen ? kSenseSeen : kSenseHeard) | (p_sided ? kSenseSided : 0u) |
									  (p_seen ? 0u : kSenseIndirect | kSenseHeardNow)) {}

	void set(SenseFlag p_flag) {
		flags |= p_flag;
		last_sense = int(p_flag);
	}

	uint32_t handle = kNoHandle;
	Vec3 seen_position{};
	uint32_t seen_part = 0;
	double first_seen_time = 0.0;
	Vec3 last_position{};
	Vec3 last_seen_position{};
	double last_sensed_time = 0.0;
	double last_attack_time = -1000.0;
	int notifications = 0;
	int fire_rating = 0;
	uint32_t flags = 0;
	int last_sense = int(kSenseSeen);
	double last_seen_time = 0.0;
	double last_position_time = 0.0;
	bool has_contact = false;
};

}
