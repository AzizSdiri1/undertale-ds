#include "rt.h"
#include "aot.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <setjmp.h>

/* code compiled ahead of time (tools/aot.py writes them to build/aot).  The symbols are weak so the
   runtime still links, and simply interprets everything, when no generated code is present. */
extern const AotFn aot_table[] __attribute__((weak));
extern const int aot_count __attribute__((weak));
extern const uint32_t aot_sig __attribute__((weak));
static const AotFn *aot;     /* aot[code] or 0: set by vm_init when the table matches code.bin */
int aot_loaded;

Frame *cur_frame;
uint32_t vm_icount;
uint32_t *vm_codeprof, *vm_fnprof;   /* host only: instructions per code entry (UT_CODEPROF) */
uint32_t *vm_selfprof;               /* host only: instructions per code entry, callees excluded (UT_SELFPROF) */
#ifndef NDS
static uint32_t vm_child;            /* instructions run by callees of the current code */
#endif
Value *globals;
static int *bvar_of;        /* name id -> builtin var id or -1 */
static BuiltinFn *fn_of;    /* name id -> builtin function */
static int name_argument;   /* name id of "argument" */
static int16_t *arg_of;     /* name id -> -1 normal var, k for argumentK, 1000 for argument[], 2000 for argument_count */
static int name_textdata = -1, code_textdata = -1, name_textdata_ja = -1, code_textdata_ja = -1;

#define STACK_MAX 4096
static Value stk[STACK_MAX];
static int sp;

jmp_buf *vm_jmp;
int vm_depth;
#define depth vm_depth
BuiltinFn *vm_fn_of;

void vm_error(const char *fmt, ...) {
    char b[512];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    dbg("VM ERROR: %s", b);
    if (vm_jmp) longjmp(*vm_jmp, 1);
#ifdef NDS
    { extern void plat_fatal(const char *); plat_fatal(b); }
#endif
    exit(1);
}

void vm_init(void) {
    bvar_of = malloc(n_names * sizeof(int));
    fn_of = calloc(n_names, sizeof(BuiltinFn));
    globals = calloc(n_names, sizeof(Value));
    arg_of = malloc(n_names * sizeof(int16_t));
    for (int i = 0; i < n_names; i++) {
        const char *n = names[i];
        arg_of[i] = -1;
        if (!strcmp(n, "argument")) arg_of[i] = 1000;
        else if (!strcmp(n, "argument_count")) arg_of[i] = 2000;
        else if (!strncmp(n, "argument", 8) && n[8] >= '0' && n[8] <= '9') arg_of[i] = atoi(n + 8);
        globals[i] = vundef();
        bvar_of[i] = bvar_lookup(names[i]);
        fn_of[i] = builtin_lookup(names[i]);
        if (!strcmp(names[i], "argument")) name_argument = i;
        if (!strcmp(names[i], "text_data_en")) name_textdata = i;
        if (!strcmp(names[i], "text_data_ja")) name_textdata_ja = i;
    }
    for (int i = 0; i < n_codes; i++)
        if (codes[i].len > 100000 && !strcmp(cstr_of(vcstr(codes[i].name)), "gml_Script_textdata_en")) code_textdata = i;
        else if (codes[i].len > 100000 && !strcmp(cstr_of(vcstr(codes[i].name)), "gml_Script_textdata_ja")) code_textdata_ja = i;
    vm_fn_of = fn_of;
    if (&aot_count && aot_table) {
        uint32_t sig = aot_code_sig(codes, n_codes);
        if (aot_count == n_codes && aot_sig == sig && !getenv("UT_NOAOT")) {
            aot = aot_table;
            for (int i = 0; i < n_codes; i++) aot_loaded += aot[i] != 0;
            dbg("native code: %d of %d code entries", aot_loaded, n_codes);
        } else dbg("native code was built for a different code.bin (%d/%d entries, sig %08x/%08x): interpreting",
                   aot_count, n_codes, (unsigned)aot_sig, (unsigned)sig);
    }
}

/* fingerprint of code.bin's table, shared with tools/aot.py: FNV-1a over (offset, length) */
uint32_t aot_code_sig(const CodeEnt *c, int n) {
    uint32_t h = 0x811C9DC5u;
    for (int i = 0; i < n; i++) {
        uint32_t w[2] = { (uint32_t)c[i].off, (uint32_t)c[i].len };
        for (int k = 0; k < 8; k++) h = (h ^ ((const uint8_t *)w)[k]) * 0x01000193u;
    }
    return h;
}

const char *vm_fn_name(int id) { return id >= 0 && id < n_names ? names[id] : "?"; }

static inline void push(Value v) {
    if (sp >= STACK_MAX) vm_error("stack overflow");
    stk[sp++] = v;
}
static inline Value pop(void) {
    if (sp <= 0) vm_error("stack underflow");
    return stk[--sp];
}

/* ------------------------------------------------------------------ variable access */
HOT static Inst *resolve_one(int target, Frame *f) {
    if (target == -1 || target == -6) return f->self;
    if (target == -2) return f->other;
    if (target == -3) return n_insts ? insts[0] : 0;
    if (target >= 0) {
        if (target >= 100000) { Inst *i = inst_find(target); return i; }
        for (int k = 0; k < n_insts; k++) {
            Inst *i = insts[k];
            if (!i->dead && i->active && obj_is(i->obj, target)) return i;
        }
    }
    return 0;
}

HOT static Value *slot(int target, int name, Frame *f, int create, Inst **who) {
    if (target == -5) return &globals[name];
    if (target == -7) return varmap_get(&f->locals, name, create);
    Inst *i = resolve_one(target, f);
    if (who) *who = i;
    if (!i) return 0;
    return varmap_get(&i->vars, name, create);
}

static inline int args_bvar(int name, Frame *f, int idx, Value *out, int set, Value v) {
    /* argumentN / argument[] / argument_count */
    int k = arg_of[name];
    if (k < 0) return 0;
    if (k == 1000) k = idx < 0 ? 0 : idx;
    else if (k == 2000) { if (!set) *out = vreal(f->argc); return 1; }
    if (set) {
        if (k < f->argc) { vunref(f->args[k]); f->args[k] = v; vref(v); }
        return 1;
    }
    if (k < f->argc) { *out = f->args[k]; vref(*out); }
    else *out = vreal(0);
    return 1;
}

HOT static Value get_var(int target, int name, int idx, Frame *f) {
    Value out;
    int bv = bvar_of[name];
    if (target != -5 && target != -7) {
        if (args_bvar(name, f, idx, &out, 0, vreal(0))) return out;
        if (bv >= 0) {
            Inst *i = (target == -1 || target == -6) ? f->self : resolve_one(target, f);
            if (bvar_get(bv, i, idx, &out)) return out;
        }
    }
    Value *s = slot(target, name, f, 0, 0);
    if (!s) {
        if (target == -5 && bv >= 0 && bvar_get(bv, f->self, idx, &out)) return out;
        static int warned;
        if (warned++ < 50) dbg("read of unset var %s (target %d) in code %d", names[name], target, f->ev_obj);
        return vreal(0);
    }
    if (idx >= 0) {
        if (s->t != VT_ARR) { if (idx == 0) { vref(*s); return *s; } return vreal(0); }
        Value *e = arr_at(s->a, idx / 32000, idx % 32000, 0);
        if (!e) return vreal(0);
        vref(*e);
        return *e;
    }
    if (s->t == VT_UNDEF && target != -5) return vreal(0);
    vref(*s);
    return *s;
}

HOT static void set_one(Value *s, int idx, Value v) {
    if (idx >= 0) {
        if (s->t != VT_ARR) { vunref(*s); s->t = VT_ARR; s->a = arr_new(); }
        else if (s->a->rc > 1) { Arr *c = arr_clone(s->a); arr_unref(s->a); s->a = c; }
        Value *e = arr_at(s->a, idx / 32000, idx % 32000, 1);
        s->a->ver++;
        vref(v); vunref(*e); *e = v;
    } else {
        vref(v); vunref(*s); *s = v;
    }
}

HOT static void set_var(int target, int name, int idx, Value v, Frame *f) {
    int bv = bvar_of[name];
    static const char *watch = (const char *)1;
    if (watch == (const char *)1) watch = getenv("UT_WATCH");
    if (watch && watch[0] && !strcmp(watch, names[name])) { Value t = vtostr(v); dbg("set %s[%d] = %s", names[name], idx, cstr_of(t)); vunref(t); }
    if (target != -5 && target != -7) {
        if (args_bvar(name, f, idx, 0, 1, v)) return;
        if (target >= 0 && target < 100000) {
            /* object: assign to every instance */
            for (int k = 0; k < n_insts; k++) {
                Inst *i = insts[k];
                if (i->dead || !obj_is(i->obj, target)) continue;
                if (bv >= 0 && bvar_set(bv, i, idx, v)) continue;
                set_one(varmap_get(&i->vars, name, 1), idx, v);
            }
            return;
        }
        if (target == -3) {
            for (int k = 0; k < n_insts; k++) {
                Inst *i = insts[k];
                if (i->dead) continue;
                if (bv >= 0 && bvar_set(bv, i, idx, v)) continue;
                set_one(varmap_get(&i->vars, name, 1), idx, v);
            }
            return;
        }
        Inst *i = (target == -1 || target == -6) ? f->self : resolve_one(target, f);
        if (bv >= 0 && bvar_set(bv, i, idx, v)) return;
        if (!i) { dbg("set %s on missing instance %d", names[name], target); return; }
        set_one(varmap_get(&i->vars, name, 1), idx, v);
        return;
    }
    if (target == -5 && bv >= 0 && bvar_set(bv, f->self, idx, v)) return;
    set_one(slot(target, name, f, 1, 0), idx, v);
}

/* ------------------------------------------------------------------ arithmetic */
static double rnd(double d) { return floor(d + 0.5); }

HOT static Value binop(int op, Value a, Value b) {
    if (op == 0x0C && (vstrq(a) || vstrq(b))) {
        int la = str_len(a), lb = str_len(b);
        Str *s = malloc(sizeof(Str) + la + lb + 1);
        s->rc = 1; s->len = la + lb;
        memcpy(s->s, cstr_of(a), la); memcpy(s->s + la, cstr_of(b), lb); s->s[la + lb] = 0;
        s->hash = fnv(s->s, s->len);
        return vstr(s);
    }
    if (op == 0x08 && vstrq(a)) { /* string * real: repeat */
        int n = (int)vnum(b), l = str_len(a);
        if (n < 0) n = 0;
        Str *s = malloc(sizeof(Str) + l * n + 1);
        s->rc = 1; s->len = l * n;
        for (int i = 0; i < n; i++) memcpy(s->s + i * l, cstr_of(a), l);
        s->s[l * n] = 0; s->hash = fnv(s->s, s->len);
        return vstr(s);
    }
    double x = vnum(a), y = vnum(b);
    switch (op) {
    case 0x08: return vreal(x * y);
    case 0x09: if (y == 0) vm_error("division by zero"); return vreal(x / y);
    case 0x0A: if (y == 0) vm_error("div by zero"); return vreal(trunc(x / y));
    case 0x0B: if (y == 0) vm_error("mod by zero"); return vreal(fmod(x, y));
    case 0x0C: return vreal(x + y);
    case 0x0D: return vreal(x - y);
    case 0x0E: return vreal((double)((int64_t)rnd(x) & (int64_t)rnd(y)));
    case 0x0F: return vreal((double)((int64_t)rnd(x) | (int64_t)rnd(y)));
    case 0x10: return vreal((double)((int64_t)rnd(x) ^ (int64_t)rnd(y)));
    case 0x13: return vreal((double)((int64_t)rnd(x) << (int64_t)rnd(y)));
    case 0x14: return vreal((double)((int64_t)rnd(x) >> (int64_t)rnd(y)));
    }
    return vreal(0);
}

/* ------------------------------------------------------------------ interpreter */
typedef struct { Inst **list; int n, i; Inst *self, *other; } Env;
static Env env_stack[128];
static int env_top;

static Value call_fn(uint32_t ref, int argc, Frame *f) {
    /* arguments stay on the VM stack (top = argument0); reverse them in place */
    if (argc > sp) vm_error("stack underflow in call");
    Value *args = &stk[sp - argc];
    for (int i = 0, j = argc - 1; i < j; i++, j--) { Value t = args[i]; args[i] = args[j]; args[j] = t; }
    Value r;
    if (ref & 0x80000000u) {
        static int tr = -1;
        if (tr < 0) tr = getenv("UT_TRACE") != 0;
        if (tr) dbg("call %s", cstr_of(vcstr(codes[ref & 0x7FFFFFFF].name)));
        r = vm_run(ref & 0x7FFFFFFF, f->self, f->other, args, argc, f->ev_type, f->ev_sub, f->ev_obj);
    } else {
        BuiltinFn fn = fn_of[ref];
        if (!fn) {
            static uint8_t warned[4096];
            if (ref < 4096 && !warned[ref]) { warned[ref] = 1; dbg("unimplemented function %s", names[ref]); }
            r = vreal(0);
        } else {
            Frame *save = cur_frame;
            cur_frame = f;
            uint32_t t0 = plat_ticks();
#ifndef NDS
            { extern uint32_t *vm_fnprof; if (vm_fnprof) vm_fnprof[ref & 0xFFFFFF]++; }
#endif
            r = fn(f->self, f->other, args, argc);
            prof[PF_NATIVE] += plat_ticks() - t0;
#ifdef AUTOPLAY
            vm_fnprof_add(ref, plat_ticks() - t0);
#endif
            cur_frame = save;
        }
    }
    for (int i = 0; i < argc; i++) vunref(stk[--sp]);
    return r;
}

static Inst **target_list(Value t, Frame *f, int *n) {
    int target = (int)vnum(t);
    Inst **l = malloc((n_insts + 1) * sizeof(Inst *));
    int c = 0;
    if (target == -1) { if (f->self) l[c++] = f->self; }
    else if (target == -2) { if (f->other) l[c++] = f->other; }
    else if (target == -3) { for (int k = 0; k < n_insts; k++) if (!insts[k]->dead && insts[k]->active) l[c++] = insts[k]; }
    else if (target >= 100000) { Inst *i = inst_find(target); if (i && !i->dead) l[c++] = i; }
    else if (target >= 0) {
        for (int k = 0; k < n_insts; k++) if (!insts[k]->dead && insts[k]->active && obj_is(insts[k]->obj, target)) l[c++] = insts[k];
    }
    *n = c;
    return l;
}

/* entry points for native code (aot.h): the interpreter's own semantics, for the uncommon cases */
Value vm_get_var(int target, int name, int idx, Frame *f) { return get_var(target, name, idx, f); }
void vm_set_var(int target, int name, int idx, Value v, Frame *f) { set_var(target, name, idx, v, f); vunref(v); }
void vm_set_one(Value *s, int idx, Value v) { set_one(s, idx, v); vunref(v); }
Value vm_binop(int op, Value a, Value b) { Value r = binop(op, a, b); vunref(a); vunref(b); return r; }
Inst **vm_target_list(Value t, Frame *f, int *n) { Inst **l = target_list(t, f, n); vunref(t); return l; }
#ifdef AUTOPLAY
/* DS test builds: time per function (scripts include their callees), logged by vm_fnprof_dump */
static uint32_t *fnprof_t;
void vm_fnprof_add(int ref, uint32_t ticks) {
    if (!fnprof_t) fnprof_t = calloc(n_names, 4);
    if (fnprof_t && ref >= 0 && ref < n_names) fnprof_t[ref] += ticks;
}
void vm_fnprof_dump(int frames) {
    if (!fnprof_t) return;
    for (int k = 0; k < 8; k++) {
        int best = -1;
        for (int i = 0; i < n_names; i++) if (fnprof_t[i] && (best < 0 || fnprof_t[i] > fnprof_t[best])) best = i;
        if (best < 0) break;
        uint32_t c = (uint32_t)((uint64_t)fnprof_t[best] * 100 / 33514 / frames);
        dbg("  %3lu.%02lu ms/frame %s", (unsigned long)(c / 100), (unsigned long)(c % 100), names[best]);
        fnprof_t[best] = 0;
    }
    memset(fnprof_t, 0, n_names * 4);
}
#endif
Value vm_unimpl(int ref) {
    static uint8_t warned[4096];
    if (ref < 4096 && !warned[ref]) { warned[ref] = 1; dbg("unimplemented function %s", names[ref]); }
    return vreal(0);
}

HOT Value vm_run(int code, Inst *self, Inst *other, Value *args, int argc, int ev_type, int ev_sub, int ev_obj) {
    if (code == code_textdata && name_textdata >= 0 && !getenv("UT_NOTEXTMAP")) {
        /* textdata_en only does: global.text_data_en = ds_map_create(); ds_map_add(...) x16455 with constants.
           The converter precomputed those pairs into textmap.bin. */
        int m = map_create_textmap();
        if (m >= 0) { vunref(globals[name_textdata]); globals[name_textdata] = vreal(m); return vreal(0); }
    }
    if (code == code_textdata_ja && name_textdata_ja >= 0 && !getenv("UT_JATEXT")) {
        /* obj_time's Create runs textdata_ja too, whatever the language: 16455 Japanese pairs, over
           130 KB of heap on the DS.  They are only read when global.language is "ja", which comes from
           os_get_language() (always "en" here), so the table is left empty. */
        vunref(globals[name_textdata_ja]); globals[name_textdata_ja] = vreal(map_create());
        return vreal(0);
    }
    if (aot && aot[code]) return aot[code](self, other, args, argc, ev_type, ev_sub, ev_obj);
    if (++depth > 120) vm_error("recursion too deep");
    Frame fr = { self, other, args, argc, {0, 0, 0}, ev_type, ev_sub, ev_obj };
    Frame *save = cur_frame;
    cur_frame = &fr;
    int base = sp;
    const uint32_t *c = code_get(code);
    code_pin(code, 1);
    int n = codes[code].len / 4, pc = 0;
    Env *env = &env_stack[env_top]; int ne = 0;
    Value ret = vreal(0);

#ifndef NDS
    uint32_t ic0 = vm_icount, child0 = vm_child;
    vm_child = 0;
#endif
    while (pc < n) {
        vm_icount++;
        uint32_t w = c[pc];
        int op = w >> 24, t1 = (w >> 16) & 0xF;
        switch (op) {
        case 0x07: { /* conv */
            int t2 = (w >> 20) & 0xF;
            Value v = stk[sp - 1];
            if (v.t == VT_REAL) {
                if (t2 == 4) stk[sp - 1] = vreal(v.r > 0.5);
                else if ((t2 == 2 || t2 == 3) && t1 != 2 && t1 != 3 && t1 != 4) stk[sp - 1] = vreal(rnd(v.r));
            }
            pc++; break;
        }
        case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D:
        case 0x0E: case 0x0F: case 0x10: case 0x13: case 0x14: {
            Value b = pop(), a = pop();
            push(binop(op, a, b));
            vunref(a); vunref(b);
            pc++; break;
        }
        case 0x11: { Value a = pop(); push(vreal(-vnum(a))); vunref(a); pc++; break; }
        case 0x12: {
            Value a = pop();
            if (t1 == 4) push(vreal(!vtrue(a)));
            else push(vreal((double)(~(int64_t)rnd(vnum(a)))));
            vunref(a); pc++; break;
        }
        case 0x15: {
            Value b = pop(), a = pop();
            int k = (w >> 8) & 0xFF, r = 0;
            if (k == 3) r = veq(a, b);
            else if (k == 4) r = !veq(a, b);
            else {
                int cmpv = vcmp(a, b);
                r = k == 1 ? cmpv < 0 : k == 2 ? cmpv <= 0 : k == 5 ? cmpv >= 0 : cmpv > 0;
            }
            vunref(a); vunref(b);
            push(vreal(r));
            pc++; break;
        }
        case 0x45: { /* pop */
            int16_t inst = (int16_t)(w & 0xFFFF);
            uint32_t ref = c[pc + 1];
            int vt = ref >> 24, name = ref & 0xFFFFFF;
            Value v; int target = inst, idx = -1;
            if (vt == 0x00) { /* array */
                if (t1 == 5) { Value i = pop(), t = pop(); v = pop(); idx = vint(i); target = (int)vnum(t); vunref(i); vunref(t); }
                else { v = pop(); Value i = pop(), t = pop(); idx = vint(i); target = (int)vnum(t); vunref(i); vunref(t); }
            } else if (vt == 0x80) {
                if (t1 == 5) { Value t = pop(); v = pop(); target = (int)vnum(t); vunref(t); }
                else { v = pop(); Value t = pop(); target = (int)vnum(t); vunref(t); }
            } else v = pop();
            set_var(target, name, idx, v, &fr);
            vunref(v);
            pc += 2; break;
        }
        case 0x84: push(vreal((int16_t)(w & 0xFFFF))); pc++; break;
        case 0x86: { /* dup */
            int k = (w & 0xFF) + 1;
            for (int i = 0; i < k; i++) { Value v = stk[sp - k]; vref(v); push(v); }
            pc++; break;
        }
        case 0x9C: { ret = pop(); pc = n; break; }
        case 0x9D: pc = n; break;
        case 0x9E: { Value v = pop(); vunref(v); pc++; break; }
        case 0xB6: case 0xB7: case 0xB8: {
            int off = w & 0x7FFFFF;
            if (off & 0x400000) off -= 0x800000;
            int jump = 1;
            if (op != 0xB6) { Value v = pop(); int t = vtrue(v); vunref(v); jump = (op == 0xB7) ? t : !t; }
            pc = jump ? pc + off : pc + 1;
            break;
        }
        case 0xBA: { /* pushenv */
            Value t = pop();
            int cnt; Inst **l = target_list(t, &fr, &cnt);
            vunref(t);
            if (env_top + ne >= 128) vm_error("with nesting");
            env[ne] = (Env){ l, cnt, 0, fr.self, fr.other };
            ne++; env_top++;
            int off = w & 0x7FFFFF;
            if (off & 0x400000) off -= 0x800000;
            if (cnt == 0) { pc += off; break; }   /* lands on popenv, which ends the loop */
            fr.other = fr.self;
            fr.self = l[0];
            pc++;
            break;
        }
        case 0xBB: { /* popenv */
            if (ne <= 0) vm_error("popenv without env");
            Env *e = &env[ne - 1];
            int brk = (w & 0xFFFFFF) == 0xF00000;
            if (!brk) {
                while (++e->i < e->n && e->list[e->i]->dead) {}
            }
            if (!brk && e->i < e->n) {
                fr.self = e->list[e->i];
                int off = w & 0x7FFFFF;
                if (off & 0x400000) off -= 0x800000;
                pc += off;
            } else {
                fr.self = e->self; fr.other = e->other;
                free(e->list); ne--; env_top--;
                pc++;
            }
            break;
        }
        case 0xC0: case 0xC1: case 0xC2: case 0xC3: {
            switch (t1) {
            case 0: { double d; memcpy(&d, &c[pc + 1], 8); push(vreal(d)); pc += 3; break; }
            case 1: { float fl; memcpy(&fl, &c[pc + 1], 4); push(vreal(fl)); pc += 2; break; }
            case 2: case 4: push(vreal((int32_t)c[pc + 1])); pc += 2; break;
            case 3: { int64_t q; memcpy(&q, &c[pc + 1], 8); push(vreal((double)q)); pc += 3; break; }
            case 6: push(vcstr(c[pc + 1])); pc += 2; break;
            case 0xF: push(vreal((int16_t)(w & 0xFFFF))); pc++; break;
            case 5: {
                int16_t inst = (int16_t)(w & 0xFFFF);
                uint32_t ref = c[pc + 1];
                int vt = ref >> 24, name = ref & 0xFFFFFF, target = inst, idx = -1;
                if (op == 0xC2) target = -5;
                else if (op == 0xC1) target = -7;
                if (vt == 0x00) { Value i = pop(), t = pop(); idx = vint(i); target = (int)vnum(t); vunref(i); vunref(t); }
                else if (vt == 0x80) { Value t = pop(); target = (int)vnum(t); vunref(t); }
                push(get_var(target, name, idx, &fr));
                pc += 2; break;
            }
            default: vm_error("bad push type %d", t1);
            }
            break;
        }
        case 0xD9: {
            Value r = call_fn(c[pc + 1], w & 0xFFFF, &fr);
            push(r);
            pc += 2; break;
        }
        case 0xFF: pc++; break;
        default:
            vm_error("bad opcode %02x at %d in code %d", op, pc, code);
        }
    }
#ifndef NDS
    if (vm_codeprof) vm_codeprof[code] += vm_icount - ic0;
    if (vm_selfprof) vm_selfprof[code] += vm_icount - ic0 - vm_child;
    vm_child = child0 + (vm_icount - ic0);
#endif
    while (ne > 0) { free(env[--ne].list); env_top--; }
    if (sp > base) { /* ret value already popped */ }
    while (sp > base) vunref(stk[--sp]);
    varmap_free(&fr.locals);
    code_pin(code, -1);
    cur_frame = save;
    depth--;
    return ret;
}

Value script_call(int script, Inst *self, Inst *other, Value *args, int argc) {
    if (script < 0 || script >= n_scripts) return vreal(0);
    return vm_run(script_code[script], self, other, args, argc, cur_frame ? cur_frame->ev_type : -1,
                  cur_frame ? cur_frame->ev_sub : 0, cur_frame ? cur_frame->ev_obj : -1);
}

void vm_reset_stack(void) {
    while (sp > 0) vunref(stk[--sp]);
    depth = 0;
    cur_frame = 0;
    while (env_top > 0) free(env_stack[--env_top].list);
}
