"""Pack Blender's MP28 exports for the weapon pass and pickup renderer."""
from pathlib import Path
from shutil import copyfile
import json
import struct
import numpy as np
from PIL import Image

root=Path(__file__).resolve().parents[2]
folder=root/'mods/recomp/MP28_HD'
data=root/'tools/mpbody/hold_editor/data'
w=next(w for w in json.loads((data/'scene.json').read_text())['weapons'] if w['name']=='MP28')
old=np.fromfile(data/'MP28.bin','<f4',count=w['nv']*8).reshape(-1,8)
out=bytearray(b'MP28HD01')
ground=[]
for i,name in enumerate(('Dark_Steel','Steel','Wood')):
    a=np.fromfile(folder/f'mesh{i}.raw','<f4').reshape(-1,9)
    assert np.isfinite(a).all() and len(a)%3==0
    t=a.reshape(-1,3,9)
    # Match the native triangle winding in weapon coordinates.
    cross=np.cross(t[:,1,:3]-t[:,0,:3],t[:,2,:3]-t[:,0,:3])
    if (cross*t[:,0,5:8]).sum()>0:
        t=t[:,[0,2,1]]
    v,idx=np.unique(t.reshape(-1,9),axis=0,return_inverse=True)
    texture=Image.open(folder/'textures'/(name+'_Base_color.png')).convert('RGB')
    side=min((1024,2048,1024)[i],texture.width)
    assert side&(side-1)==0
    texture=texture.resize((side,side),Image.Resampling.LANCZOS)
    print(name,len(v),len(idx),side)
    out.extend(struct.pack('<3I',len(v),len(idx),side))
    out.extend(v.astype('<f4').tobytes())
    out.extend(idx.astype('<u4').tobytes())
    # BGRA, down to a single pixel
    while True:
        out.extend(texture.convert('RGBA').tobytes('raw','BGRA'))
        if texture.width==1: break
        texture=texture.resize((texture.width//2,texture.width//2),Image.Resampling.LANCZOS)
    rgb=np.asarray(Image.open(folder/'textures'/(name+'_Base_color.png')).convert('RGB'))
    x,y=((t[:,:,3:5].mean(1)%1)*rgb.shape[1::-1]).astype(int).T
    color=rgb[y,x].astype(float)
    p=t[:,:,[1,2,0,3,4]].copy()
    p[:,:,3]=(-1-color[:,0]*256-color[:,1])[:,None]
    # Upper bit marks steel for the pickup renderer, preserving blue.
    p[:,:,4]=color[:,2,None]+(256 if i<2 else 0)
    ground.append(p)
mesh=np.concatenate(ground)
xyz=mesh[:,:,:3].reshape(-1,3)
mesh[:,:,:3]-=(xyz.min(0)+xyz.max(0))/2
mesh[:,:,2]-=mesh[:,:,2].min()
assert len(mesh)*3<120000
(folder/'mp28.bin').write_bytes(out)
mesh.astype('<f4').tofile(folder/'ground.bin')
# Original coordinates, independent of the renderer's vertex reordering.
for i in (0,91,244,278,290):
    print(i,old[i,:3])
for i,name in enumerate(('Dark_Steel','Steel')):
    for channel,suffix in [('Roughness','r'),('Metallic','m')]:
        copyfile(folder/'textures'/f'{name}_{channel}.png',
                 root/'mods/textures'/f'{0x4D50323848440001+i:016x}_{suffix}.png')
