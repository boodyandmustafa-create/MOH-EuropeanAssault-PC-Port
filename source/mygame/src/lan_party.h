#pragma once
#include "lan_auth.h"
#define PARTY_PORT (LAN_PORT+2)
#define PARTY_MAX 4
typedef struct {
    float pose[5],health,limit;
    uint32_t ammo,weapon;
} PartyActor;

typedef struct {
    uint32_t step,stamp;
    unsigned char pad[18],screen,count,vote,action;
    PartyActor actors[PARTY_MAX];
} PartyInput;

typedef struct {
    char names[PARTY_MAX][16];
    unsigned char count,seat;
} PartyRoster;

typedef struct {
    PartyInput input[PARTY_MAX];
    unsigned char connected,leader,elapsed;
} PartyStep;

static int party_io(SOCKET s,void *buf,int bytes,int writing)
{
    char *p=buf;
    while (bytes>0) {
        int n=writing ? send(s,p,bytes,0) : recv(s,p,bytes,0);
        if (n<=0) return 0;
        p+=n;
        bytes-=n;
    }
    return 1;
}

static int party_auth(SOCKET s,int server,const char *name,const char *password,char *peer_name)
{
    char a[HELLO_BYTES],b[HELLO_BYTES],proof[PROOF_BYTES];
    if (!lan_hello(a,server?'S':'P',name) ||
        !party_io(s,a,sizeof a,1) || !party_io(s,b,sizeof b,0) ||
        memcmp(b,LAN_PREFIX,7) || b[7]!=(server?'P':'S') ||
        !lan_proof(proof,a,b,password) || !party_io(s,proof,sizeof proof,1) ||
        !party_io(s,proof,sizeof proof,0) || !lan_verify(proof,b,a,password)) return 0;
    memcpy(peer_name,b+8,15);
    peer_name[15]=0;
    for (int i=0;peer_name[i];i++)
        if (!strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_",peer_name[i]))
            peer_name[i]='_';
    return 1;
}
