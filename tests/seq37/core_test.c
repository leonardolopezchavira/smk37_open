/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Host test for the SEQ37 engine core: timing, polyphony, gate, length,
 * retrigger, stop and ring overflow. Build: tests/seq37/run.sh */
#include "seq37/seq37.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct event { uint64_t frame; uint8_t status, note, velocity; };
static struct event log_[20000];
static unsigned logged;
static uint64_t now;
static int failures;

#define CHECK(c, ...) do { if (!(c)) { ++failures; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void drain(void)
{
    for (uint32_t e; (e = seq37_pop()) != 0;) {
        if (logged < sizeof log_ / sizeof log_[0])
            log_[logged++] = (struct event){now, (uint8_t)e, (uint8_t)(e >> 8), (uint8_t)(e >> 16)};
    }
}
/* One audio block, then the control task drains, as on the device. */
static void run_blocks(unsigned blocks)
{
    for (unsigned b = 0; b < blocks; ++b) {
        seq37_render(FM1_BLOCK_FRAMES);
        now += FM1_BLOCK_FRAMES;
        drain();
    }
}
static void reset(void) { seq37_core_init(); logged = 0; now = 0; }
static void set_step(unsigned i, unsigned on, unsigned count, const uint8_t *notes, unsigned velocity)
{
    struct seq37_step s; memset(&s, 0, sizeof s);
    s.on = (uint8_t)on; s.count = (uint8_t)count;
    for (unsigned n = 0; n < count; ++n) { s.note[n] = notes[n]; s.velocity[n] = (uint8_t)velocity; }
    seq37_step_write(i, &s);
}
static unsigned count_status(unsigned type)
{
    unsigned n = 0;
    for (unsigned i = 0; i < logged; ++i) if ((log_[i].status & 0xf0) == type) ++n;
    return n;
}
/* Every note-on must be matched by exactly one later note-off. */
static int balanced(void)
{
    int held[16][128]; memset(held, 0, sizeof held);
    for (unsigned i = 0; i < logged; ++i) {
        unsigned ch = log_[i].status & 15, n = log_[i].note;
        if ((log_[i].status & 0xf0) == 0x90) { if (held[ch][n]) return 0; held[ch][n] = 1; }
        else if ((log_[i].status & 0xf0) == 0x80) { if (!held[ch][n]) return 0; held[ch][n] = 0; }
    }
    for (unsigned c = 0; c < 16; ++c) for (unsigned n = 0; n < 128; ++n) if (held[c][n]) return 0;
    return 1;
}

static void test_timing(void)
{
    reset();
    const uint8_t chord[3] = {60, 64, 67};
    for (unsigned i = 0; i < 16; ++i) set_step(i, 1, 3, chord, 100);
    seq37_tempo_set(1200);
    seq37_start();
    /* 120 BPM sixteenths = 125 ms = 5512.5 frames. Run 4 bars. */
    run_blocks((unsigned)(4 * 16 * 5512.5 / FM1_BLOCK_FRAMES) + 2);
    seq37_stop();
    run_blocks(2);
    unsigned ons = count_status(0x90);
    CHECK(ons == 3 * 65 || ons == 3 * 64, "expected 64/65 steps of 3 notes, got %u note-ons", ons);
    CHECK(balanced(), "unbalanced note on/off");
    /* Step onsets: compare each chord root's time with the ideal grid.
     * Error must stay under one block (128 frames = 2.9 ms) and not drift. */
    unsigned step = 0; double worst = 0;
    for (unsigned i = 0; i < logged; ++i) {
        if (log_[i].status != 0x90 || log_[i].note != 60) continue;
        double ideal = step * 5512.5, error = (double)log_[i].frame - ideal;
        if (error < 0) error = -error;
        if (error > worst) worst = error;
        ++step;
    }
    CHECK(worst <= FM1_BLOCK_FRAMES, "worst onset error %.1f frames", worst);
    printf("timing: %u steps at 120 BPM, worst onset error %.1f frames (%.2f ms)\n",
           step, worst, worst * 1000.0 / FM1_SAMPLE_RATE);
}

static void test_gate_and_length(void)
{
    reset();
    const uint8_t n60 = 60;
    set_step(0, 1, 1, &n60, 90);
    seq37_length_set(4);
    seq37_gate_set(25);
    seq37_tempo_set(1200);
    seq37_start();
    run_blocks((unsigned)(8 * 5512.5 / FM1_BLOCK_FRAMES) + 2); /* two loops of 4 steps */
    unsigned ons = 0; uint64_t on_at[4] = {0}, off_at[4] = {0}; unsigned offs = 0;
    for (unsigned i = 0; i < logged; ++i) {
        if (log_[i].status == 0x90) { if (ons < 4) on_at[ons] = log_[i].frame; ++ons; }
        if (log_[i].status == 0x80) { if (offs < 4) off_at[offs] = log_[i].frame; ++offs; }
    }
    CHECK(ons == 3, "length 4: expected step 0 at loops 0,1,2, got %u", ons);
    CHECK(on_at[1] - on_at[0] > 4 * 5512 - 128 && on_at[1] - on_at[0] < 4 * 5512 + 256,
          "loop length %llu frames", (unsigned long long)(on_at[1] - on_at[0]));
    double gate = (double)(off_at[0] - on_at[0]);
    CHECK(gate > 0.25 * 5512.5 - 256 && gate < 0.25 * 5512.5 + 256, "25%% gate lasted %.0f frames", gate);
    unsigned velocity = 0;
    for (unsigned i = 0; i < logged && !velocity; ++i) if (log_[i].status == 0x90) velocity = log_[i].velocity;
    CHECK(velocity == 90, "velocity %u", velocity);
    seq37_stop(); run_blocks(2);
    CHECK(balanced(), "unbalanced after stop");
}

static void test_full_gate_retrigger(void)
{
    reset();
    const uint8_t n = 48;
    for (unsigned i = 0; i < 16; ++i) set_step(i, 1, 1, &n, 100);
    seq37_gate_set(100);
    seq37_start();
    run_blocks(400);
    seq37_stop(); run_blocks(2);
    CHECK(balanced(), "100%% gate: repeated pitch left a note stuck or doubled");
}

static void test_poly16_and_channel(void)
{
    reset();
    uint8_t notes[16];
    for (unsigned i = 0; i < 16; ++i) notes[i] = (uint8_t)(40 + i);
    set_step(0, 1, 16, notes, 127);
    seq37_channel_set(9);
    seq37_start();
    run_blocks(1);
    unsigned ons = 0;
    for (unsigned i = 0; i < logged; ++i) if (log_[i].status == 0x99) ++ons;
    CHECK(ons == 16, "16-note step on channel 10 sent %u notes", ons);
    /* Changing the channel mid-note must still release on the old channel. */
    seq37_channel_set(0);
    run_blocks(200);
    seq37_stop(); run_blocks(2);
    CHECK(balanced(), "channel change left notes on the old channel");
}

static void test_off_steps_and_stop(void)
{
    reset();
    const uint8_t n = 72;
    set_step(0, 1, 1, &n, 100);
    set_step(1, 0, 1, &n, 100); /* off but keeps its note */
    set_step(2, 1, 0, &n, 100); /* on but empty */
    seq37_length_set(3);
    seq37_gate_set(100);
    seq37_start();
    run_blocks((unsigned)(3 * 5512.5 / FM1_BLOCK_FRAMES) - 1); /* one loop */
    CHECK(count_status(0x90) == 1, "only step 0 should play, got %u", count_status(0x90));
    seq37_stop(); run_blocks(1);
    CHECK(balanced(), "stop did not release the held note");
    unsigned before = logged;
    run_blocks(100);
    CHECK(logged == before, "events after stop");
    CHECK(!seq37_running(), "still running");
}

static void test_overflow_recovers(void)
{
    reset();
    uint8_t notes[16];
    for (unsigned i = 0; i < 16; ++i) notes[i] = (uint8_t)(30 + i);
    for (unsigned s = 0; s < 16; ++s) set_step(s, 1, 16, notes, 100);
    seq37_tempo_set(3000);
    seq37_gate_set(100);
    seq37_start();
    /* Simulate a stalled control task: render without draining. */
    for (unsigned b = 0; b < 300; ++b) { seq37_render(FM1_BLOCK_FRAMES); now += FM1_BLOCK_FRAMES; }
    CHECK(seq37_lost() > 0, "ring never overflowed in the stress case");
    drain();
    seq37_stop();
    run_blocks(4);
    CHECK(balanced(), "overflow left a note-on without its note-off");
    printf("overflow: %u events dropped, outputs still balanced\n", (unsigned)seq37_lost());
}

static void test_tempo_extremes(void)
{
    const unsigned tempos[2] = {300, 3000};
    for (unsigned t = 0; t < 2; ++t) {
        reset();
        const uint8_t n = 60;
        for (unsigned i = 0; i < 16; ++i) set_step(i, 1, 1, &n, 100);
        seq37_tempo_set(tempos[t]);
        seq37_start();
        double step_frames = FM1_SAMPLE_RATE * 60.0 * 10.0 / tempos[t] / 4.0;
        unsigned blocks = (unsigned)(32 * step_frames / FM1_BLOCK_FRAMES);
        run_blocks(blocks);
        unsigned ons = count_status(0x90);
        unsigned expected = (unsigned)(blocks * (double)FM1_BLOCK_FRAMES / step_frames) + 1;
        CHECK(ons + 1 >= expected && ons <= expected + 1, "tempo %u: %u steps, expected ~%u", tempos[t], ons, expected);
        seq37_stop(); run_blocks(2);
        CHECK(balanced(), "tempo %u unbalanced", tempos[t]);
    }
}

static void test_clock(void)
{
    reset();
    seq37_tempo_set(1200);
    seq37_start();
    /* Two quarter notes at 120 BPM = 1 s. */
    run_blocks((unsigned)(FM1_SAMPLE_RATE / FM1_BLOCK_FRAMES));
    seq37_stop();
    run_blocks(1);
    unsigned clocks = 0, starts = 0, stops = 0; uint64_t first = 0, last = 0;
    for (unsigned i = 0; i < logged; ++i) {
        if (log_[i].status == 0xf8) { if (!clocks) first = log_[i].frame; last = log_[i].frame; ++clocks; }
        if (log_[i].status == 0xfa) { CHECK(clocks == 0, "Start after a clock"); ++starts; }
        if (log_[i].status == 0xfc) ++stops;
    }
    CHECK(starts == 1 && stops == 1, "start %u stop %u", starts, stops);
    CHECK(clocks >= 48 && clocks <= 49, "%u clocks in one second at 120 BPM", clocks);
    double period = (double)(last - first) / (clocks - 1), ideal = FM1_SAMPLE_RATE * 60.0 / 120.0 / 24.0;
    CHECK(period > ideal - 2 && period < ideal + 2, "clock period %.1f, ideal %.1f", period, ideal);
    seq37_clock_out_set(0);
    reset(); seq37_clock_out_set(0); seq37_start(); run_blocks(400); seq37_stop(); run_blocks(1);
    CHECK(count_status(0xf0) == 0, "clock disabled but %u system messages sent", count_status(0xf0));
    printf("clock: %u clocks per second at 120 BPM, Start and Stop sent\n", clocks);
}

int main(void)
{
    test_clock();
    test_timing();
    test_gate_and_length();
    test_full_gate_retrigger();
    test_poly16_and_channel();
    test_off_steps_and_stop();
    test_overflow_recovers();
    test_tempo_extremes();
    printf(failures ? "core: %d FAILED\n" : "core: all tests passed\n", failures);
    return failures != 0;
}
