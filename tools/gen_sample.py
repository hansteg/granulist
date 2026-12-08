#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Hans Tammen
"""Granulist's source sound (run by tools/build.py generate()).

  gen_sample.py SAMPLES_DIR OUT.h

Takes the one .wav file in SAMPLES_DIR (the first by name if there are several) and writes it as the firmware's
sample: any WAV that is PCM (8, 16, 24 or 32 bit) or float (32 or 64 bit), mono or stereo (mixed to mono), at any
rate. The steps:

  1. to mono, floats in -1..1
  2. DC removed: the mean subtracted, then a 5 Hz high-pass (a drifting offset thumps at every grain's edges)
  3. resampled to SMP_RATE (11 025 Hz) with a windowed-sinc low-pass at 4.9 kHz (64 phases, 32 taps)
  4. normalised to a 0.98 peak
  5. 8-bit mu-law (mu = 255), cut at SMP_MAX bytes (~38 s) if longer

Pure Python (no numpy: the build's Python has only the standard library and Pillow); about 10 s for 35 s of sound.
Writes SMP[SMP_N] (int8 mu-law codes), MULAW[256] (code + 128 -> int16), SMP_OVER[SMP_OVER_N] (a peak overview, 0..255,
for the screen), SMP_NAME (the file's name, upper case, at most 12 characters) and SMP_SRC_MS (its length).
"""
import math
import struct
import sys
from array import array
from pathlib import Path

SMP_RATE = 11025
SMP_MAX = 420_000                # bytes: the room the image leaves (581 KB, the app ~150 KB)
OVER_N = 240
PHASES, HALF = 64, 16            # the resampler: 64 fractional phases, 16 taps either side
CUT = 4900.0                     # Hz
MU = 255.0


def read_wav(path):
    data = Path(path).read_bytes()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        sys.exit(f"gen_sample: {path}: not a WAV file")
    fmt, raw, i = None, None, 12
    while i + 8 <= len(data):
        cid, size = data[i:i + 4], struct.unpack_from("<I", data, i + 4)[0]
        body = data[i + 8:i + 8 + size]
        if cid == b"fmt ":
            tag, ch, rate, _, _, bits = struct.unpack_from("<HHIIHH", body)
            if tag == 0xFFFE and len(body) >= 26:
                tag = struct.unpack_from("<H", body, 24)[0]   # WAVE_FORMAT_EXTENSIBLE: the subformat's tag
            fmt = (tag, ch, rate, bits)
        elif cid == b"data":
            raw = body
        i += 8 + size + (size & 1)
    if not fmt or raw is None:
        sys.exit(f"gen_sample: {path}: no fmt or data chunk")
    tag, ch, rate, bits = fmt
    width = bits // 8
    n = len(raw) // (width * ch)
    if tag == 3 and bits in (32, 64):
        vals = struct.unpack_from("<%d%s" % (n * ch, "f" if bits == 32 else "d"), raw)
    elif tag == 1 and bits == 8:
        vals = [(b - 128) / 128.0 for b in raw[:n * ch]]
    elif tag == 1 and bits == 16:
        vals = [v / 32768.0 for v in struct.unpack_from("<%dh" % (n * ch), raw)]
    elif tag == 1 and bits == 32:
        vals = [v / 2147483648.0 for v in struct.unpack_from("<%di" % (n * ch), raw)]
    elif tag == 1 and bits == 24:
        vals = []
        for k in range(n * ch):
            b = raw[3 * k:3 * k + 3]
            v = b[0] | b[1] << 8 | b[2] << 16
            vals.append((v - (1 << 24) if v & 0x800000 else v) / 8388608.0)
    else:
        sys.exit(f"gen_sample: {path}: format {tag}, {bits} bit is not supported (PCM 8/16/24/32 or float 32/64)")
    if ch > 1:
        vals = [sum(vals[k * ch:(k + 1) * ch]) / ch for k in range(n)]
    return list(vals), rate


def no_dc(x, rate):
    mean = sum(x) / len(x)
    a = math.exp(-2.0 * math.pi * 5.0 / rate)   # a one-pole high-pass at 5 Hz
    y, px, py = [], 0.0, 0.0
    for v in x:
        v -= mean
        py = a * (py + v - px)
        px = v
        y.append(py)
    return y


def resample(x, rate):
    if rate == SMP_RATE:
        return x
    ratio = rate / SMP_RATE                     # input samples per output sample
    fc = min(CUT / rate, 0.5 / ratio * 0.98)    # the cut-off, as a fraction of the input rate
    kern = []
    for ph in range(PHASES):
        f = ph / PHASES
        taps = []
        for t in range(-HALF + 1, HALF + 1):
            d = t - f
            s = 2 * fc * (math.sin(2 * math.pi * fc * d) / (2 * math.pi * fc * d) if d else 1.0)
            w = 0.5 + 0.5 * math.cos(math.pi * d / HALF)   # Hann
            taps.append(s * w)
        g = sum(taps)
        kern.append([t / g for t in taps])
    n_out = int(len(x) / ratio)
    pad = [0.0] * HALF
    xp = pad + x + pad
    y = []
    for n in range(n_out):
        p = n * ratio
        i = int(p)
        k = kern[int((p - i) * PHASES)]
        base = i + 1                            # xp[base + t - 1] is x[i + t - HALF + ...]: the window around p
        seg = xp[base:base + 2 * HALF]
        y.append(sum(a * b for a, b in zip(seg, k)))
    return y


def mulaw(v):
    s = -1 if v < 0 else 1
    return s * int(round(127.0 * math.log1p(MU * min(abs(v), 1.0)) / math.log1p(MU)))


def main():
    src_dir, out = Path(sys.argv[1]), Path(sys.argv[2])
    wavs = sorted(p for p in src_dir.glob("*") if p.suffix.lower() == ".wav")
    if not wavs:
        sys.exit(f"gen_sample: no .wav in {src_dir}")
    x, rate = read_wav(wavs[0])
    src_ms = int(len(x) * 1000 / rate)
    x = resample(no_dc(x, rate), rate)
    pk = max(abs(v) for v in x) or 1.0
    x = [v * 0.98 / pk for v in x]
    if len(x) > SMP_MAX:
        print(f"gen_sample: {wavs[0].name}: {len(x) / SMP_RATE:.1f} s at {SMP_RATE} Hz, cut to "
              f"{SMP_MAX / SMP_RATE:.1f} s (the room in the image)")
        x = x[:SMP_MAX]
    codes = array("b", (mulaw(v) for v in x))
    dec = [int(round(math.copysign(math.expm1(abs(c) / 127.0 * math.log1p(MU)) / MU, c) * 32767))
           for c in range(-128, 128)]
    dec[0] = dec[1]                             # code -128 never occurs
    over = []
    step = len(codes) / OVER_N
    for i in range(OVER_N):
        seg = codes[int(i * step):max(int((i + 1) * step), int(i * step) + 1)]
        p = max(abs(dec[c + 128]) for c in seg)
        over.append(min(255, p * 255 // 32767))
    name = "".join(ch for ch in wavs[0].stem.upper() if ch.isalnum() or ch in " -_")[:12] or "SAMPLE"
    lines = [f"/* generated by tools/gen_sample.py from samples/{wavs[0].name}: do not edit */",
             f"#define SMP_RATE {SMP_RATE}u", f"#define SMP_N {len(codes)}u", f"#define SMP_SRC_MS {src_ms}u",
             f"#define SMP_OVER_N {OVER_N}u", f'#define SMP_NAME "{name}"',
             "static const int16_t MULAW[256] = {" + ", ".join(map(str, dec)) + "};",
             "static const uint8_t SMP_OVER[SMP_OVER_N] = {" + ", ".join(map(str, over)) + "};",
             "static const int8_t SMP[SMP_N] = {"]
    for i in range(0, len(codes), 32):
        lines.append(",".join(map(str, codes[i:i + 32])) + ",")
    lines.append("};")
    out.write_text("\n".join(lines) + "\n")
    print(f"gen_sample: {wavs[0].name}: {src_ms / 1000:.1f} s at {rate} Hz -> {len(codes)} bytes "
          f"({len(codes) / SMP_RATE:.1f} s at {SMP_RATE} Hz, mu-law) -> {out}")


if __name__ == "__main__":
    main()
