#include "server_trees.h"

#include "bf3/sim/vehicles/vehicle_damage.h"
#include "bf3/sim/weapons/damage.h"
#include "bf3/sim/weapons/surface_materials.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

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
	trunk_tags_.clear();
	tree_of_object_.clear();
	stumps_.clear();
	entries_.clear();
	wires_.clear();
	movers_.clear();
	next_part_ = 0;
	viewers_.assign(p_slots, Viewer{});
	parts_.reset();
	drops_ = std::make_shared<sim::StaticDrops>();
	if (trees_ == nullptr || trees_->trees.empty() || p_shapes == nullptr) {
		return core::Status::success();
	}
	for (size_t t = 0; t < trees_->trees.size(); ++t) {
		const gp::TreePlacement &tree = trees_->trees[t];
		const std::shared_ptr<const gp::TreeRig> &rig = trees_->rigs[tree.rig];
		const std::optional<gp::TreeBreakData> &d = trees_->breaks[tree.rig];
		tree_of_object_.emplace(uint32_t(trees_->objects[t]), t);
		if (rig == nullptr || !d) {
			damage_.emplace_back(std::nullopt);
			continue;
		}
		damage_.emplace_back(gp::TreeDamage(rig, *d, tree.transform));
	}
	// STAND-IN: a stump box takes the first Collision-body tag of its tree's own triangles. Settle: the stump part's
	// material from the part creator (notes R15-VG-split S1d).
	trunk_tags_.assign(damage_.size(), sim::SurfaceTag{});
	std::vector<uint8_t> tagged(damage_.size(), 0);
	for (size_t i = 0; i < p_shapes->tile_count(); ++i) {
		for (uint32_t t = 0; t < p_shapes->tile(i).tags; ++t) {
			const std::optional<size_t> tree = tree_of(p_shapes->object(i, t));
			const sim::SurfaceTag &tag = p_shapes->tag(i, t);
			if (tree && tagged[*tree] == 0 && tag.body == uint8_t(sim::StaticLayer::Collision)) {
				trunk_tags_[*tree] = tag;
				tagged[*tree] = 1;
			}
		}
	}
	stumps_.assign(damage_.size(), std::nullopt);
	core::Result<std::unique_ptr<sim::TreePartWorld>> world = sim::TreePartWorld::create(std::move(p_shapes));
	if (!world) {
		return core::error_at("ServerTrees", world.error());
	}
	parts_ = std::move(*world);
	parts_->set_drops(drops_);
	return core::Status::success();
}

// SOURCE: notes R15-VG-split S1b: a broken tree's own body leaves the physics world, so the server's worlds skip its
// triangles and hold its stump instead; a world rebuilt later takes the drops and the stumps again.
void ServerTrees::attach(sim::CollisionWorld *p_world, sim::VehicleWorld *p_vehicles) {
	world_ = p_world;
	vehicles_ = p_vehicles;
	if (world_ != nullptr) {
		world_->set_drops(drops_);
	}
	if (vehicles_ != nullptr) {
		vehicles_->set_drops(drops_);
		vehicles_->set_contact_gate(on()
						? sim::VehicleContactGate([this](const sim::VehicleObjectContact &p_c) { return passes(p_c); })
						: sim::VehicleContactGate());
	}
	for (size_t t = 0; t < stumps_.size(); ++t) {
		if (!stumps_[t]) {
			continue;
		}
		const gp::TreePartBox &box = stumps_[t]->box;
		if (world_ != nullptr && !world_->has_box(uint32_t(t))) {
			(void)world_->add_box(
					uint32_t(t), box.frame, box.half_extents, trunk_tags_[t], uint32_t(trees_->objects[t]));
		}
		if (vehicles_ != nullptr && !vehicles_->has_box(uint32_t(t))) {
			(void)vehicles_->add_box(uint32_t(t), box.frame, box.half_extents);
		}
	}
}

std::optional<size_t> ServerTrees::tree_of(uint32_t p_object) const {
	if (p_object == sim::kNoStaticObject) {
		return std::nullopt;
	}
	const auto it = tree_of_object_.find(p_object);
	if (it == tree_of_object_.end() || !damage_[it->second]) {
		return std::nullopt;
	}
	return it->second;
}

// WHY: a dev request names a tree by a point beside it, so the breakable tree whose stem stands nearest is taken.
std::optional<size_t> ServerTrees::tree_near(const sim::Vec3 &p_point) const {
	std::optional<size_t> best;
	float best_distance = 0.0f;
	for (size_t t = 0; t < damage_.size(); ++t) {
		if (!damage_[t]) {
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
		return p_tree < damage_.size() ? trees_->trees[p_tree].transform.trans : sim::Vec3{};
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
	const std::optional<size_t> tree = tree_of(p_impact.object);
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
	// SOURCE: notes R17-VG-impact I3 and its checker: a bullet passing a penetrable surface makes no tree impact, and
	// one stopped by a surface it cannot pass credits the tree once, so no bullet hits a tree twice.
	if (p_impact.penetrated) {
		return;
	}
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

// SOURCE: notes R13-VG-nodes N1 and its checker: a physics collision hits by CollisionImpactMultiplier x m s 0.0005
// along the other body's velocity, uncapped on the server, with the collision flag.
// INFERRED: s and D are the vehicle's velocity at the contact point, the tree being static. Settle: the velocities
// N1's relative speed reads.
// STAND-IN: no vehicle carries physics-entity creation flag bit 19 of N1's 1 m drop and quarter rule; its setter has
// no callers and testers skip flagged bodies. Settle: which bodies carry it (notes R18-VG-treerem not found).
// INFERRED: an intact tree's body has its origin at the tree's base. Settle: notes R17-VG-impact / R18-VG-treerem
// not found.
std::optional<gp::TreeImpact> ServerTrees::collision_impact(
		const sim::VehicleObjectContact &p_contact, size_t p_tree) const {
	gp::TreeContact c;
	c.point = p_contact.point;
	c.velocity = p_contact.velocity;
	c.relative_speed = vec::length(p_contact.velocity);
	c.mass = p_contact.mass;
	c.reference_y = p_contact.box != sim::kNoVehicleBox && stumps_[p_tree] ? stumps_[p_tree]->box.frame.trans.y
																		   : trees_->trees[p_tree].transform.trans.y;
	return gp::tree_collision_impact(c, damage_[p_tree]->data().collision_impact_multiplier, false);
}

// STAND-IN: a vehicle contact that breaks its tree or uproots its stump pushes nothing back, so the vehicle drives on
// through. Settle: whether Havok still solves the contact whose callback removed the body (notes R15-VG-split S1b).
bool ServerTrees::passes(const sim::VehicleObjectContact &p_contact) const {
	if (!on()) {
		return false;
	}
	if (p_contact.box != sim::kNoVehicleBox) {
		const size_t t = p_contact.box;
		if (t >= damage_.size() || !damage_[t] || !stumps_[t] || !collision_impact(p_contact, t)) {
			return false;
		}
		gp::TreeDamage probe = *damage_[t];
		return probe.uproot();
	}
	const std::optional<size_t> t = tree_of(p_contact.object);
	if (!t || sim::StaticDrops::holds(*drops_->snapshot(), p_contact.object)) {
		return false;
	}
	const std::optional<gp::TreeImpact> i = collision_impact(p_contact, *t);
	if (!i) {
		return false;
	}
	gp::TreeDamage probe = *damage_[*t];
	return probe.impact(*i).has_value();
}

// SOURCE: notes R13-VG-nodes N1, N4 and N5: a vehicle meeting a tree's own body hits it as a collision, and one
// meeting a broken tree's stump, the root part, uproots it.
// INFERRED: the intact tree's own body counts as the root body N4 accepts. Settle: the body N4's test compares.
void ServerTrees::collide(std::span<const sim::VehicleObjectContact> p_contacts) {
	if (!on()) {
		return;
	}
	for (const sim::VehicleObjectContact &c : p_contacts) {
		++stats_.collisions;
		if (c.box != sim::kNoVehicleBox) {
			if (c.box < damage_.size() && damage_[c.box] && collision_impact(c, c.box)) {
				uproot(c.box, c.point);
			}
			continue;
		}
		const std::optional<size_t> t = tree_of(c.object);
		if (!t) {
			continue;
		}
		if (const std::optional<gp::TreeImpact> i = collision_impact(c, *t)) {
			(void)hit(*t, *i);
		}
	}
}

void ServerTrees::move(std::span<const TreeMover> p_movers) {
	if (!on()) {
		return;
	}
	std::vector<uint32_t> seen;
	for (const TreeMover &m : p_movers) {
		if (parts_->set_mover(m.slot, m.model, m.pose).ok()) {
			seen.push_back(m.slot);
		}
	}
	for (const uint32_t slot : movers_) {
		if (std::find(seen.begin(), seen.end(), slot) == seen.end()) {
			parts_->remove_mover(slot);
		}
	}
	movers_ = std::move(seen);
}

sim::TreePartSpec ServerTrees::spec(const gp::TreePartBox &p_box) const {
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
	return s;
}

void ServerTrees::place_stump(size_t p_tree, const gp::TreePartBox &p_box) {
	const uint32_t id = next_part_++;
	if (!parts_->add(id, spec(p_box)).ok()) {
		++stats_.part_failures;
	}
	stumps_[p_tree] = Stump{ id, p_box };
	if (world_ != nullptr &&
			!world_->add_box(uint32_t(p_tree), p_box.frame, p_box.half_extents, trunk_tags_[p_tree],
						   uint32_t(trees_->objects[p_tree]))
					.ok()) {
		++stats_.part_failures;
	}
	if (vehicles_ != nullptr && !vehicles_->add_box(uint32_t(p_tree), p_box.frame, p_box.half_extents).ok()) {
		++stats_.part_failures;
	}
}

void ServerTrees::clear_stump(size_t p_tree) {
	if (!stumps_[p_tree]) {
		return;
	}
	parts_->remove(stumps_[p_tree]->part);
	if (world_ != nullptr) {
		world_->remove_box(uint32_t(p_tree));
	}
	if (vehicles_ != nullptr) {
		vehicles_->remove_box(uint32_t(p_tree));
	}
	stumps_[p_tree].reset();
}

bool ServerTrees::moving() const {
	return std::any_of(entries_.begin(), entries_.end(), [](const Entry &p_e) { return !p_e.ripped; });
}

bool ServerTrees::stump(size_t p_tree) const {
	return p_tree < stumps_.size() && stumps_[p_tree].has_value();
}

bool ServerTrees::hinged(size_t p_tree) const {
	return std::any_of(entries_.begin(), entries_.end(),
			[&](const Entry &p_e) { return p_e.tree == p_tree && p_e.hinged && parts_->hinged(p_e.part); });
}

// SOURCE: notes R15-VG-split S1b, S1d to S1f: a break drops the tree's own body, rebuilds the never-simulated stump and
// adds the falling box, which takes the break impulse at the hit point.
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
	const uint32_t object = uint32_t(trees_->objects[p_tree]);
	drops_->drop(object);
	clear_stump(p_tree);
	place_stump(p_tree, parts.stump);
	const uint32_t id = next_part_++;
	if (!parts_->add(id, spec(parts.falling)).ok()) {
		++stats_.part_failures;
	}
	// SOURCE: notes R17-VG-hinge H1 and R18-VG-treerem H1 with their checkers: the hinge is made after the falling
	// part and before the impulse, with the planes limits rad(FallDirectionStart/End).
	bool hinged = false;
	if (const std::optional<gp::TreeHinge> h = gp::tree_break_hinge(parts, tree.data(), tree.placement())) {
		sim::TreePartHinge joint;
		joint.pivot = h->pivot;
		joint.twist_axis = h->twist_axis;
		joint.plane_axis = h->plane_axis;
		joint.twist_min = h->twist_min;
		joint.twist_max = h->twist_max;
		joint.cone_max = h->cone_max;
		joint.planes_min = h->planes_min;
		joint.planes_max = h->planes_max;
		hinged = parts_->hinge(id, joint).ok();
		stats_.part_failures += hinged ? 0 : 1;
	}
	parts_->push(id, b->impulse, b->point);
	entries_.push_back(Entry{ p_tree, b->node, id, parts });
	entries_.back().hinged = hinged;
	wires_.push_back(net::TreeBreakWire{ object, uint8_t(b->node), net::TreeBreakKind::Break, b->point, b->impulse });
	return b;
}

// SOURCE: notes R15-VG-split S4a and the R13-VG-nodes N6 checker: a body meeting a falling piece whose base is a stem
// position from 2 below StemBoneCount splits it at a joint above M 3, or else rips it when the rip rule allows.
// INFERRED: the hit is measured on the piece's rest pose, the piece's pose taken back off it, as the server does not
// simulate its trees. Settle: the frame the server's nearest-joint search reads.
void ServerTrees::touch(const sim::TreePartContact &p_contact) {
	size_t at = entries_.size();
	for (size_t e = 0; e < entries_.size(); ++e) {
		if (entries_[e].part == p_contact.part && !entries_[e].ripped) {
			at = e;
			break;
		}
	}
	if (at == entries_.size()) {
		return;
	}
	++stats_.part_collisions;
	const Entry &e = entries_[at];
	const gp::TreeDamage &tree = *damage_[e.tree];
	if (e.node < 2 || e.node >= tree.rig().stem_bones) {
		return;
	}
	const std::optional<float> m = gp::tree_collision_magnitude(
			tree.data().collision_impact_multiplier, p_contact.mass, vec::length(p_contact.velocity), false);
	const std::optional<sim::TreePartPose> pose = parts_->pose(e.part);
	if (!m || !(*m > gp::kTreeSplitMagnitude) || !pose) {
		return;
	}
	const core::Transform moved = part_transform(*pose).then_inner(e.shape.falling.frame.inverse());
	const sim::Vec3 rest = moved.inverse().transform_point(p_contact.point);
	if (const std::optional<uint32_t> joint = tree.split_joint(e.node, tree.model_point(rest))) {
		split(at, *joint, p_contact.point);
	} else if (tree.rip_allowed(e.node) && p_contact.mass >= gp::kTreeRipMassFloor) {
		rip(at, true);
	}
}

// SOURCE: notes R15-VG-split S4c and S4d: the old piece is replaced by a lower piece up to the joint's bone tip and an
// upper piece from the joint, each with its own entry.
// INFERRED: the two pieces start where the old piece lies, both rest boxes carried by its pose. Settle: the frames the
// split routine builds its parts in.
void ServerTrees::split(size_t p_entry, uint32_t p_joint, const sim::Vec3 &p_point) {
	const std::optional<sim::TreePartPose> pose = parts_->pose(entries_[p_entry].part);
	if (!pose) {
		return;
	}
	gp::TreeDamage &tree = *damage_[entries_[p_entry].tree];
	const uint32_t base = entries_[p_entry].node;
	const core::Transform moved = part_transform(*pose).then_inner(entries_[p_entry].shape.falling.frame.inverse());
	const gp::TreeSplitParts pieces =
			gp::tree_split_parts(tree.rig(), tree.data(), tree.placement(), base, p_joint, tree.nodes());
	tree.apply_split(base, p_joint);
	parts_->remove(entries_[p_entry].part);
	const uint32_t lower = next_part_++;
	const uint32_t upper = next_part_++;
	gp::TreePartBox low = pieces.lower.falling;
	gp::TreePartBox high = pieces.upper.falling;
	low.frame = moved.then_inner(low.frame);
	high.frame = moved.then_inner(high.frame);
	if (!parts_->add(lower, spec(low)).ok() || !parts_->add(upper, spec(high)).ok()) {
		++stats_.part_failures;
	}
	entries_[p_entry].part = lower;
	entries_[p_entry].shape = pieces.lower;
	const size_t tree_index = entries_[p_entry].tree;
	entries_.push_back(Entry{ tree_index, p_joint, upper, pieces.upper });
	++stats_.splits;
	net::TreeBreakWire w{ uint32_t(trees_->objects[tree_index]), uint8_t(base), net::TreeBreakKind::Split, p_point,
		sim::Vec3{} };
	w.joint = uint8_t(p_joint);
	wires_.push_back(w);
}

void ServerTrees::rip(size_t p_entry, bool p_collision) {
	Entry &e = entries_[p_entry];
	e.ripped = true;
	e.hinged = false;
	parts_->remove(e.part);
	++stats_.rips;
	stats_.collision_rips += p_collision ? 1 : 0;
	const gp::TreeDamage &tree = *damage_[e.tree];
	net::TreeBreakWire w{ uint32_t(trees_->objects[e.tree]), uint8_t(e.node), net::TreeBreakKind::Rip,
		tree.placement().trans, sim::Vec3{} };
	w.collision = p_collision;
	wires_.push_back(w);
}

// SOURCE: notes R13-VG-nodes N5 and R15-VG-split S6: an uprooted tree loses its stump part and its collision.
// INFERRED: a tree whose falling piece was ripped keeps its stump part, so it can still be uprooted. Settle: whether a
// rip clears the live-break-parts bit (notes R13-VG-nodes N1 effects checker).
void ServerTrees::uproot(size_t p_tree, const sim::Vec3 &p_point) {
	if (!damage_[p_tree]->uproot()) {
		return;
	}
	// SOURCE: notes R17-VG-hinge H6 and its checker: uprooting releases the hinge.
	for (Entry &e : entries_) {
		if (e.tree == p_tree && e.hinged) {
			parts_->release(e.part);
			e.hinged = false;
		}
	}
	clear_stump(p_tree);
	++stats_.uproots;
	wires_.push_back(net::TreeBreakWire{
			uint32_t(trees_->objects[p_tree]), uint8_t(1), net::TreeBreakKind::Uproot, p_point, sim::Vec3{} });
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
	const std::vector<sim::TreePartContact> touched(parts_->contacts().begin(), parts_->contacts().end());
	for (const sim::TreePartContact &c : touched) {
		touch(c);
	}
	for (size_t i = 0; i < entries_.size(); ++i) {
		Entry &e = entries_[i];
		e.moved = false;
		if (e.ripped) {
			continue;
		}
		e.age += sim::kTickSeconds;
		const gp::TreeDamage &tree = *damage_[e.tree];
		if (e.age >= tree.data().parts_time_to_live) {
			rip(i, false);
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

// INFERRED: a round restart stands every tree whole again, as BF3 repairs no live tree and only re-created trees are
// whole (notes R17-VG-reset R1). Settle: notes R18-VG-treerem not found (a BF3 restart reloads or resets in place).
void ServerTrees::restart() {
	if (!on()) {
		return;
	}
	for (const Entry &e : entries_) {
		parts_->remove(e.part);
	}
	for (size_t t = 0; t < damage_.size(); ++t) {
		clear_stump(t);
		if (damage_[t]) {
			const gp::TreePlacement &placed = trees_->trees[t];
			damage_[t].emplace(trees_->rigs[placed.rig], *trees_->breaks[placed.rig], placed.transform);
		}
	}
	drops_->clear();
	entries_.clear();
	wires_.clear();
	for (Viewer &v : viewers_) {
		v.sent = 0;
		v.posed = false;
	}
	++epoch_;
	++stats_.restarts;
}

std::optional<sim::TreePartPose> ServerTrees::part_pose(size_t p_entry) const {
	if (!on() || p_entry >= entries_.size() || entries_[p_entry].ripped) {
		return std::nullopt;
	}
	return parts_->pose(entries_[p_entry].part);
}

std::optional<sim::TreePartPose> ServerTrees::node_pose(size_t p_tree, uint32_t p_node) const {
	for (size_t e = 0; e < entries_.size(); ++e) {
		if (entries_[e].tree == p_tree && entries_[e].node == p_node) {
			return part_pose(e);
		}
	}
	return std::nullopt;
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
	// SOURCE: notes R17-VG-reset R3 with its checker: a viewer's first message is its initial state, which it replays.
	const bool initial = !v.posed;
	std::vector<net::TreePartWire> parts;
	for (const Entry &e : entries_) {
		if (!e.ripped && (e.moved || !v.posed)) {
			parts.push_back(part_wire(e));
		}
	}
	v.posed = true;
	size_t part = 0;
	// WHY: a viewer behind the tree epoch is sent one message even when nothing broke, so it stands its trees again.
	while (v.sent < wires_.size() || part < parts.size() || v.epoch != epoch_) {
		net::TreeStates m;
		m.server_tick = p_tick;
		m.epoch = epoch_;
		m.initial = initial;
		m.first_break = v.sent;
		const size_t breaks = std::min(wires_.size() - v.sent, net::kMaxTreeBreaksPerMessage);
		m.breaks.assign(wires_.begin() + v.sent, wires_.begin() + v.sent + breaks);
		v.sent += uint32_t(breaks);
		const size_t count = std::min(parts.size() - part, net::kMaxTreePartsPerMessage);
		m.parts.assign(parts.begin() + part, parts.begin() + part + count);
		part += count;
		const bool reliable = !m.breaks.empty() || v.epoch != epoch_ ||
				std::any_of(m.parts.begin(), m.parts.end(), [](const net::TreePartWire &p_w) { return p_w.settled; });
		v.epoch = epoch_;
		out.push_back(TreeMessage{ net::encode_tree_states(m), reliable });
		++stats_.messages;
	}
	return out;
}

}
