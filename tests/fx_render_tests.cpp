#include <doctest/doctest.h>

#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/util/splitmix64.h"
#include "bf3/fx/atlas_pixels.h"
#include "bf3/fx/emitter_atlas.h"
#include "bf3/fx/fx_harness.h"
#include "bf3/fx/render_prep.h"
#include "bf3/fx/simulator.h"
#include "fx_test_support.h"
#include "test_support.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

using namespace bf3::fx;
using bf3::core::gameplay::WorkBudget;

namespace {

using bf3::core::splitmix64_next;

std::vector<uint8_t> dx_header(uint32_t p_format, uint32_t p_flags, uint16_t p_width, uint16_t p_height, uint8_t p_mips) {
	std::vector<uint8_t> b(128, 0);
	const uint32_t version = 10;
	std::memcpy(b.data() + 0x00, &version, 4);
	std::memcpy(b.data() + 0x08, &p_format, 4);
	std::memcpy(b.data() + 0x0C, &p_flags, 4);
	std::memcpy(b.data() + 0x10, &p_width, 2);
	std::memcpy(b.data() + 0x12, &p_height, 2);
	const uint16_t one = 1;
	std::memcpy(b.data() + 0x14, &one, 2);
	std::memcpy(b.data() + 0x16, &one, 2);
	b[0x1A] = p_mips;
	return b;
}

struct AtlasInfo {
	std::string name;
	float min_x = 0, min_y = 0, max_x = 0, max_y = 0;
};

fxt::Partition atlas_partition(uint32_t p_seed, uint32_t p_base_seed, uint32_t p_normal_seed, const std::vector<AtlasInfo> &p_infos) {
	fxt::Partition p;
	p.seed = p_seed;
	p.add({ "EmitterSystemAsset", {} });
	fxt::set(p.instances[0].values, "BaseAtlasTexture", p.ext(p_base_seed, 0));
	fxt::set(p.instances[0].values, "NormalAtlasTexture", p.ext(p_normal_seed, 0));
	fxt::Array infos{ "EmitterTextureAtlasInfo", {}, {} };
	for (const AtlasInfo &i : p_infos) {
		infos.structs.push_back({ { "TextureName", p.str(i.name) }, { "MinUv", fxt::v2(i.min_x, i.min_y) }, { "MaxUv", fxt::v2(i.max_x, i.max_y) } });
	}
	fxt::set(p.instances[0].values, "TextureInfos", p.array(std::move(infos)));
	return p;
}

EmitterAtlas make_atlas() {
	fxt::MemResolver db;
	REQUIRE(db.set("fx/r/atlasbase", fxt::target(81)));
	REQUIRE(db.set("fx/r/atlasnormal_n", fxt::target(82)));
	std::map<std::string, std::vector<uint8_t>> res;
	res["fx/r/atlasbase"] = dx_header(2, 0x22, 256, 256, 9);
	res["fx/r/atlasnormal_n"] = dx_header(20, 0x20, 64, 128, 8);
	const std::vector<AtlasInfo> infos{ { "FX/T/Smoke", 0.25f, 0.5f, 0.5f, 0.75f }, { "fx/t/smoke_n", 0.0f, 0.0f, 0.5f, 0.25f },
		{ "Systems/Emitter/DefaultTexture", 0.0f, 0.0f, 0.125f, 0.125f } };
	REQUIRE(db.set("fx/r/emittersystem_win32", atlas_partition(80, 81, 82, infos)));
	EmitterAtlas::ResSource source = [&res](const std::string &p_name) -> bf3::core::Result<std::vector<uint8_t>> {
		const auto it = res.find(p_name);
		if (it == res.end()) {
			return bf3::core::make_error(p_name + ": no such res");
		}
		return it->second;
	};
	WorkBudget budget;
	bf3::core::Result<EmitterAtlas> a = EmitterAtlas::load(db, source, "fx/r/emittersystem_win32", budget);
	REQUIRE_MESSAGE(a.ok(), (a.ok() ? std::string() : a.error().message));
	return std::move(*a);
}

EffectStart at(float p_x, float p_y, float p_z, uint64_t p_seed = 1, bool p_first_person = false) {
	EffectStart s;
	s.transform.trans = Vec3{ p_x, p_y, p_z };
	s.seed = p_seed;
	s.first_person = p_first_person;
	return s;
}

EmitterDef burst(const std::string &p_name, uint32_t p_count, EmittableType p_type = EmittableType::ScreenAlignedQuad, uint32_t p_flags = 0,
		const std::string &p_texture = "fx/t/smoke") {

	EmitterDef e = fxt::emitter_def(p_name, p_count, float(p_count - 1) * 100.0f + 1.0f, 100.0f, 0.01f);
	e.params.distribute_over_time = false;
	e.tmpl.emittable = p_type;
	e.tmpl.flags |= p_flags;
	e.texture.texture = p_texture;
	e.texture.normal_map = "fx/t/smoke_n";
	e.texture.frame_count = 8;
	e.texture.frame_columns = 4;
	return e;
}

FxView view_along_z() {
	FxView v;
	v.camera_position = Vec3{ 0, 0, 0 };
	v.camera_forward = Vec3{ 0, 0, 1 };
	return v;
}

uint32_t row_of(const FxInstance &p_in) {
	return uint32_t(p_in.custom[0]);
}

}

TEST_SUITE("fx-render-unit") {

TEST_CASE("batch keys: index round trip, classes, blends, passes") {
	std::set<size_t> seen;
	for (size_t i = 0; i < kMaxFxBatches; ++i) {
		const FxBatchKey k = fx_batch_key_at(i);
		CHECK(fx_batch_index(k) == i);
		seen.insert(fx_batch_index(k));
	}
	CHECK(seen.size() == kMaxFxBatches);
	EmitterDef e;
	e.tmpl.emittable = EmittableType::ScreenAlignedQuad;
	CHECK(fx_batch_key(e, false) == FxBatchKey{ FxShaderClass::Saq, FxBlend::Alpha, FxPass::World });
	e.tmpl.emittable = EmittableType::DirectionAlignedQuad;
	e.tmpl.flags = kEmitterEmissive;
	CHECK(fx_batch_key(e, true) == FxBatchKey{ FxShaderClass::Daq, FxBlend::Additive, FxPass::FirstPerson });
	e.tmpl.flags = kEmitterEmissive | kEmitterOpaque;
	CHECK(fx_batch_key(e, false).blend == FxBlend::Additive);
	e.tmpl.flags = kEmitterOpaque;
	CHECK(fx_batch_key(e, false) == FxBatchKey{ FxShaderClass::Daq, FxBlend::Opaque, FxPass::World });
	e.tmpl.flags = kEmitterEmissive;
	e.tmpl.emittable = EmittableType::WorldAlignedQuad;
	CHECK(fx_batch_key(e, false).shader == FxShaderClass::Waq);
	e.tmpl.emittable = EmittableType::Quad;
	CHECK(fx_batch_key(e, false).shader == FxShaderClass::Waq);
	e.tmpl.emittable = EmittableType::ParticleMesh;
	CHECK(fx_batch_key(e, false).shader == FxShaderClass::Mesh);
	e.tmpl.emittable = EmittableType::Trail;
	CHECK(fx_batch_key(e, false).shader == FxShaderClass::Saq);
	e.tmpl.emittable = EmittableType::Point;
	CHECK(fx_batch_key(e, false).shader == FxShaderClass::Saq);
}

TEST_CASE("alpha levels: packing exact on the 10-bit grid, clamped, finite") {
	for (uint32_t a = 0; a <= kFxAlphaLevelSteps; a += 31) {
		for (uint32_t b = 0; b <= kFxAlphaLevelSteps; b += 37) {
			const float mn = float(a) / float(kFxAlphaLevelSteps), mx = float(b) / float(kFxAlphaLevelSteps);
			const float packed = fx_pack_alpha_levels(mn, mx);
			CHECK(packed == float(a * (kFxAlphaLevelSteps + 1) + b));
			float umn = -1, umx = -1;
			fx_unpack_alpha_levels(packed, umn, umx);
			CHECK(std::fabs(umn - mn) < 1e-6f);
			CHECK(std::fabs(umx - mx) < 1e-6f);
		}
	}
	float mn = 0, mx = 0;
	fx_unpack_alpha_levels(fx_pack_alpha_levels(-3.0f, 7.0f), mn, mx);
	CHECK(mn == 0.0f);
	CHECK(mx == 1.0f);
	fx_unpack_alpha_levels(fx_pack_alpha_levels(std::nanf(""), std::nanf("")), mn, mx);
	CHECK(mn == 0.0f);
	CHECK(mx == 1.0f);

	CHECK(fx_pack_alpha_levels(1.0f, 1.0f) == float(kFxAlphaLevelSteps * (kFxAlphaLevelSteps + 1) + kFxAlphaLevelSteps));
}

TEST_CASE("soft particle fade: multiplier to runtime scale and stream w arithmetic") {
	CHECK(fx_soft_particle_scale(0.0f) == doctest::Approx(1.0f));
	CHECK(fx_soft_particle_scale(0.5f) == doctest::Approx(2.25f));
	CHECK(fx_soft_particle_scale(1.0f) == doctest::Approx(4.0f));
	CHECK(fx_soft_particle_scale(-0.25f) == doctest::Approx(0.75f));
	CHECK(fx_soft_particle_scale(-0.458f) == doctest::Approx(0.542f));
	const float w0 = fx_soft_particle_stream_w(fx_soft_particle_scale(0.0f), 7.0f, 7.0f);
	const float w_plus = fx_soft_particle_stream_w(fx_soft_particle_scale(0.5f), 7.0f, 7.0f);
	const float w_minus = fx_soft_particle_stream_w(fx_soft_particle_scale(-0.25f), 7.0f, 7.0f);
	CHECK(w0 == doctest::Approx(2.0f / 7.0f));
	CHECK(w_plus == doctest::Approx(4.5f / 7.0f));
	CHECK(w_minus == doctest::Approx(1.5f / 7.0f));
	CHECK(1.0f / w0 == doctest::Approx(3.5f));
	CHECK(1.0f / w_plus == doctest::Approx(1.5555556f));
	CHECK(1.0f / w_minus == doctest::Approx(4.6666667f));
	CHECK(fx_soft_particle_stream_w(1.0f, 4.0f, 10.0f) == doctest::Approx(w0));
	CHECK(fx_soft_particle_stream_w(1.0f, 0.0f, 0.0f) == doctest::Approx(20000.0f));
}

TEST_CASE("prepare: SoftParticlesFadeDistanceMultiplier becomes the runtime soft scale s") {
	const EmitterAtlas atlas = make_atlas();
	FxWorld w;
	EmitterDef e0 = burst("soft0", 1), e1 = burst("soft1", 1), e2 = burst("soft2", 1);
	e0.tmpl.soft_particles_fade = 0.0f;
	e1.tmpl.soft_particles_fade = 0.5f;
	e2.tmpl.soft_particles_fade = -0.25f;
	REQUIRE(w.start(fxt::effect_def("soft", { e0, e1, e2 }, { 0, 1, 2 }), at(0, 0, 5)).ok());
	fx_step_frame(w, 1.0f / 60.0f);
	RenderPrep prep;
	prep.prepare(w, view_along_z(), atlas);
	REQUIRE(prep.emitter_params().size() == 3);
	const auto found = [&](uint32_t p_emitter) {
		const auto outs = w.outputs();
		for (size_t i = 0; i < outs.size(); ++i) {
			if (outs[i].emitter == p_emitter) {
				return prep.emitter_params()[i].flipbook[3];
			}
		}
		return -1.0f;
	};
	CHECK(found(0) == doctest::Approx(1.0f));
	CHECK(found(1) == doctest::Approx(2.25f));
	CHECK(found(2) == doctest::Approx(0.75f));
}

TEST_CASE("prepare: instance count, batch order, back-to-front sort, rows and params") {
	const EmitterAtlas atlas = make_atlas();
	FxWorld w;

	const auto alpha = fxt::effect_def("alpha", { burst("a", 3) });
	const auto add = fxt::effect_def("add", { burst("b", 2, EmittableType::ScreenAlignedQuad, kEmitterEmissive) });
	const auto daq = fxt::effect_def("daq", { burst("c", 4, EmittableType::DirectionAlignedQuad) });
	REQUIRE(w.start(alpha, at(0, 0, 5, 1)).ok());
	REQUIRE(w.start(fxt::effect_def("alpha2", { burst("a", 3) }), at(0, 0, 20, 2)).ok());
	REQUIRE(w.start(add, at(0, 0, 30, 3)).ok());
	REQUIRE(w.start(daq, at(1, 0, 8, 4)).ok());
	REQUIRE(w.start(fxt::effect_def("fp", { burst("d", 2) }), at(0, 0, 1, 5, true)).ok());
	fx_step_frame(w, 1.0f / 60.0f);
	REQUIRE(w.particles().size() == 3 + 3 + 2 + 4 + 2);

	RenderPrep prep;
	prep.prepare(w, view_along_z(), atlas);
	CHECK(prep.instances().size() == w.particles().size());
	CHECK(prep.stats().instances == w.particles().size());
	CHECK(prep.emitter_params().size() == w.outputs().size());
	CHECK(prep.stats().unresolved_this_frame == 0);
	CHECK(prep.stats().first_person_instances == 2);

	const auto batches = prep.batches();
	REQUIRE(batches.size() == 4);
	CHECK(batches[0].key == FxBatchKey{ FxShaderClass::Saq, FxBlend::Alpha, FxPass::World });
	CHECK(batches[1].key == FxBatchKey{ FxShaderClass::Daq, FxBlend::Alpha, FxPass::World });
	CHECK(batches[2].key == FxBatchKey{ FxShaderClass::Saq, FxBlend::Additive, FxPass::World });
	CHECK(batches[3].key == FxBatchKey{ FxShaderClass::Saq, FxBlend::Alpha, FxPass::FirstPerson });
	uint32_t next = 0;
	for (const FxBatch &b : batches) {
		CHECK(b.first_instance == next);
		next += b.instance_count;
	}
	CHECK(next == prep.instances().size());
	CHECK(batches[0].instance_count == 6);
	CHECK(batches[0].emitters == 2);

	const auto inst = prep.instances();
	const auto outs = w.outputs();
	const auto parts = w.particles();
	const EmitterOutput &first = outs[row_of(inst[0])];
	CHECK(first.emitter_transform.trans.z == doctest::Approx(20.0f));
	CHECK(outs[row_of(inst[3])].emitter_transform.trans.z == doctest::Approx(5.0f));
	for (uint32_t k = 0; k < 3; ++k) {
		const ParticleVertex &p = parts[first.first_particle + k];
		const FxInstance &in = inst[k];
		CHECK(row_of(in) == row_of(inst[0]));

		CHECK(in.transform[3] == p.position.x);
		CHECK(in.transform[7] == p.position.y);
		CHECK(in.transform[11] == p.position.z);
		CHECK(in.transform[0] == doctest::Approx(p.size.x * std::cos(p.rotation)));
		CHECK(in.transform[4] == doctest::Approx(p.size.x * std::sin(p.rotation)));
		CHECK(in.transform[1] == doctest::Approx(-p.size.y * std::sin(p.rotation)));
		CHECK(in.transform[5] == doctest::Approx(p.size.y * std::cos(p.rotation)));
		CHECK(in.color[0] == p.color.x);
		CHECK(in.color[3] == p.color.w);
		CHECK(in.custom[1] == p.frame);
		CHECK(in.custom[2] == fx_pack_alpha_levels(p.alpha_min, p.alpha_max));
		CHECK(in.custom[3] == p.alpha_scale);
	}

	const FxEmitterParams &row = prep.emitter_params()[row_of(inst[0])];
	CHECK(row.base_rect[0] == doctest::Approx(0.25f));
	CHECK(row.base_rect[1] == doctest::Approx(0.5f));
	CHECK(row.base_rect[2] == doctest::Approx(0.25f));
	CHECK(row.base_rect[3] == doctest::Approx(0.25f));
	CHECK(row.flipbook[0] == 8.0f);
	CHECK(row.flipbook[1] == 4.0f);
	CHECK(row.normal_rect[2] == doctest::Approx(0.5f));
	CHECK(row.normal_rect[3] == doctest::Approx(0.25f));
	CHECK(row.lighting[2] == 0.0f);
	const FxBatch &addb = batches[2];
	CHECK(prep.emitter_params()[row_of(inst[addb.first_instance])].lighting[2] == 1.0f);

	const FxInstance &d = inst[batches[1].first_instance];
	const float zl = std::sqrt(d.transform[2] * d.transform[2] + d.transform[6] * d.transform[6] + d.transform[10] * d.transform[10]);
	CHECK(zl == doctest::Approx(1.0f));
	CHECK(d.transform[4] == 0.0f);
	CHECK(d.transform[1] == 0.0f);

	for (const FxBatch &b : batches) {
		for (uint32_t k = 0; k < b.instance_count; ++k) {
			const FxInstance &in = inst[b.first_instance + k];
			CHECK(in.transform[3] >= b.aabb_min.x);
			CHECK(in.transform[3] <= b.aabb_max.x);
			CHECK(in.transform[11] >= b.aabb_min.z);
			CHECK(in.transform[11] <= b.aabb_max.z);
		}
	}

	FxView back;
	back.camera_position = Vec3{ 0, 0, 40 };
	back.camera_forward = Vec3{ 0, 0, -1 };
	prep.prepare(w, back, atlas);
	CHECK(outs[row_of(prep.instances()[0])].emitter_transform.trans.z == doctest::Approx(5.0f));
	CHECK(prep.instances().size() == w.particles().size());
}

TEST_CASE("prepare: unresolved textures fall back to the default entry and are counted") {
	const EmitterAtlas atlas = make_atlas();
	FxWorld w;
	REQUIRE(w.start(fxt::effect_def("missing", { burst("m", 2, EmittableType::ScreenAlignedQuad, 0, "fx/t/nothere") }), at(0, 0, 4)).ok());
	REQUIRE(w.start(fxt::effect_def("empty", { burst("e", 1, EmittableType::ScreenAlignedQuad, 0, "") }), at(0, 0, 6, 2)).ok());

	REQUIRE(w.start(fxt::effect_def("normal", { burst("n", 1, EmittableType::ScreenAlignedQuad, 0, "fx/t/smoke_n") }), at(0, 0, 7, 3)).ok());
	fx_step_frame(w, 1.0f / 60.0f);
	RenderPrep prep;
	prep.prepare(w, view_along_z(), atlas);
	CHECK(prep.stats().unresolved_this_frame == 3);
	CHECK(prep.stats().unresolved_textures == 3);
	for (const FxEmitterParams &row : prep.emitter_params()) {
		CHECK(row.base_rect[2] == doctest::Approx(0.125f));
	}
	CHECK(prep.instances().size() == w.particles().size());
	prep.prepare(w, view_along_z(), atlas);
	CHECK(prep.stats().unresolved_textures == 6);
	CHECK(prep.stats().frames == 2);
}

TEST_CASE("prepare: Waq and mesh particle transforms, each mesh particle scaled by its size") {
	const EmitterAtlas atlas = make_atlas();
	FxWorld w;
	EmitterDef waq = burst("w", 2, EmittableType::WorldAlignedQuad);
	EmitterDef mesh = burst("m", 3, EmittableType::ParticleMesh);
	mesh.tmpl.mesh = "fx/meshes/m";
	REQUIRE(w.start(fxt::effect_def("waq", { waq }), at(0, 0, 3)).ok());
	REQUIRE(w.start(fxt::effect_def("mesh", { mesh }), at(0, 0, 4, 2)).ok());
	fx_step_frame(w, 1.0f / 60.0f);
	RenderPrep prep;
	prep.prepare(w, view_along_z(), atlas);
	CHECK(prep.stats().mesh_instances == 3);

	FxWorld w2;
	REQUIRE(w2.start(fxt::effect_def("bare", { burst("b", 2, EmittableType::ParticleMesh, 0, "") }), at(0, 0, 4, 3)).ok());
	fx_step_frame(w2, 1.0f / 60.0f);
	RenderPrep prep2;
	prep2.prepare(w2, view_along_z(), atlas);
	CHECK(prep2.stats().unresolved_this_frame == 0);
	CHECK(prep2.stats().mesh_instances == 2);
	REQUIRE(prep2.emitter_params().size() == 1);
	CHECK(prep2.emitter_params()[0].base_rect[2] == kFxRectWhite);
	for (const FxBatch &b : prep.batches()) {
		const FxInstance &in = prep.instances()[b.first_instance];
		if (b.key.shader == FxShaderClass::Waq) {

			CHECK(in.transform[2] == 0.0f);
			CHECK(in.transform[6] == 1.0f);
			CHECK(in.transform[10] == 0.0f);
		}
		if (b.key.shader == FxShaderClass::Mesh) {
			float size = 0.0f;
			for (const ParticleVertex &p : w.particles()) {
				size = std::max(size, p.size.x);
			}
			REQUIRE(size > 0.0f);
			for (uint32_t i = 0; i < b.instance_count; ++i) {
				const FxInstance &mi = prep.instances()[b.first_instance + i];
				const float *t = mi.transform;
				for (int c = 0; c < 3; ++c) {
					CHECK(std::sqrt(t[c] * t[c] + t[4 + c] * t[4 + c] + t[8 + c] * t[8 + c]) == doctest::Approx(size));
				}
				const std::string *mesh_name = prep.row_mesh(row_of(mi));
				REQUIRE(mesh_name != nullptr);
				CHECK(*mesh_name == "fx/meshes/m");
			}
		}
	}
}

// SOURCE: notes R22-EN-fxmesh K7 and checker 6: each mesh batch row carries its emitter instance id and generation
// so the draw can resolve the emitter slot's record pointer.
TEST_CASE("prepare: mesh rows carry their emitter instance and generation for the probe slot") {
	const EmitterAtlas atlas = make_atlas();
	EmitterDef mesh = burst("m", 2, EmittableType::ParticleMesh);
	mesh.tmpl.mesh = "fx/meshes/probe";
	FxWorld w;
	REQUIRE(w.start(fxt::effect_def("probe", { mesh }), at(7, 8, 9, 5)).ok());
	fx_step_frame(w, 1.0f / 60.0f);
	REQUIRE(w.outputs().size() == 1);
	const EmitterOutput &o = w.outputs()[0];
	REQUIRE(w.emitter_probes().size() == 1);
	const EmitterProbeRecord &r = w.emitter_probes()[0];
	CHECK(o.emitter_instance == 0);
	CHECK(o.emitter_generation == r.generation);
	CHECK(r.generation != 0);
	CHECK((r.mesh_list && !r.quad_list && r.stored_position == Vec3{ 7, 8, 9 }));
	RenderPrep prep;
	prep.prepare(w, view_along_z(), atlas);
	const FxBatch *mesh_batch = nullptr;
	for (const FxBatch &b : prep.batches()) {
		if (b.key.shader == FxShaderClass::Mesh) {
			mesh_batch = &b;
		}
	}
	REQUIRE(mesh_batch != nullptr);
	REQUIRE(mesh_batch->instance_count == 2);
	for (uint32_t i = 0; i < mesh_batch->instance_count; ++i) {
		const FxInstance &in = prep.instances()[mesh_batch->first_instance + i];
		const FxEmitterProbeRef ref = prep.emitter_probe(row_of(in));
		CHECK(ref.instance == 0);
		CHECK(ref.generation == r.generation);
	}
	CHECK(prep.emitter_probe(9999).instance == 0xFFFFFFFFu);
	w.clear();
	CHECK(w.emitter_probes().empty());
}

TEST_CASE(
		"lights: one per output, its intensity the mean of its particles', intensity-weighted, priority, the 64 pool") {
	const EmitterAtlas atlas = make_atlas();
	FxWorldConfig cfg;
	FxWorld w(cfg);
	EmitterDef e = burst("l", 4, EmittableType::ScreenAlignedQuad, kEmitterActAsPointLight | kEmitterEmissive);
	e.tmpl.light.radius = 5;
	e.tmpl.light.color = Vec3{ 1, 0.5f, 0.25f };
	e.tmpl.light.pivot = Vec3{ 0, 2, 0 };
	const auto def = fxt::effect_def("light", { e }, { 0 }, 100);

	for (uint32_t i = 0; i < 70; ++i) {
		REQUIRE(w.start(def, at(0, 0, 10.0f + float(i), 100 + i)).ok());
	}
	fx_step_frame(w, 1.0f / 60.0f);
	REQUIRE(w.lights().size() == 70 * 4);
	RenderPrep prep;
	prep.prepare(w, view_along_z(), atlas);
	CHECK(prep.stats().light_candidates == 70);
	CHECK(prep.lights().size() == kMaxFxLights);
	CHECK(prep.stats().lights_dropped == 70 - kMaxFxLights);
	float last = std::numeric_limits<float>::max();
	for (const FxLight &l : prep.lights()) {
		CHECK(l.priority <= last);
		last = l.priority;
		CHECK(l.radius == 5.0f);
		CHECK(l.intensity == doctest::Approx(1.0f));
		CHECK(l.color.x == doctest::Approx(1.0f));
		CHECK(l.color.y == doctest::Approx(0.5f));
		CHECK(l.color.z == doctest::Approx(0.25f));
		CHECK(l.position.y == doctest::Approx(2.0f));
		CHECK(l.position.z < 10.0f + 64.0f);
		CHECK_FALSE(l.first_person);
	}

	FxWorld w2;
	REQUIRE(w2.start(def, at(0, -2, 0, 7, true)).ok());
	fx_step_frame(w2, 1.0f / 60.0f);
	prep.prepare(w2, view_along_z(), atlas);
	REQUIRE(prep.lights().size() == 1);
	CHECK(std::isfinite(prep.lights()[0].priority));
	CHECK(prep.lights()[0].priority == doctest::Approx(1.0f / kFxLightMinDistance2));
	CHECK(prep.lights()[0].first_person);
}

TEST_CASE("exclusion volumes: an ExclusionVolumeCullEnable emitter's particles inside a volume are not drawn, other "
		  "emitters' are") {
	const EmitterAtlas atlas = make_atlas();
	FxWorld w;
	const auto culled = fxt::effect_def(
			"culled", { burst("c", 4, EmittableType::ScreenAlignedQuad, kEmitterExclusionVolumeCull) }, { 0 }, 2);
	const auto kept = fxt::effect_def("kept", { burst("k", 3) });
	REQUIRE(w.start(culled, at(0, 0, 10, 1)).ok());
	REQUIRE(w.start(kept, at(0, 0, 10, 2)).ok());
	REQUIRE(w.start(culled, at(0, 0, 20, 3)).ok());
	fx_step_frame(w, 1.0f / 60.0f);
	RenderPrep prep;
	prep.prepare(w, view_along_z(), atlas);
	CHECK(prep.instances().size() == 11);
	CHECK(prep.stats().excluded_particles == 0);
	FxExclusionVolume v;
	v.transform.trans = Vec3{ 0, 0, 10 };
	v.half_extents = Vec3{ 2, 2, 2 };
	prep.set_exclusion_volumes({ v });
	prep.prepare(w, view_along_z(), atlas);
	CHECK(prep.instances().size() == 7);
	CHECK(prep.stats().excluded_particles == 4);
	CHECK(fx_inside_exclusion_volume(v, Vec3{ 1.9f, -1.9f, 11.9f }));
	CHECK_FALSE(fx_inside_exclusion_volume(v, Vec3{ 0, 2.1f, 10 }));
}

TEST_CASE("atlas pixels: NormalDXT5RGA -> BC5 on synthetic blocks") {

	std::vector<uint8_t> block(16, 0);
	const uint8_t alpha[8] = { 200, 10, 0x24, 0x92, 0x49, 0x24, 0x92, 0x49 };
	std::memcpy(block.data(), alpha, 8);
	const uint16_t c0 = uint16_t(31 << 11), c1 = 0;
	std::memcpy(block.data() + 8, &c0, 2);
	std::memcpy(block.data() + 10, &c1, 2);
	const uint32_t idx = 0xE4E4E4E4u;
	std::memcpy(block.data() + 12, &idx, 4);
	std::vector<uint8_t> out;
	WorkBudget budget;
	REQUIRE(convert_normal_dxt5rga_to_bc5(block.data(), block.size(), 4, 4, out, budget).ok());
	REQUIRE(out.size() == 16);

	CHECK(std::memcmp(out.data() + 8, alpha, 8) == 0);

	CHECK(out[0] == 255);
	CHECK(out[1] == 0);
	uint64_t bits = 0;
	for (int i = 0; i < 6; ++i) {
		bits |= uint64_t(out[2 + i]) << (8 * i);
	}
	const int expect[4] = { 255, 0, 170, 85 };
	for (int i = 0; i < 16; ++i) {
		const uint32_t k = uint32_t((bits >> (3 * i)) & 7);
		const int v = k == 0 ? 255 : (k == 1 ? 0 : ((7 - int(k - 1)) * 255 + int(k - 1) * 0 + 3) / 7);
		CHECK(std::abs(v - expect[i % 4]) <= 19);
	}

	std::vector<uint8_t> flat(16, 0);
	const uint16_t mid = uint16_t(16 << 11);
	std::memcpy(flat.data() + 8, &mid, 2);
	std::memcpy(flat.data() + 10, &mid, 2);
	out.clear();
	REQUIRE(convert_normal_dxt5rga_to_bc5(flat.data(), flat.size(), 4, 4, out, budget).ok());
	CHECK(out[0] == out[1]);

	out.clear();
	CHECK_FALSE(convert_normal_dxt5rga_to_bc5(block.data(), 15, 4, 4, out, budget).ok());
	CHECK_FALSE(convert_normal_dxt5rga_to_bc5(block.data(), 16, 8, 4, out, budget).ok());
	CHECK_FALSE(convert_normal_dxt5rga_to_bc5(block.data(), 16, 0, 4, out, budget).ok());
	CHECK_FALSE(convert_normal_dxt5rga_to_bc5(nullptr, 16, 4, 4, out, budget).ok());
	CHECK_FALSE(convert_normal_dxt5rga_to_bc5(block.data(), 16, 1u << 20, 4, out, budget).ok());
	CHECK(out.empty());

	std::vector<uint8_t> big(atlas_level_bytes(64, 64), 0);
	WorkBudget tiny(3);
	CHECK_FALSE(convert_normal_dxt5rga_to_bc5(big.data(), big.size(), 64, 64, out, tiny).ok());
	CHECK(out.empty());
	CHECK(atlas_level_bytes(1, 1) == 16);
	CHECK(atlas_level_bytes(5, 3) == 32);
}

namespace {

bf3::core::res::LoadedTexture synthetic_texture(bf3::core::res::TextureFormat p_format, uint16_t p_w, uint16_t p_h, uint8_t p_mips) {
	bf3::core::res::LoadedTexture t;
	t.texture.kind = bf3::core::res::TextureKind::Texture2D;
	t.texture.format = p_format;
	t.texture.width = p_w;
	t.texture.height = p_h;
	t.texture.depth = 1;
	t.texture.slice_count = 1;
	t.texture.mip_count = p_mips;
	uint64_t rng = 99;
	for (uint8_t m = 0; m < p_mips; ++m) {
		const uint64_t n = atlas_level_bytes(std::max(1u, uint32_t(p_w) >> m), std::max(1u, uint32_t(p_h) >> m));
		t.texture.mip_sizes.push_back(uint32_t(n));
		for (uint64_t i = 0; i < n; ++i) {
			t.chunk.bytes.push_back(uint8_t(splitmix64_next(rng)));
		}
	}
	t.texture.mip_chain_size = uint32_t(t.chunk.bytes.size());
	return t;
}

AtlasTextureInfo info_of(const bf3::core::res::LoadedTexture &p_t, const std::string &p_name, bool p_srgb) {
	AtlasTextureInfo i;
	i.partition = p_name;
	i.format = p_t.texture.format;
	i.srgb = p_srgb;
	i.width = p_t.texture.width;
	i.height = p_t.texture.height;
	i.mips = p_t.texture.mip_count;
	return i;
}

AtlasPixels synthetic_pixels() {
	WorkBudget budget;
	const auto base = synthetic_texture(bf3::core::res::TextureFormat::Dxt5, 64, 64, 7);
	const auto normal = synthetic_texture(bf3::core::res::TextureFormat::NormalDxt5Rga, 32, 64, 7);
	AtlasPixels px;
	auto b = prepare_atlas_image(base, info_of(base, "fx/r/atlasbase", true), budget);
	auto n = prepare_atlas_image(normal, info_of(normal, "fx/r/atlasnormal_n", false), budget);
	REQUIRE(b.ok());
	REQUIRE(n.ok());
	px.base = std::move(*b);
	px.normal = std::move(*n);
	return px;
}

}

TEST_CASE("atlas pixels: image preparation from a synthetic texture") {
	WorkBudget budget;
	const auto base = synthetic_texture(bf3::core::res::TextureFormat::Dxt5, 64, 64, 7);
	auto b = prepare_atlas_image(base, info_of(base, "fx/r/atlasbase", true), budget);
	REQUIRE(b.ok());
	CHECK(b->format == bf3::core::res::PixelFormat::Bc3);
	CHECK(b->srgb);
	CHECK(b->mips.size() == 7);
	CHECK(b->bytes == base.chunk.bytes);
	CHECK(b->mips[6].width == 1);
	CHECK(b->mips[6].size == 16);

	const auto normal = synthetic_texture(bf3::core::res::TextureFormat::NormalDxt5Rga, 32, 64, 7);
	auto n = prepare_atlas_image(normal, info_of(normal, "fx/r/atlasnormal_n", true), budget);
	REQUIRE(n.ok());
	CHECK(n->format == bf3::core::res::PixelFormat::Bc5);
	CHECK_FALSE(n->srgb);
	CHECK(n->bytes.size() == normal.chunk.bytes.size());

	for (size_t at = 0; at < n->bytes.size(); at += 16) {
		CHECK(std::memcmp(n->bytes.data() + at + 8, normal.chunk.bytes.data() + at, 8) == 0);
	}

	AtlasTextureInfo wrong = info_of(base, "x", true);
	wrong.width = 128;
	CHECK_FALSE(prepare_atlas_image(base, wrong, budget).ok());
	auto dxt1 = base;
	dxt1.texture.format = bf3::core::res::TextureFormat::Dxt1;
	CHECK_FALSE(prepare_atlas_image(dxt1, info_of(dxt1, "x", true), budget).ok());
	auto short_chunk = base;
	short_chunk.chunk.bytes.resize(short_chunk.chunk.bytes.size() - 1);
	CHECK_FALSE(prepare_atlas_image(short_chunk, info_of(short_chunk, "x", true), budget).ok());
	AtlasTextureInfo more = info_of(base, "x", true);
	more.mips = 8;
	CHECK_FALSE(prepare_atlas_image(base, more, budget).ok());
}

TEST_CASE("atlas pixels: blob round trip, every truncation, seeded mutations") {
	const AtlasPixels px = synthetic_pixels();
	const std::vector<uint8_t> blob = encode_atlas_pixels(px);
	AtlasPixels back;
	REQUIRE(decode_atlas_pixels(blob, back).ok());
	CHECK(back.base.bytes == px.base.bytes);
	CHECK(back.normal.bytes == px.normal.bytes);
	CHECK(back.base.partition == px.base.partition);
	CHECK(back.base.srgb);
	CHECK_FALSE(back.normal.srgb);
	CHECK(back.normal.mips.size() == px.normal.mips.size());
	CHECK(encode_atlas_pixels(back) == blob);

	size_t failures = 0;
	for (size_t n = 0; n < blob.size(); n += (n < 512 ? 1 : 97)) {
		std::vector<uint8_t> cut(blob.begin(), blob.begin() + ptrdiff_t(n));
		AtlasPixels x;
		if (!decode_atlas_pixels(cut, x).ok()) {
			++failures;
		} else {
			FAIL("a truncated blob decoded at " << n);
		}
	}
	CHECK(failures > 0);

	std::vector<uint8_t> longer = blob;
	longer.push_back(0);
	CHECK_FALSE(decode_atlas_pixels(longer, back).ok());

	uint64_t rng = 0xF2;
	size_t decoded = 0;
	for (int round = 0; round < 4000; ++round) {
		std::vector<uint8_t> m = blob;
		const size_t flips = 1 + splitmix64_next(rng) % 4;
		for (size_t k = 0; k < flips; ++k) {
			const uint64_t r = splitmix64_next(rng);
			const size_t limit = std::min<size_t>(m.size(), 400);
			const size_t at = size_t(r % limit);
			switch ((r >> 32) % 4) {
				case 0:
					m[at] ^= uint8_t(1u << ((r >> 40) % 8));
					break;
				case 1:
					m[at] = 0xFF;
					break;
				case 2:
					if (at + 4 <= m.size()) {
						const uint32_t big = 0x7FFFFFFFu;
						std::memcpy(m.data() + at, &big, 4);
					}
					break;
				default:
					m[at] = 0;
					break;
			}
		}
		AtlasPixels x;
		if (decode_atlas_pixels(m, x).ok()) {
			++decoded;
			CHECK(x.base.bytes.size() <= kAtlasPixelsMaxBytes);
			uint64_t sum = 0;
			for (const AtlasMip &mip : x.base.mips) {
				sum += mip.size;
			}
			CHECK(sum == x.base.bytes.size());
		}
	}
	MESSAGE("mutations that still decoded: " << decoded << " of 4000");

	std::vector<uint8_t> empty;
	CHECK_FALSE(decode_atlas_pixels(empty, back).ok());
}

TEST_CASE("fx draw: the distance scale runs from the near value to the far value over its length") {
	EmitterTemplateDef t;
	CHECK(fx_distance_scale(t, 3.0f) == doctest::Approx(1.0f));
	t.distance_scale_near = 0.5f;
	t.distance_scale_far = 1.0f;
	t.distance_scale_length = 15.0f;
	CHECK(fx_distance_scale(t, 0.0f) == doctest::Approx(0.5f));
	CHECK(fx_distance_scale(t, 7.5f) == doctest::Approx(0.75f));
	CHECK(fx_distance_scale(t, 15.0f) == doctest::Approx(1.0f));
	CHECK(fx_distance_scale(t, 900.0f) == doctest::Approx(1.0f));
	t.distance_scale_near = 0.0f;
	t.distance_scale_length = 0.0f;
	CHECK(fx_distance_scale(t, 1.0f) == doctest::Approx(1.0f));
}

TEST_CASE("fx draw: soft particles fade by sizeTerm / (2 s) with s = 1 + f, squared above 1") {
	CHECK(fx_soft_fade_distance(7.0f, 7.0f, 0.0f) == doctest::Approx(3.5f));
	CHECK(fx_soft_fade_distance(7.0f, 7.0f, 0.5f) == doctest::Approx(3.5f / 2.25f));
	CHECK(fx_soft_fade_distance(7.0f, 7.0f, 1.0f) == doctest::Approx(3.5f / 4.0f));
	CHECK(fx_soft_fade_distance(7.0f, 7.0f, -0.25f) == doctest::Approx(3.5f / 0.75f));
	CHECK(fx_soft_fade_distance(7.0f, 7.0f, -0.458f) == doctest::Approx(3.5f / 0.542f));
	CHECK(fx_soft_fade_distance(0.0f, 0.0f, 0.0f) == doctest::Approx(5.0e-5f));
}

TEST_CASE("fx draw: the size pivot puts the particle at that point of the quad, -1 and 1 its edges") {
	ParticleVertex p;
	p.position = { 10, 20, 30 };
	p.size = { 2, 4, 0 };
	const FxViewAxes axes = fx_view_axes({ 0, 0, -1 });
	CHECK(axes.right.x == doctest::Approx(1.0f));
	CHECK(axes.up.y == doctest::Approx(1.0f));
	const Vec3 same =
			fx_pivoted_position(FxShaderClass::Saq, false, { 0, 0 }, p, { 1, 0, 0 }, { 0, 1, 0 }, axes.right, axes.up);
	CHECK(same.y == doctest::Approx(20.0f));
	const Vec3 raised = fx_pivoted_position(
			FxShaderClass::Saq, false, { 0, -0.5f }, p, { 1, 0, 0 }, { 0, 1, 0 }, axes.right, axes.up);
	CHECK(raised.x == doctest::Approx(10.0f));
	CHECK(raised.y == doctest::Approx(21.0f));
	const Vec3 bottom = fx_pivoted_position(
			FxShaderClass::Saq, false, { 0, -1.0f }, p, { 1, 0, 0 }, { 0, 1, 0 }, axes.right, axes.up);
	CHECK(bottom.y - p.size.y * 0.5f == doctest::Approx(p.position.y));
	p.axis = { 0, 1, 0 };
	const Vec3 along = fx_pivoted_position(
			FxShaderClass::Daq, false, { 0, -0.5f }, p, { 1, 0, 0 }, { 0, 1, 0 }, axes.right, axes.up);
	CHECK(along.y == doctest::Approx(21.0f));
	const Vec3 flat = fx_pivoted_position(
			FxShaderClass::Waq, true, { 0.5f, 0 }, p, { 1, 0, 0 }, { 0, 1, 0 }, axes.right, axes.up);
	CHECK(flat.x == doctest::Approx(9.5f));
	CHECK(flat.y == doctest::Approx(20.0f));
}

// SOURCE: notes R21-FX-quads C2-C3 and checker correction 1: the clip lookup crops the quad on its two axes.
TEST_CASE("prepare: clip scale crops the quad positions with the lookup crop") {
	const EmitterAtlas atlas = make_atlas();
	FxWorld w;
	EmitterDef e = burst("clip", 1);
	e.params.particle_lifetime = 1.0f;
	e.clip_lookup.assign(kFxClipLookupInts, 0);
	for (size_t s = 0; s < kFxClipSamples; ++s) {
		e.clip_lookup[s * 4 + 0] = 32511;
		e.clip_lookup[s * 4 + 1] = 31743;
		e.clip_lookup[s * 4 + 2] = 32511;
		e.clip_lookup[s * 4 + 3] = 32255;
	}
	REQUIRE(w.start(fxt::effect_def("clip", { e }), at(0, 0, 5)).ok());
	fx_step_frame(w, 1.0f / 60.0f);
	REQUIRE(w.particles().size() == 1);
	RenderPrep prep;
	prep.prepare(w, view_along_z(), atlas);
	REQUIRE(prep.instances().size() == 1);
	const ParticleVertex &p = w.particles()[0];
	const FxInstance &in = prep.instances()[0];
	const float c0 = 32511.0f / 32768.0f, c1 = 31743.0f / 32768.0f;
	const float c2 = 32511.0f / 32768.0f, c3 = 32255.0f / 32768.0f;
	CHECK(in.transform[0] == doctest::Approx(p.size.x * std::cos(p.rotation) * 0.5f * (c2 + c3)));
	CHECK(in.transform[4] == doctest::Approx(p.size.x * std::sin(p.rotation) * 0.5f * (c2 + c3)));
	CHECK(in.transform[1] == doctest::Approx(-p.size.y * std::sin(p.rotation) * 0.5f * (c0 + c1)));
	CHECK(in.transform[5] == doctest::Approx(p.size.y * std::cos(p.rotation) * 0.5f * (c0 + c1)));
	const FxViewAxes a0 = fx_view_axes(view_along_z().camera_forward);
	const float shift_view_x = 0.25f * (c3 - c2) * p.size.x * std::cos(p.rotation) +
			0.25f * (c0 - c1) * (-p.size.y * std::sin(p.rotation));
	const float shift_view_y = 0.25f * (c3 - c2) * p.size.x * std::sin(p.rotation) +
			0.25f * (c0 - c1) * (p.size.y * std::cos(p.rotation));
	CHECK(in.transform[3] == doctest::Approx(p.position.x + a0.right.x * shift_view_x + a0.up.x * shift_view_y));
	CHECK(in.transform[7] == doctest::Approx(p.position.y + a0.right.y * shift_view_x + a0.up.y * shift_view_y));
	CHECK(in.transform[11] == doctest::Approx(p.position.z + a0.right.z * shift_view_x + a0.up.z * shift_view_y));
	const FxClipUvBounds raw = fx_clip_uv_bounds({ 0.25f, 0.5f }, { 0.25f, 0.25f }, 8, 4, 0, Vec4{ c0, c1, c2, c3 });
	const FxClipUvBounds qb = fx_quantise_uv_bounds(raw);
	REQUIRE(prep.particle_uvs().size() == 1);
	CHECK(prep.particle_uvs()[0].base[0] == doctest::Approx(qb.u0));
	CHECK(prep.particle_uvs()[0].base[1] == doctest::Approx(qb.u1));
	CHECK(prep.particle_uvs()[0].base[2] == doctest::Approx(qb.v0));
	CHECK(prep.particle_uvs()[0].base[3] == doctest::Approx(qb.v1));
}

namespace {

std::vector<int16_t> smoke_lookup() {
	std::vector<int16_t> table(kFxClipLookupInts, 0);
	for (size_t s = 0; s < kFxClipSamples; ++s) {
		const int16_t values[4] = { 32511, s == 32 ? int16_t(31487) : int16_t(31743), 32511, 32255 };
		for (size_t k = 0; k < 4; ++k) {
			table[s * 4 + k] = s == 0 ? int16_t(32767) : values[k];
		}
	}
	return table;
}

}

// SOURCE: notes R21-FX-quads test vectors TV1-TV4 and checker items 1-2, 6, 11-12.
TEST_CASE("clip scale: TV1-TV4 interpolation, bounds, clamp, quantisation and crop corners") {
	const std::vector<int16_t> smoke = smoke_lookup();
	const Vec4 c1 = fx_clip_scale_at(smoke, 0.5f);
	CHECK(c1.x == doctest::Approx(32511.0f / 32768.0f));
	CHECK(c1.y == doctest::Approx(31743.0f / 32768.0f));
	CHECK(c1.z == doctest::Approx(32511.0f / 32768.0f));
	CHECK(c1.w == doctest::Approx(32255.0f / 32768.0f));
	const FxClipUvBounds b1 = fx_clip_uv_bounds({ 0, 0 }, { 1, 1 }, 1, 1, 0, c1);
	CHECK(b1.u0 == doctest::Approx(0.003921f).epsilon(1e-4));
	CHECK(b1.u1 == doctest::Approx(0.992172f).epsilon(1e-4));
	CHECK(b1.v0 == doctest::Approx(0.003921f).epsilon(1e-4));
	CHECK(b1.v1 == doctest::Approx(0.984360f).epsilon(1e-4));

	const Vec4 c2 = fx_clip_scale_at(smoke, 0.999f);
	CHECK(c2.x == doctest::Approx(0.992157f).epsilon(1e-4));
	CHECK(c2.y == doctest::Approx(0.961157f).epsilon(1e-4));
	CHECK(c2.z == doctest::Approx(0.992157f).epsilon(1e-4));
	CHECK(c2.w == doctest::Approx(0.984344f).epsilon(1e-4));
	const FxClipUvBounds b2 = fx_clip_uv_bounds({ 0, 0 }, { 1, 1 }, 1, 1, 0, c2);
	CHECK(b2.u0 == doctest::Approx(0.003921f).epsilon(1e-4));
	CHECK(b2.u1 == doctest::Approx(0.992172f).epsilon(1e-4));
	CHECK(b2.v1 == doctest::Approx(0.980579f).epsilon(1e-4));
	CHECK(fx_clip_scale_at(smoke, 2.0f) == c2);
	CHECK(fx_clip_scale_at(smoke, -1.0f).x == doctest::Approx(32767.0f / 32768.0f));
	CHECK((1.0f - 31487.0f / 32768.0f) * 0.5f == doctest::Approx(0.0195465f).epsilon(1e-3));

	const Vec4 c3 = fx_clip_scale_at(smoke, 0.0f);
	CHECK(c3.x == doctest::Approx(32767.0f / 32768.0f));
	const FxClipUvBounds b3 = fx_clip_uv_bounds({ 0, 0 }, { 1, 1 }, 1, 1, 0, c3);
	CHECK(b3.u0 == doctest::Approx(1.5259e-5f).epsilon(1e-3));
	CHECK(b3.u1 == doctest::Approx(0.9999847f).epsilon(1e-5));
	const Vec4 absent = fx_clip_scale_at(std::span<const int16_t>{}, 0.5f);
	CHECK(absent == Vec4{ 1, 1, 1, 1 });
	const FxClipUvBounds whole = fx_clip_uv_bounds({ 0, 0 }, { 1, 1 }, 1, 1, 0, absent);
	CHECK(whole.u0 == 0.0f);
	CHECK(whole.u1 == 1.0f);
	CHECK(whole.v0 == 0.0f);
	CHECK(whole.v1 == 1.0f);

	std::vector<int16_t> paper(kFxClipLookupInts, 0);
	for (size_t s = 0; s < kFxClipSamples; ++s) {
		paper[s * 4 + 0] = 27775;
		paper[s * 4 + 1] = 27775;
		paper[s * 4 + 2] = 32255;
		paper[s * 4 + 3] = 32255;
	}
	const Vec4 cp = fx_clip_scale_at(paper, 1.0f / 32.0f);
	const FxClipUvBounds bp = fx_clip_uv_bounds({ 0, 0 }, { 1, 1 }, 1, 1, 0, cp);
	CHECK(bp.u0 == doctest::Approx(0.007828f).epsilon(1e-4));
	CHECK(bp.u1 == doctest::Approx(0.992172f).epsilon(1e-4));
	CHECK(bp.v0 == doctest::Approx(0.076187f).epsilon(1e-4));
	CHECK(bp.v1 == doctest::Approx(0.923813f).epsilon(1e-4));

	CHECK(fx_pack_snorm16(0.5f) == 0);
	CHECK(fx_pack_snorm16(0.0f) == -32767);
	CHECK(fx_pack_snorm16(1.0f) == 32767);
	CHECK(fx_pack_snorm16(-2.0f) == -32768);
	CHECK(fx_pack_snorm16(2.0f) == 32767);
	CHECK(fx_unpack_snorm16(32767) == 1.0f);
	CHECK(fx_unpack_snorm16(-32767) == -1.0f);
	CHECK(fx_snorm16_to_uv(fx_pack_snorm16(0.25f)) == doctest::Approx(0.25f).epsilon(1e-4));

	const Vec4 cs{ 0.8f, 0.6f, 0.9f, 0.7f };
	const Vec2 half{ 2, 3 }, pivot{ 0.5f, -0.25f };
	const Vec2 k0 = fx_clip_corner_offset(cs, half, pivot, 0);
	const Vec2 k1 = fx_clip_corner_offset(cs, half, pivot, 1);
	const Vec2 k2 = fx_clip_corner_offset(cs, half, pivot, 2);
	const Vec2 k3 = fx_clip_corner_offset(cs, half, pivot, 3);
	CHECK(k0.x == doctest::Approx(-2.8f));
	CHECK(k0.y == doctest::Approx(3.15f));
	CHECK(k1.x == doctest::Approx(0.4f));
	CHECK(k1.y == doctest::Approx(3.15f));
	CHECK(k2.x == doctest::Approx(0.4f));
	CHECK(k2.y == doctest::Approx(-1.05f));
	CHECK(k3.x == doctest::Approx(-2.8f));
	CHECK(k3.y == doctest::Approx(-1.05f));
	const FxClipUvBounds bc = fx_clip_uv_bounds({ 0, 0 }, { 1, 1 }, 1, 1, 0, cs);
	CHECK(bc.u0 == doctest::Approx(0.05f));
	CHECK(bc.u1 == doctest::Approx(0.85f));
	CHECK(bc.v0 == doctest::Approx(0.1f));
	CHECK(bc.v1 == doctest::Approx(0.8f));
}

// SOURCE: notes R21-FX-quads checker correction 1: the crop corners lie at ((a-pu)su, (q-pv)sv) on the
// particle's quad axes; Saq/Daq axes are view-space vectors and Waq's are world-space columns.
TEST_CASE("prepare: clip crop corners stay on the particle quad axes under a rotated camera") {
	const EmitterAtlas atlas = make_atlas();
	FxView view;
	view.camera_position = Vec3{ 2.0f, -3.0f, 4.0f };
	view.camera_forward = Vec3{ 0.7f, 0.3f, 1.0f };
	const FxViewAxes axes = fx_view_axes(view.camera_forward);
	const int16_t raw_sample[4] = { 22527, 30719, 25599, 31743 };
	const Vec4 crop{ 22527.0f / 32768.0f, 30719.0f / 32768.0f, 25599.0f / 32768.0f, 31743.0f / 32768.0f };
	const Vec2 pivot{ 0.25f, -0.35f };
	const auto dot = [](const Vec3 &p_a, const Vec3 &p_b) { return p_a.x * p_b.x + p_a.y * p_b.y + p_a.z * p_b.z; };
	const auto add = [](const Vec3 &p_a, const Vec3 &p_b) { return Vec3{ p_a.x + p_b.x, p_a.y + p_b.y, p_a.z + p_b.z }; };
	const auto scale = [](const Vec3 &p_a, float p_s) { return Vec3{ p_a.x * p_s, p_a.y * p_s, p_a.z * p_s }; };
	for (const EmittableType type : { EmittableType::ScreenAlignedQuad, EmittableType::DirectionAlignedQuad, EmittableType::WorldAlignedQuad }) {
		FxWorld w;
		EmitterDef e = burst("rotclip", 1, type);
		e.params.particle_lifetime = 1.0f;
		e.params.size = 2.0f;
		e.params.rotation = 0.2f;
		e.params.speed = 2.0f;
		e.params.size_pivot = pivot;
		const size_t size_slot = size_t(ProcessorType::SpawnSize), rot_slot = size_t(ProcessorType::SpawnRotation);
		e.slots[size_slot].present = true;
		e.slots[size_slot].default_values = Vec4{ 3.0f, 2.0f, 1.0f, 1.0f };
		e.slots[rot_slot].present = true;
		e.slots[rot_slot].default_values = Vec4{ 1.0f, 1.0f, 1.0f, 1.0f };
		for (const ProcessorType t : { ProcessorType::SpawnDirection, ProcessorType::SpawnSpeed }) {
			e.slots[size_t(t)].present = true;
			e.slots[size_t(t)].default_values = t == ProcessorType::SpawnDirection ? Vec4{ 0.3f, 0.5f, 0.8f, 0.0f }
																				  : Vec4{ 1.0f, 1.0f, 1.0f, 1.0f };
		}
		e.clip_lookup.assign(kFxClipLookupInts, 0);
		for (size_t s = 0; s < kFxClipSamples; ++s) {
			for (size_t k = 0; k < 4; ++k) {
				e.clip_lookup[s * 4 + k] = raw_sample[k];
			}
		}
		REQUIRE(w.start(fxt::effect_def("rotclip", { e }), at(3, -1, 5)).ok());
		fx_step_frame(w, 1.0f / 60.0f);
		REQUIRE(w.particles().size() == 1);
		RenderPrep prep;
		prep.prepare(w, view, atlas);
		REQUIRE(prep.instances().size() == 1);
		const ParticleVertex &p = w.particles()[0];
		const FxInstance &in = prep.instances()[0];
		Vec3 axis0{}, axis1{};
		if (type == EmittableType::ScreenAlignedQuad) {
			axis0 = add(scale(axes.right, std::cos(p.rotation)), scale(axes.up, std::sin(p.rotation)));
			axis1 = add(scale(axes.right, -std::sin(p.rotation)), scale(axes.up, std::cos(p.rotation)));
		} else if (type == EmittableType::DirectionAlignedQuad) {
			const float len = std::sqrt(dot(p.axis, p.axis));
			const Vec3 da = len > 1e-20f ? scale(p.axis, 1.0f / len) : Vec3{ 0, 1, 0 };
			const float dx = dot(da, axes.right), dy = dot(da, axes.up);
			const float l2 = std::sqrt(dx * dx + dy * dy);
			const float ux = l2 > 1e-5f ? dx / l2 : 0.0f, uy = l2 > 1e-5f ? dy / l2 : 1.0f;
			axis0 = add(scale(axes.right, uy), scale(axes.up, -ux));
			axis1 = add(scale(axes.right, ux), scale(axes.up, uy));
		} else {
			const Vec3 bx{ 1, 0, 0 }, by{ 0, 0, -1 };
			axis0 = add(scale(bx, std::cos(p.rotation)), scale(by, std::sin(p.rotation)));
			axis1 = add(scale(bx, -std::sin(p.rotation)), scale(by, std::cos(p.rotation)));
		}
		const float su = p.size.x * 0.5f, sv = p.size.y * 0.5f;
		const Vec3 origin{ in.transform[3], in.transform[7], in.transform[11] };
		for (uint32_t corner = 0; corner < 4; ++corner) {
			const float vx = (corner == 1 || corner == 2) ? 0.5f : -0.5f;
			const float vy = (corner == 0 || corner == 1) ? 0.5f : -0.5f;
			const float a = vx > 0.0f ? crop.w : -crop.z;
			const float q = vy > 0.0f ? crop.x : -crop.y;
			const Vec3 expected = add(add(p.position, scale(axis0, (a - pivot.x) * su)), scale(axis1, (q - pivot.y) * sv));
			Vec3 actual{};
			if (type == EmittableType::ScreenAlignedQuad) {
				const float vx_shift = in.transform[0] * vx + in.transform[1] * vy;
				const float vy_shift = in.transform[4] * vx + in.transform[5] * vy;
				actual = add(origin, add(scale(axes.right, vx_shift), scale(axes.up, vy_shift)));
			} else if (type == EmittableType::DirectionAlignedQuad) {
				const Vec3 az{ in.transform[2], in.transform[6], in.transform[10] };
				const float dx = dot(az, axes.right), dy = dot(az, axes.up);
				const float l2 = std::sqrt(dx * dx + dy * dy);
				const float defx = l2 > 1e-5f ? dx / l2 : 0.0f, defy = l2 > 1e-5f ? dy / l2 : 1.0f;
				const float nx = defy, ny = -defx;
				const float cx = nx * (vx * in.transform[0]) + defx * (vy * in.transform[5]);
				const float cy = ny * (vx * in.transform[0]) + defy * (vy * in.transform[5]);
				actual = add(origin, add(scale(axes.right, cx), scale(axes.up, cy)));
			} else {
				const Vec3 col0{ in.transform[0], in.transform[4], in.transform[8] };
				const Vec3 col1{ in.transform[1], in.transform[5], in.transform[9] };
				actual = add(origin, add(scale(col0, vx), scale(col1, vy)));
			}
			CHECK(actual.x == doctest::Approx(expected.x).epsilon(1e-4));
			CHECK(actual.y == doctest::Approx(expected.y).epsilon(1e-4));
			CHECK(actual.z == doctest::Approx(expected.z).epsilon(1e-4));
		}
	}
}

// SOURCE: notes R21-FX-quads checker correction 2: v2.xy is texture 1 at frame f, v2.zw at f + 1,
// and the second texture rect is a separate short4.
TEST_CASE("clip stream: texture1 and texture2 rects pack frame f and f + 1 as SNORM16") {
	const FxClipUvRect t1{ { 0, 0 }, { 1, 1 } };
	const FxClipUvRect t2{ { 0.25f, 0.5f }, { 0.25f, 0.25f } };
	const Vec4 one{ 1, 1, 1, 1 };
	const FxClipVertexStream s0 = fx_clip_vertex_stream(t1, t2, 8, 4, 0, one, 0);
	CHECK(s0.texture1[0] == fx_pack_snorm16(0.0f));
	CHECK(s0.texture1[1] == fx_pack_snorm16(0.0f));
	CHECK(s0.texture1[2] == fx_pack_snorm16(0.25f));
	CHECK(s0.texture1[3] == fx_pack_snorm16(0.0f));
	CHECK(s0.texture2[0] == fx_pack_snorm16(0.25f));
	CHECK(s0.texture2[1] == fx_pack_snorm16(0.5f));
	CHECK(s0.texture2[2] == fx_pack_snorm16(0.3125f));
	CHECK(s0.texture2[3] == fx_pack_snorm16(0.5f));
	const FxClipVertexStream s2 = fx_clip_vertex_stream(t1, t2, 8, 4, 0, one, 2);
	CHECK(s2.texture1[0] == fx_pack_snorm16(0.25f));
	CHECK(s2.texture1[1] == fx_pack_snorm16(0.5f));
	CHECK(s2.texture1[2] == fx_pack_snorm16(0.5f));
	CHECK(s2.texture1[3] == fx_pack_snorm16(0.5f));
	const FxClipVertexStream still = fx_clip_vertex_stream(t1, t2, 1, 1, 0, one, 0);
	CHECK(still.texture1[0] == still.texture1[2]);
	CHECK(still.texture1[1] == still.texture1[3]);
	CHECK(still.texture2[0] == still.texture2[2]);
	CHECK(still.texture2[1] == still.texture2[3]);
}

// SOURCE: notes R21-FX-quads C12, checker item 29 and TV8; notes R17-FX-quads Q3 and TV9.
TEST_CASE("z occlusion: participation gates and TV9 pixel keep value") {
	EmitterTemplateDef t;
	CHECK_FALSE(fx_z_occlusion_participates(t, true));
	t.z_occlusion_lookup = { 0.1f };
	CHECK(fx_z_occlusion_participates(t, true));
	CHECK_FALSE(fx_z_occlusion_participates(t, false));
	t.flags = kEmitterEmissive;
	CHECK_FALSE(fx_z_occlusion_participates(t, true));
	t.flags = kEmitterOpaque;
	CHECK_FALSE(fx_z_occlusion_participates(t, true));
	t.flags = 0;
	t.z_occlusion_lookup.clear();
	CHECK_FALSE(fx_z_occlusion_participates(t, true));

	const float kept = fx_z_occlusion_pixel(0.95f, 0.2f, 0.9f, 1.0f, 1.0f, 1.0f);
	CHECK(kept == doctest::Approx(1.0f));
	CHECK(kept >= kFxZOcclusionKeepThreshold);
	const float dropped = fx_z_occlusion_pixel(0.95f, 0.2f, 0.9f, 1.0f, 0.95f, 1.0f);
	CHECK(dropped == doctest::Approx(0.95f));
	CHECK(dropped < kFxZOcclusionKeepThreshold);
	CHECK(fx_z_occlusion_pixel(0.55f, 0.2f, 0.9f, 2.0f, 1.0f, 1.0f) == doctest::Approx(0.25f));
	CHECK(fx_z_occlusion_pixel(0.2005f, 0.2f, 0.2000001f, 1.0f, 1.0f, 1.0f) == doctest::Approx(0.5f));
	CHECK(fx_z_occlusion_pixel(0.95f, 0.2f, 0.9f, 1.0f, 1.0f, 0.5f) == doctest::Approx(0.5f));
}
}
