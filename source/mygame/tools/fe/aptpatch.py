"""Patch optionsMain.apt/.const: add a fifth Options row ("Recomp Settings")
and the ten-row page it opens.

Every pointer inside .apt/.const is an absolute file offset, so new records are
appended past EOF and referenced; only a few in-place fields change.

Hard-won rules (see APT_NOTES.md, b1..b11):

  * a *new* Action item in frame 13 kills the shipped menu (every build that
    had one left the red bar on the first row with no key handling), so this
    version adds no frame action anywhere except the page's own frame 40;
  * the callbacks are defined by script appended to the fifth row's own clip
    action block, i.e. inside frame 9 when that button is constructed. If that
    script ever fails only the new row is affected, the four shipped rows are
    placed before it;
  * `this` does not exist in these scripts: the shipped code always writes the
    full `_level0.mcFG.<x>` path, so push_path() does the same;
  * InitArray builds arrays in *reverse push order* (the shipped block pushes
    `normal, normal, normal, focus` and the bar lands on row 0);
  * frame 13's 0x1 block (initState, four entries) is left untouched, and the
    0x200 block only gains a fifth name in controls_param, so initUI() still
    initialises the shipped four controls and calls setEnable(true).

Usage: python aptpatch.py <src dir> <out dir>
"""
import struct
import sys
import os

GS_BLOCK = (0x3D10, 0x3DAE)      # gameSettings clip action, verified by disasm
F9_LIST = 0x15A4                 # item pointer arrays of frames 9 / 13
F13_LIST = 0x15C0
FRAMES = 0xC7C                   # the 44 frame records themselves

ROW5_DEPTH = 17                  # as shipped: the row sits under the graphics at 28 / 34
ROW5_Y = 357.9
PAGE_FRAME = 40                  # an empty frame of the shipped timeline
PAGE_DEPTH0 = 41                 # page rows take 41, 43, ... 59
PAGE_Y0 = 95.0                   # ten rows, 36 px apart -> 95 .. 419
PAGE_PITCH = 36.0
MENU_DEPTH = 15                  # the optionsMenu's own depth in frame 13

SIG = struct.pack("<II", 0x98765432, 0x12345678)   # DefineFunction epilogue

# One change at a time: each of these was a separate suspect for the dead menu.
ADD_CONTROLS5 = True     # frame 13's controls_param lists the fifth name
ADD_CALLBACKS = False    # script inside the fifth row's clip action
ADD_PAGE = False         # frame 40: the ten-row page

PAGE = [("recompVideo", "Video"),
        ("recompGameplay", "Gameplay"),
        ("recompHud", "HUD"),
        ("recompEffects", "Effects"),
        ("recompAudio", "Audio"),
        ("recompControls", "Controls"),
        ("recompMods", "Mods"),
        ("recompCheats", "Cheats"),
        ("recompGeneral", "General"),
        ("recompBack", "Back")]


class Const:
    def __init__(self, data):
        if data[:17] != b"Apt constant file":
            raise SystemExit("bad const magic")
        self.entry_offset, self.count, _ = struct.unpack_from("<III", data, 20)
        self.entries = []
        pos = 32
        for _ in range(self.count):
            t = struct.unpack_from("<I", data, pos)[0]
            raw = struct.unpack_from("<I", data, pos + 4)[0]
            pos += 8
            if t == 1:
                self.entries.append([1, data[raw:data.find(b"\x00", raw)].decode("latin-1")])
            elif t == 5:
                self.entries.append([5, bool(raw & 0xFF)])
            elif t == 6:
                self.entries.append([6, struct.unpack("<f", struct.pack("<I", raw))[0]])
            elif t == 7:
                self.entries.append([7, struct.unpack("<i", struct.pack("<I", raw))[0]])
            else:
                self.entries.append([t, raw])

    def find(self, value, t=1):
        for i, e in enumerate(self.entries):
            if e[0] == t and e[1] == value:
                return i
        return None

    def need(self, value, t=1):
        i = self.find(value, t)
        if i is not None:
            return i
        self.entries.append([t, value])
        return len(self.entries) - 1

    def build(self):
        body = bytearray()
        for t, v in self.entries:
            if t == 1:
                body += struct.pack("<II", 1, 0)
            elif t == 5:
                body += struct.pack("<II", 5, 1 if v else 0)
            elif t == 6:
                body += struct.pack("<If", 6, v)
            elif t == 7:
                body += struct.pack("<Ii", 7, v)
            else:
                body += struct.pack("<II", t, v)
        strtab = bytearray()
        base = 32 + len(body)
        offs = {}
        for i, (t, v) in enumerate(self.entries):
            if t != 1:
                continue
            offs[i] = base + len(strtab)
            strtab += v.encode("latin-1") + b"\x00"
            while len(strtab) % 4:
                strtab += b"\x00"
        for i, off in offs.items():
            struct.pack_into("<I", body, i * 8 + 4, off)
        head = b"Apt constant file\x00\x00\x00" + struct.pack(
            "<III", self.entry_offset, len(self.entries), 32)
        return head + bytes(body + strtab)


class Blk:
    """Emitter for an action block body (code plus its out-of-line push lists)."""

    def __init__(self, base):
        self.base = base
        self.code = bytearray()
        self.lists = bytearray()
        self.refs = []              # (field offset in code, offset in lists)

    def _align(self):
        while (self.base + len(self.code)) % 4:
            self.code.append(0)

    def op(self, code):
        self.code.append(code)

    def _push_list(self, vals):
        data = struct.pack("<%dI" % len(vals), *vals)
        while len(self.lists) % 4:
            self.lists.append(0)
        off = len(self.lists)
        self.lists += data
        return off

    def pushd(self, vals):
        # NB: the opcode itself is not aligned; only its operands are.
        self.code.append(0x96)
        self._align()
        self.code += struct.pack("<I", len(vals)) + b"\x00\x00\x00\x00"
        self.refs.append((len(self.code) - 4, self._push_list(vals)))
        while (self.base + len(self.code)) % 4:
            self.code.append(0)

    def gotoframe(self, frame):
        self.code.append(0x81)                      # GotoFrame, u32 frame
        self._align()
        self.code += struct.pack("<I", frame)
        while (self.base + len(self.code)) % 4:
            self.code.append(0)

    def define_fn_begin(self, name_off):
        self.code.append(0x9B)
        self._align()
        self.code += struct.pack("<IIII", name_off, 0, 0, 0)
        self.code += SIG
        return len(self.code) - 12, len(self.code)      # size field, body start

    def end_body(self, size_field, body_start):
        struct.pack_into("<I", self.code, size_field, len(self.code) - body_start)

    def finish(self):
        while len(self.code) % 4:
            self.code.append(0)
        listbase = self.base + len(self.code)
        for field, loff in self.refs:
            struct.pack_into("<I", self.code, field, listbase + loff)
        return bytes(self.code + self.lists)


def main(argv):
    src, out = argv[1], argv[2]
    os.makedirs(out, exist_ok=True)
    orig = open(os.path.join(src, "optionsMain.apt"), "rb").read()
    apt = bytearray(orig)
    const = Const(open(os.path.join(src, "optionsMain.const"), "rb").read())

    def append(data):
        while len(apt) % 4:
            apt.append(0)
        off = len(apt)
        apt.extend(data)
        return off

    def append_str(s):
        while len(apt) % 4:
            apt.append(0)
        off = len(apt)
        apt.extend(s.encode("latin-1") + b"\x00")
        return off

    def new_blk():
        while len(apt) % 4:
            apt.append(0)
        return Blk(len(apt))

    def new_action(blk):
        act = append(blk.finish())
        return append(struct.pack("<II", 1, act))

    def push_path(b, *names):
        """Push the clip _level0.mcFG.<names...>.

        Frame and clip scripts have no `this` variable here (the shipped code
        always writes the full _level0.mcFG. path), so every statement uses
        this helper.
        """
        b.pushd([const.need("_level0")])
        b.op(0x1C)                                   # _level0
        b.pushd([const.need("mcFG")])
        b.op(0x4E)                                   # .mcFG
        for nm in names:
            b.pushd([nm])
            b.op(0x4E)                               # .<name>

    def clone_block(start, end, subs):
        """Copy an action block, re-emitting every push / pool list with subs."""
        block = bytearray(apt[start:end])
        p = 0
        while p < len(block) - 8:
            if block[p] in (0x96, 0x88):
                q = p + 1
                while (start + q) % 4:
                    q += 1
                count, lst_off = struct.unpack_from("<II", block, q)
                vals = list(struct.unpack_from("<%dI" % count, apt, lst_off))
                vals = [subs.get(v, v) for v in vals]
                struct.pack_into("<I", block, q + 4,
                                 append(struct.pack("<%dI" % count, *vals)))
                p = q + 8
            else:
                p += 1
        return append(bytes(block))

    def clone_with_suffix(start, end, subs, emit):
        """Copy a block without its trailing End, append emit(blk) + End."""
        while len(apt) % 4:
            apt.append(0)
        base = len(apt)
        prefix = bytearray(apt[start:end - 1])       # drop the block's End
        pre_refs = []
        p = 0
        while p < len(prefix) - 8:
            if prefix[p] in (0x88, 0x96):
                q = p + 1
                while (base + q) % 4:
                    q += 1
                count, off = struct.unpack_from("<II", prefix, q)
                vals = list(struct.unpack_from("<%dI" % count, apt, off))
                pre_refs.append((q + 4, [subs.get(v, v) for v in vals]))
                p = q + 8
            else:
                p += 1
        blk = Blk(base + len(prefix))
        emit(blk)
        blk.op(0x00)                                 # End of the clip action
        code = bytearray(prefix) + bytes(blk.code)
        lists = bytearray()
        pre_offsets = []
        for field, vals in pre_refs:
            while len(lists) % 4:
                lists.append(0)
            pre_offsets.append((field, len(lists)))
            lists += struct.pack("<%dI" % len(vals), *vals)
        while len(lists) % 4:
            lists.append(0)
        blk_list_base = len(lists)
        lists += bytes(blk.lists)
        listbase = base + len(code)
        for field, loff in pre_offsets:
            struct.pack_into("<I", code, field, listbase + loff)
        for field, loff in blk.refs:
            # blk field offsets are relative to the suffix, which starts after
            # the cloned prefix
            struct.pack_into("<I", code, len(prefix) + field,
                             listbase + blk_list_base + loff)
        if len(apt) != base:
            raise SystemExit("scratch append while building a block")
        apt.extend(bytes(code))
        apt.extend(bytes(lists))
        return base

    # ---- consts ------------------------------------------------------------
    i_label = const.need("Recomp Settings")
    i_name = const.need("recompSettings")
    i_exe = const.need("_level0.mcFG.recompSettings_exe")
    i_back_exe = const.need("_level0.mcFG.recompBack_exe")
    i_noop_exe = const.need("_level0.mcFG.recompNoop")
    i_fnc = const.need("recompSettings_exe")
    i_fnc_back = const.need("recompBack_exe")
    i_fnc_noop = const.need("recompNoop")
    i_goto = const.need("gotoAndPlay")
    i_page_label = const.need("recompPage")
    i_active_label = const.need("active")
    i_zero = const.need(0, t=7)
    i_one = const.need(1, t=7)
    i_two = const.need(2, t=7)
    i_false = const.need(False, t=5)
    i_true = const.need(True, t=5)
    i_visible = const.need("_visible")
    i_roll = const.need("rollCall")
    i_audio = const.need("audioVideo")
    i_credits = const.need("credits")
    i_gs = const.need("gameSettings")
    i_options = const.need("optionsMenu")
    i_ctrl = const.need("controls_param")
    i_def_focus = const.need("default_focus_param")
    i_quotes = const.need('""')
    i_path_param = const.need("control_path_param")
    i_path_val = const.need("_level0.mcFG.")
    i_forward = const.need("forwardKE__param")
    i_init_state = const.need("initState")
    i_normal = const.need("normal")
    i_focus = const.need("focus")
    i_init_ui = const.need("initUI")

    # The game's button blocks keep their strings inside the block's own
    # ConstantPool, and some of those strings also exist elsewhere in .const,
    # so a substitution has to hit every index that holds the same text.
    def all_str(text):
        return [i for i, e in enumerate(const.entries) if e[0] == 1 and e[1] == text]

    def subs_for(label_i, prev_i, next_i, exe_i):
        s = {}
        for text, target in (("$SP_GameSettings", label_i),
                             ("rollCall", prev_i),
                             ("audioVideo", next_i),
                             ("_level0.mcFG.gameSettingsOptions_exe", exe_i)):
            for idx in all_str(text):
                s[idx] = target
        return s

    # ---- shared block builders --------------------------------------------
    page_names = [const.need(clip) for clip, label in PAGE]

    def controls_blk(names, focus_i):
        """A menu's 0x200 block: controls_param, default focus, path, forward."""
        b = new_blk()
        b.pushd([i_ctrl, i_zero])
        b.op(0x42)                                   # InitArray
        b.op(0x1D)                                   # controls_param = []
        for k, nm in enumerate(names):
            b.pushd([i_ctrl])
            b.op(0x1C)                               # controls_param
            b.pushd([const.need(k, t=7), nm])
            b.op(0x4F)                               # [k] = name
        b.pushd([i_def_focus, focus_i])
        b.op(0x1D)
        b.pushd([i_path_param, i_path_val])
        b.op(0x1D)
        b.pushd([i_forward, i_false])
        b.op(0x1D)
        b.op(0x00)
        return append(b.finish())

    def init_blk(states):
        """A menu's 0x1 block: initState = [...]; this.initUI(initState).

        states are in array order; InitArray reverses the push order, so they
        are pushed backwards to make initState[0] the first state.
        """
        b = new_blk()
        b.pushd([i_init_state] + states[::-1] + [const.need(len(states), t=7)])
        b.op(0x42)                                   # InitArray
        b.op(0x3C)                                   # DefineLocal initState
        b.pushd([i_init_state])
        b.op(0x1C)
        b.pushd([i_one, const.need("this")])
        b.op(0x1C)
        b.pushd([i_init_ui])
        b.op(0x52)                                   # this.initUI(initState)
        b.op(0x17)                                   # Pop
        b.op(0x00)
        return append(b.finish())

    # ---- the fifth row ----------------------------------------------------
    gs_item = struct.unpack_from("<I", apt, F9_LIST + 3 * 4)[0]
    item = bytearray(apt[gs_item:gs_item + 64])
    if struct.unpack_from("<i", item, 0)[0] != 3:
        raise SystemExit("gameSettings item is not a PlaceObject")
    poa = struct.unpack_from("<I", item, 60)[0]
    cap, lst = struct.unpack_from("<II", apt, poa)
    recs = bytes(apt[lst:lst + 12 * cap])
    if cap != 1:
        raise SystemExit("unexpected clip-action count %d" % cap)
    if apt[GS_BLOCK[1] - 1] != 0x00:
        raise SystemExit("gameSettings block does not end with End")

    fn_name = append_str("")

    def emit_callbacks(b):
        """Define recompSettings_exe / recompBack_exe / recompNoop on mcFG."""
        push_path(b)
        b.pushd([i_fnc])
        sf, bs = b.define_fn_begin(fn_name)
        b.pushd([i_page_label])
        b.pushd([i_one])
        push_path(b)
        b.pushd([i_goto])
        b.op(0x52)                                   # mcFG.gotoAndPlay('recompPage')
        b.op(0x17)                                   # Pop
        b.op(0x00)
        b.end_body(sf, bs)
        b.op(0x4F)                                   # mcFG[fnc] = function

        push_path(b)
        b.pushd([i_fnc_back])
        sf, bs = b.define_fn_begin(fn_name)
        for nm in (i_gs, i_audio, i_credits, i_roll, i_name):
            push_path(b, nm)
            b.pushd([i_visible, i_true])
            b.op(0x4F)
        for nm in page_names:
            push_path(b, nm)
            b.pushd([i_visible, i_false])
            b.op(0x4F)
        b.pushd([i_active_label])
        b.pushd([i_one])
        push_path(b)
        b.pushd([i_goto])
        b.op(0x52)                                   # mcFG.gotoAndPlay('active')
        b.op(0x17)
        b.op(0x00)
        b.end_body(sf, bs)
        b.op(0x4F)

        push_path(b)
        b.pushd([i_fnc_noop])
        sf, bs = b.define_fn_begin(fn_name)
        b.op(0x00)                                   # empty body
        b.end_body(sf, bs)
        b.op(0x4F)

    blk5 = clone_with_suffix(GS_BLOCK[0], GS_BLOCK[1],
                             subs_for(i_label, i_roll, i_gs, i_exe),
                             emit_callbacks if ADD_CALLBACKS else (lambda b: None))
    recs_new = append(recs[:8] + struct.pack("<I", blk5))
    poa_new = append(struct.pack("<II", cap, recs_new))

    item5 = bytearray(item)
    struct.pack_into("<i", item5, 8, ROW5_DEPTH)         # depth
    struct.pack_into("<f", item5, 16 + 20, ROW5_Y)       # matrix ty
    struct.pack_into("<I", item5, 52, append_str("recompSettings"))
    struct.pack_into("<I", item5, 60, poa_new)
    new_item5 = append(bytes(item5))

    n9 = struct.unpack_from("<i", apt, FRAMES + 9 * 8)[0]
    ptrs9 = list(struct.unpack_from("<%dI" % n9, apt, F9_LIST)) + [new_item5]
    arr9 = append(struct.pack("<%dI" % len(ptrs9), *ptrs9))
    struct.pack_into("<iI", apt, FRAMES + 9 * 8, len(ptrs9), arr9)

    # ---- frame 13: only controls_param gains the fifth name ----------------
    n13 = struct.unpack_from("<i", apt, FRAMES + 13 * 8)[0]
    ptrs13 = list(struct.unpack_from("<%dI" % n13, apt, F13_LIST))
    menu_item = None
    for p in ptrs13:
        if struct.unpack_from("<I", apt, p)[0] == 3 and \
           struct.unpack_from("<i", apt, p + 8)[0] == MENU_DEPTH:
            menu_item = p
    if menu_item is None:
        raise SystemExit("optionsMenu place object not found in frame 13")
    mpoa = struct.unpack_from("<I", apt, menu_item + 60)[0]
    mcap, mlst = struct.unpack_from("<II", apt, mpoa)
    main_hits = 0
    if ADD_CONTROLS5:
        main_blk = controls_blk([i_gs, i_audio, i_credits, i_roll, i_name], i_quotes)
        for i in range(mcap):
            rec = mlst + 12 * i
            if int.from_bytes(apt[rec:rec + 3], "little") == 0x200:
                struct.pack_into("<I", apt, rec + 8, main_blk)
                main_hits += 1
        if main_hits != 1:
            raise SystemExit("frame 13 controls_param record patched %d of 1" % main_hits)

    # ---- neighbours: rollCall's down step becomes the fifth row -------------
    def resolve(ptr, pool):
        e = const.entries[ptr]
        if e[0] == 8 and e[1] < len(pool):
            return const.entries[pool[e[1]]]
        return e

    hits = 0
    for start in (0x3D10, 0x3DB0, 0x3E50, 0x3EF0):
        pool = []
        p = start
        while p < 0x4200:
            code = apt[p]
            if code in (0x88, 0x96):
                q = p + 1
                while q % 4:
                    q += 1
                cnt, lst2 = struct.unpack_from("<II", apt, q)
                if code == 0x88:
                    pool = list(struct.unpack_from("<%dI" % cnt, apt, lst2))
                elif cnt == 2:
                    v0 = resolve(struct.unpack_from("<I", apt, lst2)[0], pool)
                    v1 = resolve(struct.unpack_from("<I", apt, lst2 + 4)[0], pool)
                    if v0 == [7, 1] and v1 == [1, "gameSettings"]:
                        struct.pack_into("<I", apt, lst2 + 4, i_name)   # roll.down
                        hits += 1
                p = q + 8
            elif code == 0x00:
                break
            else:
                p += 1
    if hits != 1:
        raise SystemExit("neighbour edit found %d of 1" % hits)

    # ---- neighbours: gameSettings' up step becomes the fifth row too -------
    # The shipped ring at the top is gameSettings <-> rollCall, so up on
    # gameSettings wraps straight to rollCall and skips the new row. Down
    # reaches it (rollCall.down), up does not: the ring is only half closed.
    # The push list is cloned, not edited in place - const[317]='rollCall' is
    # shared with other blocks, so only this one pointer is re-aimed.
    gs_up_hits = 0
    pool = []
    p = GS_BLOCK[0]
    while p < GS_BLOCK[1] - 8:
        code = apt[p]
        if code in (0x88, 0x96):
            q = p + 1
            while q % 4:
                q += 1
            cnt, lst2 = struct.unpack_from("<II", apt, q)
            if code == 0x88:
                pool = list(struct.unpack_from("<%dI" % cnt, apt, lst2))
            elif cnt == 2:
                v0 = resolve(struct.unpack_from("<I", apt, lst2)[0], pool)
                v1 = resolve(struct.unpack_from("<I", apt, lst2 + 4)[0], pool)
                if v1 == [1, "rollCall"] and v0[1] == 0:
                    struct.pack_into("<I", apt, q + 4,
                                     append(struct.pack("<II", i_zero, i_name)))
                    gs_up_hits += 1
            p = q + 8
        elif code == 0x00:
            break
        else:
            p += 1
    if gs_up_hits != 1:
        raise SystemExit("gameSettings up-neighbour edit found %d of 1" % gs_up_hits)

    if not ADD_PAGE:
        out_apt = bytes(apt)
        open(os.path.join(out, "optionsMain.apt"), "wb").write(out_apt)
        open(os.path.join(out, "optionsMain.const"), "wb").write(const.build())
        print("ok (no page): apt %d -> %d bytes, controls5=%d callbacks=%d"
              % (len(orig), len(apt), ADD_CONTROLS5, ADD_CALLBACKS))
        return 0

    # ---- frame 40: the page ------------------------------------------------
    page_items = []
    label_name = append_str("recompPage")      # FrameLabel stores a string pointer
    label_item = append(struct.pack("<IIII", 2, label_name, 0x70000, PAGE_FRAME))
    page_items.append(label_item)

    for k, (clip, label) in enumerate(PAGE):
        label_i = const.need(label)
        prev_i = const.need(PAGE[k - 1][0])
        next_i = const.need(PAGE[(k + 1) % len(PAGE)][0])
        exe_i = i_back_exe if clip == "recompBack" else i_noop_exe
        s = subs_for(label_i, prev_i, next_i, exe_i)
        blk_row = clone_block(GS_BLOCK[0], GS_BLOCK[1], s)
        recs_row = append(recs[:8] + struct.pack("<I", blk_row))
        poa_row = append(struct.pack("<II", cap, recs_row))
        it = bytearray(item)
        struct.pack_into("<i", it, 8, PAGE_DEPTH0 + 2 * k)
        struct.pack_into("<f", it, 16 + 20, PAGE_Y0 + PAGE_PITCH * k)
        struct.pack_into("<I", it, 52, append_str(clip))
        struct.pack_into("<I", it, 60, poa_row)
        page_items.append(append(bytes(it)))

    # the page's menu: frame 13's place object with its blocks replaced
    mit = bytearray(apt[menu_item:menu_item + 64])
    mpoa = struct.unpack_from("<I", mit, 60)[0]
    mcap, mlst = struct.unpack_from("<II", apt, mpoa)
    mrecs = [bytearray(apt[mlst + 12 * i: mlst + 12 * i + 12]) for i in range(mcap)]

    mblk_off = controls_blk(page_names, page_names[0])
    iblk_off = init_blk([i_focus] + [i_normal] * (len(page_names) - 1))

    replaced = {0x200: 0, 0x1: 0}
    for r in mrecs:
        flags = int.from_bytes(r[0:3], "little")
        if flags in replaced:
            struct.pack_into("<I", r, 8,
                             mblk_off if flags == 0x200 else iblk_off)
            replaced[flags] += 1
    if replaced != {0x200: 1, 0x1: 1}:
        raise SystemExit("page menu records not found (%r)" % replaced)
    new_mlst = append(b"".join(bytes(r) for r in mrecs))
    new_mpoa = append(struct.pack("<II", mcap, new_mlst))
    struct.pack_into("<I", mit, 60, new_mpoa)
    page_items.append(append(bytes(mit)))

    # hide the five main rows on arrival, then stop
    hid = new_blk()
    for nm in (i_gs, i_audio, i_credits, i_roll, i_name):
        push_path(hid, nm)
        hid.pushd([i_visible, i_false])
        hid.op(0x4F)
    hid.op(0x07)                                     # Stop
    hid.op(0x00)
    page_items.append(new_action(hid))

    page_arr = append(struct.pack("<%dI" % len(page_items), *page_items))

    # ---- frame 40's item array --------------------------------------------
    n40 = struct.unpack_from("<i", apt, FRAMES + PAGE_FRAME * 8)[0]
    if n40 != 0:
        raise SystemExit("frame %d is not empty (%d items)" % (PAGE_FRAME, n40))
    struct.pack_into("<iI", apt, FRAMES + PAGE_FRAME * 8, len(page_items), page_arr)

    open(os.path.join(out, "optionsMain.apt"), "wb").write(bytes(apt))
    open(os.path.join(out, "optionsMain.const"), "wb").write(const.build())
    print("ok: apt %d -> %d bytes, const %d entries / %d bytes"
          % (len(orig), len(apt), len(const.entries),
             os.path.getsize(os.path.join(out, "optionsMain.const"))))
    print("   page rows %d, frame %d, frame 13 items %d (unchanged)"
          % (len(PAGE), PAGE_FRAME, len(ptrs13)))
    return 0


def _old_tail(apt, const, originals, i_name):
    hits = 0
    for start in (0x3D10, 0x3DB0, 0x3E50, 0x3EF0):
        pool = []
        p = start
        while p < 0x4200:
            code = apt[p]
            if code in (0x88, 0x96):
                q = p + 1
                while q % 4:
                    q += 1
                cnt, lst2 = struct.unpack_from("<II", apt, q)
                if code == 0x88:
                    pool = list(struct.unpack_from("<%dI" % cnt, apt, lst2))
                elif cnt == 2:
                    v0 = resolve(struct.unpack_from("<I", apt, lst2)[0], pool)
                    v1 = resolve(struct.unpack_from("<I", apt, lst2 + 4)[0], pool)
                    if v0 == [7, 1] and v1 == [1, "gameSettings"]:
                        struct.pack_into("<I", apt, lst2 + 4, i_name)   # roll.down
                        hits += 1
                p = q + 8
            elif code == 0x00:
                break
            else:
                p += 1
    if hits != 1:
        raise SystemExit("neighbour edit found %d of 1" % hits)

    open(os.path.join(out, "optionsMain.apt"), "wb").write(bytes(apt))
    open(os.path.join(out, "optionsMain.const"), "wb").write(const.build())
    print("ok: apt %d -> %d bytes, const %d entries / %d bytes"
          % (len(orig), len(apt), len(const.entries),
             os.path.getsize(os.path.join(out, "optionsMain.const"))))
    print("   page rows %d, frame %d, frame 13 items %d (unchanged)"
          % (len(PAGE), PAGE_FRAME, len(ptrs13)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
