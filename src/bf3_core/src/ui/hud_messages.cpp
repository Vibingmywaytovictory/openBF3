#include "bf3/core/ui/hud_messages.h"

#include "ui_ebx.h"

#include "bf3/core/ui/text_db.h"

#include <algorithm>
#include <cmath>

namespace bf3::core::ui {

namespace {

struct InfoField {
	HudMessageSource source;
	std::string_view field;
};

constexpr std::array<InfoField, 12> kInfoFields{ {
		{ HudMessageSource::Kill, "KillMessageInfo" },
		{ HudMessageSource::LocalKill, "LocalKillMessageInfo" },
		{ HudMessageSource::Score, "ScoreMessageInfo" },
		{ HudMessageSource::ScoreMinor, "ScoreMinorMessageInfo" },
		{ HudMessageSource::ScoreMajor, "ScoreMajorMessageInfo" },
		{ HudMessageSource::Game, "GameMessageInfo" },
		{ HudMessageSource::Reward, "RewardMessageInfo" },
		{ HudMessageSource::ServerAdminYell, "ServerAdminYellMessageInfo" },
		{ HudMessageSource::Subtitle, "SubtitleMessageInfo" },
		{ HudMessageSource::OutOfBounds, "OutOfBoundsMessageInfo" },
		{ HudMessageSource::LogLines, "LogLinesMessageInfo" },
		{ HudMessageSource::Tooltip, "TooltipMessageInfo" },
} };

std::string localised(const HudClientState &p_client, uint32_t p_hash) {
	return p_hash != 0 && p_client.localise_hash ? p_client.localise_hash(p_hash) : std::string();
}

}

std::string hud_player_name(const HudModel &p_model, uint8_t p_player) {
	if (p_player >= p_model.players.size()) {
		return {};
	}
	return hud_string(p_model.players[p_player].name);
}

Result<HudMessageCompData> read_hud_message_comp(const EbxResolver &p_db) {
	const EbxPartition *part = p_db.partition_by_name(kUiMessageCompPartition);
	if (part == nullptr) {
		return make_error("hud messages: no partition " + std::string(kUiMessageCompPartition));
	}
	const EbxInstance root = part->primary();
	if (!root.is_a("UIMessageCompData")) {
		return make_error("hud messages: " + std::string(kUiMessageCompPartition) + " is a " + std::string(root.type_name()));
	}
	HudMessageCompData out;
	for (const InfoField &f : kInfoFields) {
		const std::optional<EbxStruct> s = detail::sub(root.data(), f.field);
		if (!s) {
			return make_error("hud messages: UIMessageCompData has no " + std::string(f.field));
		}
		HudMessageInfo &i = out.info[size_t(f.source)];
		const std::optional<EbxValue> q = s->get("MessageQueueSize");
		i.queue_size = q ? q->as_i32().value_or(0) : 0;
		i.normal_seconds = detail::f32_or(*s, "NormalMessageTime", 0.0f);
		i.short_seconds = detail::f32_or(*s, "ShortMessageTime", 0.0f);
		const std::optional<EbxValue> t = s->get("RowTypeName");
		i.row_type = std::string(t ? t->as_str().value_or(std::string_view()) : std::string_view());
		if (i.row_type.empty() || i.queue_size <= 0) {
			return make_error("hud messages: " + std::string(f.field) + " has no row type or queue");
		}
	}
	out.info[size_t(HudMessageSource::ScoreAggregation)].row_type = "ScoreAggregation";
	out.score_aggregate_time = detail::f32_or(root.data(), "ScoreAggregateTime", 0.0f);
	// INFERRED: FailStateMessage is one UIMessageCompData source with no MessageInfo in the install, so it has no row.
	// Settle: a note on the FailStateMessage row type and queue.
	return out;
}

Result<HudDamageIndicatorCompData> read_hud_damage_indicator_comp(const EbxResolver &p_db) {
	const EbxPartition *part = p_db.partition_by_name(kUiDamageIndicatorCompPartition);
	if (part == nullptr) {
		return make_error("hud damage indicator: no partition " + std::string(kUiDamageIndicatorCompPartition));
	}
	const EbxInstance root = part->primary();
	if (!root.is_a("UIDamageIndicatorCompData")) {
		return make_error("hud damage indicator: " + std::string(kUiDamageIndicatorCompPartition) + " is a " + std::string(root.type_name()));
	}
	HudDamageIndicatorCompData out;
	out.max_update_time = detail::f32_or(root.data(), "MaxUpdateTime", 0.0f);
	const std::optional<EbxValue> ups = root.data().get("UpdatesPerSecond");
	out.updates_per_second = ups ? ups->as_i32().value_or(0) : 0;
	if (!(out.max_update_time > 0.0f)) {
		return make_error("hud damage indicator: no MaxUpdateTime");
	}
	return out;
}

// INFERRED: the Angle frame is the bearing clockwise from the view heading plus 1, read off the indicator sprite's
// rotation per frame. Settle: a note on UIDamageIndicatorComp's Angle.
int32_t hud_damage_angle_frame(float p_view_heading_deg, float p_bearing_deg) {
	if (!std::isfinite(p_view_heading_deg) || !std::isfinite(p_bearing_deg)) {
		return 1;
	}
	const double cw = std::fmod(double(p_bearing_deg) - double(p_view_heading_deg), 360.0);
	const int32_t deg = int32_t(std::lround(cw < 0.0 ? cw + 360.0 : cw)) % 360;
	return deg + 1;
}

void HudDamageIndicatorComp::update(const HudModel &p_model, double p_now_s) {
	const double now = std::isfinite(p_now_s) ? p_now_s : 0.0;
	// INFERRED: a positive UpdatesPerSecond caps the refresh rate; notes R5-UI2 D only guesses this.
	// Settle: a note on the UI component update scheduler.
	if (data_.updates_per_second > 0) {
		if (now < next_update_s_ && now >= next_update_s_ - 1.0 / double(data_.updates_per_second)) {
			return;
		}
		next_update_s_ = now + 1.0 / double(data_.updates_per_second);
	}
	for (Source &s : sources_) {
		s.fresh = false;
	}
	// INFERRED: one indicator source per shooter, dropped MaxUpdateTime after its last hit, newest first.
	// Settle: a note on UIDamageIndicatorComp's source list.
	const HudDamageFeed &f = p_model.damage;
	if (f.newest_serial < last_serial_) {
		last_serial_ = 0;
	}
	const uint32_t first = std::max(last_serial_ + 1, f.newest_serial >= f.hits.size() ? f.newest_serial - uint32_t(f.hits.size()) + 1 : 1u);
	for (uint32_t serial = first; serial <= f.newest_serial && serial != 0; ++serial) {
		const HudDamageHit &h = f.hits[serial % f.hits.size()];
		if (h.serial != serial) {
			continue;
		}
		++hits_seen_;
		auto it = std::find_if(sources_.begin(), sources_.end(), [&](const Source &s) { return s.shooter == h.shooter; });
		if (it == sources_.end()) {
			sources_.push_back(Source{});
			it = sources_.end() - 1;
		}
		it->shooter = h.shooter;
		it->bearing_deg = h.bearing_deg;
		it->damage = h.damage;
		it->last_hit_s = now;
		it->fresh = true;
	}
	last_serial_ = f.newest_serial;
	sources_.erase(std::remove_if(sources_.begin(), sources_.end(), [&](const Source &s) { return now - s.last_hit_s >= double(data_.max_update_time); }),
			sources_.end());
	std::stable_sort(sources_.begin(), sources_.end(), [](const Source &a, const Source &b) { return a.last_hit_s > b.last_hit_s; });
	if (sources_.size() > kHudDamageIndicators) {
		sources_.resize(kHudDamageIndicators);
	}
	As2Value list = As2Value::array();
	for (const Source &s : sources_) {
		As2Value e = As2Value::object();
		e.set("Angle", As2Value::of(hud_damage_angle_frame(p_model.soldier.compass_angle, s.bearing_deg)));
		// INFERRED: Scale is the hit's damage, held to 0..100. Settle: a note on UIDamageIndicatorComp's Scale.
		e.set("Scale", As2Value::of(double(std::clamp(s.damage, 0.0f, 100.0f))));
		e.set("New", As2Value::of(s.fresh));
		list.push(std::move(e));
	}
	list_ = std::move(list);
}

HudMessageSource hud_message_source(int32_t p_data_key) {
	for (const HudMessageKey &k : kHudMessageKeys) {
		if (k.data_key == p_data_key) {
			return k.source;
		}
	}
	for (const HudMessageKey &k : kHudMessageDataKeys) {
		if (k.data_key == p_data_key) {
			return k.source;
		}
	}
	return HudMessageSource::None;
}

std::string hud_format_text(std::string_view p_format, std::span<const std::string> p_args) {
	std::string out;
	size_t i = 0;
	while (i < p_format.size()) {
		const char c = p_format[i];
		if (c == '{') {
			const size_t close = p_format.find('}', i);
			if (close != std::string_view::npos && close > i + 1 && p_format[i + 1] >= '0' && p_format[i + 1] <= '9') {
				size_t at = i + 1;
				size_t index = 0;
				while (at < close && p_format[at] >= '0' && p_format[at] <= '9') {
					index = index * 10 + size_t(p_format[at] - '0');
					++at;
				}
				if (at == close || p_format[at] == ':') {
					if (index < p_args.size()) {
						out += p_args[index];
					}
					i = close + 1;
					continue;
				}
			}
		}
		out += c;
		++i;
	}
	return out;
}

int32_t hud_relation(const HudModel &p_model, uint8_t p_player) {
	if (p_player >= p_model.players.size()) {
		return kHudRelationEnemy;
	}
	// INFERRED: the squad colour marks the local player and his squad mates. Settle: retail footage of an own kill.
	if (p_player == p_model.local_player) {
		return kHudRelationSquad;
	}
	const HudPlayer &p = p_model.players[p_player];
	if (p_model.local_player < p_model.players.size()) {
		const HudPlayer &me = p_model.players[p_model.local_player];
		if (me.squad != 0 && p.squad == me.squad && p.team == me.team) {
			return kHudRelationSquad;
		}
	}
	return p.team != 0 && p.team == p_model.local_team ? kHudRelationFriendly : kHudRelationEnemy;
}

As2Value HudMessageComp::kill_value(const HudModel &p_model, const HudClientState &p_client, const HudKill &p_kill, bool p_local) const {
	const bool no_killer = p_kill.suicide || p_kill.killer >= p_model.players.size();
	As2Value v = As2Value::object();
	v.set("KillerColor", As2Value::of(no_killer ? kHudRelationEnemy : hud_relation(p_model, p_kill.killer)));
	v.set("VictimColor", As2Value::of(hud_relation(p_model, p_kill.victim)));
	if (no_killer) {
		v.set("Text", As2Value::of(std::string(kHudKillsIsNoSid)));
	} else {
		const std::string weapon = localised(p_client, p_kill.weapon_name_sid_hash);
		const std::string format = localised(p_client, kHudKillWeaponFormatHash);
		v.set("Text", As2Value::of(weapon.empty() ? std::string() : hud_format_text(format, std::span<const std::string>(&weapon, 1))));
		v.set("KillerName", As2Value::of(hud_player_name(p_model, p_kill.killer)));
	}
	v.set("VictimName", As2Value::of(hud_player_name(p_model, p_kill.victim)));
	v.set("HeadShot", As2Value::of(p_kill.headshot));
	if (p_local) {
		v.set("IsLocalPlayer", As2Value::of(p_kill.victim == p_model.local_player));
	} else {
		v.set("TeamKill", As2Value::of(p_kill.team_kill && !no_killer && p_kill.killer == p_model.local_player));
	}
	return v;
}

void HudMessageComp::add(HudMessageSource p_source, As2Value p_value, double p_now_s, double p_seconds) {
	const HudMessageInfo &info = data_.of(p_source);
	Queue &q = queues_[size_t(p_source)];
	size_t alive = 0;
	for (const Row &r : q.rows) {
		alive += r.removing ? 0 : 1;
	}
	// INFERRED: a full queue cuts its oldest live row to ShortMessageTime; a negative NormalMessageTime never expires.
	// Settle: a note on UIMessageComp's queue overflow and expiry.
	if (info.queue_size > 0 && alive >= size_t(info.queue_size)) {
		for (Row &r : q.rows) {
			if (!r.removing) {
				r.expires_s = std::min(r.expires_s, p_now_s + double(std::max(info.short_seconds, 0.0f)));
				break;
			}
		}
	}
	Row row;
	row.id = ++next_id_;
	// INFERRED: a caller-supplied time (a message entity's DisplayTime) replaces the component's NormalMessageTime.
	// Settle: a note on the HUD message sink's time parameter.
	const double seconds = p_seconds >= 0.0 ? p_seconds : double(info.normal_seconds);
	row.expires_s = seconds < 0.0 ? INFINITY : p_now_s + seconds;
	row.value = As2Value::object();
	row.value.set("Id", As2Value::of(row.id));
	row.value.set("Type", As2Value::of(info.row_type));
	row.value.set("Value", std::move(p_value));
	q.rows.push_back(std::move(row));
	q.added++;
}

// INFERRED: a logic message row carries its localized text as Value.Text[0] with the entity's DisplayTime.
// Settle: a note on the message sink's descriptor fields and the row's Text shape.
void HudMessageComp::feed_logic(const HudLogicMessageFeed *p_messages, const HudClientState &p_client, double p_now_s) {
	if (p_messages == nullptr) {
		return;
	}
	const HudLogicMessageFeed &f = *p_messages;
	if (f.newest_serial < logic_serial_) {
		logic_serial_ = 0;
	}
	const uint32_t first = std::max(logic_serial_ + 1, f.newest_serial >= f.rows.size() ? f.newest_serial - uint32_t(f.rows.size()) + 1 : 1u);
	for (uint32_t s = first; s <= f.newest_serial && s != 0; ++s) {
		const HudLogicMessage &e = f.rows[s % f.rows.size()];
		if (e.serial != s) {
			continue;
		}
		if (e.source == 0 || e.source >= uint8_t(HudMessageSource::Count)) {
			++logic_rows_dropped_;
			continue;
		}
		const HudMessageSource source = static_cast<HudMessageSource>(e.source);
		if (data_.of(source).row_type.empty() || data_.of(source).queue_size <= 0) {
			++logic_rows_dropped_;
			continue;
		}
		As2Value v = As2Value::object();
		v.set("Text", As2Value::array({ As2Value::of(localised(p_client, e.sid_hash)) }));
		add(source, std::move(v), p_now_s, double(e.seconds));
	}
	logic_serial_ = f.newest_serial;
}

// INFERRED: an expired row is published once with RemoveFlag 1 and dropped on the next update.
// Settle: a note on UIMessageComp's RemoveFlag order.
void HudMessageComp::expire(HudMessageSource p_source, double p_now_s) {
	Queue &q = queues_[size_t(p_source)];
	q.rows.erase(std::remove_if(q.rows.begin(), q.rows.end(), [&](const Row &r) { return r.removing && r.removed_at < updates_; }), q.rows.end());
	for (Row &r : q.rows) {
		if (!r.removing && r.expires_s <= p_now_s) {
			r.removing = true;
			r.removed_at = updates_;
		}
	}
}

void HudMessageComp::publish(HudMessageSource p_source) {
	Queue &q = queues_[size_t(p_source)];
	As2Value list = As2Value::array();
	for (const Row &r : q.rows) {
		As2Value e = r.value;
		e.set("RemoveFlag", As2Value::of(r.removing ? 1 : 0));
		list.push(std::move(e));
	}
	q.list = std::move(list);
}

// STAND-IN: the queues update on every call; UIMessageCompData's UpdatesPerSecond is not applied.
// Settle: a note on the UI component update scheduler.
void HudMessageComp::update(const HudModel &p_model, const HudClientState &p_client, double p_now_s,
		const HudLogicMessageFeed *p_logic_messages) {
	++updates_;
	const double now = std::isfinite(p_now_s) ? p_now_s : 0.0;
	const auto feed = [&](HudMessageSource p_source, const HudKillFeed &p_feed, bool p_local) {
		Queue &q = queues_[size_t(p_source)];
		if (p_feed.newest_serial < q.last_serial) {
			q.last_serial = 0;
		}
		const uint32_t first = std::max(q.last_serial + 1, p_feed.newest_serial >= p_feed.lines.size() ? p_feed.newest_serial - uint32_t(p_feed.lines.size()) + 1 : 1u);
		for (uint32_t s = first; s <= p_feed.newest_serial && s != 0; ++s) {
			const HudKill &k = p_feed.lines[s % p_feed.lines.size()];
			if (k.serial == s) {
				add(p_source, kill_value(p_model, p_client, k, p_local), now);
			}
		}
		q.last_serial = p_feed.newest_serial;
	};
	constexpr std::array<HudMessageSource, 3> kQueues{ HudMessageSource::Kill, HudMessageSource::LocalKill, HudMessageSource::Score };
	for (const HudMessageSource src : kQueues) {
		expire(src, now);
	}
	feed(HudMessageSource::Kill, p_model.messages.kill_message, false);
	feed(HudMessageSource::LocalKill, p_model.messages.local_kill_message, true);
	const HudScoreFeed &scores = p_model.messages.score_message;
	if (scores.newest_serial < score_serial_) {
		score_serial_ = 0;
	}
	const uint32_t first = std::max(score_serial_ + 1, scores.newest_serial >= scores.events.size() ? scores.newest_serial - uint32_t(scores.events.size()) + 1 : 1u);
	for (uint32_t s = first; s <= scores.newest_serial && s != 0; ++s) {
		const HudScoreEvent &e = scores.events[s % scores.events.size()];
		if (e.serial != s) {
			continue;
		}
		As2Value v = As2Value::object();
		v.set("Text", As2Value::of(localised(p_client, e.sid_hash)));
		v.set("Score", As2Value::of(e.points));
		add(HudMessageSource::Score, std::move(v), now);
		// INFERRED: ScoreAggregation is the sum of the points, reset ScoreAggregateTime after the last score.
		// Settle: a note on UIMessageComp's ScoreAggregation value.
		if (now >= aggregate_until_s_) {
			aggregate_sum_ = 0;
		}
		aggregate_sum_ += e.points;
		aggregate_until_s_ = now + double(data_.score_aggregate_time);
		aggregate_ = As2Value::of(aggregate_sum_);
	}
	score_serial_ = scores.newest_serial;
	if (aggregate_.defined() && aggregate_sum_ != 0 && now >= aggregate_until_s_) {
		aggregate_sum_ = 0;
		aggregate_ = As2Value::of(0);
	}
	feed_logic(p_logic_messages, p_client, now);
	for (size_t i = 0; i < size_t(HudMessageSource::Count); ++i) {
		const HudMessageSource src = static_cast<HudMessageSource>(i);
		expire(src, now);
		publish(src);
	}
}

}
