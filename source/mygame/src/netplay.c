/* Two native simulations. Only the frame thread touches the socket.
 * Wire format: signature, big endian tick, Xbox pad and player transforms. */
#include "net_protocol.h"
#include <winsock2.h>
#include <bcrypt.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "input/xinput_xbox.h"
#include "lan_party.h"

extern DWORD (*xbox_network_input)(DWORD, XBOX_INPUT_STATE *);
extern DWORD xbox_InputPollLocal(DWORD, XBOX_INPUT_STATE *);
int netplay_active;
int netplay_player;
int netplay_view; /* 0 for shared screens, 1 for upper, 2 for lower */
static SOCKET peer = INVALID_SOCKET;
static unsigned slot;
static PartyRoster roster;
static unsigned leader;
int netplay_seats=2;
unsigned netplay_elapsed;
static int party;
int netplay_leaving;
static unsigned leave_age;
int netplay_transition;
static volatile LONG host_action;
static unsigned action_age;
static DWORD read_pad(DWORD port, XBOX_INPUT_STATE *state);
static uint32_t tick;
/* Only retain locally observed players between the look update and the
 * next frame boundary. The network carries values, never guest pointers.
 * Reorder the look updates by the local controller table each frame. */
typedef struct {
    volatile float *xyz, *pitch, *yaw, *health, *maximum;
    volatile uint32_t *ammo;
    uint32_t weapon;
} Player;
typedef struct { float health, maximum; uint32_t ammo, weapon; } Stats;
static Player *current;
static Player players[4];
static unsigned count, corrections, mismatches;

void netplay_track(volatile float *xyz, volatile float *pitch, volatile float *yaw)
{
    for (unsigned i=0; i<count; ++i)
        if (players[i].xyz == xyz) { current = &players[i]; return; }
    current = NULL;
    if (count < netplay_seats) {
        current = &players[count];
        players[count].xyz = xyz;
        players[count].pitch = pitch;
        players[count].yaw = yaw;
        ++count;
    }
}

/* The USA game normally processes controller 2 first. Match by player
 * object before serializing so both peers use controller order on the wire. */
void netplay_order(volatile float *host_xyz, volatile float *join_xyz)
{
    if (count==2 && players[1].xyz==host_xyz && players[0].xyz==join_xyz) {
        Player temp=players[0];
        players[0]=players[1];
        players[1]=temp;
    }
}

void netplay_order_four(volatile float **xyz)
{
    if (count!=4) return;
    for (unsigned i=0;i<4;i++) for (unsigned j=i;j<4;j++)
        if (players[j].xyz==xyz[i]) {
            Player temp=players[i]; players[i]=players[j]; players[j]=temp;
            break;
        }
}

void netplay_stats(volatile float *health, volatile float *maximum,
                   volatile uint32_t *ammo, uint32_t weapon)
{
    if (!current) return;
    current->health = health;
    current->maximum = maximum;
    current->ammo = ammo;
    current->weapon = weapon;
}

static SRWLOCK lock = SRWLOCK_INIT;
static XBOX_INPUT_STATE pads[4];


enum Screen { OTHER, SEATS, SETTINGS, LOBBY, ROUND, RESULTS, PAUSE };
static enum Screen stage;
static unsigned age, ready, previous, confirm, consecutive, quiet, cancel_mask;
static DWORD ping_ms, last_rx, last_ping;
static int async_match, local_paused;
static volatile LONG leave_requested, show_score;
void (*netplay_pause)(void);
void (*netplay_notice)(const char *);
static char remote_name[16]="Player 2", local_name[16];
static char status[96];
static unsigned deaths[4], was_alive[4];
static float confirmed_hp[4];
static unsigned pending_death;

/* Only dispatch a falling edge for a live local controller. The game owns
 * the actor and its native death and respawn state machine. */
int netplay_take_death(unsigned seat,volatile float *health)
{
    if (!netplay_active || !async_match || seat>=netplay_seats || !(pending_death & (1u<<seat)) ||
        players[seat].health!=health) return 0;
    pending_death &= ~(1u<<seat);
    return *health>0;
}

/* The guest health setter also decides whether an impact can be lethal.
 * Suppress speculative damage on the client while the host says alive.
 * Keep native respawn initialization and combat callbacks intact. */
float netplay_damage(unsigned seat,float before,float proposed)
{
    if (netplay_active && slot!=leader && async_match && seat<netplay_seats && before>0 &&
        proposed<before && confirmed_hp[seat]>0 && confirmed_hp[seat]<=100)
        return confirmed_hp[seat];
    return proposed;
}
static int had_round;
static XBOX_GAMEPAD history[2];
static DWORD remote_stamp;
static unsigned char remote_stage;
static int start_match;
static volatile LONG vote_key;
static unsigned vote,peer_vote, countdown;
static void notice(const char *msg) { if (netplay_notice) netplay_notice(msg); }

static void clean_name(char *out,const char *input)
{
    int j=0;
    for (; *input && j<15; input++) {
        unsigned char c=*input;
        if ((c>='A' && c<='Z') || (c>='a' && c<='z') ||
            (c>='0' && c<='9') || c=='-' || c=='_' || c==' ') out[j++]=c;
    }
    out[j]=0;
    if (!j) strcpy(out,"Player");
}

void netplay_name(char *out)
{
    char name[MAX_COMPUTERNAME_LENGTH+1]={0};
    DWORD size=sizeof name;
    const char *custom=getenv("MOHEA_NAME");
    memset(out,0,16);
    GetComputerNameA(name,&size);
    clean_name(out,custom && *custom ? custom : name);
}

void netplay_remote_name(const char *name) { clean_name(remote_name,name); }

const char *netplay_label(const char *key)
{
    if (!strcmp(key,"LANPeer")) {
        if (!netplay_active) return "Disconnected";
        if (countdown) {
            snprintf(status,sizeof status,"Match begins in %u   /   Back to cancel",(countdown+59)/60);
            return status;
        }
        if (netplay_seats==4) {
            unsigned n=0;
            for (int i=0;i<4;i++) n+=(ready>>i)&1;
            snprintf(status,sizeof status,"%u / 4 ready   /   %s",n,
                n==4 ? (slot ? "Waiting for host" : "Confirm to start") :
                (ready & (1u<<slot)) ? "Back to change" : "Confirm when ready");
            return status;
        }
        const char *state=ready==3 ? (slot ? "Ready   /   Waiting for host" : "Both ready   /   Confirm to start")
            : ready & (1u<<slot) ? "Choosing   /   You are ready"
            : ready ? "Ready" : "Choosing";
        snprintf(status,sizeof status,"%s   /   %s   /   %lu ms",remote_name,state,(unsigned long)ping_ms);
        return status;
    }
    if (!strcmp(key,"LANPlayer")) return local_name;
    return NULL;
}

int netplay_key(unsigned vk)
{
    if (!netplay_active) return 0;
    if (vk==VK_F7 && netplay_view) {
        InterlockedExchange(&vote_key,1);
        return 1;
    }
    if (slot==leader && netplay_view && (vk==VK_F8 || vk==VK_F9)) {
        InterlockedExchange(&host_action,vk==VK_F8 ? 1 : 2);
        return 1;
    }
    if (vk==VK_TAB && netplay_view) { InterlockedExchange(&show_score,1); return 1; }
    if (vk==VK_F10) { InterlockedExchange(&leave_requested,1); return 1; }
    return 0;
}

void netplay_screen(const char *name)
{
    if (!netplay_active) return;
    enum Screen next;
    if (!strncmp(name,"mp_creategame",13)) next=SETTINGS;
    else if (!strcmp(name,"mp_4photseat")) next=SEATS;
    else if (!strcmp(name,"mp_offlinemain_lobby")) next=LOBBY;
    else if (!strcmp(name,"mp_rounddescription")) next=ROUND;
    else if (!strcmp(name,"mp_stats")) next=RESULTS;
    else if (!strcmp(name,"mp_pause")) next=PAUSE;
    else if (!strcmp(name,"title") && !had_round) next=OTHER;
    else return;
    if (next==stage) return;
    fprintf(stderr,"[NET] screen %s\n",name);
    stage=next;
    age=ready=previous=confirm=start_match=cancel_mask=0;
    countdown=0;
    if (stage==ROUND) {
        vote=peer_vote=vote_key=0;
        had_round=1;
        memset(confirmed_hp,0,sizeof confirmed_hp);
        memset(deaths,0,sizeof deaths);
        memset(was_alive,0,sizeof was_alive);
    }
}

static void lobby_input(void)
{
    XBOX_GAMEPAD *a=&pads[0].Gamepad, *b=&pads[1].Gamepad;
    if (stage==SEATS) {
        /* Join and confirm using the game's existing player setup callbacks. */
        if (netplay_seats==4) {
            memset(pads,0,sizeof pads);
            /* Register every seat before anyone can trigger AreAllPlayersReady. */
            if (age>=90 && age<540 && age%30<8)
                pads[(1+(age-90)/30)%4].Gamepad.bAnalogButtons[0]=255;
            return;
        }
        if (age<460) {
            memset(a,0,sizeof *a);
            memset(b,0,sizeof *b);
            if (age>=90 && age%30<6) {
                if (age<180 || age>=270) a->bAnalogButtons[0]=255;
                else b->bAnalogButtons[0]=255;
            }
        }
    } else if (stage==LOBBY) {
        unsigned down=0,back=0;
        for (int i=0;i<netplay_seats;i++) {
            if (pads[i].Gamepad.bAnalogButtons[0]>32) down|=1u<<i;
            if (pads[i].Gamepad.bAnalogButtons[1]>32) back|=1u<<i;
        }
        unsigned edge=down & ~previous;
        previous=down;
        if (age<40) edge=0;
        if (ready==((1u<<netplay_seats)-1) && (edge&1) && !back)
            if (!countdown) countdown=180;
        if (back) countdown=0;
        if (countdown && !--countdown) start_match=1;
        ready |= edge;
        for (unsigned i=0;i<netplay_seats;i++) {
            XBOX_GAMEPAD *pad=&pads[i].Gamepad;
            if (pad->bAnalogButtons[1]<=32) cancel_mask &= ~(1u<<i);
            if (cancel_mask & (1u<<i)) pad->bAnalogButtons[1]=0;
            if (ready & (1u<<i)) {
                if (!start_match && pad->bAnalogButtons[1]>32) {
                    ready &= ~(1u<<i);
                    cancel_mask |= 1u<<i;
                }
                memset(pad,0,sizeof *pad);
            }
            pad->bAnalogButtons[0]=0;
        }
        if (start_match) {
            unsigned index=confirm/18;
            if (index<netplay_seats && confirm%18<7)
                pads[(index+1)%netplay_seats].Gamepad.bAnalogButtons[0]=255;
            if (++confirm>180) ready=start_match=confirm=0;
        }
    }
}

/* Match active five-second grenade projectiles by definition, remaining
 * life and nearby trajectory. Never retain guest pointers between ticks. */
typedef struct { uint32_t kind; float pos[3], life; } Flight;
enum { FLIGHTS=4, HEADER=132, PACKET=HEADER+FLIGHTS*sizeof(Flight) };
static Flight flights[FLIGHTS];
static unsigned used;
static DWORD flight_stamp;

void netplay_grenade(uint32_t kind, volatile float *pos, volatile float *life)
{
    if (party || !netplay_active || !async_match || !kind) return;
    if (!slot) {
        if (used==FLIGHTS) return;
        Flight *f=&flights[used++];
        if (getenv("MOHEA_TRACE") && tick%15==0)
            fprintf(stderr,"[NET] grenade %08x life %.2f pos %.2f %.2f %.2f\n",kind,*life,pos[0],pos[1],pos[2]);
        f->kind=kind;
        f->life=*life;
        for (int j=0;j<3;j++) f->pos[j]=pos[j];
        return;
    }
    if (GetTickCount()-flight_stamp>200) return;
    Flight *nearest=NULL;
    float best=64;
    for (unsigned i=0;i<FLIGHTS;i++) {
        Flight *f=&flights[i];
        if (f->kind!=kind || !(f->life>0 && f->life<=400 && fabsf(f->life-*life)<60)) continue;
        float d=0;
        for (int j=0;j<3;j++) {
            float delta=f->pos[j]-pos[j];
            d+=delta*delta;
        }
        if (d<best) { nearest=f; best=d; }
    }
    if (!nearest) return;
    for (int j=0;j<3;j++) {
        pos[j]=nearest->pos[j];
    }
    if (getenv("MOHEA_TRACE") && tick%3==0)
        fprintf(stderr,"[NET] corrected grenade %08x life %.2f\n",kind,nearest->life);
    *life=nearest->life;
    nearest->kind=0;
}

static char sendbuf[PACKET], recvbuf[PACKET], latest[PACKET];
static unsigned tx,rx;
static uint32_t last_sequence;
static int have_latest;
/* Direct sessions reuse the TCP endpoints on UDP. Authenticate the source
 * with a per-session nonce exchanged over TCP before the first round. */
static SOCKET motion=INVALID_SOCKET;
static unsigned char local_nonce[16], remote_nonce[16];
static DWORD last_udp, last_sync;
static int udp_live;
static void close_motion(void)
{
    if (motion!=INVALID_SOCKET) closesocket(motion);
    motion=INVALID_SOCKET;
    last_udp=last_sync=udp_live=0;
    memset(local_nonce,0,sizeof local_nonce);
}

static void open_motion(void)
{
    struct sockaddr_in local={0}, remote={0};
    int size=sizeof local;
    u_long on=1;
    close_motion();
    if (party || getenv("MOHEA_TCP_ONLY") || getenv("MOHEA_RELAY")) return;
    if (getsockname(peer,(struct sockaddr*)&local,&size) ||
        getpeername(peer,(struct sockaddr*)&remote,&size)) return;
    motion=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if (motion==INVALID_SOCKET || bind(motion,(struct sockaddr*)&local,sizeof local) ||
        connect(motion,(struct sockaddr*)&remote,sizeof remote) ||
        ioctlsocket(motion,FIONBIO,&on) ||
        BCryptGenRandom(NULL,local_nonce,sizeof local_nonce,BCRYPT_USE_SYSTEM_PREFERRED_RNG))
        close_motion();
}

static uint32_t packet_id(const char *buf)
{
    uint32_t id;
    memcpy(&id,buf+4,4);
    return ntohl(id);
}

static void detach(const char *reason)
{
    fprintf(stderr,"[NET] %s at tick %u\n",reason,tick);
    close_motion();
    if (peer!=INVALID_SOCKET) {
        closesocket(peer);
        peer=INVALID_SOCKET;
        WSACleanup();
    }
    if (netplay_notice) netplay_notice(reason);
    netplay_transition=0;
    netplay_leaving=netplay_notice && async_match && stage==ROUND && netplay_view;
    leave_age=0;
    netplay_active=netplay_view=netplay_player=0;
    xbox_network_input=NULL;
    count=0;
    current=NULL;
    _putenv("MOHEA_NET=");

}

/* Use Start only until the original pause movie is loaded. Its LAN exit
 * variant runs levelQuitLevel. Release both virtual ports on timeout too. */
void netplay_exit_frame(void)
{
    if (!netplay_leaving) return;
    if (++leave_age>=180 || netplay_leaving==2) {
        xbox_network_input=NULL;
        netplay_leaving=0;
        return;
    }
    AcquireSRWLockExclusive(&lock);
    memset(pads,0,sizeof pads);
    if (leave_age%45>=12 && leave_age%45<20) pads[0].Gamepad.wButtons=16;
    pads[0].dwPacketNumber=pads[1].dwPacketNumber=++tick;
    ReleaseSRWLockExclusive(&lock);
    xbox_network_input=read_pad;
}

static int receive_packet(char *in)
{
    uint32_t seq,echo;
    memcpy(&seq,in+4,4);
    seq=ntohl(seq);
    if (memcmp(in,"MEA",3) || in[3]!=LAN_VERSION || (unsigned char)in[26]>2 || seq<=last_sequence ||
        (!async_match && seq!=last_sequence+1) || (unsigned char)in[99]>PAUSE) return 0;
    last_sequence=seq;
    last_rx=GetTickCount();
    memcpy(&remote_stamp,in+100,4);
    memcpy(&echo,in+104,4);
    if (echo && last_rx-echo<10000 && last_rx-last_ping>=250) {
        ping_ms=last_rx-echo;
        last_ping=last_rx;
    }
    remote_stage=(unsigned char)in[99];
    return 1;
}

static int exact(char *p,int size,int writing)
{
    while (size) {
        int n=writing ? send(peer,p,size,0) : recv(peer,p,size,0);
        if (n<=0) return 0;
        p+=n; size-=n;
    }
    return 1;
}

/* Menus exchange every action. During matches the host and client advance
 * independently. Bound each direction to one partially transferred snapshot
 * and consume the newest complete state. Never mix bytes from two updates. */
static int exchange(char *out,char *in)
{
    DWORD now=GetTickCount();
    memcpy(out+100,&now,4);
    memcpy(out+104,&remote_stamp,4);
    memcpy(out+112,local_nonce,16);
    out[128]=motion!=INVALID_SOCKET;
    out[129]=(char)vote;
    if (!async_match) {
        if (!exact(out,PACKET,1) || !exact(in,PACKET,0) || !receive_packet(in)) return 0;
        if (!in[128]) close_motion();
        memcpy(remote_nonce,in+112,16);
        return 1;
    }
    /* Lifecycle markers only travel on the ordered channel. Keep sending
     * TCP until bidirectional UDP is confirmed, and resume it on loss. */
    out[130]=udp_live && now-last_udp<300;
    if (motion!=INVALID_SOCKET && !out[108]) send(motion,out,PACKET,0);
    int reliable=out[108] || !out[130] || !latest[130] || now-last_sync>=120 ||
        memcmp(sendbuf+109,out+109,3) || sendbuf[129]!=out[129] ||
        memcmp(sendbuf+8,out+8,10) || memcmp(sendbuf+67,out+67,32);
    int n;
    if (!tx && reliable) {
        memcpy(sendbuf,out,PACKET);
        tx=PACKET;
        last_sync=now;
    }
    if (tx) {
        n=send(peer,sendbuf+PACKET-tx,tx,0);
        if (n>0) tx-=n;
        else if (n==0 || WSAGetLastError()!=WSAEWOULDBLOCK) return 0;
    }
    XBOX_GAMEPAD taps={0};
    int fresh=0;
    for (unsigned j=0;j<64;j++) {
        n=recv(peer,recvbuf+rx,PACKET-rx,0);
        if (n<0 && WSAGetLastError()==WSAEWOULDBLOCK) break;
        if (n<=0) return 0;
        rx+=n;
        if (rx!=PACKET) continue;
        rx=0;
        if (packet_id(recvbuf)<=last_sequence) continue;
        if (!receive_packet(recvbuf)) return 0;
        memcpy(latest,recvbuf,PACKET);
        XBOX_GAMEPAD pad;
        memcpy(&pad,latest+8,18);
        taps.wButtons |= pad.wButtons;
        for (int k=0;k<8;k++) if (pad.bAnalogButtons[k]>taps.bAnalogButtons[k])
            taps.bAnalogButtons[k]=pad.bAnalogButtons[k];
        fresh=have_latest=1;
        if (latest[108]) break;
    }
    if (motion!=INVALID_SOCKET && !latest[108] && !out[108]) {
        char packet[PACKET];
        for (unsigned j=0;j<64;j++) {
            n=recv(motion,packet,PACKET,0);
            if (n<0) break;
            if (n!=PACKET || packet[108] || packet[99]!=ROUND ||
                memcmp(packet+112,remote_nonce,16)) continue;
            if (!udp_live) fprintf(stderr,"[NET] UDP gameplay connected\n");
            udp_live=1;
            last_udp=GetTickCount();
            if (packet_id(packet)<=last_sequence || !receive_packet(packet)) continue;
            memcpy(latest,packet,PACKET);
            XBOX_GAMEPAD pad;
            memcpy(&pad,packet+8,18);
            taps.wButtons|=pad.wButtons;
            for (int k=0;k<8;k++) if (pad.bAnalogButtons[k]>taps.bAnalogButtons[k])
                taps.bAnalogButtons[k]=pad.bAnalogButtons[k];
            fresh=have_latest=1;
        }
    }
    if (GetTickCount()-last_rx>12000) return 0;
    if (!have_latest) return 2;
    memcpy(in,latest,PACKET);
    if (fresh) memcpy(in+8,&taps,10);
    if (latest[108] || out[108]) {
        /* End-of-round barrier: drain earlier snapshots before menu input. */
        u_long mode=0;
        if (ioctlsocket(peer,FIONBIO,&mode)) return 0;
        if (tx && !exact(sendbuf+PACKET-tx,tx,1)) return 0;
        if (!sendbuf[108]) {
            out[108]=1;
            uint32_t marker=htonl(++tick);
            memcpy(out+4,&marker,4);
            if (!exact(out,PACKET,1)) return 0;
        }
        while (!in[108]) {
            if (!exact(recvbuf+rx,PACKET-rx,0)) return 0;
            rx=0;
            if (packet_id(recvbuf)<=last_sequence) continue;
            if (!receive_packet(recvbuf)) return 0;
            memcpy(in,recvbuf,PACKET);
        }
        int action=slot ? in[111] : out[111];
        if (action==1 || action==2) {
            netplay_transition=action;
            action_age=0;
            fprintf(stderr,"[NET] host requested %s\n",action==1 ? "rematch" : "map selection");
        }
        udp_live=0;
        tx=rx=async_match=have_latest=consecutive=quiet=0;
        memset(in+8,0,18);
        return 2;
    }
    return fresh ? 1 : 2;
}
static void fail(const char *what)
{
    fprintf(stderr, "[NET] %s at tick %u (Winsock %d)\n", what, tick, WSAGetLastError());
    fflush(stderr);
    exit(2);
}

static void shutdown_net(void)
{
    close_motion();
    if (peer != INVALID_SOCKET) { closesocket(peer); peer=INVALID_SOCKET; WSACleanup(); }
}

static DWORD read_pad(DWORD port, XBOX_INPUT_STATE *state)
{
    if (!state || port >= netplay_seats) return ERROR_DEVICE_NOT_CONNECTED;
    AcquireSRWLockShared(&lock);
    *state = pads[port];
    ReleaseSRWLockShared(&lock);
    return ERROR_SUCCESS;
}

static void activate_peer(void)
{
    DWORD timeout = 30000;
    int yes = 1;
    if (setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, (char *)&yes, sizeof yes) ||
        setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, sizeof timeout) ||
        setsockopt(peer, SOL_SOCKET, SO_SNDTIMEO, (char *)&timeout, sizeof timeout))
        fail("socket options");
    open_motion();
    netplay_leaving=0;
    tick=last_sequence=tx=rx=consecutive=quiet=age=ready=previous=confirm=0;
    last_rx=GetTickCount();
    remote_stamp=ping_ms=mismatches=corrections=count=0;
    have_latest=async_match=had_round=start_match=local_paused=0;
    stage=OTHER;
    leave_requested=host_action=netplay_transition=show_score=0;
    memset(history,0,sizeof history);
    memset(pads,0,sizeof pads);
    netplay_name(local_name);
    xbox_network_input = read_pad;
    netplay_player = slot+1;
    netplay_active = 1;
    fprintf(stderr, "[NET] connected as player %u\n", slot+1);
}

void netplay_attach(SOCKET connected, int host)
{
    /* The menu transfers its socket and Winsock reference on the frame thread. */
    party=leader=0;
    netplay_elapsed=0;
    netplay_seats=2;
    peer = connected;
    slot = !host;
    _putenv("MOHEA_NET=session");
    atexit(shutdown_net);
    activate_peer();
}

int netplay_attach_party(SOCKET connected,const PartyRoster *members)
{
    if ((members->count!=2 && members->count!=4) || members->seat>=members->count) return 0;
    roster=*members;
    for (unsigned i=0;i<roster.count;i++) roster.names[i][15]=0;
    slot=roster.seat;
    party=1;
    leader=0;
    netplay_seats=roster.count;
    peer=connected;
    netplay_remote_name(roster.names[!slot]);
    _putenv("MOHEA_NET=session");
    atexit(shutdown_net);
    activate_peer();
    return 1;
}

void netplay_start(void)
{
    const char *mode = getenv("MOHEA_NET");
    WSADATA wsa;
    struct sockaddr_in addr = {0};
    if (!mode || !*mode) return;
    party=!strncmp(mode,"server:",7);
    if (party) mode+=7;
    slot = party || strcmp(mode, "host") != 0;
    if (WSAStartup(MAKEWORD(2,2), &wsa)) fail("WSAStartup");
    atexit(shutdown_net);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(party ? PARTY_PORT : LAN_PORT);
    peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (peer == INVALID_SOCKET) fail("socket");
    if (!slot) {
        addr.sin_addr.s_addr=htonl(LAN_BIND);
        SOCKET listener = peer;
        fd_set ready;
        struct timeval limit = {90,0};
        if (bind(listener, (struct sockaddr *)&addr, sizeof addr) || listen(listener, 1))
            fail("cannot listen on TCP 27960");
        fprintf(stderr, "[NET] waiting for player 2 on TCP %d\n", LAN_PORT);
        FD_ZERO(&ready);
        FD_SET(listener, &ready);
        if (select(0, &ready, NULL, NULL, &limit) != 1) fail("no player joined");
        peer = accept(listener, NULL, NULL);
        closesocket(listener);
        if (peer == INVALID_SOCKET) fail("accept");
    } else {
        if (InetPtonA(AF_INET, mode, &addr.sin_addr) != 1) fail("expected host or IPv4 address");
        if (connect(peer, (struct sockaddr *)&addr, sizeof addr)) fail("connect");
    }
    if (party) {
        int ms=120000;
        setsockopt(peer,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
        netplay_name(local_name);
        if (!party_auth(peer,0,local_name,getenv("MOHEA_PASSWORD"),remote_name)) fail("server admission");
        fprintf(stderr,"[NET] Waiting for seats on %s\n",remote_name);
        if (!party_io(peer,&roster,sizeof roster,0) || (roster.count!=2 && roster.count!=4) ||
            roster.seat>=roster.count) fail("invalid roster");
        for (unsigned i=0;i<roster.count;i++) roster.names[i][15]=0;
        slot=roster.seat;
        netplay_seats=roster.count;
        netplay_remote_name(roster.names[!slot]);
    }
    const char *windowed = getenv("MOHEA_WINDOWED");
    _putenv(windowed && *windowed == '1' ? "RECOMP_FULLSCREEN=0" : "RECOMP_FULLSCREEN=1");
    _putenv("RECOMP_SPLIT_PADS=1");
    _putenv(netplay_seats==4 ? "RECOMP_USB_PADS=4" : "RECOMP_USB_PADS=2");
    _putenv("RECOMP_KEYBOARD=1");
    _putenv("RECOMP_MKB=1");
    _putenv("RECOMP_SKIP_MOVIES=1");
    _putenv("RECOMP_FPS=60");
    activate_peer();
}

/* The console server relays a single ordered frame to every seat. Keep
 * this lockstep path independent from the two-player UDP transport. */
static void party_frame(XBOX_GAMEPAD local)
{
    PartyInput out={0};
    PartyStep all;
    out.step=tick;
    out.stamp=GetTickCount();
    out.count=(unsigned char)count;
    out.screen=(unsigned char)stage;
    memcpy(out.pad,&local,sizeof local);
    if (InterlockedExchange(&vote_key,0)) { vote=!vote; notice(vote?"Rematch vote sent":"Vote cancelled"); }
    out.vote=(unsigned char)vote;
    out.action=(unsigned char)InterlockedExchange(&host_action,0);
    for (unsigned i=0;i<count;i++) {
        Player p=players[i];
        PartyActor a={{p.xyz[0],p.xyz[1],p.xyz[2],*p.pitch,*p.yaw},
                      *p.health,*p.maximum,p.ammo ? *p.ammo : 0,p.weapon};
        out.actors[i]=a;
    }
    if (!party_io(peer,&out,sizeof out,1) || !party_io(peer,&all,sizeof all,0) ||
        all.leader>=roster.count || !(all.connected&(1u<<slot)) ||
        !(all.connected&(1u<<all.leader))) { detach("Session ended"); return; }
    if (all.leader!=leader) notice(all.leader==slot?"You are now host":"Host changed");
    leader=all.leader;
    ping_ms=GetTickCount()-out.stamp;
    PartyInput *host=&all.input[leader];
    int same=1,unanimous=1,valid=1;
    for (unsigned i=0;i<roster.count;i++) if (all.connected&(1u<<i)) {
        PartyInput *q=&all.input[i];
        if (q->step!=tick || q->count>roster.count || q->screen>PAUSE) { detach("Invalid server frame"); return; }
        same &= q->screen==stage;
        valid &= q->count==roster.count;
        unanimous &= q->vote==1;
    }
    if (same && valid && stage==ROUND && !netplay_transition) {
        if (++consecutive>=2) async_match=1;
    } else {
        consecutive=0;
        if (stage!=ROUND) async_match=0;
    }
    if (async_match && !netplay_transition && (unanimous || host->action==1 || host->action==2)) {
        netplay_transition=host->action==2 ? 2 : 1;
        action_age=0;
        async_match=0;
        vote=0;
    }
    netplay_view=async_match ? (int)slot+1 : 0;
    netplay_elapsed=async_match && all.elapsed<=6 ? all.elapsed : 0;
    if (async_match && valid) for (unsigned i=0;i<count;i++) {
        PartyActor a=host->actors[i];
        Player p=players[i];
        for (int k=0;k<5;k++) if (!isfinite(a.pose[k]) || fabsf(a.pose[k])>(k<3?1e6f:100.f)) {
            detach("Invalid host state"); return;
        }
        if (!isfinite(a.health) || fabsf(a.health)>10000) { detach("Invalid health"); return; }
        if (a.health<0) a.health=0;
        if (a.health==0 && was_alive[i]) {
            char message[48];
            snprintf(message,sizeof message,"%.15s was killed",roster.names[i]);
            notice(message);
            deaths[i]++;
            if (slot!=leader && *p.health>0) pending_death|=1u<<i;
        }
        was_alive[i]=a.health>0;
        confirmed_hp[i]=a.health;
        if (slot==leader) continue;
        for (int k=0;k<3;k++) p.xyz[k]=a.pose[k];
        *p.pitch=a.pose[3]; *p.yaw=a.pose[4];
        if (*p.health>0 && a.health>0 && a.health<=100) *p.health=a.health;
        if (p.ammo && p.weapon && p.weapon==a.weapon && (a.ammo>>16)<=1000 && (a.ammo&65535)<=10000)
            *p.ammo=a.ammo;
    }
    if (InterlockedExchange(&show_score,0)) {
        char text[64];
        if (roster.count==2)
            snprintf(text,sizeof text,"Deaths %.9s %u  %.9s %u  %lums",roster.names[0],deaths[0],roster.names[1],deaths[1],(unsigned long)ping_ms);
        else snprintf(text,sizeof text,"Deaths %u / %u / %u / %u    %lums",deaths[0],deaths[1],deaths[2],deaths[3],(unsigned long)ping_ms);
        notice(text);
    }
    count=0;
    AcquireSRWLockExclusive(&lock);
    memset(pads,0,sizeof pads);
    if (stage==OTHER) {
        /* Each PC loads its own profile, even if another PC got there first. */
        pads[0].Gamepad=local;
    } else if (same && !netplay_transition) {
        for (int i=0;i<netplay_seats;i++) {
            if (!(all.connected&(1u<<i)) || (i && (stage==SETTINGS || stage==RESULTS || stage==OTHER))) continue;
            memcpy(&pads[i].Gamepad,all.input[i].pad,18);
            if (async_match) pads[i].Gamepad.wButtons &= ~16;
        }
        ++age;
        lobby_input();
    } else age=0;
    if (netplay_transition) {
        if (++action_age>180) netplay_transition=0;
        else if (stage==ROUND && action_age%45>=12 && action_age%45<20)
            pads[0].Gamepad.wButtons=16;
    }
    for (int i=0;i<netplay_seats;i++) pads[i].dwPacketNumber=tick;
    ReleaseSRWLockExclusive(&lock);
}

void netplay_frame(void)
{
    pending_death=0;
    XBOX_INPUT_STATE local = {0};
    char out[PACKET] = {'M','E','A',LAN_VERSION}, in[PACKET]={0};
    if (InterlockedExchange(&leave_requested,0)) { detach("Left session"); return; }
    uint32_t seq = htonl(++tick);
    _Static_assert(sizeof(XBOX_GAMEPAD) == 18, "Xbox gamepad wire layout");
    if (xbox_InputPollLocal(0, &local) != ERROR_SUCCESS)
        memset(&local, 0, sizeof local);
    if (async_match) {
        int start=(local.Gamepad.wButtons&16)!=0;
        if (start && !local_paused && netplay_pause) netplay_pause();
        local_paused=start;
        local.Gamepad.wButtons &= ~16;
    }
    /* USB reports are consumed on a separate clock. Keep short digital
     * taps visible for three simulation ticks, leaving stick motion alone. */

    XBOX_GAMEPAD raw = local.Gamepad;
    for (int i = 0; i < 2; ++i) {
        local.Gamepad.wButtons |= history[i].wButtons;
        for (int j = 0; j < 6; ++j)
            if (history[i].bAnalogButtons[j] > local.Gamepad.bAnalogButtons[j])
                local.Gamepad.bAnalogButtons[j] = history[i].bAnalogButtons[j];
    }
    history[tick % 2] = raw;
    if (party) { party_frame(local.Gamepad); return; }
    memcpy(out+4, &seq, 4);
    memcpy(out+8, &local.Gamepad, 18);
    out[26] = (char)count;
    for (unsigned i=0; i<count; ++i) {
        Player p = players[i];
        float pose[5] = {p.xyz[0], p.xyz[1], p.xyz[2], *p.pitch, *p.yaw};
        Stats stats = {*p.health, *p.maximum, p.ammo ? *p.ammo : 0, p.weapon};
        _Static_assert(sizeof(Stats) == 16, "stats wire layout");
        memcpy(out+67+16*i, &stats, sizeof stats);
        if (getenv("MOHEA_TRACE") && tick%120 == 0)
            fprintf(stderr,"[STATS] %u %u hp %.1f/%.1f weapon %08x ammo %u/%u\n",
                tick,i,stats.health,stats.maximum,stats.weapon,stats.ammo>>16,stats.ammo&65535);
        static unsigned samples;
        if (getenv("MOHEA_TRACE") && (samples++ < 12 || tick%120 == 0))
            fprintf(stderr,"[POSE] %u %u %.3f %.3f %.3f %.3f %.3f\n", tick, i,pose[0],pose[1],pose[2],pose[3],pose[4]);
        memcpy(out+27+20*i, pose, sizeof pose);
    }
    out[99]=(char)stage;
    if (async_match) {
        if (!slot && count==2) for (unsigned i=0;i<count;i++) {
            if (*players[i].health<=0 && was_alive[i]) deaths[i]++;
            was_alive[i]=*players[i].health>0;
        }
        out[109]=(char)deaths[0];
        out[110]=(char)deaths[1];
        quiet=count ? 0 : quiet+1;
        if (InterlockedExchange(&vote_key,0)) {
            vote=!vote;
            notice(vote ? "Rematch vote sent" : "Rematch vote withdrawn");
        }
        out[111]=(char)InterlockedExchange(&host_action,0);
        if (!slot && vote && peer_vote && !out[111]) out[111]=1;
        out[108]=(stage!=ROUND || quiet>120 || out[111]);
    }
    if (async_match && !slot) memcpy(out+HEADER,flights,used*sizeof(Flight));
    used=0;
    int received=exchange(out,in);
    if (!received) { detach("Connection closed or invalid packet"); return; }
    if (async_match && received==1 && peer_vote!=(in[129]==1)) {
        peer_vote=in[129]==1;
        notice(peer_vote ? "Rematch requested   /   F7 to agree" : "Rematch request withdrawn");
    }
    if (async_match && slot && received==1) {
        memcpy(flights,in+HEADER,sizeof flights);
        flight_stamp=GetTickCount();
        deaths[0]=(unsigned char)in[109];
        deaths[1]=(unsigned char)in[110];
    }
    if (InterlockedExchange(&show_score,0) && netplay_notice) {
        char line[64];
        snprintf(line,sizeof line,"Deaths  %.9s %u  %.9s %u  %lums",local_name,deaths[slot],
                 remote_name,deaths[1-slot],(unsigned long)ping_ms);
        netplay_notice(line);
    }
    if (received==1 && in[26]!=out[26] && stage==remote_stage) {
        if (++mismatches>120) { detach("Player counts diverged"); return; }
    } else if (received==1 && in[26]==out[26]) {
        mismatches=0;
        if (slot && count==2) {
            for (unsigned i=0; i<2; ++i) {
                float pose[5];
                Player p = players[i];
                memcpy(pose, in+27+20*i, sizeof pose);
                for (int j=0; j<5; ++j)
                    if (!isfinite(pose[j]) || fabsf(pose[j]) > (j<3 ? 1e6f : 100.f))
                        { detach("Invalid host transform"); return; }
                Stats stats;
                memcpy(&stats, in+67+16*i, sizeof stats);
                if (async_match && confirmed_hp[i]>0 && stats.health==0 && *p.health>0)
                    pending_death |= 1u<<i;
                confirmed_hp[i]=stats.health;
                if (p.ammo && p.weapon && p.weapon == stats.weapon &&
                    (stats.ammo >> 16) <= 1000 && (stats.ammo & 65535) <= 10000)
                    *p.ammo = stats.ammo;
                /* Never resurrect a corpse or bypass the guest death event. */
                /* The USA Death Match build reports 0 for the optional cap
                 * even when both soldiers spawn with 100 health. */
                float limit = *p.maximum == 0 ? 100.f : *p.maximum;
                if (stats.maximum == *p.maximum && limit > 1 && limit < 100000 &&
                    *p.health > 0 && *p.health <= limit && stats.health > 0 && stats.health <= limit)
                    *p.health = stats.health;
                if (memcmp(out+27+20*i, pose, sizeof pose)) {
                    /* Predict local motion with the game simulation. Smooth
                     * small errors, snap teleports and spawn transitions. */
                    float distance=0;
                    for (int j=0;j<3;j++) { float d=pose[j]-p.xyz[j]; distance+=d*d; }
                    float blend=async_match && distance<4 ? (i==slot ? .22f : .55f) : 1.f;
                    for (int j=0;j<3;j++) p.xyz[j]+=blend*(pose[j]-p.xyz[j]);
                    if (!async_match || i!=slot || distance>=4) {
                        *p.pitch=pose[3];
                        *p.yaw=pose[4];
                    }
                    ++corrections;
                }
            }
        }
    }
    if (tick % 600 == 0 || (count && tick % 120 == 0))
        fprintf(stderr, "[NET] tick %u players %u corrections %u\n", tick, count, corrections);
    /* A lone pair of look updates during loading is followed by the
     * shared round description. Wait for consecutive gameplay updates. */

    if (!netplay_transition && count == 2 && (async_match || (stage==ROUND && remote_stage==ROUND && in[26]==2))) {
        if (consecutive < 2) ++consecutive;
    } else consecutive = 0;
    /* A player may stop issuing look updates while respawning. Keep the
     * camera private until the match actually leaves asynchronous play. */
    netplay_view = (async_match || consecutive == 2) ? (int)slot + 1 : 0;
    if (!async_match && consecutive==2 && stage==ROUND && remote_stage==ROUND && in[26]==2) {
        u_long mode=1;
        if (ioctlsocket(peer,FIONBIO,&mode)) { detach("Socket mode failed"); return; }
        memset(flights,0,sizeof flights);
        async_match=1;
        memcpy(latest,in,PACKET);
        have_latest=1;
        fprintf(stderr,"[NET] asynchronous match at %u\n",tick);
    }
    count = 0;
    AcquireSRWLockExclusive(&lock);
    pads[slot].Gamepad = local.Gamepad;
    memcpy(&pads[1-slot].Gamepad, in+8, 18);
    if (async_match) {
        pads[0].Gamepad.wButtons &= ~16;
        pads[1].Gamepad.wButtons &= ~16;
    }
    /* A faster instance can reach the score screen while the other is
     * still simulating. Never consume a menu selection on just one side. */
    if ((stage==RESULTS)!=(remote_stage==RESULTS))
        memset(pads,0,sizeof pads);
    else if (stage==RESULTS || (slot ? in[99]==SETTINGS : stage==SETTINGS))
        memset(&pads[1].Gamepad, 0, sizeof pads[1].Gamepad);
    if (!async_match && stage==remote_stage) { ++age; lobby_input(); }
    else if (!async_match) age=0;
    if (netplay_transition) {
        memset(pads,0,sizeof pads);
        if (++action_age>180) netplay_transition=0;
        else if (stage==ROUND && action_age%45>=12 && action_age%45<20)
            pads[0].Gamepad.wButtons=16;
    }
    pads[0].dwPacketNumber = pads[1].dwPacketNumber = tick;
    ReleaseSRWLockExclusive(&lock);
}
