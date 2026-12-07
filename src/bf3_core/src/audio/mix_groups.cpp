#include "bf3/core/audio/mix_groups.h"

#include "../gameplay/gameplay_read.h"

#include <cmath>

namespace bf3::core::audio {

namespace {

using gameplay::detail::number_or;

Error mix_error(std::string_view p_where, const std::string &p_what) {
	return make_error(std::string(p_where) + ": " + p_what);
}

int64_t integer_or(const EbxStruct &p_object, std::string_view p_field, int64_t p_fallback) {
	const std::optional<EbxValue> v = p_object.get(p_field);
	return v ? v->as_i64().value_or(p_fallback) : p_fallback;
}

}

std::optional<uint16_t> MixGroupSystem::index_of(const Guid &p_instance) const {
	for (const MixGroupDef &g : groups) {
		if (g.instance == p_instance) {
			return g.index;
		}
	}
	return std::nullopt;
}

std::optional<uint16_t> MixGroupSystem::index_named(std::string_view p_name) const {
	for (const MixGroupDef &g : groups) {
		if (g.name == p_name) {
			return g.index;
		}
	}
	return std::nullopt;
}

Result<MixGroupSystem> read_mix_group_system(const EbxResolver &p_db) {
	const EbxPartition *part = p_db.partition_by_name(kMixerSystemPartition);
	if (part == nullptr) {
		return mix_error(kMixerSystemPartition, "not in the database");
	}
	const EbxInstance primary = part->primary();
	if (!primary.is_a("MixerSystemAsset")) {
		return mix_error(kMixerSystemPartition, "primary instance is a " + std::string(primary.type_name()));
	}
	const std::vector<EbxInstance> groups = p_db.follow_all(primary.data(), "Groups");
	if (groups.size() >= kMaxMixGroups) {
		return mix_error(kMixerSystemPartition, std::to_string(groups.size()) + " mix groups");
	}
	MixGroupSystem out;
	std::vector<uint8_t> seen(kMaxMixGroups, 0);
	for (const EbxInstance &i : groups) {
		const EbxStruct s = i.data();
		const int64_t index = integer_or(s, "GroupIndex", -1);
		const int64_t parent = integer_or(s, "ParentGroupIndex", -1);
		if (index <= 0 || index >= int64_t(kMaxMixGroups) || parent < 0 || parent >= int64_t(kMaxMixGroups)) {
			return mix_error(kMixerSystemPartition,
					"a mix group has GroupIndex " + std::to_string(index) + " and ParentGroupIndex " +
							std::to_string(parent));
		}
		// SOURCE: notes R13-SS-states Checker Rule 4b (groups are processed in MixerSystemAsset.Groups order, and the
		// data lists every parent before its children).
		if (parent != 0 && !seen[size_t(parent)]) {
			return mix_error(kMixerSystemPartition, "mix group " + std::to_string(index) + " comes before its parent");
		}
		if (seen[size_t(index)]) {
			return mix_error(kMixerSystemPartition, "GroupIndex " + std::to_string(index) + " twice");
		}
		seen[size_t(index)] = 1;
		MixGroupDef d;
		d.name = std::string(s.get("Name") ? s.get("Name")->as_str().value_or("") : std::string_view());
		d.index = uint16_t(index);
		d.parent = uint16_t(parent);
		d.instance = i.guid();
		out.groups.push_back(std::move(d));
	}
	return out;
}

uint32_t mix_preset_key(std::string_view p_mixer) {
	uint32_t h = 2166136261u;
	for (const char c : p_mixer) {
		h = (h ^ uint8_t(c)) * 16777619u;
	}
	return h == 0 ? 1u : h;
}

// SOURCE: notes R13-SS-states Rule 4a (a mixer uses its graph's current preset, initialised to DefaultPreset; every
// retail state mixer has one preset) and Rule 4c (property 0 is Gain in dB, property 1 Pitch).
Result<MixPreset> read_mix_preset(const EbxResolver &p_db, std::string_view p_mixer, const MixGroupSystem &p_system) {
	const EbxPartition *part = p_db.partition_by_name(p_mixer);
	if (part == nullptr) {
		return mix_error(p_mixer, "not in the database");
	}
	const EbxInstance primary = part->primary();
	if (!primary.is_a("MixerAsset")) {
		return mix_error(p_mixer, "primary instance is a " + std::string(primary.type_name()));
	}
	const std::optional<EbxInstance> preset = p_db.follow(primary.data(), "DefaultPreset");
	if (!preset) {
		return mix_error(p_mixer, "no DefaultPreset");
	}
	MixPreset out;
	out.mixer = std::string(p_mixer);
	out.key = mix_preset_key(p_mixer);
	const std::optional<EbxValue> groups = preset->get("Groups");
	const OptionalEbxArray array = groups ? groups->as_array() : OptionalEbxArray();
	if (!array) {
		return out;
	}
	if (array->size() > kMaxPresetGroups) {
		return mix_error(p_mixer, std::to_string(array->size()) + " preset groups");
	}
	for (const EbxValue v : *array) {
		const std::optional<EbxStruct> s = v.as_struct();
		if (!s) {
			return mix_error(p_mixer, "a preset group is not a struct");
		}
		const std::optional<EbxInstance> group = p_db.follow(*s, "Group");
		const std::optional<uint16_t> index = group ? p_system.index_of(group->guid()) : std::nullopt;
		if (!index) {
			return mix_error(p_mixer, "a preset group names no mix group of " + std::string(kMixerSystemPartition));
		}
		const std::optional<EbxValue> state = s->get("State");
		out.group_states = out.group_states ||
				(state && state->enum_name().value_or("MixGroupState_Normal") != "MixGroupState_Normal");
		MixPresetGroup g;
		g.group = *index;
		g.attack_s = float(number_or(*s, "AttackTime", 0.0));
		g.release_s = float(number_or(*s, "ReleaseTime", 0.0));
		g.dominant = gameplay::detail::boolean(*s, "IsDominant").value_or(false);
		const std::optional<EbxValue> props = s->get("Properties");
		if (const OptionalEbxArray pa = props ? props->as_array() : OptionalEbxArray()) {
			for (const EbxValue pv : *pa) {
				const std::optional<EbxStruct> p = pv.as_struct();
				if (!p) {
					continue;
				}
				const int64_t property = integer_or(*p, "Property", -1);
				const float value = float(number_or(*p, "Value", 0.0));
				if (property == 0) {
					g.gain_db = value;
				} else if (property == 1) {
					g.pitch = value;
				}
			}
		}
		if (!std::isfinite(g.gain_db) || !(g.pitch > 0.0f) || !std::isfinite(g.pitch) || !(g.attack_s >= 0.0f) ||
				!(g.release_s >= 0.0f)) {
			return mix_error(p_mixer, "a preset group has a bad gain, pitch or time");
		}
		out.groups.push_back(g);
	}
	return out;
}

Result<uint16_t> read_patch_mix_group(const EbxResolver &p_db, const EbxStruct &p_patch) {
	const std::optional<EbxValue> ref = p_patch.get("MixGroup");
	if (!ref || !ref->as_ref() || ref->as_ref()->is_null()) {
		return kNoMixGroup;
	}
	const std::optional<EbxInstance> group = p_db.follow(p_patch, "MixGroup");
	// WHY: a database without sound/mixersystem (one patch's bundle) has no group table to apply, so the patch plays
	// in no group.
	if (!group) {
		return kNoMixGroup;
	}
	const int64_t index = integer_or(group->data(), "GroupIndex", -1);
	if (index <= 0 || index >= int64_t(kMaxMixGroups)) {
		return mix_error("SoundPatchAsset.MixGroup", "GroupIndex " + std::to_string(index));
	}
	return uint16_t(index);
}

}
