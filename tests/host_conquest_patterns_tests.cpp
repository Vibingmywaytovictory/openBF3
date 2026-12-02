#include <doctest/doctest.h>

#include "bf3/host/game_server.h"
#include "bf3/host/tdm_brain.h"

#include "gunplay_fixture.h"
#include "tdm_fixture.h"
#include "test_scratch.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

using namespace bf3;
namespace tt = bf3::test::tdm;

namespace {

constexpr uint32_t kRunTicks = 30u * 25u;

struct Bound {
	const char *name;
	const char *create_function;
	const char *pattern;
};

constexpr std::array<Bound, 4> kBound = { { { "Suicide", "BBSuicide", "BBPSuicide" }, { "C4", "BBC4", "BBPC4" },
		{ "Triggerable", "BBTriggerable", "BBPTriggerable" }, { "MoveToFixed", "BBMoveToFixed", "BBPIdle" } } };

void write_text(const std::filesystem::path &p_path, const std::string &p_text) {
	std::ofstream out(p_path, std::ios::binary);
	out << p_text;
}

std::string replaced(std::string p_text, const std::string &p_from, const std::string &p_to) {
	for (size_t at = p_text.find(p_from); at != std::string::npos; at = p_text.find(p_from, at + p_to.size())) {
		p_text.replace(at, p_from.size(), p_to);
	}
	return p_text;
}

// WHY: the shipped config binds no pattern behaviour; this one binds the four ported infantry ones for Infantry, at the
// behaviour ids after the eleven and a weight of 1 in every modifier set.
std::filesystem::path bound_config(const std::filesystem::path &p_root) {
	const std::filesystem::path shipped = std::filesystem::path(OPENBF3_BOT_TUNING_CFG).parent_path().parent_path();
	std::filesystem::create_directories(p_root / "config");
	std::filesystem::copy_file(shipped / "config" / "bot_tuning.cfg", p_root / "config" / "bot_tuning.cfg");
	std::filesystem::copy(shipped / "ai", p_root / "ai", std::filesystem::copy_options::recursive);
	std::string text = bf3::test::gunplay::read_text(p_root / "ai" / "AIBehaviours.ai");
	std::string names, modifiers, bindings;
	for (size_t i = 0; i < kBound.size(); ++i) {
		names += "aiSettings.setBehaviour " + std::to_string(11 + i) + " " + kBound[i].name + "\n";
		modifiers += std::string("aiSettings.setBehaviourModifier ") + kBound[i].name + " 1\n";
		bindings += std::string("aiSettings.setVehicleBehaviour Infantry ") + kBound[i].name + " " +
				kBound[i].create_function + " " + kBound[i].pattern + " 0 Memory Unit\n";
	}
	text = replaced(text, "\r\n", "\n");
	text = replaced(text, "aiSettings.setMaxNumberOfBehaviours 11\n",
			"aiSettings.setMaxNumberOfBehaviours " + std::to_string(11 + kBound.size()) + "\n");
	text = replaced(text, "aiSettings.setBehaviour 10 Change\n", "aiSettings.setBehaviour 10 Change\n" + names);
	text = replaced(text, "aiSettings.setBehaviourModifier Change 1.75\n",
			"aiSettings.setBehaviourModifier Change 1.75\n" + modifiers);
	text = replaced(text, "aiSettings.setBehaviourModifier Change 1\n",
			"aiSettings.setBehaviourModifier Change 1\n" + modifiers);
	write_text(p_root / "ai" / "AIBehaviours.ai", text + bindings);
	return p_root / "config" / "bot_tuning.cfg";
}

void check_patterns(uint64_t p_seed) {
	tt::TdmLevel *level = tt::load_conquest_bots_level_once();
	if (level == nullptr) {
		return;
	}
	const bf3::test::ScratchDir scratch("conquest-patterns");
	const std::filesystem::path tuning = bound_config(scratch.path());
	tt::TdmRunConfig c;
	c.seed = p_seed;
	c.bots = 32;
	c.peer = false;
	c.rules.mode = host::MatchRulesConfig::Mode::Tdm;
	c.rules.deploy_screen = false;
	c.rules.revive = true;
	c.rules.preround_override_s = 0.0f;
	c.rules.max_players = 32;
	c.max_ticks = kRunTicks;
	c.after_round_ticks = 0;
	c.hashes = false;
	std::shared_ptr<host::TdmBotStats> stats;
	c.configure_bots = [&](host::TdmBotConfig &r_bots) {
		r_bots.tuning_cfg = tuning.string();
		stats = r_bots.stats;
	};
	const core::Result<tt::TdmRunResult> r = tt::run_tdm(*level, c);
	REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
	REQUIRE_MESSAGE(r->failure.empty(), r->failure);
	REQUIRE(stats != nullptr);
	for (size_t i = 0; i < kBound.size(); ++i) {
		const uint64_t refreshed = stats->pattern_refreshed[11 + i].load();
		const uint64_t chosen = stats->pattern_chosen[11 + i].load();
		std::printf("host.tdm.conquest_patterns: seed %llu: %s urgency refreshed %llu times, chosen %llu times\n",
				(unsigned long long)p_seed, kBound[i].create_function, (unsigned long long)refreshed,
				(unsigned long long)chosen);
		CHECK_MESSAGE(refreshed > 0u, kBound[i].create_function);
	}
	std::printf("host.tdm.conquest_patterns: seed %llu: %llu pattern plan runs\n", (unsigned long long)p_seed,
			(unsigned long long)stats->pattern_plan_runs.load());
}

}

TEST_SUITE("host-tdm-conquest-patterns") {
	TEST_CASE(
			"conquest patterns: seed 1: the ported pattern behaviours bound in the AI config join every bot's merge") {
		check_patterns(1);
	}
	TEST_CASE(
			"conquest patterns: seed 2: the ported pattern behaviours bound in the AI config join every bot's merge") {
		check_patterns(2);
	}
	TEST_CASE(
			"conquest patterns: seed 3: the ported pattern behaviours bound in the AI config join every bot's merge") {
		check_patterns(3);
	}
}
