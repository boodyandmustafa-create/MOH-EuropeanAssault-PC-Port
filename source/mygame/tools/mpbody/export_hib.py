# blender -b char_test\mp_anim\RIG_ME_American_bones.blend -P tools\mpbody\export_hib.py -- [out.hib] [maxtex]
# Writes the high-poly soldier (NewSoldier_unrigged, bound to American_rig by bind_live.py) for the game's first-person body:
# mods\recomp\fpbody\soldier.hib. The game skins it on the CPU each frame with up to 3 bones per vertex, from the SAME palettes the
# multiplayer American plays (body.bin): bone = (body.bin batch, palette row).
#
# HIB1 layout (little endian):
#   'HIB2', u32 nv, u32 ni, u32 ntex, u32 nbone, f32 eye[3] (bind space, between the eyes), u32 eye_bone
#   nbone x (u32 batch, u32 row)
#   ntex  x (u32 nlv, nlv x (u32 w, u32 h), pixels BGRA top row first, all levels)
#   nv    x (f32 pos[3], f32 nrm[3], f32 uv[2] (D3D: v down), f32 w[3], u8 bone[4])   = 48 bytes
#   ntex  x (u32 first index, u32 index count, u32 first vertex, u32 vertex count)   (vertices + indices grouped by texture;
#            indices are relative to the group's first vertex)
#   ni/3  x u8 part (0 body, 1 head/helmet, 2 arms/hands)
#   ni    x u32 index
import bpy, struct, sys, os
import numpy as np

argv = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
ROOT = r'C:\moh-port\mygame'
OUT = os.path.abspath(argv[0]) if argv else os.path.join(ROOT, r'mods\recomp\fpbody\soldier.hib')
MAXTEX = int(argv[1]) if len(argv) > 1 else 1024

BONES = [('pelvis', 0, 0), ('spine', 0, 4), ('head', 0, 8), ('clavicle_L', 0, 12), ('upperarm_L', 0, 16), ('forearm_L', 0, 20),
         ('hand_L', 1, 0), ('clavicle_R', 0, 24), ('upperarm_R', 0, 28), ('forearm_R', 0, 32), ('hand_R', 1, 4),
         ('thigh_L', 0, 36), ('calf_L', 0, 40), ('foot_L', 0, 44), ('toe_L', 0, 48), ('thigh_R', 0, 52), ('calf_R', 0, 60),
         ('foot_R', 0, 64), ('toe_R', 0, 68)]
BI = {n: i for i, (n, _, _) in enumerate(BONES)}
ARMS = {'upperarm_L', 'forearm_L', 'hand_L', 'upperarm_R', 'forearm_R', 'hand_R'}

rig = bpy.data.objects['American_rig']
hi = bpy.data.objects['NewSoldier_unrigged']
me = hi.data
to_rig = np.array(rig.matrix_world.inverted() @ hi.matrix_world)

# rig space must be the game's bind space: the American's own mesh data against body.bin batch 0
low = bpy.data.objects.get('American_low_0')
if low:
    L = np.array([v.co[:] for v in low.data.vertices])
    lw = np.array(rig.matrix_world.inverted() @ low.matrix_world)
    L = L @ lw[:3, :3].T + lw[:3, 3]
    print('American_low_0 in rig space: min %s max %s (body.bin batch 0: -0.572 -0.164 -0.002 .. 0.572 0.209 1.705)' % (L.min(0).round(3), L.max(0).round(3)))

# weights per vertex: top 3 of the 19 bones
gname = {g.index: g.name for g in hi.vertex_groups}
nvo = len(me.vertices)
VB = np.zeros((nvo, 4), np.uint8); VW = np.zeros((nvo, 3), np.float32)
head_w = np.zeros(nvo); arm_w = np.zeros(nvo)
for v in me.vertices:
    ws = [(gname[g.group], g.weight) for g in v.groups if gname.get(g.group) in BI and g.weight > 0]
    for n, w in ws:
        if n == 'head': head_w[v.index] += w
        if n in ARMS: arm_w[v.index] += w
    ws.sort(key=lambda q: -q[1]); ws = ws[:3]
    tot = sum(w for _, w in ws) or 1.0
    if not ws:
        ws = [('pelvis', 1.0)]; tot = 1.0
    for k, (n, w) in enumerate(ws):
        VB[v.index, k] = BI[n]; VW[v.index, k] = w / tot

# eye point (bind space): front of the head part, 45% up it
P = np.array([v.co[:] for v in me.vertices]) @ to_rig[:3, :3].T + to_rig[:3, 3]
hp = P[head_w > 0.5]
zlo, zhi = np.percentile(hp[:, 2], 5), hp[:, 2].max()
eye = np.array([0.0, np.percentile(hp[:, 1], 95) - 0.03, zlo + 0.45 * (zhi - zlo)], np.float32)
print('eye (bind space)', eye.round(3))

# material -> image
def mat_image(m):
    if not m or not m.use_nodes:
        return None
    for n in m.node_tree.nodes:
        if n.type == 'BSDF_PRINCIPLED':
            l = n.inputs['Base Color'].links
            if l and l[0].from_node.type == 'TEX_IMAGE':
                return l[0].from_node.image
    for n in m.node_tree.nodes:
        if n.type == 'TEX_IMAGE' and n.image:
            return n.image
    return None
imgs = []
mat_tex = []
for m in me.materials:
    im = mat_image(m)
    if im is not None and im not in imgs:
        imgs.append(im)
    mat_tex.append(imgs.index(im) if im is not None else -1)
print('materials -> texture', [(m.name if m else None, t) for m, t in zip(me.materials, mat_tex)], 'images', [i.name for i in imgs])

# corners -> unique vertices (position, uv, normal)
me.calc_loop_triangles()
uvl = me.uv_layers.active.data
cn = me.corner_normals if hasattr(me, 'corner_normals') else None
R = to_rig[:3, :3]
key = {}
OV = []      # (orig vertex, uv, nrm)
tris = {}    # tex -> list of (a,b,c, part)
for lt in me.loop_triangles:
    t = mat_tex[lt.material_index] if lt.material_index < len(mat_tex) else -1
    if t < 0:
        t = 0
    ids = []
    for li in lt.loops:
        vi = me.loops[li].vertex_index
        uv = uvl[li].uv
        n = np.array(cn[li].vector[:] if cn else me.loops[li].normal[:])
        k = (t, vi, round(uv[0], 5), round(uv[1], 5), round(n[0], 3), round(n[1], 3), round(n[2], 3))
        if k not in key:
            key[k] = len(OV)
            OV.append((vi, (uv[0], 1.0 - uv[1]), n, t))
        ids.append(key[k])
    vs = [me.loops[li].vertex_index for li in lt.loops]
    part = 1 if max(head_w[v] for v in vs) >= 0.5 else (2 if max(arm_w[v] for v in vs) >= 0.5 else 0)
    tris.setdefault(t, []).append((ids[0], ids[1], ids[2], part))

# vertices grouped by texture (each group is sent to the GPU on its own), indices relative to the group's first vertex
order = sorted(range(len(OV)), key=lambda i: OV[i][3])
new = {o: i for i, o in enumerate(order)}
OV = [OV[i] for i in order]
tris = {t: [(new[a], new[b], new[c], pt) for a, b, c, pt in L] for t, L in tris.items()}
vgrp = {}
for i, o in enumerate(OV):
    f0, c0 = vgrp.get(o[3], (i, 0)); vgrp[o[3]] = (f0, c0 + 1)
nv = len(OV)
pos = np.array([P[o[0]] for o in OV], np.float32)
nrm = np.array([o[2] for o in OV]) @ R.T
nrm = (nrm / np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-9)).astype(np.float32)
uv = np.array([o[1] for o in OV], np.float32)
w = VW[[o[0] for o in OV]]
bn = VB[[o[0] for o in OV]]

# textures: BGRA, top row first, full mip chain, at most MAXTEX
def tex_levels(im):
    w0, h0 = im.size
    px = np.array(im.pixels[:], np.float32).reshape(h0, w0, 4)[::-1]          # top row first
    if im.colorspace_settings.name != 'sRGB' and im.colorspace_settings.name != 'Non-Color':
        pass
    while px.shape[0] > MAXTEX or px.shape[1] > MAXTEX:
        px = (px[0::2, 0::2] + px[1::2, 0::2] + px[0::2, 1::2] + px[1::2, 1::2]) * 0.25
    lv = [px]
    while lv[-1].shape[0] > 1 or lv[-1].shape[1] > 1:
        a = lv[-1]
        if a.shape[0] > 1: a = (a[0::2] + a[1::2]) * 0.5
        if a.shape[1] > 1: a = (a[:, 0::2] + a[:, 1::2]) * 0.5
        lv.append(a)
    return lv

idx = []; groups = []; parts = []
for t in range(max(1, len(imgs))):
    first = len(idx)
    vf, vc = vgrp.get(t, (0, 0))
    for a, b, c, pt in tris.get(t, []):
        assert vf <= a < vf + vc and vf <= b < vf + vc and vf <= c < vf + vc
        idx += [a - vf, b - vf, c - vf]; parts.append(pt)
    groups.append((first, len(idx) - first, vf, vc))

os.makedirs(os.path.dirname(OUT), exist_ok=True)
with open(OUT, 'wb') as f:
    f.write(struct.pack('<4sIIII3fI', b'HIB2', nv, len(idx), len(groups), len(BONES), *eye.tolist(), BI['head']))
    for _, b, r in BONES:
        f.write(struct.pack('<II', b, r))
    for t in range(len(groups)):
        lv = tex_levels(imgs[t]) if t < len(imgs) else [np.ones((1, 1, 4), np.float32)]
        f.write(struct.pack('<I', len(lv)))
        for a in lv:
            f.write(struct.pack('<II', a.shape[1], a.shape[0]))
        for a in lv:
            b8 = np.clip(a * 255.0 + 0.5, 0, 255).astype(np.uint8)
            f.write(np.ascontiguousarray(b8[:, :, [2, 1, 0, 3]]).tobytes())     # BGRA
    rec = np.zeros(nv, dtype=[('p', '<f4', 3), ('n', '<f4', 3), ('uv', '<f4', 2), ('w', '<f4', 3), ('b', 'u1', 4)])
    rec['p'] = pos; rec['n'] = nrm; rec['uv'] = uv; rec['w'] = w; rec['b'] = bn
    f.write(rec.tobytes())
    for g in groups:
        f.write(struct.pack('<IIII', *g))
    f.write(np.array(parts, np.uint8).tobytes())
    f.write(np.array(idx, '<u4').tobytes())
print('HIB written: %s  %d verts, %d triangles (%d body, %d head, %d arms), %d textures %s, %.1f MB' % (
    OUT, nv, len(idx) // 3, parts.count(0), parts.count(1), parts.count(2), len(groups),
    [i.size[:] for i in imgs], os.path.getsize(OUT) / 1048576.0))
