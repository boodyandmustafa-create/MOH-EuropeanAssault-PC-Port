/* Two native simulations. Only the frame thread touches the socket.
 * Wire format: signature, big endian tick, Xbox pad and player transforms. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "input/xinput_xbox.h"

extern DWORD (*xbox_network_input)(DWORD, XBOX_INPUT_STATE *);
extern DWORD xbox_InputPollLocal(DWORD, XBOX_INPUT_STATE *);
int netplay_active;
int netplay_player;
int netplay_view; /* 0 for shared screens, 1 for upper, 2 for lower */
static SOCKET peer = INVALID_SOCKET;
static unsigned slot;
static int host_settings;

void netplay_screen(const char *name)
{
    if (!strncmp(name, "mp_creategame", 13))
        host_settings = 1;
    else if (!strcmp(name, "mp_4photseat") || !strcmp(name, "mp_offlinemain_lobby") ||
             !strcmp(name, "mp_rounddescription") || !strcmp(name, "title"))
        host_settings = 0;
}
static uint32_t tick;
/* Only retain locally observed players between the look update and the
 * next frame boundary. The network carries values, never guest pointers.
 * Order follows the two local player updates, independent of allocation. */
typedef struct {
    volatile float *xyz, *pitch, *yaw, *health, *maximum;
    volatile uint32_t *ammo;
    uint32_t weapon;
} Player;
typedef struct { float health, maximum; uint32_t ammo, weapon; } Stats;
static Player *current;
static Player players[2];
static unsigned count, corrections, mismatches;

void netplay_track(volatile float *xyz, volatile float *pitch, volatile float *yaw)
{
    for (unsigned i=0; i<count; ++i)
        if (players[i].xyz == xyz) { current = &players[i]; return; }
    current = NULL;
    if (count < 2) {
        current = &players[count];
        players[count].xyz = xyz;
        players[count].pitch = pitch;
        players[count].yaw = yaw;
        ++count;
    }
}

void netplay_stats(volatile float *health, volatile float *maximum,
                   volatile uint32_t *ammo, uint32_t weapon)
{
    if (!current) return;
    current->health = health;
    current->maximum = maximum;
    current->ammo = ammo;
    current->weapon = weapon;
}

static SRWLOCK lock = SRWLOCK_INIT;
static XBOX_INPUT_STATE pads[2];

static void fail(const char *what)
{
    fprintf(stderr, "[NET] %s at tick %u (Winsock %d)\n", what, tick, WSAGetLastError());
    fflush(stderr);
    exit(2);
}

static void shutdown_net(void)
{
    if (peer != INVALID_SOCKET) closesocket(peer);
    WSACleanup();
}

static DWORD read_pad(DWORD port, XBOX_INPUT_STATE *state)
{
    if (!state || port >= 2) return ERROR_DEVICE_NOT_CONNECTED;
    AcquireSRWLockShared(&lock);
    *state = pads[port];
    ReleaseSRWLockShared(&lock);
    return ERROR_SUCCESS;
}

static void transfer(char *data, int size, int writing)
{
    while (size) {
        int n = writing ? send(peer, data, size, 0) : recv(peer, data, size, 0);
        if (n <= 0) fail(n ? "network error or timeout" : "peer disconnected");
        data += n;
        size -= n;
    }
}

static void activate_peer(void)
{
    DWORD timeout = 30000;
    int yes = 1;
    if (setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, (char *)&yes, sizeof yes) ||
        setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, sizeof timeout) ||
        setsockopt(peer, SOL_SOCKET, SO_SNDTIMEO, (char *)&timeout, sizeof timeout))
        fail("socket options");
    xbox_network_input = read_pad;
    netplay_player = slot+1;
    netplay_active = 1;
    fprintf(stderr, "[NET] connected as player %u\n", slot+1);
}

void netplay_attach(SOCKET connected, int host)
{
    /* The menu transfers its socket and Winsock reference on the frame thread. */
    peer = connected;
    slot = !host;
    _putenv("MOHEA_NET=session");
    atexit(shutdown_net);
    activate_peer();
}

void netplay_start(void)
{
    const char *mode = getenv("MOHEA_NET");
    WSADATA wsa;
    struct sockaddr_in addr = {0};
    if (!mode || !*mode) return;
    slot = strcmp(mode, "host") != 0;
    if (WSAStartup(MAKEWORD(2,2), &wsa)) fail("WSAStartup");
    atexit(shutdown_net);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(27960);
    peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (peer == INVALID_SOCKET) fail("socket");
    if (!slot) {
        SOCKET listener = peer;
        fd_set ready;
        struct timeval limit = {90,0};
        if (bind(listener, (struct sockaddr *)&addr, sizeof addr) || listen(listener, 1))
            fail("cannot listen on TCP 27960");
        fprintf(stderr, "[NET] waiting for player 2 on TCP 27960\n");
        FD_ZERO(&ready);
        FD_SET(listener, &ready);
        if (select(0, &ready, NULL, NULL, &limit) != 1) fail("no player joined");
        peer = accept(listener, NULL, NULL);
        closesocket(listener);
        if (peer == INVALID_SOCKET) fail("accept");
    } else {
        if (InetPtonA(AF_INET, mode, &addr.sin_addr) != 1) fail("expected host or IPv4 address");
        if (connect(peer, (struct sockaddr *)&addr, sizeof addr)) fail("connect");
    }
    const char *windowed = getenv("MOHEA_WINDOWED");
    _putenv(windowed && *windowed == '1' ? "RECOMP_FULLSCREEN=0" : "RECOMP_FULLSCREEN=1");
    _putenv("RECOMP_SPLIT_PADS=1");
    _putenv("RECOMP_USB_PADS=2");
    _putenv("RECOMP_KEYBOARD=1");
    _putenv("RECOMP_MKB=1");
    _putenv("RECOMP_SKIP_MOVIES=1");
    _putenv("RECOMP_FPS=60");
    activate_peer();
}

void netplay_frame(void)
{
    XBOX_INPUT_STATE local = {0};
    char out[100] = {'M','E','A',4}, in[100];
    uint32_t seq = htonl(++tick);
    _Static_assert(sizeof(XBOX_GAMEPAD) == 18, "Xbox gamepad wire layout");
    if (xbox_InputPollLocal(0, &local) != ERROR_SUCCESS)
        memset(&local, 0, sizeof local);
    /* USB reports are consumed on a separate clock. Keep short digital
     * taps visible for three simulation ticks, leaving stick motion alone. */
    static XBOX_GAMEPAD history[2];
    XBOX_GAMEPAD raw = local.Gamepad;
    for (int i = 0; i < 2; ++i) {
        local.Gamepad.wButtons |= history[i].wButtons;
        for (int j = 0; j < 6; ++j)
            if (history[i].bAnalogButtons[j] > local.Gamepad.bAnalogButtons[j])
                local.Gamepad.bAnalogButtons[j] = history[i].bAnalogButtons[j];
    }
    history[tick % 2] = raw;
    memcpy(out+4, &seq, 4);
    memcpy(out+8, &local.Gamepad, 18);
    out[26] = (char)count;
    for (unsigned i=0; i<count; ++i) {
        Player p = players[i];
        float pose[5] = {p.xyz[0], p.xyz[1], p.xyz[2], *p.pitch, *p.yaw};
        Stats stats = {*p.health, *p.maximum, p.ammo ? *p.ammo : 0, p.weapon};
        _Static_assert(sizeof(Stats) == 16, "stats wire layout");
        memcpy(out+67+16*i, &stats, sizeof stats);
        if (getenv("MOHEA_TRACE") && tick%120 == 0)
            fprintf(stderr,"[STATS] %u %u hp %.1f/%.1f weapon %08x ammo %u/%u\n",
                tick,i,stats.health,stats.maximum,stats.weapon,stats.ammo>>16,stats.ammo&65535);
        static unsigned samples;
        if (getenv("MOHEA_TRACE") && (samples++ < 12 || tick%120 == 0))
            fprintf(stderr,"[POSE] %u %u %.3f %.3f %.3f %.3f %.3f\n", tick, i,pose[0],pose[1],pose[2],pose[3],pose[4]);
        memcpy(out+27+20*i, pose, sizeof pose);
    }
    /* Both simulations use the host's menu phase for this exact tick. */
    out[99] = (char)host_settings;
    transfer(out, sizeof out, 1);
    transfer(in, sizeof in, 0);
    if (memcmp(in, out, 8)) fail("protocol or frame mismatch");
    if ((unsigned char)in[26] > 2) fail("invalid player count");
    if (in[26] != out[26]) {
        if (++mismatches > 120) fail("player counts diverged");
    } else {
        mismatches = 0;
        if (slot && count == 2) {
            for (unsigned i=0; i<2; ++i) {
                float pose[5];
                Player p = players[i];
                memcpy(pose, in+27+20*i, sizeof pose);
                for (int j=0; j<5; ++j)
                    if (!isfinite(pose[j]) || fabsf(pose[j]) > (j<3 ? 1e6f : 100.f))
                        fail("invalid host transform");
                Stats stats;
                memcpy(&stats, in+67+16*i, sizeof stats);
                if (p.ammo && p.weapon && p.weapon == stats.weapon &&
                    (stats.ammo >> 16) <= 1000 && (stats.ammo & 65535) <= 10000)
                    *p.ammo = stats.ammo;
                /* Never resurrect a corpse or bypass the guest death event. */
                /* The USA Death Match build reports 0 for the optional cap
                 * even when both soldiers spawn with 100 health. */
                float limit = *p.maximum == 0 ? 100.f : *p.maximum;
                if (stats.maximum == *p.maximum && limit > 1 && limit < 100000 &&
                    *p.health > 0 && *p.health <= limit && stats.health > 0 && stats.health <= limit)
                    *p.health = stats.health;
                if (memcmp(out+27+20*i, pose, sizeof pose)) {
                    for (int j=0; j<3; ++j) p.xyz[j] = pose[j];
                    *p.pitch = pose[3];
                    *p.yaw = pose[4];
                    ++corrections;
                }
            }
        }
    }
    if (tick % 600 == 0 || (count && tick % 120 == 0))
        fprintf(stderr, "[NET] tick %u players %u corrections %u\n", tick, count, corrections);
    /* A lone pair of look updates during loading is followed by the
     * shared round description. Wait for consecutive gameplay updates. */
    static unsigned consecutive;
    if (count == 2) {
        if (consecutive < 2) ++consecutive;
    } else consecutive = 0;
    netplay_view = consecutive == 2 ? (int)slot + 1 : 0;
    count = 0;
    AcquireSRWLockExclusive(&lock);
    pads[slot].Gamepad = local.Gamepad;
    memcpy(&pads[1-slot].Gamepad, in+8, 18);
    if (slot ? in[99] : out[99])
        memset(&pads[1].Gamepad, 0, sizeof pads[1].Gamepad);
    pads[0].dwPacketNumber = pads[1].dwPacketNumber = tick;
    ReleaseSRWLockExclusive(&lock);
}
