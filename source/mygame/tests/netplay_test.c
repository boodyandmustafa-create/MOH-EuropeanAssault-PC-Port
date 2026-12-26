#include <string.h>
#include <stdio.h>
#include "lan_scores.h"
#include "lan_impact.h"
void netplay_launch(unsigned,uint32_t);
int netplay_bullet(unsigned,unsigned,uint32_t,unsigned,float);
int netplay_take_hit(LanDelivery *);
extern int netplay_key(unsigned);
extern void (*netplay_board)(const char *);
static int saw_board,saw_vote,visible;
static void check_board(const char *text) { visible=text!=NULL; if (text && strstr(text,"PLAYER") && strstr(text,"SCORE")) saw_board=1; if (text && strstr(text,"Vote: Up in Flames")) saw_vote=1; }
#include <stdlib.h>
#include "input/xinput_xbox.h"

volatile LONG g_network_menu_input;
DWORD (*xbox_network_input)(DWORD, XBOX_INPUT_STATE *);
extern int netplay_view;
void netplay_start(void);
void netplay_frame(void);
int netplay_take_death(unsigned,volatile float *);
int netplay_take_teleport(unsigned,volatile float *);
float netplay_damage(unsigned,float,float);
void netplay_grenade(uint32_t,volatile float *,volatile float *);
void netplay_order(volatile float *,volatile float *);
void netplay_track(volatile float *, volatile float *, volatile float *);
void netplay_stats(volatile float *, volatile float *, volatile uint32_t *, uint32_t);
static unsigned player, frame;

static XBOX_GAMEPAD sample(unsigned p)
{
    XBOX_GAMEPAD pad = {0};
    if (getenv("TEST_ENTRY")) {
        if (frame==12 || frame==14) pad.wButtons=8;
        if (frame==22) pad.wButtons=4;
        if (frame==35) pad.bAnalogButtons[0]=255;
        return pad;
    }
    if (getenv("TEST_LOBBY")) {
        if (frame==50 || (p && frame==70) || (!p && frame==80)) pad.bAnalogButtons[0]=255;
        if (p && frame==60) pad.bAnalogButtons[1]=255;
        return pad;
    }
    if (getenv("TEST_STREAM")) pad.bAnalogButtons[6]=255;
    pad.wButtons = (frame+p) & 31;
    pad.sThumbLX = (SHORT)(p ? (-12-(int)p)*(int)frame : 21*(int)frame);
    pad.sThumbRY = (SHORT)(frame*7);
    pad.bAnalogButtons[(p%2)+6] = (BYTE)frame;
    return pad;
}

static int result_press;
DWORD xbox_InputPollLocal(DWORD port, XBOX_INPUT_STATE *state)
{
    if (port) abort();
    if (result_press) {
        memset(state,0,sizeof *state);
        if (!player && result_press==1) state->Gamepad.bAnalogButtons[getenv("TEST_STREAM_DROP")?2:0]=255;
        return ERROR_SUCCESS;
    }
    state->Gamepad = sample(player);
    if (getenv("TEST_PARTY") && !getenv("TEST_ENTRY") &&
        ((frame>=18 && frame<=21) || frame==25)) state->Gamepad.wButtons|=32;
    return ERROR_SUCCESS;
}

void netplay_screen(const char *name);
int netplay_render_view(void);
int netplay_exit_pending(void);
int netplay_exit_pause(void);
void netplay_exit_unloading(void);
static int pause_visible;
int recomp_menu_up(void) { return pause_visible; }
void netplay_exit_frame(void);
int netplay_key(unsigned vk);
extern int netplay_active;
static int check_exit(unsigned view)
{
    if (netplay_active || !netplay_exit_pending() || !xbox_network_input) return 100;
    netplay_screen("mp_rounddescription");
    if (!netplay_exit_pause()) return 101;
    pause_visible=1;
    for (int i=0;i<115;i++) {
        XBOX_INPUT_STATE pad;
        netplay_exit_frame();
        if (xbox_network_input(0,&pad) || (pad.Gamepad.wButtons&16)) return 107;
    }
    pause_visible=0;
    netplay_exit_unloading();
    netplay_screen("mp_pause");
    /* Unload slower than the old 600 frame deadline, then probe a stale title. */
    for (int i=0;i<750;i++) {
        netplay_exit_frame();
        if (netplay_render_view()!=view || !xbox_network_input) return 102;
    }
    netplay_screen("title");
    netplay_exit_frame();
    netplay_screen("mp_offlinemain_lobby");
    int back=0;
    for (int i=0;i<60;i++) {
        XBOX_INPUT_STATE pad;
        netplay_exit_frame();
        if (!xbox_network_input || xbox_network_input(0,&pad)) return 103;
        back |= pad.Gamepad.bAnalogButtons[1];
    }
    if (!back) return 104;
    extern void netplay_title_active(void);
    netplay_title_active();
    for (int i=0;i<30;i++) netplay_exit_frame();
    return netplay_exit_pending() || xbox_network_input || netplay_render_view() ? 105 : 0;
}
int netplay_result_name(unsigned, char *);

int main(void)
{
    XBOX_INPUT_STATE result;
    player = strcmp(getenv("MOHEA_NET"), "host") != 0;
    netplay_start();
    if (!netplay_render_view()) return 90;
    if (getenv("TEST_PARTY")) {
        extern int netplay_seats,netplay_player;
        player=netplay_player-1;
        int independent=getenv("TEST_WORKER")!=NULL;
        int worker=independent && !strcmp(getenv("MOHEA_NET"),"simulation");
        if (getenv("TEST_MENU_REJOIN")) {
            extern int netplay_disconnected(void);
            extern unsigned netplay_test_seats(void),netplay_test_step(void);
            extern void netplay_retry(void);
            if (netplay_seats!=2) return 120;
            netplay_screen("mp_rounddescription");
            float xyz[2][5]={{0}}, hp[2]={100,100},max=100;
            unsigned offline=0,continued=0,restored=0;
            for(frame=1;frame<=420;frame++) {
                for(int i=0;i<2;i++) {
                    netplay_track(xyz[i],xyz[i]+3,xyz[i]+4);
                    netplay_stats(&hp[i],&max,NULL,123);
                }
                if(player && frame==65) netplay_key(VK_F10);
                if(player && frame==285) netplay_retry();
                netplay_frame();
                if(!netplay_active || netplay_render_view()!=player+1) return 121;
                if(player && frame>65 && frame<285 && !netplay_disconnected()) return 122;
                if(!player && netplay_test_seats()==1) {
                    if(!offline) offline=netplay_test_step();
                    continued=netplay_test_step()-offline;
                }
                if(frame>310 && netplay_test_seats()==3 && !netplay_disconnected()) restored++;
                Sleep(10);
            }
            fprintf(stderr,"Menu rejoin seat %d solo steps %u restored frames %u\n",player,continued,restored);
            return restored<50 || (!player && continued<35) ? 123 : 0;
        }
        if (netplay_seats!=4 || player>=4) return 20;
        char label[16];
        if (netplay_result_name(4,label)) return 94;
        for (unsigned i=0;i<4;i++)
            if (!netplay_result_name(i,label) || !*label || strlen(label)>15) return 95;
        if (getenv("TEST_STREAM")) {
            extern unsigned netplay_elapsed;
            netplay_screen("mp_rounddescription");
            if (netplay_render_view()!=player+5) return 92;
            DWORD started=GetTickCount();
            unsigned updates=0, last=0, angles=0, local_sight=0, hits=0, saw_shotgun=0;
            float hp[4]={100,100,100,100},max=100,xyz[4][5]={{0}};
#ifdef LAN_BENCH_JITTER
            const unsigned duration=22500,interval=16;
#else
            const unsigned duration=2750,interval=10;
#endif
            for (frame=1;GetTickCount()-started<duration;frame++) {
#ifndef LAN_BENCH_JITTER
                if (frame==28 && player==3) Sleep(600);
#endif
                /* A native mouse turn changes only the local camera, not
                 * the stick. Make every seat face a different direction. */
                /* Move only on the owner, then stop. No remote pad simulation
                 * advances the other three copies in this test. */
                float owned=frame>60 ? (frame<110 ? (frame-60)*.04f : 2.f) : 0;
                if (player==1) xyz[1][0]=owned;
                xyz[player][3]=.125f*player;
                xyz[player][4]=.75f*player;
                for (int i=0;i<4;i++) {
                    netplay_track(xyz[i],xyz[i]+3,xyz[i]+4);
                    netplay_stats(&hp[i],&max,NULL,player==0 ? 987 : 123);
                    extern void netplay_equipped(uint32_t);
                    netplay_equipped(player==1 && i==1 && frame>=65 ? 0x3d07d75c : 0);
                }
                DWORD before=GetTickCount();
                netplay_frame();
                if (!xbox_network_input || netplay_view!=player+1 || netplay_elapsed) return 40;
                for (unsigned i=0;i<4;i++) netplay_take_teleport(i,xyz[i]);
                extern uint32_t netplay_remote_weapon(unsigned,uint32_t);
                if (netplay_remote_weapon(player,0xd8f8c567)) return 111;
                if (netplay_remote_weapon(1,0xd8f8c567)==0x3d07d75c) {
                    if (netplay_remote_weapon(1,0xd8f8c567)) return 112;
                    saw_shotgun=1;
                }
                if (player==1 && frame>60 && xyz[1][0]!=owned && !getenv("TEST_STREAM_DROP")) return 109;
                if (GetTickCount()-before>200 && !getenv("TEST_STREAM_DROP")) return 41;
                /* All four simulations see the same three impacts. Only
                 * the owner reports them, including a burst across packets. */
                if (frame==58) {
                    /* No matching launch. Only the shooter observed contact. */
                    netplay_launch(1,456);
                    netplay_launch(1,789);
                }
                if (frame==70 && !getenv("TEST_STREAM_DROP")) {
                    for (int j=0;j<3;j++)
                        if (netplay_bullet(1,0,123,12,10.f+j)!=(player==0)) return 106;
                }
                LanDelivery d;
                int drop=getenv("TEST_STREAM_DROP")!=NULL;
                if (drop && (frame==15 || frame==145)) {
                    if (netplay_bullet(2,0,123,12,frame==15 ? 10.f : 11.f)!=(player==0)) return 117;
                }
                while (netplay_take_hit(&d)) {
                    if (player || d.shooter!=(drop ? 2 : 1) || d.hit.victim!=0 || d.hit.damage!=10.f+hits)
                        return 107;
                    ++hits;
                }
                extern int netplay_shot_angles(unsigned,float *,float *);
                if (!player) {
                    for (unsigned i=1;i<4;i++) {
                        float pitch,yaw;
                        if (netplay_shot_angles(i,&pitch,&yaw) &&
                            pitch==.125f*i && yaw==.75f*i &&
                            xyz[i][3]==pitch && xyz[i][4]==yaw) angles|=1u<<i;
                    }
                    if (xyz[0][3]!=0 || xyz[0][4]!=0) return 96;
                }
                /* Recoil between the input sample and projectile creation
                 * must not change the pre-shot camera ray. */
                float pitch,yaw;
                xyz[player][3]+=.02f;
                if (netplay_shot_angles(player,&pitch,&yaw)) {
                    if (pitch!=.125f*player || yaw!=.75f*player) return 98;
                    local_sight=1;
                }
                xyz[player][3]=.125f*player;
                if (xbox_network_input(player,&result)) return 42;
                if (result.Gamepad.sThumbLX!=sample(player).sThumbLX &&
                    !getenv("TEST_STREAM_DROP")) return 43;
                if (xbox_network_input((player+1)%4,&result)) return 44;
                unsigned remote=(unsigned short)result.Gamepad.sThumbLX;
                if (remote && last!=remote) ++updates;
                last=remote;
                Sleep(interval);
            }
            if (!player && hits!=(getenv("TEST_STREAM_DROP") ? 2 : 3)) return 108;
            if (!getenv("TEST_STREAM_DROP") && xyz[1][0]!=2.f) return 110;
            if (updates<18 || frame<90) return 45;
            if (!player && angles!=14 && !getenv("TEST_STREAM_DROP")) return 97;
            if (!local_sight && !getenv("TEST_STREAM_DROP")) return 99;
            if (player!=1 && !saw_shotgun && !getenv("TEST_STREAM_DROP")) return 113;
            /* A client may clear its view on the first outstanding reply.
             * Keep servicing the stream until every seat has drained it
             * and exchanged a results packet before any test process exits. */
            extern int test_shared_results;
            netplay_screen("mp_stats");
            if (player==3) Sleep(400);
            int delivered=0;
            for (int j=0;j<300;j++) {
                result_press=j+1;
                DWORD before=GetTickCount();
                netplay_frame();
                if (GetTickCount()-before>200) return 114;
                if (!xbox_network_input || xbox_network_input(0,&result)) return 46;
                if (result.Gamepad.bAnalogButtons[getenv("TEST_STREAM_DROP")?2:0]) {
                    delivered=1;
                    break;
                }
                Sleep(5);
            }
            if (netplay_view || !test_shared_results || !delivered) return 47;
            /* Continue visits setup. Play Again can load the map directly. */
            if (!getenv("TEST_STREAM_DROP")) {
                netplay_screen("mp_creategame");
                for (int j=0;j<20;j++) { netplay_frame(); Sleep(5); }
            }
            netplay_screen("mp_rounddescription");
            for (int j=0;j<300 && !netplay_view;j++) {
                for (int i=0;i<4;i++) {
                    netplay_track(xyz[i],xyz[i]+3,xyz[i]+4);
                    netplay_stats(&hp[i],&max,NULL,123);
                }
                netplay_frame();
                if (!xbox_network_input) return 115;
                Sleep(5);
            }
            if (netplay_view!=player+1) return 116;
            printf("Seat %u streamed %u local frames, %u remote updates\n",player+1,frame,updates);
            return 0;
        }
        if (getenv("TEST_ENTRY")) {
            /* One seat holds the entire server barrier. Other clients must
             * keep processing local menus and registering controllers. */
            if (player==3) Sleep(800);
            DWORD start=GetTickCount();
            netplay_screen("mp_4photseat");
            for (frame=1; frame<=100; ++frame) {
                netplay_frame();
                if (!xbox_network_input || xbox_network_input(0,&result) ||
                    result.dwPacketNumber!=frame) return 26;
                if (frame==90 && (xbox_network_input(1,&result) ||
                    result.Gamepad.bAnalogButtons[0]!=255)) return 27;
            }
            if (GetTickCount()-start>500) return 28;
            netplay_screen("mp_creategame");
            /* A paused peer cannot stall rendering or swallow rapid map taps. */
            if (player==3) Sleep(650);
            unsigned last=0, presses=0;
            const unsigned expected[]={8,8,4,16};
            for (frame=1;frame<=1200;frame++) {
                DWORD before=GetTickCount();
                netplay_frame();
                if (GetTickCount()-before>250) return 31;
                if (!xbox_network_input || xbox_network_input(0,&result)) return 29;
                unsigned buttons=result.Gamepad.wButtons |
                    (result.Gamepad.bAnalogButtons[0] ? 16 : 0);
                if (!player && frame==12 && buttons!=8) return 108;
                if (buttons && buttons!=last) {
                    if (presses>=4 || buttons!=expected[presses++]) return 32;
                }
                last=buttons;
                if (presses==4 && !buttons) break;
                Sleep(4);
            }
            if (frame>1200) return 30;
            netplay_screen("mp_stats");
            netplay_frame();
            netplay_screen("mp_creategame");
            if (player==3) Sleep(500);
            start=GetTickCount();
            for (frame=1;frame<=50;frame++) {
                netplay_frame();
                if (!player && frame==12 && (xbox_network_input(0,&result) ||
                    result.Gamepad.wButtons!=8)) return 109;
            }
            if (!xbox_network_input || GetTickCount()-start>300) return 33;
            for (;frame<650;frame++) {
                netplay_frame();
                if (!xbox_network_input || xbox_network_input(0,&result)) return 34;
                if (result.Gamepad.bAnalogButtons[0]) break;
                Sleep(4);
            }
            if (frame==650) return 35;
            printf("Seat %u passed delayed menu entry\n", player+1);
            return 0;
        }
        netplay_screen("mp_creategame");
        if (!g_network_menu_input) return 21;
        netplay_screen("mp_rounddescription");
        if (g_network_menu_input) return 22;
        netplay_board=check_board;
        for (frame=1;frame<=180;frame++) {
            if (frame==12 || frame==15) netplay_key(VK_TAB);
            netplay_local_scores.valid=1;
            netplay_local_scores.row[1].score=worker?77:player+11;
            netplay_local_scores.row[0].kills=frame>20;
            netplay_local_scores.row[2].deaths=frame>20;
            float hp[4]={100,100,100,100},max=100,xyz[4][5]={{0}};
            for (int i=0;i<4;i++) {
                xyz[i][0]=i+(worker?17:player);
                netplay_track(xyz[i],xyz[i]+3,xyz[i]+4);
                netplay_stats(&hp[i],&max,NULL,0);
            }
            netplay_frame();
            if (frame>=2 && netplay_view!=player+1) return 21;
            int migrated=getenv("TEST_MIGRATE") && frame>80;
            if (frame>=2 && xyz[3][0]!=3+(independent?17:migrated)) return 22;
            if (!worker && frame>=12 && visible!=((frame<15) || (frame>=18 && frame<25))) return 106;
            if (frame>=12 && (!saw_board || netplay_match_scores.row[1].score!=(independent?77:11+migrated) ||
                netplay_match_scores.row[0].kills!=(frame>20))) return 24;
            if (getenv("TEST_MIGRATE") && !worker && !player && frame==80) return 0;
            for (unsigned i=0;i<4;i++) {
                XBOX_GAMEPAD expected=sample(i);
                if (migrated && !i) expected.sThumbLX=0;
                if (!xbox_network_input || xbox_network_input(i,&result) ||
                    expected.sThumbLX!=result.Gamepad.sThumbLX) return 23;
            }
        }
        if (!getenv("TEST_MIGRATE")) {
            netplay_screen("mp_stats");
            netplay_key(player==3 ? VK_F7 : VK_F6);
            netplay_frame();
            if (!saw_vote) return 25;
            extern int netplay_result_row(unsigned,int *,int *);
            int score,points;
            if (!worker && (independent || player) &&
                (!netplay_result_row(1,&score,&points) || score!=(independent?77:11))) return 107;
        }
        printf("Seat %u passed 180 frames\n",player+1);
        return 0;
    }
    if (netplay_view || strcmp(getenv("RECOMP_FULLSCREEN"),"1")) return 1;
    if (!xbox_network_input || xbox_network_input(2, &result) == ERROR_SUCCESS) return 1;
    if (getenv("TEST_LOBBY")) {
        extern const char *netplay_label(const char *);
        netplay_screen("mp_offlinemain_lobby");
        for (frame=1;frame<=290;frame++) {
            netplay_frame();
            if (!xbox_network_input) return 6;
            if (frame==51 && !strstr(netplay_label("LANPeer"),player ? "Waiting" : "Both ready")) return 7;
            for (unsigned i=0;i<2;i++) {
                if (xbox_network_input(i,&result)) return 8;
                int confirm=i ? frame>=259 && frame<266 : frame>=277 && frame<284;
                if (!!result.Gamepad.bAnalogButtons[0]!=confirm || result.Gamepad.bAnalogButtons[1]) return 9;
            }
        }
        puts("Ready, cancel and host confirmation passed");
        if (!netplay_key(VK_F10)) return 106;
        netplay_frame();
        return check_exit(player+1);
    }
    if (getenv("TEST_ASYNC")) {
        netplay_screen("mp_creategame");
        if (!g_network_menu_input) return 21;
        netplay_screen("mp_rounddescription");
        if (g_network_menu_input) return 22;
        DWORD start=GetTickCount();
        unsigned frames=0, corrections=0, flights=0, deaths=0, respawns=0;
        do {
            float a[5]={1}, b[5]={2}, hp=player ? 90 : 70, max=100;
            float hp2=100;
            DWORD elapsed=GetTickCount()-start;
            if (!player && elapsed>=400 && elapsed<1000) hp2=0;
            uint32_t ammo=12+player;
            netplay_track(a,a+3,a+4);
            netplay_stats(&hp,&max,&ammo,1);
            netplay_track(b,b+3,b+4);
            netplay_stats(&hp2,&max,&ammo,1);
            float pos[3]={1+player,2,3},life=120+player;
            netplay_grenade(123,pos,&life);
            if (player && life==120 && pos[0]==1) flights++;
            netplay_frame();
            if (netplay_take_teleport(1,a)) return 96;
            int warped=netplay_take_teleport(1,b);
            if (netplay_take_teleport(1,b) || (warped && !player)) return 97;
            if (warped && deaths) respawns++;
            deaths+=netplay_take_death(1,&hp2);
            if (netplay_take_death(1,&hp2) || netplay_take_death(0,&hp)) return 11;
            if (!xbox_network_input || (++frames>=2 && netplay_view!=player+1)) return 3;
            if (player && hp==70 && ammo==12 && netplay_damage(0,70,0)==70) corrections++;
            if (netplay_damage(0,0,100)!=100 || (!player && netplay_damage(0,70,0)!=0)) return 10;
            Sleep(player ? 45 : 1);
        } while (GetTickCount()-start<1600);
        if (deaths!=player || respawns!=player) return 12;
        printf("Async %u: %u updates\n",player,frames);
        if ((!player && frames<50) || (player && (corrections<5 || flights<5))) return 4;
        netplay_screen("mp_stats");
        for (int i=0;i<5;i++) netplay_frame();
        if (netplay_view || !xbox_network_input) return 5;
        if (player) return 0;
        netplay_frame();
        return check_exit(player+1);
    }
    for (frame=1; frame<=1200; ++frame) {
        float a[5] = {frame+player,2,3,4,5}, b[5] = {6,7,8,9,10+player};
        float hp = 70+player, maximum=frame%2 ? 100 : 0;
        uint32_t ammo = 0x200060+player;
        /* Deliberately reverse the client's update order. */
        if (player && !getenv("TEST_DESYNC")) {
            netplay_track(b,b+3,b+4);
            netplay_stats(&hp,&maximum,NULL,0);
        }
        netplay_track(a, a+3, a+4);
        netplay_stats(&hp,&maximum,&ammo,1+(player && frame%7==0));
        if (!player) {
            netplay_track(b,b+3,b+4);
            netplay_stats(&hp,&maximum,NULL,0);
        }
        netplay_order(a,b);
        /* Client transitions deliberately lag behind the host. */
        if (frame == 100+player) netplay_screen("mp_creategamedeathmatch");
        if (frame == 200+player) netplay_screen("mp_offlinemain_lobby");
        if (!!g_network_menu_input != (frame>=100+player)) return 23;
        if (netplay_render_view() != player+1) return 93;
        netplay_frame();
        if (!netplay_active)
            return getenv("TEST_DESYNC") && !check_exit(player+1) ? 2 : 1;
        if (!xbox_network_input) return 1;
        if (!getenv("TEST_DESYNC") && netplay_view != 0) return 1;
        if (!getenv("TEST_DESYNC") && (a[0] != frame || b[4] != 10 || hp != 70 || ammo != 0x200060+(player && frame%7==0))) return 1;
        for (unsigned p=0; p<2; ++p) {
            XBOX_GAMEPAD expected = sample(p);
            for (unsigned age=1; age<=2 && age<frame; ++age)
                expected.wButtons |= (frame-age+p) & 31;
            if (p && frame>=100 && frame<200) memset(&expected,0,sizeof expected);
            for (int i=0; i<3; ++i)
                if (xbox_network_input(p, &result) || result.dwPacketNumber != frame ||
                    memcmp(&result.Gamepad, &expected, sizeof expected)) return 1;
        }
    }
    netplay_frame(); /* no player look updates on the shared menu */
    if (netplay_view) return 1;
    printf("Player %u passed 1200 frames\n", player+1);
    return 0;
}
