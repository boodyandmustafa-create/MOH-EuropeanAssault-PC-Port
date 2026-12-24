/* lpdelta.cpp -- writes the recipes launcher\weapons_build.h reads: mods\recomp\levelpatch\<level>.lpd + common.bin.
 *   lpdelta <mygame folder with a backslash at the end> <output folder with a backslash at the end>
 * Input: the finished level files (<level>_level_a.str.allweapons, _scr.abk, _audio.ubr) and the player's files in game\DATA.
 * Every target is described as pieces of the original files; what is in no original file (our own models, changed ids) goes to common.bin when it is
 * long, or into the recipe. Build: cl /O2 /EHsc /std:c++17 lpdelta.cpp bcrypt.lib */
#define NOMINMAX
#include "../../launcher/weapons_build.h"
#include <cstdio>
#include <algorithm>
#include <functional>
typedef std::vector<uint8_t> Buf;
static const size_t B = 32;

struct Src { std::string name; std::wstring path; const uint8_t *p; size_t n; };
static std::vector<Src> S;
static std::vector<uint32_t> g_head, g_next;                /* chains over the blocks of all sources, first inserted = first tried */
static std::vector<std::pair<uint16_t, uint32_t>> g_blk;    /* source, offset / 1 */
static const uint32_t HB = 23;
static std::vector<char> g_ok;                              /* sources this level may use */

static inline uint32_t H(const uint8_t *p)
{
    uint64_t a[4];
    memcpy(a, p, 32);
    uint64_t h = a[0] * 0x9E3779B97F4A7C15ull ^ (a[1] + 0x7F4A7C15ull) * 0xC2B2AE3D27D4EB4Full ^ (a[2] ^ 0x165667B19E3779F9ull) * 0xD6E8FEB86659FD93ull ^ (a[3] + 1) * 0xA0761D6478BD642Full;
    return (uint32_t)((h ^ (h >> 29)) * 0x9E3779B97F4A7C15ull >> (64 - HB));
}
static bool Flat(const uint8_t *p) { for (size_t i = 1; i < B; i++) if (p[i] != p[0]) return false; return true; }
static void Index()
{
    g_head.assign(1u << HB, 0xffffffffu);
    g_blk.clear();
    for (size_t s = 0; s < S.size(); s++)
        for (size_t o = 0; o + B <= S[s].n; o += B)
            if (!Flat(S[s].p + o)) g_blk.push_back({ (uint16_t)s, (uint32_t)o });
    g_next.assign(g_blk.size(), 0xffffffffu);
    for (size_t i = g_blk.size(); i-- > 0;) {               /* backwards: the first source ends up in front */
        uint32_t h = H(S[g_blk[i].first].p + g_blk[i].second);
        g_next[i] = g_head[h];
        g_head[h] = (uint32_t)i;
    }
}
static void V(Buf &o, uint64_t v) { while (v > 127) { o.push_back((uint8_t)(v | 128)); v >>= 7; } o.push_back((uint8_t)v); }
static size_t Fwd(const uint8_t *a, const uint8_t *ae, const uint8_t *b, const uint8_t *be)
{
    size_t n = std::min(ae - a, be - b), i = 0;
    while (i < n && a[i] == b[i]) i++;
    return i;
}
struct Op { size_t lit, litn, src, off, n; };
static std::vector<Op> Match(const uint8_t *t, size_t n)
{
    std::vector<Op> v;
    size_t at = 0, lit = 0, ls = 0, lo = 0;                 /* ls/lo: where the last copy ended */
    bool have = false;
    while (at < n) {
        size_t bs = 0, bo = 0, bn = 0, bk = 0;
        if (have) {                                         /* behind a changed id the same source usually goes on */
            size_t o = lo + (at - lit);
            if (o < S[ls].n && g_ok[ls]) {
                size_t k = Fwd(t + at, t + n, S[ls].p + o, S[ls].p + S[ls].n);
                if (k >= 12) { bs = ls; bo = o; bn = k; }
            }
        }
        if (bn < 256 && at + B <= n && !Flat(t + at)) {
            int tries = 0;
            for (uint32_t i = g_head[H(t + at)]; i != 0xffffffffu && tries < 24; i = g_next[i], tries++) {
                const Src &s = S[g_blk[i].first];
                if (!g_ok[g_blk[i].first]) { tries--; continue; }
                size_t o = g_blk[i].second, k = Fwd(t + at, t + n, s.p + o, s.p + s.n), b = 0;
                if (k < B) continue;
                while (b < at - lit && b < o && t[at - b - 1] == s.p[o - b - 1]) b++;
                if (k + b > bn + bk) { bs = g_blk[i].first; bo = o; bn = k; bk = b; }
            }
        }
        if (!bn) { at++; continue; }
        v.push_back({ lit, at - bk - lit, bs, bo - bk, bn + bk });
        at += bn;
        lit = at; ls = bs; lo = bo + bn; have = true;
    }
    if (lit < n) v.push_back({ lit, n - lit, 0, 0, 0 });
    return v;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 3) return 1;
    std::wstring base = argv[1], out = argv[2];
    std::vector<LpMap> maps(200);
    size_t nm = 0;
    auto add = [&](const std::wstring &rel) {
        LpMap &m = maps[nm++];
        if (!m.Open(base + L"game\\DATA\\" + rel)) { wprintf(L"missing %s\n", rel.c_str()); exit(1); }
        S.push_back({ std::string(rel.begin(), rel.end()), rel, m.p, (size_t)m.n });
    };
    auto dat = [&](const wchar_t *l) { return std::wstring(L"1\\") + l + L"\\"; };
    for (auto l : LP_LEVELS) { add(dat(l) + L"level_a.str"); add(dat(l) + L"SOUND\\scr.abk"); add(dat(l) + L"SOUND\\audio.ubr"); }
    add(L"2\\MPAUDIO\\SOUND\\scr.abk"); add(L"2\\MPAUDIO\\SOUND\\audio.ubr");
    for (int i = 51; i <= 66; i++) if (i != 65) add(L"2\\2_" + std::to_wstring(i) + L"\\level_a.str");
    std::vector<LpMap> tm(33);
    for (int l = 0; l < LP_NLEVELS; l++) for (int k = 0; k < 3; k++)
        if (!tm[l * 3 + k].Open(LpDir(base) + LP_LEVELS[l] + LP_SUFFIX[k])) { wprintf(L"missing target %s\n", LP_LEVELS[l]); return 1; }
    /* 1: what no original holds */
    Index();
    Buf common;
    common.reserve(200u << 20);
    S.push_back({ "@common.bin", L"", common.data(), 0 });
    size_t ci = S.size() - 1;
    g_ok.assign(S.size(), 1);
    for (auto &m : tm) {
        auto ops = Match(m.p, (size_t)m.n);
        size_t litn = 0;
        for (auto &o : ops) {
            litn += o.litn;
            if (o.litn < 96) continue;
            common.insert(common.end(), m.p + o.lit, m.p + o.lit + o.litn);
        }
        if (common.size() != S[ci].n) { S[ci].p = common.data(); S[ci].n = common.size(); Index(); }    /* the next level finds it there */
        printf("not in the game files: %zu of %llu bytes, %zu pieces\n", litn, (unsigned long long)m.n, ops.size());
        fflush(stdout);
    }
    S[ci].p = common.data();
    S[ci].n = common.size();
    printf("common.bin %zu bytes\n", common.size());
    Index();
    HANDLE h = CreateFileW((out + L"common.bin").c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD put;
    if (h == INVALID_HANDLE_VALUE || !WriteFile(h, common.data(), (DWORD)common.size(), &put, NULL)) return 1;
    CloseHandle(h);
    /* 2: the recipes */
    for (int l = 0; l < LP_NLEVELS; l++) {
        /* only files that give a fair amount: a few small finds are not worth another file that has to be the right one */
        g_ok.assign(S.size(), 1);
        for (int pass = 0; pass < 4; pass++) {
            std::vector<size_t> gives(S.size(), 0);
            for (int k = 0; k < 3; k++)
                for (auto &o : Match(tm[l * 3 + k].p, (size_t)tm[l * 3 + k].n)) gives[o.src] += o.n;
            for (size_t s = 0; s < S.size(); s++) if (s != ci && gives[s] < (pass ? 6000u : 2500u)) g_ok[s] = 0;
        }
        std::vector<int> use(S.size(), -1);
        std::vector<size_t> list;
        Buf body;
        for (int k = 0; k < 3; k++) {
            LpMap &m = tm[l * 3 + k];
            Buf ops;
            std::vector<uint64_t> last(S.size(), 0);
            for (auto &o : Match(m.p, (size_t)m.n)) {
                V(ops, o.litn);
                ops.insert(ops.end(), m.p + o.lit, m.p + o.lit + o.litn);
                V(ops, o.n);
                if (!o.n) continue;
                if (use[o.src] < 0) { use[o.src] = (int)list.size(); list.push_back(o.src); }
                int64_t d = (int64_t)o.off - (int64_t)last[o.src];
                V(ops, (uint64_t)use[o.src]);
                V(ops, ((uint64_t)d << 1) ^ (uint64_t)(d >> 63));
                last[o.src] = o.off + o.n;
            }
            std::wstring wn = std::wstring(LP_LEVELS[l]) + LP_SUFFIX[k];
            uint8_t sha[32];
            LpSha256(m.p, (size_t)m.n, sha);
            V(body, wn.size());
            for (wchar_t c : wn) body.push_back((uint8_t)c);
            V(body, m.n);
            body.insert(body.end(), sha, sha + 32);
            V(body, ops.size());
            body.insert(body.end(), ops.begin(), ops.end());
        }
        Buf f = { 'L', 'P', 'D', '1' };
        V(f, list.size());
        for (size_t s : list) { V(f, S[s].name.size()); f.insert(f.end(), S[s].name.begin(), S[s].name.end()); V(f, S[s].n); }
        V(f, 3);
        f.insert(f.end(), body.begin(), body.end());
        h = CreateFileW((out + LP_LEVELS[l] + L".lpd").c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (h == INVALID_HANDLE_VALUE || !WriteFile(h, f.data(), (DWORD)f.size(), &put, NULL)) return 1;
        CloseHandle(h);
        for (size_t s : list) printf("  %s", S[s].name.c_str());
        printf("\n%ls.lpd %zu bytes, %zu source files\n", LP_LEVELS[l], f.size(), list.size());
    }
    return 0;
}
