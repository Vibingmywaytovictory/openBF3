#pragma once

#include "bf3/render/look_environment.h"

#include <godot_cpp/classes/compositor_effect.hpp>
#include <godot_cpp/classes/render_data.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/projection.hpp>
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
	bool fit(godot::RenderingDevice &r_rd, const godot::Vector2i &p_size, bool p_half_res);
	void skip(const std::string &p_reason);
	godot::RID make_texture(godot::RenderingDevice &r_rd, int p_width, int p_height,
			godot::RenderingDevice::DataFormat p_format);
	void bind_frame(const bf3::render::LookAo &p_ao, const godot::Vector2i &p_target, const godot::Vector2i &p_full,
			const godot::Projection &p_current_projection, const float *p_inv_vp, const float *p_prev_vp,
			const float *p_cur_view, const float *p_prev_view);
	void build_uniform_sets(const godot::RID &p_depth, const godot::RID &p_color);

	mutable std::mutex mutex_;
	bf3::render::LookAo ao_;

	godot::RenderingDevice *rd_ = nullptr;
	godot::RID hbao_shader_, hbao_pipeline_;
	godot::RID pack_shader_, pack_pipeline_;
	godot::RID blur_h_shader_, blur_h_pipeline_;
	godot::RID blur_apply_shader_, blur_apply_pipeline_;
	godot::RID temporal_shader_, temporal_pipeline_;
	// STAND-IN: no SSAO blur shader exists here; retail's two post-compute 1D blur/dilate draws are omitted
	// (R18-VE-ao A3.2, Not found), a remaining blocker. Settle: the mode-4 blur/dilate draws and weights read.
	godot::RID ssao_shader_, ssao_pipeline_;
	godot::RID ssao_apply_shader_, ssao_apply_pipeline_;
	godot::RID clear_shader_, clear_pipeline_;
	godot::RID sampler_, linear_sampler_;
	godot::RID frame_buf_, random_buf_, ssao_random_buf_;
	godot::RID aoz_main_, mask_, aoz_full_, aoz_full2_;
	godot::RID ssao_tex_;
	godot::RID hist_aoz_[2], hist_count_[2];
	godot::RID set_hbao_, set_pack_, set_blur_h_, set_blur_apply_;
	godot::RID set_temporal_[2], set_ssao_, set_ssao_apply_, set_clear_aoz_[2], set_clear_count_[2];
	godot::RID cached_depth_, cached_color_;
	bool sets_valid_ = false;
	godot::PackedByteArray frame_bytes_;
	bool hist_used_[2] = { false, false };
	int hist_read_ = 0;
	godot::Vector2i size_;
	godot::Vector2i target_;
	bool target_half_res_ = true;
	bool failed_ = false;
	bool has_prev_camera_ = false;
	float prev_vp_[16] = {};
	float prev_view_[16] = {};
	std::atomic<uint64_t> frames_{ 0 };
	std::string error_;
	std::string skipped_;
};

}
