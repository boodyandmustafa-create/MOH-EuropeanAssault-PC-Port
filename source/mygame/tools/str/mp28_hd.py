import bpy
from pathlib import Path
import numpy as np
from mathutils import Vector

root = Path(__file__).resolve().parents[2]
folder = root/'mods/recomp/MP28_HD'
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.fbx(filepath=str(folder/'source/MP-28.fbx'), use_anim=False)
bpy.context.view_layer.update()
meshes = [o for o in bpy.context.scene.objects if o.type=='MESH']
print('SOURCE', len(meshes), sum(len(o.data.polygons) for o in meshes))
for o in meshes[:35]:
    corners = np.array([o.matrix_world @ Vector(c) for c in o.bound_box])
    print('PART',o.name,len(o.data.polygons),corners.min(0).round(4),corners.max(0).round(4), [m.name for m in o.data.materials])
body = max(meshes,key=lambda o:len(o.data.polygons))
import bmesh
bm=bmesh.new()
bm.from_mesh(body.data)
bm.transform(body.matrix_world)
groups=[]
for v in bm.verts:
    if v.tag: continue
    group=[v]
    v.tag=True
    for w in group:
        for e in w.link_edges:
            u=e.other_vert(w)
            if not u.tag:
                u.tag=True
                group.append(u)
    co=np.array([tuple(u.co) for u in group])
    groups.append((group,co.min(0),co.max(0)))
trigger, = [g for g,lo,hi in groups if -0.123<lo[0]<-0.119 and hi[2]<-0.02]
body.vertex_groups.new(name='JO_trigger').add([v.index for v in trigger],1,'REPLACE')
bm.free()
materials=['Dark Steel','Steel','Wood']
for name in materials:
    mat=bpy.data.materials[name]
    mat.use_nodes=True
    nodes=mat.node_tree.nodes
    nodes.clear()
    bs=nodes.new('ShaderNodeBsdfPrincipled')
    out=nodes.new('ShaderNodeOutputMaterial')
    out.location=(380,0)
    links=mat.node_tree.links
    links.new(bs.outputs[0],out.inputs[0])
    for k,channel in enumerate(('Base_color','Roughness','Metallic','Normal')):
        path=folder/'textures'/(name.replace(' ','_')+'_'+channel+'.png')
        if not path.exists(): continue
        img=nodes.new('ShaderNodeTexImage')
        img.image=bpy.data.images.load(str(path),check_existing=True)
        img.location=(-720,420-k*330)
        if k: img.image.colorspace_settings.name='Non-Color'
        else: nodes.active=img
        output=img.outputs[0]
        if k==3:
            norm=nodes.new('ShaderNodeNormalMap')
            norm.location=(-340,-540)
            links.new(output,norm.inputs['Color'])
            output=norm.outputs[0]
        links.new(output,bs.inputs['Base Color' if k==0 else channel])
    nodes.active=next(n for n in nodes if n.type=='TEX_IMAGE' and 'Base_color' in n.image.name)

from mathutils import Matrix
align=Matrix(((0,-.795,0,-.00807),(.78,0,0,.103),(0,0,.78,.0378),(0,0,0,1)))
names={'Circle':'JO_bolt','Cube.005':'JO_mag','Circle.001':'character_root'}
for o in meshes:
    mat=align @ o.matrix_world
    o.parent=None
    o.matrix_world=Matrix.Identity(4)
    o.data.transform(mat)
    o.name=names[o.name]
    o.vertex_groups.new(name=o.name).add([v.index for v in o.data.vertices if not v.groups],1,'REPLACE')
    o.select_set(False)
body.select_set(True)
bpy.context.view_layer.objects.active=body
for area in bpy.context.screen.areas:
    if area.type=='VIEW_3D':
        space=area.spaces.active
        space.shading.type='SOLID'
        space.shading.color_type='TEXTURE'
        space.overlay.show_overlays=False
        space.region_3d.view_location=(0,.079,.025)
        space.region_3d.view_distance=1.04
        space.region_3d.view_rotation=Vector((1,.45,-.38)).to_track_quat('-Z','Y')
        space.region_3d.view_perspective='ORTHO'
bpy.context.preferences.filepaths.save_version=0
bpy.ops.wm.save_as_mainfile(filepath=str(folder/'MP28_HD.blend'),relative_remap=True)
deps=bpy.context.evaluated_depsgraph_get()
pieces=[]
for o in meshes:
    if o.name!='JO_mag':
        dec=o.modifiers.new('Game resolution','DECIMATE')
        dec.ratio=.065 if o==body else .12
        dec.use_collapse_triangulate=True
    deps.update()
    ev=o.evaluated_get(deps)
    mesh=ev.to_mesh()
    mesh.calc_loop_triangles()
    bones=['character_root','JO_mag','JO_bolt','JO_trigger']
    joint=np.array([bones.index(o.vertex_groups[max(v.groups,key=lambda g:g.weight).group].name) for v in mesh.vertices])
    pos=np.array([v.co[:] for v in mesh.vertices])
    normals=np.array([n.vector[:] for n in mesh.corner_normals])
    uv=np.array([v.uv[:] for v in mesh.uv_layers.active.data])
    uv[:,1]=1-uv[:,1]
    vid=np.array([v.vertex_index for v in mesh.loops])
    corners=np.array([t.loops[:] for t in mesh.loop_triangles])
    mats=np.array([materials.index(mesh.materials[t.material_index].name) for t in mesh.loop_triangles])
    for m in set(mats):
        ix=corners[mats==m].reshape(-1)
        pieces.append((m,np.column_stack((pos[vid[ix]],uv[ix],normals[ix],joint[vid[ix]]))))
    ev.to_mesh_clear()
for m in range(3):
    a=np.concatenate([v for k,v in pieces if k==m]).astype('<f4')
    assert np.isfinite(a).all()
    print('RESULT',m,len(a)//3,np.unique(a[:,8],return_counts=True),a[:,:3].min(0),a[:,:3].max(0))
    a.tofile(folder/f'mesh{m}.raw')
