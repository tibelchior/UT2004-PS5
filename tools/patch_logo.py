#!/usr/bin/env python3
"""Swaps the NVIDIA seal of the intro (Textures/NvidiaLogo_T.utx, texture PlaySeal_T, 512x512 RGBA8) for another logo.
The seal keeps its disc and arcs; the NVIDIA mark (colour, and its matte shape in the alpha shine mask) is erased and
the new logo drawn in its place. The package keeps its size, so nothing else changes.
usage: patch_logo.py <NvidiaLogo_T.utx> <logo.png>   (the file is patched in place)"""
import struct, sys, zlib

def read_png(fn):
    d = open(fn, 'rb').read()
    p = 8; idat = b''
    while p < len(d):
        n, t = struct.unpack('>I4s', d[p:p+8])
        if t == b'IHDR': w, h, bd, ct, _, _, il = struct.unpack('>IIBBBBB', d[p+8:p+21])
        elif t == b'IDAT': idat += d[p+8:p+8+n]
        p += 12 + n
    assert bd == 8 and ct == 6 and il == 0, 'need an 8-bit RGBA PNG'
    raw = zlib.decompress(idat); bpp = 4; stride = w * bpp
    out = bytearray(); prev = bytearray(stride); q = 0
    for y in range(h):
        f = raw[q]; line = bytearray(raw[q+1:q+1+stride]); q += 1 + stride
        for i in range(stride):
            a = line[i-bpp] if i >= bpp else 0; b = prev[i]; c = prev[i-bpp] if i >= bpp else 0
            if f == 1: line[i] = (line[i] + a) & 255
            elif f == 2: line[i] = (line[i] + b) & 255
            elif f == 3: line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 255
        out += line; prev = line
    return w, h, out

def idx(d, p):
    b = d[p]; p += 1; neg = b & 0x80; v = b & 0x3f; sh = 6
    if b & 0x40:
        while True:
            b = d[p]; p += 1; v |= (b & 0x7f) << sh; sh += 7
            if not b & 0x80: break
    return (-v if neg else v), p

def main(pkg, logo):
    d = bytearray(open(pkg, 'rb').read())
    tag, ver, lic, flags, nn, noff, ne, eoff, ni, ioff = struct.unpack('<IHHIIIIIII', d[:36])
    p = noff; names = []
    for i in range(nn):
        l = d[p]; p += 1; names.append(bytes(d[p:p+l-1]).decode()); p += l + 4
    p = eoff; off = None
    for i in range(ne):
        c, p = idx(d, p); s, p = idx(d, p); p += 4
        n, p = idx(d, p); p += 4
        sz, p = idx(d, p); o = None
        if sz > 0: o, p = idx(d, p)
        if names[n] == 'PlaySeal_T': off = o
    assert off, 'PlaySeal_T not found'
    # tagged properties up to None
    p = off
    while True:
        n, p = idx(d, p)
        if names[n] == 'None': break
        b = d[p]; p += 1; t = b & 15; sc = (b >> 4) & 7
        if t == 10: _, p = idx(d, p)
        sz = {0: 1, 1: 2, 2: 4, 3: 12, 4: 16}.get(sc)
        if sc == 5: sz = d[p]; p += 1
        elif sc == 6: sz = struct.unpack('<H', d[p:p+2])[0]; p += 2
        elif sc == 7: sz = struct.unpack('<I', d[p:p+4])[0]; p += 4
        if t == 3: sz = 0
        if b & 0x80 and t != 3: p += 1 if d[p] < 128 else (2 if d[p] < 192 else 4)
        p += sz
    count = d[p]; p += 1
    mips = []
    for i in range(count):
        p += 4; n, p = idx(d, p); mips.append((p, n)); p += n + 10
    p0, n0 = mips[0]; W = 512
    assert n0 == W * W * 4
    px = d[p0:p0+n0]                                    # B G R A
    # The disc is smoothly shaded. Fit that shading (a quadratic in x, y) to its clean pixels and repaint the inside
    # of the disc with it, feathered at the rim of the repainted area. The alpha channel is the shine mask: the plain
    # disc has one value, the printed mark a low one (matte ink).
    def terms(x, y):
        u, v = (x - 256) / 160.0, (y - 256) / 160.0
        return (1.0, u, v, u * u, u * v, v * v)
    M = [[0.0] * 6 for _ in range(6)]; R = [[0.0] * 3 for _ in range(6)]
    for y in range(100, 415, 2):
        for x in range(100, 415, 2):
            o = (y * W + x) * 4; c = px[o:o+3]
            if (x - 256) ** 2 + (y - 256) ** 2 > 154 ** 2 or min(c) < 195 or max(c) - min(c) > 45 or not 88 <= px[o+3] <= 95:
                continue
            t = terms(x, y)
            for i in range(6):
                for j in range(6): M[i][j] += t[i] * t[j]
                for k in range(3): R[i][k] += t[i] * c[k]
    for i in range(6):                                   # Gauss-Jordan
        for r in range(6):
            if r != i:
                f = M[r][i] / M[i][i]
                M[r] = [M[r][j] - f * M[i][j] for j in range(6)]
                R[r] = [R[r][k] - f * R[i][k] for k in range(3)]
    coef = [[R[i][k] / M[i][i] for i in range(6)] for k in range(3)]
    matte, shine = 11, 91
    for y in range(100, 413):
        for x in range(100, 413):
            dist = ((x - 256) ** 2 + (y - 256) ** 2) ** 0.5
            if dist > 150: continue
            w = min(1.0, (150 - dist) / 8.0); o = (y * W + x) * 4; t = terms(x, y)
            for k in range(3):
                v = min(255.0, max(0.0, sum(a * b for a, b in zip(coef[k], t))))
                px[o+k] = round(px[o+k] * (1 - w) + v * w)
            px[o+3] = round(px[o+3] * (1 - w) + shine * w)
    lw, lh, lp = read_png(logo)
    tw = 215; th = round(tw * lh / lw); x0 = 256 - tw // 2; y0 = 248 - th // 2
    sx, sy = lw / tw, lh / th
    for ty in range(th):
        ya, yb = int(ty * sy), max(int(ty * sy) + 1, int((ty + 1) * sy))
        for tx in range(tw):
            xa, xb = int(tx * sx), max(int(tx * sx) + 1, int((tx + 1) * sx))
            r = g = bl = a = 0; cnt = 0
            for yy in range(ya, yb):
                row = (yy * lw) * 4
                for xx in range(xa, xb):
                    o = row + xx * 4; al = lp[o+3]
                    r += lp[o] * al; g += lp[o+1] * al; bl += lp[o+2] * al; a += al; cnt += 1
            if a == 0: continue
            cov = a / (cnt * 255.0)
            o = ((y0 + ty) * W + x0 + tx) * 4
            R, G, B = r / a, g / a, bl / a
            px[o]   = round(px[o]   * (1 - cov) + B * cov)
            px[o+1] = round(px[o+1] * (1 - cov) + G * cov)
            px[o+2] = round(px[o+2] * (1 - cov) + R * cov)
            px[o+3] = round(px[o+3] * (1 - cov) + matte * cov)
    d[p0:p0+n0] = px
    # the smaller mips, 2x2 averages
    cur, s = px, W
    for (pm, n) in mips[1:]:
        s //= 2; nxt = bytearray(s * s * 4)
        for y in range(s):
            for x in range(s):
                for c in range(4):
                    i = ((2*y) * 2*s + 2*x) * 4 + c
                    nxt[(y*s+x)*4+c] = (cur[i] + cur[i+4] + cur[i+8*s] + cur[i+8*s+4] + 2) // 4
        assert n == len(nxt)
        d[pm:pm+n] = nxt; cur = nxt
    open(pkg, 'wb').write(d)
    print('patched PlaySeal_T in', pkg)

main(sys.argv[1], sys.argv[2])
