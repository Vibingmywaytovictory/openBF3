#pragma once

#include "bf3/core/ebx.h"
#include "bf3/core/gameplay/tree_rig.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace bf3::core::gameplay {

// SOURCE: notes R13-VG-nodes N1 and its checker: a bullet bends by min(8, 0.01 ImpactImpulse), a bullet that does
// damage hits by 0.015 ImpactImpulse, a missile by 0.005 and an explosion by 0.15 of their impulse above 50.
inline constexpr float kTreeBulletScale = 0.01f;
inline constexpr float kTreeBulletCap = 8.0f;
inline constexpr float kTreeDamagingBulletScale = 0.015f;
inline constexpr float kTreeMissileScale = 0.005f;
inline constexpr float kTreeExplosionScale = 0.15f;
inline constexpr float kTreeImpulseGate = 50.0f;
// SOURCE: notes R13-VG-nodes N1 and its checker: a collision hits by m s 0.0005 above 0.1 m/s, 600 kg standing in for
// a mass of 0.1 or less, capped at 4 on clients before CollisionImpactMultiplier.
inline constexpr float kTreeCollisionScale = 0.0005f;
inline constexpr float kTreeCollisionSpeedFloor = 0.1f;
inline constexpr float kTreeCollisionMassFloor = 0.1f;
inline constexpr float kTreeCollisionMassFallback = 600.0f;
inline constexpr float kTreeClientCollisionCap = 4.0f;
// SOURCE: notes R17-VG-impact I1 and its checker: the other body's direction counts above 0.001 m/s; a flagged body's
// hit point drops 1 m and its M0 is quartered when the contact lies over 0.1 m below the hit body's origin.
inline constexpr float kTreeCollisionDirectionFloor = 0.001f;
inline constexpr float kTreeFlaggedDrop = 1.0f;
inline constexpr float kTreeFlaggedQuarter = 0.25f;
inline constexpr float kTreeFlaggedMargin = 0.1f;
// SOURCE: notes R13-VG-nodes N4 and its checker: hit points lose trunc(50 M) without a damage value, and a break
// pushes its part by min(4000, 400 M) along the impact.
inline constexpr float kTreeHitPointsPerMagnitude = 50.0f;
inline constexpr float kTreeBreakImpulseScale = 400.0f;
inline constexpr float kTreeBreakImpulseCap = 4000.0f;
// INFERRED: the part creator's 400 (stem break) and 200 (split) are masses in kg. Settle: the physics-part creator
// behind the engine factory (notes R15-VG-split Not found).
inline constexpr float kTreePartMass = 400.0f;
inline constexpr float kTreeSplitPartMass = 200.0f;
// SOURCE: notes R15-VG-split S1d to S1g and its checker: the base offsets, the hinge's node limit, lift and stump
// drop, the damping, the spin, the angular clamp and the centre-of-mass shift.
inline constexpr float kTreePartBase = 0.1f;
inline constexpr float kTreeHingePartBase = 0.15f;
inline constexpr float kTreeHingeBaseLift = 0.3f;
inline constexpr float kTreeHingeStumpDrop = 0.5f;
inline constexpr uint32_t kTreeHingeBelowNode = 4;
inline constexpr float kTreePartLinearDamping = 0.05f;
inline constexpr float kTreePartAngularDamping = 0.65f;
inline constexpr float kTreeHingePartAngularDamping = 0.85f;
inline constexpr Vec3 kTreePartSpin{ 0.2f, 0.4f, 0.3f };
inline constexpr float kTreePartAngularReach = 4.0f;
inline constexpr float kTreePartAngularLow = 0.7f;
inline constexpr float kTreePartAngularHigh = 3.0f;
inline constexpr float kTreePartMassShift = 0.4f;
inline constexpr float kTreeHingePartMassShift = 0.7f;
// SOURCE: notes R17-VG-hinge H3 and its checker: the ragdoll constraint's twist range 0.2 rad, held to +-0.1, and its
// cone maximum 3.14 rad.
inline constexpr float kTreeHingeTwistRange = 0.2f;
inline constexpr float kTreeHingeConeMax = 3.14f;
// SOURCE: notes R18-VG-treerem H1 and its checker: a squared cross product below this value is a parallel pair whose
// angular limit atom is skipped; the perpendicular mode's offset is pi/2 as float 1.5707964.
inline constexpr float kTreeHingeAngleEps = 1.19e-7f;
inline constexpr float kTreeHingePerpendicularOffset = 1.5707964f;
// SOURCE: notes R18-VG-treerem H2 and its checker: the 0.9 stabilisation amount, its epsilon and the lower threshold.
inline constexpr float kTreeStabiliseAmount = 0.9f;
inline constexpr float kTreeStabiliseEps = 1.19e-7f;
inline constexpr double kTreeStabiliseThreshold = 0.99999988;
// SOURCE: notes R18-VG-treerem H3 and its checker: record byte-0 dirty bits and the five replicated section marks.
inline constexpr uint8_t kTreeDirtyBreak = 1u << 0;
inline constexpr uint8_t kTreeDirtyPose = 1u << 1;
inline constexpr uint8_t kTreeDirtyRip = 1u << 3;
inline constexpr uint8_t kTreeDirtyUproot = 1u << 4;
inline constexpr uint8_t kTreeDirtySplit = 1u << 5;
inline constexpr uint8_t kTreeSectionBreaks = 1u << 0;
inline constexpr uint8_t kTreeSectionSplits = 1u << 1;
inline constexpr uint8_t kTreeSectionPoses = 1u << 2;
inline constexpr uint8_t kTreeSectionRip = 1u << 3;
inline constexpr uint8_t kTreeSectionUproot = 1u << 4;
inline constexpr uint32_t kTreeDirtySliceBits = 5;
// SOURCE: notes R13-VG-nodes N6 checker: a collision splits or rips a falling piece only above M 3, and a rip needs
// a body of 0.01 or more and fewer than 5 stem positions above the piece.
inline constexpr float kTreeSplitMagnitude = 3.0f;
inline constexpr float kTreeRipMassFloor = 0.01f;
inline constexpr uint32_t kTreeRipStemLimit = 5;
// SOURCE: notes R15-VG-split S4b: the joint search starts at a squared distance of 100000.
inline constexpr float kTreeJointSearchStart = 100000.0f;
// WHY: a vehicle world holds one stump box per broken tree, up to this many trees at once.
inline constexpr uint32_t kMaxTreeStumps = 1024;
// SOURCE: notes R15-VG-split S2: a client moves a part 7 dt of the way to its replicated pose each frame.
inline constexpr float kTreePartBlendRate = 7.0f;

std::vector<int16_t> tree_hit_points(const TreeRig &p_rig, const TreeBreakData &p_data);

std::vector<uint32_t> tree_breakable_nodes(const TreeRig &p_rig);

float tree_bullet_magnitude(float p_impact_impulse);
float tree_damaging_bullet_magnitude(float p_impact_impulse);
std::optional<float> tree_missile_magnitude(float p_impact_impulse);
std::optional<float> tree_explosion_magnitude(float p_shockwave_impulse);
std::optional<float> tree_collision_magnitude(
		float p_multiplier, float p_other_mass, float p_relative_speed, bool p_client);

struct TreeImpact {
	Vec3 point;
	Vec3 direction;
	float magnitude = 0.0f;
	std::optional<float> damage;
	bool collision = false;
};

struct TreeContact {
	Vec3 point;
	Vec3 velocity;
	float relative_speed = 0.0f;
	float mass = 0.0f;
	bool flagged = false;
	float reference_y = 0.0f;
};

std::optional<TreeImpact> tree_collision_impact(const TreeContact &p_contact, float p_multiplier, bool p_client);

std::optional<TreeImpact> tree_explosion_impact(
		const Vec3 &p_centre, const Vec3 &p_tree_position, float p_shockwave_impulse);

struct TreeBreak {
	uint32_t node = 0;
	Vec3 point;
	Vec3 impulse;
};

namespace tree_node {
inline constexpr uint8_t kKeepOwnMatrix = 1u << 0;
inline constexpr uint8_t kPhysicsDriven = 1u << 1;
inline constexpr uint8_t kShortBase = 1u << 2;
}

class TreeDamage {
public:
	TreeDamage(std::shared_ptr<const TreeRig> p_rig, const TreeBreakData &p_data,
			const level::LevelTransform &p_placement);

	std::optional<TreeBreak> impact(const TreeImpact &p_impact);
	uint32_t chosen_node(const Vec3 &p_point, bool p_collision) const;
	void apply_break(uint32_t p_node);
	std::optional<uint32_t> split_joint(uint32_t p_base, const Vec3 &p_model_point) const;
	bool rip_allowed(uint32_t p_base) const;
	void apply_split(uint32_t p_base, uint32_t p_joint);
	bool uproot();
	Vec3 model_point(const Vec3 &p_world) const;

	const TreeRig &rig() const { return *rig_; }
	const TreeBreakData &data() const { return data_; }
	const level::LevelTransform &placement() const { return placement_; }
	std::span<const int16_t> hit_points() const { return hit_points_; }
	std::span<const uint8_t> nodes() const { return nodes_; }
	std::span<const TreeBreak> breaks() const { return breaks_; }
	bool hinged() const { return hinged_; }
	bool uprooted() const { return uprooted_; }

private:
	std::shared_ptr<const TreeRig> rig_;
	TreeBreakData data_;
	level::LevelTransform placement_;
	std::vector<int16_t> hit_points_;
	std::vector<uint8_t> nodes_;
	std::vector<TreeBreak> breaks_;
	bool hinged_ = false;
	bool uprooted_ = false;
};

struct TreePartBox {
	Transform frame;
	Vec3 half_extents;
	float mass = 0.0f;
	Vec3 centre_of_mass;
	float max_angular_velocity = 0.0f;
	float linear_damping = 0.0f;
	float angular_damping = 0.0f;
	std::optional<Vec3> spin;
	bool simulated = false;
};

struct TreeBreakParts {
	TreePartBox stump;
	TreePartBox falling;
	Transform node_from_part;
	bool hinge = false;
};

bool tree_break_hinged(
		const TreeRig &p_rig, const TreeBreakData &p_data, uint32_t p_node, std::span<const uint8_t> p_nodes);

TreeBreakParts tree_break_parts(const TreeRig &p_rig, const TreeBreakData &p_data,
		const level::LevelTransform &p_placement, uint32_t p_node, std::span<const uint8_t> p_nodes);

enum class TreeBreakEffect : uint8_t { TreeFall, StemRip };

TreeBreakEffect tree_break_effect(const TreeRig &p_rig, uint32_t p_node, std::span<const uint8_t> p_nodes);

struct TreeHinge {
	Vec3 pivot;
	Vec3 twist_axis{ 0.0f, 1.0f, 0.0f };
	Vec3 plane_axis{ 1.0f, 0.0f, 0.0f };
	float twist_min = 0.0f;
	float twist_max = 0.0f;
	float cone_max = 0.0f;
	float planes_min = 0.0f;
	float planes_max = 0.0f;
};

struct TreeHingeAngle {
	bool skipped = true;
	float phi = 0.0f;
	Vec3 axis;
};

// SOURCE: notes R18-VG-treerem H1 and its checker: cr = a x b, theta = atan2(|cr|, a . b) in [0, pi]; aligned mode
// phi = theta with axis -cr/|cr|, perpendicular phi = pi/2 - theta with axis +cr/|cr|, s^2 < 1.19e-7 skipped.
TreeHingeAngle tree_hinge_angle(const Vec3 &p_a, const Vec3 &p_b, bool p_perpendicular);

// SOURCE: notes R18-VG-treerem H2 and its checker: x = 0.9 x max(I) x |pivot - com| of the same body; f = 1 when
// x <= 1.19e-7 else min(1, invMass / x); each diagonal clamps to at most max(I) x f, never rising, floor 1.19e-7.
float tree_stabilise_factor(float p_max_inertia, float p_inverse_mass, float p_pivot_distance);
Vec3 tree_stabilise_inertia(const Vec3 &p_diagonal, float p_factor);

// SOURCE: notes R18-VG-treerem H3 and its checker: bit0 -> 1 breaks, bit1 -> 4 poses, bit3 -> 8 rip, bit4 -> 0x10
// uproot, bit5 -> 2 splits; a flush ORs the marks into every connection's dirty word at the 5-bit slice, clears bits.
uint8_t tree_dirty_sections(uint8_t p_record_bits);
uint8_t tree_dirty_flush(uint8_t &r_record_bits, std::span<uint32_t> r_dirty_words, uint32_t p_slice_offset);

std::optional<TreeHinge> tree_break_hinge(
		const TreeBreakParts &p_parts, const TreeBreakData &p_data, const level::LevelTransform &p_placement);

struct TreeSplitParts {
	TreeBreakParts lower;
	TreeBreakParts upper;
};

TreeSplitParts tree_split_parts(const TreeRig &p_rig, const TreeBreakData &p_data,
		const level::LevelTransform &p_placement, uint32_t p_base, uint32_t p_joint, std::span<const uint8_t> p_nodes);

Transform tree_node_frame(
		const TreeBreakParts &p_parts, const Transform &p_part_pose, const level::LevelTransform &p_placement);

}
