#include "input_mapper.h"

#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/input_map.hpp>

#include <algorithm>
#include <cmath>

namespace bf3::godot_side {

using namespace godot;
namespace sim = bf3::sim;

namespace {

struct ActionKey {
	InputAction action;
	const char *name;
	Key key;
};

// STAND-IN: keys for a session without GameSettings, which rebinds the others from the install; F6, E and Q (free
// camera) have no input concept and are openBF3's own. Settle: an install concept for the free camera.
constexpr ActionKey kActions[] = {
	{ InputAction::Forward, "bf3_forward", KEY_W },
	{ InputAction::Back, "bf3_back", KEY_S },
	{ InputAction::Left, "bf3_left", KEY_A },
	{ InputAction::Right, "bf3_right", KEY_D },
	{ InputAction::Sprint, "bf3_sprint", KEY_SHIFT },
	{ InputAction::Jump, "bf3_jump", KEY_SPACE },
	{ InputAction::Crouch, "bf3_crouch", KEY_CTRL },
	{ InputAction::Prone, "bf3_prone", KEY_Z },
	{ InputAction::FreeCamera, "bf3_free_camera", KEY_F6 },
	{ InputAction::Up, "bf3_up", KEY_E },
	{ InputAction::Down, "bf3_down", KEY_Q },
	{ InputAction::CrouchHold, "bf3_crouch_hold", KEY_NONE },
	{ InputAction::BreathControl, "bf3_breath", KEY_SHIFT },
};
static_assert(sizeof(kActions) / sizeof(kActions[0]) == kInputActionCount);

float wrap_yaw(float p_yaw) {

	while (p_yaw > sim::kPi) {
		p_yaw -= sim::kTwoPi;
	}
	while (p_yaw < -sim::kPi) {
		p_yaw += sim::kTwoPi;
	}
	return p_yaw;
}

}

const char *input_action_name(InputAction p_action) {
	const size_t i = size_t(p_action);
	return i < kInputActionCount ? kActions[i].name : "bf3_unknown";
}

float InputMapper::pitch_limit() {
	return sim::pitch_radians(sim::kPitchLimit);
}

float InputMapper::clamp_pitch(float p_pitch) {
	const float limit = pitch_limit();
	return std::clamp(p_pitch, -limit, limit);
}

float InputMapper::clamp_view_pitch(float p_pitch) const {
	const float limit = pitch_limit();
	return std::clamp(p_pitch, std::max(own_look_.min_pitch, -limit), std::min(own_look_.max_pitch, limit));
}

void InputMapper::set_own_look(const OwnLook &p_look) {
	own_look_ = p_look;
	mouse_sensitivity = bf3::core::ui::look_radians_per_count(look_scale, p_look.rate);
}

OwnLook own_look_of(const bf3::core::gameplay::WeaponAiming *p_aiming, sim::Pose p_pose, bool p_sprinting,
		bool p_zoomed, float p_zoom_look) {
	OwnLook out;
	out.rate.zoom = p_zoom_look;
	if (p_aiming == nullptr || !p_aiming->present || size_t(p_pose) >= p_aiming->poses.size()) {
		return out;
	}
	const bf3::core::gameplay::AimingPose &pose = p_aiming->poses[size_t(p_pose)];
	out.rate.pose = pose.speed_multiplier;
	out.min_pitch = pose.min_pitch_deg * bf3::core::kDegToRadF;
	out.max_pitch = pose.max_pitch_deg * bf3::core::kDegToRadF;
	const size_t level = p_zoomed && p_aiming->zoom_levels.size() > 1 ? 1 : 0;
	if (p_sprinting && !p_aiming->zoom_levels.empty()) {
		out.rate.sprint = p_aiming->zoom_levels[level].sprint_look_speed;
	}
	return out;
}

void InputMapper::install_actions() {
	if (actions_installed_) {
		return;
	}
	InputMap *map = InputMap::get_singleton();
	for (const ActionKey &a : kActions) {
		if (map->has_action(a.name)) {
			continue;
		}
		map->add_action(a.name);
		if (a.key == KEY_NONE) {
			continue;
		}
		Ref<InputEventKey> key;
		key.instantiate();
		key->set_physical_keycode(a.key);
		map->action_add_event(a.name, key);
	}
	actions_installed_ = true;
}

size_t InputMapper::rebind(std::string_view p_action, std::span<const std::string> p_inputs) {
	InputMap *map = InputMap::get_singleton();
	const StringName name(String::utf8(p_action.data(), int64_t(p_action.size())));
	if (map->has_action(name)) {
		map->action_erase_events(name);
	} else {
		map->add_action(name);
	}
	size_t missed = 0;
	for (const std::string &input : p_inputs) {
		if (const Key k = key_of_ui_idk(input); k != KEY_NONE) {
			Ref<InputEventKey> key;
			key.instantiate();
			key->set_physical_keycode(k);
			key->set_location(key_location_of_ui_idk(input));
			map->action_add_event(name, key);
		} else if (const MouseButton b = button_of_ui_idb(input); b != MOUSE_BUTTON_NONE) {
			Ref<InputEventMouseButton> mb;
			mb.instantiate();
			mb->set_button_index(b);
			map->action_add_event(name, mb);
		} else {
			++missed;
		}
	}
	return missed;
}

void InputMapper::set_capture(bool p_capture) {
	if (scripted_ || DisplayServer::get_singleton()->get_name() == String("headless")) {
		captured_ = false;
		return;
	}
	captured_ = p_capture;
	Input::get_singleton()->set_mouse_mode(p_capture ? Input::MOUSE_MODE_CAPTURED : Input::MOUSE_MODE_VISIBLE);
}

void InputMapper::set_game_input(bool p_on) {
	game_input_ = p_on;
	if (!p_on && !scripted_) {
		held_.fill(false);
		set_capture(false);
	}
}

void InputMapper::add_view(float p_yaw, float p_pitch) {
	view_.yaw = wrap_yaw(view_.yaw + p_yaw);
	view_.pitch = clamp_view_pitch(view_.pitch + p_pitch);
}

void InputMapper::look(float p_dx, float p_dy) {
	if (tdm_.rose_open && !free_camera_) {
		script_rose_cursor(tdm_.rose_x + p_dx, tdm_.rose_y + p_dy);
		return;
	}
	ViewAngles &v = free_camera_ ? free_view_ : view_;
	v.yaw = wrap_yaw(v.yaw - p_dx * mouse_sensitivity);
	const float flip = invert_look && !free_camera_ ? -1.0f : 1.0f;
	const float pitch = v.pitch - p_dy * mouse_sensitivity * flip;
	v.pitch = free_camera_ ? clamp_pitch(pitch) : clamp_view_pitch(pitch);
}

void InputMapper::handle_event(const Ref<InputEvent> &p_event) {
	if (scripted_ || p_event.is_null()) {
		return;
	}
	if (tdm_handle_event(p_event) || !game_input_) {
		return;
	}
	if (weapon_handle_event(p_event)) {
		return;
	}
	if (const InputEventMouseMotion *mm = Object::cast_to<InputEventMouseMotion>(p_event.ptr())) {
		if (captured_) {
			const Vector2 rel = mm->get_relative();
			look(rel.x, rel.y);
		}
		return;
	}
	if (const InputEventMouseButton *mb = Object::cast_to<InputEventMouseButton>(p_event.ptr())) {
		if (mb->is_pressed() && !captured_ && mb->get_button_index() == MOUSE_BUTTON_LEFT) {
			set_capture(true);
			return;
		}
	} else if (const InputEventKey *key = Object::cast_to<InputEventKey>(p_event.ptr())) {
		if (key->is_pressed() && !key->is_echo() && key->get_keycode() == KEY_ESCAPE) {
			set_capture(false);
			return;
		}
	}

	for (const InputAction a : { InputAction::Jump, InputAction::Crouch, InputAction::Prone, InputAction::FreeCamera }) {
		if (p_event->is_action_pressed(input_action_name(a), false, false) &&
				!(vehicle_.seated && a == InputAction::FreeCamera)) {
			press(a);
		}
	}
	const char *hold = input_action_name(InputAction::CrouchHold);
	if (!free_camera_ && p_event->is_action_pressed(hold, false, false)) {
		pose_ = sim::Pose::Crouch;
	} else if (!free_camera_ && p_event->is_action_released(hold, false) && pose_ == sim::Pose::Crouch) {
		pose_ = sim::Pose::Stand;
	}
}

void InputMapper::poll_devices() {
	if (scripted_) {
		return;
	}
	if (!game_input_) {
		held_.fill(false);
		return;
	}
	Input *in = Input::get_singleton();
	for (size_t i = 0; i < kInputActionCount; ++i) {
		held_[i] = in->is_action_pressed(kActions[i].name);
	}
	vehicle_poll();
}

void InputMapper::set_scripted(bool p_scripted) {
	scripted_ = p_scripted;
	held_.fill(false);
	if (scripted_ && captured_) {
		Input::get_singleton()->set_mouse_mode(Input::MOUSE_MODE_VISIBLE);
		captured_ = false;
	}
}

void InputMapper::script_hold(InputAction p_action, bool p_held) {
	if (size_t(p_action) < kInputActionCount) {
		held_[size_t(p_action)] = p_held;
	}
}

void InputMapper::script_press(InputAction p_action) {
	press(p_action);
}

void InputMapper::script_view(float p_yaw, float p_pitch) {
	ViewAngles &v = free_camera_ ? free_view_ : view_;
	v.yaw = wrap_yaw(p_yaw);
	v.pitch = free_camera_ ? clamp_pitch(p_pitch) : clamp_view_pitch(p_pitch);
}

void InputMapper::script_face(const sim::Vec3 &p_eye, const sim::Vec3 &p_at) {
	const float dx = p_at[0] - p_eye[0], dz = p_at[2] - p_eye[2];
	script_view(std::atan2(dx, dz), std::atan2(p_at[1] - p_eye[1], std::sqrt(dx * dx + dz * dz)));
}

void InputMapper::release_all() {
	held_.fill(false);
	vehicle_.held.fill(false);
}

void InputMapper::press(InputAction p_action) {
	switch (p_action) {
		case InputAction::Jump:
			if (!free_camera_ && !vehicle_.seated) {
				++jump_presses_;
			}
			break;
		case InputAction::Crouch:
			if (!free_camera_) {
				pose_ = pose_ == sim::Pose::Crouch ? sim::Pose::Stand : sim::Pose::Crouch;
			}
			break;
		case InputAction::Prone:
			if (!free_camera_) {
				pose_ = pose_ == sim::Pose::Prone ? sim::Pose::Stand : sim::Pose::Prone;
			}
			break;
		case InputAction::FreeCamera:
			set_free_camera(!free_camera_);
			break;
		default:
			break;
	}
}

void InputMapper::set_free_camera(bool p_on) {
	if (p_on && !free_camera_) {
		free_view_ = view_;
	}
	free_camera_ = p_on;
}

void InputMapper::adopt(const bf3::host::PresentationFrame &p_frame) {
	if (!p_frame.valid || p_frame.own_curr.life <= life_) {
		return;
	}
	life_ = p_frame.own_curr.life;
	view_.yaw = wrap_yaw(sim::yaw_radians(p_frame.own_curr.yaw));
	view_.pitch = clamp_view_pitch(sim::pitch_radians(p_frame.own_curr.pitch));
	pose_ = p_frame.own_curr.target_pose;
	++adoptions_;
}

void InputMapper::reset_life() {
	life_ = 0;
}

bf3::host::InputSample InputMapper::sample() const {
	bf3::host::InputSample s;
	s.yaw = view_.yaw;
	s.pitch = view_.pitch;
	s.life = life_;
	s.jump_presses = jump_presses_;
	s.pose_request = bf3::host::PoseRequest::Set;
	s.pose = pose_;
	s.free_camera = free_camera_;
	if (!free_camera_) {
		s.move_forward = float(int(held(InputAction::Forward)) - int(held(InputAction::Back)));
		s.move_right = float(int(held(InputAction::Right)) - int(held(InputAction::Left)));
		s.held_buttons = held(InputAction::Sprint) ? sim::buttons::kSprint : 0u;
		vehicle_axes(s);
	}
	weapon_sample(s);
	vehicle_sample(s);
	if (!game_input_) {
		s.move_forward = 0.0f;
		s.move_right = 0.0f;
		s.held_buttons &= sim::weapons::weapon_buttons::kFireModeMask;
	}
	return s;
}

Vector3 InputMapper::free_move() const {
	if (!free_camera_) {
		return Vector3();
	}
	return Vector3(float(int(held(InputAction::Right)) - int(held(InputAction::Left))), float(int(held(InputAction::Up)) - int(held(InputAction::Down))),
			float(int(held(InputAction::Forward)) - int(held(InputAction::Back))));
}

}

#include "bf3/sim/weapons/weapon_input.h"

namespace bf3::godot_side {

namespace {

struct WeaponActionKey {
	InputMapper::WeaponAction action;
	const char *name;
	Key key;
	MouseButton button;
};

// STAND-IN: keys for a session without GameSettings, which rebinds the others from the install; K (kit) and T (team)
// have no input concept and are openBF3's own. Settle: the spawn screen's kit and team selection.
constexpr WeaponActionKey kWeaponActions[] = {
	{ InputMapper::WeaponAction::Fire, "bf3_fire", KEY_NONE, MOUSE_BUTTON_LEFT },
	{ InputMapper::WeaponAction::Ads, "bf3_ads", KEY_NONE, MOUSE_BUTTON_RIGHT },
	{ InputMapper::WeaponAction::Reload, "bf3_reload", KEY_R, MOUSE_BUTTON_NONE },
	{ InputMapper::WeaponAction::Primary, "bf3_primary", KEY_1, MOUSE_BUTTON_NONE },
	{ InputMapper::WeaponAction::Sidearm, "bf3_sidearm", KEY_2, MOUSE_BUTTON_NONE },
	{ InputMapper::WeaponAction::Grenade, "bf3_grenade", KEY_G, MOUSE_BUTTON_NONE },
	{ InputMapper::WeaponAction::Knife, "bf3_knife", KEY_F, MOUSE_BUTTON_NONE },
	{ InputMapper::WeaponAction::FireMode, "bf3_fire_mode", KEY_B, MOUSE_BUTTON_NONE },
	{ InputMapper::WeaponAction::Kit, "bf3_kit", KEY_K, MOUSE_BUTTON_NONE },
	{ InputMapper::WeaponAction::Team, "bf3_team", KEY_T, MOUSE_BUTTON_NONE },
};
static_assert(sizeof(kWeaponActions) / sizeof(kWeaponActions[0]) == InputMapper::kWeaponActionCount);

// STAND-IN: the wheel's slot order and the gadget key's cycle over slots 4, 5 and 2. Settle: a note on BF3's weapon
// cycle and gadget key order.
constexpr uint8_t kWheelSlots[] = { 0, 1, 2, 4, 5, 6, 7 };
constexpr uint8_t kGadgetCycle[] = { 4, 5, 2 };

}

const char *InputMapper::weapon_action_name(WeaponAction p_action) {
	const size_t i = size_t(p_action);
	return i < kWeaponActionCount ? kWeaponActions[i].name : "bf3_unknown";
}

void InputMapper::enable_weapons(bool p_on) {
	weapon_.enabled = p_on;
	if (!p_on || weapon_.installed) {
		return;
	}
	InputMap *map = InputMap::get_singleton();
	for (const WeaponActionKey &a : kWeaponActions) {
		if (map->has_action(a.name)) {
			continue;
		}
		map->add_action(a.name);
		if (a.key != KEY_NONE) {
			Ref<InputEventKey> key;
			key.instantiate();
			key->set_physical_keycode(a.key);
			map->action_add_event(a.name, key);
		} else {
			Ref<InputEventMouseButton> mb;
			mb.instantiate();
			mb->set_button_index(a.button);
			map->action_add_event(a.name, mb);
		}
	}
	weapon_.installed = true;
}

void InputMapper::set_weapons_allowed(bool p_allowed) {
	if (weapon_.allowed && !p_allowed) {
		weapon_.held.fill(false);
		weapon_.ads_latched = false;
		weapon_.reload_until_ns = 0;
	}
	weapon_.allowed = p_allowed;
}

void InputMapper::set_weapon_slots(uint8_t p_active, uint8_t p_pending, uint16_t p_selectable) {
	weapon_.active = p_active;
	weapon_.pending = p_pending;
	weapon_.filled = p_selectable;

	if (weapon_.wanted != 0xFF &&
			(weapon_.wanted == p_active || weapon_.wanted == p_pending ||
					(p_selectable & (1u << weapon_.wanted)) == 0)) {
		weapon_.wanted = 0xFF;
	}
}

void InputMapper::set_quick_throw(uint8_t p_slot, uint16_t p_switch_back_from) {
	weapon_.quick_slot = p_slot;
	weapon_.quick_back_from = p_switch_back_from;
}

void InputMapper::set_quick_release(bool p_by_flow, bool p_ended) {
	weapon_.quick_by_flow = p_by_flow;
	if (p_by_flow && p_ended && weapon_.quick && weapon_.quick_held && weapon_.active == weapon_.quick_slot &&
			weapon_.pending == 0xFF) {
		const uint8_t back = weapon_.quick_back;
		weapon_.quick = false;
		weapon_.quick_held = false;
		weapon_.quick_back = 0xFF;
		if (back != 0xFF) {
			select_weapon(back);
		}
	}
}

void InputMapper::set_active_weapon(sim::weapons::WeaponPhase p_phase, int32_t p_magazine, int32_t p_reserve) {
	if (!weapon_.quick) {
		return;
	}
	const bool on = weapon_.active == weapon_.quick_slot && weapon_.pending == 0xFF;
	if (on && p_phase == sim::weapons::WeaponPhase::Holding) {
		weapon_.quick_held = true;
		return;
	}
	if (on && weapon_.quick_held && !weapon_.quick_by_flow && p_phase == sim::weapons::WeaponPhase::Ready &&
			(p_magazine > 0 || p_reserve <= 0)) {
		const uint8_t back = weapon_.quick_back;
		weapon_.quick = false;
		weapon_.quick_held = false;
		weapon_.quick_back = 0xFF;
		if (back != 0xFF) {
			select_weapon(back);
		}
		return;
	}
	if (!on && weapon_.pending != weapon_.quick_slot && weapon_.wanted != weapon_.quick_slot) {
		weapon_.quick = false;
		weapon_.quick_held = false;
		weapon_.quick_back = 0xFF;
	}
}

bool InputMapper::slot_selectable(uint8_t p_slot) const {
	return p_slot < sim::weapons::kMaxWeaponSlots && (weapon_.filled == 0 || (weapon_.filled & (1u << p_slot)) != 0);
}

void InputMapper::select_weapon(uint8_t p_slot) {
	if (slot_selectable(p_slot)) {
		weapon_.wanted = p_slot;
	}
}

uint8_t InputMapper::next_gadget_slot() const {
	constexpr size_t n = sizeof(kGadgetCycle);
	if (weapon_.filled == 0) {
		return 2;
	}
	const uint8_t from =
			weapon_.wanted != 0xFF ? weapon_.wanted : (weapon_.pending != 0xFF ? weapon_.pending : weapon_.active);
	size_t at = n - 1;
	for (size_t i = 0; i < n; ++i) {
		if (kGadgetCycle[i] == from) {
			at = i;
		}
	}
	for (size_t step = 1; step <= n; ++step) {
		const uint8_t s = kGadgetCycle[(at + step) % n];
		if ((weapon_.filled & (1u << s)) != 0) {
			return s;
		}
	}
	return 2;
}

void InputMapper::cycle_weapon(int p_direction) {
	constexpr int n = int(sizeof(kWheelSlots));
	const uint8_t from = weapon_.wanted != 0xFF ? weapon_.wanted : (weapon_.pending != 0xFF ? weapon_.pending : weapon_.active);
	int at = 0;
	for (int i = 0; i < n; ++i) {
		if (kWheelSlots[i] == from) {
			at = i;
		}
	}
	for (int step = 1; step <= n; ++step) {
		const uint8_t s = kWheelSlots[size_t(((at + p_direction * step) % n + n) % n)];
		if ((weapon_.filled & (1u << s)) != 0) {
			if (s != from) {
				weapon_.wanted = s;
			}
			return;
		}
	}
}

bool InputMapper::weapon_handle_event(const Ref<InputEvent> &p_event) {
	if (!weapon_.enabled) {
		return false;
	}
	if (const InputEventMouseButton *mb = Object::cast_to<InputEventMouseButton>(p_event.ptr())) {
		if (!captured_) {
			if (mb->is_pressed() && mb->get_button_index() == MOUSE_BUTTON_LEFT) {

				set_capture(true);
				weapon_.swallow_fire = true;
				++weapon_.swallowed_clicks;
			}
			return true;
		}
		if (!mb->is_pressed() || free_camera_) {
			return false;
		}
		if (p_event->is_action_pressed(weapon_action_name(WeaponAction::Fire), false, false)) {
			if ((weapon_.allowed || vehicle_.seated) && !weapon_.swallow_fire && !tdm_.rose_open) {
				++weapon_.fire_presses;
			}
		} else if (mb->get_button_index() == MOUSE_BUTTON_WHEEL_UP && weapon_.allowed) {
			cycle_weapon(-1);
		} else if (mb->get_button_index() == MOUSE_BUTTON_WHEEL_DOWN && weapon_.allowed) {
			cycle_weapon(1);
		}
	} else if (const InputEventKey *key = Object::cast_to<InputEventKey>(p_event.ptr())) {
		if (key->is_pressed() && !key->is_echo() && key->get_keycode() == KEY_ESCAPE) {

			weapon_.held.fill(false);
			weapon_.ads_latched = false;
			weapon_.reload_until_ns = 0;
			return false;
		}
	}
	if (!captured_) {
		return false;
	}
	const bool mouse = Object::cast_to<InputEventMouseButton>(p_event.ptr()) != nullptr;
	for (const WeaponActionKey &a : kWeaponActions) {
		if ((mouse && a.action == WeaponAction::Fire) || !p_event->is_action_pressed(a.name, false, false)) {
			continue;
		}
		if (a.action == WeaponAction::Fire && weapon_.swallow_fire) {
			continue;
		}
		if (a.action == WeaponAction::Ads) {
			weapon_.ads_latched = !hold_to_zoom && weapon_.allowed && !free_camera_ && !weapon_.ads_latched;
			continue;
		}
		script_press(a.action);
	}
	return false;
}

void InputMapper::script_hold(WeaponAction p_action, bool p_held) {
	if (size_t(p_action) < kWeaponActionCount) {
		weapon_.held[size_t(p_action)] = p_held;
	}
}

void InputMapper::script_press(WeaponAction p_action) {
	switch (p_action) {
		case WeaponAction::Fire:
			if ((weapon_.allowed || vehicle_.seated) && !free_camera_) {
				++weapon_.fire_presses;
			}
			break;
		case WeaponAction::Reload:
			if (weapon_.allowed && !free_camera_) {
				weapon_.reload_until_ns = (weapon_.now_ns != 0 ? weapon_.now_ns : 1) + kReloadHoldNs;
			}
			break;
		case WeaponAction::Primary:
			select_weapon(0);
			break;
		case WeaponAction::Sidearm:
			select_weapon(1);
			break;
		case WeaponAction::Grenade:
			select_weapon(weapon_.quick_slot);
			if (weapon_.allowed && !free_camera_ && slot_selectable(weapon_.quick_slot) &&
					(weapon_.wanted == weapon_.quick_slot || weapon_.active == weapon_.quick_slot) && !weapon_.quick) {
				weapon_.quick = true;
				weapon_.quick_held = false;
				weapon_.quick_back =
						weapon_.active != weapon_.quick_slot && (weapon_.quick_back_from & (1u << weapon_.active)) != 0
						? weapon_.active
						: uint8_t(0xFF);
			}
			break;
		case WeaponAction::Knife:
			// STAND-IN: the melee key selects the knife slot; no quick melee from another weapon is run.
			// Settle: notes R16-WH-melee A2, the quick switch rule (UseQuickSwitch, FireAndSwitchBackToPrev).
			select_weapon(7);
			break;
		case WeaponAction::FireMode:
			if (weapon_.allowed && !free_camera_) {
				weapon_.mode_counter = uint8_t((weapon_.mode_counter + 1u) & 3u);
			}
			break;
		case WeaponAction::Kit:
			++weapon_.kit_presses;
			break;
		case WeaponAction::Team:
			++weapon_.team_presses;
			break;
		default:
			break;
	}
}

void InputMapper::script_select(uint8_t p_slot) {
	if (p_slot == 0xFF) {
		weapon_.wanted = 0xFF;
	} else {
		select_weapon(p_slot);
	}
}

uint32_t InputMapper::take_kit_presses() {
	const uint32_t n = weapon_.kit_presses;
	weapon_.kit_presses = 0;
	return n;
}

uint32_t InputMapper::take_team_presses() {
	const uint32_t n = weapon_.team_presses;
	weapon_.team_presses = 0;
	return n;
}

void InputMapper::weapon_frame(const bf3::host::PresentationFrame &p_frame, uint64_t p_now_ns) {
	if (!weapon_.enabled) {
		return;
	}
	weapon_.frame = &p_frame;
	weapon_.now_ns = p_now_ns;
	if (life_ != weapon_.life) {

		weapon_.life = life_;
		weapon_.ads_latched = false;
		weapon_.wanted = 0xFF;
		weapon_.quick = false;
		weapon_.quick_held = false;
		weapon_.quick_back = 0xFF;
	}
	if (scripted_) {
		return;
	}
	if (!captured_) {
		weapon_.held.fill(false);
		weapon_.ads_latched = false;
		return;
	}
	Input *in = Input::get_singleton();
	for (const WeaponActionKey &a : kWeaponActions) {
		weapon_.held[size_t(a.action)] = in->is_action_pressed(a.name);
	}
	weapon_.ads_key = weapon_.held[size_t(WeaponAction::Ads)];
	if (!hold_to_zoom) {
		weapon_.held[size_t(WeaponAction::Ads)] = weapon_.ads_latched;
	}
	// INFERRED: while the rose is open the fire key fires nothing, and a fire key held into it waits for its release.
	// Settle: retail footage of fire held while the commo rose opens.
	if (tdm_.rose_open) {
		weapon_.swallow_fire = true;
	}
	if (weapon_.swallow_fire) {
		if (weapon_.held[size_t(WeaponAction::Fire)]) {
			weapon_.held[size_t(WeaponAction::Fire)] = false;
		} else {
			weapon_.swallow_fire = false;
		}
	}
}

void InputMapper::weapon_sample(bf3::host::InputSample &r_sample) const {
	if (!weapon_.enabled) {
		return;
	}
	if (weapon_.frame != nullptr) {
		bf3::host::set_view_sample(r_sample, *weapon_.frame, weapon_.now_ns);
	}
	r_sample.fire_presses = weapon_.fire_presses;
	sim::weapons::WeaponInput idle;
	idle.fire_mode_counter = weapon_.mode_counter;
	if (!scripted_ && !captured_ && DisplayServer::get_singleton()->get_name() != String("headless")) {
		r_sample.move_forward = 0.0f;
		r_sample.move_right = 0.0f;
		r_sample.held_buttons = sim::weapons::with_weapon_input(0u, idle);
		return;
	}
	if (!weapon_.allowed || free_camera_) {
		r_sample.held_buttons = sim::weapons::with_weapon_input(r_sample.held_buttons, idle);
		return;
	}
	sim::weapons::WeaponInput w;
	const bool quick_fire = weapon_.quick && weapon_.active == weapon_.quick_slot && weapon_.pending == 0xFF &&
			(weapon_.held[size_t(WeaponAction::Grenade)] || !weapon_.quick_held);
	w.fire = weapon_.held[size_t(WeaponAction::Fire)] || quick_fire;
	w.zoom = weapon_.held[size_t(WeaponAction::Ads)];
	// SOURCE: notes R16-WH-bipod B (EnterSupportedShootingAction is EIAFireCountermeasure, mapped from ConceptGearDown,
	// which copies ConceptZoom's key binding).
	w.supported_shooting = scripted_ ? weapon_.held[size_t(WeaponAction::Ads)] : weapon_.ads_key;
	w.reload = weapon_.held[size_t(WeaponAction::Reload)] || (weapon_.reload_until_ns != 0 && weapon_.now_ns < weapon_.reload_until_ns);
	w.fire_mode_counter = weapon_.mode_counter;
	w.select_slot = weapon_.wanted;
	r_sample.held_buttons = sim::weapons::with_weapon_input(r_sample.held_buttons, w);
}

}

namespace bf3::godot_side {

namespace {

struct TdmActionKey {
	InputMapper::TdmAction action;
	const char *name;
	Key key;
	Key key2;
};

// STAND-IN: keys for a session without GameSettings; the kit keys 1 to 4 and Q (spot) have no input concept and are
// never rebound. Settle: the install's spawn screen and ConceptCommMenu1 bindings.
constexpr TdmActionKey kTdmActions[] = {
	{ InputMapper::TdmAction::Gadget, "bf3_gadget", KEY_3, KEY_NONE },
	{ InputMapper::TdmAction::Scoreboard, "bf3_scoreboard", KEY_TAB, KEY_NONE },
	{ InputMapper::TdmAction::Kit1, "bf3_kit_1", KEY_1, KEY_NONE },
	{ InputMapper::TdmAction::Kit2, "bf3_kit_2", KEY_2, KEY_NONE },
	{ InputMapper::TdmAction::Kit3, "bf3_kit_3", KEY_3, KEY_NONE },
	{ InputMapper::TdmAction::Kit4, "bf3_kit_4", KEY_4, KEY_NONE },
	{ InputMapper::TdmAction::WeaponLight, "bf3_weapon_light", KEY_T, KEY_NONE },
	{ InputMapper::TdmAction::Spot, "bf3_spot", KEY_Q, KEY_NONE },
};
static_assert(sizeof(kTdmActions) / sizeof(kTdmActions[0]) == InputMapper::kTdmActionCount);

}

const char *InputMapper::tdm_action_name(TdmAction p_action) {
	const size_t i = size_t(p_action);
	return i < kTdmActionCount ? kTdmActions[i].name : "bf3_unknown";
}

void InputMapper::enable_tdm(bool p_on) {
	tdm_.enabled = p_on;
	if (!p_on || tdm_.installed) {
		return;
	}
	InputMap *map = InputMap::get_singleton();
	for (const TdmActionKey &a : kTdmActions) {
		if (map->has_action(a.name)) {
			continue;
		}
		map->add_action(a.name);
		for (const Key k : { a.key, a.key2 }) {
			if (k == KEY_NONE) {
				continue;
			}
			Ref<InputEventKey> key;
			key.instantiate();
			key->set_physical_keycode(k);
			map->action_add_event(a.name, key);
		}
	}
	tdm_.installed = true;
}

void InputMapper::set_spawn_screen(bool p_up) {
	if (p_up && !tdm_.spawn_screen) {
		tdm_.kit = -1;
	}
	tdm_.spawn_screen = p_up;
}

bool InputMapper::scoreboard_held() const {
	if (!tdm_.enabled) {
		return false;
	}
	if (scripted_) {
		return tdm_.scoreboard_scripted;
	}
	return Input::get_singleton()->is_action_pressed(kTdmActions[size_t(TdmAction::Scoreboard)].name);
}

bool InputMapper::spot_held() const {
	if (!tdm_.enabled || tdm_.spawn_screen) {
		return false;
	}
	if (scripted_) {
		return tdm_.spot_scripted;
	}
	return captured_ && !free_camera_ &&
			Input::get_singleton()->is_action_pressed(kTdmActions[size_t(TdmAction::Spot)].name);
}

void InputMapper::set_rose_open(bool p_open) {
	if (p_open != tdm_.rose_open) {
		tdm_.rose_x = 0.0f;
		tdm_.rose_y = 0.0f;
	}
	tdm_.rose_open = p_open;
}

void InputMapper::script_rose_cursor(float p_x, float p_y) {
	const float r = std::sqrt(p_x * p_x + p_y * p_y);
	const float k = r > kRoseCursorRadius ? kRoseCursorRadius / r : 1.0f;
	tdm_.rose_x = p_x * k;
	tdm_.rose_y = p_y * k;
}

int InputMapper::take_kit() {
	const int k = tdm_.kit;
	tdm_.kit = -1;
	return k;
}

void InputMapper::script_press(TdmAction p_action) {
	switch (p_action) {
		case TdmAction::Gadget:
			if (!tdm_.spawn_screen) {
				select_weapon(next_gadget_slot());
			} else {
				tdm_.kit = 2;
			}
			break;
		case TdmAction::Kit1:
		case TdmAction::Kit2:
		case TdmAction::Kit3:
		case TdmAction::Kit4:
			if (tdm_.spawn_screen) {
				tdm_.kit = int(p_action) - int(TdmAction::Kit1);
			} else if (p_action == TdmAction::Kit3) {
				select_weapon(2);
			}
			break;
		case TdmAction::WeaponLight:
			if (!tdm_.spawn_screen) {
				// INFERRED: the light toggle is the client's own and is kept across lives.
				// Settle: retail footage of a respawn after switching the flashlight off.
				tdm_.weapon_light = !tdm_.weapon_light;
			}
			break;
		default:
			break;
	}
}

void InputMapper::script_hold(TdmAction p_action, bool p_held) {
	if (p_action == TdmAction::Scoreboard) {
		tdm_.scoreboard_scripted = p_held;
	}
	if (p_action == TdmAction::Spot) {
		tdm_.spot_scripted = p_held;
	}
}

bool InputMapper::tdm_handle_event(const Ref<InputEvent> &p_event) {
	if (!tdm_.enabled) {
		return false;
	}
	if (tdm_.spawn_screen) {
		if (const InputEventMouseButton *mb = Object::cast_to<InputEventMouseButton>(p_event.ptr())) {

			if (mb->is_pressed()) {
				++tdm_.consumed_clicks;
			}
			return true;
		}
		if (Object::cast_to<InputEventMouseMotion>(p_event.ptr()) != nullptr) {
			return true;
		}
		for (const TdmAction a : { TdmAction::Kit1, TdmAction::Kit2, TdmAction::Kit3, TdmAction::Kit4 }) {
			if (p_event->is_action_pressed(tdm_action_name(a), false, false)) {
				script_press(a);
				return true;
			}
		}
		return false;
	}
	if (captured_ && p_event->is_action_pressed(tdm_action_name(TdmAction::Gadget), false, false)) {
		script_press(TdmAction::Gadget);
	}
	if (captured_ && p_event->is_action_pressed(tdm_action_name(TdmAction::WeaponLight), false, false)) {
		script_press(TdmAction::WeaponLight);
	}
	return false;
}

namespace {

struct IdkRow {
	godot::Key key;
	const char *idk;
};

constexpr IdkRow kIdkRows[] = {
	{ godot::KEY_BACKSPACE, "IDK_Backspace" },
	{ godot::KEY_TAB, "IDK_Tab" },
	{ godot::KEY_ENTER, "IDK_Enter" },
	{ godot::KEY_KP_ENTER, "IDK_NumpadEnter" },
	{ godot::KEY_PAUSE, "IDK_Pause" },
	{ godot::KEY_CAPSLOCK, "IDK_CapsLock" },
	{ godot::KEY_ESCAPE, "IDK_Escape" },
	{ godot::KEY_SPACE, "IDK_Space" },
	{ godot::KEY_PAGEUP, "IDK_PageUp" },
	{ godot::KEY_PAGEDOWN, "IDK_PageDown" },
	{ godot::KEY_END, "IDK_End" },
	{ godot::KEY_HOME, "IDK_Home" },
	{ godot::KEY_LEFT, "IDK_ArrowLeft" },
	{ godot::KEY_UP, "IDK_ArrowUp" },
	{ godot::KEY_RIGHT, "IDK_ArrowRight" },
	{ godot::KEY_DOWN, "IDK_ArrowDown" },
	{ godot::KEY_INSERT, "IDK_Insert" },
	{ godot::KEY_DELETE, "IDK_Delete" },
	{ godot::KEY_KP_MULTIPLY, "IDK_Multiply" },
	{ godot::KEY_KP_ADD, "IDK_Add" },
	{ godot::KEY_KP_SUBTRACT, "IDK_Subtract" },
	{ godot::KEY_KP_PERIOD, "IDK_Decimal" },
	{ godot::KEY_KP_DIVIDE, "IDK_Divide" },
	{ godot::KEY_SEMICOLON, "IDK_Semicolon" },
	{ godot::KEY_EQUAL, "IDK_Equals" },
	{ godot::KEY_COMMA, "IDK_Comma" },
	{ godot::KEY_MINUS, "IDK_Minus" },
	{ godot::KEY_PERIOD, "IDK_Period" },
	{ godot::KEY_SLASH, "IDK_Slash" },
	{ godot::KEY_QUOTELEFT, "IDK_Grave" },
	{ godot::KEY_BRACKETLEFT, "IDK_LeftBracket" },
	{ godot::KEY_BACKSLASH, "IDK_Backslash" },
	{ godot::KEY_BRACKETRIGHT, "IDK_RightBracket" },
	{ godot::KEY_APOSTROPHE, "IDK_Apostrophe" },
};

struct ModifierRow {
	godot::Key key;
	const char *left;
	const char *right;
};

constexpr ModifierRow kModifierRows[] = {
	{ godot::KEY_SHIFT, "IDK_LeftShift", "IDK_RightShift" },
	{ godot::KEY_CTRL, "IDK_LeftCtrl", "IDK_RightCtrl" },
	{ godot::KEY_ALT, "IDK_LeftAlt", "IDK_RightAlt" },
};

}

std::string ui_idk_of_key(godot::Key p_key, godot::KeyLocation p_location) {
	for (const ModifierRow &r : kModifierRows) {
		if (r.key == p_key) {
			return p_location == godot::KEY_LOCATION_RIGHT ? r.right : r.left;
		}
	}
	const int64_t k = int64_t(p_key);
	if (k >= int64_t(godot::KEY_A) && k <= int64_t(godot::KEY_Z)) {
		return "IDK_" + std::string(1, char('A' + (k - int64_t(godot::KEY_A))));
	}
	if (k >= int64_t(godot::KEY_0) && k <= int64_t(godot::KEY_9)) {
		return "IDK_" + std::string(1, char('0' + (k - int64_t(godot::KEY_0))));
	}
	if (k >= int64_t(godot::KEY_F1) && k <= int64_t(godot::KEY_F15)) {
		return "IDK_F" + std::to_string(1 + (k - int64_t(godot::KEY_F1)));
	}
	if (k >= int64_t(godot::KEY_KP_0) && k <= int64_t(godot::KEY_KP_9)) {
		return "IDK_Numpad" + std::to_string(k - int64_t(godot::KEY_KP_0));
	}
	for (const IdkRow &r : kIdkRows) {
		if (r.key == p_key) {
			return r.idk;
		}
	}
	return {};
}

std::string_view ui_idb_of_button(godot::MouseButton p_button) {
	switch (p_button) {
		case godot::MOUSE_BUTTON_LEFT:
			return "IDB_Button_0";
		case godot::MOUSE_BUTTON_RIGHT:
			return "IDB_Button_1";
		case godot::MOUSE_BUTTON_MIDDLE:
			return "IDB_Button_2";
		default:
			return {};
	}
}

godot::Key key_of_ui_idk(std::string_view p_idk) {
	if (!p_idk.starts_with("IDK_")) {
		return godot::KEY_NONE;
	}
	const std::string_view n = p_idk.substr(4);
	const auto digits = [](std::string_view p_text) {
		return !p_text.empty() && p_text.size() <= 2 &&
				std::all_of(p_text.begin(), p_text.end(), [](char c) { return c >= '0' && c <= '9'; });
	};
	if (n.size() == 1 && n[0] >= 'A' && n[0] <= 'Z') {
		return godot::Key(int64_t(godot::KEY_A) + (n[0] - 'A'));
	}
	if (n.size() == 1 && n[0] >= '0' && n[0] <= '9') {
		return godot::Key(int64_t(godot::KEY_0) + (n[0] - '0'));
	}
	if (n.size() >= 2 && n[0] == 'F' && digits(n.substr(1))) {
		const int f = std::stoi(std::string(n.substr(1)));
		return f >= 1 && f <= 15 ? godot::Key(int64_t(godot::KEY_F1) + (f - 1)) : godot::KEY_NONE;
	}
	if (n.size() == 7 && n.starts_with("Numpad") && digits(n.substr(6))) {
		return godot::Key(int64_t(godot::KEY_KP_0) + (n[6] - '0'));
	}
	for (const IdkRow &r : kIdkRows) {
		if (p_idk == r.idk) {
			return r.key;
		}
	}
	for (const ModifierRow &r : kModifierRows) {
		if (p_idk == r.left || p_idk == r.right) {
			return r.key;
		}
	}
	return godot::KEY_NONE;
}

godot::KeyLocation key_location_of_ui_idk(std::string_view p_idk) {
	for (const ModifierRow &r : kModifierRows) {
		if (p_idk == r.left) {
			return godot::KEY_LOCATION_LEFT;
		}
		if (p_idk == r.right) {
			return godot::KEY_LOCATION_RIGHT;
		}
	}
	return godot::KEY_LOCATION_UNSPECIFIED;
}

godot::MouseButton button_of_ui_idb(std::string_view p_idb) {
	for (const godot::MouseButton b :
			{ godot::MOUSE_BUTTON_LEFT, godot::MOUSE_BUTTON_RIGHT, godot::MOUSE_BUTTON_MIDDLE }) {
		if (p_idb == ui_idb_of_button(b)) {
			return b;
		}
	}
	return godot::MOUSE_BUTTON_NONE;
}
}
