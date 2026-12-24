"""Build paired campaign sound overrides from installed game data."""
import argparse
import re
import struct
import zlib
from collections import defaultdict
from pathlib import Path
from props import parse
from walk import walk

ROOT = Path(__file__).resolve().parents[2]
DATA = ROOT / 'game/DATA'
OUT = ROOT / 'mods/recomp/levelpatch'
LEVELS = ['1/1_2', '1/1_21', '1/1_22', '1/1_11', '1/1_15', '1/1_8', '1/1_4', '2/MPAUDIO']
GUNS = ('BAR Bazooka Gewehr_Sniper M1_Garand Shotgun StG44 Gewehr PPSH '
        'Moisan Enfield_Sniper Sten MP28').split()


def cues(target, guns):
    old = {n for _, n, t, _, _ in walk(DATA / '1' / target / 'level_a.str')[2] if t == 0x7638fd53}
    data, _, rows, _ = walk(OUT / f'{target}_level_a.str.allweapons')
    clips = {struct.unpack_from('<I', v)[0]
             for o, n, t, z, _ in rows if t == 0x7638fd53 and n not in old
             for _, k, _, _, v in parse(data[o+16:o+z])[0] if k == 0x7a368cab}
    anim = {struct.unpack_from('<I', match[1])[0]
            for o, n, t, z, _ in rows if t == 0x4f888d9c and n in clips
            for match in re.finditer(b'\xf0\xca(....)', data[o:o+z], re.S)}
    fire = {zlib.crc32((prefix + gun + suffix).encode())
            for gun in guns for prefix in ('WpnFire_PC_', 'WpnDryFire_PC_')
            for suffix in ('', '_IRON', '_LP', '_END', '_IRON_LP', '_IRON_END')}
    return anim, fire


def events(data):
    types, count, size, tail = struct.unpack_from('<4I', data, 16)
    start = 32 + types * 12
    end = start + size * count
    assert data[:4] == b'UBER' and size == 48 and len(data) == end + tail * 2
    return data[:start], list(struct.iter_unpack('<12I', data[start:end])), data[end:]


def samples(data):
    count, split, high = struct.unpack_from('<HII', data, 6)
    assert data[:4] == b'BNKl' and split + high == len(data)
    headers = [i + struct.unpack_from('<I', data, i)[0] for i in range(20, 20+4*count, 4)]
    ptrs = [data.index(b'\x88\x04', h) + 2 for h in headers]
    starts = [struct.unpack_from('>I', data, p)[0] for p in ptrs]
    order = sorted(set(starts))
    ends = dict(zip(order, order[1:] + [len(data)]))
    assert split in ends and headers == sorted(headers)
    result = []
    for h, end, p, off in zip(headers, headers[1:] + [order[0]], ptrs, starts):
        meta = bytearray(data[h:end])
        assert meta[:2] == b'PT' and p + 4 <= end
        # Normalize absolute channel pointers for comparison and deduplication.
        fields = [p-h]
        if data[p+4:p+6] == b'\x89\x04':
            fields.append(p+6-h)
        for field in fields:
            delta = struct.unpack_from('>I', meta, field)[0] - off
            assert 0 <= delta < ends[off] - off
            struct.pack_into('>I', meta, field, delta)
        result.append((off >= split, bytes(meta), tuple(fields), data[off:ends[off]]))
    return result


def bank(header, clips):
    buf = bytearray(header[:20]) + bytes(4 * len(clips))
    struct.pack_into('<H', buf, 6, len(clips))
    positions = []
    for i, (_, meta, _, _) in enumerate(clips):
        ptr = 20 + i * 4
        struct.pack_into('<I', buf, ptr, len(buf)-ptr)
        positions.append(len(buf))
        buf.extend(meta)
    for high in (False, True):
        if high:
            buf.extend(bytes(-len(buf) % 16))
            split = len(buf)
        for pos, (section, meta, fields, raw) in zip(positions, clips):
            if section != high:
                continue
            for field in fields:
                offset = struct.unpack_from('>I', meta, field)[0]
                struct.pack_into('>I', buf, pos+field, len(buf)+offset)
            buf.extend(raw)
    struct.pack_into('<II', buf, 8, split, len(buf)-split)
    return bytes(buf)


def mono(clip):
    high, meta, fields, raw = clip
    if len(fields) == 1:
        return clip
    # Xbox ADPCM channels are stored separately. Keep the complete left
    # channel including loop data, with the same rate and sample count.
    p, q = fields
    size = struct.unpack_from('>I', meta, q)[0]
    assert high and size % 36 == 0 and 0 <= len(raw)-2*size < 16
    assert meta[p+4:q] == b'\x89\x04' and meta[q+4] == 255
    meta = meta[:p+4].replace(b'\x82\x01\x02', b'', 1) + b'\xff'
    assert meta.index(b'\x88\x04') + 2 == p-3
    return high, meta.ljust((len(meta)+3)//4*4, b'\0'), (p-3,), raw[:size] + bytes(-size % 16)


def identity(clip):
    high, meta, fields, raw = clip
    # Reuse the level's gain when the encoded audio is already resident.
    assert meta[4:6] == b'\x06\x01'
    return high, meta[7:], fields, raw


def fit_bank(original, clips, rows, native_count, native_rows, tight=False, compact=False):
    # Two variants are interchangeable only if used by the same event
    # layers and mixer groups. Keep at least one sample for every layer.
    uses = defaultdict(set)
    protected = set()
    for i, r in enumerate(rows):
        if r[8] != 0x40000000:
            continue
        if i >= native_rows:
            protected.add(r[7])
        else:
            uses[r[7]].add((r[9], r[0], r[10]))
    variants = defaultdict(list)
    groups = {0x16c89a8c, 0x402307f5, 0x7c57d7eb,
                0xe4c6c14c, 0x309d3d0a, 0x45b584bf, 0xbaa8c67e, 0xa9601dbd,
                0xf00e9a1f, 0x5a8a543f}
    if tight:
        groups.update({0xe51c8515, 0xaafe02fb, 0x46ae6cbf, 0xf3141db0, 0x351ce011})
    if compact:
        groups.update({0xf645799c, 0xe92cc4b9, 0x37c1f202, 0x26397f0b, 0x97473150, 0xc877aa55})
        # Keep the shortest imported take per identical set of event layers.
        imported = defaultdict(set)
        for r in rows[native_rows:]:
            if r[8] == 0x40000000 and r[7] >= native_count:
                imported[r[7]].add((r[9], r[0], r[10]))
        by_layer, remap = {}, {}
        kept = clips[:native_count]
        for index in sorted(imported, key=lambda i: len(clips[i][3])):
            layer = frozenset(imported[index])
            if layer not in by_layer:
                by_layer[layer] = len(kept)
                kept.append(clips[index])
            remap[index] = by_layer[layer]
        clips[:] = kept
        for i in range(native_rows, len(rows)):
            r = rows[i]
            if r[8] == 0x40000000 and r[7] in remap:
                rows[i] = r[:7] + (remap[r[7]],) + r[8:]
    for index, keys in uses.items():
        if clips[index][0] and all(k[2] in groups for k in keys):
            variants[frozenset(keys)].append(index)
    choices = []
    for ids in variants.values():
        ids.sort(key=lambda i: (i not in protected, len(clips[i][3])))
        for n in range(len(ids)-1, 0, -1):
            if ids[n] not in protected:
                choices.append((0 if tight else n, len(clips[ids[n]][3]), ids[n], ids[0]))
    replace = {}
    size = len(bank(original, clips))
    for _, length, index, other in sorted(choices, reverse=True):
        if size <= 3090000:
            break
        replace[index] = other
        size -= length
    assert size <= 3119840, size
    # Fill the freed slots with imported audio, retaining all other IDs.
    slots = sorted(replace)
    assert len(slots) <= len(clips)-native_count
    moved = {}
    for slot in slots:
        moved[len(clips)-1] = slot
        clips[slot] = clips.pop()
    for i, r in enumerate(rows):
        if r[8] == 0x40000000:
            index = r[7]
            dest = replace.get(index, moved.get(index, index))
            assert dest < len(clips)
            rows[i] = r[:7] + (dest,) + r[8:]
    print('Alternate takes reused:', len(replace))


def main(target='1_2'):
    guns = GUNS if target == '1_2' else GUNS + ['Colt_45']
    if target in ('1_8', '1_9', '1_11', '1_15', '1_21', '1_22', '1_24'):
        guns += ['Kar98', 'Thompson']
    if target in ('1_15', '1_22', '1_24'):
        guns.append('MP40')
    anim, fire = cues(target, guns)
    levels = dict.fromkeys(['1/' + target] + LEVELS)
    dirs = [DATA / level / 'SOUND' for level in levels]
    original = (dirs[0] / 'Scr.abk').read_bytes()
    clips = samples(original)
    indices = {identity(clip): i for i, clip in enumerate(clips)}
    header, rows, tail = events((dirs[0] / 'audio.ubr').read_bytes())
    existing = {r[9] for r in rows}
    groups = {r[10] for r in rows}
    native_count, native_rows = len(clips), len(rows)
    added = set()
    for directory in dirs[1:]:
        donor = samples((directory / 'Scr.abk').read_bytes())
        _, source, _ = events((directory / 'audio.ubr').read_bytes())
        wanted = (anim | fire) - existing - added
        # Select a single native movement take per animation cue, preferring
        # a matching recording already loaded by this level.
        movement = defaultdict(list)
        for r in source:
            if (r[9] in wanted and r[9] not in fire and r[8] == 0x40000000
                    and r[10] in (0x7c57d7eb, 0x024ad99f)):
                movement[r[9]].append(r)
        selected = {min(options, key=lambda r: (identity(donor[r[7]]) not in indices,
                                                 len(donor[r[7]][3])))
                    for options in movement.values()}
        for r in source:
            key = r[9]
            if key not in wanted or r[8] != 0x40000000:
                continue
            group = r[10]
            if group not in groups:
                group = {0x024ad99f: 0x7c57d7eb, 0x4ccb7785: 0x351ce011,
                         0x08a00e51: 0x351ce011, 0x74cf9b88: 0x351ce011,
                         0x1523c785: 0x46ae6cbf, 0xc41e3ba4: 0xe51c8515,
                         0xa5c1913c: 0x46ae6cbf}.get(group, 0xf3141db0 if 0xf3141db0 in groups else 0xc877aa55)
            assert group in groups
            if key not in fire and group == 0x7c57d7eb and r not in selected:
                continue
            clip = mono(donor[r[7]])
            ident = identity(clip)
            if ident not in indices:
                indices[ident] = len(clips)
                clips.append(clip)
            rows.append(r[:7] + (indices[ident], r[8], key, group, r[11]))
            added.add(key)
    fit_bank(original, clips, rows, native_count, native_rows,
             target not in ('1_2', '1_4'),
             target in ('1_8', '1_11', '1_15', '1_21', '1_22', '1_24'))
    rows.sort(key=lambda r: r[9])
    ubr = bytearray(header)
    struct.pack_into('<I', ubr, 20, len(rows))
    ubr.extend(b''.join(struct.pack('<12I', *r) for r in rows))
    ubr.extend(tail)
    abk = bank(original, clips)
    assert len(abk) <= 3119840, len(abk)  # Largest original campaign bank.
    assert events(ubr)[1] == rows
    check = samples(abk)
    for i, (a, b) in enumerate(zip(clips, check, strict=True)):
        assert a[:3] == b[:3] and b[3].startswith(a[3]) and not any(b[3][len(a[3]):]), i
    for gun in guns:
        assert zlib.crc32(('WpnFire_PC_' + gun).encode()) in existing | added, gun
    print('Fire:', len(added & fire), 'animation:', len(added & anim),
          'samples:', len(clips), 'added bytes:', len(abk)-len(original))
    (OUT / f'{target}_scr.abk').write_bytes(abk)
    (OUT / f'{target}_audio.ubr').write_bytes(ubr)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('target', nargs='?', default='1_2', choices=['1_1','1_2','1_4','1_5','1_8','1_9','1_11','1_15','1_21','1_22','1_24'])
    main(parser.parse_args().target)
