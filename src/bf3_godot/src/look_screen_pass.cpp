#include "look_screen_pass.h"

#include "godot_util.h"
#include "ui_stage.h"

#include "bf3/core/util/format.h"
#include "bf3/render/screen_effect.h"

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

ScreenEffectPass::~ScreenEffectPass() {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr && item_.is_valid()) {
		rs->free_rid(item_);
	}
}

void ScreenEffectPass::build(Node *p_parent) {
	parent_ = p_parent;
	material_.instantiate();
	layer_ = memnew(CanvasLayer);
	layer_->set_name("LookScreenEffect");
	layer_->set_layer(kLookScreenLayer);
	p_parent->add_child(layer_);
	RenderingServer *rs = RenderingServer::get_singleton();
	item_ = rs->canvas_item_create();
	rs->canvas_item_set_parent(item_, layer_->get_canvas());
	rs->canvas_item_set_material(item_, material_->get_rid());
	rs->canvas_item_set_visible(item_, false);
}

void ScreenEffectPass::draw_quads(const Vector2 &p_size) {
	RenderingServer *rs = RenderingServer::get_singleton();
	rs->canvas_item_clear(item_);
	const std::vector<render::LookScreenQuad> quads = render::look_screen_effect_quads(pass_);
	PackedInt32Array indices;
	PackedVector2Array points, uvs;
	PackedColorArray colors;
	for (size_t q = 0; q < quads.size(); ++q) {
		const int32_t base = int32_t(points.size());
		for (size_t k = 0; k < 4; ++k) {
			const render::LookScreenQuad &quad = quads[q];
			points.push_back(Vector2((quad.clip[k][0] * 0.5f + 0.5f) * p_size.x, (0.5f - quad.clip[k][1] * 0.5f) * p_size.y));
			uvs.push_back(Vector2(quad.uv[k][0], quad.uv[k][1]));
			colors.push_back(Color(quad.opacity[k], quad.opacity[k], quad.opacity[k], 1.0f));
		}
		indices.push_back(base);
		indices.push_back(base + 1);
		indices.push_back(base + 2);
		indices.push_back(base);
		indices.push_back(base + 2);
		indices.push_back(base + 3);
	}
	rs->canvas_item_add_triangle_array(item_, indices, points, colors, uvs);
	drawn_ = true;
	covered_ = p_size;
	drawn_turns_ = pass_.quarter_turns;
	drawn_type_ = pass_.frame_type;
	drawn_width_ = pass_.frame_width;
	drawn_outer_ = pass_.outer_opacity;
	drawn_inner_ = pass_.inner_opacity;
}

void ScreenEffectPass::apply(const render::LookScreenPass &p_pass, const render::ScreenEffectProgram *p_program,
		const std::vector<RID> &p_textures, float p_time, const Vector3 &p_view_dir, const Vector2 &p_effect_pos) {
	if (layer_ == nullptr) {
		return;
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	pass_ = p_pass;
	on_ = p_pass.on && p_program != nullptr;
	if (!on_) {
		program_ = nullptr;
		rs->canvas_item_set_visible(item_, false);
		return;
	}
	if (program_ != p_program || program_shader_ != p_program->shader) {
		Ref<Shader> shader;
		shader.instantiate();
		shader->set_code(to_godot(p_program->code));
		material_->set_shader(shader);
		program_ = p_program;
		program_shader_ = p_program->shader;
		covered_ = Vector2();
	}
	const Vector2 size = ui_window_rect(parent_).size;
	if (!drawn_ || size != covered_ || pass_.quarter_turns != drawn_turns_ || pass_.frame_type != drawn_type_ ||
			pass_.frame_width != drawn_width_ || pass_.outer_opacity != drawn_outer_ ||
			pass_.inner_opacity != drawn_inner_) {
		draw_quads(size);
	}
	for (size_t i = 0; i < p_program->textures.size() && i < p_textures.size(); ++i) {
		if (p_textures[i].is_valid()) {
			material_->set_shader_parameter(to_godot("t" + std::to_string(p_program->textures[i].slot)), p_textures[i]);
		}
	}
	material_->set_shader_parameter("screen_px", Vector2(size.x, size.y));
	const uint32_t external_slot = p_program->external_slot, view_slot = p_program->view_slot;
	// INFERRED: viewConstants packs cb2_0 = time and cb2_1 = screenSize.xy.
	// Settle: the ScreenEffect viewConstants writer traced (notes R17-VE-post P6).
	material_->set_shader_parameter(to_godot("cb" + std::to_string(view_slot) + "_0"), Vector4(p_time, 0, 0, 0));
	if (p_program->view_regs > 1) {
		material_->set_shader_parameter(to_godot("cb" + std::to_string(view_slot) + "_1"),
				Vector4(size.x, size.y, size.x, size.y));
	}
	if (p_program->view_regs > 21) {
		// STAND-IN: the transparent soft-fade endpoints, chosen so the screen overlay's fade factor is 1. Settle: the
		// screen pass's transparentStartAndEndAndClamp writer read (notes R17-VE-post P6).
		material_->set_shader_parameter(to_godot("cb" + std::to_string(view_slot) + "_21"), Vector4(1, 0, 1, 0));
	}
	std::vector<std::array<float, 4>> externals(p_program->external_regs, std::array<float, 4>{});
	for (const render::ScreenEffectExternalValue &e : p_program->externals) {
		std::array<float, 4> value{};
		switch (e.kind) {
		case render::ScreenEffectExternal::ViewDirection:
			value = { p_view_dir.x, p_view_dir.y, p_view_dir.z, 0.0f };
			break;
		case render::ScreenEffectExternal::Visibility:
			value = { p_pass.visibility, 0, 0, 0 };
			break;
		case render::ScreenEffectExternal::Params:
			value = { p_pass.params[0], p_pass.params[1], p_pass.params[2], p_pass.params[3] };
			break;
		case render::ScreenEffectExternal::EffectPos:
			value = { p_effect_pos.x, p_effect_pos.y, p_pass.visibility, 0 };
			break;
		case render::ScreenEffectExternal::Zero:
			break;
		}
		const uint32_t reg = e.offset / 16, first = (e.offset % 16) / 4;
		const uint32_t comps = std::min<uint32_t>(4, e.size / 4);
		if (reg < externals.size()) {
			for (uint32_t k = 0; k < comps && first + k < 4; ++k) {
				externals[reg][first + k] = value[k];
			}
		}
	}
	for (uint32_t r = 0; r < externals.size(); ++r) {
		material_->set_shader_parameter(to_godot("cb" + std::to_string(external_slot) + "_" + std::to_string(r)),
				Vector4(externals[r][0], externals[r][1], externals[r][2], externals[r][3]));
	}
	rs->canvas_item_set_visible(item_, !hidden_);
}

void ScreenEffectPass::set_hidden(bool p_hidden) {
	hidden_ = p_hidden;
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr && item_.is_valid()) {
		rs->canvas_item_set_visible(item_, on_ && !hidden_);
	}
}

std::string ScreenEffectPass::describe() const {
	if (!on_ || program_ == nullptr) {
		return "screen effect off";
	}
	static const char *kFrames[] = { "full frame", "single frame part", "single square frame part" };
	return core::fmt("screen effect on: %s (%s, width %.2f, %d turn(s), visibility %.2f)", program_->shader.c_str(),
			kFrames[std::clamp(pass_.frame_type, 0, 2)], double(pass_.frame_width), int(pass_.quarter_turns),
			double(pass_.visibility)) + (hidden_ ? " (hidden)" : "");
}
}
