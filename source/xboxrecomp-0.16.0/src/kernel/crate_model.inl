/* The weapon crate model: mods\recomp\crate\model.bin (mygame tools/crate_model/make.py). "MCR1", vertex count, PickupVertex list,
 * then RGBA8 with full mip chains: 6 colour layers 1024, 6 normal 512, 6 roughness/metal 512, the stencil 1024x256. */
static ID3D11VertexShader *crm_vs;
static ID3D11PixelShader *crm_ps;
static ID3D11Buffer *crm_vb;
static ID3D11ShaderResourceView *crm_srv[4];
static ID3D11SamplerState *crm_smp;
static UINT crm_count;
static int crm_state;

static ID3D11ShaderResourceView *crm_texture(FILE *f, UINT w, UINT h, UINT layers)
{
    D3D11_TEXTURE2D_DESC td = {0};
    D3D11_SUBRESOURCE_DATA sub[6 * 11];
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    size_t bytes = 0, at = 0;
    UINT mips = 0, x, y, l, m;
    unsigned char *data;
    for (x = w, y = h;; x = x > 1 ? x / 2 : 1, y = y > 1 ? y / 2 : 1) {
        bytes += (size_t)x * y * 4; mips++;
        if (x == 1 && y == 1) break;
    }
    data = (unsigned char *)malloc(bytes * layers);
    if (!data || mips > 11 || layers > 6 || fread(data, 1, bytes * layers, f) != bytes * layers) { free(data); return NULL; }
    for (l = 0; l < layers; l++)
        for (m = 0, x = w, y = h; m < mips; m++, x = x > 1 ? x / 2 : 1, y = y > 1 ? y / 2 : 1) {
            D3D11_SUBRESOURCE_DATA *s = &sub[l * mips + m];
            s->pSysMem = data + at; s->SysMemPitch = x * 4; s->SysMemSlicePitch = 0;
            at += (size_t)x * y * 4;
        }
    td.Width = w; td.Height = h; td.MipLevels = mips; td.ArraySize = layers; td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &td, sub, &tex))) {
        ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, NULL, &srv);
        ID3D11Texture2D_Release(tex);
    }
    free(data);
    return srv;
}

static void crate_model_init(void)
{
    const char *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH], magic[4];
    D3D11_BUFFER_DESC bd = {0};
    D3D11_SUBRESOURCE_DATA data = {0};
    D3D11_SAMPLER_DESC sd = {0};
    PickupVertex *v = NULL;
    UINT n = 0;
    FILE *f;
    int k;
    if (crm_state) return;
    crm_state = -1;
    snprintf(path, sizeof path, "%s\\recomp\\crate\\model.bin", d && d[0] ? d : "mods");
    f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "[CRATE] %s: not found (the old lid is drawn)\n", path); return; }
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "MCR1", 4) || fread(&n, 4, 1, f) != 1 || !n || n > 1000000) goto done;
    v = (PickupVertex *)malloc((size_t)n * sizeof *v);
    if (!v || fread(v, sizeof *v, n, f) != n) goto done;
    bd.ByteWidth = n * sizeof *v; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.Usage = D3D11_USAGE_IMMUTABLE;
    data.pSysMem = v;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, &data, &crm_vb))) goto done;
    if (!(crm_srv[0] = crm_texture(f, 1024, 1024, 6)) || !(crm_srv[1] = crm_texture(f, 512, 512, 6)) ||
        !(crm_srv[2] = crm_texture(f, 512, 512, 6)) || !(crm_srv[3] = crm_texture(f, 1024, 256, 1))) goto done;
    for (k = 0; k < 2; k++) {
        ID3DBlob *code = NULL, *err = NULL;
        HRESULT hr = D3DCompile(k_ar_hlsl, sizeof k_ar_hlsl - 1, "crate model", NULL, NULL, k ? "psCrate" : "vsCrate",
                                k ? "ps_4_0" : "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
        if (err) { fprintf(stderr, "[CRATE] %s\n", (const char *)ID3D10Blob_GetBufferPointer(err)); ID3D10Blob_Release(err); }
        if (FAILED(hr)) goto done;
        hr = k ? ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &crm_ps)
               : ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &crm_vs);
        ID3D10Blob_Release(code);
        if (FAILED(hr)) goto done;
    }
    sd.Filter = D3D11_FILTER_ANISOTROPIC; sd.MaxAnisotropy = 8;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP; sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &sd, &crm_smp))) goto done;
    crm_count = n;
    crm_state = 1;
done:
    free(v);
    fclose(f);
    fprintf(stderr, "[CRATE] model %s\n", crm_state > 0 ? "loaded" : "failed to load (the old lid is drawn)");
}

