#include <doctest/doctest.h>

#include "bf3/core/cache/disk_cache.h"
#include "bf3/core/path_guard.h"
#include "bf3/fx/effect_cache.h"
#include "bf3/fx/effect_compiler.h"
#include "bf3/fx/effect_library.h"
#include "bf3/fx/fx_harness.h"
#include "bf3/fx/simulator.h"
#include "fx_test_support.h"
#include "test_scratch.h"
#include "test_support.h"

#include <windows.h>
#undef near

#include <cmath>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

using namespace bf3::fx;
using fxt::DocBuilder;
using fxt::EffectBuilder;
using fxt::f32;
using fxt::flag;
using fxt::i32;
using fxt::raw;
using fxt::v3;
using fxt::v4;

namespace {

bool near_value(float p_a, float p_b, float p_eps = 1e-4f) {
	return std::fabs(p_a - p_b) <= p_eps;
}

constexpr uint32_t kNormTime = 1, kEmitterNormTime = 2, kOne = 3;

DocBuilder simple_doc(uint32_t p_seed, uint32_t p_max_count = 8, float p_rate = 10, float p_life = 1, float p_window = 0) {
	DocBuilder d(p_seed, p_max_count, p_window);
	d.proc("SpawnRateData", { { "SpawnRate", f32(p_rate) }, { "DistributeOverTime", flag(true) } }, kOne);
	d.proc("UpdateAgeData", { { "Lifetime", f32(p_life) } }, kNormTime);
	d.proc("UpdateLinearVelocityData");
	const uint32_t tr = d.proc("UpdateTransparencyData", { { "CullThreshold", f32(0) } });
	d.pre(tr, "PolynomialData", DocBuilder::poly(0, -1.9477582f, 0.95294344f, 1.0f));
	return d;
}

void run_frames(FxWorld &r_world, float p_dt, uint32_t p_frames) {
	for (uint32_t i = 0; i < p_frames; ++i) {
		fx_step_frame(r_world, p_dt);
	}
}

EffectStart start_with(uint64_t p_seed) {
	EffectStart s;
	s.seed = p_seed;
	return s;
}

struct TempCache {
	bf3::test::ScratchDir dir;
	std::filesystem::path root;
	std::filesystem::path fence;
	bf3::core::Cache cache;
	bool open = false;

	explicit TempCache(const char *p_name) : dir(std::string("fx-") + p_name) {
		const std::filesystem::path base = dir.path();
		std::error_code ec;
		std::filesystem::remove_all(base, ec);
		std::filesystem::create_directories(base / "fence", ec);
		root = base / "cache";
		fence = base / "fence";
		bf3::core::CacheOptions o;
		o.root = root;
		o.guard.add_protected_root(fence);
		std::string detail;
		open = cache.open(std::move(o), &detail) == bf3::core::CacheStatus::Ok;
	}
	~TempCache() {
		cache = bf3::core::Cache();
		std::error_code ec;
		std::filesystem::remove_all(root.parent_path(), ec);
	}
};

FxSources sources_of(const fxt::MemResolver &p_db) {
	FxSources s;
	s.db = &p_db;
	s.digest = [&p_db](std::string_view p_name) { return p_db.digest(p_name); };
	return s;
}

}

TEST_SUITE("fx-unit") {

TEST_CASE("compile: a synthetic blueprint with an emitter, a child and a sound") {
	fxt::MemResolver db;
	DocBuilder child = simple_doc(20, 4, 20, 0.25f);
	REQUIRE(db.set("fx/test/child", child.p));
	DocBuilder parent = simple_doc(10, 8, 10, 1);
	const uint32_t em = parent.proc("EmitterData", {});
	{
		fxt::Array a;
		a.words.push_back(parent.p.ext(20, 1).word);
		fxt::set(parent.p.instances[em].values, "EmitterAssets", parent.p.array(std::move(a)));
	}
	const uint32_t tc = parent.proc("UpdateTextureCoordsData",
			{ { "TextureBlendValue", f32(1) },
					{ "TextureInfo1",
							fxt::st({ { "TextureName", parent.p.str("FX/Textures/Test_01") }, { "NormalmapName", parent.p.str("systems/emitter/defaultnormalmap") },
									{ "EnableAnimation", flag(true) }, { "AnimationFrameCount", f32(16) }, { "AnimationFrameColumnCount", f32(4) } }) } });
	(void)tc;
	REQUIRE(db.set("fx/test/parent", parent.p));
	REQUIRE(db.set("sound/test/patch", fxt::target(30)));
	EffectBuilder fx(40, 3);
	fx.emitter(10, 0.5f);
	fx.sound(30);
	REQUIRE(db.set("fx/test/effect", fx.done()));

	CompileContext ctx;
	ctx.db = &db;
	const bf3::core::Result<EffectDef> d = compile_effect("fx/test/effect", ctx);
	REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
	CHECK(d->max_instance_count == 3);
	REQUIRE(d->components.size() == 2);
	CHECK(d->components[0].kind == ComponentKind::Emitter);
	CHECK(d->components[0].spawn_probability == 0.5f);
	CHECK(d->components[1].kind == ComponentKind::Sound);
	CHECK(d->components[1].asset == "sound/test/patch");
	REQUIRE(d->emitters.size() == 2);
	const EmitterDef &p = d->emitters[0];
	CHECK(p.name == "fx/test/parent");
	CHECK(p.tmpl.max_count == 8);
	CHECK(p.has(ProcessorType::SpawnRate));
	CHECK(p.params.spawn_rate == 10.0f);
	CHECK(p.params.particle_lifetime == 1.0f);
	CHECK(p.texture.texture == "fx/textures/test_01");
	CHECK(p.texture.frame_count == 16);
	CHECK(p.texture.frame_columns == 4);
	REQUIRE(p.children.size() == 1);
	CHECK(d->emitters[p.children[0]].name == "fx/test/child");
	CHECK((d->emitters[p.children[0]].tmpl.flags & kEmitterChild) != 0);
	CHECK(d->max_particles == 8 * (1 + 4));
	const ProcessorSlot &tr = p.slot(ProcessorType::UpdateTransparency);
	REQUIRE(tr.evaluator != kNoEvaluator);
	const EvaluatorDef &ev = p.evaluators[size_t(tr.evaluator)];
	CHECK(ev.type == EvaluatorType::Polynomial);

	CHECK(evaluate_polynomial(ev.polynomial, 0.0f) == 1.0f);
	CHECK(evaluate_polynomial(ev.polynomial, 1.0f) == doctest::Approx(0.00518524).epsilon(1e-4));

	const std::set<std::string> deps(ctx.sources.begin(), ctx.sources.end());
	CHECK(deps.contains("fx/test/effect"));
	CHECK(deps.contains("fx/test/parent"));
	CHECK(deps.contains("fx/test/child"));
	CHECK(deps.contains("sound/test/patch"));

	const std::vector<uint8_t> blob = encode_effect_def(*d);
	const bf3::core::Result<EffectDef> back = decode_effect_def(blob);
	REQUIRE(back.ok());
	CHECK(format_effect_def(*back) == format_effect_def(*d));
	CHECK(encode_effect_def(*back) == blob);
	std::vector<uint8_t> longer = blob;
	longer.push_back(0);
	CHECK_FALSE(decode_effect_def(longer).ok());

	CompileContext c2;
	c2.db = &db;
	const bf3::core::Result<EffectDef> w = compile_emitter_effect("fx/test/parent", c2);
	REQUIRE(w.ok());
	CHECK(w->components.size() == 1);
	CHECK(w->max_instance_count == 1);
	CHECK(w->max_particles == 40);
}

TEST_CASE("compile: G2 clamp then scale, colour interpolation endpoints") {
	fxt::MemResolver db;
	DocBuilder d(1, 6, 0.1f);
	d.proc("SpawnRateData", { { "SpawnRate", f32(100) }, { "DistributeOverTime", flag(true) } }, kOne);
	const uint32_t tr = d.proc("UpdateTransparencyData", { { "CullThreshold", f32(0) } });
	d.pre(tr, "PolynomialData", DocBuilder::poly(0, -1.117318f, 0, 1.1179048f, 0, 1, 0.1f));
	const uint32_t col = d.proc("UpdateColorData", { { "Color", v3(1, 1, 1) } });
	d.pre(col, "PolynomialColorInterpData", { { "Coefficients", v4(0, 0, 1, 0) }, { "Color0", v3(10, 20, 30) }, { "Color1", v3(1, 2, 3) } });
	REQUIRE(db.set("fx/test/rapid", d.p));
	CompileContext ctx;
	ctx.db = &db;
	const bf3::core::Result<std::vector<EmitterDef>> e = compile_emitter("fx/test/rapid", ctx);
	REQUIRE(e.ok());
	const EmitterDef &em = e->front();
	const EvaluatorDef &a = em.evaluators[size_t(em.slot(ProcessorType::UpdateTransparency).evaluator)];
	CHECK(evaluate_polynomial(a.polynomial, 0.0f) == doctest::Approx(0.1f).epsilon(1e-6));
	const EvaluatorDef &c = em.evaluators[size_t(em.slot(ProcessorType::UpdateColor).evaluator)];
	const Vec3 at0 = evaluate_color_interp(c.color_interp.coefficients, c.color_interp.color0, c.color_interp.color1, 0.0f);
	const Vec3 at1 = evaluate_color_interp(c.color_interp.coefficients, c.color_interp.color0, c.color_interp.color1, 1.0f);
	CHECK(at0.x == 1.0f);
	CHECK(at1.z == 30.0f);
}

TEST_CASE("compile: unknown types, unknown enumerators, cycles, base emitters, flipbooks") {
	fxt::MemResolver db;
	{
		DocBuilder d = simple_doc(1);
		d.proc("MysteryProcessorData");
		REQUIRE(db.set("fx/test/mystery", d.p));
		CompileContext ctx;
		ctx.db = &db;
		CHECK_FALSE(compile_emitter("fx/test/mystery", ctx).ok());
		CHECK(ctx.unknown_types == std::vector<std::string>{ "MysteryProcessorData" });
	}
	{
		DocBuilder d = simple_doc(2);
		fxt::set(d.tmpl(), "EmittableType", raw(7));
		REQUIRE(db.set("fx/test/ribbon", d.p));
		CompileContext ctx;
		ctx.db = &db;
		CHECK_FALSE(compile_emitter("fx/test/ribbon", ctx).ok());
		REQUIRE(ctx.unknown_enumerators.size() == 1);
		CHECK(ctx.unknown_enumerators[0].find("Ribbon") != std::string::npos);
	}
	{
		DocBuilder d = simple_doc(3);
		fxt::set(d.p.instances[d.last].values, "NextProcessor", d.p.ref(2));
		REQUIRE(db.set("fx/test/cycle", d.p));
		CompileContext ctx;
		ctx.db = &db;
		const auto r = compile_emitter("fx/test/cycle", ctx);
		REQUIRE_FALSE(r.ok());
		CHECK(r.error().message.find("cycle") != std::string::npos);
	}
	{

		REQUIRE(db.set("fx/test/base", simple_doc(4, 5, 7, 2).p));
		DocBuilder d(5, 9);
		d.proc("BaseEmitterData", { { "EmitterAsset", d.p.ext(4, 1) } });
		REQUIRE(db.set("fx/test/derived", d.p));
		CompileContext ctx;
		ctx.db = &db;
		const auto r = compile_emitter("fx/test/derived", ctx);
		REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
		CHECK(r->front().base == "fx/test/base");
		CHECK((r->front().tmpl.flags & kEmitterDerived) != 0);
		CHECK(r->front().tmpl.max_count == 9);
		CHECK(r->front().params.spawn_rate == 7.0f);
	}
	{

		for (const float frames : { 0.0f, 2.5f }) {
			DocBuilder d = simple_doc(6);
			d.proc("UpdateTextureCoordsData",
					{ { "TextureBlendValue", f32(1) },
							{ "TextureInfo1", fxt::st({ { "AnimationFrameCount", f32(frames) }, { "AnimationFrameColumnCount", f32(0) } }) } });
			REQUIRE(db.set("fx/test/flipbook", d.p));
			CompileContext ctx;
			ctx.db = &db;
			const auto r = compile_emitter("fx/test/flipbook", ctx);
			if (frames == 0) {
				REQUIRE(r.ok());
				CHECK(r->front().texture.frame_count == 1);
				CHECK(ctx.stats.flipbooks_normalised == 1);
			} else {
				CHECK_FALSE(r.ok());
			}
		}
	}
}

TEST_CASE("library: one def per name, failures remembered, bindings per emitter") {
	fxt::MemResolver db;
	REQUIRE(db.set("fx/test/a", simple_doc(1).p));
	EffectBuilder fx(9);
	fx.emitter(1);
	REQUIRE(db.set("fx/test/effect", fx.done()));
	EffectLibrary::Sources src;
	src.fx = sources_of(db);
	EffectLibrary lib(src);
	const auto a = lib.get("FX/Test/Effect");
	REQUIRE(a.ok());
	const auto b = lib.get("fx/test/effect");
	REQUIRE(b.ok());
	CHECK(a->get() == b->get());
	CHECK(lib.bindings(**a).size() == (*a)->emitters.size());
	CHECK_FALSE(lib.get("fx/test/nothing").ok());
	CHECK_FALSE(lib.get("fx/test/nothing").ok());
	CHECK(lib.preload({ "fx/test/effect", "fx/test/nothing" }, 2) == 1);
	CHECK(lib.impacts() == nullptr);
}

TEST_CASE("find_partition: unique suffix, none, ambiguous") {
	const std::vector<std::string> cat{ "fx/a/fx_one", "fx/b/fx_two", "fx/c/fx_two", "fx/d/xfx_one" };
	CHECK(find_partition(cat, "fx_one").value() == "fx/a/fx_one");
	CHECK(find_partition(cat, "FX/A/FX_ONE").value() == "fx/a/fx_one");
	CHECK_FALSE(find_partition(cat, "fx_three").ok());
	const auto amb = find_partition(cat, "fx_two");
	REQUIRE_FALSE(amb.ok());
	CHECK(amb.error().message.find("fx/b/fx_two") != std::string::npos);
}

TEST_CASE("cache: cold, warm, a patched document, a patched blueprint") {
	TempCache tc("unit_cache");
	REQUIRE(tc.open);
	fxt::MemResolver db;
	REQUIRE(db.set("fx/test/a", simple_doc(1, 8, 10).p));
	REQUIRE(db.set("fx/test/b", simple_doc(2, 3, 5).p));
	EffectBuilder fx(9);
	fx.emitter(1);
	REQUIRE(db.set("fx/test/effect", fx.done()));
	const FxSources src = sources_of(db);

	const auto cold = compile_effect_cached(&tc.cache, src, "fx/test/effect");
	REQUIRE(cold.ok());
	CHECK(cold->item.outcome == bf3::core::CacheOutcome::Converted);
	const auto warm = compile_effect_cached(&tc.cache, src, "fx/test/effect");
	REQUIRE(warm.ok());
	CHECK(warm->item.outcome == bf3::core::CacheOutcome::Hit);
	CHECK(format_effect_def(warm->def) == format_effect_def(cold->def));

	REQUIRE(db.set("fx/test/a", simple_doc(1, 8, 12).p));
	const auto patched = compile_effect_cached(&tc.cache, src, "fx/test/effect");
	REQUIRE(patched.ok());
	CHECK(patched->item.outcome == bf3::core::CacheOutcome::Converted);
	CHECK(patched->def.emitters[0].params.spawn_rate == 12.0f);

	EffectBuilder fx2(9);
	fx2.emitter(1);
	fx2.emitter(2);
	REQUIRE(db.set("fx/test/effect", fx2.done()));
	const auto grown = compile_effect_cached(&tc.cache, src, "fx/test/effect");
	REQUIRE(grown.ok());
	CHECK(grown->def.components.size() == 2);
	const auto grown_warm = compile_effect_cached(&tc.cache, src, "fx/test/effect");
	REQUIRE(grown_warm.ok());
	CHECK(grown_warm->item.outcome == bf3::core::CacheOutcome::Hit);
	CHECK(grown_warm->def.components.size() == 2);

	REQUIRE(db.set("fx/test/b", simple_doc(2, 3, 6).p));
	const auto b_patched = compile_effect_cached(&tc.cache, src, "fx/test/effect");
	REQUIRE(b_patched.ok());
	CHECK(b_patched->item.outcome == bf3::core::CacheOutcome::Converted);
	CHECK(b_patched->def.emitters[1].params.spawn_rate == 6.0f);
}

TEST_CASE("cache: an absent dependency is in the key (rule 1)") {
	fxt::MemResolver db;
	REQUIRE(db.set("fx/test/effect", fxt::target(3)));
	const FxSources src = sources_of(db);
	const std::vector<std::string> deps{ "fx/test/effect", "fx/test/missing" };
	const auto absent = effect_def_key(src, "fx/test/effect", deps);
	REQUIRE(absent.has_value());
	REQUIRE(db.set("fx/test/missing", fxt::target(4)));
	const auto present = effect_def_key(src, "fx/test/effect", deps);
	REQUIRE(present.has_value());
	CHECK_FALSE(*absent == *present);

	CHECK(effect_deps_key(src, "fx/test/effect").has_value());
	CHECK_FALSE(effect_deps_key(src, "fx/test/nothing").has_value());
}

TEST_CASE("cache: an undecodable entry is dropped and recompiled") {
	TempCache tc("unit_corrupt");
	REQUIRE(tc.open);
	fxt::MemResolver db;
	REQUIRE(db.set("fx/test/a", simple_doc(1).p));
	EffectBuilder fx(9);
	fx.emitter(1);
	REQUIRE(db.set("fx/test/effect", fx.done()));
	const FxSources src = sources_of(db);
	REQUIRE(compile_effect_cached(&tc.cache, src, "fx/test/effect").ok());
	const auto deps = decode_effect_deps(encode_effect_deps({ "fx/test/a", "fx/test/effect" }));
	REQUIRE(deps.ok());
	const auto key = effect_def_key(src, "fx/test/effect", *deps);
	REQUIRE(key.has_value());
	const std::vector<uint8_t> junk{ 'n', 'o', 't', ' ', 'a', ' ', 'b', 'l', 'o', 'b' };
	tc.cache.remove(*key);
	REQUIRE(tc.cache.put(*key, junk).written);
	bf3::core::ConvertTotals totals;
	const auto again = compile_effect_cached(&tc.cache, src, "fx/test/effect", &totals);
	REQUIRE(again.ok());
	CHECK(again->item.dropped_corrupt);
	CHECK(totals.dropped_corrupt.load() == 1);
	CHECK(compile_effect_cached(&tc.cache, src, "fx/test/effect")->item.outcome == bf3::core::CacheOutcome::Hit);
}

TEST_CASE("sim: the accumulator starts at 1, rate mode, window, repeat") {
	FxWorld w;
	{

		const auto d = fxt::effect_def("rate", { fxt::emitter_def("e", 100, 6, 100) });
		REQUIRE(w.start(d, start_with(1)).ok());
		run_frames(w, 1.0f / 6.0f, 6);
		CHECK(w.stats().spawned == 7);
		CHECK(w.stats().live_particles == 7);
	}
	w.clear();
	{

		const auto d = fxt::effect_def("window", { fxt::emitter_def("e", 100, 4, 100, 0.5f) });
		REQUIRE(w.start(d, start_with(1)).ok());
		run_frames(w, 0.25f, 8);
		CHECK(w.stats().spawned == 3);
	}
	w.clear();
	{

		EmitterDef e = fxt::emitter_def("e", 100, 4, 100, 0.5f);
		e.tmpl.flags |= kEmitterRepeatParticleSpawning;
		const auto d = fxt::effect_def("repeat", { e });
		const auto h = w.start(d, start_with(1));
		REQUIRE(h.ok());
		run_frames(w, 0.25f, 4);
		CHECK(w.stats().spawned == 6);
		CHECK(w.alive(*h));
	}
	w.clear();
	{

		EmitterDef e = fxt::emitter_def("e", 100, 10, 100, 0.5f);
		e.params.distribute_over_time = false;
		const auto d = fxt::effect_def("burst", { e });
		REQUIRE(w.start(d, start_with(1)).ok());
		run_frames(w, 1.0f / 60.0f, 1);
		CHECK(w.stats().spawned == 6);
		run_frames(w, 1.0f / 60.0f, 60);
		CHECK(w.stats().spawned == 6);
	}
}

TEST_CASE("sim: MaxCount cap across sub-steps, TimeScale, life") {
	FxWorldConfig cfg;
	cfg.max_substep = 0.25f;
	FxWorld w(cfg);
	{
		const auto d = fxt::effect_def("cap", { fxt::emitter_def("e", 3, 100, 100) });
		REQUIRE(w.start(d, start_with(1)).ok());
		const uint32_t k = w.begin_frame(1.0f, FxView{});
		CHECK(k == 4);
		for (uint32_t s = 0; s < k; ++s) {
			w.run_items(0, w.begin_step());
			w.end_step();
			CHECK(w.stats().live_particles <= 3);
		}
		CHECK(w.stats().live_particles == 3);
		CHECK(w.stats().spawns_capped > 0);
		CHECK(w.stats().substeps == 4);
	}
	w.clear();
	{

		EmitterDef e = fxt::emitter_def("e", 1, 1, 1.0f, 0.01f);
		e.params.distribute_over_time = false;
		e.tmpl.time_scale = 0.5f;
		const auto d = fxt::effect_def("timescale", { e });
		REQUIRE(w.start(d, start_with(1)).ok());
		run_frames(w, 0.1f, 19);
		CHECK(w.stats().live_particles == 1);
		run_frames(w, 0.1f, 2);
		CHECK(w.stats().live_particles == 0);
	}
}

TEST_CASE("sim: gravity sign, drag, size and colour products, frames") {
	FxWorld w;
	EmitterDef e = fxt::emitter_def("e", 1, 1, 10, 0.01f);
	e.params.distribute_over_time = false;
	e.slots[size_t(ProcessorType::Gravity)].present = true;
	e.params.gravity = 10.0f;
	e.slots[size_t(ProcessorType::SpawnSize)].present = true;
	e.params.size = 2.0f;
	e.slots[size_t(ProcessorType::UpdateSize)].present = true;
	e.slots[size_t(ProcessorType::UpdateSize)].default_values = { 0.5f, 0.5f, 0.5f, 1 };
	e.slots[size_t(ProcessorType::UpdateSizeX)].present = true;
	e.slots[size_t(ProcessorType::UpdateSizeX)].default_values = { 3, 1, 1, 1 };
	e.slots[size_t(ProcessorType::UpdateColor)].present = true;
	e.params.color = { 2, 3, 4 };
	e.slots[size_t(ProcessorType::SpawnAnimationFrame)].present = true;
	e.params.animation_frame = 5;
	e.texture.frame_count = 4;
	e.texture.frame_columns = 2;
	const auto d = fxt::effect_def("forces", { e });
	REQUIRE(w.start(d, start_with(1)).ok());
	run_frames(w, 0.1f, 10);
	REQUIRE(w.particles().size() == 1);
	const ParticleVertex &v = w.particles()[0];
	CHECK(v.position.y < 0.0f);
	CHECK(v.size.x == doctest::Approx(3.0f));
	CHECK(v.size.y == doctest::Approx(1.0f));
	CHECK(v.color.x == 2.0f);
	CHECK(v.color.z == 4.0f);
	CHECK(v.frame == 1.0f);

	FxWorld w2;
	EmitterDef e2 = e;
	e2.slots[size_t(ProcessorType::AirResistance)].present = true;
	e2.params.drag = 2.0f;
	REQUIRE(w2.start(fxt::effect_def("drag", { e2 }), start_with(1)).ok());
	run_frames(w2, 0.1f, 10);
	REQUIRE(w2.particles().size() == 1);
	CHECK(w2.particles()[0].position.y > v.position.y);
}

TEST_CASE("sim: alpha scale is capped at the erosion fraction 1, so a clear texel stays clear") {
	FxWorld w;
	EmitterDef e = fxt::emitter_def("splinter", 1, 1, 2.0f, 0.01f);
	e.params.distribute_over_time = false;
	const size_t scale_slot = size_t(ProcessorType::UpdateAlphaLevelScale);
	e.slots[scale_slot].present = true;
	e.slots[scale_slot].evaluator = 0;
	e.params.alpha_exponent = 2.129f;
	EvaluatorDef ev;
	ev.type = EvaluatorType::Polynomial;
	ev.polynomial = PolynomialDef{ { 0, 0, 0, 1 }, 0, 1, 2.0f };
	e.evaluators.push_back(ev);
	const auto d = fxt::effect_def("alpha-cap", { e });
	REQUIRE(w.start(d, start_with(1)).ok());
	run_frames(w, 0.05f, 20);
	REQUIRE(w.particles().size() == 1);
	const ParticleVertex &v = w.particles()[0];
	CHECK(evaluate_polynomial(ev.polynomial, 0.5f) == doctest::Approx(2.0f));
	CHECK(v.alpha_scale == 1.0f);
	const float span = v.alpha_max - v.alpha_min;
	const float a1 = span > 0.0005f ? std::clamp((0.0f - v.alpha_min) / span, 0.0f, 1.0f)
									: (0.0f >= v.alpha_min + 0.0005f ? 1.0f : 0.0f);
	const float a = std::clamp((a1 - 1.0f + v.alpha_scale) * std::max(e.params.alpha_exponent, 1.0f), 0.0f, 1.0f);
	CHECK(a == 0.0f);
}

// SOURCE: notes R18-VG-treerem effect-matrix checker: the manager culls a pending spawn at viewer squared distance
// above r^2 + 10 (r the effect's radius), keeps the boundary in range and spawns r = 0 at once.
TEST_CASE("sim: the effect manager's radius-squared-plus-10 cull band") {
	using bf3::fx::fx_effect_in_range;
	const Vec3 viewer{ 10.0f, 2.0f, -3.0f };
	CHECK(fx_effect_in_range(0.0f, viewer, Vec3{ 1000.0f, 1000.0f, 1000.0f }));
	CHECK(fx_effect_in_range(3.0f, viewer, Vec3{ 10.0f, 2.0f, -3.0f }));
	CHECK(fx_effect_in_range(3.0f, viewer, Vec3{ 14.0f, 2.0f, -3.0f }));
	CHECK(fx_effect_in_range(3.0f, viewer, Vec3{ 10.0f, 2.0f, 1.3588f }));
	CHECK(!fx_effect_in_range(3.0f, viewer, Vec3{ 10.0f, 2.0f, 1.37f }));
	CHECK(fx_effect_in_range(0.75f, viewer, Vec3{ 12.0f, 2.0f, -3.0f }));
	CHECK(!fx_effect_in_range(0.75f, viewer, Vec3{ 10.0f, 2.0f, 1.0f }));
}

TEST_CASE("sim: effect x component transform order, start_age") {
	FxWorld w;
	auto d = std::make_shared<EffectDef>(*fxt::effect_def("xf", { fxt::emitter_def("e", 4, 10, 10) }));
	d->transform.trans = { 0, 0, 2 };
	d->components[0].transform.trans = { 0, 5, 0 };
	EffectStart s = start_with(1);
	s.transform.trans = { 10, 0, 0 };
	REQUIRE(w.start(d, s).ok());
	run_frames(w, 1.0f / 60.0f, 1);
	REQUIRE(w.particles().size() == 1);
	CHECK(w.particles()[0].position.x == doctest::Approx(10.0f));
	CHECK(w.particles()[0].position.y == doctest::Approx(5.0f));
	CHECK(w.particles()[0].position.z == doctest::Approx(2.0f));
	w.clear();

	const auto windowed = fxt::effect_def("late", { fxt::emitter_def("e", 4, 10, 10, 1.0f) });
	EffectStart late = start_with(1);
	late.start_age = 2.0f;
	REQUIRE(w.start(windowed, late).ok());
	run_frames(w, 1.0f / 60.0f, 30);
	CHECK(w.stats().spawned == 0);
	w.clear();

	const auto cont = fxt::effect_def("cont", { fxt::emitter_def("e", 100, 6, 100) });
	EffectStart late2 = start_with(1);
	late2.start_age = 5.0f;
	REQUIRE(w.start(cont, late2).ok());
	run_frames(w, 1.0f / 6.0f, 6);
	CHECK(w.stats().spawned == 6);
}

TEST_CASE("sim: children start per parent particle, follow it and stop with it") {
	FxWorld w;
	EmitterDef parent = fxt::emitter_def("parent", 2, 2, 0.5f, 0.01f);
	parent.params.distribute_over_time = false;
	parent.params.spawn_rate = 150;
	parent.slots[size_t(ProcessorType::SpawnPosition)].present = true;
	parent.slots[size_t(ProcessorType::SpawnPosition)].evaluator = 0;
	EvaluatorDef box;
	box.type = EvaluatorType::Box;
	box.box = BoxDef{ Vec3{ 10, 10, 10 }, Vec3{} };
	parent.evaluators.push_back(box);
	parent.children = { 1 };
	EmitterDef child = fxt::emitter_def("child", 4, 30, 0.1f);
	child.tmpl.flags |= kEmitterChild;
	const auto d = fxt::effect_def("kids", { parent, child });
	CHECK(d->max_particles == 2 * (1 + 4));
	const auto h = w.start(d, start_with(7));
	REQUIRE(h.ok());
	run_frames(w, 1.0f / 60.0f, 6);

	std::vector<Vec3> child_pos;
	std::vector<Vec3> parent_pos;
	for (const EmitterOutput &o : w.outputs()) {
		for (uint32_t k = 0; k < o.particle_count; ++k) {
			(o.emitter == 1 ? child_pos : parent_pos).push_back(w.particles()[o.first_particle + k].position);
		}
	}
	REQUIRE(parent_pos.size() == 2);
	REQUIRE(child_pos.size() >= 2);
	CHECK(w.stats().live_emitters == 3);
	const auto close_to = [](const Vec3 &p_a, const Vec3 &p_b) { return std::fabs(p_a.x - p_b.x) + std::fabs(p_a.y - p_b.y) + std::fabs(p_a.z - p_b.z) < 1e-3f; };
	for (const Vec3 &c : child_pos) {
		CHECK((close_to(c, parent_pos[0]) || close_to(c, parent_pos[1])));
	}
	CHECK_FALSE(close_to(parent_pos[0], parent_pos[1]));

	run_frames(w, 1.0f / 60.0f, 60);
	CHECK(w.stats().live_particles == 0);
	CHECK_FALSE(w.alive(*h));
}

TEST_CASE("sim: pools steal with reset and refuse without; a reset instance stops spawning, its lights end and its "
		  "particles live out their life unless KillParticlesWithEmitter") {
	FxWorld w;
	const auto particles_of = [](const FxWorld &p_w, EffectHandle p_h) {
		uint32_t n = 0;
		for (const EmitterOutput &o : p_w.outputs()) {
			n += o.effect == p_h ? o.particle_count : 0;
		}
		return n;
	};
	const auto steal = fxt::effect_def("steal", { fxt::emitter_def("e", 4, 10, 10) }, { 0 }, 2, true);
	const auto h0 = w.start(steal, start_with(1));
	const auto h1 = w.start(steal, start_with(2));
	REQUIRE(h0.ok());
	REQUIRE(h1.ok());
	run_frames(w, 0.1f, 1);
	const uint32_t h0_spawned = particles_of(w, *h0);
	REQUIRE(h0_spawned > 0);
	REQUIRE(h0_spawned < 4);
	const auto h2 = w.start(steal, start_with(3));
	REQUIRE(h2.ok());
	CHECK(w.stats().stolen_instances == 1);
	CHECK(w.alive(*h0));
	CHECK(w.alive(*h1));
	run_frames(w, 0.1f, 4);
	CHECK(particles_of(w, *h0) == h0_spawned);
	CHECK(particles_of(w, *h1) == 4);
	CHECK(particles_of(w, *h2) > 0);
	const auto h3 = w.start(steal, start_with(4));
	REQUIRE(h3.ok());
	CHECK(w.stats().stolen_instances == 2);
	CHECK(w.alive(*h0));
	CHECK(w.alive(*h1));
	run_frames(w, 0.5f, 22);
	CHECK_FALSE(w.alive(*h0));
	CHECK_FALSE(w.alive(*h1));
	CHECK(w.alive(*h2));
	CHECK(w.alive(*h3));

	EmitterDef killed = fxt::emitter_def("k", 4, 10, 10);
	killed.tmpl.flags |= kEmitterKillParticlesWithEmitter;
	const auto kill = fxt::effect_def("kill", { killed }, { 0 }, 1, true);
	FxWorld wk;
	const auto k0 = wk.start(kill, start_with(1));
	REQUIRE(k0.ok());
	run_frames(wk, 0.1f, 1);
	REQUIRE(particles_of(wk, *k0) > 0);
	const auto k1 = wk.start(kill, start_with(2));
	REQUIRE(k1.ok());
	run_frames(wk, 0.1f, 1);
	CHECK_FALSE(wk.alive(*k0));
	CHECK(wk.stats().live_particles == particles_of(wk, *k1));

	const auto lights_of = [](const FxWorld &p_w, EffectHandle p_h) {
		uint32_t n = 0;
		for (const EmitterOutput &o : p_w.outputs()) {
			n += o.effect == p_h ? o.light_count : 0;
		}
		return n;
	};
	EmitterDef lit = fxt::emitter_def("l", 4, 10, 10);
	lit.tmpl.flags |= kEmitterActAsPointLight;
	lit.tmpl.light.radius = 3;
	lit.tmpl.light.color = Vec3{ 20, 6, 2 };
	const auto lamp = fxt::effect_def("lamp", { lit }, { 0 }, 1, true);
	FxWorld wl;
	const auto l0 = wl.start(lamp, start_with(1));
	REQUIRE(l0.ok());
	run_frames(wl, 0.1f, 1);
	REQUIRE(lights_of(wl, *l0) > 0);
	const auto l1 = wl.start(lamp, start_with(2));
	REQUIRE(l1.ok());
	run_frames(wl, 0.1f, 1);
	CHECK(wl.alive(*l0));
	CHECK(particles_of(wl, *l0) > 0);
	CHECK(lights_of(wl, *l0) == 0);
	CHECK(lights_of(wl, *l1) > 0);
	CHECK(wl.stats().reset_lit_instances == 1);
	CHECK(wl.stats().lit_instances_killed == 0);
	const auto refuse = fxt::effect_def("refuse", { fxt::emitter_def("e", 4, 10, 10) }, { 0 }, 1, false);
	REQUIRE(w.start(refuse, start_with(4)).ok());
	CHECK_FALSE(w.start(refuse, start_with(5)).ok());
	CHECK(w.stats().refused_starts == 1);

	FxWorldConfig small;
	small.max_particles = 10;
	FxWorld tiny(small);
	CHECK_FALSE(tiny.start(fxt::effect_def("big", { fxt::emitter_def("e", 100, 10, 10) }), start_with(1)).ok());
}

TEST_CASE("sim: events past the frame's buffer are counted, not lost silently") {

	auto d = std::make_shared<EffectDef>(*fxt::effect_def("sounds", { fxt::emitter_def("e", 4, 10, 1) }));
	for (int i = 0; i < 6; ++i) {
		EffectComponentDef c;
		c.kind = ComponentKind::Sound;
		c.asset = "sound/fx/s" + std::to_string(i);
		d->components.push_back(c);
	}
	FxWorldConfig one;
	one.max_effects = 1;
	FxWorld w(one);
	REQUIRE(w.start(d, start_with(1)).ok());
	fx_step_frame(w, 1.0f / 60.0f);
	size_t starts = 0;
	for (const FxEvent &e : w.events()) {
		starts += e.kind == FxEvent::Kind::SoundStart ? 1 : 0;
	}
	CHECK(starts == 4);
	CHECK(w.stats().events_dropped == 2);
}

TEST_CASE("sim: component selection fractions match fx_component_selected") {
	auto d = std::make_shared<EffectDef>(*fxt::effect_def("prob", { fxt::emitter_def("e", 1, 1, 0.05f, 0.01f) }));
	d->components[0].spawn_probability = 0.3f;
	d->emitters[0].params.distribute_over_time = false;
	HarnessRun run;
	run.seconds = 0.1f;
	const HarnessReport rep = fx_simulate_starts(d, 2000, run);
	REQUIRE(rep.pass);
	size_t selected = 0;
	for (uint32_t i = 0; i < 2000; ++i) {
		selected += fx_component_selected(*d, 0, fx_harness_seed(1, i), kTierHigh) ? 1 : 0;
	}
	CHECK(double(selected) / 2000.0 == doctest::Approx(0.3).epsilon(0.1));
	bool found = false;
	for (const std::string &l : rep.lines) {
		if (l.rfind("component\t0\t", 0) == 0) {
			found = true;

			const size_t s = l.find("selected\t");
			const size_t o = l.find("\tobserved\t");
			REQUIRE(s != std::string::npos);
			REQUIRE(o != std::string::npos);
			CHECK(l.substr(s + 9, o - s - 9) == l.substr(o + 10));
		}
	}
	CHECK(found);
}

TEST_CASE("sim: effect_extent") {
	const auto finite = fxt::effect_def("f", { fxt::emitter_def("e", 4, 10, 2.0f, 0.5f) });
	const EffectExtent a = effect_extent(*finite);
	CHECK(a.finite);
	CHECK(a.spawn_end == doctest::Approx(0.5f));
	CHECK(a.end == doctest::Approx(2.5f));
	const auto cont = fxt::effect_def("c", { fxt::emitter_def("e", 4, 10, 2.0f) });
	CHECK_FALSE(effect_extent(*cont).finite);
}

TEST_CASE("sim: G8 determinism on 1, 2 and 8 lanes and two partitions, with a saturated world") {
	FxWorldConfig cfg;
	cfg.max_particles = 1000;

	const auto def = [] {
		EmitterDef e = fxt::emitter_def("e", 100, 1000, 0.5f);
		e.slots[size_t(ProcessorType::SpawnPosition)].present = true;
		e.slots[size_t(ProcessorType::SpawnPosition)].evaluator = 0;
		EvaluatorDef sph;
		sph.type = EvaluatorType::Sphere;
		sph.sphere.radius = 3;
		e.evaluators.push_back(sph);
		e.slots[size_t(ProcessorType::Turbulance)].present = true;
		e.params.turbulence = 5;
		return fxt::effect_def("sat", { e }, { 0 }, 64);
	}();
	const auto build = [&](FxWorld &r_w) {
		for (uint64_t i = 0; i < 50; ++i) {
			REQUIRE(r_w.start(def, start_with(100 + i)).ok());
		}
	};
	struct Run {
		std::vector<uint64_t> digests;
		std::vector<std::vector<ParticleVertex>> particles;
		FxStats stats;
	};
	const auto record = [&](LanePool *p_pool, size_t p_chunk, unsigned p_step_lanes) {
		FxWorld w(cfg);
		build(w);
		Run r;
		for (uint32_t f = 0; f < 90; ++f) {
			const float dt = fx_variable_dt(3, f);
			if (p_step_lanes > 0) {
				w.step(dt, FxView{}, p_step_lanes);
			} else {
				fx_step_frame(w, dt, p_pool, p_chunk);
			}
			r.digests.push_back(fx_frame_digest(w));
			r.particles.emplace_back(w.particles().begin(), w.particles().end());
		}
		r.stats = w.stats();
		return r;
	};
	const Run one = record(nullptr, 1, 0);
	CHECK(one.stats.spawns_dropped > 0);
	LanePool two(2), eight(8);
	const Run runs[] = { record(&two, 1, 0), record(&eight, 1, 0), record(&eight, 7, 0), record(nullptr, 1, 8) };
	for (const Run &r : runs) {
		CHECK(r.digests == one.digests);
		CHECK(r.stats.spawns_dropped == one.stats.spawns_dropped);
		REQUIRE(r.particles.size() == one.particles.size());
		for (size_t f = 0; f < r.particles.size(); ++f) {
			REQUIRE(r.particles[f].size() == one.particles[f].size());
			CHECK(std::memcmp(r.particles[f].data(), one.particles[f].data(), r.particles[f].size() * sizeof(ParticleVertex)) == 0);
		}
	}
	CHECK(one.stats.live_particles <= cfg.max_particles);
}

TEST_CASE("effect environment visibility: lifetime, cull distance and angle curves") {
	EffectComponentDef c;
	c.kind = ComponentKind::VisualEnvironment;
	c.cull_distance = 10.0f;
	c.lifetime = 1.0f;
	c.lifetime_curve = { 0, 0, -1, 1 };
	c.cull_distance_curve = { 0, -1, 0, 1 };
	c.cull_angle_curve = { 0, 0, 0, 1 };
	const FxView at{ { 0, 0, 0 }, { 0, 0, 1 } };
	CHECK(near_value(effect_environment_visibility(c, 0.0f, { 0, 0, 0 }, at), 1.0f));
	CHECK(near_value(effect_environment_visibility(c, 0.5f, { 0, 0, 0 }, at), 0.5f));
	CHECK(effect_environment_visibility(c, 1.0f, { 0, 0, 0 }, at) == 0.0f);
	CHECK(effect_environment_visibility(c, 2.0f, { 0, 0, 0 }, at) == 0.0f);
	CHECK(near_value(effect_environment_visibility(c, 0.0f, { 5, 0, 0 }, at), 0.75f));
	CHECK(effect_environment_visibility(c, 0.0f, { 10, 0, 0 }, at) == 0.0f);
	CHECK(effect_environment_visibility(c, 0.0f, { 20, 0, 0 }, at) == 0.0f);
	c.cull_angle_curve = { 0, 0, -2.0f, 1.0f };
	CHECK(near_value(effect_environment_visibility(c, 0.0f, { 0, 0, 5 }, at), 0.75f));
	CHECK(effect_environment_visibility(c, 0.0f, { 0, 5, 0 }, at) == 0.0f);
	CHECK(effect_environment_visibility(c, 0.0f, { 0, 0, -5 }, at) == 0.0f);
	EffectComponentDef fire;
	fire.kind = ComponentKind::VisualEnvironment;
	fire.lifetime = -1.0f;
	fire.cull_distance = 10.0f;
	fire.cull_distance_curve = { 0, -1, 0, 1 };
	fire.cull_angle_curve = { 0, 0, 0, 1 };
	CHECK(near_value(effect_environment_visibility(fire, 1000.0f, { 5, 0, 0 }, at), 0.75f));
	CHECK(effect_environment_visibility(fire, 0.0f, { 10, 0, 0 }, at) == 0.0f);

	// SOURCE: notes R18-VE-effectve R2, R3 and the checker: t_L = 0 and 1 and d = CullDistance are evaluated, only
	// outside gives 0; Lifetime <= 0 and CullDistance <= 0 skip their factors; curve vectors from the note.
	EffectComponentDef edge;
	edge.kind = ComponentKind::VisualEnvironment;
	edge.lifetime = 0.0f;
	edge.cull_distance = 0.0f;
	edge.lifetime_curve = { 0, 0, -2.0f, 1.0f };
	edge.cull_distance_curve = { 0, 0, -2.0f, 1.0f };
	edge.cull_angle_curve = { 0, 0, 0, 1 };
	CHECK(near_value(effect_environment_visibility(edge, 123.0f, { 100, 0, 0 }, at), 1.0f));
	edge.lifetime = 1.0f;
	edge.lifetime_curve = { 0, 0, 0, 1 };
	edge.cull_distance = 10.0f;
	edge.cull_distance_curve = { 0, 0, 0, 1 };
	CHECK(near_value(effect_environment_visibility(edge, 1.0f, { 0, 0, 10 }, at), 1.0f));
	CHECK(effect_environment_visibility(edge, 1.0001f, { 0, 0, 10 }, at) == 0.0f);
	CHECK(effect_environment_visibility(edge, 0.5f, { 0, 0, 10.0001f }, at) == 0.0f);
	CHECK(effect_environment_visibility(edge, -0.0001f, { 0, 0, 5 }, at) == 0.0f);
	CHECK(effect_environment_visibility(edge, 0.0f, { 0, 0, 10 }, at) == 1.0f);
	EffectComponentDef delayed = edge;
	delayed.start_delay = 0.25f;
	delayed.lifetime_curve = { 0, 0, -1, 1 };
	CHECK(near_value(effect_environment_visibility(delayed, 0.5f, { 0, 0, 5 }, at), 0.75f));
	CHECK(near_value(effect_environment_visibility(delayed, 1.0f, { 0, 0, 5 }, at), 0.25f));
	CHECK(near_value(effect_environment_visibility(delayed, 1.25f, { 0, 0, 5 }, at), 0.0f));
	const Vec4 c4_curve{ -1.92927f, 4.70738f, -3.91889f, 1.13435f };
	EffectComponentDef curve = edge;
	curve.cull_distance = 0.0f;
	curve.lifetime = 1.0f;
	curve.lifetime_curve = c4_curve;
	CHECK(near_value(effect_environment_visibility(curve, 0.0f, { 0, 0, 1 }, at), 1.0f, 2e-4f));
	CHECK(near_value(effect_environment_visibility(curve, 0.25f, { 0, 0, 1 }, at), 0.41869f, 2e-4f));
	CHECK(near_value(effect_environment_visibility(curve, 0.5f, { 0, 0, 1 }, at), 0.11059f, 2e-4f));
	CHECK(near_value(effect_environment_visibility(curve, 0.75f, { 0, 0, 1 }, at), 0.02917f, 2e-4f));
	CHECK(effect_environment_visibility(curve, 1.0f, { 0, 0, 1 }, at) == 0.0f);
	EffectComponentDef tv1;
	tv1.kind = ComponentKind::VisualEnvironment;
	tv1.lifetime = -1.0f;
	tv1.cull_distance = 5.0f;
	tv1.lifetime_curve = { 0, 0, 0, 1 };
	tv1.cull_distance_curve = { 0, -1, 0, 1 };
	tv1.cull_angle_curve = { 0, 0, -2.56962f, 1.27481f };
	const auto polar = [](float p_distance, float p_degrees) {
		const float radians = p_degrees * 3.14159265358979f / 180.0f;
		return Vec3{ p_distance * std::sin(radians), 0.0f, p_distance * std::cos(radians) };
	};
	CHECK(near_value(effect_environment_visibility(tv1, 0.0f, polar(2.5f, 45.0f), at), 0.47430f, 2e-4f));
	CHECK(near_value(effect_environment_visibility(tv1, 0.0f, polar(1.25f, 60.0f), at), 0.39213f, 2e-4f));
	CHECK(near_value(effect_environment_visibility(tv1, 0.0f, { 0, 0, 1.25f }, at), 0.9375f));
	CHECK(effect_environment_visibility(tv1, 0.0f, { 0, 0, 5 }, at) == 0.0f);
	CHECK(effect_environment_visibility(tv1, 0.0f, { 2.5f, 0, 0 }, at) == 0.0f);
	EffectComponentDef tv2;
	tv2.kind = ComponentKind::VisualEnvironment;
	tv2.lifetime = 0.5f;
	tv2.cull_distance = 5.0f;
	tv2.lifetime_curve = { 0, 0, -0.970149f, 0.990149f };
	tv2.cull_distance_curve = { 0, 0, -2.02062f, 2.03052f };
	tv2.cull_angle_curve = { 0, 0, 0, 1 };
	CHECK(near_value(effect_environment_visibility(tv2, 0.25f, { 0, 0, 1 }, at), 0.50507f, 2e-4f));
	CHECK(near_value(effect_environment_visibility(tv2, 0.25f, { 0, 0, 3.75f }, at), 0.26014f, 2e-4f));
	CHECK(near_value(effect_environment_visibility(tv2, 0.5f, { 0, 0, 1 }, at), 0.02f, 2e-4f));
	CHECK(effect_environment_visibility(tv2, 0.5001f, { 0, 0, 1 }, at) == 0.0f);
}

TEST_CASE("effect environment visibility: FxWorld reports live components and SampleOnStartOnly holds its start sample") {
	for (const bool sample : { false, true }) {
		auto def = std::make_shared<EffectDef>();
		def->name = "fx/test/ve_fire";
		EffectComponentDef c;
		c.kind = ComponentKind::VisualEnvironment;
		c.asset = "fx/visualenviroments/test/ve_fire_screenintensity";
		c.lifetime = -1.0f;
		c.cull_distance = 10.0f;
		c.cull_distance_curve = { 0, -1, 0, 1 };
		c.cull_angle_curve = { 0, 0, 0, 1 };
		c.sample_on_start_only = sample;
		def->components.push_back(c);
		FxWorld world;
		EffectStart start;
		start.tier = kTierHigh;
		start.seed = 1;
		const auto handle = world.start(def, start);
		REQUIRE(handle.ok());
		const FxView near_view{ { 0, 0, 1 }, { 0, 0, -1 } };
		const FxView far_view{ { 0, 0, 100 }, { 0, 0, -1 } };
		world.begin_frame(0.1f, near_view);
		world.begin_step();
		const std::vector<EffectEnvironmentVisibility> near_list = world.active_effect_environments(near_view);
		REQUIRE(near_list.size() == 1);
		CHECK(near_list[0].source == "fx/test/ve_fire");
		CHECK(near_list[0].environment == "fx/visualenviroments/test/ve_fire_screenintensity");
		CHECK(near_value(near_list[0].visibility, 0.99f, 1e-3f));
		world.begin_frame(0.1f, far_view);
		world.begin_step();
		const std::vector<EffectEnvironmentVisibility> far_list = world.active_effect_environments(far_view);
		if (sample) {
			REQUIRE(far_list.size() == 1);
			CHECK(near_value(far_list[0].visibility, 0.99f, 1e-3f));
		} else {
			CHECK(far_list.empty());
		}
	}
}

TEST_CASE("effect environment visibility: FxWorld samples on Start, freezes the sample and runs lifetime on the boundary") {
	auto def = std::make_shared<EffectDef>();
	def->name = "fx/test/ve_sample";
	EffectComponentDef c;
	c.kind = ComponentKind::VisualEnvironment;
	c.asset = "fx/visualenviroments/test/ve_sample";
	c.lifetime = 2.0f;
	c.lifetime_curve = { 0, 0, -0.5f, 1.0f };
	c.cull_distance = 10.0f;
	c.cull_distance_curve = { 0, 0, -1.0f, 1.0f };
	c.cull_angle_curve = { 0, 0, -2.0f, 1.0f };
	c.sample_on_start_only = true;
	def->components.push_back(c);
	FxWorld world;
	EffectStart start;
	start.tier = kTierHigh;
	start.seed = 1;
	const float radians60 = 60.0f * 3.14159265f / 180.0f;
	start.transform.trans = Vec3{ 5.0f * std::sin(radians60), 0.0f, 5.0f * std::cos(radians60) };
	REQUIRE(world.start(def, start).ok());
	const FxView near_view{ { 0, 0, 0 }, { 0, 0, 1 } };
	const FxView far_view{ { 0, 0, 100 }, { 0, 0, 1 } };
	world.step(0.5f, near_view);
	const float sample_b = (1.0f - 2.0f * (1.0f / 3.0f)) * (1.0f - 0.5f);
	REQUIRE(near_value(sample_b, 1.0f / 6.0f));
	std::vector<EffectEnvironmentVisibility> list = world.active_effect_environments(near_view);
	REQUIRE(list.size() == 1);
	CHECK(near_value(list[0].visibility, sample_b * (1.0f - 0.5f * 0.25f), 1e-4f));
	list = world.active_effect_environments(far_view);
	REQUIRE(list.size() == 1);
	CHECK(near_value(list[0].visibility, sample_b * (1.0f - 0.5f * 0.25f), 1e-4f));
	world.step(0.5f, far_view);
	list = world.active_effect_environments(far_view);
	REQUIRE(list.size() == 1);
	CHECK(near_value(list[0].visibility, sample_b * 0.75f, 1e-4f));
	world.step(1.0f, far_view);
	list = world.active_effect_environments(far_view);
	REQUIRE(list.size() == 1);
	CHECK(near_value(list[0].visibility, sample_b * 0.5f, 1e-4f));
	world.step(0.25f, far_view);
	CHECK(world.active_effect_environments(far_view).empty());

	auto skip_def = std::make_shared<EffectDef>();
	skip_def->name = "fx/test/ve_skip";
	EffectComponentDef skip = c;
	skip.lifetime = 2.0f;
	skip.lifetime_curve = { 0, 0, 0, 1 };
	skip.cull_distance = 0.0f;
	skip_def->components.push_back(skip);
	FxWorld skip_world;
	start.transform.trans = Vec3{ 5.0f * std::sin(radians60), 0.0f, 5.0f * std::cos(radians60) };
	REQUIRE(skip_world.start(skip_def, start).ok());
	skip_world.step(0.25f, near_view);
	const std::vector<EffectEnvironmentVisibility> skip_list = skip_world.active_effect_environments(far_view);
	REQUIRE(skip_list.size() == 1);
	CHECK(near_value(skip_list[0].visibility, 1.0f / 3.0f, 1e-4f));
}

TEST_CASE("effect environment visibility: restarts re-sample, shared VE takes the max and Stop writes zero") {
	auto sample_def = [] {
		auto def = std::make_shared<EffectDef>();
		def->name = "fx/test/ve_restart";
		def->max_instance_count = 1;
		def->reset_instance_when_started = true;
		EffectComponentDef c;
		c.kind = ComponentKind::VisualEnvironment;
		c.asset = "fx/visualenviroments/test/ve_restart";
		c.lifetime = 2.0f;
		c.lifetime_curve = { 0, 0, -0.5f, 1.0f };
		c.cull_distance = 10.0f;
		c.cull_distance_curve = { 0, 0, -1.0f, 1.0f };
		c.cull_angle_curve = { 0, 0, -2.0f, 1.0f };
		c.sample_on_start_only = true;
		def->components.push_back(c);
		return def;
	};
	const auto restart = sample_def();
	FxWorld world;
	EffectStart start;
	start.tier = kTierHigh;
	start.seed = 1;
	start.transform.trans = Vec3{ 0, 0, 5 };
	const FxView cam1{ { 0, 0, 0 }, { 0, 0, 1 } };
	REQUIRE(world.start(restart, start).ok());
	world.step(0.5f, cam1);
	std::vector<EffectEnvironmentVisibility> list = world.active_effect_environments(cam1);
	REQUIRE(list.size() == 1);
	CHECK(near_value(list[0].visibility, 0.5f * (1.0f - 0.5f * 0.25f), 1e-4f));
	start.transform.trans = Vec3{ 5, 0, 0 };
	REQUIRE(world.start(restart, start).ok());
	CHECK(world.stats().stolen_instances == 1);
	world.step(0.25f, cam1);
	CHECK(world.active_effect_environments(cam1).empty());
	start.transform.trans = Vec3{ 0, 0, 5 };
	const FxView cam2{ { 0, 0, 8 }, { 0, 0, -1 } };
	REQUIRE(world.start(restart, start).ok());
	world.step(0.5f, cam2);
	list = world.active_effect_environments(cam2);
	REQUIRE(list.size() == 1);
	CHECK(near_value(list[0].visibility, 0.7f * (1.0f - 0.5f * 0.25f), 1e-4f));

	const auto shared_def = [](const std::string &p_name) {
		auto def = std::make_shared<EffectDef>();
		def->name = p_name;
		EffectComponentDef c;
		c.kind = ComponentKind::VisualEnvironment;
		c.asset = "fx/visualenviroments/test/ve_shared";
		c.lifetime = 2.0f;
		c.lifetime_curve = { 0, 0, 0, 1 };
		c.cull_distance = 10.0f;
		c.cull_distance_curve = { 0, -1, 0, 1 };
		c.cull_angle_curve = { 0, 0, 0, 1 };
		def->components.push_back(c);
		return def;
	};
	FxWorld shared;
	EffectStart sa;
	sa.tier = kTierHigh;
	sa.seed = 1;
	sa.transform.trans = Vec3{ 2, 0, 0 };
	EffectStart sb = sa;
	sb.seed = 2;
	sb.transform.trans = Vec3{ 5, 0, 0 };
	const auto ha = shared.start(shared_def("fx/ve/a"), sa);
	const auto hb = shared.start(shared_def("fx/ve/b"), sb);
	REQUIRE(ha.ok());
	REQUIRE(hb.ok());
	const EffectHandle handle_a = *ha;
	const EffectHandle handle_b = *hb;
	const FxView view{ { 0, 0, 0 }, { 0, 0, 1 } };
	const uint64_t reb0 = shared.stats().ve_reblends;
	shared.step(0.1f, view);
	list = shared.active_effect_environments(view);
	CHECK(shared.stats().ve_reblends - reb0 == 1);
	REQUIRE(list.size() == 2);
	for (const EffectEnvironmentVisibility &e : list) {
		CHECK(near_value(e.visibility, 0.96f, 1e-4f));
		CHECK(near_value(e.position[0], 2.0f));
		CHECK(near_value(e.position[3], 1.0f));
	}
	const uint64_t reb1 = shared.stats().ve_reblends;
	shared.stop(handle_a);
	list = shared.active_effect_environments(view);
	CHECK(shared.stats().ve_reblends - reb1 == 1);
	REQUIRE(list.size() == 1);
	CHECK(list[0].source == "fx/ve/b");
	CHECK(near_value(list[0].visibility, 0.75f, 1e-4f));
	CHECK(list[0].position[0] == 0.0f);
	CHECK(list[0].position[3] == 0.0f);
	shared.stop(handle_b);
	CHECK(shared.active_effect_environments(view).empty());
}

// SOURCE: notes R21-FX-quads TV6, TV7, checker items 19-20 and correction 3.
TEST_CASE("evaluators: R21 input selectors, parameter modes and update age rounding") {
	CHECK(fx_update_evaluator_age(0.25f, 20.0f) == doctest::Approx(151.0f / 600.0f));
	CHECK(fx_update_evaluator_age(0.5f, 8.0f) == doctest::Approx(121.0f / 240.0f));
	CHECK(fx_update_evaluator_age(0.25f, 20.0f) != doctest::Approx(0.25f));
	CHECK(fx_update_evaluator_age(0.25f, 0.0f) == 0.0f);

	const Vec4 norm = fx_evaluator_input4(EvaluatorInput::NormTime, 0.25f, 0.75f);
	for (const float v : { norm.x, norm.y, norm.z, norm.w }) {
		CHECK(v == doctest::Approx(0.25f));
	}
	const Vec4 emit = fx_evaluator_input4(EvaluatorInput::EmitterNormTime, 0.25f, 0.75f);
	CHECK(emit.x == doctest::Approx(0.75f));
	const Vec4 one = fx_evaluator_input4(EvaluatorInput::One, 0.25f, 0.75f);
	CHECK(one.x == 1.0f);
	const Vec4 zero = fx_evaluator_input4(EvaluatorInput::Zero, 0.25f, 0.75f);
	CHECK(zero.x == 0.0f);
	for (const EvaluatorInput in : { EvaluatorInput::Velocity, EvaluatorInput::SpawnAnimationSpeed,
				 EvaluatorInput::SpawnAnimationFrameIndex, EvaluatorInput::Parameters, EvaluatorInput::Rotation, EvaluatorInput::Speed,
				 EvaluatorInput::UserDefined, EvaluatorInput::ConstantFloat, EvaluatorInput::ConstantVec, EvaluatorInput::None }) {
		const Vec4 v = fx_evaluator_input4(in, 0.25f, 0.75f);
		CHECK(v.x == 1.0f);
		CHECK(v.w == 1.0f);
	}

	const Vec4 p{ 0.2f, 0.4f, 0.6f, 0.8f };
	for (uint8_t mode = 0; mode <= 6; ++mode) {
		const Vec4 v = fx_evaluator_parameter(p, mode);
		switch (mode) {
			case 0:
				CHECK(v == Vec4{ 0.2f, 0.2f, 0.2f, 0.2f });
				break;
			case 1:
				CHECK(v == Vec4{ 0.4f, 0.4f, 0.4f, 0.4f });
				break;
			case 2:
				CHECK(v == Vec4{ 0.6f, 0.6f, 0.6f, 0.6f });
				break;
			case 3:
			case 5:
				CHECK(v == Vec4{ 0.8f, 0.8f, 0.8f, 0.8f });
				break;
			case 4:
				CHECK(v == Vec4{ 0.2f, 0.4f, 0.6f, 1.0f });
				break;
			default:
				CHECK(v.x == doctest::Approx(0.4f));
				CHECK(v.w == doctest::Approx(0.4f));
				break;
		}
	}
	CHECK(fx_evaluator_parameter(p, 7) == Vec4{ 1, 1, 1, 1 });
	CHECK(fx_evaluator_parameter(p, 255) == Vec4{ 1, 1, 1, 1 });
}

// SOURCE: notes R21-FX-quads C8 and TV5: VisibleAfterDistance blocks spawning only strictly inside the cutoff.
TEST_CASE("sim: VisibleAfterDistance blocks spawning strictly inside the cutoff") {
	const Vec3 cam{ 0, 0, 0 };
	CHECK(fx_visible_after_distance_blocks(1.0f, Vec3{ 0, 0, 0.5f }, cam));
	CHECK_FALSE(fx_visible_after_distance_blocks(1.0f, Vec3{ 0, 0, 1.0f }, cam));
	CHECK_FALSE(fx_visible_after_distance_blocks(1.0f, Vec3{ 0, 0, 2.0f }, cam));
	CHECK_FALSE(fx_visible_after_distance_blocks(0.0f, Vec3{ 0, 0, 0.0f }, cam));
	CHECK_FALSE(fx_visible_after_distance_blocks(-1.0f, Vec3{ 0, 0, 0.0f }, cam));

	const auto spawned = [](float p_distance, float p_visible_after) {
		FxWorld w;
		EmitterDef e = fxt::emitter_def("vis", 4, 60.0f, 1.0f);
		e.tmpl.visible_after_distance = p_visible_after;
		EffectStart s = start_with(1);
		s.transform.trans = Vec3{ 0, 0, p_distance };
		REQUIRE(w.start(fxt::effect_def("vis", { e }), s).ok());
		for (int i = 0; i < 3; ++i) {
			fx_step_frame(w, 1.0f / 60.0f);
		}
		return w.stats().spawned;
	};
	CHECK(spawned(0.5f, 1.0f) == 0);
	CHECK(spawned(1.0f, 1.0f) > 0);
	CHECK(spawned(2.0f, 1.0f) > 0);
	CHECK(spawned(0.5f, 0.0f) > 0);
}

// SOURCE: notes R21-FX-quads checker correction 3: update-phase evaluators read the rounded-up old age while
// output values (the render builder) read the exact stored normalised age.
TEST_CASE("sim: update evaluators use the next 1/30 s age boundary, outputs the exact record age") {
	FxWorld w;
	EmitterDef e = fxt::emitter_def("ev", 1, 1.0f, 20.0f, 0.01f);
	e.params.distribute_over_time = false;
	e.params.gravity = 10.0f;
	e.params.size = 1.0f;
	EvaluatorDef identity;
	identity.type = EvaluatorType::Polynomial;
	identity.polynomial = PolynomialDef{ { 0, 0, 1, 0 }, -1000.0f, 1000.0f, 1.0f };
	e.evaluators.push_back(identity);
	e.slots[size_t(ProcessorType::Gravity)].present = true;
	e.slots[size_t(ProcessorType::Gravity)].evaluator = 0;
	e.slots[size_t(ProcessorType::Gravity)].input = EvaluatorInput::NormTime;
	e.slots[size_t(ProcessorType::UpdateSize)].present = true;
	e.slots[size_t(ProcessorType::UpdateSize)].evaluator = 0;
	e.slots[size_t(ProcessorType::UpdateSize)].input = EvaluatorInput::NormTime;
	REQUIRE(w.start(fxt::effect_def("ev", { e }), start_with(1)).ok());
	const float dt = 0.05f;
	fx_step_frame(w, dt);
	REQUIRE(w.particles().size() == 1);
	const ParticleVertex &v = w.particles()[0];
	const float exact = dt / 20.0f;
	const float rounded = fx_update_evaluator_age(0.0f, 20.0f);
	CHECK(v.size.x == doctest::Approx(exact));
	CHECK(std::fabs(v.size.x - rounded) > 1e-4f);
	CHECK(v.position.y == doctest::Approx(-10.0f * rounded * dt * dt));
	CHECK(std::fabs(v.position.y - (-10.0f * exact * dt * dt)) > 1e-5f);
}

// SOURCE: notes R22-EN-fxmesh K1-K4, K6-K7 and checker 1-4, 6-7: one probe record per emitter instance, the quad
// and ParticleMesh list writes each effect tick, and the stored-position gate.
TEST_CASE("sim: R22-EN-fxmesh emitter probe records: kinds, list writes, the stored-position gate and children") {
	const Vec3 a{ 10, 20, 30 }, b{ 50, 60, 70 };
	{
		EmitterDef quad = fxt::emitter_def("quad", 4, 60.0f, 0.05f, 0.0f);
		quad.tmpl.emittable = EmittableType::ScreenAlignedQuad;
		EmitterDef trail = fxt::emitter_def("trail", 2, 60.0f, 0.05f, 0.0f);
		trail.tmpl.emittable = EmittableType::Trail;
		EmitterDef point = fxt::emitter_def("point", 2, 60.0f, 0.05f, 0.0f);
		point.tmpl.emittable = EmittableType::Point;
		EmitterDef mesh = fxt::emitter_def("mesh", 2, 60.0f, 0.05f, 0.0f);
		mesh.tmpl.emittable = EmittableType::ParticleMesh;
		mesh.tmpl.mesh = "meshp";
		FxWorld w;
		EffectStart s = start_with(1);
		s.transform.trans = a;
		const bf3::core::Result<EffectHandle> h =
				w.start(fxt::effect_def("probes", { quad, trail, point, mesh }, { 0, 1, 2, 3 }), s);
		REQUIRE(h.ok());
		fx_step_frame(w, 1.0f / 60.0f);
		std::span<const EmitterProbeRecord> r = w.emitter_probes();
		REQUIRE(r.size() == 4);
		CHECK((r[0].generation != 0 && r[0].active && r[0].quad_list && !r[0].mesh_list));
		CHECK((r[0].stored_position == a && r[0].world_translation == a));
		CHECK((r[0].bounds_min == Vec3{ a.x - 1.5f, a.y - 1.5f, a.z - 1.5f }));
		CHECK((r[0].bounds_max == Vec3{ a.x + 1.5f, a.y + 1.5f, a.z + 1.5f }));
		CHECK((!r[0].pending && r[0].spawn_state && !r[0].no_live_particles && !r[0].live_children));
		CHECK(r[0].slot_writes == 1);
		CHECK((!r[1].quad_list && !r[1].mesh_list && r[1].stored_position == a && r[1].slot_writes == 0));
		CHECK((!r[2].quad_list && !r[2].mesh_list && r[2].stored_position == a && r[2].slot_writes == 0));
		CHECK((r[3].mesh_list && !r[3].quad_list && r[3].stored_position == a && r[3].slot_writes == 1));
		fx_step_frame(w, 1.0f / 60.0f);
		r = w.emitter_probes();
		CHECK((r[0].slot_writes == 2 && r[1].slot_writes == 0 && r[2].slot_writes == 0 && r[3].slot_writes == 2));
		Transform moved = Transform::identity();
		moved.trans = b;
		w.set_transform(*h, moved, Vec3{});
		fx_step_frame(w, 1.0f / 60.0f);
		r = w.emitter_probes();
		for (size_t i = 0; i < 4; ++i) {
			CHECK_MESSAGE(r[i].world_translation == b, i);
			CHECK_MESSAGE(r[i].stored_position == a, i);
		}
		CHECK((r[0].slot_writes == 3 && r[1].slot_writes == 0 && r[2].slot_writes == 0 && r[3].slot_writes == 3));
	}
	{
		EmitterDef idle = fxt::emitter_def("idle", 2, 0.0f, 0.05f, 0.0f);
		idle.tmpl.emittable = EmittableType::ScreenAlignedQuad;
		idle.tmpl.visible_after_distance = 1000.0f;
		FxWorld w;
		EffectStart s = start_with(2);
		s.transform.trans = a;
		const bf3::core::Result<EffectHandle> h = w.start(fxt::effect_def("gate", { idle }), s);
		REQUIRE(h.ok());
		fx_step_frame(w, 1.0f / 60.0f);
		const EmitterProbeRecord &first = w.emitter_probes()[0];
		CHECK((first.stored_position == a && !first.pending && !first.spawn_state && first.no_live_particles));
		Transform moved = Transform::identity();
		moved.trans = b;
		w.set_transform(*h, moved, Vec3{});
		fx_step_frame(w, 1.0f / 60.0f);
		const EmitterProbeRecord &second = w.emitter_probes()[0];
		CHECK((second.stored_position == b && second.world_translation == b && second.slot_writes == 2));
	}
	{
		EmitterDef child = fxt::emitter_def("child", 1, 60.0f, 0.5f, 0.0f);
		child.tmpl.emittable = EmittableType::ScreenAlignedQuad;
		EmitterDef parent = fxt::emitter_def("parent", 1, 60.0f, 0.5f, 0.02f);
		parent.tmpl.emittable = EmittableType::ScreenAlignedQuad;
		parent.children = { 1 };
		FxWorld w;
		EffectStart s = start_with(3);
		s.transform.trans = a;
		const bf3::core::Result<EffectHandle> h = w.start(fxt::effect_def("kid", { parent, child }), s);
		REQUIRE(h.ok());
		fx_step_frame(w, 1.0f / 60.0f);
		std::span<const EmitterProbeRecord> r = w.emitter_probes();
		REQUIRE(r.size() == 2);
		CHECK((r[0].active && r[0].emitter == 0 && r[0].slot_writes == 1 && r[0].stored_position == a));
		CHECK((r[1].active && r[1].emitter == 1 && r[1].slot_writes == 0 && r[1].pending));
		CHECK(r[1].stored_position == Vec3{});
		fx_step_frame(w, 1.0f / 60.0f);
		r = w.emitter_probes();
		CHECK((r[1].slot_writes == 1 && r[1].stored_position == a && r[1].no_live_particles == false));
		CHECK(r[0].live_children);
		Transform moved = Transform::identity();
		moved.trans = b;
		w.set_transform(*h, moved, Vec3{});
		fx_step_frame(w, 1.0f / 60.0f);
		r = w.emitter_probes();
		CHECK((r[0].stored_position == a && r[0].world_translation == b));
	}
	{
		EmitterDef quad = fxt::emitter_def("quad", 2, 60.0f, 0.5f, 0.0f);
		quad.tmpl.emittable = EmittableType::ScreenAlignedQuad;
		FxWorld w;
		EffectStart s = start_with(4);
		s.transform.trans = a;
		const auto reset_def = fxt::effect_def("reset", { quad }, { 0 }, 1, true);
		const bf3::core::Result<EffectHandle> first = w.start(reset_def, s);
		REQUIRE(first.ok());
		fx_step_frame(w, 1.0f / 60.0f);
		Transform moved = Transform::identity();
		moved.trans = b;
		w.set_transform(*first, moved, Vec3{});
		fx_step_frame(w, 1.0f / 60.0f);
		CHECK(w.emitter_probes()[0].stored_position == a);
		const bf3::core::Result<EffectHandle> second = w.start(reset_def, s);
		REQUIRE(second.ok());
		fx_step_frame(w, 1.0f / 60.0f);
		const std::span<const EmitterProbeRecord> r = w.emitter_probes();
		REQUIRE(r.size() == 2);
		CHECK((r[0].pending == false && r[0].spawn_state == false && r[0].stored_position == b));
		CHECK((r[1].active && r[1].generation == 1 && r[1].stored_position == a));
	}
	{
		EmitterDef rep = fxt::emitter_def("rep", 8, 60.0f, 0.5f, 0.05f);
		rep.tmpl.emittable = EmittableType::ScreenAlignedQuad;
		rep.tmpl.flags |= kEmitterRepeatParticleSpawning;
		FxWorld w;
		EffectStart s = start_with(5);
		s.transform.trans = a;
		REQUIRE(w.start(fxt::effect_def("repeat", { rep }), s).ok());
		fx_step_frame(w, 0.02f);
		CHECK(w.emitter_probes()[0].spawn_state);
		fx_step_frame(w, 0.02f);
		CHECK(w.emitter_probes()[0].spawn_state);
		fx_step_frame(w, 0.02f);
		CHECK_FALSE(w.emitter_probes()[0].spawn_state);
		fx_step_frame(w, 0.02f);
		CHECK(w.emitter_probes()[0].spawn_state);
	}
}

}
