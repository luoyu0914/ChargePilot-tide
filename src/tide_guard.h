#ifndef CP_TIDE_GUARD_H
#define CP_TIDE_GUARD_H

#include "shadow.h"

/* Pure proposal filter. A proposal is never evidence of a successful write.
 * The caller supplies the last confirmed cap and rechecks ownership each poll. */
typedef struct {
    bool enabled, verified, owned, dry_run;
    unsigned generation;
    charge_src_t source;
    int confirmed_ma, floor_ma, max_ma;
} tide_channel_t;

typedef struct {
    unsigned generation;
    charge_src_t source;
    int floor_ma, max_ma, cap_ma, gap_start_ma, deadline;
    double last_good;
    bool gap, recovering, game;
    screen_state_t screen;
    int wall, ceiling;
    cp_shadow_t sampler;
    int block_count, sum, previous_sum, trend;
    double block_start, previous_start, elapsed, last_drop;
} tide_guard_t;

typedef enum { TIDE_INACTIVE, TIDE_WARMING, TIDE_HOLD, TIDE_HALF, TIDE_FLOOR,
               TIDE_REBUILD, TIDE_READY } tide_phase_t;

typedef struct {
    tide_phase_t phase;
    int cap_ma; /* Zero means no proposal; never a stop request. */
} tide_result_t;

static inline bool tide_channel_ok(const tide_channel_t *c) {
    return c->enabled && c->verified && c->owned && !c->dry_run &&
           (c->source == CHG_SRC_WIRED || c->source == CHG_SRC_WIRELESS) &&
           c->floor_ma > 0 && c->floor_ma <= c->confirmed_ma &&
           c->confirmed_ma <= c->max_ma && c->max_ma <= 25000;
}

static inline tide_result_t tide_reset(tide_guard_t *g) {
    *g = (tide_guard_t){0};
    return (tide_result_t){TIDE_INACTIVE, 0};
}

static inline void tide_clear_history(tide_guard_t *g) {
    g->sampler = (cp_shadow_t){0};
    g->block_count = g->sum = g->previous_sum = g->trend = 0;
    g->block_start = g->previous_start = g->elapsed = g->last_drop = 0;
}

static inline bool tide_same_channel(const tide_guard_t *g, const tide_channel_t *c) {
    return g->source == c->source && g->generation == c->generation &&
           g->floor_ma == c->floor_ma && g->max_ma == c->max_ma;
}

/* The first reduction is computed once from the pre-gap cap, not compounded
 * at every failed poll. Never issue a fresh command on a lost channel. */
static inline tide_result_t tide_missing(tide_guard_t *g, const tide_channel_t *c, double now) {
    if (!tide_channel_ok(c) || !tide_same_channel(g, c) || !g->cap_ma ||
        !isfinite(now) || now < g->last_good) return tide_reset(g);
    if (c->confirmed_ma < g->cap_ma) g->cap_ma = c->confirmed_ma;
    if (!g->gap) {
        g->gap_start_ma = g->cap_ma;
        g->gap = g->recovering = true;
        tide_clear_history(g);
    }
    double age = now-g->last_good;
    tide_phase_t phase = TIDE_HOLD;
    if (age >= 10) {
        g->cap_ma = g->floor_ma;
        phase = TIDE_FLOOR;
    } else if (age >= 5 && g->deadline == 5) {
        int half = g->floor_ma + (g->gap_start_ma-g->floor_ma)/2;
        if (half < g->cap_ma) g->cap_ma = half;
        phase = TIDE_HALF;
    }
    return (tide_result_t){phase, g->cap_ma};
}

/* Compare disjoint 40-sample means; elapsed seconds, not loop iterations. */
static inline void tide_trend(tide_guard_t *g, double now, int temp) {
    if (!g->block_count) g->block_start = now;
    g->sum += temp;
    if (++g->block_count == 40) {
        if (g->previous_sum) {
            g->trend = g->sum-g->previous_sum;
            g->elapsed = g->block_start-g->previous_start;
        }
        g->previous_sum = g->sum;
        g->previous_start = g->block_start;
        g->block_count = g->sum = 0;
    }
}

static inline tide_result_t tide_propose(tide_guard_t *g, const tide_channel_t *c,
        const engine_input_t *in, const engine_decision_t *d, bool conservative) {
    double now = in->now_s;
    if (!tide_channel_ok(c) || c->source != in->src || !isfinite(now) || now < 0 ||
        in->oplus_current || in->oplus_plc || in->bypass_applied || d->want_charge_stop ||
        d->want_bypass || (d->state != ARB_THERMAL && d->state != ARB_GAME_CAP) ||
        d->target_ma < c->floor_ma || d->target_ma > c->max_ma ||
        d->thermal_ceiling_ma < c->floor_ma || d->thermal_ceiling_ma > 25000 ||
        d->active_wall_deci_c < 300 || d->active_wall_deci_c > 520) return tide_reset(g);
    if (!tide_same_channel(g, c)) tide_reset(g);
    int upper = d->target_ma < d->thermal_ceiling_ma ? d->target_ma : d->thermal_ceiling_ma;
    if ((in->screen != SCREEN_IDLE && in->screen != SCREEN_INTERACTIVE) || in->soc < 0 ||
        in->soc >= 100 || in->current_ma <= 0 || in->current_ma > 25000 ||
        in->temp_deci_c < 0 || in->temp_deci_c > 550) {
        tide_result_t missing = tide_missing(g, c, now);
        if (missing.cap_ma > upper) missing.cap_ma = g->cap_ma = upper;
        return missing;
    }
    bool game = in->app_is_game || in->app_game_trigger || d->state == ARB_GAME_CAP;
    if (g->cap_ma) {
        double dt = now-g->last_good;
        if (dt < 0) return tide_reset(g);
        if (dt > 1.5 || g->gap) tide_missing(g, c, now);
        if (dt < 0.8 || g->screen != in->screen || g->game != game ||
            g->wall != d->active_wall_deci_c || g->ceiling != d->thermal_ceiling_ma ||
            (g->sampler.tick && abs(in->temp_deci_c-g->sampler.last_temp) > 10)) {
            tide_clear_history(g);
            g->recovering = true;
        }
    } else {
        g->cap_ma = c->confirmed_ma;
        g->generation = c->generation;
        g->source = c->source;
        g->floor_ma = c->floor_ma;
        g->max_ma = c->max_ma;
    }
    g->last_good = now;
    g->gap = false;
    g->game = game;
    g->screen = in->screen;
    g->wall = d->active_wall_deci_c;
    g->ceiling = d->thermal_ceiling_ma;
    int prior = g->cap_ma < c->confirmed_ma ? g->cap_ma : c->confirmed_ma;
    int margin = g->wall-in->temp_deci_c;
    int amps = in->current_ma > prior ? in->current_ma : prior;
    tide_trend(g, now, in->temp_deci_c);
    bool rising = g->elapsed > 0 && g->trend >= g->elapsed; /* >=0.1 C per 40 s */
    g->deadline = margin <= 3 || (margin <= 10 && amps >= 8000) ||
                  (rising && (margin <= 10 || amps >= 6000)) ? 5 : 10;
    cp_shadow_t *s = &g->sampler;
    if (s->tick && s->cap > prior) s->cap = prior;
    char row[112];
    shadow_sample(s, true, in, d, c->floor_ma, true, row);
    if (!s->tick) return tide_reset(g);
    int cap = upper < prior ? upper : prior;
    tide_phase_t phase = g->recovering ? TIDE_REBUILD : TIDE_WARMING;
    if (s->observer.ready) {
        phase = TIDE_READY;
        if (s->cap < cap) cap = s->cap;
        if (rising && margin <= 15 && now-g->last_drop >= 40 && cap > c->floor_ma) {
            cap -= cap >= 3000 ? 500 : 200;
            if (cap < c->floor_ma) cap = c->floor_ma;
        } else if (!g->recovering && s->cap > prior && g->elapsed > 0 && g->trend <= 0 &&
                   !s->observer.external && margin >= (conservative ? 15 : 10) &&
                   now-g->last_drop >= (conservative ? 120 : 80)) {
            int step = conservative ? 100 : 200;
            cap = s->cap < prior+step ? s->cap : prior+step;
        }
        if (g->recovering || cap < prior) {
            s->observer.direction = -1;
            s->observer.last_change = s->tick-1;
            g->last_drop = now;
        }
        g->recovering = false;
    }
    if (cap > upper) cap = upper;
    s->cap = g->cap_ma = cap;
    return (tide_result_t){phase, cap};
}
/* Separate from the 41-point estimator. Only a valid interval can dissipate
 * the I^2 reserve. The caller resets this state on loss of channel ownership. */
typedef struct {
    double square, last_good;
    int cap_ma;
    bool gap;
} tide_reserve_t;

static inline int tide_reserve_limit(tide_reserve_t *r, double now, int current_ma,
        int margin_deci, int floor_ma, int proposed_ma) {
    if (!proposed_ma) {
        *r = (tide_reserve_t){0};
        return 0;
    }
    double amps = current_ma/1000.;
    double dt = now-r->last_good;
    bool resume = r->cap_ma && (r->gap || dt < 0.8 || dt > 1.5);
    if (resume) {
        if (proposed_ma > r->cap_ma) proposed_ma = r->cap_ma;
        r->square = fmax(r->square, amps*amps);
    } else if (r->cap_ma) {
        r->square += dt/(120+dt)*(amps*amps-r->square);
    }
    /* Reserve 120 s of nominal cell heating (30 mOhm, 110 J/K).
     * Allocate only half the remaining headroom to future current. */
    double heat = 0.030*120/110;
    double room = margin_deci/10. - 1.5 - heat*r->square;
    int limit = (int)sqrt(fmax(0, room)/(2*heat)*1e6);
    limit = limit/200*200;
    if (limit < floor_ma) limit = floor_ma;
    if (limit < proposed_ma) proposed_ma = limit;
    r->last_good = now;
    r->gap = false;
    return r->cap_ma = proposed_ma;
}
#endif
