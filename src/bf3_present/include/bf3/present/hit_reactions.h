#pragma once

#include "bf3/core/math.h"
#include "bf3/present/presentation_events.h"
#include "bf3/present/presented.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace bf3::present {

// SOURCE: notes R3-C1 D1 and R16-SM-hitreact A with their checkers (the counter mod 5, bone values from 6 on read as
// 0).
inline constexpr uint32_t kHitReactionAnimationVariants = 5;
inline constexpr uint8_t kHitReactionBoneLimit = 6;
// SOURCE: notes R16-AN-signals (HitReactionBinding.ImpactType drives WeaponDamageTypeEnum_Gamestate, default 3).
inline constexpr uint8_t kHitReactionDefaultImpact = 3;
inline constexpr size_t kHitReactionSlots = 256;

struct HitReactionBinding {
	bool hit = false;
	uint8_t direction = 0;
	float firing_distance = 0.0f;
	uint8_t bone_type = 0;
	uint8_t impact_type = kHitReactionDefaultImpact;
	uint8_t random_animation_index = 0;
	uint32_t events = 0;
};

uint8_t hit_reaction_direction(float p_x, float p_z);

struct HitReactionInput {
	HitRecord record;
	float health_after = 0.0f;
	float victim_yaw = 0.0f;
	core::Vec3 victim_position{};
	core::Vec3 event_position{};
};

class HitReactions {
public:
	void begin_frame();
	bool on_hit(uint8_t p_victim, const HitReactionInput &p_input);
	void on_events(std::span<const PresentEvent> p_events, std::span<const PresentedSoldier> p_soldiers);

	const HitReactionBinding &binding(uint8_t p_slot) const { return bindings_[p_slot]; }
	uint64_t counter() const { return counter_; }
	uint64_t ignored() const { return ignored_; }

private:
	std::array<HitReactionBinding, kHitReactionSlots> bindings_{};
	std::array<bool, kHitReactionSlots> filled_{};
	uint64_t counter_ = 0;
	uint64_t ignored_ = 0;
};

}
