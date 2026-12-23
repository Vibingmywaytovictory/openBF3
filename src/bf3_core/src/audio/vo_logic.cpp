#include "bf3/core/audio/vo_logic.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>

namespace bf3::core::audio {

namespace {

uint32_t vo_name_hash(std::string_view p_name) {
	uint32_t h = 5381;
	for (const char c : p_name) {
		h = (h * 33u) ^ static_cast<uint8_t>(c);
	}
	return h;
}

std::string string_field(const EbxStruct &p_data, std::string_view p_field) {
	const std::optional<EbxValue> v = p_data.get(p_field);
	const std::optional<std::string_view> s = v ? v->as_str() : std::nullopt;
	return s ? std::string(*s) : std::string();
}

std::optional<std::string_view> enum_field(const EbxStruct &p_data, std::string_view p_field) {
	const std::optional<EbxValue> v = p_data.get(p_field);
	return v ? v->enum_name() : std::nullopt;
}

std::optional<EbxInstance> resolve_ref(const EbxResolver &p_db, const EbxInstance &p_parent, const std::optional<EbxValue> &p_value) {
	if (!p_value) {
		return std::nullopt;
	}
	const std::optional<EbxRef> r = p_value->as_ref();
	return r ? p_db.resolve(p_parent.partition(), *r) : std::nullopt;
}

std::optional<EbxInstance> follow_ref(const EbxResolver &p_db, const EbxInstance &p_parent, std::string_view p_field) {
	const std::optional<EbxValue> v = p_parent.get(p_field);
	if (!v) {
		return std::nullopt;
	}
	const std::optional<EbxRef> r = v->as_ref();
	return r ? p_db.resolve(p_parent.partition(), *r) : std::nullopt;
}

std::optional<Guid> ref_guid(const EbxResolver &p_db, const EbxInstance &p_parent, const std::optional<EbxValue> &p_value) {
	const std::optional<EbxInstance> inst = resolve_ref(p_db, p_parent, p_value);
	return inst ? std::optional<Guid>(inst->guid()) : std::nullopt;
}

VoValueType value_type_of(std::string_view p_enumerator) {
	if (p_enumerator == "VoiceOverValueType_Boolean") {
		return VoValueType::Bool;
	}
	if (p_enumerator == "VoiceOverValueType_Integer") {
		return VoValueType::Int;
	}
	if (p_enumerator == "VoiceOverValueType_Float") {
		return VoValueType::Float;
	}
	if (p_enumerator == "VoiceOverValueType_Vector") {
		return VoValueType::Vector;
	}
	if (p_enumerator == "VoiceOverValueType_Object") {
		return VoValueType::Object;
	}
	return VoValueType::None;
}

VoValueType value_type_field(const EbxResolver &p_db, const EbxInstance &p_parent, std::string_view p_field) {
	const std::optional<EbxInstance> inst = follow_ref(p_db, p_parent, p_field);
	if (!inst) {
		return VoValueType::None;
	}
	const std::optional<std::string_view> e = enum_field(inst->data(), "ValueType");
	return e ? value_type_of(*e) : VoValueType::None;
}

VoCompareOp compare_op_of(std::string_view p_enumerator) {
	const std::size_t at = p_enumerator.rfind('_');
	const std::string_view tail = at == std::string_view::npos ? p_enumerator : p_enumerator.substr(at + 1);
	if (tail == "Differs") {
		return VoCompareOp::Differs;
	}
	if (tail == "Greater") {
		return VoCompareOp::Greater;
	}
	if (tail == "Less") {
		return VoCompareOp::Less;
	}
	if (tail == "GreaterOrEquals") {
		return VoCompareOp::GreaterOrEquals;
	}
	if (tail == "LessOrEquals") {
		return VoCompareOp::LessOrEquals;
	}
	return VoCompareOp::Equals;
}

VoFlowMode flow_mode_of(std::optional<std::string_view> p_e) {
	return p_e && *p_e == "VoiceOverLogicFlowMode_One" ? VoFlowMode::One : VoFlowMode::All;
}

VoConditionMode condition_mode_of(std::optional<std::string_view> p_e) {
	return p_e && *p_e == "VoiceOverContainerConditionMode_Any" ? VoConditionMode::Any : VoConditionMode::All;
}

VoLabelCompareMode label_compare_of(std::optional<std::string_view> p_e) {
	if (!p_e) {
		return VoLabelCompareMode::Any;
	}
	if (*p_e == "VoiceOverLabelCompareMode_All") {
		return VoLabelCompareMode::All;
	}
	if (*p_e == "VoiceOverLabelCompareMode_One") {
		return VoLabelCompareMode::One;
	}
	return VoLabelCompareMode::Any;
}

VoArithmeticOp arithmetic_of(std::optional<std::string_view> p_e) {
	if (!p_e) {
		return VoArithmeticOp::Add;
	}
	if (p_e->ends_with("Subtraction")) {
		return VoArithmeticOp::Subtract;
	}
	if (p_e->ends_with("Multiplication")) {
		return VoArithmeticOp::Multiply;
	}
	if (p_e->ends_with("Division")) {
		return VoArithmeticOp::Divide;
	}
	if (p_e->ends_with("Difference")) {
		return VoArithmeticOp::Difference;
	}
	return VoArithmeticOp::Add;
}

struct NodeGuids {
	Guid value{};
	Guid true_value{};
	Guid false_value{};
	Guid distance{};
	Guid time{};
	bool has_value = false;
	bool has_true = false;
	bool has_false = false;
	bool has_distance = false;
	bool has_time = false;
};

VoOutputRole role_of(const NodeGuids &p_guids, const std::optional<Guid> &p_target) {
	if (!p_target) {
		return VoOutputRole::Primary;
	}
	if (p_guids.has_true && *p_target == p_guids.true_value) {
		return VoOutputRole::True;
	}
	if (p_guids.has_false && *p_target == p_guids.false_value) {
		return VoOutputRole::False;
	}
	if (p_guids.has_distance && *p_target == p_guids.distance) {
		return VoOutputRole::Distance;
	}
	if (p_guids.has_time && *p_target == p_guids.time) {
		return VoOutputRole::Time;
	}
	return VoOutputRole::Primary;
}

std::optional<VoNodeKind> kind_of(std::string_view p_type) {
	if (p_type == "VoiceOverEventNode") {
		return VoNodeKind::Event;
	}
	if (p_type == "VoiceOverTriggerNode") {
		return VoNodeKind::Trigger;
	}
	if (p_type == "VoiceOverContainerNode") {
		return VoNodeKind::Container;
	}
	if (p_type == "VoiceOverConversationNode") {
		return VoNodeKind::Conversation;
	}
	if (p_type == "VoiceOverProbabilityNode") {
		return VoNodeKind::Probability;
	}
	if (p_type == "VoiceOverIntervalNode") {
		return VoNodeKind::Interval;
	}
	if (p_type == "VoiceOverCompareNode") {
		return VoNodeKind::Compare;
	}
	if (p_type == "VoiceOverDistanceNode") {
		return VoNodeKind::Distance;
	}
	if (p_type == "VoiceOverLabelNode") {
		return VoNodeKind::Label;
	}
	if (p_type == "VoiceOverConstantNode") {
		return VoNodeKind::Constant;
	}
	if (p_type == "VoiceOverVariableNode") {
		return VoNodeKind::Variable;
	}
	if (p_type == "VoiceOverGlobalNode") {
		return VoNodeKind::Global;
	}
	if (p_type == "VoiceOverInfoNode") {
		return VoNodeKind::Info;
	}
	if (p_type == "VoiceOverArithmeticNode") {
		return VoNodeKind::Arithmetic;
	}
	return std::nullopt;
}

struct AssetReader {
	const EbxResolver &db;
	const EbxInstance &primary;
	std::vector<EbxInstance> instances;
	std::vector<VoNode> &nodes;
	std::vector<NodeGuids> guids;
	std::unordered_map<Guid, int32_t, GuidHash> node_of;

	void gather() {
		const EbxPartition &part = primary.partition();
		for (size_t i = 0; i < part.instance_count(); ++i) {
			const std::optional<EbxInstance> inst = part.instance(i);
			if (!inst) {
				continue;
			}
			const std::optional<VoNodeKind> kind = kind_of(inst->type_name());
			if (!kind) {
				continue;
			}
			VoNode n;
			n.kind = *kind;
			node_of.emplace(inst->guid(), static_cast<int32_t>(nodes.size()));
			nodes.push_back(std::move(n));
			guids.emplace_back();
			instances.push_back(*inst);
		}
		for (size_t k = 0; k < instances.size(); ++k) {
			const EbxInstance &inst = instances[k];
			auto read_guid = [&](std::string_view p_field, Guid &r_out, bool &r_has) {
				const std::optional<Guid> g = ref_guid(db, inst, inst.get(p_field));
				if (g) {
					r_out = *g;
					r_has = true;
				}
			};
			read_guid("Value", guids[k].value, guids[k].has_value);
			read_guid("True", guids[k].true_value, guids[k].has_true);
			read_guid("False", guids[k].false_value, guids[k].has_false);
			read_guid("Distance", guids[k].distance, guids[k].has_distance);
			read_guid("Time", guids[k].time, guids[k].has_time);
		}
	}

	std::optional<VoValueConn> read_conn_value(const EbxValue &p_value) {
		const std::optional<EbxRef> r = p_value.as_ref();
		if (!r) {
			return std::nullopt;
		}
		const std::optional<EbxInstance> c = db.resolve(primary.partition(), *r);
		if (!c) {
			return std::nullopt;
		}
		const std::optional<EbxInstance> target = follow_ref(db, *c, "TargetNode");
		if (!target) {
			return std::nullopt;
		}
		const auto it = node_of.find(target->guid());
		if (it == node_of.end()) {
			return std::nullopt;
		}
		VoValueConn out;
		out.node = it->second;
		const std::optional<Guid> target_value = ref_guid(db, *c, c->get("TargetValue"));
		out.role = role_of(guids[static_cast<size_t>(out.node)], target_value);
		return out;
	}

	std::optional<VoValueConn> read_conn(const EbxInstance &p_node, std::string_view p_field) {
		const std::optional<EbxValue> v = p_node.get(p_field);
		if (!v) {
			return std::nullopt;
		}
		return read_conn_value(*v);
	}

	std::vector<VoValueConn> read_conn_array(const EbxInstance &p_node, std::string_view p_field) {
		std::vector<VoValueConn> out;
		const std::optional<EbxValue> v = p_node.get(p_field);
		const OptionalEbxArray arr = v ? v->as_array() : OptionalEbxArray();
		if (!arr) {
			return out;
		}
		for (const EbxValue e : *arr) {
			if (const std::optional<VoValueConn> c = read_conn_value(e)) {
				out.push_back(*c);
			}
		}
		return out;
	}

	std::vector<int32_t> read_rels(const EbxInstance &p_node, std::string_view p_field) {
		std::vector<int32_t> out;
		const std::optional<EbxValue> v = p_node.get(p_field);
		const OptionalEbxArray arr = v ? v->as_array() : OptionalEbxArray();
		if (!arr) {
			return out;
		}
		for (const EbxValue e : *arr) {
			const std::optional<EbxRef> r = e.as_ref();
			if (!r) {
				continue;
			}
			const std::optional<EbxInstance> t = db.resolve(primary.partition(), *r);
			if (!t) {
				continue;
			}
			const auto it = node_of.find(t->guid());
			if (it != node_of.end()) {
				out.push_back(it->second);
			}
		}
		return out;
	}

	std::string interval_of(const EbxInstance &p_node, std::string_view p_field) {
		const std::optional<EbxInstance> inst = follow_ref(db, p_node, p_field);
		if (!inst) {
			return std::string();
		}
		if (inst->type_name() == "VoiceOverIntervalNode") {
			const std::optional<EbxInstance> def = follow_ref(db, *inst, "Interval");
			return def ? string_field(def->data(), "Name") : std::string();
		}
		if (inst->is_a("VoiceOverInterval")) {
			return string_field(inst->data(), "Name");
		}
		return std::string();
	}

	void parse() {
		for (size_t k = 0; k < instances.size(); ++k) {
			const EbxInstance &inst = instances[k];
			VoNode &n = nodes[k];
			const EbxStruct d = inst.data();
			if (const std::optional<EbxValue> fm = d.get("FlowMode")) {
				n.flow_mode = flow_mode_of(fm->enum_name());
			}
			switch (n.kind) {
				case VoNodeKind::Event: {
					const std::optional<EbxInstance> ev = follow_ref(db, inst, "Event");
					if (ev) {
						n.event = -1;
					}
					n.interval = interval_of(inst, "Interval");
					n.rel_true = read_rels(inst, "Relationship");
					for (const EbxInstance &redirect : db.follow_all(d, "Redirects")) {
						const std::optional<EbxInstance> src = follow_ref(db, redirect, "Source");
						const std::optional<EbxInstance> dst = follow_ref(db, redirect, "Target");
						if (!src || !dst) {
							continue;
						}
						VoValueRedirect r;
						r.source = string_field(src->data(), "Name");
						r.target = string_field(dst->data(), "Name");
						if (!r.source.empty() && !r.target.empty()) {
							n.redirects.push_back(std::move(r));
						}
					}
					break;
				}
				case VoNodeKind::Trigger:
					n.event = -1;
					n.delay = d.get("Delay") ? d.get("Delay")->as_f64().value_or(0.0) : 0.0;
					n.trigger_params = read_conn_array(inst, "Parameters");
					break;
				case VoNodeKind::Container:
					n.conditions = read_conn_array(inst, "Condition");
					n.condition_mode = condition_mode_of(enum_field(d, "ConditionMode"));
					n.probability = d.get("Probability") ? d.get("Probability")->as_f64().value_or(100.0) : 100.0;
					n.interval = interval_of(inst, "Interval");
					n.rel_true = read_rels(inst, "TrueRelationship");
					n.rel_false = read_rels(inst, "FalseRelationship");
					break;
				case VoNodeKind::Conversation:
					n.conditions = read_conn_array(inst, "Condition");
					n.condition_mode = condition_mode_of(enum_field(d, "ConditionMode"));
					n.probability = d.get("Probability") ? d.get("Probability")->as_f64().value_or(100.0) : 100.0;
					n.interval = interval_of(inst, "Interval");
					n.priority = d.get("Priority") ? static_cast<int32_t>(d.get("Priority")->as_i64().value_or(0)) : 0;
					n.relevancy = d.get("Relevancy") ? d.get("Relevancy")->as_f64().value_or(0.0) : 0.0;
					n.track_count = d.get("TrackCount") ? static_cast<int32_t>(d.get("TrackCount")->as_i64().value_or(1)) : 1;
					n.last_sequence_index = d.get("LastSequenceIndex") ? static_cast<int32_t>(d.get("LastSequenceIndex")->as_i64().value_or(0)) : 0;
					if (const std::optional<std::string_view> e = enum_field(d, "InterruptMode")) {
						n.interrupt_mode = *e == "VoiceOverConversationInterruptMode_Allow" ? VoInterruptMode::Allow
								: *e == "VoiceOverConversationInterruptMode_AllowSame" ? VoInterruptMode::AllowSame
																					   : VoInterruptMode::Disallow;
					}
					if (const std::optional<std::string_view> e = enum_field(d, "QueueMode")) {
						n.queue_mode = *e == "VoiceOverConversationQueueMode_Never" ? VoQueueMode::Never
								: *e == "VoiceOverConversationQueueMode_SamePriority"  ? VoQueueMode::SamePriority
																					   : VoQueueMode::Always;
					}
					n.finished_rel = read_rels(inst, "FinishedRelationship");
					n.blocked_rel = read_rels(inst, "BlockedRelationship");
					break;
				case VoNodeKind::Probability:
					n.probability = d.get("Probability") ? d.get("Probability")->as_f64().value_or(0.0) : 0.0;
					break;
				case VoNodeKind::Interval:
					n.interval = interval_of(inst, "Interval");
					if (const std::optional<VoValueConn> c = read_conn(inst, "Threshold")) {
						n.threshold = *c;
					}
					break;
				case VoNodeKind::Compare:
					if (const std::optional<VoValueConn> c = read_conn(inst, "A")) {
						n.a = *c;
					}
					if (const std::optional<VoValueConn> c = read_conn(inst, "B")) {
						n.b = *c;
					}
					n.op = compare_op_of(enum_field(d, "Operation").value_or(""));
					break;
				case VoNodeKind::Distance:
					if (const std::optional<VoValueConn> c = read_conn(inst, "A")) {
						n.a = *c;
					}
					if (const std::optional<VoValueConn> c = read_conn(inst, "B")) {
						n.b = *c;
					}
					if (const std::optional<VoValueConn> c = read_conn(inst, "Threshold")) {
						n.threshold = *c;
					}
					n.op = compare_op_of(enum_field(d, "Operation").value_or(""));
					break;
				case VoNodeKind::Label: {
					n.source_mode = enum_field(d, "SourceMode") && *enum_field(d, "SourceMode") == "VoiceOverLabelSourceMode_Shared"
							? VoLabelSourceMode::Shared
							: VoLabelSourceMode::Combined;
					n.wanted_mode = label_compare_of(enum_field(d, "WantedCompareMode"));
					n.unwanted_mode = label_compare_of(enum_field(d, "UnwantedCompareMode"));
					for (const EbxInstance &s : db.follow_all(d, "Sources")) {
						if (const std::optional<VoValueConn> c = read_conn(s, "Source")) {
							n.sources.push_back(*c);
						}
					}
					for (const EbxInstance &l : db.follow_all(d, "WantedLabels")) {
						n.wanted_labels.push_back(string_field(l.data(), "Name"));
					}
					for (const EbxInstance &l : db.follow_all(d, "UnwantedLabels")) {
						n.unwanted_labels.push_back(string_field(l.data(), "Name"));
					}
					break;
				}
				case VoNodeKind::Constant: {
					std::optional<EbxInstance> src = follow_ref(db, inst, "Source");
					for (int hop = 0; src && hop < 8; ++hop) {
						const std::string_view t = src->type_name();
						if (t.find("Global") != std::string_view::npos) {
							src = follow_ref(db, *src, "Source");
							continue;
						}
						break;
					}
					if (src) {
						const std::string_view t = src->type_name();
						const std::optional<EbxValue> v = src->get("Value");
						if (t.find("Boolean") != std::string_view::npos) {
							n.value_type = VoValueType::Bool;
							n.bool_value = v ? v->as_bool().value_or(false) : false;
						} else if (t.find("Integer") != std::string_view::npos) {
							n.value_type = VoValueType::Int;
							n.int_value = v ? v->as_i64().value_or(0) : 0;
						} else {
							n.value_type = VoValueType::Float;
							n.float_value = v ? v->as_f64().value_or(0.0) : 0.0;
						}
					}
					break;
				}
				case VoNodeKind::Variable: {
					const std::optional<EbxInstance> src = follow_ref(db, inst, "Source");
					if (src) {
						n.field = string_field(src->data(), "Name");
						const std::optional<std::string_view> e = enum_field(src->data(), "ValueType");
						n.value_type = e ? value_type_of(*e) : VoValueType::None;
					}
					break;
				}
				case VoNodeKind::Global: {
					const std::optional<EbxInstance> obj = follow_ref(db, inst, "Object");
					const std::optional<EbxInstance> fld = follow_ref(db, inst, "Field");
					n.object_name = obj ? string_field(obj->data(), "Name") : std::string();
					n.field = fld ? string_field(fld->data(), "Name") : std::string();
					const std::optional<std::string_view> e = fld ? enum_field(fld->data(), "ValueType") : std::nullopt;
					n.value_type = e ? value_type_of(*e) : VoValueType::None;
					break;
				}
				case VoNodeKind::Info: {
					const std::optional<EbxInstance> obj = follow_ref(db, inst, "ExpectedType");
					const std::optional<EbxInstance> fld = follow_ref(db, inst, "Field");
					n.object_name = obj ? string_field(obj->data(), "Name") : std::string();
					n.field = fld ? string_field(fld->data(), "Name") : std::string();
					const std::optional<std::string_view> e = fld ? enum_field(fld->data(), "ValueType") : std::nullopt;
					n.value_type = e ? value_type_of(*e) : VoValueType::None;
					if (const std::optional<VoValueConn> c = read_conn(inst, "Object")) {
						n.a = *c;
					}
					break;
				}
				case VoNodeKind::Arithmetic:
					if (const std::optional<VoValueConn> c = read_conn(inst, "A")) {
						n.a = *c;
					}
					if (const std::optional<VoValueConn> c = read_conn(inst, "B")) {
						n.b = *c;
					}
					n.arithmetic = arithmetic_of(enum_field(d, "Operation"));
					break;
			}
		}
	}
};

}

Result<VoSystem> read_vo_system(const EbxResolver &p_db) {
	const EbxPartition *part = p_db.partition_by_name("sound/vo/vo_system");
	if (part == nullptr) {
		return make_error("sound/vo/vo_system: partition not found");
	}
	const EbxInstance root = part->primary();
	if (!root.is_a("VoiceOverSystemAsset")) {
		return make_error("sound/vo/vo_system: primary is not a VoiceOverSystemAsset");
	}
	VoSystem out;
	for (const EbxInstance &g : p_db.follow_all(root.data(), "QueueGroups")) {
		VoQueueGroup q;
		q.name = string_field(g.data(), "Name");
		q.polyphony = g.get("Polyphony") ? static_cast<int32_t>(g.get("Polyphony")->as_i64().value_or(0)) : 0;
		const std::optional<std::string_view> mode = enum_field(g.data(), "PolyphonyMode");
		q.mode = mode && *mode == "VoiceOverConversationQueueGroupPolyphony_Sources" ? VoQueuePolyphonyMode::Sources
																					: VoQueuePolyphonyMode::Conversations;
		out.queue_groups.push_back(std::move(q));
	}
	if (const std::optional<EbxInstance> g = p_db.follow(root.data(), "DefaultPositionedQueueGroup")) {
		out.default_positioned = string_field(g->data(), "Name");
	}
	if (const std::optional<EbxInstance> g = p_db.follow(root.data(), "DefaultUnpositionedQueueGroup")) {
		out.default_unpositioned = string_field(g->data(), "Name");
	}
	for (const EbxInstance &l : p_db.follow_all(root.data(), "Labels")) {
		out.labels.push_back(string_field(l.data(), "Name"));
	}
	for (const EbxInstance &i : p_db.follow_all(root.data(), "Intervals")) {
		out.intervals.push_back(string_field(i.data(), "Name"));
	}
	return out;
}

Result<VoAsset> read_vo_logic_asset(const EbxResolver &p_db, std::string_view p_partition_name) {
	const EbxPartition *part = p_db.partition_by_name(p_partition_name);
	if (part == nullptr) {
		return make_error(std::string(p_partition_name) + ": partition not found");
	}
	const EbxInstance root = part->primary();
	if (!root.is_a("VoiceOverLogicAsset")) {
		return make_error(std::string(p_partition_name) + ": primary is not a VoiceOverLogicAsset");
	}
	VoAsset out;
	out.name = std::string(p_partition_name);
	std::unordered_map<Guid, int32_t, GuidHash> event_of;
	for (const EbxInstance &ev : p_db.follow_all(root.data(), "Events")) {
		VoEventDef e;
		e.name = string_field(ev.data(), "Name");
		e.name_hash = vo_name_hash(e.name);
		for (const EbxInstance &p : p_db.follow_all(ev.data(), "Parameters")) {
			VoNamedValue nv;
			nv.name = string_field(p.data(), "Name");
			const std::optional<std::string_view> t = enum_field(p.data(), "ValueType");
			nv.type = t ? value_type_of(*t) : VoValueType::None;
			e.parameters.push_back(std::move(nv));
		}
		event_of.emplace(ev.guid(), static_cast<int32_t>(out.events.size()));
		out.events.push_back(std::move(e));
	}
	std::unordered_map<Guid, int32_t, GuidHash> dialog_of;
	std::unordered_map<Guid, int32_t, GuidHash> group_of;
	for (const EbxInstance &g : part->instances_of("VoiceOverGroup")) {
		group_of.emplace(g.guid(), static_cast<int32_t>(out.groups.size()));
		out.groups.push_back(string_field(g.data(), "Name"));
	}
	for (const EbxInstance &fl : part->instances_of("VoiceOverLogicFlow")) {
		VoAsset::Flow f;
		f.name = string_field(fl.data(), "Name");
		if (const std::optional<EbxInstance> g = p_db.follow(fl.data(), "Group")) {
			f.group_name = string_field(g->data(), "Name");
			f.group_priority = g->get("Priority") ? static_cast<int32_t>(g->get("Priority")->as_i64().value_or(0)) : 0;
			const auto it = group_of.find(g->guid());
			f.group = it != group_of.end() ? it->second : -1;
		}
		out.flows.push_back(std::move(f));
	}
	AssetReader reader{ p_db, root, {}, out.nodes, {}, {} };
	reader.gather();
	reader.parse();
	// WHY: track Source connections resolve to node indexes, so dialog groups are read after the node table exists.
	for (const EbxInstance &g : part->instances_of("VoiceOverDialogGroup")) {
		VoDialogGroup d;
		if (const std::optional<EbxInstance> patch = p_db.follow(g.data(), "Sound")) {
			if (patch->is_a("SoundPatchAsset")) {
				Result<SoundPatchInfo> info = read_sound_patch_info(p_db, *patch);
				if (info) {
					d.patch_info = *info;
				}
			}
			d.patch = d.patch_info.name.empty() ? std::string(p_db.name_of(patch->partition().guid()).value_or("")) : d.patch_info.name;
		}
		for (const EbxInstance &tr : p_db.follow_all(g.data(), "Tracks")) {
			VoDialogTrack t;
			if (const std::optional<EbxInstance> qg = p_db.follow(tr.data(), "QueueGroup")) {
				t.has_queue_group = true;
				t.queue_group = string_field(qg->data(), "Name");
			}
			if (const std::optional<VoValueConn> src = reader.read_conn(tr, "Source")) {
				t.has_source = true;
				t.source = *src;
			}
			const std::optional<EbxValue> take_control = tr.get("TakeControl");
			const std::optional<EbxRef> take_control_ref = take_control ? take_control->as_ref() : std::nullopt;
			t.has_take_control = take_control_ref && !take_control_ref->is_null();
			const OptionalEbxArray mapping = tr.get("TakeIndexMapping") ? tr.get("TakeIndexMapping")->as_array() : OptionalEbxArray();
			if (mapping) {
				for (const EbxValue mv : *mapping) {
					t.take_index_mapping.push_back(static_cast<int32_t>(mv.as_i64().value_or(0)));
				}
			}
			const std::optional<std::string_view> switching = enum_field(tr.data(), "TakeSwitching");
			t.take_switching = switching ? std::string(*switching) : std::string();
			t.take_switching_on_resume = tr.get("TakeSwitchingOnResume") && tr.get("TakeSwitchingOnResume")->as_bool().value_or(false);
			t.parent_track_index = tr.get("ParentTrackIndex") ? static_cast<int32_t>(tr.get("ParentTrackIndex")->as_i64().value_or(0)) : 0;
			const std::optional<EbxValue> sampler_value = tr.get("SamplerNode");
			const std::optional<EbxValue> output_value = tr.get("Output");
			const std::optional<EbxRef> sampler_ref = sampler_value ? sampler_value->as_ref() : std::nullopt;
			const std::optional<EbxRef> output_ref = output_value ? output_value->as_ref() : std::nullopt;
			t.has_sampler_node = sampler_ref && !sampler_ref->is_null();
			t.has_output = output_ref && !output_ref->is_null();
			for (const EbxInstance &cl : p_db.follow_all(tr.data(), "Clips")) {
				VoDialogClip c;
				c.offset = cl.get("Offset") ? cl.get("Offset")->as_f32().value_or(0.0f) : 0.0f;
				c.sequence_index = cl.get("SequenceIndex") ? static_cast<int32_t>(cl.get("SequenceIndex")->as_i64().value_or(0)) : 0;
				const std::optional<EbxValue> takes = cl.get("Takes");
				const OptionalEbxArray arr = takes ? takes->as_array() : OptionalEbxArray();
				if (arr) {
					for (const EbxValue tv : *arr) {
						const std::optional<EbxStruct> ts = tv.as_struct();
						if (!ts) {
							continue;
						}
						const std::optional<EbxValue> wv = ts->get("Wave");
						const std::optional<EbxRef> wr = wv ? wv->as_ref() : std::nullopt;
						const std::optional<EbxInstance> wave = wr ? p_db.resolve(cl.partition(), *wr) : std::nullopt;
						if (wave) {
							VoDialogTake take;
							take.wave = std::string(p_db.name_of(wave->partition().guid()).value_or(""));
							take.wave_partition = wave->partition().guid();
							c.takes.push_back(std::move(take));
						}
					}
				}
				t.clips.push_back(std::move(c));
			}
			d.tracks.push_back(std::move(t));
		}
		dialog_of.emplace(g.guid(), static_cast<int32_t>(out.dialogs.size()));
		out.dialogs.push_back(std::move(d));
	}
	for (size_t k = 0; k < reader.instances.size(); ++k) {
		const EbxInstance &inst = reader.instances[k];
		VoNode &n = out.nodes[k];
		const EbxStruct d = inst.data();
		if (n.kind == VoNodeKind::Event || n.kind == VoNodeKind::Trigger) {
			if (const std::optional<EbxInstance> ev = p_db.follow(d, "Event")) {
				const auto it = event_of.find(ev->guid());
				n.event = it != event_of.end() ? it->second : -1;
			}
		}
		if (n.kind == VoNodeKind::Conversation) {
			const std::optional<EbxValue> gr = d.get("Groups");
			const OptionalEbxArray arr = gr ? gr->as_array() : OptionalEbxArray();
			if (arr) {
				for (const EbxValue gv : *arr) {
					const std::optional<EbxInstance> g = resolve_ref(p_db, inst, gv);
					if (!g) {
						continue;
					}
					const auto it = dialog_of.find(g->guid());
					if (it != dialog_of.end()) {
						n.groups.push_back(it->second);
					}
				}
			}
		}
	}
	// WHY: flow roots are read after the node table exists so each root resolves to its node index.
	size_t flow_index = 0;
	for (const EbxInstance &fl : part->instances_of("VoiceOverLogicFlow")) {
		if (flow_index >= out.flows.size()) {
			break;
		}
		const std::optional<EbxValue> roots = fl.get("Roots");
		const OptionalEbxArray arr = roots ? roots->as_array() : OptionalEbxArray();
		if (arr) {
			for (const EbxValue rv : *arr) {
				const std::optional<EbxInstance> r = resolve_ref(p_db, fl, rv);
				if (!r) {
					continue;
				}
				const auto it = reader.node_of.find(r->guid());
				if (it != reader.node_of.end()) {
					out.flows[flow_index].roots.push_back(it->second);
				}
			}
		}
		++flow_index;
	}
	return out;
}

namespace {

void append_labels(std::vector<std::string> &r_out, const std::vector<std::string> &p_labels) {
	for (const std::string &label : p_labels) {
		if (!label.empty() && std::find(r_out.begin(), r_out.end(), label) == r_out.end()) {
			r_out.push_back(label);
		}
	}
}

void read_label_field(const EbxResolver &p_db, const EbxInstance &p_owner, std::string_view p_field, std::vector<std::string> &r_out) {
	for (const EbxInstance &label : p_db.follow_all(p_owner.data(), p_field)) {
		const std::string name = string_field(label.data(), "Name");
		if (!name.empty() && std::find(r_out.begin(), r_out.end(), name) == r_out.end()) {
			r_out.push_back(name);
		}
	}
}

}

std::vector<std::string> read_voice_over_labels(const EbxResolver &p_db, const EbxInstance &p_owner) {
	std::vector<std::string> out;
	if (const std::optional<EbxInstance> info = p_db.follow(p_owner.data(), "VoiceOverInfo")) {
		read_label_field(p_db, *info, "Labels", out);
	}
	read_label_field(p_db, p_owner, "VoiceOverLabels", out);
	return out;
}

std::vector<std::string> read_partition_voice_over_labels(const EbxResolver &p_db, std::string_view p_partition_name) {
	if (p_partition_name.empty()) {
		return {};
	}
	const EbxPartition *part = p_db.partition_by_name(p_partition_name);
	if (part == nullptr) {
		return {};
	}
	std::vector<std::string> out;
	const EbxInstance primary = part->primary();
	append_labels(out, read_voice_over_labels(p_db, primary));
	if (const std::optional<EbxInstance> object = p_db.follow(primary.data(), "Object")) {
		append_labels(out, read_voice_over_labels(p_db, *object));
	}
	return out;
}

std::vector<std::string> read_soldier_voice_over_labels(const EbxResolver &p_db, std::string_view p_soldier_partition,
		std::string_view p_spawn_template_partition, std::string_view p_kit_partition) {
	std::vector<std::string> out;
	append_labels(out, read_partition_voice_over_labels(p_db, p_soldier_partition));
	append_labels(out, read_partition_voice_over_labels(p_db, p_spawn_template_partition));
	append_labels(out, read_partition_voice_over_labels(p_db, p_kit_partition));
	return out;
}

}
