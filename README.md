# Granulist

A granular drone machine in **13EDO** for the **M-VAVE FM-1** pocket synthesizer. Up to eight recorded sounds live in
the firmware; up to 48 grains read the one you choose, each a short slice with a soft, flat or percussive envelope, pitched by the keys you have latched.
Tap a key and its grains fade in and keep sounding; tap it again and they fade out. Choose the part of the sound
(START, END, on the waveform), how long and how many the grains are, how fast the reading position moves through it (SCAN, from
frozen to twice real time), and how much they scatter in time, space, direction and pitch. With the low-pass and its
LFO, the plate reverb and the random player from Thirteen.

Custom firmware, version 0.1. The full description: [docs/SPEC.md](docs/SPEC.md).

## The sounds in the firmware

Put WAV or AIFF files in `samples/` (any rate, 8/16/24/32-bit or float, mono or stereo) and build:
`tools/gen_sample.py` takes up to eight, in order of name, removes DC, mixes each to mono, resamples it to 11025 Hz,
normalises it and stores it as 8-bit μ-law. Nothing to convert by hand. All of them together can be about **44 s**
(the room the firmware image leaves); a file that does not fit is cut, and the build says so. Played at C4 a grain
reads a sound at its recorded pitch.

## Tuning

C4 = 261.63 Hz is the sound as recorded, on the middle key; every key is one 13EDO step (≈ 92.3 cents), so the
leftmost and rightmost keys play the sound an octave lower and higher. OCT− / OCT+ move new keys by whole octaves,
±2 (from 1/8 to 8 × the speed).

## Playing it

| Control | What it does |
| --- | --- |
| **Keys** | Tap: the key latches (its grains fade in). Tap again: they fade out. A grain takes the pitch of one of the latched keys at random |
| **KNOB 1** | SIZE: each grain 10 ms … 1 s |
| **KNOB 2** | DENSITY: grains overlapping, 1–48 (more, each quieter) |
| **KNOB 3** | JITTER: grains start up to ± that much of half the part away from the reading position |
| **KNOB 4** | SPREAD: the stereo scatter |
| **ALGORITHM** | SCAN: how fast the reading position moves through START…END, FROZEN or 1–200 % of real time (it wraps at END) |
| **SELECT** | Fade time, in and out: 0.10 s … 60 s |
| **PRESETS** | Low-pass filter, 40 Hz … 20 kHz, or OPEN |
| **SEL** | The WAVE page: the chosen sound's waveform over the whole screen, START..END lit, the reading position below it. KNOB 1 START and KNOB 2 END (a detent moves 1/120 of the view: finer as you zoom in), KNOB 3 ZOOM (1x … 256x, around the marker you turned last; zoomed in, the times show milliseconds), KNOB 4 SOUND (which file the grains read; each keeps its own START and END). SEL again: back |
| **ENV** | The grain page: KNOB 1 REVERSE (the share played backwards), KNOB 2 DETUNE (each grain up to ± 100 cents off), KNOB 4 SHAPE (each grain's envelope: SOFT, FLAT, PERC with a sharp attack, SWELL with a sharp end). KNOB 3 is free. ENV again: back |
| **FX** | The reverb page: REVERB level, DECAY, TONE, PRE-delay |
| **LFO** | The filter LFO: RATE, LOW, HIGH, SHAPE |
| **PLAY / EDIT** | The random player, as in Thirteen: PLAY starts and stops it; EDIT its two pages (EVERY, LENGTH, MAX, INTERVAL; LOW, HIGH, FROM, KEYS AT) |
| **OCT− / OCT+** | New keys an octave lower / higher (±2) |
| **HOME** | All keys off, the player too |
| **SAVE** | Tap: keep the settings. Hold: the defaults (not saved until the next tap) |
| **MASTER** | Output level |

The top band shows the audio CPU load: above 80 % the firmware plays fewer grains (and adds them back slowly), so
the sound never breaks up. OCT− and OCT+ held together for 5 seconds is the platform's recovery gesture (boot mode):
do not hold them both.

## Build, test, try

```sh
sh .claude/skills/fm1-platform/scripts/setup_env.sh --emsdk   # once: the JieLi toolchain, SDK files, Emscripten
./build.sh                                                     # build/firmware.fwsc
tests/run_tests.sh                                             # host tests, under a minute
```

GitHub Actions does all three on every push (`.github/workflows/ci.yml`); the package is in the run's **firmware**
artifact. Details: [BUILDING.md](BUILDING.md).

## Installing

A web installer (Chrome or Edge, over USB) comes with GitHub Pages once the repository is public and Pages is on
(`.github/workflows/pages.yml`; a release, `.github/workflows/release.yml`, puts the package there). From the command line: `python3 tools/fm1_install.py firmware.fwsc` (needs `mido` and `python-rtmidi`). The way back
to the official firmware: `python3 tools/fm1_install.py --stock`, or M-VAVE's own updater.

## Safety

The FM-1 has **one firmware bank and no recovery button**. The working order is always **host tests → browser
emulator → careful install**. The platform keeps the ways back: the boot guard sends the unit to the chip's boot mode
after two failed boots; OCT− and OCT+ held 5 s does the same on purpose; the update entry accepts a new package over
USB while the firmware runs. For a first install of a new firmware, have the
[FM-1-transporter](https://github.com/kurogedelic/FM-1-transporter) at hand and back up the flash first.

## Credits and licence

GPL-3.0-only. Copyright (C) 2026 Hans Tammen. Built on the **FM-1 Firmware Kit**: the platform of
[Felucca](https://github.com/hugelton/Felucca) (Leo Kuroshita, Hügelton Instruments) as
[M-Vave-OP1](https://github.com/janschulten/m-vave-op1) runs it, starting from R. Luke DuBois's
[Looching 2026](https://github.com/rev3rend/looching2026) repository. Details: [LICENSING.md](LICENSING.md).

M-VAVE and FM-1 are trademarks of their respective owners. This firmware is not affiliated with or endorsed by them,
nor by Hügelton Instruments.
