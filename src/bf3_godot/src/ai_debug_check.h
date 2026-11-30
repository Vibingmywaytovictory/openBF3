#pragma once

#include "bf3/sim/sim_types.h"

#include <godot_cpp/classes/global_constants.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace bf3::godot_side {

class AiDebugView;
class Bf3LevelSession;

struct AiDebugCheckInputs {
	std::function<bool(const std::string &)> shot;
	std::function<void(godot::Key, bool)> key;
	AiDebugView *view = nullptr;
};

class AiDebugCheck {
public:
	explicit AiDebugCheck(std::string p_shots);
	bool step(Bf3LevelSession &r_session, const AiDebugCheckInputs &p_in, double p_delta);
	int exit_code() const { return failures_ == 0 && rows_ > 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t { Wait, Focus, Drive, Later, Mesh, Hidden, Done };

	void row(const std::string &p_name, bool p_pass, const std::string &p_detail);
	bool follow(Bf3LevelSession &r_session, const AiDebugView &p_view);
	std::string shot(const AiDebugCheckInputs &p_in, const char *p_name);
	void next(Phase p_phase);

	std::string shots_;
	Phase phase_ = Phase::Wait;
	double t_ = 0.0;
	double in_phase_ = 0.0;
	int vehicle_ = -1;
	sim::Vec3 at_{};
	float heading_ = 0.0f;
	size_t drive_pixels_ = 0;
	uint32_t rows_ = 0;
	uint32_t failures_ = 0;
};

}
