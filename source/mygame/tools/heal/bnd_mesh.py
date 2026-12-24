# the bandage geometry in the forearm bone's (343v batch, bone row 12) bind space. MUST equal hh_bd_build in nv2a_pb_exec.c
import numpy as np
CY, CZ = -0.005, 1.376
X0, X1, W, NT = -0.660, -0.482, 0.040, 5.0
PITCH = (X1 - X0 - W) / NT
STEP = 2 * np.pi / 20
LAYER = 0.0012
TAIL = 0.055

def rg(x):
    return 0.062 + 0.08 * (x + 0.665)

def ring_pt(th, xc):
    r = rg(xc) + LAYER * th / (2 * np.pi)
    return np.array([xc, CY + r * np.cos(th), CZ + r * np.sin(th)]), np.array([0, np.cos(th), np.sin(th)]), r

def mesh(prog):
    """list of (verts Nx3, tris, colour) in bind space"""
    out = []
    the = prog * NT * 2 * np.pi
    k = 0
    while 2 * np.pi * k < the - 1e-6 and k < 5:
        a, b = 2 * np.pi * k, min(2 * np.pi * (k + 1), the)
        n = max(2, int(np.ceil((b - a) / STEP)) + 1)
        V = []; T = []
        for i in range(n):
            th = a + (b - a) * i / (n - 1)
            xc = X0 + W / 2 + PITCH * th / (2 * np.pi)
            for sx in (-1, 1):
                p, nn, r = ring_pt(th, xc)
                V.append([xc + sx * W / 2, p[1], p[2]])
        for i in range(n - 1):
            q = 2 * i
            T += [(q, q + 2, q + 1), (q + 1, q + 2, q + 3)]
        out.append((np.array(V), np.array(T), (225 - 6 * k, 214 - 6 * k, 186 - 6 * k)))
        k += 1
    # tail + roll at the end of the strip
    P, N, r = ring_pt(the, X0 + W / 2 + PITCH * the / (2 * np.pi))
    tang = np.array([0, -np.sin(the), np.cos(the)])
    xe = P[0]
    A = P.copy(); B = P + tang * TAIL + N * 0.004
    V = [[xe - W / 2, A[1], A[2]], [xe + W / 2, A[1], A[2]], [xe - W / 2, B[1], B[2]], [xe + W / 2, B[1], B[2]]]
    out.append((np.array(V), np.array([(0, 2, 1), (1, 2, 3)]), (215, 205, 178)))
    rr = 0.016 + 0.010 * (1 - prog)
    C = B + N * rr * 0.9
    SEG = 14
    V = []; T = []
    for s in (-1, 1):
        for j in range(SEG):
            an = 2 * np.pi * j / SEG
            V.append([xe + s * W / 2, C[1] + rr * np.cos(an), C[2] + rr * np.sin(an)])
    for j in range(SEG):
        a, b = j, (j + 1) % SEG
        T += [(a, b, SEG + a), (b, SEG + b, SEG + a)]
    out.append((np.array(V), np.array(T), (232, 222, 196)))
    return out, C
