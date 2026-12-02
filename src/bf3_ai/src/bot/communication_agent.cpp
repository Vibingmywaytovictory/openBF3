// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CommunicationAgent.cpp @c47317b
#include "bf3/ai/bot/communication_agent.h"

#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/main/communication_hub.h"

namespace bf3::ai {

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CommunicationAgent.cpp @c47317b (callForMedic skips aircraft over 3 m/s,
// calls below 0.5, else 0.75, weapon types 1 and 3 heal; honkHorn and shutOffHorn wait 20, 5 and 2 s).
constexpr float kAirborneSpeed = 3.0f;
constexpr float kWoundedSoldier = 0.5f;
constexpr float kWoundedVehicle = 0.75f;
constexpr int kHealWeaponType = 1;
constexpr int kRepairWeaponType = 3;
constexpr double kHornHoldSeconds = 2.0;
constexpr float kHornAiSeconds = 20.0f;
constexpr float kHornHumanSeconds = 5.0f;

}

// STAND-IN: the call for a medic takes modifier 1 and bb.call_s for its send period and time to live; the pin reads
// each type's settings through its voice. Settle: radio settings from BF3 data.
bool CallRadioVoices::settings(int p_type, RadioMessageSettings &r_settings) const {
	if (p_type == kRadioCallForMedic) {
		r_settings = RadioMessageSettings{ p_type, 1.0f, call_seconds_, call_seconds_ };
		return true;
	}
	// WHY: no reader takes a reply's modifier, so it keeps the settings' 1.0; a host without reply timings voices none.
	if ((p_type == kRadioPositionAcknowledged || p_type == kRadioPositionUnreachable ||
				p_type == kRadioAttackAccepted || p_type == kRadioDefendAccepted || p_type == kRadioMoveAccepted) &&
			reply_.time_to_live > 0.0f) {
		r_settings = RadioMessageSettings{ p_type, 1.0f, reply_.time_to_live, reply_.send_period };
		return true;
	}
	return false;
}

CommunicationAgent::CommunicationAgent(const RadioVoices &p_voices, RadioComm &r_hub) : voices_(p_voices), hub_(r_hub) {
	for (size_t type = 0; type < kRadioMessageTypes; ++type) {
		RadioMessageSettings s;
		if (voices_.settings(int(type), s)) {
			receive_time_to_live_[type] = s.receive_time_to_live;
			max_send_period_[type] = s.max_send_period;
		}
	}
	reset();
}

void CommunicationAgent::reset() {
	blocked_until_.fill(0.0);
	for (std::list<ReceivedRadioMessage> &inbox : received_) {
		inbox.clear();
	}
	pending_.clear();
	queue_ = {};
	last_poll_time_ = 0.0;
	last_horn_honk_time_ = 0.0;
	honked_at_ = 0.0;
}

void CommunicationAgent::update(double p_now, int p_player, int p_side) {
	clear_out_old_messages(p_now);
	if (p_now < last_poll_time_) {
		last_poll_time_ = p_now;
	}
	if (p_now - last_poll_time_ > 1.0) {
		last_poll_time_ = p_now;
		poll_for_radio_message(p_now, p_player, p_side);
	}
}

// STAND-IN: a bot without an owner skips sendCommunicationAgentMessages, as the host attaches none and its behaviours
// queue the call for a medic. Settle: attach the bot as owner and drop the behaviours' call.
void CommunicationAgent::poll_for_radio_message(double p_now, int p_player, int p_side) {
	if (owner_ != nullptr) {
		send_communication_agent_messages(p_now, p_side);
	}
	RadioMessage message;
	while (peek_radio_message(message) && !wait_with_sending_message(message, p_now)) {
		post_event(message, p_player, p_side);
		dequeue_radio_message(message);
	}
}

void CommunicationAgent::clear_out_old_messages(double p_now) {
	for (size_t type = 0; type < kRadioMessageTypes; ++type) {
		if (blocked_until_[type] < p_now) {
			blocked_until_[type] = 0.0;
		}
		std::list<ReceivedRadioMessage> &inbox = received_[type];
		auto it = inbox.begin();
		while (it != inbox.end() && p_now < it->time + double(receive_time_to_live_[type])) {
			++it;
		}
		inbox.erase(it, inbox.end());
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CommunicationAgent.cpp @c47317b (sendCommunicationAgentMessages: the
// call for a medic and the horn shut-off, both on the bot's current equipment).
void CommunicationAgent::send_communication_agent_messages(double p_now, int p_side) {
	const Information *const equipment =
			owner_ != nullptr ? owner_->radio_information(owner_->radio_equipment()) : nullptr;
	// STAND-IN: a bot without equipment Information sends nothing; the pin reads it unguarded. Settle: a host whose
	// every bot equipment carries Information.
	if (equipment == nullptr) {
		return;
	}
	send_call_for_medic(*equipment, p_now, p_side);
	shut_off_horn(*equipment, p_now);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CommunicationAgent.cpp @c47317b (sendCallForMedic: a wounded primary,
// not airborne nor a fast aircraft, without a healing weapon calls type 3 on channel 0, a vehicle type 4 on 6).
void CommunicationAgent::send_call_for_medic(const Information &p_equipment, double p_now, int p_side) {
	const Information *const primary =
			owner_ != nullptr ? owner_->radio_information(p_equipment.primary_object(p_side)) : nullptr;
	const IPIMobile *const mobile = primary != nullptr ? primary->mobile() : nullptr;
	bool skip = false;
	if ((owner_ != nullptr && owner_->radio_air_born()) ||
			(primary != nullptr && primary->is_of_type(InformationType::Air) && mobile != nullptr &&
					mobile->speed_magnitude() > kAirborneSpeed)) {
		skip = true;
	}
	if (!p_equipment.is_primary() || skip) {
		return;
	}
	const IPIPhysical *const physical = p_equipment.physical();
	// STAND-IN: equipment without a physical part calls nobody; the pin reads it unguarded. Settle: every equipment
	// Information carrying a physical part.
	if (physical == nullptr) {
		return;
	}
	const float health = physical->health();
	const int strength_type = physical->strength_type();
	const float threshold = strength_type == 0 ? kWoundedSoldier : kWoundedVehicle;
	if (!(0.0f < health && health < threshold)) {
		return;
	}
	const IPIArmament *const armament = p_equipment.armament();
	const WeaponInfoManager *const weapons = p_equipment.context().weapons;
	if (armament != nullptr && weapons != nullptr) {
		for (const uint32_t carried : armament->weapons()) {
			const WeaponInfo *const weapon = weapons->information(carried);
			if (weapon != nullptr) {
				const int type = weapon->weapon_type();
				if ((type == kHealWeaponType || type == kRepairWeaponType) &&
						float(weapon->strength(strength_type)) > 0.0f) {
					return;
				}
			}
		}
	}
	call_for_medic(p_now, strength_type == 0);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CommunicationAgent.cpp @c47317b (setSeenNewEnemy: the hub hears the
// enemy's object from this bot's player and side).
void CommunicationAgent::set_seen_new_enemy(const Information &p_enemy, int p_player, int p_side) {
	if (spot_hub_ != nullptr && p_enemy.ai_object() != nullptr) {
		spot_hub_->enemy_spotted_by_ai(p_player, *p_enemy.ai_object(), p_side);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CommunicationAgent.cpp @c47317b (shutOffHorn: horn-capable equipment
// releases fire 2 s after the last horn).
void CommunicationAgent::shut_off_horn(const Information &p_equipment, double p_now) {
	if (!p_equipment.is_of_type(InformationType::HasCarHorn)) {
		return;
	}
	if (owner_ != nullptr && p_now - last_horn_honk_time_ > kHornHoldSeconds) {
		owner_->radio_input(PlayerInputMap::Fire, 0.0f);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CommunicationAgent.cpp @c47317b (honkHorn: 20 s towards an AI player and
// 5 s towards a human since the last horn; a horn presses fire, else radio 11; a bot soldier target hears the time).
void CommunicationAgent::honk_horn(const Information *p_target, double p_now, int p_player, int p_side) {
	if (p_target == nullptr || owner_ == nullptr) {
		return;
	}
	const int target_player = p_target->player_id();
	bool is_ai = false;
	if (!owner_->radio_player_is_ai(target_player, is_ai)) {
		return;
	}
	const float interval = is_ai ? kHornAiSeconds : kHornHumanSeconds;
	if (double(interval) > p_now - last_horn_honk_time_) {
		return;
	}
	const Information *const equipment = owner_->radio_information(owner_->radio_equipment());
	if (equipment != nullptr && equipment->is_of_type(InformationType::HasCarHorn)) {
		owner_->radio_input(PlayerInputMap::Fire, 1.0f);
	} else {
		send_immediately(kRadioHorn, kRadioChannelVehicle, kRadioSquadPriority, target_player, p_now, p_player, p_side);
	}
	last_horn_honk_time_ = p_now;
	if (!p_target->is_of_type(InformationType::Soldier) || p_target->ai_object() == nullptr) {
		return;
	}
	if (CommunicationAgent *const horned = owner_->radio_bot_agent(*p_target->ai_object())) {
		horned->honked_at_ = p_now;
	}
}

void CommunicationAgent::call_for_medic(double p_now, bool p_infantry) {
	if (p_infantry) {
		enqueue_radio_message(kRadioCallForMedic, kRadioChannelInfantry, kRadioCallPriority, 0.0f, -1, p_now);
	} else {
		enqueue_radio_message(kRadioCallForRepair, kRadioChannelVehicle, kRadioCallPriority, 0.0f, 0, p_now);
	}
}

void CommunicationAgent::receive_radio_message(
		const RadioMessageSettings &p_settings, int p_sender, bool p_unconfirmable, double p_now) {
	const int type = p_settings.type;
	if (type < 0 || size_t(type) >= kRadioMessageTypes) {
		return;
	}
	if (type == 0 || type == 1) {
		std::list<ReceivedRadioMessage> &other = received_[type == 1 ? 0 : 1];
		for (auto it = other.begin(); it != other.end(); ++it) {
			if (it->sender == p_sender) {
				other.erase(it, other.end());
				break;
			}
		}
	}
	std::list<ReceivedRadioMessage> &inbox = received_[size_t(type)];
	for (ReceivedRadioMessage &m : inbox) {
		if (m.sender == p_sender) {
			m.modifier = p_settings.modifier;
			m.confirmed = false;
			m.time = p_now;
			return;
		}
	}
	ReceivedRadioMessage info;
	info.modifier = p_settings.modifier;
	info.sender = p_sender;
	info.time = p_now;
	info.unconfirmable = p_unconfirmable;
	info.type = type;
	inbox.push_back(info);
}

void CommunicationAgent::enqueue_radio_message(
		int p_type, int p_channel, unsigned p_priority, float p_delay, int p_receiver, double p_now) {
	if (p_type < 0 || size_t(p_type) >= kRadioMessageTypes || !(blocked_until_[size_t(p_type)] <= p_now)) {
		return;
	}
	RadioMessage message;
	message.type = p_type;
	message.channel = p_channel;
	message.priority = int(p_priority);
	message.receiver = p_receiver;
	message.send_time = p_now + double(p_delay);
	message.delay = p_delay;
	if (pending_.emplace(p_type, message.send_time).second) {
		queue_.push(message);
	}
	blocked_until_[size_t(p_type)] = p_now + double(max_send_period_[size_t(p_type)]);
}

bool CommunicationAgent::peek_radio_message(RadioMessage &r_out) const {
	if (queue_.empty()) {
		return false;
	}
	r_out = queue_.top();
	return true;
}

bool CommunicationAgent::dequeue_radio_message(RadioMessage &r_out) {
	if (queue_.empty()) {
		return false;
	}
	r_out = queue_.top();
	pending_.erase(r_out.type);
	queue_.pop();
	return true;
}

bool CommunicationAgent::wait_with_sending_message(const RadioMessage &p_message, double p_now) const {
	if (p_message.send_time > p_now) {
		return true;
	}
	const std::list<ReceivedRadioMessage> &inbox = received_[size_t(p_message.type)];
	if (inbox.empty()) {
		return false;
	}
	const ReceivedRadioMessage &newest = inbox.front();
	return !(double(max_send_period_[size_t(newest.type)]) <= p_now - newest.time);
}

void CommunicationAgent::post_event(const RadioMessage &p_message, int p_player, int p_side) const {
	RadioMessageSettings voice;
	if (!voices_.settings(p_message.type, voice)) {
		return;
	}
	hub_.send_radio_message(p_player, p_side, p_message);
}

void CommunicationAgent::send_immediately(
		int p_type, int p_channel, unsigned p_priority, int p_receiver, double p_now, int p_player, int p_side) const {
	RadioMessage message;
	message.type = p_type;
	message.channel = p_channel;
	message.priority = int(p_priority);
	message.send_time = p_now;
	message.receiver = p_receiver;
	post_event(message, p_player, p_side);
}

bool CommunicationAgent::sent_message(int p_type, double p_now) const {
	return 0.0 > p_now - blocked_until_[size_t(p_type)];
}

float CommunicationAgent::modifier_for_message_type(int p_type) const {
	RadioMessageSettings voice;
	return voices_.settings(p_type, voice) ? voice.modifier : 1.0f;
}

const std::list<ReceivedRadioMessage> &CommunicationAgent::received_messages(int p_type) const {
	return received_[size_t(p_type)];
}

bool CommunicationAgent::received_message(ReceivedRadioMessage &r_out, int p_type, int p_sender) const {
	for (const ReceivedRadioMessage &m : received_[size_t(p_type)]) {
		if (m.sender == p_sender) {
			r_out = m;
			return true;
		}
	}
	return false;
}

bool CommunicationAgent::received_message_exists(int p_type, int p_sender) const {
	for (const ReceivedRadioMessage &m : received_[size_t(p_type)]) {
		if (p_sender == -1 || m.sender == p_sender) {
			return true;
		}
	}
	return false;
}

bool CommunicationAgent::general_confirm_received_message(int p_type) {
	bool confirmed = false;
	for (ReceivedRadioMessage &m : received_[size_t(p_type)]) {
		if (!m.confirmed && !m.unconfirmable) {
			m.confirmed = true;
			confirmed = true;
		}
	}
	return confirmed;
}

bool CommunicationAgent::confirm_received_message(int p_type, int p_sender) {
	bool confirmed = false;
	for (ReceivedRadioMessage &m : received_[size_t(p_type)]) {
		if (m.sender == p_sender && !m.confirmed && !m.unconfirmable) {
			m.confirmed = true;
			confirmed = true;
		}
	}
	return confirmed;
}

bool CommunicationAgent::confirm_received_message(const ReceivedRadioMessage &p_info) {
	for (ReceivedRadioMessage &m : received_[size_t(p_info.type)]) {
		if (m.type == p_info.type && m.sender == p_info.sender && m.time == p_info.time) {
			if (m.confirmed || m.unconfirmable) {
				return false;
			}
			m.confirmed = true;
			return true;
		}
	}
	return false;
}

}
