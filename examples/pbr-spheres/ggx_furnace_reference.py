#!/usr/bin/env python3
"""f64 re-implementation of the GGX furnace values (sang.render hdr_math).

Directional albedo of the specular lobe with F = 1:
    E(nv, a) = integral over the hemisphere of D(n.h) G(n.v, n.l) / (4 n.v n.l) * n.l dw
with the same formulas as hdr_math.blood: D = GGX, G = G1(nv) G1(nl), k = a/2
(Smith-Schlick), midpoint quadrature in f64. Run: python3 -I ggx_furnace_reference.py
"""
import math

def d_ggx(nh, a):
    a2 = a * a
    nh = min(max(nh, 0.0), 1.0)
    denom = nh * nh * (a2 - 1.0) + 1.0
    return a2 / (math.pi * denom * denom)

def g1(x, k):
    xx = max(x, 0.0)
    return xx / (xx * (1.0 - k) + k)

def g(nv, nl, a):
    k = a * 0.5
    return g1(nv, k) * g1(nl, k)

def energy(theta_v, a, nt=600, npz=256):
    nv = math.cos(theta_v)
    sv, cv = math.sin(theta_v), math.cos(theta_v)
    total = 0.0
    dt = (math.pi / 2) / nt
    dp = (2 * math.pi) / npz
    for i in range(nt):
        tl = (i + 0.5) * dt
        cl, sl = math.cos(tl), math.sin(tl)
        # |v + l| with v = (sv, 0, cv), l = (sl cos p, sl sin p, cl): z of h = (cv + cl) / |v + l|
        for j in range(npz):
            p = (j + 0.5) * dp
            lx, ly = sl * math.cos(p), sl * math.sin(p)
            hx, hy, hz = sv + lx, ly, cv + cl
            hn = math.sqrt(hx * hx + hy * hy + hz * hz)
            nh = hz / hn
            f = d_ggx(nh, a) * g(nv, cl, a) / (4.0 * nv * cl) if cl > 0 and nv > 0 else 0.0
            total += f * cl * sl * dt * dp
    return total

if __name__ == "__main__":
    for a in (0.05, 0.25, 0.5, 1.0):
        for deg in (0.0, 60.0):
            e = energy(math.radians(deg), a)
            print("alpha=%.2f view=%2.0fdeg E=%.6f" % (a, deg, e))
