#pragma once

#include <span>
#include <string_view>
#include <vector>

namespace bf3::render::detail {

enum class RailSide { Up, Down, Left, Right };

struct WeaponRail {
	std::string_view mesh;
	std::string_view bone;
	RailSide side = RailSide::Up;
	double low_mm = 0;
	double high_mm = 0;
	double floor_low_mm = 0;
	double floor_high_mm = 0;
	double face_mm = 0;
	double depth_mm = 0;
	double groove_mm = 0;
	std::vector<double> centres_mm;
};

std::span<const WeaponRail> weapon_rails();

}
