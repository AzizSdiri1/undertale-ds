#!/usr/bin/env python3
"""Ahead-of-time compiler: GameMaker 1.4 bytecode (code.bin written by convert.py) -> C.

usage: aot.py <converted data folder> <output folder> [--select FILE] [--profile FILE --budget BYTES] [--chunk N]

Each code entry becomes a C function that behaves exactly like vm_run() interpreting it
(see src/aot.h for the runtime side):

  * the VM stack is replaced by C variables: stack slot k is `d<k>` (a double, when the
    compiler can prove the value is a number) or `v<k>` (a Value);
  * constants are folded in, compares feed branches directly;
  * `var` locals become C locals (doubles when only numbers are ever stored in them);
  * variable references are resolved at build time: builtin variables such as x or
    image_index become field accesses, script arguments index the argument array,
    globals index the global table;
  * calls to other compiled scripts are direct C calls.

Anything unusual (dynamic instance targets, other objects' variables) goes through the
interpreter's own functions, so behaviour stays identical.  Code entries the compiler cannot
analyse (inconsistent stack depths) are left out and keep running in the interpreter.

The generated files contain the game's logic: like out/, never commit or share them.
"""
import argparse
import math
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, '..', 'src')

# ---------------------------------------------------------------------------- inputs


def load_code(d):
    b = open(os.path.join(d, 'code.bin'), 'rb').read()
    n = struct.unpack_from('<i', b, 0)[0]
    ents = [struct.unpack_from('<iiii', b, 4 + 16 * i) for i in range(n)]
    base = 4 + 16 * n
    return b, base, ents


def load_names(d):
    b = open(os.path.join(d, 'names.bin'), 'rb').read()
    n = struct.unpack_from('<i', b, 0)[0]
    out, p = [], 4
    for _ in range(n):
        ln = struct.unpack_from('<H', b, p)[0]
        out.append(b[p + 2:p + 2 + ln].decode('utf-8', 'replace'))
        p += 2 + ln
    return out


def load_strings(d):
    b = open(os.path.join(d, 'strings.bin'), 'rb').read()
    n = struct.unpack_from('<i', b, 0)[0]
    tab = 4
    data = 4 + 8 * n

    def get(i):
        o = data + struct.unpack_from('<i', b, tab + 4 * i)[0]
        ln = struct.unpack_from('<I', b, o)[0]
        return b[o + 4:o + 4 + ln].decode('utf-8', 'replace')
    return get


def code_sig(ents):
    """Same fingerprint as aot_code_sig() in vm.c."""
    h = 0x811C9DC5
    for off, ln, _, _ in ents:
        for byte in struct.pack('<II', off & 0xFFFFFFFF, ln & 0xFFFFFFFF):
            h = ((h ^ byte) * 0x01000193) & 0xFFFFFFFF
    return h


def builtin_var_names():
    """bv_names[] from world.c, in order (the index is what bvar_get takes)."""
    s = open(os.path.join(SRC, 'world.c'), encoding='utf-8').read()
    m = re.search(r'bv_names\[BV_COUNT\]\s*=\s*\{(.*?)\};', s, re.S)
    return re.findall(r'"([^"]+)"', m.group(1))


def real_builtins():
    """Builtin functions that always return a number (their C body has no `return` besides R())."""
    s = open(os.path.join(SRC, 'builtins.c'), encoding='utf-8').read()
    bodies = {}
    for m in re.finditer(r'^F\((\w+)\)\s*\{', s, re.M):
        i, depth = m.end(), 1
        while depth:
            c = s[i]
            depth += c == '{'
            depth -= c == '}'
            i += 1
        bodies['f_' + m.group(1)] = s[m.end():i]
    for stub in ('f_stub', 'f_stub_m1'):
        bodies.setdefault(stub, 'R(0);')
    table = s[s.index('static const BI table[]'):]
    table = table[:table.index('};')]
    real = set()
    for m in re.finditer(r'E\((\w+)\)|\{\s*"(\w+)",\s*(f_\w+)\s*\}', table):
        name, fn = (m.group(1), 'f_' + m.group(1)) if m.group(1) else (m.group(2), m.group(3))
        body = bodies.get(fn)
        if body is not None and 'return' not in body:
            real.add(name)
    return real


# ---------------------------------------------------------------------------- decoding

BRANCH = (0xB6, 0xB7, 0xB8)
PUSHES = (0xC0, 0xC1, 0xC2, 0xC3)


class Ins:
    __slots__ = ('pc', 'op', 't1', 't2', 'w', 'size', 'a', 'b')


def s23(w):
    off = w & 0x7FFFFF
    return off - 0x800000 if off & 0x400000 else off


def decode(words):
    out, pc, n = [], 0, len(words)
    while pc < n:
        w = words[pc]
        i = Ins()
        i.pc, i.w, i.op, i.t1, i.t2 = pc, w, w >> 24, (w >> 16) & 0xF, (w >> 20) & 0xF
        i.a = i.b = None
        op = i.op
        if op in (0x45, 0xD9):
            i.size = 2
        elif op in PUSHES:
            i.size = 3 if i.t1 in (0, 3) else 1 if i.t1 == 0xF else 2
        elif op in (0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
                    0x84, 0x86, 0x9C, 0x9D, 0x9E, 0xB6, 0xB7, 0xB8, 0xBA, 0xBB, 0xFF):
            i.size = 1
        else:
            raise ValueError('bad opcode %02x at %d' % (op, pc))
        if pc + i.size > n:
            raise ValueError('truncated instruction')
        i.a = words[pc + 1] if i.size > 1 else None
        i.b = words[pc + 2] if i.size > 2 else None
        out.append(i)
        pc += i.size
    return out


def i16(w):
    w &= 0xFFFF
    return w - 0x10000 if w & 0x8000 else w


def clit(x):
    """C literal for a double."""
    if x != x or x in (float('inf'), float('-inf')):
        raise ValueError('non-finite constant')
    if x == int(x) and abs(x) < 1e15:
        return '%d.0' % int(x) if x != 0 or math.copysign(1, x) > 0 else '-0.0'
    return repr(float(x))


class Unsupported(Exception):
    pass


# ---------------------------------------------------------------------------- per-function compiler

SIMPLE_FIELDS_R = {  # builtin instance variable -> (C field, C type) for direct reads
    'x': 'x', 'y': 'y', 'xprevious': 'xprev', 'yprevious': 'yprev', 'xstart': 'xstart', 'ystart': 'ystart',
    'hspeed': 'hspeed', 'vspeed': 'vspeed', 'speed': 'speed', 'direction': 'direction', 'friction': 'friction',
    'gravity': 'gravity', 'gravity_direction': 'gravdir', 'image_index': 'image_index',
    'image_speed': 'image_speed', 'image_xscale': 'xscale', 'image_yscale': 'yscale', 'image_angle': 'angle',
    'image_alpha': 'alpha', 'image_blend': 'blend', 'sprite_index': 'sprite', 'mask_index': 'mask',
    'depth': 'depth', 'visible': 'visible', 'solid': 'solid', 'persistent': 'persistent', 'id': 'id',
    'object_index': 'obj', 'path_index': 'path', 'path_position': 'path_pos', 'path_speed': 'path_speed',
    'path_scale': 'path_scale',
}
SIMPLE_FIELDS_W = {  # direct writes without side effects in bvar_set: field -> conversion
    'x': ('x', ''), 'y': ('y', ''), 'xprevious': ('xprev', ''), 'yprevious': ('yprev', ''),
    'xstart': ('xstart', ''), 'ystart': ('ystart', ''), 'friction': ('friction', ''), 'gravity': ('gravity', ''),
    'gravity_direction': ('gravdir', ''), 'image_index': ('image_index', ''), 'image_speed': ('image_speed', ''),
    'image_xscale': ('xscale', ''), 'image_yscale': ('yscale', ''), 'image_angle': ('angle', ''),
    'image_alpha': ('alpha', ''), 'depth': ('depth', ''), 'image_blend': ('blend', 'int'),
    'sprite_index': ('sprite', 'int'), 'mask_index': ('mask', 'int'), 'visible': ('visible', 'bool'),
    'solid': ('solid', 'bool'), 'persistent': ('persistent', 'bool'), 'path_position': ('path_pos', ''),
    'path_speed': ('path_speed', ''), 'path_scale': ('path_scale', ''),
}


class Ctx:
    """Global knowledge shared by all functions."""

    def __init__(self, names, bvars, realfns, compiled, textdata_codes):
        self.names = names
        self.bv = {n: i for i, n in enumerate(bvars)}
        self.realfns = realfns
        self.compiled = compiled          # set of code ids that get a C function
        self.textdata = textdata_codes    # always go through vm_run (special-cased there)
        self.argk = {}
        for i, n in enumerate(names):
            if n == 'argument':
                self.argk[i] = 'idx'
            elif n == 'argument_count':
                self.argk[i] = 'count'
            elif n.startswith('argument') and n[8:9].isdigit():
                self.argk[i] = int(re.match(r'\d+', n[8:]).group(0))


class Fn:
    def __init__(self, ctx, cid, words):
        self.ctx = ctx
        self.cid = cid
        self.ins = decode(words)
        self.n = len(words)
        self.at = {i.pc: i for i in self.ins}
        self.next = {}
        for k, i in enumerate(self.ins):
            self.next[i.pc] = self.ins[k + 1].pc if k + 1 < len(self.ins) else self.n
        # leaders
        lead = {0}
        for i in self.ins:
            nx = self.next[i.pc]
            if i.op in BRANCH or i.op in (0xBA, 0xBB):
                tgt = i.pc + s23(i.w)
                if i.op == 0xBB and (i.w & 0xFFFFFF) == 0xF00000:
                    tgt = None
                if tgt is not None:
                    if tgt < 0 or tgt > self.n or (tgt < self.n and tgt not in self.at):
                        raise Unsupported('branch into the middle of an instruction')
                    lead.add(tgt)
                lead.add(nx)
            elif i.op in (0x9C, 0x9D):
                lead.add(nx)
        self.leaders = sorted(p for p in lead if p < self.n)
        self.is_leader = set(self.leaders)
        self.locV = set()     # locals that need a Value
        self.locals = set()   # every local name id used
        self.maxd = 0
        self.maxenv = 0
        self.uses_ci = False

    # ------------------------------------------------------------------ helpers
    def nm(self, k):
        return self.ctx.names[k]

    def emit(self, s):
        if self.out is not None:
            self.out.append(s)

    def slot(self, k):
        self.maxd = max(self.maxd, k + 1)

    @staticmethod
    def typ(e):
        return 'V' if e[0] in ('s', 'v') else 'R'

    def as_d(self, e):
        k = e[0]
        if k == 'c':
            return clit(e[1])
        if k == 'd':
            return 'd%d' % e[1]
        if k == 'b':
            return '((double)ci)'
        if k == 'v':
            return 'vnum(v%d)' % e[1]
        if k == 's':
            return 'vnum(vcstr(%d))' % e[1]
        raise AssertionError(e)

    def as_v(self, e):
        k = e[0]
        if k == 'c':
            return 'vreal(%s)' % clit(e[1])
        if k == 'd':
            return 'vreal(d%d)' % e[1]
        if k == 'b':
            return 'vreal(ci)'
        if k == 'v':
            return 'v%d' % e[1]
        if k == 's':
            return 'vcstr(%d)' % e[1]
        raise AssertionError(e)

    def release(self, e):
        if e[0] == 'v':
            self.emit('vunref(v%d);' % e[1])

    def as_int(self, e):
        """vint(): rounded integer (used for array indices)."""
        if e[0] == 'c':
            return str(int(math.floor(e[1] + 0.5)))
        if e[0] == 'v':
            return 'vint(v%d)' % e[1]
        return 'aot_ri(%s)' % self.as_d(e)

    def as_target(self, e):
        """(int)vnum(t): instance target, constant when possible."""
        if e[0] == 'c':
            return int(e[1]), None
        if e[0] == 'v':
            return None, '(int)vnum(v%d)' % e[1]
        return None, '(int)(%s)' % self.as_d(e)

    def cond(self, e):
        k = e[0]
        if k == 'b':
            return 'ci'
        if k == 'c':
            return '1' if e[1] > 0.5 else '0'
        if k == 'd':
            return 'aot_true(d%d)' % e[1]
        if k == 'v':
            return 'vtrue(v%d)' % e[1]
        return '0'   # string constant: vtrue() is false for non-numbers

    def transfer(self, st, tgt, env):
        """Leave the current block towards leader tgt: canonicalise the stack."""
        if tgt >= self.n:
            for e in st:
                self.release(e)
            self.emit('goto L_exit;')
            return
        types = [self.typ(e) for e in st]
        old = self.state.get(tgt)
        if old is None:
            new = (tuple(types), env)
        else:
            if len(old[0]) != len(types) or old[1] != env:
                raise Unsupported('inconsistent stack at %d' % tgt)
            new = (tuple('V' if a == 'V' or b == 'V' else 'R' for a, b in zip(old[0], types)), env)
        if new != old:
            self.state[tgt] = new
            self.work.add(tgt)
        want = self.state[tgt][0]
        for k, e in enumerate(st):
            self.slot(k)
            if want[k] == 'R':
                if e[0] == 'c':
                    self.emit('d%d = %s;' % (k, clit(e[1])))
                elif e[0] == 'b':
                    self.emit('d%d = ci;' % k)
            else:
                if e[0] in ('c', 'b', 'd', 's'):
                    self.emit('v%d = %s;' % (k, self.as_v(e)))
        self.emit('goto L%d;' % tgt)

    # ------------------------------------------------------------------ variable access
    def inst_expr(self, target):
        return {-1: 'fr.self', -6: 'fr.self', -2: 'fr.other'}.get(target)

    def read_var(self, k, target, dyn, name, idx):
        """Emit a read into slot k.  idx: C int expression or None.  Returns the entry."""
        self.slot(k)
        nm = self.nm(name)
        ix = idx if idx is not None else '-1'
        if dyn is not None:
            self.emit('v%d = vm_get_var(%s, %d, %s, &fr);' % (k, dyn, name, ix))
            return ('v', k)
        if target == -7:
            self.locals.add(name)
            if name in self.locV:
                self.emit('v%d = aot_rdx(&vL%d, %s, 0);' % (k, name, ix))
                return ('v', k)
            if idx is not None:
                self.locV.add(name)   # indexed: must be an array
                self.emit('v%d = vreal(0);' % k)
                return ('v', k)
            self.emit('d%d = dL%d;' % (k, name))
            return ('d', k)
        if target == -5:
            self.emit('v%d = aot_rdx(&globals[%d], %s, 1);' % (k, name, ix))
            return ('v', k)
        ie = self.inst_expr(target)
        if ie is None:
            self.emit('v%d = vm_get_var(%d, %d, %s, &fr);' % (k, target, name, ix))
            return ('v', k)
        ak = self.ctx.argk.get(name)
        if ak is not None:
            if ak == 'count':
                self.emit('d%d = fr.argc;' % k)
                return ('d', k)
            kk = ix if ak == 'idx' else str(ak)
            self.emit('v%d = aot_arg(&fr, %s);' % (k, kk))
            return ('v', k)
        bv = self.ctx.bv.get(nm)
        if bv is not None:
            if nm == 'alarm':
                self.emit('d%d = aot_alarm(%s, %s);' % (k, ie, ix))
                return ('d', k)
            if idx is None and nm in SIMPLE_FIELDS_R:
                self.emit('d%d = %s ? (double)%s->%s : 0.0;' % (k, ie, ie, SIMPLE_FIELDS_R[nm]))
                return ('d', k)
            self.emit('v%d = aot_bget(%s, %d, %s);' % (k, ie, bv, ix))
            return ('v', k)
        self.emit('v%d = aot_iget(%s, %d, %s);' % (k, ie, name, ix))
        return ('v', k)

    def write_var(self, target, dyn, name, idx, e):
        """Emit a store of entry e (consumed)."""
        nm = self.nm(name)
        ix = idx if idx is not None else '-1'
        if dyn is not None:
            self.emit('vm_set_var(%s, %d, %s, %s, &fr);' % (dyn, name, ix, self.as_v(e)))
            return
        if target == -7:
            self.locals.add(name)
            if idx is not None or self.typ(e) == 'V':
                self.locV.add(name)
            if name in self.locV:
                self.emit('aot_put(&vL%d, %s, %s);' % (name, ix, self.as_v(e)))
            else:
                self.emit('dL%d = %s;' % (name, self.as_d(e)))
            return
        if target == -5:
            bv = self.ctx.bv.get(nm)
            if bv is not None:
                self.emit('aot_bset(fr.self, %d, %s, %s);' % (bv, ix, self.as_v(e)))
            else:
                self.emit('aot_put(&globals[%d], %s, %s);' % (name, ix, self.as_v(e)))
            return
        ie = self.inst_expr(target)
        if ie is None:
            self.emit('vm_set_var(%d, %d, %s, %s, &fr);' % (target, name, ix, self.as_v(e)))
            return
        ak = self.ctx.argk.get(name)
        if ak is not None:
            if ak == 'count':
                self.release(e)
                return
            kk = ix if ak == 'idx' else str(ak)
            self.emit('aot_setarg(&fr, %s, %s);' % (kk, self.as_v(e)))
            return
        bv = self.ctx.bv.get(nm)
        if bv is not None:
            if nm == 'alarm':
                self.emit('aot_set_alarm(%s, %s, %s);' % (ie, ix, self.as_d(e)))
                self.release(e)
                return
            if idx is None and nm in SIMPLE_FIELDS_W:
                f, conv = SIMPLE_FIELDS_W[nm]
                x = self.as_d(e)
                val = {'': x, 'int': '(int)(%s)' % x, 'bool': '(%s) > 0.5' % x}[conv]
                self.emit('if (%s) %s->%s = %s;' % (ie, ie, f, val))
                self.release(e)
                return
            self.emit('aot_bset(%s, %d, %s, %s);' % (ie, bv, ix, self.as_v(e)))
            return
        self.emit('aot_iset(%s, %d, %s, %s);' % (ie, name, ix, self.as_v(e)))

    # ------------------------------------------------------------------ one basic block
    def block(self, start):
        types, env = self.state[start]
        st = [('d', k) if t == 'R' else ('v', k) for k, t in enumerate(types)]
        for k in range(len(st)):
            self.slot(k)
        pc = start
        count = 0
        body_start = len(self.out) if self.out is not None else 0
        while True:
            i = self.at[pc]
            count += 1
            op, t1, w = i.op, i.t1, i.w
            nx = self.next[pc]
            d = len(st)

            def pop():
                if not st:
                    raise Unsupported('stack underflow at %d' % pc)
                return st.pop()

            if op == 0x07:      # conv
                e = pop()
                k = len(st)
                t2 = i.t2
                rnd = (t2 in (2, 3)) and t1 not in (2, 3, 4)
                if t2 == 4:
                    if e[0] == 'c':
                        e = ('c', 1.0 if e[1] > 0.5 else 0.0)
                    elif e[0] == 'd':
                        self.emit('d%d = aot_true(d%d);' % (k, k))
                    elif e[0] == 'v':
                        self.emit('if (v%d.t == VT_REAL) v%d = vreal(aot_true(v%d.r));' % (k, k, k))
                elif rnd:
                    if e[0] == 'c':
                        e = ('c', float(math.floor(e[1] + 0.5)))
                    elif e[0] == 'd':
                        self.emit('d%d = aot_rnd(d%d);' % (k, k))
                    elif e[0] == 'v':
                        self.emit('if (v%d.t == VT_REAL) v%d.r = aot_rnd(v%d.r);' % (k, k, k))
                st.append(e)
            elif op in (0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x13, 0x14):
                b = pop()
                a = pop()
                k = len(st)
                self.slot(k)
                ra, rb = self.typ(a) == 'R', self.typ(b) == 'R'
                numeric = (ra and rb) or op not in (0x08, 0x0C) or (op == 0x08 and ra)
                if numeric:
                    if a[0] == 'c' and b[0] == 'c' and op in (0x08, 0x0C, 0x0D):
                        x, y = a[1], b[1]
                        st.append(('c', x * y if op == 0x08 else x + y if op == 0x0C else x - y))
                    else:
                        x, y = self.as_d(a), self.as_d(b)
                        ex = {0x08: '%s * %s', 0x0C: '%s + %s', 0x0D: '%s - %s', 0x09: 'aot_div(%s, %s)',
                              0x0A: 'aot_idiv(%s, %s)', 0x0B: 'aot_mod(%s, %s)', 0x0E: 'AOT_BIT(%s, &, %s)',
                              0x0F: 'AOT_BIT(%s, |, %s)', 0x10: 'AOT_BIT(%s, ^, %s)',
                              0x13: 'AOT_BIT(%s, <<, %s)', 0x14: 'AOT_BIT(%s, >>, %s)'}[op] % (x, y)
                        if a[0] == 'v' or b[0] == 'v':
                            self.emit('{ double r_ = %s; ' % ex)
                            self.release(a)
                            self.release(b)
                            self.emit('d%d = r_; }' % k)
                        else:
                            self.emit('d%d = %s;' % (k, ex))
                        st.append(('d', k))
                else:
                    self.emit('v%d = vm_binop(%d, %s, %s);' % (k, op, self.as_v(a), self.as_v(b)))
                    st.append(('v', k))
            elif op == 0x11:    # neg
                e = pop()
                k = len(st)
                if e[0] == 'c':
                    st.append(('c', -e[1]))
                else:
                    self.slot(k)
                    if e[0] == 'v':
                        self.emit('{ double r_ = -vnum(v%d); vunref(v%d); d%d = r_; }' % (k, k, k))
                    else:
                        self.emit('d%d = -%s;' % (k, self.as_d(e)))
                    st.append(('d', k))
            elif op == 0x12:    # not
                e = pop()
                k = len(st)
                self.slot(k)
                if t1 == 4:
                    if e[0] == 'c':
                        st.append(('c', 0.0 if e[1] > 0.5 else 1.0))
                        pc = nx
                        if self._end(pc, st, env):
                            break
                        continue
                    self.emit('ci = !(%s);' % self.cond(e))
                    self.uses_ci = True
                    self.release(e)
                    self.emit('d%d = ci;' % k)
                else:
                    self.emit('{ double r_ = aot_bnot(%s); ' % self.as_d(e))
                    self.release(e)
                    self.emit('d%d = r_; }' % k)
                st.append(('d', k))
            elif op == 0x15:    # cmp
                b = pop()
                a = pop()
                k = len(st)
                self.slot(k)
                kind = (w >> 8) & 0xFF
                if kind not in (1, 2, 3, 4, 5, 6):
                    raise Unsupported('bad compare')
                if self.typ(a) == 'R' and self.typ(b) == 'R':
                    x, y = self.as_d(a), self.as_d(b)
                    if kind == 3:
                        c = 'aot_req(%s, %s)' % (x, y)
                    elif kind == 4:
                        c = '!aot_req(%s, %s)' % (x, y)
                    else:
                        c = 'aot_rcmp(%s, %s) %s 0' % (x, y, {1: '<', 2: '<=', 5: '>=', 6: '>'}[kind])
                else:
                    x, y = self.as_v(a), self.as_v(b)
                    if kind == 3:
                        c = 'veq(%s, %s)' % (x, y)
                    elif kind == 4:
                        c = '!veq(%s, %s)' % (x, y)
                    else:
                        c = 'vcmp(%s, %s) %s 0' % (x, y, {1: '<', 2: '<=', 5: '>=', 6: '>'}[kind])
                self.uses_ci = True
                self.emit('ci = %s;' % c)
                self.release(a)
                self.release(b)
                nxi = self.at.get(nx)
                if nxi is not None and nxi.op in (0xB7, 0xB8) and nx not in self.is_leader:
                    st.append(('b', None))
                else:
                    self.emit('d%d = ci;' % k)
                    st.append(('d', k))
            elif op == 0x45:    # pop (store)
                inst = i16(w)
                vt, name = i.a >> 24, i.a & 0xFFFFFF
                idx = None
                if vt == 0x00:
                    if t1 == 5:
                        ie, te, v = pop(), pop(), pop()
                    else:
                        v, ie, te = pop(), pop(), pop()
                    target, dyn = self.as_target(te)
                    idx = self.as_int(ie)
                    if ie[0] == 'v' or te[0] == 'v':
                        # evaluate index and target before releasing them
                        self.emit('{ int ix_ = %s; int tg_ = %s; ' % (idx, dyn or str(target)))
                        self.release(ie)
                        self.release(te)
                        self.write_var(target if dyn is None else None, 'tg_' if dyn else None, name, 'ix_', v)
                        self.emit('}')
                    else:
                        self.write_var(target, dyn, name, idx, v)
                elif vt == 0x80:
                    if t1 == 5:
                        te, v = pop(), pop()
                    else:
                        v, te = pop(), pop()
                    target, dyn = self.as_target(te)
                    if te[0] == 'v':
                        self.emit('{ int tg_ = %s; ' % dyn)
                        self.release(te)
                        self.write_var(None, 'tg_', name, None, v)
                        self.emit('}')
                    else:
                        self.write_var(target, dyn, name, None, v)
                else:
                    v = pop()
                    self.write_var(inst, None, name, None, v)
            elif op == 0x84:    # pushi
                st.append(('c', float(i16(w))))
            elif op == 0x86:    # dup
                kk = (w & 0xFF) + 1
                if kk > len(st):
                    raise Unsupported('dup underflow')
                base = len(st) - kk
                for j in range(kk):
                    e = st[base + j]
                    dk = len(st)
                    self.slot(dk)
                    if e[0] in ('c', 's'):
                        st.append(e)
                    elif e[0] == 'd':
                        self.emit('d%d = d%d;' % (dk, e[1]))
                        st.append(('d', dk))
                    elif e[0] == 'v':
                        self.emit('v%d = v%d; vref(v%d);' % (dk, e[1], dk))
                        st.append(('v', dk))
                    else:
                        self.emit('d%d = ci;' % dk)
                        st.append(('d', dk))
            elif op == 0x9C:    # ret
                e = pop()
                self.emit('vunref(ret); ret = %s;' % self.as_v(e))
                for x in st:
                    self.release(x)
                self.emit('goto L_exit;')
                break
            elif op == 0x9D:    # exit
                for x in st:
                    self.release(x)
                self.emit('goto L_exit;')
                break
            elif op == 0x9E:    # popz
                self.release(pop())
            elif op in BRANCH:
                tgt = pc + s23(w)
                if op == 0xB6:
                    self.transfer(st, tgt, env)
                    break
                e = pop()
                c = self.cond(e)
                if e[0] == 'v':
                    self.uses_ci = True
                    self.emit('ci = %s; vunref(v%d);' % (c, e[1]))
                    c = 'ci'
                if op == 0xB8:
                    c = '!(%s)' % c
                self.emit('if (%s) {' % c)
                self.transfer(list(st), tgt, env)
                self.emit('}')
                self.transfer(st, nx, env)
                break
            elif op == 0xBA:    # pushenv
                e = pop()
                tgt = pc + s23(w)
                self.maxenv = max(self.maxenv, env + 1)
                self.emit('env[%d].list = vm_target_list(%s, &fr, &env[%d].n); env[%d].i = 0; '
                          'env[%d].self = fr.self; env[%d].other = fr.other; ne = %d;'
                          % (env, self.as_v(e), env, env, env, env, env + 1))
                self.emit('if (env[%d].n == 0) {' % env)
                self.transfer(list(st), tgt, env + 1)
                self.emit('}')
                self.emit('fr.other = fr.self; fr.self = env[%d].list[0];' % env)
                self.transfer(st, nx, env + 1)
                break
            elif op == 0xBB:    # popenv
                if env <= 0:
                    raise Unsupported('popenv outside with')
                e_ = env - 1
                restore = ('fr.self = env[%d].self; fr.other = env[%d].other; free(env[%d].list); ne = %d;'
                           % (e_, e_, e_, e_))
                if (w & 0xFFFFFF) == 0xF00000:
                    self.emit(restore)
                    self.transfer(st, nx, e_)
                    break
                tgt = pc + s23(w)
                self.emit('while (++env[%d].i < env[%d].n && env[%d].list[env[%d].i]->dead) {}' % (e_, e_, e_, e_))
                self.emit('if (env[%d].i < env[%d].n) { fr.self = env[%d].list[env[%d].i];' % (e_, e_, e_, e_))
                self.transfer(list(st), tgt, env)
                self.emit('}')
                self.emit(restore)
                self.transfer(st, nx, e_)
                break
            elif op in PUSHES:
                if t1 == 0:
                    st.append(('c', struct.unpack('<d', struct.pack('<II', i.a, i.b))[0]))
                elif t1 == 1:
                    st.append(('c', float(struct.unpack('<f', struct.pack('<I', i.a))[0])))
                elif t1 in (2, 4):
                    st.append(('c', float(struct.unpack('<i', struct.pack('<I', i.a))[0])))
                elif t1 == 3:
                    st.append(('c', float(struct.unpack('<q', struct.pack('<II', i.a, i.b))[0])))
                elif t1 == 6:
                    st.append(('s', i.a))
                elif t1 == 0xF:
                    st.append(('c', float(i16(w))))
                elif t1 == 5:
                    inst = i16(w)
                    vt, name = i.a >> 24, i.a & 0xFFFFFF
                    target = -5 if op == 0xC2 else -7 if op == 0xC1 else inst
                    if vt == 0x00:
                        ie, te = pop(), pop()
                        k = len(st)
                        target, dyn = self.as_target(te)
                        idx = self.as_int(ie)
                        if ie[0] == 'v' or te[0] == 'v':
                            self.emit('{ int ix_ = %s; int tg_ = %s; ' % (idx, dyn or str(target)))
                            self.release(ie)
                            self.release(te)
                            st.append(self.read_var(k, target if dyn is None else None, 'tg_' if dyn else None,
                                                    name, 'ix_'))
                            self.emit('}')
                        else:
                            st.append(self.read_var(k, target, dyn, name, idx))
                    elif vt == 0x80:
                        te = pop()
                        k = len(st)
                        target, dyn = self.as_target(te)
                        if te[0] == 'v':
                            self.emit('{ int tg_ = %s; ' % dyn)
                            self.release(te)
                            st.append(self.read_var(k, None, 'tg_', name, None))
                            self.emit('}')
                        else:
                            st.append(self.read_var(k, target, dyn, name, None))
                    else:
                        st.append(self.read_var(len(st), target, None, name, None))
                else:
                    raise Unsupported('bad push type %d' % t1)
            elif op == 0xD9:    # call
                argc = w & 0xFFFF
                if argc > len(st):
                    raise Unsupported('call underflow')
                args = [pop() for _ in range(argc)]   # args[0] = argument0 (top of stack)
                k = len(st)
                self.slot(k)
                ref = i.a
                n = max(argc, 1)
                fill = ' '.join('a_[%d] = %s;' % (j, self.as_v(a)) for j, a in enumerate(args))
                if ref & 0x80000000:
                    c = ref & 0x7FFFFFFF
                    if c in self.ctx.compiled and c not in self.ctx.textdata:
                        call = 'aot_c%d(fr.self, fr.other, a_, %d, fr.ev_type, fr.ev_sub, fr.ev_obj)' % (c, argc)
                    else:
                        call = 'vm_run(%d, fr.self, fr.other, a_, %d, fr.ev_type, fr.ev_sub, fr.ev_obj)' % (c, argc)
                    unref = ' '.join('vunref(a_[%d]);' % j for j in range(argc))
                    self.emit('{ Value a_[%d]; %s Value r_ = %s; cur_frame = &fr; %s v%d = r_; }'
                              % (n, fill, call, unref, k))
                    st.append(('v', k))
                else:
                    # all of them: script_execute passes the array on to a script, which may replace entries
                    unref = ' '.join('vunref(a_[%d]);' % j for j in range(argc))
                    real =self.nm(ref) in self.ctx.realfns
                    dst = 'd%d = r_.r;' % k if real else 'v%d = r_;' % k
                    self.emit('{ Value a_[%d]; %s Value r_ = aot_call(%d, a_, %d, &fr); %s %s }  /* %s */'
                              % (n, fill, ref, argc, unref, dst, self.nm(ref)))
                    st.append(('d', k) if real else ('v', k))
            elif op == 0xFF:
                pass
            else:
                raise Unsupported('opcode %02x' % op)
            pc = nx
            if self._end(pc, st, env):
                break
        if self.out is not None and count:
            self.out.insert(body_start, 'vm_icount += %d;' % count)

    def _end(self, pc, st, env):
        """Fallthrough into the next leader (or off the end)."""
        if pc >= self.n:
            for e in st:
                self.release(e)
            self.emit('goto L_exit;')
            return True
        if pc in self.is_leader:
            self.transfer(st, pc, env)
            return True
        return False

    # ------------------------------------------------------------------ whole function
    def analyse(self):
        if self.n == 0:           # empty code entry
            self.state, self.work = {}, set()
            return
        for _ in range(20):
            locv = set(self.locV)
            self.state = {0: ((), 0)}
            self.work = {0}
            self.out = None
            while self.work:
                p = min(self.work)
                self.work.discard(p)
                self.block(p)
            if self.locV == locv:
                return
        raise Unsupported('local types did not settle')

    def generate(self):
        self.analyse()
        self.out = []
        work_backup = self.work
        for p in self.leaders:
            if p not in self.state:
                continue          # unreachable
            self.emit('L%d:;' % p)
            self.work = set()
            self.block(p)
        self.work = work_backup
        body = self.out
        hdr = ['Value aot_c%d(Inst *self, Inst *other, Value *args, int argc, int ev_type, int ev_sub, int ev_obj) {'
               % self.cid,
               'Frame fr = { self, other, args, argc, {0, 0, 0}, ev_type, ev_sub, ev_obj };',
               'Frame *save_ = cur_frame; cur_frame = &fr;',
               'if (++vm_depth > 120) vm_error("recursion too deep");',
               'Value ret = vreal(0);']
        if self.maxd:
            hdr.append('double %s;' % ', '.join('d%d = 0' % k for k in range(self.maxd)))
            hdr.append('Value %s;' % ', '.join('v%d = {0}' % k for k in range(self.maxd)))
        if self.uses_ci:
            hdr.append('int ci = 0;')
        if self.maxenv:
            hdr.append('AotEnv env[%d]; int ne = 0;' % self.maxenv)
        for l in sorted(self.locals):
            if l in self.locV:
                hdr.append('Value vL%d = { VT_REAL, { 0 } };  /* %s */' % (l, self.nm(l)))
            else:
                hdr.append('double dL%d = 0;  /* %s */' % (l, self.nm(l)))
        tail = ['L_exit:;']
        if self.maxenv:
            tail.append('while (ne > 0) { ne--; free(env[ne].list); }')
        for l in sorted(self.locals):
            if l in self.locV:
                tail.append('vunref(vL%d);' % l)
        tail += ['varmap_free(&fr.locals);', 'cur_frame = save_; vm_depth--;', 'return ret;', '}']
        return '\n'.join(hdr + body + tail) + '\n'


# ---------------------------------------------------------------------------- driver


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('data')
    ap.add_argument('out')
    ap.add_argument('--select', help='file listing code entry names (or ids) to compile; default: all')
    ap.add_argument('--profile', action='append', default=[],
                    help='instruction profile from the PC host (UT_SELFPROF=FILE): compile the entries that '
                         'ran, the most instructions per bytecode byte first; may be given several times')
    ap.add_argument('--budget', type=int, default=0,
                    help='with --profile: stop at this many bytes of bytecode (the DS has room for about '
                         '200 KB: native Thumb code is roughly 3.5x larger)')
    ap.add_argument('--chunk', type=int, default=150, help='functions per generated C file')
    args = ap.parse_args()

    blob, base, ents = load_code(args.data)
    names = load_names(args.data)
    sget = load_strings(args.data)
    cnames = [sget(e[3]) for e in ents]
    textdata = {i for i, n in enumerate(cnames) if n.startswith('gml_Script_textdata_')}

    want = set(range(len(ents)))
    if args.select:
        want = set()
        idx = {n: i for i, n in enumerate(cnames)}
        for line in open(args.select):
            line = line.split('#')[0].strip()
            if not line:
                continue
            if line.isdigit():
                want.add(int(line))
            elif line in idx:
                want.add(idx[line])
    if args.profile:
        idx = {n: i for i, n in enumerate(cnames)}
        runs = {}
        for path in args.profile:
            for line in open(path):
                k, _, name = line.strip().partition(' ')
                if name in idx:
                    runs[idx[name]] = runs.get(idx[name], 0) + int(k)
        order = sorted(runs, key=lambda c: -runs[c] / max(ents[c][1], 4))
        total, got, used = sum(runs.values()), 0, 0
        picked = set()
        for c in order:
            if args.budget and used + ents[c][1] > args.budget:
                continue
            picked.add(c)
            used += ents[c][1]
            got += runs[c]
        want = picked if not args.select else want | picked
        print('profile: %d of %d entries that ran, %d bytes of bytecode, %.2f%% of the instructions'
              % (len(picked), len(runs), used, 100.0 * got / max(total, 1)))
    want -= textdata

    ctx = Ctx(names, builtin_var_names(), real_builtins(), set(want), textdata)
    words_of = {}
    for c in sorted(want):
        off, ln, _, _ = ents[c]
        words_of[c] = list(struct.unpack_from('<%dI' % (ln // 4), blob, base + off))

    # first pass: which entries compile at all (calls between compiled ones are direct)
    ok, skipped = {}, {}
    for c in sorted(want):
        try:
            ok[c] = Fn(ctx, c, words_of[c]).generate()
        except (Unsupported, ValueError) as ex:
            skipped[c] = str(ex)
    if skipped:
        ctx.compiled = set(ok)
        for c in sorted(ok):    # regenerate so nothing calls a function that does not exist
            ok[c] = Fn(ctx, c, words_of[c]).generate()

    os.makedirs(args.out, exist_ok=True)
    for f in os.listdir(args.out):
        if f.startswith('aot_') and f.endswith(('.c', '.h')):
            os.remove(os.path.join(args.out, f))
    proto = ''.join('Value aot_c%d(Inst *, Inst *, Value *, int, int, int, int);\n' % c for c in sorted(ok))
    with open(os.path.join(args.out, 'aot_protos.h'), 'w') as f:
        f.write('/* generated by tools/aot.py: do not edit, do not commit */\n#pragma once\n#include "aot.h"\n')
        f.write(proto)
    ids = sorted(ok)
    for k in range(0, len(ids), args.chunk):
        with open(os.path.join(args.out, 'aot_%03d.c' % (k // args.chunk)), 'w') as f:
            f.write('/* generated by tools/aot.py from your own data.win: do not edit, never commit or share */\n')
            f.write('#include "aot_protos.h"\n#include <stdlib.h>\n\n')
            for c in ids[k:k + args.chunk]:
                f.write('/* %s */\n' % cnames[c])
                f.write(ok[c])
                f.write('\n')
    with open(os.path.join(args.out, 'aot_table.c'), 'w') as f:
        f.write('/* generated by tools/aot.py: do not edit, do not commit */\n#include "aot_protos.h"\n\n')
        f.write('const int aot_count = %d;\n' % len(ents))
        f.write('const uint32_t aot_sig = 0x%08xu;\n' % code_sig(ents))
        f.write('const AotFn aot_table[%d] = {\n' % len(ents))
        for c in ids:
            f.write('    [%d] = aot_c%d,\n' % (c, c))
        f.write('};\n')
    print('compiled %d code entries into %d files, %d left to the interpreter'
          % (len(ok), (len(ids) + args.chunk - 1) // args.chunk, len(skipped)))
    for c, why in sorted(skipped.items())[:20]:
        print('  skipped %s: %s' % (cnames[c], why))


if __name__ == '__main__':
    main()
