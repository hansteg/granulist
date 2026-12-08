/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Hans Tammen */
/* The random player (docs/SPEC.md "The random player"), in the main loop. PLAY starts and stops it; its two EDIT pages
 * set EVERY (a new note on average every ..), LENGTH (each sounding on average ..), MAX (its notes at once), and LOW
 * and HIGH (the steps it picks from, anywhere in the keys' range, independent of OCT) or, FROM set to KEYS, the 27 keys
 * at the OCT KEYS AT names (or the current one: FOLLOW). INTERVAL (ALL, or 2..13 steps) keeps it to a chain of that
 * interval through C4: 5 steps, a fourth of 462 c, give a different set of notes in every octave. Each wait and each length is the setting times a
 * random 0.5 .. 1.5.
 *
 * It keeps a list of its own notes and leaves every other drone alone: it never picks a step that sounds (latched or
 * still fading out), never releases a note it did not latch, and a key tapped on one of its notes takes the note over
 * (pl_take: the note stays, the player forgets it). A note of its that is no longer latched (stolen for a new one, shed
 * for the CPU, ALL OFF) is dropped from its list. Stopping releases its notes (they fade out); yours keep sounding.
 * Notes go to the audio as toggle requests (snd_request), like the keys'. */
#define PL_GRACE_MS 200u         /* a request reaches the audio within a block: a new note is not checked before this */

static struct {
    uint8_t on;
    uint8_t n;                   /* notes in the list */
    int8_t id[PL_KEYS];          /* its notes' steps */
    uint32_t until[PL_KEYS];     /* when each is released */
    uint32_t since[PL_KEYS];     /* when each was latched */
    uint32_t next;               /* when the next note comes */
    uint32_t rng;
} pl;

static uint32_t pl_rand(void)                    /* xorshift32 */
{
    uint32_t x = pl.rng ? pl.rng : 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return pl.rng = x;
}

static uint32_t pl_vary(uint32_t secs)           /* secs x 0.5 .. 1.5, in ms */
{
    return secs * 500u + (uint32_t)(((uint64_t)secs * 1000u * (pl_rand() >> 16)) >> 16);
}

static int pl_sounding(int32_t id)               /* a voice holds or still fades out this step */
{
    uint32_t j;
    for (j = 0; j < NV; j++)
        if (snd.pub_state[j] && snd.pub_id[j] == id)
            return 1;
    return 0;
}

static int pl_latched(int32_t id)
{
    uint32_t j;
    for (j = 0; j < NV; j++)
        if (snd.pub_state[j] == 2u && snd.pub_id[j] == id)
            return 1;
    return 0;
}

static void pl_drop(uint32_t i)                  /* forget note i (the list stays packed) */
{
    pl.n--;
    pl.id[i] = pl.id[pl.n];
    pl.until[i] = pl.until[pl.n];
    pl.since[i] = pl.since[pl.n];
}

static int pl_take(int32_t id)                   /* a key tapped on one of its notes: yours now (1), or not its (0) */
{
    uint32_t i;
    for (i = 0; i < pl.n; i++)
        if (pl.id[i] == id) {
            pl_drop(i);
            return 1;
        }
    return 0;
}

static void pl_start(void)
{
    pl.on = 1;
    pl.n = 0;
    pl.rng ^= fm1_ms * 2654435761u;
    pl.next = fm1_ms;                            /* the first note at once */
}

static void pl_stop(void)                        /* its notes fade out; yours stay */
{
    while (pl.n) {
        if (pl_latched(pl.id[pl.n - 1u]))
            snd_request(pl.id[pl.n - 1u]);
        pl.n--;
    }
    pl.on = 0;
}

static void pl_frame(void)
{
    uint32_t i, now = fm1_ms;
    if (!pl.on)
        return;
    for (i = pl.n; i-- > 0u;) {
        if (now - pl.since[i] < PL_GRACE_MS)
            continue;
        if (!pl_latched(pl.id[i]))               /* stolen, shed or ALL OFF: not its any more */
            pl_drop(i);
        else if ((int32_t)(now - pl.until[i]) >= 0) {
            snd_request(pl.id[i]);               /* its time is up: it fades out */
            pl_drop(i);
        }
    }
    if ((int32_t)(now - pl.next) < 0)
        return;
    pl.next = now + pl_vary(PL_EVERY_S[set.pl_every < PL_EVERY_N ? set.pl_every : 0u]);
    if (pl.n >= set.pl_max || pl.n >= PL_KEYS)
        return;
    {
        int32_t cand[STEP_N], lo = set.pl_lo, hi = set.pl_hi, k;
        if (set.pl_from == PL_FROM_KEYS) {       /* the 27 keys at KEYS AT's OCT, or as they are now (FOLLOW) */
            int32_t oct = set.pl_win ? (int32_t)set.pl_win - 1 - OCT_MAX : set.oct;
            lo = -KEY_MID + 13 * oct;
            hi = lo + PL_KEYS - 1;
        }
        uint32_t nc = 0, held = 0, j;
        for (j = 0; j < NV; j++)
            held += snd.pub_state[j] == 2u;
        if (held >= NV)                          /* every voice latched: no stealing for the player */
            return;
        if (lo > hi) {                           /* LOW above HIGH: the same steps */
            k = lo;
            lo = hi;
            hi = k;
        }
        lo = lo < STEP_LO ? STEP_LO : lo;
        hi = hi > STEP_HI ? STEP_HI : hi;
        for (k = lo; k <= hi; k++)              /* INTERVAL: a chain of it through C4 (step 0) */
            if ((set.pl_int <= 1u || ((k % (int32_t)set.pl_int) + (int32_t)set.pl_int) % (int32_t)set.pl_int == 0) &&
                !pl_sounding(k))
                cand[nc++] = k;
        if (!nc)
            return;
        k = cand[pl_rand() % nc];
        if (!snd_request(k))
            return;
        pl.id[pl.n] = (int8_t)k;
        pl.since[pl.n] = now;
        pl.until[pl.n] = now + pl_vary(PL_LENGTH_S[set.pl_length < PL_LENGTH_N ? set.pl_length : 0u]);
        pl.n++;
    }
}
