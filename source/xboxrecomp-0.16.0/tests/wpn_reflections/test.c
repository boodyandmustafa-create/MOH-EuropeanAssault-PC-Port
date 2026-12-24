/* Standalone CPU regression test, no game assets or graphics device required. */
#include "../../src/kernel/wpn_reflections.h"
#include "../../src/kernel/wpn_world.h"
#include <assert.h>
#include <stdio.h>
#include <time.h>
#define wr_world_lights(...) wr_visible_lights(__VA_ARGS__,NULL)

static uint8_t image[WR_H][WR_W + 4][4]; /* exercise staging row padding */
static WrView view = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {0}, 1, 0.5625f, 1, 1, 1};
static WrLight peaks[WR_PEAKS];
static int find_peaks(void) { return wr_find(&view, &image[0][0][0], sizeof image[0], peaks); }
static void lamp(int x, int y, int r) {
    for (int j = -r; j <= r; ++j)
        for (int i = -r; i <= r; ++i) {
            uint8_t *c = image[y + j][x + i];
            c[0] = 255;
            c[1] = 160;
            c[2] = 45;
            c[3] = 223; /* two metres of axial depth */
        }
}
static void world_test(const char *path) {
    WrHistory h = {0};
    WrScene scene = {0};
    float eye[3] = {0};
    for (int i=0; i<20; ++i) {
        WrPoint point = {{1+i*.1f,0,1},{1,.81f,.36f},1,10,.16f};
        scene.points[scene.count++] = point;
    }
    const int expected[] = {0,3,9,15};
    // Equal incident radiance must deliver identical inputs to the shader.
    WrScene one={0};
    one.count=1;
    one.points[0]=(WrPoint){{0,.45f,1.54f},{1,.7f,.4f},1,10,.16f};
    WrSpot cone={{0,0,-1},.8f,.9f,6,3,{0},1};
    WrHistory inside={0}, point={0};
    assert(wr_world_lights(&inside,&one,eye,3,1,&cone,view.r)==1);
    one.points[0].gain=4;
    assert(wr_world_lights(&point,&one,eye,3,1,NULL,NULL)==1);
    assert(!memcmp(inside.lights,point.lights,sizeof inside.lights));
    float side[3]={2,0,0};
    wr_world_lights(&inside,&one,side,3,2,&cone,view.r);
    wr_world_lights(&point,&one,side,3,2,NULL,NULL);
    assert(!memcmp(inside.lights,point.lights,sizeof inside.lights));
    for (int lv=0; lv<4; ++lv) {
        assert(wr_world_lights(&h,&scene,eye,lv,1,NULL,NULL)==expected[lv]);
        for (int j=0; j<WR_N; ++j) assert((h.lights[j].power>0)==(j<expected[lv]));
    }
    scene.count = 1;
    scene.points[0].pos[2] = 0;
    float prev = 2;
    for (int j=1; j<=110; ++j) {
        scene.points[0].pos[0] = j*.1f;
        wr_world_lights(&h,&scene,eye,3,2,NULL,NULL);
        assert(h.lights[0].power<=prev);
        prev = h.lights[0].power;
        if (j>=100) assert(prev==0);
    }
    const char *bad[] = {"MOH_LIGHTS 2\n", "MOH_LIGHTS 1\npoint 1",
        "MOH_LIGHTS 1\npoint 1 2 3 1 1 1 1 10 0\npoint nan 2 3 1 1 1 1 10 0\n",
        "MOH_LIGHTS 1\npoint 0 0 0 1 1 1 1 -3 0\n"};
    for (int j=0; j<4; ++j) {
        FILE *f=tmpfile();
        assert(f);
        fputs(bad[j],f);
        rewind(f);
        assert(!wr_load_scene(&scene,f) && scene.count==0);
        fclose(f);
    }
    if (!path) return;
    FILE *f=fopen(path,"r");
    assert(f && wr_load_scene(&scene,f) && scene.count==62);
    fclose(f);
    const float pole[3]={-100.04f,-58.68f,1.6f};
    assert(wr_world_lights(&h,&scene,pole,3,3,NULL,NULL)==1);
    WrLight l=h.lights[0];
    assert(fabsf(l.range-6.31942f)<.001f && l.dir[2]>.9f && l.power>.6f);
    float turn[3][3]={{-1,0,0},{0,0,-1},{0,1,0}}, v[3];
    wr_to_view(turn,l.dir,v);
    assert(v[2]<0 && v[1]>.9f);
    assert(wr_world_lights(&h,&scene,pole,3,4,NULL,NULL)==1 && h.lights[0].power==l.power);
    assert(wr_world_lights(&h,&scene,eye,3,5,NULL,NULL)==0);
    printf("1-2: %d points, pole %.3f m, power %.3f, behind view, no distant lights\n",scene.count,l.range,l.power);
}
static void fire_test(void) {
    FILE *f=tmpfile();
    assert(f);
    fputs("MOH_LIGHTS 1\npoint 2 0 0 1 .26 .045 1 8 .36\npoint 0 2 0 1 .26 .045 1 8 .36 L\npoint 0 0 2 1 .4 .1 1 8 .25 F\n",f);
    rewind(f);
    WrScene s={0}; WrHistory h={0}; float eye[3]={0};
    assert(wr_load_scene(&s,f) && s.count==3);
    fclose(f);
    assert(s.points[0].fire && !s.points[1].fire && s.points[2].fire);
    f=tmpfile();
    assert(f);
    fputs("MOH_LIGHTS 1\npoint 1 0 0 1 .26 .045 3 8 .5\n",f);
    rewind(f);
    WrScene edited={0};
    assert(wr_load_scene(&edited,f) && edited.points[0].fire);
    fclose(f);
    float prev=0,lo=2,hi=0;
    for(int i=0;i<240;i++){
        assert(wr_world_lights(&h,&s,eye,3,i/120.,NULL,NULL)==3);
        float v=h.lights[0].power;
        assert(h.lights[1].power==1 && h.lights[1].dir[1]==1);
        assert(!i || fabsf(v-prev)<.05f);
        assert(fabsf(wr_dot(h.lights[0].dir,h.lights[0].dir)-1)<.0001f);
        lo=fminf(lo,v); hi=fmaxf(hi,v); prev=v;
    }
    assert(hi-lo>.3f && hi<1.35f && lo>.65f);
}
int main(int argc, char **argv) {
    fire_test();
    assert(wr_clear_path(1,8) && wr_clear_path(.99f,8));
    assert(!wr_clear_path(.97f,8) && !wr_clear_path(-1,3) && !wr_clear_path(.7f,.2f));
    assert(wr_visibility_step(1,0,.01f)==0 && wr_visibility_step(0,1,.1f)>.94f);
    {
        WrScene test={0}; WrHistory h={0}; float eye[3]={0};
        float vis[4]={0,0,0,1};
        test.count=4;
        for(int i=0;i<4;i++) {
            WrPoint *p=&test.points[i];
            p->reach=8; p->pos[0]=1; p->rgb[0]=1; p->gain=5-i; p->fire=i==1;
        }
        assert(wr_visible_lights(&h,&test,eye,1,1,NULL,NULL,vis)==1 && h.slot[0]==4);
        vis[3]=0;
        assert(wr_visible_lights(&h,&test,eye,1,2,NULL,NULL,vis)==0 && !h.lights[0].power);
    }
    assert(wr_mission_id(NULL)==-1 && wr_mission_id("1_99")==-1 && wr_mission_id("1_1a")==-1);
    int ids[]={1,2,4,5,8,9,11,15,21,22,24};
    for(unsigned i=0;i<sizeof ids/sizeof ids[0];i++) {
        char name[16];
        snprintf(name,sizeof name,"1_%d",ids[i]);
        assert(wr_mission_id(name)==ids[i]);
        float sun[3],color[3];
        int day=ids[i]==5 || ids[i]==8 || ids[i]==9 || ids[i]==15 || ids[i]==21 || ids[i]==24;
        assert((wr_sun_profile(ids[i],sun,color)>0)==day);
        if(day) assert(fabsf(wr_dot(sun,sun)-1)<.001f && sun[2]>0);
        if(day && (ids[i]==8 || ids[i]==9)) assert(color[1]>.65f && color[2]<.2f);
        else if(day) assert(color[2]>color[0]);
    }
    assert(wr_sun_fade(1,0,.25f)<.005f && wr_sun_fade(0,1,.25f)>.94f);
    assert(fabsf(wr_sun_fade(0,1,.02f)-wr_sun_fade(wr_sun_fade(0,1,.01f),1,.01f))<.001f);
    {
        WrFlash f={{0,0,1},1,1000};
        float eye[3]={0}, v[3];
        float peak=wr_flash_sample(&f,1000,eye,view.r,v);
        assert(peak>5 && v[1]>0 && v[2]>1);
        assert(wr_flash_sample(&f,1020,eye,view.r,v)==peak);
        assert(wr_flash_sample(&f,1060,eye,view.r,v)<peak*.4f);
        assert(!wr_flash_sample(&f,1105,eye,view.r,v));
        f.local=0; f.pos[0]=-2;
        float nearPower=wr_flash_sample(&f,1000,eye,view.r,v);
        assert(nearPower>1 && v[0]<0);
        f.pos[0]=5;
        assert(wr_flash_sample(&f,1000,eye,view.r,v)<nearPower && v[0]>0);
        f.pos[0]=8;
        assert(!wr_flash_sample(&f,1000,eye,view.r,v));
    }
    world_test(argc==2?argv[1]:NULL);
    if(argc==3) {
        WrScene map={0};
        FILE *f=fopen(argv[1],"r");
        assert(f && wr_load_scene(&map,f));
        fclose(f);
        f=fopen(argv[2],"r");
        WrSpot spots[WR_MAX_POINTS];
        int n=wr_load_spots(&map,f,spots);
        assert(f && map.count>0);
        if(n==0) {
            for(int idx=0;idx<map.count;idx++){
                const WrPoint *p=&map.points[idx];
                assert(p->fire);
                float eye[3]={p->pos[0],p->pos[1],p->pos[2]+1.5f};
                WrHistory active={0};
                assert(wr_world_lights(&active,&map,eye,3,1,spots,view.r)>0);
                assert(active.lights[0].power>0);
            }
        }
        fclose(f);
        for(int idx=0;idx<map.count;idx++) {
        WrSpot s=spots[idx];
        if(!s.slot) continue;
        assert(s.slot==idx+1);
        WrPoint *p=&map.points[s.slot-1];
        float r[3][3]={{.7071f,0,.7071f},{-.7071f,0,.7071f},{0,1,0}};
        float depth=fminf(1.5f,fminf(p->reach,s.reach)*.5f);
        float eye[3]={p->pos[0]+s.offset[0]-.45f*.7071f,p->pos[1]+s.offset[1]-.45f*.7071f,p->pos[2]+s.offset[2]-depth};
        WrHistory active={0};
        assert(wr_world_lights(&active,&map,eye,3,1,spots,r)>0);
        int selected=0;
        for(int k=0;k<WR_N;k++) if(active.slot[k]==s.slot){
            selected++;
            float plain=p->gain*wr_weight(active.lights[k].range);
            assert(active.lights[k].range<=p->reach*.3f);
            assert(fabsf(active.lights[k].power-plain*(1+wr_beam(&s,p,eye,r)))<.001f);
        }
        assert(selected==1);
        float video=wr_beam(&s,p,eye,r);
        assert(video>0.5f*s.gain);
        r[2][2]=-.866f; r[2][1]=.5f;
        assert(wr_beam(&s,p,eye,r)==video);
        float prev=0;
        for(int j=600;j>=0;--j) {
            eye[0]=p->pos[0]+s.offset[0]-.45f*.7071f-j*.01f;
            eye[1]=p->pos[1]+s.offset[1]-.45f*.7071f;
            float value=wr_beam(&s,p,eye,r);
            assert(value>=prev-.001f && value-prev<.15f*s.gain);
            if(j==600) assert(value==0);
            prev=value;
        }
        printf("Cone: %d points, slot %d, outside 0, center %.3f\n",map.count,s.slot,prev);
        eye[2]=p->pos[2]+1;
        assert(wr_beam(&s,p,eye,r)==0);
        }
    }
    WrHistory history = {0};
    WrProbe probe = {0};
    float v[3];
    memset(image, 220, sizeof image);
    assert(!find_peaks());
    memset(image, 25, sizeof image);
    for (int y = 0; y < WR_H; ++y)
        image[y][32][0] = image[y][32][1] = image[y][32][2] = 255;
    assert(!find_peaks());
    lamp(64, 36, 0);
    image[36][64][3] = 0;
    assert(!find_peaks());
    image[36][64][3] = 64; /* same brightness at 12 m */
    assert(!find_peaks());
    image[36][64][3] = 159;
    assert(find_peaks()==1);
    float sixMetres = peaks[0].power;
    image[36][64][3] = 223;
    assert(find_peaks() == 1);
    assert(peaks[0].power > sixMetres && sixMetres > 0);
    float small = peaks[0].radius;
    lamp(64, 36, 2);
    assert(find_peaks() == 1 && peaks[0].radius > small);
    assert(peaks[0].col[0] > peaks[0].col[1] && peaks[0].col[1] > peaks[0].col[2]);
    assert(fabsf(peaks[0].dir[0]) < 0.01f && peaks[0].dir[2] > 0.99f);
    wr_track(&history, &view, peaks, 1);
    assert(history.lights[0].power == 0); /* a single frame must not flash */
    for (int i=0; i<60; ++i) {
        view.time += 0.02;
        wr_track(&history, &view, peaks, 1);
    }
    float initial = history.lights[0].power;
    assert(initial > 0);
    WrHistory occluded = history;
    for (int i=0; i<30; ++i) {
        WrView blocked = view;
        blocked.time += (i+1)*0.02;
        wr_track(&occluded, &blocked, peaks, 0);
    }
    assert(occluded.lights[0].power < initial*0.1f);
    memset(image, 160, sizeof image);
    for(int y=0;y<WR_H;y++) for(int x=0;x<WR_W;x++) image[y][x][3]=223;
    wr_probe_update(&probe, &view, &image[0][0][0], sizeof image[0]);
    assert(probe.face[4][8][8][0] > 90 && !probe.face[5][8][8][0]);
    view.r[0][0] = view.r[2][2] = 0;
    view.r[0][2] = 1;
    view.r[2][0] = -1;
    int cached = probe.face[4][8][8][0];
    for (int i=0; i<600; ++i) {
        view.time += 0.02;
        view.eye[0]=0.04f*sinf(i*0.1f);
        wr_track(&history, &view, peaks, 0);
        if (i%5 == 0) wr_probe_update(&probe,&view,&image[0][0][0],sizeof image[0]);
    }
    wr_to_view(view.r, history.lights[0].dir, v);
    assert(v[0] < -0.99f && fabsf(history.lights[0].power-initial)<0.001f);
    assert(probe.face[4][8][8][0] == cached);
    assert(history.lights[0].power > occluded.lights[0].power);
    view.time += 0.1;
    wr_probe_update(&probe, &view, &image[0][0][0], sizeof image[0]);
    assert(probe.face[0][8][8][0] > 90 && probe.face[4][8][8][0] > 0);
    view.eye[0] = 10;
    view.time += 0.1;
    wr_track(&history, &view, peaks, 0);
    wr_probe_update(&probe, &view, &image[0][0][0], sizeof image[0]);
    assert(!history.lights[0].power && !probe.face[4][8][8][0]);
    memset(image, 15, sizeof image);
    lamp(18, 52, 1);
    view.world = 0;
    assert(!find_peaks());
    view.world = 1;
    lamp(40, 30, 1);
    lamp(80, 50, 1);
    lamp(112, 24, 1);
    assert(find_peaks() == 4);
    for (int i=0; i<50; ++i) {
        view.time += 0.02;
        wr_track(&history, &view, peaks, 4);
    }
    for (int i = 0; i < 3; ++i)
        assert(history.lights[i].power > 0);
    /* Four windows competing for three slots, with one detection repeatedly lost. */
    WrLight first[WR_N];
    memcpy(first, history.lights, sizeof first);
    for (int i=0; i<120; ++i) {
        view.time += 0.02;
        WrLight tmp=peaks[0];
        peaks[0]=peaks[3]; peaks[3]=tmp;
        peaks[2].power = first[2].power*(i%2 ? 1.12f : 0.88f);
        wr_track(&history, &view, peaks, i%3 ? 4 : 3);
        for (int j=0; j<3; ++j) {
            assert(wr_dot(first[j].dir,history.lights[j].dir)>0.999f);
            assert(fabsf(first[j].power-history.lights[j].power)<0.03f);
        }
    }
    memset(image, 0, sizeof image);
    for (int y=12;y<=60;y+=16) for (int x=15;x<=111;x+=24) lamp(x,y,1);
    assert(find_peaks()==20);
    const int expected[4]={0,3,9,15};
    for (int lv=3;lv>=0;--lv) {
        view.level=lv;
        for (int k=0;k<80;k++) {
            view.time+=0.02;
            wr_track(&history,&view,peaks,20);
        }
        int active=0;
        for(int j=0;j<WR_N;++j) active+=history.lights[j].power>0;
        assert(active==expected[lv]);
        printf("Level %d: %d active lights\n",lv,active);
    }
    view.level=3;
    clock_t start = clock();
    for (int i = 0; i < 5000; ++i) {
        view.time += 0.016;
        int n = find_peaks();
        wr_track(&history, &view, peaks, n);
        if (i % 6 == 0)
            wr_probe_update(&probe, &view, &image[0][0][0], sizeof image[0]);
    }
    printf("Passed. Synthetic CPU cost %.3f ms/update (power %.2f, probe %u)\n",
           1000.0 * (clock() - start) / (5000 * CLOCKS_PER_SEC), history.lights[0].power, probe.face[0][8][8][0]);
    return 0;
}
