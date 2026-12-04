/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* End-to-end test of SEQ37 inside the complete application, using the
 * browser simulator's platform layer: physical SMK37 events in, MIDI bytes
 * out on all three ports, and the LCD framebuffer.
 * Build and run: tests/seq37/run.sh */
#include "seq37/seq37.h"
#include "smk37_controls.h"
#include "instrument.h"
#include <stdio.h>
#include <string.h>

void sim_boot(unsigned clear);
int sim_smk37(unsigned kind, unsigned id, int value);
const float *sim_render(void);
void sim_midi_capture(unsigned enable);
unsigned sim_midi_output(void);
uint8_t *sim_file(void);
const uint16_t *sim_pixels(void);
const uint8_t *sim_state(void);

static int failures;
#define CHECK(c, ...) do { if (!(c)) { ++failures; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct message { uint64_t frame; uint8_t port, bytes, data[3]; };
static struct message out[40000];
static unsigned count;
static uint64_t frame;

static void collect(void)
{
    for (unsigned r; (r = sim_midi_output()) != 0;) {
        if (count < sizeof out / sizeof out[0]) {
            out[count].frame = frame; out[count].port = (uint8_t)(r >> 8); out[count].bytes = (uint8_t)r;
            memcpy(out[count].data, sim_file(), (r & 255) < 3 ? (r & 255) : 3);
            ++count;
        }
    }
}
static void render(unsigned blocks)
{
    for (unsigned i = 0; i < blocks; ++i) { sim_render(); frame += FM1_BLOCK_FRAMES; collect(); }
}
static void event(unsigned kind, unsigned id, int value) { sim_smk37(kind, id, value); collect(); }
static void press(unsigned kind, unsigned id) { event(kind, id, 100); render(4); event(kind, id, 0); render(4); }
static void screenshot(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n240 240\n255\n");
    const uint16_t *p = sim_pixels();
    for (unsigned i = 0; i < 240 * 240; ++i) {
        unsigned c = p[i];
        unsigned char rgb[3] = {(unsigned char)(((c >> 11) & 31) * 255 / 31),
                                (unsigned char)(((c >> 5) & 63) * 255 / 63),
                                (unsigned char)((c & 31) * 255 / 31)};
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}
static unsigned port_count(unsigned port, uint8_t status, uint8_t note)
{
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i)
        if (out[i].port == port && out[i].data[0] == status && (out[i].bytes == 1 || out[i].data[1] == note)) ++n;
    return n;
}
/* Per port: every note-on has one later note-off, nothing left sounding. */
static int balanced(unsigned port)
{
    static int held[16][128]; memset(held, 0, sizeof held);
    for (unsigned i = 0; i < count; ++i) {
        if (out[i].port != port || out[i].bytes != 3) continue;
        unsigned type = out[i].data[0] & 0xf0, ch = out[i].data[0] & 15, n = out[i].data[1];
        if (type == 0x90 && out[i].data[2]) { if (held[ch][n]) return 0; held[ch][n] = 1; }
        else if (type == 0x80 || type == 0x90) { if (!held[ch][n]) return 0; held[ch][n] = 0; }
    }
    for (unsigned c = 0; c < 16; ++c) for (unsigned n = 0; n < 128; ++n) if (held[c][n]) return 0;
    return 1;
}

int main(int argc, char **argv)
{
    const char *shots = argc > 1 ? argv[1] : NULL;
    char path[512];
    sim_boot(1);
    sim_midi_capture(1);
    render(100);

    /* SHIFT + PLAY enters SEQ37. */
    event(SMK37_BUTTON, 0, 1); event(SMK37_BUTTON, 16, 1); render(2);
    event(SMK37_BUTTON, 16, 0); event(SMK37_BUTTON, 0, 0); render(20);
    CHECK(seq37_active(), "SHIFT+PLAY did not enter SEQ37");
    if (shots) { snprintf(path, sizeof path, "%s/seq37-empty.ppm", shots); screenshot(path); }

    /* Step 1: tap fills the default C4. */
    press(SMK37_PAD, 0);
    /* Step 5: hold the pad and play a C major chord (keys 12, 16, 19). */
    event(SMK37_PAD, 4, 90); render(2);
    event(SMK37_KEY, 12, 110); event(SMK37_KEY, 16, 100); event(SMK37_KEY, 19, 90); render(4);
    event(SMK37_KEY, 12, 0); event(SMK37_KEY, 16, 0); event(SMK37_KEY, 19, 0); render(2);
    event(SMK37_PAD, 4, 0); render(2);
    if (shots) { render(10); snprintf(path, sizeof path, "%s/seq37-chord.ppm", shots); screenshot(path); }
    /* Step 9: hold and play one G3 (key 7). */
    event(SMK37_PAD, 8, 90); event(SMK37_KEY, 7, 80); render(2); event(SMK37_KEY, 7, 0); event(SMK37_PAD, 8, 0); render(2);
    /* Step 13: tap fills the last chord played (G3). */
    press(SMK37_PAD, 12);
    /* Step 3: tap on, then SHIFT + pad clears it again. */
    press(SMK37_PAD, 2);
    event(SMK37_BUTTON, 0, 1); press(SMK37_PAD, 2); event(SMK37_BUTTON, 0, 0); render(2);

    struct seq37_step s;
    seq37_step_read(0, &s);  CHECK(s.on && s.count == 1 && s.note[0] == 60, "step 1: on=%u count=%u note=%u", s.on, s.count, s.note[0]);
    seq37_step_read(4, &s);  CHECK(s.on && s.count == 3 && s.note[0] == 60 && s.note[1] == 64 && s.note[2] == 67 && s.velocity[0] == 110,
                                   "step 5 chord: count=%u", s.count);
    seq37_step_read(8, &s);  CHECK(s.on && s.count == 1 && s.note[0] == 55, "step 9: note %u", s.note[0]);
    seq37_step_read(12, &s); CHECK(s.on && s.count == 1 && s.note[0] == 55, "step 13 should reuse the last chord, note %u", s.note[0]);
    seq37_step_read(2, &s);  CHECK(!s.on && s.count == 0, "SHIFT+pad did not clear step 3");
    /* Live keys went out on channel 1 too. */
    CHECK(port_count(FM1_MIDI_USB, 0x90, 64) == 1, "live E4 not sent on USB");

    /* Encoder 1 (left): +6 BPM -> 126.0. Encoder 3: channel 2. */
    event(SMK37_ENCODER, 0, 6); event(SMK37_ENCODER, 2, 1); render(2);
    CHECK(seq37_tempo() == 1260 && seq37_channel() == 1, "tempo %u channel %u", seq37_tempo(), seq37_channel());
    /* Encoder 8 must still reach the stock MASTER control. */
    unsigned master_before = smk37_master_level();
    event(SMK37_ENCODER, 7, -10); render(2);
    CHECK(smk37_master_level() < master_before, "encoder 8 no longer controls MASTER");

    /* Play two bars. */
    count = 0;
    event(SMK37_BUTTON, 16, 1); event(SMK37_BUTTON, 16, 0);
    double step_frames = FM1_SAMPLE_RATE * 60.0 / 126.0 / 4.0;
    render((unsigned)(32 * step_frames / FM1_BLOCK_FRAMES) - 4);
    if (shots) { snprintf(path, sizeof path, "%s/seq37-playing.ppm", shots); screenshot(path); }
    CHECK(seq37_running(), "PLAY did not start");
    event(SMK37_BUTTON, 16, 1); event(SMK37_BUTTON, 16, 0);
    render(20);
    CHECK(!seq37_running(), "PLAY did not stop");

    for (unsigned port = 0; port < 3; ++port) {
        CHECK(port_count(port, 0x91, 60) == 4, "port %u: C4 on ch2 expected 4 (steps 1 and 5 x2 bars), got %u", port, port_count(port, 0x91, 60));
        CHECK(port_count(port, 0x91, 67) == 2, "port %u: G4 expected 2, got %u", port, port_count(port, 0x91, 67));
        CHECK(port_count(port, 0x91, 55) == 4, "port %u: G3 expected 4, got %u", port, port_count(port, 0x91, 55));
        CHECK(port_count(port, 0xfa, 0) == 1 && port_count(port, 0xfc, 0) == 1, "port %u: Start/Stop", port);
        unsigned clocks = port_count(port, 0xf8, 0);
        CHECK(clocks >= 190 && clocks <= 194, "port %u: %u clocks for two bars", port, clocks);
        CHECK(balanced(port), "port %u: note on/off not balanced", port);
    }
    /* Onset timing at the control-task output, relative to step 1. The
     * simulator runs the control task every 10 ms, like a slow device loop,
     * so each onset may be late by up to one poll plus one audio block. */
    uint64_t first = 0; double worst = 0; unsigned onsets = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (out[i].port != FM1_MIDI_USB || (out[i].data[0] != 0x91) || !out[i].data[2]) continue;
        if (out[i].data[1] != 60 && out[i].data[1] != 55) continue; /* one note per sounding step */
        if (!onsets++) { first = out[i].frame; continue; }
        double at = (double)(out[i].frame - first);
        double steps = at / step_frames, nearest = (double)(long)(steps + 0.5);
        double error = (at - nearest * step_frames) * 1000.0 / FM1_SAMPLE_RATE;
        if (error < 0) error = -error;
        if (error > worst) worst = error;
    }
    CHECK(onsets >= 8 && worst <= 10.0 + 2.9 + 0.1, "%u onsets, worst %.1f ms", onsets, worst);
    printf("output timing: %u onsets, worst %.1f ms from the grid (10 ms control polls in the simulator)\n", onsets, worst);

    /* The stock clock stays muted while SEQ37 is engaged and stopped. */
    count = 0; render(400);
    CHECK(port_count(FM1_MIDI_USB, 0xf8, 0) == 0, "stock clock leaked while SEQ37 engaged");

    /* SHIFT + PLAY leaves; the stock instrument returns, with its clock. */
    event(SMK37_BUTTON, 0, 1); event(SMK37_BUTTON, 16, 1); render(2);
    event(SMK37_BUTTON, 16, 0); event(SMK37_BUTTON, 0, 0); render(40);
    CHECK(!seq37_active(), "SHIFT+PLAY did not leave SEQ37");
    if (shots) { snprintf(path, sizeof path, "%s/stock-after-exit.ppm", shots); screenshot(path); }
    count = 0; render(400);
    CHECK(port_count(FM1_MIDI_USB, 0xf8, 0) > 0, "stock clock did not come back after leaving");
    /* A key now goes to the stock instrument again (track 1 = channel 1). */
    count = 0; event(SMK37_KEY, 12, 100); render(4); event(SMK37_KEY, 12, 0); render(4);
    CHECK(port_count(FM1_MIDI_USB, 0x90, 60) == 1, "stock keyboard output did not resume");

    /* A key held while leaving keeps sounding until it is released, and its
     * release goes out once, from SEQ37, not as a stray stock note-off. */
    event(SMK37_BUTTON, 0, 1); event(SMK37_BUTTON, 16, 1); render(2);
    event(SMK37_BUTTON, 16, 0); event(SMK37_BUTTON, 0, 0); render(20);
    CHECK(seq37_active(), "SHIFT+PLAY did not re-enter SEQ37");
    count = 0; event(SMK37_KEY, 19, 100); render(4);
    event(SMK37_BUTTON, 0, 1); event(SMK37_BUTTON, 16, 1); render(2);
    event(SMK37_BUTTON, 16, 0); event(SMK37_BUTTON, 0, 0); render(40);
    CHECK(!seq37_active(), "SHIFT+PLAY did not leave SEQ37 the second time");
    CHECK(port_count(FM1_MIDI_USB, 0x91, 67) == 1, "held key did not sound");
    CHECK(port_count(FM1_MIDI_USB, 0x81, 67) == 0, "held key was cut when leaving");
    event(SMK37_KEY, 19, 0); render(8);
    CHECK(port_count(FM1_MIDI_USB, 0x81, 67) == 1, "held key release did not send one note-off");
    CHECK(port_count(FM1_MIDI_USB, 0x80, 67) == 0, "stock sent a note-off for a key it never played");
    CHECK(balanced(FM1_MIDI_USB), "notes unbalanced after leaving with a held key");
    count = 0; event(SMK37_KEY, 12, 100); render(4); event(SMK37_KEY, 12, 0); render(4);
    CHECK(port_count(FM1_MIDI_USB, 0x90, 60) == 1, "stock keyboard output after a held-key exit");

    printf(failures ? "sim: %d FAILED\n" : "sim: all tests passed\n", failures);
    return failures != 0;
}
