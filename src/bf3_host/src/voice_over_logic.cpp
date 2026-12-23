#include "bf3/host/voice_over_logic.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace bf3::host {

namespace ca = core::audio;

namespace {

// SOURCE: notes R22-SS-vo checker correction 1 (talk patches use wave parameter 0xB2CBD1BE, radio patches 0x40BEC982).
constexpr uint32_t kWaveParamTalk = 0xB2CBD1BEu;
constexpr uint32_t kWaveParamRadio = 0x40BEC982u;
constexpr double kFloatEps = 1e-6;

double number_of(const VoValue &p_value) {
	switch (p_value.type) {
		case ca::VoValueType::Bool:
			return p_value.b ? 1.0 : 0.0;
		case ca::VoValueType::Int:
			return static_cast<double>(p_value.i);
		case ca::VoValueType::Float:
			return p_value.f;
		default:
			return 0.0;
	}
}

bool is_number(const VoValue &p_value) {
	return p_value.type == ca::VoValueType::Bool || p_value.type == ca::VoValueType::Int || p_value.type == ca::VoValueType::Float;
}

bool values_equal(const VoValue &p_a, const VoValue &p_b) {
	if (p_a.type == ca::VoValueType::Vector && p_b.type == ca::VoValueType::Vector) {
		for (size_t k = 0; k < 4; ++k) {
			if (p_a.v[k] != p_b.v[k]) {
				return false;
			}
		}
		return true;
	}
	if (p_a.type == ca::VoValueType::Object || p_b.type == ca::VoValueType::Object) {
		return p_a.type == p_b.type && p_a.object == p_b.object;
	}
	if (p_a.type == ca::VoValueType::Bool && p_b.type == ca::VoValueType::Bool) {
		return p_a.b == p_b.b;
	}
	if (p_a.type == ca::VoValueType::Int && p_b.type == ca::VoValueType::Int) {
		return p_a.i == p_b.i;
	}
	if (is_number(p_a) && is_number(p_b)) {
		if (p_a.type == ca::VoValueType::Int && p_b.type == ca::VoValueType::Int) {
			return p_a.i == p_b.i;
		}
		return std::fabs(number_of(p_a) - number_of(p_b)) < kFloatEps;
	}
	return p_a.type == p_b.type;
}

bool values_greater(const VoValue &p_a, const VoValue &p_b) {
	if (p_a.type == ca::VoValueType::Vector && p_b.type == ca::VoValueType::Vector) {
		return p_a.v[0] > p_b.v[0] && p_a.v[1] > p_b.v[1] && p_a.v[2] > p_b.v[2] && p_a.v[3] > p_b.v[3];
	}
	if (p_a.type == ca::VoValueType::Object || p_b.type == ca::VoValueType::Object) {
		return false;
	}
	if (is_number(p_a) && is_number(p_b)) {
		if (p_a.type == ca::VoValueType::Int && p_b.type == ca::VoValueType::Int) {
			return p_a.i > p_b.i;
		}
		return number_of(p_a) > number_of(p_b);
	}
	return false;
}

bool compare_values(ca::VoCompareOp p_op, const VoValue &p_a, const VoValue &p_b) {
	const bool eq = values_equal(p_a, p_b);
	const bool gt = values_greater(p_a, p_b);
	switch (p_op) {
		case ca::VoCompareOp::Equals:
			return eq;
		case ca::VoCompareOp::Differs:
			return !eq;
		case ca::VoCompareOp::Greater:
			return gt;
		case ca::VoCompareOp::Less:
			return !gt && !eq;
		case ca::VoCompareOp::GreaterOrEquals:
			return gt || eq;
		case ca::VoCompareOp::LessOrEquals:
			return !gt;
	}
	return false;
}

VoValue default_for(ca::VoValueType p_type) {
	VoValue v;
	v.type = p_type;
	if (p_type == ca::VoValueType::Vector) {
		v.v = { 1.0f, 1.0f, 1.0f, 1.0f };
	}
	return v;
}

double vector_distance(const std::array<float, 4> &p_a, const std::array<float, 4> &p_b) {
	double sum = 0.0;
	for (size_t k = 0; k < 4; ++k) {
		const double d = double(p_a[k]) - double(p_b[k]);
		sum += d * d;
	}
	return std::sqrt(sum);
}

std::string upper(std::string_view p_text) {
	std::string out(p_text);
	for (char &c : out) {
		if (c >= 'a' && c <= 'z') {
			c = static_cast<char>(c - 'a' + 'A');
		}
	}
	return out;
}

uint32_t wave_param_for(const ca::SoundPatchInfo &p_info, const std::string &p_patch) {
	const auto has = [&](uint32_t p_hash) {
		return std::find(p_info.public_parameters.begin(), p_info.public_parameters.end(), p_hash) !=
				p_info.public_parameters.end();
	};
	if (has(kWaveParamRadio)) {
		return kWaveParamRadio;
	}
	if (has(kWaveParamTalk)) {
		return kWaveParamTalk;
	}
	// INFERRED: synthetic or unread patch info falls back to the patch path's radio word; retail patches carry the hash.
	// Settle: patch info read for every synthetic test patch.
	return p_patch.find("radio") != std::string::npos ? kWaveParamRadio : kWaveParamTalk;
}

}

int VoiceOverContext::add_object(VoObject p_object) {
	objects.push_back(std::move(p_object));
	return static_cast<int>(objects.size() - 1);
}

void VoiceOverContext::reset_objects() {
	objects.clear();
	local_player_object = -1;
}

int VoiceOverContext::set_actor(int p_object, const VoActorState &p_actor) {
	if (p_object < 0 || size_t(p_object) >= objects.size()) {
		VoObject fresh;
		fresh.kind = "Person";
		objects.push_back(std::move(fresh));
		p_object = static_cast<int>(objects.size() - 1);
	}
	const auto ensure = [&](int p_id, std::string_view p_kind) {
		if (p_id >= 0 && size_t(p_id) < objects.size()) {
			return p_id;
		}
		VoObject child;
		child.kind = std::string(p_kind);
		objects.push_back(std::move(child));
		return static_cast<int>(objects.size() - 1);
	};
	const int old_weapon = objects[size_t(p_object)].weapon_object;
	const int old_vehicle = objects[size_t(p_object)].vehicle_object;
	const int weapon_id = p_actor.has_weapon ? ensure(old_weapon, "Weapon") : old_weapon;
	const int vehicle_id = p_actor.has_vehicle ? ensure(old_vehicle, "Vehicle") : old_vehicle;
	VoObject &obj = objects[size_t(p_object)];
	obj.kind = "Person";
	obj.labels = p_actor.labels;
	obj.weapon_object = weapon_id;
	obj.vehicle_object = vehicle_id;
	obj.fields.clear();
	VoValue value;
	value.type = ca::VoValueType::Int;
	value.i = p_actor.team;
	obj.fields["TeamId"] = value;
	value.i = p_actor.faction;
	obj.fields["FactionId"] = value;
	if (p_actor.has_position) {
		VoValue pos;
		pos.type = ca::VoValueType::Vector;
		pos.v = std::array<float, 4>{ p_actor.position[0], p_actor.position[1], p_actor.position[2], 0.0f };
		obj.fields["Position"] = pos;
	}
	if (p_actor.has_squad) {
		value.type = ca::VoValueType::Int;
		value.i = p_actor.squad;
		obj.fields["Squad"] = value;
		VoValue leader;
		leader.type = ca::VoValueType::Bool;
		leader.b = p_actor.squad_leader;
		obj.fields["SquadLeader"] = leader;
	}
	if (p_actor.has_health) {
		VoValue health;
		health.type = ca::VoValueType::Float;
		health.f = p_actor.health;
		obj.fields["Health"] = health;
	}
	if (weapon_id >= 0) {
		VoObject &weapon = objects[size_t(weapon_id)];
		weapon.kind = "Weapon";
		weapon.labels = p_actor.weapon_labels;
		weapon.fields.clear();
		if (p_actor.has_ammo) {
			VoValue ammo;
			ammo.type = ca::VoValueType::Int;
			ammo.i = p_actor.ammo;
			weapon.fields["Ammo"] = ammo;
		}
	}
	if (p_actor.has_weapon && weapon_id >= 0) {
		VoValue weapon_ref;
		weapon_ref.type = ca::VoValueType::Object;
		weapon_ref.object = weapon_id;
		obj.fields["CurrentWeapon"] = weapon_ref;
	}
	if (vehicle_id >= 0) {
		VoObject &vehicle = objects[size_t(vehicle_id)];
		vehicle.kind = "Vehicle";
		vehicle.labels = p_actor.vehicle_labels;
		vehicle.fields.clear();
		if (p_actor.has_position) {
			VoValue pos;
			pos.type = ca::VoValueType::Vector;
			pos.v = std::array<float, 4>{ p_actor.position[0], p_actor.position[1], p_actor.position[2], 0.0f };
			vehicle.fields["Position"] = pos;
		}
		if (p_actor.has_health) {
			VoValue health;
			health.type = ca::VoValueType::Float;
			health.f = p_actor.health;
			vehicle.fields["Health"] = health;
		}
	}
	if (p_actor.has_vehicle && vehicle_id >= 0) {
		VoValue vehicle_ref;
		vehicle_ref.type = ca::VoValueType::Object;
		vehicle_ref.object = vehicle_id;
		obj.fields["Vehicle"] = vehicle_ref;
	}
	return p_object;
}

const ca::VoEventDef *VoiceOverManager::find_event(uint32_t p_event_hash) const {
	const auto it = event_first_.find(p_event_hash);
	if (it == event_first_.end()) {
		return nullptr;
	}
	const int32_t asset = it->second.first;
	const int32_t event = it->second.second;
	if (asset < 0 || size_t(asset) >= assets_.size() || event < 0 || size_t(event) >= assets_[size_t(asset)].events.size()) {
		return nullptr;
	}
	return &assets_[size_t(asset)].events[size_t(event)];
}

void VoiceOverManager::init(ca::VoSystem p_system, std::vector<ca::VoAsset> p_assets, VoiceOverPlayback *p_playback) {
	system_ = std::move(p_system);
	assets_ = std::move(p_assets);
	playback_ = p_playback;
	listeners_.clear();
	event_first_.clear();
	items_.clear();
	triggers_.clear();
	intervals_.clear();
	records_.clear();
	record_requests_.clear();
	started_requests_.clear();
	next_record_ = 0;
	item_sequence_ = 0;
	current_record_ = 0;
	generator_state_ = 1973272912ull;
	context_ = VoiceOverContext{};
	stats_ = VoiceOverManagerStats{};
	stats_.assets = assets_.size();
	for (size_t a = 0; a < assets_.size(); ++a) {
		const ca::VoAsset &asset = assets_[a];
		for (size_t e = 0; e < asset.events.size(); ++e) {
			const uint32_t hash = asset.events[e].name_hash;
			event_first_.emplace(hash, std::make_pair(static_cast<int32_t>(a), static_cast<int32_t>(e)));
			++stats_.events_indexed;
		}
		for (size_t f = 0; f < asset.flows.size(); ++f) {
			for (const int32_t root : asset.flows[f].roots) {
				if (root < 0 || size_t(root) >= asset.nodes.size()) {
					continue;
				}
				const ca::VoNode &n = asset.nodes[size_t(root)];
				if (n.kind != ca::VoNodeKind::Event || n.event < 0 || size_t(n.event) >= asset.events.size()) {
					continue;
				}
				const uint32_t hash = asset.events[size_t(n.event)].name_hash;
				listeners_[hash].push_back(Listener{ static_cast<int32_t>(a), static_cast<int32_t>(f), root });
				++stats_.listeners;
			}
		}
	}
}

double VoiceOverManager::roll_100() {
	generator_state_ = (630360016ull * generator_state_) % 2147483647ull;
	if (generator_state_ == 0) {
		generator_state_ = 1;
	}
	const double u = (double((generator_state_ | 128ull) / 128ull) + 1.0) / 16777216.0;
	return 100.0 * u;
}

int VoiceOverManager::draw_index(int p_count) {
	if (p_count <= 1) {
		return 0;
	}
	generator_state_ = (630360016ull * generator_state_) % 2147483647ull;
	if (generator_state_ == 0) {
		generator_state_ = 1;
	}
	return static_cast<int>(generator_state_ % static_cast<uint64_t>(p_count));
}

void VoiceOverManager::stamp_interval(const std::string &p_name) {
	if (!p_name.empty()) {
		intervals_[p_name] = context_.now;
	}
}

bool VoiceOverManager::interval_stamped(const std::string &p_name) const {
	return intervals_.find(p_name) != intervals_.end();
}

double VoiceOverManager::interval_time(const std::string &p_name) const {
	const auto it = intervals_.find(p_name);
	return it == intervals_.end() ? -1.0 : it->second;
}

bool VoiceOverManager::eval_conn(int32_t p_asset, const ca::VoValueConn &p_conn, const VoEventParams &p_params, VoValue &r_out, int p_depth) {
	if (p_asset < 0 || size_t(p_asset) >= assets_.size() || p_depth > 64) {
		return false;
	}
	const ca::VoAsset &asset = assets_[size_t(p_asset)];
	if (p_conn.node < 0 || size_t(p_conn.node) >= asset.nodes.size()) {
		return false;
	}
	const ca::VoNode &node = asset.nodes[size_t(p_conn.node)];
	const bool invert = p_conn.role == ca::VoOutputRole::False;
	switch (node.kind) {
		case ca::VoNodeKind::Constant:
			r_out = default_for(node.value_type);
			if (node.value_type == ca::VoValueType::Bool) {
				r_out.b = node.bool_value;
			} else if (node.value_type == ca::VoValueType::Int) {
				r_out.i = node.int_value;
			} else if (node.value_type == ca::VoValueType::Float) {
				r_out.f = node.float_value;
			} else if (node.value_type == ca::VoValueType::Vector) {
				for (size_t k = 0; k < 4; ++k) {
					r_out.v[k] = node.vector_value[k];
				}
			}
			return true;
		case ca::VoNodeKind::Variable: {
			const auto it = p_params.values.find(node.field);
			if (it != p_params.values.end()) {
				r_out = it->second;
				return true;
			}
			r_out = default_for(node.value_type);
			if (r_out.type == ca::VoValueType::Object) {
				r_out.object = -1;
			}
			return true;
		}
		case ca::VoNodeKind::Global: {
			if (node.field == "LocalPlayer") {
				r_out = VoValue{};
				r_out.type = ca::VoValueType::Object;
				r_out.object = context_.local_player_object;
				return true;
			}
			if (node.field == "LocalPlayerTeamId") {
				r_out = VoValue{};
				r_out.type = ca::VoValueType::Int;
				r_out.i = context_.team_id;
				return true;
			}
			if (node.field == "LocalPlayerFactionId") {
				r_out = VoValue{};
				r_out.type = ca::VoValueType::Int;
				r_out.i = context_.faction_id;
				return true;
			}
			const auto it = context_.named_values.find(node.field);
			if (it != context_.named_values.end()) {
				r_out = it->second;
				return true;
			}
			r_out = default_for(node.value_type);
			return true;
		}
		case ca::VoNodeKind::Info: {
			VoValue object_value;
			r_out = default_for(node.value_type);
			if (node.value_type == ca::VoValueType::Object) {
				r_out.object = -1;
			}
			if (!eval_conn(p_asset, node.a, p_params, object_value, p_depth + 1) || object_value.type != ca::VoValueType::Object ||
					object_value.object < 0 || size_t(object_value.object) >= context_.objects.size()) {
				return true;
			}
			const VoObject &obj = context_.objects[size_t(object_value.object)];
			const auto it = obj.fields.find(node.field);
			if (it != obj.fields.end()) {
				r_out = it->second;
			}
			return true;
		}
		case ca::VoNodeKind::Compare: {
			VoValue a;
			VoValue b;
			if (!eval_conn(p_asset, node.a, p_params, a, p_depth + 1) || !eval_conn(p_asset, node.b, p_params, b, p_depth + 1)) {
				return false;
			}
			bool result = compare_values(node.op, a, b);
			if (invert) {
				result = !result;
			}
			r_out = VoValue{};
			r_out.type = ca::VoValueType::Bool;
			r_out.b = result;
			return true;
		}
		case ca::VoNodeKind::Distance: {
			VoValue a;
			VoValue b;
			VoValue threshold;
			if (!eval_conn(p_asset, node.a, p_params, a, p_depth + 1) || !eval_conn(p_asset, node.b, p_params, b, p_depth + 1) ||
					!eval_conn(p_asset, node.threshold, p_params, threshold, p_depth + 1)) {
				return false;
			}
			VoValue distance;
			distance.type = ca::VoValueType::Float;
			distance.f = vector_distance(a.v, b.v);
			if (p_conn.role == ca::VoOutputRole::Distance) {
				r_out = distance;
				return true;
			}
			bool result = compare_values(node.op, distance, threshold);
			if (invert) {
				result = !result;
			}
			r_out = VoValue{};
			r_out.type = ca::VoValueType::Bool;
			r_out.b = result;
			return true;
		}
		case ca::VoNodeKind::Interval: {
			VoValue threshold;
			if (!eval_conn(p_asset, node.threshold, p_params, threshold, p_depth + 1)) {
				return false;
			}
			if (p_conn.role == ca::VoOutputRole::Time) {
				r_out = VoValue{};
				r_out.type = ca::VoValueType::Float;
				r_out.f = context_.now;
				return true;
			}
			const double limit = number_of(threshold);
			const auto it = intervals_.find(node.interval);
			bool ready = true;
			if (it != intervals_.end()) {
				const double last = it->second;
				ready = last < kFloatEps || last > context_.now || (context_.now - last) > limit;
			}
			bool result = invert ? !ready : ready;
			r_out = VoValue{};
			r_out.type = ca::VoValueType::Bool;
			r_out.b = result;
			return true;
		}
		case ca::VoNodeKind::Label: {
			std::vector<std::string> set;
			bool first = true;
			for (const ca::VoValueConn &src : node.sources) {
				VoValue object_value;
				std::vector<std::string> labels;
				if (eval_conn(p_asset, src, p_params, object_value, p_depth + 1) && object_value.type == ca::VoValueType::Object &&
						object_value.object >= 0 && size_t(object_value.object) < context_.objects.size()) {
					labels = context_.objects[size_t(object_value.object)].labels;
				}
				if (first || node.source_mode == ca::VoLabelSourceMode::Combined) {
					for (const std::string &l : labels) {
						if (std::find(set.begin(), set.end(), l) == set.end()) {
							set.push_back(l);
						}
					}
				} else {
					set.erase(std::remove_if(set.begin(), set.end(),
										  [&](const std::string &l) { return std::find(labels.begin(), labels.end(), l) == labels.end(); }),
							set.end());
				}
				first = false;
			}
			int wanted = 0;
			for (const std::string &w : node.wanted_labels) {
				if (std::find(set.begin(), set.end(), w) != set.end()) {
					++wanted;
				}
			}
			int unwanted = 0;
			for (const std::string &u : node.unwanted_labels) {
				if (std::find(set.begin(), set.end(), u) != set.end()) {
					++unwanted;
				}
			}
			const int wlen = static_cast<int>(node.wanted_labels.size());
			const int ulen = static_cast<int>(node.unwanted_labels.size());
			bool wanted_ok = true;
			if (wlen > 0) {
				if (node.wanted_mode == ca::VoLabelCompareMode::Any) {
					wanted_ok = wanted > 0;
				} else if (node.wanted_mode == ca::VoLabelCompareMode::All) {
					wanted_ok = wanted == wlen;
				} else {
					wanted_ok = wanted == 1;
				}
			}
			bool unwanted_ok = true;
			if (ulen > 0) {
				if (node.unwanted_mode == ca::VoLabelCompareMode::Any) {
					unwanted_ok = unwanted == 0;
				} else if (node.unwanted_mode == ca::VoLabelCompareMode::All) {
					unwanted_ok = unwanted < ulen;
				} else {
					unwanted_ok = unwanted > 1;
				}
			}
			bool result = wanted_ok && unwanted_ok;
			if (invert) {
				result = !result;
			}
			r_out = VoValue{};
			r_out.type = ca::VoValueType::Bool;
			r_out.b = result;
			return true;
		}
		case ca::VoNodeKind::Probability: {
			const double r = roll_100();
			bool result = node.probability >= r;
			if (invert) {
				result = !result;
			}
			r_out = VoValue{};
			r_out.type = ca::VoValueType::Bool;
			r_out.b = result;
			return true;
		}
		case ca::VoNodeKind::Arithmetic: {
			VoValue a;
			VoValue b;
			if (!eval_conn(p_asset, node.a, p_params, a, p_depth + 1) || !eval_conn(p_asset, node.b, p_params, b, p_depth + 1)) {
				return false;
			}
			r_out = a;
			if (a.type == ca::VoValueType::Vector && b.type == ca::VoValueType::Vector) {
				for (size_t k = 0; k < 4; ++k) {
					if (node.arithmetic == ca::VoArithmeticOp::Add) {
						r_out.v[k] = a.v[k] + b.v[k];
					} else if (node.arithmetic == ca::VoArithmeticOp::Subtract || node.arithmetic == ca::VoArithmeticOp::Difference) {
						r_out.v[k] = a.v[k] - b.v[k];
					} else if (node.arithmetic == ca::VoArithmeticOp::Multiply) {
						r_out.v[k] = a.v[k] * b.v[k];
					} else {
						r_out.v[k] = b.v[k] != 0.0f ? a.v[k] / b.v[k] : 0.0f;
					}
				}
				if (node.arithmetic == ca::VoArithmeticOp::Difference) {
					r_out.type = ca::VoValueType::Float;
					r_out.f = vector_distance(a.v, b.v);
				}
				return true;
			}
			const double x = number_of(a);
			const double y = number_of(b);
			double z = x;
			if (node.arithmetic == ca::VoArithmeticOp::Add) {
				z = x + y;
			} else if (node.arithmetic == ca::VoArithmeticOp::Subtract) {
				z = x - y;
			} else if (node.arithmetic == ca::VoArithmeticOp::Difference) {
				z = std::fabs(x - y);
			} else if (node.arithmetic == ca::VoArithmeticOp::Multiply) {
				z = x * y;
			} else if (node.arithmetic == ca::VoArithmeticOp::Divide) {
				z = y != 0.0 ? x / y : 0.0;
			}
			if (a.type == ca::VoValueType::Int && b.type == ca::VoValueType::Int && node.arithmetic != ca::VoArithmeticOp::Divide) {
				r_out.type = ca::VoValueType::Int;
				r_out.i = static_cast<int64_t>(z);
			} else {
				r_out.type = ca::VoValueType::Float;
				r_out.f = z;
			}
			return true;
		}
		default:
			return false;
	}
}

bool VoiceOverManager::eval_condition_list(int32_t p_asset, const ca::VoNode &p_node, const std::vector<ca::VoValueConn> &p_conns,
		const VoEventParams &p_params, int p_depth) {
	for (const ca::VoValueConn &c : p_conns) {
		VoValue v;
		const bool ok = eval_conn(p_asset, c, p_params, v, p_depth + 1);
		const bool b = ok && (v.type == ca::VoValueType::Bool ? v.b : (is_number(v) && number_of(v) != 0.0));
		if (p_node.condition_mode == ca::VoConditionMode::Any ? b : !b) {
			return p_node.condition_mode == ca::VoConditionMode::Any;
		}
	}
	return p_node.condition_mode == ca::VoConditionMode::All;
}

bool VoiceOverManager::cond(int32_t p_asset, const ca::VoNode &p_node, const VoEventParams &p_params, int p_depth) {
	bool pass = true;
	if (p_node.probability < 100.0) {
		pass = roll_100() <= p_node.probability;
	}
	const bool any = eval_condition_list(p_asset, p_node, p_node.conditions, p_params, p_depth);
	if (p_node.condition_mode == ca::VoConditionMode::Any) {
		return pass || any;
	}
	return pass && any;
}

std::string VoiceOverManager::default_group_for(const std::string &p_patch) const {
	// INFERRED: a null QueueGroup picks DefaultPositionedQueueGroup for talk patches and DefaultUnpositionedQueueGroup
	// for radio patches. Settle: the queue group selection rule; both retail defaults have Polyphony 0.
	const bool radio = p_patch.find("radio") != std::string::npos;
	const std::string &g = radio ? system_.default_unpositioned : system_.default_positioned;
	if (!g.empty()) {
		return g;
	}
	return system_.queue_groups.empty() ? std::string() : system_.queue_groups.front().name;
}

const ca::VoQueueGroup *VoiceOverManager::queue_group_of(const std::string &p_name) const {
	for (const ca::VoQueueGroup &g : system_.queue_groups) {
		if (g.name == p_name) {
			return &g;
		}
	}
	return nullptr;
}

void VoiceOverManager::visit_rels(int32_t p_asset, int32_t p_flow, const std::vector<int32_t> &p_rels, ca::VoFlowMode p_mode,
		const VoEventParams &p_params, uint64_t p_record, int p_depth) {
	const size_t n = p_rels.size();
	if (n == 0 || p_depth > 64) {
		return;
	}
	if (n == 1) {
		visit(p_asset, p_flow, p_rels[0], p_params, p_record, p_depth + 1);
		return;
	}
	if (p_mode == ca::VoFlowMode::All) {
		for (const int32_t r : p_rels) {
			visit(p_asset, p_flow, r, p_params, p_record, p_depth + 1);
		}
		return;
	}
	visit(p_asset, p_flow, p_rels[size_t(draw_index(static_cast<int>(n)))], p_params, p_record, p_depth + 1);
}

void VoiceOverManager::fire_trigger(int32_t p_asset, int32_t p_flow, int32_t p_node, const VoEventParams &p_params,
		uint64_t p_record, int p_depth) {
	const ca::VoAsset &asset = assets_[size_t(p_asset)];
	const ca::VoNode &node = asset.nodes[size_t(p_node)];
	if (node.event < 0 || size_t(node.event) >= asset.events.size()) {
		return;
	}
	const ca::VoEventDef &def = asset.events[size_t(node.event)];
	VoEventParams fired;
	for (size_t k = 0; k < node.trigger_params.size(); ++k) {
		const ca::VoValueConn &c = node.trigger_params[k];
		const ca::VoValueType type = k < def.parameters.size() ? def.parameters[k].type : ca::VoValueType::Float;
		VoValue v = default_for(type);
		if (type == ca::VoValueType::Object) {
			v.object = -1;
		}
		(void)eval_conn(p_asset, c, p_params, v, p_depth + 1);
		if (k < def.parameters.size()) {
			fired.values[def.parameters[k].name] = v;
		}
	}
	fire_hash(def.name_hash, fired, p_record, p_depth + 1);
}

void VoiceOverManager::visit(int32_t p_asset, int32_t p_flow, int32_t p_node, const VoEventParams &p_params, uint64_t p_record, int p_depth) {
	if (p_depth > 64 || p_asset < 0 || size_t(p_asset) >= assets_.size() || p_flow < 0 || size_t(p_flow) >= assets_[size_t(p_asset)].flows.size()) {
		return;
	}
	ca::VoAsset &asset = assets_[size_t(p_asset)];
	if (p_node < 0 || size_t(p_node) >= asset.nodes.size()) {
		return;
	}
	const ca::VoNode &node = asset.nodes[size_t(p_node)];
	switch (node.kind) {
		case ca::VoNodeKind::Event: {
			stamp_interval(node.interval);
			if (node.redirects.empty()) {
				visit_rels(p_asset, p_flow, node.rel_true, node.flow_mode, p_params, p_record, p_depth + 1);
				return;
			}
			VoEventParams locals = p_params;
			for (const ca::VoValueRedirect &redirect : node.redirects) {
				const auto it = p_params.values.find(redirect.source);
				if (it != p_params.values.end()) {
					locals.values[redirect.target] = it->second;
				}
			}
			visit_rels(p_asset, p_flow, node.rel_true, node.flow_mode, locals, p_record, p_depth + 1);
			return;
		}
		case ca::VoNodeKind::Container: {
			const bool c = cond(p_asset, node, p_params, p_depth);
			if (c) {
				stamp_interval(node.interval);
			}
			visit_rels(p_asset, p_flow, c ? node.rel_true : node.rel_false, node.flow_mode, p_params, p_record, p_depth + 1);
			return;
		}
		case ca::VoNodeKind::Conversation: {
			// WHY: caps live pending and playing items only; finished and dropped items are erased each pass.
			if (items_.size() >= 4096 || !cond(p_asset, node, p_params, p_depth)) {
				return;
			}
			stamp_interval(node.interval);
			Item it;
			it.asset = p_asset;
			it.flow = p_flow;
			it.node = p_node;
			it.priority = node.priority + asset.flows[size_t(p_flow)].group_priority;
			it.relevancy = node.relevancy;
			it.queued_at = context_.now;
			it.interrupt = node.interrupt_mode;
			it.queue_mode = node.queue_mode;
			it.state = 0;
			it.record = p_record;
			it.sequence = next_item_sequence();
			it.params = p_params;
			it.track_count = std::max(0, node.track_count);
			it.last_sequence_index = std::max(0, node.last_sequence_index);
			if (!node.groups.empty()) {
				it.dialog = node.groups[0];
				const ca::VoDialogGroup &dg = asset.dialogs[size_t(it.dialog)];
				if (!dg.tracks.empty() && dg.tracks[0].has_queue_group) {
					it.queue_group = dg.tracks[0].queue_group;
				} else {
					it.queue_group = default_group_for(dg.patch);
				}
				if (!dg.tracks.empty() && dg.tracks[0].has_source) {
					VoValue voice;
					if (eval_conn(p_asset, dg.tracks[0].source, p_params, voice, p_depth + 1) &&
							voice.type == ca::VoValueType::Object && voice.object >= 0) {
						it.source = voice.object;
					}
				}
			} else {
				it.queue_group = default_group_for(std::string());
			}
			if (it.source < 0) {
				// INFERRED: a null track Source falls back to the first object event parameter as the speaking source.
				// Settle: the source value rule.
				for (const auto &[name, value] : p_params.values) {
					(void)name;
					if (value.type == ca::VoValueType::Object && value.object >= 0) {
						it.source = value.object;
						break;
					}
				}
			}
			items_.push_back(std::move(it));
			++stats_.items_queued;
			return;
		}
		case ca::VoNodeKind::Trigger:
			if (node.delay > 0.0) {
				if (triggers_.size() < 4096) {
					triggers_.push_back(PendingTrigger{ p_asset, p_node, p_flow, context_.now + node.delay, p_params, p_record });
				}
				return;
			}
			fire_trigger(p_asset, p_flow, p_node, p_params, p_record, p_depth);
			return;
		default:
			return;
	}
}

void VoiceOverManager::fire_hash(uint32_t p_hash, const VoEventParams &p_params, uint64_t p_record, int p_depth) {
	const auto it = listeners_.find(p_hash);
	if (it == listeners_.end()) {
		return;
	}
	const std::vector<Listener> list = it->second;
	for (const Listener &l : list) {
		visit(l.asset, l.flow, l.node, p_params, p_record, p_depth);
	}
}

bool VoiceOverManager::held_record(uint64_t p_record) const {
	if (p_record == 0) {
		return false;
	}
	const auto it = records_.find(p_record);
	return it != records_.end() && it->second.active && it->second.held;
}

void VoiceOverManager::prune_items() {
	items_.erase(std::remove_if(items_.begin(), items_.end(), [](const Item &p_item) { return p_item.state == 1 || p_item.state == 4; }),
			items_.end());
}

void VoiceOverManager::update_records() {
	std::unordered_map<uint64_t, uint8_t> masks;
	for (const Item &it : items_) {
		if (it.record == 0) {
			continue;
		}
		if (it.state == 0) {
			masks[it.record] |= 1u;
		} else if (it.state == 2) {
			masks[it.record] |= 3u;
		}
	}
	for (auto &[id, rec] : records_) {
		if (!rec.active) {
			continue;
		}
		const auto mask_it = masks.find(id);
		const uint8_t mask = mask_it == masks.end() ? 0u : mask_it->second;
		if (rec.cancelled) {
			rec.state = kVoRecordDone;
		} else if (rec.held) {
			rec.state = kVoRecordPending;
		} else if ((mask & 1u) == 0) {
			rec.state = kVoRecordDone;
		} else if ((mask & 2u) != 0) {
			rec.state = kVoRecordPlaying;
		} else {
			rec.state = kVoRecordPending;
		}
	}
}

uint64_t VoiceOverManager::next_record_id() {
	++next_record_;
	if (next_record_ == 0) {
		next_record_ = 1;
	}
	return next_record_;
}

namespace {

int interrupt_against(const VoiceOverManager &, int p_new_priority, ca::VoInterruptMode p_playing_mode, int p_playing_priority) {
	if (p_playing_mode == ca::VoInterruptMode::Disallow) {
		return 2;
	}
	if (p_playing_mode == ca::VoInterruptMode::Allow) {
		return p_new_priority > p_playing_priority ? 1 : 2;
	}
	return p_new_priority >= p_playing_priority ? 1 : 2;
}

}

void VoiceOverManager::release_item_lines(Item &r_item) {
	if (playback_ != nullptr) {
		for (Item::Line &line : r_item.lines) {
			if (line.playback != 0) {
				playback_->release(line.playback);
				line.playback = 0;
			}
		}
		if (r_item.playback != 0) {
			playback_->release(r_item.playback);
		}
	}
	r_item.playback = 0;
}

void VoiceOverManager::interrupt_item(std::size_t p_index) {
	if (p_index >= items_.size() || items_[p_index].state != 2) {
		return;
	}
	const Item copy = items_[p_index];
	release_item_lines(items_[p_index]);
	items_[p_index].state = 4;
	++stats_.items_interrupted;
	const ca::VoAsset &asset = assets_[size_t(copy.asset)];
	const ca::VoNode &node = asset.nodes[size_t(copy.node)];
	visit_rels(copy.asset, copy.flow, node.finished_rel, node.flow_mode, copy.params, copy.record, 0);
}

void VoiceOverManager::finish_item(Item &r_item, bool p_interrupted) {
	const Item copy = r_item;
	release_item_lines(r_item);
	r_item.state = 4;
	++stats_.items_finished;
	if (p_interrupted) {
		++stats_.items_interrupted;
	}
	const ca::VoAsset &asset = assets_[size_t(copy.asset)];
	const ca::VoNode &node = asset.nodes[size_t(copy.node)];
	visit_rels(copy.asset, copy.flow, node.finished_rel, node.flow_mode, copy.params, copy.record, 0);
}

void VoiceOverManager::drop_item(Item &r_item, bool p_expired) {
	const Item copy = r_item;
	release_item_lines(r_item);
	r_item.state = 1;
	++stats_.items_dropped;
	(void)p_expired;
	const ca::VoAsset &asset = assets_[size_t(copy.asset)];
	const ca::VoNode &node = asset.nodes[size_t(copy.node)];
	visit_rels(copy.asset, copy.flow, node.blocked_rel, node.flow_mode, copy.params, copy.record, 0);
}

bool VoiceOverManager::step_done(const Item &p_item, int p_step) const {
	for (const Item::Line &line : p_item.lines) {
		if (line.sequence == p_step && !line.finished) {
			return false;
		}
	}
	return true;
}

void VoiceOverManager::start_step(Item &r_item) {
	for (Item::Line &line : r_item.lines) {
		if (line.started || line.sequence != r_item.current_step) {
			continue;
		}
		line.started = true;
		r_item.started = true;
		if (r_item.request.patch.empty()) {
			r_item.request = line.request;
		}
		started_requests_.push_back(line.request);
		if (r_item.record != 0) {
			record_requests_[r_item.record] = line.request;
		}
		if (playback_ != nullptr) {
			line.playback = playback_->start(line.request);
			++stats_.lines_started;
		}
	}
}

void VoiceOverManager::advance_item(Item &r_item) {
	for (int guard = 0; guard <= r_item.last_sequence_index + 1; ++guard) {
		if (r_item.current_step > r_item.last_sequence_index) {
			finish_item(r_item, false);
			return;
		}
		if (!step_done(r_item, r_item.current_step)) {
			return;
		}
		++r_item.current_step;
		if (r_item.current_step > r_item.last_sequence_index) {
			finish_item(r_item, false);
			return;
		}
		start_step(r_item);
	}
}

void VoiceOverManager::start_item(std::size_t p_index) {
	Item &it = items_[p_index];
	const ca::VoAsset &asset = assets_[size_t(it.asset)];
	const ca::VoNode &node = asset.nodes[size_t(it.node)];
	int dialog = it.dialog;
	if (!node.groups.empty()) {
		dialog = node.groups.size() > 1 ? node.groups[size_t(draw_index(static_cast<int>(node.groups.size())))] : node.groups[0];
	}
	it.dialog = dialog;
	it.state = 2;
	it.current_step = 0;
	it.started = false;
	it.lines.clear();
	it.request = VoPlaybackRequest{};
	it.request.queue_priority = it.priority;
	it.request.queue_group = it.queue_group;
	++stats_.items_started;
	if (dialog >= 0 && size_t(dialog) < asset.dialogs.size()) {
		const ca::VoDialogGroup &dg = asset.dialogs[size_t(dialog)];
		it.request.patch = dg.patch;
		it.request.wave_param_hash = wave_param_for(dg.patch_info, dg.patch);
		const int slots = std::min(it.track_count, static_cast<int>(dg.tracks.size()));
		for (int slot = 0; slot < slots; ++slot) {
			const ca::VoDialogTrack &track = dg.tracks[size_t(slot)];
			int source_object = it.source;
			bool has_source = false;
			if (track.has_source) {
				VoValue voice;
				if (eval_conn(it.asset, track.source, it.params, voice, 0) && voice.type == ca::VoValueType::Object &&
						voice.object >= 0) {
					source_object = voice.object;
					has_source = true;
				}
			}
			for (size_t ci = 0; ci < track.clips.size(); ++ci) {
				const ca::VoDialogClip &clip = track.clips[ci];
				if (clip.sequence_index < 0 || clip.sequence_index > it.last_sequence_index) {
					continue;
				}
				Item::Line line;
				line.track = slot;
				line.clip = static_cast<int>(ci);
				line.sequence = clip.sequence_index;
				VoPlaybackRequest &req = line.request;
				req.patch = dg.patch;
				req.wave_param_hash = wave_param_for(dg.patch_info, dg.patch);
				req.queue_priority = it.priority;
				req.queue_group = track.has_queue_group ? track.queue_group : default_group_for(dg.patch);
				req.offset = clip.offset;
				req.track_index = slot;
				req.sequence_index = clip.sequence_index;
				req.take_count = static_cast<int32_t>(clip.takes.size());
				req.take_index = 0;
				req.source_object = source_object;
				req.has_source = has_source;
				if (!clip.takes.empty()) {
					// INFERRED: the take is the clip's first; all shipped MP clips carry one take. Settle: multi-take selection.
					req.wave_partition = clip.takes[0].wave_partition;
					req.wave = clip.takes[0].wave;
				}
				it.lines.push_back(std::move(line));
			}
		}
		if (it.request.patch.empty() && !it.lines.empty()) {
			it.request = it.lines.front().request;
		}
	}
	start_step(it);
	advance_item(it);
}

void VoiceOverManager::process_queue() {
	if (items_.empty()) {
		return;
	}
	std::vector<std::size_t> pending;
	for (size_t i = 0; i < items_.size(); ++i) {
		if (items_[i].state == 0 && !held_record(items_[i].record)) {
			pending.push_back(i);
		}
	}
	const double now = context_.now;
	const auto remaining = [&](const Item &it) { return std::max(0.0, it.relevancy - (now - it.queued_at)); };
	std::sort(pending.begin(), pending.end(), [&](std::size_t a, std::size_t b) {
		const Item &ia = items_[a];
		const Item &ib = items_[b];
		if (ia.priority != ib.priority) {
			return ia.priority > ib.priority;
		}
		const double ra = remaining(ia);
		const double rb = remaining(ib);
		if (ra != rb) {
			return ra < rb;
		}
		return ia.sequence < ib.sequence;
	});
	for (const std::size_t idx : pending) {
		if (idx >= items_.size() || items_[idx].state != 0 || held_record(items_[idx].record)) {
			continue;
		}
		if (remaining(items_[idx]) <= 0.0) {
			drop_item(items_[idx], true);
			continue;
		}
		const Item cur = items_[idx];
		const ca::VoQueueGroup *qg = queue_group_of(cur.queue_group);
		std::vector<std::size_t> playing;
		for (size_t j = 0; j < items_.size(); ++j) {
			if (j != idx && items_[j].state == 2 && items_[j].queue_group == cur.queue_group) {
				playing.push_back(j);
			}
		}
		bool pass = true;
		bool has_blocker = false;
		int blocker_priority = 0;
		std::vector<std::size_t> victims;
		const int polyphony = qg != nullptr ? qg->polyphony : 0;
		const bool conversations = qg == nullptr || qg->mode == ca::VoQueuePolyphonyMode::Conversations;
		if (qg != nullptr && conversations) {
			if (polyphony > 0 && static_cast<int>(playing.size()) >= polyphony) {
				const std::size_t p = playing.front();
				const int r = interrupt_against(*this, cur.priority, items_[p].interrupt, items_[p].priority);
				if (r == 2) {
					pass = false;
					has_blocker = true;
					blocker_priority = items_[p].priority;
				} else {
					victims.push_back(p);
				}
			}
		} else if (qg != nullptr) {
			for (const std::size_t p : playing) {
				if (cur.source >= 0 && items_[p].source == cur.source) {
					const int r = interrupt_against(*this, cur.priority, items_[p].interrupt, items_[p].priority);
					if (r == 2) {
						pass = false;
						has_blocker = true;
						blocker_priority = items_[p].priority;
						break;
					}
					victims.push_back(p);
				}
			}
			if (pass && polyphony > 0) {
				std::vector<int> sources;
				for (const std::size_t p : playing) {
					const int src = items_[p].source;
					if (src >= 0 && std::find(sources.begin(), sources.end(), src) == sources.end()) {
						sources.push_back(src);
					}
				}
				int count = static_cast<int>(sources.size());
				if (cur.source >= 0 && std::find(sources.begin(), sources.end(), cur.source) == sources.end()) {
					++count;
				} else if (cur.source < 0) {
					++count;
				}
				int excess = count - polyphony;
				for (const std::size_t p : playing) {
					if (excess <= 0) {
						break;
					}
					if (std::find(victims.begin(), victims.end(), p) != victims.end()) {
						continue;
					}
					const int r = interrupt_against(*this, cur.priority, items_[p].interrupt, items_[p].priority);
					if (r == 2) {
						pass = false;
						has_blocker = true;
						blocker_priority = items_[p].priority;
						break;
					}
					victims.push_back(p);
					--excess;
				}
				if (pass && excess > 0) {
					pass = false;
				}
			}
		}
		if (pass) {
			for (const std::size_t v : victims) {
				interrupt_item(v);
			}
			start_item(idx);
			continue;
		}
		const ca::VoQueueMode mode = items_[idx].queue_mode;
		if (has_blocker) {
			if (mode == ca::VoQueueMode::Always || (mode == ca::VoQueueMode::SamePriority && blocker_priority == items_[idx].priority)) {
				continue;
			}
			drop_item(items_[idx], false);
		} else {
			drop_item(items_[idx], false);
		}
	}
	prune_items();
}

uint64_t VoiceOverManager::submit_event(uint32_t p_event_hash, const VoEventParams &p_params, bool p_buffered) {
	prune_items();
	++stats_.events_fired;
	uint64_t record = 0;
	if (p_buffered) {
		record = next_record_id();
		Record r;
		r.active = true;
		r.held = true;
		r.state = kVoRecordPending;
		records_[record] = r;
		++stats_.handles_created;
	}
	const uint64_t previous = current_record_;
	current_record_ = record;
	fire_hash(p_event_hash, p_params, record, 0);
	current_record_ = previous;
	if (!p_buffered) {
		process_queue();
		update_records();
		return 0;
	}
	update_records();
	return record;
}

void VoiceOverManager::mark_go(uint64_t p_handle) {
	const auto it = records_.find(p_handle);
	if (it == records_.end() || !it->second.active) {
		return;
	}
	it->second.held = false;
	process_queue();
	update_records();
}

void VoiceOverManager::cancel_handle(uint64_t p_handle) {
	const auto it = records_.find(p_handle);
	if (it == records_.end() || !it->second.active) {
		return;
	}
	it->second.cancelled = true;
	for (Item &item : items_) {
		if (item.record != p_handle) {
			continue;
		}
		if (item.state == 0) {
			item.state = 1;
			++stats_.items_dropped;
		} else if (item.state == 2) {
			release_item_lines(item);
			item.state = 4;
			++stats_.items_interrupted;
		}
	}
	it->second.state = kVoRecordDone;
	it->second.value = 0;
	prune_items();
}

void VoiceOverManager::release_handle(uint64_t p_handle) {
	const auto it = records_.find(p_handle);
	if (it == records_.end()) {
		return;
	}
	for (Item &item : items_) {
		if (item.record != p_handle) {
			continue;
		}
		if (item.state == 0) {
			item.state = 1;
			++stats_.items_dropped;
		} else if (item.state == 2) {
			release_item_lines(item);
			item.state = 4;
			++stats_.items_interrupted;
		}
	}
	it->second.active = false;
	records_.erase(it);
	record_requests_.erase(p_handle);
	prune_items();
}

VoPoll VoiceOverManager::poll_handle(uint64_t p_handle) {
	const auto it = records_.find(p_handle);
	if (it == records_.end() || !it->second.active) {
		return VoPoll{ false, kVoRecordMissing, 0 };
	}
	Record &rec = it->second;
	VoPoll out;
	out.present = true;
	out.state = rec.state;
	out.value = rec.value;
	rec.value = 0;
	return out;
}

void VoiceOverManager::update(double p_dt) {
	context_.now += p_dt > 0.0 ? p_dt : 0.0;
	std::vector<PendingTrigger> due;
	for (auto it = triggers_.begin(); it != triggers_.end();) {
		if (it->due <= context_.now) {
			due.push_back(*it);
			it = triggers_.erase(it);
		} else {
			++it;
		}
	}
	for (const PendingTrigger &t : due) {
		fire_trigger(t.asset, t.flow, t.node, t.params, t.record, 0);
	}
	std::vector<std::size_t> playing;
	for (size_t i = 0; i < items_.size(); ++i) {
		if (items_[i].state == 2) {
			playing.push_back(i);
		}
	}
	for (const std::size_t idx : playing) {
		if (idx >= items_.size() || items_[idx].state != 2) {
			continue;
		}
		const double remaining = items_[idx].relevancy - (context_.now - items_[idx].queued_at);
		if (!items_[idx].started && remaining <= 0.0) {
			// INFERRED: relevancy expiry marks and drops an item only before its first step line starts (notes R3-D7).
			// Settle: the exact queue consequence of the expired flag.
			drop_item(items_[idx], true);
			continue;
		}
		if (playback_ == nullptr) {
			continue;
		}
		for (Item::Line &line : items_[idx].lines) {
			if (!line.started || line.finished) {
				continue;
			}
			const VoPlaybackState st = playback_->poll(line.playback);
			if (st.value_hash != 0 && items_[idx].record != 0) {
				const auto rec = records_.find(items_[idx].record);
				if (rec != records_.end()) {
					rec->second.value = st.value_hash;
				}
			}
			if (!st.present || st.state == 4) {
				line.finished = true;
			}
		}
		if (idx < items_.size() && items_[idx].state == 2) {
			advance_item(items_[idx]);
		}
	}
	prune_items();
	process_queue();
	update_records();
}

size_t VoiceOverManager::pending_count() const {
	size_t n = 0;
	for (const Item &it : items_) {
		if (it.state == 0) {
			++n;
		}
	}
	return n;
}

size_t VoiceOverManager::playing_count() const {
	size_t n = 0;
	for (const Item &it : items_) {
		if (it.state == 2) {
			++n;
		}
	}
	return n;
}

void VoiceOverEventRuntime::init(std::vector<VoiceOverEntityEntry> p_entries, VoiceOverManager *p_manager) {
	manager_ = p_manager;
	entities_.clear();
	active_nodes_.clear();
	stats_ = VoiceOverEntityStats{};
	stats_.entities = static_cast<uint32_t>(p_entries.size());
	for (VoiceOverEntityEntry &e : p_entries) {
		Entity ent;
		ent.entry = std::move(e);
		entities_.push_back(std::move(ent));
	}
	std::sort(entities_.begin(), entities_.end(), [](const Entity &a, const Entity &b) { return a.entry.node < b.entry.node; });
}

void VoiceOverEventRuntime::reset() {
	entities_.clear();
	active_nodes_.clear();
	manager_ = nullptr;
	stats_ = VoiceOverEntityStats{};
}

VoiceOverEventRuntime::Entity *VoiceOverEventRuntime::find(uint32_t p_node) {
	const auto it = std::lower_bound(entities_.begin(), entities_.end(), p_node,
			[](const Entity &a, uint32_t b) { return a.entry.node < b; });
	return it != entities_.end() && it->entry.node == p_node ? &*it : nullptr;
}

const VoiceOverEventRuntime::Entity *VoiceOverEventRuntime::find(uint32_t p_node) const {
	const auto it = std::lower_bound(entities_.begin(), entities_.end(), p_node,
			[](const Entity &a, uint32_t b) { return a.entry.node < b; });
	return it != entities_.end() && it->entry.node == p_node ? &*it : nullptr;
}

void VoiceOverEventRuntime::emit(uint32_t p_node, int32_t p_port) {
	if (raise) {
		raise(p_node, p_port);
	}
}

void VoiceOverEventRuntime::queue_active(Entity &r_entity) {
	if (!r_entity.active) {
		r_entity.active = true;
		r_entity.remove_queued = false;
		active_nodes_.push_back(r_entity.entry.node);
	}
}

void VoiceOverEventRuntime::fire_now(Entity &r_entity) {
	if (manager_ == nullptr) {
		return;
	}
	VoEventParams params;
	const ca::VoEventDef *def = manager_->find_event(r_entity.entry.event_hash);
	if (def != nullptr) {
		for (const ca::VoNamedValue &p : def->parameters) {
			if (!r_entity.entry.event_player_param.empty() && p.name == r_entity.entry.event_player_param) {
				if (r_entity.event_player) {
					params.values[p.name] = *r_entity.event_player;
				}
			} else if (!r_entity.entry.extra_event_player_param.empty() && p.name == r_entity.entry.extra_event_player_param) {
				if (r_entity.extra_event_player) {
					params.values[p.name] = *r_entity.extra_event_player;
				}
			} else if (p.type == ca::VoValueType::Object) {
				VoValue v;
				v.type = ca::VoValueType::Object;
				v.object = manager_->context().local_player_object;
				const auto it = r_entity.bound.values.find(p.name);
				if (it != r_entity.bound.values.end() && it->second.type == ca::VoValueType::Object) {
					v = it->second;
				}
				params.values[p.name] = v;
			} else {
				VoValue v = default_for(p.type);
				if (scope_value) {
					VoValue custom = scope_value(p.name, p.type);
					if (custom.type != ca::VoValueType::None) {
						v = custom;
					}
				}
				params.values[p.name] = v;
			}
		}
	}
	++stats_.fired;
	if (r_entity.bits & kBufferedBit) {
		if (r_entity.handle != 0) {
			manager_->release_handle(r_entity.handle);
		}
		r_entity.handle = manager_->submit_event(r_entity.entry.event_hash, params, true);
		queue_active(r_entity);
	} else {
		(void)manager_->submit_event(r_entity.entry.event_hash, params, false);
		if (r_entity.active) {
			r_entity.remove_queued = true;
		}
	}
}

void VoiceOverEventRuntime::start_path(Entity &r_entity, const VoEventParams *p_objects) {
	// INFERRED: object-typed event parameters take the object the logic event carried under the same name; unbound
	// ones keep the local player fallback (notes R22-SS-vo Rules 1.2/1.3). Settle: logic event object payloads.
	r_entity.bound = p_objects != nullptr ? *p_objects : VoEventParams{};
	const auto bind_slot = [&](const std::string &param, std::optional<VoValue> &r_slot) {
		r_slot.reset();
		if (p_objects == nullptr || param.empty()) {
			return;
		}
		auto it = p_objects->values.find(param);
		if (it == p_objects->values.end()) {
			it = p_objects->values.find(param == r_entity.entry.event_player_param ? "EventPlayer" : "ExtraEventPlayer");
		}
		if (it != p_objects->values.end() && it->second.type == ca::VoValueType::Object) {
			r_slot = it->second;
		}
	};
	bind_slot(r_entity.entry.event_player_param, r_entity.event_player);
	bind_slot(r_entity.entry.extra_event_player_param, r_entity.extra_event_player);
	r_entity.bits &= ~kCancelledBit;
	if (r_entity.entry.run_once) {
		r_entity.bits |= kRunOnceConsumed;
	}
	r_entity.trigger_delay_left = (r_entity.bits & kBufferedBit) ? 0.0f : r_entity.entry.trigger_delay;
	r_entity.finished_delay_left = r_entity.entry.finished_delay;
	if (r_entity.trigger_delay_left <= 0.0f) {
		fire_now(r_entity);
	} else {
		queue_active(r_entity);
	}
}

void VoiceOverEventRuntime::event(uint32_t p_node, uint32_t p_event_hash, const VoEventParams *p_objects) {
	Entity *e = find(p_node);
	if (e == nullptr || manager_ == nullptr || (e->bits & kRunOnceConsumed) != 0) {
		return;
	}
	if (p_event_hash == static_cast<uint32_t>(kVoEventCancel)) {
		++stats_.cancels;
		if (e->handle != 0) {
			manager_->cancel_handle(e->handle);
		}
		e->trigger_delay_left = 0.0f;
		e->finished_delay_left = 0.0f;
		e->bits &= ~kBufferedBit;
		e->bits |= kCancelledBit;
		return;
	}
	if (p_event_hash == static_cast<uint32_t>(kVoEventBuffer)) {
		if ((e->bits & kBufferedBit) != 0) {
			return;
		}
		++stats_.buffered_events;
		e->bits |= kBufferedBit;
		start_path(*e, p_objects);
		return;
	}
	if (p_event_hash == static_cast<uint32_t>(kVoEventTrigger)) {
		++stats_.triggers;
		if ((e->bits & kBufferedBit) != 0) {
			e->trigger_delay_left = e->entry.trigger_delay;
			if (e->entry.trigger_delay != 0.0f) {
				return;
			}
			if (e->handle != 0) {
				manager_->mark_go(e->handle);
			}
			e->bits &= ~kBufferedBit;
			return;
		}
		start_path(*e, p_objects);
		return;
	}
}

void VoiceOverEventRuntime::tick(float p_dt) {
	const float dt = p_dt > 0.0f ? p_dt : 0.0f;
	const std::vector<uint32_t> nodes = active_nodes_;
	for (const uint32_t node : nodes) {
		Entity *e = find(node);
		if (e == nullptr || !e->active) {
			continue;
		}
		if (e->trigger_delay_left > 0.0f) {
			e->trigger_delay_left -= dt;
			if (e->trigger_delay_left > 0.0f) {
				continue;
			}
			if ((e->bits & kBufferedBit) == 0) {
				fire_now(*e);
				e->remove_queued = true;
				continue;
			}
			if (e->handle != 0 && manager_ != nullptr) {
				manager_->mark_go(e->handle);
			}
			e->bits &= ~kBufferedBit;
			continue;
		}
		if (e->handle != 0 && manager_ != nullptr) {
			const VoPoll p = manager_->poll_handle(e->handle);
			if (!p.present || p.state == kVoRecordMissing) {
				e->handle = 0;
			} else {
				if (p.value != 0) {
					++stats_.value_events;
					emit(node, static_cast<int32_t>(p.value));
				}
				if (p.state == kVoRecordPlaying) {
					continue;
				}
				if (p.state == kVoRecordPending && (e->bits & kBufferedBit) == 0) {
					continue;
				}
				if (p.state == kVoRecordDone) {
					manager_->release_handle(e->handle);
					e->handle = 0;
				}
			}
		}
		if (e->finished_delay_left < 0.0f) {
			continue;
		}
		e->finished_delay_left -= dt;
		if (e->finished_delay_left > 0.0f) {
			continue;
		}
		if ((e->bits & kCancelledBit) != 0) {
			++stats_.cancelled;
			emit(node, kVoEventCancelled);
		} else if ((e->bits & kBufferedBit) == 0) {
			++stats_.finished;
			emit(node, kVoEventFinished);
		}
		if (e->handle != 0 && manager_ != nullptr) {
			manager_->release_handle(e->handle);
			e->handle = 0;
		}
		e->bits &= ~(kBufferedBit | kCancelledBit);
		if (e->trigger_delay_left <= 0.0f) {
			e->remove_queued = true;
		}
	}
	active_nodes_.erase(std::remove_if(active_nodes_.begin(), active_nodes_.end(),
								[&](uint32_t p_node) {
									Entity *e = find(p_node);
									if (e == nullptr || !e->active || e->remove_queued) {
										if (e != nullptr) {
											e->active = false;
											e->remove_queued = false;
										}
										return true;
									}
									return false;
								}),
			active_nodes_.end());
}

bool VoiceOverEventRuntime::active(uint32_t p_node) const {
	const Entity *e = find(p_node);
	return e != nullptr && e->active;
}

uint32_t VoiceOverEventRuntime::state_bits(uint32_t p_node) const {
	const Entity *e = find(p_node);
	return e != nullptr ? e->bits : 0u;
}

uint64_t VoiceOverEventRuntime::playback_handle(uint32_t p_node) const {
	const Entity *e = find(p_node);
	return e != nullptr ? e->handle : 0u;
}

float VoiceOverEventRuntime::trigger_delay_left(uint32_t p_node) const {
	const Entity *e = find(p_node);
	return e != nullptr ? e->trigger_delay_left : 0.0f;
}

float VoiceOverEventRuntime::finished_delay_left(uint32_t p_node) const {
	const Entity *e = find(p_node);
	return e != nullptr ? e->finished_delay_left : 0.0f;
}

bool VoiceOverEventRuntime::bound_event_player(uint32_t p_node) const {
	const Entity *e = find(p_node);
	return e != nullptr && e->event_player.has_value();
}

}

