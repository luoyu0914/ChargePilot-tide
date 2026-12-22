#ifndef CP_THERMAL_OBSERVER_H
#define CP_THERMAL_OBSERVER_H
#include "engine.h"
#include <math.h>
#include <stdlib.h>

/* Estimate net heat leaving the cell from the last 40 s of measured
 * current and sensor temperature. The controller does not see the plant's
 * resistance, body temperature, ambient, cooling or workload schedule. */
typedef struct {
    double squared[40], sum, net_w, equilibrium_a;
    int temperature[40], last_change, direction, samples;
    double lead_c;
    bool ready, external;
    int negative_windows;
    int tail_sums[12];
} cp_observer_t;

static inline int tide_adapt(cp_observer_t *o, const engine_input_t *in, int t, int wall,
                 int cap, int ceiling, int floor, bool game) {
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
    /* A sustained residual plus fast battery heating can outlast a game
     * hold. Do not infer a surge from the CPU temperature or a single spike. */
    bool surge = game && o->external && delta >= 4 && wall - temp <= 18;
    double lead = surge ? 60 : o->external ? 32 : 18;
    /* Allow for lag under load. A single sensor cannot identify its own bias. */
    bool sustained_rise = !game && delta >= 6 && (jitter || rises >= 4);
    if (sustained_rise && in->current_ma >= 5000) lead = 40;
    o->lead_c = fmin(0.8, lead*fmax(0, slope));
    /* Reserve one more sensor count outside games, without changing the wall. */
    int gap = wall - temp - (game ? 0 : 1);
    /* Reserve a count for a rising fit. Close to the wall, quantization
     * can also hide a slow rise; don't spend the last count during cooling. */
    if (!game && jitter && in->current_ma >= 3000 && delta > 0 && gap <= 6) --gap;
    if (!game && jitter && in->current_ma >= 2500 && delta >= 0 && gap > 0 &&
        gap <= (delta > 0 ? 4 : 3)) --gap;
    /* A quiet sensor can also under-read. Preserve the last count so that
     * a single quantized edge still goes through the 40 s hold below. */
    if (!game && !jitter && gap >= 2 && gap <= (cap >= 2500 ? 6 : 3)) --gap;
    bool screen = in->screen == SCREEN_INTERACTIVE;
    bool idle = !game && in->screen == SCREEN_IDLE;
    /* Compare ten-sample means 120 s apart. The first sum was recorded
     * at t=40. Require two counts under chatter and reject a falling edge. */
    int bucket = t/10 % 12;
    int drift = tail - o->tail_sums[bucket];
    o->tail_sums[bucket] = tail;
    bool slow_rise = idle && t >= 160 && drift >= (jitter ? 20 : 10) && raw_delta >= 0 &&
                     delta >= 0 && in->current_ma >= 2300 && cap <= 5000;
    if (slow_rise && gap >= 2 && gap <= 5) gap = gap > 3 ? 3 : gap-1;
    /* At high current the cell can outrun the sensor. Reserve a second
     * forecast in the margin only; lead_c remains the single prediction. */
    double reserve = !screen && sustained_rise && in->current_ma >= 10000 ? o->lead_c : 0;
    double margin = gap/10. - reserve - (screen ? 0.1 : 0.3) - o->lead_c;
    /* Recent I^2 heating persists after current drops. At >=8 A RMS use
     * a bounded share of its no-cooling estimate only on a confirmed rise.
     * This is a margin, not a measurement of cell temperature or delay. */
    if (idle && o->sum >= 40*8*8 && delta >= 4 && rises >= 4 && raw_delta > 0) {
        double heat_c = 0.030*o->sum/110;
        margin -= fmin(2.5, heat_c*0.8);
    }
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
        limit = gap >= 10 ? 400 : gap >= 7 && (!idle || cap < 2500) ? 200 : 100;
    } else {
        if (-diff < (game ? 100 : cap >= 6000 ? 350 : 200)) return cap;
        if (game) {
            /* Persistent residual heat near the wall overrides the game hold. */
            if (margin > 0 && age < 40 && !surge && !(o->external && gap <= 5)) return cap;
            limit = 150;
            bool heating = o->external && delta > 0;
            if (surge || (heating && gap <= 2)) limit = 250;
            else if (margin > -0.3 && -diff < 300 && !(heating && gap <= 4))
                limit = -diff < 150 ? 50 : 100;
        } else if (delta <= 1 && gap > 0 && !o->external && cap <= 5000) {
            /* One sensor count changes the inferred power by 0.275 W.
             * Do not spend the same rising edge four times in overlapping windows. */
            if (gap >= 4 || age < 40) return cap;
            /* A quiet plateau may hide a slow rise. Allow a small step after
             * five minutes without changes, never on a falling edge here. */
            bool plateau = gap == 2 && !jitter && delta == 0 && age >= 300 && in->current_ma >= 2000;
            if (delta <= 0 && !plateau && ((gap > 1 && !slow_rise) || age < 100)) return cap;
            limit = delta <= 0 || age >= 300 ? 100 : (gap == 3 || age >= 150) ? 250 : 500;
        } else {
            /* On a fast approach a lagging sensor can still show ample room. */
            bool fast_approach = (delta >= 8 && gap <= 24) || (sustained_rise && gap <= 32);
            if (!fast_approach && margin > 0 && age < 20) return cap;
            limit = screen ? 250 : 1000;
            if (!screen && fast_approach && cap >= 8000 && delta >= 10) limit = 1200;
            if (!screen && margin > -0.3 && cap < 6000 && -diff < 900) limit = 400;
            if (!screen && cap <= 3000 && !o->external && delta <= 2 && temp < wall-2) limit = 350;
        }
    }
    o->direction = diff > 0 ? 1 : -1;
    o->last_change = t;
    return abs(diff) > limit ? cap+o->direction*limit : desired;
}
#endif
