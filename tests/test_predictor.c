#include "../src/predictor.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_warsaw_oem_replay(const char *csv_path) {
    FILE *fp = fopen(csv_path, "r");
    if (!fp) {
        fprintf(stderr, "FAIL: cannot open %s\n", csv_path);
        exit(1);
    }

    cp_predictor_t pred;
    predictor_reset(&pred);

    char line[512];
    /* Skip header */
    assert(fgets(line, sizeof(line), fp) != NULL);

    int rows = 0;
    int hold_cnt = 0;
    int relax_cnt = 0;
    int tighten_cnt = 0;

    while (fgets(line, sizeof(line), fp)) {
        double elapsed = 0.0, temp_c = 0.0, exp_slope = 0.0, exp_pred = 0.0;
        long raw_curr = 0, buck_raw = 0;
        char exp_dec[64] = "";

        int n = sscanf(line, "%lf,%lf,%ld,%ld,%lf,%lf,%63s",
                       &elapsed, &temp_c, &raw_curr, &buck_raw, &exp_slope, &exp_pred, exp_dec);
        if (n < 7) continue;

        int temp_deci = (int)llround(temp_c * 10.0);
        predictor_push(&pred, elapsed, temp_deci);
        pred_result_t res = predictor_evaluate(&pred, 420, 10, 45);

        double slope_diff = fabs(res.slope_c_per_min - exp_slope);
        double pred_diff = fabs(res.pred_temp_c - exp_pred);
        const char *got_dec = pred_signal_name(res.signal);

        if (slope_diff > 0.015 || pred_diff > 0.025 || strcmp(got_dec, exp_dec) != 0) {
            fprintf(stderr,
                    "FAIL row %d (t=%.2f): slope got=%.3f exp=%.3f | pred got=%.2f exp=%.2f | dec got=%s exp=%s\n",
                    rows + 1, elapsed, res.slope_c_per_min, exp_slope, res.pred_temp_c, exp_pred, got_dec, exp_dec);
            fclose(fp);
            exit(1);
        }

        if (res.signal == PRED_HOLD) hold_cnt++;
        else if (res.signal == PRED_RELAX_CANDIDATE) relax_cnt++;
        else tighten_cnt++;

        rows++;
    }
    fclose(fp);

    assert(rows == 60);
    assert(hold_cnt == 56);
    assert(relax_cnt == 4);
    assert(tighten_cnt == 0);
    printf("PASS: warsaw_oem_replay regression (%d rows: hold=%d, relax=%d, tighten=%d)\n",
           rows, hold_cnt, relax_cnt, tighten_cnt);
}

static void test_synthetic_scenarios(void) {
    cp_predictor_t p;

    /* 1. rising -> tighten_forecast */
    predictor_reset(&p);
    for (int i = 0; i <= 12; i++) {
        predictor_push(&p, i * 5.0, 414 + i); /* 41.4 -> 42.6 over 60s (+1.2 C/min), pred 43.5 >= 43.0 */
    }
    pred_result_t r = predictor_evaluate(&p, 420, 10, 45);
    assert(r.valid_trend);
    assert(r.signal == PRED_TIGHTEN_FORECAST);

    /* 2. falling from upper edge -> hold */
    predictor_reset(&p);
    for (int i = 0; i <= 12; i++) {
        predictor_push(&p, i * 5.0, 444 - i); /* 44.4 -> 43.2 (-1.2 C/min < -0.12 C/min) */
    }
    r = predictor_evaluate(&p, 420, 10, 45);
    assert(r.valid_trend);
    assert(r.signal == PRED_HOLD);

    /* 3. cool_stable -> relax_candidate */
    predictor_reset(&p);
    for (int i = 0; i <= 12; i++) {
        predictor_push(&p, i * 5.0, 380);
    }
    r = predictor_evaluate(&p, 420, 10, 45);
    assert(r.valid_trend);
    assert(r.signal == PRED_RELAX_CANDIDATE);

    /* 4. upper_flat -> tighten_upper */
    predictor_reset(&p);
    for (int i = 0; i <= 12; i++) {
        predictor_push(&p, i * 5.0, 430);
    }
    r = predictor_evaluate(&p, 420, 10, 45);
    assert(r.signal == PRED_TIGHTEN_UPPER);

    /* 5. narrow_band (±0.3 C) -> tighten_forecast */
    predictor_reset(&p);
    for (int i = 0; i <= 12; i++) {
        predictor_push(&p, i * 5.0, 416 + (i / 2)); /* 41.6 -> 42.2 (+0.6 C/min), pred 42.65 >= 42.3 */
    }
    r = predictor_evaluate(&p, 420, 3, 45);
    assert(r.valid_trend);
    assert(r.signal == PRED_TIGHTEN_FORECAST);

    printf("PASS: synthetic predictor scenarios (rising, falling, cool_stable, upper_flat, narrow_band)\n");
}

static void test_control_temperature(void) {
    cp_predictor_t p = {0};
    for (int i = 0; i <= 12; i++) predictor_push(&p, i * 5, 408 + i);
    pred_result_t r = predictor_evaluate(&p, 420, 10, 0);
    assert(fabs(r.pred_temp_c - 43.8) < 1e-8);
    assert(fabs(r.control_temp_c - 42.9) < 1e-8);
    assert(r.signal == PRED_HOLD); /* Raw prediction alone crosses 43. */
    r = predictor_evaluate(&p, 420, 10, 120);
    assert(fabs(r.pred_temp_c - 44.4) < 1e-8);
    assert(fabs(r.control_temp_c - (42 + 2.4 * 3 / 7)) < 1e-8);
    assert(r.signal == PRED_TIGHTEN_FORECAST);
    r = predictor_evaluate(&p, 430, 10, 300);
    assert(fabs(r.pred_temp_c - 48) < 1e-8);
    assert(fabs(r.control_temp_c - (42 + 6.0 * 3 / 13)) < 1e-8);
    assert(r.signal == PRED_HOLD);
    predictor_push(&p, 125, 391);
    r = predictor_evaluate(&p, 420, 10, 90);
    assert(!r.valid_trend && r.control_temp_c == 39.1 && r.signal == PRED_HOLD);
    predictor_reset(&p);
    for (int i = 0; i <= 20; i++) predictor_push(&p, i * 3, 411 - i);
    r = predictor_evaluate(&p, 420, 10, 300);
    assert(r.control_temp_c == 39.1 && r.signal == PRED_RELAX_CANDIDATE);
    predictor_push(&p, 63, 393);
    r = predictor_evaluate(&p, 420, 10, 90);
    assert(r.slope_c_per_min < 0 && r.signal == PRED_HOLD);
    predictor_reset(&p);
    for (int i = 0; i < 100; ++i) {
        predictor_push(&p, i * 3, 420 + i % 3 - 1);
        assert(predictor_evaluate(&p, 420, 3, 300).signal == PRED_HOLD);
    }
    puts("PASS: horizon weighting, cold start, cooling, rebound and noise");
}

int main(int argc, char **argv) {
    test_control_temperature();
    const char *csv = (argc > 1) ? argv[1] : "tests/fixtures/warsaw_oem_replay.csv";
    test_warsaw_oem_replay(csv);
    test_synthetic_scenarios();
    return 0;
}
