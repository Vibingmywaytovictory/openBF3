#include "dynamic_probes.h"

#include "godot_util.h"

#include "bf3/core/util/format.h"
#include "bf3/core/util/percentile.h"
#include "bf3/render/surface_light.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/geometry_instance3d.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/plane.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/vector4.hpp>

#include <chrono>
#include <iterator>
#include <set>
#include <vector>

namespace bf3::godot_side {

using namespace godot;

namespace {

using Clock = std::chrono::steady_clock;

float micros(Clock::time_point p_from, Clock::time_point p_to) {
	return std::chrono::duration<float, std::micro>(p_to - p_from).count();
}

// WHY: the last 65536 frames bound what a long session keeps for the timing report.
constexpr size_t kTimedProbeFrames = 65536;

}

void DynamicProbes::build(std::shared_ptr<const render::LevelScenePlan> p_plan, bool p_on) {
	clear();
	plan_ = std::move(p_plan);
	// WHY: --look-off=dyn-probes turns the slots off with the sky-ambient look, for before/after captures.
	static const bool off = ("," + user_arg_value("look-off") + ",").find(",dyn-probes,") != std::string::npos;
	on_ = !off && p_on && plan_ != nullptr && plan_->probe_field.on;
	if (!on_) {
		return;
	}
	slots_ = render::ProbeSlots(
			&plan_->probe_field, render::ProbeSlotSettings{ plan_->probe.probe_jobs, plan_->probe.probe_force_update });
}

void DynamicProbes::clear() {
	slots_ = render::ProbeSlots();
	bound_.clear();
	owner_of_.clear();
	stats_ = DynamicProbeStats{};
	pass_us_.clear();
	push_us_.clear();
	character_enable_ = false;
	lighting_ = render::CharacterLighting{};
	character_frame_ = false;
	character_rows_ = render::ProbeRows{};
	character_direction_ = {};
	character_row0_ = {};
	character_row2_ = {};
	describe_char3p_ = 0;
	describe_own1p_ = 0;
	describe_noprobe_ = 0;
	describe_sample_ = false;
	describe_slot_ = render::ProbeRows{};
	describe_pushed_ = render::ProbeRows{};
	plan_.reset();
	on_ = false;
}

// SOURCE: notes R17-EN-dynprobe-owners O1-O5 and its checker K2-K7: every dynamic owner's slot has radius 5 m and,
// with no mesh asset passed, the interpolated kind.
render::ProbeSlotHandle DynamicProbes::allocate(const core::Vec3 &p_position, ProbeOwner p_owner) {
	if (!on_) {
		return render::kNoProbeSlot;
	}
	const render::ProbeSlotHandle h = slots_.allocate(p_position, render::kDynamicProbeRadius,
			render::ProbeSlotKind::Interpolated,
			p_owner == ProbeOwner::Deployable ? render::ProbeSlotBirth::FirstDraw : render::ProbeSlotBirth::Created);
	if (h >= owner_of_.size()) {
		owner_of_.resize(size_t(h) + 1, ProbeOwner::Count);
	}
	owner_of_[h] = p_owner;
	return h;
}

void DynamicProbes::release(render::ProbeSlotHandle p_slot) {
	if (!slots_.valid(p_slot)) {
		return;
	}
	for (auto it = bound_.begin(); it != bound_.end();) {
		it = it->second.slot == p_slot ? bound_.erase(it) : std::next(it);
	}
	slots_.release(p_slot);
	owner_of_[p_slot] = ProbeOwner::Count;
}

void DynamicProbes::set_position(render::ProbeSlotHandle p_slot, const core::Vec3 &p_position) {
	slots_.set_position(p_slot, p_position);
}

void DynamicProbes::bind(render::ProbeSlotHandle p_slot, const RID &p_instance, bool p_push_again) {
	if (!slots_.valid(p_slot) || !p_instance.is_valid()) {
		return;
	}
	const ProbeOwner owner = p_slot < owner_of_.size() ? owner_of_[p_slot] : ProbeOwner::Count;
	// SOURCE: notes R17-EN-dynprobe-shading S2, S3: soldiers take the character light (the 1p view flag is true only
	// for the local first-person draw); vehicles, wrecks and deployables do not.
	const bool character = owner == ProbeOwner::Soldier || owner == ProbeOwner::OwnSoldier;
	Binding &b = bound_[p_instance.get_id()];
	if (b.slot != p_slot || b.no_probe || p_push_again) {
		b = Binding{ p_slot, p_instance };
		b.character = character;
		b.first_person = owner == ProbeOwner::OwnSoldier;
	}
}

// SOURCE: notes R21-EN-charaxes D4, D6 and its checker: the 1p weapon mesh is the soldier draw's one record with a
// null probe; a null probe draws with no probe state.
// INFERRED: a null probe draws zero radiance (notes R17-EN-dynprobe-shading S7). Settle: the shader state read.
void DynamicProbes::bind_no_probe(const RID &p_instance) {
	if (!on_ || !p_instance.is_valid()) {
		return;
	}
	Binding &b = bound_[p_instance.get_id()];
	if (b.slot != render::kNoProbeSlot || !b.no_probe) {
		b = Binding{ render::kNoProbeSlot, p_instance };
		b.no_probe = true;
	}
}

void DynamicProbes::collect_tree(const Node &p_root, std::vector<RID> &r_instances, uint64_t p_exclude_id) const {
	if (const GeometryInstance3D *g = Object::cast_to<GeometryInstance3D>(&p_root)) {
		const RID instance = g->get_instance();
		if (instance.is_valid() && instance.get_id() != p_exclude_id) {
			r_instances.push_back(instance);
		}
	}
	for (int32_t c = 0; c < p_root.get_child_count(); ++c) {
		if (const Node *child = p_root.get_child(c)) {
			collect_tree(*child, r_instances, p_exclude_id);
		}
	}
}

// WHY: a tree's meshes come and go (catalog items), so its slot keeps exactly the instances under it this frame and
// never pushes to a freed one.
// SOURCE: notes R21-EN-charaxes D1, D4, D6: the one 1p-only record with no probe is the weapon mesh; the rest of
// the 1p view keeps the soldier's record.
void DynamicProbes::bind_tree(
		render::ProbeSlotHandle p_slot, const Node &p_root, const RID &p_exclude) {
	const uint64_t exclude_id = p_exclude.is_valid() ? p_exclude.get_id() : 0;
	std::vector<RID> now;
	collect_tree(p_root, now, exclude_id);
	std::set<uint64_t> ids;
	for (const RID &r : now) {
		ids.insert(r.get_id());
	}
	for (auto it = bound_.begin(); it != bound_.end();) {
		it = it->second.slot == p_slot && ids.count(it->first) == 0 ? bound_.erase(it) : std::next(it);
	}
	for (const RID &r : now) {
		bind(p_slot, r);
	}
	if (p_exclude.is_valid()) {
		bind_no_probe(p_exclude);
	}
}

void DynamicProbes::set_character_light(bool p_character_lighting_enable, const render::CharacterLighting &p_light) {
	character_enable_ = p_character_lighting_enable;
	lighting_ = p_light;
}

render::ProbeRows DynamicProbes::desired_rows(
		const Binding &p_binding, const render::ProbeRows &p_slot_rows) const {
	if (p_binding.no_probe) {
		return render::ProbeRows{};
	}
	if (!p_binding.character || !character_frame_) {
		return p_slot_rows;
	}
	return render::combine_character_light(p_slot_rows, character_rows_, lighting_, true, p_binding.first_person);
}

// INFERRED: Godot's six view-frustum planes stand for the 8-plane sphere test (notes R17-EN-dynprobe-update U4).
// Settle: the two other planes named.
// SOURCE: notes R17-EN-dynprobe-update U4 and U6: the pass runs once a rendered frame and the draws copy the record
// after it.
void DynamicProbes::update(const Camera3D *p_camera) {
	if (!on_) {
		return;
	}
	const Clock::time_point t0 = Clock::now();
	std::vector<render::ProbeCullPlane> frustum;
	if (p_camera != nullptr) {
		const TypedArray<Plane> planes = p_camera->get_frustum();
		for (int64_t i = 0; i < planes.size(); ++i) {
			const Plane p = planes[i];
			frustum.push_back({ { float(p.normal.x), float(p.normal.y), float(p.normal.z) }, float(p.d) });
		}
	}
	stats_.frame = slots_.update(frustum);
	const Clock::time_point t1 = Clock::now();
	++stats_.frames;
	stats_.sampled_total += stats_.frame.sampled;
	stats_.first_drawn_total += stats_.frame.first_drawn;
	stats_.slots = slots_.live();
	stats_.owners = {};
	stats_.sampled = {};
	for (size_t h = 0; h < owner_of_.size(); ++h) {
		if (owner_of_[h] != ProbeOwner::Count) {
			++stats_.owners[size_t(owner_of_[h])];
			stats_.sampled[size_t(owner_of_[h])] += slots_.revision(render::ProbeSlotHandle(h)) > 0 ? 1u : 0u;
		}
	}
	// SOURCE: notes R21-EN-charaxes C1-C4 and its checker: the character-light direction is rebuilt once a frame from
	// the active camera's world transform (row0 = basis.x right, row2 = basis.z backward), no transpose or negation.
	character_frame_ = false;
	character_rows_ = render::ProbeRows{};
	character_direction_ = {};
	character_row0_ = {};
	character_row2_ = {};
	if (character_enable_ && lighting_.character_light_enable) {
		bool ready = true;
		if (lighting_.lock_to_camera_direction) {
			if (p_camera != nullptr) {
				const Transform3D at = p_camera->get_global_transform();
				const Vector3 r0 = at.basis.get_column(0);
				const Vector3 r2 = at.basis.get_column(2);
				character_row0_ = { float(r0.x), float(r0.y), float(r0.z) };
				character_row2_ = { float(r2.x), float(r2.y), float(r2.z) };
			} else {
				ready = false;
			}
		}
		if (ready) {
			character_direction_ =
					render::character_light_view_direction(lighting_, character_row0_, character_row2_);
			character_rows_ = render::character_light_rows(lighting_, character_direction_);
			character_frame_ = true;
		}
	}
	stats_.bound = uint32_t(bound_.size());
	stats_.pushed = 0;
	stats_.character_bound = 0;
	stats_.no_probe_bound = 0;
	describe_char3p_ = 0;
	describe_own1p_ = 0;
	describe_noprobe_ = 0;
	describe_sample_ = false;
	describe_slot_ = render::ProbeRows{};
	describe_pushed_ = render::ProbeRows{};
	RenderingServer *rs = RenderingServer::get_singleton();
	for (auto &entry : bound_) {
		Binding &b = entry.second;
		if (b.no_probe) {
			++stats_.no_probe_bound;
			++describe_noprobe_;
			if (b.revision == UINT64_MAX) {
				b.revision = 0;
				b.rows = render::ProbeRows{};
				// SOURCE: notes R21-EN-charaxes D4 and its checker: the 1p weapon record's probe pointer is null; the
				// record flag makes the look shader read the zero rows as zero radiance, not the global probe.
				rs->instance_geometry_set_shader_parameter(b.instance,
						to_godot(std::string(render::kLightMapOffsetInstance)), Vector4(0.0f, 0.0f, 0.0f, 1.0f));
				for (size_t c = 0; c < render::kObjectProbeInstance.size(); ++c) {
					rs->instance_geometry_set_shader_parameter(b.instance,
							to_godot(std::string(render::kObjectProbeInstance[c])), Vector4(0.0f, 0.0f, 0.0f, 0.0f));
				}
				rs->instance_geometry_set_shader_parameter(b.instance,
						to_godot(std::string(render::kObjectProbeVisibilityInstance)), Vector4(0.0f, 0.0f, 0.0f, 0.0f));
				++stats_.pushed;
				++stats_.no_probe_pushes;
			}
			continue;
		}
		if (!slots_.valid(b.slot)) {
			continue;
		}
		const render::ProbeRows slot_rows = slots_.rows(b.slot);
		const render::ProbeRows desired = desired_rows(b, slot_rows);
		if (b.character) {
			++stats_.character_bound;
			if (b.first_person) {
				++describe_own1p_;
			} else {
				++describe_char3p_;
				if (!describe_sample_) {
					describe_sample_ = true;
					describe_slot_ = slot_rows;
					describe_pushed_ = desired;
				}
			}
		}
		const uint64_t revision = slots_.revision(b.slot);
		const bool first = b.revision == UINT64_MAX;
		if (!first && revision == b.revision && desired == b.rows) {
			continue;
		}
		b.revision = revision;
		b.rows = desired;
		// SOURCE: notes R17-EN-dynprobe-update U7 and its checker K5: every owner's draw copies its slot's record
		// even while it is all zero before the first sample, so each bound instance carries the record flag.
		if (first) {
			rs->instance_geometry_set_shader_parameter(b.instance,
					to_godot(std::string(render::kLightMapOffsetInstance)), Vector4(0.0f, 0.0f, 0.0f, 1.0f));
			if (desired == render::ProbeRows{}) {
				++stats_.flagged;
				++stats_.zero_record_pushes;
			}
		}
		for (size_t c = 0; c < render::kObjectProbeInstance.size(); ++c) {
			const core::res::Vec4 &r = desired[c];
			rs->instance_geometry_set_shader_parameter(b.instance,
					to_godot(std::string(render::kObjectProbeInstance[c])), Vector4(r[0], r[1], r[2], r[3]));
		}
		const core::res::Vec4 &o = desired[render::kObjectProbeInstance.size()];
		rs->instance_geometry_set_shader_parameter(b.instance,
				to_godot(std::string(render::kObjectProbeVisibilityInstance)), Vector4(o[0], o[1], o[2], o[3]));
		++stats_.pushed;
	}
	stats_.pushed_total += stats_.pushed;
	const Clock::time_point t2 = Clock::now();
	if (pass_us_.size() < kTimedProbeFrames) {
		pass_us_.push_back(micros(t0, t1));
		push_us_.push_back(micros(t1, t2));
	}
}

std::string DynamicProbes::describe_slot(render::ProbeSlotHandle p_slot, const char *p_owner) const {
	const core::Vec3 at = slots_.position(p_slot);
	const render::ProbeRows &r = slots_.rows(p_slot);
	uint32_t bound = 0, carrying = 0;
	for (const auto &entry : bound_) {
		if (entry.second.slot == p_slot) {
			++bound;
			const render::ProbeRows expected = desired_rows(entry.second, r);
			carrying += entry.second.revision != UINT64_MAX && entry.second.rows == expected ? 1u : 0u;
		}
	}
	std::string rows;
	const char *names[4] = { "R", "G", "B", "O" };
	for (size_t i = 0; i < r.size(); ++i) {
		rows += core::fmt(" %s (%.6f, %.6f, %.6f, %.6f)", names[i], double(r[i][0]), double(r[i][1]), double(r[i][2]),
				double(r[i][3]));
	}
	return core::fmt("[probes] %s slot at (%.3f, %.3f, %.3f)%s:%s, carried by %u of %u bound instances", p_owner,
			double(at.x), double(at.y), double(at.z), slots_.dirty(p_slot) ? " dirty" : "", rows.c_str(), carrying,
			bound);
}

std::string DynamicProbes::describe() const {
	const char *names[size_t(ProbeOwner::Count)] = { "soldiers", "own soldier", "vehicles", "wrecks", "deployables",
		"emitters" };
	std::string owners;
	for (size_t o = 0; o < size_t(ProbeOwner::Count); ++o) {
		owners += core::fmt("%s%s %u, %u sampled", o == 0 ? "" : ", ", names[o], stats_.owners[o], stats_.sampled[o]);
	}
	std::string line = core::fmt(
			"[probes] dynamic slots %s: %u live (%s), %u instances bound, %u culled dirty, %llu samples and "
			"%llu row pushes over %llu frames, %llu first draws with the zero record; pass p50 %.1f us "
			"p99 %.1f us max %.1f us, push p50 %.1f us p99 %.1f us max %.1f us",
			on_ ? "on" : "off", stats_.slots, owners.c_str(), stats_.bound, stats_.frame.culled_dirty,
			(unsigned long long)stats_.sampled_total, (unsigned long long)stats_.pushed_total,
			(unsigned long long)stats_.frames, (unsigned long long)stats_.first_drawn_total,
			core::rank_above(pass_us_, 0.5), core::rank_above(pass_us_, 0.99), core::rank_above(pass_us_, 1.0),
			core::rank_above(push_us_, 0.5), core::rank_above(push_us_, 0.99), core::rank_above(push_us_, 1.0));
	if (!on_) {
		return line;
	}
	const render::ProbeRows &cr = character_rows_;
	line += core::fmt(
			"\n[probes] character light %s: per-soldier %u, enable %u, %s, %s, first-person %u; camera right "
			"(%.6f, %.6f, %.6f) back (%.6f, %.6f, %.6f); d (%.6f, %.6f, %.6f); rows R (%.6f, %.6f, %.6f, %.6f) G "
			"(%.6f, %.6f, %.6f, %.6f) B (%.6f, %.6f, %.6f, %.6f); 3p %u bindings, 1p %u bindings, no-probe %u bindings",
			character_frame_ ? "on" : "off", unsigned(character_enable_), unsigned(lighting_.character_light_enable),
			lighting_.mode == render::CharacterLightingMode::Blend ? "Blend" : "Add",
			lighting_.lock_to_camera_direction ? "camera-locked" : "world", unsigned(lighting_.first_person_enable),
			double(character_row0_.x), double(character_row0_.y), double(character_row0_.z), double(character_row2_.x),
			double(character_row2_.y), double(character_row2_.z), double(character_direction_.x),
			double(character_direction_.y), double(character_direction_.z), double(cr[0][0]), double(cr[0][1]),
			double(cr[0][2]), double(cr[0][3]), double(cr[1][0]), double(cr[1][1]), double(cr[1][2]), double(cr[1][3]),
			double(cr[2][0]), double(cr[2][1]), double(cr[2][2]), double(cr[2][3]), describe_char3p_, describe_own1p_,
			describe_noprobe_);
	if (describe_sample_) {
		const render::ProbeRows &slot = describe_slot_;
		const render::ProbeRows &pushed = describe_pushed_;
		line += core::fmt(
				"\n[probes] character light 3p sample: slot R (%.6f, %.6f, %.6f, %.6f) G (%.6f, %.6f, %.6f, %.6f) B "
				"(%.6f, %.6f, %.6f, %.6f) O (%.6f, %.6f, %.6f, %.6f); pushed R (%.6f, %.6f, %.6f, %.6f) G (%.6f, %.6f, "
				"%.6f, %.6f) B (%.6f, %.6f, %.6f, %.6f) O (%.6f, %.6f, %.6f, %.6f)",
				double(slot[0][0]), double(slot[0][1]), double(slot[0][2]), double(slot[0][3]), double(slot[1][0]),
				double(slot[1][1]), double(slot[1][2]), double(slot[1][3]), double(slot[2][0]), double(slot[2][1]),
				double(slot[2][2]), double(slot[2][3]), double(slot[3][0]), double(slot[3][1]), double(slot[3][2]),
				double(slot[3][3]), double(pushed[0][0]), double(pushed[0][1]), double(pushed[0][2]),
				double(pushed[0][3]), double(pushed[1][0]), double(pushed[1][1]), double(pushed[1][2]),
				double(pushed[1][3]), double(pushed[2][0]), double(pushed[2][1]), double(pushed[2][2]),
				double(pushed[2][3]), double(pushed[3][0]), double(pushed[3][1]), double(pushed[3][2]),
				double(pushed[3][3]));
	}
	return line;
}

}
