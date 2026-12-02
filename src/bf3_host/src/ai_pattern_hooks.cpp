#include "ai_pattern_hooks.h"

#include "tdm_bot_shared.h"
#include "tdm_strategy.h"

#include "bf3/host/server_view.h"

namespace bf3::host {

namespace {

const ai::Sai *side_sai(const TdmShared &p_shared, int p_side) {
	return p_shared.strategy != nullptr ? p_shared.strategy->sai(p_side) : nullptr;
}

}

bool HostPatternHooks::hostile_takeover_in_progress(
		int p_side, ai::AIStrategicObject *&r_object, ai::Vec2 &r_position) const {
	const ai::Sai *const sai = side_sai(shared_, p_side);
	return sai != nullptr && sai->hostile_takeover_in_progress(r_object, r_position);
}

bool HostPatternHooks::inside_owned_control_point(
		int p_side, ai::AIStrategicObject *&r_object, const ai::Vec3 &p_position, float p_radius) const {
	const ai::Sai *const sai = side_sai(shared_, p_side);
	return sai != nullptr && sai->is_pos_inside_owned_control_point(r_object, p_position, p_radius);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (friendliesCloseTo).
// STAND-IN: a teammate counts by his soldier's position while alive, where the pin reads the position of the
// player's current vehicle and skips air vehicles but helicopters. Settle: the seated soldier's vehicle position.
bool HostPatternHooks::friendlies_close_to(const ai::Vec3 &p_position, float p_radius, int p_side) const {
	const ServerView *const view = shared_.host.view;
	if (view == nullptr) {
		return false;
	}
	const std::span<const sim::SoldierState> states = view->states();
	for (size_t s = 0; s < states.size(); ++s) {
		const uint8_t slot = uint8_t(s);
		if (int(view->team(slot)) != p_side || !view->alive(slot)) {
			continue;
		}
		const float dx = states[s].position[0] - p_position.x;
		const float dy = states[s].position[1] - p_position.y;
		const float dz = states[s].position[2] - p_position.z;
		if (dx * dx + dy * dy + dz * dz < p_radius * p_radius) {
			return true;
		}
	}
	return false;
}

void count_pattern_stats(TdmShared &r_shared, const ai::BotMain &p_bot, PatternCounts &r_counted) {
	if (r_shared.stats == nullptr) {
		return;
	}
	const ai::BotMainStats &st = p_bot.stats();
	const std::vector<ai::PatternSlot> &slots = p_bot.patterns().slots();
	r_counted.refreshed.resize(slots.size());
	r_counted.chosen.resize(slots.size());
	for (size_t i = 0; i < slots.size(); ++i) {
		const size_t id = slots[i].behaviour->index();
		if (id < kTdmPatternBehaviourCount) {
			r_shared.stats->pattern_refreshed[id].fetch_add(
					st.pattern_refreshed[i] - r_counted.refreshed[i], std::memory_order_relaxed);
			r_shared.stats->pattern_chosen[id].fetch_add(
					st.pattern_chosen[i] - r_counted.chosen[i], std::memory_order_relaxed);
		}
		r_counted.refreshed[i] = st.pattern_refreshed[i];
		r_counted.chosen[i] = st.pattern_chosen[i];
	}
	r_shared.count(&TdmBotStats::pattern_plan_runs, st.pattern_plan_runs - r_counted.runs);
	r_counted.runs = st.pattern_plan_runs;
}

}
