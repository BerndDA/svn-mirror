/** \file   scopevideo.c
 * \brief   Video output to an oscilloscope clock, over the network
 *
 * The clock (https://github.com/BerndDA/arcade-scope-clock, its VIDEO scene) draws
 * on an oscilloscope in XY mode with an analog circle generator: 31250 orbits
 * a second, each a circle or a flat ellipse of any size, the beam switched on
 * or off in 512 steps per orbit. A frame is up to 256 orbits with one bit per
 * step, so the picture is dithered here, anew in every frame: the dots change
 * places and the eye averages them into greys.
 *
 * Lines: one orbit per line of the emulated screen, to the right and back.
 * Rings: concentric circles, the picture inside the outermost one.
 * Shapes: a game that scopegame.c knows as strokes and ellipses, as in a
 * vector arcade game; everything else (other games, title screens, VICE's
 * menu) as lines.
 *
 * UDP, port 5004. "SVU?" (a broadcast until the clock is known) is answered
 * with "SVU!" when the scene is open, else "SVU-". A frame comes as packets
 * of whole orbits, each with the header built in send_frame(), or of shapes
 * (send_shapes()); the clock follows from one to the other. "SVU." ends
 * the stream. The clock sends a line of statistics every second.
 *
 * The emulation only copies the picture; a thread of its own does the rest.
 * It repeats the last picture while no new one comes (VICE is paused or in
 * its menu), as the clock leaves the scene without data.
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

#include "vice.h"

#ifdef HAVE_SCOPEVIDEO

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "videoarch.h"

#include "cmdline.h"
#include "lib.h"
#include "log.h"
#include "machine.h"
#include "mem.h"
#include "palette.h"
#include "resources.h"
#include "scopegame.h"
#include "scopevideo.h"
#include "util.h"
#include "video.h"
#include "viewport.h"

#define PORT        5004
#define STEPS       512
#define ORBITS_MAX  256
#define ORBIT_BYTES (STEPS / 8)
#define HEAD        36
#define PER_PACKET  22      /* orbits: 36 + 22 * 64 bytes fit into an Ethernet frame */

#define S_HEAD      22
#define S_BYTES     10
#define S_PACKET    144     /* shapes: 22 + 144 * 10 bytes */
#define S_BRIGHT    48      /* beam time per length, in 1/16 of the clock's usual: short strokes get their share */
#define S_DIM       0x80    /* in a shape's kind: the background, which the clock draws dim */
#define S_ON        3       /* pictures of a stage until it changes over to shapes, ... */
#define S_OFF       25      /* ... and without one until it goes back (the last shapes stay) */

#define LINE_FIRST  20      /* raster lines a game's state is read at: before the first sprite ... */
#define LINE_LAST   251     /* ... to the end of the last row */

#define W_MAX       1024
#define H_MAX       1024
#define MARGIN      8       /* pixels of the border around the graphics */

#define SIZE        0.95f   /* the picture's half width (or the outer ring), 1: full scale */
/* A flat ellipse's half height in pitches of the orbits: its lines, at the
   ellipse's mean height (2 / pi), are a quarter pitch off the middle */
#define LINE_E      (0.25 * M_PI / 2.0)

#define ASK_MS      500
#define KNOWN_MS    5000    /* that long without a word from the clock: look for it again */
#define REPEAT_MS   60      /* no new picture that long: the last one again, ... */
#define AGAIN_MS    40      /* ... every so often */

enum { MODE_LINES = 0, MODE_RINGS = 1, MODE_SHAPES = 2 };

/* ------------------------------------------------------------------------- */
/* Shared with the thread, under the lock */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;

static struct {
    int w, h;
    float aspect;               /* the picture's, width / height */
    uint8_t luma[256];          /* of the palette */
    int64_t ms;                 /* when it was complete */
    uint8_t pix[W_MAX * H_MAX]; /* palette indices, w per line */
} pic;
static int pic_new;
static int pic_menu;                /* VICE's menu */
static scopegame_state_t game;      /* with MODE_SHAPES, what the picture was made from (a bank of 255: nothing) */
static int quit;

/* Settings; the thread reads them under the lock */
static int sv_mode = MODE_LINES;
static int sv_phase = -12;      /* 1/10 degree the beam is ahead of its step */
static int sv_delay = 40;       /* ms */
static int sv_gamma = 160;      /* 1/100 */
static int sv_contrast = 1;     /* automatic */
static char *sv_address = NULL;

static int sv_enabled = 0;
static int running = 0;
static pthread_t thread;
static int sock = -1;
static struct video_canvas_s *the_canvas = NULL;    /* the C128 has two: the first one that draws */

static log_t sv_log = LOG_DEFAULT;

static int64_t now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------------- */
/* The emulation's side */

/* A game moves its characters and sprites while the beam is on its way, so no
   moment shows the picture as a whole. Every row of characters and every sprite
   is read at the line where the VIC-II reads it: as it is on the screen */
static scopegame_state_t beam;

void scopevideo_line(unsigned int line)
{
    static int io = -1, ram = -1;
    uint8_t vic[0x2f];
    unsigned int i, screen, row;

    if (line < LINE_FIRST || line > LINE_LAST || !running || sv_mode != MODE_SHAPES
        || (machine_class != VICE_MACHINE_C64SC && machine_class != VICE_MACHINE_C64)) {
        return;
    }
    if (io < 0) {
        io = mem_bank_from_name("io");
        ram = mem_bank_from_name("ram");
    }
    for (i = 0; i < sizeof vic; i++) {
        vic[i] = mem_bank_peek(io, (uint16_t)(0xd000 + i), NULL);
    }
    if (line == LINE_FIRST) {
        memset(&beam, 0, sizeof beam);
        beam.bank = mem_bank_peek(io, 0xdd00, NULL) & 3;
        for (i = 0; i < sizeof beam.mem; i++) {
            beam.mem[i] = mem_bank_peek(ram, (uint16_t)(0xc000 + i), NULL);
        }
    }
    if (line == 0x33 + 8 * SCOPEGAME_SKY) {
        beam.sky = vic[0x16];
    }
    if (line == 0x33 + 8 * SCOPEGAME_ROW) {
        beam.vic[0x11] = vic[0x11];
        beam.vic[0x16] = vic[0x16];
        beam.vic[0x18] = vic[0x18];
    }
    screen = (unsigned int)(vic[0x18] & 0xf0) << 6;
    row = (line - 0x30) >> 3;
    if (line >= 0x30 && row < 25 && (line & 7) == (vic[0x11] & 7u)) {
        for (i = row * 40; i < (row + 1) * 40; i++) {
            beam.mem[screen + i] = mem_bank_peek(ram, (uint16_t)(0xc000 + screen + i), NULL);
        }
    }
    for (i = 0; i < 8; i++) {
        if ((vic[0x15] >> i & 1) && vic[2 * i + 1] == line && !(beam.vic[0x15] >> i & 1)) {
            unsigned int p = screen + 0x3f8 + i;

            beam.vic[0x15] |= (uint8_t)(1 << i);
            beam.vic[0x10] |= vic[0x10] & (uint8_t)(1 << i);
            beam.vic[0x1c] |= vic[0x1c] & (uint8_t)(1 << i);
            beam.vic[2 * i] = vic[2 * i];
            beam.vic[2 * i + 1] = vic[2 * i + 1];
            beam.vic[0x27 + i] = vic[0x27 + i];
            beam.mem[p] = mem_bank_peek(ram, (uint16_t)(0xc000 + p), NULL);
        }
    }
    if (line == LINE_LAST) {
        pthread_mutex_lock(&lock);
        game = beam;
        pthread_mutex_unlock(&lock);
    }
}

void scopevideo_frame(struct video_canvas_s *canvas, int menu)
{
    const geometry_t *g = canvas->geometry;
    const draw_buffer_t *d = canvas->draw_buffer;
    const palette_t *p = canvas->palette;
    int x0, y0, x1, y1, y;
    unsigned int i;

    if (!running || d == NULL || d->draw_buffer == NULL || p == NULL) {
        return;
    }
    if (the_canvas == NULL) {
        the_canvas = canvas;
    }
    if (canvas != the_canvas) {
        return;
    }

    x0 = (int)g->gfx_position.x - MARGIN;
    y0 = (int)g->gfx_position.y - MARGIN;
    x1 = (int)(g->gfx_position.x + g->gfx_size.width) + MARGIN;
    y1 = (int)(g->gfx_position.y + g->gfx_size.height) + MARGIN;
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > (int)g->screen_size.width ? (int)g->screen_size.width : x1;
    y1 = y1 > (int)g->screen_size.height ? (int)g->screen_size.height : y1;
    x1 = x1 - x0 > W_MAX ? x0 + W_MAX : x1;
    y1 = y1 - y0 > H_MAX ? y0 + H_MAX : y1;
    if (x1 <= x0 || y1 <= y0) {
        return;
    }

    pthread_mutex_lock(&lock);
    pic.w = x1 - x0;
    pic.h = y1 - y0;
    pic.aspect = (float)pic.w / (float)pic.h;
    if (g->pixel_aspect_ratio > 0.0f) {
        pic.aspect *= g->pixel_aspect_ratio;
    }
    for (y = 0; y < pic.h; y++) {
        memcpy(pic.pix + y * pic.w,
               d->draw_buffer + (size_t)(y0 + y) * d->draw_buffer_pitch
               + x0 + g->extra_offscreen_border_left, (size_t)pic.w);
    }
    memset(pic.luma, 0, sizeof pic.luma);
    for (i = 0; i < p->num_entries && i < 256; i++) {
        pic.luma[i] = (uint8_t)((299 * p->entries[i].red + 587 * p->entries[i].green
                                 + 114 * p->entries[i].blue) / 1000);
    }
    pic_menu = menu;
    pic.ms = now_ms();
    pic_new = 1;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}

/* ------------------------------------------------------------------------- */
/* The picture as orbits (the thread's side) */

static struct {
    int valid, mode, phase, w, h;
    float aspect;
    int n;                      /* orbits */
    float a, b, c;              /* for the clock: lines: half width, half height, an ellipse's
                                   half height; rings: radius, gains of X and Y */
    float x[STEPS], width[STEPS];   /* lines: column and width of a step, in pixels */
    float sine[STEPS], cosine[STEPS];
} enc;

static float light[W_MAX * H_MAX];                      /* the picture's brightness, 0 - 1 */
static float sum[W_MAX + 1];
static uint8_t bits[ORBITS_MAX * ORBIT_BYTES];
static float err_out[STEPS];
static uint32_t seed = 1;

/* -0.5 .. 0.5 */
static float noise(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (float)(seed >> 8) / 16777216.0f - 0.5f;
}

static void enc_setup(int mode, int phase)
{
    int k;

    if (enc.valid && enc.mode == mode && enc.phase == phase
        && enc.w == pic.w && enc.h == pic.h && enc.aspect == pic.aspect) {
        return;
    }
    enc.valid = 1;
    enc.mode = mode;
    enc.phase = phase;
    enc.w = pic.w;
    enc.h = pic.h;
    enc.aspect = pic.aspect;

    for (k = 0; k < STEPS; k++) {
        double phi = (k + 0.5) * 2.0 * M_PI / STEPS + phase / 10.0 * M_PI / 180.0;
        double w = fabs(sin(phi)) * 2.0 * M_PI / STEPS * enc.w / 2.0;

        enc.sine[k] = (float)sin(phi);
        enc.cosine[k] = (float)cos(phi);
        enc.x[k] = (float)((1.0 - cos(phi)) / 2.0 * enc.w);
        enc.width[k] = (float)(w < 1.0 ? 1.0 : w);
    }
    if (mode == MODE_LINES) {
        enc.n = enc.h < ORBITS_MAX ? enc.h : ORBITS_MAX;
        enc.a = enc.aspect >= 1.0f ? SIZE : SIZE * enc.aspect;
        enc.b = enc.a / enc.aspect;
        enc.c = (float)(2.0 * LINE_E / enc.n) * enc.b;
    } else {
        enc.n = ORBITS_MAX;
        enc.a = SIZE;
        enc.b = enc.c = 1.0f;
    }
}

/* The picture's brightness, from its colours. With the automatic contrast the
   darkest and the brightest colour on the screen become dark and full, as
   one bit per step can't show the C64's light blue on blue. It follows
   slowly, and a dark or evenly coloured screen isn't torn apart */
static void enc_light(int gamma_, int contrast)
{
    static float lo = 0.0f, hi = 255.0f;
    float lut[256];
    int count[256], total = enc.w * enc.h, few = total / 200, i, n;
    float l = 0.0f, h = 255.0f;

    if (contrast) {
        memset(count, 0, sizeof count);
        for (i = 0; i < total; i++) {
            count[pic.luma[pic.pix[i]]]++;
        }
        for (i = 0, n = count[0]; i < 255 && n <= few; n += count[++i]) {
        }
        l = i < 96 ? (float)i : 96.0f;
        for (i = 255, n = count[255]; i > 0 && n <= few; n += count[--i]) {
        }
        h = (float)i < l + 64.0f ? l + 64.0f : (float)i;
    }
    lo += (l - lo) * 0.1f;
    hi += (h - hi) * 0.1f;
    for (i = 0; i < 256; i++) {
        float v = (pic.luma[i] - lo) / (hi - lo);

        v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
        lut[i] = powf(v, gamma_ / 100.0f);
    }
    for (i = 0; i < total; i++) {
        light[i] = lut[pic.pix[i]];
    }
}

/* One step: its brightness becomes a bit; what's left over goes to the next
   step and to the same step of the next orbit */
static inline void put(int i, int k, float v, float *run)
{
    int black = v <= 0.0f, on;

    v += 0.6f * *run + 0.4f * err_out[k];
    on = !black && v >= 0.5f + 0.5f * noise();  /* (no stray dots in the dark) */
    if (on) {
        bits[i * ORBIT_BYTES + (k >> 3)] |= (uint8_t)(1 << (k & 7));
    }
    *run = err_out[k] = v - (on ? 1.0f : 0.0f);
}

static void encode_lines(void)
{
    float run = 0.0f;
    int i, k, x, row, have = -1;

    for (i = 0; i < enc.n; i++) {
        for (k = 0; k < STEPS; k++) {
            float l, r, v;
            int li, ri;

            row = (int)((i + 0.5f - (float)LINE_E * enc.sine[k]) * enc.h / enc.n);
            row = row < 0 ? 0 : row >= enc.h ? enc.h - 1 : row;
            if (row != have) {
                have = row;
                for (x = 0; x < enc.w; x++) {
                    sum[x + 1] = sum[x] + light[row * enc.w + x];
                }
            }
            /* The mean of the pixels it passes over */
            l = enc.x[k] - enc.width[k] / 2.0f;
            r = enc.x[k] + enc.width[k] / 2.0f;
            l = l < 0.0f ? 0.0f : l;
            r = r > (float)enc.w ? (float)enc.w : r;
            li = (int)l;
            ri = (int)r;
            li = li >= enc.w ? enc.w - 1 : li;
            ri = ri >= enc.w ? enc.w - 1 : ri;
            v = sum[ri] + (r - ri) * (sum[ri + 1] - sum[ri])
                - sum[li] - (l - li) * (sum[li + 1] - sum[li]);
            v /= enc.width[k];
            /* The beam slows down at the ends of a line, where it would glow brighter */
            put(i, k, v * fabsf(enc.sine[k]), &run);
        }
    }
}

static inline float at(int x, int y)
{
    return x < 0 || y < 0 || x >= enc.w || y >= enc.h ? 0.0f : light[y * enc.w + x];
}

static void encode_rings(void)
{
    /* The picture's corners are on the outermost ring */
    float hh = 1.0f / sqrtf(1.0f + enc.aspect * enc.aspect), hw = hh * enc.aspect;
    float run = 0.0f;
    int i, k;

    for (i = 0; i < enc.n; i++) {
        float r = (i + 0.5f) / enc.n;

        for (k = 0; k < STEPS; k++) {
            float x = (1.0f - r * enc.cosine[k] / hw) / 2.0f * enc.w - 0.5f;
            float y = (1.0f - r * enc.sine[k] / hh) / 2.0f * enc.h - 0.5f;
            int xi = (int)floorf(x), yi = (int)floorf(y);
            float fx = x - xi, fy = y - yi;
            float v = (at(xi, yi) * (1.0f - fx) + at(xi + 1, yi) * fx) * (1.0f - fy)
                      + (at(xi, yi + 1) * (1.0f - fx) + at(xi + 1, yi + 1) * fx) * fy;

            /* An inner ring is shorter and takes as long: it would glow brighter */
            put(i, k, v * r, &run);
        }
    }
}

static void encode(void)
{
    int k;

    memset(bits, 0, sizeof bits);
    for (k = 0; k < STEPS; k++) {
        err_out[k] = noise();
    }
    if (enc.mode == MODE_LINES) {
        encode_lines();
    } else {
        encode_rings();
    }
}

/* ------------------------------------------------------------------------- */
/* The network */

static void put16(uint8_t *p, unsigned int v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v & 0xffff);
    put16(p + 2, v >> 16);
}

static void putf(uint8_t *p, float f)
{
    uint32_t v;

    memcpy(&v, &f, 4);
    put32(p, v);
}

static void send_frame(const struct sockaddr_in *to, uint32_t no, uint32_t show, int delay)
{
    uint8_t p[HEAD + PER_PACKET * ORBIT_BYTES];
    int i;

    memset(p, 0, HEAD);
    memcpy(p, "SVU1", 4);
    put32(p + 4, no);
    put32(p + 8, show);
    put16(p + 12, (unsigned int)enc.n);
    put16(p + 14, STEPS);
    put16(p + 20, enc.mode == MODE_LINES ? 1 : 0);
    put16(p + 22, (unsigned int)delay);
    putf(p + 24, enc.a);
    putf(p + 28, enc.b);
    putf(p + 32, enc.c);
    for (i = 0; i < enc.n; i += PER_PACKET) {
        int n = enc.n - i < PER_PACKET ? enc.n - i : PER_PACKET;

        put16(p + 16, (unsigned int)i);
        put16(p + 18, (unsigned int)n);
        memcpy(p + HEAD, bits + i * ORBIT_BYTES, (size_t)(n * ORBIT_BYTES));
        /* (a full buffer or a network that is gone: the frame is lost, nothing else) */
        (void)sendto(sock, p, (size_t)(HEAD + n * ORBIT_BYTES), 0, (const struct sockaddr *)to, sizeof *to);
    }
}

static void send_shapes(const struct sockaddr_in *to, uint32_t no, uint32_t show, int delay,
                        const scopegame_shape_t *s, int count)
{
    uint8_t p[S_HEAD + S_PACKET * S_BYTES];
    int i, j, k;

    memcpy(p, "SVS1", 4);
    put32(p + 4, no);
    put32(p + 8, show);
    put16(p + 12, (unsigned int)count);
    put16(p + 18, (unsigned int)delay);
    put16(p + 20, S_BRIGHT);
    for (i = 0; i < count; i += S_PACKET) {
        int n = count - i < S_PACKET ? count - i : S_PACKET;

        put16(p + 14, (unsigned int)i);
        put16(p + 16, (unsigned int)n);
        for (j = 0; j < n; j++) {
            uint8_t *b = p + S_HEAD + j * S_BYTES;

            b[0] = (uint8_t)(s[i + j].kind | (s[i + j].part == SCOPEGAME_BACK ? S_DIM : 0));
            b[1] = s[i + j].mask;
            for (k = 0; k < 4; k++) {
                float v = s[i + j].v[k] * 8192.0f;

                v = v < -32767.0f ? -32767.0f : v > 32767.0f ? 32767.0f : v;
                put16(b + 2 + 2 * k, (unsigned int)lrintf(v) & 0xffff);
            }
        }
        (void)sendto(sock, p, (size_t)(S_HEAD + n * S_BYTES), 0, (const struct sockaddr *)to, sizeof *to);
    }
}

static void ask(const struct sockaddr_in *to)
{
    (void)sendto(sock, "SVU?", 4, 0, (const struct sockaddr *)to, sizeof *to);
}

static void ask_all(void)
{
    struct ifaddrs *all, *i;

    if (getifaddrs(&all) < 0) {
        return;
    }
    for (i = all; i != NULL; i = i->ifa_next) {
        struct sockaddr_in to;

        if (i->ifa_addr == NULL || i->ifa_addr->sa_family != AF_INET || i->ifa_broadaddr == NULL
            || !(i->ifa_flags & IFF_BROADCAST) || !(i->ifa_flags & IFF_UP)) {
            continue;
        }
        memcpy(&to, i->ifa_broadaddr, sizeof to);
        to.sin_port = htons(PORT);
        ask(&to);
    }
    freeifaddrs(all);
}

static void *scopevideo_thread(void *arg)
{
    struct sockaddr_in clock_addr, from;
    int known = 0, open = 0, told = 0;  /* the clock: address known, VIDEO open, logged */
    int64_t heard = 0, asked = -ASK_MS, sent = 0, now;
    uint32_t no = 0;
    static scopegame_state_t state;
    static scopegame_shape_t found[SCOPEGAME_MAX], shown[SCOPEGAME_MAX];
    int i, nshown = 0, as_shapes = 0, streak = 0;   /* streak: pictures that want the other kind */

    memset(&clock_addr, 0, sizeof clock_addr);
    for (;;) {
        int fresh, stop, mode, phase, delay, menu, have = 0;
        int64_t made;
        struct in_addr fixed;
        struct timespec until;
        struct timeval tv;
        uint8_t m[256];
        ssize_t n;

        /* Wait for a picture, but not longer than 20 ms */
        gettimeofday(&tv, NULL);
        until.tv_sec = tv.tv_sec;
        until.tv_nsec = tv.tv_usec * 1000L + 20000000L;
        if (until.tv_nsec >= 1000000000L) {
            until.tv_nsec -= 1000000000L;
            until.tv_sec++;
        }
        pthread_mutex_lock(&lock);
        if (!pic_new && !quit) {
            pthread_cond_timedwait(&wake, &lock, &until);
        }
        now = now_ms();
        stop = quit;
        fresh = pic_new;
        pic_new = 0;
        mode = sv_mode;
        phase = sv_phase;
        delay = sv_delay;
        fixed.s_addr = INADDR_NONE;
        if (sv_address != NULL && *sv_address != '\0') {
            inet_pton(AF_INET, sv_address, &fixed);
        }
        made = fresh ? pic.ms : now;
        menu = pic_menu;
        if (fresh && mode == MODE_SHAPES && !menu) {
            state = game;
        }
        if (open && !stop && pic.w > 0 && (fresh || (now - pic.ms >= REPEAT_MS && now - sent >= AGAIN_MS))) {
            have = 1;
            enc_setup(mode == MODE_SHAPES ? MODE_LINES : mode, phase);
            enc_light(sv_gamma, sv_contrast);
        }
        pthread_mutex_unlock(&lock);

        if (stop) {
            break;
        }
        if (mode != MODE_SHAPES || menu) {
            as_shapes = streak = 0;
        } else if (fresh) {
            int count = scopegame_shapes(&state, found, SCOPEGAME_MAX);

            streak = (count > 0) != as_shapes ? streak + 1 : 0;
            if (streak >= (as_shapes ? S_OFF : S_ON)) {
                as_shapes = !as_shapes;
                streak = 0;
            }
            if (count > 0) {
                memcpy(shown, found, (size_t)count * sizeof found[0]);
                nshown = count;
            }
        }
        if (have) {
            if (as_shapes) {
                send_shapes(&clock_addr, no++, (uint32_t)(made + delay), delay, shown, nshown);
            } else {
                encode();
                send_frame(&clock_addr, no++, (uint32_t)(made + delay), delay);
            }
            sent = now;
        }

        for (;;) {
            socklen_t len = sizeof from;

            n = recvfrom(sock, m, sizeof m - 1, 0, (struct sockaddr *)&from, &len);
            if (n < 0) {
                break;
            }
            m[n] = 0;
            if (known && from.sin_addr.s_addr != clock_addr.sin_addr.s_addr) {
                continue;
            }
            if (!memcmp(m, "SVU!", 4) || !memcmp(m, "SVU-", 4)) {
                int is_open = m[3] == '!';

                if (!known || is_open != open || !told) {
                    char a[INET_ADDRSTRLEN];

                    inet_ntop(AF_INET, &from.sin_addr, a, sizeof a);
                    log_message(sv_log, is_open ? "The clock at %s shows the picture"
                                                : "The clock is at %s, in another scene: it switches to VIDEO", a);
                    told = 1;
                }
                clock_addr = from;
                known = 1;
                open = is_open;
                heard = now;
            } else if (n > 5 && !memcmp(m, "wifi:", 5)) {
                heard = now;
                log_verbose(sv_log, "%s", (const char *)m);
            }
        }

        if (known && now - heard > KNOWN_MS) {
            log_message(sv_log, "The clock doesn't answer any more");
            known = open = told = 0;
        }
        if (now - asked >= (open ? 2 * ASK_MS : ASK_MS)) {
            asked = now;
            if (known) {
                ask(&clock_addr);
            } else if (fixed.s_addr != INADDR_NONE) {
                memset(&from, 0, sizeof from);
                from.sin_family = AF_INET;
                from.sin_addr = fixed;
                from.sin_port = htons(PORT);
                ask(&from);
            } else {
                ask_all();
            }
        }
    }

    /* The clock goes back to its scene before */
    if (open) {
        for (i = 0; i < 3; i++) {
            (void)sendto(sock, "SVU.", 4, 0, (const struct sockaddr *)&clock_addr, sizeof clock_addr);
            usleep(20000);
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */

static int scopevideo_start(void)
{
    int on = 1;

    if (running) {
        return 0;
    }
    if (sv_log == LOG_DEFAULT) {
        sv_log = log_open("ScopeVideo");
    }
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        log_error(sv_log, "No socket: %s", strerror(errno));
        return -1;
    }
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
    fcntl(sock, F_SETFD, FD_CLOEXEC);
    quit = 0;
    pic_new = 0;
    pic.w = 0;
    game.bank = 255;
    the_canvas = NULL;
    if (pthread_create(&thread, NULL, scopevideo_thread, NULL) != 0) {
        log_error(sv_log, "No thread");
        close(sock);
        sock = -1;
        return -1;
    }
    running = 1;
    return 0;
}

static void scopevideo_stop(void)
{
    if (!running) {
        return;
    }
    running = 0;
    pthread_mutex_lock(&lock);
    quit = 1;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
    pthread_join(thread, NULL);
    close(sock);
    sock = -1;
}

void scopevideo_shutdown(void)
{
    scopevideo_stop();
    lib_free(sv_address);
    sv_address = NULL;
}

/* ------------------------------------------------------------------------- */

static int set_enabled(int val, void *param)
{
    val = val ? 1 : 0;
    if (val && scopevideo_start() < 0) {
        return -1;
    }
    if (!val) {
        scopevideo_stop();
    }
    sv_enabled = val;
    return 0;
}

static int set_locked(int *what, int val, int min, int max)
{
    if (val < min || val > max) {
        return -1;
    }
    pthread_mutex_lock(&lock);
    *what = val;
    pthread_mutex_unlock(&lock);
    return 0;
}

static int set_mode(int val, void *param)
{
    return set_locked(&sv_mode, val, MODE_LINES, MODE_SHAPES);
}

static int set_phase(int val, void *param)
{
    return set_locked(&sv_phase, val, -450, 450);
}

static int set_delay(int val, void *param)
{
    return set_locked(&sv_delay, val, 10, 150);
}

static int set_gamma(int val, void *param)
{
    return set_locked(&sv_gamma, val, 50, 300);
}

static int set_contrast(int val, void *param)
{
    return set_locked(&sv_contrast, val ? 1 : 0, 0, 1);
}

static int set_address(const char *val, void *param)
{
    struct in_addr a;

    if (val != NULL && *val != '\0' && inet_pton(AF_INET, val, &a) != 1) {
        return -1;
    }
    pthread_mutex_lock(&lock);
    util_string_set(&sv_address, val != NULL ? val : "");
    pthread_mutex_unlock(&lock);
    return 0;
}

/* (the switch last: the others are set when it starts) */
static const resource_int_t resources_int[] = {
    { "ScopeVideoMode", MODE_LINES, RES_EVENT_NO, NULL,
      &sv_mode, set_mode, NULL },
    { "ScopeVideoPhase", -12, RES_EVENT_NO, NULL,
      &sv_phase, set_phase, NULL },
    { "ScopeVideoDelay", 40, RES_EVENT_NO, NULL,
      &sv_delay, set_delay, NULL },
    { "ScopeVideoGamma", 160, RES_EVENT_NO, NULL,
      &sv_gamma, set_gamma, NULL },
    { "ScopeVideoAutoContrast", 1, RES_EVENT_NO, NULL,
      &sv_contrast, set_contrast, NULL },
    { "ScopeVideo", 0, RES_EVENT_NO, NULL,
      &sv_enabled, set_enabled, NULL },
    RESOURCE_INT_LIST_END
};

static const resource_string_t resources_string[] = {
    { "ScopeVideoAddress", "", RES_EVENT_NO, NULL,
      &sv_address, set_address, NULL },
    RESOURCE_STRING_LIST_END
};

int scopevideo_resources_init(void)
{
    if (resources_register_string(resources_string) < 0) {
        return -1;
    }
    return resources_register_int(resources_int);
}

static const cmdline_option_t cmdline_options[] =
{
    { "-scopevideo", SET_RESOURCE, CMDLINE_ATTRIB_NONE,
      NULL, NULL, "ScopeVideo", (resource_value_t)1,
      NULL, "Send the picture to the oscilloscope clock" },
    { "+scopevideo", SET_RESOURCE, CMDLINE_ATTRIB_NONE,
      NULL, NULL, "ScopeVideo", (resource_value_t)0,
      NULL, "Don't send the picture to the oscilloscope clock" },
    { "-scopevideomode", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "ScopeVideoMode", NULL,
      "<mode>", "How the oscilloscope clock draws the picture (0: lines, 1: rings, 2: games it knows as shapes)" },
    { "-scopevideoaddress", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "ScopeVideoAddress", NULL,
      "<IP>", "IP address of the oscilloscope clock (default: found by a broadcast)" },
    { "-scopevideophase", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "ScopeVideoPhase", NULL,
      "<1/10 degrees>", "Phase of the oscilloscope clock's beam (-450 - 450, default -12)" },
    { "-scopevideodelay", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "ScopeVideoDelay", NULL,
      "<ms>", "Delay of the picture on the oscilloscope clock (10 - 150, default 40)" },
    { "-scopevideogamma", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "ScopeVideoGamma", NULL,
      "<1/100>", "Gamma of the picture on the oscilloscope clock (50 - 300, default 160)" },
    { "-scopevideoautocontrast", SET_RESOURCE, CMDLINE_ATTRIB_NONE,
      NULL, NULL, "ScopeVideoAutoContrast", (resource_value_t)1,
      NULL, "The darkest and brightest colour on the screen become dark and full" },
    { "+scopevideoautocontrast", SET_RESOURCE, CMDLINE_ATTRIB_NONE,
      NULL, NULL, "ScopeVideoAutoContrast", (resource_value_t)0,
      NULL, "Send the colours' own brightness to the oscilloscope clock" },
    CMDLINE_LIST_END
};

int scopevideo_cmdline_options_init(void)
{
    return cmdline_register_options(cmdline_options);
}

#endif /* HAVE_SCOPEVIDEO */
