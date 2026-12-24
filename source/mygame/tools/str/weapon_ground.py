"""Bake local hold-editor meshes for the existing pickup renderer."""
import json
import struct
from pathlib import Path

import numpy as np
from PIL import Image

root = Path(__file__).resolve().parents[2]
src = root / 'tools/mpbody/hold_editor/data'
scene = json.loads((src / 'scene.json').read_text())
out = bytearray()
total = 0
for w in scene['weapons']:
    name = w['name']
    if name == 'MG42':
        continue
    buf = (src / (name + '.bin')).read_bytes()
    v = np.frombuffer(buf, '<f4', w['nv']*8).reshape(-1, 8)
    idx = np.frombuffer(buf, '<u4', w['ni'], w['nv']*32)
    xyz = v[:, [1, 2, 0]].copy()
    xyz -= (xyz.min(0) + xyz.max(0)) / 2
    xyz[:, 2] -= xyz[:, 2].min()
    chunks = []
    for part in w['parts']:
        start = part['first']
        ids = idx[start:start+part['n']].reshape(-1, 3)
        tex = np.asarray(Image.open(src / f"{name}_{part.get('img', 0)}.jpg").convert('RGB'))
        tri = np.column_stack((xyz, v[:, 6:8]))[ids]
        a, b, c = tri.transpose(1, 0, 2)
        ab, bc, ca = (a+b)/2, (b+c)/2, (c+a)/2
        tri = np.concatenate([np.stack(t, axis=1) for t in
                              [(a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca)]])
        x, y = ((tri[:, :, 3:].mean(1) % 1) * tex.shape[1::-1]).astype(int).T
        rgb = tex[y, x].astype(np.float32)
        tri[:, :, 3] = (-1 - rgb[:, 0]*256 - rgb[:, 1])[:, None]
        tri[:, :, 4] = rgb[:, 2, None]
        chunks.append(tri)
    mesh = np.concatenate(chunks).astype('<f4')
    count = len(mesh)*3
    assert np.isfinite(mesh).all() and count == 4*w['ni']
    total += count
    out.extend(struct.pack('<24sI', name.encode(), count))
    out.extend(mesh.tobytes())
assert len(scene['weapons']) == 23 and total + 148140 <= 550000
(root / 'mods/recomp/levelpatch/weapon_ground.bin').write_bytes(out)
print(total, 'vertices')
