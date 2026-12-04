/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SEQ37: an external MIDI step sequencer mode for the SMK-37 PRO.
 *
 * Milestone 1 scope: one track, one 16-step pattern, up to 16 notes per
 * step, sent to every MIDI output port. The stock instrument stays linked
 * and keeps running underneath; SEQ37 only takes over the panel while its
 * mode is active (SHIFT + PLAY toggles it).
 *
 * Contexts:
 *  - seq37_render() runs in the audio interrupt once per FM1_BLOCK_FRAMES
 *    block. It only touches RAM, calls nothing outside this module and
 *    never blocks, so it stays safe while Flash is being programmed.
 *  - Everything else belongs to the control task.
 *  - The audio side publishes MIDI events into a single-producer,
 *    single-consumer ring that seq37_poll() drains on the control task. */
#ifndef SEQ37_H
#define SEQ37_H
#include <stdint.h>
#include "fm1.h"
#include "fm1_block.h"

/* The firmware image is close to its fixed Flash limit, so SEQ37 code is
 * optimised for size (the same attribute the stock app uses). */
#define SEQ37_SMALL __attribute__((minsize))

enum {
    SEQ37_STEPS = 16,           /* steps per pattern (milestone 1) */
    SEQ37_NOTES = 16,           /* notes per step */
    SEQ37_PPQN = 96,            /* internal clock resolution */
    SEQ37_STEP_TICKS = SEQ37_PPQN / 4, /* one sixteenth note */
    SEQ37_ACTIVE = 48,          /* sounding sequencer notes */
    SEQ37_QUEUE = 256,          /* audio -> control MIDI events */
    SEQ37_TEMPO_MIN = 300,      /* tenths of BPM */
    SEQ37_TEMPO_MAX = 3000
};

struct seq37_step {
    uint8_t on;                  /* step enabled; notes are kept while off */
    uint8_t count;               /* valid entries in note/velocity */
    uint8_t note[SEQ37_NOTES];
    uint8_t velocity[SEQ37_NOTES];
};

/* ---- Engine core (seq37_core.c) ---------------------------------------- */
void seq37_core_init(void);
/* Audio interrupt: advance the clock by `frames` samples at FM1_SAMPLE_RATE. */
FM1_AUDIO_CODE void seq37_render(unsigned frames);
/* Control task. Requests take effect at the start of the next render. */
void seq37_start(void);
void seq37_stop(void);
unsigned seq37_running(void);
unsigned seq37_play_step(void);       /* step that last triggered */
void seq37_tempo_set(unsigned tenths);/* clamped to the limits above */
unsigned seq37_tempo(void);
void seq37_gate_set(unsigned percent);/* 1..100 % of a step */
unsigned seq37_gate(void);
void seq37_length_set(unsigned steps);/* 1..SEQ37_STEPS */
unsigned seq37_length(void);
void seq37_channel_set(unsigned channel); /* 0..15 */
unsigned seq37_channel(void);
/* Step editing. A partially written chord can never leave a note stuck:
 * note-offs always use the pitch and channel that were actually sent. */
void seq37_step_read(unsigned step, struct seq37_step *out);
void seq37_step_write(unsigned step, const struct seq37_step *in);
void seq37_step_enable(unsigned step, unsigned on);
/* Pop one queued event: status | data1 << 8 | data2 << 16. 0 when empty. */
uint32_t seq37_pop(void);
uint32_t seq37_lost(void);            /* events dropped because the ring was full */
/* MIDI clock: 24 PPQN Clock while running, Start (FA) and Stop (FC).
 * While SEQ37 is engaged the stock instrument's clock/transport output is
 * muted (midi_router.c reads this flag from the audio interrupt), so an
 * external synth follows exactly one tempo. */
void seq37_clock_out_set(unsigned on);
unsigned seq37_clock_out(void);
extern volatile uint8_t seq37_engaged;

/* ---- Panel mode (seq37_app.c) ------------------------------------------ */
void seq37_init(void);
unsigned seq37_active(void);
/* Called first for every physical SMK37 control event (smk37_controls.h
 * kinds). Returns nonzero when SEQ37 consumed it. */
int seq37_control_event(unsigned kind, unsigned id, int value);
/* Control task: deliver queued MIDI. Called from groove_midi_poll(). */
void seq37_poll(void);
/* Pad colour (0xRRGGBB) while the mode is active. */
uint32_t seq37_pad_color(unsigned pad);

/* Screen snapshot for the LCD page in screen.c. */
struct seq37_view {
    uint8_t running, play_step, cursor, length, channel, gate, octave, shift;
    uint16_t tempo, held_pads;
    uint8_t cursor_velocity;
    struct seq37_step step[SEQ37_STEPS];
    uint32_t lost;
};
void seq37_view(struct seq37_view *out);
#endif
