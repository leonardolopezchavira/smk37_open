/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SEQ37 panel mode: physical controls, live keys and MIDI delivery.
 * "SHIFT" is physical button 0, printed KNOB BANK on the SMK-37 PRO.
 *
 * Controls while SEQ37 is active (SHIFT + PLAY enters and leaves):
 *   PLAY            start from step 1 / stop
 *   Pad tap         turn a step on or off. An empty step is filled with the
 *                   chord you played last (C4 until you play something).
 *   Hold pad + keys write the held keys into that step as a chord, with
 *                   their velocities. Several held pads are written together.
 *   SHIFT + pad     clear the step
 *   OCT - / OCT +   keyboard octave
 *   Encoders 1-6    tempo, gate, MIDI channel, length, step velocity,
 *                   step transpose (left to right). KNOB BANK (SHIFT) gives fine tempo
 *                   and octave transpose. Encoder 8 stays MASTER volume.
 *   Keys            always play live on the sequencer's MIDI channel. */
#include "seq37.h"
#include "smk37_controls.h"
#include "instrument.h"
#include "fm1_engine_control.h"
#include <string.h>

enum {
    BUTTON_SHIFT = 0, BUTTON_OCT_DOWN = 4, BUTTON_OCT_UP = 5,
    BUTTON_PLAY = 16, BUTTON_REC = 17,
    ENCODER_MASTER = 7,
    KEYS = 37, RETRY = 32, NO_NOTE = 0
};

static uint8_t active, shift, swallow_play, cursor, release_clock;
static int8_t octave;
static uint16_t held_pads, written_pads;
/* Live key ownership: note + 1 in the low byte (0 = silent), channel above. */
static uint16_t live[KEYS];
static unsigned live_count;
/* The chord used to fill an empty step that is switched on. */
static struct seq37_step last_chord = { 1, 1, {60}, {100} };
/* Output side: one sounding count per channel and pitch, so a live key and
 * a sequenced note on the same pitch never cut each other off. */
static uint8_t sounding[16][128];
struct retry { uint8_t status, note; };
static struct { struct retry item[RETRY]; uint8_t read, write; } retries[3];

SEQ37_SMALL static unsigned out_ports(void) { return fm1_midi_output_ports() & fm1_midi_ready_ports() & 7U; }

/* Send one complete message to every ready output. A note-off that a busy
 * port refuses is kept and retried, so a congested port cannot hang a note. */
SEQ37_SMALL static void send_all(uint8_t status, uint8_t a, uint8_t b)
{
    const uint8_t message[3] = {status, a, b};
    unsigned ports = out_ports();
    for (unsigned p = 0; p < 3; ++p) {
        if (!(ports & (1U << p))) continue;
        if (fm1_midi_send_port(p, message, 3) == -2 && (status & 0xf0U) == 0x80U) {
            uint8_t w = retries[p].write;
            if ((uint8_t)(w - retries[p].read) < RETRY) {
                retries[p].item[w % RETRY].status = status;
                retries[p].item[w % RETRY].note = a;
                retries[p].write = (uint8_t)(w + 1U);
            }
        }
    }
}
SEQ37_SMALL static void flush_retries(void)
{
    unsigned ports = out_ports();
    for (unsigned p = 0; p < 3; ++p) {
        if (!(ports & (1U << p))) { retries[p].read = retries[p].write; continue; }
        while (retries[p].read != retries[p].write) {
            const struct retry *r = &retries[p].item[retries[p].read % RETRY];
            const uint8_t message[3] = {r->status, r->note, 0};
            if (fm1_midi_send_port(p, message, 3) == -2) break;
            retries[p].read = (uint8_t)(retries[p].read + 1U);
        }
    }
}
SEQ37_SMALL static void note_on(unsigned ch, unsigned note, unsigned velocity)
{
    uint8_t *count = &sounding[ch & 15U][note & 127U];
    if (*count) send_all((uint8_t)(0x80U | ch), (uint8_t)note, 0); /* retrigger */
    send_all((uint8_t)(0x90U | ch), (uint8_t)note, (uint8_t)(velocity ? velocity : 1U));
    if (*count < 255) ++*count;
}
SEQ37_SMALL static void note_off(unsigned ch, unsigned note)
{
    uint8_t *count = &sounding[ch & 15U][note & 127U];
    if (!*count) return;
    if (--*count == 0) send_all((uint8_t)(0x80U | ch), (uint8_t)note, 0);
}

SEQ37_SMALL void seq37_poll(void)
{
    flush_retries();
    if (release_clock && !seq37_running()) {
        release_clock = 0;
        seq37_engaged = 0;
    }
    /* Bounded work per control iteration; the ring holds the rest. */
    for (unsigned n = 0; n < SEQ37_QUEUE; ++n) {
        uint32_t event = seq37_pop();
        if (!event) break;
        unsigned status = event & 0xffU, note = (event >> 8) & 127U, velocity = (event >> 16) & 127U;
        if (status >= 0xf8U || status == 0xfaU || status == 0xfcU) {
            const uint8_t message = (uint8_t)status;
            unsigned ports = out_ports();
            for (unsigned p = 0; p < 3; ++p)
                if (ports & (1U << p)) (void)fm1_midi_send_port(p, &message, 1);
        }
        else if ((status & 0xf0U) == 0x90U) note_on(status & 15U, note, velocity);
        else if ((status & 0xf0U) == 0x80U) note_off(status & 15U, note);
    }
}

SEQ37_SMALL static void live_release(unsigned key)
{
    if (key >= KEYS || !(live[key] & 0xffU)) return;
    note_off(live[key] >> 8, (live[key] & 0xffU) - 1U);
    live[key] = NO_NOTE;
    if (live_count) --live_count;
}

SEQ37_SMALL static void add_note(struct seq37_step *s, unsigned note, unsigned velocity)
{
    for (unsigned i = 0; i < s->count; ++i)
        if (s->note[i] == note) { s->velocity[i] = (uint8_t)velocity; return; }
    if (s->count >= SEQ37_NOTES) return;
    s->note[s->count] = (uint8_t)note;
    s->velocity[s->count] = (uint8_t)velocity;
    ++s->count;
}

SEQ37_SMALL static void key_down(unsigned key, unsigned velocity)
{
    int value = 48 + (int)key + 12 * octave;
    if (value < 0 || value > 127) return;
    unsigned note = (unsigned)value, ch = seq37_channel();
    live_release(key);
    note_on(ch, note, velocity);
    live[key] = (uint16_t)((note + 1U) | (ch << 8));
    /* A new chord starts when no other key is down. */
    if (!live_count) { last_chord.count = 0; last_chord.on = 1; }
    add_note(&last_chord, note, velocity);
    ++live_count;
    for (unsigned pad = 0; pad < SEQ37_STEPS; ++pad) {
        if (!(held_pads & (1U << pad))) continue;
        struct seq37_step s;
        seq37_step_read(pad, &s);
        if (!(written_pads & (1U << pad))) { s.count = 0; written_pads |= (uint16_t)(1U << pad); }
        s.on = 1;
        add_note(&s, note, velocity);
        seq37_step_write(pad, &s);
    }
}

SEQ37_SMALL static void pad_down(unsigned pad)
{
    held_pads |= (uint16_t)(1U << pad);
    cursor = (uint8_t)pad;
    if (shift) {
        struct seq37_step empty;
        memset(&empty, 0, sizeof empty);
        seq37_step_write(pad, &empty);
        written_pads |= (uint16_t)(1U << pad); /* release must not toggle */
    }
}
SEQ37_SMALL static void pad_up(unsigned pad)
{
    unsigned bit = 1U << pad;
    if (!(held_pads & bit)) return;
    held_pads &= (uint16_t)~bit;
    if (written_pads & bit) { written_pads &= (uint16_t)~bit; return; }
    struct seq37_step s;
    seq37_step_read(pad, &s);
    if (s.on) seq37_step_enable(pad, 0);
    else if (s.count) seq37_step_enable(pad, 1);
    else seq37_step_write(pad, &last_chord);
}

SEQ37_SMALL static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
SEQ37_SMALL static void encoder(unsigned id, int delta)
{
    struct seq37_step s;
    switch (id) {
    case 0: seq37_tempo_set((unsigned)clamp((int)seq37_tempo() + delta * (shift ? 1 : 10),
                                            SEQ37_TEMPO_MIN, SEQ37_TEMPO_MAX)); break;
    case 1: seq37_gate_set((unsigned)clamp((int)seq37_gate() + delta * (shift ? 1 : 5), 1, 100)); break;
    case 2: seq37_channel_set((unsigned)clamp((int)seq37_channel() + delta, 0, 15)); break;
    case 3: seq37_length_set((unsigned)clamp((int)seq37_length() + delta, 1, SEQ37_STEPS)); break;
    case 4:
        seq37_step_read(cursor, &s);
        for (unsigned i = 0; i < s.count; ++i)
            s.velocity[i] = (uint8_t)clamp(s.velocity[i] + delta, 1, 127);
        seq37_step_write(cursor, &s);
        break;
    case 5: {
        seq37_step_read(cursor, &s);
        int move = delta * (shift ? 12 : 1);
        for (unsigned i = 0; i < s.count; ++i)
            if (s.note[i] + move < 0 || s.note[i] + move > 127) return;
        for (unsigned i = 0; i < s.count; ++i) s.note[i] = (uint8_t)(s.note[i] + move);
        seq37_step_write(cursor, &s);
        break;
    }
    default: break;
    }
}

SEQ37_SMALL static void enter(void)
{
    /* Release everything the stock panel holds, then stop its transport so
     * only SEQ37 drives the MIDI outputs. The pattern of the stock project
     * is left untouched. */
    swallow_play = 1;
    smk37_controls_release();
    fm1_engine_pause();
    fm1_engine_stop();
    fm1_engine_resume();
    groove_midi_poll();
    shift = 1; /* still physically held */
    held_pads = written_pads = 0;
    active = 1;
    seq37_engaged = 1; /* mute the stock clock; SEQ37 sends its own */
}
SEQ37_SMALL static void leave(void)
{
    seq37_stop();
    /* Keys still held keep sounding; their note-offs follow the physical
     * releases, which SEQ37 keeps taking after it has left (see below). */
    held_pads = written_pads = 0;
    active = 0;
    swallow_play = 1;
    /* Hand the clock back once the stop (and its FC) has been processed. */
    release_clock = 1;
}

SEQ37_SMALL int seq37_control_event(unsigned kind, unsigned id, int value)
{
    if (kind == SMK37_BUTTON && id == BUTTON_SHIFT) {
        shift = value != 0;
        return active;
    }
    if (kind == SMK37_BUTTON && id == BUTTON_PLAY) {
        if (!value && swallow_play) { swallow_play = 0; return 1; }
        if (value && shift) {
            if (active) leave(); else enter();
            return 1;
        }
        if (!active) return 0;
        if (value) { if (seq37_running()) seq37_stop(); else seq37_start(); }
        return 1;
    }
    if (!active) {
        /* A key held across the exit is still ours until it is released. */
        if (kind == SMK37_KEY && !value && id < KEYS && (live[id] & 0xffU)) { live_release(id); return 1; }
        return 0;
    }
    switch (kind) {
    case SMK37_KEY:
        if (id < KEYS) { if (value) key_down(id, (unsigned)value); else live_release(id); }
        return 1;
    case SMK37_PAD:
        if (id < SEQ37_STEPS) { if (value) pad_down(id); else pad_up(id); }
        return 1;
    case SMK37_ENCODER:
        if (id == ENCODER_MASTER) return 0;
        encoder(id, value);
        return 1;
    case SMK37_BUTTON:
        if (value && id == BUTTON_OCT_DOWN && octave > -3) --octave;
        if (value && id == BUTTON_OCT_UP && octave < 3) ++octave;
        return 1;
    default:
        return 1; /* pressure, faders, wheels and pedal are unused for now */
    }
}

SEQ37_SMALL unsigned seq37_active(void) { return active; }

SEQ37_SMALL uint32_t seq37_pad_color(unsigned pad)
{
    if (pad >= SEQ37_STEPS) return 0;
    struct seq37_step s;
    seq37_step_read(pad, &s);
    unsigned length = seq37_length();
    if (seq37_running() && pad == seq37_play_step()) return 0x303030;
    if (held_pads & (1U << pad)) return 0x302008;
    if (pad >= length) return 0x000000;
    unsigned filled = s.count != 0;
    if (pad == cursor) return s.on && filled ? 0x0c3018 : 0x040a20;
    if (s.on && filled) return 0x083008;
    if (filled) return 0x020802;
    return 0x020204;
}

SEQ37_SMALL void seq37_view(struct seq37_view *v)
{
    if (!v) return;
    memset(v, 0, sizeof *v);
    v->running = (uint8_t)seq37_running();
    v->play_step = (uint8_t)seq37_play_step();
    v->cursor = cursor;
    v->length = (uint8_t)seq37_length();
    v->channel = (uint8_t)seq37_channel();
    v->gate = (uint8_t)seq37_gate();
    v->octave = (uint8_t)(octave + 3);
    v->shift = shift;
    v->tempo = (uint16_t)seq37_tempo();
    v->held_pads = held_pads;
    for (unsigned i = 0; i < SEQ37_STEPS; ++i) seq37_step_read(i, &v->step[i]);
    v->cursor_velocity = v->step[cursor].count ? v->step[cursor].velocity[0] : 0;
    v->lost = seq37_lost();
}

SEQ37_SMALL void seq37_init(void)
{
    seq37_core_init();
    active = shift = swallow_play = cursor = release_clock = 0;
    octave = 0;
    held_pads = written_pads = 0;
    memset(live, 0, sizeof live);
    live_count = 0;
    memset(&last_chord, 0, sizeof last_chord);
    last_chord.on = 1; last_chord.count = 1; last_chord.note[0] = 60; last_chord.velocity[0] = 100;
    memset(sounding, 0, sizeof sounding);
    memset(retries, 0, sizeof retries);
}
