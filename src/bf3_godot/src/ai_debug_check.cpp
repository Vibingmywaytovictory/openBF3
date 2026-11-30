#include "ai_debug_check.h"

#include "ai_debug_view.h"
#include "godot_util.h"
#include "input_mapper.h"
#include "level_session.h"

#include "bf3/core/util/format.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <cmath>
#include <cstdlib>
#include <filesystem>

namespace bf3::godot_side {

using namespace godot;
using bf3::core::fmt;

namespace {

constexpr double kWaitSeconds = 240.0;
constexpr double kFocusPressSeconds = 1.0;
constexpr double kFocusSeconds = 1.5;
constexpr double kDriveSeconds = 1.5;
constexpr double kLaterSeconds = 4.0;
constexpr double kMeshSeconds = 1.5;
constexpr double kHiddenSeconds = 1.0;
constexpr float kCameraBack = 22.0f;
constexpr float kCameraUp = 14.0f;
constexpr int kColourSlack = 30;
constexpr size_t kLeastLinePixels = 100;
// WHY: the debugger's labels and panel lay a 45 % black back over the lines beneath them; only the green and cyan
// stay apart from the terrain's browns when dimmed so.
constexpr float kUnderLabel = 0.55f;

size_t line_pixels(const std::string &p_path) {
	Ref<Image> image = Image::load_from_file(String::utf8(p_path.c_str()));
	if (image.is_null()) {
		return 0;
	}
	image->convert(Image::FORMAT_RGB8);
	const PackedByteArray data = image->get_data();
	const uint8_t *p = data.ptr();
	constexpr int kColours[][4] = { { 51, 255, 77, 1 }, { 51, 230, 255, 1 }, { 255, 140, 26, 0 }, { 255, 230, 26, 0 } };
	size_t n = 0;
	for (int64_t i = 0; i + 2 < data.size(); i += 3) {
		bool hit = false;
		for (const auto &c : kColours) {
			for (const float scale : { 1.0f, c[3] != 0 ? kUnderLabel : 1.0f }) {
				hit = hit ||
						(std::abs(int(p[i]) - int(float(c[0]) * scale)) <= kColourSlack &&
								std::abs(int(p[i + 1]) - int(float(c[1]) * scale)) <= kColourSlack &&
								std::abs(int(p[i + 2]) - int(float(c[2]) * scale)) <= kColourSlack);
			}
		}
		n += hit ? 1u : 0u;
	}
	return n;
}

}

AiDebugCheck::AiDebugCheck(std::string p_shots) : shots_(std::move(p_shots)) {}

void AiDebugCheck::row(const std::string &p_name, bool p_pass, const std::string &p_detail) {
	++rows_;
	failures_ += p_pass ? 0 : 1;
	UtilityFunctions::print(
			String::utf8(("AI DEBUG ROW " + p_name + " " + (p_pass ? "PASS" : "FAIL") + " " + p_detail).c_str()));
}

void AiDebugCheck::next(Phase p_phase) {
	phase_ = p_phase;
	in_phase_ = 0.0;
}

std::string AiDebugCheck::shot(const AiDebugCheckInputs &p_in, const char *p_name) {
	const std::string path = shots_.empty() ? std::string() : shots_ + "/" + p_name + ".png";
	if (!path.empty() && p_in.shot && p_in.shot(path)) {
		UtilityFunctions::print(String::utf8(("AI DEBUG: capture " + path).c_str()));
		return path;
	}
	return {};
}

bool AiDebugCheck::follow(Bf3LevelSession &r_session, const AiDebugView &p_view) {
	const host::AiDebugVehicle *v = p_view.snapshot().vehicle(vehicle_);
	if (v != nullptr) {
		at_ = v->position;
		heading_ = std::atan2(v->forward[0], v->forward[2]);
	}
	const float pitch = -std::atan2(kCameraUp, kCameraBack);
	const float sy = std::sin(heading_), cy = std::cos(heading_);
	r_session.mapper().set_free_camera(true);
	r_session.mapper().script_view(heading_, pitch);
	r_session.cameras().set_free(true);
	r_session.cameras().place_free(
			Vector3(at_[0] - sy * kCameraBack, at_[1] + kCameraUp, at_[2] - cy * kCameraBack), heading_, pitch);
	return v != nullptr;
}

bool AiDebugCheck::step(Bf3LevelSession &r_session, const AiDebugCheckInputs &p_in, double p_delta) {
	t_ += p_delta;
	in_phase_ += p_delta;
	if (p_in.view == nullptr || !p_in.view->attached()) {
		row("attached", false, "--ai-debug made no AI debugger");
		next(Phase::Done);
		return true;
	}
	AiDebugView &view = *p_in.view;
	switch (phase_) {
		case Phase::Wait: {
			if (t_ > kWaitSeconds) {
				row("bot_driven_vehicle", false, fmt("no bot drove a hull on a path within %.0f s", kWaitSeconds));
				next(Phase::Done);
				return true;
			}
			const host::AiDebugSnapshot &s = view.snapshot();
			for (const host::AiDebugVehicle &v : s.vehicles) {
				const host::AiDebugBot *driver = v.bot_driven ? s.bot(v.driver) : nullptr;
				if (driver != nullptr && driver->drive.state == host::AiDriveState::Driving &&
						driver->drive.corner_count > 0) {
					vehicle_ = int(v.index);
					row("bot_driven_vehicle", true,
							fmt("v%d %s driven by #%u after %.1f s", vehicle_, v.name.c_str(), unsigned(driver->slot),
									t_));
					follow(r_session, view);
					next(Phase::Focus);
					break;
				}
			}
			return false;
		}
		case Phase::Focus:
			follow(r_session, view);
			if (in_phase_ >= kFocusPressSeconds && in_phase_ - p_delta < kFocusPressSeconds) {
				p_in.key(key_of_ui_idk(host::kAiDebugFocusKey), true);
			}
			if (in_phase_ >= kFocusSeconds) {
				row("focus_key", view.focus() == vehicle_,
						fmt("Shift+%s focused v%d, the hull in front of the camera is v%d",
								std::string(host::kAiDebugFocusKey.substr(4)).c_str(), view.focus(), vehicle_));
				view.set_focus(vehicle_);
				next(Phase::Drive);
			}
			return false;
		case Phase::Drive:
			follow(r_session, view);
			if (in_phase_ >= kDriveSeconds) {
				const std::string path = shot(p_in, "ai_debug_drive");
				row("lines", view.line_vertices() > 0, fmt("%zu line vertices", view.line_vertices()));
				bool scored = false;
				for (size_t i = 0; i < view.labels_shown(); ++i) {
					scored = scored || view.label_text(i).find("BBChange current") != std::string::npos;
				}
				row("labels", view.labels_shown() > 0 && scored,
						fmt("%zu labels, a BBChange line %s", view.labels_shown(), scored ? "shown" : "missing"));
				row("panel", view.panel_events() > 0, fmt("%zu events listed", view.panel_events()));
				row("capture_drive", !path.empty(), path);
				drive_pixels_ = path.empty() ? 0 : line_pixels(path);
				row("lines_drawn", drive_pixels_ >= kLeastLinePixels,
						fmt("%zu pixels of the path, corner, steer and control colours in the capture", drive_pixels_));
				next(Phase::Later);
			}
			return false;
		case Phase::Later:
			follow(r_session, view);
			if (in_phase_ >= kLaterSeconds) {
				const std::string path = shot(p_in, "ai_debug_drive_later");
				row("capture_later", !path.empty(), path);
				p_in.key(key_of_ui_idk(host::kAiDebugNavKey), false);
				next(Phase::Mesh);
			}
			return false;
		case Phase::Mesh:
			follow(r_session, view);
			if (in_phase_ >= kMeshSeconds) {
				const std::string path = shot(p_in, "ai_debug_vehicle_mesh");
				row("vehicle_mesh", view.nav() && view.nav_vertices() > 0,
						fmt("%s, %zu mesh line vertices", view.nav() ? "on" : "off", view.nav_vertices()));
				row("capture_mesh", !path.empty(), path);
				p_in.key(key_of_ui_idk(host::kAiDebugNavKey), false);
				p_in.key(key_of_ui_idk(host::kAiDebugToggleKey), false);
				next(Phase::Hidden);
			}
			return false;
		case Phase::Hidden:
			follow(r_session, view);
			if (in_phase_ >= kHiddenSeconds) {
				const std::string path = shot(p_in, "ai_debug_hidden");
				row("toggle_key", !view.shown(),
						fmt("%s hid the debugger: %s", std::string(host::kAiDebugToggleKey.substr(4)).c_str(),
								view.shown() ? "no" : "yes"));
				row("capture_hidden", !path.empty(), path);
				const size_t hidden = path.empty() ? drive_pixels_ : line_pixels(path);
				row("lines_hidden", 4 * hidden < drive_pixels_,
						fmt("%zu line-coloured pixels hidden against %zu shown", hidden, drive_pixels_));
				std::error_code ec;
				const bool exists = !view.log_path().empty() &&
						std::filesystem::exists(
								std::filesystem::path(std::u8string(view.log_path().begin(), view.log_path().end())),
								ec);
				row("log", exists && view.logged() > 0,
						fmt("%llu lines in %s", (unsigned long long)view.logged(), view.log_path().c_str()));
				next(Phase::Done);
				return true;
			}
			return false;
		case Phase::Done:
			return true;
	}
	return true;
}

}
