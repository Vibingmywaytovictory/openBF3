#include "bf3/core/gameplay/unlock_rules.h"

#include "gameplay_read.h"

#include <algorithm>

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

}
