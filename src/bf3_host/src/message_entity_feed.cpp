#include "bf3/host/message_entity_feed.h"

#include "bf3/core/gameplay/logic_types.h"
#include "bf3/host/logic_screen_effects.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace bf3::host {

namespace gp = core::gameplay;

namespace {

std::string text_field(const core::EbxInstance &p_instance, std::string_view p_field) {
	const std::optional<core::EbxValue> v = p_instance.get(p_field);
	if (!v) {
		return std::string();
	}
	if (const std::optional<std::string_view> s = v->as_str()) {
		return std::string(*s);
	}
	const std::optional<std::string_view> e = v->enum_name();
	return e ? std::string(*e) : std::string();
}

float float_field(const core::EbxInstance &p_instance, std::string_view p_field, float p_default) {
	const std::optional<core::EbxValue> v = p_instance.get(p_field);
	if (!v) {
		return p_default;
	}
	if (const std::optional<float> f = v->as_f32(); f && std::isfinite(*f)) {
		return *f;
	}
	const std::optional<double> d = v->as_f64();
	return d && std::isfinite(*d) && std::fabs(*d) < 1e9 ? float(*d) : p_default;
}

bool bool_field(const core::EbxInstance &p_instance, std::string_view p_field, bool p_default) {
	const std::optional<core::EbxValue> v = p_instance.get(p_field);
	const std::optional<bool> b = v ? v->as_bool() : std::nullopt;
	return b.value_or(p_default);
}

}

UiMessageEntityType message_entity_type_of(std::string_view p_enum_name) {
	constexpr std::string_view kPrefix = "UIMessageEntityType_";
	if (p_enum_name.starts_with(kPrefix)) {
		p_enum_name.remove_prefix(kPrefix.size());
	}
	if (p_enum_name == "Message") {
		return UiMessageEntityType::Message;
	}
	if (p_enum_name == "Subtitle") {
		return UiMessageEntityType::Subtitle;
	}
	if (p_enum_name == "OutOfBounds") {
		return UiMessageEntityType::OutOfBounds;
	}
	if (p_enum_name == "LogLines") {
		return UiMessageEntityType::LogLines;
	}
	if (p_enum_name == "Tooltip") {
		return UiMessageEntityType::Tooltip;
	}
	if (p_enum_name == "FailState") {
		return UiMessageEntityType::FailState;
	}
	return UiMessageEntityType::Unknown;
}

core::ui::HudMessageSource message_entity_source(UiMessageEntityType p_type) {
	switch (p_type) {
		case UiMessageEntityType::Message:
			return core::ui::HudMessageSource::Game;
		case UiMessageEntityType::Subtitle:
			return core::ui::HudMessageSource::Subtitle;
		case UiMessageEntityType::OutOfBounds:
			return core::ui::HudMessageSource::OutOfBounds;
		case UiMessageEntityType::LogLines:
			return core::ui::HudMessageSource::LogLines;
		case UiMessageEntityType::Tooltip:
			return core::ui::HudMessageSource::Tooltip;
		case UiMessageEntityType::FailState:
			return core::ui::HudMessageSource::FailState;
		default:
			return core::ui::HudMessageSource::None;
	}
}

MessageEntityFeed MessageEntityFeed::bind(const core::EbxResolver &p_db, const gp::LogicGraph &p_graph) {
	std::vector<MessageEntityDef> entities;
	for (const uint32_t n : p_graph.nodes_of_type(gp::LogicTypeId::Message)) {
		MessageEntityDef d;
		d.node = n;
		if (const std::optional<core::EbxInstance> inst = logic_node_instance(p_db, p_graph, n)) {
			d.message_sid = text_field(*inst, "MessageSid");
			if (const std::optional<core::EbxValue> list = inst->get("AdditionalMessages")) {
				if (const core::OptionalEbxArray array = list->as_array()) {
					for (const core::EbxValue element : *array) {
						if (const std::optional<std::string_view> s = element.as_str(); s && !s->empty()) {
							d.additional_messages.emplace_back(*s);
						}
					}
				}
			}
			d.type_name = text_field(*inst, "MessageType");
			d.type = message_entity_type_of(d.type_name);
			d.display_time = float_field(*inst, "DisplayTime", 0.0f);
			d.entry_input_action = text_field(*inst, "EntryInputAction");
			d.enabled = bool_field(*inst, "Enabled", true);
		} else {
			d.type = UiMessageEntityType::Unknown;
		}
		entities.push_back(std::move(d));
	}
	return from_entities(std::move(entities));
}

MessageEntityFeed MessageEntityFeed::from_entities(std::vector<MessageEntityDef> p_entities) {
	MessageEntityFeed out;
	out.entities_ = std::move(p_entities);
	std::sort(out.entities_.begin(), out.entities_.end(),
			[](const MessageEntityDef &a, const MessageEntityDef &b) { return a.node < b.node; });
	out.stats_.nodes = out.entities_.size();
	for (const MessageEntityDef &d : out.entities_) {
		if (d.enabled) {
			++out.stats_.enabled_nodes;
		}
		if (d.type == UiMessageEntityType::Unknown) {
			++out.stats_.unknown_types;
		}
	}
	return out;
}

std::vector<std::pair<uint32_t, int32_t>> MessageEntityFeed::watch_ports() const {
	std::vector<std::pair<uint32_t, int32_t>> out;
	out.reserve(entities_.size());
	for (const MessageEntityDef &d : entities_) {
		out.emplace_back(d.node, kMessageEntitySendPort);
	}
	return out;
}

const MessageEntityDef *MessageEntityFeed::entity(uint32_t p_node) const {
	const auto it = std::lower_bound(entities_.begin(), entities_.end(), p_node,
			[](const MessageEntityDef &a, uint32_t b) { return a.node < b; });
	return it != entities_.end() && it->node == p_node ? &*it : nullptr;
}

// INFERRED: AdditionalMessages adds one record per SID after MessageSid, each for DisplayTime; the field's exact
// use is a guess. Settle: a note on AdditionalMessages.
bool MessageEntityFeed::event(uint32_t p_node, int32_t p_port, sim::Tick p_tick) {
	if (p_port != kMessageEntitySendPort) {
		return false;
	}
	const MessageEntityDef *d = entity(p_node);
	if (d == nullptr) {
		return false;
	}
	++stats_.sends;
	if (!d->enabled) {
		++stats_.ignored_disabled;
		return true;
	}
	const uint32_t index = uint32_t(d - entities_.data());
	const auto push = [&](std::string_view p_sid) {
		if (p_sid.empty()) {
			return;
		}
		MessageEntityRecord r;
		r.node = d->node;
		r.entity = index;
		r.sid = std::string(p_sid);
		r.source = message_entity_source(d->type);
		r.display_s = d->display_time;
		r.remaining_s = d->display_time;
		r.shown_tick = p_tick;
		r.serial = next_serial_++;
		active_.push_back(r);
		++stats_.shown;
		if (shown_.size() >= kMessageEntityShownCapacity) {
			const size_t drop = kMessageEntityShownCapacity / 2;
			shown_.erase(shown_.begin(), shown_.begin() + ptrdiff_t(drop));
			first_ += drop;
			stats_.trimmed += drop;
		}
		shown_.push_back(std::move(r));
	};
	push(d->message_sid);
	for (const std::string &sid : d->additional_messages) {
		push(sid);
	}
	return true;
}

// INFERRED: the record's message object payload is not carried by the logic runtime's event output.
// Settle: a note on logic event payload objects.
size_t MessageEntityFeed::step(float p_dt_s, sim::logic::LogicRuntime &r_runtime) {
	const float dt = std::isfinite(p_dt_s) && p_dt_s > 0.0f ? p_dt_s : 0.0f;
	for (MessageEntityRecord &r : active_) {
		if (r.remaining_s > 0.0f) {
			r.remaining_s -= dt;
		}
	}
	std::vector<MessageEntityRecord> expired;
	active_.erase(std::remove_if(active_.begin(), active_.end(),
						  [&](const MessageEntityRecord &r) {
							  if (r.remaining_s > 0.0f) {
								  return false;
							  }
							  expired.push_back(r);
							  return true;
						  }),
			active_.end());
	for (const MessageEntityRecord &r : expired) {
		++stats_.expired;
		if (!r_runtime.force_event(r.node, kMessageEntityExpiredPort).ok()) {
			++stats_.raise_failures;
		}
	}
	return expired.size();
}

void MessageEntityFeed::reset() {
	active_.clear();
}

std::span<const MessageEntityRecord> MessageEntityFeed::since(uint64_t p_cursor) const {
	const uint64_t from = std::max(p_cursor, first_);
	if (from >= end()) {
		return {};
	}
	return std::span<const MessageEntityRecord>(shown_).subspan(size_t(from - first_));
}

}
