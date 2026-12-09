#include "bf3/anim/ant_graph.h"

#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/util/format.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <unordered_set>

namespace bf3::anim {

using core::fmt;
using core::ant::AntLibrary;
using core::ant::AntPackage;
using core::ant::GdArray;
using core::ant::GdField;
using core::ant::GdGuid;
using core::ant::GdPrimitive;
using core::ant::GdStruct;

namespace {

// SOURCE: notes R16-AN-eval E3 and its checker: baked expression 72 is true iff its one float input is strictly
// greater than its one constant (OutMovementSpeed_EBOOL, Constants [0.0015]).
constexpr int64_t kBakedGreaterThanConstant = 72;
constexpr uint32_t kMaxFlowNodes = 256;
constexpr uint32_t kMaxListEntries = 256;
constexpr uint32_t kMaxCensusDepth = 16;

std::string label(const GdStruct &p_s) {
	return std::string(p_s.type_name()) + " '" + std::string(p_s.name()) + "'";
}

bool read_flag(const GdStruct &p_s, std::string_view p_name) {
	int64_t v = 0;
	return p_s.read_int(p_name, v) && v != 0;
}

core::Status intern_list(const AntLibrary &p_library, const AntPackage &p_from, const GdStruct &p_s,
		std::string_view p_field, AntSignals &r_signals, std::vector<uint32_t> &r_out) {
	const GdArray list = p_s.array(p_field);
	if (!list.valid()) {
		return {};
	}
	if (list.size() > kMaxListEntries) {
		return core::make_error(label(p_s) + ": " + std::string(p_field) + " too long");
	}
	for (uint32_t i = 0; i < list.size(); ++i) {
		GdGuid g;
		std::string error;
		if (!list.read_guid(i, g)) {
			return core::make_error(label(p_s) + ": unreadable " + std::string(p_field));
		}
		const uint32_t id = r_signals.intern(p_library, p_from, g, error);
		if (!error.empty()) {
			return core::make_error(label(p_s) + " " + std::string(p_field) + ": " + error);
		}
		r_out.push_back(id);
	}
	return {};
}

}

uint32_t AntSignals::intern(
		const AntLibrary &p_library, const AntPackage &p_from, const GdGuid &p_signal, std::string &r_error) {
	const GdStruct s = p_signal.is_null() ? GdStruct() : p_library.resolve(p_from, p_signal);
	if (!s.valid()) {
		r_error = fmt("signal 0x%x does not resolve", p_signal.index());
		return 0;
	}
	const uint32_t key = s.guid().index();
	if (const auto it = by_guid_.find(key); it != by_guid_.end()) {
		return it->second;
	}
	AntSignalDef d;
	d.name = std::string(s.name());
	d.type = std::string(s.type_name());
	float f = 0.0f;
	int64_t i = 0;
	if (d.type == "BoolAsset") {
		d.kind = AntSignalKind::Bool;
		d.fallback = s.read_int("Default", i) && i != 0 ? 1.0f : 0.0f;
	} else if (d.type == "FloatAsset") {
		d.kind = AntSignalKind::Float;
		d.fallback = s.read_float("Default", f) ? f : 0.0f;
	} else if (d.type == "IntegerAsset") {
		d.kind = AntSignalKind::Integer;
		d.fallback = s.read_int("Default", i) ? float(i) : 0.0f;
	} else if (d.type == "ExpressionBoolAsset") {
		d.kind = AntSignalKind::Expression;
		s.read_int("BakedExpressionIndex", d.baked_index);
		d.fallback = s.read_int("DefaultBool", i) && i != 0 ? 1.0f : 0.0f;
		const GdArray constants = s.array("Constants");
		for (uint32_t k = 0; constants.valid() && k < constants.size() && k < kMaxListEntries; ++k) {
			constants.read_float(k, f);
			d.constants.push_back(f);
		}
	}
	const uint32_t id = uint32_t(defs_.size());
	by_guid_.emplace(key, id);
	by_name_.emplace(d.name, id);
	defs_.push_back(std::move(d));
	if (defs_[id].kind == AntSignalKind::Expression) {
		std::vector<uint32_t> inputs;
		const GdArray list = s.array("InputFloats");
		for (uint32_t k = 0; list.valid() && k < list.size() && k < kMaxListEntries; ++k) {
			GdGuid g;
			if (list.read_guid(k, g)) {
				const uint32_t in = intern(p_library, p_library.package_of(p_from, p_signal), g, r_error);
				if (!r_error.empty()) {
					return id;
				}
				inputs.push_back(in);
			}
		}
		defs_[id].input_floats = std::move(inputs);
	}
	return id;
}

std::optional<uint32_t> AntSignals::find(std::string_view p_name) const {
	const auto it = by_name_.find(std::string(p_name));
	return it == by_name_.end() ? std::nullopt : std::optional<uint32_t>(it->second);
}

core::Result<float> AntSignalValues::value(const AntSignals &p_signals, uint32_t p_id) const {
	const AntSignalDef &d = p_signals.def(p_id);
	if (const auto it = values_.find(d.name); it != values_.end()) {
		return it->second;
	}
	switch (d.kind) {
		case AntSignalKind::Bool:
		case AntSignalKind::Float:
		case AntSignalKind::Integer:
			return d.fallback;
		case AntSignalKind::Expression:
			if (d.baked_index == kBakedGreaterThanConstant && d.constants.size() == 1 && d.input_floats.size() == 1) {
				core::Result<float> in = value(p_signals, d.input_floats.front());
				if (!in) {
					return in.error();
				}
				return *in > d.constants.front() ? 1.0f : 0.0f;
			}
			return core::make_error(fmt("expression %s (baked index %lld) is not read; its value must be given",
					d.name.c_str(), static_cast<long long>(d.baked_index)));
		case AntSignalKind::Other:
			break;
	}
	return core::make_error("signal " + d.type + " '" + d.name + "' is not read; its value must be given");
}

core::Result<bool> AntSignalValues::truth(const AntSignals &p_signals, uint32_t p_id) const {
	core::Result<float> v = value(p_signals, p_id);
	if (!v) {
		return v.error();
	}
	return *v != 0.0f;
}

std::optional<uint32_t> AntFlowDef::node(std::string_view p_name) const {
	for (uint32_t i = 0; i < nodes.size(); ++i) {
		if (nodes[i].name == p_name) {
			return i;
		}
	}
	return std::nullopt;
}

core::Result<AntBlendDef> read_ant_blend(const AntLibrary &p_library, const AntPackage &p_from, const GdGuid &p_blend) {
	const GdStruct b = p_blend.is_null() ? GdStruct() : p_library.resolve(p_from, p_blend);
	if (!b.valid()) {
		return core::make_error(fmt("blend 0x%x does not resolve", p_blend.index()));
	}
	AntBlendDef d;
	d.name = label(b);
	if (!b.read_float("BlendTime", d.ticks) || !std::isfinite(d.ticks) || d.ticks < 0.0f) {
		return core::make_error(d.name + ": no BlendTime");
	}
	const std::string_view type = b.type_name();
	if (type == "AccelBlendAsset") {
		d.kind = AntBlendKind::Accel;
	} else if (type == "BezierBlendAsset") {
		d.kind = AntBlendKind::Bezier;
		const GdArray samples = b.array("Samples");
		if (!samples.valid() || samples.size() != kAntBlendSamples) {
			return core::make_error(d.name + fmt(": %u Samples (must be %zu)", samples.size(), kAntBlendSamples));
		}
		for (uint32_t i = 0; i < kAntBlendSamples; ++i) {
			samples.read_float(i, d.samples[i]);
		}
		// SOURCE: notes R16-AN-eval E8 and its checker: the 20 samples are followed by S[20] = 1.
		d.samples[kAntBlendSamples] = 1.0f;
	} else if (type == "BlendCurveAsset") {
		d.kind = AntBlendKind::Curve;
		int64_t curve = 0;
		if (!b.read_int("CurveType", curve) || curve < 0 || curve > 3) {
			return core::make_error(d.name + ": CurveType outside 0 to 3");
		}
		d.curve_type = uint32_t(curve);
		d.sync_phase = read_flag(b, "ShouldSyncPhase");
	} else if (type == "TimeScaleBlendAsset") {
		d.kind = AntBlendKind::TimeScale;
		GdGuid g;
		d.weight_curves = b.read_guid("WeightCurves", g) && !g.is_null();
	} else {
		return core::make_error(d.name + ": its blend law is not read");
	}
	return d;
}

core::Result<AntFlowDef> read_ant_flow(const AntLibrary &p_library, std::string_view p_flow, AntSignals &r_signals) {
	core::gameplay::WorkBudget budget;
	core::Result<GdStruct> flow = find_static(p_library, "StateFlowControllerAsset", p_flow, budget);
	if (!flow) {
		return flow.error();
	}
	const AntPackage &stat = *p_library.static_package();
	const std::string where = label(*flow);
	AntFlowDef out;
	out.name = std::string(p_flow);
	int64_t max_active = 0;
	if (flow->read_int("MaxActiveNodes", max_active) && max_active > 0) {
		out.max_active = uint32_t(max_active);
	}
	const GdArray nodes = flow->array("StateFlowNodeAssets");
	if (!nodes.valid() || nodes.empty() || nodes.size() > kMaxFlowNodes) {
		return core::make_error(where + fmt(": %u nodes", nodes.valid() ? nodes.size() : 0u));
	}
	std::unordered_map<uint32_t, uint32_t> by_guid;
	std::vector<GdStruct> structs;
	for (uint32_t i = 0; i < nodes.size(); ++i) {
		GdGuid g;
		const GdStruct n = nodes.read_guid(i, g) && !g.is_null() ? p_library.resolve(stat, g) : GdStruct();
		if (!n.valid() || n.type_name() != "StateFlowNodeControllerAsset") {
			return core::make_error(where + fmt(": node %u is not a StateFlowNodeControllerAsset", i));
		}
		by_guid.emplace(n.guid().index(), i);
		structs.push_back(n);
	}
	GdGuid start;
	if (!flow->read_guid("StartNode", start) || !by_guid.contains(p_library.resolve(stat, start).guid().index())) {
		return core::make_error(where + ": StartNode is not one of its nodes");
	}
	out.start = by_guid.at(p_library.resolve(stat, start).guid().index());
	for (const GdStruct &n : structs) {
		AntNodeDef d;
		d.name = std::string(n.name());
		d.guid_index = n.guid().index();
		d.conduit = read_flag(n, "IsConduit");
		d.transparent = read_flag(n, "IsTransparent");
		BF3_TRY(intern_list(p_library, stat, n, "EntryConditionsRequiredTrue", r_signals, d.entry_true));
		BF3_TRY(intern_list(p_library, stat, n, "EntryConditionsRequiredFalse", r_signals, d.entry_false));
		if (n.read_guid("SubjectController", d.subject) && !d.subject.is_null()) {
			const GdStruct subject = p_library.resolve(stat, d.subject);
			d.subject_type = std::string(subject.type_name());
			d.subject_name = std::string(subject.name());
		}
		const GdArray list = n.array("Transitions");
		for (uint32_t i = 0; list.valid() && i < list.size() && i < kMaxListEntries; ++i) {
			GdGuid tg, to;
			const GdStruct t = list.read_guid(i, tg) && !tg.is_null() ? p_library.resolve(stat, tg) : GdStruct();
			if (!t.valid() || t.type_name() != "StateFlowTransitionAsset" || !t.read_guid("To", to)) {
				return core::make_error(where + ": " + label(n) + fmt(" transition %u is unreadable", i));
			}
			const GdStruct target = to.is_null() ? GdStruct() : p_library.resolve(stat, to);
			const auto at = target.valid() ? by_guid.find(target.guid().index()) : by_guid.end();
			if (at == by_guid.end()) {
				return core::make_error(where + ": " + label(t) + " leads outside the flow");
			}
			AntTransitionDef e;
			e.name = std::string(t.name());
			e.to = at->second;
			GdGuid bg;
			if (t.read_guid("OverrideBlend", bg) && !bg.is_null()) {
				core::Result<AntBlendDef> blend = read_ant_blend(p_library, stat, bg);
				if (blend) {
					e.blend = std::move(*blend);
					e.blend_read = true;
				} else {
					e.blend_unread = blend.error().message;
				}
			} else {
				e.blend_unread = std::string(kNoOverrideBlend);
			}
			GdGuid wg;
			const GdStruct window = t.read_guid("BranchWindowTypeAsset", wg) && !wg.is_null()
					? p_library.resolve(stat, wg)
					: GdStruct();
			if (window.valid()) {
				e.branch_window = std::string(window.name());
			}
			e.branch_in_phase = read_flag(t, "BranchInPhase");
			t.read_float("DestinationPhase", e.destination_phase);
			BF3_TRY(intern_list(p_library, stat, t, "ConditionsRequiredTrue", r_signals, e.require_true));
			BF3_TRY(intern_list(p_library, stat, t, "ConditionsRequiredFalse", r_signals, e.require_false));
			d.transitions.push_back(std::move(e));
		}
		out.nodes.push_back(std::move(d));
	}
	return out;
}

uint32_t AntGraphCensus::count(std::string_view p_type) const {
	const auto it = types.find(p_type);
	return it == types.end() ? 0 : it->second;
}

core::Result<AntGraphCensus> ant_graph_census(const AntLibrary &p_library, uint32_t p_ant_ref_asset_id) {
	core::Result<GdStruct> root = find_ant_ref(p_library, p_ant_ref_asset_id);
	if (!root) {
		return root.error();
	}
	const AntPackage &stat = *p_library.static_package();
	AntGraphCensus out;
	out.root = std::string(root->name());
	out.root_type = std::string(root->type_name());
	core::gameplay::WorkBudget budget;
	std::unordered_set<uint32_t> seen{ root->guid().index() };
	std::deque<GdStruct> queue{ *root };
	const auto visit_guid = [&](const GdGuid &p_g) {
		if (p_g.is_null()) {
			return;
		}
		if (!p_g.is_static()) {
			++out.foreign;
			return;
		}
		const GdStruct o = p_library.resolve(stat, p_g);
		if (!o.valid()) {
			++out.unresolved;
			return;
		}
		if (seen.insert(o.guid().index()).second) {
			queue.push_back(o);
		}
	};
	std::function<void(const GdStruct &, uint32_t)> walk = [&](const GdStruct &p_s, uint32_t p_depth) {
		if (!p_s.valid() || p_depth > kMaxCensusDepth) {
			return;
		}
		for (const GdField &f : p_s.layout()->fields) {
			if (f.name == "__guid") {
				continue;
			}
			if (f.name == "__base") {
				walk(p_s.base(), p_depth + 1);
				continue;
			}
			if (f.layout_hash == uint32_t(GdPrimitive::Guid)) {
				if (f.is_array()) {
					const GdArray a = p_s.array(f.name);
					for (uint32_t i = 0; a.valid() && i < a.size(); ++i) {
						GdGuid g;
						if (a.read_guid(i, g)) {
							visit_guid(g);
						}
					}
				} else {
					GdGuid g;
					if (p_s.read_guid(f.name, g)) {
						visit_guid(g);
					}
				}
			} else if (f.layout_hash == uint32_t(GdPrimitive::DataRef) && !f.is_array()) {
				walk(p_s.ref(f.name), p_depth + 1);
			} else if (!f.is_primitive() && f.layout != nullptr) {
				if (f.is_array()) {
					const GdArray a = p_s.array(f.name);
					for (uint32_t i = 0; a.valid() && i < a.size(); ++i) {
						walk(a.element(i), p_depth + 1);
					}
				} else {
					walk(p_s.embedded(f.name), p_depth + 1);
				}
			}
		}
	};
	while (!queue.empty()) {
		if (core::Status s = budget.charge(1); !s.ok()) {
			return core::error_at("census of " + out.root, s.error());
		}
		const GdStruct o = queue.front();
		queue.pop_front();
		++out.objects;
		++out.types[std::string(o.type_name())];
		if (o.type_name() == "StateFlowControllerAsset") {
			out.flows.emplace_back(o.name());
		}
		walk(o, 0);
	}
	std::sort(out.flows.begin(), out.flows.end());
	return out;
}

}
