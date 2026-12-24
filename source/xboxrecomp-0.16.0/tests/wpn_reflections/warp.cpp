#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <d3d11.h>
#include <d3dcompiler.h>
#define OK(x)                                                                                                          \
    do {                                                                                                               \
        HRESULT hr = (x);                                                                                              \
        if (FAILED(hr)) {                                                                                              \
            printf("line %d: %x\n", __LINE__, (unsigned)hr);                                                           \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)
/* Render actual wpn_post on flat and tilted synthetic triangles using WARP.
 * Cases: off, hand, default, polished, matte, cube, no lights, tilted. */
int main() {
    ID3D11Device *d;
    ID3D11DeviceContext *c;
    OK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c));
    ID3DBlob *vs, *ps;
    const char src[] = R"(
 struct O { float4 pos:SV_Position; noperspective float4 d0:COLOR0; noperspective float4 d1:COLOR1;
 noperspective float4 fog:TEXCOORD4; float4 t0:TEXCOORD0;float4 t1:TEXCOORD1;float4 t2:TEXCOORD2;float4 t3:TEXCOORD3; };
 O vs(uint id:SV_VertexID) { O o=(O)0; o.t0=float4(id%3==2 ? 2:0,id%3==1?2:0,0,1);
 o.pos=float4(o.t0.x*2-1,o.t0.y*2-1,0.5,1);
 if(id>=9){o.pos.y=(id==10 ? 0.20:-0.15);o.pos/=1-4*o.pos.y;}
 else if(id>=6){o.pos.y=(id==7 ? 0.65:-0.15);o.pos/=1-0.82*o.pos.y;}
 else if(id>=3){o.pos.x=(id==5 ? 0.45:-0.15);o.pos/=1-2*o.pos.x;}o.d0=1;return o; })";
    OK(D3DCompile(src, sizeof src - 1, 0, 0, 0, "vs", "vs_5_0", 0, 0, &vs, 0));
    OK(D3DReadFileToBlob(L"wpn_full.cso", &ps));
    ID3D11PixelShader *p;
    ID3D11VertexShader *v;
    OK(d->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), 0, &v));
    OK(d->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), 0, &p));
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(v, 0, 0);
    c->PSSetShader(p, 0, 0);
    D3D11_VIEWPORT vp = {0, 0, 32, 32, 0, 1};
    c->RSSetViewports(1, &vp);
    ID3D11Texture2D *out, *read, *base, *mat, *cube;
    D3D11_TEXTURE2D_DESC td = {
        32, 32, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    OK(d->CreateTexture2D(&td, 0, &out));
    ID3D11RenderTargetView *rt;
    OK(d->CreateRenderTargetView(out, 0, &rt));
    c->OMSetRenderTargets(1, &rt, 0);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    OK(d->CreateTexture2D(&td, 0, &read));
    td.Width = td.Height = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = 0;
    ID3D11ShaderResourceView *srv;
    float col[] = {0.2f, 0.2f, 0.2f, 1};
    D3D11_SUBRESOURCE_DATA init = {col, 16};
    OK(d->CreateTexture2D(&td, &init, &base));
    OK(d->CreateShaderResourceView(base, 0, &srv));
    c->PSSetShaderResources(0, 1, &srv);
    OK(d->CreateTexture2D(&td, 0, &mat));
    OK(d->CreateShaderResourceView(mat, 0, &srv));
    c->PSSetShaderResources(6, 1, &srv);
    td.Width = td.Height = 16;
    td.ArraySize = 6;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.MipLevels = 5;
    td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_GENERATE_MIPS;
    td.BindFlags |= D3D11_BIND_RENDER_TARGET;
    OK(d->CreateTexture2D(&td, 0, &cube));
    OK(d->CreateShaderResourceView(cube, 0, &srv));
    D3D11_SHADER_RESOURCE_VIEW_DESC sd;
    srv->GetDesc(&sd);
    assert(sd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE);
    uint32_t pix[256];
    for (auto &value : pix)
        value = 0xffd06018;
    for (int f = 0; f < 6; f++)
        c->UpdateSubresource(cube, 5 * f, 0, pix, 64, 0);
    c->GenerateMips(srv);
    c->PSSetShaderResources(10, 1, &srv);
    float w[61][4] = {}, psc[191][4] = {};
    psc[182][0] = psc[182][1] = 1;
    w[0][1] = w[0][2] = 1;
    w[3][0] = w[3][1] = 32;
    w[22][0] = 1;
    w[24][1] = 1;
    for (int i = 0; i < 8; i++)
        w[4 + i][3] = -1;
    for (int i = 0; i < 3; i++)
        w[56 + i][i] = 1;
    w[24][3] = 1;
    w[25][2] = -4;
    w[25][3] = 1;
    w[40][0] = 1;
    w[40][1] = 0.4f;
    w[40][2] = 0.05f;
    w[40][3] = 0.16f;
    D3D11_BUFFER_DESC bd = {sizeof w, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
    ID3D11Buffer *cb, *cbp;
    OK(d->CreateBuffer(&bd, 0, &cb));
    bd.ByteWidth = sizeof psc;
    OK(d->CreateBuffer(&bd, 0, &cbp));
    c->UpdateSubresource(cbp, 0, 0, psc, 0, 0);
    c->PSSetConstantBuffers(1, 1, &cbp);
    c->PSSetConstantBuffers(5, 1, &cb);
    float red[58] = {}, left[58] = {}, right[58] = {}, offAxis[58] = {};
    for (int i = 0; i < 58; i++) {
        w[23][3] = (i != 0);
        w[22][0] = (i != 1);
        w[23][0] = w[23][1] = (i == 3 || i == 4);
        w[23][2] = (i == 5);
        w[25][3] = (i == 5 || i == 6) ? 0 : 1;
        if (i == 7) {
            w[25][0] = 3.2f;
            w[25][2] = 3.4f;
        }
        if (i >= 15 && i <= 17) {
            w[25][0]=(i-16)*3.f;
            w[25][1]=0;
            w[25][2]=-3;
            w[25][3]=3.38f;
            w[40][3]=.16f;
        } else if (i >= 11) {
            w[24][3]=1;
            w[58][1]=1; w[58][2]=0;
            w[25][0]=0;
            w[25][1]=i==14 ? -4.f : (i==12 || i==18) ? 5.875f : 3.994f;
            w[25][2]=0;
            w[25][3]=i==11 ? 0.f : (i==12 || i==18) ? 3.38f : 4.73f;
            w[40][3]=.52f;
        } else if (i >= 8) {
            w[24][3] = (i-8)*6+3;
            for (int j=0; j<15; ++j) {
                w[25+j][0]=0;
                w[25+j][2]=-1;
                w[25+j][3]=0.08f;
                w[40+j][0]=1;
                w[40+j][3]=0.04f;
            }
        }
        if(i>=20) {
            // Fixed 1.8m world lamp. Pitch down in 15-degree steps.
            float pitch = (i<=24 ? i-20 : i>=28 && i<=32 ? i-28 : 2)*0.26179939f;
            if(i>=28) {
                if(i==33) w[22][0]=0;
            }
            w[58][1]=cosf(pitch); w[58][2]=-sinf(pitch);
            w[25][1]=1.8f*w[58][1]; w[25][2]=1.8f*w[58][2];
            w[25][3]=1.45f; w[40][3]=.16f;
            if(i>=28) w[25][3]+=i==34 ? 1.08f : 3.625f;
            if(i==25) w[25][3]=0;
            if(i==26) {w[58][1]=-w[58][1];w[58][2]=-w[58][2];}
            if(i==27) {
                w[24][3]=2;
                for(int j=0;j<4;j++){w[26][j]=w[25][j];w[41][j]=w[40][j];}
            }
        }
        if(i>=36) {
            // Warm dark finish, off-axis instead of the central grey texel.
            col[0]=.20f; col[1]=.16f; col[2]=i==40 ? .035f : .12f;
            c->UpdateSubresource(base,0,0,col,16,0);
            float power=i==36 ? 0.f : 2.463f*1.45f;
            w[25][3]=1.45f+power;
            w[25][0]=i==38 ? -.4f : i==39 ? .65f : 0;
            if(i>=42) {
                w[25][3]=i==42 ? 11.6f : i==43 ? 23.6f : 40.f;
                w[40][1]=.89f; w[40][2]=.72f;
            }
        }
        float m[4] = {i == 3 ? 0.7f : 0.04f, i==41 ? 0.f : 1.f, 0, 1};
        if(i==41) w[23][1]=1;
        if(i>=45){
            w[4][0]=.7333f; w[4][1]=.121f; w[4][2]=.5f; w[4][3]=i==46 ? 80.f : 1.f;
            w[12][1]=1.f; w[24][2]=1.f; w[25][3]=i==47 ? 0.f : 5.f;
        }
        if(i>=48){
            w[4][3]=-1; w[25][0]=.09f; w[25][1]=.12f; w[25][2]=1.16f;
            w[25][3]=i==48 ? 6.5f : i==49 ? 1.5f : 0.f;
            w[40][1]=.54f; w[40][2]=.16f; w[40][3]=.115f;
        }
        if(i>=51){
            w[24][3]=i==55 ? 15.f : 0.f;
            w[59][0]=i==53 ? -.35f : i==54 ? .35f : 0.f;
            w[59][1]=.93f; w[59][2]=.36f;
            w[59][3]=i==52 ? .5f : 2.35f;
            w[60][0]=1; w[60][1]=.92f; w[60][2]=.78f; w[60][3]=.009f;
            if(i==56){ w[59][3]=3.65f; w[60][1]=.74f; w[60][2]=.095f; }
            if(i==57){ w[59][3]=1.45f; w[60][0]=.72f; w[60][1]=.87f; w[60][2]=1; }
        }
        c->UpdateSubresource(mat, 0, 0, m, 16, 0);
        c->UpdateSubresource(cb, 0, 0, w, 0, 0);
        c->Draw(i==35 ? 3 : i >= 20 ? 12 : i >= 18 ? 9 : i == 7 ? 6 : 3, 0);
        c->CopyResource(read, out);
        D3D11_MAPPED_SUBRESOURCE map;
        OK(c->Map(read, 0, D3D11_MAP_READ, 0, &map));
        const auto *q = (float *)((char *)map.pData + 16 * map.RowPitch) + 64;
        printf("case %d: %.4f %.4f %.4f\n", i, q[0], q[1], q[2]);
        red[i] = q[0];
        if(i==56) assert(q[0]>q[1] && q[1]>2*q[2]);
        if(i==57) assert(q[2]>q[0]);
        offAxis[i]=q[12];
        if(i>=36) printf("offAxis %d %.4f\n",i,offAxis[i]);
        left[i]=q[-32]; right[i]=q[28];
        if(i>=20) printf("grazing %.4f %.4f %.4f\n",left[i],red[i],right[i]);
        if(i>=15 && i<=17) printf("side sweep %.4f %.4f %.4f\n",left[i],red[i],right[i]);
        for (int y = 0; y < 32; y++)
            for (int j = 0; j < 128; j++)
                assert(std::isfinite(((float *)((char *)map.pData + y * map.RowPitch))[j]));
        if (i == 5)
            assert(q[2] > q[0] + 0.02f);
        c->Unmap(read, 0);
    }
    if (!(fabs(red[0] - 0.2f) < 0.001f && red[0] == red[1] && red[2] > red[0] && red[3] > red[4] && red[6] == red[0] &&
          red[7] > red[0] + 0.1f))
        return 2;
    assert(red[10]>red[9] && red[9]>red[8] && red[8]>red[0]);
    assert(red[12]<red[11]+.04f && red[13]<red[11]+.04f);
    assert(left[15]>right[15]+.12f && right[17]>left[17]+.12f);
    assert(red[16]>red[15]+.12f && red[16]>red[17]+.12f);
    assert(red[18]>red[12]+.15f && red[19]>red[13]+.15f);
    fflush(stdout);
    for(int i=20;i<=24;i++) {
        assert(red[i]>red[25]+.08f && red[i]<red[25]+.18f);
        assert(left[i]<red[25]+.01f && right[i]<red[25]+.01f);
    }
    assert(red[26]<red[25]+.01f && fabsf(red[27]-red[22])<.005f);
    for(int i=28;i<=32;i++){
        assert(red[i]>red[i-8]+.04f);
        assert(left[i]<.23f && right[i]<.23f);
    }
    assert(red[33]==red[0]);
    // The reflection should leave the sampled texel as the emitter moves.
    assert(red[37]>red[36]+.08f && offAxis[37]>offAxis[36]+.05f);
    assert(left[37]<.23f && right[37]<.23f);
    assert(left[38]>right[38]+.025f && right[39]>left[39]+.05f);
    assert(offAxis[39]>offAxis[38]+.12f && offAxis[39]>red[39]+.05f);
    assert(offAxis[40]<.22f && offAxis[41]<.22f);
    assert(red[44]>red[43] && red[43]>red[42]);
    assert(red[45]>red[46]+.02f && red[45]>red[47]+.02f);
    assert(red[48]>red[49] && red[49]>red[50]);
    assert(red[51]>red[52] && red[52]>red[50]);
    assert(red[53]<red[51] && red[54]<red[51]);
    assert(red[55]>=red[51]-.001f);
    assert(red[56]>red[51] && offAxis[56]>offAxis[51]);
    for(int i=42;i<=44;i++) {
        assert(red[i]>.58f && red[i]>offAxis[i]+.25f);
        assert(left[i]<.24f && right[i]<.24f);
    }
    assert(red[34]>red[22]+.025f && red[34]<red[30] && red[35]<.25f);
    // Run the actual downsample shader with equal RGB at different projected depths.
    OK(D3DReadFileToBlob(L"env_vs.cso", &vs));
    OK(D3DReadFileToBlob(L"wpn_env.cso", &ps));
    OK(d->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &v));
    OK(d->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &p));
    c->VSSetShader(v,nullptr,0);
    c->PSSetShader(p,nullptr,0);
    float projection[4]={1,1,1,-0.1f};
    bd.ByteWidth=16;
    OK(d->CreateBuffer(&bd,nullptr,&cb));
    c->UpdateSubresource(cb,0,nullptr,projection,0,0);
    c->VSSetConstantBuffers(0,1,&cb);
    c->PSSetConstantBuffers(0,1,&cb);
    D3D11_TEXTURE2D_DESC zd={1,1,1,1,DXGI_FORMAT_R32_FLOAT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
    ID3D11Texture2D *depth;
    OK(d->CreateTexture2D(&zd,nullptr,&depth));
    OK(d->CreateShaderResourceView(depth,nullptr,&srv));
    c->PSSetShaderResources(1,1,&srv);
    const float ranges[]={2,6,12,40,0};
    for (float range : ranges) {
        float z=range>0 ? 1-0.1f/range : 1;
        c->UpdateSubresource(depth,0,nullptr,&z,4,0);
        c->Draw(3,0);
        c->CopyResource(read,out);
        D3D11_MAPPED_SUBRESOURCE m;
        OK(c->Map(read,0,D3D11_MAP_READ,0,&m));
        const float *sample=(float*)((char*)m.pData+16*m.RowPitch)+64;
        float decoded=16*(1-sample[3]);
        printf("Projected %.1f m, decoded %.2f m (16 = out of range)\n",range,decoded);
        assert(fabsf(sample[0]-0.2f)<0.001f);
        assert(fabsf(decoded-(range>0 && range<16 ? range : 16))<0.001f);
        c->Unmap(read,0);
    }
    // Render the solar pass against sky and foreground depth.
    OK(D3DReadFileToBlob(L"vs.cso",&vs));
    OK(D3DReadFileToBlob(L"pssun.cso",&ps));
    OK(d->CreateVertexShader(vs->GetBufferPointer(),vs->GetBufferSize(),nullptr,&v));
    OK(d->CreatePixelShader(ps->GetBufferPointer(),ps->GetBufferSize(),nullptr,&p));
    c->VSSetShader(v,nullptr,0); c->PSSetShader(p,nullptr,0);
    float sky[27][4]={}, zbuf[32*32];
    sky[0][2]=sky[0][3]=.32f; sky[2][0]=sky[2][1]=32;
    sky[6][0]=sky[7][1]=sky[8][2]=sky[26][2]=1;
    bd.ByteWidth=sizeof sky;
    OK(d->CreateBuffer(&bd,nullptr,&cb));
    c->PSSetConstantBuffers(1,1,&cb);
    zd.Width=zd.Height=32;
    OK(d->CreateTexture2D(&zd,nullptr,&depth));
    OK(d->CreateShaderResourceView(depth,nullptr,&srv));
    c->PSSetShaderResources(0,1,&srv);
    for(int mode=0;mode<4;mode++){
        sky[26][3]=mode==0?0.f:mode==1?1.f:2.f;
        for(float &z:zbuf) z=mode==3?.5f:1.f;
        c->UpdateSubresource(depth,0,nullptr,zbuf,128,0);
        c->UpdateSubresource(cb,0,nullptr,sky,0,0);
        c->Draw(3,0); c->CopyResource(read,out);
        D3D11_MAPPED_SUBRESOURCE m;
        OK(c->Map(read,0,D3D11_MAP_READ,0,&m));
        const float *q=(float*)((char*)m.pData+16*m.RowPitch)+64;
        if(mode==0 || mode==3) assert(q[0]==0 && q[3]==0);
        if(mode==1) assert(q[2]>q[0] && q[2]>.7f);
        if(mode==2) assert(q[0]>.95f && q[0]>q[2] && q[12]>.02f && q[12]<.25f);
        c->Unmap(read,0);
    }
    return 0;
}
