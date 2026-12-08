# Granulist: specification

## What it is

A granular drone machine in 13EDO. One sound, built into the firmware from `samples/*.wav`, is read by up to 24
grains at once. The 27 keys latch as in Thirteen (one voice each, step `k − 13 + 13 × OCT`, C4 = 261.63 Hz = the
sound at its recorded pitch on the middle key); a voice makes no sound of its own but sets which pitches the grains
take and, with its fade, how loud they are. A shared low-pass with an LFO, a plate reverb, the random player.

## The sound in the firmware

`tools/gen_sample.py SAMPLES_DIR OUT.h` (run by the build) takes the first `.wav` by name: PCM 8/16/24/32-bit, float
32/64, WAVE_FORMAT_EXTENSIBLE; channels mixed to mono. It removes DC (the mean, then a 5 Hz high-pass), resamples to
11025 Hz (windowed sinc, 64 phases, 16 taps a side, cut-off 4.9 kHz), normalises to 0.98 and stores μ-law (μ = 255)
bytes, at most 420000 (~38 s; longer is cut). `build/gen/sample_data.h`: SMP_RATE, SMP_N, SMP_NAME, MULAW[256], SMP[].
`samples/inside.wav` (34.5 s) gives 380416 bytes.

## Controls

| Control | Function |
| --- | --- |
| Key k (0..26) | Toggle the voice on step `k − 13 + 13 × OCT`. Latched: fades in (FADE), stays. Again: fades out |
| KNOB 1, 2 (MAIN) | START, END: 0..100 % of the sound, 0.5 % a detent, shown in seconds. END below START: the same part. At least 256 source samples (23 ms) |
| KNOB 3 (MAIN) | SIZE: 10, 20, 30, 50, 75, 100, 150, 200, 300, 400, 500, 750, 1000 ms |
| KNOB 4 (MAIN) | DENSITY: 1..16 grains overlapping (a new grain every SIZE / DENSITY) |
| ALGORITHM | SCAN: FROZEN, 1, 2, 3, 5, 7, 10, 15, 20, 30, 50, 75, 100, 150, 200 % of real time |
| SELECT | Fade time: 0.10 .. 60 s (Thirteen's table) |
| PRESETS | Low-pass cutoff: 40 Hz × 500^(i / 100), i = 0..99; 100: OPEN. Used while the LFO is OFF |
| ENV | Toggles the GRAIN page: KNOB 1 JITTER 0..100 % (2 a detent), KNOB 2 SPREAD 0..100 % (5), KNOB 3 REVERSE 0..100 % (5), KNOB 4 DETUNE 0..100 cents (2) |
| FX | Toggles the reverb page: REVERB, DECAY, TONE, PRE (as Thirteen) |
| LFO | Toggles the filter LFO page: RATE, LOW, HIGH, SHAPE (as Thirteen) |
| PLAY, EDIT | The random player and its two pages (as Thirteen v1.5) |
| OCT− / OCT+ | −2..+2 octaves for new keys |
| HOME | All keys off, the player stopped |
| SAVE | Tap: save. Hold 0.5 s: the defaults (not saved) |
| MASTER | Output level |
| SEL, ARP, GLO, SEQ, REC | Unused |
| OCT− + OCT+ held 5 s | Reserved by the platform (boot mode, recovery) |

## The screen

As Thirteen's: the band (name, OCT, keys latched, CPU), the 13-step circle, the values on the right (FADE, SCAN,
FILTER), four bars below for the current page (on MAIN a marker on START's bar: the reading position), the status
strip.

## The grains

- A grain: a start position (Q12 source samples), an increment (C4: 1024 = a quarter source sample an output sample,
  11025 / 44100), a Hann window over SIZE (a 256-entry table, interpolated phase), a level, a pan. Reads interpolate
  linearly between two decoded μ-law samples. Never outside the sound: a grain's whole travel is checked before it
  starts (tests: the extremes under ASan).
- Spawning, in the audio ISR: one every SIZE / DENSITY output samples, at most 4 a block, while fewer than the cap
  (24) sound. Its voice: a random one among those sounding; its pitch: that voice's step (STEP_RATIO, 2^(k/13), ±39),
  plus a random DETUNE; its level: the voice's envelope squared × 1/sqrt(DENSITY); backwards with probability
  REVERSE; its start: the reading position ± a random JITTER % of half the part, wrapped into START..END; its pan: a
  random place within SPREAD of the middle.
- The reading position moves SCAN % of real time and wraps from END to START.
- Load shedding: above 80 % audio load the cap drops by 4 (not below 4; the status strip says so); every 2 s after,
  one more, up to 24.
- Nothing latched: no grains, exact silence (after the reverb's tail). app_audio_stop silences at once.
- Then the filter (with its LFO), the reverb, the MASTER pot and a soft limiter, as in Thirteen.

## The random player

Thirteen v1.5's (player.c): it latches and releases keys (voices), so it picks the grains' pitches.

## What is stored

One record (store slot 33, APP_ID 0x6A7A0C13, record version 1): START, END, SIZE, DENSITY, SCAN, JITTER, SPREAD,
REVERSE, DETUNE, the fade, the filter, the octave, the reverb, the filter LFO, the player. Every value clamped on
load; another app's record (Thirteen's in slot 34 is separate anyway) gives the defaults: the whole sound, 100 ms,
× 4, SCAN 5 %, JITTER 10, SPREAD 50, REVERSE 0, DETUNE 0, fade 4 s, reverb 30 %. Latched keys are not stored.

## MIDI

None: MIDI in is read and dropped. The USB product name is "Granulist FM-1".

## Ideas, later

- Loading a sound over USB instead of building it in (the store or a flash area of its own).
- Several sounds, chosen on the screen; a per-key sound.
- Grain shapes other than Hann; a freeze button; other EDOs.

## Milestones

1. v0.1: the grains from one built-in sound, the latched keys in 13EDO, MAIN and GRAIN pages, filter, reverb,
   player, the settings record (this).
2. Hardware check: the level, the CPU load at DENSITY 16 with 1 s grains and every key, the feel of the encoders.
