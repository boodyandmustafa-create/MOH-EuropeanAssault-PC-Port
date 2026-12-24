/* The crate's prompt: the Action button of the device in use (icon_swap_action_icon) and the words, floating above the crate;
 * during the lock challenge a help line at the bottom. Drawn once into a texture, again only when the device or binding changes. */
extern uint32_t icon_swap_action_icon(uint32_t *out);
extern int crate_prompt_anchor(float *sx, float *sy);

#define CP_W 1024
#define CP_H 200

/* words with a soft shadow into dst (straight ARGB), centred on (cx, cy) */
static void cp_text(uint32_t *dst, const WCHAR *text, int size, int cx, int cy, int spacing)
{
    HDC dc = CreateCompatibleDC(NULL);
    BITMAPINFO bi = { 0 };
    void *bits = NULL;
    HBITMAP bm;
    HFONT font;
    if (!dc) return;
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = CP_W; bi.bmiHeader.biHeight = -CP_H;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    font = CreateFontW(-size, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Bahnschrift SemiCondensed");
    if (bm && font && bits) {
        HGDIOBJ old = SelectObject(dc, bm), prior = SelectObject(dc, font);
        uint32_t *px = (uint32_t *)bits;
        SIZE ext;
        memset(bits, 0, CP_W * CP_H * 4);
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkMode(dc, TRANSPARENT);
        SetTextCharacterExtra(dc, spacing);
        GetTextExtentPoint32W(dc, text, lstrlenW(text), &ext);
        TextOutW(dc, cx - ext.cx / 2, cy - ext.cy / 2, text, lstrlenW(text));
        GdiFlush();
        for (int y = 0; y < CP_H; y++)
            for (int x = 0; x < CP_W; x++) {
                unsigned ink = px[y * CP_W + x] & 255u, sum = 0, shade;
                for (int dy = -4; dy <= 4; dy += 2)                  /* the shadow: a blurred copy, dropped by 3 */
                    for (int dx = -4; dx <= 4; dx += 2) {
                        int sx = x + dx, sy = y + dy - 3;
                        if (sx >= 0 && sx < CP_W && sy >= 0 && sy < CP_H) sum += px[sy * CP_W + sx] & 255u;
                    }
                shade = sum / 12u;
                if (shade > 215u) shade = 215u;
                unsigned a = ink + (255u - ink) * shade / 255u;
                if (a) {
                    unsigned c = ink * 255u / a;
                    uint32_t under = dst[y * CP_W + x];
                    if ((under >> 24) < a)
                        dst[y * CP_W + x] = (a << 24) | (c << 16) | ((c * 248u / 255u) << 8) | (c * 232u / 255u);
                }
            }
        SelectObject(dc, prior); SelectObject(dc, old);
    }
    if (font) DeleteObject(font);
    if (bm) DeleteObject(bm);
    DeleteDC(dc);
}

static ID3D11ShaderResourceView *cp_texture(int focus)
{
    static ID3D11ShaderResourceView *cache[2];
    static uint32_t cache_ser[2];
    static uint32_t icon[128 * 128];
    static DWORD asked;
    static uint32_t ser;
    int k = focus == 1 ? 0 : 1;
    if (GetTickCount() - asked > 200) { asked = GetTickCount(); ser = icon_swap_action_icon(icon); }
    if (cache[k] && cache_ser[k] == ser) return cache[k];
    if (cache[k]) { ID3D11ShaderResourceView_Release(cache[k]); cache[k] = NULL; }
    uint32_t *px = (uint32_t *)calloc(CP_W * CP_H, 4);
    if (!px) return NULL;
    if (ser) {
        /* above the words (focus 1), or at the left of the help line (focus 2) */
        int size = k ? 72 : 108, x0 = k ? 40 : (CP_W - size) / 2, y0 = k ? (CP_H - size) / 2 : 6;
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++) {
                unsigned r = 0, g = 0, b = 0, a = 0;
                for (int s = 0; s < 4; s++) {                        /* 2 x 2 samples per texel */
                    uint32_t p = icon[((y * 2 + (s >> 1)) * 128 / (size * 2)) * 128 + (x * 2 + (s & 1)) * 128 / (size * 2)];
                    unsigned pa = p >> 24;
                    a += pa; r += ((p >> 16) & 255) * pa; g += ((p >> 8) & 255) * pa; b += (p & 255) * pa;
                }
                if (a)
                    px[(y0 + y) * CP_W + x0 + x] = ((a / 4) << 24) | ((r / a) << 16) | ((g / a) << 8) | (b / a);
            }
    }
    if (!k)
        cp_text(px, L"UNLOCK CRATE", 50, CP_W / 2, 154, 6);
    else
        cp_text(px, L"TURN LOCK          MOUSE / RIGHT STICK  ADJUST          BACKSPACE / B  CANCEL", 34, CP_W / 2 + 56, CP_H / 2, 1);
    cache[k] = pbr_mk_rgba(px, CP_W, CP_H);
    cache_ser[k] = ser;
    free(px);
    return cache[k];
}

static void crate_prompt_draw(const D3D11_VIEWPORT *frame)
{
    extern volatile LONG crate_focus;
    extern volatile DWORD crate_input_until;
    int focus = crate_focus;
    if (!focus || (LONG)(crate_input_until - GetTickCount()) <= 0) return;
    float ui[4] = { 0 }, cb[4] = { 1, 1, -1, 1 };
    if (!crate_snapshot(NULL, 1, ui) || ui[0] >= 4 || !pg_init()) return;
    ID3D11ShaderResourceView *srv = cp_texture(focus), *none = NULL;
    if (!srv) return;
    D3D11_VIEWPORT v = *frame;
    v.Height = fminf(frame->Height * (focus == 1 ? .125f : .10f), frame->Width * .96f * CP_H / CP_W);
    v.Width = v.Height * CP_W / CP_H;
    float cx = .5f, cy = .91f;
    if (focus == 1) {
        float sx, sy;
        if (!crate_prompt_anchor(&sx, &sy)) return;
        cx = fminf(.85f, fmaxf(.15f, sx));
        cy = fminf(.80f, fmaxf(.18f, sy - .06f));
    }
    v.TopLeftX += frame->Width * cx - v.Width * .5f;
    v.TopLeftY += frame->Height * cy - v.Height * .5f;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_blit_cb, 0, NULL, cb, 0, 0);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &v);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xffffffffu);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_pg_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 0, 1, &s_blit_cb);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &srv);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xffffffffu);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, frame);
}
