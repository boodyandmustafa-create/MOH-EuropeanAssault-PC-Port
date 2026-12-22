/* Two native simulations. Only the frame thread touches the socket.
 * Wire format: signature, big endian tick, Xbox pad and player transforms. */
#include "net_protocol.h"
#include <winsock2.h>
#include <bcrypt.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "input/xinput_xbox.h"
#include "lan_party.h"
#include "lan_motion.h"
#include <enet/enet.h>
static LanMotion prediction[4];

extern volatile LONG g_network_menu_input;
extern DWORD (*xbox_network_input)(DWORD, XBOX_INPUT_STATE *);
extern DWORD xbox_InputPollLocal(DWORD, XBOX_INPUT_STATE *);
int netplay_active;
int netplay_player;
int netplay_view; /* 0 for shared screens, 1 for upper, 2 for lower */
static SOCKET peer = INVALID_SOCKET;
static unsigned slot;
static PartyRoster roster;
static struct sockaddr_in party_endpoint;
static unsigned leader;
int netplay_seats=2;
unsigned netplay_elapsed;
static int party,simulation,async_match;
static int authoritative(void)
{
    return party && roster.simulation ? simulation : slot==leader;
}
enum ExitPhase { EXIT_IDLE, EXIT_PAUSE, EXIT_UNLOAD, EXIT_BACK, EXIT_TITLE, EXIT_RESULTS };
static enum ExitPhase leaving;
static unsigned leave_age;
static int exit_view;
static void exit_phase(enum ExitPhase phase)
{
    if (phase == leaving) return; /* The guest probes the same archive repeatedly. */
    leaving = phase;
    leave_age = 0;
}
static int back_down;

int netplay_exit_pending(void) { return leaving!=EXIT_IDLE; }
int netplay_exit_pause(void) { return leaving==EXIT_PAUSE; }
void netplay_exit_unloading(void) { exit_phase(EXIT_UNLOAD); }
int netplay_transition;
static volatile LONG host_action;
static unsigned action_age;
static DWORD read_pad(DWORD port, XBOX_INPUT_STATE *state);
static uint32_t tick;
enum { WINDOW=LAN_WINDOW, STAMPS=WINDOW*4 };
_Static_assert(LAN_HIT_QUEUE>=WINDOW*PARTY_MAX*2,"Drain a full window of impacts");
static struct {
    int active, remaining;
    uint32_t acked, frames, action;
    int64_t due, frequency;
    DWORD last, last_fire, gap_max, sent[STAMPS];
    struct { uint32_t weapon, value; DWORD changed; } ammo[PARTY_MAX];
    PartyInput tx;
    PartyStep rx;
    PartyReader reader;
    LanTrack tracks[PARTY_MAX];
    struct { float z; uint32_t life,stamp; } height[PARTY_MAX];
    LanLook look[PARTY_MAX];
    unsigned track_leader;
    XBOX_GAMEPAD remote[PARTY_MAX],buttons;
    LanTrigger send_fire, fire[PARTY_MAX];
    LanHistory poses;
    uint32_t launches[128];
    unsigned launched, sent_launches;
    LanShotView latest;
    int sent_moving;
    unsigned burst_max,warps;
    float max_correction;
    unsigned owned;
    struct { uint32_t definition,life,since,attempt; } loadout[PARTY_MAX];
    unsigned char direct_serial, direct_down;
    LanPacing pacing;
} flow;
/* The network step counter advances only on sends. USB, animations and
 * the ready countdown use local frames even during a long round trip. */
static struct {
    PartyInput request;
    PartyStep reply;
    unsigned received, frames;
    LanPacing pacing;
    int pending, done, shared, sent;
    unsigned pulse, queued, repeat;
    unsigned previewed, preview_pulse;
    XBOX_GAMEPAD preview_pad;
    XBOX_GAMEPAD previous, queue[32], replay[PARTY_MAX];
} entry;
/* Only retain locally observed players between the look update and the
 * next frame boundary. The network carries values, never guest pointers.
 * Reorder the look updates by the local controller table each frame. */
typedef struct {
    volatile float *xyz, *pitch, *yaw, *health, *maximum;
    volatile uint32_t *ammo;
    uint32_t weapon, equipped;
} Player;
typedef struct { float health, maximum; uint32_t ammo, weapon; } Stats;
static Player *current;
static Player players[4];
static unsigned count, corrections, mismatches;

void netplay_track(volatile float *xyz, volatile float *pitch, volatile float *yaw)
{
    for (unsigned i=0; i<count; ++i)
        if (players[i].xyz == xyz) { current = &players[i]; return; }
    current = NULL;
    if (count < netplay_seats) {
        current = &players[count];
        players[count].xyz = xyz;
        players[count].pitch = pitch;
        players[count].yaw = yaw;
        ++count;
    }
}

/* The USA game normally processes controller 2 first. Match by player
 * object before serializing so both peers use controller order on the wire. */
void netplay_order(volatile float *host_xyz, volatile float *join_xyz)
{
    if (count==2 && players[1].xyz==host_xyz && players[0].xyz==join_xyz) {
        Player temp=players[0];
        players[0]=players[1];
        players[1]=temp;
    }
}

void netplay_order_four(volatile float **xyz)
{
    if (count<3 || count>4) return;
    for (unsigned i=0;i<count;i++) for (unsigned j=i;j<count;j++)
        if (players[j].xyz==xyz[i]) {
            Player temp=players[i]; players[i]=players[j]; players[j]=temp;
            break;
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
    current->equipped = 0;
}

void netplay_equipped(uint32_t definition)
{
    if (current) current->equipped=definition;
}

static SRWLOCK lock = SRWLOCK_INIT;
static XBOX_INPUT_STATE pads[4];

int netplay_take_teleport(unsigned seat,volatile float *xyz)
{
    if (seat>=4 || !prediction[seat].teleported || players[seat].xyz!=xyz) return 0;
    prediction[seat].teleported=0;
    return 1;
}

/* Takeoff animation starts before a delayed feet sample begins rising. */
int netplay_jump_pressed(unsigned seat)
{
    return flow.active && seat<PARTY_MAX && seat!=slot &&
           pads[seat].Gamepad.bAnalogButtons[3]>30;
}

int netplay_aiming(unsigned seat)
{
    return netplay_view && seat<netplay_seats && pads[seat].Gamepad.bAnalogButtons[6]>30;
}


/* Use the shooter's camera orientation for aimed fire. The authority
 * still owns the muzzle, projectile, recoil, collision and damage. */
static LanShotView shot_view(uint32_t step)
{
    LanShotView v={0};
    if (!flow.active || count!=roster.count || count>4) return v;
    v.step=step;
    for (unsigned i=0;i<count;i++) {
        if (!(*players[i].health>0)) continue;
        v.live|=1u<<i;
        for (unsigned k=0;k<3;k++) v.feet[i][k]=players[i].xyz[k];
    }
    return v;
}

static void observe_sights(unsigned i, const XBOX_GAMEPAD *pad, float pitch, float yaw)
{
    int remote=simulation || i!=slot;
    if (!async_match || i>=PARTY_MAX || (remote && !authoritative())) return;
    LanSight *sight=&flow.fire[i].sight;
    *sight=(LanSight){0};
    if (!isfinite(yaw) || fabsf(yaw)>100.f || !(fabsf(pitch)<1.57f)) return;
    /* The mouse modifies the local camera outside the virtual pad. Replaying
     * the stick alone leaves the host's shooter looking in the old direction,
     * so even a correct shot sample fails the native forward-cone check.
     * Apply only the sender's rotation, never their position or health. */
    if (i>=count || !players[i].health || !(*players[i].health>0)) return;
    if (remote && !flow.active) {
        *players[i].pitch=pitch;
        *players[i].yaw=yaw;
    }
    if (pad->bAnalogButtons[6]<=30) return;
    sight->pitch=pitch;
    sight->yaw=yaw;
    sight->stamp=GetTickCount();
    if (!remote && !authoritative()) sight->view=shot_view(flow.acked);
}

int netplay_shot_angles(unsigned i, float *pitch, float *yaw)
{
    if (!async_match || ((simulation || i!=slot) && !authoritative()) ||
        i>=PARTY_MAX) return 0;
    DWORD now=GetTickCount();
    LanTrigger *trigger=&flow.fire[i];
    LanSight sight=trigger->press;
    if (!lan_take_press(trigger,now,pitch,yaw)) {
        sight=trigger->sight;
        if (!netplay_aiming(i) || !sight.stamp || now-sight.stamp>250) return 0;
        *pitch=sight.pitch;
        *yaw=sight.yaw;
    }
    if (flow.active && authoritative() && (simulation || i!=slot) && sight.view.step) {
        LanShotView live=flow.latest;
        lan_contact(&flow.poses,&sight.view,&live,i,now,pitch,yaw);
    }
    return 1;
}

enum Screen { OTHER, SEATS, SETTINGS, LOBBY, ROUND, RESULTS, PAUSE };
static enum Screen stage;
int netplay_waiting_camera(void)
{
    return netplay_active && stage==ROUND && netplay_player>1 && !leaving;
}

/* The guest can draw split cameras behind the lobby and round description
 * before the first synchronized look updates. The renderer filters only
 * split rectangles, so keep the assigned view through menu flag changes.
 * netplay_view remains the gameplay-ready signal for timing and scores. */
int netplay_render_view(void)
{
    if (leaving) return exit_view;
    if (!netplay_active || netplay_player < 1 || netplay_player > netplay_seats)
        return 0;
    return netplay_player + (netplay_seats >= 3 ? 4 : 0);
}
static unsigned age, ready, previous, confirm, consecutive, quiet, cancel_mask;
static DWORD ping_ms, last_rx, last_ping, reply_ms;
/* Match replies include other seats' wait time. ENet already smooths
 * independent transport ACKs. TCP uses socket RTT where available. */
static void measure_party(DWORD elapsed)
{
    reply_ms=elapsed;
    DWORD now=GetTickCount();
    if (last_ping && now-last_ping<250) return;
    DWORD sample=lan_rtt(peer,elapsed);
    /* Display only. Never feed the presentation filter back into pacing,
     * hit validation or ammo reconciliation. */
    if (ping_ms && sample) sample=lan_display_rtt(ping_ms,sample);
    ping_ms=sample;
    last_ping=now;
}
static int stalled;
static int local_paused, score_down;
static volatile LONG leave_requested, show_score;
static volatile LONG parked, retry_requested;
int netplay_disconnected(void) { return parked!=0; }
void netplay_retry(void) { if (parked) InterlockedExchange(&retry_requested,1); }
void (*netplay_pause)(void);
void (*netplay_notice)(const char *);
static char remote_name[16]="Player 2", local_name[16];
static char status[96];
static unsigned deaths[4], was_alive[4];
LanScores netplay_local_scores,netplay_match_scores;
int netplay_apply_scores;
static unsigned delays[4], connected_mask;
#ifdef LAN_TEST_LOOPBACK
unsigned netplay_test_seats(void) { return connected_mask; }
unsigned netplay_test_step(void) { return flow.acked; }
#endif

static int board_open;
void (*netplay_board)(const char *);
void (*netplay_preview)(int);
static float confirmed_hp[4];
static unsigned pending_death;

/* Mixer ownership follows the same seat/life as combat, including
 * the frame before the client delivers a confirmed death to the guest. */
unsigned netplay_voice_life(unsigned seat)
{
    if (!netplay_active || !netplay_view || seat>=(unsigned)netplay_seats ||
        seat>=PARTY_MAX || stage!=ROUND || netplay_transition ||
        (pending_death&(1u<<seat)) || (party && !(connected_mask&(1u<<seat)))) return 0;
    return deaths[seat]+1;
}

/* Only dispatch a falling edge for a live local controller. The game owns
 * the actor and its native death and respawn state machine. */
int netplay_take_death(unsigned seat,volatile float *health)
{
    if (!netplay_active || !async_match || seat>=netplay_seats || !(pending_death & (1u<<seat)) ||
        players[seat].health!=health) return 0;
    pending_death &= ~(1u<<seat);
    return *health>0;
}

/* Hit IDs belong to a round, not a socket. Rebuilding flow on a TCP
 * resume must not turn new shots into duplicates of earlier contacts. */
static struct {
    LanShooter shooter[PARTY_MAX];
    LanImpacts outgoing, incoming;
    uint32_t hit_serial;
    unsigned rejected, accepted;
} contacts;

void netplay_launch(unsigned from,uint32_t weapon)
{
    if (!netplay_active || !flow.active || stage!=ROUND || authoritative() ||
        from!=slot || !weapon || weapon==UINT32_MAX) return;
    if (flow.launched-flow.sent_launches<128)
        flow.launches[flow.launched++%128]=weapon;
}

/* Called only for direct player/projectile contacts in the USA game.
 * Exactly one simulation decides contact: the weapon owner's. Otherwise
 * the same round could take health twice, in either arrival order. */
int netplay_bullet(unsigned from,unsigned victim,uint32_t weapon,unsigned region,float damage)
{
    if (!netplay_active || !flow.active || !async_match || stage!=ROUND ||
        from>=roster.count || victim>=roster.count || from==victim) return 0;
    if (authoritative()) return simulation || from!=slot;
    if (from==slot && (connected_mask&(1u<<victim)) && damage>0 && isfinite(damage) &&
        region<64 && weapon && weapon!=UINT32_MAX) {
        LanImpact h={++contacts.hit_serial,deaths[victim],weapon,fminf(damage,100.f),
                     (uint16_t)victim,(uint16_t)region};
        if (!lan_enqueue_hit(&contacts.outgoing,from,h))
            fprintf(stderr,"[NET] Bullet report queue full\n");
    }
    return 0;
}

int netplay_take_hit(LanDelivery *out)
{
    if (!netplay_active || !flow.active || !authoritative() || !async_match ||
        stage!=ROUND || netplay_transition) return 0;
    while (lan_pop_hit(&contacts.incoming,out)) {
        unsigned victim=out->hit.victim;
        if (out->hit.life==deaths[victim] && (connected_mask&(1u<<victim)) &&
            (connected_mask&(1u<<out->shooter))) return 1;
    }
    return 0;
}

/* The guest health setter also decides whether an impact can be lethal.
 * Suppress speculative damage on the client while the host says alive.
 * Keep native respawn initialization and combat callbacks intact. */
float netplay_damage(unsigned seat,float before,float proposed)
{
    if (netplay_active && !authoritative() && async_match && seat<netplay_seats && before>0 &&
        proposed<before && confirmed_hp[seat]>0 && confirmed_hp[seat]<=100)
        return confirmed_hp[seat];
    return proposed;
}
static int had_round;
static XBOX_GAMEPAD history[2];
static DWORD remote_stamp;
static unsigned char remote_stage;
static int start_match;
static volatile LONG vote_key;
static unsigned vote,peer_vote, countdown;
static volatile LONG ballot_key,recall_key;
static char selection[33],recall[33];
static unsigned direction,selection_len,recall_at,recall_age;
static int selecting;
static unsigned char ballots[4];
static const char *maps[]={"No vote","Rematch","Up in Flames","Up-close and Personal",
    "Meet me in Bastogne","Crash Landing","Crossing the Styx","Epiphany","Frostbite",
    "Outskirt Skirmish","For the Motherland","Cellar Rats","Winter's Harvest",
    "Sniper Square","End of the Line","Stage Fright","Crimson Shores"};
enum { OPTIONS=sizeof maps/sizeof maps[0] };
static void notice(const char *msg) { if (netplay_notice) netplay_notice(msg); }

static const char *seat_name(unsigned seat)
{
    return party ? roster.names[seat] : seat==slot ? local_name : remote_name;
}

/* Validate scalar values only. The network never supplies a destination. */
static void accept_scores(const LanScores *next)
{
    if (next->valid!=1 || next->teams>1) return;
    int killer=-1,victim=-1,nkills=0,ndead=0;
    for (int i=0;i<2;i++)
        if (next->team_score[i]<-9999 || next->team_score[i]>99999) return;
    for (int i=0;i<netplay_seats;i++) {
        LanScore r=next->row[i],old=netplay_match_scores.row[i];
        if (r.kills<0 || r.kills>9999 || r.deaths<0 || r.deaths>9999 ||
            r.points < -9999 || r.points>9999 || r.score < -9999 ||
            r.score>99999 || next->team[i]>1) return;
        if (r.kills>old.kills) { killer=i; nkills+=r.kills-old.kills; }
        if (r.deaths>old.deaths) { victim=i; ndead+=r.deaths-old.deaths; }
    }
    if (netplay_match_scores.valid && ndead==1) {
        char msg[48];
        if (nkills==1 && killer!=victim)
            snprintf(msg,sizeof msg,"%.15s killed %.15s",seat_name(killer),seat_name(victim));
        else snprintf(msg,sizeof msg,"%.15s died",seat_name(victim));
        notice(msg);
    }
    netplay_match_scores=*next;
    netplay_apply_scores=!authoritative();
}

static void result_choice(void)
{
    LONG key=InterlockedExchange(&ballot_key,0);
    if (!key || stage!=RESULTS) return;
    unsigned char *choice=&ballots[slot];
    if (key==VK_F7) *choice=*choice==1 ? 0 : 1;
    else if (key==VK_F6) *choice=(*choice<2 || *choice==OPTIONS-1) ? 2 : *choice+1;
    else *choice=*choice<=2 ? OPTIONS-1 : *choice-1;
    InterlockedExchange(&show_score,2); /* vote feedback always opens */
}

/* Map votes recommend a choice. Only the host drives the native setup
 * screen, which also enforces game-mode and map compatibility. */
static int result_winner(void)
{
    int votes[OPTIONS]={0},best=0,tied=0;
    for (int i=0;i<netplay_seats;i++) if (ballots[i]<OPTIONS) votes[ballots[i]]++;
    for (int i=1;i<OPTIONS;i++) {
        if (!votes[i]) continue;
        if (!best || votes[i]>votes[best]) { best=i; tied=0; }
        else if (votes[i]==votes[best]) tied=1;
    }
    return tied ? -1 : best;
}

static void scoreboard(void)
{
    LONG request=InterlockedExchange(&show_score,0);
    if (!netplay_board) return;
    int was_open=board_open;
    if (request==1) board_open=!board_open;
    if (request==2) board_open=1;
    if (!netplay_view && stage!=RESULTS) board_open=0;
    if (!board_open) {
        if (was_open) { netplay_board(NULL); if (netplay_preview) netplay_preview(0); }
        return;
    }
    char board[512];
    int offset=snprintf(board,sizeof board,"%-17s %5s %5s %6s %6s\n","PLAYER","K","D","SCORE","MS");
    for (int i=0;i<netplay_seats;i++) {
        LanScore r=netplay_match_scores.row[i];
        char label[20],latency[16];
        snprintf(label,sizeof label,"%c%c%.15s",slot==i ? '>' : ' ',
                 netplay_match_scores.teams ? "AB"[netplay_match_scores.team[i]] : ' ',seat_name(i));
        if (party && !(connected_mask&(1u<<i))) strcpy(latency,"OFF");
        else if (!party && i==leader) strcpy(latency,"HOST");
        else snprintf(latency,sizeof latency,"%lu",(unsigned long)(party ? delays[i] : ping_ms));
        if (netplay_match_scores.valid)
            offset+=snprintf(board+offset,sizeof board-offset,"%-17s %5d %5d %6d %6s\n",
                label,r.kills,r.deaths,r.score,latency);
        else offset+=snprintf(board+offset,sizeof board-offset,"%-17s %5s %5u %6s %6s\n",
                label,"-",deaths[i],"-",latency);
    }
    if (stage==RESULTS) {
        int best=result_winner();
        offset+=snprintf(board+offset,sizeof board-offset,"F5/F6 Map     F7 Rematch     Host decides\n");
        snprintf(board+offset,sizeof board-offset,"You: %.21s\nVote: %.21s\n",
                 maps[ballots[slot]],best<0 ? "Tie" : maps[best]);
    }
    if (netplay_preview) {
        int map=stage==RESULTS ? ballots[slot] : 0;
        netplay_preview(map>=2 ? (map==16 ? 66 : 49+map) : 0);
    }
    netplay_board(board);
}

static void clean_name(char *out,const char *input)
{
    int j=0;
    for (; *input && j<15; input++) {
        unsigned char c=*input;
        if ((c>='A' && c<='Z') || (c>='a' && c<='z') ||
            (c>='0' && c<='9') || c=='-' || c=='_' || c==' ') out[j++]=c;
    }
    out[j]=0;
    if (!j) strcpy(out,"Player");
}

/* MP_Stats sorts rows before formatting. Use its stored player index,
 * never the displayed row number. Leave offline profile strings alone. */
/* The guest builds two temporary arrays before sorting the final rows.
 * Read by controller, never by sorted rank. Leave profile totals alone. */
int netplay_result_row(unsigned seat, int *score, int *points)
{
    const LanScores *s=&netplay_match_scores;
    if (!netplay_active || authoritative() || !s->valid || seat>=(unsigned)netplay_seats ||
        (stage!=ROUND && stage!=RESULTS)) return 0;
    *score=s->teams ? s->team_score[s->team[seat]] : s->row[seat].score;
    *points=s->row[seat].points;
    return 1;
}

int netplay_result_name(unsigned seat, char *out)
{
    if (!netplay_active || seat >= (unsigned)netplay_seats) return 0;
    clean_name(out,seat_name(seat));
    return 1;
}

void netplay_name(char *out)
{
    char name[MAX_COMPUTERNAME_LENGTH+1]={0};
    DWORD size=sizeof name;
    const char *custom=getenv("MOHEA_NAME");
    memset(out,0,16);
    GetComputerNameA(name,&size);
    char saved[16];
    GetPrivateProfileStringA("Player","Name",custom && *custom ? custom : name,saved,sizeof saved,".\\online.ini");
    clean_name(out,saved);
}

void netplay_remote_name(const char *name) { clean_name(remote_name,name); }

const char *netplay_label(const char *key)
{
    if (!strcmp(key,"LANPeer")) {
        if (!netplay_active) return "Disconnected";
        if (countdown) {
            snprintf(status,sizeof status,"Match begins in %u   /   Back to cancel",(countdown+59)/60);
            return status;
        }
        if (netplay_seats>=3) {
            unsigned n=0;
            for (int i=0;i<netplay_seats;i++) n+=(ready>>i)&1;
            snprintf(status,sizeof status,"%u / %d ready   /   %s",n,netplay_seats,
                n==(unsigned)netplay_seats ? (slot ? "Waiting for host" : "Confirm to start") :
                (ready & (1u<<slot)) ? "Back to change" : "Confirm when ready");
            return status;
        }
        const char *state=ready==3 ? (slot ? "Ready   /   Waiting for host" : "Both ready   /   Confirm to start")
            : ready & (1u<<slot) ? "Choosing   /   You are ready"
            : ready ? "Ready" : "Choosing";
        snprintf(status,sizeof status,"%s   /   %s   /   %lu ms",remote_name,state,(unsigned long)ping_ms);
        return status;
    }
    if (!strcmp(key,"LANPlayer")) return local_name;
    return NULL;
}

int netplay_key(unsigned vk)
{
    if (!netplay_active) return 0;
    if (stage==LOBBY && vk==VK_F4) {
        InterlockedExchange(&recall_key,1);
        return 1;
    }
    if (stage==RESULTS && vk>=VK_F5 && vk<=VK_F7) {
        InterlockedExchange(&ballot_key,(LONG)vk);
        return 1;
    }
    if (vk==VK_F7 && netplay_view) {
        InterlockedExchange(&vote_key,1);
        return 1;
    }
    if (slot==leader && netplay_view && (vk==VK_F8 || vk==VK_F9)) {
        InterlockedExchange(&host_action,vk==VK_F8 ? 1 : 2);
        return 1;
    }
    if (vk==VK_TAB && (netplay_view || stage==RESULTS)) { InterlockedExchange(&show_score,1); return 1; }
    if (vk==VK_F10) { InterlockedExchange(&leave_requested,1); return 1; }
    return 0;
}

/* The title movie may already be resident on a return from multiplayer.
 * Its main-menu callback is stronger evidence than an archive lookup. */
void netplay_title_active(void)
{
    if (leaving && leaving!=EXIT_TITLE) {
        fprintf(stderr,"[NET] Returning through cached title\n");
        exit_phase(EXIT_TITLE);
    }
}

void netplay_screen(const char *name)
{
    if (leaving) {
        if (leaving!=EXIT_TITLE && !strcmp(name,"title")) {
            fprintf(stderr,"[NET] Returning through title\n");
            exit_phase(EXIT_TITLE);
        } else if (!strcmp(name,"mp_rounddescription")) {
            /* The map started loading before the disconnect. */
            exit_phase(EXIT_PAUSE);
        } else if (!strcmp(name,"mp_stats")) {
            exit_phase(EXIT_RESULTS);
        } else if (!strncmp(name,"mp_",3) && strcmp(name,"mp_pause")) {
            stage=SETTINGS;
            exit_phase(EXIT_BACK);
        }
        return;
    }
    if (!netplay_active) return;
    enum Screen next;
    if (!strncmp(name,"mp_creategame",13)) next=SETTINGS;
    else if (!strcmp(name,"mp_4photseat")) next=SEATS;
    else if (!strcmp(name,"mp_offlinemain_lobby")) next=LOBBY;
    else if (!strcmp(name,"mp_rounddescription")) next=ROUND;
    else if (!strcmp(name,"mp_stats")) next=RESULTS;
    else if (!strcmp(name,"mp_pause")) next=PAUSE;
    else if (!strcmp(name,"title") && !had_round) next=OTHER;
    else return;
    if (next==stage) return;
    fprintf(stderr,"[NET] screen %s\n",name);
    if (stage==RESULTS && slot==leader) {
        int best=result_winner();
        if (best) notice(best<0 ? "Map vote tied" : maps[best]);
    }
    if (board_open && netplay_board) netplay_board(NULL);
    if (board_open && netplay_preview) netplay_preview(0);
    board_open=0;
    InterlockedExchange(&show_score,0);
    entry.previewed=entry.preview_pulse=0;
    stage=next;
    if (party && entry.done && (next==SETTINGS || next==LOBBY || next==SEATS ||
        (next==RESULTS && !getenv("MOHEA_LOCKSTEP")))) {
        /* Re-enter setup after results without resetting the wire sequence. */
        entry.done=0;
        async_match=netplay_view=netplay_transition=consecutive=0;
        memset(history,0,sizeof history);
    }
    entry.shared=entry.sent=0;
    entry.pulse=entry.queued=entry.repeat=0;
    memset(&entry.previous,0,sizeof entry.previous);
    /* The USA game reports gameplay during Create Game. In that mode
     * Right can issue a squad order and Up can prime a grenade. */
    InterlockedExchange(&g_network_menu_input, next==SETTINGS || next==LOBBY);
    if (next==LOBBY) {
        recall_key=selecting=0;
        direction=selection_len=0;
        selection[0]=0;
    }
    if (next==RESULTS) {
        memset(ballots,0,sizeof ballots);
        ballot_key=0;
        notice("Tab   Results   /   F5 F6 Map   F7 Rematch");
    }
    memset(prediction,0,sizeof prediction);
    age=ready=previous=confirm=start_match=cancel_mask=0;
    countdown=0;
    if (stage==ROUND) {
        memset(&netplay_match_scores,0,sizeof netplay_match_scores);
        vote=peer_vote=vote_key=0;
        had_round=1;
        memset(confirmed_hp,0,sizeof confirmed_hp);
        memset(deaths,0,sizeof deaths);
        memset(was_alive,0,sizeof was_alive);
    }
}

/* Replay only selection directions through the normal local input path.
 * Never confirm on behalf of the player or write a raw skin ID. */
static void lobby_preference(XBOX_GAMEPAD *pad)
{
    if (stage!=LOBBY || age<40 || (ready&(1u<<slot)) || start_match) return;
    const char *key=netplay_seats==4 ? "Selection4" : netplay_seats==3 ? "Selection3" : "Selection2";
    unsigned dir=pad->wButtons&15;
    if (InterlockedExchange(&recall_key,0) && !selection_len) {
        GetPrivateProfileStringA("Player",key,"",recall,sizeof recall,".\\online.ini");
        selecting=recall[0] && strspn(recall,"1248")==strlen(recall);
        recall_at=recall_age=0;
        if (!selecting) notice("No previous selection");
    }
    if (dir || pad->bAnalogButtons[0] || pad->bAnalogButtons[1]) selecting=0;
    if (selecting) {
        if (recall_age<6) {
            dir=(unsigned)(recall[recall_at]-'0');
            pad->wButtons|=(WORD)dir;
        }
        if (++recall_age==16) {
            recall_age=0;
            if (!recall[++recall_at]) selecting=0;
        }
    }
    if (dir && dir!=direction && !(dir&(dir-1)) && selection_len<32) {
        selection[selection_len++]=(char)('0'+dir);
        selection[selection_len]=0;
    }
    direction=dir;
    if (selection_len && pad->bAnalogButtons[0]>32 && !(previous&(1u<<slot)))
        WritePrivateProfileStringA("Player",key,selection,".\\online.ini");
}

static void lobby_input(void)
{
    XBOX_GAMEPAD *a=&pads[0].Gamepad, *b=&pads[1].Gamepad;
    if (stage==SEATS) {
        /* Join and confirm using the game's existing player setup callbacks. */
        if (netplay_seats>=3) {
            memset(pads,0,sizeof pads);
            /* Register every seat before anyone can trigger AreAllPlayersReady. */
            if (age>=90 && age<540 && age%30<8)
                pads[(1+(age-90)/30)%netplay_seats].Gamepad.bAnalogButtons[0]=255;
            return;
        }
        if (age<460) {
            memset(a,0,sizeof *a);
            memset(b,0,sizeof *b);
            if (age>=90 && age%30<6) {
                if (age<180 || age>=270) a->bAnalogButtons[0]=255;
                else b->bAnalogButtons[0]=255;
            }
        }
    } else if (stage==LOBBY) {
        unsigned down=0,back=0;
        for (int i=0;i<netplay_seats;i++) {
            if (pads[i].Gamepad.bAnalogButtons[0]>32) down|=1u<<i;
            if (pads[i].Gamepad.bAnalogButtons[1]>32) back|=1u<<i;
        }
        unsigned edge=down & ~previous;
        previous=down;
        if (age<40 && !party) edge=0;
        if (ready==((1u<<netplay_seats)-1) && (edge&1) && !back)
            if (!countdown) countdown=180;
        if (back) countdown=0;
        if (countdown && !--countdown) start_match=1;
        ready |= edge;
        for (unsigned i=0;i<netplay_seats;i++) {
            XBOX_GAMEPAD *pad=&pads[i].Gamepad;
            if (pad->bAnalogButtons[1]<=32) cancel_mask &= ~(1u<<i);
            if (cancel_mask & (1u<<i)) pad->bAnalogButtons[1]=0;
            if (ready & (1u<<i)) {
                if (!start_match && pad->bAnalogButtons[1]>32) {
                    ready &= ~(1u<<i);
                    cancel_mask |= 1u<<i;
                }
                memset(pad,0,sizeof *pad);
            }
            pad->bAnalogButtons[0]=0;
        }
        if (start_match) {
            unsigned index=confirm/18;
            if (index<netplay_seats && confirm%18<7)
                pads[(index+1)%netplay_seats].Gamepad.bAnalogButtons[0]=255;
            if (++confirm>180) ready=start_match=confirm=0;
        }
    }
}

/* Match active five-second grenade projectiles by definition, remaining
 * life and nearby trajectory. Never retain guest pointers between ticks. */
enum { HEADER=132, SCORE_OFFSET=HEADER+FLIGHTS*sizeof(Flight), PACKET=SCORE_OFFSET+sizeof(LanScores) };
static Flight flights[FLIGHTS];
static unsigned used;
static DWORD flight_stamp;

void netplay_grenade(uint32_t kind, volatile float *pos, volatile float *life)
{
    if (!netplay_active || !async_match || !kind) return;
    if (authoritative()) {
        if (used==FLIGHTS) return;
        Flight *f=&flights[used++];
        if (getenv("MOHEA_TRACE") && tick%15==0)
            fprintf(stderr,"[NET] grenade %08x life %.2f pos %.2f %.2f %.2f\n",kind,*life,pos[0],pos[1],pos[2]);
        f->kind=kind;
        f->life=*life;
        for (int j=0;j<3;j++) f->pos[j]=pos[j];
        return;
    }
    if (GetTickCount()-flight_stamp>200) return;
    Flight *nearest=NULL;
    float best=64;
    for (unsigned i=0;i<FLIGHTS;i++) {
        Flight *f=&flights[i];
        if (f->kind!=kind || !(f->life>0 && f->life<=400 && fabsf(f->life-*life)<60)) continue;
        float d=0;
        for (int j=0;j<3;j++) {
            float delta=f->pos[j]-pos[j];
            d+=delta*delta;
        }
        if (d<best) { nearest=f; best=d; }
    }
    if (!nearest || !isfinite(best)) return;
    for (int j=0;j<3;j++) {
        pos[j]=nearest->pos[j];
    }
    if (getenv("MOHEA_TRACE") && tick%3==0)
        fprintf(stderr,"[NET] corrected grenade %08x life %.2f\n",kind,nearest->life);
    *life=nearest->life;
    nearest->kind=0;
}

static char sendbuf[PACKET], recvbuf[PACKET], latest[PACKET];
static unsigned tx,rx;
static uint32_t last_sequence;
static int have_latest;
/* Direct matches retain TCP for lobby, lifecycle and corrections. ENet
 * sequences disposable snapshots independently of that ordered stream. */
static ENetHost *motion;
static ENetPeer *motion_peer;
static ENetAddress motion_address;
static unsigned char local_nonce[16], remote_nonce[16];
static DWORD last_udp, last_sync;
static int udp_live;
static void close_motion(void)
{
    if (motion) enet_host_destroy(motion);
    motion=NULL;
    motion_peer=NULL;
    last_udp=last_sync=udp_live=0;
    memset(local_nonce,0,sizeof local_nonce);
}

static void open_motion(void)
{
    struct sockaddr_in local={0}, remote={0};
    int size=sizeof local;
    close_motion();
    if (party || getenv("MOHEA_TCP_ONLY") || getenv("MOHEA_RELAY") || !lan_enet_init()) return;
    if (getsockname(peer,(struct sockaddr*)&local,&size) ||
        getpeername(peer,(struct sockaddr*)&remote,&size) ||
        BCryptGenRandom(NULL,local_nonce,sizeof local_nonce,BCRYPT_USE_SYSTEM_PREFERRED_RNG)) return;
    ENetAddress bind_to={local.sin_addr.s_addr,slot ? 0 : ntohs(local.sin_port)};
    motion_address.host=remote.sin_addr.s_addr;
    motion_address.port=ntohs(remote.sin_port);
    motion=enet_host_create(&bind_to,1,1,0,0);
    if (motion) {
        motion->maximumPacketSize=PACKET;
        motion->maximumWaitingData=64*PACKET;
    }
}

static void send_motion(const char *out)
{
    if (!motion_peer && slot) {
        enet_uint32 token;
        memcpy(&token,remote_nonce,sizeof token);
        motion_peer=enet_host_connect(motion,&motion_address,1,token);
    }
    if (motion_peer && motion_peer->state==ENET_PEER_STATE_CONNECTED) {
        ENetPacket *p=enet_packet_create(out,PACKET,0);
        if (p && enet_peer_send(motion_peer,0,p)) enet_packet_destroy(p);
    }
    enet_host_flush(motion);
}
static int read_motion(char *data)
{
    ENetEvent event;
    while (enet_host_service(motion,&event,0)>0) {
        if (event.type==ENET_EVENT_TYPE_CONNECT) {
            enet_uint32 token;
            memcpy(&token,local_nonce,sizeof token);
            if (!slot && (event.peer->address.host!=motion_address.host || event.data!=token))
                enet_peer_disconnect_now(event.peer,0);
            else motion_peer=event.peer;
        } else if (event.type==ENET_EVENT_TYPE_DISCONNECT) {
            motion_peer=NULL;
            udp_live=0;
        } else if (event.type==ENET_EVENT_TYPE_RECEIVE) {
            int ok=event.peer==motion_peer && event.packet->dataLength==PACKET;
            if (ok) memcpy(data,event.packet->data,PACKET);
            enet_packet_destroy(event.packet);
            return ok ? PACKET : 0;
        }
    }
    return -1;
}

static uint32_t packet_id(const char *buf)
{
    uint32_t id;
    memcpy(&id,buf+4,4);
    return ntohl(id);
}

static void party_goodbye(void)
{
    if (party && peer!=INVALID_SOCKET && netplay_active) {
        PartyInput bye={0};
        bye.control.action=3;
        bye.control.step=tick+1;
        lan_write(peer,&bye,sizeof bye);
    }
}

static void detach(const char *reason)
{
    fprintf(stderr,"[NET] %s at tick %u\n",reason,tick);
    InterlockedExchange(&parked,0);
    InterlockedExchange(&retry_requested,0);
    party_goodbye();
    close_motion();
    if (peer!=INVALID_SOCKET) {
        lan_close(peer);
        peer=INVALID_SOCKET;
    }
    WSACleanup();
    if (netplay_notice) netplay_notice(reason);
    if (netplay_board) netplay_board(NULL);
    if (netplay_preview) netplay_preview(0);
    board_open=score_down=0;
    netplay_transition=0;
    exit_view=netplay_render_view();
    if (stage!=OTHER) {
        exit_phase(stage==ROUND ? EXIT_PAUSE : stage==RESULTS ? EXIT_RESULTS : EXIT_BACK);
        if (netplay_notice) netplay_notice("Returning to main menu...");
    }
    InterlockedExchange(&g_network_menu_input,0);
    netplay_active=netplay_view=netplay_player=0;
    /* Keep the same virtual controllers connected. A single poll of real
     * pads here can open the controller-disconnected dialog mid-unload. */
    AcquireSRWLockExclusive(&lock);
    memset(pads,0,sizeof pads);
    ReleaseSRWLockExclusive(&lock);
    if (!leaving) xbox_network_input=NULL;
    count=0;
    current=NULL;
    _putenv("MOHEA_NET=");
    if (simulation) exit(0);

}

/* The native menu stack owns profile and controller cleanup. Unwind it
 * locally with separated Back presses until the title loads. Never send
 * Back to the title itself. A slow unload is not proof of a menu return. */
void netplay_exit_frame(void)
{
    if (!leaving) return;
    ++leave_age;
    if (leaving==EXIT_TITLE && leave_age>=12) {
        xbox_network_input=NULL;
        exit_phase(EXIT_IDLE);
        exit_view=0;
        stage=OTHER;
        fprintf(stderr,"[NET] Main menu control restored\n");
        return;
    }
    /* A cached setup screen may not trigger a new file lookup. Continue
     * unwinding it instead of exposing the offline menu after a timeout. */
    if (leaving==EXIT_UNLOAD && leave_age>=300) exit_phase(EXIT_BACK);
    XBOX_INPUT_STATE discarded;
    xbox_InputPollLocal(0,&discarded);
    AcquireSRWLockExclusive(&lock);
    memset(pads,0,sizeof pads);
    /* A cached pause menu consumes Back to resume the round. Reopen
     * Start to load the exit movie instead of sending Back forever. */
    if (leaving==EXIT_BACK && stage==PAUSE && leave_age>=60)
        exit_phase(EXIT_PAUSE);
    /* Opening pause first loads the help bar. A second Start before
     * mp_pause.big arrives cancels that load and can loop forever. */
    extern int recomp_menu_up(void);
    if (leaving==EXIT_PAUSE) {
        unsigned pulse=leave_age%90;
        if (pulse>=10 && pulse<17 && !recomp_menu_up())
            pads[0].Gamepad.wButtons=16;
        if (leave_age>=240 && recomp_menu_up()) {
            stage=PAUSE;
            exit_phase(EXIT_BACK);
        }
    } else if (leave_age%20>=6 && leave_age%20<12) {
        if (leaving==EXIT_RESULTS) pads[0].Gamepad.bAnalogButtons[0]=255;
        if (leaving==EXIT_BACK) pads[0].Gamepad.bAnalogButtons[1]=255;
    }
    ++tick;
    for (int i=0;i<netplay_seats;i++) pads[i].dwPacketNumber=tick;
    ReleaseSRWLockExclusive(&lock);
    xbox_network_input=read_pad;
}

static int receive_packet(char *in)
{
    uint32_t seq,echo;
    memcpy(&seq,in+4,4);
    seq=ntohl(seq);
    if (memcmp(in,"MEA",3) || in[3]!=LAN_VERSION || (unsigned char)in[26]>2 || seq<=last_sequence ||
        (!async_match && seq!=last_sequence+1) || (unsigned char)in[99]>PAUSE) return 0;
    last_sequence=seq;
    last_rx=GetTickCount();
    memcpy(&remote_stamp,in+100,4);
    memcpy(&echo,in+104,4);
    if (echo && last_rx-echo<10000 && last_rx-last_ping>=250) {
        ping_ms=last_rx-echo;
        last_ping=last_rx;
    }
    remote_stage=(unsigned char)in[99];
    if (async_match && remote_stage==ROUND) {
        XBOX_GAMEPAD pad;
        memcpy(&pad,in+8,sizeof pad);
        if (!slot && count==2 && in[26]==2) {
            float angles[2];
            memcpy(angles,in+27+20+12,sizeof angles);
            observe_sights(1,&pad,angles[0],angles[1]);
        }
        lan_trigger_snapshot(&flow.fire[1-slot],pad.bAnalogButtons[7],(unsigned char)in[131]);
    }
    return 1;
}

static int exact(char *p,int size,int writing)
{
    while (size) {
        int n=writing ? send(peer,p,size,0) : recv(peer,p,size,0);
        if (n<=0) return 0;
        p+=n; size-=n;
    }
    return 1;
}

/* Menus exchange every action. During matches the host and client advance
 * independently. Bound each direction to one partially transferred snapshot
 * and consume the newest complete state. Never mix bytes from two updates. */
static int exchange(char *out,char *in)
{
    DWORD now=GetTickCount();
    if (async_match && slot && count==2)
        lan_record(&prediction[slot],now,players[slot].xyz);
    memcpy(out+100,&now,4);
    memcpy(out+104,&remote_stamp,4);
    memcpy(out+112,local_nonce,16);
    out[128]=motion ? 2 : 0;
    out[129]=(char)vote;
    if (!async_match) {
        if (!exact(out,PACKET,1) || !exact(in,PACKET,0) || !receive_packet(in)) return 0;
        if (in[128]!=2) close_motion();
        memcpy(remote_nonce,in+112,16);
        return 1;
    }
    /* Lifecycle markers only travel on the ordered channel. Keep sending
     * TCP until bidirectional UDP is confirmed, and resume it on loss. */
    out[130]=udp_live && now-last_udp<300;
    if (motion && !out[108]) send_motion(out);
    int reliable=out[108] || !out[130] || !latest[130] || now-last_sync>=120 ||
        memcmp(sendbuf+SCORE_OFFSET,out+SCORE_OFFSET,sizeof(LanScores)) ||
        memcmp(sendbuf+109,out+109,3) || sendbuf[129]!=out[129] ||
        memcmp(sendbuf+8,out+8,10) || memcmp(sendbuf+67,out+67,32);
    int n;
    if (!tx && reliable) {
        memcpy(sendbuf,out,PACKET);
        tx=PACKET;
        last_sync=now;
    }
    if (tx) {
        n=send(peer,sendbuf+PACKET-tx,tx,0);
        if (n>0) tx-=n;
        else if (n==0 || WSAGetLastError()!=WSAEWOULDBLOCK) return 0;
    }
    XBOX_GAMEPAD taps={0};
    int fresh=0;
    for (unsigned j=0;j<64;j++) {
        n=recv(peer,recvbuf+rx,PACKET-rx,0);
        if (n<0 && WSAGetLastError()==WSAEWOULDBLOCK) break;
        if (n<=0) return 0;
        rx+=n;
        if (rx!=PACKET) continue;
        rx=0;
        if (packet_id(recvbuf)<=last_sequence) continue;
        if (!receive_packet(recvbuf)) return 0;
        memcpy(latest,recvbuf,PACKET);
        XBOX_GAMEPAD pad;
        memcpy(&pad,latest+8,18);
        taps.wButtons |= pad.wButtons;
        for (int k=0;k<8;k++) if (pad.bAnalogButtons[k]>taps.bAnalogButtons[k])
            taps.bAnalogButtons[k]=pad.bAnalogButtons[k];
        fresh=have_latest=1;
        if (latest[108]) break;
    }
    if (motion && !latest[108] && !out[108]) {
        char packet[PACKET];
        for (unsigned j=0;j<64;j++) {
            n=read_motion(packet);
            if (n<0) break;
            if (n!=PACKET || packet[108] || packet[99]!=ROUND ||
                memcmp(packet+112,remote_nonce,16)) continue;
            if (!udp_live) fprintf(stderr,"[NET] ENet UDP gameplay connected\n");
            udp_live=1;
            last_udp=GetTickCount();
            if (packet_id(packet)<=last_sequence || !receive_packet(packet)) continue;
            memcpy(latest,packet,PACKET);
            XBOX_GAMEPAD pad;
            memcpy(&pad,packet+8,18);
            taps.wButtons|=pad.wButtons;
            for (int k=0;k<8;k++) if (pad.bAnalogButtons[k]>taps.bAnalogButtons[k])
                taps.bAnalogButtons[k]=pad.bAnalogButtons[k];
            fresh=have_latest=1;
        }
    }
    DWORD silence=GetTickCount()-last_rx;
    if (silence>12000) return 0;
    if (silence>750 && !stalled) { stalled=1; notice("Waiting for connection..."); }
    if (fresh && stalled) { stalled=0; notice("Connection restored"); }
    if (!have_latest) return 2;
    memcpy(in,latest,PACKET);
    if (fresh) memcpy(in+8,&taps,10);
    else if (silence>250) memset(in+8,0,18);
    if (latest[108] || out[108]) {
        /* End-of-round barrier: drain earlier snapshots before menu input. */
        u_long mode=0;
        if (ioctlsocket(peer,FIONBIO,&mode)) return 0;
        if (tx && !exact(sendbuf+PACKET-tx,tx,1)) return 0;
        if (!sendbuf[108]) {
            out[108]=1;
            uint32_t marker=htonl(++tick);
            memcpy(out+4,&marker,4);
            if (!exact(out,PACKET,1)) return 0;
        }
        while (!in[108]) {
            if (!exact(recvbuf+rx,PACKET-rx,0)) return 0;
            rx=0;
            if (packet_id(recvbuf)<=last_sequence) continue;
            if (!receive_packet(recvbuf)) return 0;
            memcpy(in,recvbuf,PACKET);
        }
        int action=slot ? in[111] : out[111];
        if (action==1 || action==2) {
            netplay_transition=action;
            action_age=0;
            fprintf(stderr,"[NET] host requested %s\n",action==1 ? "rematch" : "map selection");
        }
        udp_live=0;
        tx=rx=async_match=have_latest=consecutive=quiet=0;
        memset(in+8,0,18);
        return 2;
    }
    return fresh ? 1 : 2;
}
static void fail(const char *what)
{
    fprintf(stderr, "[NET] %s at tick %u (Winsock %d)\n", what, tick, WSAGetLastError());
    fflush(stderr);
    exit(2);
}

static void shutdown_net(void)
{
    InterlockedExchange(&parked,0);
    InterlockedExchange(&retry_requested,0);
    party_goodbye();
    close_motion();
    if (peer != INVALID_SOCKET) { lan_close(peer); peer=INVALID_SOCKET; WSACleanup(); }
}

static DWORD read_pad(DWORD port, XBOX_INPUT_STATE *state)
{
    if (!state || port >= netplay_seats) return ERROR_DEVICE_NOT_CONNECTED;
    AcquireSRWLockShared(&lock);
    *state = pads[port];
    ReleaseSRWLockShared(&lock);
    return ERROR_SUCCESS;
}

static void activate_peer(void)
{
    DWORD timeout = 30000;
    int yes = 1;
    if (!lan_is_enet(peer) && (setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, (char *)&yes, sizeof yes) ||
        setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, sizeof timeout) ||
        setsockopt(peer, SOL_SOCKET, SO_SNDTIMEO, (char *)&timeout, sizeof timeout)))
        fail("socket options");
    if (party) {
        int size=sizeof party_endpoint;
        if (lan_is_enet(peer) ? !lan_endpoint(peer,&party_endpoint) : getpeername(peer,(struct sockaddr*)&party_endpoint,&size))
            memset(&party_endpoint,0,sizeof party_endpoint);
    }
    if (lan_is_enet(peer)) lan_timeout(peer,30000);
    open_motion();
    leaving=EXIT_IDLE;
    back_down=0;
    connected_mask=stalled=0;
    memset(delays,0,sizeof delays);
    memset(&netplay_match_scores,0,sizeof netplay_match_scores);
    used=flight_stamp=0;
    memset(flights,0,sizeof flights);
    memset(&flow,0,sizeof flow);
    memset(&entry,0,sizeof entry);
    tick=last_sequence=tx=rx=consecutive=quiet=age=ready=previous=confirm=0;
    last_rx=GetTickCount();
    remote_stamp=last_ping=reply_ms=ping_ms=mismatches=corrections=count=0;
    have_latest=async_match=had_round=start_match=local_paused=0;
    InterlockedExchange(&g_network_menu_input,0);
    stage=OTHER;
    memset(prediction,0,sizeof prediction);
    leave_requested=host_action=netplay_transition=show_score=0;
    memset(history,0,sizeof history);
    memset(pads,0,sizeof pads);
    netplay_name(local_name);
    xbox_network_input = read_pad;
    netplay_player = slot+1;
    netplay_active = 1;
    fprintf(stderr, "[NET] connected as player %u\n", slot+1);
}

void netplay_attach(SOCKET connected, int host)
{
    /* The menu transfers its socket and Winsock reference on the frame thread. */
    party=leader=0;
    netplay_elapsed=0;
    netplay_seats=2;
    peer = connected;
    slot = !host;
    _putenv("MOHEA_NET=session");
    atexit(shutdown_net);
    activate_peer();
}

int netplay_attach_party(SOCKET connected,const PartyRoster *members)
{
    if ((members->count<2 || members->count>PARTY_MAX) || members->seat>=members->count) return 0;
    roster=*members;
    for (unsigned i=0;i<roster.count;i++) roster.names[i][15]=0;
    slot=roster.seat;
    party=1;
    leader=0;
    netplay_seats=roster.count;
    peer=connected;
    netplay_remote_name(roster.names[!slot]);
    _putenv("MOHEA_NET=session");
    atexit(shutdown_net);
    activate_peer();
    return 1;
}

void netplay_start(void)
{
    const char *mode = getenv("MOHEA_NET");
    WSADATA wsa;
    struct sockaddr_in addr = {0};
    if (!mode || !*mode) return;
    simulation=!strcmp(mode,"simulation");
    if (simulation) mode="server:127.0.0.1";
    party=!strncmp(mode,"server:",7);
    if (party) mode+=7;
    slot = party || strcmp(mode, "host") != 0;
    if (WSAStartup(MAKEWORD(2,2), &wsa)) fail("WSAStartup");
    atexit(shutdown_net);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(simulation ? SIM_PORT : party ? PARTY_PORT : LAN_PORT);
#if defined(LAN_TEST_LOOPBACK) && defined(LAN_BENCH_JITTER)
    if (getenv("DELAYED")) addr.sin_port=htons(PARTY_PORT+8);
#endif
    peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (peer == INVALID_SOCKET) fail("socket");
    if (!slot) {
        addr.sin_addr.s_addr=htonl(LAN_BIND);
        SOCKET listener = peer;
        fd_set ready;
        struct timeval limit = {90,0};
        if (bind(listener, (struct sockaddr *)&addr, sizeof addr) || listen(listener, 1))
            fail("cannot listen on TCP 27960");
        fprintf(stderr, "[NET] waiting for player 2 on TCP %d\n", LAN_PORT);
        FD_ZERO(&ready);
        FD_SET(listener, &ready);
        if (select(0, &ready, NULL, NULL, &limit) != 1) fail("no player joined");
        peer = accept(listener, NULL, NULL);
        closesocket(listener);
        if (peer == INVALID_SOCKET) fail("accept");
    } else {
        if (InetPtonA(AF_INET, mode, &addr.sin_addr) != 1) fail("expected host or IPv4 address");
        if (party && !simulation) {
            SOCKET udp=lan_dial(&addr);
            if (udp!=INVALID_SOCKET && lan_connected(udp,2500)==1) {
                closesocket(peer);
                peer=udp;
                fprintf(stderr,"[NET] Connected via ENet UDP %d\n",PARTY_PORT+1);
            } else lan_close(udp);
        }
        if (!lan_is_enet(peer) && connect(peer, (struct sockaddr *)&addr, sizeof addr)) fail("connect");
    }
    if (party) {
        int ms=simulation ? 0 : 120000;
        if (lan_is_enet(peer)) lan_timeout(peer,ms);
        else setsockopt(peer,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
        netplay_name(local_name);
        char secret[128]={0};
        const char *password=getenv("MOHEA_PASSWORD");
        if (simulation && getenv("MOHEA_SERVER_INI")) {
            GetPrivateProfileStringA("Server","Password","",secret,sizeof secret,getenv("MOHEA_SERVER_INI"));
            password=secret;
        }
        if (!party_auth(peer,0,local_name,password,remote_name)) fail("server admission");
        SecureZeroMemory(secret,sizeof secret);
        fprintf(stderr,"[NET] Waiting for seats on %s\n",remote_name);
        if (!party_io(peer,&roster,sizeof roster,0) || (roster.count<2 || roster.count>PARTY_MAX) ||
            roster.seat>=roster.count) fail("invalid roster");
        for (unsigned i=0;i<roster.count;i++) roster.names[i][15]=0;
        slot=roster.seat;
        netplay_seats=roster.count;
        netplay_remote_name(roster.names[!slot]);
    }
    const char *windowed = getenv("MOHEA_WINDOWED");
    _putenv(simulation || (windowed && *windowed == '1') ? "RECOMP_FULLSCREEN=0" : "RECOMP_FULLSCREEN=1");
    _putenv("RECOMP_SPLIT_PADS=1");
    _putenv(netplay_seats>=3 ? "RECOMP_USB_PADS=4" : "RECOMP_USB_PADS=2");
    _putenv("RECOMP_KEYBOARD=1");
    _putenv("RECOMP_MKB=1");
    _putenv("RECOMP_SKIP_MOVIES=1");
    _putenv("RECOMP_FPS=60");
    activate_peer();
}

static int party_resume(PartyInput *out,PartyStep *all);
static int party_exchange(PartyInput *out,PartyStep *all)
{
#ifdef LAN_TEST_LOOPBACK
    if (getenv("TEST_RECONNECT") && slot==1 && tick==60) { if (lan_is_enet(peer)) lan_close(peer); else shutdown(peer,SD_BOTH); }
#endif
    if (party_io(peer,out,sizeof *out,1)) {
#ifdef LAN_TEST_LOOPBACK
        if (getenv("TEST_RECONNECT") && slot==2 && tick==110) { if (lan_is_enet(peer)) lan_close(peer); else shutdown(peer,SD_BOTH); }
#endif
        if (party_io(peer,all,sizeof *all,0)) return 1;
    }
    return party_resume(out,all);
}

static int party_resume(PartyInput *out,PartyStep *all)
{
    if (!party_endpoint.sin_port) return 0;
    if (simulation) return 0;
    notice("Connection lost. Reconnecting...");
    lan_close(peer);
    peer=INVALID_SOCKET;
    SOCKET s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if (s==INVALID_SOCKET) return 0;
    u_long nonblock=1;
    int yes=1,ms=2200,err=0,len=sizeof err;
    fd_set writeable;
    struct timeval timeout={1,0};
    FD_ZERO(&writeable);
    FD_SET(s,&writeable);
    if (ioctlsocket(s,FIONBIO,&nonblock) ||
        (connect(s,(struct sockaddr*)&party_endpoint,sizeof party_endpoint) &&
         WSAGetLastError()!=WSAEWOULDBLOCK) ||
        select(0,NULL,&writeable,NULL,&timeout)!=1 ||
        getsockopt(s,SOL_SOCKET,SO_ERROR,(char*)&err,&len) || err) goto failed;
    nonblock=0;
    if (ioctlsocket(s,FIONBIO,&nonblock)) goto failed;
    setsockopt(s,IPPROTO_TCP,TCP_NODELAY,(char*)&yes,sizeof yes);
    setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
    setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,(char*)&ms,sizeof ms);
    PartyResume req;
    memcpy(req.ticket,roster.ticket,sizeof req.ticket);
    /* A dropped stream can have multiple updates in flight. Ask which
     * step the relay needs instead of replaying stale movement. */
    req.step=flow.active ? 0 : tick;
    unsigned char ack;
    if (!party_io(s,&req,sizeof req,1) || !party_io(s,&ack,1,0)) goto failed;
    if (flow.active) {
        uint32_t next;
        if (ack!=3 || !party_io(s,&next,sizeof next,0) ||
            (int32_t)(next-flow.acked)<=0) goto failed;
        tick=next-1;
    } else if ((ack!=1 && ack!=2) || (ack==1 && !party_io(s,out,sizeof *out,1)) ||
        !party_io(s,all,sizeof *all,0)) goto failed;
    ms=30000;
    setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&ms,sizeof ms);
    setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,(char*)&ms,sizeof ms);
    peer=s;
    notice("Connection restored");
    return 1;
failed:
    closesocket(s);
    return 0;
}

/* The console server relays a single ordered frame to every seat. Keep
 * this lockstep path independent from the two-player UDP transport. */
/* One ordered heartbeat at a time. Never wait for a full round trip on
 * the render thread during entry. Keep partial TCP reads across frames. */
static int entry_poll(void)
{
    while (entry.received<sizeof entry.reply) {
        if (GetTickCount()-entry.request.control.stamp>=30000) return -1;
        if (!lan_is_enet(peer)) {
            fd_set rd;
            FD_ZERO(&rd);
            FD_SET(peer,&rd);
            struct timeval zero={0};
            int state=select(0,&rd,NULL,NULL,&zero);
            if (state<=0) return state;
        }
        int n=lan_read(peer,(char*)&entry.reply+entry.received,
                       (int)(sizeof entry.reply-entry.received),0);
        if (n<0 && WSAGetLastError()==WSAEWOULDBLOCK) return 0;
        if (n<=0) return -1;
        entry.received+=(unsigned)n;
    }
    return 1;
}

/* Preserve short taps and their order while waiting. Convert a held
 * direction to discrete repeats. Confirm and Back require a fresh press. */
static void queue_menu_press(XBOX_GAMEPAD pad)
{
    if (simulation || (stage==SETTINGS && slot) || (stage==RESULTS && slot!=leader) ||
        (stage!=SETTINGS && stage!=LOBBY && stage!=ROUND && stage!=RESULTS)) return;
    if (stage==ROUND && count) return;
    if (pad.sThumbLX>16000) pad.wButtons|=8;
    if (pad.sThumbLX<-16000) pad.wButtons|=4;
    if (pad.sThumbLY>16000) pad.wButtons|=1;
    if (pad.sThumbLY<-16000) pad.wButtons|=2;
    XBOX_GAMEPAD press={0};
    press.wButtons=pad.wButtons & ~entry.previous.wButtons;
    if ((pad.wButtons&15)!=(entry.previous.wButtons&15)) entry.repeat=0;
    else if ((pad.wButtons&15) && ++entry.repeat>=24 && !entry.queued) {
        press.wButtons|=pad.wButtons&15;
        entry.repeat=16;
    }
    int active=press.wButtons!=0;
    for (unsigned i=0;i<8;i++) {
        if (pad.bAnalogButtons[i]>32 && entry.previous.bAnalogButtons[i]<=32) {
            press.bAnalogButtons[i]=pad.bAnalogButtons[i];
            active=1;
        }
    }
    entry.previous=pad;
    if (!active || entry.queued>=32) return;
    entry.queue[entry.queued++]=press;
}

#ifdef LAN_TEST_LOOPBACK
int test_shared_results;
#endif

static void party_entry(XBOX_GAMEPAD local)
{
    int state=0;
    ++entry.frames;
    queue_menu_press(local);
    /* Only the settings owner previews navigation. Keep the ordered wire
     * queue intact for other players. Never predict confirms or exits. */
    if (!simulation && !slot && stage==SETTINGS && !entry.pulse && !entry.preview_pulse &&
        entry.previewed<entry.queued) {
        XBOX_GAMEPAD pad=entry.queue[entry.previewed];
        XBOX_GAMEPAD direction={0};
        direction.wButtons=pad.wButtons&15;
        if (direction.wButtons && !memcmp(&direction,&pad,sizeof pad)) {
            entry.preview_pad=direction;
            entry.preview_pulse=7;
            ++entry.previewed;
        }
    }
    if (!entry.pending && !entry.pulse) {
        memset(&entry.request,0,sizeof entry.request);
        /* Let the native controls initialize, but retain taps made during
         * the transition. Every peer must apply an accepted Ready together. */
        entry.sent=entry.queued && (stage!=LOBBY || age>=40);
        if (stage==SETTINGS && entry.preview_pulse && !entry.previewed) entry.sent=0;
        if (entry.sent) memcpy(entry.request.control.pad,entry.queue,sizeof local);
        if (stage==RESULTS) {
            entry.request.control.ballot=ballots[slot];
            if (authoritative())
                entry.request.world.scores=netplay_match_scores.valid ?
                    netplay_match_scores : netplay_local_scores;
        }
        entry.request.control.count=(unsigned char)count;
        entry.request.control.latency=ping_ms;
        entry.request.control.step=tick;
        entry.request.control.screen=(unsigned char)stage;
        entry.request.control.stamp=GetTickCount();
        entry.received=0;
        entry.pending=1;
        if (!party_io(peer,&entry.request,sizeof entry.request,1)) state=-1;
    }
    if (!state && entry.pending) state=entry_poll();
    if (state<0) {
        fprintf(stderr,"[NET] Entry transport failed at step %u (%u bytes, error %d)\n",
                tick,entry.received,WSAGetLastError());
        if (!party_resume(&entry.request,&entry.reply)) { detach("Entry disconnected"); return; }
        state=1;
    }
    if (state==1) {
        PartyStep *r=&entry.reply;
        if (r->leader>=roster.count || !(r->connected&(1u<<r->leader)) ||
            (!simulation && (!(r->connected&(1u<<slot)) || r->input[slot].step!=tick))) {
            detach("Invalid entry response");
            return;
        }
        measure_party(GetTickCount()-entry.request.control.stamp);
        lan_observe(&entry.pacing,lan_rtt(peer,reply_ms),0,0);
        if (tick==1 || (ping_ms>200 && tick%10==0))
            fprintf(stderr,"[NET] Entry step %u, %lu ms, %u local frames\n",
                    tick,(unsigned long)ping_ms,entry.frames);
        int same=entry.request.control.screen==stage && r->world_screen==stage;
        int loaded=r->world_count==roster.count;
        for (unsigned i=0;i<roster.count;i++) {
            if (r->input[i].step!=tick) { detach("Invalid menu step"); return; }
            same &= r->input[i].screen==stage;
            if (stage==RESULTS && r->input[i].screen==RESULTS && r->input[i].ballot<OPTIONS)
                ballots[i]=r->input[i].ballot;
            loaded &= r->input[i].count==roster.count;
        }
        connected_mask=r->connected;
        leader=r->leader;
        if (stage==RESULTS && (r->world_screen==ROUND || r->world_screen==RESULTS))
            accept_scores(&r->world.scores);
#ifdef LAN_TEST_LOOPBACK
        test_shared_results=same && stage==RESULTS;
#endif
        if (same && stage==ROUND && loaded) {
            entry.done=1;
            memset(history,0,sizeof history);
            fprintf(stderr,"[NET] All players loaded at step %u\n",tick);
        } else if (same && (stage==SETTINGS || stage==LOBBY || stage==ROUND || stage==RESULTS)) {
            if (!entry.shared)
                fprintf(stderr,"[NET] Shared menu %d at step %u\n",stage,tick);
            entry.shared=1;
            int preview=entry.sent && entry.previewed;
            if (preview) --entry.previewed;
            if (entry.sent && entry.queued) {
                --entry.queued;
                memmove(entry.queue,entry.queue+1,entry.queued*sizeof local);
            }
            memset(entry.replay,0,sizeof entry.replay);
            XBOX_GAMEPAD empty={0};
            for (unsigned i=0;i<roster.count;i++) {
                if (stage==RESULTS && i!=leader) continue;
                if (i && stage==SETTINGS) continue;
                if (preview && !i) continue;
                XBOX_GAMEPAD *dest=&entry.replay[stage==RESULTS ? 0 : i];
                memcpy(dest,r->input[i].pad,sizeof local);
                if (memcmp(dest,&empty,sizeof local)) entry.pulse=7;
            }
        }
        entry.pending=0;
    }
    if (stage==RESULTS) scoreboard();
    count=used=0;
    AcquireSRWLockExclusive(&lock);
    memset(pads,0,sizeof pads);
    if (stage==OTHER) pads[0].Gamepad=local;
    else if (stage==SEATS) { ++age; lobby_input(); }
    else if (entry.shared && !entry.done) {
        /* Deliver four USB frames followed by three neutral frames. */
        if (entry.pulse>3)
            for (int i=0;i<netplay_seats;i++) pads[i].Gamepad=entry.replay[i];
        if (entry.pulse) --entry.pulse;
        ++age;
        lobby_input();
    }
    if (stage==SETTINGS && entry.preview_pulse) {
        if (entry.preview_pulse>3) pads[0].Gamepad=entry.preview_pad;
        --entry.preview_pulse;
    }
    for (int i=0;i<netplay_seats;i++) pads[i].dwPacketNumber=entry.frames;
    ReleaseSRWLockExclusive(&lock);
}

/* Replay a persistent disagreement only. An ordinary swap should
 * finish natively before we attempt to repair its third-person model. */
uint32_t netplay_remote_weapon(unsigned i,uint32_t held)
{
    if (!netplay_active || !flow.active || !async_match || stage!=ROUND ||
        netplay_transition || i>=roster.count || (!simulation && i==slot) ||
        !(connected_mask&(1u<<i)) || (pending_death&(1u<<i)) ||
        GetTickCount()-flow.last>250) return 0;
    const PartyControl *q=&flow.rx.input[i];
    if (q->screen!=ROUND || q->count!=roster.count || !q->equipped ||
        q->movement_life!=deaths[i]+1 || q->equipped==held) {
        flow.loadout[i].since=0;
        return 0;
    }
    if (flow.loadout[i].definition!=q->equipped || flow.loadout[i].life!=q->movement_life ||
        !flow.loadout[i].since) {
        flow.loadout[i].definition=q->equipped;
        flow.loadout[i].life=q->movement_life;
        flow.loadout[i].since=flow.acked;
        return 0;
    }
    if (flow.acked-flow.loadout[i].since<6 ||
        (flow.loadout[i].attempt && flow.acked-flow.loadout[i].attempt<30)) return 0;
    flow.loadout[i].attempt=flow.acked;
    return q->equipped;
}

static PartyInput party_sample(XBOX_GAMEPAD local)
{
    PartyInput out={0};
    out.control.step=tick;
    out.control.latency=ping_ms;
    if (flow.active && stage==ROUND && !authoritative()) {
        for (unsigned j=0;j<LAN_LAUNCH_BATCH && flow.sent_launches!=flow.launched;j++)
            out.control.launches[j]=flow.launches[flow.sent_launches++%128];
        if (count==roster.count && prediction[slot].spawned && !(pending_death&(1u<<slot)) &&
            *players[slot].health>0)
            out.control.movement_life=deaths[slot]+1;
        LanDelivery event;
        /* Contacts must not wait behind a backlog of unrelated launches. */
        for (int j=0;j<2 && lan_pop_hit(&contacts.outgoing,&event);j++)
            out.control.hits[j]=event.hit;
    }
    out.world.captured_ms=enet_time_get();
    out.world.scores=netplay_local_scores;
    if (authoritative() && stage==RESULTS && netplay_match_scores.valid)
        out.world.scores=netplay_match_scores;
    if (authoritative() && used) memcpy(out.world.flights,flights,used*sizeof(Flight));
    used=0;
    out.control.stamp=GetTickCount();
    out.control.count=(unsigned char)count;
    out.control.screen=(unsigned char)stage;
    memcpy(out.control.pad,&local,sizeof local);
    if (InterlockedExchange(&vote_key,0)) { vote=!vote; notice(vote?"Rematch vote sent":"Vote cancelled"); }
    out.control.vote=(unsigned char)vote;
    out.control.ballot=stage==RESULTS ? ballots[slot] : 0;
    out.control.action=(unsigned char)InterlockedExchange(&host_action,0);
    for (unsigned i=0;i<count;i++) {
        Player p=players[i];
        PartyActor a={{p.xyz[0],p.xyz[1],p.xyz[2],*p.pitch,*p.yaw},
                      *p.health,*p.maximum,p.ammo ? *p.ammo : 0,p.weapon};
        out.world.actors[i]=a;
        if (i==slot && !simulation && flow.active && stage==ROUND && a.health>0 &&
            (authoritative() || out.control.movement_life)) {
            out.control.movement_life=deaths[i]+1;
            out.control.equipped=p.equipped;
        }
        if (i==slot) { out.control.pitch=a.pose[3]; out.control.yaw=a.pose[4]; }
    }
    return out;
}

/* The guest simulates every weapon. Remember native changes separately
 * from our own corrections so a delayed pre-reload snapshot cannot undo
 * the transfer between reserve and magazine. Echo is in our clock domain. */
static void reconcile_ammo(unsigned i, Player p, uint32_t weapon, uint32_t value,
                           int local, int reset, DWORD echo)
{
    if (!p.ammo || !p.weapon) return;
    DWORD now=GetTickCount();
    {
        uint32_t current=*p.ammo;
        if (reset || !flow.ammo[i].weapon) flow.ammo[i].changed=0;
        else if (flow.ammo[i].weapon!=p.weapon || current!=flow.ammo[i].value)
            flow.ammo[i].changed=now;
        flow.ammo[i].weapon=p.weapon;
        flow.ammo[i].value=current;
        if (flow.ammo[i].changed) {
            DWORD age=now-flow.ammo[i].changed;
            /* Remote animation can precede its matching snapshot by a few frames. */
            if (age<100) return;
            if (local && age<1800 && (!echo || (LONG)(echo-flow.ammo[i].changed)<100)) return;
            if (local && age<500 && flow.last_fire && now-flow.last_fire<500+2*(party ? reply_ms : ping_ms)) return;
        }
    }
    if (weapon!=p.weapon || (value>>16)>1000 || (value&65535)>10000) return;
    *p.ammo=value;
    flow.ammo[i].value=value;
}

static int apply_party_step(PartyStep all,uint32_t step,DWORD sent)
{
    if (all.leader>=roster.count || (!simulation && !(all.connected&(1u<<slot))) ||
        !(all.connected&(1u<<all.leader))) { detach("Session ended"); return 0; }
    if (all.leader!=leader) notice(all.leader==slot?"You are now host":"Host changed");
    else if (connected_mask && connected_mask!=all.connected)
        notice((all.connected&~connected_mask) ? "A player reconnected" : "A player disconnected");
    leader=all.leader;
    measure_party(GetTickCount()-sent);
    PartyControl *host=&all.input[leader];
    connected_mask=all.connected;
    for (int i=0;i<roster.count;i++) delays[i]=all.input[i].latency;
    if ((stage==ROUND || stage==RESULTS) &&
        (all.world_screen==ROUND || all.world_screen==RESULTS) &&
        (async_match || stage==RESULTS)) accept_scores(&all.world.scores);
    if (!authoritative() && async_match) {
        memcpy(flights,all.world.flights,sizeof flights);
        flight_stamp=GetTickCount();
    }
    int same=all.world_screen==stage,unanimous=1,valid=all.world_count==roster.count;
    for (unsigned i=0;i<roster.count;i++) if (all.connected&(1u<<i)) {
        PartyControl *q=&all.input[i];
        if (q->step!=step || q->count>roster.count || q->screen>PAUSE) { detach("Invalid server frame"); return 0; }
        if (stage==RESULTS && q->screen==RESULTS && q->ballot<OPTIONS) ballots[i]=q->ballot;
        same &= q->screen==stage;
        valid &= q->count==roster.count;
        unanimous &= q->vote==1;
    }
    if (same && valid && stage==ROUND && !netplay_transition) {
        if (++consecutive>=2) async_match=1;
    } else {
        consecutive=0;
        if (stage!=ROUND) async_match=0;
    }
    if (async_match && !netplay_transition && (unanimous || host->action==1 || host->action==2)) {
        netplay_transition=host->action==2 ? 2 : 1;
        action_age=0;
        async_match=0;
        vote=0;
    }
    netplay_view=async_match ? (int)slot+1 : 0;
    netplay_elapsed=!flow.active && async_match && all.elapsed<=6 ? all.elapsed : 0;
    if (async_match && valid && same) for (unsigned i=0;i<count;i++) {
        PartyActor a=all.world.actors[i];
        Player p=players[i];
        for (int k=0;k<5;k++) if (!isfinite(a.pose[k]) || fabsf(a.pose[k])>(k<3?1e6f:100.f)) {
            detach("Invalid host state"); return 0;
        }
        if (!isfinite(a.health) || fabsf(a.health)>10000) { detach("Invalid health"); return 0; }
        if (a.health<0) a.health=0;
        if (all.deaths[i]>deaths[i]) {
            deaths[i]=all.deaths[i];
            memset(&prediction[i],0,sizeof prediction[i]);
            char message[48];
            snprintf(message,sizeof message,"%.15s was killed",roster.names[i]);
            if (!netplay_match_scores.valid) notice(message);
            if (!authoritative() && *p.health>0) pending_death|=1u<<i;
        }
        was_alive[i]=a.health>0;
        confirmed_hp[i]=a.health;
        if (authoritative()) continue;
        /* The authority identifies the last input step it actually used.
         * Compare with our position at that step, preserving newer motion. */
        int local=slot==i;
        int alive=a.health>0 && *p.health>0 && !(pending_death&(1u<<i));
        int reset=!alive || !prediction[i].spawned;
        uint32_t ack=host->stamp;
        DWORD then=flow.active && ack && step-ack<STAMPS ? flow.sent[ack%STAMPS] : 0;
        if (!flow.active) {
            float gap=0;
            for (int k=0;k<3;k++) {
                float d=a.pose[k]-p.xyz[k];
                gap+=d*d;
            }
            reset |= gap>=1.f || consecutive<=2;
        }
        /* An owner adopts its native spawn once. Later world snapshots
         * describe the past and must never steer its living controller. */
        if (!flow.active || reset) {
            int changed=lan_live_pose(&prediction[i],p.xyz,a.pose,GetTickCount(),then,
                                       local,reset,flow.active,alive);
            if (alive && (!local || changed==2)) { *p.pitch=a.pose[3]; *p.yaw=a.pose[4]; }
        }
        if (*p.health>0 && a.health>0 && a.health<=100) *p.health=a.health;
        reconcile_ammo(i,p,a.weapon,a.ammo,flow.active && local,!flow.active || reset,then);
    }
    return same;
}

/* Keep the relay's ordered step numbers, but allow several snapshots in
 * flight. Only the frame thread accesses the sockets and guest pointers. */
static int stream_mode(int enable)
{
    u_long mode=enable;
    if (!lan_is_enet(peer) && ioctlsocket(peer,FIONBIO,&mode)) return 0;
    if (!enable || !flow.active) memset(&contacts,0,sizeof contacts);
    memset(&flow,0,sizeof flow);
    if (enable) {
        flow.active=1;
        flow.pacing=entry.pacing;
        flow.acked=tick;
        flow.frames=tick;
        flow.last=GetTickCount();
        LARGE_INTEGER hz;
        QueryPerformanceFrequency(&hz);
        flow.frequency=hz.QuadPart;
        flow.due=0;
        memset(prediction,0,sizeof prediction);
        consecutive=2;
        async_match=1;
        netplay_view=slot+1;
        fprintf(stderr,"[NET] Streaming match, 60 Hz snapshots, local controller %u\n",slot+1);
    }
    return 1;
}

static void merge_buttons(XBOX_GAMEPAD *p,const XBOX_GAMEPAD *tap)
{
    /* Button edges accumulate, axes always belong to the newest command. */
    p->wButtons|=tap->wButtons;
    for (int i=0;i<8;i++)
        if (tap->bAnalogButtons[i]>p->bAnalogButtons[i])
            p->bAnalogButtons[i]=tap->bAnalogButtons[i];
}

static int stream_flush(void)
{
    while (flow.remaining) {
        const char *end=(const char*)(&flow.tx+1);
        int n=lan_write_frame(peer,end-flow.remaining,flow.remaining);
        if (n<0 && WSAGetLastError()==WSAEWOULDBLOCK) break;
        if (n<=0) return 0;
        flow.remaining-=n;
    }
    return 1;
}

/* Keep the loaded round and private seat ticket while offering a retry.
 * No queued controller input or damage can cross the offline interval. */
static int park_client(void)
{
    if (!party || simulation || slot==leader || !flow.active || stage!=ROUND ||
        netplay_transition || !party_endpoint.sin_port) return 0;
    if (peer!=INVALID_SOCKET) {
        party_goodbye();
        lan_close(peer);
        peer=INVALID_SOCKET;
    }
    connected_mask=vote=board_open=0;
    if (netplay_board) netplay_board(NULL);
    AcquireSRWLockExclusive(&lock);
    memset(pads,0,sizeof pads);
    ReleaseSRWLockExclusive(&lock);
    count=used=0;
    current=NULL;
    InterlockedExchange(&parked,1);
    notice("Disconnected. Reconnect or return to main menu.");
    return 1;
}

static void reconnect_frame(void)
{
    count=used=0;
    current=NULL;
    if (stage!=ROUND) { detach("Round ended"); return; }
    if (InterlockedExchange(&retry_requested,0)) {
        if (party_resume(NULL,NULL) && stream_mode(1)) {
            memset(&contacts.outgoing,0,sizeof contacts.outgoing);
            memset(&contacts.incoming,0,sizeof contacts.incoming);
            InterlockedExchange(&parked,0);
            return;
        }
        if (peer!=INVALID_SOCKET) { lan_close(peer); peer=INVALID_SOCKET; }
        notice("Could not rejoin. Retry or return to main menu.");
    }
    if (netplay_pause) netplay_pause();
}

/* Use the remote owner's feet for rendering. The guest's vertical
 * controller integrates gravity a second time between network updates. */
float netplay_draw_height(unsigned seat,unsigned life,float body)
{
    if (seat>=PARTY_MAX || seat==slot || !flow.active || !life ||
        flow.height[seat].life!=life || GetTickCount()-flow.height[seat].stamp>200)
        return body;
    return flow.height[seat].z;
}

static void stream_frame(XBOX_GAMEPAD local)
{
    DWORD now=GetTickCount();
    int moving=local.sThumbLX || local.sThumbLY;
    DWORD last_reply=flow.last;
    uint32_t applied=flow.acked; /* input used by the frame just simulated */
    ++flow.frames;
    netplay_elapsed=0; /* use the local clock, never multiply by network delay */
    XBOX_GAMEPAD taps[PARTY_MAX]={0};
    unsigned received=0;
#ifdef LAN_TEST_LOOPBACK
    if (getenv("TEST_STREAM_DROP") && slot==2 && tick==32) {
        static int interrupted;
        if (!interrupted++) {
            if (lan_is_enet(peer)) lan_close(peer); else shutdown(peer,SD_BOTH);
            goto lost;
        }
    }
#endif
    if (local.bAnalogButtons[7]>30) flow.last_fire=now;
    if (!stream_flush()) goto lost;
    while (flow.acked!=tick && received<WINDOW) {
        int result=party_read_step(peer,&flow.reader,&flow.rx);
        if (result<0) goto lost;
        if (!result) break;
        ++received;
        uint32_t step=++flow.acked;
        flow.last=now;
        for (unsigned i=0;i<roster.count;i++) {
            PartyControl *q=&flow.rx.input[i];
            if (!(flow.rx.connected&(1u<<i))) continue;
            if (q->step!=step || q->count>roster.count || q->screen>PAUSE) {
                detach("Invalid snapshot sequence"); return;
            }
            XBOX_GAMEPAD p;
            memcpy(&p,q->pad,sizeof p);
            if ((simulation || i!=slot) && q->screen==ROUND) {
                if (stage==ROUND && (simulation || (!roster.simulation && slot==flow.rx.leader))) {
                    LanShooter *sender=&contacts.shooter[i];
                    for (int j=0;j<2;j++) {
                        LanImpact h=q->hits[j];
                        if (!h.serial) continue;
                        const char *error=lan_hit_error(sender,h,i,roster.count,
                                                        flow.rx.connected,flow.rx.deaths);
                        if (!error && !lan_enqueue_hit(&contacts.incoming,i,h)) error="queue-full";
                        if (!error) ++contacts.accepted;
                        else if (++contacts.rejected<=20 || contacts.rejected%100==0) {
                            fprintf(stderr,"[NET] Hit rejected seat=%u serial=%u weapon=%08x victim=%u life=%u step=%u accepted=%u rejected=%u reason=%s\n",
                                i+1,h.serial,h.weapon,h.victim+1,h.life,step,contacts.accepted,contacts.rejected,error);
                        }
                    }
                }
                flow.fire[i].sight=(LanSight){0};
                if (count==roster.count && q->count==roster.count) {
                    observe_sights(i,&p,q->pitch,q->yaw);
                    if (flow.fire[i].sight.stamp) flow.fire[i].sight.view=q->view;
                }
                lan_trigger_push(&flow.fire[i],p.bAnalogButtons[7]);
                if ((q->timing&LAN_TAP) &&
                    p.bAnalogButtons[7]>30) lan_trigger_push(&flow.fire[i],0);
            }
            merge_buttons(&taps[i],&p);
        }
        if (flow.rx.leader>=roster.count) { detach("Invalid leader"); return; }
        if (flow.track_leader!=flow.rx.leader) {
            memset(flow.tracks,0,sizeof flow.tracks);
            memset(flow.look,0,sizeof flow.look);
            flow.track_leader=flow.rx.leader;
        }
        for (unsigned i=0;i<roster.count;i++) {
            PartyActor *actor=&flow.rx.world.actors[i];
            if ((!simulation && i==slot) || flow.rx.world_screen!=ROUND || flow.rx.world_count!=roster.count ||
                !(flow.rx.connected&(1u<<i)) || !(actor->health>0)) {
                flow.tracks[i].count=0;
                flow.look[i].active=0;
                continue;
            }
            lan_track_push(&flow.tracks[i],enet_time_get(),flow.rx.world.captured_ms,flow.rx.deaths[i],actor->pose);
        }
        unsigned action=flow.rx.input[flow.rx.leader].action;
        if (action==1 || action==2) flow.action=action;
    }
    if (received) {
        if (received>flow.burst_max) flow.burst_max=received;
        DWORD elapsed=now-flow.sent[flow.acked%STAMPS];
        if (now-last_reply>flow.gap_max) flow.gap_max=now-last_reply;
#if defined(LAN_TEST_LOOPBACK) && defined(LAN_BENCH_JITTER)
        fprintf(stderr,"BENCH %lu %lu %lu %lu %u\n",(unsigned long)now,(unsigned long)elapsed,
                (unsigned long)lan_rtt(peer,elapsed),(unsigned long)ping_ms,received);
#endif
        lan_observe(&flow.pacing,lan_rtt(peer,elapsed),now-last_reply,received);
        flow.rx.input[flow.rx.leader].action=(unsigned char)flow.action;
        flow.action=0;
        apply_party_step(flow.rx,flow.acked,flow.sent[flow.acked%STAMPS]);
        if (!netplay_active) return;
        memset(flow.remote,0,sizeof flow.remote);
        flow.owned=flow.rx.owned;
        for (unsigned i=0;i<roster.count;i++) {
            PartyControl *q=&flow.rx.input[i];
            if (!(connected_mask&(1u<<i)) || q->screen!=ROUND) continue;
            memcpy(&flow.remote[i],q->pad,sizeof local);
            flow.remote[i].wButtons&=~16;
        }
    }
    if (now-flow.last>10000) goto lost;
    if (stage==ROUND && async_match && count==roster.count) {
        uint32_t clock_ms=enet_time_get();
        for (unsigned i=0;i<count;i++) {
            float target[5];
            Player p=players[i];
            if (!simulation && i==slot) continue;
            /* Read the owner's absolute look on every machine. The world
             * pose may already contain the host's filtered copy. */
            PartyControl *q=&flow.rx.input[i];
            LanLook *look=&flow.look[i];
            look->jitter=flow.tracks[i].jitter;
            if (prediction[i].teleported) look->active=0;
            if (q->screen==ROUND && q->count==roster.count && (connected_mask&(1u<<i)) &&
                now-flow.last<250 && *p.health>0 && !(pending_death&(1u<<i)) &&
                flow.rx.world.actors[i].health>0)
                lan_look(look,clock_ms,flow.rx.deaths[i],q->pitch,q->yaw,p.pitch,p.yaw);
            else look->active=0;
            if ((authoritative() && !(flow.owned&(1u<<i))) ||
                (!authoritative() && !prediction[i].spawned) || prediction[i].teleported ||
                !(*p.health>0) || (pending_death&(1u<<i)) ||
                !lan_track_render(&flow.tracks[i],clock_ms,clock_ms-flow.tracks[i].arrival,target)) continue;
            flow.height[i].z=target[2];
            flow.height[i].life=flow.rx.deaths[i]+1;
            flow.height[i].stamp=now;
            /* The timeline already interpolates. Keep native animation
             * input but discard duplicate movement from the remote pad. */
            float gap=0;
            for (int k=0;k<3;k++) {
                float d=target[k]-p.xyz[k];
                gap+=d*d;
                p.xyz[k]=target[k];
            }
            if (gap>.36f) {
                prediction[i].teleported=1;
                ++flow.warps;
            }
            if (sqrtf(gap)>flow.max_correction) flow.max_correction=sqrtf(gap);
            if (!authoritative() && !look->active) {
                *p.pitch=target[3];
                *p.yaw=target[4];
            }
        }
    }
    /* A death can be confirmed before the local actor enters its death
     * animation. Drop held levels AND any queued burst edges at that point,
     * so the guest receives a release even if the trigger stays down. */
    unsigned quiet=pending_death;
    if (stage==ROUND && count==roster.count) {
        for (unsigned i=0;i<count;i++) {
            if (players[i].health && *players[i].health<=0) quiet|=1u<<i;
        }
        if (!simulation && (quiet&(1u<<slot))) {
            local.bAnalogButtons[7]=flow.buttons.bAnalogButtons[7]=0;
            memset(&flow.send_fire,0,sizeof flow.send_fire);
        }
    }
    if (stage==ROUND) {
        /* Observe one more local sample before classifying a new press.
         * Otherwise a single tap sent right on the deadline can turn
         * into an automatic burst while its release waits in transit.
         * Local firing and already-held triggers never wait for this. */
        int first_press=flow.send_fire.last<=30 && local.bAnalogButtons[7]>30 &&
                        !flow.send_fire.count;
        if (!simulation) flow.send_fire.sight=flow.fire[slot].sight;
        lan_trigger_push(&flow.send_fire,local.bAnalogButtons[7]);
        if (!simulation) lan_trigger_push(&flow.fire[slot],local.bAnalogButtons[7]);
        merge_buttons(&flow.buttons,&local);
        if (moving && !flow.sent_moving) {
            flow.buttons.sThumbLX=local.sThumbLX;
            flow.buttons.sThumbLY=local.sThumbLY;
        }
        /* A fresh trigger waits for tap classification, but movement and
         * the other seats must still receive this frame on schedule. */
        LARGE_INTEGER counter;
        QueryPerformanceCounter(&counter);
        if (!flow.remaining && tick-flow.acked<lan_window(&flow.pacing) &&
            lan_send_due(&flow.due,counter.QuadPart,flow.frequency)) {
            XBOX_GAMEPAD sendpad=local;
            merge_buttons(&sendpad,&flow.buttons);
            if (!moving && !flow.sent_moving) {
                sendpad.sThumbLX=flow.buttons.sThumbLX;
                sendpad.sThumbLY=flow.buttons.sThumbLY;
            }
            flow.sent_moving=sendpad.sThumbLX || sendpad.sThumbLY;
            sendpad.bAnalogButtons[7]=first_press ? 0 : lan_trigger_read(&flow.send_fire,now,0);
            memset(&flow.buttons,0,sizeof flow.buttons);
            ++tick;
            /* Send the aim at the press, before recoil or a later mouse
             * sample. Never replace the replicated world pose. */
            float pitch,yaw;
            int aimed=sendpad.bAnalogButtons[7]>30 &&
                      lan_take_press(&flow.send_fire,now,&pitch,&yaw);
            if (aimed) sendpad.bAnalogButtons[6]=255;
            flow.tx=party_sample(sendpad);
            if (authoritative()) {
                flow.latest.step=tick;
                flow.poses.frames[tick%LAN_HISTORY]=(LanPast){shot_view(tick),now};
            } else if (sendpad.bAnalogButtons[6]>30) {
                flow.tx.control.view=aimed ? flow.send_fire.press.view : flow.send_fire.sight.view;
            }
            if (aimed) {
                flow.tx.control.pitch=pitch;
                flow.tx.control.yaw=yaw;
            }
            if (sendpad.bAnalogButtons[7]>30 && flow.send_fire.count && flow.send_fire.edges[0]<=30) {
                flow.tx.control.timing|=LAN_TAP;
                lan_trigger_read(&flow.send_fire,now,0);
            }
            flow.tx.control.timing|=PARTY_STREAM;
            flow.tx.control.stamp=applied;
            flow.sent[tick%STAMPS]=now;
            flow.remaining=sizeof flow.tx;
            if (!stream_flush()) goto lost;
        }
    }
    if (flow.frames%300==0) {
        DWORD gap=now-flow.last;
        if (flow.gap_max>gap) gap=flow.gap_max;
        fprintf(stderr,"[NET] Local frame %u step %u pending %u reply %lu ms, ping %lu ms, max gap %lu ms\n",
                flow.frames,tick,tick-flow.acked,(unsigned long)reply_ms,(unsigned long)ping_ms,(unsigned long)gap);
        fprintf(stderr,"[NET] Movement max burst %u packets, owner mask %x, remote gap %.3f m, remote resets %u\n",
                flow.burst_max,flow.owned,flow.max_correction,flow.warps);
        flow.burst_max=flow.warps=0;
        flow.max_correction=0;
        flow.gap_max=0;
    }
    /* Projectile callbacks can run midway through the actor walk. Use
     * one complete frame for both endpoints, never a partial table. */
    if (authoritative()) flow.latest=shot_view(flow.latest.step);
    used=count=0;
    scoreboard();
    AcquireSRWLockExclusive(&lock);
    memset(pads,0,sizeof pads);
    for (unsigned i=0;i<roster.count;i++) {
        if (stage==ROUND && !netplay_transition) {
            if (!simulation && i==slot) pads[i].Gamepad=local;
            else if ((connected_mask&(1u<<i)) && now-flow.last<250) {
                pads[i].Gamepad=flow.remote[i];
                XBOX_GAMEPAD *pad=&pads[i].Gamepad;
                /* Absolute aim includes the right stick on the host too. */
                if (flow.look[i].active || (!authoritative() && flow.tracks[i].count))
                    pad->sThumbRX=pad->sThumbRY=0;
                if (now-flow.last>80) {
                    pad->sThumbLX=pad->sThumbLY=0;
                }
                merge_buttons(&pads[i].Gamepad,&taps[i]);
            } else {
                memset(&flow.fire[i],0,sizeof flow.fire[i]);
            }
            if ((quiet&(1u<<i)) || ((simulation || i!=slot) && now-flow.last>=250)) {
                memset(&flow.fire[i],0,sizeof flow.fire[i]);
                flow.remote[i].bAnalogButtons[7]=pads[i].Gamepad.bAnalogButtons[7]=0;
            } else {
                pads[i].Gamepad.bAnalogButtons[7]=(!simulation && i==slot)
                    ? lan_trigger_read(&flow.fire[i],now,20) : lan_remote_fire(&flow.fire[i],now);
            }
            pads[i].Gamepad.wButtons&=~16;
        }
        pads[i].dwPacketNumber=flow.frames;
    }
    if (netplay_transition) {
        if (++action_age>180) netplay_transition=0;
        else if (stage==ROUND && action_age%45>=12 && action_age%45<20)
            pads[0].Gamepad.wButtons=16;
    }
    ReleaseSRWLockExclusive(&lock);
    return;
lost:
    fprintf(stderr,"[NET] Stream interrupted after step %u (Winsock %d)\n",flow.acked,WSAGetLastError());
    if (!simulation && party_resume(NULL,NULL) && stream_mode(1)) {
        count=used=0;
        return;
    }
    if (!park_client()) detach("Gameplay connection lost");
}

static void party_frame(XBOX_GAMEPAD local)
{
    PartyInput out=party_sample(local);
    PartyStep all;
    if (!party_exchange(&out,&all)) { detach("Session ended"); return; }
    int same=apply_party_step(all,tick,out.control.stamp);
#ifdef LAN_TEST_LOOPBACK
    test_shared_results=same && stage==RESULTS;
#endif
    if (!netplay_active) return;
    scoreboard();
    count=0;
    AcquireSRWLockExclusive(&lock);
    memset(pads,0,sizeof pads);
    if (stage==OTHER) {
        /* Each PC loads its own profile, even if another PC got there first. */
        pads[0].Gamepad=local;
    } else if (same && !netplay_transition) {
        for (int i=0;i<netplay_seats;i++) {
            if (!(all.connected&(1u<<i)) || (i && (stage==SETTINGS || stage==RESULTS || stage==OTHER))) continue;
            memcpy(&pads[i].Gamepad,all.input[i].pad,18);
            if (async_match) pads[i].Gamepad.wButtons &= ~16;
        }
        ++age;
        lobby_input();
    } else age=0;
    if (netplay_transition) {
        if (++action_age>180) netplay_transition=0;
        else if (stage==ROUND && action_age%45>=12 && action_age%45<20)
            pads[0].Gamepad.wButtons=16;
    }
    for (int i=0;i<netplay_seats;i++) pads[i].dwPacketNumber=tick;
    ReleaseSRWLockExclusive(&lock);
}

void netplay_frame(void)
{
    pending_death=0;
    netplay_apply_scores=0;
    XBOX_INPUT_STATE local = {0};
    char out[PACKET] = {'M','E','A',LAN_VERSION}, in[PACKET]={0};
    if (InterlockedExchange(&leave_requested,0)) {
        if (parked || !park_client()) detach("Left session");
        return;
    }
    if (parked) { reconnect_frame(); return; }
    if (party && !entry.done && !entry.pending &&
        ((stage==ROUND && !entry.frames) || (stage==RESULTS && getenv("MOHEA_LOCKSTEP")) || stage==PAUSE))
        entry.done=1;
    if (flow.active && stage!=ROUND && flow.acked==tick) {
        if (!stream_mode(0)) { detach("Socket mode failed"); return; }
    }
    if (!flow.active && party && entry.done && stage==ROUND && !getenv("MOHEA_LOCKSTEP")) {
        if (!stream_mode(1)) { detach("Socket mode failed"); return; }
    }
    if (!flow.active && (!party || entry.done || (!entry.pending && !entry.pulse))) ++tick;
    uint32_t seq = htonl(tick);
    _Static_assert(sizeof(XBOX_GAMEPAD) == 18, "Xbox gamepad wire layout");
    if (xbox_InputPollLocal(0, &local) != ERROR_SUCCESS)
        memset(&local, 0, sizeof local);
    if (async_match) {
        int start=(local.Gamepad.wButtons&16)!=0;
        if (start && !local_paused && netplay_pause) netplay_pause();
        local_paused=start;
        local.Gamepad.wButtons &= ~16;
    }
    int score=(local.Gamepad.wButtons & XBOX_GAMEPAD_BACK)!=0;
    if (!simulation && (netplay_view || stage==RESULTS)) {
        if (score && !score_down) InterlockedExchange(&show_score,1);
        local.Gamepad.wButtons &= ~XBOX_GAMEPAD_BACK;
    }
    score_down=score;
    int back=local.Gamepad.bAnalogButtons[1]>32;
    int leave=back && !back_down && (stage==SETTINGS || stage==SEATS ||
        (stage==LOBBY && !start_match && !(ready & (1u<<slot))));
    back_down=back;
    if (leave) { detach("Left session"); return; }
    /* Sample the local camera at the same point as the outgoing aim.
     * At projectile creation the weapon may already have kicked. */
    if (async_match && !simulation && count==netplay_seats && slot<count)
        observe_sights(slot,&local.Gamepad,*players[slot].pitch,*players[slot].yaw);
    lobby_preference(&local.Gamepad);
    /* USB reports are consumed on a separate clock. Keep short digital
     * taps visible for three simulation ticks, leaving stick motion alone. */
    XBOX_GAMEPAD raw = local.Gamepad;
    for (int i = 0; i < 2; ++i) {
        local.Gamepad.wButtons |= history[i].wButtons;
        for (int j = 0; j < 6; ++j)
            if (history[i].bAnalogButtons[j] > local.Gamepad.bAnalogButtons[j])
                local.Gamepad.bAnalogButtons[j] = history[i].bAnalogButtons[j];
    }
    history[(flow.active ? flow.frames : party && !entry.done ? entry.frames : tick) % 2] = raw;
    result_choice();
    if (simulation) {
        /* The local worker has its own initialized game profile. Once at
         * the multiplayer screen only server-delivered pads are used. */
        memset(&local,0,sizeof local);
        unsigned clock=entry.done ? tick : entry.frames+1;
        if (stage==OTHER && clock>=900) {
            unsigned phase=clock%600;
            if (phase>=300 && phase<320) local.Gamepad.wButtons=16;
            if (phase>=450 && phase<470) local.Gamepad.wButtons=2;
            if (phase<20) local.Gamepad.bAnalogButtons[0]=255;
        }
    }
    if (flow.active) {
        /* Retain taps while the last in-flight gameplay packets drain. */
        if (stage==RESULTS && !entry.done) queue_menu_press(raw);
        stream_frame(local.Gamepad);
        return;
    }
    if (party && !entry.done) {
        /* The entry FIFO creates its own USB pulses. Gameplay's three-frame
         * hold would merge two taps separated by a short release. */
        party_entry(stage==OTHER || simulation ? local.Gamepad : raw);
        return;
    }
    if (party) { party_frame(local.Gamepad); return; }
    if (async_match && stage==ROUND) {
        DWORD now=GetTickCount();
        if (slot && count==2)
            lan_moving(&prediction[slot],raw.sThumbLX || raw.sThumbLY,now);
        if (slot && count==2)
            for (unsigned i=0;i<2;i++)
                if (*players[i].health>0 && !(pending_death&(1u<<i)))
                    lan_smooth(&prediction[i],players[i].xyz,now);
        if (raw.bAnalogButtons[7]>30) flow.last_fire=now;
        lan_trigger_push(&flow.fire[slot],raw.bAnalogButtons[7]);
        local.Gamepad.bAnalogButtons[7]=lan_trigger_read(&flow.fire[slot],now,20);
        int pressed=local.Gamepad.bAnalogButtons[7]>30;
        if (pressed && !flow.direct_down) ++flow.direct_serial;
        flow.direct_down=(unsigned char)pressed;
        out[131]=(char)flow.direct_serial;
    }
    if (stage==RESULTS) out[131]=(char)ballots[slot];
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
    out[99]=(char)stage;
    if (async_match) {
        if (!slot && stage==ROUND) {
            accept_scores(&netplay_local_scores);
            memcpy(out+SCORE_OFFSET,&netplay_local_scores,sizeof(LanScores));
        }
        if (!slot && count==2) for (unsigned i=0;i<count;i++) {
            if (*players[i].health<=0 && was_alive[i]) {
                deaths[i]++;
                char msg[48];
                snprintf(msg,sizeof msg,"%.15s was killed",i==slot ? local_name : remote_name);
                if (!netplay_match_scores.valid) notice(msg);
            }
            was_alive[i]=*players[i].health>0;
        }
        out[109]=(char)deaths[0];
        out[110]=(char)deaths[1];
        quiet=count ? 0 : quiet+1;
        if (InterlockedExchange(&vote_key,0)) {
            vote=!vote;
            notice(vote ? "Rematch vote sent" : "Rematch vote withdrawn");
        }
        out[111]=(char)InterlockedExchange(&host_action,0);
        if (!slot && vote && peer_vote && !out[111]) out[111]=1;
        out[108]=(stage!=ROUND || quiet>120 || out[111]);
    }
    if (async_match && !slot) memcpy(out+HEADER,flights,used*sizeof(Flight));
    used=0;
    int received=exchange(out,in);
    if (!received) { detach("Connection closed or invalid packet"); return; }
    if (stage==RESULTS && remote_stage==RESULTS && received==1 && (unsigned char)in[131]<OPTIONS)
        ballots[1-slot]=(unsigned char)in[131];
    if (async_match && received==1 && peer_vote!=(in[129]==1)) {
        peer_vote=in[129]==1;
        notice(peer_vote ? "Rematch requested   /   F7 to agree" : "Rematch request withdrawn");
    }
    if (async_match && slot && received==1) {
        LanScores scores;
        memcpy(&scores,in+SCORE_OFFSET,sizeof scores);
        accept_scores(&scores);
        memcpy(flights,in+HEADER,sizeof flights);
        flight_stamp=GetTickCount();
        for (int i=0;i<2;i++) {
            unsigned total=(unsigned char)in[109+i];
            if (total!=(unsigned char)deaths[i]) {
                char msg[48];
                snprintf(msg,sizeof msg,"%.15s was killed",i==slot ? local_name : remote_name);
                if (!netplay_match_scores.valid) notice(msg);
                deaths[i]+= (unsigned char)(total-deaths[i]);
            }
        }
    }
    scoreboard();
    if (received==1 && in[26]!=out[26] && stage==remote_stage) {
        if (++mismatches>120) { detach("Player counts diverged"); return; }
    } else if (received==1 && in[26]==out[26]) {
        mismatches=0;
        if (slot && count==2) {
            for (unsigned i=0; i<2; ++i) {
                float pose[5];
                Player p = players[i];
                memcpy(pose, in+27+20*i, sizeof pose);
                for (int j=0; j<5; ++j)
                    if (!isfinite(pose[j]) || fabsf(pose[j]) > (j<3 ? 1e6f : 100.f))
                        { detach("Invalid host transform"); return; }
                Stats stats;
                memcpy(&stats, in+67+16*i, sizeof stats);
                if (async_match && confirmed_hp[i]>0 && stats.health==0 && *p.health>0)
                    pending_death |= 1u<<i;
                confirmed_hp[i]=stats.health;
                DWORD ammo_echo;
                memcpy(&ammo_echo,in+104,sizeof ammo_echo);
                reconcile_ammo(i,p,stats.weapon,stats.ammo,async_match && i==slot,
                               !async_match || stats.health<=0 || *p.health<=0 || !prediction[i].spawned,ammo_echo);
                /* Never resurrect a corpse or bypass the guest death event. */
                /* The USA Death Match build reports 0 for the optional cap
                 * even when both soldiers spawn with 100 health. */
                float limit = *p.maximum == 0 ? 100.f : *p.maximum;
                if (stats.maximum == *p.maximum && limit > 1 && limit < 100000 &&
                    *p.health > 0 && *p.health <= limit && stats.health > 0 && stats.health <= limit)
                    *p.health = stats.health;
                {
                    DWORD echo;
                    memcpy(&echo,in+104,sizeof echo);
                    int changed=lan_live_pose(&prediction[i],p.xyz,pose,GetTickCount(),echo,
                                              i==slot,!async_match,async_match,
                                              stats.health>0 && *p.health>0 && !(pending_death&(1u<<i)));
                    if (prediction[i].spawned && (i!=slot || changed==2)) {
                        *p.pitch=pose[3];
                        *p.yaw=pose[4];
                    }
                    corrections+=changed!=0;
                }
            }
        }
    }
    if (tick % 600 == 0 || (count && tick % 120 == 0))
        fprintf(stderr, "[NET] tick %u players %u corrections %u\n", tick, count, corrections);
    /* A lone pair of look updates during loading is followed by the
     * shared round description. Wait for consecutive gameplay updates. */

    if (!netplay_transition && count == 2 && (async_match || (stage==ROUND && remote_stage==ROUND && in[26]==2))) {
        if (consecutive < 2) ++consecutive;
    } else consecutive = 0;
    /* A player may stop issuing look updates while respawning. Keep the
     * camera private until the match actually leaves asynchronous play. */
    netplay_view = (async_match || consecutive == 2) ? (int)slot + 1 : 0;
    if (!async_match && consecutive==2 && stage==ROUND && remote_stage==ROUND && in[26]==2) {
        u_long mode=1;
        if (ioctlsocket(peer,FIONBIO,&mode)) { detach("Socket mode failed"); return; }
        memset(flights,0,sizeof flights);
        async_match=1;
        memset(flow.fire,0,sizeof flow.fire);
        flow.last_fire=0;
        memset(flow.ammo,0,sizeof flow.ammo);
        memcpy(latest,in,PACKET);
        have_latest=1;
        fprintf(stderr,"[NET] asynchronous match at %u\n",tick);
    }
    count = 0;
    AcquireSRWLockExclusive(&lock);
    pads[slot].Gamepad = local.Gamepad;
    memcpy(&pads[1-slot].Gamepad, in+8, 18);
    if (async_match && stage==ROUND && remote_stage==ROUND) {
        LanTrigger *remote=&flow.fire[1-slot];
        DWORD silent=GetTickCount()-last_rx;
        if (silent>100) pads[1-slot].Gamepad.sThumbLX=pads[1-slot].Gamepad.sThumbLY=0;
        if (silent>250) memset(remote,0,sizeof *remote);
        pads[1-slot].Gamepad.bAnalogButtons[7]=lan_trigger_read(remote,GetTickCount(),20);
    }
    if (async_match) {
        pads[0].Gamepad.wButtons &= ~16;
        pads[1].Gamepad.wButtons &= ~16;
    }
    /* A faster instance can reach the score screen while the other is
     * still simulating. Never consume a menu selection on just one side. */
    if ((stage==RESULTS)!=(remote_stage==RESULTS))
        memset(pads,0,sizeof pads);
    else if (stage==RESULTS || (slot ? in[99]==SETTINGS : stage==SETTINGS))
        memset(&pads[1].Gamepad, 0, sizeof pads[1].Gamepad);
    if (!async_match && stage==remote_stage) { ++age; lobby_input(); }
    else if (!async_match) age=0;
    if (netplay_transition) {
        memset(pads,0,sizeof pads);
        if (++action_age>180) netplay_transition=0;
        else if (stage==ROUND && action_age%45>=12 && action_age%45<20)
            pads[0].Gamepad.wButtons=16;
    }
    pads[0].dwPacketNumber = pads[1].dwPacketNumber = tick;
    ReleaseSRWLockExclusive(&lock);
}
