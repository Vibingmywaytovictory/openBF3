uniform int shader_class = 0;
uniform bool first_person = false;
uniform float fp_fov_override = 55.0;
uniform float fp_z_clip_scale = 0.25;
uniform bool soft_enabled = true;
uniform float self_lit_scale = 0.3;
uniform float emissive_scale = 0.125;
uniform int debug_view = 0;
uniform sampler2D base_atlas : source_color, filter_linear_mipmap, repeat_disable;
uniform sampler2D normal_atlas : hint_normal, filter_linear_mipmap, repeat_disable;
uniform sampler2D fx_params : filter_nearest, repeat_disable;
uniform sampler2D fx_particle_uvs : filter_nearest, repeat_disable;
uniform int fx_instance_base = 0;
#ifndef FX_OPAQUE
uniform sampler2D fx_depth : hint_depth_texture, filter_nearest, repeat_disable;
#endif

const int kFxParamsRowsPerLine = 64;
const int kFxUvParticlesPerRow = 1024;

varying vec2 v_uv_base;
varying vec2 v_uv_normal;
varying flat float v_has_normal;
varying flat vec4 v_alpha;
varying flat vec4 v_light;

vec4 fx_row_texel(int p_row, int p_k) {
	return texelFetch(fx_params, ivec2((p_row % kFxParamsRowsPerLine) * 4 + p_k, p_row / kFxParamsRowsPerLine), 0);
}

void vertex() {
	int row = int(INSTANCE_CUSTOM.x + 0.5);
	vec4 base_rect = fx_row_texel(row, 0);
	vec4 flip = fx_row_texel(row, 1);
	vec4 normal_rect = fx_row_texel(row, 2);
	vec4 lighting = fx_row_texel(row, 3);

	float count = max(flip.x, 1.0);
	float columns = clamp(flip.y, 1.0, count);
	float rows = ceil(count / columns);
	float f = mod(floor(max(INSTANCE_CUSTOM.y, 0.0)), count);
	vec2 cell = vec2(mod(f, columns), floor(f / columns));
	vec2 cell_size = vec2(1.0 / columns, 1.0 / rows);
	vec2 rect_min = base_rect.xy;
	vec2 rect_size = base_rect.zw;
	if (rect_size.x == 0.0 || rect_size.y == 0.0) {
		rect_min = vec2(0.0);
		rect_size = vec2(1.0);
	}
	vec2 base_cell_min = rect_min + cell * cell_size * rect_size;
	vec2 base_cell_size = cell_size * rect_size;
	vec2 normal_cell_min = normal_rect.xy + cell * cell_size * normal_rect.zw;
	vec2 normal_cell_size = cell_size * normal_rect.zw;

	// SOURCE: notes R21-FX-quads C3 and checker corrections 1-2: the CPU packs the cropped frame UV bounds
	// at SNORM16 precision (frame f); the interpolated corner UV recovers them as 0.5 v2 + 0.5 does.
	vec4 base_bounds = vec4(0.0);
	if (shader_class == 2) {
		int gidx = fx_instance_base + INSTANCE_ID;
		ivec2 uv_at = ivec2((gidx % kFxUvParticlesPerRow) * 2, gidx / kFxUvParticlesPerRow);
		base_bounds = texelFetch(fx_particle_uvs, uv_at, 0);
		vec4 normal_bounds = texelFetch(fx_particle_uvs, uv_at + ivec2(1, 0), 0);
		v_uv_base = base_rect.z < 0.0 ? UV : vec2(mix(base_bounds.x, base_bounds.y, UV.x), mix(base_bounds.z, base_bounds.w, UV.y));
		v_uv_normal = vec2(mix(normal_bounds.x, normal_bounds.y, UV.x), mix(normal_bounds.z, normal_bounds.w, UV.y));
	} else {
		if (shader_class == 0) {
			base_bounds = vec4(MODEL_MATRIX[0].z, MODEL_MATRIX[1].z, MODEL_MATRIX[2].z, MODEL_MATRIX[2].x);
		} else {
			base_bounds = vec4(MODEL_MATRIX[1].x, MODEL_MATRIX[0].y, MODEL_MATRIX[0].z, MODEL_MATRIX[1].z);
		}
		if (base_bounds.x > 0.0 && base_rect.z >= 0.0) {
			v_uv_base = vec2(mix(base_bounds.x, base_bounds.y, UV.x), mix(base_bounds.z, base_bounds.w, UV.y));
			vec2 cn0 = vec2((base_bounds.x - base_cell_min.x) / max(base_cell_size.x, 1e-6), (base_bounds.z - base_cell_min.y) / max(base_cell_size.y, 1e-6));
			vec2 cn1 = vec2((base_bounds.y - base_cell_min.x) / max(base_cell_size.x, 1e-6), (base_bounds.w - base_cell_min.y) / max(base_cell_size.y, 1e-6));
			v_uv_normal = normal_cell_min + normal_cell_size * mix(cn0, cn1, UV);
		} else {
			v_uv_base = base_rect.z < 0.0 ? UV : base_cell_min + base_cell_size * UV;
			v_uv_normal = normal_cell_min + normal_cell_size * UV;
		}
	}
	v_has_normal = normal_rect.z > 0.0 ? 1.0 : 0.0;

	float packed = INSTANCE_CUSTOM.z;
	float amin = floor(packed / 1024.0);
	// INFERRED: the alpha scale is an erosion threshold fraction capped at 1; a curve's ScaleValue 2 turns clear
	// texels opaque (fx_tree_generic_treefall_m's splinter). Settle: a note on UpdateAlphaLevelScaleData.
	float alpha_scale = clamp(INSTANCE_CUSTOM.w, 0.0, 1.0);
	v_alpha = vec4(amin / 1023.0, (packed - amin * 1024.0) / 1023.0, alpha_scale, max(flip.z, 0.0));

	vec3 ax = MODEL_MATRIX[0].xyz;
	vec3 ay = MODEL_MATRIX[1].xyz;
	vec3 az = MODEL_MATRIX[2].xyz;
	vec3 origin = MODEL_MATRIX[3].xyz;
	// SOURCE: notes R18-GD-smoke E1-E2 and checker C5: flip.w is the runtime soft scale, 1 plus f squared when above 1.
	// The stream world-position w (carried in v_light.w) is twice that scale over max(0.5 * (sx + sy), 1e-4).
	float size_x;
	float size_y;
	if (shader_class == 2) {
		size_x = length(ax);
		size_y = length(ay);
	} else if (shader_class == 0) {
		size_x = length(ax.xy);
		size_y = length(ay.xy);
	} else {
		size_x = abs(ax.x);
		size_y = abs(ay.y);
	}
	if (base_bounds.x > 0.0 && base_rect.z >= 0.0) {
		// SOURCE: notes R21-FX-quads C4: clip scale never touches the soft scale, so undo the crop on the quad axes.
		size_x /= max((base_bounds.y - base_bounds.x) / max(base_cell_size.x, 1e-6), 1e-4);
		size_y /= max((base_bounds.w - base_bounds.z) / max(base_cell_size.y, 1e-6), 1e-4);
	}
	float soft_w = 2.0 * flip.w / max(0.5 * (size_x + size_y), 1e-4);
	if (shader_class == 0) {

		vec3 o = (VIEW_MATRIX * vec4(origin, 1.0)).xyz;
		VERTEX = o + vec3(ax.xy * VERTEX.x + ay.xy * VERTEX.y, 0.0);
		NORMAL = vec3(0.0, 0.0, 1.0);
		TANGENT = vec3(normalize(ax.xy + vec2(1e-9, 0.0)), 0.0);
		BINORMAL = vec3(normalize(ay.xy + vec2(0.0, 1e-9)), 0.0);
	} else if (shader_class == 1) {

		vec3 o = (VIEW_MATRIX * vec4(origin, 1.0)).xyz;
		vec3 dv = mat3(VIEW_MATRIX) * az;
		vec2 d = length(dv.xy) > 1e-5 ? normalize(dv.xy) : vec2(0.0, 1.0);
		vec2 n = vec2(d.y, -d.x);
		VERTEX = o + vec3(n * (VERTEX.x * ax.x) + d * (VERTEX.y * ay.y), 0.0);
		NORMAL = vec3(0.0, 0.0, 1.0);
		TANGENT = vec3(n, 0.0);
		BINORMAL = vec3(d, 0.0);
	} else {

		VERTEX = (MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;
		NORMAL = normalize((MODELVIEW_MATRIX * vec4(NORMAL, 0.0)).xyz);
		TANGENT = normalize((MODELVIEW_MATRIX * vec4(TANGENT, 0.0)).xyz);
		BINORMAL = normalize((MODELVIEW_MATRIX * vec4(BINORMAL, 0.0)).xyz);
	}
	v_light = vec4(lighting.x, clamp(lighting.y, 0.0, 1.0), lighting.z, soft_w);
	if (first_person) {
		if (!IN_SHADOW_PASS) {

			float flip_y = sign(PROJECTION_MATRIX[1][1]);
			float aspect = PROJECTION_MATRIX[1][1] / PROJECTION_MATRIX[0][0];
			float fov_f = flip_y / tan(fp_fov_override * PI / 360.0);
			PROJECTION_MATRIX[0][0] = fov_f / aspect;
			PROJECTION_MATRIX[1][1] = fov_f;
		}
		Z_CLIP_SCALE = fp_z_clip_scale;
	}
}

void fragment() {
	vec4 tex = texture(base_atlas, v_uv_base);

	float span = v_alpha.y - v_alpha.x;
	float a1 = span > 0.0005 ? clamp((tex.a - v_alpha.x) / span, 0.0, 1.0) : step(v_alpha.x + 0.0005, tex.a);
	float a = clamp((a1 - 1.0 + v_alpha.z) * max(v_alpha.w, 1.0), 0.0, 1.0) * clamp(COLOR.a, 0.0, 1.0);
#ifndef FX_OPAQUE
	// SOURCE: notes R18-GD-smoke A2, E2 and checker C5: soft = sat((d_scene - d_vertex) * w); VERTEX.z - scene_z
	// is d_scene - d_vertex in the view-space depth Godot gives both sides.
	if (soft_enabled) {
		float depth = texture(fx_depth, SCREEN_UV).r;
		vec4 view = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, depth, 1.0);
		float scene_z = view.z / view.w;
		a *= clamp((VERTEX.z - scene_z) * v_light.w, 0.0, 1.0);
	}
#endif
	if (a < 0.002) {
		discard;
	}
	vec3 rgb = tex.rgb * COLOR.rgb;
#ifdef FX_LIT
	if (v_has_normal > 0.5 && debug_view != 2) {
		NORMAL_MAP = texture(normal_atlas, v_uv_normal).rgb;
	}

	float lit = v_light.z > 0.5 ? 0.0 : clamp(v_light.x, 0.0, 1.0);
	ALBEDO = rgb * lit;
	EMISSION = rgb * (1.0 - lit) * self_lit_scale;
	ROUGHNESS = max(v_light.y, 0.02);
	if (debug_view == 1) {
		ALBEDO = vec3(0.0);
		EMISSION = rgb;
	} else if (debug_view == 3) {
		ALBEDO = vec3(0.0);
		EMISSION = v_has_normal > 0.5 ? texture(normal_atlas, v_uv_normal).rgb : vec3(1.0, 0.0, 1.0);
	}
#ifdef FX_PREMUL
	ALBEDO *= a;
	EMISSION *= a;
#endif
#else
	ALBEDO = rgb * emissive_scale;
#endif
#ifdef FX_OPAQUE
	// STAND-IN: an Opaque emitter alpha-tests at 0.5 with no soft-particle fade; the data names no threshold.
	// Settle: a note on the Opaque emitter pass.
	ALPHA_SCISSOR_THRESHOLD = 0.5;
#endif
	ALPHA = a;
}
