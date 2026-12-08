/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 Hans Tammen */
/* Host test of Granulist (firmware/app/) on the host platform (tests/host_platform.h): the screen (drawn, lazy, the
 * layout lint), the controls, the grains (pitch from the latched keys in 13EDO, START..END, SCAN, SIZE, DENSITY,
 * JITTER, SPREAD, REVERSE, DETUNE; never a read outside the sound, at the extremes too: run it under ASan), silence
 * when nothing is latched, shedding, the reverb, the LFO page, the player, the settings record. Screens in
 * build/shots/. Prove each new check can fail (break the code once, watch it go red).
 * Its sounds are tests/samples/ (DX100_Deep2.aif, inside.wav), not samples/: tests/run_tests.sh makes their header.
 *   python3 tools/gen_sample.py tests/samples build/gen_test/sample_data.h
 *   cc -O1 -Ibuild/gen_test -Ibuild/gen -Ifirmware/src -Ifirmware/app -Itests -o build/host/app_test tests/app_test.c -lm
 *   build/host/app_test */
#include "host_platform.h"
#include <math.h>
#include <stddef.h>

static int failed;
static void check(const char *what, int ok)
{
    printf("%-64s %s\n", what, ok ? "ok" : "FAIL");
    failed += !ok;
}

static void frames(uint32_t n)
{
    while (n--)
        host_frame();
}

static void press(uint32_t b)                    /* a tap: down one frame, up the next */
{
    host_press(b, 1);
    host_frame();
    host_press(b, 0);
    host_frame();
}

static void key(uint32_t k)                      /* a key tapped */
{
    fm1_in.notes |= 1u << k;
    host_frame();
    fm1_in.notes &= ~(1u << k);
    host_frame();
}

static void lint(const char *what)
{
    check(what, host_clipped == 0u);
    if (host_clipped)
        printf("  (%u, the last: %s)\n", host_clipped, host_clip_what);
    host_clipped = 0;
}

#define SEC 44100u
static int32_t buf[2 * (4 * SEC + CTL)];         /* up to 4 s, stereo (+ a block: render rounds up to whole blocks) */

static void render(uint32_t n)                   /* n frames (a multiple of CTL), the main loop every ~16 ms */
{
    uint32_t i;
    for (i = 0; i < n; i += 704u) {              /* 22 blocks = 16 ms */
        uint32_t m = n - i < 704u ? n - i : 704u;
        host_render(buf + 2u * i, m);
        host_frame();
    }
}

static int32_t peak(uint32_t from, uint32_t n)
{
    int32_t p = 0;
    uint32_t i;
    for (i = from; i < from + n; i++) {
        int32_t a = buf[2u * i] < 0 ? -buf[2u * i] : buf[2u * i];
        int32_t b = buf[2u * i + 1u] < 0 ? -buf[2u * i + 1u] : buf[2u * i + 1u];
        p = a > p ? a : p;
        p = b > p ? b : p;
    }
    return p;
}

static int32_t max_jump(uint32_t n)              /* the largest step between neighbouring samples (a click) */
{
    int32_t m = 0;
    uint32_t i;
    for (i = 1; i < n; i++) {
        int32_t d = buf[2u * i] - buf[2u * i - 2u];
        d = d < 0 ? -d : d;
        m = d > m ? d : m;
    }
    return m;
}

static double freq_of(uint32_t from, uint32_t n)   /* rising zero crossings, interpolated, left channel */
{
    double first = -1, last = -1;
    uint32_t i, c = 0;
    for (i = from + 1u; i < from + n; i++) {
        int32_t a = buf[2u * (i - 1u)], b = buf[2u * i];
        if (a < 0 && b >= 0) {
            double t = (double)(i - 1u) + (double)(-a) / (double)(b - a);
            if (first < 0)
                first = t;
            else
                c++;
            last = t;
        }
    }
    return c ? (double)c * SEC / (last - first) : 0;
}

static double hf(uint32_t from, uint32_t n)      /* high-frequency energy: the mean of the first difference */
{
    double s = 0;
    uint32_t i;
    for (i = from + 1u; i < from + n; i++)
        s += fabs((double)(buf[2u * i] - buf[2u * i - 2u]));
    return s / n;
}

static uint32_t held(void) { return voices_held(); }

static void quiet(void)                          /* every voice gone, the settings as at power-on */
{
    app_audio_stop();
    render(CTL);
    set_defaults();
    set.fade = 0;                                /* 0.1 s: the tests do not wait */
    set.rv_level = 0;                            /* dry: the pitch and silence checks (the reverb has its own) */
    host_frame();
    render(CTL * 4u);
}


static uint32_t IN;                              /* inside.wav's place among the sounds (the louder tests use it) */

static uint32_t sound_named(const char *name)
{
    uint32_t k;
    for (k = 0; k < SMP_SOUNDS; k++)
        if (str_eq(SMP_NAME[k], name))
            return k;
    return 0;
}

static void part(uint32_t k, uint32_t a, uint32_t b)   /* sound k, START and END in 0.1 % of it */
{
    set.sound = (uint8_t)k;
    set.p_start[k] = (uint32_t)((uint64_t)SMP_LEN[k] * a / 1000u);
    set.p_end[k] = (uint32_t)((uint64_t)SMP_LEN[k] * b / 1000u);
}

static uint32_t live(void)                       /* grains sounding now */
{
    uint32_t k, n = 0;
    for (k = 0; k < NG; k++)
        n += snd.g[k].on;
    return n;
}

static int fresh(uint32_t k)                    /* a grain begun in the block just rendered */
{
    return snd.g[k].on && snd.g[k].tw <= (uint32_t)CTL * snd.g[k].wstep;
}

/* ---------------------------------------------------------------- screen --- */
static void screen(void)
{
    host_boot();
    host_frame();
    check("boot: the power-on note (name and version)", msg_on());
    lint("boot: layout lint");
    host_png("build/shots/main.png");
    host_frame();
    check("lazy: nothing changed, nothing sent to the panel", host_blits == 0u);
    frames(200);
    check("the power-on note ends", !msg_on());
    check("the defaults: sound 1, every sound whole, 100 ms grains x 4, SCAN 5 %",
          set.sound == 0u && set.p_start[0] == 0u && set.p_end[0] == SMP_LEN[0] && set.p_start[IN] == 0u &&
          set.p_end[IN] == SMP_LEN[IN] && G_SIZE_MS[set.g_size] == 100u && set.g_dens == 4u &&
          G_SCAN_PCT[set.g_scan] == 5u);
    host_turn(EN_K1, 99);
    host_turn(EN_K2, 99);
    host_turn(EN_K3, 10);
    host_turn(EN_K4, -99);
    host_frame();
    check("MAIN: KNOB 1..4: SIZE 1 s, DENSITY 48 (clamped), JITTER 30 %, SPREAD 0 (clamped)",
          G_SIZE_MS[set.g_size] == 1000u && set.g_dens == G_DENS_MAX && G_DENS_MAX == 48 && set.g_jitter == 30u &&
          set.g_spread == 0u);
    {
        char a[16], b[16], c[16], d[16];
        uint32_t max;
        knob_text(a, 0, knob_val(0, &max));
        knob_text(b, 1, knob_val(1, &max));
        knob_text(c, 2, knob_val(2, &max));
        knob_text(d, 3, knob_val(3, &max));
        check("MAIN: \"1000 ms\", \"x 48\", \"30 %\", \"0 %\"", str_eq(a, "1000 ms") && str_eq(b, "x 48") &&
                                                                     str_eq(c, "30 %") && str_eq(d, "0 %"));
    }
    host_turn(EN_ALGO, -99);
    host_frame();
    check("ALGO: SCAN down to FROZEN", G_SCAN_PCT[set.g_scan] == 0u);
    lint("layout lint: MAIN at its edges");
    press(B_ENV);
    check("ENV: the GRAIN page, its LED lit", ui.page == PG_GRAIN && host_led[panel.btn[B_ENV]]);
    host_turn(EN_K1, 6);
    host_turn(EN_K2, 99);
    host_turn(EN_K3, 5);
    host_turn(EN_K4, 2);
    host_frame();
    check("GRAIN: REVERSE 30 %, DETUNE 100 c, KNOB 3 nothing, SHAPE PERC",
          set.g_rev == 30u && set.g_detune == G_DETUNE_MAX && set.g_shape == 2u && set.g_jitter == 30u);
    {
        char a[16];
        uint32_t max;
        knob_text(a, 3, knob_val(3, &max));
        check("GRAIN: SHAPE shows \"PERC\"", str_eq(a, "PERC"));
    }
    lint("layout lint: the GRAIN page");
    host_png("build/shots/grain.png");
    press(B_ENV);
    check("ENV again: MAIN", ui.page == PG_MAIN && !host_led[panel.btn[B_ENV]]);
    set_defaults();
    host_frame();
    key(13);
    render(SEC / 2u);
    host_frame();
    lint("layout lint: playing");
    host_png("build/shots/playing.png");
    key(13);
}

/* ---------------------------------------------------------------- grains --- */
static void grains(void)
{
    uint32_t i, k, s, e, lo, hi;
    quiet();
    render(SEC / 2u);
    check("nothing latched: exact silence, no grains", peak(0, SEC / 2u) == 0 && live() == 0u);
    part(IN, 250, 350);                          /* the louder passage */
    host_frame();
    key(13);
    render(SEC);
    check("C4 latched: grains sound", peak(SEC / 2u, SEC / 2u) > 1000 && snd.pub_spawned > 0u);
    {   /* DENSITY 4: about 4 grains at once */
        uint32_t sum = 0;
        for (i = 0; i < 400u; i++) {
            host_render(buf, CTL);
            sum += live();
        }
        check("DENSITY 4: about 4 grains at once", sum > 400u * 3u && sum < 400u * 5u);
    }
    for (k = 0; k < NG; k++)                     /* C4: every grain at a quarter of a source sample a sample */
        if (snd.g[k].on && snd.g[k].inc != C4_INC)
            break;
    check("C4: grains read the sound as recorded (a quarter source sample a sample)", k == NG);
    key(13);
    key(26);                                     /* C5 */
    render(SEC);
    for (k = 0; k < NG; k++)
        if (snd.g[k].on && snd.g[k].inc != 2 * C4_INC)
            break;
    check("C5: an octave up, twice the rate", k == NG && live() > 0u);
    key(26);
    key(14);                                     /* one 13EDO step above C4 */
    render(SEC);
    for (k = 0; k < NG; k++)
        if (snd.g[k].on && abs(snd.g[k].inc - (int32_t)lround(C4_INC * pow(2.0, 1.0 / 13))) > 1)
            break;
    check("one step up: 2^(1/13) the rate (92.3 cents)", k == NG && live() > 0u);
    key(14);
    render(SEC * 2u);
    check("released (0.1 s fade, 1 s of grains): exact silence", peak(SEC, SEC) == 0 && live() == 0u);

    /* two keys: the grains take both pitches */
    key(13);
    key(26);
    {
        uint32_t c4 = 0, c5 = 0, other = 0;
        for (i = 0; i < 1500u; i++) {
            host_render(buf, CTL);
            for (k = 0; k < NG; k++)
                if (fresh(k)) {   /* just begun */
                    c4 += snd.g[k].inc == C4_INC;
                    c5 += snd.g[k].inc == 2 * C4_INC;
                    other += snd.g[k].inc != C4_INC && snd.g[k].inc != 2 * C4_INC;
                }
        }
        check("C4 and C5 latched: grains at both pitches, no other", c4 > 10u && c5 > 10u && other == 0u);
    }
    key(13);
    key(26);
    render(SEC * 2u);

    /* SCAN: frozen, then 100 % of real time */
    part(IN, 0, 1000);
    set.g_scan = 0;
    host_frame();
    {
        uint32_t h0 = snd.head;
        render(SEC / 2u);
        check("SCAN FROZEN: the reading position stays", snd.head == h0);
        set.g_scan = 12;                         /* 100 % */
        host_frame();
        h0 = snd.head;
        for (i = 0; i < 1378u; i++)
            host_render(buf, CTL);
        check("SCAN 100 %: a second of the sound a second", abs((int32_t)((snd.head - h0) >> POS_Q) - (int32_t)SMP_RATE) < 30);
    }
    /* START..END: grains begin inside (JITTER 0); SCAN wraps at END */
    part(IN, 400, 450);
    set.g_jitter = 0;
    set.g_scan = 14;                             /* 200 % */
    host_frame();
    key(13);
    snd_window(&s, &e, &lo, &hi);
    {
        uint32_t bad = 0, n = 0;
        for (i = 0; i < 6000u; i++) {
            host_render(buf, CTL);
            for (k = 0; k < NG; k++)
                if (fresh(k)) {
                    uint32_t p = snd.g[k].pos >> POS_Q;    /* a block read since: a few samples on */
                    bad += p + 40u < s || p >= e + 40u;
                    n++;
                }
            bad += (snd.head >> POS_Q) < s || (snd.head >> POS_Q) >= e;
        }
        check("START 40 %, END 45 %: every grain begins inside, the reading position wraps inside", bad == 0u && n > 50u);
    }
    /* REVERSE 50 %: about half backwards */
    set.g_rev = 50;
    host_frame();
    {
        uint32_t back = 0, n = 0;
        for (i = 0; i < 6000u; i++) {
            host_render(buf, CTL);
            for (k = 0; k < NG; k++)
                if (fresh(k)) {
                    back += snd.g[k].inc < 0;
                    n++;
                }
        }
        check("REVERSE 50 %: about half the grains backwards", n > 100u && back > n * 35u / 100u && back < n * 65u / 100u);
    }
    set.g_rev = 0;
    /* SPREAD 0: every grain in the middle; 100: scattered */
    set.g_spread = 0;
    host_frame();
    render(SEC / 2u);
    for (k = 0; k < NG; k++)
        if (snd.g[k].on && snd.g[k].gl != snd.g[k].gr)
            break;
    check("SPREAD 0: every grain in the middle", k == NG);
    set.g_spread = 100;
    host_frame();
    {
        uint32_t diff = 0;
        render(SEC);
        for (i = SEC / 2u; i < SEC; i++)
            diff += buf[2u * i] != buf[2u * i + 1u];
        check("SPREAD 100: left and right differ", diff > SEC / 4u);
    }
    /* DETUNE 100 c: rates scattered within +-100 cents of C4 */
    set.g_detune = 100;
    host_frame();
    {
        int32_t lo = 1 << 30, hi = 0;
        for (i = 0; i < 6000u; i++) {
            host_render(buf, CTL);
            for (k = 0; k < NG; k++)
                if (fresh(k)) {
                    lo = snd.g[k].inc < lo ? snd.g[k].inc : lo;
                    hi = snd.g[k].inc > hi ? snd.g[k].inc : hi;
                }
        }
        check("DETUNE 100 c: rates between -100 and +100 cents, spread out",
              lo >= (int32_t)(C4_INC * 0.94) && hi <= (int32_t)(C4_INC * 1.065) && hi - lo > C4_INC / 20);
    }
    key(13);
    quiet();

    /* the extremes, for ASan: the longest grains, the highest pitch, backwards and forwards, at both ends */
    {
        static const uint16_t W[3][2] = {{0, 5}, {995, 1000}, {0, 1000}};
        uint32_t w, snd_k, out = 0;
        set.g_size = (uint8_t)(G_SIZE_N - 1u);
        set.g_dens = G_DENS_MAX;
        set.g_rev = 50;
        set.g_jitter = 100;
        set.g_detune = 100;
        set.g_scan = (uint8_t)(G_SCAN_N - 1u);
        press(B_OCTUP);
        press(B_OCTUP);
        key(26);                                 /* +39: 8 x the rate */
        key(0);                                  /* +13 */
        press(B_OCTDN);
        press(B_OCTDN);
        press(B_OCTDN);
        press(B_OCTDN);
        key(0);                                  /* -39: an eighth */
        press(B_OCTUP);
        press(B_OCTUP);
        for (snd_k = 0; snd_k < SMP_SOUNDS; snd_k++)   /* every sound: its ends touch the next one's */
            for (w = 0; w < 3u; w++) {
                part(snd_k, W[w][0], W[w][1]);
                host_frame();
                render(SEC + SEC / 4u);          /* the last window's grains (1 s) end */
                for (i = 0; i < 1378u; i++) {
                    host_render(buf, CTL);
                    for (k = 0; k < NG; k++)     /* every grain reads inside the chosen sound */
                        if (snd.g[k].on && ((snd.g[k].pos >> POS_Q) < SMP_OFF[snd_k] ||
                                            (snd.g[k].pos >> POS_Q) + 1u >= SMP_OFF[snd_k] + SMP_LEN[snd_k]))
                            out++;
                }
                render(SEC);
            }
        check("the extremes (1 s grains, 8 x and 1/8, backwards, at both ends of every sound): grains, no stray reads "
              "(ASan)", snd.pub_spawned > 0u && peak(0, SEC) < 32767);
        check("... every grain inside its own sound (never into the next)", out == 0u);
        check("... 16 overlapping, 3 keys: below full scale", peak(0, SEC * 2u) < 32767);
        press(B_HOME);
        render(SEC * 2u);
    }
    /* shedding: fewer grains, and back after a while */
    quiet();
    set.g_dens = G_DENS_MAX;
    host_frame();
    key(13);
    render(SEC / 2u);
    {
        uint32_t cap = snd.cap, sheds = snd.pub_sheds;
        audio_cpu_q8 = 230;
        frames(1);
        render(CTL * 2u);
        check("CPU 90 %: fewer grains (the cap down by 4)", snd.cap == cap - 4u && snd.pub_sheds == sheds + 1u &&
                                                           live() <= cap - 4u && msg_on());
        audio_cpu_q8 = 0;
        for (i = 0; i < 3000u; i++)
            host_render(buf, CTL);
        check("... and a grain more every 2 s after", snd.cap == cap - 3u);
    }
    key(13);
    app_audio_stop();
    render(CTL);
    check("app_audio_stop: silent at once, no grains", peak(0, CTL) == 0 && live() == 0u && held() == 0u);
    quiet();
}

/* -------------------------------------------------------- shape, density --- */
static void shapes(void)
{
    uint32_t sh, i, k;
    quiet();
    part(IN, 250, 350);
    set.g_dens = 1;                              /* one grain at a time: its envelope alone */
    set.g_size = 5;                              /* 100 ms */
    set.g_jitter = 0;
    set.g_spread = 0;
    for (sh = 0; sh < WIN_SHAPES; sh++) {
        uint32_t bad = 0, n = 0;
        set.g_shape = (uint8_t)sh;
        host_frame();
        key(13);
        render(SEC / 2u);
        for (i = 0; i < 400u; i++) {
            host_render(buf, CTL);
            for (k = 0; k < NG; k++)
                if (snd.g[k].on) {
                    n++;
                    bad += snd.g[k].win != WIN[sh];
                }
        }
        key(13);
        render(SEC / 2u);
        check(sh == 0u ? "SHAPE SOFT: every new grain's window" : sh == 1u ? "SHAPE FLAT: every new grain's window"
              : sh == 2u ? "SHAPE PERC: every new grain's window" : "SHAPE SWELL: every new grain's window",
              n > 0u && bad == 0u);
    }
    check("the windows: 0 at both ends, full near the start (PERC), the middle (SOFT, FLAT), the end (SWELL)",
          WIN[0][0] == 0 && WIN[0][HANN_N] == 0 && WIN[2][0] == 0 && WIN[2][HANN_N] == 0 && WIN[3][HANN_N] == 0 &&
          WIN[0][HANN_N / 2u] == 32767 && WIN[1][HANN_N / 4u] == 32767 && WIN[2][HANN_N / 25u] > 32000 &&
          WIN[3][HANN_N - HANN_N / 25u] > 32000 && WIN[2][HANN_N / 2u] < 10000);
    {   /* PERC: a grain's loudest in its first tenth (the window, as it plays) */
        int32_t first = 0, rest = 0;
        set.g_shape = 2;
        set.g_dens = 1;
        set.g_size = 12;                         /* 1 s: one grain, alone for a while */
        set.g_scan = 0;
        host_frame();
        key(13);
        render(CTL * 4u);
        for (i = 0; i < 1378u; i++) {
            int32_t m;
            host_render(buf, CTL);
            m = peak(0, CTL);
            for (k = 0; k < NG && !snd.g[k].on; k++)
                ;
            if (k == NG)
                continue;
            if (snd.g[k].tw < (HANN_N << 16) / 10u)
                first = m > first ? m : first;
            else if (snd.g[k].tw > (HANN_N << 16) / 2u)
                rest = m > rest ? m : rest;
        }
        check("PERC: loudest at a grain's start, quiet in its second half", first > 2 * rest && first > 500);
        key(13);
    }
    quiet();
    /* DENSITY 48 with 1 s grains: up to 48 at once, no more than the cap */
    part(IN, 0, 1000);
    set.g_dens = G_DENS_MAX;
    set.g_size = 12;
    host_frame();
    key(13);
    render(SEC * 2u);
    {
        uint32_t most = 0;
        for (i = 0; i < 1378u; i++) {
            host_render(buf, CTL);
            most = live() > most ? live() : most;
        }
        check("DENSITY 48, 1 s grains: 40..48 at once", most >= 40u && most <= NG && NG == 48u);
        check("... below full scale", peak(0, CTL) < 32767);
    }
    key(13);
    quiet();
}

/* ------------------------------------------------------------ WAVE page --- */
static void wave_page(void)
{
    uint32_t i, k, vs, span, p0, other;
    quiet();
    audio_cpu_q8 = 0;
    frames(120);                                 /* (the earlier tests' messages and CPU figure gone: clean shots) */
    press(B_SCL);
    check("SEL: the WAVE page, its LED lit", ui.page == PG_WAVE && host_led[panel.btn[B_SCL]]);
    frames(2);
    lint("layout lint: the WAVE page");
    host_png("build/shots/wave.png");
    host_turn(EN_K4, 99);
    host_frame();
    check("KNOB 4: the last sound (clamped)", set.sound == SMP_SOUNDS - 1u);
    host_turn(EN_K4, -99);
    host_frame();
    check("KNOB 4: back to the first", set.sound == 0u);
    set.sound = (uint8_t)IN;
    host_frame();
    {
        char t[16];
        uint32_t max;
        knob_text(t, 3, knob_val(3, &max));
        check("SOUND shows \"n OF m\"", t[0] == (char)('1' + IN) && str_len(t) > 3u);
    }
    /* each sound its own START and END */
    other = IN ? 0u : 1u;
    if (SMP_SOUNDS > 1u) {
        uint32_t keep = set.p_start[other];
        host_turn(EN_K1, 20);
        host_frame();
        check("START on one sound leaves the other's", set.p_start[IN] > 0u && set.p_start[other] == keep);
    }
    /* zoom: the view narrows around the marker last turned; START's step narrows with it */
    set.p_start[IN] = SMP_LEN[IN] / 3u;
    ui.focus = 0;
    wave_view(&vs, &span);
    check("ZOOM 1x: the whole sound in view", vs == 0u && span == SMP_LEN[IN]);
    host_turn(EN_K3, 3);
    host_frame();
    wave_view(&vs, &span);
    check("ZOOM 8x: an eighth, START in the middle", ui.zoom == 3u && span == SMP_LEN[IN] >> 3 &&
                                                     vs + span / 2u == SMP_LEN[IN] / 3u);
    p0 = set.p_start[IN];
    host_turn(EN_K1, 1);
    host_frame();
    check("ZOOM 8x: a detent moves START 1/120 of the view", set.p_start[IN] - p0 == span / 120u);
    lint("layout lint: the WAVE page zoomed in");
    host_turn(EN_K3, 99);
    host_frame();
    wave_view(&vs, &span);
    p0 = set.p_start[IN];
    host_turn(EN_K1, -1);
    host_frame();
    check("ZOOM 256x: the view about 0.1 s of 34.5, a detent a few samples",
          ui.zoom == ZOOM_MAX && span == SMP_LEN[IN] >> 8 && p0 - set.p_start[IN] == span / 120u &&
          span / 120u < 16u);
    {
        char t[16];
        uint32_t max;
        knob_text(t, 0, knob_val(0, &max));
        check("zoomed in: START to the millisecond (\"11.5xx s\")", t[str_len(t) - 6u] == '.' && t[0] == '1');
        if (t[str_len(t) - 6u] != '.')
            printf("  (%s)\n", t);
    }
    /* the waveform: drawn from the sound itself when zoomed in, from the overview at 1x; never empty where it sounds */
    part(IN, 250, 350);
    ui.focus = 0;
    host_frame();
    for (k = 0, i = 0; i < WAVE_W; i++)
        k += ui.col[i] > 5u;
    check("ZOOM 256x in the loud passage: the columns have peaks", k > WAVE_W / 2u);
    host_png("build/shots/wave_zoom.png");
    host_turn(EN_K3, -99);
    host_frame();
    for (k = 0, i = 0; i < WAVE_W; i++)
        k += ui.col[i] > 5u;
    check("ZOOM 1x: the whole sound's peaks", k > WAVE_W / 2u);
    /* the reading position moves on the strip; nothing else is redrawn for it */
    set.g_scan = 12;                             /* 100 % */
    key(13);
    render(SEC / 2u);
    frames(16);
    {   /* (host_blits and host_pixels count one frame: summed here) */
        uint32_t n = 0, most = 0;
        for (i = 0; i < 64u; i++) {
            host_render(buf, 22u * CTL);             /* ~16 ms of audio, then the main loop */
            host_frame();
            n += host_blits;
            most = host_pixels > most ? host_pixels : most;
        }
        check("the reading position moves: the strip redrawn, never the waveform",
              n > 0u && n <= 16u && most < WAVE_W * WAVE_H);   /* (the strip, and the band's CPU figure) */
        if (!n || n > 16u || most >= WAVE_W * WAVE_H)
            printf("  (%u blits, %u pixels at most)\n", n, most);
    }
    key(13);
    set.g_scan = 0;
    frames(4);
    for (k = 0, i = 0; i < 16u; i++) {
        host_frame();
        k += host_blits;
    }
    check("lazy: the WAVE page unchanged, nothing sent", k == 0u);
    /* switching sounds: the grains go to the new sound */
    if (SMP_SOUNDS > 1u) {
        uint32_t bad = 0;
        part(other, 0, 1000);
        set.p_start[other] = 0;
        key(13);
        render(SEC * 2u);                        /* the old sound's last grains end (SIZE 100 ms) */
        for (i = 0; i < 800u; i++) {
            host_render(buf, CTL);
            for (k = 0; k < NG; k++)
                if (snd.g[k].on && ((snd.g[k].pos >> POS_Q) < SMP_OFF[other] ||
                                    (snd.g[k].pos >> POS_Q) >= SMP_OFF[other] + SMP_LEN[other]))
                    bad++;
        }
        check("another sound chosen: every grain reads it", bad == 0u && live() > 0u);
        key(13);
    }
    press(B_SCL);
    check("SEL again: MAIN", ui.page == PG_MAIN && !host_led[panel.btn[B_SCL]]);
    quiet();
}

/* ---------------------------------------------------------------- reverb --- */
static void reverb(void)
{
    int32_t tail;
    quiet();
    press(B_FX);
    check("FX: the reverb page (its LED lit)", ui.page == PG_FX && host_led[panel.btn[B_FX]]);
    host_turn(EN_K1, 20);
    host_frame();
    check("FX page: KNOB 1: level 40", set.rv_level == 40u);
    lint("layout lint: the reverb page");
    press(B_FX);
    part(IN, 250, 350);
    set.g_size = 3;                              /* 50 ms grains: gone soon after the key */
    host_frame();
    key(13);
    render(SEC);
    key(13);
    render(SEC);
    tail = peak(SEC / 2u, SEC / 2u);
    check("reverb: a tail after the grains have gone", tail > 100 && live() == 0u);
    set.rv_level = 0;
    host_frame();
    render(SEC);
    check("reverb level 0: exact silence", peak(0, SEC) == 0);
    quiet();
}

/* ------------------------------------------------------------- LFO page --- */
static void lfo_page(void)
{
    quiet();
    press(B_LFO);
    check("LFO: the LFO page", ui.page == PG_LFO && host_led[panel.btn[B_LFO]]);
    host_turn(EN_K1, 26);
    host_turn(EN_K2, -10);
    host_turn(EN_K3, 99);
    host_turn(EN_K4, 2);
    host_frame();
    check("LFO page: KNOB 1..4: rate 1.00 Hz, low 20, high 100, RANDOM",
          set.lfo_rate == 26u && RATE_CHZ[26] == 100u && set.lfo_lo == 20u && set.lfo_hi == 100u &&
          set.lfo_shape == LFO_RANDOM);
    check("LFO page: the grains and the reverb untouched", set.g_size == 5u && set.rv_level == 0u);
    host_frame();
    lint("layout lint: the LFO page");
    host_png("build/shots/lfo.png");
    host_turn(EN_K1, -99);
    host_frame();
    check("LFO page: RATE down to OFF", set.lfo_rate == 0u);
    press(B_FX);
    check("FX from the LFO page: the reverb page", ui.page == PG_FX);
    press(B_LFO);
    press(B_LFO);
    check("LFO twice: back to the waves", ui.page == PG_MAIN);
    set.lfo_rate = 5;
    host_frame();
    check("the LFO on: FILTER shows LFO, the LFO LED lit", host_led[panel.btn[B_LFO]]);
    set.lfo_rate = 0;
    host_frame();
}

/* ------------------------------------------------------- the random player --- */
static int latched_id(int32_t id)
{
    uint32_t j;
    for (j = 0; j < NV; j++)
        if (snd.pub_state[j] == 2u && snd.pub_id[j] == id)
            return 1;
    return 0;
}

static int lit(uint32_t k) { return host_led[14u + k] != 0; }

static void player(void)
{
    uint32_t i, most = 0, seen = 0, outside = 0, mine_ok = 1;
    uint64_t ids = 0;
    quiet();
    press(B_EDIT);
    check("EDIT: the player page, its LED lit", ui.page == PG_SEQ && host_led[panel.btn[B_EDIT]]);
    check("... the defaults: every 15 s, 30 s long, 4 notes, steps -6..+6",
          PL_EVERY_S[set.pl_every] == 15u && PL_LENGTH_S[set.pl_length] == 30u && set.pl_max == 4u && set.pl_lo == -6 &&
          set.pl_hi == 6);
    host_turn(EN_K1, -99);
    host_turn(EN_K2, -99);
    host_turn(EN_K3, -1);
    host_turn(EN_K4, 4);                         /* INTERVAL: 5 steps */
    host_frame();
    check("player page 1: KNOB 1..4: every 1 s, 2 s long, 3 notes, INTERVAL 5 steps",
          PL_EVERY_S[set.pl_every] == 1u && PL_LENGTH_S[set.pl_length] == 2u && set.pl_max == 3u && set.pl_int == 5u &&
          set.pl_lo == -6 && set.pl_hi == 6);
    {
        char a[16], b[16];
        uint32_t max;
        knob_text(a, 3, knob_val(3, &max));
        set.pl_int = 1;
        knob_text(b, 3, knob_val(3, &max));
        check("INTERVAL: \"5 st  462 c\", \"ALL\"", str_eq(a, "5 st  462 c") && str_eq(b, "ALL"));
        set.pl_int = 5;
    }
    lint("layout lint: player page 1, INTERVAL");
    host_png("build/shots/player1.png");
    set.pl_int = 1;
    host_frame();
    press(B_EDIT);
    check("EDIT again: player page 2 (LOW, HIGH), EDIT still lit", ui.page == PG_SEQ2 && host_led[panel.btn[B_EDIT]]);
    check("page 2 opens: LOW's and HIGH's keys flash (-6, +6: keys 7, 19)", lit(7) && lit(19) && !lit(13));
    frames(25);                                  /* 0.4 s */
    check("... once (dark 0.4 s later)", !lit(7) && !lit(19));
    host_turn(EN_K1, 4);
    host_turn(EN_K2, -4);
    host_frame();
    check("player page 2: LOW -2, HIGH +2, FROM LOW-HIGH", set.pl_lo == -2 && set.pl_hi == 2 && set.pl_max == 3u &&
                                                           set.pl_from == PL_FROM_BOUNDS);
    check("... both their keys (11, 15) flash", lit(11) && lit(15) && !lit(7));
    frames(25);
    check("... once", !lit(11) && !lit(15));
    {   /* a bound off the keys: the status strip says which OCT shows it */
        int8_t lo = set.pl_lo;
        host_turn(EN_K1, -24);                   /* -26: below the keys at OCT 0 (key -13) */
        host_frame();
        check("LOW -26 (off the keys): \"LOW: ON THE KEYS AT OCT -1\"", set.pl_lo == -26 && msg_on() &&
                                                                       str_eq(ui.msg, "LOW: ON THE KEYS AT OCT -1"));
        lint("layout lint: the OCT hint");
        host_turn(EN_K1, -13);
        host_frame();
        check("LOW -39: \"... OCT -2\"", str_eq(ui.msg, "LOW: ON THE KEYS AT OCT -2"));
        host_turn(EN_K1, 39 + lo);
        host_frame();
    }
    host_turn(EN_K3, 1);
    host_frame();
    check("KNOB 3: FROM THE KEYS (LOW and HIGH kept, greyed)", set.pl_from == PL_FROM_KEYS && set.pl_lo == -2 &&
                                                               set.pl_hi == 2);
    lint("layout lint: FROM THE KEYS");
    host_turn(EN_K1, 3);
    host_frame();
    check("FROM THE KEYS: turning LOW moves it, but no keys flash", set.pl_lo == 1 && !lit(14) && !lit(15));
    host_turn(EN_K4, 4);
    host_frame();
    {
        char w[16];
        uint32_t max;
        knob_text(w, 3, knob_val(3, &max));
        check("KNOB 4: KEYS AT OCT +1", set.pl_win == 4u && str_eq(w, "OCT +1"));
    }
    host_png("build/shots/player2_keys.png");
    host_turn(EN_K4, -9);
    host_frame();
    check("KNOB 4 down: FOLLOW", set.pl_win == 0u);
    host_turn(EN_K1, -3);
    host_turn(EN_K3, -1);
    host_frame();
    {
        char a[24], b[24];
        uint32_t max;
        knob_text(a, 0, knob_val(0, &max));
        knob_text(b, 1, knob_val(1, &max));
        check("player page 2: \"-2  235.2 Hz\", \"+2  291.1 Hz\"", str_eq(a, "-2  235.2 Hz") && str_eq(b, "+2  291.1 Hz"));
        if (!str_eq(a, "-2  235.2 Hz") || !str_eq(b, "+2  291.1 Hz"))
            printf("  (%s, %s)\n", a, b);
    }
    lint("layout lint: player page 2");
    host_png("build/shots/player2.png");
    {   /* the whole range: -39 (32.7 Hz) .. +39 (2093 Hz), independent of OCT */
        int8_t lo = set.pl_lo, hi = set.pl_hi;
        host_turn(EN_K1, -99);
        host_turn(EN_K2, 99);
        host_frame();
        check("LOW and HIGH over the whole range: -39 .. +39", set.pl_lo == STEP_LO && set.pl_hi == STEP_HI);
        lint("layout lint: player page 2 at its widest");
        set.pl_lo = lo;
        set.pl_hi = hi;
        host_frame();
    }
    press(B_EDIT);
    check("EDIT a third time: the waves", ui.page == PG_MAIN);
    press(B_EDIT);
    {
        char a[16], b[16], c[16];
        fmt_secs(a, 45);
        fmt_secs(b, 120);
        fmt_secs(c, 450);
        check("texts: \"45 s\", \"2 min\", \"7.5 min\"", str_eq(a, "45 s") && str_eq(b, "2 min") && str_eq(c, "7.5 min"));
    }
    host_turn(EN_K2, 99);
    host_turn(EN_K1, 99);
    host_frame();
    lint("layout lint: player page 1 at its widest");
    host_turn(EN_K1, -99);
    host_turn(EN_K2, -99);
    host_frame();

    key(13);                                     /* your drone, C4 (step 0, inside the player's range) */
    render(CTL * 8u);
    press(B_OCTUP);                              /* OCT moves the keys, not the player's steps */
    press(B_PLAY);
    check("PLAY: the player runs, its LED lit", pl.on && host_led[panel.btn[B_PLAY]]);
    lint("layout lint: the player page, running");
    host_png("build/shots/player.png");
    for (i = 0; i < 20u * 63u; i++) {            /* 20 s of 16 ms frames, the audio between them */
        uint32_t k;
        host_frame();
        host_render(buf, 704u);
        most = pl.n > most ? pl.n : most;
        for (k = 0; k < pl.n; k++) {
            ids |= 1ull << (pl.id[k] + 40);
            outside += pl.id[k] < -2 || pl.id[k] > 2;
        }
        mine_ok &= latched_id(0);
        seen += pl.n > 0u;
    }
    check("the player: notes come and go (more than 3 steps used in 20 s)", __builtin_popcountll(ids) > 3);
    check("the player: MAX 3 notes at once at most", most <= 3u && most >= 2u);
    check("the player: only LOW..HIGH (steps -2..+2), OCT +1 notwithstanding", outside == 0u);
    press(B_OCTDN);
    check("the player: your drone untouched, never picked", mine_ok && !(ids & (1ull << 40)));
    {   /* FROM THE KEYS: the 27 keys at OCT +1 (steps 0..26), your C4 excepted */
        uint64_t ids2 = 0;
        uint32_t out2 = 0;
        set.pl_from = PL_FROM_KEYS;
        set.pl_max = 8;
        press(B_OCTUP);
        pl_stop();                               /* its LOW..HIGH notes gone: a clean start */
        render(SEC / 2u);
        pl_start();
        for (i = 0; i < 20u * 63u; i++) {
            uint32_t k;
            host_frame();
            host_render(buf, 704u);
            for (k = 0; k < pl.n; k++) {
                if (pl.id[k] < 0 || pl.id[k] > 26)
                    out2++;
                else
                    ids2 |= 1ull << pl.id[k];
            }
        }
        check("FROM THE KEYS at OCT +1: only steps 0..26, wider than LOW..HIGH", out2 == 0u &&
                                                                               __builtin_popcountll(ids2) > 6);
        press(B_OCTDN);
        set.pl_win = 1;                          /* KEYS AT OCT -2: steps -39..-13, whatever OCT is */
        pl_stop();
        render(SEC / 2u);
        pl_start();
        ids2 = 0;
        out2 = 0;
        for (i = 0; i < 20u * 63u; i++) {
            uint32_t k;
            host_frame();
            host_render(buf, 704u);
            for (k = 0; k < pl.n; k++) {
                if (pl.id[k] < -39 || pl.id[k] > -13)
                    out2++;
                else
                    ids2 |= 1ull << (pl.id[k] + 39);
            }
        }
        check("KEYS AT OCT -2 (at OCT 0): only steps -39..-13", out2 == 0u && __builtin_popcountll(ids2) > 6);
        {   /* INTERVAL 5 over LOW..HIGH -39..+39: only the chain of fourths through C4 (..., -10, -5, 0, 5, 10, ...) */
            uint32_t bad = 0, used = 0, low = 0, high = 0;
            uint8_t seen[STEP_N] = {0};
            set.pl_win = 0;
            set.pl_from = PL_FROM_BOUNDS;
            set.pl_lo = STEP_LO;
            set.pl_hi = STEP_HI;
            set.pl_int = 5;
            set.pl_max = 10;
            pl_stop();
            render(SEC / 2u);
            pl_start();
            for (i = 0; i < 20u * 63u; i++) {
                uint32_t k;
                host_frame();
                host_render(buf, 704u);
                for (k = 0; k < pl.n; k++) {
                    bad += ((pl.id[k] % 5) + 5) % 5 != 0;
                    seen[pl.id[k] - STEP_LO] = 1;
                }
            }
            for (i = 0; i < STEP_N; i++)
                if (seen[i]) {
                    used++;
                    low += (int32_t)i + STEP_LO < 0;
                    high += (int32_t)i + STEP_LO > 0;
                }
            check("INTERVAL 5: only steps a multiple of 5 from C4, low and high alike", bad == 0u && used > 8u &&
                  low > 0u && high > 0u);
            set.pl_int = 13;                     /* the octaves of C4 only: -39, -26, -13, 0 (yours), 13, 26, 39 */
            pl_stop();
            render(SEC / 2u);
            pl_start();
            bad = 0;
            for (i = 0; i < 10u * 63u; i++) {
                uint32_t k;
                host_frame();
                host_render(buf, 704u);
                for (k = 0; k < pl.n; k++)
                    bad += pl.id[k] % 13 != 0 || pl.id[k] == 0;
            }
            check("INTERVAL 13: only C4's octaves, your C4 left alone", bad == 0u);
            set.pl_int = 1;
            set.pl_lo = -2;
            set.pl_hi = 2;
        }
        set.pl_win = 0;
        set.pl_from = PL_FROM_BOUNDS;
        set.pl_max = 3;
        pl_stop();                               /* a clean start for the next checks: LOW..HIGH again */
        render(SEC / 2u);
        pl_start();
    }
    check("the player: sounding most of the time", seen > 20u * 63u * 3u / 4u);
    {   /* a tap on one of its notes takes it over */
        int32_t id;
        while (!pl.n) {
            host_frame();
            host_render(buf, 704u);
        }
        id = pl.id[0];
        key((uint32_t)(id + KEY_MID));
        for (i = 0; i < 6u * 63u; i++) {         /* 6 s: longer than its 3 s at most */
            host_frame();
            host_render(buf, 704u);
        }
        check("a key on one of its notes: yours now, still sounding after its time", latched_id(id) && !pl_take(id));
        press(B_PLAY);
        render(SEC / 2u);
        check("PLAY again: the player stops, its notes fade; yours (two) stay", !pl.on && held() == 2u &&
                                                                               latched_id(0) && latched_id(id) &&
                                                                               !host_led[panel.btn[B_PLAY]]);
        key((uint32_t)(id + KEY_MID));
    }
    {   /* every voice latched: the player waits, it never steals */
        uint32_t k, steals = snd.pub_steals;
        for (k = 0; k < 27u; k++)
            if (k != 13u) {
                key(k);
                render(CTL * 4u);
            }
        press(B_PLAY);
        for (i = 0; i < 4u * 63u; i++) {
            host_frame();
            host_render(buf, 704u);
        }
        check("27 drones latched: the player adds none, steals none", pl.n == 0u && snd.pub_steals == steals &&
                                                                      held() == 27u);
        press(B_HOME);
        render(SEC / 2u);
        check("HOME: everything off, the player too", !pl.on && held() == 0u);
    }
    press(B_EDIT);
    press(B_EDIT);
    quiet();
}


/* ---------------------------------------------------------------- record --- */
static void record(void)
{
    host_boot();
    set_defaults();
    set.sound = (uint8_t)IN;
    set.p_start[IN] = 12345;
    set.p_end[IN] = 45678;
    set.p_end[0] = 999;
    set.g_size = 7;
    set.g_dens = 9;
    set.g_scan = 2;
    set.g_jitter = 44;
    set.g_rev = 15;
    set.g_detune = 20;
    set.g_shape = 3;
    set.lfo_rate = 5;
    set.pl_int = 5;
    host_frame();
    press(B_SAVE);
    check("SAVE: saved", ui.saved == 1);
    set_defaults();
    data_load();
    check("power-on: the saved settings", set.sound == IN && set.p_start[IN] == 12345u && set.p_end[IN] == 45678u &&
                                          set.p_end[0] == 999u && set.g_shape == 3u && set.g_size == 7u &&
                                          set.g_dens == 9u && set.g_scan == 2u && set.g_jitter == 44u &&
                                          set.g_rev == 15u && set.g_detune == 20u && set.lfo_rate == 5u &&
                                          set.pl_int == 5u);
    host_press(B_SAVE, 1);
    frames(40);
    host_press(B_SAVE, 0);
    host_frame();
    check("SAVE held: the defaults, not saved", set.p_start[IN] == 0u && set.sound == 0u && set.g_dens == 4u);
    {
        settings_t bad;
        memset(&bad, 0xEE, sizeof bad);
        store_save(SET_SLOT, APP_ID, &bad, sizeof bad);
        data_load();
        check("a damaged record: every value clamped", set.sound < SMP_SOUNDS && set.p_start[0] <= SMP_LEN[0] &&
                                                       set.p_end[IN] <= SMP_LEN[IN] &&
                                                       set.g_size < G_SIZE_N && set.g_dens >= 1u &&
                                                       set.g_dens <= G_DENS_MAX && set.g_scan < G_SCAN_N &&
                                                       set.g_jitter <= 100u && set.g_detune <= G_DETUNE_MAX &&
                                                       set.oct >= -2 && set.oct <= 2 && set.pl_int <= PL_INT_MAX);
        store_save(SET_SLOT, 0x7A13ED0Fu, &bad, sizeof bad);   /* Thirteen's id */
        data_load();
        check("another app's record (Thirteen's): the defaults", set.g_dens == 4u && set.p_end[0] == SMP_LEN[0]);
    }
    {   /* a v1.0 record (version 1, one sound, START and END in 0.1 %): sound 1 gets them, the rest the defaults */
        settings_t old;
        memset(&old, 0, sizeof old);
        old.ver = 1;
        old.g_start = 250;
        old.g_end = 500;
        old.g_size = 3;
        old.g_dens = 2;
        old.oct = 1;
        store_save(SET_SLOT, APP_ID, &old, (uint32_t)offsetof(settings_t, sound));
        data_load();
        check("a v1.0 record: its START 25 %, END 50 % now sound 1's; its other values; sound 1 chosen",
              set.p_start[0] == SMP_LEN[0] / 4u && set.p_end[0] == SMP_LEN[0] / 2u && set.g_size == 3u &&
              set.g_dens == 2u && set.oct == 1 && set.sound == 0u && set.p_end[IN] == SMP_LEN[IN]);
    }
}

int main(void)
{
    if (system("mkdir -p build/shots") != 0)
        return 1;
    IN = sound_named("INSIDE");
    screen();
    grains();
    shapes();
    wave_page();
    reverb();
    lfo_page();
    player();
    record();
    printf(failed ? "app test FAILED (%d)\n" : "app test passed\n", failed);
    return failed != 0;
}
