#include "lan_motion.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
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
    assert(lan_trigger_read(&rx,367,20)==0);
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
    LanPacing pace={0};
    lan_observe(&pace,200,33,1);
    assert(lan_window(&pace)==8);
    for (int i=0;i<40;i++) lan_observe(&pace,2600,95,1);
    assert(lan_window(&pace)<=4);
    LanPacing slow={0};
    lan_observe(&slow,600,33,1);
    assert(lan_window(&slow)==20);
    puts("Burst trigger edges and 200 ms correction pacing passed");
    puts("Motion: delayed turns, dropped frames, wrap, convergence and teleport passed");
}
