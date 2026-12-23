#pragma once

#include "bf3/core/cache/digest.h"
#include "bf3/core/gameplay/death_body.h"
#include "bf3/core/result.h"
#include "bf3/net/weapons_wire.h"
#include "bf3/sim/command.h"
#include "bf3/sim/commo.h"
#include "bf3/sim/logic/logic_runtime.h"
#include "bf3/sim/soldier_state.h"
#include "bf3/sim/spotting.h"
#include "bf3/sim/vehicle_types.h"
#include "bf3/sim/weapons/ballistics.h"
#include "bf3/sim/weapons/damage.h"
#include "bf3/sim/weapons/hit_target.h"
#include "bf3/sim/weapons/weapon_sim.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace bf3::net {

inline constexpr uint16_t kProtocolVersion = 29;
inline constexpr uint8_t kChannelUnreliable = 0;
inline constexpr uint8_t kChannelReliable = 1;
inline constexpr uint8_t kChannelBulk = 2;
inline constexpr size_t kChannelCount = 3;
inline constexpr size_t kMaxDatagramBytes = 1200;
inline constexpr size_t kCommandsPerPacket = 4;
inline constexpr size_t kMaxSlots = 128;
inline constexpr size_t kMaxNameBytes = 32;

inline constexpr uint8_t kMaxKits = 4;
inline constexpr uint8_t kMaxTeam = 2;
inline constexpr uint16_t kMaxWireDefs = 255;
inline constexpr size_t kLoadoutItems = sim::weapons::kMaxWeaponSlots;
inline constexpr size_t kLoadoutAccessories = 4;
inline constexpr std::array<uint16_t, sim::weapons::kMaxWeaponSlots> kNoSpawnDefs = [] {
	std::array<uint16_t, sim::weapons::kMaxWeaponSlots> a{};
	a.fill(sim::weapons::kNoWeapon);
	return a;
}();
inline constexpr size_t kMaxTargetRows = 128;

inline constexpr size_t kMaxDebugReportBytes = 2 * 1024 * 1024;

enum class MessageType : uint8_t {

	Snapshot = 1,
	CommandPacket = 2,

	Hello = 16,
	MatchInfo = 17,
	Ready = 18,
	Spawned = 19,
	Loading = 20,
	Kick = 21,
	Bye = 22,
	Debug = 30,
	DebugReport = 31,

	SnapshotOthers = 3,
	ShotEvents = 4,
	CombatEvents = 23,
	KitSelect = 24,

	MatchState = 25,
	PlayerList = 26,
	SpawnRequest = 27,
	SuicideRequest = 28,
	LoadoutRequest = 29,
	SoldierGear = 32,

	Mismatch = 33,
	RoundOverInfo = 34,
	Prepare = 35,
	LevelChange = 36,
	LogicEvents = 37,
	FullSync = 38,
	LogicDelta = 39,
	SquadRequest = 40,
	SquadOrder = 41,
	Deployables = 42,
	SpotRequest = 43,
	OrderRequest = 44,
	SpotStates = 45,
	OrderNotice = 46,
	ConquestState = 47,
	SpawnAnswer = 48,
	VehicleStates = 49,
	FocusPointRequest = 50,
	TreeStates = 51,
};

std::optional<MessageType> peek_type(std::span<const uint8_t> p_datagram);

uint64_t game_build();

struct Hello {
	uint16_t protocol = kProtocolVersion;
	uint64_t game_build = 0;
	std::string name;
};

enum class MatchPhase : uint8_t {
	Loading = 0,
	PreRound = 1,
	InRound = 2,
	RoundOver = 3,
	Restarting = 4,
	LevelChange = 5
};

struct NextLevel {
	std::string level;
	std::string mode;
	std::optional<core::Sha256Digest> source_digest;
	uint64_t logic_digest = 0;

	bool operator==(const NextLevel &) const = default;
};

struct MatchInfo {
	uint16_t protocol = kProtocolVersion;
	std::string level;
	std::string mode;
	uint16_t sim_hz = uint16_t(sim::kSimHz);
	uint8_t snapshot_divisor = 2;
	uint8_t slot = 0;
	sim::Tick server_tick = 0;
	MatchPhase phase = MatchPhase::InRound;
	std::optional<core::Sha256Digest> source_digest;

	uint64_t motor_hash = 0;

	uint64_t match_seed = 0;
	uint64_t weapon_hash = 0;
	uint8_t weapon_flags = 0;
	uint64_t kit_hash = 0;
	uint8_t max_rewind_ticks = 0;

	uint64_t logic_digest = 0;
	uint8_t rules_flags = 0;

	uint64_t sim_digest = 0;
	uint32_t round_id = 0;
	std::optional<NextLevel> next;
};

namespace weapon_flags {
inline constexpr uint8_t kExactAim = 1u << 0;
inline constexpr uint8_t kInfiniteMagazine = 1u << 1;
}

struct ComponentDigests {
	uint64_t sim = 0;
	uint64_t motor = 0;
	uint64_t weapon = 0;
	uint64_t kit = 0;
	uint64_t logic = 0;
	uint64_t rules = 0;

	bool operator==(const ComponentDigests &) const = default;
};

struct Ready {
	std::optional<core::Sha256Digest> source_digest;
	std::optional<ComponentDigests> digests;
};

struct Spawned {
	uint8_t slot = 0;
	uint32_t spawn_index = 0;
	sim::SoldierState state;

	uint8_t kit = 0;
	uint8_t team = 1;

	bool revived = false;
	std::array<uint16_t, sim::weapons::kMaxWeaponSlots> defs = kNoSpawnDefs;
	uint32_t specializations = 0;
};

enum class LoadWarmth : uint8_t { Warm = 0, Cold = 1 };

struct Loading {
	uint32_t round_id = 0;
	uint8_t stage = 0;
	uint16_t permille = 0;
	LoadWarmth warmth = LoadWarmth::Warm;
	uint16_t eta_s = 0;
};

enum class KickReason : uint8_t {
	Protocol = 0,
	Build = 1,
	Full = 2,
	Source = 3,
	Collision = 4,
	Motor = 5,
	Weapon = 6,
	Kit = 7,
	Logic = 8,
	Rules = 9,
	LoadTimeout = 10,
	LoadStalled = 11,
};

struct Kick {
	std::string reason;
	KickReason code = KickReason::Protocol;
};

Kick protocol_kick(uint16_t p_peer_protocol);

enum class DebugKind : uint8_t {

	Teleport = 1,
	SpawnAt = 2,

	SpawnSweep = 3,
	SetSeed = 4,

	Trace = 5,

	SpawnTarget = 6,

	TargetInfo = 7,

	Revive = 8,

	TreeHit = 9,

	Hold = 10,

	VehicleRadar = 11,
};
inline constexpr uint32_t kMaxTraceTicks = 1200;

struct DebugRequest {
	DebugKind kind = DebugKind::Teleport;
	uint32_t id = 0;
	sim::Vec3 position{};
	uint16_t yaw = 0;
	uint32_t index = 0;
	uint32_t ticks = 60;

	uint8_t slot = 0;
	sim::Pose pose = sim::Pose::Stand;
};

struct TargetInfoRow {
	uint8_t slot = 0;
	sim::Pose pose = sim::Pose::Stand;
	sim::Vec3 feet{};
	uint16_t yaw = 0;
	sim::weapons::HitTarget target;
};

inline constexpr size_t kMaxTraceShots = 8;
inline constexpr size_t kMaxTraceProjectiles = 8;
inline constexpr size_t kMaxTraceDamage = 8;
inline constexpr size_t kMaxTraceDetonations = 2;
inline constexpr size_t kMaxTraceDeaths = 4;
struct TraceDeath {
	uint8_t victim = 0;
	uint8_t killer = 0;
	uint32_t shot_index = 0;
};
struct TraceGunplayTick {
	sim::Tick tick = 0;
	std::vector<sim::weapons::ShotEvent> shots;
	std::vector<sim::Vec3> projectiles;
	std::vector<uint32_t> projectile_shots;
	std::vector<sim::weapons::DamageEvent> damage;
	std::vector<sim::weapons::DetonationEvent> detonations;
	std::vector<TraceDeath> deaths;
};

struct SpawnSweepRow {
	uint32_t index = 0;
	bool ok = false;
	sim::Vec3 point{};
	sim::Vec3 settled{};
	float lift = 0, shift = 0, gap = 0;
	bool grounded = false, overlapping = false;
};

struct DebugReport {
	uint32_t id = 0;
	bool ok = false;
	std::string text;
	std::vector<SpawnSweepRow> sweep;
	std::vector<sim::SoldierState> trace;

	std::vector<TargetInfoRow> targets;
	std::vector<TraceGunplayTick> trace_gunplay;
	uint32_t trace_dropped = 0;
};

std::vector<uint8_t> encode_hello(const Hello &p_message);
std::vector<uint8_t> encode_match_info(const MatchInfo &p_message);
std::vector<uint8_t> encode_ready(const Ready &p_message);
std::vector<uint8_t> encode_spawned(const Spawned &p_message);
std::vector<uint8_t> encode_loading(const Loading &p_message);
std::vector<uint8_t> encode_kick(const Kick &p_message);
std::vector<uint8_t> encode_bye();
std::vector<uint8_t> encode_debug(const DebugRequest &p_message);
std::vector<uint8_t> encode_debug_report(const DebugReport &p_message);
core::Result<Hello> decode_hello(std::span<const uint8_t> p_datagram);
core::Result<MatchInfo> decode_match_info(std::span<const uint8_t> p_datagram);
core::Result<Ready> decode_ready(std::span<const uint8_t> p_datagram);
core::Result<Spawned> decode_spawned(std::span<const uint8_t> p_datagram);
core::Result<Loading> decode_loading(std::span<const uint8_t> p_datagram);
core::Result<Kick> decode_kick(std::span<const uint8_t> p_datagram);
core::Result<DebugRequest> decode_debug(std::span<const uint8_t> p_datagram);
core::Result<DebugReport> decode_debug_report(std::span<const uint8_t> p_datagram);

struct CommandPacket {
	uint16_t newest_snapshot = 0;
	uint32_t snapshot_ack_bits = 0;
	std::array<sim::Command, kCommandsPerPacket> commands{};
	uint8_t count = 0;

	uint32_t others_ack_bits = 0;
};

bool snapshot_acked(const CommandPacket &p_packet, uint16_t p_seq);
bool others_acked(const CommandPacket &p_packet, uint16_t p_seq);
std::vector<uint8_t> encode_command_packet(const CommandPacket &p_packet);
core::Result<CommandPacket> decode_command_packet(std::span<const uint8_t> p_datagram);

struct OtherSoldier {
	uint8_t slot = 0;
	uint8_t generation = 0;
	sim::Vec3 position{};
	sim::Vec3 velocity{};
	uint16_t yaw = 0;
	int16_t pitch = 0;
	sim::Pose pose = sim::Pose::Stand;
	sim::Pose target_pose = sim::Pose::Stand;
	uint8_t transition = 0;
	sim::MoveMode mode = sim::MoveMode::OnGround;
	uint8_t flags = 0;
	uint8_t vault_kind = 0;
	uint8_t vault_ticks = 0;

	uint8_t weapon = 0xFF;
	uint8_t weapon_phase = 0;
	bool firing = false;
	bool ads = false;
	uint8_t reload_seq = 0;
	uint8_t burst_seq = 0;

	uint8_t team = 0;

	bool operator==(const OtherSoldier &) const = default;
};

OtherSoldier quantize_other(uint8_t p_slot, const sim::SoldierState &p_state);

void set_other_weapon(OtherSoldier &r_other, uint16_t p_def, sim::weapons::WeaponPhase p_phase, bool p_firing, bool p_ads, uint32_t p_reload_count,
		uint32_t p_burst_count);

void set_other_team(OtherSoldier &r_other, uint8_t p_team);

inline constexpr uint16_t kMaxSuppressionAge = 4095;

struct OwnSuppression {
	uint16_t level = 0;
	uint16_t age = 0;

	bool operator==(const OwnSuppression &) const = default;
};

inline constexpr uint16_t kNoLockWire = 0xFFFF;

struct OwnLock {
	uint16_t target = kNoLockWire;
	uint8_t amount = 0;
	bool locked = false;

	bool operator==(const OwnLock &) const = default;
};

uint16_t lock_wire(uint32_t p_lock_target);
uint32_t lock_target_of(uint16_t p_wire);

inline constexpr uint8_t kMaxSeatWeaponWire = 15;
inline constexpr uint8_t kSeatWeaponHeatFull = 255;

struct OwnSeatWeapon {
	uint8_t weapon = 0;
	uint16_t magazine = 0;
	uint8_t heat = 0;
	bool reloading = false;

	bool operator==(const OwnSeatWeapon &) const = default;
};

uint8_t seat_weapon_heat_wire(float p_heat);
float seat_weapon_heat_of(uint8_t p_wire);

struct Snapshot {
	uint16_t seq = 0;
	sim::Tick server_tick = 0;
	uint32_t applied_sequence = 0;
	bool applied_repeated = false;
	int8_t command_buffer_ticks = 0;
	uint16_t sequence_echo = 0;
	uint16_t echo_hold_100us = 0;
	uint16_t own_events = 0;
	std::optional<sim::SoldierState> own;
	std::vector<OtherSoldier> others;

	std::optional<WeaponsWire> own_weapons;
	std::vector<uint8_t> removed;
	std::optional<OwnSuppression> own_suppression;
	std::optional<OwnLock> own_lock;
	std::optional<OwnSeatWeapon> own_seat_weapon;
	std::optional<uint16_t> own_enter_target;
};

inline constexpr uint8_t kMaxBaselineBack = 31;
inline constexpr size_t kBaselineRing = 64;

struct OtherBaseline {
	uint8_t back = 0;
	sim::Tick tick = 0;
	OtherSoldier record;
};

struct OwnBaseline {
	uint8_t back = 0;
	sim::Tick tick = 0;
	sim::SoldierState state;
	std::optional<WeaponsWire> weapons;
};

struct SnapshotBases {
	OwnBaseline own;
	std::vector<OtherBaseline> others;
	size_t required = 0;
	size_t required_bytes = kMaxDatagramBytes;
};

struct SnapshotSize {
	size_t bytes = 0;
	size_t carried = 0;
	size_t delta_others = 0;
	bool own_delta = false;
};

class SnapshotBaselines {
public:
	SnapshotBaselines();
	void clear();
	void keep(uint16_t p_seq, sim::Tick p_tick, const std::optional<sim::SoldierState> &p_own,
			const std::optional<WeaponsWire> &p_weapons, std::span<const OtherSoldier> p_others);
	const OtherSoldier *other(uint8_t p_slot, uint16_t p_seq, sim::Tick &r_tick) const;
	const sim::SoldierState *own(uint16_t p_seq, sim::Tick &r_tick, const WeaponsWire *&r_weapons) const;

private:
	struct OtherEntry {
		bool valid = false;
		uint16_t seq = 0;
		sim::Tick tick = 0;
		OtherSoldier record;
	};
	struct OwnEntry {
		bool valid = false;
		uint16_t seq = 0;
		sim::Tick tick = 0;
		sim::SoldierState state;
		bool has_weapons = false;
		WeaponsWire weapons;
	};
	std::vector<OtherEntry> others_;
	std::vector<OwnEntry> own_;
};

std::vector<uint8_t> encode_snapshot(const Snapshot &p_snapshot, size_t *r_dropped = nullptr,
		const SnapshotBases *p_bases = nullptr, size_t p_max_bytes = kMaxDatagramBytes, SnapshotSize *r_size = nullptr);

constexpr bool seq_newer(uint16_t p_a, uint16_t p_b) {
	return p_a != p_b && uint16_t(p_a - p_b) < 0x8000u;
}
core::Result<Snapshot> decode_snapshot(
		std::span<const uint8_t> p_datagram, const SnapshotBaselines *p_baselines = nullptr);

struct SnapshotOthers {
	uint16_t seq = 0;
	sim::Tick server_tick = 0;
	std::vector<OtherSoldier> others;
};
std::vector<uint8_t> encode_snapshot_others(const SnapshotOthers &p_message, size_t *r_dropped = nullptr,
		std::span<const OtherBaseline> p_bases = {}, SnapshotSize *r_size = nullptr,
		size_t p_max_bytes = kMaxDatagramBytes, size_t p_required = 0, size_t p_required_bytes = kMaxDatagramBytes);
core::Result<SnapshotOthers> decode_snapshot_others(
		std::span<const uint8_t> p_datagram, const SnapshotBaselines *p_baselines = nullptr);

struct RemoteShot {
	uint8_t slot = 0;
	uint32_t shot_index = 0;
	uint16_t def = sim::weapons::kNoWeapon;
	sim::weapons::SimTime time = 0;
	sim::Vec3 origin{};
	sim::Vec3 direction{};
	uint8_t pellets = 1;
	bool tracer = false;
	sim::Vec3 aim{};
	float pellet_cone = 0;
	float power = 1;
	uint32_t lock_target = sim::weapons::kNoLockTarget;
	bool vehicle = false;
};
inline constexpr size_t kMaxShotsPerDatagram = 128;
inline constexpr uint8_t kMinShotFrameBits = 20;
inline constexpr uint8_t kMaxShotFrameBits = 23;
struct ShotEvents {
	sim::Tick server_tick = 0;
	uint8_t position_bits = kMinShotFrameBits;
	std::vector<RemoteShot> shots;
};

struct ShotQuantization {
	sim::Vec3 origin_min{};
	uint8_t position_bits = kMinShotFrameBits;
};
ShotQuantization shot_frame_of(const sim::Vec3 &p_min, const sim::Vec3 &p_max, float p_margin);

inline constexpr uint32_t kMaxShotTicksBack = 7;
std::vector<uint8_t> encode_shot_events(const ShotEvents &p_message, const ShotQuantization &p_frame,
		const sim::Vec3 &p_receiver_eye, size_t *r_dropped = nullptr, size_t p_max_bytes = kMaxDatagramBytes);
core::Result<ShotEvents> decode_shot_events(std::span<const uint8_t> p_datagram, const ShotQuantization &p_frame);

std::optional<RemoteShot> quantize_remote_shot(const RemoteShot &p_shot, const ShotQuantization &p_frame, sim::Tick p_server_tick);

RemoteShot remote_shot_of(const sim::weapons::ShotEvent &p_shot);

inline constexpr unsigned kHitBoneBits = 3;
inline constexpr uint8_t kNoHitBone = (1u << kHitBoneBits) - 1u;
inline constexpr unsigned kHitImpactBits = 4;
inline constexpr uint8_t kNoHitImpact = (1u << kHitImpactBits) - 1u;

struct HitEvent {
	uint8_t victim = 0;
	uint8_t shooter = 0;
	uint32_t shot_index = 0;
	uint8_t pellet = 0;
	sim::weapons::HitZone zone = sim::weapons::HitZone::Body;
	float damage = 0;
	float health_after = 0;
	sim::Vec3 position{};
	sim::Vec3 normal{};
	sim::weapons::SimTime time = 0;
	sim::weapons::DamageKind kind = sim::weapons::DamageKind::Bullet;
	uint8_t bone = kNoHitBone;
	uint8_t impact = kNoHitImpact;
	sim::Vec3 direction{};
};
inline constexpr uint8_t kNoKiller = 0xFF;

struct DeathEvent {
	uint8_t victim = 0;
	uint8_t killer = 0;
	uint16_t def = sim::weapons::kNoWeapon;
	sim::weapons::HitZone zone = sim::weapons::HitZone::Body;
	uint32_t shot_index = 0;
	bool headshot = false;
	sim::weapons::SimTime time = 0;

	sim::Tick respawn_tick = 0;
	sim::Tick revive_until = 0;
	float killer_health = 0;
	core::gameplay::DeathRecord record;
};

struct DetonationWire {
	uint8_t shooter = 0;
	uint32_t shot_index = 0;
	uint16_t def = sim::weapons::kNoWeapon;
	sim::weapons::SimTime time = 0;
	sim::Vec3 position{};
	sim::Vec3 normal{};
	bool dud = false;
	bool vehicle = false;
};

struct ReviveEvent {
	uint8_t reviver = 0;
	uint8_t revived = 0;
	sim::Tick tick = 0;
};
inline constexpr size_t kMaxCombatEventsPerMessage = 256;
struct CombatEvents {
	sim::Tick server_tick = 0;
	uint8_t position_bits = kMinShotFrameBits;
	std::vector<HitEvent> hits;
	std::vector<DeathEvent> deaths;
	std::vector<DetonationWire> detonations;
	std::vector<ReviveEvent> revives;
};

std::vector<uint8_t> encode_combat_events(const CombatEvents &p_message, const ShotQuantization &p_frame, size_t *r_clamped = nullptr);
core::Result<CombatEvents> decode_combat_events(std::span<const uint8_t> p_datagram, const ShotQuantization &p_frame);

struct KitSelect {
	uint8_t kit = 0;
	uint8_t team = 0;
};
std::vector<uint8_t> encode_kit_select(const KitSelect &p_message);
core::Result<KitSelect> decode_kit_select(std::span<const uint8_t> p_datagram);

namespace rules_flags {
inline constexpr uint8_t kTdm = 1u << 0;
inline constexpr uint8_t kDeployScreen = 1u << 1;
inline constexpr uint8_t kRevive = 1u << 2;
inline constexpr uint8_t kOnlySquadLeaderSpawn = 1u << 3;
}

namespace restrict_bits {
inline constexpr uint32_t kThrottle = 1u << 0;
inline constexpr uint32_t kStrafe = 1u << 1;
inline constexpr uint32_t kYaw = 1u << 2;
inline constexpr uint32_t kPitch = 1u << 3;
inline constexpr uint32_t kJump = 1u << 4;
inline constexpr uint32_t kCrouch = 1u << 5;
inline constexpr uint32_t kProne = 1u << 6;
inline constexpr uint32_t kFire = 1u << 7;
inline constexpr uint32_t kZoom = 1u << 8;
inline constexpr uint32_t kReload = 1u << 9;
inline constexpr uint32_t kSprint = 1u << 10;
inline constexpr uint32_t kMelee = 1u << 11;
inline constexpr uint32_t kThrowGrenade = 1u << 12;
inline constexpr uint32_t kAll = (1u << 13) - 1;
}

// STAND-IN: the Yaw, Pitch, Crouch, Prone, Melee and ThrowGrenade bits are not applied (melee and grenades go out on
// the Fire button). Settle: a level whose InputRestriction refuses one of them.
constexpr sim::Command restrict_command(sim::Command p_command, sim::Tick p_restrict_until_tick, uint32_t p_allowed) {
	if (p_restrict_until_tick == 0 || p_command.tick >= p_restrict_until_tick) {
		return p_command;
	}
	if ((p_allowed & restrict_bits::kThrottle) == 0) {
		p_command.move_forward = 0;
	}
	if ((p_allowed & restrict_bits::kStrafe) == 0) {
		p_command.move_right = 0;
	}
	uint32_t refused = 0;
	if ((p_allowed & restrict_bits::kJump) == 0) {
		refused |= sim::buttons::kJump;
	}
	if ((p_allowed & restrict_bits::kFire) == 0) {
		refused |= sim::buttons::kFire;
	}
	if ((p_allowed & restrict_bits::kZoom) == 0) {
		refused |= sim::buttons::kZoom;
	}
	if ((p_allowed & restrict_bits::kReload) == 0) {
		refused |= sim::buttons::kReload;
	}
	if ((p_allowed & restrict_bits::kSprint) == 0) {
		refused |= sim::buttons::kSprint;
	}
	p_command.buttons &= ~refused;
	return p_command;
}

struct MatchState {
	MatchPhase phase = MatchPhase::Loading;
	sim::Tick round_start_tick = 0;
	sim::Tick countdown_end_tick = 0;
	std::array<int32_t, 2> kills{};
	int32_t kill_limit = 0;
	uint8_t winner = 0;
	bool killer_camera = true;
	sim::Tick round_end_tick = 0;
	sim::Tick unspawn_tick = 0;
	sim::Tick restart_tick = 0;
	sim::Tick restrict_until_tick = 0;
	uint32_t restrict_mask = restrict_bits::kAll;
	uint16_t players_needed = 0;
};
static_assert(std::is_trivially_copyable_v<MatchState>);

inline constexpr size_t kMaxPlayerRows = 64;
inline constexpr size_t kMaxPlayerNameBytes = 16;
inline constexpr uint32_t kPlayerListIntervalTicks = 15;

struct PlayerRow {
	uint8_t slot = 0;
	uint8_t team = 0;
	uint8_t kit = 0;
	bool bot = false;
	bool alive = false;
	uint8_t name_bytes = 0;
	uint16_t ping_ms = 0;
	uint16_t kills = 0;
	uint16_t deaths = 0;
	int32_t score = 0;
	std::array<char, kMaxPlayerNameBytes> name{};
	uint8_t squad = 0;
	bool leader = false;
};
static_assert(std::is_trivially_copyable_v<PlayerRow>);
struct PlayerList {
	sim::Tick server_tick = 0;
	bool full = false;
	std::vector<PlayerRow> rows;
	std::vector<uint8_t> removed;
};

inline constexpr uint8_t kSpawnChoiceBeacon = 0xFF;
inline constexpr size_t kMaxConquestPoints = 16;
inline constexpr uint8_t kSpawnChoiceFlag = 0x80;

constexpr bool spawn_choice_is_flag(uint8_t p_choice) {
	return p_choice >= kSpawnChoiceFlag && p_choice < kSpawnChoiceFlag + kMaxConquestPoints;
}

struct SpawnRequest {
	uint8_t kit = 0;
	uint8_t spawn_choice = 0;
};

struct SuicideRequest {};

struct LoadoutRequest {
	uint8_t kit = 0;
	std::array<uint32_t, kLoadoutItems> items{};
	std::array<uint32_t, kLoadoutAccessories> accessories{};
	uint32_t specialization = 0;
};

struct SoldierGear {
	uint8_t slot = 0;
	uint16_t def = sim::weapons::kNoWeapon;
	std::array<uint32_t, kLoadoutAccessories> accessories{};

	bool operator==(const SoldierGear &) const = default;
};

std::vector<uint8_t> encode_soldier_gear(const SoldierGear &p_message);
core::Result<SoldierGear> decode_soldier_gear(std::span<const uint8_t> p_datagram);

std::vector<uint8_t> encode_match_state(const MatchState &p_message);
core::Result<MatchState> decode_match_state(std::span<const uint8_t> p_datagram);

std::vector<uint8_t> encode_player_list(const PlayerList &p_message, size_t *r_clamped = nullptr);
core::Result<PlayerList> decode_player_list(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_spawn_request(const SpawnRequest &p_message);
core::Result<SpawnRequest> decode_spawn_request(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_suicide_request();
core::Result<SuicideRequest> decode_suicide_request(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_loadout_request(const LoadoutRequest &p_message);
core::Result<LoadoutRequest> decode_loadout_request(std::span<const uint8_t> p_datagram);

bool set_player_name(PlayerRow &r_row, std::string_view p_name);
std::string_view player_name(const PlayerRow &p_row);

namespace mismatch_bits {
inline constexpr uint8_t kSource = 1u << 0;
inline constexpr uint8_t kCollision = 1u << 1;
inline constexpr uint8_t kMotor = 1u << 2;
inline constexpr uint8_t kWeapon = 1u << 3;
inline constexpr uint8_t kKit = 1u << 4;
inline constexpr uint8_t kLogic = 1u << 5;
inline constexpr uint8_t kRules = 1u << 6;
inline constexpr uint8_t kAll = (1u << 7) - 1;
}

struct Mismatch {
	uint8_t components = 0;
};

struct RoundOverInfo {
	uint8_t winner = 0;
	NextLevel next;
	uint16_t intermission_s = 0;
};

enum class PrepareState : uint8_t { None = 0, Preparing = 1, Ready = 2, Mismatch = 3, MissingXpack = 4 };

struct Prepare {
	uint32_t round_id = 0;
	std::optional<core::Sha256Digest> next_source_digest;
	PrepareState state = PrepareState::None;
	uint16_t permille = 0;
};

struct LevelChange {
	std::string level;
	std::string mode;
	uint32_t round_id = 0;
	uint16_t load_deadline_s = 0;
};

inline constexpr size_t kMaxLogicEventsPerMessage = 1024;
struct LogicEvents {
	sim::Tick server_tick = 0;
	std::vector<sim::logic::LogicNetworkedEvent> events;
};

struct FullSync {
	sim::logic::LogicGhost ghost;
};

struct LogicDelta {
	sim::Tick tick = 0;
	std::vector<sim::logic::LogicGhost::BoolDelta> rows;
};

inline constexpr uint8_t kMaxSquads = 32;

enum class SquadOp : uint8_t { Join = 0, Create = 1, Leave = 2, Kick = 3, SwitchTeam = 4 };

struct SquadRequest {
	SquadOp op = SquadOp::Join;
	uint8_t squad = 0;
	uint8_t target = 0;
};

enum class SquadOrderKind : uint8_t { None = 0, Move = 1, Attack = 2, Defend = 3 };
inline constexpr uint16_t kNoSquadArea = 0xFFFF;

struct SquadOrder {
	uint8_t team = 1;
	uint8_t squad = 1;
	SquadOrderKind kind = SquadOrderKind::None;
	uint16_t area = kNoSquadArea;
	sim::Vec3 position{};
};

std::vector<uint8_t> encode_mismatch(const Mismatch &p_message);
core::Result<Mismatch> decode_mismatch(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_round_over_info(const RoundOverInfo &p_message);
core::Result<RoundOverInfo> decode_round_over_info(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_prepare(const Prepare &p_message);
core::Result<Prepare> decode_prepare(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_level_change(const LevelChange &p_message);
core::Result<LevelChange> decode_level_change(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_logic_events(const LogicEvents &p_message, size_t *r_dropped = nullptr);
core::Result<LogicEvents> decode_logic_events(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_full_sync(const FullSync &p_message);
core::Result<FullSync> decode_full_sync(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_logic_delta(const LogicDelta &p_message, size_t *r_dropped = nullptr);
core::Result<LogicDelta> decode_logic_delta(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_squad_request(const SquadRequest &p_message);
core::Result<SquadRequest> decode_squad_request(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_squad_order(const SquadOrder &p_message);
core::Result<SquadOrder> decode_squad_order(std::span<const uint8_t> p_datagram);

inline constexpr size_t kMaxDeployablesPerMessage = 128;

struct DeployableWire {
	uint16_t id = 0;
	uint16_t def = 0;
	uint8_t owner = 0;
	uint8_t team = 0;
	sim::Vec3 position{};

	bool operator==(const DeployableWire &) const = default;
};

struct Deployables {
	sim::Tick server_tick = 0;
	std::vector<DeployableWire> added;
	std::vector<uint16_t> removed;
};

std::vector<uint8_t> encode_deployables(const Deployables &p_message);
core::Result<Deployables> decode_deployables(std::span<const uint8_t> p_datagram);

inline constexpr uint8_t kNoOrderTarget = 0xFF;

struct SpotRequest {
	uint8_t type = uint8_t(sim::spotting::SpotType::Active);
	std::vector<uint8_t> targets;
	std::vector<uint16_t> vehicles;
};

struct OrderRequest {
	sim::commo::OrderType order = sim::commo::OrderType::None;
	uint8_t target = kNoOrderTarget;
};

// SOURCE: notes R13-SO-a A5 (the squad order is one focus-point message naming the marker; the server reads the issuer
// from the sending player).
struct FocusPointRequest {
	uint16_t marker = 0;
};

struct SpotRow {
	uint8_t slot = 0;
	sim::spotting::SpotState state = sim::spotting::SpotState::None;
	uint8_t spotter = sim::spotting::kNoSpotter;
	bool low_ammo = false;
	bool low_health = false;

	bool operator==(const SpotRow &) const = default;
};

struct VehicleSpotRow {
	uint16_t vehicle = 0;
	sim::spotting::SpotState state = sim::spotting::SpotState::None;
	uint8_t spotter = sim::spotting::kNoSpotter;

	bool operator==(const VehicleSpotRow &) const = default;
};
inline constexpr size_t kMaxVehicleSpotRows = 1024;

struct SpotStates {
	sim::Tick server_tick = 0;
	bool full = false;
	std::vector<SpotRow> rows;
	std::vector<VehicleSpotRow> vehicles;
};

struct OrderNotice {
	sim::commo::OrderType order = sim::commo::OrderType::None;
	uint8_t issuer = 0;
};

std::vector<uint8_t> encode_spot_request(const SpotRequest &p_message);
core::Result<SpotRequest> decode_spot_request(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_order_request(const OrderRequest &p_message);
core::Result<OrderRequest> decode_order_request(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_focus_point_request(const FocusPointRequest &p_message);
core::Result<FocusPointRequest> decode_focus_point_request(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_spot_states(const SpotStates &p_message);
core::Result<SpotStates> decode_spot_states(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_order_notice(const OrderNotice &p_message);
core::Result<OrderNotice> decode_order_notice(std::span<const uint8_t> p_datagram);

inline constexpr uint16_t kConquestProgressScale = 100;
inline constexpr uint16_t kConquestProgressMax = 100 * kConquestProgressScale;

struct ConquestPointWire {
	uint8_t team = 0;
	uint8_t attacker = 0;
	uint16_t progress = 0;
	int16_t rate = 0;
	bool controlled = false;
	bool under_attack = false;

	bool operator==(const ConquestPointWire &) const = default;
};

struct ConquestState {
	sim::Tick server_tick = 0;
	std::array<uint16_t, kMaxTeam> tickets{};
	std::array<uint16_t, kMaxTeam> initial_tickets{};
	std::array<bool, kMaxTeam> bleeding{};
	uint8_t point_count = 0;
	std::array<ConquestPointWire, kMaxConquestPoints> points{};
	sim::Tick return_by_tick = 0;
	std::array<uint64_t, kMaxSlots / 64> struck{};

	bool operator==(const ConquestState &) const = default;
	bool is_struck(uint8_t p_slot) const {
		return p_slot < kMaxSlots && ((struck[p_slot / 64] >> (p_slot % 64)) & 1u) != 0;
	}
	void strike(uint8_t p_slot) {
		if (p_slot < kMaxSlots) {
			struck[p_slot / 64] |= uint64_t(1) << (p_slot % 64);
		}
	}
};
static_assert(std::is_trivially_copyable_v<ConquestState>);

enum class SpawnAnswerKind : uint8_t { NoSpawnPoint = 0, FlagClosed = 1, NotSquadLeader = 2 };
inline constexpr uint8_t kSpawnAnswerKinds = 3;

struct SpawnAnswer {
	SpawnAnswerKind kind = SpawnAnswerKind::NoSpawnPoint;
	uint8_t spawn_choice = 0;
};

std::vector<uint8_t> encode_conquest_state(const ConquestState &p_message);
core::Result<ConquestState> decode_conquest_state(std::span<const uint8_t> p_datagram);
std::vector<uint8_t> encode_spawn_answer(const SpawnAnswer &p_message);
core::Result<SpawnAnswer> decode_spawn_answer(std::span<const uint8_t> p_datagram);

inline constexpr size_t kMaxVehicleSeats = 8;
inline constexpr uint8_t kNoVehicleOccupant = 0xFF;
inline constexpr size_t kMaxVehiclesPerDatagram = 6;
inline constexpr size_t kMaxVehicleTurrets = 16;
inline constexpr uint16_t kVehicleHealthFull = 1000;
inline constexpr uint8_t kVehicleConditions = 3;

struct VehicleWire {
	uint16_t spawner = 0;
	uint8_t generation = 0;
	uint8_t team = 0;
	uint8_t seat_count = 0;
	std::array<uint8_t, kMaxVehicleSeats> occupants = [] {
		std::array<uint8_t, kMaxVehicleSeats> a{};
		a.fill(kNoVehicleOccupant);
		return a;
	}();
	sim::VehicleState state;
	uint8_t turret_count = 0;
	std::array<float, kMaxVehicleTurrets> turret_angles{};
	uint16_t health = kVehicleHealthFull;
	uint8_t condition = 0;
	bool burning = false;
	bool exploded = false;
	uint8_t lock_warning = 0;

	bool operator==(const VehicleWire &) const = default;
};

struct VehicleStates {
	sim::Tick server_tick = 0;
	std::vector<VehicleWire> vehicles;
};

std::vector<uint8_t> encode_vehicle_states(const VehicleStates &p_message);
core::Result<VehicleStates> decode_vehicle_states(std::span<const uint8_t> p_datagram);
size_t vehicle_states_bits(const VehicleStates &p_message);

inline constexpr size_t kMaxTreeBreaksPerMessage = 20;
inline constexpr size_t kMaxTreePartsPerMessage = 16;

// SOURCE: notes R18-VG-treerem H3 and its checker: BF3's tree record dirty bits select the five replicated
// sections (breaks 1, splits 2, poses 4, rip 8, uproot 16); openBF3's TreeStates carries each section's records.
enum class TreeBreakKind : uint8_t { Break = 0, Rip = 1, Split = 2, Uproot = 3 };

struct TreeBreakWire {
	uint32_t object = 0;
	uint8_t node = 0;
	TreeBreakKind kind = TreeBreakKind::Break;
	sim::Vec3 point{};
	sim::Vec3 impulse{};
	uint8_t joint = 0;
	bool collision = false;

	bool operator==(const TreeBreakWire &) const = default;
};

struct TreePartWire {
	uint32_t object = 0;
	uint8_t node = 0;
	bool settled = false;
	sim::Vec3 position{};
	std::array<float, 4> rotation{ 0.0f, 0.0f, 0.0f, 1.0f };

	bool operator==(const TreePartWire &) const = default;
};

struct TreeStates {
	sim::Tick server_tick = 0;
	uint32_t epoch = 0;
	bool initial = false;
	uint32_t first_break = 0;
	std::vector<TreeBreakWire> breaks;
	std::vector<TreePartWire> parts;
};

std::vector<uint8_t> encode_tree_states(const TreeStates &p_message);
core::Result<TreeStates> decode_tree_states(std::span<const uint8_t> p_datagram);
}
