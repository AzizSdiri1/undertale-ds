/* GameMaker 1.4 (bytecode 16) runtime for Nintendo DS (and a Linux host build for testing). */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdio.h>

#define SCREEN_W 320
#define SCREEN_H 240

/* ------------------------------------------------------------------ values */
enum { VT_REAL, VT_STR, VT_ARR, VT_UNDEF, VT_CSTR };

typedef struct Str { int rc; int len; uint32_t hash; char s[]; } Str;
typedef struct Arr Arr;
typedef struct Value {
    uint8_t t;
    union { double r; Str *s; Arr *a; int ci; };
} Value;
typedef struct Row { int n, cap; Value *v; } Row;
struct Arr { int rc; int nrows; Row *rows; uint32_t ver; };   /* ver: bumped on element writes */

static inline Value vreal(double d) { Value v; v.t = VT_REAL; v.r = d; return v; }
static inline Value vundef(void) { Value v; v.t = VT_UNDEF; v.r = 0; return v; }
Value vstr(Str *s);             /* takes ownership of one reference */
Value vstrc(const char *s);     /* copies */
Value vstrn(const char *s, int n);
Value vcstr(int idx);
Str *str_new(const char *s, int n);
Str *str_of(Value v);           /* borrowed; constant strings are cached forever */
const char *cstr_of(Value v);   /* NUL terminated, borrowed */
int str_len(Value v);
uint32_t vhash(Value v);
double vnum(Value v);
int vint(Value v);
int vtrue(Value v);
int vstrq(Value v);
int veq(Value a, Value b);
int vcmp(Value a, Value b);     /* -1,0,1 */
Value vtostr(Value v);          /* GM string() */
uint32_t fnv(const char *s, int n);

Arr *arr_new(void);
Value *arr_at(Arr *a, int row, int col, int create);
Arr *arr_clone(Arr *a);
void arr_unref(Arr *a);
/* Tests on doubles with integer operations on their bits: on the DS every double operation (even
   a compare) is a software routine, and the hot drawing paths mostly see whole numbers. */
static inline uint64_t dbits(double d) { union { double d; uint64_t u; } c; c.d = d; return c.u; }
static inline int dis_zero(double d) { return (dbits(d) << 1) == 0; }
static inline int dis_one(double d) { return dbits(d) == 0x3FF0000000000000ull; }
/* d as an int when it is a whole number below 2^30 in size; 0 otherwise */
static inline int dint(double d, int *out) {
    uint64_t u = dbits(d);
    if ((u << 1) == 0) { *out = 0; return 1; }
    int e = (int)((u >> 52) & 0x7FF) - 1023;
    if (e < 0 || e > 29) return 0;
    uint64_t m = (u & 0xFFFFFFFFFFFFFull) | (1ull << 52);
    if (m & ((1ull << (52 - e)) - 1)) return 0;
    int v = (int)(m >> (52 - e));
    *out = u >> 63 ? -v : v;
    return 1;
}
double floor(double);
static inline int dfloor_i(double d) { int v; return dint(d, &v) ? v : (int)floor(d); }
/* reference counting: plain numbers (the common case) cost nothing */
static inline void vref(Value v) { if (v.t == VT_STR) v.s->rc++; else if (v.t == VT_ARR) v.a->rc++; }
static inline void vunref(Value v) {
    if (v.t == VT_STR) { if (--v.s->rc == 0) free(v.s); }
    else if (v.t == VT_ARR) arr_unref(v.a);
}
/* hot interpreter code goes to the DS's ITCM (fast on-chip memory) */
#ifdef NDS
#define HOT __attribute__((section(".itcm"), long_call, noinline))
#else
#define HOT
#endif

/* ds_map */
int map_create(void);
void map_destroy(int m);
void map_set(int m, Value k, Value v);   /* copies */
int map_add(int m, Value k, Value v);    /* 0 if exists */
Value map_get(int m, Value k);           /* borrowed */
void map_delete(int m, Value k);
int map_exists(int m);
int map_create_textmap(void);
void gpu_init(void); void gpu_window(int *cx, int *cy);
void gpu_publish(void);                 /* the frame is done: show it (see gpu.c) */
void gpu_submit_shown(int scr);         /* vblank interrupt: send the shown frame for one screen */
void gpu_window_dialog(int *cx, int *cy);
int gpu_has_bottom(void);
struct Inst;
int dcache_replay(struct Inst *i, uint32_t sig); void dcache_store(struct Inst *i, uint32_t sig, int mark, uint32_t cost);
uint32_t dcache_sig(struct Inst *i); int gpu_mark(void); void dcache_free(struct Inst *i); void gpu_window_bottom(int *cx, int *cy); void gpu_end_frame(void); int gpu_cmds(void);  /* -1 if textmap.bin is missing */

/* ------------------------------------------------------------------ data files */
typedef struct { int gfx, tx, ty, w, h, bw, bh; } TPage;
typedef struct {
    int name, w, h, ox, oy, ml, mr, mt, mb, bboxmode, sepmasks, nmasks, maskoff, nframes;
    TPage f[];
} SpriteDef;
typedef struct { int name, w, h; TPage t; } BgDef;
typedef struct { uint16_t ch, x, y, w, h; int16_t shift, off; uint16_t pad; } Glyph;
typedef struct { int name, size, first, last; TPage t; int nglyphs; Glyph g[]; } FontDef;
typedef struct { int type, sub, code; } EvRec;
typedef struct {
    int name, sprite, visible, solid, depth, persistent, parent, mask, nev;
    EvRec ev[];
} ObjDef;
typedef struct { int enabled, fg, bg, x, y, tilex, tiley, stretch; } RoomBg;
typedef struct { int enabled, x, y, w, h, bx, by, obj; } RoomView;
typedef struct { int x, y, obj, id, ccode; float sx, sy, rot; uint32_t color; } RoomInst;
typedef struct { int x, y, bg, sx, sy, w, h, depth; float xs, ys; } RoomTile;
typedef struct {
    int name, w, h, speed, bgcolor, drawbg, ccode, nbg, nview, ninst, ntile;
} RoomHdr;
typedef struct { int name, flags; float volume; } SoundDef;

extern int n_sprites, n_objects, n_rooms, n_backgrounds, n_fonts, n_sounds, n_names, n_codes, n_scripts, n_strings;
extern SpriteDef **sprites;
extern ObjDef **objects;
extern BgDef *backgrounds;
extern FontDef **fonts;
extern SoundDef *sounds;
extern uint8_t **room_data;  /* RoomHdr followed by arrays */
extern char **names;
extern int *script_code;
typedef struct { int off, len, locals, name; } CodeEnt;
extern CodeEnt *codes;

void data_init(const char *dir);
const uint32_t *code_get(int id);   /* bytecode words; stays valid while pinned */
void code_pin(int id, int d);
const char *string_get(int idx, int *len);
uint32_t string_hash(int idx);
int string_find(const char *s);     /* constant table index or -1 (linear, slow: init only) */
const uint16_t *gfx_get(const TPage *t);
/* pixels of the rectangle (u0,v0,w,h) of a page item, w*h <= 128*128; *stride is set to the row
   length.  Big pictures are read straight from the file instead of being cached whole. */
const uint16_t *gfx_rect(const TPage *t, int u0, int v0, int w, int h, int *stride);
void gfx_flush(void);  /* rgb555|alpha pixels, w*h */
const uint8_t *mask_get(int spr, int frame);
int asset_find(const char *name);   /* resolves a resource name to its index (any type) */
const char *data_dir(void);

uint8_t *room_load(int r);
static inline RoomHdr *room_hdr(int r) { return (RoomHdr *)room_load(r); }
static inline RoomBg *room_bgs(int r) { return (RoomBg *)(room_hdr(r) + 1); }
static inline RoomView *room_views(int r) { return (RoomView *)(room_bgs(r) + room_hdr(r)->nbg); }
static inline RoomInst *room_insts(int r) { return (RoomInst *)(room_views(r) + room_hdr(r)->nview); }
static inline RoomTile *room_tiles(int r) { return (RoomTile *)(room_insts(r) + room_hdr(r)->ninst); }

/* ------------------------------------------------------------------ instances */
typedef struct VarSlot { int key; Value v; } VarSlot;
typedef struct VarMap { int n, cap; VarSlot *s; } VarMap;
Value *varmap_get(VarMap *m, int key, int create);
void varmap_free(VarMap *m);

typedef struct Inst {
    int id, obj;
    uint8_t active, dead, visible, solid, persistent, created;
    double x, y, xprev, yprev, xstart, ystart;
    double hspeed, vspeed, speed, direction, friction, gravity, gravdir;
    double image_index, image_speed, xscale, yscale, angle, alpha;
    int blend, sprite, mask;
    double depth;
    int alarm[12];
    int path, path_endaction; double path_pos, path_speed, path_scale, path_x, path_y, path_posprev;
    VarMap vars;
    void *dcache;   /* DS: cached drawing of an expensive draw event (gpu.c) */
} Inst;

extern Inst **insts;
extern int n_insts;
Inst *inst_find(int id);
Inst *inst_create(double x, double y, int obj, int id, int run_create);
void inst_destroy(Inst *i, int run_event);
int obj_is(int obj, int parent);          /* obj == parent or descends from it */
int inst_is(Inst *i, int target);         /* target: object index or instance id */
extern uint32_t inst_gen;                 /* changes whenever instances come, go or change object */
Inst **obj_insts(int obj, int *count);    /* live instances of an object (see world.c) */
void inst_set_speed(Inst *i);             /* from hspeed/vspeed -> speed/direction */
void inst_set_hv(Inst *i);                /* from speed/direction -> hspeed/vspeed */
void inst_bbox(Inst *i, double x, double y, double *l, double *t, double *r, double *b);
int inst_collide(Inst *a, double ax, double ay, Inst *b);
int inst_point(Inst *a, double px, double py);
int inst_rect(Inst *a, double x1, double y1, double x2, double y2);
int event_perform(Inst *i, Inst *other, int type, int sub);
int event_find(int obj, int type, int sub);
int sprite_count(int spr);

/* ------------------------------------------------------------------ world */
typedef struct {
    int room, room_next, room_w, room_h, room_speed;
    int view_enabled;
    double view_x[8], view_y[8], view_w[8], view_h[8], view_hborder[8], view_vborder[8];
    int view_obj[8], view_visible[8], view_current;
    int bg_color, bg_show_color;
    int bg_visible[8], bg_index[8], bg_fg[8], bg_htiled[8], bg_vtiled[8];
    double bg_x[8], bg_y[8], bg_hspeed[8], bg_vspeed[8], bg_alpha[8];
    int game_end, game_restart;
    int last_inst_id;
    uint32_t frame;
} World;
extern World W;
extern Value *globals;  /* indexed by name id */
void world_init(void);
void world_frame(void);
void room_goto(int r);
int room_order_next(int r, int dir);
void world_tile_layer(int op, double depth, double a, double b);

/* ------------------------------------------------------------------ vm */
typedef struct Frame {
    Inst *self, *other;
    Value *args; int argc;
    VarMap locals;
    int ev_type, ev_sub, ev_obj;
} Frame;
extern Frame *cur_frame;
Value vm_run(int code, Inst *self, Inst *other, Value *args, int argc, int ev_type, int ev_sub, int ev_obj);
Value script_call(int script, Inst *self, Inst *other, Value *args, int argc);
void vm_error(const char *fmt, ...);

/* builtin variables */
int bvar_lookup(const char *name);
int bvar_get(int bv, Inst *self, int idx, Value *out);
int bvar_set(int bv, Inst *self, int idx, Value v);

typedef Value (*BuiltinFn)(Inst *self, Inst *other, Value *a, int n);
BuiltinFn builtin_lookup(const char *name);

/* ------------------------------------------------------------------ input */
enum { K_LEFT = 37, K_UP, K_RIGHT, K_DOWN };
extern uint8_t key_down[256], key_pressed[256], key_released[256];
void input_update(uint32_t buttons);  /* platform button bits -> GM keys */
enum { BTN_A = 1, BTN_B = 2, BTN_X = 4, BTN_Y = 8, BTN_L = 16, BTN_R = 32, BTN_START = 64, BTN_SELECT = 128,
       BTN_LEFT = 256, BTN_RIGHT = 512, BTN_UP = 1024, BTN_DOWN = 2048 };

/* ------------------------------------------------------------------ drawing */
extern uint16_t *fb;  /* SCREEN_W*SCREEN_H, rgb555 */
typedef struct {
    int color, font, halign, valign;
    double alpha;
    double scale, ox, oy;  /* world->screen: sx = (x-ox)*scale */
    int clip_x0, clip_y0, clip_x1, clip_y1;
    int skip;  /* frame skip: run draw events (game logic) but do not rasterize */
} DrawState;
extern DrawState D;
/* screen layout: 0 = overworld (DS: the view down both screens at 1:1, the text box at the bottom)
                  1 = battle    (640x480 view split across both screens at the battle box) */
extern int layout, split_px, render_h;
void compose_screens(uint16_t *top, uint16_t *bot);  /* 256x192 each */
int touch_to_world(int tx, int ty, double *wx, double *wy);
void draw_clear(int color);
void draw_image(const TPage *t, double x, double y, double xs, double ys, double rot, int color, double alpha,
                int left, int top, int w, int h);  /* sprite-local origin already subtracted by caller */
void draw_sprite_ext(int spr, int sub, double x, double y, double xs, double ys, double rot, int color, double alpha);
void draw_sprite_part_ext(int spr, int sub, int l, int t, int w, int h, double x, double y, double xs, double ys, int color, double alpha);
void draw_background_ext(int bg, double x, double y, double xs, double ys, int color, double alpha);
void draw_rect(double x1, double y1, double x2, double y2, int color, double alpha, int outline);
void draw_line_w(double x1, double y1, double x2, double y2, double w, int color, double alpha);
void draw_circle(double x, double y, double r, int color, double alpha, int outline);
void draw_triangle(double x1, double y1, double x2, double y2, double x3, double y3, int color, double alpha, int outline);
void draw_text(double x, double y, const char *s, double xs, double ys, double ang, int col, double alpha, int sep, int w);
double text_width(const char *s);
double text_height(const char *s);

/* ------------------------------------------------------------------ audio / platform */
void plat_init(void);
uint32_t plat_buttons(void);
void plat_present(void);       /* show fb and wait for next frame */
uint32_t plat_ms(void);
int plat_quit(void);
void snd_init(void);
int snd_play(int sound, int loop, double prio);   /* returns instance handle */
void snd_stop(int h);
void snd_stop_all(void);
int snd_playing(int h);
void snd_gain(int h, double g, int ms);
void snd_pitch(int h, double p);
void snd_pause(int h, int pause);
double snd_get_gain(int h);
double snd_get_pitch(int h);
double snd_get_pos(int h);
void snd_set_pos(int h, double pos);
void snd_update(void);
FILE *save_open(const char *name, const char *mode);
int save_delete(const char *name);
int save_rename(const char *a, const char *b);

void dbg(const char *fmt, ...);
/* profiling: hardware ticks (33.5 MHz on DS) */
uint32_t plat_ticks(void);
enum { PF_LOGIC, PF_DRAW, PF_COMPOSE, PF_AUDIO, PF_IO, PF_NATIVE, PF_GPU, PF_N };
extern uint32_t prof[PF_N];
