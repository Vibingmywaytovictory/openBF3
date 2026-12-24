#pragma once

#include <array>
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
	// WHY: set only where the texture paints teeth at a pitch no real rail has; the rail is then cut at 10 mm.
	double painted_groove_mm = 0;
	std::vector<double> painted_mm;
	std::array<double, 2> reach_mm{};
	// WHY: a pistol slide's serrations lean; a groove at centre z runs through z + lean * height.
	double lean = 0;
};

struct PlainRail {
	std::string_view mesh;
	std::string_view bone;
	RailSide side = RailSide::Up;
	double centre_mm = 0;
	double face_mm = 0;
	double flat_mm = 0;
	double half_mm = 0;
	double brow_mm = 0;
	double clear_mm = 0;
	std::vector<std::array<double, 2>> foot_mm;
	std::array<double, 2> reach_mm{};
	double groove_mm = 0;
	std::vector<double> centres_mm;
	double painted_groove_mm = 0;
	std::vector<double> painted_mm;
};

std::span<const WeaponRail> weapon_rails();
std::span<const PlainRail> plain_rails();

}
