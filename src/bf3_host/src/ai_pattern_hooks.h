#pragma once

#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/bot/bot_patterns.h"

#include <cstdint>
#include <vector>

namespace bf3::host {

struct TdmShared;

class HostPatternHooks final : public ai::PatternHooks {
public:
	explicit HostPatternHooks(const TdmShared &p_shared) : shared_(p_shared) {}

	bool hostile_takeover_in_progress(
			int p_side, ai::AIStrategicObject *&r_object, ai::Vec2 &r_position) const override;
	bool inside_owned_control_point(
			int p_side, ai::AIStrategicObject *&r_object, const ai::Vec3 &p_position, float p_radius) const override;
	bool friendlies_close_to(const ai::Vec3 &p_position, float p_radius, int p_side) const override;

private:
	const TdmShared &shared_;
};

struct PatternCounts {
	std::vector<uint64_t> refreshed;
	std::vector<uint64_t> chosen;
	uint64_t runs = 0;
};

void count_pattern_stats(TdmShared &r_shared, const ai::BotMain &p_bot, PatternCounts &r_counted);

}
