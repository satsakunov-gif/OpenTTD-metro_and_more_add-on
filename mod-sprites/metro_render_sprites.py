#!/usr/bin/env python3
# Renders the mod's sprites from small 3D models (no picture files needed): vehicles in all 8 directions, power
# buildings, icons, underground earth, the park, the portal and the elevated beam.
#
# World axes are those of the game: x goes down-left, y down-right on the screen, z up; a tile is 16 x 16 units.
# One unit along x is (-2, +1) pixels at 1x. True heights are ZK pixels per unit.
#
#   python mod-sprites/metro_render_sprites.py [--only part-of-name] [--out folder] [--sheet file.png]
import argparse, math, os
import numpy as np
from PIL import Image
import metro_pixels

ZK = 2.45
TILE = 10 ** 6              # Part number of tile grounds: no dark rim, neighbours join.
SS = 2                      # supersampling above the 4x sprite
HERE = os.path.dirname(os.path.abspath(__file__))
DIRS = {'N': (-1, -1), 'NE': (-1, 0), 'E': (-1, 1), 'SE': (0, 1), 'S': (1, 1), 'SW': (1, 0), 'W': (1, -1), 'NW': (0, -1)}
LIGHT = np.array([0.62, 0.12, 0.78]); LIGHT /= np.linalg.norm(LIGHT)
VIEW = np.array([1, 1, 0.816]); VIEW /= np.linalg.norm(VIEW)      # towards the camera (30 degrees above the ground)


def c(h):
    return np.array([int(h[i:i + 2], 16) for i in (0, 2, 4)], float)


class Scene:
    """Z-buffered orthographic renderer; positions in pixels at 1x relative to the origin (0, 0)."""
    def __init__(self, left, top, right, bottom):
        self.l, self.t = left, top
        self.k = 4 * SS
        w, h = int(round((right - left) * self.k)), int(round((bottom - top) * self.k))
        self.rgb = np.zeros((h, w, 3)); self.a = np.zeros((h, w), bool)
        self.z = np.full((h, w), -1e9); self.id = np.zeros((h, w), int); self.mask = np.zeros((h, w), bool)
        self.n = 0; self.town = False                        # town: drawn in the manner of the houses, see town_style().
        self.face = np.zeros((h, w), np.uint8)               # 1 top, 2 wall towards x, 3 wall towards y, 4 slanted or round.

    def poly(self, pts, paint, loc=None, nrm=None, two=False, ident=None, light=True, mask=None, bias=0.0):
        """Convex polygon. loc: local coordinates per vertex for paint(l) -> colour array; paint may be a colour."""
        P = np.asarray(pts, float)
        L = np.asarray(loc if loc is not None else pts, float)
        n = np.cross(P[1] - P[0], P[2] - P[0]).astype(float)
        if np.linalg.norm(n) < 1e-9:
            return
        n /= np.linalg.norm(n)
        if nrm is not None and np.dot(n, nrm) < 0:
            n = -n
        if np.dot(n, VIEW) <= 1e-6:
            if not two:
                return
            n = -n
        self.n += 1
        ident = ident if ident is not None else self.n
        S = np.stack([(P[:, 1] - P[:, 0]) * 2, P[:, 0] + P[:, 1] - P[:, 2] * ZK], 1)
        S = (S - [self.l, self.t]) * self.k
        D = P @ VIEW + bias
        h, w = self.a.shape
        for i in range(1, len(P) - 1):
            t = [0, i, i + 1]
            a, b, d = S[t]
            det = (b[0] - a[0]) * (d[1] - a[1]) - (d[0] - a[0]) * (b[1] - a[1])
            if abs(det) < 1e-9:
                continue
            x0, x1 = max(0, int(min(a[0], b[0], d[0])) - 1), min(w, int(max(a[0], b[0], d[0])) + 2)
            y0, y1 = max(0, int(min(a[1], b[1], d[1])) - 1), min(h, int(max(a[1], b[1], d[1])) + 2)
            if x0 >= x1 or y0 >= y1:
                continue
            X, Y = np.meshgrid(np.arange(x0, x1) + .5, np.arange(y0, y1) + .5)
            v = ((X - a[0]) * (d[1] - a[1]) - (d[0] - a[0]) * (Y - a[1])) / det
            q = ((b[0] - a[0]) * (Y - a[1]) - (X - a[0]) * (b[1] - a[1])) / det
            u = 1 - v - q
            e = -1e-6
            dep = u * D[0] + v * D[i] + q * D[i + 1]
            ok = (u >= e) & (v >= e) & (q >= e) & (dep > self.z[y0:y1, x0:x1])
            if not ok.any():
                continue
            ll = (u[ok][:, None] * L[0] + v[ok][:, None] * L[i] + q[ok][:, None] * L[i + 1])
            col = paint(ll) if callable(paint) else np.broadcast_to(np.asarray(paint, float), (len(ll), 3))
            m = np.zeros(len(ll), bool)
            if isinstance(col, tuple):
                col, m = col
            col = np.array(col, float)
            if light:
                f = 0.60 + 0.52 * max(0, float(n @ LIGHT))
                col = col * f
            sy, sx = np.nonzero(ok)
            keep = ~np.isnan(col[:, 0])
            sy, sx = sy[keep] + y0, sx[keep] + x0
            self.rgb[sy, sx] = col[keep]; self.a[sy, sx] = True
            self.z[sy, sx] = dep[ok][keep]; self.id[sy, sx] = ident; self.mask[sy, sx] = m[keep]
            self.face[sy, sx] = 1 if n[2] > .95 else 2 if n[0] > .95 else 3 if n[1] > .95 else 4

    # --- solids ---
    def box(self, x0, y0, z0, x1, y1, z1, paint, top=None, light=True):
        self.n += 1
        def f(p, axis):
            if not callable(p): return p
            return lambda l, p=p, axis=axis: p(l, axis)
        self.poly([(x1, y0, z0), (x1, y1, z0), (x1, y1, z1), (x1, y0, z1)], f(paint, 'x'), light=light)
        self.poly([(x0, y1, z0), (x1, y1, z0), (x1, y1, z1), (x0, y1, z1)], f(paint, 'y'), nrm=(0, 1, 0), light=light)
        self.poly([(x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)], f(top if top is not None else paint, 'z'), light=light)

    def lathe(self, cx, cy, prof, paint, seg=40, cap=None, inner=None):
        """Surface of revolution; prof: (radius, z) from the bottom up."""
        self.n += 1; me = self.n
        A = np.linspace(0, 2 * math.pi, seg + 1)
        for (r0, z0), (r1, z1) in zip(prof, prof[1:]):
            for a0, a1 in zip(A, A[1:]):
                q = [(cx + r0 * math.cos(a0), cy + r0 * math.sin(a0), z0), (cx + r0 * math.cos(a1), cy + r0 * math.sin(a1), z0),
                     (cx + r1 * math.cos(a1), cy + r1 * math.sin(a1), z1), (cx + r1 * math.cos(a0), cy + r1 * math.sin(a0), z1)]
                if r1 < 1e-6: q = q[:3]
                if r0 < 1e-6: q = q[1:]
                m = (a0 + a1) / 2
                out = np.array([math.cos(m) * (z1 - z0 if z1 != z0 else 1e-3), math.sin(m) * (z1 - z0 if z1 != z0 else 1e-3), r0 - r1])
                loc = [(math.atan2(p[1] - cy, p[0] - cx) if abs(p[0] - cx) + abs(p[1] - cy) > 1e-6 else m, 0, p[2]) for p in q]
                loc = [(m + ((l[0] - m + math.pi) % (2 * math.pi) - math.pi), 0, l[2]) for l in loc]
                self.poly(q, paint, loc=loc, nrm=out, ident=me)
                if inner is not None:
                    self.poly(q, inner, loc=loc, nrm=-out, ident=me + 100000)
        if cap is not None:
            r, z = prof[-1]
            self.poly([(cx + r * math.cos(a), cy + r * math.sin(a), z) for a in A[:-1]], cap, nrm=(0, 0, 1))

    def beam(self, p, q, w, paint, light=True):
        """Thin square bar from p to q."""
        p, q = np.array(p, float), np.array(q, float)
        d = q - p; d /= np.linalg.norm(d)
        a = np.cross(d, [0, 0, 1.0]) if abs(d[2]) < .95 else np.array([1.0, 0, 0])
        a /= np.linalg.norm(a); b = np.cross(d, a); a, b = a * w / 2, b * w / 2
        C = [a + b, a - b, -a - b, -a + b]
        self.n += 1; me = self.n
        for i in range(4):
            u, v = C[i], C[(i + 1) % 4]
            self.poly([p + u, p + v, q + v, q + u], paint, nrm=u + v, ident=me, light=light)
        self.poly([q + k for k in C], paint, nrm=d, ident=me, light=light)
        self.poly([p + k for k in C], paint, nrm=-d, ident=me, light=light)

    def major(self, a, f):
        """The value in the middle of every f x f block."""
        h, w = a.shape[0] // f, a.shape[1] // f
        return a[f // 2:h * f:f, f // 2:w * f:f][:h, :w]

    # --- output ---
    def images(self, outline=True, edges=True, crop=None, ground=False):
        """RGBA images for 4x, 2x, 1x and masks."""
        rgb, a = self.rgb.copy(), self.a
        if edges:
            # Soft dark lines between different parts, light on top edges: reads as pixel art.
            for dy, dx in ((0, 2 * SS), (2 * SS, 0)):
                i1, i2 = self.id[:self.id.shape[0] - dy, :self.id.shape[1] - dx], self.id[dy:, dx:]
                z1, z2 = self.z[:self.z.shape[0] - dy, :self.z.shape[1] - dx], self.z[dy:, dx:]
                e = (i1 != i2) & (i1 > 0) & (i2 > 0) & (np.abs(z1 - z2) > .35)
                near1 = e & (z1 < z2); near2 = e & (z2 < z1)
                v = rgb[:rgb.shape[0] - dy, :rgb.shape[1] - dx]; v[near1] *= .72
                v = rgb[dy:, dx:]; v[near2] *= .72
        out = {}
        for zoom in (4, 2, 1):
            f = self.k // zoom
            h, w = a.shape[0] // f, a.shape[1] // f
            A = a[:h * f, :w * f].reshape(h, f, w, f)
            cov = A.mean((1, 3))
            C = (rgb[:h * f, :w * f] * a[:h * f, :w * f, None]).reshape(h, f, w, f, 3).sum((1, 3)) / np.maximum(A.sum((1, 3)), 1)[..., None]
            M = (self.mask[:h * f, :w * f].reshape(h, f, w, f)).mean((1, 3)) > .5 * np.maximum(cov, .01)
            s = cov >= (.5 if not ground else .45)
            if zoom < 4:
                g = C.mean(-1, keepdims=True)
                C = np.where(s[..., None], (C - 128) * (1.08 if zoom == 2 else 1.16) + 128, C)
            if outline:
                pad = np.pad(s, 1)
                inner = pad[:-2, 1:-1] & pad[2:, 1:-1] & pad[1:-1, :-2] & pad[1:-1, 2:]
                T = (self.id[:h * f, :w * f] == TILE).reshape(h, f, w, f).mean((1, 3)) > .5 * np.maximum(cov, .01)
                rim = s & ~inner & ~T
                C[rim] *= {4: .38, 2: .50, 1: .82 if self.town else .66}[zoom]
            if self.town and zoom == 1: C = town_style(C, s, self.major(self.face, f), self.major(self.id, f))
            C = np.clip(np.round(C / 6) * 6, 0, 255)
            img = np.zeros((h, w, 4), np.uint8)
            img[..., :3] = C; img[..., 3] = s * 255
            img[~s] = 0
            msk = None
            if self.mask.any():
                msk = np.zeros((h, w), np.uint8)
                lum = C.max(-1)
                msk[M & s] = 0xCA                                    # Middle of the company colour ramp.
                img[M & s, :3] = np.clip(lum[M & s] * .72, 0, 255)[:, None]
            out[zoom] = (img, msk)
        return out


def crop_vehicle(ims, ox, oy):
    """Crop around the origin so that it stays at (w/2, 3h/4), as the game places vehicles."""
    img = ims[1][0]
    a4 = ims[4][0][..., 3] > 0
    ys, xs = np.nonzero(a4)
    hw = int(math.ceil(max(ox - xs.min() / 4, (xs.max() + 1) / 4 - ox)))
    up, dn = oy - ys.min() / 4, (ys.max() + 1) / 4 - oy
    q = int(math.ceil(max(up / 3, dn)))                               # height = 4q, origin at 3q
    res = {}
    for z, (im, m) in ims.items():
        t, l = (oy - 3 * q) * z, (ox - hw) * z
        res[z] = (im[t:t + 4 * q * z, l:l + 2 * hw * z], None if m is None else m[t:t + 4 * q * z, l:l + 2 * hw * z])
    return res


OUT = os.path.join(HERE, 'game')
DONE = []
RIVER = np.array([(36, 72, 116), (40, 76, 120), (44, 80, 124), (48, 84, 128), (72, 108, 152)])   # Pixels of OpenGFX2 Classic.


def save(sec, name, ims):
    os.makedirs(os.path.join(OUT, sec), exist_ok=True)
    # Only the 1x picture counts: the game's pixel size and palette, enlarged for the other zooms.
    im, m = ims[1]
    q = im.copy(); q[..., :3] = metro_pixels.quantize(im[..., :3]); q[im[..., 3] == 0] = 0
    if name.startswith('hydro_dam'):                          # The game palette has no blue of the rivers: take theirs for the water behind the dam.
        d = ((im[..., None, :3].astype(int) - RIVER) ** 2).sum(-1); w = (d.min(-1) < 2500) & (im[..., 2] > im[..., 0] + 12) & (im[..., 3] > 0); q[w, :3] = RIVER[d.argmin(-1)][w]
    if m is not None: q[m > 0] = im[m > 0]
    big = metro_pixels.enlarge(q); masks = metro_pixels.enlarge(m) if m is not None else None
    ims = {z: (big[z], masks[z] if masks else None) for z in big}
    for z, (im, m) in ims.items():
        Image.fromarray(im, 'RGBA').save(os.path.join(OUT, sec, f'{name}_{z}x.png'))
        if m is not None:
            Image.fromarray(np.dstack([m, m, m, np.full_like(m, 255)]), 'RGBA').save(os.path.join(OUT, sec, f'{name}_{z}x_mask.png'))
    DONE.append((sec + '/' + name, ims[4][0]))


# ------------------------------------------------------------------------------------------------- vehicles
DARK, TYRE, GLASS, GLASS2 = c('26282c'), c('1d1e21'), c('2c3f4e'), c('55788c')


def loft(sc, D, sections, paint, scale):
    """Vehicle body: sections (s, half width, z bottom, z roof edge, z roof middle, roof half width)."""
    f = np.array([D[0], D[1], 0.0]); f /= np.linalg.norm(f); r = np.array([-f[1], f[0], 0.0])
    sc.n += 1; me = sc.n
    def ring(q):
        s, w, zb, ze, zr, rw = q
        pr = [(-w, zb), (-w, ze - .25), (-(w + rw) / 2 - .03, (ze + zr) / 2 + .08), (-rw, zr), (rw, zr), ((w + rw) / 2 + .03, (ze + zr) / 2 + .08), (w, ze - .25), (w, zb)]
        return [((f * s * scale + r * y + [0, 0, z]), (s, y, z)) for y, z in pr]
    R = [ring(q) for q in sections]
    kinds = ['side', 'side', 'roof', 'roof', 'roof', 'side', 'side']
    for A, B in zip(R, R[1:]):
        mid = np.mean([p for p, _ in A + B], 0)
        for i in range(7):
            q = [A[i], A[i + 1], B[i + 1], B[i]]
            k = 'side' if i in (0, 6) else 'roof'
            cc = np.mean([p for p, _ in q], 0) - mid
            for tri in ((0, 1, 2), (0, 2, 3)):
                sc.poly([q[j][0] for j in tri], lambda l, k=k: paint(l, k), loc=[q[j][1] for j in tri], nrm=cc, ident=me)
    for ring_, sg, k in ((R[0], -1, 'back'), (R[-1], 1, 'front')):
        sc.poly([p for p, _ in ring_], lambda l, k=k: paint(l, k), loc=[l for _, l in ring_], nrm=f * sg, ident=me)
    return f, r


def vbox(sc, f, r, s0, s1, y0, y1, z0, z1, col, scale, paint=None):
    P = lambda s, y, z: f * s * scale + r * y + np.array([0, 0, z])
    sc.n += 1; me = sc.n
    for pts, n in (([(s0, y0, z0), (s1, y0, z0), (s1, y0, z1), (s0, y0, z1)], -r), ([(s0, y1, z0), (s1, y1, z0), (s1, y1, z1), (s0, y1, z1)], r),
                   ([(s0, y0, z0), (s0, y1, z0), (s0, y1, z1), (s0, y0, z1)], -f), ([(s1, y0, z0), (s1, y1, z0), (s1, y1, z1), (s1, y0, z1)], f),
                   ([(s0, y0, z1), (s1, y0, z1), (s1, y1, z1), (s0, y1, z1)], np.array([0, 0, 1.0]))):
        sc.poly([P(*p) for p in pts], paint if paint else col, loc=pts, nrm=n, ident=me)


def rail_paint(t, L, head, tail):
    """Livery of a train or tram car; t: dict of colours and layout."""
    n = t.get('doors', 3); body, low, roof = c(t['body']), c(t.get('low', t['body'])), c(t['roof'])
    stripe = t.get('stripe'); wz = t.get('win', (1.75, 2.75)); door = c(t.get('door', t['body'])) * t.get('doord', .82)
    def paint(l, k):
        s, y, z = l[:, 0], l[:, 1], l[:, 2]
        col = np.tile(body, (len(l), 1))
        if k == 'roof':
            col[:] = roof
            if t.get('ribs'): col[(np.floor((s + 50) / .5) % 2) == 0] *= .93
            if t.get('rstripe') is not None: col[np.abs(y) < .25] = c(t['rstripe'])
            return col
        zl = t.get('lowz', 1.55)
        col[z < zl] = low
        if stripe:
            for a, b, h in stripe: col[(z >= a) & (z < b)] = c(h)
        if k == 'side':
            u = (s + L / 2) / L
            pos = u * n % 1
            win = (z > wz[0]) & (z < wz[1])
            if t.get('strip'):                      # continuous glass
                col[win] = GLASS; col[win & (((u * n * 4) % 1) < .06)] = GLASS2
            else:
                w = win & (np.abs((u * n * 3) % 1 - .5) < .33); col[w] = GLASS
                col[w & (z > wz[1] - .28)] = GLASS2
            d = np.abs(pos - .5) < .5 * .85 * n / L
            dz = (z > .75) & (z < wz[1] + .12)
            col[d & dz] = door
            col[d & dz & win] = GLASS * 1.15
            col[(np.abs(pos - .5) < .02 * n) & dz] = DARK
            if t.get('hazard') is not None:
                h = (z > .95) & (z < 1.5) & (u > .60) & (u < .92)
                col[h] = np.where((((s + z) * 2.2) % 1 < .5)[h][:, None], c('e8b020'), c('2a2a2c'))
            cab = (s > L / 2 - .8) if head else np.zeros(len(l), bool)
            if head and t.get('cabside', True):
                col[cab & (z > wz[0] + .02) & (z < wz[1]) & (s < L / 2 - .15)] = GLASS
        else:
            is_cab = (k == 'front' and head) or (k == 'back' and tail)
            f = (np.abs(y) < t.get('fw', 1.12)) & (z > t.get('fz', 1.72)) & (z < 2.9)
            if is_cab:
                if 'face' in t: col[:] = c(t['face'])
                col[f] = GLASS; col[f & (z > 2.6)] = GLASS2
                if t.get('split'): col[f & (np.abs(np.abs(y) - .42) < .09)] = body
                lamp = (np.abs(np.abs(y) - .95) < .25) & (np.abs(z - 1.2) < .22)
                col[lamp] = c('fff3b0') if k == 'front' else c('d83028')
                if t.get('sign'): col[(np.abs(y) < .5) & (z > 2.95) & (z < 3.2)] = c('f0a020')
            else:
                col[(np.abs(y) < .45) & (z > .8) & (z < 2.7)] = body * .55
        return col
    return paint


def rail_vehicle(t, dirname, head=True, tail=True, L=7.5):
    D = DIRS[dirname]; diag = 0 in D
    k = 1.0 if diag else math.sqrt(2) * .97
    sc = Scene(-24, -30, 24, 14)
    W = t.get('w', 1.42); zr = t.get('h', 3.55); zb = .72
    nose = t.get('nose', 0); h = L / 2
    ze = zr - .45
    mid = (W, zb, ze, zr, W * .62)
    secs = [(-h, *mid)] if not (tail and nose) else [(-h, W * .72, zb + .1, 1.5, 1.75, W * .45), (-h + nose * .45, W * .92, zb, 2.5, 2.9, W * .55), (-h + nose, *mid)]
    secs += [(h, *mid)] if not (head and nose) else [(h - nose, *mid), (h - nose * .45, W * .92, zb, 2.5, 2.9, W * .55), (h, W * .72, zb + .1, 1.5, 1.75, W * .45)]
    base = rail_paint(t, L, head, tail)
    def paint(l, kd):
        col = base(l, kd)
        if nose:
            s, y, z = l[:, 0], l[:, 1], l[:, 2]
            for sg, on in ((1, head), (-1, tail)):
                if not on: continue
                q = (sg * s - (h - nose)) / nose
                nz = q > 0
                col[nz] = c(t.get('nosecol', t['body']))
                col[nz & (z < 1.25)] = c(t.get('low', t['body']))
                gl = nz & (kd == 'roof') & (q > .12) & (q < .72) & (np.abs(y) < W * .62)
                col[gl] = GLASS; col[gl & (q < .3)] = GLASS2
                col[nz & (kd != 'roof') & (z > 1.8) & (z < 2.6) & (q < .45)] = GLASS
                col[(q > .82) & (np.abs(np.abs(y) - .62) < .25) & (z > 1.1) & (z < 1.65)] = c('fff3b0') if sg > 0 else c('d83028')
        return col
    f, r = loft(sc, D, secs, paint, k)
    # Bogies and the frame between them.
    for s in (-h * .62, h * .62):
        vbox(sc, f, r, s - .95, s + .95, -1.05, 1.05, .05, .8, TYRE, k, lambda l: np.where((np.abs(np.abs((l[:, 0]) % 1.9 - .95)) < .0)[:, None], TYRE, np.where(((np.abs(np.abs(l[:, 0] - round(0)) % .95 - .47) < .16) & (l[:, 2] < .5))[:, None], c('70747a'), TYRE)))
    vbox(sc, f, r, -h * .32, h * .32, -.95, .95, .3, .8, c('3a3c40'), k)
    for s, w, ln, hh, col in t.get('units', ()):
        vbox(sc, f, r, s - ln / 2, s + ln / 2, -w, w, zr - .05, zr + hh, c(col), k)
    if t.get('panto') is not None and head:
        P = lambda s, y, z: f * s * k + r * y + np.array([0, 0, z])
        s0 = t['panto']
        for y in (-.4, .4):
            sc.beam(P(s0 - .9, y, zr), P(s0 + .1, y, zr + .75), .14, c('50545a')); sc.beam(P(s0 + .1, y, zr + .75), P(s0 - .7, y, zr + 1.5), .14, c('50545a'))
        sc.beam(P(s0 - .7, -.85, zr + 1.5), P(s0 - .7, .85, zr + 1.5), .2, c('7c828a'))
    if t.get('coal'):
        rng = np.random.RandomState(4)
        for _ in range(46):
            s, y = rng.uniform(-h + .7, h - .7), rng.uniform(-.95, .95)
            q = rng.uniform(.25, .5); z = zr + .1 + .55 * (1 - (abs(y) / 1.2) ** 2) + rng.uniform(-.1, .15)
            vbox(sc, f, r, s - q, s + q, y - q, y + q, z - .4, z, c('2b2c31') * rng.uniform(.75, 1.6), k)
    return crop_vehicle(sc.images(), 24, 30)


AC = [(-1.9, .75, 1.5, .32, 'b8bcc0'), (1.6, .75, 1.5, .32, 'b8bcc0')]
VENT = [(-2.2, .35, .8, .28, '8e9296'), (0, .35, .8, .28, '8e9296'), (2.2, .35, .8, .28, '8e9296')]
TRAINS = {
    'a': dict(body='dfe4e8', low='2c5fae', roof='a7adb3', stripe=[(1.5, 1.62, 'f4f6f8')], doors=3, split=True, units=VENT, door='2c5fae', doord=.9),
    'e': dict(body='efe3c0', low='1f4a86', roof='8d9298', stripe=[(1.52, 1.66, 'c9b680')], doors=4, split=True, units=VENT, door='1f4a86', doord=1.0, face='efe3c0'),
    'premetro': dict(body='f2efe6', low='b8262c', roof='9a9ea2', doors=3, stripe=[(1.5, 1.62, 'b8262c')], panto=1.0, door='b8262c', units=[(-2.0, .6, 1.4, .3, '7d8186')], sign=True, w=1.34),
    '2000': dict(body='f1f4f7', low='f1f4f7', roof='c3c9ce', stripe=[(1.12, 1.5, '1f62c4')], doors=4, strip=True, units=AC, nose=.7, nosecol='f1f4f7', door='d8dee4'),
    'diametr': dict(body='c6ccd3', low='aab1b9', roof='9ba2aa', stripe=[(1.12, 1.45, 'd1262c')], doors=2, strip=True, units=AC, nose=1.9, nosecol='d1262c', door='d1262c', doord=.95),
    'deep': dict(body='4a4f57', low='33373d', roof='5d636b', doors=3, hazard=1, units=[(-1.9, .7, 1.5, .4, '3a3e44'), (1.6, .7, 1.5, .4, '3a3e44')], door='6a7079', doord=1, split=True, sign=True, stripe=[(1.55, 1.66, 'e8b020')]),
    'vacuum': dict(body='f4f8fb', low='e4ebf0', roof='eef3f7', stripe=[(1.2, 1.4, '35c3e6')], doors=2, strip=True, nose=1.7, nosecol='f4f8fb', rstripe='35c3e6', door='e4ebf0', w=1.46, h=3.4),
    'capsule': dict(body='23262c', low='16181c', roof='2c3037', stripe=[(1.15, 1.42, '28d6f4')], doors=2, strip=True, nose=2.2, nosecol='23262c', rstripe='28d6f4', door='343942', doord=1, w=1.46, h=3.4),
}
WAGONS = {
    'coal': dict(body='2f4f9e', low='28448a', roof='1d1e22', h=2.75, coal=1, open=1),
    'covered': dict(body='4f7f9e', low='456f8b', roof='a9b0b5', ribs=1),
    'mail': dict(body='b52a2a', low='9b2222', roof='8d9298', stripe=[(1.6, 1.95, 'f0b429')], units=VENT),
}
TRAMS = {
    't50': dict(body='f0e4bf', low='b3282c', roof='8b8f94', stripe=[(1.52, 1.66, 'b3282c')], doors=2, split=True, panto=.2, door='b3282c', w=1.25, h=3.4, sign=True),
    't70': dict(body='f0ece0', low='c8372d', roof='9fa3a7', stripe=[(1.5, 1.62, 'c8372d')], doors=3, panto=.8, units=[(-1.8, .55, 1.5, .28, '7d8186')], door='c8372d', w=1.25, h=3.4, sign=True),
    'lowfloor': dict(body='f3f5f6', low='2f9e58', roof='c9ced2', stripe=[(1.0, 1.4, '2f9e58')], win=(1.4, 2.75), doors=3, strip=True, panto=.6, units=[(-2.0, .7, 1.8, .4, 'aeb4b9'), (2.0, .7, 1.3, .4, 'aeb4b9')], nose=.8, nosecol='2f9e58', door='2f9e58', w=1.28, h=3.4),
    'aero': dict(body='cfd3de', low='a7acc0', roof='dfe2ea', stripe=[(1.0, 1.2, '7a62d8')], win=(1.3, 2.75), doors=2, strip=True, nose=1.5, nosecol='cfd3de', rstripe='7a62d8', door='b8bccd', w=1.3, h=3.3, units=[(0, .5, 1.6, .22, '8c90a6')]),
}


def wagon_paint(kind, t, L):
    base = rail_paint(dict(t, doors=1), L, False, False)
    def paint(l, k):
        s, y, z = l[:, 0], l[:, 1], l[:, 2]
        if k == 'roof': return base(l, k)
        col = np.tile(c(t['body']), (len(l), 1))
        col[z < 1.1] = c(t['low'])
        for a, b, h in t.get('stripe', ()): col[(z >= a) & (z < b)] = c(h)
        if k == 'side':
            rib = np.abs(((s + 20) / .94) % 1 - .5) > .42
            col[rib] *= .78
            if kind != 'coal':
                d = np.abs(s) < 1.0
                col[d & (z > .85) & (z < 2.95)] = c(t['body']) * 1.18 if kind == 'covered' else c('b9bec3')
                col[(np.abs(np.abs(s) - 1.0) < .08) | (np.abs(s) < .06)] *= .6
        else:
            col[np.abs(np.abs(y) - .7) < .1] *= .75
        return col
    return paint


def wagon(kind, dirname):
    global rail_paint
    t = WAGONS[kind]; keep = rail_paint
    rail_paint = lambda tt, L, h, b: wagon_paint(kind, t, L) if tt is t else keep(tt, L, h, b)
    try:
        return rail_vehicle(t, dirname, False, False, 7.3)
    finally:
        rail_paint = keep


# (length, width half, body height, cabin from, to, roof height, bonnet drop, kind)
CARS = {
    'car_1950': dict(L=4.3, w=.98, hb=1.35, cab=(-1.25, .75), top=(-.75, .3), hr=2.2, chrome=1, round=1),
    'car_1965': dict(L=4.5, w=1.0, hb=1.2, cab=(-1.45, .85), top=(-.95, .3), hr=2.0, chrome=1),
    'car_1980': dict(L=4.4, w=1.0, hb=1.2, cab=(-1.6, .85), top=(-1.2, .25), hr=2.0),
    'car_1990': dict(L=4.1, w=1.0, hb=1.25, cab=(-2.0, .95), top=(-1.55, .2), hr=2.1, round=1),
    'car_2010': dict(L=4.4, w=1.05, hb=1.3, cab=(-2.0, 1.35), top=(-1.1, .25), hr=2.15, round=1),
    'van_1950': dict(L=4.7, w=1.05, hb=1.35, van=(-2.3, .55), cab=(.4, 1.35), top=(.4, .95), hr=2.45, vh=2.75, chrome=1),
    'van_1965': dict(L=4.8, w=1.08, hb=1.35, van=(-2.4, .95), cab=(.8, 2.2), top=(.8, 1.7), hr=2.6, vh=2.8),
    'van_1990': dict(L=5.0, w=1.1, hb=1.4, van=(-2.5, .75), cab=(.6, 2.0), top=(.6, 1.2), hr=2.8, vh=3.0),
}


def car(name, dirname):
    t = CARS[name]; D = DIRS[dirname]; k = 1.0 if 0 in D else 1.12
    sc = Scene(-16, -22, 16, 10)
    L, w = t['L'], t['w']; h = L / 2; hb = t['hb']; BODY = c('c8c8c8')
    def body(l, kd):
        s, y, z = l[:, 0], l[:, 1], l[:, 2]
        col = np.tile(BODY, (len(l), 1)); m = np.ones(len(l), bool)
        def put(q, cc): col[q] = cc; m[q] = False
        put(z < .48, c('3a3b3e'))
        if t.get('chrome') and kd in ('front', 'back'): put((z > .5) & (z < .68), c('dfe3e6'))
        if kd == 'front':
            put((np.abs(np.abs(y) - w * .72) < .2) & (np.abs(z - .88) < .17), c('fff6c8')); put((np.abs(y) < w * .42) & (np.abs(z - .85) < .14), c('2a2b2e'))
        if kd == 'back': put((np.abs(np.abs(y) - w * .74) < .2) & (np.abs(z - .9) < .15), c('d02a22'))
        if kd == 'side': col[(np.abs(s - .1) < .05) & (z > .55)] *= .6
        return col, m
    r_ = .16 if t.get('round') else .05
    secs = [(-h, w * (1 - r_), .32, hb * .86, hb * .92, w * .8), (-h + .4, w, .3, hb, hb + .03, w * .9), (h - .55, w, .3, hb * .97, hb, w * .9), (h, w * (1 - r_), .32, hb * .78, hb * .84, w * .78)]
    f, r = loft(sc, D, secs, body, k)
    P = lambda s, y, z: f * s * k + r * y + np.array([0, 0, z])
    def cabin(a, b, ta, tb, hr, glass_side=True, glass_back=True):
        lo, hi, W, T = hb - .05, hr, w * .93, w * .76
        sc.n += 1; me = sc.n
        V = {(i, j, q): P((a, b)[i] if q == 0 else (ta, tb)[i], (-W, W)[j] if q == 0 else (-T, T)[j], (lo, hi)[q]) for i in (0, 1) for j in (0, 1) for q in (0, 1)}
        def side(l):
            u, v = l[:, 0], l[:, 1]
            col = np.tile(BODY, (len(l), 1)); m = np.ones(len(l), bool)
            g = (v > .1) & (v < .86) & (u > .09) & (u < .91) & (np.abs(u - .52) > .035)
            if glass_side: col[g] = GLASS; m[g] = False; col[g & (v > .62)] = GLASS2
            return col, m
        def scr(l):
            u, v = l[:, 0], l[:, 1]
            col = np.tile(BODY, (len(l), 1)); m = np.ones(len(l), bool)
            g = (v > .08) & (v < .9) & (u > .08) & (u < .92); col[g] = GLASS; m[g] = False; col[g & (u + v > 1.15)] = GLASS2
            return col, m
        uv = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]
        sc.poly([V[0, 0, 0], V[1, 0, 0], V[1, 0, 1], V[0, 0, 1]], side, uv, -r, ident=me); sc.poly([V[0, 1, 0], V[1, 1, 0], V[1, 1, 1], V[0, 1, 1]], side, uv, r, ident=me)
        sc.poly([V[1, 0, 0], V[1, 1, 0], V[1, 1, 1], V[1, 0, 1]], scr, uv, f, ident=me)
        sc.poly([V[0, 0, 0], V[0, 1, 0], V[0, 1, 1], V[0, 0, 1]], scr if glass_back else (lambda l: (np.tile(BODY, (len(l), 1)), np.ones(len(l), bool))), uv, -f, ident=me)
        sc.poly([V[0, 0, 1], V[1, 0, 1], V[1, 1, 1], V[0, 1, 1]], lambda l: (np.tile(BODY, (len(l), 1)), np.ones(len(l), bool)), None, (0, 0, 1), ident=me)
    if 'van' in t:
        a, b = t['van']
        def pv(l):
            col = np.tile(BODY, (len(l), 1)); m = np.ones(len(l), bool)
            q = np.abs(l[:, 2] - 2.0) < .2; col[q] = c('f2f2f2'); m[q] = False
            return col, m
        vbox(sc, f, r, a, b, -w * .97, w * .97, .5, t['vh'], None, k, pv)
        cabin(*t['cab'], *t['top'], t['hr'], glass_back=False)
    else:
        cabin(*t['cab'], *t['top'], t['hr'])
    for s in (-h * .6, h * .62):
        for y in (-w - .02, w + .02):
            C = P(s, y, .42); n = r * np.sign(y)
            sc.n += 1
            for rad, col, b in ((.46, TYRE, .03), (.2, c('a9adb2'), .06)):
                sc.poly([C + f * k * rad * math.cos(q) / (k if k > 1 else 1) + np.array([0, 0, rad * math.sin(q)]) for q in np.linspace(0, 2 * math.pi, 13)[:-1]], col, nrm=n, bias=b, ident=sc.n)
    return crop_vehicle(sc.images(), 16, 22)


# ------------------------------------------------------------------------------------------------- buildings
def tile_scene(height):
    sc = Scene(-32, 31 - height, 32, 31); sc.town = True
    return sc


GRAIN = np.random.RandomState(11).rand(256, 256)               # The same grain in every frame of an animation.
TGLASS, TGLASS2 = c('3a3c62'), c('66668e')                     # Windows of houses: blue violet.


def grain(shape, amp):
    """Speckles anchored to the bottom of the picture."""
    h, w = shape
    g = GRAIN[(np.arange(h)[:, None] - h) % 256, np.arange(w)[None] % 256]
    return 1 + (np.digitize(g, (.14, .42, .80)) - 1.6) * amp


def town_style(C, s, face, ident):
    """The manner of OpenGFX2: grainy stone and gravel, light upper edges, light corners of the walls."""
    C = C.copy(); lum = C.mean(-1); sat = C.max(-1) - C.min(-1)
    grey = sat < 34
    top = s & (face == 1); wall = s & ((face == 2) | (face == 3))
    stone = top & (ident == TILE)
    C[stone] *= .86
    amp = np.where(top & grey, .13, np.where(top, .09, np.where(wall, .045, .03)))
    C *= (1 + (grain(s.shape, 1.) - 1) * amp)[..., None]
    # Upper edge of a building: the roof pixels just above a wall.
    below = np.zeros_like(s); below[:-1] = wall[1:] & (ident[1:] != TILE)
    edge = top & (ident != TILE) & below & (lum > 60)
    C[edge] = np.minimum(C[edge] * (190 / np.maximum(C[edge].max(-1, keepdims=True), 60)), 235)
    # The corner between the two visible walls.
    corner = np.zeros_like(s); corner[:, :-1] = (face[:, :-1] == 2) & (face[:, 1:] == 3)
    corner &= s & (lum > 90); C[corner] = np.minimum(C[corner] * 1.22 + 8, 245)
    return np.clip(C, 0, 255)


def picture(name):
    """A picture of the user (raw/pictures_1x), its colours and surfaces brought to the houses around it."""
    im = np.array(Image.open(os.path.join(HERE, 'raw', 'pictures_1x', name + '.png')).convert('RGBA')); s = im[..., 3] > 0
    C = im[..., :3].astype(float); R, G, B = C[..., 0], C[..., 1], C[..., 2]; lum = C.mean(-1); sat = C.max(-1) - C.min(-1)
    amp = np.full(s.shape, .05)
    glass = s & (B > R + 18) & (G > R + 4); C[glass] = np.stack([lum[glass] * .82, lum[glass] * .82, np.minimum(lum[glass] * 1.22 + 10, 235)], -1)
    if name == 'stadium':
        lawn = s & (G > R + 25) & (G > B + 40)
        ys, xs = np.nonzero(lawn); cx, cy = (xs.min() + xs.max() + 1) / 2, (ys.min() + ys.max() + 1) / 2
        X, Y = np.meshgrid(np.arange(s.shape[1]) + .5 - cx, np.arange(s.shape[0]) + .5 - cy); u, v = X / 2 + Y, Y - X / 2      # Along the sides of the pitch.
        m = np.abs(u[lawn]).max()
        C[lawn] = np.where(((u / m * 4).astype(int) % 2 == 0)[..., None], c('4c8a1c'), c('3f7616'))[lawn]
        e = .8; A, D = m * .82, m * .82
        lines = ((np.abs(np.abs(u) - A) < e) & (np.abs(v) < D + e)) | ((np.abs(np.abs(v) - D) < e) & (np.abs(u) < A + e)) | ((np.abs(u) < e) & (np.abs(v) < D)) | (np.abs(np.hypot(X / 2, Y) - m * .2) < .5)
        C[lawn & lines] = c('e4ecdc'); amp[lawn] = .10
        roof = s & (R > 190) & (R > B + 25) & (G > B); C[roof] = c('868a88') * (lum[roof] / 220)[:, None]; amp[roof] = .13
    else:
        grey = s & (sat < 30) & (lum > 95); C[grey] *= .92; amp[grey] = .10
    C *= (1 + (grain(s.shape, 1.) - 1) * amp)[..., None]
    im[..., :3] = np.clip(C, 0, 255); im[~s] = 0
    return {1: (im, None)}


def noise(shape_seed, l, size, amp):
    q = np.floor(l[:, :2] / size).astype(int)
    h = (q[:, 0] * 374761393 + q[:, 1] * 668265263 + shape_seed * 982451653) & 0xffffffff
    h = ((h ^ (h >> 13)) * 1274126177) & 0xffffffff
    return 1 + ((h >> 8) % 1000 / 1000 - .5) * amp


def slab(sc, col='9a9b98', grid=4.0, x0=0, y0=0, x1=16, y1=16, z=0):
    base = c(col)
    def p(l):
        cc = base * noise(3, l, grid, .10)[:, None]
        e = (np.minimum(l[:, 0] % grid, l[:, 1] % grid) < .16); cc[e] *= .84
        return cc
    sc.poly([(x0, y0, z), (x1, y0, z), (x1, y1, z), (x0, y1, z)], p, ident=TILE)


def grass(sc, x0=0, y0=0, x1=16, y1=16):
    """Nothing: the game draws its own grass (or snow, or sand) under the picture."""


def fence(sc, sides='xyXY', h=1.6, col='8b9096', a=.4, b=15.6):
    col = c(col)
    def seg(p, q):
        d = np.array(q, float) - np.array(p, float); n = 9
        for i in range(n + 1): sc.beam(np.append(p + d * i / n, 0), np.append(p + d * i / n, h), .16, col)
        for z in (h * .45, h): sc.beam(np.append(p, z), np.append(q, z), .13, col)
    p = lambda *q: np.array(q, float)
    if 'x' in sides: seg(p(a, a), p(a, b))
    if 'y' in sides: seg(p(a, a), p(b, a))
    if 'X' in sides: seg(p(b, a), p(b, b))
    if 'Y' in sides: seg(p(a, b), p(b, b))


def windows(col, nx, z0, z1, rows=1, frame=None, wide=.62, tall=.6, lit=TGLASS):
    col = c(col)
    def p(l, ax):
        cc = np.tile(col, (len(l), 1))
        if ax == 'z': return cc
        u = l[:, 1] if ax == 'x' else l[:, 0]
        v = (l[:, 2] - z0) / (z1 - z0) * rows
        ok = (v > 0) & (v < rows) & (np.abs(u / nx % 1 - .5) < wide / 2) & (np.abs(v % 1 - .5) < tall / 2)
        cc[ok] = lit; cc[ok & (v % 1 > .62)] = np.minimum(lit * 1.7, 255)
        return cc
    return p


def tree(sc, x, y, s=1.0, seed=0, col='4d7f33'):
    sc.beam((x, y, 0), (x, y, 1.6 * s), .4 * s, c('5f4630'))
    rng = np.random.RandomState(seed)
    for _ in range(7):
        dx, dy, z = rng.uniform(-.8, .8) * s, rng.uniform(-.8, .8) * s, rng.uniform(1.7, 3.4) * s
        q = rng.uniform(.7, 1.05) * s
        sc.lathe(x + dx, y + dy, [(.01, z - q), (q * .8, z - q * .55), (q, z), (q * .8, z + q * .55), (.01, z + q)], c(col) * rng.uniform(.8, 1.2), 10)


def insulator(sc, x, y, z, h=1.0):
    sc.lathe(x, y, [(.22, z), (.34, z + h * .15), (.2, z + h * .3), (.34, z + h * .5), (.2, z + h * .65), (.3, z + h * .85), (.1, z + h)], c('8a4a2a'), 10)


def transformer(sc, x, y, w=3.6, d=2.6, h=2.6):
    sc.box(x, y, .2, x + w, y + d, h, lambda l, ax: np.where(((l[:, 1] if ax == 'x' else l[:, 0]) / .5 % 1 < .3)[:, None], c('5f6e64'), c('7f9186')) if ax != 'z' else np.tile(c('93a498'), (len(l), 1)))
    for i in range(3): insulator(sc, x + w * (.2 + .3 * i), y + d / 2, h, 1.3)


def substation(state=0, battery=False):
    """state: 0 under voltage, 1 the same with a spark, 2 without power, 3 not enough power."""
    lit = (c('f2c84e'), c('f2c84e'), TGLASS * .6, c('b06a22'))[state]; lamp = c(('5ee04a', '5ee04a', 'ff3a24', 'ffae1e')[state])
    sc = tile_scene(64); slab(sc, 'a3a29a', 2.0); fence(sc, 'xy')
    steel = c('9ea6ad')
    for x in (3, 13):
        for y in (3.2, 9.2):
            for dy in (0, .9): sc.beam((x, y + dy, 0), (x, y + .45, 8.2), .22, steel)
            for i in range(5): sc.beam((x, y + .05 + (i % 2) * .8, .8 + i * 1.3), (x, y + .85 - (i % 2) * .8, 2.1 + i * 1.3), .13, steel)
    for y in (3.6, 9.6):
        sc.beam((2.4, y, 7.6), (13.6, y, 7.6), .4, steel)
        for x in (5, 8, 11):
            insulator(sc, x, y, 6.2, 1.3)
    for x in (5, 8, 11): sc.beam((x, 3.6, 6.2), (x, 9.6, 6.2), .1, c('303338'))
    transformer(sc, 3.2, 5.2); transformer(sc, 9.2, 5.2)
    sc.box(2, 11.8, 0, 7.5, 14.4, 3, windows('c9c2ae', 1.8, 1.1, 2.5, 1, wide=.5, lit=lit), c('6c6f70'))
    if battery:
        # A container with the cells: doors along the long side, a stripe of light.
        def cells(l, ax):
            cc = np.tile(c('dfe3e4'), (len(l), 1))
            if ax == 'z': return cc
            u = l[:, 1] if ax == 'x' else l[:, 0]
            cc[(u / 1.35 % 1 < .14) & (l[:, 2] < 2.9)] = c('8d969b'); cc[(l[:, 2] > 3.05) & (l[:, 2] < 3.6)] = c('2f9e6b') if state != 2 else c('5c6660'); return cc
        sc.box(8.9, 11.3, 0, 15, 14.6, 4, cells, c('c3c9cb'))
        for x in (10.2, 12.9): sc.box(x, 12.2, 4, x + 1.2, 13.7, 4.7, c('9aa2a6'), c('6f777b'))
    else:
        for x in (10, 12.6): sc.box(x, 12, 0, x + 1.6, 13.6, 2.1, c('b9c0c4'), c('d5dadd'))
    fence(sc, 'XY')
    # A lamp on each front post, the arc between the wires.
    for x in (3, 13): sc.box(x - .5, 9.2, 8.2, x + .5, 10.2, 9.3, lamp, lamp, light=False)
    if state == 1:
        arc = [(4.2, 10.2, 7.2), (5.6, 10.2, 9.8), (6.8, 10.2, 7.6), (8.2, 10.2, 10.6), (9.6, 10.2, 7.8), (11, 10.2, 9.4), (12, 10.2, 7)]
        for a, b in zip(arc, arc[1:]):
            sc.poly([(a[0], a[1], a[2] - .3), (b[0], b[1], b[2] - .3), (b[0], b[1], b[2] + .3), (a[0], a[1], a[2] + .3)], c('c8f0ff'), nrm=(0, 1, 0), light=False)
    ims = sc.images()
    if state == 2:
        # Dark, but for the red lamps.
        for z, (im, m) in ims.items():
            C = im[..., :3].astype(float); red = (C[..., 0] > 200) & (C[..., 1] < 110)
            C[~red] = C[~red] * .58 * np.array([.94, .97, 1.1]); im[..., :3] = np.clip(C, 0, 255)
    return ims


def hydro_dam(lower, frame):
    """A dam on a sloped river tile; the water falls towards the lower side (order of DiagDirection)."""
    sc = tile_scene(64)
    P = {0: lambda s, t, z: (16 - s, t, z), 1: lambda s, t, z: (t, s, z), 2: lambda s, t, z: (s, t, z), 3: lambda s, t, z: (t, 16 - s, z)}[lower]
    H = 8 / ZK; top = H + 1.5                                  # The water behind the dam; its crest.
    def quad(s0, t0, z0, s1, t1, z1, paint):                    # A strip from (s0, z0) to (s1, z1), t across the river.
        sc.poly([P(s0, t0, z0), P(s1, t0, z1), P(s1, t1, z1), P(s0, t1, z0)], paint, loc=[(s0, t0, 0), (s1, t0, 0), (s1, t1, 0), (s0, t1, 0)], light=False, two=True)
    def bx(s0, t0, z0, s1, t1, z1, paint, roof=None):
        a, b = P(s0, t0, z0), P(s1, t1, z1); sc.box(min(a[0], b[0]), min(a[1], b[1]), z0, max(a[0], b[0]), max(a[1], b[1]), z1, paint, roof)
    def pool(l):
        cc = np.tile(c('284c78'), (len(l), 1)); cc *= noise(5, l + [frame * .7, 0, 0], .9, .10)[:, None]
        cc[(l[:, 1] * 1.3 + l[:, 0] * .3 + frame * 1.1) % 4.1 < .35] = c('486c98'); return cc
    quad(0, 0, H - .05, 5, 16, H - .05, pool)
    # The wall: grey concrete, steps of the joints, the spillways in the middle.
    wall = c('a9a69c')
    def face(l):
        cc = np.tile(wall, (len(l), 1)) * noise(9, l, 1.1, .10)[:, None]; cc[l[:, 1] % 4 < .22] *= .78; cc[l[:, 0] > 9.6] *= .78; return cc
    quad(6.6, 0, top, 10.4, 16, 0, face)
    bx(4.6, 0, 0, 6.6, 16, top, wall * .9, c('c2beb2'))
    for t in (0, 7.6, 15.2): bx(4.4, t, top, 6.9, t + .8, top + 1.5, c('8d8b84'), c('b4b0a6'))
    def fall(l):
        q = (l[:, 0] * 1.1 - frame * 1.45 + np.sin(l[:, 1] * 2.3) * 1.3) % 4.35
        cc = np.tile(c('9fbce4'), (len(l), 1)); cc[q < 1.7] = c('f2f7fc'); cc[(l[:, 1] * 2.1) % 1.7 < .3] = c('6f92cc'); return cc
    for t in (2.2, 9.4):
        sc.poly([P(6.62, t, top + .02), P(10.5, t, .1), P(10.5, t + 4.4, .1), P(6.62, t + 4.4, top + .02)], fall, loc=[(0, t, 0), (6, t, 0), (6, t + 4.4, 0), (0, t + 4.4, 0)], light=False, two=True, bias=.25)
        def foam(l, t=t):
            r = np.hypot((l[:, 0] - 11.4) / 1.9, (l[:, 1] - t - 2.2) / 2.9) + (noise(21 + frame, l, .7, .9) - 1); cc = np.tile(c('eef4fb'), (len(l), 1)); cc[r > .72] = c('a9c3e8'); cc[r > 1] = np.nan; return cc
        quad(9.6, t - 1, .12, 14, t + 5.4, .12, foam)
    # The power house at the foot of the wall.
    bx(8.4, 6.9, 0, 12.2, 9.1, 4.2, windows('c4a27a', 1.3, 1.6, 3.4, 1, wide=.6, lit=c('f2c84e')), c('6c6f70'))
    return sc.images()


def power_sign(kind):
    """The sign over a substation: a crossed bolt on red (no power) or a bolt on amber (not enough)."""
    im = np.zeros((40, 64, 4), np.uint8); Y, X = np.mgrid[0:40, 0:64]; r = np.hypot(X + .5 - 32, Y + .5 - 10)
    im[r < 9.6] = (*c('16161a'), 255); im[r < 8.5] = (*c(('c82418', 'd98a10')[kind]), 255)
    im[(r < 8.5) & (Y < 6)] = (*c(('e4442e', 'f0aa2c')[kind]), 255)
    bolt = polyshape([(34.2, 3), (27.6, 11), (31.4, 11), (29.4, 17.4), (36.6, 8.6), (32.8, 8.6), (35.8, 3)])(X + .5, Y + .5)
    p = np.pad(bolt, 1); im[(p[:-2, 1:-1] | p[2:, 1:-1] | p[1:-1, :-2] | p[1:-1, 2:]) & (r < 8.5)] = (*c('3a1408'), 255); im[bolt] = (*c('fff2a8'), 255)
    if kind == 0:
        d = np.abs((X + .5 - 32) - (Y + .5 - 10)) / 1.414; im[(d < 2.1) & (r < 8.5)] = (*c('16161a'), 255); im[(d < 1.2) & (r < 8.5)] = (*c('fcfcfc'), 255)
    return {1: (im, None)}


def stack(sc, x, y, r, h, col='c9c5bd', bands=True):
    def p(l):
        cc = np.tile(c(col), (len(l), 1))
        if bands:
            q = (l[:, 2] > h * .72) & (((l[:, 2] - h * .72) / (h * .28) * 5).astype(int) % 2 == 0); cc[q] = c('c8322a')
        return cc
    sc.lathe(x, y, [(r * 1.15, 0), (r, h * .5), (r * .85, h)], p, 24, inner=c('3a3633'))


def gas_plant(part):
    sc = tile_scene(80); slab(sc, '93938f', 4.0)
    if part == 0:
        sc.box(1.5, 1.5, 0, 15.5, 15.5, 9, windows('b9c3cb', 2, 4.6, 8, 1, wide=.7, tall=.8), c('74777a'))
        for x in (3.5, 8, 12.5): sc.box(x - 1.2, 4, 9, x + 1.2, 12, 10, c('a6b0b8'), c('c3ccd2'))
    elif part == 1:
        sc.box(0.5, 1.5, 0, 13, 9, 7, windows('b9c3cb', 2, 3.6, 6.2, 1, wide=.7, tall=.8), c('74777a'))
        stack(sc, 4.5, 12.3, 1.35, 19); stack(sc, 10.5, 12.3, 1.35, 19)
    elif part == 2:
        for x, y in ((4.3, 4.3), (11.7, 4.3), (4.3, 11.7), (11.7, 11.7)):
            def p(l): 
                cc = np.tile(c('e3e6e4'), (len(l), 1)); cc[(l[:, 2] > 3.2) & (l[:, 2] < 3.8)] = c('2f7fc0'); return cc
            sc.lathe(x, y, [(3, 0), (3, 4.6), (2.3, 5.5), (.01, 6)], p, 30)
    else:
        for y, col in ((3, 'd9a52a'), (6, '7e8a92'), (9, 'd9a52a')):
            sc.beam((0, y, 1.6), (13, y, 1.6), .8, c(col))
            for x in (2, 7, 12): sc.beam((x, y, 0), (x, y, 1.5), .35, c('6b7278'))
        sc.box(2, 11, 0, 9, 14.6, 3.6, windows('cdb58c', 1.75, 1.3, 3, 1, wide=.55), c('6c6f70'))
        fence(sc, 'XY')
    return sc.images()


def nuclear_plant(part):
    sc = tile_scene(96); slab(sc, 'a5a6a3', 4.0)
    if part in (0, 1):
        H = 21
        prof = [(6.9 * math.sqrt(.40 + .60 * ((q - .74) / .74) ** 2) * 1.0, q * H) for q in np.linspace(0, 1, 14)]
        def p(l):
            cc = np.tile(c('bab8b0'), (len(l), 1)); cc *= (1 + .05 * np.sign(np.sin(l[:, 0] * 22)))[:, None]
            cc[l[:, 2] > H * .96] = c('b9b7b0'); cc[l[:, 2] < 1.2] *= .6; return cc
        sc.lathe(8, 8, prof, p, 48, inner=c('8e8c86'))
    elif part == 2:
        def p(l):
            cc = np.tile(c('c6c8c6'), (len(l), 1)); cc[(np.abs(l[:, 2] - 6.4) < .3)] = c('c8322a'); cc[(np.abs(l[:, 0] / .42 % 1 - .5) > .46) & (l[:, 2] < 6)] *= .9; return cc
        sc.lathe(8, 7.5, [(5.6, 0), (5.6, 7)] + [(5.6 * math.cos(q), 7 + 5 * math.sin(q)) for q in np.linspace(.1, math.pi / 2, 9)], p, 44)
    else:
        sc.box(1, 1.5, 0, 14, 9.5, 6.5, windows('c4cbd0', 2.2, 2.6, 5.8, 1, wide=.65, tall=.75), c('74777a'))
        sc.box(4, 4, 6.5, 11, 7, 7.6, c('a9b2b8'), c('c6cdd2'))
        sc.box(2, 11, 0, 8.5, 14.6, 3.6, windows('b98d6a', 1.6, 1.3, 3, 1, wide=.55), c('6c6f70'))
        stack(sc, 12.2, 12.4, .7, 15); fence(sc, 'XY')
    return sc.images()


def solar_plant(part):
    sc = tile_scene(48); grass(sc)
    def p(l):
        cc = np.tile(c('23427e'), (len(l), 1)); g = (l[:, 0] / 1.35 % 1 < .1) | (l[:, 1] % 1 < .1); cc[g] = c('9fb6d6')
        cc[(l[:, 0] * .5 + l[:, 1] * 2) % 9 < 1.6] *= 1.35; return cc
    for x in (1.3, 6.4, 11.5):
        for y in (3, 8, 13): sc.beam((x + .7, y, 0), (x + .7, y, 2.0), .3, c('8b9197')); sc.beam((x + 2.7, y, 0), (x + 2.7, y, .9), .3, c('8b9197'))
        # Panels lean towards the viewer's left (x).
        sc.poly([(x, .9, 2.7), (x, 15.1, 2.7), (x + 3.5, 15.1, .9), (x + 3.5, .9, .9)], p, loc=[(.9, 0, 0), (15.1, 0, 0), (15.1, 3, 0), (.9, 3, 0)], nrm=(0, 0, 1), light=False)
        sc.poly([(x, 15.12, 2.7), (x + 3.5, 15.12, .9), (x + 3.5, 15.12, .65), (x, 15.12, 2.45)], c('c5ccd3'), nrm=(0, 1, 0))
        sc.poly([(x + 3.52, .9, .9), (x + 3.52, 15.1, .9), (x + 3.52, 15.1, .65), (x + 3.52, .9, .65)], c('c5ccd3'), nrm=(1, 0, 0))
    if part == 3: sc.box(13.6, 13.4, 0, 15.6, 15.6, 2.4, c('d9dcdc'), c('b3b8bb'))
    return sc.images()


def wind_turbine(frame):
    sc = tile_scene(112); grass(sc)
    sc.lathe(8, 8, [(1.9, 0), (1.9, .4)], c('a9a9a4'), 24, cap=c('bcbcb6'))
    H = 27; W = c('f0f2f3')
    sc.lathe(8, 8, [(.95, .4), (.75, H * .5), (.5, H)], W, 18)
    f = np.array([1, .35, 0]); f /= np.linalg.norm(f); r = np.array([-f[1], f[0], 0])
    o = np.array([8, 8, H + .3])
    for a, b in ((-1.7, 1.0),):
        sc.beam(o + f * a, o + f * b, 1.25, W)
    hub = o + f * 1.35
    sc.beam(hub - f * .4, hub + f * .4, .95, c('dfe3e5'))
    for i in range(3):
        q = math.radians(frame * 30 + i * 120 + 90)
        d = r * math.cos(q) + np.array([0, 0, 1.0]) * math.sin(q); n = np.cross(d, f)
        L = 11.5
        pts = [hub + f * .3 + n * .35, hub + f * .3 + d * L * .22 + n * .62, hub + f * .3 + d * L, hub + f * .3 + d * L - n * .12, hub + f * .3 + d * L * .2 - n * .42, hub + f * .3 - n * .35]
        def p(l): 
            cc = np.tile(c('f6f8f8'), (len(l), 1)); cc[(l[:, 0] > .86) & (l[:, 0] < .95)] = c('d0342c'); return cc
        t = [0, .22, 1, 1, .2, 0]
        sc.poly(pts, p, loc=[(q_, 0, 0) for q_ in t], nrm=f, two=True)
    return sc.images()


def vent_shaft():
    sc = tile_scene(56); slab(sc, '8d8e90', 3.2)
    def louv(l, ax):
        cc = np.tile(c('a9a69c'), (len(l), 1))
        if ax == 'z': return cc
        u = l[:, 1] if ax == 'x' else l[:, 0]
        q = (np.abs(u - 8) < 3.1) & (l[:, 2] > 1.4) & (l[:, 2] < 5.2); cc[q] = c('24262a'); cc[q & (l[:, 2] % .62 < .3)] = c('6f7276'); return cc
    sc.box(4, 4, 0, 12, 12, 6.2, louv); sc.box(3.4, 3.4, 6.2, 12.6, 12.6, 7, c('bbb8ae'), c('8f8d86'))
    sc.lathe(8, 8, [(2.9, 7), (2.9, 7.7)], c('7c8085'), 28, inner=c('303236'))
    for i in range(4):
        a = math.radians(i * 90 + 20); sc.poly([(8, 8, 7.4), (8 + 2.6 * math.cos(a), 8 + 2.6 * math.sin(a), 7.4), (8 + 2.6 * math.cos(a + .7), 8 + 2.6 * math.sin(a + .7), 7.4)], c('b9bec4'), nrm=(0, 0, 1))
    return sc.images()


def park():
    sc = tile_scene(48); grass(sc)
    path = c('d9c48f')
    for q in ((6.9, 0, 9.1, 16), (0, 6.9, 16, 9.1)):
        sc.poly([(q[0], q[1], .02), (q[2], q[1], .02), (q[2], q[3], .02), (q[0], q[3], .02)], lambda l: path * noise(9, l, .5, .12)[:, None])
    sc.lathe(8, 8, [(3.7, .03), (3.7, .04)], path, 36, cap=path)
    sc.lathe(8, 8, [(2.4, 0), (2.4, .8)], c('c9c6bd'), 36, cap=c('dedbd2')); sc.lathe(8, 8, [(1.95, .8), (1.95, .82)], c('4aa3d8'), 30, cap=c('4aa3d8'))
    sc.lathe(8, 8, [(.45, .8), (.3, 1.8), (.9, 2.1), (.9, 2.25)], c('d3d0c7'), 20, cap=c('7cc4ea'))
    for a in range(10):
        q = a * math.pi / 5
        for t in np.linspace(0, 1, 7): sc.box(*(np.array([8 + 1.5 * t * math.cos(q), 8 + 1.5 * t * math.sin(q), 2.3 + 3 * t - 4.4 * t * t]) - .09), *(np.array([8 + 1.5 * t * math.cos(q), 8 + 1.5 * t * math.sin(q), 2.3 + 3 * t - 4.4 * t * t]) + .09), c('d6f0fb'), light=False)
    for i, (x, y) in enumerate(((2.6, 2.6), (13.2, 2.8), (2.8, 13.2), (4.7, 1.6), (1.6, 4.8), (13.6, 13.4))): tree(sc, x, y, .95 if i < 5 else .75, i, '4d7f33' if i % 2 else '5c8f3a')
    for x, y, h in ((12, 4.6, 'd8423a'), (4.8, 11.6, 'e8c02e'), (12, 11.6, 'd86aa8'), (4.7, 4.7, 'f2f0ea')):
        rng = np.random.RandomState(int(x * 10 + y))
        for _ in range(16):
            a, b = x + rng.uniform(-1.1, 1.1), y + rng.uniform(-1.1, 1.1); sc.box(a - .16, b - .16, 0, a + .16, b + .16, .5, c(h))
    for x, y, w, d in ((10.4, 9.6, 2.2, .7), (10.4, 5.7, 2.2, .7)): sc.box(x, y, .35, x + w, y + d, .6, c('9a6a3c'))
    return sc.images()


def museum():
    """Classical museum: steps, colonnades on the two visible sides, a hall with a dome."""
    sc = tile_scene(72); st, col, dark = c('dccfb2'), c('efe6d0'), c('6d6252')
    slab(sc, 'b9b3a6', 2.0)
    for i in range(3): sc.box(1.2 + i * .5, 1.2 + i * .5, i * .5, 15 - i * .5, 15 - i * .5, (i + 1) * .5, st * .92, st)
    sc.box(3, 3, 1.5, 12.2, 12.2, 7.6, dark, st)
    for i in range(6):
        q = 3.4 + i * 1.9
        for x, y in ((q, 13.1), (13.1, q)): sc.lathe(x, y, [(.62, 1.5), (.46, 2.0), (.42, 6.7), (.66, 7.2)], col, 14, cap=col)
    sc.box(2.4, 2.4, 7.2, 13.9, 13.9, 8.5, col, st); sc.box(2.1, 2.1, 8.5, 14.2, 14.2, 8.9, st, c('b9ab8c'))
    # Pediments over the two fronts.
    for a in (0, 1):
        P = lambda u, v, z: (u, v, z) if a == 0 else (v, u, z)
        sc.poly([P(5, 14.2, 8.9), P(11.4, 14.2, 8.9), P(8.2, 14.2, 11.3)], col, nrm=P(0, 1, 0))
        for u in (5, 11.4): sc.poly([P(u, 14.2, 8.9), P(8.2, 14.2, 11.3), P(8.2, 10.6, 11.3), P(u, 10.6, 8.9)], c('a89a7c'), nrm=(0, 0, 1))
    cu = c('6fa58f')
    sc.lathe(8, 8, [(3.5, 8.9), (3.5, 11.4)], lambda l: np.where((np.abs(np.arctan2(l[:, 1] - 8, l[:, 0] - 8) * 8 / math.pi % 1 - .5) < .2)[:, None], dark, col), 48)
    sc.lathe(8, 8, [(3.8, 11.4)] + [(3.6 * math.cos(q), 11.6 + 3.6 * math.sin(q)) for q in np.linspace(0, 1.45, 9)], cu, 48, cap=cu)
    sc.lathe(8, 8, [(.5, 15.1), (.45, 16.1), (.05, 17.2)], col, 12)
    return sc.images()


def tv_tower():
    """TV tower: concrete cone, glazed restaurant, striped antenna."""
    sc = tile_scene(128); con = c('cfd0cc')
    grass(sc); slab(sc, 'b4b3ad', 2.0, 3, 3, 13, 13, .03)
    sc.lathe(8, 8, [(4.2, .05), (3.9, 2.4)], lambda l: np.where(((l[:, 2] > .7) & (l[:, 2] < 1.9))[:, None], TGLASS2, c('e4e4e0')), 40, cap=c('a9aca9'))
    sc.lathe(8, 8, [(2.5, 2.4), (1.75, 6), (1.3, 12), (1.05, 22)], con, 36)
    def deck(l):
        z = l[:, 2]; cc = np.tile(c('eceeee'), (len(l), 1)); cc[(z > 23.3) & (z < 24.3)] = TGLASS; cc[(z > 25.0) & (z < 26.0)] = TGLASS2; cc[(z > 26.3) & (z < 26.7)] = c('c8302c'); return cc
    sc.lathe(8, 8, [(1.05, 21.6), (2.7, 23.1), (3.0, 24.6), (2.7, 26.8), (1.4, 27.6)], deck, 40, cap=c('b9bcbc'))
    sc.lathe(8, 8, [(.95, 27.6), (.8, 31)], con, 24, cap=con)
    sc.lathe(8, 8, [(.5, 31), (.42, 35), (.25, 38.5), (.08, 44)], lambda l: np.where((((l[:, 2] - 31) / 1.7).astype(int) % 2 == 0)[:, None], c('d2332d'), c('f4f4f2')), 14)
    return sc.images()


def school():
    """Brick school: a gabled hall with a clock turret, a wing, a yard with a flag."""
    sc = tile_scene(64); br, roof = c('a8503a'), c('55585e')
    slab(sc, 'b0aca2', 4.0, 1, 1, 15, 15, .02)
    w = lambda nx, z0, z1, rows=1: windows('a8503a', nx, z0, z1, rows)
    sc.box(2, 2, 0, 14, 7.6, 7, w(2.0, 1.0, 6.4, 2))
    sc.box(2, 7.6, 0, 7.4, 13.4, 5.2, w(1.8, 1.4, 4.2))
    # Gable roofs.
    for x0, x1, y0, y1, z, ax in ((1.6, 14.4, 1.6, 8.0, 7, 0), (1.6, 7.8, 8.0, 13.8, 5.2, 1)):
        if ax == 0:
            m = (y0 + y1) / 2
            sc.poly([(x0, y1, z), (x1, y1, z), (x1, m, z + 3), (x0, m, z + 3)], roof, nrm=(0, 1, .5)); sc.poly([(x0, y0, z), (x1, y0, z), (x1, m, z + 3), (x0, m, z + 3)], roof, nrm=(0, -.3, 1))
            sc.poly([(x1 - .4, y0 + .4, z), (x1 - .4, y1 - .4, z), (x1 - .4, m, z + 2.8)], br, nrm=(1, 0, 0))
        else:
            m = (x0 + x1) / 2
            sc.poly([(x1, y0, z), (x1, y1, z), (m, y1, z + 2.6), (m, y0, z + 2.6)], roof, nrm=(1, 0, .5)); sc.poly([(x0, y0, z), (x0, y1, z), (m, y1, z + 2.6), (m, y0, z + 2.6)], roof, nrm=(-.3, 0, 1))
            sc.poly([(x0 + .4, y1 - .4, z), (x1 - .4, y1 - .4, z), (m, y1 - .4, z + 2.4)], br, nrm=(0, 1, 0))
    sc.box(7.2, 3.9, 9, 9, 5.7, 12.4, c('efe6d0')); sc.lathe(8.1, 4.8, [(1.5, 12.4), (.05, 15.2)], c('3f7f6a'), 4)
    sc.box(9.8, 7.6, 0, 11.8, 8.4, 3.2, c('efe6d0'), c('d8ccb0')); sc.box(10.2, 8.4, 0, 11.4, 8.5, 2.6, c('5a3a24'))
    sc.beam((12.8, 12.6, 0), (12.8, 12.6, 8.5), .3, c('e4e6e8')); sc.box(12.8, 10.4, 6.5, 12.9, 12.5, 8.3, c('d2332d'))
    tree(sc, 9.6, 13.4, .7, 2, '4d7f33')
    return sc.images()


def hospital():
    """White hospital: a tall ward block and a lower one with the ambulance entrance, red crosses."""
    sc = tile_scene(80); wh, red = c('d0d4d5'), c('c02824')
    slab(sc, 'a9adb0', 4.0)
    sc.box(1.6, 1.6, 0, 9.4, 14.2, 15.5, windows('d0d4d5', 2.1, 1.4, 14.2, 5), c('7c7f80'))
    sc.box(9.4, 1.6, 0, 14.4, 14.2, 6.2, windows('d0d4d5', 2.1, 1.4, 5.4, 2), c('7c7f80'))
    sc.box(1.6, 1.6, 15.5, 9.4, 2.0, 16.2, wh); sc.box(1.6, 1.6, 15.5, 2.0, 14.2, 16.2, wh)
    sc.box(3.4, 4, 15.5, 6.8, 7.2, 17.6, c('d5dadd'), c('aeb5ba'))
    # Cross on the roof edge, on both visible fronts.
    for sx in (0, 1):
        for a, b, z0, z1 in ((-.75, .75, 15.6, 20.1), (-2.25, 2.25, 17.1, 18.6)):
            if sx: sc.box(9.0, 8 + a, z0, 9.5, 8 + b, z1, red)
    sc.box(10.6, 14.2, 2.9, 13.6, 15.6, 3.4, red); sc.box(11, 14.2, 0, 13.2, 14.3, 2.7, c('38506a'))
    return sc.images()


METRO_POST = """
kkkkkkk
krrrrrk
kwrrrwk
kwwrwwk
kwrwrwk
kwrrrwk
krrrrrk
kkkkkkk
...l...
...l...
...l...
...l...
...l...
...k..."""


def metro_post(im, x, y):
    """Post with a red M, its foot on pixel (x, y): a storey and a half high."""
    rows = METRO_POST.strip().split('\n'); col = dict(k='28282c', r='d81818', w='f4f4f4', l='b0b4b8')
    for j, row in enumerate(rows):
        for i, ch in enumerate(row):
            if ch in col: im[y - len(rows) + 1 + j, x - 3 + i] = (*c(col[ch]).astype(int), 255)


def metro_pavilion(big):
    """Metro entrance to the scale of the town: a storey is 6 pixels, a walker 7. Paved square, low pavilion with a row of doors."""
    sc = tile_scene(48); slab(sc, 'a2a09a', 2.0)
    x0, y0, x1, y1, h = (2.5, 2, 13, 11.5, 5.6) if big else (3.5, 3.5, 10, 9.5, 3.8)
    stone, glass, dark = c('d8d5cc'), c('6a78a0'), c('2c2e3a')
    def wall(l, ax):
        cc = np.tile(stone, (len(l), 1))
        if ax == 'z': return cc
        u = (l[:, 1] - y0) if ax == 'x' else (l[:, 0] - x0); z = l[:, 2]
        width = (y1 - y0) if ax == 'x' else (x1 - x0); step = width / max(1, round(width / 2.2))
        opening = (np.abs(u % step - step / 2) < step * .34) & (z < 3.1)
        cc[opening] = dark if ax == 'x' else glass
        if ax == 'x': cc[opening & (z > 2.5)] = c('e8c860')                          # Light over the doors.
        if big: cc[(z > 3.7) & (z < h - .5) & (np.abs(u % step - step / 2) < step * .42)] = glass
        return cc
    sc.box(x0, y0, 0, x1, y1, h, wall, c('8c8e90'))
    sc.box(x0 - .5, y0 - .5, h, x1 + 1.2, y1 + .5, h + .6, c('c03028'), c('9a9c9e'))   # Roof with a canopy over the doors.
    if big:
        n, r = 10, (y1 - y0) / 2 - 1; cy = (y0 + y1) / 2
        arc = [(cy - r * math.cos(math.pi * k / n), h + .6 + 2.4 * math.sin(math.pi * k / n)) for k in range(n + 1)]
        for k, ((a, za), (b, zb)) in enumerate(zip(arc, arc[1:])):                       # Glass vault, a storey high.
            sc.poly([(x0 + 1, a, za), (x1 - 1, a, za), (x1 - 1, b, zb), (x0 + 1, b, zb)], lambda l: np.where((l[:, 0] % 2.2 < .35)[:, None], c('d4d8dc'), c('7c90bc')), two=True)
            sc.poly([(x1 - 1, cy, h + .6), (x1 - 1, a, za), (x1 - 1, b, zb)], c('5c6c98'), nrm=(1, 0, 0), two=True)
    else:
        sc.box(4.6, 5, h + .6, 6.4, 6.8, h + 1.2, c('a8aaac'), c('c0c2c4'))
        tree(sc, 5, 13, .8, 3); tree(sc, 13.4, 2.6, .8, 5)
        sc.box(8.5, 12.4, 0, 10.6, 13, .6, c('7a5230'), c('9a6a40'))                      # Bench.
    im = sc.images()[1][0].copy()
    metro_post(im, 47 if big else 44, 35 if big else 36)
    return {1: (im, None)}


def metro_pavilion_glass(mega):
    """Pavilion of a station with escalators: a glass canopy over the moving stairs; of a megahub: a tall glass hall with a dome."""
    sc = tile_scene(48); slab(sc, 'b4b4b0' if mega else 'a2a09a', 2.0)
    if mega:
        def wall(l, ax):
            cc = np.tile(c('3c5478'), (len(l), 1))
            if ax == 'z': return np.tile(c('8c98a4'), (len(l), 1))
            u, z = (l[:, 1] if ax == 'x' else l[:, 0]), l[:, 2]
            cc[(z % 2.4) > 1.9] = c('6484a4'); cc[(u % 2.2) < .45] = c('8c98a4')
            cc[(z < 2.6) & (np.abs(u - 7.2) < 2.6)] = c('c8a868') if ax == 'x' else c('24262e')
            return cc
        sc.box(2.5, 2.5, 0, 12.2, 12.2, 7.2, wall, c('8c98a4'))
        sc.box(2, 2, 7.2, 12.9, 12.9, 7.8, c('a8b0b8'), c('8c949c'))
        prof = [(4.3 * math.cos(t), 7.8 + 2.8 * math.sin(t)) for t in np.linspace(0, math.pi / 2, 7)]
        sc.lathe(7.4, 7.4, prof, lambda l: np.where(((l[:, 0] % (math.pi / 4)) < .16)[:, None], c('a0acb8'), c('506c90')))
        for x, y in ((14.2, 3), (3, 14.2)): tree(sc, x, y, .8, 5)
        im = sc.images()[1][0].copy(); metro_post(im, 47, 37)
        return {1: (im, None)}
    x0, y0, x1, y1 = 2.6, 4, 13, 10.4; hh = lambda x: 5.8 - (x - x0) * .16
    sc.poly([(x0, y0, .02), (x1, y0, .02), (x1, y1, .02), (x0, y1, .02)], lambda l: np.where(((l[:, 0] % 1.0) < .5)[:, None], c('6c737b'), c('a4aab0')), nrm=(0, 0, 1))
    glass = lambda l: np.where(((l[:, 0] % 2.6 < .5) | (l[:, 2] > hh(l[:, 0]) - .5) | (l[:, 2] < .7))[:, None], c('34507c'), c('6c84a0'))
    sc.box(x0, y0, 0, x0 + 2.6, y1, 5.2, c('9ca4a8'), c('8c9498'))                            # Lift house at the back.
    sc.poly([(x0, y1, 0), (x1, y1, 0), (x1, y1, hh(x1)), (x0, y1, hh(x0))], glass, nrm=(0, 1, 0))
    sc.poly([(x0, y0, 0), (x1, y0, 0), (x1, y0, hh(x1)), (x0, y0, hh(x0))], glass, nrm=(0, 1, 0), bias=-.5)
    sc.poly([(x0, y0 - .4, hh(x0)), (x1 + .8, y0 - .4, hh(x1 + .8)), (x1 + .8, y1 + .4, hh(x1 + .8)), (x0, y1 + .4, hh(x0))],
            lambda l: np.where(((l[:, 0] % 2.6 < .5) | (np.abs(l[:, 1] - 7.2) > 3.1))[:, None], c('34507c'), c('7c94ac')), nrm=(.2, 0, 1))
    for y in (y0, (y0 + y1) / 2, y1): sc.beam((x1, y, 0), (x1, y, hh(x1)), .5, c('34507c'))
    tree(sc, 5, 13.4, .8, 3); tree(sc, 14, 2.4, .8, 5)
    im = sc.images()[1][0].copy(); metro_post(im, 45, 37)
    return {1: (im, None)}


def entrance_sidewalk():
    """Post with a lit letter M, 10 x 28 pixels, drawn by hand."""
    rows = """
kkkkkkkkkk
krrrrrrrrk
krwrrrrwrk
krwwrrwwrk
krwwwwwwrk
krwrwwrwrk
krwrrrrwrk
krwrrrrwrk
krrrrrrrrk
kkkkkkkkkk
...kllk...
...kllk...
...kllk...
...kllk...
...kllk...
...kllk...
...kllk...
...kllk...
...kllk...
...kllk...
...kllk...
...kllk...
...kllk...
..kllllk..
..kggggk..
..kkkkkk..""".strip().split('\n')
    im = np.zeros((len(rows), 10, 4), np.uint8)
    for y, row in enumerate(rows):
        for x, q in enumerate(row):
            if INK[q]: im[y, x] = (*c(INK[q]), 255)
    return {z: (np.repeat(np.repeat(im, z, 0), z, 1), None) for z in (1, 2, 4)}


def portal(D):
    """Transformer portal: the mouth faces D, the ramp goes down inside."""
    sc = tile_scene(48); f = np.array([*DIRS[D], 0.0]); r = np.array([-f[1], f[0], 0.0]); o = np.array([8, 8, 0.0])
    P = lambda s, y, z: o + f * s + r * y + np.array([0, 0, z])
    grass(sc)
    sc.poly([P(-8, -3.4, .01), P(8, -3.4, .01), P(8, 3.4, .01), P(-8, 3.4, .01)], lambda l: c('8f8a80') * noise(2, l, .5, .25)[:, None], nrm=(0, 0, 1))
    for s in np.arange(-7, 8, 1.6): vb(sc, P, s, s + .6, -2, 2, .02, .1, c('5f4a36'))
    for y in (-1.1, 1.1): vb(sc, P, -8, 8, y - .13, y + .13, .1, .3, c('b9bec4'))
    con = c('b4b1a7')
    for y0, y1 in ((-4.6, -3.2), (3.2, 4.6)): vb(sc, P, -8, 3.4, y0, y1, 0, 5.2, con)
    vb(sc, P, -8, 3.0, -4.6, 4.6, 5.0, 5.8, c('4b7a1c'))
    vb(sc, P, 3.0, 3.8, -5, 5, 4.6, 6.6, c('c6c3b9'))
    vb(sc, P, -7.9, -2.5, -3.2, 3.2, .3, 5, c('131417'))
    # Red M over the mouth.
    m = c('e03028'); z0 = 6.7; s = 3.5
    for a, b in (((-1.1, 0), (-1.1, 2)), ((1.1, 0), (1.1, 2)), ((-1.1, 2), (0, .7)), ((1.1, 2), (0, .7))): sc.beam(P(s, a[0], z0 + a[1]), P(s, b[0], z0 + b[1]), .55, m)
    return sc.images()


def vb(sc, P, s0, s1, y0, y1, z0, z1, col, caps=True):
    sc.n += 1; me = sc.n; ctr = P((s0 + s1) / 2, (y0 + y1) / 2, (z0 + z1) / 2)
    F = [[(s0, y0, z0), (s1, y0, z0), (s1, y0, z1), (s0, y0, z1)], [(s0, y1, z0), (s1, y1, z0), (s1, y1, z1), (s0, y1, z1)], [(s0, y0, z0), (s0, y1, z0), (s0, y1, z1), (s0, y0, z1)], [(s1, y0, z0), (s1, y1, z0), (s1, y1, z1), (s1, y0, z1)], [(s0, y0, z1), (s1, y0, z1), (s1, y1, z1), (s0, y1, z1)]]
    for q in F if caps else F[:2] + F[4:]:
        W = [P(*p) for p in q]; sc.poly(W, col, nrm=np.mean(W, 0) - ctr, ident=me)


# ------------------------------------------------------------------------------------------------- underground stations
class Along:
    """Solids for a tile whose track runs along x, or along y when flipped; paints get (along, across, height)."""
    def __init__(self, sc, flip): self.sc, self.flip = sc, flip
    def sw(self, p): return (p[1], p[0], p[2]) if self.flip else tuple(p)
    def paint(self, p):
        if not callable(p): return p
        def f(l, ax):
            if self.flip: l = l[:, [1, 0, 2]]; ax = {'x': 'y', 'y': 'x'}.get(ax, ax)
            return p(l, ax)
        return f
    def box(self, x0, y0, z0, x1, y1, z1, paint, top=None, light=True):
        a, b = self.sw((x0, y0, z0)), self.sw((x1, y1, z1))
        self.sc.box(*a, *b, self.paint(paint), self.paint(top) if top is not None else None, light=light)
    def quad(self, pts, paint, nrm=(0, 0, 1), light=False):
        q = self.paint(paint)
        self.sc.poly([self.sw(p) for p in pts], (lambda l: q(l, 'z')) if callable(q) else q, nrm=self.sw(nrm), two=True, light=light)
    def bar(self, a, b, w, col, light=False): self.sc.beam(self.sw(a), self.sw(b), w, col, light=light)


# The manner of the base set, measured on its stations: grey concrete floor in a few shades, a light edge of one pixel over a
# nearly black side, walls of one dark material in 3-4 shades with a light upper edge, dark openings, the wall along y in the
# shade; the only bright thing is the sign in the company colour.
METRO_LOOK = [
    dict(wall='78705f', low='4a4438', cap='9c9482', floor='8a8a88', edge='d4d4d4', h=4.7),     # Basic: old tiles, concrete.
    dict(wall='55688a', low='2c3a56', cap='a0a8b0', floor='8a8c90', edge='c8a448', h=5.4),     # Escalators: slate blue tiles.
    dict(wall='84402e', low='4c2016', cap='b4a484', floor='86786a', edge='d4d0c4', h=6.2),     # Interchange: dark brick arcade.
    dict(wall='2c3850', low='1c2434', cap='90a4b4', floor='666c76', edge='a8c4d0', h=6.6),     # Megahub: steel and dark glass.
]
PLAT = 1.3                                                              # Height of a platform.


def sign(col, on):
    """Paint of a board in the company colour."""
    return lambda l, ax: (np.tile(c(col), (len(l), 1)), np.full(len(l), on))


def metro_platform(flip, level, part):
    """
    Platform of an underground station. part: 0-2 rear with the wall, 3-5 rear without a wall (another track behind),
    6-8 front; of each three the first two take turns along the platform, the third has the stairs. 9: the wall with the
    mouth of the tunnel at the northern end.
    """
    k = METRO_LOOK[level]; sc = tile_scene(48); sc.town = False; a = Along(sc, flip)
    wall, low, cap, floor, edge, h = c(k['wall']), c(k['low']), c(k['cap']), c(k['floor']), c(k['edge']), k['h']
    side = .60 if flip else 1.0                                                              # Walls that look down-left lie in the shade.
    warm = c('d8b070') if level < 3 else c('b8d0dc')
    board = sign('787878' if flip else 'b0b0b0', True); band = '5c5c5c' if flip else '888888'
    def mottle(l, seed, amp):
        q = l[:, [0, 1, 2]].copy(); q[:, 1] += q[:, 2] * 1.7
        return (noise(seed, q, .55, amp) * noise(seed + 5, q, 2.2, amp * .7))[:, None]
    def shade(col): return lambda l, ax: np.tile(c(col), (len(l), 1)) * {'x': .62, 'y': 1.0, 'z': 1.12}[('y' if ax == 'x' else 'x' if ax == 'y' else 'z') if flip else ax]
    def box(x0, y0, z0, x1, y1, z1, col): a.box(x0, y0, z0, x1, y1, z1, col if callable(col) else shade(col), light=False)
    if part == 9: return metro_portal(sc, box, mottle, flip, level, wall, low, cap, h)
    group, kind = part // 3, part % 3
    back, front, middle = group == 0, group == 2, kind == 2
    y0, y1 = (11, 16) if front else (0, 5)
    def ground(l, ax):
        if ax != 'z': return np.tile(c('1a1a1a') if flip else c('303030'), (len(l), 1)) * mottle(l, 3, .25)
        x, y = l[:, 0], l[:, 1]; cc = np.tile(floor, (len(l), 1)) * mottle(l, 1, .16)
        near = (y - 11) if front else (5 - y)                                                 # Distance from the edge.
        if level == 0: cc[(x % 8) < .4] *= .86                                                # Joints of the concrete.
        if level == 1: cc[((x % 4) < .4) | (np.abs(near - 2.9) < .2)] *= .88
        if level == 2: cc[((np.floor(x / 2) + np.floor(near / 1.25)) % 2) < .5] *= .82          # Slabs laid as a chessboard.
        if level == 3: cc[(x % 5.333) < .4] *= .8; cc[np.abs(near - 3.4) < .25] *= 1.4
        if not front: cc *= (1 + .20 * np.exp(-((x % 8 - 4) / 2.2) ** 2 - ((y - 2) / 1.6) ** 2))[:, None]   # Light of the lamps.
        cc[near < 1.7] *= 1.1
        dots = (near > 1.1) & (near < 1.65) & ((x % 1.0) < .55)                                # Studs for the blind.
        cc[dots] = c('b09a50') if level != 2 else c('b0a890')
        cc[near < .75] = edge
        if front and middle:                                                                  # The stairs down to the passage.
            hole = (x > 5.6) & (x < 15) & (y > 12.9) & (y < 15.3); t = np.clip((x - 5.6) / 9.4, 0, 1)
            step = np.where((x % 1.0) < .5, 1.0, .62) * (.18 + .75 * t); cc[hole] = (c('8c8c8c') * step[:, None])[hole]
        return cc
    a.box(-.2, y0 - (0 if front else .3), 0, 16.3, y1, PLAT, ground, light=False)              # A little over the tile: no gaps.
    if back:
        def tiles(l, ax):
            if ax == 'z': return np.tile(cap * (.8 if flip else .95), (len(l), 1))
            u, z = l[:, 0], l[:, 2]; cc = np.tile(wall, (len(l), 1)) * mottle(l, 7, .16)
            if level == 0: cc[(u % 1.3 < .2) | ((z - PLAT) % .9 < .16)] *= .88                   # Old small tiles.
            if level == 1: cc[(u % 2) < .3] *= .84
            if level == 2:                                                                    # Arcade: dark niches, a dim lamp in each.
                v = np.abs(u % 5.333 - 2.667); r = np.sqrt(np.maximum(0, 1.8 ** 2 - v ** 2)) * .75
                ring = (v < 2.2) & (z < 3.7 + np.sqrt(np.maximum(0, 2.2 ** 2 - v ** 2)) * .75); arch = (v < 1.8) & (z < 3.6 + r)
                cc[((z - PLAT) % .8 < .16)] *= .86
                cc[ring] *= 1.25; cc[arch] = c('2a1812'); cc[arch & (v < .55) & (np.abs(z - 3.9) < .45)] = c('c89850') / side
            if level == 3:                                                                    # Dark panes between steel ribs.
                v = u % 4; pane = (v > .6) & (z > 2.3) & (z < h - 1.5)
                cc[pane] = c('3c5070') * mottle(l[pane], 9, .2); cc[pane & (np.abs(v - 1.6 - (z - 2.3) * .3) < .35)] = c('6480a0')
                cc[v <= .6] = c('8090a0')
            if level != 2: cc[z < PLAT + .8] = low
            else: cc[(z < PLAT + .6) & (np.abs(u % 5.333 - 2.667) >= 1.8)] = low
            glow = np.exp(-((u % 8 - 4) / 1.7) ** 2 - ((z - (h - .9)) / 1.3) ** 2)                # Lamps under the cornice.
            if level != 2: cc *= (1 + .55 * glow)[:, None]
            cc[z > h - .45] = cap
            return cc * side
        a.box(0, 0, 0, 16, .7, h, tiles, light=False)
        if level != 2: box(0, .7, h - 1.35, 16, .8, h - 1.0, sign(band, True))                 # The line in the company colour.
        for x in (4, 12):
            if level != 2: a.box(x - .8, .7, h - .8, x + .8, 1.2, h - .5, lambda l, ax: np.tile(warm, (len(l), 1)) * side ** .5, light=False)
        if level == 0:                                                                        # Piers and a cable along the wall.
            for x in (0, 8): box(x, .7, PLAT, x + .8, 1.1, h - .45, '6c6454')
            box(0, .8, PLAT + 1.0, 16, .95, PLAT + 1.2, '2c2824')
        if not middle:
            for x, cols in (((2.2, ('6c5a3c', '3c4c44')), (10.2, ('4c5464', '7c4434'))) if kind == 0 else ()):
                if level == 2: continue
                box(x, .8, PLAT + .9, x + 3.2, .95, h - 1.6, '2c2c2c')                         # Posters in dark frames.
                box(x + .3, .95, PLAT + 1.2, x + 2.9, 1.0, h - 1.9, cols[0]); box(x + .3, 1.0, PLAT + 1.2, x + 2.9, 1.05, PLAT + 1.9, cols[1])
            if kind == 1:
                box(4, .8, PLAT + 1.5, 12, 1.1, PLAT + 2.5, board)                            # Name of the station over a bench.
    # Columns and beams; none where the stairs are.
    if not front and not middle:
        if level == 0:
            for x in (4, 12):
                if back: continue
                box(x - .4, 2.2, PLAT, x + .4, 2.9, 4.2, '5c4630'); box(x - 1.1, 2.3, 3.6, x + 1.1, 2.8, 4.2, '5c4630')
            if not back: box(0, 2.0, 4.2, 16, 3.0, 4.6, '6c665c')
        else:
            for x in (4, 12):
                w, col = {1: (.45, '8c949c'), 2: (.7, 'a09478'), 3: (.4, '788898')}[level]; y = 2.3
                box(x - w, y - w, PLAT, x + w, y + w, h - .5, col); box(x - w - .3, y - w - .3, PLAT, x + w + .3, y + w + .3, PLAT + .5, '4c5058' if level != 2 else '5c4c3c')
                box(x - w - .3, y - w - .3, h - .9, x + w + .3, y + w + .3, h - .4, '9ca4ac' if level != 2 else 'b4a484')
                if level == 3: box(x - 1.8, y - .5, h - .6, x + 1.8, y + .8, h - .1, '90a4b4')
                if level == 2: a.box(x - .25, y + w, 4.2, x + .25, y + w + .3, 4.9, lambda l, ax: np.tile(warm, (len(l), 1)) * side ** .5, light=False)
        if not back and kind == 1: box(5, 2.2, h - 1.6 if level else 2.9, 11, 2.5, h - .7 if level else 3.8, board)     # Board that hangs between the columns.
        if kind == 1:                                                                         # A bench with a back rest.
            box(6, 1.5, PLAT + .4, 10, 2.2, PLAT + .6, '6c4c2c' if level in (0, 2) else '50607c'); box(6, 1.3, PLAT + .6, 10, 1.5, PLAT + 1.2, '5c4026' if level in (0, 2) else '46546c')
            for x in (6.3, 9.4): box(x, 1.6, PLAT, x + .3, 2.1, PLAT + .4, '2c2c2c')
        elif level >= 1:                                                                      # Machines for tickets and drinks.
            for x, col in ((7.0, '7c3428'), (8.7, '3c5448')) if level != 2 else ((7.4, '5c4026'),):
                box(x, 1.0, PLAT, x + 1.4, 2.0, PLAT + 2.0, col); box(x + .25, 2.0, PLAT + 1.0, x + 1.15, 2.05, PLAT + 1.7, 'a8b0a8')
    if not front and middle:
        escalator(a, level, h, shade)
    if front:
        if kind == 0:                                                                         # A bench seen from behind and a bin.
            box(5, 14.0, PLAT + .4, 10, 14.7, PLAT + .6, '6c4c2c' if level in (0, 2) else '50607c'); box(5, 14.7, PLAT + .5, 10, 14.9, PLAT + 1.2, '5c4026' if level in (0, 2) else '46546c')
            box(12, 14.2, PLAT, 12.8, 15.0, PLAT + .9, '3c443c')
        if kind == 1:
            for x in (5, 11): box(x - .2, 14.8, PLAT, x + .2, 15.1, PLAT + 1.4, 'a8a8a8')       # Board on two posts, as in the base set.
            box(4.4, 14.7, PLAT + 1.3, 11.6, 15.1, PLAT + 2.1, board)
            for x in ((2, 14) if level >= 2 else ()):                                          # Plants.
                box(x - .7, 14.0, PLAT, x + .7, 15.1, PLAT + .6, '6c5c48' if level == 2 else '707880'); box(x - .5, 14.2, PLAT + .6, x + .5, 14.9, PLAT + 1.3, '44602c')
        if kind == 2:                                                                         # Railing around the stairs down.
            for x in (5.3, 8.5, 11.7, 14.9): box(x - .12, 15.3, PLAT, x + .12, 15.55, PLAT + 1.0, 'a8a8a8')
            a.bar((5.3, 15.4, PLAT + 1.05), (15, 15.4, PLAT + 1.05), .28, c('c0c0c0')); a.bar((5.3, 12.9, PLAT + 1.05), (5.3, 15.4, PLAT + 1.05), .28, c('c0c0c0') * .8)
            box(5.1, 12.8, PLAT, 5.5, 13.1, PLAT + 1.0, 'a8a8a8')
        if level == 3 and not middle:                                                         # Doors of glass along the edge.
            for x in range(0, 16, 4): box(x, 11.8, PLAT, x + .4, 12.1, PLAT + 1.3, '788898')
            a.bar((0, 11.95, PLAT + 1.4), (16, 11.95, PLAT + 1.4), .3, c('90a4b4'))
    return sc.images(outline=False)


def metro_portal(sc, box, mottle, flip, level, wall, low, cap, h):
    """The wall across the end of a station with the dark mouth of the tunnel; the track runs through it."""
    lit = 1.0 if flip else .60; top = h if level else 5.0; r = 2.9
    def face(l, ax):
        if ax == 'z': return np.tile(cap * .9, (len(l), 1))
        y, z = l[:, 1], l[:, 2]; cc = np.tile(wall * .9, (len(l), 1)) * mottle(l, 11, .16)
        if level in (0, 2): cc[(z % .9) < .18] *= .84
        v = np.abs(y - 8); arch = lambda q: (v < q) & (z < 2.2 + np.sqrt(np.maximum(0, q ** 2 - v ** 2)) * .8)
        cc[arch(r + .7)] = cap * .85; hole = arch(r); cc[hole] = c('0c0c0c') / lit
        cc[hole & (z < .5)] = c('241c14') / lit
        cc[(np.abs(v - r - 1.4) < .3) & (np.abs(z - 3.3) < .35)] = c('b03828') / lit             # Signal lamps beside it.
        cc[z > top - .4] = cap
        return cc * lit
    box(-.1, 0, 0, .35, 16, top, face)
    return sc.images(outline=False)


def escalator(a, level, h, shade):
    """Stairs that rise along the wall to a lit passage; moving ones from the second level, two flights from the third."""
    top = h - (1.6 if level == 0 else 1.9); xb, xt = 14.2, 4.6
    lanes = [(1.2, 3.3)] if level < 2 else [(.9, 2.2), (2.5, 3.6)]
    body = {0: '6c6454', 1: '5c646c', 2: '5c4630', 3: '3c4c64'}[level]; lit = .62 if a.flip else 1.0
    ya, yb = lanes[0][0] - .25, lanes[-1][1] + .25
    a.box(1.2, ya, PLAT, xt, yb, top, shade(body), light=False)                               # Landing with the way out.
    a.quad([(xb, yb, PLAT), (xt, yb, PLAT), (xt, yb, top)], c(body) * lit, nrm=(0, 1, 0))
    a.quad([(xb, yb + .02, PLAT), (xt, yb + .02, top - .5), (xt, yb + .02, top)], c(body) * lit * 1.35, nrm=(0, 1, 0))
    light, dark = ('a09c90', '605c50') if level == 0 else ('8c9094', '4c5054')
    for y0, y1 in lanes:
        a.quad([(xb, y0, PLAT + .05), (xb, y1, PLAT + .05), (xt, y1, top), (xt, y0, top)],
               lambda l, ax: np.where(((l[:, 0] % (1.4 if level == 0 else 1.0)) < .5)[:, None], c(dark), c(light)))
    for y in [ya] + ([(ya + yb) / 2] if len(lanes) == 2 else []) + [yb]:
        a.bar((xb, y, PLAT + .7), (xt, y, top + .7), .3, c('24262a') if level else c('8c8878'))
    a.box(1.4, .7, top, xt - .4, .9, h - .4, lambda l, ax: np.tile(c('d0a860'), (len(l), 1)), light=False)
    a.box(1.2, yb - .15, top, 1.5, yb + .1, top + .8, shade('a8a8a8'), light=False)
    a.bar((1.3, yb, top + .8), (xt, yb, top + .8), .25, c('a8a8a8') * lit)
    if level: a.box(xb, ya, PLAT, xb + .4, yb, PLAT + .5, shade('a8a8a8'), light=False)


# ------------------------------------------------------------------------------------------------- elevated beam
UZ = 1 / ZK                                                             # one game height pixel in true units
BEAMS = ['x', 'y', 'n', 's', 'w', 'e', 'ne', 'se', 'sw', 'nw']


def beam(kind):
    """Concrete monorail beam pieces; the rail lies at height 0 of the deck, the beam hangs below."""
    sc = Scene(-32, -24, 32, 40)
    ends = {'x': ((0, 8), (16, 8)), 'y': ((8, 0), (8, 16)), 'n': ((0, 8), (8, 0)), 's': ((16, 8), (8, 16)), 'w': ((16, 8), (8, 0)), 'e': ((0, 8), (8, 16)),
            'ne': ((16, 8), (0, 8)), 'se': ((8, 0), (8, 16)), 'sw': ((0, 8), (16, 8)), 'nw': ((8, 16), (8, 0))}[kind]
    rise = 8 * UZ if kind in ('ne', 'se', 'sw', 'nw') else 0
    p, q = np.array([*ends[0], 0.0]), np.array([*ends[1], rise])
    d = q - p; f = d.copy(); f[2] = 0; f /= np.linalg.norm(f); r = np.array([-f[1], f[0], 0]); L = 1.0
    P = lambda t, y, z: p + d * t + r * y + np.array([0, 0, z])
    flat = rise == 0    # A ramp has no end faces: they would lie over the lower neighbour, which is drawn first.
    # A deep box girder: light slab, body in the shade of the slab, dark lower edge, the guide rail on top.
    joint = lambda col: lambda l: np.where(((np.abs(((l[:, 0] + l[:, 1]) % 8) - 8 * 0) < .22) & (kind in 'xy'))[:, None], np.asarray(col, float) * .74, np.asarray(col, float))
    vb(sc, P, 0, 1, -1.05, 1.05, -7 * UZ, -1.6 * UZ, joint(c('aaa598')), flat); vb(sc, P, 0, 1, -1.1, 1.1, -7.1 * UZ, -5.7 * UZ, c('77736a'), flat)
    vb(sc, P, 0, 1, -1.5, 1.5, -1.8 * UZ, 0, joint(c('cbc6b8')), flat)
    vb(sc, P, 0, 1, -.42, .42, 0, .9 * UZ, c('585c62'), flat); vb(sc, P, 0, 1, -.14, .14, .9 * UZ, 1.0 * UZ, c('b9bec4'), flat)
    return sc.images(outline=False)


def pillar():
    """One storey (8 game pixels) of the square pillar, its wide head and its foot."""
    out = []; con = c('b4afa2')
    for part in range(3):
        sc = Scene(-32, -24, 32, 40)
        def slab(r, z0, z1, col): sc.box(8 - r, 8 - r, z0 * UZ, 8 + r, 8 + r, z1 * UZ, col)
        if part == 0: slab(1.05, 0, 8.1, con)
        elif part == 1:
            for i, r in enumerate((1.25, 1.6, 1.95)): slab(r, -11.5 + i * 1.5, -10 + i * 1.5, con * (1.04 + i * .03))
        else: slab(1.4, 0, 1.6, con * .86)
        out.append(sc.images(outline=False))
    return out


# ------------------------------------------------------------------------------------------------- power lines
WIRE_RISES = range(-10, 11)                                             # Rise of a wire over half a tile, in game height pixels.


def line_pylon(kind):
    """A steel lattice pylon in the middle of the tile, 28 game pixels high; kind: 0 line along x, 1 along y, 2 both."""
    sc = Scene(-32, -24, 32, 40); st = c('8d969e'); dk = c('6b747c'); H = 28 * UZ
    foot, k = 2.3, .13
    leg = [(-foot, -foot), (foot, -foot), (foot, foot), (-foot, foot)]
    at = lambda q, z: (8 + q[0] * (1 - z / H * (1 - k)), 8 + q[1] * (1 - z / H * (1 - k)), z)
    for q in leg: sc.beam(at(q, 0), at(q, H), .52, st)
    lv = [H * v for v in (0, .2, .38, .54, .68, .8)]
    for z0, z1 in zip(lv, lv[1:]):
        for a, b in zip(leg, leg[1:] + leg[:1]):
            sc.beam(at(a, z0), at(b, z1), .3, dk); sc.beam(at(b, z0), at(a, z1), .3, dk)
    arms = ([(0, 1)] if kind in (0, 2) else []) + ([(1, 0)] if kind in (1, 2) else [])
    for dx, dy in arms:
        z = 22 * UZ
        for s_ in (-1, 1):
            tip = (8 + dx * WIRE_OUT * s_, 8 + dy * WIRE_OUT * s_, z)
            sc.beam((8, 8, z), tip, .5, st); sc.beam((8, 8, z + 3 * UZ), tip, .36, st)
            sc.beam(tip, (tip[0], tip[1], 20 * UZ), .5, c('9a4a2c'))
    return sc.images(outline=False)


WIRE_OUT = 3.4                                                          # The conductors hang this far from the middle of the line.


def wire(i):
    """Half a tile of the wires from (0, 8) along x or (8, 0) along y, rising by a number of game pixels; height 0 is where they hang."""
    axis, rise = divmod(i, len(WIRE_RISES)); rise = WIRE_RISES[rise] * UZ
    sc = Scene(-32, -24, 32, 40); col = c('34383c')
    for off in (-WIRE_OUT, WIRE_OUT):
        a, b = (0, 8 + off, 0), (8, 8 + off, rise)
        if axis: a, b = (a[1], a[0], a[2]), (b[1], b[0], b[2])
        sc.beam(a, b, .5, col, light=False)
    return sc.images(outline=False, edges=False)


# ------------------------------------------------------------------------------------------------- marks of the underground view
def station_edge(i):
    """Red line inside one edge of the tile (NE, SE, SW, NW): the outline of a station of the surface."""
    sc = Scene(-32, -16, 32, 32); a, b = .7, 2.1    # Clear of the rim that the neighbour tiles are drawn over.
    x0, y0, x1, y1 = [(a, 0, b, 16), (0, 16 - b, 16, 16 - a), (16 - b, 0, 16 - a, 16), (0, a, 16, b)][i]
    sc.poly([(x0, y0, 0), (x1, y0, 0), (x1, y1, 0), (x0, y1, 0)], c('e0281c'), nrm=(0, 0, 1), light=False)
    return sc.images(outline=False, edges=False, ground=True)


def blocked_tile():
    """Blue tile: the metro cannot pass here."""
    def p(l):
        x, y = l[:, 0], l[:, 1]; cc = np.broadcast_to(c('2c5fc4'), (len(l), 3)) * noise(41, l, .6, .10)[:, None]
        cc[((x + y) % 4) < 1.3] *= 1.22
        cc[(np.minimum(x, y) < .5) | (np.maximum(x, y) > 15.5)] = c('1c3f8c')
        return cc
    return sloped(0, p)


# ------------------------------------------------------------------------------------------------- earth and decorations
SLOPES = list(range(15)) + [29, 23, 27, 30]     # In the order of the game's slope sprites; the last ones are steep.


def ground(layer, slope):
    return sloped(slope, ground_paint(layer))


def ground_paint(layer):
    base = [c('6a472d'), c('534e4a'), c('393b48')][layer - 1]
    def p(l):
        cc = base * (noise(layer, l, .5, .34) * noise(layer + 7, l, 2, .16))[:, None]
        rng = np.random.RandomState(layer * 11)
        for _ in range((26, 20, 26)[layer - 1]):
            x, y, r = rng.uniform(.8, 15.2), rng.uniform(.8, 15.2), rng.uniform(.18, .55)
            dx, dy = l[:, 0] - x, l[:, 1] - y
            q = dx * dx + dy * dy < r * r; cc[q] = base * (1.32 if layer != 1 else rng.choice([.72, 1.3])); cc[q & (dx - dy > r * .3)] = base * .74
        if layer == 2:
            for i in range(5):
                k = np.abs((l[:, 0] + .5 * np.sin(l[:, 1] * .9 + i)) - (1.6 + 3.2 * i)) < .09; cc[k] = base * .72
        if layer == 3:
            q = noise(31, l, .25, 2.0) > 1.965; cc[q] = c('9fb0d8')
        return cc
    return p


def sloped(slope, p, outline=True):
    """A ground tile of the slope painted by p(x, y); holes where p gives NaN."""
    sc = Scene(-32, -16, 32, 32)
    z = {b: (8 * UZ if slope & b else 0) for b in (1, 2, 4, 8)}
    if slope & 16: z[{23: 2, 27: 1, 29: 8, 30: 4}[slope]] *= 2    # Steep: the corner opposite to the low one.
    N, W, S, E = (0, 0, z[8]), (16, 0, z[1]), (16, 16, z[2]), (0, 16, z[4])
    # Split along the diagonal that keeps the tile convex like the game's sprites.
    lp = lambda a: (a[0], a[1], 0)
    tri = [(N, W, S), (N, S, E)] if z[8] + z[2] >= z[1] + z[4] else [(N, W, E), (W, S, E)]
    for t in tri: sc.poly(t, p, loc=[lp(a) for a in t], nrm=(0, 0, 1), ident=1)
    ims = sc.images(outline=False, edges=False, ground=True)
    if not outline: return ims
    # One pixel more on every side: neighbours overlap instead of leaving seams.
    im = ims[1][0]; h, w = im.shape[:2]; out = im.copy()
    for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
        q = np.zeros_like(im); q[max(0, dy):h + min(0, dy), max(0, dx):w + min(0, dx)] = im[max(0, -dy):h - max(0, dy), max(0, -dx):w - max(0, dx)]
        e = (out[..., 3] == 0) & (q[..., 3] > 0); out[e] = q[e]
    return {k: (out, None) for k in ims}


def cells(seed, n, l):
    """Distance to the nearest and to the second of n random points, and the number of the nearest; joins across tiles."""
    rng = np.random.RandomState(seed); P = rng.uniform(0, 16, (n, 2))
    P9 = np.concatenate([P + [a * 16, b * 16] for a in (-1, 0, 1) for b in (-1, 0, 1)]); I = np.tile(np.arange(n), 9)
    d = np.hypot(l[:, None, 0] - P9[None, :, 0], l[:, None, 1] - P9[None, :, 1]); o = np.argpartition(d, 1, axis=1)[:, :2]
    a, b = np.take_along_axis(d, o, 1).T; first = a <= b
    k = np.where(first, o[:, 0], o[:, 1]); near = np.minimum(a, b); lo = P9[k]
    return near, np.maximum(a, b), I[k], (l[:, 0] - lo[:, 0]) - (l[:, 1] - lo[:, 1])


ROCKS = ['sand', 'coal', 'water', 'iron', 'copper', 'granite', 'gold', 'diamonds', 'magma']


def rock_paint(kind):
    """Deposits lie over the earth of any layer: holes show it."""
    def p(l):
        k = ROCKS.index(kind); near, far, who, side = cells(k + 40, {'granite': 9, 'magma': 9, 'water': 5}.get(kind, 16), l)
        g = noise(k, l, .5, .3); hole = np.full((len(l), 3), np.nan); pick = lambda *cs: np.array([c(x) for x in cs])[who % len(cs)]
        if kind == 'sand':
            cc = c('94733f') * noise(k, l, .5, .16)[:, None]; q = np.abs((l[:, 0] + .8 * np.sin(l[:, 1] * .785)) % 4 - 2) < .28; cc[q] *= .82
            return cc
        if kind == 'granite':
            cc = pick('67666b', '77757b', '5b5a61', '706b69') * g[:, None]; cc[side < -1.2] *= 1.12; cc[far - near < .4] = c('3c3b41'); return cc
        if kind == 'magma':
            cc = c('2b1a18') * g[:, None]; e = far - near; cc[e < 1.1] = c('5c2014'); cc[e < .7] = c('a83c14'); cc[e < .32] = c('e88c28'); return cc
        if kind == 'water':
            cc = c('1c3a5c') * noise(3, l, 1, .16)[:, None]
            u, v = l[:, 0] + l[:, 1], l[:, 0] - l[:, 1]; w = (u + .7 * np.sin(v * np.pi / 4)) % 4; far = np.sin(v * np.pi / 8 + np.floor(u / 4) % 2 * np.pi)
            cc[(w < 1.0) & (far > -.2)] = c('28507c'); cc[(w < .7) & (far > .45)] = c('5a90bc'); return cc
        size = {'coal': 1.55, 'iron': 1.4, 'copper': 1.35, 'gold': 1.45, 'diamonds': 1.35}[kind] * (.75 + .5 * ((who * 7) % 5) / 4)
        body, light, dark = {'coal': ('26262c', '5c5c68', '0e0e12'), 'iron': ('8e4428', 'c87c50', '54240f'), 'copper': ('2f8468', '6cc4a0', 'a85a28'),
                             'gold': ('5a5248', '857a68', '332d26'), 'diamonds': ('3a4660', '5f7090', '20283a')}[kind]
        cc = c(body) * g[:, None]; cc[side < -.55] = c(light); cc[side > .8] = c(dark)
        if kind == 'gold': cc[noise(77, l, .5, 2.0) > 1.38] = c('f0c028'); cc[noise(78, l, .5, 2.0) > 1.86] = c('fff0a0')
        if kind == 'diamonds': cc[noise(79, l, .6, 2.0) > 1.5] = c('8fe0f4'); cc[noise(80, l, .5, 2.0) > 1.8] = c('f4ffff')
        return np.where((near > size)[:, None], hole, cc)
    return p


def rock(kind, slope):
    return sloped(slope, rock_paint(kind), kind in ('sand', 'granite', 'magma', 'water'))


def tunnel(i):
    """Concrete walls along both sides of the track; i & 1: along y; i & 2: with a lamp, whose light falls on the walls."""
    sc = Scene(-32, -16, 32, 32); y = i & 1; lamp = i & 2
    P = (lambda s_, r_, z: (r_, s_, z)) if y else (lambda s_, r_, z: (s_, r_, z))
    def paint(l):
        s_ = l[:, 1 if y else 0]; cc = c('8a8780') * noise(6, l, .5, .16)[:, None]; cc[(s_ % 4) < .3] *= .7
        if lamp: k = np.clip(1 - np.abs(s_ - 8) / 6, 0, 1)[:, None]; cc = cc * (1 - .75 * k) + np.minimum(cc * [1.7, 1.45, .9], 255) * .75 * k
        return cc
    for a, b in ((.1, 1.7), (14.3, 15.9)):
        q = [P(0, a, 1.1), P(16, a, 1.1), P(16, b, 1.1), P(0, b, 1.1)]; sc.poly(q, paint, nrm=(0, 0, 1))
        q = [P(0, b, 0), P(16, b, 0), P(16, b, 1.1), P(0, b, 1.1)]; sc.poly(q, lambda l: paint(l) * .8, nrm=P(0, 1, 0))
    if lamp:
        q = P(8, .9, 0); sc.beam((q[0], q[1], 1.1), (q[0], q[1], 4.2), .5, c('4a4c50')); sc.lathe(q[0], q[1], [(.5, 4.0), (.9, 4.6), (.5, 5.4)], c('fff2a8'), 12, cap=c('fffbe0'))
    return sc.images(outline=False)


def deco(kind):
    sc = Scene(-32, 0, 32, 32)
    bone = c('e6dcc0'); Z = .05
    def bar(a, b, w=.5, col=bone): sc.beam((*a, Z + w / 2), (*b, Z + w / 2), w, col)
    if kind == 0:        # dinosaur skeleton
        pts = [(3 + i * 1.05, 8 + 1.1 * math.sin(i * .55)) for i in range(10)]
        for a, b in zip(pts, pts[1:]): bar(a, b, .5)
        for i in range(3, 7):
            x, y = pts[i]; bar((x, y), (x + .3, y + 2.1 - .2 * abs(i - 5)), .3); bar((x, y), (x + .3, y - 2.1 + .2 * abs(i - 5)), .3)
        for i in (3, 7):
            x, y = pts[i]; bar((x, y), (x + .8, y + 3.2), .42); bar((x, y), (x + .8, y - 3.2), .42)
        x, y = pts[-1]; sc.lathe(x + .9, y, [(1.15, 0), (1.0, .7), (.4, 1.05)], bone, 16, cap=bone); sc.box(x + .9, y - .45, .1, x + 2.4, y + .45, .6, bone); sc.box(x + .7, y - .7, .9, x + 1.1, y - .3, 1.1, c('2a241c'))
    elif kind == 1:      # ammonite
        for t in np.linspace(0, 5 * math.pi, 70):
            q = .5 + t * .2; w = .22 + t * .045; sc.lathe(8 + q * math.cos(t), 8 + q * math.sin(t), [(w, 0), (w * .8, w * .6)], c('c9a878') * (1 if int(t * 3) % 2 else .78), 9, cap=c('dcc092') * (1 if int(t * 3) % 2 else .8))
    elif kind == 2:      # old pipes
        for y, col in ((6.6, '8a5a3a'), (8.6, '6d757b')):
            sc.beam((1.5, y, .7), (14.5, y, .7), 1.1, c(col))
            for x in (3.5, 8, 12.5): sc.beam((x - .25, y, .7), (x + .25, y, .7), 1.5, c(col) * .75)
    elif kind == 3:      # crystals
        rng = np.random.RandomState(3)
        for _ in range(9):
            x, y, h, r_ = rng.uniform(5.5, 10.5), rng.uniform(5.5, 10.5), rng.uniform(1.2, 3.8), rng.uniform(.35, .7)
            sc.lathe(x, y, [(r_, 0), (r_ * .9, h * .7), (.01, h)], c(rng.choice(['7cc8f0', '9a8cf0', '6fe0d0'])), 6)
    elif kind == 4:      # roots and worms
        rng = np.random.RandomState(8)
        for a in range(6):
            x, y, q = 8, 8, a * math.pi / 3 + .3
            for i in range(6):
                nx, ny = x + 1.0 * math.cos(q), y + 1.0 * math.sin(q); bar((x, y), (nx, ny), .62 - i * .08, c('5b3f26')); x, y = nx, ny; q += rng.uniform(-.6, .6)
        for a in range(8): bar((3 + a * .4, 12.5 + .5 * math.sin(a * 1.2)), (3.4 + a * .4, 12.5 + .5 * math.sin((a + 1) * 1.2)), .4, c('d98a86'))
    elif kind == 6:      # glowing mushrooms
        rng = np.random.RandomState(5)
        for _ in range(11):
            x, y, h = rng.uniform(4.5, 11.5), rng.uniform(4.5, 11.5), rng.uniform(1.0, 2.8); w = .5 + h * .28
            sc.lathe(x, y, [(.26, 0), (.2, h)], c('d8e4d0'), 8); sc.lathe(x, y, [(w, h), (w * .75, h + .45), (.05, h + .8)], c(rng.choice(['3fd8c0', '58b8f0', '9a7cf0'])), 12)
    elif kind == 7:      # chest with coins
        sc.box(5.5, 6, 0, 10.5, 9.6, 2.2, c('7a4a22'), c('5a3416')); sc.box(5.5, 5.6, 2.2, 10.5, 6.6, 3.8, c('8a5628'), c('9c6632'))
        for x in (6.2, 9.2): sc.box(x, 5.98, 0, x + .6, 9.7, 2.3, c('d8b040'))
        rng = np.random.RandomState(2)
        for _ in range(16): x, y = rng.uniform(5.9, 10.1), rng.uniform(6.6, 9.3); sc.box(x, y, 2.2, x + .5, y + .5, 2.6, c('f4cc38'))
        for _ in range(9): x, y = rng.uniform(4, 12.5), rng.uniform(9.8, 12.4); sc.box(x, y, 0, x + .55, y + .55, .22, c('f4cc38'))
    elif kind == 8:      # old mine cart on a piece of track
        for x in np.arange(2, 14.5, 1.8): sc.box(x, 5.6, 0, x + .7, 10.4, .15, c('5f4630'))
        for y in (6.6, 9.4): sc.beam((1.5, y, .35), (14.5, y, .35), .3, c('8c6a50'))
        for x in (6, 10):
            for y in (6.6, 9.6): sc.box(x - .5, y, .3, x + .5, y + .3, 1.2, c('303236'))
        sc.box(4.8, 6, 1.1, 11.2, 10, 3.6, c('7c5644'), c('2a2624'))
        rng = np.random.RandomState(4)
        for _ in range(16): x, y = rng.uniform(5.2, 10.3), rng.uniform(6.3, 9.2); sc.box(x, y, 3.4, x + .8, y + .8, 4.2 + rng.uniform(0, .7), c(rng.choice(['2a2a30', '45454e', '1c1c20'])))
    elif kind == 9:      # ruins: broken columns
        st = c('b8ae98'); sc.box(3, 3, 0, 13, 13, .4, st * .8, st * .85)
        for x, y, h in ((4.5, 4.5, 6), (8, 4.5, 3.2), (11.5, 4.5, 5), (4.5, 8, 2.2), (4.5, 11.5, 4.4)):
            sc.lathe(x, y, [(.95, .4), (.75, .9), (.7, h)], lambda l: np.where((np.sin(l[:, 0] * 10) > .4)[:, None], st * .85, st), 16, cap=st * 1.1)
        sc.beam((7.6, 11, .9), (12, 9.4, .9), 1.3, st)
    else:                # underground lake
        def p(l):
            r_ = np.hypot((l[:, 0] - 8) / 6, (l[:, 1] - 8) / 5.2) + .07 * np.sin(np.arctan2(l[:, 1] - 8, l[:, 0] - 8) * 5)
            cc = np.tile(c('2f6f9e'), (len(l), 1)); cc[r_ > .88] = c('5fa3c4'); cc[(np.abs((l[:, 0] - l[:, 1] * .3) % 2.6 - 1.3) < .12) & (r_ < .7)] = c('7cc0de'); cc[r_ > 1] = np.nan; return cc
        sc.poly([(0, 0, 0), (16, 0, 0), (16, 16, 0), (0, 16, 0)], p, light=False)
    ims = sc.images(outline=False, ground=False)
    return ims


# ------------------------------------------------------------------------------------------------- icons
def icon_from(ims, box=None, badge=None, fill=1.0):
    """20 x 20 icon from a rendered scene: crop, scale down smoothly, dark rim."""
    im = Image.fromarray(ims[4][0], 'RGBA'); bb = box or im.getbbox(); im = im.crop(bb)
    out = {}
    for z in (4, 2, 1):
        n = 20 * z; m = 18 * z; k = min(m * fill / im.width, m * fill / im.height)
        pre = np.array(im, float); pre[..., :3] *= pre[..., 3:] / 255
        q = Image.fromarray(np.uint8(np.clip(pre, 0, 255)), 'RGBA').resize((max(1, round(im.width * k)), max(1, round(im.height * k))), Image.LANCZOS)
        a = np.array(q, float); al = a[..., 3:]; a[..., :3] = np.where(al > 0, a[..., :3] / np.maximum(al, 1) * 255, 0)
        a[..., :3] = np.clip((a[..., :3] - 128) * 1.15 + 134, 0, 255); a[..., 3] = (al[..., 0] > 110) * 255; a[a[..., 3] == 0] = 0
        cv = np.zeros((n, n, 4), np.uint8); y, x = n - a.shape[0] - (n - a.shape[0]) // 2, (n - a.shape[1]) // 2
        cv[y:y + a.shape[0], x:x + a.shape[1]] = np.uint8(a)
        if badge: cv = badge(cv, z)
        out[z] = (cv, None)
    return out


def paint_mask(cv, z, inside, col, rim='1c1c1e'):
    """Draws a shape given by inside(x, y) in 20 x 20 icon coordinates, with a dark rim."""
    n = 20 * z; k = 4; g = (np.arange(n * k) + .5) / (z * k); X, Y = np.meshgrid(g, g)
    m = inside(X, Y).reshape(n, k, n, k).mean((1, 3)) > .5
    p = np.pad(m, 1); grow = p[:-2, 1:-1] | p[2:, 1:-1] | p[1:-1, :-2] | p[1:-1, 2:]
    if z > 1: p = np.pad(grow, 1); grow = grow | p[:-2, 1:-1] | p[2:, 1:-1] | p[1:-1, :-2] | p[1:-1, 2:]
    cv = cv.copy(); cv[grow & ~m] = (*c(rim), 255); cv[m] = (*c(col), 255)
    return cv


def polyshape(pts):
    def f(X, Y):
        r_ = np.zeros(X.shape, bool); j = len(pts) - 1
        for i in range(len(pts)):
            (xi, yi), (xj, yj) = pts[i], pts[j]
            q = ((yi > Y) != (yj > Y)) & (X < (xj - xi) * (Y - yi) / ((yj - yi) or 1e-9) + xi); r_ ^= q; j = i
        return r_
    return f


BOLT = [(12.6, .8), (5.2, 11.2), (9.4, 11.2), (7.0, 19.2), (15.6, 7.8), (11.2, 7.8), (14.6, .8)]
small = lambda pts, k, dx, dy: [(x * k + dx, y * k + dy) for x, y in pts]
MM = [(0, 10), (2.7, 0), (4.6, 0), (6.5, 5.6), (8.4, 0), (10.3, 0), (13, 10), (10, 10), (8.9, 5.2), (6.5, 10.4), (4.1, 5.2), (3, 10)]


def pylon(cross=False):
    sc = Scene(-20, -34, 20, 12); st = c('aeb6bd')
    leg = [(-2.4, -2.4), (2.4, -2.4), (2.4, 2.4), (-2.4, 2.4)]
    for x, y in leg: sc.beam((x, y, 0), (x * .15, y * .15, 12), .5, st)
    for i, z in enumerate((2.6, 5.2, 7.8)):
        k = 1 - z / 12 * .85
        for (a, b), (e, g) in zip(leg, leg[1:] + leg[:1]): sc.beam((a * k, b * k, z), (e * k, g * k, z), .35, st)
    for z, w in ((8.6, 4.6), (10.8, 3.4)):
        sc.beam((-w * .7, w * .7, z), (w * .7, -w * .7, z), .55, st)
        for s in (-1, 1): sc.beam((s * w * .7, -s * w * .7, z), (s * w * .7, -s * w * .7, z - 1.1), .5, c('8a4a2a'))
    return sc.images()


def icons():
    full = lambda pts, col: (lambda cv, z: paint_mask(cv, z, polyshape(pts), col))
    y = 'ffd21e'
    R = {}
    R['electricity/icon_grid'] = icon_from(pylon(), badge=full(small(BOLT, .62, 9.2, 7.2), y))
    R['electricity/icon_line'] = icon_from(pylon())
    X = [(0, 1.6), (1.6, 0), (4.5, 2.9), (7.4, 0), (9, 1.6), (6.1, 4.5), (9, 7.4), (7.4, 9), (4.5, 6.1), (1.6, 9), (0, 7.4), (2.9, 4.5)]
    R['electricity/icon_line_remove'] = icon_from(pylon(), badge=full(small(X, 1, 10, 10), 'e5342b'))
    R['electricity/icon_substation'] = icon_from(substation())
    R['electricity/icon_gas_plant'] = icon_from(gas_plant(1))
    R['electricity/icon_nuclear_plant'] = icon_from(nuclear_plant(0))
    R['electricity/icon_solar_plant'] = icon_from(solar_plant(0))
    R['electricity/icon_wind_turbine'] = icon_from(wind_turbine(1), box=(40, 0, 216, 330))
    R['electricity/icon_vent_shaft'] = icon_from(vent_shaft())
    # Elevated monorail: a white train on a beam with pillars.
    def elev(add=()):
        sc = Scene(-30, -34, 30, 26)
        P = lambda s, yy, z: np.array([s, yy, z], float)
        for x in (-5.5, 5.5): sc.lathe(x, 0, [(1.15, 0), (1.15, 5.2), (1.9, 6)], c('b2b4b1'), 24)
        vb(sc, P, -11, 11, -.9, .9, 6, 7.8, c('cfd0cc'))
        t = dict(TRAINS['vacuum'], body='f6f8fa', stripe=[(1.1, 1.7, 'e2574a')], nosecol='f6f8fa', rstripe=None, doors=2)
        if 'train' in add:
            sub = rail_paint(t, 9, True, False); base = lambda l, k: sub(l - np.array([0, 0, 7.4]), k)
            z = 7.4
            loft(sc, (1, 0), [(-5.5, 1.7, z + .4, z + 3.6, z + 4.1, 1.1), (3.6, 1.7, z + .4, z + 3.6, z + 4.1, 1.1), (5.6, 1.5, z + .4, z + 2.6, z + 2.9, .9), (6.9, 1.2, z + .5, z + 1.5, z + 1.7, .8)], base, 1)
        return sc.images()
    R['transport/icon_elevated'] = icon_from(elev(('train',)))
    # Metro: the red M over a tunnel with a train face.
    def metro(cv, z):
        arch = lambda X, Y: (Y < 19.4) & (Y > 9.6) & (((X - 10) ** 2 + (Y - 12.4) ** 2 * 0 < 64) & (np.abs(X - 10) < 7.6)) | (((X - 10) / 7.6) ** 2 + ((Y - 11.2) / 5.4) ** 2 < 1) & (Y < 12)
        cv = paint_mask(cv, z, lambda X, Y: arch(X, Y), '4a4d55')
        cv = paint_mask(cv, z, lambda X, Y: (np.abs(X - 10) < 4.7) & (Y > 9.4) & (Y < 18.0), '2f6bc0')
        for f, col in ((lambda X, Y: (np.abs(X - 10) < 3.7) & (Y > 10.4) & (Y < 13.4), 'a9dcf2'), (lambda X, Y: (np.abs(np.abs(X - 10) - 2.9) < .8) & (np.abs(Y - 15.5) < .8), 'fff0a0')):
            n = 20 * z; k = 4; g = (np.arange(n * k) + .5) / (z * k); XX, YY = np.meshgrid(g, g); m = f(XX, YY).reshape(n, k, n, k).mean((1, 3)) > .5; cv[m] = (*c(col), 255)
        return paint_mask(cv, z, polyshape(small(MM, .84, 4.55, .4)), 'e5342b')
    R['metro/icon_metro'] = {z: (metro(np.zeros((20 * z, 20 * z, 4), np.uint8), z), None) for z in (4, 2, 1)}
    # Tools of the elevated and metro lists.
    base = elev(); arrow = lambda up: small([(3.5, 0), (7, 4), (4.8, 4), (4.8, 8), (2.2, 8), (2.2, 4), (0, 4)] if up else [(3.5, 8), (7, 4), (4.8, 4), (4.8, 0), (2.2, 0), (2.2, 4), (0, 4)], 1.05, 11.5, 1 if up else 10)
    R['transport/icon_elev_raise'] = icon_from(base, badge=full(arrow(True), y))
    R['transport/icon_elev_lower'] = icon_from(base, badge=full(arrow(False), 'e5342b'))
    def span():
        sc = Scene(-30, -34, 30, 26); P = lambda s, yy, z: np.array([s, yy, z], float)
        sc.poly([(-3.6, -8, 0), (3.6, -8, 0), (3.6, 8, 0), (-3.6, 8, 0)], c('3f86c4'), nrm=(0, 0, 1))
        for x in (-8.5, 8.5): sc.lathe(x, 0, [(1.3, 0), (1.3, 5.2), (2, 6)], c('b2b4b1'), 24)
        vb(sc, P, -11, 11, -.9, .9, 6, 7.8, c('cfd0cc')); return sc.images()
    R['transport/icon_elev_span'] = icon_from(span())
    def rails(kind, layer=1):
        sc = Scene(-34, -10, 34, 34); G = [c('94603a'), c('66615c'), c('4b4e5a')][layer - 1]
        sc.box(0, 0, -2, 16, 16, 0, G * .8, G)
        if kind == 'line': rail(sc, lambda t: np.array([16 * t, 8, 0.0]))
        if kind == 'corner':
            q = lambda R, a: np.array([16 - R * math.cos(a), 16 - R * math.sin(a), 0.0])
            A = np.linspace(0, math.pi / 2, 13)
            for a in A[1:-1:2]: sc.beam(q(5.2, a) + [0, 0, .2], q(10.8, a) + [0, 0, .2], 1.0, c('6b4c30'))
            for R in (6.3, 9.7):
                for a, b in zip(A, A[1:]): sc.beam(q(R, a) + [0, 0, .7], q(R, b) + [0, 0, .7], .9, c('e2e7ec'))
        return sc.images()
    def rail(sc, p, n=7):
        d = p(1) - p(0); f = d / np.linalg.norm(d); r = np.array([-f[1], f[0], 0])
        sc.poly([p(0) - r * 4.6 + [0, 0, .12], p(1) - r * 4.6 + [0, 0, .12], p(1) + r * 4.6 + [0, 0, .12], p(0) + r * 4.6 + [0, 0, .12]], c('39302a'), nrm=(0, 0, 1))
        for t in np.linspace(.07, .93, n): sc.beam(p(t) - r * 3.9 + [0, 0, .3], p(t) + r * 3.9 + [0, 0, .3], 1.15, c('b0743a'))
        for y_ in (-2.3, 2.3): sc.beam(p(0) + r * y_ + [0, 0, 1.0], p(1) + r * y_ + [0, 0, 1.0], .95, c('f2f5f8'))
    R['metro/icon_line'] = icon_from(rails('line'));
    def incline():
        sc = Scene(-34, -22, 34, 34); G = c('94603a')
        for i in range(8): sc.box(i * 2, 0, -2, i * 2 + 2, 16, 6 - i * .85, G * .8, G)
        rail(sc, lambda t: np.array([16 * t, 8, 6.2 - 6.6 * t])); return sc.images()
    R['metro/icon_incline'] = icon_from(incline())
    def platform():
        sc = Scene(-34, -22, 34, 34); G = c('5a5d66'); sc.box(0, 0, -2, 16, 16, 0, G * .8, G); rail(sc, lambda t: np.array([16 * t, 11.5, 0.0]))
        sc.box(0, 1, 0, 16, 7.5, 1.6, c('b9b6ac'), c('d8d5cb')); sc.poly([(0, 6.6, 1.62), (16, 6.6, 1.62), (16, 7.3, 1.62), (0, 7.3, 1.62)], c('ffd21e'), nrm=(0, 0, 1))
        for x in (3, 8, 13): sc.lathe(x, 3.4, [(.8, 1.6), (.7, 6.6), (1.5, 7.4)], c('e9e6dc'), 16, cap=c('e9e6dc'))
        return sc.images()
    R['metro/icon_platform'] = icon_from(platform())
    def depot():
        sc = Scene(-34, -26, 34, 34); G = c('5a5d66'); sc.box(0, 0, -2, 16, 16, 0, G * .8, G)
        def p(l, ax):
            cc = np.tile(c('8b929a'), (len(l), 1))
            if ax == 'x': cc[(np.abs(l[:, 1] - 8) < 4) & (l[:, 2] < 6)] = c('141518')
            return cc
        sc.box(1, 1.5, 0, 12, 14.5, 8, p, c('b5bbc1')); rail(sc, lambda t: np.array([12 + 4 * t, 8, 0.0]), 3); return sc.images()
    R['metro/icon_depot'] = icon_from(depot()); R['metro/icon_transformer'] = icon_from(portal('SW'))
    def pavilion(): 
        sc = Scene(-34, -26, 34, 34); slab(sc, 'a7a49a', 4)
        for a, b in ((2, 3), (13, 3), (2, 13), (13, 13)): sc.box(a, b, 0, a + 1, b + 1, 6, c('d8d5cb'))
        sc.box(3, 4, 0, 13, 13, .3, c('24262a')); sc.box(2.3, 3.3, .3, 12.5, 4, 5.6, c('7fb6cc')); sc.box(1.2, 2.2, 6, 14.8, 14.8, 7, c('d8d5cb'), c('b5b2a8')); return sc.images()
    R['metro/icon_entrance'] = icon_from(pavilion(), badge=full(small(MM, .74, 5.2, .3), 'e5342b'))
    R['metro/icon_sidewalk'] = {z: (paint_mask(paint_mask(paint_mask(np.zeros((20 * z, 20 * z, 4), np.uint8), z, lambda X, Y: (np.abs(X - 10) < 8.4) & (Y > 16.4) & (Y < 18.8), '9b9c98'), z, lambda X, Y: (np.abs(X - 10) < 1.0) & (Y > 11) & (Y < 16.6), '7f858b'), z, lambda X, Y: (np.abs(X - 10) < 7) & (Y > 1.2) & (Y < 11.8), 'f4f4f2'), None) for z in (4, 2, 1)}
    R['metro/icon_sidewalk'] = {z: (paint_mask(v[0], z, polyshape(small(MM, .74, 5.2, 2.6)), 'e5342b', 'e5342b' if z == 1 else 'a01c18'), None) for z, v in R['metro/icon_sidewalk'].items()}
    R['metro/icon_upgrade'] = icon_from(platform(), badge=full(arrow(True), '3fbf4a'))
    def mall():
        sc = Scene(-34, -40, 34, 34); G = c('5a5d66'); slab(sc, 'a7a49a', 4)
        sc.box(2, 2, 0, 14, 14, 9, windows('e9d9b8', 3, .6, 8.4, 2, wide=.76, tall=.72, lit=c('5aa6c8')), c('c4b48f')); sc.box(1.5, 1.5, 9, 14.5, 14.5, 10, c('d8423a'), c('e87a62')); return sc.images()
    R['metro/icon_mall'] = icon_from(mall())
    def eye(cv, z):
        cv = paint_mask(cv, z, lambda X, Y: (Y > 10.2) & (Y < 18.6) & (np.abs(X - 10) < 8.6), '7d5638')
        cv = paint_mask(cv, z, lambda X, Y: (Y > 7.8) & (Y < 10.2) & (np.abs(X - 10) < 8.6), '6fa53c')
        cv = paint_mask(cv, z, lambda X, Y: ((X - 10) / 6.6) ** 2 + ((Y - 10) / 3.9) ** 2 < 1, 'f6f6f4')
        cv = paint_mask(cv, z, lambda X, Y: (X - 10) ** 2 + (Y - 10) ** 2 < 6.2, '2f7fc0', '1c3a58')
        return cv
    R['metro/icon_view'] = {z: (eye(np.zeros((20 * z, 20 * z, 4), np.uint8), z), None) for z in (4, 2, 1)}
    # Track of the metro in the four directions and any: rails on a tile of dark concrete with a yellow edge of the tunnel.
    def track(*lines):
        sc = Scene(-34, -10, 34, 34); G = c('5a5d66'); sc.box(0, 0, -2, 16, 16, 0, G * .8, G)
        for a, b in lines: rail(sc, lambda t, a=np.array([*a, 0.0]), b=np.array([*b, 0.0]): a + (b - a) * t, 7)
        return sc.images()
    X_, Y_ = ((0, 8), (16, 8)), ((8, 0), (8, 16))
    for n, l in (('track_x', [X_]), ('track_y', [Y_]), ('auto', [X_, Y_])): R['metro/icon_' + n] = icon_from(track(*l))
    return R


# ------------------------------------------------------------------------------------------------- list
# ------------------------------------------------------------------------------------------------- icons drawn by hand
INK = {'.': None, 'k': '101010', 'd': '404040', 'g': '848484', 'l': 'b8b8b8', 'w': 'fcfcfc', 'r': 'dc2010', 'R': 'a01008', 'y': 'fcd000', 'o': 'e08c00',
       'b': '2858a8', 'B': '183c7c', 'c': '88c4e8', 'n': '6c4424', 'e': '58a030', 'a': '3c7820'}
PIXEL_ICONS = {
    'electricity/icon_grid': """
......dkkkd.........
.....dg.g.gd........
..kkkkgkkkgkkkk.....
..o..gd.g.dg..o.....
..o..g.dgd.g..o.....
.....gd.g.dg........
kkkkkgkkkkkgkkkkk...
o....g.dgd.g....o...
o....gd.g.dg.kkkkk..
.....g.dgd.gkyyyk...
....gg.dgd.kyyyk....
....g.d.g.kyyyk.....
....gd..gkyyyykkk...
...gg.d.gkkkyyyyk...
...g...dgd.kyyyk....
...gd..dgdkyyyk.....
..gg.d.g.dkyyk......
..g...dg..kyk.g.....
.gg..d.g.dkkd.gg....
kkkk...g...k.kkkk...""",
    'electricity/icon_line': """
.......dkkkkd.......
......dg.gg.gd......
...kkkkgkkkkgkkkk...
...o..gd.gg.dg..o...
...o..g.dggd.g..o...
......gd.gg.dg......
.kkkkkgkkkkkkgkkkkk.
.o....g.dggd.g....o.
.o....gd.gg.dg....o.
......g.dggd.g......
.....gg.dggd.gg.....
.....g.d.gg.d.g.....
.....gd..gg..dg.....
....gg.d.gg.d.gg....
....g...dggd...g....
....gd..dggd..dg....
...gg.d.g..g.d.gg...
...g...dg..gd...g...
..gg..d.g..g.d..gg..
.kkkk..kk..kk..kkkk.""",
    'transport/icon_elevated': """
....................
....................
...........kkkkkk...
........kkkwwwwwwk..
......kkwwwwwwwwwwk.
....kkwwwkkkkkkwkkk.
...kwwwkkcckcckkcck.
..kwwkkccckcckwwcck.
.kwcckwwwwwwwwwwwwk.
.kcckrrrrrrrrrrrrrk.
.krrrrwwwwwwwwwwwwk.
..kkkkkkkkkkkkkkkk..
kllllllllllllllllllk
kggggggggggggggggggk
.kkkkkkkkkkkkkkkkkk.
...klgk......klgk...
...klgk......klgk...
...klgk......klgk...
...klgk......klgk...
..kkkkkk....kkkkkk..""",
    'metro/icon_metro': """
...kk..........kk...
..krrk........krrk..
..krrrk......krrrk..
..krrrrk....krrrrk..
..krrrrrk..krrrrrk..
..krrkrrrkkrrrkrrk..
..krrkkrrrrrrkkrrk..
.krrrk.krrrrk.krrrk.
.kkkkk..kkkk..kkkkk.
...kkkkkkkkkkkkkk...
..kbbbbbbbbbbbbbbk..
..kbkkkkkkkkkkkkbk..
..kbkccccckccccckbk.
..kbkcccccckcccckbk.
..kbkkkkkkkkkkkkbk..
..kbbbbbbbbbbbbbbk..
..kbyybbbbbbbbyybk..
..kBBBBBBBBBBBBBBk..
...kkkkkkkkkkkkkk...
..kd.kd......dk.dk..""",
    'metro/icon_sidewalk': """
.kkkkkkkkkkkkkkkkkk.
.kwwwwwwwwwwwwwwwwk.
.kwwrrwwwwwwwwrrwwk.
.kwwrrrwwwwwwrrrwwk.
.kwwrrrrwwwwrrrrwwk.
.kwwrrrrrwwrrrrrwwk.
.kwwrrwrrrrrrwrrwwk.
.kwwrrwwrrrrwwrrwwk.
.kwrrrwwwrrwwwrrrwk.
.kwwwwwwwwwwwwwwwwk.
.kkkkkkkkkkkkkkkkkk.
........klgk........
........klgk........
........klgk........
........klgk........
........klgk........
........klgk........
.....kkkkkkkkkk.....
....kllllllllllk....
....kkkkkkkkkkkk....""",
    'metro/icon_entrance': """
.....kk......kk.....
....krrk....krrk....
....krrrk..krrrk....
....krrrrkkrrrrk....
....krrkrrrrkrrk....
...krrrkkrrkkrrrk...
...kkkkk.kk.kkkkk...
..kkkkkkkkkkkkkkkk..
.kllllllllllllllllk.
kwwwwwwwwwwwwwwwwwwk
kggggggggggggggggggk
.kkkkkkkkkkkkkkkkkk.
..klkcckkddddkcckk..
..klkcckkkdddkcckk..
..klkcckggkddkcckk..
..klkcckkkkkdkcckk..
..klkcckggggkkcckk..
.kkkkkkkkkkkkkkkkkk.
kllllllllllllllllllk
kkkkkkkkkkkkkkkkkkkk""",
    'electricity/icon_wind_turbine': """
.........kk.........
........kwwk........
........kwwk........
........kwwk........
........kwwk........
........kwwk........
........kwwk........
.......kwllwk.......
......kwwllwwk......
.....kwwkkkkwwk.....
....kwwkkwlkkwwk....
...kwwk.kwlk.kwwk...
..kwwk..kwlk..kwwk..
..kkk...kwlk...kkk..
........kwlk........
........kwlk........
........kwlk........
.......kwwllk.......
....kkkwwwllgkkk....
...kaeaeekkeeaeaak..""",
    'electricity/icon_hydro_dam': """
....................
....................
kkk..............kkk
klk..............klk
klkkkkkkkkkkkkkkkklk
klwwwwwwwwwwwwwwwwlk
klllllllllllllllllgk
kglcwclllllllcwclggk
kglwcwlllllllwcwlgk.
kglcwwlllllllcwwlgk.
.kgwcwlkkkkklwcwgk..
.kgcwwlkoyokgcwwgk..
.kgwwclkyoykgwwcgk..
.kgwcwgkoyokgwcwgk..
..kcwwgkkkkkgcwwk...
..wwcwwkkkkkwwcwww..
.wcwwbwwbbbwwbwwcww.
bbwbbwbbwbbbwbbwbbbb
.bbbwbbbbbwbbbbwbbb.
....................""",
    'transport/icon_elev_ramp': """
....................
....................
...........kkkkkkkkk
..........kwwwwwwwwk
........kkwllllllllk
.......kwwlgggggggk.
......kwllgkkkkkkkk.
.....kwllgk..klgk...
....kwllgk...klgk...
...kwllgk....klgk...
..kwllgk.....klgk...
.kwllgkk.....klgk...
kwllgklgk....klgk...
kllgk.kgk....klgk...
kggk..kgk....klgk...
kkk...kgk....klgk...
......kgk....klgk...
......kgk....klgk...
.....kllgk..kllggk..
.....kkkkk..kkkkkk..""",
}
# Dark steel: the buttons are grey.
for _n in ('electricity/icon_grid', 'electricity/icon_line'):
    PIXEL_ICONS[_n] = PIXEL_ICONS[_n].replace('d', 'l').replace('g', 'k')
PIXEL_ICONS['metro/icon_signals'] = """
....................
....................
...kkkkk....kkkkk...
...kgggk....kgggk...
...kgrgk....kgkgk...
...kgrgk....kgkgk...
...kgggk....kgggk...
...kgkgk....kgegk...
...kgkgk....kgegk...
...kgggk....kgggk...
...kkkkk....kkkkk...
.....l........l.....
.....l........l.....
.....l........l.....
.....l........l.....
.....l........l.....
.....l........l.....
...lllll....lllll...
....................
"""
PIXEL_ICONS['metro/icon_track_ew'] = """
....................
....................
....................
....................
....................
.gggggggggggggggggg.
.dddddddddddddddddd.
.nnddnnddnnddnnddnn.
.wwwwwwwwwwwwwwwwww.
.llllllllllllllllll.
.nnddnnddnnddnnddnn.
.nnddnnddnnddnnddnn.
.wwwwwwwwwwwwwwwwww.
.llllllllllllllllll.
.nnddnnddnnddnnddnn.
.dddddddddddddddddd.
.gggggggggggggggggg.
....................
....................
....................
"""
PIXEL_ICONS['metro/icon_track_ns'] = '\n'.join(map(''.join, zip(*PIXEL_ICONS['metro/icon_track_ew'].strip('\n').split('\n'))))
PIXEL_ICONS['metro/icon_blocked'] = """
....................
....................
....................
....................


.........BB.........
.......BBbbBB.......
.....BBbbbbbbBB.....
...BBbbbbbbbbbbBB...
.BBbbbbbrbbrbbbbbBB.
BbbbbbbrrrrrrbbbbbbB
.BBbbbbbrrrrbbbbbBB.
...BBbbbrrrrbbbBB...
.....BBrrrrrrBB.....
.......BrbbrB.......
.........BB.........
"""
PIXEL_ICONS['electricity/icon_line_remove'] = PIXEL_ICONS['electricity/icon_line']


def pixel_icon(name):
    rows = [q.ljust(20, '.')[:20] for q in PIXEL_ICONS[name].strip('\n').split('\n')]
    im = np.zeros((20, 20, 4), np.uint8)
    for y, row in enumerate(rows):
        for x, q in enumerate(row):
            if INK[q]: im[y, x] = (*c(INK[q]), 255)
    if name.endswith('remove'): red_cross(im)
    return {z: (np.repeat(np.repeat(im, z, 0), z, 1), None) for z in (1, 2, 4)}


def icon_style(im, outline=True):
    """The manner of the OpenGFX2 buttons: a dark outline outside the shape, light from above, clear colours."""
    im = im.copy(); s = im[..., 3] > 0; C = im[..., :3].astype(float); lum = C.mean(-1, keepdims=True)
    dark = lum[..., 0] < 34
    C = lum + (C - lum) * 1.22                                  # Clear colours.
    grey = (C.max(-1) - C.min(-1)) < 26; C[grey & ~dark] *= [.97, .99, 1.05]       # Bluish steel.
    ys = np.nonzero(s.any(1))[0]; t = np.clip((np.arange(20) - ys.min()) / max(1, np.ptp(ys)), 0, 1)[:, None, None]
    C = np.where(dark[..., None], C, C * (1.07 - .24 * t))
    up = np.zeros_like(s); up[1:] = s[1:] & ~dark[1:] & (dark[:-1] | ~s[:-1])        # Light upper edges, shaded lower ones.
    lo = np.zeros_like(s); lo[:-1] = s[:-1] & ~dark[:-1] & (dark[1:] | ~s[1:])
    C[up] = C[up] * 1.08 + 6; C[lo & ~up] *= .80
    out = np.zeros_like(im); out[..., :3] = np.clip(C, 0, 255); out[..., 3] = s * 255; out[~s] = 0
    p = np.pad(s & ~dark, 1); ring = (p[:-2, 1:-1] | p[2:, 1:-1] | p[1:-1, :-2] | p[1:-1, 2:]) & ~s
    if outline: out[ring] = (16, 16, 18, 255)
    e = np.zeros_like(s); e[0] = e[-1] = True; e[:, 0] = e[:, -1] = True             # No room outside: the rim itself is dark.
    if outline: out[e & s] = (16, 16, 18, 255)
    return out


def red_cross(im):
    """A red cross over the lower right corner of a 20x20 icon."""
    for grow, col in ((1, '101010'), (0, 'dc2010')):
        for i in range(9):
            for x, y in ((10 + i, 10 + i), (18 - i, 10 + i)):
                im[max(0, y - grow):y + 1 + grow, max(0, x - grow):min(20, x + 2 + grow)] = (*c(col), 255)


def jobs():
    for k, t in TRAINS.items():
        for d in DIRS:
            yield f'metro/train_{k}_head_{d}', lambda t=t, d=d: rail_vehicle(t, d, True, t.get('nose', 0) == 0)
            # A car: no cabs, straight ends.
            yield f'metro/train_{k}_car_{d}', lambda t=t, d=d: rail_vehicle({**{a: b for a, b in t.items() if a not in ('nose', 'panto', 'sign')}}, d, False, False)
    for k in WAGONS:
        for d in DIRS: yield f'metro/wagon_{k}_{d}', lambda k=k, d=d: wagon(k, d)
    for k, t in TRAMS.items():
        for d in DIRS: yield f'transport/tram_{k}_{d}', lambda t=t, d=d: rail_vehicle(t, d, True, False)
    for k in CARS:
        for d in DIRS: yield f'city/{k}_{d}', lambda k=k, d=d: car(k, d)
    yield 'electricity/substation', substation
    for i in range(4):
        yield f'electricity/gas_plant_{i}', lambda i=i: gas_plant(i)
        yield f'electricity/nuclear_plant_{i}', lambda i=i: nuclear_plant(i)
        yield f'electricity/solar_plant_{i}', lambda i=i: solar_plant(i)
        yield f'electricity/wind_turbine_{i}', lambda i=i: wind_turbine(i)
    yield 'electricity/vent_shaft', vent_shaft
    for i in range(8): yield f'electricity/substation_state_{i}', lambda i=i: substation(i % 4, i >= 4)
    for i in range(12): yield f'electricity/hydro_dam_{i}', lambda i=i: hydro_dam(i // 3, i % 3)
    for i in range(2): yield f'electricity/power_sign_{i}', lambda i=i: power_sign(i)
    yield 'city/landmark_park', park
    yield 'city/landmark_museum', museum
    yield 'city/school', school
    yield 'city/hospital', hospital
    yield 'metro/entrance_sidewalk', entrance_sidewalk
    for n in ('city/stadium', 'city/university'): yield n, lambda n=n: picture(n.split('/')[1])
    yield 'metro/entrance', lambda: metro_pavilion(False)
    yield 'metro/entrance_big', lambda: metro_pavilion(True)
    yield 'metro/entrance_escalators', lambda: metro_pavilion_glass(False)
    yield 'metro/entrance_megahub', lambda: metro_pavilion_glass(True)
    yield 'city/landmark_tower', tv_tower
    for i in range(80): yield f'metro/platform_{i}', lambda i=i: metro_platform(i // 40 == 1, i // 10 % 4, i % 10)
    for i, d in enumerate(('NE', 'SE', 'SW', 'NW')): yield f'metro/portal_{i}', lambda d=d: portal(d)
    for i, k in enumerate(BEAMS): yield f'transport/beam_{i}', lambda k=k: beam(k)
    for i in range(3): yield f'transport/pillar_{i}', lambda i=i: pillar()[i]
    for l in (1, 2, 3):
        for i, s in enumerate(SLOPES): yield f'metro/ground_layer{l}_{i}', lambda l=l, s=s: ground(l, s)
    for i in range(10): yield f'metro/deco_{i}', lambda i=i: deco(i)
    for i in range(4): yield f'metro/tunnel_{i}', lambda i=i: tunnel(i)
    for i in range(4): yield f'metro/outline_{i}', lambda i=i: station_edge(i)
    yield 'metro/blocked', blocked_tile
    for i in range(3): yield f'electricity/pylon_{i}', lambda i=i: line_pylon(i)
    for i in range(2 * len(WIRE_RISES)): yield f'electricity/wire_{i}', lambda i=i: wire(i)
    for k in ROCKS:
        for i, s in enumerate(SLOPES): yield f'metro/rock_{k}_{i}', lambda k=k, s=s: rock(k, s)
    cache = {}
    def ic(n):
        if n not in PIXEL_ICONS and not cache: cache.update(icons())
        return {1: (icon_style((pixel_icon(n) if n in PIXEL_ICONS else cache[n])[1][0], not n.startswith(('electricity/icon_grid', 'electricity/icon_line'))), None)}
    for n in ('electricity/icon_grid electricity/icon_line electricity/icon_line_remove electricity/icon_substation electricity/icon_gas_plant electricity/icon_nuclear_plant electricity/icon_solar_plant '
              'electricity/icon_wind_turbine electricity/icon_vent_shaft electricity/icon_hydro_dam transport/icon_elevated metro/icon_metro transport/icon_elev_raise transport/icon_elev_lower transport/icon_elev_span transport/icon_elev_ramp '
              'metro/icon_line metro/icon_incline metro/icon_platform metro/icon_depot metro/icon_transformer metro/icon_entrance metro/icon_sidewalk metro/icon_upgrade metro/icon_mall metro/icon_view metro/icon_blocked metro/icon_track_ns metro/icon_track_x metro/icon_track_ew metro/icon_track_y metro/icon_auto metro/icon_signals').split():
        yield n, lambda n=n: ic(n)


def main():
    global OUT
    ap = argparse.ArgumentParser(); ap.add_argument('--only', default=''); ap.add_argument('--out', default=OUT); ap.add_argument('--sheet'); a = ap.parse_args()
    OUT = a.out
    for n, f in jobs():
        if a.only and not any(o in n for o in a.only.split(',')): continue
        sec, name = n.split('/'); save(sec, name, f())
    print(len(DONE), 'sprites')
    if a.sheet:
        from PIL import ImageDraw
        W = max(i.shape[1] for _, i in DONE) + 8; H = max(i.shape[0] for _, i in DONE) + 16; n = max(1, 1800 // W)
        im = Image.new('RGB', (W * n, H * -(-len(DONE) // n)), (104, 140, 72)); d = ImageDraw.Draw(im)
        for i, (nm, q) in enumerate(DONE):
            q = Image.fromarray(q, 'RGBA'); x, y = i % n * W, i // n * H; im.paste(q, (x + 4, y + 14), q); d.text((x + 2, y + 1), nm.split('/')[1], fill='white')
        im.save(a.sheet); print(im.size)


if __name__ == '__main__':
    main()
