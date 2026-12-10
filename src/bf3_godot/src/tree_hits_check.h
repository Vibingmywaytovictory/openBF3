#pragma once

#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/sim/sim_types.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bf3::host {
class ClientSession;
struct PresentationFrame;
}

namespace bf3::godot_side {

class TreeHitsRun {
public:
	explicit TreeHitsRun(const std::string &p_spec);

	bool ok() const { return error_.empty(); }
	const std::string &error() const { return error_; }
	using ViewClock = std::function<std::optional<double>(std::string_view)>;

	void step(bf3::host::ClientSession *p_client, const bf3::host::PresentationFrame &p_frame,
			std::span<const bf3::core::gameplay::WeaponDef> p_defs,
			std::span<const bf3::core::gameplay::WeaponDef> p_vehicle_defs, double p_delta,
			const ViewClock &p_seconds_to_view);

private:
	struct Hit {
		bool shell = false;
		bf3::sim::Vec3 at{};
		std::string view;
	};

	std::vector<Hit> hits_;
	std::string error_;
	double waited_ = 0.0;
	size_t next_hit_ = 0;
	uint32_t next_id_ = 900;
	bool sent_ = false;
	double since_told_ = 0.0;
	uint32_t breaks_told_ = 0;
	uint64_t poses_told_ = 0;
};

}
