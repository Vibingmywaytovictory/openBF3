#pragma once

#include "bf3/audio/haptics_feed.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace bf3::godot_side {

enum class ShakeSourceKind : uint8_t { Explosion, OwnHit, FlyBy, Other, Count };
inline constexpr size_t kShakeSourceKinds = size_t(ShakeSourceKind::Count);
inline constexpr std::array<std::string_view, kShakeSourceKinds> kShakeSourceNames{ "explosion", "own hit", "fly-by",
	"other" };

// WHY: below this an entry or a camera turn is float noise, not a shake.
inline constexpr float kShakeSeenRad = 1.0e-4f;
// WHY: the camera's angles are read back from a float basis; a turn the table did not ask for is far larger.
inline constexpr float kShakeCameraToleranceRad = 1.0e-3f;
// WHY: about a degree, a turn the capture shows.
inline constexpr float kShakeShotRad = 0.02f;

struct ShakeFrame {
	std::span<const audio::ShakeEntry> entries;
	bool presented = false;
	audio::CameraShake applied;
	std::array<float, 3> camera{};
};

struct ShakeKindTally {
	uint32_t frames = 0, alone = 0, camera_frames = 0;
	float peak_entry = 0.0f, peak_camera = 0.0f;
	std::string shot;
};

class ShakeTally {
public:
	using Classify = std::function<ShakeSourceKind(audio::InstanceHandle)>;
	using Shot = std::function<bool(const std::string &)>;

	void frame(const ShakeFrame &p_frame, const Classify &p_classify, const Shot &p_shot, const std::string &p_dir);
	const ShakeKindTally &kind(ShakeSourceKind p_kind) const { return kinds_[size_t(p_kind)]; }
	uint32_t presented() const { return presented_; }
	uint32_t mismatches() const { return mismatches_; }
	float worst_mismatch() const { return worst_mismatch_; }
	std::string summary() const;

private:
	std::array<ShakeKindTally, kShakeSourceKinds> kinds_{};
	uint32_t presented_ = 0, mismatches_ = 0;
	float worst_mismatch_ = 0.0f;
};

}
