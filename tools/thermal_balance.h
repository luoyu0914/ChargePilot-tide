#ifndef TIDE_THERMAL_BALANCE_H
#define TIDE_THERMAL_BALANCE_H

#include "thermal_steps.h"

typedef struct {
    double start;
    int temp;
    bool trimmed;
} plateau_t;

/* One 100 mA trim per flat interval, using elapsed time rather than poll count. */
static inline bool plateau_cut(plateau_t *p, const cp_shadow_t *s, const engine_input_t *in,
                               int previous, int proposed) {
    int margin = s->wall-in->temp_deci_c;
    if (margin > 5 || previous != proposed || previous < 2000 || previous-s->floor < 200 ||
        in->temp_deci_c != p->temp) {
        *p = (plateau_t){.start=in->now_s, .temp=in->temp_deci_c};
    } else if (!p->trimmed && in->now_s-p->start >= 300 && (s->tick-1)%10 == 0) {
        p->trimmed = true;
        return true;
    }
    return false;
}

static inline bool cooling(const cp_shadow_t *s, double mean_temp, int temp) {
    if (s->tick < 20 || s->observer.external || mean_temp-temp < 0.5) return false;
    for (int i=1; i<=20; ++i)
        if (s->observer.temperature[(s->tick-i)%40] > s->wall-10) return false;
    return true;
}

#endif
