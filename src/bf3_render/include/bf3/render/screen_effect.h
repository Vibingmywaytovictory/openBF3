#pragma once

#include "bf3/core/result.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/shader_database.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core {
class LevelMount;
}

namespace bf3::render {

// SOURCE: notes R17-VE-post P6 and its checker: the ScreenEffect shader's external constants receive the camera's
// view direction, the effect's visibility w, the ScreenEffectParams and the projected VE position.
enum class ScreenEffectExternal : uint8_t {
	ViewDirection,
	Visibility,
	Params,
	EffectPos,
	Zero,
};

struct ScreenEffectExternalValue {
	std::string name;
	uint32_t offset = 0;
	uint32_t size = 0;
	ScreenEffectExternal kind = ScreenEffectExternal::Zero;
};

struct ScreenEffectTexture {
	uint32_t slot = 0;
	std::string name;
	bool srgb = false;
};

struct ScreenEffectProgram {
	std::string shader;
	std::string code;
	std::vector<ScreenEffectTexture> textures;
	uint32_t external_regs = 0;
	uint32_t view_regs = 0;
	uint32_t external_slot = 1;
	uint32_t view_slot = 2;
	std::vector<ScreenEffectExternalValue> externals;
	uint8_t blend = 0;
};

// SOURCE: notes R17-VE-post P6 and its checker: the level's screen effect shader graph is translated into a Godot
// canvas_item shader: its pixel program sampled in screen space over P6's frame quad, its vertex program as vertex().
core::Result<ScreenEffectProgram> plan_screen_effect(
		const core::LevelMount &p_mount, const ShaderLookup &p_shaders, std::string_view p_shader);

}
