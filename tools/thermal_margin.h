#ifndef TIDE_THERMAL_MARGIN_H
#define TIDE_THERMAL_MARGIN_H

/* Offline only. The guard sees neither the injected error nor cell temperature. */
#include "thermal_balance.h"

typedef struct {
    double last_cut, times[40];
    int pre_cut_ma;
} margin_state_t;

typedef struct {
    double rise, projected, drift;
    bool noisy, single_step;
} margin_view_t;

/* Compare the oldest and newest ten readings. Time the separation by the
 * last point of each block so a slow poll clock does not imply a faster rise. */
static inline margin_view_t margin_view(const margin_state_t *h, const cp_shadow_t *s,
        const engine_input_t *in, int previous, int target, double mean, bool forecast) {
    const cp_observer_t *o = &s->observer;
    int head = 0, tail = 0, up = 0, down = 0;
    for (int i=0; i<40; ++i) {
        int pos = (s->tick-40+i)%40, temp = o->temperature[pos];
        if (i < 10) head += temp;
        if (i >= 30) tail += temp;
        if (i) {
            int diff = temp-o->temperature[(pos+39)%40];
            up += diff > 0;
            down += diff < 0;
        }
    }
    bool noisy = up >= 3 && down >= 3;
    double rise = (tail-head)*0.01;
    double temp = fmax(in->temp_deci_c/10., tail*0.01);
    double drift = tail*0.01-mean*0.1;
    double rms = sqrt(fmax(0, o->sum/40));
    double reserve = 0.05 + (noisy ? 0.1 : 0) + (rise >= 0.08 || rms >= 3 ? 0.2 : 0);
    double gap = s->wall/10.-temp-reserve;
    if (forecast) {
        /* Add only the excess I^2 over the observed window. Never use a
         * falling slope as credit to offset the next current step. */
        double elapsed = in->now_s-h->times[(s->tick-31)%40];
        double amps = fmax(target, previous)/1000.;
        double heat = 0.030*60/110*fmax(0, amps*amps-rms*rms);
        gap -= fmin(2., fmax(0, rise)*60/elapsed + heat);
    }
    bool single = up == 1 && !down && in->temp_deci_c == o->temperature[(s->tick-40)%40]+1;
    return (margin_view_t){rise, gap, drift, noisy, single};
}

static inline int margin_limit(margin_state_t *h, const margin_view_t *v,
        const cp_shadow_t *s, const engine_input_t *in, int prev, int target, bool returning) {
    if (prev <= s->floor || target <= s->floor || target > prev || in->now_s-h->last_cut < 40)
        return target;
    if (!returning && (v->rise < (v->noisy ? 0.10 : 0.08) || v->projected > 0.8)) return target;
    int amount = prev >= 5000 ? 1000 : prev >= 2500 ? 500 : 350;
    h->last_cut = in->now_s;
    h->pre_cut_ma = target;
    return target-amount < s->floor ? s->floor : target-amount;
}

/* Recheck risk using the proposal before the extra trim for one window.
 * This can only advance the first intervention, never restore that current. */
static inline void margin_recheck(const margin_state_t *h, const cp_shadow_t *s,
        recovery_t *r, const engine_input_t *in) {
    if (h->pre_cut_ma > r->cap && in->now_s-h->last_cut < 40 &&
        adaptive_timeout(r, s, in, h->pre_cut_ma) == 5) r->timeout_s = 5;
}

static inline bool margin_bonus(const margin_view_t *v, const cp_shadow_t *s,
        const engine_input_t *in, int prev, int target) {
    return prev < 1500 && target > prev && !s->observer.external && !v->noisy &&
           in->current_ma >= prev-100 && v->rise <= 0 && v->drift <= 0 && v->projected >= 0.9;
}
#endif
