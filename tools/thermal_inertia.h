#ifndef TIDE_THERMAL_INERTIA_H
#define TIDE_THERMAL_INERTIA_H

/* Offline only. Only tighten the proposal, never request a higher current. */
#include "thermal_settle.h"

enum inertia_mode { BASELINE, WAIT_ONLY, HEAT_ONLY, COMBINED, FLOOR_ONLY, HYSTERESIS, PACED,
                    PLATEAU, FASTER, BALANCED, CONFIDENCE, FORECAST, EFFICIENT, RECHECK,
                    QUIET, EQUILIBRIUM, SETTLED, ANCHOR_ONLY, FULL_CUT, BRAKE, REFILL,
                    PAUSE_ONLY, RISE_ONLY, FILTERED, GLIDE, PROBE, MODE_COUNT };

typedef struct {
    double last_s, mean_square, until_s, reserve_c, mean_temp;
    int previous_ma;
    plateau_t plateau;
    bool accelerated, from_floor;
    margin_state_t guard;
    settle_t settle;
} inertia_t;

typedef struct {
    int direction, last_change;
    bool ready;
} prior_step_t;

static inline prior_step_t prior_step(const cp_shadow_t *s) {
    return (prior_step_t){s->observer.direction, s->observer.last_change, s->observer.ready};
}

/* The sampler resets its tick at discontinuities and scene changes. The
 * estimate must not infer a cooling curve from time spent without readings. */
static inline bool inertia_sample(inertia_t *h, enum inertia_mode mode, prior_step_t before,
        cp_shadow_t *s, recovery_t *r, const engine_input_t *in, int *target) {
    if (!s->tick || s->screen != SCREEN_IDLE || s->game) {
        *h = (inertia_t){0};
        return false;
    }
    double now = in->now_s, dt = now-h->last_s;
    double amps = in->current_ma/1000.;
    if (s->tick == 1 || dt < 0.8 || dt > 1.5 || !h->previous_ma) {
        *h = (inertia_t){.last_s=now, .mean_temp=in->temp_deci_c, .mean_square=amps*amps, .previous_ma=*target};
        return false;
    }
    /* Excess I^2 relative to the lower setpoint, expressed as a margin
     * using the observer's nominal R and C, not the simulated cell's. */
    const double tau = 120;
    double alpha = 1-exp(-dt/tau);
    h->mean_square += alpha*(amps*amps-h->mean_square);
    h->mean_temp += alpha*(in->temp_deci_c-h->mean_temp);
    h->last_s = now;
    int margin = s->wall-in->temp_deci_c;
    bool ready = before.ready && s->observer.ready;
    bool flat = ready && (mode == PLATEAU || mode == BALANCED || mode >= CONFIDENCE) &&
                plateau_cut(&h->plateau, s, in, h->previous_ma, *target);
    /* A post-boost rise may only tighten a flat or falling target. */
    bool rebound = ready && h->accelerated && margin <= 9 &&
                   *target <= h->previous_ma && *target > s->floor &&
                   (s->tick-1)%10 == 0 && in->temp_deci_c > s->observer.temperature[(s->tick-31)%40];
    int limit = *target;
    if (rebound) limit -= 350;
    else if (flat) limit -= 100;
    else if (ready && mode >= FLOOR_ONLY && trim_to_floor(s, h->previous_ma, limit)) limit = s->floor;
    if (mode >= CONFIDENCE) h->guard.times[(s->tick-1)%40] = now;
    if (ready && mode >= QUIET) settle_observe(&h->settle, s, in->temp_deci_c, h->previous_ma);
    if (ready && mode >= BRAKE) {
        if (h->previous_ma == s->floor && margin <= 15) h->from_floor = true;
        if (h->from_floor && margin >= 16 && cool_window(s, s->wall-16)) h->from_floor = false;
    }
    bool recovering_hot = (mode == SETTLED || mode >= FULL_CUT) && h->settle.hot;
    bool bonus = false, pause = false, probe = false;
    if (mode == PROBE) {
        if (!ready || h->from_floor) h->settle.stable_since = 0;
        else probe_watch(&h->settle, s, in, h->previous_ma);
    }
    if (ready && mode >= CONFIDENCE && (s->tick-1)%10 == 0) {
        margin_view_t view = margin_view(&h->guard, s, in, h->previous_ma, limit, h->mean_temp, mode >= FORECAST);
        int proposal = limit;
        bool returning = mode != PAUSE_ONLY && h->from_floor && before.direction > 0 && return_rise(&view, s, in);
        limit = margin_limit(&h->guard, &view, s, in, h->previous_ma, limit, returning);
        if (mode >= QUIET && !recovering_hot && limit < proposal &&
                repeated_edge(&h->settle, s, in, &view, h->previous_ma, proposal)) {
            if (mode == QUIET) limit = proposal-100;
            else {
                int anchor = settle_anchor(&h->settle, in->temp_deci_c, proposal, limit, h->mean_square);
                if (mode < ANCHOR_ONLY) limit = anchor;
            }
        }
        bonus = mode >= EFFICIENT && !recovering_hot && margin_bonus(&view, s, in, h->previous_ma, limit);
        /* Outside the usual pacing band, don't stack large rises while
         * the measured cooling trend has already flattened. */
        pause = mode != RISE_ONLY && h->from_floor && margin <= 15 && view.rise >= 0 &&
                view.drift >= -0.05 && (mode < FILTERED || !view.noisy);
        probe = mode == PROBE && h->settle.stable_since && now-h->settle.stable_since >= 240 &&
                view.projected >= 0.8 && view.drift <= 0.01 && limit > h->previous_ma;
        if (mode == REFILL && !h->from_floor && refill_bonus(&view, s, in, h->previous_ma, limit)) bonus = true;
    }
    if (limit < *target) {
        set_step_cap(s, r, in, target, limit < s->floor ? s->floor : limit);
        s->observer.direction = -1;
        s->observer.last_change = s->tick-1;
    }
    double cap = (*target < h->previous_ma ? *target : h->previous_ma)/1000.;
    h->reserve_c = 0.030*tau/110*fmax(0, h->mean_square-cap*cap);
    int drop = h->previous_ma-*target;
    if (drop > 0) {
        h->accelerated = false;
        int span = s->tick > 40 ? 39 : s->tick-1;
        int delta = in->temp_deci_c - s->observer.temperature[(s->tick-1-span)%40];
        double extra = 20*drop/1000. + 10*fmax(0, delta) + (margin < 10 ? 40 : 0);
        h->until_s = fmax(h->until_s, now + 80 + fmin(160, extra));
    }
    bool slow = margin <= 10 && in->temp_deci_c-h->mean_temp >= (margin <= 8 ? 0.25 : 0.5);
    bool wait = (mode == WAIT_ONLY || mode >= COMBINED) && (now < h->until_s || slow);
    bool hot = (mode == HEAT_ONLY || mode >= COMBINED) && h->reserve_c >= fmax(0.1, (margin-8)/10.);
    bool cool = drop < 0 && ready && (mode == FASTER || mode == BALANCED) && h->previous_ma < 1800 &&
                cooling(s, h->mean_temp, in->temp_deci_c);
    int anchor = h->settle.anchor_ma;
    if (drop < 0 && ready && (wait || hot || (!probe && anchor && h->previous_ma >= anchor) ||
                            (mode >= HYSTERESIS && hold_near_floor(s, h->previous_ma)))) {
        /* Keep the fresh observation but do not record a rejected step as
         * an executed reversal, including in the next gap's cap and timer. */
        s->observer.direction = before.direction;
        s->observer.last_change = before.last_change;
        set_step_cap(s, r, in, target, h->previous_ma);
        if (mode >= RECHECK) margin_recheck(&h->guard, s, r, in);
        return true;
    }
    if (drop < 0 && ready && mode >= PACED && !cool && !bonus && h->previous_ma >= s->floor+200 &&
        h->previous_ma < 2500 && -drop > rise_limit_ma(margin)) {
        set_step_cap(s, r, in, target, h->previous_ma + rise_limit_ma(margin));
    }
    if (drop < 0 && ready) {
        if (probe) {
            /* One small step per newly established anchor, never a ladder. */
            anchor = h->settle.anchor_ma = *target < anchor+50 ? *target : anchor+50;
            h->settle.probed = true;
            h->settle.stable_since = 0;
        }
        if (anchor && *target > anchor) set_step_cap(s, r, in, target, anchor);
        if (recovering_hot && *target > h->previous_ma+200)
            set_step_cap(s, r, in, target, h->previous_ma+200);
        if (mode == GLIDE && pause) {
            int ma = glide_limit(&s->observer, h->mean_square, h->previous_ma, *target);
            if (ma < *target) set_step_cap(s, r, in, target, ma);
        }
    }
    if (cool && margin <= 12) h->accelerated = true;
    if (drop < 0 && (margin <= 12 || recovering_hot))
        h->until_s = fmax(h->until_s, now + (cool ? 90 : bonus ? 60 : tau));
    if (drop < 0 && pause)
        h->until_s = fmax(h->until_s, now + 60);
    if (ready && mode >= RECHECK) margin_recheck(&h->guard, s, r, in);
    h->previous_ma = *target;
    return false;
}
#endif
