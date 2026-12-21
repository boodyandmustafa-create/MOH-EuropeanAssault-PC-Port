#include <winsock2.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
int netplay_active;
static int attached;
#include "net_protocol.h"
#include "lan_party.h"
int netplay_attach_party(SOCKET s,const PartyRoster *r) {
    if (r->count!=4 || r->seat>3) return 0;
    attached=netplay_active=1;
    closesocket(s); WSACleanup();
    return 1;
}

void netplay_name(char *s) { strcpy(s,"TestPlayer"); }
void netplay_remote_name(const char *s) { if (!strcmp(s,"TestPlayer")) attached=1; }
void netplay_attach(SOCKET s,int host) { netplay_active=1; closesocket(s); WSACleanup(); }
const char *netplay_label(const char *s) { return NULL; }
int netplay_key(unsigned key) { return 0; }
int net_menu_command(const char *);
const char *net_menu_value(const char *);
void net_menu_frame(void);
int net_address_key(unsigned);

int main(int argc,char **argv)
{
    int host=argc>1 && !strcmp(argv[1],"host"), found=0;
    int launch=argc>1 && !strcmp(argv[1],"launch");
    int server=launch || (argc>1 && !strcmp(argv[1],"server"));
    net_menu_command("LANOnline");
    if (strcmp(net_menu_value("LANHeading"),"ONLINE")) return 2;
    net_menu_command(server ? "LANDedicated":"LANLocal");
    if (strcmp(net_menu_value("LANHeading"),server?"DEDICATED":"LAN")) return 3;
    if (launch) {
        net_menu_command("LANServerHost");
        if (!strstr(net_menu_value("LANStatus"),"TestPlayer")) return 4;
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
    net_menu_command(server ? "LANServerJoin" : host ? "LANHost" : "LANJoin");
    if (server) {
        net_menu_command("LANEditServerJoin");
        if (strcmp(net_menu_value("LANEditing"),"1")) return 8;
        net_menu_command("LANNext");
        net_menu_command("LANNext");
        net_menu_command("LANCancel");
        if (strcmp(net_menu_value("LANEditing"),"0")) return 9;
    }
    if (host) net_menu_command("LANStartHost");
    if (host) puts(net_menu_value("LANStatus"));
    for (int i=0;i<500 && !netplay_active;i++) {
        net_menu_frame();
        if (!host && !found && strstr(net_menu_value("LANStatus"),"TestPlayer")) {
            puts(net_menu_value("LANStatus"));
            found=1;
            net_menu_command(server ? "LANStartServerJoin" : "LANStartJoin");
        }
        Sleep(10);
    }
    return !(attached && netplay_active && (host || found) && !strcmp(net_menu_value("LANReady"),"1"));
}
