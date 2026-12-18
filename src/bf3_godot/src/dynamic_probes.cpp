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
	Binding &b = bound_[p_instance.get_id()];
	if (b.slot != p_slot || p_push_again) {
		b = Binding{ p_slot, p_instance };
	}
}

void DynamicProbes::collect_tree(const Node &p_root, std::vector<RID> &r_instances) const {
	if (const GeometryInstance3D *g = Object::cast_to<GeometryInstance3D>(&p_root)) {
		r_instances.push_back(g->get_instance());
	}
	for (int32_t c = 0; c < p_root.get_child_count(); ++c) {
		if (const Node *child = p_root.get_child(c)) {
			collect_tree(*child, r_instances);
		}
	}
}

// WHY: a tree's meshes come and go (catalog items), so its slot keeps exactly the instances under it this frame and
// never pushes to a freed one.
void DynamicProbes::bind_tree(render::ProbeSlotHandle p_slot, const Node &p_root) {
	std::vector<RID> now;
	collect_tree(p_root, now);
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
	stats_.bound = uint32_t(bound_.size());
	stats_.pushed = 0;
	RenderingServer *rs = RenderingServer::get_singleton();
	for (auto &entry : bound_) {
		Binding &b = entry.second;
		const uint64_t revision = slots_.revision(b.slot);
		if (revision == b.revision) {
			continue;
		}
		const bool first = b.revision == UINT64_MAX;
		b.revision = revision;
		b.rows = slots_.rows(b.slot);
		// SOURCE: notes R17-EN-dynprobe-update U7 and its checker K5: every owner's draw copies its slot's record
		// even while it is all zero before the first sample, so each bound instance carries the record flag.
		if (first) {
			rs->instance_geometry_set_shader_parameter(b.instance,
					to_godot(std::string(render::kLightMapOffsetInstance)), Vector4(0.0f, 0.0f, 0.0f, 1.0f));
			if (b.rows == render::ProbeRows{}) {
				++stats_.flagged;
				++stats_.zero_record_pushes;
			}
		}
		for (size_t c = 0; c < render::kObjectProbeInstance.size(); ++c) {
			const core::res::Vec4 &r = b.rows[c];
			rs->instance_geometry_set_shader_parameter(b.instance,
					to_godot(std::string(render::kObjectProbeInstance[c])), Vector4(r[0], r[1], r[2], r[3]));
		}
		const core::res::Vec4 &o = b.rows[render::kObjectProbeInstance.size()];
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
			carrying += entry.second.revision == slots_.revision(p_slot) && entry.second.rows == r ? 1u : 0u;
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
	const char *names[size_t(ProbeOwner::Count)] = { "soldiers", "own soldier", "vehicles", "wrecks", "deployables" };
	std::string owners;
	for (size_t o = 0; o < size_t(ProbeOwner::Count); ++o) {
		owners += core::fmt("%s%s %u, %u sampled", o == 0 ? "" : ", ", names[o], stats_.owners[o], stats_.sampled[o]);
	}
	return core::fmt("[probes] dynamic slots %s: %u live (%s), %u instances bound, %u culled dirty, %llu samples and "
					 "%llu row pushes over %llu frames, %llu first draws with the zero record; pass p50 %.1f us "
					 "p99 %.1f us max %.1f us, push p50 %.1f us p99 %.1f us max %.1f us",
			on_ ? "on" : "off", stats_.slots, owners.c_str(), stats_.bound, stats_.frame.culled_dirty,
			(unsigned long long)stats_.sampled_total, (unsigned long long)stats_.pushed_total,
			(unsigned long long)stats_.frames, (unsigned long long)stats_.first_drawn_total,
			core::rank_above(pass_us_, 0.5), core::rank_above(pass_us_, 0.99), core::rank_above(pass_us_, 1.0),
			core::rank_above(push_us_, 0.5), core::rank_above(push_us_, 0.99), core::rank_above(push_us_, 1.0));
}

}
