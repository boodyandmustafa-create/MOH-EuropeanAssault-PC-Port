#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "input/xinput_xbox.h"

DWORD (*xbox_network_input)(DWORD, XBOX_INPUT_STATE *);
extern int netplay_view;
void netplay_start(void);
void netplay_frame(void);
void netplay_track(volatile float *, volatile float *, volatile float *);
void netplay_stats(volatile float *, volatile float *, volatile uint32_t *, uint32_t);
static unsigned player, frame;

static XBOX_GAMEPAD sample(unsigned p)
{
    XBOX_GAMEPAD pad = {0};
    pad.wButtons = (frame+p) & 31;
    pad.sThumbLX = (SHORT)(p ? -13*(int)frame : 21*(int)frame);
    pad.sThumbRY = (SHORT)(frame*7);
    pad.bAnalogButtons[p+6] = (BYTE)frame;
    return pad;
}

DWORD xbox_InputPollLocal(DWORD port, XBOX_INPUT_STATE *state)
{
    if (port) abort();
    state->Gamepad = sample(player);
    return ERROR_SUCCESS;
}

void netplay_screen(const char *name);

int main(void)
{
    XBOX_INPUT_STATE result;
    player = strcmp(getenv("MOHEA_NET"), "host") != 0;
    netplay_start();
    if (netplay_view || strcmp(getenv("RECOMP_FULLSCREEN"),"1")) return 1;
    if (!xbox_network_input || xbox_network_input(2, &result) == ERROR_SUCCESS) return 1;
    for (frame=1; frame<=1200; ++frame) {
        float a[5] = {frame+player,2,3,4,5}, b[5] = {6,7,8,9,10+player};
        float hp = 70+player, maximum=frame%2 ? 100 : 0;
        uint32_t ammo = 0x200060+player;
        netplay_track(a, a+3, a+4);
        netplay_stats(&hp,&maximum,&ammo,1);
        if (!player || !getenv("TEST_DESYNC")) {
            netplay_track(b,b+3,b+4);
            netplay_stats(&hp,&maximum,NULL,0);
        }
        /* Client transitions deliberately lag behind the host. */
        if (frame == 100+player) netplay_screen("mp_creategamedeathmatch");
        if (frame == 200+player) netplay_screen("mp_offlinemain_lobby");
        netplay_frame();
        if (!getenv("TEST_DESYNC") && netplay_view != (frame == 1 ? 0 : (int)player + 1)) return 1;
        if (!getenv("TEST_DESYNC") && (a[0] != frame || b[4] != 10 || hp != 70 || ammo != 0x200060)) return 1;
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
