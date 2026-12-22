#ifndef TIDE_THERMAL_SETTLE_H
#define TIDE_THERMAL_SETTLE_H

/* Offline only. All state belongs to one continuous observation window. */
#include "thermal_margin.h"

typedef struct {
    bool hot, probed;
    int anchor_ma, anchor_temp;
    int edge_ma, edge_temp;
    double edge_s, stable_since;
} settle_t;

/* Only soften a repeated cut at the same quantization boundary. The first
 * crossing is indistinguishable from the start of another heating pulse. */
static inline bool repeated_edge(settle_t *h, const cp_shadow_t *s, const engine_input_t *in,
        const margin_view_t *v, int prev, int proposal) {
    if (s->tick < 241 || proposal != prev || prev < s->floor+350 || prev >= 2500 ||
        abs(in->current_ma-prev) > 100 || s->wall-in->temp_deci_c < 7 || !v->single_step ||
        s->observer.external || fabs(v->drift) > 0.12 || v->projected < 0.2) {
        h->edge_ma = 0;
        return false;
    }
    bool repeat = h->edge_ma && h->edge_temp == in->temp_deci_c &&
                  abs(h->edge_ma-prev) <= 150 && in->now_s-h->edge_s >= 240;
    h->edge_ma = prev;
    h->edge_temp = in->temp_deci_c;
    h->edge_s = in->now_s;
    return repeat;
}

/* The long-window RMS is an observed operating point, not a measurement
 * of sustainable current. Do not chase the same quantized edge repeatedly. */
static inline int settle_anchor(settle_t *h, int temp, int prev, int full_cut, double mean_square) {
    int rms = (int)(sqrt(mean_square)*20)*50;
    h->anchor_ma = rms < prev-100 ? rms : prev-100;
    if (h->anchor_ma < full_cut) h->anchor_ma = full_cut;
    h->anchor_temp = temp;
    h->probed = false;
    h->stable_since = 0;
    return h->anchor_ma;
}

static inline bool cool_window(const cp_shadow_t *s, int max_temp) {
    for (int i=0; i<40; ++i)
        if (s->observer.temperature[i] > max_temp) return false;
    return true;
}

static inline void settle_observe(settle_t *h, const cp_shadow_t *s, int temp, int previous) {
    if (temp < h->edge_temp-1 || temp > h->edge_temp || s->observer.external) h->edge_ma = 0;
    if (previous == s->floor && s->wall-temp <= 3) h->hot = true;
    if (h->hot && temp <= s->wall-16 && cool_window(s, s->wall-16)) h->hot = false;
    if (h->anchor_ma && temp <= h->anchor_temp-2 && cool_window(s, h->anchor_temp-2)) h->anchor_ma = 0;
}

/* A single rising edge must persist for at least five samples. This is
 * only a second trigger for the usual cut, not a second cut per window. */
static inline bool return_rise(const margin_view_t *v, const cp_shadow_t *s,
                               const engine_input_t *in) {
    return v->single_step && v->rise >= 0.05 && v->drift >= 0 && v->projected <= 1.0 &&
           s->wall-in->temp_deci_c <= 13;
}

/* Budget half a sensor count of excess I^2 heating for the next minute.
 * Recent cooling cannot pay for another step. Keep a positive increment:
 * this is a size limit on an already approved rise, not another veto. */
static inline int glide_limit(const cp_observer_t *o, double mean_square, int prev, int target) {
    double recent = fmax(0, o->sum/40);
    double pending = fmax(0, recent-mean_square);
    double budget = 0.05*110/(0.030*60);
    double ceiling = sqrt(recent+fmax(0, budget-pending))*1000;
    int step = (int)(fmax(0, ceiling-prev)/50)*50;
    int cap = prev + (step < 100 ? 100 : step);
    return target < cap ? target : cap;
}

/* Test the cost of a stale anchor separately from the heat budget. A
 * single changed reading breaks the plateau, even between decisions. */
static inline void probe_watch(settle_t *h, const cp_shadow_t *s, const engine_input_t *in, int prev) {
    if (h->probed || !h->anchor_ma || prev != h->anchor_ma || h->hot || s->observer.external ||
        s->wall-in->temp_deci_c < 9 || abs(in->current_ma-prev) > 100 ||
        in->temp_deci_c != s->observer.temperature[(s->tick-2)%40]) h->stable_since = 0;
    else if (!h->stable_since) h->stable_since = in->now_s;
}

static inline bool refill_bonus(const margin_view_t *v, const cp_shadow_t *s,
                                const engine_input_t *in, int prev, int target) {
    return s->tick >= 121 && prev >= 1500 && prev < 2500 && target > prev &&
           !s->observer.external && !v->noisy && abs(in->current_ma-prev) <= 100 &&
           v->rise <= 0 && v->drift <= 0 && v->projected >= 0.8 &&
           cool_window(s, s->wall-9);
}
#endif
