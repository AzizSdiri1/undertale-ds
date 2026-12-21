#include "rt.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

uint16_t *fb;
DrawState D;

static inline uint16_t gm2rgb(int c) {
    return ((c & 0xFF) >> 3) | (((c >> 8) & 0xFF) >> 3) << 5 | (((c >> 16) & 0xFF) >> 3) << 10;
}

static inline uint16_t blend(uint16_t d, uint16_t s, int a /*0..32*/) {
    int dr = d & 31, dg = (d >> 5) & 31, db = (d >> 10) & 31;
    int sr = s & 31, sg = (s >> 5) & 31, sb = (s >> 10) & 31;
    return (dr + (((sr - dr) * a) >> 5)) | (dg + (((sg - dg) * a) >> 5)) << 5 | (db + (((sb - db) * a) >> 5)) << 10;
}
static inline uint16_t tint(uint16_t s, int c /* gm color */) {
    int r = ((s & 31) * (c & 0xFF)) / 255, g = (((s >> 5) & 31) * ((c >> 8) & 0xFF)) / 255, b = (((s >> 10) & 31) * ((c >> 16) & 0xFF)) / 255;
    return r | g << 5 | b << 10;
}

#ifndef NDS
void draw_clear(int color) {
    if (D.skip) return;
    uint16_t c = gm2rgb(color);
    uint32_t cc = c | (uint32_t)c << 16;
    uint32_t *p = (uint32_t *)fb;
    for (int i = 0; i < SCREEN_W * SCREEN_H / 2; i++) p[i] = cc;
}

static inline void plot(int x, int y, uint16_t c, int a) {
    if (x < D.clip_x0 || y < D.clip_y0 || x >= D.clip_x1 || y >= D.clip_y1) return;
    uint16_t *d = &fb[y * SCREEN_W + x];
    *d = a >= 32 ? c : blend(*d, c, a);
}

/* Generic textured quad.  Box coords (u,v) of the texture page item; region [l,l+w)x[t,t+h) in box
   space is drawn so that box point (l+ox, t+oy) lands at world (x,y), scaled by xs,ys and rotated by rot
   (degrees, counter-clockwise like GM). */
static void quad(const TPage *tp, int l, int t, int w, int h, double ox, double oy, double x, double y,
                 double xs, double ys, double rot, int color, double alpha) {
    if (D.skip) return;
    if (!tp || tp->gfx < 0 || w <= 0 || h <= 0 || xs == 0 || ys == 0 || alpha <= 0.004) return;
    const uint16_t *px = gfx_get(tp);
    if (!px) return;
    int a = (int)(alpha * 32 + 0.5);
    if (a > 32) a = 32;
    if (a <= 0) return;
    double S = D.scale;
    double sx = (x - D.ox) * S, sy = (y - D.oy) * S;   /* screen position of the pivot */
    double r = rot * M_PI / 180.0, ca = cos(r), sa = sin(r);
    /* local (lx,ly) -> screen: sx + S*(ca*lx*xs + sa*ly*ys), sy + S*(-sa*lx*xs + ca*ly*ys) */
    double cx[4], cy[4];
    double lx[4] = { -ox, w - ox, w - ox, -ox }, ly[4] = { -oy, -oy, h - oy, h - oy };
    double mnx = 1e9, mny = 1e9, mxx = -1e9, mxy = -1e9;
    for (int k = 0; k < 4; k++) {
        double X = lx[k] * xs, Y = ly[k] * ys;
        cx[k] = sx + S * (ca * X + sa * Y);
        cy[k] = sy + S * (-sa * X + ca * Y);
        if (cx[k] < mnx) mnx = cx[k]; if (cx[k] > mxx) mxx = cx[k];
        if (cy[k] < mny) mny = cy[k]; if (cy[k] > mxy) mxy = cy[k];
    }
    int x0 = (int)floor(mnx + 0.5), x1 = (int)floor(mxx + 0.5), y0 = (int)floor(mny + 0.5), y1 = (int)floor(mxy + 0.5);
    if (x0 < D.clip_x0) x0 = D.clip_x0;
    if (y0 < D.clip_y0) y0 = D.clip_y0;
    if (x1 > D.clip_x1) x1 = D.clip_x1;
    if (y1 > D.clip_y1) y1 = D.clip_y1;
    if (x0 >= x1 || y0 >= y1) return;
    /* inverse: screen (X,Y) -> local: dx=(X-sx)/S, dy=(Y-sy)/S; lx = (ca*dx - sa*dy)/xs ; ly = (sa*dx + ca*dy)/ys */
    double iux = ca / (S * xs), iuy = -sa / (S * xs), ivx = sa / (S * ys), ivy = ca / (S * ys);
    const int FP = 16;
    int32_t dux = (int32_t)(iux * 65536), duy = (int32_t)(iuy * 65536);
    int32_t dvx = (int32_t)(ivx * 65536), dvy = (int32_t)(ivy * 65536);
    /* texel coords in tpage pixels: u = lx + ox + l - tx */
    double u0 = ox + l - tp->tx, v0 = oy + t - tp->ty;
    int ul = l - tp->tx, ur = l + w - tp->tx, vt = t - tp->ty, vb = t + h - tp->ty;
    if (ul < 0) ul = 0;
    if (vt < 0) vt = 0;
    if (ur > tp->w) ur = tp->w;
    if (vb > tp->h) vb = tp->h;
    int white = (color & 0xFFFFFF) == 0xFFFFFF;
    for (int Y = y0; Y < y1; Y++) {
        double dy = Y + 0.5 - sy, dx = x0 + 0.5 - sx;
        int32_t u = (int32_t)((u0 + iux * dx + iuy * dy) * 65536);
        int32_t v = (int32_t)((v0 + ivx * dx + ivy * dy) * 65536);
        uint16_t *d = &fb[Y * SCREEN_W + x0];
        for (int X = x0; X < x1; X++, d++, u += dux, v += dvx) {
            int iu = u >> FP, iv = v >> FP;
            if (u < 0 || v < 0 || iu < ul || iu >= ur || iv < vt || iv >= vb) continue;
            uint16_t c = px[iv * tp->w + iu];
            if (!(c & 0x8000)) continue;
            c &= 0x7FFF;
            if (!white) c = tint(c, color);
            *d = a >= 32 ? c : blend(*d, c, a);
        }
        (void)duy; (void)dvy;
    }
}

#else
void gpu_quad(const TPage *tp, int l, int t, int w, int h, double ox, double oy, double x, double y,
              double xs, double ys, double rot, int color, double alpha);
#define quad gpu_quad
#endif

void draw_image(const TPage *t, double x, double y, double xs, double ys, double rot, int color, double alpha,
                int left, int top, int w, int h) {
    quad(t, left, top, w, h, 0, 0, x, y, xs, ys, rot, color, alpha);
}

void draw_sprite_ext(int spr, int sub, double x, double y, double xs, double ys, double rot, int color, double alpha) {
    if (spr < 0 || spr >= n_sprites) return;
    SpriteDef *s = sprites[spr];
    if (s->nframes <= 0) return;
    sub %= s->nframes;
    if (sub < 0) sub += s->nframes;
    quad(&s->f[sub], 0, 0, s->w, s->h, s->ox, s->oy, x, y, xs, ys, rot, color, alpha);
}

void draw_sprite_part_ext(int spr, int sub, int l, int t, int w, int h, double x, double y, double xs, double ys, int color, double alpha) {
    if (spr < 0 || spr >= n_sprites) return;
    SpriteDef *s = sprites[spr];
    if (s->nframes <= 0) return;
    sub %= s->nframes;
    if (sub < 0) sub += s->nframes;
    quad(&s->f[sub], l, t, w, h, 0, 0, x, y, xs, ys, 0, color, alpha);
}

void draw_background_ext(int bg, double x, double y, double xs, double ys, int color, double alpha) {
    if (bg < 0 || bg >= n_backgrounds) return;
    BgDef *b = &backgrounds[bg];
    quad(&b->t, 0, 0, b->w, b->h, 0, 0, x, y, xs, ys, 0, color, alpha);
}

/* ------------------------------------------------------------------ primitives (world coords) */
#ifndef NDS
static inline double SX(double x) { return (x - D.ox) * D.scale; }
static inline double SY(double y) { return (y - D.oy) * D.scale; }

static void hspan(int y, double xa, double xb, uint16_t c, int a) {
    if (D.skip) return;
    if (y < D.clip_y0 || y >= D.clip_y1) return;
    int x0 = (int)ceil(xa - 0.5), x1 = (int)ceil(xb - 0.5);
    if (x0 < D.clip_x0) x0 = D.clip_x0;
    if (x1 > D.clip_x1) x1 = D.clip_x1;
    uint16_t *d = &fb[y * SCREEN_W];
    for (int x = x0; x < x1; x++) d[x] = a >= 32 ? c : blend(d[x], c, a);
}

static int A(double alpha) { int a = (int)(alpha * 32 + 0.5); return a > 32 ? 32 : a < 0 ? 0 : a; }

void draw_rect(double x1, double y1, double x2, double y2, int color, double alpha, int outline) {
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    uint16_t c = gm2rgb(color); int a = A(alpha);
    if (!a) return;
    /* GM rectangles include the end pixel */
    double X1 = SX(x1), X2 = SX(x2 + 1), Y1 = SY(y1), Y2 = SY(y2 + 1);
    int yy0 = (int)ceil(Y1 - 0.5), yy1 = (int)ceil(Y2 - 0.5);
    if (!outline) {
        for (int y = yy0; y < yy1; y++) hspan(y, X1, X2, c, a);
        return;
    }
    double t = D.scale < 1 ? 1 : D.scale;
    for (int y = yy0; y < yy1; y++) {
        if (y < Y1 + t - 0.5 || y >= Y2 - t - 0.5) hspan(y, X1, X2, c, a);
        else { hspan(y, X1, X1 + t, c, a); hspan(y, X2 - t, X2, c, a); }
    }
}

static void fill_poly(double *xs, double *ys, int n, uint16_t c, int a) {
    double mny = 1e9, mxy = -1e9;
    for (int i = 0; i < n; i++) { if (ys[i] < mny) mny = ys[i]; if (ys[i] > mxy) mxy = ys[i]; }
    int y0 = (int)ceil(mny - 0.5), y1 = (int)ceil(mxy - 0.5);
    if (y0 < D.clip_y0) y0 = D.clip_y0;
    if (y1 > D.clip_y1) y1 = D.clip_y1;
    for (int y = y0; y < y1; y++) {
        double cy = y + 0.5, lo = 1e9, hi = -1e9;
        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            double ya = ys[i], yb = ys[j];
            if ((cy >= ya && cy < yb) || (cy >= yb && cy < ya)) {
                double x = xs[i] + (cy - ya) * (xs[j] - xs[i]) / (yb - ya);
                if (x < lo) lo = x; if (x > hi) hi = x;
            }
        }
        if (lo < hi) hspan(y, lo, hi, c, a);
    }
}

void draw_line_w(double x1, double y1, double x2, double y2, double w, int color, double alpha) {
    uint16_t c = gm2rgb(color); int a = A(alpha);
    if (!a) return;
    double X1 = SX(x1), Y1 = SY(y1), X2 = SX(x2), Y2 = SY(y2);
    double dx = X2 - X1, dy = Y2 - Y1, l = sqrt(dx * dx + dy * dy);
    double hw = w * D.scale / 2;
    if (hw < 0.5) hw = 0.5;
    if (l < 1e-6) { draw_rect(x1 - w / 2, y1 - w / 2, x1 + w / 2 - 1, y1 + w / 2 - 1, color, alpha, 0); return; }
    double nx = -dy / l * hw, ny = dx / l * hw;
    double xs[4] = { X1 + nx, X2 + nx, X2 - nx, X1 - nx }, ys[4] = { Y1 + ny, Y2 + ny, Y2 - ny, Y1 - ny };
    fill_poly(xs, ys, 4, c, a);
}

void draw_triangle(double x1, double y1, double x2, double y2, double x3, double y3, int color, double alpha, int outline) {
    if (outline) {
        draw_line_w(x1, y1, x2, y2, 1, color, alpha);
        draw_line_w(x2, y2, x3, y3, 1, color, alpha);
        draw_line_w(x3, y3, x1, y1, 1, color, alpha);
        return;
    }
    double xs[3] = { SX(x1), SX(x2), SX(x3) }, ys[3] = { SY(y1), SY(y2), SY(y3) };
    fill_poly(xs, ys, 3, gm2rgb(color), A(alpha));
}

void draw_circle(double x, double y, double r, int color, double alpha, int outline) {
    uint16_t c = gm2rgb(color); int a = A(alpha);
    double X = SX(x), Y = SY(y), R = r * D.scale;
    int y0 = (int)floor(Y - R), y1 = (int)ceil(Y + R);
    for (int yy = y0; yy <= y1; yy++) {
        double dy = yy + 0.5 - Y;
        if (fabs(dy) > R) continue;
        double hw = sqrt(R * R - dy * dy);
        if (!outline) hspan(yy, X - hw, X + hw, c, a);
        else {
            double t = D.scale < 1 ? 1 : D.scale;
            double ir = R - t, ihw = fabs(dy) < ir ? sqrt(ir * ir - dy * dy) : 0;
            if (ihw <= 0) hspan(yy, X - hw, X + hw, c, a);
            else { hspan(yy, X - hw, X - ihw, c, a); hspan(yy, X + ihw, X + hw, c, a); }
        }
    }
}

/* ------------------------------------------------------------------ text */
#endif /* !NDS */

static FontDef *cur_font(void) {
    if (D.font >= 0 && D.font < n_fonts) return fonts[D.font];
    return n_fonts ? fonts[0] : 0;
}
static const Glyph *glyph(FontDef *f, int ch) {
    /* glyphs are sorted by character */
    int lo = 0, hi = f->nglyphs - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (f->g[m].ch == ch) return &f->g[m];
        if (f->g[m].ch < ch) lo = m + 1; else hi = m - 1;
    }
    return 0;
}

/* decode one UTF-8 code point */
static int utf8(const char **p) {
    const uint8_t *s = (const uint8_t *)*p;
    int c = *s++;
    if (c >= 0xF0) { c = (c & 7) << 18 | (s[0] & 63) << 12 | (s[1] & 63) << 6 | (s[2] & 63); s += 3; }
    else if (c >= 0xE0) { c = (c & 15) << 12 | (s[0] & 63) << 6 | (s[1] & 63); s += 2; }
    else if (c >= 0xC0) { c = (c & 31) << 6 | (s[0] & 63); s += 1; }
    *p = (const char *)s;
    return c;
}

static double line_w(FontDef *f, const char *s, const char **end) {
    double w = 0;
    while (*s && *s != '\n' && *s != '\r') {
        if (*s == '#' ) break;
        if (*s == '\\' && s[1] == '#') { s++; }
        int c = utf8(&s);
        const Glyph *g = glyph(f, c);
        if (g) w += g->shift;
    }
    if (end) *end = s;
    return w;
}
static double font_lh(FontDef *f) {
    const Glyph *g = glyph(f, 'M');
    if (g) return g->h;
    return f->size;
}

double text_width(const char *s) {
    FontDef *f = cur_font();
    if (!f) return 0;
    double mw = 0;
    while (1) {
        const char *e;
        double w = line_w(f, s, &e);
        if (w > mw) mw = w;
        if (!*e) break;
        s = e + 1;
    }
    return mw;
}
double text_height(const char *s) {
    FontDef *f = cur_font();
    if (!f) return 0;
    int lines = 1;
    for (; *s; s++) {
        if (*s == '\\' && s[1] == '#') { s++; continue; }
        if (*s == '#' || *s == '\n') lines++;
    }
    return lines * font_lh(f);
}

#ifdef NDS
extern int gpu_text;   /* tells the renderer these quads are text (keeps text inside the visible window) */
#endif
void draw_text(double x, double y, const char *s, double xs, double ys, double ang, int col, double alpha, int sep, int maxw) {
#ifdef NDS
    gpu_text = 1;
    void draw_text_(double, double, const char *, double, double, double, int, double, int, int);
    draw_text_(x, y, s, xs, ys, ang, col, alpha, sep, maxw);
    gpu_text = 0;
}
void draw_text_(double x, double y, const char *s, double xs, double ys, double ang, int col, double alpha, int sep, int maxw) {
#endif
    FontDef *f = cur_font();
    if (!f || !s) return;
    double lh = sep > 0 ? sep : font_lh(f);
    double total = text_height(s) * (sep > 0 ? sep / font_lh(f) : 1);
    double oy = D.valign == 1 ? -total / 2 : D.valign == 2 ? -total : 0;
    double ca = 1, sa = 0;
    if (ang != 0) { double r = ang * M_PI / 180; ca = cos(r); sa = sin(r); }   /* trig is very slow without an FPU */
    double ly = oy;
    (void)maxw;
    while (1) {
        const char *e;
        double w = line_w(f, s, &e);
        double lx = D.halign == 1 ? -w / 2 : D.halign == 2 ? -w : 0;
        const char *p = s;
        while (p < e) {
            if (*p == '\\' && p[1] == '#') p++;
            int c = utf8(&p);
            const Glyph *g = glyph(f, c);
            if (!g) continue;
            double gx = (lx + g->off) * xs, gy = ly * ys, wx, wy;
            if (ang == 0) { wx = x + gx; wy = y + gy; }
            else { wx = x + ca * gx + sa * gy; wy = y - sa * gx + ca * gy; }
            quad(&f->t, g->x, g->y, g->w, g->h, 0, 0, wx, wy, xs, ys, ang, col, alpha);
            lx += g->shift;
        }
        if (!*e) break;
        s = e + 1;
        if (*e == '\r' && *s == '\n') s++;
        ly += lh;
    }
}

/* ------------------------------------------------------------------ dual screen composition */
int layout, split_px, render_h;
#ifndef NDS
void compose_screens(uint16_t *top, uint16_t *bot) {
    if (layout == 0) {
        static int xs[256];
        if (!xs[255]) for (int x = 0; x < 256; x++) xs[x] = x * 5 / 4;
        for (int y = 0; y < 192; y++) {
            const uint16_t *src = fb + (y * 5 / 4) * SCREEN_W;
            uint16_t *d = top + y * 256;
            for (int x = 0; x < 256; x++) d[x] = src[xs[x]] | 0x8000;  /* bit 15 = visible on DS bitmaps */
        }
        uint32_t *b32 = (uint32_t *)bot;
        for (int i = 0; i < 256 * 192 / 2; i++) b32[i] = 0x80008000;
        return;
    }
    /* battle: rows [0,split_px) end at the bottom of the top screen, rows [split_px,render_h) start the bottom screen */
    int off = 192 - split_px;
    for (int y = 0; y < 192; y++) {
        int r = y - off;
        /* 32-bit stores only: VRAM ignores byte writes */
        uint32_t *dt = (uint32_t *)(top + y * 256), *db = (uint32_t *)(bot + y * 256);
        if (r < 0 || r >= render_h) for (int i = 0; i < 128; i++) dt[i] = 0x80008000;
        else { const uint32_t *s32 = (const uint32_t *)(fb + r * SCREEN_W); for (int i = 0; i < 128; i++) dt[i] = s32[i] | 0x80008000; }
        int q = split_px + y;
        if (q >= render_h) for (int i = 0; i < 128; i++) db[i] = 0x80008000;
        else { const uint32_t *s32 = (const uint32_t *)(fb + q * SCREEN_W); for (int i = 0; i < 128; i++) db[i] = s32[i] | 0x80008000; }
    }
}

#endif

/* bottom-screen touch -> world coordinates of the battle room (layout 1 only) */
int touch_to_world(int tx, int ty, double *wx, double *wy) {
    if (layout != 1) return 0;
#ifdef NDS
    extern int gpu_box_x;   /* the battle box's 1:1 window on the bottom screen (gpu.c) */
    *wx = (gpu_box_x + tx) / D.scale + D.ox;
#else
    *wx = tx / D.scale + D.ox;
#endif
    *wy = (ty + split_px + 0.5) / D.scale + D.oy;
    return 1;
}
