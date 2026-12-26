/* The local simulation worker owns match state when enabled. In relay
 * mode a player supplies it. All instances receive identical inputs. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "net_protocol.h"
#include "lan_party.h"
#include "lan_owner.h"

static volatile LONG kick,quit,report;
static void report_seats(const PartyRoster *roster, const SOCKET *seats)
{
    if (!InterlockedExchange(&report,0)) return;
    for (int i=0;i<roster->count;i++)
        printf("%d  %.15s\n",i+1,seats[i]==INVALID_SOCKET ? "vacant" : roster->names[i]);
}
static DWORD WINAPI admin(void *unused)
{
    char line[128];
    (void)unused;
    while (fgets(line,sizeof line,stdin)) {
        int n;
        if (!strncmp(line,"stop",4)) { InterlockedExchange(&quit,1); break; }
        if (!strncmp(line,"status",6)) { InterlockedExchange(&report,1); continue; }
        if (sscanf(line,"kick %d",&n)==1 && n>=1 && n<=PARTY_MAX) InterlockedExchange(&kick,n);
        else puts("Commands: status, kick 1..4, stop");
    }
    return 0;
}

static void drop(SOCKET *seats,int i)
{
    if (seats[i]!=INVALID_SOCKET) {
        lan_close(seats[i]);
        seats[i]=INVALID_SOCKET;
        printf("Seat %d disconnected\n",i+1);
    }
}

/* The simulation is at a barrier. A reconnecting process either needs
 * this tick or lost the reply for the immediately preceding tick. */
static SOCKET resume_seat(SOCKET listener,const unsigned char *ticket,uint32_t tick,PartyStep *last)
{
    DWORD start=GetTickCount();
    while (!quit && GetTickCount()-start<1800) {
        fd_set pending;
        FD_ZERO(&pending);
        FD_SET(listener,&pending);
        struct timeval timeout={0,100000};
        if (select(0,&pending,NULL,NULL,&timeout)<=0) continue;
        SOCKET s=accept(listener,NULL,NULL);
        if (s==INVALID_SOCKET) continue;
        int ms=400,yes=1;
        setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
        setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,(char*)&ms,sizeof ms);
        setsockopt(s,IPPROTO_TCP,TCP_NODELAY,(char*)&yes,sizeof yes);
        PartyResume req;
        if (party_io(s,&req,sizeof req,0) && !memcmp(ticket,req.ticket,16) &&
            (req.step==0 || req.step==tick || (tick>1 && req.step==tick-1))) {
            unsigned char ack=!req.step ? 3 : req.step==tick ? 1 : 2;
            if (party_io(s,&ack,1,1) &&
                (ack==3 ? party_io(s,&tick,sizeof tick,1) : ack==1 || party_io(s,last,sizeof *last,1))) {
                ms=30000;
                setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
                setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,(char*)&ms,sizeof ms);
                return s;
            }
        }
        closesocket(s);
    }
    return INVALID_SOCKET;
}

/* In a live round an absent client no longer owns an input barrier.
 * Poll only complete ticket requests. Partial connections cannot pause play. */
typedef struct { SOCKET socket; DWORD started; } ReturnRequest;

static void poll_return(SOCKET listener,ReturnRequest *pending,SOCKET *seats,
                        unsigned char tickets[][16],int count,unsigned vacant,uint32_t tick)
{
    if (!vacant) return;
    if (pending->socket==INVALID_SOCKET) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(listener,&rd);
        struct timeval zero={0};
        if (select(0,&rd,NULL,NULL,&zero)!=1) return;
        pending->socket=accept(listener,NULL,NULL);
        pending->started=GetTickCount();
    }
    SOCKET s=pending->socket;
    if (s==INVALID_SOCKET) return;
    PartyResume req;
    u_long available=0;
    if (!ioctlsocket(s,FIONREAD,&available) && available<sizeof req &&
        GetTickCount()-pending->started<500) return;
    pending->socket=INVALID_SOCKET;
    if (available>=sizeof req && recv(s,(char*)&req,sizeof req,0)==sizeof req && !req.step) {
        for (int i=0;i<count;i++) {
            if (!(vacant&(1u<<i)) || seats[i]!=INVALID_SOCKET ||
                memcmp(req.ticket,tickets[i],sizeof req.ticket)) continue;
            int ms=3000,yes=1;
            setsockopt(s,IPPROTO_TCP,TCP_NODELAY,(char*)&yes,sizeof yes);
            setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
            setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,(char*)&ms,sizeof ms);
            unsigned char ack=3;
            if (party_io(s,&ack,1,1) && party_io(s,&tick,sizeof tick,1)) {
                seats[i]=s;
                printf("Seat %d rejoined at step %u\n",i+1,tick);
                return;
            }
            break;
        }
    }
    closesocket(s);
}

int main(int argc,char **argv)
{
    char path[MAX_PATH],name[16],password[128];
    DWORD len=GetFullPathNameA(argc>1 ? argv[1] : "lan_server.ini",MAX_PATH,path,NULL);
    if (!len || len>=MAX_PATH) return 1;
    GetPrivateProfileStringA("Server","Name","LAN Server",name,sizeof name,path);
    GetPrivateProfileStringA("Server","Password","",password,sizeof password,path);
    int count=GetPrivateProfileIntA("Server","Players",2,path);
    static const char lan_prefix[]="Local\\MOHEAReadyLAN";
    int local_lan=argc==3 && !strncmp(argv[2],lan_prefix,sizeof lan_prefix-1);
    static const char host_prefix[]="Local\\MOHEAReadyHost";
    int menu_host=argc==3 && !strncmp(argv[2],host_prefix,sizeof host_prefix-1);
    LanLobby *lobby=(local_lan || menu_host) ? lan_lobby_map(argv[2],NULL) : NULL;
    if ((local_lan || menu_host) && !lobby) return 1;
    if (lobby) {
        count=menu_host ? GetPrivateProfileIntA("Server","MenuCapacity",PARTY_MAX,path) : PARTY_MAX;
        if (count<2 || count>PARTY_MAX) count=PARTY_MAX;
        snprintf(name,sizeof name,"%.15s",lobby->name);
    }
    if (count<2 || count>PARTY_MAX) { fputs("Players must be 2, 3 or 4\n",stderr); return 1; }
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
    DWORD instance=GetTickCount()^GetCurrentProcessId();
    setvbuf(stdout,NULL,_IONBF,0);
    printf("%s | TCP %d | %d seats | kick N or stop\n",name,PARTY_PORT,count);
    /* A menu-launched server lives for one session. Signal only after bind. */
    int once=argc==3 && !strncmp(argv[2],"Local\\MOHEAReady",15);
    int simulation=!once && GetPrivateProfileIntA("Server","Simulation",0,path)==1;
    SOCKET sim_listener=INVALID_SOCKET;
    if (simulation) {
        sim_listener=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        address.sin_port=htons(SIM_PORT);
        address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        if (sim_listener==INVALID_SOCKET || bind(sim_listener,(struct sockaddr*)&address,sizeof address) ||
            listen(sim_listener,1)) { fprintf(stderr,"Simulation port unavailable\n"); return 1; }
        printf("Waiting for local game simulation on %d\n",SIM_PORT);
    }
    if (once) {
        password[0]=0;
        if (GetEnvironmentVariableA(argv[2],password,sizeof password)>=sizeof password) return 1;
        SetEnvironmentVariableA(argv[2],NULL);
    }
    SOCKET browser=lan_listen(PARTY_PORT+1,name,count,password[0]!=0,instance);
    if (browser!=INVALID_SOCKET) printf("ENet and discovery on UDP %d\n",PARTY_PORT+1);
    else fprintf(stderr,"ENet unavailable, TCP only\n");
    if (once) {
        HANDLE ready=OpenEventA(EVENT_MODIFY_STATE,FALSE,argv[2]);
        if (!ready) return 1;
        SetEvent(ready);
        CloseHandle(ready);
    }
    DWORD launched=GetTickCount();
    int admitted=0;
    HANDLE thread=once ? NULL : CreateThread(NULL,0,admin,NULL,0,NULL);
    if (thread) CloseHandle(thread);
    while (!quit) {
        SOCKET seats[PARTY_MAX],worker=INVALID_SOCKET;
        PartyRoster roster={0};
        roster.count=(unsigned char)count;
        roster.simulation=(unsigned char)simulation;
        for (int i=0;i<count;i++) seats[i]=INVALID_SOCKET;
        for (;;) {
            report_seats(&roster,seats);
            int k=InterlockedExchange(&kick,0);
            if (k && k<=count) drop(seats,k-1);
            fd_set readset;
            FD_ZERO(&readset);
            FD_SET(listener,&readset);
            if (simulation) FD_SET(worker==INVALID_SOCKET ? sim_listener : worker,&readset);
            if (browser!=INVALID_SOCKET) FD_SET(browser,&readset);
            int vacant=-1,occupied=0;
            for (int i=count-1;i>=0;i--) {
                if (seats[i]==INVALID_SOCKET) vacant=i;
                else {
                    occupied++;
                    if (!lan_is_enet(seats[i])) FD_SET(seats[i],&readset);
                }
            }
            if (lobby) {
                InterlockedExchange(&lobby->occupied,occupied);
                if (InterlockedExchange(&lobby->start,0) && occupied>=2 && seats[0]!=INVALID_SOCKET) {
                    /* A departure can leave a hole. Seats have not been
                     * assigned to clients yet, so compact before tickets. */
                    int next=0;
                    for (int i=0;i<count;i++) if (seats[i]!=INVALID_SOCKET) {
                        if (next!=i) {
                            seats[next]=seats[i];
                            seats[i]=INVALID_SOCKET;
                            memcpy(roster.names[next],roster.names[i],sizeof roster.names[i]);
                        }
                        next++;
                    }
                    count=next;
                    roster.count=(unsigned char)next;
                    break;
                }
            }
            if (once && seats[0]==INVALID_SOCKET && (admitted || GetTickCount()-launched>15000)) quit=1;
            if (quit || (vacant<0 && (!simulation || worker!=INVALID_SOCKET))) break;
            if (vacant<0) FD_CLR(listener,&readset);
            struct timeval timeout={0,20000};
            if (select(0,&readset,NULL,NULL,&timeout)<0) continue;
            lan_service(occupied,vacant>=0 && (!once || admitted));
            for (int i=0;i<count;i++)
                if (seats[i]!=INVALID_SOCKET && (lan_is_enet(seats[i]) ?
                    lan_pending(seats[i]) : FD_ISSET(seats[i],&readset))) drop(seats,i);
            if (once && admitted && seats[0]==INVALID_SOCKET) { quit=1; break; }
            if (simulation && worker!=INVALID_SOCKET && FD_ISSET(worker,&readset)) {
                closesocket(worker);
                worker=INVALID_SOCKET;
            } else if (simulation && worker==INVALID_SOCKET && FD_ISSET(sim_listener,&readset)) {
                SOCKET w=accept(sim_listener,NULL,NULL);
                if (w!=INVALID_SOCKET) {
                    char identity[16];
                    int ms=5000,yes=1;
                    setsockopt(w,IPPROTO_TCP,TCP_NODELAY,(char*)&yes,sizeof yes);
                    setsockopt(w,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
                    setsockopt(w,SOL_SOCKET,SO_SNDTIMEO,(char*)&ms,sizeof ms);
                    if (party_auth(w,1,name,password,identity)) {
                        worker=w;
                        ms=30000;
                        setsockopt(w,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
                        puts("Local simulation connected");
                    } else closesocket(w);
                }
            }
            if (vacant<0) continue;
            SOCKET s=lan_accept();
            if (s==INVALID_SOCKET && FD_ISSET(listener,&readset)) s=accept(listener,NULL,NULL);
            if (s==INVALID_SOCKET) continue;
            if (once && !admitted) {
                struct sockaddr_in remote;
                int len=sizeof remote;
                if (getpeername(s,(struct sockaddr*)&remote,&len) ||
                    remote.sin_addr.s_addr!=htonl(INADDR_LOOPBACK)) { closesocket(s); continue; }
            }
            int ms=5000,yes=1;
            if (!lan_is_enet(s)) {
                setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
                setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,(char*)&ms,sizeof ms);
                setsockopt(s,IPPROTO_TCP,TCP_NODELAY,(char*)&yes,sizeof yes);
            }
            if (!party_auth(s,1,name,password,roster.names[vacant])) {
                lan_close(s);
                puts("Admission failed");
                continue;
            }
            ms=30000;
            if (lan_is_enet(s)) lan_timeout(s,ms);
            else setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
            admitted=1;
            seats[vacant]=s;
            printf("Seat %d: %s (%s)\n",vacant+1,roster.names[vacant],lan_is_enet(s)?"ENet":"TCP");
        }
        lan_service(count,0);
        if (simulation && worker!=INVALID_SOCKET && !quit && !party_io(worker,&roster,sizeof roster,1)) {
            closesocket(worker);
            for (int i=0;i<count;i++) drop(seats,i);
            continue;
        }
        unsigned char tickets[PARTY_MAX][16];
        PartyStep last={0};
        if (BCryptGenRandom(NULL,(PUCHAR)tickets,sizeof tickets,BCRYPT_USE_SYSTEM_PREFERRED_RNG)) {
            for (int i=0;i<count;i++) drop(seats,i);
            break;
        }
        for (int i=0;i<count && !quit;i++) {
            memcpy(roster.ticket,tickets[i],16);
            roster.seat=(unsigned char)i;
            if (!party_io(seats[i],&roster,sizeof roster,1)) drop(seats,i);
        }
        LanOwner owners[PARTY_MAX]={0};
        uint32_t deaths[PARTY_MAX]={0};
        unsigned alive=0, vacant=0;
        ReturnRequest pending={INVALID_SOCKET,0};
        ULONGLONG previous=GetTickCount64()*60/1000;
        for (uint32_t tick=1;!quit;tick++) {
            PartyStep frame={0};
            float reported[PARTY_MAX][3]={0};
            int connected=0;
            report_seats(&roster,seats);
            int k=InterlockedExchange(&kick,0);
            if (k && k<=count) {
                vacant&=~(1u<<(k-1));
                drop(seats,k-1);
            }
            if (last.world_screen==4 && vacant) {
                poll_return(listener,&pending,seats,tickets,count,vacant,tick);
                for (int i=0;i<count;i++)
                    if (seats[i]!=INVALID_SOCKET) vacant&=~(1u<<i);
            }
            for (int i=0;i<count;i++) {
                PartyInput packet;
                PartyControl *input=&packet.control;
                if (seats[i]==INVALID_SOCKET) continue;
                if (!party_io(seats[i],&packet,sizeof packet,0)) {
                    drop(seats,i);
                    if (last.world_screen==4 && (last.input[i].timing&PARTY_STREAM) && i!=last.leader) {
                        vacant|=1u<<i;
                        continue;
                    }
                    seats[i]=resume_seat(listener,tickets[i],tick,&last);
                    if (seats[i]==INVALID_SOCKET) continue;
                    printf("Seat %d resumed at step %u\n",i+1,tick);
                    if (!party_io(seats[i],&packet,sizeof packet,0)) { drop(seats,i); continue; }
                }
                if (input->action==3) {
                    if (last.world_screen==4 && i!=last.leader) vacant|=1u<<i;
                    drop(seats,i);
                    continue;
                }
                if (input->step!=tick || input->count>count || input->screen>6 || input->vote>1 || input->action>2) {
                    memset(input,0,sizeof *input);
                    drop(seats,i);
                    continue;
                }
                frame.input[i]=*input;
                if (input->count==count && input->screen==4)
                    memcpy(reported[i],packet.world.actors[i].pose,sizeof reported[i]);
                if (!connected++) {
                    frame.leader=(unsigned char)i;
                    if (!simulation) frame.world=packet.world;
                }
                frame.connected|=1u<<i;
            }
            if (!connected || (connected==1 && frame.leader!=0) ||
                (connected<count && frame.input[frame.leader].screen!=4)) break;
            if (simulation) {
                PartyInput state;
                if (!party_io(worker,&state,sizeof state,0) || state.control.step!=tick ||
                    state.control.count>count || state.control.screen>6 || state.control.action==3) {
                    puts("Simulation lost, ending match");
                    break;
                }
                frame.world=state.world;
                /* Echo the worker's applied input step for prediction. */
                frame.input[frame.leader].stamp=state.control.stamp;
                frame.world_screen=state.control.screen;
                frame.world_count=state.control.count;
                if (tick%600==0)
                    printf("Simulation step %u screen %d actors %d\n",tick,frame.world_screen,frame.world_count);
            } else {
                frame.world_screen=frame.input[frame.leader].screen;
                frame.world_count=frame.input[frame.leader].count;
            }
            /* Advance every simulation by the same number of 60 Hz ticks. */
            ULONGLONG now=GetTickCount64()*60/1000;
            ULONGLONG elapsed=now-previous;
            previous=now;
            frame.elapsed=(unsigned char)(elapsed>6 ? 6 : elapsed ? elapsed : 1);
            /* Keep the round totals across leader changes. Partial actor
             * lists during loading/respawn have no stable seat mapping. */
            /* Play Again can go straight from results to loading, skipping
             * both setup screens. Start the next life sequence cleanly. */
            if (frame.world_screen==2 || frame.world_screen==3 || frame.world_screen==5) {
                memset(deaths,0,sizeof deaths);
                memset(owners,0,sizeof owners);
                alive=0;
            } else if (frame.world_screen==4 && frame.world_count==count) {
                for (int i=0;i<count;i++) {
                    float health=frame.world.actors[i].health;
                    if (!isfinite(health) || fabsf(health)>10000) continue;
                    unsigned bit=1u<<i;
                    if (health>0) alive|=bit;
                    else if (alive&bit) { alive&=~bit; deaths[i]++; }
                    LanOwner *owner=&owners[i];
                    PartyControl *q=&frame.input[i];
                    if (!(alive&bit) || !(frame.connected&bit) || (!simulation && i==frame.leader)) {
                        owner->active=0;
                        continue;
                    }
                    float *pose=frame.world.actors[i].pose;
                    uint32_t now=GetTickCount();
                    if (!owner->active || owner->life!=deaths[i])
                        lan_anchor(owner,pose,deaths[i],now);
                    if (q->screen!=4 || q->count!=count || !q->movement_life) continue;
                    lan_owner_move(owner,reported[i],q->movement_life-1,now);
                    if (owner->accepted) {
                        memcpy(pose,owner->feet,sizeof owner->feet);
                        frame.owned|=bit;
                    }
                }
            }
            memcpy(frame.deaths,deaths,sizeof deaths);
            if (simulation && !party_io(worker,&frame,sizeof frame,1)) break;
            for (int i=0;i<count;i++) {
                if (seats[i]==INVALID_SOCKET) continue;
                int sent=lan_is_enet(seats[i]) && frame.world_screen==4
                    ? lan_write_frame(seats[i],&frame,sizeof frame)==sizeof frame
                    : party_io(seats[i],&frame,sizeof frame,1);
                if (!sent) {
                    /* A broken send is recovered at the next input barrier. */
                    if (!lan_is_enet(seats[i])) shutdown(seats[i],SD_BOTH);
                }
            }
            if ((frame.world_screen==4 && frame.world_count==count) !=
                (last.world_screen==4 && last.world_count==count)) {
                int ms=frame.world_screen==4 && frame.world_count==count ? 3000 : 30000;
                for (int i=0;i<count;i++) if (seats[i]!=INVALID_SOCKET && i!=frame.leader) {
                    if (lan_is_enet(seats[i])) lan_timeout(seats[i],ms);
                    else setsockopt(seats[i],SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
                }
            }
            last=frame;
        }
        if (pending.socket!=INVALID_SOCKET) closesocket(pending.socket);
        for (int i=0;i<count;i++) drop(seats,i);
        if (worker!=INVALID_SOCKET) closesocket(worker);
        puts("Session ended");
        if (once) break;
    }
    lan_stop();
    if (sim_listener!=INVALID_SOCKET) closesocket(sim_listener);
    closesocket(listener);
    WSACleanup();
    return 0;
}
