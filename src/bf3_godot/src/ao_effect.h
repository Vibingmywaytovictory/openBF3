#pragma once

#include "bf3/render/look_environment.h"

#include <godot_cpp/classes/compositor_effect.hpp>
#include <godot_cpp/classes/render_data.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace godot {
class RenderingDevice;
}

namespace bf3::godot_side {

class Bf3AoEffect : public godot::CompositorEffect {
	GDCLASS(Bf3AoEffect, godot::CompositorEffect)

public:
	Bf3AoEffect();
	~Bf3AoEffect() override;

	void set_ao(const bf3::render::LookAo &p_ao);
	std::string error() const;
	std::string skipped() const;
	uint64_t frames() const { return frames_.load(std::memory_order_relaxed); }
	void release();

	void _render_callback(int32_t p_effect_callback_type, godot::RenderData *p_render_data) override;

protected:
	static void _bind_methods() {}
	void _notification(int p_what);

private:
	bool create(godot::RenderingDevice &r_rd);
	bool fit(godot::RenderingDevice &r_rd, const godot::Vector2i &p_size);
	void skip(const std::string &p_reason);

	mutable std::mutex mutex_;
	bf3::render::LookAo ao_;

	godot::RenderingDevice *rd_ = nullptr;
	godot::RID ao_shader_, ao_pipeline_;
	godot::RID apply_shader_, apply_pipeline_;
	godot::RID sampler_, ao_texture_;
	godot::Vector2i size_;
	bool failed_ = false;
	std::atomic<uint64_t> frames_{ 0 };
	std::string error_;
	std::string skipped_;
};

}
