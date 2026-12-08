/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Hans Tammen */
/* Granulist's settings (docs/SPEC.md "What is stored"): the grains, the fade, the filter and its LFO, the octave, the
 * reverb and the player, one record in store slot SET_SLOT. The generated tables come in here too: tools/gen_tables.py
 * (13EDO steps, the grain window, the filter's coefficients, the fade times, the circle, the limiter) and
 * tools/gen_sample.py (the source sound from samples/, its mu-law decoding, its overview). */
#include "tables_data.h"
#include "sample_data.h"

enum { W_SINE };
#define SND_MAX 8u               /* sounds the settings keep START and END for (tools/gen_sample.py SND_MAX) */                 /* (the LFOs' sine: WT[W_SINE][0]) */

/* the stored record: append-only (new fields at the end; a shorter record leaves them at their defaults) */
typedef struct {
    uint8_t ver;                 /* SET_VER: the layout this record was written with */
    /* the grains: KNOB 1..4 on the main page, SCAN on ALGORITHM, the GRAIN page (ENV) */
    uint16_t g_start, g_end;     /* the part of the sound the grains come from, 0..G_POS_MAX of its length */
    uint8_t g_size;              /* an index into G_SIZE_MS */
    uint8_t g_dens;              /* 1..G_DENS_MAX: grains overlapping */
    uint8_t g_scan;              /* an index into G_SCAN_PCT: the reading position's speed (0 = FROZEN) */
    uint8_t g_jitter;            /* 0..100 % of START..END: how far a grain's position strays */
    uint8_t g_spread;            /* 0..100 %: the stereo scatter */
    uint8_t g_rev;               /* 0..100 %: the share of grains played backwards */
    uint8_t g_detune;            /* 0..G_DETUNE_MAX cents: a grain's random pitch scatter */
    uint8_t fade;                /* SELECT: index into FADE_MS (each key's fade in and out) */
    uint8_t filter;              /* PRESETS: the low-pass, 0..100 (FILT_HZ; 100 = open) */
    int8_t oct;                  /* OCT- / OCT+: -2..+2 13EDO octaves for new keys */
    uint8_t rv_level, rv_decay, rv_tone, rv_pre;   /* the FX page: as Thirteen's */
    uint8_t lfo_rate, lfo_lo, lfo_hi, lfo_shape;   /* the LFO page: the filter's LFO, as Thirteen's */
    uint8_t pl_every, pl_length, pl_max;           /* the player (EDIT pages), as Thirteen's */
    int8_t pl_lo, pl_hi;
    uint8_t pl_from, pl_win, pl_int;
    /* from record version 2 (v1.1): several sounds, each with its own START and END (g_start, g_end above are
     * version 1's, in 0.1 % of its one sound: read once into sound 0's, then unused) */
    uint8_t sound;               /* the sound the grains read, 0..SMP_SOUNDS-1 (KNOB 4 on the WAVE page) */
    uint32_t p_start[SND_MAX], p_end[SND_MAX];   /* START, END of each sound, in its samples (SMP_RATE) */
    /* from record version 3 (v1.2) */
    uint8_t g_shape;             /* the grain window: G_SHAPE_NAME (KNOB 4 on the GRAIN page) */
} settings_t;

#define SET_VER 3u
#define SET_SLOT 33u             /* clear of Thirteen (34), Solinaesque (0..32) and Looching 2026 (35) on a shared unit */
#define G_POS_MAX 1000           /* START, END: in 0.1 % of the sound */
#define G_POS_STEP 5             /* 0.5 % a detent */
#define G_DENS_MAX 48            /* (NG in sound.c) */
#define G_DETUNE_MAX 100
#define FILT_OPEN 100
#define OCT_MAX 2
#define RATE_MAXI (RATE_N - 1u)
#define RV_PRE_MAX 250
#define RV_PRE_STEP 5            /* ms a detent */
enum { LFO_SINE, LFO_TRI, LFO_RANDOM, NSHAPES };

static const uint16_t G_SIZE_MS[] = {10, 20, 30, 50, 75, 100, 150, 200, 300, 400, 500, 750, 1000};
static const uint16_t G_SCAN_PCT[] = {0, 1, 2, 3, 5, 7, 10, 15, 20, 30, 50, 75, 100, 150, 200};   /* % of real time */
#define G_SIZE_N (sizeof G_SIZE_MS / sizeof G_SIZE_MS[0])
#define G_SCAN_N (sizeof G_SCAN_PCT / sizeof G_SCAN_PCT[0])

static settings_t set;

static const char *const SHAPE_NAME[NSHAPES] = {"SINE", "TRIANGLE", "RANDOM"};
static const char *const G_SHAPE_NAME[WIN_SHAPES] = {"SOFT", "FLAT", "PERC", "SWELL"};   /* tools/gen_tables.py WIN */

/* the random player's steps, seconds */
static const uint16_t PL_EVERY_S[] = {1, 2, 3, 5, 8, 10, 15, 20, 30, 45, 60, 90, 120, 180, 240, 300};
static const uint16_t PL_LENGTH_S[] = {2, 3, 5, 8, 10, 15, 20, 30, 45, 60, 90, 120, 180, 240, 300, 450, 600};
#define PL_EVERY_N (sizeof PL_EVERY_S / sizeof PL_EVERY_S[0])
#define PL_LENGTH_N (sizeof PL_LENGTH_S / sizeof PL_LENGTH_S[0])
#define PL_KEYS 27
enum { PL_FROM_BOUNDS, PL_FROM_KEYS, PL_FROM_N };
#define PL_WIN_N (2u * OCT_MAX + 2u)     /* FOLLOW, OCT -2..+2 */
#define PL_INT_MAX 13            /* INTERVAL: up to the octave */
#define KEY_MID 13               /* the middle key (k = 13) is C4 at OCT 0: the 27 keys run C3 .. C4 .. C5 */

static void fmt_secs(char *b, uint32_t s)         /* "45 s", "2 min", "2.5 min" */
{
    if (s < 60u) {
        fmt_int(b, (int32_t)s);
        str_cpy(b + str_len(b), " s", 3);
    } else if (s % 60u == 0u) {
        fmt_int(b, (int32_t)(s / 60u));
        str_cpy(b + str_len(b), " min", 5);
    } else {
        fmt_fix(b, (int32_t)(s / 6u), 1);
        str_cpy(b + str_len(b), " min", 5);
    }
}


static void set_defaults(void)                   /* the whole sound, 100 ms grains x 4, scanning slowly at 5 % */
{
    memset(&set, 0, sizeof set);
    set.ver = SET_VER;
    set.g_start = 0;
    set.g_end = G_POS_MAX;
    set.g_size = 5;                              /* 100 ms */
    set.g_dens = 4;
    set.g_scan = 4;                              /* 5 % */
    set.g_jitter = 10;
    set.g_spread = 50;
    set.g_rev = 0;
    set.g_detune = 0;
    set.fade = 9;                                /* FADE_MS[9] = 4000 */
    set.filter = FILT_OPEN;
    set.oct = 0;
    set.rv_level = 30;
    set.rv_decay = 70;
    set.rv_tone = 60;
    set.rv_pre = 20;
    set.lfo_rate = 0;
    set.lfo_lo = 30;
    set.lfo_hi = 80;
    set.lfo_shape = LFO_SINE;
    set.pl_every = 6;                            /* 15 s */
    set.pl_length = 7;                           /* 30 s */
    set.pl_max = 4;
    set.pl_lo = -6;
    set.pl_hi = 6;
    set.pl_from = PL_FROM_BOUNDS;
    set.pl_win = 0;                              /* FOLLOW */
    set.pl_int = 1;                              /* ALL */
    set.sound = 0;
    set.g_shape = 0;                             /* SOFT */
    for (uint32_t k = 0; k < SMP_SOUNDS && k < SND_MAX; k++)
        set.p_end[k] = SMP_LEN[k];               /* each sound whole */
}

static uint8_t clamp_u8(uint8_t v, uint8_t max, uint8_t dflt) { return v > max ? dflt : v; }

static void set_clamp(void)                      /* never trust what was stored (another version, a damaged copy) */
{
    set.ver = SET_VER;
    if (set.g_start > G_POS_MAX)
        set.g_start = 0;
    if (set.g_end > G_POS_MAX)
        set.g_end = G_POS_MAX;
    set.g_size = clamp_u8(set.g_size, G_SIZE_N - 1u, 5);
    if (set.g_dens < 1 || set.g_dens > G_DENS_MAX)
        set.g_dens = 4;
    set.g_scan = clamp_u8(set.g_scan, G_SCAN_N - 1u, 4);
    set.g_jitter = clamp_u8(set.g_jitter, 100, 10);
    set.g_spread = clamp_u8(set.g_spread, 100, 50);
    set.g_rev = clamp_u8(set.g_rev, 100, 0);
    set.g_detune = clamp_u8(set.g_detune, G_DETUNE_MAX, 0);
    set.fade = clamp_u8(set.fade, FADE_N - 1u, 9);
    set.filter = clamp_u8(set.filter, FILT_OPEN, FILT_OPEN);
    if (set.oct > OCT_MAX || set.oct < -OCT_MAX)
        set.oct = 0;
    set.rv_level = clamp_u8(set.rv_level, 100, 30);
    set.rv_decay = clamp_u8(set.rv_decay, 100, 70);
    set.rv_tone = clamp_u8(set.rv_tone, 100, 60);
    set.rv_pre = clamp_u8(set.rv_pre, RV_PRE_MAX, 20);
    set.lfo_rate = clamp_u8(set.lfo_rate, RATE_MAXI, 0);
    set.lfo_lo = clamp_u8(set.lfo_lo, FILT_OPEN, 30);
    set.lfo_hi = clamp_u8(set.lfo_hi, FILT_OPEN, 80);
    set.lfo_shape = clamp_u8(set.lfo_shape, NSHAPES - 1u, LFO_SINE);
    set.pl_every = clamp_u8(set.pl_every, PL_EVERY_N - 1u, 6);
    set.pl_length = clamp_u8(set.pl_length, PL_LENGTH_N - 1u, 7);
    if (set.pl_max < 1 || set.pl_max > PL_KEYS)
        set.pl_max = 4;
    if (set.pl_lo < STEP_LO || set.pl_lo > STEP_HI)
        set.pl_lo = -6;
    if (set.pl_hi < STEP_LO || set.pl_hi > STEP_HI)
        set.pl_hi = 6;
    set.pl_from = clamp_u8(set.pl_from, PL_FROM_N - 1u, PL_FROM_BOUNDS);
    set.pl_win = clamp_u8(set.pl_win, PL_WIN_N - 1u, 0);
    if (set.pl_int < 1 || set.pl_int > PL_INT_MAX)
        set.pl_int = 1;
    set.g_shape = clamp_u8(set.g_shape, WIN_SHAPES - 1u, 0);
    if (set.sound >= SMP_SOUNDS)                 /* (the files in samples/ may have changed since) */
        set.sound = 0;
    for (uint32_t k = 0; k < SND_MAX; k++) {
        uint32_t len = k < SMP_SOUNDS ? SMP_LEN[k] : 0u;
        if (set.p_start[k] > len)
            set.p_start[k] = 0;
        if (set.p_end[k] > len)
            set.p_end[k] = len;
    }
}

static void data_load(void)                      /* defaults, then the record over them */
{
    settings_t s;
    int32_t n;
    set_defaults();
    n = store_load(SET_SLOT, APP_ID, &s, sizeof s);
    if (n >= 2) {
        memcpy(&set, &s, (uint32_t)n < sizeof set ? (uint32_t)n : sizeof set);
        if (s.ver < 2u && s.g_start <= G_POS_MAX && s.g_end <= G_POS_MAX) {   /* v1.0: its START, END to sound 0 */
            set.p_start[0] = (uint32_t)((uint64_t)SMP_LEN[0] * s.g_start / G_POS_MAX);
            set.p_end[0] = (uint32_t)((uint64_t)SMP_LEN[0] * s.g_end / G_POS_MAX);
        }
        set_clamp();
    }
}

static int data_save(void) { return store_save(SET_SLOT, APP_ID, &set, sizeof set); }   /* 0 = saved */

/* ---------------------------------------------------------- formatting --- */
static void fmt_dec(char *b, int32_t v, int decimals)   /* with its leading zero ("0.50": fmt_fix writes ".50") */
{
    int32_t one = decimals == 1 ? 10 : decimals == 2 ? 100 : 1;
    if (decimals && v >= 0 && v < one) {
        b[0] = '0';
        fmt_fix(b + 1, v, decimals);
    } else
        fmt_fix(b, v, decimals);
}

static void fmt_fade(char *b, uint32_t i)        /* "0.1 s" .. "60 s" */
{
    uint32_t ms = FADE_MS[i < FADE_N ? i : 0];
    if (ms < 1000u)
        fmt_dec(b, (int32_t)(ms / 10u), 2);
    else if (ms < 10000u)
        fmt_dec(b, (int32_t)(ms / 100u), 1);
    else
        fmt_int(b, (int32_t)(ms / 1000u));
    str_cpy(b + str_len(b), " s", 4);
}

static void fmt_rate(char *b, uint32_t v)        /* a RATE_CHZ index: "0.01 Hz", "4.00 Hz", "OFF" */
{
    if (!v || v >= RATE_N) {
        str_cpy(b, "OFF", 4);
        return;
    }
    fmt_dec(b, (int32_t)RATE_CHZ[v], 2);
    str_cpy(b + str_len(b), " Hz", 4);
}

static void fmt_filter(char *b, uint32_t i)      /* "OPEN", "850 Hz", "2.4 kHz" */
{
    uint32_t hz = FILT_HZ[i < FILT_N ? i : FILT_N - 1u];
    if (i >= FILT_OPEN) {
        str_cpy(b, "OPEN", 5);
        return;
    }
    if (hz < 1000u) {
        fmt_int(b, (int32_t)hz);
        str_cpy(b + str_len(b), " Hz", 4);
    } else {
        fmt_dec(b, (int32_t)((hz + 50u) / 100u), 1);
        str_cpy(b + str_len(b), " kHz", 5);
    }
}

static void fmt_chz(char *b, uint32_t chz)       /* centi-Hz -> "261.6 Hz" */
{
    fmt_dec(b, (int32_t)((chz + 5u) / 10u), 1);
    str_cpy(b + str_len(b), " Hz", 4);
}

static uint32_t snd_cur(void) { return set.sound < SMP_SOUNDS ? set.sound : 0u; }   /* the sound chosen */

static void fmt_pos(char *b, uint32_t smp, int fine)   /* a place in a sound, in samples: "12.4 s", fine "12.345 s" */
{
    uint32_t ms = (uint32_t)((uint64_t)smp * 1000u / SMP_RATE), n;
    if (!fine) {
        fmt_dec(b, (int32_t)(ms / 100u), 1);
        str_cpy(b + str_len(b), " s", 3);
        return;
    }
    fmt_int(b, (int32_t)(ms / 1000u));           /* (fmt_fix knows two decimals at most) */
    n = str_len(b);
    b[n] = '.';
    b[n + 1] = (char)('0' + ms / 100u % 10u);
    b[n + 2] = (char)('0' + ms / 10u % 10u);
    b[n + 3] = (char)('0' + ms % 10u);
    str_cpy(b + n + 4, " s", 3);
}
