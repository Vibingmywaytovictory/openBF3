#include "bf3/anim/weapon_lag.h"

#include "bf3/core/ant/ant_package.h"
#include "bf3/core/ant/gd_archive.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace bf3::anim {

using core::ant::GdArray;
using core::ant::GdGuid;
using core::ant::GdStruct;

namespace {

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kPi = 3.14159265358979323846f;
// SOURCE: notes R16-WH-lag constants (degrees to radians as 0.017453292).
constexpr float kLagDegToRad = 0.017453292f;
constexpr uint32_t kMaxLagEntries = 64;
constexpr std::array<std::string_view, 3> kAxisFields = { "PitchData", "YawData", "RollData" };

bool read_pid(const GdStruct &p_lag, std::string_view p_field, LagPid &r_pid) {
	const GdStruct pid = p_lag.embedded(p_field);
	return pid.valid() && pid.read_float("ProportionalModifier", r_pid.proportional) &&
			pid.read_float("IntegralModifier", r_pid.integral) &&
			pid.read_float("DifferentialModifier", r_pid.differential) &&
			pid.read_float("InputModifier", r_pid.input) && pid.read_float("MaxAngle", r_pid.max_angle_deg);
}

}

// INFERRED: an entry matches when its IsZoomed and IsSupported cells equal the state and its BitmapField holds the
// weapon type's bit; the first match wins. Settle: R16-WH-lag's context-database matcher.
const LagData *LagTable::pick(bool p_zoomed, bool p_supported, uint32_t p_weapon_type) const {
	const uint32_t bit = p_weapon_type < 32 ? (1u << p_weapon_type) : 0u;
	for (const LagEntry &e : entries) {
		if (e.zoomed == p_zoomed && e.supported == p_supported && (e.weapon_bits & bit) != 0) {
			return &e.data;
		}
	}
	return nullptr;
}

// SOURCE: notes R16-WH-lag B (the four fields IsZoomed, IsSupported, BitmapField and ScopeEquipped, each entry's Asset
// a LagData with PitchData, YawData and RollData PIDData records).
core::Result<LagTable> read_weapon_lag_table(const core::ant::AntLibrary &p_library) {
	const core::ant::AntPackage *stat = p_library.static_package();
	if (stat == nullptr) {
		return core::make_error("weapon lag: the Ant library has no static package");
	}
	GdStruct db;
	for (size_t i = 0; i < stat->object_count(); ++i) {
		const GdStruct o = stat->object(i);
		if (o.type_name() == "ContextDatabaseAsset" && o.name() == kWeaponLagDatabase) {
			db = o;
			break;
		}
	}
	const std::string where = "ContextDatabaseAsset '" + std::string(kWeaponLagDatabase) + "'";
	if (!db.valid()) {
		return core::make_error(where + " not found");
	}
	const GdArray fields = db.array("FieldDescriptionAssets");
	if (!fields.valid() || fields.empty() || fields.size() > 8) {
		return core::make_error(where + " has no field descriptions");
	}
	int32_t zoomed = -1;
	int32_t supported = -1;
	int32_t bitmap = -1;
	std::string names;
	for (uint32_t f = 0; f < fields.size(); ++f) {
		std::string_view name;
		if (!fields.element(f).read_string("FieldName", name)) {
			return core::make_error(where + " field " + std::to_string(f) + " has no FieldName");
		}
		names += " " + std::string(name);
		if (name == "IsZoomed") {
			zoomed = int32_t(f);
		} else if (name == "IsSupported") {
			supported = int32_t(f);
		} else if (name == "BitmapField") {
			bitmap = int32_t(f);
		}
	}
	if (zoomed < 0 || supported < 0 || bitmap < 0) {
		return core::make_error(where + " lacks IsZoomed, IsSupported or BitmapField (fields:" + names + ")");
	}
	const GdArray entries = db.array("EntryAssets");
	if (!entries.valid() || entries.empty() || entries.size() > kMaxLagEntries) {
		return core::make_error(where + " has " + std::to_string(entries.size()) + " entries");
	}
	LagTable table;
	for (uint32_t e = 0; e < entries.size(); ++e) {
		const GdStruct entry = entries.element(e);
		const GdArray cells = entry.valid() ? entry.array("Cells") : GdArray();
		GdGuid ag;
		if (!cells.valid() || cells.size() != fields.size() || !entry.read_guid("Asset", ag)) {
			return core::make_error(where + " entry " + std::to_string(e) + " has no cell per field and Asset");
		}
		int64_t z = 0;
		int64_t s = 0;
		int64_t b = 0;
		if (!cells.element(uint32_t(zoomed)).read_int("Int0", z) ||
				!cells.element(uint32_t(supported)).read_int("Int0", s) ||
				!cells.element(uint32_t(bitmap)).read_int("Int0", b)) {
			return core::make_error(where + " entry " + std::to_string(e) + " has a cell without Int0");
		}
		const GdStruct lag = p_library.resolve(*stat, ag);
		if (!lag.valid() || lag.type_name() != "LagData") {
			return core::make_error(where + " entry " + std::to_string(e) + " Asset is not a LagData");
		}
		LagEntry out;
		out.zoomed = z != 0;
		out.supported = s != 0;
		out.weapon_bits = uint32_t(b);
		out.data.name = std::string(lag.name());
		for (size_t a = 0; a < kAxisFields.size(); ++a) {
			if (!read_pid(lag, kAxisFields[a], out.data.axes[a])) {
				return core::make_error(out.data.name + "." + std::string(kAxisFields[a]) + " is not a PIDData");
			}
		}
		table.entries.push_back(std::move(out));
	}
	return table;
}

// SOURCE: notes R16-WH-lag C reset (the lagged value is InputModifier x input, the integral and error 0).
float lag_axis_reset(LagAxisState &r_state, const LagPid &p_pid, float p_input) {
	r_state.lagged = p_pid.input * p_input;
	r_state.integral = 0.0f;
	r_state.previous_error = 0.0f;
	r_state.last_input = p_input;
	return 0.0f;
}

// SOURCE: notes R16-WH-lag C and R-C2 rule 2 (the unwrap by InputModifier x 2 pi, the error clamped to MaxAngle, the
// follower lagged = (k x input - e) + P e + Ki I + Kd (e - e_prev) / dt, the result the error).
float lag_axis_step(LagAxisState &r_state, const LagPid &p_pid, float p_input, float p_dt) {
	if (!(p_pid.max_angle_deg > 0.0f)) {
		return 0.0f;
	}
	const float k = p_pid.input;
	const float jump = p_input - r_state.last_input;
	if (jump > kPi) {
		r_state.lagged += k * kTwoPi;
	} else if (jump < -kPi) {
		r_state.lagged -= k * kTwoPi;
	}
	const float limit = p_pid.max_angle_deg * kLagDegToRad;
	const float e = std::clamp(k * p_input - r_state.lagged, -limit, limit);
	if (p_dt > 0.0f) {
		r_state.integral += e * p_dt;
		r_state.lagged = (k * p_input - e) + p_pid.proportional * e + p_pid.integral * r_state.integral +
				p_pid.differential * (e - r_state.previous_error) / p_dt;
		r_state.previous_error = e;
		r_state.last_input = p_input;
	}
	return e;
}

// SOURCE: notes R16-WH-lag A (the roll axis is driven by the yaw angle).
std::array<float, 3> WeaponLagFollower::step(const LagData *p_data, float p_pitch, float p_yaw, float p_dt) {
	const std::array<float, 3> input{ p_pitch, p_yaw, p_yaw };
	std::array<float, 3> out{};
	if (p_data == nullptr) {
		data_ = nullptr;
		return out;
	}
	if (p_data != data_) {
		data_ = p_data;
		for (size_t a = 0; a < 3; ++a) {
			lag_axis_reset(axes_[a], p_data->axes[a], input[a]);
		}
	}
	for (size_t a = 0; a < 3; ++a) {
		out[a] = lag_axis_step(axes_[a], p_data->axes[a], input[a], p_dt);
	}
	return out;
}

}
