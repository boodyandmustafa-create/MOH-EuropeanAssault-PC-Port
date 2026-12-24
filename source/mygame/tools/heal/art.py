"""Small 2D art toolkit for the heal animation sprites (numpy + PIL only).

Everything is drawn at S times the final size and shaded from the silhouette: a blurred mask is a height field, its gradient is the
normal, a light from the upper left lights it. That gives rounded, painted-looking forms from flat polygons.
"""
import math
import numpy as np
from PIL import Image, ImageDraw

S = 3                      # supersampling


def box_blur(a, r):
    """Gaussian-ish blur: three box passes along each axis. r = radius in supersampled px."""
    r = max(1, int(r))
    out = a.astype(np.float32)
    for axis in (0, 1):
        for _ in range(3):
            k = r
            c = np.cumsum(np.pad(out, [(k + 1, k) if i == axis else (0, 0) for i in range(out.ndim)], mode="edge"), axis=axis, dtype=np.float64)
            n = 2 * k + 1
            if axis == 0:
                out = ((c[n:] - c[:-n]) / n).astype(np.float32)
            else:
                out = ((c[:, n:] - c[:, :-n]) / n).astype(np.float32)
    return out


def catmull(pts, n=14, closed=True):
    p = [np.array(q, np.float64) for q in pts]
    m = len(p)
    out = []
    rng = range(m) if closed else range(m - 1)
    for i in rng:
        p0 = p[(i - 1) % m] if (closed or i > 0) else p[0]
        p1 = p[i % m]
        p2 = p[(i + 1) % m]
        p3 = p[(i + 2) % m] if (closed or i + 2 < m) else p[-1]
        for k in range(n):
            t = k / n
            t2, t3 = t * t, t * t * t
            out.append(0.5 * ((2 * p1) + (-p0 + p2) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t2 + (-p0 + 3 * p1 - 3 * p2 + p3) * t3))
    if not closed:
        out.append(p[-1])
    return [tuple(q) for q in out]


class Sheet:
    """One sprite: a float RGBA canvas (straight alpha) at S x resolution."""

    def __init__(self, w, h):
        self.w, self.h = w, h
        self.px = np.zeros((h * S, w * S, 4), np.float32)

    # ---- masks
    def _img(self):
        return Image.new("L", (self.w * S, self.h * S), 0)

    def poly(self, pts, spline=False, n=14):
        if spline:
            pts = catmull(pts, n)
        im = self._img()
        ImageDraw.Draw(im).polygon([(x * S, y * S) for x, y in pts], fill=255)
        return np.asarray(im, np.float32) / 255.0

    def ellipse(self, cx, cy, rx, ry):
        im = self._img()
        ImageDraw.Draw(im).ellipse([(cx - rx) * S, (cy - ry) * S, (cx + rx) * S, (cy + ry) * S], fill=255)
        return np.asarray(im, np.float32) / 255.0

    def capsule(self, p0, p1, r0, r1=None):
        """A tapered capsule from p0 to p1."""
        r1 = r0 if r1 is None else r1
        im = self._img()
        d = ImageDraw.Draw(im)
        (x0, y0), (x1, y1) = p0, p1
        L = math.hypot(x1 - x0, y1 - y0) or 1.0
        nx, ny = -(y1 - y0) / L, (x1 - x0) / L
        d.polygon([((x0 + nx * r0) * S, (y0 + ny * r0) * S), ((x1 + nx * r1) * S, (y1 + ny * r1) * S),
                   ((x1 - nx * r1) * S, (y1 - ny * r1) * S), ((x0 - nx * r0) * S, (y0 - ny * r0) * S)], fill=255)
        d.ellipse([(x0 - r0) * S, (y0 - r0) * S, (x0 + r0) * S, (y0 + r0) * S], fill=255)
        d.ellipse([(x1 - r1) * S, (y1 - r1) * S, (x1 + r1) * S, (y1 + r1) * S], fill=255)
        return np.asarray(im, np.float32) / 255.0

    def line(self, pts, width):
        im = self._img()
        d = ImageDraw.Draw(im)
        d.line([(x * S, y * S) for x, y in pts], fill=255, width=max(1, int(width * S)), joint="curve")
        return np.asarray(im, np.float32) / 255.0

    # ---- painting
    def paint(self, mask, rgb, alpha=1.0):
        """Alpha-over: rgb is (3,) or an (H,W,3) float array in 0..1."""
        a = (mask * alpha)[..., None]
        rgb = np.asarray(rgb, np.float32)
        dst = self.px
        oa = a + dst[..., 3:4] * (1 - a)
        col = (rgb * a + dst[..., :3] * dst[..., 3:4] * (1 - a)) / np.maximum(oa, 1e-6)
        self.px = np.concatenate([col, oa], axis=-1).astype(np.float32)

    def lit(self, mask, albedo, blur=10, relief=1.0, ambient=0.50, spec=0.0, spec_pow=22.0, rim=0.0, light=(-0.55, -0.65, 0.55),
            shadow_tint=None, edge_dark=0.30, clip=None):
        """Paint `mask` with `albedo` (colour or image) lit from its own rounded height field."""
        h = box_blur(mask, blur * S)
        h = h / max(h.max(), 1e-6)
        gy, gx = np.gradient(h)
        k = relief * blur * S * 0.9
        nx, ny, nz = -gx * k, -gy * k, np.ones_like(h)
        nl = np.sqrt(nx * nx + ny * ny + nz * nz)
        nx, ny, nz = nx / nl, ny / nl, nz / nl
        L = np.array(light, np.float32)
        L /= np.linalg.norm(L)
        ndl = np.clip(nx * L[0] + ny * L[1] + nz * L[2], 0, 1)
        sh = ambient + (1 - ambient) * ndl
        sh = sh * (1.0 - edge_dark * (1.0 - np.clip(h * 2.4, 0, 1)) ** 1.6)
        alb = np.asarray(albedo, np.float32)
        if alb.ndim == 1:
            alb = alb[None, None, :]
        rgb = alb * sh[..., None]
        if shadow_tint is not None:
            t = (1.0 - sh)[..., None]
            rgb = rgb * (1 - 0.5 * t) + np.asarray(shadow_tint, np.float32) * 0.5 * t * sh.max()
        if spec > 0:
            hv = L + np.array([0, 0, 1.0], np.float32)
            hv /= np.linalg.norm(hv)
            ndh = np.clip(nx * hv[0] + ny * hv[1] + nz * hv[2], 0, 1)
            rgb = rgb + spec * (ndh ** spec_pow)[..., None]
        if rim > 0:
            rgb = rgb + rim * ((1.0 - np.clip(h * 3.0, 0, 1)) ** 2 * ndl)[..., None]
        if clip is not None:
            mask = mask * clip
        self.paint(mask, np.clip(rgb, 0, 1))
        return h

    def noise(self, scale, seed, amp):
        """Cloth grain, multiplicative around 1."""
        rng = np.random.RandomState(seed)
        n = rng.randn(self.h * S, self.w * S).astype(np.float32)
        n = box_blur(n, max(1, int(scale * S)))
        n = n / max(np.abs(n).max(), 1e-6)
        return 1.0 + amp * n[..., None]

    def weave(self, period, amp, angle=0.0):
        yy, xx = np.mgrid[0:self.h * S, 0:self.w * S].astype(np.float32)
        c, s = math.cos(angle), math.sin(angle)
        u = (xx * c + yy * s) / (period * S)
        v = (-xx * s + yy * c) / (period * S)
        t = 0.5 + 0.25 * (np.sin(u * 2 * math.pi) + np.sin(v * 2 * math.pi))
        return 1.0 - amp + amp * t[..., None]

    def darken(self, mask, amt, blur=3):
        """Multiply existing colour by (1-amt) under a (soft) mask: creases, shadows."""
        m = box_blur(mask, blur * S) if blur else mask
        self.px[..., :3] *= (1.0 - amt * m)[..., None]

    def lighten(self, mask, amt, blur=3):
        m = box_blur(mask, blur * S) if blur else mask
        self.px[..., :3] = np.clip(self.px[..., :3] + amt * m[..., None], 0, 1)

    def within(self, mask):
        """Restrict the canvas alpha to a mask (clip crease lines to the shape)."""
        self.px[..., 3] *= mask

    # ---- output
    def final(self):
        """Downsample to the real size; premultiply while filtering so edges do not get a dark halo; return straight uint8 RGBA."""
        p = self.px.copy()
        p[..., :3] *= p[..., 3:4]
        im = Image.fromarray((np.clip(p, 0, 1) * 255.0 + 0.5).astype(np.uint8), "RGBA") if False else None
        # downsample each channel as float by area averaging
        H, W = self.h, self.w
        q = p.reshape(H, S, W, S, 4).mean(axis=(1, 3))
        a = q[..., 3:4]
        rgb = np.where(a > 1e-4, q[..., :3] / np.maximum(a, 1e-4), 0.0)
        out = np.concatenate([rgb, a], axis=-1)
        return (np.clip(out, 0, 1) * 255.0 + 0.5).astype(np.uint8)
