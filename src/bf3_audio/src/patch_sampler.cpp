#include "patch_state.h"

#include <algorithm>
#include <cmath>

#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__)
#include <emmintrin.h>
#define OPENBF3_SLOT_SSE2 1
#else
#define OPENBF3_SLOT_SSE2 0
#endif

namespace bf3::audio {

using namespace detail;
using ca::SoundNode;

namespace {

// STAND-IN: 4-point Catmull-Rom resampling stands in for the voice player's interpolation, which no note gives.
// Settle: a note on the player's resampler.
float catmull_rom(float p0, float p1, float p2, float p3, float t) {
	return p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}

bool resample_buffered(SlotPlay &r_play, uint32_t p_count, double p_ratio, float *r_left, float *r_right, uint32_t &r_i, uint32_t p_limit) {
	double frac = r_play.frac;
	uint32_t pos = r_play.input_pos, out = r_play.frames_out, i = r_i;
	const float *in = r_play.input.data();
	const bool mono = r_play.channels == 1;
	bool slow = false;
#if OPENBF3_SLOT_SSE2
	__m128 h0 = _mm_setr_ps(r_play.history[0][0], r_play.history[0][1], 0.0f, 0.0f);
	__m128 h1 = _mm_setr_ps(r_play.history[1][0], r_play.history[1][1], 0.0f, 0.0f);
	__m128 h2 = _mm_setr_ps(r_play.history[2][0], r_play.history[2][1], 0.0f, 0.0f);
	__m128 h3 = _mm_setr_ps(r_play.history[3][0], r_play.history[3][1], 0.0f, 0.0f);
	const __m128 k05 = _mm_set1_ps(0.5f), k2 = _mm_set1_ps(2.0f), k3 = _mm_set1_ps(3.0f), k4 = _mm_set1_ps(4.0f), k5 = _mm_set1_ps(5.0f);
	for (; i < p_limit; ++i) {

		const __m128 t = _mm_set1_ps(float(frac));
		const __m128 inner = _mm_mul_ps(t, _mm_sub_ps(_mm_add_ps(_mm_mul_ps(k3, _mm_sub_ps(h1, h2)), h3), h0));
		const __m128 mid = _mm_mul_ps(t, _mm_add_ps(_mm_sub_ps(_mm_add_ps(_mm_sub_ps(_mm_mul_ps(k2, h0), _mm_mul_ps(k5, h1)), _mm_mul_ps(k4, h2)), h3), inner));
		const __m128 y = _mm_add_ps(h1, _mm_mul_ps(_mm_mul_ps(k05, t), _mm_add_ps(_mm_sub_ps(h2, h0), mid)));
		r_left[i] += _mm_cvtss_f32(y);
		r_right[i] += _mm_cvtss_f32(_mm_shuffle_ps(y, y, _MM_SHUFFLE(1, 1, 1, 1)));
		++out;
		frac += p_ratio;
		while (frac >= 1.0) {
			if (pos >= p_count) {
				slow = true;
				break;
			}
			frac -= 1.0;
			h0 = h1;
			h1 = h2;
			h2 = h3;
			h3 = mono ? _mm_set1_ps(in[pos]) : _mm_castpd_ps(_mm_load_sd(reinterpret_cast<const double *>(in + size_t(pos) * 2)));
			++pos;
		}
		if (slow) {
			break;
		}
	}
	float lanes[4][4];
	_mm_storeu_ps(lanes[0], h0);
	_mm_storeu_ps(lanes[1], h1);
	_mm_storeu_ps(lanes[2], h2);
	_mm_storeu_ps(lanes[3], h3);
	for (int k = 0; k < 4; ++k) {
		r_play.history[k][0] = lanes[k][0];
		r_play.history[k][1] = lanes[k][1];
	}
#else
	float h0l = r_play.history[0][0], h0r = r_play.history[0][1], h1l = r_play.history[1][0], h1r = r_play.history[1][1];
	float h2l = r_play.history[2][0], h2r = r_play.history[2][1], h3l = r_play.history[3][0], h3r = r_play.history[3][1];
	for (; i < p_limit; ++i) {
		const float t = float(frac);
		r_left[i] += catmull_rom(h0l, h1l, h2l, h3l, t);
		r_right[i] += catmull_rom(h0r, h1r, h2r, h3r, t);
		++out;
		frac += p_ratio;
		while (frac >= 1.0) {
			if (pos >= p_count) {
				slow = true;
				break;
			}
			frac -= 1.0;
			const float *x = in + size_t(pos) * (mono ? 1u : 2u);
			++pos;
			h0l = h1l;
			h0r = h1r;
			h1l = h2l;
			h1r = h2r;
			h2l = h3l;
			h2r = h3r;
			h3l = x[0];
			h3r = mono ? x[0] : x[1];
		}
		if (slow) {
			break;
		}
	}
	r_play.history[0][0] = h0l;
	r_play.history[0][1] = h0r;
	r_play.history[1][0] = h1l;
	r_play.history[1][1] = h1r;
	r_play.history[2][0] = h2l;
	r_play.history[2][1] = h2r;
	r_play.history[3][0] = h3l;
	r_play.history[3][1] = h3r;
#endif
	r_play.frac = frac;
	r_play.input_pos = pos;
	r_play.frames_out = out;
	r_i = i;
	return slow;
}

bool take_input_frame(SlotPlay &r_play, float &r_left, float &r_right) {
	if (r_play.input_pos >= r_play.input_count) {
		return false;
	}
	const float *x = r_play.input.data() + size_t(r_play.input_pos) * r_play.channels;
	++r_play.input_pos;
	if (r_play.channels == 1) {
		r_left = r_right = x[0];
	} else {
		r_left = x[0];
		r_right = x[1];
		// STAND-IN: channels past the second fold into left and right at half gain. Settle: a note on multichannel waves.
		for (uint32_t c = 2; c < r_play.channels; ++c) {
			(c & 1 ? r_right : r_left) += 0.5f * x[c];
		}
	}
	return true;
}

// STAND-IN: a segment that nothing follows fades into its last sample over step_crossfade_ms; no data field says how a
// segment ends and the footstep waves end on non-zero samples. Settle: a note on how the voice player ends a segment.
void fade_into_segment_end(SlotPlay &r_play, uint32_t p_got, uint32_t p_fade) {
	const uint32_t total = r_play.decoder.header().total_frames;
	const uint32_t end = r_play.decoder.position();
	if (p_fade == 0 || p_got == 0 || end < p_got || end > total) {
		return;
	}
	const uint32_t first = end - p_got;
	const uint32_t from = total > p_fade ? std::max(first, total - p_fade) : first;
	for (uint32_t k = from; k < end; ++k) {
		const float g = float(total - 1 - k) / float(p_fade);
		float *x = r_play.input.data() + size_t(k - first) * r_play.channels;
		for (uint32_t c = 0; c < r_play.channels; ++c) {
			x[c] *= g;
		}
	}
}

uint32_t segment_end_fade_frames(const AudioTuning &p_tuning, uint32_t p_rate) {
	const double frames = double(p_tuning.step_crossfade_ms) * 0.001 * double(p_rate);
	return std::isfinite(frames) && frames >= 1.0 ? uint32_t(std::lround(frames)) : 0u;
}

void push_history(SlotPlay &r_play, float p_left, float p_right) {
	for (int k = 0; k < 3; ++k) {
		r_play.history[k][0] = r_play.history[k + 1][0];
		r_play.history[k][1] = r_play.history[k + 1][1];
	}
	r_play.history[3][0] = p_left;
	r_play.history[3][1] = p_right;
}

float history_at(const SlotPlay &p_play, int p_channel, float p_t) {
	return catmull_rom(p_play.history[0][p_channel], p_play.history[1][p_channel], p_play.history[2][p_channel],
			p_play.history[3][p_channel], p_t);
}

void render_outgoing(SlotState &r_slot, double p_ratio, float *r_left, float *r_right, uint32_t p_from,
		uint32_t p_frames, uint32_t p_end_fade, uint64_t &r_decode_errors) {
	SlotPlay &o = r_slot.outgoing;
	for (uint32_t i = p_from; i < p_frames && o.active; ++i) {
		r_slot.outgoing_gain += r_slot.outgoing_step;
		if (r_slot.outgoing_gain <= 0.0f) {
			o.active = false;
			break;
		}
		const float t = float(o.frac);
		r_left[i] += history_at(o, 0, t) * r_slot.outgoing_gain;
		r_right[i] += history_at(o, 1, t) * r_slot.outgoing_gain;
		o.frac += p_ratio;
		while (o.frac >= 1.0) {
			o.frac -= 1.0;
			float l = 0.0f, r = 0.0f;
			while (!o.source_done && !take_input_frame(o, l, r)) {
				core::Result<uint32_t> got = o.decoder.read(o.input.data(), kSlotInputFrames);
				if (!got) {
					++r_decode_errors;
				}
				if (!got || *got == 0) {
					o.source_done = true;
					break;
				}
				o.input_count = *got;
				o.input_pos = 0;
				fade_into_segment_end(o, *got, p_end_fade);
			}
			push_history(o, l, r);
		}
	}
}

struct NextSegment {
	bool play = false;
	uint16_t segment = 0;
	SamplerTraceKind kind = SamplerTraceKind::Advance;
};

NextSegment tail_or_end(const SamplerState &s) {
	if (s.last_loop >= 0 && s.last_loop + 1 < int32_t(s.segments)) {
		return { true, uint16_t(s.last_loop + 1), SamplerTraceKind::Tail };
	}
	return {};
}

}

void PatchInstance::State::trace_entry(uint64_t p_frame, const SamplerState &p_sampler, uint8_t p_slot,
		uint16_t p_segment, SamplerTraceKind p_kind, float p_pitch, uint64_t p_prev_end) {
	if (trace == nullptr) {
		return;
	}
	if (trace->count >= trace->entries.size()) {
		++trace->dropped;
		return;
	}
	SamplerTraceEntry &e = trace->entries[trace->count++];
	e.frame = p_frame;
	e.node = p_sampler.node;
	e.slot = uint8_t(p_sampler.trace_slot + p_slot);
	e.segment = p_segment;
	e.kind = p_kind;
	e.pitch = p_pitch;
	e.prev_end = p_prev_end;
	e.wave = p_sampler.wave;
	e.variation = p_sampler.variation;
}

bool PatchInstance::State::sampler_busy(const SamplerState &p_sampler) const {
	for (uint32_t k = 0; k < p_sampler.slots_count; ++k) {
		const SlotState &slot = slots[p_sampler.slots_begin + k];
		if (slot.play.active || slot.pending.armed) {
			return true;
		}
	}
	return false;
}

namespace {

// SOURCE: notes Q12 1 to 3 and R5-AU2 A4 to A6 (head, loop window F..L, tail; LtForward loops until released).
// STAND-IN: heads, LtNone segments and LtRelease tails play in order, where Q12 and R5-AU2 draw one head and one tail
// uniformly. Settle: follow Q12 and R5-AU2.
NextSegment next_segment(const SamplerState &s, uint32_t p_slot, uint16_t p_segment) {
	const int32_t seg = p_segment, fl = s.first_loop, ll = s.last_loop, count = s.segments;
	if (s.cut) {
		return {};
	}
	if (s.loop == ca::SamplerLoop::None || fl < 0) {
		if (s.released && s.loop == ca::SamplerLoop::None) {
			return {};
		}
		if (seg + 1 < count) {
			return { true, uint16_t(seg + 1), SamplerTraceKind::Advance };
		}
		return {};
	}
	if (seg > ll) {
		if (seg + 1 < count) {
			return { true, uint16_t(seg + 1), SamplerTraceKind::Tail };
		}
		return {};
	}
	if (s.stepped) {

		if (s.released && p_slot == s.last_slot) {
			return tail_or_end(s);
		}
		return {};
	}
	if (s.released) {
		if (s.loop == ca::SamplerLoop::Forward && seg < ll) {
			return { true, uint16_t(seg + 1), SamplerTraceKind::Advance };
		}
		return tail_or_end(s);
	}
	if (seg < fl) {
		return { true, uint16_t(seg + 1), SamplerTraceKind::Advance };
	}
	return { true, kNoSegment, SamplerTraceKind::Advance };
}

// SOURCE: notes Q12 2 (round robin through F..L, or with ShuffleSegments a uniform pick in F..L).
// STAND-IN: the shuffle never repeats the last segment, where Q12 allows repeats. Settle: follow Q12.
uint16_t pick_loop_segment(PatchInstance::State &st, SamplerState &s) {
	const int32_t fl = s.first_loop, ll = s.last_loop;
	const int32_t size = ll - fl + 1;
	const int32_t last = s.last_segment;
	if (size <= 1) {
		return uint16_t(fl);
	}
	const bool in_loop = last >= fl && last <= ll;
	if (s.shuffle) {
		if (!in_loop) {
			return uint16_t(fl + int32_t(uniform01(st.seed, s.node | 0x80000000u, s.draws++) * double(size)) % size);
		}
		int32_t r = int32_t(uniform01(st.seed, s.node | 0x80000000u, s.draws++) * double(size - 1)) % (size - 1);
		if (fl + r >= last) {
			++r;
		}
		return uint16_t(fl + r);
	}
	if (!in_loop || last >= ll) {
		return uint16_t(fl);
	}
	return uint16_t(last + 1);
}

}

// STAND-IN: a cut fades the playing slots out over release_fade_ms, where notes R5-AU2 A3 and A6 stop the voice with no
// sampler ramp and leave the player's de-click open. Settle: a note on whether the player de-clicks a stop.
void PatchInstance::State::cut_slots(SamplerState &r_sampler) {
	const float frames = std::max(1.0f, tuning.release_fade_ms * 0.001f * float(mix_rate));
	for (uint32_t k = 0; k < r_sampler.slots_count; ++k) {
		SlotState &slot = slots[r_sampler.slots_begin + k];
		slot.pending.armed = false;
		if (slot.play.active) {
			slot.fade_step = -1.0f / frames;
			slot.fade_kill = true;
		}
	}
}

void PatchInstance::State::sampler_events(uint32_t p_node_index, const SoundNode &n, uint64_t p_frame) {
	SamplerState &s = samplers[nodes[p_node_index].index];
	// SOURCE: notes R5-AU1 Rule 1 (pitch = BasePitch x the patch master pitch x the Pitch port) and R13-SS-states
	// Rule 4c (the mix group's effective Pitch multiplies the master pitch).
	// STAND-IN: no doppler factor (notes R-D5 doppler). Settle: apply R-D5's smoothed doppler pitch.
	const float pitch = s.pitch = [&] {
		const double v =
				double(flt(n, cp::SmpBasePitch)) * read(port(n, cp::SmpPitch)) * program->master_pitch * group_pitch;
		return std::isfinite(v) && v > 0.0 ? float(std::clamp(v, 1.0 / 64.0, 64.0)) : 1.0f;
	}();
	const ca::SoundPort &amplitude = port(n, cp::SmpAmplitude);
	// SOURCE: notes R5-AU1 Rule 1 and R5-AU2 A7 (gain = Amplitude x its UnconnectedValue when the port is connected).
	const float amp = read(amplitude) * (amplitude.connected() ? amplitude.constant : 1.0f);
	s.amplitude = std::isfinite(amp) ? std::clamp(amp, 0.0f, 16.0f) : 0.0f;
	const bool trigger = rose(port(n, cp::SmpTrigger));
	const bool step = rose(port(n, cp::SmpStep));
	const bool release = on(read(port(n, cp::SmpRelease)));
	const auto delay_frames = [&](float p_seconds) { return uint64_t(std::llround(double(p_seconds) * double(mix_rate))); };

	const bool held_trigger = trigger && s.trigger_was_on;
	s.trigger_was_on = on(read(port(n, cp::SmpTrigger)));
	if (trigger && s.slots_count > 0) {
		graph_entry(p_frame, s.node, GraphTraceKind::Trigger);
		++stats.sampler_triggers;
		stats.held_triggers += held_trigger ? 1u : 0u;
		uint32_t wave_index = UINT32_MAX;
		const ca::SoundPort &external = port(n, cp::SmpExternalWave);
		if (external.connected()) {
			const double h = std::floor(double(read(external)) + 0.5);
			if (h >= 1.0 && h <= double(program->waves.size())) {
				wave_index = uint32_t(h) - 1;
			}
		} else if (n.waves_count > 0 && program->wave_refs[n.waves_begin] != ca::kNoRegister) {
			wave_index = program->wave_refs[n.waves_begin];
		}
		const ca::WaveId id = wave_index == UINT32_MAX ? ca::kNoWave : wave_ids[wave_index];
		const std::pair<uint32_t, uint32_t> range = wave_index == UINT32_MAX ? std::pair<uint32_t, uint32_t>{ 0, 0 } : wave_variations[wave_index];
		if (id == ca::kNoWave || range.second == 0) {
			++stats.starved_slots;
		} else {
			const ca::SoundWaveInfo &wave = bank->waves()[id];
			const ca::SoundPort &variation_port = port(n, cp::SmpVariation);
			uint32_t v = 0;
			// STAND-IN: an unconnected Variation is a uniform draw per trigger, where notes R5-AU1 step a per-wave cursor
			// through a shuffled order shared by every user of the wave. Settle: build that cursor.
			if (variation_port.connected()) {
				const float f = std::floor(read(variation_port));
				v = f <= 0.0f ? 0u : std::min(uint32_t(f), range.second - 1);
			} else if (range.second > 1) {
				v = std::min(range.second - 1, uint32_t(uniform01(seed, s.node, s.draws++) * double(range.second)));
			}
			const ca::WaveVariation &var = wave.variations[range.first + v];
			s.wave = id;
			s.variation = range.first + v;
			s.segments = uint16_t(std::min<size_t>(var.segments.size(), 0xfffe));
			s.first_loop = var.first_loop_segment;
			s.last_loop = var.last_loop_segment;
			if (s.first_loop < 0 || s.last_loop < s.first_loop || s.last_loop >= int32_t(s.segments)) {
				s.first_loop = s.last_loop = -1;
			}
			s.delay_seconds = std::clamp(read(port(n, cp::SmpDelay)), 0.0f, 10.0f);
			s.stepped = s.step_connected && on(read(port(n, cp::SmpEnableStep)));
			s.released = false;
			s.cut = false;
			s.position_base = 0;
			// SOURCE: notes R5-AU2 A3 (a Trigger while busy cuts every voice and starts afresh on the first slot, Delay later).
			// STAND-IN: the new start does not wait for the cut voices to report idle. Settle: follow R5-AU2 A3.
			cut_slots(s);
			if (s.segments > 0) {
				const uint32_t slot = 0;
				PendingStart &pend = slots[s.slots_begin + slot].pending;
				pend.armed = true;
				pend.frame = p_frame + delay_frames(s.delay_seconds);
				pend.segment = 0;
				pend.kind = SamplerTraceKind::Trigger;
				pend.offset_seconds = std::clamp(read(port(n, cp::SmpOffset)), 0.0f, 3600.0f);
				s.last_slot = uint8_t(slot);
				s.last_segment = 0;
				s.active = true;
			}
		}
	}
	// STAND-IN: a Step queues the next loop segment on the other slot, so steps overlap; notes Q12 2 only say Step forces
	// an advance and leave its timing rule partly read. Settle: a note on the Step rule.
	if (step && s.active && s.stepped && !s.released && s.first_loop >= 0) {
		const uint16_t seg = pick_loop_segment(*this, s);
		const uint32_t slot = (s.last_slot + 1) % s.slots_count;
		PendingStart &pend = slots[s.slots_begin + slot].pending;
		pend.armed = true;
		pend.frame = p_frame + delay_frames(s.delay_seconds);
		pend.segment = seg;
		pend.kind = SamplerTraceKind::Step;
		pend.offset_seconds = 0.0f;
		s.last_slot = uint8_t(slot);
		s.last_segment = seg;
	}
	if (release && s.active && !s.released) {
		s.released = true;
		graph_entry(p_frame, s.node, GraphTraceKind::Release);
		// SOURCE: notes R5-AU2 A6 (LtNone and LtForward cut with no tail; LtInstantRelease cuts and starts one uniform
		// tail at once on the second slot; LtRelease queues a tail after the current segment).
		// INFERRED: a Release in the same evaluation as the Trigger lets that start play out (R5-AU2 leaves it open).
		// Settle: a note on Trigger and Release in one update.
		const bool cut_on_release = s.loop == ca::SamplerLoop::None || s.loop == ca::SamplerLoop::Forward;
		if (s.loop == ca::SamplerLoop::InstantRelease || (cut_on_release && !trigger)) {
			s.cut = true;
			cut_slots(s);
			const int32_t tails = s.loop == ca::SamplerLoop::InstantRelease && s.last_loop >= 0
					? int32_t(s.segments) - (s.last_loop + 1)
					: 0;
			if (s.slots_count >= 2 && tails > 0) {
				const int32_t pick =
						std::min(tails - 1, int32_t(uniform01(seed, s.node | 0x40000000u, s.draws++) * double(tails)));
				PendingStart &pend = slots[s.slots_begin + 1].pending;
				pend.armed = true;
				pend.frame = p_frame;
				pend.segment = uint16_t(s.last_loop + 1 + pick);
				pend.kind = SamplerTraceKind::Tail;
				pend.offset_seconds = 0.0f;
				s.last_slot = 1;
				s.last_segment = pend.segment;
			}
			if (!sampler_busy(s)) {
				s.active = false;
				s.finished_pulse = true;
			}
		} else if (!sampler_busy(s)) {
			const NextSegment tail = s.loop == ca::SamplerLoop::None ? NextSegment{} : tail_or_end(s);
			if (tail.play) {
				PendingStart &pend = slots[s.slots_begin + s.last_slot].pending;
				pend.armed = true;
				pend.frame = p_frame + delay_frames(s.delay_seconds);
				pend.segment = tail.segment;
				pend.kind = SamplerTraceKind::Tail;
				pend.offset_seconds = 0.0f;
				s.last_segment = tail.segment;
			} else {
				s.active = false;
				s.finished_pulse = true;
			}
		}
	}
	// STAND-IN: Finished pulses for one evaluation, where notes R5-AU2 A9 hold it at 1 while the sampler is inactive.
	// Settle: follow R5-AU2 A9.
	write(port(n, cp::SmpFinished), s.finished_pulse ? 1.0f : 0.0f);
	s.finished_pulse = false;
	// STAND-IN: Buffered always reads 1, as every wave is resident before it plays. Settle: a note on Buffered.
	write(port(n, cp::SmpBuffered), 1.0f);
	const SlotState &latest = slots[s.slots_begin + std::min<uint32_t>(s.last_slot, s.slots_count ? s.slots_count - 1 : 0)];
	// SOURCE: notes R13-SS-drone Rule 3 and its Checker (Position is the length of the loop passes completed since the
	// trigger plus the play position in the current one; a new trigger zeroes it).
	// INFERRED: Position is in seconds. Settle: notes R13-SS-drone Checker (the unit of Position: unconfirmed).
	write(port(n, cp::SmpPosition),
			s.slots_count && latest.play.active
					? float(double(s.position_base + latest.play.frames_out) / double(mix_rate))
					: 0.0f);
	(void)pitch;
}

namespace {

bool open_segment(const PatchInstance::State &st, const SamplerState &s, SlotPlay &r_play, uint16_t p_segment) {
	const ca::SoundWaveInfo &wave = st.bank->waves()[s.wave];
	const ca::WaveVariation &var = wave.variations[s.variation];
	if (p_segment >= var.segments.size()) {
		return false;
	}
	const std::span<const uint8_t> chunk = st.bank->chunk(s.wave, var.chunk_index);
	if (chunk.empty()) {
		return false;
	}
	if (!r_play.decoder.open(chunk, var.segments[p_segment].samples_offset)) {
		return false;
	}
	r_play.wave = s.wave;
	r_play.variation = s.variation;
	r_play.segment = p_segment;
	r_play.channels = r_play.decoder.header().channels;
	r_play.rate = r_play.decoder.header().sample_rate;
	r_play.input_count = r_play.input_pos = 0;
	r_play.source_done = false;
	r_play.flush = 0;
	r_play.frames_out = 0;
	return true;
}

}

void PatchInstance::State::render_slot(SamplerState &s, uint32_t p_slot, float *r_left, float *r_right, uint64_t p_first_frame, uint32_t p_frames) {
	SlotState &slot = slots[s.slots_begin + p_slot];
	SlotPlay &play = slot.play;

	const auto end_slot = [&](uint64_t p_frame) {
		play.active = false;
		trace_entry(p_frame, s, uint8_t(p_slot), play.segment, SamplerTraceKind::End, s.pitch, 0);
		if (!sampler_busy(s)) {
			s.active = false;
			s.finished_pulse = true;
		}
	};

	const auto pull = [&](uint64_t p_frame) {
		float l = 0.0f, r = 0.0f;
		for (;;) {
			if (play.source_done) {
				++play.flush;
				break;
			}
			if (take_input_frame(play, l, r)) {
				break;
			}
			core::Result<uint32_t> got = play.decoder.read(play.input.data(), kSlotInputFrames);
			if (!got) {
				++stats.decode_errors;
				play.source_done = true;
				continue;
			}
			if (*got > 0) {
				play.input_count = *got;
				play.input_pos = 0;
				const uint32_t fade = segment_end_fade_frames(tuning, play.rate);
				if (play.decoder.position() + fade > play.decoder.header().total_frames &&
						!next_segment(s, p_slot, play.segment).play) {
					fade_into_segment_end(play, *got, fade);
				}
				continue;
			}

			NextSegment next = next_segment(s, p_slot, play.segment);
			if (next.play && next.segment == kNoSegment) {
				next.segment = pick_loop_segment(*this, s);
			}
			if (next.play) {

				const double ratio_now = std::max(1e-9, double(play.rate) / double(mix_rate) * double(s.pitch));
				const uint64_t heard = p_frame + uint64_t(std::max(0.0, std::ceil((2.0 - play.frac) / ratio_now - 1e-9)));
				const uint32_t pass_frames = play.frames_out;
				if (open_segment(*this, s, play, next.segment)) {
					s.position_base += pass_frames;
					s.last_segment = next.segment;
					trace_entry(heard, s, uint8_t(p_slot), next.segment, next.kind, s.pitch, heard);
					continue;
				}
				++stats.decode_errors;
			}
			play.source_done = true;
		}
		push_history(play, l, r);
	};
	const auto render_pending_outgoing = [&] {
		if (slot.outgoing.active) {
			const uint32_t from = slot.outgoing_frame > p_first_frame
					? uint32_t(std::min<uint64_t>(slot.outgoing_frame - p_first_frame, p_frames))
					: 0u;
			render_outgoing(slot, double(slot.outgoing.rate) / double(mix_rate) * double(s.pitch), r_left, r_right,
					from, p_frames, segment_end_fade_frames(tuning, slot.outgoing.rate), stats.decode_errors);
		}
	};
	const auto start_pending = [&](uint64_t p_frame) {
		PendingStart pend = slot.pending;
		slot.pending.armed = false;
		const bool takeover = play.active;
		// STAND-IN: a slot taken over while it sounds fades its old play out over step_crossfade_ms as the new one fades
		// in; notes Q12 4 queue with no fade. Settle: a note on whether the player de-clicks a stop.
		if (takeover) {
			++stats.slot_takeovers;
			const float crossfade = tuning.step_crossfade_ms * 0.001f * float(mix_rate);
			render_pending_outgoing();
			const bool cut_outgoing = slot.outgoing.active;
			const SlotPlay &cut_play = crossfade >= 1.0f ? slot.outgoing : play;
			const float cut_gain = crossfade >= 1.0f ? slot.outgoing_gain : slot.fade;
			if ((crossfade < 1.0f || cut_outgoing) && slot.voice < voice_cut.size()) {
				const float t = float(cut_play.frac);
				const float cut = cut_gain *
						std::max(std::fabs(history_at(cut_play, 0, t)), std::fabs(history_at(cut_play, 1, t)));
				voice_cut[slot.voice] = std::max(voice_cut[slot.voice], cut);
			}
			if (crossfade >= 1.0f) {
				slot.outgoing = play;
				slot.outgoing_gain = slot.fade;
				slot.outgoing_step = -1.0f / crossfade;
				slot.outgoing_frame = p_frame;
			}
		}
		play.active = false;
		if (!open_segment(*this, s, play, pend.segment)) {
			++stats.starved_slots;
			if (!sampler_busy(s)) {
				s.active = false;
				s.finished_pulse = true;
			}
			return;
		}
		if (pend.offset_seconds > 0.0f) {
			const uint64_t skip = uint64_t(double(pend.offset_seconds) * double(play.rate));
			if (skip >= play.decoder.header().total_frames || !play.decoder.skip_to(uint32_t(skip))) {
				play.source_done = true;
			}
		}
		play.active = true;
		play.frac = 0.0;
		for (auto &h : play.history) {
			h[0] = h[1] = 0.0f;
		}
		for (int i = 0; i < 3; ++i) {
			pull(p_frame);
		}
		if (takeover && tuning.step_crossfade_ms > 0.0f) {
			slot.fade = 0.0f;
			slot.fade_step = 1.0f / std::max(1.0f, tuning.step_crossfade_ms * 0.001f * float(mix_rate));
			slot.fade_kill = false;
		} else if (pend.fade_in_frames > 0) {
			slot.fade = 0.0f;
			slot.fade_step = 1.0f / float(pend.fade_in_frames);
			slot.fade_kill = false;
		} else {
			slot.fade = 1.0f;
			slot.fade_step = 0.0f;
			slot.fade_kill = false;
		}
		trace_entry(p_frame, s, uint8_t(p_slot), pend.segment, pend.kind, s.pitch, 0);
	};

	uint32_t i = 0;
	while (i < p_frames) {
		const uint64_t f = p_first_frame + i;
		if (slot.pending.armed && slot.pending.frame <= f) {
			start_pending(f);
			continue;
		}
		uint32_t limit = p_frames;
		if (slot.pending.armed && slot.pending.frame < p_first_frame + p_frames) {
			limit = uint32_t(slot.pending.frame - p_first_frame);
		}
		if (!play.active) {
			i = limit;
			continue;
		}
		const double ratio = double(play.rate) / double(mix_rate) * double(s.pitch);

		bool general = true;
		if (slot.fade_step == 0.0f && slot.fade == 1.0f && (play.channels == 1 || play.channels == 2)) {
			general = false;
			for (;;) {
				const uint32_t count = play.source_done ? 0u : play.input_count;
				const bool slow = resample_buffered(play, count, ratio, r_left, r_right, i, limit);
				if (!slow) {
					break;
				}
				while (play.frac >= 1.0 && play.active) {
					play.frac -= 1.0;
					pull(p_first_frame + i + 1);
					if (play.flush >= 3) {
						end_slot(p_first_frame + i + 1);
					}
				}
				++i;
				if (!play.active || i >= limit) {
					break;
				}
				if (play.channels != 1 && play.channels != 2) {
					general = true;
					break;
				}
			}
		}
		for (; general && i < limit; ++i) {
			const float t = float(play.frac);
			float l = catmull_rom(play.history[0][0], play.history[1][0], play.history[2][0], play.history[3][0], t);
			float r = catmull_rom(play.history[0][1], play.history[1][1], play.history[2][1], play.history[3][1], t);
			if (slot.fade_step != 0.0f || slot.fade != 1.0f) {
				l *= slot.fade;
				r *= slot.fade;
				slot.fade += slot.fade_step;
				if (slot.fade >= 1.0f) {
					slot.fade = 1.0f;
					slot.fade_step = 0.0f;
				} else if (slot.fade <= 0.0f) {
					slot.fade = 0.0f;
					slot.fade_step = 0.0f;
					if (slot.fade_kill) {
						slot.fade_kill = false;
						r_left[i] += l;
						r_right[i] += r;
						++i;
						end_slot(p_first_frame + i);
						break;
					}
				}
			}
			r_left[i] += l;
			r_right[i] += r;
			++play.frames_out;
			play.frac += ratio;
			while (play.frac >= 1.0 && play.active) {
				play.frac -= 1.0;
				pull(p_first_frame + i + 1);
				if (play.flush >= 3) {
					end_slot(p_first_frame + i + 1);
				}
			}
			if (!play.active) {
				++i;
				break;
			}
		}
	}
	render_pending_outgoing();
}

}
