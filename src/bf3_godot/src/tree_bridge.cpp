#include "tree_bridge.h"

#include "godot_util.h"
#include "level_upload.h"
#include "look_bridge.h"

#include "bf3/core/util/percentile.h"
#include "bf3/host/client_session.h"
#include "bf3/render/tree_skin.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/plane.hpp>
#include <godot_cpp/variant/typed_array.hpp>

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
// STAND-IN: the sun's shadow views hold casters up to ShadowmapExtrusionLength's 150 m code default toward the sun.
// Settle: how the sun cascades' frusta are fitted (notes R15-VG-cull Not found).
constexpr float kSunCasterReach = 150.0f;

float micros(Clock::time_point p_from, Clock::time_point p_to) {
	return std::chrono::duration<float, std::micro>(p_to - p_from).count();
}

render::TreePlane tree_plane(const Plane &p_plane) {
	return render::TreePlane{ { p_plane.normal.x, p_plane.normal.y, p_plane.normal.z }, float(p_plane.d) };
}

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
	layers_.clear();
	layer_data_.clear();
	dirty_.clear();
	slots_ = render::TreeBoneSlots();
	unboxed_.clear();
	first_bone_.clear();
	bounds_.clear();
	grew_.clear();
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
	layers_per_step_.clear();
	step_frames_ = 0;
	layers_sent_ = 0;
	slots_given_back_ = 0;
	no_room_ = 0;
	sources_fed_ = 0;
	records_taken_ = 0;
	one_frame_.clear();
	one_frame_fed_ = 0;
	breaks_.reset(nullptr);
}

void TreeBridge::add_one_frame_sources(std::span<const render::TreeInfluence> p_sources) {
	one_frame_.insert(one_frame_.end(), p_sources.begin(), p_sources.end());
}

void TreeBridge::take_breaks(const bf3::host::PresentationFrame *p_frame) {
	if (forest_ != nullptr && p_frame != nullptr && p_frame->valid) {
		breaks_.take(*p_frame, *forest_);
	}
}

void TreeBridge::bend(std::span<const bf3::present::PresentEvent> p_events,
		std::span<const bf3::core::gameplay::WeaponDef> p_defs,
		std::span<const bf3::core::gameplay::WeaponDef> p_vehicle_defs) {
	if (forest_ != nullptr) {
		breaks_.bend(p_events, p_defs, p_vehicle_defs, *forest_);
	}
}

float *TreeBridge::bone_texels(size_t p_tree) const {
	const uint32_t first = uint32_t(first_bone_[p_tree]);
	return layer_data_[render::TreeBoneSlots::layer_of(first)] +
			size_t(first % render::kTreeBonesPerRow) * render::kTreeBoneFloats;
}

bool TreeBridge::place_bones(const LevelUpload &p_upload, size_t p_tree) {
	const uint32_t index = instance_of_tree_[p_tree];
	const size_t bones =
			std::max(forest_->poses(p_tree).size(), p_upload.bone_boxes(plan_->instances[index].mesh).size());
	const std::optional<uint32_t> first = bones <= slots_.slot_bones() ? slots_.take() : std::nullopt;
	if (!first) {
		first_bone_[p_tree] = -2;
		++no_room_;
		return false;
	}
	first_bone_[p_tree] = int32_t(*first);
	const std::vector<bf3::core::Transform> rest(slots_.slot_bones());
	render::tree_bone_texels(rest, bone_texels(p_tree));
	RenderingServer::get_singleton()->instance_geometry_set_shader_parameter(
			p_upload.plan_instance(index), to_godot(std::string(render::kTreeBoneParam)), first_bone_[p_tree]);
	return true;
}

// SOURCE: notes R15-VG-cull R8 and K22: a tree without a simulation, or whose pre-simulation is pending, draws with
// its instance matrix in every bone slot.
void TreeBridge::drop_bones(const LevelUpload &p_upload, size_t p_tree) {
	slots_.give_back(uint32_t(first_bone_[p_tree]));
	++slots_given_back_;
	first_bone_[p_tree] = -1;
	const RID instance = p_upload.plan_instance(instance_of_tree_[p_tree]);
	if (instance.is_valid()) {
		RenderingServer::get_singleton()->instance_geometry_set_shader_parameter(
				instance, to_godot(std::string(render::kTreeBoneParam)), -1);
	}
}

void TreeBridge::upload_bones() {
	RenderingServer *rs = RenderingServer::get_singleton();
	// WHY: the image shares the layer's buffer and is dropped after the call, so the next step can write that
	// buffer in place unless Godot still holds the image, in which case ptrw() copies it.
	const auto layer = [this](size_t p_layer) {
		return Image::create_from_data(
				int32_t(render::kTreeBoneTextureWidth), 1, false, Image::FORMAT_RGBAF, layers_[p_layer]);
	};
	size_t sent = 0;
	if (!texture_.is_valid()) {
		TypedArray<Ref<Image>> images;
		for (size_t l = 0; l < layers_.size(); ++l) {
			images.push_back(layer(l));
		}
		texture_ = rs->texture_2d_layered_create(images, RenderingServer::TEXTURE_LAYERED_2D_ARRAY);
		rs->global_shader_parameter_set(to_godot(std::string(render::kTreeBonesGlobal)), texture_);
		sent = layers_.size();
		std::fill(dirty_.begin(), dirty_.end(), uint8_t(0));
	}
	for (size_t l = 0; l < dirty_.size(); ++l) {
		if (dirty_[l] != 0) {
			rs->texture_2d_update(texture_, layer(l), int32_t(l));
			dirty_[l] = 0;
			++sent;
		}
	}
	layers_sent_ += sent;
	layers_per_step_.resize(std::max(layers_per_step_.size(), size_t(step_frames_ % kTimedStepFrames) + 1));
	layers_per_step_[size_t(step_frames_ % kTimedStepFrames)] = float(sent);
}

void TreeBridge::set_views(const render::LookFrame *p_look, const Camera3D *p_camera) {
	const TypedArray<Plane> planes = p_camera != nullptr ? p_camera->get_frustum() : TypedArray<Plane>();
	if (planes.size() != 6) {
		forest_->set_views(std::nullopt);
		return;
	}
	render::TreeView main;
	for (int64_t i = 0; i < 6; ++i) {
		main.planes[size_t(i)] = tree_plane(planes[i]);
	}
	std::vector<render::TreeView> views{ main };
	const Vector3 light = p_look != nullptr
			? Vector3(p_look->sun_direction[0], p_look->sun_direction[1], p_look->sun_direction[2])
			: Vector3();
	// SOURCE: notes R15-VG-cull K12: the sun slices are built only when the sun direction is non-zero.
	// INFERRED: K12's second sun value above 0.2 is read as a lit sun. Settle: that value's meaning (K12, inferred).
	if (light.length_squared() > 1e-8f && p_look->sun_energy > 0.0f) {
		// INFERRED: the sun cascades cover the main view out to the sun's shadow distance, as the drawn shadows do.
		// Settle: how the sun cascades' frusta are fitted (notes R15-VG-cull Not found).
		render::TreeView sun = main;
		const Transform3D at = p_camera->get_global_transform();
		const Vector3 forward = -at.basis.get_column(2).normalized();
		sun.planes[1] = tree_plane(Plane(forward, at.origin + forward * sun_shadow_distance(*p_look)));
		const Vector3 sweep = light.normalized() * kSunCasterReach;
		sun.sweep = { sweep.x, sweep.y, sweep.z };
		views.push_back(sun);
	}
	forest_->set_views(std::move(views));
}

// INFERRED: the box over the mesh's rest bone vertices stands in for the local box a tree registers with.
// Settle: which box R1's local box is (notes R15-VG-cull R1).
void TreeBridge::set_cull_boxes(const LevelUpload &p_upload) {
	size_t kept = 0;
	for (const uint32_t t : unboxed_) {
		const uint32_t index = instance_of_tree_[t];
		const std::optional<std::pair<bf3::core::Vec3, bf3::core::Vec3>> rest = p_upload.plan_instance(index).is_valid()
				? render::tree_posed_bounds(p_upload.bone_boxes(plan_->instances[index].mesh), {})
				: std::nullopt;
		if (!rest) {
			unboxed_[kept++] = t;
			continue;
		}
		const bf3::core::level::LevelTransform &placed = forest_->placement(t).transform;
		bf3::core::Vec3 low{ 1e30f, 1e30f, 1e30f }, high{ -1e30f, -1e30f, -1e30f };
		for (int corner = 0; corner < 8; ++corner) {
			const bf3::core::Vec3 p = placed.transform_point({ (corner & 1) ? rest->second.x : rest->first.x,
					(corner & 2) ? rest->second.y : rest->first.y, (corner & 4) ? rest->second.z : rest->first.z });
			for (size_t i = 0; i < 3; ++i) {
				low[i] = std::min(low[i], p[i]);
				high[i] = std::max(high[i], p[i]);
			}
		}
		forest_->set_cull_box(t, low, high);
	}
	unboxed_.resize(kept);
}

void TreeBridge::update(const LevelUpload &p_upload, const std::shared_ptr<const render::LevelScenePlan> &p_plan,
		const render::LookFrame *p_look, const Camera3D *p_camera, double p_delta,
		std::span<const render::TreeInfluence> p_sources) {
	if (p_plan != plan_) {
		free_all();
		plan_ = p_plan;
		if (plan_ == nullptr || plan_->trees.trees.empty()) {
			return;
		}
		forest_ = std::make_unique<render::TreeForest>(plan_->trees.rigs, plan_->trees.trees);
		forest_->keep_poses(true);
		breaks_.reset(&plan_->trees);
		const size_t trees = plan_->trees.trees.size();
		instance_of_tree_.assign(trees, UINT32_MAX);
		first_bone_.assign(trees, -1);
		bounds_.assign(trees, std::nullopt);
		grew_.assign(trees, 0);
		first_pose_.assign(trees, {});
		travel_.assign(trees, -1.0f);
		for (size_t i = 0; i < plan_->instances.size(); ++i) {
			const uint32_t tree = plan_->instances[i].tree;
			if (tree < instance_of_tree_.size()) {
				instance_of_tree_[tree] = uint32_t(i);
			}
		}
		for (size_t t = 0; t < trees; ++t) {
			if (instance_of_tree_[t] < plan_->instances.size()) {
				unboxed_.push_back(uint32_t(t));
			}
		}
		size_t slot_bones = 1;
		for (const std::shared_ptr<const render::TreeRig> &rig : plan_->trees.rigs) {
			slot_bones = std::max(slot_bones, rig != nullptr ? rig->bones() : size_t(0));
		}
		slots_ = render::TreeBoneSlots(trees, uint32_t(slot_bones));
		layers_.assign(slots_.layers(), PackedByteArray());
		for (PackedByteArray &layer : layers_) {
			layer.resize(int64_t(render::kTreeBoneLayerBytes));
			layer.fill(0);
		}
		layer_data_.assign(layers_.size(), nullptr);
		dirty_.assign(layers_.size(), 0);
	}
	if (forest_ == nullptr) {
		one_frame_.clear();
		return;
	}
	// SOURCE: notes R13-VG-nodes L1: an explosion's source is offered for exactly one frame.
	fed_now_.assign(p_sources.begin(), p_sources.end());
	fed_now_.insert(fed_now_.end(), one_frame_.begin(), one_frame_.end());
	one_frame_fed_ += one_frame_.size();
	one_frame_.clear();
	// SOURCE: notes R12-VG-wind W2 and W3: with a visual-environment manager the trees read its blended wind, the
	// default block when no environment has a wind.
	const std::optional<render::LevelWind> level = p_look != nullptr
			? std::optional<render::LevelWind>(render::LevelWind{ p_look->wind_direction, p_look->wind_strength })
			: std::nullopt;
	fed_level_ = level.has_value();
	fed_ = level.value_or(render::LevelWind{});
	const Clock::time_point began = Clock::now();
	set_cull_boxes(p_upload);
	set_views(p_look, p_camera);
	for (size_t l = 0; l < layers_.size(); ++l) {
		layer_data_[l] = reinterpret_cast<float *>(layers_[l].ptrw());
	}
	const Vector3 camera = p_camera != nullptr ? p_camera->get_global_position() : Vector3();
	breaks_.blend(float(p_delta), *forest_);
	forest_->frame(
			float(p_delta), { float(camera.x), float(camera.y), float(camera.z) }, render::tree_wind({}, level),
			[&](size_t p_tree) {
				if (first_bone_[p_tree] >= 0) {
					pose(p_upload, p_tree);
				}
			},
			fed_now_);
	sources_fed_ += fed_now_.size();
	for (size_t t = 0; t < forest_->trees() && !fed_now_.empty(); ++t) {
		records_taken_ += forest_->influences(t).size();
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	bool moved_any = false;
	for (size_t t = 0; t < forest_->trees(); ++t) {
		const bool drawn = forest_->sim(t) != nullptr && forest_->posed(t);
		if (first_bone_[t] >= 0 && !drawn) {
			drop_bones(p_upload, t);
			continue;
		}
		// WHY: the bones change only on the 0.015 s steps (notes R6-VG2-rate rule 3), so a frame without one keeps the
		// bone texels already sent.
		if (!drawn || !forest_->moved(t) || first_bone_[t] == -2) {
			continue;
		}
		const uint32_t index = instance_of_tree_[t];
		const RID instance = p_upload.plan_instance(index);
		if (!instance.is_valid() || forest_->poses(t).empty() || index >= plan_->instances.size()) {
			continue;
		}
		if (first_bone_[t] == -1) {
			if (!place_bones(p_upload, t)) {
				continue;
			}
			pose(p_upload, t);
		}
		dirty_[render::TreeBoneSlots::layer_of(uint32_t(first_bone_[t]))] = 1;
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
	render::tree_bone_texels(poses, bone_texels(p_tree));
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
	char line[1600];
	std::snprintf(line, sizeof(line),
			"[trees] %zu trees, %zu active, %zu posed skeletons, %llu steps, %llu poses, %llu bounds set; wind fed %s "
			"%.3f degrees at "
			"%.2f; bone travel since first posed over %zu trees: median %.3f m, largest %.3f m; main thread over %zu "
			"step frames: p50 %.0f us, p99 %.0f us, of which the upload p50 %.0f us, p99 %.0f us, %.0f layers p50 and "
			"%.0f p99 of %zu layers of %zu bytes, %llu layers sent; "
			"local influences: %llu sources fed (%llu explosions), %llu records taken, %llu steps pushed, %s; "
			"%llu update counts, %llu released, %llu evicted, %zu simulation bytes, %llu trees without a bone slot; "
			"%zu trees in range at the last frame; %zu bone slots in use, %llu given back; breaks: %llu taken, %llu "
			"ripped, %llu part poses, %llu unknown, %llu impact bends, largest part tilt %.1f degrees",
			forest_ != nullptr ? forest_->trees() : size_t(0), forest_ != nullptr ? forest_->active() : size_t(0),
			skeletons, (unsigned long long)(forest_ != nullptr ? forest_->steps() : 0), (unsigned long long)posed_,
			(unsigned long long)bounds_set_, fed_level_ ? "level" : "none", double(fed_.direction_degrees),
			double(fed_.strength), travel.size(), travel.empty() ? 0.0 : double(travel[travel.size() / 2]),
			travel.empty() ? 0.0 : double(travel.back()), size_t(step_frames_), rank_above(step_us_, 0.5),
			rank_above(step_us_, 0.99), rank_above(upload_us_, 0.5), rank_above(upload_us_, 0.99),
			rank_above(layers_per_step_, 0.5), rank_above(layers_per_step_, 0.99), layers_.size(),
			render::kTreeBoneLayerBytes, (unsigned long long)layers_sent_, (unsigned long long)sources_fed_,
			(unsigned long long)one_frame_fed_, (unsigned long long)records_taken_,
			(unsigned long long)(forest_ != nullptr ? forest_->influenced_steps() : 0), nearest,
			(unsigned long long)(forest_ != nullptr ? forest_->counts() : 0),
			(unsigned long long)(forest_ != nullptr ? forest_->released() : 0),
			(unsigned long long)(forest_ != nullptr ? forest_->evicted() : 0),
			forest_ != nullptr ? forest_->simulation_bytes() : size_t(0), (unsigned long long)no_room_,
			forest_ != nullptr ? forest_->in_range() : size_t(0), slots_.taken(), (unsigned long long)slots_given_back_,
			(unsigned long long)breaks_.stats().breaks, (unsigned long long)breaks_.stats().rips,
			(unsigned long long)breaks_.stats().poses, (unsigned long long)breaks_.stats().unknown,
			(unsigned long long)breaks_.stats().bends, double(breaks_.stats().largest_tilt_degrees));
	return std::string(line) + "\n" + breaks_.describe_parts();
}

}
