# "C:\Program Files\Blender Foundation\Blender 4.5\blender.exe" -b -P to_blender.py -- <body.bin> <out.blend> [render_dir]
# Opens the co-op / first-person body (the multiplayer American soldier recorded from the game, build_body.py) in Blender:
#   - one mesh per batch (body, belt, head) with the game texture, rigid skin = one vertex group per palette bone, weight 1;
#   - one armature, bones with identity rest (the game's palette rows are model->object matrices, so pose = the matrix itself);
#   - one action with EVERY recorded sample at 30 fps, timeline markers named by what the soldier does (stand/crouch/prone + still/walk/run).
import os, struct, sys
import numpy as np
import bpy
from mathutils import Matrix

argv = sys.argv[sys.argv.index('--') + 1:]
SRC, DST = os.path.abspath(argv[0]), os.path.abspath(argv[1])
RDIR = os.path.abspath(argv[2]) if len(argv) > 2 else None

d = open(SRC, 'rb').read()
o = 0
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
pal = np.frombuffer(d, np.float32, ns * nb * nrows * 4, o).reshape(ns, nb, nrows, 4); o += ns * nb * nrows * 16
print('body.bin: %d batches, %d textures, %d samples (%.0f s at %g/s)' % (nb, nt, ns, ns / rate, rate))

bpy.ops.wm.read_factory_settings(use_empty=True)
sc = bpy.context.scene
sc.render.fps = int(rate)

# ---- bones: (batch, row) used by vertices; a row of a small batch that always carries the same matrix as a body row = that bone
used = []
for bi, (hh, vin, gi, slot, ti) in enumerate(bats):
    rows = sorted(set((vin[:, slot[4], 0] + 96.5).astype(int).tolist()))
    used.append(rows)
NAMES = {0: 'pelvis', 4: 'chest', 8: 'neck_head'}
bone_of = {}
bones = []                                     # (name, batch, row)
for r in used[0]:
    nm = NAMES.get(r, 'b0_r%02d' % r)
    bone_of[(0, r)] = nm
    bones.append((nm, 0, r))
step = max(1, ns // 200)
for bi in range(1, nb):
    for r in used[bi]:
        a = pal[::step, bi, r:r + 3]
        hit = None
        for (nm, b0, r0) in bones:
            if b0 == 0 and np.abs(pal[::step, 0, r0:r0 + 3] - a).max() < 1e-3:
                hit = nm
                break
        if hit is None:
            hit = 'b%d_r%02d' % (bi, r)
            bones.append((hit, bi, r))
        bone_of[(bi, r)] = hit
print('bones:', len(bones), [b[0] for b in bones])

arm_d = bpy.data.armatures.new('MP_soldier_rig')
arm_d.display_type = 'STICK'
arm = bpy.data.objects.new('MP_soldier_rig', arm_d)
sc.collection.objects.link(arm)
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode='EDIT')
for nm, bi, r in bones:
    eb = arm_d.edit_bones.new(nm)
    eb.head = (0, 0, 0)
    eb.tail = (0, 0.08, 0)                      # identity rest matrix (head at origin, along +Y, roll 0)
    eb.roll = 0
bpy.ops.object.mode_set(mode='OBJECT')
arm.show_in_front = True

# ---- meshes
for bi, (hh, vin, gi, slot, ti) in enumerate(bats):
    th, T = texs[ti]
    ih, iw = T.shape[:2]
    img = bpy.data.images.get('tex_%016X' % th)
    if img is None:
        img = bpy.data.images.new('tex_%016X' % th, iw, ih, alpha=True)
        rgba = T[::-1, :, [2, 1, 0, 3]].astype(np.float32) / 255.0      # BGRA top-down -> RGBA bottom-up
        rgba[:, :, 3] = 1.0
        img.pixels.foreach_set(rgba.ravel())
        img.pack()
    mat = bpy.data.materials.new('mat_%d' % bi)
    mat.use_nodes = True
    nodes = mat.node_tree.nodes
    tn = nodes.new('ShaderNodeTexImage'); tn.image = img
    bsdf = nodes['Principled BSDF']
    mat.node_tree.links.new(tn.outputs['Color'], bsdf.inputs['Base Color'])
    p = vin[:, slot[0], :3].astype(float)
    uv = vin[:, slot[9], :2].astype(float)
    row = (vin[:, slot[4], 0] + 96.5).astype(int)
    tris = gi.reshape(-1, 3).tolist()
    me = bpy.data.meshes.new('batch%d_%08X' % (bi, hh >> 32))
    me.from_pydata(p.tolist(), [], tris)
    me.update()
    uvl = me.uv_layers.new(name='UV')
    loops_v = np.zeros(len(me.loops), int)
    me.loops.foreach_get('vertex_index', loops_v)
    luv = uv[loops_v].copy(); luv[:, 1] = 1.0 - luv[:, 1]
    uvl.data.foreach_set('uv', luv.ravel())
    me.materials.append(mat)
    ob = bpy.data.objects.new(me.name, me)
    sc.collection.objects.link(ob)
    ob.parent = arm
    for r in used[bi]:
        vg = ob.vertex_groups.get(bone_of[(bi, r)]) or ob.vertex_groups.new(name=bone_of[(bi, r)])
        vg.add(np.where(row == r)[0].tolist(), 1.0, 'REPLACE')
    md = ob.modifiers.new('rig', 'ARMATURE'); md.object = arm
    print('mesh %s: %d verts %d tris, bones %s' % (me.name, len(p), len(tris), [bone_of[(bi, r)] for r in used[bi]]))

# ---- animation: every sample, pose matrix = palette 3x4 rows (object space)
act = bpy.data.actions.new('MP_recorded_all')
act.use_fake_user = True
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode='POSE')
for nm, bi, r in bones:
    pb = arm.pose.bones[nm]
    pb.rotation_mode = 'QUATERNION'
    P = pal[:, bi, r:r + 3]                           # ns x 3 x 4
    locs = np.zeros((ns, 3)); quats = np.zeros((ns, 4)); scl = np.zeros((ns, 3))
    for i in range(ns):
        M = Matrix(((*P[i, 0],), (*P[i, 1],), (*P[i, 2],), (0, 0, 0, 1)))
        l, q, s = M.decompose()
        if i and np.dot(quats[i - 1], (q.w, q.x, q.y, q.z)) < 0:
            q.negate()
        locs[i] = l; quats[i] = (q.w, q.x, q.y, q.z); scl[i] = s
    frames = np.arange(1, ns + 1, dtype=float)
    for path, vals in (('location', locs), ('rotation_quaternion', quats), ('scale', scl)):
        for k in range(vals.shape[1]):
            fc = act.fcurves.new('pose.bones["%s"].%s' % (nm, path), index=k, action_group=nm)
            fc.keyframe_points.add(ns)
            co = np.empty(ns * 2); co[0::2] = frames; co[1::2] = vals[:, k]
            fc.keyframe_points.foreach_set('co', co)
            fc.keyframe_points.foreach_set('interpolation', [1] * ns)   # LINEAR
            fc.update()
bpy.ops.object.mode_set(mode='OBJECT')
ad = arm.animation_data_create()
ad.action = act
if hasattr(ad, 'action_suitable_slots') and ad.action_slot is None and len(ad.action_suitable_slots):
    ad.action_slot = ad.action_suitable_slots[0]
print('action assigned:', ad.action.name, getattr(ad, 'action_slot', None))

# ---- markers: what the soldier does (stance from head height, speed class), pieces >= 0.5 s
sp = np.hypot(feat[:, 0], feat[:, 1]); head = feat[:, 2]; seg = feat[:, 4] > 0.5
def lab(i):
    st = 'stand' if head[i] > 1.4 else ('crouch' if head[i] > 0.85 else 'prone')
    mv = 'still' if sp[i] < 0.3 else ('walk' if sp[i] < 2.6 else 'run')
    if mv != 'still':
        mv += '_back' if feat[i, 0] < -abs(feat[i, 1]) else ('_side' if abs(feat[i, 1]) > abs(feat[i, 0]) else '')
    return st + '_' + mv
labs = [lab(i) for i in range(ns)]
start = 0; summary = {}
for i in range(1, ns + 1):
    if i == ns or labs[i] != labs[start] or seg[i]:
        if i - start >= rate * 0.5:
            sc.timeline_markers.new('%s%s' % ('|' if seg[start] else '', labs[start]), frame=start + 1)
            summary[labs[start]] = summary.get(labs[start], 0) + (i - start)
        start = i
print('markers:', len(sc.timeline_markers))
for k in sorted(summary):
    print('  %-20s %6.1f s' % (k, summary[k] / rate))
sc.frame_start = 1; sc.frame_end = ns; sc.frame_set(1)

if RDIR:                                        # quick check pictures of some frames
    os.makedirs(RDIR, exist_ok=True)
    cam_d = bpy.data.cameras.new('cam'); cam_d.type = 'ORTHO'; cam_d.ortho_scale = 2.4
    cam = bpy.data.objects.new('cam', cam_d); sc.collection.objects.link(cam); sc.camera = cam
    cam.location = (3.5, 0, 0.9); cam.rotation_euler = (1.5708, 0, 1.5708)
    sc.render.engine = 'BLENDER_WORKBENCH'; sc.display.shading.color_type = 'TEXTURE'
    sc.render.resolution_x = 360; sc.render.resolution_y = 480
    want = {}
    for k in ('stand_still', 'stand_walk', 'stand_run', 'crouch_walk', 'prone_still', 'prone_walk'):
        idx = [i for i in range(ns) if labs[i] == k]
        if idx:
            want[k] = idx[len(idx) // 2] + 1
    for k, f in want.items():
        sc.frame_set(f)
        sc.render.filepath = os.path.join(RDIR, '%s_f%05d.png' % (k, f))
        bpy.ops.render.render(write_still=True)
    bpy.data.objects.remove(cam)

bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(DST))
print('saved', DST)
