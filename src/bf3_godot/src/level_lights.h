#pragma once

#include "bf3/host/logic_effect_feed.h"
#include "bf3/sim/logic/conquest_data.h"

#include <optional>
#include <span>

#include "bf3/render/level_lights.h"
#include "bf3/render/view_cull.h"

#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace bf3::godot_side {

// INFERRED: the weapon lights' inverse-square falloff (Godot attenuation 2) for the level's lights.
// Settle: a note on BF3's point and spot light falloff.
inline constexpr float kLevelLightAttenuation = 2.0f;
// STAND-IN: the nearest lights within Forward+'s clustered budget less these 8, chosen again after the camera moves
// 0.5 m. Settle: a note on how BF3 culls level lights.
inline constexpr float kLevelLightReselectDistance = 0.5f;
inline constexpr size_t kLevelLightReserve = 8;

size_t level_light_budget(int64_t p_clustered_elements);

class LevelLights {
public:
	LevelLights() = default;
	~LevelLights();
	LevelLights(const LevelLights &) = delete;
	LevelLights &operator=(const LevelLights &) = delete;

	void build(const bf3::render::SceneLightPlan &p_plan, const godot::RID &p_scenario);
	void logic(const bf3::core::gameplay::LogicGraph &p_graph, const bf3::host::LogicEffectFeed &p_feed,
			std::span<const std::optional<bf3::sim::logic::PlacedLogicKey>> p_keys);
	void update(const godot::Vector3 &p_camera, const bf3::render::ViewCamera *p_view = nullptr);
	void set_shadow_settings(const bf3::render::WorldShadowSettings &p_settings);
	void free_all();

	std::string describe() const;

private:
	void apply_spot_shadows(const bf3::render::ViewCamera &p_view);
	struct Light {
		godot::RID light;
		godot::RID instance;
		bool shown = false;
		uint32_t node = 0xFFFFFFFFu;
	};

	const bf3::core::gameplay::LogicGraph *logic_graph_ = nullptr;
	uint64_t logic_generation_ = 0;
	uint64_t logic_cursor_ = 0;
	uint64_t logic_switches_ = 0;
	size_t showroom_ = 0;

	std::vector<bf3::render::SceneLight> plan_;
	std::vector<uint8_t> start_visible_;
	bf3::render::SceneLightStats stats_;
	std::vector<Light> lights_;
	std::vector<uint32_t> shown_;
	godot::Vector3 selected_at_;
	bool selected_ = false;
	size_t budget_ = 0;
	size_t points_ = 0, spots_ = 0, shadowed_ = 0;
	bf3::render::WorldShadowSettings shadow_settings_;
	std::vector<uint8_t> shadow_on_;
};

}
