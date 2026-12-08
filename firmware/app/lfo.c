/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Hans Tammen */
/* The LFOs (docs/SPEC.md "The LFOs"): one oscillator shared by the filter's sweep (in the audio ISR, a block at a time)
 * (Granulist: the filter only). Each instance keeps its own state; the rate is an
 * index into RATE_INC (BEAT's steps), the shape LFO_SINE, LFO_TRI or LFO_RANDOM. The value runs 0..65535:
 *   SINE      from the middle, up first
 *   TRIANGLE  from 0, 65535 half way
 *   RANDOM    a new point at each cycle's start, a straight line to it from the last
 * An all-zero instance is a valid start (phase 0; RANDOM seeds itself from its address, so the five differ). */
typedef struct {
    uint32_t ph;                 /* Q32 */
    uint16_t from, to;           /* RANDOM: the cycle's start and end values */
    uint32_t rng;
} lfo_t;

/* advance by `samples` (at FS) and return the value */
static uint32_t lfo_step(lfo_t *o, uint32_t rate, uint32_t shape, uint32_t samples)
{
    uint32_t old = o->ph, p;
    int32_t u;
    o->ph = old + RATE_INC[rate < RATE_N ? rate : 0u] * samples;
    p = o->ph >> 16;
    switch (shape) {
    case LFO_TRI:
        u = (int32_t)(p < 32768u ? 2u * p : 2u * (65535u - p));
        break;
    case LFO_RANDOM:
        if (o->ph < old || !o->rng) {            /* a new cycle (or the first): the next point */
            uint32_t x = o->rng ? o->rng : (uint32_t)(uintptr_t)o * 2654435761u | 1u;
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            o->rng = x;
            o->from = o->to;
            o->to = (uint16_t)(x >> 16);
        }
        u = o->from + (int32_t)(((int64_t)o->to - o->from) * p >> 16);   /* (16 x 16 bits: 64) */
        break;
    default:
        u = 32768 + (WT[W_SINE][0][o->ph >> (32u - WT_BITS)] * 34493 >> 15);   /* the table's 0.95 peak to full */
        break;
    }
    return (uint32_t)(u < 0 ? 0 : u > 65535 ? 65535 : u);
}
