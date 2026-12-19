#!/usr/bin/env python3
"""Convert a GameMaker 1.4 data.win (Undertale) into the DS runtime's data files.

usage: convert.py <game folder containing data.win> <output folder>

All output is little-endian, 4-byte aligned.  See src/data.h for the reader side.
"""
import io
import os
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from PIL import Image

from gmdata import GMData
from gmcode import Code

GAME, OUT = sys.argv[1], sys.argv[2]
os.makedirs(OUT, exist_ok=True)
gm = GMData(os.path.join(GAME, 'data.win'))
cd = Code(gm)
r = gm.r


def w32(*v): return struct.pack('<%di' % len(v), *v)
def wf(*v): return struct.pack('<%df' % len(v), *v)


def save(name, data):
    with open(os.path.join(OUT, name), 'wb') as f:
        f.write(data)
    print('%-14s %9d bytes' % (name, len(data)))


# ---------------------------------------------------------------- strings
strings = cd.strings
sidx = {}
for i, s in enumerate(strings):
    sidx.setdefault(s, i)


def strid(s):
    if s is None:
        return -1
    if s not in sidx:
        sidx[s] = len(strings)
        strings.append(s)
    return sidx[s]


def fnv(b):
    h = 0x811C9DC5
    for c in b:
        h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
    return h


# ---------------------------------------------------------------- names (vars + functions)
names = []
nidx = {}


def nameid(n):
    if n not in nidx:
        nidx[n] = len(names)
        names.append(n)
    return nidx[n]


# ---------------------------------------------------------------- code
script_names = {}
code_names = list(cd.entries.keys())
code_index = {n: i for i, n in enumerate(code_names)}
SCRIPTS = {}
for p in r.plist(gm.chunks['SCPT'][0]):
    SCRIPTS[r.s(r.u32(p))] = r.i32(p + 4)  # script name -> code id

code_blob = bytearray()
code_tab = []
var_slots = {}  # occurrence address -> (vartype, name)
vo, vs = gm.chunks['VARI']
p = vo + 12
while p < vo + vs:
    name, inst, occ, addr = r.s(r.u32(p)), r.i32(p + 4), r.u32(p + 12), r.u32(p + 16)
    for _ in range(occ):
        var_slots[addr] = name
        addr += r.u32(addr + 4) & 0x07FFFFFF
    p += 20
func_at = {}
fo = gm.chunks['FUNC'][0]
for i in range(r.u32(fo)):
    p = fo + 4 + 12 * i
    name, occ, addr = r.s(r.u32(p)), r.u32(p + 4), r.u32(p + 8)
    for _ in range(occ):
        func_at[addr] = name
        addr += r.u32(addr + 4) & 0x07FFFFFF

# locals count per code entry
locals_count = {}
for e in r.plist(gm.chunks['CODE'][0]):
    locals_count[r.s(r.u32(e))] = (r.u16(e + 8), r.u16(e + 10))

for name in code_names:
    start, ln = cd.entries[name]
    out = bytearray(gm.buf[start:start + ln])
    p = 0
    while p < ln:
        w = struct.unpack_from('<I', out, p)[0]
        op, t1 = w >> 24, (w >> 16) & 0xF
        size = 4
        if op == 0xD9:
            fn = func_at[start + p]
            if fn in SCRIPTS:
                ref = 0x80000000 | SCRIPTS[fn]
            else:
                ref = nameid(fn)
            struct.pack_into('<I', out, p + 4, ref)
            size = 8
        elif op == 0x45 or (op in (0xC0, 0xC1, 0xC2, 0xC3, 0x84) and t1 == 5):
            old = struct.unpack_from('<I', out, p + 4)[0]
            vtype = (old >> 24) & 0xF8
            struct.pack_into('<I', out, p + 4, (vtype << 24) | nameid(var_slots[start + p]))
            size = 8
        elif op in (0xC0, 0xC1, 0xC2, 0xC3, 0x84):
            if t1 in (0, 3):
                size = 12
            elif t1 != 0xF:
                size = 8
        p += size
    while len(code_blob) % 4:
        code_blob.append(0)
    code_tab.append((len(code_blob), ln, *locals_count[name]))
    code_blob += out

code_hdr = w32(len(code_names)) + b''.join(w32(o, l, a | (b << 16), strid(n)) for (o, l, a, b), n in zip(code_tab, code_names))
save('code.bin', code_hdr + bytes(code_blob))

# ---------------------------------------------------------------- textures -> RGB555 (bit15 = opaque)
print('decoding texture pages...')
pages = [np.asarray(Image.open(io.BytesIO(t)).convert('RGBA')) for t in gm.textures]
gfx = bytearray()
tp_out = {}


def tpag_gfx(t):
    """Returns (offset, tx, ty, w, h) of the rgb555 block for this texture page item."""
    key = (t['tex'], t['sx'], t['sy'], t['sw'], t['sh'])
    if key in tp_out:
        return tp_out[key]
    pg = pages[t['tex']][t['sy']:t['sy'] + t['sh'], t['sx']:t['sx'] + t['sw']].astype(np.uint32)
    px = ((pg[..., 0] >> 3) | ((pg[..., 1] >> 3) << 5) | ((pg[..., 2] >> 3) << 10) |
          np.where(pg[..., 3] >= 128, 0x8000, 0)).astype('<u2')
    off = len(gfx)
    gfx.extend(px.tobytes())
    while len(gfx) % 4:
        gfx.append(0)
    tp_out[key] = off
    return off


def tp_rec(t):
    if t is None:
        return w32(-1, 0, 0, 0, 0, 0, 0)
    # draw at (tx,ty) relative to sprite origin box, source size sw x sh (GM1.4 never scales tpag here)
    return w32(tpag_gfx(t), t['tx'], t['ty'], t['sw'], t['sh'], t['bw'], t['bh'])


# ---------------------------------------------------------------- sprites
spr = bytearray()
spr_tab = []
sl = r.plist(gm.chunks['SPRT'][0])
masks = bytearray()
for i, s in enumerate(gm.sprites):
    e = sl[i]
    bboxmode, sepmasks = r.u32(e + 40), r.u32(e + 44)
    p = e + 56
    n = r.u32(p)
    p += 4 + 4 * n
    nm = r.u32(p)
    moff = len(masks)
    mlen = ((s['w'] + 7) // 8) * s['h']
    for k in range(nm):
        masks.extend(gm.buf[p + 4 + k * mlen: p + 4 + (k + 1) * mlen])
        # each mask row padded to byte; total padded to 4
    while len(masks) % 4:
        masks.append(0)
    spr_tab.append(len(spr))
    spr.extend(w32(strid(s['name']), s['w'], s['h'], s['ox'], s['oy'], s['ml'], s['mr'], s['mt'], s['mb'],
                   bboxmode, sepmasks, nm, moff if nm else -1, len(s['frames'])))
    for f in s['frames']:
        spr.extend(tp_rec(f))
save('sprites.bin', w32(len(spr_tab)) + w32(*spr_tab) + bytes(spr))
save('masks.bin', bytes(masks))

# ---------------------------------------------------------------- backgrounds
bg = bytearray(w32(len(gm.backgrounds)))
for b in gm.backgrounds:
    t = b['tpag']
    bg.extend(w32(strid(b['name']), t['bw'] if t else 0, t['bh'] if t else 0) + tp_rec(t))
save('backgrounds.bin', bytes(bg))

# ---------------------------------------------------------------- fonts
fnt = bytearray()
fl = r.plist(gm.chunks['FONT'][0])
fnt.extend(w32(len(fl)))
for f in fl:
    rs = r.u32(f + 20) & 0xFFFF
    t = gm.tpag(r.u32(f + 28))
    glyphs = r.plist(f + 40)
    fnt.extend(w32(strid(r.s(r.u32(f))), r.u32(f + 8), rs, r.u32(f + 24)) + tp_rec(t) + w32(len(glyphs)))
    for g in glyphs:
        ch, x, y, w, h = (r.u16(g + k) for k in (0, 2, 4, 6, 8))
        sh, of = struct.unpack_from('<hh', gm.buf, g + 10)
        fnt.extend(struct.pack('<HHHHHhh', ch, x, y, w, h, sh, of) + b'\0\0')
save('fonts.bin', bytes(fnt))

# ---------------------------------------------------------------- objects
ob = bytearray()
ol = r.plist(gm.chunks['OBJT'][0])
obj_tab = []
for i, o in enumerate(gm.objects):
    e = ol[i]
    nv = r.i32(e + 64)
    evs = r.plist(e + 80 + 8 * nv)
    evrec = []
    for t, el in enumerate(evs):
        for ev in r.plist(el):
            sub = r.u32(ev)
            for a in r.plist(ev + 4):
                cid = r.i32(a + 32)
                evrec.append((t, sub, cid))
    obj_tab.append(len(ob))
    ob.extend(w32(strid(o['name']), o['sprite'], o['visible'], o['solid'], o['depth'], o['persistent'],
                  o['parent'], o['mask'], len(evrec)))
    for t, sub, cid in evrec:
        ob.extend(w32(t, sub, cid))
save('objects.bin', w32(len(obj_tab)) + w32(*obj_tab) + bytes(ob))

# ---------------------------------------------------------------- rooms
rm = bytearray()
rtab = []
for room in gm.rooms:
    rtab.append(len(rm))
    rm.extend(w32(strid(room['name']), room['w'], room['h'], room['speed'], room['bgcolor'], room['drawbg'],
                  room['ccode'], len(room['bgs']), len(room['views']), len(room['objs']), len(room['tiles'])))
    for b in room['bgs']:
        rm.extend(w32(b['enabled'], b['fg'], b['bg'], b['x'], b['y'], b['tilex'], b['tiley'], b['stretch']))
    for v in room['views']:
        rm.extend(w32(v['enabled'], v['x'], v['y'], v['w'], v['h'], v['bx'], v['by'], v['obj']))
    for o in room['objs']:
        rm.extend(w32(o['x'], o['y'], o['obj'], o['id'], o['ccode']) + wf(o['sx'], o['sy'], o['rot']) + struct.pack('<I', o['color']))
    for t in room['tiles']:
        rm.extend(w32(t['x'], t['y'], t['bg'], t['sx'], t['sy'], t['w'], t['h'], t['depth']) + wf(t['sxs'], t['sys']))
save('rooms.bin', w32(len(rtab)) + w32(*rtab) + bytes(rm))

# ---------------------------------------------------------------- general info
gen = gm.chunks['GEN8'][0]
# GEN8: room order list lives at the end (count + room indices)
gfx_save = bytes(gfx)
save('gfx.bin', gfx_save)

# ---------------------------------------------------------------- sounds
os.makedirs(os.path.join(OUT, 'snd'), exist_ok=True)
sd = bytearray(w32(len(gm.sounds)))
jobs = []
for i, s in enumerate(gm.sounds):
    sd.extend(w32(strid(s['name']), s['flags']) + wf(s['volume']))
    dst = os.path.join(OUT, 'snd', '%d.raw' % i)
    if s['flags'] & 3:
        src = gm.audio[s['audio']]
        jobs.append((src, None, dst, 0))
    else:
        jobs.append((None, os.path.join(GAME, s['file']), dst, 1))


def conv_audio(job):
    data, path, dst, music = job
    if os.path.exists(dst):
        return
    # music: 16-bit signed mono 22050 Hz, effects: 16-bit mono 22050 Hz
    args = ['ffmpeg', '-v', 'error', '-y', '-i', path or 'pipe:0', '-ac', '1', '-ar', '22050', '-f', 's16le', dst]
    subprocess.run(args, input=data, check=False)


with ThreadPoolExecutor(8) as ex:
    list(ex.map(conv_audio, jobs))
save('sounds.bin', bytes(sd))

# ---------------------------------------------------------------- names & strings (last: earlier steps add strings)
nb = bytearray(w32(len(names)))
for n in names:
    b = n.encode()
    nb.extend(struct.pack('<H', len(b)) + b)
save('names.bin', bytes(nb))

data = bytearray()
tab = bytearray()
for s in strings:
    b = s.encode('utf-8')
    tab.extend(w32(len(data)))
    data.extend(struct.pack('<I', len(b)) + b + b'\0')
    while len(data) % 4:
        data.append(0)
hashes = b''.join(struct.pack('<I', fnv(s.encode('utf-8'))) for s in strings)
save('strings.bin', w32(len(strings)) + bytes(tab) + hashes + bytes(data))

# paths
pa = bytearray()
pl = r.plist(gm.chunks['PATH'][0])
pa.extend(w32(len(pl)))
for e in pl:
    pts = r.plist(e + 16) if False else None
    n = r.u32(e + 16)
    pa.extend(w32(strid(r.s(r.u32(e))), r.u32(e + 4), r.u32(e + 8), r.u32(e + 12), n))
    pa.extend(gm.buf[e + 20:e + 20 + 12 * n])
save('paths.bin', bytes(pa))

# text table: gml_Script_textdata_en only fills one ds_map with constant pairs; precompute it
# (same pairs, same first-wins semantics) so the DS does not need ~1 MB of RAM to build it at boot.
tstart, tlen = cd.entries['gml_Script_textdata_en']
pairs = []
p = tstart
stackv = []
while p < tstart + tlen:
    w = r.u32(p); op = w >> 24; t1 = (w >> 16) & 0xF
    if op == 0xC0 and t1 == 6:
        stackv.append(r.u32(p + 4)); p += 8; continue
    if op == 0xD9:
        if func_at.get(p) == 'ds_map_add':
            v, k = stackv[-2], stackv[-1]
            pairs.append((k, v))
        stackv = []
        p += 8; continue
    if op in (0x45,) or (op in (0xC0, 0xC1, 0xC2, 0xC3) and t1 == 5):
        p += 8; continue
    if op in (0xC0, 0xC1, 0xC2, 0xC3, 0x84):
        p += 4 if t1 == 0xF else (12 if t1 in (0, 3) else 8); continue
    p += 4
seen = set(); uniq = []
for k, v in pairs:
    if k in seen: continue
    seen.add(k); uniq.append((fnv(strings[k].encode('utf-8')), k, v))
uniq.sort(key=lambda e: e[0])
save('textmap.bin', w32(len(uniq)) + b''.join(struct.pack('<I', h) for h, k, v in uniq) +
     b''.join(w32(k, v) for h, k, v in uniq))

# scripts: code id per script index (script_execute takes script index)
save('scripts.bin', w32(len(SCRIPTS)) + b''.join(w32(c) for c in SCRIPTS.values()))
print('done')
