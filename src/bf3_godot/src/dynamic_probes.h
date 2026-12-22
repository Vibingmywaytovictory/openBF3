#pragma once

#include "bf3/render/character_light.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/probe_slots.h"

#include <godot_cpp/variant/rid.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace godot {
class Camera3D;
class Node;
}

namespace bf3::godot_side {

enum class ProbeOwner : uint8_t {
	Soldier,
	OwnSoldier,
	Vehicle,
	Wreck,
	Deployable,
	Emitter,
	Count,
};

struct DynamicProbeStats {
	uint32_t slots = 0;
	std::array<uint32_t, size_t(ProbeOwner::Count)> owners{};
	std::array<uint32_t, size_t(ProbeOwner::Count)> sampled{};
	uint32_t bound = 0;
	uint32_t pushed = 0;
	uint64_t pushed_total = 0;
	uint64_t sampled_total = 0;
	uint64_t first_drawn_total = 0;
	uint32_t flagged = 0;
	uint32_t zero_record_pushes = 0;
	uint32_t character_bound = 0;
	uint32_t no_probe_bound = 0;
	uint64_t no_probe_pushes = 0;
	render::ProbeSlotFrame frame;
	uint64_t frames = 0;
};

class DynamicProbes {
public:
	DynamicProbes() = default;
	DynamicProbes(const DynamicProbes &) = delete;
	DynamicProbes &operator=(const DynamicProbes &) = delete;

	void build(std::shared_ptr<const render::LevelScenePlan> p_plan, bool p_on);
	void clear();
	bool on() const { return on_; }

	render::ProbeSlotHandle allocate(const core::Vec3 &p_position, ProbeOwner p_owner);
	void release(render::ProbeSlotHandle p_slot);
	void set_position(render::ProbeSlotHandle p_slot, const core::Vec3 &p_position);
	void bind(render::ProbeSlotHandle p_slot, const godot::RID &p_instance, bool p_push_again = false);
	void bind_no_probe(const godot::RID &p_instance);
	void bind_tree(render::ProbeSlotHandle p_slot, const godot::Node &p_root,
			const godot::RID &p_exclude = godot::RID());
	void set_character_light(bool p_character_lighting_enable, const render::CharacterLighting &p_light);

	void update(const godot::Camera3D *p_camera);

	const render::ProbeSlots &slots() const { return slots_; }
	const DynamicProbeStats &stats() const { return stats_; }
	std::string describe() const;
	std::string describe_slot(render::ProbeSlotHandle p_slot, const char *p_owner) const;

private:
	void collect_tree(const godot::Node &p_root, std::vector<godot::RID> &r_instances, uint64_t p_exclude_id) const;

	struct Binding {
		render::ProbeSlotHandle slot = render::kNoProbeSlot;
		godot::RID instance;
		uint64_t revision = UINT64_MAX;
		render::ProbeRows rows{};
		bool no_probe = false;
		bool character = false;
		bool first_person = false;
	};
	render::ProbeRows desired_rows(const Binding &p_binding, const render::ProbeRows &p_slot_rows) const;

	std::shared_ptr<const render::LevelScenePlan> plan_;
	render::ProbeSlots slots_;
	std::map<uint64_t, Binding> bound_;
	std::vector<ProbeOwner> owner_of_;
	DynamicProbeStats stats_;
	std::vector<float> pass_us_;
	std::vector<float> push_us_;
	bool character_enable_ = false;
	render::CharacterLighting lighting_{};
	bool character_frame_ = false;
	render::ProbeRows character_rows_{};
	core::Vec3 character_direction_{};
	core::Vec3 character_row0_{};
	core::Vec3 character_row2_{};
	uint32_t describe_char3p_ = 0;
	uint32_t describe_own1p_ = 0;
	uint32_t describe_noprobe_ = 0;
	bool describe_sample_ = false;
	render::ProbeRows describe_slot_{};
	render::ProbeRows describe_pushed_{};
	bool on_ = false;
};

}
