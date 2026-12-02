#pragma once

#include "bf3/core/ebx.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/kit_def.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/result.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::gameplay {

// SOURCE: notes R12-U-unlocks CONSTANTS (unlock modes all 0, common 1, none 2, stats 3, list 4, blacklist 5).
enum class UnlockMode : uint8_t {
	All = 0,
	Common = 1,
	None = 2,
	Stats = 3,
	List = 4,
	Blacklist = 5,
};

// SOURCE: notes R10-E-entry checker D1 (UnlockAvailability_All 0, HumanPlayerOnly 1, AIOnly 2).
enum class UnlockAvailability : uint8_t {
	All = 0,
	HumanPlayerOnly = 1,
	AiOnly = 2,
};

struct ServerUnlockSettings {
	// SOURCE: notes R12-U-unlocks C1 (with no UnlockList.txt the admin list keeps its default mode, stats).
	UnlockMode mode = UnlockMode::Stats;
	std::vector<std::string> list;
	bool ranked = false;
	bool enable_all = false;
	bool disable_all = false;
	std::vector<std::string> enable_specified;
};

struct UnlockFacts {
	std::string debug_id;
	bool auto_available = false;
	UnlockAvailability available = UnlockAvailability::All;
	bool listed = false;
	bool licence_free = true;
};

struct UnlockHolder {
	bool ai = false;
	bool selected = false;
};

Result<UnlockFacts> read_unlock_facts(const EbxInstance &p_unlock, const UnlockProgression &p_progression);

bool unlock_bit(const ServerUnlockSettings &p_settings, const UnlockFacts &p_unlock);

bool unlock_held(const ServerUnlockSettings &p_settings, const UnlockFacts &p_unlock, const UnlockHolder &p_holder);

// SOURCE: notes R12-U-unlocks C1 and C2 (the mode names all, common, none, stats, list and blacklist; at most 500 list
// names of at most 64 characters).
inline constexpr size_t kMaxUnlockListNames = 500;
inline constexpr size_t kMaxUnlockNameLength = 64;

const char *unlock_mode_name(UnlockMode p_mode);
std::optional<UnlockMode> unlock_mode_named(std::string_view p_name);

Result<ServerUnlockSettings> parse_unlock_settings(std::string_view p_text);

class UnlockGrants {
public:
	UnlockGrants() = default;
	UnlockGrants(ServerUnlockSettings p_settings, UnlockProgression p_progression);

	const ServerUnlockSettings &settings() const { return settings_; }
	bool held(const EbxResolver &p_db, const EbxInstance &p_unlock_component) const;

private:
	ServerUnlockSettings settings_;
	UnlockProgression progression_;
};

Result<UnlockGrants> read_unlock_grants(
		const EbxResolver &p_db, const ServerUnlockSettings &p_settings, WorkBudget *p_budget = nullptr);

}
