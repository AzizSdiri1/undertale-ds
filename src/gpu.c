/* DS hardware renderer: every draw becomes a textured (or flat) polygon for the 3D engine.
   The game's draw events record polygons into a list; plat_present() submits the list once
   (overworld: top screen) or twice with different vertical offsets (battles: top part, then
   bottom part, shown on the two screens with display capture).
   Textures live in VRAM banks A+B (256 KB), palettes in bank E; both are managed here. */
#ifdef NDS
#include "rt.h"
#include <nds.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ------------------------------------------------------------------ VRAM heaps */
typedef struct { uint32_t off, size; } Range;
typedef struct { Range r[512]; int n; } Heap;
static Heap texheap, palheap;

static void heap_init(Heap *h, uint32_t size) { h->n = 1; h->r[0].off = 0; h->r[0].size = size; }
static int32_t heap_alloc(Heap *h, uint32_t size, uint32_t align) {
    for (int i = 0; i < h->n; i++) {
        uint32_t a = (h->r[i].off + align - 1) & ~(align - 1), pad = a - h->r[i].off;
        if (h->r[i].size < size + pad) continue;
        uint32_t end = h->r[i].off + h->r[i].size;
        if (pad) {                                   /* keep the alignment gap as its own free range */
            if (h->n >= 512) return -1;
            h->r[i].size = pad;
            if (a + size < end) {
                if (h->n >= 512) return -1;
                memmove(&h->r[i + 2], &h->r[i + 1], (h->n - i - 1) * sizeof(Range));
                h->r[i + 1].off = a + size; h->r[i + 1].size = end - (a + size); h->n++;
            }
        } else if (a + size < end) { h->r[i].off = a + size; h->r[i].size = end - (a + size); }
        else { memmove(&h->r[i], &h->r[i + 1], (h->n - i - 1) * sizeof(Range)); h->n--; }
        return (int32_t)a;
    }
    return -1;
}
static void heap_free(Heap *h, uint32_t off, uint32_t size) {
    int i = 0;
    while (i < h->n && h->r[i].off < off) i++;
    /* merge with previous / next */
    int mp = i > 0 && h->r[i - 1].off + h->r[i - 1].size == off;
    int mn = i < h->n && off + size == h->r[i].off;
    if (mp && mn) { h->r[i - 1].size += size + h->r[i].size; memmove(&h->r[i], &h->r[i + 1], (h->n - i - 1) * sizeof(Range)); h->n--; }
    else if (mp) h->r[i - 1].size += size;
    else if (mn) { h->r[i].off = off; h->r[i].size += size; }
    else if (h->n < 512) { memmove(&h->r[i + 1], &h->r[i], (h->n - i) * sizeof(Range)); h->r[i].off = off; h->r[i].size = size; h->n++; }
}

/* ------------------------------------------------------------------ texture cache */
#define TC_N 1024
typedef struct {
    int gfx;                  /* -1 empty, -2 deleted */
    int16_t l, t, w, h;
    uint32_t fmt, palfmt;     /* GFX_TEX_FORMAT / GFX_PAL_FORMAT values */
    int32_t toff, poff; uint32_t tsize, psize;
    uint32_t used;
} TexEnt;
static TexEnt tc[TC_N];
static int tc_live, tc_dead;
static uint32_t gframe = 1;
int gpu_uploads;
int gpu_free_kb(void);

static unsigned hkey(int g, int l, int t, int w, int h) {
    return ((unsigned)g * 2654435761u ^ (unsigned)l * 40503u ^ (unsigned)t * 9973u ^ (unsigned)w * 31u ^ (unsigned)h * 131u) % TC_N;
}
static void tex_evict(TexEnt *e) {
    heap_free(&texheap, e->toff, e->tsize);
    if (e->psize) heap_free(&palheap, e->poff, e->psize);
    e->gfx = -2; tc_live--; tc_dead++;
}
static void tc_rebuild(void) {  /* drop tombstones: re-insert live entries */
    static TexEnt old[TC_N];
    memcpy(old, tc, sizeof tc);
    for (int i = 0; i < TC_N; i++) tc[i].gfx = -1;
    for (int i = 0; i < TC_N; i++) if (old[i].gfx >= 0) {
        unsigned k = hkey(old[i].gfx, old[i].l, old[i].t, old[i].w, old[i].h);
        while (tc[k].gfx != -1) k = (k + 1) % TC_N;
        tc[k] = old[i];
    }
    tc_dead = 0;
}
/* evict entries idle for at least `age` frames; returns how many */
static int tc_evict_idle(uint32_t age) {
    int n = 0;
    for (int i = 0; i < TC_N; i++) if (tc[i].gfx >= 0 && gframe - tc[i].used >= age) { tex_evict(&tc[i]); n++; }
    return n;
}

static uint8_t cmap[32768];          /* rgb555 -> palette index + 1 (scratch, cleared after use) */
static int32_t alloc_retry(Heap *h, uint32_t size, uint32_t align) {
    int32_t o = heap_alloc(h, size, align);
    if (o < 0 && tc_evict_idle(30)) o = heap_alloc(h, size, align);
    if (o < 0 && tc_evict_idle(1)) o = heap_alloc(h, size, align);
    return o;
}
static void vram_copy32(volatile uint32_t *dst, const uint32_t *src, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes / 4; i++) dst[i] = src[i];
}

static int tex_upload(TexEnt *e, const TPage *tp) {
    int w = e->w, h = e->h, tw = 8, th = 8, ts = 0, hs = 0, stride;
    const uint16_t *px = gfx_rect(tp, e->l - tp->tx, e->t - tp->ty, w, h, &stride);
    if (!px) return 0;
    while (tw < w) { tw <<= 1; ts++; }
    while (th < h) { th <<= 1; hs++; }
    /* count colours */
    static uint16_t pal[256];
    int np = 1, direct = 0;
    pal[0] = 0;
    for (int y = 0; y < h && !direct; y++) {
        const uint16_t *row = px + y * stride;
        for (int x = 0; x < w; x++) {
            uint16_t c = row[x];
            if (!(c & 0x8000)) continue;
            c &= 0x7FFF;
            if (cmap[c]) continue;
            if (np == 256) { direct = 1; break; }
            pal[np] = c; cmap[c] = np++;
        }
    }
    int type = direct ? GL_RGBA : np <= 16 ? GL_RGB16 : GL_RGB256;
    uint32_t bytes = type == GL_RGB16 ? tw * th / 2 : type == GL_RGB256 ? tw * th : tw * th * 2;
    uint32_t *buf = calloc(bytes / 4, 4);
    if (!buf) { gfx_flush(); buf = calloc(bytes / 4, 4); }
    if (!buf) { for (int i = 1; i < np; i++) cmap[pal[i]] = 0; return 0; }
    uint8_t *b8 = (uint8_t *)buf; uint16_t *b16 = (uint16_t *)buf;
    for (int y = 0; y < h; y++) {
        const uint16_t *row = px + y * stride;
        for (int x = 0; x < w; x++) {
            uint16_t c = row[x];
            if (!(c & 0x8000)) continue;
            if (type == GL_RGBA) b16[y * tw + x] = c;
            else {
                int idx = cmap[c & 0x7FFF];
                if (type == GL_RGB256) b8[y * tw + x] = idx;
                else b8[(y * tw + x) >> 1] |= (x & 1) ? idx << 4 : idx;
            }
        }
    }
    for (int i = 1; i < np; i++) cmap[pal[i]] = 0;
    int32_t toff = alloc_retry(&texheap, bytes, 8);
    if (toff < 0) { free(buf); return 0; }
    uint32_t psize = 0; int32_t poff = 0;
    if (type != GL_RGBA) {
        psize = (type == GL_RGB16 ? 16 : ((np + 7) & ~7)) * 2;
        poff = alloc_retry(&palheap, psize, 16);
        if (poff < 0) { heap_free(&texheap, toff, bytes); free(buf); return 0; }
    }
    /* write: map the banks to the CPU, copy, map them back to the 3D engine */
    vramSetBankA(VRAM_A_LCD); vramSetBankB(VRAM_B_LCD);
    vram_copy32((volatile uint32_t *)((uint8_t *)VRAM_A + toff), buf, bytes);
    vramSetBankA(VRAM_A_TEXTURE_SLOT0); vramSetBankB(VRAM_B_TEXTURE_SLOT1);
    if (psize) {
        static uint32_t p32[128];
        memset(p32, 0, sizeof p32);
        memcpy(p32, pal, np * 2);
        vramSetBankE(VRAM_E_LCD);
        vram_copy32((volatile uint32_t *)((uint8_t *)VRAM_E + poff), p32, psize);
        vramSetBankE(VRAM_E_TEX_PALETTE);
    }
    free(buf);
    e->toff = toff; e->tsize = bytes; e->poff = poff; e->psize = psize;
    e->fmt = (toff >> 3) | (ts << 20) | (hs << 23) | (type << 26) | (type != GL_RGBA ? GL_TEXTURE_COLOR0_TRANSPARENT : 0);
    e->palfmt = psize ? poff >> 4 : 0;
    return 1;
}

static int tex_get(const TPage *tp, int l, int t, int w, int h) {
    unsigned k = hkey(tp->gfx, l, t, w, h), free_slot = TC_N;
    for (int n = 0; n < TC_N; n++, k = (k + 1) % TC_N) {
        TexEnt *e = &tc[k];
        if (e->gfx == -1) { if (free_slot == TC_N) free_slot = k; break; }
        if (e->gfx == -2) { if (free_slot == TC_N) free_slot = k; continue; }
        if (e->gfx == tp->gfx && e->l == l && e->t == t && e->w == w && e->h == h) { e->used = gframe; return k; }
    }
    if (tc_live + tc_dead > TC_N * 3 / 4) {
        if (tc_live > TC_N / 2) tc_evict_idle(1);
        tc_rebuild();
        return tex_get(tp, l, t, w, h);
    }
    if (free_slot == TC_N) return -1;
    TexEnt *e = &tc[free_slot];
    e->l = l; e->t = t; e->w = w; e->h = h;
    if (!tex_upload(e, tp)) return -1;
    gpu_uploads++;
    if (e->gfx == -2) tc_dead--;
    e->gfx = tp->gfx; e->used = gframe; tc_live++;
    return free_slot;
}

/* ------------------------------------------------------------------ command list */
typedef struct {
    int16_t x[4], y[4];       /* render-space pixels * 4 */
    int16_t tu, tv, tw, th;   /* texel rectangle inside the texture (textured) */
    int16_t tex;              /* tc index or -1 */
    uint16_t col;
    uint8_t a, nv, scr;       /* scr: 1 = bottom screen (overworld menu) */
} Cmd;
#define CMD_MAX 1900
static Cmd cmds[CMD_MAX];
static int ncmd;
static uint16_t clear_col;

/* render space: the game's view at 1:1 art pixels (320x240); the screens show a 256x192 window */
static inline double KS(void) { return D.scale; }
int gpu_text, gpu_bottom;
static double bb_x0 = 1e9, bb_y0 = 1e9, bb_x1 = -1e9, bb_y1 = -1e9;   /* bottom-screen content box */
static double tb_x0 = 1e9, tb_y0 = 1e9, tb_x1 = -1e9, tb_y1 = -1e9;   /* text bounding box this frame */
static inline double SXg(double x) { return (x - D.ox) * KS(); }
static inline double SYg(double y) { return (y - D.oy) * KS(); }
static inline uint16_t rgb15(int c) { return ((c & 0xFF) >> 3) | (((c >> 8) & 0xFF) >> 3) << 5 | (((c >> 16) & 0xFF) >> 3) << 10; }
static inline int a5(double alpha) { int a = (int)(alpha * 31 + 0.5); return a > 31 ? 31 : a < 0 ? 0 : a; }
static inline int16_t cl16(double v) {
    /* round(v * 4) without libm's floor(): doubles are emulated in software on the DS */
    v = v * 4 + 0.5;
    if (v >= 32000) return 32000;
    if (v <= -32000) return -32000;
    int i = (int)v;
    return (int16_t)(v < i ? i - 1 : i);
}

/* reject polygons that are entirely outside the area any screen can show */
static int visible(const double *xs, const double *ys, int n) {
    double mnx = 1e9, mxx = -1e9, mny = 1e9, mxy = -1e9;
    for (int i = 0; i < n; i++) {
        if (xs[i] < mnx) mnx = xs[i]; if (xs[i] > mxx) mxx = xs[i];
        if (ys[i] < mny) mny = ys[i]; if (ys[i] > mxy) mxy = ys[i];
    }
    double ymax = layout == 0 ? 240 : render_h;
    return !(mxx <= 0 || mnx >= 320 || mxy <= 0 || mny >= ymax);
}
static Cmd *push(const double *xs, const double *ys, int n, int col, int a) {
    if (ncmd >= CMD_MAX || !a) return NULL;
    Cmd *c = &cmds[ncmd++];
    for (int i = 0; i < n; i++) { c->x[i] = cl16(xs[i]); c->y[i] = cl16(ys[i]); }
    c->nv = n; c->col = rgb15(col); c->a = a; c->tex = -1; c->scr = gpu_bottom;
    if (gpu_bottom) for (int i = 0; i < n; i++) {
        if (xs[i] < bb_x0) bb_x0 = xs[i]; if (xs[i] > bb_x1) bb_x1 = xs[i];
        if (ys[i] < bb_y0) bb_y0 = ys[i]; if (ys[i] > bb_y1) bb_y1 = ys[i];
    }
    return c;
}

static void gpu_quad_(const TPage *tp, int l, int t, int w, int h, double ox, double oy, double x, double y,
              double xs, double ys, double rot, int color, double alpha);
void gpu_quad(const TPage *tp, int l, int t, int w, int h, double ox, double oy, double x, double y,
              double xs, double ys, double rot, int color, double alpha) {
    uint32_t t0 = plat_ticks();
    gpu_quad_(tp, l, t, w, h, ox, oy, x, y, xs, ys, rot, color, alpha);
    prof[PF_GPU] += plat_ticks() - t0;
}
/* one piece: box region [l,l+w)x[t,t+h) lies inside texture chunk (cu,cv) of the page item */
static void piece(const TPage *tp, int cu, int cv, int CH, int l, int t, int w, int h, double ox, double oy,
                  double x, double y, double xs, double ys, double ca, double sa, int color, int a) {
    double S = KS(), sx = SXg(x), sy = SYg(y), X[4], Y[4];
    int u0 = cu * CH, v0 = cv * CH;   /* chunk origin in page-item pixels */
    int cw = tp->w - u0 < CH ? tp->w - u0 : CH, chh = tp->h - v0 < CH ? tp->h - v0 : CH;
    if (sa == 0 && ca == 1) {
        /* not rotated (nearly every sprite and glyph): the box has two x and two y values, so the
           tests and the vertex rounding below need half the (software-emulated) double maths */
        double ka = S * xs, kb = S * ys;
        double x0 = sx - ka * ox, y0 = sy - kb * oy, x1 = x0 + ka * w, y1 = y0 + kb * h;
        double mnx = x0, mxx = x1, mny = y0, mxy = y1;
        if (x1 < x0) { mnx = x1; mxx = x0; }
        if (y1 < y0) { mny = y1; mxy = y0; }
        if (mxx <= 0 || mnx >= 320 || mxy <= 0 || mny >= (layout == 0 ? 240 : render_h)) return;
        if (gpu_text && !gpu_bottom) {
            if (mnx < tb_x0) tb_x0 = mnx; if (mxx > tb_x1) tb_x1 = mxx;
            if (mny < tb_y0) tb_y0 = mny; if (mxy > tb_y1) tb_y1 = mxy;
        }
        int ti = tex_get(tp, tp->tx + u0, tp->ty + v0, cw, chh);
        if (ti < 0 || ncmd >= CMD_MAX || !a) return;
        Cmd *c = &cmds[ncmd++];
        int16_t X0 = cl16(x0), X1 = cl16(x1), Y0 = cl16(y0), Y1 = cl16(y1);
        c->x[0] = c->x[3] = X0; c->x[1] = c->x[2] = X1;
        c->y[0] = c->y[1] = Y0; c->y[2] = c->y[3] = Y1;
        c->nv = 4; c->col = rgb15(color); c->a = a; c->scr = gpu_bottom;
        if (gpu_bottom) {
            if (mnx < bb_x0) bb_x0 = mnx; if (mxx > bb_x1) bb_x1 = mxx;
            if (mny < bb_y0) bb_y0 = mny; if (mxy > bb_y1) bb_y1 = mxy;
        }
        c->tex = ti; c->tu = l - tp->tx - u0; c->tv = t - tp->ty - v0; c->tw = w; c->th = h;
        return;
    }
    double lx[4] = { -ox, w - ox, w - ox, -ox }, ly[4] = { -oy, -oy, h - oy, h - oy };
    for (int k = 0; k < 4; k++) {
        double px = lx[k] * xs, py = ly[k] * ys;
        X[k] = sx + S * (ca * px + sa * py);
        Y[k] = sy + S * (-sa * px + ca * py);
    }
    if (!visible(X, Y, 4)) return;
    if (gpu_text && !gpu_bottom) for (int k = 0; k < 4; k++) {
        if (X[k] < tb_x0) tb_x0 = X[k]; if (X[k] > tb_x1) tb_x1 = X[k];
        if (Y[k] < tb_y0) tb_y0 = Y[k]; if (Y[k] > tb_y1) tb_y1 = Y[k];
    }
    int ti = tex_get(tp, tp->tx + u0, tp->ty + v0, cw, chh);
    if (ti < 0) return;
    Cmd *c = push(X, Y, 4, color, a);
    if (!c) return;
    c->tex = ti; c->tu = l - tp->tx - u0; c->tv = t - tp->ty - v0; c->tw = w; c->th = h;
}

static void gpu_quad_(const TPage *tp, int l, int t, int w, int h, double ox, double oy, double x, double y,
              double xs, double ys, double rot, int color, double alpha) {
    if (!tp || tp->gfx < 0 || w <= 0 || h <= 0 || xs == 0 || ys == 0) return;
    int a = a5(alpha);
    if (!a) return;
    /* trim the region to the pixels the texture page really has (the rest of the box is empty) */
    int L = l > tp->tx ? l : tp->tx, T = t > tp->ty ? t : tp->ty;
    int R = l + w < tp->tx + tp->w ? l + w : tp->tx + tp->w, B = t + h < tp->ty + tp->h ? t + h : tp->ty + tp->h;
    if (L >= R || T >= B) return;
    ox += l - L; oy += t - T; l = L; t = T; w = R - L; h = B - T;
    double ca = 1, sa = 0;
    if (rot != 0) { double r = rot * M_PI / 180.0; ca = cos(r); sa = sin(r); }
    /* textures are whole page items (or 128-pixel tiles of big ones), uploaded once; partial draws
       just use a texture-coordinate window, so scrolling/cropped draws never re-upload */
    int CH = tp->w <= 128 && tp->h <= 128 ? 128 : 64;
    int pu0 = l - tp->tx, pv0 = t - tp->ty;
    for (int cv = pv0 / CH; cv * CH < pv0 + h; cv++)
        for (int cu = pu0 / CH; cu * CH < pu0 + w; cu++) {
            int u1 = cu * CH > pu0 ? cu * CH : pu0, v1 = cv * CH > pv0 ? cv * CH : pv0;
            int u2 = (cu + 1) * CH < pu0 + w ? (cu + 1) * CH : pu0 + w, v2 = (cv + 1) * CH < pv0 + h ? (cv + 1) * CH : pv0 + h;
            piece(tp, cu, cv, CH, tp->tx + u1, tp->ty + v1, u2 - u1, v2 - v1,
                  ox - (u1 - pu0), oy - (v1 - pv0), x, y, xs, ys, ca, sa, color, a);
        }
}

void draw_clear(int color) { clear_col = rgb15(color); ncmd = 0; }

static void poly(const double *xs, const double *ys, int n, int color, int a) {
    if (visible(xs, ys, n)) push(xs, ys, n, color, a);
}
static void rect_px(double X1, double Y1, double X2, double Y2, int color, int a) {
    double xs[4] = { X1, X2, X2, X1 }, ys[4] = { Y1, Y1, Y2, Y2 };
    poly(xs, ys, 4, color, a);
}

void draw_rect(double x1, double y1, double x2, double y2, int color, double alpha, int outline) {
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    int a = a5(alpha);
    if (!a) return;
    double X1 = SXg(x1), X2 = SXg(x2 + 1), Y1 = SYg(y1), Y2 = SYg(y2 + 1);
    if (!outline) { rect_px(X1, Y1, X2, Y2, color, a); return; }
    double t = KS() < 1 ? 1 : KS();
    rect_px(X1, Y1, X2, Y1 + t, color, a);
    rect_px(X1, Y2 - t, X2, Y2, color, a);
    rect_px(X1, Y1 + t, X1 + t, Y2 - t, color, a);
    rect_px(X2 - t, Y1 + t, X2, Y2 - t, color, a);
}

void draw_line_w(double x1, double y1, double x2, double y2, double w, int color, double alpha) {
    int a = a5(alpha);
    if (!a) return;
    double X1 = SXg(x1), Y1 = SYg(y1), X2 = SXg(x2), Y2 = SYg(y2);
    double dx = X2 - X1, dy = Y2 - Y1, l = sqrt(dx * dx + dy * dy);
    double hw = w * KS() / 2;
    if (hw < 0.5) hw = 0.5;
    if (l < 1e-6) { draw_rect(x1 - w / 2, y1 - w / 2, x1 + w / 2 - 1, y1 + w / 2 - 1, color, alpha, 0); return; }
    double nx = -dy / l * hw, ny = dx / l * hw;
    double xs[4] = { X1 + nx, X2 + nx, X2 - nx, X1 - nx }, ys[4] = { Y1 + ny, Y2 + ny, Y2 - ny, Y1 - ny };
    poly(xs, ys, 4, color, a);
}

void draw_triangle(double x1, double y1, double x2, double y2, double x3, double y3, int color, double alpha, int outline) {
    if (outline) {
        draw_line_w(x1, y1, x2, y2, 1, color, alpha);
        draw_line_w(x2, y2, x3, y3, 1, color, alpha);
        draw_line_w(x3, y3, x1, y1, 1, color, alpha);
        return;
    }
    double xs[3] = { SXg(x1), SXg(x2), SXg(x3) }, ys[3] = { SYg(y1), SYg(y2), SYg(y3) };
    poly(xs, ys, 3, color, a5(alpha));
}

void draw_circle(double x, double y, double r, int color, double alpha, int outline) {
    int a = a5(alpha);
    if (!a) return;
    double X = SXg(x), Y = SYg(y), R = r * KS();
    int n = (int)(R / 2);
    if (n < 8) n = 8;
    if (n > 24) n = 24;
    double t = KS() < 1 ? 1 : KS(), Ri = R - t;
    for (int i = 0; i < n; i++) {
        double a0 = 2 * M_PI * i / n, a1 = 2 * M_PI * (i + 1) / n;
        double c0 = cos(a0), s0 = sin(a0), c1 = cos(a1), s1 = sin(a1);
        if (!outline) {
            double xs[3] = { X, X + R * c0, X + R * c1 }, ys[3] = { Y, Y + R * s0, Y + R * s1 };
            poly(xs, ys, 3, color, a);
        } else {
            double xs[4] = { X + R * c0, X + R * c1, X + Ri * c1, X + Ri * c0 }, ys[4] = { Y + R * s0, Y + R * s1, Y + Ri * s1, Y + Ri * s0 };
            poly(xs, ys, 4, color, a);
        }
    }
}

/* ------------------------------------------------------------------ submission */
void gpu_init(void) {
    glInit();
    vramSetBankA(VRAM_A_TEXTURE_SLOT0);
    vramSetBankB(VRAM_B_TEXTURE_SLOT1);
    vramSetBankE(VRAM_E_TEX_PALETTE);
    heap_init(&texheap, 256 * 1024);
    heap_init(&palheap, 64 * 1024);
    for (int i = 0; i < TC_N; i++) tc[i].gfx = -1;
    glEnable(GL_TEXTURE_2D | GL_BLEND);
    glDisable(GL_ANTIALIAS);
    glClearColor(0, 0, 0, 31);
    glClearPolyID(63);
    glClearDepth(0x7FFF);
    glViewport(0, 0, 255, 191);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof32(0, 256 * 4, 192 * 4, 0, -(1 << 12), 1 << 12);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

/* send the recorded frame; yoff = render-space row that becomes screen row 0 */
void gpu_submit(int xoff, int yoff, int which) { gpu_submit_w(xoff, yoff, which, 256); }
/* the same, showing `width` render-space pixels across the 256-pixel screen (scaled by the 3D engine) */
void gpu_submit_w(int xoff, int yoff, int which, int width) {
    int xo = xoff * 4, yo = yoff * 4, id = 1;
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof32(0, width * 4, 192 * 4, 0, -(1 << 12), 1 << 12);
    GFX_CLEAR_COLOR = clear_col | (31 << 16) | (63 << 24);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    for (int i = 0; i < ncmd; i++) {
        Cmd *c = &cmds[i];
        if (which >= 0 && c->scr != which) continue;
        int mn = 32767, mx = -32768;
        for (int k = 0; k < c->nv; k++) { if (c->y[k] < mn) mn = c->y[k]; if (c->y[k] > mx) mx = c->y[k]; }
        if (mx - yo <= 0 || mn - yo >= 192 * 4) continue;
        uint32_t pf = POLY_ALPHA(c->a) | POLY_CULL_NONE;
        if (c->a < 31) { pf |= POLY_ID(id); if (++id > 62) id = 1; }
        glPolyFmt(pf);
        if (c->tex >= 0) { GFX_TEX_FORMAT = tc[c->tex].fmt; GFX_PAL_FORMAT = tc[c->tex].palfmt; }
        else GFX_TEX_FORMAT = 0;
        glBegin(c->nv == 3 ? GL_TRIANGLES : GL_QUADS);
        GFX_COLOR = c->col;
        static const uint8_t cu[4] = { 0, 1, 1, 0 }, cv[4] = { 0, 0, 1, 1 };
        for (int k = 0; k < c->nv; k++) {
            if (c->tex >= 0) glTexCoord2t16((c->tu + (cu[k] ? c->tw : 0)) << 4, (c->tv + (cv[k] ? c->th : 0)) << 4);
            glVertex3v16(c->x[k] - xo, c->y[k] - yo, i);
        }
        glEnd();
    }
    glFlush(GL_TRANS_MANUALSORT);
}
void gpu_end_frame(void) { ncmd = 0; gframe++; tb_x0 = tb_y0 = bb_x0 = bb_y0 = 1e9; tb_x1 = tb_y1 = bb_x1 = bb_y1 = -1e9; }
/* ------------------------------------------------------------------ draw cache */
typedef struct { int gfx; int16_t l, t; } TKey;
typedef struct {
    uint32_t sig; int n;
    Cmd *c; TKey *k;
    int font, color, halign, valign; double alpha;   /* draw state the event left behind */
    double tb[4];                                     /* text box added by the event */
} DCache;
int gpu_mark(void) { return ncmd; }
void dcache_free(Inst *i) {
    DCache *d = i->dcache;
    if (!d) return;
    free(d->c); free(d->k); free(d); i->dcache = 0;
}
static uint32_t mix(uint32_t h, uint32_t v) { h ^= v; h *= 16777619u; return h; }
uint32_t dcache_sig(Inst *i) {
    uint32_t h = 2166136261u;
    const uint32_t *p;
#define MIXD(d) do { double _d = (d); p = (const uint32_t *)&_d; h = mix(mix(h, p[0]), p[1]); } while (0)
    MIXD(i->x); MIXD(i->y); if (i->sprite >= 0) MIXD(floor(i->image_index)); MIXD(i->xscale); MIXD(i->yscale); MIXD(i->angle); MIXD(i->alpha);
    MIXD(D.ox); MIXD(D.oy); MIXD(D.scale); MIXD(D.alpha);
    h = mix(h, i->sprite); h = mix(h, i->visible); h = mix(h, layout);
    h = mix(h, D.font); h = mix(h, D.color); h = mix(h, D.halign); h = mix(h, D.valign); h = mix(h, gpu_bottom);
    for (int k = 0; k < i->vars.cap; k++) {
        VarSlot *s = &i->vars.s[k];
        if (s->key < 0) continue;
        h = mix(h, s->key); h = mix(h, s->v.t);
        if (s->v.t == VT_REAL) MIXD(s->v.r);
        else if (s->v.t == VT_STR) { h = mix(h, (uint32_t)(uintptr_t)s->v.s); h = mix(h, s->v.s->len); }
        else if (s->v.t == VT_ARR) { h = mix(h, (uint32_t)(uintptr_t)s->v.a); h = mix(h, s->v.a->ver); }
        else h = mix(h, s->v.ci);
    }
#undef MIXD
    return h | 1;
}
int dcache_hits;
int dcache_replay(Inst *i, uint32_t sig) {
    DCache *d = i->dcache;
    if (!d || d->sig != sig || ncmd + d->n > CMD_MAX) return 0;
    for (int k = 0; k < d->n; k++) {   /* every texture must still be resident */
        int t = d->c[k].tex;
        if (t >= 0 && (tc[t].gfx != d->k[k].gfx || tc[t].l != d->k[k].l || tc[t].t != d->k[k].t)) return 0;
    }
    for (int k = 0; k < d->n; k++) { cmds[ncmd++] = d->c[k]; if (d->c[k].tex >= 0) tc[d->c[k].tex].used = gframe; }
    if (d->tb[1] > d->tb[0]) {
        if (d->tb[0] < tb_x0) tb_x0 = d->tb[0]; if (d->tb[1] > tb_x1) tb_x1 = d->tb[1];
        if (d->tb[2] < tb_y0) tb_y0 = d->tb[2]; if (d->tb[3] > tb_y1) tb_y1 = d->tb[3];
    }
    D.font = d->font; D.color = d->color; D.halign = d->halign; D.valign = d->valign; D.alpha = d->alpha;
    dcache_hits++;
    return 1;
}
void dcache_store(Inst *i, uint32_t sig, int mark, uint32_t cost) {
    if (cost < 1500) { dcache_free(i); return; }   /* only worth it for expensive events */
    int n = ncmd - mark;
    DCache *d = i->dcache;
    if (!d) { d = calloc(1, sizeof *d); if (!d) return; i->dcache = d; }
    Cmd *c = realloc(d->c, (n ? n : 1) * sizeof(Cmd));
    TKey *k = realloc(d->k, (n ? n : 1) * sizeof(TKey));
    if (!c || !k) { d->c = c; d->k = k; dcache_free(i); return; }
    d->c = c; d->k = k; d->n = n; d->sig = sig;
    memcpy(c, &cmds[mark], n * sizeof(Cmd));
    double x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9;
    for (int j = 0; j < n; j++) {
        int t = c[j].tex;
        if (t >= 0) { k[j].gfx = tc[t].gfx; k[j].l = tc[t].l; k[j].t = tc[t].t; }
    }
    /* the text box: approximated by the bounds of this event's polygons when it drew text */
    if (tb_x1 > tb_x0) for (int j = 0; j < n; j++) for (int v = 0; v < c[j].nv; v++) {
        double X = c[j].x[v] / 4.0, Y = c[j].y[v] / 4.0;
        if (X < x0) x0 = X; if (X > x1) x1 = X; if (Y < y0) y0 = Y; if (Y > y1) y1 = Y;
    }
    d->tb[0] = x0; d->tb[1] = x1; d->tb[2] = y0; d->tb[3] = y1;
    d->font = D.font; d->color = D.color; d->halign = D.halign; d->valign = D.valign; d->alpha = D.alpha;
}

int gpu_has_bottom(void) { return bb_x1 > bb_x0; }

/* pick the 256-wide (and, outside battles, 192-tall) window of the 320x240 render space:
   follow the player, but if text was drawn keep all of it visible when it fits */
static int fit(int cur, double a, double b, int win, int maxoff) {
    if (b - a <= win) { if (a < cur) cur = (int)floor(a); if (b > cur + win) cur = (int)ceil(b) - win; }
    else cur = (int)floor((a + b) / 2) - win / 2;
    return cur < 0 ? 0 : cur > maxoff ? maxoff : cur;
}
void gpu_window(int *cx, int *cy) {
    extern int view_target(double *x, double *y);
    double px, py;
    int x = 32, y = 24;
    if (layout == 0 && view_target(&px, &py)) {
        x = (int)floor(SXg(px)) - 128; y = (int)floor(SYg(py)) - 96 - 10;   /* a bit of headroom above the feet */
    }
    x = x < 0 ? 0 : x > 64 ? 64 : x;
    y = y < 0 ? 0 : y > 48 ? 48 : y;
    if (tb_x1 > tb_x0) { x = fit(x, tb_x0 - 2, tb_x1 + 2, 256, 64); if (layout == 0) y = fit(y, tb_y0 - 4, tb_y1 + 4, 192, 48); }
    *cx = x; *cy = y;
}
/* window for the bottom-screen content (the menu): keep as much of it as possible */
void gpu_window_bottom(int *cx, int *cy) {
    *cx = fit(32, bb_x0 - 1, bb_x1 + 1, 256, 64);
    *cy = fit(24, bb_y0 - 1, bb_y1 + 1, 192, 48);
}
int gpu_cmds(void) { return ncmd; }
int gpu_free_kb(void) { uint32_t f = 0; for (int i = 0; i < texheap.n; i++) f += texheap.r[i].size; return f / 1024; }
#endif
