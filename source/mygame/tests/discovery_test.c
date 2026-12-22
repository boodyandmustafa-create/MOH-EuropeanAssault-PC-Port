#include <winsock2.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
int netplay_active;
static int attached,expected=4;
#include "net_protocol.h"
#include "lan_party.h"
int netplay_attach_party(SOCKET s,const PartyRoster *r) {
    if (r->count!=expected || r->seat>=expected) return 0;
    attached=netplay_active=1;
    PartyInput leave={0};
    leave.control.step=1;
    PartyStep frame;
    if (!party_io(s,&leave,sizeof leave,1) || !party_io(s,&frame,sizeof frame,0) ||
        frame.connected!=(1u<<expected)-1) exit(15);
    leave.control.action=3;
    leave.control.step=2;
    party_io(s,&leave,sizeof leave,1);
    if (lan_is_enet(s)) lan_read(s,&frame,sizeof frame,100);
    lan_close(s); WSACleanup();
    return 1;
}

void netplay_name(char *s) { strcpy(s,"TestPlayer"); }
void netplay_remote_name(const char *s) { if (!strcmp(s,"TestPlayer")) attached=1; }
void netplay_attach(SOCKET s,int host) { netplay_active=1; lan_close(s); WSACleanup(); }
const char *netplay_label(const char *s) { return NULL; }
volatile LONG g_online_back_presses;
void netplay_title_active(void) {}
int netplay_key(unsigned key) { return 0; }
int net_menu_command(const char *);
const char *net_menu_value(const char *);
void net_menu_frame(void);
int net_address_key(unsigned);

static int test_fragments(void)
{
    net_menu_command("LANOnline");
    if (strcmp(net_menu_value("LANReturnBack"),"0")) return 130;
    g_online_back_presses++;
    if (strcmp(net_menu_value("LANReturnBack"),"1") ||
        strcmp(net_menu_value("LANReturnBack"),"0")) return 131;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2,2),&wsa)) return 20;
    struct sockaddr_in a={0};
    a.sin_family=AF_INET;
    a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int len=sizeof a;
    SOCKET listener=socket(AF_INET,SOCK_STREAM,0),tx=socket(AF_INET,SOCK_STREAM,0);
    if (bind(listener,(struct sockaddr*)&a,sizeof a) || listen(listener,1) ||
        getsockname(listener,(struct sockaddr*)&a,&len) ||
        connect(tx,(struct sockaddr*)&a,sizeof a)) return 21;
    SOCKET rx=accept(listener,NULL,NULL);
    u_long mode=1;
    if (ioctlsocket(rx,FIONBIO,&mode)) return 22;
    PartyReader reader={0};
    PartyStep wire[2],got;
    memset(&wire[0],0x11,sizeof got);
    memset(&wire[1],0x22,sizeof got);
    int split=sizeof got/2;
    if (!party_io(tx,wire,sizeof got+split,1)) return 23;
    int frames=0;
    for (int i=0;i<100 && (!frames || reader.have<split);i++) {
        int state=party_read_step(rx,&reader,&got);
        if (state<0) return 24;
        frames+=state;
        if (state==1 && memcmp(&wire[0],&got,sizeof got)) return 25;
        Sleep(1);
    }
    if (frames!=1 || reader.have!=split || memcmp(&wire[0],&got,sizeof got)) return 26;
    if (!party_io(tx,(char*)&wire[1]+split,sizeof got-split,1)) return 27;
    int state=0;
    for (int i=0;i<100 && !state;i++) {
        state=party_read_step(rx,&reader,&got);
        Sleep(1);
    }
    closesocket(listener); closesocket(tx); closesocket(rx); WSACleanup();
    return state==1 && !memcmp(&got,&wire[1],sizeof got) ? 0 : 28;
}

int main(int argc,char **argv)
{
    if (argc==2 && !strcmp(argv[1],"fragments")) return test_fragments();
    if (argc==2 && !strcmp(argv[1],"refused")) {
        net_menu_command("LANOnline");
        net_menu_command("LANDedicated");
        net_menu_command("LANServerJoin");
        net_menu_command("LANStartServerJoin");
        /* Timer resolution changes while a game is running. Budget the
         * three connection attempts in real time, not Sleep iterations. */
        DWORD start=GetTickCount();
        while (GetTickCount()-start<24000) {
            net_menu_frame();
            if (strstr(net_menu_value("LANStatus"),"Refused (10061)")) return 0;
            Sleep(10);
        }
        puts(net_menu_value("LANStatus"));
        return 10;
    }
    if (argc==2 && !strcmp(argv[1],"restore")) {
        net_menu_command("LANOnline");
        net_menu_command("LANDedicated");
        net_menu_command("LANServerJoin");
        net_menu_frame();
        if (strcmp(net_menu_value("LANAddress"),"127.0.0.2")) return 29;
        net_address_key('9');
        net_menu_frame();
        return strcmp(net_menu_value("LANAddress"),"9") ? 30 : 0;
    }
    if (argc==2 && !strcmp(argv[1],"manual")) {
        net_menu_command("LANOnline");
        net_menu_command("LANDedicated");
        net_menu_command("LANServerJoin");
        const char *ip="127.0.0.2";
        for (const char *c=ip;*c;c++) net_address_key(*c=='.'?VK_OEM_PERIOD:*c);
        net_menu_frame();
        net_menu_command("LANEditServerJoin");
        net_menu_command("LANSaveServerJoin");
        for (int i=0;i<2;i++) {
            if (i) net_address_key(VK_F5);
            for (int j=0;j<140;j++) {
                net_menu_frame();
                if (strcmp(net_menu_value("LANAddress"),ip)) return 11;
                Sleep(10);
            }
            net_address_key(VK_LEFT);
            net_menu_frame();
            if (strcmp(net_menu_value("LANAddress"),"127.0.0.1")) return 12;
            for (const char *c=ip;*c;c++) net_address_key(*c=='.'?VK_OEM_PERIOD:*c);
            net_menu_frame();
        }
        return 0;
    }
    int host=argc>1 && !strcmp(argv[1],"host"), found=0;
    int launch=argc>1 && !strcmp(argv[1],"launch");
    int dedicated_host=argc>1 && !strcmp(argv[1],"dedicated-host");
    host|=dedicated_host;
    int server=dedicated_host || launch || (argc>1 && !strcmp(argv[1],"server"));
    net_menu_command("LANOnline");
    if (strcmp(net_menu_value("LANHeading"),"ONLINE")) return 2;
    net_menu_command(server ? "LANDedicated":"LANLocal");
    if (strcmp(net_menu_value("LANHeading"),server?"DEDICATED":"LAN")) return 3;
    if (launch) {
        net_menu_command("LANServerHost");
        if (!strstr(net_menu_value("LANStatus"),"TestPlayer")) return 4;
        if (!strstr(net_menu_value("LANAddress"),"public IPv4") ||
            !strstr(net_menu_value("LANHints"),"LAN IP")) return 13;
        net_menu_command("LANEditServerHost");
        unsigned keys[]={'A','B',VK_TAB,'P','W',VK_TAB,'N','E','W',VK_TAB,'2',VK_RETURN};
        for (unsigned i=0;i<sizeof(keys)/sizeof(*keys);i++) {
            if (!net_address_key(keys[i])) return 6;
            net_menu_frame();
        }
        if (!strstr(net_menu_value("LANStatus"),"2 players") ||
            !strstr(net_menu_value("LANStatus"),"Locked")) return 7;
        net_menu_command("LANStartServerHost");
        for (int i=0;i<600;i++) {
            net_menu_frame();
            if (strstr(net_menu_value("LANStatus"),"Waiting for players")) {
                net_menu_command("LANDedicated");
                return strcmp(net_menu_value("LANHeading"),"DEDICATED")!=0;
            }
            Sleep(10);
        }
        puts(net_menu_value("LANStatus"));
        return 5;
    }
    net_menu_command(dedicated_host ? "LANServerHost" : server ? "LANServerJoin" : host ? "LANHost" : "LANJoin");
    if (server && !host) {
        net_menu_command("LANEditServerJoin");
        if (strcmp(net_menu_value("LANEditing"),"1")) return 8;
        net_menu_command("LANNext");
        net_menu_command("LANNext");
        net_menu_command("LANCancel");
        if (strcmp(net_menu_value("LANEditing"),"0")) return 9;
    }
    if (argc>=3) expected=atoi(argv[2]);
    if (host && (!strstr(net_menu_value("LANStatus"),"Up to 4 players") ||
                 (!!strstr(net_menu_value("LANAddress"),"public")!=dedicated_host))) return 16;
    if (host) net_menu_command(dedicated_host ? "LANStartServerHost" : "LANStartHost");
    if (host) puts(net_menu_value("LANStatus"));
    for (int i=0;i<500 && !netplay_active;i++) {
        net_menu_frame();
        if (host && expected<4 && atoi(net_menu_value("LANStatus"))==expected)
            net_menu_command(dedicated_host ? "LANStartServerHost" : "LANStartHost");
        if (!host && !found && strstr(net_menu_value("LANStatus"),"TestPlayer")) {
            puts(net_menu_value("LANStatus"));
            found=1;
            net_menu_command(server ? "LANStartServerJoin" : "LANStartJoin");
        }
        Sleep(10);
    }
    if (!attached) fprintf(stderr,"Failed lobby: %s / %s\n",net_menu_value("LANStatus"),net_menu_value("LANAddress"));
    return !(attached && netplay_active && (host || found) && !strcmp(net_menu_value("LANReady"),"1"));
}
