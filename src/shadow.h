#ifndef CP_SHADOW_H
#define CP_SHADOW_H
#include "thermal_observer.h"
#include <stdio.h>

typedef struct {
    cp_observer_t observer;
    int tick, cap, ceiling, floor, wall, last_temp;
    double last_s;
    bool game;
    screen_state_t screen;
    charge_src_t src;
} cp_shadow_t;

/* Only the CSV extension leaves this observer. No HAL, config or engine state. */
static inline void shadow_sample(cp_shadow_t *s, bool enabled, const engine_input_t *in,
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
    s->cap = tide_adapt(&s->observer, in, s->tick++, s->wall, s->cap, upper, floor, game);
    if (!s->observer.ready) {
        snprintf(extra, 112, "%s,%s,warming,,,,", screen, scene);
        return;
    }
    snprintf(extra, 112, "%s,%s,ready,%d,%.3f,%.2f,%d", screen, scene,
             s->cap, s->observer.net_w,
             s->observer.lead_c, s->observer.external);
}
#endif
