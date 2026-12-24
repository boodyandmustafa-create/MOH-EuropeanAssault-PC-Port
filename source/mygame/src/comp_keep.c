/* KEPT MAP CELLS (2026-12-22). Included by game_patches.c after coop.c.
 *
 * The level's detail geometry is cut into 25 m cells. The game (manager class 0x3185B0, sub_0010AAE0) holds the 5x5 cells around a
 * stream point and throws a cell away the moment it leaves that window. The stream point is ahead of the camera (game_stream_t), so
 * a quick half turn replaces 15..20 cells, and they come back one by one, four frames each: 0.7..0.9 s of things appearing late.
 *
 * Here a cell that leaves the window is only hidden (its enable bytes, as sub_000719F0 does) and stays loaded; when the window comes
 * back to it, it is switched on again in the same frame. When nothing is missing, the other cells round the player are loaded too,
 * nearest first, one at a time, hidden. What is drawn is still exactly the game's 5x5 window, so drawing costs the same.
 *
 * Memory: the same block the game reserves for its 25 cells (25 x 208 KB). The game gives every cell a whole 208 KB slot, the real
 * cells are 9..172 KB (45 KB on average), so with blocks of the right size 64 cells fit (comp_keep_alloc.h; checked for every level
 * with tools_dbg/comp_sim.py). When it is full, the farthest hidden cell goes first.
 *
 * Offsets in the manager: +0x0C4 cell size, +0x0C8 / +0x0CC grid width / height, +0x0D0 / +0x0D4 origin, +0x0E0 cell file ids,
 * +0x0F8 second file ids, +0x120 slot pool (+0x12C used), +0x134 block pool (base, free list, block size, count, used),
 * +0x14C loaded list (+0x15C sentinel; node: prev, next, +8 cell object, +0xC block, +0x10 x, +0x14 y), +0x17C lent out,
 * +0x180 first block, +0x194 request queue (+0x1A4 sentinel; node + 8 = request: +0 type, +4 x, +8 y, +0xC file id, +0x18 state,
 * +0x1C cancel, +0x24 block), +0x1F0 delete queue (+0x1FC free nodes, +0x200 sentinel; node: +8 type, +0xC object, +0x10 frame).
 * sub_00070D60 (level load) waits until the request queue is empty: no loading ahead during it.
 * RECOMP_COMPKEEP=0 = the game's own behaviour. */
#include "comp_keep_alloc.h"

#define CK_SLOTS 64u
#define CK_RADIUS 4.6f      /* cells: 37.5 m ahead + half of the 5x5 window, in any direction */

static CkPool s_ck;
static uint32_t s_ck_mgr;
static uint32_t s_ck_want[64][2];
static int s_ck_nwant, s_ck_known;      /* the wanted cells of this frame; known = 0 until the window has been asked for after a load */
static unsigned s_ck_frames, s_ck_missfr, s_ck_shown, s_ck_loads, s_ck_evicts;
static int s_ck_loading;            /* the level load waits for an empty queue (sub_00070D60): nothing ahead of need then */
static uint32_t s_ck_free, s_ck_largest;

int game_comp_keep_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_COMPKEEP");
        on = !(e && *e == '0');
    }
    return on;
}
uint32_t game_comp_slots(void) { return game_comp_keep_on() ? CK_SLOTS : 25u; }
uint32_t game_comp_loaded_nodes(void) { return game_comp_keep_on() ? CK_SLOTS + 4u : 0x19u; }
uint32_t game_comp_delete_nodes(void) { return game_comp_keep_on() ? CK_SLOTS * 3u : 0x1Au; }
/* the pool of draw objects, one per cell (sub_0012F820, count from the game's config) */
uint32_t game_comp_drawobjs(uint32_t n) { return game_comp_keep_on() ? n + CK_SLOTS - 25u + 4u : n; }

/* a new manager (one per level) */
void game_comp_new(uint32_t mgr)
{
    memset(&s_ck, 0, sizeof s_ck);
    s_ck_mgr = mgr;
    s_ck_nwant = s_ck_known = 0;
    if (game_comp_keep_on())
        fprintf(stderr, "[CELLKEEP] new level: %u cells stay loaded in the memory of 25\n", CK_SLOTS);
}

static int ck_mine(uint32_t mgr)
{
    if (!game_comp_keep_on() || mgr != s_ck_mgr || !coop_ptr(mgr))
        return 0;
    if (!s_ck.base) {
        uint32_t b = MEM32(mgr + 0x134u), bs = MEM32(mgr + 0x13Cu), n = MEM32(mgr + 0x140u);
        if (!coop_ptr(b) || !bs || !n || n > 64u)
            return 0;
        s_ck.base = (b + 127u) & ~127u;
        s_ck.size = (b + bs * n - s_ck.base) & ~127u;
    }
    return 1;
}

static int ck_wanted(uint32_t x, uint32_t y)
{
    int i;
    for (i = 0; i < s_ck_nwant; i++)
        if (s_ck_want[i][0] == x && s_ck_want[i][1] == y)
            return 1;
    return 0;
}

static int ck_shown(uint32_t comp) { return MEM8(comp + 0xCCu) != 0; }
static void ck_show(uint32_t comp, int on)      /* = sub_000719F0 */
{
    uint32_t o = MEM32(comp + 0x124u);
    MEM8(comp + 0xCCu) = (uint8_t)on;
    if (coop_ptr(o))
        MEM8(o + 0x6Cu) = (uint8_t)on;
}

/* distance in cells from the player (the nearer of the two in co-op) to the middle of a cell */
static float ck_dist(uint32_t mgr, uint32_t x, uint32_t y)
{
    float size = MEMF(mgr + 0xC4u), best = 1.0e9f;
    uint32_t pl[2];
    int i;
    pl[0] = MEM32(0x3E8D08);
    pl[1] = coop_split_on() ? s_coop_p2 : 0;
    if (!(size > 1.0f))
        return best;
    for (i = 0; i < 2; i++) {
        float dx, dy, d;
        if (!coop_ptr(pl[i]))
            continue;
        dx = (MEMF(pl[i] + 0x90u) - MEMF(mgr + 0xD0u)) / size - ((float)(int32_t)x + 0.5f);
        dy = (MEMF(pl[i] + 0x94u) - MEMF(mgr + 0xD4u)) / size - ((float)(int32_t)y + 0.5f);
        d = sqrtf(dx * dx + dy * dy);
        if (d < best)
            best = d;
    }
    return best;
}

static uint32_t ck_del_node(uint32_t mgr, uint32_t comp)
{
    uint32_t end = mgr + 0x200u, n = MEM32(end + 4u);
    int guard = 0;
    for (; n != end && coop_ptr(n) && guard < 1000; n = MEM32(n + 4u), guard++)
        if (MEM32(n + 8u) == 1u && MEM32(n + 0xCu) == comp)
            return n;
    return 0;
}

/* = sub_0010A6B0 with {1, cell, its last drawn frame}: sub_0010A4E0 frees it two frames after it was last drawn */
static int ck_delete(uint32_t mgr, uint32_t comp)
{
    uint32_t end = mgr + 0x200u, n, prev;
    if (ck_del_node(mgr, comp))
        return 1;
    n = MEM32(mgr + 0x1FCu);
    if (!coop_ptr(n))
        return 0;
    MEM32(mgr + 0x1FCu) = MEM32(n + 4u);
    prev = MEM32(end);
    MEM32(n + 8u) = 1u;
    MEM32(n + 0xCu) = comp;
    MEM32(n + 0x10u) = MEM32(comp + 0x128u);
    MEM32(mgr + 0x1F0u) += 1u;
    MEM32(prev + 4u) = n;
    MEM32(n) = prev;
    MEM32(n + 4u) = end;
    MEM32(end) = n;
    s_ck_evicts++;
    return 1;
}

static uint32_t ck_file_len(uint32_t id)
{
    int ok = 0;
    uint32_t v = id ? coop_call(0x000C8250u, 0, 1, id, 0, 0, &ok) : 0;
    return ok && v && v < 0x40000u ? ck_len(v) : 0;
}

/* The objects of a cell (instances, matrices) come from the game's general heap. Below 2 MB free or a largest block of 768 KB the kept
 * cells are given back, down to the game's own number. Looked at twice a second. */
static int ck_heap_low(void)
{
    static DWORD next;
    static int low;
    DWORD now = GetTickCount();
    int ok1 = 0, ok2 = 0;
    if ((int32_t)(now - next) < 0)
        return low;
    next = now + 500u;
    s_ck_free = coop_call(0x001B99E8u, 0, 1, 0, 0, 0, &ok1);
    s_ck_largest = coop_call(0x001B9993u, 0, 1, 0, 0, 0, &ok2);
    low = !ok1 || !ok2 || s_ck_free < 0x200000u || s_ck_largest < 0xC0000u;
    return low;
}

/* Is there a slot and memory for a cell of len bytes? Cells already on the delete queue count as gone. When there is not, hidden cells
 * are given up, farthest first; mind >= 0 (a cell loaded ahead of need) gives up only cells farther away than mind + 0.5.
 * go = 1 puts them on the delete queue. Returns 2 = room now, 1 = room once the queue has been worked off, 0 = no. */
static int ck_room(uint32_t mgr, uint32_t len, float mind, int go)
{
    CkPool t = s_ck;
    uint32_t cell[CK_SLOTS + 4u], blk[CK_SLOTS + 4u], out[CK_SLOTS + 4u], end = mgr + 0x15Cu, n;
    float dist[CK_SLOTS + 4u];
    int nc = 0, nout = 0, used = (int)MEM32(mgr + 0x12Cu), i;
    if (used < (int)CK_SLOTS && ck_fit(&t, len))
        return 2;
    for (n = MEM32(end + 4u); n != end && coop_ptr(n) && nc < (int)(CK_SLOTS + 4u); n = MEM32(n + 4u)) {
        uint32_t c = MEM32(n + 8u);
        if (!coop_ptr(c))
            continue;
        if (ck_del_node(mgr, c)) {
            ck_give(&t, MEM32(n + 0xCu));
            used--;
            continue;
        }
        if (ck_shown(c) || ck_wanted(MEM32(n + 0x10u), MEM32(n + 0x14u)))
            continue;
        cell[nc] = c;
        blk[nc] = MEM32(n + 0xCu);
        dist[nc] = ck_dist(mgr, MEM32(n + 0x10u), MEM32(n + 0x14u));
        nc++;
    }
    while (used >= (int)CK_SLOTS || !ck_fit(&t, len)) {
        int last = -1;
        for (i = 0; i < nc; i++)
            if (cell[i] && (last < 0 || dist[i] > dist[last]))
                last = i;
        if (last < 0 || (mind >= 0.0f && dist[last] <= mind + 0.5f))
            return 0;
        out[nout++] = cell[last];
        cell[last] = 0;
        ck_give(&t, blk[last]);
        used--;
    }
    if (go)
        for (i = 0; i < nout; i++)
            ck_delete(mgr, out[i]);
    return 1;
}

/* a cell loaded ahead of need? During a level load or restart (+0x178, sub_00070D60) every request is a needed one: the wanted list is
 * still the one of the old place */
static int ck_ahead(uint32_t mgr, uint32_t x, uint32_t y)
{
    return !s_ck_loading && !MEM8(mgr + 0x178u) && s_ck_known && !ck_wanted(x, y);
}

/* sub_0010A750, a request in state 0 (nothing started yet): 1 = go on, 0 = wait a frame */
int game_comp_gate(uint32_t mgr, uint32_t req)
{
    uint32_t len;
    if (!ck_mine(mgr))
        return MEM32(mgr + 0x12Cu) < game_comp_slots();
    if (MEM32(mgr + 0x17Cu) & 1u)           /* the block memory is lent to a movie */
        return 0;
    len = ck_file_len(MEM32(req + 0xCu));
    if (!len)
        len = MEM32(mgr + 0x13Cu);
    return ck_room(mgr, len, ck_ahead(mgr, MEM32(req + 4u), MEM32(req + 8u)) ? ck_dist(mgr, MEM32(req + 4u), MEM32(req + 8u)) : -1.0f, 1) == 2;
}

/* sub_0010A750, state 1: the memory for the file. 0 = not ours, take the game's own free list */
uint32_t game_comp_block_alloc(uint32_t mgr, uint32_t req)
{
    uint32_t len, at;
    if (!ck_mine(mgr))
        return 0;
    len = ck_file_len(MEM32(req + 0xCu));
    if (!len)
        len = MEM32(mgr + 0x13Cu);
    at = ck_take(&s_ck, len);
    s_ck_loads++;
    if (!at)                                /* cannot happen: the gate looked in the same frame */
        fprintf(stderr, "[CELLKEEP] no room for %u bytes (%d cells)\n", (unsigned)len, s_ck.n);
    return at;
}

/* sub_0010A4E0 (a cell deleted) and sub_0010A1A0 (a load cancelled): 1 = ours, done */
int game_comp_block_free(uint32_t mgr, uint32_t block, uint32_t comp)
{
    uint32_t end = mgr + 0x200u, n;
    int guard = 0;
    if (!ck_mine(mgr))
        return 0;
    ck_give(&s_ck, block);
    /* a second delete entry of the same cell must not hit whatever gets its slot next */
    if (comp)
        for (n = MEM32(end + 4u); n != end && coop_ptr(n) && guard < 1000; n = MEM32(n + 4u), guard++)
            if (MEM32(n + 8u) == 1u && MEM32(n + 0xCu) == comp) {
                MEM32(n + 8u) = 2u;             /* sub_0010B790 looks into the cell of a type 1 entry; type 2 is only looked up and dropped */
                MEM32(n + 0xCu) = 0xFFFFFFFFu;
            }
    return 1;
}

/* sub_0010B790, the wanted cells are known (co-op's merged in): switch the loaded ones on */
void game_comp_want(uint32_t mgr, uint32_t vec)
{
    uint32_t p = MEM32(vec), e = MEM32(vec + 4u), end = mgr + 0x15Cu, n;
    int have = 0;
    if (!ck_mine(mgr))
        return;
    s_ck_nwant = 0;
    s_ck_known = 1;
    if (coop_ptr(p))
        for (; p < e && s_ck_nwant < 64; p += 8u) {
            s_ck_want[s_ck_nwant][0] = MEM32(p);
            s_ck_want[s_ck_nwant][1] = MEM32(p + 4u);
            s_ck_nwant++;
        }
    for (n = MEM32(end + 4u); n != end && coop_ptr(n); n = MEM32(n + 4u)) {
        uint32_t c = MEM32(n + 8u);
        if (!coop_ptr(c) || !ck_wanted(MEM32(n + 0x10u), MEM32(n + 0x14u)))
            continue;
        have++;
        if (!ck_shown(c)) {
            ck_show(c, 1);
            s_ck_shown++;
        }
    }
    s_ck_frames++;
    if (have < s_ck_nwant)
        s_ck_missfr++;
    if (ck_heap_low() && MEM32(mgr + 0x1F0u) == 0) {
        uint32_t gone = 0;
        float fd = -1.0f;
        for (n = MEM32(end + 4u); n != end && coop_ptr(n); n = MEM32(n + 4u)) {
            float d = ck_dist(mgr, MEM32(n + 0x10u), MEM32(n + 0x14u));
            if (coop_ptr(MEM32(n + 8u)) && !ck_wanted(MEM32(n + 0x10u), MEM32(n + 0x14u)) && d > fd) {
                fd = d;
                gone = MEM32(n + 8u);
            }
        }
        if (gone) {
            ck_show(gone, 0);
            ck_delete(mgr, gone);
        }
    }
    {
        static DWORD next;
        DWORD now = GetTickCount();
        if ((int32_t)(now - next) >= 0) {
            uint32_t used = 0;
            int i;
            for (i = 0; i < s_ck.n; i++)
                used += s_ck.b[i].len;
            next = now + 5000u;
            fprintf(stderr, "[CELLKEEP] wanted %d loaded %u (%u of %u KB) | since the last line: frames %u, with a cell missing %u, switched on %u, loads %u, given up %u | heap free %u KB, largest %u KB\n",
                    s_ck_nwant, (unsigned)MEM32(mgr + 0x14Cu), (unsigned)(used >> 10), (unsigned)(s_ck.size >> 10), s_ck_frames, s_ck_missfr, s_ck_shown,
                    s_ck_loads, s_ck_evicts, (unsigned)(s_ck_free >> 10), (unsigned)(s_ck_largest >> 10));
            s_ck_frames = s_ck_missfr = s_ck_shown = s_ck_loads = s_ck_evicts = 0;
        }
    }
}

/* sub_0010A750, state 9: the newest loaded cell has just been switched on; one loaded ahead of need is hidden again before it is drawn */
void game_comp_registered(uint32_t mgr)
{
    uint32_t n = MEM32(mgr + 0x15Cu), c;
    if (!ck_mine(mgr) || !coop_ptr(n))
        return;
    c = MEM32(n + 8u);
    if (coop_ptr(c) && ck_ahead(mgr, MEM32(n + 0x10u), MEM32(n + 0x14u)))
        ck_show(c, 0);
}

/* sub_0010B790, a loaded cell that is not wanted: 1 = hidden and kept, 0 = the game deletes it */
int game_comp_keep(uint32_t mgr, uint32_t node)
{
    uint32_t c = MEM32(node + 8u);
    if (!ck_mine(mgr) || (MEM32(mgr + 0x17Cu) & 1u) || !coop_ptr(c))
        return 0;
    if (ck_shown(c))
        ck_show(c, 0);
    return 1;
}

/* sub_0010B790, a queued request that is not wanted: 1 = let it finish. Only one that has started; one still waiting is dropped, so it
 * never stands before a wanted cell (game_comp_prefetch asks again when there is time). */
int game_comp_req_keep(uint32_t mgr, uint32_t node)
{
    uint32_t r = node + 8u;
    return ck_mine(mgr) && !(MEM32(mgr + 0x17Cu) & 1u) && MEM32(r + 0x18u) != 0 && MEM32(r + 0x1Cu) == 0
        && ck_dist(mgr, MEM32(r + 4u), MEM32(r + 8u)) < CK_RADIUS + 1.0f;
}

/* sub_0010B790, the wanted requests are in the queue: none left = load the nearest cell that is still missing round the player */
void game_comp_prefetch(uint32_t mgr)
{
    uint32_t w, h, grid, end = mgr + 0x15Cu, n, x, y, bx = 0, by = 0, id = 0, len, q, k;
    float best = CK_RADIUS;
    if (!ck_mine(mgr) || (MEM32(mgr + 0x17Cu) & 1u) || MEM32(mgr + 0x194u) != 0 || s_ck_loading || ck_heap_low())
        return;
    w = MEM32(mgr + 0xC8u);
    h = MEM32(mgr + 0xCCu);
    grid = MEM32(mgr + 0xE0u);
    if (!coop_ptr(grid) || !coop_ptr(MEM32(mgr + 0xF8u)) || !w || !h || w > 256u || h > 256u)
        return;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            float d;
            if (!MEM32(grid + 4u * (y * w + x)))
                continue;
            d = ck_dist(mgr, x, y);
            if (d >= best)
                continue;
            for (n = MEM32(end + 4u); n != end && coop_ptr(n); n = MEM32(n + 4u))
                if (MEM32(n + 0x10u) == x && MEM32(n + 0x14u) == y)
                    break;
            if (n != end)
                continue;
            best = d;
            bx = x;
            by = y;
            id = MEM32(grid + 4u * (y * w + x));
        }
    if (!id || !(len = ck_file_len(id)) || !ck_room(mgr, len, best, 0))
        return;
    /* = the request sub_0010B790 builds for a wanted cell */
    esp -= 0x40u;
    q = esp;
    for (k = 0; k < 0x40u; k += 4u)
        MEM32(q + k) = 0;
    MEM32(q) = 1u;
    MEM32(q + 4u) = bx;
    MEM32(q + 8u) = by;
    MEM32(q + 0xCu) = id;
    MEM32(q + 0x10u) = MEM32(MEM32(mgr + 0xF8u) + 4u * (by * w + bx));
    {
        int ok;
        coop_call(0x0010B190u, mgr, 1, q, 0, 0, &ok);
    }
    esp += 0x40u;
}

/* sub_00070D60, the wait of a level load for its first cells: 1 = begins, 0 = done */
void game_comp_loading(int on)
{
    s_ck_loading = on;
    if (on)
        s_ck_known = 0;
}

/* sub_0010BAA0 after sub_0010A750: 1 = run the loader once more in this frame (the file is there and only has to be built, or the next
 * cell can start reading): two frames per cell instead of four */
int game_comp_again(uint32_t mgr)
{
    uint32_t n;
    if (!ck_mine(mgr) || !MEM32(mgr + 0x194u))
        return 0;
    n = MEM32(mgr + 0x1A8u);
    if (!coop_ptr(n) || MEM32(n + 0x24u))
        return 0;
    return MEM32(n + 0x20u) == 5u || MEM32(n + 0x20u) == 0u;
}

/* the per-frame update of a hidden cell (moving textures) is not needed */
int game_comp_asleep(uint32_t mgr, uint32_t comp)
{
    return ck_mine(mgr) && coop_ptr(comp) && !ck_shown(comp);
}

/* a draw object whose cell is hidden on purpose (game_comp_force would switch it on again) */
int game_comp_is_kept(uint32_t comp)
{
    uint32_t end, n;
    if (!ck_mine(s_ck_mgr))
        return 0;
    end = s_ck_mgr + 0x15Cu;
    for (n = MEM32(end + 4u); n != end && coop_ptr(n); n = MEM32(n + 4u))
        if (MEM32(n + 8u) == comp)
            return 1;
    return 0;
}

/* sub_0010AF10: bytes of the block memory, from its first block, are lent out (movies). Every cell in there has to go. */
void game_comp_lend(uint32_t mgr, uint32_t bytes)
{
    uint32_t end = mgr + 0x15Cu, n, bs, from, to;
    if (!ck_mine(mgr))
        return;
    bs = MEM32(mgr + 0x13Cu);
    from = MEM32(mgr + 0x180u);
    to = from + (bytes + bs - 1u) / bs * bs;
    for (n = MEM32(end + 4u); n != end && coop_ptr(n); n = MEM32(n + 4u)) {
        uint32_t c = MEM32(n + 8u), at = MEM32(n + 0xCu), len = ck_block_len(&s_ck, at);
        if (coop_ptr(c) && at < to && at + len > from) {
            ck_show(c, 0);
            ck_delete(mgr, c);
        }
    }
}

/* sub_0010B220, nothing left to delete: the game now collects its free blocks. Cell files have been written over the links of its free
 * list, so make the list again from the blocks that hold no part of a loaded cell. */
void game_comp_lend_ready(uint32_t mgr)
{
    uint32_t base, bs, n, i, head = 0, nfree = 0;
    int k;
    if (!ck_mine(mgr))
        return;
    base = MEM32(mgr + 0x134u);
    bs = MEM32(mgr + 0x13Cu);
    n = MEM32(mgr + 0x140u);
    for (i = n; i-- > 0;) {
        uint32_t a = base + i * bs;
        for (k = 0; k < s_ck.n; k++)
            if (s_ck.b[k].at < a + bs && s_ck.b[k].at + s_ck.b[k].len > a)
                break;
        if (k < s_ck.n)
            continue;
        MEM32(a) = head;
        head = a;
        nfree++;
    }
    MEM32(mgr + 0x138u) = head;
    MEM32(mgr + 0x144u) = n - nfree;
}
