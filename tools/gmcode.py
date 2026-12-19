"""Disassembler for GameMaker bytecode 16 (GMS 1.4)."""
import struct

OPS = {0x07: 'conv', 0x08: 'mul', 0x09: 'div', 0x0A: 'rem', 0x0B: 'mod', 0x0C: 'add', 0x0D: 'sub',
       0x0E: 'and', 0x0F: 'or', 0x10: 'xor', 0x11: 'neg', 0x12: 'not', 0x13: 'shl', 0x14: 'shr',
       0x15: 'cmp', 0x45: 'pop', 0x84: 'pushi', 0x86: 'dup', 0x9C: 'ret', 0x9D: 'exit', 0x9E: 'popz',
       0xB6: 'b', 0xB7: 'bt', 0xB8: 'bf', 0xBA: 'pushenv', 0xBB: 'popenv', 0xC0: 'push', 0xC1: 'pushloc',
       0xC2: 'pushglb', 0xC3: 'pushbltn', 0xD9: 'call', 0xFF: 'break'}
CMP = {1: '<', 2: '<=', 3: '==', 4: '!=', 5: '>=', 6: '>'}
TSIZE = {0: 8, 1: 4, 2: 4, 3: 8, 4: 4, 5: 4, 6: 4, 7: 4, 0xF: 0}


class Code:
    def __init__(self, gm):
        self.gm = gm
        r = gm.r
        self.strings = [r.s(p + 4) for p in r.plist(gm.chunks['STRG'][0])]
        self.entries = {}
        for e in r.plist(gm.chunks['CODE'][0]):
            name = r.s(r.u32(e))
            ln = r.u32(e + 4)
            start = e + 12 + r.i32(e + 12)
            self.entries[name] = (start, ln)
        self.refs = {}  # absolute addr of instruction -> name
        # FUNC
        fo, fs = gm.chunks['FUNC']
        n = r.u32(fo)
        for i in range(n):
            p = fo + 4 + 12 * i
            self._chain(r.s(r.u32(p)), r.u32(p + 4), r.u32(p + 8))
        # VARI
        vo, vs = gm.chunks['VARI']
        p = vo + 12
        while p < vo + vs:
            self._chain((r.s(r.u32(p)), r.i32(p + 4)), r.u32(p + 12), r.u32(p + 16))
            p += 20

    def _chain(self, name, occ, addr):
        r = self.gm.r
        for _ in range(occ):
            self.refs[addr] = name
            addr += r.u32(addr + 4) & 0x07FFFFFF

    def disasm(self, name):
        r = self.gm.r
        start, ln = self.entries[name]
        p = start
        out = []
        while p < start + ln:
            w = r.u32(p)
            op = w >> 24
            t1 = (w >> 16) & 0xF
            t2 = (w >> 20) & 0xF
            m = OPS.get(op, '?%02x' % op)
            arg = ''
            size = 4
            if op in (0xB6, 0xB7, 0xB8):
                off = w & 0x7FFFFF
                if off & 0x400000:
                    off -= 0x800000
                arg = '-> %d' % ((p - start) // 4 + off)
            elif op == 0x15:
                arg = CMP.get((w >> 8) & 0xFF, '?')
            elif op == 0xD9:
                arg = '%s(argc=%d)' % (self.refs.get(p, '?'), w & 0xFFFF)
                size = 8
            elif op == 0x45:
                arg = 'inst=%d %s' % (struct.unpack('<h', struct.pack('<H', w & 0xFFFF))[0], self.refs.get(p, '?'))
                size = 8
            elif op in (0xC0, 0xC1, 0xC2, 0xC3, 0x84):
                if t1 == 0xF:
                    arg = str(struct.unpack('<h', struct.pack('<H', w & 0xFFFF))[0])
                elif t1 == 5:
                    arg = 'var inst=%d %s' % (struct.unpack('<h', struct.pack('<H', w & 0xFFFF))[0], self.refs.get(p, '?'))
                    size = 8
                elif t1 == 6:
                    arg = repr(self.strings[r.u32(p + 4)])
                    size = 8
                elif t1 == 0:
                    arg = str(struct.unpack_from('<d', r.b, p + 4)[0])
                    size = 12
                elif t1 in (2, 4, 1):
                    arg = str(r.i32(p + 4))
                    size = 8
                elif t1 == 3:
                    arg = str(struct.unpack_from('<q', r.b, p + 4)[0])
                    size = 12
            elif op == 0x86:
                arg = str(w & 0xFF)
            out.append(('%4d %-8s.%x.%x %s' % ((p - start) // 4, m, t1, t2, arg)))
            p += size
        return out
