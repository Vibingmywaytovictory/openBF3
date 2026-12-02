#include "bf3/core/gameplay/unlock_rules.h"

#include "gameplay_read.h"

#include <algorithm>
#include <utility>

namespace bf3::core::gameplay {

using namespace detail;

namespace {

bool named(const std::vector<std::string> &p_names, const std::string &p_name) {
	return !p_name.empty() && std::find(p_names.begin(), p_names.end(), p_name) != p_names.end();
}

}

// SOURCE: notes R12-U-unlocks B1 (an asset's index is its BasicUnlockInfo.UnlockGuid in the unlock list) and B5 (the
// licence test reads the entry's Licenses list).
Result<UnlockFacts> read_unlock_facts(const EbxInstance &p_unlock, const UnlockProgression &p_progression) {
	if (!p_unlock.is_a("UnlockAssetBase")) {
		return make_error("unlock: `" + std::string(p_unlock.type_name()) + "` is no UnlockAssetBase");
	}
	UnlockFacts out;
	out.debug_id = std::string(text_view(p_unlock.data(), "DebugUnlockId"));
	out.auto_available = boolean(p_unlock.data(), "AutoAvailable").value_or(false);
	const int32_t available = enum_or(p_unlock.data(), "AvailableForPlayer", 0);
	out.available = available == 1 ? UnlockAvailability::HumanPlayerOnly
			: available == 2	   ? UnlockAvailability::AiOnly
								   : UnlockAvailability::All;
	out.listed = p_progression.gates.count(p_unlock.guid()) != 0;
	out.licence_free = p_progression.licensed.count(p_unlock.guid()) == 0;
	return out;
}

// SOURCE: notes R12-U-unlocks A (no index means set) and B5 with its checker (ranked or stats read the stored stats,
// with none all clear; all and common take the licence test, none clears, list and blacklist then take it).
// INFERRED: list names match DebugUnlockId, as the note's name map is BasicUnlockInfo.StringId and the two are equal
// for the vehicle unlocks it checked. Settle: the unlock system's name map.
// INFERRED: the unlock registry exists before the player is created, so a listed unlock's bit starts clear (notes
// R12-U-unlocks checker B2). Settle: when the ServerUnlockSystem is created relative to the players.
bool unlock_bit(const ServerUnlockSettings &p_settings, const UnlockFacts &p_unlock) {
	if (!p_unlock.listed) {
		return true;
	}
	if (p_settings.ranked || p_settings.mode == UnlockMode::Stats) {
		return false;
	}
	// STAND-IN: the player holds no licence, so the licence test passes only a licence-free unlock. Settle: the
	// player's licence list, set at join by the licences-available message (notes R12-U-unlocks B4).
	switch (p_settings.mode) {
		case UnlockMode::All:
		case UnlockMode::Common:
			return p_unlock.licence_free;
		case UnlockMode::None:
		case UnlockMode::Stats:
			return false;
		case UnlockMode::List:
			return named(p_settings.list, p_unlock.debug_id) && p_unlock.licence_free;
		case UnlockMode::Blacklist:
			return !named(p_settings.list, p_unlock.debug_id) && p_unlock.licence_free;
	}
	return false;
}

// SOURCE: notes R12-U-unlocks A a to d and D (the console values first, then AvailableForPlayer, then the player's own
// set, which keeps a client-selected asset only when its bit passes, then the bit of an AutoAvailable unlock).
// INFERRED: no vehicle unlock sits in a soldier's unlock lists and no player extension answers (steps e and f).
// Settle: a note listing the soldier unlock lists and player extensions.
bool unlock_held(const ServerUnlockSettings &p_settings, const UnlockFacts &p_unlock, const UnlockHolder &p_holder) {
	if (p_settings.disable_all) {
		return false;
	}
	if (p_settings.enable_all || named(p_settings.enable_specified, p_unlock.debug_id)) {
		return true;
	}
	if ((p_unlock.available == UnlockAvailability::HumanPlayerOnly && p_holder.ai) ||
			(p_unlock.available == UnlockAvailability::AiOnly && !p_holder.ai)) {
		return false;
	}
	const bool bit = unlock_bit(p_settings, p_unlock);
	if (p_holder.selected && bit) {
		return true;
	}
	return p_unlock.auto_available && bit;
}

const char *unlock_mode_name(UnlockMode p_mode) {
	switch (p_mode) {
		case UnlockMode::All:
			return "all";
		case UnlockMode::Common:
			return "common";
		case UnlockMode::None:
			return "none";
		case UnlockMode::Stats:
			return "stats";
		case UnlockMode::List:
			return "list";
		case UnlockMode::Blacklist:
			return "blacklist";
	}
	return "stats";
}

std::optional<UnlockMode> unlock_mode_named(std::string_view p_name) {
	for (const UnlockMode m : { UnlockMode::All, UnlockMode::Common, UnlockMode::None, UnlockMode::Stats,
				 UnlockMode::List, UnlockMode::Blacklist }) {
		if (p_name == unlock_mode_name(m)) {
			return m;
		}
	}
	return std::nullopt;
}

namespace {

std::string_view trimmed(std::string_view p_text) {
	while (!p_text.empty() && (p_text.front() == ' ' || p_text.front() == '\t' || p_text.front() == '\r')) {
		p_text.remove_prefix(1);
	}
	while (!p_text.empty() && (p_text.back() == ' ' || p_text.back() == '\t' || p_text.back() == '\r')) {
		p_text.remove_suffix(1);
	}
	return p_text;
}

std::optional<bool> console_flag(std::string_view p_value) {
	if (p_value == "1" || p_value == "true") {
		return true;
	}
	if (p_value == "0" || p_value == "false") {
		return false;
	}
	return std::nullopt;
}

Status add_name(std::vector<std::string> &r_names, std::string_view p_name, size_t p_line) {
	if (p_name.empty() || p_name.size() > kMaxUnlockNameLength) {
		return make_error("unlock list line " + std::to_string(p_line) + ": a name is 1 to " +
				std::to_string(kMaxUnlockNameLength) + " characters");
	}
	if (r_names.size() >= kMaxUnlockListNames) {
		return make_error("unlock list line " + std::to_string(p_line) + ": more than " +
				std::to_string(kMaxUnlockListNames) + " names");
	}
	if (named(r_names, std::string(p_name))) {
		return make_error("unlock list line " + std::to_string(p_line) + ": `" + std::string(p_name) + "` twice");
	}
	r_names.emplace_back(p_name);
	return Status::success();
}

}

// SOURCE: notes R12-U-unlocks C1 (the mode line, then one unlock name per line; a duplicate or over-long name is
// refused) and A (the console values EnableAllUnlocks, DisableAllUnlocks, EnableSpecifiedUnlocks, off by default).
// WHY: openBF3's server has no console, so the same file carries the console values as `Player.<name> <value>` lines.
Result<ServerUnlockSettings> parse_unlock_settings(std::string_view p_text) {
	ServerUnlockSettings out;
	bool mode_read = false;
	size_t line_number = 0;
	while (!p_text.empty()) {
		const size_t end = p_text.find('\n');
		const std::string_view line = trimmed(p_text.substr(0, end));
		p_text = end == std::string_view::npos ? std::string_view() : p_text.substr(end + 1);
		++line_number;
		if (line.empty() || line.front() == '#') {
			continue;
		}
		if (line.starts_with("Player.")) {
			const size_t gap = line.find_first_of(" \t");
			const std::string_view key = line.substr(0, gap);
			const std::string_view value =
					gap == std::string_view::npos ? std::string_view() : trimmed(line.substr(gap));
			if (key == "Player.EnableSpecifiedUnlocks") {
				BF3_TRY(add_name(out.enable_specified, value, line_number));
				continue;
			}
			const std::optional<bool> flag = console_flag(value);
			if (!flag || (key != "Player.EnableAllUnlocks" && key != "Player.DisableAllUnlocks")) {
				return make_error("unlock list line " + std::to_string(line_number) + ": unknown console value `" +
						std::string(line) + "`");
			}
			(key == "Player.EnableAllUnlocks" ? out.enable_all : out.disable_all) = *flag;
			continue;
		}
		if (!mode_read) {
			const std::optional<UnlockMode> mode = unlock_mode_named(line);
			if (!mode) {
				return make_error("unlock list line " + std::to_string(line_number) + ": `" + std::string(line) +
						"` is no unlock mode (all, common, none, stats, list, blacklist)");
			}
			out.mode = *mode;
			mode_read = true;
			continue;
		}
		BF3_TRY(add_name(out.list, line, line_number));
	}
	return out;
}

UnlockGrants::UnlockGrants(ServerUnlockSettings p_settings, UnlockProgression p_progression) :
		settings_(std::move(p_settings)), progression_(std::move(p_progression)) {}

// WHY: with no stored stats, no licences and no client selection every human and every bot answers the unlock test
// alike (notes R12-U-unlocks A and B5), so a vehicle's UnlockComponentData is decided once for every occupant.
// STAND-IN: no client selects MiscUnlockAssets, so an unlock that is not AutoAvailable is held only through the console
// values. Settle: which client code fills MiscUnlockAssets without Battlelog (notes R12-U-unlocks NOT FOUND).
bool UnlockGrants::held(const EbxResolver &p_db, const EbxInstance &p_unlock_component) const {
	const std::optional<EbxInstance> asset = p_db.follow(p_unlock_component.data(), "UnlockAsset");
	if (!asset) {
		return false;
	}
	const Result<UnlockFacts> facts = read_unlock_facts(*asset, progression_);
	if (!facts) {
		return false;
	}
	return unlock_held(settings_, *facts, UnlockHolder{ false, false }) &&
			unlock_held(settings_, *facts, UnlockHolder{ true, false });
}

Result<UnlockGrants> read_unlock_grants(
		const EbxResolver &p_db, const ServerUnlockSettings &p_settings, WorkBudget *p_budget) {
	Result<UnlockProgression> progression = read_unlock_progression(p_db, p_budget);
	if (!progression) {
		return error_at("unlock grants", progression.error());
	}
	return UnlockGrants(p_settings, std::move(*progression));
}
}
