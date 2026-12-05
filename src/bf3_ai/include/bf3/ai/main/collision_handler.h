// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.h and AIUtils/AIVectorMath.h @c47317b
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <span>
#include <string_view>

namespace bf3::ai {

class AiObjectEnvironment;
class AiTimer;
class Bot;
class InformationManager;
class SenseWorld;
class WeaponInfo;
class WeaponInfoManager;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.cpp @c47317b (checkIfGrenade's flag weapon name).
// INFERRED: no BF3 weapon carries BF2's flashbang name, so a BF3 grenade never sets the flag.
// Settle: notes naming a BF3 grenade the AI treats as the flashbang.
inline constexpr std::string_view kGrenadeWarningFlagWeapon = "nshgr_flashbang";

// WHY: the pin's handler reads the Information pool, the weapon pool, the object environment and the game timer as
// singletons; the caller hands them here.
struct ProjectileServices {
	InformationManager *information = nullptr;
	const WeaponInfoManager *weapons = nullptr;
	AiObjectEnvironment *objects = nullptr;
	const AiTimer *timer = nullptr;
	SenseWorld *world = nullptr;
};

float obj_fire_line_dist(const Vec3 &p_point, const Vec3 &p_from, const Vec3 &p_to);
bool check_if_grenade(Bot &r_bot, const Vec3 &p_bot_position, const Vec3 &p_bot_forward, const WeaponInfo *p_weapon,
		const Vec3 &p_position);
bool is_c4(const AiObject &p_object, const ProjectileServices &p_services);
bool victim_update(Bot *p_victim, AiObject *p_shooter, const Vec3 &p_position, const ProjectileServices &p_services);
void update_bots_on_projectile(std::span<Bot *const> p_bots, AiObject *p_projectile, const Vec3 &p_position,
		const ProjectileServices &p_services);
}
