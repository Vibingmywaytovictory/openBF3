// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.h @c47317b
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <string_view>

namespace bf3::ai {

class BotMain;
class WeaponInfo;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.cpp @c47317b (checkIfGrenade's flag weapon name).
// INFERRED: no BF3 weapon carries BF2's flashbang name, so a BF3 grenade never sets the flag.
// Settle: notes naming a BF3 grenade the AI treats as the flashbang.
inline constexpr std::string_view kGrenadeWarningFlagWeapon = "nshgr_flashbang";

bool check_if_grenade(BotMain &r_bot, const Vec3 &p_bot_position, const Vec3 &p_bot_forward, const WeaponInfo *p_weapon,
		const Vec3 &p_position);

}
