/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 M-Vave-OP1 contributors
 * Copyright (C) 2026 Hans Tammen */
/* Granulist: a granular drone machine in 13EDO around C4 (docs/SPEC.md): grains of a built-in sound, pitched to the
 * latched keys. The app contract's hooks (app.h) and the parts, in dependency order:
 *   data.c    the settings and their record; the generated tables (tools/gen_tables.py, tools/gen_sample.py)
 *   reverb.c  the plate reverb (Dattorro)
 *   lfo.c     the LFO (the filter's sweep)
 *   sound.c   the audio ISR: 27 latched pitches, up to 24 grains, the low-pass, the reverb, the limiter
 *   player.c  the random player
 *   ui.c      the panel: keys, encoders, buttons, LEDs, the screen */
#ifndef APP_NAME
#define APP_NAME "GRANULIST"
#endif
#ifndef APP_VERSION
#define APP_VERSION "dev"        /* build.py --release X.Y: "vX.Y" (shown at power-on) */
#endif
#define APP_ID 0x6A7A0C13u       /* this app's records in the store: another firmware's data reads as empty */

#include "data.c"
#include "reverb.c"
#include "lfo.c"
#include "sound.c"
#include "player.c"
#include "ui.c"

static void app_init(void)
{
    data_load();
    msg(APP_NAME " " APP_VERSION);
    ui.msg_until = fm1_ms + 3000u;
    ui_draw();
}

static void app_frame(void) { ui_frame(); }

static void app_sysex(void) {}                   /* no SysEx of its own: every frame stays for the update entry */

static const char *app_fault_name(void) { return APP_NAME " CRASH"; }
