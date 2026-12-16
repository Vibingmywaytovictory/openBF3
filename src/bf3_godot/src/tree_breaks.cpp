#include "tree_breaks.h"

#include "bf3/core/ant/ant_clip.h"
#include "bf3/host/client_session.h"
#include "tree_sources.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bf3::godot_side {

namespace {

namespace gp = bf3::core::gameplay;
namespace render = bf3::render;
namespace vec = bf3::core::vec;
using bf3::core::Transform;
using bf3::core::Vec3;

}

void TreeBreaks::reset(const render::LevelTrees *p_trees) {
	trees_ = p_trees;
	tree_of_object_.clear();
	nodes_.clear();
	parts_.clear();
	effects_.clear();
	breaks_taken_ = 0;
	poses_taken_ = 0;
	contacts_taken_ = 0;
	epoch_ = 0;
	uprooted_.assign(trees_ != nullptr ? trees_->trees.size() : 0, 0);
	if (trees_ == nullptr) {
		return;
	}
	for (size_t t = 0; t < trees_->objects.size(); ++t) {
		tree_of_object_.emplace(uint64_t(trees_->objects[t]), t);
	}
}

bool TreeBreaks::live_parts(size_t p_tree) const {
	return p_tree < uprooted_.size() && uprooted_[p_tree] == 0 &&
			std::any_of(parts_.begin(), parts_.end(), [&](const Part &p_p) { return p_p.tree == p_tree; });
}

const gp::TreeEffects *TreeBreaks::names(size_t p_tree) const {
	if (trees_ == nullptr || p_tree >= trees_->trees.size()) {
		return nullptr;
	}
	const uint32_t rig = trees_->trees[p_tree].rig;
	return rig < trees_->effects.size() ? &trees_->effects[rig] : nullptr;
}

// SOURCE: notes R17-VG-effects E10 and its checker: a client queues each effect's blueprint with its transform, and a
// null blueprint spawns nothing.
void TreeBreaks::spawn(size_t p_tree, std::string gp::TreeEffects::*p_effect, const Transform &p_transform) {
	const gp::TreeEffects *n = names(p_tree);
	if (n == nullptr || (n->*p_effect).empty()) {
		return;
	}
	effects_.push_back(TreeEffect{ n->*p_effect, p_transform, p_tree });
	++stats_.effects;
}

void TreeBreaks::started(const TreeEffect &p_effect, bool p_ok) {
	if (!p_ok) {
		++stats_.effects_failed;
		return;
	}
	++stats_.effects_started;
	const auto it = started_by_name_.find(p_effect.blueprint);
	if (it == started_by_name_.end()) {
		started_by_name_.emplace(std::string(p_effect.blueprint), 1u);
	} else {
		++it->second;
	}
}

std::string TreeBreaks::describe_effects() const {
	char head[160];
	std::snprintf(head, sizeof(head), "[tree effects] %llu queued, %llu started, %llu failed",
			(unsigned long long)stats_.effects, (unsigned long long)stats_.effects_started,
			(unsigned long long)stats_.effects_failed);
	std::string out = head;
	for (const auto &[name, count] : started_by_name_) {
		out += "; " + name + " x" + std::to_string(count);
	}
	return out;
}

// SOURCE: notes R17-VG-effects transforms and its checker: the tree's placement transform, its rows carrying the
// instance scale.
Transform TreeBreaks::placement(size_t p_tree) const {
	const bf3::core::level::LevelTransform &t = trees_->trees[p_tree].transform;
	return Transform{ vec::scale(t.right, t.scale), vec::scale(t.up, t.scale), vec::scale(t.forward, t.scale),
		t.trans };
}

// SOURCE: notes R17-VG-effects E5 to E8 and its checker: a node's effect frame is its simulation frame composed with
// the placement; a tree not set up composes its rest frame.
// INFERRED: that composition is the node's world frame, the skin's tree matrix over the frame (notes R6-VG2-bones S2
// 3f). Settle: the space of the simulation frame the effect routine reads.
Transform TreeBreaks::node_frame(size_t p_tree, uint32_t p_node, const render::TreeForest &p_forest) const {
	const bf3::core::level::LevelTransform &placed = trees_->trees[p_tree].transform;
	const render::TreeSim *sim = p_forest.sim(p_tree);
	if (sim == nullptr || p_node >= sim->frames().size()) {
		const std::shared_ptr<const gp::TreeRig> &rig = trees_->rigs[trees_->trees[p_tree].rig];
		return rig != nullptr && p_node < rig->bones() ? placement(p_tree).then_inner(rig->rest_frames[p_node])
													   : placement(p_tree);
	}
	const float s = placed.axis_scales().x;
	const Transform tree{ Vec3{ s, 0.0f, 0.0f }, Vec3{ 0.0f, s, 0.0f }, Vec3{ 0.0f, 0.0f, s }, placed.trans };
	return tree.then_inner(sim->frames()[p_node]);
}

TreeBreaks::Part *TreeBreaks::find(uint32_t p_object, uint32_t p_node) {
	const auto it = tree_of_object_.find(uint64_t(p_object));
	if (it == tree_of_object_.end()) {
		return nullptr;
	}
	for (Part &p : parts_) {
		if (p.tree == it->second && p.node == p_node) {
			return &p;
		}
	}
	return nullptr;
}

// SOURCE: notes R13-VG-nodes N4 to N6, R15-VG-split S1, S3, S4d and S6: a client applies a replicated break, split,
// rip or uproot with the same flags and moves its parts only by the server's poses.
// SOURCE: notes R17-VG-effects E5 to E8 and R17-VG-reset R4, checker-confirmed: a live break spawns TreeFallEffect or
// StemRipEffect at the node, a split and a collision rip StemRipEffect; a joiner's replay spawns only the splits'.
// INFERRED: a replayed uproot spawns its effect, as the per-update reader applies it. Settle: notes R17-VG-reset Not
// found (the change bits of a new ghost's first per-update message).
void TreeBreaks::apply(const bf3::net::TreeBreakWire &p_wire, bool p_replay, render::TreeForest &r_forest) {
	const auto it = tree_of_object_.find(uint64_t(p_wire.object));
	if (it == tree_of_object_.end() || trees_ == nullptr) {
		++stats_.unknown;
		return;
	}
	const size_t t = it->second;
	if (p_wire.kind == bf3::net::TreeBreakKind::Rip) {
		if (Part *p = find(p_wire.object, p_wire.node)) {
			if (p_wire.collision && !p_replay) {
				spawn(t, &gp::TreeEffects::stem_rip,
						p->posed ? Transform::from_rotation_translation(p->rotation, p->position)
								 : node_frame(t, p_wire.node, r_forest));
			}
			p->ripped = true;
		}
		r_forest.rip_tree(t, p_wire.node);
		++stats_.rips;
		return;
	}
	if (p_wire.kind == bf3::net::TreeBreakKind::Uproot) {
		if (uprooted_[t] == 0) {
			spawn(t, &gp::TreeEffects::stem_rip, node_frame(t, 1, r_forest));
		}
		uprooted_[t] = 1;
		r_forest.uproot_tree(t);
		++stats_.uproots;
		return;
	}
	const gp::TreePlacement &placed = trees_->trees[t];
	const std::shared_ptr<const gp::TreeRig> &rig = trees_->rigs[placed.rig];
	const std::optional<gp::TreeBreakData> &data = trees_->breaks[placed.rig];
	std::vector<uint8_t> &nodes = nodes_[t];
	if (rig != nullptr) {
		nodes.resize(rig->bones(), 0);
	}
	if (p_wire.kind == bf3::net::TreeBreakKind::Split) {
		Part *lower = find(p_wire.object, p_wire.node);
		if (rig == nullptr || !data || lower == nullptr || p_wire.joint >= rig->bones() ||
				find(p_wire.object, p_wire.joint) != nullptr) {
			++stats_.unknown;
			return;
		}
		spawn(t, &gp::TreeEffects::stem_rip, node_frame(t, p_wire.joint, r_forest));
		const gp::TreeSplitParts pieces =
				gp::tree_split_parts(*rig, *data, placed.transform, p_wire.node, p_wire.joint, nodes);
		nodes[p_wire.joint] |= gp::tree_node::kKeepOwnMatrix | gp::tree_node::kPhysicsDriven;
		lower->shape = pieces.lower;
		lower->target.reset();
		lower->posed = false;
		Part upper;
		upper.tree = t;
		upper.node = p_wire.joint;
		upper.shape = pieces.upper;
		parts_.push_back(upper);
		r_forest.split_tree(t, p_wire.node, p_wire.joint);
		++stats_.splits;
		return;
	}
	if (rig == nullptr || !data || p_wire.node >= rig->bones() || find(p_wire.object, p_wire.node) != nullptr) {
		++stats_.unknown;
		return;
	}
	if (!p_replay) {
		spawn(t,
				gp::tree_break_effect(*rig, p_wire.node, nodes) == gp::TreeBreakEffect::TreeFall
						? &gp::TreeEffects::tree_fall
						: &gp::TreeEffects::stem_rip,
				node_frame(t, p_wire.node, r_forest));
	}
	nodes[p_wire.node] |= gp::tree_node::kKeepOwnMatrix | gp::tree_node::kPhysicsDriven;
	Part part;
	part.tree = t;
	part.node = p_wire.node;
	part.shape = gp::tree_break_parts(*rig, *data, placed.transform, p_wire.node, nodes);
	parts_.push_back(part);
	r_forest.break_tree(t, p_wire.node);
	++stats_.breaks;
}

// INFERRED: a new tree epoch, a round restart, stands every tree whole again, as only re-created trees are whole
// (notes R17-VG-reset R1). Settle: notes R17-VG-reset Not found (a BF3 restart reloads or resets in place).
void TreeBreaks::restore(render::TreeForest &r_forest) {
	r_forest.restore();
	nodes_.clear();
	parts_.clear();
	std::fill(uprooted_.begin(), uprooted_.end(), uint8_t(0));
	breaks_taken_ = 0;
	++stats_.restores;
}

void TreeBreaks::take(const bf3::host::PresentationFrame &p_frame, render::TreeForest &r_forest) {
	if (p_frame.tree_epoch != epoch_) {
		restore(r_forest);
		epoch_ = p_frame.tree_epoch;
	}
	const uint32_t total = p_frame.tree_break_total;
	const uint32_t oldest =
			total > bf3::host::kMaxPresentedTreeBreaks ? total - uint32_t(bf3::host::kMaxPresentedTreeBreaks) : 0u;
	for (uint32_t i = std::max(breaks_taken_, oldest); i < total; ++i) {
		apply(p_frame.tree_breaks[i % bf3::host::kMaxPresentedTreeBreaks], i < p_frame.tree_break_replayed, r_forest);
	}
	breaks_taken_ = std::max(breaks_taken_, total);
	const uint64_t poses = p_frame.tree_part_total;
	const uint64_t first =
			poses > bf3::host::kMaxPresentedTreeParts ? poses - uint64_t(bf3::host::kMaxPresentedTreeParts) : 0u;
	for (uint64_t i = std::max(poses_taken_, first); i < poses; ++i) {
		const bf3::net::TreePartWire &w = p_frame.tree_parts[i % bf3::host::kMaxPresentedTreeParts];
		if (Part *p = find(w.object, w.node)) {
			p->target = w;
			++stats_.poses;
		}
	}
	poses_taken_ = std::max(poses_taken_, poses);
	const uint64_t contacts = p_frame.tree_contact_total;
	contacts_taken_ = std::min(contacts_taken_, contacts);
	const uint64_t held = contacts > bf3::host::kMaxPresentedTreeContacts
			? contacts - uint64_t(bf3::host::kMaxPresentedTreeContacts)
			: 0u;
	for (uint64_t i = std::max(contacts_taken_, held); i < contacts; ++i) {
		contact(p_frame.tree_contacts[i % bf3::host::kMaxPresentedTreeContacts], r_forest);
	}
	contacts_taken_ = contacts;
}

// SOURCE: notes R17-VG-impact I1 and R17-VG-effects E1 with their checkers: a client tree's physics contact above
// 0.1 m/s makes an impact, which on a tree with no live parts spawns CollisionEffect at the placement.
// SOURCE: notes R13-VG-nodes N2 and N3 and their checker: every instance bends its subtree, stem nodes skipped
// when a physics body came with the impact.
// STAND-IN: only the own predicted vehicle's contacts reach a client's trees. Settle: client bodies for other
// vehicles and debris.
void TreeBreaks::contact(const bf3::host::PresentedTreeContact &p_contact, render::TreeForest &r_forest) {
	const auto it = tree_of_object_.find(uint64_t(p_contact.object));
	if (it == tree_of_object_.end() || trees_ == nullptr) {
		return;
	}
	const size_t t = it->second;
	const std::optional<gp::TreeBreakData> &data = trees_->breaks[trees_->trees[t].rig];
	gp::TreeContact c;
	c.point = p_contact.point;
	c.velocity = p_contact.velocity;
	c.relative_speed = vec::length(p_contact.velocity);
	c.mass = p_contact.mass;
	c.reference_y = trees_->trees[t].transform.trans.y;
	const std::optional<gp::TreeImpact> impact =
			gp::tree_collision_impact(c, data ? data->collision_impact_multiplier : 1.0f, true);
	if (!impact) {
		return;
	}
	++stats_.collisions;
	r_forest.bend_tree(t, impact->magnitude, impact->direction, true);
	++stats_.bends;
	if (!live_parts(t)) {
		spawn(t, &gp::TreeEffects::collision, placement(t));
	}
}

// SOURCE: notes R15-VG-split S2 and S1h: an unsettled part moves 7 dt of the way to its pose (slerp and lerp, no
// clamp), a settled one snaps to it; the broken node then takes its frame from the part.
// INFERRED: a part starts at the first pose it is sent. Settle: the client part's start pose (notes R15-VG-split S2).
void TreeBreaks::blend(float p_dt, render::TreeForest &r_forest) {
	if (trees_ == nullptr) {
		return;
	}
	const float k = gp::kTreePartBlendRate * p_dt;
	for (Part &p : parts_) {
		if (p.ripped) {
			continue;
		}
		if (p.target && !p.posed) {
			p.position = p.target->position;
			p.rotation = p.target->rotation;
			p.posed = true;
		} else if (p.target) {
			if (p.target->settled) {
				p.position = p.target->position;
				p.rotation = p.target->rotation;
			} else {
				p.position = vec::add(p.position, vec::scale(vec::sub(p.target->position, p.position), k));
				const bf3::core::ant::Quat q = bf3::core::ant::quat_slerp(
						bf3::core::ant::Quat{ p.rotation[0], p.rotation[1], p.rotation[2], p.rotation[3] },
						bf3::core::ant::Quat{ p.target->rotation[0], p.target->rotation[1], p.target->rotation[2],
								p.target->rotation[3] },
						k);
				p.rotation = { q.x, q.y, q.z, q.w };
			}
		}
		if (!p.posed) {
			continue;
		}
		const Transform pose = Transform::from_rotation_translation(p.rotation, p.position);
		const float up = std::clamp(vec::normalize(pose.up).y, -1.0f, 1.0f);
		stats_.largest_tilt_degrees = std::max(stats_.largest_tilt_degrees, std::acos(up) / bf3::core::kDegToRadF);
		r_forest.drive_tree(p.tree, p.node, gp::tree_node_frame(p.shape, pose, trees_->trees[p.tree].transform));
	}
}

// WHY: a part lies down once its piece has turned more than half way from upright.
std::string TreeBreaks::describe_parts() const {
	std::string list;
	size_t lying = 0, posed = 0;
	for (const Part &p : parts_) {
		if (trees_ == nullptr) {
			break;
		}
		const Transform pose = Transform::from_rotation_translation(p.rotation, p.position);
		const float tilt = std::acos(std::clamp(vec::normalize(pose.up).y, -1.0f, 1.0f)) / bf3::core::kDegToRadF;
		const bool shown = p.posed && !p.ripped;
		posed += shown ? 1 : 0;
		lying += shown && tilt > 45.0f ? 1 : 0;
		const bf3::core::Vec3 &base = trees_->trees[p.tree].transform.trans;
		char item[200];
		std::snprintf(item, sizeof(item),
				"; tree %zu node %u%s%s%s at (%.1f %.1f %.1f), %.1f m from its base, tilt %.0f", p.tree,
				unsigned(p.node), p.ripped ? " ripped" : "", p.posed ? "" : " unposed", p.target ? "" : " no target",
				double(p.position.x), double(p.position.y), double(p.position.z),
				double(vec::length(vec::sub(p.position, base))), double(tilt));
		list += item;
	}
	char head[160];
	std::snprintf(head, sizeof(head),
			"[tree parts] %zu parts, %zu posed, %zu lying; %llu splits, %llu rips, %llu uproots", parts_.size(), posed,
			lying, (unsigned long long)stats_.splits, (unsigned long long)stats_.rips,
			(unsigned long long)stats_.uproots);
	return head + list;
}

std::optional<Transform> TreeBreaks::pose(uint32_t p_object, uint32_t p_node) const {
	const auto it = tree_of_object_.find(uint64_t(p_object));
	if (it == tree_of_object_.end()) {
		return std::nullopt;
	}
	for (const Part &p : parts_) {
		if (p.tree == it->second && p.node == p_node && !p.ripped && p.posed) {
			return Transform::from_rotation_translation(p.rotation, p.position);
		}
	}
	return std::nullopt;
}

// SOURCE: notes R13-VG-nodes N1 and N3: a client tree bends from node 1 by min(8, 0.01 ImpactImpulse) for a bullet,
// 0.005 ImpactImpulse above 50 for a missile and 0.15 ShockwaveImpulse above 50 for an explosion.
// SOURCE: notes R17-VG-effects E2 and its checker: a client bullet hit on a tree with no live parts spawns its
// BulletImpactEffect at the placement.
// STAND-IN: a bullet's direction is taken against its impact's surface normal, as presented impacts carry no travel
// direction. Settle: the impact event carrying the bullet's velocity.
// INFERRED: an explosion bends every tree within its largest radius, as on the server. Settle: the explosion's tree
// query (notes R15-VG-break-vectors Not found).
void TreeBreaks::bend(std::span<const bf3::present::PresentEvent> p_events, std::span<const gp::WeaponDef> p_defs,
		std::span<const gp::WeaponDef> p_vehicle_defs, render::TreeForest &r_forest) {
	for (const bf3::present::PresentEvent &e : p_events) {
		const gp::WeaponDef *def = tree_weapon_def(e.def, p_defs, p_vehicle_defs);
		if (def == nullptr) {
			continue;
		}
		const Vec3 at{ e.pos[0], e.pos[1], e.pos[2] };
		if (e.kind == bf3::present::PresentKind::Impact) {
			const std::optional<size_t> t = r_forest.tree_at(at);
			const Vec3 normal{ e.dir[0], e.dir[1], e.dir[2] };
			if (!t || !(vec::length(normal) > 0.0f)) {
				continue;
			}
			if (def->projectile.kind == gp::ProjectileKind::Bullet && !live_parts(*t)) {
				spawn(*t, &gp::TreeEffects::bullet_impact, placement(*t));
			}
			const std::optional<float> m = def->projectile.kind == gp::ProjectileKind::Missile
					? gp::tree_missile_magnitude(def->projectile.impact_impulse)
					: std::optional<float>(gp::tree_bullet_magnitude(def->projectile.impact_impulse));
			if (m) {
				r_forest.bend_tree(*t, *m, vec::scale(vec::normalize(normal), -1.0f));
				++stats_.bends;
			}
		} else if (e.kind == bf3::present::PresentKind::Detonation) {
			const bool dud = (e.flags & bf3::present::flags::kDud) != 0;
			const gp::Explosion &x = dud ? def->projectile.dud_explosion : def->projectile.explosion;
			const float reach = std::max({ x.inner_blast_radius, x.blast_radius, x.shockwave_radius });
			if (!x.present) {
				continue;
			}
			for (size_t t = 0; t < r_forest.trees(); ++t) {
				const Vec3 &tree = r_forest.placement(t).transform.trans;
				if (vec::length(vec::sub(tree, at)) > reach) {
					continue;
				}
				if (const std::optional<gp::TreeImpact> i = gp::tree_explosion_impact(at, tree, x.shockwave_impulse)) {
					r_forest.bend_tree(t, i->magnitude, i->direction);
					++stats_.bends;
				}
			}
		}
	}
}

// SOURCE: notes R17-VG-effects E3, E4 and E9 with its checker: influence events spawn their effects at the placement,
// a ground impact GroundImpactEffect at the placement moved by s x the last stem node's simulation position.
void TreeBreaks::forest_effects(const render::TreeForest &p_forest) {
	if (trees_ == nullptr) {
		return;
	}
	for (const auto &[t, event] : p_forest.events()) {
		if (event == render::TreeInfluenceEvent::LocalWind) {
			spawn(t, &gp::TreeEffects::local_wind, placement(t));
		} else if (event == render::TreeInfluenceEvent::SplashNear) {
			spawn(t, &gp::TreeEffects::splash_near, placement(t));
		} else if (event == render::TreeInfluenceEvent::SplashDistant) {
			spawn(t, &gp::TreeEffects::splash_distant, placement(t));
		}
	}
	for (const size_t t : p_forest.ground_impacts()) {
		const render::TreeSim *sim = p_forest.sim(t);
		if (sim == nullptr || sim->rig().stem_bones == 0) {
			continue;
		}
		Transform at = placement(t);
		at.trans = vec::add(at.trans,
				vec::scale(sim->positions()[sim->rig().stem_bones - 1], trees_->trees[t].transform.axis_scales().x));
		spawn(t, &gp::TreeEffects::ground_impact, at);
	}
}
}
