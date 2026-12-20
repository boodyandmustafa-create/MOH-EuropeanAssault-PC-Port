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

int main(int argc,char **argv)
{
    int host=argc>1, found=0;
    net_menu_command(host ? "LANHost" : "LANJoin");
    if (host) net_menu_command("LANStartHost");
    if (host) puts(net_menu_value("LANStatus"));
    for (int i=0;i<500 && !netplay_active;i++) {
        net_menu_frame();
        if (!host && !found && strstr(net_menu_value("LANStatus"),"TestPlayer")) {
            puts(net_menu_value("LANStatus"));
            found=1;
            net_menu_command("LANStartJoin");
        }
        Sleep(10);
    }
    return !(attached && netplay_active && (host || found) && !strcmp(net_menu_value("LANReady"),"1"));
}
