#pragma once

#include "bf3/core/math.h"
#include "bf3/core/result.h"
#include "bf3/sim/sim_types.h"
#include "bf3/sim/static_world.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

namespace bf3::sim {

inline constexpr uint8_t kTreePartObjectLayer = 5;

struct TreePartSpec {
	core::Transform frame;
	Vec3 half_extents{};
	float mass = 0.0f;
	Vec3 centre_of_mass{};
	float max_angular_velocity = 0.0f;
	float linear_damping = 0.0f;
	float angular_damping = 0.0f;
	std::optional<Vec3> spin;
	bool simulated = false;
	Vec3 ignore_low{};
	Vec3 ignore_high{};
};

struct TreePartPose {
	Vec3 position{};
	std::array<float, 4> rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
	bool settled = false;
};

struct TreePartWorldOptions {
	uint32_t max_parts = 512;
	uint32_t max_body_pairs = 8192;
	uint32_t max_contact_constraints = 2048;
	uint32_t temp_allocator_bytes = 8u << 20;
	// INFERRED: parts fall at 9.81 m/s^2, as the ragdolls do. Settle: a note on the Havok world gravity.
	float gravity = 9.81f;
};

class TreePartWorld {
public:
	static core::Result<std::unique_ptr<TreePartWorld>> create(
			std::shared_ptr<const StaticWorldShapes> p_shapes, const TreePartWorldOptions &p_options = {});
	~TreePartWorld();
	TreePartWorld(const TreePartWorld &) = delete;
	TreePartWorld &operator=(const TreePartWorld &) = delete;

	core::Status add(uint32_t p_id, const TreePartSpec &p_spec);
	void push(uint32_t p_id, const Vec3 &p_impulse, const Vec3 &p_point);
	bool has(uint32_t p_id) const;
	void remove(uint32_t p_id);
	size_t count() const;
	core::Status step(float p_dt);
	std::optional<TreePartPose> pose(uint32_t p_id) const;

	struct Impl;

private:
	explicit TreePartWorld(std::unique_ptr<Impl> p_impl);
	std::unique_ptr<Impl> impl_;
};

}
