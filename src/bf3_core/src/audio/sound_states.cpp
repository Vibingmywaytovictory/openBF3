#include "bf3/core/audio/sound_states.h"

#include "bf3/core/audio/hdr_setting.h"

#include "../gameplay/gameplay_read.h"

#include <cmath>

namespace bf3::core::audio {

namespace {

using gameplay::detail::number_or;

Error states_error(const std::string &p_what) {
	return make_error(std::string(kSoundStatesPartition) + ": " + p_what);
}

std::string ref_partition(const EbxResolver &p_db, const EbxStruct &p_object, std::string_view p_field) {
	const std::optional<EbxInstance> target = p_db.follow(p_object, p_field);
	return target ? std::string(p_db.name_of(target->partition().guid()).value_or(std::string_view())) : std::string();
}

}

const SoundStateDef *SoundStateSettings::find(std::string_view p_name) const {
	for (const SoundStateDef &s : states) {
		if (s.name == p_name) {
			return &s;
		}
	}
	return nullptr;
}

Result<SoundStateSettings> read_sound_states(const EbxResolver &p_db) {
	const EbxPartition *part = p_db.partition_by_name(kSoundStatesPartition);
	if (part == nullptr) {
		return states_error("not in the database");
	}
	const std::vector<EbxInstance> settings = part->instances_of("SoundStateSettingsAsset");
	if (settings.size() != 1) {
		return states_error(std::to_string(settings.size()) + " SoundStateSettingsAsset instances, not 1");
	}
	const EbxStruct asset = settings.front().data();
	SoundStateSettings out;
	out.impaired_hearing_impulse_threshold = float(number_or(asset, "ImpairedHearingImpulseThreshold", 0.0));
	if (!std::isfinite(out.impaired_hearing_impulse_threshold)) {
		return states_error("ImpairedHearingImpulseThreshold is not finite");
	}
	out.supression_threshold = float(number_or(asset, "SupressionThreshold", 0.0));
	if (!std::isfinite(out.supression_threshold)) {
		return states_error("SupressionThreshold is not finite");
	}
	const std::vector<EbxInstance> states = p_db.follow_all(asset, "SoundStates");
	if (states.size() > kMaxSoundStates) {
		return states_error(
				std::to_string(states.size()) + " sound states (at most " + std::to_string(kMaxSoundStates) + ")");
	}
	for (const EbxInstance &i : states) {
		const EbxStruct s = i.data();
		SoundStateDef d;
		d.name = std::string(s.get("Name") ? s.get("Name")->as_str().value_or("") : std::string_view());
		d.lp_cutoff_hz = float(number_or(s, "LpCutoffFrequency", 0.0));
		d.duration_s = float(number_or(s, "Duration", 0.0));
		d.fade_in_s = float(number_or(s, "FadeInTime", 0.0));
		d.fade_out_s = float(number_or(s, "FadeOutTime", 0.0));
		d.fade_sound = gameplay::detail::boolean(s, "FadeSound").value_or(false);
		d.hdr_setting = p_db.follow(s, "HdrSetting").has_value();
		d.bypass_sound = ref_partition(p_db, s, "BypassSound");
		d.mixer = ref_partition(p_db, s, "Mixer");
		if (d.name.empty() || !(d.lp_cutoff_hz > 0.0f) || !std::isfinite(d.lp_cutoff_hz) || !(d.duration_s >= 0.0f) ||
				!(d.fade_in_s >= 0.0f) || !(d.fade_out_s >= 0.0f)) {
			return states_error("sound state '" + d.name + "' has an empty name or a bad cutoff, duration or fade");
		}
		out.states.push_back(std::move(d));
	}
	return out;
}

}
