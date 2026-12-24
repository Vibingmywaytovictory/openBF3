#pragma once

#include <array>
#include <span>
#include <string_view>
#include <vector>

namespace bf3::render::detail {

enum class HoleShape { Ellipse, Rounded, Hexagon };

struct PaintedHole {
	std::string_view mesh;
	std::string_view bone;
	HoleShape shape = HoleShape::Ellipse;
	std::array<double, 3> centre_mm{};
	std::array<double, 3> outward{};
	std::array<double, 3> along{};
	double length_mm = 0;
	double width_mm = 0;
	double corner_mm = 0;
	double depth_mm = 0;
};

std::span<const PaintedHole> painted_holes();

}
