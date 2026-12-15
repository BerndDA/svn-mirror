/** \file   scopevideo.h
 * \brief   Video output to an oscilloscope clock, over the network - header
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

#ifndef VICE_SCOPEVIDEO_H
#define VICE_SCOPEVIDEO_H

#include "vice.h"

#ifdef HAVE_SCOPEVIDEO

struct video_canvas_s;

int scopevideo_resources_init(void);
int scopevideo_cmdline_options_init(void);
/* Ends the stream and the thread */
void scopevideo_shutdown(void);

/* A picture is complete in the canvas's draw buffer: the emulation's, or VICE's
   menu over it. Only copies it */
void scopevideo_frame(struct video_canvas_s *canvas, int menu);

/* The C64's VIC-II is at the end of this raster line */
void scopevideo_line(unsigned int line);

#endif /* HAVE_SCOPEVIDEO */

#endif
