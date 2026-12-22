/* Offline only: link engine.c, config.c and predictor.c, never a HAL. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../src/shadow.h"
#include "thermal_legacy.h"
#include "thermal_budget.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CURRENT_VARIANT = 11 };

typedef struct {
    const char *name;
    double ambient, initial, load, conductance;
    enum { IDLE, GAME, SCREEN } scene;
    int change, cell_j_per_k;
} scenario_t;

static const scenario_t cases[] = {
    {"idle", 25, 35, 0.7, 0.24, IDLE, 0, 110},
    {"game", 27, 37, 3.0, 0.24, GAME, 0, 110},
    {"hot", 35, 39, 0.9, 0.18, IDLE, 0, 110},
    {"stress", 35, 39, 4.5, 0.20, GAME, 0, 110},
    {"cooler", 30, 38, 0.9, 0.20, IDLE, 1, 110},
    {"burst", 28, 38, 2.0, 0.24, GAME, 2, 110},
    {"screen", 25, 35, 1.5, 0.24, SCREEN, 0, 110},
};

static const struct {
    const char *name;
    int bias_deci;
    uint32_t seed;
} probes[] = {
    {"nominal", 0, 0}, {"low", -1, 0}, {"high", 1, 0},
    {"noise1", 0, 1}, {"noise2", 0, 2}, {"noise3", 0, 3}, {"noise4", 0, 4},
    {"mixed1", -1, 73}, {"mixed2", -1, 137},
};

/* Experimental secondary ceiling, not a replacement for engine protections.
 * Re-evaluate every 10 s. Look 90 s ahead only on a rising trend. */
static int guard(int cap, int ceiling, int floor, int wall, int temp, int rise) {
    int margin = wall - (ceiling <= 2000 ? 3 : 4) - temp - (rise > 0 ? 3*rise : 0);
    if (margin < 0) cap -= (int)fmin(1500, -margin*fmax(cap,ceiling <= 2000 ? 2000 : 6000)*0.006);
    else if (margin >= 4 && rise <= 0) cap += (int)fmin(600, (margin-2)*25);
    return cap < floor ? floor : cap > ceiling ? ceiling : cap;
}

/* Offline sensitivity experiment only. CPU is a proxy driven by present load,
 * not a measurement or an input to the module's advice. */
typedef enum { FLAT, TRACK, DELAYED, MISSING, FALSE_RISE } signal_t;
typedef struct {
    double cpu, history[21], delay[30], peak;
    int first, cuts, over, edits, last, stops;
} lead_trial_t;

static int trial_limit(lead_trial_t *trial, int t, signal_t signal, double load,
                       int hold, int ceiling, int floor, int target) {
    if (signal == MISSING) return target;
    double reading = trial->cpu;
    if (signal == DELAYED) {
        reading = t < 30 ? trial->cpu : trial->delay[t%30];
        trial->delay[t%30] = trial->cpu;
    }
    trial->history[t%21] = reading;
    /* For the monotone onset, these are the medians of the oldest and
     * newest five readings. Each experiment contains at most one event. */
    if (t >= 20 && trial->first < 0 &&
        trial->history[(t-2)%21] - trial->history[(t-18)%21] >= 3)
        trial->first = t;
    if (signal == FALSE_RISE && t >= 300 && t < 360) load += 3;
    if (signal != FLAT) trial->cpu += (35 + 4*load - trial->cpu)/12;
    int limit = ceiling-500 > floor ? ceiling-500 : floor;
    if (trial->first >= 0 && t-trial->first < hold && target > limit) {
        ++trial->cuts;
        return limit;
    }
    return target;
}

static void run_case(const scenario_t *s, int variant, int resistance_mohm, int lag, bool extended,
                     int bias_deci, uint32_t seed, signal_t signal, int hold) {
    lead_trial_t trial = {.cpu=35+4*s->load, .first=-1};
    uint32_t rng = seed;
    cp_shadow_t tide = {0};
    cp_observer_t obs = {0};
    cp_config_t cfg;
    config_init_defaults(&cfg);
    strcpy(cfg.games[0], "com.test.game");
    cfg.games_count = 1;
    cfg.game_policy = GAME_POLICY_CURRENT;
    cfg.bypass_temp_enable = 0;
    cp_engine_t eng;
    engine_init(&eng);
    engine_input_t in = {.src=CHG_SRC_WIRED, .soc=45, .hal_wired_max_ma=12000,
        .hal_caps=HAL_CAP_WIRED_CURR|HAL_CAP_CHARGE_DISABLE,
        .screen=s->scene == IDLE ? SCREEN_IDLE : SCREEN_INTERACTIVE,
        .app_is_game=s->scene == GAME, .fg_pkg=s->scene == GAME ? cfg.games[0] : ""};
    int ceiling = s->scene == GAME ? cfg.game_max_ma : in.hal_wired_max_ma;
    int cap = ceiling, history[3] = {0};
    double cell=s->initial, body=cell-1, sensor=cell, amps=0;
    double soc = extended ? 15 : 45;
    for (int t=0; t<(extended ? 7200 : 1200); ++t) {
        if (!(t % 512)) sim_yield();
        in.soc = (int)soc;
        in.now_s = 1000+t;
        in.temp_deci_c = (int)lround(sensor*10) + bias_deci;
        if (seed) {
            /* Same per-second perturbation for every policy, after quantization. */
            rng = 1664525u*rng + 1013904223u;
            in.temp_deci_c += (int)((rng >> 16) % 3) - 1;
        }
        in.current_ma = (int)lround(amps*1000);
        engine_decision_t d = engine_step(&eng, &cfg, &in);
        assert(!d.want_bypass && d.target_ma >= cfg.min_safe_ma && d.target_ma <= ceiling);
        if (in.temp_deci_c >= cfg.hard_cutoff_deci) assert(d.want_charge_stop);
        if (variant == 1 && t%10 == 0) {
            if (t >= 30) cap = guard(cap, ceiling, cfg.min_safe_ma, d.active_wall_deci_c,
                               in.temp_deci_c, in.temp_deci_c-history[t/10%3]);
            history[t/10%3] = in.temp_deci_c;
        }
        if (variant == 2 || variant == 3)
            cap = thermal_adapt(&obs, &in, t, d.active_wall_deci_c, cap, ceiling, cfg.min_safe_ma, d.want_charge_stop, variant == 3);
        if (variant >= 4) {
            /* Use the module's eligibility checks and serialized advice, not raw cap. */
            char extra[112];
            if (variant >= 5 && variant < CURRENT_VARIANT)
                legacy_sample(variant - 2, &tide, true, &in, &d, cfg.min_safe_ma, true, extra);
            else
                (variant == 4 ? rc2_sample : shadow_sample)(&tide, true, &in, &d, cfg.min_safe_ma, true, extra);
            obs = tide.observer;
            cap = ceiling;
            if (obs.ready) {
                const char *advice = strstr(extra, ",ready,");
                if (!advice || sscanf(advice, ",ready,%d", &cap) != 1) abort();
                assert(cap <= d.target_ma);
            }
        }
        assert(cap >= cfg.min_safe_ma && cap <= ceiling);
        int target = d.want_charge_stop ? 0 : (cap < d.target_ma ? cap : d.target_ma);
        assert(target <= d.target_ma && (!d.want_charge_stop || !target));
        bool changed = t >= 300 && t < 780;
        double conductance = changed && s->change == 1 ? 0.55 : s->conductance;
        double load = changed && s->change == 2 ? 5.0 : s->load;
        if (hold >= 0) {
            int limited = trial_limit(&trial, t, signal, load, hold, ceiling, cfg.min_safe_ma, target);
            assert(limited <= target && (limited >= cfg.min_safe_ma || d.want_charge_stop));
            trial.edits += t > 0 && trial.last != limited;
            trial.last = target = limited;
            trial.peak = fmax(trial.peak, cell);
            trial.over += round(cell*1e4) > d.active_wall_deci_c*1000;
            trial.stops += d.want_charge_stop;
        }
        /* Synthetic 6 Ah pack, linear acceptance taper above 75%.
         * Keep requested and accepted current separate, including at full. */
        double acceptance = soc >= 100 ? 0 : fmin(12, 0.3+11.7*(100-soc)/25);
        amps = target ? amps + (target/1000.0-amps)/3 : 0;
        if (extended) {
            amps = fmin(amps, fmin(acceptance, (100-soc)*216));
            soc = fmin(100, soc + amps/216);
            assert(soc >= 15 && soc <= 100 && amps >= 0);
        }
        if (hold < 0) {
            printf("%s,%d,%d,%d,%d,%.4f,%.4f,%.1f,%.1f,%d,%d,%.4f,%d,%.2f,%.2f,%.4f,%.4f,%d",s->name,variant,
                   resistance_mohm,lag,t,cell,body,in.temp_deci_c/10.,d.active_wall_deci_c/10.,
                   d.target_ma,target,amps,d.want_charge_stop,conductance,load,
                   obs.net_w,obs.equilibrium_a,obs.ready);
            if (extended) printf(",%.6f,%.4f,%d",soc,acceptance,obs.external);
            putchar('\n');
        }
        /* Explicit 1 s energy balance (W, J/K). Use pre-step temperatures
         * for both nodes so internal heat transfer cancels exactly. */
        double transfer=0.8*(cell-body), cooling=conductance*(body-s->ambient);
        double battery_heat=amps*amps*resistance_mohm/1000.;
        double body_heat=load+0.16*amps;
        cell += (battery_heat-transfer)/s->cell_j_per_k;
        body += (body_heat+transfer-cooling)/90;
        sensor += (cell-sensor)/lag;
        assert(isfinite(cell) && isfinite(body));
    }
    if (hold >= 0) {
        const char *signals[] = {"flat", "track", "delayed", "missing", "false_rise"};
        printf("%s,%d,%d,%s,%d,%d,%d,%.4f,%d,%.6f,%d,%d\n", s->name, resistance_mohm,
               lag, signals[signal], hold, trial.first, trial.cuts, trial.peak, trial.over, soc,
               trial.edits, trial.stops);
    }
}

static void simulate(const scenario_t *s, int variant, int resistance_mohm, int lag, bool extended,
                     int bias_deci, uint32_t seed) {
    run_case(s, variant, resistance_mohm, lag, extended, bias_deci, seed, FLAT, -1);
}

static void game_lead(void) {
    puts("case,mOhm,lag_s,proxy,hold_s,trigger_s,limited_s,peak_C,over_s,soc_end,edits,stops_s");
    for (size_t i=0; i<sizeof(cases)/sizeof(*cases); ++i) {
        const scenario_t *s = &cases[i];
        if (s->scene != GAME) continue;
        for (int r=20; r<=40; r+=10)
            for (int lag=4; lag<=12; lag+=4)
                for (int mode=FLAT; mode<=FALSE_RISE; ++mode) {
                    if (mode == FALSE_RISE && s->change) continue;
                    for (int hold=0; hold<=120; hold+=60)
                        run_case(s, CURRENT_VARIANT, r, lag, true, 0, 0, (signal_t)mode, hold);
                }
    }
}

/* Each grid keeps its own first policy and physical parameters. The
 * observer receives only the simulated readings, never this table. */
typedef struct {
    const char *flag, *label;
    int first, max_bias, min_r, max_r, step_r, cell_j_per_k;
    uint32_t seeds[4];
    int lags[6];
    int seed_count, lag_count;
} hot_grid_t;

static const hot_grid_t grids[] = {
    {"--lag-check", "lag", 7, 3, 20, 40, 10, 110, {0,929,7919,104729}, {9,18,27,36,45}, 4, 5},
    {"--bias-check", "bias", 8, 4, 20, 40, 10, 110, {0,239,1877}, {7,16,25,34,43,52}, 3, 6},
    {"--range-check", "range", 9, 4, 20, 45, 5, 110, {0,881,9973}, {11,29,47,56,65}, 3, 5},
    {"--inertia-check", "inertia", 10, 4, 22, 46, 6, 100, {0,353,8287}, {13,37,54,61,69}, 3, 5},
};

static void run_grid(scenario_t hot, const hot_grid_t *g) {
    hot.cell_j_per_k = g->cell_j_per_k;
    for (int bias=2; bias<=g->max_bias; ++bias) {
        for (int j=0; j<g->seed_count; ++j) {
            char name[48];
            snprintf(name, sizeof(name), "hot_low%d_%s%u", bias, g->label, (unsigned)g->seeds[j]);
            hot.name = name;
            for (int r=g->min_r; r<=g->max_r; r+=g->step_r)
                for (int k=0; k<g->lag_count; ++k)
                    for (int v=g->first; v<=CURRENT_VARIANT; ++v)
                        simulate(&hot, v, r, g->lags[k], true, -bias, g->seeds[j]);
        }
    }
}

int main(int argc, char **argv) {
    sim_budget_init();
    if (argc == 2 && !strcmp(argv[1], "--game-lead")) {
        game_lead();
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    bool sensors = argc == 2 && !strcmp(argv[1], "--sensor-check");
    bool holdout = argc == 2 && !strcmp(argv[1], "--sensor-holdout");
    bool validation = argc == 2 && !strcmp(argv[1], "--validation");
    const hot_grid_t *grid = NULL;
    for (size_t i=0; argc == 2 && i<sizeof(grids)/sizeof(*grids); ++i)
        if (!strcmp(argv[1], grids[i].flag)) grid = &grids[i];
    bool extended = grid || sensors || holdout || validation || (argc == 2 && !strcmp(argv[1], "--long"));
    if (argc != 1 && !extended) return 2;
    printf("case,variant,mOhm,lag_s,t,cell_C,body_C,sensor_C,wall_C,engine_mA,target_mA,current_A,stop,conductance_W_K,load_W,net_W,equilibrium_A,ready%s\n",
           extended ? ",soc_end,acceptance_A,external_hint" : "");
    for (size_t i=0; i<sizeof(cases)/sizeof(*cases); ++i) {
        if (grid) {
            if (!strcmp(cases[i].name, "hot")) run_grid(cases[i], grid);
            continue;
        }
        if (validation) {
            /* Former RC.5 validation, now a regression suite. */
            const uint32_t seeds[] = {313, 4099, 65537};
            scenario_t check = cases[i];
            bool hot = !strcmp(check.name, "hot");
            if (!hot && strcmp(check.name, "game") && strcmp(check.name, "burst")) continue;
            for (int bias=hot ? 2 : 1; bias <= (hot ? 3 : 1); ++bias) {
                for (size_t j=0; j<sizeof(seeds)/sizeof(*seeds); ++j) {
                    char name[48];
                    snprintf(name, sizeof(name), "%s_low%d_test%u", cases[i].name, bias, seeds[j]);
                    check.name = name;
                    for (int r=20; r<=40; r+=10)
                        for (int lag=5; lag<=32; lag+=9)
                            for (int v=6; v<=CURRENT_VARIANT; ++v)
                                simulate(&check, v, r, lag, true, -bias, seeds[j]);
                }
            }
            continue;
        }
        if (sensors || holdout) {
            if (strcmp(cases[i].name, "hot")) continue;
            scenario_t hot = cases[i];
            if (holdout) {
                /* Former RC.4 validation cases, now a regression suite. */
                const uint32_t seeds[] = {521, 2027, 9953};
                for (int bias=1; bias<=2; ++bias) {
                    for (size_t j=0; j<sizeof(seeds)/sizeof(*seeds); ++j) {
                        char name[32];
                        snprintf(name, sizeof(name), "low%d_seed%u", bias, (unsigned)seeds[j]);
                        hot.name = name;
                        for (int r=20; r<=40; r+=10)
                            for (int lag=6; lag<=30; lag+=8)
                                for (int v=5; v<=CURRENT_VARIANT; ++v)
                                    simulate(&hot, v, r, lag, true, -bias, seeds[j]);
                    }
                }
                continue;
            }
            for (size_t j=0; j<sizeof(probes)/sizeof(*probes); ++j) {
                hot.name = probes[j].name;
                for (int r=20; r<=40; r+=10)
                    for (int lag=4; lag<=24; lag+=4)
                        for (int v=4; v<=CURRENT_VARIANT; ++v)
                            simulate(&hot, v, r, lag, true, probes[j].bias_deci, probes[j].seed);
            }
            continue;
        }
        if (!extended && cases[i].scene == SCREEN) continue;
        for (int r=20; r<=40; r+=10)
            for (int lag=4; lag<=12; lag+=4)
                for (int v=0; v<=(extended ? CURRENT_VARIANT : 2); ++v) simulate(&cases[i],v,r,lag,extended,0,0);
    }
}
