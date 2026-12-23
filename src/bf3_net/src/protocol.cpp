#include "bf3/net/protocol.h"

#include "bf3/core/util/finite.h"
#include "bf3/net/bit_stream.h"
#include "bf3/net/weapons_wire.h"
#include "bf3/sim/vault.h"
#include "bf3/sim/vehicles/tyre_rules.h"
#include "bf3/sim/vehicles/vehicle_targets.h"
#include "bit_archive.h"
#include "ghost_delta.h"
#include "weapons_wire_layout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string_view>
#include <utility>

namespace bf3::net {

namespace {

using bf3::core::finite;
namespace sw = sim::weapons;

constexpr unsigned kTypeBits = 8;
constexpr size_t kMaxIdentBytes = 128;
constexpr size_t kMaxTextBytes = 2048;
constexpr size_t kMaxSweepRows = 1024;

constexpr size_t kMaxReliableBytes = 256 * 1024;
constexpr float kMaxWorldCoordinate = 1.0e6f;

constexpr uint8_t kKnownWeaponFlags = weapon_flags::kExactAim | weapon_flags::kInfiniteMagazine;
constexpr uint8_t kKnownRulesFlags =
		rules_flags::kTdm | rules_flags::kDeployScreen | rules_flags::kRevive | rules_flags::kOnlySquadLeaderSpawn;
constexpr unsigned kWireSlotBits = 7;
constexpr unsigned kDeathImpactTypeBits = 4;
constexpr unsigned kWireDefBits = 8;
constexpr uint32_t kNoWireDef = 0xFF;
static_assert(kNoWireDef == kMaxWireDefs);
static_assert((size_t(1) << kWireSlotBits) == kMaxSlots);
constexpr unsigned kOthersCountBits = 8;
constexpr WeaponsWireFaults kOwnWeaponsFaults{ "own weapons field out of range", "own weapons field out of range" };

core::Error fail(const char *p_what, const char *p_why) {
	return core::make_error(std::string(p_what) + ": " + p_why);
}

constexpr bool valid_pose(uint64_t p_value) {
	return p_value < sim::kPoseCount;
}

bool in_world(const sim::Vec3 &p_position) {
	return finite(p_position) && std::fabs(p_position[0]) <= kMaxWorldCoordinate &&
			std::fabs(p_position[1]) <= kMaxWorldCoordinate && std::fabs(p_position[2]) <= kMaxWorldCoordinate;
}

bool valid_utf8(std::string_view p_text) {
	size_t i = 0;
	const size_t n = p_text.size();
	while (i < n) {
		const uint8_t c = uint8_t(p_text[i]);
		if (c < 0x80) {
			++i;
			continue;
		}
		size_t len = 0;
		uint32_t cp = 0;
		uint32_t min = 0;
		if ((c & 0xE0) == 0xC0) {
			len = 2;
			cp = c & 0x1F;
			min = 0x80;
		} else if ((c & 0xF0) == 0xE0) {
			len = 3;
			cp = c & 0x0F;
			min = 0x800;
		} else if ((c & 0xF8) == 0xF0) {
			len = 4;
			cp = c & 0x07;
			min = 0x10000;
		} else {
			return false;
		}
		if (i + len > n) {
			return false;
		}
		for (size_t k = 1; k < len; ++k) {
			const uint8_t d = uint8_t(p_text[i + k]);
			if ((d & 0xC0) != 0x80) {
				return false;
			}
			cp = (cp << 6) | (d & 0x3F);
		}
		if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
			return false;
		}
		i += len;
	}
	return true;
}

std::string_view clamp_utf8(std::string_view p_text, size_t p_max) {
	if (p_text.size() <= p_max) {
		return p_text;
	}
	size_t cut = p_max;
	while (cut > 0 && (uint8_t(p_text[cut]) & 0xC0) == 0x80) {
		--cut;
	}
	return p_text.substr(0, cut);
}

template <class A, MaybeConst<sim::Vec3> V>
constexpr void vec3(A &r_a, V &r_v) {
	for (auto &f : r_v) {
		r_a.f32(f);
	}
}

template <class A, MaybeConst<std::string> S>
void text(A &r_a, S &r_text, size_t p_max, const char *p_why) {
	uint64_t length = clamp_utf8(r_text, p_max).size();
	r_a.varint(length);
	r_a.require(p_why, [&] { return length <= p_max && r_a.fits(length * 8); });
	length = r_a.resize(r_text, size_t(length));
	for (size_t i = 0; i < length; ++i) {
		r_a.bits(r_text[i], 8);
	}
	r_a.require(p_why, [&] { return valid_utf8(r_text); });
}

template <class A, MaybeConst<std::optional<core::Sha256Digest>> D>
void digest(A &r_a, D &r_digest) {
	r_a.optional(r_digest, [&](auto &r_value) {
		for (auto &b : r_value.bytes) {
			r_a.bits(b, 8);
		}
	});
}

BitWriter begin(MessageType p_type, size_t p_cap) {
	BitWriter w(p_cap);
	w.write_bits(uint8_t(p_type), kTypeBits);
	return w;
}

std::vector<uint8_t> finish(BitWriter &r_w) {
	if (r_w.overflowed()) {
		return {};
	}
	return r_w.take();
}

bool open(BitReader &r_r, MessageType p_type) {
	return uint8_t(r_r.read_bits(kTypeBits)) == uint8_t(p_type) && !r_r.failed();
}

bool state_in_range(const sim::SoldierState &p_s) {
	return finite(p_s.position) && finite(p_s.velocity) && finite(p_s.ground_normal) && valid_pose(uint8_t(p_s.pose)) &&
			valid_pose(uint8_t(p_s.target_pose)) && uint8_t(p_s.mode) < sim::kMoveModeCount &&
			p_s.pitch >= -sim::kPitchLimit && p_s.pitch <= sim::kPitchLimit && finite(p_s.health) &&
			finite(p_s.impact_speed) && finite(p_s.damage) && finite(p_s.vault.distance) && finite(p_s.vault.height) &&
			finite(p_s.vault.length) && finite(p_s.vault.moved) && uint8_t(p_s.ladder.phase) < sim::kLadderPhaseCount &&
			finite(p_s.ladder.anchor) && finite(p_s.ladder.off_progress) && finite(p_s.parachute.right) &&
			finite(p_s.parachute.up) && finite(p_s.parachute.forward) && finite(p_s.parachute.deploy);
}

template <class A, MaybeConst<sim::SoldierState> S>
constexpr bool serialize(A &r_a, S &r_s) {
	r_a.bits(r_s.tick, 32);
	r_a.bits(r_s.life, 32);
	vec3(r_a, r_s.position);
	vec3(r_a, r_s.velocity);
	vec3(r_a, r_s.ground_normal);
	r_a.bits(r_s.yaw, 16);
	r_a.bits(r_s.pitch, 16);
	r_a.bits(r_s.pose, 8);
	r_a.bits(r_s.target_pose, 8);
	r_a.bits(r_s.transition_ticks, 16);
	r_a.bits(r_s.transition_total, 16);
	r_a.bits(r_s.mode, 8);
	r_a.bits(r_s.flags, 16);
	r_a.bits(r_s.events, 16);
	r_a.bits(r_s.jump_penalty_ticks, 16);
	r_a.bits(r_s.air_ticks, 16);
	r_a.bits(r_s.protect_ticks, 16);
	r_a.f32(r_s.health);
	r_a.f32(r_s.impact_speed);
	r_a.f32(r_s.damage);
	if (r_s.mode == sim::MoveMode::AnimationControlled) {
		serialize_vault(r_a, r_s.vault);
	} else {
		r_a.store(r_s.vault, [] { return sim::VaultState{}; });
	}
	if (r_s.mode == sim::MoveMode::Climbing) {
		serialize_ladder(r_a, r_s.ladder);
	} else {
		r_a.store(r_s.ladder, [] { return sim::LadderState{}; });
	}
	if (r_s.mode == sim::MoveMode::Parachute) {
		serialize_parachute(r_a, r_s.parachute);
	} else {
		r_a.store(r_s.parachute, [] { return sim::ParachuteState{}; });
	}
	return r_a.valid([&] { return state_in_range(r_s); });
}

constexpr size_t kOwnStateBits = count_bits([](auto &r_a) {
	sim::SoldierState s{};
	serialize(r_a, s);
});
static_assert(kOwnStateBits == 77 * 8);

struct WireCommand {
	uint32_t buttons = 0;
	int8_t forward = 0;
	int8_t right = 0;
	uint16_t yaw = 0;
	int16_t pitch = 0;
	uint8_t pose = 0;

	uint16_t view_back_q8 = 0;
	uint8_t view_quality = 0;
	uint8_t view_seq8 = 0;
	bool operator==(const WireCommand &) const = default;
};

int8_t clamp_axis(int8_t p_axis) {
	return p_axis < -sim::kAxisMax ? int8_t(-sim::kAxisMax) : p_axis;
}

WireCommand wire_of(const sim::Command &p_c) {
	WireCommand w;
	w.buttons = p_c.buttons & sim::buttons::kWireMask;
	w.forward = clamp_axis(p_c.move_forward);
	w.right = clamp_axis(p_c.move_right);
	w.yaw = p_c.yaw;
	w.pitch = std::clamp<int16_t>(p_c.pitch, int16_t(-sim::kPitchLimit), sim::kPitchLimit);
	w.pose = uint8_t(p_c.pose) & 3;
	w.view_back_q8 = p_c.view_back_q8;
	w.view_quality = uint8_t(p_c.view_quality & 3);
	w.view_seq8 = p_c.view_seq8;
	return w;
}

sim::Command command_of(const WireCommand &p_w, sim::Tick p_tick, uint32_t p_sequence) {
	sim::Command c;
	c.tick = p_tick;
	c.sequence = p_sequence;
	c.buttons = p_w.buttons;
	c.move_forward = p_w.forward;
	c.move_right = p_w.right;
	c.yaw = p_w.yaw;
	c.pitch = p_w.pitch;
	c.pose = sim::Pose(p_w.pose);
	c.view_back_q8 = p_w.view_back_q8;
	c.view_quality = p_w.view_quality;
	c.view_seq8 = p_w.view_seq8;
	return c;
}

template <class A, MaybeConst<WireCommand> C>
constexpr bool serialize(A &r_a, C &r_c) {
	r_a.bits(r_c.buttons, 24);
	r_a.bits(r_c.forward, 8);
	r_a.bits(r_c.right, 8);
	r_a.bits(r_c.yaw, 16);
	r_a.bits(r_c.pitch, quant::kCommandPitchBits);
	r_a.bits(r_c.pose, 2);
	r_a.bits(r_c.view_back_q8, 16);
	r_a.bits(r_c.view_quality, 2);
	r_a.bits(r_c.view_seq8, 8);
	return r_a.valid([&] {
		return valid_pose(r_c.pose) && r_c.forward >= -sim::kAxisMax && r_c.right >= -sim::kAxisMax && r_c.pitch >= -sim::kPitchLimit &&
				r_c.pitch <= sim::kPitchLimit;
	});
}

static_assert(count_bits([](auto &r_a) {
	WireCommand c{};
	serialize(r_a, c);
}) == 98);

struct CommandPacketWire {
	uint16_t newest_snapshot = 0;
	uint32_t snapshot_ack_bits = 0;
	uint32_t others_ack_bits = 0;
	uint8_t count = 0;
	sim::Tick tick = 0;
	uint32_t sequence = 0;
	std::array<WireCommand, kCommandsPerPacket> commands{};
};

template <class A, MaybeConst<CommandPacketWire> P>
void serialize(A &r_a, P &r_p) {
	r_a.bits(r_p.newest_snapshot, 16);
	r_a.bits(r_p.snapshot_ack_bits, 32);
	r_a.bits(r_p.others_ack_bits, 32);
	r_a.bits(r_p.count, 8);
	r_a.check("command count out of range", [&] { return r_p.count != 0 && r_p.count <= kCommandsPerPacket; });
	if (!r_a.ok()) {
		return;
	}
	r_a.bits(r_p.tick, 32);
	r_a.bits(r_p.sequence, 32);
	const bool newest = serialize(r_a, r_p.commands[0]);
	r_a.check("command field out of range", [&] { return newest; });
	for (size_t i = 1; i < r_p.count && r_a.ok(); ++i) {
		r_a.check("implied tick or sequence below 0", [&] { return r_p.tick >= i && r_p.sequence >= i; });
		bool same = r_p.commands[i] == r_p.commands[i - 1];
		r_a.bits(same, 1);
		if (same) {
			r_a.store(r_p.commands[i], [&] { return r_p.commands[i - 1]; });
			continue;
		}
		const bool valid = serialize(r_a, r_p.commands[i]);
		r_a.check("command field out of range", [&] { return valid; });
	}
}

uint8_t transition_progress(const sim::SoldierState &p_s) {
	if (p_s.transition_ticks == 0 || p_s.transition_total == 0) {
		return 255;
	}
	if (p_s.transition_ticks >= p_s.transition_total) {
		return 0;
	}
	const uint32_t done = uint32_t(p_s.transition_total - p_s.transition_ticks);
	return uint8_t((done * 255u + p_s.transition_total / 2u) / p_s.transition_total);
}

constexpr bool other_in_range(const OtherSoldier &p_o) {
	return p_o.team <= kMaxTeam && p_o.slot < kMaxSlots && p_o.pitch >= -kOtherPitchMaxCode * 4 &&
			p_o.pitch <= kOtherPitchMaxCode * 4 && valid_pose(uint8_t(p_o.pose)) &&
			valid_pose(uint8_t(p_o.target_pose)) && uint8_t(p_o.mode) < sim::kMoveModeCount &&
			p_o.vault_kind <= sim::kSprintToProneMove;
}

template <class A, MaybeConst<OtherSoldier> O>
constexpr bool serialize(A &r_a, O &r_o) {
	r_a.bits(r_o.slot, 8);
	OtherCodes c = r_a.encode([&] { return other_codes(r_o); });
	serialize(r_a, c);
	r_a.store(r_o, [&] { return other_of_codes(r_o.slot, c); });
	return r_a.valid([&] { return other_in_range(r_o); });
}

constexpr size_t kOtherBits = count_bits([](auto &r_a) {
	OtherSoldier o{};
	serialize(r_a, o);
});
static_assert(kOtherBits == 180);

class SlotSet {
public:
	bool insert(uint8_t p_slot) {
		const bool fresh = !seen_[p_slot];
		seen_[p_slot] = true;
		return fresh;
	}

private:
	std::array<bool, size_t(std::numeric_limits<uint8_t>::max()) + 1> seen_{};
};

enum class GhostForm : uint8_t { Absolute, Delta, Removed };

struct GhostEntry {
	GhostForm form = GhostForm::Absolute;
	uint8_t back = 0;
	sim::Tick base_tick = 0;
	const OtherSoldier *base = nullptr;
};

constexpr size_t kRemovedEntryBits = 8 + kGhostBackBits;

template <class A, MaybeConst<OtherSoldier> O>
void ghost_entry(A &r_a, O &r_o, GhostEntry &r_e, uint16_t p_seq, sim::Tick p_tick, const SnapshotBaselines *p_store) {
	uint8_t head = uint8_t(r_o.slot | (r_e.form == GhostForm::Absolute ? 0u : kGhostSpecialSlot));
	r_a.bits(head, 8);
	if constexpr (A::kReading) {
		r_o.slot = uint8_t(head & ~kGhostSpecialSlot);
	}
	if ((head & kGhostSpecialSlot) == 0) {
		r_a.store(r_e.form, [] { return GhostForm::Absolute; });
		OtherCodes c = r_a.encode([&] { return other_codes(r_o); });
		serialize(r_a, c);
		r_a.store(r_o, [&] { return other_of_codes(r_o.slot, c); });
		r_a.check("other soldier field out of range", [&] { return other_in_range(r_o); });
		return;
	}
	r_a.bits(r_e.back, kGhostBackBits);
	r_a.store(r_e.form, [&] { return r_e.back == 0 ? GhostForm::Removed : GhostForm::Delta; });
	if (r_e.form == GhostForm::Removed) {
		return;
	}
	if constexpr (A::kReading) {
		sim::Tick tick = 0;
		r_e.base = p_store != nullptr ? p_store->other(r_o.slot, uint16_t(p_seq - r_e.back), tick) : nullptr;
		r_e.base_tick = tick;
		r_a.check("missing ghost baseline", [&] { return r_e.base != nullptr; });
		r_a.check("stale ghost baseline",
				[&] { return r_e.base_tick < p_tick && p_tick - r_e.base_tick <= kMaxDeltaTicks; });
		if (!r_a.ok()) {
			return;
		}
	}
	const OtherCodes base = other_codes(*r_e.base);
	OtherCodes c = r_a.encode([&] { return other_codes(r_o); });
	bool in_range = true;
	delta(r_a, c, base, p_tick - r_e.base_tick, in_range);
	r_a.check("ghost delta out of range", [&] { return in_range; });
	r_a.store(r_o, [&] { return other_of_codes(r_o.slot, c); });
	r_a.check("other soldier field out of range", [&] { return other_in_range(r_o); });
}

bool usable_base(const OtherBaseline &p_base, const OtherSoldier &p_other, sim::Tick p_tick) {
	return p_base.back >= 1 && p_base.back <= kMaxBaselineBack && p_base.record.slot == p_other.slot &&
			p_base.record.generation == p_other.generation && p_base.tick < p_tick &&
			p_tick - p_base.tick <= kMaxDeltaTicks;
}

GhostEntry choose_form(const OtherSoldier &p_other, std::span<const OtherBaseline> p_bases, size_t p_index,
		uint16_t p_seq, sim::Tick p_tick, size_t &r_bits) {
	GhostEntry e;
	r_bits = kOtherBits + (p_other.mode == sim::MoveMode::AnimationControlled ? kOtherVaultBits : 0u);
	if (p_index >= p_bases.size() || !usable_base(p_bases[p_index], p_other, p_tick)) {
		return e;
	}
	GhostEntry d;
	d.form = GhostForm::Delta;
	d.back = p_bases[p_index].back;
	d.base_tick = p_bases[p_index].tick;
	d.base = &p_bases[p_index].record;
	const size_t bits = count_bits([&](auto &r_a) { ghost_entry(r_a, p_other, d, p_seq, p_tick, nullptr); });
	if (bits < r_bits) {
		r_bits = bits;
		return d;
	}
	return e;
}

struct GhostListContext {
	const SnapshotBaselines *store = nullptr;
	size_t cap = kMaxSlots;
	bool allow_removed = true;
	size_t count = 0;
	std::vector<GhostEntry> forms;
	size_t carried = 0;
	size_t delta_others = 0;
};

template <class A, MaybeConst<std::vector<OtherSoldier>> V, MaybeConst<std::vector<uint8_t>> R>
void ghost_list(A &r_a, V &r_others, R &r_removed, uint16_t p_seq, sim::Tick p_tick, GhostListContext &r_ctx) {
	size_t count = r_removed.size() + std::min(r_ctx.count, r_others.size());
	r_a.bits(count, kOthersCountBits);
	r_a.check("others count out of range", [&] { return count <= r_ctx.cap && r_a.fits(count * kRemovedEntryBits); });
	SlotSet seen;
	if constexpr (A::kReading) {
		for (size_t i = 0; i < count && r_a.ok(); ++i) {
			OtherSoldier o;
			GhostEntry e;
			ghost_entry(r_a, o, e, p_seq, p_tick, r_ctx.store);
			r_a.check("slot named twice", [&] { return seen.insert(o.slot); });
			r_a.check("removed ghost outside a Snapshot",
					[&] { return r_ctx.allow_removed || e.form != GhostForm::Removed; });
			if (!r_a.ok()) {
				break;
			}
			if (e.form == GhostForm::Removed) {
				r_removed.push_back(o.slot);
				continue;
			}
			r_ctx.delta_others += e.form == GhostForm::Delta ? 1u : 0u;
			r_others.push_back(o);
		}
		r_ctx.carried = r_others.size();
	} else {
		for (const uint8_t slot : r_removed) {
			OtherSoldier o;
			o.slot = slot;
			GhostEntry e;
			e.form = GhostForm::Removed;
			ghost_entry(r_a, o, e, p_seq, p_tick, nullptr);
		}
		const size_t n = std::min(r_ctx.count, r_others.size());
		for (size_t i = 0; i < n; ++i) {
			GhostEntry e = i < r_ctx.forms.size() ? r_ctx.forms[i] : GhostEntry();
			ghost_entry(r_a, r_others[i], e, p_seq, p_tick, nullptr);
		}
		r_ctx.carried = n;
	}
}

struct Octa {
	uint32_t u = 0;
	uint32_t v = 0;
};

double sign_nonneg(double p_x) {
	return p_x < 0.0 ? -1.0 : 1.0;
}

Octa octa_encode(const sim::Vec3 &p_dir, unsigned p_bits) {
	const double top = double((1u << p_bits) - 1u);
	double x = p_dir[0], y = p_dir[1], z = p_dir[2];
	const double n = std::fabs(x) + std::fabs(y) + std::fabs(z);
	if (!(n > 0.0) || !std::isfinite(n)) {
		x = 0.0;
		y = 0.0;
		z = 1.0;
	} else {
		x /= n;
		y /= n;
		z /= n;
	}
	if (z < 0.0) {
		const double fx = (1.0 - std::fabs(y)) * sign_nonneg(x);
		const double fy = (1.0 - std::fabs(x)) * sign_nonneg(y);
		x = fx;
		y = fy;
	}
	const auto code = [&](double p_c) {
		const double t = (std::clamp(p_c, -1.0, 1.0) + 1.0) * 0.5 * top + 0.5;
		return uint32_t(std::min(t, top));
	};
	return { code(x), code(y) };
}

sim::Vec3 octa_decode(Octa p_code, unsigned p_bits) {
	const uint32_t top_code = (1u << p_bits) - 1u;
	const double top = double(top_code);
	double x = double(std::min(p_code.u, top_code)) / top * 2.0 - 1.0;
	double y = double(std::min(p_code.v, top_code)) / top * 2.0 - 1.0;
	const double z = 1.0 - std::fabs(x) - std::fabs(y);
	if (z < 0.0) {
		const double fx = (1.0 - std::fabs(y)) * sign_nonneg(x);
		const double fy = (1.0 - std::fabs(x)) * sign_nonneg(y);
		x = fx;
		y = fy;
	}
	const double len = std::sqrt(x * x + y * y + z * z);
	return { float(x / len), float(y / len), float(z / len) };
}

template <class A, MaybeConst<Octa> O>
constexpr void serialize(A &r_a, O &r_o, unsigned p_bits) {
	r_a.bits(r_o.u, p_bits);
	r_a.bits(r_o.v, p_bits);
}

template <class A, MaybeConst<sim::Vec3> V>
void octa(A &r_a, V &r_dir, unsigned p_bits) {
	Octa code = r_a.encode([&] { return octa_encode(r_dir, p_bits); });
	serialize(r_a, code, p_bits);
	r_a.store(r_dir, [&] { return octa_decode(code, p_bits); });
}

constexpr double kFrameStep = 1.0 / 256.0;
constexpr unsigned kFrameWidthBits = 2;
static_assert(kMaxShotFrameBits - kMinShotFrameBits < (1u << kFrameWidthBits));

constexpr unsigned frame_bits(const ShotQuantization &p_frame) {
	return std::clamp<unsigned>(p_frame.position_bits, kMinShotFrameBits, kMaxShotFrameBits);
}

constexpr uint32_t frame_max_code(unsigned p_bits) {
	return (1u << p_bits) - 1u;
}

bool frame_codes(const sim::Vec3 &p_v, const ShotQuantization &p_frame, std::array<uint32_t, 3> &r_codes) {
	const uint32_t max_code = frame_max_code(frame_bits(p_frame));
	bool inside = true;
	for (size_t i = 0; i < 3; ++i) {
		const double t = (double(p_v[i]) - double(p_frame.origin_min[i])) / kFrameStep + 0.5;
		if (!(t >= 0.0) || !(t < double(max_code) + 1.0)) {
			inside = false;
		}
		r_codes[i] = !(t > 0.0) ? 0u : t >= double(max_code) ? max_code : uint32_t(t);
	}
	return inside;
}

sim::Vec3 frame_decode(const std::array<uint32_t, 3> &p_codes, const ShotQuantization &p_frame) {
	const uint32_t max_code = frame_max_code(frame_bits(p_frame));
	sim::Vec3 v{};
	for (size_t i = 0; i < 3; ++i) {
		v[i] = float(double(p_frame.origin_min[i]) + double(std::min(p_codes[i], max_code)) * kFrameStep);
	}
	return v;
}

template <class A, MaybeConst<std::array<uint32_t, 3>> C> constexpr void frame(A &r_a, C &r_codes, unsigned p_bits) {
	for (auto &c : r_codes) {
		r_a.bits(c, p_bits);
	}
}

template <class A, MaybeConst<uint8_t> B> constexpr void frame_width(A &r_a, B &r_bits) {
	r_a.coded(
			r_bits, kFrameWidthBits,
			[](uint8_t p_bits) {
				return uint32_t(std::clamp<unsigned>(p_bits, kMinShotFrameBits, kMaxShotFrameBits) - kMinShotFrameBits);
			},
			[](uint32_t p_code) { return uint8_t(kMinShotFrameBits + p_code); });
}

constexpr unsigned kTickFractionBits = 16;
constexpr int64_t kTickFractionScale = int64_t(1) << kTickFractionBits;

struct WireTime {
	uint32_t back = 0;
	uint32_t fraction = 0;
};

constexpr bool wire_time(sw::SimTime p_time, sim::Tick p_server_tick, WireTime &r_time) {
	using sw::kTimeUnitsPerTick;
	r_time = {};
	if (p_server_tick == 0) {
		return false;
	}
	const sw::SimTime end = sw::tick_end(p_server_tick);
	bool inside = true;
	sw::SimTime t = p_time;
	if (t >= end) {
		t = end - 1;
		inside = false;
	}
	if (t < 0) {
		t = 0;
		inside = false;
	}
	const sim::Tick tick = sw::tick_containing(t);
	r_time.back = uint32_t(p_server_tick - std::min(tick, p_server_tick));
	const int64_t within = t - sw::tick_start(p_server_tick - r_time.back);
	const int64_t f = (within * kTickFractionScale + kTimeUnitsPerTick / 2) / kTimeUnitsPerTick;
	r_time.fraction = uint32_t(std::clamp<int64_t>(f, 0, kTickFractionScale - 1));
	return inside;
}

constexpr sw::SimTime time_of(const WireTime &p_time, sim::Tick p_server_tick) {
	using sw::kTimeUnitsPerTick;
	return sw::tick_start(p_server_tick - p_time.back) + (int64_t(p_time.fraction) * kTimeUnitsPerTick + kTickFractionScale / 2) / kTickFractionScale;
}

template <class A, MaybeConst<sw::HitTarget> T>
constexpr bool serialize(A &r_a, T &r_t) {
	r_a.bits(r_t.id, 32);
	r_a.bits(r_t.team, 32);
	vec3(r_a, r_t.bound_center);
	r_a.f32(r_t.bound_radius);
	r_a.bits(r_t.spawn_protected, 1);
	uint8_t count = uint8_t(std::min<size_t>(r_t.capsule_count, sw::kMaxZoneCapsules));
	r_a.bits(count, 5);
	if (!r_a.valid([&] { return finite(r_t.bound_center) && finite(r_t.bound_radius) && count <= sw::kMaxZoneCapsules; })) {
		return false;
	}
	r_a.store(r_t.capsule_count, [&] { return count; });
	bool ok = true;
	for (uint8_t i = 0; i < count; ++i) {
		auto &c = r_t.capsules[i];
		vec3(r_a, c.a);
		vec3(r_a, c.b);
		r_a.f32(c.radius);
		r_a.bits(c.zone, 2);
		r_a.bits(c.capsule, 8);
		r_a.bits(c.property, 8);
		r_a.bits(c.flags, 8);
		ok = r_a.valid([&] { return finite(c.a) && finite(c.b) && finite(c.radius); }) && ok;
	}
	return ok;
}
static_assert(sw::kHitZoneCount == 4 && sw::kMaxZoneCapsules < 32);

template <class A, MaybeConst<TargetInfoRow> R>
constexpr bool serialize(A &r_a, R &r_row) {
	r_a.bits(r_row.slot, 8);
	r_a.bits(r_row.pose, 8);
	vec3(r_a, r_row.feet);
	r_a.bits(r_row.yaw, 16);
	const bool target = serialize(r_a, r_row.target);
	return r_a.valid([&] { return target && finite(r_row.feet) && r_row.slot < kMaxSlots && valid_pose(uint8_t(r_row.pose)); });
}

constexpr size_t kTargetRowMinBits = count_bits([](auto &r_a) {
	TargetInfoRow row{};
	serialize(r_a, row);
});

template <class A, MaybeConst<SpawnSweepRow> R>
constexpr bool serialize(A &r_a, R &r_row) {
	r_a.bits(r_row.index, 32);
	r_a.bits(r_row.ok, 1);
	vec3(r_a, r_row.point);
	vec3(r_a, r_row.settled);
	r_a.f32(r_row.lift);
	r_a.f32(r_row.shift);
	r_a.f32(r_row.gap);
	r_a.bits(r_row.grounded, 1);
	r_a.bits(r_row.overlapping, 1);
	return r_a.valid(
			[&] { return finite(r_row.point) && finite(r_row.settled) && finite(r_row.lift) && finite(r_row.shift) && finite(r_row.gap); });
}

constexpr size_t kSweepRowBits = count_bits([](auto &r_a) {
	SpawnSweepRow row{};
	serialize(r_a, row);
});

template <class A, MaybeConst<sw::ShotEvent> S>
constexpr bool serialize(A &r_a, S &r_s) {
	r_a.bits(r_s.time, 64);
	r_a.bits(r_s.spawn_time, 64);
	r_a.bits(r_s.seed, 64);
	r_a.bits(r_s.player_slot, 32);
	r_a.bits(r_s.shot_index, 32);
	r_a.bits(r_s.def, 16);
	r_a.bits(r_s.weapon_slot, 8);
	r_a.bits(r_s.pellets, 8);
	vec3(r_a, r_s.origin);
	vec3(r_a, r_s.aim);
	vec3(r_a, r_s.direction);
	r_a.f32(r_s.spread);
	r_a.f32(r_s.pellet_cone);
	r_a.f32(r_s.recoil.pitch);
	r_a.f32(r_s.recoil.yaw);
	r_a.bits(r_s.tracer, 1);
	r_a.f32(r_s.power);
	return r_a.valid([&] {
		return finite(r_s.origin) && finite(r_s.aim) && finite(r_s.direction) && finite(r_s.spread) && finite(r_s.pellet_cone) &&
				finite(r_s.recoil.pitch) && finite(r_s.recoil.yaw) && finite(r_s.power) && r_s.weapon_slot < sw::kMaxWeaponSlots && r_s.pellets >= 1 &&
				r_s.pellets <= sw::kMaxPellets;
	});
}

template <class A, MaybeConst<sw::DamageEvent> D>
constexpr bool serialize(A &r_a, D &r_d) {
	r_a.bits(r_d.time, 64);
	r_a.bits(r_d.attacker_slot, 32);
	r_a.bits(r_d.target, 32);
	r_a.bits(r_d.shot_index, 32);
	r_a.bits(r_d.def, 16);
	r_a.bits(r_d.pellet, 8);
	r_a.bits(r_d.kind, 2);
	r_a.bits(r_d.zone, 2);
	r_a.bits(r_d.capsule, 8);
	r_a.f32(r_d.distance);
	r_a.f32(r_d.base);
	r_a.f32(r_d.multiplier);
	r_a.f32(r_d.penetration);
	r_a.f32(r_d.amount);
	return r_a.valid([&] { return finite(r_d.distance) && finite(r_d.base) && finite(r_d.multiplier) && finite(r_d.penetration) && finite(r_d.amount); });
}
static_assert(uint8_t(sw::DamageKind::DudBlast) == 3);

template <class A, MaybeConst<sw::DetonationEvent> D>
constexpr bool serialize(A &r_a, D &r_d) {
	r_a.bits(r_d.time, 64);
	vec3(r_a, r_d.position);
	vec3(r_a, r_d.normal);
	r_a.bits(r_d.player_slot, 32);
	r_a.bits(r_d.shot_index, 32);
	r_a.bits(r_d.def, 16);
	r_a.bits(r_d.dud, 1);
	r_a.bits(r_d.timeout, 1);
	return r_a.valid([&] { return finite(r_d.position) && finite(r_d.normal); });
}

template <class A, MaybeConst<sim::Vec3> V, MaybeConst<uint32_t> S>
constexpr bool projectile(A &r_a, V &r_position, S &r_shot) {
	vec3(r_a, r_position);
	r_a.bits(r_shot, 32);
	return r_a.valid([&] { return finite(r_position); });
}

template <class A, MaybeConst<TraceDeath> D>
constexpr void serialize(A &r_a, D &r_d) {
	r_a.bits(r_d.victim, 8);
	r_a.bits(r_d.killer, 8);
	r_a.bits(r_d.shot_index, 32);
}

template <class T>
constexpr size_t fixed_bits() {
	return count_bits([](auto &r_a) {
		T value{};
		serialize(r_a, value);
	});
}

constexpr size_t kShotFullBits = fixed_bits<sw::ShotEvent>();
constexpr size_t kDamageFullBits = fixed_bits<sw::DamageEvent>();
constexpr size_t kDetonationFullBits = fixed_bits<sw::DetonationEvent>();
constexpr size_t kTraceDeathBits = fixed_bits<TraceDeath>();
constexpr size_t kProjectileBits = count_bits([](auto &r_a) {
	sim::Vec3 position{};
	uint32_t shot = 0;
	projectile(r_a, position, shot);
});

static_assert(kMaxTraceShots < 16 && kMaxTraceProjectiles < 16 && kMaxTraceDamage < 16 && kMaxTraceDetonations < 4 && kMaxTraceDeaths < 8);

template <class A, MaybeConst<TraceGunplayTick> T>
constexpr bool serialize(A &r_a, T &r_t, uint64_t &r_dropped) {
	r_a.bits(r_t.tick, 32);
	size_t shots = std::min(r_t.shots.size(), kMaxTraceShots);
	const size_t both = std::min(r_t.projectiles.size(), r_t.projectile_shots.size());
	size_t projectiles = std::min(both, kMaxTraceProjectiles);
	size_t damage = std::min(r_t.damage.size(), kMaxTraceDamage);
	size_t detonations = std::min(r_t.detonations.size(), kMaxTraceDetonations);
	size_t deaths = std::min(r_t.deaths.size(), kMaxTraceDeaths);
	r_dropped += (r_t.shots.size() - shots) + (std::max(r_t.projectiles.size(), r_t.projectile_shots.size()) - projectiles) + (r_t.damage.size() - damage) +
			(r_t.detonations.size() - detonations) + (r_t.deaths.size() - deaths);
	r_a.bits(shots, 4);
	r_a.bits(projectiles, 4);
	r_a.bits(damage, 4);
	r_a.bits(detonations, 2);
	r_a.bits(deaths, 3);
	if (!r_a.valid([&] {
				return shots <= kMaxTraceShots && projectiles <= kMaxTraceProjectiles && damage <= kMaxTraceDamage && detonations <= kMaxTraceDetonations &&
						deaths <= kMaxTraceDeaths &&
						r_a.fits(shots * kShotFullBits + projectiles * kProjectileBits + damage * kDamageFullBits + detonations * kDetonationFullBits +
								deaths * kTraceDeathBits);
			})) {
		return false;
	}
	shots = r_a.resize(r_t.shots, shots);
	projectiles = r_a.resize(r_t.projectiles, projectiles);
	r_a.resize(r_t.projectile_shots, projectiles);
	damage = r_a.resize(r_t.damage, damage);
	detonations = r_a.resize(r_t.detonations, detonations);
	deaths = r_a.resize(r_t.deaths, deaths);
	bool ok = true;
	for (size_t i = 0; i < shots; ++i) {
		ok = serialize(r_a, r_t.shots[i]) && ok;
	}
	for (size_t i = 0; i < projectiles; ++i) {
		ok = projectile(r_a, r_t.projectiles[i], r_t.projectile_shots[i]) && ok;
	}
	for (size_t i = 0; i < damage; ++i) {
		ok = serialize(r_a, r_t.damage[i]) && ok;
	}
	for (size_t i = 0; i < detonations; ++i) {
		ok = serialize(r_a, r_t.detonations[i]) && ok;
	}
	for (size_t i = 0; i < deaths; ++i) {
		serialize(r_a, r_t.deaths[i]);
	}
	return ok;
}

constexpr size_t kGunplayTickMinBits = count_bits([](auto &r_a) {
	TraceGunplayTick tick{};
	uint64_t dropped = 0;
	serialize(r_a, tick, dropped);
});

template <class A, MaybeConst<Hello> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.protocol, 16);
	if (r_m.protocol != kProtocolVersion) {
		return;
	}
	r_a.bits(r_m.game_build, 64);
	text(r_a, r_m.name, kMaxNameBytes, "bad name");
}

constexpr uint8_t kLastPhase = uint8_t(MatchPhase::LevelChange);

template <class A, MaybeConst<NextLevel> N> void serialize(A &r_a, N &r_n) {
	text(r_a, r_n.level, kMaxIdentBytes, "bad level or mode name");
	text(r_a, r_n.mode, kMaxIdentBytes, "bad level or mode name");
	digest(r_a, r_n.source_digest);
	r_a.bits(r_n.logic_digest, 64);
}

template <class A, MaybeConst<MatchInfo> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.protocol, 16);
	text(r_a, r_m.level, kMaxIdentBytes, "bad level or mode name");
	text(r_a, r_m.mode, kMaxIdentBytes, "bad level or mode name");
	r_a.bits(r_m.sim_hz, 16);
	r_a.bits(r_m.snapshot_divisor, 8);
	r_a.bits(r_m.slot, 8);
	r_a.bits(r_m.server_tick, 32);
	r_a.bits(r_m.phase, 8);
	digest(r_a, r_m.source_digest);
	r_a.bits(r_m.motor_hash, 64);
	r_a.bits(r_m.match_seed, 64);
	r_a.bits(r_m.weapon_hash, 64);
	r_a.bits(r_m.weapon_flags, 8);
	r_a.bits(r_m.kit_hash, 64);
	r_a.bits(r_m.max_rewind_ticks, 8);
	r_a.bits(r_m.logic_digest, 64);
	r_a.bits(r_m.rules_flags, 8);
	r_a.bits(r_m.sim_digest, 64);
	r_a.bits(r_m.round_id, 32);
	r_a.optional(r_m.next, [&](auto &r_next) { serialize(r_a, r_next); });
	r_a.check("unknown weapon flags", [&] { return (r_m.weapon_flags & ~kKnownWeaponFlags) == 0; });
	r_a.check("unknown rules flags", [&] { return (r_m.rules_flags & ~kKnownRulesFlags) == 0; });
	r_a.check("zero tick rate or snapshot divisor", [&] { return r_m.sim_hz != 0 && r_m.snapshot_divisor != 0; });
	r_a.check("slot out of range", [&] { return r_m.slot < kMaxSlots; });
	r_a.check("unknown phase", [&] { return uint8_t(r_m.phase) <= kLastPhase; });
}

template <class A, MaybeConst<ComponentDigests> D> constexpr void serialize(A &r_a, D &r_d) {
	r_a.bits(r_d.sim, 64);
	r_a.bits(r_d.motor, 64);
	r_a.bits(r_d.weapon, 64);
	r_a.bits(r_d.kit, 64);
	r_a.bits(r_d.logic, 64);
	r_a.bits(r_d.rules, 64);
}

template <class A, MaybeConst<Ready> M>
void serialize(A &r_a, M &r_m) {
	digest(r_a, r_m.source_digest);
	r_a.optional(r_m.digests, [&](auto &r_digests) { serialize(r_a, r_digests); });
}

template <class A, MaybeConst<Spawned> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.slot, 8);
	r_a.bits(r_m.spawn_index, 32);
	const bool state = serialize(r_a, r_m.state);
	r_a.bits(r_m.kit, 8);
	r_a.bits(r_m.team, 8);
	r_a.bits(r_m.revived, 1);
	for (auto &def : r_m.defs) {
		r_a.coded(
				def, kWireDefBits, [](uint16_t p_def) { return p_def < kMaxWireDefs ? uint32_t(p_def) : kNoWireDef; },
				[](uint32_t p_code) { return p_code == kNoWireDef ? sw::kNoWeapon : uint16_t(p_code); });
	}
	r_a.bits(r_m.specializations, 32);
	r_a.check("slot out of range", [&] { return r_m.slot < kMaxSlots; });
	r_a.check("state field out of range", [&] { return state; });
	r_a.check("kit or team out of range", [&] { return r_m.kit < kMaxKits && r_m.team <= kMaxTeam; });
}

template <class A, MaybeConst<Loading> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.round_id, 32);
	r_a.bits(r_m.stage, 8);
	r_a.bits(r_m.permille, 16);
	r_a.bits(r_m.warmth, 8);
	r_a.bits(r_m.eta_s, 16);
	r_a.check("progress above 1000 permille", [&] { return r_m.permille <= 1000; });
	r_a.check("unknown warmth", [&] { return uint8_t(r_m.warmth) <= uint8_t(LoadWarmth::Cold); });
}

template <class A, MaybeConst<Kick> M>
void serialize(A &r_a, M &r_m) {
	text(r_a, r_m.reason, kMaxTextBytes, "bad reason text");
	bool coded = r_m.code != KickReason::Protocol;
	if constexpr (A::kReading) {
		coded = r_a.fits(1);
	}
	if (coded) {
		r_a.bits(r_m.code, 8);
		r_a.check("unknown kick reason", [&] {
			return r_m.code != KickReason::Protocol && uint8_t(r_m.code) <= uint8_t(KickReason::LoadStalled);
		});
	}
}

template <class A, MaybeConst<DebugRequest> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.kind, 8);
	r_a.bits(r_m.id, 32);
	vec3(r_a, r_m.position);
	r_a.bits(r_m.yaw, 16);
	r_a.bits(r_m.index, 32);
	r_a.bits(r_m.ticks, 32);
	r_a.bits(r_m.slot, 8);
	r_a.bits(r_m.pose, 8);
	r_a.check("unknown kind", [&] {
		return uint8_t(r_m.kind) >= uint8_t(DebugKind::Teleport) &&
				uint8_t(r_m.kind) <= uint8_t(DebugKind::VehicleRadar);
	});
	r_a.check("slot or pose out of range", [&] { return r_m.slot < kMaxSlots && valid_pose(uint8_t(r_m.pose)); });
	r_a.check("position out of range", [&] { return in_world(r_m.position); });
	r_a.check("tick count above kMaxTraceTicks", [&] { return r_m.ticks <= kMaxTraceTicks; });
}

template <class A, MaybeConst<DebugReport> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.id, 32);
	r_a.bits(r_m.ok, 1);
	text(r_a, r_m.text, kMaxTextBytes, "bad text");

	uint64_t rows = std::min(r_m.sweep.size(), kMaxSweepRows);
	r_a.varint(rows);
	r_a.require("bad sweep row count", [&] { return rows <= kMaxSweepRows && r_a.fits(rows * kSweepRowBits); });
	rows = r_a.resize(r_m.sweep, size_t(rows));
	for (size_t i = 0; i < rows && r_a.ok(); ++i) {
		const bool valid = serialize(r_a, r_m.sweep[i]);
		r_a.check("non-finite sweep value", [&] { return valid; });
	}

	uint64_t states = std::min<size_t>(r_m.trace.size(), kMaxTraceTicks);
	r_a.varint(states);
	r_a.require("bad trace count", [&] { return states <= kMaxTraceTicks && r_a.fits(states * kOwnStateBits); });
	states = r_a.resize(r_m.trace, size_t(states));
	for (size_t i = 0; i < states && r_a.ok(); ++i) {
		const bool valid = serialize(r_a, r_m.trace[i]);
		r_a.check("trace state field out of range", [&] { return valid; });
	}

	uint64_t targets = std::min(r_m.targets.size(), kMaxTargetRows);
	r_a.varint(targets);
	r_a.require("bad target row count", [&] { return targets <= kMaxTargetRows && r_a.fits(targets * kTargetRowMinBits); });
	targets = r_a.resize(r_m.targets, size_t(targets));
	for (size_t i = 0; i < targets && r_a.ok(); ++i) {
		const bool valid = serialize(r_a, r_m.targets[i]);
		r_a.check("target row field out of range", [&] { return valid; });
	}

	uint64_t dropped = r_m.trace_dropped;
	uint64_t ticks = std::min<size_t>(r_m.trace_gunplay.size(), kMaxTraceTicks);
	r_a.varint(ticks);
	r_a.require("bad gunplay trace count", [&] { return ticks <= kMaxTraceTicks && r_a.fits(ticks * kGunplayTickMinBits); });
	ticks = r_a.resize(r_m.trace_gunplay, size_t(ticks));
	for (size_t i = 0; i < ticks && r_a.ok(); ++i) {
		const bool valid = serialize(r_a, r_m.trace_gunplay[i], dropped);
		r_a.check("gunplay trace field out of range", [&] { return valid; });
	}
	uint32_t sent_dropped = uint32_t(std::min<uint64_t>(dropped, 0xFFFFFFFFull));
	r_a.bits(sent_dropped, 32);
	r_a.store(r_m.trace_dropped, [&] { return sent_dropped; });
}

struct SnapshotContext {
	const SnapshotBases *bases = nullptr;
	const SnapshotBaselines *store = nullptr;
	bool own_delta = false;
	bool weapons_delta = false;
	GhostListContext list;
};

template <class A, MaybeConst<Snapshot> M> void serialize(A &r_a, M &r_m, SnapshotContext &r_ctx) {
	r_a.bits(r_m.seq, 16);
	r_a.bits(r_m.server_tick, 32);
	r_a.bits(r_m.applied_sequence, 32);
	r_a.bits(r_m.applied_repeated, 1);
	r_a.bits(r_m.command_buffer_ticks, 8);
	r_a.bits(r_m.sequence_echo, 16);
	r_a.bits(r_m.echo_hold_100us, 16);
	r_a.bits(r_m.own_events, 16);
	r_a.optional(r_m.own, [&](auto &r_own) {
		bool own_delta = r_ctx.own_delta;
		r_a.bits(own_delta, 1);
		const sim::SoldierState *base = nullptr;
		const WeaponsWire *base_weapons = nullptr;
		sim::Tick base_tick = 0;
		if (!own_delta) {
			const bool valid = serialize(r_a, r_own);
			r_a.check("own state field out of range", [&] { return valid; });
		} else {
			uint8_t back = r_ctx.bases != nullptr ? r_ctx.bases->own.back : uint8_t(0);
			r_a.bits(back, kGhostBackBits);
			if constexpr (A::kReading) {
				base = r_ctx.store != nullptr && back != 0
						? r_ctx.store->own(uint16_t(r_m.seq - back), base_tick, base_weapons)
						: nullptr;
				r_a.check("missing own baseline", [&] { return base != nullptr; });
				r_a.check("stale own baseline",
						[&] { return base_tick < r_m.server_tick && r_m.server_tick - base_tick <= kMaxDeltaTicks; });
				if (!r_a.ok()) {
					return;
				}
			} else {
				base = &r_ctx.bases->own.state;
				base_weapons = r_ctx.bases->own.weapons ? &*r_ctx.bases->own.weapons : nullptr;
				base_tick = r_ctx.bases->own.tick;
			}
			delta(r_a, r_own, *base, r_m.server_tick);
			r_a.check("own state field out of range", [&] { return state_in_range(r_own); });
		}
		r_a.check("own state tick differs from the server tick", [&] { return r_own.tick == r_m.server_tick; });
		r_a.optional(r_m.own_weapons, [&](auto &r_weapons) {
			bool weapons_delta = r_ctx.weapons_delta;
			if (own_delta) {
				r_a.bits(weapons_delta, 1);
			} else {
				r_a.store(weapons_delta, [] { return false; });
			}
			if (!weapons_delta) {
				serialize(r_a, r_weapons, kOwnWeaponsFaults);
				return;
			}
			r_a.check("missing own weapons baseline", [&] { return base_weapons != nullptr; });
			if (!r_a.ok()) {
				return;
			}
			const int64_t shift = sw::tick_start(r_m.server_tick) - sw::tick_start(base_tick);
			delta(r_a, r_weapons, *base_weapons, shift);
			r_a.check("own weapons delta not canonical", [&] {
				WeaponsWire canonical;
				return canonical_weapons(r_weapons, canonical) && canonical == r_weapons;
			});
		});
		r_a.optional(r_m.own_suppression, [&](auto &r_suppression) {
			r_a.bits(r_suppression.level, 16);
			r_a.bits(r_suppression.age, 12);
			r_a.check("own suppression without a level", [&] { return r_suppression.level != 0; });
		});
		r_a.optional(r_m.own_lock, [&](auto &r_lock) {
			r_a.bits(r_lock.target, 16);
			r_a.bits(r_lock.amount, 8);
			r_a.bits(r_lock.locked, 1);
			r_a.check("own lock locked on no target", [&] { return !r_lock.locked || r_lock.target != kNoLockWire; });
		});
		r_a.optional(r_m.own_seat_weapon, [&](auto &r_seat) {
			r_a.bits(r_seat.weapon, 4);
			r_a.bits(r_seat.magazine, 16);
			r_a.bits(r_seat.heat, 8);
			r_a.bits(r_seat.reloading, 1);
		});
		r_a.optional(r_m.own_enter_target, [&](auto &r_target) { r_a.bits(r_target, 16); });
	});
	r_ctx.list.cap = kMaxSlots;
	r_ctx.list.allow_removed = true;
	ghost_list(r_a, r_m.others, r_m.removed, r_m.seq, r_m.server_tick, r_ctx.list);
}

template <class A, MaybeConst<SnapshotOthers> M> void serialize(A &r_a, M &r_m, GhostListContext &r_ctx) {
	r_a.bits(r_m.seq, 16);
	r_a.bits(r_m.server_tick, 32);
	r_ctx.cap = kMaxSlots - 1;
	r_ctx.allow_removed = false;
	std::vector<uint8_t> none;
	ghost_list(r_a, r_m.others, none, r_m.seq, r_m.server_tick, r_ctx);
}

size_t own_state_delta_bits(const sim::SoldierState &p_own, const sim::SoldierState &p_base, sim::Tick p_tick) {
	return count_bits([&](auto &r_a) { delta(r_a, p_own, p_base, p_tick); });
}

size_t weapons_bits(const WeaponsWire &p_wire) {
	BitWriter w(kMaxDatagramBytes * 4);
	write_weapons_wire(w, p_wire);
	return w.bit_count();
}

void choose_own(const Snapshot &p_snapshot, const SnapshotBases &p_bases, SnapshotContext &r_ctx) {
	const OwnBaseline &b = p_bases.own;
	if (!p_snapshot.own || p_snapshot.own->tick != p_snapshot.server_tick || b.back < 1 || b.back > kMaxBaselineBack ||
			b.tick >= p_snapshot.server_tick || p_snapshot.server_tick - b.tick > kMaxDeltaTicks) {
		return;
	}
	const size_t state_delta = own_state_delta_bits(*p_snapshot.own, b.state, p_snapshot.server_tick);
	size_t weapons_absolute = 0;
	size_t weapons_delta = 0;
	bool weapons_usable = false;
	if (p_snapshot.own_weapons) {
		weapons_absolute = weapons_bits(*p_snapshot.own_weapons);
		WeaponsWire canonical;
		if (b.weapons && canonical_weapons(*p_snapshot.own_weapons, canonical) &&
				canonical == *p_snapshot.own_weapons) {
			const int64_t shift = sw::tick_start(p_snapshot.server_tick) - sw::tick_start(b.tick);
			weapons_delta = count_bits([&](auto &r_a) { delta(r_a, *p_snapshot.own_weapons, *b.weapons, shift); });
			weapons_usable = weapons_delta < weapons_absolute;
		}
	}
	const size_t absolute = count_bits([&](auto &r_a) { serialize(r_a, *p_snapshot.own); }) + weapons_absolute;
	const size_t with_delta = kGhostBackBits + state_delta +
			(p_snapshot.own_weapons ? 1u + (weapons_usable ? weapons_delta : weapons_absolute) : 0u);
	if (with_delta < absolute) {
		r_ctx.own_delta = true;
		r_ctx.weapons_delta = weapons_usable;
	}
}

bool slots_in_range(const std::vector<OtherSoldier> &p_others, const std::vector<uint8_t> &p_removed) {
	for (const OtherSoldier &o : p_others) {
		if (o.slot >= kMaxSlots) {
			return false;
		}
	}
	for (const uint8_t r : p_removed) {
		if (r >= kMaxSlots) {
			return false;
		}
	}
	return true;
}

template <class M, class Context> size_t written_bits(const M &p_message, Context p_context) {
	BitWriter w(kMaxReliableBytes);
	BitWriteArchive archive(w);
	serialize(archive, p_message, p_context);
	return w.overflowed() ? std::numeric_limits<size_t>::max() : kTypeBits + w.bit_count();
}

template <class M, class Context>
size_t plan_list(const M &p_message, Context &r_ctx, GhostListContext &r_list, std::span<const OtherBaseline> p_bases,
		size_t p_max_bytes, size_t p_required, size_t p_required_bytes) {
	r_list.count = 0;
	size_t bits = written_bits(p_message, r_ctx);
	const size_t budget = std::min(p_max_bytes, kMaxDatagramBytes) * 8;
	const size_t required_budget = std::max(budget, std::min(p_required_bytes, kMaxDatagramBytes) * 8);
	r_list.forms.clear();
	r_list.delta_others = 0;
	for (size_t i = 0; i < p_message.others.size(); ++i) {
		size_t entry = 0;
		const GhostEntry e = choose_form(p_message.others[i], p_bases, i, p_message.seq, p_message.server_tick, entry);
		const size_t cap = i < p_required ? required_budget : budget;
		if (bits > cap || entry > cap - bits) {
			break;
		}
		bits += entry;
		r_list.forms.push_back(e);
		r_list.delta_others += e.form == GhostForm::Delta ? 1u : 0u;
	}
	r_list.count = r_list.forms.size();
	return r_list.count;
}

constexpr unsigned kShotDirBits = 16;
constexpr unsigned kShotAimBits = 12;
constexpr unsigned kShotBackBits = 3;
constexpr unsigned kShotDeltaBits = 4;
constexpr unsigned kPelletBits = 6;
constexpr unsigned kConeBits = 13;
constexpr double kConeScale = 64.0;
constexpr unsigned kPowerBits = 12;
static_assert(sw::kMaxPellets == 64, "pellets travel as pellets - 1 in 6 bits");
static_assert(sw::kMaxAngle < double(1u << kConeBits) / kConeScale);
static_assert(kMaxShotTicksBack < (1u << kShotBackBits));

struct ShotCodes {
	uint8_t slot = 0;
	uint32_t index = 0;
	uint8_t def = 0;
	WireTime time;
	std::array<uint32_t, 3> origin{};
	Octa direction;
	uint8_t pellets = 1;
	bool tracer = false;
	Octa aim;
	uint32_t cone = 0;
	bool has_power = false;
	uint32_t power = 0;
	bool has_target = false;
	uint16_t target = 0;
	bool vehicle = false;
};

struct ShotIndexChain {
	std::array<bool, kMaxSlots> have{};
	std::array<uint32_t, kMaxSlots> prev{};
};

constexpr uint32_t short_delta(uint32_t p_index, uint32_t p_prev) {
	const uint32_t delta = p_index - p_prev;
	return delta >= 1 && delta < (1u << kShotDeltaBits) ? delta : 0;
}

template <class A, MaybeConst<ShotCodes> C>
constexpr void serialize(A &r_a, C &r_c, ShotIndexChain &r_chain, sim::Tick p_server_tick, unsigned p_position_bits) {
	r_a.bits(r_c.slot, kWireSlotBits);
	const bool have = r_chain.have[r_c.slot];
	const uint32_t prev = r_chain.prev[r_c.slot];
	if (!have) {
		r_a.bits(r_c.index, 32);
	} else {
		uint32_t delta = short_delta(r_c.index, prev);
		r_a.bits(delta, kShotDeltaBits);
		if (delta == 0) {
			r_a.bits(r_c.index, 32);
		} else {
			r_a.store(r_c.index, [&] { return prev + delta; });
		}
	}
	r_a.bits(r_c.def, 8);
	r_a.bits(r_c.vehicle, 1);
	r_a.bits(r_c.time.back, kShotBackBits);
	r_a.bits(r_c.time.fraction, kTickFractionBits);
	frame(r_a, r_c.origin, p_position_bits);
	serialize(r_a, r_c.direction, kShotDirBits);
	r_a.coded(r_c.pellets, kPelletBits, [](uint8_t p_pellets) { return uint32_t(p_pellets - 1); }, [](uint32_t p_code) { return uint8_t(p_code + 1); });
	r_a.bits(r_c.tracer, 1);
	if (r_c.tracer) {
		serialize(r_a, r_c.aim, kShotAimBits);
	}
	if (r_c.pellets > 1) {
		r_a.bits(r_c.cone, kConeBits);
	}
	r_a.bits(r_c.has_power, 1);
	if (r_c.has_power) {
		r_a.bits(r_c.power, kPowerBits);
	}
	r_a.bits(r_c.has_target, 1);
	if (r_c.has_target) {
		r_a.bits(r_c.target, 16);
	}
	r_a.check("shot lock target out of range", [&] { return !r_c.has_target || r_c.target != kNoLockWire; });
	r_a.check("def out of range", [&] { return r_c.def < kMaxWireDefs; });
	r_a.check("shot time before tick 1", [&] { return r_c.time.back < p_server_tick; });
	r_a.check("shot index repeated", [&] { return !have || r_c.index != prev; });
	r_chain.have[r_c.slot] = true;
	r_chain.prev[r_c.slot] = r_c.index;
}

constexpr size_t kShotMinBits = count_bits([](auto &r_a) {
	ShotCodes codes{};
	ShotIndexChain chain{};
	chain.have[codes.slot] = true;
	chain.prev[codes.slot] = codes.index - 1;
	serialize(r_a, codes, chain, sim::Tick(0), kMinShotFrameBits);
});
static_assert(kShotMinBits == 140);

size_t shot_bits(const ShotCodes &p_codes, ShotIndexChain &r_chain, unsigned p_position_bits) {
	return count_bits([&](auto &r_a) { serialize(r_a, p_codes, r_chain, sim::Tick(0), p_position_bits); });
}

struct ShotEventsWire {
	sim::Tick server_tick = 0;
	uint8_t position_bits = kMinShotFrameBits;
	std::vector<ShotCodes> shots;
};

bool distinct_shots(const std::vector<ShotCodes> &p_shots) {
	for (size_t i = 0; i < p_shots.size(); ++i) {
		for (size_t j = i + 1; j < p_shots.size(); ++j) {
			if (p_shots[i].slot == p_shots[j].slot && p_shots[i].index == p_shots[j].index) {
				return false;
			}
		}
	}
	return true;
}

template <class A, MaybeConst<ShotEventsWire> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.server_tick, 32);
	frame_width(r_a, r_m.position_bits);
	size_t count = r_m.shots.size();
	r_a.bits(count, 8);
	r_a.check("shot count out of range", [&] { return count <= kMaxShotsPerDatagram && r_a.fits(count * kShotMinBits); });
	count = r_a.resize(r_m.shots, count);
	ShotIndexChain chain;
	for (size_t i = 0; i < count && r_a.ok(); ++i) {
		serialize(r_a, r_m.shots[i], chain, r_m.server_tick, r_m.position_bits);
	}
	r_a.check("shot named twice", [&] { return distinct_shots(r_m.shots); });
}

std::optional<ShotCodes> shot_codes(const RemoteShot &p_shot, const ShotQuantization &p_frame, sim::Tick p_server_tick) {
	ShotCodes c;
	if (p_shot.slot >= kMaxSlots || p_shot.def >= kMaxWireDefs || p_shot.pellets < 1 || p_shot.pellets > sw::kMaxPellets) {
		return std::nullopt;
	}
	if (!wire_time(p_shot.time, p_server_tick, c.time) || c.time.back > kMaxShotTicksBack) {
		return std::nullopt;
	}
	if (!frame_codes(p_shot.origin, p_frame, c.origin)) {
		return std::nullopt;
	}
	c.slot = p_shot.slot;
	c.index = p_shot.shot_index;
	c.def = uint8_t(p_shot.def);
	c.vehicle = p_shot.vehicle;
	c.direction = octa_encode(p_shot.direction, kShotDirBits);
	c.pellets = p_shot.pellets;
	c.tracer = p_shot.tracer;
	if (c.tracer) {
		c.aim = octa_encode(p_shot.aim, kShotAimBits);
	}
	if (c.pellets > 1) {
		const double cone = std::isfinite(p_shot.pellet_cone) ? std::clamp(double(p_shot.pellet_cone), 0.0, double(sw::kMaxAngle)) : 0.0;
		c.cone = std::min(uint32_t(cone * kConeScale + 0.5), (1u << kConeBits) - 1u);
	}
	c.has_power = p_shot.power != 1.0f;
	if (c.has_power) {
		const double top = double((1u << kPowerBits) - 1u);
		const double power = std::isfinite(p_shot.power) ? std::clamp(double(p_shot.power), 0.0, double(sw::kMaxPower)) : 0.0;
		c.power = std::min(uint32_t(power / double(sw::kMaxPower) * top + 0.5), (1u << kPowerBits) - 1u);
	}
	c.target = lock_wire(p_shot.lock_target);
	c.has_target = c.target != kNoLockWire;
	return c;
}

RemoteShot shot_from_codes(const ShotCodes &p_c, const ShotQuantization &p_frame, sim::Tick p_server_tick) {
	RemoteShot s;
	s.slot = p_c.slot;
	s.shot_index = p_c.index;
	s.def = p_c.def;
	s.vehicle = p_c.vehicle;
	s.time = time_of(p_c.time, p_server_tick);
	s.origin = frame_decode(p_c.origin, p_frame);
	s.direction = octa_decode(p_c.direction, kShotDirBits);
	s.pellets = p_c.pellets;
	s.tracer = p_c.tracer;
	if (p_c.tracer) {
		s.aim = octa_decode(p_c.aim, kShotAimBits);
	}
	if (p_c.pellets > 1) {
		s.pellet_cone = float(double(p_c.cone) / kConeScale);
	}
	if (p_c.has_power) {
		s.power = float(double(p_c.power) / double((1u << kPowerBits) - 1u) * double(sw::kMaxPower));
	}
	s.lock_target = p_c.has_target ? lock_target_of(p_c.target) : sw::kNoLockTarget;
	return s;
}

constexpr unsigned kHpBits = 24;
constexpr double kHpScale = 100.0;

constexpr uint32_t kHpMaxCode = 10'000'000;
static_assert(kHpMaxCode < (1u << kHpBits));
constexpr unsigned kNormalBits = 8;

constexpr uint32_t hp_code(float p_hp, size_t &r_clamped) {
	const double t = double(p_hp) * kHpScale + 0.5;
	if (!(t >= 0.0) || !(t < double(kHpMaxCode) + 1.0)) {
		++r_clamped;
	}
	return !(t > 0.0) ? 0u : t >= double(kHpMaxCode) ? kHpMaxCode : uint32_t(t);
}

constexpr float hp_value(uint32_t p_code) {
	return float(double(p_code) / kHpScale);
}

struct CombatFrame {
	const ShotQuantization &frame;
	sim::Tick server_tick = 0;
	size_t clamped = 0;
};

template <class A, MaybeConst<float> F>
constexpr bool hp(A &r_a, F &r_value, CombatFrame &r_f) {
	uint32_t code = r_a.encode([&] { return hp_code(r_value, r_f.clamped); });
	r_a.bits(code, kHpBits);
	r_a.store(r_value, [&] { return hp_value(code); });
	return code <= kHpMaxCode;
}

template <class A, MaybeConst<sim::Vec3> V>
void frame_position(A &r_a, V &r_position, CombatFrame &r_f) {
	std::array<uint32_t, 3> codes = r_a.encode([&] {
		std::array<uint32_t, 3> c{};
		if (!frame_codes(r_position, r_f.frame, c)) {
			++r_f.clamped;
		}
		return c;
	});
	frame(r_a, codes, frame_bits(r_f.frame));
	r_a.store(r_position, [&] { return frame_decode(codes, r_f.frame); });
}

template <class A, MaybeConst<sw::SimTime> T>
constexpr void event_time(A &r_a, T &r_time, CombatFrame &r_f, const char *p_why) {
	const WireTime code = r_a.encode([&] {
		WireTime t;
		if (!wire_time(r_time, r_f.server_tick, t)) {
			++r_f.clamped;
		}
		return t;
	});
	uint64_t back = code.back;
	uint32_t fraction = code.fraction;
	r_a.varint(back);
	r_a.bits(fraction, kTickFractionBits);
	r_a.check(p_why, [&] { return back < r_f.server_tick; });
	r_a.store(r_time, [&] { return time_of({ uint32_t(back), fraction }, r_f.server_tick); });
}

template <class A, MaybeConst<HitEvent> H>
void serialize(A &r_a, H &r_h, CombatFrame &r_f) {
	r_a.bits(r_h.victim, kWireSlotBits);
	r_a.bits(r_h.shooter, kWireSlotBits);
	r_a.bits(r_h.shot_index, 32);
	r_a.coded(
			r_h.pellet, kPelletBits,
			[&](uint8_t p_pellet) {
				if (p_pellet >= sw::kMaxPellets) {
					++r_f.clamped;
				}
				return std::min<uint32_t>(p_pellet, sw::kMaxPellets - 1);
			},
			[](uint32_t p_code) { return uint8_t(p_code); });
	r_a.bits(r_h.zone, 2);
	const bool damage = hp(r_a, r_h.damage, r_f);
	const bool health = hp(r_a, r_h.health_after, r_f);
	r_a.check("hit amount out of range", [&] { return damage && health; });
	frame_position(r_a, r_h.position, r_f);
	octa(r_a, r_h.normal, kNormalBits);
	event_time(r_a, r_h.time, r_f, "hit time out of range");
	r_a.bits(r_h.kind, 2);
	r_a.bits(r_h.bone, kHitBoneBits);
	r_a.bits(r_h.impact, kHitImpactBits);
	// WHY: a hit whose damage event found no impact or detonation (a vehicle weapon's) has no direction; octa would
	// turn that zero into +z.
	bool directed = r_a.encode([&] {
		const sim::Vec3 &d = r_h.direction;
		return finite(d) && d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 0.0f;
	});
	r_a.bits(directed, 1);
	if (directed) {
		octa(r_a, r_h.direction, kNormalBits);
	} else {
		r_a.store(r_h.direction, [] { return sim::Vec3{}; });
	}
}

template <class A, MaybeConst<DeathEvent> D>
void serialize(A &r_a, D &r_d, CombatFrame &r_f) {
	r_a.bits(r_d.victim, kWireSlotBits);
	bool killer = r_d.killer != kNoKiller;
	r_a.bits(killer, 1);
	if (killer) {
		r_a.bits(r_d.killer, kWireSlotBits);
	} else {
		r_a.store(r_d.killer, [] { return kNoKiller; });
	}
	r_a.coded(
			r_d.def, kWireDefBits,
			[&](uint16_t p_def) {
				if (p_def != sw::kNoWeapon && p_def >= kMaxWireDefs) {
					++r_f.clamped;
				}
				return p_def < kMaxWireDefs ? uint32_t(p_def) : kNoWireDef;
			},
			[](uint32_t p_code) { return p_code == kNoWireDef ? sw::kNoWeapon : uint16_t(p_code); });
	r_a.bits(r_d.zone, 2);
	r_a.bits(r_d.shot_index, 32);
	r_a.bits(r_d.headshot, 1);
	event_time(r_a, r_d.time, r_f, "death time out of range");
	uint32_t killer_hp = r_a.encode([&] { return hp_code(r_d.killer_health, r_f.clamped); });
	bool stamped = r_d.respawn_tick != 0 || r_d.revive_until != 0 || killer_hp != 0;
	r_a.bits(stamped, 1);
	if (stamped) {
		r_a.bits(r_d.respawn_tick, 32);
		r_a.bits(r_d.revive_until, 32);
		r_a.bits(killer_hp, kHpBits);
		r_a.check("killer health out of range", [&] { return killer_hp <= kHpMaxCode; });
		r_a.store(r_d.killer_health, [&] { return hp_value(killer_hp); });
	}
	auto &rec = r_d.record;
	r_a.bits(rec.valid, 1);
	if (rec.valid) {
		uint32_t forward = r_a.encode([&] { return uint32_t(int32_t(rec.forward_speed) + 1); });
		uint32_t right = r_a.encode([&] { return uint32_t(int32_t(rec.right_speed) + 1); });
		r_a.bits(forward, 2);
		r_a.bits(right, 2);
		r_a.check("death speed sign out of range", [&] { return forward <= 2 && right <= 2; });
		r_a.store(rec.forward_speed, [&] { return int8_t(int32_t(forward) - 1); });
		r_a.store(rec.right_speed, [&] { return int8_t(int32_t(right) - 1); });
		r_a.bits(rec.direction, 3);
		r_a.check("death hit direction out of range",
				[&] { return uint32_t(rec.direction) <= uint32_t(core::gameplay::DeathHitDirection::None); });
		r_a.bits(rec.bone, 3);
		r_a.check("death bone out of range",
				[&] { return uint32_t(rec.bone) <= uint32_t(core::gameplay::DeathBone::LeftLeg); });
		r_a.bits(rec.explosion, 1);
		r_a.bits(rec.sprinting, 1);
		r_a.bits(rec.animation_index, 3);
		r_a.check("death animation index out of range",
				[&] { return rec.animation_index < core::gameplay::kDeathAnimationVariants; });
		r_a.bits(rec.random, core::gameplay::kDeathRandomBits);
		bool impact = rec.impact_type != core::gameplay::kNoDeathImpactType;
		r_a.bits(impact, 1);
		uint32_t impact_code = r_a.encode([&] { return impact ? uint32_t(rec.impact_type) : 0u; });
		if (impact) {
			r_a.bits(impact_code, kDeathImpactTypeBits);
			r_a.check("death impact type out of range", [&] { return impact_code < (1u << kDeathImpactTypeBits); });
		}
		r_a.store(rec.impact_type, [&] { return impact ? uint8_t(impact_code) : core::gameplay::kNoDeathImpactType; });
	}
}

template <class A, MaybeConst<DetonationWire> D>
void serialize(A &r_a, D &r_d, CombatFrame &r_f) {
	r_a.bits(r_d.shooter, kWireSlotBits);
	r_a.bits(r_d.shot_index, 32);
	r_a.bits(r_d.def, kWireDefBits);
	frame_position(r_a, r_d.position, r_f);
	octa(r_a, r_d.normal, kNormalBits);
	r_a.bits(r_d.dud, 1);
	r_a.bits(r_d.vehicle, 1);
	event_time(r_a, r_d.time, r_f, "detonation time out of range");
	r_a.check("detonation without a weapon def", [&] { return r_d.def < kMaxWireDefs; });
}

template <class A, MaybeConst<ReviveEvent> V>
constexpr void serialize(A &r_a, V &r_v, CombatFrame &r_f) {
	r_a.bits(r_v.reviver, kWireSlotBits);
	r_a.bits(r_v.revived, kWireSlotBits);
	uint64_t back = r_a.encode([&] {
		if (r_v.tick > r_f.server_tick) {
			++r_f.clamped;
		}
		return uint64_t(r_v.tick <= r_f.server_tick ? r_f.server_tick - r_v.tick : 0u);
	});
	r_a.varint(back);
	r_a.check("revive tick out of range", [&] { return back <= r_f.server_tick; });
	r_a.store(r_v.tick, [&] { return sim::Tick(r_f.server_tick - back); });
}

constexpr ShotQuantization kNoFrame{};

template <class T>
size_t combat_min_bits() {
	return count_bits([](auto &r_a) {
		T event{};
		if constexpr (std::is_same_v<T, DeathEvent>) {
			event.killer = kNoKiller;
		}
		CombatFrame f{ kNoFrame };
		serialize(r_a, event, f);
	});
}

const size_t kHitMinBits = combat_min_bits<HitEvent>();
const size_t kDeathMinBits = combat_min_bits<DeathEvent>();
const size_t kDetonationMinBits = combat_min_bits<DetonationWire>();
const size_t kReviveMinBits = combat_min_bits<ReviveEvent>();

template <class A, class V>
void combat_list(A &r_a, V &r_events, uint64_t p_count, CombatFrame &r_f) {
	const size_t count = r_a.resize(r_events, size_t(p_count));
	for (size_t i = 0; i < count && r_a.ok(); ++i) {
		serialize(r_a, r_events[i], r_f);
	}
}

template <class A, MaybeConst<CombatEvents> M>
void serialize(A &r_a, M &r_m, const ShotQuantization &p_frame, size_t &r_clamped) {
	r_a.bits(r_m.server_tick, 32);
	ShotQuantization frame = p_frame;
	frame_width(r_a, frame.position_bits);
	r_a.store(r_m.position_bits, [&] { return frame.position_bits; });
	uint64_t hits = r_m.hits.size();
	uint64_t deaths = r_m.deaths.size();
	uint64_t detonations = r_m.detonations.size();
	uint64_t revives = r_m.revives.size();
	r_a.varint(hits);
	r_a.varint(deaths);
	r_a.varint(detonations);
	r_a.varint(revives);
	r_a.check("event count out of range", [&] {
		return hits <= kMaxCombatEventsPerMessage && deaths <= kMaxCombatEventsPerMessage && detonations <= kMaxCombatEventsPerMessage &&
				revives <= kMaxCombatEventsPerMessage && hits + deaths + detonations + revives <= kMaxCombatEventsPerMessage &&
				r_a.fits(hits * kHitMinBits + deaths * kDeathMinBits + detonations * kDetonationMinBits + revives * kReviveMinBits);
	});
	CombatFrame f{ frame, r_m.server_tick };
	combat_list(r_a, r_m.hits, hits, f);
	combat_list(r_a, r_m.deaths, deaths, f);
	combat_list(r_a, r_m.detonations, detonations, f);
	combat_list(r_a, r_m.revives, revives, f);
	r_clamped += f.clamped;
}

template <class A, MaybeConst<KitSelect> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.kit, 8);
	r_a.bits(r_m.team, 8);
	r_a.check("kit or team out of range", [&] { return r_m.kit < kMaxKits && r_m.team <= kMaxTeam; });
}

constexpr unsigned kRowSlotBits = 6;
constexpr unsigned kRowCountBits = 7;
constexpr unsigned kNameBytesBits = 5;
constexpr unsigned kRestrictMaskBits = 13;
constexpr unsigned kSquadBits = 6;
static_assert(kMaxSquads < (1u << kSquadBits));
static_assert((size_t(1) << kRowSlotBits) == kMaxPlayerRows && (size_t(1) << (kRowCountBits - 1)) == kMaxPlayerRows);
static_assert(kMaxPlayerNameBytes < (size_t(1) << kNameBytesBits));
static_assert(restrict_bits::kAll == (1u << kRestrictMaskBits) - 1u);
static_assert(kMaxKits == 4, "PlayerRow::kit travels in 2 bits");

template <class A, MaybeConst<MatchState> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.phase, 8);
	r_a.bits(r_m.round_start_tick, 32);
	r_a.bits(r_m.countdown_end_tick, 32);
	r_a.bits(r_m.kills[0], 32);
	r_a.bits(r_m.kills[1], 32);
	r_a.bits(r_m.kill_limit, 32);
	r_a.bits(r_m.winner, 2);
	r_a.bits(r_m.killer_camera, 1);
	r_a.bits(r_m.round_end_tick, 32);
	r_a.bits(r_m.unspawn_tick, 32);
	r_a.bits(r_m.restart_tick, 32);
	r_a.bits(r_m.restrict_until_tick, 32);
	r_a.bits(r_m.restrict_mask, kRestrictMaskBits);
	r_a.bits(r_m.players_needed, 16);
	r_a.check("unknown phase", [&] { return uint8_t(r_m.phase) <= kLastPhase; });
	r_a.check("winner out of range", [&] { return r_m.winner <= kMaxTeam; });
	r_a.check("negative kill limit", [&] { return r_m.kill_limit >= 0; });
}

MatchState canonical_match_state(const MatchState &p_message) {
	MatchState m = p_message;
	m.phase = MatchPhase(std::min<uint8_t>(uint8_t(m.phase), kLastPhase));
	m.kill_limit = std::max<int32_t>(m.kill_limit, 0);
	m.winner = std::min<uint8_t>(m.winner, kMaxTeam);
	m.restrict_mask &= restrict_bits::kAll;
	return m;
}

template <class A, MaybeConst<PlayerRow> R>
constexpr void serialize(A &r_a, R &r_row, int p_previous_slot) {
	r_a.bits(r_row.slot, kRowSlotBits);
	r_a.bits(r_row.team, 2);
	r_a.bits(r_row.kit, 2);
	r_a.bits(r_row.bot, 1);
	r_a.bits(r_row.alive, 1);
	r_a.bits(r_row.squad, kSquadBits);
	r_a.bits(r_row.leader, 1);
	r_a.bits(r_row.name_bytes, kNameBytesBits);
	r_a.bits(r_row.ping_ms, 16);
	r_a.bits(r_row.kills, 16);
	r_a.bits(r_row.deaths, 16);
	r_a.bits(r_row.score, 32);
	r_a.check("rows not in ascending slot order", [&] { return int(r_row.slot) > p_previous_slot; });
	r_a.check("team out of range", [&] { return r_row.team <= kMaxTeam; });
	r_a.check("squad out of range or a leader without one",
			[&] { return r_row.squad <= kMaxSquads && (!r_row.leader || r_row.squad != 0); });
	r_a.check("bad name length", [&] { return r_row.name_bytes <= kMaxPlayerNameBytes && r_a.fits(size_t(r_row.name_bytes) * 8); });
	for (size_t k = 0; k < r_row.name_bytes && r_a.ok(); ++k) {
		r_a.bits(r_row.name[k], 8);
	}
	r_a.require("bad name", [&] { return valid_utf8(player_name(r_row)); });
}

constexpr size_t kRowMinBits = count_bits([](auto &r_a) {
	PlayerRow row{};
	serialize(r_a, row, -1);
});

template <class A, MaybeConst<PlayerList> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.server_tick, 32);
	r_a.bits(r_m.full, 1);
	size_t rows = r_m.rows.size();
	size_t removed = r_m.removed.size();
	r_a.bits(rows, kRowCountBits);
	r_a.bits(removed, kRowCountBits);
	r_a.check("row count out of range", [&] {
		return rows <= kMaxPlayerRows && removed <= kMaxPlayerRows && !(r_m.full && removed != 0) && r_a.fits(rows * kRowMinBits + removed * kRowSlotBits);
	});
	rows = r_a.resize(r_m.rows, rows);
	std::array<bool, kMaxPlayerRows> present{};
	for (size_t i = 0; i < rows && r_a.ok(); ++i) {
		serialize(r_a, r_m.rows[i], i == 0 ? -1 : int(r_m.rows[i - 1].slot));
		present[r_m.rows[i].slot % kMaxPlayerRows] = true;
	}
	removed = r_a.resize(r_m.removed, removed);
	for (size_t i = 0; i < removed && r_a.ok(); ++i) {
		r_a.bits(r_m.removed[i], kRowSlotBits);
		r_a.check("removed slots not ascending or also a row",
				[&] { return (i == 0 || r_m.removed[i] > r_m.removed[i - 1]) && !present[r_m.removed[i] % kMaxPlayerRows]; });
	}
}

size_t valid_name_bytes(const PlayerRow &p_row) {
	size_t n = std::min<size_t>(p_row.name_bytes, kMaxPlayerNameBytes);
	while (n > 0 && !valid_utf8(std::string_view(p_row.name.data(), n))) {
		--n;
	}
	return n;
}

PlayerList canonical_player_list(const PlayerList &p_message, size_t &r_clamped) {
	std::array<const PlayerRow *, kMaxPlayerRows> by_slot{};
	for (const PlayerRow &row : p_message.rows) {
		if (row.slot >= kMaxPlayerRows || by_slot[row.slot] != nullptr) {
			++r_clamped;
			continue;
		}
		by_slot[row.slot] = &row;
	}
	std::array<bool, kMaxPlayerRows> removed{};
	for (const uint8_t slot : p_message.removed) {
		if (p_message.full || slot >= kMaxPlayerRows || removed[slot] || by_slot[slot] != nullptr) {
			++r_clamped;
			continue;
		}
		removed[slot] = true;
	}
	PlayerList m;
	m.server_tick = p_message.server_tick;
	m.full = p_message.full;
	for (size_t s = 0; s < kMaxPlayerRows; ++s) {
		if (by_slot[s] == nullptr) {
			continue;
		}
		PlayerRow row = *by_slot[s];
		const size_t name_bytes = valid_name_bytes(row);
		if (name_bytes != row.name_bytes) {
			++r_clamped;
		}
		if (row.team > kMaxTeam || row.kit >= kMaxKits) {
			++r_clamped;
		}
		if (row.squad > kMaxSquads || (row.leader && row.squad == 0)) {
			++r_clamped;
		}
		row.team = row.team <= kMaxTeam ? row.team : uint8_t(0);
		row.kit = std::min<uint8_t>(row.kit, kMaxKits - 1);
		row.squad = row.squad <= kMaxSquads ? row.squad : uint8_t(0);
		row.leader = row.leader && row.squad != 0;
		row.name_bytes = uint8_t(name_bytes);
		m.rows.push_back(row);
	}
	for (size_t s = 0; s < kMaxPlayerRows; ++s) {
		if (removed[s]) {
			m.removed.push_back(uint8_t(s));
		}
	}
	return m;
}

template <class A, MaybeConst<SpawnRequest> M>
void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.kit, 8);
	r_a.bits(r_m.spawn_choice, 8);
}

template <class A, MaybeConst<SuicideRequest> M> void serialize(A &, M &) {}

template <class A, MaybeConst<LoadoutRequest> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.kit, 8);
	for (auto &item : r_m.items) {
		r_a.bits(item, 32);
	}
	for (auto &accessory : r_m.accessories) {
		r_a.bits(accessory, 32);
	}
	r_a.bits(r_m.specialization, 32);
	r_a.check("kit out of range", [&] { return r_m.kit < kMaxKits; });
}

template <class A, MaybeConst<SoldierGear> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.slot, 8);
	r_a.bits(r_m.def, 16);
	for (auto &accessory : r_m.accessories) {
		r_a.bits(accessory, 32);
	}
	r_a.check("slot out of range", [&] { return r_m.slot < kMaxSlots; });
}

template <class A, MaybeConst<Mismatch> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.components, 8);
	r_a.check("no or unknown mismatch components",
			[&] { return r_m.components != 0 && (r_m.components & ~mismatch_bits::kAll) == 0; });
}

template <class A, MaybeConst<RoundOverInfo> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.winner, 8);
	serialize(r_a, r_m.next);
	r_a.bits(r_m.intermission_s, 16);
	r_a.check("winner out of range", [&] { return r_m.winner <= kMaxTeam; });
}

template <class A, MaybeConst<Prepare> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.round_id, 32);
	digest(r_a, r_m.next_source_digest);
	r_a.bits(r_m.state, 8);
	r_a.bits(r_m.permille, 16);
	r_a.check("unknown prepare state", [&] { return uint8_t(r_m.state) <= uint8_t(PrepareState::MissingXpack); });
	r_a.check("progress above 1000 permille", [&] { return r_m.permille <= 1000; });
}

template <class A, MaybeConst<LevelChange> M> void serialize(A &r_a, M &r_m) {
	text(r_a, r_m.level, kMaxIdentBytes, "bad level or mode name");
	text(r_a, r_m.mode, kMaxIdentBytes, "bad level or mode name");
	r_a.bits(r_m.round_id, 32);
	r_a.bits(r_m.load_deadline_s, 16);
}

template <class A, MaybeConst<sim::logic::LogicNetworkedEvent> E>
constexpr void serialize(A &r_a, E &r_e, sim::Tick p_server_tick) {
	uint64_t back = r_a.encode([&] { return uint64_t(sim::Tick(p_server_tick - r_e.tick)); });
	r_a.varint(back);
	r_a.check("logic event after the message tick", [&] { return back <= p_server_tick; });
	r_a.store(r_e.tick, [&] { return sim::Tick(p_server_tick - back); });
	r_a.bits(r_e.connection, 64);
	r_a.bits(r_e.source, 32);
	r_a.bits(r_e.source_port, 32);
	r_a.coded(
			r_e.context.player, 8, [](int32_t p_player) { return uint32_t(p_player + 1); },
			[](uint32_t p_code) { return int32_t(p_code) - 1; });
	r_a.bits(r_e.context.team, 8);
	r_a.check("logic event context out of range",
			[&] { return r_e.context.player < int32_t(kMaxSlots) && r_e.context.team <= kMaxTeam; });
}

constexpr size_t kLogicEventMinBits = count_bits([](auto &r_a) {
	sim::logic::LogicNetworkedEvent event{};
	serialize(r_a, event, sim::Tick(0));
});

template <class A, MaybeConst<LogicEvents> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.server_tick, 32);
	uint64_t count = r_m.events.size();
	r_a.varint(count);
	r_a.check("logic event count out of range",
			[&] { return count <= kMaxLogicEventsPerMessage && r_a.fits(count * kLogicEventMinBits); });
	count = r_a.resize(r_m.events, size_t(count));
	for (size_t i = 0; i < count && r_a.ok(); ++i) {
		serialize(r_a, r_m.events[i], r_m.server_tick);
	}
}

constexpr size_t kGhostBoolsPerWord = 64;
constexpr size_t kGhostTransformFloats = 12;

constexpr size_t ghost_words(uint64_t p_bools) {
	return size_t((p_bools + kGhostBoolsPerWord - 1) / kGhostBoolsPerWord);
}

template <class A, MaybeConst<FullSync> M> void serialize(A &r_a, M &r_m) {
	auto &g = r_m.ghost;
	r_a.bits(g.tick, 32);
	uint64_t bools = g.bool_count;
	r_a.varint(bools);
	r_a.check(
			"ghost bool count out of range", [&] { return bools <= sim::logic::kMaxGhostEntries && r_a.fits(bools); });
	r_a.store(g.bool_count, [&] { return r_a.ok() ? size_t(bools) : size_t(0); });
	const size_t words = r_a.resize(g.bool_bits, ghost_words(bools));
	for (size_t w = 0; w < words && r_a.ok(); ++w) {
		r_a.bits(g.bool_bits[w], unsigned(std::min<uint64_t>(kGhostBoolsPerWord, bools - w * kGhostBoolsPerWord)));
	}
	uint64_t transforms = g.transforms.size();
	r_a.varint(transforms);
	r_a.check("ghost transform count out of range", [&] {
		return transforms <= sim::logic::kMaxGhostEntries && r_a.fits(transforms * kGhostTransformFloats * 32);
	});
	transforms = r_a.resize(g.transforms, size_t(transforms));
	for (size_t i = 0; i < transforms && r_a.ok(); ++i) {
		for (auto &f : g.transforms[i]) {
			r_a.f32(f);
		}
		r_a.check("non-finite ghost transform", [&] { return finite(std::span<const float>(g.transforms[i])); });
	}
	uint64_t sequences = g.sequence_start.size();
	r_a.varint(sequences);
	r_a.check("ghost sequence count out of range",
			[&] { return sequences <= sim::logic::kMaxGhostEntries && r_a.fits(sequences * 32); });
	sequences = r_a.resize(g.sequence_start, size_t(sequences));
	for (size_t i = 0; i < sequences && r_a.ok(); ++i) {
		r_a.bits(g.sequence_start[i], 32);
	}
}

constexpr unsigned kGhostIndexBits = 12;
static_assert((size_t(1) << kGhostIndexBits) == sim::logic::kMaxGhostEntries);
constexpr size_t kGhostDeltaRowBits = kGhostIndexBits + 1;

template <class A, MaybeConst<LogicDelta> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.tick, 32);
	uint64_t rows = r_m.rows.size();
	r_a.varint(rows);
	r_a.check("ghost delta row count out of range",
			[&] { return rows <= sim::logic::kMaxGhostEntries && r_a.fits(rows * kGhostDeltaRowBits); });
	rows = r_a.resize(r_m.rows, size_t(rows));
	for (size_t i = 0; i < rows && r_a.ok(); ++i) {
		r_a.bits(r_m.rows[i].index, kGhostIndexBits);
		r_a.bits(r_m.rows[i].value, 1);
		r_a.check(
				"ghost delta rows not ascending", [&] { return i == 0 || r_m.rows[i].index > r_m.rows[i - 1].index; });
	}
}

template <class A, MaybeConst<SquadRequest> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.op, 8);
	r_a.bits(r_m.squad, 8);
	r_a.bits(r_m.target, 8);
	r_a.check("unknown squad op", [&] { return uint8_t(r_m.op) <= uint8_t(SquadOp::SwitchTeam); });
	r_a.check("squad or target out of range", [&] { return r_m.squad <= kMaxSquads && r_m.target < kMaxSlots; });
}

template <class A, MaybeConst<SquadOrder> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.team, 8);
	r_a.bits(r_m.squad, 8);
	r_a.bits(r_m.kind, 8);
	r_a.bits(r_m.area, 16);
	vec3(r_a, r_m.position);
	r_a.check("team or squad out of range",
			[&] { return r_m.team >= 1 && r_m.team <= kMaxTeam && r_m.squad >= 1 && r_m.squad <= kMaxSquads; });
	r_a.check("unknown order kind", [&] { return uint8_t(r_m.kind) <= uint8_t(SquadOrderKind::Defend); });
	r_a.check("position out of range", [&] { return in_world(r_m.position); });
}

template <class A, MaybeConst<DeployableWire> D> void serialize(A &r_a, D &r_d) {
	r_a.bits(r_d.id, 16);
	r_a.bits(r_d.def, kWireDefBits);
	r_a.bits(r_d.owner, kWireSlotBits);
	r_a.bits(r_d.team, 2);
	vec3(r_a, r_d.position);
	r_a.check("deployable field out of range", [&] {
		return r_d.id != 0 && r_d.def < kMaxWireDefs && r_d.owner < kMaxSlots && r_d.team <= kMaxTeam &&
				in_world(r_d.position);
	});
}

const size_t kDeployableMinBits = count_bits([](auto &r_a) {
	DeployableWire d{};
	serialize(r_a, d);
});

template <class A, MaybeConst<Deployables> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.server_tick, 32);
	uint64_t added = r_m.added.size();
	uint64_t removed = r_m.removed.size();
	r_a.varint(added);
	r_a.varint(removed);
	r_a.check("deployable count out of range", [&] {
		return added <= kMaxDeployablesPerMessage && removed <= kMaxDeployablesPerMessage &&
				r_a.fits(added * kDeployableMinBits + removed * 16u);
	});
	const size_t a = r_a.resize(r_m.added, size_t(added));
	for (size_t i = 0; i < a && r_a.ok(); ++i) {
		serialize(r_a, r_m.added[i]);
	}
	const size_t r = r_a.resize(r_m.removed, size_t(removed));
	for (size_t i = 0; i < r && r_a.ok(); ++i) {
		r_a.bits(r_m.removed[i], 16);
		r_a.check("removed deployable id 0", [&] { return r_m.removed[i] != 0; });
	}
}

template <class A, MaybeConst<SpotRequest> M> void serialize(A &r_a, M &r_m) {
	// SOURCE: notes Q11 A and R2-E1 E (up to 8 soldier or vehicle targets in one spotting message).
	r_a.bits(r_m.type, 2);
	uint64_t soldiers = r_m.targets.size();
	r_a.bits(soldiers, 4);
	r_a.check("spot target count out of range", [&] { return soldiers <= sim::spotting::kMaxSpotTargets; });
	const size_t n = r_a.resize(r_m.targets, size_t(soldiers));
	for (size_t i = 0; i < n && r_a.ok(); ++i) {
		r_a.bits(r_m.targets[i], kWireSlotBits);
		r_a.check("spot target out of range", [&] { return r_m.targets[i] < kMaxSlots; });
	}
	uint64_t vehicles = r_m.vehicles.size();
	r_a.bits(vehicles, 4);
	r_a.check("spot vehicle count out of range", [&] { return vehicles <= sim::spotting::kMaxSpotTargets; });
	const size_t v = r_a.resize(r_m.vehicles, size_t(vehicles));
	for (size_t i = 0; i < v && r_a.ok(); ++i) {
		r_a.bits(r_m.vehicles[i], 16);
		r_a.check("spot vehicle out of range", [&] { return r_m.vehicles[i] < kMaxVehicleSpotRows; });
	}
	r_a.check("spot target total out of range", [&] {
		return soldiers + vehicles >= 1 && soldiers + vehicles <= sim::spotting::kMaxSpotTargets;
	});
}

template <class A, MaybeConst<OrderRequest> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.order, 5);
	r_a.bits(r_m.target, 8);
	r_a.check("unknown order type", [&] { return uint8_t(r_m.order) < uint8_t(sim::commo::OrderType::Count); });
	r_a.check("order target out of range", [&] { return r_m.target < kMaxSlots || r_m.target == kNoOrderTarget; });
}

template <class A, MaybeConst<FocusPointRequest> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.marker, 16);
}

template <class A, MaybeConst<SpotRow> R> void serialize(A &r_a, R &r_r) {
	r_a.bits(r_r.slot, kWireSlotBits);
	r_a.bits(r_r.state, 3);
	r_a.bits(r_r.spotter, 8);
	r_a.bits(r_r.low_ammo, 1);
	r_a.bits(r_r.low_health, 1);
	r_a.check("spot row out of range", [&] {
		return uint8_t(r_r.state) < sim::spotting::kSpotStateCount &&
				(r_r.spotter < kMaxSlots || r_r.spotter == sim::spotting::kNoSpotter);
	});
}

template <class A, MaybeConst<SpotStates> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.server_tick, 32);
	r_a.bits(r_m.full, 1);
	uint64_t rows = r_m.rows.size();
	r_a.varint(rows);
	r_a.check("spot row count out of range", [&] { return rows <= kMaxSlots && r_a.fits(rows * 20u); });
	const size_t n = r_a.resize(r_m.rows, size_t(rows));
	for (size_t i = 0; i < n && r_a.ok(); ++i) {
		serialize(r_a, r_m.rows[i]);
		r_a.check("spot rows not ascending", [&] { return i == 0 || r_m.rows[i].slot > r_m.rows[i - 1].slot; });
	}
	uint64_t vehicles = r_m.vehicles.size();
	r_a.varint(vehicles);
	r_a.check("vehicle spot row count out of range",
			[&] { return vehicles <= kMaxVehicleSpotRows && r_a.fits(vehicles * 27u); });
	const size_t v = r_a.resize(r_m.vehicles, size_t(vehicles));
	for (size_t i = 0; i < v && r_a.ok(); ++i) {
		auto &row = r_m.vehicles[i];
		r_a.bits(row.vehicle, 16);
		r_a.bits(row.state, 3);
		r_a.bits(row.spotter, 8);
		r_a.check("vehicle spot row out of range", [&] {
			return uint8_t(row.state) < sim::spotting::kSpotStateCount &&
					(row.spotter < kMaxSlots || row.spotter == sim::spotting::kNoSpotter);
		});
		r_a.check("vehicle spot rows not ascending",
				[&] { return i == 0 || r_m.vehicles[i].vehicle > r_m.vehicles[i - 1].vehicle; });
	}
}

template <class A, MaybeConst<OrderNotice> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.order, 5);
	r_a.bits(r_m.issuer, kWireSlotBits);
	r_a.check("unknown order type", [&] { return uint8_t(r_m.order) < uint8_t(sim::commo::OrderType::Count); });
}

constexpr unsigned kConquestProgressBits = 14;
constexpr unsigned kConquestPointCountBits = 5;
static_assert(kConquestProgressMax < (1u << kConquestProgressBits));
static_assert(kMaxConquestPoints < (1u << kConquestPointCountBits));

template <class A, MaybeConst<ConquestPointWire> P> void serialize(A &r_a, P &r_p) {
	r_a.bits(r_p.team, 2);
	r_a.bits(r_p.attacker, 2);
	r_a.bits(r_p.progress, kConquestProgressBits);
	r_a.bits(r_p.rate, 16);
	r_a.bits(r_p.controlled, 1);
	r_a.bits(r_p.under_attack, 1);
	r_a.check("capture point out of range",
			[&] { return r_p.team <= kMaxTeam && r_p.attacker <= kMaxTeam && r_p.progress <= kConquestProgressMax; });
}

template <class A, MaybeConst<ConquestState> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.server_tick, 32);
	for (size_t t = 0; t < kMaxTeam; ++t) {
		r_a.bits(r_m.tickets[t], 16);
		r_a.bits(r_m.initial_tickets[t], 16);
		r_a.bits(r_m.bleeding[t], 1);
	}
	r_a.bits(r_m.point_count, kConquestPointCountBits);
	r_a.check("capture point count out of range", [&] { return r_m.point_count <= kMaxConquestPoints; });
	for (size_t i = 0; i < r_m.point_count && i < kMaxConquestPoints && r_a.ok(); ++i) {
		serialize(r_a, r_m.points[i]);
	}
	r_a.bits(r_m.return_by_tick, 32);
	for (auto &word : r_m.struck) {
		r_a.bits(word, 64);
	}
}

template <class A, MaybeConst<SpawnAnswer> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.kind, 4);
	r_a.bits(r_m.spawn_choice, 8);
	r_a.check("unknown spawn answer", [&] { return uint8_t(r_m.kind) < kSpawnAnswerKinds; });
}

template <class A, MaybeConst<VehicleWire> W> void serialize(A &r_a, W &r_w) {
	r_a.bits(r_w.spawner, 16);
	r_a.bits(r_w.generation, 8);
	r_a.bits(r_w.team, 2);
	r_a.bits(r_w.seat_count, 4);
	r_a.check("vehicle team or seat count out of range",
			[&] { return r_w.team <= kMaxTeam && r_w.seat_count <= kMaxVehicleSeats; });
	for (size_t i = 0; i < r_w.seat_count && i < kMaxVehicleSeats && r_a.ok(); ++i) {
		r_a.bits(r_w.occupants[i], 8);
		r_a.check("vehicle occupant out of range",
				[&] { return r_w.occupants[i] < kMaxSlots || r_w.occupants[i] == kNoVehicleOccupant; });
	}
	auto &b = r_w.state.body;
	for (size_t i = 0; i < 3; ++i) {
		r_a.f32(b.com_position[i]);
	}
	for (size_t i = 0; i < 4; ++i) {
		r_a.f32(b.rotation[i]);
	}
	for (size_t i = 0; i < 3; ++i) {
		r_a.f32(b.linear_velocity[i]);
		r_a.f32(b.angular_velocity[i]);
	}
	r_a.bits(b.active, 1);
	r_a.bits(r_w.state.wheel_count, 4);
	r_a.check("vehicle wheel count out of range",
			[&] { return r_w.state.wheel_count >= 1 && r_w.state.wheel_count <= sim::kMaxVehicleWheels; });
	for (size_t i = 0; i < r_w.state.wheel_count && i < sim::kMaxVehicleWheels && r_a.ok(); ++i) {
		auto &w = r_w.state.wheels[i];
		r_a.f32(w.angular_velocity);
		r_a.f32(w.angle);
		r_a.f32(w.suspension_length);
		r_a.f32(w.steer_angle);
		r_a.bits(w.in_contact, 1);
	}
	auto &d = r_w.state.driver;
	r_a.f32(d.steer_filter);
	r_a.f32(d.throttle_filter);
	r_a.f32(d.brake_filter);
	r_a.bits(d.stand_still_ticks, 16);
	r_a.bits(d.reversing, 1);
	r_a.f32(d.engine_rpm);
	r_a.bits(d.gearbox.gear, 5);
	r_a.bits(d.gearbox.phase, 3);
	r_a.bits(d.gearbox.pending, 2);
	r_a.bits(d.gearbox.reverse_direction, 1);
	r_a.f32(d.gearbox.clutch);
	r_a.f32(d.gearbox.timer);
	r_a.bits(d.substep_clock, 2);
	r_a.f32(d.stuck_seconds);
	r_a.f32(d.boost_tank);
	r_a.bits(d.boost_input, 1);
	r_a.bits(d.boosting, 1);
	for (size_t i = 0; i < r_w.state.wheel_count && i < sim::kMaxVehicleWheels && r_a.ok(); ++i) {
		auto &t = d.tyres[i];
		uint8_t rolling = t == sim::VehicleTyreState{} ? 0 : 1;
		r_a.bits(rolling, 1);
		if (rolling != 0) {
			r_a.f32(t.slip_ratio_sum);
			r_a.f32(t.slip_angle_sum);
			r_a.f32(t.track_steer);
			r_a.bits(t.slip_ratio_samples, 3);
			r_a.bits(t.slip_angle_samples, 2);
			r_a.bits(t.grip, 2);
		}
	}
	r_a.bits(r_w.turret_count, 5);
	r_a.check("vehicle turret count out of range", [&] { return r_w.turret_count <= kMaxVehicleTurrets; });
	for (size_t i = 0; i < r_w.turret_count && i < kMaxVehicleTurrets && r_a.ok(); ++i) {
		r_a.f32(r_w.turret_angles[i]);
		r_a.check("vehicle turret angle not finite", [&] { return std::isfinite(r_w.turret_angles[i]); });
	}
	r_a.bits(r_w.health, 10);
	r_a.bits(r_w.condition, 2);
	r_a.bits(r_w.burning, 1);
	r_a.bits(r_w.exploded, 1);
	r_a.bits(r_w.lock_warning, 2);
	r_a.check("vehicle health or condition out of range",
			[&] { return r_w.health <= kVehicleHealthFull && r_w.condition < kVehicleConditions; });
	r_a.check("vehicle lock warning out of range", [&] { return r_w.lock_warning <= 2; });
	r_a.check("vehicle gearbox phase or pending step out of range", [&] {
		const uint8_t phase = uint8_t(d.gearbox.phase);
		return (phase <= uint8_t(sim::vehicles::GearPhase::Reengage) ||
					   phase == uint8_t(sim::vehicles::GearPhase::OppositeDirection)) &&
				d.gearbox.pending >= -1 && d.gearbox.pending <= 1;
	});
	r_a.check("vehicle state not finite", [&] {
		bool finite = std::isfinite(d.steer_filter) && std::isfinite(d.throttle_filter) &&
				std::isfinite(d.brake_filter) && std::isfinite(d.engine_rpm) && std::isfinite(d.gearbox.clutch) &&
				std::isfinite(d.gearbox.timer) && std::isfinite(d.stuck_seconds) && std::isfinite(d.boost_tank) &&
				d.substep_clock < 3;
		for (size_t i = 0; i < 3; ++i) {
			finite = finite && std::isfinite(b.com_position[i]) && std::isfinite(b.linear_velocity[i]) &&
					std::isfinite(b.angular_velocity[i]);
		}
		for (size_t i = 0; i < 4; ++i) {
			finite = finite && std::isfinite(b.rotation[i]);
		}
		for (size_t i = 0; i < r_w.state.wheel_count && i < sim::kMaxVehicleWheels; ++i) {
			const auto &w = r_w.state.wheels[i];
			const auto &t = d.tyres[i];
			finite = finite && std::isfinite(w.angular_velocity) && std::isfinite(w.angle) &&
					std::isfinite(w.suspension_length) && std::isfinite(w.steer_angle) &&
					std::isfinite(t.slip_ratio_sum) && std::isfinite(t.slip_angle_sum) &&
					std::isfinite(t.track_steer) && t.slip_ratio_samples <= sim::vehicles::kSlipRatioSamples &&
					t.slip_angle_samples <= sim::vehicles::kSlipAngleSamples &&
					t.grip <= uint8_t(sim::vehicles::TyreGrip::Slide);
		}
		return finite;
	});
}

template <class A, MaybeConst<VehicleStates> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.server_tick, 32);
	uint64_t count = r_m.vehicles.size();
	r_a.varint(count);
	r_a.check("vehicle count out of range", [&] { return count <= kMaxVehiclesPerDatagram; });
	const size_t n = r_a.resize(r_m.vehicles, size_t(count));
	for (size_t i = 0; i < n && r_a.ok(); ++i) {
		serialize(r_a, r_m.vehicles[i]);
	}
}

template <class A, MaybeConst<TreeBreakWire> W> void serialize(A &r_a, W &r_w) {
	r_a.bits(r_w.object, 32);
	r_a.bits(r_w.node, 8);
	r_a.bits(r_w.kind, 2);
	r_a.bits(r_w.joint, 8);
	r_a.bits(r_w.collision, 1);
	vec3(r_a, r_w.point);
	vec3(r_a, r_w.impulse);
	r_a.check("tree break out of range", [&] {
		return r_w.node != 0 && in_world(r_w.point) && in_world(r_w.impulse) &&
				(r_w.kind == TreeBreakKind::Split) == (r_w.joint != 0) &&
				(!r_w.collision || r_w.kind == TreeBreakKind::Rip);
	});
}

template <class A, MaybeConst<TreePartWire> W> void serialize(A &r_a, W &r_w) {
	r_a.bits(r_w.object, 32);
	r_a.bits(r_w.node, 8);
	r_a.bits(r_w.settled, 1);
	vec3(r_a, r_w.position);
	for (auto &f : r_w.rotation) {
		r_a.f32(f);
	}
	r_a.check("tree part out of range", [&] {
		bool finite = r_w.node != 0 && in_world(r_w.position);
		for (const float f : r_w.rotation) {
			finite = finite && std::isfinite(f) && std::fabs(f) <= 1.01f;
		}
		return finite;
	});
}

const size_t kTreeBreakBits = count_bits([](auto &r_a) {
	TreeBreakWire w{};
	serialize(r_a, w);
});

const size_t kTreePartBits = count_bits([](auto &r_a) {
	TreePartWire w{};
	serialize(r_a, w);
});

template <class A, MaybeConst<TreeStates> M> void serialize(A &r_a, M &r_m) {
	r_a.bits(r_m.server_tick, 32);
	r_a.bits(r_m.epoch, 32);
	r_a.bits(r_m.initial, 1);
	r_a.bits(r_m.first_break, 32);
	uint64_t breaks = r_m.breaks.size();
	uint64_t parts = r_m.parts.size();
	r_a.varint(breaks);
	r_a.varint(parts);
	r_a.check("tree state counts out of range", [&] {
		return breaks <= kMaxTreeBreaksPerMessage && parts <= kMaxTreePartsPerMessage &&
				r_a.fits(breaks * kTreeBreakBits + parts * kTreePartBits);
	});
	const size_t b = r_a.resize(r_m.breaks, size_t(breaks));
	for (size_t i = 0; i < b && r_a.ok(); ++i) {
		serialize(r_a, r_m.breaks[i]);
	}
	const size_t p = r_a.resize(r_m.parts, size_t(parts));
	for (size_t i = 0; i < p && r_a.ok(); ++i) {
		serialize(r_a, r_m.parts[i]);
	}
}

struct Framing {
	MessageType type;
	const char *what;
	size_t max_bytes = std::numeric_limits<size_t>::max();
};

template <class M, class... Context>
std::vector<uint8_t> encode_as(MessageType p_type, size_t p_cap, const M &p_message, Context &&...p_context) {
	BitWriter w = begin(p_type, p_cap);
	BitWriteArchive archive(w);
	serialize(archive, p_message, std::forward<Context>(p_context)...);
	return finish(w);
}

template <class M, class... Context>
core::Result<M> decode_as(std::span<const uint8_t> p_datagram, const Framing &p_framing, Context &&...p_context) {
	BitReader r(p_datagram);
	if (!open(r, p_framing.type)) {
		return fail(p_framing.what, "wrong type");
	}
	if (p_datagram.size() > p_framing.max_bytes) {
		return fail(p_framing.what, "larger than one datagram");
	}
	BitReadArchive archive(r);
	M message;
	serialize(archive, message, std::forward<Context>(p_context)...);
	if (const char *why = archive.error()) {
		return fail(p_framing.what, why);
	}
	if (!r.at_end()) {
		return fail(p_framing.what, "trailing bytes");
	}
	return message;
}

}

std::optional<MessageType> peek_type(std::span<const uint8_t> p_datagram) {
	if (p_datagram.empty()) {
		return std::nullopt;
	}
	switch (MessageType(p_datagram[0])) {
		case MessageType::Snapshot:
		case MessageType::CommandPacket:
		case MessageType::Hello:
		case MessageType::MatchInfo:
		case MessageType::Ready:
		case MessageType::Spawned:
		case MessageType::Loading:
		case MessageType::Kick:
		case MessageType::Bye:
		case MessageType::Debug:
		case MessageType::DebugReport:
		case MessageType::SnapshotOthers:
		case MessageType::ShotEvents:
		case MessageType::CombatEvents:
		case MessageType::KitSelect:
		case MessageType::MatchState:
		case MessageType::PlayerList:
		case MessageType::SpawnRequest:
		case MessageType::SuicideRequest:
		case MessageType::LoadoutRequest:
		case MessageType::SoldierGear:
		case MessageType::Mismatch:
		case MessageType::RoundOverInfo:
		case MessageType::Prepare:
		case MessageType::LevelChange:
		case MessageType::LogicEvents:
		case MessageType::FullSync:
		case MessageType::LogicDelta:
		case MessageType::SquadRequest:
		case MessageType::SquadOrder:
		case MessageType::Deployables:
		case MessageType::SpotRequest:
		case MessageType::OrderRequest:
		case MessageType::SpotStates:
		case MessageType::OrderNotice:
		case MessageType::ConquestState:
		case MessageType::SpawnAnswer:
		case MessageType::VehicleStates:
		case MessageType::FocusPointRequest:
		case MessageType::TreeStates:
			return MessageType(p_datagram[0]);
	}
	return std::nullopt;
}

std::vector<uint8_t> encode_hello(const Hello &p_message) {
	return encode_as(MessageType::Hello, kMaxReliableBytes, p_message);
}

core::Result<Hello> decode_hello(std::span<const uint8_t> p_datagram) {
	BitReader r(p_datagram);
	if (open(r, MessageType::Hello)) {
		const uint16_t protocol = uint16_t(r.read_bits(16));
		if (!r.failed() && protocol != kProtocolVersion) {
			Hello foreign;
			foreign.protocol = protocol;
			return foreign;
		}
	}
	return decode_as<Hello>(p_datagram, { MessageType::Hello, "Hello" });
}

std::vector<uint8_t> encode_match_info(const MatchInfo &p_message) {
	return encode_as(MessageType::MatchInfo, kMaxReliableBytes, p_message);
}

core::Result<MatchInfo> decode_match_info(std::span<const uint8_t> p_datagram) {
	return decode_as<MatchInfo>(p_datagram, { MessageType::MatchInfo, "MatchInfo" });
}

std::vector<uint8_t> encode_ready(const Ready &p_message) {
	return encode_as(MessageType::Ready, kMaxReliableBytes, p_message);
}

core::Result<Ready> decode_ready(std::span<const uint8_t> p_datagram) {
	return decode_as<Ready>(p_datagram, { MessageType::Ready, "Ready" });
}

std::vector<uint8_t> encode_spawned(const Spawned &p_message) {
	return encode_as(MessageType::Spawned, kMaxReliableBytes, p_message);
}

core::Result<Spawned> decode_spawned(std::span<const uint8_t> p_datagram) {
	return decode_as<Spawned>(p_datagram, { MessageType::Spawned, "Spawned" });
}

std::vector<uint8_t> encode_loading(const Loading &p_message) {
	Loading m = p_message;
	m.permille = std::min<uint16_t>(m.permille, 1000);
	return encode_as(MessageType::Loading, kMaxReliableBytes, m);
}

core::Result<Loading> decode_loading(std::span<const uint8_t> p_datagram) {
	return decode_as<Loading>(p_datagram, { MessageType::Loading, "Loading" });
}

std::vector<uint8_t> encode_kick(const Kick &p_message) {
	return encode_as(MessageType::Kick, kMaxReliableBytes, p_message);
}

core::Result<Kick> decode_kick(std::span<const uint8_t> p_datagram) {
	return decode_as<Kick>(p_datagram, { MessageType::Kick, "Kick" });
}

Kick protocol_kick(uint16_t p_peer_protocol) {
	Kick k;
	k.reason = "protocol " + std::to_string(p_peer_protocol) + " (server " + std::to_string(kProtocolVersion) + ")";
	k.code = KickReason::Protocol;
	return k;
}

std::vector<uint8_t> encode_bye() {
	BitWriter w = begin(MessageType::Bye, kMaxReliableBytes);
	return finish(w);
}

std::vector<uint8_t> encode_debug(const DebugRequest &p_message) {
	return encode_as(MessageType::Debug, kMaxReliableBytes, p_message);
}

core::Result<DebugRequest> decode_debug(std::span<const uint8_t> p_datagram) {
	return decode_as<DebugRequest>(p_datagram, { MessageType::Debug, "Debug" });
}

std::vector<uint8_t> encode_debug_report(const DebugReport &p_message) {
	return encode_as(MessageType::DebugReport, kMaxDebugReportBytes, p_message);
}

core::Result<DebugReport> decode_debug_report(std::span<const uint8_t> p_datagram) {
	return decode_as<DebugReport>(p_datagram, { MessageType::DebugReport, "DebugReport" });
}

std::vector<uint8_t> encode_command_packet(const CommandPacket &p_packet) {
	size_t count = std::min<size_t>(p_packet.count, kCommandsPerPacket);
	if (count == 0) {
		return {};
	}

	for (size_t i = 1; i < count; ++i) {
		const sim::Command &newer = p_packet.commands[i - 1];
		const sim::Command &older = p_packet.commands[i];
		if (newer.tick == 0 || newer.sequence == 0 || older.tick != newer.tick - 1 || older.sequence != newer.sequence - 1) {
			count = i;
			break;
		}
	}
	CommandPacketWire wire;
	wire.newest_snapshot = p_packet.newest_snapshot;
	wire.snapshot_ack_bits = p_packet.snapshot_ack_bits;
	wire.others_ack_bits = p_packet.others_ack_bits;
	wire.count = uint8_t(count);
	wire.tick = p_packet.commands[0].tick;
	wire.sequence = p_packet.commands[0].sequence;
	for (size_t i = 0; i < count; ++i) {
		wire.commands[i] = wire_of(p_packet.commands[i]);
	}
	return encode_as(MessageType::CommandPacket, kMaxDatagramBytes, wire);
}

core::Result<CommandPacket> decode_command_packet(std::span<const uint8_t> p_datagram) {
	const core::Result<CommandPacketWire> wire = decode_as<CommandPacketWire>(p_datagram, { MessageType::CommandPacket, "CommandPacket" });
	if (!wire) {
		return wire.error();
	}
	CommandPacket p;
	p.newest_snapshot = wire->newest_snapshot;
	p.snapshot_ack_bits = wire->snapshot_ack_bits;
	p.others_ack_bits = wire->others_ack_bits;
	p.count = wire->count;
	for (size_t i = 0; i < p.count; ++i) {
		p.commands[i] = command_of(wire->commands[i], wire->tick - sim::Tick(i), wire->sequence - uint32_t(i));
	}
	return p;
}

OtherSoldier quantize_other(uint8_t p_slot, const sim::SoldierState &p_state) {
	OtherSoldier o;
	o.slot = p_slot;
	o.generation = uint8_t(p_state.life & 0xFF);
	o.position[0] = quant::kPositionXZ.decode(quant::kPositionXZ.encode(p_state.position[0]));
	o.position[1] = quant::kPositionY.decode(quant::kPositionY.encode(p_state.position[1]));
	o.position[2] = quant::kPositionXZ.decode(quant::kPositionXZ.encode(p_state.position[2]));
	for (size_t i = 0; i < 3; ++i) {
		o.velocity[i] = quant::kSoldierVelocity.decode(quant::kSoldierVelocity.encode(p_state.velocity[i]));
	}
	o.yaw = uint16_t(other_yaw_code(p_state.yaw) << 2);
	o.pitch = int16_t(other_pitch_code(p_state.pitch) * 4);
	o.pose = p_state.pose;
	o.target_pose = p_state.target_pose;
	o.transition = transition_progress(p_state);
	o.mode = p_state.mode;
	o.flags = uint8_t(p_state.flags & 0xFF);
	if (p_state.mode == sim::MoveMode::AnimationControlled) {
		o.vault_kind = p_state.vault.kind;
		o.vault_ticks = uint8_t(std::min<uint32_t>(p_state.vault.ticks, kOtherVaultTicksMax));
	}
	return o;
}

std::vector<uint8_t> encode_snapshot(const Snapshot &p_snapshot, size_t *r_dropped, const SnapshotBases *p_bases,
		size_t p_max_bytes, SnapshotSize *r_size) {
	SnapshotContext ctx;
	ctx.bases = p_bases;
	std::vector<uint8_t> bytes;
	size_t carried = 0;
	if (slots_in_range(p_snapshot.others, p_snapshot.removed)) {
		std::span<const OtherBaseline> bases;
		if (p_bases != nullptr) {
			choose_own(p_snapshot, *p_bases, ctx);
			bases = p_bases->others;
		}
		carried = plan_list(p_snapshot, ctx, ctx.list, bases, p_max_bytes, p_bases != nullptr ? p_bases->required : 0,
				p_bases != nullptr ? p_bases->required_bytes : kMaxDatagramBytes);
		bytes = encode_as(MessageType::Snapshot, kMaxDatagramBytes, p_snapshot, ctx);
	}
	if (r_dropped) {
		*r_dropped = p_snapshot.others.size() - carried;
	}
	if (r_size) {
		r_size->bytes = bytes.size();
		r_size->carried = carried;
		r_size->delta_others = ctx.list.delta_others;
		r_size->own_delta = ctx.own_delta;
	}
	return bytes;
}

core::Result<Snapshot> decode_snapshot(std::span<const uint8_t> p_datagram, const SnapshotBaselines *p_baselines) {
	SnapshotContext ctx;
	ctx.store = p_baselines;
	ctx.list.store = p_baselines;
	return decode_as<Snapshot>(p_datagram, { MessageType::Snapshot, "Snapshot" }, ctx);
}

void set_other_weapon(OtherSoldier &r_other, uint16_t p_def, sim::weapons::WeaponPhase p_phase, bool p_firing, bool p_ads, uint32_t p_reload_count,
		uint32_t p_burst_count) {
	r_other.weapon = p_def < kMaxWireDefs ? uint8_t(p_def) : uint8_t(0xFF);
	r_other.weapon_phase = uint8_t(uint8_t(p_phase) & 7u);
	r_other.firing = p_firing;
	r_other.ads = p_ads;
	r_other.reload_seq = uint8_t(p_reload_count & 3u);
	r_other.burst_seq = uint8_t(p_burst_count & 15u);
}

void set_other_team(OtherSoldier &r_other, uint8_t p_team) {
	r_other.team = p_team >= 1 && p_team <= kMaxTeam ? p_team : uint8_t(0);
}

bool snapshot_acked(const CommandPacket &p_packet, uint16_t p_seq) {
	if (p_seq == p_packet.newest_snapshot) {
		return true;
	}
	if (seq_newer(p_seq, p_packet.newest_snapshot)) {
		return false;
	}
	const uint16_t back = uint16_t(p_packet.newest_snapshot - 1u - p_seq);
	return back < 32 && ((p_packet.snapshot_ack_bits >> back) & 1u) != 0;
}

bool others_acked(const CommandPacket &p_packet, uint16_t p_seq) {
	if (seq_newer(p_seq, p_packet.newest_snapshot)) {
		return false;
	}
	const uint16_t back = uint16_t(p_packet.newest_snapshot - p_seq);
	return back < 32 && ((p_packet.others_ack_bits >> back) & 1u) != 0;
}

std::vector<uint8_t> encode_snapshot_others(const SnapshotOthers &p_message, size_t *r_dropped,
		std::span<const OtherBaseline> p_bases, SnapshotSize *r_size, size_t p_max_bytes, size_t p_required,
		size_t p_required_bytes) {
	GhostListContext ctx;
	std::vector<uint8_t> bytes;
	size_t carried = 0;
	if (slots_in_range(p_message.others, {})) {
		carried = plan_list(p_message, ctx, ctx, p_bases, p_max_bytes, p_required, p_required_bytes);
		bytes = encode_as(MessageType::SnapshotOthers, kMaxDatagramBytes, p_message, ctx);
	}
	if (r_dropped) {
		*r_dropped = p_message.others.size() - carried;
	}
	if (r_size) {
		r_size->bytes = bytes.size();
		r_size->carried = carried;
		r_size->delta_others = ctx.delta_others;
	}
	return bytes;
}

core::Result<SnapshotOthers> decode_snapshot_others(
		std::span<const uint8_t> p_datagram, const SnapshotBaselines *p_baselines) {
	GhostListContext ctx;
	ctx.store = p_baselines;
	return decode_as<SnapshotOthers>(
			p_datagram, { MessageType::SnapshotOthers, "SnapshotOthers", kMaxDatagramBytes }, ctx);
}

RemoteShot remote_shot_of(const sim::weapons::ShotEvent &p_shot) {
	RemoteShot s;
	s.slot = uint8_t(std::min<uint32_t>(p_shot.player_slot, 0xFF));
	s.shot_index = p_shot.shot_index;
	s.def = p_shot.def;
	s.time = p_shot.time;
	s.origin = p_shot.origin;
	s.direction = p_shot.direction;
	s.pellets = p_shot.pellets;
	s.tracer = p_shot.tracer;
	s.aim = p_shot.tracer ? p_shot.aim : sim::Vec3{};
	s.pellet_cone = p_shot.pellets > 1 ? p_shot.pellet_cone : 0.0f;
	s.power = p_shot.power;
	s.lock_target = p_shot.lock_target;
	return s;
}

uint16_t lock_wire(uint32_t p_lock_target) {
	const uint32_t base = sim::vehicles::kVehicleTargetIdBase;
	return p_lock_target >= base && p_lock_target - base < kNoLockWire ? uint16_t(p_lock_target - base) : kNoLockWire;
}

uint32_t lock_target_of(uint16_t p_wire) {
	return p_wire == kNoLockWire ? sw::kNoLockTarget : sim::vehicles::kVehicleTargetIdBase + p_wire;
}

uint8_t seat_weapon_heat_wire(float p_heat) {
	if (!(p_heat > 0.0f)) {
		return 0;
	}
	if (!(p_heat < 1.0f)) {
		return kSeatWeaponHeatFull;
	}
	const float scaled = std::round(p_heat * float(kSeatWeaponHeatFull));
	// WHY: only 0 heat sends 0 and only full heat 255, so the HUD movie's heat > 0 and heat >= 1 tests read as on the
	// server.
	return uint8_t(std::clamp(scaled, 1.0f, float(kSeatWeaponHeatFull - 1)));
}

float seat_weapon_heat_of(uint8_t p_wire) {
	return float(p_wire) / float(kSeatWeaponHeatFull);
}

ShotQuantization shot_frame_of(const sim::Vec3 &p_min, const sim::Vec3 &p_max, float p_margin) {
	ShotQuantization q;
	double extent = 0.0;
	for (size_t k = 0; k < 3; ++k) {
		q.origin_min[k] = std::isfinite(p_min[k]) ? std::floor(p_min[k]) - p_margin : 0.0f;
		if (std::isfinite(p_max[k])) {
			extent = std::max(extent, double(p_max[k]) + double(p_margin) - double(q.origin_min[k]));
		}
	}
	while (q.position_bits < kMaxShotFrameBits &&
			extent / kFrameStep + 0.5 >= double(frame_max_code(q.position_bits)) + 1.0) {
		++q.position_bits;
	}
	return q;
}

std::optional<RemoteShot> quantize_remote_shot(const RemoteShot &p_shot, const ShotQuantization &p_frame, sim::Tick p_server_tick) {
	const std::optional<ShotCodes> c = shot_codes(p_shot, p_frame, p_server_tick);
	if (!c) {
		return std::nullopt;
	}
	return shot_from_codes(*c, p_frame, p_server_tick);
}

std::vector<uint8_t> encode_shot_events(const ShotEvents &p_message, const ShotQuantization &p_frame,
		const sim::Vec3 &p_receiver_eye, size_t *r_dropped, size_t p_max_bytes) {
	size_t dropped = 0;
	struct Item {
		ShotCodes codes;
		size_t source = 0;
		double distance2 = 0;
	};
	std::vector<Item> items;
	items.reserve(p_message.shots.size());
	for (size_t i = 0; i < p_message.shots.size(); ++i) {
		const RemoteShot &s = p_message.shots[i];
		const std::optional<ShotCodes> c = shot_codes(s, p_frame, p_message.server_tick);
		if (!c) {
			++dropped;
			continue;
		}
		bool repeated = false;
		for (const Item &it : items) {
			repeated = repeated || (it.codes.slot == c->slot && it.codes.index == c->index);
		}
		if (repeated) {
			++dropped;
			continue;
		}
		double d2 = 0;
		for (size_t k = 0; k < 3; ++k) {
			const double d = double(s.origin[k]) - double(p_receiver_eye[k]);
			d2 += d * d;
		}
		items.push_back({ *c, i, std::isfinite(d2) ? d2 : 1e300 });
	}

	std::array<double, kMaxSlots> shooter_d2;
	shooter_d2.fill(1e301);
	for (const Item &it : items) {
		shooter_d2[it.codes.slot] = std::min(shooter_d2[it.codes.slot], it.distance2);
	}
	std::stable_sort(items.begin(), items.end(), [&](const Item &p_a, const Item &p_b) {
		const double a = shooter_d2[p_a.codes.slot], b = shooter_d2[p_b.codes.slot];
		if (a != b) {
			return a < b;
		}
		return p_a.codes.slot < p_b.codes.slot;
	});

	ShotEventsWire wire;
	wire.server_tick = p_message.server_tick;
	wire.position_bits = uint8_t(frame_bits(p_frame));
	ShotIndexChain chain;
	size_t bits = kTypeBits + count_bits([&](auto &r_a) { serialize(r_a, wire); });
	for (const Item &it : items) {
		if (wire.shots.size() >= kMaxShotsPerDatagram) {
			break;
		}
		const size_t b = shot_bits(it.codes, chain, wire.position_bits);
		if (bits + b > std::min(p_max_bytes, kMaxDatagramBytes) * 8) {
			break;
		}
		bits += b;
		wire.shots.push_back(it.codes);
	}
	dropped += items.size() - wire.shots.size();
	if (r_dropped) {
		*r_dropped = dropped;
	}
	return encode_as(MessageType::ShotEvents, kMaxDatagramBytes, wire);
}

core::Result<ShotEvents> decode_shot_events(std::span<const uint8_t> p_datagram, const ShotQuantization &p_frame) {
	const core::Result<ShotEventsWire> wire = decode_as<ShotEventsWire>(p_datagram, { MessageType::ShotEvents, "ShotEvents", kMaxDatagramBytes });
	if (!wire) {
		return wire.error();
	}
	ShotQuantization frame = p_frame;
	frame.position_bits = wire->position_bits;
	ShotEvents m;
	m.server_tick = wire->server_tick;
	m.position_bits = wire->position_bits;
	m.shots.reserve(wire->shots.size());
	for (const ShotCodes &c : wire->shots) {
		m.shots.push_back(shot_from_codes(c, frame, m.server_tick));
	}
	return m;
}

std::vector<uint8_t> encode_combat_events(const CombatEvents &p_message, const ShotQuantization &p_frame, size_t *r_clamped) {
	size_t clamped = 0;

	size_t budget = kMaxCombatEventsPerMessage;
	CombatEvents kept;
	kept.server_tick = p_message.server_tick;
	for (const HitEvent &h : p_message.hits) {
		if (h.victim >= kMaxSlots || h.shooter >= kMaxSlots || budget == 0) {
			++clamped;
			continue;
		}
		kept.hits.push_back(h);
		--budget;
	}
	for (const DeathEvent &d : p_message.deaths) {
		if (d.victim >= kMaxSlots || (d.killer >= kMaxSlots && d.killer != kNoKiller) || budget == 0) {
			++clamped;
			continue;
		}
		kept.deaths.push_back(d);
		--budget;
	}
	for (const DetonationWire &d : p_message.detonations) {
		if (d.shooter >= kMaxSlots || d.def >= kMaxWireDefs || budget == 0) {
			++clamped;
			continue;
		}
		kept.detonations.push_back(d);
		--budget;
	}
	for (const ReviveEvent &v : p_message.revives) {
		if (v.reviver >= kMaxSlots || v.revived >= kMaxSlots || budget == 0) {
			++clamped;
			continue;
		}
		kept.revives.push_back(v);
		--budget;
	}
	std::vector<uint8_t> bytes = encode_as(MessageType::CombatEvents, kMaxReliableBytes, kept, p_frame, clamped);
	if (r_clamped) {
		*r_clamped = clamped;
	}
	return bytes;
}

core::Result<CombatEvents> decode_combat_events(std::span<const uint8_t> p_datagram, const ShotQuantization &p_frame) {
	size_t clamped = 0;
	return decode_as<CombatEvents>(p_datagram, { MessageType::CombatEvents, "CombatEvents" }, p_frame, clamped);
}

std::vector<uint8_t> encode_kit_select(const KitSelect &p_message) {
	return encode_as(MessageType::KitSelect, kMaxReliableBytes, p_message);
}

core::Result<KitSelect> decode_kit_select(std::span<const uint8_t> p_datagram) {
	return decode_as<KitSelect>(p_datagram, { MessageType::KitSelect, "KitSelect" });
}

std::vector<uint8_t> encode_match_state(const MatchState &p_message) {
	return encode_as(MessageType::MatchState, kMaxReliableBytes, canonical_match_state(p_message));
}

core::Result<MatchState> decode_match_state(std::span<const uint8_t> p_datagram) {
	return decode_as<MatchState>(p_datagram, { MessageType::MatchState, "MatchState" });
}

std::vector<uint8_t> encode_player_list(const PlayerList &p_message, size_t *r_clamped) {
	size_t clamped = 0;
	const PlayerList canonical = canonical_player_list(p_message, clamped);
	if (r_clamped) {
		*r_clamped = clamped;
	}
	return encode_as(MessageType::PlayerList, kMaxReliableBytes, canonical);
}

core::Result<PlayerList> decode_player_list(std::span<const uint8_t> p_datagram) {
	return decode_as<PlayerList>(p_datagram, { MessageType::PlayerList, "PlayerList" });
}

std::vector<uint8_t> encode_spawn_request(const SpawnRequest &p_message) {
	return encode_as(MessageType::SpawnRequest, kMaxReliableBytes, p_message);
}

core::Result<SpawnRequest> decode_spawn_request(std::span<const uint8_t> p_datagram) {
	return decode_as<SpawnRequest>(p_datagram, { MessageType::SpawnRequest, "SpawnRequest" });
}

std::vector<uint8_t> encode_suicide_request() {
	return encode_as(MessageType::SuicideRequest, kMaxReliableBytes, SuicideRequest{});
}

core::Result<SuicideRequest> decode_suicide_request(std::span<const uint8_t> p_datagram) {
	return decode_as<SuicideRequest>(p_datagram, { MessageType::SuicideRequest, "SuicideRequest" });
}

std::vector<uint8_t> encode_loadout_request(const LoadoutRequest &p_message) {
	return encode_as(MessageType::LoadoutRequest, kMaxReliableBytes, p_message);
}

core::Result<LoadoutRequest> decode_loadout_request(std::span<const uint8_t> p_datagram) {
	return decode_as<LoadoutRequest>(p_datagram, { MessageType::LoadoutRequest, "LoadoutRequest" });
}

std::vector<uint8_t> encode_soldier_gear(const SoldierGear &p_message) {
	return encode_as(MessageType::SoldierGear, kMaxReliableBytes, p_message);
}

core::Result<SoldierGear> decode_soldier_gear(std::span<const uint8_t> p_datagram) {
	return decode_as<SoldierGear>(p_datagram, { MessageType::SoldierGear, "SoldierGear" });
}

std::vector<uint8_t> encode_mismatch(const Mismatch &p_message) {
	return encode_as(MessageType::Mismatch, kMaxReliableBytes, p_message);
}

core::Result<Mismatch> decode_mismatch(std::span<const uint8_t> p_datagram) {
	return decode_as<Mismatch>(p_datagram, { MessageType::Mismatch, "Mismatch" });
}

std::vector<uint8_t> encode_round_over_info(const RoundOverInfo &p_message) {
	return encode_as(MessageType::RoundOverInfo, kMaxReliableBytes, p_message);
}

core::Result<RoundOverInfo> decode_round_over_info(std::span<const uint8_t> p_datagram) {
	return decode_as<RoundOverInfo>(p_datagram, { MessageType::RoundOverInfo, "RoundOverInfo" });
}

std::vector<uint8_t> encode_prepare(const Prepare &p_message) {
	Prepare m = p_message;
	m.permille = std::min<uint16_t>(m.permille, 1000);
	return encode_as(MessageType::Prepare, kMaxReliableBytes, m);
}

core::Result<Prepare> decode_prepare(std::span<const uint8_t> p_datagram) {
	return decode_as<Prepare>(p_datagram, { MessageType::Prepare, "Prepare" });
}

std::vector<uint8_t> encode_level_change(const LevelChange &p_message) {
	return encode_as(MessageType::LevelChange, kMaxReliableBytes, p_message);
}

core::Result<LevelChange> decode_level_change(std::span<const uint8_t> p_datagram) {
	return decode_as<LevelChange>(p_datagram, { MessageType::LevelChange, "LevelChange" });
}

std::vector<uint8_t> encode_logic_events(const LogicEvents &p_message, size_t *r_dropped) {
	LogicEvents kept;
	kept.server_tick = p_message.server_tick;
	for (const sim::logic::LogicNetworkedEvent &e : p_message.events) {
		const bool valid = e.tick <= p_message.server_tick && e.context.player >= -1 &&
				e.context.player < int32_t(kMaxSlots) && e.context.team <= kMaxTeam;
		if (valid && kept.events.size() < kMaxLogicEventsPerMessage) {
			kept.events.push_back(e);
		}
	}
	if (r_dropped) {
		*r_dropped = p_message.events.size() - kept.events.size();
	}
	return encode_as(MessageType::LogicEvents, kMaxReliableBytes, kept);
}

core::Result<LogicEvents> decode_logic_events(std::span<const uint8_t> p_datagram) {
	return decode_as<LogicEvents>(p_datagram, { MessageType::LogicEvents, "LogicEvents" });
}

std::vector<uint8_t> encode_full_sync(const FullSync &p_message) {
	FullSync m = p_message;
	sim::logic::LogicGhost &g = m.ghost;
	g.bool_count = std::min(g.bool_count, sim::logic::kMaxGhostEntries);
	g.bool_bits.resize(ghost_words(g.bool_count));
	if (const size_t tail = g.bool_count % kGhostBoolsPerWord; tail != 0) {
		g.bool_bits.back() &= (uint64_t(1) << tail) - 1;
	}
	g.transforms.resize(std::min(g.transforms.size(), sim::logic::kMaxGhostEntries));
	g.sequence_start.resize(std::min(g.sequence_start.size(), sim::logic::kMaxGhostEntries));
	return encode_as(MessageType::FullSync, kMaxReliableBytes, m);
}

core::Result<FullSync> decode_full_sync(std::span<const uint8_t> p_datagram) {
	return decode_as<FullSync>(p_datagram, { MessageType::FullSync, "FullSync" });
}

std::vector<uint8_t> encode_logic_delta(const LogicDelta &p_message, size_t *r_dropped) {
	LogicDelta kept;
	kept.tick = p_message.tick;
	for (const sim::logic::LogicGhost::BoolDelta &row : p_message.rows) {
		if (row.index < sim::logic::kMaxGhostEntries && (kept.rows.empty() || row.index > kept.rows.back().index)) {
			kept.rows.push_back(row);
		}
	}
	if (r_dropped) {
		*r_dropped = p_message.rows.size() - kept.rows.size();
	}
	return encode_as(MessageType::LogicDelta, kMaxReliableBytes, kept);
}

core::Result<LogicDelta> decode_logic_delta(std::span<const uint8_t> p_datagram) {
	return decode_as<LogicDelta>(p_datagram, { MessageType::LogicDelta, "LogicDelta" });
}

std::vector<uint8_t> encode_squad_request(const SquadRequest &p_message) {
	return encode_as(MessageType::SquadRequest, kMaxReliableBytes, p_message);
}

core::Result<SquadRequest> decode_squad_request(std::span<const uint8_t> p_datagram) {
	return decode_as<SquadRequest>(p_datagram, { MessageType::SquadRequest, "SquadRequest" });
}

std::vector<uint8_t> encode_squad_order(const SquadOrder &p_message) {
	return encode_as(MessageType::SquadOrder, kMaxReliableBytes, p_message);
}

core::Result<SquadOrder> decode_squad_order(std::span<const uint8_t> p_datagram) {
	return decode_as<SquadOrder>(p_datagram, { MessageType::SquadOrder, "SquadOrder" });
}

std::vector<uint8_t> encode_deployables(const Deployables &p_message) {
	return encode_as(MessageType::Deployables, kMaxReliableBytes, p_message);
}

core::Result<Deployables> decode_deployables(std::span<const uint8_t> p_datagram) {
	return decode_as<Deployables>(p_datagram, { MessageType::Deployables, "Deployables" });
}

bool set_player_name(PlayerRow &r_row, std::string_view p_name) {
	r_row.name = {};
	size_t n = std::min(p_name.size(), kMaxPlayerNameBytes);
	while (n > 0 && !valid_utf8(p_name.substr(0, n))) {
		--n;
	}
	std::copy_n(p_name.data(), n, r_row.name.data());
	r_row.name_bytes = uint8_t(n);
	return n != p_name.size();
}

std::string_view player_name(const PlayerRow &p_row) {
	return std::string_view(p_row.name.data(), std::min<size_t>(p_row.name_bytes, kMaxPlayerNameBytes));
}

std::vector<uint8_t> encode_spot_request(const SpotRequest &p_message) {
	return encode_as(MessageType::SpotRequest, kMaxReliableBytes, p_message);
}

core::Result<SpotRequest> decode_spot_request(std::span<const uint8_t> p_datagram) {
	return decode_as<SpotRequest>(p_datagram, { MessageType::SpotRequest, "SpotRequest" });
}

std::vector<uint8_t> encode_order_request(const OrderRequest &p_message) {
	return encode_as(MessageType::OrderRequest, kMaxReliableBytes, p_message);
}

core::Result<OrderRequest> decode_order_request(std::span<const uint8_t> p_datagram) {
	return decode_as<OrderRequest>(p_datagram, { MessageType::OrderRequest, "OrderRequest" });
}

std::vector<uint8_t> encode_focus_point_request(const FocusPointRequest &p_message) {
	return encode_as(MessageType::FocusPointRequest, kMaxReliableBytes, p_message);
}

core::Result<FocusPointRequest> decode_focus_point_request(std::span<const uint8_t> p_datagram) {
	return decode_as<FocusPointRequest>(p_datagram, { MessageType::FocusPointRequest, "FocusPointRequest" });
}

std::vector<uint8_t> encode_spot_states(const SpotStates &p_message) {
	return encode_as(MessageType::SpotStates, kMaxReliableBytes, p_message);
}

core::Result<SpotStates> decode_spot_states(std::span<const uint8_t> p_datagram) {
	return decode_as<SpotStates>(p_datagram, { MessageType::SpotStates, "SpotStates" });
}

std::vector<uint8_t> encode_order_notice(const OrderNotice &p_message) {
	return encode_as(MessageType::OrderNotice, kMaxReliableBytes, p_message);
}

core::Result<OrderNotice> decode_order_notice(std::span<const uint8_t> p_datagram) {
	return decode_as<OrderNotice>(p_datagram, { MessageType::OrderNotice, "OrderNotice" });
}

std::vector<uint8_t> encode_conquest_state(const ConquestState &p_message) {
	return encode_as(MessageType::ConquestState, kMaxReliableBytes, p_message);
}

core::Result<ConquestState> decode_conquest_state(std::span<const uint8_t> p_datagram) {
	return decode_as<ConquestState>(p_datagram, { MessageType::ConquestState, "ConquestState" });
}

std::vector<uint8_t> encode_spawn_answer(const SpawnAnswer &p_message) {
	return encode_as(MessageType::SpawnAnswer, kMaxReliableBytes, p_message);
}

core::Result<SpawnAnswer> decode_spawn_answer(std::span<const uint8_t> p_datagram) {
	return decode_as<SpawnAnswer>(p_datagram, { MessageType::SpawnAnswer, "SpawnAnswer" });
}

std::vector<uint8_t> encode_vehicle_states(const VehicleStates &p_message) {
	return encode_as(MessageType::VehicleStates, kMaxDatagramBytes, p_message);
}

core::Result<VehicleStates> decode_vehicle_states(std::span<const uint8_t> p_datagram) {
	return decode_as<VehicleStates>(p_datagram, { MessageType::VehicleStates, "VehicleStates", kMaxDatagramBytes });
}

size_t vehicle_states_bits(const VehicleStates &p_message) {
	return kTypeBits + count_bits([&](auto &r_a) { serialize(r_a, p_message); });
}

std::vector<uint8_t> encode_tree_states(const TreeStates &p_message) {
	return encode_as(MessageType::TreeStates, kMaxDatagramBytes, p_message);
}

core::Result<TreeStates> decode_tree_states(std::span<const uint8_t> p_datagram) {
	return decode_as<TreeStates>(p_datagram, { MessageType::TreeStates, "TreeStates", kMaxDatagramBytes });
}
}
