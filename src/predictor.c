#include "predictor.h"

#include <math.h>
#include <string.h>

void predictor_reset(cp_predictor_t *p) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
}

void predictor_push(cp_predictor_t *p, double now_s, int temp_deci_c) {
    if (!p) return;
    if (temp_deci_c < 0 || temp_deci_c > 850) {
        predictor_reset(p);
        return;
    }

    /* Reset history if monotonic time moved backwards */
    if (p->count > 0 && now_s < p->samples[p->count - 1].time_s - 0.001) {
        predictor_reset(p);
    }

    /* Append sample (drop oldest if buffer full) */
    if (p->count >= CP_PRED_MAX_SAMPLES) {
        memmove(&p->samples[0], &p->samples[1], (size_t)(CP_PRED_MAX_SAMPLES - 1) * sizeof(pred_sample_t));
        p->count = CP_PRED_MAX_SAMPLES - 1;
    }
    p->samples[p->count].time_s = now_s;
    p->samples[p->count].temp_deci_c = temp_deci_c;
    p->count++;

    /* Prune samples older than 60.0s window: keep [now_s - 60.0, now_s] */
    double cutoff = now_s - 60.0 - 1e-9;
    int first_keep = 0;
    while (first_keep < p->count && p->samples[first_keep].time_s < cutoff) {
        first_keep++;
    }
    if (first_keep > 0) {
        int remain = p->count - first_keep;
        if (remain > 0) {
            memmove(&p->samples[0], &p->samples[first_keep], (size_t)remain * sizeof(pred_sample_t));
        }
        p->count = remain;
    }
}

/* Catch a rapid restart before a minute of data is available. Require
 * sustained heating in both halves, not a jump in one sensor reading. */
static bool sustained_rise(const cp_predictor_t *p, int wall) {
    int end = p->count - 1;
    const pred_sample_t *s = p->samples;
    if (end < 10 || s[end].temp_deci_c < wall - 10 ||
        s[end].temp_deci_c < s[end-1].temp_deci_c) return false;
    for (int n = 1; n <= 30 && n <= end; ++n) {
        int i = end - n;
        double dt = s[i+1].time_s - s[i].time_s;
        if (dt < 0.8 || dt > 1.5) return false;
        if (n != 10 && n != 30) continue;
        int a = s[i].temp_deci_c, b = s[end - n/2].temp_deci_c, c = s[end].temp_deci_c;
        if (b - a >= 2 && c - b >= 2 && c - a >= (n == 10 ? 5 : 4)) return true;
    }
    return false;
}

pred_result_t predictor_evaluate(const cp_predictor_t *p, int wall_deci_c, int band_deci_c, int horizon_s) {
    pred_result_t res;
    memset(&res, 0, sizeof(res));
    res.signal = PRED_HOLD;

    if (!p || p->count <= 0) {
        return res;
    }

    if (horizon_s <= 0) horizon_s = 90;
    if (band_deci_c < 3) band_deci_c = 3;

    int n = p->count;
    double origin = p->samples[0].time_s;
    double sx = 0.0, sy = 0.0, sxy = 0.0, sxx = 0.0;
    int latest = p->samples[n - 1].temp_deci_c;
    double span = p->samples[n - 1].time_s - origin;

    for (int i = 0; i < n; i++) {
        double x = p->samples[i].time_s - origin;
        double y = (double)p->samples[i].temp_deci_c;
        sx += x;
        sy += y;
        sxy += x * y;
        sxx += x * x;
    }

    double den = (double)n * sxx - sx * sx;
    bool valid = (span >= 50.0 - 1e-9 && n >= 8 && den > 1e-9);
    double slope_deci_per_s = valid ? (((double)n * sxy - sx * sy) / den) : 0.0;
    double pred_deci = (double)latest + (slope_deci_per_s > 0.0 ? slope_deci_per_s * (double)horizon_s : 0.0);

    double upper = (double)(wall_deci_c + band_deci_c);
    double lower = (double)(wall_deci_c - band_deci_c);

    /* A long linear extrapolation magnifies transient spikes. Keep the raw
     * forecast visible, but taper its weight beyond the default horizon. */
    double weight = horizon_s <= 90 ? 0.5 : 90.0 / (90.0 + horizon_s);
    double control = latest + weight * (pred_deci - latest);
    res.control_temp_c = control / 10.0;

    /* The minute-long slope can still be negative when heating restarts. */
    bool rebound = false;
    for (int i = n - 2; i >= 0 && p->samples[n - 1].time_s - p->samples[i].time_s <= 12.0; --i) {
        if (latest - p->samples[i].temp_deci_c >= 2) {
            rebound = true;
            break;
        }
    }
    if ((double)latest >= upper && slope_deci_per_s >= -0.02 - 1e-12) {
        res.signal = PRED_TIGHTEN_UPPER;
    } else if (valid && slope_deci_per_s > 0.02 + 1e-12 && control >= upper - 1e-9) {
        res.signal = PRED_TIGHTEN_FORECAST;
    } else if (sustained_rise(p, wall_deci_c)) {
        res.signal = PRED_TIGHTEN_RISE;
    } else if (valid && !rebound && control < lower - 1e-9 && slope_deci_per_s <= 0.02 + 1e-12) {
        res.signal = PRED_RELAX_CANDIDATE;
    } else {
        res.signal = PRED_HOLD;
    }

    res.valid_trend = valid;
    res.sample_count = n;
    res.span_s = span;
    res.slope_c_per_min = slope_deci_per_s * 6.0;
    res.pred_temp_c = pred_deci / 10.0;
    res.pred_temp_deci_c = (int)llround(pred_deci);
    return res;
}

const char *pred_signal_name(pred_signal_t sig) {
    switch (sig) {
        case PRED_TIGHTEN_RISE: return "tighten_rise";
        case PRED_TIGHTEN_UPPER:    return "tighten_upper";
        case PRED_TIGHTEN_FORECAST: return "tighten_forecast";
        case PRED_RELAX_CANDIDATE:  return "relax_candidate";
        default:                    return "hold";
    }
}
