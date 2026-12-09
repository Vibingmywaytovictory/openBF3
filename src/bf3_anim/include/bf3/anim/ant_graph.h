#pragma once

#include "bf3/anim/ant_blend.h"
#include "bf3/anim/move_group.h"
#include "bf3/core/ant/ant_library.h"
#include "bf3/core/ant/gd_archive.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bf3::anim {

enum class AntSignalKind : uint8_t { Bool, Float, Integer, Expression, Other };

struct AntSignalDef {
	std::string name;
	std::string type;
	AntSignalKind kind = AntSignalKind::Other;
	float fallback = 0.0f;
	int64_t baked_index = -1;
	std::vector<float> constants;
	std::vector<uint32_t> input_floats;
};

class AntSignals {
public:
	uint32_t intern(const core::ant::AntLibrary &p_library, const core::ant::AntPackage &p_from,
			const core::ant::GdGuid &p_signal, std::string &r_error);
	std::optional<uint32_t> find(std::string_view p_name) const;
	const AntSignalDef &def(uint32_t p_id) const { return defs_[p_id]; }
	size_t size() const { return defs_.size(); }

private:
	std::vector<AntSignalDef> defs_;
	std::unordered_map<uint32_t, uint32_t> by_guid_;
	std::unordered_map<std::string, uint32_t> by_name_;
};

class AntSignalValues {
public:
	void set(std::string_view p_name, float p_value) { values_[std::string(p_name)] = p_value; }
	void clear(std::string_view p_name) { values_.erase(std::string(p_name)); }
	core::Result<float> value(const AntSignals &p_signals, uint32_t p_id) const;
	core::Result<bool> truth(const AntSignals &p_signals, uint32_t p_id) const;

private:
	std::map<std::string, float, std::less<>> values_;
};

inline constexpr std::string_view kNoOverrideBlend = "no OverrideBlend";

struct AntTransitionDef {
	std::string name;
	uint32_t to = 0;
	AntBlendDef blend;
	bool blend_read = false;
	std::string blend_unread;
	std::vector<uint32_t> require_true, require_false;
	std::string branch_window;
	bool branch_in_phase = false;
	float destination_phase = 0.0f;
};

struct AntNodeDef {
	std::string name;
	uint32_t guid_index = 0;
	bool conduit = false;
	bool transparent = false;
	std::vector<uint32_t> entry_true, entry_false;
	std::vector<AntTransitionDef> transitions;
	std::string subject_type, subject_name;
	core::ant::GdGuid subject;
};

struct AntFlowDef {
	std::string name;
	uint32_t start = 0;
	uint32_t max_active = 0;
	std::vector<AntNodeDef> nodes;

	std::optional<uint32_t> node(std::string_view p_name) const;
};

core::Result<AntBlendDef> read_ant_blend(
		const core::ant::AntLibrary &p_library, const core::ant::AntPackage &p_from, const core::ant::GdGuid &p_blend);

core::Result<AntFlowDef> read_ant_flow(
		const core::ant::AntLibrary &p_library, std::string_view p_flow, AntSignals &r_signals);

struct AntGraphCensus {
	std::string root;
	std::string root_type;
	std::map<std::string, uint32_t, std::less<>> types;
	std::vector<std::string> flows;
	uint32_t objects = 0;
	uint32_t foreign = 0;
	uint32_t unresolved = 0;

	uint32_t count(std::string_view p_type) const;
};

core::Result<AntGraphCensus> ant_graph_census(const core::ant::AntLibrary &p_library, uint32_t p_ant_ref_asset_id);

}
