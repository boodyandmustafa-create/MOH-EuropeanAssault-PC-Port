"""Install the local viewport optimization into a generated USA build."""
from pathlib import Path
import sys


def install(gen):
    # USA split render loop: EBP is the player index, EBX is also
    # the actor count in the inner loop. Never truncate the actor list.
    marker = "loc_00080C0E: ;"
    chunk = next((f for f in gen.glob("recomp_0*.c") if marker in f.read_text()), None)
    if chunk is None:
        sys.exit("USA multiplayer render loop not found")
    body = chunk.read_text()
    if body.count(marker) != 1 or body.count("loc_00080CD4: ;") != 1:
        sys.exit("Unexpected multiplayer renderer layout")
    hook = marker + """
    {
        extern volatile long g_netplay_view;
        long view = g_netplay_view;
        /* The camera's rectangle follows controller assignment, which
         * need not match player iteration order. Use the same table as
         * the following guest code. Keep shared and unusual layouts. */
        if ((ebx == 2 && view >= 1 && view <= 2) ||
            (ebx == 4 && view >= 5 && view <= 8)) {
            uint32_t index = MEM32(eax + 0x39E8);
            if (index >= 1 && index <= 11) {
                uint32_t rect = 0x3C2FD0 + index * 0x70;
                float x = MEMF(rect + 0x40), y = MEMF(rect + 0x44);
                float w = MEMF(rect + 0x58), h = MEMF(rect + 0x5C);
                if (h >= 236 && h <= 242) {
                    if (ebx == 2 && w == 640 && view != 1 + (y > 120))
                        goto loc_00080CD4;
                    if (ebx == 4 && w >= 318 && w <= 322 &&
                        view != 5 + (x > 160) + 2 * (y > 120))
                        goto loc_00080CD4;
                    extern volatile long g_lan_listener;
                    g_lan_listener=(long)ebp+1;
                }
            }
        }
    }"""
    previous = hook
    marker4 = "                    if (ebx == 4 && w >= 318"
    hook = hook.replace("            uint32_t index =", """            static unsigned order, seen;
            if (!ebp) order = seen = 0;
            uint32_t index =""").replace(marker4, """                    /* Publish a complete controller-to-actor permutation only. */
                    if (ebx == 4 && ebp < 4 && w >= 318 && w <= 322) {
                        extern volatile long g_lan_actor_order;
                        unsigned seat = (x > 160) + 2 * (y > 120);
                        order |= (ebp + 1u) << (seat * 4);
                        seen |= 1u << seat;
                        if (ebp == 3 && seen == 15) g_lan_actor_order = (long)order;
                    }
""" + marker4)
    mapped = hook
    hook = marker + """
    {
        extern volatile long g_online_return, g_netplay_view;
        long view = g_netplay_view;
        /* Never submit a scene while the native menu stack unwinds.
         * The simulation and the movie player run outside this loop. */
        if (g_online_return) goto loc_00080CD4;
        if (view && ebx > 1) {
            /* During a map change the guest can temporarily disagree
             * with the roster. Wait for a known local rectangle. */
            if (!((ebx == 2 && view >= 1 && view <= 2) ||
                  (ebx == 4 && view >= 5 && view <= 8)))
                goto loc_00080CD4;
            static unsigned order, seen;
            if (!ebp) order = seen = 0;
            uint32_t index = MEM32(eax + 0x39E8);
            if (index < 1 || index > 11) goto loc_00080CD4;
            uint32_t rect = 0x3C2FD0 + index * 0x70;
            float x = MEMF(rect + 0x40), y = MEMF(rect + 0x44);
            float w = MEMF(rect + 0x58), h = MEMF(rect + 0x5C);
            if (!(h >= 236 && h <= 242)) goto loc_00080CD4;
            if (ebx == 2) {
                if (w != 640 || view != 1 + (y > 120)) goto loc_00080CD4;
            } else {
                if (!(w >= 318 && w <= 322) || ebp >= 4) goto loc_00080CD4;
                extern volatile long g_lan_actor_order;
                unsigned seat = (x > 160) + 2 * (y > 120);
                order |= (ebp + 1u) << (seat * 4);
                seen |= 1u << seat;
                if (ebp == 3 && seen == 15) g_lan_actor_order = (long)order;
                if (view != 5 + seat) goto loc_00080CD4;
            }
            extern volatile long g_lan_listener;
            g_lan_listener = (long)ebp + 1;
        }
    }"""
    # During loading the client can briefly receive the single-camera pass
    # before its assigned split rectangle exists. Never expand that pass.
    before_guard = hook
    hook = hook.replace("        if (view && ebx > 1) {", """
        extern int netplay_waiting_camera(void);
        if (view && ebx == 1 && netplay_waiting_camera()) goto loc_00080CD4;
        if (view && ebx > 1) {""")
    previous_guard = hook
    hook = hook.replace("(ebx == 4 && view >= 5 && view <= 8)",
                        "((ebx == 3 || ebx == 4) && view >= 5 && view <= 4 + ebx)")
    hook = hook.replace("if (ebp == 3 && seen == 15)", "if (ebp + 1 == ebx && seen == (1u << ebx) - 1)")
    if previous_guard in body:
        chunk.write_text(body.replace(previous_guard,hook))
        return
    if before_guard in body:
        chunk.write_text(body.replace(before_guard,hook))
        return
    if hook in body:
        return
    if mapped in body:
        chunk.write_text(body.replace(mapped,hook))
        return
    if previous in body:
        chunk.write_text(body.replace(previous,hook))
        return
    # Upgrade the version that only skipped remote scene passes.
    old = previous.replace("                    extern volatile long g_lan_listener;\n                    g_lan_listener=(long)ebp+1;\n", "")
    if old in body:
        chunk.write_text(body.replace(old,hook))
        return
    if not body.startswith(marker + "\n    esi = eax;", body.index(marker)):
        sys.exit("Unexpected edits at multiplayer render loop entry")
    chunk.write_text(body.replace(marker, hook))


def install_audio(gen):
    # Only the sound system's nearest-player queries. The same guest
    # helper is used for AI and gameplay and must stay intact elsewhere.
    sites = {0x141B9C,0x141C68,0x141D11,0x141DE7,0x148B95,0x1496FD,0x14988A}
    pending = {}
    for path in gen.glob("recomp_0*.c"):
        body = path.read_text()
        if "sub_00130D50" not in body:
            continue
        for ret in tuple(sites):
            marker = f"loc_{ret:08X}: ;"
            if marker not in body:
                continue
            if f"0x{ret:08X}u); RECOMP_ABI_CALL(0x00130D50u" not in body:
                sys.exit("Unexpected sound query layout")
            sites.remove(ret)
            hook = marker + """
    {
        extern volatile long g_lan_listener;
        unsigned index=(unsigned)g_lan_listener-1u;
        if (index<4 && index<MEM32(0x3E8D54)) {
            uint32_t actor=MEM32(0x3E8D08+4*index);
            if (actor>=0x80000000u && actor<0x83fffb00u && MEM32(actor)==0x319950)
                eax=actor;
        }
    }"""
            if hook not in body:
                body=body.replace(marker,hook)
                pending[path]=body
    if sites:
        sys.exit("Missing multiplayer sound queries")
    for path,body in pending.items():
        path.write_text(body)


def install_presentation(gen):
    # Both MP_Stats formatters use the same temporary string at esp+0x24
    # plus three unpopped arguments. Never edit the saved profile.
    # Use the original callback exits (both restore ESI). The movie
    # player is synchronous and has one return site at 0x13738B.
    edits = {
        0x11EFAC: "\n    { extern void game_remote_stride(uint32_t); game_remote_stride(esi); }",
        0x80C2B: "\n    { extern void game_remote_draw(int); game_remote_draw(1); }",
        0x80CD4: "\n    { extern void game_remote_draw(int); game_remote_draw(0); }",
        0xA40FB: "\n    { extern int game_fire_pending(uint32_t,int); game_fire_pending(edi,0); }",
        0xA4336: "\n    { extern int game_fire_pending(uint32_t,int); game_fire_pending(eax,0); }",
        0xA41ED: "\n    { extern int game_fire_pending(uint32_t,int); if (game_fire_pending(esi,1)) goto loc_000A427B; }",
        0x187F75: "\n    { extern int game_fire_pending(uint32_t,int); game_fire_pending(ecx,-1); }",
        0x187F6D: "\n    { extern int game_fire_pending(uint32_t,int); game_fire_pending(ecx,-1); }",
        0x189C9B: "\n    { extern int game_fire_pending(uint32_t,int); game_fire_pending(esi,-1); }",
        # Both pool allocation branches converge with ECX pointing at
        # the node and four saved registers below the caller's stack.
        0x1B0C48: "\n    { extern void game_bind_gun_voice(uint32_t,uint32_t); game_bind_gun_voice(ecx+8,esp+16); }",
        0x1B1272: "\n    { extern void game_check_gun_voice(uint32_t); game_check_gun_voice(ebp); }",
        0x1B0B00: "\n    { extern void game_listener_emitter(uint32_t); game_listener_emitter(esp); }",
        0x183C90: "\n    { extern void game_online_shot(uint32_t); game_online_shot(esp); }",
        0x136DA0: "\n    { extern void game_movie_begin(void); game_movie_begin(); }",
        0x13738B: "\n    { extern void game_movie_end(void); game_movie_end(); }",
    }
    callbacks = {0x7F260: 0x7F2E7, 0x179100: 0x179187}
    edits.update(callbacks)
    # Supply the two values before the USA results code sorts the rows.
    for site in (0x1753F6, 0x1756D0):
        edits[site] = """
    {
        extern int netplay_result_row(unsigned, int *, int *);
        int score, points;
        if (netplay_result_row(esi, &score, &points)) {
            edx=(uint32_t)score;
            MEM32(edi+4)=(uint32_t)points;
        }
    }"""
    # After enemy identification, use the game's own tracking-disabled
    # branch. Forget the old target so enabling it cannot replay a turn.
    edits[0x11C65E] = """
    {
        extern volatile long g_auto_aim;
        if (!g_auto_aim) {
            MEM32(edi+0x190)=0;
            MEM32(edi+0x1B0)=MEM32(edi+0x1B4)=0;
            goto loc_0011C6C7;
        }
    }"""
    # MedkitCount formats the campaign inventory into a shared HUD string.
    # Return a zero only for multiplayer and leave actual inventory alone.
    edits[0x158650] = """
    {
        extern int netplay_active;
        if (netplay_active || (MEM32(0x3888C0)==0x3864D8 && (MEM8(0x3864D8+0x1ED4)&0x10))) {
            eax=0x51D63C;
            MEM8(eax)='0';
            MEM8(eax+1)=0;
            esp+=4;
            return;
        }
    }"""
    # Actor name getter. EAX is the zero-based seat returned by the
    # actor's controller lookup. Keep the profile untouched, even if
    # several seats share the same local profile.
    edits[0x12146C] = """
    {
        extern int netplay_result_name(unsigned, char *);
        extern uint32_t xbox_HeapAlloc(uint32_t, uint32_t);
        static uint32_t names;
        char label[16];
        if (eax<4 && netplay_result_name(eax,label)) {
            if (!names) names=xbox_HeapAlloc(4*16,16);
            if (names) {
                eax=names+eax*16;
                for (unsigned j=0;j<16;j++) {
                    MEM8(eax+j)=label[j];
                    if (!label[j]) break;
                }
                esp+=4;
                return;
            }
        }
    }"""
    for site in (0x1754D5, 0x1757A8):
        edits[site] = """
    {
        extern int netplay_result_name(unsigned, char *);
        char label[16];
        if (netplay_result_name(MEM32(esi), label)) {
            unsigned n=0;
            do { MEM8(esp+0x30+n)=label[n]; } while (label[n++] && n<16);
            eax=n-1;
        }
    }"""
    # Two non-spatial sound paths bypass the nearest-listener helper
    # and fall back to the first actor. Both converge here before mixing.
    for site in (0x149707, 0x149894):
        edits[site] = """
    {
        extern uint32_t lan_local_actor(uint32_t);
        eax=lan_local_actor(eax);
    }"""
    pending = {}
    for path in gen.glob("recomp_0*.c"):
        body = path.read_text()
        for site in tuple(edits):
            marker = f"loc_{site:08X}: ;"
            if marker not in body:
                continue
            edit = edits.pop(site)
            if site in callbacks:
                start = body.index(marker)
                end = body.index("    PUSH32(esp, esi);",start) + len("    PUSH32(esp, esi);")
                if end-start>500 or f"loc_{edit:08X}: ;" not in body[start:start+6000]:
                    sys.exit("Unexpected movie callback layout")
                # Upstream 0.9.4 already installs the callback in its generated code.
                callback = body[start:body.index(f"loc_{edit:08X}: ;", start)]
                if "game_movie_skip_pressed" in callback and f"goto loc_{edit:08X};" in callback:
                    continue
                marker = body[start:end]
                edit = ("\n    { extern int game_movie_skip_pressed(void); "
                        f"if (game_movie_skip_pressed()) goto loc_{edit:08X}; }}")
            replacement = marker + edit
            if replacement not in body:
                body = body.replace(marker, replacement)
                pending[path] = body
    if edits:
        sys.exit("Missing USA presentation hooks")
    for path, body in pending.items():
        path.write_text(body)


if __name__ == "__main__":
    folder = Path(__file__).resolve().parents[1] / "src/recomp/gen"
    install(folder)
    install_audio(folder)
    install_presentation(folder)
