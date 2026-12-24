"""EA APT (.apt + .const) reader / ActionScript disassembler.

Format family = SWF-derived "Apt Data" movies (as documented by OpenSAGE,
src/OpenSage.Game/Data/Apt and Gui/Apt/ActionScript). MOH:European Assault
ships version-tagged files whose magic is "Apt Data:6"; the movie root
offset is not in the .apt header but in the .const header (entry_offset).

Layout notes verified against optionsMain:
  .const: "Apt constant file" (17) + 3 pad + u32 entry_offset + u32 count
          + u32 header_size(32), then `count` typed entries:
            type u32, payload u32 (strings are absolute offsets to C strings)
            1 String, 2 Property, 3 None(no payload), 4 Register,
            5 Boolean, 6 Float, 7 Integer, 8 Lookup
  .apt : magic, then (this version) an external-asset table and string table,
         then characters. Character = u32 type, u32 signature 0x09876543.
         All internal pointers are absolute file offsets.
  Character types: 1 Shape 2 Text 3 Font 4 Button 5 Sprite 6 Sound 7 Image
        8 Morph 9 Movie 10 StaticText 11 None 12 Video
  Movie: frames(8: cap,off) + u32 + characters(8: cap,off) + w,h,ms
  Sprite: frames(8)
  Frame: records of 8 bytes (cap,off) each pointing to u32 frame-item pointers
  FrameItem: u32 kind (1 Action 2 FrameLabel 3 PlaceObject 4 RemoveObject
        5 BackgroundColor 8 InitAction) + body
  PlaceObject body: flags u32, depth i32, character i32, matrix 6f,
        colour 8 bytes, ratio f, name ptr, clip_depth i32, clip actions ptr

Usage:
  python apt.py optionsMain.apt                 # header + characters
  python apt.py optionsMain.apt --frames        # timeline/frames
  python apt.py optionsMain.apt --actions       # disassemble action blocks
  python apt.py optionsMain.apt --frames --actions --labels
"""
import struct
import sys
import os

# ------------------------------------------------------------------ .const

CONST_TYPE_NAMES = {0: "Undef", 1: "String", 2: "Property", 3: "None",
                    4: "Register", 5: "Boolean", 6: "Float", 7: "Integer",
                    8: "Lookup"}


class ConstEntry:
    __slots__ = ("type", "value")

    def __init__(self, t, v):
        self.type = t
        self.value = v

    def display(self):
        t, v = self.type, self.value
        if t == 1:
            return repr(v)
        if t == 2:
            return "property#%r" % (v,)
        if t == 3:
            return "<none>"
        if t == 4:
            return "register#%d" % v
        if t == 5:
            return "true" if v else "false"
        if t == 6:
            return "%g" % v
        if t == 7:
            return "%d" % v
        if t == 8:
            return "lookup#%d" % v
        return "?(type=%d)%r" % (t, v)


def read_cstr(buf, off):
    end = buf.find(b"\x00", off)
    if end < 0:
        end = len(buf)
    return buf[off:end].decode("latin-1")


def parse_const(data):
    magic = data[:17].decode("latin-1")
    if magic != "Apt constant file":
        raise SystemExit("not an apt const file: %r" % magic)
    pos = 17 + 3
    entry_offset, num, hdr_size = struct.unpack_from("<III", data, pos)
    pos += 12
    if hdr_size != 32:
        raise SystemExit("unexpected const header size %d" % hdr_size)
    entries = []
    for _ in range(num):
        t = struct.unpack_from("<I", data, pos)[0]
        pos += 4
        if t == 3:
            # None still carries a 4-byte payload (verified: 570 entries then
            # the string pool starts exactly at 0x11F0).
            pos += 4
            entries.append(ConstEntry(t, None))
            continue
        if t == 1:
            off = struct.unpack_from("<I", data, pos)[0]
            pos += 4
            entries.append(ConstEntry(t, read_cstr(data, off)))
        elif t == 5:
            b = data[pos]
            pos += 4
            entries.append(ConstEntry(t, bool(b)))
        elif t == 6:
            entries.append(ConstEntry(t, struct.unpack_from("<f", data, pos)[0]))
            pos += 4
        elif t == 7:
            entries.append(ConstEntry(t, struct.unpack_from("<i", data, pos)[0]))
            pos += 4
        else:
            entries.append(ConstEntry(t, struct.unpack_from("<I", data, pos)[0]))
            pos += 4
    return entry_offset, entries


# ------------------------------------------------------- ActionScript opcodes

OPNAMES = {
    0x00: "End", 0x04: "NextFrame", 0x05: "PrevFrame", 0x06: "Play", 0x07: "Stop",
    0x08: "ToggleQuality", 0x09: "StopSounds", 0x0A: "Add", 0x0B: "Subtract",
    0x0C: "Multiply", 0x0D: "Divide", 0x0E: "Equals", 0x0F: "LessThan",
    0x10: "And", 0x11: "Or", 0x12: "Not", 0x13: "StringEquals",
    0x14: "StringLength", 0x15: "SubString", 0x17: "Pop", 0x18: "ToInteger",
    0x1C: "GetVariable", 0x1D: "SetVariable", 0x20: "SetTarget2",
    0x21: "StringConcat", 0x22: "GetProperty", 0x23: "SetProperty",
    0x24: "CloneSprite", 0x25: "RemoveSprite", 0x26: "Trace",
    0x27: "StartDragMovie", 0x28: "StopDragMovie", 0x29: "StringCompare",
    0x2A: "Throw", 0x2B: "CastOp", 0x2C: "ImplementsOp", 0x30: "Random",
    0x31: "MbLength", 0x32: "Ord", 0x33: "Chr", 0x34: "GetTimer",
    0x35: "MbSubString", 0x36: "MbOrd", 0x37: "MbChr", 0x3A: "Delete",
    0x3B: "Delete2", 0x3C: "DefineLocal", 0x3D: "CallFunction", 0x3E: "Return",
    0x3F: "Modulo", 0x40: "NewObject", 0x41: "Var", 0x42: "InitArray",
    0x43: "InitObject", 0x44: "TypeOf", 0x45: "TargetPath", 0x46: "Enumerate",
    0x47: "Add2", 0x48: "LessThan2", 0x49: "Equals2", 0x4A: "ToNumber",
    0x4B: "ToString", 0x4C: "PushDuplicate", 0x4D: "StackSwap",
    0x4E: "GetMember", 0x4F: "SetMember", 0x50: "Increment", 0x51: "Decrement",
    0x52: "CallMethod", 0x53: "NewMethod", 0x54: "InstanceOf",
    0x55: "Enumerate2", 0x56: "EA_PushThis", 0x58: "EA_PushGlobal",
    0x59: "EA_PushZero", 0x5A: "EA_PushOne", 0x5B: "EA_CallFuncPop",
    0x5C: "EA_CallFunc", 0x5D: "EA_CallMethodPop", 0x5E: "EA_CallMethod",
    0x60: "BitwiseAnd", 0x61: "BitwiseOr", 0x62: "BitwiseXOr",
    0x63: "ShiftLeft", 0x64: "ShiftRight", 0x65: "ShiftRight2",
    0x66: "StrictEqual", 0x67: "Greater", 0x68: "StringGreater",
    0x69: "Extends", 0x70: "EA_PushThisVar", 0x71: "EA_PushGlobalVar",
    0x72: "EA_ZeroVar", 0x73: "EA_PushTrue", 0x74: "EA_PushFalse",
    0x75: "EA_PushNull", 0x76: "EA_PushUndefined", 0x77: "TraceStart",
    0x81: "GotoFrame", 0x83: "GetURL", 0x87: "SetRegister",
    0x88: "ConstantPool", 0x8A: "WaitFormFrame", 0x8B: "SetTarget",
    0x8C: "GotoLabel", 0x8D: "WaitForFrameExpr", 0x8E: "DefineFunction2",
    0x8F: "Try", 0x94: "With", 0x96: "PushData", 0x99: "BranchAlways",
    0x9A: "GetURL2", 0x9B: "DefineFunction", 0x9D: "BranchIfTrue",
    0x9E: "CallFrame", 0x9F: "GotoFrame2", 0xA1: "EA_PushString",
    0xA2: "EA_PushConstantByte", 0xA3: "EA_PushConstantWord",
    0xA4: "EA_GetStringVar", 0xA5: "EA_GetStringMember",
    0xA6: "EA_SetStringVar", 0xA7: "EA_SetStringMember",
    0xAE: "EA_PushValueOfVar", 0xAF: "EA_GetNamedMember",
    0xB0: "EA_CallNamedFuncPop", 0xB1: "EA_CallNamedFunc",
    0xB2: "EA_CallNamedMethodPop", 0xB3: "EA_CallNamedMethod",
    0xB4: "EA_PushFloat", 0xB5: "EA_PushByte", 0xB6: "EA_PushShort",
    0xB7: "EA_PushLong", 0xB8: "EA_BranchIfFalse", 0xB9: "EA_PushRegister",
    0xFF: "Padding",
}

ALIGNED = {
    "DefineFunction", "DefineFunction2", "ConstantPool", "BranchIfTrue",
    "BranchAlways", "PushData", "GetURL", "GotoLabel", "SetRegister",
    "SetTarget", "GotoFrame", "GotoFrame2", "With", "EA_PushString",
    "EA_BranchIfFalse", "EA_GetStringVar", "EA_SetStringVar",
    "EA_GetStringMember", "EA_SetStringMember",
}

CONFIRMED = {
    "End", "NextFrame", "Play", "Stop", "Add", "Subtract", "Multiply",
    "Divide", "Not", "StringEquals", "Pop", "ToInteger", "ToNumber",
    "GetVariable", "SetVariable", "StringConcat", "GetProperty",
    "SetProperty", "Trace", "Random", "Delete", "Delete2", "DefineLocal",
    "CallFunction", "Return", "Modulo", "NewObject", "Var", "InitArray",
    "InitObject", "TypeOf", "Add2", "LessThan2", "Equals2", "ToString",
    "PushDuplicate", "GetMember", "SetMember", "Increment", "Decrement",
    "CallMethod", "Enumerate2", "EA_PushThis", "EA_PushZero", "EA_PushOne",
    "EA_CallFunc", "EA_CallMethodPop", "BitwiseXOr", "Greater",
    "EA_PushThisVar", "EA_PushGlobalVar", "EA_ZeroVar", "EA_PushTrue",
    "EA_PushFalse", "EA_PushNull", "EA_PushUndefined", "GotoFrame", "GetURL",
    "SetRegister", "ConstantPool", "GotoLabel", "DefineFunction2", "PushData",
    "BranchAlways", "GetURL2", "DefineFunction", "BranchIfTrue", "GotoFrame2",
    "EA_PushString", "EA_PushConstantByte", "EA_GetStringVar",
    "EA_SetStringVar", "EA_GetStringMember", "EA_SetStringMember",
    "EA_PushValueOfVar", "EA_GetNamedMember", "EA_CallNamedFuncPop",
    "EA_CallNamedFunc", "EA_CallNamedMethodPop", "EA_PushFloat",
    "EA_PushByte", "EA_PushShort", "EA_CallNamedMethod", "EA_PushRegister",
    "EA_PushConstantWord", "EA_CallFuncPop", "StrictEqual", "Extends",
    "InstanceOf", "EA_CallMethod", "EA_PushLong", "Add", "StringEquals",
    "LessThan", "Equals", "StringLess", "StringGreater", "And", "Or",
    "BitwiseAnd", "BitwiseOr", "Modulo", "ShiftLeft", "ShiftRight",
    "ShiftRight2", "StringConcat", "NewObject", "CallFunction",
}


def align4(pos):
    return pos if pos % 4 == 0 else pos + (4 - pos % 4)


class Instr:
    __slots__ = ("offset", "name", "opcode", "operands", "note",
                 "branch_target", "function_size")

    def __init__(self, offset, name, opcode, operands, note="",
                 branch_target=None, function_size=None):
        self.offset = offset
        self.name = name
        self.opcode = opcode
        self.operands = operands
        self.note = note
        self.branch_target = branch_target
        self.function_size = function_size


def parse_instruction(buf, pos, const_entries, local_pool):
    start = pos
    function_size = None
    opcode = buf[pos]
    pos += 1
    name = OPNAMES.get(opcode, "opcode_0x%02X" % opcode)
    if name in ALIGNED:
        pos = align4(pos)
    if name not in CONFIRMED and opcode >= 0x80:
        return (Instr(start, name, opcode, [], "UNCONFIRMED ENCODING"),
                pos, False, False)

    operands = []
    branch_target = None

    def value_disp(g, depth=0):
        """Value text of one global const index. Type 8 = Lookup: the payload
        indexes the action's own ConstantPool, so chase that."""
        if not (0 <= g < len(const_entries)):
            return "<oor>"
        e = const_entries[g]
        if e.type == 8 and depth < 4:
            n = e.value
            if 0 <= n < len(local_pool):
                return value_disp(local_pool[n], depth + 1)
            return "lookup#%d?" % n
        return e.display()

    def const_disp(g, depth=0):
        return "const[%d]=%s" % (g, value_disp(g, depth))

    def resolve_local(idx):
        if 0 <= idx < len(local_pool):
            return "pool[%d]=" % idx + value_disp(local_pool[idx])
        return "pool[%d]=<none>" % idx

    if name == "GotoFrame":
        operands.append("frame=%d" % struct.unpack_from("<i", buf, pos)[0])
        pos += 4
    elif name == "GetURL":
        u = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        t = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        operands.append("url=%r" % read_cstr(buf, u))
        operands.append("target=%r" % read_cstr(buf, t))
    elif name == "SetRegister":
        operands.append("register=%d" % struct.unpack_from("<i", buf, pos)[0])
        pos += 4
    elif name == "ConstantPool":
        count = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        list_off = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        ids = struct.unpack_from("<%dI" % count, buf, list_off) if count else ()
        local_pool[:] = ids
        for i, g in enumerate(ids):
            d = const_entries[g].display() if g < len(const_entries) else "<oor>"
            operands.append("[%d]=const[%d]=%s" % (i, g, d))
    elif name == "GotoLabel":
        off = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        operands.append("label=%r" % read_cstr(buf, off))
    elif name == "PushData":
        count = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        list_off = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        ids = struct.unpack_from("<%dI" % count, buf, list_off) if count else ()
        for g in ids:
            operands.append(const_disp(g))
    elif name in ("BranchAlways", "BranchIfTrue"):
        off = struct.unpack_from("<i", buf, pos)[0]
        pos += 4
        branch_target = pos + off
        operands.append("-> 0x%X" % branch_target)
    elif name == "GetURL2":
        pass
    elif name == "DefineFunction2":
        off = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        n_params = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        n_regs = buf[pos]
        pos += 1
        flags = int.from_bytes(buf[pos:pos + 3], "little")
        pos += 3
        list_off = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        params = []
        p = list_off
        for _ in range(n_params):
            reg = struct.unpack_from("<i", buf, p)[0]
            pn = struct.unpack_from("<I", buf, p + 4)[0]
            params.append("r%d:%r" % (reg, read_cstr(buf, pn)))
            p += 8
        body_size = struct.unpack_from("<I", buf, pos)[0]
        function_size = body_size
        pos += 4
        pos += 8
        operands.append("name=%r regs=%d flags=0x%X params=(%s) size=%d body@0x%X"
                        % (read_cstr(buf, off), n_regs, flags,
                           ", ".join(params), body_size, pos))
    elif name == "DefineFunction":
        off = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        n_params = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        list_off = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        params = []
        p = list_off
        for _ in range(n_params):
            pn = struct.unpack_from("<I", buf, p)[0]
            params.append(read_cstr(buf, pn))
            p += 4
        body_size = struct.unpack_from("<I", buf, pos)[0]
        function_size = body_size
        pos += 4
        pos += 8
        operands.append("name=%r params=(%s) size=%d body@0x%X"
                        % (read_cstr(buf, off), ", ".join(params), body_size, pos))
    elif name == "GotoFrame2":
        flags = struct.unpack_from("<i", buf, pos)[0]
        pos += 4
        operands.append("play=%s" % bool(flags & 1))
    elif name == "EA_PushString":
        off = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        operands.append("string=%r" % read_cstr(buf, off))
    elif name == "EA_PushConstantByte":
        idx = buf[pos]
        pos += 1
        operands.append(resolve_local(idx))
    elif name in ("EA_GetStringVar", "EA_SetStringVar",
                  "EA_GetStringMember", "EA_SetStringMember"):
        off = struct.unpack_from("<I", buf, pos)[0]
        pos += 4
        operands.append("name=%r" % read_cstr(buf, off))
    elif name == "EA_PushValueOfVar":
        operands.append(resolve_local(buf[pos]))
        pos += 1
    elif name == "EA_GetNamedMember":
        operands.append("member=" + resolve_local(buf[pos]))
        pos += 1
    elif name in ("EA_CallNamedFuncPop", "EA_CallNamedFunc",
                  "EA_CallNamedMethodPop", "EA_CallNamedMethod"):
        operands.append("name=" + resolve_local(buf[pos]))
        pos += 1
    elif name == "EA_PushFloat":
        operands.append("value=%g" % struct.unpack_from("<f", buf, pos)[0])
        pos += 4
    elif name == "EA_PushByte":
        operands.append("value=%d" % buf[pos])
        pos += 1
    elif name == "EA_PushShort":
        operands.append("value=%d" % struct.unpack_from("<H", buf, pos)[0])
        pos += 2
    elif name == "EA_PushLong":
        operands.append("value=%d" % struct.unpack_from("<I", buf, pos)[0])
        pos += 4
    elif name == "EA_PushRegister":
        operands.append("register=%d" % buf[pos])
        pos += 1
    elif name == "EA_PushConstantWord":
        operands.append(resolve_local(struct.unpack_from("<H", buf, pos)[0]))
        pos += 2
    return (Instr(start, name, opcode, operands, branch_target=branch_target,
                  function_size=function_size), pos, name == "End", True)


def disassemble_block(buf, start_pos, const_entries, max_bytes=None,
                      initial_pool=None, _depth=0):
    instrs = []
    local_pool = list(initial_pool or ())
    pos = start_pos
    furthest = start_pos
    limit = len(buf) if max_bytes is None else min(len(buf), start_pos + max_bytes)
    while pos < limit:
        ins, nxt, is_end, confirmed = parse_instruction(buf, pos, const_entries,
                                                       local_pool)
        instrs.append(ins)
        if not confirmed:
            break
        if ins.branch_target is not None:
            furthest = max(furthest, ins.branch_target)
        if ins.function_size is not None:
            if _depth >= 64 or ins.function_size > limit - nxt:
                ins.note = "function body outside block / nesting budget"
                break
            instrs.extend(disassemble_block(buf, nxt, const_entries,
                                           ins.function_size, local_pool,
                                           _depth + 1))
            nxt += ins.function_size
        pos = nxt
        if is_end and pos > furthest:
            break
    return instrs


# ------------------------------------------------------------------- movie

CHAR_TYPE_NAMES = {1: "Shape", 2: "Text", 3: "Font", 4: "Button", 5: "Sprite",
                   6: "Sound", 7: "Image", 8: "Morph", 9: "Movie",
                   10: "StaticText", 11: "None", 12: "Video"}
FRAME_ITEM_NAMES = {1: "Action", 2: "FrameLabel", 3: "PlaceObject",
                    4: "RemoveObject", 5: "BackgroundColor", 8: "InitAction"}
PLACE_FLAGS = [("Move", 1), ("HasCharacter", 2), ("HasMatrix", 4),
               ("HasColorTransform", 8), ("HasRatio", 16), ("HasName", 32),
               ("HasClipDepth", 64), ("HasClipAction", 128)]
SIG = 0x09876543


def parse_clip_events(buf, pos):
    cap, list_off = struct.unpack_from("<iI", buf, pos)
    events = []
    p = list_off
    for _ in range(cap):
        flags = int.from_bytes(buf[p:p + 3], "little")
        keycode = buf[p + 3]
        instr_pos = struct.unpack_from("<I", buf, p + 8)[0]
        events.append((flags, keycode, instr_pos))
        p += 12
    return events


def parse_place_object(buf, pos):
    flags = struct.unpack_from("<I", buf, pos)[0]
    depth = struct.unpack_from("<i", buf, pos + 4)[0]
    p = pos + 8
    character = struct.unpack_from("<i", buf, p)[0]
    p += 4
    matrix = struct.unpack_from("<6f", buf, p)
    p += 24
    color = struct.unpack_from("<8b", buf, p)
    p += 8
    ratio = struct.unpack_from("<f", buf, p)[0]
    p += 4
    if flags & 32:
        name = read_cstr(buf, struct.unpack_from("<I", buf, p)[0])
    else:
        name = None
    p += 4
    clip_depth = struct.unpack_from("<i", buf, p)[0]
    p += 4
    clip_events = []
    if flags & 128:
        poa_off = struct.unpack_from("<I", buf, p)[0]
        p += 4
        if poa_off:
            clip_events = parse_clip_events(buf, poa_off)
    return {"flags": flags, "depth": depth, "character": character,
            "matrix": matrix, "color": color, "ratio": ratio, "name": name,
            "clip_depth": clip_depth, "clip_events": clip_events}


def parse_frame_item(buf, pos):
    kind = struct.unpack_from("<I", buf, pos)[0]
    body = pos + 4
    name = FRAME_ITEM_NAMES.get(kind, "Unknown(%d)" % kind)
    data = {}
    if name == "Action":
        data["instructions_at"] = struct.unpack_from("<I", buf, body)[0]
    elif name == "InitAction":
        data["sprite"] = struct.unpack_from("<I", buf, body)[0]
        data["instructions_at"] = struct.unpack_from("<I", buf, body + 4)[0]
    elif name == "FrameLabel":
        lab = read_cstr(buf, struct.unpack_from("<I", buf, body)[0])
        flags, frame_id = struct.unpack_from("<II", buf, body + 4)
        data["name"] = lab
        data["flags"] = flags
        data["frame_id"] = frame_id
    elif name == "PlaceObject":
        data.update(parse_place_object(buf, body))
    elif name == "RemoveObject":
        data["depth"] = struct.unpack_from("<i", buf, body)[0]
    elif name == "BackgroundColor":
        data["rgba"] = tuple(buf[body:body + 4])
    return name, data


def parse_frames_array(buf, list_pos):
    cap, list_off = struct.unpack_from("<iI", buf, list_pos)
    frames = []
    p = list_off
    for _ in range(cap):
        item_cap, item_off = struct.unpack_from("<iI", buf, p)
        items = []
        for i in range(item_cap):
            ptr = struct.unpack_from("<I", buf, item_off + i * 4)[0]
            if ptr:
                items.append(parse_frame_item(buf, ptr))
        frames.append(items)
        p += 8
    return frames


def parse_text_character(buf, body):
    # best effort: bounds(16) then two string pointers / flags
    try:
        bounds = struct.unpack_from("<4f", buf, body)
    except struct.error:
        bounds = None
    d = {"bounds": bounds}
    for k in range(4):
        d["f%d" % k] = struct.unpack_from("<I", buf, body + 16 + k * 4)[0]
    return d


def parse_character(buf, pos, want_full=True):
    ctype, sig = struct.unpack_from("<II", buf, pos)
    body = pos + 8
    tname = CHAR_TYPE_NAMES.get(ctype, "Unknown(%d)" % ctype)
    rec = {"offset": pos, "type": tname, "sig_ok": sig == SIG, "body": body}
    if not want_full:
        return rec
    if tname == "Movie":
        rec["frames"] = parse_frames_array(buf, body)
        chars_hdr = body + 8 + 4
        cap, list_off = struct.unpack_from("<iI", buf, chars_hdr)
        rec["screen_width"], rec["screen_height"], rec["ms_per_frame"] = \
            struct.unpack_from("<III", buf, chars_hdr + 8)
        rec["chars_hdr"] = (cap, list_off)
    elif tname == "Sprite":
        rec["frames"] = parse_frames_array(buf, body)
    elif tname == "Button":
        actions_hdr = body + 4 + 16 + 4 + 4 + 4 + 4 + 8
        cap, list_off = struct.unpack_from("<iI", buf, actions_hdr)
        acts = []
        p = list_off
        for _ in range(cap):
            aflags = buf[p]
            keycode = struct.unpack_from("<H", buf, p + 1)[0]
            instr_pos = struct.unpack_from("<I", buf, p + 4)[0]
            acts.append({"flags": aflags, "keycode": keycode,
                         "instructions_at": instr_pos})
            p += 8
        rec["button_actions"] = acts
    elif tname == "Text":
        rec.update(parse_text_character(buf, body))
    return rec


def read_characters(buf, movie):
    cap, list_off = movie["chars_hdr"]
    out = []
    for i in range(cap):
        ptr = struct.unpack_from("<I", buf, list_off + i * 4)[0]
        out.append(None if ptr == 0 else parse_character(buf, ptr))
    return out


# --------------------------------------------------------------------- CLI

def describe_flags(rec):
    return ",".join(n for n, bit in PLACE_FLAGS if rec["flags"] & bit) or "-"


def print_disasm(instrs, indent="      "):
    for ins in instrs:
        opnd = ", ".join(ins.operands)
        note = ("  ; " + ins.note) if ins.note else ""
        print("%s0x%05X  %-22s %s%s" % (indent, ins.offset, ins.name, opnd, note))


def dump_frames(buf, frames, const_entries, do_actions, label):
    for fi, items in enumerate(frames):
        if not items:
            continue
        print("  frame %d (%s):" % (fi, label))
        for kind, data in items:
            if kind == "FrameLabel":
                print("    FrameLabel %r flags=0x%X frame_id=%d"
                      % (data["name"], data["flags"], data["frame_id"]))
            elif kind == "PlaceObject":
                extra = "matrix=[%s]" % " ".join("%.4g" % v for v in data["matrix"])
                print("    PlaceObject depth=%d char=%d name=%r flags=[%s] %s"
                      % (data["depth"], data["character"], data["name"],
                         describe_flags(data), extra))
                if do_actions:
                    for f, kc, ip in data["clip_events"]:
                        print("      clip event flags=0x%X key=%d @0x%X" % (f, kc, ip))
                        print_disasm(disassemble_block(buf, ip, const_entries))
            elif kind == "RemoveObject":
                print("    RemoveObject depth=%d" % data["depth"])
            elif kind == "BackgroundColor":
                print("    BackgroundColor rgba=%s" % (data["rgba"],))
            elif kind == "Action":
                ip = data["instructions_at"]
                print("    Action @0x%X" % ip)
                if do_actions:
                    print_disasm(disassemble_block(buf, ip, const_entries))
            elif kind == "InitAction":
                ip = data["instructions_at"]
                print("    InitAction sprite=%d @0x%X" % (data["sprite"], ip))
                if do_actions:
                    print_disasm(disassemble_block(buf, ip, const_entries))
            else:
                print("    %s %r" % (kind, data))


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1
    apt_path = argv[1]
    const_path = os.path.splitext(apt_path)[0] + ".const"
    buf = open(apt_path, "rb").read()
    const_data = open(const_path, "rb").read()
    magic = buf[:10].decode("latin-1")
    if not magic.startswith("Apt Data"):
        raise SystemExit("not an apt file: %r" % magic)
    entry_offset, const_entries = parse_const(const_data)
    movie = parse_character(buf, entry_offset)
    if movie["type"] != "Movie":
        raise SystemExit("entry_offset 0x%X is %s, not Movie"
                         % (entry_offset, movie["type"]))
    chars = read_characters(buf, movie)

    do_frames = "--frames" in argv
    do_actions = "--actions" in argv
    do_labels = "--labels" in argv

    print("%s: magic=%r size=%d, const=%d entries, movie@0x%X"
          % (os.path.basename(apt_path), magic, len(buf), len(const_entries),
             entry_offset))
    print("  stage %dx%d, %d ms/frame, %d frames, %d characters"
          % (movie["screen_width"], movie["screen_height"],
             movie["ms_per_frame"], len(movie["frames"]), len(chars)))
    print("characters:")
    for i, c in enumerate(chars):
        if c is None:
            print("  [%2d] <null>" % i)
            continue
        extra = ""
        if c["type"] in ("Sprite", "Movie"):
            extra = " frames=%d" % len(c.get("frames", []))
        elif c["type"] == "Button":
            extra = " actions=%d" % len(c.get("button_actions", []))
        elif c["type"] == "Text":
            f = c.get("f0", 0)
            s = read_cstr(buf, f) if 0 < f < len(buf) else ""
            extra = " bounds=%s %r" % (
                ["%.4g" % v for v in c["bounds"]] if c["bounds"] else None, s)
        print("  [%2d] %-10s @0x%05X sig=%s%s"
              % (i, c["type"], c["offset"], c["sig_ok"], extra))

    if do_labels:
        print("labels / strings in apt:")
        seen = set()
        for off in range(0, len(buf) - 4):
            pass
    if do_frames or do_actions:
        print()
        print("main timeline:")
        dump_frames(buf, movie["frames"], const_entries, do_actions, "main")
        for i, c in enumerate(chars):
            if c is None:
                continue
            if c["type"] == "Sprite":
                print()
                print("sprite [%d] @0x%05X timeline:" % (i, c["offset"]))
                dump_frames(buf, c["frames"], const_entries, do_actions,
                            "sprite %d" % i)
            elif c["type"] == "Button" and c.get("button_actions"):
                print()
                print("button [%d] actions:" % i)
                for a in c["button_actions"]:
                    print("  flags=0x%02X keycode=%d @0x%X"
                          % (a["flags"], a["keycode"], a["instructions_at"]))
                    if do_actions:
                        print_disasm(disassemble_block(buf, a["instructions_at"],
                                                       const_entries))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
