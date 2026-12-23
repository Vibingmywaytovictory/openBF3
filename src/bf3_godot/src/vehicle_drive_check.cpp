#include "vehicle_drive_check.h"

#include "commo_frame.h"
#include "eor_flash.h"
#include "game_vehicles.h"
#include "level_session.h"
#include "native_hud.h"
#include "native_tags.h"
#include "ui_screen_records.h"
#include "vehicle_hud_screens.h"
#include "viewmodel.h"

#include "bf3/core/util/format.h"
#include "bf3/host/client_session.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/vehicles/vehicle_armament.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace bf3::godot_side {

using namespace godot;
using bf3::core::fmt;

namespace {

constexpr double kScreenTimeout = 60.0;
constexpr double kDeployTimeout = 30.0;
constexpr double kDeployPressEvery = 2.0;
constexpr double kPickTimeout = 60.0;
constexpr double kPickSettle = 3.0;
constexpr float kParkedLookMetres = 7.0f;
constexpr double kWalkTimeout = 5.0;
constexpr double kKeyHold = 0.3;
constexpr double kPromptSettle = 0.5;
constexpr double kSeatTimeout = 3.0;
constexpr double kSettle = 1.0;
constexpr double kThrottle = 1.5;
constexpr double kBrakeTimeout = 6.0;
constexpr float kDriveMetres = 4.0f;
constexpr float kOffLine = 1.5f;
constexpr const char *kJeep = "vehicles/growleritv/growleritv";
constexpr const char *kTank = "vehicles/m1a2/m1abrams";
constexpr uint16_t kTankSpawner = 11;
constexpr const char *kIfv = "vehicles/bmp2/bmp2";
constexpr double kGunHold = 1.0;
constexpr double kZoomSettle = 0.5;
constexpr double kTankThrottle = 3.0;
constexpr double kTankSteer = 2.0;
constexpr float kTankTurnDegrees = 10.0f;
constexpr double kTurretSettle = 2.0;
constexpr float kTurretTurn = 1.0f;
constexpr float kTurretYawTolerance = 0.05f;
constexpr float kCameraRideTolerance = 0.05f;
constexpr double kFireHold = 0.5;
constexpr double kSwitchTimeout = 4.0;
constexpr double kSwitchHold = 1.0;
constexpr double kBoostSettle = 0.5;

// WHY: Use enters only a vehicle the soldier faces with a seat in reach (notes R10-E-entry C2, C4), and a teleport
// leaves the client's view where it was, so the check turns the view to the hull before it presses Use.
void face_hull(InputMapper &r_mapper, const host::PresentationFrame &p_frame, const host::PresentedVehicle &p_vehicle,
		const godot::Camera3D *p_camera) {
	const sim::Vec3 &own = p_frame.own_curr.position;
	const float eye = p_camera != nullptr ? float(p_camera->get_global_position().y) : own[1];
	r_mapper.script_face({ own[0], eye, own[2] }, p_vehicle.com_position);
}

float heading(const std::array<float, 4> &p_q) {
	return std::atan2(2.0f * (p_q[0] * p_q[2] + p_q[3] * p_q[1]), 1.0f - 2.0f * (p_q[0] * p_q[0] + p_q[1] * p_q[1]));
}

float speed(const sim::Vec3 &p_v) {
	return std::sqrt(p_v[0] * p_v[0] + p_v[1] * p_v[1] + p_v[2] * p_v[2]);
}

const host::PresentedVehicle *presented(const host::PresentationFrame &p_frame, uint16_t p_spawner) {
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		if (p_frame.vehicles[i].spawner == p_spawner) {
			return &p_frame.vehicles[i];
		}
	}
	return nullptr;
}

const host::PresentedVehicle *parked(const host::PresentationFrame &p_frame, const host::LevelVehicles &p_lv,
		const char *p_blueprint, std::optional<uint16_t> p_spawner = std::nullopt) {
	const host::PresentedVehicle *best = nullptr;
	for (size_t i = 0; i < p_frame.vehicle_count && i < p_frame.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = p_frame.vehicles[i];
		if (v.spawner >= p_lv.spawners.size() || p_lv.kinds[p_lv.spawners[v.spawner].kind].blueprint != p_blueprint ||
				(p_spawner && v.spawner != *p_spawner)) {
			continue;
		}
		if (sim::vehicles::hull_up_y(v.rotation) > 0.98f && speed(v.linear_velocity) < 0.05f &&
				(best == nullptr || v.spawner < best->spawner)) {
			best = &v;
		}
	}
	return best;
}

const core::gameplay::VehicleCameraDef *first_person_camera(const host::LevelVehicleKind &p_kind, uint8_t p_seat) {
	if (p_seat >= p_kind.seat_defs.size()) {
		return nullptr;
	}
	for (const core::gameplay::VehicleCameraDef &c : p_kind.seat_defs[p_seat].cameras) {
		if (c.first_person) {
			return &c;
		}
	}
	return nullptr;
}

float first_person_fov(const host::LevelVehicleKind &p_kind, uint8_t p_seat) {
	const core::gameplay::VehicleCameraDef *c = first_person_camera(p_kind, p_seat);
	return c != nullptr ? c->field_of_view : 0.0f;
}

bool fades(const host::LevelVehicleKind &p_kind, uint8_t p_seat) {
	const core::gameplay::VehicleCameraDef *c = first_person_camera(p_kind, p_seat);
	return c != nullptr && c->zoom_fade_to_black;
}

std::optional<float> first_person_zoom(const host::LevelVehicleKind &p_kind, uint8_t p_seat) {
	const core::gameplay::VehicleCameraDef *c = first_person_camera(p_kind, p_seat);
	return c != nullptr ? c->zoom_field_of_view : std::nullopt;
}
}

std::optional<std::string> VehicleDriveRun::enter_prompt(const VehicleDriveInputs &p_in) const {
	if (p_in.hud == nullptr || frame_ == nullptr || frame_->own_enter_target != std::optional<uint16_t>(spawner_)) {
		return std::nullopt;
	}
	const std::string tag = "instance1.InteractionManager_01.tag" + std::to_string(kInteractionTagId + spawner_);
	for (size_t view = 0; view < kNativeHudViews; ++view) {
		const std::optional<NativeHudClipState> root = p_in.hud->clip_state(view, tag);
		if (!root || !root->visible) {
			continue;
		}
		const auto text = [&](const char *p_path) {
			const std::optional<NativeHudClipState> s = p_in.hud->clip_state(view, tag + p_path);
			return s ? s->text : std::string();
		};
		const auto shown = [&](const char *p_path) {
			const std::optional<NativeHudClipState> s = p_in.hud->clip_state(view, tag + p_path);
			return s && s->visible;
		};
		const std::string left = text(".leftTxt.txt.txt"), key = text(".button.icon.label");
		const std::string right = text(".rightTxt.txt.txt");
		if (left.empty() || left.starts_with("ID_") || key.empty() || !shown(".button") ||
				!right.starts_with("TO ENTER")) {
			return std::nullopt;
		}
		const std::optional<NativeHudClipState> middle = p_in.hud->clip_state(view, tag + ".middleTxt");
		return fmt("server enter target spawner %u; tag at (%.0f, %.0f): left '%s', button '%s', right '%s', middle "
				   "'%s' on frame %u",
				unsigned(spawner_), double(root->x), double(root->y), left.c_str(), key.c_str(),
				text(".rightTxt.txt.txt").c_str(), text(".middleTxt.txt.txt").c_str(), middle ? middle->frame : 0u);
	}
	return std::nullopt;
}

void VehicleDriveRun::hud_row(const VehicleDriveInputs &p_in, uint8_t p_seat) {
	if (p_in.hud == nullptr) {
		row("hud", false, "no native HUD");
		return;
	}
	const core::ui::HudVehicle &v = p_in.hud->model().vehicle;
	const auto shown = [&](const char *p_widget) {
		const std::optional<NativeHudClipState> s = p_in.hud->clip_state(0, std::string("instance1.") + p_widget);
		return s && s->visible;
	};
	const core::ui::HudPassenger *own =
			p_seat < v.passenger_list.count ? &v.passenger_list.passengers[p_seat] : nullptr;
	const bool vehicle_health = shown("VehicleHealth_01"), passengers = shown("PassangerList_01");
	const bool health = shown("Health_01"), ammo = shown("Ammo_01");
	row("hud",
			v.in_vehicle && v.health == 100.0f && !v.damage_state_disabled && own != nullptr && own->is_player &&
					own->seat == core::ui::HudPassengerSeat::Driver && vehicle_health && passengers && !health && !ammo,
			fmt("vehicle health %.0f %%, %u passenger rows, own row %s; VehicleHealth %s, PassangerList %s, Health %s, "
				"Ammo %s",
					double(v.health), unsigned(v.passenger_list.count),
					own != nullptr && own->is_player ? "bold" : "missing", vehicle_health ? "shown" : "hidden",
					passengers ? "shown" : "hidden", health ? "shown" : "hidden", ammo ? "shown" : "hidden"));
}

void VehicleDriveRun::vehicle_screen_row(
		const VehicleDriveInputs &p_in, const std::string &p_name, std::string_view p_expected) {
	if (p_in.screens == nullptr) {
		row(p_name + "_hud", false, "no native screens");
		return;
	}
	std::string shown;
	bool expected_shown = false;
	bool other_shown = false;
	for (const std::string_view partition : kVehicleHudDrawnPartitions) {
		const std::optional<UiScreenRecord> r = p_in.screens->screen_record(partition);
		if (!r || !r->visible) {
			continue;
		}
		shown += (shown.empty() ? "" : ", ") + std::string(partition.substr(partition.rfind('/') + 1));
		if (!p_expected.empty() && partition.ends_with(p_expected)) {
			expected_shown = true;
		} else {
			other_shown = true;
		}
	}
	row(p_name + "_hud", (p_expected.empty() || expected_shown) && !other_shown,
			fmt("vehicle HUD screens shown: %s; the seat camera's prefab picks %s",
					shown.empty() ? "none" : shown.c_str(),
					p_expected.empty() ? "none" : std::string(p_expected).c_str()));
}

void VehicleDriveRun::sample_seat_weapon(const VehicleDriveInputs &p_in, const host::PresentationFrame &p_frame) {
	if (p_in.hud == nullptr) {
		return;
	}
	const core::ui::HudVehicle &v = p_in.hud->model().vehicle;
	if (!v.seat_weapon) {
		return;
	}
	++seat_weapon_frames_;
	seat_weapon_heat_peak_ = std::max(seat_weapon_heat_peak_, v.seat_weapon_heat);
	seat_weapon_reloaded_ = seat_weapon_reloaded_ || v.seat_weapon_reloading;
	seat_weapon_ammo_min_ = std::min(seat_weapon_ammo_min_, v.seat_weapon_ammo);
	seat_weapon_ammo_max_ = std::max(seat_weapon_ammo_max_, v.seat_weapon_ammo);
	if (p_frame.own_seat_weapon) {
		const net::OwnSeatWeapon &w = *p_frame.own_seat_weapon;
		wire_heat_peak_ = std::max(wire_heat_peak_, net::seat_weapon_heat_of(w.heat));
		wire_ammo_min_ = std::min(wire_ammo_min_, int32_t(w.magazine));
	}
}

void VehicleDriveRun::seat_weapon_row(
		const std::string &p_name, float p_heat_per_bullet, bool p_one_per_reload, bool p_magazine) {
	const bool heats = p_heat_per_bullet > 0.0f;
	const bool fed = seat_weapon_frames_ > 0 && seat_weapon_heat_peak_ == wire_heat_peak_ &&
			seat_weapon_ammo_min_ == wire_ammo_min_;
	const bool shown = (!heats || seat_weapon_heat_peak_ > 0.0f) && (!p_one_per_reload || seat_weapon_reloaded_) &&
			(!p_magazine || seat_weapon_ammo_min_ < seat_weapon_ammo_max_);
	row(p_name + "_weapon_hud", fed && shown,
			fmt("%u frames of the HUD's seat weapon: heat peak %.3f (the snapshots' %.3f, HeatPerBullet %.4f), "
				"reloading %s, magazine %d..%d (the snapshots' least %d)",
					seat_weapon_frames_, double(seat_weapon_heat_peak_), double(wire_heat_peak_),
					double(p_heat_per_bullet), seat_weapon_reloaded_ ? "seen" : "not seen", seat_weapon_ammo_min_,
					seat_weapon_ammo_max_, wire_ammo_min_));
}

void VehicleDriveRun::turret_rows(Bf3LevelSession &r_session, const VehicleDriveInputs &p_in) {
	const host::LevelVehicles &lv = *p_in.vehicles->level();
	const host::LevelVehicleKind &kind = lv.kinds[lv.spawners[spawner_].kind];
	int ring = -1;
	for (size_t i = 0; kind.armament != nullptr && i < kind.armament->turrets.size() && ring < 0; ++i) {
		const sim::vehicles::ArmamentTurret &t = kind.armament->turrets[i];
		ring = t.parent < 0 && t.seat == 0 && t.aim == sim::vehicles::TurretAimAxis::Yaw ? int(i) : -1;
	}
	const std::optional<GameVehicleView> view = p_in.vehicles->view(spawner_);
	const host::PresentedVehicle *v = presented(r_session.frame(), spawner_);
	const GameVehicleTurretPart *part = nullptr;
	for (size_t i = 0; view && i < view->turret_parts.size(); ++i) {
		part = part == nullptr && view->turret_parts[i].turret == ring ? &view->turret_parts[i] : part;
	}
	if (ring < 0 || v == nullptr || !view || part == nullptr || p_in.camera == nullptr) {
		row("turret_turn", false,
				fmt("ring turret %d, presented %s, view %s, ring part %s", ring, v != nullptr ? "yes" : "no",
						view ? "yes" : "no", part != nullptr ? "yes" : "no"));
		return;
	}
	const Vector3 forward = (part->drawn.basis * part->rest.basis.inverse()).xform(Vector3(0, 0, 1));
	const float drawn_yaw = std::atan2(forward.x, forward.z);
	const float ghost = size_t(ring) < v->turret_count ? v->turret_angle[size_t(ring)] : 0.0f;
	row("turret_turn",
			std::fabs(std::remainder(drawn_yaw - turn_, sim::kTwoPi)) < kTurretYawTolerance &&
					std::fabs(std::remainder(ghost - turn_, sim::kTwoPi)) < kTurretYawTolerance,
			fmt("look %.3f rad off the hull's heading: the ring turret %d's drawn mesh turned %.3f rad, its "
				"received angle %.3f rad, %zu turret parts drawn",
					double(turn_), ring, double(drawn_yaw), double(ghost), view->turret_parts.size()));
	const core::gameplay::VehicleCameraDef *camera = first_person_camera(kind, 0);
	if (camera == nullptr) {
		row("turret_camera", false, "no first-person camera on seat 0");
		return;
	}
	const core::Vec3 &at = camera->transform.trans;
	const Vector3 local = view->body.affine_inverse().xform(p_in.camera->get_global_transform().origin);
	const Vector3 on_part = part->drawn.affine_inverse().xform(local);
	const Vector3 at_rest = part->rest.affine_inverse().xform(Vector3(at[0], at[1], at[2]));
	row("turret_camera",
			on_part.distance_to(at_rest) < kCameraRideTolerance &&
					local.distance_to(Vector3(at[0], at[1], at[2])) > kCameraRideTolerance,
			fmt("the first-person camera sits %.3f m from its rest place on the drawn ring and %.3f m from its rest "
				"place on the hull",
					double(on_part.distance_to(at_rest)), double(local.distance_to(Vector3(at[0], at[1], at[2])))));
}

void VehicleDriveRun::track_fade(const VehicleDriveInputs &p_in) {
	if (shown_black_ > 0.0f) {
		const float drawn = p_in.flash != nullptr ? p_in.flash->stats().last_black : 0.0f;
		++fade_frames_;
		fade_misses_ += std::fabs(drawn - shown_black_) < 1e-4f ? 0u : 1u;
	}
	shown_black_ = p_in.vehicle_black;
}

bool VehicleDriveRun::after_exit(InputMapper &r_mapper, const VehicleDriveInputs &p_in) {
	const host::PresentationFrame &f = *frame_;
	const net::WeaponsWire &w = f.own_weapons_curr;
	switch (phase_) {
		case Phase::ExitFire:
			if (t_ < kSettle || !f.own_weapons_valid || !r_mapper.weapons_allowed()) {
				if (t_ > kScreenTimeout) {
					(void)fail("exit_fire", "no live infantry weapon after leaving the Growler");
					return true;
				}
				return false;
			}
			exit_magazine_ = w.slots[0].magazine;
			exit_shots_ = own_shots_;
			r_mapper.script_hold(InputMapper::WeaponAction::Fire, true);
			enter(Phase::ExitFired);
			return false;
		case Phase::ExitFired: {
			if (t_ < kFireHold) {
				return false;
			}
			r_mapper.script_hold(InputMapper::WeaponAction::Fire, false);
			if (t_ < kFireHold + kSettle) {
				return false;
			}
			const uint64_t fired = own_shots_ - exit_shots_;
			row("exit_fire",
					w.active == 0 && fired >= 2u && w.slots[0].mode == spawn_mode_ &&
							w.slots[0].magazine == exit_magazine_ - int32_t(fired),
					fmt("the primary held %.1f s after leaving the Growler fired %llu shots in mode %u (%u before "
						"the ride), magazine %d -> %d %.1f s after the release",
							kFireHold, (unsigned long long)fired, unsigned(w.slots[0].mode), unsigned(spawn_mode_),
							int(exit_magazine_), int(w.slots[0].magazine), kSettle));
			shoot(p_in, "exit_fire");
			visits_ = { 1 };
			for (const uint8_t s : { uint8_t(2), uint8_t(4), uint8_t(5) }) {
				if (w.slots[s].def != sim::weapons::kNoWeapon) {
					visits_.push_back(s);
				}
			}
			visits_.push_back(0);
			visit_ = 0;
			held_for_ = 0.0;
			last_t_ = 0.0;
			r_mapper.script_select(visits_[0]);
			enter(Phase::ExitSwitch);
			return false;
		}
		case Phase::ExitSwitch: {
			const uint8_t want = visits_[visit_];
			held_for_ = w.active == want && w.pending == 0xFF ? held_for_ + (t_ - last_t_) : 0.0;
			last_t_ = t_;
			if (held_for_ < kSwitchHold) {
				if (t_ > kSwitchTimeout) {
					row("exit_switch", false,
							fmt("after leaving the Growler slot %u was selected; %.1f s later slot %u is in hand",
									unsigned(want), t_, unsigned(w.active)));
					r_mapper.script_select(0xFF);
					return true;
				}
				return false;
			}
			if (++visit_ < visits_.size()) {
				held_for_ = 0.0;
				r_mapper.script_select(visits_[visit_]);
				enter(Phase::ExitSwitch);
				last_t_ = 0.0;
				return false;
			}
			std::string order;
			for (const uint8_t s : visits_) {
				order += (order.empty() ? "" : ", ") + std::to_string(unsigned(s));
			}
			row("exit_switch", true,
					fmt("after leaving the Growler slots %s each came to hand and stayed %.1f s", order.c_str(),
							kSwitchHold));
			r_mapper.script_select(0xFF);
			return true;
		}
		default:
			return true;
	}
}

bool VehicleDriveRun::guns(Bf3LevelSession &r_session, const VehicleDriveInputs &p_in) {
	const host::PresentationFrame &f = r_session.frame();
	InputMapper &mapper = r_session.mapper();
	const host::LevelVehicles &lv = *p_in.vehicles->level();
	const std::optional<OwnVehicleSeat> seat = p_in.vehicles->own_seat();
	const char *name = ifv_ ? "ifv" : "tank";
	switch (phase_) {
		case Phase::GunPick: {
			const host::PresentedVehicle *best = parked(f, lv, kIfv);
			if (best == nullptr || t_ < kPickSettle) {
				return t_ > kPickTimeout ? fail("ifv_pick", fmt("no parked upright BMP-2 after %.0f s", kPickTimeout))
										 : false;
			}
			host::ClientSession *client = r_session.client();
			if (client == nullptr) {
				return fail("ifv_pick", "no client session");
			}
			spawner_ = best->spawner;
			const float reach = 0.6f * lv.kinds[lv.spawners[spawner_].kind].entry_radius;
			const std::optional<GameVehicleView> view = p_in.vehicles->view(spawner_);
			const Vector3 side = view ? view->body.basis.get_column(0) : Vector3(1, 0, 0);
			const float n = std::max(1e-3f, std::sqrt(side.x * side.x + side.z * side.z));
			net::DebugRequest q;
			q.kind = net::DebugKind::Teleport;
			q.id = ++request_id_;
			q.position = { best->com_position[0] + reach * side.x / n, best->com_position[1] + 0.5f,
				best->com_position[2] + reach * side.z / n };
			q.yaw = sim::quantize_yaw(-0.5f * sim::kPi);
			client->send_debug(q);
			row("ifv_pick", true,
					fmt("BMP-2 of spawner %u at (%.1f, %.1f, %.1f)", unsigned(spawner_), double(best->com_position[0]),
							double(best->com_position[1]), double(best->com_position[2])));
			enter(Phase::GunWalk);
			return false;
		}
		case Phase::GunWalk: {
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (v == nullptr) {
				return fail("ifv_walk", "the BMP-2 went away");
			}
			face_hull(mapper, f, *v, p_in.camera);
			const float dx = f.own_curr.position[0] - v->com_position[0],
						dz = f.own_curr.position[2] - v->com_position[2];
			const float reach = lv.kinds[lv.spawners[spawner_].kind].entry_radius;
			if (std::sqrt(dx * dx + dz * dz) > reach || t_ < 0.5) {
				return t_ > kWalkTimeout
						? fail("ifv_walk",
								  fmt("not within %.2f m of the BMP-2 after %.0f s", double(reach), kWalkTimeout))
						: false;
			}
			mapper.script_hold(InputMapper::VehicleAction::Use, true);
			enter(Phase::GunEnter);
			return false;
		}
		case Phase::GunEnter:
			if (t_ >= kKeyHold) {
				mapper.script_hold(InputMapper::VehicleAction::Use, false);
			}
			if (!seat || seat->spawner != spawner_ || t_ < kSettle) {
				return t_ > kSeatTimeout ? fail("ifv_enter", "the use key did not seat the soldier in the BMP-2")
										 : false;
			}
			mapper.script_hold(InputMapper::VehicleAction::Use, false);
			row("ifv_enter", seat->seat == 0,
					fmt("seat %u of spawner %u", unsigned(seat->seat), unsigned(seat->spawner)));
			gun_seat_ = 0;
			if (boost_) {
				mapper.script_hold(InputMapper::VehicleAction::Throttle, true);
				hold_boost(mapper, true);
				enter(Phase::GunBoost);
				return false;
			}
			enter(Phase::GunFire);
			return false;
		case Phase::GunBoost: {
			sample_boost(f);
			if (t_ < kThrottle) {
				return false;
			}
			mapper.script_hold(InputMapper::VehicleAction::Throttle, false);
			boost_row(p_in, f, std::string(name) + "_boost");
			hold_boost(mapper, false);
			enter(Phase::GunFire);
			return false;
		}
		case Phase::GunFire:
			if (!seat || seat->spawner != spawner_ || seat->seat != gun_seat_) {
				return t_ > kSeatTimeout
						? fail(std::string(name) + "_fire",
								  fmt("not in seat %u of spawner %u", unsigned(gun_seat_ + 1u), unsigned(spawner_)))
						: false;
			}
			gun_before_ = f.stats.vehicle_shots;
			sounds_before_ = p_in.weapon_sounds;
			seat_weapon_frames_ = 0;
			seat_weapon_heat_peak_ = 0.0f;
			seat_weapon_reloaded_ = false;
			seat_weapon_ammo_min_ = INT32_MAX;
			seat_weapon_ammo_max_ = -1;
			wire_heat_peak_ = 0.0f;
			wire_ammo_min_ = INT32_MAX;
			sample_seat_weapon(p_in, f);
			mapper.script_hold(InputMapper::WeaponAction::Fire, true);
			enter(Phase::GunFired);
			return false;
		case Phase::GunFired: {
			sample_seat_weapon(p_in, f);
			if (t_ < kGunHold) {
				return false;
			}
			mapper.script_hold(InputMapper::WeaponAction::Fire, false);
			if (t_ < kGunHold + kSettle) {
				return false;
			}
			const host::LevelVehicleKind &kind = lv.kinds[lv.spawners[spawner_].kind];
			const core::gameplay::WeaponDef *def = nullptr;
			std::string firing;
			for (size_t w = 0; kind.armament != nullptr && w < kind.armament->weapons.size() &&
					w < kind.weapon_defs.size() && def == nullptr;
					++w) {
				const sim::vehicles::ArmamentWeapon &a = kind.armament->weapons[w];
				if (a.seat == int8_t(gun_seat_) && sim::vehicles::weapon_in_stance(a, 0) &&
						kind.weapon_defs[w] < lv.weapons.size()) {
					def = &lv.weapons[kind.weapon_defs[w]];
					firing = a.firing;
				}
			}
			const uint64_t fired = f.stats.vehicle_shots - gun_before_;
			const uint64_t routed = p_in.weapon_sounds.shots - sounds_before_.shots;
			const uint64_t made = p_in.weapon_sounds.instances - sounds_before_.instances;
			const uint64_t fires = p_in.weapon_sounds.fires - sounds_before_.fires;
			const uint64_t heard = p_in.weapon_sounds.shot_fired - sounds_before_.shot_fired;
			const bool automatic = def != nullptr && def->fire.logic == core::gameplay::FireLogic::Automatic;
			const bool one_per_reload =
					def != nullptr && def->fire.magazine_capacity == 1 && def->fire.reload_time > float(kGunHold);
			const bool rule =
					def != nullptr && (automatic ? fired >= 2u : (one_per_reload ? fired == 1u : fired >= 1u));
			const std::string row_name = std::string(name) + (gun_seat_ == 0 ? "_main_gun" : "_gunner");
			row(row_name,
					seat.has_value() && seat->seat == gun_seat_ && rule && p_in.audio && routed == fired &&
							fires > 0u && heard == fired,
					fmt("seat %u's fire key held %.1f s presented %llu vehicle shots; the weapon sound objects got "
						"%llu, "
						"made %llu instances and posted Fire %llu and ShotFired %llu times (audio %s); the seat's "
						"weapon %s: logic %d, %.0f rounds/min, magazine %d, reload %.2f s",
							unsigned(gun_seat_ + 1u), kGunHold, (unsigned long long)fired, (unsigned long long)routed,
							(unsigned long long)made, (unsigned long long)fires, (unsigned long long)heard,
							p_in.audio ? "on" : "off", def != nullptr ? firing.c_str() : "none",
							def != nullptr ? int(def->fire.logic) : -1,
							def != nullptr ? double(def->fire.rate_of_fire) : 0.0,
							def != nullptr ? int(def->fire.magazine_capacity) : 0,
							def != nullptr ? double(def->fire.reload_time) : 0.0));
			const core::gameplay::VehicleCameraDef *camera = gun_seat_ < kind.seat_defs.size()
					? host::vehicle_seat_camera(kind.seat_defs[gun_seat_], p_in.camera_counter)
					: nullptr;
			const bool first_person = camera != nullptr && camera->first_person;
			vehicle_screen_row(p_in, row_name,
					gun_seat_ == 0 ? (first_person ? "/defaulttankscreen" : "/tank3pcrosshair")
								   : (first_person ? "/defaulttankgunnerscreen" : ""));
			seat_weapon_row(row_name, def != nullptr ? def->fire.heat_per_bullet : 0.0f, one_per_reload,
					def != nullptr && def->fire.magazine_capacity > 0);
			shoot(p_in, (row_name + "_3p").c_str());
			if (gun_seat_ != 0) {
				if (commander_) {
					camera_presses_ = 0;
					enter(Phase::CommanderView);
					return false;
				}
				phase_ = Phase::Done;
				return true;
			}
			mapper.script_hold(InputMapper::VehicleAction::Seat2, true);
			enter(Phase::GunSeat);
			return false;
		}
		case Phase::GunSeat:
			if (t_ >= kKeyHold) {
				mapper.script_hold(InputMapper::VehicleAction::Seat2, false);
			}
			if (!seat || seat->seat != 1) {
				return t_ > kSeatTimeout
						? fail(std::string(name) + "_gunner", "the second seat key did not move him to the gunner seat")
						: false;
			}
			mapper.script_hold(InputMapper::VehicleAction::Seat2, false);
			if (t_ < kSettle) {
				return false;
			}
			gun_seat_ = 1;
			enter(Phase::GunFire);
			return false;
		default:
			return true;
	}
}

std::vector<bool> VehicleDriveRun::citv_parts_shown(const VehicleDriveInputs &p_in) const {
	const host::LevelVehicles &lv = *p_in.vehicles->level();
	const host::LevelVehicleKind &kind = lv.kinds[lv.spawners[spawner_].kind];
	const size_t turrets = kind.armament != nullptr ? kind.armament->turrets.size() : 0;
	std::vector<bool> citv(turrets, false);
	for (const core::gameplay::VehicleCameraTurretSwitch &s : kind.camera_turret_switches) {
		if (s.turret >= 0 && size_t(s.turret) < turrets) {
			citv[size_t(s.turret)] = true;
		}
	}
	for (size_t t = 0; t < turrets; ++t) {
		for (int up = kind.armament->turrets[t].parent; up >= 0 && size_t(up) < turrets && !citv[t];
				up = kind.armament->turrets[size_t(up)].parent) {
			citv[t] = citv[size_t(up)];
		}
	}
	std::vector<bool> out;
	const std::optional<GameVehicleView> view = p_in.vehicles->view(spawner_);
	for (size_t i = 0; view && i < view->turret_parts.size(); ++i) {
		const int t = view->turret_parts[i].turret;
		if (t >= 0 && size_t(t) < turrets && citv[size_t(t)]) {
			out.push_back(view->turret_parts[i].visible);
		}
	}
	return out;
}

bool VehicleDriveRun::commander(Bf3LevelSession &r_session, const VehicleDriveInputs &p_in) {
	const host::PresentationFrame &f = r_session.frame();
	InputMapper &mapper = r_session.mapper();
	const host::LevelVehicles &lv = *p_in.vehicles->level();
	const host::LevelVehicleKind &kind = lv.kinds[lv.spawners[spawner_].kind];
	const std::optional<OwnVehicleSeat> seat = p_in.vehicles->own_seat();
	const auto count = [](const std::vector<bool> &p_shown, bool p_value) {
		return size_t(std::count(p_shown.begin(), p_shown.end(), p_value));
	};
	switch (phase_) {
		case Phase::CommanderView: {
			if (kind.seat_defs.size() < 3 || kind.camera_turret_switches.empty()) {
				return fail("commander_citv_hidden",
						fmt("the M1A2 loaded %zu seats and %zu camera turret switches; the unlock list grants no "
							"seat 3",
								kind.seat_defs.size(), kind.camera_turret_switches.size()));
			}
			if (!seat || seat->seat != 1) {
				return fail("commander_citv_hidden", "not in the gunner seat");
			}
			const core::gameplay::VehicleCameraDef *camera =
					host::vehicle_seat_camera(kind.seat_defs[1], p_in.camera_counter);
			const int hider = kind.camera_turret_switches.front().camera;
			if (camera == nullptr || camera->hud_camera != hider) {
				if (camera_presses_ >= kind.seat_defs[1].cameras.size()) {
					return fail("commander_citv_hidden", "no gunner camera is the one the CITV switch names");
				}
				if (t_ >= kSettle * double(camera_presses_)) {
					mapper.script_press(InputMapper::VehicleAction::Camera);
					++camera_presses_;
				}
				return false;
			}
			if (t_ < kSettle * double(camera_presses_ + 1u)) {
				return false;
			}
			const std::vector<bool> shown = citv_parts_shown(p_in);
			row("commander_citv_hidden", !shown.empty() && count(shown, true) == 0,
					fmt("gunner camera %d (first person %s) active: %zu of %zu CITV turret parts drawn",
							camera->hud_camera, camera->first_person ? "yes" : "no", count(shown, true), shown.size()));
			shoot(p_in, "commander_gunner_1p");
			mapper.script_hold(InputMapper::VehicleAction::Seat3, true);
			enter(Phase::CommanderSeat);
			return false;
		}
		case Phase::CommanderSeat: {
			if (t_ >= kKeyHold) {
				mapper.script_hold(InputMapper::VehicleAction::Seat3, false);
			}
			if (!seat || seat->seat != 2) {
				return t_ > kSeatTimeout ? fail("commander_seat", "the third seat key did not move him to seat 3")
										 : false;
			}
			if (t_ < kSettle + kZoomSettle) {
				return false;
			}
			const core::gameplay::VehicleCameraDef *camera =
					host::vehicle_seat_camera(kind.seat_defs[2], p_in.camera_counter);
			const float fov = float(p_in.camera->get_fov());
			float off_turret = -1.0f;
			if (camera != nullptr && camera->turret >= 0 && size_t(camera->turret) < seat->turrets.size()) {
				const core::Vec3 &at = camera->transform.trans;
				const Vector3 placed =
						seat->body.xform(seat->turrets[size_t(camera->turret)].xform(Vector3(at[0], at[1], at[2])));
				off_turret = float(placed.distance_to(p_in.camera->get_global_position()));
			}
			row("commander_seat",
					camera != nullptr && camera->first_person && off_turret >= 0.0f &&
							off_turret < kCameraRideTolerance && std::fabs(fov - camera->field_of_view) < 0.01f,
					fmt("seat %u of spawner %u; its camera %d first person %s on turret %d, the view %.3f m from its "
						"place on the drawn turret, FOV %.2f deg, the camera's FieldOfView %.1f deg (RegularView "
						"%.1f)",
							unsigned(seat->seat + 1u), unsigned(spawner_), camera != nullptr ? camera->hud_camera : -1,
							camera != nullptr && camera->first_person ? "yes" : "no",
							camera != nullptr ? camera->turret : -1, double(off_turret), double(fov),
							camera != nullptr ? double(camera->field_of_view) : 0.0,
							camera != nullptr ? double(camera->regular_field_of_view) : 0.0));
			vehicle_screen_row(p_in, "commander", "/soflamscreen");
			const std::vector<bool> shown = citv_parts_shown(p_in);
			row("commander_citv_shown", !shown.empty() && count(shown, false) == 0,
					fmt("CITV camera active: %zu of %zu CITV turret parts drawn", count(shown, true), shown.size()));
			const bool seat_spotter = p_in.commo != nullptr && p_in.commo->seat_spotter;
			row("commander_spotter",
					seat_spotter && p_in.commo->spotter_distance == 1200.0f && p_in.commo->spotter_fov_deg == 5.0f,
					fmt("the spotter in use: %s, SpottingDistance %.0f m, SpottingFov %.1f deg",
							seat_spotter ? "the seat's" : "the soldier's",
							p_in.commo != nullptr ? double(p_in.commo->spotter_distance) : 0.0,
							p_in.commo != nullptr ? double(p_in.commo->spotter_fov_deg) : 0.0));
			shoot(p_in, "commander_soflam");
			int citv = -1;
			for (size_t i = 0; kind.armament != nullptr && i < kind.armament->turrets.size() && citv < 0; ++i) {
				const sim::vehicles::ArmamentTurret &t = kind.armament->turrets[i];
				citv = t.seat == 2 && t.aim == sim::vehicles::TurretAimAxis::Yaw ? int(i) : -1;
			}
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (citv < 0 || v == nullptr || size_t(citv) >= v->turret_count) {
				return fail(
						"commander_turn", fmt("CITV yaw turret %d, presented %s", citv, v != nullptr ? "yes" : "no"));
			}
			citv_turret_ = uint8_t(citv);
			citv_yaw_ = v->turret_angle[size_t(citv)];
			turn_ += kTurretTurn;
			mapper.script_view(seat->heading + turn_, 0.0f);
			enter(Phase::CommanderTurn);
			return false;
		}
		case Phase::CommanderTurn: {
			if (!seat) {
				return fail("commander_turn", "not seated");
			}
			mapper.script_view(seat->heading + turn_, 0.0f);
			if (t_ < kTurretSettle) {
				return false;
			}
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (v == nullptr) {
				return fail("commander_turn", "the M1A2 went away");
			}
			const float turned = std::remainder(v->turret_angle[citv_turret_] - citv_yaw_, sim::kTwoPi);
			std::string angles;
			for (size_t t = 0; t < v->turret_count && t < v->turret_angle.size(); ++t) {
				angles += fmt(" %.3f", double(v->turret_angle[t]));
			}
			row("commander_turn", seat->seat == 2 && std::fabs(turned - kTurretTurn) < kTurretYawTolerance,
					fmt("the view turned on to %.3f rad off the hull: the CITV yaw turret %u's received angle moved "
						"%.3f rad; received angles%s",
							double(turn_), unsigned(citv_turret_), double(turned), angles.c_str()));
			shoot(p_in, "commander_turn");
			mapper.release_all();
			phase_ = Phase::Done;
			return true;
		}
		default:
			return true;
	}
}

void VehicleDriveRun::row(const std::string &p_name, bool p_pass, const std::string &p_detail) {
	++rows_;
	failures_ += p_pass ? 0 : 1;
	UtilityFunctions::print(
			String::utf8(("VEHICLE DRIVE ROW " + p_name + " " + (p_pass ? "PASS" : "FAIL") + " " + p_detail).c_str()));
}

void VehicleDriveRun::enter(Phase p_phase) {
	phase_ = p_phase;
	t_ = 0.0;
	next_press_ = 0.0;
}

bool VehicleDriveRun::fail(const std::string &p_name, const std::string &p_detail) {
	row(p_name, false, p_detail);
	phase_ = Phase::Done;
	return true;
}

const char *VehicleDriveRun::jeep() const {
	return jeep_.empty() ? kJeep : jeep_.c_str();
}

void VehicleDriveRun::hold_boost(InputMapper &r_mapper, bool p_held) {
	if (boost_) {
		r_mapper.script_hold(InputMapper::VehicleAction::Boost, p_held);
		boost_frames_ = boost_seen_ = 0;
	}
}

void VehicleDriveRun::sample_boost(const host::PresentationFrame &p_frame) {
	if (!boost_ || t_ < kBoostSettle) {
		return;
	}
	const host::PresentedVehicle *v = presented(p_frame, spawner_);
	++boost_frames_;
	boost_seen_ += v != nullptr && host::vehicle_boosting(*v) ? 1u : 0u;
}

void VehicleDriveRun::boost_row(
		const VehicleDriveInputs &p_in, const host::PresentationFrame &p_frame, const std::string &p_name) {
	if (!boost_) {
		return;
	}
	const host::LevelVehicles &lv = *p_in.vehicles->level();
	size_t running = 0, boosting = 0;
	for (const core::gameplay::VehicleEngineEffectDef &e : lv.kinds[lv.spawners[spawner_].kind].damage_visuals.engine) {
		running += e.on == core::gameplay::VehicleEngineEvent::Running ? 1u : 0u;
		boosting += e.on == core::gameplay::VehicleEngineEvent::Boost ? 1u : 0u;
	}
	const uint32_t live = p_in.vehicles->engine_effects(spawner_);
	const host::PresentedVehicle *v = presented(p_frame, spawner_);
	row(p_name, v != nullptr && boost_frames_ > 0 && boost_seen_ == boost_frames_ && live == running + boosting,
			fmt("sprint held with the throttle: the own vehicle presented boosting on %u of %u frames after %.1f s, "
				"%.1f km/h, gear %d; %u engine effects live, the data's OnStart %zu and OnBoostStart %zu",
					unsigned(boost_seen_), unsigned(boost_frames_), kBoostSettle,
					v != nullptr ? double(3.6f * speed(v->linear_velocity)) : 0.0, v != nullptr ? int(v->gear) : 0,
					unsigned(live), running, boosting));
}

void VehicleDriveRun::shoot(const VehicleDriveInputs &p_in, const char *p_name) {
	if (!shots_.empty() && p_in.shot) {
		(void)p_in.shot(shots_ + "/" + p_name + ".png");
	}
}

bool VehicleDriveRun::step(Bf3LevelSession &r_session, const VehicleDriveInputs &p_in, double p_delta) {
	const host::PresentationFrame &f = r_session.frame();
	InputMapper &mapper = r_session.mapper();
	t_ += p_delta;
	frame_ = &f;
	own_shots_ = p_in.own_shots;
	if (p_in.vehicles == nullptr || !p_in.vehicles->built()) {
		return t_ > kScreenTimeout ? fail("built", "the vehicles were not loaded or built") : false;
	}
	const host::LevelVehicles &lv = *p_in.vehicles->level();
	const std::optional<OwnVehicleSeat> seat = p_in.vehicles->own_seat();
	switch (phase_) {
		case Phase::WaitScreen: {
			const bool in_round = f.match_valid && f.match.phase == net::MatchPhase::InRound;
			if (in_round && p_in.alive) {
				mapper.set_scripted(true);
				mapper.release_all();
				enter(Phase::ArmFire);
				return false;
			}
			if (!in_round || !p_in.spawn_screen) {
				return t_ > kScreenTimeout ? fail("spawn_screen", fmt("no spawn screen after %.0f s", kScreenTimeout))
										   : false;
			}
			mapper.set_scripted(true);
			mapper.release_all();
			enter(Phase::Deploying);
			return false;
		}
		case Phase::Deploying:
			if (!p_in.alive) {
				if (p_in.spawn_screen && t_ >= next_press_) {
					p_in.deploy();
					next_press_ = t_ + kDeployPressEvery;
				}
				return t_ > kDeployTimeout
						? fail("deploy", fmt("not alive %.0f s after the spawn screen", kDeployTimeout))
						: false;
			}
			enter(Phase::ArmFire);
			return false;
		case Phase::ArmFire: {
			if (t_ < kSettle || !f.own_weapons_valid || f.own_weapons_curr.active != 0) {
				return t_ > kScreenTimeout ? fail("arm_fire", "no primary weapon in hand") : false;
			}
			const net::WeaponSlotWire &primary = f.own_weapons_curr.slots[0];
			spawn_mode_ = primary.mode;
			spawn_magazine_ = primary.magazine;
			armed_shots_ = p_in.own_shots;
			mapper.script_hold(InputMapper::WeaponAction::Fire, true);
			enter(Phase::ArmSettle);
			return false;
		}
		case Phase::Parked: {
			if (t_ < kPickSettle || parked(f, lv, jeep()) == nullptr) {
				return t_ > kPickTimeout ? fail("parked", fmt("no parked upright Growler after %.0f s", kPickTimeout))
										 : false;
			}
			uint32_t live = 0, upright = 0;
			const host::PresentedVehicle *lowest = nullptr;
			for (size_t i = 0; i < f.vehicle_count && i < f.vehicles.size(); ++i) {
				const host::PresentedVehicle &v = f.vehicles[i];
				++live;
				const bool rests = sim::vehicles::hull_up_y(v.rotation) > 0.95f && speed(v.linear_velocity) < 0.05f;
				upright += rests ? 1u : 0u;
				if (lv.kinds[lv.spawners[v.spawner].kind].blueprint == jeep() &&
						(lowest == nullptr ||
								sim::vehicles::hull_up_y(v.rotation) < sim::vehicles::hull_up_y(lowest->rotation))) {
					lowest = &v;
				}
			}
			row("parked", live > 0 && upright == live,
					fmt("%u of %u live vehicles at rest upright %.0f s into the round; the least upright Growler, "
						"spawner %u, has up axis y %.2f and %.2f m/s",
							upright, live, t_, lowest != nullptr ? unsigned(lowest->spawner) : 0u,
							lowest != nullptr ? double(sim::vehicles::hull_up_y(lowest->rotation)) : 0.0,
							lowest != nullptr ? double(speed(lowest->linear_velocity)) : 0.0));
			host::ClientSession *client = r_session.client();
			if (lowest == nullptr || client == nullptr) {
				return fail("parked", "no Growler or no client session");
			}
			spawner_ = lowest->spawner;
			net::DebugRequest q;
			q.kind = net::DebugKind::Teleport;
			q.id = ++request_id_;
			q.position = { lowest->com_position[0] - kParkedLookMetres, lowest->com_position[1] + 0.5f,
				lowest->com_position[2] };
			q.yaw = sim::quantize_yaw(0.5f * sim::kPi);
			client->send_debug(q);
			mapper.script_view(0.5f * sim::kPi, 0.0f);
			enter(Phase::ParkedLook);
			return false;
		}
		case Phase::ParkedLook:
			mapper.script_view(0.5f * sim::kPi, 0.0f);
			if (t_ < kSettle) {
				return false;
			}
			shoot(p_in, "parked_growler");
			enter(Phase::Pick);
			return false;
		case Phase::ArmSettle: {
			if (t_ < kFireHold) {
				return false;
			}
			mapper.script_hold(InputMapper::WeaponAction::Fire, false);
			if (t_ < kFireHold + kSettle) {
				return false;
			}
			const net::WeaponSlotWire &primary = f.own_weapons_curr.slots[0];
			armed_magazine_ = primary.magazine;
			armed_shots_ = p_in.own_shots - armed_shots_;
			row("arm_fire", armed_shots_ >= 2u && armed_magazine_ == spawn_magazine_ - int32_t(armed_shots_),
					fmt("the primary held %.1f s before the ride fired %llu shots in mode %u, magazine %d -> %d",
							kFireHold, (unsigned long long)armed_shots_, unsigned(spawn_mode_), int(spawn_magazine_),
							int(armed_magazine_)));
			enter(ifv_ ? Phase::GunPick : Phase::Parked);
			return false;
		}
		case Phase::Pick: {
			const host::PresentedVehicle *best = parked(f, lv, jeep());
			if (best == nullptr || t_ < kPickSettle) {
				return t_ > kPickTimeout ? fail("pick", fmt("no parked upright Growler after %.0f s", kPickTimeout))
										 : false;
			}
			spawner_ = best->spawner;
			const host::LevelVehicleKind &kind = lv.kinds[lv.spawners[spawner_].kind];
			host::ClientSession *client = r_session.client();
			if (client == nullptr) {
				return fail("pick", "no client session");
			}
			net::DebugRequest q;
			q.kind = net::DebugKind::Teleport;
			q.id = ++request_id_;
			q.position = { best->com_position[0] + 0.6f * kind.entry_radius, best->com_position[1] + 0.5f,
				best->com_position[2] };
			q.yaw = sim::quantize_yaw(-0.5f * sim::kPi);
			client->send_debug(q);
			row("pick", true,
					fmt("Growler of spawner %u at (%.1f, %.1f, %.1f), %u parts drawn", unsigned(spawner_),
							double(best->com_position[0]), double(best->com_position[1]), double(best->com_position[2]),
							unsigned(p_in.vehicles->view(spawner_) ? p_in.vehicles->view(spawner_)->parts : 0)));
			enter(Phase::Walk);
			return false;
		}
		case Phase::Walk: {
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (v == nullptr) {
				return fail("walk", "the Growler went away");
			}
			face_hull(mapper, f, *v, p_in.camera);
			const float dx = f.own_curr.position[0] - v->com_position[0],
						dz = f.own_curr.position[2] - v->com_position[2];
			const float reach = lv.kinds[lv.spawners[spawner_].kind].entry_radius;
			if (std::sqrt(dx * dx + dz * dz) > reach || t_ < 0.5) {
				return t_ > kWalkTimeout
						? fail("walk",
								  fmt("not within %.2f m of the Growler after %.0f s", double(reach), kWalkTimeout))
						: false;
			}
			const std::optional<std::string> prompt = enter_prompt(p_in);
			prompt_since_ = !prompt ? -1.0 : prompt_since_ < 0.0 ? t_ : prompt_since_;
			if (!prompt || t_ - prompt_since_ < kPromptSettle) {
				return t_ > kWalkTimeout
						? fail("enter_prompt",
								  fmt("no enter prompt for spawner %u after %.0f s (server target %s)",
										  unsigned(spawner_), kWalkTimeout,
										  f.own_enter_target ? std::to_string(*f.own_enter_target).c_str() : "none"))
						: false;
			}
			row("enter_prompt", true, *prompt);
			shoot(p_in, "enter_prompt");
			mapper.script_hold(InputMapper::VehicleAction::Use, true);
			enter(Phase::Enter);
			return false;
		}
		case Phase::Enter:
			if (t_ >= kKeyHold) {
				mapper.script_hold(InputMapper::VehicleAction::Use, false);
			}
			if (!seat || seat->spawner != spawner_) {
				return t_ > kSeatTimeout ? fail("enter", "the use key did not seat the soldier") : false;
			}
			mapper.script_hold(InputMapper::VehicleAction::Use, false);
			row("enter", seat->seat == 0, fmt("seat %u of spawner %u", unsigned(seat->seat), unsigned(seat->spawner)));
			enter(Phase::Settle);
			return false;
		case Phase::Settle: {
			if (t_ < kSettle) {
				return false;
			}
			row("enter_prompt_gone", !f.own_enter_target && !enter_prompt(p_in),
					fmt("seated: server enter target %s", f.own_enter_target ? "still set" : "none"));
			const std::optional<GameVehicleView> view = p_in.vehicles->view(spawner_);
			const Vector3 eye = p_in.camera != nullptr ? p_in.camera->get_global_position() : Vector3();
			const float inside = view ? eye.distance_to(view->body.origin) : 1e9f;
			const uint32_t glass = p_in.vehicles->stats().glass_surfaces + p_in.vehicles->stats().forward_surfaces;
			row("first_person",
					seat.has_value() && inside < 3.0f && (p_in.own_vm == nullptr || !p_in.own_vm->is_visible()) &&
							glass > 0 && !mapper.weapons_allowed(),
					fmt("camera %.2f m from the body origin, viewmodel %s, infantry weapon %s, %u glass surfaces "
						"drawn see-through",
							double(inside), p_in.own_vm != nullptr && p_in.own_vm->is_visible() ? "shown" : "hidden",
							mapper.weapons_allowed() ? "live" : "off", unsigned(glass)));
			const GameVehiclesStats looks = p_in.vehicles->stats();
			// SOURCE: notes R17-EN-forward-programs F3 and F8: a blended surface's forward program carries no sun or
			// local light, so it draws unlit through its own program instead of the light pass.
			row("light pass",
					looks.lit_surfaces > 0 && looks.blended_surfaces == 0 &&
							looks.light_pass_surfaces + looks.forward_surfaces == looks.lit_surfaces,
					fmt("%u of %u lit vehicle surfaces carry the light pass, %u draw their forward program; %u blended "
						"surfaces keep Godot's lighting",
							looks.light_pass_surfaces, looks.lit_surfaces, looks.forward_surfaces,
							looks.blended_surfaces));
			// WHY: see-through glass draws in the forward pass, which writes no target 3 (notes R15-EN-surfaces S10).
			row("object probe",
					looks.lit_surfaces > looks.glass_surfaces + looks.forward_surfaces &&
							looks.object_probe_surfaces + looks.glass_surfaces + looks.forward_surfaces ==
									looks.lit_surfaces,
					fmt("%u of %u lit vehicle surfaces take the vehicle's probe through target 3, %u see-through glass "
						"surfaces and %u forward programs draw forward",
							looks.object_probe_surfaces, looks.lit_surfaces, looks.glass_surfaces,
							looks.forward_surfaces));
			hud_row(p_in, seat->seat);
			vehicle_screen_row(p_in, "growler_driver", "");
			shoot(p_in, "vehicle_1p");
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (v == nullptr) {
				return fail("settle", "the Growler went away");
			}
			start_x_ = v->com_position[0];
			start_z_ = v->com_position[2];
			const Vector3 forward = view ? view->body.basis.get_column(2) : Vector3(0, 0, 1);
			const float n = std::sqrt(forward.x * forward.x + forward.z * forward.z);
			heading_x_ = forward.x / n;
			heading_z_ = forward.z / n;
			first_wheel_angle_ = v->wheel_count > 0 ? v->wheel_angle[0] : 0.0f;
			last_wheel_ = view && !view->wheels.empty() ? view->wheels[0] : Transform3D();
			wheel_frames_ = wheel_turns_ = wheel_roll_frames_ = wheel_rolls_back_ = 0;
			mapper.script_hold(InputMapper::VehicleAction::Throttle, true);
			hold_boost(mapper, true);
			enter(Phase::Drive);
			return false;
		}
		case Phase::Drive: {
			sample_boost(f);
			if (t_ < kThrottle) {
				if (const std::optional<GameVehicleView> turning = p_in.vehicles->view(spawner_);
						turning && !turning->wheels.empty()) {
					if (t_ > 0.5 * kThrottle) {
						++wheel_frames_;
						wheel_turns_ += turning->wheels[0].basis.is_equal_approx(last_wheel_.basis) ? 0u : 1u;
						const host::PresentedVehicle *rolling = presented(f, spawner_);
						const float turned = rolling != nullptr && rolling->wheel_count > 0
								? float(p_delta) * std::fabs(rolling->wheel_spin[0])
								: sim::kPi;
						// WHY: a wheel that turns half a revolution or more between two frames reads as rolling
						// either way, so only frames under a quarter turn tell its direction.
						if (turned < 0.5f * sim::kPi) {
							++wheel_roll_frames_;
							const Vector3 rim_bottom = turning->wheels[0].basis.xform(
									last_wheel_.basis.inverse().xform(Vector3(0.0f, -1.0f, 0.0f)));
							wheel_rolls_back_ += rim_bottom.z > 0.0f ? 1u : 0u;
						}
					}
					last_wheel_ = turning->wheels[0];
				}
				return false;
			}
			const host::PresentedVehicle *v = presented(f, spawner_);
			const std::optional<GameVehicleView> view = p_in.vehicles->view(spawner_);
			if (v == nullptr || !view) {
				return fail("drive", "the Growler went away");
			}
			const float dx = v->com_position[0] - start_x_, dz = v->com_position[2] - start_z_;
			const float along = dx * heading_x_ + dz * heading_z_;
			const float off = std::fabs(dx * heading_z_ - dz * heading_x_);
			const float spun = v->wheel_count > 0
					? std::fabs(std::remainder(v->wheel_angle[0] - first_wheel_angle_, sim::kTwoPi))
					: 0.0f;
			const Vector3 eye = p_in.camera != nullptr ? p_in.camera->get_global_position() : Vector3();
			row("drive",
					seat.has_value() && along > kDriveMetres && off < kOffLine &&
							view->wheels.size() == v->wheel_count && wheel_frames_ > 0 &&
							wheel_turns_ == wheel_frames_ && wheel_roll_frames_ > 0 && wheel_rolls_back_ == 0,
					fmt("%.1f m along its heading, %.2f m off it, %.1f km/h, gear %d, %zu wheel parts drawn, wheel 0 "
						"turned %.2f rad and its drawn part turned on %u of %u frames (%u of the %u under a quarter "
						"turn rolling backwards), camera %.2f m from the body",
							double(along), double(off), double(3.6f * speed(v->linear_velocity)), int(v->gear),
							view->wheels.size(), double(spun), unsigned(wheel_turns_), unsigned(wheel_frames_),
							unsigned(wheel_rolls_back_), unsigned(wheel_roll_frames_),
							double(eye.distance_to(view->body.origin))));
			const host::ClientStats &st = f.stats;
			const int64_t lead = int64_t(v->tick) - int64_t(f.newest_tick);
			const int64_t need = std::max<int64_t>(1, int64_t(st.rtt_ms * double(sim::kSimHz) / 1000.0));
			row("predicted",
					v->predicted == 1 && v->tick == f.tick && lead >= need && st.vehicle_prediction_starts > 0 &&
							st.vehicle_predicted_ticks > 0 && st.vehicle_prediction_failures == 0,
					fmt("drawn at tick %u, own tick %u, %lld ticks ahead of the newest snapshot (%lld needed at %.0f "
						"ms RTT), predicted %u; %llu starts, %llu predicted ticks, %llu replayed, %llu corrections "
						"(largest %.3f m), %llu failures",
							unsigned(v->tick), unsigned(f.tick), (long long)lead, (long long)need, st.rtt_ms,
							unsigned(v->predicted), (unsigned long long)st.vehicle_prediction_starts,
							(unsigned long long)st.vehicle_predicted_ticks,
							(unsigned long long)st.vehicle_replayed_ticks, (unsigned long long)st.vehicle_corrections,
							double(st.vehicle_max_correction_m), (unsigned long long)st.vehicle_prediction_failures));
			shoot(p_in, "vehicle_drive");
			boost_row(p_in, f, "growler_boost");
			hold_boost(mapper, false);
			mapper.script_press(InputMapper::VehicleAction::Camera);
			enter(Phase::ThirdPerson);
			return false;
		}
		case Phase::ThirdPerson: {
			if (t_ < 0.5) {
				return false;
			}
			const std::optional<GameVehicleView> view = p_in.vehicles->view(spawner_);
			if (!view || p_in.camera == nullptr) {
				return fail("third_person", "no Growler or camera");
			}
			const Vector3 off = p_in.camera->get_global_position() - view->body.origin;
			const float behind = -off.dot(view->body.basis.get_column(2));
			row("third_person", p_in.camera_counter % 2 == 1 && off.length() > 3.0f && behind > 0.0f,
					fmt("camera %.2f m from the body, %.2f m behind it", double(off.length()), double(behind)));
			shoot(p_in, "vehicle_3p");
			mapper.script_hold(InputMapper::VehicleAction::Throttle, false);
			mapper.script_hold(InputMapper::VehicleAction::Brake, true);
			enter(Phase::Stop);
			return false;
		}
		case Phase::Stop: {
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (v == nullptr) {
				return fail("stop", "the Growler went away");
			}
			const float forward = v->linear_velocity[0] * heading_x_ + v->linear_velocity[2] * heading_z_;
			if (forward > 0.3f) {
				return t_ > kBrakeTimeout ? fail("stop",
													fmt("still %.1f km/h after %.0f s of the back pedal",
															double(3.6f * forward), kBrakeTimeout))
										  : false;
			}
			mapper.script_hold(InputMapper::VehicleAction::Brake, false);
			row("stop", true, fmt("stopped in %.2f s", t_));
			mapper.script_hold(InputMapper::VehicleAction::Seat2, true);
			enter(Phase::Seat);
			return false;
		}
		case Phase::Seat:
			if (t_ >= kKeyHold) {
				mapper.script_hold(InputMapper::VehicleAction::Seat2, false);
			}
			if (!seat || seat->seat != 1) {
				return t_ > kSeatTimeout ? fail("seat", "the second seat key did not move the soldier to seat 2")
										 : false;
			}
			mapper.script_hold(InputMapper::VehicleAction::Seat2, false);
			row("seat", true, "the second seat key moved the driver to seat 2");
			mapper.script_hold(InputMapper::VehicleAction::Exit, true);
			enter(Phase::Exit);
			return false;
		case Phase::Exit: {
			if (t_ >= kKeyHold) {
				mapper.script_hold(InputMapper::VehicleAction::Exit, false);
			}
			if (seat || t_ < 1.0) {
				return t_ > kSeatTimeout + 1.0 ? fail("exit", "the use key did not take the soldier out") : false;
			}
			const host::PresentedVehicle *v = presented(f, spawner_);
			const float dx = f.own_curr.position[0] - (v != nullptr ? v->com_position[0] : 0.0f);
			const float dz = f.own_curr.position[2] - (v != nullptr ? v->com_position[2] : 0.0f);
			const float away = std::sqrt(dx * dx + dz * dz);
			row("exit", p_in.alive && away > 1.0f && away < 6.0f && p_in.camera_counter == 0,
					fmt("out %.2f m from the Growler's centre, camera counter %u", double(away),
							unsigned(p_in.camera_counter)));
			enter(Phase::ExitFire);
			return false;
		}
		case Phase::ExitFire:
		case Phase::ExitFired:
		case Phase::ExitSwitch:
			if (!after_exit(mapper, p_in)) {
				return false;
			}
			if (!zoom_) {
				phase_ = Phase::Done;
				return true;
			}
			enter(Phase::TankPick);
			return false;
		case Phase::TankPick: {
			const host::PresentedVehicle *best = parked(f, lv, kTank, kTankSpawner);
			if (best == nullptr) {
				return t_ > kPickTimeout ? fail("tank_pick",
												   fmt("no parked upright M1A2 at spawner %u after %.0f s",
														   unsigned(kTankSpawner), kPickTimeout))
										 : false;
			}
			host::ClientSession *client = r_session.client();
			if (client == nullptr) {
				return fail("tank_pick", "no client session");
			}
			spawner_ = best->spawner;
			const float reach = 0.6f * lv.kinds[lv.spawners[spawner_].kind].entry_radius;
			const std::optional<GameVehicleView> view = p_in.vehicles->view(spawner_);
			const Vector3 side = view ? view->body.basis.get_column(0) : Vector3(1, 0, 0);
			const float n = std::max(1e-3f, std::sqrt(side.x * side.x + side.z * side.z));
			net::DebugRequest q;
			q.kind = net::DebugKind::Teleport;
			q.id = ++request_id_;
			q.position = { best->com_position[0] + reach * side.x / n, best->com_position[1] + 0.5f,
				best->com_position[2] + reach * side.z / n };
			q.yaw = sim::quantize_yaw(-0.5f * sim::kPi);
			client->send_debug(q);
			row("tank_pick", true,
					fmt("M1A2 of spawner %u at (%.1f, %.1f, %.1f)", unsigned(spawner_), double(best->com_position[0]),
							double(best->com_position[1]), double(best->com_position[2])));
			enter(Phase::TankWalk);
			return false;
		}
		case Phase::TankWalk: {
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (v == nullptr) {
				return fail("tank_walk", "the M1A2 went away");
			}
			face_hull(mapper, f, *v, p_in.camera);
			const float dx = f.own_curr.position[0] - v->com_position[0],
						dz = f.own_curr.position[2] - v->com_position[2];
			const float reach = lv.kinds[lv.spawners[spawner_].kind].entry_radius;
			if (std::sqrt(dx * dx + dz * dz) > reach || t_ < 0.5) {
				return t_ > kWalkTimeout
						? fail("tank_walk",
								  fmt("not within %.2f m of the M1A2 after %.0f s", double(reach), kWalkTimeout))
						: false;
			}
			mapper.script_hold(InputMapper::VehicleAction::Use, true);
			enter(Phase::TankEnter);
			return false;
		}
		case Phase::TankEnter:
			if (t_ >= kKeyHold) {
				mapper.script_hold(InputMapper::VehicleAction::Use, false);
			}
			if (!seat || seat->spawner != spawner_) {
				return t_ > kSeatTimeout ? fail("tank_enter", "the use key did not seat the soldier in the M1A2")
										 : false;
			}
			if (t_ < kSettle) {
				return false;
			}
			if (p_in.camera == nullptr) {
				return fail("tank_enter", "no camera");
			}
			mapper.script_hold(InputMapper::VehicleAction::Use, false);
			regular_fov_ = float(p_in.camera->get_fov());
			row("tank_enter",
					seat->seat == 0 && p_in.camera_counter == 0 &&
							std::fabs(regular_fov_ - first_person_fov(lv.kinds[lv.spawners[spawner_].kind], 0)) < 0.01f,
					fmt("seat %u of spawner %u, camera counter %u, FOV %.2f deg, the seat camera's RegularView "
						"FieldOfView %.2f deg",
							unsigned(seat->seat), unsigned(seat->spawner), unsigned(p_in.camera_counter),
							double(regular_fov_), double(first_person_fov(lv.kinds[lv.spawners[spawner_].kind], 0))));
			{
				const std::vector<core::gameplay::VehicleEngineEffectDef> &engine =
						lv.kinds[lv.spawners[spawner_].kind].damage_visuals.engine;
				std::string names;
				size_t running = 0;
				for (const core::gameplay::VehicleEngineEffectDef &e : engine) {
					if (e.on == core::gameplay::VehicleEngineEvent::Running) {
						++running;
						names += (names.empty() ? "" : ", ") + e.effect;
					}
				}
				const uint32_t live = p_in.vehicles != nullptr ? p_in.vehicles->engine_effects(spawner_) : 0u;
				row("tank_engine_fx", running > 0 && live == running,
						fmt("%u engine effects running on the M1A2 with its driver seated; its EngineComponentData's "
							"OnStart starts %zu (%s)",
								unsigned(live), running, names.c_str()));
			}
			vehicle_screen_row(p_in, "tank_driver_1p", "/defaulttankscreen");
			shoot(p_in, "tank_1p");
			mapper.script_hold(InputMapper::WeaponAction::Ads, true);
			shown_black_ = 0.0f;
			fade_frames_ = fade_misses_ = 0;
			enter(Phase::Zoom);
			return false;
		case Phase::Zoom: {
			track_fade(p_in);
			if (t_ < kZoomSettle) {
				return false;
			}
			const std::optional<float> want = first_person_zoom(lv.kinds[lv.spawners[spawner_].kind], 0);
			const float fov = float(p_in.camera->get_fov());
			row("zoom",
					seat.has_value() && want && std::fabs(fov - *want) < 0.01f &&
							std::fabs(regular_fov_ - *want) > 1.0f,
					fmt("camera FOV %.2f deg %.1f s into the held zoom key, the seat camera's AlternateView %s deg, "
						"regular %.2f deg",
							double(fov), kZoomSettle, want ? fmt("%.2f", double(*want)).c_str() : "-",
							double(regular_fov_)));
			shoot(p_in, "vehicle_zoom");
			mapper.script_hold(InputMapper::WeaponAction::Ads, false);
			enter(Phase::Unzoom);
			return false;
		}
		case Phase::Unzoom: {
			track_fade(p_in);
			if (t_ < kZoomSettle) {
				return false;
			}
			row("zoom_fade",
					p_in.flash != nullptr && fades(lv.kinds[lv.spawners[spawner_].kind], 0) && fade_frames_ > 0 &&
							fade_misses_ == 0,
					fmt("the seat camera's AlternateView fades to black: %s; %u frames of the zoom's fade, %u of them "
						"not drawn at the zoom's black by the screen fade",
							fades(lv.kinds[lv.spawners[spawner_].kind], 0) ? "yes" : "no", unsigned(fade_frames_),
							unsigned(fade_misses_)));
			const float fov = float(p_in.camera->get_fov());
			row("unzoom", seat.has_value() && std::fabs(fov - regular_fov_) < 0.01f,
					fmt("camera FOV %.2f deg %.1f s after the zoom key's release, regular %.2f deg", double(fov),
							kZoomSettle, double(regular_fov_)));
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (v == nullptr) {
				return fail("tank_drive", "the M1A2 went away");
			}
			start_x_ = v->com_position[0];
			start_z_ = v->com_position[2];
			start_heading_ = heading(v->rotation);
			heading_x_ = std::sin(start_heading_);
			heading_z_ = std::cos(start_heading_);
			mapper.script_hold(InputMapper::VehicleAction::Throttle, true);
			hold_boost(mapper, true);
			enter(Phase::TankDrive);
			return false;
		}
		case Phase::TankDrive: {
			sample_boost(f);
			if (t_ < kTankThrottle) {
				return false;
			}
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (v == nullptr) {
				return fail("tank_drive", "the M1A2 went away");
			}
			const float dx = v->com_position[0] - start_x_, dz = v->com_position[2] - start_z_;
			const float along = dx * heading_x_ + dz * heading_z_;
			const float off = std::fabs(dx * heading_z_ - dz * heading_x_);
			row("tank_drive", seat.has_value() && seat->seat == 0 && along > kDriveMetres && off < kOffLine,
					fmt("%.1f m along its heading, %.2f m off it, %.1f km/h, gear %d after %.1f s of throttle",
							double(along), double(off), double(3.6f * speed(v->linear_velocity)), int(v->gear),
							kTankThrottle));
			shoot(p_in, "tank_drive");
			boost_row(p_in, f, "tank_boost");
			hold_boost(mapper, false);
			start_heading_ = heading(v->rotation);
			mapper.script_hold(InputMapper::VehicleAction::SteerRight, true);
			enter(Phase::TankTurn);
			return false;
		}
		case Phase::TankTurn: {
			if (t_ < kTankSteer) {
				return false;
			}
			const host::PresentedVehicle *v = presented(f, spawner_);
			if (v == nullptr) {
				return fail("tank_turn", "the M1A2 went away");
			}
			const float turned = std::remainder(heading(v->rotation) - start_heading_, sim::kTwoPi) / sim::kPi * 180.0f;
			row("tank_turn", seat.has_value() && turned < -kTankTurnDegrees,
					fmt("heading %+.1f deg after %.1f s of throttle and the right steer key, %.1f km/h", double(turned),
							kTankSteer, double(3.6f * speed(v->linear_velocity))));
			shoot(p_in, "tank_turn");
			mapper.release_all();
			if (!seat) {
				return fail("turret_turn", "not seated");
			}
			turn_ = kTurretTurn;
			mapper.script_view(seat->heading + turn_, 0.0f);
			enter(Phase::TurretTurn);
			return false;
		}
		case Phase::TurretTurn:
			if (!seat) {
				return fail("turret_turn", "not seated");
			}
			mapper.script_view(seat->heading + turn_, 0.0f);
			if (t_ < kTurretSettle) {
				return false;
			}
			turret_rows(r_session, p_in);
			shoot(p_in, "turret_turn");
			mapper.script_press(InputMapper::VehicleAction::Camera);
			enter(Phase::TankChase);
			return false;
		case Phase::TankChase:
			if (t_ < kSettle) {
				return false;
			}
			shoot(p_in, "tank_3p");
			gun_seat_ = 0;
			enter(Phase::GunFire);
			return false;
		case Phase::GunPick:
		case Phase::GunWalk:
		case Phase::GunEnter:
		case Phase::GunBoost:
		case Phase::GunFire:
		case Phase::GunFired:
		case Phase::GunSeat:
			return guns(r_session, p_in);
		case Phase::CommanderView:
		case Phase::CommanderSeat:
		case Phase::CommanderTurn:
			return commander(r_session, p_in);
		case Phase::Done:
			return true;
	}
	return true;
}

}
