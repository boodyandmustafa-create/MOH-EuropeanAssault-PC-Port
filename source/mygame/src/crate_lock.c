/* Campaign weapon nodes only. Keep the original pickup, trigger and inventory
 * behaviour together by parking its matrix until the lid has opened. */
#include "../../xboxrecomp-0.16.0/src/input/xinput_xbox.h"
extern volatile LONG crate_focus,crate_axis,crate_use,crate_cancel;
extern volatile DWORD crate_input_until;
extern volatile LONG crate_mouse_dx;
extern int xa2_sfx_play(const int16_t *,int,float,float,int);
extern void xa2_sfx_stop(int);
enum { CGRAB,CINSERT,CMOVE,CNEAR,CCORRECT,CFAIL,CTURN,CUNLOCK,CREMOVE,COPEN };
static int crate_sound(int event)
{
    static const char *names[]={"lock_grab","lock_insert","lock_move","lock_near","lock_correct",
                                "lock_fail","lock_turn","lock_unlock","lock_remove","crate_open"};
    static struct { int16_t *pcm; int frames; } clips[40];
    static unsigned next[10];
    int k=(next[event]++)%4, i=event*4+k;
    if(!clips[i].pcm){
        char path[160]; unsigned char h[78]; uint32_t bytes;
        snprintf(path,sizeof path,"mods\\recomp\\crate\\%s_%d.wav",names[event],k+1);
        FILE *f=fopen(path,"rb");
        if(!f)return 0;
        /* Supplied FFmpeg WAV set: PCM stereo 48 kHz, LIST chunk before data. */
        if(fread(h,1,78,f)!=78 || memcmp(h,"RIFF",4) || memcmp(h+70,"data",4) ||
           h[20]!=1 || h[22]!=2 || h[34]!=16 || h[24]!=128 || h[25]!=187){fclose(f);return 0;}
        memcpy(&bytes,h+74,4);
        if(!bytes || bytes>2000000 || bytes%4){fclose(f);return 0;}
        int16_t *pcm=malloc(bytes);
        if(!pcm || fread(pcm,1,bytes,f)!=bytes){free(pcm);fclose(f);return 0;}
        fclose(f);
        clips[i].pcm=pcm;clips[i].frames=bytes/4;
    }
    return xa2_sfx_play(clips[i].pcm,clips[i].frames,event==CMOVE?.36f:.8f,0,event==CMOVE);
}
#define CRATE_CAP 64
typedef struct { const char *level; float pos[3],along[3],up[3],length; } CrateLid;
static const CrateLid lids[]={
#include "crate_lids.inc"
};
static const CrateLid *crate_match(const float *p)
{
    const CrateLid *best=NULL;
    float distance=1.f;
    for(unsigned i=0;i<sizeof lids/sizeof lids[0];i++){
        const CrateLid *l=lids+i;
        if(strcmp(l->level,s_ed_level))continue;
        float along=0,up=0,r2=0;
        for(int k=0;k<3;k++){
            float q=p[k]-l->pos[k];
            along+=q*l->along[k];up+=q*l->up[k];r2+=q*q;
        }
        if(fabsf(along)>l->length*.5f || fabsf(up)>.21f || r2-along*along-up*up>.0484f)continue;
        if(r2<distance){best=l;distance=r2;}
    }
    return best;
}
typedef struct { uint32_t obj; float m[16],goal; int parked; const CrateLid *lid; float h,gz; } FieldCase;
typedef struct { const CrateLid *lid; float h,gz; } OpenCase;   /* opened crates stay drawn, lid up, round their weapon */
static OpenCase opened_cases[CRATE_CAP];
static int opened_count;
static FieldCase cases[CRATE_CAP];
static int case_index=-1,case_phase,case_band,case_step;
static volatile LONG case_loop;
static float case_time,case_angle,case_moved;
static volatile LONG case_count;
static SRWLOCK case_view_lock=SRWLOCK_INIT;
static ArmorDraw case_view[CRATE_CAP];
static int case_visible;
static float case_ui[4];
static DWORD case_stamp;
volatile LONG case_gpu;
static float case_anchor[3];                          /* the focused crate's lid, for the prompt above it */
static void crate_vibrate(int strength)
{
    static volatile LONG last;
    if(InterlockedExchange(&last,strength)==strength)return;
    XBOX_VIBRATION vib={(WORD)(strength/2),(WORD)strength};
    const char *off=getenv("RECOMP_RUMBLE");
    if(!off || *off!='0')xbox_InputSetState(0,&vib);
}
static void crate_silence(void)
{
    int h=InterlockedExchange(&case_loop,0);
    if(h)xa2_sfx_stop(h);
}
static void crate_stop(void)
{
    crate_silence();
    case_phase=case_step=case_band=0;
    case_index=-1;crate_focus=0;crate_vibrate(0);
    InterlockedExchange(&crate_mouse_dx,0);
    InterlockedExchange(&crate_use,0);InterlockedExchange(&crate_cancel,0);
}
static void crate_reset(void)
{
    crate_stop();
    memset(cases,0,sizeof cases);case_count=0;opened_count=0;
    AcquireSRWLockExclusive(&case_view_lock);
    case_visible=0;case_ui[0]=0;
    ReleaseSRWLockExclusive(&case_view_lock);
}
int game_crate_active(void){return case_count!=0 || opened_count!=0;}
/* The crate model is as tall as this crate's rim is above its floor, and its gun rests sit under the weapon. */
static void crate_measure(FieldCase *f)
{
    const CrateLid *l=f->lid;
    float side[3]={l->up[2]*l->along[1]-l->up[1]*l->along[2],l->up[0]*l->along[2]-l->up[2]*l->along[0],
                   l->up[1]*l->along[0]-l->up[0]*l->along[1]};
    f->h=.28f;f->gz=0;
    for(int k=0;k<3;k++)f->gz+=(f->m[12+k]-l->pos[k])*l->up[k];
    for(int s=-1;s<=1;s+=2){
        float a[3],b[3],hit[3],norm[3],h=0;int ok;
        for(int k=0;k<3;k++){a[k]=l->pos[k]+side[k]*.42f*s+l->up[k]*.15f;b[k]=a[k]-l->up[k]*1.2f;}
        if(!st_ray(a,b,hit,norm,&ok))continue;
        for(int k=0;k<3;k++)h+=(l->pos[k]-hit[k])*l->up[k];
        if(h>.12f && h<.5f){f->h=h;break;}
    }
    fprintf(stderr,"[CRATE] rim %.3f above the floor, weapon %.3f from the rim\n",f->h,f->gz);
}
static void crate_register(uint32_t obj,uint32_t kind,uint32_t caller)
{
    int slot=-1;
    for(int j=0;j<CRATE_CAP;j++){
        if(cases[j].obj==obj){
            if(case_index==j)crate_stop();
            cases[j].obj=0;case_count--;
        }
        if(!cases[j].obj && slot<0)slot=j;
    }
    if(slot<0 || caller!=0xA2CD8u || s_pt_making || game_split_mode())return;
    for(int j=0;j<s_ptpl_n;j++){
        PropTpl *p=&s_ptpl[j];
        if(p->hash!=kind || !ed_prop_is_weapon(p->path))continue;
        if(strstr(p->path,"Stick") || strstr(p->path,"Brit") || strstr(p->path,"Frag") || strstr(p->path,"Grenade"))return;
        FieldCase *f=cases+slot;
        memset(f,0,sizeof *f);f->obj=obj;
        memcpy(f->m,p->m,sizeof f->m);
        for(int k=0;k<3;k++)f->m[12+k]=ed_f(obj+0x60+4*k);
        f->lid=crate_match(f->m+12);
        if(!f->lid){f->obj=0;return;}
        for(int k=0;k<opened_count;k++)if(opened_cases[k].lid==f->lid)opened_cases[k--]=opened_cases[--opened_count];
        f->goal=((kind^obj^GetTickCount())&1?1.f:-1.f)*(23+(int)((kind^GetTickCount())%41));
        case_count++;
        fprintf(stderr,"[CRATE] %s %08X at %.2f %.2f %.2f\n",p->path,obj,f->m[12],f->m[13],f->m[14]);
        return;
    }
}
static int crate_valid(FieldCase *f)
{
    if(!f->obj || MEM32(f->obj)!=0x317248u)return 0;
    return fabsf(ed_f(f->obj+0x60)-f->m[12])<.1f && fabsf(ed_f(f->obj+0x64)-f->m[13])<.1f &&
        fabsf(ed_f(f->obj+0x68)-(f->parked?-10000.f:f->m[14]))<.15f;
}
static void crate_release(FieldCase *f)
{
    if(f->parked && crate_valid(f))ed_prop_transform(f->obj,f->m);
    f->obj=0;case_count--;
}
static int crate_controls(FieldCase *f,float dt,int press)
{
    float t=s_gt-case_time;
    LONG mouse=InterlockedExchange(&crate_mouse_dx,0);
    if(!case_phase){
        if(!press)return 0;
        case_angle=0;case_time=s_gt;case_phase=1;case_moved=s_gt-1;
        crate_sound(CGRAB);
        return 0;
    }
    if(case_phase==1){
        if(t>.53f){crate_sound(CINSERT);case_phase=2;case_time=s_gt;}
    } else if(case_phase==2){
        float axis=crate_axis/32768.f;
        if(GetAsyncKeyState(VK_LEFT)&0x8000)axis=-.66f;
        if(GetAsyncKeyState(VK_RIGHT)&0x8000)axis=.66f;
        if(fabsf(axis)<=.085f)axis=0;
        if(mouse || axis){
            case_angle=fminf(75,fmaxf(-75,case_angle+axis*dt*121+mouse*.18f));
            case_moved=s_gt;
            if(!case_loop)case_loop=crate_sound(CMOVE);
        }
        float gap=fabsf(case_angle-f->goal);
        int band=gap<=7?2:gap<=21?1:0;
        if(band>case_band)crate_sound(band==2?CCORRECT:CNEAR);
        case_band=band;
        crate_vibrate(band==2?23000:band==1 && fmodf(s_gt,.25f)<.08f?10000:0);
        if(press && t>.24f){
            case_phase=band==2?4:3;case_time=s_gt;
            crate_sound(band==2?CTURN:CFAIL);
        }
    } else if(case_phase==3){
        crate_vibrate(t<.14f?44000:0);
        if(t>.53f){case_phase=2;case_time=s_gt;}
    } else {
        crate_vibrate((t>.56f&&t<.67f)||(t>.76f&&t<.88f)?34000:0);
        if(t>.56f && case_step==0){crate_sound(CUNLOCK);case_step++;}
        if(t>1.19f && case_step==1){crate_sound(CREMOVE);case_step++;}
        if(t>1.8f && case_step==2){crate_sound(COPEN);case_step++;}
        if(t>3.18f)return 1;
    }
    if(case_loop && (case_phase!=2 || s_gt-case_moved>.095f))crate_silence();
    return 0;
}
void game_crate_tick(void)
{
    static float last;
    float rot[9],tr[3],eye[3],th,tv,dt=fminf(.05f,fmaxf(0,s_gt-last));
    ArmorDraw view[CRATE_CAP]={0};
    float closest=2.48f;int best=-1,n=0;
    last=s_gt;
    if(game_split_mode() || case_gpu<0){
        for(int j=0;j<CRATE_CAP;j++)if(cases[j].obj)crate_release(cases+j);
        crate_reset();return;
    }
    if(!case_gpu || !blood_puff_cam_get(rot,tr,eye,&th,&tv) || game_clock_paused() || game_freecam_active()){
        crate_stop();return;
    }
    for(int j=0;j<CRATE_CAP;j++){
        FieldCase *f=cases+j;
        if(!f->obj)continue;
        if(!crate_valid(f)){f->obj=0;case_count--;continue;}
        const CrateLid *lid=f->lid;
        const float *p=lid->pos;
        float dx=p[0]-eye[0],dy=p[1]-eye[1];
        if(!f->parked){
            if(dx*dx+dy*dy>45*45)continue;
            ed_prop_move_away(f->obj);f->parked=1;
            if(!crate_valid(f)){ed_prop_transform(f->obj,f->m);f->obj=0;case_count--;continue;}
            crate_measure(f);
        }
        int duplicate=0;
        for(int k=0;k<j;k++)if(cases[k].obj && cases[k].lid==lid){duplicate=1;break;}
        if(duplicate)continue;
        float dz=p[2]-eye[2],c[3];
        float dist=st_len(dx,dy,dz);
        if(dist>48)continue;
        for(int a=0;a<3;a++)c[a]=dx*rot[a]+dy*rot[3+a]+dz*rot[6+a];
        if(c[2]<-.8f || fabsf(c[0])>c[2]*th+1.4f || fabsf(c[1])>c[2]*tv+1.4f)continue;
        ArmorDraw *d=view+n++;
        memcpy(d->centre,p,sizeof d->centre);
        memcpy(d->normal,lid->up,sizeof d->normal);
        d->alpha=1;d->mode=4;d->spin=lid->length;
        d->box[0]=f->h;d->box[1]=f->gz;
        d->heading=atan2f(-lid->along[1],-lid->along[0]);
        if(j==case_index && case_phase==4)d->phase=fminf(1,fmaxf(0,(s_gt-case_time-1.8f)/1.35f));
        if(dist<closest && c[2]>dist*.48f && (!case_phase || j==case_index)){
            float hit[3],norm[3],end[3]={p[0],p[1],p[2]+.04f};int ok;
            if(!st_ray(eye,end,hit,norm,&ok) || st_len(hit[0]-end[0],hit[1]-end[1],hit[2]-end[2])<.36f){
                best=j;closest=dist;
            }
        }
    }
    for(int j=0;j<opened_count && n<CRATE_CAP;j++){
        const CrateLid *lid=opened_cases[j].lid;
        if(strcmp(lid->level,s_ed_level))continue;
        float dx=lid->pos[0]-eye[0],dy=lid->pos[1]-eye[1],dz=lid->pos[2]-eye[2],c[3];
        if(st_len(dx,dy,dz)>48)continue;
        for(int a=0;a<3;a++)c[a]=dx*rot[a]+dy*rot[3+a]+dz*rot[6+a];
        if(c[2]<-.8f || fabsf(c[0])>c[2]*th+1.4f || fabsf(c[1])>c[2]*tv+1.4f)continue;
        ArmorDraw *d=view+n++;
        memcpy(d->centre,lid->pos,sizeof d->centre);
        memcpy(d->normal,lid->up,sizeof d->normal);
        d->alpha=1;d->mode=4;d->spin=lid->length;d->phase=1;
        d->heading=atan2f(-lid->along[1],-lid->along[0]);
        d->box[0]=opened_cases[j].h;d->box[1]=opened_cases[j].gz;d->box[2]=1;
    }
    int press=InterlockedExchange(&crate_use,0),cancel=InterlockedExchange(&crate_cancel,0);
    if(best<0 || cancel || (case_phase && best!=case_index)){crate_stop();best=-1;}
    else {
        case_index=best;
        if(crate_controls(cases+best,dt,press)){
            const CrateLid *opened=cases[best].lid;
            if(opened_count<CRATE_CAP)opened_cases[opened_count++]=(OpenCase){opened,cases[best].h,cases[best].gz};
            for(int k=0;k<CRATE_CAP;k++)if(cases[k].obj && cases[k].lid==opened)crate_release(cases+k);
            crate_stop();best=-1;
        }
        crate_input_until=GetTickCount()+180;
        crate_focus=best<0?0:case_phase?2:1;
    }
    AcquireSRWLockExclusive(&case_view_lock);
    memcpy(case_view,view,n*sizeof *view);case_visible=n;case_stamp=GetTickCount();
    if(best>=0){
        const CrateLid *l=cases[best].lid;
        for(int k=0;k<3;k++)case_anchor[k]=l->pos[k]+l->up[k]*.30f;
    }
    case_ui[0]=(float)case_phase;case_ui[1]=case_angle*.017453293f;
    case_ui[2]=s_gt-case_time;case_ui[3]=(float)case_band;
    ReleaseSRWLockExclusive(&case_view_lock);
}
/* where the focused crate's prompt goes, as fractions of the picture (present thread). 0 = not in view */
int crate_prompt_anchor(float *sx,float *sy)
{
    float rot[9],tr[3],eye[3],th,tv,p[3],c[3];
    if(!blood_puff_cam_get(rot,tr,eye,&th,&tv))return 0;
    AcquireSRWLockShared(&case_view_lock);
    memcpy(p,case_anchor,sizeof p);
    ReleaseSRWLockShared(&case_view_lock);
    for(int a=0;a<3;a++)c[a]=p[0]*rot[a]+p[1]*rot[3+a]+p[2]*rot[6+a]+tr[a];
    if(c[2]<.15f)return 0;
    *sx=.5f+.5f*c[0]/(c[2]*th);
    *sy=.5f-.5f*c[1]/(c[2]*tv);
    return 1;
}
int crate_snapshot(ArmorDraw *out,int cap,float *ui)
{
    int n=0;
    AcquireSRWLockShared(&case_view_lock);
    if(GetTickCount()-case_stamp<180 && !recomp_menu_up()){
        n=case_visible<cap?case_visible:cap;
        if(out)memcpy(out,case_view,n*sizeof *out);
        if(ui)memcpy(ui,case_ui,sizeof case_ui);
    }
    ReleaseSRWLockShared(&case_view_lock);
    /* Use the final camera after bob, lean and third person adjustments. */
    if(out && n){
        float rot[9],tr[3],eye[3],th,tv;
        if(!blood_puff_cam_get(rot,tr,eye,&th,&tv))return 0;
        for(int i=0;i<n;i++){
            ArmorDraw *d=&out[i];float p[3];
            memcpy(p,d->centre,sizeof p);memcpy(d->rot,rot,sizeof rot);
            d->th=th;d->tv=tv;
            for(int a=0;a<3;a++)d->centre[a]=p[0]*rot[a]+p[1]*rot[3+a]+p[2]*rot[6+a]+tr[a];
        }
    }
    if(crate_focus && ((LONG)(GetTickCount()-crate_input_until)>0 || recomp_menu_up())){
        crate_focus=0;crate_silence();crate_vibrate(0);
        InterlockedExchange(&crate_cancel,1);
    }
    return n;
}
