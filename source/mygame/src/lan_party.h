#pragma once
#include "lan_contact.h"
#include "lan_impact.h"
#include "lan_auth.h"
#include "lan_enet.h"
#include "lan_scores.h"
#define PARTY_PORT (LAN_PORT+2)
#define SIM_PORT (PARTY_PORT+2)
#define PARTY_MAX 4

/* Shared only by the menu and its child process. No network client can
 * request an early start. The server owns admission and the final count. */
typedef struct { volatile LONG occupied, start; char name[16]; } LanLobby;
static inline LanLobby *lan_lobby_map(const char *event, HANDLE *owner)
{
    char key[96];
    snprintf(key,sizeof key,"%s_lobby",event);
    HANDLE h=owner ? CreateFileMappingA(INVALID_HANDLE_VALUE,NULL,PAGE_READWRITE,0,sizeof(LanLobby),key)
                    : OpenFileMappingA(FILE_MAP_WRITE,FALSE,key);
    if (!h) return NULL;
    LanLobby *l=MapViewOfFile(h,FILE_MAP_WRITE,0,0,sizeof(LanLobby));
    if (owner && l) *owner=h;
    else CloseHandle(h);
    return l;
}
/* Stream clients can miss snapshots. Lockstep clients require exact replay. */
enum { FLIGHTS=4, PARTY_STREAM=128 };
typedef struct { uint32_t kind; float pos[3], life; } Flight;
typedef struct {
    float pose[5],health,limit;
    uint32_t ammo,weapon;
} PartyActor;

typedef struct {
    uint32_t step,stamp;
    unsigned char pad[18],screen,count,vote,action,ballot;
    /* Fire press and release in the same update. */
    unsigned char timing;
    uint32_t latency;
    float pitch,yaw;
    LanShotView view;
    uint32_t launches[LAN_LAUNCH_BATCH];
    LanImpact hits[2];
    uint32_t equipped; /* held inventory definition, independent of ballistics */
    uint32_t movement_life; /* deaths + 1 after accepting a live spawn */
} PartyControl;
_Static_assert(sizeof(PartyControl)==180,"party input wire layout");

typedef struct {
    uint32_t captured_ms;
    PartyActor actors[PARTY_MAX];
    Flight flights[FLIGHTS];
    LanScores scores;
} PartyWorld;

typedef struct {
    PartyControl control;
    PartyWorld world;
} PartyInput;

typedef struct {
    char names[PARTY_MAX][16];
    unsigned char count,seat,simulation;
    unsigned char ticket[16];
} PartyRoster;

typedef struct {
    unsigned char ticket[16];
    uint32_t step;
} PartyResume;

typedef struct {
    PartyControl input[PARTY_MAX];
    uint32_t owned; /* bits for validated owner positions in world */
    PartyWorld world;
    uint32_t deaths[PARTY_MAX];
    unsigned char connected,leader,elapsed,world_screen,world_count;
} PartyStep;
_Static_assert(sizeof(PartyStep)<1200,"Keep the combined frame below common MTUs");

/* A TCP read can stop in the middle of the next tick. Publish only
 * complete steps, including when several arrive in one render frame. */
typedef struct { PartyStep partial; int have; } PartyReader;
static inline int party_read_step(SOCKET s,PartyReader *reader,PartyStep *complete)
{
    while (reader->have<(int)sizeof *complete) {
        int n=lan_read(s,(char*)&reader->partial+reader->have,
                       (int)sizeof *complete-reader->have,0);
        if (n<0 && WSAGetLastError()==WSAEWOULDBLOCK) return 0;
        if (n<=0) return -1;
        reader->have+=n;
    }
    *complete=reader->partial;
    reader->have=0;
    return 1;
}

static int party_io(SOCKET s,void *buf,int bytes,int writing)
{
    char *p=buf;
    while (bytes>0) {
        int n=writing ? lan_write(s,p,bytes) : lan_read(s,p,bytes,INFINITE);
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
