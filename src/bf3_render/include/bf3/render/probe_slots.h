#pragma once

#include "bf3/core/math.h"
#include "bf3/render/object_probe.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace bf3::render {

// SOURCE: notes R17-EN-dynprobe-owners O1-O7 and its checker K2, K4, K5: the soldier, vehicle, projectile, pickup,
// emitter, banger and dynamic-model slots have radius 5 m.
inline constexpr float kDynamicProbeRadius = 5.0f;
// SOURCE: notes R15-EN-object-probe P4 and checker C6: without probe jobs at most 128 interpolated slots a frame.
inline constexpr uint32_t kProbeSlotsPerFrameWithoutJobs = 128;

enum class ProbeSlotKind : uint8_t {
	Interpolated,
	Nearest,
};

enum class ProbeSlotBirth : uint8_t {
	Created,
	FirstDraw,
};

using ProbeSlotHandle = uint32_t;
inline constexpr ProbeSlotHandle kNoProbeSlot = UINT32_MAX;

struct ProbeCullPlane {
	core::Vec3 normal;
	float d = 0.0f;
};

struct ProbeSlotSettings {
	bool jobs = true;
	bool force_update = false;
};

struct ProbeSlotFrame {
	uint32_t sampled = 0;
	uint32_t copied = 0;
	uint32_t culled_dirty = 0;
	uint32_t deferred = 0;
	uint32_t first_drawn = 0;
	uint32_t unchanged = 0;
};

class ProbeSlots {
public:
	ProbeSlots() = default;
	ProbeSlots(const ProbeField *p_field, const ProbeSlotSettings &p_settings);

	ProbeSlotHandle allocate(const core::Vec3 &p_position, float p_radius, ProbeSlotKind p_kind,
			ProbeSlotBirth p_birth = ProbeSlotBirth::Created);
	void release(ProbeSlotHandle p_slot);
	void set_position(ProbeSlotHandle p_slot, const core::Vec3 &p_position);

	ProbeSlotFrame update(std::span<const ProbeCullPlane> p_frustum);

	bool valid(ProbeSlotHandle p_slot) const;
	const ProbeRows &rows(ProbeSlotHandle p_slot) const;
	uint64_t revision(ProbeSlotHandle p_slot) const;
	bool dirty(ProbeSlotHandle p_slot) const;
	bool undrawn(ProbeSlotHandle p_slot) const;
	core::Vec3 position(ProbeSlotHandle p_slot) const;
	uint32_t live() const;

private:
	struct Slot {
		core::Vec3 position;
		float radius = 0.0f;
		ProbeSlotKind kind = ProbeSlotKind::Interpolated;
		bool live = false;
		bool dirty = false;
		bool cached = false;
		bool undrawn = false;
		bool has_sampled = false;
		core::Vec3 sampled_position{};
		ProbeRows rows{};
		ProbeRows nearest{};
		uint64_t revision = 0;
	};

	bool visible(const Slot &p_slot, std::span<const ProbeCullPlane> p_frustum) const;

	const ProbeField *field_ = nullptr;
	ProbeSlotSettings settings_;
	std::vector<Slot> slots_;
	std::vector<ProbeSlotHandle> free_;
	size_t resume_ = 0;
};

}
