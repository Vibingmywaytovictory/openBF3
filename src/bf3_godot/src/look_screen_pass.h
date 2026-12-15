#pragma once

#include "bf3/render/look_environment.h"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <random>
#include <string>

namespace godot {
class CanvasLayer;
class Node;
class ShaderMaterial;
}

namespace bf3::godot_side {

// WHY: below the game UI (layer 1) and the menu grade (layer 0), so BF3's HUD and menus are not vignetted.
inline constexpr int32_t kLookScreenLayer = -1;

class LookScreenPass {
public:
	LookScreenPass() = default;
	~LookScreenPass();
	LookScreenPass(const LookScreenPass &) = delete;
	LookScreenPass &operator=(const LookScreenPass &) = delete;

	void build(godot::Node *p_parent);
	void apply(const bf3::render::LookPost &p_post, const godot::RID &p_grain,
			const std::array<uint32_t, 2> &p_grain_size);
	void set_hidden(bool p_hidden);
	void set_grain_off(bool p_off) { grain_off_ = p_off; }
	std::string describe() const;

private:
	godot::Node *parent_ = nullptr;
	godot::CanvasLayer *layer_ = nullptr;
	godot::Ref<godot::ShaderMaterial> material_;
	godot::RID item_;
	godot::Vector2 covered_;
	std::optional<std::array<float, 17>> sent_;
	godot::RID grain_;
	std::array<uint32_t, 2> grain_size_{};
	bool shown_ = false;
	bool hidden_ = false;
	bool grain_off_ = false;
	// STAND-IN: a fixed-seed mt19937 for the grain's per-frame random offset and flips. Settle: the engine's random
	// source for them (notes R17-VE-post P2 checker, not traced).
	std::mt19937 random_{ 0x5eed };
};

}
