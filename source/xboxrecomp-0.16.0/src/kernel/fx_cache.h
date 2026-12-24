/* COMPILED EFFECT SHADERS KEPT ON DISK (2026-12-22). The port's own effects (ambient occlusion, puffs, smoke, blood, sprites, HUD marks...)
 * are HLSL text in nv2a_gpu.c, and every start compiled all of them again on the render thread: about 1.4 s, most of it inside the first
 * level load. The compiled code is now kept in shader_cache\fx_<hash>.cso; the hash covers the text, the entry point, the target, the flags
 * and the compiler version, so a changed shader makes a new file. A file that does not check out is ignored and written again.
 * RECOMP_FX_CACHE=0 = compile every time. Included by nv2a_gpu.c after d3dcompiler.h. */
#ifndef FX_CACHE_H
#define FX_CACHE_H

static uint64_t fxc_fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    while (n--) {
        h ^= *b++;
        h *= 1099511628211ull;
    }
    return h;
}

static HRESULT fxc_compile(LPCVOID src, SIZE_T len, LPCSTR name, const D3D_SHADER_MACRO *def, ID3DInclude *inc, LPCSTR entry, LPCSTR target,
                           UINT flags, UINT flags2, ID3DBlob **code, ID3DBlob **err)
{
    static int on = -1;
    uint64_t key, head[4];
    char path[80], tmp[96];
    FILE *f;
    HRESULT hr;
    if (on < 0) {
        const char *e = getenv("RECOMP_FX_CACHE");
        on = !(e && *e == '0');
    }
    if (!on || def || inc || !code || !entry || !target)
        return D3DCompile(src, len, name, def, inc, entry, target, flags, flags2, code, err);
    key = fxc_fnv(14695981039346656037ull, src, len);
    key = fxc_fnv(key, entry, strlen(entry) + 1);
    key = fxc_fnv(key, target, strlen(target) + 1);
    key = fxc_fnv(key, &flags, sizeof flags);
    key = fxc_fnv(key, &flags2, sizeof flags2);
    key = fxc_fnv(key, D3DCOMPILER_DLL_A, sizeof D3DCOMPILER_DLL_A);
    snprintf(path, sizeof path, "shader_cache\\fx_%016llx.cso", (unsigned long long)key);
    if ((f = fopen(path, "rb")) != NULL) {
        ID3DBlob *b = NULL;
        int ok = 0;
        if (fread(head, 1, sizeof head, f) == sizeof head && head[0] == 0x31584643584631ull && head[1] == key && head[2] > 0 && head[2] < (4u << 20)
            && SUCCEEDED(D3DCreateBlob((SIZE_T)head[2], &b)))
            ok = fread(ID3D10Blob_GetBufferPointer(b), 1, (size_t)head[2], f) == (size_t)head[2]
                 && fxc_fnv(14695981039346656037ull, ID3D10Blob_GetBufferPointer(b), (size_t)head[2]) == head[3];
        fclose(f);
        if (ok) {
            *code = b;
            if (err)
                *err = NULL;
            return S_OK;
        }
        if (b)
            ID3D10Blob_Release(b);
    }
    hr = D3DCompile(src, len, name, def, inc, entry, target, flags, flags2, code, err);
    if (SUCCEEDED(hr) && *code) {
        SIZE_T n = ID3D10Blob_GetBufferSize(*code);
        head[0] = 0x31584643584631ull;
        head[1] = key;
        head[2] = n;
        head[3] = fxc_fnv(14695981039346656037ull, ID3D10Blob_GetBufferPointer(*code), n);
        CreateDirectoryA("shader_cache", NULL);
        snprintf(tmp, sizeof tmp, "%s.%lu", path, (unsigned long)GetCurrentThreadId());
        if ((f = fopen(tmp, "wb")) != NULL) {
            int ok = fwrite(head, 1, sizeof head, f) == sizeof head && fwrite(ID3D10Blob_GetBufferPointer(*code), 1, n, f) == n;
            ok = fclose(f) == 0 && ok;
            if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING))
                remove(tmp);
        }
    }
    return hr;
}
#endif
