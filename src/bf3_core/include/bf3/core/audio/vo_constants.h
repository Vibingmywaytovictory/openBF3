#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/result.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::core::audio {

inline constexpr std::string_view kVoSystemPartition = "sound/vo/vo_system";

struct VoGlobalConstants {
	std::vector<std::pair<std::string, float>> floats;

	std::optional<float> number(std::string_view p_name) const;
};

Result<VoGlobalConstants> read_vo_global_constants(const EbxResolver &p_db);

}
