#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Hans Tammen
"""Granulist's source sound (run by tools/build.py generate()).

  gen_sample.py SAMPLES_DIR OUT.h

Takes every .wav, .aif and .aiff file in SAMPLES_DIR, in order of name (at most SND_MAX), and writes them as the
firmware's sounds: WAV PCM (8, 16, 24 or 32 bit) or float (32 or 64 bit), AIFF PCM, AIFF-C (NONE, sowt, fl32, fl64),
mono or stereo (mixed to mono), at any rate. Each file, on its own:

  1. to mono, floats in -1..1
  2. DC removed: the mean subtracted, then a 5 Hz high-pass (a drifting offset thumps at every grain's edges)
  3. resampled to SMP_RATE (11 025 Hz) with a windowed-sinc low-pass at 4.9 kHz (64 phases, 32 taps)
  4. normalised to a 0.98 peak
  5. 8-bit mu-law (mu = 255)

then all of them one after the other in SMP[], at most SMP_MAX bytes together (the room the image leaves: a file that
does not fit is cut, the ones after it are left out, and the build says so).

Pure Python (no numpy: the build's Python has only the standard library and Pillow); a few seconds for 45 s of sound.
Writes SMP[SMP_N] (int8 mu-law codes, every sound), MULAW[256] (code + 128 -> int16), SMP_SOUNDS, and for each sound
SMP_OFF and SMP_LEN (where it is in SMP[], in samples), SMP_NAME (the file's name, upper case, at most 12 characters),
SMP_SRC_MS (its length) and SMP_OVER[SMP_OVER_N] (a peak overview, 0..255, for the waveform on the screen).
"""
import math
import struct
import sys
from array import array
from pathlib import Path

SMP_RATE = 11025
SMP_MAX = 490_000                # bytes, every sound: the room the image leaves (581 KB, the app and platform ~85 KB)
SND_MAX = 8                      # sounds (the settings keep START and END for each: data.c SND_MAX)
SND_MIN = 512                    # samples: a shorter file is padded with silence (a window is at least 256)
OVER_N = 1024                    # the overview's bins a sound (the waveform reads the sound itself below a bin)
EXTS = (".wav", ".aif", ".aiff", ".aifc")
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


def ext80(b):                    # an 80-bit IEEE extended (AIFF's sample rate)
    exp = struct.unpack(">H", b[:2])[0]
    man = struct.unpack(">Q", b[2:10])[0]
    if not man:
        return 0.0
    return (-1 if exp & 0x8000 else 1) * man * 2.0 ** ((exp & 0x7FFF) - 16383 - 63)


def read_aiff(path):
    data = Path(path).read_bytes()
    if data[:4] != b"FORM" or data[8:12] not in (b"AIFF", b"AIFC"):
        sys.exit(f"gen_sample: {path}: not an AIFF file")
    fmt, raw, i = None, None, 12
    while i + 8 <= len(data):
        cid, size = data[i:i + 4], struct.unpack_from(">I", data, i + 4)[0]
        body = data[i + 8:i + 8 + size]
        if cid == b"COMM":
            ch, frames, bits = struct.unpack_from(">hIh", body)
            comp = body[18:22] if data[8:12] == b"AIFC" and len(body) >= 22 else b"NONE"
            fmt = (ch, frames, bits, ext80(body[8:18]), comp)
        elif cid == b"SSND":
            off = struct.unpack_from(">I", body)[0]
            raw = body[8 + off:]
        i += 8 + size + (size & 1)
    if not fmt or raw is None:
        sys.exit(f"gen_sample: {path}: no COMM or SSND chunk")
    ch, frames, bits, rate, comp = fmt
    if comp in (b"fl32", b"FL32", b"fl64", b"FL64"):
        w = 4 if comp[2:] == b"32" else 8
        n = min(frames, len(raw) // (w * ch))
        vals = struct.unpack_from(">%d%s" % (n * ch, "f" if w == 4 else "d"), raw)
    elif comp in (b"NONE", b"twos", b"sowt") and bits in (8, 16, 24, 32):
        w, e = (bits + 7) // 8, "<" if comp == b"sowt" else ">"
        n = min(frames, len(raw) // (w * ch))
        if w == 1:
            vals = [(b if b < 128 else b - 256) / 128.0 for b in raw[:n * ch]]
        elif w == 2:
            vals = [v / 32768.0 for v in struct.unpack_from(e + "%dh" % (n * ch), raw)]
        elif w == 4:
            vals = [v / 2147483648.0 for v in struct.unpack_from(e + "%di" % (n * ch), raw)]
        else:
            vals = []
            for k in range(n * ch):
                b = raw[3 * k:3 * k + 3]
                v = (b[0] << 16 | b[1] << 8 | b[2]) if e == ">" else (b[2] << 16 | b[1] << 8 | b[0])
                vals.append((v - (1 << 24) if v & 0x800000 else v) / 8388608.0)
    else:
        sys.exit(f"gen_sample: {path}: AIFF {comp.decode(errors='replace')}, {bits} bit is not supported")
    if ch > 1:
        vals = [sum(vals[k * ch:(k + 1) * ch]) / ch for k in range(n)]
    return list(vals), int(round(rate))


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


def convert(path):
    x, rate = read_aiff(path) if path.suffix.lower() in (".aif", ".aiff", ".aifc") else read_wav(path)
    if not x or rate <= 0:
        sys.exit(f"gen_sample: {path.name}: no sound in it")
    src_ms = int(len(x) * 1000 / rate)
    x = resample(no_dc(x, rate), rate)
    pk = max(abs(v) for v in x) or 1.0
    return [mulaw(v * 0.98 / pk) for v in x], src_ms, rate


def main():
    src_dir, out = Path(sys.argv[1]), Path(sys.argv[2])
    files = sorted((p for p in src_dir.glob("*") if p.suffix.lower() in EXTS), key=lambda p: p.name.lower())
    if not files:
        sys.exit(f"gen_sample: no .wav or .aif in {src_dir}")
    if len(files) > SND_MAX:
        print(f"gen_sample: {len(files)} files, only the first {SND_MAX} by name are used")
        files = files[:SND_MAX]
    dec = [int(round(math.copysign(math.expm1(abs(c) / 127.0 * math.log1p(MU)) / MU, c) * 32767))
           for c in range(-128, 128)]
    dec[0] = dec[1]                             # code -128 never occurs
    codes, sounds = array("b"), []
    for f in files:
        room = SMP_MAX - len(codes)
        if room < SND_MIN:
            print(f"gen_sample: {f.name}: left out, no room left ({SMP_MAX} bytes, {SMP_MAX / SMP_RATE:.1f} s, "
                  f"for every sound together)")
            continue
        c, src_ms, rate = convert(f)
        if len(c) > room:
            print(f"gen_sample: {f.name}: {len(c) / SMP_RATE:.1f} s, cut to {room / SMP_RATE:.1f} s (the room left)")
            c = c[:room]
        if len(c) < SND_MIN:
            c += [0] * (SND_MIN - len(c))
        over, step = [], len(c) / OVER_N
        for i in range(OVER_N):
            seg = c[int(i * step):max(int((i + 1) * step), int(i * step) + 1)]
            over.append(min(255, max(abs(dec[v + 128]) for v in seg) * 255 // 32767))
        name = "".join(ch for ch in f.stem.upper() if ch.isalnum() or ch in " -_")[:12] or "SOUND"
        sounds.append((f.name, name, len(codes), len(c), src_ms, over))
        print(f"gen_sample: {f.name}: {src_ms / 1000:.1f} s at {rate} Hz -> {len(c)} bytes "
              f"({len(c) / SMP_RATE:.1f} s at {SMP_RATE} Hz, mu-law)")
        codes.extend(c)
    lines = [f"/* generated by tools/gen_sample.py from samples/ ({', '.join(s[0] for s in sounds)}): do not edit */",
             f"#define SMP_RATE {SMP_RATE}u", f"#define SMP_N {len(codes)}u", f"#define SMP_SOUNDS {len(sounds)}u",
             f"#define SMP_OVER_N {OVER_N}u",
             "static const uint32_t SMP_OFF[SMP_SOUNDS] = {" + ", ".join(str(s[2]) for s in sounds) + "};",
             "static const uint32_t SMP_LEN[SMP_SOUNDS] = {" + ", ".join(str(s[3]) for s in sounds) + "};",
             "static const uint32_t SMP_SRC_MS[SMP_SOUNDS] = {" + ", ".join(str(s[4]) for s in sounds) + "};",
             "static const char SMP_NAME[SMP_SOUNDS][13] = {" + ", ".join(f'"{s[1]}"' for s in sounds) + "};",
             "static const int16_t MULAW[256] = {" + ", ".join(map(str, dec)) + "};",
             "static const uint8_t SMP_OVER[SMP_SOUNDS][SMP_OVER_N] = {"]
    for s_ in sounds:
        lines.append("{" + ",".join(map(str, s_[5])) + "},")
    lines += ["};", "static const int8_t SMP[SMP_N] = {"]
    for i in range(0, len(codes), 32):
        lines.append(",".join(map(str, codes[i:i + 32])) + ",")
    lines.append("};")
    out.write_text("\n".join(lines) + "\n")
    print(f"gen_sample: {len(sounds)} sound(s), {len(codes)} bytes of {SMP_MAX} ({len(codes) / SMP_RATE:.1f} s "
          f"of {SMP_MAX / SMP_RATE:.1f} s) -> {out}")


if __name__ == "__main__":
    main()
