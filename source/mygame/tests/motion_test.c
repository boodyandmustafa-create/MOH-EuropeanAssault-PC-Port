#include "lan_motion.h"
#include "lan_visual.h"
#include "lan_owner.h"
#include "lan_impact.h"
#include <assert.h>
#include <stdio.h>

static void test_impacts(void)
{
    uint32_t lives[4]={3,0,0,0};
    LanShooter s={0};
    LanImpact h={1,3,123,20,0,12};
    assert(!lan_hit_error(&s,h,1,4,15,lives)); /* contact without launch */
    assert(lan_hit_error(&s,h,1,4,15,lives)); /* duplicate */
    h.serial++; h.weapon=456;
    assert(!lan_hit_error(&s,h,1,4,15,lives)); /* swapped gun */
    h.serial++;
    assert(lan_hit_error(&s,h,1,4,14,lives)); /* disconnected */
    assert(lan_hit_error(&s,h,1,4,15,lives)); /* previously rejected */
    h.serial++; h.damage=NAN;
    assert(lan_hit_error(&s,h,1,4,15,lives));
    h.serial++; h.damage=101;
    assert(lan_hit_error(&s,h,1,4,15,lives));
    h.serial++; h.damage=20; h.victim=65535;
    assert(lan_hit_error(&s,h,1,4,15,lives));
    h.serial++; h.victim=0; lives[0]++;
    assert(lan_hit_error(&s,h,1,4,15,lives)); /* previous life */
    LanImpacts q={0};
    LanDelivery d;
    for (unsigned i=1;i<=LAN_HIT_QUEUE;i++) {
        h.serial=i;
        assert(lan_enqueue_hit(&q,1,h));
    }
    assert(!lan_enqueue_hit(&q,1,h));
    for (unsigned i=1;i<=LAN_HIT_QUEUE;i++) {
        assert(lan_pop_hit(&q,&d));
        assert(d.hit.serial==i && d.shooter==1);
    }
    assert(!lan_pop_hit(&q,&d));
}

static void test_contact(void)
{
    LanHistory history={0};
    LanShotView seen={.step=10,.live=3};
    seen.feet[1][1]=72;
    for (unsigned step=10;step<=20;step++) {
        LanPast *p=&history.frames[step];
        p->time=1000+(step-10)*30;
        p->view=seen;
        p->view.step=step;
        p->view.feet[1][0]=.08f*(step-10);
    }
    LanShotView live=history.frames[20].view;
    float pitch=.002f,yaw=.001f;
    assert(lan_contact(&history,&seen,&live,0,1310,&pitch,&yaw));
    /* Lateral miss and head height survive the translation. */
    assert(fabsf(-72*tanf(yaw)-.8f+72*tanf(.001f))<.001f);
    assert(fabsf(72*tanf(pitch)/cosf(yaw)-72*tanf(.002f))<.001f);
    LanShotView halfway=seen;
    halfway.step=11;
    halfway.feet[1][0]=.04f;
    float point[3];
    assert(lan_witness(&history,&halfway,1,1310,point));
    assert(fabsf(point[0]-.04f)<.0001f);
    yaw=.04f;
    assert(!lan_contact(&history,&seen,&live,0,1310,&pitch,&yaw));
    yaw=0;
    assert(!lan_contact(&history,&seen,&live,0,1701,&pitch,&yaw));
    history.frames[13].view.live=1;
    assert(!lan_contact(&history,&seen,&live,0,1310,&pitch,&yaw));
    history.frames[13].view.live=3;
    seen.feet[1][0]=.3f;
    assert(!lan_contact(&history,&seen,&live,0,1310,&pitch,&yaw));
    seen.feet[1][0]=NAN;
    assert(!lan_contact(&history,&seen,&live,0,1310,&pitch,&yaw));
    seen.feet[1][0]=0;
    seen.feet[0][0]=2;
    assert(!lan_contact(&history,&seen,&live,0,1310,&pitch,&yaw));
    seen.feet[0][0]=0;
    seen.step=21;
    assert(!lan_contact(&history,&seen,&live,0,1310,&pitch,&yaw));
}

static void test_walking_reconciliation(void)
{
    /* 4 m/s walk. The authority is 2.2 m behind the sent pose and a
     * further 1.8 m has been walked since that command. */
    LanMotion m={.spawned=1,.moving=1};
    float here[3]={2.2f,0,0},host[3]={0};
    lan_record(&m,100,here);
    here[0]=4;
    int result=lan_live_pose(&m,here,host,550,100,1,0,1,1);
    printf("Late walking reply: x=4 -> %.3f, teleport=%d\n",here[0],m.teleported);
    fflush(stdout);
    assert(result==1 && !m.teleported && here[0]==4);
    for (unsigned t=566;t<2700;t+=16) {
        float prev=here[0];
        here[0]+=.064f;
        lan_smooth(&m,here,t);
        assert(here[0]>prev);
        lan_record(&m,t,here);
        host[0]=.004f*(t-100)-2.2f;
        lan_live_pose(&m,here,host,t,t,1,0,1,1);
        assert(!m.teleported);
    }
    assert(fabsf(here[0]-host[0])<.11f);
    /* If the authority is blocked by a wall, the client must settle
     * at the server position even when the player releases the stick. */
    lan_moving(&m,0,2700);
    host[0]=here[0]-3.5f;
    for (unsigned t=2700;t<4500;t+=16) {
        lan_smooth(&m,here,t);
        lan_record(&m,t,here);
        lan_live_pose(&m,here,host,t,t,1,0,1,1);
        assert(!m.teleported);
    }
    assert(fabsf(here[0]-host[0])<.09f);
    host[0]+=20;
    lan_record(&m,4600,here);
    assert(lan_live_pose(&m,here,host,4650,4600,1,0,1,1)==2);
}

static void test_observer(void)
{
    LanTrack t={0};
    float pose[5]={0,0,0,0,3.1f},out[5];
    uint32_t base=UINT32_MAX-20;
    assert(!lan_track_render(&t,100,0,out));
    lan_track_push(&t,base,base,0,pose);
    assert(lan_track_render(&t,100,0,out) && out[0]==0);
    pose[0]=.132f; pose[4]=-3.1f;
    lan_track_push(&t,base+33,base+33,0,pose);
    assert(lan_track_render(&t,133,0,out));
    assert(out[0]>.06f && out[0]<.08f && fabsf(out[4])>3.f);
    assert(lan_track_render(&t,169,36,out) && out[0]==pose[0]);
    /* One delayed update cannot play a burst in reverse. */
    for (unsigned i=2;i<12;i++) {
        pose[0]=.132f*i;
        lan_track_push(&t,base+i*33,base+i*33,0,pose);
    }
    float prev=out[0];
    for (int j=0;j<6;j++) {
        assert(lan_track_render(&t,350+16*j,16*j,out));
        assert(out[0]>=prev && out[0]<=pose[0] && out[0]-prev<=.251f);
        prev=out[0];
    }
    assert(!lan_track_render(&t,431,81,out));
    lan_track_push(&t,base+400,base+400,1,pose);
    assert(t.count==1);
    pose[0]+=25;
    lan_track_push(&t,base+433,base+433,1,pose);
    assert(t.count==1 && lan_track_render(&t,450,0,out) && out[0]==pose[0]);
    pose[1]=NAN;
    lan_track_push(&t,base+466,base+466,1,pose);
    assert(!t.count);
}

static void test_stream_clock(void)
{
    /* Non-divisible counter frequency, 144 FPS polling, 10 s of input. */
    int64_t due=0, hz=10000003;
    unsigned sent=0;
    for (int i=0;i<1440;i++) sent+=lan_send_due(&due,i*hz/144,hz);
    assert(sent==600);
    assert(lan_send_due(&due,11*hz,hz));
    assert(!lan_send_due(&due,11*hz+hz/120,hz));
    assert(lan_send_due(&due,11*hz+hz/60,hz));

    /* Hold every fourth packet then deliver it with the next sample.
     * Motion must remain monotonic even across a millisecond wrap. */
    LanTrack t={0};
    float pose[5]={0}, out[5], previous=0, peak=0;
    uint32_t base=UINT32_MAX-500;
    unsigned packet=0;
    for (unsigned i=0;i<240;i++) {
        unsigned ms=i*1000/60;
        if (i>=80 || i%4!=2) for (;packet<=i;packet++) {
            pose[0]=packet*.04f;
            lan_track_push(&t,base+ms,packet*1000/60,1,pose);
        }
        assert(lan_track_render(&t,base+ms,base+ms-t.arrival,out));
        assert(out[0]>=previous && out[0]<=pose[0] && out[0]-previous<.06f);
        if (i>16) assert(out[0]>previous);
        previous=out[0];
        peak=fmaxf(peak,t.jitter);
    }
    assert(peak>5 && t.jitter<1);
}

static void test_look(void)
{
    LanLook look={0};
    float p,y;
    uint32_t start=UINT32_MAX-15;
    assert(lan_look(&look,start,0,0,6.26f,&p,&y));
    assert(lan_look(&look,start+16,0,.05f,.03f,&p,&y));
    assert(p>0 && p<.05f && fabsf(remainderf(y,6.283185307f))<.03f);
    LanLook split=look;
    float sp,sy;
    lan_look(&look,start+48,0,.05f,.03f,&p,&y);
    for (unsigned k=24;k<=48;k+=8)
        lan_look(&split,start+k,0,.05f,.03f,&sp,&sy);
    assert(fabsf(p-sp)<1e-5f && fabsf(y-sy)<1e-5f);
    lan_look(&look,start+64,0,.8f,3.f,&p,&y);
    assert(hypotf(p-.8f,y-3.f)<.121f);
    lan_look(&look,start+80,1,-.4f,1.f,&p,&y);
    assert(p==-.4f && y==1.f);
    assert(!lan_look(&look,start+96,1,NAN,2.f,&p,&y));
    assert(!look.active && p==-.4f && y==1.f);
    LanLook rest={0};
    rest.jitter=30;
    lan_look(&rest,0,1,0,0,&p,&y);
    for (unsigned n=1;n<120;n++)
        lan_look(&rest,n*16,1,.25f,1.5f,&p,&y);
    assert(p==.25f && y==1.5f);

    /* A steady turn arrives in irregular steps at 30 Hz. Compare the
     * variation of successive frame velocities against raw playback. */
    float prev=0,raw=0,dr=0,dp=0,raw_change=0,shown_change=0;
    for (unsigned i=0;i<160;i++) {
        float next=i%8==0 || i%8==3 || i%8==4 || i%8==6 ? i*.005f : raw;
        assert(lan_look(&look,16*i,2,next,0,&p,&y));
        assert(p>=prev && p<=next);
        raw_change+=fabsf(next-raw-dr);
        shown_change+=fabsf(p-prev-dp);
        dr=next-raw; dp=p-prev; raw=next; prev=p;
    }
    assert(shown_change<raw_change*.35f);
    printf("Remote turn variation %.4f -> %.4f\n",raw_change,shown_change);
}

static void test_visual(void)
{
    LanVisual v={0};
    float dx,dy,turn;
    assert(!lan_visual_step(&v,4,1,0,0,0,6.27f,&dx,&dy,&turn));
    assert(lan_visual_step(&v,4,1,.016,.10f,.1f,.01f,&dx,&dy,&turn));
    assert(turn<0 && turn>-.025f && hypotf(dx,dy)<.1415f);
    assert(lan_visual_step(&v,4,1,.032,.09f,.09f,2.f,&dx,&dy,&turn));
    assert(v.x>.04f && v.x<.05f && fabsf(turn)<=.07f);
    assert(!lan_visual_step(&v,4,2,.048,.1f,.1f,0,&dx,&dy,&turn));
    assert(!lan_visual_step(&v,4,2,.064,4,.1f,0,&dx,&dy,&turn));
    assert(!lan_visual_step(&v,4,2,.5,4,.1f,0,&dx,&dy,&turn));
    assert(!lan_visual_step(&v,4,2,.52,NAN,0,0,&dx,&dy,&turn));
    LanHeight height={0};
    assert(lan_height_step(&height,4,1,0,0)==0);
    float rise=lan_height_step(&height,4,1,.016,.1f);
    assert(rise<0 && rise>=-.12f);
    for (unsigned i=2;i<40;i++) {
        float z=i<20 ? .1f*(i/2) : .1f*((39-i)/2);
        float offset=lan_height_step(&height,4,1,.016*i,z);
        assert(fabsf(offset)<=.32f && height.z>=0 && height.z<=.9f+.00001f);
    }
    assert(lan_height_step(&height,4,1,.64,3)==0);
    assert(lan_height_step(&height,4,2,.66,3.3f)==0);
    /* No reversal snap when a noisy remote height crosses the filtered pose. */
    LanHeight arc={0};
    float jitter=0, previous=0;
    for(int i=0;i<60;i++) {
        float z=(i&1) ? .16f : 0.f;
        lan_height_step(&arc,1,1,i/60.,z);
        if(i>12) jitter+=fabsf(arc.z-previous);
        previous=arc.z;
    }
    assert(jitter<.15f);
    /* Recorded delayed jump. Both filter stages must start at world
     * height even on a raised platform, including after a respawn. */
    float delayed[]={0,.71f,.76f,.85f,.92f,.95f,.92f,.87f,.88f,.93f,.99f};
    for(int i=0;i<11;i++) {
        float z=23.f+delayed[i], last=arc.z;
        lan_height_step(&arc,2,2,i/60.,z);
        if(i) assert(arc.z>=last && arc.z-last<.2f);
    }
    /* Steady ascent with alternating CPU submission intervals. */
    LanHeight rising={0};
    double submitted=0;
    float prior=0;
    for (int i=0;i<25;i++) {
        submitted+=(i&1) ? .010 : .023333;
        lan_height_step(&rising,7,1,submitted,.04f*i);
        if (i>=12) assert(fabsf((rising.z-prior)-.04f)<.007f);
        prior=rising.z;
    }
    LanMount gun={0};
    assert(!lan_mount_step(&gun,7,1,11,0,0,1.f,0));
    assert(!lan_mount_step(&gun,7,1,11,.016,0,.72f,0));
    assert(lan_mount_step(&gun,7,1,11,.032,0,.44f,1)>.20f);
    assert(!lan_mount_step(&gun,7,2,11,.048,0,1.f,1));
    assert(!lan_mount_step(&gun,7,2,11,.064,3,.6f,0));
    LanStride stride={0};
    for (int i=0;i<90;i++) {
        float sx=(i&1) ? .12f : 0,sy=0;
        lan_stride_step(&stride,1,1,i/60.,&sx,&sy);
        if (i>6) assert(fabsf(sx-.06f)<.0001f && sy==0);
        if (lan_visual_step(&v,4,2,1+i/60.,.12f*(i/2),0,0,&dx,&dy,&turn)) {
            assert(dx<=0 && dx>=-.15001f);
            if (i>10) assert(v.vx>2 && v.vx<5);
        }
    }
    for (int i=0;i<3;i++) {
        float sx=0,sy=0;
        lan_stride_step(&stride,1,1,(90+i)/60.,&sx,&sy);
        if (i==2) assert(sx==0 && sy==0);
    }
    float sx=-.06f,sy=.02f;
    lan_stride_step(&stride,1,2,1.6,&sx,&sy);
    assert(sx==-.06f && sy==.02f);
    sx=2;
    lan_stride_step(&stride,1,2,1.62,&sx,&sy);
    assert(!stride.count && sx==2);
}

int main(void)
{
    test_visual();
    test_stream_clock();
    test_look();
    test_observer();
    LanOwner owner={0};
    float anchor[3]={0},feet[3]={0};
    assert(!lan_owner_move(&owner,feet,1,0));
    lan_anchor(&owner,anchor,1,0);
    for (int i=1;i<=50;i++) {
        feet[0]=i*.2f;
        assert(lan_owner_move(&owner,feet,1,33*i));
    }
    feet[0]=100;
    assert(!lan_owner_move(&owner,feet,1,1660));
    feet[0]=NAN;
    assert(!lan_owner_move(&owner,feet,1,1660));
    assert(owner.feet[0]==10);
    lan_anchor(&owner,anchor,2,2000);
    feet[0]=1;
    assert(!lan_owner_move(&owner,feet,1,2000)); /* previous life */
    assert(lan_owner_move(&owner,feet,2,2000));
    feet[0]=4;
    assert(!lan_owner_move(&owner,feet,2,2000)); /* same burst shares credit */
    assert(lan_owner_move(&owner,feet,2,2300));
    memset(feet,0,sizeof feet);
    /* Whole command bursts must not force a series of backwards
     * corrections when only one delayed turn was out of alignment. */
    LanMotion walk={.spawned=1,.moving=1};
    for (uint32_t t=100;t<=600;t+=25) {
        float target[3]={t<400 && t%150<100 ? -.55f : 0,0,0};
        lan_record(&walk,t,feet);
        int r=lan_live_pose(&walk,feet,target,t+60,t,1,0,1,1);
        assert(!r && !walk.remaining);
    }
    float wall[3]={-.65f,0,0};
    for (uint32_t t=625;t<=825;t+=25) {
        lan_record(&walk,t,feet);
        lan_live_pose(&walk,feet,wall,t+60,t,1,0,1,1);
    }
    assert(walk.remaining && walk.pending[0]<0);
    /* A late observer update is not a teleport. */
    LanMotion observer={.spawned=1};
    float seen[3]={0},past[3]={2.3f,0,0};
    assert(lan_live_pose(&observer,seen,past,200,0,0,0,1,1)==1);
    assert(!observer.teleported && seen[0]==0);
    lan_smooth(&observer,seen,217);
    assert(seen[0]>0 && seen[0]<.22f);
    test_walking_reconciliation();
    test_impacts();
    test_contact();
    LanTrigger short_tap={0};
    short_tap.sight=(LanSight){.pitch=.1f,.yaw=.2f,.stamp=42,.view={.step=15,.live=3}};
    lan_trigger_push(&short_tap,255);
    short_tap.sight.view.step=16;
    lan_trigger_push(&short_tap,0);
    assert(lan_trigger_read(&short_tap,100,20)==255);
    assert(lan_trigger_read(&short_tap,116,20)==255);
    assert(lan_trigger_read(&short_tap,132,20)==0);
    assert(short_tap.press.view.step==15);
    LanMotion m={0};
    float xyz[3]={0}, path[300]={0};
    uint32_t origin=UINT32_MAX-300;
    float old_error=0;
    for (unsigned i=1;i<300;i++) {
        path[i]=path[i-1]+(i%60<30 ? .09f : -.09f);
        xyz[0]=path[i];
        uint32_t t=origin+16*i;
        lan_record(&m,t,xyz);
        unsigned lag=3+(i/7)%6;
        if (i<=lag || i%9==0) continue;
        float target[3]={path[i-lag],0,0};
        old_error+=fabsf(xyz[0]-target[0])*.22f;
        assert(lan_reconcile(&m,xyz,target,t,t-16*lag,1,0)==0);
        assert(xyz[0]==path[i]);
    }
    assert(old_error>1);
    float goal[3]={xyz[0]+1,0,0};
    for (int i=1;i<=90;i++) {
        float before=xyz[0];
        lan_reconcile(&m,xyz,goal,origin+(299+i)*16,origin+299*16,1,0);
        assert(xyz[0]>=before && xyz[0]-before<.049f && xyz[0]<=goal[0]);
    }
    assert(goal[0]-xyz[0]<.031f);
    goal[0]+=25;
    assert(lan_reconcile(&m,xyz,goal,9000,0,1,0)==2 && xyz[0]==goal[0]);
    /* Relayed input acknowledgements can be over a second old. */
    memset(&m,0,sizeof m);
    for (unsigned i=1;i<180;i++) {
        uint32_t t=origin+33*i;
        xyz[0]=path[i]=i*.15f;
        lan_record(&m,t,xyz);
        if (i<=40) continue;
        float old[3]={path[i-40],0,0};
        assert(!lan_reconcile(&m,xyz,old,t,t-1320,1,0));
        assert(xyz[0]==path[i]);
    }
    /* A pair of taps may share a single socket read. Preserve releases. */
    LanTrigger tx={0},rx={0};
    unsigned char taps[]={255,5,255,0};
    for (int i=0;i<4;i++) lan_trigger_push(&tx,taps[i]);
    for (int i=0;i<4;i++) lan_trigger_push(&rx,lan_trigger_read(&tx,100,0));
    for (int i=0;i<8;i++) assert(lan_trigger_read(&rx,100+i*10,20)==taps[i/2]);
    assert(!lan_trigger_read(&rx,200,20));
    lan_trigger_push(&rx,255);
    lan_trigger_push(&rx,0);
    assert(lan_trigger_read(&rx,300,20)==255);
    assert(lan_trigger_read(&rx,332,20)==255);
    assert(lan_trigger_read(&rx,347,20)==0);
    /* Crosshair moves after the press but before the send deadline.
     * A second tap and both releases then arrive in the same host frame. */
    LanTrigger sender={0},server={0};
    float pitch,yaw;
    for (int k=1;k<=2;k++) {
        sender.sight=(LanSight){.01f*k,.04f*k,100};
        lan_trigger_push(&sender,255);
        sender.sight=(LanSight){.25f,.75f,110};
        lan_trigger_push(&sender,0);
        assert(lan_trigger_read(&sender,140,0)==255);
        assert(lan_take_press(&sender,140,&pitch,&yaw));
        assert(pitch==.01f*k && yaw==.04f*k);
        server.sight=(LanSight){pitch,yaw,500};
        lan_trigger_push(&server,255);
        lan_trigger_push(&server,lan_trigger_read(&sender,140,0));
    }
    server.sight=(LanSight){.5f,.6f,501};
    for (int k=1;k<=2;k++) {
        uint32_t now=500+80*k;
        assert(lan_remote_fire(&server,now)==255);
        assert(lan_remote_fire(&server,now+16)==255);
        assert(lan_remote_fire(&server,now+32)==255);
        assert(!lan_remote_fire(&server,now+48));
        assert(lan_take_press(&server,now+50,&pitch,&yaw));
        assert(pitch==.01f*k && yaw==.04f*k);
        assert(!lan_take_press(&server,now+51,&pitch,&yaw));
    }
    lan_trigger_push(&server,255);
    assert(lan_remote_fire(&server,900)==255);
    assert(!lan_take_press(&server,1101,&pitch,&yaw));
    memset(&m,0,sizeof m);
    float pos[3]={0}, target[3]={.3f,0,0};
    lan_record(&m,100,pos);
    assert(lan_correction(&m,pos,target,300,100,1,0,1)==1);
    assert(pos[0]==0);
    lan_smooth(&m,pos,311);
    assert(pos[0]>0 && pos[0]<.02f);
    float first=pos[0];
    lan_smooth(&m,pos,333);
    assert(fabsf(pos[0]-3*first)<.0001f && !m.remaining);
    assert(m.samples[0].xyz[0]==pos[0]);
    /* A death cancels queued smoothing. Ignore the old ack even if the
     * new spawn is close enough to look like ordinary movement. */
    float spawn[3]={.8f,.2f,.5f};
    lan_record(&m,400,pos);
    m.remaining=20;
    m.pending[0]=1;
    assert(!lan_live_pose(&m,pos,spawn,500,400,1,0,1,0));
    assert(!m.count && !m.remaining && !m.spawned);
    assert(lan_live_pose(&m,pos,spawn,550,400,1,0,1,1)==2);
    assert(!memcmp(pos,spawn,sizeof pos));
    /* Reproduce a cross-map respawn that the guest resolved as a
     * launch into the air between two snapshots. */
    pos[2]=143;
    m.teleported=0;
    assert(lan_live_pose(&m,pos,spawn,566,400,1,0,1,1)==2 && m.teleported);
    assert(!memcmp(pos,spawn,sizeof pos));
    pos[0]+=.1f;
    assert(!lan_live_pose(&m,pos,spawn,600,400,1,0,1,1));
    assert(!m.remaining);
    /* A small remote step must converge even at a low render rate. */
    for (int i=0;i<12;i++) {
        uint32_t t=700+120*i;
        lan_live_pose(&m,pos,spawn,t,0,0,0,1,1);
        lan_smooth(&m,pos,t+120);
    }
    assert(fabsf(pos[0]-spawn[0])<.002f);
    LanTrigger remote={0};
    lan_trigger_push(&remote,255);
    assert(lan_remote_fire(&remote,100)==255);
    lan_trigger_push(&remote,255);
    assert(lan_remote_fire(&remote,133)==255);
    /* A delayed third sample must not manufacture a release. */
    assert(lan_remote_fire(&remote,170)==255);
    lan_trigger_push(&remote,0);
    assert(!lan_remote_fire(&remote,250));
    for (unsigned i=0;i<5;i++) {
        lan_trigger_push(&remote,255);
        assert(lan_remote_fire(&remote,300+i*33)==255);
    }
    assert(lan_remote_fire(&remote,500)==255);
    LanTrigger serial={0};
    lan_trigger_snapshot(&serial,0,254);
    lan_trigger_snapshot(&serial,0,0); /* two whole taps overtaken, with wrap */
    lan_trigger_snapshot(&serial,0,0);
    assert(lan_remote_fire(&serial,100)==255);
    assert(lan_remote_fire(&serial,116)==255);
    assert(!lan_remote_fire(&serial,122));
    assert(lan_remote_fire(&serial,144)==255);
    assert(lan_remote_fire(&serial,160)==255);
    assert(!lan_remote_fire(&serial,166));
    assert(!serial.count);
    lan_trigger_snapshot(&serial,51,1);
    assert(lan_remote_fire(&serial,188)==255);
    assert(lan_remote_fire(&serial,204)==255);
    lan_trigger_snapshot(&serial,29,1);
    assert(lan_remote_fire(&serial,210)==255);
    lan_trigger_snapshot(&serial,0,1);
    assert(!lan_remote_fire(&serial,232));

    memset(&m,0,sizeof m);
    float here[3]={1,0,0}, late[3]={.75f,0,0};
    m.spawned=1;
    lan_moving(&m,1,50);
    lan_record(&m,100,here);
    /* A small late sample no longer starts a correction. A larger
     * disagreement does, and release must cancel that pending motion. */
    assert(!lan_live_pose(&m,here,late,130,100,1,0,1,1));
    float blocked[3]={-.2f,0,0};
    assert(!lan_live_pose(&m,here,blocked,135,100,1,0,1,1));
    lan_record(&m,136,here);
    assert(lan_live_pose(&m,here,blocked,140,136,1,0,1,1));
    lan_moving(&m,0,141);
    lan_smooth(&m,here,180);
    assert(here[0]==1);
    assert(!lan_live_pose(&m,here,late,200,100,1,0,1,1));
    lan_record(&m,230,here);
    assert(lan_live_pose(&m,here,late,250,230,1,0,1,1));
    lan_smooth(&m,here,300);
    assert(here[0]<1.f && here[0]>.75f);
    assert(lan_display_rtt(200,240)==210);
    assert(lan_display_rtt(200,160)==190);
    assert(lan_display_rtt(100,500)==300);
    LanPacing burst={0};
    lan_observe(&burst,200,165,1);
    lan_observe(&burst,200,33,5);
    lan_observe(&burst,200,66,2);
    assert(burst.spacing==33 && lan_window(&burst)==16);
    LanPacing pace={0};
    lan_observe(&pace,200,33,1);
    assert(lan_window(&pace)==14);
    for (int i=0;i<40;i++) lan_observe(&pace,2600,95,1);
    /* A slow burst must not starve the next round trip. */
    assert(lan_window(&pace)==16);
    LanPacing slow={0};
    lan_observe(&slow,600,33,1);
    assert(lan_window(&slow)==38);
    lan_observe(&slow,40,33,1);
    for (int i=0;i<50;i++) lan_observe(&slow,300,33,1);
    assert(lan_window(&slow)>=21 && lan_window(&slow)<=25);
    puts("Burst trigger edges and 200 ms correction pacing passed");
    puts("Motion: delayed turns, dropped frames, wrap, convergence and teleport passed");
}
