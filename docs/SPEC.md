# Granulist: specification

## What it is

A granular drone machine in 13EDO. A sound, built into the firmware from `samples/` (WAV, AIFF), is read by up to 48
grains at once (several sounds: one chosen at a time). The 27 keys latch as in Thirteen (one voice each, step `k − 13 + 13 × OCT`, C4 = 261.63 Hz = the
sound at its recorded pitch on the middle key); a voice makes no sound of its own but sets which pitches the grains
take and, with its fade, how loud they are. A shared low-pass with an LFO, a plate reverb, the random player.

## The sounds in the firmware

`tools/gen_sample.py SAMPLES_DIR OUT.h` (run by the build) takes every `.wav`, `.aif`, `.aiff`, `.aifc` there, in order
of name, at most 8: WAV PCM 8/16/24/32-bit, float 32/64, WAVE_FORMAT_EXTENSIBLE; AIFF PCM, AIFF-C NONE/twos/sowt/
fl32/fl64; channels mixed to mono. Each on its own: DC removed (the mean, then a 5 Hz high-pass), resampled to 11025
Hz (windowed sinc, 64 phases, 16 taps a side, cut-off 4.9 kHz), normalised to 0.98, μ-law (μ = 255) bytes; shorter
than 512 samples: padded. All of them one after the other in SMP[], at most 490000 bytes together (44.4 s; the image
is 581 564 B at most, the app and platform ~85 KB): a file that does not fit is cut, the ones after it left out, with
a line in the build's output. Per sound: SMP_OFF, SMP_LEN, SMP_NAME (12 characters), SMP_SRC_MS, SMP_OVER (1024 peak
bins for the waveform). Now: `DX100_Deep2.aif` (2.3 s), `DX100_Gurgel1.aif` (3.6 s), `DX100_Hoelle.aif` (8.6 s):
159488 bytes, 14.5 s. The host test uses its own fixed sounds, `tests/samples/` (an older DX100_Deep2.aif, 9.3 s, and
inside.wav, 34.5 s: 43.8 s, near the limit), so samples/ can change freely.

## Controls

| Control | Function |
| --- | --- |
| Key k (0..26) | Toggle the voice on step `k − 13 + 13 × OCT`. Latched: fades in (FADE), stays. Again: fades out |
| KNOB 1 (MAIN) | SIZE: 10, 20, 30, 50, 75, 100, 150, 200, 300, 400, 500, 750, 1000 ms |
| KNOB 2 (MAIN) | DENSITY: 1..48 grains overlapping (a new grain every SIZE / DENSITY) |
| KNOB 3 (MAIN) | JITTER 0..100 % (2 a detent) |
| KNOB 4 (MAIN) | SPREAD 0..100 % (5 a detent) |
| ALGORITHM | SCAN: FROZEN, 1, 2, 3, 5, 7, 10, 15, 20, 30, 50, 75, 100, 150, 200 % of real time |
| SELECT | Fade time: 0.10 .. 60 s (Thirteen's table) |
| PRESETS | Low-pass cutoff: 40 Hz × 500^(i / 100), i = 0..99; 100: OPEN. Used while the LFO is OFF |
| SEL (B_SCL) | Toggles the WAVE page (SEL LED lit): KNOB 1 START, KNOB 2 END (of the chosen sound, each sound its own; END below START: the same part, at least 256 samples, 23 ms; 1/120 of the view a detent, at least a sample), KNOB 3 ZOOM (1, 2, 4 .. 256x: the view the sound's length / 2^ZOOM, at least 240 samples, centred on the marker turned last and kept inside the sound; not stored), KNOB 4 SOUND (1 .. the number of sounds) |
| ENV | Toggles the GRAIN page: KNOB 1 REVERSE 0..100 % (5 a detent), KNOB 2 DETUNE 0..100 cents (2), KNOB 3 unused, KNOB 4 SHAPE (SOFT, FLAT, PERC, SWELL) |
| FX | Toggles the reverb page: REVERB, DECAY, TONE, PRE (as Thirteen) |
| LFO | Toggles the filter LFO page: RATE, LOW, HIGH, SHAPE (as Thirteen) |
| PLAY, EDIT | The random player and its two pages (as Thirteen v1.5) |
| OCT− / OCT+ | −2..+2 octaves for new keys |
| HOME | All keys off, the player stopped |
| SAVE | Tap: save. Hold 0.5 s: the defaults (not saved) |
| MASTER | Output level |
| ARP, GLO, SEQ, REC | Unused |
| OCT− + OCT+ held 5 s | Reserved by the platform (boot mode, recovery) |

## The screen

As Thirteen's: the band (name, OCT, keys latched, CPU), the 13-step circle, the values on the right (FADE, SCAN,
FILTER), four bars below for the current page, the status
strip. The WAVE page puts a waveform in place of the circle and the values (240 x 98): the sound's name, "n/m", the
zoom; one column per 1/240 of the view, its peak (from the 1024 overview bins while a column covers two or more,
else from the sound itself, at most ~32 reads a column, computed only when the view changes), lit amber between START
and END, dim outside; START and END as lines marked S and E (the one turned last white). Below (240 x 22): the reading
position as a mark on a line, the view's two ends in seconds (milliseconds from 8x). The mark moves 8 times a second
at most and redraws only that strip.

## The grains

- A grain: a start position (Q12 source samples), an increment (C4: 1024 = a quarter source sample an output sample,
  11025 / 44100), a window over SIZE (SHAPE when it begins, 257-entry tables WIN, tools/gen_tables.py: SOFT a Hann; FLAT a raised
  cosine over the first and last 15 %, flat between; PERC a raised cosine up in 4 %, then (1 - u)^2 down; SWELL PERC
  backwards), a level, a pan. Reads interpolate
  linearly between two decoded μ-law samples. Never outside the sound: a grain's whole travel is checked before it
  starts (tests: the extremes under ASan).
- Spawning, in the audio ISR: one every SIZE / DENSITY output samples, at most 4 a block, while fewer than the cap
  (48) sound. Its voice: a random one among those sounding; its pitch: that voice's step (STEP_RATIO, 2^(k/13), ±39),
  plus a random DETUNE; its level: the voice's envelope squared × 1/sqrt(DENSITY); backwards with probability
  REVERSE; its start: the reading position ± a random JITTER % of half the part, wrapped into START..END; its pan: a
  random place within SPREAD of the middle.
- The reading position moves SCAN % of real time and wraps from END to START. Another sound chosen: it starts at
  that sound's START; grains already sounding finish in the old one (a short crossfade by themselves). No grain ever
  reads outside its own sound (the travel is checked against the sound's bounds, tested at both ends of each).
- Load shedding: above 80 % audio load the cap drops by 4 (not below 4; the status strip says so); every 2 s after,
  one more, up to 48.
- Nothing latched: no grains, exact silence (after the reverb's tail). app_audio_stop silences at once.
- Then the filter (with its LFO), the reverb, the MASTER pot and a soft limiter, as in Thirteen.

## The random player

Thirteen v1.5's (player.c): it latches and releases keys (voices), so it picks the grains' pitches.

## What is stored

One record (store slot 33, APP_ID 0x6A7A0C13). Record version 1 (v1.0): START, END (0.1 % of its one sound), SIZE, DENSITY, SCAN, JITTER, SPREAD,
REVERSE, DETUNE, the fade, the filter, the octave, the reverb, the filter LFO, the player. Version 3 (v1.2) appends SHAPE. Version 2 (v1.1) appends
the chosen sound and START, END of 8 sounds in samples (a version 1 record's START, END become sound 1's; the old
fields stay, unused). The sounds are kept by their place in name order: adding a file before another moves its
settings to a neighbour. Every value clamped on
load; another app's record (Thirteen's in slot 34 is separate anyway) gives the defaults: the whole sound, 100 ms,
× 4, SCAN 5 %, JITTER 10, SPREAD 50, REVERSE 0, DETUNE 0, fade 4 s, reverb 30 %. Latched keys are not stored.

## MIDI

None: MIDI in is read and dropped. The USB product name is "Granulist FM-1".

## Ideas, later

- Loading a sound over USB instead of building it in (the store or a flash area of its own).
- A per-key sound.
- A freeze button; other EDOs; something for the GRAIN page's KNOB 3.

## Milestones

1. v0.1: the grains from one built-in sound, the latched keys in 13EDO, MAIN and GRAIN pages, filter, reverb,
   player, the settings record (this).
2. v1.1: several sounds (WAV and AIFF), the WAVE page on SEL (waveform, zoom to 256x, the sound's choice), START
   and END per sound.
3. v1.2: START, END only on the WAVE page; MAIN = SIZE, DENSITY, JITTER, SPREAD; GRAIN = REVERSE, DETUNE, SHAPE;
   DENSITY up to 48 (48 grains); record version 3 (SHAPE).
4. Hardware check: the level, the CPU load at DENSITY 48 with 1 s grains and every key, the feel of the encoders.
