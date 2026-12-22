/** \file   scopegame.c
 * \brief   Games as lines and ellipses for an oscilloscope clock
 *
 * The emulated game does everything as always; here its sprites and the
 * characters on its screen become strokes, as in a vector arcade game. A game
 * needs its own rules: what its characters mean and how its hero looks. Known:
 * The Great Giana Sisters. No file of VICE's is needed here, so the clock's
 * repository can build and test this alone (simulator/tools/orbit-game there).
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

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "scopegame.h"

#define PI 3.14159265358979f

#define SCALE  0.0135f          /* picture units per pixel */
#define TITLE_SCALE 0.0092f     /* the title's: three or four of its letters at a time */
#define TITLE_CY 112.0f         /* and the pixel line in the middle */
#define GROUND_Y (-0.8f)        /* the ground's surface, pixel line 176 */
#define AHEAD  22.0f            /* pixels the view is ahead of the hero */
#define EDGE   1.3f             /* the round screen */
#define CUT    1.4f             /* strokes are cut here (the clock cuts them at its edge, after its burn-in drift) */

/* ------------------------------------------------------------------------- */
/* The list. Coordinates go in as pixels, y down, moved by ox, oy */

static struct {
    scopegame_shape_t *s;
    int n, max, part;
    float ox, oy;               /* where the part being drawn is */
    float cx, cy, scale;        /* the view's middle, picture units per pixel */
    float floor;                /* nothing below it (picture units): the C64's lower border hides it */
} li;

#define NO_FLOOR (-1e9f)

static void add(int kind, int mask, float a, float b, float c, float d)
{
    if (li.n < li.max) {
        scopegame_shape_t *s = &li.s[li.n++];

        s->kind = (uint8_t)kind;
        s->mask = (uint8_t)mask;
        s->part = (uint8_t)li.part;
        s->v[0] = a;
        s->v[1] = b;
        s->v[2] = c;
        s->v[3] = d;
    }
}

static int square;              /* the screen: a square, +-EDGE, instead of the round one */

void scopegame_square(int on)
{
    square = on;
}

static int outside(float x, float y)
{
    return y < li.floor || (square ? fabsf(x) > EDGE || fabsf(y) > EDGE : hypotf(x, y) > EDGE);
}

/* A stroke's part inside the square, t0 to t1 of its length: one axis */
static int inside(float p, float d, float *t0, float *t1)
{
    float a, b;

    if (fabsf(d) < 1e-6f) {
        return fabsf(p) <= EDGE;
    }
    a = (-EDGE - p) / d;
    b = (EDGE - p) / d;
    *t0 = fmaxf(*t0, fminf(a, b));
    *t1 = fminf(*t1, fmaxf(a, b));
    return *t0 < *t1;
}

static float ux(float x) { return (x + li.ox - li.cx) * li.scale; }
static float uy(float y) { return (li.cy - y - li.oy) * li.scale; }

/* A stroke's part above the floor, t0 to t1 of its length */
static int above(float y, float dy, float *t0, float *t1)
{
    float t;

    if (fabsf(dy) < 1e-6f) {
        return y >= li.floor;
    }
    t = (li.floor - y) / dy;
    if (dy > 0.0f) {
        *t0 = fmaxf(*t0, t);
    } else {
        *t1 = fminf(*t1, t);
    }
    return *t0 < *t1;
}

static void unit_line(float x1, float y1, float x2, float y2)
{
    float dx = x2 - x1, dy = y2 - y1, a = dx * dx + dy * dy;
    float b = x1 * dx + y1 * dy, d = b * b - a * (x1 * x1 + y1 * y1 - CUT * CUT), t0 = 0.0f, t1 = 1.0f;

    if (!above(y1, dy, &t0, &t1)) {
        return;
    }
    if (square) {
        if (a >= 1e-10f && inside(x1, dx, &t0, &t1) && inside(y1, dy, &t0, &t1)) {
            add(SCOPEGAME_LINE, 0xff, x1 + t0 * dx, y1 + t0 * dy, x1 + t1 * dx, y1 + t1 * dy);
        }
        return;
    }
    if (a < 1e-10f || d <= 0.0f) {
        return;
    }
    t0 = fmaxf(t0, (-b - sqrtf(d)) / a);
    t1 = fminf(t1, (-b + sqrtf(d)) / a);
    if (t0 < t1) {
        add(SCOPEGAME_LINE, 0xff, x1 + t0 * dx, y1 + t0 * dy, x1 + t1 * dx, y1 + t1 * dy);
    }
}

/* A traced sprite's strokes, kept: tracing takes a small machine some ms, and they stay the same until the
   sprite changes. In half pixels, where all its points are */
#define KEPT     24
#define KEPT_MAX 48
static struct kept_s {
    uint32_t key, used;
    uint8_t n, v[KEPT_MAX][4];
} kept[KEPT], *keep;            /* keep: the one being traced */
static int keep_n;

static void line(float x1, float y1, float x2, float y2)
{
    if (keep != NULL) {
        if (keep_n < KEPT_MAX) {
            uint8_t *v = keep->v[keep_n];

            v[0] = (uint8_t)(x1 * 2.0f);
            v[1] = (uint8_t)(y1 * 2.0f);
            v[2] = (uint8_t)(x2 * 2.0f);
            v[3] = (uint8_t)(y2 * 2.0f);
        }
        keep_n++;
        return;
    }
    unit_line(ux(x1), uy(y1), ux(x2), uy(y2));
}

static void path(const float *p, int points)
{
    int i;

    for (i = 1; i < points; i++) {
        line(p[2 * i - 2], p[2 * i - 1], p[2 * i], p[2 * i + 1]);
    }
}
#define PATH(...) do { const float p_[] = { __VA_ARGS__ }; path(p_, (int)(sizeof p_ / sizeof p_[0] / 2)); } while (0)

static void ellipse(float cx, float cy, float rx, float ry, int mask)
{
    float x[17], y[17];
    int i, over = 0;

    for (i = 0; i <= 16; i++) {
        x[i] = ux(cx - rx * cosf(i * PI / 8.0f));
        y[i] = uy(cy - ry * sinf(i * PI / 8.0f));
        over |= i < 16 && (mask >> (i >> 1) & 1) && outside(x[i], y[i]);
    }
    if (over && square && li.part == SCOPEGAME_BACK) {  /* (the clock does this at the round edge) */
        for (i = 0; i < 8; i++) {
            if (outside(x[2 * i + 1], y[2 * i + 1])) {
                mask &= ~(1 << i);
            }
        }
        if (!(mask & 0xff)) {
            return;
        }
    }
    if (!over || li.part == SCOPEGAME_BACK) {     /* (the background may lose an octant at the edge) */
        add(SCOPEGAME_ELLIPSE, mask, ux(cx), uy(cy), rx * li.scale, ry * li.scale);
        return;
    }
    for (i = 0; i < 16; i++) {  /* over the edge whole octants would go: as strokes */
        if (mask >> (i >> 1) & 1) {
            unit_line(x[i], y[i], x[i + 1], y[i + 1]);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Sprites: 24 x 24 pixels of colours, -1: nothing */

#define N 24
enum { WHITE = 1, RED = 2, BLUE = 6, YELLOW = 7, SKIN = 10 };

static void put_sprite(const scopegame_state_t *st, int ptr, int multi, int colour, int dy, int8_t px[N][N])
{
    const uint8_t *d = st->mem + ptr * 64;
    int x, y;

    for (y = 0; y < 21 && y + dy < N; y++) {
        unsigned int v = (unsigned int)d[3 * y] << 16 | (unsigned int)d[3 * y + 1] << 8 | d[3 * y + 2];

        for (x = 0; x < N; x++) {
            unsigned int b = multi ? v >> (22 - (x & ~1)) & 3 : (v >> (23 - x) & 1) * 2;

            if (b) {
                px[y + dy][x] = (int8_t)(b == 1 ? SKIN : b == 3 ? RED : colour);
            }
        }
    }
}

/* Regions smaller than min pixels go to the neighbour they share the longest edge with */
static void despeckle(int8_t px[N][N], int min)
{
    static const int8_t dir[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    static uint16_t q[N * N], best[N * N];
    int round, i, j, k, c;

    for (round = 0; round < 40; round++) {
        static uint8_t seen[N][N];
        int bn = 0, bto = -1;

        memset(seen, 0, sizeof seen);
        for (i = 0; i < N * N; i++) {
            int touch[17], n = 1, to = 0;

            if (seen[i / N][i % N]) {
                continue;
            }
            memset(touch, 0, sizeof touch);
            c = px[i / N][i % N];
            q[0] = (uint16_t)i;
            seen[i / N][i % N] = 1;
            for (j = 0; j < n; j++) {
                for (k = 0; k < 4; k++) {
                    int x = q[j] % N + dir[k][0], y = q[j] / N + dir[k][1];

                    if (x < 0 || y < 0 || x >= N || y >= N) {
                        touch[0]++;
                    } else if (px[y][x] != c) {
                        touch[px[y][x] + 1]++;
                    } else if (!seen[y][x]) {
                        seen[y][x] = 1;
                        q[n++] = (uint16_t)(y * N + x);
                    }
                }
            }
            if (n < min && (!bn || n < bn)) {
                for (k = 1; k < 17; k++) {
                    to = touch[k] > touch[to] ? k : to;
                }
                bn = n;
                bto = to - 1;
                memcpy(best, q, (size_t)n * sizeof *q);
            }
        }
        if (!bn) {
            return;
        }
        for (i = 0; i < bn; i++) {
            px[best[i] / N][best[i] % N] = (int8_t)bto;
        }
    }
}

typedef struct point_s { float x, y; } point_t;

/* Ramer-Douglas-Peucker: the points of p[a..b] that matter, as strokes */
static void simplify(const point_t *p, int a, int b, float eps)
{
    float dx = p[b].x - p[a].x, dy = p[b].y - p[a].y, l = hypotf(dx, dy), far = 0.0f;
    int i, at = a;

    for (i = a + 1; i < b; i++) {
        float d = l > 0.0f ? fabsf(dx * (p[a].y - p[i].y) - (p[a].x - p[i].x) * dy) / l
                           : hypotf(p[i].x - p[a].x, p[i].y - p[a].y);

        if (d > far) {
            far = d;
            at = i;
        }
    }
    if (far <= eps) {
        line(p[a].x, p[a].y, p[b].x, p[b].y);
    } else {
        simplify(p, a, at, eps);
        simplify(p, at, b, eps);
    }
}

/* The borders between the regions as strokes: followed from junction to
   junction over the pixels' corners, through the middles of their edges, so a
   staircase becomes a slope */
static uint8_t edge[N + 2][N + 2][2];   /* from x, y: [0] to the right, [1] down */

static uint8_t *edge_at(int x, int y, int d)
{
    switch (d) {
        case 0:  return &edge[y][x][0];
        case 1:  return &edge[y][x][1];
        case 2:  return x > 0 ? &edge[y][x - 1][0] : NULL;
        default: return y > 0 ? &edge[y - 1][x][1] : NULL;
    }
}

static int edges(int x, int y, int all)
{
    int d, n = 0;

    for (d = 0; d < 4; d++) {
        const uint8_t *e = edge_at(x, y, d);

        n += e != NULL && (*e == 1 || (all && *e == 2));
    }
    return n;
}

static void follow(int x, int y, int d, float eps)
{
    static const int8_t sx[4] = { 1, 0, -1, 0 }, sy[4] = { 0, 1, 0, -1 };
    static point_t p[2 * (N + 1) * (N + 1) + 4];
    int x0 = x, y0 = y, n = 1;

    p[0].x = (float)x;
    p[0].y = (float)y;
    for (;;) {
        *edge_at(x, y, d) = 2;
        p[n].x = x + sx[d] / 2.0f;
        p[n++].y = y + sy[d] / 2.0f;
        x += sx[d];
        y += sy[d];
        if ((x == x0 && y == y0) || edges(x, y, 1) != 2 || edges(x, y, 0) != 1) {
            break;
        }
        for (d = 0; edge_at(x, y, d) == NULL || *edge_at(x, y, d) != 1; d++) {
        }
    }
    if (x == x0 && y == y0) {   /* closed: in two halves, split at the point furthest away */
        int i, far = 1;
        float fd = -1.0f;

        p[n] = p[1];
        for (i = 1; i < n; i++) {
            float l = hypotf(p[i].x - p[1].x, p[i].y - p[1].y);

            if (l > fd) {
                fd = l;
                far = i;
            }
        }
        simplify(p, 1, far, eps);
        simplify(p, far, n, eps);
    } else {
        p[n].x = (float)x;
        p[n].y = (float)y;
        simplify(p, 0, n, eps);
    }
}

static void trace(int8_t px[N][N], float eps)
{
    int x, y, d, loops;

    memset(edge, 0, sizeof edge);
    for (y = 0; y <= N; y++) {
        for (x = 0; x <= N; x++) {
            int p = x < N && y < N ? px[y][x] : -1;

            edge[y][x][0] = x < N && p != (y > 0 ? px[y - 1][x] : -1);
            edge[y][x][1] = y < N && p != (x > 0 ? px[y][x - 1] : -1);
        }
    }
    for (loops = 0; loops < 2; loops++) {
        for (y = 0; y <= N; y++) {
            for (x = 0; x <= N; x++) {
                for (d = 0; d < 4; d++) {
                    const uint8_t *e = edge_at(x, y, d);

                    if (e != NULL && *e == 1 && (loops || edges(x, y, 1) != 2)) {
                        follow(x, y, d, eps);
                    }
                }
            }
        }
    }
}

#include "scopegame-atlas.h"

/* A pointer can be reused with different pixels or a different VIC-II mode. */
static int draw_art(int ptr, int multi, uint32_t hash)
{
    unsigned i, j;
    for (i = 0; i < sizeof art_poses / sizeof art_poses[0]; i++) {
        if (art_poses[i].hash != hash || art_poses[i].ptr != ptr || art_poses[i].multi != multi) {
            continue;
        }
        for (j = art_poses[i].first; j < (unsigned)art_poses[i].first + art_poses[i].n; j++) {
            float a = art_strokes[j].a / 1024.0f, b = art_strokes[j].b / 1024.0f;
            float c = art_strokes[j].c / 1024.0f, d = art_strokes[j].d / 1024.0f;
            if (art_strokes[j].mask) {
                ellipse(a, b, c, d, art_strokes[j].mask);
            } else {
                line(a, b, c, d);
            }
        }
        return 1;
    }
    return 0;
}

static void enemy(const scopegame_state_t *st, int ptr, int multi, int colour)
{
    static uint32_t now;
    const uint8_t *d = st->mem + ptr * 64;
    uint32_t key = 2166136261u;
    struct kept_s *k = NULL, *old = kept;
    static int8_t px[N][N];     /* static, as the other pixel buffers: the clock's stack is 4 KB, its interrupts' included */
    int i;

    for (i = 0; i < 63; i++) {
        key = (key ^ d[i]) * 16777619u;
    }
    if (draw_art(ptr, multi, key)) {
        return;
    }
    key = (key ^ (uint32_t)(colour << 1 | multi)) * 16777619u;
    for (i = 0; i < KEPT && k == NULL; i++) {
        if (kept[i].used && kept[i].key == key) {
            k = &kept[i];
        } else if (kept[i].used < old->used) {
            old = &kept[i];
        }
    }
    if (k == NULL) {
        memset(px, -1, sizeof px);
        put_sprite(st, ptr, multi, colour, 0, px);
        despeckle(px, 8);
        keep = old;
        keep_n = 0;
        trace(px, 0.9f);
        keep = NULL;
        if (keep_n > KEPT_MAX) {                /* too many to keep */
            old->used = 0;
            trace(px, 0.9f);
            return;
        }
        k = old;
        k->key = key;
        k->n = (uint8_t)keep_n;
    }
    k->used = ++now;
    for (i = 0; i < k->n; i++) {
        line(k->v[i][0] * 0.5f, k->v[i][1] * 0.5f, k->v[i][2] * 0.5f, k->v[i][3] * 0.5f);
    }
}

/* ------------------------------------------------------------------------- */
/* The Great Giana Sisters: screen at $C800, characters and sprites from $C000,
   the level's fine scroll as the VIC-II has it below the clouds. Giana is sprites 0 - 2, each a pixel
   lower: 15 poses of three. */

#define GS_SCREEN   0x0800
#define GS_POSE     0x30
#define GS_POSE_END 0x5d
#define GS_MAGIC_END 0x66        /* from GS_POSE_END on: the cloud, three times three */

typedef struct box_s { int n, x0, x1, y0, y1; float x; } box_t;

/* The box and the centre of a colour */
static box_t find(int8_t px[N][N], int colour, int y0, int y1)
{
    box_t b = { 0, 99, -1, 99, -1, 0.0f };
    int x, y;

    for (y = y0; y < y1; y++) {
        for (x = 0; x < N; x++) {
            if (px[y][x] == colour) {
                b.n++;
                b.x += x + 0.5f;
                b.x0 = x < b.x0 ? x : b.x0;
                b.x1 = x + 1 > b.x1 ? x + 1 : b.x1;
                b.y0 = y < b.y0 ? y : b.y0;
                b.y1 = y + 1 > b.y1 ? y + 1 : b.y1;
            }
        }
    }
    b.x /= b.n ? b.n : 1;
    return b;
}

/* A shoe: a white piece at the bottom of the pose */
typedef struct foot_s { float x, a, b, ya, yb; } foot_t;

static int find_feet(int8_t px[N][N], foot_t *feet, int max)
{
    static const float ground = 22.4f, lift = 1.2f; /* a lifted foot counts more: at this size it would hardly show */
    static uint8_t seen[N][N], qx[N * 7], qy[N * 7];    /* static: see enemy() */
    int n = 0, x, y, i, j, u, v;

    memset(seen, 0, sizeof seen);
    for (y = 17; y < N; y++) {
        for (x = 0; x < N; x++) {
            int c = 1, x0 = x, x1 = x, low = y;
            float mx = 0.0f, my = 0.0f, vx = 0.0f, xy = 0.0f, t, a, b, l, top;
            foot_t f;

            if (px[y][x] != WHITE || seen[y][x]) {
                continue;
            }
            qx[0] = (uint8_t)x;
            qy[0] = (uint8_t)y;
            seen[y][x] = 1;
            for (i = 0; i < c; i++) {
                for (v = -1; v < 2; v++) {
                    for (u = -1; u < 2; u++) {
                        int X = qx[i] + u, Y = qy[i] + v;

                        if (X >= 0 && X < N && Y >= 17 && Y < N && px[Y][X] == WHITE && !seen[Y][X]) {
                            seen[Y][X] = 1;
                            qx[c] = (uint8_t)X;
                            qy[c++] = (uint8_t)Y;
                        }
                    }
                }
            }
            if (c < 2) {
                continue;
            }
            for (i = 0; i < c; i++) {
                mx += (float)qx[i] / c;
                my += (float)qy[i] / c;
                x0 = qx[i] < x0 ? qx[i] : x0;
                x1 = qx[i] > x1 ? qx[i] : x1;
                low = qy[i] > low ? qy[i] : low;
            }
            for (i = 0; i < c; i++) {
                vx += (qx[i] - mx) * (qx[i] - mx);
                xy += (qx[i] - mx) * (qy[i] - my);
            }
            t = vx > 0.0f ? xy / vx : 0.0f;     /* its tilt: the heel up behind, the toes up in front */
            t = t < -0.6f ? -0.6f : t > 0.6f ? 0.6f : t;
            a = x0 + 0.3f;
            b = x1 + 0.7f;
            if (low >= 22 && fabsf(t) < 0.3f) {
                t = 0.0f;                       /* it stands */
            }
            if (low < 22 && b - a < 3.6f) {     /* in the air, half hidden by the leg */
                a = mx + 0.5f - 1.8f;
                b = a + 3.6f;
            }
            l = low + 0.4f;
            top = ground - (ground - l + fabsf(t) * (b - a)) * lift;
            l = ground - (ground - l) * lift;
            f.x = mx + 0.5f;
            f.a = a;
            f.b = b;
            f.ya = t > 0.0f ? top : l;
            f.yb = t > 0.0f ? l : top;
            for (j = n < max ? n++ : max - 1; j > 0 && feet[j - 1].x > f.x; j--) {
                feet[j] = feet[j - 1];
            }
            feet[j] = f;
        }
    }
    return n;
}

static void arms(int8_t px[N][N], float c, float mid, float m)
{
    int d, x, y;

    for (d = -1; d < 2; d += 2) {               /* the skin that reaches furthest beside the body */
        int bx = 0, by = -1;

        for (y = 8; y < 18 && (m == 0.0f || d == m); y++) {
            for (x = 0; x < N; x++) {
                if (px[y][x] == SKIN && (x + 0.5f - c) * d > 8 && (by < 0 || (x - bx) * d > 0)) {
                    bx = x;
                    by = y;
                }
            }
        }
        if (by >= 0) {
            line(mid + 2.2f * d, 14.6f, bx + 0.5f, by + 0.5f);
        }
    }
}

/* After the first item the game swaps her sprites: wild hair in spikes, no
   bow, a shirt instead of the skirt. Here c is the head's middle, m forward */
static int maria;                /* it's her sister's turn: only the colours differ in the game, so here her hair does */
static float hair_out = 1.0f;    /* how far it stands out: it shoots out as she changes */

static void punk(int8_t px[N][N], float c, float m)
{
    static const float hair[][2] = {            /* from the forehead over the top and down the back */
        { 6.6f, 6.6f }, { 9.6f, 4.6f }, { 5.6f, 3.8f }, { 7.2f, 0.0f }, { 2.6f, 2.4f }, { 1.4f, -1.2f },
        { -1.8f, 2.0f }, { -5.0f, -0.8f }, { -5.4f, 3.2f }, { -10.2f, 2.2f }, { -8.0f, 6.0f }, { -12.2f, 7.2f },
        { -8.8f, 9.4f }, { -12.2f, 12.0f }, { -8.4f, 12.4f }, { -10.4f, 16.4f }, { -5.0f, 13.4f }
    };
    static const float mohawk[][2] = {          /* Maria's */
        { 5.8f, 5.4f }, { 8.6f, 0.2f }, { 3.6f, 3.9f }, { 4.2f, -4.4f }, { 0.2f, 3.4f }, { -2.2f, -5.6f },
        { -3.4f, 4.0f }, { -8.2f, -2.8f }, { -6.0f, 5.6f }, { -12.0f, 2.6f }, { -7.4f, 8.4f }
    };
    const float (*h)[2] = maria ? mohawk : hair;
    const int hn = (int)(maria ? sizeof mohawk / sizeof mohawk[0] : sizeof hair / sizeof hair[0]);
    const float waist = 17.6f;
    box_t top = find(px, RED, 14, 18);
    foot_t feet[3];
    float mid = top.n ? (top.x0 + top.x1) / 2.0f : c;
    int i, n;

    for (i = 1; i < hn; i++) {
        line(c + h[i - 1][0] * m * hair_out, 8.0f + (h[i - 1][1] - 8.0f) * hair_out,
             c + h[i][0] * m * hair_out, 8.0f + (h[i][1] - 8.0f) * hair_out);
    }
    ellipse(c, 8.6f, 7.4f, 5.2f, maria ? 0xff : m > 0.0f ? 0x30 : 0xc0);   /* the face, the fringe, the eye */
    PATH(c - 2.5f * m, 13.4f, c + 0.5f * m, 8, c + 6.6f * m, 6.6f);
    ellipse(c + 4 * m, 9.4f, 0.9f, 1.5f, 0xff);
    PATH(mid - 2.4f, 13.8f, mid - 3.6f, waist, mid + 3.6f, waist, mid + 2.4f, 13.8f);
    arms(px, c, mid, m);
    n = find_feet(px, feet, 3);
    for (i = 0; i < n; i++) {
        float hip = mid + (n > 1 && feet[1].x - feet[0].x > 3.0f ? (i ? 2.6f : -2.6f) : 0.0f);

        if (m > 0.0f) {
            PATH(hip, waist, feet[i].a, feet[i].ya, feet[i].b, feet[i].yb);
        } else {
            PATH(hip, waist, feet[i].b, feet[i].yb, feet[i].a, feet[i].ya);
        }
    }
}

/* At 25 pixels a faithful trace of her is a blob, so she is drawn as a cartoon
   whose parts follow the sprite: the head, the skirt (blue), the shoes (white)
   and a stretched arm are measured in the pose */
static void giana(const scopegame_state_t *st, int ptr)
{
    static int8_t px[N][N];     /* static: see enemy() */
    box_t hair, eye, skirt;
    foot_t feet[3];
    float c, m, b, mid, hem;
    int front, n, i, d;

    memset(px, -1, sizeof px);
    put_sprite(st, ptr + 2, 0, WHITE, 2, px);
    put_sprite(st, ptr + 1, 1, BLUE, 1, px);
    put_sprite(st, ptr, 1, YELLOW, 0, px);
    hair = find(px, YELLOW, 3, 8);
    eye = find(px, WHITE, 5, 13);
    skirt = find(px, BLUE, 13, 21);
    if (!hair.n || !eye.n || !skirt.n) {
        return;
    }
    c = (hair.x0 + hair.x1) / 2.0f;
    if (hair.x1 - hair.x0 > 17) {
        m = eye.x < c ? -1.0f : 1.0f;
        punk(px, eye.x - 4.0f * m, m);
        return;
    }
    front = eye.x1 - eye.x0 > 6;
    m = !front && eye.x < c ? -1.0f : 1.0f;     /* forward */

    ellipse(c, 8.6f, 7.4f, 5.2f, 0xff);
    b = front ? c : c - 1.5f * m;               /* the bow: two loops and a knot */
    if (!maria) {
        PATH(b - 1, 2.6f, b - 5.5f, 0.3f, b - 5.5f, 4.4f, b - 1, 2.6f);
        PATH(b + 1, 2.6f, b + 5.5f, 0.3f, b + 5.5f, 4.4f, b + 1, 2.6f);
        line(b - 1, 2.6f, b + 1, 2.6f);
    }
    for (d = -1; d < 2; d += 2) {               /* her hair, down to the shoulders */
        if (front || d == -m) {
            if (maria) {                        /* no bow, but pigtails that stand out */
                PATH(c + 6.4f * d, 6, c + 9.6f * d, 2.6f, c + 13.2f * d, 4.6f, c + 13.6f * d, 10.6f, c + 10.8f * d, 7.6f, c + 6.4f * d, 6);
            } else {
                PATH(c + 7.3f * d, 8, c + 8.8f * d, 14, c + 4.6f * d, 12.8f);
            }
        }
    }
    if (front) {
        ellipse(c - 3, 9, 1.2f, 1.8f, 0xff);
        ellipse(c + 3, 9, 1.2f, 1.8f, 0xff);
        PATH(c - 7, 7.4f, c, 5.8f, c + 7, 7.4f);
    } else {                                    /* the fringe, the eye */
        PATH(c - 2.5f * m, 13.4f, c + 0.5f * m, 8, c + 7 * m, 6.6f);
        ellipse(c + 4 * m, 9.4f, 0.9f, 1.5f, 0xff);
    }
    mid = (skirt.x0 + skirt.x1) / 2.0f;
    hem = skirt.y0 + 1.4f;                      /* a little short: room for the legs */
    PATH(mid - 2.6f, 13.8f, skirt.x0, hem, skirt.x1, hem, mid + 2.6f, 13.8f);
    arms(px, c, mid, front ? 0.0f : m);
    n = find_feet(px, feet, 3);
    for (i = 0; i < n; i++) {
        float hip = mid + (n > 1 && feet[1].x - feet[0].x > 3.0f ? (i ? 2.0f : -2.0f) : 0.0f);
        int back = front ? i == 0 : m < 0;      /* the heel is on the right */

        if (back) {
            PATH(hip, hem, feet[i].b, feet[i].yb, feet[i].a, feet[i].ya);
        } else {
            PATH(hip, hem, feet[i].a, feet[i].ya, feet[i].b, feet[i].yb);
        }
    }
}

/* She changes in a cloud: the game stands still for 29 frames, with one picture of it, and swaps her sprites after
   22. Here a star pops up around her, spins faster and faster with sparks around it, swells, and bursts as the
   sprites are swapped: there she is, her hair shoots out, and the star's points fly on while the game goes on */
#define BURST 20                /* frames the points fly */
static struct change_s {
    int age, burst;             /* frames of the star, of its points: 0: none */
    int pose;                   /* her last one before */
    uint8_t look;               /* a byte of her sprites: which of the two sets it is */
    float x, y, turn;
} change = { 0, 0, GS_POSE, 0, 0.0f, 0.0f, 0.0f };

static void turned_star(float outer, float inner, float turn)
{
    float x = 0.0f, y = 0.0f, u, v, a, l;
    int i;

    for (i = 0; i <= 16; i++) {
        a = i * PI / 8.0f + turn;
        l = i & 1 ? inner : outer;
        u = 12.0f + l * cosf(a);
        v = 12.0f + l * sinf(a);
        if (i) {
            line(x, y, u, v);
        }
        x = u;
        y = v;
    }
}

static void star_points(int age)        /* of the star that has burst */
{
    float t = (float)age / BURST, r = 11.0f + 24.0f * t * (2.0f - t), w = 3.2f * (1.0f - t), a, c, d;
    int i;

    if (age < 7) {
        ellipse(12, 12, 9.0f + 2.5f * age, 9.0f + 2.5f * age, 0xff);
    }
    for (i = 0; i < 8; i++) {
        a = i * PI / 4.0f + change.turn + 0.5f * t;
        c = cosf(a);
        d = sinf(a);
        PATH(12 + r * c - w * d, 12 + r * d + w * c, 12 + (r + 2 * w) * c, 12 + (r + 2 * w) * d,
             12 + r * c + w * d, 12 + r * d - w * c);
    }
}

static void magic(const scopegame_state_t *st)
{
    static const float out[8] = { 0.35f, 0.6f, 0.85f, 1.1f, 1.3f, 1.25f, 1.1f, 1.0f };
    const uint8_t look = st->mem[0x0c03];
    float size, beat;
    int i;

    if (!change.age) {
        change.look = look;
        change.burst = 0;
        change.turn = 0.0f;
    }
    change.age++;
    change.x = li.ox;
    change.y = li.oy;
    if (!change.burst && look != change.look) {
        change.burst = 1;
    }
    if (change.burst) {
        if (change.burst > 1) {         /* (the game takes more than a frame to swap them) */
            i = change.burst - 2;
            hair_out = out[i > 7 ? 7 : i];
            giana(st, change.pose);
            hair_out = 1.0f;
        }
        return;
    }
    i = change.age;
    change.turn += i < 24 ? 0.04f + 0.006f * i : 0.18f;
    beat = sinf(i * 0.9f);
    size = i < 6 ? 0.3f + 0.12f * i : i < 17 ? 1.0f : i < 24 ? 1.0f + 0.06f * (i - 16) : 1.42f;
    if (i < 5) {
        giana(st, change.pose);
    }
    turned_star((12.0f + beat) * size, (6.5f - beat) * size, change.turn);
    for (i = 0; i < 4 && change.age > 5; i++) {         /* sparks, the other way round */
        float a = i * PI / 2.0f - 0.8f * change.turn, r = 18.0f * (size > 1.0f ? size : 1.0f);
        float w = 1.0f + 1.6f * fabsf(sinf(change.age * 0.35f + i * 0.8f)), u = 12 + r * cosf(a), v = 12 + r * sinf(a);

        line(u - w, v, u + w, v);
        line(u, v - w, u, v + w);
    }
}

/* Each frame: the points fly on, also when the game does */
static void changed(int in_cloud, float scroll)
{
    if (!in_cloud) {
        if (change.age && !change.burst) {
            change.burst = 1;
        }
        change.age = 0;
        change.x -= scroll;
    }
    if (change.burst) {
        li.ox = change.x;
        li.oy = change.y;
        star_points(change.burst);
        change.burst = change.burst < BURST ? change.burst + 1 : 0;
    }
}

/* The jaws and fork of the tail share the vertical axis of the jump.
   $B5/$B6 snap on the way up; $B7/$B8 reflect the whole drawing on the dive. */
static void piranha(int ptr)
{
    const int open = ptr & 1, down = ptr >= 0xb7;
    float back[] = { 3,8, 0.7f,9, 4.2f,12.8f, 3.7f,14, 7.3f,13.8f, 10.4f,16.3f,
                     open ? 5.2f : 6.7f,20.6f, 12,18.3f, open ? 18.8f : 17.3f,20.6f,
                     13.6f,16.3f, 18.36f,12.95f };
    static const float bite[] = { 5.64f,3.76f, 7.8f,0.5f, 8.7f,3.5f, 10.8f,3.1f, 9.9f,5.1f,
                                  12,8.3f, 15,4.1f, 16.4f,0.5f, 18.36f,3.76f };
    static const float muzzle[] = { 5.64f,3.76f, 9,1.1f, 12,0.4f, 15.4f,1.2f, 18.36f,3.76f };
    static const float grin[] = { 12,0.4f, 11,2.9f, 13.2f,3.5f, 11.2f,5, 12,8.3f };
    static const float flipper[] = { 10.4f,9.6f, 6.6f,11, 9.1f,13.2f, 11,12.5f };
    const float *paths[] = { back, open ? bite : muzzle, flipper, grin };
    const int count[] = { sizeof back / sizeof *back, open ? sizeof bite / sizeof *bite : sizeof muzzle / sizeof *muzzle,
                          sizeof flipper / sizeof *flipper, sizeof grin / sizeof *grin };
    int j, i;
    for (j = 0; j < (open ? 3 : 4); j++) {
        for (i = 2; i < count[j]; i += 2) {
            const float *v = paths[j] + i - 2;
            line(v[0], down ? 21-v[1] : v[1], v[2], down ? 21-v[3] : v[3]);
        }
    }
    ellipse(12, down ? 13 : 8, 9, 6, down ? 0x90 : 0x09);
    ellipse(12, down ? 13 : 8, 9, 7, down ? 0x08 : 0x10);
    ellipse(16.5f, down ? 12.9f : 8.1f, 2.1f, 2, 0xff);
    line(16.4f, down ? 14 : 7, 16.4f, down ? 13 : 8);
}

/* The screen's characters */
static const uint8_t *gs_screen, *gs_glyphs;
static float scrolled;          /* the level has gone this far to the left in the last frame */
static int gs_top;              /* the first row of the level: above it is text */

static int g(int x, int y) { return x < 0 || x >= 40 || y < gs_top || y >= 25 ? 0 : gs_screen[y * 40 + x]; }
static int is_ground(int c) { return (c >= 0x3a && c <= 0x42) || (c >= 0x79 && c <= 0x7e); }
static int is_pipe(int c)   { return c >= 0x5d && c <= 0x6b; }
static int is_rim(int c)    { return c == 0x5d || c == 0x62 || c == 0x67; }     /* a pipe's left side */
static int is_bridge(int c) { return c == 0x52 || c == 0x53; }
static int is_block(int c)  { return (c >= 0x43 && c <= 0x51) || c == 0xea || c == 0xeb || c == 0xf2; }
static int is_broken(int c) { return (c >= 0x1c && c <= 0x2f) || (c >= 0x86 && c <= 0x8e); }
static int is_column(int c) { return (c >= 0x57 && c <= 0x5a) || (c >= 0x76 && c <= 0x78) || c == 0xa0 || c == 0xc7 || (c >= 0xe7 && c <= 0xe9); }
static int is_spark(int c)  { return c >= 0xf3 && c <= 0xf9; }
static int is_water(int c)  { return (c >= 0xd0 && c <= 0xd3) || c == 0x8f; }   /* foam, the deep; at the bottom of a pit */
static int is_deadly(int c) { return (c >= 0x72 && c <= 0x75) || (c >= 0xa1 && c <= 0xa5) || (c >= 0xec && c <= 0xf1); }  /* pins, cones, fire */
/* (empty, bushes, clouds: not drawn; crystals A6 - A9, mushrooms B4 - BD) */
static int has_rule(int c)
{
    return !c || is_ground(c) || is_pipe(c) || is_bridge(c) || is_block(c) || is_spark(c) || is_broken(c) || is_water(c) || is_deadly(c)
           || (gs_top > 2 && is_column(c)) || (c >= 0xa6 && c <= 0xcf) || (c >= 0xda && c <= 0xe3);
}

static uint8_t drawn[26][41];   /* the characters of the blocks found */

/* Blocks are two characters high: bricks, which punk Giana breaks, gold ones, and smooth stones, which a gold
   one is when it's empty. A brick that hides something looks like any other, in the game and here. Returns how
   many characters wide, 0: none starts here */
enum { BRICK, GOLD, STONE };

static int brick_row(int x, int y, int top)
{
    int d = g(x + 1, y);

    return g(x, y) == 0x43 && (x > 38 || d == 0x44 || (top && (d == 0xea || d == 0xeb))) && (x > 37 || g(x + 2, y) == 0x45);
}

static int block(int x, int y, int *kind)
{
    int c = g(x, y), d = g(x + 1, y);

    if (x > 39 || drawn[y][x] || gs_top > 2) {          /* (the title's are letters()') */
        return 0;
    }
    *kind = c == 0x43 ? BRICK : c == 0x46 ? GOLD : STONE;
    return c == 0x43 ? (brick_row(x, y, 1) && brick_row(x, y + 1, 0) ? 3 : 0) : c == 0x46 ? (g(x, y + 1) == 0x49 ? 3 : 0)
           : c == 0x4c && d == 0x4d ? 3 : c == 0x4c && (d == 0x4e || x == 39) ? 2 : 0;
}

static void diamond(float x, float y, float rx, float ry)
{
    PATH(x, y - ry, x + rx, y, x, y + ry, x - rx, y, x, y - ry);
}

/* A brick that breaks. The game shows a picture for 4 frames each: cracks ($1C), a lump ($22), a boulder ($28).
   That one falls, a row every 4 frames, and stays where it lands; or it turns to dust ($86, $89, $8C). Here it
   moves in every frame, and the dust flies twice as long as the game's: so what broke is kept from one picture to
   the next */
#define BROKEN 12
#define STEP   4
#define DUST   (3 * STEP)       /* the age at which it bursts */
#define GONE   (DUST + 24)
typedef struct broken_s { float x, y; uint8_t age; } broken_t;  /* where it's drawn; frames since the first crack */
static broken_t broken[2][BROKEN];
static int broken_n[2], broken_now;
static float scroll_was;
static int level_at;                    /* the level has gone this far to the left altogether */

static void rubble(float x, float y, int age)      /* x, y: its middle */
{
    static const int8_t shard[10][3] = {        /* where to, in 1/8 of the way; its tilt in 1/8 of a half turn */
        { -8, -3, 1 }, { -5, -7, 3 }, { -1, -8, 6 }, { 4, -7, 2 }, { 8, -4, 5 },
        { 7, 2, 0 }, { 3, 5, 7 }, { -2, 4, 4 }, { -6, 3, 2 }, { 1, -2, 1 }
    };
    float t = (float)age / STEP, u, v, a, l;
    int i, j;

    if (t < 1.0f) {                             /* four pieces come apart */
        for (j = -1; j < 2; j += 2) {
            for (i = -1; i < 2; i += 2) {
                u = x + i * (6.5f + 2.0f * t);
                v = y + j * (4.5f + 1.5f * t);
                a = i * j * t;                  /* each turns a little */
                PATH(u - 5, v - 3 - a, u + 5, v - 3 + a, u + 5 - a, v + 3 + a, u - 5 - a, v + 3 - a, u - 5, v - 3 - a);
            }
        }
    } else if (t < 3.0f) {                      /* a lump with cracks, then a boulder */
        ellipse(x, y, 11, 7.5f, 0xff);
        if (t < 2.0f) {
            PATH(x - 8, y - 4, x - 3, y - 1, x - 4, y + 3, x + 1, y + 7);
            PATH(x + 2, y - 7, x + 1, y - 2, x + 6, y + 1, x + 10, y);
        } else {
            PATH(x - 5, y - 1.5f, x - 1, y - 4, x + 3, y - 4);
            PATH(x + 2, y + 4, x + 5, y + 3, x + 7, y);
        }
    } else {                                    /* dust */
        t = (float)(age - DUST) / (GONE - DUST);
        l = 3.2f * (1.0f - t) + 0.5f;
        for (i = 0; i < 10; i++) {
            u = x + shard[i][0] * (0.8f + 1.2f * t);
            v = y + shard[i][1] * (0.6f + 1.0f * t) + 8.0f * t * t;
            a = (shard[i][2] / 8.0f + (i & 1 ? t : -t)) * PI;
            line(u - l * cosf(a), v - l * sinf(a), u + l * cosf(a), v + l * sinf(a));
        }
    }
}

static void broken_add(broken_t b)
{
    if (broken_n[broken_now] < BROKEN) {
        broken[broken_now][broken_n[broken_now]++] = b;
    }
    rubble(b.x - li.ox + 12, b.y + 8, b.age);
}

static void breaking(int x, int y, int phase)
{
    broken_t *old = broken[!broken_now], b = { x * 8.0f + li.ox, y * 8.0f, (uint8_t)(phase * STEP) };
    int i, best = -1;

    for (i = 0; i < broken_n[!broken_now]; i++) {       /* the same one before: it falls, and may roll aside */
        int was = old[i].age >= DUST ? 3 : old[i].age / STEP;

        if (fabsf(old[i].x - b.x) < 12.0f && old[i].y <= b.y && b.y - old[i].y < 17.0f
            && old[i].age < GONE && (phase < 3 ? was == phase || was + 1 == phase : was > 1)
            && (best < 0 || fabsf(old[i].x - b.x) < fabsf(old[best].x - b.x))) {
            best = i;
        }
    }
    if (best >= 0) {
        int age = old[best].age + 1, last = phase < 3 ? phase * STEP + STEP - 1 : GONE - 1;

        b.age = (uint8_t)(age < b.age && phase < 3 ? b.age : age > last ? last : age < DUST && phase > 2 ? DUST : age);
        b.y = old[best].y + 2.0f < b.y ? old[best].y + 2.0f : b.y;
        old[best].age = GONE;                           /* (taken) */
    }
    broken_add(b);
}

static void broken_frame(void)
{
    broken_t *old;
    int x, y, i;

    broken_now = !broken_now;
    broken_n[broken_now] = 0;
    old = broken[!broken_now];
    for (i = 0; i < broken_n[!broken_now]; i++) {       /* with the level */
        old[i].x -= scrolled;
    }
    for (y = 2; y < 24; y++) {
        for (x = 0; x < 40; x++) {
            int c = g(x, y), phase = c == 0x1c ? 0 : c == 0x22 ? 1 : c == 0x28 ? 2 : c == 0x86 ? 3 : c == 0x89 ? 4 : c == 0x8c ? 5 : -1;

            if (phase >= 0 && !drawn[y][x]) {
                drawn[y][x] = drawn[y + 1][x] = 1;      /* (the dust has the same characters in both rows) */
                breaking(x, y, phase);
            }
        }
    }
    for (i = 0; i < broken_n[!broken_now]; i++) {       /* dust the game has cleared away */
        if (old[i].age >= DUST && ++old[i].age < GONE) {
            broken_add(old[i]);
        }
    }
}

/* Anything without a rule of its own (other stages), blocks and pipes laid otherwise too */
static int is_other(int x, int y)
{
    int c = g(x, y);

    return !has_rule(c) || ((is_block(c) || is_pipe(c)) && !drawn[y][x] && gs_top == 2);
}

/* Water: waves that roll slowly to the left, and broken ones below. Their place is the level's, so they
   scroll with it */
#define WAVE 24
static void water(void)
{
    static float at;            /* the level's and the waves' way so far */
    int x, y, i, e;

    at += scrolled + 0.25f;
    at = at >= WAVE ? at - WAVE : at;
    for (y = 2; y < 25; y++) {
        for (x = 0; x < 40; x++) {
            float u = 0.0f, v = 0.0f, a;
            int deep = g(x, y) == 0xd3;

            if (!is_water(g(x, y)) || (deep && gs_top > 2)) {   /* (the title's are too small for two waves) */
                continue;
            }
            for (e = x; is_water(g(e + 1, y)); e++) {
            }
            for (i = x * 8; i <= e * 8 + 8; i += 4) {
                float w = y * 8 + 5.0f;

                a = ((float)i + li.ox + at) * 2.0f * PI / WAVE;
                w -= (deep ? 1.2f : 2.2f) * sinf(a);
                if (i > x * 8 && (!deep || cosf(a) > 0.1f)) {
                    line(u, v, (float)i, w);
                }
                u = (float)i;
                v = w;
            }
            x = e;
        }
    }
}

/* How high a character is filled, in the columns of mask */
static int filled(int c, int mask)
{
    int i;

    for (i = 0; i < 8 && !(gs_glyphs[c * 8 + i] & mask); i++) {
    }
    return 8 - i;
}

/* What kills, besides water. The game changes the characters of the pins, which rise and sink, and of the
   fire: what counts is how high they are now */
static void deadly(void)
{
    static const uint8_t pin[5][3] = {          /* character, columns, middle */
        { 0x72, 0xff, 7 }, { 0x73, 0xe0, 19 }, { 0x73, 0x03, 31 }, { 0x74, 0x0e, 43 }, { 0x75, 0xff, 56 }
    };
    int x, y, i, j;

    for (y = 2; y < 24; y++) {
        for (x = 0; x < 40; x++) {
            int c = g(x, y), X = x * 8, Y = y * 8;

            if (c == 0x72) {
                for (i = 0; i < 5; i++) {
                    int h = filled(pin[i][0], pin[i][1]);
                    float m = X + pin[i][2] * 0.5f;

                    if (h) {
                        PATH(m - 2.2f, Y + 8, m, Y + 8 - h, m + 2.2f, Y + 8);
                    }
                }
            } else if (c == 0xec) {             /* three tongues, as high as the game's, curved to their tips */
                float px = X + 1.5f, py = Y + 11.0f;

                for (i = 0; i < 3; i++) {
                    int top = 0, at = 11 * i + 5;
                    float tx, ty, qx = X + 11.0f * i + 10.5f, qy = Y + (i < 2 ? 11.5f : 11.0f);

                    for (j = 11 * i; j < 11 * i + 10; j++) {
                        int h = filled(j < 8 ? 0xec : j < 24 ? 0xed : 0xee, 0x80 >> (j & 7));

                        if (h > top) {
                            top = h;
                            at = j;
                        }
                    }
                    tx = X + at + 0.5f;
                    ty = Y + 6.0f - top;
                    PATH(px, py, px + (tx - px) * 0.3f, py + (ty - py) * 0.6f, tx, ty,
                         qx + (tx - qx) * 0.3f, qy + (ty - qy) * 0.5f, qx, qy);
                    px = qx;
                    py = qy;
                }
                PATH(px, py, X + 27, Y + 16, X + 5, Y + 16, X + 1.5f, Y + 11);
            } else if (c == 0xa2 && g(x + 1, y) == 0xa3) {      /* a cone: its top; three characters high */
                PATH(X + 8, Y, X + 20, Y + 24, X - 4, Y + 24, X + 8, Y);
            }
        }
    }
}

/* What the game moves by changing the characters, in steps. Here it glides from one to the next.
   The star in a gold block opens and closes: the rows its middle is high. A dark ring grows in the crystals,
   from the middle to the edge, where it's gone for a moment: the first gap in their middle row */
static float star_high = 3.0f, glint, spin;

static float glide(float from, float to, float most)
{
    return to - from > most ? from + most : to - from < -most ? from - most : to;
}

static void twinkle(void)
{
    int i, n = 0;
    float to;

    for (i = 2; i < 8; i++) {           /* ($47, below the block's rim: yellow in the middle) */
        n += (gs_glyphs[0x47 * 8 + i] & 0x3c) == 0x3c;
    }
    star_high = glide(star_high, 0.8f + 1.3f * (n > 0 ? n - 1 : 0), 0.15f);

    for (i = 0; i < 8 && (gs_glyphs[0xa6 * 8 + 7] >> (7 - i) & 1); i++) {
    }
    to = i < 8 ? 8.0f - i : 9.0f;       /* (the crystal's middle is at its right edge) */
    glint = glint > to + 2.5f ? 0.0f : glint < to ? glide(glint, to > 8.0f ? 8.0f : to, 0.11f) : glint;
    spin += 0.2f;
    spin = spin > PI ? spin - PI : spin;
}

/* A gold block that was hit flashes while its crystal flies up and down, until it is a smooth one */
static int hit(int x, int y)
{
    int i;

    for (i = 1; i < 5; i++) {
        if (g(x + 1, y - i) == 0xf7) {
            return 1;
        }
    }
    return 0;
}

static void star(float x, float y, float w, float h)
{
    ellipse(x - w, y - h, w, h, 0x30);
    ellipse(x + w, y - h, w, h, 0xc0);
    ellipse(x + w, y + h, w, h, 0x03);
    ellipse(x - w, y + h, w, h, 0x0c);
}

/* A thin pipe, three characters wide, or one of its joints */
static int is_thin(int x, int y)
{
    return g(x, y) == 0x5d && g(x + 1, y) == 0x5f && g(x + 2, y) == 0x61 && g(x, y + 1) == 0x62 && g(x + 1, y + 1) == 0x64;
}

static void playfield(void)
{
    int x, y, e, w, i, kind, next;

    memset(drawn, 0, sizeof drawn);
    scrolled = (float)((int)(scroll_was - li.ox) & 7);  /* it only goes to the left, less than a character */
    scroll_was = li.ox;
    level_at = (level_at + (int)scrolled) & 0xffff;
    water();
    deadly();
    twinkle();

    /* Ground: its surface as one stroke from gap to gap, the edges of a gap down to the bottom */
    for (y = 2; y < 25; y++) {
        for (x = 0; x < 40; x++) {
            if (!is_ground(g(x, y)) || is_ground(g(x, y - 1))
                || (is_ground(g(x - 1, y)) && !is_ground(g(x - 1, y - 1)))) {
                continue;
            }
            for (e = x; is_ground(g(e + 1, y)) && !is_ground(g(e + 1, y - 1)); e++) {
            }
            line(x * 8, y * 8, e * 8 + 8, y * 8);
            if (x > 0 && !g(x - 1, y)) {
                PATH(x * 8, y * 8, x * 8 + 2, y * 8 + 8, x * 8 + 5, 200);
            }
            if (e < 39 && !g(e + 1, y)) {
                PATH(e * 8 + 8, y * 8, e * 8 + 6, y * 8 + 8, e * 8 + 3, 200);
            }
            x = e;
        }
    }
    /* Blocks: a row of them is two long strokes and the walls between; where
       blocks stand on blocks, one stroke. Bricks: two courses, the joints of the lower one half a brick further */
    for (y = 2; y < 24; y++) {
        for (x = 0; x < 40; x++) {
            int from = -1, wall = -1;

            if (!block(x, y, &kind)) {
                continue;
            }
            line(x * 8, y * 8, x * 8, y * 8 + 16);
            for (e = x; (w = block(e, y, &kind)) != 0; e += w) {
                int k, stands = block(e, y + 2, &k) || is_ground(g(e, y + 2)), right = (e + w) * 8;

                if (stands && from >= 0) {
                    line(from * 8, y * 8 + 16, e * 8, y * 8 + 16);
                }
                from = stands ? -1 : from < 0 ? e : from;
                for (i = e; i < e + w && i < 40; i++) {
                    drawn[y][i] = drawn[y + 1][i] = 1;
                }
                next = block(e + w, y, &k) ? k : -1;
                if (e + w < 40) {
                    line(right, y * 8, right, y * 8 + (kind == BRICK && next == BRICK ? 8 : 16));
                }
                if (kind == BRICK) {
                    wall = wall < 0 ? e : wall;
                    line(e * 8 + 12, y * 8 + 8, e * 8 + 12, y * 8 + 16);
                    if (next != BRICK) {
                        line(wall * 8, y * 8 + 8, right, y * 8 + 8);
                        wall = -1;
                    }
                } else if (kind == GOLD) {
                    if (hit(e, y)) {            /* twice as bright, and a frame that shines inside */
                        PATH(e * 8, y * 8, right, y * 8, right, y * 8 + 16, e * 8, y * 8 + 16, e * 8, y * 8);
                        PATH(e * 8 + 2, y * 8 + 2, right - 2, y * 8 + 2, right - 2, y * 8 + 14, e * 8 + 2, y * 8 + 14, e * 8 + 2, y * 8 + 2);
                        star(e * 8 + 12, y * 8 + 8, 8.5f, 5.5f);
                    } else {
                        star(e * 8 + 12, y * 8 + 8, 7.5f, star_high);
                    }
                }
            }
            if (from >= 0) {
                line(from * 8, y * 8 + 16, e * 8, y * 8 + 16);
            }
            line(x * 8, y * 8, e * 8, y * 8);
            x = e - 1;
        }
    }
    broken_frame();
    /* A bridge: its deck, and the rope under it */
    for (y = 2; y < 25; y++) {
        for (x = 0; x < 40; x++) {
            if (is_bridge(g(x, y))) {
                for (e = x; is_bridge(g(e + 1, y)); e++) {
                }
                line(x * 8, y * 8, e * 8 + 8, y * 8);
                line(x * 8, y * 8 + 5, e * 8 + 8, y * 8 + 5);
                x = e;
            }
        }
    }
    for (y = 2; y < 25; y++) {
        for (x = 0; x < 40; x++) {
            int c = g(x, y), X = x * 8, Y = y * 8;

            if (c == 0x2e || c == 0x2f) {                       /* a piece of a bridge gives way */
                Y += c == 0x2e ? 2 : 4;
                PATH(X, Y, X + 3, Y + 3);
                PATH(X + 4, Y + 4, X + 8, Y + 1);
            } else if (c == 0xa6) {
                diamond(X + 8, Y + 8, 8, 8);
                if (glint > 0.8f) {
                    diamond(X + 8, Y + 8, glint, glint);
                }
            } else if (c == 0xf7) {                             /* a crystal out of a block ($F8: a block nobody sees) */
                diamond(X + 4, Y + 4, 0.6f + 3.4f * fabsf(cosf(spin)), 4);   /* it turns */
            }
        }
    }
    /* Pipes: 6 characters wide, the outline and a ring under the rim. Their characters also make towers and
       barrels to stand on, shifted and with a cap above the first rim: those get their outline below, and rings() */
    for (x = 0; x < 40; x++) {
        for (y = 2; y < 25; y++) {
            int thin = gs_top == 2 && is_thin(x, y);
            float l = x * 8.0f, r = l + (thin ? 23.0f : 46.0f), t = y * 8.0f;

            if (g(x, y) != 0x5d || drawn[y][x] || is_pipe(g(x, y - 1))
                || (!thin && gs_top == 2 && x < 39 && y < 24 && (g(x, y + 1) != 0x62 || g(x + 1, y + 1) != 0x63))) {
                continue;
            }
            for (e = y; is_pipe(g(x, e)); e++) {
                for (i = x; i < x + (thin ? 3 : 6) && i < 40; i++) {
                    drawn[e][i] = 1;
                }
            }
            line(l, t, r, t);
            line(l, t, l, t + 8);
            line(r, t, r, t + 8);
            line(l, t + 8, r, t + 8);
            line(l + 4, t + 8, l + 4, e * 8);
            line(r - 4, t + 8, r - 4, e * 8);
        }
    }
    /* Anything else: the outline of what isn't empty, in strokes as long as they go */
    for (y = 3; y < 25; y++) {
        for (x = 0; x < 40; x++) {
            for (e = x; e < 40 && is_other(e, y) != is_other(e, y - 1); e++) {
            }
            if (e > x) {
                line(x * 8, y * 8, e * 8, y * 8);
                x = e;
            }
        }
    }
    for (x = 0; x < 40; x++) {                  /* (at the screen's edge only where a pipe begins) */
        for (y = 2; y < 25; y++) {
            for (e = y; e < 25 && is_other(x, e) != (x > 0 ? is_other(x - 1, e) : !is_rim(g(0, e)) && is_other(0, e)); e++) {
            }
            if (e > y) {
                line(x * 8, y * 8, x * 8, e * 8);
                y = e;
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* The background, dim: what Giana walks in front of, and the stones of big walls. At least one orbit has to be
   spent on a stroke, which makes a short one bright; so a short one is the quick middle of a longer orbit */

static void dim_line(float x, float y, float w, float h)        /* to the right or down */
{
    if (w > 14.0f || h > 14.0f) {
        line(x, y, x + w, y + h);
    } else if (w > 0.0f) {
        ellipse(x + w / 2, y, w * 0.707f, 0.01f, 0x06);
    } else {
        ellipse(x, y + h / 2, 0.01f, h * 0.707f, 0x81);
    }
}

#define SKY_DOWN 22             /* where the clouds are in the game would be over the round screen's edge */

static void clouds(void)
{
    int x, y, e;

    for (y = 2; y < 5; y++) {
        for (x = 0; x < 40; x++) {
            if (gs_screen[y * 40 + x] == 0xda) {
                float X = x * 8.0f, Y = y * 8.0f + SKY_DOWN, s;

                for (e = x + 1; e < 40 && gs_screen[y * 40 + e] != 0xde; e++) {
                }
                s = (e + 1 - x) / 4.0f;
                ellipse(X + 7 * s, Y + 10, 6.5f * s, 5, 0xc3);          /* three puffs and a flat belly */
                ellipse(X + 15 * s, Y + 7, 7.5f * s, 6.5f, 0x07);
                ellipse(X + 24 * s, Y + 9, 7 * s, 5.5f, 0x3e);
                ellipse(X + 15 * s, Y + 12, 10 * s, 3, 0x60);
            }
        }
    }
}

static void plants(void)
{
    int x, y, w, h, n;

    for (y = gs_top > 2 ? gs_top : 10; y < 24; y++) {
        for (x = 0; x < 40; x++) {
            int c = g(x, y), d = g(x + 1, y);
            float X = x * 8.0f, Y = y * 8.0f;

            if (c == 0xca) {                                    /* a bush like a hill, small or big */
                int big = g(x, y + 1) == 0xab;
                float m = X + 8, b = Y + (big ? 24 : 16), s = big ? 1.6f : 1.0f;

                ellipse(m, b, 14 * s, 14.5f * s, 0x0f);
                ellipse(m - 14 * s, b, 9 * s, 7 * s, 0x03);
                ellipse(m + 14 * s, b, 9 * s, 7 * s, 0x0c);
            } else if (c == 0xaa && d == 0xae) {                /* a round one on its stem */
                for (w = 2; w < 8 && g(x + w, y) == 0xae; w++) {
                }
                w = (w + 1) * 8;
                ellipse(X + w * 0.5f, Y + 10.5f, w * 0.5f - 1, 10, 0x9f);
                dim_line(X + w * 0.5f, Y + 14, 0, 10);
            } else if (c == 0xbe && d == 0xbf) {                /* a tree */
                h = g(x, y + 1) == 0xc1 ? 24 : 16;
                for (n = 0; g(x + 1, y + h / 8 + n) == 0xc6; n++) {
                }
                ellipse(X + 12, Y + h * 0.5f, 11.5f, h * 0.5f, 0xff);
                dim_line(X + 9, Y + h, 0, n * 8);
                dim_line(X + 15, Y + h, 0, n * 8);
            } else if (c == 0xb4) {                             /* a mushroom */
                ellipse(X + 16, Y + 8, 16, 7.5f, 0x0f);
                dim_line(X, Y + 8, 32, 0);
                dim_line(X + 11.5f, Y + 8, 0, 16);
                dim_line(X + 20.5f, Y + 8, 0, 16);
            }
        }
    }
}

/* The joints of thin pipes; towers and barrels of the pipes' characters: the rims of their rings, and the edges
   of a ring in front of a wider one */
static int is_right(int x, int y) { int c = g(x, y); return c == 0x61 || c == 0x66 || c == 0x6b; }

static void rings(void)
{
    int x, y, e;

    for (y = 2; y < 25; y++) {
        for (x = 0; x < 40; x++) {
            int c = g(x, y), d = g(x + 1, y);

            if (is_thin(x, y) && is_pipe(g(x, y - 1))) {        /* a thin pipe's joint: a collar */
                dim_line(x * 8 + 2, y * 8, 19, 0);
                dim_line(x * 8 + 2, y * 8 + 6, 19, 0);
                dim_line(x * 8 + 2, y * 8, 0, 6);
                dim_line(x * 8 + 21, y * 8, 0, 6);
            }
            if (!is_pipe(c) || drawn[y][x]) {
                continue;
            }
            if (c == 0x5d && is_pipe(g(x, y - 1))) {
                if (is_rim(d)) {                        /* behind the one in front */
                    dim_line(x * 8, y * 8, 8, 0);
                    dim_line(x * 8 + 40, y * 8, 8, 0);
                } else {
                    for (e = x + 1; e < 39 && is_pipe(g(e, y)) && g(e, y) != 0x61; e++) {
                    }
                    dim_line(x * 8, y * 8, (e + 1 - x) * 8, 0);
                }
            }
            if (is_rim(c) && is_right(x - 1, y) && !(is_rim(g(x, y - 1)) && is_right(x - 1, y - 1))) {  /* side by side */
                for (e = y + 1; e < 25 && is_rim(g(x, e)) && is_right(x - 1, e); e++) {
                }
                line(x * 8, y * 8, x * 8, e * 8);
            }
            if (is_rim(c) && is_rim(d) && !(is_rim(g(x, y - 1)) && is_rim(g(x + 1, y - 1)))) {
                for (e = y + 1; e < 25 && is_rim(g(x, e)) && is_rim(g(x + 1, e)); e++) {
                }
                dim_line(x * 8 + 8, y * 8, 0, (e - y) * 8);
                dim_line(x * 8 + 40, y * 8, 0, (e - y) * 8);
            }
        }
    }
}

/* The walls and ceilings that are an outline: some of their stones */
static void stones(void)
{
    int x, y;

    for (y = 5; y < 25; y++) {
        for (x = 0; x < 39; x++) {
            int c = g(x, y), at = (x * 8 + (int)li.ox + level_at) >> 3;

            if ((c == 0x83 && g(x + 1, y) == 0x84) || (c == 0x9b && g(x + 1, y) == 0x9c)) {
                uint32_t r = ((uint32_t)at * 73856093u ^ (uint32_t)y * 19349663u) * 2654435761u;

                if (r >> 29 < 2) {
                    dim_line(x * 8, y * 8, 16, 0);
                    dim_line(x * 8, y * 8 + 8, 16, 0);
                    dim_line(x * 8, y * 8, 0, 8);
                    dim_line(x * 8 + 16, y * 8, 0, 8);
                }
            }
        }
    }
}

/* The title: THE GREAT GIANA SISTERS, letters as high as houses, rolls by over a landscape, all of it made of the
   stages' characters. Only the columns that are its I's are its own */

static int in_letter(int x, int y) { return x >= 0 && x < 40 && is_block(g(x, y)) && !drawn[y][x]; }

/* A letter: its outline bright, the joints of its stones and bricks dim, or its holes would look like stones */
static void letters(void)
{
    int x, y, e;

    li.part = SCOPEGAME_FIELD;
    for (y = gs_top; y < 19; y++) {
        for (x = 0; x < 40; x++) {
            for (e = x; e < 40 && in_letter(e, y) != in_letter(e, y - 1); e++) {
            }
            if (e > x) {
                line(x * 8, y * 8, e * 8, y * 8);
                x = e;
            }
        }
    }
    for (x = 1; x < 40; x++) {
        for (y = gs_top; y < 19; y++) {
            for (e = y; e < 19 && in_letter(x, e) != in_letter(x - 1, e); e++) {
            }
            if (e > y) {
                line(x * 8, y * 8, x * 8, e * 8);
                y = e;
            }
        }
    }
    li.part = SCOPEGAME_BACK;
    for (y = gs_top; y < 19; y++) {
        for (x = 0; x < 40; x++) {
            int c = g(x, y);

#define JOINT(x) (in_letter(x, y) && in_letter(x, y - 1) && (g(x, y) < 0x4f || g(x, y) > 0x51))
            for (e = x; e < 40 && JOINT(e); e++) {              /* under the row above */
            }
            if (e > x && !JOINT(x - 1)) {
                dim_line(x * 8, y * 8, (e - x) * 8, 0);
            }
            if (!in_letter(x, y)) {
                continue;
            }
            if (c == 0x4c && in_letter(x - 1, y)) {
                dim_line(x * 8, y * 8, 0, 16);
            } else if (c == 0x43 && (g(x + 1, y) == 0xeb || g(x + 1, y + 1) == 0x44) && in_letter(x - 1, y) && (y & 1)) {
                dim_line(x * 8, y * 8, 0, 8);
            } else if (c == 0x43 && !(y & 1)) {
                dim_line(x * 8 + 12, y * 8, 0, 8);
            }
        }
    }
}

static void columns(void)
{
    int x, y, e, i;

    for (y = gs_top; y < 19; y++) {
        for (x = -2; x < 40; x++) {
            if (g(x, y) == 0x58 || (x < 0 && g(x + 2, y) == 0x59) || (x == -1 && g(0, y) == 0x5a)) {
                float X = x * 8.0f, Y = y * 8.0f;

                for (i = x < 0 ? 0 : x; i < x + 3 && i < 40; i++) {
                    drawn[y + 1][i] = 1;                        /* (its capital is a brick) */
                }
                i = x < 0 ? 0 : x;
                for (e = y + 2; e < 25 && is_column(g(i, e)); e++) {
                }
                li.part = SCOPEGAME_FIELD;
                ellipse(X + 12, Y - 4, 4, 4, 0xff);             /* a ball on top, the capital, the shaft */
                PATH(X, Y + 8, X + 4, Y, X + 20, Y, X + 24, Y + 8, X, Y + 8);
                PATH(X + 2, Y + 8, X + 2, e * 8, X + 22, e * 8, X + 22, Y + 8);
                li.part = SCOPEGAME_BACK;                       /* it's twisted */
                for (i = y * 8 + 20; i + 4 < e * 8; i += 12) {
                    line(X + 2, i, X + 22, i - 8);
                }
            }
        }
    }
}

static const uint8_t press[] = { 0x10, 0x12, 0x05, 0x13, 0x13 };    /* "PRESS 1 FOR ONE ..." */

static void title(void)
{
    gs_top = 5;
    li.cx = 160.0f;
    li.cy = TITLE_CY;
    li.scale = TITLE_SCALE;
    li.part = SCOPEGAME_FIELD;
    playfield();
    memset(drawn, 0, sizeof drawn);
    columns();
    letters();
    plants();                   /* (dim, as the joints) */
}

static int digits(const uint8_t *s) { return s[0] >= '0' && s[0] <= '9' && s[1] >= '0' && s[1] <= '9'; }

static int giana_sisters(const scopegame_state_t *st)
{
    static float hero_x = 150.0f;
    const uint8_t *row = st->mem + GS_SCREEN + 40, *ptr = st->mem + GS_SCREEN + 0x3f8;
    uint32_t hash = 2166136261u;
    int i, x, y, at_title = !memcmp(st->mem + GS_SCREEN + 2, press, sizeof press);

    /* The game: its screen, the one pose of Giana's that is never swapped. A stage: the numbers in the status line */
    if (st->bank != 0 || (st->vic[0x18] & 0xf0) != 0x20
        || (!at_title && (!digits(row + 21) || !digits(row + 29) || !digits(row + 35)))) {
        return 0;
    }
    for (i = (GS_POSE_END - 3) * 64; i < GS_POSE_END * 64; i++) {
        if (i % 64 != 63) {
            hash = (hash ^ st->mem[i]) * 16777619u;
        }
    }
    if (hash != 0x42544572u) {
        return 0;
    }

    gs_screen = st->mem + GS_SCREEN;
    gs_glyphs = st->mem;
    if (at_title) {
        li.ox = (float)(st->vic[0x16] & 7);
        li.oy = 0.0f;
        title();
        return 1;
    }
    gs_top = 2;
    maria = st->mem[GS_SCREEN + 2] == 'M' - 64;     /* the status line begins with GIANA or MARIA */
    li.scale = SCALE;
    li.cy = 176.0f + GROUND_Y / SCALE;
#define SPRITE_ON(i) (st->vic[0x15] >> (i) & 1)
#define SPRITE_X(i)  (st->vic[2 * (i)] + ((st->vic[0x10] >> (i) & 1) << 8) - 24)
#define SPRITE_Y(i)  (st->vic[2 * (i) + 1] - 50)
    i = SPRITE_ON(0) && ptr[0] >= GS_POSE && ptr[0] < GS_MAGIC_END && (ptr[0] - GS_POSE) % 3 == 0;
    if (i) {
        hero_x = SPRITE_X(0) + 12.0f;
    }
    li.cx = hero_x + AHEAD;
    /* In a hole she falls on below the ground, hops up and sinks, until the lower border (pixel line 200) hides her */
    li.floor = (li.cy - 200.0f) * li.scale;
    if (i && SPRITE_Y(0) < 200) {
        li.ox = (float)SPRITE_X(0);
        li.oy = (float)SPRITE_Y(0);
        li.part = SCOPEGAME_HERO;
        if (ptr[0] < GS_POSE_END) {
            change.pose = ptr[0];
            giana(st, ptr[0]);
        } else {
            magic(st);
        }
    }
    li.part = SCOPEGAME_HERO;
    changed(i && SPRITE_Y(0) < 200 && ptr[0] >= GS_POSE_END, scrolled);
    li.floor = NO_FLOOR;
    li.part = SCOPEGAME_OTHERS;
    for (i = 3; i < 8; i++) {
        if (!SPRITE_ON(i) || ptr[i] < GS_POSE_END) {
            continue;
        }
        x = SPRITE_X(i);
        y = SPRITE_Y(i);
        x = x >= 480 ? x - 504 : x;             /* left of the screen */
        if (is_block(g((x + 12 - (st->vic[0x16] & 7)) / 8, (y + 10) / 8))) {
            continue;                           /* what a block hides, until it comes out */
        }
        li.ox = (float)x;
        li.oy = (float)y;
        if (ptr[i] >= 0xb5 && ptr[i] <= 0xb8) {
            piranha(ptr[i]);
        } else {
            enemy(st, ptr[i], st->vic[0x1c] >> i & 1, st->vic[0x27 + i] & 15);
        }
    }
    li.ox = (float)(st->vic[0x16] & 7);
    li.oy = 0.0f;
    li.part = SCOPEGAME_FIELD;
    playfield();
    li.part = SCOPEGAME_BACK;
    rings();
    stones();
    plants();
    li.ox = (float)(st->sky & 7);
    clouds();
    return 1;
}

int scopegame_shapes(const scopegame_state_t *st, scopegame_shape_t *out, int max)
{
    li.s = out;
    li.n = 0;
    li.max = max;
    li.floor = NO_FLOOR;
    if (!giana_sisters(st)) {
        broken_n[broken_now] = 0;
        return -1;
    }
    return li.n;
}
