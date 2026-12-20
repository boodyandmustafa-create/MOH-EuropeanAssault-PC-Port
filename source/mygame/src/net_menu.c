#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

extern void netplay_attach(SOCKET connected, int host);
static int enter_setup;

enum Phase { IDLE, LISTENING, CONNECTING, HELLO };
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
    if (!editing) return 0;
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
static char reply[8];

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
    a.sin_port = htons(27960);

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
        int exclusive = 1;
        if (setsockopt(sock,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(char*)&exclusive,sizeof exclusive) ||
            bind(sock,(struct sockaddr*)&a,sizeof a) || listen(sock,1)) {
            reset("TCP port 27960 unavailable");
            return;
        }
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
    }
    const char *hello = hosting ? "MOHEA05H" : "MOHEA05J";
    const char *expected = hosting ? "MOHEA05J" : "MOHEA05H";
    if (sent < sizeof reply) {
        int n = send(sock,hello+sent,(int)(sizeof reply-sent),0);
        if (n == SOCKET_ERROR && WSAGetLastError()==WSAEWOULDBLOCK) return;
        if (n<=0) goto failed;
        sent += n;
    }
    if (received < sizeof reply) {
        int n = recv(sock,reply+received,(int)(sizeof reply-received),0);
        if (n == SOCKET_ERROR && WSAGetLastError()==WSAEWOULDBLOCK) return;
        if (n<=0) goto failed;
        received += n;
        if (memcmp(reply,expected,received)) goto failed;
    }
    if (sent == sizeof reply && received == sizeof reply) {
        u_long blocking = 0;
        if (ioctlsocket(sock,FIONBIO,&blocking)) goto failed;
        InterlockedExchange(&editing,0);
        screen = 0;
        phase = IDLE;
        message = "Connected";
        enter_setup = 1;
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
    if (!strcmp(key,"LANStatus")) return message ? message : "";
    if (!strcmp(key,"LANHelp")) return hosting ? "LAN   /   TCP 27960   /   2 PLAYERS" : "Same PC   127.0.0.1";
    return NULL;
}

void net_menu_frame(void)
{
    if (!screen) return;
    poll_lobby();
    AcquireSRWLockExclusive(&entry_lock);
    if (!hosting && phase==IDLE) for (unsigned i=0;i<queued;i++) {
        if (replace_address && keys[i]!=8) address[0]=0;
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
