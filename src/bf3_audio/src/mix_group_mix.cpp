#include "bf3/audio/mix_group_mix.h"

#include <algorithm>
#include <cmath>

namespace bf3::audio {

namespace ca = core::audio;

namespace {

float ramp_rate(float p_from, float p_to, float p_seconds) {
	return p_seconds > 0.0f ? (p_to - p_from) / p_seconds : 0.0f;
}

float move(float p_value, float p_target, float p_rate, float p_dt) {
	if (p_rate == 0.0f) {
		return p_target;
	}
	const float v = p_value + p_rate * p_dt;
	return p_rate > 0.0f ? std::min(v, p_target) : std::max(v, p_target);
}

}

void MixGroupMix::set_system(const ca::MixGroupSystem *p_system) {
	groups_.fill(Group{});
	order_count_ = 0;
	mixer_count_ = 0;
	if (p_system == nullptr) {
		return;
	}
	for (const ca::MixGroupDef &g : p_system->groups) {
		if (g.index == ca::kNoMixGroup || g.index >= ca::kMaxMixGroups || order_count_ >= order_.size()) {
			continue;
		}
		groups_[g.index].parent = g.parent < ca::kMaxMixGroups ? g.parent : ca::kNoMixGroup;
		order_[order_count_++] = g.index;
	}
}

// SOURCE: notes R13-SS-states Rule 4a (pushing the same asset twice only counts up; pop counts down and removes it at
// 0).
bool MixGroupMix::push(const ca::MixPreset &p_preset) {
	for (size_t i = 0; i < mixer_count_; ++i) {
		if (mixers_[i].key == p_preset.key) {
			++mixers_[i].references;
			return true;
		}
	}
	if (mixer_count_ >= mixers_.size() || p_preset.groups.size() > ca::kMaxPresetGroups) {
		++refused_;
		return false;
	}
	Pushed &p = mixers_[mixer_count_++];
	p.key = p_preset.key;
	p.references = 1;
	p.entries = 0;
	for (const ca::MixPresetGroup &g : p_preset.groups) {
		if (g.group == ca::kNoMixGroup || g.group >= ca::kMaxMixGroups) {
			continue;
		}
		p.entry[p.entries++] = Entry{ g.group, g.gain_db, g.pitch, g.attack_s, g.release_s, g.dominant };
	}
	return true;
}

bool MixGroupMix::pop(uint32_t p_key) {
	for (size_t i = 0; i < mixer_count_; ++i) {
		if (mixers_[i].key != p_key) {
			continue;
		}
		if (--mixers_[i].references == 0) {
			for (size_t k = i + 1; k < mixer_count_; ++k) {
				mixers_[k - 1] = mixers_[k];
			}
			--mixer_count_;
		}
		return true;
	}
	return false;
}

// SOURCE: notes R13-SS-states Rule 4b (how presets combine on a group, the attack and release ramps, and the
// effective Gain and Pitch down the group hierarchy).
void MixGroupMix::step(float p_dt) {
	struct Touch {
		bool now = false, dominant = false;
		float gain_min = 0.0f, gain_max = 0.0f, pitch_min = 1.0f;
		float attack_min = 0.0f, release_min = 0.0f, attack_max = 0.0f, release_max = 0.0f;
	};
	std::array<Touch, ca::kMaxMixGroups> touch{};
	for (size_t m = 0; m < mixer_count_; ++m) {
		const Pushed &p = mixers_[m];
		for (uint32_t e = 0; e < p.entries; ++e) {
			const Entry &en = p.entry[e];
			Touch &t = touch[en.group];
			if (!t.now) {
				t.now = true;
				t.gain_min = t.gain_max = en.gain_db;
				t.pitch_min = en.pitch;
				t.attack_min = t.attack_max = en.attack_s;
				t.release_min = t.release_max = en.release_s;
			} else {
				if (en.gain_db < t.gain_min) {
					t.gain_min = en.gain_db;
					t.attack_min = en.attack_s;
					t.release_min = en.release_s;
				}
				if (en.gain_db > t.gain_max) {
					t.gain_max = en.gain_db;
					t.attack_max = en.attack_s;
					t.release_max = en.release_s;
				}
				t.pitch_min = std::min(t.pitch_min, en.pitch);
			}
			t.dominant = en.dominant;
		}
	}
	for (size_t i = 0; i < order_count_; ++i) {
		Group &g = groups_[order_[i]];
		const Touch &t = touch[order_[i]];
		if (t.now) {
			const float gain = t.dominant ? t.gain_max : t.gain_min;
			const bool fresh = !g.touched || gain != g.target_gain || t.pitch_min != g.target_pitch;
			g.attack_s = t.dominant ? t.attack_max : t.attack_min;
			g.release_s = t.dominant ? t.release_max : t.release_min;
			if (fresh) {
				g.target_gain = gain;
				g.target_pitch = t.pitch_min;
				g.gain_rate = ramp_rate(g.gain, g.target_gain, g.attack_s);
				g.pitch_rate = ramp_rate(g.pitch, g.target_pitch, g.attack_s);
			}
		} else if (g.touched) {
			g.target_gain = 0.0f;
			g.target_pitch = 1.0f;
			g.gain_rate = ramp_rate(g.gain, 0.0f, g.release_s);
			g.pitch_rate = ramp_rate(g.pitch, 1.0f, g.release_s);
		}
		g.touched = t.now;
		g.gain = move(g.gain, g.target_gain, g.gain_rate, p_dt);
		g.pitch = move(g.pitch, g.target_pitch, g.pitch_rate, p_dt);
		const Group *parent = g.parent != ca::kNoMixGroup ? &groups_[g.parent] : nullptr;
		g.effective_gain = g.gain + (parent ? parent->effective_gain : 0.0f);
		g.effective_pitch = g.pitch * (parent ? parent->effective_pitch : 1.0f);
	}
}

float MixGroupMix::gain_db(uint16_t p_group) const {
	return p_group < groups_.size() ? groups_[p_group].effective_gain : 0.0f;
}

float MixGroupMix::pitch(uint16_t p_group) const {
	return p_group < groups_.size() ? groups_[p_group].effective_pitch : 1.0f;
}

float MixGroupMix::own_gain_db(uint16_t p_group) const {
	return p_group < groups_.size() ? groups_[p_group].gain : 0.0f;
}

}
