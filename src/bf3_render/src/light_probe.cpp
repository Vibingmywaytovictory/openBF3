#include "bf3/render/light_probe.h"

#include "bf3/core/level/world.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/core/util/text.h"

#include <algorithm>
#include <optional>

namespace bf3::render {

namespace {

using core::EbxInstance;
using core::EbxResolver;
using core::EbxValue;

bool flag(const EbxInstance &p_c, std::string_view p_field, bool p_default) {
	const std::optional<EbxValue> v = p_c.get(p_field);
	const std::optional<bool> b = v ? v->as_bool() : std::nullopt;
	return b.value_or(p_default);
}

int64_t priority(const EbxInstance &p_entity) {
	const std::optional<EbxValue> v = p_entity.get("Priority");
	return (v ? v->as_i64() : std::nullopt).value_or(0);
}

std::string partition_name(const EbxResolver &p_db, const EbxInstance &p_instance) {
	const std::optional<std::string_view> n = p_db.name_of(p_instance.partition().guid());
	return n ? core::to_lower_ascii(*n) : std::string();
}

struct Database {
	EbxInstance asset;
	ProbeDatabase info;
	core::res::EnlightenDatabase data;
	int32_t partner = -1;
};

struct Static {
	EbxInstance dynamic_asset;
	std::string name;
	int64_t priority = 0;
	core::res::StaticEnlightenDatabase data;
};

void read_settings(const EbxResolver &p_db, const core::level::World &p_world, GlobalProbe &r_out) {
	if (p_world.subworlds.empty()) {
		return;
	}
	const core::EbxPartition *settings =
			p_db.partition_by_name(core::to_lower_ascii(p_world.subworlds.front().name) + "/settings_win32");
	if (settings == nullptr) {
		r_out.notes.push_back("no level settings partition: EnlightenRuntimeSettings at its defaults");
		return;
	}
	// SOURCE: notes R13-VG-leaf-probe P1 and its checker: Enable and LightProbeEnable gate the probe, both true by
	// default.
	for (const EbxInstance &s : settings->instances_of("EnlightenRuntimeSettings")) {
		r_out.runtime_enable = flag(s, "Enable", true);
		r_out.probe_enable = flag(s, "LightProbeEnable", true);
		// INFERRED: LightMapsEnable, the light maps' gate (notes R15-EN-surfaces S2), defaults to true as Enable does.
		// Settle: the settings constructor read.
		r_out.light_maps_enable = flag(s, "LightMapsEnable", true);
		// INFERRED: LightProbeJobsEnable defaults to true and LightProbeForceUpdate to false, MP_007's values (notes
		// R15-EN-object-probe Data fields). Settle: the settings constructor read.
		r_out.probe_jobs = flag(s, "LightProbeJobsEnable", true);
		r_out.probe_force_update = flag(s, "LightProbeForceUpdate", false);
	}
}

// INFERRED: the frame's Enlighten object is off only when every placed environment's EnlightenComponentData says
// Enable false (notes R14-EN-probe-solve S3). Settle: how the blended state takes Enable from several environments.
bool environment_enable(const EbxResolver &p_db, const core::level::World &p_world) {
	bool any = false, enabled = false;
	for (const core::level::PlacedObject &object : p_world.objects) {
		if (object.kind != core::level::ObjectKind::VisualEnvironment) {
			continue;
		}
		for (const EbxInstance &c : p_db.follow_all(object.entity.data(), "Components")) {
			if (c.is_a("EnlightenComponentData")) {
				any = true;
				enabled = enabled || flag(c, "Enable", true);
			}
		}
	}
	return !any || enabled;
}

}

core::Result<GlobalProbe> read_global_probe(
		const EbxResolver &p_db, const core::level::World &p_world, const core::LevelMount &p_mount) {
	GlobalProbe out;
	read_settings(p_db, p_world, out);
	out.environment_enable = environment_enable(p_db, p_world);
	std::vector<Database> databases;
	std::vector<Static> statics;
	// INFERRED: Enlighten entities register in the world's traversal order (notes R14-EN-probe-data R3, S4: it decides
	// only equal priorities). Settle: the entities' registration order traced.
	for (const core::level::PlacedObject &object : p_world.objects) {
		const EbxInstance &entity = object.entity;
		const bool dynamic = entity.is_a("DynamicEnlightenEntityData");
		if ((!dynamic && !entity.is_a("StaticEnlightenEntityData")) || !flag(entity, "Enable", true)) {
			continue;
		}
		const std::optional<EbxInstance> asset = p_db.follow(entity.data(), "EnlightenData");
		if (!asset) {
			continue;
		}
		const std::string name = partition_name(p_db, *asset);
		if (dynamic) {
			if (std::any_of(databases.begin(), databases.end(),
						[&](const Database &p_d) { return p_d.info.database == name; })) {
				continue;
			}
			core::Result<core::res::EnlightenDatabase> data = core::res::load_enlighten_database(p_mount, name);
			if (!data) {
				out.notes.push_back(data.error().message);
				continue;
			}
			if (!data->valid) {
				continue;
			}
			Database d{ *asset,
				ProbeDatabase{ name, std::string(), priority(entity), data->dynamic, data->probe_count },
				std::move(*data) };
			databases.push_back(std::move(d));
			continue;
		}
		const std::optional<EbxInstance> partner = p_db.follow(entity.data(), "DynamicEnlightenData");
		if (!partner) {
			continue;
		}
		core::Result<core::res::StaticEnlightenDatabase> data =
				core::res::load_static_enlighten_database(p_mount, name);
		if (!data) {
			out.notes.push_back(data.error().message);
			continue;
		}
		if (data->valid) {
			statics.push_back(Static{ *partner, name, priority(entity), std::move(*data) });
		}
	}
	// SOURCE: notes R14-EN-probe-solve S4: the list is sorted by Priority, highest first, equal priorities in
	// registration order.
	std::stable_sort(databases.begin(), databases.end(),
			[](const Database &p_a, const Database &p_b) { return p_a.info.priority > p_b.info.priority; });
	// SOURCE: notes R14-EN-probe-data R4: same EnlightenDataAsset, a strictly higher Priority than the current partner,
	// and a record count equal to the database's probe count.
	for (size_t s = 0; s < statics.size(); ++s) {
		const Static &st = statics[s];
		for (Database &d : databases) {
			if (!(d.asset == st.dynamic_asset) || st.data.probes.empty() ||
					st.data.probes.size() != d.data.probe_count ||
					(d.partner >= 0 && statics[size_t(d.partner)].priority >= st.priority)) {
				continue;
			}
			d.partner = int32_t(s);
			d.info.partner = st.name;
		}
	}
	for (const Database &d : databases) {
		out.databases.push_back(d.info);
	}
	// SOURCE: notes R14-EN-probe-solve S3: mode 0 with an unpartnered dynamic database, else 1 with a partnered one,
	// else 2, which turns the probes off.
	const bool mode0 = std::any_of(databases.begin(), databases.end(),
			[](const Database &p_d) { return p_d.partner < 0 && p_d.data.dynamic; });
	const bool mode1 =
			std::any_of(databases.begin(), databases.end(), [](const Database &p_d) { return p_d.partner >= 0; });
	// SOURCE: notes R15-EN-surfaces S10, checker C10: the skyVis light pass runs when Enable is set, the mode is not 2
	// and WorldRenderSettings.SkyVisibilityEnvmapScalingEnable holds (default true, no data instance).
	// SOURCE: notes R17-EN-lm-variants V2 and V3, checker-confirmed: the program database keys each packed word to
	// the variant of that name, so the skyVis bit picks the skyVis = 1 variants.
	// INFERRED: the runtime finds variants through that key table (inferred-strong in V3).
	// Settle: the key-table search read (notes R17-EN-lm-variants Not found).
	out.sky_visibility_pass = out.runtime_enable && out.environment_enable && (mode0 || mode1);
	if (!out.runtime_enable || !out.probe_enable || !out.environment_enable || (!mode0 && !mode1)) {
		return out;
	}
	// SOURCE: notes R14-EN-probe-solve S5 and R14-EN-probe-data R6: the first database in list order that is dynamic or
	// partnered gives the first record of its probe set 0.
	for (size_t i = 0; i < databases.size(); ++i) {
		const Database &d = databases[i];
		if (!d.data.dynamic && d.partner < 0) {
			continue;
		}
		out.chosen = int32_t(i);
		if (d.partner < 0) {
			// STAND-IN: an unpartnered dynamic database's probes stay zero; no shipped MP or XP level has one.
			// Settle: the Enlighten runtime solve read (notes R14-EN-probe-solve Not found).
			out.notes.push_back(d.info.database + " is dynamic with no static partner: its runtime solve is not built");
			return out;
		}
		if (d.data.probe_sets.empty()) {
			out.notes.push_back(d.info.database + " lists no probe set");
			return out;
		}
		out.probe_set = core::to_lower_ascii(d.data.probe_sets.front());
		core::Result<core::res::EnlightenProbeSet> set = core::res::load_enlighten_probe_set(p_mount, out.probe_set);
		if (!set) {
			return set.error();
		}
		const Static &st = statics[size_t(d.partner)];
		if (set->count == 0 || set->start >= st.data.probes.size()) {
			return core::make_error(out.probe_set + ": first record " + std::to_string(set->start) + " of " +
					std::to_string(set->count) + " outside " + st.name);
		}
		out.record = set->start;
		out.rows = st.data.probes[set->start];
		out.on = true;
		return out;
	}
	return out;
}

std::array<float, 3> probe_irradiance(const GlobalProbe &p_probe, const core::Vec3 &p_normal) {
	std::array<float, 3> e{};
	if (!p_probe.on) {
		return e;
	}
	for (size_t c = 0; c < 3; ++c) {
		const core::res::Vec4 &row = p_probe.rows[c];
		e[c] = std::max(0.0f, row[0] * p_normal.x + row[1] * p_normal.y + row[2] * p_normal.z + row[3]);
	}
	return e;
}

}
