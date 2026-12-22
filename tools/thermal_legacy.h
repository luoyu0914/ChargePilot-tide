#ifndef CP_THERMAL_LEGACY_H
#define CP_THERMAL_LEGACY_H
#include "../src/shadow.h"

/* Frozen RC.8 and earlier policies, never linked into charged. Keep the
 * original eligibility and reset rules for trace-level comparisons. */
static inline int thermal_adapt(cp_observer_t *o, const engine_input_t *in, int t, int wall,
                 int cap, int ceiling, int floor, bool stop, bool inertia) {
    int slot = t % 40, temp = in->temp_deci_c;
    int delta = temp - o->temperature[slot];
    o->temperature[slot] = temp;
    double amps = in->current_ma / 1000.;
    o->sum += amps*amps - o->squared[slot];
    o->squared[slot] = amps*amps;
    if (stop) {
        *o = (cp_observer_t){.last_change=t, .direction=-1};
        return floor;
    }
    if (++o->samples <= 40 || t%10) return cap;
    double slope = delta / 400.;
    double net = 0.030*o->sum/40 - 110*slope;
    o->net_w = o->ready ? 0.6*o->net_w + 0.4*net : net;
    o->ready = true;
    o->equilibrium_a = sqrt(fmax(0, o->net_w)/0.030);
    /* Negative net heat means the body is warming the battery even
     * without charging. Keep a small buffer for delayed game heat. */
    double margin = (wall-temp)/10. - (in->screen == SCREEN_INTERACTIVE ? 0.1 : 0.3);
    if (inertia) {
        /* Persistent negative residual is evidence of unmodelled heating,
         * not proof of a particular heat source. Never relax based on it. */
        o->negative_windows = o->net_w < -0.12 ? o->negative_windows + 1 : 0;
        if (o->negative_windows >= 3) o->external = true;
        if (o->net_w >= -0.03) o->external = false;
        double lead = o->external ? 32 : 18;
        o->lead_c = fmin(0.8, lead*fmax(0, slope));
        margin -= o->lead_c;
    }
    double watts = o->net_w + 110*margin/100.;
    int desired = (int)lround(sqrt(fmax(0, watts)/0.030)*20)*50;
    if (desired < floor) desired = floor;
    if (desired > ceiling) desired = ceiling;
    int diff = desired-cap;
    bool game = in->screen == SCREEN_INTERACTIVE;
    int dir = diff > 0 ? 1 : -1;
    if (abs(diff) < (game ? 100 : 350) || (dir > 0 && (delta > 0 || margin < 0.2))) return cap;
    if (t-o->last_change < (game ? 40 : 20) && margin > 0) return cap;
    if (dir > 0 && o->direction < 0 && t-o->last_change < 50) return cap;
    int limit = dir > 0 ? (game ? 100 : 400) : (game ? 150 : 1000);
    if (inertia) {
        if (dir > 0 && margin < 0.35 && !game) return cap;
        if (dir > 0 && o->external && margin < 0.8) return cap;
        /* Reduce steps near balance; large errors keep the original rate.
         * Engine cuts and hardware ceilings are applied separately. */
        int quantum = game ? 50 : 200;
        int step = quantum*(1+abs(diff)/(3*quantum));
        if (cap < 6000 && step < limit && (dir > 0 || margin > -0.3)) limit = step;
    }
    o->direction = dir;
    o->last_change = t;
    return abs(diff) > limit ? cap+dir*limit : desired;
}

static inline void rc2_sample(cp_shadow_t *s, bool enabled, const engine_input_t *in,
        const engine_decision_t *d, int floor, bool reliable, char extra[112]) {
    if (!enabled) {
        *s = (cp_shadow_t){0};
        snprintf(extra, 112, ",,off,,,,");
        return;
    }
    bool game = in->app_is_game || in->app_game_trigger || d->state == ARB_GAME_CAP;
    const char *screen = screen_state_name(in->screen);
    const char *scene = game ? "game" : in->screen == SCREEN_IDLE ? "idle" :
        in->screen == SCREEN_INTERACTIVE ? "screen" : "unknown";
    int ceiling = d->thermal_ceiling_ma;
    if (d->state == ARB_GAME_CAP && d->target_ma < ceiling) ceiling = d->target_ma;
    bool interrupted = s->tick && (in->now_s-s->last_s < 0.8 || in->now_s-s->last_s > 1.5 ||
        abs(in->temp_deci_c-s->last_temp) > 10);
    if (!reliable || in->src == CHG_SRC_NONE || in->screen == SCREEN_UNKNOWN ||
        in->current_ma <= 0 || in->current_ma > 25000 || in->temp_deci_c < 0 ||
        in->temp_deci_c > 550 || in->soc < 0 || in->soc >= 100 || in->oplus_current ||
        d->want_charge_stop || d->want_bypass || (d->state != ARB_THERMAL && d->state != ARB_GAME_CAP) ||
        floor < 1 || ceiling < floor || ceiling > 25000 || d->target_ma < floor ||
        d->active_wall_deci_c < 300 || d->active_wall_deci_c > 520 || interrupted) {
        *s = (cp_shadow_t){0};
        snprintf(extra, 112, "%s,%s,paused,,,,", screen, scene);
        return;
    }
    if (!s->tick || in->src != s->src || in->screen != s->screen || game != s->game ||
        ceiling != s->ceiling || d->active_wall_deci_c != s->wall) {
        *s = (cp_shadow_t){.ceiling=ceiling, .cap=ceiling, .src=in->src, .game=game,
            .screen=in->screen, .wall=d->active_wall_deci_c};
    }
    s->last_s = in->now_s;
    s->last_temp = in->temp_deci_c;
    s->cap = thermal_adapt(&s->observer, in, s->tick++, s->wall, s->cap, ceiling, floor, false, true);
    if (!s->observer.ready) {
        snprintf(extra, 112, "%s,%s,warming,,,,", screen, scene);
        return;
    }
    snprintf(extra, 112, "%s,%s,ready,%d,%.3f,%.2f,%d", screen, scene,
             s->cap < d->target_ma ? s->cap : d->target_ma, s->observer.net_w,
             s->observer.lead_c, s->observer.external);
}

/* RC.3 through RC.8 shared the same eligibility, windows and resets. */
static inline int legacy_adapt(cp_observer_t *o, const engine_input_t *in, int t, int wall,
                 int cap, int ceiling, int floor, bool game, int rc) {
    int slot = t % 40, temp = in->temp_deci_c;
    int prev = o->temperature[slot], raw_delta = temp-prev;
    o->temperature[slot] = temp;
    double amps = in->current_ma / 1000.;
    o->sum += amps*amps - o->squared[slot];
    o->squared[slot] = amps*amps;
    if (++o->samples <= 40 || t%10) return cap;
    int delta = raw_delta;
    int rises = 0, falls = 0, trend = -20*prev, tail = 0;
    for (int i=1; i<=40; i++) {
        int next = o->temperature[(slot+i)%40];
        if (next > prev) rises++;
        if (next < prev) falls++;
        trend += (i-20)*next;
        if (i > 30) tail += next;
        prev = next;
    }
    bool jitter = rises >= 3 && falls >= 3;
    if (jitter) {
        /* Chatter: fit 41 points at x=-20..20 (sum x^2=5740) and discard
         * sub-count changes. Reserve one count above the recent mean,
         * never replacing a hotter reading with a cooler estimate. */
        delta = trend*40/5740;
        int guarded = (int)lround(tail/10.) + 1;
        if (temp < guarded) temp = guarded;
    }
    double slope = delta / 400.;
    double net = 0.030*o->sum/40 - 110*slope;
    o->net_w = o->ready ? 0.6*o->net_w + 0.4*net : net;
    o->ready = true;
    o->equilibrium_a = sqrt(fmax(0, o->net_w)/0.030);
    /* Persistent negative residual is evidence of unmodelled heating,
     * not proof of a particular heat source. Never relax based on it. */
    o->negative_windows = o->net_w < -0.12 ? o->negative_windows + 1 : 0;
    if (o->negative_windows >= 3) o->external = true;
    if (o->net_w >= -0.03) o->external = false;
    bool rc4 = rc >= 4;
    bool surge = rc >= 5 && game && o->external && delta >= 4 && wall - temp <= 18;
    double lead = surge ? 60 : o->external ? 32 : 18;
    bool sustained_rise = rc >= 6 && !game && delta >= 6 && (jitter || (rc >= 7 && rises >= 4));
    if (sustained_rise && in->current_ma >= 5000) lead = 40;
    o->lead_c = fmin(0.8, lead*fmax(0, slope));
    int gap = wall - temp - (rc4 && !game);
    if (rc >= 5 && !game && jitter && in->current_ma >= (rc >= 7 ? 3000 : 3500) && delta > 0 && gap <= 6) --gap;
    if (rc >= 6 && !game && jitter && in->current_ma >= 2500 && delta >= 0 && gap > 0 &&
        gap <= (rc >= 8 && delta > 0 ? 4 : 3)) --gap;
    if (rc >= 7 && !game && !jitter && gap >= 2 && gap <= (cap >= 2500 ? 6 : 3)) --gap;
    bool screen = in->screen == SCREEN_INTERACTIVE;
    double reserve = rc >= 8 && !screen && sustained_rise && in->current_ma >= 10000 ? o->lead_c : 0;
    double margin = gap/10. - reserve - (screen ? 0.1 : 0.3) - o->lead_c;
    double watts = o->net_w + 110*margin/100.;
    int desired = (int)lround(sqrt(fmax(0, watts)/0.030)*20)*50;
    if (desired < floor) desired = floor;
    if (desired > ceiling) desired = ceiling;
    int diff = desired-cap;
    int age = t - o->last_change;
    int limit;
    if (diff > 0) {
        /* Do not chase a high setpoint during acceptance taper. A reversal
         * needs two observation windows; near the wall recover more slowly. */
        if (raw_delta > 0 || delta > 0 || o->external || in->current_ma < cap - 300) return cap;
        bool high = cap >= 5000;
        if (gap < (high ? 7 : 5) || diff < (high ? 350 : 100)) return cap;
        int wait = gap < 10 ? 100 : (game ? 10 : 30);
        if (age < wait || (o->direction < 0 && age < 80)) return cap;
        limit = gap >= 10 ? 400 : gap >= 7 ? 200 : 100;
    } else {
        if (-diff < (game ? 100 : cap >= 6000 ? 350 : 200)) return cap;
        if (game) {
            /* Persistent residual heat near the wall overrides the game hold. */
            if (margin > 0 && age < 40 && !surge && !(rc4 && o->external && gap <= 5)) return cap;
            limit = 150;
            bool heating = o->external && delta > 0;
            if (surge || (rc4 && heating && gap <= 2)) limit = 250;
            else if (margin > -0.3 && -diff < 300 && !(rc >= 5 && heating && gap <= 4))
                limit = -diff < 150 ? 50 : 100;
        } else if (delta <= 1 && gap > 0 && !o->external && cap <= 5000) {
            /* One sensor count changes the inferred power by 0.275 W.
             * Do not spend the same rising edge four times in overlapping windows. */
            bool plateau = rc >= 8 && gap == 2 && !jitter && delta == 0 && age >= 300 && in->current_ma >= 2000;
            if (gap >= 4 || (delta <= 0 && !plateau && (gap > 1 || age < 100)) || age < 40) return cap;
            if (rc4) limit = delta <= 0 || (rc >= 8 && age >= 300) ? 100 : (gap == 3 || age >= 150) ? 250 : 500;
            else if (gap <= 2 && delta > 0) limit = 500;
            else limit = age >= 150 || delta <= 0 ? 100 : 350;
        } else {
            /* On a fast approach a lagging sensor can still show ample room. */
            bool fast_approach = rc4 ? (delta >= 8 && gap <= 24) : (delta >= 10 && gap <= 20);
            if (sustained_rise && gap <= 32) fast_approach = true;
            if (!fast_approach && margin > 0 && age < 20) return cap;
            limit = screen ? 250 : 1000;
            if (rc >= 7 && !screen && fast_approach && cap >= 8000 && delta >= 10) limit = 1200;
            if (!screen && margin > -0.3 && cap < 6000 && -diff < 900) limit = 400;
            if (rc >= 8 && !screen && cap <= 3000 && !o->external && delta <= 2 && temp < wall-2) limit = 350;
        }
    }
    o->direction = diff > 0 ? 1 : -1;
    o->last_change = t;
    return abs(diff) > limit ? cap+o->direction*limit : desired;
}

static inline void legacy_sample(int rc, cp_shadow_t *s, bool enabled, const engine_input_t *in,
        const engine_decision_t *d, int floor, bool reliable, char extra[112]) {
    if (!enabled) {
        *s = (cp_shadow_t){0};
        snprintf(extra, 112, ",,off,,,,");
        return;
    }
    bool game = in->app_is_game || in->app_game_trigger || d->state == ARB_GAME_CAP;
    const char *screen = screen_state_name(in->screen);
    const char *scene = game ? "game" : in->screen == SCREEN_IDLE ? "idle" :
        in->screen == SCREEN_INTERACTIVE ? "screen" : "unknown";
    int ceiling = d->thermal_ceiling_ma;
    double elapsed = in->now_s - s->last_s;
    bool interrupted = s->tick && (elapsed < 0.8 || elapsed > 1.5 ||
        in->temp_deci_c < s->last_temp-10 || in->temp_deci_c > s->last_temp+10);
    if (!reliable || !isfinite(in->now_s) || in->src == CHG_SRC_NONE || in->screen == SCREEN_UNKNOWN ||
        in->current_ma <= 0 || in->current_ma > 25000 || in->temp_deci_c < 0 ||
        in->temp_deci_c > 550 || in->soc < 0 || in->soc >= 100 || in->oplus_current ||
        d->want_charge_stop || d->want_bypass || (d->state != ARB_THERMAL && d->state != ARB_GAME_CAP) ||
        floor < 1 || ceiling < floor || ceiling > 25000 || d->target_ma < floor ||
        d->active_wall_deci_c < 300 || d->active_wall_deci_c > 520 || interrupted) {
        *s = (cp_shadow_t){0};
        snprintf(extra, 112, "%s,%s,paused,,,,", screen, scene);
        return;
    }
    if (!s->tick || in->src != s->src || in->screen != s->screen || game != s->game ||
        ceiling != s->ceiling || floor != s->floor || d->active_wall_deci_c != s->wall) {
        *s = (cp_shadow_t){.ceiling=ceiling, .floor=floor, .cap=ceiling, .src=in->src, .game=game,
            .screen=in->screen, .wall=d->active_wall_deci_c};
    }
    s->last_s = in->now_s;
    s->last_temp = in->temp_deci_c;
    /* A stricter engine target is immediate, not a change of scene. Keep
     * the window when the same game crosses its daily thermal limit. */
    int upper = d->target_ma < ceiling ? d->target_ma : ceiling;
    if (s->cap > upper) {
        s->cap = upper;
        s->observer.direction = -1;
        s->observer.last_change = s->tick;
    }
    s->cap = legacy_adapt(&s->observer, in, s->tick++, s->wall, s->cap, upper, floor, game, rc);
    if (!s->observer.ready) {
        snprintf(extra, 112, "%s,%s,warming,,,,", screen, scene);
        return;
    }
    snprintf(extra, 112, "%s,%s,ready,%d,%.3f,%.2f,%d", screen, scene,
             s->cap, s->observer.net_w,
             s->observer.lead_c, s->observer.external);
}

#endif
