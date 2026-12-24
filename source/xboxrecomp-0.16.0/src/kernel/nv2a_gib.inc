/* GIBS (mygame gibs.c): the pieces of a soldier a blast took apart. Drawn at the game's depth clear before the weapon pass, BEFORE the
 * world depth is copied and after the shading passes (AO, contact shadows, shine: they must not see the chunks as walls): the chunks are
 * tested against the world's depth, so walls hide them. What the game draws after that clear (living soldiers, the gun) paints over
 * them. One vertex buffer holds all shapes (built by gibs.c), one instance a chunk, one DrawInstanced a shape. Depth as in the game's own
 * picture: d = A + B / w (gib_depth: the game's STORED depth, (z + 1) / 2 of its OpenGL-style projection with near = params +0xB0; NOT the AO's
 * s_ao_A, s_ao_B, which are twice too near for this). The pixel shader is the second preview's, line for line: fibres, fat veins, clots, bumpy wet
 * highlights, light from above; how bright a chunk is follows the picture round it (a copy taken just before the chunks are drawn). */
extern int gib_any(void);
extern int gib_mesh(const float **verts, const int **first, const int **count);
extern int gib_collect(float *out, int max, int *per, float tans[2], float up[3]);
extern void gib_collect_cam(float rot[9], float t[3]);
extern volatile int g_pickup_glint;
extern int blood_puff_cam_get(float rot[9], float t[3], float eye[3], float *tanh_, float *tanv);

#define GIB_SHAPES 64
#define GIB_INST   448

static const char k_gib_hlsl[] =
    "cbuffer GC : register(b0) { float4 g_map; float4 g_dep; float4 g_up; float4 g_vp; float4 g_G[4]; };\n"   /* uvx, uvy, tan h, tan v ; A, B, light ; up ; size, game matrix on ; the game's world transform (view space -> SV_Position) */
    "Texture2D<float4> g_scene : register(t0);\n"
    "struct VI { float3 p : POSITION; float2 ms : MAT; float4 m0 : M0; float4 m1 : M1; float4 m2 : M2; float4 pr : M3; };\n"
    "struct VO { float4 pos : SV_Position; float3 vq : TEXCOORD0; float3 lp : TEXCOORD1; nointerpolation float2 ms : TEXCOORD2;\n"
    "            nointerpolation float4 c : TEXCOORD3; };\n"
    "float4 proj(float3 q) {\n"
    "  return float4(q.x * g_map.x / g_map.z + q.z * (g_map.x - 1), q.y * g_map.y / g_map.w + q.z * (1 - g_map.y), g_dep.x * q.z + g_dep.y, q.z);\n"
    "}\n"
    "VO vsg(VI i) {\n"
    "  VO o;\n"
    "  o.vq = float3(dot(i.m0.xyz, i.p) + i.m0.w, dot(i.m1.xyz, i.p) + i.m1.w, dot(i.m2.xyz, i.p) + i.m2.w);\n"
    "  o.lp = i.p + i.pr.x;\n"
    "  o.ms = i.ms;\n"
    "  o.c = float4(i.m0.w, i.m1.w, i.m2.w, i.pr.y);\n"
    "  float4 v4 = float4(o.vq, 1);\n"
    "  o.pos = g_vp.z > 0.5 ? float4(dot(g_G[0], v4), dot(g_G[1], v4), dot(g_G[2], v4), dot(g_G[3], v4)) : proj(o.vq);\n"
    "  return o;\n"
    "}\n"
    "float h(float3 p) { p = frac(p * 0.3183099 + 0.1); p *= 17.0; return frac(p.x * p.y * p.z * (p.x + p.y + p.z)); }\n"
    "float n3(float3 x) {\n"
    "  float3 i = floor(x), f = frac(x); f = f * f * (3.0 - 2.0 * f);\n"
    "  return lerp(lerp(lerp(h(i), h(i + float3(1,0,0)), f.x), lerp(h(i + float3(0,1,0)), h(i + float3(1,1,0)), f.x), f.y),\n"
    "              lerp(lerp(h(i + float3(0,0,1)), h(i + float3(1,0,1)), f.x), lerp(h(i + float3(0,1,1)), h(i + float3(1,1,1)), f.x), f.y), f.z);\n"
    "}\n"
    "float fb(float3 p) { return 0.55 * n3(p) + 0.3 * n3(p * 2.1) + 0.15 * n3(p * 4.3); }\n"
    /* how bright the picture is round the floor point under the chunk (a flying one does not take the sky's): 12 points on two rings, about 0.35 m and 0.55 m */
    "float scene_light(float3 c) {\n"
    "  if (c.z < 0.1) return 0.75;\n"
    "  float4 cl = proj(c);\n"
    "  float2 px = float2(cl.x / cl.w * 0.5 + 0.5, 0.5 - cl.y / cl.w * 0.5) * g_vp.xy;\n"
    "  float r = 0.35 * g_map.x / g_map.z / c.z * 0.5 * g_vp.x;\n"
    "  float sum = 0;\n"
    "  [unroll] for (int k = 0; k < 12; k++) {\n"
    "    float a = k * 0.5236, s = (k & 1) ? 1.6 : 1.0;\n"
    "    float2 q = clamp(px + float2(cos(a), 0.6 * sin(a)) * r * s, float2(0, 0), g_vp.xy - 1);\n"
    "    sum += dot(g_scene.Load(int3(q, 0)).rgb, float3(0.299, 0.587, 0.114));\n"
    "  }\n"
    "  return clamp(0.30 + sum / 12.0, 0.30, 1.1);\n"
    "}\n"
    "float4 psg(VO i) : SV_Target {\n"
    "  float3 v = normalize(-i.vq);\n"
    "  float3 n = normalize(cross(ddx(i.vq), ddy(i.vq)));\n"                        /* the flat face: sharp edges */
    "  if (dot(n, v) < 0) n = -n;\n"
    "  float mt = i.ms.x, st = i.ms.y;\n"
    "  if (mt < -0.5) {\n"
    "    float rg = -mt - 1.0; float r = floor(rg/256.0);\n"
"    float steel28 = step(255.5,st);\n"
"    float3 albedo = float3(r, rg-r*256.0, st-256.0*steel28)/255.0;\n"
    "    float lightM9 = 0.68 + 0.48*saturate(dot(n,g_up.xyz));\n"
    "    float3 glow = g_up.w * (0.55 + 0.45 * albedo) * float3(1.0, 0.96, 0.82);\n"
    "    float stripe = pow(saturate(1.0-abs(dot(reflect(-v,n),g_up.xyz)-0.56)),5.0);\n"
    "    float3 steelLight = steel28*(stripe*float3(0.25,0.28,0.31)-0.17*albedo*lightM9);\n"
    "    return float4(albedo*lightM9 + 0.07*pow(saturate(1-dot(n,v)),3.0) + glow + steelLight,1);\n"
    "  }\n"
    "  float lt = scene_light(i.c.xyz - g_up.xyz * i.c.w) * g_dep.z;\n"
    "  float ao = 0.55 + 0.45 * saturate((i.c.w + dot(i.vq - i.c.xyz, g_up.xyz)) * 22.0);\n"
    "  float3 p = i.lp;\n"
    "  float3 c; float gk = 1.0, bk = 1.0;\n"
    "  if (mt > 3.5) { c = float3(0.29, 0.31, 0.20) * (0.85 + 0.3 * n3(p * 40.0)); gk = 0.12; }\n"
    "  else if (mt > 2.5) { c = lerp(float3(0.17, 0.16, 0.09), float3(0.13, 0.004, 0.004), smoothstep(0.45, 0.6, fb(p * 2.2 + 9.0)));\n"
    "                       c *= 0.8 + 0.4 * n3(p * 28.0); gk = 0.12; bk = 0.85; }\n"
    "  else if (mt > 1.5) { c = lerp(float3(0.55, 0.34, 0.25), float3(0.2, 0.008, 0.006), smoothstep(0.42, 0.6, fb(p * 2.8 + 3.0))); gk = 0.3; bk = 0.85; }\n"
    "  else if (mt > 0.5) { c = lerp(float3(0.72, 0.66, 0.52), float3(0.35, 0.04, 0.03), smoothstep(0.45, 0.65, fb(p * 5.0))); gk = 0.4; bk = 0.85; }\n"
    "  else {\n"
    "    float w = fb(p * 2.3);\n"
    "    float3 q = float3(p.x * 1.3, p.y * 5.5, p.z * 5.5) + w * 3.0;\n"           /* fibres along the chunk */
    "    float3 dk = float3(0.17, 0.004, 0.008), rd = float3(0.55, 0.025, 0.022), hi = float3(0.78, 0.09, 0.05);\n"
    "    c = lerp(dk, rd, smoothstep(0.34, 0.62, fb(q)));\n"
    "    c = lerp(c, hi, smoothstep(0.62, 0.8, fb(p * 3.1 + 11.0)));\n"
    "    float vn = abs(n3(float3(p.x * 1.6, p.y * 4.2, p.z * 4.2) + w * 4.0) - 0.5);\n"
    "    float fm = smoothstep(0.076, 0.0, vn) * smoothstep(0.38, 0.6, n3(p * 1.6 + 4.0));\n"
    "    float clot = smoothstep(0.5, 0.72, fb(p * 2.6 + 7.0));\n"
    "    float fk = 1.0;\n"
    "    if (st > 0.5 && st < 1.5) { c = lerp(c, dk, smoothstep(0.45, 0.3, n3(q * 2.0)) * 0.7); gk = 0.55; bk = 0.85; fk = 0.7; }\n"
    "    if (st > 1.5 && st < 2.5) { c = lerp(c * 0.62, float3(0.045, 0.0, 0.003), clot * 0.9); gk = 0.35; bk = 0.8; fk = 0.35; }\n"
    "    else c = lerp(c, float3(0.075, 0.0, 0.004), clot * 0.75);\n"
    "    if (st > 2.5) { gk = 0.7; bk = 0.85; }\n"
    "    c = lerp(c, float3(0.82, 0.6, 0.52), fm * fk);\n"
    "  }\n"
    "  float3 bn = normalize(n + 0.55 * (float3(n3(p * 9.0), n3(p * 9.0 + 17.0), n3(p * 9.0 + 31.0)) - 0.5));\n"
    "  float3 L = normalize(g_up.xyz * 0.8 + float3(-0.45, 0.0, -0.3)), H = normalize(L + v);\n"
    "  float d = max(dot(n, L), 0.0);\n"
    "  float sp = pow(max(dot(bn, H), 0.0), 70.0) * 1.5 + pow(max(dot(n, H), 0.0), 14.0) * 0.16;\n"
    "  float3 col = c * (0.34 + 0.82 * d) * bk * lt * ao + sp * gk * lt * float3(1.0, 0.78, 0.72) * 0.8;\n"
    "  return float4(saturate(col), 1);\n"
    "}\n";

static ID3D11VertexShader *s_gib_vs;
static ID3D11PixelShader *s_gib_ps;
static ID3D11InputLayout *s_gib_il;
static ID3D11Buffer *s_gib_vb, *s_gib_ib, *s_gib_cb;
static ID3D11RasterizerState *s_gib_rs;
static ID3D11DepthStencilState *s_gib_ds;
static ID3D11BlendState *s_gib_bs;
static const int *s_gib_first, *s_gib_count;
static int s_gib_state;
static unsigned s_gib_done;
static ID3D11Texture2D *s_gib_scene;          /* the picture before the chunks: their brightness follows it */
static ID3D11ShaderResourceView *s_gib_srv;
static UINT s_gib_sw, s_gib_sh;

/* The shaders are compiled on a thread from the first frame (D3DCompile at -O3 took about a second: the game froze at the first explosion), and
 * the renderer is made as soon as the shapes exist (gibs.c builds them at the first game frame). */
static ID3DBlob *s_gib_bv, *s_gib_bp;
static HANDLE s_gib_th;
/* IN-STREAM DRAWING: the strip pass (see gib_strip). One full-screen triangle; the pixel shader writes the saved world depth back where the stencil
 * says a chunk is the topmost thing. */
static const char k_gib_strip_hlsl[] =
    "Texture2D<float> zt : register(t0);\n"
    "float4 vss(uint id : SV_VertexID) : SV_Position {\n"
    "  float2 q = float2((id << 1) & 2, id & 2);\n"
    "  return float4(q * float2(2, -2) + float2(-1, 1), 0, 1);\n"
    "}\n"
    "float pss(float4 p : SV_Position) : SV_Depth { return zt.Load(int3((int2)p.xy, 0)); }\n";
static ID3DBlob *s_gib_sbv, *s_gib_sbp;
static ID3D11VertexShader *s_gib_svs;
static ID3D11PixelShader *s_gib_sps;
static ID3D11DepthStencilState *s_gib_dsi, *s_gib_dss;   /* a chunk drawn in the stream / the strip pass */
static DWORD WINAPI gib_compile_th(LPVOID u)
{
    ID3DBlob *e = NULL;
    (void)u;
    if (FAILED(D3DCompile(k_gib_strip_hlsl, sizeof k_gib_strip_hlsl - 1, "gibs", NULL, NULL, "vss", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &s_gib_sbv, &e)))
        s_gib_sbv = NULL;
    if (e) { ID3D10Blob_Release(e); e = NULL; }
    if (FAILED(D3DCompile(k_gib_strip_hlsl, sizeof k_gib_strip_hlsl - 1, "gibs", NULL, NULL, "pss", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &s_gib_sbp, &e)))
        s_gib_sbp = NULL;
    if (e) { ID3D10Blob_Release(e); e = NULL; }
    if (FAILED(D3DCompile(k_gib_hlsl, sizeof k_gib_hlsl - 1, "gib", NULL, NULL, "vsg", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &s_gib_bv, &e)))
        s_gib_bv = NULL;
    if (e) { ID3D10Blob_Release(e); e = NULL; }
    if (FAILED(D3DCompile(k_gib_hlsl, sizeof k_gib_hlsl - 1, "gib", NULL, NULL, "psg", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &s_gib_bp, &e)))
        s_gib_bp = NULL;
    if (e) ID3D10Blob_Release(e);
    return 0;
}
static void gib_compile_wait(void)
{
    if (s_gib_th) {
        WaitForSingleObject(s_gib_th, INFINITE);
        CloseHandle(s_gib_th);
        s_gib_th = NULL;
    }
}

/* a private copy of the world's depth AND stencil, taken before the shading passes wipe the stencil marks (draws that paint colour but write no
 * depth: crates, a friend, glass: a chunk behind them must not show through). The chunks are drawn against this copy, after the passes. */
static ID3D11Texture2D *s_gib_zt;
static ID3D11DepthStencilView *s_gib_zdsv;
static ID3D11ShaderResourceView *s_gib_zsrv;   /* the same copy read as a plane: the strip pass puts the world's depth back under the chunks (see gib_strip) */
static ID3D11DepthStencilState *s_gib_ds2;
static UINT s_gib_zw, s_gib_zh;
static int s_gib_zok;
static int gib_zcopy(GpuDepth *z)
{
    D3D11_TEXTURE2D_DESC td;
    if (!z || !z->tex)
        return 0;
    ID3D11Texture2D_GetDesc(z->tex, &td);
    if (td.Format != DXGI_FORMAT_R24G8_TYPELESS || td.SampleDesc.Count > 1)
        return 0;
    if (!s_gib_zt || s_gib_zw != td.Width || s_gib_zh != td.Height) {
        D3D11_TEXTURE2D_DESC cd = td;
        D3D11_DEPTH_STENCIL_VIEW_DESC dv;
        D3D11_DEPTH_STENCIL_DESC dd;
        if (s_gib_zsrv) { ID3D11ShaderResourceView_Release(s_gib_zsrv); s_gib_zsrv = NULL; }
        if (s_gib_zdsv) { ID3D11DepthStencilView_Release(s_gib_zdsv); s_gib_zdsv = NULL; }
        if (s_gib_zt) { ID3D11Texture2D_Release(s_gib_zt); s_gib_zt = NULL; }
        cd.MipLevels = 1; cd.ArraySize = 1; cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE; cd.CPUAccessFlags = 0; cd.MiscFlags = 0;
        memset(&dv, 0, sizeof dv);
        dv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &cd, NULL, &s_gib_zt)) ||
            FAILED(ID3D11Device_CreateDepthStencilView(s_dev, (ID3D11Resource *)s_gib_zt, &dv, &s_gib_zdsv))) {
            if (s_gib_zt) { ID3D11Texture2D_Release(s_gib_zt); s_gib_zt = NULL; }
            return 0;
        }
        {   /* the plane view is optional: without it only the in-stream drawing is off */
            D3D11_SHADER_RESOURCE_VIEW_DESC sv;
            memset(&sv, 0, sizeof sv);
            sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1;
            if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_gib_zt, &sv, &s_gib_zsrv)))
                s_gib_zsrv = NULL;
        }
        s_gib_zw = td.Width; s_gib_zh = td.Height;
        if (!s_gib_ds2) {
            memset(&dd, 0, sizeof dd);
            dd.DepthEnable = TRUE;
            dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
            dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
            dd.StencilEnable = TRUE;
            dd.StencilReadMask = 0x40;                          /* painted but wrote no depth (a mate, a crate): its own bit, not the particle mark 0x80 */
            dd.StencilWriteMask = 0;
            dd.FrontFace.StencilFailOp = dd.FrontFace.StencilDepthFailOp = dd.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
            dd.FrontFace.StencilFunc = D3D11_COMPARISON_NOT_EQUAL;   /* ref 0x40: passes where the bit is not set */
            dd.BackFace = dd.FrontFace;
            if (FAILED(ID3D11Device_CreateDepthStencilState(s_dev, &dd, &s_gib_ds2)))
                s_gib_ds2 = NULL;
        }
    }
    if (!s_gib_ds2)
        return 0;
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_gib_zt, (ID3D11Resource *)z->tex);
    return 1;
}

static int gib_scene(GpuSurf *s)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(s->tex, &td);
    if (!s_gib_srv || s_gib_sw != td.Width || s_gib_sh != td.Height) {
        D3D11_TEXTURE2D_DESC cd = td;
        if (s_gib_srv) { ID3D11ShaderResourceView_Release(s_gib_srv); s_gib_srv = NULL; }
        if (s_gib_scene) { ID3D11Texture2D_Release(s_gib_scene); s_gib_scene = NULL; }
        cd.MipLevels = 1; cd.ArraySize = 1; cd.SampleDesc.Count = 1; cd.SampleDesc.Quality = 0;
        cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_SHADER_RESOURCE; cd.CPUAccessFlags = 0; cd.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &cd, NULL, &s_gib_scene)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_gib_scene, NULL, &s_gib_srv)))
            return 0;
        s_gib_sw = td.Width; s_gib_sh = td.Height;
    }
    if (td.SampleDesc.Count > 1)
        ID3D11DeviceContext_ResolveSubresource(s_ctx, (ID3D11Resource *)s_gib_scene, 0, (ID3D11Resource *)s->tex, 0, td.Format);
    else
        ID3D11DeviceContext_CopySubresourceRegion(s_ctx, (ID3D11Resource *)s_gib_scene, 0, 0, 0, 0, (ID3D11Resource *)s->tex, 0, NULL);
    return 1;
}

static int gib_init(void)
{
    static const D3D11_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "MAT", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "M", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "M", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "M", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "M", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    };
    ID3DBlob *code = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    D3D11_SUBRESOURCE_DATA sd;
    D3D11_RASTERIZER_DESC rd;
    D3D11_DEPTH_STENCIL_DESC dd;
    D3D11_BLEND_DESC bl;
    const float *verts = NULL;
    int nv;
    if (s_gib_state)
        return s_gib_state > 0;
    nv = gib_mesh(&verts, &s_gib_first, &s_gib_count);
    if (!nv)
        return 0;                                       /* the shapes are not built yet: try again */
    s_gib_state = -1;
    gib_compile_wait();
    if (s_gib_bv) { code = s_gib_bv; s_gib_bv = NULL; }
    if (!code && FAILED(D3DCompile(k_gib_hlsl, sizeof k_gib_hlsl - 1, "gib", NULL, NULL, "vsg", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[GIBS] vs compile failed%s%s\n", err ? "\n" : "", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) { ID3D10Blob_Release(err); err = NULL; }
    if (FAILED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_gib_vs)) ||
        FAILED(ID3D11Device_CreateInputLayout(s_dev, el, 6, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), &s_gib_il))) {
        fprintf(stderr, "[GIBS] vertex shader or input layout failed\n");
        ID3D10Blob_Release(code);
        return 0;
    }
    ID3D10Blob_Release(code);
    code = NULL;
    if (s_gib_bp) { code = s_gib_bp; s_gib_bp = NULL; }
    if (!code && FAILED(D3DCompile(k_gib_hlsl, sizeof k_gib_hlsl - 1, "gib", NULL, NULL, "psg", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[GIBS] ps compile failed%s%s\n", err ? "\n" : "", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_gib_ps))) {
        ID3D10Blob_Release(code);
        return 0;
    }
    ID3D10Blob_Release(code);
    memset(&bd, 0, sizeof bd);
    memset(&sd, 0, sizeof sd);
    bd.ByteWidth = (UINT)nv * 20u;
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    sd.pSysMem = verts;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, &sd, &s_gib_vb)))
        return 0;
    bd.ByteWidth = GIB_INST * 64u;
    bd.Usage = D3D11_USAGE_DEFAULT;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_gib_ib)))
        return 0;
    bd.ByteWidth = 128;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_gib_cb)))
        return 0;
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(ID3D11Device_CreateRasterizerState(s_dev, &rd, &s_gib_rs)))
        return 0;
    memset(&dd, 0, sizeof dd);
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    if (FAILED(ID3D11Device_CreateDepthStencilState(s_dev, &dd, &s_gib_ds)))
        return 0;
    memset(&bl, 0, sizeof bl);
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &s_gib_bs)))
        return 0;
    {   /* IN-STREAM DRAWING (optional: if any of this fails the chunks are drawn at the depth clear, as before) */
        D3D11_DEPTH_STENCIL_DESC id;
        ID3DBlob *sv = s_gib_sbv, *sp = s_gib_sbp;
        s_gib_sbv = s_gib_sbp = NULL;
        if (!sv && FAILED(D3DCompile(k_gib_strip_hlsl, sizeof k_gib_strip_hlsl - 1, "gibs", NULL, NULL, "vss", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &sv, NULL)))
            sv = NULL;
        if (!sp && FAILED(D3DCompile(k_gib_strip_hlsl, sizeof k_gib_strip_hlsl - 1, "gibs", NULL, NULL, "pss", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &sp, NULL)))
            sp = NULL;
        if (sv && sp &&
            SUCCEEDED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(sv), ID3D10Blob_GetBufferSize(sv), NULL, &s_gib_svs)) &&
            SUCCEEDED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(sp), ID3D10Blob_GetBufferSize(sp), NULL, &s_gib_sps))) {
            /* a chunk in the stream: tested against the live depth and written into it (what is drawn later without writing depth tests against the
             * chunks, like against any other solid). Stencil: not where a draw that painted without depth left 0x40; the chunk's own pixels get
             * 0x20 (topmost chunk, for the strip) and 0x80 (AO_NOSHADE_BIT: the shading passes and the pools leave it alone). ref 0xE0. */
            memset(&id, 0, sizeof id);
            id.DepthEnable = TRUE;
            id.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
            id.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
            id.StencilEnable = TRUE;
            id.StencilReadMask = 0x40;
            id.StencilWriteMask = 0xA0;
            id.FrontFace.StencilFailOp = id.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
            id.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
            id.FrontFace.StencilFunc = D3D11_COMPARISON_NOT_EQUAL;
            id.BackFace = id.FrontFace;
            if (FAILED(ID3D11Device_CreateDepthStencilState(s_dev, &id, &s_gib_dsi)))
                s_gib_dsi = NULL;
            /* the strip: every pixel carrying 0x20 gets the saved depth, and loses the bit (0x80 stays) */
            memset(&id, 0, sizeof id);
            id.DepthEnable = TRUE;
            id.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
            id.DepthFunc = D3D11_COMPARISON_ALWAYS;
            id.StencilEnable = TRUE;
            id.StencilReadMask = 0x20;
            id.StencilWriteMask = 0x20;
            id.FrontFace.StencilFailOp = id.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
            id.FrontFace.StencilPassOp = D3D11_STENCIL_OP_ZERO;
            id.FrontFace.StencilFunc = D3D11_COMPARISON_EQUAL;
            id.BackFace = id.FrontFace;
            if (FAILED(ID3D11Device_CreateDepthStencilState(s_dev, &id, &s_gib_dss)))
                s_gib_dss = NULL;
        } else {
            if (s_gib_svs) { ID3D11VertexShader_Release(s_gib_svs); s_gib_svs = NULL; }
            if (s_gib_sps) { ID3D11PixelShader_Release(s_gib_sps); s_gib_sps = NULL; }
        }
        if (sv) ID3D10Blob_Release(sv);
        if (sp) ID3D10Blob_Release(sp);
        fprintf(stderr, "[GIBS] in-stream drawing %s\n", (s_gib_svs && s_gib_sps && s_gib_dsi && s_gib_dss) ? "ready" : "NOT available (chunks are drawn at the depth clear)");
    }
    s_gib_state = 1;
    fprintf(stderr, "[GIBS] renderer ready (%d vertices)\n", nv);
    return 1;
}

/* at the depth clear, BEFORE pd_capture (which resets the draw count): is this the clear that follows the world? */
static int s_gib_pre;
static void gib_pre(GpuSurf *cs, GpuDepth *z)
{
    s_gib_pre = (s_pd_z == z && s_pd_draws >= 24u);
    if (s_gib_pre) { gdg_frame(); s_gdg.picked = s_gdg.nclr; }
    s_gib_zok = (s_gib_pre && gib_any() && cs == s_ao_s && s_gib_done != s_frame && gib_zcopy(z));   /* chunks already drawn this frame (in the stream): no second copy */
}

/* every depth clear (cheap): start the shader compile on the first one, make the renderer once it is done and the shapes are built */
static void gib_warm(void)
{
    static int started;
    if (s_gib_state)
        return;
    if (!started) {
        started = 1;
        s_gib_th = CreateThread(NULL, 0, gib_compile_th, NULL, 0, NULL);
        return;
    }
    if (s_gib_th && WaitForSingleObject(s_gib_th, 0) == WAIT_OBJECT_0)
        (void)gib_init();
}

/* DEPTH CALIBRATION LOG: the floor point under a few chunks (their true view depth w is known) against what the game's depth buffer holds there,
 * plus the chunk's own pixel (stored w and the stencil byte: 0x40 = painted without depth). The whole depth plane is copied into a staging texture
 * (a depth resource can only be copied whole) and read at a later draw without waiting. First 30 samples, one every 1.5 s. */
static ID3D11Texture2D *s_gib_stg;
static UINT s_gib_stw, s_gib_sth;
static struct { int on; float w[8]; UINT x[8], y[8]; int n; DWORD t; } s_gib_cal;
static int s_gib_cal_done;
static float gib_w_of(float d) { float e = d - s_ao_A; return e < -1e-7f ? s_ao_B / e : -1.0f; }
static void gib_calib_read(void)
{
    D3D11_MAPPED_SUBRESOURCE mp;
    HRESULT hr;
    int j;
    if (!s_gib_cal.on || !s_gib_stg)
        return;
    if (GetTickCount() - s_gib_cal.t > 3000u) { s_gib_cal.on = 0; return; }
    hr = ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_gib_stg, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mp);
    if (FAILED(hr))
        return;                                                 /* still drawing: next time */
    for (j = 0; j < s_gib_cal.n; j++) {
        const uint32_t *row;
        uint32_t r;
        float d, pred;
        if (s_gib_cal.w[j] <= 0.0f)
            continue;
        row = (const uint32_t *)((const uint8_t *)mp.pData + (size_t)s_gib_cal.y[j] * mp.RowPitch);
        r = row[s_gib_cal.x[j]];
        d = (float)(r & 0xFFFFFFu) / 16777215.0f;
        pred = s_ao_A + s_ao_B / s_gib_cal.w[j];
        fprintf(stderr, "[GIBCAL] %s pixel %u,%u true w %.2f: stored %.8f (means w %.2f), formula %.8f, diff %+.2e, stencil %02X\n", j < 4 ? "floor" : "chunk",
                s_gib_cal.x[j], s_gib_cal.y[j], (double)s_gib_cal.w[j], (double)d, (double)gib_w_of(d), (double)pred, (double)(d - pred), (unsigned)(r >> 24));
    }
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_gib_stg, 0);
    s_gib_cal.on = 0;
    s_gib_cal_done++;
}
static int gib_cal_pixel(const float q[3], const float tans[2], float *px, float *py)
{
    float nx, ny;
    if (q[2] < 1.0f)
        return 0;
    nx = q[0] * s_pd_uvx / tans[0] / q[2] + (s_pd_uvx - 1.0f);
    ny = q[1] * s_pd_uvy / tans[1] / q[2] + (1.0f - s_pd_uvy);
    *px = (nx * 0.5f + 0.5f) * (float)s_gib_zw;
    *py = (0.5f - ny * 0.5f) * (float)s_gib_zh;
    return *px >= 0.0f && *py >= 0.0f && *px < (float)s_gib_zw && *py < (float)s_gib_zh;
}
static void gib_calib(const float *inst, int n, const float up[3], const float tans[2])
{
    int j;
    if (s_gib_cal.on) { gib_calib_read(); return; }
    if (!s_gib_zt || s_gib_cal_done >= 30 || GetTickCount() - s_gib_cal.t < 1500u)
        return;
    if (!s_gib_stg || s_gib_stw != s_gib_zw || s_gib_sth != s_gib_zh) {
        D3D11_TEXTURE2D_DESC sd;
        if (s_gib_stg) { ID3D11Texture2D_Release(s_gib_stg); s_gib_stg = NULL; }
        ID3D11Texture2D_GetDesc(s_gib_zt, &sd);
        sd.BindFlags = 0; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &sd, NULL, &s_gib_stg)))
            { s_gib_stg = NULL; s_gib_cal_done = 99; return; }
        s_gib_stw = s_gib_zw; s_gib_sth = s_gib_zh;
    }
    memset(&s_gib_cal, 0, sizeof s_gib_cal);
    for (j = 0; j < 8; j++) {                                   /* entries 0..3: the floor point under chunk j/8; 4..7: the chunk's own centre */
        const float *m = inst + (size_t)(((j & 3) * 2 * n) / 8) * 16;
        float q[3] = { m[3], m[7], m[11] }, h = m[13], px, py;
        if (j < 4) { q[0] -= up[0] * h; q[1] -= up[1] * h; q[2] -= up[2] * h; }
        if (!gib_cal_pixel(q, tans, &px, &py))
            continue;
        s_gib_cal.w[j] = q[2]; s_gib_cal.x[j] = (UINT)px; s_gib_cal.y[j] = (UINT)py;
    }
    s_gib_cal.n = 8;
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_gib_stg, (ID3D11Resource *)s_gib_zt);
    s_gib_cal.on = 1;
    s_gib_cal.t = GetTickCount();
}

/* THE GAME'S OWN DEPTH (his request: the chunks must have exactly the depth the game gives its own things). Found 2026-12-17 in the game's code:
 * the projection (sub_0018B6C0 -> sub_00265F30, constants 1.0 at 0x2FE99C and -2.0 at 0x3162B8 in the XBE) is OpenGL-style. m[11] = 1 / near
 * with near = camera params +0xB0 = 0.05 (the matrix the AO reads, 20 / 20 / -2, was taken for a D3D one with near 0.1), z runs from -1 to 1,
 * and the depth buffer holds (z + 1) / 2 = A' + B' / w with A' = f / (f - n), B' = -n f / (f - n) = -n A'. The chunks used A = 1, B = -0.1:
 * twice too near, so anything closer than twice the chunk's distance (a soldier, a crate, smoke) lost to them. The old depth log saw exactly
 * that: the floor under every chunk read at 2.0x its true distance.
 * Here, at a world draw of this frame (23/3, 25/4, writing depth into the scene), the draw's OWN program and constant file run on the CPU
 * (nv2a_vsh_run_pos) for four world points 5 m apart, through the GPU path's own epilogue: stored depth = (z row . p) / (w row . p). A' = the
 * z row's slope against the w row (exact, whatever object matrix the draw has), C = what is left, k = the w row's length. The near comes with
 * the camera (blood_puff_camera_near): B' = -near * A'. When k * near = 1 (the draw has no scale of its own) C / k must say the same: logged. */
static struct {
    float Az, Ck, k, res, lin;   /* the last good world draw: slope, C / k, w row length, z-row error, linearity error */
    float A, B, near_, far_;     /* what the chunks used last time: d = A + B / w; the camera's near / far as read */
    unsigned frame, ver, pver;   /* the frame the slope is good for; constant / program version it came from */
    unsigned cand, evals, live, nearonly, fallback, nlin, nbad;
    int nins, src;               /* src: 1 game draw + near, 2 near only, 3 old numbers (RECOMP_GIBS_OLDDEPTH=1), 0 no near */
} s_gg;
extern int blood_puff_cam_near_get(float *near_, float *far_);
static int gg_sv(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, GpuSurf *s, const float p[3], float o[4])
{
    float in[NV2A_VSH_INPUTS][4], P[4], w;
    int k;
    for (k = 0; k < NV2A_VSH_INPUTS; k++) { in[k][0] = in[k][1] = in[k][2] = 0.0f; in[k][3] = 1.0f; }
    in[0][0] = p[0]; in[0][1] = p[1]; in[0][2] = p[2];
    if (!nv2a_vsh_run_pos(pg->prog, pg->nins, pg->consts, (const float (*)[4])in, P))
        return 0;
    w = P[3];
    if (!(w > 1e-4f) || !isfinite(P[0]) || !isfinite(P[1]) || !isfinite(P[2]))
        return 0;
    if (pg->hud_ys > 0.0f) P[1] = (pg->hud_yo + P[1] / 480.0f * pg->hud_ys) * 480.0f;
    P[0] *= pg->aa_sx;
    P[1] *= pg->aa_sy;
    o[0] = (P[0] / (float)s->d.width * 2.0f - 1.0f) * w;
    o[1] = (1.0f - P[1] / (float)s->d.height * 2.0f) * w;
    o[2] = P[2] / (st->zscale > 0 ? st->zscale : 16777215.0f) * w;
    o[3] = w;
    return 1;
}
static void gib_snap(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, GpuSurf *s)
{
    float rot[9], t[3], eye[3], tans[2], f[3], p[3], o[6][4], G[16], err = 0.0f, k, Az, res, C, n2;
    static const float off[6][3] = { {0, 0, 0}, {5, 0, 0}, {0, 5, 0}, {0, 0, 5}, {0.7f, -1.1f, 0.9f}, {0.9f, 0, -0.6f} };   /* 5 m steps: float rounding in the program / 5 */
    int i, j;
    if (!pg->prog || !pg->consts || !pg->nins || pg->weapon || pg->hud_k > 0.0f || !s->d.width || !s->d.height)
        return;
    {
        static unsigned cf;
        if (cf != s_frame) { cf = s_frame; s_gg.evals = 0; s_gg.cand = 0; }
    }
    s_gg.cand++;
    if (s_gg.frame == s_frame)
        return;                                             /* this frame has one */
    if (s_gg.frame && s_gg.ver == pg->const_version && s_gg.pver == pg->prog_version && s_gg.nins == (int)pg->nins) {
        s_gg.frame = s_frame;                               /* nothing changed since it was measured */
        return;
    }
    if (s_gg.evals >= 6u || !blood_puff_cam_get(rot, t, eye, &tans[0], &tans[1]))
        return;
    s_gg.evals++;
    f[0] = rot[2]; f[1] = rot[5]; f[2] = rot[8];             /* the view's forward axis in the world */
    for (j = 0; j < 6; j++) {
        float d = j == 5 ? 50.0f : 10.0f;
        for (i = 0; i < 3; i++) p[i] = eye[i] + f[i] * d + off[j][i];
        if (!gg_sv(st, pg, s, p, o[j]))
            return;
    }
    for (i = 0; i < 4; i++) {                               /* SV_Position_i = a . p + b, from the four first points */
        float a[3], b;
        for (j = 0; j < 3; j++) a[j] = (o[j + 1][i] - o[0][i]) * 0.2f;
        b = o[0][i] - (a[0] * (eye[0] + f[0] * 10.0f) + a[1] * (eye[1] + f[1] * 10.0f) + a[2] * (eye[2] + f[2] * 10.0f));
        G[i * 4 + 0] = a[0]; G[i * 4 + 1] = a[1]; G[i * 4 + 2] = a[2]; G[i * 4 + 3] = b;
    }
    for (j = 4; j < 6; j++) {                               /* is it really one linear map? (points 4 and 5 were not used to make it) */
        float d = j == 5 ? 50.0f : 10.0f;
        for (i = 0; i < 3; i++) p[i] = eye[i] + f[i] * d + off[j][i];
        for (i = 0; i < 4; i++) {
            float pr = G[i * 4] * p[0] + G[i * 4 + 1] * p[1] + G[i * 4 + 2] * p[2] + G[i * 4 + 3];
            float e = fabsf(pr - o[j][i]) / (fabsf(o[j][3]) + 1e-3f);
            if (e > err) err = e;
        }
    }
    if (err > 2e-3f) { s_gg.nlin++; return; }
    k = sqrtf(G[12] * G[12] + G[13] * G[13] + G[14] * G[14]);
    if (!(k > 1e-4f)) { s_gg.nbad++; return; }
    Az = (G[8] * G[12] + G[9] * G[13] + G[10] * G[14]) / (k * k);
    n2 = sqrtf(G[8] * G[8] + G[9] * G[9] + G[10] * G[10]);
    res = sqrtf((G[8] - Az * G[12]) * (G[8] - Az * G[12]) + (G[9] - Az * G[13]) * (G[9] - Az * G[13]) + (G[10] - Az * G[14]) * (G[10] - Az * G[14])) / (n2 + 1e-9f);
    C = G[11] - Az * G[15];
    if (!(Az > 0.9999f && Az < 1.02f) || !(res < 1e-3f) || !(C < 0.0f)) { s_gg.nbad++; return; }   /* not a perspective depth of the usual kind */
    s_gg.Az = Az; s_gg.Ck = C / k; s_gg.k = k; s_gg.res = res; s_gg.lin = err;
    s_gg.frame = s_frame;
    s_gg.ver = pg->const_version;
    s_gg.pver = pg->prog_version;
    s_gg.nins = (int)pg->nins;
}
/* the depth the chunks get: d = A + B / w (w = their view distance) */
static void gib_depth(float *A, float *B)
{
    static int old = -1;
    float n = 0.0f, f = 0.0f;
    int nok;
    if (old < 0) { const char *e = getenv("RECOMP_GIBS_OLDDEPTH"); old = e && e[0] == '1'; }
    nok = blood_puff_cam_near_get(&n, &f);
    s_gg.near_ = n; s_gg.far_ = f;
    if (old) {                                              /* the numbers before the fix, for an A/B */
        *A = s_ao_A; *B = s_ao_B; s_gg.src = 3; s_gg.fallback++;
    } else {                                                /* wd_ab (nv2a_gpu.c), shared with the puffs, pools, icons...: the slope a game draw gives */
        wd_ab(A, B);                                        /* jitters +-1e-4 (its positions are compressed): logged only, for comparison */
        if (nok) { s_gg.src = 2; s_gg.nearonly++; }
        else { s_gg.src = 0; s_gg.fallback++; }
    }
    s_gg.A = *A; s_gg.B = *B;
}

/* at the depth clear, AFTER the ambient occlusion / contact shadow / shine passes (they take a drawn chunk for a solid wall and
 * shade the floor round it: black patches under every piece): z still holds the world's depth */
/* IN-STREAM DRAWING (inl = 1, from draw_common): the game's own things are drawn in this order: solid world and props (all writing depth), then the
 * layers that do not (smoke, fire, particles, far faded walls and crates, glass, foliage). A chunk drawn at the depth clear, after all of them, painted
 * over every one of those layers wherever the solid depth said "nothing here": smoke in front of a chunk, a faded far wall, a crate drawn without depth.
 * So the chunks are drawn at the border between the two, before the first draw that blends without writing depth, into the live depth with depth
 * writing on: everything drawn later tests against them like against any other solid thing, and they are hidden by what was drawn before. The world's
 * depth before the chunks is kept (gib_zcopy) and put back under them at the depth clear (gib_strip), so the shading passes and the pools see the
 * world only, as they always did; the chunks' own pixels carry the 0x80 mark so those passes leave them alone. */
/* s_gib_in (nv2a_gpu.c, next to s_ao_marked): the frame in which the chunks sit in the live depth and the strip is still to run */
static int s_gib_in_n;
static unsigned s_gib_stat[4];            /* frames drawn in the stream / at the clear / strips / strips that could not run */
static void gib_draw_x(GpuSurf *cs, GpuDepth *z, int inl)
{
    static float inst[GIB_INST * 16];
    static DWORD lastlog;
    GpuSurf *s = s_ao_s;
    int per[GIB_SHAPES], n, sh, start = 0, why = 0, zok = inl ? 0 : s_gib_zok;
    float tans[2], up[3], cb[32], light;
    D3D11_VIEWPORT vp;
    D3D11_BOX box;
    ID3D11Buffer *vbs[2];
    UINT strides[2], offs[2];
    if (!inl)
        s_gib_zok = 0;
    if (!gib_any() || s_on <= 0 || s_gib_done == s_frame)
        return;
    if (!s || cs != s) return;                              /* another surface's clear (shadows, the radar): not ours */
    if (inl) {
        static unsigned tried;
        static int off = -1;
        if (off < 0) { const char *e = getenv("RECOMP_GIBS_INLINE"); off = e && e[0] == '0'; }
        if (off || tried == s_frame || z != s_ao_z)
            return;
        tried = s_frame;
    }
    if (!s->used || !s->rtv || !z->dsv || s->tex != s_ao_key_tex) why = 1;
    else if (!(s_ao_A > 0.99f)) why = 2;
    else if (!inl && !s_gib_pre) return;                    /* not the clear that follows the world */
    else if (nv2a_gpu_world_view_age() > 30u) why = 3;
    else if (!gib_init()) why = 4;
    else if (inl && !(s_gib_svs && s_gib_sps && s_gib_dsi && s_gib_dss)) return;
    if (why) {
        if (!inl && GetTickCount() - lastlog > 3000u) {
            lastlog = GetTickCount();
            fprintf(stderr, "[GIBS] not drawn (why=%d, A=%f)\n", why, (double)s_ao_A);
        }
        return;
    }
    if (inl && (!gib_zcopy(z) || !s_gib_zsrv))              /* the depth before the chunks, for the strip: without it the clear draws them as before */
        return;
    s_gib_done = s_frame;
    n = gib_collect(inst, GIB_INST, per, tans, up);
    if (n <= 0 || !gib_scene(s))
        return;
    {
        static float l = -1.0f;
        if (l < 0.0f) { const char *e = getenv("RECOMP_GIBS_LIGHT"); l = e ? (float)atof(e) : 1.0f; }
        light = l;
    }
    cb[0] = s_pd_uvx; cb[1] = s_pd_uvy; cb[2] = tans[0]; cb[3] = tans[1];
    {   /* the game's own viewport depth transform (constant file c[58] scale, c[59] offset): only logged for now */
        const float *vs = nv2a_vsh_constant(58), *vo = nv2a_vsh_constant(59);
        static int logged;
        if (logged < 6) {
            logged++;
            fprintf(stderr, "[GIBS] viewport depth transform at the clear: scale %.2f offset %.2f\n", (double)vs[2], (double)vo[2]);
        }
        {   /* the depth calibration log answered its question (the formula is right where a real surface is): off unless RECOMP_GIBS_CAL=1 */
            static int cal = -1;
            if (cal < 0) { const char *e = getenv("RECOMP_GIBS_CAL"); cal = e && e[0] == '1'; }
            if (zok && cal)
                gib_calib(inst, n, up, tans);
        }
        gib_depth(&cb[4], &cb[5]);                          /* the game's own stored depth (gib_snap / gib_depth): NOT the AO's A, B */
        cb[6] = light; cb[7] = 0.0f;
    }
    cb[8] = up[0]; cb[9] = up[1]; cb[10] = up[2]; cb[11] = g_pickup_glint ? pickup_pulse() : 0.0f;
    cb[12] = (float)SC_W(s->d.width); cb[13] = (float)SC_H(s->d.height); cb[14] = cb[15] = 0.0f;   /* cb[14] = 0: the plain projection (the g_G path stays unused: a world draw's matrix carries its own object offset) */
    memset(cb + 16, 0, 16 * sizeof(float));
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_gib_cb, 0, NULL, cb, 0, 0);
    box.left = 0; box.right = (UINT)n * 64u; box.top = 0; box.bottom = 1; box.front = 0; box.back = 1;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_gib_ib, 0, &box, inst, 0, 0);
    vp.TopLeftX = 0.0f; vp.TopLeftY = 0.0f; vp.Width = (float)SC_W(s->d.width); vp.Height = (float)SC_H(s->d.height); vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, zok ? s_gib_zdsv : z->dsv);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(s_ctx, s_gib_rs);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_gib_bs, NULL, 0xFFFFFFFFu);
    if (inl)
        ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, s_gib_dsi, 0xE0);
    else
        ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, zok ? s_gib_ds2 : s_gib_ds, 0x40);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, s_gib_il);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    vbs[0] = s_gib_vb; vbs[1] = s_gib_ib;
    strides[0] = 20; strides[1] = 64;
    offs[0] = offs[1] = 0;
    ID3D11DeviceContext_IASetVertexBuffers(s_ctx, 0, 2, vbs, strides, offs);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_gib_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 0, 1, &s_gib_cb);
    ID3D11DeviceContext_GSSetShader(s_ctx, NULL, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_gib_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 0, 1, &s_gib_cb);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_gib_srv);
    for (sh = 0; sh < GIB_SHAPES; sh++) {
        if (per[sh])
            ID3D11DeviceContext_DrawInstanced(s_ctx, (UINT)s_gib_count[sh], (UINT)per[sh], (UINT)s_gib_first[sh], (UINT)start);
        if (sh >= 41 && per[sh]) {
            static unsigned m9_draw_log;
            if (m9_draw_log++ < 3)
                fprintf(stderr, "[M9] submitted %d ground models, %d vertices each, frame %u\n", per[sh], s_gib_count[sh], s_frame);
        }
        start += per[sh];
    }
    vbs[1] = NULL;
    strides[1] = 0;
    ID3D11DeviceContext_IASetVertexBuffers(s_ctx, 1, 1, &vbs[1], &strides[1], &offs[1]);
    {   ID3D11ShaderResourceView *none = NULL;
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
    }
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    bind_forget();
    s->dirty = 1;
    gtr_event(3u, inl ? 1u : 0u);
    if (inl) {
        s_gib_in = s_frame;                                 /* the chunks are in the live depth and carry 0x20 / 0x80: the strip (nv2a_gpu_clear, ao_run) puts the world back */
        s_gib_in_n = n;
        s_gib_stat[0]++;
        s_ao_marked++;                                      /* the depth clear (or the AO run) must wipe the stencil marks */
    } else {
        s_gib_stat[1]++;
        gtr_dump(n);                                        /* the frame trace, if this frame is one of the four */
    }
    if (GetTickCount() - lastlog > 3000u) {
        lastlog = GetTickCount();
        fprintf(stderr, "[GIBS] drawn %s: %d pieces (A %f B %f, picture %.2f x %.2f, tan %.2f %.2f) own depth copy %d; soldier draws %u with depth / %u without, prop draws %u / %u; frames in the stream %u / at the clear %u / strips %u / strips lost %u\n",
                inl ? "IN THE STREAM" : "at the clear", n, (double)cb[4], (double)cb[5], (double)s_pd_uvx, (double)s_pd_uvy, (double)tans[0], (double)tans[1], zok,
                s_gib_dbg[0], s_gib_dbg[1], s_gib_dbg[2], s_gib_dbg[3], s_gib_stat[0], s_gib_stat[1], s_gib_stat[2], s_gib_stat[3]);
        fprintf(stderr, "[GIBS] depth: d = %.7f %+.6f / w from %s; game draw (program %d instr.): slope %.7f, C/k %.6f, k %.3f, k*near %.4f, z-row err %.1e, linear err %.1e, %s; "
                "camera near %.4f far %.2f; frames: game draw %u / near only %u / old or none %u; this frame draws seen %u, run %u; not linear %u, rejected %u; "
                "old numbers were %.7f %+.6f (a chunk at 10 m used to sit at %.2f m in the game's depth)\n",
                (double)s_gg.A, (double)s_gg.B, s_gg.src == 1 ? "GAME DRAW + NEAR" : s_gg.src == 2 ? "GAME NEAR (wd_ab)" : s_gg.src == 3 ? "OLD (RECOMP_GIBS_OLDDEPTH)" : "NO NEAR (half the old)",
                s_gg.nins, (double)s_gg.Az, (double)s_gg.Ck, (double)s_gg.k, (double)(s_gg.k * s_gg.near_), (double)s_gg.res, (double)s_gg.lin,
                s_gg.frame == s_frame ? "this frame" : "older",
                (double)s_gg.near_, (double)s_gg.far_, s_gg.live, s_gg.nearonly, s_gg.fallback, s_gg.cand, s_gg.evals, s_gg.nlin, s_gg.nbad,
                (double)s_ao_A, (double)s_ao_B,
                (s_gg.B < 0.0f && s_gg.A - (s_ao_A + s_ao_B / 10.0f) > 1e-9f) ? (double)(s_gg.B / (s_ao_A + s_ao_B / 10.0f - s_gg.A)) : 0.0);
        gdg_frame();
        fprintf(stderr, "[GIBS] this frame: %d depth clear(s) on the scene (draws before each %u/%u/%u/%u, this one is #%d); %d projection(s) A %.6f B %.6f / %.6f %.6f; %d viewport depth pair(s) %.1f,%.1f / %.1f,%.1f\n",
                s_gdg.nclr, s_gdg.draws[0], s_gdg.draws[1], s_gdg.draws[2], s_gdg.draws[3], s_gdg.picked, s_gdg.nproj,
                (double)s_gdg.pa[0], (double)s_gdg.pb[0], (double)s_gdg.pa[1], (double)s_gdg.pb[1], s_gdg.nvp,
                (double)s_gdg.vz[0][0], (double)s_gdg.vz[0][1], (double)s_gdg.vz[1][0], (double)s_gdg.vz[1][1]);
    }
}

static void gib_draw(GpuSurf *cs, GpuDepth *z)
{
    gib_draw_x(cs, z, 0);
}

/* from draw_common, at the border between the solid draws and the first one that blends without writing depth */
static void gib_inline(GpuSurf *s, GpuDepth *z)
{
    gib_draw_x(s, z, 1);
}

/* The chunks drawn in the stream sit in the live depth (so what is drawn after them hides behind them). Before anything reads that depth as the
 * WORLD's (the depth copy for the pools and wall blood, the AO / contact shadow / shine / sky passes, the weapon pass's clear): every pixel the
 * chunks still own (stencil 0x20, cleared by the pass; 0x80 stays) gets the saved world depth back. A solid draw made after the chunks that
 * passes the depth test over a chunk's pixel clears 0x20 there itself (draw_common, gib_clr), so its own depth survives. */
static void gib_strip(GpuDepth *zz)
{
    GpuSurf *s = s_ao_s;
    GpuDepth *z = s_ao_z;
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *none = NULL;
    if (s_gib_in != s_frame)
        return;
    s_gib_in = 0;
    if (!s || !z || !z->dsv || !s_gib_zsrv || !s_gib_zt || !s_gib_svs || !s_gib_sps || !s_gib_dss || (zz && zz != z)) {
        s_gib_stat[3]++;
        return;
    }
    vp.TopLeftX = 0.0f; vp.TopLeftY = 0.0f; vp.Width = (float)s_gib_zw; vp.Height = (float)s_gib_zh; vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, z->dsv);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(s_ctx, s_gib_rs);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, s_gib_dss, 0x20);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_gib_svs, NULL, 0);
    ID3D11DeviceContext_GSSetShader(s_ctx, NULL, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_gib_sps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_gib_zsrv);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    bind_forget();
    s_gib_stat[2]++;
    gtr_event(4u, 0u);
    gtr_dump(s_gib_in_n);                                   /* the frame trace, if this frame is one of the four */
}
