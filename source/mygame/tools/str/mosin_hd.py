import bpy,numpy as np
from pathlib import Path
root=Path(__file__).resolve().parents[2]
src=root.parent.parent/'mosin-nagant-4-variation'
folder=root/'mods/recomp/MNVP_HD'
folder.mkdir(exist_ok=True)
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.fbx(filepath=str(next(src.rglob('*.fbx'))),use_anim=False)
bpy.context.view_layer.update()
meshes=[o for o in bpy.context.scene.objects if o.type=='MESH']
for i,o in enumerate(meshes):
    p=np.array([tuple(o.matrix_world@v.co) for v in o.data.vertices])
    print(i,o.name,len(p),[m.name for m in o.data.materials],p.min(0).round(3),p.max(0).round(3))
import bmesh
o=meshes[3]
bm=bmesh.new()
bm.from_mesh(o.data)
bm.transform(o.matrix_world)
groups=[]
for v in bm.verts:
    if v.tag:continue
    g=[v]
    v.tag=True
    for a in g:
        for e in a.link_edges:
            u=e.other_vert(a)
            if not u.tag:
                u.tag=True
                g.append(u)
    p=np.array([u.co[:] for u in g])
    groups.append([u.index for u in g])
    if len(g)>45 or (p[:,1].min()>-.45 and p[:,1].max()<.05):
        print('P',len(groups)-1,len(g),g[0].link_faces[0].material_index,p.min(0).round(3),p.max(0).round(3))
bm.free()
o.vertex_groups.new(name='bolt').add(groups[3]+groups[4],1,'REPLACE')
dec=o.modifiers.new('Game','DECIMATE')
dec.ratio=.56
dec.use_collapse_triangulate=True
ev=o.evaluated_get(bpy.context.evaluated_depsgraph_get())
mesh=ev.to_mesh()
mesh.calc_loop_triangles()
world=np.array(o.matrix_world)
xyz=np.array([v.co[:] for v in mesh.vertices])@world[:3,:3].T+world[:3,3]
x,y,z=xyz.T
pos=np.column_stack((-(x+.1697),np.interp(y,[-.662,.2,.574],[.892,.104,-.31]),z+.204))
norm=np.array([n.vector[:] for n in mesh.corner_normals])@np.linalg.inv(world[:3,:3])
norm[:,:2]*=-1
norm/=np.maximum(np.linalg.norm(norm,axis=1,keepdims=True),1e-9)
uv=np.array([v.uv[:] for v in mesh.uv_layers.active.data])
uv[:,1]=1-uv[:,1]
vid=np.array([v.vertex_index for v in mesh.loops])
bolt=[any(g.group==o.vertex_groups['bolt'].index and g.weight>.5 for g in v.groups) for v in mesh.vertices]
pieces=[[],[],[]]
for t in mesh.loop_triangles:
    i=0 if bolt[t.vertices[0]] else 1 if t.material_index else 2
    pieces[i].extend(t.loops)
for i,ix in enumerate(pieces):
    a=np.column_stack((pos[vid[ix]],uv[ix],norm[ix],np.zeros(len(ix))))
    print('PART',i,len(a)//3,a[:,:3].min(0),a[:,:3].max(0))
    a.astype('<f4').tofile(folder/f'mesh{i}.raw')
