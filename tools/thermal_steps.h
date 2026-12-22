#ifndef TIDE_THERMAL_STEPS_H
#define TIDE_THERMAL_STEPS_H

/* Offline only. Read the sampler's existing ring; never look at the plant. */
#include "thermal_recovery.h"

static inline bool trim_to_floor(const cp_shadow_t *s, int previous, int proposed) {
    if (s->tick < 41 || previous <= s->floor || previous-s->floor >= 200 || proposed <= s->floor ||
        proposed > previous || (s->tick-1)%10) return false;
    const int *temp = s->observer.temperature;
    int t = s->tick-1, now = temp[t%40];
    if (now >= s->wall-3) return true;
    if (now < s->wall-5 || now <= temp[(t-30)%40]) return false;
    int warm = 0;
    for (int i=0; i<10; ++i) warm += temp[(t-i)%40] >= s->wall-5;
    return warm >= 8;
}

/* After a low-current cut, require a wider, sustained margin to leave
 * the floor than was needed to reach it. A single cool sample is not enough. */
static inline bool hold_near_floor(const cp_shadow_t *s, int previous) {
    if (previous-s->floor >= 200) return false;
    if (s->tick < 20) return true;
    for (int i=1; i<=20; ++i)
        if (s->observer.temperature[(s->tick-i)%40] > s->wall-8) return true;
    return false;
}

static inline int rise_limit_ma(int margin) {
    return margin <= 8 ? 50 : margin <= 10 ? 100 : margin <= 12 ? 200 : 400;
}
/* Keep the observer, next outage and applied target in sync. */
static inline void set_step_cap(cp_shadow_t *s, recovery_t *r, const engine_input_t *in,
                                int *target, int ma) {
    *target = s->cap = r->cap = ma;
    r->timeout_s = adaptive_timeout(r, s, in, ma) == 5 ? 5 : 10;
}
#endif
