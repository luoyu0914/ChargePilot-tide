#ifndef CP_PREDICTOR_H
#define CP_PREDICTOR_H

#include <stdbool.h>

#define CP_PRED_MAX_SAMPLES 128

typedef enum {
    PRED_HOLD = 0,
    PRED_TIGHTEN_UPPER,
    PRED_TIGHTEN_FORECAST,
    PRED_TIGHTEN_RISE,
    PRED_RELAX_CANDIDATE
} pred_signal_t;

typedef struct {
    double time_s;
    int temp_deci_c;
} pred_sample_t;

typedef struct {
    pred_sample_t samples[CP_PRED_MAX_SAMPLES];
    int count;
} cp_predictor_t;

typedef struct {
    bool valid_trend;
    int sample_count;
    double span_s;
    double slope_c_per_min;
    double pred_temp_c;
    double control_temp_c; /* weighted temperature for daily control only */
    int pred_temp_deci_c;
    pred_signal_t signal;
} pred_result_t;

void predictor_reset(cp_predictor_t *p);
void predictor_push(cp_predictor_t *p, double now_s, int temp_deci_c);
pred_result_t predictor_evaluate(const cp_predictor_t *p, int wall_deci_c, int band_deci_c, int horizon_s);
const char *pred_signal_name(pred_signal_t sig);

#endif /* CP_PREDICTOR_H */
