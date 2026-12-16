/** \file   scopegame.h
 * \brief   Games as lines and ellipses for an oscilloscope clock - header
 */

/*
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

#ifndef VICE_SCOPEGAME_H
#define VICE_SCOPEGAME_H

#include <stdint.h>

/* What a game's picture is made from: the characters and sprites as they were
   when the beam came to them */
typedef struct scopegame_state_s {
    uint8_t vic[0x2f];          /* the VIC-II's registers: the sprites', $D011, $D016 and $D018 */
    uint8_t bank;               /* $DD00, bits 0 and 1 */
    uint8_t mem[0x4000];        /* the VIC-II's bank at $C000 */
    uint8_t sky;                /* $D016 at SCOPEGAME_SKY: clouds may scroll at their own speed */
} scopegame_state_t;
#define SCOPEGAME_ROW 12        /* $D011, $D016 and $D018 are from this row of characters */
#define SCOPEGAME_SKY 3

enum { SCOPEGAME_LINE = 0, SCOPEGAME_ELLIPSE = 1 };
enum { SCOPEGAME_HERO = 0, SCOPEGAME_OTHERS = 1, SCOPEGAME_FIELD = 2, SCOPEGAME_BACK = 3 };

/* In the clock's picture units: 0, 0 is the middle, the round screen's radius 1.3 */
typedef struct scopegame_shape_s {
    uint8_t kind;
    uint8_t mask;               /* ellipse: its octants, 0 the leftmost's, clockwise */
    uint8_t part;               /* what it belongs to; SCOPEGAME_BACK, the background: to be drawn a third as bright */
    float v[4];                 /* line: x1, y1, x2, y2; ellipse: centre, half width, half height */
} scopegame_shape_t;

#define SCOPEGAME_MAX 480

/* The screen the next pictures are cut for: round (0, at the start), or a square as wide and high (1) */
void scopegame_square(int on);

/* The picture's shapes, or -1: no game that is known here, or not in a stage */
int scopegame_shapes(const scopegame_state_t *st, scopegame_shape_t *out, int max);

#endif
