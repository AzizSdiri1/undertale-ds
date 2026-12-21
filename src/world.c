#include "rt.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <setjmp.h>

World W;
Inst **insts;
int n_insts;
static int cap_insts;
extern jmp_buf *vm_jmp;
void vm_init(void);

uint8_t key_down[256], key_pressed[256], key_released[256];

/* ------------------------------------------------------------------ helpers */
int obj_is(int obj, int parent) {
    for (int guard = 0; obj >= 0 && guard < 64; guard++) {
        if (obj == parent) return 1;
        obj = objects[obj]->parent;
    }
    return 0;
}
int inst_is(Inst *i, int target) {
    if (!i || i->dead) return 0;
    if (target >= 100000) return i->id == target;
    if (target == -3) return 1;
    return obj_is(i->obj, target);
}
/* Live instances of an object and its descendants, in instance order.  Built on demand and kept
   until the instance list changes (inst_gen: creation, destruction, removal, activation, object
   change), so the many "obj.x" / instance_exists / collision queries a frame makes stop scanning
   every instance of the room.  The array is only valid until the next obj_insts call: anyone who
   runs game code while walking it must copy it first. */
uint32_t inst_gen = 1;
typedef struct { uint32_t gen; int off, n; } OCache;
static OCache *ocache; static Inst **opool; static int opool_n, opool_cap; static uint32_t opool_gen;
Inst **obj_insts(int obj, int *count) {
    if (!ocache) ocache = calloc(n_objects, sizeof(OCache));
    if (!ocache || obj < 0 || obj >= n_objects) { *count = 0; return opool; }
    if (opool_gen != inst_gen) { opool_gen = inst_gen; opool_n = 0; }
    OCache *c = &ocache[obj];
    if (c->gen != inst_gen) {
        c->gen = inst_gen; c->off = opool_n; c->n = 0;
        for (int k = 0; k < n_insts; k++) {
            Inst *i = insts[k];
            if (i->dead || !obj_is(i->obj, obj)) continue;
            if (opool_n == opool_cap) {
                Inst **p = realloc(opool, (opool_cap ? opool_cap * 2 : 256) * sizeof(Inst *));
                if (!p) { c->gen = 0; *count = 0; return opool; }
                opool = p; opool_cap = opool_cap ? opool_cap * 2 : 256;
            }
            opool[opool_n++] = i; c->n++;
        }
    }
    *count = c->n;
    return opool + c->off;
}

Inst *inst_find(int id) {
    for (int k = 0; k < n_insts; k++) if (insts[k]->id == id && !insts[k]->dead) return insts[k];
    return 0;
}
int sprite_count(int spr) { return spr >= 0 && spr < n_sprites ? sprites[spr]->nframes : 0; }

/* Objects never change, so event lookups are cached: a direct-mapped table of recent answers, and
   per object the event types it has anywhere along its parent chain (lets the per-frame passes
   skip the many instances with nothing to run) */
typedef struct { int obj, type, sub, res; } EvCache;
static EvCache evc[512];
static uint16_t *evtypes;
static int event_find_(int obj, int type, int sub);
int event_find(int obj, int type, int sub) {
    unsigned h = ((unsigned)obj * 2654435761u ^ (unsigned)type * 40503u ^ (unsigned)sub * 97u) & 511;
    EvCache *e = &evc[h];
    if (e->obj == obj + 1 && e->type == type && e->sub == sub) return e->res;
    int r = event_find_(obj, type, sub);
    e->obj = obj + 1; e->type = type; e->sub = sub; e->res = r;
    return r;
}
int obj_has_events(int obj, int type) {
    if (!evtypes) {
        evtypes = calloc(n_objects, sizeof(uint16_t));
        if (!evtypes) return 1;
        for (int o = 0; o < n_objects; o++) {
            uint16_t m = 0x8000;   /* computed */
            for (int p = o, g = 0; p >= 0 && g < 64; p = objects[p]->parent, g++)
                for (int k = 0; k < objects[p]->nev; k++) if (objects[p]->ev[k].type < 15) m |= 1 << objects[p]->ev[k].type;
            evtypes[o] = m;
        }
    }
    return obj < 0 || obj >= n_objects || type >= 15 || (evtypes[obj] >> type & 1);
}
static int event_find_(int obj, int type, int sub) {
    for (int guard = 0; obj >= 0 && guard < 64; guard++) {
        ObjDef *o = objects[obj];
        for (int e = 0; e < o->nev; e++)
            if (o->ev[e].type == type && o->ev[e].sub == sub) return o->ev[e].code | (obj << 16);
        obj = o->parent;
    }
    return -1;
}

static int err_count;
int event_perform(Inst *i, Inst *other, int type, int sub) {
    if (!i || i->dead) return 0;
    int f = event_find(i->obj, type, sub);
    if (f < 0) return 0;
    int code = f & 0xFFFF, obj = f >> 16;
    if (vm_jmp) { vm_run(code, i, other, 0, 0, type, sub, obj); return 1; }
    jmp_buf jb;
    vm_jmp = &jb;
    if (setjmp(jb) == 0) vm_run(code, i, other, 0, 0, type, sub, obj);
    else {
        extern void vm_reset_stack(void);
        vm_reset_stack();
        if (err_count++ < 100) dbg("  ... in event %d/%d of %s (code %s)", type, sub, cstr_of(vcstr(objects[i->obj]->name)),
                                   cstr_of(vcstr(codes[code].name)));
    }
    vm_jmp = 0;
    return 1;
}

/* ------------------------------------------------------------------ instances */
Inst *inst_create(double x, double y, int obj, int id, int run_create) {
    if (obj < 0 || obj >= n_objects) { dbg("instance_create: bad object %d", obj); return 0; }
    Inst *i = calloc(1, sizeof(Inst));
    ObjDef *o = objects[obj];
    i->id = id > 0 ? id : ++W.last_inst_id;
    if (id > W.last_inst_id) W.last_inst_id = id;
    i->obj = obj; i->active = 1;
    i->visible = o->visible; i->solid = o->solid; i->persistent = o->persistent;
    i->x = i->xprev = i->xstart = x;
    i->y = i->yprev = i->ystart = y;
    i->gravdir = 270;
    i->image_speed = 1; i->xscale = i->yscale = 1; i->alpha = 1; i->blend = 0xFFFFFF;
    i->sprite = o->sprite; i->mask = o->mask; i->depth = o->depth;
    i->path = -1;
    for (int k = 0; k < 12; k++) i->alarm[k] = -1;
    if (n_insts == cap_insts) { cap_insts = cap_insts ? cap_insts * 2 : 256; insts = realloc(insts, cap_insts * sizeof(Inst *)); }
    insts[n_insts++] = i;
    inst_gen++;
    if (run_create) { event_perform(i, i, 0, 0); i->created = 1; }
    return i;
}

void inst_destroy(Inst *i, int run_event) {
    if (!i || i->dead) return;
    if (run_event) event_perform(i, i, 1, 0);
    i->dead = 1;
    inst_gen++;
}

static void inst_free(Inst *i) {
    varmap_free(&i->vars);
#ifdef NDS
    dcache_free(i);
#endif
    free(i);
}

static void compact(void) {
    int j = 0;
    for (int k = 0; k < n_insts; k++) {
        if (insts[k]->dead) inst_free(insts[k]);
        else insts[j++] = insts[k];
    }
    if (j != n_insts) inst_gen++;
    n_insts = j;
}

void inst_set_hv(Inst *i) {
    /* straight directions (by far the most common) without slow software trig */
    double dir = fmod(i->direction, 360); if (dir < 0) dir += 360;
    if (dir == 0)   { i->hspeed = i->speed;  i->vspeed = 0; return; }
    if (dir == 90)  { i->hspeed = 0; i->vspeed = -i->speed; return; }
    if (dir == 180) { i->hspeed = -i->speed; i->vspeed = 0; return; }
    if (dir == 270) { i->hspeed = 0; i->vspeed = i->speed;  return; }
    double d = i->direction * M_PI / 180.0;
    i->hspeed = i->speed * cos(d);
    i->vspeed = -i->speed * sin(d);
    if (fabs(i->hspeed) < 1e-9) i->hspeed = 0;
    if (fabs(i->vspeed) < 1e-9) i->vspeed = 0;
}
void inst_set_speed(Inst *i) {
    i->speed = sqrt(i->hspeed * i->hspeed + i->vspeed * i->vspeed);
    if (i->hspeed != 0 || i->vspeed != 0) {
        double d = atan2(-i->vspeed, i->hspeed) * 180.0 / M_PI;
        if (d < 0) d += 360;
        i->direction = d;
    }
}

/* ------------------------------------------------------------------ collision */
static int inst_mask_sprite(Inst *i) { return i->mask >= 0 ? i->mask : i->sprite; }

void inst_bbox(Inst *i, double x, double y, double *l, double *t, double *r, double *b) {
    int s = inst_mask_sprite(i);
    if (s < 0 || s >= n_sprites) { *l = *r = x; *t = *b = y; return; }
    SpriteDef *sp = sprites[s];
    double x1 = (sp->ml - sp->ox) * i->xscale, x2 = (sp->mr + 1 - sp->ox) * i->xscale;
    double y1 = (sp->mt - sp->oy) * i->yscale, y2 = (sp->mb + 1 - sp->oy) * i->yscale;
    if (i->angle != 0) {
        double a = -i->angle * M_PI / 180, ca = cos(a), sa = sin(a);
        double xs[4] = { x1, x2, x2, x1 }, ys[4] = { y1, y1, y2, y2 };
        double mnx = 1e9, mny = 1e9, mxx = -1e9, mxy = -1e9;
        for (int k = 0; k < 4; k++) {
            double rx = xs[k] * ca - ys[k] * sa, ry = xs[k] * sa + ys[k] * ca;
            if (rx < mnx) mnx = rx; if (rx > mxx) mxx = rx;
            if (ry < mny) mny = ry; if (ry > mxy) mxy = ry;
        }
        x1 = mnx; x2 = mxx; y1 = mny; y2 = mxy;
    }
    if (x1 > x2) { double tt = x1; x1 = x2; x2 = tt; }
    if (y1 > y2) { double tt = y1; y1 = y2; y2 = tt; }
    *l = x + x1; *r = x + x2; *t = y + y1; *b = y + y2;
}

static uint8_t *rectmask;  /* per sprite: 0 unknown, 1 rect, 2 precise */
static int is_rect(int s) {
    if (!rectmask) rectmask = calloc(n_sprites, 1);
    if (rectmask[s]) return rectmask[s] == 1;
    SpriteDef *sp = sprites[s];
    int ok = 1;
    if (sp->nmasks > 0) {
        int stride = (sp->w + 7) / 8;
        for (int f = 0; f < sp->nmasks && ok; f++) {
            const uint8_t *m = mask_get(s, f);
            for (int y = sp->mt; y <= sp->mb && ok; y++)
                for (int x = sp->ml; x <= sp->mr; x++)
                    if (!(m[y * stride + (x >> 3)] & (0x80 >> (x & 7)))) { ok = 0; break; }
        }
    }
    rectmask[s] = ok ? 1 : 2;
    return ok;
}

static int mask_hit(Inst *i, double ix, double iy, double px, double py) {
    int s = inst_mask_sprite(i);
    SpriteDef *sp = sprites[s];
    if (is_rect(s) && i->angle == 0) return 1;
    double dx = px - ix, dy = py - iy;
    if (i->angle != 0) {
        double a = i->angle * M_PI / 180, ca = cos(a), sa = sin(a);
        double rx = dx * ca - dy * sa, ry = dx * sa + dy * ca;
        dx = rx; dy = ry;
    }
    int lx = (int)floor(dx / i->xscale + sp->ox), ly = (int)floor(dy / i->yscale + sp->oy);
    if (lx < 0 || ly < 0 || lx >= sp->w || ly >= sp->h) return 0;
    int fr = sp->nmasks > 1 ? ((int)floor(i->image_index)) % sp->nmasks : 0;
    if (fr < 0) fr += sp->nmasks;
    const uint8_t *m = mask_get(s, fr);
    if (!m) return 1;
    return (m[ly * ((sp->w + 7) / 8) + (lx >> 3)] >> (7 - (lx & 7))) & 1;
}

/* cheap test first: unscaled, unrotated boxes that are clearly apart (integer maths; the exact
   test below needs a dozen software double operations) */
static int clearly_apart(Inst *a, double ax, double ay, Inst *b) {
    if (a->angle != 0 || b->angle != 0 || a->xscale != 1 || a->yscale != 1 || b->xscale != 1 || b->yscale != 1) return 0;
    if (ax < -30000 || ax > 30000 || ay < -30000 || ay > 30000 || b->x < -30000 || b->x > 30000 || b->y < -30000 || b->y > 30000) return 0;
    SpriteDef *p = sprites[inst_mask_sprite(a)], *q = sprites[inst_mask_sprite(b)];
    int axi = (int)ax, ayi = (int)ay, bxi = (int)b->x, byi = (int)b->y;   /* within 1 of the real values */
    int al = axi + p->ml - p->ox - 1, ar = axi + p->mr + 1 - p->ox + 1, at = ayi + p->mt - p->oy - 1, ab = ayi + p->mb + 1 - p->oy + 1;
    int bl = bxi + q->ml - q->ox - 1, br = bxi + q->mr + 1 - q->ox + 1, bt = byi + q->mt - q->oy - 1, bb = byi + q->mb + 1 - q->oy + 1;
    return ar < bl || br < al || ab < bt || bb < at;
}

int inst_collide(Inst *a, double ax, double ay, Inst *b) {
    if (inst_mask_sprite(a) < 0 || inst_mask_sprite(b) < 0) return 0;
    if (inst_mask_sprite(a) >= n_sprites || inst_mask_sprite(b) >= n_sprites) return 0;
    if (clearly_apart(a, ax, ay, b)) return 0;
    double l1, t1, r1, b1, l2, t2, r2, b2;
    inst_bbox(a, ax, ay, &l1, &t1, &r1, &b1);
    inst_bbox(b, b->x, b->y, &l2, &t2, &r2, &b2);
    double l = fmax(l1, l2), r = fmin(r1, r2), t = fmax(t1, t2), bt = fmin(b1, b2);
    if (l >= r || t >= bt) return 0;
    int ra = is_rect(inst_mask_sprite(a)) && a->angle == 0, rb = is_rect(inst_mask_sprite(b)) && b->angle == 0;
    if (ra && rb) {
        /* GM compares integer pixel cells: require overlap of at least one pixel centre */
        return floor(r - 0.5) >= ceil(l - 0.5) && floor(bt - 0.5) >= ceil(t - 0.5);
    }
    for (int py = (int)floor(t); py < (int)ceil(bt); py++)
        for (int px = (int)floor(l); px < (int)ceil(r); px++) {
            double cx = px + 0.5, cy = py + 0.5;
            if (cx < l || cx >= r || cy < t || cy >= bt) continue;
            if (mask_hit(a, ax, ay, cx, cy) && mask_hit(b, b->x, b->y, cx, cy)) return 1;
        }
    return 0;
}

int inst_point(Inst *a, double px, double py) {
    if (inst_mask_sprite(a) < 0) return 0;
    double l, t, r, b;
    inst_bbox(a, a->x, a->y, &l, &t, &r, &b);
    if (px < l || px >= r || py < t || py >= b) return 0;
    return mask_hit(a, a->x, a->y, px, py);
}

int inst_rect(Inst *a, double x1, double y1, double x2, double y2) {
    if (inst_mask_sprite(a) < 0) return 0;
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    double l, t, r, b;
    inst_bbox(a, a->x, a->y, &l, &t, &r, &b);
    double L = fmax(l, x1), R = fmin(r, x2 + 1), T = fmax(t, y1), B = fmin(b, y2 + 1);
    if (L >= R || T >= B) return 0;
    if (is_rect(inst_mask_sprite(a)) && a->angle == 0) return 1;
    for (int py = (int)floor(T); py < (int)ceil(B); py++)
        for (int px = (int)floor(L); px < (int)ceil(R); px++)
            if (mask_hit(a, a->x, a->y, px + 0.5, py + 0.5)) return 1;
    return 0;
}

/* ------------------------------------------------------------------ builtin variables */
enum {
    BV_X, BV_Y, BV_XPREV, BV_YPREV, BV_XSTART, BV_YSTART, BV_HSPEED, BV_VSPEED, BV_SPEED, BV_DIRECTION,
    BV_FRICTION, BV_GRAVITY, BV_GRAVDIR, BV_IMAGE_INDEX, BV_IMAGE_SPEED, BV_XSCALE, BV_YSCALE, BV_ANGLE,
    BV_ALPHA, BV_BLEND, BV_IMAGE_NUMBER, BV_IMAGE_SINGLE, BV_SPRITE, BV_SPRITE_W, BV_SPRITE_H, BV_SPRITE_XOFF,
    BV_SPRITE_YOFF, BV_MASK, BV_DEPTH, BV_VISIBLE, BV_SOLID, BV_PERSISTENT, BV_ALARM, BV_ID, BV_OBJECT_INDEX,
    BV_BBOX_L, BV_BBOX_R, BV_BBOX_T, BV_BBOX_B, BV_PATH_INDEX, BV_PATH_POSITION, BV_PATH_SPEED, BV_PATH_SCALE,
    BV_PATH_ENDACTION,
    /* globals */
    BV_ROOM, BV_ROOM_W, BV_ROOM_H, BV_ROOM_SPEED, BV_ROOM_PERSISTENT, BV_VIEW_X, BV_VIEW_Y, BV_VIEW_W, BV_VIEW_H,
    BV_VIEW_CURRENT, BV_VIEW_VISIBLE, BV_VIEW_OBJECT, BV_VIEW_HBORDER, BV_VIEW_VBORDER, BV_VIEW_ENABLED,
    BV_VIEW_XPORT, BV_VIEW_YPORT, BV_VIEW_WPORT, BV_VIEW_HPORT, BV_VIEW_ANGLE, BV_VIEW_HSPEED, BV_VIEW_VSPEED,
    BV_BG_COLOR, BV_BG_SHOWCOLOR, BV_BG_VISIBLE, BV_BG_INDEX, BV_BG_X, BV_BG_Y, BV_BG_HSPEED, BV_BG_VSPEED,
    BV_BG_ALPHA, BV_BG_FG, BV_BG_HTILED, BV_BG_VTILED,
    BV_KEY, BV_LASTKEY, BV_LASTCHAR, BV_KEYSTRING, BV_CURRENT_TIME, BV_FPS, BV_FPS_REAL, BV_INSTANCE_COUNT,
    BV_ROOM_FIRST, BV_ROOM_LAST, BV_MOUSE_X, BV_MOUSE_Y, BV_OS_TYPE, BV_DEBUG_MODE, BV_HEALTH, BV_SCORE, BV_LIVES,
    BV_WORKDIR, BV_ROOM_CAPTION, BV_APP_SURFACE, BV_CUR_YEAR, BV_CUR_MONTH, BV_CUR_DAY, BV_CUR_HOUR, BV_CUR_MIN,
    BV_CUR_SEC, BV_SECURE, BV_GAME_ID, BV_UNDEFINED, BV_DELTA, BV_COUNT
};
static const char *bv_names[BV_COUNT] = {
    "x", "y", "xprevious", "yprevious", "xstart", "ystart", "hspeed", "vspeed", "speed", "direction",
    "friction", "gravity", "gravity_direction", "image_index", "image_speed", "image_xscale", "image_yscale", "image_angle",
    "image_alpha", "image_blend", "image_number", "image_single", "sprite_index", "sprite_width", "sprite_height", "sprite_xoffset",
    "sprite_yoffset", "mask_index", "depth", "visible", "solid", "persistent", "alarm", "id", "object_index",
    "bbox_left", "bbox_right", "bbox_top", "bbox_bottom", "path_index", "path_position", "path_speed", "path_scale",
    "path_endaction",
    "room", "room_width", "room_height", "room_speed", "room_persistent", "view_xview", "view_yview", "view_wview", "view_hview",
    "view_current", "view_visible", "view_object", "view_hborder", "view_vborder", "view_enabled",
    "view_xport", "view_yport", "view_wport", "view_hport", "view_angle", "view_hspeed", "view_vspeed",
    "background_color", "background_showcolor", "background_visible", "background_index", "background_x", "background_y",
    "background_hspeed", "background_vspeed", "background_alpha", "background_foreground", "background_htiled", "background_vtiled",
    "keyboard_key", "keyboard_lastkey", "keyboard_lastchar", "keyboard_string", "current_time", "fps", "fps_real", "instance_count",
    "room_first", "room_last", "mouse_x", "mouse_y", "os_type", "debug_mode", "health", "score", "lives",
    "working_directory", "room_caption", "application_surface", "current_year", "current_month", "current_day", "current_hour",
    "current_minute", "current_second", "secure_mode", "game_id", "undefined", "delta_time"
};

int bvar_lookup(const char *name) {
    for (int i = 0; i < BV_COUNT; i++) if (!strcmp(bv_names[i], name)) return i;
    return -1;
}

static uint8_t room_persist[512];
static double g_health = 100, g_score, g_lives = 3;

int bvar_get(int bv, Inst *i, int idx, Value *out) {
    int k = idx < 0 ? 0 : idx;
    if (k > 7 && bv >= BV_VIEW_X && bv <= BV_BG_VTILED) k = 7;
    double v = 0;
    if (bv < BV_ROOM) {
        if (!i) { *out = vreal(0); return 1; }
        switch (bv) {
        case BV_X: v = i->x; break; case BV_Y: v = i->y; break;
        case BV_XPREV: v = i->xprev; break; case BV_YPREV: v = i->yprev; break;
        case BV_XSTART: v = i->xstart; break; case BV_YSTART: v = i->ystart; break;
        case BV_HSPEED: v = i->hspeed; break; case BV_VSPEED: v = i->vspeed; break;
        case BV_SPEED: v = i->speed; break; case BV_DIRECTION: v = i->direction; break;
        case BV_FRICTION: v = i->friction; break; case BV_GRAVITY: v = i->gravity; break;
        case BV_GRAVDIR: v = i->gravdir; break;
        case BV_IMAGE_INDEX: v = i->image_index; break; case BV_IMAGE_SPEED: v = i->image_speed; break;
        case BV_XSCALE: v = i->xscale; break; case BV_YSCALE: v = i->yscale; break;
        case BV_ANGLE: v = i->angle; break; case BV_ALPHA: v = i->alpha; break; case BV_BLEND: v = i->blend; break;
        case BV_IMAGE_NUMBER: v = sprite_count(i->sprite); break;
        case BV_IMAGE_SINGLE: v = i->image_speed == 0 ? i->image_index : -1; break;
        case BV_SPRITE: v = i->sprite; break;
        case BV_SPRITE_W: v = i->sprite >= 0 ? sprites[i->sprite]->w * i->xscale : 0; break;
        case BV_SPRITE_H: v = i->sprite >= 0 ? sprites[i->sprite]->h * i->yscale : 0; break;
        case BV_SPRITE_XOFF: v = i->sprite >= 0 ? sprites[i->sprite]->ox : 0; break;
        case BV_SPRITE_YOFF: v = i->sprite >= 0 ? sprites[i->sprite]->oy : 0; break;
        case BV_MASK: v = i->mask; break; case BV_DEPTH: v = i->depth; break;
        case BV_VISIBLE: v = i->visible; break; case BV_SOLID: v = i->solid; break;
        case BV_PERSISTENT: v = i->persistent; break;
        case BV_ALARM: v = k < 12 ? i->alarm[k] : -1; break;
        case BV_ID: v = i->id; break; case BV_OBJECT_INDEX: v = i->obj; break;
        case BV_BBOX_L: case BV_BBOX_R: case BV_BBOX_T: case BV_BBOX_B: {
            double l, t, r, b;
            if (inst_mask_sprite(i) < 0) { v = bv == BV_BBOX_L || bv == BV_BBOX_R ? i->x : i->y; break; }
            inst_bbox(i, i->x, i->y, &l, &t, &r, &b);
            v = bv == BV_BBOX_L ? floor(l + 0.5) : bv == BV_BBOX_R ? floor(r + 0.5) - 1 : bv == BV_BBOX_T ? floor(t + 0.5) : floor(b + 0.5) - 1;
            break;
        }
        case BV_PATH_INDEX: v = i->path; break; case BV_PATH_POSITION: v = i->path_pos; break;
        case BV_PATH_SPEED: v = i->path_speed; break; case BV_PATH_SCALE: v = i->path_scale; break;
        case BV_PATH_ENDACTION: v = i->path_endaction; break;
        }
        *out = vreal(v);
        return 1;
    }
    switch (bv) {
    case BV_ROOM: v = W.room; break;
    case BV_ROOM_W: v = W.room_w; break; case BV_ROOM_H: v = W.room_h; break;
    case BV_ROOM_SPEED: v = W.room_speed; break;
    case BV_ROOM_PERSISTENT: v = room_persist[W.room]; break;
    case BV_VIEW_X: v = W.view_x[k]; break; case BV_VIEW_Y: v = W.view_y[k]; break;
    case BV_VIEW_W: v = W.view_w[k]; break; case BV_VIEW_H: v = W.view_h[k]; break;
    case BV_VIEW_CURRENT: v = W.view_current; break; case BV_VIEW_VISIBLE: v = W.view_visible[k]; break;
    case BV_VIEW_OBJECT: v = W.view_obj[k]; break;
    case BV_VIEW_HBORDER: v = W.view_hborder[k]; break; case BV_VIEW_VBORDER: v = W.view_vborder[k]; break;
    case BV_VIEW_ENABLED: v = W.view_enabled; break;
    case BV_VIEW_XPORT: case BV_VIEW_YPORT: v = 0; break;
    case BV_VIEW_WPORT: v = 640; break; case BV_VIEW_HPORT: v = 480; break;
    case BV_VIEW_ANGLE: case BV_VIEW_HSPEED: case BV_VIEW_VSPEED: v = 0; break;
    case BV_BG_COLOR: v = W.bg_color; break; case BV_BG_SHOWCOLOR: v = W.bg_show_color; break;
    case BV_BG_VISIBLE: v = W.bg_visible[k]; break; case BV_BG_INDEX: v = W.bg_index[k]; break;
    case BV_BG_X: v = W.bg_x[k]; break; case BV_BG_Y: v = W.bg_y[k]; break;
    case BV_BG_HSPEED: v = W.bg_hspeed[k]; break; case BV_BG_VSPEED: v = W.bg_vspeed[k]; break;
    case BV_BG_ALPHA: v = W.bg_alpha[k]; break; case BV_BG_FG: v = W.bg_fg[k]; break;
    case BV_BG_HTILED: v = W.bg_htiled[k]; break; case BV_BG_VTILED: v = W.bg_vtiled[k]; break;
    case BV_KEY: case BV_LASTKEY: {
        v = 0;
        for (int c = 0; c < 256; c++) if (key_down[c]) { v = c; break; }
        break;
    }
    case BV_LASTCHAR: case BV_KEYSTRING: *out = vstrc(""); return 1;
    case BV_CURRENT_TIME: v = plat_ms(); break;
    case BV_FPS: case BV_FPS_REAL: v = 30; break;
    case BV_INSTANCE_COUNT: { int c = 0; for (int q = 0; q < n_insts; q++) c += !insts[q]->dead; v = c; break; }
    case BV_ROOM_FIRST: v = 0; break; case BV_ROOM_LAST: v = n_rooms - 1; break;
    case BV_MOUSE_X: case BV_MOUSE_Y: v = 0; break;
    case BV_OS_TYPE: v = 0; break;   /* os_windows */
    case BV_DEBUG_MODE: v = 0; break;
    case BV_HEALTH: v = g_health; break; case BV_SCORE: v = g_score; break; case BV_LIVES: v = g_lives; break;
    case BV_WORKDIR: *out = vstrc(""); return 1;
    case BV_ROOM_CAPTION: *out = vstrc("UNDERTALE"); return 1;
    case BV_APP_SURFACE: v = -1; break;
    case BV_CUR_YEAR: v = 2016; break; case BV_CUR_MONTH: v = 1; break; case BV_CUR_DAY: v = 1; break;
    case BV_CUR_HOUR: v = 12; break; case BV_CUR_MIN: case BV_CUR_SEC: v = 0; break;
    case BV_SECURE: v = 0; break; case BV_GAME_ID: v = 0; break;
    case BV_UNDEFINED: *out = vundef(); return 1;
    case BV_DELTA: v = 33333; break;
    default: return 0;
    }
    *out = vreal(v);
    return 1;
}

int bvar_set(int bv, Inst *i, int idx, Value val) {
    int k = idx < 0 ? 0 : idx;
    if (k > 7 && bv >= BV_VIEW_X && bv <= BV_BG_VTILED) k = 7;
    double v = vnum(val);
    if (bv < BV_ROOM) {
        if (!i) return 1;
        switch (bv) {
        case BV_X: i->x = v; break; case BV_Y: i->y = v; break;
        case BV_XPREV: i->xprev = v; break; case BV_YPREV: i->yprev = v; break;
        case BV_XSTART: i->xstart = v; break; case BV_YSTART: i->ystart = v; break;
        case BV_HSPEED: i->hspeed = v; inst_set_speed(i); break;
        case BV_VSPEED: i->vspeed = v; inst_set_speed(i); break;
        case BV_SPEED: i->speed = v; inst_set_hv(i); break;
        case BV_DIRECTION: v = fmod(v, 360); if (v < 0) v += 360; i->direction = v; inst_set_hv(i); break;
        case BV_FRICTION: i->friction = v; break; case BV_GRAVITY: i->gravity = v; break;
        case BV_GRAVDIR: i->gravdir = v; break;
        case BV_IMAGE_INDEX: i->image_index = v; break; case BV_IMAGE_SPEED: i->image_speed = v; break;
        case BV_XSCALE: i->xscale = v; break; case BV_YSCALE: i->yscale = v; break;
        case BV_ANGLE: i->angle = v; break; case BV_ALPHA: i->alpha = v; break; case BV_BLEND: i->blend = (int)v; break;
        case BV_IMAGE_SINGLE: if (v >= 0) { i->image_index = v; i->image_speed = 0; } else i->image_speed = 1; break;
        case BV_SPRITE: i->sprite = (int)v; break;
        case BV_MASK: i->mask = (int)v; break; case BV_DEPTH: i->depth = v; break;
        case BV_VISIBLE: i->visible = v > 0.5; break; case BV_SOLID: i->solid = v > 0.5; break;
        case BV_PERSISTENT: i->persistent = v > 0.5; break;
        case BV_ALARM: if (k < 12) i->alarm[k] = (int)floor(v + 0.5); break;
        case BV_PATH_POSITION: i->path_pos = v; break; case BV_PATH_SPEED: i->path_speed = v; break;
        case BV_PATH_SCALE: i->path_scale = v; break; case BV_PATH_ENDACTION: i->path_endaction = (int)v; break;
        default: break;  /* read only */
        }
        return 1;
    }
    switch (bv) {
    case BV_ROOM: room_goto((int)v); break;
    case BV_ROOM_SPEED: W.room_speed = (int)v; break;
    case BV_ROOM_PERSISTENT: room_persist[W.room] = v > 0.5; break;
    case BV_ROOM_W: case BV_ROOM_H: break;
    case BV_VIEW_X: W.view_x[k] = v; break; case BV_VIEW_Y: W.view_y[k] = v; break;
    case BV_VIEW_W: W.view_w[k] = v; break; case BV_VIEW_H: W.view_h[k] = v; break;
    case BV_VIEW_CURRENT: break; case BV_VIEW_VISIBLE: W.view_visible[k] = v > 0.5; break;
    case BV_VIEW_OBJECT: W.view_obj[k] = (int)v; break;
    case BV_VIEW_HBORDER: W.view_hborder[k] = v; break; case BV_VIEW_VBORDER: W.view_vborder[k] = v; break;
    case BV_VIEW_ENABLED: W.view_enabled = v > 0.5; break;
    case BV_BG_COLOR: W.bg_color = (int)v; break; case BV_BG_SHOWCOLOR: W.bg_show_color = v > 0.5; break;
    case BV_BG_VISIBLE: W.bg_visible[k] = v > 0.5; break; case BV_BG_INDEX: W.bg_index[k] = (int)v; break;
    case BV_BG_X: W.bg_x[k] = v; break; case BV_BG_Y: W.bg_y[k] = v; break;
    case BV_BG_HSPEED: W.bg_hspeed[k] = v; break; case BV_BG_VSPEED: W.bg_vspeed[k] = v; break;
    case BV_BG_ALPHA: W.bg_alpha[k] = v; break; case BV_BG_FG: W.bg_fg[k] = v > 0.5; break;
    case BV_BG_HTILED: W.bg_htiled[k] = v > 0.5; break; case BV_BG_VTILED: W.bg_vtiled[k] = v > 0.5; break;
    case BV_HEALTH: g_health = v; break; case BV_SCORE: g_score = v; break; case BV_LIVES: g_lives = v; break;
    default: break;
    }
    return 1;
}

/* ------------------------------------------------------------------ rooms */
typedef struct Saved { Inst **l; int n; int used; } Saved;
static Saved saved_rooms[512];
static int pending_room = -1;
static uint8_t tile_hidden_depth_n;
typedef struct { double depth; int hidden; double dx, dy; } TileLayer;
static TileLayer tlayers[64]; static int n_tlayers;

void room_goto(int r) {
    if (r < 0 || r >= n_rooms) { dbg("room_goto: bad room %d", r); return; }
    pending_room = r;
}

int room_order_next(int r, int dir) {
    int n = r + dir;
    if (n < 0 || n >= n_rooms) return -1;
    return n;
}

void world_tile_layer(int op, double depth, double a, double b) {
    TileLayer *t = 0;
    for (int i = 0; i < n_tlayers; i++) if (tlayers[i].depth == depth) t = &tlayers[i];
    if (!t && n_tlayers < 64) { t = &tlayers[n_tlayers++]; memset(t, 0, sizeof *t); t->depth = depth; }
    if (!t) return;
    if (op == 0) t->hidden = 1;
    else if (op == 1) t->hidden = 0;
    else { t->dx += a; t->dy += b; }
}

static void load_room(int r) {
    RoomHdr *h = room_hdr(r);
    /* room end for everyone */
    if (W.room >= 0) {
        for (int k = 0; k < n_insts; k++) event_perform(insts[k], insts[k], 7, 5);
        if (room_persist[W.room]) {
            Saved *s = &saved_rooms[W.room];
            free(s->l); s->n = 0; s->used = 1;
            s->l = malloc((n_insts + 1) * sizeof(Inst *));
            int j = 0;
            for (int k = 0; k < n_insts; k++) {
                Inst *i = insts[k];
                if (i->dead) continue;
                if (i->persistent) insts[j++] = i;
                else s->l[s->n++] = i;
            }
            n_insts = j;
            inst_gen++;
        } else {
            for (int k = 0; k < n_insts; k++) if (!insts[k]->persistent) insts[k]->dead = 1;
        }
        compact();
    }
    h = room_hdr(r);
    dbg("room -> %s", cstr_of(vcstr(h->name)));
    W.room = r; W.room_w = h->w; W.room_h = h->h; W.room_speed = h->speed;
    W.bg_color = h->bgcolor; W.bg_show_color = h->drawbg;
    n_tlayers = 0;
    RoomBg *bg = room_bgs(r);
    for (int k = 0; k < 8; k++) {
        if (k < h->nbg) {
            W.bg_visible[k] = bg[k].enabled; W.bg_fg[k] = bg[k].fg; W.bg_index[k] = bg[k].bg;
            W.bg_x[k] = bg[k].x; W.bg_y[k] = bg[k].y; W.bg_htiled[k] = bg[k].tilex; W.bg_vtiled[k] = bg[k].tiley;
        } else { W.bg_visible[k] = 0; W.bg_index[k] = -1; }
        W.bg_hspeed[k] = W.bg_vspeed[k] = 0; W.bg_alpha[k] = 1;
    }
    RoomView *v = room_views(r);
    W.view_enabled = 0;
    for (int k = 0; k < 8; k++) {
        if (k < h->nview && v[k].enabled) {
            W.view_enabled = 1; W.view_visible[k] = 1;
            W.view_x[k] = v[k].x; W.view_y[k] = v[k].y; W.view_w[k] = v[k].w; W.view_h[k] = v[k].h;
            W.view_hborder[k] = v[k].bx; W.view_vborder[k] = v[k].by; W.view_obj[k] = v[k].obj;
        } else {
            W.view_visible[k] = 0; W.view_obj[k] = -1;
            W.view_x[k] = W.view_y[k] = 0; W.view_w[k] = h->w; W.view_h[k] = h->h;
        }
    }
    Saved *s = &saved_rooms[r];
    if (room_persist[r] && s->used) {
        for (int k = 0; k < s->n; k++) {
            if (n_insts == cap_insts) { cap_insts *= 2; insts = realloc(insts, cap_insts * sizeof(Inst *)); }
            insts[n_insts++] = s->l[k];
        }
        inst_gen++;
        free(s->l); s->l = 0; s->n = 0; s->used = 0;
    } else {
        RoomInst *ri = room_insts(r);
        int first = n_insts;
        int n = h->ninst;
        /* instances keep their editor ids; skip persistent duplicates */
        for (int k = 0; k < n; k++) {
            ri = room_insts(r);
            if (objects[ri[k].obj]->persistent) {
                int dup = 0;
                for (int q = 0; q < n_insts; q++) if (!insts[q]->dead && insts[q]->obj == ri[k].obj) dup = 1;
                if (dup) continue;
            }
            Inst *i = inst_create(ri[k].x, ri[k].y, ri[k].obj, ri[k].id, 0);
            i->xscale = ri[k].sx; i->yscale = ri[k].sy; i->angle = ri[k].rot;
            i->blend = ri[k].color & 0xFFFFFF;
            i->alpha = ((ri[k].color >> 24) & 0xFF) / 255.0;
        }
        for (int k = first; k < n_insts; k++) {
            Inst *i = insts[k];
            if (i->created) continue;
            event_perform(i, i, 0, 0);
            i->created = 1;
            ri = room_insts(r);
            for (int q = 0; q < n; q++) if (ri[q].id == i->id && ri[q].ccode >= 0) {
                jmp_buf jb; vm_jmp = &jb;
                if (!setjmp(jb)) vm_run(ri[q].ccode, i, i, 0, 0, -1, 0, i->obj);
                vm_jmp = 0;
            }
        }
        if (h->ccode >= 0) {
            jmp_buf jb; vm_jmp = &jb;
            if (!setjmp(jb)) vm_run(room_hdr(r)->ccode, 0, 0, 0, 0, -1, 0, -1);
            vm_jmp = 0;
        }
    }
    static int first_room = 1;
    if (first_room) { first_room = 0; for (int k = 0; k < n_insts; k++) event_perform(insts[k], insts[k], 7, 2); }
    for (int k = 0; k < n_insts; k++) event_perform(insts[k], insts[k], 7, 4);
    compact();
}

/* ------------------------------------------------------------------ frame */
/* GameMaker "Outside Room" event (other 0): fires while the instance's box is completely outside the room */
static void outside_events(void) {
    int n = n_insts;
    for (int k = 0; k < n && k < n_insts; k++) {
        Inst *i = insts[k];
        if (i->dead || !i->active || event_find(i->obj, 7, 0) < 0) continue;
        double l, t, r, b;
        inst_bbox(i, i->x, i->y, &l, &t, &r, &b);
        if (r < 0 || b < 0 || l > W.room_w || t > W.room_h) event_perform(i, i, 7, 0);
    }
}

static void dispatch(int type, int sub) {
    int n = n_insts;
    for (int k = 0; k < n && k < n_insts; k++) {
        Inst *i = insts[k];
        if (!i->dead && i->active && obj_has_events(i->obj, type)) event_perform(i, i, type, sub);
    }
}

static void keyboard_events(int type, uint8_t *state) {
    int any = 0;
    for (int c = 0; c < 256; c++) any |= state[c];
    int n = n_insts;
    for (int k = 0; k < n && k < n_insts; k++) {
        Inst *i = insts[k];
        if (i->dead || !i->active || !obj_has_events(i->obj, type)) continue;
        /* collect distinct subs along the parent chain */
        int seen[64]; int ns = 0;
        for (int o = i->obj, g = 0; o >= 0 && g < 32; o = objects[o]->parent, g++) {
            ObjDef *od = objects[o];
            for (int e = 0; e < od->nev; e++) {
                if (od->ev[e].type != type) continue;
                int sub = od->ev[e].sub, dup = 0;
                for (int q = 0; q < ns; q++) dup |= seen[q] == sub;
                if (dup || ns >= 64) continue;
                seen[ns++] = sub;
                int fire = sub == 1 ? any : sub == 0 ? !any : (sub < 256 && state[sub]);
                if (type == 5 && sub == 0) fire = !any;
                if (fire) event_perform(i, i, type, sub);
                if (i->dead) break;
            }
        }
    }
}

static void collisions(void) {
    int n = n_insts;
    for (int k = 0; k < n && k < n_insts; k++) {
        Inst *a = insts[k];
        if (a->dead || !a->active || !obj_has_events(a->obj, 4)) continue;
        int seen[64]; int ns = 0;
        static Inst **cl; static int cl_cap;
        for (int o = a->obj, g = 0; o >= 0 && g < 32; o = objects[o]->parent, g++) {
            ObjDef *od = objects[o];
            for (int e = 0; e < od->nev; e++) {
                if (od->ev[e].type != 4) continue;
                int target = od->ev[e].sub, dup = 0;
                for (int q = 0; q < ns; q++) dup |= seen[q] == target;
                if (dup || ns >= 64) continue;
                seen[ns++] = target;
                /* the candidates, copied: the events below may change the instance list */
                int nb; Inst **ol = obj_insts(target, &nb);
                if (nb > cl_cap) { Inst **p = realloc(cl, nb * sizeof(Inst *)); if (!p) continue; cl = p; cl_cap = nb; }
                memcpy(cl, ol, nb * sizeof(Inst *));
                for (int m = 0; m < nb; m++) {
                    Inst *b = cl[m];
                    if (b == a || b->dead || !b->active) continue;
                    if (!inst_collide(a, a->x, a->y, b)) continue;
                    /* with a solid instance involved, GameMaker puts BOTH instances back where they
                       were before this step, runs the event, then moves both again by their speed
                       and puts both back if they still overlap (pushable rocks rely on this: the
                       event moves the rock and the player together) */
                    int solid = b->solid || a->solid;
                    if (solid) { a->x = a->xprev; a->y = a->yprev; b->x = b->xprev; b->y = b->yprev; }
                    event_perform(a, b, 4, target);
                    if (a->dead) break;
                    if (solid && !b->dead) {
                        a->x += a->hspeed; a->y += a->vspeed;
                        b->x += b->hspeed; b->y += b->vspeed;
                        if (inst_collide(a, a->x, a->y, b)) { a->x = a->xprev; a->y = a->yprev; b->x = b->xprev; b->y = b->yprev; }
                    }
                }
                if (a->dead) break;
            }
            if (a->dead) break;
        }
    }
}

static void motion(void) {
    for (int k = 0; k < n_insts; k++) {
        Inst *i = insts[k];
        if (i->dead || !i->active) continue;
        /* (zero tests on the bits: most instances do not move) */
        if (!dis_zero(i->friction) && !dis_zero(i->speed)) {
            double s = i->speed > 0 ? i->speed - i->friction : i->speed + i->friction;
            if ((i->speed > 0 && s < 0) || (i->speed < 0 && s > 0)) s = 0;
            i->speed = s; inst_set_hv(i);
        }
        if (!dis_zero(i->gravity)) {
            double d = i->gravdir * M_PI / 180;
            i->hspeed += i->gravity * cos(d);
            i->vspeed -= i->gravity * sin(d);
            inst_set_speed(i);
        }
        extern void path_step(Inst *i);
        if (i->path >= 0) path_step(i);
        if (!dis_zero(i->hspeed)) i->x += i->hspeed;
        if (!dis_zero(i->vspeed)) i->y += i->vspeed;
    }
}

static void animate(void) {
    for (int k = 0; k < n_insts; k++) {
        Inst *i = insts[k];
        if (i->dead || !i->active) continue;
        int n = sprite_count(i->sprite);
        i->image_index += i->image_speed;
        if (n > 0 && (i->image_index >= n || i->image_index < 0)) {
            if (i->image_index >= n) i->image_index -= n; else i->image_index += n;
            event_perform(i, i, 7, 7);
        }
    }
}

/* world position of the object the first view follows (the player), if any */
int view_target(double *x, double *y) {
    if (!W.view_enabled || W.view_obj[0] < 0) return 0;
    for (int k = 0; k < n_insts; k++) if (!insts[k]->dead && inst_is(insts[k], W.view_obj[0])) { *x = insts[k]->x; *y = insts[k]->y; return 1; }
    return 0;
}

static void update_view(void) {
    for (int v = 0; v < 8; v++) {
        if (!W.view_visible[v] || W.view_obj[v] < 0) continue;
        Inst *t = 0;
        int o = W.view_obj[v];
        for (int k = 0; k < n_insts; k++) if (!insts[k]->dead && inst_is(insts[k], o)) { t = insts[k]; break; }
        if (!t) continue;
        double hb = W.view_hborder[v], vb = W.view_vborder[v];
        double x = W.view_x[v], y = W.view_y[v], w = W.view_w[v], h = W.view_h[v];
        if (2 * hb >= w) x = t->x - w / 2;
        else if (t->x - hb < x) x = t->x - hb;
        else if (t->x + hb > x + w) x = t->x + hb - w;
        if (2 * vb >= h) y = t->y - h / 2;
        else if (t->y - vb < y) y = t->y - vb;
        else if (t->y + vb > y + h) y = t->y + vb - h;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x + w > W.room_w) x = W.room_w - w;
        if (y + h > W.room_h) y = W.room_h - h;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        W.view_x[v] = floor(x); W.view_y[v] = floor(y);
    }
}

/* draw list, sorted by depth (deepest first).  The depth is turned into an integer key with the
   same order, because comparing doubles is a software routine on the DS and a big room sorts
   hundreds of items every frame. */
typedef struct { uint64_t key; int kind; int idx; } DItem;
static inline uint64_t depth_key(double d) {
    union { double d; uint64_t u; } c; c.d = d;
    if (c.u == 0x8000000000000000ull) c.u = 0;   /* -0 sorts with 0 */
    return c.u >> 63 ? ~c.u : c.u | 0x8000000000000000ull;
}
static int dcmp(const void *a, const void *b) {
    const DItem *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? 1 : -1;
    if (x->kind != y->kind) return x->kind - y->kind;  /* tiles under instances at same depth */
    return x->idx - y->idx;
}
/* each room tile's bounds in whole pixels, for culling with integer compares */
typedef struct { int16_t x0, y0, x1, y1; uint8_t unit; } TileBox;   /* unit: drawn at scale 1 */
static int *tile_order;   /* the room's tiles in drawing order (deepest first, then file order) */
static RoomTile *order_t;
static int tile_cmp(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    if (order_t[x].depth != order_t[y].depth) return order_t[x].depth < order_t[y].depth ? 1 : -1;
    return x - y;
}
static TileBox *tile_box(int room, RoomTile *t, int nt) {
    static TileBox *tb; static int tb_room = -1, tb_cap;
    if (tb_room == room) return tb;
    if (nt > tb_cap) {
        TileBox *p = realloc(tb, nt * sizeof(TileBox)); int *o = realloc(tile_order, nt * sizeof(int));
        if (p) tb = p;
        if (o) tile_order = o;
        if (!p || !o) { tb_room = -1; return 0; }
        tb_cap = nt;
    }
    for (int k = 0; k < nt; k++) tile_order[k] = k;
    order_t = t; qsort(tile_order, nt, sizeof(int), tile_cmp);
    for (int k = 0; k < nt; k++) {
        double xa = t[k].x, xb = t[k].x + t[k].w * t[k].xs, ya = t[k].y, yb = t[k].y + t[k].h * t[k].ys;
        if (xb < xa) { double s = xa; xa = xb; xb = s; }
        if (yb < ya) { double s = ya; ya = yb; yb = s; }
        tb[k].x0 = (int16_t)floor(xa); tb[k].x1 = (int16_t)ceil(xb);
        tb[k].y0 = (int16_t)floor(ya); tb[k].y1 = (int16_t)ceil(yb);
        tb[k].unit = t[k].xs == 1 && t[k].ys == 1;
    }
    tb_room = room;
    return tb;
}

static double draw_y0, draw_y1;   /* world rows the screens can show this frame (see draw_world) */
static void draw_background_layer(int fg) {
    for (int k = 0; k < 8; k++) {
        if (!W.bg_visible[k] || W.bg_fg[k] != fg || W.bg_index[k] < 0) continue;
        BgDef *b = &backgrounds[W.bg_index[k]];
        double x = W.bg_x[k], y = W.bg_y[k];
        double vx = D.ox, vy = draw_y0, vw = SCREEN_W / D.scale, vh = draw_y1 - draw_y0;
        if (b->w <= 0 || b->h <= 0) continue;
        double x0 = x, y0 = y, x1 = x, y1 = y;
        if (W.bg_htiled[k]) { x0 = vx - fmod(fmod(vx - x, b->w) + b->w, b->w); x1 = vx + vw; }
        if (W.bg_vtiled[k]) { y0 = vy - fmod(fmod(vy - y, b->h) + b->h, b->h); y1 = vy + vh; }
        for (double yy = y0; yy <= y1; yy += b->h)
            for (double xx = x0; xx <= x1; xx += b->w)
                draw_background_ext(W.bg_index[k], xx, yy, 1, 1, 0xFFFFFF, W.bg_alpha[k]);
    }
}

void draw_self_inst(Inst *i) {
    if (i->sprite >= 0)
        draw_sprite_ext(i->sprite, dfloor_i(i->image_index), i->x, i->y, i->xscale, i->yscale, i->angle, i->blend, i->alpha);
}

static DItem *dl; static int dl_cap;
static int name_idealborder = -2, obj_uborder_id = -2, split_room = -1;
/* Battle split line, taken from the game's own data: the outer top edge of the battle box frame,
   i.e. global.idealborder[2] (box top set by SCR_BORDERSETUP) minus the height of obj_uborder's
   sprite (the frame thickness).  Latched once per battle so the screens do not jump while the
   box animates; anything drawn across it simply continues on the other screen. */
static double battle_split_world(void) {
    if (name_idealborder == -2) {
        name_idealborder = -1;
        for (int i = 0; i < n_names; i++) if (!strcmp(names[i], "idealborder")) name_idealborder = i;
        obj_uborder_id = asset_find("obj_uborder");
    }
    double top = 250, thick = 5;
    if (name_idealborder >= 0 && globals[name_idealborder].t == VT_ARR) {
        Value *e = arr_at(globals[name_idealborder].a, 0, 2, 0);
        if (e && e->t == VT_REAL && e->r > 0) top = e->r;
    }
    if (obj_uborder_id >= 0 && objects[obj_uborder_id]->sprite >= 0) thick = sprites[objects[obj_uborder_id]->sprite]->h;
    return top - thick;
}

static void draw_world(void) {
    int v = 0;
    D.scale = W.view_enabled ? SCREEN_W / W.view_w[0] : SCREEN_W / (double)W.room_w;
    if (!W.view_enabled && W.room_w == 640) D.scale = 0.5;
    D.ox = W.view_enabled ? W.view_x[v] : 0;
    D.oy = W.view_enabled ? W.view_y[v] : 0;
    D.clip_x0 = 0; D.clip_y0 = 0; D.clip_x1 = SCREEN_W; D.clip_y1 = SCREEN_H;
    layout = 0;
    if (W.view_enabled && W.view_w[0] == 640 && W.view_h[0] == 480) {
        /* battle: show the box+buttons width (x 32..608 of 640) across 256 pixels */
        layout = 1;
#ifdef NDS
        /* DS: draw at the original art scale (the 640x480 battle view is 2x art pixels) into a
           320-wide render space; the screens show a 256-wide window of it, picked in gpu.c */
        D.scale = 0.5;
        D.ox = W.view_x[0];
        D.clip_x1 = 320;
#else
        D.scale = 256.0 / 576.0;
        D.ox = W.view_x[0] + 32;
        D.clip_x1 = 256;
#endif
        render_h = (int)ceil(480 * D.scale);
        D.clip_y1 = render_h;
        static double split_w;
        if (split_room != W.room || W.frame < 2) { split_w = battle_split_world(); split_room = W.room; }
        split_px = (int)floor((split_w - D.oy) * D.scale + 0.5);
        if (split_px < 0) split_px = 0;
        if (split_px > render_h) split_px = render_h;
    } else split_room = -1;
    /* the world rows to draw (world coordinates) */
    draw_y0 = D.oy; draw_y1 = D.oy + SCREEN_H / D.scale;
#ifdef NDS
    if (layout == 0) {
        /* DS overworld: the two screens are one 256x384 window.  It starts at the view's top row
           when the whole room fits in 384 rows, else it keeps the view's middle in the lower half
           of the top screen and shows the room below it on the bottom screen. */
        extern int gpu_ry0, gpu_ry1;
        int oy = (int)floor(D.oy), wy = oy;
        if (D.scale == 1 && W.view_enabled) {
            if (W.room_h <= 384) wy = 0;
            else { wy = oy - 30; if (wy > W.room_h - 384) wy = W.room_h - 384; if (wy < 0) wy = 0; }
            if (wy > oy) wy = oy;
        }
        gpu_ry0 = (int)((wy - D.oy) * D.scale); gpu_ry1 = gpu_ry0 + 384;
        draw_y0 = D.oy + gpu_ry0 / D.scale; draw_y1 = D.oy + gpu_ry1 / D.scale;
    }
#endif
    W.view_current = 0;
    draw_clear(W.bg_show_color ? W.bg_color : 0);
    draw_background_layer(0);
    RoomHdr *h = room_hdr(W.room);
    int nt = h->ntile;
    if (dl_cap < nt + n_insts) { dl_cap = nt + n_insts + 256; dl = realloc(dl, dl_cap * sizeof(DItem)); }
    int n = 0;
    RoomTile *t = room_tiles(W.room);
    double vx0 = D.ox, vy0 = draw_y0, vx1 = D.ox + SCREEN_W / D.scale, vy1 = draw_y1;
    TileBox *tb = n_tlayers ? 0 : tile_box(W.room, t, nt);
    if (tb) {
        /* no tile layer was moved or hidden: integer culling (a tile right on the edge may be kept) */
        int ix0 = (int)floor(vx0), iy0 = (int)floor(vy0), ix1 = (int)ceil(vx1), iy1 = (int)ceil(vy1);
        /* the tiles come out already sorted (tile_order); only the instances need sorting, then
           the two lists are merged */
        static DItem *di; static int di_cap;
        if (di_cap < n_insts) { DItem *p = realloc(di, (n_insts + 64) * sizeof(DItem)); if (p) { di = p; di_cap = n_insts + 64; } }
        int dk = 0, have = 0, nti = 0; uint64_t key = 0;
        for (int j = 0; j < nt; j++) {
            int k = tile_order[j];
            if (tb[k].x0 > ix1 || tb[k].y0 > iy1 || tb[k].x1 < ix0 || tb[k].y1 < iy0) continue;
            if (!have || t[k].depth != dk) { dk = t[k].depth; key = depth_key(dk); have = 1; }
            dl[n++] = (DItem){ key, 0, k };
        }
        if (di_cap >= n_insts) {
            for (int k = 0; k < n_insts; k++)
                if (!insts[k]->dead && insts[k]->visible && insts[k]->active) di[nti++] = (DItem){ depth_key(insts[k]->depth), 1, k };
            qsort(di, nti, sizeof(DItem), dcmp);
            /* merge from the back into dl (it has room for both) */
            int a = n - 1, b = nti - 1, w = n + nti - 1;
            while (b >= 0) dl[w--] = a >= 0 && dcmp(&dl[a], &di[b]) > 0 ? dl[a--] : di[b--];
            n += nti;
            goto sorted;
        }
    } else for (int k = 0; k < nt; k++) {
        double dx = 0, dy = 0; int hidden = 0;
        for (int q = 0; q < n_tlayers; q++) if (tlayers[q].depth == t[k].depth) { hidden = tlayers[q].hidden; dx = tlayers[q].dx; dy = tlayers[q].dy; }
        if (hidden) continue;
        double x = t[k].x + dx, y = t[k].y + dy;
        if (x > vx1 || y > vy1 || x + t[k].w * t[k].xs < vx0 || y + t[k].h * t[k].ys < vy0) continue;
        dl[n++] = (DItem){ depth_key(t[k].depth), 0, k };
    }
    for (int k = 0; k < n_insts; k++)
        if (!insts[k]->dead && insts[k]->visible && insts[k]->active) dl[n++] = (DItem){ depth_key(insts[k]->depth), 1, k };
    qsort(dl, n, sizeof(DItem), dcmp);
sorted:;
#ifdef NDS
    /* the overworld text box (obj_dialoguer, its writer and the face beside it) is drawn as its
       own group, which plat_present puts at the bottom of the bottom screen */
    extern int gpu_bottom, gpu_dialog;
    static int menu_obj = -2, dlg_obj, writer_obj, face_obj;
    if (menu_obj == -2) {
        menu_obj = asset_find("obj_overworldcontroller"); dlg_obj = asset_find("obj_dialoguer");
        writer_obj = asset_find("obj_base_writer"); face_obj = asset_find("obj_face");
    }
    int dlg_on = 0;
    if (layout == 0 && dlg_obj >= 0) obj_insts(dlg_obj, &dlg_on);
    /* tiles at 1:1 on a whole-pixel view go through the renderer's integer path */
    int tile_fast = tb && D.scale == 1 && D.ox == (int)D.ox && D.oy == (int)D.oy, tox = (int)D.ox, toy = (int)D.oy;
    void gpu_tile(const TPage *tp, int l, int t, int w, int h, int X, int Y);
#endif
    /* remember instance pointers: draw events may create/destroy */
    for (int k = 0; k < n; k++) {
        if (dl[k].kind == 0) {
#ifdef NDS
            if (tile_fast && tb[dl[k].idx].unit) {
                RoomTile *tt = &room_tiles(W.room)[dl[k].idx];
                gpu_tile(&backgrounds[tt->bg].t, tt->sx, tt->sy, tt->w, tt->h, tt->x - tox, tt->y - toy);
                continue;
            }
#endif
            RoomTile *tt = &room_tiles(W.room)[dl[k].idx];
            double dx = 0, dy = 0;
            for (int q = 0; q < n_tlayers; q++) if (tlayers[q].depth == tt->depth) { dx = tlayers[q].dx; dy = tlayers[q].dy; }
            BgDef *b = &backgrounds[tt->bg];
            draw_image(&b->t, tt->x + dx, tt->y + dy, tt->xs, tt->ys, 0, 0xFFFFFF, 1, tt->sx, tt->sy, tt->w, tt->h);
        } else {
            Inst *i = insts[dl[k].idx];
            if (i->dead) continue;
#ifdef NDS
            gpu_bottom = menu_obj >= 0 && obj_is(i->obj, menu_obj);
            gpu_dialog = dlg_on && (obj_is(i->obj, dlg_obj) || (writer_obj >= 0 && obj_is(i->obj, writer_obj)) ||
                                    (face_obj >= 0 && obj_is(i->obj, face_obj)));
#endif
#ifdef NDS
            /* expensive draw events (the text writer) whose instance state is unchanged since last
               frame reuse last frame's polygons instead of running again */
            uint32_t sig = dcache_sig(i);
            if (!dcache_replay(i, sig)) {
                extern uint32_t vm_icount;
                int mark = gpu_mark(); uint32_t ic = vm_icount;
                if (!event_perform(i, i, 8, 0)) draw_self_inst(i);
                dcache_store(i, sig, mark, vm_icount - ic);
            }
            gpu_bottom = gpu_dialog = 0;
#else
            if (!event_perform(i, i, 8, 0)) draw_self_inst(i);
#endif
        }
    }
    draw_background_layer(1);
    /* draw GUI events (64) */
    for (int k = 0; k < n_insts; k++) if (!insts[k]->dead && insts[k]->visible) event_perform(insts[k], insts[k], 8, 64);
}

void vm_reset_stack(void);

void world_init(void) {
    vm_init();
    W.room = -1;
    W.last_inst_id = 110000;
    D.alpha = 1; D.color = 0; D.font = -1; D.scale = 1;
    load_room(0);
}

uint32_t prof[PF_N];
void world_frame(void) {
    uint32_t t0 = plat_ticks();
    W.frame++;
    for (int k = 0; k < n_insts; k++) { insts[k]->xprev = insts[k]->x; insts[k]->yprev = insts[k]->y; }
    dispatch(3, 1);
    /* alarms */
    int n = n_insts;
    for (int k = 0; k < n && k < n_insts; k++) {
        Inst *i = insts[k];
        if (i->dead || !i->active) continue;
        for (int a = 0; a < 12; a++) {
            if (i->alarm[a] > 0) {
                if (--i->alarm[a] == 0) {
                    i->alarm[a] = -1;
                    event_perform(i, i, 2, a);
                    if (i->dead) break;
                }
            }
        }
    }
    keyboard_events(5, key_down);
    keyboard_events(9, key_pressed);
    keyboard_events(10, key_released);
    dispatch(3, 0);
    motion();
    collisions();
    outside_events();
    dispatch(3, 2);
    animate();
    compact();
    update_view();
    uint32_t t1 = plat_ticks();
    draw_world();
    uint32_t t2 = plat_ticks();
    prof[PF_LOGIC] += t1 - t0; prof[PF_DRAW] += t2 - t1;
    for (int k = 0; k < 8; k++) { W.bg_x[k] += W.bg_hspeed[k]; W.bg_y[k] += W.bg_vspeed[k]; }
    compact();
    if (pending_room >= 0) {
        int r = pending_room;
        pending_room = -1;
        load_room(r);
    }
    if (W.game_restart) {
        W.game_restart = 0;
        for (int k = 0; k < n_insts; k++) insts[k]->dead = 1;
        compact();
        W.room = -1;
        for (int k = 0; k < n_names; k++) { vunref(globals[k]); globals[k] = vundef(); }
        load_room(0);
    }
}

/* ------------------------------------------------------------------ input */
/* test routes (tests/route_*.txt, the DS autoplay build): a button word with bit 31 set is a
   command instead: 0x80000000 | object << 12 | group starts battle `group` the way the game's
   encounter objects do (global.battlegroup = group; instance_create(0, 0, object)).
   With bits 31 and 30 set it is 0xC0000000 | op << 24 | arg, to jump to a scene:
     op 0: global.plot = arg       op 1: room_goto(arg)
     op 2: player x = arg          op 3: player y = arg
     op 4: instance_create(player x, player y, arg) */
static Inst *route_player(void) {
    static int pl = -2;
    if (pl == -2) pl = asset_find("obj_mainchara");
    for (int k = 0; k < n_insts; k++) if (!insts[k]->dead && insts[k]->obj == pl) return insts[k];
    return 0;
}
static void route_command(uint32_t b) {
    static uint32_t done;
    if (b == done) return;
    done = b;
    if (b & 0x40000000u) {
        int op = (b >> 24) & 0x3F, arg = b & 0xFFFFFF;
        Inst *p = route_player();
        if (op == 0) { for (int k = 0; k < n_names; k++) if (!strcmp(names[k], "plot")) { vunref(globals[k]); globals[k] = vreal(arg); } }
        else if (op == 1) room_goto(arg);
        else if (op == 2 && p) p->x = p->xprev = arg;
        else if (op == 3 && p) p->y = p->yprev = arg;
        else if (op == 4 && p && arg < n_objects) inst_create(p->x, p->y, arg, 0, 1);
        dbg("route: op %d arg %d", op, arg);
        return;
    }
    int group = b & 0xFFF, obj = (b >> 12) & 0x7FFFF;
    for (int k = 0; k < n_names; k++)
        if (!strcmp(names[k], "battlegroup")) { vunref(globals[k]); globals[k] = vreal(group); }
    if (obj < n_objects) inst_create(0, 0, obj, 0, 1);
    dbg("route: battle group %d via object %d", group, obj);
}

void input_update(uint32_t b) {
    static uint8_t prev[256];
    uint8_t now[256] = { 0 };
    if (b & 0x80000000u) { route_command(b); b = 0; }
    if (b & BTN_LEFT) now[37] = 1;
    if (b & BTN_UP) now[38] = 1;
    if (b & BTN_RIGHT) now[39] = 1;
    if (b & BTN_DOWN) now[40] = 1;
    if (b & BTN_A) { now['Z'] = 1; now[13] = 1; }
    if (b & BTN_B) { now['X'] = 1; now[16] = 1; }
    if (b & (BTN_X | BTN_Y)) { now['C'] = 1; now[17] = 1; }
    for (int i = 0; i < 256; i++) {
        key_down[i] = now[i];
        key_pressed[i] = now[i] && !prev[i];
        key_released[i] = !now[i] && prev[i];
        prev[i] = now[i];
    }
}
