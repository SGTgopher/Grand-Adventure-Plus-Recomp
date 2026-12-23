"""Draw one frame of the captured GameCube graphics stream (frames/NNNNNN.fifo + .ram) into a PNG.

usage: python -I render.py frames/000600 [--log]
A software approximation of the console's GPU: transforms, texture formats, TEV combiner, alpha test, blending, depth.
Not modelled: lighting, indirect textures, fog, mipmaps, render-to-texture, culling, scissor.
"""
import struct, sys, collections
import numpy as np
from PIL import Image

W, H = 640, 528
base = sys.argv[1]
data = open(base + '.fifo', 'rb').read()
ram = open(base + '.ram', 'rb').read()
stats = collections.Counter()

# ------------------------------------------------------------------ vertex formats
CSIZE = [1, 1, 2, 2, 4]
CDT = ['>u1', '>i1', '>u2', '>i2', '>f4']
COLSIZE = [2, 3, 4, 2, 3, 4]


def layout(cp, fmt):
    """[(name, how, direct_size, info)] for one vertex; how: 1 direct, 2 index8, 3 index16"""
    lo, hi = cp[0x50], cp[0x60]
    a, b, c = cp[0x70 + fmt], cp[0x80 + fmt], cp[0x90 + fmt]
    out = []
    for i in range(9):
        if lo >> i & 1:
            out.append(('pnidx' if i == 0 else 'tidx', 1, 1, None))
    how = lo >> 9 & 3
    if how:
        n, f, sh = 2 + (a & 1), a >> 1 & 7, a >> 4 & 31
        out.append(('pos', how, n * CSIZE[f], (n, f, sh, 0xA0, 0xB0)))
    how = lo >> 11 & 3
    if how:
        n, f = (9 if a >> 9 & 1 else 3), a >> 10 & 7
        for k in range(3 if (n == 9 and a >> 31 and how > 1) else 1):
            out.append(('nrm', how, n * CSIZE[f], None))
    for k in range(2):
        how = lo >> (13 + 2 * k) & 3
        if how:
            f = a >> (14 + 4 * k) & 7
            out.append((f'col{k}', how, COLSIZE[f], (f, 0xA2 + k, 0xB2 + k)))
    tex = [(a >> 21, a >> 22, a >> 25), (b, b >> 1, b >> 4), (b >> 9, b >> 10, b >> 13), (b >> 18, b >> 19, b >> 22),
           (b >> 27, b >> 28, c), (c >> 5, c >> 6, c >> 9), (c >> 14, c >> 15, c >> 18), (c >> 23, c >> 24, c >> 27)]
    for k in range(8):
        how = hi >> (2 * k) & 3
        if how:
            n, f, sh = 1 + (tex[k][0] & 1), tex[k][1] & 7, tex[k][2] & 31
            out.append((f'tex{k}', how, n * CSIZE[f], (n, f, sh, 0xA4 + k, 0xB4 + k)))
    return out


def vsize(lay):
    return sum(size if how == 1 else how - 1 for _, how, size, _ in lay)


def colour(buf, f):
    if f == 0:
        v = buf[0] << 8 | buf[1]
        return ((v >> 11) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31, 255)
    if f in (1, 2):
        return (buf[0], buf[1], buf[2], 255)
    if f == 3:
        return (((buf[0] >> 4) * 17), (buf[0] & 15) * 17, (buf[1] >> 4) * 17, (buf[1] & 15) * 17)
    if f == 4:
        v = buf[0] << 16 | buf[1] << 8 | buf[2]
        return tuple((v >> s & 63) * 255 // 63 for s in (18, 12, 6, 0))
    return (buf[0], buf[1], buf[2], buf[3])


def vertices(cp, fmt, count, off):
    lay = layout(cp, fmt)
    n = count
    res = {'pos': np.zeros((n, 3)), 'col0': np.full((n, 4), 255.0), 'col1': np.full((n, 4), 255.0),
           'tex0': np.zeros((n, 2)), 'tex1': np.zeros((n, 2)), 'pnidx': np.full(n, cp[0x30] & 63)}
    present = set()
    for v in range(n):
        for name, how, size, info in lay:
            if how == 1:
                src, o = data, off
                off += size
            else:
                idx = data[off] if how == 2 else data[off] << 8 | data[off + 1]
                off += how - 1
                if info is None:
                    continue
                breg, sreg = info[-2], info[-1]
                src, o = ram, (cp[breg] & 0x3ffffff) + idx * (cp[sreg] & 0xff)
            if name == 'pnidx':
                res['pnidx'][v] = src[o] & 63
            elif name == 'pos' or name in ('tex0', 'tex1'):
                cnt, f, sh = info[:3]
                vals = np.frombuffer(src, CDT[f], cnt, o).astype(float)
                if f < 4:
                    vals /= 1 << sh
                res[name][v, :cnt] = vals
                present.add(name)
            elif name in ('col0', 'col1'):
                res[name][v] = colour(src[o:o + 4], info[0])
                present.add(name)
    res['present'] = present
    return res, off


# ------------------------------------------------------------------ textures
tluts = {}
texcache = {}


def c5a3(v):
    opaque = v >> 15
    r = np.where(opaque, (v >> 10 & 31) * 255 // 31, (v >> 8 & 15) * 17)
    g = np.where(opaque, (v >> 5 & 31) * 255 // 31, (v >> 4 & 15) * 17)
    b = np.where(opaque, (v & 31) * 255 // 31, (v & 15) * 17)
    a = np.where(opaque, 255, (v >> 12 & 7) * 255 // 7)
    return np.stack([r, g, b, a], -1)


def c565(v):
    return np.stack([(v >> 11) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31, np.full(v.shape, 255)], -1)


def ia8(v):
    i = v & 255
    return np.stack([i, i, i, v >> 8], -1)


PAL = [ia8, c565, c5a3]


def decode(addr, w, h, fmt, tlut, tfmt):
    bw, bh, bpp = {0: (8, 8, 4), 1: (8, 4, 8), 2: (8, 4, 8), 3: (4, 4, 16), 4: (4, 4, 16), 5: (4, 4, 16),
                   6: (4, 4, 32), 8: (8, 8, 4), 9: (8, 4, 8), 10: (4, 4, 16), 14: (8, 8, 4)}[fmt]
    nx, ny = (w + bw - 1) // bw, (h + bh - 1) // bh
    size = nx * ny * bw * bh * bpp // 8
    raw = np.frombuffer(ram, np.uint8, size, addr).astype(np.int64)
    img = np.zeros((ny * bh, nx * bw, 4), np.int64)
    pos = 0
    for ty in range(ny):
        for tx in range(nx):
            dst = img[ty * bh:(ty + 1) * bh, tx * bw:(tx + 1) * bw]
            n = bw * bh * bpp // 8
            t = raw[pos:pos + n]
            pos += n
            if fmt == 14:
                for s in range(4):
                    q = t[s * 8:s * 8 + 8]
                    c0, c1 = q[0] << 8 | q[1], q[2] << 8 | q[3]
                    p = c565(np.array([c0, c1]))
                    if c0 > c1:
                        pal = np.stack([p[0], p[1], (2 * p[0] + p[1]) // 3, (p[0] + 2 * p[1]) // 3])
                    else:
                        m = (p[0] + p[1]) // 2
                        pal = np.stack([p[0], p[1], m, [m[0], m[1], m[2], 0]])
                    bits = (q[4:8][:, None] >> np.array([6, 4, 2, 0])) & 3
                    dst[s // 2 * 4:s // 2 * 4 + 4, s % 2 * 4:s % 2 * 4 + 4] = pal[bits]
            elif fmt == 6:
                ar, gb = t[:32].reshape(4, 4, 2), t[32:].reshape(4, 4, 2)
                dst[..., 0], dst[..., 3], dst[..., 1], dst[..., 2] = ar[..., 1], ar[..., 0], gb[..., 0], gb[..., 1]
            else:
                if bpp == 4:
                    v = np.stack([t >> 4, t & 15], -1).reshape(bh, bw)
                elif bpp == 8:
                    v = t.reshape(bh, bw)
                else:
                    v = (t[0::2] << 8 | t[1::2]).reshape(bh, bw)
                if fmt == 0:
                    dst[...] = (v * 17)[..., None]
                elif fmt == 1:
                    dst[...] = v[..., None]
                elif fmt == 2:
                    i = (v & 15) * 17
                    dst[...] = np.stack([i, i, i, (v >> 4) * 17], -1)
                elif fmt == 3:
                    dst[...] = ia8(v)
                elif fmt == 4:
                    dst[...] = c565(v)
                elif fmt == 5:
                    dst[...] = c5a3(v)
                else:
                    pal = tluts.get(tlut)
                    if pal is None:
                        stats['missing palette'] += 1
                        continue
                    dst[...] = PAL[tfmt](pal[np.minimum(v & 0x3fff, len(pal) - 1)])
    return img[:h, :w]


def texture(bp, m):
    r = (0x80 if m < 4 else 0xA0) + (m & 3)
    mode, img0, img3, tl = bp[r], bp[r + 8], bp[r + 0x14], bp[r + 0x18]
    w, h, fmt = (img0 & 1023) + 1, (img0 >> 10 & 1023) + 1, img0 >> 20 & 15
    addr = (img3 << 5) & 0x1ffffff
    key = (addr, w, h, fmt, tl & 1023)
    if key not in texcache:
        texcache[key] = decode(addr, w, h, fmt, tl & 1023, tl >> 10 & 3)
        stats[f'texture fmt {fmt}'] += 1
    return texcache[key], mode


def wrap(i, size, mode):
    if mode == 1:
        return i % size
    if mode == 2:
        i %= 2 * size
        return np.where(i >= size, 2 * size - 1 - i, i)
    return np.clip(i, 0, size - 1)


def sample(tex, mode, s, t):
    h, w = tex.shape[:2]
    u, v = np.nan_to_num(s) * w, np.nan_to_num(t) * h
    ws, wt = mode & 3, mode >> 2 & 3
    if not mode >> 4 & 1:                    # nearest
        return tex[wrap(np.floor(v).astype(np.int64), h, wt), wrap(np.floor(u).astype(np.int64), w, ws)].astype(float)
    u, v = u - 0.5, v - 0.5                  # bilinear
    iu, iv = np.floor(u).astype(np.int64), np.floor(v).astype(np.int64)
    fu, fv = (u - iu)[:, None], (v - iv)[:, None]
    x0, x1 = wrap(iu.copy(), w, ws), wrap(iu + 1, w, ws)
    y0, y1 = wrap(iv.copy(), h, wt), wrap(iv + 1, h, wt)
    top = tex[y0, x0] * (1 - fu) + tex[y0, x1] * fu
    bot = tex[y1, x0] * (1 - fu) + tex[y1, x1] * fu
    return top * (1 - fv) + bot * fv


# ------------------------------------------------------------------ pixel pipeline
def konst(sel, kreg, alpha):
    if sel < 8:
        v = (8 - sel) * 255 // 8
        return v
    if sel >= 16:
        k = kreg[(sel - 16) & 3]
        return k[(sel - 16) >> 2]
    if sel >= 12 and not alpha:
        return kreg[sel - 12][:3]
    return 255


def tev(st, n, tex_of, ras):
    bp = st['bp']
    reg = [st['creg'][i].astype(float)[None, :].repeat(n, 0) for i in range(4)]     # prev, c0, c1, c2
    nstage = (bp[0] >> 10 & 15) + 1
    for i in range(nstage):
        order = bp[0x28 + i // 2] >> (12 * (i & 1))
        texc = tex_of(order & 7, order >> 3 & 7) if order >> 6 & 1 else np.full((n, 4), 255.0)
        chan = order >> 7 & 7
        rasc = ras[chan] if chan < 2 else np.zeros((n, 4))
        ksel = bp[0xF6 + i // 2] >> (4 + 10 * (i & 1))
        kc = np.zeros((n, 3)) + konst(ksel & 31, st['kreg'], False)
        ka = np.zeros(n) + konst(ksel >> 5 & 31, st['kreg'], True)
        cenv, aenv = bp[0xC0 + 2 * i], bp[0xC1 + 2 * i]

        def carg(k):
            if k < 8:
                r = reg[k // 2]
                return r[:, :3] if k % 2 == 0 else r[:, 3:4].repeat(3, 1)
            return [texc[:, :3], texc[:, 3:4].repeat(3, 1), rasc[:, :3], rasc[:, 3:4].repeat(3, 1),
                    np.full((n, 3), 255.0), np.full((n, 3), 128.0), kc, np.zeros((n, 3))][k - 8]

        def aarg(k):
            return [reg[0][:, 3], reg[1][:, 3], reg[2][:, 3], reg[3][:, 3], texc[:, 3], rasc[:, 3], ka, np.zeros(n)][k]

        def combine(env, a, b, c, d):
            bias = env >> 16 & 3
            if bias == 3:                    # compare mode, approximated
                return np.clip(d + np.where(a > b, c, 0), 0, 255)
            mix = a + (b - a) * c / 255.0
            out = d - mix if env >> 18 & 1 else d + mix
            out = (out + (0, 128, -128)[bias]) * (1, 2, 4, 0.5)[env >> 20 & 3]
            return np.clip(out, 0, 255) if env >> 19 & 1 else np.clip(out, -1024, 1023)

        col = combine(cenv, carg(cenv >> 12 & 15), carg(cenv >> 8 & 15), carg(cenv >> 4 & 15), carg(cenv & 15))
        alp = combine(aenv, aarg(aenv >> 13 & 7), aarg(aenv >> 10 & 7), aarg(aenv >> 7 & 7), aarg(aenv >> 4 & 7))
        dc, da = cenv >> 22 & 3, aenv >> 22 & 3
        reg[dc][:, :3] = col
        reg[da][:, 3] = alp
    return np.clip(reg[0], 0, 255)


def compare(f, a, b):
    return [np.zeros(a.shape, bool), a < b, a == b, a <= b, a > b, a != b, a >= b, np.ones(a.shape, bool)][f]


fb = np.zeros((H, W, 3))
size = [W, 480]
zb = np.full((H, W), np.inf)


def triangle(st, v):
    """v: list of 3 dicts with screen x, y, depth z, 1/w, col0, col1, tex0, tex1"""
    xs, ys = [p['x'] for p in v], [p['y'] for p in v]
    x0, x1 = max(int(np.floor(min(xs))), 0), min(int(np.ceil(max(xs))), W)
    y0, y1 = max(int(np.floor(min(ys))), 0), min(int(np.ceil(max(ys))), H)
    if x1 <= x0 or y1 <= y0:
        return
    area = (xs[1] - xs[0]) * (ys[2] - ys[0]) - (xs[2] - xs[0]) * (ys[1] - ys[0])
    if abs(area) < 1e-6:
        return
    gx, gy = np.meshgrid(np.arange(x0, x1) + 0.5, np.arange(y0, y1) + 0.5)
    l = []
    for i in range(3):
        j, k = (i + 1) % 3, (i + 2) % 3
        l.append(((xs[k] - xs[j]) * (gy - ys[j]) - (ys[k] - ys[j]) * (gx - xs[j])) / area)
    inside = (l[0] >= -1e-9) & (l[1] >= -1e-9) & (l[2] >= -1e-9)
    if not inside.any():
        return
    py, px = np.nonzero(inside)
    lam = np.stack([a[inside] for a in l], 1)
    z = lam @ np.array([p['z'] for p in v])
    px, py = px + x0, py + y0
    bp = st['bp']
    zmode = bp[0x40]
    if zmode & 1:
        keep = compare(zmode >> 1 & 7, z, zb[py, px])
        if not keep.any():
            return
        px, py, lam, z = px[keep], py[keep], lam[keep], z[keep]
    iw = np.array([p['iw'] for p in v])
    plam = lam * iw
    plam /= plam.sum(1, keepdims=True)
    n = len(px)
    ras = [plam @ np.array([p['col0'] for p in v]), plam @ np.array([p['col1'] for p in v])]
    tcs = [plam @ np.array([p[f'tex{k}'] for p in v]) for k in range(2)]

    def tex_of(tmap, coord):
        tex, mode = texture(bp, tmap)
        c = tcs[min(coord, 1)]
        return sample(tex, mode, c[:, 0], c[:, 1])

    out = tev(st, n, tex_of, ras)
    ac = bp[0xF3]
    a = out[:, 3].astype(int)
    p0 = compare(ac >> 16 & 7, a, np.full(n, ac & 255))
    p1 = compare(ac >> 19 & 7, a, np.full(n, ac >> 8 & 255))
    keep = [p0 & p1, p0 | p1, p0 ^ p1, ~(p0 ^ p1)][ac >> 22 & 3]
    if not keep.any():
        return
    px, py, z, out = px[keep], py[keep], z[keep], out[keep]
    cm = bp[0x41]
    if cm >> 3 & 1:
        src, dst = out[:, :3], fb[py, px]
        sa = out[:, 3:4] / 255.0
        if cm >> 11 & 1:
            res = dst - src
        elif cm & 1:
            def factor(f, other):
                return [0.0, 1.0, other / 255.0, 1 - other / 255.0, sa, 1 - sa, 1.0, 0.0][f]
            res = src * factor(cm >> 8 & 7, dst) + dst * factor(cm >> 5 & 7, src)
        else:
            res = src
        fb[py, px] = np.clip(res, 0, 255)
    if zmode & 1 and zmode >> 4 & 1:
        zb[py, px] = z


def transform(xf, vs, count):
    """vertex dicts in clip space"""
    proj = [struct.unpack('>f', struct.pack('>I', xf[0x1020 + i]))[0] for i in range(6)]
    ortho = xf[0x1026] & 1
    mem = np.frombuffer(np.array(xf[:0x100], '>u4').tobytes(), '>f4').astype(float)
    out = []
    for i in range(count):
        m = mem[int(vs['pnidx'][i]) * 4:][:12].reshape(3, 4)
        X, Y, Z = m @ np.append(vs['pos'][i], 1.0)
        if ortho:
            clip = (proj[0] * X + proj[1], proj[2] * Y + proj[3], proj[4] * Z + proj[5], 1.0)
        else:
            clip = (proj[0] * X + proj[1] * Z, proj[2] * Y + proj[3] * Z, proj[4] * Z + proj[5], -Z)
        out.append({'clip': np.array(clip)})
    return out


def shade_inputs(st, vs, verts):
    xf, cp = st['xf'], st['cp']
    mem = np.frombuffer(np.array(xf[:0x100], '>u4').tobytes(), '>f4').astype(float)
    ntex = xf[0x103f] & 15
    for i, v in enumerate(verts):
        for ch in range(2):
            ctl = xf[0x100E + ch]
            mat = xf[0x100C + ch]
            reg = np.array([mat >> 24, mat >> 16 & 255, mat >> 8 & 255, mat & 255], float)
            v[f'col{ch}'] = vs[f'col{ch}'][i] if ctl & 1 else reg
        for k in range(2):
            info = xf[0x1040 + k]
            row = info >> 7 & 31
            if k >= ntex:
                v[f'tex{k}'] = vs[f'tex{k}'][i]
                continue
            src = {0: vs['pos'][i], 5: np.append(vs['tex0'][i], 1.0), 6: np.append(vs['tex1'][i], 1.0)}.get(
                row, np.append(vs['tex0'][i], 1.0))
            idx = (cp[0x30] >> (6 + 6 * k)) & 63
            rows = 3 if info >> 1 & 1 else 2
            m = mem[idx * 4:][:rows * 4].reshape(rows, 4)
            t = m @ np.array([src[0], src[1], src[2], 1.0])
            v[f'tex{k}'] = t[:2] / t[2] if rows == 3 and t[2] else t[:2]


def to_screen(xf, v):
    sx, sy, sz, ox, oy, oz = [struct.unpack('>f', struct.pack('>I', xf[0x101A + i]))[0] for i in range(6)]
    c = v['clip']
    iw = 1.0 / c[3]
    v['x'], v['y'] = ox - 342 + sx * c[0] * iw, oy - 342 + sy * c[1] * iw
    v['z'], v['iw'] = oz + sz * c[2] * iw, iw
    return v


def clip_near(tri):
    """keep the part with w > epsilon"""
    eps, out = 1e-3, []
    for i in range(3):
        a, b = tri[i], tri[(i + 1) % 3]
        ina, inb = a['clip'][3] > eps, b['clip'][3] > eps
        if ina:
            out.append(a)
        if ina != inb:
            t = (eps - a['clip'][3]) / (b['clip'][3] - a['clip'][3])
            out.append({k: a[k] + (b[k] - a[k]) * t for k in ('clip', 'col0', 'col1', 'tex0', 'tex1')})
    return out


def draw(st, prim, vs, count):
    verts = transform(st['xf'], vs, count)
    shade_inputs(st, vs, verts)
    kind = prim & 0xF8
    if kind == 0x90:
        tris = [(i, i + 1, i + 2) for i in range(0, count - 2, 3)]
    elif kind == 0x98:
        tris = [(i, i + 1, i + 2) for i in range(count - 2)]
    elif kind == 0xA0:
        tris = [(0, i, i + 1) for i in range(1, count - 1)]
    elif kind == 0x80:
        tris = [t for i in range(0, count - 3, 4) for t in ((i, i + 1, i + 2), (i, i + 2, i + 3))]
    else:
        stats['lines/points skipped'] += 1
        return
    for t in tris:
        poly = clip_near([verts[i] for i in t])
        poly = [to_screen(st['xf'], dict(p)) for p in poly]
        for i in range(1, len(poly) - 1):
            triangle(st, (poly[0], poly[i], poly[i + 1]))
            stats['triangles'] += 1


# ------------------------------------------------------------------ command stream
def run(render_segment, log=None):
    """parse the whole stream; draw the primitives between EFB->display copy number render_segment-1 and the next"""
    st = {'cp': [0] * 256, 'bp': [0] * 256, 'xf': [0] * 0x1100,
          'creg': np.zeros((4, 4)), 'kreg': np.zeros((4, 4))}
    cp, bp, xf = st['cp'], st['bp'], st['xf']
    mask = [0xffffff]
    copies = [0]
    off_end = len(data)

    def command(buf, off, end):
        op = buf[off]
        off += 1
        if op == 0 or op == 0x48:
            return off
        if op == 0x08:
            cp[buf[off]] = int.from_bytes(buf[off + 1:off + 5], 'big')
            return off + 5
        if op == 0x10:
            hdr = int.from_bytes(buf[off:off + 4], 'big')
            n, addr = (hdr >> 16 & 15) + 1, hdr & 0xffff
            for i in range(n):
                if addr + i < 0x1100:
                    xf[addr + i] = int.from_bytes(buf[off + 4 + 4 * i:off + 8 + 4 * i], 'big')
            return off + 4 + 4 * n
        if op in (0x20, 0x28, 0x30, 0x38):
            v = int.from_bytes(buf[off:off + 4], 'big')
            idx, n, addr = v >> 16, (v >> 12 & 15) + 1, v & 0xfff
            a = 0xAC + (op - 0x20) // 8
            src = (cp[a] & 0x3ffffff) + idx * (cp[a + 0x10] & 0xff)
            for i in range(n):
                xf[addr + i] = int.from_bytes(ram[src + 4 * i:src + 4 * i + 4], 'big')
            return off + 4
        if op == 0x61:
            r, v = buf[off], int.from_bytes(buf[off + 1:off + 4], 'big')
            if r != 0xFE:
                v = (bp[r] & ~mask[0]) | (v & mask[0])
                mask[0] = 0xffffff
            else:
                mask[0] = v
            bp[r] = v
            if 0xE0 <= r <= 0xE7:
                i = (r - 0xE0) // 2
                lo, hi = v & 0x7ff, v >> 12 & 0x7ff
                if v >> 23:
                    bank, lo, hi = st['kreg'], lo & 255, hi & 255
                else:
                    bank = st['creg']
                    lo, hi = lo - 2048 if lo & 1024 else lo, hi - 2048 if hi & 1024 else hi
                if r & 1:
                    bank[i][2], bank[i][1] = lo, hi
                else:
                    bank[i][0], bank[i][3] = lo, hi
            elif r == 0x65:
                src = (bp[0x64] << 5) & 0x1ffffff
                n = (v >> 10 & 0x7ff) * 16
                tluts[v & 1023] = np.frombuffer(ram, '>u2', n, src).astype(np.int64)
                texcache.clear()
            elif r == 0x66:
                texcache.clear()
            elif r == 0x52:
                if v >> 14 & 1:
                    if copies[0] == render_segment:          # the picture's size in the frame buffer
                        size[0], size[1] = (bp[0x4A] & 1023) + 1, (bp[0x4A] >> 10 & 1023) + 1
                    copies[0] += 1
                    if copies[0] == render_segment + 1:
                        raise StopIteration
                else:
                    stats['copies to texture (not modelled)'] += copies[0] == render_segment
                if v >> 11 & 1 and copies[0] <= render_segment:          # clear after copy
                    ar, gb = bp[0x4F], bp[0x50]
                    if copies[0] == render_segment:
                        fb[:] = (ar & 255, gb >> 8 & 255, gb & 255)
                        zb[:] = np.inf
            return off + 4
        if op == 0x40:
            a, n = struct.unpack('>II', buf[off:off + 8])
            a &= 0x1ffffff
            stats['display lists'] += copies[0] == render_segment
            o = a
            while o < a + n:
                o = command(ram, o, a + n)
            return off + 8
        if op & 0x80:
            count = buf[off] << 8 | buf[off + 1]
            off += 2
            lay = layout(cp, op & 7)
            if copies[0] != render_segment:
                return off + count * vsize(lay)
            stats['draws'] += 1
            if buf is data:
                vs, o = vertices(cp, op & 7, count, off)
            else:
                saved = globals()['data']
                globals()['data'] = buf
                vs, o = vertices(cp, op & 7, count, off)
                globals()['data'] = saved
            if log is not None:
                order = bp[0x28]
                log.append(f'draw {op & 0xF8:#x} n={count} stages={(bp[0] >> 10 & 15) + 1} '
                           f'tex={order & 7 if order >> 6 & 1 else None} ortho={xf[0x1026] & 1} attrs={[x[0] for x in lay]}')
            draw(st, op, vs, count)
            return o
        raise ValueError(f'unknown command {op:#x} at {off - 1:#x}')

    off = 0
    try:
        while off < off_end:
            off = command(data, off, off_end)
    except StopIteration:
        pass
    return copies[0]


def count_copies():
    return run(-1)


total = count_copies()
seg = max(total - 1, 0)
stats.clear()
log = [] if '--log' in sys.argv else None
run(seg, log)
if log is not None:
    print('\n'.join(log[:200]))
# the console's video output stretches the frame buffer (512 x 448 in this game) to the TV picture
Image.fromarray(fb[:size[1], :size[0]].astype(np.uint8), 'RGB').resize((640, 480), Image.BILINEAR).save(base + '.png')
print(f'display copies in stream: {total}, drew segment {seg}, frame buffer {size[0]}x{size[1]}')
for k, v in sorted(stats.items()):
    print(f'  {k}: {v}')
