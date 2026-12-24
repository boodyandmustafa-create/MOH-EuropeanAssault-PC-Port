"""Bake the local Xbox M9 pickup into the rigid world mesh vertex layout."""
import io
import json
import struct
from pathlib import Path

import numpy as np
from PIL import Image

root = Path(__file__).resolve().parents[2]
glb = (root / "char_test/mp_clips/models/NpcWpn_M9bazooka_Art_0_543025c0_0.glb").read_bytes()
size = struct.unpack_from("<I", glb, 12)[0]
scene = json.loads(glb[20:20+size])
data = glb[28+size:]

def view(index):
    v = scene["bufferViews"][index]
    offset = v.get("byteOffset", 0)
    return data[offset:offset+v["byteLength"]]

def array(index, dtype, width):
    a = scene["accessors"][index]
    return np.frombuffer(view(a["bufferView"]), dtype, a["count"]*width,
                         offset=a.get("byteOffset", 0)).reshape(-1, width)

pos = array(0, "<f4", 3)
uv = array(1, "<f4", 2)
indices = array(4, "<u4", 1).reshape(-1, 3)
texture = np.asarray(Image.open(io.BytesIO(view(0))).convert("RGB"))
# Rotate the launcher onto its side, centred at the pickup with the bottom at z=0.
xyz = np.column_stack((-pos[:, 2], pos[:, 1], pos[:, 0]))
xyz -= (xyz.max(0) + xyz.min(0)) / 2
xyz[:, 2] -= xyz[:, 2].min()
mesh = np.column_stack((xyz, uv))[indices]
for _ in range(2):
    a, b, c = mesh.transpose(1, 0, 2)
    ab, bc, ca = (a+b)/2, (b+c)/2, (c+a)/2
    mesh = np.concatenate([np.stack(t, axis=1) for t in
                           [(a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca)]])
u, v = ((mesh[:, :, 3:].mean(1) % 1) * texture.shape[1::-1]).astype(int).T
rgb = texture[v, u].astype(np.float32)
mesh[:, :, 3] = (-1 - rgb[:, 0]*256 - rgb[:, 1])[:, None]
mesh[:, :, 4] = rgb[:, 2, None]
assert np.isfinite(mesh).all() and len(mesh)*3 == 22800
mesh.astype("<f4").tofile(root / "mods/recomp/levelpatch/m9_ground.bin")
print(len(mesh), "triangles", xyz.max(0)-xyz.min(0), rgb.mean(0))
