#pragma once

#include "iff_frame.h"

#include "bf3/host/vehicle_minimap.h"
#include "bf3/sim/commo.h"

#include "bf3/core/ui/hud_icons.h"
#include "bf3/core/ui/icon3d_placement.h"
#include "bf3/core/ui/interaction_tag.h"
#include "bf3/core/ui/nametags.h"
#include "bf3/core/ui/squad_order_marks.h"
#include "bf3/core/ui/ui_stage.h"

#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace godot {
class Camera3D;
}

namespace bf3::core::ui {
struct HudWorldTags;
}

namespace bf3::host {
struct GunplayLevel;
}

namespace bf3::godot_side {

class Bf3LevelSession;

// STAND-IN: a budget of 4 nametag line-of-sight rays a frame; a soldier reached once it is spent is decided without a
// sight test. Settle: a note on how the nametag tests line of sight.
inline constexpr uint32_t kMaxLosRaysPerFrame = 4;
inline constexpr double kNativeTagsSummaryEveryS = 30.0;
// INFERRED: a world tag behind the camera is pushed along its camera-space x and y from the snap origin, 4096 stage
// units, far enough to reach the SnapSafeZone edge. Settle: retail footage of a grenade alert behind the player.
inline constexpr float kAlertBehindReach = 4096.0f;
inline constexpr uint32_t kOrderTagId = 0xFF000000u;
inline constexpr uint32_t kCaptureTagId = 0xFE000000u;
inline constexpr uint32_t kInteractionTagId = 0xFD000000u;

struct NativeMinimapVehicle {
	host::MinimapVehicle hull;
	std::string_view icon;
};

struct NativeVehicleMarker {
	uint16_t spawner = 0;
	uint8_t spotted_kind = 0;
	godot::Vector2 anchor;
	float scale = 1.0f;
	float alpha = 1.0f;
	float distance_m = 0.0f;
};

struct NativeAlert {
	uint32_t id = 0;
	uint8_t slot = 0;
	uint32_t shot_index = 0;
	std::array<float, 3> position{};
	float distance_m = 0.0f;
	bool in_front = false;
	core::ui::Icon3dPlacement placement;
};

struct NativeOrderMark {
	core::ui::HudSquadOrder order = core::ui::HudSquadOrder::None;
	uint8_t squad = 0;
	std::array<float, 3> position{};
	float distance_m = 0.0f;
	bool in_front = false;
	core::ui::Icon3dPlacement placement;
};

struct NativeInteraction {
	uint16_t spawner = 0;
	std::array<float, 3> position{};
	float distance_m = 0.0f;
	float crosshair_stage = 0.0f;
	bool looking_at = false;
	std::string button;
	std::string text;
	core::ui::Icon3dPlacement placement;
};

struct NativeTag {
	uint8_t slot = 0;
	core::ui::TagRelation relation = core::ui::TagRelation::None;
	bool icon = false;
	bool name = false;
	bool squad_leader = false;
	float scale = 1.0f;
	float alpha = 1.0f;
	float distance_m = 0.0f;
	uint8_t kit = kIffNoKit;
	uint8_t spotted_kind = 0;
	int32_t need_icon = 0;
	godot::Vector2 anchor;
	godot::String text;
};

struct NativeTagStats {
	uint64_t frames = 0;
	uint64_t friendly_icons = 0;
	uint64_t friendly_names = 0;
	uint64_t enemy_names = 0;
	uint64_t los_rays = 0;
	uint64_t los_blocked = 0;
	uint64_t minimap_friendly = 0;
	uint64_t minimap_enemy = 0;
	uint64_t minimap_hidden_enemies = 0;
	uint64_t unknown_team = 0;
	uint64_t frame_ns = 0;
	uint64_t frame_max_ns = 0;
	uint64_t alert_candidates = 0;
	uint64_t alert_tags = 0;
	uint64_t order_frames = 0;
	uint64_t order_tags = 0;
	uint64_t capture_tags = 0;
	uint64_t spotted_icons = 0;
	uint64_t vehicle_markers = 0;
	uint64_t need_icons = 0;
	uint64_t orders_received = 0;
};

std::string_view need_icon_name(int32_t p_icon);

class NativeTags {
public:
	explicit NativeTags(Bf3LevelSession *p_session);
	~NativeTags();
	NativeTags(const NativeTags &) = delete;
	NativeTags &operator=(const NativeTags &) = delete;

	void update(const godot::Camera3D *p_camera, bool p_show, godot::Vector2 p_viewport_size);
	void update_alerts(const godot::Camera3D *p_camera, bool p_show, const core::ui::UiStage &p_stage,
			core::ui::HudWorldTags &r_tags);
	const core::ui::Icon3dStyle &alert_style() const { return alert_style_; }
	const std::vector<NativeAlert> &alerts() const { return alerts_; }
	void update_capture_points(const godot::Camera3D *p_camera, bool p_show, const core::ui::UiStage &p_stage,
			const core::ui::HudModel &p_model, const std::function<std::string(uint32_t)> &p_localise,
			core::ui::HudWorldTags &r_tags);
	void update_orders(const godot::Camera3D *p_camera, bool p_show, const core::ui::UiStage &p_stage,
			core::ui::HudWorldTags &r_tags);
	void update_interaction(const godot::Camera3D *p_camera, bool p_show, const core::ui::UiStage &p_stage,
			const core::ui::ItemIconIndex *p_items, const core::ui::TranslateSid &p_translate,
			core::ui::HudWorldTags &r_tags);
	const std::optional<NativeInteraction> &interaction() const { return interaction_; }
	const core::ui::Icon3dStyle &marker_style() const { return marker_style_; }
	const std::optional<NativeOrderMark> &order_mark() const { return order_; }

	bool loaded() const { return applied_; }
	const core::ui::NametagStyle &style() const { return style_; }
	const std::array<std::string, 4> &kit_icons() const { return kit_icons_; }
	const std::vector<NativeTag> &tags() const { return tags_; }
	const std::vector<IffMinimapEntry> &minimap() const { return minimap_; }
	const std::vector<NativeMinimapVehicle> &minimap_vehicles() const { return minimap_vehicles_; }
	const std::vector<NativeVehicleMarker> &vehicle_markers() const { return vehicle_markers_; }
	float canvas_scale() const { return canvas_scale_; }
	const NativeTagStats &stats() const { return stats_; }

private:
	struct Loaded;
	void run_loader();
	void apply_loaded();
	void log_summary() const;
	core::ui::Icon3dPlacement place(const godot::Camera3D &p_camera, const core::ui::Icon3dStyle &p_style,
			const core::ui::UiStage &p_stage, const godot::Vector3 &p_at, float &r_distance, bool &r_in_front) const;

	Bf3LevelSession *session_ = nullptr;
	std::thread loader_;
	std::atomic<bool> published_{ false };
	std::atomic<bool> stop_{ false };
	std::mutex mutex_;
	std::shared_ptr<const Loaded> loaded_;
	bool applied_ = false;
	core::ui::NametagStyle style_;
	core::ui::SpottingRules spotting_;
	core::ui::Icon3dStyle alert_style_;
	core::ui::Icon3dStyle marker_style_;
	core::ui::Icon3dStyle capture_style_;
	core::ui::Icon3dStyle interaction_style_;
	core::ui::InteractionLookAt interaction_look_;
	std::optional<NativeInteraction> interaction_;
	std::optional<NativeOrderMark> order_;
	std::vector<NativeAlert> alerts_;
	std::array<std::string, 4> kit_icons_;
	IffReveal reveal_;
	sim::commo::OrderIcon order_icon_;
	double order_clock_ = -1.0;
	std::shared_ptr<const host::GunplayLevel> spotter_level_;
	std::optional<sim::spotting::SpotterDef> spotter_;
	NativeTagStats stats_;
	std::vector<NativeTag> tags_;
	std::vector<IffMinimapEntry> minimap_;
	std::vector<NativeMinimapVehicle> minimap_vehicles_;
	std::vector<NativeVehicleMarker> vehicle_markers_;
	float canvas_scale_ = 1.0f;
	double summary_at_s_ = -1.0;
};

}
