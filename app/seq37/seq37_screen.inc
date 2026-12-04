/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SEQ37 LCD page. Included by screen.c so it can share the band painter,
 * font and LED caches. Each section repaints its own rectangle opaquely:
 * the mark pass only marks sections whose content changed, and the band
 * render pass draws everything clipped to the band being sent. */
#include "seq37/seq37.h"

enum { SEQ37_PAD_X = 8, SEQ37_PAD_W = 26, SEQ37_PAD_H = 28, SEQ37_PAD_GAP = 3,
       SEQ37_ROW1 = 72, SEQ37_ROW2 = 104, SEQ37_SECTIONS = 5 };
static struct seq37_view seq37_frame;
static uint32_t seq37_signature[SEQ37_SECTIONS];
static unsigned seq37_first, seq37_led_bits;

static void seq37_header(void)
{
    const struct seq37_view *v = &seq37_frame;
    erase(0, 0, 240, 29);
    text(8, 8, "SEQ37", 2, ACCENT, BACK);
    text(80, 15, "TRACK 1", 1, DIM, BACK);
    text(168, 8, v->running ? "PLAY" : "STOP", 2, v->running ? GREEN : DIM, BACK);
    paint_fill(0, 29, 240, 1, PANEL);
}
static void seq37_settings(void)
{
    const struct seq37_view *v = &seq37_frame;
    char out[12];
    erase(0, 32, 240, 36);
    decimal(out, v->tempo / 10U, 1);
    unsigned n = (unsigned)strlen(out);
    out[n] = '.'; out[n + 1] = (char)('0' + v->tempo % 10U); out[n + 2] = 0;
    text(8, 38, out, 3, TEXT, BACK);
    text(8 + 18U * (n + 2U) + 4U, 52, "BPM", 1, DIM, BACK);
    dim_text(150, 33, "CH");   small_number(186, 33, v->channel + 1, 1, TEXT);
    dim_text(150, 42, "GATE");
    decimal(out, v->gate, 1); n = (unsigned)strlen(out); out[n] = '%'; out[n + 1] = 0;
    plain_text(186, 42, out);
    dim_text(150, 51, "LEN");  small_number(186, 51, v->length, 1, TEXT);
    dim_text(150, 60, "OCT");  small_number(186, 60, (int)v->octave - 3, 1, v->octave == 3 ? TEXT : AMBER);
}
static void seq37_grid(void)
{
    const struct seq37_view *v = &seq37_frame;
    erase(0, SEQ37_ROW1 - 2, 240, SEQ37_ROW2 + SEQ37_PAD_H + 2 - (SEQ37_ROW1 - 2));
    for (unsigned i = 0; i < SEQ37_STEPS; ++i) {
        unsigned x = SEQ37_PAD_X + (i % 8U) * (SEQ37_PAD_W + SEQ37_PAD_GAP);
        unsigned y = i < 8 ? SEQ37_ROW1 : SEQ37_ROW2;
        const struct seq37_step *s = &v->step[i];
        unsigned playing = v->running && i == v->play_step, filled = s->count != 0;
        uint16_t fill = i >= v->length ? BACK
            : playing ? TEXT
            : (v->held_pads & (1U << i)) ? AMBER
            : s->on && filled ? 0x0400 + 0x0180 /* green */
            : filled ? 0x0120 : PANEL;
        uint16_t ink = playing || (v->held_pads & (1U << i)) ? BACK : i >= v->length ? PANEL : TEXT;
        paint_fill(x, y, SEQ37_PAD_W, SEQ37_PAD_H, fill);
        if (i == v->cursor) {
            paint_fill(x, y + SEQ37_PAD_H - 3, SEQ37_PAD_W, 3, ACCENT);
        }
        char label[4];
        decimal(label, (int)i + 1, 1);
        unsigned width = i + 1 >= 10 ? 12 : 6;
        text(x + (SEQ37_PAD_W - width) / 2U, y + 7, label, 1, ink, fill);
        if (filled && s->count > 1) {
            decimal(label, s->count, 1);
            text(x + SEQ37_PAD_W - 7, y + 17, label, 1, ink, fill);
        }
    }
}
static void seq37_detail(void)
{
    const struct seq37_view *v = &seq37_frame;
    const struct seq37_step *s = &v->step[v->cursor];
    char out[12];
    erase(0, 140, 240, 40);
    accent_text(8, 142, "STEP");
    small_number(38, 142, v->cursor + 1, 1, ACCENT);
    color_text(60, 142, !s->count ? "EMPTY" : s->on ? "ON" : "OFF", s->on && s->count ? GREEN : DIM);
    if (s->count) {
        dim_text(150, 142, "VEL");
        small_number(174, 142, v->cursor_velocity, 1, TEXT);
    }
    for (unsigned i = 0; i < s->count && i < SEQ37_NOTES; ++i) {
        note_name(s->note[i], out);
        plain_text(8 + (i % 8U) * 28U, 156 + (i / 8U) * 11U, out);
    }
}
static void seq37_help(void)
{
    erase(0, 184, 240, 56);
    paint_fill(0, 184, 240, 1, PANEL);
    dim_text(6, 190, "PAD: STEP ON/OFF  HOLD PAD+KEYS: NOTES");
    dim_text(6, 201, "KNOB BANK+PAD: CLEAR  PLAY: START/STOP");
    dim_text(6, 212, "KNOBS: BPM GATE CH LEN VEL PITCH");
    dim_text(6, 223, "OCT -/+: KEYS  KNOB BANK+PLAY: EXIT");
    if (seq37_frame.lost) color_text(6, 232, "MIDI QUEUE FULL - NOTES DROPPED", AMBER);
}
static void (*const seq37_sections[SEQ37_SECTIONS])(void) = {
    seq37_header, seq37_settings, seq37_grid, seq37_detail, seq37_help };

/* Band render pass, called through draw_page(). */
static void seq37_page(void)
{
    erase(0, 0, 240, 240); /* clipped to the band being rendered */
    for (unsigned i = 0; i < SEQ37_SECTIONS; ++i) seq37_sections[i]();
}
/* Mark pass: snapshot the state and mark only the sections that changed. */
static void seq37_mark(void)
{
    seq37_view(&seq37_frame);
    const struct seq37_view *v = &seq37_frame;
    const struct seq37_step *s = &v->step[v->cursor];
    uint32_t sig[SEQ37_SECTIONS];
    sig[0] = v->running;
    sig[1] = signature(v->tempo, &v->channel, 1) * 33U + v->gate * 7U + v->length * 131U + v->octave;
    sig[2] = signature(signature(v->running ? v->play_step + 1U : 0, v->step, sizeof v->step),
                       &v->held_pads, sizeof v->held_pads) * 33U + v->length * 17U + v->cursor;
    sig[3] = signature(v->cursor, s, sizeof *s);
    sig[4] = v->lost != 0;
    if (seq37_first) erase(0, 0, 240, 240); /* replace every stock pixel */
    for (unsigned i = 0; i < SEQ37_SECTIONS; ++i) {
        if (!seq37_first && sig[i] == seq37_signature[i]) continue;
        seq37_signature[i] = sig[i];
        seq37_sections[i]();
    }
    seq37_first = 0;
}
static void seq37_leds(void)
{
    unsigned bits = (seq37_frame.running << PLAY)
        | ((seq37_frame.octave < 3) << OCT_DOWN) | ((seq37_frame.octave > 3) << OCT_UP);
    unsigned changed = bits ^ seq37_led_bits;
    for (unsigned key = 0; key < 14; ++key)
        if (changed & (1U << key)) fm1_led_set(key, (bits >> key) & 1U);
    seq37_led_bits = bits;
}
/* Returns 1 when SEQ37 owns the LCD for this control poll. */
static int seq37_screen_poll(void)
{
    unsigned on = seq37_active();
    if (on != seq37_screen_on) {
        seq37_screen_on = on;
        /* Both directions start from dark LEDs and a full repaint. */
        for (unsigned key = 0; key < 41; ++key) fm1_led_set(key, 0);
        seq37_led_bits = 0;
        led_cache = button_led_cache = 0;
        if (!on) {
            saved_cache.shown_page = ~0U;
            return 0;
        }
        seq37_first = 1;
        notice = NULL;
    }
    if (!on) return 0;
    uint32_t now = fm1_millis();
    if (seq37_first || now - frame_ms >= 33U) {
        frame_ms = now;
        paint_priority = 0;
        seq37_mark();
        seq37_leds();
    }
    paint_flush();
    return 1;
}
