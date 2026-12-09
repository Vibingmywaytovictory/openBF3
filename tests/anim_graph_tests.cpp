#include <doctest/doctest.h>

#include "bf3/anim/ant_blend.h"
#include "bf3/anim/ant_flow.h"
#include "bf3/anim/ant_graph.h"
#include "bf3/anim/clip_asset.h"
#include "bf3/anim/crowd_clips.h"
#include "bf3/anim/move_group.h"
#include "bf3/core/ant/ant_install_source.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace bf3::anim;

namespace {

constexpr float kUpdateTicks = 2.0f;
constexpr uint32_t kM16AntRef = 357063601u;
// SOURCE: notes R16-AN-death Data fields: DeathPoseNode's BezierBlendAsset Samples.
constexpr std::array<float, kAntBlendSamples> kDeathPoseSamples = { 0.0f, 0.00346f, 0.01476f, 0.03442f, 0.06438f,
	0.10513f, 0.15978f, 0.22742f, 0.30765f, 0.39925f, 0.5f, 0.60075f, 0.69235f, 0.77258f, 0.84022f, 0.89487f, 0.93562f,
	0.96558f, 0.98525f, 0.99654f };

struct GraphData {
	bool ok = false;
	std::string why;
	bf3::core::InstallReader reader;
	std::shared_ptr<bf3::core::Install> install;
	std::unique_ptr<bf3::core::ant::AntInstallSource> source;
	std::unique_ptr<bf3::core::ant::AntLibrary> library;
};

GraphData *graph_data() {
	static GraphData *data = [] {
		auto *d = new GraphData();
		if (!d->reader.locate({})) {
			d->why = d->reader.describe();
			return d;
		}
		auto install = bf3::core::Install::open(d->reader);
		REQUIRE_MESSAGE(install.ok(), (install.ok() ? "" : install.error().message));
		d->install = *install;
		auto source = bf3::core::ant::AntInstallSource::open(d->install);
		REQUIRE_MESSAGE(source.ok(), (source.ok() ? "" : source.error().message));
		d->source = std::move(*source);
		auto lib = load_ant_library(*d->source);
		REQUIRE_MESSAGE(lib.ok(), (lib.ok() ? "" : lib.error().message));
		d->library = std::move(*lib);
		d->ok = true;
		return d;
	}();
	return data;
}

GraphData *graph_or_skip() {
	GraphData *d = graph_data();
	if (!d->ok) {
		bf3::test::skip_install_case(d->why.c_str());
		return nullptr;
	}
	return d;
}

AntBlendDef blend(AntBlendKind p_kind, float p_ticks) {
	AntBlendDef b;
	b.kind = p_kind;
	b.ticks = p_ticks;
	return b;
}

AntFlowDef read_flow(const GraphData &p_d, const char *p_name, AntSignals &r_signals) {
	bf3::core::Result<AntFlowDef> flow = read_ant_flow(*p_d.library, p_name, r_signals);
	REQUIRE_MESSAGE(flow.ok(), (flow.ok() ? "" : flow.error().message));
	return std::move(*flow);
}

std::string unread_signals_off(const AntSignals &p_signals, AntSignalValues &r_values) {
	std::string names;
	for (uint32_t i = 0; i < p_signals.size(); ++i) {
		const AntSignalDef &s = p_signals.def(i);
		if (s.kind == AntSignalKind::Other || (s.kind == AntSignalKind::Expression && s.baked_index != 72)) {
			r_values.set(s.name, 0.0f);
			names += (names.empty() ? "" : ", ") + s.name;
		}
	}
	return names;
}

void step(AntFlowRunner &r_runner, const AntSignalValues &p_values) {
	const bf3::core::Status s = r_runner.update(kUpdateTicks, p_values);
	REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
}

}

TEST_SUITE("anim-graph-unit") {
	TEST_CASE("ant blends: AccelBlend and BlendCurve type 3 are linear and release the old subtree one update late "
			  "(notes R16-AN-eval TV1, TV3)") {
		for (const AntBlendKind kind : { AntBlendKind::Accel, AntBlendKind::Curve, AntBlendKind::TimeScale }) {
			AntBlendClock c;
			c.def = blend(kind, 15.0f);
			for (int n = 1; n <= 8; ++n) {
				CAPTURE(n);
				c.advance(kUpdateTicks);
				CHECK(c.weight == doctest::Approx(std::min(2.0f * float(n) / 15.0f, 1.0f)).epsilon(1e-6));
				if (kind != AntBlendKind::Curve) {
					CHECK_FALSE(c.done);
				}
			}
			c.advance(kUpdateTicks);
			CHECK(c.done);
		}
		AntBlendClock instant;
		instant.def = blend(AntBlendKind::Accel, 0.0f);
		CHECK(instant.advance(kUpdateTicks) == 1.0f);
		CHECK(instant.done);
	}

	TEST_CASE("ant blends: BezierBlend reads its 20 samples after the advance (notes R16-AN-eval TV2)") {
		AntBlendClock c;
		c.def = blend(AntBlendKind::Bezier, 10.0f);
		std::copy(kDeathPoseSamples.begin(), kDeathPoseSamples.end(), c.def.samples.begin());
		c.def.samples[kAntBlendSamples] = 1.0f;
		const float want[] = { 0.06438f, 0.30765f, 0.69235f, 0.93562f, 1.0f };
		for (const float w : want) {
			CHECK(c.advance(kUpdateTicks) == doctest::Approx(w).epsilon(1e-6));
		}
	}

	TEST_CASE("ant blends: BlendCurve type 0 is the cosine table (notes R16-AN-eval TV3)") {
		AntBlendDef b = blend(AntBlendKind::Curve, 20.0f);
		b.curve_type = 0;
		CHECK(ant_blend_weight(b, 10.0f) == doctest::Approx(1.0f - std::cos(3.14159265f / 4.0f)).epsilon(1e-6));
		b.curve_type = 1;
		CHECK(ant_blend_weight(b, 10.0f) == doctest::Approx(0.5f));
		CHECK(ant_blend_weight(b, 20.0f) == 1.0f);
	}

	TEST_CASE("ant clip clock: frame = FPSScale x time, clamped at NumTicks (notes R16-AN-eval TV5)") {
		AntClipClock c;
		c.num_ticks = 140.0f;
		c.fps_scale = 0.5f;
		for (int n = 0; n < 3; ++n) {
			c.advance(kUpdateTicks);
		}
		CHECK(c.time == 6.0f);
		CHECK(c.frame() == 3.0f);
		CHECK(c.previous_frame() == 2.0f);
		for (int n = 3; n < 75; ++n) {
			c.advance(kUpdateTicks);
		}
		CHECK(c.time == 140.0f);
		CHECK(c.frame() == 70.0f);
		CHECK(c.previous_frame() == 70.0f);
	}

	TEST_CASE("linear signal chooser: the nearest threshold, ties to the earlier entry (notes R16-AN-eval TV4, "
			  "R16-AN-death TV5)") {
		const std::vector<float> back = { 0.0f, 0.14f, 0.25f, 0.37f, 0.5f, 0.64f, 0.79f, 1.0f };
		const auto pick = [&](const std::vector<float> &p_t, float p_v) {
			return linear_signal_entry(p_t.size(), p_v, [&](size_t p_i) { return p_t[p_i]; });
		};
		CHECK(pick(back, 0.60f) == 5);
		CHECK(pick(back, 1.0f) == 7);
		CHECK(pick(back, 0.9f) == 7);
		CHECK(pick(back, 1.0f / 16777216.0f) == 0);
		CHECK(pick({ 0.47f, 0.53f }, 0.5f) == 1);
		CHECK(pick({ 0.0f, 0.5f, 1.0f }, 0.25f) == 0);
		CHECK(pick({ 0.0f, 0.5f, 1.0f }, 0.3f) == 1);
	}
}

TEST_SUITE("anim-graph") {
	TEST_CASE("ant census: the MP soldier's four animatables and their graphs, and the M16A4's package") {
		GraphData *d = graph_or_skip();
		if (d == nullptr) {
			return;
		}
		const bf3::core::ant::AntPackage &stat = *d->library->static_package();
		CHECK(stat.object_count() == 62766);
		CHECK(stat.archive().layouts().size() == 261);
		std::map<std::string, uint32_t, std::less<>> types;
		for (size_t i = 0; i < stat.object_count(); ++i) {
			++types[std::string(stat.object(i).type_name())];
		}
		CHECK(types["ClipControllerAsset"] == 9003);
		CHECK(types["DctAnimationAsset"] == 228);
		CHECK(types["RawAnimationAsset"] == 86);
		CHECK(types["VbrAnimationAsset"] == 27);
		CHECK(types["AccelBlendAsset"] == 58);
		CHECK(types["BezierBlendAsset"] == 49);
		CHECK(types["LinearSignalChooserEntryAsset"] == 230);
		CHECK(types["StateFlowTransitionAsset"] == 2955);

		auto ebx = bf3::core::EbxLibrary::open(
				d->install, bf3::core::expand_superbundles(*d->install, "Win32/Levels/MP_Subway/MP_Subway"));
		REQUIRE_MESSAGE(ebx.ok(), (ebx.ok() ? "" : ebx.error().message));
		const bf3::core::EbxPartition *soldier = (*ebx)->partition_by_name("characters/soldiers/mpsoldier");
		REQUIRE(soldier != nullptr);
		const std::vector<bf3::core::EbxInstance> animatables = soldier->instances_of("AntAnimatableComponentData");
		REQUIRE(animatables.size() == 4);
		std::vector<std::string> roots, actors;
		for (const bf3::core::EbxInstance &a : animatables) {
			const std::optional<bf3::core::EbxValue> root = a.get_path("AnimationData.RootController.AssetId");
			const std::optional<bf3::core::EbxValue> actor = a.get_path("AnimationData.Animatable.Actor.AssetId");
			REQUIRE(root.has_value());
			REQUIRE(actor.has_value());
			bf3::core::Result<AntGraphCensus> census = ant_graph_census(*d->library, uint32_t(*root->as_i64()));
			REQUIRE_MESSAGE(census.ok(), (census.ok() ? "" : census.error().message));
			bf3::core::Result<bf3::core::ant::GdStruct> act = find_ant_ref(*d->library, uint32_t(*actor->as_i64()));
			REQUIRE_MESSAGE(act.ok(), (act.ok() ? "" : act.error().message));
			roots.push_back(census->root);
			actors.push_back(std::string(act->name()));
			CHECK(census->root_type == "StateFlowControllerAsset");
			CHECK(census->unresolved == 0);
			std::printf(
					"anim.graph: %s (%s): %u objects, %u state flows, %u clip controllers, %u transitions, %u foreign "
					"clip ids\n",
					census->root.c_str(), std::string(act->name()).c_str(), census->objects,
					unsigned(census->flows.size()), census->count("ClipControllerAsset"),
					census->count("StateFlowTransitionAsset"), census->foreign);
			if (census->root == "3pTopNodeStateFlow") {
				for (const char *flow : { "3P_LocoMotionStateFlow", "3P_MasterFireStateFlow", "3P_AimStateFlow",
							 "3P_LeanStateFlow", "3P_HitReactionStateFlow", "3P_JumpLandStateFlow",
							 "3P_AdditativeAnimation_StateFlow" }) {
					CAPTURE(flow);
					CHECK(std::find(census->flows.begin(), census->flows.end(), flow) != census->flows.end());
				}
				CHECK(census->count("StateFlowNodeControllerAsset") > 0);
			}
		}
		CHECK(roots ==
				std::vector<std::string>{ "1PTopNodeStateFlow", "3pTopNodeStateFlow", "3pTopNodeStateFlow_Server",
						"ParachuteStateFlow" });
		CHECK(actors == std::vector<std::string>{ "Character1p", "Character3p", "Character3p_Server", "Parachute" });

		const bf3::core::EbxPartition *m16 = (*ebx)->partition_by_name("weapons/m16a4/m16a4");
		REQUIRE(m16 != nullptr);
		const std::vector<bf3::core::EbxInstance> weapons = m16->instances_of("SoldierWeaponData");
		REQUIRE(weapons.size() == 1);
		const std::optional<bf3::core::EbxInstance> pkg_asset = (*ebx)->follow(weapons[0].data(), "AnimationData");
		REQUIRE(pkg_asset.has_value());
		CHECK(pkg_asset->get_path("ChunkSize")->as_u64() == std::optional<uint64_t>(179792));
		CHECK(pkg_asset->get_path("PackagingType")->enum_name() ==
				std::optional<std::string_view>("AntPackagingType_Chunk"));
		const std::string short_name = bf3::core::ant::package_short_name(
				std::string((*ebx)->name_of(pkg_asset->partition().guid()).value_or("")));
		CHECK(short_name == "m16a2");
		auto pkg = load_ant_package(*d->source, short_name);
		REQUIRE_MESSAGE(pkg.ok(), (pkg.ok() ? "" : pkg.error().message));
		CHECK((*pkg)->object_count() == 39);
		CHECK((*pkg)->archive().layouts().size() == 14);
		std::map<std::string, uint32_t, std::less<>> clips;
		for (size_t i = 0; i < (*pkg)->object_count(); ++i) {
			++clips[std::string((*pkg)->object(i).type_name())];
		}
		CHECK(clips["DctAnimationAsset"] == 24);
		CHECK(clips["FrameAnimationAsset"] == 10);
		CHECK(clips["RawAnimationAsset"] == 4);
		CHECK(clips["ChannelToDofAsset"] == 1);
		const bf3::core::ant::GdStruct reload = bf3::core::ant::AntLibrary::find_clip(**pkg, "ReloadClipFull Anim");
		REQUIRE(reload.valid());
		int64_t end_frame = 0, keys = 0, quats = 0, vec3s = 0;
		CHECK(reload.read_int("EndFrame", end_frame));
		CHECK(reload.read_int("NumKeys", keys));
		CHECK(reload.read_int("NumQuats", quats));
		CHECK(reload.read_int("NumVec3", vec3s));
		CHECK(end_frame == 70);
		CHECK(keys == 61);
		CHECK(quats == 96);
		CHECK(vec3s == 39);
	}

	TEST_CASE("ant flow: 3P standing idle to running, the 25-tick TimeScaleBlend's base progress per update from "
			  "phase 0.8 (notes R16-AN-vectors Table A)") {
		GraphData *d = graph_or_skip();
		if (d == nullptr) {
			return;
		}
		AntSignals signals;
		const AntFlowDef flow = read_flow(*d, "3P_LocoMotionStateFlow", signals);
		CHECK(flow.nodes.size() == 51);
		AntFlowRunner runner(flow, signals);
		AntSignalValues v;
		MESSAGE("set false, as no note reads them: " << unread_signals_off(signals, v));
		v.set("OutMovementSpeed_SIG", 0.0f);
		const bf3::core::Status started = runner.start(v);
		REQUIRE_MESSAGE(started.ok(), (started.ok() ? "" : started.error().message));
		for (int n = 0; n < 4; ++n) {
			step(runner, v);
		}
		REQUIRE(runner.current_node().name == "StandIdle_Node");
		v.set("OutMovementSpeed_SIG", 0.05f / kAntTicksPerSecond);
		step(runner, v);
		CHECK(runner.current_node().name == "StandIdle_Node");
		CHECK(runner.active().size() == 1);

		v.set("OutMovementSpeed_SIG", 4.0f / kAntTicksPerSecond);
		const float want[] = { 0.08f, 0.16f, 0.24f, 0.32f, 0.40f, 0.48f, 0.56f, 0.64f, 0.72f, 0.80f };
		for (int n = 0; n < 10; ++n) {
			CAPTURE(n);
			step(runner, v);
			REQUIRE(runner.current_node().name == "Run_Node");
			const AntTransitionDef *t = runner.last_transition();
			REQUIRE(t != nullptr);
			CHECK(t->name == "Transition IDLE to FWD");
			CHECK(t->blend.kind == AntBlendKind::TimeScale);
			CHECK(t->blend.ticks == 25.0f);
			CHECK(t->blend.weight_curves);
			CHECK(runner.current().start_phase == doctest::Approx(0.8f));
			CHECK(runner.weight("Run_Node") == doctest::Approx(want[n]).epsilon(1e-5));
			CHECK(runner.weight("StandIdle_Node") == doctest::Approx(1.0f - want[n]).epsilon(1e-5));
		}
	}

	TEST_CASE("ant flow: the 1P M16A4 reload with rounds left, its 10-tick blend-in and clip frame per update "
			  "(notes R16-AN-vectors Table B)") {
		GraphData *d = graph_or_skip();
		if (d == nullptr) {
			return;
		}
		ChooserIndices rifle;
		auto type = weapon_type_index(*d->library, kM16AntRef);
		REQUIRE_MESSAGE(type.ok(), (type.ok() ? "" : type.error().message));
		auto specific = weapon_choice_index(*d->library, kM16AntRef);
		REQUIRE_MESSAGE(specific.ok(), (specific.ok() ? "" : specific.error().message));
		rifle.weapon_type = *type;
		rifle.specific_weapon = int64_t(*specific);
		CHECK(rifle.specific_weapon == 41);
		AntSignals signals;
		const AntFlowDef flow = read_flow(*d, "1P_RifleHandlingStateFlow", signals);
		CHECK(flow.nodes.size() == 8);
		CHECK(flow.max_active == 5);
		const bf3::core::ant::AntLibrary &lib = *d->library;
		AntFlowRunner runner(flow, signals, [&](const AntNodeDef &p_node) {
			return route_ant_controller(lib, *lib.static_package(), p_node.subject, rifle);
		});
		AntSignalValues v;
		unread_signals_off(signals, v);
		const bf3::core::Status started = runner.start(v);
		REQUIRE_MESSAGE(started.ok(), (started.ok() ? "" : started.error().message));
		CHECK(runner.current_node().name == "ReloadNullNode");
		CHECK(runner.current_node().transparent);
		step(runner, v);
		CHECK(runner.current_node().name == "ReloadNullNode");

		v.set("Game.Weapon.Reload", 1.0f);
		v.set("Game.Weapon.BulletsLeftInGun", 1.0f);
		for (int n = 1; n <= 10; ++n) {
			CAPTURE(n);
			step(runner, v);
			REQUIRE(runner.current_node().name == "ReloadClipFullNode");
			const AntActiveNode &cur = runner.current();
			REQUIRE(cur.route.has_value());
			CHECK(cur.route->controller == "ReloadClipFull");
			CHECK(cur.route->num_ticks == 140);
			CHECK(cur.route->fps_scale == 0.5f);
			CHECK_FALSE(cur.clip.emits_trajectory_delta());
			CHECK(runner.weight("ReloadClipFullNode") ==
					doctest::Approx(std::min(0.2f * float(n), 1.0f)).epsilon(1e-5));
			CHECK(cur.clip.frame() == float(n));
			CHECK(runner.active().size() == (n <= 5 ? 2u : 1u));
		}
		const AntTransitionDef *t = runner.last_transition();
		REQUIRE(t != nullptr);
		CHECK(t->name == "Transition ReloadNullNode to ReloadClipFullNode");
		CHECK(t->blend.kind == AntBlendKind::TimeScale);
		CHECK(t->blend.ticks == 10.0f);
		auto pkg = load_ant_package(*d->source, "m16a2");
		REQUIRE_MESSAGE(pkg.ok(), (pkg.ok() ? "" : pkg.error().message));
		const bf3::core::ant::GdStruct clip = bf3::core::ant::AntLibrary::find_clip(**pkg, "ReloadClipFull Anim");
		REQUIRE(clip.valid());
		CHECK(runner.current().route->anim_index == clip.guid().index());
		std::vector<std::string> windows;
		for (const AntBranchTag &w : runner.current().route->branches) {
			windows.push_back(w.type + " " + std::to_string(int(w.time)) + "+" + std::to_string(int(w.length)));
		}
		CHECK(windows == std::vector<std::string>{ "1P_AttachmentAbruptBranch 98+42", "EndBranch_1P 132+8" });
	}

	TEST_CASE("ant flow: dying hands GameplayNode through the DeathNode conduit to a death node over 15 ticks, an "
			  "explosion at once, and the T-pose node in by the 10-tick Bezier (notes R16-AN-death TV11)") {
		GraphData *d = graph_or_skip();
		if (d == nullptr) {
			return;
		}
		AntSignals signals;
		const AntFlowDef flow = read_flow(*d, "3pTopNodeStateFlow", signals);
		for (const bool explosion : { false, true }) {
			CAPTURE(explosion);
			AntFlowRunner runner(flow, signals);
			AntSignalValues v;
			unread_signals_off(signals, v);
			const bf3::core::Status started = runner.start(v);
			REQUIRE_MESSAGE(started.ok(), (started.ok() ? "" : started.error().message));
			step(runner, v);
			REQUIRE(runner.current_node().name == "GameplayNode");
			v.set("Game.Character.IsDying", 1.0f);
			v.set("Game.Character.Death.Explosion", explosion ? 1.0f : 0.0f);
			const char *node = explosion ? "General_ExplosionDeathNode" : "General_StandDeathNode";
			for (int n = 1; n <= 9; ++n) {
				CAPTURE(n);
				step(runner, v);
				REQUIRE(runner.current_node().name == node);
				const float want = explosion ? 1.0f : std::min(2.0f * float(n) / 15.0f, 1.0f);
				CHECK(runner.weight(node) == doctest::Approx(want).epsilon(1e-5));
				CHECK(runner.weight("GameplayNode") == doctest::Approx(1.0f - want).epsilon(1e-5));
				CHECK(runner.weight("DeathNode") == 0.0f);
			}
			CHECK(runner.active().size() == 1);
			if (explosion) {
				continue;
			}
			v.set("Game.Character.RagdollFullyBlendedIn", 1.0f);
			const float want[] = { 0.06438f, 0.30765f, 0.69235f, 0.93562f, 1.0f };
			for (const float w : want) {
				step(runner, v);
				REQUIRE(runner.current_node().name == "DeathPoseNode");
				CHECK(runner.weight("DeathPoseNode") == doctest::Approx(w).epsilon(1e-5));
			}
			const AntTransitionDef *t = runner.last_transition();
			REQUIRE(t != nullptr);
			CHECK(t->blend.kind == AntBlendKind::Bezier);
			CHECK(t->blend.ticks == 10.0f);
			for (size_t i = 0; i < kAntBlendSamples; ++i) {
				CHECK(t->blend.samples[i] == doctest::Approx(kDeathPoseSamples[i]).epsilon(1e-4));
			}
		}
	}
}
