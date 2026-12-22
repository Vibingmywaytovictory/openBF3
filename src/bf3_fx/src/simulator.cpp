#include "bf3/fx/simulator.h"

#include "bf3/core/thread_pool.h"
#include "bf3/core/util/finite.h"
#include "bf3/core/util/text.h"
#include "fx_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>

namespace bf3::fx {

namespace {

constexpr uint32_t kNone = UINT32_MAX;
constexpr size_t kChunk = 256;
constexpr float kPi = std::numbers::pi_v<float>;
// STAND-IN: turbulence noise has a knot every 1/30 s of particle age. Settle: a note on TurbulanceData's noise.
constexpr float kTurbulenceKnotsPerSecond = 30.0f;

inline float clampf(float p_v, float p_lo, float p_hi) {

	p_v = p_v < p_lo ? p_lo : p_v;
	return p_v > p_hi ? p_hi : p_v;
}

inline Vec3 add(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a.x + p_b.x, p_a.y + p_b.y, p_a.z + p_b.z };
}
inline Vec3 mul(const Vec3 &p_a, float p_s) {
	return { p_a.x * p_s, p_a.y * p_s, p_a.z * p_s };
}
inline float dot(const Vec3 &p_a, const Vec3 &p_b) {
	return p_a.x * p_b.x + p_a.y * p_b.y + p_a.z * p_b.z;
}
inline Vec3 cross(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a.y * p_b.z - p_a.z * p_b.y, p_a.z * p_b.x - p_a.x * p_b.z, p_a.x * p_b.y - p_a.y * p_b.x };
}
inline float length(const Vec3 &p_v) {
	return std::sqrt(dot(p_v, p_v));
}
inline Vec3 normalize_or_zero(const Vec3 &p_v) {
	const float l = length(p_v);
	return l > 1e-20f ? mul(p_v, 1.0f / l) : Vec3{};
}

inline Vec3 rotate(const Transform &p_t, const Vec3 &p_v) {
	return { p_v.x * p_t.right.x + p_v.y * p_t.up.x + p_v.z * p_t.forward.x, p_v.x * p_t.right.y + p_v.y * p_t.up.y + p_v.z * p_t.forward.y,
		p_v.x * p_t.right.z + p_v.y * p_t.up.z + p_v.z * p_t.forward.z };
}
inline Vec3 unrotate(const Transform &p_t, const Vec3 &p_v) {
	return { dot(p_v, p_t.right), dot(p_v, p_t.up), dot(p_v, p_t.forward) };
}
inline Vec3 apply(const Transform &p_t, const Vec3 &p_p) {
	return add(p_t.trans, rotate(p_t, p_p));
}

Transform compose(const Transform &p_outer, const Transform &p_inner) {
	Transform t;
	t.right = rotate(p_outer, p_inner.right);
	t.up = rotate(p_outer, p_inner.up);
	t.forward = rotate(p_outer, p_inner.forward);
	t.trans = apply(p_outer, p_inner.trans);
	return t;
}

Transform frame_from_up(const Vec3 &p_up, const Vec3 &p_trans) {
	Transform t;
	t.up = p_up;
	const Vec3 helper = std::fabs(p_up.y) < 0.99f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 };
	t.right = normalize_or_zero(cross(helper, p_up));
	t.forward = cross(t.right, p_up);
	t.trans = p_trans;
	return t;
}

using bf3::core::finite;

inline float draw(uint64_t p_seed, uint32_t p_serial, uint32_t p_slot, uint32_t p_lane) {
	return fx_unit(fx_key(p_seed, p_serial, p_slot, p_lane));
}

// STAND-IN: the EBX EmitterParameter to parameter-mode mapping and the gameplay fill of the component's
// parameter vector are Not found (notes R21-FX-quads Q7); evaluators run with no parameter. Settle: both.
Vec4 eval_one(const EmitterDef &p_e, const EvaluatorDef &p_ev, uint32_t p_slot, float p_input, uint64_t p_seed, uint32_t p_serial,
		const Vec4 &p_defaults) {
	switch (p_ev.type) {
		case EvaluatorType::Polynomial: {
			const float v = evaluate_polynomial(p_ev.polynomial, p_input);
			return { v, v, v, v };
		}
		case EvaluatorType::PolynomialColorInterp: {
			const Vec3 c = evaluate_color_interp(p_ev.color_interp.coefficients, p_ev.color_interp.color0, p_ev.color_interp.color1, p_input);
			return { c.x, c.y, c.z, 1.0f };
		}
		case EvaluatorType::PolynomialOperator: {
			const float a = evaluate_polynomial(p_ev.op.first, p_input);
			const float b = evaluate_polynomial(p_ev.op.second, p_input);
			const float v = clampf(p_ev.op.operation == PolynomialOperation::Multiplication ? a * b : a + b, p_ev.op.min_result, p_ev.op.max_result);
			return { v, v, v, v };
		}
		case EvaluatorType::Random: {
			const float v = fx_uniform(p_ev.random.min, p_ev.random.max, draw(p_seed, p_serial, p_slot, 0));
			return { v, v, v, v };
		}
		case EvaluatorType::RandomXyz:
			return { fx_uniform(p_ev.random_xyz.min.x, p_ev.random_xyz.max.x, draw(p_seed, p_serial, p_slot, 0)),
				fx_uniform(p_ev.random_xyz.min.y, p_ev.random_xyz.max.y, draw(p_seed, p_serial, p_slot, 1)),
				fx_uniform(p_ev.random_xyz.min.z, p_ev.random_xyz.max.z, draw(p_seed, p_serial, p_slot, 2)), 1.0f };
		case EvaluatorType::Box: {

			// INFERRED: Pivot is in half extents: (Pivot / 2 + u - 1/2) x Dimensions. Settle: a note on BoxEvaluatorData.
			const BoxDef &b = p_ev.box;
			return { (0.5f * b.pivot.x + draw(p_seed, p_serial, p_slot, 0) - 0.5f) * b.dimensions.x,
				(0.5f * b.pivot.y + draw(p_seed, p_serial, p_slot, 1) - 0.5f) * b.dimensions.y,
				(0.5f * b.pivot.z + draw(p_seed, p_serial, p_slot, 2) - 0.5f) * b.dimensions.z, 1.0f };
		}
		case EvaluatorType::Sphere: {
			// INFERRED: Pivot + Scale x a point uniform in the ball of Radius. Settle: a note on SphereEvaluatorData.
			const SphereDef &s = p_ev.sphere;
			const float cos_theta = 2.0f * draw(p_seed, p_serial, p_slot, 0) - 1.0f;
			const float sin_theta = std::sqrt(std::fmax(0.0f, 1.0f - cos_theta * cos_theta));
			const float phi = 2.0f * kPi * draw(p_seed, p_serial, p_slot, 1);
			const float r = s.radius * std::cbrt(draw(p_seed, p_serial, p_slot, 2));
			return { s.pivot.x + s.scale.x * r * sin_theta * std::cos(phi), s.pivot.y + s.scale.y * r * cos_theta,
				s.pivot.z + s.scale.z * r * sin_theta * std::sin(phi), 1.0f };
		}
		case EvaluatorType::RotateVector: {

			// INFERRED: a direction uniform in a cone of Angle degrees around DefaultValues.xyz, times its length; RotateWithinPlane
			// fixes the azimuth and InputAffectsPhi is not read. Settle: a note on RotateVectorData.
			const Vec3 axis_raw{ p_defaults.x, p_defaults.y, p_defaults.z };
			Vec3 axis = normalize_or_zero(axis_raw);
			if (axis.x == 0 && axis.y == 0 && axis.z == 0) {
				axis = { 0, 1, 0 };
			}
			const float angle = clampf(p_ev.rotate_vector.angle_degrees, 0.0f, 180.0f) * core::kDegToRadF;
			const float cos_theta = 1.0f - draw(p_seed, p_serial, p_slot, 0) * (1.0f - std::cos(angle));
			const float sin_theta = std::sqrt(std::fmax(0.0f, 1.0f - cos_theta * cos_theta));
			const float phi = p_ev.rotate_vector.rotate_within_plane ? 0.0f : 2.0f * kPi * draw(p_seed, p_serial, p_slot, 1);
			const Transform f = frame_from_up(axis, {});
			const Vec3 d = add(add(mul(f.up, cos_theta), mul(f.right, sin_theta * std::cos(phi))), mul(f.forward, sin_theta * std::sin(phi)));
			const float len = length(axis_raw);
			return { d.x * len, d.y * len, d.z * len, 1.0f };
		}
		// STAND-IN: CameraProximityEvaluatorData is not evaluated; the slot's DefaultValues stand in. Settle: build it.
		case EvaluatorType::CameraProximity:
			return p_defaults;
		case EvaluatorType::SampleTexture: {
			// INFERRED: GradientData is a 1-D table sampled at the input; value = lerp(ColorIntensityMin, ColorIntensityMax, sample).
			// Settle: a note on SampleTextureData.
			const SampleTextureDef &st = p_ev.sample_texture;
			Vec4 s{ 1, 1, 1, 1 };
			if (st.count > 0 && size_t(st.first) + st.count <= p_e.gradients.size()) {
				const float x = clampf(p_input, 0.0f, 1.0f) * float(st.count - 1);
				const uint32_t i0 = std::min(uint32_t(x), st.count - 1);
				const uint32_t i1 = std::min(i0 + 1, st.count - 1);
				const float f = x - float(i0);
				const Vec4 &a = p_e.gradients[st.first + i0];
				const Vec4 &b = p_e.gradients[st.first + i1];
				s = { a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f, a.z + (b.z - a.z) * f, a.w + (b.w - a.w) * f };
			}
			return { st.intensity_min.x + (st.intensity_max.x - st.intensity_min.x) * s.x, st.intensity_min.y + (st.intensity_max.y - st.intensity_min.y) * s.y,
				st.intensity_min.z + (st.intensity_max.z - st.intensity_min.z) * s.z, s.w };
		}
	}
	return p_defaults;
}

// SOURCE: notes R18-VE-effectve R3 and its checker: the cubic uses double intermediates with t^2 and t^3 rounded to
// float before the coefficient products, clamped to [0, 1].
float environment_curve(const Vec4 &p_c, float p_t) {
	const float t2 = float(double(p_t) * double(p_t));
	const float t3 = float(double(t2) * double(p_t));
	const double v = double(p_c.x) * double(t3) + double(p_c.y) * double(t2) + double(p_c.z) * double(p_t) +
			double(p_c.w);
	return std::isfinite(v) ? clampf(float(v), 0.0f, 1.0f) : 0.0f;
}

// SOURCE: notes R18-VE-effectve R2, R5 and the checker: Lifetime <= 0 skips the factor; t_L = (age - StartDelay) /
// Lifetime in double rounded to float; t_L < 0 or > 1 gives 0, t_L = 0 and 1 are evaluated.
float environment_lifetime_factor(const EffectComponentDef &p_c, float p_age) {
	if (!(p_c.lifetime > 0.0f)) {
		return 1.0f;
	}
	const float t = float((double(p_age) - double(p_c.start_delay)) / double(p_c.lifetime));
	if (!(t >= 0.0f) || t > 1.0f) {
		return 0.0f;
	}
	return environment_curve(p_c.lifetime_curve, t);
}

// SOURCE: notes R18-VE-effectve R2 and the checker: CullDistance <= 0 skips the factor; d is the 3-component Euclidean
// distance with a double square root rounded to float; only d > CullDistance gives 0, d == CullDistance is evaluated.
float environment_distance_factor(const EffectComponentDef &p_c, const Vec3 &p_position, const Vec3 &p_camera) {
	if (!(p_c.cull_distance > 0.0f)) {
		return 1.0f;
	}
	const double dx = double(p_position.x) - double(p_camera.x);
	const double dy = double(p_position.y) - double(p_camera.y);
	const double dz = double(p_position.z) - double(p_camera.z);
	const float distance = float(std::sqrt(dx * dx + dy * dy + dz * dz));
	if (distance > p_c.cull_distance) {
		return 0.0f;
	}
	return environment_curve(p_c.cull_distance_curve, distance / p_c.cull_distance);
}

// INFERRED: the camera's third basis vector is its backward axis (negated view direction), so x = 1 - acos(dot) / pi is
// theta / pi, the angle from the view direction; dot is not clamped before acos. Settle: notes R18-VE-effectve R2.
float environment_angle_factor(const EffectComponentDef &p_c, const Vec3 &p_position, const FxView &p_view) {
	const double dx = double(p_position.x) - double(p_view.camera_position.x);
	const double dy = double(p_position.y) - double(p_view.camera_position.y);
	const double dz = double(p_position.z) - double(p_view.camera_position.z);
	const double l = std::sqrt(dx * dx + dy * dy + dz * dz);
	if (!(l > 1e-12)) {
		return environment_curve(p_c.cull_angle_curve, 0.0f);
	}
	const Vec3 backward{ -p_view.camera_forward.x, -p_view.camera_forward.y, -p_view.camera_forward.z };
	const double bl = std::sqrt(double(backward.x) * double(backward.x) + double(backward.y) * double(backward.y) +
			double(backward.z) * double(backward.z));
	if (!(bl > 1e-12)) {
		return environment_curve(p_c.cull_angle_curve, 0.0f);
	}
	const double c = (dx * double(backward.x) + dy * double(backward.y) + dz * double(backward.z)) / (l * bl);
	const double x = 1.0 - std::acos(c) / std::numbers::pi;
	const float t = std::isfinite(x) ? float(std::clamp(x, 0.0, 1.0)) : std::numeric_limits<float>::quiet_NaN();
	return environment_curve(p_c.cull_angle_curve, t);
}

// SOURCE: notes R18-VE-effectve R2 and R4: the three factors multiply with the base value, with no minimum.
float environment_visibility(const EffectComponentDef &p_component, float p_age, const Transform &p_world, const FxView &p_view,
		const float *p_sampled_distance, const float *p_sampled_angle) {
	const float life = environment_lifetime_factor(p_component, p_age);
	if (!(life > 0.0f)) {
		return 0.0f;
	}
	float v = life;
	const float distance = p_sampled_distance != nullptr ? *p_sampled_distance
														 : environment_distance_factor(p_component, p_world.trans, p_view.camera_position);
	const float angle = p_sampled_angle != nullptr ? *p_sampled_angle : environment_angle_factor(p_component, p_world.trans, p_view);
	v *= angle;
	v *= distance;
	return std::isfinite(v) ? clampf(v, 0.0f, 1.0f) : 0.0f;
}

struct Soa {
	static constexpr size_t kFloats = 19;

	std::array<std::vector<float>, kFloats> f;
	std::vector<uint32_t> serial;

	void allocate(size_t p_n) {
		for (std::vector<float> &v : f) {
			v.assign(p_n, 0.0f);
		}
		serial.assign(p_n, 0);
	}
	void copy(const Soa &p_src, size_t p_from, size_t p_to, size_t p_n) {
		if (p_n == 0) {
			return;
		}
		for (size_t k = 0; k < kFloats; ++k) {
			std::memcpy(f[k].data() + p_to, p_src.f[k].data() + p_from, p_n * sizeof(float));
		}
		std::memcpy(serial.data() + p_to, p_src.serial.data() + p_from, p_n * sizeof(uint32_t));
	}
	void move_one(size_t p_from, size_t p_to) {
		for (std::vector<float> &v : f) {
			v[p_to] = v[p_from];
		}
		serial[p_to] = serial[p_from];
	}
};
enum SoaField : size_t { kPx, kPy, kPz, kVx, kVy, kVz, kSx, kSy, kSz, kRot, kRspd, kFrame, kFrate, kAge, kLife, kAx, kAy, kAz, kLight };

}

struct FxWorld::Impl {
	struct VeInstance {
		bool registered = false;
		bool active = false;
		float base = 1.0f;
		float value = 0.0f;
		std::string key;
	};
	struct EffectSlot {
		uint32_t generation = 0;
		bool active = false;
		bool killed = false;
		bool stopping = false;
		bool reset = false;
		bool lit_kill_counted = false;
		std::shared_ptr<const EffectDef> def;
		EffectStart start;
		Transform base;
		float age = 0;
		uint64_t sequence = 0;
		std::array<uint64_t, 4> selected{};
		std::array<uint64_t, 4> started{};
		std::vector<VeInstance> ve;
		uint32_t live_emitters = 0;
	};
	struct VeRecord {
		std::string environment;
		float visibility = 0.0f;
		Vec4 position{};
		float cached_max = 0.0f;
		bool valid = false;
	};
	struct EmitterInstance {
		uint32_t generation = 0;
		bool active = false;
		uint32_t effect = 0;
		uint32_t emitter = 0;
		uint32_t component = 0;
		uint32_t parent = kNone;
		uint32_t parent_generation = 0;
		uint32_t parent_serial = 0;
		uint32_t parent_child_slot = 0;
		uint64_t seed = 0;
		float e_age = 0;
		// INFERRED: the spawn accumulator starts at 1, so a start spawns at least one particle (research gap-r2 2.1).
		// Settle: a note on SpawnRateData's first spawn.
		float acc = 1;
		bool burst_pending = true;
		bool stopped = false;
		bool kill = false;
		Transform transform;
		Vec3 source_velocity;
		Vec3 prev_trans;
		bool has_prev = false;
		uint32_t state_first = 0;
		uint32_t state_count = 0;
		uint32_t next_serial = 0;
		std::array<uint16_t, kMaxChildrenPerEmitter> live_children{};
		EmittableType probe_kind = EmittableType::Point;
		bool probe_quad = false;
		bool probe_mesh = false;
		bool probe_pending = false;
		bool probe_spawn_state = false;
		bool probe_no_live = true;
		bool probe_live_children = false;
		Vec3 probe_stored{};
		Vec3 probe_world{};
		Vec3 probe_bounds_min{};
		Vec3 probe_bounds_max{};
		uint64_t probe_writes = 0;
	};
	struct Item {
		uint32_t instance = 0;
		uint32_t old_first = 0, old_count = 0;
		uint32_t first = 0, capacity = 0;
		uint32_t light_first = 0;
		uint32_t spawn = 0;
		uint32_t first_serial = 0;
		float a0 = 0;
		float rate_dt = 0;
		float dt_e = 0;
		float te_spawn = 0;
		float te = 0;
		bool kill_all = false;
		bool window_over = false;

		uint32_t alive = 0;
		uint32_t lights = 0;
		uint32_t nonfinite = 0;
	};

	FxWorldConfig cfg;
	Soa buf[2];
	int cur = 0;
	std::vector<ParticleVertex> vertices;
	std::vector<ParticleLight> lights;
	std::vector<EmitterOutput> outputs;
	std::vector<FxEvent> events;
	size_t particle_out = 0, light_out = 0;
	FxStats stats;

	std::vector<EffectSlot> effects;
	std::vector<uint32_t> free_effects;
	std::vector<uint32_t> effect_list;
	std::vector<EmitterInstance> emitters;
	std::vector<EmitterProbeRecord> probe_records;
	size_t probe_high = 0;
	std::vector<uint32_t> free_emitters;
	std::vector<uint32_t> emitter_list;
	std::vector<Item> items;
	std::vector<uint8_t> parent_live;
	std::vector<uint32_t> parent_live_ids;
	uint64_t sequence = 0;
	uint32_t live_particles = 0;
	FxView view;
	std::map<std::string, VeRecord> ve_records;
	bool ve_dirty = false;

	uint32_t substeps = 0, substep = 0;
	float sub_dt = 0;

	explicit Impl(const FxWorldConfig &p_cfg) :
			cfg(p_cfg) {
		cfg.max_effects = std::max(1u, cfg.max_effects);
		cfg.max_emitter_instances = std::max(1u, cfg.max_emitter_instances);
		cfg.max_particles = std::max(1u, cfg.max_particles);
		if (!(cfg.max_substep > 0) || !std::isfinite(cfg.max_substep)) {
			cfg.max_substep = 0.25f;
		}
		if (!(cfg.max_dt > 0) || !std::isfinite(cfg.max_dt)) {
			cfg.max_dt = 2.0f;
		}
		buf[0].allocate(cfg.max_particles);
		buf[1].allocate(cfg.max_particles);
		vertices.assign(cfg.max_particles, ParticleVertex{});
		lights.assign(cfg.max_particles, ParticleLight{});
		outputs.reserve(cfg.max_emitter_instances);
		events.reserve(size_t(cfg.max_effects) * 4);
		effects.assign(cfg.max_effects, EffectSlot{});
		emitters.assign(cfg.max_emitter_instances, EmitterInstance{});
		probe_records.assign(cfg.max_emitter_instances, EmitterProbeRecord{});
		parent_live.assign(cfg.max_emitter_instances, 0);
		parent_live_ids.reserve(256);
		effect_list.reserve(cfg.max_effects);
		emitter_list.reserve(cfg.max_emitter_instances);
		items.reserve(cfg.max_emitter_instances);
		free_effects.reserve(cfg.max_effects);
		free_emitters.reserve(cfg.max_emitter_instances);
		reset_free_lists();
	}

	void reset_free_lists() {
		free_effects.clear();
		for (uint32_t i = cfg.max_effects; i-- > 0;) {
			free_effects.push_back(i);
		}
		free_emitters.clear();
		for (uint32_t i = cfg.max_emitter_instances; i-- > 0;) {
			free_emitters.push_back(i);
		}
	}

	static bool bit(const std::array<uint64_t, 4> &p_bits, uint32_t p_i) { return (p_bits[p_i >> 6] >> (p_i & 63)) & 1u; }
	static void set_bit(std::array<uint64_t, 4> &r_bits, uint32_t p_i) { r_bits[p_i >> 6] |= uint64_t(1) << (p_i & 63); }
	static std::string ve_key(const std::string &p_asset) { return core::to_lower_ascii(p_asset); }

	// SOURCE: notes R18-VE-effectve R1 and its checker: one VE record per VisualEnvironment asset, created on first
	// use at visibility 0, requesting a re-blend.
	VeRecord *ve_record_for(const std::string &p_asset) {
		const std::string key = ve_key(p_asset);
		auto found = ve_records.find(key);
		if (found == ve_records.end()) {
			VeRecord r;
			r.environment = p_asset;
			r.valid = true;
			found = ve_records.emplace(key, std::move(r)).first;
			ve_dirty = true;
		}
		return &found->second;
	}

	// SOURCE: notes R18-VE-effectve R7 and its checker: the manager takes the maximum over live instances of the same
	// VE with floor 0 and writes the record and its position only when the maximum changes.
	void ve_manager_call(const std::string &p_key, uint32_t p_slot, uint32_t p_component, float p_value, const Vec4 &p_position) {
		EffectSlot &changed = effects[p_slot];
		if (p_component >= changed.ve.size()) {
			return;
		}
		changed.ve[p_component].value = p_value;
		float new_max = 0.0f;
		for (const uint32_t slot : effect_list) {
			const EffectSlot &fx = effects[slot];
			if (!fx.active || fx.killed || !fx.def) {
				continue;
			}
			for (size_t c = 0; c < fx.ve.size() && c < fx.def->components.size(); ++c) {
				const VeInstance &v = fx.ve[c];
				if (!v.registered || v.key != p_key) {
					continue;
				}
				if (new_max <= v.value) {
					new_max = v.value;
				}
			}
		}
		const auto found = ve_records.find(p_key);
		if (found == ve_records.end()) {
			return;
		}
		VeRecord &record = found->second;
		if (record.valid && new_max != record.cached_max) {
			record.cached_max = new_max;
			record.visibility = new_max;
			record.position = p_position;
			ve_dirty = true;
		}
	}

	void ve_register_slot(uint32_t p_slot) {
		EffectSlot &s = effects[p_slot];
		if (!s.def) {
			return;
		}
		const EffectDef &d = *s.def;
		s.ve.assign(d.components.size(), VeInstance{});
		for (uint32_t c = 0; c < d.components.size(); ++c) {
			const EffectComponentDef &comp = d.components[c];
			if (comp.kind == ComponentKind::VisualEnvironment && bit(s.selected, c) && !comp.asset.empty()) {
				ve_record_for(comp.asset);
				VeInstance &v = s.ve[c];
				v.registered = true;
				v.key = ve_key(comp.asset);
				v.active = false;
				v.base = 1.0f;
				v.value = 0.0f;
			}
		}
	}

	// SOURCE: notes R18-VE-effectve R4 and the checker: Start resets B to 1; SampleOnStartOnly always samples the angle
	// and samples distance only when CullDistance > 0; active = (B > 0); lifetime is never sampled.
	void ve_start(uint32_t p_slot, uint32_t p_component, const FxView &p_view) {
		EffectSlot &s = effects[p_slot];
		const EffectDef &d = *s.def;
		const EffectComponentDef &comp = d.components[p_component];
		if (p_component >= s.ve.size()) {
			s.ve.resize(d.components.size());
		}
		VeInstance &v = s.ve[p_component];
		if (!v.registered) {
			if (comp.asset.empty()) {
				return;
			}
			ve_record_for(comp.asset);
			v.registered = true;
			v.key = ve_key(comp.asset);
		}
		float base = 1.0f;
		bool active = true;
		if (comp.sample_on_start_only) {
			const Transform world = compose(s.base, comp.transform);
			const float angle = environment_angle_factor(comp, world.trans, p_view);
			const float distance = comp.cull_distance > 0.0f
					? environment_distance_factor(comp, world.trans, p_view.camera_position)
					: 1.0f;
			base = std::isfinite(angle * distance) ? clampf(angle * distance, 0.0f, 1.0f) : 0.0f;
			active = base > 0.0f;
		}
		v.base = base;
		v.active = active;
	}

	// SOURCE: notes R18-VE-effectve R2, R4 and R5 and the checker: per-frame writer; SampleOnStartOnly multiplies the
	// frozen B by the lifetime factor only, and the current composed position rides a value change.
	void ve_update_slot(uint32_t p_slot, const FxView &p_view) {
		EffectSlot &s = effects[p_slot];
		if (!s.active || s.killed || !s.def || s.ve.empty()) {
			return;
		}
		const EffectDef &d = *s.def;
		for (uint32_t c = 0; c < d.components.size() && c < s.ve.size(); ++c) {
			const EffectComponentDef &comp = d.components[c];
			if (comp.kind != ComponentKind::VisualEnvironment || !bit(s.selected, c) || !bit(s.started, c)) {
				continue;
			}
			VeInstance &v = s.ve[c];
			if (!v.registered || !v.active) {
				continue;
			}
			float out = v.base;
			if (comp.lifetime > 0.0f) {
				const float t = float((double(s.age) - double(d.start_delay) - double(comp.start_delay)) /
						double(comp.lifetime));
				if (!(t >= 0.0f) || t > 1.0f) {
					out = 0.0f;
				} else {
					out *= environment_curve(comp.lifetime_curve, t);
				}
			}
			const Transform world = compose(s.base, comp.transform);
			if (out > 0.0f && !comp.sample_on_start_only) {
				out *= environment_angle_factor(comp, world.trans, p_view);
				if (out > 0.0f && comp.cull_distance > 0.0f) {
					out *= environment_distance_factor(comp, world.trans, p_view.camera_position);
				}
			}
			out = std::isfinite(out) ? clampf(out, 0.0f, 1.0f) : 0.0f;
			if (out != v.value) {
				const Vec4 position{ world.trans.x, world.trans.y, world.trans.z, 1.0f };
				ve_manager_call(v.key, p_slot, c, out, position);
			}
		}
	}

	// SOURCE: notes R18-VE-effectve R5 and the checker: Stop zeroes the value with an all-zero position only when the
	// last-written value is non-zero, and always clears active.
	void ve_stop_slot(uint32_t p_slot) {
		EffectSlot &s = effects[p_slot];
		if (!s.def) {
			return;
		}
		for (uint32_t c = 0; c < s.ve.size(); ++c) {
			VeInstance &v = s.ve[c];
			if (!v.registered) {
				continue;
			}
			if (v.value != 0.0f) {
				ve_manager_call(v.key, p_slot, c, 0.0f, Vec4{ 0.0f, 0.0f, 0.0f, 0.0f });
			} else {
				v.value = 0.0f;
			}
			v.active = false;
		}
	}

	// SOURCE: notes R18-VE-effectve R1 and its checker: component destruction calls the manager with value 0 and an
	// all-zero position and invalidates the instance; the VE record stays.
	void ve_destroy_slot(uint32_t p_slot) {
		EffectSlot &s = effects[p_slot];
		for (uint32_t c = 0; c < s.ve.size(); ++c) {
			VeInstance &v = s.ve[c];
			if (!v.registered) {
				continue;
			}
			ve_manager_call(v.key, p_slot, c, 0.0f, Vec4{ 0.0f, 0.0f, 0.0f, 0.0f });
			v.registered = false;
			v.active = false;
			v.base = 1.0f;
			v.value = 0.0f;
		}
	}

	// WHY: a VE component never finishes itself (notes R18-VE-effectve R5): with no emitters an effect stays alive
	// while a finite VE lifetime window can still change value; a non-expiring VE leaves removal to the emitter bound.
	bool ve_pending(const EffectSlot &s) const {
		if (!s.def) {
			return false;
		}
		const EffectDef &d = *s.def;
		for (uint32_t c = 0; c < d.components.size() && c < s.ve.size(); ++c) {
			const EffectComponentDef &comp = d.components[c];
			const VeInstance &v = s.ve[c];
			if (comp.kind != ComponentKind::VisualEnvironment || !v.registered || !v.active || !bit(s.started, c)) {
				continue;
			}
			if (!(comp.lifetime > 0.0f)) {
				continue;
			}
			const double t = (double(s.age) - double(d.start_delay) - double(comp.start_delay)) /
					double(comp.lifetime);
			if (t <= 1.0) {
				return true;
			}
		}
		return false;
	}

	void event(FxEvent::Kind p_kind, uint32_t p_effect, uint32_t p_component) {
		if (events.size() >= events.capacity()) {
			++stats.events_dropped;
			return;
		}
		const EffectSlot &s = effects[p_effect];
		FxEvent e;
		e.kind = p_kind;
		e.effect = EffectHandle{ p_effect, s.generation };
		e.component = p_component;
		e.def = s.def.get();
		e.transform = compose(s.base, s.def->components[p_component].transform);
		events.push_back(e);
	}

	static bool probe_quad_kind(EmittableType p_type) {
		switch (p_type) {
			case EmittableType::Quad:
			case EmittableType::ScreenAlignedQuad:
			case EmittableType::DirectionAlignedQuad:
			case EmittableType::WorldAlignedQuad:
				return true;
			default:
				return false;
		}
	}

	void sync_probe(uint32_t p_id) {
		const EmitterInstance &e = emitters[p_id];
		EmitterProbeRecord &r = probe_records[p_id];
		r.generation = e.generation;
		r.emitter = e.emitter;
		r.emittable = e.probe_kind;
		r.active = e.active;
		r.quad_list = e.probe_quad;
		r.mesh_list = e.probe_mesh;
		r.pending = e.probe_pending;
		r.spawn_state = e.probe_spawn_state;
		r.no_live_particles = e.probe_no_live;
		r.live_children = e.probe_live_children;
		r.stored_position = e.probe_stored;
		r.world_translation = e.probe_world;
		r.bounds_min = e.probe_bounds_min;
		r.bounds_max = e.probe_bounds_max;
		r.slot_writes = e.probe_writes;
		if (size_t(p_id) + 1 > probe_high) {
			probe_high = size_t(p_id) + 1;
		}
	}

	// SOURCE: notes R22-EN-fxmesh K2 and checker 2: the setter copies the emitter world matrix and accepts its
	// translation when the refresh-pending flag is set or the spawn flag is clear with no live particles or children.
	void apply_probe_transform(uint32_t p_id, const Transform &p_transform) {
		EmitterInstance &e = emitters[p_id];
		const Vec3 t = p_transform.trans;
		const bool accept = e.probe_pending || (!e.probe_spawn_state && e.probe_no_live && !e.probe_live_children);
		e.probe_world = t;
		if (accept) {
			e.probe_pending = false;
			e.probe_stored = t;
			e.probe_bounds_min = Vec3{ t.x - 1.5f, t.y - 1.5f, t.z - 1.5f };
			e.probe_bounds_max = Vec3{ t.x + 1.5f, t.y + 1.5f, t.z + 1.5f };
		}
		sync_probe(p_id);
	}

	uint32_t new_emitter(uint32_t p_effect, uint32_t p_emitter, uint32_t p_component, uint64_t p_seed) {
		if (free_emitters.empty()) {
			++stats.emitter_starts_dropped;
			return kNone;
		}
		const uint32_t id = free_emitters.back();
		free_emitters.pop_back();
		EmitterInstance &e = emitters[id];
		const uint32_t gen = e.generation + 1 == 0 ? 1 : e.generation + 1;
		e = EmitterInstance{};
		e.generation = gen;
		e.active = true;
		e.effect = p_effect;
		e.emitter = p_emitter;
		e.component = p_component;
		e.seed = p_seed;
		e.state_first = 0;
		e.state_count = 0;
		// SOURCE: notes R22-EN-fxmesh K1-K2 and checker 1-2: creation allocates at (0, 0, 0), the setter takes the
		// identity transform, the reset clears the spawn bit and sets pending; ring init sets it when a particle spawns.
		e.probe_kind = effects[p_effect].def->emitters[p_emitter].tmpl.emittable;
		e.probe_quad = probe_quad_kind(e.probe_kind);
		e.probe_mesh = e.probe_kind == EmittableType::ParticleMesh;
		e.probe_pending = true;
		e.probe_spawn_state = false;
		e.probe_no_live = true;
		e.probe_live_children = false;
		e.probe_stored = Vec3{};
		e.probe_world = Vec3{};
		e.probe_bounds_min = Vec3{ -1.5f, -1.5f, -1.5f };
		e.probe_bounds_max = Vec3{ 1.5f, 1.5f, 1.5f };
		e.probe_writes = 0;
		probe_records[id] = EmitterProbeRecord{};
		sync_probe(id);
		emitter_list.push_back(id);
		++effects[p_effect].live_emitters;
		return id;
	}

	void retire_emitter(uint32_t p_id) {
		EmitterInstance &e = emitters[p_id];
		if (e.parent != kNone) {
			EmitterInstance &p = emitters[e.parent];
			if (p.active && p.generation == e.parent_generation && p.live_children[e.parent_child_slot] > 0) {
				--p.live_children[e.parent_child_slot];
			}
		}
		live_particles -= std::min(live_particles, e.state_count);
		e.active = false;
		e.state_count = 0;
		--effects[e.effect].live_emitters;
		free_emitters.push_back(p_id);
		sync_probe(p_id);
	}

	void retire_effect(uint32_t p_slot) {
		EffectSlot &s = effects[p_slot];
		const EffectDef &d = *s.def;
		for (uint32_t c = 0; c < d.components.size(); ++c) {
			if (bit(s.started, c) && bit(s.selected, c)) {
				if (d.components[c].kind == ComponentKind::Sound) {
					event(FxEvent::Kind::SoundStop, p_slot, c);
				} else if (d.components[c].kind == ComponentKind::VisualEnvironment) {
					event(FxEvent::Kind::VisualEnvironmentStop, p_slot, c);
				}
			}
		}
		ve_destroy_slot(p_slot);
		s.active = false;
		s.killed = false;
		s.def.reset();
		s.ve.clear();
		free_effects.push_back(p_slot);
	}

	void sweep() {
		size_t w = 0;
		for (size_t i = 0; i < emitter_list.size(); ++i) {
			const uint32_t id = emitter_list[i];
			if (emitters[id].active) {
				emitter_list[w++] = id;
			}
		}
		emitter_list.resize(w);
		w = 0;
		for (size_t i = 0; i < effect_list.size(); ++i) {
			const uint32_t slot = effect_list[i];
			EffectSlot &s = effects[slot];
			if (s.active && !s.killed && s.live_emitters == 0 && all_started(s) && !ve_pending(s)) {
				retire_effect(slot);
			}
			if (s.active) {
				effect_list[w++] = slot;
			}
		}
		effect_list.resize(w);
	}

	bool all_started(const EffectSlot &p_s) const {
		if (p_s.stopping) {
			return true;
		}
		const size_t n = p_s.def->components.size();
		for (uint32_t c = 0; c < n; ++c) {
			if (bit(p_s.selected, c) && !bit(p_s.started, c)) {
				return false;
			}
		}
		return true;
	}

	void retire_killed() {
		bool any = false;
		for (const uint32_t slot : effect_list) {
			if (effects[slot].killed) {
				any = true;
				break;
			}
		}
		if (!any) {
			return;
		}
		for (const uint32_t id : emitter_list) {
			EmitterInstance &e = emitters[id];
			if (e.active && effects[e.effect].killed) {
				EffectSlot &fx = effects[e.effect];
				if (e.state_count > 0 && !fx.lit_kill_counted &&
						(fx.def->emitters[e.emitter].tmpl.flags & kEmitterActAsPointLight) != 0) {
					fx.lit_kill_counted = true;
					++stats.lit_instances_killed;
				}
				retire_emitter(id);
			}
		}
		size_t w = 0;
		for (size_t i = 0; i < emitter_list.size(); ++i) {
			if (emitters[emitter_list[i]].active) {
				emitter_list[w++] = emitter_list[i];
			}
		}
		emitter_list.resize(w);
		w = 0;
		for (size_t i = 0; i < effect_list.size(); ++i) {
			const uint32_t slot = effect_list[i];
			if (effects[slot].killed) {
				retire_effect(slot);
			} else {
				effect_list[w++] = slot;
			}
		}
		effect_list.resize(w);
	}

	void start_components(uint32_t p_slot, float p_dt) {
		EffectSlot &s = effects[p_slot];
		const EffectDef &d = *s.def;
		if (!s.stopping) {
			for (uint32_t c = 0; c < d.components.size(); ++c) {
				if (!bit(s.selected, c) || bit(s.started, c)) {
					continue;
				}
				const EffectComponentDef &comp = d.components[c];
				const float delay = d.start_delay + comp.start_delay;
				if (s.age < delay) {
					continue;
				}
				set_bit(s.started, c);
				if (comp.kind == ComponentKind::Sound) {
					event(FxEvent::Kind::SoundStart, p_slot, c);
					continue;
				}
				if (comp.kind == ComponentKind::VisualEnvironment) {
					ve_start(p_slot, c, view);
					event(FxEvent::Kind::VisualEnvironmentStart, p_slot, c);
					continue;
				}
				const EmitterDef &e = d.emitters[comp.emitter];

				float e_age = 0;
				if (s.start.start_age > delay) {
					e_age = (s.start.start_age - delay) * e.tmpl.time_scale;
					const bool repeat = (e.tmpl.flags & kEmitterRepeatParticleSpawning) != 0;
					if (e.tmpl.lifetime > 0 && !repeat && e_age >= e.tmpl.lifetime) {
						continue;
					}
					if (repeat && e.tmpl.lifetime > 0) {
						e_age = std::fmod(e_age, e.tmpl.lifetime);
					}
				}
				const uint32_t id = new_emitter(p_slot, comp.emitter, c, fx_emitter_seed(s.start.seed, c, comp.emitter));
				if (id == kNone) {
					continue;
				}
				EmitterInstance &inst = emitters[id];
				inst.e_age = e_age;
				// STAND-IN: an effect started late advances its clocks but spawns nothing for the time it missed.
				// Settle: a note on effects a late joiner sees.
				if (e_age > 0) {
					inst.acc = 0;
					inst.burst_pending = false;
				}
			}
		}
		s.age += p_dt;
		ve_update_slot(p_slot, view);
	}

	Vec4 slot_value(const EmitterDef &p_e, ProcessorType p_type, float p_input, uint64_t p_seed, uint32_t p_serial) const {
		const ProcessorSlot &slot = p_e.slot(p_type);
		if (slot.evaluator == kNoEvaluator) {
			return slot.default_values;
		}
		return eval_one(p_e, p_e.evaluators[size_t(slot.evaluator)], uint32_t(p_type), p_input, p_seed, p_serial, slot.default_values);
	}

	static float input_of(EvaluatorInput p_input, float p_t, float p_te) {
		return fx_evaluator_input4(p_input, p_t, p_te).x;
	}

	void plan(uint32_t p_id, float p_dt, uint32_t &r_budget, uint32_t &r_offset, uint32_t &r_light_offset) {
		EmitterInstance &inst = emitters[p_id];
		EffectSlot &fx = effects[inst.effect];
		const EffectDef &d = *fx.def;
		const EmitterDef &e = d.emitters[inst.emitter];
		const EmitterTemplateDef &t = e.tmpl;
		const bool repeat = (t.flags & kEmitterRepeatParticleSpawning) != 0;
		if (fx.stopping) {
			inst.stopped = true;
		}

		if (inst.parent == kNone) {
			inst.transform = compose(fx.base, d.components[inst.component].transform);
			inst.source_velocity = fx.start.velocity;
			apply_probe_transform(p_id, inst.transform);
		} else if (!inst.stopped) {
			// INFERRED: a child emitter sits on its parent particle, up along its velocity, and stops when it dies (research gap-r2 10
			// leaves child timing open). Settle: a note on EmitterData child emitters.
			const EmitterInstance &p = emitters[inst.parent];
			bool found = false;
			if (p.active && p.generation == inst.parent_generation && p.state_count > 0) {
				const Soa &s = buf[cur];
				const uint32_t *begin = s.serial.data() + p.state_first;
				const uint32_t *end = begin + p.state_count;
				const uint32_t *it = std::lower_bound(begin, end, inst.parent_serial);
				if (it != end && *it == inst.parent_serial) {
					const size_t k = size_t(it - s.serial.data());
					const EmitterDef &pe = d.emitters[p.emitter];
					Vec3 pos{ s.f[kPx][k], s.f[kPy][k], s.f[kPz][k] };
					Vec3 vel{ s.f[kVx][k], s.f[kVy][k], s.f[kVz][k] };
					if ((pe.tmpl.flags & kEmitterLocalSpace) != 0) {
						pos = apply(p.transform, pos);
						vel = rotate(p.transform, vel);
					}
					const Vec3 up = normalize_or_zero(vel);
					if (up.x == 0 && up.y == 0 && up.z == 0) {
						inst.transform = p.transform;
						inst.transform.trans = pos;
					} else {
						inst.transform = frame_from_up(up, pos);
					}
					inst.source_velocity = vel;
					found = true;
				}
			}
			if (!found) {
				inst.stopped = true;
			} else {
				apply_probe_transform(p_id, inst.transform);
			}
		}
		const float dt_e = p_dt * t.time_scale;
		Item it;
		it.instance = p_id;
		it.old_first = inst.state_first;
		it.old_count = inst.state_count;
		it.dt_e = dt_e;
		const float te_before = t.lifetime > 0 ? std::fmin(inst.e_age / t.lifetime, 1.0f) : 0.0f;
		it.te_spawn = te_before;
		it.kill_all = inst.kill || (inst.stopped && (t.flags & kEmitterKillParticlesWithEmitter) != 0);

		double due = 0;
		const bool window_open = !inst.stopped && (t.lifetime <= 0 || inst.e_age < t.lifetime);
		const bool spawn_blocked = fx_visible_after_distance_blocks(t.visible_after_distance, inst.transform.trans, view.camera_position);
		if (window_open && !spawn_blocked && e.has(ProcessorType::SpawnRate)) {
			const Vec4 v = slot_value(e, ProcessorType::SpawnRate, input_of(e.slot(ProcessorType::SpawnRate).input, 0, te_before), inst.seed, 0);
			const float rate = std::fmax(0.0f, e.params.spawn_rate * v.x);
			// INFERRED: DistributeOverTime false spawns floor(1 + rate x Lifetime) at the window start; a continuous emitter keeps
			// the rate (research gap-r2 2.1). Settle: a note on SpawnRateData.DistributeOverTime.
			const bool burst = !e.params.distribute_over_time && t.lifetime > 0;
			if (burst) {
				if (inst.burst_pending) {
					due = std::floor(1.0 + double(rate) * double(t.lifetime));
					inst.burst_pending = false;
				}
			} else {
				it.a0 = inst.acc;
				double inc = 0;
				// INFERRED: DistributeOverDistance spawns rate per metre the emitter moved (research gap-r2 2.1); TrailSegmentLength is
				// not read. Settle: a note on SpawnRateData's distance mode and TrailSegmentLength.
				if (e.params.distribute_over_distance) {
					const Vec3 tr = inst.transform.trans;
					const float moved = inst.has_prev ? length(Vec3{ tr.x - inst.prev_trans.x, tr.y - inst.prev_trans.y, tr.z - inst.prev_trans.z }) : 0.0f;
					inc = double(rate) * double(std::isfinite(moved) ? moved : 0.0f);
				} else {
					const float window = t.lifetime > 0 ? std::fmin(dt_e, t.lifetime - inst.e_age) : dt_e;
					inc = double(rate) * double(std::fmax(0.0f, window));
					it.rate_dt = rate * dt_e;
				}
				const double total = double(inst.acc) + inc;
				due = std::floor(total);
				inst.acc = float(total - due);
			}
		}
		inst.prev_trans = inst.transform.trans;
		inst.has_prev = true;

		const uint32_t due_n = due >= double(UINT32_MAX) ? UINT32_MAX : uint32_t(due);
		const uint32_t room = t.max_count > inst.state_count ? t.max_count - inst.state_count : 0;
		const uint32_t capped = std::min(due_n, room);
		const uint32_t n = std::min(capped, r_budget);
		stats.spawns_capped += due_n - capped;
		stats.spawns_dropped += capped - n;
		r_budget -= n;
		it.spawn = n;
		it.first_serial = inst.next_serial;
		inst.next_serial += n;
		if (n > 0 && !inst.probe_spawn_state) {
			// SOURCE: notes R22-EN-fxmesh K2 and checker 2: the particle-ring initialisation sets the spawn-state bit
			// when particles enter the ring; the reset routine and the deadline clear it.
			inst.probe_spawn_state = true;
			sync_probe(p_id);
		}
		it.first = r_offset;
		it.capacity = inst.state_count + n;
		r_offset += it.capacity;
		if ((t.flags & kEmitterActAsPointLight) != 0 && !fx.reset) {
			it.light_first = r_light_offset;
			r_light_offset += it.capacity;
		} else {
			it.light_first = kNone;
		}

		inst.e_age += dt_e;
		// INFERRED: RepeatParticleSpawning restarts the spawn window (and its burst) every Lifetime until the emitter stops.
		// Settle: a note on EmitterTemplateData.RepeatParticleSpawning.
		if (repeat && t.lifetime > 0 && inst.e_age >= t.lifetime) {
			inst.e_age = std::fmod(inst.e_age, t.lifetime);
			inst.acc = 1.0f;
			inst.burst_pending = true;
			// SOURCE: notes R22-EN-fxmesh K2 and checker 2: the repeat lifetime deadline clears the spawn-state flag.
			inst.probe_spawn_state = false;
			sync_probe(p_id);
		}
		it.te = t.lifetime > 0 ? std::fmin(inst.e_age / t.lifetime, 1.0f) : 0.0f;
		it.window_over = inst.stopped || (t.lifetime > 0 && !repeat && inst.e_age >= t.lifetime);
		// SOURCE: notes R22-EN-fxmesh K2 and checker 2: the spawn-state flag clears when the lifetime or repeat
		// deadline is reached, or when the emitter stops.
		if (inst.probe_spawn_state && (inst.stopped || (t.lifetime > 0 && !repeat && inst.e_age >= t.lifetime))) {
			inst.probe_spawn_state = false;
			sync_probe(p_id);
		}
		items.push_back(it);
	}

	size_t begin_step() {
		if (substep >= substeps) {
			return 0;
		}
		items.clear();
		retire_killed();
		const float dt = sub_dt;
		for (size_t i = 0; i < effect_list.size(); ++i) {
			start_components(effect_list[i], dt);
		}
		uint32_t budget = cfg.max_particles - std::min(cfg.max_particles, live_particles);
		uint32_t offset = 0;
		uint32_t light_offset = 0;
		for (size_t i = 0; i < emitter_list.size(); ++i) {
			plan(emitter_list[i], dt, budget, offset, light_offset);
		}
		// SOURCE: notes R22-EN-fxmesh K3-K4 and checker 4: the effect update walks the quad and ParticleMesh lists
		// each tick and writes each emitter's stored position to its slot, marking it dirty unconditionally.
		for (const uint32_t id : emitter_list) {
			EmitterInstance &e = emitters[id];
			if (e.active && (e.probe_quad || e.probe_mesh)) {
				++e.probe_writes;
				probe_records[id].slot_writes = e.probe_writes;
				if (size_t(id) + 1 > probe_high) {
					probe_high = size_t(id) + 1;
				}
			}
		}
		return items.size();
	}

	void run_item(Item &r_it) {
		const EmitterInstance &inst = emitters[r_it.instance];
		const EffectSlot &fx = effects[inst.effect];
		const EffectDef &d = *fx.def;
		const EmitterDef &e = d.emitters[inst.emitter];
		const EmitterTemplateDef &t = e.tmpl;
		const Soa &src = buf[cur];
		Soa &dst = buf[1 - cur];
		const bool local = (t.flags & kEmitterLocalSpace) != 0;
		const uint32_t base = r_it.first;
		dst.copy(src, r_it.old_first, base, r_it.old_count);

		for (uint32_t k = 0; k < r_it.spawn; ++k) {
			spawn_one(e, inst, r_it, k, dst, base + r_it.old_count + k, local);
		}
		const uint32_t total = r_it.old_count + r_it.spawn;
		uint32_t write = 0;
		uint32_t light_write = 0;
		std::array<float, kChunk> dt;
		std::array<uint8_t, kChunk> dead;
		std::array<float, kChunk> tn;
		std::array<float, kChunk> tq;
		OutputValues ov;
		for (uint32_t c0 = 0; c0 < total; c0 += uint32_t(kChunk)) {
			const uint32_t n = std::min<uint32_t>(uint32_t(kChunk), total - c0);
			for (uint32_t i = 0; i < n; ++i) {
				const uint32_t idx = c0 + i;
				if (idx < r_it.old_count) {
					dt[i] = r_it.dt_e;
				} else {
					const uint32_t k = idx - r_it.old_count;
					float f = 0;
					// INFERRED: a particle spawned inside a sub-step is aged from when the rate reached it there, so a fast emitter does not
					// clump. Settle: a retail capture of a fast emitter's spacing.
					if (r_it.rate_dt > 0) {
						f = clampf((float(k) + 1.0f - r_it.a0) / r_it.rate_dt, 0.0f, 1.0f);
					}
					dt[i] = (1.0f - f) * r_it.dt_e;
				}
				dead[i] = 0;
			}
			update_chunk(e, inst, r_it, dst, base + c0, n, dt.data(), dead.data(), tn.data(), tq.data(), local);

			output_values(e, inst, r_it, dst, base + c0, n, tn.data(), ov);
			for (uint32_t i = 0; i < n; ++i) {
				const uint32_t from = base + c0 + i;
				if (dead[i] != 0) {
					continue;
				}
				const uint32_t to = base + write;
				if (to != from) {
					dst.move_one(from, to);
				}
				if (!emit(e, inst, r_it, dst, to, i, tn[i], ov, local, light_write)) {
					++r_it.nonfinite;
					continue;
				}
				++write;
			}
		}
		r_it.alive = write;
		r_it.lights = light_write;
	}

	void spawn_one(const EmitterDef &p_e, const EmitterInstance &p_inst, const Item &p_it, uint32_t p_k, Soa &r_s, uint32_t p_at, bool p_local) {
		const uint32_t serial = p_it.first_serial + p_k;
		const uint64_t seed = p_inst.seed;
		const float te = p_it.te_spawn;
		const auto value = [&](ProcessorType p_type) {
			return slot_value(p_e, p_type, input_of(p_e.slot(p_type).input, 0.0f, te), seed, serial);
		};
		const ProcessorParams &pp = p_e.params;
		Vec3 pos{};
		if (p_e.has(ProcessorType::SpawnPosition)) {
			const Vec4 v = value(ProcessorType::SpawnPosition);
			pos = { v.x, v.y, v.z };
		}
		Vec3 dir{};
		if (p_e.has(ProcessorType::SpawnDirection)) {
			const Vec4 v = value(ProcessorType::SpawnDirection);
			dir = normalize_or_zero(Vec3{ v.x, v.y, v.z });
			// INFERRED: DirectionFromEmitterOrigin lerps the direction toward the spawn position's direction from the origin.
			// Settle: a note on SpawnDirectionData.
			const float k = pp.direction_from_emitter_origin;
			if (k != 0) {
				const Vec3 radial = normalize_or_zero(pos);
				dir = normalize_or_zero(Vec3{ dir.x + (radial.x - dir.x) * k, dir.y + (radial.y - dir.y) * k, dir.z + (radial.z - dir.z) * k });
			}
		}
		Vec3 vel{};
		if (p_e.has(ProcessorType::SpawnSpeed)) {
			vel = mul(dir, pp.speed * value(ProcessorType::SpawnSpeed).x);
		}
		Vec3 size{ 1, 1, 1 };
		if (p_e.has(ProcessorType::SpawnSize)) {
			const Vec4 v = value(ProcessorType::SpawnSize);
			size = { pp.size * v.x, pp.size * v.y, pp.size * v.z };
		}
		// INFERRED: Rotation and RotationSpeed are in half turns (times pi rad). Settle: a note on their unit.
		const float rotation = p_e.has(ProcessorType::SpawnRotation) ? pp.rotation * value(ProcessorType::SpawnRotation).x * kPi : 0.0f;
		const float rotation_speed = p_e.has(ProcessorType::SpawnRotationSpeed) ? pp.rotation_speed * value(ProcessorType::SpawnRotationSpeed).x * kPi : 0.0f;
		Vec3 axis{};
		if (p_e.has(ProcessorType::SpawnOrientation)) {
			const Vec4 v = value(ProcessorType::SpawnOrientation);
			axis = { v.x, v.y, v.z };
		}
		// INFERRED: a Pre on SpawnAnimationFrame replaces AnimationFrame (0-based); SpawnAnimation's Pre scales AnimationSpeed
		// and its DefaultValues are ignored. Settle: a note on SpawnAnimationFrameData and SpawnAnimationData.
		float frame = 0;
		if (p_e.has(ProcessorType::SpawnAnimationFrame)) {
			frame = p_e.slot(ProcessorType::SpawnAnimationFrame).evaluator != kNoEvaluator ? value(ProcessorType::SpawnAnimationFrame).x : float(pp.animation_frame);
		}
		float frame_rate = 0;
		if (p_e.has(ProcessorType::SpawnAnimation)) {
			frame_rate = pp.animation_speed * (p_e.slot(ProcessorType::SpawnAnimation).evaluator != kNoEvaluator ? value(ProcessorType::SpawnAnimation).x : 1.0f);
		}
		// INFERRED: UpdateAgeData.Lifetime is the particle's life, EmitterTemplateData.Lifetime the spawn window (research
		// gap-r2 2.1). Settle: a note on the two Lifetimes.
		const float life = p_e.has(ProcessorType::UpdateAge) ? pp.particle_lifetime * value(ProcessorType::UpdateAge).x : 0.0f;
		// INFERRED: PointLightRandomIntensityMin/Max is drawn once per particle. Settle: a note on ActAsPointLight particles.
		float light = 1.0f;
		if ((p_e.tmpl.flags & kEmitterActAsPointLight) != 0) {
			light = fx_uniform(p_e.tmpl.light.random_min, p_e.tmpl.light.random_max, draw(seed, serial, kSlotLight, 0));
		}
		Vec3 inherit{};
		if (p_e.has(ProcessorType::SpawnDirection) && pp.inherit_speed_and_direction) {
			inherit = p_inst.source_velocity;
		}
		if (p_local) {
			vel = add(vel, unrotate(p_inst.transform, inherit));
		} else {
			pos = apply(p_inst.transform, pos);
			vel = add(rotate(p_inst.transform, vel), inherit);
		}
		r_s.f[kPx][p_at] = pos.x;
		r_s.f[kPy][p_at] = pos.y;
		r_s.f[kPz][p_at] = pos.z;
		r_s.f[kVx][p_at] = vel.x;
		r_s.f[kVy][p_at] = vel.y;
		r_s.f[kVz][p_at] = vel.z;
		r_s.f[kSx][p_at] = size.x;
		r_s.f[kSy][p_at] = size.y;
		r_s.f[kSz][p_at] = size.z;
		r_s.f[kRot][p_at] = rotation;
		r_s.f[kRspd][p_at] = rotation_speed;
		r_s.f[kFrame][p_at] = frame;
		r_s.f[kFrate][p_at] = frame_rate;
		r_s.f[kAge][p_at] = 0.0f;
		r_s.f[kLife][p_at] = life;
		r_s.f[kAx][p_at] = axis.x;
		r_s.f[kAy][p_at] = axis.y;
		r_s.f[kAz][p_at] = axis.z;
		r_s.f[kLight][p_at] = light;
		r_s.serial[p_at] = serial;
	}

	struct Values {
		bool constant = true;
		Vec4 c;
		std::array<float, kChunk> x, y, z;
	};

	static bool draws(EvaluatorType p_type) {
		return p_type == EvaluatorType::Random || p_type == EvaluatorType::RandomXyz || p_type == EvaluatorType::Box || p_type == EvaluatorType::Sphere ||
				p_type == EvaluatorType::RotateVector;
	}

	void values(const EmitterDef &p_e, ProcessorType p_type, const Item &p_it, const EmitterInstance &p_inst, const Soa &p_s, uint32_t p_at, uint32_t p_n,
			const float *p_t, bool p_xyz, Values &r_v) const {
		const ProcessorSlot &slot = p_e.slot(p_type);
		if (slot.evaluator == kNoEvaluator) {
			r_v.constant = true;
			r_v.c = slot.default_values;
			return;
		}
		const EvaluatorDef &ev = p_e.evaluators[size_t(slot.evaluator)];
		const bool per_particle_input = slot.input == EvaluatorInput::NormTime;
		if (!per_particle_input && !draws(ev.type)) {
			r_v.constant = true;
			r_v.c = eval_one(p_e, ev, uint32_t(p_type), input_of(slot.input, 0, p_it.te), p_inst.seed, 0, slot.default_values);
			return;
		}
		r_v.constant = false;
		if (slot.input == EvaluatorInput::NormTime && ev.type == EvaluatorType::Polynomial) {
			const PolynomialDef &pd = ev.polynomial;
			const Vec4 c = pd.coefficients;
			for (uint32_t i = 0; i < p_n; ++i) {
				const float tt = p_t[i];
				const float f = ((c.x * tt + c.y) * tt + c.z) * tt + c.w;
				r_v.x[i] = clampf(f, pd.min_clamp, pd.max_clamp) * pd.scale;
			}
			if (p_xyz) {
				std::memcpy(r_v.y.data(), r_v.x.data(), p_n * sizeof(float));
				std::memcpy(r_v.z.data(), r_v.x.data(), p_n * sizeof(float));
			}
			return;
		}
		if (slot.input == EvaluatorInput::NormTime && ev.type == EvaluatorType::PolynomialColorInterp) {
			const ColorInterpDef &ci = ev.color_interp;
			const Vec4 c = ci.coefficients;
			for (uint32_t i = 0; i < p_n; ++i) {
				const float tt = p_t[i];
				const float f = clampf(((c.x * tt + c.y) * tt + c.z) * tt + c.w, 0.0f, 1.0f);
				r_v.x[i] = ci.color1.x + (ci.color0.x - ci.color1.x) * f;
				r_v.y[i] = ci.color1.y + (ci.color0.y - ci.color1.y) * f;
				r_v.z[i] = ci.color1.z + (ci.color0.z - ci.color1.z) * f;
			}
			return;
		}
		for (uint32_t i = 0; i < p_n; ++i) {
			const uint32_t k = p_at + i;
			const Vec4 v = eval_one(p_e, ev, uint32_t(p_type), input_of(slot.input, p_t[i], p_it.te), p_inst.seed, p_s.serial[k], slot.default_values);
			r_v.x[i] = v.x;
			r_v.y[i] = v.y;
			r_v.z[i] = v.z;
		}
	}

	void update_chunk(const EmitterDef &p_e, const EmitterInstance &p_inst, const Item &p_it, Soa &r_s, uint32_t p_at, uint32_t p_n, const float *p_dt,
			uint8_t *r_dead, float *r_t, float *r_tq, bool p_local) {
		const ProcessorParams &pp = p_e.params;
		float *px = r_s.f[kPx].data() + p_at;
		float *py = r_s.f[kPy].data() + p_at;
		float *pz = r_s.f[kPz].data() + p_at;
		float *vx = r_s.f[kVx].data() + p_at;
		float *vy = r_s.f[kVy].data() + p_at;
		float *vz = r_s.f[kVz].data() + p_at;
		float *age = r_s.f[kAge].data() + p_at;
		const float *life = r_s.f[kLife].data() + p_at;
		float *t = r_t;
		const float *tu = r_tq;
		Values v;

		const bool has_age = p_e.has(ProcessorType::UpdateAge);
		for (uint32_t i = 0; i < p_n; ++i) {
			const float before = age[i];
			age[i] = before + p_dt[i];
			if (life[i] > 0) {
				const float tt = age[i] / life[i];
				t[i] = tt < 1.0f ? tt : 1.0f;
				// SOURCE: notes R21-FX-quads checker correction 3: update evaluators get the old age rounded up to the
				// next 1/30 s boundary; the render builder gets the exact stored age (t).
				r_tq[i] = fx_update_evaluator_age(before / life[i], life[i]);
				r_dead[i] = tt >= 1.0f ? 1 : 0;
			} else {
				t[i] = 0.0f;
				r_tq[i] = 0.0f;
				r_dead[i] = (has_age && before > 0) ? 1 : 0;
			}
		}
		// INFERRED: without UpdateAge, particles die when the emitter's window ends. Settle: a note on emitters without it.
		if (p_it.kill_all || (!has_age && p_it.window_over)) {
			for (uint32_t i = 0; i < p_n; ++i) {
				r_dead[i] = 1;
			}
			return;
		}

		if (p_e.has(ProcessorType::AirResistance)) {
			values(p_e, ProcessorType::AirResistance, p_it, p_inst, r_s, p_at, p_n, tu, false, v);
			// INFERRED: drag scales the velocity by exp(-DragFactor x value x dt). Settle: a note on AirResistanceData.
			const float f_full = v.constant ? std::exp(-(pp.drag * v.c.x) * p_it.dt_e) : 0.0f;
			for (uint32_t i = 0; i < p_n; ++i) {
				const float k = pp.drag * (v.constant ? v.c.x : v.x[i]);
				const float f = v.constant && p_dt[i] == p_it.dt_e ? f_full : std::exp(-k * p_dt[i]);
				vx[i] *= f;
				vy[i] *= f;
				vz[i] *= f;
			}
		}

		if (p_e.has(ProcessorType::Gravity)) {
			values(p_e, ProcessorType::Gravity, p_it, p_inst, r_s, p_at, p_n, tu, false, v);
			// INFERRED: a positive GravityData.Gravity pulls along world -y, local-space emitters too. Settle: a note on GravityData.
			const Vec3 down = p_local ? unrotate(p_inst.transform, Vec3{ 0, -1, 0 }) : Vec3{ 0, -1, 0 };
			for (uint32_t i = 0; i < p_n; ++i) {
				const float a = pp.gravity * (v.constant ? v.c.x : v.x[i]) * p_dt[i];
				vx[i] += down.x * a;
				vy[i] += down.y * a;
				vz[i] += down.z * a;
			}
		}

		if (p_e.has(ProcessorType::LocalForce)) {
			values(p_e, ProcessorType::LocalForce, p_it, p_inst, r_s, p_at, p_n, tu, true, v);
			// INFERRED: LocalForce is an acceleration in the emitter's frame. Settle: a note on LocalForceData.
			const Vec3 &f = pp.local_force;
			for (uint32_t i = 0; i < p_n; ++i) {
				const Vec3 lf = v.constant ? Vec3{ f.x * v.c.x, f.y * v.c.y, f.z * v.c.z } : Vec3{ f.x * v.x[i], f.y * v.y[i], f.z * v.z[i] };
				const Vec3 a = p_local ? lf : rotate(p_inst.transform, lf);
				vx[i] += a.x * p_dt[i];
				vy[i] += a.y * p_dt[i];
				vz[i] += a.z * p_dt[i];
			}
		}

		if (p_e.has(ProcessorType::Turbulance) && pp.turbulence != 0) {
			values(p_e, ProcessorType::Turbulance, p_it, p_inst, r_s, p_at, p_n, tu, false, v);
			// STAND-IN: turbulence is a per-particle unit vector of value noise, linear between knots, times Intensity (research
			// gap-r2 10 leaves the noise open). Settle: a note on TurbulanceData.
			const uint32_t *serial = r_s.serial.data() + p_at;
			for (uint32_t i = 0; i < p_n; ++i) {
				const float a = age[i] * kTurbulenceKnotsPerSecond;
				const float kf = std::floor(std::fmax(0.0f, a));
				const uint32_t k = uint32_t(std::fmin(kf, 4.0e9f));
				const float frac = std::fmax(0.0f, a) - kf;
				Vec3 n0{}, n1{};
				float *n0p = &n0.x;
				float *n1p = &n1.x;
				for (uint32_t axis = 0; axis < 3; ++axis) {
					n0p[axis] = 2.0f * draw(p_inst.seed, serial[i], kSlotTurbulence, k * 3 + axis) - 1.0f;
					n1p[axis] = 2.0f * draw(p_inst.seed, serial[i], kSlotTurbulence, (k + 1) * 3 + axis) - 1.0f;
				}
				const Vec3 nv = normalize_or_zero(Vec3{ n0.x + (n1.x - n0.x) * frac, n0.y + (n1.y - n0.y) * frac, n0.z + (n1.z - n0.z) * frac });
				const float s = pp.turbulence * (v.constant ? v.c.x : v.x[i]) * p_dt[i];
				vx[i] += nv.x * s;
				vy[i] += nv.y * s;
				vz[i] += nv.z * s;
			}
		}

		if (p_e.has(ProcessorType::UpdateLinearVelocity)) {
			for (uint32_t i = 0; i < p_n; ++i) {
				px[i] += vx[i] * p_dt[i];
				py[i] += vy[i] * p_dt[i];
				pz[i] += vz[i] * p_dt[i];
			}
		}
		if (p_e.has(ProcessorType::UpdateRotation)) {
			values(p_e, ProcessorType::UpdateRotation, p_it, p_inst, r_s, p_at, p_n, tu, false, v);
			float *rot = r_s.f[kRot].data() + p_at;
			const float *rspd = r_s.f[kRspd].data() + p_at;
			for (uint32_t i = 0; i < p_n; ++i) {
				rot[i] += rspd[i] * (v.constant ? v.c.x : v.x[i]) * p_dt[i];
			}
		}
		if (p_e.has(ProcessorType::UpdateTextureCoords)) {
			values(p_e, ProcessorType::UpdateTextureCoords, p_it, p_inst, r_s, p_at, p_n, tu, false, v);
			// INFERRED: the flipbook advances by the spawn frame rate times the slot's value per second and wraps.
			// Settle: a note on UpdateTextureCoordsData.
			float *frame = r_s.f[kFrame].data() + p_at;
			const float *frate = r_s.f[kFrate].data() + p_at;

			const float count = float(p_e.texture.frame_count);
			for (uint32_t i = 0; i < p_n; ++i) {
				float f = frame[i] + frate[i] * (v.constant ? v.c.x : v.x[i]) * p_dt[i];
				if (f >= count && f < 2.0f * count) {
					f -= count;
				} else if (f < 0.0f && f >= -count) {
					f += count;
				}
				frame[i] = f;
			}
		}
	}

	static float norm_time(float p_age, float p_life) {
		if (p_life > 0) {
			const float tt = p_age / p_life;
			return tt < 1.0f ? tt : 1.0f;
		}
		return 0.0f;
	}

	struct OutputValues {
		Values size, size_x, size_y, size_z, color, alpha, alpha_min, alpha_max, alpha_scale;
		bool has_size = false, has_size_x = false, has_size_y = false, has_size_z = false, has_color = false, color_eval = false, has_alpha = false,
			 has_alpha_min = false, has_alpha_max = false, has_alpha_scale = false;
	};

	void output_values(const EmitterDef &p_e, const EmitterInstance &p_inst, const Item &p_it, const Soa &p_s, uint32_t p_at, uint32_t p_n, const float *p_t,
			OutputValues &r_o) const {
		const auto one = [&](ProcessorType p_type, bool p_xyz, bool &r_has, Values &r_v) {
			r_has = p_e.has(p_type);
			if (r_has) {
				values(p_e, p_type, p_it, p_inst, p_s, p_at, p_n, p_t, p_xyz, r_v);
			}
		};
		one(ProcessorType::UpdateSize, true, r_o.has_size, r_o.size);
		one(ProcessorType::UpdateSizeX, false, r_o.has_size_x, r_o.size_x);
		one(ProcessorType::UpdateSizeY, false, r_o.has_size_y, r_o.size_y);
		one(ProcessorType::UpdateSizeZ, false, r_o.has_size_z, r_o.size_z);
		r_o.has_color = p_e.has(ProcessorType::UpdateColor);
		r_o.color_eval = r_o.has_color && p_e.slot(ProcessorType::UpdateColor).evaluator != kNoEvaluator;
		if (r_o.color_eval) {
			values(p_e, ProcessorType::UpdateColor, p_it, p_inst, p_s, p_at, p_n, p_t, true, r_o.color);
		}
		one(ProcessorType::UpdateTransparency, false, r_o.has_alpha, r_o.alpha);
		one(ProcessorType::UpdateAlphaLevelMin, false, r_o.has_alpha_min, r_o.alpha_min);
		one(ProcessorType::UpdateAlphaLevelMax, false, r_o.has_alpha_max, r_o.alpha_max);
		one(ProcessorType::UpdateAlphaLevelScale, false, r_o.has_alpha_scale, r_o.alpha_scale);
	}

	static float vx_of(const Values &p_v, uint32_t p_i) { return p_v.constant ? p_v.c.x : p_v.x[p_i]; }
	static Vec3 v3_of(const Values &p_v, uint32_t p_i) { return p_v.constant ? Vec3{ p_v.c.x, p_v.c.y, p_v.c.z } : Vec3{ p_v.x[p_i], p_v.y[p_i], p_v.z[p_i] }; }

	bool emit(const EmitterDef &p_e, const EmitterInstance &p_inst, const Item &p_it, const Soa &p_s, uint32_t p_at, uint32_t p_i, float p_t,
			const OutputValues &p_o, bool p_local, uint32_t &r_light) {
		const float t = p_t;
		const uint32_t serial = p_s.serial[p_at];
		const Vec3 vel{ p_s.f[kVx][p_at], p_s.f[kVy][p_at], p_s.f[kVz][p_at] };
		const ProcessorParams &pp = p_e.params;
		ParticleVertex out;
		Vec3 pos{ p_s.f[kPx][p_at], p_s.f[kPy][p_at], p_s.f[kPz][p_at] };
		Vec3 wvel = vel;
		if (p_local) {
			pos = apply(p_inst.transform, pos);
			wvel = rotate(p_inst.transform, vel);
		}
		out.position = pos;
		out.rotation = p_s.f[kRot][p_at];

		Vec3 size{ p_s.f[kSx][p_at], p_s.f[kSy][p_at], p_s.f[kSz][p_at] };
		if (p_o.has_size) {
			const Vec3 v = v3_of(p_o.size, p_i);
			size = { size.x * v.x, size.y * v.y, size.z * v.z };
		}
		if (p_o.has_size_x) {
			size.x *= vx_of(p_o.size_x, p_i);
		}
		if (p_o.has_size_y) {
			size.y *= vx_of(p_o.size_y, p_i);
		}
		if (p_o.has_size_z) {
			size.z *= vx_of(p_o.size_z, p_i);
		}
		out.size = size;

		float frame = p_s.f[kFrame][p_at];
		const float count = float(p_e.texture.frame_count);
		if (count > 0 && (frame < 0 || frame >= count)) {
			frame = std::fmod(frame, count);
			if (frame < 0) {
				frame += count;
			}
			if (frame >= count) {
				frame = 0;
			}
		}
		out.frame = frame;
		Vec3 rgb{ 1, 1, 1 };
		if (p_o.has_color) {
			rgb = pp.color;
			if (p_o.color_eval) {
				const Vec3 v = v3_of(p_o.color, p_i);
				rgb = { rgb.x * v.x, rgb.y * v.y, rgb.z * v.z };
			}
		}
		const float alpha = p_o.has_alpha ? vx_of(p_o.alpha, p_i) : 1.0f;
		out.color = { rgb.x, rgb.y, rgb.z, alpha };
		// INFERRED: a mesh particle turns by its SpawnOrientation angles and a DirectionAlignedQuad lies along its world
		// velocity. Settle: a note on SpawnOrientationData and the quad types.
		if (p_e.tmpl.emittable == EmittableType::ParticleMesh) {
			out.axis = { p_s.f[kAx][p_at], p_s.f[kAy][p_at], p_s.f[kAz][p_at] };
		} else if (p_e.tmpl.emittable == EmittableType::DirectionAlignedQuad) {
			out.axis = normalize_or_zero(wvel);
		}
		out.age = t;
		// INFERRED: the alpha levels are MinLevel x value, MaxLevel x value and the scale's value (research gap-r2 10 leaves
		// the math open). Settle: a note on UpdateAlphaLevelMin/Max/ScaleData.
		out.alpha_min = p_o.has_alpha_min ? pp.alpha_min_level * vx_of(p_o.alpha_min, p_i) : 0.0f;
		out.alpha_max = p_o.has_alpha_max ? pp.alpha_max_level * vx_of(p_o.alpha_max, p_i) : 1.0f;
		// INFERRED: the alpha scale is an erosion threshold fraction capped at 1; its curve's ScaleValue 2 in
		// fx_tree_generic_treefall_m's splinter turns clear texels opaque. Settle: a note on UpdateAlphaLevelScaleData.
		out.alpha_scale = p_o.has_alpha_scale ? std::clamp(vx_of(p_o.alpha_scale, p_i), 0.0f, 1.0f) : 1.0f;
		out.serial = serial;

		// WHY: a NaN or infinity in any output makes this zero-weighted sum non-zero, so one compare drops a broken particle.
		const float p0 = (out.position.x + out.position.y) + (out.position.z + vel.x);
		const float p1 = (vel.y + vel.z) + (out.size.x + out.size.y);
		const float p2 = (out.size.z + out.color.x) + (out.color.y + out.color.z);
		const float p3 = (out.color.w + out.frame) + (out.rotation + out.axis.x);
		const float p4 = (out.axis.y + out.axis.z) + (out.alpha_min + out.alpha_max);
		const float probe = (((p0 + p1) + (p2 + p3)) + (p4 + out.alpha_scale)) * 0.0f;
		if (probe != 0.0f) {
			return false;
		}
		ParticleLight light;
		if (p_it.light_first != kNone) {
			const PointLightDef &l = p_e.tmpl.light;
			// INFERRED: one light per live particle (research gap-r2 4): PointLightIntensity at its t times its random draw, radius
			// PointLightRadius at any particle size, at the turned PointLightPivot. Settle: a note on ActAsPointLight.
			const float intensity = evaluate_polynomial(l.intensity, t) * p_s.f[kLight][p_at];
			light.position = add(pos, rotate(p_inst.transform, l.pivot));
			light.radius = l.radius;
			light.color = mul(l.color, intensity);
			light.intensity = intensity;
			if (!finite(light.position) || !finite(light.color) || !std::isfinite(light.intensity)) {
				return false;
			}
		}

		vertices[p_at] = out;
		if (p_it.light_first != kNone) {
			lights[p_it.light_first + r_light] = light;
			++r_light;
		}
		return true;
	}

	void end_step() {
		if (substep >= substeps) {
			return;
		}
		const int next = 1 - cur;
		Soa &s = buf[next];
		uint32_t live = 0;
		for (Item &it : items) {
			EmitterInstance &inst = emitters[it.instance];
			inst.state_first = it.first;
			inst.state_count = it.alive;
			live += it.alive;
			stats.spawned += it.spawn;
			stats.died += uint64_t(it.old_count) + it.spawn - it.alive;
			stats.nonfinite_kills += it.nonfinite;
		}
		live_particles = live;
		cur = next;

		const size_t planned = items.size();
		for (size_t i = 0; i < planned; ++i) {
			const Item &it = items[i];
			const uint32_t pid = it.instance;
			if (it.spawn == 0) {
				continue;
			}
			const EffectDef &d = *effects[emitters[pid].effect].def;
			const EmitterDef &pe = d.emitters[emitters[pid].emitter];
			if (pe.children.empty()) {
				continue;
			}
			// INFERRED: each new parent particle starts one instance of each child emitter, at most MaxCount live per child (research
			// gap-r2 1.2 reads them as per-particle sub-emitters). Settle: a note on EmitterData.EmitterAssets.
			const uint32_t first = emitters[pid].state_first;
			const uint32_t count = emitters[pid].state_count;
			for (uint32_t k = 0; k < count; ++k) {
				const uint32_t serial = s.serial[first + k];
				if (serial < it.first_serial) {
					continue;
				}
				for (uint32_t c = 0; c < pe.children.size(); ++c) {
					EmitterInstance &p = emitters[pid];
					if (p.live_children[c] >= pe.tmpl.max_count) {
						++stats.emitter_starts_dropped;
						continue;
					}
					const uint32_t ce = pe.children[c];
					const uint32_t id = new_emitter(p.effect, ce, p.component, fx_child_seed(p.seed, ce, serial));
					if (id == kNone) {
						continue;
					}
					EmitterInstance &ci = emitters[id];
					EmitterInstance &pp = emitters[pid];
					ci.parent = pid;
					ci.parent_generation = pp.generation;
					ci.parent_serial = serial;
					ci.parent_child_slot = c;
					++pp.live_children[c];
				}
			}
		}

		for (size_t i = 0; i < planned; ++i) {
			const uint32_t id = items[i].instance;
			EmitterInstance &inst = emitters[id];
			if (!inst.active) {
				continue;
			}
			const EmitterDef &e = effects[inst.effect].def->emitters[inst.emitter];
			const bool repeat = (e.tmpl.flags & kEmitterRepeatParticleSpawning) != 0;
			const bool window_over = inst.stopped || (e.tmpl.lifetime > 0 && !repeat && inst.e_age >= e.tmpl.lifetime);
			if (inst.state_count == 0 && (window_over || inst.kill)) {
				retire_emitter(id);
			}
		}

		// SOURCE: notes R22-EN-fxmesh K2 and checker 2: the no-live-particles flag is the empty ring, and the live-child
		// flag is any child emitter whose ring holds live particles.
		parent_live_ids.clear();
		for (const uint32_t id : emitter_list) {
			const EmitterInstance &e = emitters[id];
			if (!e.active || e.state_count == 0 || e.parent == kNone) {
				continue;
			}
			const EmitterInstance &p = emitters[e.parent];
			if (p.active && p.generation == e.parent_generation && parent_live[e.parent] == 0) {
				parent_live[e.parent] = 1;
				parent_live_ids.push_back(e.parent);
			}
		}
		for (const uint32_t id : emitter_list) {
			EmitterInstance &e = emitters[id];
			if (!e.active) {
				continue;
			}
			e.probe_no_live = e.state_count == 0;
			e.probe_live_children = parent_live[id] != 0;
			sync_probe(id);
		}
		for (const uint32_t id : parent_live_ids) {
			parent_live[id] = 0;
		}

		outputs.clear();
		uint32_t vout = 0;
		uint32_t lout = 0;
		for (size_t i = 0; i < planned; ++i) {
			const Item &it = items[i];
			const EmitterInstance &inst = emitters[it.instance];
			if (!inst.active) {
				continue;
			}
			EmitterOutput o;
			const EffectSlot &fx = effects[inst.effect];
			o.effect = EffectHandle{ inst.effect, fx.generation };
			o.def = fx.def.get();
			o.owner = fx.start.owner;
			o.emitter = inst.emitter;
			o.component = inst.component;
			o.first_person = fx.start.first_person;
			o.first_particle = vout;
			o.particle_count = it.alive;
			if (it.alive > 0 && it.first != vout) {
				std::memmove(vertices.data() + vout, vertices.data() + it.first, size_t(it.alive) * sizeof(ParticleVertex));
			}
			vout += it.alive;
			o.first_light = lout;
			o.light_count = it.light_first == kNone ? 0 : it.lights;
			if (o.light_count > 0 && it.light_first != lout) {
				std::memmove(lights.data() + lout, lights.data() + it.light_first, size_t(o.light_count) * sizeof(ParticleLight));
			}
			lout += o.light_count;
			o.emitter_transform = inst.transform;
			o.emitter_instance = it.instance;
			o.emitter_generation = inst.generation;
			outputs.push_back(o);
		}
		particle_out = vout;
		light_out = lout;
		sweep();
		++substep;
		++stats.substeps;
		stats.live_effects = uint32_t(effect_list.size());
		stats.live_emitters = uint32_t(emitter_list.size());
		stats.live_particles = live_particles;
		stats.live_lights = lout;
	}
};

FxWorld::FxWorld(const FxWorldConfig &p_config) :
		impl_(std::make_unique<Impl>(p_config)) {}

FxWorld::~FxWorld() = default;

core::Result<EffectHandle> FxWorld::start(std::shared_ptr<const EffectDef> p_def, const EffectStart &p_start) {
	Impl &w = *impl_;
	if (!p_def) {
		++w.stats.refused_starts;
		return core::make_error("start: no def");
	}
	if (p_def->max_particles > w.cfg.max_particles || p_def->components.size() > kMaxEffectComponents) {
		++w.stats.refused_starts;
		return core::make_error("start: " + p_def->name + " needs " + std::to_string(p_def->max_particles) + " particles, the world holds " +
				std::to_string(w.cfg.max_particles));
	}

	// INFERRED: MaxInstanceCount counts the live instances of one blueprint per EffectStart::owner (a placement or a
	// shooter), not per blueprint. Settle: an answer to Q-FX2 (STATUS.md, open).
	uint32_t live = 0;
	uint32_t oldest = kNone;
	for (const uint32_t slot : w.effect_list) {
		const Impl::EffectSlot &s = w.effects[slot];
		if (s.active && !s.killed && !s.stopping && s.def == p_def && s.start.owner == p_start.owner) {
			++live;
			if (oldest == kNone || s.sequence < w.effects[oldest].sequence) {
				oldest = slot;
			}
		}
	}
	// STAND-IN: EmitterEntityData's own MaxInstanceCount and ResetInstanceWhenStarted are not applied.
	// Settle: a note on the component-level instance pools.
	if (live >= p_def->max_instance_count) {
		if (!p_def->reset_instance_when_started || oldest == kNone) {
			++w.stats.refused_starts;
			return core::make_error("start: " + p_def->name + ": instance pool full");
		}
		// INFERRED: ResetInstanceWhenStarted stops the oldest instance's spawning and ends its point lights; its particles live
		// out their life unless KillParticlesWithEmitter. Settle: an answer to Q-FX2 (STATUS.md, open).
		Impl::EffectSlot &old = w.effects[oldest];
		old.stopping = true;
		old.reset = true;
		w.ve_stop_slot(oldest);
		// SOURCE: notes R22-EN-fxmesh K2 and checker 2: the emitter reset routine clears the spawn-state flag and
		// sets the refresh-pending flag so the next transform setter takes the translation again.
		for (const uint32_t id : w.emitter_list) {
			Impl::EmitterInstance &e = w.emitters[id];
			if (e.active && e.effect == oldest) {
				e.probe_spawn_state = false;
				e.probe_pending = true;
				w.sync_probe(id);
			}
		}
		++w.stats.stolen_instances;
		for (const uint32_t id : w.emitter_list) {
			const Impl::EmitterInstance &e = w.emitters[id];
			if (e.active && e.effect == oldest && e.state_count > 0 &&
					(old.def->emitters[e.emitter].tmpl.flags & kEmitterActAsPointLight) != 0) {
				++w.stats.reset_lit_instances;
				break;
			}
		}
	}
	if (w.free_effects.empty()) {
		++w.stats.refused_starts;
		return core::make_error("start: world holds " + std::to_string(w.cfg.max_effects) + " effects");
	}
	const uint32_t slot = w.free_effects.back();
	w.free_effects.pop_back();
	Impl::EffectSlot &s = w.effects[slot];
	const uint32_t gen = s.generation + 1 == 0 ? 1 : s.generation + 1;
	s = Impl::EffectSlot{};
	s.generation = gen;
	s.active = true;
	s.def = std::move(p_def);
	s.start = p_start;
	s.start.start_age = std::isfinite(p_start.start_age) ? clampf(p_start.start_age, 0.0f, kMaxStartAge) : 0.0f;
	// SOURCE: notes R18-VG-treerem effect-matrix checker: the spawn handler receives the record's matrix verbatim,
	// and this handler composes its rows (scale included) without decomposing or normalising them.
	// INFERRED: the handler applies the rows' scale to emitter-local points; BF3's handler internals were not traced.
	// Settle: a note on how BF3's effect spawn handlers apply the matrix scale.
	s.base = compose(s.start.transform, s.def->transform);
	s.age = s.start.start_age;
	s.sequence = ++w.sequence;
	for (uint32_t c = 0; c < s.def->components.size(); ++c) {
		if (fx_component_selected(*s.def, c, s.start.seed, s.start.tier)) {
			Impl::set_bit(s.selected, c);
		}
	}
	w.effect_list.push_back(slot);
	w.ve_register_slot(slot);
	return EffectHandle{ slot, gen };
}

void FxWorld::stop(EffectHandle p_effect, StopMode p_mode) {
	Impl &w = *impl_;
	if (!alive(p_effect)) {
		return;
	}
	Impl::EffectSlot &s = w.effects[p_effect.slot];
	if (p_mode == StopMode::Kill) {
		s.killed = true;
	} else {
		s.stopping = true;
	}
	w.ve_stop_slot(p_effect.slot);
}

void FxWorld::clear() {
	Impl &w = *impl_;
	for (Impl::EffectSlot &s : w.effects) {
		s.active = false;
		s.killed = false;
		s.ve.clear();
		s.def.reset();
	}
	w.ve_records.clear();
	w.ve_dirty = false;
	for (Impl::EmitterInstance &e : w.emitters) {
		e.active = false;
	}
	for (EmitterProbeRecord &p : w.probe_records) {
		p = EmitterProbeRecord{};
	}
	w.probe_high = 0;
	w.effect_list.clear();
	w.emitter_list.clear();
	w.items.clear();
	w.outputs.clear();
	w.events.clear();
	w.particle_out = 0;
	w.light_out = 0;
	w.live_particles = 0;
	w.substeps = 0;
	w.substep = 0;
	w.sequence = 0;
	w.stats = FxStats{};
	w.reset_free_lists();
}

void FxWorld::set_transform(EffectHandle p_effect, const Transform &p_transform, const Vec3 &p_velocity) {
	if (!alive(p_effect)) {
		return;
	}
	Impl::EffectSlot &s = impl_->effects[p_effect.slot];
	s.start.transform = p_transform;
	s.start.velocity = p_velocity;
	s.base = compose(p_transform, s.def->transform);
}

void FxWorld::set_params(EffectHandle p_effect, const EmitterParams &p_params) {
	if (!alive(p_effect)) {
		return;
	}
	impl_->effects[p_effect.slot].start.params = p_params;
}

bool FxWorld::alive(EffectHandle p_effect) const {
	const Impl &w = *impl_;
	if (!p_effect.valid() || p_effect.slot >= w.effects.size()) {
		return false;
	}
	const Impl::EffectSlot &s = w.effects[p_effect.slot];
	return s.active && !s.killed && s.generation == p_effect.generation;
}

uint32_t FxWorld::begin_frame(float p_dt, const FxView &p_view) {
	Impl &w = *impl_;
	w.view = p_view;
	w.events.clear();
	w.substep = 0;
	w.substeps = 0;
	if (!std::isfinite(p_dt) || p_dt <= 0) {
		return 0;
	}
	if (p_dt > w.cfg.max_dt) {
		p_dt = w.cfg.max_dt;
		++w.stats.dt_clamped;
	}
	const float k = std::ceil(p_dt / w.cfg.max_substep);
	w.substeps = std::max(1u, uint32_t(std::fmin(k, 1.0e6f)));
	w.sub_dt = p_dt / float(w.substeps);
	++w.stats.steps;
	return w.substeps;
}

size_t FxWorld::begin_step() {
	return impl_->begin_step();
}

void FxWorld::run_items(size_t p_first, size_t p_count) {
	Impl &w = *impl_;
	const size_t end = std::min(w.items.size(), p_first + std::min(p_count, w.items.size()));
	for (size_t i = p_first; i < end; ++i) {
		w.run_item(w.items[i]);
	}
}

void FxWorld::end_step() {
	impl_->end_step();
}

void FxWorld::step(float p_dt, const FxView &p_view, unsigned p_lanes) {
	const uint32_t k = begin_frame(p_dt, p_view);
	for (uint32_t s = 0; s < k; ++s) {
		const size_t n = begin_step();
		if (p_lanes <= 1 || n <= 1) {
			run_items(0, n);
		} else {
			core::parallel_for(n, [&](size_t i) { run_items(i, 1); }, p_lanes);
		}
		end_step();
	}
}

std::span<const EmitterOutput> FxWorld::outputs() const {
	return impl_->outputs;
}
std::span<const EmitterProbeRecord> FxWorld::emitter_probes() const {
	return std::span<const EmitterProbeRecord>(impl_->probe_records.data(), impl_->probe_high);
}
std::span<const ParticleVertex> FxWorld::particles() const {
	return std::span<const ParticleVertex>(impl_->vertices.data(), impl_->particle_out);
}
std::span<const ParticleLight> FxWorld::lights() const {
	return std::span<const ParticleLight>(impl_->lights.data(), impl_->light_out);
}
std::span<const FxEvent> FxWorld::events() const {
	return impl_->events;
}
const FxStats &FxWorld::stats() const {
	return impl_->stats;
}
const FxWorldConfig &FxWorld::config() const {
	return impl_->cfg;
}

std::map<std::string, uint32_t> FxWorld::active_effect_blueprints() const {
	const Impl &w = *impl_;
	std::map<std::string, uint32_t> out;
	for (const uint32_t slot : w.effect_list) {
		const Impl::EffectSlot &s = w.effects[slot];
		if (s.active && !s.killed && s.def) {
			++out[s.def->name];
		}
	}
	return out;
}

float effect_environment_visibility(const EffectComponentDef &p_component, float p_age, const Vec3 &p_position,
		const FxView &p_view) {
	Transform world;
	world.trans = p_position;
	return environment_visibility(p_component, p_age, world, p_view, nullptr, nullptr);
}

// SOURCE: notes R18-VE-effectve R7 and its checker: each VE record holds the maximum over its live instances, and
// weights still reach LookBridge paired with the source effect blueprint of each live component.
std::vector<EffectEnvironmentVisibility> FxWorld::active_effect_environments(const FxView &p_view) const {
	Impl &w = *impl_;
	for (const uint32_t slot : w.effect_list) {
		w.ve_update_slot(slot, p_view);
	}
	if (w.ve_dirty) {
		w.ve_dirty = false;
		++w.stats.ve_reblends;
	}
	std::map<std::pair<std::string, std::string>, EffectEnvironmentVisibility> out;
	for (const uint32_t slot : w.effect_list) {
		const Impl::EffectSlot &s = w.effects[slot];
		if (!s.active || s.killed || s.stopping || !s.def) {
			continue;
		}
		const EffectDef &d = *s.def;
		for (uint32_t c = 0; c < d.components.size() && c < s.ve.size(); ++c) {
			const EffectComponentDef &comp = d.components[c];
			const Impl::VeInstance &v = s.ve[c];
			if (comp.kind != ComponentKind::VisualEnvironment || !v.registered || !Impl::bit(s.started, c) ||
					!Impl::bit(s.selected, c)) {
				continue;
			}
			const auto found = w.ve_records.find(v.key);
			if (found == w.ve_records.end() || !(found->second.visibility > 0.0f)) {
				continue;
			}
			const Impl::VeRecord &record = found->second;
			const auto key = std::make_pair(d.name, record.environment);
			const auto known = out.find(key);
			if (known == out.end() || known->second.visibility < record.visibility) {
				EffectEnvironmentVisibility entry;
				entry.source = key.first;
				entry.environment = key.second;
				entry.visibility = record.visibility;
				entry.position = { record.position.x, record.position.y, record.position.z, record.position.w };
				out[key] = std::move(entry);
			}
		}
	}
	std::vector<EffectEnvironmentVisibility> result;
	result.reserve(out.size());
	for (const auto &[key, entry] : out) {
		result.push_back(entry);
	}
	return result;
}

}
