#pragma once

#include "bf3/host/ai_debug.h"
#include "bf3/sim/nav.h"

#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <array>
#include <cstdint>
#include <deque>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace godot {
class Camera3D;
class CanvasLayer;
class InputEventKey;
class Label;
class Node;
}

namespace bf3::godot_side {

inline constexpr int32_t kAiDebugLayer = 97;
inline constexpr size_t kAiDebugLabels = 48;
inline constexpr float kAiDebugNavMetres = 120.0f;

using AiDebugNavSource = std::function<std::shared_ptr<const sim::NavWorld>(uint8_t p_hull_class)>;

struct AiDebugLines {
	std::vector<godot::Vector3> positions;
	std::vector<std::array<float, 4>> colors;
};

void ai_debug_vehicle_lines(const host::AiDebugSnapshot &p_snapshot, int p_focus, AiDebugLines &r_out);

class AiDebugView {
public:
	AiDebugView() = default;
	AiDebugView(const AiDebugView &) = delete;
	AiDebugView &operator=(const AiDebugView &) = delete;
	~AiDebugView();

	void attach(godot::Node *p_parent, const godot::RID &p_scenario, std::shared_ptr<host::AiDebugChannel> p_channel,
			std::string p_log_path, AiDebugNavSource p_nav);
	bool attached() const { return layer_id_ != 0; }
	bool handle_key(const godot::InputEventKey &p_key, const godot::Camera3D *p_camera);
	void set_shown(bool p_shown);
	bool shown() const { return shown_; }
	void focus_next(const godot::Camera3D *p_camera, bool p_nearest);
	void set_focus(int p_vehicle) { focus_ = p_vehicle; }
	int focus() const { return focus_; }
	void set_nav(bool p_on);
	bool nav() const { return nav_; }
	void update(const godot::Camera3D *p_camera);

	const host::AiDebugSnapshot &snapshot() const { return snapshot_; }
	size_t line_vertices() const { return line_vertices_; }
	size_t nav_vertices() const { return nav_vertices_; }
	size_t labels_shown() const { return labels_shown_; }
	std::string label_text(size_t p_index) const;
	size_t panel_events() const { return recent_.size(); }
	const std::string &log_path() const { return log_path_; }
	uint64_t logged() const { return logged_; }
	bool remote() const { return channel_ == nullptr; }

private:
	godot::CanvasLayer *layer() const;
	godot::Label *label(size_t p_index) const;
	godot::Label *panel() const;
	void free_render();
	void draw_lines();
	void draw_screen_lines(const godot::Camera3D *p_camera);
	void draw_nav(const godot::Camera3D *p_camera);
	void place_labels(const godot::Camera3D *p_camera);
	void drain_events();
	void write_panel();

	std::shared_ptr<host::AiDebugChannel> channel_;
	AiDebugNavSource nav_source_;
	uint64_t layer_id_ = 0;
	uint64_t panel_id_ = 0;
	std::vector<uint64_t> label_ids_;
	godot::RID scenario_;
	godot::RID shader_;
	godot::RID material_;
	godot::RID line_canvas_;
	AiDebugLines lines_;
	godot::RID nav_mesh_;
	godot::RID nav_instance_;
	bool shown_ = false;
	bool nav_ = false;
	int focus_ = -1;
	uint64_t drawn_revision_ = UINT64_MAX;
	int drawn_focus_ = -2;
	host::AiDebugSnapshot snapshot_;
	uint64_t seen_event_ = 0;
	std::deque<host::AiDebugEvent> recent_;
	std::string log_path_;
	std::ofstream log_;
	bool log_failed_ = false;
	uint64_t logged_ = 0;
	size_t line_vertices_ = 0;
	size_t nav_vertices_ = 0;
	size_t labels_shown_ = 0;
	int nav_class_ = -1;
	std::optional<godot::Vector3> nav_centre_;
	std::array<std::shared_ptr<const sim::NavDebugMesh>, 2> nav_meshes_;
};

}
