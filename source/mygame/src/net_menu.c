#include "net_protocol.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "lan_party.h"
extern int netplay_attach_party(SOCKET,const PartyRoster *);
static PartyRoster members;
static int dedicated;
extern void netplay_name(char *out);
extern void netplay_remote_name(const char *name);
extern const char *netplay_label(const char *key);
extern int netplay_key(unsigned vk);
static char local_name[16];
static char discovery_line[64];
static volatile LONG cycle;


extern void netplay_attach(SOCKET connected, int host);
static int enter_setup;

enum Phase { IDLE, LISTENING, CONNECTING, HELLO, WAIT_SEATS };
static enum Phase phase;
static int screen;
static char address[16] = "127.0.0.1";
static const char *message;
static int replace_address;
/* Window messages preserve short taps and keep 3 and Backspace from
 * activating the game's Back binding while editing a network address. */
static SRWLOCK entry_lock = SRWLOCK_INIT;
static volatile LONG editing;
static char keys[64];
static unsigned queued;

int net_address_key(unsigned vk)
{
    if (!editing) return netplay_key(vk);
    if (vk==VK_LEFT || vk==VK_RIGHT) {
        InterlockedExchange(&cycle,vk==VK_LEFT ? -1 : 1);
        return 1;
    }
    char ch;
    if (vk>='0' && vk<='9') ch=(char)vk;
    else if (vk>=VK_NUMPAD0 && vk<=VK_NUMPAD9) ch=(char)('0'+vk-VK_NUMPAD0);
    else if (vk==VK_BACK) ch=8;
    else if (vk==VK_OEM_PERIOD || vk==VK_DECIMAL) ch='.';
    else return 0;
    AcquireSRWLockExclusive(&entry_lock);
    if (queued<sizeof keys) keys[queued++]=ch;
    ReleaseSRWLockExclusive(&entry_lock);
    return 1;
}


static SOCKET sock = INVALID_SOCKET;
static int hosting;
static DWORD started;
static unsigned sent, received;
static char reply[HELLO_BYTES+PROOF_BYTES],hello[sizeof reply];
static unsigned target;
static char server_name[16];
static SOCKET discovery = INVALID_SOCKET;
typedef struct {
    struct in_addr ip;
    char name[16];
    DWORD seen, ping, instance;
    int party,occupied,capacity,locked;
} Server;
static Server servers[16];
static unsigned nservers, selected;
static DWORD last_probe, instance;
static int manual;

static void close_discovery(void)
{
    if (discovery!=INVALID_SOCKET) closesocket(discovery);
    discovery=INVALID_SOCKET;
    nservers=selected=0;
    discovery_line[0]=0;
    manual=0;
    InterlockedExchange(&cycle,0);
}

static void discover(void)
{
    /* Request/reply on the local subnet. Joiners bind ephemeral ports so
     * a host and multiple browsers can coexist on a single machine. */
    DWORD now=GetTickCount();
    struct sockaddr_in a={0};
    a.sin_family=AF_INET;
    if (discovery==INVALID_SOCKET) {
        u_long nonblocking=1;
        int yes=1;
        a.sin_addr.s_addr=htonl(LAN_BIND);
        if (hosting) a.sin_port=htons(LAN_DISCOVERY_PORT);
        discovery=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        if (discovery==INVALID_SOCKET ||
            ioctlsocket(discovery,FIONBIO,&nonblocking) ||
            setsockopt(discovery,SOL_SOCKET,SO_BROADCAST,(char*)&yes,sizeof yes) ||
            bind(discovery,(struct sockaddr*)&a,sizeof a)) {
            close_discovery();
            return; /* manual TCP still works */
        }
        last_probe=now-1200;
    }
    if (!hosting && now-last_probe>=1000) {
        char query[12]=LAN_PREFIX "?";
        last_probe=now;
        memcpy(query+8,&now,4);
        a.sin_port=htons(LAN_DISCOVERY_PORT);
#ifndef LAN_TEST_LOOPBACK
        a.sin_addr.s_addr=htonl(INADDR_BROADCAST);
        a.sin_port=htons(LAN_DISCOVERY_PORT);
        sendto(discovery,query,sizeof query,0,(struct sockaddr*)&a,sizeof a);
        a.sin_port=htons(PARTY_PORT+1);
        sendto(discovery,query,sizeof query,0,(struct sockaddr*)&a,sizeof a);
#endif
        a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        a.sin_port=htons(LAN_DISCOVERY_PORT);
        sendto(discovery,query,sizeof query,0,(struct sockaddr*)&a,sizeof a);
        a.sin_port=htons(PARTY_PORT+1);
        sendto(discovery,query,sizeof query,0,(struct sockaddr*)&a,sizeof a);
    }
    for (int j=0;j<32;j++) {
        char buf[36]={0};
        int len=sizeof a;
        int n=recvfrom(discovery,buf,sizeof buf,0,(struct sockaddr*)&a,&len);
        if (n<0) break;
        if (hosting) {
            if (n!=12 || memcmp(buf,LAN_PREFIX "?",8)) continue;
            buf[7]='!';
            memcpy(buf+12,server_name,16);
            memcpy(buf+28,&instance,4);
            sendto(discovery,buf,32,0,(struct sockaddr*)&a,sizeof a);
        } else {
            if ((n!=32 && n!=36) || memcmp(buf,LAN_PREFIX "!",8) || memcmp(buf+8,&last_probe,4)) continue;
            buf[27]=0;
            if (!buf[12] || strspn(buf+12,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_")!=strlen(buf+12)) continue;
            DWORD id;
            memcpy(&id,buf+28,4);
            unsigned i=0;
            while (i<nservers && (servers[i].instance!=id || strcmp(servers[i].name,buf+12))) i++;
            if (i==16) continue;
            if (i==nservers) nservers++;
            servers[i].instance=id;
            servers[i].party=n==36;
            servers[i].capacity=n==36 ? (buf[33]==4 ? 4 : 2) : 2;
            servers[i].occupied=n==36 ? (unsigned char)buf[32] : 1;
            servers[i].locked=n==36 && buf[34];
            servers[i].ip=a.sin_addr;
            servers[i].seen=now;
            servers[i].ping=now-last_probe;
            memcpy(servers[i].name,buf+12,16);
        }
    }
    if (hosting) return;
    for (unsigned i=0;i<nservers;) {
        if (now-servers[i].seen>3500) servers[i]=servers[--nservers];
        else i++;
    }
    LONG step=InterlockedExchange(&cycle,0);
    if (step && nservers) {
        manual=0;
        selected=(selected+nservers+step)%nservers;
    }
    if (!nservers || manual) {
        if (discovery_line[0] && !manual) strcpy_s(address,sizeof address,"127.0.0.1");
        discovery_line[0]=0;
        return;
    }
    selected%=nservers;
    Server *s=&servers[selected];
    InetNtopA(AF_INET,&s->ip,address,sizeof address);
    snprintf(discovery_line,sizeof discovery_line,"%u/%u   %s%s   %d/%d   %lu ms",selected+1,nservers,s->name,s->locked?" *":"",s->occupied,s->capacity,(unsigned long)s->ping);
}

static void reset(const char *status)
{
    if (sock != INVALID_SOCKET) closesocket(sock);
    sock = INVALID_SOCKET;
    phase = IDLE;
    message = status;
}

static void host_address(void)
{
        char name[256];
        struct addrinfo hints = {0}, *list = NULL;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        strcpy_s(address,sizeof address,"127.0.0.1");
        if (!gethostname(name,sizeof name) && !getaddrinfo(name,NULL,&hints,&list)) {
            InetNtopA(AF_INET,&((struct sockaddr_in*)list->ai_addr)->sin_addr,address,sizeof address);
            freeaddrinfo(list);
        }
}

static void begin(int host)
{
    struct sockaddr_in a = {0};

    u_long nonblock = 1;
    a.sin_family = AF_INET;
    dedicated=!host && !manual && selected<nservers && servers[selected].party;
    a.sin_port = htons(dedicated ? PARTY_PORT : LAN_PORT);

    if (!host && (InetPtonA(AF_INET,address,&a.sin_addr)!=1 || !a.sin_addr.s_addr)) {
        reset("Enter a valid IPv4 address");
        return;
    }
    hosting = host;
    sock = socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if (sock == INVALID_SOCKET || ioctlsocket(sock,FIONBIO,&nonblock)) {
        reset("Unable to open a TCP socket.");
        return;
    }
    if (host) {
        a.sin_addr.s_addr=htonl(LAN_BIND);
        int exclusive = 1;
        if (setsockopt(sock,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(char*)&exclusive,sizeof exclusive) ||
            bind(sock,(struct sockaddr*)&a,sizeof a) || listen(sock,1)) {
            reset("TCP port 27960 unavailable");
            return;
        }
        instance=GetTickCount() ^ GetCurrentProcessId();
        phase = LISTENING;
        message = "Waiting for player 2";
    } else {
        if (connect(sock,(struct sockaddr*)&a,sizeof a) && WSAGetLastError()!=WSAEWOULDBLOCK) {
            reset("Check the host address.");
            return;
        }
        phase = CONNECTING;
        message = "Connecting to host...";
    }
    started = GetTickCount();
}

static void poll_lobby(void)
{
    if (phase == IDLE) return;
    if (phase==WAIT_SEATS) {
        int n=recv(sock,(char*)&members+received,(int)(sizeof members-received),0);
        if (n<0 && WSAGetLastError()==WSAEWOULDBLOCK) return;
        if (n<=0) goto failed;
        received+=n;
        if (received<sizeof members) return;
        u_long blocking=0;
        if (ioctlsocket(sock,FIONBIO,&blocking) || !netplay_attach_party(sock,&members)) goto failed;
        sock=INVALID_SOCKET;
        InterlockedExchange(&editing,0);
        close_discovery();
        enter_setup=1;
        phase=IDLE;
        screen=0;
        return;
    }
    if (phase != LISTENING && GetTickCount()-started > 10000) {
        reset("Timed out. Check the address.");
        return;
    }
    if (phase == LISTENING) {
        SOCKET s = accept(sock,NULL,NULL);
        if (s == INVALID_SOCKET) {
            if (WSAGetLastError()!=WSAEWOULDBLOCK) reset("Failed to accept player.");
            return;
        }
        closesocket(sock);
        sock = s;
    } else if (phase == CONNECTING) {
        fd_set w, e;
        struct timeval zero = {0};
        FD_ZERO(&w);
        FD_SET(sock,&w);
        e = w;
        int n = select(0,NULL,&w,&e,&zero);
        if (!n) return;
        if (n < 0 || FD_ISSET(sock,&e)) {
            reset("Connection refused. Check host.");
            return;
        }
    }
    if (phase != HELLO) {
        phase = HELLO;
        sent = received = 0;
        started = GetTickCount();
        message = "Checking game protocol...";
        target=HELLO_BYTES;
        if (!lan_hello(hello,dedicated ? 'P' : hosting ? 'H' : 'J',local_name)) goto failed;
    }
    const char *expected = dedicated ? LAN_PREFIX "S" : hosting ? LAN_PREFIX "J" : LAN_PREFIX "H";
    if (sent < target) {
        int n = send(sock,hello+sent,(int)(target-sent),0);
        if (n == SOCKET_ERROR && WSAGetLastError()==WSAEWOULDBLOCK) return;
        if (n<=0) goto failed;
        sent += n;
    }
    if (received < target) {
        int n = recv(sock,reply+received,(int)(target-received),0);
        if (n == SOCKET_ERROR && WSAGetLastError()==WSAEWOULDBLOCK) return;
        if (n<=0) goto failed;
        received += n;
        if (memcmp(reply,expected,received<8 ? received : 8)) goto failed;
    }
    if (sent==target && received==target) {
        const char *password=getenv("MOHEA_PASSWORD");
        if (target==HELLO_BYTES) {
            if (!lan_proof(hello+HELLO_BYTES,hello,reply,password)) goto failed;
            target=sizeof reply;
            return;
        }
        if (!lan_verify(reply+HELLO_BYTES,reply,hello,password)) {
            reset("Password mismatch");
            return;
        }
        if (dedicated) {
            phase=WAIT_SEATS;
            message="Waiting for players";
            received=0;
            return;
        }
        u_long blocking = 0;
        if (ioctlsocket(sock,FIONBIO,&blocking)) goto failed;
        InterlockedExchange(&editing,0);
        screen = 0;
        phase = IDLE;
        message = "Connected";
        enter_setup = 1;
        close_discovery();
        reply[23]=0;
        netplay_remote_name(reply+8);
        netplay_attach(sock,hosting);
        sock = INVALID_SOCKET;
    }
    return;
failed:
    reset("Disconnected or incompatible");
}


/* The game dispatches APT callbacks and frame ticks on the same thread. */
int net_menu_command(const char *name)
{
    if (strncmp(name,"LAN",3)) return 0;
    fprintf(stderr,"[LAN] %s\n",name);
    if (!strcmp(name,"LANHost") || !strcmp(name,"LANJoin")) {
        WSADATA data;
        extern int netplay_active;
        if (screen) return 1;
        if (netplay_active) {
            screen = -1;
            message = "Already connected";
            return 1;
        }
        netplay_name(local_name);
        const char *display=getenv("MOHEA_SERVER_NAME");
        if (!display || !*display || strspn(display,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_")!=strlen(display))
            display=local_name;
        snprintf(server_name,sizeof server_name,"%.15s",display);
        hosting = !strcmp(name,"LANHost");
        screen = WSAStartup(MAKEWORD(2,2),&data) ? -1 : 1;
        strcpy_s(address,sizeof address,"127.0.0.1");
        if (screen<0) message = "Network unavailable";
        else if (hosting) {
            host_address();
            message = "Share this address with player 2";
        } else {
            InterlockedExchange(&editing,1);
            replace_address = 1;
            message = "Type the host IPv4 address";
        }
    } else if (!strcmp(name,"LANStartHost") || !strcmp(name,"LANStartJoin")) {
        if (screen>0 && phase==IDLE) begin(hosting);
    } else if (!strcmp(name,"LANBack")) {
        InterlockedExchange(&editing,0);
        close_discovery();
        reset(NULL);
        if (screen>0) WSACleanup();
        screen = 0;
    } else return 0;
    return 1;
}

const char *net_menu_value(const char *key)
{
    static int resumed;
    if (!strcmp(key,"LANReady")) {
        if (!enter_setup) return "0";
        enter_setup = 0;
        resumed = 1;
        fprintf(stderr,"[LAN] entering player setup in place\n");
        return "1";
    }
    if (!strcmp(key,"LANResume")) {
        fprintf(stderr,"[LAN] selecting player setup (%d)\n",resumed);
        if (resumed) return "0";
        resumed = 1;
        return "1";
    }
    if (!strcmp(key,"LANHeading")) return hosting ? "HOST GAME" : "JOIN GAME";
    if (!strcmp(key,"LANAddress")) return address[0] ? address : "_";
    if (!strcmp(key,"LANStatus") && phase==IDLE && discovery_line[0]) return discovery_line;
    if (!strcmp(key,"LANStatus")) return message ? message : "";
    if (!strcmp(key,"LANHelp")) return hosting ? "LAN   /   TCP 27960   /   2 PLAYERS" : discovery_line[0] ? "Left / Right   Map and mode set in lobby" : "Searching LAN   /   Type IP";
    return netplay_label(key);
}

void net_menu_frame(void)
{
    if (!screen) return;
    if (screen>0 && ((hosting && phase==LISTENING) || (!hosting && phase==IDLE)))
        discover();
    poll_lobby();
    AcquireSRWLockExclusive(&entry_lock);
    if (!hosting && phase==IDLE) for (unsigned i=0;i<queued;i++) {
        if (replace_address && keys[i]!=8) address[0]=0;
        manual=1;
        discovery_line[0]=0;
        replace_address=0;
        message = "Type the host IPv4 address";
        size_t n=strlen(address);
        if(keys[i]==8) { if(n) address[n-1]=0; }
        else if (n<15) {
            address[n]=keys[i];
            address[n+1]=0;
        }
    }
    queued=0;
    ReleaseSRWLockExclusive(&entry_lock);
}
