#include "net_protocol.h"
#include "lan_enet.h"
#ifdef _MSC_VER
#include <mstcpip.h>
#endif
#include <enet/enet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    ENetPeer *peer;
    int ready, accepted, lost;
    DWORD timeout, since, protect_until;
    unsigned used;
    unsigned char data[32768];
} Link;
static ENetHost *host;
static Link links[LAN_LINKS];
static int server,allow;
static char status[36];
static const enet_uint32 version=0x4d4f4800u|LAN_VERSION;

int lan_enet_init(void)
{
    static int started;
    if (!started) {
        if (enet_initialize()) return 0;
        atexit(enet_deinitialize);
        started=1;
    }
    return 1;
}
static Link *link_for(SOCKET id) { return &links[INVALID_SOCKET-1-id]; }
static SOCKET id_for(Link *l) { return INVALID_SOCKET-1-(l-links); }

static int ENET_CALLBACK discovery(ENetHost *h,ENetEvent *event)
{
    (void)event;
    if (h->receivedDataLength!=12 || memcmp(h->receivedData,LAN_PREFIX "?",8)) return 0;
    if (allow) {
        memcpy(status+8,h->receivedData+8,4);
        ENetBuffer reply;
        reply.data=status;
        reply.dataLength=sizeof status;
        enet_socket_send(h->socket,&h->receivedAddress,&reply,1);
    }
    return 1;
}

static int open_host(ENetAddress *address)
{
    if (host || !lan_enet_init()) return 0;
    host=enet_host_create(address,address ? LAN_LINKS : 1,1,0,0);
    if (!host) return 0;
    host->maximumPacketSize=2048;
    host->maximumWaitingData=32768;
    server=address!=NULL;
    allow=0;
    return 1;
}
SOCKET lan_listen(unsigned short port,const char *name,int seats,int locked,DWORD instance)
{
    ENetAddress bind_to={htonl(LAN_BIND),port};
    if (!open_host(&bind_to)) return INVALID_SOCKET;
    memset(status,0,sizeof status);
    memcpy(status,LAN_PREFIX "!",8);
    strncpy(status+12,name,15);
    memcpy(status+28,&instance,4);
    status[33]=(char)seats;
    status[34]=(char)locked;
    host->intercept=discovery;
    return host->socket;
}
void lan_stop(void)
{
    if (host) enet_host_destroy(host);
    host=NULL;
    memset(links,0,sizeof links);
}
void lan_close(SOCKET id)
{
    if (!lan_is_enet(id)) {
        if (id!=INVALID_SOCKET) closesocket(id);
        return;
    }
    Link *l=link_for(id);
    if (l->peer) {
        l->peer->data=NULL;
        enet_peer_disconnect_now(l->peer,0);
    }
    memset(l,0,sizeof *l);
    if (!server) lan_stop();
}
static void discard(Link *l)
{
    if (l->peer) {
        l->peer->data=NULL;
        enet_peer_disconnect_now(l->peer,0);
    }
    l->peer=NULL;
    l->lost=1;
    if (!l->accepted) memset(l,0,sizeof *l);
}
static int pump(DWORD wait)
{
    ENetEvent ev;
    int n=host ? enet_host_service(host,&ev,wait) : -1;
    if (n<=0) return n;
    Link *l=ev.peer->data;
    if (ev.type==ENET_EVENT_TYPE_CONNECT) {
        if (server && allow && ev.data==version) {
            for (int i=0;i<LAN_LINKS;i++) if (!links[i].peer && !links[i].lost) {
                l=&links[i];
                l->peer=ev.peer;
                l->since=GetTickCount();
                l->timeout=5000;
                ev.peer->data=l;
                break;
            }
        }
        if (!l) { enet_peer_disconnect_now(ev.peer,0); return 1; }
        l->ready=1;
        /* Only reliable, application-paced traffic uses this transport.
         * ENet's unreliable throttle also scales its reliable byte window:
         * sustained RTT variation can reduce it to one MTU per round trip.
         * Keep the negotiated window and our bounded input pipeline. */
        enet_peer_throttle_configure(ev.peer,5000,2,0);
        enet_peer_ping_interval(ev.peer,500);
        enet_peer_timeout(ev.peer,32,5000,30000);
    } else if (ev.type==ENET_EVENT_TYPE_DISCONNECT && l) {
        ev.peer->data=NULL;
        l->peer=NULL;
        discard(l);
    } else if (ev.type==ENET_EVENT_TYPE_RECEIVE) {
        size_t len=ev.packet->dataLength;
        if (l && len && len<=sizeof l->data-l->used && (ev.packet->flags&ENET_PACKET_FLAG_RELIABLE)) {
            memcpy(l->data+l->used,ev.packet->data,len);
            l->used+=(unsigned)len;
            /* ACK each input before waiting on another seat. The ACK
             * also has room for a previous full-size world snapshot. */
            enet_host_flush(host);
        } else if (l) discard(l);
        enet_packet_destroy(ev.packet);
    }
    return 1;
}
void lan_service(int occupied,int admit)
{
    if (!host) return;
    status[32]=(char)occupied;
    allow=admit;
    for (int i=0;i<64 && pump(0)>0;i++) {}
    for (int i=0;i<LAN_LINKS;i++) {
        Link *l=&links[i];
        if (l->peer && !l->accepted && (!allow || GetTickCount()-l->since>5000)) discard(l);
    }
}
SOCKET lan_accept(void)
{
    for (int i=0;i<LAN_LINKS;i++) {
        Link *l=&links[i];
        if (l->peer && !l->accepted && l->used) {
            l->accepted=1;
            return id_for(l);
        }
    }
    return INVALID_SOCKET;
}
int lan_pending(SOCKET id)
{
    Link *l=link_for(id);
    return l->lost || l->used;
}
SOCKET lan_dial(const struct sockaddr_in *endpoint)
{
    ENetAddress addr={endpoint->sin_addr.s_addr,(enet_uint16)(ntohs(endpoint->sin_port)+1)};
    if (GetEnvironmentVariableA("MOHEA_TCP_ONLY",NULL,0) || !open_host(NULL)) return INVALID_SOCKET;
    Link *l=&links[0];
    l->peer=enet_host_connect(host,&addr,1,version);
    if (!l->peer) { lan_stop(); return INVALID_SOCKET; }
    l->peer->data=l;
    l->accepted=1;
    l->timeout=30000;
    enet_host_flush(host);
    return id_for(l);
}
int lan_connected(SOCKET id,DWORD timeout)
{
    Link *l=link_for(id);
    DWORD start=GetTickCount();
    do {
        if (pump(timeout ? 10 : 0)<0 || l->lost) return -1;
        if (l->ready) return 1;
    } while (GetTickCount()-start<timeout);
    return 0;
}
int lan_endpoint(SOCKET id,struct sockaddr_in *endpoint)
{
    Link *l=link_for(id);
    if (!l->peer) return 0;
    endpoint->sin_family=AF_INET;
    endpoint->sin_addr.s_addr=l->peer->address.host;
    endpoint->sin_port=htons(l->peer->address.port-1);
    return 1;
}
/* Ordered relay replies include time waiting for the other players.
 * ENet ACKs measure this link independently of their queues. */
DWORD lan_rtt(SOCKET id,DWORD fallback)
{
    if (!lan_is_enet(id)) {
        /* The menu starts its own relay on loopback. No network hop:
         * waiting for a remote seat must never expand its send window. */
        struct sockaddr_in addr={0};
        int len=sizeof addr;
        if (!getpeername(id,(struct sockaddr*)&addr,&len) &&
            addr.sin_family==AF_INET && ntohl(addr.sin_addr.s_addr)==INADDR_LOOPBACK)
            return 0;
#ifdef SIO_TCP_INFO
        TCP_INFO_v0 info={0};
        DWORD version_id=0,received=0;
        if (WSAIoctl(id,SIO_TCP_INFO,&version_id,sizeof version_id,&info,sizeof info,
                     &received,NULL,NULL)==0 && received>=sizeof info &&
            info.RttUs && info.RttUs<30000000)
            return (info.RttUs+999)/1000;
#endif
        return fallback;
    }
    Link *l=link_for(id);
    return l->ready && !l->lost && l->peer ? l->peer->roundTripTime : fallback;
}

void lan_timeout(SOCKET id,DWORD ms) { link_for(id)->timeout=ms; }

static int write_packet(SOCKET id,const void *data,int size,int frame)
{
    if (!lan_is_enet(id)) return send(id,data,size,0);
    Link *l=link_for(id);
    if (!l->peer || !l->ready || size<=0 || size>2048) return 0;
    ENetPacket *p=enet_packet_create(data,size,ENET_PACKET_FLAG_RELIABLE);
    if (!p) return 0;
    /* Keep LAN, clean links and menu/auth traffic on the normal path. */
    if (frame && l->peer->roundTripTime>=60) {
        DWORD now=enet_time_get();
        if (l->peer->roundTripTimeVariance>=12) l->protect_until=now+2000;
        if (l->protect_until && (LONG)(l->protect_until-now)>0)
            p->flags|=ENET_PACKET_FLAG_BACKUP;
    }
    if (enet_peer_send(l->peer,0,p)) { enet_packet_destroy(p); return 0; }
    enet_host_flush(host);
    return size;
}
int lan_write(SOCKET id,const void *data,int size)
{
    return write_packet(id,data,size,0);
}
int lan_write_frame(SOCKET id,const void *data,int size)
{
    return write_packet(id,data,size,1);
}
int lan_read(SOCKET id,void *data,int size,DWORD wait)
{
    if (!lan_is_enet(id)) {
        /* A local host is normally TCP seat zero. While waiting for its
         * next input (or a simulation worker), keep servicing UDP peers.
         * Otherwise every LAN ACK can wait a whole 60 Hz game step. */
        if (server && host && !allow && wait==INFINITE) {
            DWORD start=GetTickCount(),limit=0;
            int bytes=sizeof limit;
            if (getsockopt(id,SOL_SOCKET,SO_RCVTIMEO,(char*)&limit,&bytes)) return -1;
            for (;;) {
                DWORD elapsed=GetTickCount()-start;
                if (limit && elapsed>=limit) { WSASetLastError(WSAETIMEDOUT); return -1; }
                DWORD slice=limit && limit-elapsed<20 ? limit-elapsed : 20;
                struct timeval tv={0,(long)slice*1000};
                fd_set readers;
                FD_ZERO(&readers);
                FD_SET(id,&readers);
                FD_SET(host->socket,&readers);
                if (select(0,&readers,NULL,NULL,&tv)<0) return -1;
                for (int i=0;i<32 && pump(0)>0;i++) {}
                if (FD_ISSET(id,&readers)) break;
            }
        }
        return recv(id,data,size,0);
    }
    Link *l=link_for(id);
    DWORD start=GetTickCount();
    if (wait==INFINITE) wait=l->timeout;
    while (!l->used) {
        if (l->lost || pump(wait ? 5 : 0)<0) return 0;
        if (l->used) break;
        if (l->lost) return 0;
        if (!wait) { WSASetLastError(WSAEWOULDBLOCK); return -1; }
        if (GetTickCount()-start>=wait) return 0;
    }
    if ((unsigned)size>l->used) size=(int)l->used;
    memcpy(data,l->data,size);
    l->used-=size;
    memmove(l->data,l->data+size,l->used);
    return size;
}
