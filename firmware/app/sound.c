/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Hans Tammen */
/* The audio ISR (docs/SPEC.md "The sound"): a cloud of grains from the source sound (samples/, built in), pitched to the
 * latched keys in 13EDO.
 *
 * The keys: 27 voices as in Thirteen (latch, release, steal, fade in and out at FADE), but a voice plays nothing
 * itself: it is a pitch with a level. The grains: up to NG at once, each a stretch of the sound read at its own rate
 * (the pitch of one of the sounding voices, chosen at random, against C4 = the sound as recorded; DETUNE scatters it),
 * forwards or (REVERSE %) backwards, shaped by a Hann window, panned at random (SPREAD), at the level its voice had
 * when it began (a key fading in or out fades its grains). A new grain every SIZE / DENSITY, from the reading position
 * (SCAN moves it through START..END; 0: frozen) give or take JITTER % of that window.
 *
 * The sound: 11 025 Hz, 8-bit mu-law (tools/gen_sample.py), read with linear interpolation at Q12 positions: at C4 a
 * grain moves a quarter of a source sample per output sample. Then the low-pass (or its LFO's sweep), the plate
 * reverb, the level (MASTER pot) and the soft limiter, as in Thirteen.
 *
 * Load shedding (CMD_SHED): the grain cap drops by 4 (at least 4 grains); every 2 s it rises again by one.
 * Main loop -> ISR: a ring of toggle requests, stop_req, gain_q8. ISR -> main loop: pub_* (the voices, the grains). */
#define ENV_ONE (1 << 24)
#define ENV_PER_MS 12173921u     /* ENV_ONE / (ms x FS / 1000 / CTL) = this / ms */
#define STEAL_MS 12u
#define CMD_ALL_OFF 100
#define CMD_SHED 101
#define RQ_N 32u                 /* requests between two blocks: a glissando over every key fits */
#define NG 48u                   /* grains at most (DENSITY 48) */
#define NG_MIN 4u                /* shedding stops here */
#define CAP_UP_BLOCKS 2756u      /* the cap rises again every 2 s */
#define POS_Q 12u                /* grain positions: Q12 source samples */
#define C4_INC 1024              /* at C4: 11 025 / 44 100 of a source sample a sample, Q12 */
#define SPAWN_MAX 4u             /* new grains a block at most */
#define CENT_Q16 38              /* a cent as a Q16 factor: 2^(1/1200) - 1 = 0.000578 */

typedef struct {
    int32_t env;                 /* Q24 */
    uint32_t seq;                /* when it was latched (the oldest is stolen first) */
    int8_t id;                   /* its 13EDO step (STEP_LO..STEP_HI) */
    int8_t pend;                 /* a step waiting for this voice to fade out (when pending) */
    uint8_t pending;             /* (all-zero voice: silent, nothing pending: the empty state) */
    uint8_t held;                /* latched: fading in or sounding */
    uint8_t fast;                /* fading out in STEAL_MS (shed) */
} voice_t;

typedef struct {
    uint32_t pos;                /* Q12 source samples */
    int32_t inc;                 /* Q12 a sample (negative: backwards) */
    uint32_t tw, wstep;          /* the window's position and step, Q16 in its entries (HANN_N of them) */
    const int16_t *win;          /* its window (SHAPE when it began: a change waits for the next grain) */
    int32_t amp, gl, gr;         /* its level and its pan, Q15 */
    uint8_t on;
} grain_t;

static struct {
    voice_t v[NV];
    grain_t g[NG];
    uint32_t seq, rng;
    uint32_t head;               /* the reading position, Q12 source samples */
    uint32_t acc;                /* samples since the last grain */
    uint32_t cap, cap_t;         /* the grain cap (shedding) and blocks since it last rose */
    int32_t f_ic1[2], f_ic2[2];  /* the filter's states, left and right */
    lfo_t flfo;                  /* the filter LFO (lfo.c) */
    int32_t g_last;              /* the master gain of the last block, Q8 */
    uint8_t rq_tail;             /* ISR: the next request to take */
    volatile uint8_t rq_head;    /* main loop: the next free entry */
    volatile int8_t rq[RQ_N];    /* toggle requests: a step, or CMD_ALL_OFF / CMD_SHED */
    volatile uint8_t stop_req;   /* main loop -> ISR: silence at once (app_audio_stop) */
    volatile int32_t gain_q8;    /* main loop -> ISR: MASTER, 0..256 */
    volatile int8_t pub_id[NV];  /* ISR -> main loop: each voice's step */
    volatile uint8_t pub_state[NV];   /* 0 silent, 1 fading out, 2 latched */
    volatile uint8_t pub_lvl[NV];     /* its level, 0..255 */
    volatile uint32_t pub_steals;     /* latched keys taken for new ones since boot */
    volatile uint32_t pub_sheds;      /* sheddings since boot */
    volatile uint32_t pub_grains;     /* grains sounding (the last block) */
    volatile uint32_t pub_spawned;    /* grains begun since boot (the tests) */
    volatile uint32_t pub_head;       /* the reading position, in the chosen sound's samples (the screen) */
    volatile uint32_t pub_blocks;     /* blocks rendered since boot (the tests) */
} snd = {.gain_q8 = 256, .cap = NG};

/* a grain's level against DENSITY: 1 / sqrt(overlap), Q15 (more overlap, quieter grains, about the same loudness) */
static const int16_t DENS_G[G_DENS_MAX + 1] = {0, 32767, 23170, 18918, 16384, 14654, 13377, 12385, 11585, 10922, 10362, 9880,
                                               9459, 9088, 8757, 8460, 8192, 7947, 7723, 7517, 7327, 7150, 6986, 6832,
                                               6689, 6553, 6426, 6306, 6192, 6085, 5982, 5885, 5792, 5704, 5619, 5539,
                                               5461, 5387, 5316, 5247, 5181, 5117, 5056, 4997, 4940, 4885, 4831, 4780,
                                               4730};

/* ------------------------------------------------------- main-loop side --- */
static int snd_request(int32_t cmd)              /* a toggle (a step) or CMD_ALL_OFF; 0 = the ring is full */
{
    uint8_t h = snd.rq_head, nh = (uint8_t)((h + 1u) % RQ_N);
    if (nh == snd.rq_tail)
        return 0;
    snd.rq[h] = (int8_t)cmd;
    snd.rq_head = nh;
    return 1;
}

/* ------------------------------------------------------------ ISR side --- */
static uint32_t snd_rand(void)                   /* xorshift32 */
{
    uint32_t x = snd.rng ? snd.rng : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return snd.rng = x;
}

static __attribute__((noinline)) void voice_start(uint32_t j, int32_t id)   /* a silent voice takes a step */
{
    voice_t *v = &snd.v[j];
    v->id = (int8_t)id;
    v->env = 0;
    v->held = 1;
    v->fast = 0;
    v->pending = 0;
    v->seq = ++snd.seq;
}

static __attribute__((noinline)) void snd_toggle(int32_t id)
{
    uint32_t j, best = NV;
    int32_t lo;
    if (id < STEP_LO || id > STEP_HI)
        return;
    for (j = 0; j < NV; j++) {                   /* latched: release it; a step waiting for a voice: forget it */
        voice_t *v = &snd.v[j];
        if (v->held && v->id == id) {
            v->held = 0;
            return;
        }
        if (v->pending && v->pend == id) {
            v->pending = 0;
            return;
        }
    }
    for (j = 0; j < NV; j++)                     /* still fading out: latch it again from where it is */
        if (!snd.v[j].held && snd.v[j].env && snd.v[j].id == id && !snd.v[j].pending) {
            snd.v[j].held = 1;
            snd.v[j].fast = 0;
            snd.v[j].seq = ++snd.seq;
            return;
        }
    for (j = 0; j < NV; j++)                     /* a silent voice */
        if (!snd.v[j].held && !snd.v[j].env && !snd.v[j].pending) {
            voice_start(j, id);
            return;
        }
    lo = ENV_ONE + 1;                            /* the quietest fading voice */
    for (j = 0; j < NV; j++)
        if (!snd.v[j].held && !snd.v[j].pending && snd.v[j].env < lo) {
            lo = snd.v[j].env;
            best = j;
        }
    if (best == NV) {                            /* every voice latched: the oldest goes */
        uint32_t old = 0xFFFFFFFFu;
        for (j = 0; j < NV; j++)
            if (!snd.v[j].pending && snd.v[j].seq < old) {
                old = snd.v[j].seq;
                best = j;
            }
        if (best == NV)
            return;                              /* every voice already waits for a step */
        snd.pub_steals++;
    }
    snd.v[best].held = 0;
    snd.v[best].pend = (int8_t)id;               /* a quick fade, then the new step (snd_control) */
    snd.v[best].pending = 1;
}

static __attribute__((noinline)) void snd_shed(void)   /* too much load: fewer grains */
{
    uint32_t i, k;
    snd.cap = snd.cap > NG_MIN + 4u ? snd.cap - 4u : NG_MIN;
    for (i = snd.cap, k = 0; i < NG; i++)        /* the grains above the cap end now (their windows mostly near 0) */
        if (snd.g[i].on) {
            snd.g[i].on = 0;
            k++;
        }
    snd.cap_t = 0;
    snd.pub_sheds++;
}

static __attribute__((noinline)) void snd_silence(void)
{
    uint32_t j;
    for (j = 0; j < NV; j++) {
        snd.v[j].env = 0;
        snd.v[j].held = 0;
        snd.v[j].pending = 0;
        snd.pub_state[j] = snd.pub_lvl[j] = 0;
    }
    for (j = 0; j < NG; j++)
        snd.g[j].on = 0;
    snd.acc = 0;
    snd.f_ic1[0] = snd.f_ic1[1] = snd.f_ic2[0] = snd.f_ic2[1] = 0;
    rv_clear();
    snd.rq_tail = snd.rq_head;                   /* requests made before the stop are void */
}

static void snd_requests(void)                   /* at a block's start: what the main loop asked */
{
    if (snd.stop_req) {
        snd.stop_req = 0;
        snd_silence();
        return;
    }
    while (snd.rq_tail != snd.rq_head) {
        int32_t c = snd.rq[snd.rq_tail];
        snd.rq_tail = (uint8_t)((snd.rq_tail + 1u) % RQ_N);
        if (c == CMD_SHED)
            snd_shed();
        else if (c == CMD_ALL_OFF) {
            uint32_t j;
            for (j = 0; j < NV; j++) {
                snd.v[j].held = 0;
                snd.v[j].pending = 0;
            }
        } else
            snd_toggle(c);
    }
}

static void snd_control(voice_t *v, uint32_t j, int32_t step)   /* once per block: the envelope */
{
    int32_t e = v->env;
    if (v->held) {
        e += step;
        if (e > ENV_ONE)
            e = ENV_ONE;
    } else if (e) {
        e -= v->pending || v->fast ? (int32_t)(ENV_PER_MS / STEAL_MS) : step;
        if (e < 0)
            e = 0;
    }
    v->env = e;
    if (!e)
        v->fast = 0;
    if (!e && v->pending && !v->held)  /* the stolen voice is silent: its new step starts */
        voice_start(j, v->pend);
    snd.pub_id[j] = v->id;
    snd.pub_state[j] = v->held ? 2u : v->env ? 1u : 0u;
    snd.pub_lvl[j] = (uint8_t)(v->env >> 16);
}

/* the window START..END of the chosen sound, in samples of SMP[] (at least a grain's worth; START after END: the
 * same, swapped), and the sound's own bounds *lo..*hi: a grain never reads outside them. The main loop may change the
 * sound and its START, END at any time (single aligned words): each is checked here, so a mix of old and new is safe */
static void snd_window(uint32_t *s, uint32_t *e, uint32_t *lo, uint32_t *hi)
{
    uint32_t k = snd_cur(), len = SMP_LEN[k];
    uint32_t a = set.p_start[k] <= len ? set.p_start[k] : 0u;
    uint32_t b = set.p_end[k] <= len ? set.p_end[k] : len;
    *lo = SMP_OFF[k];
    *hi = SMP_OFF[k] + len;
    if (a > b) {
        uint32_t t = a;
        a = b;
        b = t;
    }
    if (b - a < 256u) {                          /* (a window narrower than 23 ms: 23 ms; every sound has 512) */
        b = a + 256u < len ? a + 256u : len;
        a = b - 256u;
    }
    *s = *lo + a;
    *e = *lo + b;
}

/* a new grain: a sounding voice at random for its pitch and level, a place near the reading position */
static __attribute__((noinline)) void snd_spawn(uint32_t len, uint32_t s, uint32_t e, uint32_t lo, uint32_t hi)
{
    uint32_t j, nv = 0, pick, gi, ratio, travel, pos;
    uint8_t cand[NV];
    int32_t inc, e15, amp, pan;
    grain_t *g;
    for (j = 0; j < NV; j++)
        if (snd.v[j].env)
            cand[nv++] = (uint8_t)j;
    if (!nv)
        return;
    for (gi = 0; gi < snd.cap && snd.g[gi].on; gi++)
        ;
    if (gi >= snd.cap)
        return;                                  /* all grains busy: this one is skipped */
    pick = cand[snd_rand() % nv];
    e15 = snd.v[pick].env >> 9;
    amp = (int32_t)(((e15 * e15) >> 15) * DENS_G[set.g_dens <= G_DENS_MAX ? set.g_dens : 1u] >> 15);
    if (!amp)
        return;
    ratio = STEP_RATIO[snd.v[pick].id - STEP_LO];
    if (set.g_detune) {                          /* +- DETUNE cents (a straight line: close enough within 100 c) */
        int32_t r = (int32_t)(snd_rand() >> 17) - 16384;   /* -16384..16383 */
        ratio = (uint32_t)((uint64_t)ratio * (uint32_t)(65536 + ((r * (int32_t)set.g_detune * CENT_Q16) >> 14)) >> 16);
    }
    inc = (int32_t)((C4_INC * (uint64_t)ratio) >> 16);
    if (inc < 1)
        inc = 1;
    /* source samples the grain passes: its window ends a little after len (wstep rounds down), hence len + len / 64 */
    travel = (uint32_t)(((uint64_t)(len + (len >> 6) + 4u) * (uint32_t)inc) >> POS_Q) + 2u;
    if (travel + 2u >= hi - lo)                  /* (a grain longer than its sound: skipped) */
        return;
    pos = snd.head >> POS_Q;
    if (set.g_jitter) {                          /* +- JITTER % of the window's half */
        int32_t half = (int32_t)((e - s) / 2u * set.g_jitter / 100u);
        pos += (uint32_t)((int32_t)(snd_rand() % (uint32_t)(2 * half + 1)) - half);
        if ((int32_t)pos < (int32_t)s)
            pos += e - s;
        if (pos >= e)
            pos -= e - s;
    }
    if (set.g_rev && snd_rand() % 100u < set.g_rev) {
        inc = -inc;
        if (pos < lo + travel)                   /* backwards: room behind it, in its sound */
            pos = lo + travel;
    } else if (pos + travel >= hi - 2u)          /* forwards: room ahead (and for the interpolation's x1) */
        pos = hi - 2u - travel;
    g = &snd.g[gi];
    g->pos = pos << POS_Q;
    g->inc = inc;
    g->tw = 0;
    g->wstep = (HANN_N << 16) / len;
    g->win = WIN[set.g_shape < WIN_SHAPES ? set.g_shape : 0u];
    g->amp = amp;
    pan = set.g_spread ? (int32_t)((snd_rand() >> 17) % 32768u) - 16384 : 0;   /* -16384..16383 */
    pan = pan * (int32_t)set.g_spread / 100;
    g->gl = 23170 - (pan * 23170 >> 14);         /* (straight, -3 dB in the middle) */
    g->gr = 23170 + (pan * 23170 >> 14);
    g->on = 1;
    snd.pub_spawned++;
}

static __attribute__((noinline)) void snd_grains(int32_t *l, int32_t *r, uint32_t n)   /* every grain, a block */
{
    uint32_t k, live = 0;
    for (k = 0; k < NG; k++) {
        grain_t *g = &snd.g[k];
        uint32_t i, pos, tw;
        int32_t a, gl, gr;
        const int16_t *win;
        if (!g->on)
            continue;
        pos = g->pos;
        tw = g->tw;
        a = g->amp;
        gl = g->gl;
        gr = g->gr;
        win = g->win;
        for (i = 0; i < n; i++) {
            uint32_t q = pos >> POS_Q;
            int32_t x0 = MULAW[SMP[q] + 128], x1 = MULAW[SMP[q + 1u] + 128], s;
            s = x0 + (((x1 - x0) * (int32_t)(pos & ((1u << POS_Q) - 1u))) >> POS_Q);
            s = (s * win[tw >> 16] >> 15) * a >> 15;
            l[i] += s * gl >> 15;
            r[i] += s * gr >> 15;
            pos += (uint32_t)g->inc;
            tw += g->wstep;
            if (tw >= (HANN_N << 16)) {          /* its window is over */
                g->on = 0;
                break;
            }
        }
        g->pos = pos;
        g->tw = tw;
        live += g->on;
    }
    snd.pub_grains = live;
}

static __attribute__((noinline)) void snd_filter(int32_t *x, uint32_t n, uint32_t ch, const int32_t *a)
{                                                /* the ZDF state-variable low-pass, in place */
    int32_t ic1 = snd.f_ic1[ch], ic2 = snd.f_ic2[ch];
    uint32_t i;
    for (i = 0; i < n; i++) {
        int32_t v3 = x[i] - ic2;
        int32_t v1 = (int32_t)(((int64_t)a[0] * ic1 + (int64_t)a[1] * v3) >> 16);
        int32_t v2 = ic2 + (int32_t)(((int64_t)a[1] * ic1 + (int64_t)a[2] * v3) >> 16);
        ic1 = 2 * v1 - ic1;
        ic2 = 2 * v2 - ic2;
        x[i] = v2;
    }
    snd.f_ic1[ch] = ic1;
    snd.f_ic2[ch] = ic2;
}

/* the filter LFO, once a block: its value (0..65535, LOW .. HIGH), the cutoff on the PRESETS scale in 1/256 steps,
 * the coefficients between the two nearest entries (the scale is exponential in Hz: a straight line is a smooth sweep) */
static __attribute__((noinline)) void snd_lfo_coef(int32_t *a, uint32_t n)
{
    uint32_t k, m;
    int32_t u, pos, lo = set.lfo_lo, hi = set.lfo_hi, f;
    u = (int32_t)lfo_step(&snd.flfo, set.lfo_rate, set.lfo_shape, n);
    lo = lo > FILT_OPEN ? FILT_OPEN : lo;
    hi = hi > FILT_OPEN ? FILT_OPEN : hi;
    pos = (lo << 8) + (int32_t)(((int64_t)(hi - lo) * u) >> 8);   /* 1/256 steps of the scale */
    k = (uint32_t)pos >> 8;
    f = pos & 255;
    for (m = 0; m < 3u; m++)
        a[m] = k >= FILT_N - 1u ? FILT_A[FILT_N - 1u][m]
                                : FILT_A[k][m] + ((FILT_A[k + 1u][m] - FILT_A[k][m]) * f >> 8);
}

static inline int32_t soft(int32_t x)            /* the limiter: SOFT, interpolated, odd */
{
    uint32_t a = (uint32_t)(x < 0 ? -x : x), k = a >> SOFT_SHIFT;
    int32_t y;
    if (k >= SOFT_N)
        y = SOFT[SOFT_N];
    else
        y = SOFT[k] + (((SOFT[k + 1u] - SOFT[k]) * (int32_t)(a & ((1u << SOFT_SHIFT) - 1u))) >> SOFT_SHIFT);
    return x < 0 ? -y : y;
}

static void app_audio(int32_t *out, uint32_t n)
{
    int32_t l[CTL], r[CTL];
    uint32_t i, j, pkt, ms, s, e, lo, hi, len, iv, spawned = 0;
    int32_t g0, g1, step;
    while (midi_in_take(&pkt, 0))                /* no MIDI in (docs/SPEC.md): drained so the ring never fills */
        ;
    snd_requests();
    if (n > CTL)
        n = CTL;
    for (i = 0; i < n; i++)
        l[i] = r[i] = 0;
    ms = FADE_MS[set.fade < FADE_N ? set.fade : 0];
    step = (int32_t)(ENV_PER_MS / ms);           /* one divide a block */
    if (step < 1)
        step = 1;
    for (j = 0; j < NV; j++)
        snd_control(&snd.v[j], j, step);
    if (snd.cap < NG && ++snd.cap_t >= CAP_UP_BLOCKS) {   /* shedding wears off */
        snd.cap++;
        snd.cap_t = 0;
    }
    /* the reading position: SCAN % of real time through START..END */
    snd_window(&s, &e, &lo, &hi);
    snd.head += (uint32_t)G_SCAN_PCT[set.g_scan < G_SCAN_N ? set.g_scan : 0u] * n * C4_INC / 100u;
    if ((snd.head >> POS_Q) < s || (snd.head >> POS_Q) >= e)
        snd.head = (s + ((snd.head >> POS_Q) >= e ? ((snd.head >> POS_Q) - e) % (e - s) : 0u)) << POS_Q;
    snd.pub_head = (snd.head >> POS_Q) - lo;     /* in the chosen sound's samples */
    /* new grains: one every SIZE / DENSITY */
    len = (uint32_t)G_SIZE_MS[set.g_size < G_SIZE_N ? set.g_size : 0u] * 441u / 10u;
    iv = len / (set.g_dens >= 1u && set.g_dens <= G_DENS_MAX ? set.g_dens : 1u);
    snd.acc += n;
    while (snd.acc >= iv && spawned < SPAWN_MAX) {
        snd.acc -= iv;
        snd_spawn(len, s, e, lo, hi);
        spawned++;
    }
    if (snd.acc > iv)                            /* (more than SPAWN_MAX due: the rest is dropped) */
        snd.acc = iv;
    snd_grains(l, r, n);
    if (set.lfo_rate && set.lfo_rate <= RATE_MAXI) {
        int32_t a[3];
        snd_lfo_coef(a, n);
        snd_filter(l, n, 0, a);
        snd_filter(r, n, 1, a);
    } else if (set.filter < FILT_OPEN) {
        snd_filter(l, n, 0, FILT_A[set.filter]);
        snd_filter(r, n, 1, FILT_A[set.filter]);
    }
    rv_render(l, r, l, r, n, (int32_t)(set.rv_level <= 100u ? set.rv_level : 100u) * 256 / 100, set.rv_decay,
              set.rv_tone, set.rv_pre);
    g0 = snd.g_last;
    g1 = snd.gain_q8;
    snd.g_last = g1;
    for (i = 0; i < n; i++) {
        int32_t g = (g0 * (int32_t)(CTL - i) + g1 * (int32_t)i) >> 5;
        out[2u * i] = soft(l[i] * g >> 8);
        out[2u * i + 1u] = soft(r[i] * g >> 8);
    }
    snd.pub_blocks++;
}

static void app_audio_stop(void) { snd.stop_req = 1; }
