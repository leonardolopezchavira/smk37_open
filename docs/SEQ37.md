# SEQ37: external MIDI step sequencer mode

SEQ37 turns the SMK-37 PRO into a step sequencer for external synths, in
the spirit of a four-track hardware keyboard sequencer. It is an original
implementation: no third-party sequencer code or assets are used, and a
published user manual serves only as a behaviour reference.

This is **Milestone 1**: one track, one 16-step pattern, up to 16 notes per
step, sent with MIDI clock to every MIDI output (USB, Bluetooth and the TRS
jack). The stock SMK37 OPEN instrument is still in the firmware and comes
back when you leave the mode.

## Controls

**KNOB BANK + PLAY** enters SEQ37 and leaves it again. KNOB BANK is the
top-left panel button; SMK37 OPEN's code and simulator call it SHIFT, so
"SHIFT" below always means KNOB BANK.

| Control | In SEQ37 |
| --- | --- |
| PLAY | Start from step 1 / stop |
| Pad tap | Step on or off. An empty step is filled with the last chord you played (C4 until you play one) |
| Hold pad + play keys | Writes the keys into that step as a chord, with their velocities. Hold several pads to write them together |
| KNOB BANK + pad | Clear the step |
| Keys | Play live on the sequencer's MIDI channel. Keys you hold while leaving SEQ37 keep sounding until you release them |
| OCT − / OCT + | Keyboard octave (−3 to +3) |
| Encoder 1 | Tempo, 1 BPM per detent (hold KNOB BANK: 0.1 BPM), 30 to 300 BPM |
| Encoder 2 | Gate length, 5 % per detent (hold KNOB BANK: 1 %) |
| Encoder 3 | MIDI channel 1 to 16 |
| Encoder 4 | Pattern length 1 to 16 steps |
| Encoder 5 | Velocity of the selected step (the last pad you touched) |
| Encoder 6 | Transpose the selected step by a semitone (hold KNOB BANK: an octave) |
| Encoder 8 | MASTER volume, unchanged |

Encoders are numbered left to right. Faders, wheels, the pedal and pad
pressure do nothing in this milestone.

The screen shows tempo, channel, gate, length and octave, the 16 steps as
two rows matching the pads, and the notes of the selected step. Pad colours:
green = step on, dim green = off but holding notes, white = playhead,
amber = held, blue tint = selected step, dark = beyond the pattern length.

MIDI clock: while SEQ37 is engaged it sends Start, 24 PPQN clock and Stop
itself, and the stock instrument's clock output is muted so an external
synth follows only one tempo. The stock clock returns when you leave.

## How it fits into SMK37 OPEN

| File | Role |
| --- | --- |
| `app/seq37/seq37_core.c` | Clock, pattern playback and note bookkeeping. `seq37_render()` runs in the audio interrupt (`FM1_AUDIO_CODE`, RAM only, no libc or SDK calls) |
| `app/seq37/seq37_app.c` | Panel mode, live keys, and MIDI delivery from the control task with per-note ownership and note-off retry |
| `app/seq37/seq37_screen.inc` | LCD page, included by `app/screen.c` to share its band painter and font |
| `app/board/audio.c` | Calls `seq37_render()` once per accepted audio block |
| `app/smk37_controls.c` | Gives SEQ37 every physical event first; pad colours |
| `app/midi_router.c` | Drains SEQ37's queue on every MIDI poll; mutes the stock clock while engaged |
| `web/engine/Simulator.c` | Same hooks for the browser preview and host tests |

The clock is a phase accumulator at 96 PPQN advanced by whole 128-frame
blocks, so step and clock timing is exact on average and quantised to one
block (2.9 ms). Notes leave the device when the control task next polls
MIDI, as the stock sequencer's do.

Flash: the firmware image has a fixed size limit (`sdk/Package.cs`) and the
stock build sits just under it. To make room, SEQ37 code is built for size
and the built-in DX7 factory voices are reduced to group A (32 voices,
`tools/Pack-Factory.py --voices 32`). Groups B to D repeat group A unless you
save your own banks there from the workbench. Net, the image is a little
smaller than stock.

RAM added: about 5 KiB of static data. No Flash storage is used yet, so the
pattern is lost at power-off.

## Tests (Linux or macOS, clang)

```sh
tests/seq37/run.sh [screenshot-directory]
```

* `core_test` checks onset timing over four bars, gate length, pattern
  length, 16-note chords, channel changes while notes sound, 100 % gate
  retriggers, MIDI clock rate, stop, and recovery from a full event queue.
* `sim_test` builds the whole application on the browser platform layer
  and drives it with physical SMK37 events: entering and leaving the mode,
  writing steps from pads and keys, encoders, two bars of playback on all
  three ports, clock hand-over, and the stock keyboard afterwards. With a
  directory argument it also writes LCD screenshots as `.ppm` files.

## Building and testing on the device (Windows)

Build exactly as the main README describes (JieLi 2.5.3 toolchain):

```powershell
$env:FM1_PI32_TOOLCHAIN = 'C:\JL\pi32'
.\sdk\Build.ps1 -Model pro -FirmwareOnly -Toolchain 'C:\JL\pi32'
```

To flash, build the offline workbench, open
`build\official-web\pro\SMK37-Open-Source.html` in Chrome or Edge and use
**Device update**. `FM1_SOURCE_URL` must point to an HTTPS archive of this
exact source, for example your fork's branch archive:

```powershell
$env:FM1_SOURCE_URL = 'https://github.com/<you>/smk37_open/archive/refs/heads/<branch>.zip'
.\build.bat pro --package
```

Back up projects, voices and samples first, as for any update.

**M-Flasher and boot mode (2026-12-03).** Flashing
`build\pro\generated\SMK37_PRO_OPEN.fwsc` with M-Flasher works, including
the first migration from stock V16. But the package rewrites the whole Flash
from address 0, including the boot program, so it replaces M-Flasher's
m-bootloader (SEQ REC / SEQ PLAY at power-on). Afterwards M-Flasher no longer
sees the keyboard; update or restore through the updater page above
(**Restore factory V16** brings back stock, then reinstall m-bootloader).
Every build replaces that page with a "Build incomplete" placeholder until a
`--package` build with `FM1_SOURCE_URL` set finishes. If Chrome freezes at
"Waiting for the update device to reconnect", the keyboard is already in its
update loader: end Chrome, reopen the page, Connect, confirm the model, and
the update resumes.

**Boot-safe file (experimental, not yet tested on hardware).**
`python tools/Make-BootSafe.py build\pro\generated\SMK37_PRO_OPEN.fwsc`
checks the package and writes `SMK37_PRO_OPEN_APP_AT_0x4000.bin`: the
firmware without its first 16 KiB (boot program and boot settings). Written
at Flash address 0x4000 with a raw Flash tool, it updates the application and
leaves an installed bootloader such as m-bootloader in place. The boot
settings left in place are then V16's, which differ from Open's only in
power-rail and debug-UART entries (VDDIO, DVDD, DCDC14 / UTBD, VLVD).

### First-build checks

1. The build passes its own checks (`build\pro\firmware-report.json` has
   `"passed": true`).
2. `seq37_render` is in internal SRAM (address between `0x01c00000` and
   `0x01c80000`):
   `& "$env:FM1_PI32_TOOLCHAIN\bin\llvm-nm.exe" build\pro\sdk.elf | findstr seq37_render`
3. Note `runtime_heap_bytes` and the `.bss` section size in
   `firmware-report.json`, to compare with the stock build.

### Hardware checks

All six passed on an SMK-37 PRO on 2026-12-03.


1. KNOB BANK + PLAY shows the SEQ37 page and the pads turn dark blue/grey.
2. Tap pads 1, 5, 9, 13, connect a synth over USB or the TRS jack, press
   PLAY: four C4 notes per bar on channel 1.
3. Hold pad 5 and play a chord: the pad and screen show it, and it plays.
4. A synth or DAW synced to MIDI clock follows encoder 1.
5. Leave with KNOB BANK + PLAY while holding keys: the sequence stops, held keys sound until released, nothing hangs, and the stock instrument works.
6. Let it play for a few minutes. If you hear hiccups, note whether they
   line up with the stock project autosave.

## Next milestones

Pattern storage in Flash, step recording with REC, ties and per-step gate,
32/64 steps with pages, then the remaining tracks, drum track and arpeggiator.
