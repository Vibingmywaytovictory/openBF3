#include "bf3/core/audio/vo_constants.h"

#include <cmath>

namespace bf3::core::audio {

namespace {

constexpr size_t kMaxVoConstants = 256;

}

std::optional<float> VoGlobalConstants::number(std::string_view p_name) const {
	for (const auto &[name, value] : floats) {
		if (name == p_name) {
			return value;
		}
	}
	return std::nullopt;
}

Result<VoGlobalConstants> read_vo_global_constants(const EbxResolver &p_db) {
	const std::string where(kVoSystemPartition);
	const EbxPartition *partition = p_db.partition_by_name(kVoSystemPartition);
	if (partition == nullptr) {
		return make_error(where + ": partition not found");
	}
	const EbxInstance root = partition->primary();
	if (!root.is_a("VoiceOverSystemAsset")) {
		return make_error(where + ": a " + std::string(root.type_name()) + ", not a VoiceOverSystemAsset");
	}
	VoGlobalConstants out;
	for (const EbxInstance &constant : p_db.follow_all(root.data(), "Constants")) {
		if (out.floats.size() >= kMaxVoConstants) {
			return make_error(where + ": more than " + std::to_string(kMaxVoConstants) + " constants");
		}
		const std::optional<EbxValue> name = constant.get("Name");
		const std::optional<std::string_view> text = name ? name->as_str() : std::nullopt;
		const std::optional<EbxInstance> source = p_db.follow(constant.data(), "Source");
		if (!text || !source || !source->is_a("VoiceOverConstantFloatValue")) {
			continue;
		}
		const std::optional<EbxValue> value = source->get("Value");
		const std::optional<float> f = value ? value->as_f32() : std::nullopt;
		if (f && std::isfinite(*f)) {
			out.floats.emplace_back(std::string(*text), *f);
		}
	}
	return out;
}

}
