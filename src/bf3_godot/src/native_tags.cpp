#include "native_tags.h"

#include "commo_frame.h"
#include "godot_util.h"
#include "input_mapper.h"
#include "level_session.h"

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/kit_def.h"
#include "bf3/core/install.h"
#include "bf3/core/ui/hud_widgets.h"
#include "bf3/core/ui/icon3d_placement.h"
#include "bf3/core/ui/ui_stage.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/core/util/text.h"
#include "bf3/host/hud_feed.h"
#include "bf3/host/level_load.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/net/loopback_ping.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/vehicles/vehicle_armament.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_map.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <span>

using namespace godot;
namespace ui = bf3::core::ui;

namespace bf3::godot_side {

namespace {

// INFERRED: the kit icons come from gameplay/teams/us's kits, each matched to the kit index by the role word in its
// name, and serve both teams. Settle: compare the RU kits' UIHudIcon values.
constexpr std::array<const char *, 4> kKitRoles{ "assault", "engineer", "support", "recon" };

uint8_t own_team_of(const host::PresentationFrame &p_frame) {
	if (p_frame.own_team == 1 || p_frame.own_team == 2) {
		return p_frame.own_team;
	}
	const size_t rows = std::min<size_t>(p_frame.player_count, p_frame.players.size());
	for (size_t i = 0; i < rows; ++i) {
		if (p_frame.players[i].slot == p_frame.stats.slot && (p_frame.players[i].team == 1 || p_frame.players[i].team == 2)) {
			return p_frame.players[i].team;
		}
	}
	return 0;
}

Vector3 vec(const sim::Vec3 &p_v) {
	return Vector3(p_v[0], p_v[1], p_v[2]);
}

}

struct NativeTags::Loaded {
	ui::NametagStyle style;
	ui::SpottingRules spotting;
	ui::Icon3dStyle alert_style;
	ui::Icon3dStyle marker_style;
	ui::Icon3dStyle capture_style;
	ui::Icon3dStyle interaction_style;
	ui::InteractionLookAt interaction_look;
	std::array<std::string, 4> kit_icons;
	std::string notes;
	double seconds = 0.0;
};

NativeTags::NativeTags(Bf3LevelSession *p_session) :
		session_(p_session) {
	loader_ = std::thread([this]() { run_loader(); });
}

NativeTags::~NativeTags() {
	stop_.store(true);
	if (loader_.joinable()) {
		loader_.join();
	}
	if (stats_.frames > 0) {
		log_summary();
	}
}

void NativeTags::run_loader() {
	const auto t0 = std::chrono::steady_clock::now();
	auto out = std::make_shared<Loaded>();
	std::string notes;
	core::Result<std::shared_ptr<core::Install>> install = core::Install::open(session_->install());
	if (install) {
		const std::string level = session_->level_id();
		core::Result<std::unique_ptr<core::EbxLibrary>> lib = core::EbxLibrary::open(*install, { "Win32/Levels/" + level + "/" + level }, 2);
		if (lib && !stop_.load()) {
			core::gameplay::WorkBudget budget;
			if (core::Result<ui::NametagStyle> s = ui::read_nametag_style(**lib, &budget)) {
				out->style = *s;
			} else {
				notes += " nametag style: " + s.error().message + " (retail defaults);";
			}
			if (core::Result<ui::SpottingRules> s = ui::read_spotting_rules(**lib, &budget)) {
				out->spotting = *s;
			} else {
				notes += " spotting: " + s.error().message + " (retail defaults);";
			}
			if (core::Result<ui::Icon3dStyle> s = ui::read_icon3d_style(**lib, ui::kAlerttagCompPartition, &budget)) {
				out->alert_style = *s;
			} else {
				notes += " alert tag style: " + s.error().message + " (retail defaults);";
			}
			if (core::Result<ui::Icon3dStyle> s =
							ui::read_icon3d_style(**lib, ui::kMapmarkerTagCompPartition, &budget)) {
				out->marker_style = *s;
			} else {
				notes += " map marker style: " + s.error().message + ";";
			}
			if (core::Result<ui::Icon3dStyle> s =
							ui::read_icon3d_style(**lib, ui::kCapturepointTagCompPartition, &budget)) {
				out->capture_style = *s;
			} else {
				notes += " capture point tag style: " + s.error().message + ";";
			}
			if (core::Result<ui::Icon3dStyle> s =
							ui::read_icon3d_style(**lib, ui::kInteractionCompPartition, &budget)) {
				out->interaction_style = *s;
			} else {
				notes += " interaction tag style: " + s.error().message + ";";
			}
			if (core::Result<ui::InteractionLookAt> s = ui::read_interaction_look_at(**lib, &budget)) {
				out->interaction_look = *s;
			} else {
				notes += " interaction look-at: " + s.error().message + ";";
			}
			if (const core::EbxPartition *team = (*lib)->partition_by_name("gameplay/teams/us")) {
				if (core::Result<core::gameplay::TeamDef> td = core::gameplay::read_team_data(**lib, team->primary(), &budget)) {
					for (const std::string &kit_name : td->kits) {
						const std::string lower = core::to_lower_ascii(kit_name);
						const size_t slash = lower.find_last_of('/');
						const std::string tail = slash == std::string::npos ? lower : lower.substr(slash + 1);
						size_t k = kKitRoles.size();
						for (size_t r = 0; r < kKitRoles.size(); ++r) {
							if (tail.find(kKitRoles[r]) != std::string::npos) {
								k = r;
								break;
							}
						}
						if (k >= out->kit_icons.size()) {
							continue;
						}
						if (core::Result<core::gameplay::KitDef> kit = core::gameplay::read_kit_def(**lib, kit_name)) {
							if (kit->hud_icon.size() < 64) {
								out->kit_icons[k] = kit->hud_icon;
							}
						} else {
							notes += " kit " + kit_name + ": " + kit.error().message + ";";
						}
					}
				}
			}
		} else if (!lib) {
			notes += " level library: " + lib.error().message + ";";
		}
	} else {
		notes += " install: " + install.error().message + ";";
	}
	out->notes = notes;
	out->seconds = core::seconds_since(t0);
	std::lock_guard<std::mutex> lock(mutex_);
	loaded_ = out;
	published_.store(true, std::memory_order_release);
}

void NativeTags::apply_loaded() {
	if (applied_ || !published_.load(std::memory_order_acquire)) {
		return;
	}
	applied_ = true;
	std::shared_ptr<const Loaded> l;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		l = loaded_;
	}
	if (l == nullptr) {
		return;
	}
	style_ = l->style;
	spotting_ = l->spotting;
	alert_style_ = l->alert_style;
	marker_style_ = l->marker_style;
	capture_style_ = l->capture_style;
	interaction_style_ = l->interaction_style;
	interaction_look_ = l->interaction_look;
	kit_icons_ = l->kit_icons;
	char line[512];
	std::snprintf(line, sizeof(line),
			"[tags] nametags %s (FriendlyTint %.2f %.2f %.2f, SquadTint %.2f %.2f %.2f, EnemyTint %.2f %.2f %.2f, IconSize %.0f, ShowLabelRange %.0f m, look-at "
			"%.0f..%.0f within %.0f m, VerticalOffset %.2f m, %u clamped), spotting %s (fire reveal %.2f s), kit icons %s %s %s %s, %.2f s;%s",
			style_.from_data ? "from data" : "retail defaults", double(style_.friendly_tint[0]), double(style_.friendly_tint[1]), double(style_.friendly_tint[2]),
			double(style_.squad_tint[0]), double(style_.squad_tint[1]), double(style_.squad_tint[2]), double(style_.enemy_tint[0]), double(style_.enemy_tint[1]),
			double(style_.enemy_tint[2]), double(style_.icon_size), double(style_.show_label_range), double(style_.max_look_at_threshold),
			double(style_.min_look_at_threshold), double(style_.min_look_at_threshold_distance), double(style_.vertical_offset), style_.clamped,
			spotting_.from_data ? "from data" : "retail defaults", double(spotting_.fire_reveal_seconds()), kit_icons_[0].c_str(), kit_icons_[1].c_str(),
			kit_icons_[2].c_str(), kit_icons_[3].c_str(), l->seconds, l->notes.c_str());
	UtilityFunctions::print(line);
}

void NativeTags::log_summary() const {
	const double n = double(std::max<uint64_t>(1, stats_.frames));
	char line[640];
	std::snprintf(line, sizeof(line),
			"[tags] %llu frames: minimap per frame %.1f friendly + %.1f revealed enemies (%.1f enemies hidden); nametags per frame %.1f friendly icons, %.2f "
			"friendly names, %.3f enemy names; LOS rays %llu (%llu blocked); %llu soldier-frames without a team; style %s, reveal %.2f s; main thread %.1f us "
			"per frame (max %.1f us)",
			(unsigned long long)stats_.frames, double(stats_.minimap_friendly) / n, double(stats_.minimap_enemy) / n, double(stats_.minimap_hidden_enemies) / n,
			double(stats_.friendly_icons) / n, double(stats_.friendly_names) / n, double(stats_.enemy_names) / n, (unsigned long long)stats_.los_rays,
			(unsigned long long)stats_.los_blocked, (unsigned long long)stats_.unknown_team, style_.from_data ? "from data" : "defaults",
			double(spotting_.fire_reveal_seconds()), double(stats_.frame_ns) / n * 1e-3, double(stats_.frame_max_ns) * 1e-3);
	UtilityFunctions::print(line);
}

ui::Icon3dPlacement NativeTags::place(const Camera3D &p_camera, const ui::Icon3dStyle &p_style,
		const ui::UiStage &p_stage, const Vector3 &p_at, float &r_distance, bool &r_in_front) const {
	const Transform3D view = p_camera.get_global_transform();
	const Vector3 local = view.affine_inverse().xform(p_at);
	r_distance = view.origin.distance_to(p_at);
	r_in_front = local.z < 0.0f;
	ui::SwfPoint stage;
	if (r_in_front) {
		const Vector2 w = p_camera.unproject_position(p_at);
		stage = ui::ui_window_to_stage(p_stage, ui::SwfPoint{ w.x, w.y });
	} else {
		const ui::SwfPoint o = ui::icon3d_snap_origin(p_style, p_stage.visible);
		stage = ui::SwfPoint{ o.x + local.x * kAlertBehindReach, o.y - local.y * kAlertBehindReach };
	}
	return ui::place_icon3d(p_style, r_distance, r_in_front, stage, p_stage.visible);
}

void NativeTags::update_orders(
		const Camera3D *p_camera, bool p_show, const ui::UiStage &p_stage, ui::HudWorldTags &r_tags) {
	order_.reset();
	if (session_ == nullptr || !applied_) {
		return;
	}
	const host::PresentationFrame &f = session_->frame();
	if (!f.valid) {
		return;
	}
	const size_t rows = std::min<size_t>(f.player_count, f.players.size());
	const std::optional<net::SquadOrder> o = host::own_squad_order(
			f.squad_orders, std::span<const net::PlayerRow>(f.players.data(), rows), f.stats.slot);
	if (!o) {
		return;
	}
	NativeOrderMark mark;
	mark.order = host::hud_squad_order(o->kind);
	mark.squad = o->squad;
	mark.position = { o->position[0], o->position[1], o->position[2] };
	++stats_.order_frames;
	if (p_show && p_camera != nullptr && p_camera->is_inside_tree() && p_stage.scale > 0.0f) {
		const Vector3 at(mark.position[0], mark.position[1] + marker_style_.vertical_offset, mark.position[2]);
		mark.placement = place(*p_camera, marker_style_, p_stage, at, mark.distance_m, mark.in_front);
		if (std::optional<ui::HudWorldTag> tag =
						ui::squad_order_tag(kOrderTagId + mark.squad, mark.order, mark.placement)) {
			r_tags.tags.push_back(std::move(*tag));
			++stats_.order_tags;
		}
	}
	order_ = mark;
}

void NativeTags::update_capture_points(const Camera3D *p_camera, bool p_show, const ui::UiStage &p_stage,
		const ui::HudModel &p_model, const std::function<std::string(uint32_t)> &p_localise, ui::HudWorldTags &r_tags) {
	if (!applied_ || !p_show || p_camera == nullptr || !p_camera->is_inside_tree() || !(p_stage.scale > 0.0f)) {
		return;
	}
	const ui::HudCapturePointList &points = p_model.capture_points.capturepoints_status_data;
	// INFERRED: the flag letters run A, B, C over the non-HQ points in the model's order. Settle: each point's letter
	// on retail Conquest footage or a data field naming it.
	char letter = 'A';
	for (size_t i = 0; i < points.count && i < points.points.size(); ++i) {
		const ui::HudCapturePoint &c = points.points[i];
		const char label = c.hq ? char(0) : letter++;
		const Vector3 at(c.x, p_model.capture_point_y[i] + capture_style_.vertical_offset, c.z);
		float distance = 0.0f;
		bool in_front = false;
		const ui::Icon3dPlacement p = place(*p_camera, capture_style_, p_stage, at, distance, in_front);
		if (!p.shown) {
			continue;
		}
		const std::string name =
				c.location_sid_hash != 0 && p_localise ? p_localise(c.location_sid_hash) : std::string();
		ui::HudWorldTag tag = ui::capture_point_tag(kCaptureTagId + uint32_t(i), c, label, name, distance, p);
		r_tags.tags.push_back(std::move(tag));
		++stats_.capture_tags;
	}
}

void NativeTags::update_alerts(
		const Camera3D *p_camera, bool p_show, const ui::UiStage &p_stage, ui::HudWorldTags &r_tags) {
	r_tags.tags.clear();
	alerts_.clear();
	if (session_ == nullptr) {
		return;
	}
	apply_loaded();
	if (!applied_ || !p_show || p_camera == nullptr || !p_camera->is_inside_tree() || !(p_stage.scale > 0.0f)) {
		return;
	}
	const host::PresentationFrame &f = session_->frame();
	if (!f.valid) {
		return;
	}
	const size_t n = std::min<size_t>(f.grenade_count, f.grenades.size());
	for (size_t i = 0; i < n; ++i) {
		const host::PresentedGrenade &g = f.grenades[i];
		const Vector3 at(g.position[0], g.position[1] + alert_style_.vertical_offset, g.position[2]);
		float distance = 0.0f;
		bool in_front = false;
		const ui::Icon3dPlacement p = place(*p_camera, alert_style_, p_stage, at, distance, in_front);
		++stats_.alert_candidates;
		if (!p.shown) {
			continue;
		}
		ui::HudWorldTag tag;
		tag.id = ((uint32_t(g.slot) << 24) ^ g.shot_index) + 1u;
		tag.component = ui::HudTagComponent::Alert;
		tag.x = p.x;
		tag.y = p.y;
		tag.scale = p.scale;
		tag.alpha = p.alpha;
		tag.data.push_back(ui::HudDataEntry{ "Snap", ui::As2Value::of(p.snapped), true });
		r_tags.tags.push_back(std::move(tag));
		alerts_.push_back(NativeAlert{
				r_tags.tags.back().id, g.slot, g.shot_index, { at.x, at.y, at.z }, distance, in_front, p });
		++stats_.alert_tags;
	}
}

void NativeTags::update_interaction(const Camera3D *p_camera, bool p_show, const ui::UiStage &p_stage,
		const ui::ItemIconIndex *p_items, const ui::TranslateSid &p_translate, ui::HudWorldTags &r_tags) {
	interaction_.reset();
	if (session_ == nullptr || !applied_ || !p_show || p_camera == nullptr || !p_camera->is_inside_tree() ||
			!(p_stage.scale > 0.0f)) {
		return;
	}
	const host::PresentationFrame &f = session_->frame();
	const std::shared_ptr<const host::SharedLevel> level = session_->shared_level();
	const host::LevelVehicles *lv = level != nullptr ? level->vehicles.get() : nullptr;
	if (!f.valid || !f.own_enter_target || lv == nullptr || *f.own_enter_target >= lv->spawners.size()) {
		return;
	}
	const host::PresentedVehicle *v = nullptr;
	for (size_t i = 0; i < f.vehicle_count && i < f.vehicles.size(); ++i) {
		v = f.vehicles[i].spawner == *f.own_enter_target ? &f.vehicles[i] : v;
	}
	const host::LevelVehicleKind &kind = lv->kinds[lv->spawners[*f.own_enter_target].kind];
	if (v == nullptr || kind.model == nullptr) {
		return;
	}
	sim::VehicleBodyState body;
	body.com_position = v->com_position;
	body.rotation = v->rotation;
	// SOURCE: notes R12-U-hud D3 (the tag sits at the vehicle's transform moved by its InteractionOffset).
	// INFERRED: the offset turns with the hull about the body origin. Settle: the tag builder's position math.
	const sim::Vec3 at = sim::vehicles::hull_transform(v->rotation, host::vehicle_body_origin(*kind.model, body))
								 .transform_point(kind.interaction_offset);
	NativeInteraction out;
	out.spawner = *f.own_enter_target;
	out.position = { at[0], at[1] + interaction_style_.vertical_offset, at[2] };
	bool in_front = false;
	const Vector3 where(out.position[0], out.position[1], out.position[2]);
	out.placement = place(*p_camera, interaction_style_, p_stage, where, out.distance_m, in_front);
	const Vector2 window = p_camera->get_viewport()->get_visible_rect().size;
	out.crosshair_stage =
			in_front ? (p_camera->unproject_position(where) - window * 0.5f).length() / p_stage.scale : INFINITY;
	// INFERRED: the tag is looked at within the nametags' look-at radius, from UIInteractionCompData's thresholds.
	// Settle: a note on UIInteractionComp's look-at test.
	out.looking_at = out.crosshair_stage <= ui::look_at_threshold(interaction_look_.min_look_at_threshold,
													interaction_look_.max_look_at_threshold,
													interaction_look_.min_look_at_threshold_distance, out.distance_m);
	// INFERRED: the button shows the key bound to Use, as input concept 46 reads as the enter and exit concept (notes
	// R12-U-hud D3). Settle: the meaning of input concept 46.
	const StringName use = InputMapper::vehicle_action_name(InputMapper::VehicleAction::Use);
	InputMap *map = InputMap::get_singleton();
	const auto events = map->has_action(use) ? map->action_get_events(use) : decltype(map->action_get_events(use))();
	for (int64_t i = 0; i < events.size() && out.button.empty(); ++i) {
		const Ref<InputEventKey> key = events[i];
		if (key.is_valid()) {
			const Key code = key->get_physical_keycode() != KEY_NONE ? key->get_physical_keycode() : key->get_keycode();
			out.button = to_std(OS::get_singleton()->get_keycode_string(code));
		}
	}
	// SOURCE: notes R12-U-hud D3 and ui/uivehiclemetadata (the UIVehicleDescription whose ItemIds hold the vehicle's
	// VehicleHudData.VehicleItemHash names it; the M1A2's 959813303 gives ID_P_VNAME_M1ABRAMS).
	// INFERRED: that item table is the client's. Settle: notes R12-U-hud NOT FOUND (the table behind VehicleItemHash).
	const ui::ItemIcon *item = p_items != nullptr && kind.item_hash != 0 ? p_items->find(kind.item_hash) : nullptr;
	out.text = ui::vehicle_enter_text(
			p_translate, item != nullptr ? std::string_view(item->name_sid) : std::string_view());
	if (out.placement.shown) {
		r_tags.tags.push_back(ui::vehicle_interaction_tag(
				kInteractionTagId + out.spawner, out.placement, out.looking_at, out.button, out.text));
	}
	interaction_ = out;
}

std::string_view need_icon_name(int32_t p_icon) {
	switch (p_icon) {
		case sim::commo::kIconNeedBackup:
			return "UIHudIcon_NeedBackup";
		case sim::commo::kIconNeedAmmo:
			return "UIHudIcon_NeedAmmo";
		case sim::commo::kIconNeedMedic:
			return "UIHudIcon_NeedMedic";
		case sim::commo::kIconNeedPickup:
			return "UIHudIcon_NeedPickup";
		case sim::commo::kIconNeedRepair:
			return "UIHudIcon_NeedRepair";
		case sim::commo::kIconNeedAmmoHighlight:
			return "UIHudIcon_NeedAmmoHighlight";
		case sim::commo::kIconNeedMedicHighlight:
			return "UIHudIcon_NeedMedicHighlight";
		case sim::commo::kIconNeedRepairHighlight:
			return "UIHudIcon_NeedRepairHighlight";
		case sim::commo::kIconNeedPickupHighlight:
			return "UIHudIcon_NeedPickupHighlight";
		default:
			return {};
	}
}

void NativeTags::update(const Camera3D *p_camera, bool p_show, Vector2 p_viewport_size) {
	tags_.clear();
	minimap_.clear();
	minimap_vehicles_.clear();
	vehicle_markers_.clear();
	if (session_ == nullptr) {
		return;
	}
	apply_loaded();
	const auto t_frame = std::chrono::steady_clock::now();
	const uint64_t now_ns = net::monotonic_ns();
	const double now_s = double(now_ns) * 1e-9;
	std::array<IffSoldier, net::kMaxSlots> soldiers{};
	const host::PresentationFrame &f = session_->frame();
	const size_t n = iff_soldiers(f, now_ns, soldiers);
	ui::NametagViewer viewer;
	viewer.team = own_team_of(f);
	viewer.squad = iff_own_squad(f);
	const std::span<const IffSoldier> all(soldiers.data(), n);
	reveal_.update(all, now_s, spotting_.fire_reveal_seconds());
	const std::shared_ptr<const host::SharedLevel> shared = session_->shared_level();
	const host::GunplayLevel *gunplay = shared != nullptr ? shared->gunplay.get() : nullptr;
	const sim::commo::Supplies mine = own_supplies(f, gunplay);
	if (f.own_order.serial > order_icon_.seen) {
		sim::commo::receive_order(
				order_icon_, f.own_order.serial, f.own_order.notice.order, f.own_order.notice.issuer, mine);
		++stats_.orders_received;
	}
	sim::commo::step_order_icon(order_icon_, order_clock_ >= 0.0 ? float(now_s - order_clock_) : 0.0f,
			f.server_own_valid && f.server_own.health > 0.0f);
	order_clock_ = now_s;
	if (const std::shared_ptr<const host::GunplayLevel> level = shared != nullptr ? shared->gunplay : nullptr;
			level != spotter_level_) {
		spotter_level_ = level;
		spotter_.reset();
		if (level != nullptr) {
			if (core::Result<sim::spotting::SpottingDef> d = sim::spotting::make_spotting_def(level->soldier);
					d && d->spotter_present) {
				spotter_ = d->spotter;
			}
		}
	}
	sim::commo::NeedParty me;
	me.health = f.own_curr.health;
	me.max_health = gunplay != nullptr ? gunplay->max_health : 100.0f;
	me.low_ammo = f.stats.slot < f.spots.size() && f.spots[f.stats.slot].low_ammo;
	me.supplies = mine;
	me.def = spotter_ ? &*spotter_ : nullptr;
	++stats_.frames;
	for (const IffSoldier &s : all) {
		stats_.unknown_team += s.team == 0 ? 1u : 0u;
	}

	std::array<IffMinimapEntry, net::kMaxSlots> entries{};
	IffMinimapCounts counts;
	const bool no_minimap = shared != nullptr && shared->no_minimap_spotting;
	const bool no_3d = shared != nullptr && shared->no_3d_spotting;
	const size_t m = iff_minimap(all, viewer, reveal_, now_s, entries, &counts, no_minimap);
	minimap_.assign(entries.begin(), entries.begin() + std::ptrdiff_t(m));
	stats_.minimap_friendly += counts.friendly + counts.squad;
	stats_.minimap_enemy += counts.enemy;
	stats_.minimap_hidden_enemies += counts.hidden_enemies;
	if (const host::LevelVehicles *lv = shared != nullptr ? shared->vehicles.get() : nullptr) {
		std::array<host::MinimapVehicle, host::kMaxPresentedVehicles> hulls{};
		const size_t nh = host::minimap_vehicles(
				f, viewer.team, host::present_render_ticks(f, now_ns), no_minimap, no_3d, hulls);
		for (size_t i = 0; i < nh; ++i) {
			if (hulls[i].spawner < lv->spawners.size()) {
				minimap_vehicles_.push_back(
						NativeMinimapVehicle{ hulls[i], lv->kinds[lv->spawners[hulls[i].spawner].kind].minimap_icon });
			}
		}
	}

	const bool show = p_show && p_camera != nullptr && p_camera->is_inside_tree() && viewer.team != 0 && p_viewport_size.y > 0.0f;
	if (show) {
		canvas_scale_ = float(ui::ui_stage_show_all(p_viewport_size.x, p_viewport_size.y).scale);
		const Vector2 centre = p_viewport_size * 0.5f;
		const Vector3 eye = p_camera->get_global_transform().origin;
		const sim::CollisionWorld *world = session_->collision_world();
		uint32_t rays = 0;
		for (const IffSoldier &s : all) {
			ui::NametagSubject sub;
			sub.slot = s.slot;
			sub.team = s.team;
			sub.squad = s.squad;
			sub.leader = s.leader;
			sub.alive = s.alive;
			sim::commo::SpotKind kind;
			kind.active = s.spot.state == sim::spotting::SpotState::Active;
			kind.spotter_known = s.spot.spotter != sim::spotting::kNoSpotter;
			for (const IffSoldier &o : all) {
				if (o.slot == s.spot.spotter) {
					kind.spotter_team = o.team;
					kind.spotter_leads_squad = o.leader;
				}
			}
			if (s.spot.spotter == f.stats.slot) {
				kind.spotter_team = viewer.team;
			}
			sub.spotted_kind = sim::commo::spotted_kind(kind, viewer.team, no_3d);
			const Vector3 anchor = vec(s.feet) + Vector3(0.0f, s.eye_height + style_.vertical_offset, 0.0f);
			if (!anchor.is_finite()) {
				continue;
			}
			sub.in_front = !p_camera->is_position_behind(anchor);
			sub.distance_m = eye.distance_to(anchor);
			Vector2 screen;
			if (sub.in_front) {
				screen = p_camera->unproject_position(anchor);
				sub.crosshair_stage = (screen - centre).length() / std::max(1e-3f, canvas_scale_);
			}
			ui::NametagDecision dec = ui::decide_nametag(style_, viewer, sub);
			if (dec.needs_line_of_sight && world != nullptr && rays < kMaxLosRaysPerFrame) {
				const sim::Vec3 from{ eye.x, eye.y, eye.z };
				bool clear = false;
				// STAND-IN: the nametag sight test aims at 0.75 and 1.0 of the eye height, clear when either ray is.
				// Settle: a note on the nametag's line-of-sight test.
				for (const float h : { 0.75f, 1.0f }) {
					const sim::Vec3 to{ s.feet[0], s.feet[1] + s.eye_height * h, s.feet[2] };
					++rays;
					++stats_.los_rays;
					if (!world->ray_any(from, { to[0] - from[0], to[1] - from[1], to[2] - from[2] }, sim::query_mask::kProjectile)) {
						clear = true;
						break;
					}
				}
				stats_.los_blocked += clear ? 0u : 1u;
				sub.line_of_sight = clear;
				dec = ui::decide_nametag(style_, viewer, sub);
			}
			if (!dec.icon && !dec.name) {
				continue;
			}
			NativeTag t;
			t.slot = s.slot;
			t.relation = dec.relation;
			t.icon = dec.icon;
			t.name = dec.name;
			t.squad_leader = dec.squad_leader;
			t.scale = dec.scale;
			t.alpha = dec.alpha;
			t.distance_m = sub.distance_m;
			t.kit = s.kit;
			t.spotted_kind = sub.spotted_kind;
			if (dec.relation != ui::TagRelation::Enemy) {
				sim::commo::NeedParty mate;
				mate.max_health = me.max_health;
				// STAND-IN: a mate's health is known only as the low-health flag, so 0 or full stands in for the
				// health percent of notes R2-E2 D. Settle: the mate's health in the presentation frame.
				mate.health = s.spot.low_health ? 0.0f : mate.max_health;
				mate.low_ammo = s.spot.low_ammo;
				if (gunplay != nullptr && s.kit < host::kKitCount && s.team >= 1 && s.team <= host::kKitTeams) {
					mate.supplies = host::supplies_of(gunplay->kits.loadout(s.team, s.kit).defs, gunplay->gadgets);
				}
				mate.def = me.def;
				const int32_t standing = sim::commo::standing_need_icon(me, mate);
				t.need_icon = sim::commo::teammate_icon(order_icon_, s.slot, standing, now_s);
				stats_.need_icons += t.need_icon != sim::commo::kIconNone ? 1u : 0u;
			}
			stats_.spotted_icons += t.spotted_kind != 0 && t.icon ? 1u : 0u;
			t.anchor = screen + Vector2(style_.pixel_offset[0], style_.pixel_offset[1]) * canvas_scale_;
			t.text = s.name.empty() ? String("#") + String::num_int64(s.slot) : String::utf8(s.name.data(), int64_t(s.name.size()));
			stats_.friendly_icons += t.icon ? 1u : 0u;
			stats_.friendly_names += t.name && t.relation != ui::TagRelation::Enemy ? 1u : 0u;
			stats_.enemy_names += t.name && t.relation == ui::TagRelation::Enemy ? 1u : 0u;
			tags_.push_back(std::move(t));
		}
		// SOURCE: notes R2-E1 D (a spotted vehicle's kind 1..3 is shown to the spotter's team, Active only).
		// STAND-IN: the marker is placed on the hull at the nametag offset. Settle: how the movie draws kinds 1..3.
		for (const NativeMinimapVehicle &mv : minimap_vehicles_) {
			if (mv.hull.spotted_kind == 0 || mv.hull.side != host::MinimapVehicleSide::Enemy) {
				continue;
			}
			const Vector3 at = vec(mv.hull.position) + Vector3(0.0f, style_.vertical_offset, 0.0f);
			if (!at.is_finite()) {
				continue;
			}
			ui::NametagSubject sub;
			sub.team = viewer.team == 1 ? 2 : 1;
			sub.alive = true;
			sub.spotted_kind = mv.hull.spotted_kind;
			sub.in_front = !p_camera->is_position_behind(at);
			sub.distance_m = eye.distance_to(at);
			Vector2 screen;
			if (sub.in_front) {
				screen = p_camera->unproject_position(at);
				sub.crosshair_stage = (screen - centre).length() / std::max(1e-3f, canvas_scale_);
			}
			const ui::NametagDecision dec = ui::decide_nametag(style_, viewer, sub);
			if (!dec.icon) {
				continue;
			}
			NativeVehicleMarker marker;
			marker.spawner = mv.hull.spawner;
			marker.spotted_kind = mv.hull.spotted_kind;
			marker.anchor = screen + Vector2(style_.pixel_offset[0], style_.pixel_offset[1]) * canvas_scale_;
			marker.scale = dec.scale;
			marker.alpha = dec.alpha;
			marker.distance_m = sub.distance_m;
			vehicle_markers_.push_back(marker);
			++stats_.vehicle_markers;
		}
	}
	const uint64_t spent_ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t_frame).count());
	stats_.frame_ns += spent_ns;
	stats_.frame_max_ns = std::max(stats_.frame_max_ns, spent_ns);
	if (summary_at_s_ < 0.0) {
		summary_at_s_ = now_s + kNativeTagsSummaryEveryS;
	} else if (now_s >= summary_at_s_) {
		summary_at_s_ = now_s + kNativeTagsSummaryEveryS;
		log_summary();
	}
}

}
