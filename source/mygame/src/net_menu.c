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
static int dedicated,local_server,lan_menu;
static LanLobby *lobby;
static HANDLE lobby_handle;
static void release_lobby(void)
{
    if (lobby) UnmapViewOfFile(lobby);
    lobby=NULL;
    if (lobby_handle) CloseHandle(lobby_handle);
    lobby_handle=NULL;
}
static const char *section;
static char host_info[64],server_password[128];
static HANDLE ready_event,server_process;
extern void netplay_name(char *out);
extern void netplay_remote_name(const char *name);
extern const char *netplay_label(const char *key);
extern int netplay_key(unsigned vk);
static char local_name[16];
static char discovery_line[64];
static volatile LONG cycle;


extern void netplay_attach(SOCKET connected, int host);
static int enter_setup;

enum Phase { IDLE, LISTENING, STARTING, RETRY, DIAL_ENET, CONNECTING, HELLO, WAIT_SEATS };
static enum Phase phase;
static int screen;
static char address[16] = "127.0.0.1";
static const char *message;
static int replace_address;
/* Window messages preserve short taps and keep 3 and Backspace from
 * activating the game's Back binding while editing a network address. */
static SRWLOCK entry_lock = SRWLOCK_INIT;
static volatile LONG editing;
static int seats,field,replace_field,hosting;
static char server_name[16];
static char draft[4][128],display_value[132];
static const char profile[]=".\\online.ini";
static const char config[]=".\\lan_server.ini";
static const char *field_names[]={"Player name","Password","Server name","Max players  (2 to 4)"};
static char directory_host[128];
static int field_count(void) { return lan_menu ? (local_server ? 3 : 2) : local_server ? 4 : hosting || dedicated ? 3 : 2; }
static void host_summary(void)
{
    snprintf(host_info,sizeof host_info,"%.15s   /   Up to %d players   /   %s",server_name,seats,
             server_password[0] ? "Locked":"Open");
}

static char keys[64];
static unsigned queued;

int net_address_key(unsigned vk)
{
    if (!editing) return netplay_key(vk);
    if (editing==2) {
        char c=0;
        if (vk==VK_TAB || vk==VK_BACK || vk==VK_RETURN || vk==VK_ESCAPE) c=(char)vk;
        else if (vk>=VK_NUMPAD0 && vk<=VK_NUMPAD9) c=(char)('0'+vk-VK_NUMPAD0);
        else if (vk>='A' && vk<='Z') c=(char)(vk+(((GetKeyState(VK_SHIFT)<0) ^ (GetKeyState(VK_CAPITAL)&1)) ? 0 : 32));
        else if (vk>='0' && vk<='9') c=(char)vk;
        else if (vk==VK_SPACE) c=' ';
        else if (vk==VK_OEM_PERIOD || vk==VK_DECIMAL) c='.';
        else if (vk==VK_OEM_MINUS) c=GetKeyState(VK_SHIFT)<0 ? '_' : '-';
        else return vk!=VK_F11 && vk!=VK_F12;
        AcquireSRWLockExclusive(&entry_lock);
        if (queued<sizeof keys) keys[queued++]=c;
        ReleaseSRWLockExclusive(&entry_lock);
        return 1;
    }
    if (vk>=VK_F5 && vk<=VK_F7) {
        AcquireSRWLockExclusive(&entry_lock);
        if (queued<sizeof keys) keys[queued++]=(char)(1+vk-VK_F5);
        ReleaseSRWLockExclusive(&entry_lock);
        return 1;
    }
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
static DWORD started;
static unsigned retries;
static unsigned sent, received;
static char reply[HELLO_BYTES+PROOF_BYTES],hello[sizeof reply];
static unsigned target;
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
static int manual,show_error,check_address;

/* A community can publish its server addresses as DNS A records at one
 * configured name. DNS runs off the game thread. Only live protocol replies
 * enter the browser. Never accept a port or command from a directory. */
typedef struct {
    char host[128];
    struct in_addr ips[16];
    unsigned count;
    LONG generation;
} Directory;
static SRWLOCK directory_lock=SRWLOCK_INIT;
static Directory published;
static volatile LONG directory_generation;

static DWORD WINAPI directory_lookup(void *opaque)
{
    Directory *result=opaque;
    struct addrinfo hints={0},*list=NULL;
    WSADATA data;
    hints.ai_family=AF_INET;
    hints.ai_socktype=SOCK_DGRAM;
    if (!WSAStartup(MAKEWORD(2,2),&data)) {
        if (!getaddrinfo(result->host,NULL,&hints,&list)) {
            for (struct addrinfo *it=list;it && result->count<16;it=it->ai_next) {
                struct in_addr ip=((struct sockaddr_in*)it->ai_addr)->sin_addr;
                DWORD v=ntohl(ip.s_addr);
                if (!v || (v>>24)>=224 || (v&255)==255) continue;
                unsigned i=0;
                while (i<result->count && result->ips[i].s_addr!=ip.s_addr) i++;
                if (i==result->count) result->ips[result->count++]=ip;
            }
            freeaddrinfo(list);
        }
        WSACleanup();
    }
    AcquireSRWLockExclusive(&directory_lock);
    if (result->generation==directory_generation) published=*result;
    ReleaseSRWLockExclusive(&directory_lock);
    free(result);
    return 0;
}

static void search_directory(void)
{
    if (!dedicated || !directory_host[0]) return;
    Directory *request=calloc(1,sizeof *request);
    if (!request) return;
    strcpy_s(request->host,sizeof request->host,directory_host);
    request->generation=InterlockedIncrement(&directory_generation);
    HANDLE t=CreateThread(NULL,0,directory_lookup,request,0,NULL);
    if (t) CloseHandle(t);
    else free(request);
}

static void close_discovery(void)
{
    if (discovery!=INVALID_SOCKET) closesocket(discovery);
    discovery=INVALID_SOCKET;
    InterlockedIncrement(&directory_generation);
    nservers=selected=0;
    discovery_line[0]=0;
    check_address=0;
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
        if (!hosting && !lan_menu) search_directory();
        last_probe=now-1200;
    }
    if (!hosting && now-last_probe>=1000) {
        char query[12]=LAN_PREFIX "?";
        last_probe=now;
        memcpy(query+8,&now,4);
        a.sin_port=htons(dedicated ? PARTY_PORT+1 : LAN_DISCOVERY_PORT);
        if (manual && check_address && InetPtonA(AF_INET,address,&a.sin_addr)==1) {
            sendto(discovery,query,sizeof query,0,(struct sockaddr*)&a,sizeof a);
            if (!--check_address && !show_error) message="No status yet. Try Join Game";
        }
#ifndef LAN_TEST_LOOPBACK
        a.sin_addr.s_addr=htonl(INADDR_BROADCAST);
        sendto(discovery,query,sizeof query,0,(struct sockaddr*)&a,sizeof a);
#endif
        if (dedicated && !lan_menu) {
            AcquireSRWLockShared(&directory_lock);
            if (published.generation==directory_generation)
                for (unsigned i=0;i<published.count;i++) {
                    a.sin_addr=published.ips[i];
                    sendto(discovery,query,sizeof query,0,(struct sockaddr*)&a,sizeof a);
                }
            ReleaseSRWLockShared(&directory_lock);
        }
#ifdef LAN_TEST_LOOPBACK
        /* A configured directory must resolve successfully in the DNS test. */
        if (!dedicated || !directory_host[0])
#endif
        {
            a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
            sendto(discovery,query,sizeof query,0,(struct sockaddr*)&a,sizeof a);
        }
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
            /* Names use at most 15 bytes. Old browsers already clear byte 27. */
            buf[27]=server_password[0]!=0;
            memcpy(buf+28,&instance,4);
            sendto(discovery,buf,32,0,(struct sockaddr*)&a,sizeof a);
        } else {
            if (n!=(dedicated ? 36 : 32) || memcmp(buf,LAN_PREFIX "!",8) || memcmp(buf+8,&last_probe,4)) continue;
            int locked=n==36 ? buf[34]!=0 : buf[27]==1;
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
            servers[i].capacity=n==36 ? (buf[33]>=2 && buf[33]<=4 ? buf[33] : 2) : 2;
            servers[i].occupied=n==36 ? (unsigned char)buf[32] : 1;
            servers[i].locked=locked;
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
        show_error=0;
        manual=check_address=0;
        replace_address=1;
        selected=(selected+nservers+step)%nservers;
    }
    if (manual) {
        struct in_addr ip;
        discovery_line[0]=0;
        if (InetPtonA(AF_INET,address,&ip)==1) {
            for (unsigned i=0;i<nservers;i++) {
                Server *item=&servers[i];
                if (item->ip.s_addr!=ip.s_addr) continue;
                snprintf(discovery_line,sizeof discovery_line,"%.15s%s   %d/%d   %lu ms",
                         item->name,item->locked?" *":"",item->occupied,item->capacity,item->ping);
                break;
            }
        }
        return;
    }
    if (!nservers) {
        if (discovery_line[0] && !manual) strcpy_s(address,sizeof address,"127.0.0.1");
        discovery_line[0]=0;
        return;
    }
    selected%=nservers;
    Server *s=&servers[selected];
    InetNtopA(AF_INET,&s->ip,address,sizeof address);
    snprintf(discovery_line,sizeof discovery_line,"%u/%u   %s%s   %d/%d   %lu ms",selected+1,nservers,s->name,s->locked?" *":"",s->occupied,s->capacity,(unsigned long)s->ping);
}

static void release_launch(void)
{
    if (ready_event) CloseHandle(ready_event);
    if (server_process) CloseHandle(server_process);
    ready_event=server_process=NULL;
}

static void reset(const char *status)
{
    release_lobby();
    release_launch();
    if (sock != INVALID_SOCKET) lan_close(sock);
    sock = INVALID_SOCKET;
    phase = IDLE;
    show_error=status!=NULL;
    message = status;
}

static void host_address(void)
{
        char name[256];
        struct addrinfo hints = {0}, *list = NULL;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        manual=show_error=0;
        strcpy_s(address,sizeof address,"127.0.0.1");
        if (!gethostname(name,sizeof name) && !getaddrinfo(name,NULL,&hints,&list)) {
            InetNtopA(AF_INET,&((struct sockaddr_in*)list->ai_addr)->sin_addr,address,sizeof address);
            freeaddrinfo(list);
        }
}

static void retry_join(int error);

static void begin_transport(int host,int use_enet)
{
    struct sockaddr_in a = {0};

    u_long nonblock = 1;
    a.sin_family = AF_INET;

    a.sin_port = htons(dedicated ? PARTY_PORT : LAN_PORT);

    if (local_server) a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    else if (!host && (InetPtonA(AF_INET,address,&a.sin_addr)!=1 || !a.sin_addr.s_addr)) {
        reset("Enter a valid IPv4 address");
        return;
    }
    hosting = host;
    if (use_enet && dedicated && !local_server && !hosting) {
        sock=lan_dial(&a);
        if (sock!=INVALID_SOCKET) {
            phase=DIAL_ENET;
            started=GetTickCount();
            message="Connecting via ENet...";
            fprintf(stderr,"[LAN] ENet %s:%d\n",address,PARTY_PORT+1);
            return;
        }
    }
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
        fprintf(stderr,"[LAN] Connecting TCP %s:%d attempt %u\n",
                local_server ? "127.0.0.1" : address,ntohs(a.sin_port),retries+1);
        if (connect(sock,(struct sockaddr*)&a,sizeof a)) {
            int error=WSAGetLastError();
            if (error!=WSAEWOULDBLOCK && error!=WSAEINPROGRESS && error!=WSAEALREADY) {
                retry_join(error);
                return;
            }
        }
        phase = CONNECTING;
        message = "Connecting to host...";
    }
    started = GetTickCount();
}

static void begin(int host) { begin_transport(host,1); }

static void launch_server(void)
{
    char event[64],cmd[160];
    PROCESS_INFORMATION pi={0};
    snprintf(event,sizeof event,"Local\\MOHEAReady%s%lu_%lu",lan_menu ? "LAN" : "Host",GetCurrentProcessId(),GetTickCount());
    snprintf(cmd,sizeof cmd,"lan_server.exe lan_server.ini %s",event);
    {
        lobby=lan_lobby_map(event,&lobby_handle);
        if (!lobby) { reset("Cannot create LAN lobby"); return; }
        memset(lobby,0,sizeof *lobby);
        strcpy_s(lobby->name,sizeof lobby->name,server_name);
    }
    ready_event=CreateEventA(NULL,TRUE,FALSE,event);
    /* Only the spawned server needs this session password. Do not write
     * it to the INI, process arguments or logs. */
    if (!ready_event || !SetEnvironmentVariableA(event,server_password)) {
        reset("Cannot prepare local server");
        return;
    }
    /* A shortcut can set any working directory. Execute only our sibling server. */
    wchar_t server[MAX_PATH];
    DWORD len=GetModuleFileNameW(NULL,server,MAX_PATH);
    wchar_t *leaf=len && len<MAX_PATH ? wcsrchr(server,L'\\') : NULL;
    if (!leaf || wcscpy_s(leaf+1,MAX_PATH-(leaf+1-server),L"lan_server.exe")) {
        SetEnvironmentVariableA(event,NULL);
        reset("Cannot locate local server");
        return;
    }
    STARTUPINFOW server_si={sizeof server_si};
    wchar_t server_cmd[512];
    swprintf_s(server_cmd,512,L"%hs",cmd);
    BOOL launched=CreateProcessW(server,server_cmd,NULL,NULL,FALSE,
                                 CREATE_NO_WINDOW,NULL,NULL,&server_si,&pi);
    SetEnvironmentVariableA(event,NULL);
    if (!launched) {
        reset("Cannot launch lan_server.exe");
        return;
    }
    CloseHandle(pi.hThread);
    server_process=pi.hProcess;
    started=GetTickCount();
    phase=STARTING;
    message=lan_menu ? "Starting LAN game..." : "Starting dedicated server...";
}

static void retry_join(int error)
{
    static char status[64];
    const char *reason="Connect failed";
    switch (error) {
    case WSAETIMEDOUT: reason="Timed out"; break;
    case WSAECONNREFUSED: reason="Refused"; break;
    case WSAENETUNREACH:
    case WSAEHOSTUNREACH: reason="No route"; break;
    case WSAEACCES: reason="Access denied"; break;
    }
    snprintf(status,sizeof status,"TCP %d: %s (%d)",dedicated ? PARTY_PORT : LAN_PORT,reason,error);
    fprintf(stderr,"[LAN] %s\n",status);
    reset(status);
    if (hosting || local_server || retries>=2) return;
    phase=RETRY;
    started=GetTickCount();
    message=++retries==1 ? "Retrying connection   1 / 2" : "Retrying connection   2 / 2";
}

static void poll_lobby(void)
{
    if (phase==RETRY) {
        if (GetTickCount()-started>=1000*retries) begin(0);
        return;
    }
    if (phase==STARTING) {
        if (WaitForSingleObject(server_process,0)==WAIT_OBJECT_0)
            reset("Check server settings or port 27962");
        else if (WaitForSingleObject(ready_event,0)==WAIT_OBJECT_0) {
            release_launch();
            begin(0);
        } else if (GetTickCount()-started>10000) reset("Server startup timed out");
        return;
    }
    if (phase == IDLE) return;
    if (phase==DIAL_ENET) {
        int state=lan_connected(sock,0);
        if (!state && GetTickCount()-started<2500) return;
        if (state!=1) {
            lan_close(sock);
            sock=INVALID_SOCKET;
            fprintf(stderr,"[LAN] ENet unavailable, using TCP\n");
            begin_transport(0,0);
            return;
        }
        started=GetTickCount();
        fprintf(stderr,"[LAN] ENet connected\n");
    }
    if (phase==WAIT_SEATS) {
        int n=lan_read(sock,(char*)&members+received,(int)(sizeof members-received),0);
        if (n<0 && WSAGetLastError()==WSAEWOULDBLOCK) return;
        if (n<=0) goto failed;
        received+=n;
        if (received<sizeof members) return;
        release_lobby();
        u_long blocking=0;
        if ((!lan_is_enet(sock) && ioctlsocket(sock,FIONBIO,&blocking)) || !netplay_attach_party(sock,&members)) goto failed;
        sock=INVALID_SOCKET;
        InterlockedExchange(&editing,0);
        close_discovery();
        enter_setup=1;
        phase=IDLE;
        screen=0;
        return;
    }
    if (phase != LISTENING && GetTickCount()-started > 10000) {
        if (phase==CONNECTING) retry_join(WSAETIMEDOUT);
        else reset("Game handshake timed out");
        return;
    }
    if (phase == LISTENING) {
        SOCKET s = accept(sock,NULL,NULL);
        if (s == INVALID_SOCKET) {
            if (WSAGetLastError()!=WSAEWOULDBLOCK) reset("Failed to accept player.");
            return;
        }
        lan_close(sock);
        sock = s;
    } else if (phase == CONNECTING) {
        fd_set w, e;
        struct timeval zero = {0};
        FD_ZERO(&w);
        FD_SET(sock,&w);
        e = w;
        int n = select(0,NULL,&w,&e,&zero);
        if (!n) return;
        int error=0,len=sizeof error;
        if (n<0 || getsockopt(sock,SOL_SOCKET,SO_ERROR,(char*)&error,&len))
            error=WSAGetLastError();
        if (error || FD_ISSET(sock,&e)) {
            retry_join(error ? error : WSAECONNABORTED);
            return;
        }
        fprintf(stderr,"[LAN] TCP connected, checking protocol %d\n",LAN_VERSION);
    }
    if (phase != HELLO) {
        phase = HELLO;
        sent = received = 0;
        started = GetTickCount();
        message = "Checking game protocol...";
        target=HELLO_BYTES;
        if (!lan_hello(hello,dedicated ? 'P' : hosting ? 'H' : 'J',local_name)) { reset("Local handshake init failed"); return; }
    }
    const char *expected = dedicated ? LAN_PREFIX "S" : hosting ? LAN_PREFIX "J" : LAN_PREFIX "H";
    if (sent < target) {
        int n = lan_write(sock,hello+sent,(int)(target-sent));
        if (n == SOCKET_ERROR && WSAGetLastError()==WSAEWOULDBLOCK) return;
        if (n<=0) goto failed;
        sent += n;
    }
    if (received < target) {
        int n = lan_read(sock,reply+received,(int)(target-received),0);
        if (n == SOCKET_ERROR && WSAGetLastError()==WSAEWOULDBLOCK) return;
        if (n<=0) goto failed;
        received += n;
        if (memcmp(reply,expected,received<8 ? received : 8)) {
            reset("Wrong server or game version");
            return;
        }
    }
    if (sent==target && received==target) {
        const char *password=server_password;
        if (target==HELLO_BYTES) {
            if (!lan_proof(hello+HELLO_BYTES,hello,reply,password)) {
                reset("Local authentication failed");
                return;
            }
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
    fprintf(stderr,"[LAN] Session closed phase=%d received=%u\n",phase,received);
    reset(phase==WAIT_SEATS ? "Server closed lobby" : "Handshake interrupted");
}


/* The game dispatches APT callbacks and frame ticks on the same thread. */
static void edit_key(char c);
extern volatile LONG g_online_back_presses;
static LONG page_back;
int net_menu_command(const char *name)
{
    if (strncmp(name,"LAN",3)) return 0;
    page_back=g_online_back_presses;
    fprintf(stderr,"[LAN] %s\n",name);
    if (!strcmp(name,"LANOnline") || !strcmp(name,"LANLocal") ||
        !strcmp(name,"LANDedicated") || !strcmp(name,"LANBack")) {
        InterlockedExchange(&editing,0);
        close_discovery();
        reset(NULL);
        if (screen>0) WSACleanup();
        screen=0;
        local_server=hosting=0;
        SecureZeroMemory(draft,sizeof draft);
        AcquireSRWLockExclusive(&entry_lock);
        SecureZeroMemory(keys,sizeof keys);
        queued=0;
        ReleaseSRWLockExclusive(&entry_lock);
        SecureZeroMemory(server_password,sizeof server_password);
        dedicated=!strcmp(name,"LANDedicated");
        section=dedicated ? "DEDICATED" : !strcmp(name,"LANLocal") ? "LAN" : "ONLINE";
        return 1;
    }
    if (!strcmp(name,"LANHost") || !strcmp(name,"LANJoin") ||
        !strcmp(name,"LANServerHost") || !strcmp(name,"LANServerJoin")) {
        WSADATA data;
        extern int netplay_active;
        if (screen) return 1;
        section=NULL;
        lan_menu=strncmp(name,"LANServer",9)!=0;
        dedicated=1; /* Both browsers use the party transport. */
        local_server=!strcmp(name,"LANServerHost") || !strcmp(name,"LANHost");
        if (netplay_active) {
            screen = -1;
            message = "Already connected";
            return 1;
        }
        netplay_name(local_name);
        const char *pw=getenv("MOHEA_PASSWORD");
        snprintf(server_password,sizeof server_password,"%s",pw ? pw : "");
        const char *display=getenv("MOHEA_SERVER_NAME");
        if (!display || !*display || strspn(display,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_")!=strlen(display))
            display=local_name;
        GetPrivateProfileStringA("LAN","Name",display,server_name,sizeof server_name,profile);
        hosting = 0;
        if (lan_menu) directory_host[0]=0;
        else GetPrivateProfileStringA("Dedicated","Directory","",directory_host,sizeof directory_host,profile);
        screen = WSAStartup(MAKEWORD(2,2),&data) ? -1 : 1;
        manual=show_error=0;
        strcpy_s(address,sizeof address,"127.0.0.1");
        if (screen<0) message = "Network unavailable";
        else if (hosting || local_server) {
            host_address();
            seats=PARTY_MAX;
            if (!lan_menu && local_server) {
                GetPrivateProfileStringA("Server","Name","LAN Server",server_name,sizeof server_name,config);
                GetPrivateProfileStringA("Server","Password","",server_password,sizeof server_password,config);
                /* Players is the fixed roster for standalone servers. Old ZIPs
                 * shipped Players=2, which must not close a menu lobby. */
                seats=GetPrivateProfileIntA("Server","MenuCapacity",PARTY_MAX,config);
                if (seats<2 || seats>PARTY_MAX) seats=PARTY_MAX;
            }
            host_summary();
            message=host_info;
        } else {
            InterlockedExchange(&editing,1);
            const char *mode=dedicated && !lan_menu ? "Dedicated":"LAN";
            char saved[64];
            struct in_addr ip;
            if (GetPrivateProfileStringA(mode,"LastAddress","",saved,sizeof saved,profile) &&
                InetPtonA(AF_INET,saved,&ip)==1 && ip.s_addr) {
                strcpy_s(address,sizeof address,saved);
                manual=1;
            }
            replace_address = 1;
            message = "Type the host IPv4 address";
        }
    } else if (!strncmp(name,"LANNext",7) || !strncmp(name,"LANSave",7) ||
               !strncmp(name,"LANCancel",9)) {
        if (editing==2) edit_key(name[3]=='N' ? VK_TAB : name[3]=='S' ? VK_RETURN : VK_ESCAPE);
    } else if (!strncmp(name,"LANEdit",7)) {
        if (screen>0 && phase==IDLE && editing!=2) {
            strcpy_s(draft[0],128,local_name);
            strcpy_s(draft[1],128,server_password);
            strcpy_s(draft[2],128,dedicated && !local_server ? directory_host : server_name);
            snprintf(draft[3],128,"%d",seats);
            field=0;
            replace_field=1;
            InterlockedExchange(&editing,2);
        }
    } else if (!strcmp(name,"LANStartHost") || !strcmp(name,"LANStartJoin") ||
               !strcmp(name,"LANStartServerHost") || !strcmp(name,"LANStartServerJoin")) {
        if (lobby && phase==WAIT_SEATS && lobby->occupied>=2) {
            InterlockedExchange(&lobby->start,1);
        } else if (screen>0 && phase==IDLE && editing!=2) {
            show_error=0;
            retries=0;
            if (local_server) launch_server();
            else begin(hosting);
        }
    } else return 0;
    return 1;
}

const char *net_menu_value(const char *key)
{
    extern int netplay_active;
    static int resumed;
    if (!strcmp(key,"LANEditing")) {
        if (editing==2 && page_back!=g_online_back_presses) net_menu_command("LANCancel");
        return editing==2 ? "1" : "0";
    }
    if (!strncmp(key,"LANReturn",9)) {
        if (netplay_active || page_back==g_online_back_presses) return "0";
        const char *parent=key+9;
        if (!strcmp(parent,"Back")) net_menu_command("LANBack");
        else if (!strcmp(parent,"Online")) net_menu_command("LANOnline");
        else if (!strcmp(parent,"Local")) net_menu_command("LANLocal");
        else if (!strcmp(parent,"Dedicated")) net_menu_command("LANDedicated");
        else return "0";
        return "1";
    }
    if (!strcmp(key,"LANReady")) {
        if (!enter_setup || !netplay_active) return "0";
        enter_setup = 0;
        resumed = 1;
        fprintf(stderr,"[LAN] entering player setup in place\n");
        return "1";
    }
    if (!strcmp(key,"LANResume")) {
        extern void netplay_title_active(void);
        if (!netplay_active) netplay_title_active();
        fprintf(stderr,"[LAN] selecting player setup (%d)\n",resumed);
        if (resumed || !netplay_active) return "0";
        resumed = 1;
        return "1";
    }
    if (editing==2) {
        if (!strcmp(key,"LANHeading")) return "ONLINE SETTINGS";
        if (!strcmp(key,"LANAddress")) {
            static char field_title[64];
            snprintf(field_title,sizeof field_title,"%s    %d / %d",field==2 && dedicated && !local_server ? "Directory DNS" : field_names[field],field+1,field_count());
            return field_title;
        }
        if (!strcmp(key,"LANStatus")) {
            if (field==1) {
                if (!draft[1][0]) return "Open";
                size_t n=strlen(draft[1]);
                if (n>16) n=16;
                memset(display_value,'*',n);
                display_value[n]=0;
                return display_value;
            }
            const char *v=draft[field];
            if (strlen(v)>28) v+=strlen(v)-28;
            snprintf(display_value,sizeof display_value,"%.28s_",v);
            return display_value;
        }
        if (!strcmp(key,"LANHelp")) {
            if (field==2 && dedicated && !local_server) return "Optional server directory";
            if (field!=1 && !draft[field][0]) return "Enter a value to continue";
            return field==1 ? "Leave empty for an open game" : field==3 ?
                   "Choose 2, 3 or 4 players" : "Type a name   /   15 characters";
        }
        if (!strcmp(key,"LANHints")) return "Tab   Next     Enter   Save     Esc   Cancel";
    }
    if (phase==IDLE && editing==1 && !manual && nservers>1 && !show_error) {
        /* The highlighted row stays centred while the list scrolls. */
        static char rows[3][80],hint[80];
        int row=!strcmp(key,"LANAddress") ? 0 : !strcmp(key,"LANStatus") ? 1 :
                !strcmp(key,"LANHelp") ? 2 : -1;
        if (row>=0) {
            if (!row && nservers==2) return "Left / Right   Select server";
            Server *item=&servers[(selected+nservers+row-1)%nservers];
            snprintf(rows[row],80,"%s%.15s%s   %d/%d   %lu ms",row==1 ? ">  " : "",
                     item->name,item->locked?" *":"",item->occupied,item->capacity,item->ping);
            return rows[row];
        }
        if (!strcmp(key,"LANHints")) {
            snprintf(hint,sizeof hint,"%s    %u / %u    F5 Refresh",address,selected+1,nservers);
            return hint;
        }
    }
    if (!strcmp(key,"LANHints")) {
        if (phase==WAIT_SEATS && lobby && lobby->occupied>=2) return lan_menu ? "Select Host Game again to start" : "Select Start Server again to play";
        if (phase==WAIT_SEATS) return "Back to disconnect";
        if (lan_menu && local_server) return "Local network   /   2 to 4 players";
        if (phase!=IDLE) return "Back to cancel";
        if (local_server) return "Same network: use host LAN IP";
        if (hosting) return "Settings   /   Player and server";
        return "F5 Refresh   F6 Save IP   F7 Recall";
    }
    if (!strcmp(key,"LANHeading")) {
        if (section) return section;
        if (lan_menu) return local_server ? "HOST LAN GAME" : "LAN GAMES";
        if (dedicated) return local_server ? "HOST DEDICATED SERVER" : "DEDICATED SERVERS";
        return hosting ? "HOST LAN GAME" : "LAN GAMES";
    }
    if (!strcmp(key,"LANAddress")) {
        if (lan_menu && local_server) return address;
        if (local_server) return "Internet: share public IPv4";
        return address[0] ? address : "_";
    }
    if (!strcmp(key,"LANStatus") && phase==WAIT_SEATS) {
        static char wait[48];
        if (lobby) {
            snprintf(wait,sizeof wait,"%ld / %d players   /   %s",lobby->occupied,seats,
                     lobby->occupied>=2 ? "Ready to start" : "Waiting for players");
            return wait;
        }
        snprintf(wait,sizeof wait,"Waiting for players   %lus",(GetTickCount()-started)/1000);
        return wait;
    }
    if (!strcmp(key,"LANStatus") && !show_error && phase==IDLE && discovery_line[0]) return discovery_line;
    if (!strcmp(key,"LANStatus")) return message ? message : "";
    if (!strcmp(key,"LANHelp")) {
        if (lan_menu && local_server) return "Automatic LAN discovery";
        if (local_server) return "IPv4 only   /   UDP 27963   TCP 27962";
        if (hosting) return phase==IDLE ? "TCP 27960   /   UDP 27960" : host_info;
        if (manual) return dedicated ? "F5 Check server   /   ENet + TCP" : "F5 Check server   /   TCP 27960";
        if (discovery_line[0]) return dedicated ? "Left / Right    27962    * Locked" : "Left / Right    27960    * Locked";
        if (lan_menu) return "LAN   /   Automatic discovery";
        return dedicated ? "Dedicated   /   ENet + TCP" : "LAN   /   TCP 27960";
    }
    return netplay_label(key);
}

static void edit_key(char c)
{
    if (c==VK_TAB) {
        field=(field+1)%field_count();
        replace_field=1;
    } else if (c==VK_RETURN || c==VK_ESCAPE) {
        if (c==VK_RETURN) {
            if (!draft[0][0]) { field=0; return; }
            if ((local_server || hosting) && !draft[2][0]) { field=2; return; }
            if (!lan_menu && local_server && strcmp(draft[3],"2") && strcmp(draft[3],"3") && strcmp(draft[3],"4")) { field=3; return; }
            int saved=WritePrivateProfileStringA("Player","Name",draft[0],profile);
            if (hosting || (lan_menu && local_server)) saved &= WritePrivateProfileStringA("LAN","Name",draft[2],profile);
            if (!lan_menu && local_server) {
                saved &= WritePrivateProfileStringA("Server","Name",draft[2],config);
                saved &= WritePrivateProfileStringA("Server","MenuCapacity",draft[3],config);
            }
            strcpy_s(local_name,sizeof local_name,draft[0]);
            strcpy_s(server_password,sizeof server_password,draft[1]);
            if (!lan_menu && dedicated && !local_server) {
                saved &= WritePrivateProfileStringA("Dedicated","Directory",draft[2],profile);
                strcpy_s(directory_host,sizeof directory_host,draft[2]);
                close_discovery();
            } else strcpy_s(server_name,sizeof server_name,draft[2]);
            if (local_server && !lan_menu) seats=atoi(draft[3]);
            if (hosting || local_server) { host_summary(); message=host_info; }
            show_error=!saved;
            if (!saved) message="Could not save settings";
        }
        SecureZeroMemory(draft,sizeof draft);
        InterlockedExchange(&editing,!(hosting || local_server));
    } else {
        int dns=field==2 && dedicated && !local_server;
        if (c=='.' && !dns && field!=1) return;
        if (dns && (c==' ' || c=='_')) return;
        char *v=draft[field];
        if (replace_field && c!=VK_BACK) *v=0;
        replace_field=0;
        size_t n=strlen(v);
        if (c==VK_BACK) { if (n) v[n-1]=0; }
        else if (field==3) { if (c>='2' && c<='4') { v[0]=c; v[1]=0; } }
        else if (n<(dns ? 127 : field==1 ? 63 : 15)) { v[n]=c; v[n+1]=0; }
    }
}

void net_menu_frame(void)
{
    if (!screen) return;
    if (screen>0 && !local_server && ((hosting && phase==LISTENING) || (!hosting && phase==IDLE)))
        discover();
    poll_lobby();
    char typed[sizeof address]={0};
    AcquireSRWLockExclusive(&entry_lock);
    if (screen>0 && phase==IDLE) for (unsigned i=0;i<queued;i++) {
        if (editing==2) { edit_key(keys[i]); if (editing!=2) break; continue; }
        if (hosting || local_server) continue;
        const char *mode=dedicated && !lan_menu ? "Dedicated":"LAN";
        if (keys[i]==1) {
            close_discovery();
            show_error=0;
            check_address=manual ? 3 : 0;
            message=manual ? "Checking server..." : "Searching for games...";
            continue;
        }
        if (keys[i]==2) {
            struct in_addr ip;
            show_error=1;
            message=InetPtonA(AF_INET,address,&ip)==1 &&
                    WritePrivateProfileStringA(mode,"Favorite",address,profile) ?
                    "Address saved" : "Cannot save address";
            continue;
        }
        if (keys[i]==3) {
            char saved[16];
            if (GetPrivateProfileStringA(mode,"Favorite","",saved,sizeof saved,profile)) {
                strcpy_s(address,sizeof address,saved);
                manual=replace_address=1;
                check_address=0;
                discovery_line[0]=0;
                message="Saved server";
            } else message="No saved address";
            show_error=1;
            continue;
        }
        if (replace_address && keys[i]!=8) address[0]=0;
        show_error=0;
        manual=1;
        check_address=0;
        discovery_line[0]=0;
        replace_address=0;
        message = "Type the host IPv4 address";
        size_t n=strlen(address);
        if(keys[i]==8) { if(n) address[n-1]=0; }
        else if (n<15) {
            address[n]=keys[i];
            address[n+1]=0;
        }
        strcpy_s(typed,sizeof typed,address);
    }
    SecureZeroMemory(keys,sizeof keys);
    queued=0;
    ReleaseSRWLockExclusive(&entry_lock);
    struct in_addr ip;
    if (typed[0] && InetPtonA(AF_INET,typed,&ip)==1 && ip.s_addr)
        WritePrivateProfileStringA(dedicated && !lan_menu ? "Dedicated":"LAN",
                                   "LastAddress",typed,profile);
}
