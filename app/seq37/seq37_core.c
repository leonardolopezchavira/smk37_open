/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SEQ37 engine core: clock, pattern playback and note bookkeeping.
 *
 * The clock is a phase accumulator advanced by whole audio blocks, so the
 * audio interrupt needs no division: each block adds tempo * PPQN * frames
 * and every PERIOD (= sample rate * 60 s * 10, because tempo is in tenths of
 * a BPM) is one tick. At 96 PPQN and 300 BPM that is 480 ticks per second;
 * with 128-frame blocks several ticks can fall in one block and are all
 * processed in order. MIDI output therefore has block resolution (2.9 ms at
 * 44.1 kHz), which is below USB/BLE MIDI transport jitter. */
#include "seq37.h"
#include <string.h>

#ifdef FM1_HOST_TEST
#define SEQ37_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#else
#define SEQ37_BARRIER() __asm__ volatile("csync" ::: "memory")
#endif

enum { PERIOD = FM1_SAMPLE_RATE * 60U * 10U };
_Static_assert((uint64_t)SEQ37_TEMPO_MAX * SEQ37_PPQN * FM1_BLOCK_FRAMES + PERIOD < 0xffffffffULL,
               "phase accumulator range");
enum { REQUEST_START = 1, REQUEST_STOP = 2 };

struct active_note { uint8_t note, channel, ticks; };

/* Control-written, audio-read. */
static struct seq37_step steps[SEQ37_STEPS];
static volatile uint16_t tempo = 1200;
static volatile uint8_t gate_ticks = SEQ37_STEP_TICKS / 2, gate_percent = 50;
static volatile uint8_t length = SEQ37_STEPS, channel;
static volatile uint8_t clock_out = 1;
volatile uint8_t seq37_engaged;
/* Transport mailbox: the control task writes the kind, then bumps the
 * sequence number; the audio side acts once per new sequence number. The
 * newest request wins, and none is lost if the two run on separate cores. */
static volatile uint8_t request_kind;
static volatile uint32_t request_sequence;
static uint32_t request_seen; /* audio-owned */

/* Audio-owned. */
static uint32_t phase;
static uint8_t running, position, tick;
static struct active_note active[SEQ37_ACTIVE];
static unsigned active_count;

/* Audio-written, control-read. */
static volatile uint8_t published_running, published_step;
static volatile uint32_t queue_write, lost;
static volatile uint32_t queue_read; /* control-written */
static uint32_t queue[SEQ37_QUEUE];

SEQ37_SMALL static FM1_AUDIO_CODE int push(unsigned status, unsigned note, unsigned velocity)
{
    uint32_t w = queue_write;
    if (w - queue_read >= SEQ37_QUEUE) { ++lost; return -1; }
    queue[w & (SEQ37_QUEUE - 1U)] = status | (note << 8) | (velocity << 16);
    SEQ37_BARRIER();
    queue_write = w + 1U;
    return 0;
}

SEQ37_SMALL static FM1_AUDIO_CODE void remove_active(unsigned index)
{
    /* Field copies: no libc memmove/struct-copy call from the interrupt. */
    for (unsigned i = index; i + 1U < active_count; ++i) {
        active[i].note = active[i + 1U].note;
        active[i].channel = active[i + 1U].channel;
        active[i].ticks = active[i + 1U].ticks;
    }
    --active_count;
}

/* Release every note whose gate has expired. A note-off that does not fit
 * the ring stays at zero ticks and is retried on the next tick or block. */
SEQ37_SMALL static FM1_AUDIO_CODE void release_due(unsigned all)
{
    for (unsigned i = 0; i < active_count;) {
        if (all || active[i].ticks == 0) {
            if (push(0x80U | active[i].channel, active[i].note, 0)) { active[i].ticks = 0; ++i; continue; }
            remove_active(i);
        } else ++i;
    }
}

SEQ37_SMALL static FM1_AUDIO_CODE void trigger(unsigned index)
{
    const struct seq37_step *s = &steps[index];
    published_step = (uint8_t)index;
    unsigned count = s->count;
    SEQ37_BARRIER();
    if (!s->on || !count) return;
    if (count > SEQ37_NOTES) count = SEQ37_NOTES;
    unsigned ch = channel & 15U, gate = gate_ticks;
    for (unsigned n = 0; n < count; ++n) {
        unsigned note = s->note[n] & 127U, velocity = s->velocity[n] & 127U;
        if (!velocity) velocity = 1;
        /* Retrigger: end a still-sounding copy of this pitch first, so its
         * later note-off cannot cut the new note short. */
        unsigned i = 0;
        for (; i < active_count; ++i)
            if (active[i].note == note && active[i].channel == ch) break;
        if (i < active_count) {
            if (push(0x80U | ch, note, 0)) continue;
            remove_active(i);
        }
        if (active_count == SEQ37_ACTIVE) {
            /* Voice limit: release the oldest note to make room. */
            if (push(0x80U | active[0].channel, active[0].note, 0)) continue;
            remove_active(0);
        }
        if (push(0x90U | ch, note, velocity)) continue;
        active[active_count].note = (uint8_t)note;
        active[active_count].channel = (uint8_t)ch;
        active[active_count].ticks = (uint8_t)gate;
        ++active_count;
    }
}

SEQ37_SMALL static FM1_AUDIO_CODE void advance(void)
{
    for (unsigned i = 0; i < active_count; ++i)
        if (active[i].ticks) --active[i].ticks;
    release_due(0);
    /* 96 internal ticks per quarter note, MIDI clock is 24. */
    if (clock_out && (tick & 3U) == 3U) (void)push(0xf8, 0, 0);
    if (++tick < SEQ37_STEP_TICKS) return;
    tick = 0;
    unsigned next = position + 1U;
    if (next >= length) next = 0;
    position = (uint8_t)next;
    trigger(next);
}

SEQ37_SMALL FM1_AUDIO_CODE void seq37_render(unsigned frames)
{
    uint32_t sequence = request_sequence;
    if (sequence != request_seen) {
        request_seen = sequence;
        SEQ37_BARRIER();
        unsigned r = request_kind;
        release_due(1);
        unsigned was = running;
        running = r == REQUEST_START;
        if (clock_out && was && !running) (void)push(0xfc, 0, 0);
        if (running) {
            phase = 0; tick = 0; position = 0;
            /* Start, then the first clock of the bar together with step 1. */
            if (clock_out) { (void)push(0xfa, 0, 0); (void)push(0xf8, 0, 0); }
            trigger(0);
        }
        published_running = running;
    } else if (!running && active_count) {
        release_due(1); /* finish a stop that overflowed the ring */
    }
    if (!running) return;
    phase += (uint32_t)tempo * SEQ37_PPQN * frames;
    while (phase >= PERIOD) {
        phase -= PERIOD;
        advance();
    }
}

SEQ37_SMALL void seq37_core_init(void)
{
    memset(steps, 0, sizeof steps);
    tempo = 1200; gate_percent = 50; gate_ticks = SEQ37_STEP_TICKS / 2;
    length = SEQ37_STEPS; channel = 0; clock_out = 1; seq37_engaged = 0;
    request_kind = 0; request_sequence = request_seen = 0;
    phase = 0; running = position = tick = 0; active_count = 0;
    published_running = published_step = 0;
    queue_read = queue_write = lost = 0;
}
SEQ37_SMALL static void post_request(unsigned kind)
{
    request_kind = (uint8_t)kind;
    SEQ37_BARRIER();
    request_sequence = request_sequence + 1U;
}
SEQ37_SMALL void seq37_start(void) { post_request(REQUEST_START); }
SEQ37_SMALL void seq37_stop(void) { post_request(REQUEST_STOP); }
/* Reports a pending request immediately so the panel reacts on the press. */
SEQ37_SMALL unsigned seq37_running(void)
{
    if (request_sequence != request_seen) return request_kind == REQUEST_START;
    return published_running;
}
SEQ37_SMALL unsigned seq37_play_step(void) { return published_step; }
SEQ37_SMALL void seq37_tempo_set(unsigned tenths)
{
    tempo = (uint16_t)(tenths < SEQ37_TEMPO_MIN ? SEQ37_TEMPO_MIN : tenths > SEQ37_TEMPO_MAX ? SEQ37_TEMPO_MAX : tenths);
}
SEQ37_SMALL unsigned seq37_tempo(void) { return tempo; }
SEQ37_SMALL void seq37_gate_set(unsigned percent)
{
    if (percent < 1) percent = 1;
    if (percent > 100) percent = 100;
    unsigned ticks = (percent * SEQ37_STEP_TICKS + 50U) / 100U;
    gate_percent = (uint8_t)percent;
    gate_ticks = (uint8_t)(ticks ? ticks : 1U);
}
SEQ37_SMALL unsigned seq37_gate(void) { return gate_percent; }
void seq37_length_set(unsigned steps_)
{ length = (uint8_t)(steps_ < 1 ? 1 : steps_ > SEQ37_STEPS ? SEQ37_STEPS : steps_); }
SEQ37_SMALL unsigned seq37_length(void) { return length; }
SEQ37_SMALL void seq37_channel_set(unsigned ch) { channel = (uint8_t)(ch & 15U); }
SEQ37_SMALL unsigned seq37_channel(void) { return channel; }
SEQ37_SMALL void seq37_clock_out_set(unsigned on) { clock_out = on != 0; }
SEQ37_SMALL unsigned seq37_clock_out(void) { return clock_out; }
SEQ37_SMALL void seq37_step_read(unsigned step, struct seq37_step *out)
{
    if (step >= SEQ37_STEPS || !out) return;
    *out = steps[step];
}
SEQ37_SMALL void seq37_step_write(unsigned step, const struct seq37_step *in)
{
    if (step >= SEQ37_STEPS || !in) return;
    struct seq37_step *s = &steps[step];
    unsigned count = in->count > SEQ37_NOTES ? SEQ37_NOTES : in->count;
    /* Hide the chord while its notes change, then publish the new count. */
    s->count = 0;
    SEQ37_BARRIER();
    memcpy(s->note, in->note, sizeof s->note);
    memcpy(s->velocity, in->velocity, sizeof s->velocity);
    s->on = in->on;
    SEQ37_BARRIER();
    s->count = (uint8_t)count;
}
void seq37_step_enable(unsigned step, unsigned on)
{ if (step < SEQ37_STEPS) steps[step].on = on != 0; }
SEQ37_SMALL uint32_t seq37_pop(void)
{
    uint32_t r = queue_read;
    if (r == queue_write) return 0;
    SEQ37_BARRIER();
    uint32_t event = queue[r & (SEQ37_QUEUE - 1U)];
    SEQ37_BARRIER();
    queue_read = r + 1U;
    return event;
}
SEQ37_SMALL uint32_t seq37_lost(void) { return lost; }
