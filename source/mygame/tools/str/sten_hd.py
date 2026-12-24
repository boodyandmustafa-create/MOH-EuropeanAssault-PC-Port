import bpy, numpy as np
from pathlib import Path
folder=Path(__file__).resolve().parents[2]/'mods/recomp/sten mk2'
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.fbx(filepath=str(folder/'source/Sten_Gun_4K.fbx'),use_anim=False)
bpy.context.view_layer.update()
pieces=[[],[],[]]
for o in bpy.context.scene.objects:
    if o.type!='MESH': continue
    mesh=o.data
    mesh.calc_loop_triangles()
    m=['gun_metal','chamber_metal','spring_metal'].index(mesh.materials[0].name)
    joint=int(o.name in ('magazine_low','magazine_end_low','chamber_low','pin_low'))
    if o.name=='magazine_clip_low': joint=2
    world=np.array(o.matrix_world)
    coords=np.array([v.co[:] for v in mesh.vertices])@world[:3,:3].T+world[:3,3]
    x,y,z=coords.T
    # Preserve the original grip, side magazine, sights and muzzle.
    fwd=np.interp(x,[-.362,-.105,-.064,.18,.393],[-.263,.019,.051,.266,.626])
    pos=np.column_stack((-(y+.00315)*1.28,fwd,(z-.4431)*1.02+.05545))
    normals=np.array([n.vector[:] for n in mesh.corner_normals])@np.linalg.inv(world[:3,:3])
    stretch=np.interp(x,[-.362,-.105,-.064,.18,.393],[1.1,.85,.88,1.25,1.69])
    vid=np.array([v.vertex_index for v in mesh.loops])
    normals=np.column_stack((-normals[:,1]/1.28,normals[:,0]/stretch[vid],normals[:,2]/1.02))
    normals/=np.maximum(np.linalg.norm(normals,axis=1,keepdims=True),1e-8)
    uv=np.array([v.uv[:] for v in mesh.uv_layers.active.data])
    uv[:,1]=1-uv[:,1]
    ix=np.array([t.loops[:] for t in mesh.loop_triangles]).reshape(-1)
    pieces[m].append(np.column_stack((pos[vid[ix]],uv[ix],normals[ix],np.full(len(ix),joint))))
for i,parts in enumerate(pieces):
    a=np.concatenate(parts).astype('<f4')
    print('Sten',i,len(a)//3,a[:,:3].min(0),a[:,:3].max(0))
    a.tofile(folder/f'mesh{i}.raw')
