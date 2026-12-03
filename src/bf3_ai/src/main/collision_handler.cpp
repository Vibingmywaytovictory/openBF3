// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.cpp @c47317b
#include "bf3/ai/main/collision_handler.h"

#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/sim/sim_types.h"

#include <cmath>

namespace bf3::ai {

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.cpp @c47317b (checkIfGrenade warns within 10 m and
// not on the bot, always within 5 m, otherwise only ahead of the bot).
constexpr float kWarnRadius = 10.0f;
constexpr float kOnBotRadius = 1e-5f;
constexpr float kAlwaysWarnRadius = 5.0f;

}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.cpp @c47317b (checkIfGrenade: a thrown weapon with an
// explosion radius landing near the bot sets the bot's grenade warning at its firing time).
// STAND-IN: the caller hands the projectile's active weapon and the bot's equipment position and forward axis, where
// the pin reads them off the Informations. Settle: an Information for each projectile the host forwards to the AI.
bool check_if_grenade(BotMain &r_bot, const Vec3 &p_bot_position, const Vec3 &p_bot_forward, const WeaponInfo *p_weapon,
		const Vec3 &p_position) {
	if (p_weapon == nullptr || !p_weapon->is_thrown() || !(p_weapon->explosion_radius() > 0.0f)) {
		return false;
	}
	Vec3 d{ p_position.x - p_bot_position.x, p_position.y - p_bot_position.y, p_position.z - p_bot_position.z };
	const float distance = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
	if (!(distance < kWarnRadius) || !(distance > kOnBotRadius)) {
		return false;
	}
	d = { d.x / distance, d.y / distance, d.z / distance };
	const bool warn = distance < kAlwaysWarnRadius ||
			d.x * p_bot_forward.x + d.y * p_bot_forward.y + d.z * p_bot_forward.z > 0.0f;
	if (!warn) {
		return false;
	}
	const bool flag = p_weapon->name() == kGrenadeWarningFlagWeapon;
	r_bot.set_grenade_warning(p_position, double(p_weapon->time_of_firing()) * double(sim::kTickSeconds), flag);
	return true;
}

}
