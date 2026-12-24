# Run INSIDE the open Blender (Python console): exec(open(r'...\bind_live.py').read())
# Binds NewSoldier_unrigged to American_rig with the American's own weights.
# v2 (his test: big sheets / a skin-coloured stick to the feet):
#   - the game mesh holds DEGENERATE triangles (strip joins: zero area, long, from one body part to another); a nearest point on
#     one gave a head vertex the foot bone -> such triangles are dropped (tiny area and an edge > 5 cm);
#   - the new model is a polygon soup (517 loose pieces, many not welded): neighbours are found by position (1 mm), not only edges;
#   - vertices near the American's skin (< 3.5 cm) keep the transferred weights; the others (pack, bedroll, pouches) get them by
#     diffusion from their welded neighbours; a loose piece with no vertex near the skin moves rigidly with the TRUNK bones
#     (pelvis / spine / clavicles / head) it is nearest to, never with an arm or leg;
#   - 4 light smoothing passes everywhere, then best 3 bones per vertex.
import bpy
import numpy as np
from mathutils import Vector
from mathutils.bvhtree import BVHTree

rig = bpy.data.objects['American_rig']
hi = bpy.data.objects['NewSoldier_unrigged']
lows = [o for o in bpy.data.objects if o.name.startswith('American_low') and o.type == 'MESH']
if bpy.context.object and bpy.context.object.mode != 'OBJECT':
    bpy.ops.object.mode_set(mode='OBJECT')
rig.data.pose_position = 'REST'
bpy.context.view_layer.update()

# 1. clean
mw = hi.matrix_world.copy()
hi.parent = None
hi.matrix_world = mw
for m in list(hi.modifiers):
    if m.type == 'ARMATURE':
        hi.modifiers.remove(m)
hi.vertex_groups.clear()

# 2. American body (rig space), good triangles only
BONES = [pb.name for pb in rig.pose.bones]
BI = {n: i for i, n in enumerate(BONES)}
TRUNK = np.array([BI[n] for n in ('pelvis', 'spine', 'head', 'clavicle_L', 'clavicle_R')])
verts, tris, vbone = [], [], []
for o in lows:
    gname = {g.index: g.name for g in o.vertex_groups}
    base = len(verts)
    for v in o.data.vertices:
        verts.append(v.co.copy())
        vbone.append(BI[gname[max(v.groups, key=lambda g: g.weight).group]] if len(v.groups) else BI['pelvis'])
    for p in o.data.polygons:
        a, b, c = [o.data.vertices[i].co for i in p.vertices[:3]]
        if p.area < 1e-5 and max((a - b).length, (b - c).length, (c - a).length) > 0.05:   # sliver: tiny area, long
            continue
        tris.append([base + i for i in p.vertices[:3]])
bvh = BVHTree.FromPolygons(verts, tris)
print('American triangles kept %d' % len(tris))

# 3. transferred weights + distance
to_rig = rig.matrix_world.inverted() @ hi.matrix_world
n = len(hi.data.vertices); nb = len(BONES)
P = np.array([(to_rig @ v.co)[:] for v in hi.data.vertices])
W0 = np.zeros((n, nb)); D = np.zeros(n)
for i in range(n):
    loc, nrm, fi, dist = bvh.find_nearest(Vector(P[i]))
    t = tris[fi]; a, b, c = verts[t[0]], verts[t[1]], verts[t[2]]
    v0, v1, v2 = b - a, c - a, loc - a
    d00, d01, d11, d20, d21 = v0.dot(v0), v0.dot(v1), v1.dot(v1), v2.dot(v0), v2.dot(v1)
    den = d00 * d11 - d01 * d01 or 1e-12
    wb = (d11 * d20 - d01 * d21) / den; wc = (d00 * d21 - d01 * d20) / den; wa = 1 - wb - wc
    for idx, ww in zip(t, (wa, wb, wc)):
        W0[i, vbone[idx]] += max(ww, 0.0)
    s = W0[i].sum()
    W0[i] = W0[i] / s if s > 0 else np.eye(nb)[BI['pelvis']]
    D[i] = dist

# 4. neighbours: mesh edges + vertices at the same spot (welded by position, 1 mm)
E = [tuple(e.vertices) for e in hi.data.edges]
key = {}
for i, q in enumerate(np.round(P / 0.001).astype(np.int64)):
    k = tuple(q)
    if k in key:
        E.append((key[k], i))
    else:
        key[k] = i
E = np.array(E)
par = np.arange(n)
def root(a):
    while par[a] != a:
        par[a] = par[par[a]]; a = par[a]
    return a
for a, b in E:
    ra, rb = root(a), root(b)
    if ra != rb:
        par[ra] = rb
comp = np.array([root(i) for i in range(n)])

near = D < 0.035
W = W0.copy()
# loose pieces with no vertex on the skin: rigid on the trunk
rigid = 0
for c in np.unique(comp):
    idx = np.where(comp == c)[0]
    if not near[idx].any():
        w = W0[idx].mean(0)[TRUNK]
        if w.sum() <= 0:
            w = np.ones(len(TRUNK))
        row = np.zeros(nb); row[TRUNK] = w / w.sum()
        W[idx] = row; near[idx] = True; rigid += 1
# diffusion for the rest of the far vertices
deg = np.zeros(n); np.add.at(deg, E[:, 0], 1); np.add.at(deg, E[:, 1], 1)
for it in range(80):
    S = np.zeros_like(W)
    np.add.at(S, E[:, 0], W[E[:, 1]]); np.add.at(S, E[:, 1], W[E[:, 0]])
    avg = np.where(deg[:, None] > 0, S / np.maximum(deg, 1)[:, None], W)
    W = np.where(near[:, None], W, avg)
for it in range(4):                               # light smoothing everywhere
    S = np.zeros_like(W)
    np.add.at(S, E[:, 0], W[E[:, 1]]); np.add.at(S, E[:, 1], W[E[:, 0]])
    avg = np.where(deg[:, None] > 0, S / np.maximum(deg, 1)[:, None], W)
    W = 0.5 * W + 0.5 * avg

# 5. write best 3
groups = [hi.vertex_groups.new(name=b) for b in BONES]
for i in range(n):
    top = np.argsort(-W[i])[:3]
    tot = W[i, top].sum() or 1
    for b in top:
        if W[i, b] > 1e-4:
            groups[b].add([i], float(W[i, b] / tot), 'REPLACE')

# 6. bind
hi.parent = rig
hi.matrix_parent_inverse = rig.matrix_world.inverted()
md = hi.modifiers.new('American_rig', 'ARMATURE'); md.object = rig
try:
    hi.modifiers.move(len(hi.modifiers) - 1, 0)
except Exception:
    pass
for o in lows:
    o.hide_set(True); o.hide_render = True
rig.data.pose_position = 'POSE'
print('BOUND v2: %d verts, %d pieces, %d far from the skin, %d pieces rigid on the trunk' % (
    n, len(np.unique(comp)), int((D >= 0.02).sum()), rigid))
