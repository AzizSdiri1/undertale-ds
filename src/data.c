#include "rt.h"
#include <stdlib.h>
#include <string.h>

#ifdef NDS
/* pictures are only kept to upload them to VRAM (big ones are read tile by tile, see gfx_rect),
   so this can stay small next to the compiled game code */
#define GFX_BUDGET (384 * 1024)
/* bytecode of the code entries that are not compiled (build/aot_ds); the largest, SCR_TEXT, is 146 KB */
#define CODE_BUDGET (320 * 1024)
#define CSTR_BUDGET (128 * 1024)
#else
#define GFX_BUDGET (64 * 1024 * 1024)
#define CODE_BUDGET (64 * 1024 * 1024)
#define CSTR_BUDGET (16 * 1024 * 1024)
#endif

int n_sprites, n_objects, n_rooms, n_backgrounds, n_fonts, n_sounds, n_names, n_codes, n_scripts, n_strings;
SpriteDef **sprites;
ObjDef **objects;
BgDef *backgrounds;
FontDef **fonts;
SoundDef *sounds;
uint8_t **room_data;
char **names;
int *script_code;
CodeEnt *codes;

static char ddir[256];
const char *data_dir(void) { return ddir; }

static FILE *f_code, *f_gfx, *f_str, *f_mask;
static int code_base, str_tab_off, str_hash_off, str_data_off;

static void *xmalloc(size_t n) {
    void *p = malloc(n);
    if (!p && n) { vm_error("out of memory (%u bytes)", (unsigned)n); }
    return p;
}

static uint8_t *load_file(const char *name, int *len) {
    char path[300];
    snprintf(path, sizeof path, "%s/%s", ddir, name);
    FILE *f = fopen(path, "rb");
    if (!f) vm_error("missing data file %s", path);
    fseek(f, 0, SEEK_END);
    int n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = xmalloc(n + 4);
    if (fread(b, 1, n, f) != (size_t)n) vm_error("read error %s", path);
    fclose(f);
    if (len) *len = n;
    return b;
}

static FILE *open_data(const char *name) {
    char path[300];
    snprintf(path, sizeof path, "%s/%s", ddir, name);
    FILE *f = fopen(path, "rb");
    if (!f) vm_error("missing data file %s", path);
    return f;
}

static void rd(FILE *f, long off, void *dst, int n) {
    uint32_t t = plat_ticks();
    fseek(f, off, SEEK_SET);
    if (fread(dst, 1, n, f) != (size_t)n) vm_error("short read at %ld", off);
    prof[PF_IO] += plat_ticks() - t;
}

/* ---------------------------------------------------------------- block cache for strings.bin */
#define BLK 2048
#define NBLK 48
static struct { int blk; uint32_t use; uint8_t d[BLK]; } sblk[NBLK];
static uint32_t sclock;
static int sb_last = -1;
static const uint8_t *sb_get(long off) {
    int b = off / BLK, lru = 0;
    if (sb_last >= 0 && sblk[sb_last].blk == b) return sblk[sb_last].d + off % BLK;   /* same block as last time */
    for (int i = 0; i < NBLK; i++) {
        if (sblk[i].blk == b) { sblk[i].use = ++sclock; sb_last = i; return sblk[i].d + off % BLK; }
        if (sblk[i].use < sblk[lru].use) lru = i;
    }
    uint32_t t = plat_ticks();
    fseek(f_str, (long)b * BLK, SEEK_SET);
    size_t got = fread(sblk[lru].d, 1, BLK, f_str);
    prof[PF_IO] += plat_ticks() - t;
    (void)got;
    sblk[lru].blk = b;
    sblk[lru].use = ++sclock;
    sb_last = lru;
    return sblk[lru].d + off % BLK;
}
static uint32_t sb_u32(long off) { uint32_t v; memcpy(&v, sb_get(off), 4); return v; }

/* string hashes are looked up constantly (string compares, map keys): small direct-mapped cache */
#define SH_N 2048
static struct { int idx; uint32_t h; } sh_cache[SH_N];
uint32_t string_hash(int idx) {
    unsigned k = (unsigned)idx & (SH_N - 1);
    if (sh_cache[k].idx == idx + 1) return sh_cache[k].h;
    uint32_t h = sb_u32(str_hash_off + idx * 4);
    sh_cache[k].idx = idx + 1; sh_cache[k].h = h;
    return h;
}

/* constant strings are materialised into a cache */
typedef struct CS { int idx; uint32_t use; int len; char *s; } CS;
static CS *cs_tab;  /* open addressing */
static int cs_cap = 4096, cs_n, cs_bytes;
const char *string_get(int idx, int *len) {
    uint32_t h = (uint32_t)idx * 2654435761u;
    int i = h & (cs_cap - 1);
    while (cs_tab[i].s) {
        if (cs_tab[i].idx == idx) { cs_tab[i].use = W.frame; if (len) *len = cs_tab[i].len; return cs_tab[i].s; }
        i = (i + 1) & (cs_cap - 1);
    }
    long off = str_data_off + sb_u32(str_tab_off + idx * 4);
    int n = sb_u32(off);
    char *s = xmalloc(n + 1);
    long p = off + 4;
    int got = 0;
    while (got < n) {
        int chunk = BLK - (p + got) % BLK;
        if (chunk > n - got) chunk = n - got;
        memcpy(s + got, sb_get(p + got), chunk);
        got += chunk;
    }
    s[n] = 0;
    if (cs_n * 2 > cs_cap || cs_bytes > CSTR_BUDGET) {
        /* rebuild: drop entries not used this frame (when over budget), grow if needed */
        CS *old = cs_tab; int oc = cs_cap;
        if (cs_n * 2 > cs_cap && cs_bytes <= CSTR_BUDGET) cs_cap *= 2;
        cs_tab = calloc(cs_cap, sizeof(CS));
        cs_n = 0; cs_bytes = 0;
        for (int k = 0; k < oc; k++) {
            if (!old[k].s) continue;
            if (cs_bytes > CSTR_BUDGET / 2 && old[k].use + 2 < W.frame) { free(old[k].s); continue; }
            int j = ((uint32_t)old[k].idx * 2654435761u) & (cs_cap - 1);
            while (cs_tab[j].s) j = (j + 1) & (cs_cap - 1);
            cs_tab[j] = old[k]; cs_n++; cs_bytes += old[k].len + 16;
        }
        free(old);
        i = h & (cs_cap - 1);
        while (cs_tab[i].s) i = (i + 1) & (cs_cap - 1);
    }
    cs_tab[i].idx = idx; cs_tab[i].s = s; cs_tab[i].len = n; cs_tab[i].use = W.frame;
    cs_n++; cs_bytes += n + 16;
    if (len) *len = n;
    return s;
}

int string_find(const char *s) {
    int n = strlen(s);
    uint32_t h = fnv(s, n);
    for (int i = 0; i < n_strings; i++)
        if (string_hash(i) == h) {
            int l; const char *t = string_get(i, &l);
            if (l == n && !memcmp(s, t, n)) return i;
        }
    return -1;
}

/* ---------------------------------------------------------------- code cache */
static uint32_t **code_ptr;
static int *code_pins;
static uint32_t *code_use;
static int code_bytes;
static uint32_t code_clock;
void code_pin(int id, int d) { code_pins[id] += d; }
const uint32_t *code_get(int id) {
    if (id < 0 || id >= n_codes) vm_error("bad code id %d", id);
    code_use[id] = ++code_clock;
    if (code_ptr[id]) return code_ptr[id];
    int len = codes[id].len;
    while (code_bytes + len > CODE_BUDGET) {
        int best = -1;
        for (int i = 0; i < n_codes; i++)
            if (code_ptr[i] && !code_pins[i] && (best < 0 || code_use[i] < code_use[best])) best = i;
        if (best < 0) break;
        free(code_ptr[best]); code_ptr[best] = 0; code_bytes -= codes[best].len;
    }
    code_ptr[id] = malloc(len + 4);
    if (!code_ptr[id]) {
        extern void gfx_flush(void);
        gfx_flush();
        for (int i = 0; i < n_codes; i++)
            if (code_ptr[i] && !code_pins[i]) { free(code_ptr[i]); code_ptr[i] = 0; code_bytes -= codes[i].len; }
        code_ptr[id] = xmalloc(len + 4);
    }
    rd(f_code, code_base + codes[id].off, code_ptr[id], len);
    code_bytes += len;
    return code_ptr[id];
}

/* ---------------------------------------------------------------- gfx cache */
typedef struct GC { int off; uint32_t use; int bytes; uint16_t *px; } GC;
static GC *gc_tab;
static int gc_cap = 2048, gc_n, gc_bytes;
static void gc_insert(GC e) {
    int i = ((uint32_t)e.off * 2654435761u) & (gc_cap - 1);
    while (gc_tab[i].px) i = (i + 1) & (gc_cap - 1);
    gc_tab[i] = e; gc_n++; gc_bytes += e.bytes;
}
/* drop every cached picture not drawn this frame (used when memory runs out) */
void gfx_flush(void) {
    /* allocates nothing: it runs when memory has run out (see the DS's __wrap_malloc) */
    static GC keep[256];
    int nk = 0;
    for (int k = 0; k < gc_cap; k++)
        if (gc_tab[k].px && gc_tab[k].use == W.frame) { if (nk == 256) return; keep[nk++] = gc_tab[k]; }
    for (int k = 0; k < gc_cap; k++)
        if (gc_tab[k].px && gc_tab[k].use != W.frame) free(gc_tab[k].px);
    memset(gc_tab, 0, gc_cap * sizeof(GC)); gc_n = 0; gc_bytes = 0;
    for (int i = 0; i < nk; i++) gc_insert(keep[i]);
}
/* drop the bytecode of every code entry that is not running */
void code_release(void) {
    for (int i = 0; i < n_codes; i++)
        if (code_ptr[i] && !code_pins[i]) { free(code_ptr[i]); code_ptr[i] = 0; code_bytes -= codes[i].len; }
}
const uint16_t *gfx_get(const TPage *t) {
    if (t->gfx < 0 || t->w <= 0) return 0;
    int i = ((uint32_t)t->gfx * 2654435761u) & (gc_cap - 1);
    while (gc_tab[i].px) {
        if (gc_tab[i].off == t->gfx) { gc_tab[i].use = W.frame; return gc_tab[i].px; }
        i = (i + 1) & (gc_cap - 1);
    }
    int bytes = t->w * t->h * 2;
    if (gc_bytes + bytes > GFX_BUDGET || gc_n * 2 > gc_cap) {
        GC *old = gc_tab; int oc = gc_cap;
        if (gc_n * 2 > gc_cap) gc_cap *= 2;
        gc_tab = calloc(gc_cap, sizeof(GC));
        gc_n = 0; gc_bytes = 0;
        for (int k = 0; k < oc; k++) {
            if (!old[k].px) continue;
            if (old[k].use + 1 < W.frame && (int)(gc_bytes + bytes) > GFX_BUDGET / 2) { free(old[k].px); continue; }
            gc_insert(old[k]);
        }
        /* still over budget: drop everything not used this frame */
        if (gc_bytes + bytes > GFX_BUDGET)
            for (int k = 0; k < gc_cap; k++)
                if (gc_tab[k].px && gc_tab[k].use != W.frame) { gc_bytes -= gc_tab[k].bytes; free(gc_tab[k].px); gc_tab[k].px = 0; gc_n--; }
        /* rehash after deletions */
        old = gc_tab; oc = gc_cap;
        gc_tab = calloc(gc_cap, sizeof(GC)); gc_n = 0; gc_bytes = 0;
        for (int k = 0; k < oc; k++) if (old[k].px) gc_insert(old[k]);
        free(old);
    }
    GC e = { t->gfx, W.frame, bytes, malloc(bytes) };
    if (!e.px) { gfx_flush(); e.px = malloc(bytes); }
    if (!e.px) { dbg("gfx alloc fail %d", bytes); return 0; }
    rd(f_gfx, t->gfx, e.px, bytes);
    gc_insert(e);
    return e.px;
}

/* The DS uploads big pictures as 64x64 tiles: caching a room background whole would take
   300-500 KB of 16-bit pixels, which a fragmented 4 MB heap often cannot give (the upload then
   failed, and was retried every frame).  Pictures above GFX_WHOLE_MAX are read tile by tile. */
#define GFX_WHOLE_MAX (64 * 1024)
const uint16_t *gfx_rect(const TPage *t, int u0, int v0, int w, int h, int *stride) {
    static uint16_t tile[128 * 128];
    if (t->gfx < 0 || t->w <= 0) return 0;
    if (t->w * t->h * 2 <= GFX_WHOLE_MAX || w * h > 128 * 128) {
        const uint16_t *px = gfx_get(t);
        *stride = t->w;
        return px ? px + v0 * t->w + u0 : 0;
    }
    /* already cached whole (drawn by the software renderer)? */
    int i = ((uint32_t)t->gfx * 2654435761u) & (gc_cap - 1);
    for (; gc_tab[i].px; i = (i + 1) & (gc_cap - 1))
        if (gc_tab[i].off == t->gfx) { gc_tab[i].use = W.frame; *stride = t->w; return gc_tab[i].px + v0 * t->w + u0; }
    for (int y = 0; y < h; y++) rd(f_gfx, t->gfx + ((long)(v0 + y) * t->w + u0) * 2, tile + y * w, w * 2);
    *stride = w;
    return tile;
}

/* memory accounting for the DS test builds (nds.c) */
void data_mem(int *gfx, int *code) { *gfx = gc_bytes; *code = code_bytes; }

/* ---------------------------------------------------------------- masks */
static uint8_t **mask_cache;
const uint8_t *mask_get(int spr, int frame) {
    SpriteDef *s = sprites[spr];
    if (s->nmasks <= 0) return 0;
    if (frame >= s->nmasks) frame = 0;
    if (!mask_cache[spr]) {
        int stride = ((s->w + 7) / 8) * s->h;
        mask_cache[spr] = xmalloc(stride * s->nmasks);
        rd(f_mask, s->maskoff, mask_cache[spr], stride * s->nmasks);
    }
    return mask_cache[spr] + frame * (((s->w + 7) / 8) * s->h);
}

/* ---------------------------------------------------------------- rooms are loaded lazily */
static int *room_off;
static FILE *f_room;
uint8_t *room_load(int r);

/* ---------------------------------------------------------------- asset names */
typedef struct { const char *n; int v; } AN;
static AN *an; static int n_an;
static int an_cmp(const void *a, const void *b) { return strcmp(((AN *)a)->n, ((AN *)b)->n); }
static void an_add(int sidx, int v) {
    if (sidx < 0) return;
    int l; const char *s = string_get(sidx, &l);
    char *c = xmalloc(l + 1); memcpy(c, s, l + 1);
    an[n_an].n = c; an[n_an].v = v; n_an++;
}
int asset_find(const char *name) {
    AN k = { name, 0 };
    AN *r = bsearch(&k, an, n_an, sizeof(AN), an_cmp);
    return r ? r->v : -1;
}

void data_init(const char *dir) {
    strncpy(ddir, dir, sizeof ddir - 1);
    int len;
    uint8_t *b;

    f_str = open_data("strings.bin");
    for (int i = 0; i < NBLK; i++) sblk[i].blk = -1;
    cs_tab = calloc(cs_cap, sizeof(CS));
    gc_tab = calloc(gc_cap, sizeof(GC));
    rd(f_str, 0, &n_strings, 4);
    str_tab_off = 4;
    str_hash_off = 4 + n_strings * 4;
    str_data_off = 4 + n_strings * 8;

    f_code = open_data("code.bin");
    rd(f_code, 0, &n_codes, 4);
    codes = xmalloc(n_codes * sizeof(CodeEnt));
    rd(f_code, 4, codes, n_codes * sizeof(CodeEnt));
    code_base = 4 + n_codes * sizeof(CodeEnt);
    code_ptr = calloc(n_codes, sizeof(void *));
    code_pins = calloc(n_codes, sizeof(int));
    code_use = calloc(n_codes, sizeof(uint32_t));

    f_gfx = open_data("gfx.bin");
    f_mask = open_data("masks.bin");

    b = load_file("sprites.bin", &len);
    n_sprites = *(int *)b;
    sprites = xmalloc(n_sprites * sizeof(void *));
    uint8_t *base = b + 4 + 4 * n_sprites;
    for (int i = 0; i < n_sprites; i++) sprites[i] = (SpriteDef *)(base + ((int *)(b + 4))[i]);
    mask_cache = calloc(n_sprites, sizeof(void *));

    b = load_file("objects.bin", &len);
    n_objects = *(int *)b;
    objects = xmalloc(n_objects * sizeof(void *));
    base = b + 4 + 4 * n_objects;
    for (int i = 0; i < n_objects; i++) objects[i] = (ObjDef *)(base + ((int *)(b + 4))[i]);

    b = load_file("backgrounds.bin", &len);
    n_backgrounds = *(int *)b;
    backgrounds = (BgDef *)(b + 4);

    b = load_file("fonts.bin", &len);
    n_fonts = *(int *)b;
    fonts = xmalloc(n_fonts * sizeof(void *));
    uint8_t *p = b + 4;
    for (int i = 0; i < n_fonts; i++) {
        fonts[i] = (FontDef *)p;
        p += sizeof(FontDef) + fonts[i]->nglyphs * sizeof(Glyph);
    }

    b = load_file("sounds.bin", &len);
    n_sounds = *(int *)b;
    sounds = (SoundDef *)(b + 4);

    b = load_file("scripts.bin", &len);
    n_scripts = *(int *)b;
    script_code = (int *)(b + 4);

    b = load_file("names.bin", &len);
    n_names = *(int *)b;
    names = xmalloc(n_names * sizeof(char *));
    p = b + 4;
    for (int i = 0; i < n_names; i++) {
        int l = p[0] | p[1] << 8;
        char *s = xmalloc(l + 1);
        memcpy(s, p + 2, l); s[l] = 0;
        names[i] = s;
        p += 2 + l;
    }

    f_room = open_data("rooms.bin");
    rd(f_room, 0, &n_rooms, 4);
    room_off = xmalloc((n_rooms + 1) * 4);
    rd(f_room, 4, room_off, n_rooms * 4);
    fseek(f_room, 0, SEEK_END);
    room_off[n_rooms] = ftell(f_room) - 4 - 4 * n_rooms;
    room_data = calloc(n_rooms, sizeof(void *));
    /* room headers are needed for names; load all lazily except we read names now */
    an = xmalloc((n_sprites + n_objects + n_rooms + n_backgrounds + n_fonts + n_sounds + n_scripts) * sizeof(AN));
    for (int i = 0; i < n_sprites; i++) an_add(sprites[i]->name, i);
    for (int i = 0; i < n_objects; i++) an_add(objects[i]->name, i);
    for (int i = 0; i < n_backgrounds; i++) an_add(backgrounds[i].name, i);
    for (int i = 0; i < n_fonts; i++) an_add(fonts[i]->name, i);
    for (int i = 0; i < n_sounds; i++) an_add(sounds[i].name, i);
    for (int i = 0; i < n_rooms; i++) { int nm; rd(f_room, 4 + 4 * n_rooms + room_off[i], &nm, 4); an_add(nm, i); }
    qsort(an, n_an, sizeof(AN), an_cmp);
}

uint8_t *room_load(int r) {
    if (r < 0 || r >= n_rooms) vm_error("bad room %d", r);
    if (!room_data[r]) {
#ifdef NDS
        /* keep memory low: free other rooms */
        for (int i = 0; i < n_rooms; i++) if (room_data[i] && i != W.room) { free(room_data[i]); room_data[i] = 0; }
#endif
        int n = room_off[r + 1] - room_off[r];
        room_data[r] = xmalloc(n);
        rd(f_room, 4 + 4 * n_rooms + room_off[r], room_data[r], n);
    }
    return room_data[r];
}
