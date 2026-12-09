#pragma once

#include "bf3/core/gameplay/soldier_decals.h"
#include "bf3/fx/triggers.h"
#include "bf3/present/presentation_events.h"
#include "bf3/present/presented.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace bf3::fx {

// SOURCE: notes R16-SM-blood B and C with their checker (|d|^2 above 0.1, d.y at least -0.99, the decal 0.01 m back
// along the ray, the pool 3.0 s after the soldier was put down), the four constants below.
inline constexpr float kSplashMinDirectionSq = 0.1f;
inline constexpr float kSplashMinDirectionY = -0.99f;
inline constexpr float kSplashPullBack = 0.01f;
inline constexpr float kPoolDelaySeconds = 3.0f;
inline constexpr size_t kBloodSlots = 256;

struct BloodRayHit {
	Vec3 position{};
	Vec3 normal{};
};
using BloodRay = std::function<std::optional<BloodRayHit>(const Vec3 &p_from, const Vec3 &p_to)>;

struct SoldierBloodStats {
	uint64_t splashes = 0;
	uint64_t splash_misses = 0;
	uint64_t splash_refused = 0;
	uint64_t pools = 0;
	uint64_t pool_misses = 0;
	uint64_t revived = 0;
};

class SoldierBlood {
public:
	explicit SoldierBlood(core::gameplay::SoldierDecalDef p_def);

	void on_events(std::span<const present::PresentEvent> p_events,
			std::span<const present::PresentedSoldier> p_soldiers, const BloodRay &p_ray, std::vector<DecalCue> &r_out);
	void step(float p_dt, std::span<const present::PresentedSoldier> p_soldiers, const BloodRay &p_ray,
			std::vector<DecalCue> &r_out);

	const core::gameplay::SoldierDecalDef &def() const { return def_; }
	const SoldierBloodStats &stats() const { return stats_; }
	float pool_timer(uint8_t p_slot) const { return soldiers_[p_slot].timer; }

private:
	struct Soldier {
		float timer = kPoolDelaySeconds;
		bool incapable = false;
		bool killed = false;
		bool has_hit = false;
		uint8_t hit_shooter = 0;
		uint32_t hit_shot = 0;
		Vec3 hit_position{};
		Vec3 hit_direction{};
		bool has_reference = false;
		Vec3 reference{};
		uint32_t deaths = 0;
	};

	void splash(uint8_t p_victim, Soldier &r_soldier, const BloodRay &p_ray, std::vector<DecalCue> &r_out);

	core::gameplay::SoldierDecalDef def_;
	std::array<Soldier, kBloodSlots> soldiers_{};
	SoldierBloodStats stats_;
};

}
