/*
 * sidbridge.h - SID writes to a "SID bridge" on a USB serial port.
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

#ifndef VICE_SIDBRIDGE_H
#define VICE_SIDBRIDGE_H

#include "vice.h"

#ifdef HAVE_SIDBRIDGE

#include "types.h"

/* sid/sidbridge.c */

/* Start (or go on with) the bridge for the first SID, as chip model
   SID_MODEL_*. Never fails: without a bridge it looks for one every two
   seconds, so it can be plugged in later. */
void sidbridge_open(int model);
/* Silence; the port stays open (the sound device closes and opens often) */
void sidbridge_silence(void);
/* Silence, and let go of the port */
void sidbridge_close(void);
void sidbridge_shutdown(void);
void sidbridge_store(uint16_t addr, uint8_t val, int chipno);
/* All registers again, after a snapshot was loaded */
void sidbridge_restore(const uint8_t *regs);
void sidbridge_set_machine_parameter(long cycles_per_sec);
/* The port to use, NULL or "": find the bridge by its USB product name */
void sidbridge_set_device(const char *name);
void sidbridge_set_latency(int ms);

/* arch/shared/hwsiddrv/sidbridge-unix-drv.c: the serial port, non-blocking */

/* 0: open; -1: no bridge there, or it can't be opened */
int sidbridge_drv_open(const char *name);
void sidbridge_drv_close(void);
/* Bytes taken or read, 0: none now, -1: the port is gone */
int sidbridge_drv_write(const uint8_t *buf, int len);
int sidbridge_drv_read(uint8_t *buf, int len);

#endif /* HAVE_SIDBRIDGE */

#endif /* VICE_SIDBRIDGE_H */
