#include "godot_util.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

namespace bf3::godot_side {

using namespace godot;

String to_godot(const std::string &p_utf8) {
	return String::utf8(p_utf8.c_str(), static_cast<int64_t>(p_utf8.size()));
}

std::string to_std(const String &p_string) {
	const CharString cs = p_string.utf8();
	return std::string(cs.get_data(), static_cast<size_t>(cs.length()));
}

std::string user_arg_value(const char *p_name) {
	const PackedStringArray args = OS::get_singleton()->get_cmdline_user_args();
	const std::string prefix = std::string("--") + p_name + "=";
	for (int64_t i = 0; i < args.size(); ++i) {
		const std::string a = to_std(args[i]);
		if (a.rfind(prefix, 0) == 0) {
			return a.substr(prefix.size());
		}
	}
	return {};
}

godot::String unlock_list_config() {
	const std::string path = user_arg_value("unlock-list");
	return path.empty() ? godot::String(kUnlockListConfig) : to_godot(path);
}

bool has_user_arg(const char *p_name) {
	const PackedStringArray args = OS::get_singleton()->get_cmdline_user_args();
	const std::string flag = std::string("--") + p_name;
	for (int64_t i = 0; i < args.size(); ++i) {
		const std::string a = to_std(args[i]);
		if (a == flag || a.rfind(flag + "=", 0) == 0) {
			return true;
		}
	}
	return false;
}

std::string player_name_arg() {
	const std::string name = user_arg_value("name");
	return name.empty() ? std::string("player") : name;
}

bool has_check_arg(const char *p_name) {
	if (!has_user_arg(p_name)) {
		return false;
	}
	if (!kBuildChecks) {
		const std::string why = ": this build has no checks (OPENBF3_BUILD_CHECKS=OFF); ignored";
		UtilityFunctions::push_error(to_godot(std::string("--") + p_name + why));
	}
	return kBuildChecks;
}

std::string engine_summary() {
	const Dictionary v = Engine::get_singleton()->get_version_info();
	const std::string hash = to_std(String(v["hash"]));
	const bool single = OS::get_singleton()->has_feature("single");
	return to_std(String(v["string"])) + " " + hash.substr(0, 9) + (single ? " single" : " double");
}

std::string rendering_summary() {
	const ProjectSettings *ps = ProjectSettings::get_singleton();
	const auto setting = [ps](const char *p_name) { return to_std(String(ps->get_setting_with_override(p_name))); };
	const auto on_off = [ps](const char *p_name) {
		return bool(ps->get_setting_with_override(p_name)) ? std::string("on") : std::string("off");
	};
	const RenderingServer *rs = RenderingServer::get_singleton();
	const std::string driver = rs != nullptr ? to_std(rs->get_current_rendering_driver_name()) : std::string();
	return "driver " + (driver.empty() ? std::string("none") : driver) +
			" (project: " + setting("rendering/rendering_device/driver") +
			", fallback to d3d12: " + on_off("rendering/rendering_device/fallback_to_d3d12") +
			", fallback to opengl3: " + on_off("rendering/rendering_device/fallback_to_opengl3") + ")";
}

}
