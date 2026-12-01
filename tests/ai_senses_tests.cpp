#include <doctest/doctest.h>

#include "ai_knowledge_fakes.h"
#include "bf3/ai/bot/bot_sub_objects.h"

using namespace bf3;
using namespace bf3::ai;
using bf3::ai::test::FakeObject;
using bf3::ai::test::Knowledge;

TEST_SUITE("ai-senses") {
	TEST_CASE("FireCorrectionData: a new target arms the correction, clears the correction vector and names the "
			  "target's object") {
		Knowledge k;
		FakeObject target;
		const uint32_t handle = k.soldier(target, 2);
		FireCorrectionData data;
		data.correction = { 1.0f, 2.0f, 3.0f };
		data.needs_correction = false;
		data.target_new = false;
		data.new_target(handle, k.information);
		CHECK(data.needs_correction);
		CHECK(data.target_new);
		CHECK(data.correction_shot_out);
		CHECK(data.miss_time == -1.0);
		CHECK(data.correction.x == 0.0f);
		CHECK(data.shot_target == &target);
		data.new_target(kNoHandle, k.information);
		CHECK(data.shot_target == nullptr);
	}
}
