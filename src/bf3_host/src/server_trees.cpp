#include "server_trees.h"

#include "bf3/sim/vehicles/vehicle_damage.h"
#include "bf3/sim/weapons/damage.h"
#include "bf3/sim/weapons/surface_materials.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace bf3::host {

namespace {

namespace gp = core::gameplay;
namespace sw = sim::weapons;
namespace vec = core::vec;

core::Transform part_transform(const sim::TreePartPose &p_pose) {
	return core::Transform::from_rotation_translation(p_pose.rotation, p_pose.position);
}

}

core::Status ServerTrees::configure(std::shared_ptr<const gp::LevelTrees> p_trees,
		std::shared_ptr<const sim::StaticWorldShapes> p_shapes, size_t p_slots) {
	trees_ = std::move(p_trees);
	damage_.clear();
	boxes_.clear();
	entries_.clear();
	wires_.clear();
	viewers_.assign(p_slots, Viewer{});
	parts_.reset();
	if (trees_ == nullptr || trees_->trees.empty() || p_shapes == nullptr) {
		return core::Status::success();
	}
	for (const gp::TreePlacement &tree : trees_->trees) {
		const std::shared_ptr<const gp::TreeRig> &rig = trees_->rigs[tree.rig];
		const std::optional<gp::TreeBreakData> &d = trees_->breaks[tree.rig];
		if (rig == nullptr || !d) {
			damage_.emplace_back(std::nullopt);
			boxes_.push_back(Box{ tree.transform.trans, tree.transform.trans });
			continue;
		}
		damage_.emplace_back(gp::TreeDamage(rig, *d, tree.transform));
		const float s = tree.transform.axis_scales().x;
		const core::Transform placed{ vec::scale(vec::normalize(tree.transform.right), s),
			vec::scale(vec::normalize(tree.transform.up), s), vec::scale(vec::normalize(tree.transform.forward), s),
			tree.transform.trans };
		Box box{ { 1e30f, 1e30f, 1e30f }, { -1e30f, -1e30f, -1e30f } };
		for (const core::Transform &rest : rig->rest) {
			const sim::Vec3 p = placed.transform_point(rest.trans);
			box.low = { std::min(box.low.x, p.x), std::min(box.low.y, p.y), std::min(box.low.z, p.z) };
			box.high = { std::max(box.high.x, p.x), std::max(box.high.y, p.y), std::max(box.high.z, p.z) };
		}
		const float r = d->stem_physics_width * s;
		box.low = vec::sub(box.low, sim::Vec3{ r, r, r });
		box.high = vec::add(box.high, sim::Vec3{ r, r, r });
		boxes_.push_back(box);
	}
	core::Result<std::unique_ptr<sim::TreePartWorld>> world = sim::TreePartWorld::create(std::move(p_shapes));
	if (!world) {
		return core::error_at("ServerTrees", world.error());
	}
	parts_ = std::move(*world);
	return core::Status::success();
}

// STAND-IN: a static hit belongs to the tree whose rest nodes' box, grown by StemPhysicsWidth, holds it (the nearest
// trunk first), as static hits carry no placement. Settle: static hits naming their soup placement (notes R13 N1).
std::optional<size_t> ServerTrees::tree_at(const sim::Vec3 &p_point) const {
	std::optional<size_t> best;
	float best_distance = 0.0f;
	for (size_t t = 0; t < boxes_.size(); ++t) {
		const Box &b = boxes_[t];
		if (!damage_[t] || p_point.x < b.low.x || p_point.y < b.low.y || p_point.z < b.low.z || p_point.x > b.high.x ||
				p_point.y > b.high.y || p_point.z > b.high.z) {
			continue;
		}
		const sim::Vec3 &at = trees_->trees[t].transform.trans;
		const float dx = p_point.x - at.x;
		const float dz = p_point.z - at.z;
		const float distance = dx * dx + dz * dz;
		if (!best || distance < best_distance) {
			best = t;
			best_distance = distance;
		}
	}
	return best;
}

// WHY: the dev aim point is the middle of the stem, clear of the ground's bumps around the base.
sim::Vec3 ServerTrees::stem_point(size_t p_tree) const {
	if (p_tree >= damage_.size() || !damage_[p_tree]) {
		return p_tree < boxes_.size() ? boxes_[p_tree].low : sim::Vec3{};
	}
	const gp::TreeDamage &tree = *damage_[p_tree];
	const gp::TreeRig &rig = tree.rig();
	const uint32_t node = std::min<uint32_t>(rig.stem_bones / 2u + 1u, uint32_t(rig.bones() - 1));
	return tree.placement().transform_point(rig.rest[node].trans);
}

void ServerTrees::take(const sw::ProjectileStepOutput &p_out, const sw::WeaponTable &p_table) {
	if (!on()) {
		return;
	}
	for (const sw::ImpactEvent &i : p_out.impacts) {
		if (i.kind == sw::ImpactKind::Static) {
			impact(i, p_table);
		}
	}
	for (const sw::DetonationEvent &d : p_out.detonations) {
		detonation(d, p_table);
	}
}

// SOURCE: notes R13-VG-nodes N1 and its checker, R15-VG-break-vectors: a missile hits a tree by 0.005 ImpactImpulse
// above 50; a bullet whose damage on the tree's material is 1 or more by 0.015 ImpactImpulse with that damage.
// SOURCE: notes R15-VG-break-vectors rules: the damage is the falloff damage x the relation's multiplier (0 below its
// threshold) x the bullet's penetration scale.
void ServerTrees::impact(const sw::ImpactEvent &p_impact, const sw::WeaponTable &p_table) {
	if (p_impact.def >= p_table.defs.size()) {
		return;
	}
	// WHY: the terrain is not a tree's body, so a hit on it under a canopy names no tree.
	const sim::SurfaceTag terrain = sim::static_terrain_tag();
	if (p_impact.material_value == terrain.material && p_impact.surface == terrain.surface) {
		return;
	}
	const std::optional<size_t> tree = tree_at(p_impact.position);
	const float speed = vec::length(p_impact.velocity);
	if (!tree || !(speed > 0.0f)) {
		return;
	}
	const sw::ProjectileSimDef &d = p_table.defs[p_impact.def].projectile;
	const sim::Vec3 direction = vec::scale(p_impact.velocity, 1.0f / speed);
	if (d.kind == core::gameplay::ProjectileKind::Missile) {
		const std::optional<float> m = gp::tree_missile_magnitude(d.impact_impulse);
		if (m) {
			++stats_.missile_hits;
			(void)hit(*tree, gp::TreeImpact{ p_impact.position, direction, *m, std::nullopt, true });
		}
		return;
	}
	if (d.kind != core::gameplay::ProjectileKind::Bullet) {
		return;
	}
	++stats_.bullet_hits;
	float damage = float(sw::falloff_damage(d, double(p_impact.distance))) * p_impact.penetration;
	if (p_table.materials != nullptr) {
		const gp::DamageRelation rel = p_table.materials->relation(d.property, p_impact.physics_property);
		if (rel.present) {
			damage = sim::vehicles::material_relation_damage(
					damage, rel.protection_multiplier, rel.protection_threshold);
		}
	}
	if (!(damage >= 1.0f)) {
		return;
	}
	++stats_.damaging_hits;
	(void)hit(*tree,
			gp::TreeImpact{
					p_impact.position, direction, gp::tree_damaging_bullet_magnitude(d.impact_impulse), damage, true });
}

// INFERRED: an explosion hits every tree within its gather radius, as it gathers other entities. Settle: the
// explosion's tree query (notes R15-VG-break-vectors Not found).
void ServerTrees::detonation(const sw::DetonationEvent &p_detonation, const sw::WeaponTable &p_table) {
	if (p_detonation.def >= p_table.defs.size()) {
		return;
	}
	const sw::ProjectileSimDef &d = p_table.def(p_detonation.def, p_detonation.variant).projectile;
	const sw::ExplosionSimDef &x = p_detonation.dud ? d.dud : d.explosion;
	if (!x.present) {
		return;
	}
	const float reach = x.gather_radius();
	for (size_t t = 0; t < damage_.size(); ++t) {
		if (!damage_[t]) {
			continue;
		}
		const sim::Vec3 &at = trees_->trees[t].transform.trans;
		if (vec::length(vec::sub(at, p_detonation.position)) > reach) {
			continue;
		}
		const std::optional<gp::TreeImpact> i =
				gp::tree_explosion_impact(p_detonation.position, at, x.shockwave_impulse);
		if (i) {
			++stats_.explosion_hits;
			(void)hit(t, *i);
		}
	}
}

// SOURCE: notes R15-VG-split S1b, S1d to S1f: a break builds the never-simulated stump and the falling box, which
// takes the break impulse at the hit point.
std::optional<gp::TreeBreak> ServerTrees::hit(size_t p_tree, const gp::TreeImpact &p_impact) {
	if (!on() || p_tree >= damage_.size() || !damage_[p_tree]) {
		return std::nullopt;
	}
	gp::TreeDamage &tree = *damage_[p_tree];
	const std::optional<gp::TreeBreak> b = tree.impact(p_impact);
	if (!b) {
		return std::nullopt;
	}
	++stats_.breaks;
	const gp::TreeBreakParts parts =
			gp::tree_break_parts(tree.rig(), tree.data(), tree.placement(), b->node, tree.nodes());
	const uint32_t id = uint32_t(entries_.size()) * 2u;
	const Box &box = boxes_[p_tree];
	const auto spec = [&](const gp::TreePartBox &p_box) {
		sim::TreePartSpec s;
		s.frame = p_box.frame;
		s.half_extents = p_box.half_extents;
		s.mass = p_box.mass;
		s.centre_of_mass = p_box.centre_of_mass;
		s.max_angular_velocity = p_box.max_angular_velocity;
		s.linear_damping = p_box.linear_damping;
		s.angular_damping = p_box.angular_damping;
		s.spin = p_box.spin;
		s.simulated = p_box.simulated;
		s.ignore_low = box.low;
		s.ignore_high = box.high;
		return s;
	};
	if (!parts_->add(id, spec(parts.falling)).ok() || !parts_->add(id + 1, spec(parts.stump)).ok()) {
		++stats_.part_failures;
	}
	parts_->push(id, b->impulse, b->point);
	entries_.push_back(Entry{ p_tree, b->node, id });
	wires_.push_back(net::TreeBreakWire{
			uint32_t(trees_->objects[p_tree]), uint8_t(b->node), net::TreeBreakKind::Break, b->point, b->impulse });
	return b;
}

// SOURCE: notes R15-VG-split S2 and S3: each break entry ages by the update's time and its piece is ripped without an
// effect at PartsTimeToLive; a part's pose is sent while it moves and once more when it settles.
void ServerTrees::step(sim::Tick p_tick) {
	if (!on() || p_tick == last_step_) {
		return;
	}
	last_step_ = p_tick;
	if (!parts_->step(sim::kTickSeconds).ok()) {
		++stats_.part_failures;
	}
	for (Entry &e : entries_) {
		e.moved = false;
		if (e.ripped) {
			continue;
		}
		e.age += sim::kTickSeconds;
		const gp::TreeDamage &tree = *damage_[e.tree];
		if (e.age >= tree.data().parts_time_to_live) {
			e.ripped = true;
			parts_->remove(e.part);
			++stats_.rips;
			wires_.push_back(net::TreeBreakWire{ uint32_t(trees_->objects[e.tree]), uint8_t(e.node),
					net::TreeBreakKind::Rip, tree.placement().trans, sim::Vec3{} });
			continue;
		}
		const std::optional<sim::TreePartPose> pose = parts_->pose(e.part);
		if (!pose) {
			continue;
		}
		e.moved = !pose->settled || !e.settled;
		e.settled = pose->settled;
	}
}

void ServerTrees::reset(size_t p_slot) {
	if (p_slot < viewers_.size()) {
		viewers_[p_slot] = Viewer{};
	}
}

std::optional<sim::TreePartPose> ServerTrees::part_pose(size_t p_entry) const {
	if (!on() || p_entry >= entries_.size() || entries_[p_entry].ripped) {
		return std::nullopt;
	}
	return parts_->pose(entries_[p_entry].part);
}

net::TreePartWire ServerTrees::part_wire(const Entry &p_entry) const {
	net::TreePartWire w;
	w.object = uint32_t(trees_->objects[p_entry.tree]);
	w.node = uint8_t(p_entry.node);
	if (const std::optional<sim::TreePartPose> pose = parts_->pose(p_entry.part)) {
		w.position = pose->position;
		w.rotation = pose->rotation;
		w.settled = pose->settled;
	}
	return w;
}

std::vector<TreeMessage> ServerTrees::messages(size_t p_slot, sim::Tick p_tick) {
	std::vector<TreeMessage> out;
	if (!on() || p_slot >= viewers_.size()) {
		return out;
	}
	Viewer &v = viewers_[p_slot];
	std::vector<net::TreePartWire> parts;
	for (const Entry &e : entries_) {
		if (!e.ripped && (e.moved || !v.posed)) {
			parts.push_back(part_wire(e));
		}
	}
	v.posed = true;
	size_t part = 0;
	while (v.sent < wires_.size() || part < parts.size()) {
		net::TreeStates m;
		m.server_tick = p_tick;
		m.first_break = v.sent;
		const size_t breaks = std::min(wires_.size() - v.sent, net::kMaxTreeBreaksPerMessage);
		m.breaks.assign(wires_.begin() + v.sent, wires_.begin() + v.sent + breaks);
		v.sent += uint32_t(breaks);
		const size_t count = std::min(parts.size() - part, net::kMaxTreePartsPerMessage);
		m.parts.assign(parts.begin() + part, parts.begin() + part + count);
		part += count;
		const bool reliable = !m.breaks.empty() ||
				std::any_of(m.parts.begin(), m.parts.end(), [](const net::TreePartWire &p_w) { return p_w.settled; });
		out.push_back(TreeMessage{ net::encode_tree_states(m), reliable });
		++stats_.messages;
	}
	return out;
}

}
