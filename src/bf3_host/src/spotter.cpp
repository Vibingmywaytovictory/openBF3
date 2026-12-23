#include "bf3/host/spotter.h"

#include "bf3/host/client_session.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/sim/vehicles/vehicle_armament.h"

#include <algorithm>
#include <cmath>

namespace bf3::host {

namespace sp = sim::spotting;
namespace cm = sim::commo;

// INFERRED: a soldier's spot shape is the motor capsule (PhysicalRadius over the pose's height), its middle standing in
// for the note's bounding-box centre (R-E1 3). Settle: a note on the soldier's spot bounds.
bool place_spot_body(SpotSubject &r_subject, const core::gameplay::SoldierDef &p_soldier, sim::Pose p_pose,
		const sim::Vec3 &p_feet) {
	const core::gameplay::PoseDef *pose = p_soldier.pose(core::gameplay::SoldierPose(p_pose));
	const float r = p_soldier.radius;
	if (pose == nullptr || !(r > 0.0f) || !std::isfinite(r) || !(pose->height > 0.0f) || !std::isfinite(pose->height)) {
		return false;
	}
	const float top = std::max(r, pose->height - r);
	r_subject.body.a = { p_feet[0], p_feet[1] + r, p_feet[2] };
	r_subject.body.b = { p_feet[0], p_feet[1] + top, p_feet[2] };
	r_subject.body.radius = r;
	r_subject.centre = { p_feet[0], p_feet[1] + 0.5f * (r + top), p_feet[2] };
	return true;
}

sim::commo::Supplies supplies_of(std::span<const uint16_t> p_defs, std::span<const sim::weapons::GadgetDef> p_gadgets) {
	cm::Supplies out;
	for (const uint16_t d : p_defs) {
		if (d == sim::weapons::kNoWeapon) {
			continue;
		}
		for (const sim::weapons::GadgetDef &g : p_gadgets) {
			if (g.def == d) {
				out.heals = out.heals || g.healing.active();
				out.ammo = out.ammo || g.ammo.active();
			}
		}
	}
	return out;
}

// SOURCE: notes R-E1 5 (a ray's hits walked in order, at most 5).
std::vector<sp::RayHit> spot_ray_hits(const sim::Vec3 &p_from, const sim::Vec3 &p_to,
		std::span<const SpotSubject> p_subjects, std::span<const SpotVehicle> p_vehicles, uint8_t p_own_slot,
		const sim::CollisionWorld *p_world) {
	float wall = 1.0f;
	if (p_world != nullptr) {
		sim::StaticHit hit;
		if (p_world->ray(p_from, core::vec::sub(p_to, p_from), sim::query_mask::kProjectile, &hit)) {
			wall = hit.fraction;
		}
	}
	std::vector<std::pair<float, sp::RayHit>> hits;
	for (const SpotSubject &s : p_subjects) {
		if (s.slot == p_own_slot) {
			continue;
		}
		float f = 0.0f;
		sim::Vec3 normal{};
		if (sim::weapons::segment_capsule(p_from, p_to, s.body, f, normal) && f <= wall) {
			hits.push_back({ f, sp::RayHit{ true, s.slot, s.team } });
		}
	}
	for (const SpotVehicle &v : p_vehicles) {
		if (!v.occupied) {
			continue;
		}
		const sim::Vec3 a = v.hull.inverse().transform_point(p_from);
		const sim::Vec3 b = v.hull.inverse().transform_point(p_to);
		const sim::Vec3 d = core::vec::sub(b, a);
		const sim::Vec3 lo = core::vec::sub(v.box_centre, v.box_half);
		const sim::Vec3 hi = core::vec::add(v.box_centre, v.box_half);
		float t0 = 0.0f;
		float t1 = 1.0f;
		bool inside = true;
		for (size_t axis = 0; axis < 3 && inside; ++axis) {
			if (std::fabs(d[axis]) < 1e-7f) {
				inside = a[axis] >= lo[axis] && a[axis] <= hi[axis];
				continue;
			}
			float ta = (lo[axis] - a[axis]) / d[axis];
			float tb = (hi[axis] - a[axis]) / d[axis];
			if (ta > tb) {
				std::swap(ta, tb);
			}
			t0 = std::max(t0, ta);
			t1 = std::min(t1, tb);
			inside = t0 <= t1;
		}
		if (inside && t0 <= wall) {
			hits.push_back({ t0, sp::RayHit{ true, 0, v.team, true, v.spawner } });
		}
	}
	std::sort(hits.begin(), hits.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
	std::vector<sp::RayHit> out;
	for (size_t i = 0; i < hits.size() && i < sp::kRayHits; ++i) {
		out.push_back(hits[i].second);
	}
	return out;
}

std::vector<sp::RayHit> spot_ray_hits(const sim::Vec3 &p_from, const sim::Vec3 &p_to,
		std::span<const SpotSubject> p_subjects, uint8_t p_own_slot, const sim::CollisionWorld *p_world) {
	return spot_ray_hits(p_from, p_to, p_subjects, std::span<const SpotVehicle>(), p_own_slot, p_world);
}

// INFERRED: the vehicle spot centre is VehicleDamageRule's hull box centre in world space; the target component's
// TargetBoundingBoxCenter is a vec3 the scalar reader drops. Settle: read and compare TargetBoundingBoxCenter.
size_t client_spot_vehicles(const PresentationFrame &p_frame, uint64_t p_now_ns, const LevelVehicles *p_level,
		std::span<SpotVehicle> r_out) {
	if (p_level == nullptr) {
		return 0;
	}
	const double render = present_render_ticks(p_frame, p_now_ns);
	const size_t n = std::min<size_t>(p_frame.vehicle_count, p_frame.vehicles.size());
	size_t out = 0;
	for (size_t i = 0; i < n && out < r_out.size(); ++i) {
		const PresentedVehicle &v = p_frame.vehicles[i];
		if (v.spawner >= p_level->spawners.size() || p_level->spawners[v.spawner].kind >= p_level->kinds.size() ||
				v.team == 0) {
			continue;
		}
		const LevelVehicleKind &kind = p_level->kinds[p_level->spawners[v.spawner].kind];
		if (!kind.spot_target.has_value()) {
			continue;
		}
		bool occupied = false;
		const size_t seats = std::min<size_t>(v.seat_count, v.occupants.size());
		for (size_t s = 0; s < seats; ++s) {
			occupied = occupied || v.occupants[s] != net::kNoVehicleOccupant;
		}
		if (!occupied) {
			continue;
		}
		const PresentedVehiclePose pose = vehicle_pose_at(v, render);
		const core::Transform hull = sim::vehicles::hull_transform(pose.rotation, pose.com_position);
		SpotVehicle subject;
		subject.spawner = v.spawner;
		subject.team = v.team;
		subject.occupied = occupied;
		subject.centre = hull.transform_point(kind.box.centre);
		subject.box_centre = kind.box.centre;
		subject.box_half = kind.box.half;
		subject.hull = hull;
		r_out[out++] = subject;
	}
	return out;
}

// SOURCE: notes R-E2 A (the teammate inside the TeamOrderFov cone nearest the crosshair).
std::optional<uint8_t> order_teammate(const sim::spotting::SpotterDef &p_def, const SpotterInput &p_in) {
	std::optional<uint8_t> best;
	float best_cos = 0.0f;
	for (const SpotSubject &s : p_in.subjects) {
		if (s.slot == p_in.own_slot || s.team != p_in.own_team || p_in.own_team == 0 ||
				!sp::in_spot_cone(p_in.eye, p_in.view, s.centre, p_def.team_order_fov_deg, p_def.distance)) {
			continue;
		}
		const float c = sp::crosshair_cosine(p_in.eye, p_in.view, s.centre);
		if (c > best_cos) {
			best_cos = c;
			best = s.slot;
		}
	}
	return best;
}

bool Spotter::blocked(const SpotterInput &p_in) const {
	if (!def_.one_spotted) {
		return false;
	}
	const bool soldier = std::any_of(p_in.states.begin(), p_in.states.end(), [&](const net::SpotRow &r) {
		return r.state == sp::SpotState::Active && r.spotter == p_in.own_slot;
	});
	const bool vehicle = std::any_of(p_in.vehicle_states.begin(), p_in.vehicle_states.end(),
			[&](const net::VehicleSpotRow &r) {
				return r.state == sp::SpotState::Active && r.spotter == p_in.own_slot;
			});
	return soldier || vehicle;
}

bool Spotter::ready(const SpotterInput &p_in) const {
	return !blocked(p_in) && cooldown_.ready(p_in.clock, def_);
}

// SOURCE: notes R13-SO-a A2 and A3 (the rose's Attack press runs the spot cool-down first and sends no spot).
bool Spotter::focus_press(double p_clock) {
	return cooldown_.press(p_clock, def_);
}

// SOURCE: notes R13-SO-a A4 (squared range against SpottingDistance, the cosine against SpottingFov inclusive, the
// largest cosine wins from 0 with a strict test; no team, ownership or line-of-sight test).
std::optional<uint32_t> pick_focus_point(const sp::SpotterDef &p_def, const sim::Vec3 &p_eye, const sim::Vec3 &p_view,
		std::span<const FocusCandidate> p_candidates) {
	const float limit = float(std::cos(double(p_def.fov_deg * 3.1415927f / 180.0f)));
	std::optional<uint32_t> out;
	float best = 0.0f;
	for (size_t i = 0; i < p_candidates.size(); ++i) {
		const FocusCandidate &c = p_candidates[i];
		const sim::Vec3 d = core::vec::sub(c.position, p_eye);
		if (!c.pickable || core::vec::dot(d, d) > p_def.distance * p_def.distance) {
			continue;
		}
		const float cosine = sp::crosshair_cosine(p_eye, p_view, c.position);
		if (cosine < limit || !(cosine > best)) {
			continue;
		}
		best = cosine;
		out = uint32_t(i);
	}
	return out;
}

void Spotter::collect(const SpotterInput &p_in, bool p_crosshair_ray) {
	std::vector<const SpotSubject *> cone;
	for (const SpotSubject &s : p_in.subjects) {
		if (cone.size() == sp::kMaxSpotTargets) {
			break;
		}
		// SOURCE: notes R2-E1 E and its checker (the 1.5 x cone covers occupied vehicles and seated soldiers).
		// STAND-IN: the base type and physics property are untraced. Settle: read both vehicle checks.
		const float fov = def_.fov_deg * (s.seated ? sp::kSeatedConeWidening : 1.0f);
		if (s.slot != p_in.own_slot && sp::in_spot_cone(p_in.eye, p_in.view, s.centre, fov, def_.distance)) {
			cone.push_back(&s);
		}
	}
	std::vector<const SpotVehicle *> vehicle_cone;
	for (const SpotVehicle &v : p_in.vehicles) {
		if (vehicle_cone.size() == sp::kMaxSpotTargets) {
			break;
		}
		// SOURCE: notes R2-E1 E checker (an unoccupied vehicle is not a spot candidate; occupied vehicles widen).
		// STAND-IN: the vehicle physics property is untraced and treated as non-empty. Settle: read that property.
		if (v.occupied && sp::in_spot_cone(p_in.eye, p_in.view, v.centre, def_.fov_deg * sp::kSeatedConeWidening, def_.distance)) {
			vehicle_cone.push_back(&v);
		}
	}
	const auto take = [&](const std::vector<sp::RayHit> &p_hits) {
		const std::optional<sp::SpotRef> e = sp::first_enemy_target(p_hits, p_in.own_team);
		if (!e) {
			return;
		}
		if (e->vehicle) {
			for (const SpotVehicle &v : p_in.vehicles) {
				if (v.spawner == e->id) {
					potential_.add_vehicle(v.spawner, sp::crosshair_cosine(p_in.eye, p_in.view, v.centre));
				}
			}
			return;
		}
		for (const SpotSubject &s : p_in.subjects) {
			if (s.slot == e->id) {
				potential_.add(s.slot, sp::crosshair_cosine(p_in.eye, p_in.view, s.centre));
			}
		}
	};
	if (p_crosshair_ray) {
		take(spot_ray_hits(p_in.eye, core::vec::add(p_in.eye, core::vec::scale(p_in.view, def_.distance)),
				p_in.subjects, p_in.vehicles, p_in.own_slot, p_in.world));
	}
	for (const SpotSubject *s : cone) {
		if (s->team != p_in.own_team) {
			take(spot_ray_hits(p_in.eye, s->centre, p_in.subjects, p_in.vehicles, p_in.own_slot, p_in.world));
		}
	}
	for (const SpotVehicle *v : vehicle_cone) {
		if (v->team != p_in.own_team && v->team != 0) {
			take(spot_ray_hits(p_in.eye, v->centre, p_in.subjects, p_in.vehicles, p_in.own_slot, p_in.world));
		}
	}
}

// SOURCE: notes R-E1 4, 6 and 7 (press with its anti-spam and one-spotted refusals, sending, passive scan).
SpotterOutput Spotter::update(const SpotterInput &p_in) {
	SpotterOutput out;
	const bool is_blocked = blocked(p_in);
	if (p_in.pressed) {
		const bool allowed = cooldown_.press(p_in.clock, def_);
		if (!allowed || is_blocked) {
			out.refused = true;
		} else {
			active_pending_ = true;
			collect(p_in, true);
			if (const std::optional<uint8_t> mate = order_teammate(def_, p_in)) {
				for (const SpotSubject &s : p_in.subjects) {
					if (s.slot != *mate) {
						continue;
					}
					const cm::OrderType o = cm::pick_order(def_, p_in.me, s.party);
					if (o != cm::OrderType::None) {
						out.order = net::OrderRequest{ o, s.slot };
					}
				}
			}
		}
	} else if (scan_.scan_due(p_in.dt, false, is_blocked, def_)) {
		active_pending_ = false;
		out.scanned = true;
		collect(p_in, false);
	}
	if (active_pending_) {
		if (def_.one_spotted) {
			potential_.trim_to_nearest_crosshair();
		}
		if (!potential_.empty()) {
			net::SpotRequest r;
			r.type = uint8_t(sp::SpotType::Active);
			for (const sp::Candidate &c : potential_.entries()) {
				if (c.vehicle) {
					r.vehicles.push_back(c.vehicle_id);
				} else {
					r.targets.push_back(c.slot);
				}
			}
			out.spot = std::move(r);
		}
		potential_.clear();
		active_pending_ = false;
		scan_.send_due(true, true, def_);
		return out;
	}
	if (scan_.send_due(potential_.empty(), false, def_)) {
		if (def_.one_spotted) {
			potential_.trim_to_nearest_crosshair();
		}
		if (!potential_.empty()) {
			net::SpotRequest r;
			r.type = uint8_t(sp::SpotType::Passive);
			for (const sp::Candidate &c : potential_.entries()) {
				if (c.vehicle) {
					r.vehicles.push_back(c.vehicle_id);
				} else {
					r.targets.push_back(c.slot);
				}
			}
			out.spot = std::move(r);
		}
		potential_.clear();
	}
	return out;
}

}
