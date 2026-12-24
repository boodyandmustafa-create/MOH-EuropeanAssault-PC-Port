"""Puts the hooks of src/comp_keep.c into the generated code (marker CELLKEEP). Safe to run again: does nothing when they are there."""
import sys
G = 'src/recomp/gen/recomp_0031.c'
s = open(G, encoding='utf-8', newline='').read()
nl = '\r\n' if '\r\n' in s else '\n'
if 'CELLKEEP' in s:
    print('already patched'); sys.exit(0)
s = s.replace('\r\n', '\n')

def cut(name):
    a = s.index('\nvoid %s(void)\n' % name)
    b = s.find('\nvoid sub_', a + 10)
    return a, b

def rep(fn, old, new, count=1):
    global s
    a, b = cut(fn)
    body = s[a:b]
    assert body.count(old) == count, (fn, old[:70], body.count(old))
    s = s[:a] + body.replace(old, new) + s[b:]

# constructor: slots, list nodes
rep('sub_0010AAE0', '{ extern uint32_t game_comp_pool_init(void); game_comp_pool_init(); }',
    '{ extern uint32_t game_comp_pool_init(void); game_comp_pool_init(); } { extern void game_comp_new(uint32_t); game_comp_new(esi); } /* CELLKEEP */')
rep('sub_0010AAE0', '{ extern uint32_t game_comp_pool_n(void); PUSH32(esp, game_comp_pool_n() * 0x130u); }',
    '{ extern uint32_t game_comp_slots(void); PUSH32(esp, game_comp_slots() * 0x130u); } /* CELLKEEP */')
rep('sub_0010AAE0', '{ extern uint32_t game_comp_pool_n(void); MEM32(edi + 8) = game_comp_pool_n(); }',
    '{ extern uint32_t game_comp_slots(void); MEM32(edi + 8) = game_comp_slots(); } /* CELLKEEP */')
rep('sub_0010AAE0', '    PUSH32(esp, 0x19);\n    ecx = edi;\n    MEM8(esi + 0x218) = LO8(ebx);\n',
    '    { extern uint32_t game_comp_loaded_nodes(void); PUSH32(esp, game_comp_loaded_nodes()); } /* CELLKEEP, was 0x19 */\n    ecx = edi;\n    MEM8(esi + 0x218) = LO8(ebx);\n')
rep('sub_0010AAE0', '    PUSH32(esp, 0x1A);\n    ecx = esi + 0x1F0;\n',
    '    { extern uint32_t game_comp_delete_nodes(void); PUSH32(esp, game_comp_delete_nodes()); } /* CELLKEEP, was 0x1A */\n    ecx = esi + 0x1F0;\n')

# loader: gate, block, a cell loaded ahead of need stays hidden
rep('sub_0010A750', '''    _fa = (uint32_t)(MEM32(edi + 0x12C)) & 0xFFFFFFFFu; { extern uint32_t game_comp_pool_n(void); _fb = (uint32_t)(game_comp_pool_n()) & 0xFFFFFFFFu; }
''', '''    { extern int game_comp_gate(uint32_t, uint32_t); if (!game_comp_gate(edi, esi)) goto loc_0010A8AC; } /* CELLKEEP: a slot and memory for this cell */
    _fa = (uint32_t)(MEM32(edi + 0x12C)) & 0xFFFFFFFFu; { extern uint32_t game_comp_slots(void); _fb = (uint32_t)(game_comp_slots()) & 0xFFFFFFFFu; }
''')
rep('sub_0010A750', '''loc_0010A8EA: ;
    eax = MEM32(edi + 0x138);
''', '''loc_0010A8EA: ;
    { extern uint32_t game_comp_block_alloc(uint32_t, uint32_t); uint32_t _b = game_comp_block_alloc(edi, esi); if (_b) { eax = _b; MEM32(esi + 0x24) = eax; goto loc_0010A901; } } /* CELLKEEP */
    eax = MEM32(edi + 0x138);
''')
rep('sub_0010A750', '''loc_0010AA79: ;
''', '''loc_0010AA79: ;
    { extern void game_comp_registered(uint32_t); game_comp_registered(edi); } /* CELLKEEP: loaded ahead of need = hidden */
''')

# freeing: a deleted cell, a cancelled load (two states)
rep('sub_0010A4E0', '''    MEM32(esi + 0x124) = ebp;
    ecx = MEM32(esi + 0x144);
    eax = MEM32(edi + 0xC);
    edx = MEM32(esi + 0x138);
    ecx--;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fb = (_fa == 0x7FFFFFFFu); /* dec result/SF/OF; CF unchanged */
    MEM32(esi + 0x144) = ecx;
    MEM32(eax) = edx;
    MEM32(esi + 0x138) = eax;
''', '''    MEM32(esi + 0x124) = ebp;
    { extern int game_comp_block_free(uint32_t, uint32_t, uint32_t); if (!game_comp_block_free(esi, MEM32(edi + 0xC), ebp)) { /* CELLKEEP */
    ecx = MEM32(esi + 0x144);
    eax = MEM32(edi + 0xC);
    edx = MEM32(esi + 0x138);
    ecx--;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fb = (_fa == 0x7FFFFFFFu); /* dec result/SF/OF; CF unchanged */
    MEM32(esi + 0x144) = ecx;
    MEM32(eax) = edx;
    MEM32(esi + 0x138) = eax;
    } }
''')
rep('sub_0010A1A0', '''loc_0010A285: ;
''', '''loc_0010A285: ;
    { extern int game_comp_block_free(uint32_t, uint32_t, uint32_t); if (game_comp_block_free(edi, MEM32(esi + 0x24), 0)) { MEM32(esi + 0x24) = ebx; goto loc_0010A2A6; } } /* CELLKEEP */
''')
rep('sub_0010A1A0', '''loc_0010A2BB: ;
''', '''loc_0010A2BB: ;
    { extern int game_comp_block_free(uint32_t, uint32_t, uint32_t); if (game_comp_block_free(edi, MEM32(esi + 0x24), 0)) { MEM32(esi + 0x24) = ebx; goto loc_0010A2DC; } } /* CELLKEEP */
''')

# the window
rep('sub_0010B790', '{ extern void game_coop_stream_cells(uint32_t, uint32_t); game_coop_stream_cells(edi, esp + 0x10); }',
    '{ extern void game_coop_stream_cells(uint32_t, uint32_t); game_coop_stream_cells(edi, esp + 0x10); } { extern void game_comp_want(uint32_t, uint32_t); game_comp_want(edi, esp + 0x10); } /* CELLKEEP */')
rep('sub_0010B790', '''loc_0010B889: ;
''', '''loc_0010B889: ;
    { extern int game_comp_keep(uint32_t, uint32_t); if (game_comp_keep(edi, esi)) goto loc_0010B8B9; } /* CELLKEEP: hidden, stays loaded */
''')
rep('sub_0010B790', '''loc_0010B909: ;
''', '''loc_0010B909: ;
    { extern int game_comp_req_keep(uint32_t, uint32_t); if (game_comp_req_keep(edi, esi)) goto loc_0010B92A; } /* CELLKEEP: it is being loaded ahead of need */
''')
rep('sub_0010B790', '''loc_0010BA19: ;
''', '''loc_0010BA19: ;
    { extern void game_comp_prefetch(uint32_t); game_comp_prefetch(edi); } /* CELLKEEP */
''')

# The queue sort compares a distance kept as float with one still in double: two cells equally far (standing in the middle of a cell,
# looking along an axis) changed places for ever and the game stood still. Both as float now; and a list with two started requests ends.
rep('sub_0010C4B0', """    edi = MEM32(edi);
""", """    edi = MEM32(edi);
    if (edi == MEM32(esp + 0x18)) goto loc_0010C5A9; /* CELLKEEP: the head of the list */
""")
for lab in ('loc_0010C50C: ;\n', 'loc_0010C580: ;\n'):
    rep('sub_0010C4B0', lab, lab + '    fp_top() = (double)(float)fp_top(); /* CELLKEEP: like the other one */\n')

# per frame
rep('sub_0010BAA0', '''loc_0010BCD7: ;
''', '''loc_0010BCD7: ;
    { extern int game_comp_again(uint32_t); int _k; for (_k = 0; _k < 2 && game_comp_again(esi); _k++) { /* CELLKEEP */
        ecx = esi;
        g_ebp = ebp;
        g_seh_ebp = ebp;
        PUSH32(esp, 0x0010BCD7u); RC_CALL(0x0010A750u, sub_0010A750);
    } }
''')
rep('sub_0010BAA0', '''loc_0010BD13: ;
''', '''loc_0010BD13: ;
    { extern int game_comp_asleep(uint32_t, uint32_t); if (game_comp_asleep(esi, MEM32(edi + 8))) goto loc_0010BD1F; } /* CELLKEEP */
''')

# the block memory lent to a movie
rep('sub_0010AF10', '''loc_0010AF64: ;
''', '''loc_0010AF64: ;
    { extern void game_comp_lend(uint32_t, uint32_t); game_comp_lend(edi, MEM32(esp + 0x28)); } /* CELLKEEP */
''')
rep('sub_0010B220', '''loc_0010B24E: ;
''', '''loc_0010B24E: ;
    { extern void game_comp_lend_ready(uint32_t); game_comp_lend_ready(eax); } /* CELLKEEP */
''')
rep('sub_0010AAE0', '    PUSH32(esp, 0x1A);\n    ecx = esi + 0x194;\n', '    PUSH32(esp, 0x40); /* CELLKEEP: was 0x1A, room for the request that is being loaded */\n    ecx = esi + 0x194;\n')
open(G, 'w', encoding='utf-8', newline='').write(s.replace('\n', nl))

G2 = 'src/recomp/gen/recomp_0034.c'
t = open(G2, encoding='utf-8', newline='').read()
a = t.index('void sub_0012F820(void)')
b = t.index('0x3E8BC0', a)
k = t.index('eax = MEM32(esi + 0x1F4);', a)
assert k < b
t = t[:k] + 'eax = MEM32(esi + 0x1F4); { extern uint32_t game_comp_drawobjs(uint32_t); eax = game_comp_drawobjs(eax); } /* CELLKEEP: one draw object per loaded cell */' + t[k + len('eax = MEM32(esi + 0x1F4);'):]
open(G2, 'w', encoding='utf-8', newline='').write(t)
print('patched')

G3 = 'src/recomp/gen/recomp_0013.c'
t = open(G3, encoding='utf-8', newline='').read()
nl = '\r\n' if '\r\n' in t else '\n'
for lab, v in (('loc_00070D60: ;', 1), ('loc_00070DB8: ;', 0)):
    assert t.count(nl + lab + nl) == 1
    t = t.replace(nl + lab + nl, nl + lab + nl + '    { extern void game_comp_loading(int); game_comp_loading(%d); } /* CELLKEEP: the level load waits for its first cells */' % v + nl)
open(G3, 'w', encoding='utf-8', newline='').write(t)
print('patched 0013')
