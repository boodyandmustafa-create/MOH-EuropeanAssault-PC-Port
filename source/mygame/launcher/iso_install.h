/**
 * iso_install.h -- installs the game files from the player's own Xbox disc image (used by launcher.cpp only).
 *
 * An Xbox disc holds an XDVDFS volume: sector size 2048, volume descriptor in sector 32, directories stored as binary
 * trees. A trimmed image (XISO) starts with the volume; a full disc image (Redump) has the video partition first.
 * Nothing in the image is trusted: every offset, size and name is checked before it is used.
 *
 * The files are first copied into <base>\game_iso_tmp and only moved into <base>\game when all of them are complete,
 * DEFAULT.XBE last. A cancelled or broken install therefore never looks like an installed game. Anything of the same
 * name that is already in <base>\game is moved to <base>\game_backup_<time>, never deleted.
 */
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>

enum IsoErr { ISO_OK, ISO_CANCEL, ISO_OPEN, ISO_NOTXBOX, ISO_WRONGGAME, ISO_DAMAGED, ISO_READ, ISO_SPACE, ISO_WRITE, ISO_BUSY };
/* the text key of each result: launcher\lang\*.txt, "iso.e.<name>" */
static const wchar_t *const ISO_ERRKEY[] = { L"ok", L"cancel", L"open", L"notxbox", L"wronggame", L"damaged", L"read", L"space", L"write", L"busy" };

struct IsoProgress {
    std::atomic<uint64_t> done{ 0 }, total{ 0 };
    std::atomic<bool> cancel{ false };
};

class IsoImage {
public:
    struct Ent { std::wstring name; uint32_t sector, size; bool dir; };
    struct File { std::wstring rel; uint64_t off; uint32_t size; };

    ~IsoImage() { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }

    IsoErr Open(const std::wstring &path)
    {
        h_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        LARGE_INTEGER sz;
        if (h_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(h_, &sz)) return ISO_OPEN;
        len_ = (uint64_t)sz.QuadPart;
        /* trimmed image, full original-Xbox disc, and the layouts of later discs */
        static const uint64_t base[] = { 0, 0x18300000, 0x0FD90000, 0x02080000, 0x89D80000 };
        for (uint64_t b : base) {
            uint8_t vd[28];
            if (b + 0x10000 + 2048 > len_) continue;
            if (!Read(b + 0x10000, vd, sizeof vd)) return ISO_READ;
            if (memcmp(vd, "MICROSOFT*XBOX*MEDIA", 20)) continue;
            base_ = b;
            rootSec_ = U32(vd + 20);
            rootSize_ = U32(vd + 24);
            return ISO_OK;
        }
        return ISO_NOTXBOX;
    }

    /* Finds the three things the port needs and checks that this is the right game. */
    IsoErr Identify()
    {
        std::vector<Ent> root;
        IsoErr e = ReadDir(rootSec_, rootSize_, root);
        if (e) return e;
        bool x = false, d = false, g = false;
        for (auto &n : root) {
            if (!n.dir && Same(n.name, L"DEFAULT.XBE")) { xbe_ = n; x = true; }
            else if (n.dir && Same(n.name, L"DATA")) { data_ = n; d = true; }
            else if (!n.dir && Same(n.name, L"EAGLRM.O")) { eagl_ = n; g = true; }
        }
        if (!x) return ISO_WRONGGAME;
        if (!InFile(xbe_.sector, xbe_.size)) return ISO_DAMAGED;
        if (!RightGame()) return ISO_WRONGGAME;
        return d && g ? ISO_OK : ISO_DAMAGED;
    }

    /* Every file to copy, DEFAULT.XBE included; also proves that the image is long enough for all of them. */
    IsoErr List(std::vector<File> &files, std::vector<std::wstring> &dirs, uint64_t &total)
    {
        struct Todo { std::wstring rel; uint32_t sec, size; int depth; };
        std::vector<Todo> todo;
        std::set<uint32_t> seen;
        total = 0;
        auto add = [&](const std::wstring &rel, const Ent &n) {
            if (!InFile(n.sector, n.size)) return false;
            files.push_back({ rel, Off(n.sector), n.size });
            total += n.size;
            return files.size() < 20000;
        };
        if (!add(L"DEFAULT.XBE", xbe_) || !add(L"EAGLRM.O", eagl_)) return ISO_DAMAGED;
        dirs.push_back(L"DATA");
        todo.push_back({ L"DATA", data_.sector, data_.size, 0 });
        while (!todo.empty()) {
            Todo t = todo.back();
            todo.pop_back();
            if (t.size == 0) continue;
            if (t.depth > 16 || !seen.insert(t.sec).second) return ISO_DAMAGED;
            std::vector<Ent> v;
            IsoErr e = ReadDir(t.sec, t.size, v);
            if (e) return e;
            for (auto &n : v) {
                std::wstring rel = t.rel + L"\\" + n.name;
                if (n.dir) {
                    if (dirs.size() > 5000) return ISO_DAMAGED;
                    dirs.push_back(rel);
                    todo.push_back({ rel, n.sector, n.size, t.depth + 1 });
                } else if (!add(rel, n)) return ISO_DAMAGED;
            }
        }
        return files.size() > 2 ? ISO_OK : ISO_DAMAGED;      /* an empty DATA folder is not a game */
    }

    bool Read(uint64_t off, void *buf, uint32_t n)
    {
        LARGE_INTEGER p;
        p.QuadPart = (LONGLONG)off;
        DWORD got = 0;
        return SetFilePointerEx(h_, p, NULL, FILE_BEGIN) && ReadFile(h_, buf, n, &got, NULL) && got == n;
    }

    static bool Same(const std::wstring &a, const wchar_t *b) { return _wcsicmp(a.c_str(), b) == 0; }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
    uint64_t len_ = 0, base_ = 0;
    uint32_t rootSec_ = 0, rootSize_ = 0;
    Ent xbe_{}, data_{}, eagl_{};

    static uint32_t U32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
    static uint32_t U16(const uint8_t *p) { return p[0] | p[1] << 8; }
    uint64_t Off(uint32_t sector) const { return base_ + (uint64_t)sector * 2048; }
    bool InFile(uint32_t sector, uint32_t size) const { return Off(sector) + size <= len_; }

    /* A name from the image becomes part of a Windows path: refuse anything that could leave the folder. */
    static bool SafeName(const std::string &n)
    {
        if (n.empty() || n == "." || n == ".." || n.back() == '.' || n.back() == ' ') return false;
        for (unsigned char c : n) if (c < 32 || c > 126 || strchr("\\/:*?\"<>|", c)) return false;
        std::string s = n.substr(0, n.find('.'));
        while (!s.empty() && s.back() == ' ') s.pop_back();
        for (const char *r : { "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$" }) if (!_stricmp(s.c_str(), r)) return false;
        if (s.size() == 4 && (!_strnicmp(s.c_str(), "COM", 3) || !_strnicmp(s.c_str(), "LPT", 3)) && isdigit((unsigned char)s[3])) return false;
        return true;
    }

    IsoErr ReadDir(uint32_t sec, uint32_t size, std::vector<Ent> &out)
    {
        if (size < 14 || size > (4u << 20) || !InFile(sec, size)) return ISO_DAMAGED;
        std::vector<uint8_t> t(size);
        if (!Read(Off(sec), t.data(), size)) return ISO_READ;
        std::vector<uint32_t> todo{ 0 };
        std::set<uint32_t> seen;
        while (!todo.empty()) {
            uint32_t o = todo.back();
            todo.pop_back();
            if (!seen.insert(o).second || o + 14 > size) return ISO_DAMAGED;
            const uint8_t *p = &t[o];
            uint32_t l = U16(p), r = U16(p + 2), n = p[13];
            if (l == 0xFFFF) {                       /* padding: an empty directory */
                if (o == 0) return ISO_OK;
                return ISO_DAMAGED;
            }
            if (o + 14 + n > size) return ISO_DAMAGED;
            std::string name((const char *)p + 14, n);
            if (!SafeName(name)) return ISO_DAMAGED;
            out.push_back({ std::wstring(name.begin(), name.end()), U32(p + 4), U32(p + 8), (p[12] & 0x10) != 0 });
            if (l) todo.push_back(l * 4);
            if (r) todo.push_back(r * 4);
        }
        return ISO_OK;
    }

    /* The title in the XBE certificate. The title id covers a release that spells the title differently. */
    bool RightGame()
    {
        std::vector<uint8_t> h(std::min<uint32_t>(xbe_.size, 0x10000));
        if (h.size() < 0x200 || !Read(Off(xbe_.sector), h.data(), (uint32_t)h.size()) || memcmp(h.data(), "XBEH", 4)) return false;
        uint32_t base = U32(&h[0x104]), cert = U32(&h[0x118]);
        if (cert < base || (uint64_t)(cert - base) + 0x5C > h.size()) return false;
        const uint8_t *c = &h[cert - base];
        if (U32(c + 8) == 0x4541005E) return true;
        std::wstring title;
        for (int i = 0; i < 40; i++) {
            wchar_t ch = (wchar_t)U16(c + 12 + i * 2);
            if (!ch) break;
            title += (wchar_t)towlower(ch);
        }
        return title.find(L"european assault") != std::wstring::npos;
    }
};

/* Quick test: is this file a disc image of the game? Reads a few sectors only. */
static bool IsoIsGame(const std::wstring &path)
{
    IsoImage im;
    return im.Open(path) == ISO_OK && im.Identify() == ISO_OK;
}

/* Removes the temporary folder this installer made. Links are removed, never followed. */
static void IsoWipe(const std::wstring &dir)
{
    DWORD a = GetFileAttributesW(dir.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if ((a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                std::wstring p = dir + L"\\" + fd.cFileName;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW(p.c_str());
                else if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(p.c_str());
                else IsoWipe(p);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    RemoveDirectoryW(dir.c_str());
}

static IsoErr IsoWriteErr()
{
    DWORD e = GetLastError();
    return e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL ? ISO_SPACE : ISO_WRITE;
}

static IsoErr IsoCopy(IsoImage &im, const std::vector<IsoImage::File> &files, const std::wstring &tmp, IsoProgress &pr)
{
    std::vector<uint8_t> buf(4u << 20);
    for (auto &f : files) {
        HANDLE o = CreateFileW((tmp + L"\\" + f.rel).c_str(), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (o == INVALID_HANDLE_VALUE) return IsoWriteErr();
        IsoErr e = ISO_OK;
        for (uint32_t at = 0; at < f.size && !e; ) {
            uint32_t n = std::min<uint32_t>((uint32_t)buf.size(), f.size - at);
            DWORD put = 0;
            if (pr.cancel) e = ISO_CANCEL;
            else if (!im.Read(f.off + at, buf.data(), n)) e = ISO_READ;
            else if (!WriteFile(o, buf.data(), n, &put, NULL) || put != n) e = IsoWriteErr();
            at += n;
            if (!e) pr.done += n;
        }
        if (!CloseHandle(o) && !e) e = ISO_WRITE;
        if (e) return e;
    }
    return pr.cancel ? ISO_CANCEL : ISO_OK;
}

/* Moves the finished files into <base>\game. On a failure everything goes back to where it was. */
static IsoErr IsoCommit(const std::wstring &base, const std::wstring &tmp)
{
    const std::wstring game = base + L"game";
    CreateDirectoryW(game.c_str(), NULL);
    static const wchar_t *const item[] = { L"DATA", L"EAGLRM.O", L"DEFAULT.XBE" };
    std::vector<std::pair<std::wstring, std::wstring>> moved;
    std::wstring bak;
    auto mv = [&](const std::wstring &a, const std::wstring &b) {
        /* a virus scanner may hold a file that was only just written: try for up to 3 seconds */
        for (int i = 0; ; i++) {
            if (MoveFileExW(a.c_str(), b.c_str(), 0)) break;
            if (i == 15) return false;
            Sleep(200);
        }
        moved.push_back({ a, b });
        return true;
    };
    bool ok = true;
    for (int i = 2; i >= 0 && ok; i--) {             /* what is there already: DEFAULT.XBE leaves first */
        std::wstring p = game + L"\\" + item[i];
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        if (bak.empty()) {
            SYSTEMTIME t;
            GetLocalTime(&t);
            wchar_t s[64];
            swprintf(s, 64, L"game_backup_%04d%02d%02d_%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            bak = base + s;
            ok = CreateDirectoryW(bak.c_str(), NULL) != 0;
        }
        ok = ok && mv(p, bak + L"\\" + item[i]);
    }
    for (int i = 0; i < 3 && ok; i++) ok = mv(tmp + L"\\" + item[i], game + L"\\" + item[i]);
    if (ok) return ISO_OK;
    for (size_t i = moved.size(); i-- > 0; ) MoveFileExW(moved[i].second.c_str(), moved[i].first.c_str(), 0);
    if (!bak.empty()) RemoveDirectoryW(bak.c_str());  /* only goes when it is empty again */
    return ISO_WRITE;
}

/* The whole install. base = the launcher's folder with a trailing backslash. */
static IsoErr IsoInstall(const std::wstring &iso, const std::wstring &base, IsoProgress &pr)
{
    IsoImage im;
    IsoErr e = im.Open(iso);
    if (!e) e = im.Identify();
    std::vector<IsoImage::File> files;
    std::vector<std::wstring> dirs;
    uint64_t total = 0;
    if (!e) e = im.List(files, dirs, total);
    if (e) return e;
    pr.total = total;

    const std::wstring tmp = base + L"game_iso_tmp";
    HANDLE lock = CreateFileW((base + L"game_iso_tmp.lock").c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (lock == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION ? ISO_BUSY : ISO_WRITE;   /* another launcher is installing here */
    IsoWipe(tmp);                                    /* left by an install that was cut off */
    ULARGE_INTEGER room;
    if (GetDiskFreeSpaceExW(base.c_str(), &room, NULL, NULL) && room.QuadPart < total + (64ull << 20)) e = ISO_SPACE;
    if (!e && !CreateDirectoryW(tmp.c_str(), NULL)) e = IsoWriteErr();
    for (size_t i = 0; i < dirs.size() && !e; i++)
        if (!CreateDirectoryW((tmp + L"\\" + dirs[i]).c_str(), NULL)) e = IsoWriteErr();
    if (!e) e = IsoCopy(im, files, tmp, pr);
    if (!e) e = IsoCommit(base, tmp);
    IsoWipe(tmp);
    CloseHandle(lock);
    return e;
}
