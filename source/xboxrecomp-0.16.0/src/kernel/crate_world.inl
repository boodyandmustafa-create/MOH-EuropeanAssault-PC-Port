/* The weapon crate INSIDE the game's scene: the new model is drawn into the scene's own colour and depth, at the same border as the gibs (after the
 * solid world, before the first draw that blends without writing depth), so soldiers and walls hide it, smoke and fire pass in front of it, the
 * passes that shade the world shade it too, and the HUD stays on top. A frame that never reaches that border draws it at the depth clear. */
static ID3D11VertexShader *crw_vs;
static ID3D11PixelShader *crw_ps;
static ID3D11Buffer *crw_cb;
static ID3D11DepthStencilState *crw_ds_box, *crw_ds_mesh;
static ID3D11BlendState *crw_bs;
static int crw_state;
static uint32_t s_crw_done;                 /* the frame the crates were last drawn */

static int crate_world_init(void)
{
    D3D11_BUFFER_DESC bd = {0};
    D3D11_DEPTH_STENCIL_DESC dd;
    D3D11_BLEND_DESC bl;
    int k;
    if (crw_state) return crw_state > 0;
    crw_state = -1;
    for (k = 0; k < 2; k++) {
        ID3DBlob *code = NULL, *err = NULL;
        HRESULT hr = D3DCompile(k_ar_hlsl, sizeof k_ar_hlsl - 1, "crate box", NULL, NULL, k ? "psCrBox" : "vsCrBox",
                                k ? "ps_4_0" : "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
        if (err) { fprintf(stderr, "[CRATE] %s\n", (const char *)ID3D10Blob_GetBufferPointer(err)); ID3D10Blob_Release(err); }
        if (FAILED(hr)) return 0;
        hr = k ? ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &crw_ps)
               : ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &crw_vs);
        ID3D10Blob_Release(code);
        if (FAILED(hr)) return 0;
    }
    bd.ByteWidth = 32; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &crw_cb))) return 0;
    memset(&dd, 0, sizeof dd);
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_GREATER;                /* the box: only pushes depth farther */
    if (FAILED(ID3D11Device_CreateDepthStencilState(s_dev, &dd, &crw_ds_box))) return 0;
    dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    if (FAILED(ID3D11Device_CreateDepthStencilState(s_dev, &dd, &crw_ds_mesh))) return 0;
    memset(&bl, 0, sizeof bl);
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &crw_bs))) return 0;
    crw_state = 1;
    return 1;
}

static void crate_world_draw(GpuSurf *s, GpuDepth *z, int inl)
{
    ArmorDraw items[80];
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *empty[4] = {0};
    ID3D11Buffer *nocb[2] = {0};
    UINT stride = sizeof(PickupVertex), offset = 0, w, h;
    float cw[8], A, B;
    int i, n, pass, copied;
    static unsigned stat[2];
    static DWORD lastlog;
    if (s_crw_done == s_frame || !game_crate_active() || !s_ao_draws)     /* nothing solid yet: a clear at the start of a frame */
        return;
    if (!s || !z || s != s_ao_s || z != s_ao_z || !s->used || !s->rtv || !z->dsv || s->tex != s_ao_key_tex)
        return;
    if (!(s_ao_A > 0.99f) || nv2a_gpu_world_view_age() > 30u)
        return;
    case_prepare();
    if (case_gpu != 1 || crm_state != 1 || !drop_ready() || !crate_world_init())
        return;                                             /* no model: the old lid at present time, as before */
    s_crw_done = s_frame;                                   /* once per frame, whatever happens below */
    n = crate_snapshot(items, 80, NULL);
    if (n <= 0)
        return;
    wd_ab(&A, &B);
    w = SC_W(s->d.width); h = SC_H(s->d.height);
    cw[0] = s_pd_uvx; cw[1] = s_pd_uvy; cw[2] = (float)w; cw[3] = (float)h;
    cw[4] = A; cw[5] = B; cw[6] = cw[7] = 0.0f;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)crw_cb, 0, NULL, cw, 0, 0);
    vp.TopLeftX = vp.TopLeftY = 0.0f; vp.Width = (float)w; vp.Height = (float)h; vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 8, 1, empty);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);      /* lets go of the depth before it is copied */
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(s_ctx, drop_rs);
    ID3D11DeviceContext_GSSetShader(s_ctx, NULL, NULL, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 2, 1, &drop_cb);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 2, 1, &drop_cb);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 3, 1, &crw_cb);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 3, 1, &crw_cb);
    /* one copy of the depth as the game left it, then: pass 0 = every stock tray inside its box loses its depth, pass 1 = the crates themselves */
    copied = gib_zcopy(z) && s_gib_zsrv;
    for (pass = copied ? 0 : 1; pass < 2; pass++) {
        if (!pass) {
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, z->dsv);
            ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, crw_ds_box, 0);
            ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
            ID3D11DeviceContext_VSSetShader(s_ctx, crw_vs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(s_ctx, crw_ps, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 8, 1, &s_gib_zsrv);
        } else {
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 8, 1, empty);
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, z->dsv);
            ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, crw_ds_mesh, 0);
            ID3D11DeviceContext_OMSetBlendState(s_ctx, crw_bs, NULL, 0xFFFFFFFFu);
            ID3D11DeviceContext_IASetInputLayout(s_ctx, drop_layout);
            ID3D11DeviceContext_IASetVertexBuffers(s_ctx, 0, 1, &crm_vb, &stride, &offset);
            ID3D11DeviceContext_VSSetShader(s_ctx, crm_vs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(s_ctx, crm_ps, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 4, 4, crm_srv);
            ID3D11DeviceContext_PSSetSamplers(s_ctx, 1, 1, &crm_smp);
        }
        for (i = 0; i < n; i++) {
            const ArmorDraw *d = &items[i];
            float cb[28] = {0};
            int j;
            memcpy(cb, d->centre, 12); cb[3] = d->heading;
            for (j = 0; j < 3; j++) memcpy(cb + 4 + 4 * j, d->rot + 3 * j, 12);
            cb[7] = d->th; cb[11] = d->tv; cb[15] = d->alpha;
            memcpy(cb + 16, d->normal, 12);
            cb[20] = d->mode; cb[21] = d->spin / 1.23828125f; cb[22] = d->phase;
            memcpy(cb + 24, d->box, 12);
            cb[27] = g_pickup_glint ? (float)(GetTickCount64() % 2600ULL) / 1000.f : -1.f;
            ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)drop_cb, 0, NULL, cb, 0, 0);
            ID3D11DeviceContext_Draw(s_ctx, pass ? crm_count : 36, 0);
        }
    }
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 4, 4, empty);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 2, 2, nocb);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 2, 2, nocb);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    bind_forget();
    s->dirty = 1;
    stat[inl ? 0 : 1]++;
    if (GetTickCount() - lastlog > 5000u) {
        lastlog = GetTickCount();
        fprintf(stderr, "[CRATE] in the scene: %d crate(s); frames in the stream %u / at the depth clear %u\n", n, stat[0], stat[1]);
    }
}
