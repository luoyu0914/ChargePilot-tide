#ifndef TIDE_THERMAL_RECOVERY_H
#define TIDE_THERMAL_RECOVERY_H

/* Simulation only. Never link this experiment to the daemon or HAL. */
#include "../src/shadow.h"

enum recovery_mode { ENGINE_ONLY, FALLBACK, HOLD, QUICK5, QUICK10, TIMEOUT35, TIMEOUT10, EARLY_ONLY, ADAPTIVE };

typedef struct {
    double start;
    int count, first, last, rises, falls;
} rise_window_t;

typedef struct {
    int cap, floor, ceiling, wall;
    charge_src_t src;
    screen_state_t screen;
    bool game, recovering, stale, stepped;
    unsigned generation; /* simulated session/config revision */
    double last_valid;
    int timeout_s; /* first intervention; a 5 s trim still has a 10 s hard limit */
    double times[11]; /* elapsed time for the sampler's last ten intervals */
    rise_window_t window;
} recovery_t;

/* Decide at the last valid poll, never using the first reading AFTER a gap.
 * s->tick points to the next slot. A short or noisy history cannot earn
 * extra time; use the higher of actual and commanded current for risk. */
static inline int adaptive_timeout(const recovery_t *r, const cp_shadow_t *s,
                                   const engine_input_t *in, int target) {
    if (in->screen != SCREEN_IDLE || in->app_is_game || in->app_game_trigger || s->game || r->game)
        return 10;
    int margin = (s->tick ? s->wall : r->wall) - in->temp_deci_c;
    int ma = in->current_ma > target ? in->current_ma : target;
    if (margin <= 3 || (margin <= 10 && ma >= 8000)) return 5;
    if (s->tick < 11) return 10;
    const cp_observer_t *o = &s->observer;
    int first = s->tick - 11, rises = 0;
    double elapsed = in->now_s - r->times[first % 11];
    int delta = in->temp_deci_c - o->temperature[first % 40];
    bool low = ma <= 3500;
    for (int i=first; i<s->tick; ++i) {
        if (i > first && o->temperature[i%40] > o->temperature[(i-1)%40]) ++rises;
        if (o->squared[i%40] > 3.5*3.5) low = false;
    }
    if (rises >= 2 && delta*10 >= 2*elapsed && (ma >= 6000 || margin <= 10)) return 5;
    if (o->ready && !o->external && low && margin >= 8 && !rises) return 20;
    return 10;
}

static inline int recovery_timeout(const recovery_t *r, enum recovery_mode mode) {
    if (mode == EARLY_ONLY || mode == ADAPTIVE) return r->timeout_s;
    return mode == TIMEOUT10 ? 10 : 35;
}

static inline bool rising(rise_window_t *w, double now, int temp, int seconds) {
    bool cut = false;
    if (w->count) {
        w->rises += temp > w->last;
        w->falls += temp < w->last;
        w->last = temp;
        ++w->count;
        if (now-w->start < seconds || w->count <= seconds) return false;
        cut = temp-w->first >= 2 && w->rises >= 2 && !w->falls;
    }
    *w = (rise_window_t){.start=now, .first=temp, .last=temp, .count=1};
    return cut;
}

/* A failed poll can tighten the simulated cap. A stalled loop cannot call
 * this until it wakes. Never count a failed poll as a temperature sample. */
static inline void recovery_gap(recovery_t *r, enum recovery_mode mode, double now) {
    if (!r->floor) return;
    double age = now-r->last_valid;
    int timeout = recovery_timeout(r, mode);
    if (mode >= TIMEOUT35 && age >= (timeout == 5 ? 10 : timeout)) {
        r->cap = r->floor;
        r->stale = true;
    } else if (timeout == 5 && age >= 5 && !r->stepped && r->cap > r->floor) {
        /* Only once per outage, independent of failed poll frequency. */
        r->cap = r->floor + (r->cap-r->floor+1)/2;
        r->stepped = true;
    }
    r->recovering = r->cap > 0;
    r->window = (rise_window_t){0};
}

/* On a valid poll the original sampler still owns its entire 41-point
 * history. Only the ceiling survives a gap, never the estimated heat. */
static inline int recovery_sample(recovery_t *r, enum recovery_mode mode, cp_shadow_t *s,
        const engine_input_t *in, const engine_decision_t *d, int floor, unsigned generation,
        bool *cut) {
    bool game = in->app_is_game || in->app_game_trigger || d->state == ARB_GAME_CAP;
    double now = in->now_s;
    *cut = false;
    if (r->floor && (generation != r->generation || in->src != r->src || in->screen != r->screen ||
            game != r->game || d->thermal_ceiling_ma != r->ceiling || floor != r->floor ||
            d->active_wall_deci_c != r->wall || !isfinite(now) || now-r->last_valid < 0.8)) {
        *r = (recovery_t){0};
        *s = (cp_shadow_t){0};
    }
    bool interrupted = r->floor && (now-r->last_valid > 1.5 || (s->tick &&
        (in->temp_deci_c > s->last_temp+10 || in->temp_deci_c < s->last_temp-10)));
    if (interrupted) recovery_gap(r, mode, now);
    char extra[112];
    int target = d->want_charge_stop ? 0 : d->target_ma;
    if (r->recovering) {
        /* A stall or temperature jump pauses the sampler. Check eligibility
         * without its history before using a reading in the short window. */
        cp_shadow_t probe = {0};
        shadow_sample(&probe, true, in, d, floor, true, extra);
        if (!probe.tick) {
            *s = (cp_shadow_t){0};
            *r = (recovery_t){0};
            return target;
        }
        if (d->target_ma < r->cap) r->cap = d->target_ma;
        if (mode >= QUICK5 && r->cap > floor &&
                rising(&r->window, now, in->temp_deci_c, mode == QUICK5 ? 5 : 10)) {
            int step = r->cap >= 6000 ? 1000 : r->cap >= 3000 ? 500 : 200;
            r->cap = r->cap-step < floor ? floor : r->cap-step;
            *cut = true;
        }
        if (s->tick && s->cap > r->cap) s->cap = r->cap;
    }
    shadow_sample(s, true, in, d, floor, true, extra);
    if (!s->tick && !(interrupted && r->recovering)) {
        *r = (recovery_t){0};
        *cut = false;
        return target;
    }
    if (mode == EARLY_ONLY || mode == ADAPTIVE) {
        /* Failed reads reset s; stalls pause it for one tick. No trend
         * crosses either boundary, even during a second interruption. */
        r->stepped = false;
        int limit = s->observer.ready ? s->cap : r->cap;
        r->timeout_s = limit ? adaptive_timeout(r, s, in, limit) : 10;
        if (mode == EARLY_ONLY && r->timeout_s > 10) r->timeout_s = 10;
        if (s->tick) r->times[(s->tick-1)%11] = now;
    }
    if (r->recovering) {
        r->last_valid = now;
        if (s->tick && s->cap > r->cap) s->cap = r->cap;
        if (!s->observer.ready) return r->cap;
        s->observer.direction = -1;
        s->observer.last_change = s->tick-1;
    }
    if (mode >= HOLD) {
        /* Before the first trusted recommendation only the independent
         * timeout has enough information to impose a protective floor. */
        r->cap = s->observer.ready ? s->cap : 0;
        r->floor = floor;
        r->ceiling = s->ceiling;
        r->wall = s->wall;
        r->src = s->src;
        r->screen = s->screen;
        r->game = s->game;
        r->generation = generation;
        r->last_valid = now;
        r->recovering = r->stale = false;
        r->window = (rise_window_t){0};
    }
    return mode == ENGINE_ONLY || !s->observer.ready ? target : s->cap;
}
#endif
