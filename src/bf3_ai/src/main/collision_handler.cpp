// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.cpp and AIUtils/AIVectorMath.cpp @c47317b
#include "bf3/ai/main/collision_handler.h"

#include "bf3/ai/ai_world.h"
#include "bf3/ai/behaviour/weapon_choice.h"
#include "bf3/ai/bot/bot_senses.h"
#include "bf3/ai/knowledge/fire_object.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/main/bot.h"
#include "bf3/sim/sim_types.h"

#include <cmath>
#include <memory>

namespace bf3::ai {

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.cpp @c47317b (checkIfGrenade warns within 10 m and
// not on the bot, always within 5 m, otherwise only ahead of the bot).
constexpr float kWarnRadius = 10.0f;
constexpr float kOnBotRadius = 1e-5f;
constexpr float kAlwaysWarnRadius = 5.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIUtils/AIVectorMath.cpp @c47317b (objFireLineDist: the distance of a
// segment below a thousandth of a metre is zero).
constexpr float kShortestFireLine = 0.001f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.cpp @c47317b (victimUpdate's direct fire decays at
// 1, updateBotsOnProjectile's indirect fire within 10 m of the line at 0.1).
constexpr float kDirectDecay = 1.0f;
constexpr float kIndirectDecay = 0.1f;
constexpr float kFireLineRadius = 10.0f;

Information *own_information(const AiObject &p_object, const ProjectileServices &p_services) {
	return p_services.information->information(p_object.information(p_object.side()));
}

const WeaponInfo *active_weapon(const Information *p_information, const ProjectileServices &p_services) {
	const IPIArmament *const armament = p_information != nullptr ? p_information->armament() : nullptr;
	if (armament == nullptr || armament->active_weapon() == -1) {
		return nullptr;
	}
	return p_services.weapons->information(armament->weapon(armament->active_weapon()));
}

sim::Tick game_tick(const ProjectileServices &p_services) {
	return p_services.timer != nullptr ? p_services.timer->game_tick() : 0;
}

// WHY: the pin's InformationKnown::setTime puts a refreshed Information on its side's grid, which the port does where
// BotSenses refreshes one; the handler's refresh does the same.
void refresh(Information &r_information, int p_side, sim::Tick p_now, const ProjectileServices &p_services) {
	if (r_information.set_time(p_now) && p_services.world != nullptr && r_information.ai_object() != nullptr) {
		p_services.world->add_information_to_grid(*r_information.ai_object(), p_side);
	}
}

// WHY: the pin's checkIfGrenade reads the round's and the bot's Informations itself; check_if_grenade takes what it
// reads, so this resolves them first.
void grenade_check(
		Bot &r_bot, const AiObject &p_projectile, const Vec3 &p_position, const ProjectileServices &p_services) {
	const Information *const projectile = own_information(p_projectile, p_services);
	const Information *const equipment = p_services.information->information(r_bot.current_equipment());
	if (projectile == nullptr || equipment == nullptr) {
		return;
	}
	const WeaponInfo *const weapon = active_weapon(projectile, p_services);
	if (weapon == nullptr) {
		return;
	}
	check_if_grenade(r_bot, equipment->position(), equipment->transformation().forward, weapon, p_position);
}

}

float obj_fire_line_dist(const Vec3 &p_point, const Vec3 &p_from, const Vec3 &p_to) {
	const float sx = p_to.x - p_from.x;
	const float sy = p_to.y - p_from.y;
	const float sz = p_to.z - p_from.z;
	const float length = std::sqrt(sx * sx + sy * sy + sz * sz);
	if (length < kShortestFireLine) {
		return 0.0f;
	}
	const float inverse = 1.0f / length;
	const float dx_dir = sx * inverse;
	const float dy_dir = sy * inverse;
	const float dz_dir = sz * inverse;
	float dx = p_point.x - p_from.x;
	float dy = p_point.y - p_from.y;
	float dz = p_point.z - p_from.z;
	const float t = dx_dir * dx + dy_dir * dy + dz_dir * dz;
	if (!(t < 0.0f)) {
		if (t > length) {
			dx = p_point.x - p_to.x;
			dy = p_point.y - p_to.y;
			dz = p_point.z - p_to.z;
		} else {
			dx -= dx_dir * t;
			dy -= dy_dir * t;
			dz -= dz_dir * t;
		}
	}
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AICollisionHandler.cpp @c47317b (checkIfGrenade: a thrown weapon with an
// explosion radius landing near the bot sets the bot's grenade warning at its firing time).
bool check_if_grenade(Bot &r_bot, const Vec3 &p_bot_position, const Vec3 &p_bot_forward, const WeaponInfo *p_weapon,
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

bool is_c4(const AiObject &p_object, const ProjectileServices &p_services) {
	const WeaponInfo *const weapon = active_weapon(own_information(p_object, p_services), p_services);
	return weapon != nullptr && weapon->weapon_type() == int(WeaponType::C4);
}

// STAND-IN: only the victim bot's half runs; the squads' shotsFired half for the victim's side and a human in the
// shooter's unit is not called. Settle: hand the host's squad manager to victim_update.
// WHY: the pin sets the time on the shooter's Information unchecked; a missing one answers no hit.
bool victim_update(Bot *p_victim, AiObject *p_shooter, const Vec3 &p_position, const ProjectileServices &p_services) {
	if (p_victim == nullptr || p_shooter == nullptr || p_victim->is_deactivated() || is_c4(*p_shooter, p_services)) {
		return false;
	}
	const uint32_t handle = p_services.objects->force_information(*p_shooter, p_victim->side(), true);
	Information *const information = p_services.information->information(handle);
	if (information == nullptr) {
		return false;
	}
	const sim::Tick now = game_tick(p_services);
	refresh(*information, p_victim->side(), now, p_services);
	const IPIUnit *const unit = information->unit();
	if (unit == nullptr) {
		return false;
	}
	p_victim->event_projectile(
			std::make_unique<FireObject>(p_shooter->position(), p_position,
					std::span<const float, kBattleStrengthCount>(unit->battle_strengths(), kBattleStrengthCount), true,
					now, kDirectDecay),
			handle);
	return true;
}

// WHY: the pin leaves the bot, its equipment's Information and the round's unit unchecked; a missing one skips the bot.
void update_bots_on_projectile(std::span<Bot *const> p_bots, AiObject *p_projectile, const Vec3 &p_position,
		const ProjectileServices &p_services) {
	if (p_projectile == nullptr) {
		return;
	}
	const Vec3 origin = p_projectile->position();
	const int side = p_projectile->side();
	for (Bot *const bot : p_bots) {
		if (bot == nullptr || bot->is_deactivated() || bot->is_dead() || bot->man_down()) {
			continue;
		}
		grenade_check(*bot, *p_projectile, p_position, p_services);
		if (bot->side() == side || is_c4(*p_projectile, p_services)) {
			continue;
		}
		const Information *const equipment = p_services.information->information(bot->current_equipment());
		const AiObject *const body = equipment != nullptr ? equipment->ai_object() : nullptr;
		if (body == nullptr || !(obj_fire_line_dist(body->position(), origin, p_position) < kFireLineRadius)) {
			continue;
		}
		const uint32_t handle = p_services.objects->force_information(*p_projectile, bot->side(), true);
		Information *const information = p_services.information->information(handle);
		if (information == nullptr) {
			continue;
		}
		const sim::Tick now = game_tick(p_services);
		refresh(*information, bot->side(), now, p_services);
		const IPIUnit *const unit = information->unit();
		if (unit == nullptr) {
			continue;
		}
		bot->event_projectile(
				std::make_unique<FireObject>(p_projectile->position(), p_position,
						std::span<const float, kBattleStrengthCount>(unit->battle_strengths(), kBattleStrengthCount),
						false, now, kIndirectDecay),
				p_projectile->information(bot->side()));
	}
}
}
