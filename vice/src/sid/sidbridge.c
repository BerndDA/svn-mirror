/*
 * sidbridge.c - SID writes to a "SID bridge" on a USB serial port.
 *
 * Written by
 *  Bernd Seidenspinner
 *
 * This file is part of VICE, the Versatile Commodore Emulator.
 * See README for copyright notice.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA
 *  02111-1307  USA.
 *
 */

/*
 * The bridge (github.com/BerndDA/arcade-scope-clock, firmware/sid-bridge) is a
 * Raspberry Pi Pico 2 with a SIDKick pico on its pins; the project's clock
 * with its SID board (firmware/controller) takes the same stream. Either
 * shows up as a USB serial port. Each register write goes there with the CPU cycles since the
 * one before; the bridge plays it at that time, a fixed latency later, so
 * the emulation may run in bursts.
 *
 * It is write-only. What the program reads back ($D41B, $D41C) comes from a
 * software SID that runs along with its output off (sid.c).
 *
 * The stream (protocol 1): eight bytes 0xff (they end whatever a former
 * session left open), "SIDB", then records of 4 bytes, little endian:
 *   register 0x00-0x18, value, cycles since the last record (16 bits)
 *   command 0x40-0x47, argument (24 bits)
 * The bridge answers in lines of text, which go to the log.
 */

#include "vice.h"

#ifdef HAVE_SIDBRIDGE

#include <string.h>

#include "alarm.h"
#include "lib.h"
#include "log.h"
#include "maincpu.h"
#include "resources.h"
#include "sid.h"
#include "sidbridge.h"
#include "types.h"
#include "util.h"
#include "vsync.h"

#define PROTOCOL 1

enum {
    CMD_HELLO = 0x40,   /* protocol version */
    CMD_WAIT,           /* cycles since the last record, nothing written */
    CMD_CLOCK,          /* the SID's clock in Hz: pitch and time */
    CMD_RATE,           /* cycles per second of real time, if the speed isn't 100% */
    CMD_LATENCY,        /* us */
    CMD_MODEL,          /* 0: 6581, 1: 8580 */
    CMD_RESET,          /* all registers 0, the time starts again with the next record */
    CMD_END             /* silence, the session is over */
};

#define NUM_REGS 0x19

/* Records not sent yet: at 44.1 kHz digis about 0.35 s */
#define OUT_SIZE 65536

static log_t sidbridge_log = LOG_DEFAULT;

static int active = 0;                  /* the engine is in use */
static int linked = 0;                  /* the port is open */
static int silent = 0;                  /* the sound is off or VICE is in warp mode: nothing goes out */
static int warp = 0;
static int need_sync = 0;               /* records were lost: start again when the buffer is empty */
static int new_device = 0;
static int answered = 0;                /* the bridge sent something since the start */

static uint8_t regs[NUM_REGS];
static int chip_model = 0;
static long clock_rate = 985248;
static int latency_ms = 40;
static char *device = NULL;

static CLOCK last_clk;                  /* CPU clock of the last record */
static CLOCK tick_clk;                  /* CPU clock of the next tick */
static CLOCK retry_clk;                 /* look for the bridge again then */
static CLOCK linked_clk;
static alarm_t *tick_alarm = NULL;

static uint8_t out[OUT_SIZE];
static unsigned int out_len = 0;

static char line[128];
static unsigned int line_len = 0;

/* ------------------------------------------------------------------------- */

/* Send what the port takes now */
static void flush(void)
{
    int n;

    if (!linked || !out_len) {
        return;
    }
    n = sidbridge_drv_write(out, (int)out_len);
    if (n < 0) {
        log_warning(sidbridge_log, "SID bridge disconnected.");
        sidbridge_drv_close();
        linked = 0;
        out_len = 0;
        retry_clk = maincpu_clk + clock_rate;
        return;
    }
    if (n > 0) {
        out_len -= (unsigned int)n;
        memmove(out, out + n, out_len);
    }
}

/* Always whole records, so the bridge never loses the rhythm */
static void put(uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3)
{
    if (out_len + 4 > OUT_SIZE) {
        flush();
        if (out_len + 4 > OUT_SIZE) {
            if (!need_sync) {
                log_warning(sidbridge_log, "The SID bridge doesn't take the data fast enough, some is lost.");
            }
            need_sync = 1;
            return;
        }
    }
    out[out_len++] = b0;
    out[out_len++] = b1;
    out[out_len++] = b2;
    out[out_len++] = b3;
}

static void command(uint8_t cmd, uint32_t arg)
{
    put(cmd, (uint8_t)arg, (uint8_t)(arg >> 8), (uint8_t)(arg >> 16));
}

/* Cycles since the last record; now becomes the last one */
static CLOCK elapsed(void)
{
    CLOCK d;

    if (maincpu_clk < last_clk) {
        /* One cycle back: a read-modify-write instruction's first write.
           More: the clock was set back, by a snapshot. */
        if (last_clk - maincpu_clk > 16) {
            last_clk = maincpu_clk;
        }
        return 0;
    }
    d = maincpu_clk - last_clk;
    last_clk = maincpu_clk;
    return d;
}

static void wait_cycles(CLOCK d)
{
    while (d > 0xffffff) {
        command(CMD_WAIT, 0xffffff);
        d -= 0xffffff;
    }
    command(CMD_WAIT, (uint32_t)d);
}

static void write_reg(uint8_t reg, uint8_t val)
{
    CLOCK d = elapsed();

    if (d > 0xffff) {
        wait_cycles(d);
        d = 0;
    }
    put(reg, val, (uint8_t)d, (uint8_t)(d >> 8));
}

/* The bridge's whole state, from silence */
static void sync_state(void)
{
    static const uint8_t control[3] = { 0x04, 0x0b, 0x12 };
    int speed = 100;
    int i;

    need_sync = 0;
    command(CMD_RESET, 0);
    last_clk = maincpu_clk;
    if (silent) {
        return;
    }
    resources_get_int("Speed", &speed);
    command(CMD_CLOCK, (uint32_t)clock_rate);
    if (speed > 0 && speed != 100) {
        double rate = (double)clock_rate * speed / 100;

        command(CMD_RATE, rate < 0xffffff ? (uint32_t)rate : 0xffffff);
    }
    command(CMD_LATENCY, (uint32_t)latency_ms * 1000);
    command(CMD_MODEL, chip_model == SID_MODEL_6581 ? 0 : 1);
    /* The gates last, when their envelopes are set */
    for (i = 0; i < NUM_REGS; i++) {
        if (i != control[0] && i != control[1] && i != control[2]) {
            write_reg((uint8_t)i, regs[i]);
        }
    }
    for (i = 0; i < 3; i++) {
        write_reg(control[i], regs[control[i]]);
    }
}

static void try_link(void)
{
    static const uint8_t start[12] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 'S', 'I', 'D', 'B'
    };

    new_device = 0;
    if (sidbridge_drv_open(device) < 0) {
        return;
    }
    linked = 1;
    linked_clk = maincpu_clk;
    answered = 0;
    line_len = 0;
    memcpy(out, start, sizeof(start));
    out_len = sizeof(start);
    command(CMD_HELLO, PROTOCOL);
    sync_state();
    flush();
}

/* The bridge's lines of text */
static void read_lines(void)
{
    uint8_t buf[256];
    int i, n;

    while (linked && (n = sidbridge_drv_read(buf, sizeof(buf))) > 0) {
        for (i = 0; i < n; i++) {
            if (buf[i] == '\n') {
                line[line_len] = 0;
                if (line_len) {
                    log_message(sidbridge_log, "%s", line);
                    answered = 1;
                }
                line_len = 0;
            } else if (buf[i] >= 0x20 && buf[i] < 0x7f && line_len < sizeof(line) - 1) {
                line[line_len++] = (char)buf[i];
            }
        }
    }
    if (linked && !answered && maincpu_clk - linked_clk > (CLOCK)clock_rate * 2) {
        log_warning(sidbridge_log, "No answer from the SID bridge: does its firmware know VICE?");
        answered = 1;   /* once */
    }
}

/* The next tick in 1 ms of emulated time */
static void set_tick(void)
{
    tick_clk = maincpu_clk + (CLOCK)(clock_rate / 1000);
    alarm_set(tick_alarm, tick_clk);
}

/* Every ms: the time, which also tells the bridge how far ahead of it the
   emulation is, and everything written since the last tick */
static void tick(CLOCK offset, void *data)
{
    int now_warp = vsync_get_warp_mode() ? 1 : 0;

    set_tick();
    if (new_device && linked) {
        command(CMD_END, 0);
        flush();
        sidbridge_drv_close();
        linked = 0;
        out_len = 0;
        retry_clk = maincpu_clk;
    }
    if (!linked) {
        if (new_device || maincpu_clk >= retry_clk || retry_clk - maincpu_clk > (CLOCK)clock_rate * 4) {
            retry_clk = maincpu_clk + (CLOCK)clock_rate * 2;
            try_link();
        }
        return;
    }
    if (now_warp != warp) {
        warp = now_warp;
        silent = warp;
        sync_state();
    }
    if (need_sync) {
        if (!out_len) {
            sync_state();
        }
    } else if (!silent) {
        wait_cycles(elapsed());
    }
    flush();
    read_lines();
}

/* ------------------------------------------------------------------------- */

void sidbridge_open(int model)
{
    chip_model = model;
    if (!active) {
        active = 1;
        sidbridge_log = log_open("SIDBridge");
        tick_alarm = alarm_new(maincpu_alarm_context, "SIDBridge", tick, NULL);
        retry_clk = maincpu_clk;
        new_device = 0;
        warp = vsync_get_warp_mode() ? 1 : 0;
        silent = warp;
        try_link();
        if (!linked) {
            log_warning(sidbridge_log, "No SID bridge found, still looking.");
            retry_clk = maincpu_clk + (CLOCK)clock_rate * 2;
        }
    } else {
        silent = warp;
        if (linked) {
            sync_state();
        }
    }
    set_tick();
}

void sidbridge_silence(void)
{
    if (active && linked && !silent) {
        silent = 1;
        sync_state();
        flush();
    }
}

void sidbridge_close(void)
{
    if (!active) {
        return;
    }
    if (linked) {
        command(CMD_END, 0);
        flush();
        sidbridge_drv_close();
    }
    linked = 0;
    out_len = 0;
    active = 0;
    alarm_destroy(tick_alarm);
    tick_alarm = NULL;
}

/* VICE ends: the alarm is gone already, or goes with its context */
void sidbridge_shutdown(void)
{
    if (linked) {
        command(CMD_END, 0);
        flush();
        sidbridge_drv_close();
    }
    linked = 0;
    active = 0;
    lib_free(device);
    device = NULL;
}

void sidbridge_store(uint16_t addr, uint8_t val, int chipno)
{
    if (chipno != 0 || addr >= NUM_REGS) {
        return;
    }
    regs[addr] = val;
    if (!active) {
        return;
    }
    if (tick_clk > maincpu_clk + (CLOCK)clock_rate / 10) {
        set_tick();   /* the clock was set back */
    }
    if (linked && !silent && !need_sync) {
        write_reg((uint8_t)addr, val);
    }
}

void sidbridge_restore(const uint8_t *new_regs)
{
    memcpy(regs, new_regs, NUM_REGS);
    if (active) {
        set_tick();
        if (linked) {
            sync_state();
        }
    }
}

void sidbridge_set_machine_parameter(long cycles_per_sec)
{
    if (cycles_per_sec > 0 && cycles_per_sec != clock_rate) {
        clock_rate = cycles_per_sec;
        if (active && linked) {
            sync_state();
        }
    }
}

/* Only noted here: the port itself is opened and closed in the emulation */
void sidbridge_set_device(const char *name)
{
    util_string_set(&device, name ? name : "");
    new_device = 1;
}

void sidbridge_set_latency(int ms)
{
    latency_ms = ms;
    if (active && linked && !silent) {
        command(CMD_LATENCY, (uint32_t)latency_ms * 1000);
    }
}

#endif /* HAVE_SIDBRIDGE */
