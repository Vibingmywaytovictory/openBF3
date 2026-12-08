#pragma once

#include "look_material.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace bf3::godot_side {

class Bf3ViewmodelProjectionCheck : public godot::Node3D {
	GDCLASS(Bf3ViewmodelProjectionCheck, godot::Node3D)

public:
	void _ready() override;
	void _process(double p_delta) override;

protected:
	static void _bind_methods();

private:
	struct Case {
		godot::Vector3 at;
		float occluder = 0.0f;
		bool look = false;
	};
	struct Seen {
		uint32_t pixels = 0;
		float x = 0.0f;
		float y = 0.0f;
	};
	Seen measure() const;
	void finish();

	LookShaders shaders_;
	godot::Camera3D *camera_ = nullptr;
	godot::MeshInstance3D *standard_ = nullptr;
	godot::MeshInstance3D *look_ = nullptr;
	godot::MeshInstance3D *occluder_ = nullptr;
	std::vector<Case> cases_;
	std::vector<Seen> seen_;
	size_t at_ = 0;
	uint32_t frame_ = 0;
	bool done_ = false;
};

}
