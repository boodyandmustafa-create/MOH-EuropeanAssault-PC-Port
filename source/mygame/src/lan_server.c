/* Console session server. No game assets required. The elected leader
 * supplies actor snapshots. All peers receive the same controller inputs. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "net_protocol.h"
#include "lan_party.h"

static volatile LONG kick,quit;
static DWORD WINAPI admin(void *unused)
{
    char line[128];
    (void)unused;
    while (fgets(line,sizeof line,stdin)) {
        int n;
        if (!strncmp(line,"stop",4)) { InterlockedExchange(&quit,1); break; }
        if (sscanf(line,"kick %d",&n)==1 && n>=1 && n<=PARTY_MAX) InterlockedExchange(&kick,n);
        else puts("Commands: kick 1..4, stop");
    }
    return 0;
}

static void drop(SOCKET *seats,int i)
{
    if (seats[i]!=INVALID_SOCKET) {
        closesocket(seats[i]);
        seats[i]=INVALID_SOCKET;
        printf("Seat %d disconnected\n",i+1);
    }
}

int main(int argc,char **argv)
{
    char path[MAX_PATH],name[16],password[128];
    DWORD len=GetFullPathNameA(argc>1 ? argv[1] : "lan_server.ini",MAX_PATH,path,NULL);
    if (!len || len>=MAX_PATH) return 1;
    GetPrivateProfileStringA("Server","Name","LAN Server",name,sizeof name,path);
    GetPrivateProfileStringA("Server","Password","",password,sizeof password,path);
    int count=GetPrivateProfileIntA("Server","Players",2,path);
    if (count!=2 && count!=4) { fputs("Players must be 2 or 4\n",stderr); return 1; }
    WSADATA data;
    if (WSAStartup(MAKEWORD(2,2),&data)) return 1;
    SOCKET listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    struct sockaddr_in address={0};
    address.sin_family=AF_INET;
    address.sin_port=htons(PARTY_PORT);
    address.sin_addr.s_addr=htonl(LAN_BIND);
    if (bind(listener,(struct sockaddr*)&address,sizeof address) || listen(listener,4)) {
        fprintf(stderr,"Cannot listen on TCP %d (%d)\n",PARTY_PORT,WSAGetLastError());
        return 1;
    }
    SOCKET browser=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    address.sin_port=htons(PARTY_PORT+1);
    if (browser!=INVALID_SOCKET && bind(browser,(struct sockaddr*)&address,sizeof address)) {
        closesocket(browser);
        browser=INVALID_SOCKET;
    }
    DWORD instance=GetTickCount()^GetCurrentProcessId();
    setvbuf(stdout,NULL,_IONBF,0);
    printf("%s | TCP %d | %d seats | kick N or stop\n",name,PARTY_PORT,count);
    HANDLE thread=CreateThread(NULL,0,admin,NULL,0,NULL);
    if (thread) CloseHandle(thread);
    while (!quit) {
        SOCKET seats[PARTY_MAX];
        PartyRoster roster={0};
        roster.count=(unsigned char)count;
        for (int i=0;i<count;i++) seats[i]=INVALID_SOCKET;
        for (;;) {
            int k=InterlockedExchange(&kick,0);
            if (k && k<=count) drop(seats,k-1);
            fd_set readset;
            FD_ZERO(&readset);
            FD_SET(listener,&readset);
            if (browser!=INVALID_SOCKET) FD_SET(browser,&readset);
            int vacant=-1;
            for (int i=count-1;i>=0;i--) {
                if (seats[i]==INVALID_SOCKET) vacant=i;
                else FD_SET(seats[i],&readset);
            }
            if (vacant<0 || quit) break;
            struct timeval timeout={0,200000};
            if (select(0,&readset,NULL,NULL,&timeout)<=0) continue;
            for (int i=0;i<count;i++)
                if (seats[i]!=INVALID_SOCKET && FD_ISSET(seats[i],&readset)) drop(seats,i);
            if (browser!=INVALID_SOCKET && FD_ISSET(browser,&readset)) {
                char msg[36]={0};
                struct sockaddr_in src;
                int size=sizeof src;
                if (recvfrom(browser,msg,sizeof msg,0,(struct sockaddr*)&src,&size)==12 &&
                    !memcmp(msg,LAN_PREFIX "?",8)) {
                    msg[7]='!';
                    strncpy(msg+12,name,15);
                    memcpy(msg+28,&instance,4);
                    for (int i=0;i<count;i++) msg[32]+=seats[i]!=INVALID_SOCKET;
                    msg[33]=(char)count;
                    msg[34]=password[0]!=0;
                    sendto(browser,msg,sizeof msg,0,(struct sockaddr*)&src,size);
                }
            }
            if (!FD_ISSET(listener,&readset)) continue;
            SOCKET s=accept(listener,NULL,NULL);
            if (s==INVALID_SOCKET) continue;
            int ms=5000,yes=1;
            setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
            setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,(char*)&ms,sizeof ms);
            setsockopt(s,IPPROTO_TCP,TCP_NODELAY,(char*)&yes,sizeof yes);
            if (!party_auth(s,1,name,password,roster.names[vacant])) {
                closesocket(s);
                puts("Admission failed");
                continue;
            }
            ms=30000;
            setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
            seats[vacant]=s;
            printf("Seat %d: %s\n",vacant+1,roster.names[vacant]);
        }
        for (int i=0;i<count && !quit;i++) {
            roster.seat=(unsigned char)i;
            if (!party_io(seats[i],&roster,sizeof roster,1)) drop(seats,i);
        }
        ULONGLONG previous=GetTickCount64()*60/1000;
        for (uint32_t tick=1;!quit;tick++) {
            PartyStep frame={0};
            int connected=0;
            int k=InterlockedExchange(&kick,0);
            if (k && k<=count) drop(seats,k-1);
            for (int i=0;i<count;i++) {
                PartyInput *input=&frame.input[i];
                if (seats[i]==INVALID_SOCKET) continue;
                if (!party_io(seats[i],input,sizeof *input,0) || input->step!=tick || input->count>count) {
                    memset(input,0,sizeof *input);
                    drop(seats,i);
                    continue;
                }
                if (!connected++) frame.leader=(unsigned char)i;
                frame.connected|=1u<<i;
            }
            /* Advance every simulation by the same number of 60 Hz ticks. */
            ULONGLONG now=GetTickCount64()*60/1000;
            ULONGLONG elapsed=now-previous;
            previous=now;
            frame.elapsed=(unsigned char)(elapsed>6 ? 6 : elapsed ? elapsed : 1);
            if (connected<2 || (connected<count && frame.input[frame.leader].screen!=4)) break;
            for (int i=0;i<count;i++)
                if (seats[i]!=INVALID_SOCKET && !party_io(seats[i],&frame,sizeof frame,1)) drop(seats,i);
        }
        for (int i=0;i<count;i++) drop(seats,i);
        puts("Session ended");
    }
    if (browser!=INVALID_SOCKET) closesocket(browser);
    closesocket(listener);
    WSACleanup();
    return 0;
}
