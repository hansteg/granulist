/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Hans Tammen */
/* The panel (docs/SPEC.md "Controls", "The screen"): the keys latch drones, the encoders set the sound, the LEDs show
 * what sounds, and one screen: the 13 steps as a circle (what is latched, what still fades out), the fade, scan
 * and filter, the wave mix as four bars, a status strip. Fixed colours (dark, one amber accent). Every area is drawn
 * lazily: a signature of what it shows, redrawn on a change or when the platform drew over the screen (app_redraw). */
#define C_BG RGB(14, 14, 18)
#define C_SURF RGB(34, 34, 42)
#define C_TEXT RGB(240, 240, 240)
#define C_MID RGB(150, 150, 160)
#define C_DIM RGB(70, 70, 82)
#define C_ACC RGB(255, 170, 40)
#define C_FADE RGB(140, 92, 28)

enum { A_BAND, A_CIRCLE, A_PARAMS, A_MIX, A_STATUS, NAREAS };
enum { PG_MAIN, PG_FX, PG_LFO, PG_GRAIN, PG_SEQ, PG_SEQ2, PG_WAVE, NPAGES };   /* what KNOB 1..4 set and the lower area shows:
                                                 * MAIN (SIZE, DENSITY, JITTER, SPREAD), FX (the reverb), LFO (the filter's),
                                                 * GRAIN (on ENV: REVERSE, DETUNE, -, SHAPE), SEQ and SEQ2 (the
                                                 * player, on EDIT), WAVE (on SEL: START, END, ZOOM,
                                                 * SOUND; the waveform in place of the circle and the values) */

#define BAND_H 18
#define TOP_Y 22                 /* the circle (left) and the three values (right): 22..142 */
#define TOP_H 120
#define MIX_Y 146                /* the knob rows: 146..218 */
#define MIX_H 72
#define STATUS_Y 222
#define WAVE_H 98                /* the WAVE page: the waveform 22..120, then the reading position and the view's ends */
#define WAVE_W 240               /* columns */
#define WAVE_MID 58              /* its middle line, in the waveform's own y */
#define WAVE_AMP 38              /* the largest peak, pixels either side */
#define ZOOM_MAX 8               /* 1x .. 256x */
#define HOLD_MS 500u             /* SAVE held: the defaults */
#define MSG_MS 1500u
#define BOUNDS_MS 300u           /* LOW's and HIGH's keys flash once, this long */
#define CPU_SHOW_MS 1000u        /* the band's CPU figure: the highest load of the last second */
#define SHED_Q8 205              /* load shedding above 80 % (audio_cpu_q8 is /256, averaged over ~93 ms) ... */
#define SHED_MS 150u             /* ... at most one drone every 150 ms (the average needs that long to follow) */

static struct {
    uint32_t last_buttons, last_notes;
    uint32_t down_ms[NB];
    uint8_t hold_done[NB];
    const char *msg;
    uint32_t msg_until;
    int8_t saved;                /* the last SAVE: 1 saved, -1 failed (the tests) */
    uint8_t page;                /* PG_MAIN, or the page its button toggled */
    int8_t last_id;              /* the last step a key toggled (the circle's centre) */
    uint8_t touched;             /* a key was played since boot */
    uint32_t frames;
    int32_t master_q8;
    uint32_t steals_seen, sheds_seen;
    uint32_t cpu_peak, cpu_shown;  /* the load, % (the highest since cpu_at; what the band shows) */
    uint32_t cpu_at, shed_at;
    uint32_t sig[NAREAS];
    uint32_t msg_gen;            /* counts the messages: one text in msg_buf can change (the status strip's signature) */
    char msg_buf[40];
    uint32_t bounds_until;
    uint32_t head_shown;         /* the reading position the WAVE page shows, in the chosen sound's samples */
    uint8_t zoom;                /* the WAVE page: 0..ZOOM_MAX, the view 2^zoom times narrower than the sound */
    uint8_t focus;               /* the marker the view centres on: 0 START, 1 END (the last turned) */
    uint32_t col_key;            /* what col[] was computed for (the sound, the view): it is computed again only then */
    uint8_t col[WAVE_W];         /* the waveform's columns: the peak in each, 0..255 */
} ui = {.master_q8 = 256};

static void msg(const char *s)
{
    ui.msg = s;
    ui.msg_until = fm1_ms + MSG_MS;
    ui.msg_gen++;
}

static int msg_on(void) { return ui.msg && (int32_t)(ui.msg_until - fm1_ms) > 0; }

static uint32_t fnv(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static int32_t step_of_key(uint32_t k) { return (int32_t)k - KEY_MID + 13 * set.oct; }

static uint32_t pc_of(int32_t id) { return (uint32_t)(((id % 13) + 13) % 13); }   /* its place in the octave */

static uint32_t held_mask(void)                  /* bit pc: a latched voice on that step of the octave */
{
    uint32_t j, m = 0;
    for (j = 0; j < NV; j++)
        if (snd.pub_state[j] == 2u)
            m |= 1u << pc_of(snd.pub_id[j]);
    return m;
}

static uint32_t fading_mask(void)
{
    uint32_t j, m = 0;
    for (j = 0; j < NV; j++)
        if (snd.pub_state[j] == 1u)
            m |= 1u << pc_of(snd.pub_id[j]);
    return m;
}

static uint32_t voices_held(void)
{
    uint32_t j, n = 0;
    for (j = 0; j < NV; j++)
        n += snd.pub_state[j] == 2u;
    return n;
}

/* ------------------------------------------------------------- drawing --- */
static void draw_band(void)                      /* the name, the octave and the voices in use */
{
    char b[24];
    cv_begin(240, BAND_H, C_SURF);
    cv_text_on(6, 2, &AF_S, APP_NAME, C_TEXT, C_SURF);
    str_cpy(b, "OCT ", sizeof b);
    if (set.oct > 0)
        str_cpy(b + 4, "+", 2);
    fmt_int(b + str_len(b), set.oct);
    str_cpy(b + str_len(b), "   ", 4);
    fmt_int(b + str_len(b), (int32_t)voices_held());
    str_cpy(b + str_len(b), "/27   CPU ", 11);
    fmt_int(b + str_len(b), (int32_t)ui.cpu_shown);
    str_cpy(b + str_len(b), "%", 2);
    cv_text_r(234, 2, &AF_S, b, ui.cpu_shown >= SHED_Q8 * 100u / 256u ? C_ACC : C_MID, C_SURF);
    cv_blit(0, 0);
}

static void draw_wave(void);
static void draw_wstrip(void);

static void draw_circle(void)                    /* x 0..120: the 13 steps, step 0 (C) at the top, clockwise */
{
    char b[16];
    uint32_t i, held = held_mask(), fading = fading_mask();
    const int32_t cx = 60, cy = 60;
    if (ui.page == PG_WAVE) {                    /* the WAVE page: the waveform over the whole width instead */
        draw_wave();
        return;
    }
    cv_begin(120, TOP_H, C_BG);
    for (i = 0; i < 13u; i++) {
        int32_t x = cx + DOT_X[i] - 6, y = cy + DOT_Y[i] - 6;
        if ((held >> i) & 1u)
            cv_rrect(x, y, 12, 12, 6, C_ACC, C_BG);
        else if ((fading >> i) & 1u)
            cv_rrect(x, y, 12, 12, 6, C_FADE, C_BG);
        else {
            cv_rrect(x, y, 12, 12, 6, C_DIM, C_BG);
            cv_rrect(x + 2, y + 2, 8, 8, 4, C_BG, C_DIM);
        }
    }
    if (ui.touched) {                            /* the last step played: its number and frequency */
        str_cpy(b, "STEP ", sizeof b);
        fmt_int(b + 5, (int32_t)pc_of(ui.last_id));
        cv_text_in(cx - 34, cy - 14, 68, &AF_S, b, C_TEXT, C_BG);
        fmt_chz(b, STEP_CHZ[ui.last_id - STEP_LO]);
        cv_text_in(cx - 34, cy + 1, 68, &AF_S, b, C_MID, C_BG);
    } else
        cv_text_in(cx - 34, cy - 7, 68, &AF_S, "13 EDO", C_MID, C_BG);
    cv_blit(0, TOP_Y);
}

/* ------------------------------------------------------------ WAVE page --- */
static void wave_view(uint32_t *vs, uint32_t *span)   /* the samples shown: *vs .. *vs + *span of the chosen sound */
{
    uint32_t k = snd_cur(), len = SMP_LEN[k], c = ui.focus ? set.p_end[k] : set.p_start[k];
    uint32_t w = len >> ui.zoom;
    if (w < WAVE_W)
        w = len < WAVE_W ? len : WAVE_W;
    if (c > len)
        c = len;
    *span = w;
    *vs = c < w / 2u ? 0u : c - w / 2u > len - w ? len - w : c - w / 2u;   /* around the marker, inside the sound */
}

/* each column's peak: from the overview (SMP_OVER, 1024 bins a sound) while a column spans two bins or more, else
 * from the sound itself, at most ~32 reads a column (a stride): ~8000 reads, only when the view has changed */
static void wave_cols(void)
{
    uint32_t k = snd_cur(), len = SMP_LEN[k], vs, span, c, key;
    wave_view(&vs, &span);
    key = fnv(fnv(fnv(2166136261u, k), vs), span);
    if (key == ui.col_key)
        return;
    ui.col_key = key;
    for (c = 0; c < WAVE_W; c++) {
        uint32_t a = vs + (uint32_t)((uint64_t)span * c / WAVE_W), b = vs + (uint32_t)((uint64_t)span * (c + 1u) / WAVE_W);
        uint32_t pk = 0, i;
        if (b <= a)
            b = a + 1u;
        if ((uint64_t)(b - a) * SMP_OVER_N >= 2u * (uint64_t)len) {
            uint32_t i0 = (uint32_t)((uint64_t)a * SMP_OVER_N / len), i1 = (uint32_t)((uint64_t)b * SMP_OVER_N / len);
            for (i = i0; i < i1 && i < SMP_OVER_N; i++)
                pk = SMP_OVER[k][i] > pk ? SMP_OVER[k][i] : pk;
        } else {
            uint32_t st = (b - a) / 32u + 1u;
            for (i = a; i < b && i < len; i += st) {
                int32_t v = MULAW[SMP[SMP_OFF[k] + i] + 128];
                v = v < 0 ? -v : v;
                pk = (uint32_t)v > pk ? (uint32_t)v : pk;
            }
            pk = pk * 255u / 32767u;
        }
        ui.col[c] = (uint8_t)pk;
    }
}

static int32_t wave_x(uint32_t smp, uint32_t vs, uint32_t span)   /* a place's column (< 0, >= WAVE_W: off the view) */
{
    uint64_t x;
    if (smp < vs)                                /* (unsigned: the firmware's libc has no signed 64-bit divide) */
        return -1;
    x = (uint64_t)(smp - vs) * WAVE_W / span;
    return x > 2u * WAVE_W ? 2 * WAVE_W : (int32_t)x;
}

static void draw_wave(void)                      /* the waveform: the sound's name, the zoom, START..END lit */
{
    char b[24];
    uint32_t k = snd_cur(), vs, span, c, a = set.p_start[k], e = set.p_end[k];
    int32_t xs, xe, m;
    wave_cols();
    wave_view(&vs, &span);
    if (a > e) {
        uint32_t t = a;
        a = e;
        e = t;
    }
    xs = wave_x(a, vs, span);
    xe = wave_x(e, vs, span);
    cv_begin(WAVE_W, WAVE_H, C_BG);
    str_cpy(b, SMP_NAME[k], sizeof b);
    str_cpy(b + str_len(b), "   ", 4);
    fmt_int(b + str_len(b), (int32_t)k + 1);
    str_cpy(b + str_len(b), "/", 2);
    fmt_int(b + str_len(b), (int32_t)SMP_SOUNDS);
    cv_text_on(6, 2, &AF_S, b, C_TEXT, C_BG);
    str_cpy(b, "ZOOM ", 6);
    fmt_int(b + 5, 1 << ui.zoom);
    str_cpy(b + str_len(b), "x", 2);
    cv_text_r(234, 2, &AF_S, b, ui.zoom ? C_ACC : C_MID, C_BG);
    cv_rect(0, WAVE_MID, WAVE_W, 1, C_SURF);
    for (c = 0; c < WAVE_W; c++) {
        int32_t h = (int32_t)ui.col[c] * WAVE_AMP / 255;
        cv_rect((int32_t)c, WAVE_MID - h, 1, 2 * h + 1, (int32_t)c >= xs && (int32_t)c <= xe ? C_ACC : C_DIM);
    }
    for (m = 0; m < 2; m++) {                    /* START, END: a line and its letter; the one turned last brighter */
        int32_t x = m ? wave_x(set.p_end[k], vs, span) : wave_x(set.p_start[k], vs, span);
        uint16_t col = ui.focus == m ? C_TEXT : C_MID;
        if (x < 0 || x > WAVE_W)
            continue;
        if (x > WAVE_W - 2)
            x = WAVE_W - 2;
        cv_rect(x, WAVE_MID - WAVE_AMP - 2, 2, 2 * WAVE_AMP + 5, col);
        cv_text_on(m ? (x - 9 < 0 ? 0 : x - 9) : (x + 3 > WAVE_W - 8 ? WAVE_W - 8 : x + 3), WAVE_H - 14, &AF_S,
                   m ? "E" : "S", col, C_BG);
    }
    cv_blit(0, TOP_Y);
}

static void draw_wstrip(void)                    /* below the waveform: the reading position, the view's two ends */
{
    char b[16];
    uint32_t vs, span;
    int32_t x;
    wave_view(&vs, &span);
    cv_begin(WAVE_W, TOP_H - WAVE_H, C_BG);
    cv_rect(0, 3, WAVE_W, 1, C_DIM);
    x = wave_x(ui.head_shown, vs, span);
    if (x >= 0 && x < WAVE_W)
        cv_rect(x - 1 < 0 ? 0 : x - 1, 0, 3, 7, C_TEXT);
    fmt_pos(b, vs, ui.zoom >= 3u);
    cv_text_on(6, 8, &AF_S, b, C_MID, C_BG);
    fmt_pos(b, vs + span, ui.zoom >= 3u);
    cv_text_r(234, 8, &AF_S, b, C_MID, C_BG);
    cv_blit(0, TOP_Y + WAVE_H);
}

static void param_row(int32_t y, const char *enc, const char *val)
{
    cv_text_on(6, y, &AF_S, enc, C_MID, C_BG);
    cv_text_on(6, y + 14, &AF_M, val, C_TEXT, C_BG);
}

static void fmt_scan(char *b, uint32_t i)        /* "FROZEN", "5 %" */
{
    uint32_t pct = G_SCAN_PCT[i < G_SCAN_N ? i : 0u];
    if (!pct) {
        str_cpy(b, "FROZEN", 7);
        return;
    }
    fmt_int(b, (int32_t)pct);
    str_cpy(b + str_len(b), " %", 3);
}

static void draw_params(void)                    /* x 120..240: fade, scan, filter, each with its encoder */
{
    char b[16];
    if (ui.page == PG_WAVE) {
        draw_wstrip();
        return;
    }
    cv_begin(120, TOP_H, C_BG);
    fmt_fade(b, set.fade);
    param_row(4, "FADE  (SELECT)", b);
    fmt_scan(b, set.g_scan);
    param_row(42, "SCAN  (ALGO)", b);
    if (set.lfo_rate)                            /* the LFO sweeps it: PRESETS' cutoff waits */
        str_cpy(b, "LFO", 4);
    else
        fmt_filter(b, set.filter);
    param_row(80, "FILTER  (PRESET)", b);
    cv_blit(120, TOP_Y);
}

static const char *const KNOB_NAME[NPAGES][4] = {{"SIZE", "DENSITY", "JITTER", "SPREAD"},
                                                {"REVERB", "DECAY", "TONE", "PRE"},
                                                {"RATE", "LOW", "HIGH", "SHAPE"},
                                                {"REVERSE", "DETUNE", "", "SHAPE"},
                                                {"EVERY", "LENGTH", "MAX", "INTERVAL"},
                                                {"LOW", "HIGH", "FROM", "KEYS AT"},
                                                {"START", "END", "ZOOM", "SOUND"}};   /* "": a knob the page does not use */

static void fmt_cut(char *b, uint32_t i)         /* a cutoff on the PRESETS scale, always in Hz ("20 kHz", not OPEN) */
{
    uint32_t hz = FILT_HZ[i < FILT_N ? i : FILT_N - 1u];
    if (hz < 1000u) {
        fmt_int(b, (int32_t)hz);
        str_cpy(b + str_len(b), " Hz", 4);
    } else {
        fmt_dec(b, (int32_t)((hz + 50u) / 100u), 1);
        str_cpy(b + str_len(b), " kHz", 5);
    }
}

static uint32_t knob_val(uint32_t k, uint32_t *max)   /* KNOB k's value on the page shown, and its range */
{
    if (ui.page == PG_FX) {
        *max = k == 3u ? RV_PRE_MAX : 100u;
        return k == 0u ? set.rv_level : k == 1u ? set.rv_decay : k == 2u ? set.rv_tone : set.rv_pre;
    }
    if (ui.page == PG_LFO) {
        *max = k == 0u ? RATE_MAXI : k == 3u ? NSHAPES - 1u : FILT_OPEN;
        return k == 0u ? set.lfo_rate : k == 1u ? set.lfo_lo : k == 2u ? set.lfo_hi : set.lfo_shape;
    }
    if (ui.page == PG_SEQ) {
        *max = k == 0u ? PL_EVERY_N - 1u : k == 1u ? PL_LENGTH_N - 1u : PL_KEYS;
        if (k == 3u) {
            *max = PL_INT_MAX - 1u;
            return set.pl_int - 1u;              /* 0 = ALL */
        }
        return k == 0u ? set.pl_every : k == 1u ? set.pl_length : set.pl_max;
    }
    if (ui.page == PG_SEQ2) {                    /* LOW, HIGH: a step, shown from STEP_LO */
        *max = (uint32_t)(STEP_HI - STEP_LO);
        if (k == 2u) {
            *max = PL_FROM_N - 1u;
            return set.pl_from;
        }
        if (k == 3u) {
            *max = PL_WIN_N - 1u;
            return set.pl_win;
        }
        return k == 0u ? (uint32_t)(set.pl_lo - STEP_LO) : k == 1u ? (uint32_t)(set.pl_hi - STEP_LO) : 0u;
    }
    if (ui.page == PG_GRAIN) {                   /* REVERSE, DETUNE, (free), SHAPE */
        *max = k == 0u ? 100u : k == 1u ? G_DETUNE_MAX : k == 3u ? WIN_SHAPES - 1u : 1u;
        return k == 0u ? set.g_rev : k == 1u ? set.g_detune : k == 3u ? set.g_shape : 0u;
    }
    if (ui.page == PG_WAVE) {
        if (k < 2u) {                            /* START, END, as 0.1 % of the sound (the bars) */
            uint32_t c = snd_cur();
            *max = G_POS_MAX;
            return (uint32_t)((uint64_t)(k ? set.p_end[c] : set.p_start[c]) * G_POS_MAX / SMP_LEN[c]);
        }
        *max = k == 2u ? ZOOM_MAX : SMP_SOUNDS > 1u ? SMP_SOUNDS - 1u : 1u;
        return k == 2u ? ui.zoom : snd_cur();
    }
    *max = k == 0u ? G_SIZE_N - 1u : k == 1u ? G_DENS_MAX : 100u;   /* MAIN: SIZE, DENSITY, JITTER, SPREAD */
    return k == 0u ? set.g_size : k == 1u ? set.g_dens : k == 2u ? set.g_jitter : set.g_spread;
}

static int is_shape(uint32_t k) { return (ui.page == PG_LFO || ui.page == PG_GRAIN) && k == 3u; }
static int32_t shapes_n(void) { return ui.page == PG_GRAIN ? (int32_t)WIN_SHAPES : (int32_t)NSHAPES; }

static void fmt_ms(char *b, uint32_t ms)         /* "0.50 s", "1.5 s", "45 s" */
{
    if (ms < 1000u)
        fmt_dec(b, (int32_t)(ms / 10u), 2);
    else if (ms < 10000u && ms % 1000u)
        fmt_dec(b, (int32_t)(ms / 100u), 1);
    else
        fmt_int(b, (int32_t)(ms / 1000u));
    str_cpy(b + str_len(b), " s", 3);
}

static void fmt_step(char *b, int32_t id)        /* "+5  341.6 Hz", "-13  130.8 Hz" */
{
    id = id < STEP_LO ? STEP_LO : id > STEP_HI ? STEP_HI : id;
    if (id >= 0)
        str_cpy(b, "+", 2);
    else
        b[0] = 0;
    fmt_int(b + str_len(b), id);
    str_cpy(b + str_len(b), "  ", 3);
    fmt_chz(b + str_len(b), STEP_CHZ[id - STEP_LO]);
}

static void knob_text(char *b, uint32_t k, uint32_t v)
{
    if (ui.page == PG_SEQ2) {
        if (k == 2u)
            str_cpy(b, v == PL_FROM_KEYS ? "THE KEYS" : "LOW-HIGH", 9);
        else if (k == 3u) {                      /* "FOLLOW", "OCT -2" .. "OCT +2" */
            if (!v || v >= PL_WIN_N)
                str_cpy(b, "FOLLOW", 7);
            else {
                int32_t o = (int32_t)v - 1 - OCT_MAX;
                str_cpy(b, o > 0 ? "OCT +" : "OCT ", 6);
                fmt_int(b + str_len(b), o);
            }
        } else
            fmt_step(b, (int32_t)v + STEP_LO);
        return;
    }
    if (ui.page == PG_SEQ) {
        if (k == 0u)
            fmt_secs(b, PL_EVERY_S[v < PL_EVERY_N ? v : 0u]);
        else if (k == 1u)
            fmt_secs(b, PL_LENGTH_S[v < PL_LENGTH_N ? v : 0u]);
        else if (k == 2u) {
            fmt_int(b, (int32_t)v);
            str_cpy(b + str_len(b), v == 1u ? " NOTE" : " NOTES", 7);
        } else if (!v)
            str_cpy(b, "ALL", 4);
        else {                                   /* "5 st  462 c" */
            fmt_int(b, (int32_t)v + 1);
            str_cpy(b + str_len(b), " st  ", 6);
            fmt_int(b + str_len(b), (int32_t)(((v + 1u) * 120000u / 13u + 50u) / 100u));
            str_cpy(b + str_len(b), " c", 3);
        }
        return;
    }
    if (ui.page == PG_GRAIN) {                   /* "10 %", "25 c", "PERC" */
        if (k == 3u) {
            str_cpy(b, G_SHAPE_NAME[v < WIN_SHAPES ? v : 0u], 8);
            return;
        }
        fmt_int(b, (int32_t)v);
        str_cpy(b + str_len(b), k == 1u ? " c" : " %", 3);
        return;
    }
    if (ui.page == PG_WAVE && k < 2u) {          /* "12.4 s"; zoomed in, "12.345 s" */
        uint32_t c = snd_cur();
        fmt_pos(b, k ? set.p_end[c] : set.p_start[c], ui.page == PG_WAVE && ui.zoom >= 3u);
        return;
    }
    if (ui.page == PG_WAVE) {                    /* "8x", "2 OF 3" */
        if (k == 2u) {
            fmt_int(b, 1 << v);
            str_cpy(b + str_len(b), "x", 2);
        } else {
            fmt_int(b, (int32_t)v + 1);
            str_cpy(b + str_len(b), " OF ", 5);
            fmt_int(b + str_len(b), (int32_t)SMP_SOUNDS);
        }
        return;
    }
    if (ui.page == PG_MAIN) {                    /* "100 ms", "x 4", "10 %" */
        if (k == 0u) {
            fmt_int(b, G_SIZE_MS[v < G_SIZE_N ? v : 0u]);
            str_cpy(b + str_len(b), " ms", 4);
        } else if (k == 1u) {
            str_cpy(b, "x ", 3);
            fmt_int(b + 2, (int32_t)v);
        } else {
            fmt_int(b, (int32_t)v);
            str_cpy(b + str_len(b), " %", 3);
        }
        return;
    }
    if (ui.page == PG_LFO) {
        if (k == 0u)
            fmt_rate(b, v);
        else if (k == 3u)
            str_cpy(b, SHAPE_NAME[v < NSHAPES ? v : 0u], 12);
        else
            fmt_cut(b, v);
        return;
    }
    fmt_int(b, (int32_t)v);
    str_cpy(b + str_len(b), ui.page == PG_FX && k == 3u ? " ms" : " %", 4);
}

static void draw_mix(void)                       /* KNOB 1..4 of the page shown */
{
    char b[16];
    uint32_t k, v, max;
    cv_begin(240, MIX_H, C_BG);
    cv_rect(6, 0, 228, 1, ui.page != PG_MAIN ? C_ACC : C_DIM);
    for (k = 0; k < 4u; k++) {
        int32_t y = 5 + (int32_t)k * 17, bx = 62, bw = ui.page == PG_SEQ2 ? 72 : 112;
        if (!KNOB_NAME[ui.page][k][0])           /* a knob this page does not use: an empty row */
            continue;
        int idle = ui.page == PG_SEQ2 && ((k < 2u && set.pl_from == PL_FROM_KEYS) ||
                                          (k == 3u && set.pl_from == PL_FROM_BOUNDS));   /* unused just now: grey */
        v = knob_val(k, &max);
        cv_text_on(6, y + 1, &AF_S, KNOB_NAME[ui.page][k], idle ? C_DIM : C_MID, C_BG);
        cv_rect(bx, y + 4, bw, 8, C_SURF);
        if (ui.page == PG_SEQ2 && k == 2u)       /* FROM: its half of the bar */
            cv_rect(bx + bw * (int32_t)v / 2, y + 4, bw / 2, 8, C_ACC);
        else if (is_shape(k))                    /* a shape: its share of the bar */
            cv_rect(bx + bw * (int32_t)v / shapes_n(), y + 4, bw / shapes_n(), 8, C_ACC);
        else if (idle)
            cv_rect(bx, y + 4, 1 + (bw - 1) * (int32_t)v / (int32_t)max, 8, C_DIM);
        else if (v || (ui.page == PG_WAVE && k < 2u))
            cv_rect(bx, y + 4, 1 + (bw - 1) * (int32_t)v / (int32_t)max, 8, C_ACC);
        knob_text(b, k, v);
        cv_text_r(234, y + 1, &AF_S, b, idle ? C_DIM : C_TEXT, C_BG);
    }
    cv_blit(0, MIX_Y);
}

static void draw_status(void)
{
    cv_begin(240, 240 - STATUS_Y, C_SURF);
    if (msg_on())
        cv_text_in(0, 2, 240, &AF_S, ui.msg, C_ACC, C_SURF);
    else
        cv_text_in(0, 2, 240, &AF_S,
                   ui.page == PG_FX    ? "KNOBS: REVERB   FX: BACK"
                   : ui.page == PG_LFO ? "KNOBS: FILTER LFO   LFO: BACK"
                   : ui.page == PG_GRAIN ? "REVERSE  DETUNE  SHAPE   ENV: BACK"
                   : ui.page == PG_WAVE ? "START  END  ZOOM  SOUND   SEL: BACK"
                   : ui.page == PG_SEQ ? (pl.on ? "PLAYER ON   EDIT: LOW, HIGH" : "PLAY: START   EDIT: LOW, HIGH")
                   : ui.page == PG_SEQ2 ? (pl.on ? "PLAYER ON   PLAY: STOP   EDIT: BACK" : "PLAY: START   EDIT: BACK")
                   : pl.on             ? "PLAYER ON   PLAY: STOP   EDIT: ITS SETTINGS"
                                       : "SEL: WAVE   ENV: GRAINS   EDIT: PLAYER",
                   C_MID, C_SURF);
    cv_blit(0, STATUS_Y);
}

static uint32_t sig_area(uint32_t a)
{
    uint32_t h = 2166136261u, w;
    switch (a) {
    case A_BAND:
        h = fnv(h, (uint32_t)(int32_t)set.oct);
        h = fnv(h, voices_held());
        h = fnv(h, ui.cpu_shown);
        break;
    case A_CIRCLE:
        h = fnv(h, ui.page == PG_WAVE);
        if (ui.page == PG_WAVE) {                /* the waveform: the sound, the view, the markers, which is turned */
            uint32_t k = snd_cur(), vs, span;
            wave_view(&vs, &span);
            h = fnv(fnv(fnv(fnv(h, k), vs), span), ui.zoom);
            h = fnv(fnv(fnv(h, set.p_start[k]), set.p_end[k]), ui.focus);
            break;
        }
        h = fnv(h, held_mask());
        h = fnv(h, fading_mask());
        h = fnv(h, ui.touched ? (uint32_t)(int32_t)ui.last_id + 1000u : 0u);
        break;
    case A_PARAMS:
        h = fnv(h, ui.page == PG_WAVE);
        if (ui.page == PG_WAVE) {                /* the strip: the reading position's column, the view's ends */
            uint32_t vs, span;
            wave_view(&vs, &span);
            h = fnv(fnv(fnv(h, vs), span), (uint32_t)wave_x(ui.head_shown, vs, span));
            h = fnv(h, ui.zoom >= 3u);
            break;
        }
        h = fnv(h, set.fade);
        h = fnv(h, set.g_scan);
        h = fnv(h, set.filter);
        h = fnv(h, set.lfo_rate != 0u);
        break;
    case A_MIX:
        h = fnv(h, ui.page);
        h = fnv(fnv(fnv(h, set.p_start[snd_cur()]), set.p_end[snd_cur()]), ui.zoom >= 3u);
        for (w = 0; w < 4u; w++) {
            uint32_t max;
            h = fnv(h, knob_val(w, &max));
        }
        break;
    default:
        h = fnv(h, msg_on() ? (uint32_t)(uintptr_t)ui.msg + ui.msg_gen : 0u);
        h = fnv(h, ui.page);
        h = fnv(h, pl.on);
        break;
    }
    return h;
}

static void ui_draw(void)
{
    static void (*const DRAW[NAREAS])(void) = {draw_band, draw_circle, draw_params, draw_mix, draw_status};
    uint32_t a, s;
    if (app_redraw) {
        app_redraw = 0;
        lcd_fill(0, 0, 240, 240, C_BG);
        for (a = 0; a < NAREAS; a++)
            ui.sig[a] = ~sig_area(a);
    }
    for (a = 0; a < NAREAS; a++)
        if ((s = sig_area(a)) != ui.sig[a]) {
            ui.sig[a] = s;
            DRAW[a]();
        }
}

/* ------------------------------------------------------------ controls --- */
static int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

static int32_t key_of(int32_t id) { return id - 13 * set.oct + KEY_MID; }   /* its key at this OCT (0..26: on the keys) */

/* LOW or HIGH turned: both keys flash once; a bound not on the keys at this OCT: the status strip says at which OCT
 * it is */
static void bound_moved(int32_t id, const char *name)
{
    int32_t o, best = 99;
    ui.bounds_until = fm1_ms + BOUNDS_MS;
    if (key_of(id) >= 0 && key_of(id) < PL_KEYS)
        return;
    for (o = -OCT_MAX; o <= OCT_MAX; o++) {      /* the OCT nearest the current one that shows it */
        int32_t kk = id - 13 * o + KEY_MID;
        int32_t d = o - set.oct, e = best - set.oct;   /* (no abs() in the firmware's libc) */
        if (kk >= 0 && kk < PL_KEYS && (best == 99 || (d < 0 ? -d : d) < (e < 0 ? -e : e)))
            best = o;
    }
    str_cpy(ui.msg_buf, name, sizeof ui.msg_buf);
    str_cpy(ui.msg_buf + str_len(ui.msg_buf), ": ON THE KEYS AT OCT ", 22);
    if (best > 0)
        str_cpy(ui.msg_buf + str_len(ui.msg_buf), "+", 2);
    fmt_int(ui.msg_buf + str_len(ui.msg_buf), best);
    msg(ui.msg_buf);
}

static void ui_knobs(void)
{
    int32_t s;
    uint32_t k;
    if ((s = panel_enc(EN_SELECT)) != 0)
        set.fade = (uint8_t)clampi(set.fade + s, 0, FADE_N - 1);
    if ((s = panel_enc(EN_ALGO)) != 0)
        set.g_scan = (uint8_t)clampi(set.g_scan + s, 0, (int32_t)G_SCAN_N - 1);
    if ((s = panel_enc(EN_PRESET)) != 0)
        set.filter = (uint8_t)clampi(set.filter + s, 0, FILT_OPEN);
    for (k = 0; k < 4u; k++) {
        if ((s = panel_enc(EN_K1 + k)) == 0)
            continue;
        if (ui.page == PG_SEQ) {
            if (k == 0u)
                set.pl_every = (uint8_t)clampi(set.pl_every + s, 0, (int32_t)PL_EVERY_N - 1);
            else if (k == 1u)
                set.pl_length = (uint8_t)clampi(set.pl_length + s, 0, (int32_t)PL_LENGTH_N - 1);
            else if (k == 2u)
                set.pl_max = (uint8_t)clampi(set.pl_max + s, 1, PL_KEYS);
            else
                set.pl_int = (uint8_t)clampi(set.pl_int + s, 1, PL_INT_MAX);
        } else if (ui.page == PG_SEQ2) {
            if (k == 0u)
                set.pl_lo = (int8_t)clampi(set.pl_lo + s, STEP_LO, STEP_HI);
            else if (k == 1u)
                set.pl_hi = (int8_t)clampi(set.pl_hi + s, STEP_LO, STEP_HI);
            else if (k == 2u)
                set.pl_from = (uint8_t)clampi(set.pl_from + s, 0, PL_FROM_N - 1);
            else
                set.pl_win = (uint8_t)clampi(set.pl_win + s, 0, (int32_t)PL_WIN_N - 1);
            if (k < 2u && set.pl_from == PL_FROM_BOUNDS)
                bound_moved(k == 0u ? set.pl_lo : set.pl_hi, k == 0u ? "LOW" : "HIGH");
        } else if (ui.page == PG_GRAIN) {       /* REVERSE, DETUNE, (KNOB 3 free), SHAPE */
            if (k == 0u)
                set.g_rev = (uint8_t)clampi(set.g_rev + s * 5, 0, 100);
            else if (k == 1u)
                set.g_detune = (uint8_t)clampi(set.g_detune + s * 2, 0, G_DETUNE_MAX);
            else if (k == 3u)
                set.g_shape = (uint8_t)clampi(set.g_shape + s, 0, (int32_t)WIN_SHAPES - 1);
        } else if (ui.page == PG_LFO) {
            if (k == 0u)
                set.lfo_rate = (uint8_t)clampi(set.lfo_rate + s, 0, RATE_MAXI);
            else if (k == 1u)
                set.lfo_lo = (uint8_t)clampi(set.lfo_lo + s, 0, FILT_OPEN);
            else if (k == 2u)
                set.lfo_hi = (uint8_t)clampi(set.lfo_hi + s, 0, FILT_OPEN);
            else
                set.lfo_shape = (uint8_t)clampi(set.lfo_shape + s, 0, NSHAPES - 1);
        } else if (ui.page == PG_WAVE && k < 2u) {
            /* START, END of the chosen sound: 1/120 of the view a detent (two columns: finer as it zooms in, a few
             * samples at 256x) */
            uint32_t c = snd_cur(), len = SMP_LEN[c], vs, span, st;
            uint32_t *p = k ? &set.p_end[c] : &set.p_start[c];
            int64_t v;
            wave_view(&vs, &span);
            st = span / 120u;
            v = (int64_t)*p + (int64_t)s * (st ? st : 1u);
            *p = v < 0 ? 0u : v > (int64_t)len ? len : (uint32_t)v;
            ui.focus = (uint8_t)k;
        } else if (ui.page == PG_WAVE) {
            if (k == 2u)
                ui.zoom = (uint8_t)clampi(ui.zoom + s, 0, ZOOM_MAX);
            else
                set.sound = (uint8_t)clampi((int32_t)snd_cur() + s, 0, (int32_t)SMP_SOUNDS - 1);
        } else if (ui.page == PG_MAIN) {         /* SIZE, DENSITY, JITTER, SPREAD */
            if (k == 0u)
                set.g_size = (uint8_t)clampi(set.g_size + s, 0, (int32_t)G_SIZE_N - 1);
            else if (k == 1u)
                set.g_dens = (uint8_t)clampi(set.g_dens + s, 1, G_DENS_MAX);
            else if (k == 2u)
                set.g_jitter = (uint8_t)clampi(set.g_jitter + s * 2, 0, 100);
            else
                set.g_spread = (uint8_t)clampi(set.g_spread + s * 5, 0, 100);
        }
        else if (k == 0u)
            set.rv_level = (uint8_t)clampi(set.rv_level + s * 2, 0, 100);
        else if (k == 1u)
            set.rv_decay = (uint8_t)clampi(set.rv_decay + s * 2, 0, 100);
        else if (k == 2u)
            set.rv_tone = (uint8_t)clampi(set.rv_tone + s * 2, 0, 100);
        else
            set.rv_pre = (uint8_t)clampi(set.rv_pre + s * RV_PRE_STEP, 0, RV_PRE_MAX);
    }
}

static void ui_keys(void)                        /* a key pressed: its step latches, or lets go */
{
    uint32_t now = fm1_in.notes, pressed = now & ~ui.last_notes, k;
    ui.last_notes = now;
    for (k = 0; k < 27u; k++)
        if ((pressed >> k) & 1u) {
            int32_t id = step_of_key(k);
            if (pl.on && pl_take(id)) {          /* one of the player's notes: yours now, it keeps sounding */
                ui.last_id = (int8_t)id;
                ui.touched = 1;
                msg("TAKEN FROM THE PLAYER");
            } else if (snd_request(id)) {
                ui.last_id = (int8_t)id;
                ui.touched = 1;
            }
        }
}

static void ui_save(void)
{
    ui.saved = data_save() ? -1 : 1;
    msg(ui.saved > 0 ? "SAVED" : "SAVE FAILED");
}

static void ui_buttons(void)
{
    uint32_t now = fm1_in.buttons, b, m;
    uint32_t pressed = now & ~ui.last_buttons, released = ui.last_buttons & ~now;
    ui.last_buttons = now;
    for (b = 0; b < NB; b++) {
        m = panel_mask(b);
        if (pressed & m) {
            ui.down_ms[b] = fm1_ms;
            ui.hold_done[b] = 0;
            switch (b) {
            case B_HOME:                         /* everything off, the player too */
                pl.on = 0;
                pl.n = 0;
                snd_request(CMD_ALL_OFF);
                msg("ALL OFF");
                break;
            case B_PLAY:
                if (pl.on) {
                    pl_stop();
                    msg("PLAYER OFF: ITS NOTES FADE OUT");
                } else {
                    pl_start();
                    msg("PLAYER ON");
                }
                break;
            case B_EDIT:                         /* the player's page (EDIT, below PLAY) */
                ui.page = ui.page == PG_SEQ ? PG_SEQ2 : ui.page == PG_SEQ2 ? PG_MAIN : PG_SEQ;   /* 1, 2, back */
                if (ui.page == PG_SEQ2 && set.pl_from == PL_FROM_BOUNDS)
                    ui.bounds_until = fm1_ms + BOUNDS_MS;   /* page 2: where LOW and HIGH are */
                break;
            case B_FX:
                ui.page = ui.page == PG_FX ? PG_MAIN : PG_FX;
                break;
            case B_LFO:
                ui.page = ui.page == PG_LFO ? PG_MAIN : PG_LFO;
                break;
            case B_ENV:
                ui.page = ui.page == PG_GRAIN ? PG_MAIN : PG_GRAIN;
                break;
            case B_SCL:                          /* SEL: the WAVE page */
                ui.page = ui.page == PG_WAVE ? PG_MAIN : PG_WAVE;
                break;
            case B_OCTDN:
            case B_OCTUP:
                set.oct = (int8_t)clampi(set.oct + (b == B_OCTUP ? 1 : -1), -OCT_MAX, OCT_MAX);
                break;
            default:
                break;
            }
        } else if ((now & m) && !ui.hold_done[b] && fm1_ms - ui.down_ms[b] >= HOLD_MS) {
            ui.hold_done[b] = 1;
            if (b == B_SAVE) {
                set_defaults();
                msg("DEFAULTS (NOT SAVED)");
            }
        } else if ((released & m) && b == B_SAVE && !ui.hold_done[b])
            ui_save();
    }
    if (snd.pub_steals != ui.steals_seen) {
        ui.steals_seen = snd.pub_steals;
        msg("ALL VOICES BUSY: THE OLDEST FADES");
    }
    if (snd.pub_sheds != ui.sheds_seen) {
        ui.sheds_seen = snd.pub_sheds;
        msg("CPU FULL: FEWER GRAINS");
    }
}

static void ui_master(void)                      /* the MASTER pot as the output level, 0..256 */
{
    static int32_t avg = -1;
    int32_t v;
    if ((ui.frames & 3u) == 0u && (v = fm1_adc_read(FM1_ADC_MASTER)) >= 0) {
        int32_t q;
        avg = avg < 0 ? v << 4 : avg + v - (avg >> 4);
        q = (avg >> 4) * 257 >> 10;              /* 0..1023 -> 0..256 */
        if (q - ui.master_q8 > 2 || ui.master_q8 - q > 2 || q == 0 || q >= 256)
            ui.master_q8 = q > 256 ? 256 : q;
    }
    snd.gain_q8 = ui.master_q8;
}

static void ui_leds(void)                        /* the keys whose step is latched (at this octave), OCT, HOME */
{
    uint32_t b, j, k, keys = 0;
    for (j = 0; j < NV; j++)
        if (snd.pub_state[j] == 2u) {
            int32_t kk = snd.pub_id[j] - 13 * set.oct + KEY_MID;
            if (kk >= 0 && kk < 27)
                keys |= 1u << kk;
        }
    if ((int32_t)(ui.bounds_until - fm1_ms) > 0 && set.pl_from == PL_FROM_BOUNDS) {   /* LOW's and HIGH's keys
                                                 * flash (on the keys at this OCT) */
        int32_t lk = key_of(set.pl_lo), hk = key_of(set.pl_hi);
        if (lk >= 0 && lk < PL_KEYS)
            keys |= 1u << lk;
        if (hk >= 0 && hk < PL_KEYS)
            keys |= 1u << hk;
    }
    for (k = 0; k < 27u; k++)
        fm1_led_key(14u + k, (int)((keys >> k) & 1u));
    for (b = 0; b < NB; b++) {
        int on = (b == B_OCTDN && set.oct < 0) || (b == B_OCTUP && set.oct > 0) || (b == B_HOME && voices_held()) ||
                 (b == B_FX && ui.page == PG_FX) || (b == B_LFO && (ui.page == PG_LFO || set.lfo_rate)) ||
                 (b == B_ENV && ui.page == PG_GRAIN) ||
                 (b == B_SCL && ui.page == PG_WAVE) ||
                 (b == B_EDIT && (ui.page == PG_SEQ || ui.page == PG_SEQ2)) || (b == B_PLAY && pl.on);
        fm1_led_key(panel.btn[b], on);
    }
}

static void ui_cpu(void)                         /* the band's figure, and load shedding */
{
    uint32_t q = audio_cpu_q8, pct = q * 100u / 256u;
    if (pct > ui.cpu_peak)
        ui.cpu_peak = pct;
    if (fm1_ms - ui.cpu_at >= CPU_SHOW_MS) {
        ui.cpu_shown = ui.cpu_peak;
        ui.cpu_peak = pct;
        ui.cpu_at = fm1_ms;
    }
    if (q > SHED_Q8 && fm1_ms - ui.shed_at >= SHED_MS) {
        ui.shed_at = fm1_ms;
        snd_request(CMD_SHED);
    }
}

static void ui_frame(void)
{
    ui.frames++;
    ui_cpu();
    ui_buttons();
    ui_keys();
    ui_knobs();
    ui_master();
    pl_frame();
    if ((ui.frames & 7u) == 0u)                  /* the reading position (the WAVE page): 8 times a second */
        ui.head_shown = snd.pub_head;
    ui_leds();
    ui_draw();
}
