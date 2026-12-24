/**
 * weapons_build.h -- "all weapons in a mission": makes the changed level files on the player's PC from the player's own game files
 * (used by launcher.cpp; the recipes are written by tools\str\lpdelta.cpp).
 *
 * mods\recomp\levelpatch\<level>.lpd holds no level: it says which bytes to take from which file of game\DATA (and from common.bin, the parts we
 * made ourselves) and what to put between them. Three files come out of it:
 *     <level>_level_a.str.allweapons   <level>_scr.abk   <level>_audio.ubr
 * Every finished file is checked against its SHA-256 before it gets its real name, so a different version of the game (or a damaged file) gives
 * an error and never a broken level. Nothing in game\ is changed.
 *
 * Layout, little endian; v = variable-length number (7 bits a byte, low first):
 *   "LPD1"  v nsrc  nsrc x { v len, path, v size }        path relative to game\DATA, "@name" = beside the recipe
 *           v nout  nout x { v len, name, v size, 32 bytes sha256, v oplen, ops }
 *   ops:    until size bytes are written:  v litlen, bytes,  v copylen, [ v src, v zigzag(offset - end of the last copy from src) ]   (copylen 0 = none)
 */
#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

enum LpErr { LP_OK, LP_CANCEL, LP_NORECIPE, LP_NOGAME, LP_VERSION, LP_WRITE, LP_SPACE };
static const wchar_t *const LP_ERRKEY[] = { L"ok", L"cancel", L"norecipe", L"nogame", L"version", L"write", L"space" };
static const wchar_t *const LP_LEVELS[] = { L"1_1", L"1_2", L"1_4", L"1_5", L"1_8", L"1_9", L"1_11", L"1_15", L"1_21", L"1_22", L"1_24" };
static const int LP_NLEVELS = 11;
static const wchar_t *const LP_SUFFIX[] = { L"_level_a.str.allweapons", L"_scr.abk", L"_audio.ubr" };

/* one file, mapped for reading */
struct LpMap {
    HANDLE f = INVALID_HANDLE_VALUE, m = NULL;
    const uint8_t *p = NULL;
    uint64_t n = 0;
    LpMap() {}
    LpMap(const LpMap &) = delete;
    LpMap &operator=(const LpMap &) = delete;
    bool Open(const std::wstring &path)
    {
        LARGE_INTEGER sz;
        f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &sz) || !sz.QuadPart) return false;
        n = (uint64_t)sz.QuadPart;
        m = CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL);
        p = m ? (const uint8_t *)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0) : NULL;
        return p != NULL;
    }
    ~LpMap()
    {
        if (p) UnmapViewOfFile(p);
        if (m) CloseHandle(m);
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    }
};

static bool LpSha256(const uint8_t *d, size_t n, uint8_t out[32])
{
    BCRYPT_ALG_HANDLE a = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    bool ok = BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 && BCryptCreateHash(a, &h, NULL, 0, NULL, 0, 0) == 0 &&
              BCryptHashData(h, (PUCHAR)d, (ULONG)n, 0) == 0 && BCryptFinishHash(h, out, 32, 0) == 0;
    if (h) BCryptDestroyHash(h);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    return ok;
}

struct LpRd {
    const uint8_t *p, *e;
    bool bad = false;
    LpRd(const uint8_t *a, const uint8_t *b) : p(a), e(b) {}
    uint64_t V()
    {
        uint64_t v = 0;
        for (int s = 0; s < 63; s += 7) {
            if (p >= e) break;
            uint8_t c = *p++;
            v |= (uint64_t)(c & 127) << s;
            if (!(c & 128)) return v;
        }
        bad = true;
        return 0;
    }
    const uint8_t *B(uint64_t n)
    {
        if (bad || n > (uint64_t)(e - p)) { bad = true; return NULL; }
        const uint8_t *r = p;
        p += n;
        return r;
    }
    std::string S()
    {
        uint64_t n = V();
        const uint8_t *b = n < 200 ? B(n) : NULL;
        if (!b) { bad = true; return std::string(); }
        return std::string((const char *)b, (size_t)n);
    }
};

static std::wstring LpDir(const std::wstring &base) { return base + L"mods\\recomp\\levelpatch\\"; }

/* all three files of the level are there (the game asks the same) */
static bool LpReady(const std::wstring &base, const std::wstring &level)
{
    for (const wchar_t *s : LP_SUFFIX) {
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (!GetFileAttributesExW((LpDir(base) + level + s).c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !a.nFileSizeLow)
            return false;
    }
    return true;
}
static bool LpHasRecipe(const std::wstring &base, const std::wstring &level)
{
    return GetFileAttributesW((LpDir(base) + level + L".lpd").c_str()) != INVALID_FILE_ATTRIBUTES;
}
static bool LpRemove(const std::wstring &base, const std::wstring &level)
{
    bool ok = true;
    for (const wchar_t *s : LP_SUFFIX) {
        std::wstring f = LpDir(base) + level + s;
        if (!DeleteFileW(f.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) ok = false;
    }
    return ok;
}

static LpErr LpBuild(const std::wstring &base, const std::wstring &level, const std::atomic<bool> &cancel)
{
    const std::wstring dir = LpDir(base);
    LpMap rec;
    if (!rec.Open(dir + level + L".lpd") || rec.n < 8 || memcmp(rec.p, "LPD1", 4)) return LP_NORECIPE;
    LpRd r(rec.p + 4, rec.p + rec.n);
    uint64_t nsrc = r.V();
    if (r.bad || !nsrc || nsrc > 64) return LP_NORECIPE;
    std::vector<LpMap> src((size_t)nsrc);
    for (auto &m : src) {
        std::string nm = r.S();
        uint64_t size = r.V();
        if (r.bad || nm.empty() || nm.find("..") != std::string::npos || nm.find(':') != std::string::npos) return LP_NORECIPE;
        std::wstring w(nm.begin(), nm.end());
        bool own = w[0] == L'@';
        if (!m.Open(own ? dir + w.substr(1) : base + L"game\\DATA\\" + w)) return own ? LP_NORECIPE : LP_NOGAME;
        if (m.n != size) return own ? LP_NORECIPE : LP_VERSION;
    }
    uint64_t nout = r.V();
    if (r.bad || nout != 3) return LP_NORECIPE;
    std::vector<std::wstring> tmp, fin;
    LpErr err = LP_OK;
    for (uint64_t o = 0; o < nout && err == LP_OK; o++) {
        std::string nm = r.S();
        uint64_t size = r.V();
        const uint8_t *sha = r.B(32);
        uint64_t oplen = r.V();
        const uint8_t *ops = r.B(oplen);
        if (r.bad || size > (64u << 20) || nm.find_first_of("\\/:") != std::string::npos) { err = LP_NORECIPE; break; }
        std::vector<uint8_t> out((size_t)size);
        std::vector<uint64_t> last((size_t)nsrc, 0);
        LpRd q(ops, ops + oplen);
        uint64_t at = 0;
        while (at < size && !q.bad) {
            uint64_t l = q.V();
            const uint8_t *b = q.B(l);
            if (!b || l > size - at) { q.bad = true; break; }
            memcpy(out.data() + at, b, (size_t)l);
            at += l;
            uint64_t c = q.V();
            if (!c) continue;
            uint64_t s = q.V(), z = q.V();
            if (q.bad || s >= nsrc || c > size - at) { q.bad = true; break; }
            uint64_t off = last[(size_t)s] + (uint64_t)((int64_t)(z >> 1) ^ -(int64_t)(z & 1));
            if (off > src[(size_t)s].n || c > src[(size_t)s].n - off) { q.bad = true; break; }
            memcpy(out.data() + at, src[(size_t)s].p + off, (size_t)c);
            at += c;
            last[(size_t)s] = off + c;
            if (cancel) { err = LP_CANCEL; break; }
        }
        if (err) break;
        uint8_t dg[32];
        if (q.bad) { err = LP_NORECIPE; break; }
        if (!LpSha256(out.data(), out.size(), dg) || memcmp(dg, sha, 32)) { err = LP_VERSION; break; }
        std::wstring name(nm.begin(), nm.end()), t = dir + name + L".tmp";
        HANDLE h = CreateFileW(t.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        DWORD put = 0;
        if (h == INVALID_HANDLE_VALUE) { err = LP_WRITE; break; }
        tmp.push_back(t);
        fin.push_back(dir + name);
        BOOL ok = WriteFile(h, out.data(), (DWORD)out.size(), &put, NULL) && put == out.size();
        DWORD why = ok ? 0 : GetLastError();
        CloseHandle(h);
        if (!ok) err = why == ERROR_DISK_FULL || why == ERROR_HANDLE_DISK_FULL ? LP_SPACE : LP_WRITE;
    }
    for (size_t i = 0; i < tmp.size() && err == LP_OK; i++)
        if (!MoveFileExW(tmp[i].c_str(), fin[i].c_str(), MOVEFILE_REPLACE_EXISTING)) err = LP_WRITE;
    if (err != LP_OK) for (auto &t : tmp) DeleteFileW(t.c_str());
    return err;
}
