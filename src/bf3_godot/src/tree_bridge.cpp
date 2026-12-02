#include "tree_bridge.h"

#include "level_upload.h"

#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/transform3d.hpp>

#include <algorithm>
#include <cstdio>

namespace bf3::godot_side {

using namespace godot;
namespace render = bf3::render;

namespace {

Transform3D bone_transform(const bf3::core::Transform &p_t) {
	return Transform3D(Basis(p_t.right.x, p_t.up.x, p_t.forward.x, p_t.right.y, p_t.up.y, p_t.forward.y, p_t.right.z,
							   p_t.up.z, p_t.forward.z),
			Vector3(p_t.trans.x, p_t.trans.y, p_t.trans.z));
}

}

TreeBridge::~TreeBridge() {
	free_all();
}

void TreeBridge::free_all() {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr) {
		for (const RID &s : skeletons_) {
			if (s.is_valid()) {
				rs->free_rid(s);
			}
		}
	}
	skeletons_.clear();
	sent_.clear();
	first_pose_.clear();
	travel_.clear();
	fed_level_ = false;
	instance_of_tree_.clear();
	forest_.reset();
	plan_.reset();
	posed_ = 0;
}

void TreeBridge::update(const LevelUpload &p_upload, const std::shared_ptr<const render::LevelScenePlan> &p_plan,
		const render::LookFrame *p_look, const Vector3 &p_camera, double p_delta) {
	if (p_plan != plan_) {
		free_all();
		plan_ = p_plan;
		if (plan_ == nullptr || plan_->trees.trees.empty()) {
			return;
		}
		forest_ = std::make_unique<render::TreeForest>(plan_->trees.rigs, plan_->trees.trees);
		forest_->keep_poses(true);
		instance_of_tree_.assign(plan_->trees.trees.size(), UINT32_MAX);
		skeletons_.assign(plan_->trees.trees.size(), RID());
		sent_.assign(plan_->trees.trees.size(), {});
		first_pose_.assign(plan_->trees.trees.size(), {});
		travel_.assign(plan_->trees.trees.size(), -1.0f);
		for (size_t i = 0; i < plan_->instances.size(); ++i) {
			const uint32_t tree = plan_->instances[i].tree;
			if (tree < instance_of_tree_.size()) {
				instance_of_tree_[tree] = uint32_t(i);
			}
		}
	}
	if (forest_ == nullptr) {
		return;
	}
	// SOURCE: notes R12-VG-wind W2 and W3: with a visual-environment manager the trees read its blended wind, the
	// default block when no environment has a wind.
	const std::optional<render::LevelWind> level = p_look != nullptr
			? std::optional<render::LevelWind>(render::LevelWind{ p_look->wind_direction, p_look->wind_strength })
			: std::nullopt;
	fed_level_ = level.has_value();
	fed_ = level.value_or(render::LevelWind{});
	forest_->frame(
			float(p_delta), { float(p_camera.x), float(p_camera.y), float(p_camera.z) }, render::tree_wind({}, level));
	RenderingServer *rs = RenderingServer::get_singleton();
	for (size_t t = 0; t < forest_->trees(); ++t) {
		const render::TreeSim *sim = forest_->sim(t);
		// SOURCE: notes R6-VG2-rate (new trees): a tree draws with its instance matrix until its pre-simulation has run.
		if (sim == nullptr || !forest_->stepped(t) || !forest_->posed(t)) {
			continue;
		}
		const bool fresh = !skeletons_[t].is_valid();
		// WHY: the bones change only on the 0.015 s steps (notes R6-VG2-rate rule 3), so a frame without one keeps the
		// pose already uploaded, and a bone whose pose did not change is not sent again.
		if (!fresh && !forest_->moved(t)) {
			continue;
		}
		const RID instance = p_upload.plan_instance(instance_of_tree_[t]);
		const std::vector<bf3::core::Transform> &offsets = forest_->poses(t);
		if (!instance.is_valid() || offsets.empty()) {
			continue;
		}
		std::vector<bf3::core::Transform> &sent = sent_[t];
		if (fresh) {
			skeletons_[t] = rs->skeleton_create();
			rs->skeleton_allocate_data(skeletons_[t], int32_t(offsets.size()), false);
			rs->instance_attach_skeleton(instance, skeletons_[t]);
			sent.assign(offsets.size(), bf3::core::Transform{});
		}
		for (size_t b = 0; b < offsets.size(); ++b) {
			if (!fresh && sent[b] == offsets[b]) {
				continue;
			}
			rs->skeleton_bone_set_transform(skeletons_[t], int32_t(b), bone_transform(offsets[b]));
			sent[b] = offsets[b];
		}
		const float scale = forest_->placement(t).transform.axis_scales().x;
		std::vector<bf3::core::Vec3> &first = first_pose_[t];
		if (first.empty()) {
			for (const bf3::core::Transform &f : sim->frames()) {
				first.push_back(f.trans);
			}
			travel_[t] = 0.0f;
		}
		for (size_t b = 0; b < first.size(); ++b) {
			const float moved = bf3::core::vec::length(bf3::core::vec::sub(sim->frames()[b].trans, first[b])) * scale;
			travel_[t] = std::max(travel_[t], moved);
		}
		++posed_;
	}
}

std::string TreeBridge::describe() const {
	size_t skeletons = 0;
	for (const RID &s : skeletons_) {
		skeletons += s.is_valid() ? 1 : 0;
	}
	std::vector<float> travel;
	for (const float t : travel_) {
		if (t >= 0.0f) {
			travel.push_back(t);
		}
	}
	std::sort(travel.begin(), travel.end());
	char line[512];
	std::snprintf(line, sizeof(line),
			"[trees] %zu trees, %zu active, %zu posed skeletons, %llu steps, %llu poses; wind fed %s %.3f degrees at "
			"%.2f; bone travel since first posed over %zu trees: median %.3f m, largest %.3f m",
			forest_ != nullptr ? forest_->trees() : size_t(0), forest_ != nullptr ? forest_->active() : size_t(0),
			skeletons, (unsigned long long)(forest_ != nullptr ? forest_->steps() : 0), (unsigned long long)posed_,
			fed_level_ ? "level" : "none", double(fed_.direction_degrees), double(fed_.strength), travel.size(),
			travel.empty() ? 0.0 : double(travel[travel.size() / 2]), travel.empty() ? 0.0 : double(travel.back()));
	return line;
}

}
