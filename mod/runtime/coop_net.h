// Online co-op (study): UDP exchange of the two players' pad states between two game instances.
// ACR_COOP_NET=host:<port>        this PC is player 1 and waits for the guest
// ACR_COOP_NET=join:<ip>:<port>   this PC is player 2 and talks to the host (Radmin VPN address works)
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { COOP_OFF = 0, COOP_HOST = 1, COOP_GUEST = 2 };

int coop_net_host(int port);                 // start hosting (menu); 1 on success
int coop_net_join(const char *ip, int port); // join a host (menu); 1 on success
void coop_net_stop(void);                    // back to local play
int coop_net_state(void);                    // 0 off, 1 waiting for the peer, 2 connected
// ACR_COOP_FOCUS=1 (two instances on one PC): local pad and keyboard only count while this game's window is in front
int coop_net_local_ok(void);
int coop_net_role(void);   // COOP_OFF unless ACR_COOP_NET is set and the socket opened
int coop_net_send_save(void);                 // host: send the host's save file to the guest; 1 if it starts
int coop_net_save_progress(void);             // -1 none, 0..99 percent, 100 done
int coop_net_synced(void);                    // 1 while the two games run in lockstep
// The friend's panel (stream 22): their name, health and gauges, while the battle HUD is on screen here.
typedef struct {
    char name[48]; uint32_t unit; float hp, hp_max, special, own; int capsules, theirs;
    int ping_ms;   // round trip, -1: not measured yet
    int paused;    // the friend has a menu open (pause, map...)
    int ko;        // the friend's K.O. count in this mission, -1: unknown
    int lost;      // nothing heard from the friend for 3 s: the values are the last ones
} CoopFriend;
// special: 0..1; capsules: the game's switch portraits; theirs: which one is the friend's hero (1 = first under mine, 0 none)
int coop_net_friend(CoopFriend *out);                  // 1 if the panel is to be drawn
int coop_net_ping(void);                               // round trip to the friend in ms, -1 unknown
void coop_net_join_friend(void);                       // menu: put my character beside the friend's (in a mission)
int coop_net_can_join(void);                           // 1 while that is possible
void coop_net_mission_frame(uint64_t scene);  // called on the guest game thread at the map update
void coop_net_set_solo(int on);               // solo co-op prototype: move a stand-in ally to the friend's position
int coop_net_solo(void);
void coop_beast_mix(uint64_t *buttons, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry);
void coop_net_tick(void);                     // call on every npad poll: packets, greeting, control messages
void coop_net_request_sync(int on);           // menu: both games enter / leave lockstep (needs a link)
// One step of a player's pad, called each time the game polls that npad. stream 0 = player 1 (the host's pad), 1 = player 2
// (the guest's pad). local: this PC produces the stream; *buttons.. then hold the local pad on entry. On return they hold
// the input both games apply at this step (the sample from a few steps ago, identical on both PCs).
void coop_net_step(int stream, int local, uint64_t *buttons, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry);
#ifdef __cplusplus
}
#endif
