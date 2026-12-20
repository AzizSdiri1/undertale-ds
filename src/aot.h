/* Support for game code compiled ahead of time.

   tools/aot.py translates the bytecode of each code entry into a C function with the same
   behaviour as vm_run (vm.c): the VM stack becomes C variables, numbers the compiler can prove
   are numbers stay plain doubles, `var` locals become C locals, and variable references are
   resolved at build time.  Everything here mirrors the interpreter exactly; when in doubt the
   generated code calls back into it (vm_get_var, vm_set_var, vm_binop). */
#pragma once
#include "rt.h"
#include <math.h>
#include <string.h>

typedef Value (*AotFn)(Inst *self, Inst *other, Value *args, int argc, int ev_type, int ev_sub, int ev_obj);
uint32_t aot_code_sig(const CodeEnt *c, int n);

/* vm.c */
extern int vm_depth;
extern uint32_t vm_icount;
extern BuiltinFn *vm_fn_of;
Value vm_get_var(int target, int name, int idx, Frame *f);
void vm_set_var(int target, int name, int idx, Value v, Frame *f);    /* consumes v */
void vm_set_one(Value *s, int idx, Value v);                          /* consumes v */
Value vm_binop(int op, Value a, Value b);                             /* consumes a and b */
Inst **vm_target_list(Value t, Frame *f, int *n);                     /* consumes t */
Value vm_unimpl(int ref);

typedef struct { Inst **list; int n, i; Inst *self, *other; } AotEnv;   /* one `with` level */

/* ------------------------------------------------------------------ numbers */
static inline double aot_rnd(double d) { return floor(d + 0.5); }
static inline int aot_ri(double d) { return (int)floor(d + 0.5); }
/* d > 0.5 without a floating point compare (vtrue) */
static inline int aot_true(double d) {
    uint64_t b; memcpy(&b, &d, 8);
    return !(b >> 63) && b > 0x3FE0000000000000ull;
}
static inline int aot_same(double a, double b) { uint64_t x, y; memcpy(&x, &a, 8); memcpy(&y, &b, 8); return x == y; }
static inline int aot_req(double a, double b) { return aot_same(a, b) || fabs(a - b) <= 1e-5; }
static inline int aot_rcmp(double a, double b) {
    if (aot_same(a, b) || fabs(a - b) <= 1e-5) return 0;
    return a < b ? -1 : 1;
}
static inline double aot_div(double x, double y) { if (y == 0) vm_error("division by zero"); return x / y; }
static inline double aot_idiv(double x, double y) { if (y == 0) vm_error("div by zero"); return trunc(x / y); }
static inline double aot_mod(double x, double y) { if (y == 0) vm_error("mod by zero"); return fmod(x, y); }
#define AOT_BIT(x, op, y) ((double)((int64_t)aot_rnd(x) op (int64_t)aot_rnd(y)))
static inline double aot_bnot(double x) { return (double)(~(int64_t)aot_rnd(x)); }

/* ------------------------------------------------------------------ variables */
/* instance/local read: undefined reads as 0 (get_var) */
static inline Value aot_rd(const Value *s) {
    if (s->t == VT_UNDEF) return vreal(0);
    vref(*s); return *s;
}
static inline Value aot_rdg(const Value *s) { vref(*s); return *s; }
/* indexed read (idx < 0 means "no index", as in the interpreter) */
static inline Value aot_rdx(const Value *s, int idx, int global) {
    if (idx < 0) return global ? aot_rdg(s) : aot_rd(s);
    if (s->t != VT_ARR) { if (idx == 0) { vref(*s); return *s; } return vreal(0); }
    Value *e = arr_at(s->a, idx / 32000, idx % 32000, 0);
    if (!e) return vreal(0);
    vref(*e); return *e;
}
/* store, consuming v */
static inline void aot_put(Value *s, int idx, Value v) {
    if (idx < 0) { Value old = *s; *s = v; vunref(old); }
    else vm_set_one(s, idx, v);
}
/* instance variables (not builtin ones) */
static inline Value aot_iget(Inst *i, int name, int idx) {
    Value *s = i ? varmap_get(&i->vars, name, 0) : 0;
    if (!s) return vreal(0);
    return aot_rdx(s, idx, 0);
}
static inline void aot_iset(Inst *i, int name, int idx, Value v) {
    if (!i) { dbg("set %s on missing instance", names[name]); vunref(v); return; }
    aot_put(varmap_get(&i->vars, name, 1), idx, v);
}
/* builtin variables (bv = index into world.c's bv_names) */
static inline Value aot_bget(Inst *i, int bv, int idx) {
    Value out;
    if (bvar_get(bv, i, idx, &out)) return out;
    return vreal(0);
}
static inline void aot_bset(Inst *i, int bv, int idx, Value v) { bvar_set(bv, i, idx, v); vunref(v); }
static inline double aot_alarm(Inst *i, int idx) {
    int k = idx < 0 ? 0 : idx;
    return !i ? 0 : k < 12 ? i->alarm[k] : -1;
}
static inline void aot_set_alarm(Inst *i, int idx, double v) {
    int k = idx < 0 ? 0 : idx;
    if (i && k < 12) i->alarm[k] = (int)floor(v + 0.5);
}
/* script arguments */
static inline Value aot_arg(Frame *f, int k) {
    if (k < 0) k = 0;
    if (k < f->argc) { vref(f->args[k]); return f->args[k]; }
    return vreal(0);
}
static inline void aot_setarg(Frame *f, int k, Value v) {
    if (k < 0) k = 0;
    if (k < f->argc) { Value old = f->args[k]; f->args[k] = v; vunref(old); }
    else vunref(v);
}

/* ------------------------------------------------------------------ calls */
#ifdef AUTOPLAY
void vm_fnprof_add(int ref, uint32_t ticks);   /* DS test builds: time spent per function */
#endif
static inline Value aot_call(int ref, Value *a, int n, Frame *f) {
    BuiltinFn fn = vm_fn_of[ref];
    if (!fn) return vm_unimpl(ref);
    cur_frame = f;
#ifdef AUTOPLAY
    uint32_t t0 = plat_ticks();
    Value r = fn(f->self, f->other, a, n);
    vm_fnprof_add(ref, plat_ticks() - t0);
    return r;
#else
    return fn(f->self, f->other, a, n);
#endif
}
