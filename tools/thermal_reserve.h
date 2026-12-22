#ifndef CP_THERMAL_RESERVE_H
#define CP_THERMAL_RESERVE_H

/* Shared by the offline plant, mock HAL tests and opt-in wired pilot. No device I/O. */
#include "thermal_inertia.h"
#include "../src/tide_guard.h"

typedef struct {
    cp_shadow_t sampler;
    recovery_t recovery;
    inertia_t heat;
    tide_reserve_t reserve;
} reserve_state_t;

typedef struct {
    int target, proposed;
    bool cut, held;
} reserve_step_t;

static inline int reserve_missing(reserve_state_t *state, double now, int previous) {
    recovery_t *r = &state->recovery;
    recovery_gap(r, EARLY_ONLY, now);
    state->sampler = (cp_shadow_t){0};
    state->reserve.gap = true;
    int target = r->stale || r->stepped ? r->cap : previous;
    state->reserve.cap_ma = target;
    return target;
}

/* The caller owns the session boundary and commits the new state only after
 * confirmation. A stalled loop has no failed poll; mark the gap on wake. */
static inline reserve_step_t reserve_sample(reserve_state_t *state, const engine_input_t *in,
        const engine_decision_t *d, int floor, bool gap) {
    cp_shadow_t *s = &state->sampler;
    recovery_t *r = &state->recovery;
    prior_step_t before = prior_step(s);
    reserve_step_t step = {0};
    step.proposed = recovery_sample(r, EARLY_ONLY, s, in, d, floor, 1, &step.cut);
    step.target = step.proposed;
    step.held = inertia_sample(&state->heat, BRAKE, before, s, r, in, &step.target);
    state->reserve.gap |= gap;
    int ma = tide_reserve_limit(&state->reserve, in->now_s, in->current_ma,
                                d->active_wall_deci_c-in->temp_deci_c, floor, step.target);
    if (ma < step.target) {
        set_step_cap(s, r, in, &step.target, ma);
        state->heat.previous_ma = ma;
        s->observer.direction = -1;
        s->observer.last_change = s->tick-1;
    }
    return step;
}
#endif
