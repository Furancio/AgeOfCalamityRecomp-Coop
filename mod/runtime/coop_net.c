// Online co-op: lockstep exchange of the two players' pad states over UDP. See coop_net.h. Windows only; other hosts
// get the stubs.
//
// Two streams, one per player: stream 0 = player 1's pad (produced by the host), stream 1 = player 2's (the guest).
// Every poll of a player's npad by the game is one step of that stream. Step k of the producer records its pad as
// sample k; every peer, the producer too, applies sample k-DELAY at its step k, so both games feed the same inputs at
// the same steps. A step waits (up to WAIT_MS) for the sample it needs. Each packet repeats the last REDUNDANCY samples,
// so a lost packet costs nothing. Counting starts when the first packet arrives: connect while both games stand on the
// same quiet screen (the title screen).
#include <math.h>
#include "coop_net.h"
#include "beast_input.h"
#include "cpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "fs.h"
#include "host.h"
// save transfer is not ported (removed from the menu): never read or overwrite a save
#define fs_host_coop_save_read(b, n) ((void)(b), (void)(n), 0)
#define fs_host_coop_save_write(b, n) ((void)(b), (void)(n), 0)

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include "ally_smoothing.h"

#define MAGIC 0x41434f51u   // "ACOQ"
#define RING 1024
#define REDUNDANCY 16
#define WAIT_MS 1500

typedef struct {
    uint64_t buttons;
    int32_t lx, ly, rx, ry;
} Samp;
typedef struct {
    uint32_t magic, base;
    uint8_t stream, count;
    uint16_t pad;
} Hdr;

/* Divine-beast test stream: each peer sends its raw controls tagged with mission and role. */
typedef struct { uint32_t mission, unit, role, reserved; BeastInput input; } BeastPacket;
static BeastPacket g_beast_remote;
static uint32_t g_beast_out_seq, g_beast_in_seq;
static uint64_t g_beast_recv_ms, g_beast_send_ms;
static int beast_mission(uint32_t *mission_out, uint32_t *unit_out);
static int g_role = COOP_OFF;
static SOCKET g_sock = INVALID_SOCKET;
static struct sockaddr_in g_peer;
static int g_peer_known, g_live, g_lost, g_synced;
static int g_pending;   // control message being sent until acknowledged: 1 sync on, 2 sync off
static uint64_t g_ctrl_ms, g_hello_ms, g_ctrl_since;
enum { CTL_HELLO = 0, CTL_ON = 1, CTL_OFF = 2, CTL_ACK_ON = 3, CTL_ACK_OFF = 4, CTL_HELLO_ACK = 5 };
static uint64_t g_remote_ms, g_recvd, g_stalls, g_delay = 4;
static CRITICAL_SECTION g_cs;
static int g_cs_ready;

// Save hand-over (host -> guest): stream 3 = chunk (base = index, pad = length, then u32 total + data), stream 4 = cumulative
// acknowledgement (base = next chunk expected).
#define CHUNK 1000
#define WIN 24
static uint8_t *g_sv_buf;      // host: the file being sent; guest: the file being received
static size_t g_sv_n;
static uint32_t g_sv_next;     // host: first chunk not acknowledged; guest: next chunk expected
static int g_sv_state;         // 0 idle, 1 sending / receiving, 2 done
static uint64_t g_sv_ms;

// Mission hand-over: host retransmits a sequence-numbered request until the guest has applied it.
// A request waits until the guest is idle on the map. All fields are protected by g_cs.
static uint32_t g_mission_seq, g_mission_out_seq, g_mission_out_id;
// One-character missions (stream 11: the character each player has chosen on the map).
static uint32_t g_friend_unit;
// Armour (head, body, legs) and weapon of the character the friend chose, and what the loan below changed in this save.
#define WEAPON_ROW 0x90
#define WEAPON_SLOTS 71   // weapon rows per character
static uint8_t g_friend_gear[3], g_friend_weapon[WEAPON_ROW];
static uint32_t g_friend_gear_unit;
// The same for the hero the friend plays at the moment (stream 23), which may not be the one chosen on the map.
static uint8_t g_friend_cur_gear[3], g_friend_cur_weapon[WEAPON_ROW];
static uint32_t g_friend_cur_unit;
static struct {
    uint32_t unit;
    uint8_t was[3], lent[3];
    uint64_t at, since, setup;
    int slot;                      // the empty weapon row used, -1: none
    uint16_t index;                // the weapon this save had equipped
    uint8_t row[WEAPON_ROW];       // what was written there
} g_gear;
static volatile int g_borrow;           // this mission got the friend's character as a second hero
static uint32_t g_mission_in_seq, g_mission_in_id, g_mission_done_seq;
static uint64_t g_mission_sent_ms;
static uint32_t g_map_previous;


static int g_solo_on, g_solo_have_remote;
static float g_solo_remote[3];
static uint32_t g_solo_remote_char, g_solo_stand_char;
static float g_solo_remote_yaw;
static uint32_t g_solo_seq, g_solo_in_seq;
static uint64_t g_solo_remote_ms, g_solo_frame_ms, g_solo_stand_obj, g_solo_stand_vt;
static uint32_t g_solo_stand_off;
// Animation: bank and number of the friend's current motion; the motion component of both characters here.
static uint32_t g_solo_remote_bank, g_solo_remote_motion, g_solo_remote_flag, g_solo_my_flag = 1;
static volatile uint64_t g_solo_my_comp, g_solo_stand_comp;
// Officers and bosses: the lowest health either game has seen, by mission group (the same in both games).
#define HP_GROUPS 1200
#define HP_PER_PACKET 64
typedef struct { uint16_t group, unit; float hp, max; } HpEntry;
static HpEntry g_hp[HP_GROUPS];          // max == 0: nothing known
static uint8_t g_hp_alive[HP_GROUPS];
static uint32_t g_hp_mission;
// Officer data is only shared between games whose missions started at about the same time: the one still in the
// previous run would otherwise carry its damage into the new one.
static uint64_t g_run_start;            // 0: no mission
static int g_same_run;
static float g_hp_seen[HP_GROUPS];      // last health seen here
// A group is used again when its officer dies and another one comes (same kind, same health bar): the old one's death
// must not carry over. g_hp_leader: the leader's id + 1 last seen; g_hp_renewed: the friend's word "dead" is ignored for
// that group until they send a living value again (their game may not have seen the new officer yet).
static uint32_t g_hp_leader[HP_GROUPS];
static uint8_t g_hp_renewed[HP_GROUPS];
// An officer the friend has killed but still standing here: its entity, until one of our hits is replayed on it.
static volatile LONG64 g_doomed;
static __thread uint64_t g_replay_victim;   // set while a hit is being replayed on it
// Weak point gauge: group + 0x60 is the damage put into it (0 = untouched), the game breaks it at the unit's
// maximum and sets it back to 0. Only fresh damage is sent, so a broken gauge is never filled again by old data.
#define WP_PER_PACKET 32
typedef struct { uint16_t group, unit, seq, pad; float value; } WpEntry;
static struct {
    float seen;                    // last value here
    uint64_t out_ms, hold;         // last damage done here; ignore the friend until
    WpEntry out, in;
    uint16_t applied;
} g_wp[HP_GROUPS];

// Position and animation of officers (stream 9). The player closest to one decides for it, the other game follows.
// Soldiers close to either player are followed the same way. "group" is the key: mission group * 32 + rank in it.
#define OFFICERS 64
#define FOLLOWED_SOLDIERS 48
#define OFF_PER_PACKET 20   // the receive buffer holds 1032 bytes
typedef struct {
    uint16_t group, unit;
    float pos[3], yaw, dist, since;   // dist: sender's player to the officer; since: frames into the motion
    uint32_t bank, motion, flag, hot;   // hot: the sender's player has just hit it
} OffEntry;
typedef struct {
    uint64_t obj, motion_comp, seen_ms, remote_ms, want_ms;
    uint32_t pos_off, my_flag;
    uint16_t group;
    int follow, restart;
    OffEntry remote;
} Officer;
static Officer g_off[OFFICERS];

// Soldiers (stream 12): shared health by mission group and rank in the group (the same in both games; ids are not).
// "life" counts the soldiers that have taken the same place, so a death is not carried over to the next one.
#define SD_SLOTS 32
#define SD_PER_PACKET 80   // the receive buffer holds 1032 bytes
#define SD_KNOWN 4096
#define SD_DOOMED 8
typedef struct { uint16_t group, slot, unit, life, hp, max; } SdEntry;
static struct Soldier {
    SdEntry e;                       // max == 0: nothing known
    uint64_t changed_ms, asked_ms, mine_ms;   // mine_ms: last hit of the player here
    uint8_t alive, dead, imposed, tries;
} g_sd[HP_GROUPS][SD_SLOTS];
static uint32_t g_sd_list[SD_KNOWN];   // group * SD_SLOTS + slot of the known ones
static uint32_t g_sd_count;
static volatile LONG64 g_sd_doomed[SD_DOOMED];
static volatile uint64_t g_my_obj;   // the character played here

// K.O. (stream 16). The game only counts a K.O. whose killer is the character played here (mission objectives follow
// that count), so each game tells the other which soldiers it has counted and the other registers them too, with the
// game's own function. See ko_frame and coop_on_ko.
#define KO_RING 512
#define KO_PER_PACKET 80
#define KO_IDS 4096
typedef struct { uint32_t seq; uint16_t group, slot, unit, pad; } KoEntry;
static struct { KoEntry e; uint64_t ms; } g_ko_out[KO_RING], g_ko_in[KO_RING];   // ms: sent at / give up at (0: free)
static uint32_t g_ko_seq, g_ko_seen[1024];
static uint8_t g_ko_counted[KO_IDS];   // by unit id: this K.O. has been added to the count here

static uint64_t now_ms(void);

// Pairing. A squad is the same in both games, but the rank of a soldier in it is not (they are not even of the same
// kind at the same rank). The host's numbering is the reference: it sends its roster (stream 17: squad, rank, kind,
// position of every soldier standing), and the guest pairs each one with a soldier of its own in the same squad, same
// kind and closest first. Everything about soldiers is translated at the guest's door, in and out.
#define ROSTER_PER_PACKET 60
typedef struct { uint16_t group, rank, unit, pad; float x, z; } RosterEntry;
typedef struct {
    uint8_t other;       // rank on the other side + 1, 0: not paired
    uint16_t unit;       // kind on the other side
} Pair;
static Pair g_h2l[HP_GROUPS][SD_SLOTS], g_l2h[HP_GROUPS][SD_SLOTS];   // guest only
static struct { uint64_t ms; uint16_t unit; float x, z; } g_roster[HP_GROUPS][SD_SLOTS];

static void pairs_forget(void) {
    memset(g_h2l, 0, sizeof g_h2l);
    memset(g_l2h, 0, sizeof g_l2h);
    memset(g_roster, 0, sizeof g_roster);
}

// Translate a soldier's rank (and kind) into the other side's. 0: it has no counterpart, drop the information.
static int pair_map(const Pair (*map)[SD_SLOTS], const Pair (*back)[SD_SLOTS], uint16_t group, uint16_t *rank, uint16_t *unit) {
    if (g_role != COOP_GUEST || group >= HP_GROUPS || *rank >= SD_SLOTS) return 1;
    const Pair *m = &map[group][*rank];
    if (m->other) {
        *rank = (uint16_t)(m->other - 1), *unit = m->unit;
        return 1;
    }
    return !back[group][*rank].other;   // same rank, unless that one belongs to another pair
}
static int pair_in(uint16_t group, uint16_t *rank, uint16_t *unit) { return pair_map(g_h2l, g_l2h, group, rank, unit); }
static int pair_out(uint16_t group, uint16_t *rank, uint16_t *unit) { return pair_map(g_l2h, g_h2l, group, rank, unit); }

static void roster_receive(const char *at, unsigned count) {   // guest, under the lock
    for (unsigned i = 0; i < count; i++) {
        RosterEntry e;
        memcpy(&e, at + i * sizeof e, sizeof e);
        if (e.group >= HP_GROUPS || e.rank >= SD_SLOTS) continue;
        g_roster[e.group][e.rank].ms = now_ms(), g_roster[e.group][e.rank].unit = e.unit;
        g_roster[e.group][e.rank].x = e.x, g_roster[e.group][e.rank].z = e.z;
    }
}

// The soldiers standing here this frame.
typedef struct { uint16_t group, rank, unit; float x, z; } Standing;

// Guest, under the lock: give each of the host's soldiers a soldier of its own.
static void pairs_update(const Standing *mine, unsigned count, uint64_t t) {
    static uint8_t taken[1024];
    memset(taken, 0, sizeof taken);
    if (count > 1024) count = 1024;
    for (unsigned i = 0; i < count; i++) {   // keep the pairs whose two soldiers still stand
        const Pair *m = &g_l2h[mine[i].group][mine[i].rank];
        if (!m->other) continue;
        uint64_t seen = g_roster[mine[i].group][m->other - 1].ms;
        // fallen at the host's less than 3 s ago: this one is about to fall too, leave it
        if (seen && (int64_t)(t - seen) < 3000) taken[i] = 1;
    }
    static unsigned logged;
    unsigned made = 0, differ = 0;
    for (unsigned g_i = 0; g_i < count; g_i++) {
        uint16_t group = mine[g_i].group;
        int first = 1;
        for (unsigned j = 0; j < g_i && first; j++) first = mine[j].group != group;
        if (!first) continue;   // each squad once
        for (int pass = 0; pass < 2; pass++)   // same kind first, then any
            for (uint16_t h = 0; h < SD_SLOTS; h++) {
                if (!g_roster[group][h].ms || (int64_t)(t - g_roster[group][h].ms) > 600) continue;
                int has = 0;
                for (unsigned i = 0; i < count && !has; i++)
                    has = mine[i].group == group && g_l2h[group][mine[i].rank].other == h + 1;
                if (has) continue;
                int best = -1;
                float best_d = 0;
                for (unsigned i = 0; i < count; i++) {
                    if (mine[i].group != group || taken[i] || (!pass && mine[i].unit != g_roster[group][h].unit)) continue;
                    float dx = mine[i].x - g_roster[group][h].x, dz = mine[i].z - g_roster[group][h].z, d = dx * dx + dz * dz;
                    if (best < 0 || d < best_d) best = (int)i, best_d = d;
                }
                if (best < 0) continue;
                uint16_t l = mine[best].rank;
                if (g_h2l[group][h].other) g_l2h[group][g_h2l[group][h].other - 1].other = 0;
                if (g_l2h[group][l].other) g_h2l[group][g_l2h[group][l].other - 1].other = 0;
                g_h2l[group][h] = (Pair){(uint8_t)(l + 1), mine[best].unit};
                g_l2h[group][l] = (Pair){(uint8_t)(h + 1), g_roster[group][h].unit};
                taken[best] = 1, made++, differ += l != h;
                struct Soldier *k = &g_sd[group][l];   // what was known about this place was about another soldier
                // life 0, full health: whatever the host says about its soldier then wins
                if (k->e.max) k->e.hp = k->e.max, k->e.life = 0, k->e.unit = mine[best].unit, k->changed_ms = 0;
                k->dead = 0, k->imposed = 0, k->tries = 0;
            }
    }
    if (made && logged < 60) logged++, rt_log("coop-pair: %u soldiers paired with the host's (%u under another rank)", made, differ);
}

// Squads (stream 18). Each game's mission script deploys squads according to what its own player does, so the two games
// do not have the same enemies. f_70006cc4f0(squad, position or 0) is that deployment: each game tells the other which
// squads it has deployed and the other deploys those it lacks (nothing is ever removed).
#define SQUADS 245
#define SQUADS_PER_PACKET 40
typedef struct { uint16_t squad, has_pos; float pos[3], v0; } SquadEntry;
static struct {
    SquadEntry e;                // as deployed here, or by the friend
    uint8_t here, there, forced;   // deployed by this game; by the friend's; here because of the friend
    uint64_t there_ms;           // when the friend's was first heard of
} g_squads[SQUADS];
static uint32_t g_squads_mission;

static void squads_forget(void) {
    memset(g_squads, 0, sizeof g_squads);
    g_squads_mission = 0;
}

// Soldier groups (stream 19). Every group of a mission is created at load, with the same numbers in both games; each game
// only gives a body to the soldiers near its own player. The group record holds who still exists (+0x18, one bit per
// rank), who has a body (+0x20), the starting number (+0x34) and how many are left (+0x38). Each game tells the other
// which soldiers still exist; a soldier gone on one side is removed on the other, with or without a body.
#define GROUPS 1200
#define GROUPS_PER_PACKET 100
typedef struct { uint16_t group, max; uint32_t alive; uint16_t squad, type; } GroupEntry;
static struct { uint32_t dead, mission; uint16_t max, squad, type; uint64_t since; } g_groups[GROUPS];   // as the friend has them
// outposts the friend has finished (stream 20): reinforcement group numbers differ, squad numbers do not
typedef struct { uint16_t squad, pad; uint32_t kind; } TakenEntry;
#define SQUAD_SLOTS 245
static struct { uint32_t mission, kind; uint64_t since; uint8_t applied; } g_taken[SQUAD_SLOTS];
// Mission events (stream 21): cut-scenes, forced changes, progress. Each side counts the events it has run; when the
// friend has run one more often than me, its condition is made true here and my game plays it itself.
typedef struct { uint32_t id; uint16_t group; uint8_t branch, pick; uint32_t count; } EventEntry;
#define EVENT_SLOTS 512
#define EVENTS_PER_PACKET 100
static struct { EventEntry mine, theirs; uint32_t mission; uint64_t since, forced; } g_ev[EVENT_SLOTS];
static unsigned g_ev_n;
static int ev_slot(uint32_t id, uint32_t group, int add) {   // under the lock
    for (unsigned i = 0; i < g_ev_n; i++)
        if (g_ev[i].mine.id == id && g_ev[i].mine.group == group) return (int)i;
    if (!add || g_ev_n >= EVENT_SLOTS) return -1;
    memset(&g_ev[g_ev_n], 0, sizeof g_ev[0]);
    g_ev[g_ev_n].mine.id = id, g_ev[g_ev_n].mine.group = (uint16_t)group;
    return (int)g_ev_n++;
}
static uint32_t g_ko_done[GROUPS];   // ranks already counted here, by my own hit or by the friend's message
static uint32_t g_ko_done_ms[GROUPS][32];   // when (low 32 bits of now_ms)

static struct { uint16_t group, rank; } g_reinf[64];   // deaths registered with no killer: reinforcements still to ask
static unsigned g_reinf_n;

static void ko_forget(void) {
    g_reinf_n = 0;
    memset(g_groups, 0, sizeof g_groups);
    memset(g_taken, 0, sizeof g_taken);
    memset(g_ko_done, 0, sizeof g_ko_done);
    memset(g_ko_done_ms, 0, sizeof g_ko_done_ms);
    memset(g_ko_out, 0, sizeof g_ko_out);
    memset(g_ko_in, 0, sizeof g_ko_in);
    memset(g_ko_counted, 0, sizeof g_ko_counted);
}

static void ko_receive(const char *at, unsigned count) {   // under the lock
    for (unsigned i = 0; i < count; i++) {
        KoEntry e;
        memcpy(&e, at + i * sizeof e, sizeof e);
        if (!e.seq || g_ko_seen[e.seq % 1024] == e.seq) continue;
        uint16_t rank = e.slot, kind = e.unit;
        if (pair_in(e.group, &rank, &kind)) e.slot = rank, e.unit = kind;
        for (int n = 0; n < KO_RING; n++) {
            if (g_ko_in[n].ms) continue;
            g_ko_seen[e.seq % 1024] = e.seq;
            g_ko_in[n].e = e, g_ko_in[n].ms = now_ms() + 60000;
            break;
        }
    }
}

static void soldiers_forget(void) {
    memset(g_sd, 0, sizeof g_sd);
    g_sd_count = 0;
    for (int i = 0; i < SD_DOOMED; i++) g_sd_doomed[i] = 0;
    ko_forget();
    pairs_forget();
}

static void soldier_note(struct Soldier *k, const SdEntry *e) {   // under the lock
    if (!k->e.max) {
        if (g_sd_count >= SD_KNOWN) return;
        g_sd_list[g_sd_count++] = (uint32_t)e->group * SD_SLOTS + e->slot;
    }
    k->e = *e;
}

// Zelda's remote bomb (stream 13) is steered like a drone: an entity of its own, of this class and kind. The other
// game gets one too (from the stand-in's animation) but nobody steers it there.
#define GADGET_CLASS 0x7002642120ull
#define KIND_BOMB 309
#define ZELDA 6
#define BOMB_MOTION_AT 0x100                  // its motion component, of its own class (same "set motion" as the heroes')
#define BOMB_MOTION_CLASS 0x7002641948ull
typedef struct { float pos[3], yaw, since; uint32_t bank, motion, flag; } BombPos;
static volatile uint64_t g_bomb_puppet, g_bomb_mine;   // motion component: moved by the friend / steered here
static uint32_t g_bomb_flag = 1;
static volatile int g_bomb_restart;
static BombPos g_bomb_in;
static uint64_t g_bomb_ms;

// Player names (stream 14). The game draws the name over an ally from a small UTF-16 text, "^0n" (colour) + name, in a
// 32-byte buffer; the one of the character the friend plays gets the friend's name instead.
#define NICK_UNITS 12
#define NICK_BYTES 48
static char g_friend_name[NICK_BYTES];
// Health and gauges (stream 22), read from the local player's battle record.
typedef struct { uint32_t unit; float hp, hp_max; int32_t special, special_max; float own; } Vitals;
static Vitals g_friend_vitals;
static uint64_t g_friend_vitals_ms;
static CoopFriend g_panel;
static volatile int g_panel_on;
// Status (stream 24, 4 times a second, both ways): my clock, the friend's last clock and how long I held it (round
// trip), whether a menu is open here, my K.O. count.
typedef struct { uint32_t sent, echo, held; uint8_t paused, in_mission; uint16_t pad; int32_t ko; } Status;
static uint32_t g_status_echo;             // the friend's last "sent"
static uint64_t g_status_echo_ms, g_status_ms;
static int g_ping_ms = -1, g_friend_paused, g_friend_ko = -1, g_my_paused;
static volatile int g_join_req;
// Meals: the dish chosen on the map is one byte of the party block, party+0xa1d (0: none, e.g. 5: sautéed herbs). Choosing
// one takes its ingredients; the game sets the byte back to 0 after the mission. Stream 25 sends the dish I paid for; when
// I have none, the friend's is written here (nothing is taken from this save), and taken back if they drop it.
static uint8_t g_friend_meal, g_meal_borrowed;
static uint64_t g_friend_meal_ms;
#define NAME_TABLE 0x132847bfaull          // the heroes' names in unit order, NUL separated ("Link", "Zelda", ...)
#define LABELS_FROM 0x140000000ull
#define LABELS_TO 0x142000000ull
static struct { uint64_t at; unsigned bytes; wchar_t was[16], now[16]; } g_labels[8];

static Samp g_ring[2][RING];
static uint32_t g_tag[2][RING];   // sample index + 1, 0 empty
static uint32_t g_step[2];        // steps taken on each stream since the link came up

// Milliseconds from the performance counter. GetTickCount64 moves in steps of about 15.6 ms: with a "16 ms" throttle the
// position samples left at 15 or 31 ms apart and the friend's stand-in stuttered even on one PC.
static uint64_t now_ms(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER n;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&n);
    return (uint64_t)(n.QuadPart / freq.QuadPart) * 1000 + (uint64_t)(n.QuadPart % freq.QuadPart) * 1000 / freq.QuadPart;
}
static unsigned g_solo_rx_count;   // position packets taken since the start (for coop-anim.csv)
static AllySmoothing g_ally_smoothing;
static uint64_t motion_find(uint32_t bank, uint32_t want);
static int ally_smoothing_enabled(void) {
    static int value = -1;
    if (value < 0) { const char *v = getenv("ACR_COOP_SMOOTH_TEST"); value = v && !strcmp(v, "1"); }
    return value;
}

// Test-only event tracing. Off unless explicitly requested before starting the process.
static int kill_diag_enabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *v = getenv("ACR_COOP_KILL_DIAG");
        enabled = v && !strcmp(v, "1");
    }
    return enabled;
}
static unsigned g_kill_diag_received, g_kill_diag_queued, g_kill_diag_replayed;

static void lock(void) {
    if (!g_cs_ready) { InitializeCriticalSection(&g_cs); g_cs_ready = 1; }
    EnterCriticalSection(&g_cs);
}
static void unlock(void) { LeaveCriticalSection(&g_cs); }

static void reset_link(void) {
    ally_smoothing_reset(&g_ally_smoothing);
    free(g_sv_buf); g_sv_buf = NULL; g_sv_n = 0; g_sv_next = 0; g_sv_state = 0;
    g_mission_seq = g_mission_out_seq = g_mission_out_id = 0;
    g_mission_in_seq = g_mission_in_id = g_mission_done_seq = g_map_previous = 0;
    g_mission_sent_ms = 0;
    memset(&g_beast_remote, 0, sizeof g_beast_remote);
    g_beast_out_seq = g_beast_in_seq = 0;
    g_beast_recv_ms = g_beast_send_ms = 0;
    memset(g_tag, 0, sizeof g_tag);
    memset(g_step, 0, sizeof g_step);
    g_peer_known = 0, g_live = 0, g_lost = 0, g_recvd = 0, g_remote_ms = 0, g_stalls = 0, g_synced = 0, g_pending = 0;
    const char *d = cfg_get("ACR_COOP_DELAY");
    g_delay = d && atoi(d) > 0 ? (uint64_t)atoi(d) : 4;
    if (g_delay > 64) g_delay = 64;
}

static int open_sock(void) {
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w)) { rt_log("coop-net: WSAStartup failed"); return 0; }
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) { rt_log("coop-net: socket failed"); return 0; }
    u_long nb = 1;
    ioctlsocket(g_sock, FIONBIO, &nb);
    reset_link();
    return 1;
}

void coop_net_stop(void) {
    lock();
    ally_smoothing_reset(&g_ally_smoothing);
    if (g_sock != INVALID_SOCKET) closesocket(g_sock);
    g_sock = INVALID_SOCKET;
    g_role = COOP_OFF;
    g_peer_known = 0, g_live = 0;
    g_solo_on = 0, g_solo_have_remote = 0, g_borrow = 0;
    unlock();
}

int coop_net_host(int port) {
    coop_net_stop();
    lock();
    int ok = 0;
    if (open_sock()) {
        struct sockaddr_in me = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY),
                                 .sin_port = htons((u_short)port)};
        if (bind(g_sock, (struct sockaddr *)&me, sizeof me)) {
            rt_log("coop-net: bind %d failed", port);
            closesocket(g_sock);
            g_sock = INVALID_SOCKET;
        } else {
            g_role = COOP_HOST, ok = 1;
            g_solo_on = 1, g_solo_stand_obj = 0;   // co-op is on as soon as a game is hosted or joined
            rt_log("coop-net: host, waiting for the guest on UDP %d (delay %d steps)", port, (int)g_delay);
        }
    }
    unlock();
    return ok;
}

int coop_net_join(const char *ip, int port) {
    coop_net_stop();
    struct sockaddr_in peer = {.sin_family = AF_INET, .sin_port = htons((u_short)port)};
    if (inet_pton(AF_INET, ip, &peer.sin_addr) != 1) { rt_log("coop-net: bad address %s", ip); return 0; }
    lock();
    int ok = 0;
    if (open_sock()) {
        struct sockaddr_in me = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY)};
        bind(g_sock, (struct sockaddr *)&me, sizeof me);
        g_peer = peer;
        g_peer_known = 1;
        g_role = COOP_GUEST, ok = 1;
        g_solo_on = 1, g_solo_stand_obj = 0;
        rt_log("coop-net: guest, host %s:%d (delay %d steps)", ip, port, (int)g_delay);
    }
    unlock();
    return ok;
}

static void init_once(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *e = cfg_get("ACR_COOP_NET");
    if (!e || !*e) return;
    char ip[64] = "";
    int port = 0;
    if (!strncmp(e, "host:", 5)) coop_net_host(atoi(e + 5));
    else if (sscanf(e, "join:%63[^:]:%d", ip, &port) == 2) coop_net_join(ip, port);
    else rt_log("coop-net: ACR_COOP_NET=%s not understood (host:<port> or join:<ip>:<port>)", e);
}

int coop_net_local_ok(void) {
    static int gate = -1;
    if (gate < 0) {
        const char *e = cfg_get("ACR_COOP_FOCUS");
        gate = e && atoi(e);
    }
    if (!gate) return 1;
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

int coop_net_role(void) {
    init_once();
    return g_role;
}

static void send_ctl(int code) {
    if (!g_peer_known || g_sock == INVALID_SOCKET) return;
    Hdr h = {MAGIC, (uint32_t)code, 2, 0, 0};
    sendto(g_sock, (const char *)&h, sizeof h, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
}

static void apply_sync(int on) {
    memset(g_tag, 0, sizeof g_tag);
    memset(g_step, 0, sizeof g_step);
    g_lost = 0;
    g_synced = on;
    rt_log("coop-net: lockstep %s", on ? "ON (counters reset)" : "OFF (free play)");
}

// under the lock: read every waiting packet into the ring
static void drain(void) {
    if (g_sock == INVALID_SOCKET) return;
    for (;;) {
        char buf[sizeof(Hdr) + 4 + CHUNK + 16];
        struct sockaddr_in from;
        int fl = sizeof from;
        int n = recvfrom(g_sock, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
        if (n < (int)sizeof(Hdr)) return;
        Hdr h;
        memcpy(&h, buf, sizeof h);
        if (h.magic == MAGIC && h.stream == 2) {
            if (!g_peer_known) { g_peer = from; g_peer_known = 1; }
            else if (g_role == COOP_HOST && (int)h.base == CTL_HELLO && now_ms() - g_remote_ms > 3000 &&
                     (from.sin_addr.s_addr != g_peer.sin_addr.s_addr || from.sin_port != g_peer.sin_port)) {
                // the guest restarted its game (new port) or came back from another address: talk to it again
                g_peer = from;
                rt_log("coop-net: the guest is back, from a new address");
            }
            g_live = 1, g_remote_ms = now_ms(), g_recvd++;
            int code = (int)h.base;
            if (code == CTL_HELLO && g_role == COOP_HOST) send_ctl(CTL_HELLO_ACK);
            else if (code == CTL_ON) { if (!g_synced) apply_sync(1); send_ctl(CTL_ACK_ON); }
            else if (code == CTL_OFF) { if (g_synced) apply_sync(0); send_ctl(CTL_ACK_OFF); }
            else if (code == CTL_ACK_ON && g_pending == CTL_ON) { g_pending = 0; if (!g_synced) apply_sync(1); }
            else if (code == CTL_ACK_OFF && g_pending == CTL_OFF) g_pending = 0;
            continue;
        }
        // Only accept mission control from the connected peer, not any UDP sender.
        int mission_peer = g_peer_known && from.sin_addr.s_addr == g_peer.sin_addr.s_addr &&
                           from.sin_port == g_peer.sin_port;
        if (h.magic == MAGIC && h.stream == 5 && mission_peer && g_role == COOP_GUEST &&
            n == (int)sizeof h + 4 && h.base) {
            uint32_t id; memcpy(&id, buf + sizeof h, 4);
            if (id >= 1 && id <= 399) {
                g_live = 1; g_remote_ms = now_ms();
                if (h.base == g_mission_done_seq) {
                    Hdr ack = {MAGIC, h.base, 6, 0, 0};
                    sendto(g_sock, (const char *)&ack, sizeof ack, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
                } else if (h.base != g_mission_in_seq) {
                    g_mission_in_seq = h.base; g_mission_in_id = id;
                    rt_log("coop-mission: received mission %u, waiting for map", (unsigned)id);
                }
            }
            continue;
        }
        if (h.magic == MAGIC && h.stream == 6 && mission_peer && g_role == COOP_HOST &&
            h.base && h.base == g_mission_out_seq && n == (int)sizeof h) {
            rt_log("coop-mission: guest accepted mission %u", (unsigned)g_mission_out_id);
            g_mission_out_seq = 0;
            continue;
        }
        if (h.magic == MAGIC && h.stream == 15 && mission_peer && h.base && n == (int)(sizeof h + sizeof(BeastPacket))) {
            BeastPacket in;
            memcpy(&in, buf + sizeof h, sizeof in);
            if ((in.role == COOP_HOST || in.role == COOP_GUEST) && in.role != (uint32_t)g_role &&
                in.mission > 0 && in.mission < 400 && in.unit >= 40 && in.unit <= 43 &&
                (!g_beast_recv_ms || (int32_t)(h.base - g_beast_in_seq) > 0 || now_ms() - g_beast_recv_ms > 1000)) {
                g_beast_remote = in; g_beast_in_seq = h.base; g_beast_recv_ms = now_ms();
                g_live = 1; g_remote_ms = g_beast_recv_ms;
            }
            continue;
        }
        if (h.magic == MAGIC && h.stream == 11 && mission_peer && n == (int)sizeof h + 8 + WEAPON_ROW) {
            uint32_t unit; memcpy(&unit, buf + sizeof h, 4);
            if (unit >= 1 && unit < 40) {
                g_friend_unit = unit;
                if (buf[sizeof h + 7]) {
                    memcpy(g_friend_gear, buf + sizeof h + 4, 3), g_friend_gear_unit = unit;
                    memcpy(g_friend_weapon, buf + sizeof h + 8, WEAPON_ROW);
                }
            }
            g_live = 1, g_remote_ms = now_ms();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 25 && mission_peer && n == (int)sizeof h + 4) {
            g_friend_meal = (uint8_t)buf[sizeof h], g_friend_meal_ms = now_ms();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 24 && mission_peer && n == (int)(sizeof h + sizeof(Status))) {
            Status st;
            memcpy(&st, buf + sizeof h, sizeof st);
            uint64_t now = now_ms();
            g_status_echo = st.sent, g_status_echo_ms = now, g_status_ms = now;
            if (st.echo) {
                int rtt = (int)((uint32_t)now - st.echo - st.held);
                if (rtt >= 0 && rtt < 5000) g_ping_ms = g_ping_ms < 0 ? rtt : (g_ping_ms * 3 + rtt) / 4;
            }
            g_friend_paused = st.paused, g_friend_ko = st.in_mission ? st.ko : -1;
            g_live = 1, g_remote_ms = now;
            continue;
        }
        if (h.magic == MAGIC && h.stream == 23 && mission_peer && n == (int)sizeof h + 8 + WEAPON_ROW) {
            uint32_t unit; memcpy(&unit, buf + sizeof h, 4);
            if (unit >= 1 && unit < 40 && buf[sizeof h + 7]) {
                memcpy(g_friend_cur_gear, buf + sizeof h + 4, 3), g_friend_cur_unit = unit;
                memcpy(g_friend_cur_weapon, buf + sizeof h + 8, WEAPON_ROW);
            }
            g_live = 1, g_remote_ms = now_ms();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 7 && mission_peer && n >= (int)sizeof h + 32) {
            if (!g_solo_have_remote || (int32_t)(h.base - g_solo_in_seq) > 0 || now_ms() - g_solo_remote_ms > 1000) {
                g_solo_in_seq = h.base;
                memcpy(&g_solo_remote_char, buf + sizeof h, 4);
                memcpy(g_solo_remote, buf + sizeof h + 4, 12);
                memcpy(&g_solo_remote_yaw, buf + sizeof h + 16, 4);
                memcpy(&g_solo_remote_bank, buf + sizeof h + 20, 4);
                memcpy(&g_solo_remote_motion, buf + sizeof h + 24, 4);
                memcpy(&g_solo_remote_flag, buf + sizeof h + 28, 4);
                g_solo_have_remote = 1;
                g_solo_remote_ms = now_ms();
                g_solo_rx_count++;
                if (ally_smoothing_enabled()) {
                    ally_smoothing_push(&g_ally_smoothing, g_solo_remote_ms, g_solo_remote_char,
                                        g_solo_remote, g_solo_remote_yaw);
                    static uint32_t last_bank, last_motion, last_char;
                    static unsigned logged;
                    if (logged < 300 && (last_bank != g_solo_remote_bank || last_motion != g_solo_remote_motion ||
                                         last_char != g_solo_remote_char)) {
                        rt_log("coop-smooth-test: received character %u motion %u/%u %s",
                               g_solo_remote_char, g_solo_remote_bank, g_solo_remote_motion,
                               motion_find(g_solo_remote_bank, g_solo_remote_motion) ? "known" : "unknown");
                        last_bank = g_solo_remote_bank; last_motion = g_solo_remote_motion;
                        last_char = g_solo_remote_char; logged++;
                    }
                }
            }
            g_live = 1, g_remote_ms = now_ms();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 8 && mission_peer && h.count <= HP_PER_PACKET &&
            n >= (int)(sizeof h + 4 + h.count * sizeof(HpEntry))) {
            uint32_t age;
            memcpy(&age, buf + sizeof h, 4);
            // Same run: both games started this mission at about the same time. One PC may load much slower (seen: the
            // guest's mission began 1.5 minutes after the host's, and with the old 20 s window nothing was shared for
            // the whole mission: K.O., soldiers, events). The friend's start, in my clock, is taken once if it is
            // within 150 s of mine; it is let go if either game starts the mission again.
            static uint64_t their_start, my_start;
            uint64_t now = now_ms(), theirs = now - age;
            if (!g_run_start || my_start != g_run_start) their_start = 0, my_start = g_run_start;
            if (their_start && (int64_t)(theirs - their_start) > 20000) their_start = 0;   // the friend started again
            if (g_run_start && !their_start) {
                int64_t gap = (int64_t)(theirs - g_run_start);
                if (gap > -150000 && gap < 150000) {
                    their_start = theirs ? theirs : 1;
                    rt_log("coop-net: same mission run as the friend (started %+.1f s apart)", gap / 1000.0);
                }
            }
            g_same_run = g_run_start && their_start;
            for (unsigned i = 0; g_same_run && i < h.count; i++) {
                HpEntry e;
                memcpy(&e, buf + sizeof h + 4 + i * sizeof e, sizeof e);
                if (e.group >= HP_GROUPS || !(e.max > 0) || !(e.hp >= 0 && e.hp <= e.max)) continue;
                HpEntry *k = &g_hp[e.group];
                if (g_hp_renewed[e.group]) {
                    if (e.hp <= 0) continue;
                    g_hp_renewed[e.group] = 0;
                }
                if (k->max != e.max || k->unit != e.unit || e.hp < k->hp) *k = e;
            }
            continue;
        }
        if (h.magic == MAGIC && h.stream == 14 && mission_peer && n == (int)sizeof h + NICK_BYTES) {
            memcpy(g_friend_name, buf + sizeof h, NICK_BYTES);
            g_friend_name[NICK_BYTES - 1] = 0;
            continue;
        }
        if (h.magic == MAGIC && h.stream == 22 && mission_peer && n == (int)(sizeof h + sizeof(Vitals))) {
            memcpy(&g_friend_vitals, buf + sizeof h, sizeof(Vitals));
            g_friend_vitals_ms = now_ms();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 13 && mission_peer && n >= (int)(sizeof h + sizeof(BombPos))) {
            BombPos was = g_bomb_in;
            memcpy(&g_bomb_in, buf + sizeof h, sizeof g_bomb_in), g_bomb_ms = now_ms();
            if (was.bank == g_bomb_in.bank && was.motion == g_bomb_in.motion && g_bomb_in.since + 5 < was.since) g_bomb_restart = 1;
            continue;
        }
        if (h.magic == MAGIC && h.stream == 12 && mission_peer && !g_same_run && kill_diag_enabled()) {
            static uint64_t last_warning;
            if (now_ms() - last_warning >= 5000) {
                last_warning = now_ms();
                rt_log("coop-kill-diag: soldier update ignored: mission timing not matched");
            }
        }
        if (h.magic == MAGIC && h.stream == 12 && mission_peer && g_same_run && h.count <= SD_PER_PACKET &&
            n >= (int)(sizeof h + h.count * sizeof(SdEntry))) {
            for (unsigned i = 0; i < h.count; i++) {
                SdEntry e;
                memcpy(&e, buf + sizeof h + i * sizeof e, sizeof e);
                if (e.group >= HP_GROUPS || e.slot >= SD_SLOTS || !e.max || e.max > 1000 || e.hp > e.max) continue;
                if (!pair_in(e.group, &e.slot, &e.unit)) continue;
                struct Soldier *k = &g_sd[e.group][e.slot];
                if (!e.hp && (!k->e.max || k->e.hp || k->e.unit != e.unit || k->e.life != e.life) &&
                    kill_diag_enabled() && g_kill_diag_received++ < 300)
                    rt_log("coop-kill-diag: received death group=%u slot=%u unit=%u life=%u", e.group, e.slot, e.unit, e.life);
                if (!k->e.max || k->e.unit != e.unit || k->e.max != e.max || e.life > k->e.life ||
                    (e.life == k->e.life && e.hp < k->e.hp))
                    soldier_note(k, &e);
            }
            continue;
        }
        if (h.magic == MAGIC && h.stream == 19 && mission_peer && g_same_run && h.base && h.count <= GROUPS_PER_PACKET &&
            n >= (int)(sizeof h + h.count * sizeof(GroupEntry))) {
            lock();
            for (unsigned i = 0; i < h.count; i++) {
                GroupEntry e;
                memcpy(&e, buf + sizeof h + i * sizeof e, sizeof e);
                if (e.group >= GROUPS || !e.max || e.max > 32) continue;
                uint32_t dead = ~e.alive & (uint32_t)((1ull << e.max) - 1);
                if (g_groups[e.group].mission != h.base || (dead & ~g_groups[e.group].dead)) g_groups[e.group].since = now_ms();
                g_groups[e.group].dead = dead, g_groups[e.group].max = e.max, g_groups[e.group].mission = h.base;
                g_groups[e.group].squad = e.squad, g_groups[e.group].type = e.type;
            }
            unlock();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 20 && mission_peer && g_same_run && h.base && h.count <= SQUAD_SLOTS &&
            n >= (int)(sizeof h + h.count * sizeof(TakenEntry))) {
            lock();
            for (unsigned i = 0; i < h.count; i++) {
                TakenEntry e;
                memcpy(&e, buf + sizeof h + i * sizeof e, sizeof e);
                if (e.squad >= SQUAD_SLOTS || (g_taken[e.squad].mission == h.base && g_taken[e.squad].kind == e.kind)) continue;
                g_taken[e.squad].mission = h.base, g_taken[e.squad].kind = e.kind;
                g_taken[e.squad].since = now_ms(), g_taken[e.squad].applied = 0;
            }
            unlock();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 21 && mission_peer && g_same_run && h.base && h.count <= EVENTS_PER_PACKET &&
            n >= (int)(sizeof h + h.count * sizeof(EventEntry))) {
            lock();
            for (unsigned i = 0; i < h.count; i++) {
                EventEntry e;
                memcpy(&e, buf + sizeof h + i * sizeof e, sizeof e);
                int k = ev_slot(e.id, e.group, 1);
                if (k < 0) continue;
                if (g_ev[k].mission != h.base || e.count != g_ev[k].theirs.count) g_ev[k].since = now_ms();
                g_ev[k].theirs = e, g_ev[k].mission = h.base;
            }
            unlock();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 16 && mission_peer && g_same_run && h.count <= KO_PER_PACKET &&
            n >= (int)(sizeof h + h.count * sizeof(KoEntry))) {
            lock();
            ko_receive(buf + sizeof h, h.count);
            unlock();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 17 && mission_peer && g_same_run && g_role == COOP_GUEST &&
            h.count <= ROSTER_PER_PACKET && n >= (int)(sizeof h + h.count * sizeof(RosterEntry))) {
            lock();
            roster_receive(buf + sizeof h, h.count);
            unlock();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 18 && mission_peer && h.count <= SQUADS_PER_PACKET && h.base &&
            n >= (int)(sizeof h + h.count * sizeof(SquadEntry))) {
            lock();
            for (unsigned i = 0; i < h.count && h.base == g_squads_mission; i++) {   // base: the sender's mission
                SquadEntry e;
                memcpy(&e, buf + sizeof h + i * sizeof e, sizeof e);
                if (e.squad >= SQUADS || g_squads[e.squad].there) continue;
                g_squads[e.squad].there = 1, g_squads[e.squad].there_ms = now_ms();
                if (!g_squads[e.squad].here) g_squads[e.squad].e = e;
            }
            unlock();
            continue;
        }
        if (h.magic == MAGIC && h.stream == 10 && mission_peer && g_same_run && h.count <= WP_PER_PACKET &&
            n >= (int)(sizeof h + h.count * sizeof(WpEntry))) {
            for (unsigned i = 0; i < h.count; i++) {
                WpEntry e;
                memcpy(&e, buf + sizeof h + i * sizeof e, sizeof e);
                if (e.group < HP_GROUPS && e.value > 0 && e.value < 1e7f) g_wp[e.group].in = e;
            }
            continue;
        }
        if (h.magic == MAGIC && h.stream == 9 && mission_peer && g_same_run && h.count <= OFFICERS &&
            n >= (int)(sizeof h + h.count * sizeof(OffEntry))) {
            for (unsigned i = 0; i < h.count; i++) {
                OffEntry e;
                memcpy(&e, buf + sizeof h + i * sizeof e, sizeof e);
                uint16_t rank = e.group % SD_SLOTS, kind = e.unit, group = e.group / SD_SLOTS;
                if (!pair_in(group, &rank, &e.unit)) continue;
                e.group = (uint16_t)(group * SD_SLOTS + rank);
                if (e.unit != kind) e.bank = 0, e.motion = 0;   // another kind of soldier: its moves are not ours
                for (int k = 0; k < OFFICERS; k++) {
                    Officer *o = &g_off[k];
                    if (!o->obj || o->group != e.group) continue;
                    if (o->remote.motion == e.motion && o->remote.bank == e.bank && e.since + 5 < o->remote.since) o->restart = 1;
                    o->remote = e, o->remote_ms = now_ms();
                    break;
                }
            }
            continue;
        }
        if (h.magic == MAGIC && h.stream == 3 && g_role == COOP_GUEST && n >= (int)sizeof h + 4 + (int)h.pad && h.pad <= CHUNK) {
            uint32_t total;
            memcpy(&total, buf + sizeof h, 4);
            g_live = 1, g_remote_ms = now_ms();
            if (total > 0 && total <= (64u << 20)) {
                if (g_sv_state != 1 || g_sv_n != total) {   // a new transfer
                    if (g_sv_state != 2 || g_sv_n != total || h.base == 0) {
                        free(g_sv_buf);
                        g_sv_buf = malloc(total); g_sv_n = total; g_sv_next = 0; g_sv_state = g_sv_buf ? 1 : 0;
                    }
                }
                if (g_sv_state == 1 && h.base == g_sv_next && (size_t)h.base * CHUNK + h.pad <= g_sv_n) {
                    memcpy(g_sv_buf + (size_t)h.base * CHUNK, buf + sizeof h + 4, h.pad);
                    g_sv_next++;
                    if ((size_t)g_sv_next * CHUNK >= g_sv_n) {
                        int r = fs_host_coop_save_write(g_sv_buf, g_sv_n);
                        g_sv_state = 2;
                        rt_log("coop-net: host's save received (%u bytes, write result %d)", (unsigned)g_sv_n, r);
                    }
                }
                Hdr a = {MAGIC, g_sv_next, 4, 0, 0};
                sendto(g_sock, (const char *)&a, sizeof a, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
            }
            continue;
        }
        if (h.magic == MAGIC && h.stream == 4 && g_role == COOP_HOST) {
            g_live = 1, g_remote_ms = now_ms();
            if (g_sv_state == 1 && h.base > g_sv_next) g_sv_next = h.base;
            if (g_sv_state == 1 && (size_t)g_sv_next * CHUNK >= g_sv_n) { g_sv_state = 2; rt_log("coop-net: the guest has the save"); }
            continue;
        }
        if (h.magic != MAGIC || h.stream > 1 || h.count > REDUNDANCY ||
            n < (int)(sizeof h + h.count * sizeof(Samp)))
            continue;
        if (!g_peer_known) {   // the host learns the guest from its first packet
            g_peer = from;
            g_peer_known = 1;
            rt_log("coop-net: guest connected");
        }
        for (int i = 0; i < h.count; i++) {
            uint32_t k = h.base + (uint32_t)i;
            Samp s;
            memcpy(&s, buf + sizeof h + i * sizeof(Samp), sizeof s);
            g_ring[h.stream][k % RING] = s;
            g_tag[h.stream][k % RING] = k + 1;
        }
        if (!g_live) rt_log("coop-net: link up, stepping starts");
        g_live = 1, g_lost = 0;
        g_remote_ms = now_ms();
        g_recvd++;
    }
}

static void send_pkt(int stream, uint32_t last) {   // samples up to and including `last` (count 0: hello)
    if (!g_peer_known || g_sock == INVALID_SOCKET) return;
    char buf[sizeof(Hdr) + REDUNDANCY * sizeof(Samp)];
    Hdr h = {MAGIC, 0, (uint8_t)stream, 0, 0};
    if (last != 0xffffffffu) {
        uint32_t n = last + 1 < REDUNDANCY ? last + 1 : REDUNDANCY;
        h.base = last + 1 - n, h.count = (uint8_t)n;
        for (uint32_t i = 0; i < n; i++) memcpy(buf + sizeof h + i * sizeof(Samp), &g_ring[stream][(h.base + i) % RING], sizeof(Samp));
    }
    memcpy(buf, &h, sizeof h);
    sendto(g_sock, buf, (int)(sizeof h + h.count * sizeof(Samp)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
}

// 0 off, 1 waiting for the peer, 2 connected (a packet in the last 2 s)
int coop_net_state(void) {
    init_once();
    if (g_role == COOP_OFF) return 0;
    lock();
    drain();
    int r = g_live && now_ms() - g_remote_ms <= 2000 ? 2 : 1;
    unlock();
    return r;
}

int coop_net_synced(void) { return g_synced; }

// menu (host): send the host's save to the guest. Returns 1 when the transfer starts.
int coop_net_send_save(void) {
    if (coop_net_role() != COOP_HOST) return 0;
    lock();
    int ok = 0;
    if (g_peer_known) {
        uint8_t *b; size_t n;
        if (fs_host_coop_save_read(&b, &n)) {
            free(g_sv_buf);
            g_sv_buf = b, g_sv_n = n, g_sv_next = 0, g_sv_state = 1, g_sv_ms = 0, ok = 1;
            rt_log("coop-net: sending the save (%u bytes)", (unsigned)n);
        }
    }
    unlock();
    return ok;
}

// -1 nothing, 0..99 in progress (percent), 100 done
int coop_net_save_progress(void) {
    if (g_sv_state == 2) return 100;
    if (g_sv_state != 1 || !g_sv_n) return -1;
    return (int)((uint64_t)g_sv_next * CHUNK * 100 / g_sv_n);
}

// ---- solo co-op (prototype). Each PC plays the same mission alone; the friend's controlled character is shown by moving a
// stand-in ally of the local game. Stream 7 = base = sequence, then u32 character and 3 floats of position.
// u32 at object+0x58 is the character (1 Link, 6 Zelda, 9 Mipha, 12 Urbosa), for the controlled one and AI allies alike. Game 1.3.0 build C3CF52BF only.
// Entities: [[main+0x277ca68]+0x138+id*8]; the object holds a component of vtable 0x700263f9f8 whose +0x20 is the position
// as read and +0xd0 the position the game moves from (writing +0xd0 moves the character, collisions included).
#define ENT_COMPONENT 0x700263f9f8ull
#define ENT_CHARACTER 0x58
#define LINK 1u
// reads and writes of game memory that cannot fault when an object has gone away
static int mem_get(uint64_t a, void *out, size_t n) {
    SIZE_T got = 0;
    return a && ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)a, out, n, &got) && got == n;
}
// Writes to game objects are plain copies: guest memory stays mapped. WriteProcessMemory took most of a slow frame
// once many soldiers were followed (measured with ACR_PROFILE_SLOW).
static int mem_put(uint64_t a, const void *v, size_t n) {
    memcpy((void *)(uintptr_t)a, v, n);
    return 1;
}
static uint64_t mem_q(uint64_t a) {
    uint64_t v = 0;
    return mem_get(a, &v, sizeof v) ? v : 0;
}

static uint32_t component_offset(uint64_t obj) {
    static uint64_t buf[0x2400 / 8];
    if (!mem_get(obj, buf, sizeof buf)) return 0;
    for (uint32_t i = 1; i < 0x2400 / 8; i++)
        if (buf[i] == ENT_COMPONENT) return i * 8;
    return 0;
}

static int entity_pos(uint64_t obj, uint32_t off, float out[3]) { return off && mem_get(obj + off + 0x20, out, 12); }

/* Validated initially for mission 4: solo battle flag plus the mission's forced beast unit.
   Set ACR_COOP_BEAST_TEST=0 to disable the beast control routing. */
static int beast_enabled(void) {
    const char *e = cfg_get("ACR_COOP_BEAST_TEST");
    return !e || strcmp(e, "0") != 0;
}
static int beast_spec(uint32_t mission, uint32_t *unit) {
    if (!mission || mission >= 400) return 0;
    uint64_t table = mem_q(mem_q(mem_q(mem_q(0x700277ca38ull) + 0x10) + 0xb9 * 8) + 0x30);
    uint8_t forced = 0, flags = 0;
    uint64_t battle = table + (uint64_t)mission * 0x68;
    if (!table || !mem_get(battle + 0x47, &forced, 1) || !mem_get(battle + 0x5f, &flags, 1) ||
        !(flags & 1) || forced < 40 || forced > 43) return 0;
    if (unit) *unit = forced;
    return 1;
}
static int beast_mission(uint32_t *mission_out, uint32_t *unit_out) {
    if (!beast_enabled() || g_role == COOP_OFF || g_synced) return 0;
    uint64_t info = mem_q(mem_q(0x700277ca80ull));
    uint32_t flags = 0, mission = 0, unit = 0;
    if (!info || !mem_get(info, &flags, 4) || !(flags & 0x200000u) ||
        !mem_get(info + 0x24, &mission, 4) || !beast_spec(mission, &unit)) return 0;
    if (mission_out) *mission_out = mission;
    if (unit_out) *unit_out = unit;
    return 1;
}

/* Never block waiting for a peer: stale/mismatched remote controls become neutral. */
void coop_beast_mix(uint64_t *buttons, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    uint32_t mission, unit;
    if (!beast_mission(&mission, &unit)) return;
    BeastInput local = {*buttons, *lx, *ly, *rx, *ry}, remote = {0}, out;
    lock();
    uint64_t t = now_ms();
    if (g_peer_known && g_sock != INVALID_SOCKET && t - g_beast_send_ms >= 16) {
        char buf[sizeof(Hdr) + sizeof(BeastPacket)];
        BeastPacket packet = {mission, unit, (uint32_t)g_role, 0, local};
        if (!++g_beast_out_seq) ++g_beast_out_seq;
        Hdr h = {MAGIC, g_beast_out_seq, 15, 0, 0};
        memcpy(buf, &h, sizeof h); memcpy(buf + sizeof h, &packet, sizeof packet);
        sendto(g_sock, buf, sizeof buf, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        g_beast_send_ms = t;
    }
    int fresh = g_beast_recv_ms && t - g_beast_recv_ms < 350 && g_beast_remote.mission == mission &&
                g_beast_remote.unit == unit && g_beast_remote.role != (uint32_t)g_role;
    if (fresh) remote = g_beast_remote.input;
    /* Stop accepting stale character-combat state from the previous mission. */
    g_run_start = 0; g_same_run = 0;
    static uint64_t logged_at;
    if (t - logged_at >= 3000) {
        rt_log("coop-beast: mission %u beast %u role %s peer %s | left %d %d | right %d %d | buttons %#llx",
               (unsigned)mission, (unsigned)unit, g_role == COOP_HOST ? "host" : "guest", fresh ? "fresh" : "waiting",
               (int)(g_role == COOP_HOST ? local.lx : remote.lx), (int)(g_role == COOP_HOST ? local.ly : remote.ly),
               (int)(g_role == COOP_HOST ? remote.rx : local.rx), (int)(g_role == COOP_HOST ? remote.ry : local.ry),
               (unsigned long long)(g_role == COOP_HOST ? remote.buttons : local.buttons));
        logged_at = t;
    }
    out = g_role == COOP_HOST ? beast_combine(local, remote) : beast_combine(remote, local);
    unlock();
    *buttons = out.buttons; *lx = out.lx; *ly = out.ly; *rx = out.rx; *ry = out.ry;
}

// The motion component sits at a different offset in each character class; its descriptor pointer is at +0xc0 and a
// descriptor is {u32 bank, u32 number, ...}, 0x20 bytes each, ordered by number.
#define ENT_MOTION 0x700263fd00ull
static uint64_t motion_component(uint64_t obj) {
    uint64_t buf[0x400 / 8];
    if (!mem_get(obj, buf, sizeof buf)) return 0;
    for (unsigned i = 1; i < sizeof buf / 8; i++)
        if (buf[i] == ENT_MOTION) return obj + i * 8;
    return 0;
}
static uint64_t motion_current(uint64_t comp, uint32_t out[2]) {
    uint64_t desc = comp ? mem_q(comp + 0xc0) : 0;
    return desc && mem_get(desc, out, 8) ? desc : 0;
}

static void motion_learn(uint64_t desc);
// Moves a character toward where it is in the other game; small gaps close over a few frames. Returns 1 if it wrote.
static int puppet_move(uint64_t obj, uint32_t off, const float cur[3], const float to[3], float yaw) {
    float dx = to[0] - cur[0], dy = to[1] - cur[1], dz = to[2] - cur[2], d2 = dx * dx + dy * dy + dz * dz;
    int moved = 0;
    if (d2 > 5.f * 5.f) {
        float step[3] = {to[0], to[1], to[2]};
        if (d2 < 600.f * 600.f) step[0] = cur[0] + dx * 0.5f, step[1] = cur[1] + dy * 0.5f, step[2] = cur[2] + dz * 0.5f;
        moved = mem_put((obj + off + 0xd0), step, 12);
    }
    if (yaw > -7.f && yaw < 7.f)
        mem_put((obj + off + 0x54), &yaw, 4);
    return moved;
}

// The stand-in is put exactly where the friend is, in every position the component keeps: its own movement (a dodge or
// a dash goes in its own direction here) would otherwise carry it hundreds of units away between two corrections.
static void puppet_place(uint64_t obj, uint32_t off, const float to[3], float yaw) {
    static const uint32_t copies[] = {0x20, 0x30, 0xd0, 0xf0, 0x100, 0x110};
    for (unsigned i = 0; i < sizeof copies / sizeof *copies; i++)
        mem_put((obj + off + copies[i]), to, 12);
    if (yaw > -7.f && yaw < 7.f)
        mem_put((obj + off + 0x54), &yaw, 4);
}

// Opt-in test, ACR_COOP_ROOTMOTION_TEST=1. While the stand-in plays the very motion the friend plays (a run, a dodge, a
// dash), the game's own movement for that motion is left alone and only a quarter of the gap is closed per call; it is
// put exactly on the friend (as before) when the motions differ or the gap is large.
static int rootmotion_enabled(void) {
    static int value = -1;
    if (value < 0) { const char *v = getenv("ACR_COOP_ROOTMOTION_TEST"); value = v && !strcmp(v, "1"); }
    return value;
}
static unsigned g_follow_soft, g_follow_hard, g_anim_restarts;
static int g_anim_mark;       // 1 while F9 is held (the tester marks a freeze he sees)
static float g_anim_ex[8];    // stand-in and own animation component, floats at +0x38..+0x44
static void puppet_follow(uint64_t obj, uint32_t off, const float to[3], float yaw) {
    float cur[3];
    uint32_t mine[2];
    if (!rootmotion_enabled() || !g_solo_stand_comp || !mem_get(obj + off + 0x20, cur, 12)) {
        puppet_place(obj, off, to, yaw);
        return;
    }
    float dx = to[0] - cur[0], dy = to[1] - cur[1], dz = to[2] - cur[2], d2 = dx * dx + dy * dy + dz * dz;
    int same = motion_current(g_solo_stand_comp, mine) && mine[0] == g_solo_remote_bank && mine[1] == g_solo_remote_motion;
    if (!same || !(d2 < 400.f * 400.f)) {   // also true for NaN
        g_follow_hard++;
        puppet_place(obj, off, to, yaw);
        return;
    }
    g_follow_soft++;
    float step[3] = {cur[0] + dx * 0.25f, cur[1] + dy * 0.25f, cur[2] + dz * 0.25f};
    puppet_place(obj, off, step, yaw);
}

// Opt-in recorder, ACR_COOP_ANIM_LOG=1: one line per position sample in coop-anim.csv (next to coop-watch.txt), to tell
// network jitter from the game moving the stand-in. At most 40000 lines.
static FILE *g_anim_csv;
static unsigned g_anim_rows;
static int anim_log_enabled(void) {
    static int value = -1;
    if (value < 0) { const char *v = getenv("ACR_COOP_ANIM_LOG"); value = v && !strcmp(v, "1"); }
    return value;
}
static void anim_log_row(uint64_t t, const float mine[3], const uint32_t my_mot[2], const float remote[3], uint64_t remote_ms,
                         const uint32_t theirs[2], int known, int stand, const float cur[3], const uint32_t st_mot[2], float stand_time,
                         float my_time, float stand_frame, float my_frame) {
    if (!anim_log_enabled() || g_anim_rows >= 40000) return;
    if (!g_anim_csv) {
        g_anim_csv = fopen("logs/coop-anim.csv", "w");
        if (!g_anim_csv) g_anim_csv = fopen("coop-anim.csv", "w");
        if (!g_anim_csv) { g_anim_rows = 40000; return; }
        fputs("ms,mine_x,mine_z,my_bank,my_motion,remote_x,remote_z,remote_age_ms,rx_packets,remote_bank,remote_motion,known,"
              "stand_x,stand_z,stand_bank,stand_motion,follow_soft,follow_hard,stand_time,my_time,restarts,stand_frame,my_frame,mark,s38,s3c,s40,s44,s_comp,m38,m3c,m40,m44\n", g_anim_csv);
    }
    fprintf(g_anim_csv, "%llu,%.1f,%.1f,%u,%u,%.1f,%.1f,%llu,%u,%u,%u,%d,%.1f,%.1f,%u,%u,%u,%u,%.0f,%.0f,%u,%.1f,%.1f,%d,%g,%g,%g,%g,%llx,%g,%g,%g,%g\n", (unsigned long long)t, mine[0],
            mine[2], my_mot[0], my_mot[1], remote[0], remote[2], (unsigned long long)(t - remote_ms), g_solo_rx_count, theirs[0],
            theirs[1], known, stand ? cur[0] : 0.f, stand ? cur[2] : 0.f, st_mot[0], st_mot[1], g_follow_soft, g_follow_hard, stand_time,
            my_time, g_anim_restarts, stand_frame, my_frame, g_anim_mark, g_anim_ex[0], g_anim_ex[1], g_anim_ex[2], g_anim_ex[3],
            (unsigned long long)g_solo_stand_comp, g_anim_ex[4], g_anim_ex[5], g_anim_ex[6], g_anim_ex[7]);
    if (++g_anim_rows % 60 == 0) fflush(g_anim_csv);
}

// One officer seen this frame: note it, decide who is in charge, and follow if it is the friend.
static void officer_track(uint64_t obj, uint16_t group, uint16_t unit, const float *mine, uint64_t t, OffEntry *out,
                          unsigned *count, int soldier, uint32_t hot) {
    Officer *o = NULL;
    for (int k = 0; k < OFFICERS && !o; k++)
        if (g_off[k].obj && g_off[k].group == group) o = &g_off[k];
    for (int k = 0; k < OFFICERS && !o; k++)
        if (!g_off[k].obj || t - g_off[k].seen_ms > 1000) o = &g_off[k], memset(o, 0, sizeof *o), o->my_flag = 1;
    if (!o) return;
    if (o->obj != obj) o->obj = obj, o->pos_off = component_offset(obj), o->motion_comp = motion_component(obj);
    o->group = group, o->seen_ms = t;
    float p[3];
    if (!entity_pos(obj, o->pos_off, p)) return;
    float dx = p[0] - mine[0], dz = p[2] - mine[2], dist = sqrtf(dx * dx + dz * dz), yaw = 0, since = 0;
    mem_get(obj + o->pos_off + 0x54, &yaw, 4);
    uint32_t mot[2] = {0, 0};
    motion_learn(motion_current(o->motion_comp, mot));
    if (o->motion_comp) mem_get(o->motion_comp + 0x34, &since, 4);
    if (*count < OFFICERS) {
        OffEntry e = {group, unit, {p[0], p[1], p[2]}, yaw, dist, since, mot[0], mot[1], o->my_flag, hot};
        out[(*count)++] = e;
    }
    // The host decides unless the guest is clearly closer (1500). Change only when that holds for half a second.
    int follow = 0;
    if (t - o->remote_ms < 500 && o->remote.unit == unit &&
        (soldier == 2 || o->remote.dist < (soldier ? 8000 : 4000)))   // 2: an ally, followed at any distance
        follow = g_role == COOP_GUEST ? o->remote.dist < dist + 1500 : o->remote.dist + 1500 <= dist;
    // soldiers: the guest follows the host everywhere, except those only its own player is hitting; at once
    if (soldier == 1 && t - o->remote_ms < 500 && o->remote.unit == unit)
        o->follow = follow = g_role == COOP_GUEST ? !(hot && !o->remote.hot) : (o->remote.hot && !hot);
    if (follow == o->follow) o->want_ms = 0;
    else if (!o->want_ms) o->want_ms = t;
    else if (t - o->want_ms > 500) {
        o->follow = follow, o->want_ms = 0;
        if (!soldier) rt_log("coop-solo: officer group %u: %s (you %.0f away, friend %.0f)", group / SD_SLOTS,
               follow ? "following the friend's game" : "yours to move", dist, o->remote.dist);
    }
    if (o->follow && t - o->remote_ms < 500) puppet_move(obj, o->pos_off, p, o->remote.pos, o->remote.yaw);
}
static void motion_log(uint32_t bank, uint32_t motion);
// Diagnostic (read only): the game's "remove health" method. When it is about to kill an officer, log who called it.
void coop_on_hp(Cpu *c) {
    if (beast_mission(NULL, NULL)) return;
    // a replayed hit lands like a finisher (lethal flag, 99999 damage): ordinary hits can leave an officer at 1
    if (g_replay_victim && c->x[0] == g_replay_victim + 8) {
        float lethal = 99999.0f;
        c->x[1] = 0;
        memcpy(&c->v[0], &lethal, 4);
    }
    uint32_t id = 0, max_id = 0, leader = ~0u;
    uint16_t group = 0;
    float hp = 0, max = 0, dmg;
    if (!g_solo_on || !mem_get(c->x[0] + 0x18, &id, 4) || !mem_get(0x7002779e3cull, &max_id, 4) || id >= max_id) return;
    uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8), rec = data + 0x176e70 + 0x6cull * id;
    if (!data || !mem_get(rec + 0xa, &group, 2) || group >= HP_GROUPS || !mem_get(rec + 0x44, &hp, 4) ||
        !mem_get(rec + 0x4c, &max, 4) || !(max >= 1000)) return;
    if (!mem_get(data + 0x17570 + 0x4b0ull * group + 0x44, &leader, 4) || leader != id) return;
    memcpy(&dmg, &c->v[0], 4);
    int kill = hp <= dmg + 1.5f;
    if (!kill) return;
    uint64_t fp = c->x[29], back[6] = {0};
    for (int i = 0; i < 6 && fp; i++) back[i] = mem_q(fp + 8), fp = mem_q(fp);
    rt_log("coop-kill: %s group %u id %u hp %.1f damage %.1f w1 %u status %llx lr %llx back %llx %llx %llx %llx %llx x19 %llx x20 %llx x21 %llx sp %llx",
           "KILL", group, id, hp, dmg, (unsigned)(c->x[1] & 0xff), (unsigned long long)c->x[0],
           (unsigned long long)c->x[30], (unsigned long long)back[0], (unsigned long long)back[1], (unsigned long long)back[2],
           (unsigned long long)back[3], (unsigned long long)back[4], (unsigned long long)c->x[19],
           (unsigned long long)c->x[20], (unsigned long long)c->x[21], (unsigned long long)c->sp);
}

// Health at 0 does not kill: only a processed hit does. f_70000273c0(hit) processes one hit; the hit object holds
// the victim (+0xa8, and its motion component at +0xb0) and the attacker (+0xc0). When the friend has killed an
// officer, the next hit by one of the heroes here is processed a second time with that officer (left at 1 health)
// as its victim, so the game kills it itself, with the kill counted.
#define HIT_BYTES 0x450
extern void f_70000273c0(Cpu *c);
static void replay_hit(Cpu *c, uint64_t hit, uint64_t victim) {
    uint64_t motion = motion_component(victim);
    uint64_t copy = (c->sp - 0x1000) & ~0xfull;
    if (!motion || !mem_get(hit, (void *)(uintptr_t)copy, HIT_BYTES)) return;
    memcpy((void *)(uintptr_t)(copy + 0xa8), &victim, 8);
    memcpy((void *)(uintptr_t)(copy + 0xb0), &motion, 8);
    Cpu saved = *c;
    c->sp = copy - 0x40;
    c->x[0] = copy;
    g_replay_victim = victim;
    f_70000273c0(c);
    g_replay_victim = 0;
    *c = saved;
}

void coop_on_hit(Cpu *c) {
    if (beast_mission(NULL, NULL)) return;
    if (g_replay_victim || !g_solo_on) return;
    if (g_my_obj && mem_q(c->x[0] + 0xc0) == g_my_obj) {
        uint64_t victim = mem_q(c->x[0] + 0xa8), data = mem_q(mem_q(0x700277ca80ull) + 8);
        uint32_t id = ~0u;
        uint16_t at[2];   // group, rank
        if (data && victim && mem_get(victim + 0x20, &id, 4) && id < 1024 &&
            mem_get(data + 0x176e70 + 0x6cull * id + 0xa, at, 4) && at[0] < HP_GROUPS && at[1] < SD_SLOTS)
            g_sd[at[0]][at[1]].mine_ms = now_ms();
    }
    int pending = g_doomed != 0;
    for (int i = 0; i < SD_DOOMED && !pending; i++) pending = g_sd_doomed[i] != 0;
    if (!pending) return;
    uint64_t hit = c->x[0], attacker = mem_q(hit + 0xc0);
    uint32_t type = ~0u;
    if (!attacker || !mem_get(attacker + ENT_CHARACTER, &type, 4) || type >= 100) return;
    uint64_t victim = (uint64_t)InterlockedExchange64(&g_doomed, 0);
    if (victim) {
        rt_log("coop-solo: replaying a hit of character %u on the officer the friend killed", type);
        replay_hit(c, hit, victim);
    }
    for (int i = 0; i < SD_DOOMED; i++) {
        uint32_t kind = 0;
        victim = (uint64_t)InterlockedExchange64(&g_sd_doomed[i], 0);
        if (!victim || victim == attacker || !mem_get(victim + ENT_CHARACTER, &kind, 4) || kind < 100 || kind >= 2000) continue;
        uint32_t id = ~0u;   // the object may have been reused since it was queued: its health must still be 0
        uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8);
        float hp = 1;
        if (!data || !mem_get(victim + 0x20, &id, 4) || id >= 1024 || mem_q(mem_q(0x700277ca68ull) + 0x138 + 8ull * id) != victim ||
            !mem_get(data + 0x176e70 + 0x6cull * id + 0x44, &hp, 4) || hp > 0) continue;
        static unsigned logged;
        if (logged < 40) logged++, rt_log("coop-solo: replaying a hit of character %u on a soldier the friend killed", type);
        if (kill_diag_enabled() && g_kill_diag_replayed++ < 300)
            rt_log("coop-kill-diag: attempting replay on soldier id=%u", id);
        replay_hit(c, hit, victim);
    }
}

static void weak_point(uint64_t at, uint16_t group, uint16_t unit, float hp, uint64_t t) {
    float v, want = 0;
    if (!mem_get(at, &v, 4) || !(v >= 0 && v < 1e7f)) return;
    lock();
    if (v > g_wp[group].seen + 0.5f) {          // damage done here
        g_wp[group].out = (WpEntry){group, unit, (uint16_t)(g_wp[group].out.seq + 1), 0, v};
        g_wp[group].out_ms = t;
    } else if (v < g_wp[group].seen - 0.5f) {   // broken or closed
        g_wp[group].hold = t + 1500;
        g_wp[group].out_ms = 0;
    }
    WpEntry in = g_wp[group].in;
    if (in.unit == unit && in.seq != g_wp[group].applied) {
        g_wp[group].applied = in.seq;
        if (t >= g_wp[group].hold && hp > 1 && in.value > v + 0.5f) want = in.value;
    }
    g_wp[group].seen = want > 0 ? want : v;
    unlock();
    if (want > 0) {
        static uint64_t logged;
        mem_put(at, &want, 4);
        if (t - logged > 1000) {
            logged = t;
            rt_log("coop-solo: officer group %u weak point %.0f -> %.0f (friend's damage)", group, v, want);
        }
    }
}

// One loaded soldier: record what was done to it here, apply what was done to it in the other game. Health at 0 does
// not kill by itself but the next hit does, so one killed by the friend also gets one of our hits replayed on it.
static void soldier_track(uint64_t obj, uint64_t rec, uint16_t group, uint16_t slot, uint16_t unit, float hp, float max,
                          uint64_t t, unsigned *doomed) {
    struct Soldier *k = &g_sd[group][slot];
    uint16_t now = hp > 0 ? (uint16_t)(hp + 0.999f) : 0, full = (uint16_t)(max + 0.5f);
    if (!full) return;
    lock();
    if (k->dead && hp >= max) {   // another soldier has taken this place
        k->dead = 0, k->imposed = 0, k->tries = 0;
        if (k->e.max) k->e.life++, k->e.hp = k->e.max, k->changed_ms = t;
    }
    if (hp > 0) k->alive = 1;
    int known = k->e.max == full && k->e.unit == unit;
    if (k->alive && now < full && (!known || now < k->e.hp)) {   // damage done here
        SdEntry e = {group, slot, unit, k->e.max ? k->e.life : 0, now, full};
        soldier_note(k, &e);
        k->changed_ms = t;
        known = k->e.max == full;
    }
    uint16_t want = known ? k->e.hp : full;
    unlock();
    if (now > want) {
        float v = want;
        mem_put((rec + 0x44), &v, 4);
        mem_put((rec + 0x48), &v, 4);
        if (!want) k->imposed = 1, k->tries = 0, k->asked_ms = t;
        static unsigned logged;
        if (logged < 60)
            logged++, rt_log("coop-solo: soldier %u/%u unit %u health %.0f -> %.0f (friend's damage)", group, slot, unit, hp, v);
        now = want;
    }
    if (!now && k->alive) k->dead = 1;
    // leave the stand-in's own hits a moment to do it, then replay one (twice at most)
    if (k->imposed && !now && k->tries < 2 && t - k->asked_ms > (k->tries ? 3000u : 600u) && *doomed < SD_DOOMED &&
        !g_sd_doomed[*doomed]) {
        InterlockedExchange64(&g_sd_doomed[(*doomed)++], (LONG64)obj);
        k->asked_ms = t, k->tries++;
        if (kill_diag_enabled() && g_kill_diag_queued++ < 300)
            rt_log("coop-kill-diag: queued death group=%u slot=%u unit=%u life=%u attempt=%u", group, slot, unit, k->e.life, k->tries);
    }
}

static void squads_send(uint64_t t) {
    static uint64_t sent;
    if (t - sent < 500) return;
    sent = t;
    char pk[sizeof(Hdr) + SQUADS_PER_PACKET * sizeof(SquadEntry)];
    lock();
    Hdr h = {MAGIC, g_squads_mission, 18, 0, 0};
    for (int i = 0; i < SQUADS && g_peer_known && h.base; i++) {
        if (g_squads[i].here) memcpy(pk + sizeof h + h.count++ * sizeof(SquadEntry), &g_squads[i].e, sizeof(SquadEntry));
        if (h.count == SQUADS_PER_PACKET || (i == SQUADS - 1 && h.count)) {
            memcpy(pk, &h, sizeof h);
            sendto(g_sock, pk, (int)(sizeof h + h.count * sizeof(SquadEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
            h.count = 0;
        }
    }
    unlock();
}

static void groups_send(uint64_t t) {
    static uint64_t sent;
    if (t - sent < 250) return;
    sent = t;
    uint64_t root = mem_q(0x700277ca80ull), data = mem_q(root + 8), info = mem_q(root);
    uint32_t mission = 0;
    uint8_t probe[4];
    if (!data || !info || !mem_get(info + 0x24, &mission, 4) || !mission || mission >= 1024 ||
        !mem_get(data + 0x17570, probe, 4) || !mem_get(data + 0x17570 + 0x4b0ull * (GROUPS - 1), probe, 4)) return;
    char pk[sizeof(Hdr) + GROUPS_PER_PACKET * sizeof(GroupEntry)];
    Hdr h = {MAGIC, mission, 19, 0, 0};
    lock();
    for (int g = 0; g < GROUPS && g_peer_known; g++) {
        const uint8_t *r = (const uint8_t *)(uintptr_t)(data + 0x17570 + 0x4b0ull * g);
        uint32_t max, alive;
        memcpy(&max, r + 0x34, 4), memcpy(&alive, r + 0x18, 4);
        uint32_t type = 0, squad = 0, camp = 0;
        memcpy(&type, r + 0x40, 4), memcpy(&squad, r + 0x28, 4);
        // a group of one is an officer when its squad is an enemy one (camp 1); allies and players are left alone
        if (max == 1 && type && squad < 245) mem_get(data + 0x2490 + 0x160ull * squad + 0x4c, &camp, 4);
        if ((max >= 2 && max <= 32) || camp == 1) {
            GroupEntry e = {(uint16_t)g, (uint16_t)max, alive, (uint16_t)squad, (uint16_t)type};
            memcpy(pk + sizeof h + h.count++ * sizeof e, &e, sizeof e);
        }
        if (h.count == GROUPS_PER_PACKET || (g == GROUPS - 1 && h.count)) {
            memcpy(pk, &h, sizeof h);
            sendto(g_sock, pk, (int)(sizeof h + h.count * sizeof(GroupEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
            h.count = 0;
        }
    }
    TakenEntry taken[SQUAD_SLOTS];
    h.stream = 20, h.count = 0;
    for (int k = 0; k < SQUAD_SLOTS && g_peer_known; k++) {
        uint32_t camp = 0, kind = 0, state = 0;
        uint64_t q = data + 0x2490 + 0x160ull * k;
        // an enemy outpost (camp 1, kind bits 0x200010) annihilated and closed by the game (state bits 4 and 0x20)
        if (mem_get(q + 0x4c, &camp, 4) && camp == 1 && mem_get(q + 0xbc, &kind, 4) && (kind & 0x200010) == 0x200010 &&
            mem_get(q + 0xc0, &state, 4) && (state & 0x24) == 0x24)
            taken[h.count++] = (TakenEntry){(uint16_t)k, 0, kind};
    }
    if (h.count) {
        char out[sizeof(Hdr) + sizeof taken];
        memcpy(out, &h, sizeof h), memcpy(out + sizeof h, taken, h.count * sizeof(TakenEntry));
        sendto(g_sock, out, (int)(sizeof h + h.count * sizeof(TakenEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
    }
    h.stream = 21, h.count = 0;
    char evs[sizeof(Hdr) + EVENTS_PER_PACKET * sizeof(EventEntry)];
    for (unsigned k = 0; k < g_ev_n && g_peer_known; k++) {
        if (g_ev[k].mine.count) memcpy(evs + sizeof h + h.count++ * sizeof(EventEntry), &g_ev[k].mine, sizeof(EventEntry));
        if (h.count == EVENTS_PER_PACKET || (k == g_ev_n - 1 && h.count)) {
            memcpy(evs, &h, sizeof h);
            sendto(g_sock, evs, (int)(sizeof h + h.count * sizeof(EventEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
            h.count = 0;
        }
    }
    unlock();
}

static void ko_send(uint64_t t) {   // each K.O. is repeated for two seconds, in case a packet is lost
    static uint64_t sent;
    static unsigned next;
    if (t - sent < 50) return;
    sent = t;
    char pk[sizeof(Hdr) + KO_PER_PACKET * sizeof(KoEntry)];
    Hdr h = {MAGIC, 0, 16, 0, 0};
    lock();
    for (unsigned n = 0; n < KO_RING && h.count < KO_PER_PACKET; n++) {
        next = (next + 1) % KO_RING;
        if (!g_ko_out[next].ms || t - g_ko_out[next].ms >= 2000) continue;
        KoEntry e = g_ko_out[next].e;
        uint16_t rank = e.slot, kind = e.unit;
        if (pair_out(e.group, &rank, &kind)) e.slot = rank, e.unit = kind;
        memcpy(pk + sizeof h + h.count++ * sizeof e, &e, sizeof e);
    }
    if (g_peer_known && h.count) {
        memcpy(pk, &h, sizeof h);
        sendto(g_sock, pk, (int)(sizeof h + h.count * sizeof(KoEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
    }
    unlock();
}

static void soldiers_send(uint64_t t) {
    static uint64_t sent;
    static unsigned next;
    if (t - sent < 50) return;
    sent = t;
    char pk[sizeof(Hdr) + SD_PER_PACKET * sizeof(SdEntry)];
    Hdr h = {MAGIC, 0, 12, 0, 0};
    lock();
    for (unsigned i = 0; i < g_sd_count && h.count < SD_PER_PACKET / 2; i++) {   // fresh damage first
        struct Soldier *k = &g_sd[g_sd_list[i] / SD_SLOTS][g_sd_list[i] % SD_SLOTS];
        SdEntry e = k->e;
        if (k->changed_ms && t - k->changed_ms < 1000 && pair_out(e.group, &e.slot, &e.unit))
            memcpy(pk + sizeof h + h.count++ * sizeof e, &e, sizeof e);
    }
    for (unsigned n = 0; n < g_sd_count && h.count < SD_PER_PACKET; n++) {   // then everything, in turn
        next = (next + 1) % g_sd_count;
        struct Soldier *k = &g_sd[g_sd_list[next] / SD_SLOTS][g_sd_list[next] % SD_SLOTS];
        SdEntry e = k->e;
        if (pair_out(e.group, &e.slot, &e.unit)) memcpy(pk + sizeof h + h.count++ * sizeof e, &e, sizeof e);
    }
    if (g_peer_known && h.count) {
        memcpy(pk, &h, sizeof h);
        sendto(g_sock, pk, (int)(sizeof h + h.count * sizeof(SdEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
    }
    unlock();
}

// Health is in the mission data, one 0x6c-byte record per entity id: unit +0x04, group +0x0a, current health +0x44 (+0x48 trails it), maximum +0x4c. A group's leader id is at group + 0x44.
static void officers_frame(const uint64_t *table, uint64_t t, const float *mine) {
    static uint64_t checked, sent, logged;
    OffEntry seen[OFFICERS];
    unsigned count = 0;
    if (t - checked < 16) return;
    checked = t;
    uint64_t root = mem_q(0x700277ca80ull), info = mem_q(root), data = mem_q(root + 8);
    uint32_t mission = 0, max_id = 0;
    if (!data || !info || !mem_get(info + 0x24, &mission, 4) || !mem_get(0x7002779e3cull, &max_id, 4)) return;
    if (mission != g_hp_mission) {
        lock();
        memset(g_hp, 0, sizeof g_hp);
        memset(g_hp_leader, 0, sizeof g_hp_leader);
        memset(g_hp_renewed, 0, sizeof g_hp_renewed);
        g_hp_mission = mission;
        soldiers_forget();
        unlock();
        memset(g_hp_alive, 0, sizeof g_hp_alive);
    }
    unsigned doomed = 0, allies = 0;
    uint16_t ally[8][3];   // id, key, unit
    static struct { uint64_t obj; uint32_t off; } where[1024];
    static struct CloseBy { float d; uint16_t id, key, unit, hot; } close_by[1024];
    unsigned nearby = 0;
    static Standing standing[1024];
    unsigned stand_count = 0;
    float theirs[3];
    lock();
    int have_friend = g_solo_have_remote && t - g_solo_remote_ms < 1000;
    memcpy(theirs, g_solo_remote, sizeof theirs);
    unlock();
    for (uint32_t id = 0; id < 1024 && id <= max_id; id++) {
        uint8_t r[0x6c];
        uint32_t ch = 0, unit, leader = ~0u;
        uint16_t group;
        float hp, max;
        if (!table[id] || !mem_get(table[id] + ENT_CHARACTER, &ch, 4) || ch >= 2000) continue;
        if (ch < 100) {   // an ally hero: neither the one played here nor the one standing in for the friend
            uint8_t a[0x6c];
            uint32_t a_id, a_unit;
            uint16_t at[2];
            float a_hp;
            if (allies >= 8 || table[id] == g_my_obj || table[id] == g_solo_stand_obj ||
                !mem_get(data + 0x176e70 + 0x6cull * id, a, sizeof a)) continue;
            memcpy(&a_id, a, 4), memcpy(&a_unit, a + 4, 4), memcpy(at, a + 0xa, 4), memcpy(&a_hp, a + 0x44, 4);
            if (a_id != id || a_unit > 0xffff || at[0] >= HP_GROUPS || at[1] >= SD_SLOTS || !(a_hp > 0)) continue;
            ally[allies][0] = (uint16_t)id, ally[allies][1] = (uint16_t)(at[0] * SD_SLOTS + at[1]);
            ally[allies++][2] = (uint16_t)a_unit;
            continue;
        }
        uint64_t rec = data + 0x176e70 + 0x6cull * id;
        if (!mem_get(rec, r, sizeof r)) continue;
        memcpy(&unit, r + 4, 4), memcpy(&group, r + 0xa, 2);
        memcpy(&hp, r + 0x44, 4), memcpy(&max, r + 0x4c, 4);
        uint16_t slot;
        uint32_t own;
        memcpy(&own, r, 4), memcpy(&slot, r + 0xc, 2);
        if (own == id && unit <= 0xffff && group < HP_GROUPS && slot < SD_SLOTS && max > 0 && max < 1000 && hp <= max)
        {
            soldier_track(table[id], rec, group, slot, (uint16_t)unit, hp, max, t, &doomed);
            float now_hp = 0, p[3];
            if (where[id].obj != table[id] || !where[id].off) where[id].obj = table[id], where[id].off = component_offset(table[id]);
            if (mem_get(rec + 0x44, &now_hp, 4) && now_hp > 0 && entity_pos(table[id], where[id].off, p)) {
                if (stand_count < 1024) standing[stand_count++] = (Standing){group, slot, (uint16_t)unit, p[0], p[2]};
                float dx = p[0] - mine[0], dz = p[2] - mine[2], d = dx * dx + dz * dz;
                if (have_friend) {
                    float fx = p[0] - theirs[0], fz = p[2] - theirs[2], f = fx * fx + fz * fz;
                    if (f < d) d = f;
                }
                if (d < 8000.f * 8000.f)
                    close_by[nearby++] = (struct CloseBy){d, (uint16_t)id, (uint16_t)(group * SD_SLOTS + slot), (uint16_t)unit,
                                                   t - g_sd[group][slot].mine_ms < 1500};
            }
        }
        // officers and bosses: a group leader with a large health bar (soldiers have 100 to 300)
        if (unit > 0xffff || group >= HP_GROUPS || !(max >= 1000 && max < 1e7f) || !(hp <= max)) continue;
        if (!mem_get(data + 0x17570 + 0x4b0ull * group + 0x44, &leader, 4) || leader != id) continue;
        officer_track(table[id], (uint16_t)(group * SD_SLOTS + (slot < SD_SLOTS ? slot : 0)), (uint16_t)unit, mine, t, seen, &count, 0, 0);
        weak_point(data + 0x17570 + 0x4b0ull * group + 0x60, group, (uint16_t)unit, hp, t);
        int renewed = (g_hp_leader[group] && g_hp_leader[group] != id + 1) ||
                      (g_hp_alive[group] && g_hp_seen[group] <= 0 && hp > 0 && hp >= max - 0.5f);
        g_hp_leader[group] = id + 1;
        if (renewed) {
            lock();
            memset(&g_hp[group], 0, sizeof g_hp[group]);
            memset(&g_wp[group], 0, sizeof g_wp[group]);
            g_hp_renewed[group] = 1;
            unlock();
            g_hp_alive[group] = 0, g_hp_seen[group] = hp;
            static unsigned renew_logged;
            if (renew_logged < 200) renew_logged++, rt_log("coop-solo: officer group %u has a new officer (unit %u): its health starts over", group, unit);
        }
        lock();
        HpEntry *k = &g_hp[group];
        if (hp >= max && g_hp_seen[group] > 0 && g_hp_seen[group] < 0.9f * max) {
            rt_log("coop-solo: officer group %u is whole again: forgetting the damage", group);
            memset(g_hp, 0, sizeof g_hp);
            memset(g_hp_alive, 0, sizeof g_hp_alive);
            memset(g_hp_seen, 0, sizeof g_hp_seen);
            memset(g_wp, 0, sizeof g_wp);
        }
        g_hp_seen[group] = hp;
        int known = k->max == max && k->unit == unit;
        if (hp > 0) g_hp_alive[group] = 1;
        if (g_hp_alive[group] && hp < max && (!known || hp < k->hp - 0.5f)) {   // damage done here
            k->group = group, k->unit = (uint16_t)unit, k->max = max, k->hp = hp > 0 ? hp : 0;
            known = 1;
        }
        float want = known ? (k->hp > 1 ? k->hp : 1) : max;   // never write 0: the last hit stays local
        unlock();
        // dead for the friend, standing here: replay a hit on it (again every 0.7 s while it survives)
        if (known && want <= 1 && hp > 0 && hp <= 1.5f) {
            static uint64_t asked;
            lock();
            int dead = g_hp[group].hp <= 0;
            unlock();
            if (dead && t - asked > 700) asked = t, InterlockedExchange64(&g_doomed, (LONG64)table[id]);
        }
        if (hp > want + 0.5f) {
            mem_put((rec + 0x44), &want, 4);
            mem_put((rec + 0x48), &want, 4);
            g_hp_seen[group] = want;
            if (t - logged > 1000) {
                logged = t;
                rt_log("coop-solo: officer group %u unit %u health %.0f -> %.0f of %.0f (friend's damage)", group, unit, hp, want, max);
            }
        }
    }
    if (g_role == COOP_GUEST) {
        lock();
        if (0) pairs_update(standing, stand_count, t);   // ranks are the same on both sides
        unlock();
    } else {
        static uint64_t roster_sent;
        if (t - roster_sent >= 150) {
            roster_sent = t;
            for (unsigned from = 0; from < stand_count; from += ROSTER_PER_PACKET) {
                char pk[sizeof(Hdr) + ROSTER_PER_PACKET * sizeof(RosterEntry)];
                unsigned some = stand_count - from < ROSTER_PER_PACKET ? stand_count - from : ROSTER_PER_PACKET;
                Hdr rh = {MAGIC, 0, 17, (uint8_t)some, 0};
                memcpy(pk, &rh, sizeof rh);
                for (unsigned i = 0; i < some; i++) {
                    const Standing *m = &standing[from + i];
                    RosterEntry e = {m->group, m->rank, m->unit, 0, m->x, m->z};
                    memcpy(pk + sizeof rh + i * sizeof e, &e, sizeof e);
                }
                lock();
                if (g_peer_known)
                    sendto(g_sock, pk, (int)(sizeof rh + some * sizeof(RosterEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
                unlock();
            }
        }
    }
    soldiers_send(t);
    ko_send(t);
    squads_send(t);
    groups_send(t);
    for (unsigned n = 0; n < allies; n++)
        officer_track(table[ally[n][0]], ally[n][1], ally[n][2], mine, t, seen, &count, 2, 0);
    for (unsigned n = 0; n < nearby && n < FOLLOWED_SOLDIERS; n++) {   // the closest ones
        unsigned best = n;
        for (unsigned i = n + 1; i < nearby; i++)
            if (close_by[i].d < close_by[best].d) best = i;
        struct CloseBy e = close_by[best];
        close_by[best] = close_by[n];
        officer_track(table[e.id], e.key, e.unit, mine, t, seen, &count, 1, e.hot);
    }
    for (int k = 0; k < OFFICERS; k++)
        if (g_off[k].seen_ms != t) g_off[k].follow = 0;   // not seen this time: let go of it
    static uint64_t moved;
    int send_moves = t - moved >= 32;
    if (send_moves) {
        moved = t;
        unsigned kept = 0;
        lock();
        for (unsigned i = 0; i < count; i++) {
            OffEntry e = seen[i];
            uint16_t rank = e.group % SD_SLOTS, kind = e.unit, group = e.group / SD_SLOTS;
            if (!pair_out(group, &rank, &e.unit)) continue;
            e.group = (uint16_t)(group * SD_SLOTS + rank);
            if (e.unit != kind) e.bank = 0, e.motion = 0;
            seen[kept++] = e;
        }
        unlock();
        count = kept;
    }
    for (unsigned from = 0; send_moves && from < count; from += OFF_PER_PACKET) {
        char op[sizeof(Hdr) + OFF_PER_PACKET * sizeof(OffEntry)];
        unsigned some = count - from < OFF_PER_PACKET ? count - from : OFF_PER_PACKET;
        Hdr oh = {MAGIC, 0, 9, (uint8_t)some, 0};
        memcpy(op, &oh, sizeof oh);
        memcpy(op + sizeof oh, seen + from, some * sizeof(OffEntry));
        lock();
        if (g_peer_known)
            sendto(g_sock, op, (int)(sizeof oh + some * sizeof(OffEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        unlock();
    }
    {
        char wp[sizeof(Hdr) + WP_PER_PACKET * sizeof(WpEntry)];
        Hdr wh = {MAGIC, 0, 10, 0, 0};
        lock();
        for (unsigned g = 0; g < HP_GROUPS && wh.count < WP_PER_PACKET; g++)
            if (g_wp[g].out_ms && t - g_wp[g].out_ms < 600)
                memcpy(wp + sizeof wh + wh.count++ * sizeof(WpEntry), &g_wp[g].out, sizeof(WpEntry));
        if (g_peer_known && wh.count) {
            memcpy(wp, &wh, sizeof wh);
            sendto(g_sock, wp, (int)(sizeof wh + wh.count * sizeof(WpEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        }
        unlock();
    }
    if (t - sent < 100) return;
    sent = t;
    char pk[sizeof(Hdr) + 4 + HP_PER_PACKET * sizeof(HpEntry)];
    Hdr h = {MAGIC, 0, 8, 0, 0};
    lock();
    static unsigned next;   // round robin when there are more than one packet holds
    for (unsigned n = 0; n < HP_GROUPS && h.count < HP_PER_PACKET; n++, next = (next + 1) % HP_GROUPS)
        if (g_hp[next].max > 0) memcpy(pk + sizeof h + 4 + h.count++ * sizeof(HpEntry), &g_hp[next], sizeof(HpEntry));
    if (g_peer_known) {
        uint32_t age = (uint32_t)(t - g_run_start);
        memcpy(pk, &h, sizeof h);
        memcpy(pk + sizeof h, &age, 4);
        sendto(g_sock, pk, (int)(sizeof h + 4 + h.count * sizeof(HpEntry)), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
    }
    unlock();
}

// The character chosen for the next mission: the first of the party's four slots (0: not readable).
static uint32_t party_unit(void) {
    uint64_t entry = mem_q(mem_q(mem_q(0x700277ca50ull) + 0x10) + 0x2b * 8), x = mem_q(entry + 8);
    uint64_t party = mem_q(x + 0x10) ? mem_q(mem_q(x + 8)) : 0;
    uint8_t unit = 0;
    return party && mem_get(party + 0x9d8, &unit, 1) && unit < 40 ? unit : 0;
}

// What each character wears is in the save: 32 bytes per unit, 0x1520 before the party, head/body/legs at +0x16.
static uint64_t gear_at(uint32_t unit) {
    uint64_t entry = mem_q(mem_q(mem_q(0x700277ca50ull) + 0x10) + 0x2b * 8), x = mem_q(entry + 8);
    uint64_t party = mem_q(x + 0x10) ? mem_q(mem_q(x + 8)) : 0;
    return party && unit >= 1 && unit < 40 ? party - 0x1520 + 0x20ull * unit + 0x16 : 0;
}

// Weapons are rows of the save's weapon table, 71 per character; a unit's record holds the equipped one's number
// 2 bytes before the armour. A row's type is at +0x10 (0: empty), level-1 at +0x14, seals further on.
static uint64_t weapon_row(uint32_t unit, uint32_t slot) {
    uint64_t entry = mem_q(mem_q(mem_q(0x700277ca50ull) + 0x10) + 0x27 * 8), x = mem_q(entry + 8);
    uint64_t row = (uint64_t)(unit - 1) * WEAPON_SLOTS + slot;
    return unit >= 1 && unit <= 30 && slot < WEAPON_SLOTS && row < mem_q(x + 0x10) ? mem_q(mem_q(x + 8) + row * 8) : 0;
}

static uint16_t row_type(const uint8_t *row) { return (uint16_t)(row[0x10] | row[0x11] << 8); }

// The equipped weapon of a unit of this save (0: not readable).
static int weapon_of(uint32_t unit, uint8_t out[WEAPON_ROW]) {
    uint64_t at = gear_at(unit);
    uint16_t index = 0;
    if (!at || !mem_get(at - 2, &index, 2)) return 0;
    uint64_t row = weapon_row(unit, index);
    return row && mem_get(row, out, WEAPON_ROW) && row_type(out);
}

// The battle builds the friend's character from this save. Their armour and weapon are lent to that character while the
// mission loads, then given back. The weapon goes in an empty row, never over one of this save's weapons.
static void gear_restore(void) {
    uint8_t now[WEAPON_ROW];
    uint16_t index = 0;
    if (!g_gear.unit) return;
    // only where the lent bytes are still there (another save may have been loaded meanwhile)
    if (gear_at(g_gear.unit) == g_gear.at) {
        if (mem_get(g_gear.at, now, 3) && !memcmp(now, g_gear.lent, 3)) mem_put(g_gear.at, g_gear.was, 3);
        uint64_t row = g_gear.slot >= 0 ? weapon_row(g_gear.unit, (uint32_t)g_gear.slot) : 0;
        if (row) {
            if (mem_get(g_gear.at - 2, &index, 2) && index == g_gear.slot) mem_put(g_gear.at - 2, &g_gear.index, 2);
            if (mem_get(row, now, WEAPON_ROW) && row_type(now) == row_type(g_gear.row)) {
                memset(now, 0, WEAPON_ROW);
                mem_put(row, now, WEAPON_ROW);
            }
        }
        rt_log("coop-gear: unit %u has its own equipment back", (unsigned)g_gear.unit);
    }
    g_gear.unit = 0;
}

static void gear_lend(uint32_t unit) {
    gear_restore();
    uint64_t at = gear_at(unit);
    // what the friend wears on that hero: the one chosen on the map, else the one played at the moment
    const uint8_t *gear = unit == g_friend_gear_unit ? g_friend_gear : unit == g_friend_cur_unit ? g_friend_cur_gear : NULL;
    const uint8_t *weapon = unit == g_friend_gear_unit ? g_friend_weapon : g_friend_cur_weapon;
    if (!at || !gear || !mem_get(at, g_gear.was, 3) || !mem_get(at - 2, &g_gear.index, 2)) return;
    memcpy(g_gear.lent, gear, 3);
    g_gear.unit = unit, g_gear.at = at, g_gear.since = now_ms(), g_gear.setup = 0, g_gear.slot = -1;
    mem_put(at, g_gear.lent, 3);
    uint8_t mine[WEAPON_ROW];
    if (row_type(weapon) && weapon_of(unit, mine) && memcmp(mine + 0xc, weapon + 0xc, WEAPON_ROW - 0xc))
        for (uint32_t slot = 0; slot < WEAPON_SLOTS; slot++) {
            uint64_t row = weapon_row(unit, slot);
            uint8_t there[WEAPON_ROW];
            if (!row || !mem_get(row, there, WEAPON_ROW) || row_type(there)) continue;
            memcpy(g_gear.row, there, 0xc);   // the first bytes stay this save's
            memcpy(g_gear.row + 0xc, weapon + 0xc, WEAPON_ROW - 0xc);
            uint16_t index = (uint16_t)slot;
            mem_put(row, g_gear.row, WEAPON_ROW);
            mem_put(at - 2, &index, 2);
            g_gear.slot = (int)slot;
            break;
        }
    rt_log("coop-gear: unit %u wears the friend's armour %u/%u/%u (own: %u/%u/%u), weapon type %u in row %d", (unsigned)unit,
           g_gear.lent[0], g_gear.lent[1], g_gear.lent[2], g_gear.was[0], g_gear.was[1], g_gear.was[2],
           (unsigned)row_type(weapon), g_gear.slot);
}

// Given back once the friend's body has been on the field for a while, or if the mission never got there.
static void gear_tick(void) {
    if (!g_gear.unit) return;
    uint64_t t = now_ms();
    int there = g_gear.setup && g_solo_stand_obj && mem_q(g_solo_stand_obj) == g_solo_stand_vt;
    if (coop_net_role() == COOP_OFF || (there && t - g_gear.setup > 10000) || t - g_gear.since > 120000) gear_restore();
}

// The game reserves the heroes' places from the mission's own limit (battle table +0x46) before the battle setup below,
// so while solo co-op is linked every one-character mission is opened to two; g_opened remembers which, to put it back.
static uint8_t g_opened[400];
static void open_missions(int open) {
    uint64_t table = mem_q(mem_q(mem_q(mem_q(0x700277ca38ull) + 0x10) + 0xb9 * 8) + 0x30);
    int n = 0;
    for (int m = 1; table && m < 400; m++) {
        uint64_t a = table + (uint64_t)m * 0x68 + 0x46;
        uint8_t most = 0;
        if (!mem_get(a, &most, 1)) return;
        if (open && most == 1 && !(beast_enabled() && beast_spec((uint32_t)m, NULL))) *(volatile uint8_t *)(uintptr_t)a = 2, g_opened[m] = 1, n++;
        else if (!open && g_opened[m] && most == 2) *(volatile uint8_t *)(uintptr_t)a = 1, g_opened[m] = 0, n++;
    }
    if (n) rt_log("coop-solo: %s %d one-character missions", open ? "opened" : "closed", n);
}

// A mission played alone gets a second hero, the friend's character. This holds for the one-character missions (opened to
// two above) and for those that already take more heroes (the battle of Hyrule Field, mission 1, takes two): played
// alone, they do not put the friend's character on the field either. The game builds the heroes from what it notes
// when the mission starts: the map's selection (before f_70006d1460) and the mission record that function fills from it
// (after). Both hooks are around the call in f_7000865eb0, patched in the generated C, on the game's thread. The second
// hero is only created when the game believes two people play.
// Experimental: retain the real one-player setup while adding the friend's hero to the party.
// Enabled by default; ACR_COOP_TRUE_SOLO_TEST=0 restores the previous two-player path.
static int true_solo_experiment(void) {
    const char *v = getenv("ACR_COOP_TRUE_SOLO_TEST");
    return !v || strcmp(v, "0") != 0;
}
static uint32_t g_second;   // the unit being added, 0: none
static int g_true_solo_spawn_attempted;
static volatile int g_stand_squad_forget;
static uint64_t g_true_solo_spawn_ms;

void coop_before_mission_record(Cpu *c) {
    (void)c;
    g_borrow = 0, g_second = 0;
    gear_restore();
    if (!g_solo_on || !g_live || g_synced) return;
    uint64_t e = mem_q(mem_q(mem_q(0x700277ca28ull) + 0x50) + 3 * 8);
    uint64_t sel = mem_q(e + 0x10) ? mem_q(mem_q(e + 8)) : 0;
    uint32_t r[5];   // mission, four units
    uint8_t players = 0;
    if (!sel || !mem_get(sel, r, sizeof r) || !mem_get(sel + 0x14, &players, 1)) return;
    uint32_t mission = r[0];
    if (beast_enabled() && beast_spec(mission, NULL)) return;
    static uint32_t borrowed_mission;   // a retry keeps the selection as it was left here
    if (mission >= 400 || (players != 1 && mission != borrowed_mission)) return;
    uint32_t mine = r[1];
    uint64_t battle = mem_q(mem_q(mem_q(mem_q(0x700277ca38ull) + 0x10) + 0xb9 * 8) + 0x30) + (uint64_t)mission * 0x68;
    uint8_t most = 0;
    if (!mem_get(battle + 0x46, &most, 1) || most < 2) return;
    uint8_t flags = 0, forced = 0;   // some missions impose the character
    if (mem_get(battle + 0x5f, &flags, 1) && (flags & 1) && mem_get(battle + 0x47, &forced, 1) && forced) mine = forced;
    uint32_t second = g_friend_unit, chosen = party_unit();
    uint32_t spare[6] = {chosen, r[2], r[3], r[4], 1, 2};   // same character on both sides: any other one
    for (int i = 0; i < 6 && (!second || second == mine); i++) second = spare[i];
    if (!second || second == mine) return;
    volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)sel;
    for (int slot = 3; slot < 5; slot++)   // no character twice
        if (r[slot] == second) w[slot] = r[2];
    w[2] = second;
    if (!true_solo_experiment()) *(volatile uint8_t *)(uintptr_t)(sel + 0x14) = 2;
    uint64_t pe = mem_q(mem_q(mem_q(0x700277ca50ull) + 0x10) + 0x2b * 8), x = mem_q(pe + 8);
    uint64_t party = mem_q(x + 0x10) ? mem_q(mem_q(x + 8)) : 0;
    uint8_t team[4];
    if (party && mem_get(party + 0x9d8, team, 4) && team[1] != second) {   // swap it into the second place
        volatile uint8_t *t = (volatile uint8_t *)(uintptr_t)(party + 0x9d8);
        for (int slot = 2; slot < 4; slot++)
            if (team[slot] == second) t[slot] = team[1];
        t[1] = (uint8_t)second;
    }
    g_borrow = 1, g_second = second, borrowed_mission = mission;
    // The hero the friend chose gets their equipment when it is in this party and is not the one played here. (Before,
    // only the added hero was dressed: when both chose Link, the friend's Link wore this save's outfit.)
    uint32_t dress = 0;
    for (int slot = 2; slot < 5 && !dress; slot++)
        if (w[slot] == g_friend_unit && g_friend_unit != mine) dress = g_friend_unit;
    gear_lend(dress ? dress : second);
    if (true_solo_experiment()) rt_log("coop-solo: EXPERIMENT real single-player setup");
    rt_log("coop-solo: mission %u (%s): adding unit %u beside unit %u (friend chose %u)", (unsigned)mission,
           g_opened[mission] ? "one character" : "several characters",
           (unsigned)second, (unsigned)mine, (unsigned)g_friend_unit);
}

void coop_after_mission_record(Cpu *c) {
    (void)c;
    uint64_t info = mem_q(mem_q(0x700277ca80ull));
    if (!g_borrow || !info) return;
    volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)info;
    w[0x30 / 4] = true_solo_experiment() ? 1 : 2;
    w[0x34 / 4] = 2;
    w[0x3c / 4] = g_second;
}

// Log only (f_7000758400): what the battle setup was given.
void coop_on_battle_setup(Cpu *c) {
    g_true_solo_spawn_attempted = 0;
    g_true_solo_spawn_ms = 0;
    g_gear.setup = now_ms();
    lock();
    ally_smoothing_reset(&g_ally_smoothing);
    g_stand_squad_forget = 1;
    g_ev_n = 0;   // a new battle: its events start over
    g_solo_stand_obj = 0, g_solo_stand_comp = 0, g_solo_my_comp = 0;
    g_bomb_puppet = 0, g_bomb_mine = 0;
    memset(g_off, 0, sizeof g_off);
    unlock();
    (void)c;
    uint64_t info = mem_q(mem_q(0x700277ca80ull));
    uint32_t r[8];
    if (g_solo_on && info && mem_get(info + 0x28, r, sizeof r))
        rt_log("coop-solo: battle setup: players %u, most %u, units %u %u %u %u", (unsigned)r[2], (unsigned)r[3],
               (unsigned)r[4], (unsigned)r[5], (unsigned)r[6], (unsigned)r[7]);
}

// The borrowed second hero makes the game split the screen: keep the camera system on one full view.
static void one_view(void) {
    uint64_t cam = mem_q(0x700277ca70ull);
    uint8_t second = 0;
    if (true_solo_experiment() || !g_borrow || !cam || !mem_get(cam + 0x1f6c, &second, 1)) return;
    if (second == 1) {
        *(volatile uint8_t *)(uintptr_t)(cam + 0x1f6c) = 0;
        *(volatile uint8_t *)(uintptr_t)(cam + 0x330) = 1;
        rt_log("coop-solo: back to one full screen");
    }
    // The friend's name tag: give the camera the full screen's shape (the split's was 32:9) so the tag follows its
    // hero's head. It stays a little stretched: +0x31c (view height, 540) is left alone, 1080 puts the tag at the feet.
    float aspect = 0, height = 0;
    if (mem_get(cam + 0x17c, &aspect, 4) && aspect > 3.5f && aspect < 3.6f)
        *(volatile float *)(uintptr_t)(cam + 0x17c) = 16.0f / 9.0f;
    if (mem_get(cam + 0x368, &height, 4) && height == 540.0f) *(volatile float *)(uintptr_t)(cam + 0x368) = 1080.0f;
}

// The one who plays Zelda sends where the bomb is; the other game moves its own copy there.
static void bomb_frame(const uint64_t *table, uint64_t t, uint32_t my_char, uint32_t their_char) {
    uint64_t puppet = 0, steered = 0;
    if (my_char == their_char || (my_char != ZELDA && their_char != ZELDA)) {
        g_bomb_puppet = 0, g_bomb_mine = 0;
        return;
    }
    for (int id = 0; id < 1024; id++) {
        uint32_t kind = 0;
        if (!table[id] || mem_q(table[id]) != GADGET_CLASS || !mem_get(table[id] + ENT_CHARACTER, &kind, 4) || kind != KIND_BOMB)
            continue;
        uint32_t off = component_offset(table[id]);
        BombPos mine = {{0, 0, 0}, 0, 0, 0, 0, 0}, theirs;
        if (!entity_pos(table[id], off, mine.pos)) continue;
        mem_get(table[id] + off + 0x54, &mine.yaw, 4);
        uint64_t comp = table[id] + BOMB_MOTION_AT;
        if (mem_q(comp) == BOMB_MOTION_CLASS) {
            uint32_t mot[2] = {0, 0};
            motion_learn(motion_current(comp, mot));
            mine.bank = mot[0], mine.motion = mot[1], mine.flag = g_bomb_flag;
            mem_get(comp + 0x34, &mine.since, 4);
            if (my_char == ZELDA) steered = comp; else puppet = comp;
        }
        lock();
        if (my_char == ZELDA) {
            if (g_peer_known) {
                char pk[sizeof(Hdr) + sizeof(BombPos)];
                Hdr h = {MAGIC, 0, 13, 0, 0};
                memcpy(pk, &h, sizeof h), memcpy(pk + sizeof h, &mine, sizeof mine);
                sendto(g_sock, pk, sizeof pk, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
            }
            unlock();
        } else {
            theirs = g_bomb_in;
            int fresh = g_bomb_ms && t - g_bomb_ms < 300;
            unlock();
            if (fresh) puppet_move(table[id], off, mine.pos, theirs.pos, theirs.yaw);
        }
        g_bomb_puppet = puppet, g_bomb_mine = steered;
        static uint64_t logged;
        if (t - logged > 2000)
            logged = t, rt_log("coop-solo: bomb %d at %.0f %.0f %.0f (%s)", id, mine.pos[0], mine.pos[1], mine.pos[2],
                               my_char == ZELDA ? "yours" : "the friend's");
        return;
    }
    g_bomb_puppet = 0, g_bomb_mine = 0;
}

// Room of a label. The game's text sits in a heap block: a mark (0x28) 16 bytes before the text, the block's header
// 32 bytes before it, and the next block's header points back to this one. Names have 16 or 32 bytes ("^00Link" has 16):
// writing more than that overwrites the next header and the game crashes in its allocator later.
static unsigned label_room(uint64_t at) {
    uint32_t mark = 0;
    uint64_t back = 0;
    if (!mem_get(at - 16, &mark, 4) || mark != 0x28) return 0;
    for (unsigned room = 16; room <= 64; room += 16)
        if (mem_get(at + room, &back, 8) && back == at - 32) return room > 32 ? 32 : room;
    return 0;   // not sure: leave it alone
}

static void labels_restore(void) {
    for (int i = 0; i < 8; i++) {
        wchar_t seen[16];
        unsigned n = g_labels[i].bytes;
        if (g_labels[i].at && label_room(g_labels[i].at) == n && mem_get(g_labels[i].at, seen, n) &&
            !memcmp(seen, g_labels[i].now, n))
            memcpy((void *)(uintptr_t)g_labels[i].at, g_labels[i].was, n);
        g_labels[i].at = 0;
    }
}

// The game gives an ally a body according to the position of its squad (group record +0), not of the body we move. Left
// where the ally's AI last was, that position stays far away: once the body is removed it only comes back if you walk
// there. So the friend's squad goes where the friend is.
static struct { uint32_t group, character, chosen; } g_stand_squad;
static int ko_my_unit(uint32_t *id);

static void stand_squad_follow(uint32_t want, uint32_t their_char, const float pos[3]) {
    uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8);
    if (!data) return;
    uint64_t records = data + 0x176e70, groups = data + 0x17570;
    if (g_stand_squad_forget) g_stand_squad_forget = 0, g_stand_squad.group = 0, g_stand_squad.character = 0, g_stand_squad.chosen = 0;
    if (!g_stand_squad.chosen) g_stand_squad.chosen = their_char;   // the unit chosen on the map is this one
    uint32_t id = ~0u, own = ~0u, unit = 0, max = 0, kind = 0, me = 0, alive = 0;
    uint16_t group = 0, mine = 0;
    if (!ko_my_unit(&me) || !mem_get(records + 0x6cull * me + 0xa, &mine, 2)) return;
    // learn the squad from the body, while there is one (a hero's squad has one member, of that unit)
    if (g_solo_stand_obj && mem_get(g_solo_stand_obj + 0x20, &id, 4) && id < 1024 &&
        mem_get(records + 0x6cull * id, &own, 4) && own == id && mem_get(records + 0x6cull * id + 4, &unit, 4) &&
        unit && unit < 40 && mem_get(records + 0x6cull * id + 0xa, &group, 2) && group < GROUPS && group != mine &&
        mem_get(groups + 0x4b0ull * group + 0x34, &max, 4) && max == 1 &&
        mem_get(groups + 0x4b0ull * group + 0x40, &kind, 4) && kind == unit)
        g_stand_squad.group = group, g_stand_squad.character = want;
    uint32_t g = g_stand_squad.character == want ? g_stand_squad.group : 0;
    // no body seen yet: the squad of the unit the friend chose
    for (uint32_t i = 0; !g && i < GROUPS && want == their_char && their_char == g_stand_squad.chosen && g_friend_unit; i++)
        if (i != mine && mem_get(groups + 0x4b0ull * i + 0x34, &max, 4) && max == 1 &&
            mem_get(groups + 0x4b0ull * i + 0x40, &kind, 4) && kind == g_friend_unit &&
            mem_get(groups + 0x4b0ull * i + 0x18, &alive, 4) && (alive & 1))
            g = i;
    if (!g || g == mine || !mem_get(groups + 0x4b0ull * g + 0x18, &alive, 4) || !(alive & 1)) return;
    mem_put(groups + 0x4b0ull * g, pos, 12);
}

// Once a second: put the friend's name on the label of the character they play, give the former one its name back.
static void labels_frame(uint64_t t) {
    static uint64_t last;
    static wchar_t name[16], nick[NICK_UNITS + 1], chunk[0x10000 / 2 + 16];
    if (t - last < 1000 || !g_solo_stand_obj) return;
    last = t;
    uint32_t id = ~0u, unit = 0;
    uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8);
    if (!data || !mem_get(g_solo_stand_obj + 0x20, &id, 4) || id >= 1024 ||
        !mem_get(data + 0x176e70 + 0x6cull * id + 4, &unit, 4) || !unit || unit > 24) return;
    char table[512];
    if (!mem_get(NAME_TABLE, table, sizeof table) || memcmp(table, "Link", 5)) return;
    const char *entry = table, *end = table + sizeof table - 64;
    for (uint32_t i = 1; i < unit && entry < end; i++) entry += strnlen(entry, 64) + 1;
    wchar_t now_name[16] = {0}, now_nick[NICK_UNITS + 1] = {0}, wide[NICK_BYTES] = {0};
    if (entry >= end || !MultiByteToWideChar(CP_UTF8, 0, entry, -1, now_name, 12)) return;
    lock();
    MultiByteToWideChar(CP_UTF8, 0, g_friend_name, -1, wide, NICK_BYTES);
    unlock();
    for (int i = 0, n = 0; i < NICK_BYTES && wide[i] && n < NICK_UNITS; i++)   // no control codes of the game's text
        if (wide[i] >= 32 && wide[i] != L'^' && wide[i] != L'[' && wide[i] != L'$' && (wide[i] < 0xd800 || wide[i] > 0xdfff))
            now_nick[n++] = wide[i];
    if (wcscmp(now_name, name) || wcscmp(now_nick, nick)) {
        labels_restore();
        wcscpy(name, now_name), wcscpy(nick, now_nick);
    }
    if (!nick[0]) return;
    size_t len = wcslen(name);
    for (uint64_t a = LABELS_FROM; a < LABELS_TO; a += 0x10000) {
        if (!mem_get(a, chunk, 0x10000)) continue;
        for (size_t i = 0; i + 3 + len < 0x10000 / 2; i += 8) {   // the buffers are 16-byte aligned
            if (chunk[i] != L'^' || chunk[i + 1] != L'0' || wcsncmp(chunk + i + 3, name, len + 1)) continue;
            unsigned room = label_room(a + 2 * i);
            if (!room) continue;
            int k = 0;
            while (k < 8 && g_labels[k].at && g_labels[k].at != a + 2 * i) k++;
            if (k == 8) k = 0;
            g_labels[k].at = a + 2 * i, g_labels[k].bytes = room;
            memcpy(g_labels[k].was, chunk + i, room);
            memset(g_labels[k].now, 0, sizeof g_labels[k].now);
            memcpy(g_labels[k].now, chunk + i, 3 * sizeof(wchar_t));
            wcsncpy(g_labels[k].now + 3, nick, room / 2 - 4);   // the name is cut to what the label can hold
            memcpy((void *)(uintptr_t)g_labels[k].at, g_labels[k].now, room);
            rt_log("coop-solo: label of unit %u now shows the friend's name", unit);
        }
    }
}

static void solo_frame(void) {
    static uint64_t table[1024], last_log;
    uint64_t t = now_ms();
    if (!g_solo_on || t - g_solo_frame_ms < 12) return;
    g_solo_frame_ms = t;
    one_view();
    uint64_t record = mem_q(mem_q(mem_q(0x7002b5f708ull) + 0x30) + 8);
    uint32_t id = 0;
    if (!record || !mem_get(record + 0x18, &id, 4)) {   // no mission running: forget the officers
        lock();
        memset(g_hp, 0, sizeof g_hp);
        memset(g_hp_alive, 0, sizeof g_hp_alive);
        memset(g_off, 0, sizeof g_off);
        memset(g_hp_seen, 0, sizeof g_hp_seen);
        memset(g_wp, 0, sizeof g_wp);
        soldiers_forget();
        squads_forget();
        g_run_start = 0, g_same_run = 0;
        g_doomed = 0;
        g_my_obj = 0;
        g_solo_stand_obj = 0, g_solo_stand_comp = 0, g_solo_my_comp = 0;
        g_bomb_puppet = 0, g_bomb_mine = 0;
        unlock();
        return;
    }
    id &= 0xffff;
    if (id >= 1024 || !mem_get(mem_q(0x700277ca68ull) + 0x138, table, sizeof table) || !table[id]) return;
    uint64_t me = table[id];
    g_my_obj = me;
    uint32_t me_off = component_offset(me);
    float mine[3];
    uint32_t my_char = 0;
    if (!entity_pos(me, me_off, mine) || !mem_get(me + ENT_CHARACTER, &my_char, 4)) return;
    if (!g_run_start) g_run_start = t;
    officers_frame(table, t, mine);

    float my_yaw = 0;
    mem_get(me + me_off + 0x54, &my_yaw, 4);   // heading in radians; writing it turns a character
    uint32_t mot[2] = {0, 0};
    g_solo_my_comp = motion_component(me);
    motion_learn(motion_current(g_solo_my_comp, mot));
    lock();
    if (g_peer_known) {
        char pk[sizeof(Hdr) + 32];
        Hdr h = {MAGIC, ++g_solo_seq, 7, 0, 0};
        memcpy(pk, &h, sizeof h);
        memcpy(pk + sizeof h, &my_char, 4);
        memcpy(pk + sizeof h + 4, mine, 12);
        memcpy(pk + sizeof h + 16, &my_yaw, 4);
        memcpy(pk + sizeof h + 20, mot, 8);
        memcpy(pk + sizeof h + 28, &g_solo_my_flag, 4);
        sendto(g_sock, pk, sizeof pk, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
    }
    float remote[3];
    int have = g_solo_have_remote && t - g_solo_remote_ms < 500;
    memcpy(remote, g_solo_remote, sizeof remote);
    uint32_t their_char = g_solo_remote_char;
    float their_yaw = g_solo_remote_yaw;
    float render_pos[3], render_yaw = their_yaw;
    memcpy(render_pos, remote, sizeof render_pos);
    if (have && ally_smoothing_enabled()) ally_smoothing_sample(&g_ally_smoothing, t, render_pos, &render_yaw);
    unlock();
    if (have) bomb_frame(table, t, my_char, their_char);
    // F1 > Coop > "Go to my friend": my character is put a little way from theirs, on my side of them
    if (g_join_req) {
        g_join_req = 0;
        float dx = mine[0] - remote[0], dz = mine[2] - remote[2], d = sqrtf(dx * dx + dz * dz);
        if (have && isfinite(remote[0]) && isfinite(remote[1]) && isfinite(remote[2])) {
            float to[3] = {remote[0] + (d > 1 ? dx / d : 1) * 200.f, remote[1], remote[2] + (d > 1 ? dz / d : 0) * 200.f};
            puppet_place(me, me_off, to, my_yaw);
            rt_log("coop-solo: joined the friend (%.0f units away)", d);
        }
    }

    // The stand-in is the ally that is the friend's character (Link when both play the same one). Keep it while its object
    // still is that character; the game unloads allies that are far away, so there may be none.
    uint32_t want = their_char == my_char ? LINK : their_char, c = 0;
    if (g_borrow && their_char == my_char) {   // the second hero of a one-character mission stands in
        uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8);
        uint32_t leader = 1024, type = 0, found = 0;
        // by its unit number first: a mission that imposes Link on both (training) puts it in another squad
        for (int i = 0; i < 1024 && !found && g_second; i++) {
            uint32_t u = 0;
            if (table[i] && table[i] != me && mem_get(table[i] + 0x74, &u, 4) && u == g_second &&
                mem_get(table[i] + ENT_CHARACTER, &type, 4) && type && type < 100 && type != my_char) found = type;
        }
        if (found) want = found;
        else if (data && mem_get(data + 0x17570 + 2 * 0x4b0 + 0x44, &leader, 4) && leader < 1024 && table[leader] &&
            mem_get(table[leader] + ENT_CHARACTER, &type, 4) && type < 100) want = type;
    }
    int keep = 0;
    if (have && g_solo_stand_obj && g_solo_stand_obj != me && g_solo_stand_char == want &&
        mem_q(g_solo_stand_obj) == g_solo_stand_vt && mem_get(g_solo_stand_obj + ENT_CHARACTER, &c, 4) && c == want)
        for (int i = 0; i < 1024 && !keep; i++) keep = table[i] == g_solo_stand_obj;
    if (!keep) {
        g_solo_stand_obj = 0;
        float best = 1e18f;
        for (int i = 0; have && i < 1024; i++) {
            uint64_t o = table[i], vt;
            if (!o || o == me || !mem_get(o + ENT_CHARACTER, &c, 4) || c != want || !(vt = mem_q(o))) continue;
            uint32_t off = component_offset(o);
            float p[3];
            if (!entity_pos(o, off, p)) continue;
            float dx = p[0] - remote[0], dz = p[2] - remote[2], d = dx * dx + dz * dz;
            if (d < best) best = d, g_solo_stand_obj = o, g_solo_stand_vt = vt, g_solo_stand_off = off, g_solo_stand_char = want;
        }
        if (g_solo_stand_obj) {
            rt_log("coop-solo: stand-in is character %u (friend plays %u, you play %u)", want, their_char, my_char);
            if (g_true_solo_spawn_ms) rt_log("coop-solo: EXPERIMENT stand-in found after %llu ms", (unsigned long long)(t - g_true_solo_spawn_ms));
        }
    }
    g_solo_stand_comp = have && g_solo_stand_obj ? motion_component(g_solo_stand_obj) : 0;
    if (have) labels_frame(t);
    if (have) stand_squad_follow(want, their_char, remote);
    float cur[3] = {0};
    int moved = 0;
    if (have && g_solo_stand_obj && entity_pos(g_solo_stand_obj, g_solo_stand_off, cur)) {
        float dx = remote[0] - cur[0], dy = remote[1] - cur[1], dz = remote[2] - cur[2];
        moved = dx * dx + dy * dy + dz * dz > 5.f * 5.f;
        puppet_follow(g_solo_stand_obj, g_solo_stand_off, render_pos, render_yaw);
    }
    if (anim_log_enabled() && have) {
        uint32_t st_mot[2] = {0, 0}, theirs[2] = {g_solo_remote_bank, g_solo_remote_motion};
        if (g_solo_stand_comp) motion_current(g_solo_stand_comp, st_mot);
        float stand_time = -1, my_time = -1, stand_frame = -1, my_frame = -1;
        memset(g_anim_ex, 0, sizeof g_anim_ex);
        g_anim_mark = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        for (int k = 0; k < 4; k++) {
            if (g_solo_stand_comp) mem_get(g_solo_stand_comp + 0x38 + 4 * k, &g_anim_ex[k], 4);
            if (g_solo_my_comp) mem_get(g_solo_my_comp + 0x38 + 4 * k, &g_anim_ex[4 + k], 4);
        }
        if (g_solo_stand_comp) mem_get(g_solo_stand_comp + 0x30, &stand_frame, 4);
        if (g_solo_my_comp) mem_get(g_solo_my_comp + 0x30, &my_frame, 4);
        if (g_solo_stand_comp) mem_get(g_solo_stand_comp + 0x34, &stand_time, 4);
        if (g_solo_my_comp) mem_get(g_solo_my_comp + 0x34, &my_time, 4);
        anim_log_row(t, mine, mot, remote, g_solo_remote_ms, theirs, motion_find(theirs[0], theirs[1]) != 0, g_solo_stand_obj != 0, cur, st_mot,
                     stand_time, my_time, stand_frame, my_frame);
    }
    if (t - last_log > 3000) {
        last_log = t;
        rt_log("coop-solo: me %u at %.0f %.0f %.0f | friend %u %s %.0f %.0f %.0f | stand-in %s %.0f %.0f %.0f%s", my_char, mine[0],
               mine[1], mine[2], their_char, have ? "at" : "none", remote[0], remote[1], remote[2],
               g_solo_stand_obj ? "at" : "not loaded", cur[0], cur[1], cur[2], moved ? " (moved)" : "");
        motion_log(mot[0], mot[1]);
    }
}

// Animation. f_700011c210(component, descriptor, flag) is the game's "set motion". While the friend drives the stand-in,
// the game's own calls for it are dropped and the friend's motion is set from the battle update (game thread).
void f_700011c210(Cpu *c);
static int g_motion_ours;
static unsigned g_motion_frames, g_motion_swaps, g_motion_drops, g_motion_sets;   // since the last log line

// Each motion bank is one array of descriptors; remember where the banks seen in this game start.
static struct { uint32_t bank; uint64_t base; } g_banks[128];
static void motion_learn(uint64_t desc) {
    uint32_t d[2];
    if (!desc || !mem_get(desc, d, 8) || !d[0] || d[1] >= 0x4000) return;
    for (int i = 0; i < 128; i++) {
        if (g_banks[i].bank && g_banks[i].bank != d[0]) continue;
        g_banks[i].base = desc - 0x20ull * d[1];
        g_banks[i].bank = d[0];
        return;
    }
}
// The descriptor here of a motion, 0 when that bank is not known or the entry does not match.
static uint64_t motion_find(uint32_t bank, uint32_t want) {
    uint32_t d[2];
    for (int i = 0; bank && want < 0x4000 && i < 128; i++) {
        if (g_banks[i].bank != bank) continue;
        uint64_t desc = g_banks[i].base + 0x20ull * want;
        return mem_get(desc, d, 8) && d[0] == bank && d[1] == want ? desc : 0;
    }
    return 0;
}

// The game's own "set motion" calls for a character the other game moves (stand-in or followed officer) get that game's
// motion instead; one that would only restart the motion already playing is dropped.
static uint64_t puppet_motion(uint64_t comp, uint32_t *flag) {
    uint64_t t = now_ms();
    if (comp == g_solo_stand_comp && t - g_solo_remote_ms < 500) {
        *flag = g_solo_remote_flag;
        return motion_find(g_solo_remote_bank, g_solo_remote_motion);
    }
    if (comp && comp == g_bomb_puppet && t - g_bomb_ms < 500) {
        *flag = g_bomb_in.flag;
        return motion_find(g_bomb_in.bank, g_bomb_in.motion);
    }
    for (int k = 0; k < OFFICERS; k++) {
        Officer *o = &g_off[k];
        if (!o->follow || o->motion_comp != comp || t - o->remote_ms >= 500) continue;
        *flag = o->remote.flag;
        return motion_find(o->remote.bank, o->remote.motion);
    }
    return 0;
}

int coop_on_motion(Cpu *c) {
    if (beast_mission(NULL, NULL)) return 0;
    if (!g_solo_on || g_motion_ours) return 0;
    uint64_t comp = c->x[0];
    uint32_t flag = 0;
    motion_learn(c->x[1]);
    if (comp == g_solo_my_comp) g_solo_my_flag = (uint32_t)c->x[2] & 0xff;
    if (comp == g_bomb_mine) g_bomb_flag = (uint32_t)c->x[2] & 0xff;
    for (int k = 0; k < OFFICERS; k++)
        if (g_off[k].motion_comp == comp) g_off[k].my_flag = (uint32_t)c->x[2] & 0xff;
    uint64_t next = comp ? puppet_motion(comp, &flag) : 0;
    if (!next) return 0;
    if (mem_q(comp + 0xc0) == next) { g_motion_drops++; return 1; }
    c->x[1] = next, c->x[2] = flag;
    g_motion_swaps++;
    return 0;
}

// A character that is still being built (mission start or retry) has its motion component's class but not yet what "set
// motion" reads (f_70000f9ff0: +0x08, +0x70 and the tables behind it, +0x228, +0x240). Only touch one the game has
// already given a motion.
static int motion_ready(uint64_t comp) {
    uint64_t cls = mem_q(comp);
    uint32_t d[2];
    if (cls != ENT_MOTION && cls != BOMB_MOTION_CLASS) return 0;
    if (!mem_q(comp + 8) || !motion_current(comp, d) || !mem_q(comp + 0x228) || !mem_q(comp + 0x240)) return 0;
    uint64_t table = mem_q(mem_q(mem_q(comp + 0x70) + 0x10) + 8);
    return table && mem_q(table);
}

static void puppet_apply(Cpu *c, uint64_t comp, int restart) {
    uint32_t flag = 0;
    uint64_t next = comp ? puppet_motion(comp, &flag) : 0;
    if (!next || !motion_ready(comp) || (!restart && mem_q(comp + 0xc0) == next)) return;
    Cpu saved = *c;
    c->x[0] = comp, c->x[1] = next, c->x[2] = flag;
    g_motion_ours = 1;
    f_700011c210(c);
    g_motion_ours = 0;
    *c = saved;
    g_motion_sets++;
}

// Experimental investigation: request the game's own squad creation on its battle thread, once per setup.
// Enabled by default in true solo; the spawn and near-position switches can be set to 0 for diagnostics.
void f_70006cc4f0(Cpu *c);
static void try_true_solo_spawn(Cpu *c) {
    const char *enabled = getenv("ACR_COOP_TRUE_SOLO_SPAWN");
    if (!true_solo_experiment() || (enabled && !strcmp(enabled, "0")) || !g_borrow || !g_second ||
        g_true_solo_spawn_attempted || !g_solo_have_remote || now_ms() - g_solo_remote_ms >= 500) return;
    uint64_t base = mem_q(0x700277ca80ull), info = mem_q(base), data = mem_q(base + 8);
    uint32_t players = 0, unit = 0, count = 0, flags = 0, group = 0;
    uint64_t squad = data + 0x24c0 + 0x160;
    if (!info || !data || !mem_get(info + 0x30, &players, 4) || players != 1 ||
        !mem_get(squad + 0x24, &unit, 4) || unit != g_second ||
        !mem_get(squad + 0xf4, &count, 4) || count != 0 ||
        !mem_get(squad + 0x90, &flags, 4) || !(flags & 1) ||
        !mem_get(data + 0x17570 + 2 * 0x4b0 + 0x44, &group, 4) || group != 140) return;
    uint64_t spawn_pos = 0;
    const char *near_spawn = getenv("ACR_COOP_TRUE_SOLO_NEAR");
    if (!near_spawn || strcmp(near_spawn, "0") != 0) {
        uint64_t record = mem_q(mem_q(mem_q(0x7002b5f708ull) + 0x30) + 8);
        uint32_t local_id = 0, pos_off = 0; float pos[3];
        if (!record || !mem_get(record + 0x18, &local_id, 4) || (local_id &= 0xffff) >= 1024) return;
        uint64_t manager = mem_q(0x700277ca68ull);
        uint64_t local = manager ? mem_q(manager + 0x138 + (uint64_t)local_id * 8) : 0;
        if (!local || !(pos_off = component_offset(local)) || !entity_pos(local, pos_off, pos) ||
            !isfinite(pos[0]) || !isfinite(pos[1]) || !isfinite(pos[2])) return;
        spawn_pos = local + pos_off + 0x20;
        rt_log("coop-solo: EXPERIMENT spawn near local player %.0f %.0f %.0f", pos[0], pos[1], pos[2]);
    }
    g_true_solo_spawn_attempted = 1;
    g_true_solo_spawn_ms = now_ms();
    rt_log("coop-solo: EXPERIMENT requesting squad 1 creation for unit %u", (unsigned)unit);
    Cpu saved = *c;
    c->x[0] = 1; c->x[1] = spawn_pos; c->v[0] = 0;
    f_70006cc4f0(c);
    *c = saved;
    rt_log("coop-solo: EXPERIMENT squad creation returned");
}
// K.O. sync, game side. f_70006b41c0(victim id, killer id, hit information, 0) registers one K.O.; it adds to the
// player's count only when the killer is a player's character. Unit records are 0x6c bytes: id +0, unit +4, group +0xa,
// rank +0xc, health +0x44, maximum +0x4c, flags +0x50 (bit 0: K.O. already registered).
void f_70006b41c0(Cpu *c);
static __thread int g_ko_crediting;

static uint64_t ko_records(uint32_t *max_id) {
    uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8);
    uint8_t probe[0x6c];
    if (!data || !mem_get(0x7002779e3cull, max_id, 4) || !*max_id || *max_id > KO_IDS ||
        !mem_get(data + 0x176e70, probe, sizeof probe) ||
        !mem_get(data + 0x176e70 + 0x6cull * (*max_id - 1), probe, sizeof probe)) return 0;
    return data + 0x176e70;
}

static int ko_my_unit(uint32_t *id) {   // the character played here
    uint64_t stat = mem_q(mem_q(mem_q(0x700277ca80ull) + 0x10) + 0x2990);
    return stat && mem_get(mem_q(stat + 8) + 0x18, id, 4);
}

static uint32_t ko_total(void) {
    uint32_t n = 0;
    mem_get(mem_q(mem_q(mem_q(0x700277ca80ull) + 0x10) + 0x2990) + 0x14, &n, 4);
    return n;
}

// Called on entry of f_70006b41c0. Returns 1 to skip it.
int coop_on_ko(Cpu *c) {
    if (!g_solo_on || beast_mission(NULL, NULL)) return 0;
    uint32_t victim = (uint32_t)c->x[0], max_id = 0, me = 0, id = ~0u, unit = 0, stand = ~0u;
    uint64_t records = ko_records(&max_id);
    uint8_t r[0x6c];
    if (!records || victim >= max_id || !ko_my_unit(&me) || !mem_get(records + 0x6cull * victim, r, sizeof r)) return 0;
    memcpy(&id, r, 4), memcpy(&unit, r + 4, 4);
    if (id != victim) return 0;
    float max;
    memcpy(&max, r + 0x4c, 4);
    // the character standing in for the friend is an ally here. An officer it finishes must count; a soldier it
    // finishes is already counted through the friend's message
    if (max >= 1000 && g_solo_stand_obj && mem_q(g_solo_stand_obj) == g_solo_stand_vt && mem_get(g_solo_stand_obj + 0x20, &stand, 4) &&
        (uint32_t)c->x[1] == stand && c->x[2])
        c->x[1] = me;
    uint16_t group, slot;
    memcpy(&group, r + 0xa, 2), memcpy(&slot, r + 0xc, 2);
    if (!(max > 0 && max < 1000) || group >= HP_GROUPS || slot >= SD_SLOTS) return 0;   // officers: the replayed hit
    if (!(r[0x50] & 1)) g_ko_counted[victim] = 0;   // first time, or another soldier with this id
    else if (g_ko_counted[victim]) return 1;        // counted already (from the friend's message): once is enough
    // a hit replayed to make a body fall never counts by itself: only the friend's message does
    if (g_replay_victim && !g_ko_crediting) {
        c->x[1] = max_id;
        if (!(r[0x50] & 1) && g_reinf_n < 64) g_reinf[g_reinf_n].group = group, g_reinf[g_reinf_n++].rank = slot;
    }
    if ((uint32_t)c->x[1] != me || !c->x[2]) return 0;
    g_ko_counted[victim] = 1;
    if (group < GROUPS && slot < 32) g_ko_done[group] |= 1u << slot, g_ko_done_ms[group][slot] = (uint32_t)now_ms();
    if (!g_ko_crediting) {
        lock();
        if (!g_ko_seq) g_ko_seq = (uint32_t)now_ms();
        if (!++g_ko_seq) g_ko_seq = 1;
        unsigned at = g_ko_seq % KO_RING;
        g_ko_out[at].e = (KoEntry){g_ko_seq, group, slot, (uint16_t)unit, 0};
        g_ko_out[at].ms = now_ms();
        unlock();
    }
    return 0;
}

// Once per game frame: add the friend's K.O. to the count here.
void f_70006b21d0(Cpu *);   // a group has been defeated
void f_70006b33a0(Cpu *);   // is its squad defeated now
void f_70006b6990(Cpu *);
void f_70006b6b00(Cpu *);
void f_70006b9130(Cpu *);   // remove a soldier's body

static uint64_t group_record(unsigned g) {
    uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8);
    uint8_t probe[4];
    if (!data || g >= GROUPS) return 0;
    uint64_t r = data + 0x17570 + 0x4b0ull * g;
    return mem_get(r + 0x34, probe, 4) ? r : 0;
}

static uint32_t guest_u32(uint64_t a) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static void guest_set(uint64_t a, uint32_t v) { memcpy((void *)(uintptr_t)a, &v, 4); }

void f_70006bb7e0(Cpu *);   // reinforcements (and their officer) brought by a death

// The game calls this for each K.O., but it does nothing unless the killer belongs to a group. A death that comes
// from the friend is credited to my own group, so the same reinforcements arrive here.
static void reinforce(Cpu *c, unsigned g, unsigned rank) {
    uint32_t max_id = 0, me = 0;
    uint64_t records = ko_records(&max_id), info = mem_q(mem_q(0x700277ca80ull));
    uint8_t flags = 0;
    uint16_t mine = 0;
    if (!records || !ko_my_unit(&me) || me >= max_id || !info || !mem_get(info + 4, &flags, 1) || (flags & 0x20) ||
        !mem_get(records + 0x6cull * me + 0xa, &mine, 2) || mine >= GROUPS || !group_record(g)) return;
    Cpu saved = *c;
    c->sp = (c->sp - 0x1000) & ~0xfull;
    c->x[0] = g, c->x[1] = mine, c->x[2] = rank != 0;
    f_70006bb7e0(c);
    *c = saved;
}

// A soldier with no body here: take it out of its group the way the game does when it wipes a squad.
static void group_remove(Cpu *c, unsigned g, unsigned rank, uint32_t max_id) {
    uint64_t r = group_record(g);
    if (!r) return;
    uint32_t alive = guest_u32(r + 0x18) & ~(1u << rank);
    guest_set(r + 0x18, alive);
    guest_set(r + 0x38, (uint32_t)__builtin_popcount(alive));
    Cpu saved = *c;
    c->sp = ((c->sp - 0x1000) & ~0xfull);
    if (!alive && !(*(const uint8_t *)(uintptr_t)(r + 0x110) & 2)) {
        c->x[0] = g, c->x[1] = 0x4b0, c->x[2] = 1;
        f_70006b21d0(c);
    }
    *c = saved;
    reinforce(c, g, rank);   // before the squad is judged: new soldiers keep it standing
    if (guest_u32(r + 0x18)) return;
    uint32_t squad = guest_u32(r + 0x28);
    uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8);
    if (squad < 245 && !(guest_u32(data + 0x2490 + 0x160ull * squad + 0xc0) & 4)) {
        // the squad check skips a group already marked: unmark it so that the last one to fall closes the outpost
        *(uint8_t *)(uintptr_t)(r + 0x110) &= (uint8_t)~4;
        c->sp = ((c->sp - 0x1000) & ~0xfull);
        c->x[0] = g;
        f_70006b33a0(c);
        *c = saved;
        guest_set(r + 0x4c, 0), guest_set(r + 0x44, max_id), guest_set(r + 0x54, 0);
    }
    rt_log("coop-group: group %u defeated, as on the friend's side (squad %u flags %x)", g, squad,
           squad < 245 ? guest_u32(data + 0x2490 + 0x160ull * squad + 0xc0) : 0);
}

static int soldier_record(uint64_t records, uint32_t max_id, unsigned g, unsigned rank) {
    for (uint32_t id = 0; id < max_id; id++) {
        const uint8_t *r = (const uint8_t *)(uintptr_t)(records + 0x6cull * id);
        uint32_t own;
        uint16_t group, slot;
        float max;
        memcpy(&own, r, 4), memcpy(&group, r + 0xa, 2), memcpy(&slot, r + 0xc, 2), memcpy(&max, r + 0x4c, 4);
        if (own == id && group == g && slot == rank && max > 0 && max < 1000) return (int)id;
    }
    return -1;
}

static void soldier_doom(uint64_t rec, unsigned g, unsigned rank) {   // soldier_track then brings the body down
    uint32_t unit;
    float max;
    memcpy(&unit, (const void *)(uintptr_t)(rec + 4), 4), memcpy(&max, (const void *)(uintptr_t)(rec + 0x4c), 4);
    if (g >= HP_GROUPS || rank >= SD_SLOTS) return;
    lock();
    struct Soldier *k = &g_sd[g][rank];
    if (!k->e.max || k->e.hp || k->e.unit != (uint16_t)unit) {
        SdEntry e = {(uint16_t)g, (uint16_t)rank, (uint16_t)unit, k->e.max ? k->e.life : 0, 0, (uint16_t)(max + 0.5f)};
        soldier_note(k, &e);
    }
    unlock();
}

static void ko_frame(Cpu *c) {
    uint32_t max_id = 0, me = 0;
    uint64_t records = ko_records(&max_id), t = now_ms();
    if (!records || !ko_my_unit(&me)) return;
    static unsigned logged;
    unsigned done = 0;
    while (g_reinf_n) g_reinf_n--, reinforce(c, g_reinf[g_reinf_n].group, g_reinf[g_reinf_n].rank);
    for (int n = 0; n < KO_RING && done < 24; n++) {
        lock();
        KoEntry e = g_ko_in[n].e;
        uint64_t until = g_ko_in[n].ms;
        unlock();
        if (!until) continue;
        uint64_t group = group_record(e.group);
        int drop = t > until || !group || e.slot >= 32;
        uint32_t bit = drop ? 0 : 1u << e.slot, alive = drop ? 0 : guest_u32(group + 0x18), body = drop ? 0 : guest_u32(group + 0x20);
        int id = !drop && (alive & bit) && (body & bit) ? soldier_record(records, max_id, e.group, e.slot) : -1;
        uint64_t rec = id >= 0 ? records + 0x6cull * (uint32_t)id : 0;
        int standing = rec && !(*(const uint8_t *)(uintptr_t)(rec + 0x50) & 1);
        // I hit it too: one enemy, one K.O. But in a mission that keeps sending soldiers the same rank is used again:
        // a soldier standing there (or not built here yet) two seconds after is another one. Dropping those left the
        // count short of the friend's (a 500 K.O. mission stopped at about 450).
        if (!drop && (g_ko_done[e.group] & bit)) {
            int renewed = (standing || ((alive & bit) && !(body & bit))) && (uint32_t)t - g_ko_done_ms[e.group][e.slot] > 2000;
            if (renewed) g_ko_done[e.group] &= ~bit;
            else drop = 1;
        }
        if (drop) {
            lock();
            g_ko_in[n].ms = 0;
            unlock();
            continue;
        }
        if ((alive & bit) && (body & bit) && !rec) continue;   // its body is being set up: next frame
        lock();
        g_ko_in[n].ms = 0;
        unlock();
        g_ko_done[e.group] |= bit, g_ko_done_ms[e.group][e.slot] = (uint32_t)t;
        done++;
        if (standing) {
            soldier_doom(rec, e.group, e.slot);
            Cpu saved = *c;
            uint64_t info = (c->sp - 0x1000) & ~0xfull;   // an ordinary hit: no special kind of K.O.
            memset((void *)(uintptr_t)info, 0, 0x40);
            c->sp = info - 0x40;
            c->x[0] = (uint32_t)id, c->x[1] = me, c->x[2] = info, c->x[3] = 0;
            g_ko_crediting = 1;
            f_70006b41c0(c);
            g_ko_crediting = 0;
            *c = saved;
        } else {   // no body here (too far, or already falling): add to the two counters the game adds to
            uint64_t stat = mem_q(mem_q(mem_q(0x700277ca80ull) + 0x10) + 0x2990), mine = stat ? mem_q(stat + 8) : 0;
            if (mine) guest_set(stat + 0x14, guest_u32(stat + 0x14) + 1), guest_set(mine + 0xc4, guest_u32(mine + 0xc4) + 1);
            if ((alive & bit) && !(body & bit)) group_remove(c, e.group, e.slot, max_id);
        }
        if (logged < 300)
            logged++, rt_log("coop-ko: counted the friend's K.O. of group %u rank %u (%s, total here %u)", e.group, e.slot,
                             standing ? "body here" : (body & bit) ? "falling" : "no body", ko_total());
    }
}

// Squad deployment, game side.
static __thread int g_squad_forcing;

static uint32_t current_mission(void) {
    uint32_t mission = 0;
    uint64_t info = mem_q(mem_q(0x700277ca80ull));
    return info && mem_get(info + 0x24, &mission, 4) && mission < 1024 ? mission : 0;
}

static int squads_enabled(void) {
    const char *e = getenv("ACR_COOP_SQUADS");
    return e && strcmp(e, "1") == 0;   // off: it does not reach the soldiers' groups
}

// Called on entry of f_70006cc4f0. Returns 1 to skip it.
int coop_on_squad(Cpu *c) {
    if (!g_solo_on || !squads_enabled() || beast_mission(NULL, NULL)) return 0;
    uint32_t squad = (uint32_t)c->x[0], mission = current_mission(), unit = 0;
    uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8);
    if (squad >= SQUADS || !mission || !data || !mem_get(data + 0x2490 + 0x160ull * squad + 0x54, &unit, 4) || unit < 100)
        return 0;   // a hero's squad stays each game's own business
    if (g_squad_forcing) return 0;
    int skip = 0;
    lock();
    if (mission != g_squads_mission) squads_forget(), g_squads_mission = mission;
    if (g_squads[squad].forced) {
        g_squads[squad].forced = 0, g_squads[squad].here = 1, skip = 1;   // already brought here for the friend: not a second time
    } else {
        SquadEntry e = {(uint16_t)squad, 0, {0, 0, 0}, 0};
        if (c->x[1] && mem_get(c->x[1], e.pos, sizeof e.pos)) e.has_pos = 1;
        memcpy(&e.v0, &c->v[0], 4);
        g_squads[squad].e = e, g_squads[squad].here = 1;
    }
    unlock();
    static unsigned logged;
    if (logged < 200)
        logged++, rt_log("coop-squad: this game deploys squad %u (unit %u, caller %llx)%s", squad, unit,
                         (unsigned long long)c->x[30], skip ? ", already here" : "");
    return skip;
}

// Once per game frame: deploy one squad the friend has had for 3 s and this game still has not.
static void squads_frame(Cpu *c) {
    static uint64_t last;
    uint64_t t = now_ms();
    if (!squads_enabled() || t - last < 1000) return;
    uint32_t mission = current_mission(), max_id = 0;
    uint64_t records = ko_records(&max_id);
    if (!mission || !records) return;
    SquadEntry e = {0};
    int found = 0;
    lock();
    if (mission != g_squads_mission) squads_forget(), g_squads_mission = mission;
    for (int i = 0; i < SQUADS && !found; i++)
        if (g_squads[i].there && !g_squads[i].here && !g_squads[i].forced && (int64_t)(t - g_squads[i].there_ms) > 3000)
            e = g_squads[i].e, found = 1;
    unlock();
    if (!found || !g_same_run) return;
    last = t;
    unsigned used = 0;   // the game has a fixed number of places for units: keep some free
    for (uint32_t id = 0; id < max_id; id++) {
        const uint8_t *r = (const uint8_t *)(uintptr_t)(records + 0x6cull * id);
        uint32_t own;
        float hp;
        memcpy(&own, r, 4), memcpy(&hp, r + 0x44, 4);
        used += own == id && hp > 0;
    }
    if (used + 16 > max_id) return;
    lock();
    g_squads[e.squad].forced = 1;
    unlock();
    rt_log("coop-squad: deploying the friend's squad %u (%u of %u places used)", e.squad, used, max_id);
    Cpu saved = *c;
    uint64_t at = (c->sp - 0x1000) & ~0xfull;
    memcpy((void *)(uintptr_t)at, e.pos, sizeof e.pos);
    c->sp = at - 0x40;
    c->x[0] = e.squad, c->x[1] = e.has_pos ? at : 0, c->v[0] = 0;
    memcpy(&c->v[0], &e.v0, 4);
    g_squad_forcing = 1;
    f_70006cc4f0(c);
    g_squad_forcing = 0;
    *c = saved;
    rt_log("coop-squad: squad %u deployed", e.squad);
}

// Soldiers gone at the friend's are removed here. 600 ms of margin: the friend's K.O. message goes first.
void f_70006b3e90(Cpu *);   // wipe a whole squad, as the mission scripts do

// An outpost the friend has finished is finished here too, whatever reinforcements are still standing.
static void taken_frame(Cpu *c, uint32_t mission, uint64_t t) {
    uint64_t data = mem_q(mem_q(0x700277ca80ull) + 8);
    for (unsigned k = 0; k < SQUAD_SLOTS; k++) {
        if (g_taken[k].mission != mission || g_taken[k].applied || t - g_taken[k].since < 2000) continue;
        uint32_t camp = 0, kind = 0, state = 0;
        uint64_t q = data + 0x2490 + 0x160ull * k;
        if (!data || !mem_get(q + 0x4c, &camp, 4) || !mem_get(q + 0xbc, &kind, 4) || !mem_get(q + 0xc0, &state, 4)) return;
        if (camp != 1 || kind != g_taken[k].kind) continue;   // not there yet here: try again later
        g_taken[k].applied = 1;
        if (state & 5) continue;
        Cpu saved = *c;
        c->sp = (c->sp - 0x1000) & ~0xfull;
        c->x[0] = k, c->x[1] = 1;
        f_70006b3e90(c);
        *c = saved;
        rt_log("coop-group: outpost squad %u finished by the friend: wiped here (state %x -> %x)", k, state, guest_u32(q + 0xc0));
        return;   // one squad a frame
    }
}

// Called on entry of f_70006e7900 (one command of a mission event): the first command means the event has started.
void coop_on_event_cmd(Cpu *c) {
    uint64_t mgr = mem_q(mem_q(0x700277ca80ull) + 0x28), def = mgr ? mem_q(mgr + 0x12c998) : 0;
    uint32_t head[2];
    if (!def || !mem_get(def, head, sizeof head)) return;
    uint64_t first = mem_q(def + 0x30), other = mem_q(def + 0x38);
    if (c->x[0] != first && c->x[0] != other) return;
    lock();
    int k = ev_slot(head[0], head[1], 1);
    uint32_t count = 0;
    if (k >= 0) {
        g_ev[k].mine.branch = c->x[0] != first, g_ev[k].mine.pick = (uint32_t)c->x[1] ? 2 : 1;
        count = ++g_ev[k].mine.count;
    }
    unlock();
    static unsigned logged;
    if (g_solo_on && logged < 2000) logged++, rt_log("coop-event: event %x/%u started (%u)", head[0], head[1], count);
}

// Called on entry of f_70006e77a0 (is this event due?). Returns 1 to answer in its place.
int coop_on_event_check(Cpu *c) {
    if (!g_solo_on || !g_same_run || !g_ev_n) return 0;
    uint64_t def = c->x[0], mgr = mem_q(mem_q(0x700277ca80ull) + 0x28), t = now_ms();
    uint32_t head[4], active = 0;
    if (!mgr || !mem_get(def, head, sizeof head) || (head[3] & 3)) return 0;   // switched off here
    if (!(head[0] & 0x80000000u) && (!mem_get(mgr + 0x12c944 + 4ull * head[1], &active, 4) || !active)) return 0;
    uint32_t mission = current_mission();
    int due = 0, fresh = 0;
    EventEntry e = {0};
    lock();
    int k = ev_slot(head[0], head[1], 0);
    // the friend is ahead for 0.3 seconds (long enough for my own game to have started it by itself)
    // The game asks twice (when it picks the event, then again as it starts it): keep answering for half a second.
    // Still not started after that (something else is playing): try again two seconds later.
    if (k >= 0 && g_ev[k].mission == mission && g_ev[k].theirs.count > g_ev[k].mine.count && t - g_ev[k].since >= 300) {
        if (t - g_ev[k].forced >= 2000) g_ev[k].forced = t, fresh = 1;
        if (t - g_ev[k].forced < 500) due = 1, e = g_ev[k].theirs;
    }
    unlock();
    if (!due || !c->x[1] || !c->x[2]) return 0;
    uint32_t branch = e.branch, pick = e.pick;
    memcpy((void *)(uintptr_t)c->x[1], &branch, 4), memcpy((void *)(uintptr_t)c->x[2], &pick, 4);
    if (fresh) rt_log("coop-event: event %x/%u run by the friend: starting it here", head[0], head[1]);
    return 1;
}

static void groups_frame(Cpu *c) {
    static uint64_t asked[GROUPS];   // since when a body should have been falling
    static unsigned logged;
    uint32_t max_id = 0, mission = current_mission();
    uint64_t records = ko_records(&max_id), t = now_ms();
    if (!records || !mission) return;
    taken_frame(c, mission, t);
    unsigned removed = 0;
    for (unsigned g = 0; g < GROUPS && removed < 12; g++) {
        lock();
        uint32_t dead = g_groups[g].mission == mission && t - g_groups[g].since >= 600 ? g_groups[g].dead : 0;
        uint32_t max = g_groups[g].max;
        unlock();
        uint64_t r = dead ? group_record(g) : 0;
        if (!r || guest_u32(r + 0x34) != max || guest_u32(r + 0x28) != g_groups[g].squad ||
            guest_u32(r + 0x40) != g_groups[g].type) continue;
        uint32_t extra = guest_u32(r + 0x18) & dead;
        if (!extra) {
            asked[g] = 0;
            continue;
        }
        for (unsigned rank = 0; rank < 32; rank++) {
            if (!(extra & (1u << rank))) continue;
            if (!(guest_u32(r + 0x20) & (1u << rank))) {
                group_remove(c, g, rank, max_id);
                removed++;
                if (logged < 300) logged++, rt_log("coop-group: group %u rank %u removed (no body), %u left", g, rank, guest_u32(r + 0x38));
                continue;
            }
            if (max == 1) continue;   // an officer standing here falls through its own health sync
            int id = soldier_record(records, max_id, g, rank);
            if (id < 0) continue;
            uint64_t rec = records + 0x6cull * (uint32_t)id;
            soldier_doom(rec, g, rank);
            if (!asked[g]) asked[g] = t;
            if (t - asked[g] < 4000) continue;
            // the body would not fall: remove it as the game does when it wipes a squad
            Cpu saved = *c;
            c->sp = (c->sp - 0x1000) & ~0xfull;
            c->x[0] = (uint32_t)id, c->x[1] = max_id, c->x[2] = 0, c->x[3] = 1;
            int first = !(*(const uint8_t *)(uintptr_t)(rec + 0x50) & 1);
            if (first) f_70006b41c0(c);
            c->x[0] = mem_q(mem_q(0x700277ca80ull) + 0x18) + 0x390ull * (uint32_t)id + 0xc8f10;
            f_70006b6990(c);
            *(uint16_t *)(uintptr_t)(rec + 0xe) = 0xc8, *(uint16_t *)(uintptr_t)(rec + 0x1c) = 0xc8;
            c->x[0] = (uint32_t)id;
            f_70006b6b00(c);
            c->x[0] = (uint32_t)id, c->x[1] = 1, c->x[2] = 1;
            f_70006b9130(c);
            *c = saved;
            if (first) reinforce(c, g, rank);
            removed++, asked[g] = 0;
            rt_log("coop-group: group %u rank %u removed (body would not fall)", g, rank);
        }
    }
}

// A soldier at 0 health whose K.O. was never registered (seen in a 500 K.O. mission: one at 0/300 kept its squad
// standing, so the mission sent nobody else and stopped at 469). The shared health puts a soldier at 0 and replays a hit
// twice at most; when that fails it stays there. After 5 s it is taken off the way the game does it, and its K.O. counts
// here unless it was counted already.
static void zombies_frame(Cpu *c) {
    static uint64_t since[KO_IDS], checked;
    static unsigned logged;
    uint32_t max_id = 0, me = 0;
    uint64_t t = now_ms(), records = ko_records(&max_id);
    if (t - checked < 250 || !records || !ko_my_unit(&me) || me >= max_id) return;
    checked = t;
    unsigned finished = 0;
    for (uint32_t id = 0; id < max_id && finished < 4; id++) {
        uint64_t rec = records + 0x6cull * id;
        const uint8_t *r = (const uint8_t *)(uintptr_t)rec;
        uint32_t own;
        uint16_t g, rank;
        float hp, max;
        memcpy(&own, r, 4), memcpy(&g, r + 0xa, 2), memcpy(&rank, r + 0xc, 2), memcpy(&hp, r + 0x44, 4), memcpy(&max, r + 0x4c, 4);
        uint64_t group = own == id && g < GROUPS && rank < 32 ? group_record(g) : 0;
        int zombie = group && max > 0 && max < 1000 && hp <= 0 && !(r[0x50] & 1) &&
                     (guest_u32(group + 0x18) & (1u << rank)) && (guest_u32(group + 0x20) & (1u << rank));
        if (!zombie) { since[id] = 0; continue; }
        if (!since[id]) since[id] = t;
        if (t - since[id] < 5000) continue;
        since[id] = 0, finished++;
        int credit = !g_ko_counted[id];
        Cpu saved = *c;
        uint64_t info = (c->sp - 0x1000) & ~0xfull;
        memset((void *)(uintptr_t)info, 0, 0x40);
        c->sp = info - 0x40;
        c->x[0] = id, c->x[1] = credit ? me : max_id, c->x[2] = credit ? info : 0, c->x[3] = credit ? 0 : 1;
        g_ko_crediting = credit;
        f_70006b41c0(c);
        g_ko_crediting = 0;
        c->x[0] = mem_q(mem_q(0x700277ca80ull) + 0x18) + 0x390ull * id + 0xc8f10;
        f_70006b6990(c);
        *(uint16_t *)(uintptr_t)(rec + 0xe) = 0xc8, *(uint16_t *)(uintptr_t)(rec + 0x1c) = 0xc8;
        c->x[0] = id;
        f_70006b6b00(c);
        c->x[0] = id, c->x[1] = 1, c->x[2] = 1;
        f_70006b9130(c);
        *c = saved;
        reinforce(c, g, rank);
        g_ko_counted[id] = 1;
        g_ko_done[g] |= 1u << rank, g_ko_done_ms[g][rank] = (uint32_t)t;
        if (logged < 200) logged++, rt_log("coop-ko: soldier %u (group %u rank %u) stood at 0 health without falling: taken off (%s, total here %u)",
                                           id, g, rank, credit ? "counted here" : "already counted", ko_total());
    }
}

// On by default (ACR_COOP_ANIM_FIX=0 turns it off). Seen in a test: the stand-in's pose froze while it kept sliding along with the
// friend. If the stand-in's animation clock (component +0x34, one per game frame) has not moved for 150 ms while the
// friend is being followed, the motion is started again.
static int anim_fix_enabled(void) {
    static int value = -1;
    if (value < 0) { const char *v = getenv("ACR_COOP_ANIM_FIX"); value = !(v && !strcmp(v, "0")); }   // on unless set to 0
    return value;
}
static void stand_anim_watchdog(Cpu *c) {
    static uint64_t last_comp, last_change, last_restart, last_pos_ms;
    static float last_frame, last_pos[3];
    static int moving, fast;
    uint64_t comp = g_solo_stand_comp, t = now_ms();
    float frame;
    if (!comp || !motion_ready(comp) || !mem_get(comp + 0x30, &frame, 4)) { last_comp = 0; return; }
    // Is the friend moving? (3 units in 100 ms or more; "fast" is 15 units or more, a dash)
    if (t - last_pos_ms >= 100) {
        float dx = g_solo_remote[0] - last_pos[0], dz = g_solo_remote[2] - last_pos[2];
        float d2 = dx * dx + dz * dz;
        moving = d2 > 3.f * 3.f;
        fast = d2 > 15.f * 15.f;
        memcpy(last_pos, g_solo_remote, sizeof last_pos), last_pos_ms = t;
    }
    // Seen in a test: walk and run stop on their last image (the clip is over, nothing starts it again) while the
    // stand-in keeps sliding. A held idle pose is normal, so only look while the friend is moving.
    if (comp != last_comp || frame != last_frame || !moving) { last_comp = comp, last_frame = frame, last_change = t; return; }
    if (t - last_change < 100 || t - last_restart < 250 || t - g_solo_remote_ms >= 500) return;
    last_restart = t;
    uint32_t d[2] = {0, 0};
    motion_current(comp, d);
    // Walk and run are always looped again. Other motions only while the friend moves slowly: a state such as 86 is
    // played at a speed that follows the friend's speed in the real game, and the stand-in reached the end of the clip and
    // held it (seen in a test); a dash that ends on its last image is not a fault, and starting it again replayed it.
    // 951/86, 111 and 115 are sprint motions: tests with F9 marks showed the stand-in held their last image while the
    // friend kept running, so they are looped here as well.
    if (!(d[0] == 951 && (d[1] == 4 || d[1] == 5 || d[1] == 86 || d[1] == 111 || d[1] == 115)) && fast) {
        static unsigned logged;
        if (logged++ < 20) rt_log("coop-solo: stand-in image stuck at %.0f on motion %u/%u while the friend moves, left alone", frame, d[0], d[1]);
        return;
    }
    g_anim_restarts++;
    rt_log("coop-solo: stand-in image stuck at %.0f on motion %u/%u while the friend moves, motion started again", frame, d[0], d[1]);
    puppet_apply(c, comp, 1);
}

void coop_motion_frame(Cpu *c) {
    if (beast_mission(NULL, NULL)) return;
    if (!g_solo_on) return;
    try_true_solo_spawn(c);
    ko_frame(c);
    groups_frame(c);
    zombies_frame(c);
    squads_frame(c);
    g_motion_frames++;
    if (g_solo_stand_obj && mem_q(g_solo_stand_obj) == g_solo_stand_vt && now_ms() - g_solo_remote_ms < 500 && !ally_smoothing_enabled())
        puppet_follow(g_solo_stand_obj, g_solo_stand_off, g_solo_remote, g_solo_remote_yaw);
    else if (g_solo_stand_obj && mem_q(g_solo_stand_obj) == g_solo_stand_vt && now_ms() - g_solo_remote_ms < 500) {
        float target[3], yaw;
        lock();
        memcpy(target, g_solo_remote, sizeof target); yaw = g_solo_remote_yaw;
        if (ally_smoothing_enabled()) ally_smoothing_sample(&g_ally_smoothing, now_ms(), target, &yaw);
        unlock();
        puppet_follow(g_solo_stand_obj, g_solo_stand_off, target, yaw);
    }
    puppet_apply(c, g_solo_stand_comp, 0);
    if (anim_fix_enabled()) stand_anim_watchdog(c);
    int bomb_restart = g_bomb_restart;
    g_bomb_restart = 0;
    puppet_apply(c, g_bomb_puppet, bomb_restart);
    for (int k = 0; k < OFFICERS; k++) {
        if (!g_off[k].follow) continue;
        int restart = g_off[k].restart;
        g_off[k].restart = 0;
        puppet_apply(c, g_off[k].motion_comp, restart);
    }
}

// f_7000095110(.., position component) moves a character with its own animation, after we have placed it: during a dodge
// the stand-in then flickers between the two places (found with "dodge" in coop-watch.txt). Run it, then put the stand-in
// back where the friend is.
void f_7000095110(Cpu *c);
static __thread int g_stepping;
static unsigned g_steps, g_step_fixes;
static float g_step_far;

int coop_on_step(Cpu *c) {
    if (beast_mission(NULL, NULL)) return 0;
    uint64_t obj = g_solo_stand_obj, comp = c->x[1];
    if (!g_solo_on || g_stepping || !obj || comp != obj + g_solo_stand_off) return 0;
    g_stepping = 1;
    f_7000095110(c);
    g_stepping = 0;
    g_steps++;
    float at[3];
    if (mem_q(obj) == g_solo_stand_vt && now_ms() - g_solo_remote_ms < 500 && mem_get(comp + 0x20, at, sizeof at)) {
        float target[3], yaw;
        if (ally_smoothing_enabled()) {
            lock();
            memcpy(target, g_solo_remote, sizeof target); yaw = g_solo_remote_yaw;
            ally_smoothing_sample(&g_ally_smoothing, now_ms(), target, &yaw);
            unlock();
        } else { memcpy(target, g_solo_remote, sizeof target); yaw = g_solo_remote_yaw; }
        float dx = at[0] - target[0], dz = at[2] - target[2], d = dx * dx + dz * dz;
        if (d > 50.f * 50.f) g_step_fixes++;
        if (d > g_step_far) g_step_far = d;
        puppet_follow(obj, g_solo_stand_off, target, yaw);
    }
    return 1;
}

static void motion_log(uint32_t bank, uint32_t motion) {
    rt_log("coop-solo: stand-in steps %u | put back %u | furthest %.0f", g_steps, g_step_fixes, __builtin_sqrtf(g_step_far));
    g_steps = g_step_fixes = 0, g_step_far = 0;
    if (rootmotion_enabled()) rt_log("coop-solo: follow soft %u hard %u", g_follow_soft, g_follow_hard);
    g_follow_soft = g_follow_hard = 0;
    uint32_t d[2] = {0, 0};
    if (g_solo_stand_comp) motion_current(g_solo_stand_comp, d);
    rt_log("coop-solo: motion me %u/%u | friend %u/%u %s | stand-in %u/%u | frames %u sets %u swaps %u drops %u", bank, motion,
           g_solo_remote_bank, g_solo_remote_motion, motion_find(g_solo_remote_bank, g_solo_remote_motion) ? "known" : "unknown", d[0], d[1], g_motion_frames,
           g_motion_sets, g_motion_swaps, g_motion_drops);
    g_motion_frames = g_motion_sets = g_motion_swaps = g_motion_drops = 0;
}

// Called at the start of the game's "remove entity" function (f_700004fc10, patched in the generated C). Logs when a
// playable character leaves the scene, with the caller. Returns 1 to keep the entity (not used yet).
int coop_on_despawn(uint64_t entity, uint64_t lr, uint64_t fp) {
    if (beast_mission(NULL, NULL)) return 0;
    uint32_t character = 0, unit = 0;
    if (!g_solo_on || !mem_get(entity + ENT_CHARACTER, &character, 4) || !mem_get(entity + 0x74, &unit, 4)) return 0;
    if (character && character < 100 && unit < 40) {
        char chain[256];
        int n = snprintf(chain, sizeof chain, "%llx", (unsigned long long)lr);
        for (int i = 0; i < 8 && fp && n < (int)sizeof chain - 20; i++) {   // the game's frame records: {fp, lr}
            uint64_t ret = mem_q(fp + 8);
            if (!ret) break;
            n += snprintf(chain + n, sizeof chain - n, " < %llx", (unsigned long long)ret);
            fp = mem_q(fp);
        }
        rt_log("coop-solo: removing character %u (unit %u) chain %s", character, unit, chain);
    }
    return 0;
}

// Called at the start of the unit manager's "take this one off the field" (f_700072a930, patched in the generated C; the
// argument is the entity id). In solo co-op the playable characters stay, so the friend's stand-in never disappears.
// Only the unit manager (f_700072b290, returns to 0x700072b550 / 0x700072b734) unloads allies for being far away: that
// is what is refused. The other callers swap a character's copies when you switch, and must go through.
int coop_keep_unit(uint32_t id, uint64_t lr) {
    if (beast_mission(NULL, NULL)) return 0;
    static uint8_t logged[1024];
    uint32_t character = 0, unit = 0;
    if (!g_solo_on || id >= 1024 || (lr != 0x700072b550ull && lr != 0x700072b734ull)) return 0;
    uint64_t table[1024];
    if (!mem_get(mem_q(0x700277ca68ull) + 0x138, table, sizeof table)) return 0;
    uint64_t entity = table[id];
    if (!entity || !mem_get(entity + ENT_CHARACTER, &character, 4) || !mem_get(entity + 0x74, &unit, 4)) return 0;
    if (!character || character >= 100 || unit >= 32) return 0;
    // Only the hero standing in for the friend is kept. The game's other allies come and go as it decides: a hero who
    // joins in the middle of a mission (Daruk in a story mission) was kept as a computer ally and never became playable.
    if (entity != g_solo_stand_obj && character != g_solo_remote_char) return 0;
    for (uint32_t i = 0; i < 1024; i++) {   // another copy is already there: this one may go
        uint32_t c = 0, u = 0;
        if (i != id && table[i] && table[i] != entity && mem_get(table[i] + ENT_CHARACTER, &c, 4) && c == character &&
            mem_get(table[i] + 0x74, &u, 4) && u == unit)   // a clone has another unit number: it does not count
            return 0;
    }
    if (!logged[id]) {
        logged[id] = 1;
        rt_log("coop-solo: keeping character %u (unit %u, id %u) on the field (caller %#llx)", character, unit, id,
               (unsigned long long)lr);
    }
    return 1;
}

void coop_net_set_solo(int on) {
    g_solo_on = on;
    g_solo_stand_obj = 0;
    rt_log("coop-solo: %s", on ? "ON" : "OFF");
}
int coop_net_solo(void) { return g_solo_on; }

// every npad poll: read packets, greet the host (guest) until linked, resend a pending control message
// Research tool: who reads or writes a guest word. The file "coop-watch.txt" next to the game lists up to four hex
// addresses (4-byte words); they are put in the CPU's debug registers of every thread of this process (no debugger),
// and each distinct code address that touches one is logged once with its count. An empty or missing file disarms.
#include <tlhelp32.h>
#define WATCH_HITS 256
static uint64_t g_watch_addr[4];
static struct { volatile LONG64 rip; volatile LONG n; int slot, logged; } g_watch_hit[WATCH_HITS];
// "dodge" in coop-watch.txt: watch only writes to the stand-in's position, and keep the code that writes a place far from
// where the friend is.
static volatile int g_watch_dodge;

static LONG CALLBACK watch_veh(EXCEPTION_POINTERS *e) {
    CONTEXT *x = e->ContextRecord;
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(x->Dr6 & 15)) return EXCEPTION_CONTINUE_SEARCH;
    int slot = x->Dr6 & 1 ? 0 : x->Dr6 & 2 ? 1 : x->Dr6 & 4 ? 2 : 3;
    LONG64 rip = (LONG64)x->Rip;
    if (g_watch_dodge) {
        const volatile float *p = (const volatile float *)(uintptr_t)g_watch_addr[slot];
        float dx = p[0] - g_solo_remote[0], dz = p[2] - g_solo_remote[2];
        if (!(dx * dx + dz * dz > 200.f * 200.f)) { x->Dr6 = 0; return EXCEPTION_CONTINUE_EXECUTION; }
    }
    for (unsigned i = (unsigned)(rip >> 1) % WATCH_HITS, k = 0; k < WATCH_HITS; i = (i + 1) % WATCH_HITS, k++) {
        LONG64 was = InterlockedCompareExchange64(&g_watch_hit[i].rip, rip, 0);
        if (!was) g_watch_hit[i].slot = slot;
        if (!was || was == rip) { InterlockedIncrement(&g_watch_hit[i].n); break; }
    }
    x->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static DWORD WINAPI watch_arm(LPVOID unused) {
    (void)unused;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te = {.dwSize = sizeof te};
    int done = 0;
    if (snap == INVALID_HANDLE_VALUE) return 0;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
        if (!th) continue;
        if (SuspendThread(th) != (DWORD)-1) {
            CONTEXT x = {.ContextFlags = CONTEXT_DEBUG_REGISTERS};
            if (GetThreadContext(th, &x)) {
                x.Dr0 = g_watch_addr[0], x.Dr1 = g_watch_addr[1], x.Dr2 = g_watch_addr[2], x.Dr3 = g_watch_addr[3];
                x.Dr6 = 0, x.Dr7 = 0;
                for (int i = 0; i < 4; i++)   // enable, break on read or write (dodge: write), 4 bytes
                    if (g_watch_addr[i]) x.Dr7 |= (1ull << (2 * i)) | ((g_watch_dodge ? 0xDull : 0xFull) << (16 + 4 * i));
                if (SetThreadContext(th, &x)) done++;
            }
            ResumeThread(th);
        }
        CloseHandle(th);
    }
    CloseHandle(snap);
    rt_log("coop-watch: armed on %d threads: %llx %llx %llx %llx", done, (unsigned long long)g_watch_addr[0],
           (unsigned long long)g_watch_addr[1], (unsigned long long)g_watch_addr[2], (unsigned long long)g_watch_addr[3]);
    return 0;
}

static void watch_tick(void) {
    static uint64_t next, rearm;
    static int added;
    uint64_t t = GetTickCount64();
    if (t < next) return;
    next = t + 500;
    uint64_t want[4] = {0};
    FILE *f = fopen("coop-watch.txt", "r");
    if (f) {
        unsigned long long v;
        char word[8] = {0};
        int dodge = fscanf(f, "%7s", word) == 1 && !strcmp(word, "dodge");
        rewind(f);
        g_watch_dodge = dodge;
        if (!dodge)
            for (int i = 0; i < 4 && fscanf(f, "%llx", &v) == 1; i++) want[i] = v;
        else if (g_solo_stand_obj) {
            uint64_t at = g_solo_stand_obj + g_solo_stand_off;
            want[0] = at + 0x20, want[1] = at + 0xf0, want[2] = at + 0x100, want[3] = at + 0x110;
        }
        fclose(f);
    }
    int changed = memcmp(want, g_watch_addr, sizeof want) != 0;
    if (!added && !want[0]) return;
    if (!added) AddVectoredExceptionHandler(1, watch_veh), added = 1;
    if (changed || (g_watch_addr[0] && t >= rearm)) {   // again now and then, for threads started since
        memcpy(g_watch_addr, want, sizeof want);
        rearm = t + 5000;
        if (changed) memset(g_watch_hit, 0, sizeof g_watch_hit);
        HANDLE th = CreateThread(NULL, 0, watch_arm, NULL, 0, NULL);
        if (th) CloseHandle(th);
    }
    uint64_t base = (uint64_t)(uintptr_t)GetModuleHandleW(NULL);
    for (int i = 0; i < WATCH_HITS; i++)
        if (g_watch_hit[i].rip && !g_watch_hit[i].logged) {
            g_watch_hit[i].logged = 1;
            rt_log("coop-watch: word %d touched by code +%llx", g_watch_hit[i].slot,
                   (unsigned long long)((uint64_t)g_watch_hit[i].rip - base));
        }
}

// The battle HUD's "start two-player" prompt (blue L icon and its bar): marked hidden, as the game does once it closes.
static void two_player_prompt_hide(void) {
    uint64_t ui = mem_q(0x700277caa8ull), prompt = ui ? mem_q(ui + 0x278) : 0;
    uint8_t flags;
    if (!prompt || mem_q(prompt) != 0x70026b39f8ull || !mem_get(prompt + 0x28, &flags, 1) || !(flags & 0xc)) return;
    flags = 0x60;
    mem_put(prompt + 0x28, &flags, 1);
}

// Sends my health and gauges ten times a second and prepares the friend's panel for the render thread.
static void friend_tick(void) {
    static uint64_t sent_ms;
    uint64_t t = now_ms();
    uint64_t players = mem_q(mem_q(0x700277ca80ull) + 0x10), stat = players ? mem_q(players + 0x2990) : 0;
    uint64_t rec = stat ? mem_q(stat + 8) : 0, ui = mem_q(0x700277caa8ull), hud = ui ? mem_q(ui + 0x20) : 0;
    Vitals v = {0};
    uint8_t active = 0, flags = 0, ready = 0;
    int in_battle = hud && mem_q(hud) == 0x70026ba050ull;
    int mine = in_battle && rec && mem_get(rec + 4, &v.unit, 4) && mem_get(rec + 0x28, &v.hp, 8) &&
               mem_get(rec + 0x4c, &v.special, 8) && mem_get(rec + 0xd4, &v.own, 4) && v.unit >= 1 && v.unit <= 24 &&
               v.hp_max >= 1 && v.hp_max <= 100000 && v.hp >= 0 && v.special_max == 1000000;
    // a full special gauge: the game empties the counter and raises the "ready" byte beside it
    if (mine && mem_get(rec + 0x54, &ready, 1) && ready) v.special = v.special_max;
    int shown = in_battle && mem_get(hud + 9, &active, 1) && mem_get(hud + 0x28, &flags, 1) && active && (flags & 0xc);
    int hud_up = shown;
    // the map / pause screens and the other windows are drawn over the HUD without hiding it: nothing of ours over them
    for (unsigned at = 0x28; shown && at <= 0x270; at = at == 0x28 ? 0x38 : at == 0x38 ? 0x220 : at + 8) {
        uint64_t window = mem_q(ui + at), table = window ? mem_q(window) : 0;
        uint8_t state = 0;
        if (table >= 0x7000000000ull && table < 0x7100000000ull && mem_get(window + 0x28, &state, 1) && (state & 0xc))
            shown = 0;
    }
    // The switch list, logged whenever it changes, so that a switch the game refuses can be understood from game.log:
    // unit, state (0/1: a player, 2+: computer), the four availability bytes (a 0 hides the portrait), and the game's
    // flags that forbid any switch.
    if (in_battle && players) {
        static char last[256];
        static unsigned lines;
        char now[256];
        uint32_t count = 0;
        uint64_t root = mem_q(mem_q(0x700277ca80ull));
        uint8_t lock3 = 0;
        int n = 0;
        mem_get(players + 0x29d4, &count, 4);
        if (root) mem_get(root + 3, &lock3, 1);
        n += snprintf(now + n, sizeof now - n, "%u hero(es), flags %llx/%x:", count, (unsigned long long)mem_q(root), lock3);
        for (uint32_t i = 0; i < count && i < 4 && n < (int)sizeof now - 40; i++) {
            uint64_t r = mem_q(players + 0x29a0 + 8ull * i);
            uint32_t u = 0, st = 0;
            uint8_t av[4] = {0};
            if (r) mem_get(r + 4, &u, 4), mem_get(r + 8, &st, 4), mem_get(r + 0x22, av, 4);
            n += snprintf(now + n, sizeof now - n, " [unit %u state %u avail %u%u%u%u%s]", u, st, av[0], av[1], av[2], av[3],
                          r == rec ? " me" : u == g_friend_vitals.unit ? " friend" : "");
        }
        if (strcmp(now, last) && lines < 400) lines++, strcpy(last, now), rt_log("coop-switch: list %s", now);
    }
    g_my_paused = hud_up && !shown;   // a menu is drawn over the battle
    lock();
    if (mine && g_peer_known && t - sent_ms >= 100) {
        char pk[sizeof(Hdr) + sizeof(Vitals)];
        Hdr h = {MAGIC, 0, 22, 0, 0};
        memcpy(pk, &h, sizeof h);
        memcpy(pk + sizeof h, &v, sizeof v);
        sendto(g_sock, pk, sizeof pk, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        sent_ms = t;
    }
    const Vitals *f = &g_friend_vitals;
    // the friend gone quiet in the middle of a mission: the panel stays with the last values, marked "connection lost"
    int lost = g_friend_vitals_ms && t - g_friend_vitals_ms >= 3000 && t - g_friend_vitals_ms < 120000 && g_run_start;
    int on = shown && g_peer_known && f->unit && f->hp_max >= 1 && (t - g_friend_vitals_ms < 1500 || lost);
    if (on) {
        snprintf(g_panel.name, sizeof g_panel.name, "%s", g_friend_name[0] ? g_friend_name : "Ami");
        // the game's switch portraits: mine on top, then the other available heroes in the order of the switch list
        uint32_t count = 0, here = 0, unit = 0, avail = 0;
        mem_get(players + 0x29d4, &count, 4);
        count = count > 4 ? 4 : count;
        while (here < count && mem_q(players + 0x29a0 + 8ull * here) != rec) here++;
        g_panel.capsules = 1, g_panel.theirs = 0;
        for (uint32_t i = 1; here < count && i < count; i++) {
            uint64_t other = mem_q(players + 0x29a0 + 8ull * ((here + i) % count));
            if (!other || !mem_get(other + 0x22, &avail, 4) || avail != 0x01010101 || !mem_get(other + 4, &unit, 4)) continue;
            if (unit == f->unit) g_panel.theirs = g_panel.capsules;
            g_panel.capsules++;
        }
        g_panel.unit = f->unit, g_panel.hp = f->hp, g_panel.hp_max = f->hp_max, g_panel.own = f->own;
        g_panel.special = f->special_max > 0 ? (float)f->special / f->special_max : 0;
        g_panel.ping_ms = t - g_status_ms < 3000 ? g_ping_ms : -1;
        g_panel.paused = t - g_status_ms < 1500 && g_friend_paused;
        g_panel.ko = t - g_status_ms < 3000 ? g_friend_ko : -1;
        g_panel.lost = lost;
    }
    g_panel_on = on;
    unlock();
}

// Character switch: the hero the friend plays is locked. Called where a switch is asked for (f_7000704f10) and again
// before the hand-over (battle update, f_70008585c0). `slot` is the place asked for in the switch list. Returns the
// place to switch to (the next free hero if the one asked for is the friend's), or 4 = none, withdrawing the request.
uint32_t coop_on_switch(uint64_t players, uint32_t player, uint32_t slot) {
    if (coop_net_role() == COOP_OFF || player > 1 || slot > 3) return slot;
    uint32_t theirs = g_friend_vitals.unit, unit = 0, mine = 0, count = 0;
    uint64_t stat = mem_q(players + 0x2990 + 8ull * player), current = stat ? mem_q(stat + 8) : 0;
    uint64_t target = mem_q(players + 0x29a0 + 8ull * slot);
    // Leaving the hero the friend plays: the game builds that hero again as an ally, which then stands in for the friend.
    // Lend it the friend's equipment for that moment (given back by gear_tick a few seconds after).
    uint32_t leaving = 0, going = 0;
    if (g_solo_on && current && target && target != current && mem_get(current + 4, &leaving, 4) &&
        mem_get(target + 4, &going, 4) && going != theirs && leaving == theirs && g_gear.unit != leaving &&
        now_ms() - g_friend_vitals_ms < 5000 && (leaving == g_friend_gear_unit || leaving == g_friend_cur_unit)) {
        gear_lend(leaving);
        if (g_gear.unit == leaving) g_gear.setup = now_ms();
    }
    if (!theirs || now_ms() - g_friend_vitals_ms > 5000 || !current || !target || !mem_get(target + 4, &unit, 4) ||
        unit != theirs || !mem_get(current + 4, &mine, 4) || mine == theirs ||
        !mem_get(players + 0x29d4, &count, 4) || count > 4) return slot;
    uint32_t pick = 4;
    for (uint32_t k = 1; k < count && pick == 4; k++) {
        uint32_t i = (slot + k) % count, other = 0;
        uint64_t record = mem_q(players + 0x29a0 + 8ull * i);
        uint8_t ok[4] = {0};
        if (record && record != current && mem_get(record + 4, &other, 4) && other != theirs &&
            mem_get(record + 0x22, ok, 4) && ok[0] && ok[1] && ok[2] && ok[3]) pick = i;
    }
    mem_put(players + 0x29d8 + 4ull * player, &pick, 4);
    rt_log("coop-switch: hero %u is played by the friend, %s", (unsigned)theirs, pick < 4 ? "taking the next free one" : "staying");
    return pick;
}

// The name and bar the game draws over an ally's head are blue for everyone. The friend's get their player colour (host
// green, guest purple); the computer's allies keep theirs. The game repaints them each frame through the colour getters of
// its layout panes (hooked in f_70018d2270/80 and f_70018d7ba0/b0): for the friend's two panes the getter hands out a
// spare copy to paint on, and the pane keeps ours (with the game's own opacity). The copy must hold everything read
// through that pointer, not only the two colours: the strength values behind them decide how vivid or grey it looks.
uint64_t coop_label_color(uint64_t pane, uint64_t field) {
    static struct { uint64_t pane; uint32_t spare[32]; } slots[8];
    static unsigned next;
    if (!field || coop_net_role() == COOP_OFF) return field;
    char kind[28];
    uint64_t text_pane = pane - 0x20;
    if (!mem_get(pane - 0x20, kind, sizeof kind)) return field;
    if (!memcmp(kind, "btl_gauge_hp_boss_unit_base", 28)) text_pane -= 0x1620;
    else if (memcmp(kind, "tb_text_boss_name_F", 20)) return field;
    // the name this plate shows now: "^0n" + name
    wchar_t shown[16] = {0}, nick[NICK_BYTES] = {0}, hero[16] = {0};
    char table[512];
    if (!mem_get(text_pane, kind, 20) || memcmp(kind, "tb_text_boss_name_F", 20)) return field;
    uint64_t text = mem_q(text_pane - 0x48);   // the second string once there is one, the first until then
    if (!text) text = mem_q(text_pane - 0x80);
    if (!text || !mem_get(text, shown, 30) || shown[0] != L'^' || !shown[3]) return field;
    const wchar_t *label = shown + 3;
    uint32_t unit = g_friend_vitals.unit;
    if (!unit || unit > 24 || !mem_get(NAME_TABLE, table, sizeof table) || memcmp(table, "Link", 5)) return field;
    const char *entry = table, *end = table + sizeof table - 64;
    for (uint32_t i = 1; i < unit && entry < end; i++) entry += strnlen(entry, 64) + 1;
    if (entry >= end || !MultiByteToWideChar(CP_UTF8, 0, entry, -1, hero, 15)) return field;
    MultiByteToWideChar(CP_UTF8, 0, g_friend_name, -1, nick, NICK_BYTES - 1);
    size_t n = wcslen(label);   // a long nickname is cut to what the label holds
    int theirs = !wcscmp(label, hero) || (nick[0] && !wcsncmp(label, nick, n) && (n >= 3 || !nick[n]));
    unsigned i = 0;
    while (i < 8 && slots[i].pane != pane) i++;
    if (!theirs) {
        if (i < 8) slots[i].pane = 0;
        return field;
    }
    if (i == 8) {
        i = next++ % 8;
        if (!mem_get(field, slots[i].spare, sizeof slots[i].spare)) return field;
        slots[i].pane = pane;
        rt_log("coop-label: colouring the friend's %s", text_pane == pane - 0x20 ? "name" : "bar");
    }
    uint32_t rgb = coop_net_role() == COOP_HOST ? 0xff78cdu : 0x78e65au;   // bytes R, G, B
    uint32_t painted = (slots[i].spare[1] & 0xff000000u) | rgb;
    mem_put(field + 4, &painted, 4);
    if (!mem_get(field, slots[i].spare, sizeof slots[i].spare)) return field;
    return (uint64_t)(uintptr_t)slots[i].spare;
}

int coop_net_friend(CoopFriend *out) {
    if (!g_panel_on) return 0;
    lock();
    *out = g_panel;
    unlock();
    return 1;
}

int coop_net_ping(void) { return g_status_ms && now_ms() - g_status_ms < 3000 ? g_ping_ms : -1; }
int coop_net_can_join(void) { return g_solo_on && g_solo_have_remote && now_ms() - g_solo_remote_ms < 500 && g_my_obj; }
void coop_net_join_friend(void) { if (coop_net_can_join()) g_join_req = 1; }

void coop_net_tick(void) {
    watch_tick();
    gear_tick();
    if (coop_net_role() == COOP_OFF) {
        static uint64_t closed_ms;
        g_panel_on = 0;
        if (now_ms() - closed_ms >= 1000) closed_ms = now_ms(), open_missions(0), labels_restore();   // after a disconnect
        return;
    }
    two_player_prompt_hide();
    friend_tick();
    lock();
    drain();
    uint64_t t = now_ms();
    if (g_role == COOP_GUEST && t - g_hello_ms > (g_live ? 1000 : 200)) { g_hello_ms = t; send_ctl(CTL_HELLO); }
    if (g_role == COOP_HOST && g_sv_state == 1 && g_peer_known && t - g_sv_ms > 40) {
        g_sv_ms = t;
        uint32_t nch = (uint32_t)((g_sv_n + CHUNK - 1) / CHUNK), total = (uint32_t)g_sv_n;
        for (uint32_t c = g_sv_next; c < nch && c < g_sv_next + WIN; c++) {
            char pk[sizeof(Hdr) + 4 + CHUNK];
            size_t len = g_sv_n - (size_t)c * CHUNK; if (len > CHUNK) len = CHUNK;
            Hdr h = {MAGIC, c, 3, 0, (uint16_t)len};
            memcpy(pk, &h, sizeof h); memcpy(pk + sizeof h, &total, 4); memcpy(pk + sizeof h + 4, g_sv_buf + (size_t)c * CHUNK, len);
            sendto(g_sock, pk, (int)(sizeof h + 4 + len), 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        }
    }
    if (g_role == COOP_HOST && g_mission_out_seq && g_peer_known && t - g_mission_sent_ms >= 150) {
        char packet[sizeof(Hdr) + 4];
        Hdr h = {MAGIC, g_mission_out_seq, 5, 0, 0};
        memcpy(packet, &h, sizeof h); memcpy(packet + sizeof h, &g_mission_out_id, 4);
        sendto(g_sock, packet, sizeof packet, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        g_mission_sent_ms = t;
    }
    if (g_pending) {
        if (t - g_ctrl_since > 4000) { g_pending = 0; rt_log("coop-net: the peer did not answer the sync request"); }
        else if (t - g_ctrl_ms > 150) { g_ctrl_ms = t; send_ctl(g_pending); }
    }
    static uint64_t unit_ms, open_ms;
    if (t - open_ms >= 1000) open_ms = t, open_missions(g_solo_on && g_peer_known && !g_synced);
    uint32_t unit = g_solo_on && g_peer_known && t - unit_ms >= 500 ? party_unit() : 0;
    if (unit) {
        char pk[sizeof(Hdr) + 8 + WEAPON_ROW] = {0};
        Hdr uh = {MAGIC, 0, 11, 0, 0};
        memcpy(pk, &uh, sizeof uh); memcpy(pk + sizeof uh, &unit, 4);
        if (g_gear.unit != unit) {   // nothing is sent about a character whose equipment is lent
            uint64_t at = gear_at(unit);
            uint8_t row[WEAPON_ROW];
            if (at && mem_get(at, pk + sizeof uh + 4, 3)) pk[sizeof uh + 7] = 1;
            if (weapon_of(unit, row)) memcpy(pk + sizeof uh + 8, row, WEAPON_ROW);
        }
        sendto(g_sock, pk, sizeof pk, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        unit_ms = t;
    }
    static uint64_t meal_ms;
    if (g_peer_known && t - meal_ms >= 500) {
        meal_ms = t;
        uint64_t entry = mem_q(mem_q(mem_q(0x700277ca50ull) + 0x10) + 0x2b * 8), x = mem_q(entry + 8);
        uint64_t party = mem_q(x + 0x10) ? mem_q(mem_q(x + 8)) : 0;
        uint8_t meal = 0, team[4];
        // only on the map (no mission running) and with a readable party (its four units are below 40)
        if (party && !g_run_start && mem_get(party + 0x9d8, team, 4) && team[0] && team[0] < 40 && mem_get(party + 0xa1d, &meal, 1)) {
            if (meal != g_meal_borrowed) g_meal_borrowed = 0;   // a dish of my own (or none) since
            uint8_t fresh = t - g_friend_meal_ms < 2000 ? g_friend_meal : 0;
            if (!meal && fresh && fresh < 64) {
                mem_put(party + 0xa1d, &fresh, 1), g_meal_borrowed = meal = fresh;
                rt_log("coop-meal: the friend chose dish %u: chosen here too", fresh);
            } else if (meal && meal == g_meal_borrowed && t - g_friend_meal_ms < 2000 && fresh != meal) {
                uint8_t none = 0;
                mem_put(party + 0xa1d, &none, 1), g_meal_borrowed = 0, meal = 0;
                rt_log("coop-meal: the friend dropped their dish: dropped here too");
            }
            char pk[sizeof(Hdr) + 4] = {0};
            Hdr mh = {MAGIC, 0, 25, 0, 0};
            memcpy(pk, &mh, sizeof mh);
            pk[sizeof mh] = (char)(meal != g_meal_borrowed ? meal : 0);
            sendto(g_sock, pk, sizeof pk, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        }
    }
    static uint64_t status_ms;
    if (g_peer_known && t - status_ms >= 250) {
        char pk[sizeof(Hdr) + sizeof(Status)];
        Hdr sh = {MAGIC, 0, 24, 0, 0};
        uint64_t players = mem_q(mem_q(0x700277ca80ull) + 0x10), stat = players ? mem_q(players + 0x2990) : 0;
        Status st = {(uint32_t)t ? (uint32_t)t : 1, g_status_echo, g_status_echo ? (uint32_t)(t - g_status_echo_ms) : 0,
                     (uint8_t)g_my_paused, (uint8_t)(stat != 0 && g_run_start != 0), 0, -1};
        if (stat) mem_get(stat + 0x14, &st.ko, 4);
        memcpy(pk, &sh, sizeof sh), memcpy(pk + sizeof sh, &st, sizeof st);
        sendto(g_sock, pk, sizeof pk, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        status_ms = t;
    }
    static uint64_t cur_ms;
    if (g_solo_on && g_peer_known && t - cur_ms >= 500) {   // the hero I play now (stream 23)
        uint64_t players = mem_q(mem_q(0x700277ca80ull) + 0x10), stat = players ? mem_q(players + 0x2990) : 0;
        uint64_t rec = stat ? mem_q(stat + 8) : 0;
        uint32_t now_unit = 0;
        cur_ms = t;
        if (rec && mem_get(rec + 4, &now_unit, 4) && now_unit >= 1 && now_unit < 40 && g_gear.unit != now_unit) {
            char pk[sizeof(Hdr) + 8 + WEAPON_ROW] = {0};
            Hdr gh = {MAGIC, 0, 23, 0, 0};
            uint64_t at = gear_at(now_unit);
            uint8_t row[WEAPON_ROW];
            memcpy(pk, &gh, sizeof gh); memcpy(pk + sizeof gh, &now_unit, 4);
            if (at && mem_get(at, pk + sizeof gh + 4, 3)) pk[sizeof gh + 7] = 1;
            if (weapon_of(now_unit, row)) memcpy(pk + sizeof gh + 8, row, WEAPON_ROW);
            if (pk[sizeof gh + 7]) sendto(g_sock, pk, sizeof pk, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        }
    }
    static uint64_t name_ms;
    if (g_solo_on && g_peer_known && t - name_ms >= 1000) {
        char pk[sizeof(Hdr) + NICK_BYTES] = {0};
        Hdr nh = {MAGIC, 0, 14, 0, 0};
        const char *mine = cfg_get("ACR_COOP_NAME");
        memcpy(pk, &nh, sizeof nh);
        if (mine) strncpy(pk + sizeof nh, mine, NICK_BYTES - 1);
        sendto(g_sock, pk, sizeof pk, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        name_ms = t;
    }
    int solo = !g_synced;
    unlock();
    if (solo && !beast_mission(NULL, NULL)) solo_frame();
}

// Called at the map scene's virtual update, on the game's own thread. The state and offsets are for build C3CF52BF2B05D731.
static uint64_t g_launch_sheet_ms;
static uint32_t g_launch_sheet_id;
void coop_net_mission_frame(uint64_t scene) {
    if (!scene || coop_net_role() == COOP_OFF) return;
    // The address is supplied by the game as this pointer at its map virtual method.
    volatile uint8_t *o = (volatile uint8_t *)(uintptr_t)scene;
    if (*(volatile uint64_t *)(o + 0) != 0x700265bb98ull) return;
    uint32_t state = *(volatile uint32_t *)(o + 0x10);
    // Research for the guest's launch cinematic: each change of the map's state, with the mission field.
    static uint32_t logged_state = ~0u;
    static unsigned state_lines;
    if (state != logged_state && state_lines < 400) {
        state_lines++, logged_state = state;
        rt_log("coop-mission: map state %u (mission field %u)", state, *(volatile uint32_t *)(o + 0xa8));
    }
    lock();
    drain();
    if (g_role == COOP_HOST && g_live && !g_synced && state == 11 && g_map_previous != 11) {
        uint32_t id = *(volatile uint32_t *)(o + 0xa8);
        if (id >= 1 && id <= 399) {
            if (!++g_mission_seq) ++g_mission_seq;
            g_mission_out_seq = g_mission_seq; g_mission_out_id = id; g_mission_sent_ms = 0;
            rt_log("coop-mission: host launched mission %u (seq %u)", (unsigned)id, (unsigned)g_mission_seq);
        }
    }
    if (g_role == COOP_GUEST && g_live && !g_synced && state == 7 && g_mission_in_seq) {
        uint32_t seq = g_mission_in_seq, id = g_mission_in_id;
        // Reuse the game's own scene-preparation state; write the state last.
        *(volatile uint32_t *)(o + 0xa8) = id;
        *(volatile uint8_t *)(o + 0x94) = 0;
        *(volatile uint32_t *)(o + 0x9c) = 0;
        // ACR_COOP_LAUNCH_STATE: the state the guest is put in (11 by default, the one the host is seen entering; an
        // earlier one may play the launch cinematic)
        const char *launch = getenv("ACR_COOP_LAUNCH_STATE");
        uint32_t target = launch && atoi(launch) > 7 && atoi(launch) < 20 ? (uint32_t)atoi(launch) : 11;
        *(volatile uint32_t *)(o + 0x10) = target;
        if (target == 14) g_launch_sheet_ms = now_ms(), g_launch_sheet_id = id;   // then confirmed below
        g_mission_done_seq = seq; g_mission_in_seq = 0;
        Hdr ack = {MAGIC, seq, 6, 0, 0};
        sendto(g_sock, (const char *)&ack, sizeof ack, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
        rt_log("coop-mission: starting host's mission %u (seq %u)", (unsigned)id, (unsigned)seq);
    }
    // Experiment (ACR_COOP_LAUNCH_STATE=14): the guest is put on the mission sheet as the host was, then, 0.8 s later, on
    // state 8 as if "start" had been pressed: the host's own path (14 -> 8 -> 11), which plays the launch cinematic.
    if (g_launch_sheet_ms && state == 14 && now_ms() - g_launch_sheet_ms >= 800) {
        if (*(volatile uint32_t *)(o + 0xa8) == g_launch_sheet_id) {
            *(volatile uint32_t *)(o + 0x10) = 8;
            rt_log("coop-mission: mission sheet shown, going on to the launch (state 8)");
        }
        g_launch_sheet_ms = 0;
    } else if (g_launch_sheet_ms && state != 14 && now_ms() - g_launch_sheet_ms > 3000) g_launch_sheet_ms = 0;
    g_map_previous = state;
    unlock();
}

// menu: ask both games to enter (on) or leave (off) lockstep; each applies it on the peer's acknowledgement
void coop_net_request_sync(int on) {
    if (coop_net_role() == COOP_OFF) return;
    lock();
    if (!g_live) rt_log("coop-net: no link yet, sync request ignored");
    else if (on) { g_pending = CTL_ON; g_ctrl_since = g_ctrl_ms = now_ms(); send_ctl(CTL_ON); }
    else { if (g_synced) apply_sync(0); g_pending = CTL_OFF; g_ctrl_since = g_ctrl_ms = now_ms(); send_ctl(CTL_OFF); }
    unlock();
}

void coop_net_step(int stream, int local, uint64_t *buttons, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    if (coop_net_role() == COOP_OFF) return;
    lock();
    drain();
    if (!g_synced) { unlock(); return; }   // free play: the caller keeps its own pad
    uint32_t k = g_step[stream]++;
    static uint64_t last_log;
    if (now_ms() - last_log > 3000) {
        last_log = now_ms();
        rt_log("coop-net: steps p1=%u p2=%u stalls=%u", g_step[0], g_step[1], (unsigned)g_stalls);
    }
    if (local) {
        Samp s = {*buttons, *lx, *ly, *rx, *ry};
        g_ring[stream][k % RING] = s;
        g_tag[stream][k % RING] = k + 1;
        send_pkt(stream, k);
    }
    Samp out = {0};
    if (k >= g_delay) {
        uint32_t want = k - (uint32_t)g_delay;
        uint64_t t0 = now_ms();
        while (g_tag[stream][want % RING] != want + 1 && !g_lost) {
            if (now_ms() - t0 > WAIT_MS) {
                g_lost = 1, g_stalls++;
                rt_log("coop-net: no input from the peer for %d ms (stream %d step %u): continuing without it", WAIT_MS,
                       stream, k);
                break;
            }
            unlock();
            Sleep(1);
            lock();
            drain();
        }
        if (g_tag[stream][want % RING] == want + 1) out = g_ring[stream][want % RING];
    }
    *buttons = out.buttons, *lx = out.lx, *ly = out.ly, *rx = out.rx, *ry = out.ry;
    unlock();
}

#else
int coop_net_local_ok(void) { return 1; }
void coop_beast_mix(uint64_t *b, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) { (void)b; (void)lx; (void)ly; (void)rx; (void)ry; }
int coop_net_host(int p) { (void)p; return 0; }
int coop_net_join(const char *i, int p) { (void)i, (void)p; return 0; }
void coop_net_stop(void) {}
int coop_net_state(void) { return 0; }
int coop_net_role(void) { return COOP_OFF; }
int coop_net_synced(void) { return 0; }
void coop_net_set_solo(int on) { (void)on; }
int coop_net_solo(void) { return 0; }
int coop_keep_unit(uint32_t id, uint64_t lr) { (void)id, (void)lr; return 0; }
int coop_on_despawn(uint64_t e, uint64_t lr, uint64_t fp) { (void)e, (void)lr, (void)fp; return 0; }
void coop_on_hp(Cpu *c) { (void)c; }
int coop_net_friend(CoopFriend *out) { (void)out; return 0; }
int coop_net_ping(void) { return -1; }
int coop_net_can_join(void) { return 0; }
void coop_net_join_friend(void) {}
uint64_t coop_label_color(uint64_t p, uint64_t f) { (void)p; return f; }
uint32_t coop_on_switch(uint64_t p, uint32_t n, uint32_t s) { (void)p, (void)n; return s; }
void coop_on_hit(Cpu *c) { (void)c; }
int coop_on_ko(Cpu *c) { (void)c; return 0; }
int coop_on_squad(Cpu *c) { (void)c; return 0; }
void coop_on_battle_setup(Cpu *c) { (void)c; }
void coop_before_mission_record(Cpu *c) { (void)c; }
void coop_after_mission_record(Cpu *c) { (void)c; }
int coop_on_motion(Cpu *c) { (void)c; return 0; }
void coop_motion_frame(Cpu *c) { (void)c; }
int coop_on_step(Cpu *c) { (void)c; return 0; }
void coop_on_event_cmd(Cpu *c) { (void)c; }
int coop_on_event_check(Cpu *c) { (void)c; return 0; }
int coop_net_send_save(void) { return 0; }
int coop_net_save_progress(void) { return -1; }
void coop_net_mission_frame(uint64_t scene) { (void)scene; }
void coop_net_tick(void) {}
void coop_net_request_sync(int on) { (void)on; }
void coop_net_step(int s, int l, uint64_t *b, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    (void)s, (void)l, (void)b, (void)lx, (void)ly, (void)rx, (void)ry;
}
#endif


