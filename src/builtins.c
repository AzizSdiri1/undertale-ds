#include "rt.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>

#define F(name) static Value f_##name(Inst *self, Inst *other, Value *a, int n)
#define N(i) ((i) < n ? vnum(a[i]) : 0.0)
#define I(i) ((i) < n ? (int)floor(vnum(a[i]) + 0.5) : 0)
#define S(i) ((i) < n ? cstr_of(a[i]) : "")
#define UNUSED (void)self; (void)other; (void)a; (void)n
#define R(x) return vreal(x)
#define R0 do { UNUSED; return vreal(0); } while (0)

/* ------------------------------------------------------------------ random (GM-like LCG is not needed; deterministic xorshift) */
static uint32_t rng = 0x12345678;
static double frand(void) {
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return (rng & 0xFFFFFF) / 16777216.0;
}

F(random) { UNUSED; R(frand() * N(0)); }
F(irandom) { UNUSED; R(floor(frand() * (I(0) + 1))); }
F(choose) { UNUSED; if (!n) R(0); Value v = a[(int)(frand() * n) % n]; vref(v); return v; }
F(randomize) { UNUSED; rng = plat_ms() * 2654435761u | 1; R(0); }
F(floor) { UNUSED; R(floor(N(0))); }
F(ceil) { UNUSED; R(ceil(N(0))); }
F(round) { UNUSED; R(rint(N(0))); }
F(abs) { UNUSED; R(fabs(N(0))); }
F(sin) { UNUSED; R(sin(N(0))); }
F(cos) { UNUSED; R(cos(N(0))); }
F(sqrt) { UNUSED; R(sqrt(fabs(N(0)))); }
F(sqr) { UNUSED; R(N(0) * N(0)); }
F(power) { UNUSED; R(pow(N(0), N(1))); }
F(min) { UNUSED; double m = N(0); for (int i = 1; i < n; i++) if (N(i) < m) m = N(i); R(m); }
F(max) { UNUSED; double m = N(0); for (int i = 1; i < n; i++) if (N(i) > m) m = N(i); R(m); }
F(degtorad) { UNUSED; R(N(0) * M_PI / 180); }
F(darctan2) { UNUSED; R(atan2(N(0), N(1)) * 180 / M_PI); }
F(lengthdir_x) { UNUSED; R(N(0) * cos(N(1) * M_PI / 180)); }
F(lengthdir_y) { UNUSED; R(-N(0) * sin(N(1) * M_PI / 180)); }
static double pdir(double x1, double y1, double x2, double y2) {
    if (x1 == x2 && y1 == y2) return 0;
    double d = atan2(-(y2 - y1), x2 - x1) * 180 / M_PI;
    return d < 0 ? d + 360 : d;
}
F(point_direction) { UNUSED; R(pdir(N(0), N(1), N(2), N(3))); }
F(point_distance) { UNUSED; R(hypot(N(2) - N(0), N(3) - N(1))); }
F(real) { UNUSED; if (n && vstrq(a[0])) R(atof(S(0))); R(N(0)); }
F(string) { UNUSED; return n ? vtostr(a[0]) : vstrc(""); }
F(is_undefined) { UNUSED; R(n && a[0].t == VT_UNDEF); }

/* ------------------------------------------------------------------ strings (UTF-8 aware) */
static int u8len(const char *s) { int c = 0; for (; *s; s++) c += ((*s & 0xC0) != 0x80); return c; }
static const char *u8at(const char *s, int i) {   /* pointer to i-th (0-based) code point */
    while (*s && i > 0) { s++; while ((*s & 0xC0) == 0x80) s++; i--; }
    return s;
}
F(string_length) { UNUSED; R(u8len(S(0))); }
F(string_byte_length) { UNUSED; R(strlen(S(0))); }
F(string_char_at) {
    UNUSED;
    const char *s = S(0);
    int i = I(1);
    if (i < 1) i = 1;
    const char *p = u8at(s, i - 1), *q = p;
    if (!*p) return vstrc("");
    q++; while ((*q & 0xC0) == 0x80) q++;
    return vstrn(p, q - p);
}
F(string_copy) {
    UNUSED;
    const char *s = S(0);
    int i = I(1), c = I(2);
    if (i < 1) i = 1;
    if (c <= 0) return vstrc("");
    const char *p = u8at(s, i - 1), *q = u8at(p, c);
    return vstrn(p, q - p);
}
F(string_delete) {
    UNUSED;
    const char *s = S(0);
    int i = I(1), c = I(2);
    if (i < 1) i = 1;
    const char *p = u8at(s, i - 1), *q = u8at(p, c > 0 ? c : 0);
    int l1 = p - s, l2 = strlen(q);
    char *b = malloc(l1 + l2 + 1);
    memcpy(b, s, l1); memcpy(b + l1, q, l2 + 1);
    Value v = vstrc(b); free(b); return v;
}
F(string_pos) {
    UNUSED;
    const char *sub = S(0), *s = S(1);
    if (!*sub) R(0);
    const char *f = strstr(s, sub);
    if (!f) R(0);
    int c = 1;
    for (const char *p = s; p < f; p++) c += ((*p & 0xC0) != 0x80);
    R(c);
}
F(string_lower) { UNUSED; char *b = strdup(S(0)); for (char *p = b; *p; p++) *p = tolower((uint8_t)*p); Value v = vstrc(b); free(b); return v; }
F(string_upper) { UNUSED; char *b = strdup(S(0)); for (char *p = b; *p; p++) *p = toupper((uint8_t)*p); Value v = vstrc(b); free(b); return v; }
F(string_repeat) {
    UNUSED;
    const char *s = S(0); int c = I(1), l = strlen(s);
    if (c < 0) c = 0;
    char *b = malloc(l * c + 1);
    for (int i = 0; i < c; i++) memcpy(b + i * l, s, l);
    b[l * c] = 0;
    Value v = vstrc(b); free(b); return v;
}
F(string_replace_all) {
    UNUSED;
    const char *s = S(0), *f = S(1), *r = S(2);
    int lf = strlen(f), lr = strlen(r);
    if (!lf) return vstrc(s);
    int cap = strlen(s) * (lr > lf ? lr / lf + 1 : 1) + 16, o = 0;
    char *b = malloc(cap);
    while (*s) {
        if (!strncmp(s, f, lf)) { if (o + lr + 1 >= cap) b = realloc(b, cap = cap * 2 + lr); memcpy(b + o, r, lr); o += lr; s += lf; }
        else { if (o + 2 >= cap) b = realloc(b, cap *= 2); b[o++] = *s++; }
    }
    b[o] = 0;
    Value v = vstrc(b); free(b); return v;
}
F(ord) { UNUSED; const char *s = S(0); if (!*s) R(0); const char *p = s; extern int utf8_decode(const char **); R(utf8_decode(&p)); }
F(chr) {
    UNUSED;
    int c = I(0); char b[5] = { 0 };
    if (c < 0x80) b[0] = c;
    else if (c < 0x800) { b[0] = 0xC0 | c >> 6; b[1] = 0x80 | (c & 63); }
    else if (c < 0x10000) { b[0] = 0xE0 | c >> 12; b[1] = 0x80 | ((c >> 6) & 63); b[2] = 0x80 | (c & 63); }
    else { b[0] = 0xF0 | c >> 18; b[1] = 0x80 | ((c >> 12) & 63); b[2] = 0x80 | ((c >> 6) & 63); b[3] = 0x80 | (c & 63); }
    return vstrc(b);
}
int utf8_decode(const char **p) {
    const uint8_t *s = (const uint8_t *)*p;
    int c = *s++;
    if (c >= 0xF0) { c = (c & 7) << 18 | (s[0] & 63) << 12 | (s[1] & 63) << 6 | (s[2] & 63); s += 3; }
    else if (c >= 0xE0) { c = (c & 15) << 12 | (s[0] & 63) << 6 | (s[1] & 63); s += 2; }
    else if (c >= 0xC0) { c = (c & 31) << 6 | (s[0] & 63); s += 1; }
    *p = (const char *)s;
    return c;
}
F(string_width) { UNUSED; R(text_width(S(0))); }
F(string_height) { UNUSED; R(text_height(S(0))); }

/* ------------------------------------------------------------------ ds_map */
F(ds_map_create) { UNUSED; R(map_create()); }
F(ds_map_destroy) { UNUSED; map_destroy(I(0)); R(0); }
F(ds_map_add) { UNUSED; if (n >= 3) map_add(I(0), a[1], a[2]); R(0); }
F(ds_map_set) { UNUSED; if (n >= 3) map_set(I(0), a[1], a[2]); R(0); }
F(ds_map_find_value) { UNUSED; if (n < 2) R(0); Value v = map_get(I(0), a[1]); vref(v); return v; }
F(ds_map_delete) { UNUSED; if (n >= 2) map_delete(I(0), a[1]); R(0); }

/* ------------------------------------------------------------------ instances */
F(instance_create) {
    UNUSED;
    Inst *i = inst_create(N(0), N(1), I(2), 0, 1);
    R(i ? i->id : -4);
}
F(instance_destroy) { UNUSED; inst_destroy(self, 1); R(0); }
F(action_kill_object) { UNUSED; inst_destroy(self, 1); R(0); }
F(instance_exists) {
    UNUSED;
    int t = I(0);
    if (t >= 0 && t < 100000) {
        int c; Inst **l = obj_insts(t, &c);
        for (int k = 0; k < c; k++) if (l[k]->active) R(1);
        R(0);
    }
    for (int k = 0; k < n_insts; k++) if (insts[k]->active && inst_is(insts[k], t)) R(1);
    R(0);
}
F(instance_number) {
    UNUSED;
    int t = I(0), c = 0;
    if (t >= 0 && t < 100000) {
        int m; Inst **l = obj_insts(t, &m);
        for (int k = 0; k < m; k++) if (l[k]->active) c++;
        R(c);
    }
    for (int k = 0; k < n_insts; k++) if (insts[k]->active && inst_is(insts[k], t)) c++;
    R(c);
}
F(instance_find) {
    UNUSED;
    int t = I(0), want = I(1), c = 0;
    if (t >= 0 && t < 100000) {
        int m; Inst **l = obj_insts(t, &m);
        for (int k = 0; k < m; k++) if (l[k]->active) { if (c == want) R(l[k]->id); c++; }
        R(-4);
    }
    for (int k = 0; k < n_insts; k++) if (insts[k]->active && inst_is(insts[k], t)) { if (c == want) R(insts[k]->id); c++; }
    R(-4);
}
F(instance_position) {
    UNUSED;
    int t = I(2);
    for (int k = 0; k < n_insts; k++) {
        Inst *i = insts[k];
        if (i->active && inst_is(i, t) && inst_point(i, N(0), N(1))) R(i->id);
    }
    R(-4);
}
F(instance_change) {
    UNUSED;
    if (!self) R(0);
    if (I(1)) event_perform(self, self, 1, 0);
    self->obj = I(0); inst_gen++;
    ObjDef *o = objects[self->obj];
    self->sprite = o->sprite; self->mask = o->mask; self->depth = o->depth; self->visible = o->visible; self->solid = o->solid;
    if (I(1)) event_perform(self, self, 0, 0);
    R(0);
}
F(instance_deactivate_all) { UNUSED; for (int k = 0; k < n_insts; k++) if (!(I(0) && insts[k] == self)) insts[k]->active = 0; inst_gen++; R(0); }
F(instance_activate_all) { UNUSED; for (int k = 0; k < n_insts; k++) insts[k]->active = 1; inst_gen++; R(0); }
F(instance_activate_object) { UNUSED; int t = I(0); for (int k = 0; k < n_insts; k++) if (inst_is(insts[k], t)) insts[k]->active = 1; inst_gen++; R(0); }

static int relative;
F(action_set_relative) { UNUSED; relative = I(0); R(0); }
F(action_create_object) {
    UNUSED;
    double x = N(1), y = N(2);
    if (relative && self) { x += self->x; y += self->y; }
    inst_create(x, y, I(0), 0, 1);
    R(0);
}
F(action_set_alarm) {
    UNUSED;
    int al = I(1);
    if (self && al >= 0 && al < 12) self->alarm[al] = relative ? self->alarm[al] + I(0) : I(0);
    R(0);
}
F(action_move_to) {
    UNUSED;
    if (!self) R(0);
    if (relative) { self->x += N(0); self->y += N(1); } else { self->x = N(0); self->y = N(1); }
    R(0);
}
F(action_set_hspeed) { UNUSED; if (self) { self->hspeed = relative ? self->hspeed + N(0) : N(0); inst_set_speed(self); } R(0); }
F(action_set_motion) {
    UNUSED;
    if (self) {
        if (relative) { double d = N(0) * M_PI / 180; self->hspeed += N(1) * cos(d); self->vspeed -= N(1) * sin(d); inst_set_speed(self); }
        else { self->direction = N(0); self->speed = N(1); inst_set_hv(self); }
    }
    R(0);
}
F(action_set_gravity) { UNUSED; if (self) { self->gravdir = N(0); self->gravity = relative ? self->gravity + N(1) : N(1); } R(0); }
F(action_set_friction) { UNUSED; if (self) self->friction = relative ? self->friction + N(0) : N(0); R(0); }
F(action_move_point) {
    UNUSED;
    if (!self) R(0);
    double x = N(0), y = N(1);
    if (relative) { x += self->x; y += self->y; }
    self->direction = pdir(self->x, self->y, x, y); self->speed = N(2); inst_set_hv(self);
    R(0);
}
F(action_move) {
    UNUSED;
    /* D&D "move fixed": 9-char string of directions */
    if (!self) R(0);
    const char *d = S(0);
    static const int dirs[9] = { 225, 270, 315, 180, -1, 0, 135, 90, 45 };
    int opts[9], c = 0;
    for (int i = 0; i < 9 && d[i]; i++) if (d[i] == '1') opts[c++] = i;
    if (!c) R(0);
    int pick = opts[(int)(frand() * c) % c];
    if (dirs[pick] < 0) self->speed = 0;
    else { self->direction = dirs[pick]; self->speed = N(1); }
    inst_set_hv(self);
    R(0);
}
F(move_towards_point) {
    UNUSED;
    if (!self) R(0);
    self->direction = pdir(self->x, self->y, N(0), N(1));
    self->speed = N(2);
    inst_set_hv(self);
    R(0);
}
F(move_snap) {
    UNUSED;
    if (!self) R(0);
    if (N(0) > 0) self->x = rint(self->x / N(0)) * N(0);
    if (N(1) > 0) self->y = rint(self->y / N(1)) * N(1);
    R(0);
}
F(distance_to_point) {
    UNUSED;
    if (!self) R(0);
    double l, t, r, b;
    inst_bbox(self, self->x, self->y, &l, &t, &r, &b);
    double dx = N(0) < l ? l - N(0) : N(0) > r ? N(0) - r : 0;
    double dy = N(1) < t ? t - N(1) : N(1) > b ? N(1) - b : 0;
    R(hypot(dx, dy));
}
F(distance_to_object) {
    UNUSED;
    if (!self) R(0);
    double best = 1e9, l, t, r, b, L, T, Rr, B;
    inst_bbox(self, self->x, self->y, &l, &t, &r, &b);
    for (int k = 0; k < n_insts; k++) {
        Inst *o = insts[k];
        if (o == self || !o->active || !inst_is(o, I(0))) continue;
        inst_bbox(o, o->x, o->y, &L, &T, &Rr, &B);
        double dx = L > r ? L - r : l > Rr ? l - Rr : 0, dy = T > b ? T - b : t > B ? t - B : 0;
        double d = hypot(dx, dy);
        if (d < best) best = d;
    }
    R(best == 1e9 ? 1000000 : best);
}

/* the instances a query for target t has to look at: an object's cached list (world.c), else all */
static Inst **cands(int t, int *n) {
    if (t >= 0 && t < 100000) return obj_insts(t, n);
    *n = n_insts; return insts;
}

/* collisions: (…, obj, prec, notme) */
F(collision_rectangle) {
    UNUSED;
    int t = I(4), notme = I(6);
    int nc; Inst **cl = cands(t, &nc);
    for (int k = 0; k < nc; k++) {
        Inst *i = cl[k];
        if (!i->active || (notme && i == self) || (cl == insts ? !inst_is(i, t) : i->dead)) continue;
        if (inst_rect(i, N(0), N(1), N(2), N(3))) R(i->id);
    }
    R(-4);
}
F(collision_point) {
    UNUSED;
    int t = I(2), notme = I(4);
    int nc; Inst **cl = cands(t, &nc);
    for (int k = 0; k < nc; k++) {
        Inst *i = cl[k];
        if (!i->active || (notme && i == self) || (cl == insts ? !inst_is(i, t) : i->dead)) continue;
        if (inst_point(i, N(0), N(1))) R(i->id);
    }
    R(-4);
}
F(collision_line) {
    UNUSED;
    int t = I(4), notme = I(6);
    double x1 = N(0), y1 = N(1), x2 = N(2), y2 = N(3);
    int steps = (int)ceil(fmax(fabs(x2 - x1), fabs(y2 - y1)));
    if (steps < 1) steps = 1;
    int nc; Inst **cl = cands(t, &nc);
    for (int k = 0; k < nc; k++) {
        Inst *i = cl[k];
        if (!i->active || (notme && i == self) || (cl == insts ? !inst_is(i, t) : i->dead)) continue;
        for (int s = 0; s <= steps; s++)
            if (inst_point(i, x1 + (x2 - x1) * s / steps, y1 + (y2 - y1) * s / steps)) R(i->id);
    }
    R(-4);
}
F(collision_circle) {
    UNUSED;
    int t = I(3), notme = I(5);
    double cx = N(0), cy = N(1), r = N(2);
    int nc; Inst **cl = cands(t, &nc);
    for (int k = 0; k < nc; k++) {
        Inst *i = cl[k];
        if (!i->active || (notme && i == self) || (cl == insts ? !inst_is(i, t) : i->dead)) continue;
        double l, tt, rr, b;
        inst_bbox(i, i->x, i->y, &l, &tt, &rr, &b);
        double nx = fmax(l, fmin(cx, rr)), ny = fmax(tt, fmin(cy, b));
        if (hypot(nx - cx, ny - cy) <= r) R(i->id);
    }
    R(-4);
}

/* ------------------------------------------------------------------ events / scripts */
F(event_user) { UNUSED; event_perform(self, other, 7, 10 + I(0)); R(0); }
F(event_perform) { UNUSED; event_perform(self, other, I(0), I(1)); R(0); }
F(event_inherited) {
    UNUSED;
    Frame *f = cur_frame;
    if (!f || f->ev_obj < 0) R(0);
    int parent = objects[f->ev_obj]->parent;
    if (parent < 0) R(0);
    int e = event_find(parent, f->ev_type, f->ev_sub);
    if (e >= 0) vm_run(e & 0xFFFF, self, other, 0, 0, f->ev_type, f->ev_sub, e >> 16);
    R(0);
}
F(script_execute) {
    UNUSED;
    if (!n) R(0);
    return script_call(I(0), self, other, a + 1, n - 1);
}

/* ------------------------------------------------------------------ rooms / game */
F(room_goto) { UNUSED; room_goto(I(0)); R(0); }
F(room_goto_next) { UNUSED; room_goto(room_order_next(W.room, 1)); R(0); }
F(room_goto_previous) { UNUSED; room_goto(room_order_next(W.room, -1)); R(0); }
F(action_previous_room) { UNUSED; room_goto(room_order_next(W.room, -1)); R(0); }
F(room_next) { UNUSED; R(room_order_next(I(0), 1)); }
F(room_previous) { UNUSED; R(room_order_next(I(0), -1)); }
F(room_restart) { UNUSED; room_goto(W.room); R(0); }
F(room_get_name) { UNUSED; int r = I(0); if (r < 0 || r >= n_rooms) return vstrc(""); return vcstr(room_hdr(r)->name); }
F(room_set_persistent) { UNUSED; R(0); }
F(game_restart) { UNUSED; W.game_restart = 1; R(0); }
F(game_end) { UNUSED; W.game_end = 1; R(0); }

/* ------------------------------------------------------------------ drawing */
F(draw_set_color) { UNUSED; D.color = I(0); R(0); }
F(draw_set_alpha) { UNUSED; D.alpha = N(0); R(0); }
F(draw_set_font) { UNUSED; D.font = I(0); R(0); }
F(draw_set_halign) { UNUSED; D.halign = I(0); R(0); }
F(draw_set_valign) { UNUSED; D.valign = I(0); R(0); }
F(draw_sprite) { UNUSED; int sub = I(1); if (sub < 0 && self) sub = (int)floor(self->image_index); draw_sprite_ext(I(0), sub, N(2), N(3), 1, 1, 0, 0xFFFFFF, D.alpha); R(0); }
F(draw_sprite_ext) { UNUSED; int sub = I(1); if (sub < 0 && self) sub = (int)floor(self->image_index); draw_sprite_ext(I(0), sub, N(2), N(3), N(4), N(5), N(6), I(7), N(8)); R(0); }
F(draw_sprite_part) { UNUSED; draw_sprite_part_ext(I(0), I(1), I(2), I(3), I(4), I(5), N(6), N(7), 1, 1, 0xFFFFFF, D.alpha); R(0); }
F(draw_sprite_part_ext) { UNUSED; draw_sprite_part_ext(I(0), I(1), I(2), I(3), I(4), I(5), N(6), N(7), N(8), N(9), I(10), N(11)); R(0); }
F(draw_sprite_stretched) {
    UNUSED;
    int s = I(0);
    if (s < 0 || s >= n_sprites) R(0);
    SpriteDef *sp = sprites[s];
    double xs = N(4) / sp->w, ys = N(5) / sp->h;
    draw_sprite_ext(s, I(1), N(2) + sp->ox * xs, N(3) + sp->oy * ys, xs, ys, 0, 0xFFFFFF, D.alpha);
    R(0);
}
F(draw_self) { UNUSED; extern void draw_self_inst(Inst *); if (self) draw_self_inst(self); R(0); }
F(draw_background) { UNUSED; draw_background_ext(I(0), N(1), N(2), 1, 1, 0xFFFFFF, D.alpha); R(0); }
F(draw_background_stretched) {
    UNUSED;
    int b = I(0);
    if (b < 0 || b >= n_backgrounds || !backgrounds[b].w) R(0);
    draw_background_ext(b, N(1), N(2), N(3) / backgrounds[b].w, N(4) / backgrounds[b].h, 0xFFFFFF, D.alpha);
    R(0);
}
F(draw_background_part_ext) {
    UNUSED;
    int b = I(0);
    if (b < 0 || b >= n_backgrounds) R(0);
    draw_image(&backgrounds[b].t, N(5), N(6), N(7), N(8), 0, I(9), N(10), I(1), I(2), I(3), I(4));
    R(0);
}
static Value text_common(Value *a, int n, double xs, double ys, double ang, int col, double alpha, int sep) {
    Value s = vtostr(a[2]);
    draw_text(N(0), N(1), cstr_of(s), xs, ys, ang, col, alpha, sep, -1);
    vunref(s);
    return vreal(0);
}
F(draw_text) { UNUSED; if (n < 3) R(0); return text_common(a, n, 1, 1, 0, D.color, D.alpha, -1); }
F(draw_text_ext) { UNUSED; if (n < 3) R(0); return text_common(a, n, 1, 1, 0, D.color, D.alpha, I(3)); }
F(draw_text_transformed) { UNUSED; if (n < 6) R(0); return text_common(a, n, N(3), N(4), N(5), D.color, D.alpha, -1); }
F(draw_text_transformed_color) { UNUSED; if (n < 11) R(0); return text_common(a, n, N(3), N(4), N(5), I(6), N(10), -1); }
F(draw_rectangle) { UNUSED; draw_rect(N(0), N(1), N(2), N(3), D.color, D.alpha, I(4)); R(0); }
F(draw_rectangle_color) { UNUSED; draw_rect(N(0), N(1), N(2), N(3), I(4), D.alpha, I(8)); R(0); }
F(draw_roundrect) { UNUSED; draw_rect(N(0), N(1), N(2), N(3), D.color, D.alpha, I(4)); R(0); }
F(draw_circle) { UNUSED; draw_circle(N(0), N(1), N(2), D.color, D.alpha, I(3)); R(0); }
F(draw_ellipse_color) {
    UNUSED;
    double cx = (N(0) + N(2)) / 2, cy = (N(1) + N(3)) / 2, r = fmin(fabs(N(2) - N(0)), fabs(N(3) - N(1))) / 2;
    draw_circle(cx, cy, r, I(4), D.alpha, I(6));
    R(0);
}
F(draw_line) { UNUSED; draw_line_w(N(0), N(1), N(2), N(3), 1, D.color, D.alpha); R(0); }
F(draw_line_color) { UNUSED; draw_line_w(N(0), N(1), N(2), N(3), 1, I(4), D.alpha); R(0); }
F(draw_line_width) { UNUSED; draw_line_w(N(0), N(1), N(2), N(3), N(4), D.color, D.alpha); R(0); }
F(draw_line_width_color) { UNUSED; draw_line_w(N(0), N(1), N(2), N(3), N(4), I(5), D.alpha); R(0); }
F(draw_triangle) { UNUSED; draw_triangle(N(0), N(1), N(2), N(3), N(4), N(5), D.color, D.alpha, I(6)); R(0); }
F(draw_triangle_color) { UNUSED; draw_triangle(N(0), N(1), N(2), N(3), N(4), N(5), I(6), D.alpha, I(9)); R(0); }
F(draw_point_color) { UNUSED; draw_rect(N(0), N(1), N(0), N(1), I(2), D.alpha, 0); R(0); }
F(draw_clear_alpha) { UNUSED; draw_clear(I(0)); R(0); }
F(draw_getpixel) { R0; }
F(make_color_rgb) { UNUSED; R((I(0) & 255) | (I(1) & 255) << 8 | (I(2) & 255) << 16); }
F(make_color_hsv) {
    UNUSED;
    double h = N(0) / 255 * 360, s = N(1) / 255, v = N(2) / 255;
    double c = v * s, x = c * (1 - fabs(fmod(h / 60, 2) - 1)), m = v - c, r = 0, g = 0, b = 0;
    if (h < 60) { r = c; g = x; } else if (h < 120) { r = x; g = c; } else if (h < 180) { g = c; b = x; }
    else if (h < 240) { g = x; b = c; } else if (h < 300) { r = x; b = c; } else { r = c; b = x; }
    R((int)((r + m) * 255) | (int)((g + m) * 255) << 8 | (int)((b + m) * 255) << 16);
}
F(merge_color) {
    UNUSED;
    int c1 = I(0), c2 = I(1); double t = N(2);
    int r = (c1 & 255) + ((c2 & 255) - (c1 & 255)) * t, g = ((c1 >> 8) & 255) + (((c2 >> 8) & 255) - ((c1 >> 8) & 255)) * t;
    int b = ((c1 >> 16) & 255) + (((c2 >> 16) & 255) - ((c1 >> 16) & 255)) * t;
    R(r | g << 8 | b << 16);
}
F(sprite_get_width) { UNUSED; int s = I(0); R(s >= 0 && s < n_sprites ? sprites[s]->w : 0); }
F(sprite_get_height) { UNUSED; int s = I(0); R(s >= 0 && s < n_sprites ? sprites[s]->h : 0); }
F(sprite_get_name) { UNUSED; int s = I(0); if (s < 0 || s >= n_sprites) return vstrc(""); return vcstr(sprites[s]->name); }
F(sprite_exists) { UNUSED; R(I(0) >= 0 && I(0) < n_sprites); }
F(background_get_width) { UNUSED; int b = I(0); R(b >= 0 && b < n_backgrounds ? backgrounds[b].w : 0); }
F(background_get_height) { UNUSED; int b = I(0); R(b >= 0 && b < n_backgrounds ? backgrounds[b].h : 0); }
F(tile_layer_hide) { UNUSED; world_tile_layer(0, N(0), 0, 0); R(0); }
F(tile_layer_show) { UNUSED; world_tile_layer(1, N(0), 0, 0); R(0); }
F(tile_layer_shift) { UNUSED; world_tile_layer(2, N(0), N(1), N(2)); R(0); }
F(surface_create) { R0; }
F(surface_get_width) { UNUSED; R(SCREEN_W * 2); }
F(surface_get_height) { UNUSED; R(SCREEN_H * 2); }
F(window_get_width) { UNUSED; R(640); }
F(window_get_height) { UNUSED; R(480); }
F(os_get_language) { UNUSED; return vstrc("en"); }
F(os_get_region) { UNUSED; return vstrc("US"); }
F(date_current_datetime) { UNUSED; R(42000); }
F(gamepad_axis_value) { R0; }
F(stub) { R0; }
F(stub_m1) { UNUSED; R(-1); }

/* ------------------------------------------------------------------ input */
F(keyboard_check) { UNUSED; int k = I(0); if (k == 1) { for (int i = 0; i < 256; i++) if (key_down[i]) R(1); R(0); } R(k >= 0 && k < 256 && key_down[k]); }
F(keyboard_check_pressed) { UNUSED; int k = I(0); if (k == 1) { for (int i = 0; i < 256; i++) if (key_pressed[i]) R(1); R(0); } R(k >= 0 && k < 256 && key_pressed[k]); }
F(keyboard_check_released) { UNUSED; int k = I(0); R(k >= 0 && k < 256 && key_released[k]); }
F(keyboard_clear) { UNUSED; int k = I(0); if (k >= 0 && k < 256) key_pressed[k] = key_down[k] = 0; R(0); }
F(keyboard_key_press) { UNUSED; int k = I(0); if (k >= 0 && k < 256) { key_down[k] = 1; key_pressed[k] = 1; } R(0); }
F(keyboard_key_release) { UNUSED; int k = I(0); if (k >= 0 && k < 256) { key_down[k] = 0; key_released[k] = 1; } R(0); }

/* ------------------------------------------------------------------ audio */
F(audio_play_sound) { UNUSED; R(snd_play(I(0), I(2), N(1))); }
F(audio_stop_sound) { UNUSED; snd_stop(I(0)); R(0); }
F(audio_stop_all) { UNUSED; snd_stop_all(); R(0); }
F(audio_is_playing) { UNUSED; R(snd_playing(I(0))); }
F(audio_sound_gain) { UNUSED; snd_gain(I(0), N(1), I(2)); R(0); }
F(audio_sound_pitch) { UNUSED; snd_pitch(I(0), N(1)); R(0); }
F(audio_pause_sound) { UNUSED; snd_pause(I(0), 1); R(0); }
F(audio_resume_sound) { UNUSED; snd_pause(I(0), 0); R(0); }
F(audio_pause_all) { R0; }
F(audio_resume_all) { R0; }
F(audio_sound_get_gain) { UNUSED; R(snd_get_gain(I(0))); }
F(audio_sound_get_pitch) { UNUSED; R(snd_get_pitch(I(0))); }
F(audio_sound_get_track_position) { UNUSED; R(snd_get_pos(I(0))); }
F(audio_sound_set_track_position) { UNUSED; snd_set_pos(I(0), N(1)); R(0); }

/* ------------------------------------------------------------------ ini files */
typedef struct { char *sec, *key, *val; } IniE;
static IniE *ini; static int n_ini; static char ini_name[64]; static int ini_open_flag, ini_dirty;
static void ini_clear(void) {
    for (int i = 0; i < n_ini; i++) { free(ini[i].sec); free(ini[i].key); free(ini[i].val); }
    free(ini); ini = 0; n_ini = 0;
}
static void ini_parse(const char *t) {
    char sec[128] = "";
    while (*t) {
        const char *e = t; while (*e && *e != '\n') e++;
        char line[512]; int l = e - t; if (l > 511) l = 511;
        memcpy(line, t, l); line[l] = 0;
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;
        if (line[0] == '[') { char *c = strchr(line, ']'); if (c) *c = 0; snprintf(sec, sizeof sec, "%s", line + 1); }
        else {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = 0;
                char *v = eq + 1;
                if (*v == '"') { v++; char *q = strrchr(v, '"'); if (q) *q = 0; }
                ini = realloc(ini, (n_ini + 1) * sizeof(IniE));
                ini[n_ini++] = (IniE){ strdup(sec), strdup(line), strdup(v) };
            }
        }
        t = *e ? e + 1 : e;
    }
}
static IniE *ini_find(const char *s, const char *k) {
    for (int i = 0; i < n_ini; i++) if (!strcmp(ini[i].sec, s) && !strcmp(ini[i].key, k)) return &ini[i];
    return 0;
}
static void ini_flush(void) {
    if (!ini_dirty || !ini_name[0]) return;
    FILE *f = save_open(ini_name, "wb");
    if (!f) return;
    for (int i = 0; i < n_ini; i++) {
        int first = 1;
        for (int j = 0; j < i; j++) if (!strcmp(ini[j].sec, ini[i].sec)) first = 0;
        if (!first) continue;
        fprintf(f, "[%s]\r\n", ini[i].sec);
        for (int j = i; j < n_ini; j++) if (!strcmp(ini[j].sec, ini[i].sec)) fprintf(f, "%s=\"%s\"\r\n", ini[j].key, ini[j].val);
    }
    fclose(f);
    ini_dirty = 0;
}
F(ini_open) {
    UNUSED;
    if (ini_open_flag) ini_flush();
    ini_clear();
    snprintf(ini_name, sizeof ini_name, "%s", S(0));
    FILE *f = save_open(ini_name, "rb");
    if (f) {
        fseek(f, 0, SEEK_END); long l = ftell(f); fseek(f, 0, SEEK_SET);
        char *b = malloc(l + 1); l = fread(b, 1, l, f); b[l] = 0; fclose(f);
        ini_parse(b); free(b);
    }
    ini_open_flag = 1; ini_dirty = 0;
    R(0);
}
F(ini_open_from_string) { UNUSED; ini_clear(); ini_name[0] = 0; ini_parse(S(0)); ini_open_flag = 1; R(0); }
F(ini_close) { UNUSED; ini_flush(); ini_clear(); ini_open_flag = 0; return vstrc(""); }
F(ini_read_real) { UNUSED; IniE *e = ini_find(S(0), S(1)); R(e ? atof(e->val) : N(2)); }
F(ini_read_string) { UNUSED; IniE *e = ini_find(S(0), S(1)); if (e) return vstrc(e->val); if (n > 2) { vref(a[2]); return a[2]; } return vstrc(""); }
F(ini_section_exists) { UNUSED; for (int i = 0; i < n_ini; i++) if (!strcmp(ini[i].sec, S(0))) R(1); R(0); }
static void ini_put(const char *s, const char *k, const char *v) {
    IniE *e = ini_find(s, k);
    if (e) { free(e->val); e->val = strdup(v); }
    else { ini = realloc(ini, (n_ini + 1) * sizeof(IniE)); ini[n_ini++] = (IniE){ strdup(s), strdup(k), strdup(v) }; }
    ini_dirty = 1;
}
F(ini_write_real) { UNUSED; Value v = vtostr(n > 2 ? a[2] : vreal(0)); ini_put(S(0), S(1), cstr_of(v)); vunref(v); R(0); }
F(ini_write_string) { UNUSED; ini_put(S(0), S(1), S(2)); R(0); }

/* ------------------------------------------------------------------ text files */
typedef struct { FILE *f; int write; } TF;
static TF tfs[8];
F(file_text_open_read) { UNUSED; for (int i = 0; i < 8; i++) if (!tfs[i].f) { tfs[i].f = save_open(S(0), "rb"); if (!tfs[i].f) R(-1); tfs[i].write = 0; R(i); } R(-1); }
F(file_text_open_write) { UNUSED; for (int i = 0; i < 8; i++) if (!tfs[i].f) { tfs[i].f = save_open(S(0), "wb"); if (!tfs[i].f) R(-1); tfs[i].write = 1; R(i); } R(-1); }
F(file_text_close) { UNUSED; int i = I(0); if (i >= 0 && i < 8 && tfs[i].f) { fclose(tfs[i].f); tfs[i].f = 0; } R(0); }
static FILE *tf(int i) { return i >= 0 && i < 8 ? tfs[i].f : 0; }
F(file_text_read_string) {
    UNUSED;
    FILE *f = tf(I(0));
    if (!f) return vstrc("");
    char b[1024]; int l = 0, c;
    long pos = ftell(f);
    while ((c = fgetc(f)) != EOF && c != '\n' && c != '\r' && l < 1023) b[l++] = c;
    if (c == '\r' || c == '\n') fseek(f, -1, SEEK_CUR);
    (void)pos;
    b[l] = 0;
    return vstrc(b);
}
F(file_text_read_real) {
    UNUSED;
    FILE *f = tf(I(0));
    if (!f) R(0);
    char b[128]; int l = 0, c;
    while ((c = fgetc(f)) != EOF && (c == ' ' || c == '\r' || c == '\n')) {}
    if (c != EOF) b[l++] = c;
    while ((c = fgetc(f)) != EOF && c != '\n' && c != '\r' && c != ' ' && l < 127) b[l++] = c;
    if (c != EOF) fseek(f, -1, SEEK_CUR);
    b[l] = 0;
    R(atof(b));
}
F(file_text_readln) {
    UNUSED;
    FILE *f = tf(I(0));
    if (!f) return vstrc("");
    int c;
    while ((c = fgetc(f)) != EOF && c != '\n') {}
    return vstrc("");
}
F(file_text_eof) { UNUSED; FILE *f = tf(I(0)); if (!f) R(1); int c = fgetc(f); if (c == EOF) R(1); ungetc(c, f); R(0); }
F(file_text_write_string) { UNUSED; FILE *f = tf(I(0)); if (f) fputs(S(1), f); R(0); }
F(file_text_write_real) { UNUSED; FILE *f = tf(I(0)); if (f) { Value v = vtostr(n > 1 ? a[1] : vreal(0)); fprintf(f, "%s", cstr_of(v)); vunref(v); } R(0); }
F(file_text_writeln) { UNUSED; FILE *f = tf(I(0)); if (f) fputs("\r\n", f); R(0); }
F(file_exists) { UNUSED; FILE *f = save_open(S(0), "rb"); if (f) { fclose(f); R(1); } R(0); }
F(file_delete) { UNUSED; R(save_delete(S(0))); }
F(file_rename) { UNUSED; R(save_rename(S(0), S(1))); }

F(variable_global_exists) {
    UNUSED;
    const char *s = S(0);
    for (int i = 0; i < n_names; i++) if (!strcmp(names[i], s)) R(globals[i].t != VT_UNDEF);
    R(0);
}

/* ------------------------------------------------------------------ paths */
typedef struct { float x, y, sp; } PPt;
typedef struct { int name, smooth, closed, precision, n; PPt p[]; } PathDef;
static PathDef **paths; static int n_paths;
static void paths_load(void) {
    char fn[300]; snprintf(fn, sizeof fn, "%s/paths.bin", data_dir());
    FILE *f = fopen(fn, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END); long l = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(l); if (fread(b, 1, l, f) != (size_t)l) {} fclose(f);
    n_paths = *(int *)b;
    paths = malloc(n_paths * sizeof(void *));
    uint8_t *p = b + 4;
    for (int i = 0; i < n_paths; i++) { paths[i] = (PathDef *)p; p += sizeof(PathDef) + paths[i]->n * sizeof(PPt); }
}
static double path_len(PathDef *p) {
    double l = 0;
    for (int i = 1; i < p->n; i++) l += hypot(p->p[i].x - p->p[i - 1].x, p->p[i].y - p->p[i - 1].y);
    if (p->closed && p->n > 1) l += hypot(p->p[0].x - p->p[p->n - 1].x, p->p[0].y - p->p[p->n - 1].y);
    return l;
}
static void path_point(PathDef *p, double t, double *x, double *y, double *sp) {
    double L = path_len(p), d = t * L;
    int n = p->n + (p->closed ? 1 : 0);
    for (int i = 1; i < n; i++) {
        PPt a = p->p[i - 1], b = p->p[i % p->n];
        double sl = hypot(b.x - a.x, b.y - a.y);
        if (d <= sl || i == n - 1) {
            double f = sl > 0 ? d / sl : 0;
            if (f > 1) f = 1;
            *x = a.x + (b.x - a.x) * f; *y = a.y + (b.y - a.y) * f; *sp = a.sp + (b.sp - a.sp) * f;
            return;
        }
        d -= sl;
    }
    *x = p->p[0].x; *y = p->p[0].y; *sp = p->p[0].sp;
}
F(path_start) {
    UNUSED;
    if (!paths) paths_load();
    int pi = I(0);
    if (!self || pi < 0 || pi >= n_paths) R(0);
    PathDef *p = paths[pi];
    self->path = pi; self->path_speed = N(1); self->path_endaction = I(2); self->path_pos = 0; self->path_scale = 1;
    double x, y, sp;
    path_point(p, 0, &x, &y, &sp);
    if (I(3)) { self->path_x = 0; self->path_y = 0; self->x = x; self->y = y; }
    else { self->path_x = self->x - x; self->path_y = self->y - y; }
    self->speed = 0; self->hspeed = self->vspeed = 0;
    R(0);
}
F(path_end) { UNUSED; if (self) { self->path = -1; self->path_speed = 0; } R(0); }
void path_step(Inst *i) {
    if (!paths) paths_load();
    if (i->path < 0 || i->path >= n_paths) return;
    PathDef *p = paths[i->path];
    double L = path_len(p) * i->path_scale;
    if (L <= 0) return;
    double x, y, sp;
    path_point(p, i->path_pos, &x, &y, &sp);
    i->path_pos += i->path_speed * (sp / 100.0) / L;
    int ended = 0;
    if (i->path_pos >= 1) {
        switch (i->path_endaction) {
        case 0: i->path_pos = 1; ended = 1; break;
        case 1: i->path_pos -= 1; break;
        case 2: i->path_pos -= 1; break;
        case 3: i->path_pos = 1; i->path_speed = -i->path_speed; break;
        }
    } else if (i->path_pos < 0) {
        if (i->path_endaction == 3) { i->path_pos = 0; i->path_speed = -i->path_speed; }
        else { i->path_pos = 0; ended = 1; }
    }
    double nx, ny;
    path_point(p, i->path_pos, &nx, &ny, &sp);
    double ox = i->x, oy = i->y;
    i->x = nx * i->path_scale + i->path_x;
    i->y = ny * i->path_scale + i->path_y;
    if (i->x != ox || i->y != oy) { i->direction = pdir(ox, oy, i->x, i->y); }
    i->hspeed = 0; i->vspeed = 0;
    if (ended) { i->path = -1; event_perform(i, i, 7, 8); }
}

/* ------------------------------------------------------------------ table */
typedef struct { const char *n; BuiltinFn f; } BI;
#define E(x) { #x, f_##x }
static const BI table[] = {
    E(random), E(irandom), E(choose), E(randomize), E(floor), E(ceil), E(round), E(abs), E(sin), E(cos), E(sqrt), E(sqr),
    E(power), E(min), E(max), E(degtorad), E(darctan2), E(lengthdir_x), E(lengthdir_y), E(point_direction),
    E(point_distance), E(real), E(string), E(is_undefined),
    E(string_length), E(string_byte_length), E(string_char_at), E(string_copy), E(string_delete), E(string_pos),
    E(string_lower), E(string_upper), E(string_repeat), E(string_replace_all), E(ord), E(chr), E(string_width), E(string_height),
    E(ds_map_create), E(ds_map_destroy), E(ds_map_add), E(ds_map_set), E(ds_map_find_value), E(ds_map_delete),
    { "ds_map_set_post", f_ds_map_set },
    E(instance_create), E(instance_destroy), E(action_kill_object), E(instance_exists), E(instance_number), E(instance_find),
    E(instance_position), E(instance_change), E(instance_deactivate_all), E(instance_activate_all), E(instance_activate_object),
    E(action_set_relative), E(action_create_object), E(action_set_alarm), E(action_move_to), E(action_set_hspeed),
    E(action_set_motion), E(action_set_gravity), E(action_set_friction), E(action_move_point), E(action_move),
    E(move_towards_point), E(move_snap), E(distance_to_point), E(distance_to_object),
    E(collision_rectangle), E(collision_point), E(collision_line), E(collision_circle),
    E(event_user), E(event_perform), E(event_inherited), E(script_execute),
    E(room_goto), E(room_goto_next), E(room_goto_previous), E(action_previous_room), E(room_next), E(room_previous),
    E(room_restart), E(room_get_name), E(room_set_persistent), E(game_restart), E(game_end),
    E(draw_set_color), { "draw_set_colour", f_draw_set_color }, E(draw_set_alpha), E(draw_set_font), E(draw_set_halign),
    E(draw_set_valign), E(draw_sprite), E(draw_sprite_ext), E(draw_sprite_part), E(draw_sprite_part_ext),
    E(draw_sprite_stretched), E(draw_self), E(draw_background), E(draw_background_stretched), E(draw_background_part_ext),
    E(draw_text), E(draw_text_ext), E(draw_text_transformed), E(draw_text_transformed_color), E(draw_rectangle),
    E(draw_rectangle_color), E(draw_roundrect), E(draw_circle), E(draw_ellipse_color), E(draw_line), E(draw_line_color),
    E(draw_line_width), E(draw_line_width_color), E(draw_triangle), E(draw_triangle_color), E(draw_point_color),
    E(draw_clear_alpha), E(draw_getpixel), E(make_color_rgb), E(make_color_hsv), E(merge_color),
    E(sprite_get_width), E(sprite_get_height), E(sprite_get_name), E(sprite_exists), E(background_get_width),
    E(background_get_height), E(tile_layer_hide), E(tile_layer_show), E(tile_layer_shift),
    E(surface_create), E(surface_get_width), E(surface_get_height), E(window_get_width), E(window_get_height),
    E(os_get_language), E(os_get_region), E(date_current_datetime), E(gamepad_axis_value),
    E(keyboard_check), E(keyboard_check_pressed), E(keyboard_check_released), E(keyboard_clear),
    { "keyboard_check_direct", f_keyboard_check }, E(keyboard_key_press), E(keyboard_key_release),
    E(audio_play_sound), E(audio_stop_sound), E(audio_stop_all), E(audio_is_playing), E(audio_sound_gain),
    E(audio_sound_pitch), E(audio_pause_sound), E(audio_resume_sound), E(audio_pause_all), E(audio_resume_all),
    E(audio_sound_get_gain), E(audio_sound_get_pitch), E(audio_sound_get_track_position), E(audio_sound_set_track_position),
    E(ini_open), E(ini_open_from_string), E(ini_close), E(ini_read_real), E(ini_read_string), E(ini_section_exists),
    E(ini_write_real), E(ini_write_string),
    E(file_text_open_read), E(file_text_open_write), E(file_text_close), E(file_text_read_string), E(file_text_read_real),
    E(file_text_readln), E(file_text_eof), E(file_text_write_string), E(file_text_write_real), E(file_text_writeln),
    E(file_exists), E(file_delete), E(file_rename), E(variable_global_exists), E(path_start), E(path_end),
    /* harmless stubs (PC-only features) */
    { "draw_set_circle_precision", f_stub }, { "draw_enable_alphablend", f_stub }, { "sprite_prefetch", f_stub },
    { "sprite_replace", f_stub }, { "sprite_delete", f_stub }, { "sprite_create_from_surface", f_stub_m1 },
    { "sprite_collision_mask", f_stub }, { "surface_set_target", f_stub }, { "surface_reset_target", f_stub },
    { "draw_surface", f_stub }, { "draw_surface_ext", f_stub }, { "surface_free", f_stub },
    { "window_set_caption", f_stub }, { "window_set_fullscreen", f_stub }, { "window_get_fullscreen", f_stub },
    { "window_center", f_stub }, { "window_set_position", f_stub }, { "window_get_x", f_stub }, { "window_get_y", f_stub },
    { "gamepad_button_check", f_stub }, { "gamepad_get_device_count", f_stub }, { "gamepad_is_connected", f_stub },
    { "joystick_check_button", f_stub }, { "joystick_buttons", f_stub }, { "joystick_has_pov", f_stub },
    { "joystick_exists", f_stub }, { "joystick_xpos", f_stub }, { "joystick_ypos", f_stub },
    { "joystick_direction", f_stub }, { "joystick_pov", f_stub },
    { "steam_initialised", f_stub }, { "steam_file_exists", f_stub }, { "steam_file_write_file", f_stub },
    { "steam_file_delete", f_stub }, { "os_is_paused", f_stub }, { "audio_channel_num", f_stub },
    { "texture_set_interpolation", f_stub }, { "application_surface_enable", f_stub },
    { "application_surface_draw_enable", f_stub }, { "extension_stubfunc_real", f_stub },
    { "buffer_async_group_option", f_stub }, { "buffer_async_group_begin", f_stub }, { "buffer_async_group_end", f_stub },
    { "buffer_create", f_stub_m1 }, { "buffer_write", f_stub }, { "buffer_get_size", f_stub }, { "buffer_save_async", f_stub_m1 },
    { "buffer_load_async", f_stub_m1 }, { "buffer_read", f_stub }, { "buffer_delete", f_stub },
    { "json_encode", f_stub }, { "json_decode", f_stub_m1 }, { "get_string_async", f_stub_m1 },
};

BuiltinFn builtin_lookup(const char *name) {
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) if (!strcmp(table[i].n, name)) return table[i].f;
    return 0;
}
