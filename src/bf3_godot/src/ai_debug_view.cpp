#include "ai_debug_view.h"

#include "godot_util.h"
#include "input_mapper.h"

#include "bf3/core/util/format.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <numbers>

namespace bf3::godot_side {

using namespace godot;
using bf3::core::fmt;

namespace {

const char *kLineShader = R"(shader_type spatial;
render_mode unshaded, cull_disabled, depth_test_disabled, shadows_disabled;
void fragment() {
	ALBEDO = COLOR.rgb;
	ALPHA = COLOR.a;
}
)";

constexpr float kLift = 0.4f;
constexpr float kCornerCross = 0.7f;
constexpr float kCurrentCross = 1.6f;
constexpr float kCurrentPost = 4.0f;
constexpr float kGoalPost = 8.0f;
constexpr int kCircleSegments = 32;
constexpr float kHullPost = 5.0f;
constexpr float kThrottleArrow = 6.0f;
constexpr float kSteerArrow = 4.0f;
constexpr float kControlHeight = 2.5f;
constexpr float kLabelVehicleUp = 3.5f;
constexpr float kLabelBotUp = 2.2f;
constexpr size_t kMostNavVertices = 240000;
constexpr float kNavRebuildMetres = 40.0f;
constexpr float kNavLift = 0.15f;
constexpr int kAiDebugLabelFont = 11;
constexpr int kAiDebugPanelFont = 11;
constexpr size_t kPanelLineChars = 110;
constexpr float kBackAlpha = 0.45f;
constexpr float kLineWidth = 3.0f;
constexpr float kNearMargin = 0.05f;

using Rgba = std::array<float, 4>;

constexpr Rgba kYellow{ 1.0f, 0.9f, 0.1f, 1.0f };
constexpr Rgba kCyan{ 0.2f, 0.9f, 1.0f, 1.0f };
constexpr Rgba kWhite{ 1.0f, 1.0f, 1.0f, 0.9f };
constexpr Rgba kDim{ 0.6f, 0.6f, 0.6f, 0.5f };
constexpr Rgba kSteer{ 0.3f, 0.5f, 1.0f, 1.0f };
constexpr Rgba kNav{ 0.25f, 0.8f, 1.0f, 0.35f };

Rgba state_color(host::AiDriveState p_state) {
	switch (p_state) {
		case host::AiDriveState::Driving:
			return { 0.2f, 1.0f, 0.3f, 1.0f };
		case host::AiDriveState::Reversing:
			return { 1.0f, 0.55f, 0.1f, 1.0f };
		case host::AiDriveState::Released:
			return { 0.75f, 0.75f, 0.75f, 1.0f };
		case host::AiDriveState::Stuck:
			return { 1.0f, 0.15f, 0.15f, 1.0f };
		case host::AiDriveState::Parked:
			return { 1.0f, 0.25f, 1.0f, 1.0f };
		case host::AiDriveState::Changing:
			return { 0.35f, 0.55f, 1.0f, 1.0f };
		case host::AiDriveState::Off:
			break;
	}
	return { 1.0f, 1.0f, 1.0f, 0.6f };
}

Vector3 at(const sim::Vec3 &p_v, float p_up = 0.0f) {
	return Vector3(p_v[0], p_v[1] + kLift + p_up, p_v[2]);
}

void line(AiDebugLines &r_out, const Vector3 &p_a, const Vector3 &p_b, const Rgba &p_color) {
	r_out.positions.push_back(p_a);
	r_out.positions.push_back(p_b);
	r_out.colors.push_back(p_color);
	r_out.colors.push_back(p_color);
}

void cross(AiDebugLines &r_out, const Vector3 &p_at, float p_size, const Rgba &p_color) {
	line(r_out, p_at + Vector3(-p_size, 0, -p_size), p_at + Vector3(p_size, 0, p_size), p_color);
	line(r_out, p_at + Vector3(-p_size, 0, p_size), p_at + Vector3(p_size, 0, -p_size), p_color);
}

void circle(AiDebugLines &r_out, const Vector3 &p_at, float p_radius, const Rgba &p_color) {
	for (int k = 0; k < kCircleSegments; ++k) {
		const float a0 = 2.0f * std::numbers::pi_v<float> * float(k) / float(kCircleSegments);
		const float a1 = 2.0f * std::numbers::pi_v<float> * float(k + 1) / float(kCircleSegments);
		line(r_out, p_at + Vector3(std::cos(a0) * p_radius, 0, std::sin(a0) * p_radius),
				p_at + Vector3(std::cos(a1) * p_radius, 0, std::sin(a1) * p_radius), p_color);
	}
}

void upload_lines(RID &r_mesh, RID &r_instance, const RID &p_scenario, const RID &p_material,
		const std::vector<Vector3> &p_positions, const std::vector<Rgba> &p_colors, bool p_visible) {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (!r_mesh.is_valid()) {
		r_mesh = rs->mesh_create();
		r_instance = rs->instance_create2(r_mesh, p_scenario);
		rs->instance_geometry_set_cast_shadows_setting(r_instance, RenderingServer::SHADOW_CASTING_SETTING_OFF);
	}
	rs->mesh_clear(r_mesh);
	if (!p_positions.empty()) {
		const int64_t n = int64_t(p_positions.size());
		PackedVector3Array positions;
		positions.resize(n);
		std::memcpy(positions.ptrw(), p_positions.data(), size_t(n) * sizeof(Vector3));
		PackedColorArray colors;
		colors.resize(n);
		std::memcpy(colors.ptrw(), p_colors.data(), size_t(n) * sizeof(Color));
		Array arrays;
		arrays.resize(RenderingServer::ARRAY_MAX);
		arrays[RenderingServer::ARRAY_VERTEX] = positions;
		arrays[RenderingServer::ARRAY_COLOR] = colors;
		rs->mesh_add_surface_from_arrays(r_mesh, RenderingServer::PRIMITIVE_LINES, arrays);
		rs->mesh_surface_set_material(r_mesh, 0, p_material);
	}
	rs->instance_set_visible(r_instance, p_visible && !p_positions.empty());
}

}

void ai_debug_vehicle_lines(const host::AiDebugSnapshot &p_snapshot, int p_focus, AiDebugLines &r_out) {
	for (const host::AiDebugVehicle &v : p_snapshot.vehicles) {
		const host::AiDebugBot *driver = v.bot_driven ? p_snapshot.bot(v.driver) : nullptr;
		if (driver == nullptr || !driver->drive.driver) {
			continue;
		}
		const host::AiDriveRecord &d = driver->drive;
		const Rgba color = state_color(d.state);
		const Vector3 hull = at(v.position);
		line(r_out, hull, hull + Vector3(0, kHullPost, 0), color);
		if (int(v.index) == p_focus) {
			const Vector3 f(v.forward[0] * 3.0f, 0, v.forward[2] * 3.0f), r(v.right[0] * 2.0f, 0, v.right[2] * 2.0f);
			line(r_out, hull + f + r, hull + f - r, kYellow);
			line(r_out, hull + f - r, hull - f - r, kYellow);
			line(r_out, hull - f - r, hull - f + r, kYellow);
			line(r_out, hull - f + r, hull + f + r, kYellow);
		}
		Vector3 from = hull;
		for (uint8_t i = 0; i < d.corner_count && i < d.corners.size(); ++i) {
			const Vector3 c = at(d.corners[i]);
			const bool passed = i < d.current;
			if (!passed) {
				line(r_out, from, c, color);
				from = c;
			}
			if (i == d.current) {
				cross(r_out, c, kCurrentCross, kYellow);
				line(r_out, c, c + Vector3(0, kCurrentPost, 0), kYellow);
			} else {
				cross(r_out, c, kCornerCross, passed ? kDim : color);
			}
		}
		if (d.has_target) {
			line(r_out, hull, at(d.target), kCyan);
		}
		if (d.has_goal) {
			const Vector3 goal = at(d.goal);
			line(r_out, goal, goal + Vector3(0, kGoalPost, 0), kWhite);
			circle(r_out, goal, std::max(d.arrive_m, 0.5f), color);
		}
		const Vector3 base = hull + Vector3(0, kControlHeight, 0);
		const Vector3 forward(v.forward[0], 0, v.forward[2]), right(v.right[0], 0, v.right[2]);
		line(r_out, base, base + forward * (kThrottleArrow * d.throttle),
				d.throttle >= 0.0f ? color : state_color(host::AiDriveState::Reversing));
		line(r_out, base, base + right * (kSteerArrow * d.steer), kSteer);
	}
}

AiDebugView::~AiDebugView() {
	free_render();
	if (Object *o = layer_id_ != 0 ? ObjectDB::get_instance(layer_id_) : nullptr) {
		memdelete(Object::cast_to<CanvasLayer>(o));
	}
	layer_id_ = 0;
}

CanvasLayer *AiDebugView::layer() const {
	return layer_id_ != 0 ? Object::cast_to<CanvasLayer>(ObjectDB::get_instance(layer_id_)) : nullptr;
}

Label *AiDebugView::label(size_t p_index) const {
	return p_index < label_ids_.size() ? Object::cast_to<Label>(ObjectDB::get_instance(label_ids_[p_index])) : nullptr;
}

Label *AiDebugView::panel() const {
	return panel_id_ != 0 ? Object::cast_to<Label>(ObjectDB::get_instance(panel_id_)) : nullptr;
}

std::string AiDebugView::label_text(size_t p_index) const {
	const Label *l = label(p_index);
	return l != nullptr && l->is_visible() ? to_std(l->get_text()) : std::string();
}

void AiDebugView::free_render() {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs == nullptr) {
		return;
	}
	for (RID *r : { &line_canvas_, &nav_instance_, &nav_mesh_, &material_, &shader_ }) {
		if (r->is_valid()) {
			rs->free_rid(*r);
			*r = RID();
		}
	}
}

void AiDebugView::attach(Node *p_parent, const RID &p_scenario, std::shared_ptr<host::AiDebugChannel> p_channel,
		std::string p_log_path, AiDebugNavSource p_nav) {
	if (layer_id_ != 0 || p_parent == nullptr) {
		return;
	}
	channel_ = std::move(p_channel);
	nav_source_ = std::move(p_nav);
	log_path_ = std::move(p_log_path);
	scenario_ = p_scenario;
	CanvasLayer *l = memnew(CanvasLayer);
	l->set_name("AiDebug");
	l->set_layer(kAiDebugLayer);
	Ref<StyleBoxFlat> back;
	back.instantiate();
	back->set_bg_color(Color(0, 0, 0, kBackAlpha));
	back->set_content_margin_all(4.0f);
	const auto make_label = [&](int p_size) {
		Label *t = memnew(Label);
		t->add_theme_color_override("font_color", Color(1, 1, 1));
		t->add_theme_color_override("font_outline_color", Color(0, 0, 0, 1));
		t->add_theme_constant_override("outline_size", 3);
		t->add_theme_font_size_override("font_size", p_size);
		t->add_theme_stylebox_override("normal", back);
		t->set_visible(false);
		l->add_child(t);
		return t;
	};
	for (size_t i = 0; i < kAiDebugLabels; ++i) {
		label_ids_.push_back(make_label(kAiDebugLabelFont)->get_instance_id());
	}
	Label *p = make_label(kAiDebugPanelFont);
	p->set_name("AiDebugPanel");
	p->set_position(Vector2(8, 8));
	panel_id_ = p->get_instance_id();
	p_parent->add_child(l);
	layer_id_ = l->get_instance_id();
	RenderingServer *rs = RenderingServer::get_singleton();
	shader_ = rs->shader_create();
	rs->shader_set_code(shader_, kLineShader);
	material_ = rs->material_create();
	rs->material_set_shader(material_, shader_);
	rs->material_set_render_priority(material_, 127);
	line_canvas_ = rs->canvas_item_create();
	rs->canvas_item_set_parent(line_canvas_, l->get_canvas());
	rs->canvas_item_set_draw_index(line_canvas_, -1);
	UtilityFunctions::print(to_godot(channel_ != nullptr
					? fmt("[ai-debug] AI debugger attached: %s toggles it, %s focuses the next bot-driven vehicle "
						  "(Shift: the nearest), %s draws the focused hull class's vehicle mesh; log %s",
							  std::string(host::kAiDebugToggleKey).c_str(), std::string(host::kAiDebugFocusKey).c_str(),
							  std::string(host::kAiDebugNavKey).c_str(), log_path_.c_str())
					: std::string("[ai-debug] this game joined a server: the bot state lives on the server's host")));
}

void AiDebugView::set_shown(bool p_shown) {
	shown_ = p_shown;
	if (channel_ != nullptr) {
		channel_->set_enabled(p_shown);
	}
	if (CanvasLayer *l = layer()) {
		l->set_visible(p_shown);
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	if (line_canvas_.is_valid()) {
		rs->canvas_item_clear(line_canvas_);
		rs->canvas_item_set_visible(line_canvas_, p_shown);
	}
	if (nav_instance_.is_valid()) {
		rs->instance_set_visible(nav_instance_, p_shown && nav_ && nav_vertices_ > 0);
	}
	drawn_revision_ = UINT64_MAX;
	UtilityFunctions::print(to_godot(std::string("[ai-debug] ") + (p_shown ? "shown" : "hidden")));
}

void AiDebugView::set_nav(bool p_on) {
	nav_ = p_on;
	nav_centre_.reset();
	if (nav_instance_.is_valid()) {
		RenderingServer::get_singleton()->instance_set_visible(nav_instance_, shown_ && nav_ && nav_vertices_ > 0);
	}
}

void AiDebugView::focus_next(const Camera3D *p_camera, bool p_nearest) {
	std::vector<const host::AiDebugVehicle *> driven;
	for (const host::AiDebugVehicle &v : snapshot_.vehicles) {
		if (v.bot_driven) {
			driven.push_back(&v);
		}
	}
	if (driven.empty()) {
		focus_ = -1;
		return;
	}
	const auto camera_distance = [&](const host::AiDebugVehicle *p_v) {
		return p_camera != nullptr ? p_camera->get_global_position().distance_to(at(p_v->position)) : 0.0f;
	};
	const bool none = std::none_of(
			driven.begin(), driven.end(), [&](const host::AiDebugVehicle *p_v) { return int(p_v->index) == focus_; });
	if (p_nearest || none) {
		focus_ =
				int((*std::min_element(driven.begin(), driven.end(),
							 [&](const host::AiDebugVehicle *p_a, const host::AiDebugVehicle *p_b) {
								 return camera_distance(p_a) < camera_distance(p_b);
							 }))->index);
	} else {
		const auto it = std::upper_bound(driven.begin(), driven.end(), focus_,
				[](int p_key, const host::AiDebugVehicle *p_v) { return p_key < int(p_v->index); });
		focus_ = int((it != driven.end() ? *it : driven.front())->index);
	}
	drawn_focus_ = -2;
	UtilityFunctions::print(to_godot(fmt("[ai-debug] focus v%d", focus_)));
}

bool AiDebugView::handle_key(const InputEventKey &p_key, const Camera3D *p_camera) {
	if (!p_key.is_pressed() || p_key.is_echo() || layer_id_ == 0) {
		return false;
	}
	const Key key = p_key.get_keycode();
	if (key == key_of_ui_idk(host::kAiDebugToggleKey)) {
		set_shown(!shown_);
		return true;
	}
	if (!shown_) {
		return false;
	}
	if (key == key_of_ui_idk(host::kAiDebugFocusKey)) {
		focus_next(p_camera, p_key.is_shift_pressed());
		return true;
	}
	if (key == key_of_ui_idk(host::kAiDebugNavKey)) {
		set_nav(!nav_);
		return true;
	}
	return false;
}

void AiDebugView::drain_events() {
	if (channel_ == nullptr) {
		return;
	}
	std::vector<host::AiDebugEvent> fresh;
	seen_event_ = channel_->copy_events(seen_event_, fresh);
	if (fresh.empty()) {
		return;
	}
	if (!log_.is_open() && !log_failed_ && !log_path_.empty()) {
		const std::filesystem::path path(std::u8string(log_path_.begin(), log_path_.end()));
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);
		log_.open(path, std::ios::out | std::ios::app);
		log_failed_ = !log_.is_open();
		UtilityFunctions::print(to_godot(
				log_failed_ ? "[ai-debug] ERROR cannot write the log " + log_path_ : "[ai-debug] log " + log_path_));
	}
	for (host::AiDebugEvent &e : fresh) {
		if (log_.is_open()) {
			log_ << host::ai_debug_event_line(e) << '\n';
			++logged_;
		}
		recent_.push_back(std::move(e));
		while (recent_.size() > host::kAiDebugPanelEvents) {
			recent_.pop_front();
		}
	}
	if (log_.is_open()) {
		log_.flush();
	}
}

void AiDebugView::write_panel() {
	Label *p = panel();
	if (p == nullptr) {
		return;
	}
	if (channel_ == nullptr) {
		p->set_text(to_godot("AI DEBUG: this game joined a server (--connect); the bots run on the server's host, "
							 "start --ai-debug there"));
		p->set_visible(true);
		return;
	}
	const host::AiDebugVehicle *focused = snapshot_.vehicle(focus_);
	std::string text = fmt("AI DEBUG  %s hide  %s focus (Shift: nearest)  %s vehicle mesh %s  |  tick %u  |  focus %s"
						   "\nlog %s",
			std::string(host::kAiDebugToggleKey.substr(4)).c_str(),
			std::string(host::kAiDebugFocusKey.substr(4)).c_str(), std::string(host::kAiDebugNavKey.substr(4)).c_str(),
			nav_ ? "on" : "off", unsigned(snapshot_.tick),
			focused != nullptr ? fmt("v%u %s", unsigned(focused->index), focused->name.c_str()).c_str() : "none",
			log_failed_ ? "FAILED" : log_path_.c_str());
	if (focused != nullptr) {
		text += "\n" + host::ai_debug_vehicle_label(snapshot_, *focused);
	}
	text += fmt("\nlast %zu AI events:", recent_.size());
	for (const host::AiDebugEvent &e : recent_) {
		const std::string line = host::ai_debug_event_line(e);
		text += "\n" + (line.size() > kPanelLineChars ? line.substr(0, kPanelLineChars) + "..." : line);
	}
	p->set_text(to_godot(text));
	p->set_visible(true);
}

void AiDebugView::draw_lines() {
	if (snapshot_.revision == drawn_revision_ && focus_ == drawn_focus_) {
		return;
	}
	drawn_revision_ = snapshot_.revision;
	drawn_focus_ = focus_;
	lines_ = AiDebugLines{};
	ai_debug_vehicle_lines(snapshot_, focus_, lines_);
	line_vertices_ = lines_.positions.size();
}

void AiDebugView::draw_screen_lines(const Camera3D *p_camera) {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (!line_canvas_.is_valid()) {
		return;
	}
	rs->canvas_item_clear(line_canvas_);
	if (p_camera == nullptr) {
		return;
	}
	const Transform3D view = p_camera->get_global_transform();
	const Vector3 forward = -view.basis.get_column(2).normalized();
	const float near = p_camera->get_near() + kNearMargin;
	for (size_t i = 0; i + 1 < lines_.positions.size() && i + 1 < lines_.colors.size(); i += 2) {
		Vector3 a = lines_.positions[i], b = lines_.positions[i + 1];
		const float da = forward.dot(a - view.origin), db = forward.dot(b - view.origin);
		if (da < near && db < near) {
			continue;
		}
		if (da < near) {
			a = a + (b - a) * ((near - da) / (db - da));
		} else if (db < near) {
			b = b + (a - b) * ((near - db) / (da - db));
		}
		const Rgba &c = lines_.colors[i];
		rs->canvas_item_add_line(line_canvas_, p_camera->unproject_position(a), p_camera->unproject_position(b),
				Color(c[0], c[1], c[2], c[3]), kLineWidth, false);
	}
}

void AiDebugView::draw_nav(const Camera3D *p_camera) {
	const host::AiDebugVehicle *focused = snapshot_.vehicle(focus_);
	const int hull = focused != nullptr ? int(focused->hull_class) : 0;
	if (!nav_ || p_camera == nullptr || !nav_source_ || hull < 0 || size_t(hull) >= nav_meshes_.size()) {
		return;
	}
	const Vector3 camera = p_camera->get_global_position();
	if (nav_class_ == hull && nav_centre_ &&
			Vector2(nav_centre_->x - camera.x, nav_centre_->z - camera.z).length() < kNavRebuildMetres) {
		return;
	}
	if (nav_meshes_[size_t(hull)] == nullptr) {
		const std::shared_ptr<const sim::NavWorld> world = nav_source_(uint8_t(hull));
		if (world == nullptr) {
			return;
		}
		nav_meshes_[size_t(hull)] = std::make_shared<const sim::NavDebugMesh>(sim::nav_debug_mesh(*world, nullptr));
	}
	nav_class_ = hull;
	nav_centre_ = camera;
	const sim::NavDebugMesh &mesh = *nav_meshes_[size_t(hull)];
	std::vector<Vector3> positions;
	std::vector<Rgba> colors;
	const float r2 = kAiDebugNavMetres * kAiDebugNavMetres;
	for (size_t t = 0; t + 2 < mesh.triangles.size() && positions.size() < kMostNavVertices; t += 3) {
		const sim::Vec3 &a = mesh.triangles[t], &b = mesh.triangles[t + 1], &c = mesh.triangles[t + 2];
		const float cx = (a[0] + b[0] + c[0]) / 3.0f - camera.x, cz = (a[2] + b[2] + c[2]) / 3.0f - camera.z;
		if (cx * cx + cz * cz > r2) {
			continue;
		}
		const Vector3 va(a[0], a[1] + kNavLift, a[2]), vb(b[0], b[1] + kNavLift, b[2]), vc(c[0], c[1] + kNavLift, c[2]);
		for (const auto &[p, q] : { std::pair{ va, vb }, std::pair{ vb, vc }, std::pair{ vc, va } }) {
			positions.push_back(p);
			positions.push_back(q);
			colors.push_back(kNav);
			colors.push_back(kNav);
		}
	}
	nav_vertices_ = positions.size();
	upload_lines(nav_mesh_, nav_instance_, scenario_, material_, positions, colors, shown_ && nav_);
}

void AiDebugView::place_labels(const Camera3D *p_camera) {
	labels_shown_ = 0;
	const auto show = [&](const sim::Vec3 &p_at, float p_up, const std::string &p_text, bool p_always) {
		if (p_camera == nullptr || labels_shown_ >= label_ids_.size()) {
			return;
		}
		const Vector3 world(p_at[0], p_at[1] + p_up, p_at[2]);
		if (p_camera->is_position_behind(world) ||
				(!p_always && p_camera->get_global_position().distance_to(world) > host::kAiDebugLabelMetres)) {
			return;
		}
		Label *l = label(labels_shown_++);
		l->set_text(to_godot(p_text));
		l->reset_size();
		l->set_position(p_camera->unproject_position(world) - Vector2(l->get_size().x * 0.5f, l->get_size().y));
		l->set_visible(true);
	};
	for (const host::AiDebugVehicle &v : snapshot_.vehicles) {
		const bool crewed_by_bot = std::any_of(v.occupants.begin(),
				v.occupants.begin() + std::min<size_t>(v.seats, v.occupants.size()),
				[&](uint8_t p_slot) { return p_slot != net::kNoVehicleOccupant && snapshot_.bot(p_slot) != nullptr; });
		if (v.bot_driven || crewed_by_bot) {
			show(v.position, kLabelVehicleUp, host::ai_debug_vehicle_label(snapshot_, v), int(v.index) == focus_);
		}
	}
	for (const host::AiDebugBot &b : snapshot_.bots) {
		if (b.vehicle < 0) {
			show(b.position, kLabelBotUp, host::ai_debug_bot_label(b), false);
		}
	}
	for (size_t i = labels_shown_; i < label_ids_.size(); ++i) {
		if (Label *l = label(i)) {
			l->set_visible(false);
		}
	}
}

void AiDebugView::update(const Camera3D *p_camera) {
	if (layer_id_ == 0) {
		return;
	}
	drain_events();
	if (!shown_) {
		return;
	}
	if (channel_ != nullptr && channel_->copy_snapshot(snapshot_) && focus_ >= 0 &&
			snapshot_.vehicle(focus_) == nullptr) {
		focus_ = -1;
	}
	draw_lines();
	draw_screen_lines(p_camera);
	draw_nav(p_camera);
	place_labels(p_camera);
	write_panel();
}

}
