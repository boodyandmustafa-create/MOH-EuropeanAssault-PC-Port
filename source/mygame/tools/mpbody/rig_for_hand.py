# "C:\Program Files\Blender Foundation\Blender 4.5\blender.exe" -b -P rig_for_hand.py -- <body.bin> <model.glb> <out.blend>
# A file to rig a new soldier BY HAND on the multiplayer American's skeleton:
#   - American_rig: 19 real bones (pelvis, spine, head, clavicle/upperarm/forearm/hand, thigh/calf/foot/toe L+R) with their heads
#     at the game's joints (each joint = the point two bones' palette matrices move together over the recording, least squares),
#     in the game's bind pose (A-pose), parented, + the whole recording as action MP_recorded_all (30 fps, markers);
#   - American_low: the game body skinned to it (proof that the bones are right: it plays exactly like the game);
#   - NewSoldier_unrigged: the high-detail model, scaled to the game body (1.74 m), on the same feet, facing +Y like the rig, in
#     ITS OWN pose (arms down), no weights: you pose / weight it (Ctrl+P > With Automatic Weights, or paint).
import os, struct, sys
import numpy as np
import bpy
from mathutils import Matrix, Vector

argv = sys.argv[sys.argv.index('--') + 1:]
SRC, GLB, DST = [os.path.abspath(a) for a in argv[:3]]
TURN = float(os.environ.get('HI_TURN', '180'))

d = open(SRC, 'rb').read(); o = 0
magic, nb, nt, ns, rate, nrows = struct.unpack_from('<4sIIIfI', d, o); o += 24
texs = []
for _ in range(nt):
    th, nlv, _z = struct.unpack_from('<QII', d, o); o += 16
    dims = [struct.unpack_from('<II', d, o + 8 * k) for k in range(nlv)]; o += 8 * nlv
    w, h = dims[0]
    texs.append((th, np.frombuffer(d, np.uint8, w * h * 4, o).reshape(h, w, 4).copy()))
    o += sum(a * b * 4 for a, b in dims)
bats = []
for _ in range(nb):
    hh, vn, nu, gn = struct.unpack_from('<QIII', d, o); o += 20
    slot = struct.unpack_from('<16I', d, o); o += 64
    ti, nins = struct.unpack_from('<II', d, o); o += 8 + nins * 16 + 768 * 4
    vin = np.frombuffer(d, np.float32, vn * nu * 4, o).reshape(vn, nu, 4); o += vn * nu * 16
    gi = np.frombuffer(d, np.uint32, gn, o); o += gn * 4
    bats.append((hh, vin, gi, slot, ti))
feat = np.frombuffer(d, np.float32, ns * 5, o).reshape(ns, 5); o += ns * 20
pal = np.frombuffer(d, np.float32, ns * nb * nrows * 4, o).reshape(ns, nb, nrows, 4)

# name: (batch, row, parent). Model forward +Y, right +X -> x < 0 = left.
BONES = [('pelvis', 0, 0, None), ('spine', 0, 4, 'pelvis'), ('head', 0, 8, 'spine'),
         ('clavicle_L', 0, 12, 'spine'), ('upperarm_L', 0, 16, 'clavicle_L'), ('forearm_L', 0, 20, 'upperarm_L'), ('hand_L', 1, 0, 'forearm_L'),
         ('clavicle_R', 0, 24, 'spine'), ('upperarm_R', 0, 28, 'clavicle_R'), ('forearm_R', 0, 32, 'upperarm_R'), ('hand_R', 1, 4, 'forearm_R'),
         ('thigh_L', 0, 36, 'pelvis'), ('calf_L', 0, 40, 'thigh_L'), ('foot_L', 0, 44, 'calf_L'), ('toe_L', 0, 48, 'foot_L'),
         ('thigh_R', 0, 52, 'pelvis'), ('calf_R', 0, 60, 'thigh_R'), ('foot_R', 0, 64, 'calf_R'), ('toe_R', 0, 68, 'foot_R')]
BI = {b[0]: b for b in BONES}
VMAP = {(2, 0): 'head'}                       # the head batch uses the neck/head bone
for nm, bi, r, p in BONES:
    VMAP[(bi, r)] = nm
CH = {}
for nm, bi, r, p in BONES:
    CH.setdefault(p, []).append(nm)

S = pal[::5]
def joint(a, b):
    A, y = [], []
    for i in range(len(S)):
        Ma, Mb = S[i, BI[a][1], BI[a][2]:BI[a][2] + 3], S[i, BI[b][1], BI[b][2]:BI[b][2] + 3]
        A.append(Ma[:, :3] - Mb[:, :3]); y.append(Mb[:, 3] - Ma[:, 3])
    # a hinge (elbow, knee) only fixes a LINE of points: pull the answer to where the two bones' vertices meet
    va, vb = VB[a], VB[b]
    dd = ((va[:, None, :] - vb[None, :, :]) ** 2).sum(2)
    ia, ib = np.unravel_index(np.argmin(dd), dd.shape)
    c = (va[ia] + vb[ib]) / 2
    w = 0.3 * np.sqrt(len(S))
    A.append(np.eye(3) * w); y.append(c * w)
    p, *_ = np.linalg.lstsq(np.vstack(A), np.hstack(y), rcond=None)
    return p

# vertices per bone (bind pose)
VB = {}
for bi, (hh, vin, gi, slot, ti) in enumerate(bats):
    row = (vin[:, slot[4], 0] + 96.5).astype(int)
    for r in set(row.tolist()):
        VB.setdefault(VMAP[(bi, r)], []).append(vin[row == r, slot[0], :3])
VB = {k: np.vstack(v) for k, v in VB.items()}

HEAD = {nm: joint(p, nm) for nm, bi, r, p in BONES if p}
HEAD['pelvis'] = (HEAD['thigh_L'] + HEAD['thigh_R']) / 2
TAIL = {}
for nm, bi, r, p in BONES:
    kids = [c for c in CH.get(nm, []) if not c.startswith('clavicle') and not c.startswith('thigh')]
    if nm == 'pelvis':
        TAIL[nm] = HEAD['spine']
    elif nm == 'spine':
        TAIL[nm] = HEAD['head']
    elif kids:
        TAIL[nm] = HEAD[kids[0]]
    else:                                     # end bone: to the far end of its own vertices
        v = VB[nm]; dvec = v - HEAD[nm]
        TAIL[nm] = v[np.argmax((dvec ** 2).sum(1))] if nm != 'head' else np.array([HEAD[nm][0], HEAD[nm][1], v[:, 2].max()])
    if np.linalg.norm(TAIL[nm] - HEAD[nm]) < 0.02:
        TAIL[nm] = HEAD[nm] + np.array([0, 0, 0.05])
for nm, *_ in BONES:
    print('%-11s head %s tail %s' % (nm, np.round(HEAD[nm], 3), np.round(TAIL[nm], 3)))

bpy.ops.wm.read_factory_settings(use_empty=True)
sc = bpy.context.scene; sc.render.fps = int(rate)
arm_d = bpy.data.armatures.new('American_rig'); arm_d.display_type = 'OCTAHEDRAL'
arm = bpy.data.objects.new('American_rig', arm_d); sc.collection.objects.link(arm); arm.show_in_front = True
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode='EDIT')
for nm, bi, r, p in BONES:
    eb = arm_d.edit_bones.new(nm); eb.head = Vector(HEAD[nm]); eb.tail = Vector(TAIL[nm])
    eb.align_roll(Vector((0, 1, 0)) if 'arm' in nm or 'hand' in nm or 'clav' in nm else Vector((0, -1, 0)))
for nm, bi, r, p in BONES:
    if p:
        arm_d.edit_bones[nm].parent = arm_d.edit_bones[p]
bpy.ops.object.mode_set(mode='OBJECT')
R = {nm: np.array(arm_d.bones[nm].matrix_local) for nm, *_ in BONES}

# game body on the rig
for bi, (hh, vin, gi, slot, ti) in enumerate(bats):
    th, T = texs[ti]; ih, iw = T.shape[:2]
    img = bpy.data.images.get('tex_%016X' % th)
    if img is None:
        img = bpy.data.images.new('tex_%016X' % th, iw, ih)
        rgba = T[::-1, :, [2, 1, 0, 3]].astype(np.float32) / 255.0; rgba[:, :, 3] = 1
        img.pixels.foreach_set(rgba.ravel()); img.pack()
    mat = bpy.data.materials.new('american_%d' % bi); mat.use_nodes = True
    tn = mat.node_tree.nodes.new('ShaderNodeTexImage'); tn.image = img
    mat.node_tree.links.new(tn.outputs['Color'], mat.node_tree.nodes['Principled BSDF'].inputs['Base Color'])
    p = vin[:, slot[0], :3].astype(float); uv = vin[:, slot[9], :2].astype(float)
    row = (vin[:, slot[4], 0] + 96.5).astype(int)
    me = bpy.data.meshes.new('American_low_%d' % bi); me.from_pydata(p.tolist(), [], gi.reshape(-1, 3).tolist()); me.update()
    uvl = me.uv_layers.new(name='UV'); lv = np.zeros(len(me.loops), int); me.loops.foreach_get('vertex_index', lv)
    luv = uv[lv].copy(); luv[:, 1] = 1 - luv[:, 1]; uvl.data.foreach_set('uv', luv.ravel())
    me.materials.append(mat)
    ob = bpy.data.objects.new(me.name, me); sc.collection.objects.link(ob); ob.parent = arm
    for r in sorted(set(row.tolist())):
        vg = ob.vertex_groups.get(VMAP[(bi, r)]) or ob.vertex_groups.new(name=VMAP[(bi, r)])
        vg.add(np.where(row == r)[0].tolist(), 1.0, 'REPLACE')
    ob.modifiers.new('rig', 'ARMATURE').object = arm

# animation: pose(armature space) = M @ R ; basis = R_c^-1 M_p^-1 M_c R_c (root: R^-1 M R)
act = bpy.data.actions.new('MP_recorded_all'); act.use_fake_user = True
def M4(m):
    o4 = np.eye(4); o4[:3] = m; return o4
frames = np.arange(1, ns + 1, dtype=float)
for nm, bi, r, p in BONES:
    Rc = R[nm]; Rci = np.linalg.inv(Rc)
    loc = np.zeros((ns, 3)); q = np.zeros((ns, 4)); sca = np.zeros((ns, 3))
    for i in range(ns):
        Mc = M4(pal[i, bi, r:r + 3])
        B = Rci @ (np.linalg.inv(M4(pal[i, BI[p][1], BI[p][2]:BI[p][2] + 3])) if p else np.eye(4)) @ Mc @ Rc
        l, qq, s = Matrix(B.tolist()).decompose()
        qv = np.array((qq.w, qq.x, qq.y, qq.z))
        if i and np.dot(q[i - 1], qv) < 0:
            qv = -qv
        loc[i] = l; q[i] = qv; sca[i] = s
    for path, vals in (('location', loc), ('rotation_quaternion', q), ('scale', sca)):
        for k in range(vals.shape[1]):
            fc = act.fcurves.new('pose.bones["%s"].%s' % (nm, path), index=k, action_group=nm)
            fc.keyframe_points.add(ns)
            co = np.empty(ns * 2); co[0::2] = frames; co[1::2] = vals[:, k]
            fc.keyframe_points.foreach_set('co', co); fc.keyframe_points.foreach_set('interpolation', [1] * ns); fc.update()
for pb in arm.pose.bones:
    pb.rotation_mode = 'QUATERNION'
ad = arm.animation_data_create(); ad.action = act
if hasattr(ad, 'action_suitable_slots') and ad.action_slot is None and len(ad.action_suitable_slots):
    ad.action_slot = ad.action_suitable_slots[0]
sp = np.hypot(feat[:, 0], feat[:, 1]); hd = feat[:, 2]
def lab(i):
    st = 'stand' if hd[i] > 1.4 else ('crouch' if hd[i] > 0.85 else 'prone')
    mv = 'still' if sp[i] < 0.3 else ('walk' if sp[i] < 2.6 else 'run')
    if mv != 'still':
        mv += '_back' if feat[i, 0] < -abs(feat[i, 1]) else ('_side' if abs(feat[i, 1]) > abs(feat[i, 0]) else '')
    return st + '_' + mv
labs = [lab(i) for i in range(ns)]; st = 0
for i in range(1, ns + 1):
    if i == ns or labs[i] != labs[st] or feat[i, 4] > 0.5:
        if i - st >= rate * 0.5:
            sc.timeline_markers.new(labs[st], frame=st + 1)
        st = i
sc.frame_start, sc.frame_end = 1, ns

# the new soldier, unrigged, own pose
LV = np.vstack([b[1][:, b[3][0], :3] for b in bats])
before = set(bpy.data.objects)
bpy.ops.import_scene.gltf(filepath=GLB)
new = [x for x in bpy.data.objects if x not in before]; names = [x.name for x in new]
meshes = [x for x in new if x.type == 'MESH']
bpy.ops.object.select_all(action='DESELECT')
for x in meshes:
    x.select_set(True)
bpy.context.view_layer.objects.active = meshes[0]
bpy.ops.object.parent_clear(type='CLEAR_KEEP_TRANSFORM')
bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
bpy.ops.object.join()
hi = bpy.context.view_layer.objects.active; hi.name = 'NewSoldier_unrigged'
for nm in names:
    x = bpy.data.objects.get(nm)
    if x is not None and x.name != hi.name:
        bpy.data.objects.remove(x)
HV = np.array([tuple(v.co) for v in hi.data.vertices])
s = (LV[:, 2].max() - LV[:, 2].min()) / (HV[:, 2].max() - HV[:, 2].min())
a = np.radians(TURN); Rz = np.array([[np.cos(a), -np.sin(a), 0], [np.sin(a), np.cos(a), 0], [0, 0, 1]])
P = (HV * s) @ Rz.T
P[:, 2] += LV[:, 2].min() - P[:, 2].min()
P[:, :2] += np.median(LV[:, :2], 0) - np.median(P[:, :2], 0)
hi.data.vertices.foreach_set('co', P.ravel()); hi.data.update()
sc.frame_set(1)
arm_d.pose_position = 'REST'                  # opens in the bind pose (A); Pose Position in the rig's data tab plays the recording
bpy.ops.wm.save_as_mainfile(filepath=DST)
print('saved', DST)
