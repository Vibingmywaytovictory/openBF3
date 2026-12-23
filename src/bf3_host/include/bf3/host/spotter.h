#pragma once

#include "bf3/core/gameplay/soldier_def.h"
#include "bf3/core/math.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/commo.h"
#include "bf3/sim/spotting.h"
#include "bf3/sim/weapons/gadgets.h"
#include "bf3/sim/weapons/hit_target.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bf3::host {

struct SpotSubject {
	uint8_t slot = 0;
	uint8_t team = 0;
	sim::Vec3 centre{};
	sim::weapons::ZoneCapsule body;
	bool seated = false;
	sim::commo::OrderParty party;
};

struct SpotVehicle {
	uint16_t spawner = 0;
	uint8_t team = 0;
	bool occupied = false;
	sim::Vec3 centre{};
	core::Vec3 box_centre{};
	core::Vec3 box_half{ 1.0f, 1.0f, 1.0f };
	core::Transform hull{};
};

struct PresentationFrame;
struct LevelVehicles;

struct SpotterInput {
	double clock = 0;
	float dt = 0;
	bool pressed = false;
	uint8_t own_slot = 0;
	uint8_t own_team = 0;
	sim::Vec3 eye{};
	sim::Vec3 view{};
	sim::commo::OrderParty me;
	std::span<const SpotSubject> subjects;
	std::span<const SpotVehicle> vehicles;
	std::span<const net::SpotRow> states;
	std::span<const net::VehicleSpotRow> vehicle_states;
	const sim::CollisionWorld *world = nullptr;
};

struct SpotterOutput {
	std::optional<net::SpotRequest> spot;
	std::optional<net::OrderRequest> order;
	bool refused = false;
	bool scanned = false;
};

bool place_spot_body(
		SpotSubject &r_subject, const core::gameplay::SoldierDef &p_soldier, sim::Pose p_pose, const sim::Vec3 &p_feet);

sim::commo::Supplies supplies_of(std::span<const uint16_t> p_defs, std::span<const sim::weapons::GadgetDef> p_gadgets);

std::vector<sim::spotting::RayHit> spot_ray_hits(const sim::Vec3 &p_from, const sim::Vec3 &p_to,
		std::span<const SpotSubject> p_subjects, uint8_t p_own_slot, const sim::CollisionWorld *p_world);
std::vector<sim::spotting::RayHit> spot_ray_hits(const sim::Vec3 &p_from, const sim::Vec3 &p_to,
		std::span<const SpotSubject> p_subjects, std::span<const SpotVehicle> p_vehicles, uint8_t p_own_slot,
		const sim::CollisionWorld *p_world);

size_t client_spot_vehicles(const PresentationFrame &p_frame, uint64_t p_now_ns, const LevelVehicles *p_level,
		std::span<SpotVehicle> r_out);

std::optional<uint8_t> order_teammate(const sim::spotting::SpotterDef &p_def, const SpotterInput &p_in);

struct FocusCandidate {
	sim::Vec3 position{};
	bool pickable = false;
};

std::optional<uint32_t> pick_focus_point(const sim::spotting::SpotterDef &p_def, const sim::Vec3 &p_eye,
		const sim::Vec3 &p_view, std::span<const FocusCandidate> p_candidates);

class Spotter {
public:
	explicit Spotter(const sim::spotting::SpotterDef &p_def) : def_(p_def) {}

	SpotterOutput update(const SpotterInput &p_in);
	const sim::spotting::SpotterDef &def() const { return def_; }
	bool blocked(const SpotterInput &p_in) const;
	bool ready(const SpotterInput &p_in) const;
	bool focus_press(double p_clock);

private:
	void collect(const SpotterInput &p_in, bool p_crosshair_ray);

	sim::spotting::SpotterDef def_;
	sim::spotting::SpotCooldown cooldown_;
	sim::spotting::PassiveScan scan_;
	sim::spotting::PotentialList potential_;
	bool active_pending_ = false;
};

}
