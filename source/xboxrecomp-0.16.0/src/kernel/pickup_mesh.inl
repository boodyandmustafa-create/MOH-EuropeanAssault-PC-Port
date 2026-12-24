/* Immutable pickup meshes. The private depth plane resolves faces without touching
 * the game's depth buffers, which zdep reads for scenery and hands. */
extern volatile int g_pickup_glint;
static ID3D11VertexShader *drop_vs;
static ID3D11PixelShader *drop_ps;
static ID3D11InputLayout *drop_layout;
static ID3D11Buffer *drop_vb, *drop_cb;
static ID3D11RasterizerState *drop_rs;
static ID3D11ShaderResourceView *drop_skin;
static ID3D11DepthStencilView *drop_depth;
static UINT drop_first, drop_count, drop_dw, drop_dh;
static int drop_state;

static PickupVertex drop_point(float x,float y,float z,float metal)
{
    PickupVertex p={x,y,z+.21f-.105f*x*x-.085f*fabsf(x),metal,y,0,0,0};
    return p;
}

static void drop_tri(PickupVertex *dst, PickupVertex a, PickupVertex b, PickupVertex c)
{
    float x=b.x-a.x,y=b.y-a.y,z=b.z-a.z,u=c.x-a.x,v=c.y-a.y,w=c.z-a.z;
    float nx=y*w-z*v,ny=z*u-x*w,nz=x*v-y*u;
    float inv=1.0f/sqrtf(nx*nx+ny*ny+nz*nz+1e-18f);
    a.nx=b.nx=c.nx=nx*inv; a.ny=b.ny=c.ny=ny*inv; a.nz=b.nz=c.nz=nz*inv;
    dst[0]=a; dst[1]=b; dst[2]=c;
}

static PickupVertex drop_outline(int j,float k,float z,float metal)
{
    /* Clockwise perimeter, starting at the middle of the arched top. */
    int side=j>32?-1:1;
    float t=((side<0?64-j:j)-8)/24.0f;
    float h=fmaxf(0,(t-.37f)/.63f);
    float x=.81f*k*side*(t<0?1+3*t:powf(fmaxf(0,1-h*h),.65f));
    float y=(.89f-1.89f*fmaxf(0,t)-.095f*x*x*(1-fmaxf(t,0)))*k;
    return drop_point(x,y,z,metal);
}

static UINT drop_shield(PickupVertex *v)
{
    static const float bands[]={0,.22f,.44f,.66f,.87f,.88f,.90f,.97f,1,1,.96f,0};
    static const float heights[]={0,0,0,0,0,.018f,.04f,.04f,.012f,-.075f,-.09f,-.09f};
    static const float metals[]={0,0,0,0,-.45f,1,.57f,1,-.52f,.3f,-.3f};
    UINT n=0;
    for(int b=0;b<11;b++) for(int j=0;j<64;j++){
        PickupVertex a=drop_outline(j,bands[b],heights[b],metals[b]);
        PickupVertex c=drop_outline(j+1,bands[b+1],heights[b+1],metals[b]);
        PickupVertex d=drop_outline(j,bands[b+1],heights[b+1],metals[b]);
        PickupVertex e=drop_outline(j+1,bands[b],heights[b],metals[b]);
        if(b!=10){drop_tri(v+n,a,c,d);n+=3;}
        if(b!=0){drop_tri(v+n,a,e,c);n+=3;}
    }
    for(int j=0;j<64;j+=4){
        PickupVertex p=drop_outline(j,.935f,.061f,1);
        for(int i=0;i<8;i++){
            float a=i*.78539816f,b=a+.78539816f;
            drop_tri(v+n,p,drop_point(p.x+.021f*cosf(a),p.y+.021f*sinf(a),.039f,.9f),
                            drop_point(p.x+.021f*cosf(b),p.y+.021f*sinf(b),.039f,.9f));
            n+=3;
        }
    }
    return n;
}

extern volatile LONG case_gpu;
extern int game_crate_active(void);
extern int crate_snapshot(ArmorDraw *,int,float *);
static ID3D11ShaderResourceView *case_photo;
static ID3D11PixelShader *case_ps;
static UINT case_first,case_vertices;

/* Per-face UVs carry the material in the integral part of U.
 * 0/1 box wood/iron, 2/3 hinged wood/iron, 4 lock plate. */
static void case_box(PickupVertex *v,float x,float y,float z,float w,float d,float h,int mat)
{
    const float centre[3]={x,y,z},size[3]={w,d,h};
    const int order[6]={0,1,2,2,1,3};
    for(int face=0;face<6;face++){
        int axis=face/2,u=axis==0?1:0,b=3-axis-u;
        for(int j=0;j<6;j++){
            float pos[3],n[3]={0};
            int a=order[j]&1,c=order[j]>>1;
            n[axis]=face%2?1.f:-1.f;
            pos[axis]=centre[axis]+size[axis]*.5f*n[axis];
            pos[u]=centre[u]+size[u]*(a-.5f);
            pos[b]=centre[b]+size[b]*(c-.5f);
            v[case_vertices++]=(PickupVertex){pos[0],pos[1],pos[2],mat+.001f+.998f*a,.001f+.998f*c,n[0],n[1],n[2]};
        }
    }
}
static void case_mesh(PickupVertex *v)
{
    case_vertices=0;
    /* The stock object supplies the entire tray. Local zero is its top rim. */
    for(int s=-1;s<=1;s+=2){
        case_box(v,s*.397f,0,.018f,.041f,.382f,.036f,3);
        case_box(v,s*.397f,.187f,.003f,.079f,.018f,.019f,1);
        for(int t=-1;t<=1;t+=2)
            case_box(v,s*.397f,t*.149f,.037f,.012f,.012f,.004f,3);
    }
    for(int j=-1;j<=1;j++)case_box(v,0,j*.125f,.016f,1.247f,.1235f,.030f,2);
    case_box(v,0,-.197f,-.032f,.083f,.022f,.122f,4);
}
static int drop_init(void)
{
    static const D3D11_INPUT_ELEMENT_DESC desc[]={
        {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,12,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,20,D3D11_INPUT_PER_VERTEX_DATA,0}};
    static const int corners[]={0,1,2,2,1,3};
    const PickupVertex *src;
    const unsigned short *ix;
    const unsigned char *rgb;
    PickupVertex *v;
    int nv,nt,w,h;
    D3D11_BUFFER_DESC bd={0};
    D3D11_RASTERIZER_DESC rs={0};
    D3D11_SUBRESOURCE_DATA data={0};
    HRESULT hr;
    if(drop_state) return drop_state>0;
    drop_state=-1;
    for(int k=0;k<2;k++){
        ID3DBlob *code=NULL,*err=NULL;
        hr=D3DCompile(k_ar_hlsl,sizeof k_ar_hlsl-1,"pickup",NULL,NULL,k?"psDrop":"vsDrop",
                      k?"ps_4_0":"vs_4_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err);
        if(err){
            fprintf(stderr,"[pickup] %s\n",(const char *)ID3D10Blob_GetBufferPointer(err));
            ID3D10Blob_Release(err);
        }
        if(FAILED(hr))return 0;
        void *p=ID3D10Blob_GetBufferPointer(code);
        SIZE_T len=ID3D10Blob_GetBufferSize(code);
        if(k)hr=ID3D11Device_CreatePixelShader(s_dev,p,len,NULL,&drop_ps);
        else {
            hr=ID3D11Device_CreateVertexShader(s_dev,p,len,NULL,&drop_vs);
            if(SUCCEEDED(hr))hr=ID3D11Device_CreateInputLayout(s_dev,desc,3,p,len,&drop_layout);
        }
        ID3D10Blob_Release(code);
        if(FAILED(hr))return 0;
    }
    rs.FillMode=D3D11_FILL_SOLID; rs.CullMode=D3D11_CULL_NONE; rs.DepthClipEnable=TRUE;
    if(FAILED(ID3D11Device_CreateRasterizerState(s_dev,&rs,&drop_rs)))return 0;
    bd.ByteWidth=112; bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    if(FAILED(ID3D11Device_CreateBuffer(s_dev,&bd,NULL,&drop_cb)))return 0;
    if(smoke_pickup_mesh(&src,&ix,&rgb,&nv,&nt,&w,&h)){
        ID3D11Texture2D *tex=NULL;
        D3D11_TEXTURE2D_DESC td={0};
        unsigned char *rgba=malloc((size_t)w*h*4);
        if(rgba){
            for(int i=0;i<w*h;i++){memcpy(rgba+4*i,rgb+3*i,3);rgba[4*i+3]=255;}
            td.Width=w;td.Height=h;td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;
            td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.Usage=D3D11_USAGE_IMMUTABLE;
            td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            data.pSysMem=rgba; data.SysMemPitch=w*4;
            if(SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev,&td,&data,&tex))){
                ID3D11Device_CreateShaderResourceView(s_dev,(ID3D11Resource*)tex,NULL,&drop_skin);
                ID3D11Texture2D_Release(tex);
            }
            free(rgba);
        }
        if(drop_skin)drop_count=3*nt;
    }
    /* 6 marker vertices + 64*20*3 shield vertices + 16*8*3 rivet vertices. */
    v=malloc(sizeof(*v)*(4230+drop_count+15*36));
    if(!v)return 0;
    for(int i=0;i<6;i++){
        float x=(corners[i]&1)?1.f:-1.f,y=(corners[i]&2)?1.f:-1.f;
        v[i]=(PickupVertex){.16f*x,.16f*y,0,x,y,0,0,1};
    }
    drop_first=6+drop_shield(v+6);
    for(UINT i=0;i<drop_count;i++){
        if(ix[i]>=nv){drop_count=0;break;}
        v[drop_first+i]=src[ix[i]];
    }
    case_first=drop_first+drop_count;
    case_mesh(v+case_first);
    bd.ByteWidth=(case_first+case_vertices)*sizeof(*v);
    bd.BindFlags=D3D11_BIND_VERTEX_BUFFER;bd.Usage=D3D11_USAGE_IMMUTABLE;
    data.pSysMem=v; data.SysMemPitch=0;
    hr=ID3D11Device_CreateBuffer(s_dev,&bd,&data,&drop_vb);
    free(v);
    if(FAILED(hr))return 0;
    drop_state=1;
    return 1;
}

static int drop_ready(void)
{
    ID3D11Texture2D *z=NULL;
    D3D11_TEXTURE2D_DESC td={0};
    if(!drop_init())return 0;
    if(drop_depth && drop_dw==s_sc_w && drop_dh==s_sc_h)return 1;
    if(drop_depth){ID3D11DepthStencilView_Release(drop_depth);drop_depth=NULL;}
    td.Width=s_sc_w;td.Height=s_sc_h;td.ArraySize=td.MipLevels=td.SampleDesc.Count=1;
    td.Format=DXGI_FORMAT_D24_UNORM_S8_UINT;td.BindFlags=D3D11_BIND_DEPTH_STENCIL;
    if(FAILED(ID3D11Device_CreateTexture2D(s_dev,&td,NULL,&z)))return 0;
    ID3D11Device_CreateDepthStencilView(s_dev,(ID3D11Resource*)z,NULL,&drop_depth);
    ID3D11Texture2D_Release(z);
    drop_dw=s_sc_w;drop_dh=s_sc_h;
    return drop_depth!=NULL;
}

/* Orthographic portraits from the actual mesh buffers, cached across frames. */
static ID3D11ShaderResourceView *drop_icons[2];
static void drop_portraits(void)
{
    D3D11_TEXTURE2D_DESC td={0};
    D3D11_VIEWPORT vp={0,0,256,256,0,1};
    ID3D11DepthStencilView *depth=NULL;
    ID3D11Texture2D *z=NULL;
    const float clear[4]={0};
    td.Width=td.Height=256;
    td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;
    td.Format=DXGI_FORMAT_D24_UNORM_S8_UINT;
    td.BindFlags=D3D11_BIND_DEPTH_STENCIL;
    if(FAILED(ID3D11Device_CreateTexture2D(s_dev,&td,NULL,&z)))return;
    ID3D11Device_CreateDepthStencilView(s_dev,(ID3D11Resource*)z,NULL,&depth);
    ID3D11Texture2D_Release(z);
    if(!depth)return;
    td.MipLevels=0;
    td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    td.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags=D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ID3D11DeviceContext_RSSetViewports(s_ctx,1,&vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx,NULL,NULL,0xffffffffu);
    for(int k=0;k<2;k++){
        ID3D11Texture2D *tex=NULL;
        ID3D11RenderTargetView *rt=NULL;
        float cb[28]={0};
        if(drop_icons[k] || (k && !drop_count))continue;
        if(FAILED(ID3D11Device_CreateTexture2D(s_dev,&td,NULL,&tex)))continue;
        if(SUCCEEDED(ID3D11Device_CreateRenderTargetView(s_dev,(ID3D11Resource*)tex,NULL,&rt))){
            cb[15]=1;cb[20]=(float)k;cb[23]=-1;
            ID3D11DeviceContext_UpdateSubresource(s_ctx,(ID3D11Resource*)drop_cb,0,NULL,cb,0,0);
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx,1,&rt,depth);
            ID3D11DeviceContext_ClearDepthStencilView(s_ctx,depth,D3D11_CLEAR_DEPTH,1,0);
            ID3D11DeviceContext_ClearRenderTargetView(s_ctx,rt,clear);
            ID3D11DeviceContext_Draw(s_ctx,k?drop_count:drop_first-6,k?drop_first:6);
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx,0,NULL,NULL);
            if(SUCCEEDED(ID3D11Device_CreateShaderResourceView(s_dev,(ID3D11Resource*)tex,NULL,&drop_icons[k])))
                ID3D11DeviceContext_GenerateMips(s_ctx,drop_icons[k]);
            ID3D11RenderTargetView_Release(rt);
        }
        ID3D11Texture2D_Release(tex);
    }
    ID3D11DepthStencilView_Release(depth);
    ID3D11DeviceContext_OMSetBlendState(s_ctx,s_hb_bs,NULL,0xffffffffu);
}

static int drop_draw(const D3D11_VIEWPORT *frame,const ArmorDraw *items,int n,float *pc,int zok)
{
    UINT stride=sizeof(PickupVertex),offset=0;
    ID3D11Buffer *none=NULL;
    ID3D11ShaderResourceView *empty=NULL;
    int glow=g_pickup_glint, first=0;
    float pulse=glow?pickup_pulse():0;
    while(first<n && items[first].mode==2)first++;
    if(first==n || !drop_ready())return 0;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx,1,&s_sc_rtv,drop_depth);
    ID3D11DeviceContext_ClearDepthStencilView(s_ctx,drop_depth,D3D11_CLEAR_DEPTH,1,0);
    ID3D11DeviceContext_RSSetViewports(s_ctx,1,frame);
    ID3D11DeviceContext_RSSetState(s_ctx,drop_rs);
    ID3D11DeviceContext_IASetInputLayout(s_ctx,drop_layout);
    ID3D11DeviceContext_IASetVertexBuffers(s_ctx,0,1,&drop_vb,&stride,&offset);
    ID3D11DeviceContext_VSSetShader(s_ctx,drop_vs,NULL,0);
    ID3D11DeviceContext_PSSetShader(s_ctx,drop_ps,NULL,0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx,2,1,&drop_cb);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx,2,1,&drop_cb);
    ID3D11DeviceContext_UpdateSubresource(s_ctx,(ID3D11Resource*)s_ar_cb,0,NULL,pc,0,0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,1,&drop_skin);
    ID3D11DeviceContext_PSSetSamplers(s_ctx,0,1,&s_blit_smp);
    if(!glow && (!drop_icons[0] || (drop_count && !drop_icons[1]))){
        drop_portraits();
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx,1,&s_sc_rtv,drop_depth);
        ID3D11DeviceContext_RSSetViewports(s_ctx,1,frame);
    }
    for(int pass=0;pass<=(glow?0:1);pass++)for(int i=first;i<n;i++){
        const ArmorDraw *d=&items[i];
        float cb[28]={0};
        if(d->mode==2 || (pass && d->mode==4) || (d->mode==1 && !drop_count))continue;
        memcpy(cb,d->centre,12);cb[3]=d->heading;
        for(int j=0;j<3;j++)memcpy(cb+4+4*j,d->rot+3*j,12);
        cb[7]=d->th;cb[11]=d->tv;cb[15]=d->alpha;
        memcpy(cb+16,d->normal,12);
        cb[20]=d->mode+2*pass;cb[21]=pulse;cb[22]=d->phase*1.7f;
        if(d->mode==4){cb[22]=d->phase;cb[21]=d->spin/1.23828125f;memcpy(cb+24,d->box,12);cb[27]=g_pickup_glint?(float)(GetTickCount64()%2600ULL)/1000.f:-1.f;}
        cb[23]=zok?.06f:0;
        ID3D11DeviceContext_UpdateSubresource(s_ctx,(ID3D11Resource*)drop_cb,0,NULL,cb,0,0);
        if(pass){
            int k=d->mode>.5f;
            if(!drop_icons[k])continue;
            ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,1,&drop_icons[k]);
            ID3D11DeviceContext_Draw(s_ctx,6,0);
        }
        else if(d->mode==4){
            ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,1,&case_photo);
            ID3D11DeviceContext_Draw(s_ctx,case_vertices,case_first);
        }
        else if(d->mode>.5f)ID3D11DeviceContext_Draw(s_ctx,drop_count,drop_first);
        else ID3D11DeviceContext_Draw(s_ctx,drop_first-6,6);
    }
    ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,1,&empty);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx,2,1,&none);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx,2,1,&none);
    ID3D11DeviceContext_IASetVertexBuffers(s_ctx,0,1,&none,&stride,&offset);
    ID3D11DeviceContext_IASetInputLayout(s_ctx,NULL);
    ID3D11DeviceContext_VSSetShader(s_ctx,s_blit_vs,NULL,0);
    ID3D11DeviceContext_RSSetState(s_ctx,NULL);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx,1,&s_sc_rtv,NULL);
    return 1;
}
