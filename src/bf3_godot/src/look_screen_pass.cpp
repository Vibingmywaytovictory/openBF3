#include "look_screen_pass.h"

#include "godot_util.h"
#include "ui_stage.h"

#include "bf3/core/util/format.h"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/rect2.hpp>
#include <godot_cpp/variant/vector3.hpp>
#include <godot_cpp/variant/vector4.hpp>

namespace bf3::godot_side {

using namespace godot;

namespace {

// SOURCE: notes R17-VE-post P1, P2 and their checker: after the curve and the colour grading, rgb x m with m the
// vignette, then + (grain - 0.5) x filmGrainColorScale, grain one channel at uv x scale + offset.
// INFERRED: Godot's tonemapped and graded canvas stands for BF3's tonemap output. Settle: a retail frame against ours.
const char *kScreenShader = R"(shader_type canvas_item;
render_mode unshaded, blend_disabled;
uniform sampler2D screen : hint_screen_texture, filter_nearest;
uniform sampler2D grain_nearest : filter_nearest, repeat_enable;
uniform sampler2D grain_linear : filter_linear, repeat_enable;
uniform bool vignette_on = false;
uniform vec3 vignette_params = vec3(2.0, 2.0, 1.0);
uniform vec4 vignette_color = vec4(0.0);
uniform bool grain_on = false;
uniform bool grain_filtered = false;
uniform vec4 grain_scale_offset = vec4(1.0, 1.0, 0.0, 0.0);
uniform vec3 grain_color = vec3(0.0);
void fragment() {
	vec3 c = texture(screen, SCREEN_UV).rgb;
	if (vignette_on) {
		vec2 r = (SCREEN_UV - 0.5) * vignette_params.xy;
		float w = pow(dot(r, r), vignette_params.z) * vignette_color.w;
		c *= vec3(1.0) + w * (vignette_color.rgb - vec3(1.0));
	}
	if (grain_on) {
		vec2 uv = SCREEN_UV * grain_scale_offset.xy + grain_scale_offset.zw;
		float g = (grain_filtered ? texture(grain_linear, uv).r : texture(grain_nearest, uv).r) - 0.5;
		c += g * grain_color;
	}
	COLOR = vec4(c, 1.0);
}
)";

}

LookScreenPass::~LookScreenPass() {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr && item_.is_valid()) {
		rs->free_rid(item_);
	}
}

void LookScreenPass::build(Node *p_parent) {
	parent_ = p_parent;
	Ref<Shader> shader;
	shader.instantiate();
	shader->set_code(to_godot(kScreenShader));
	material_.instantiate();
	material_->set_shader(shader);
	layer_ = memnew(CanvasLayer);
	layer_->set_name("LookScreen");
	layer_->set_layer(kLookScreenLayer);
	p_parent->add_child(layer_);
	RenderingServer *rs = RenderingServer::get_singleton();
	item_ = rs->canvas_item_create();
	rs->canvas_item_set_parent(item_, layer_->get_canvas());
	rs->canvas_item_set_material(item_, material_->get_rid());
}

void LookScreenPass::apply(
		const render::LookPost &p_post, const RID &p_grain, const std::array<uint32_t, 2> &p_grain_size) {
	if (layer_ == nullptr) {
		return;
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	const Vector2 size = ui_window_rect(parent_).size;
	if (size != covered_) {
		rs->canvas_item_clear(item_);
		rs->canvas_item_add_rect(item_, Rect2(Vector2(), size), Color(1, 1, 1, 1));
		covered_ = size;
	}
	const bool grain = !grain_off_ && p_post.grain && p_grain.is_valid() && p_grain_size[0] > 0 && p_grain_size[1] > 0;
	// SOURCE: notes R17-VE-post P2 checker: scale = screen-to-texture size ratio x TextureScale; RandomEnable adds a
	// per-frame offset uniform in [0, 1) over that scale and flips each axis's sign at random.
	Vector2 scale = grain ? Vector2(size.x / float(p_grain_size[0]) * p_post.grain_texture_scale[0],
									size.y / float(p_grain_size[1]) * p_post.grain_texture_scale[1])
						  : Vector2();
	Vector2 offset;
	if (grain && p_post.grain_random) {
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		std::bernoulli_distribution flip(0.5);
		offset = Vector2(unit(random_) / scale.x, unit(random_) / scale.y);
		scale.x = flip(random_) ? -scale.x : scale.x;
		scale.y = flip(random_) ? -scale.y : scale.y;
	}
	const std::array<float, 17> values{ p_post.vignette ? 1.0f : 0.0f, p_post.vignette_params[0],
		p_post.vignette_params[1], p_post.vignette_params[2], p_post.vignette_color[0], p_post.vignette_color[1],
		p_post.vignette_color[2], p_post.vignette_color[3], grain ? 1.0f : 0.0f, p_post.grain_linear ? 1.0f : 0.0f,
		scale.x, scale.y, offset.x, offset.y, p_post.grain_color[0], p_post.grain_color[1], p_post.grain_color[2] };
	if (sent_ && *sent_ == values && grain_ == p_grain) {
		return;
	}
	sent_ = values;
	grain_ = p_grain;
	grain_size_ = grain ? p_grain_size : std::array<uint32_t, 2>{};
	shown_ = p_post.vignette || grain;
	// WHY: a CanvasLayer's visibility reaches its child nodes, not a canvas item made on its canvas through the server.
	rs->canvas_item_set_visible(item_, shown_ && !hidden_);
	material_->set_shader_parameter("vignette_on", p_post.vignette);
	material_->set_shader_parameter("vignette_params",
			Vector3(p_post.vignette_params[0], p_post.vignette_params[1], p_post.vignette_params[2]));
	material_->set_shader_parameter("vignette_color",
			Vector4(p_post.vignette_color[0], p_post.vignette_color[1], p_post.vignette_color[2],
					p_post.vignette_color[3]));
	material_->set_shader_parameter("grain_on", grain);
	if (!grain) {
		return;
	}
	material_->set_shader_parameter("grain_filtered", p_post.grain_linear);
	material_->set_shader_parameter(p_post.grain_linear ? "grain_linear" : "grain_nearest", p_grain);
	material_->set_shader_parameter("grain_scale_offset", Vector4(scale.x, scale.y, offset.x, offset.y));
	material_->set_shader_parameter(
			"grain_color", Vector3(p_post.grain_color[0], p_post.grain_color[1], p_post.grain_color[2]));
}

void LookScreenPass::set_hidden(bool p_hidden) {
	hidden_ = p_hidden;
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr && item_.is_valid()) {
		rs->canvas_item_set_visible(item_, shown_ && !hidden_);
	}
}

std::string LookScreenPass::describe() const {
	if (!sent_) {
		return "screen pass not applied";
	}
	const std::array<float, 17> &v = *sent_;
	std::string out = v[0] > 0.5f
			? core::fmt("screen pass vignette on: scale %.4f %.4f exponent %.4f colour %.4f %.4f "
						"%.4f opacity %.4f",
					  double(v[1]), double(v[2]), double(v[3]), double(v[4]), double(v[5]), double(v[6]), double(v[7]))
			: std::string("screen pass vignette off");
	if (v[8] > 0.5f) {
		out += core::fmt(", grain on: %ux%u texture, colour scale %.4f %.4f %.4f", grain_size_[0], grain_size_[1],
				double(v[14]), double(v[15]), double(v[16]));
	} else {
		out += ", grain off";
	}
	return out + (hidden_ ? " (hidden)" : "");
}
}
