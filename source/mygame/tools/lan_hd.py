"""Build LAN-only overrides from the local USA DATA folder. No game files are modified."""
from pathlib import Path
import re
import struct
import sys
import xml.etree.ElementTree as ET

BODY, GUN = 0x88c9c893, 0x9f300526
CLOTH, METAL = 0xc3ddc52, 0x759d0305
MODEL = re.compile(rb'(?:Body_|[a-zA-Z0-9_]+_gun_geo|grenade_stick_geo)[a-zA-Z0-9_]*')


def records(path):
    data = path.read_bytes()
    count, = struct.unpack_from('<I',data,20)
    start = 24 + count*8
    types = dict(struct.iter_unpack('<II',data[24:start]))
    items = []
    pos = start
    while pos < len(data):
        key, kind, size = struct.unpack_from('<III',data,pos)
        if size<16 or pos+size>len(data) or kind not in types:
            raise ValueError(path)
        items.append(data[pos:pos+size])
        pos += size
    if len(items)!=sum(types.values()):
        raise ValueError(path)
    return data[:start],items


def identity(item):
    return struct.unpack_from('<II',item)


def assets(items):
    # Each appearance descriptor associates one or more geometry records
    # with the textures for that skin. Short material names repeat across skins.
    by_id = {identity(v):v for v in items}
    for desc in items:
        if identity(desc)[1] not in (0xddb802c6,0x7638fd53):
            continue
        textures = {}
        meshes = []
        for pos in range(16,len(desc)-7,4):
            key = struct.unpack_from('<II',desc,pos)
            v = by_id.get(key)
            if not v:
                continue
            if key[1] in (CLOTH,METAL) and v[32:36]==b'SHPX':
                textures[v[48:52]] = v
            elif key[1] in (BODY,GUN):
                m = MODEL.search(v)
                if m:
                    meshes.append((m[0].lower().replace(b'_',b''),v))
        for name,mesh in meshes:
            yield name,mesh,{k:v for k,v in textures.items() if k+b'\0' in mesh}


def substitute(original, donor):
    # Keep MP resource IDs in both the stream and nested resource header.
    if original[:4]!=original[20:24] or donor[:4]!=donor[20:24] or original[4:8]!=donor[4:8]:
        raise ValueError('Unexpected resource header')
    return original[:8]+donor[8:20]+original[:4]+donor[24:]


def build_level(path, donors, out):
    header,items = records(path)
    changes = {}
    # The campaign arm rig is already in the MP stream. Use the entire
    # descriptor so the mesh, skeleton and hand texture stay together.
    arms = [v for v in items if identity(v)[1]==0x248a1b68 and v[32:36]==b'Arms']
    campaign = next((v for v in arms if identity(v)[0]==0x33d1321f),None)
    if campaign:
        for v in arms:
            if len(v)==len(campaign):
                changes[identity(v)] = v[:16]+campaign[16:]
    for name,mesh,slots in assets(items):
        body = identity(mesh)[1]==BODY
        key = name[:-1]+b'1' if body and name.endswith((b'lod2',b'lod3')) else name
        if key not in donors:
            continue
        hd,maps = donors[key]
        if (not body and len(hd)<=len(mesh)) or not maps:
            continue
        # Campaign uniforms use BODY, CTxx and HEAD in place of MP_B/C/H.
        # Keep the MP bindings so animation and weapon logic remain intact.
        remap = {}
        for tag,tex in maps.items():
            target = tag
            if body:
                target = b'MP_C' if tag.startswith(b'CT') else {b'BODY':b'MP_B',b'HEAD':b'MP_H'}.get(tag)
            if target not in slots:
                break
            remap[tag] = target
        else:
            for tag,target in remap.items():
                if tag!=target:
                    hd = hd.replace(tag+b'\0',target+b'\0')
                tex = maps[tag]
                old = slots[target]
                if tag!=target:
                    tex = tex[:48]+target+tex[52:-16]+tex[-16:].replace(tag,target)
                changes[identity(old)] = substitute(old,tex)
            changes[identity(mesh)] = substitute(mesh,hd)
    result = bytearray(header)
    for v in items:
        result.extend(changes.get(identity(v),v))
    struct.pack_into('<II',result,8,len(result),len(result))
    dest = out/(path.parent.name+'_level_a.str')
    tmp = dest.with_suffix('.tmp')
    tmp.write_bytes(result)
    _,check = records(tmp)
    if list(map(identity,items))!=list(map(identity,check)):
        raise ValueError('Resource table changed')
    tmp.replace(dest)
    print(dest.name,len(result),[sum(t==kind for n,t in changes) for kind in (GUN,BODY,METAL,CLOTH)])


def hud(data,out):
    shared = (data/'HUD/shared/hud2.xml').read_text(encoding='utf-8-sig')
    mp = (data/'HUD/MP/hudMP.xml').read_text(encoding='utf-8-sig')
    # Retain the MP player containers, objective arrow, hit feedback and scoring.
    def tag(name):
        return re.search(r'<\w+ name="'+name+r'"[^>]*>',shared)[0]
    for name in ['compass_center','compass_glass','health_meter','Ammo','ammo_count','grenade_count']:
        mp = re.sub(r'<\w+ name="'+name+r'"[^>]*>',tag(name),mp)
    mp = mp.replace('width="72" height="72"', 'width="128" height="128"')
    mp = mp.replace('locx="-1" locy="5" width="128"', 'locx="-16" locy="10" width="128"')
    mp = mp.replace('child="compass_glass" locx="0" locy="-3"', 'child="compass_glass" locx="0" locy="0"')
    mp = mp.replace('child="health_meter_all" locx="0" locy="0"', 'child="health_meter_all" locx="-2" locy="3"')
    mp = re.sub(r'<sprite name="Grenade"[^>]*>', '<sprite name="Grenade" texture="grenade_icon" width="59" height="30" locx="-46" locy="0" alignment="vb hc">',mp)
    for child in ['ammo_count','grenade_count']:
        mp = re.sub(r'<link [^>]*child="'+child+r'"[^>]*>',re.search(r'<link [^>]*child="'+child+r'"[^>]*>',shared)[0],mp)
    mp = mp.replace('width="22" height="47" locx="-34"', 'width="28" height="61" locx="-34"')
    # The cropped 240-line viewport needs a smaller dial than the campaign.
    # Scale the ring and its linked elements together around the same centre.
    mp = mp.replace('width="128" height="128"', 'width="96" height="96"')
    mp = mp.replace('width="74" height="75"', 'width="56" height="56"')
    mp = mp.replace('radius="39" thickness="13"', 'radius="29" thickness="10"')
    mp = mp.replace('locx="-16" locy="10"', 'locx="-10" locy="6"')
    mp = mp.replace('</healthmeter>', '</healthmeter>\n'+
        '<text name="medkit_count" fontname="Futura Std Condensed ExtBd" fontsize="12" datalink="MedkitCount"></text>\n'+
        '<link parent="compass_dummy" child="medkit_count" locx="6" locy="-4" alignment="hc vbi"></link>')
    ET.fromstring(mp)
    if 'ammo_icon_mp' in mp or 'compass_glass_mp' in mp:
        raise ValueError('Unexpected HUD layout')
    (out/'hudMP.xml').write_text(mp,encoding='utf-8')
    # In a quarter viewport the centred ammunition panel crosses the dial.
    quarter = mp.replace('width="96" height="96"', 'width="72" height="72"')
    quarter = quarter.replace('width="56" height="56"', 'width="42" height="42"')
    quarter = quarter.replace('radius="29" thickness="10"', 'radius="22" thickness="7"')
    quarter = quarter.replace('locx="-46" locy="0" alignment="vb hc"', 'locx="-23" locy="0" alignment="vb hc"')
    (out/'hudMP4.xml').write_text(quarter,encoding='utf-8')


def build(data,out):
    out.mkdir(exist_ok=True,parents=True)
    hud(data,out)
    donors = {}
    for path in sorted((data/'1').glob('*/level_a.str')):
        for name,mesh,maps in assets(records(path)[1]):
            if maps and (name not in donors or len(mesh)>len(donors[name][0])):
                donors[name] = mesh,maps
    for path in sorted((data/'2').glob('2_*/level_a.str')):
        build_level(path,donors,out)


if __name__=='__main__':
    build(*map(Path,sys.argv[1:]))
