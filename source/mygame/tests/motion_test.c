#include "lan_motion.h"
#include <assert.h>
#include <stdio.h>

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

int main(void)
{
    /* A packet describes elapsed movement since the preceding command.
     * A late turn, reversal or stop must never rewrite this history. */
    LanDrive turns={0};
    lan_drive_receive(&turns,30000,0,LAN_TIMED,10);
    assert(!lan_drive_read(&turns));
    lan_drive_receive(&turns,0,30000,LAN_TIMED|3,11);
    lan_drive_receive(&turns,0,-30000,LAN_TIMED|2,12);
    lan_drive_receive(&turns,0,0,LAN_TIMED|4,13);
    for (int i=0;i<9;i++) {
        assert(lan_drive_applied(&turns,13)==(i<3 ? 10 : i<5 ? 11 : 12));
        assert(lan_drive_read(&turns));
        assert(turns.x==(i<3 ? 30000 : 0));
        assert(turns.y==(i<3 ? 0 : i<5 ? 30000 : -30000));
        lan_drive_tick(&turns,1);
    }
    assert(!lan_drive_read(&turns));
    /* A late observer update is not a teleport. */
    LanMotion observer={.spawned=1};
    float seen[3]={0},past[3]={2.3f,0,0};
    assert(lan_live_pose(&observer,seen,past,200,0,0,0,1,1)==1);
    assert(!observer.teleported && seen[0]==0);
    lan_smooth(&observer,seen,217);
    assert(seen[0]>0 && seen[0]<.22f);
    test_walking_reconciliation();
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
    /* Deliver the same ten ticks of movement normally and in two bursts.
     * The actual number of active controller frames should agree. */
    for (int burst=0;burst<2;burst++) {
        LanDrive d={0};
        int frames=0;
        for (int f=0;f<25;f++) {
            lan_drive_tick(&d,1);
            if (!f) lan_drive_receive(&d,31000,0,LAN_TIMED,14);
            if (burst && f==7)
                for (int i=0;i<4;i++) lan_drive_receive(&d,31000,0,LAN_TIMED|2,15);
            if (!burst && f && f<10 && !(f%2))
                lan_drive_receive(&d,31000,0,LAN_TIMED|2,16);
            if (f==10) lan_drive_receive(&d,0,0,LAN_TIMED|2,17);
            if (lan_drive_read(&d)) ++frames;
        }
        assert(frames==10 && !d.advancing);
        lan_drive_receive(&d,0,0,0,18);
        assert(!d.timed);
    }
    /* A delayed batch covers 300 ms. Every commanded tick should
     * eventually reach the controller, with no extra tick on release. */
    LanDrive burst_drive={0};
    lan_drive_receive(&burst_drive,32000,0,LAN_TIMED,19);
    for (unsigned i=0;i<9;i++) lan_drive_receive(&burst_drive,32000,0,LAN_TIMED|2,20);
    lan_drive_receive(&burst_drive,0,0,LAN_TIMED,21);
    for (unsigned i=0;i<18;i++) {
        assert(lan_drive_read(&burst_drive));
        lan_drive_tick(&burst_drive,1);
    }
    assert(!lan_drive_read(&burst_drive));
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
    assert(lan_live_pose(&m,here,late,140,100,1,0,1,1));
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
    assert(burst.spacing==33 && lan_window(&burst)==8);
    LanPacing pace={0};
    lan_observe(&pace,200,33,1);
    assert(lan_window(&pace)==8);
    for (int i=0;i<40;i++) lan_observe(&pace,2600,95,1);
    assert(lan_window(&pace)<=4);
    LanPacing slow={0};
    lan_observe(&slow,600,33,1);
    assert(lan_window(&slow)==20);
    lan_observe(&slow,40,33,1);
    for (int i=0;i<50;i++) lan_observe(&slow,300,33,1);
    assert(lan_window(&slow)>=10 && lan_window(&slow)<=12);
    puts("Burst trigger edges and 200 ms correction pacing passed");
    puts("Motion: delayed turns, dropped frames, wrap, convergence and teleport passed");
}
