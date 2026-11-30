#pragma once

#include "bf3/net/protocol.h"
#include "bf3/sim/nav_query.h"
#include "bf3/sim/sim_types.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::host {

class ServerView;

inline constexpr std::string_view kAiDebugToggleKey = "IDK_F11";
inline constexpr std::string_view kAiDebugFocusKey = "IDK_F12";
inline constexpr std::string_view kAiDebugNavKey = "IDK_End";
inline constexpr float kAiDebugLabelMetres = 60.0f;
inline constexpr double kAiDebugWindowSeconds = 10.0;
inline constexpr size_t kAiDebugPanelEvents = 20;
inline constexpr size_t kAiDebugEventRing = 4096;
// WHY: the drive rows' stay radius, so the seconds a hull stands with a goal read as the reviewers count them.
inline constexpr float kAiDebugStillMetres = 4.0f;

enum class AiDriveState : uint8_t { Off, Driving, Reversing, Released, Stuck, Parked, Changing };
std::string_view ai_drive_state_name(AiDriveState p_state);

struct AiDriveRecord {
	bool driver = false;
	bool has_goal = false;
	sim::Vec3 goal{};
	float arrive_m = 0.0f;
	float to_goal_m = 0.0f;
	uint8_t corner_count = 0;
	std::array<sim::Vec3, sim::kMaxNavCorners> corners{};
	uint8_t current = 0;
	bool has_target = false;
	sim::Vec3 target{};
	float throttle = 0.0f;
	float steer = 0.0f;
	int8_t mode = 0;
	bool requested = false;
	bool following = false;
	bool stuck = false;
	bool wants_move = false;
	uint32_t path_requests = 0;
	uint32_t path_failures = 0;
	AiDriveState state = AiDriveState::Off;
};

struct AiChangeRecord {
	bool evaluated = false;
	int target_vehicle = -1;
	uint8_t target_seat = 0;
	bool change = false;
	bool get_out = false;
	float best = 0.0f;
	float current = 0.0f;
	float get_out_score = 0.0f;
	float urgency = 0.0f;
	bool booked = false;
	int booked_vehicle = -1;
	uint8_t booked_seat = 0;
	std::string step;
};

struct AiDebugBot {
	uint8_t slot = 0;
	uint8_t team = 0;
	sim::Vec3 position{};
	float speed = 0.0f;
	int vehicle = -1;
	int seat = -1;
	std::string behaviour;
	float behaviour_score = 0.0f;
	AiChangeRecord change;
	AiDriveRecord drive;
};

struct AiDebugVehicle {
	uint16_t index = 0;
	std::string name;
	uint8_t hull_class = 0;
	uint8_t team = 0;
	sim::Vec3 position{};
	sim::Vec3 forward{ 0.0f, 0.0f, 1.0f };
	sim::Vec3 right{ 1.0f, 0.0f, 0.0f };
	float speed = 0.0f;
	uint8_t seats = 0;
	std::array<uint8_t, net::kMaxVehicleSeats> occupants{};
	int driver = -1;
	bool bot_driven = false;
	uint32_t alternations = 0;
	double still_with_goal_s = 0.0;
};

enum class AiDebugEventKind : uint8_t { Seat, GetOut, Stuck, PathRequest, PathFailed, Corner, Strategy };
std::string_view ai_debug_event_kind_name(AiDebugEventKind p_kind);

struct AiDebugEvent {
	uint64_t seq = 0;
	sim::Tick tick = 0;
	uint8_t slot = 0xFF;
	AiDebugEventKind kind = AiDebugEventKind::Seat;
	std::string text;
};

struct AiDebugSnapshot {
	uint64_t revision = 0;
	sim::Tick tick = 0;
	std::vector<AiDebugVehicle> vehicles;
	std::vector<AiDebugBot> bots;

	const AiDebugBot *bot(int p_slot) const;
	const AiDebugVehicle *vehicle(int p_index) const;
};

double ai_debug_seconds(sim::Tick p_tick);
std::string ai_debug_bot_label(const AiDebugBot &p_bot);
std::string ai_debug_vehicle_label(const AiDebugSnapshot &p_snapshot, const AiDebugVehicle &p_vehicle);
std::string ai_debug_event_line(const AiDebugEvent &p_event);

class AiDebugChannel {
public:
	void set_enabled(bool p_on) { enabled_.store(p_on, std::memory_order_release); }
	bool enabled() const { return enabled_.load(std::memory_order_acquire); }

	void record_bot(sim::Tick p_tick, AiDebugBot p_bot);
	void record_event(sim::Tick p_tick, uint8_t p_slot, AiDebugEventKind p_kind, std::string p_text);
	void publish(sim::Tick p_tick, const ServerView &p_view);

	bool copy_snapshot(AiDebugSnapshot &r_out) const;
	uint64_t copy_events(uint64_t p_after, std::vector<AiDebugEvent> &r_out) const;
	uint64_t published() const { return published_.load(std::memory_order_acquire); }

private:
	struct Hull {
		bool anchored = false;
		sim::Vec3 anchor{};
		uint32_t wanting_ticks = 0;
		int8_t mode = 0;
		std::deque<sim::Tick> flips;
	};

	void diff_events(sim::Tick p_tick, const AiDebugSnapshot &p_now);
	void push(sim::Tick p_tick, uint8_t p_slot, AiDebugEventKind p_kind, std::string p_text);

	std::atomic<bool> enabled_{ false };
	std::atomic<uint64_t> published_{ 0 };
	std::vector<AiDebugBot> building_;
	sim::Tick building_tick_ = 0;
	std::vector<AiDebugEvent> pending_;
	AiDebugSnapshot last_;
	std::vector<Hull> hulls_;
	uint64_t next_seq_ = 1;
	bool last_recorded_ = false;

	mutable std::mutex mutex_;
	AiDebugSnapshot shared_;
	std::deque<AiDebugEvent> ring_;
};

}
