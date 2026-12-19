#include "rt.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

uint32_t fnv(const char *s, int n) {
    uint32_t h = 0x811C9DC5u;
    for (int i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 0x01000193u;
    return h;
}

Str *str_new(const char *s, int n) {
    Str *r = malloc(sizeof(Str) + n + 1);
    if (!r) vm_error("oom str");
    r->rc = 1; r->len = n;
    memcpy(r->s, s, n); r->s[n] = 0;
    r->hash = fnv(s, n);
    return r;
}
Value vstr(Str *s) { Value v; v.t = VT_STR; v.s = s; return v; }
Value vstrc(const char *s) { return vstr(str_new(s, strlen(s))); }
Value vstrn(const char *s, int n) {
    /* single ASCII characters (string_char_at in text loops) share preallocated strings: no malloc */
    if (n == 1 && (uint8_t)s[0] < 128) {
        static Str *one[128];
        int c = (uint8_t)s[0];
        if (!one[c]) { one[c] = str_new(s, 1); one[c]->rc = 1 << 30; }
        one[c]->rc++;
        return vstr(one[c]);
    }
    return vstr(str_new(s, n));
}
Value vcstr(int idx) { Value v; v.t = VT_CSTR; v.ci = idx; return v; }


const char *cstr_of(Value v) {
    if (v.t == VT_STR) return v.s->s;
    if (v.t == VT_CSTR) return string_get(v.ci, 0);
    return "";
}
int str_len(Value v) {
    if (v.t == VT_STR) return v.s->len;
    if (v.t == VT_CSTR) { int l; string_get(v.ci, &l); return l; }
    return 0;
}
int vstrq(Value v) { return v.t == VT_STR || v.t == VT_CSTR; }
uint32_t vhash(Value v) {
    if (v.t == VT_STR) return v.s->hash;
    if (v.t == VT_CSTR) return string_hash(v.ci);
    if (v.t == VT_REAL) { uint32_t h; float f = (float)v.r; memcpy(&h, &f, 4); return h * 2654435761u; }
    return 0;
}

HOT double vnum(Value v) {
    if (v.t == VT_REAL) return v.r;
    if (v.t == VT_STR || v.t == VT_CSTR) return atof(cstr_of(v));
    return 0;
}
HOT int vint(Value v) {
    double d = vnum(v);
    return (int)floor(d + 0.5);
}
HOT int vtrue(Value v) {
    if (v.t != VT_REAL) return 0;
    /* v.r > 0.5 without floating point: positive and bit pattern above 0.5's (NaN never occurs here) */
    uint64_t b; memcpy(&b, &v.r, 8);
    return !(b >> 63) && b > 0x3FE0000000000000ull;
}

HOT int veq(Value a, Value b) {
    int as = vstrq(a), bs = vstrq(b);
    if (as && bs) {
        if (a.t == VT_CSTR && b.t == VT_CSTR) return a.ci == b.ci;
        if (vhash(a) != vhash(b)) return 0;
        return str_len(a) == str_len(b) && !strcmp(cstr_of(a), cstr_of(b));
    }
    if (as || bs) return 0;
    if (a.t == VT_UNDEF || b.t == VT_UNDEF) return a.t == b.t;
    if (a.t == VT_ARR || b.t == VT_ARR) return a.t == b.t && a.a == b.a;
    if (!memcmp(&a.r, &b.r, 8)) return 1;   /* identical numbers: the common case, no float math */
    return fabs(a.r - b.r) <= 1e-5;
}
HOT int vcmp(Value a, Value b) {
    if (a.t == VT_REAL && b.t == VT_REAL && !memcmp(&a.r, &b.r, 8)) return 0;
    int as = vstrq(a), bs = vstrq(b);
    if (as && bs) { int c = strcmp(cstr_of(a), cstr_of(b)); return c < 0 ? -1 : c > 0; }
    if (as) return 1;
    if (bs) return -1;
    double x = vnum(a), y = vnum(b);
    if (fabs(x - y) <= 1e-5) return 0;
    return x < y ? -1 : 1;
}

Value vtostr(Value v) {
    if (vstrq(v)) { vref(v); return v; }
    if (v.t == VT_UNDEF) return vstrc("undefined");
    if (v.t == VT_ARR) return vstrc("array");
    char b[64];
    double d = v.r;
    if (d == floor(d) && fabs(d) < 1e15) snprintf(b, sizeof b, "%.0f", d);
    else {
        snprintf(b, sizeof b, "%.2f", d);
        /* GM: two decimals, trailing zeros removed */
        char *e = b + strlen(b) - 1;
        while (*e == '0') *e-- = 0;
        if (*e == '.') *e = 0;
    }
    if (!strcmp(b, "-0")) strcpy(b, "0");
    return vstrc(b);
}

/* ------------------------------------------------------------------ arrays */
Arr *arr_new(void) {
    Arr *a = calloc(1, sizeof(Arr));
    a->rc = 1;
    return a;
}
Value *arr_at(Arr *a, int row, int col, int create) {
    if (row < 0 || col < 0) { if (create) vm_error("negative array index"); return 0; }
    if (row >= a->nrows) {
        if (!create) return 0;
        Row *nr = realloc(a->rows, (row + 1) * sizeof(Row));
        if (!nr) vm_error("out of memory (array rows %d)", row);
        a->rows = nr;
        memset(a->rows + a->nrows, 0, (row + 1 - a->nrows) * sizeof(Row));
        a->nrows = row + 1;
    }
    Row *r = &a->rows[row];
    if (col >= r->n) {
        if (!create) return 0;
        if (col >= r->cap) {
            int nc = r->cap ? r->cap : 4;
            while (nc <= col) nc *= 2;
            Value *nv = realloc(r->v, nc * sizeof(Value));
            if (!nv) vm_error("out of memory (array %d)", col);
            r->v = nv;
            r->cap = nc;
        }
        for (int i = r->n; i <= col; i++) r->v[i] = vreal(0);
        r->n = col + 1;
    }
    return &r->v[col];
}
Arr *arr_clone(Arr *a) {
    Arr *b = arr_new();
    b->nrows = a->nrows;
    b->rows = calloc(a->nrows ? a->nrows : 1, sizeof(Row));
    for (int i = 0; i < a->nrows; i++) {
        Row *s = &a->rows[i], *d = &b->rows[i];
        d->n = d->cap = s->n;
        d->v = malloc((s->n ? s->n : 1) * sizeof(Value));
        for (int j = 0; j < s->n; j++) { d->v[j] = s->v[j]; vref(d->v[j]); }
    }
    return b;
}
void arr_unref(Arr *a) {
    if (--a->rc > 0) return;
    for (int i = 0; i < a->nrows; i++) {
        for (int j = 0; j < a->rows[i].n; j++) vunref(a->rows[i].v[j]);
        free(a->rows[i].v);
    }
    free(a->rows);
    free(a);
}

/* ------------------------------------------------------------------ ds_map */
typedef struct { Value k, v; uint32_t h; uint8_t used; } ME;
typedef struct { int32_t k, v; } CP;   /* constant-string pair, compact storage for big text tables */
typedef struct { int n, cap; ME *e; uint8_t alive; CP *cp; int ncp, capcp, cp_sorted; int tab; } Map;
static Map *maps; static int n_maps;

int map_create(void) {
    for (int i = 0; i < n_maps; i++) if (!maps[i].alive) { maps[i] = (Map){ 0, 16, calloc(16, sizeof(ME)), 1, 0, 0, 0, 1, 0 }; return i; }
    maps = realloc(maps, (n_maps + 1) * sizeof(Map));
    maps[n_maps] = (Map){ 0, 16, calloc(16, sizeof(ME)), 1, 0, 0, 0, 1, 0 };
    return n_maps++;
}
int map_exists(int m) { return m >= 0 && m < n_maps && maps[m].alive; }
void map_destroy(int m) {
    if (!map_exists(m)) return;
    Map *p = &maps[m];
    for (int i = 0; i < p->cap; i++) if (p->e[i].used == 1) { vunref(p->e[i].k); vunref(p->e[i].v); }
    free(p->e); free(p->cp); p->cp = 0; p->ncp = p->capcp = 0; p->alive = 0;
}
static ME *map_slot(Map *p, Value k, uint32_t h, int insert) {
    int i = h & (p->cap - 1);
    ME *tomb = 0;
    for (;;) {
        ME *e = &p->e[i];
        if (!e->used) return insert ? (tomb ? tomb : e) : 0;
        if (e->used == 2) { if (!tomb) tomb = e; }
        else if (e->h == h && veq(e->k, k)) return e;
        i = (i + 1) & (p->cap - 1);
    }
}
static void map_grow(Map *p) {
    ME *old = p->e; int oc = p->cap;
    p->cap *= 2; p->e = calloc(p->cap, sizeof(ME)); p->n = 0;
    if (!p->e) vm_error("out of memory (map grow)");
    for (int i = 0; i < oc; i++) if (old[i].used == 1) {
        ME *e = map_slot(p, old[i].k, old[i].h, 1);
        *e = old[i]; p->n++;
    }
    free(old);
}
static Value map_key(Value k) {
    /* keep constant strings as constants (cheap), copy heap strings */
    vref(k);
    return k;
}
static int cp_cmp(const void *a, const void *b) {
    const CP *x = a, *y = b;
    uint32_t hx = string_hash(x->k), hy = string_hash(y->k);
    if (hx != hy) return hx < hy ? -1 : 1;
    return 0;
}
static void cp_sort(Map *p) {
    if (p->cp_sorted) return;
    /* stable: insertion order kept for equal hashes via merge on index */
    int n = p->ncp;
    uint32_t *h = malloc(n * sizeof(uint32_t));
    int *ix = malloc(n * sizeof(int));
    for (int i = 0; i < n; i++) { h[i] = string_hash(p->cp[i].k); ix[i] = i; }
    /* shell sort on (hash, index) */
    for (int gap = n / 2; gap > 0; gap /= 2)
        for (int i = gap; i < n; i++) {
            int t = ix[i]; int j = i;
            while (j >= gap && (h[ix[j - gap]] > h[t] || (h[ix[j - gap]] == h[t] && ix[j - gap] > t))) { ix[j] = ix[j - gap]; j -= gap; }
            ix[j] = t;
        }
    CP *o = malloc(n * sizeof(CP));
    for (int i = 0; i < n; i++) o[i] = p->cp[ix[i]];
    free(p->cp); p->cp = o; p->capcp = n;
    free(h); free(ix);
    p->cp_sorted = 1;
}
/* precomputed constant text table (textmap.bin): hashes in RAM, pairs read from the card */
static FILE *tm_f; static uint32_t *tm_hash; static int tm_n;
static struct { int k; CP c; } tm_cache[32]; static int tm_ci;
static CP *tab_find(Value k) {
    if (!vstrq(k) || !tm_n) return 0;
    uint32_t h = vhash(k);
    for (int i = 0; i < 32; i++) if (tm_cache[i].c.k >= 0 && tm_cache[i].k == (int)h && veq(vcstr(tm_cache[i].c.k), k)) return &tm_cache[i].c;
    int lo = 0, hi = tm_n - 1, first = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (tm_hash[mid] < h) lo = mid + 1;
        else { if (tm_hash[mid] == h) first = mid; hi = mid - 1; }
    }
    for (int i = first; i >= 0 && i < tm_n && tm_hash[i] == h; i++) {
        CP c;
        fseek(tm_f, 4 + 4 * tm_n + 8 * i, SEEK_SET);
        if (fread(&c, 8, 1, tm_f) != 1) return 0;
        if (veq(vcstr(c.k), k)) {
            int j = tm_ci++ & 31;
            tm_cache[j].k = (int)h; tm_cache[j].c = c;
            return &tm_cache[j].c;
        }
    }
    return 0;
}
int map_create_textmap(void) {
    if (!tm_f) {
        char fn[300]; snprintf(fn, sizeof fn, "%s/textmap.bin", data_dir());
        tm_f = fopen(fn, "rb");
        if (!tm_f) return -1;
        if (fread(&tm_n, 4, 1, tm_f) != 1) { fclose(tm_f); tm_f = 0; return -1; }
        tm_hash = malloc(tm_n * 4);
        if (!tm_hash || fread(tm_hash, 4, tm_n, tm_f) != (size_t)tm_n) vm_error("cannot load textmap.bin");
        for (int i = 0; i < 32; i++) tm_cache[i].c.k = -1;
    }
    int m = map_create();
    maps[m].tab = 1;
    return m;
}

static CP *cp_find(Map *p, Value k) {
    if (p->tab) return tab_find(k);
    if (!p->ncp || !vstrq(k)) return 0;
    cp_sort(p);
    uint32_t h = vhash(k);
    int lo = 0, hi = p->ncp - 1, first = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t hm = string_hash(p->cp[mid].k);
        if (hm < h) lo = mid + 1;
        else { if (hm == h) first = mid; hi = mid - 1; }
    }
    if (first < 0) return 0;
    for (int i = first; i < p->ncp && string_hash(p->cp[i].k) == h; i++)
        if (p->cp[i].k >= 0 && veq(vcstr(p->cp[i].k), k)) return &p->cp[i];
    return 0;
}

int map_add(int m, Value k, Value v) {
    if (map_exists(m) && k.t == VT_CSTR && v.t == VT_CSTR && maps[m].n == 0 && !maps[m].tab) {
        Map *p = &maps[m];
        if (p->ncp == p->capcp) {
            int nc = p->capcp ? p->capcp + p->capcp / 2 : 256;
            CP *ncp = realloc(p->cp, nc * sizeof(CP));
            if (!ncp) vm_error("out of memory (map, %d entries)", p->ncp);
            p->cp = ncp; p->capcp = nc;
        }
        p->cp[p->ncp++] = (CP){ k.ci, v.ci };
        p->cp_sorted = 0;
        return 1;
    }
    if (map_exists(m) && cp_find(&maps[m], k)) return 0;
    if (!map_exists(m)) return 0;
    Map *p = &maps[m];
    if ((p->n + 1) * 4 > p->cap * 3) map_grow(p);
    uint32_t h = vhash(k);
    ME *e = map_slot(p, k, h, 1);
    if (e->used == 1) return 0;
    e->k = map_key(k); e->v = v; vref(v); e->h = h; e->used = 1; p->n++;
    return 1;
}
void map_set(int m, Value k, Value v) {
    if (!map_exists(m)) return;
    Map *p = &maps[m];
    uint32_t h = vhash(k);
    ME *e = map_slot(p, k, h, 0);
    if (e) { vref(v); vunref(e->v); e->v = v; return; }
    CP *c = cp_find(p, k);
    if (c) c->k = -1;   /* moved to the generic table */
    if ((p->n + 1) * 4 > p->cap * 3) map_grow(p);
    e = map_slot(p, k, h, 1);
    e->k = map_key(k); e->v = v; vref(v); e->h = h; e->used = 1; p->n++;
}
Value map_get(int m, Value k) {
    if (!map_exists(m)) return vundef();
    ME *e = map_slot(&maps[m], k, vhash(k), 0);
    if (e) return e->v;
    CP *c = cp_find(&maps[m], k);
    return c ? vcstr(c->v) : vundef();
}
void map_delete(int m, Value k) {
    if (!map_exists(m)) return;
    ME *e = map_slot(&maps[m], k, vhash(k), 0);
    if (!e) { CP *c = cp_find(&maps[m], k); if (c) c->k = -1; return; }
    vunref(e->k); vunref(e->v); e->used = 2; maps[m].n--;
}

/* ------------------------------------------------------------------ var maps */
HOT Value *varmap_get(VarMap *m, int key, int create) {
    if (m->cap) {
        int i = ((uint32_t)key * 2654435761u) & (m->cap - 1);
        while (m->s[i].key >= 0) {
            if (m->s[i].key == key) return &m->s[i].v;
            i = (i + 1) & (m->cap - 1);
        }
        if (!create) return 0;
        if ((m->n + 1) * 4 <= m->cap * 3) {
            m->s[i].key = key; m->s[i].v = vreal(0); m->n++;
            return &m->s[i].v;
        }
    } else if (!create) return 0;
    /* grow */
    VarSlot *old = m->s; int oc = m->cap;
    m->cap = oc ? oc * 2 : 16;
    m->s = malloc(m->cap * sizeof(VarSlot));
    if (!m->s) vm_error("out of memory (vars)");
    for (int i = 0; i < m->cap; i++) m->s[i].key = -1;
    m->n = 0;
    for (int i = 0; i < oc; i++) if (old[i].key >= 0) {
        Value *d = varmap_get(m, old[i].key, 1);
        *d = old[i].v;
    }
    free(old);
    return varmap_get(m, key, 1);
}
void varmap_free(VarMap *m) {
    for (int i = 0; i < m->cap; i++) if (m->s[i].key >= 0) vunref(m->s[i].v);
    free(m->s);
    m->s = 0; m->cap = m->n = 0;
}
