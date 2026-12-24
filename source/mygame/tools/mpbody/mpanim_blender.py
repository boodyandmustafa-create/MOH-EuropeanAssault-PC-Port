# "C:\Program Files\Blender Foundation\Blender 4.5\blender.exe" -b -P mpanim_blender.py -- <soldier.hib> <mpanim.bin> <out.blend>
# The high-poly own body (soldier.hib) played by the multiplayer clips of mpanim.bin, one after the other, each clip twice,
# a timeline marker with its name at its start. Bones have identity rest; the pose matrix is the game's 3x4 palette itself.
import struct, sys
import numpy as np
import bpy
from mathutils import Matrix

argv = sys.argv[sys.argv.index('--') + 1:]
HIB, MPA, DST = argv[0], argv[1], argv[2]
NAMES = ['pelvis', 'spine', 'head', 'clavicle_L', 'upperarm_L', 'forearm_L', 'hand_L', 'clavicle_R', 'upperarm_R', 'forearm_R',
         'hand_R', 'thigh_L', 'calf_L', 'foot_L', 'toe_L', 'thigh_R', 'calf_R', 'foot_R', 'toe_R']
CLIPNAMES = ['stand idle', 'stand walk forward', 'stand walk back', 'stand jog forward', 'stand jog back', 'stand sprint forward',
             'crouch idle', 'crouch walk forward', 'crouch walk back', 'prone idle', 'prone crawl forward', 'prone crawl back',
             'prone crawl right', 'prone crawl left']

d = open(HIB, 'rb').read()
magic, nv, ni, nt, nb, ex, ey, ez, eb = struct.unpack_from('<4sIIII3fI', d, 0)
o = struct.calcsize('<4sIIII3fI') + nb * 8
for _ in range(nt):
    nlv, = struct.unpack_from('<I', d, o); o += 4
    dims = [struct.unpack_from('<II', d, o + 8 * k) for k in range(nlv)]; o += 8 * nlv
    o += sum(w * h * 4 for w, h in dims)
rec = np.frombuffer(d, dtype=[('p', '<f4', 3), ('n', '<f4', 3), ('uv', '<f4', 2), ('w', '<f4', 3), ('b', 'u1', 4)], count=nv, offset=o)
o += nv * 48
grp = np.frombuffer(d, np.uint32, nt * 4, o).reshape(nt, 4); o += nt * 16
o += ni // 3
idx = np.frombuffer(d, np.uint32, ni, o).astype(np.int64)
tris = []
for fi, fc, fv, vc in grp:
    tris.append(idx[fi:fi + fc].reshape(-1, 3) + fv)
tris = np.concatenate(tris)

bpy.ops.wm.read_factory_settings(use_empty=True)
sc = bpy.context.scene
sc.render.fps = 30
me = bpy.data.meshes.new('soldier_hi')
me.from_pydata(rec['p'].tolist(), [], tris.tolist())
me.update()
ob = bpy.data.objects.new('soldier_hi', me)
sc.collection.objects.link(ob)

ad = bpy.data.armatures.new('mp_rig')
ad.display_type = 'STICK'
arm = bpy.data.objects.new('mp_rig', ad)
sc.collection.objects.link(arm)
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode='EDIT')
for n in NAMES:
    eb_ = ad.edit_bones.new(n)
    eb_.head = (0, 0, 0)
    eb_.tail = (0, 0.05, 0)
bpy.ops.object.mode_set(mode='OBJECT')
vg = [ob.vertex_groups.new(name=n) for n in NAMES]
for i in range(nv):
    for j in range(3):
        w = float(rec['w'][i][j])
        if w > 0:
            vg[rec['b'][i][j]].add([i], w, 'REPLACE')
md = ob.modifiers.new('arm', 'ARMATURE')
md.object = arm
ob.parent = arm

m = open(MPA, 'rb').read()
_, nclip, nbone = struct.unpack_from('<4sII', m, 0)
o = 12
act = bpy.data.actions.new('mp_clips')
arm.animation_data_create()
arm.animation_data.action = act
frame = 1
for c in range(nclip):
    stance, dr, speed, n, rate = struct.unpack_from('<IIfIf', m, o); o += 20
    F = np.frombuffer(m, np.float32, n * nbone * 12, o).reshape(n, nbone, 3, 4); o += n * nbone * 48
    mk = sc.timeline_markers.new('%s (%.2f m/s)' % (CLIPNAMES[c] if c < len(CLIPNAMES) else 'clip %d' % c, speed), frame=frame)
    for rep in range(2):
        for k in range(n):
            for b, pb in enumerate(arm.pose.bones):
                M = np.eye(4)
                M[:3] = F[k, b]
                pb.matrix_basis = Matrix(M.tolist())
                pb.keyframe_insert('location', frame=frame)
                pb.keyframe_insert('rotation_quaternion', frame=frame)
                pb.keyframe_insert('scale', frame=frame)
            frame += 1
sc.frame_start, sc.frame_end = 1, frame - 1
cam = bpy.data.objects.new('cam', bpy.data.cameras.new('cam'))
sc.collection.objects.link(cam)
cam.location = (2.6, 2.6, 1.4)
cam.rotation_euler = (np.radians(78), 0, np.radians(135))
sc.camera = cam
bpy.ops.wm.save_as_mainfile(filepath=DST)
print('saved', DST, 'frames', frame - 1)
