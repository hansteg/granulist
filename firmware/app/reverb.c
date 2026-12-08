/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Hans Tammen */
/* The reverb (docs/SPEC.md "The reverb"): Jon Dattorro's plate ("Effect Design, Part 1", J. AES 45(9), 1997, figure 1),
 * its delay lengths scaled from 29 761 Hz to 44 100 Hz. Mono in (the filtered voices' sum), stereo out from seven taps
 * each side. Pre-delay, a one-pole input low-pass, four input allpasses, then the tank's two halves that feed each
 * other: a modulated allpass (two ~1 Hz LFOs in quadrature, +-24 samples, read with interpolation: no metallic ring on
 * long tails), a delay, the damping low-pass, the decay, a second allpass, a second delay.
 *
 * Fixed point: samples Q15 in int32, the lines int16 (saturated on write) in one pool buffer, each line a power of two
 * long (a mask, no divides) with one shared write counter. The input is a quarter of the sum (headroom for 27 voices in
 * the tank); the output brings it back. Control values (decay, damping, the LFOs' offsets) change once per block.
 * Lines and states at zero: silence, the all-zero start. */
#define RV_SCALE(n) (((n) * 44100 + 14880) / 29761)
enum { RV_PRE, RV_AP1, RV_AP2, RV_AP3, RV_AP4, RV_LMAP, RV_LD1, RV_LAP, RV_LD2, RV_RMAP, RV_RD1, RV_RAP, RV_RD2, RV_N };

/* each line: its length (samples) and its size (a power of two above the length, the modulated ones with room) */
static const uint16_t RV_LEN[RV_N] = {
    0,                                           /* pre-delay: set by the knob */
    RV_SCALE(142), RV_SCALE(107), RV_SCALE(379), RV_SCALE(277),
    RV_SCALE(672), RV_SCALE(4453), RV_SCALE(1800), RV_SCALE(3720),
    RV_SCALE(908), RV_SCALE(4217), RV_SCALE(2656), RV_SCALE(3163)};
static const uint16_t RV_SIZE[RV_N] = {16384, 256, 256, 1024, 512, 1024, 8192, 4096, 8192, 2048, 8192, 4096, 8192};
static const uint32_t RV_BASE[RV_N] = {0, 16384, 16640, 16896, 17920, 18432, 19456, 27648, 31744, 39936, 41984,
                                       50176, 54272};   /* where each line starts: the sizes summed */
#define RV_TOTAL 62464u
#define RV_EXC 24                /* the modulated allpasses' excursion, samples (Dattorro's 16 at 29 761 Hz) */
#define RV_PRE_MAX_MS 250u
#define RV_IN_Q15 8192           /* a quarter */
#define RV_OUT 5                 /* 0.6 x 4 (the quarter back) ~ 5 / 2 */

_Static_assert(RV_SCALE(672) + RV_EXC + 2 < 1024 && RV_SCALE(908) + RV_EXC + 2 < 2048, "room for the modulation");
_Static_assert(RV_SCALE(4453) < 8192 && RV_SCALE(3720) < 8192 && RV_SCALE(1800) < 4096, "the left half fits");
_Static_assert(RV_PRE_MAX_MS * 441u / 10u < 16384u, "the longest pre-delay fits");

_Static_assert(RV_TOTAL == 54272u + 8192u, "RV_BASE follows RV_SIZE");
static int16_t rv_buf[RV_TOTAL] __attribute__((section(".pool")));

static struct {
    uint32_t t;                  /* the write counter */
    int32_t bw, damp_l, damp_r;  /* the input low-pass's and the dampings' states */
    int32_t tank_l, tank_r;      /* each half's last output (feeds the other) */
    uint32_t lfo;                /* the LFO's phase, Q32 */
} rv;

static inline int16_t sat16(int32_t x) { return (int16_t)(x > 32767 ? 32767 : x < -32767 ? -32767 : x); }

#define RV_AT(line, d) rv_buf[RV_BASE[line] + ((rv.t - (uint32_t)(d)) & (RV_SIZE[line] - 1u))]
#define RV_PUT(line, x) (rv_buf[RV_BASE[line] + (rv.t & (RV_SIZE[line] - 1u))] = sat16(x))

/* an allpass: v = x - g z, y = z + g v, v stored (z: v delayed by the line's length) */
static inline int32_t rv_ap(uint32_t line, uint32_t d, int32_t x, int32_t g)
{
    int32_t z = RV_AT(line, d), v = x - (g * z >> 15);
    RV_PUT(line, v);
    return z + (g * v >> 15);
}

static inline int32_t rv_ap_mod(uint32_t line, uint32_t d, uint32_t fr, int32_t x, int32_t g)
{                                                /* the same with a fractional delay d + fr / 256 */
    int32_t z0 = RV_AT(line, d), z1 = RV_AT(line, d + 1u), z = z0 + ((z1 - z0) * (int32_t)fr >> 8), v = x - (g * z >> 15);
    RV_PUT(line, v);
    return z + (g * v >> 15);
}

static void rv_clear(void)
{
    memset(rv_buf, 0, sizeof rv_buf);
    rv.bw = rv.damp_l = rv.damp_r = rv.tank_l = rv.tank_r = 0;
}

/* in: the sum of xl and xr; out: added to l and r at level_q8 (0..256); decay 0..100, tone 0..100, pre-delay in ms */
static __attribute__((noinline)) void rv_render(const int32_t *xl, const int32_t *xr, int32_t *l, int32_t *r,
                                                uint32_t n, int32_t level_q8, uint32_t decay, uint32_t tone, uint32_t pre_ms)
{
    const int32_t g_in1 = 24576, g_in2 = 20480, g_dd1 = -22938, g_dd2 = 16384;   /* 0.75, 0.625, -0.7, 0.5 */
    const int32_t bw = 32751;                    /* the input low-pass: 0.9995 */
    int32_t dec = 9830 + (int32_t)(decay > 100u ? 100u : decay) * 21954 / 100;   /* 0.30 .. 0.97 */
    int32_t dmp = 3277 + (int32_t)(tone > 100u ? 100u : tone) * 29490 / 100;     /* the damping low-pass: 0.1 .. 1.0 */
    uint32_t pre = (pre_ms > RV_PRE_MAX_MS ? RV_PRE_MAX_MS : pre_ms) * 441u / 10u;
    int32_t ml, mr;
    uint32_t dl, dr, fl, fr, i;
    /* the LFOs (once a block): ~0.9 Hz, quadrature, from the sine table */
    rv.lfo += 87652u * (uint32_t)n;              /* 0.9 x 2^32 / 44100 per sample */
    ml = WT[0][0][rv.lfo >> (32u - WT_BITS)];
    mr = WT[0][0][(rv.lfo + 0x40000000u) >> (32u - WT_BITS)];
    ml = (RV_EXC << 8) + (ml * RV_EXC >> 7);     /* centre +- the excursion, in 1/256 samples */
    mr = (RV_EXC << 8) + (mr * RV_EXC >> 7);
    dl = RV_LEN[RV_LMAP] - RV_EXC + ((uint32_t)ml >> 8);
    fl = (uint32_t)ml & 255u;
    dr = RV_LEN[RV_RMAP] - RV_EXC + ((uint32_t)mr >> 8);
    fr = (uint32_t)mr & 255u;
    for (i = 0; i < n; i++) {
        int32_t x = ((xl[i] + xr[i]) >> 1) * RV_IN_Q15 >> 15, a, b, ol, or_;
        RV_PUT(RV_PRE, x);
        x = pre ? RV_AT(RV_PRE, pre) : x;
        rv.bw += (x - rv.bw) * bw >> 15;
        x = rv_ap(RV_AP1, RV_LEN[RV_AP1], rv.bw, g_in1);
        x = rv_ap(RV_AP2, RV_LEN[RV_AP2], x, g_in1);
        x = rv_ap(RV_AP3, RV_LEN[RV_AP3], x, g_in2);
        x = rv_ap(RV_AP4, RV_LEN[RV_AP4], x, g_in2);
        /* the left half: in + the right half's end */
        a = rv_ap_mod(RV_LMAP, dl, fl, x + (rv.tank_r * dec >> 15), g_dd1);
        RV_PUT(RV_LD1, a);
        a = RV_AT(RV_LD1, RV_LEN[RV_LD1]);
        rv.damp_l += (a - rv.damp_l) * dmp >> 15;
        a = rv_ap(RV_LAP, RV_LEN[RV_LAP], rv.damp_l * dec >> 15, g_dd2);
        RV_PUT(RV_LD2, a);
        /* the right half: in + the left half's end */
        b = rv_ap_mod(RV_RMAP, dr, fr, x + (rv.tank_l * dec >> 15), g_dd1);
        RV_PUT(RV_RD1, b);
        b = RV_AT(RV_RD1, RV_LEN[RV_RD1]);
        rv.damp_r += (b - rv.damp_r) * dmp >> 15;
        b = rv_ap(RV_RAP, RV_LEN[RV_RAP], rv.damp_r * dec >> 15, g_dd2);
        RV_PUT(RV_RD2, b);
        rv.tank_l = RV_AT(RV_LD2, RV_LEN[RV_LD2]);
        rv.tank_r = RV_AT(RV_RD2, RV_LEN[RV_RD2]);
        /* the taps (Dattorro's table 2), scaled */
        ol = RV_AT(RV_RD1, RV_SCALE(266)) + RV_AT(RV_RD1, RV_SCALE(2974)) - RV_AT(RV_RAP, RV_SCALE(1913)) +
             RV_AT(RV_RD2, RV_SCALE(1996)) - RV_AT(RV_LD1, RV_SCALE(1990)) - RV_AT(RV_LAP, RV_SCALE(187)) -
             RV_AT(RV_LD2, RV_SCALE(1066));
        or_ = RV_AT(RV_LD1, RV_SCALE(353)) + RV_AT(RV_LD1, RV_SCALE(3627)) - RV_AT(RV_LAP, RV_SCALE(1228)) +
              RV_AT(RV_LD2, RV_SCALE(2673)) - RV_AT(RV_RD1, RV_SCALE(2111)) - RV_AT(RV_RAP, RV_SCALE(335)) -
              RV_AT(RV_RD2, RV_SCALE(121));
        l[i] += (ol * RV_OUT >> 1) * level_q8 >> 8;     /* (|ol| < 7 x 32767: no overflow) */
        r[i] += (or_ * RV_OUT >> 1) * level_q8 >> 8;
        rv.t++;
    }
}
