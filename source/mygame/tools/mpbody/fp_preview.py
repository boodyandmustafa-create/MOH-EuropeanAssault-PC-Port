# Run INSIDE the open Blender (Python console): exec(open(r'...\fp_preview.py').read())
# First-person look of NewSoldier: hides the head (Mask modifier, head bone weight > 0.5, toggle with the eye icon of the
# modifier) and adds FP_camera: at the eyes, 0.10 m ahead (game draws the body a little behind the eye), eye follows
# the head bone (crouch / prone), x/y stay over the rig root like the game camera; pitch = FP_pitch_deg (custom prop on the
# camera, also just rotate it). Near clip 0.28 m = the game's near filter. FOV 90 horizontal, 16:9.
import bpy, math
import numpy as np

rig = bpy.data.objects['American_rig']
hi = bpy.data.objects['NewSoldier_unrigged']
FWD = 0.05        # eye point ahead of the face (m)
EYE_MODE = True   # True: camera rides the eyes; False: game way (pelvis + BACK, eye height)
EYE_BACK = -0.10  # eye mode: camera this far ahead (+) / behind (-) the eyes; -0.10 shows shoulder + chest + boots
BACK = 0.18       # camera ahead of the pelvis = game RECOMP_FP_BACK
PITCH = 75.0      # degrees down

# 1. hide head
for m in list(hi.modifiers):
    if m.name == 'FP_hide_head':
        hi.modifiers.remove(m)
mk = hi.modifiers.new('FP_hide_head', 'MASK')
mk.vertex_group = 'head'
mk.invert_vertex_group = True
mk.threshold = 0.5
# arms + hands too: in the game the gun and its own arms are drawn by the game (toggle FP_hide_arms to compare)
for m in list(hi.modifiers):
    if m.name == 'FP_hide_arms':
        hi.modifiers.remove(m)
if 'FP_arms' in hi.vertex_groups:
    hi.vertex_groups.remove(hi.vertex_groups['FP_arms'])
ARMS = {hi.vertex_groups[n].index for n in ('upperarm_L', 'forearm_L', 'hand_L', 'upperarm_R', 'forearm_R', 'hand_R')
        if n in hi.vertex_groups}
ga = hi.vertex_groups.new(name='FP_arms')
for v in hi.data.vertices:
    w = sum(g.weight for g in v.groups if g.group in ARMS)
    if w > 0:
        ga.add([v.index], min(w, 1.0), 'REPLACE')
ma = hi.modifiers.new('FP_hide_arms', 'MASK')
ma.vertex_group = 'FP_arms'
ma.invert_vertex_group = True
ma.threshold = 0.5

# 2. eyes in rest pose (rig space): front of the head, middle height of the head part
gi = hi.vertex_groups['head'].index
to_rig = rig.matrix_world.inverted() @ hi.matrix_world
P = []
for v in hi.data.vertices:
    for g in v.groups:
        if g.group == gi and g.weight > 0.5:
            P.append((to_rig @ v.co)[:])
P = np.array(P)
zlo, zhi = np.percentile(P[:, 2], 5), P[:, 2].max()
eye_z = zlo + 0.45 * (zhi - zlo)
eye_y = np.percentile(P[:, 1], 95) - 0.03
hb = rig.data.bones['head'].head_local
print('head part z %.2f..%.2f  eye z %.2f  y %.2f  head bone z %.2f' % (zlo, zhi, eye_z, eye_y, hb.z))

# 3. camera
old = bpy.data.objects.get('FP_camera')
if old:
    bpy.data.objects.remove(old, do_unlink=True)
cd = bpy.data.cameras.new('FP_camera')
cd.sensor_fit = 'HORIZONTAL'
cd.angle = math.radians(100)
cd.clip_start = 0.05
cd.clip_end = 100
from mathutils import Matrix, Vector
old = bpy.data.objects.get('FP_eyes')
if old:
    bpy.data.objects.remove(old, do_unlink=True)
eyes = bpy.data.objects.new('FP_eyes', None)          # point between the eyes, rides the head bone
eyes.empty_display_size = 0.05
bpy.context.scene.collection.objects.link(eyes)
keep = rig.data.pose_position
rig.data.pose_position = 'REST'; bpy.context.view_layer.update()
eyes.parent = rig; eyes.parent_type = 'BONE'; eyes.parent_bone = 'head'
eyes.matrix_world = rig.matrix_world @ Matrix.Translation(Vector((0.0, eye_y + FWD, eye_z)))
rig.data.pose_position = keep; bpy.context.view_layer.update()
cam = bpy.data.objects.new('FP_camera', cd)
bpy.context.scene.collection.objects.link(cam)
cam.rotation_euler = (math.radians(90 - PITCH), 0, 0)  # own pitch, does not nod with the head
# like the game: camera x/y = pelvis + BACK ahead (the game puts the body BACK m behind the camera), height = the eyes
cam.location = (0.0, BACK, 0.0)
c = cam.constraints.new('COPY_LOCATION')
c.target = rig; c.subtarget = 'pelvis'
c.use_z = False; c.use_offset = True
c2 = cam.constraints.new('COPY_LOCATION')
c2.target = eyes
c2.use_x = c2.use_y = EYE_MODE
c.mute = EYE_MODE          # constraint 1 = game way (pelvis + BACK), muted in eye mode
if EYE_MODE:
    cam.location = (0.0, EYE_BACK, 0.0)   # a little behind the eyes (inside the head, which is hidden)
    c2.use_offset = True
cam['FP_pitch_deg'] = PITCH
sc = bpy.context.scene
sc.camera = cam
sc.render.resolution_x, sc.render.resolution_y = 1280, 720

# 4. viewport through the camera (live Blender only)
try:
    for area in [a for scr in bpy.data.screens for a in scr.areas]:
        if area.type == 'VIEW_3D':
            area.spaces[0].region_3d.view_perspective = 'CAMERA'
            area.spaces[0].shading.type = 'MATERIAL'
            area.spaces[0].overlay.show_bones = False
            area.spaces[0].shading.show_backface_culling = True
except Exception:
    pass
print('FP preview ready: modifier FP_hide_head, camera FP_camera (pitch %.0f deg down)' % PITCH)
