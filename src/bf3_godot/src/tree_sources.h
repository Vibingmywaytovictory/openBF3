#pragma once

#include "bf3/render/tree_wind.h"

#include <cstdint>
#include <vector>

namespace bf3::host {
struct PresentationFrame;
}

namespace bf3::godot_side {

std::vector<bf3::render::TreeInfluence> tree_soldier_sources(
		const bf3::host::PresentationFrame *p_frame, uint64_t p_now_ns);

}
