#include "tree_bridge.h"

#include "godot_util.h"
#include "level_upload.h"

#include "bf3/core/util/percentile.h"
#include "bf3/host/client_session.h"
#include "bf3/host/presented_vehicle.h"
#include "bf3/render/tree_skin.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace bf3::godot_side {

using namespace godot;
namespace render = bf3::render;

namespace {

using bf3::core::rank_above;
using Clock = std::chrono::steady_clock;
// WHY: the last 65536 step frames, about 16 minutes at the 0.015 s step, bound what a long session keeps.
constexpr size_t kTimedStepFrames = 65536;

float micros(Clock::time_point p_from, Clock::time_point p_to) {
	return std::chrono::duration<float, std::micro>(p_to - p_from).count();
}

}

// INFERRED: every living soldier, the local one too, is a source; seated ones are not. Settle: the soldier code that
// registers the source traced (notes R13-VG-nodes L1 names its owner inferred-strong).
std::vector<render::TreeInfluence> tree_soldier_sources(const host::PresentationFrame *p_frame, uint64_t p_now_ns) {
	std::vector<render::TreeInfluence> out;
	if (p_frame == nullptr || !p_frame->valid) {
		return out;
	}
	const auto at = [](const bf3::sim::Vec3 &p_v) { return bf3::core::Vec3{ p_v[0], p_v[1], p_v[2] }; };
	if (host::present_own_alive(*p_frame)) {
		out.push_back(render::soldier_influence(at(p_frame->own_curr.position)));
	}
	std::array<host::PresentedSoldier, bf3::net::kMaxSlots> others{};
	const size_t n = host::present_others(*p_frame, p_now_ns, others);
	const std::span<const host::PresentedVehicle> vehicles(p_frame->vehicles.data(), p_frame->vehicle_count);
	for (size_t i = 0; i < n; ++i) {
		if (others[i].mode != bf3::sim::MoveMode::Dead && !host::vehicle_seat_of(vehicles, others[i].slot)) {
			out.push_back(render::soldier_influence(at(others[i].position)));
		}
	}
	return out;
}

TreeBridge::~TreeBridge() {
	free_all();
}

void TreeBridge::free_all() {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr && texture_.is_valid()) {
		rs->global_shader_parameter_set(to_godot(std::string(render::kTreeBonesGlobal)), RID());
		rs->free_rid(texture_);
	}
	texture_ = RID();
	texture_rows_ = 0;
	texels_.clear();
	texel_data_ = nullptr;
	first_bone_.clear();
	bounds_.clear();
	grew_.clear();
	bones_placed_ = 0;
	rows_ = 0;
	first_pose_.clear();
	travel_.clear();
	fed_level_ = false;
	instance_of_tree_.clear();
	forest_.reset();
	plan_.reset();
	posed_ = 0;
	bounds_set_ = 0;
	step_us_.clear();
	upload_us_.clear();
	step_frames_ = 0;
	sources_fed_ = 0;
	records_taken_ = 0;
}

uint32_t TreeBridge::place_bones(size_t p_bones) {
	const uint32_t first = bones_placed_;
	bones_placed_ += uint32_t(p_bones);
	const uint32_t rows = (bones_placed_ + render::kTreeBonesPerRow - 1) / render::kTreeBonesPerRow;
	if (rows > rows_) {
		rows_ = std::max(rows, rows_ * 2);
		const int64_t had = texels_.size();
		texels_.resize(int64_t(rows_) * render::kTreeBonesPerRow * render::kTreeBoneFloats * int64_t(sizeof(float)));
		std::memset(texels_.ptrw() + had, 0, size_t(texels_.size() - had));
	}
	texel_data_ = reinterpret_cast<float *>(texels_.ptrw());
	const std::vector<bf3::core::Transform> rest(p_bones);
	render::tree_bone_texels(rest, texel_data_ + size_t(first) * render::kTreeBoneFloats);
	return first;
}

void TreeBridge::upload_bones() {
	RenderingServer *rs = RenderingServer::get_singleton();
	// WHY: the image shares the texels' buffer and is dropped after the call, so the next step can write that
	// buffer in place unless Godot still holds the image, in which case ptrw() copies it.
	const Ref<Image> image = Image::create_from_data(
			int32_t(render::kTreeBoneTextureWidth), int32_t(rows_), false, Image::FORMAT_RGBAF, texels_);
	if (texture_.is_valid() && texture_rows_ == rows_) {
		rs->texture_2d_update(texture_, image, 0);
		return;
	}
	texture_rows_ = rows_;
	const RID texture = rs->texture_2d_create(image);
	rs->global_shader_parameter_set(to_godot(std::string(render::kTreeBonesGlobal)), texture);
	if (texture_.is_valid()) {
		rs->free_rid(texture_);
	}
	texture_ = texture;
}

void TreeBridge::update(const LevelUpload &p_upload, const std::shared_ptr<const render::LevelScenePlan> &p_plan,
		const render::LookFrame *p_look, const Vector3 &p_camera, double p_delta,
		std::span<const render::TreeInfluence> p_sources) {
	if (p_plan != plan_) {
		free_all();
		plan_ = p_plan;
		if (plan_ == nullptr || plan_->trees.trees.empty()) {
			return;
		}
		forest_ = std::make_unique<render::TreeForest>(plan_->trees.rigs, plan_->trees.trees);
		forest_->keep_poses(true);
		instance_of_tree_.assign(plan_->trees.trees.size(), UINT32_MAX);
		first_bone_.assign(plan_->trees.trees.size(), -1);
		bounds_.assign(plan_->trees.trees.size(), std::nullopt);
		grew_.assign(plan_->trees.trees.size(), 0);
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
	const Clock::time_point began = Clock::now();
	if (!texels_.is_empty()) {
		texel_data_ = reinterpret_cast<float *>(texels_.ptrw());
	}
	forest_->frame(
			float(p_delta), { float(p_camera.x), float(p_camera.y), float(p_camera.z) }, render::tree_wind({}, level),
			[&](size_t p_tree) {
				if (first_bone_[p_tree] >= 0) {
					pose(p_upload, p_tree);
				}
			},
			p_sources);
	sources_fed_ += p_sources.size();
	for (size_t t = 0; t < forest_->trees() && !p_sources.empty(); ++t) {
		records_taken_ += forest_->influences(t).size();
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	bool moved_any = false;
	for (size_t t = 0; t < forest_->trees(); ++t) {
		const render::TreeSim *sim = forest_->sim(t);
		// SOURCE: notes R6-VG2-rate (new trees): a tree draws with its instance matrix until its pre-simulation has run.
		if (sim == nullptr || !forest_->stepped(t) || !forest_->posed(t)) {
			continue;
		}
		const bool fresh = first_bone_[t] < 0;
		// WHY: the bones change only on the 0.015 s steps (notes R6-VG2-rate rule 3), so a frame without one keeps the
		// bone texels already sent.
		if (!fresh && !forest_->moved(t)) {
			continue;
		}
		const uint32_t index = instance_of_tree_[t];
		const RID instance = p_upload.plan_instance(index);
		const std::vector<bf3::core::Transform> &poses = forest_->poses(t);
		if (!instance.is_valid() || poses.empty() || index >= plan_->instances.size()) {
			continue;
		}
		if (fresh) {
			const std::vector<render::TreeBoneBox> &boxes = p_upload.bone_boxes(plan_->instances[index].mesh);
			first_bone_[t] = int32_t(place_bones(std::max(poses.size(), boxes.size())));
			rs->instance_geometry_set_shader_parameter(
					instance, to_godot(std::string(render::kTreeBoneParam)), first_bone_[t]);
			pose(p_upload, t);
		}
		if (grew_[t] != 0) {
			grew_[t] = 0;
			rs->instance_set_custom_aabb(instance, *bounds_[t]);
			++bounds_set_;
		}
		moved_any = true;
		++posed_;
	}
	if (moved_any) {
		const Clock::time_point uploading = Clock::now();
		upload_bones();
		const Clock::time_point done = Clock::now();
		const size_t slot = size_t(step_frames_++ % kTimedStepFrames);
		upload_us_.resize(std::max(upload_us_.size(), slot + 1));
		step_us_.resize(upload_us_.size());
		upload_us_[slot] = micros(uploading, done);
		step_us_[slot] = micros(began, done);
	}
}

void TreeBridge::pose(const LevelUpload &p_upload, size_t p_tree) {
	const uint32_t index = instance_of_tree_[p_tree];
	const std::vector<bf3::core::Transform> &poses = forest_->poses(p_tree);
	if (!p_upload.plan_instance(index).is_valid() || poses.empty() || index >= plan_->instances.size()) {
		return;
	}
	const std::vector<render::TreeBoneBox> &boxes = p_upload.bone_boxes(plan_->instances[index].mesh);
	render::tree_bone_texels(poses, texel_data_ + size_t(first_bone_[p_tree]) * render::kTreeBoneFloats);
	// WHY: a box that only grows still holds every pose the tree has taken, and once the sway has filled it the
	// steps stop moving the instance in Godot's culling tree.
	if (const std::optional<std::pair<bf3::core::Vec3, bf3::core::Vec3>> posed =
					render::tree_posed_bounds(boxes, poses)) {
		const AABB box(Vector3(posed->first.x, posed->first.y, posed->first.z),
				Vector3(posed->second.x - posed->first.x, posed->second.y - posed->first.y,
						posed->second.z - posed->first.z));
		std::optional<AABB> &bounds = bounds_[p_tree];
		if (!bounds || !bounds->encloses(box)) {
			bounds = bounds ? bounds->merge(box) : box;
			grew_[p_tree] = 1;
		}
	}
	const render::TreeSim *sim = forest_->sim(p_tree);
	const float scale = forest_->placement(p_tree).transform.axis_scales().x;
	std::vector<bf3::core::Vec3> &first = first_pose_[p_tree];
	if (first.empty()) {
		for (const bf3::core::Transform &f : sim->frames()) {
			first.push_back(f.trans);
		}
		travel_[p_tree] = 0.0f;
	}
	for (size_t b = 0; b < first.size(); ++b) {
		const float moved = bf3::core::vec::length(bf3::core::vec::sub(sim->frames()[b].trans, first[b])) * scale;
		travel_[p_tree] = std::max(travel_[p_tree], moved);
	}
}

std::string TreeBridge::describe() const {
	const size_t skeletons =
			size_t(std::count_if(first_bone_.begin(), first_bone_.end(), [](int32_t p_b) { return p_b >= 0; }));
	std::vector<float> travel;
	for (const float t : travel_) {
		if (t >= 0.0f) {
			travel.push_back(t);
		}
	}
	std::sort(travel.begin(), travel.end());
	const std::optional<float> gap = forest_ != nullptr ? forest_->nearest_influence_gap() : std::nullopt;
	char nearest[96] = "no sphere offered to a set-up tree";
	if (gap) {
		std::snprintf(nearest, sizeof(nearest), "nearest sphere of the run %.1f m from a tree's box", double(*gap));
	}
	char line[1024];
	std::snprintf(line, sizeof(line),
			"[trees] %zu trees, %zu active, %zu posed skeletons, %llu steps, %llu poses, %llu bounds set; wind fed %s "
			"%.3f degrees at "
			"%.2f; bone travel since first posed over %zu trees: median %.3f m, largest %.3f m; main thread over %zu "
			"step frames: p50 %.0f us, p99 %.0f us, of which the upload p50 %.0f us, p99 %.0f us, %lld bytes each; "
			"local influences: %llu sources fed, %llu records taken, %llu steps pushed, %s",
			forest_ != nullptr ? forest_->trees() : size_t(0), forest_ != nullptr ? forest_->active() : size_t(0),
			skeletons, (unsigned long long)(forest_ != nullptr ? forest_->steps() : 0), (unsigned long long)posed_,
			(unsigned long long)bounds_set_, fed_level_ ? "level" : "none", double(fed_.direction_degrees),
			double(fed_.strength), travel.size(), travel.empty() ? 0.0 : double(travel[travel.size() / 2]),
			travel.empty() ? 0.0 : double(travel.back()), size_t(step_frames_), rank_above(step_us_, 0.5),
			rank_above(step_us_, 0.99), rank_above(upload_us_, 0.5), rank_above(upload_us_, 0.99),
			(long long)texels_.size(), (unsigned long long)sources_fed_, (unsigned long long)records_taken_,
			(unsigned long long)(forest_ != nullptr ? forest_->influenced_steps() : 0), nearest);
	return line;
}

}
