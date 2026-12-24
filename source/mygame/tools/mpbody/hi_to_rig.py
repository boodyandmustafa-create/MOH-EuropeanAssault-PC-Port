# "C:\Program Files\Blender Foundation\Blender 4.5\blender.exe" -b <MP_american_anims.blend> -P hi_to_rig.py -- <model.glb> <out.blend> [render_dir]
# Puts a high-detail soldier (no bones of its own) on the multiplayer soldier's rig made by to_blender.py, so it plays the
# recorded game animations:
#   1. import, join all parts, scale to the game body's height, stand it on the same feet, try 4 turns and keep the one whose
#      surface lies nearest the game body (rest pose of both = standing, arms down);
#   2. weights: per high vertex the 8 nearest game-body vertices (rest pose) vote for their bone by 1/distance^2,
#      the best 3 bones kept and normalised (smooth joints instead of the game's one-bone-per-vertex).
import os, sys
import numpy as np
import bpy
from mathutils import Matrix, kdtree

argv = sys.argv[sys.argv.index('--') + 1:]
GLB, DST = os.path.abspath(argv[0]), os.path.abspath(argv[1])
RDIR = os.path.abspath(argv[2]) if len(argv) > 2 else None
sc = bpy.context.scene
arm = bpy.data.objects['MP_soldier_rig']
low = [o for o in bpy.data.objects if o.type == 'MESH' and o.parent == arm]

# game body rest vertices + their bone
LV, LB = [], []
for o in low:
    me = o.data
    gname = {g.index: g.name for g in o.vertex_groups}
    for v in me.vertices:
        LV.append(tuple(v.co))
        LB.append(gname[v.groups[0].group] if len(v.groups) else 'pelvis')
LV = np.array(LV)
print('game body rest: %d verts, height %.3f m, feet z %.3f' % (len(LV), LV[:, 2].max() - LV[:, 2].min(), LV[:, 2].min()))

before = set(bpy.data.objects)
bpy.ops.import_scene.gltf(filepath=GLB)
new = [o for o in bpy.data.objects if o not in before]
meshes = [o for o in new if o.type == 'MESH']
new_names = [o.name for o in new]
bpy.ops.object.select_all(action='DESELECT')
for o in meshes:
    o.select_set(True)
bpy.context.view_layer.objects.active = meshes[0]
bpy.ops.object.parent_clear(type='CLEAR_KEEP_TRANSFORM')
bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
bpy.ops.object.join()
hi = bpy.context.view_layer.objects.active
hi.name = 'hi_soldier'
for nm in new_names:
    o = bpy.data.objects.get(nm)
    if o is not None and o.name != hi.name:
        bpy.data.objects.remove(o)
HV = np.array([tuple(v.co) for v in hi.data.vertices])

# scale + feet + centre, then best of 4 turns
s = (LV[:, 2].max() - LV[:, 2].min()) / (HV[:, 2].max() - HV[:, 2].min())
lc = np.array([np.median(LV[:, 0]), np.median(LV[:, 1])])
best = None
kd = kdtree.KDTree(len(LV))
for i, p in enumerate(LV):
    kd.insert(p, i)
kd.balance()
for k in range(4):
    a = k * np.pi / 2
    R = np.array([[np.cos(a), -np.sin(a), 0], [np.sin(a), np.cos(a), 0], [0, 0, 1]])
    P = (HV * s) @ R.T
    P[:, 2] += LV[:, 2].min() - P[:, 2].min()
    P[:, :2] += lc - np.array([np.median(P[:, 0]), np.median(P[:, 1])])
    smp = P[::max(1, len(P) // 3000)]
    err = np.mean([kd.find(p)[2] for p in smp])
    print('turn %3d deg: mean distance to game body %.4f m' % (k * 90, err))
    if best is None or err < best[0]:
        best = (err, k, P)
err, k, P = best
TURN = os.environ.get('HI_TURN')            # the distance test cannot tell front from back well (0 / 180 nearly equal): force it
if TURN is not None:
    a = np.radians(float(TURN)); k = int(float(TURN)) // 90
    R = np.array([[np.cos(a), -np.sin(a), 0], [np.sin(a), np.cos(a), 0], [0, 0, 1]])
    P = (HV * s) @ R.T
    P[:, 2] += LV[:, 2].min() - P[:, 2].min()
    P[:, :2] += lc - np.array([np.median(P[:, 0]), np.median(P[:, 1])])
print('chosen turn %d deg, scale %.5f' % (k * 90, s))
hi.data.vertices.foreach_set('co', P.ravel())
hi.data.update()

# weights
names = sorted(set(LB))
for nm in names:
    hi.vertex_groups.new(name=nm)
for i, p in enumerate(P):
    votes = {}
    for (co, j, dist) in kd.find_n(p, 8):
        votes[LB[j]] = votes.get(LB[j], 0.0) + 1.0 / (dist * dist + 1e-6)
    top = sorted(votes.items(), key=lambda q: -q[1])[:3]
    tot = sum(w for _, w in top)
    for nm, w in top:
        hi.vertex_groups[nm].add([i], w / tot, 'REPLACE')
hi.parent = arm
md = hi.modifiers.new('rig', 'ARMATURE'); md.object = arm
for o in low:                                 # the game body stays in the file, hidden (eye icon in the outliner)
    o.hide_set(True); o.hide_render = True
print('hi soldier: %d verts %d faces, bones %d' % (len(hi.data.vertices), len(hi.data.polygons), len(names)))

if RDIR:
    os.makedirs(RDIR, exist_ok=True)
    cam_d = bpy.data.cameras.new('cam'); cam_d.type = 'ORTHO'; cam_d.ortho_scale = 2.4
    cam = bpy.data.objects.new('cam', cam_d); sc.collection.objects.link(cam); sc.camera = cam
    cam.location = (3.5, 0, 0.9); cam.rotation_euler = (1.5708, 0, 1.5708)
    sc.render.engine = 'BLENDER_WORKBENCH'; sc.display.shading.color_type = 'TEXTURE'
    sc.render.resolution_x = 360; sc.render.resolution_y = 480
    for f in (2996, 3946, 3723, 4672, 1240, 4740):
        sc.frame_set(f)
        sc.render.filepath = os.path.join(RDIR, 'hi_f%05d.png' % f)
        bpy.ops.render.render(write_still=True)
    bpy.data.objects.remove(cam)
sc.frame_set(1)
bpy.ops.wm.save_as_mainfile(filepath=DST)
print('saved', DST)
