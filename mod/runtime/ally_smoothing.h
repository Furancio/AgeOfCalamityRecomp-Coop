#ifndef AOC_ALLY_SMOOTHING_H
#define AOC_ALLY_SMOOTHING_H

#include <math.h>
#include <stdint.h>
#include <string.h>

/* Receiver-clock interpolation; no extrapolation and no changes to network protocol.
   Caller serializes access and discards samples from old connections/missions. */
#define ALLY_SMOOTH_CAP 16
#define ALLY_SMOOTH_DELAY_MS 50u
#define ALLY_SMOOTH_STALE_MS 500u
#define ALLY_SMOOTH_TELEPORT 1800.f
typedef struct { uint64_t ms; uint32_t character; float pos[3], yaw; } AllySample;
typedef struct { AllySample sample[ALLY_SMOOTH_CAP]; unsigned count; } AllySmoothing;

static inline void ally_smoothing_reset(AllySmoothing *s) { memset(s, 0, sizeof *s); }
static inline int ally_smoothing_push(AllySmoothing *s, uint64_t ms, uint32_t character,
                                      const float pos[3], float yaw) {
    if (!character || !isfinite(yaw) || !isfinite(pos[0]) || !isfinite(pos[1]) || !isfinite(pos[2])) return 0;
    if (s->count) {
        AllySample *last = &s->sample[s->count - 1];
        if (ms < last->ms) return 0;
        if (character != last->character || ms - last->ms >= ALLY_SMOOTH_STALE_MS) ally_smoothing_reset(s);
        else if (ms == last->ms) { memcpy(last->pos, pos, sizeof last->pos); last->yaw = yaw; return 1; }
    }
    if (s->count == ALLY_SMOOTH_CAP) {
        memmove(s->sample, s->sample + 1, (ALLY_SMOOTH_CAP - 1) * sizeof s->sample[0]);
        s->count--;
    }
    AllySample *next = &s->sample[s->count++];
    next->ms = ms; next->character = character; memcpy(next->pos, pos, sizeof next->pos); next->yaw = yaw;
    return 1;
}
static inline int ally_smoothing_sample(const AllySmoothing *s, uint64_t now, float pos[3], float *yaw) {
    if (!s->count) return 0;
    const AllySample *last = &s->sample[s->count - 1];
    if (now < last->ms || now - last->ms >= ALLY_SMOOTH_STALE_MS) return 0;
    uint64_t target = now > ALLY_SMOOTH_DELAY_MS ? now - ALLY_SMOOTH_DELAY_MS : 0;
    const AllySample *a = &s->sample[0], *b = a;
    for (unsigned i = 1; i < s->count; i++) {
        b = &s->sample[i];
        if (b->ms >= target) break;
        a = b;
    }
    if (target <= a->ms || a == b) { memcpy(pos, a->pos, sizeof a->pos); *yaw = a->yaw; return 1; }
    if (target >= b->ms) { memcpy(pos, b->pos, sizeof b->pos); *yaw = b->yaw; return 1; }
    float dx=b->pos[0]-a->pos[0], dy=b->pos[1]-a->pos[1], dz=b->pos[2]-a->pos[2];
    if (dx*dx + dy*dy + dz*dz > ALLY_SMOOTH_TELEPORT * ALLY_SMOOTH_TELEPORT) {
        memcpy(pos, a->pos, sizeof a->pos); *yaw = a->yaw; return 1;
    }
    float ratio = (float)(target - a->ms) / (float)(b->ms - a->ms);
    for (unsigned i = 0; i < 3; i++) pos[i] = a->pos[i] + (b->pos[i] - a->pos[i]) * ratio;
    float angle = remainderf(b->yaw - a->yaw, 6.28318530718f);
    *yaw = remainderf(a->yaw + angle * ratio, 6.28318530718f);
    return 1;
}
#endif
