/* Included once in the present shader string and once for CPU preparation.
 * Lens effects over the finished world picture (the gun is left alone):
 *   fx.x lens flare   (sun ghosts + a rainbow ring, small ghosts for lamps)
 *   fx.z starburst    (8 rays for the sun that turn as it crosses the screen, a 4 ray cross for lamps, stronger when looked at)
 *   portals[0] = (dazzle, afterimage, spot x, spot y): looking at a strong light hazes then darkens the view
 *   fx.w lens dirt    (floating dust discs and dots seen through the lens that light up near strong light)
 * (fx.y, the old light bloom, and the heat haze were removed on request.) */
#ifdef LIGHT_FX_SHADER
"cbuffer G : register(b1) { float4 grade,grade2,fx,sourceFX[3],eyeFX,depthFX,projection,world[3],portals[24]; };\n"
"Texture2D<float> frontDepth : register(t1);\n"
"Texture2D<float> roomDepth : register(t3);\n"
"Texture2D meterTex : register(t2);\n"
"Texture2D<uint2> actors : register(t4);\n"
"Texture2D<uint2> lateActors : register(t6);\n"
"float aperture(float2 p,float scale){\n"
" float2 u=abs(p)*scale;\n"
" float r=max(u.y,dot(u,float2(.866,.5)));\n"
" return (1-smoothstep(.74,1,r))*(.48+.52*r);\n"
"}\n"
"float hash21(float2 p){ return frac(sin(dot(p,float2(127.1,311.7)))*43758.5453); }\n"
"float vnoise(float2 p){\n"
" float2 i=floor(p),f=frac(p); f=f*f*(3-2*f);\n"
" return lerp(lerp(hash21(i),hash21(i+float2(1,0)),f.x),lerp(hash21(i+float2(0,1)),hash21(i+float2(1,1)),f.x),f.y);\n"
"}\n"
"float3 dirtMask(float2 s,float dens){\n"                       /* a fixed picture of dust on the lens: soft round out-of-focus discs in many sizes, some with a faint bright rim. It never moves; the caller only reveals the part near a light */
" float2 p=s*float2(grade2.z,1);\n"
" float3 acc=0;\n"
" [unroll] for(int k=0;k<5;k++){\n"
"  float S=k==0?3.:(k==1?5.:(k==2?8.:(k==3?13.:20.)));\n"
"  float P=k==0?.16:(k==1?.24:(k==2?.3:(k==3?.34:.3)));\n"       /* how many cells hold a disc at the highest level */
"  float2 g=p*S+k*17.3; float2 id=floor(g),f=frac(g);\n"
"  float h1=hash21(id),h2=hash21(id+3.1),h3=hash21(id+7.7),h4=hash21(id+11.3);\n"
"  float2 ctr=.3+.4*float2(h1,h2);\n"
"  float rad=.1+.2*h3*h3;\n"                                    /* big and small ones in every layer */
"  float d=length(f-ctr)/rad;\n"
"  float body=(1-smoothstep(.1,1,d))*.34;\n"
"  float rim=(h4<.45?.2:.07)*exp2(-pow((d-.7)*2.6,2))*(1-smoothstep(.6,1,d));\n"
"  float on=step(1-P*dens,frac(h4*91.7+h1));\n"
"  float amp=k==0?.6:(k==1?.75:(k==2?.9:1));\n"
"  float3 hue=lerp(float3(.8,.9,1),float3(1,.88,.7),frac(h1*7.3));\n"
"  acc+=on*amp*(body+rim)*lerp(float3(1,1,1),hue,.25);\n"
" }\n"
" return acc;\n"
"}\n"
"float3 dazzleFX(float3 c,float2 q){\n"                         /* looking at a strong light: a bright haze that lowers contrast, then vision darkens and a dark spot stays where the light was */
" float dz=saturate(portals[0].x),af=saturate(portals[0].y);\n"
" if(dz+af<.002) return c;\n"
" float2 d=q-portals[0].zw; float r=dot(d,d);\n"
" float lum=dot(c,float3(.3,.59,.11));\n"
" float after=saturate((af-dz*.8)*1.5);\n"
" c=lerp(c,float3(lum,lum,lum),dz*.12+after*.9);\n"
" c=pow(max(c,0),1+.9*dz)*(1-.32*dz);\n"
" c*=1-.15*after;\n"
" c*=1-.75*after*exp2(-r*22);\n"
" return c;\n"
"}\n"
"float3 optics(float3 c,float2 uv){\n"
" if(grade2.y<=0) return c;\n"
" float2 screen=uv/uvmax.xy;\n"
" float2 q=(screen-.5)*float2(grade2.z,1);\n"
" uint w,h; roomDepth.GetDimensions(w,h); float2 grid=float2(w,h);\n"
" int3 pixel=int3(uv*grid,0);\n"
" float front=frontDepth.Load(pixel); bool late=front<.99999;\n"
" if(late && (lateActors.Load(pixel).y&64u)==0u) return c;\n"
" float z=late?front:roomDepth.Load(pixel);\n"
" if(late) return dazzleFX(c*grade2.y,q);\n"
" c=dazzleFX(c*grade2.y,q);\n"
" float dirtLight=0; float3 dirtTint=0;\n"
" [loop] for(int i=0;i<(int)grade2.w;i++){\n"
"  float4 a=sourceFX[i]; float2 d=q-a.xy; float r=dot(d,d);\n"
"  bool fire=a.w==2; bool sun=a.w==0;\n"
"  int3 origin=int3((.5+a.xy/float2(grade2.z,1))*grid,0);\n"
"  if(frontDepth.Load(origin)<.99999) continue;\n"
"  float oz=roomDepth.Load(origin);\n"
"  float minZ=depthFX[i];\n"
"  if(sun ? oz<.99995 : min(oz,z)<minZ) continue;\n"
"  float3 tint=fire?float3(1,.39,.07):(sun?float3(1,.87,.61):float3(1,.95,.87));\n"
"  float wgt=a.z*(sun?.65:(fire?.6:.8))*exp2(-r*16); dirtLight+=wgt; dirtTint+=tint*wgt;\n"
"  if(r<.16 && (!sun || z>=.99995)){\n"
"   float rr=sun?r:(fire?dot(d*d,float2(.64,.4)):r*3.7);\n"
"   float glow=0;\n"
"   if(!fire){\n"
"    float ang=sun?a.x*1.6:.35+a.x*1.2; float cs=cos(ang),sn=sin(ang);\n"   /* the rays turn as the source crosses the screen */
"    float2 u=float2(cs*d.x+sn*d.y,cs*d.y-sn*d.x);\n"
"    float2 b=abs(u);\n"
"    float look=1+1.1*saturate(1-dot(a.xy,a.xy)*9);\n"              /* stronger the more directly you look at it */
"    if(sun){\n"
"     float diagonal=.7071*abs(b.x-b.y);\n"
"     float fall=exp2(-rr*125);\n"
"     float rays=exp2(-b.y*440)+.53*exp2(-b.x*510)+.41*exp2(-diagonal*560);\n"
"     float fine=min(abs(.924*b.x-.383*b.y),abs(.924*b.y-.383*b.x));\n"
"     rays+=.21*exp2(-fine*780);\n"
"     glow+=fx.z*.73*fall*rays*look;\n"
"    }else{\n"
"     float fall=exp2(-rr*150);\n"
"     float rays=exp2(-b.y*640)+.8*exp2(-b.x*700);\n"               /* a lamp: a small 4 ray cross */
"     glow+=fx.z*.5*fall*rays*look;\n"
"    }\n"
"    glow+=fx.x*(.28*exp2(-b.y*177-rr*46)+.18*exp2(-rr*520));\n"
"   }\n"
"   c+=tint*(glow*a.z);\n"
"  }\n"
"  if(!fire && fx.x>0){\n"
"   float off=saturate(dot(a.xy,a.xy)*11);\n"
"   if(sun){\n"
"    float3 ghosts=float3(1,.57,.25)*aperture(q-.51*a.xy,40);\n"
"    ghosts+=float3(.25,.76,.63)*aperture(q-.24*a.xy,76);\n"
"    ghosts+=float3(.24,.51,.95)*aperture(q+.39*a.xy,20);\n"
"    ghosts+=float3(.64,.29,.17)*aperture(q+.86*a.xy,11);\n"
"    ghosts+=float3(.31,.58,.32)*aperture(q+1.18*a.xy,33);\n"
"    c+=a.z*fx.x*off*.19*ghosts;\n"
"    float rl=sqrt(r);\n"                                           /* a pale rainbow ring round the sun */
"    float ring=exp2(-pow((rl-.21)*24,2))*saturate(1-r*4);\n"
"    c+=a.z*fx.x*.09*ring*(.5+.5*cos(6.2832*(rl*3.2+float3(0,.33,.67))));\n"
"   }else{\n"
"    float3 g2=float3(.3,.55,1)*aperture(q-.33*a.xy,70)+float3(1,.6,.3)*aperture(q+.55*a.xy,48);\n"   /* small reflections from a lamp */
"    c+=a.z*fx.x*off*.075*g2;\n"
"   }\n"
"  }\n"
" }\n"
" if(fx.w>0){\n"                                                    /* lens dirt shows up where there is strong light on the lens */
"  float dl=saturate(dirtLight*.8);\n"                            /* only while a light is on screen, and only round it */
"  float3 dcol=lerp(float3(1,.95,.88),dirtTint/max(dirtLight,.001),saturate(dirtLight*3));\n"
"  if(dl>.02) c+=dirtMask(screen,fx.w)*dl*.6*dcol;\n"
" }\n"
" float n=frac(sin(dot(uv*4096,float2(12.9898,78.233)))*43758.5453)-.5;\n"
" return c+n*(1./255.);\n"                                           /* a little dither: the glows are smooth gradients and 8 bit would band */
"}\n"
"float4 psoptics(float4 pos:SV_Position,float2 uv:TEXCOORD0):SV_Target{\n"
" float4 base;\n"
" float aft=saturate((saturate(portals[0].y)-saturate(portals[0].x)*.8)*1.5);\n"
" if(aft>.01){\n"                                                  /* after a dazzle the view swims and blurs for a moment */
"  uint tw,th; t.GetDimensions(tw,th); float2 hi=float2(tw,th)-1; float tm=portals[1].y;\n"
"  float2 pc=pos.xy; float rb=aft*3;\n"
"  base=(t.Load(int3(clamp(pc,0,hi),0))+t.Load(int3(clamp(pc+float2(rb,0),0,hi),0))+t.Load(int3(clamp(pc-float2(rb,0),0,hi),0))\n"
"       +t.Load(int3(clamp(pc+float2(0,rb),0,hi),0))+t.Load(int3(clamp(pc-float2(0,rb),0,hi),0)))*.2;\n"
" }else base=t.Load(int3(pos.xy,0));\n"
" return float4(optics(base.rgb,uv),base.a); }\n"
#else
extern int game_clock_paused(void);
static DWORD fx_flame_tick;
static void light_effects(float *g)
{
    float h=s_plx_tan_h,v=s_plx_tan_v;
    if(game_clock_paused()) return;
    if(s_wr_level_event || !(h>.01f && v>.01f)) return;     /* independent of Weapon Lighting */
    static double sunT; static float sunVis;
    {   extern int game_sun_visibility(int);
        double now=GetTickCount64()*.001; float dt=(float)(now-sunT); sunT=now;
        int open=game_sun_visibility(s_wr_mission);
        if(dt>.25f || dt<0) sunVis=(float)open; else sunVis=wr_sun_fade(sunVis,(float)open,dt);
    }
    g[8]=g_light_fx[0]*.007f; g[9]=0; g[10]=g_light_fx[2]*.007f; g[11]=g_light_fx[3]*.004f;   /* 100% = the normal look, up to 200% */
    float best=0,bx=0,by=0;
    g[6]=h/v;
    int count=0;
    for(int i=-1;i<(s_wr_mapped?s_wr_scene.count:0);i++){
        float dir[3],rgb[3],view[3],strength;
        int kind=0;
        if(i<0){
            if(g_gpu_sky<=0 || (s_sky_offm&48) || sunVis<.002f ||
               wr_sun_profile(s_wr_mission,dir,rgb)<=0) continue;
            strength=sunVis*(rgb[2]<.2f?2.35f:1.55f);
        }else{
            const WrPoint *p=&s_wr_scene.points[i];
            if(s_lamp_vis[i]<.002f || p->reach<=0) continue;
            for(int j=0;j<3;j++) dir[j]=p->pos[j]-s_cs_eye[j];
            if(p->fire) dir[2]+=.32f;
            kind=p->fire?2:1;
            strength=s_lamp_vis[i]*fminf(1,p->gain)*
                (1-sqrtf(wr_travel2(p->pos,s_cs_eye))/p->reach);
            if(p->fire) strength*=1.34f+.14f*sinf((float)s_wpn_now_s*13+i)+.08f*sinf((float)s_wpn_now_s*29);
            else strength*=.86f;
        }
        wr_to_view(s_cs_R,dir,view);
        if(!(view[2]>.05f)) continue;
        float x=.5f*view[0]/(view[2]*h),y=-.5f*view[1]/(view[2]*v);
        float edge=.5f-fmaxf(fabsf(x),fabsf(y));
        strength*=fminf(1,edge*16)/(1+(kind==2?1.f:2.5f)*(x*x+y*y));
        if(!(strength>.001f)) continue;
        if(g_light_fx[4]>0 || g_light_fx[3]>0){
            float raw=strength*(kind==0?.75f:kind==1?.65f:.4f)*exp2f(-(x*x+y*y)*800);   /* only when the light is at or a few centimetres from the crosshair */
            if(raw>best){ best=fminf(raw,1); bx=x*g[6]; by=y; }
        }
        if(!(g[8]+g[10]+g[11]>0)) continue;
        int k=count;
        if(count<3) count++;
        else{
            k=0;
            for(int j=1;j<3;j++) if(g[14+j*4]<g[14+k*4]) k=j;
            if(g[14+k*4]>=strength) continue;
        }
        float *a=g+12+4*k;
        a[0]=x*g[6]; a[1]=y; a[2]=strength; a[3]=(float)kind;
        g[28+k]=s_ao_A+s_ao_B/fmaxf(.05f,view[2]-(kind==2?1.1f:.45f));
    }
    {   static double lastT; static float dz,af,afx,afy;
        double nowz=GetTickCount64()*.001; float dt=(float)(nowz-lastT); lastT=nowz;
        if(dt<0 || dt>.1f) dt=.1f;
        static float stare,afd;
        if(best>.2f) stare+=dt; else stare=fmaxf(0,stare-dt*2);         /* how long you have been looking at a light */
        float tgt=fminf(1,best*1.6f)*(.25f+.75f*fminf(1,stare/8.f));   /* it darkens at once and gets stronger the longer you look */
        if(best>afd) afd=best; else afd=fmaxf(0,afd-dt*.25f);
        if(tgt>dz) dz+=(tgt-dz)*fminf(1,dt*2.2f); else dz=fmaxf(0,dz-dt*.3f);       /* and it clears slowly */
        if(dz>af) af=dz; else af=fmaxf(0,af-dt*.25f);
        if(best>.15f && dz>=af*.9f){ float k2=fminf(1,dt*6); afx+=(bx-afx)*k2; afy+=(by-afy)*k2; }
        float u=g_light_fx[4]*.01f;
        g[48]=g_light_fx[4]>0?dz*u:0; g[49]=g_light_fx[4]>0?af*u:0; g[50]=afx; g[51]=afy; g[52]=0; g[53]=(float)fmod(nowz,600.0);   /* the dirt stays visible for a while after you look away */
    }
    g[5]=1;
    g[7]=(float)count;
    g[26]=s_ao_A; g[27]=s_ao_B;
}

/* Compose once after the two depth planes are complete, before UI draws. */
static void fx_before_hud(void)
{
    static uint32_t done;
    GpuSurf *scene=fx_scene;
    if(!fx_enabled() || done==s_frame || s_wr_depth_frame!=s_frame ||
       !scene || !scene->used || !scene->rtv || SC_W(scene->d.width)!=s_pd_w ||
       SC_H(scene->d.height)!=s_pd_h || !s_pd_srv || !s_pd2_srv ||
       !blit_init() || !fx_scene_ps || !s_grade_cb) return;
    done=s_frame;
    float data[FX_CB_FLOATS]={0},uv[4]={1,1,0,0};
    light_effects(data);
    /* the dirt also lights up from a bright picture, so it needs the pass with no light source in view */
    if(data[5]<=0 || (data[5]==1 && !data[7] && !data[11] && !(data[48]>0) && !(data[49]>0))) return;
    ID3D11ShaderResourceView *views[7]={scratch_copy(scene),s_pd2_srv,
        s_env_have?s_env_srv:NULL,s_pd_srv,fx_stencil,NULL,fx_late_stencil};
    if(!views[0]) return;
    ID3D11ShaderResourceView *empty[7]={0};
    D3D11_VIEWPORT vp={0,0,(float)s_pd_w,(float)s_pd_h,0,1};
    ID3D11DeviceContext_UpdateSubresource(s_ctx,(ID3D11Resource*)s_grade_cb,0,NULL,data,0,0);
    ID3D11DeviceContext_UpdateSubresource(s_ctx,(ID3D11Resource*)s_blit_cb,0,NULL,uv,0,0);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx,1,&scene->rtv,NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx,NULL,0);
    ID3D11DeviceContext_OMSetBlendState(s_ctx,NULL,NULL,0xffffffffu);
    ID3D11DeviceContext_RSSetViewports(s_ctx,1,&vp);
    ID3D11DeviceContext_RSSetState(s_ctx,NULL);
    ID3D11DeviceContext_IASetInputLayout(s_ctx,NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx,D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx,s_blit_vs,NULL,0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx,0,1,&s_blit_cb);
    ID3D11DeviceContext_PSSetShader(s_ctx,fx_scene_ps,NULL,0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx,0,1,&s_blit_cb);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx,1,1,&s_grade_cb);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,7,views);
    ID3D11DeviceContext_PSSetSamplers(s_ctx,0,1,&s_blit_smp);
    ID3D11DeviceContext_Draw(s_ctx,3,0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,7,empty);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx,0,NULL,NULL);
    bind_forget();
}
#endif
