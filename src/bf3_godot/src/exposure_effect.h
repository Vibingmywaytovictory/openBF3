#pragma once

#include "bf3/render/look_bloom.h"
#include "bf3/render/look_exposure.h"

#include <godot_cpp/classes/compositor_effect.hpp>
#include <godot_cpp/classes/render_data.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

namespace godot {
class RenderingDevice;
}

namespace bf3::godot_side {

struct ExposureReading {
	bf3::render::ExposureState state;
	uint64_t frames = 0;
};

class Bf3ExposureEffect : public godot::CompositorEffect {
	GDCLASS(Bf3ExposureEffect, godot::CompositorEffect)

public:
	Bf3ExposureEffect();
	~Bf3ExposureEffect() override;

	void set_exposure(const bf3::render::LookExposure &p_exposure);
	void set_post(const bf3::render::LookExposure &p_exposure, const bf3::render::LookBloomPlan &p_bloom,
			const bf3::render::LookExposureMeterSource &p_meter, bool p_metering_enabled, float p_fixed_exposure);
	void reset();
	std::optional<ExposureReading> read() const;
	std::string error() const;
	void release();

	void _render_callback(int32_t p_effect_callback_type, godot::RenderData *p_render_data) override;

protected:
	static void _bind_methods() {}
	void _notification(int p_what);

private:
	bool create(godot::RenderingDevice &r_rd);
	bool fit(godot::RenderingDevice &r_rd, const godot::Vector2i &p_size);
	godot::RID make_texture(godot::RenderingDevice &r_rd, int p_width, int p_height,
			godot::RenderingDevice::DataFormat p_format);
	void build_uniform_sets(const godot::RID &p_color);
	void skip(const std::string &p_reason);

	mutable std::mutex mutex_;
	bf3::render::LookExposure exposure_;
	bf3::render::LookBloomPlan bloom_;
	bf3::render::LookExposureMeterSource meter_;
	bool metering_enabled_ = true;
	float fixed_exposure_ = 1.0f;
	bool reset_pending_ = true;

	godot::RenderingDevice *rd_ = nullptr;
	godot::RID downsample_shader_, downsample_pipeline_;
	godot::RID quarter_shader_, quarter_pipeline_;
	godot::RID combine_shader_, combine_pipeline_;
	godot::RID blur_shader_, blur_pipeline_;
	godot::RID fused_shader_, fused_pipeline_;
	godot::RID composite_shader_, composite_pipeline_;
	godot::RID reduce_pass0_shader_, reduce_pass0_pipeline_;
	godot::RID reduce_box_shader_, reduce_box_pipeline_;
	godot::RID finish_shader_, finish_pipeline_;
	godot::RID clear_shader_, clear_pipeline_;
	godot::RID state_buf_, linear_sampler_;
	godot::RID bloom_tex_[8], bloom_scratch_[8];
	godot::RID reduce_tex_[8];
	godot::RID reduce_state_, ring_tex_[4];
	godot::RID set_down_color_, set_quarter_color_;
	godot::RID set_down_level_[8], set_combine_[8], set_blur_h_[8], set_blur_v_[8], set_fused_[8];
	godot::RID set_comp_[8];
	godot::RID set_red0_scene_, set_red0_bloom_[8], set_reduce_final_;
	godot::RID set_finish_[4], set_clear_[4];
	godot::RID cached_color_;
	bool sets_valid_ = false;
	bool ring_clear_pending_ = true;
	int ring_index_ = 0;
	godot::Vector2i size_;
	bool failed_ = false;
	std::string error_;
	std::string skipped_;
	std::optional<std::chrono::steady_clock::time_point> last_frame_;
};

}
