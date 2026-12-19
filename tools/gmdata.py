"""Minimal reader for GameMaker Studio 1.4 (bytecode 16) data.win files."""
import struct


class R:
    def __init__(self, buf):
        self.b = buf

    def u32(self, o): return struct.unpack_from('<I', self.b, o)[0]
    def i32(self, o): return struct.unpack_from('<i', self.b, o)[0]
    def u16(self, o): return struct.unpack_from('<H', self.b, o)[0]
    def f32(self, o): return struct.unpack_from('<f', self.b, o)[0]

    def s(self, o):
        """String pointer -> python str (pointer points at chars, length precedes)."""
        if o == 0:
            return None
        n = self.u32(o - 4)
        return self.b[o:o + n].decode('utf-8', 'replace')

    def plist(self, o):
        n = self.u32(o)
        return [self.u32(o + 4 + 4 * i) for i in range(n)]


class GMData:
    def __init__(self, path):
        self.buf = open(path, 'rb').read()
        self.r = R(self.buf)
        assert self.buf[:4] == b'FORM'
        self.chunks = {}
        p = 8
        while p < len(self.buf):
            name = self.buf[p:p + 4].decode()
            size = self.r.u32(p + 4)
            self.chunks[name] = (p + 8, size)
            p += 8 + size
        self._tpag = {}
        self.backgrounds = self._read_bgnd()
        self.sprites = self._read_sprt()
        self.objects = self._read_objt()
        self.rooms = self._read_room()
        self.textures = self._read_txtr()
        self.sounds = self._read_sond()
        self.audio = self._read_audo()

    # ---- helpers
    def tpag(self, o):
        if o in self._tpag:
            return self._tpag[o]
        r = self.r
        t = dict(sx=r.u16(o), sy=r.u16(o + 2), sw=r.u16(o + 4), sh=r.u16(o + 6),
                 tx=r.u16(o + 8), ty=r.u16(o + 10), tw=r.u16(o + 12), th=r.u16(o + 14),
                 bw=r.u16(o + 16), bh=r.u16(o + 18), tex=r.u16(o + 20))
        self._tpag[o] = t
        return t

    def _list(self, chunk):
        return self.r.plist(self.chunks[chunk][0])

    # ---- chunks
    def _read_txtr(self):
        r = self.r
        out = []
        for e in self._list('TXTR'):
            data = r.u32(e + 4)
            end = self.buf.index(b'IEND', data) + 8
            out.append(self.buf[data:end])
        return out

    def _read_bgnd(self):
        r = self.r
        out = []
        for e in self._list('BGND'):
            out.append(dict(name=r.s(r.u32(e)), tpag=self.tpag(r.u32(e + 16)) if r.u32(e + 16) else None))
        return out

    def _read_sprt(self):
        r = self.r
        out = []
        for e in self._list('SPRT'):
            sp = dict(name=r.s(r.u32(e)), w=r.u32(e + 4), h=r.u32(e + 8),
                      ml=r.i32(e + 12), mr=r.i32(e + 16), mb=r.i32(e + 20), mt=r.i32(e + 24),
                      ox=r.i32(e + 48), oy=r.i32(e + 52))
            p = e + 56
            n = r.u32(p)
            sp['frames'] = [self.tpag(r.u32(p + 4 + 4 * i)) if r.u32(p + 4 + 4 * i) else None for i in range(n)]
            out.append(sp)
        return out

    def _read_objt(self):
        r = self.r
        out = []
        for e in self._list('OBJT'):
            out.append(dict(name=r.s(r.u32(e)), sprite=r.i32(e + 4), visible=r.u32(e + 8),
                            solid=r.u32(e + 12), depth=r.i32(e + 16), persistent=r.u32(e + 20),
                            parent=r.i32(e + 24), mask=r.i32(e + 28)))
        return out

    def _read_room(self):
        r = self.r
        out = []
        for e in self._list('ROOM'):
            rm = dict(name=r.s(r.u32(e)), w=r.u32(e + 8), h=r.u32(e + 12), speed=r.u32(e + 16),
                      bgcolor=r.u32(e + 24), drawbg=r.u32(e + 28), ccode=r.i32(e + 32))
            bgs, views, objs, tiles = r.u32(e + 40), r.u32(e + 44), r.u32(e + 48), r.u32(e + 52)
            rm['bgs'] = []
            for b in r.plist(bgs):
                rm['bgs'].append(dict(enabled=r.u32(b), fg=r.u32(b + 4), bg=r.i32(b + 8), x=r.i32(b + 12),
                                      y=r.i32(b + 16), tilex=r.u32(b + 20), tiley=r.u32(b + 24),
                                      stretch=r.u32(b + 36)))
            rm['views'] = []
            for v in r.plist(views):
                rm['views'].append(dict(enabled=r.u32(v), x=r.i32(v + 4), y=r.i32(v + 8), w=r.i32(v + 12),
                                        h=r.i32(v + 16), bx=r.i32(v + 36), by=r.i32(v + 40),
                                        obj=r.i32(v + 52)))
            ol = r.plist(objs)
            rm['objs'] = []
            for o in ol:
                rm['objs'].append(dict(x=r.i32(o), y=r.i32(o + 4), obj=r.i32(o + 8), id=r.u32(o + 12),
                                       ccode=r.i32(o + 16), sx=r.f32(o + 20), sy=r.f32(o + 24),
                                       color=r.u32(o + 28), rot=r.f32(o + 32)))
            rm['tiles'] = []
            for t in r.plist(tiles):
                rm['tiles'].append(dict(x=r.i32(t), y=r.i32(t + 4), bg=r.i32(t + 8), sx=r.i32(t + 12),
                                        sy=r.i32(t + 16), w=r.u32(t + 20), h=r.u32(t + 24), depth=r.i32(t + 28),
                                        sxs=r.f32(t + 36), sys=r.f32(t + 40), color=r.u32(t + 44)))
            out.append(rm)
        return out

    def _read_sond(self):
        r = self.r
        out = []
        for e in self._list('SOND'):
            out.append(dict(name=r.s(r.u32(e)), flags=r.u32(e + 4), type=r.s(r.u32(e + 8)),
                            file=r.s(r.u32(e + 12)), volume=r.f32(e + 20), audio=r.i32(e + 32)))
        return out

    def _read_audo(self):
        r = self.r
        out = []
        for e in self._list('AUDO'):
            n = r.u32(e)
            out.append(self.buf[e + 4:e + 4 + n])
        return out
