/* World-space snow, wrapped around the camera. No game RNG or per-flake casts. */
volatile int snow_effort;
volatile float tree_wind_gain = 1.f, tree_wind_bias;
volatile LONG winter_reload;
static volatile LONG winter_generation;
volatile float winter_gun,winter_hand,winter_shiver;
volatile float winter_gun_rate,winter_hand_rate;
extern float winter_map_heat(const float eye[3]);
extern void xa2_breath_pause(int);
extern void winter_breathe(int,float,int);
extern int winter_has_shiver(void);
volatile float winter_water;
extern volatile float snow_heat;
extern void winter_mix(float,float,float,float);
typedef struct { float p[3], seed, size; } SnowPoint;
static float snow_rand(void) {
    static unsigned state = 78913;
    state = 1664525u * state + 1013904223u;
    return (state >> 8) / 16777216.f;
}
static float snow_wrap(float x, float half) {
    return x - floorf((x + half)/(2*half)) * (2*half);
}
typedef struct {float x,y,z,born;int kind;} WinterBurst;
static WinterBurst powder[24];
static SRWLOCK powder_lock=SRWLOCK_INIT;
typedef struct {float x,y,z,dx,dy,side,born;} WinterStep;
static WinterStep winterSteps[128];
static unsigned stepCursor;
static void winter_step(float x,float y,float z,float dx,float dy){
    AcquireSRWLockExclusive(&powder_lock);
    float side=(stepCursor&1)?1.f:-1.f;
    winterSteps[stepCursor++%128]=(WinterStep){x+.11f*side*dy,y-.11f*side*dx,z,dx,dy,side,s_gt};
    ReleaseSRWLockExclusive(&powder_lock);
}
void winter_reset_marks(void){
    InterlockedIncrement(&winter_generation);
    AcquireSRWLockExclusive(&powder_lock);
    stepCursor=0;memset(winterSteps,0,sizeof winterSteps);memset(powder,0,sizeof powder);
    ReleaseSRWLockExclusive(&powder_lock);
}
void winter_burst(float x,float y,float z,int kind){
    static unsigned cursor;
    if(!(fabsf(x)+fabsf(y)+fabsf(z)<100000)) return;
    AcquireSRWLockExclusive(&powder_lock);
    powder[cursor++%24]=(WinterBurst){x,y,z,s_gt,kind};
    ReleaseSRWLockExclusive(&powder_lock);
}
static float winter_intensity=3.f/7.f;
int winter_print_collect(SmokeDraw *out,int max){
    float rot[9],t[3],eye[3],th,tv,now=s_gt,k=winter_intensity;
    int n=0;
    if(!snow_map || !snow_level || sm_paused(rl_ms()) ||
       !blood_puff_cam_get(rot,t,eye,&th,&tv) || !(tv>0 && th>0)) return 0;
    WinterStep prints[128];
    AcquireSRWLockShared(&powder_lock);
    memcpy(prints,winterSteps,sizeof prints);
    ReleaseSRWLockShared(&powder_lock);
    /* Project the two sole axes onto the original floor. The shader uses
       their inverse to sample the tread at the correct foreshortening. */
    for(int i=0;i<128 && n<max;i++){
        WinterStep p=prints[i];
        float age=now-p.born,life=60-30*k;
        if(!p.born || age<0 || age>=life)continue;
        float c[3],f[3],r[3];
        for(int m=0;m<3;m++){
            c[m]=t[m]+p.x*rot[m]+p.y*rot[m+3]+p.z*rot[m+6];
            f[m]=p.dx*rot[m]+p.dy*rot[m+3];
            r[m]=p.dy*rot[m]-p.dx*rot[m+3];
        }
        float z=c[2];
        if(z<.32f || z>19)continue;
        float u=c[0]/z,v=c[1]/z,sx=.5f+.5f*u/th,sy=.5f-.5f*v/tv;
        if(sx<-.3f || sx>1.3f || sy<-.3f || sy>1.3f)continue;
        float unit=.5f/(tv*z);
        float ax=.16f*unit*(f[0]-u*f[2]),ay=-.16f*unit*(f[1]-v*f[2]);
        float bx=.096f*unit*(r[0]-u*r[2]),by=-.096f*unit*(r[1]-v*r[2]);
        float det=ax*by-ay*bx;
        if(fabsf(det)<1.e-8f)continue;
        float radius=1.18f*fmaxf(fabsf(ax)+fabsf(bx),fabsf(ay)+fabsf(by));
        float inv=radius/det;
        float opacity=fminf(1,3*(1-age/life))*fminf(1,(19-z)*.25f);
        out[n++]=(SmokeDraw){sx,sy,radius,p.side,by*inv,opacity,7,-bx*inv,-ay*inv,ax*inv,.32f,z-.035f};
    }
    return n;
}

/* sin and cos of four angles at once (Cephes' polynomials after a three-part reduction; within 2e-7 of sinf / cosf up to a few thousand turns):
 * two library calls and one more for every flake were half of the snow's time */
static void snow_sincos4(__m128 x, float s[4], float c[4])
{
    const __m128i one = _mm_set1_epi32(1), two = _mm_set1_epi32(2);
    __m128i q = _mm_cvtps_epi32(_mm_mul_ps(x, _mm_set1_ps(0.63661977236758134308f)));
    __m128 f = _mm_cvtepi32_ps(q), z, ps, pc, sw, ss, sc;
    x = _mm_sub_ps(x, _mm_mul_ps(f, _mm_set1_ps(1.5703125f)));
    x = _mm_sub_ps(x, _mm_mul_ps(f, _mm_set1_ps(4.837512969970703125e-4f)));
    x = _mm_sub_ps(x, _mm_mul_ps(f, _mm_set1_ps(7.549789948768648e-8f)));
    z = _mm_mul_ps(x, x);
    ps = _mm_add_ps(_mm_mul_ps(_mm_set1_ps(-1.9515295891e-4f), z), _mm_set1_ps(8.3321608736e-3f));
    ps = _mm_add_ps(_mm_mul_ps(ps, z), _mm_set1_ps(-1.6666654611e-1f));
    ps = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(ps, z), x), x);
    pc = _mm_add_ps(_mm_mul_ps(_mm_set1_ps(2.443315711809948e-5f), z), _mm_set1_ps(-1.388731625493765e-3f));
    pc = _mm_add_ps(_mm_mul_ps(pc, z), _mm_set1_ps(4.166664568298827e-2f));
    pc = _mm_add_ps(_mm_sub_ps(_mm_mul_ps(_mm_mul_ps(pc, z), z), _mm_mul_ps(z, _mm_set1_ps(0.5f))), _mm_set1_ps(1.0f));
    sw = _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(q, one), one));                     /* an odd quarter: sin and cos change places */
    ss = _mm_castsi128_ps(_mm_slli_epi32(_mm_and_si128(q, two), 30));
    sc = _mm_castsi128_ps(_mm_slli_epi32(_mm_and_si128(_mm_add_epi32(q, one), two), 30));
    _mm_storeu_ps(s, _mm_xor_ps(_mm_or_ps(_mm_and_ps(sw, pc), _mm_andnot_ps(sw, ps)), ss));
    _mm_storeu_ps(c, _mm_xor_ps(_mm_or_ps(_mm_and_ps(sw, ps), _mm_andnot_ps(sw, pc)), sc));
}

int snow_collect(SmokeDraw *out, int max, float height) {
    static SnowPoint points[8400];
    static int ready;
    static float last, exposure, cold, breath, effort, warmth;
    static float shotGap,burstTime,barrelHeat;
    static float outside,nearFire,stormWait=55,stormAge=20,shedAge=2,shed;
    static float tremorLeft,tremorWait;
    static LONG lastReload;
    static unsigned prevShots,burstCount;
    static const int counts[] = {0,450,1100,2200,3400,4800,6500,8400};
    float rot[9], t[3], eye[3], th,tv,now=s_gt,dt=now-last;
    int lv=snow_level, n=0;
    last=now;
    static LONG generation;
    if (!snow_map || !lv || generation!=winter_generation) {
        generation=winter_generation; stormWait=55;stormAge=20;shedAge=2;
        ready=0;
        winter_gun_rate=winter_hand_rate=winter_gun=winter_hand=winter_shiver=snow_hush=cold=exposure=0;
        shotGap=burstTime=barrelHeat=warmth=0; burstCount=0; prevShots=s_player_shots;
        outside=nearFire=shed=0; lastReload=winter_reload;
        winter_water=tremorLeft=tremorWait=0;
        xa2_breath_pause(0);
        winter_breathe(-1,0,0);
        winter_mix(0,0,0,0); return 0;
    }
    if (sm_paused(rl_ms()) || !blood_puff_cam_get(rot,t,eye,&th,&tv) || !(tv>0 && th>0)) {
        xa2_breath_pause(1);
        winter_mix(0,0,0,0); return 0;
    }
    xa2_breath_pause(0);
    if (dt<0 || dt>0.25f) dt=0;
    static float dynamic=3,target=3,remain;
    int automatic=lv==8;
    if(automatic){
        remain-=dt;
        if(remain<=0){target=1+6*snow_rand();remain=18+32*snow_rand();}
        dynamic+=(target-dynamic)*(1-expf(-dt*.15f));
        lv=(int)(dynamic+.5f);
    }
    float k=(automatic?dynamic:lv)/7.f, gust=0.55f+0.28f*sinf(now*0.73f)+0.17f*sinf(now*1.83f);
    winter_intensity=k;
    float angle=now*.034f+.54f*sinf(now*.117f),wx=cosf(angle),wy=sinf(angle);
    float facing=fmaxf(0,-wx*rot[2]-wy*rot[5]);
    float crosswind=wx*rot[0]+wy*rot[3];
    float whiteout=0;
    if(automatic || lv>=6){
        stormWait-=dt;
        if(stormWait<=0){stormAge=0;stormWait=72+snow_rand()*75;}
        stormAge+=dt;
        whiteout=fmaxf(0,fminf(1,fminf(stormAge/2,(8-stormAge)/3)));
        k+=(1-k)*whiteout; gust+=(1-gust)*whiteout;
    }
    float wind=0.2f+k*k*(2+7*gust)+4*whiteout, swirl=k*k*(0.4f+gust);
    /* Share the storm envelope and world wind, independent of camera rotation. */
    tree_wind_gain = (.52f + .86f*k + .055f*wind + 1.2f*k*k*k) * (1.f + 1.1f*k*k);   /* level 7 about twice as strong */
    /* light snow: the trees only sway; from level 3 to 6 they also lean the way the snow blows across the view (+ = screen right) */
    float lean = fminf(1.f, fmaxf(0.f, (k*7.f - 3.f) / 3.f));
    tree_wind_bias = 3.2f * lean * k * (.75f + .25f*gust) * crosswind;
    exposure += ((snow_cover?0.f:1.f)-exposure)*(1-expf(-dt*3));
    winter_mix(dt,exposure,k,gust);
    snow_hush=automatic?0:(lv==7?.98f:lv==6?.81f:0);
    if(max<32) return 0;
    float heat=fmaxf(snow_heat,winter_map_heat(eye));
    nearFire=heat>.12f?nearFire+dt:0;
    warmth+=((nearFire>=3.5f?heat:0)-warmth)*(1-expf(-dt*.85f));
    float chill=exposure*(1-warmth);
    outside=fminf(50,fmaxf(0,outside+dt*(snow_cover?-3:1-4*warmth)));
    float targetCold=chill*chill*fminf(1,fmaxf(0,(outside-18)/18));
    cold += (targetCold-cold)*(1-expf(-dt*(.044f+.18f*(1-exposure)+.21f*warmth)));
    unsigned shots=s_player_shots;
    shotGap+=dt;
    if(shotGap>.34f){burstCount=0;burstTime=0;}
    if(shots!=prevShots){
        if(burstCount) burstTime+=shotGap;
        burstCount+=(shots-prevShots>16?1:shots-prevShots);
        shotGap=0;
    }
    prevShots=shots;
    int firing=burstCount>=4 && burstTime>=.45f;
    barrelHeat+=(firing?1-barrelHeat:-barrelHeat)*(1-expf(-dt*(firing?1.9f:.8f)));
    float deposit=(.038f+.095f*k)*chill*chill;
    float thaw=(1-exposure)*.035f+warmth*.108f;
    float gunRate=deposit*(1-barrelHeat)-thaw-.46f*barrelHeat;
    float handRate=.84f*deposit-thaw;
    float oldCover=winter_gun;
    winter_gun=fminf(1,fmaxf(0,winter_gun+dt*gunRate));
    /* Only thermal loss feeds water. Snow shed by reloading stays solid. */
    winter_water=fminf(1,winter_water*expf(-dt*(.135f+.18f*barrelHeat))+
                      2.8f*fmaxf(0,oldCover-winter_gun));
    winter_hand=fminf(1,fmaxf(0,winter_hand+dt*handRate));
    winter_gun_rate=fmaxf(0,gunRate);
    winter_hand_rate=fmaxf(0,handRate);
    if(chill<.4f || outside<22){tremorLeft=tremorWait=0;}
    else if(tremorLeft>0){
        tremorLeft=fmaxf(0,tremorLeft-dt);
        if(!tremorLeft)tremorWait=3+snow_rand()*14;
    }else if((tremorWait-=dt)<=0)tremorLeft=8.f;
    winter_shiver=(.45f+.55f*k)*chill*fminf(1,fminf(tremorLeft,8.f-tremorLeft)*5);
    if(lastReload!=winter_reload){
        lastReload=winter_reload;
        shed=fmaxf(winter_gun,winter_hand);
        shedAge=0;
    }
    if(shedAge<.34f){
        float fraction=fminf(dt,.34f-shedAge)/.34f;
        winter_gun*=powf(.74f,fraction);
        winter_hand*=powf(.87f,fraction);
    }
    shedAge+=dt;
    static int mode;
    static float exhaustion;
    int state=snow_effort;
    if(state==2) exhaustion=2.25f;
    else if(state==1) exhaustion=0;
    else if(exhaustion>0){ exhaustion-=dt; state=2; }
    static int skipShiver;
    if(tremorLeft<=0 || tremorLeft==8.f)skipShiver=0;
    if(state==1)skipShiver=1;
    if(state==0 && !skipShiver && tremorLeft>0 && winter_has_shiver())state=3;
    if(state!=mode) { mode=state; breath=0; }
    effort += ((state==2?1.f:state?.58f:0)-effort)*(1-expf(-dt*4));
    float period=mode==3?2.f:mode==2?2.65f:mode?.59f:3.45f;
    breath+=dt;
    int cycle=breath>=period;
    if(cycle)breath-=period;
    winter_breathe(mode,.48f*(.7f+.3f*chill),cycle);
    /* kind 3 = depth haze and edge frost, 4 = breath */
    /* Distant haze belongs to the outdoor scene, frost belongs to the viewer. */
    float fog=k*k*(.38f+.32f*gust+.29f*facing);
    float mist=chill*(.06f+.13f*k+.04f*effort)*sinf(3.14159f*fminf(1,breath/period));
    out[n++]=(SmokeDraw){.5f,.5f,1,now,cold*k,fog+(1-fog)*whiteout,3,mist,whiteout,0,rot[7]*tv,rot[8]};
    float duration=mode==3?1.45f:mode==2?2.2f:mode?.45f:1.4f;
    for(int j=0;j<12;j++){
        float u=(breath-duration*j/12.f)/(mode==1?.53f:1.05f);
        if(u<=0 || u>=1 || chill<.01f) continue;
        float phase=j*2.4f+now*.8f;
        float x=.487f+u*(.06f*sinf(phase)+.016f*wind*crosswind);
        float y=1.025f-u*(.3f+.055f*cosf(phase)+.08f*effort);
        float alpha=chill*(.022f+.081f*k)*(.72f+effort*1.55f)*sinf(u*3.14159f);
        out[n++]=(SmokeDraw){x,y,.028f+u*(.14f+.07f*effort),u,phase,alpha,4};
    }
    /* Near flakes land against the late first-person depth silhouette. */
    for(int j=0;j<12+38*k && n<max;j++){
        float u=now*(.64f+.045f*(j%8))+j*.618034f;
        u-=floorf(u);
        float x=.51f+.19f*sinf(j*31.42f+j*1.33f)+.018f*sinf(now*2+j);
        out[n++]=(SmokeDraw){x,u,.0014f+.00045f*(j%5),u,j*.73f,
            chill*.77f*fminf(1,u*6),5};
    }
    if(shedAge<1 && shed>.045f) for(int j=0;j<10+46*shed && n<max;j++){
        float u=shedAge-.027f*(j%9);
        if(u<0)continue;
        float side=(j&1)?1.f:-1.f;
        float x=.52f+side*(.022f+.014f*(j%6)+u*(.18f+.07f*sinf(j)));
        float y=.68f+.027f*(j%8)-u*(.18f+.16f*cosf(j))+1.46f*u*u;
        if(y<1.02f) out[n++]=(SmokeDraw){x,y,.002f+.00082f*(j%7),u*9,j*.81f,.88f,6,0,.52f+side*(.022f+.014f*(j%6))};
    }
    WinterBurst events[24];
    AcquireSRWLockShared(&powder_lock);
    memcpy(events,powder,sizeof events);
    ReleaseSRWLockShared(&powder_lock);
    for(int i=0;i<24;i++){
        WinterBurst e=events[i];
        float age=now-e.born;
        int blast=e.kind==3;
        float life=blast?1.75f:.64f;
        if(!e.born || age<0 || age>life) continue;
        if(e.kind==3 && winter_blocked(e.x,e.y)) continue;
        float speed=e.kind==3?4.5f:e.kind==1?1.8f:e.kind==2?1.15f:.8f;
        for(int j=0;j<(blast?164:7) && n<max;j++){
            float phi=2.4f*j+i;
            float x=e.x+age*(speed*cosf(phi)+wind*.15f*wx);
            float y=e.y+age*(speed*sinf(phi)+wind*.15f*wy);
            float z=e.z+.06f+age*(speed*(1+.15f*(j%7))-3.8f*age);
            int dust=blast && j<44;
            if(blast){
                float scatter=.25f+.75f*((j*47)%163)/162.f;
                float reach=scatter*(dust?4.5f*(1-expf(-age*3)):age*6.5f);
                x=e.x+reach*cosf(phi)+age*wind*.18f*wx;
                y=e.y+reach*sinf(phi)+age*wind*.18f*wy;
                z=e.z+.08f+(dust?age*(.5f+1.5f*scatter):age*(3+(j%13)*.47f-4.9f*age));
            }
            if(z<e.z) continue;
            float c[3];
            for(int m=0;m<3;m++) c[m]=t[m]+x*rot[m]+y*rot[m+3]+z*rot[m+6];
            if(c[2]<.35f) continue;
            float sx=.5f+.5f*c[0]/(c[2]*th),sy=.5f-.5f*c[1]/(c[2]*tv);
            if(sx<-.2f||sx>1.2f||sy<-.2f||sy>1.2f) continue;
            float radius=blast?(dust?.16f+.56f*age:.012f+.004f*(j%8)):.04f+.22f*age;
            float opacity=blast?(dust?.53f:.94f):.13f+.22f*k;
            out[n++]=(SmokeDraw){sx,sy,fminf(.31f,radius/(c[2]*tv)),age,phi,
                opacity*(1-age/life),blast&&!dust?1:4,0,0,0,.12f,c[2]};
        }
    }
    for (int i=0;i<counts[lv]+(8400-counts[lv])*whiteout;i++) {
        SnowPoint *f=points+i;
        if (i>=ready) {
            for(int j=0;j<3;j++) f->p[j]=eye[j]+(snow_rand()-.5f)*(j==2?12:28);
            f->seed=snow_rand()*6.28f; f->size=snow_rand(); ready=i+1;
        }
        float q=f->seed+now*(1+f->size), a, b;
        float sn[4], cs[4];
        snow_sincos4(_mm_set_ps(0,0,q*2.37f+f->seed,q),sn,cs);
        a=sn[0]; b=cs[0];
        float flutter=(.08f+.19f*(1-f->size))*sn[1];
        f->p[0]+=dt*(wind*wx*(.7f+.4f*f->size)+swirl*a-wy*flutter);
        f->p[1]+=dt*(wind*wy*(.7f+.4f*f->size)+swirl*b+wx*flutter);
        f->p[2]-=dt*(.36f+k*(.7f+f->size)-swirl*.42f*a);
        float c[3]={t[0],t[1],t[2]};
        for(int j=0;j<3;j++) {
            float d=f->p[j]-eye[j], h=j==2?6.f:14.f;
            if (fabsf(d)>h) f->p[j]=eye[j]+snow_wrap(d,h);
            for(int m=0;m<3;m++) c[m]+=f->p[j]*rot[j*3+m];
        }
        float z=c[2];
        if (n>=max || z<.75f || z>14) continue;
        float x=.5f+.5f*c[0]/(z*th), y=.5f-.5f*c[1]/(z*tv);
        if(x<-.1f || x>1.1f || y<-.1f || y>1.1f) continue;
        float r=(.004f+.013f*f->size)*(.65f+k)*(i%27==0?1.85f:1);
        if(winter_blocked(f->p[0],f->p[1])) continue;
        float alpha=fminf(1,(14-z)*.4f)*fminf(1,z-.75f);
        out[n++]=(SmokeDraw){x,y,fmaxf(1.1f/height,.5f*r/(z*tv)),q,f->seed,
            alpha*(.42f+.42f*f->size),1,wind,heat,0,.12f,z};
    }
    return n;
}
