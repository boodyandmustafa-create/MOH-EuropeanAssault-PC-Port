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
    puts("Motion: delayed turns, dropped frames, wrap, convergence and teleport passed");
}
