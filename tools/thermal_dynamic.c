/* Offline only. Physical time advances even when the daemon cannot observe it. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "thermal_reserve.h"
#include "thermal_budget.h"
#include <assert.h>
#include <string.h>

static const char *const variants[] = {"early_only", "wait", "heat", "combined", "floor", "hysteresis", "paced",
    "plateau", "faster", "balanced", "confidence", "forecast", "efficient", "recheck",
    "quiet", "equilibrium", "settled", "anchor_only", "full_cut", "brake", "refill",
    "pause_only", "rise_only", "filtered", "glide", "probe"};
_Static_assert(sizeof(variants)/sizeof(*variants) == MODE_COUNT, "missing inertia label");

enum { HZ = 10, END = 7200*HZ };
enum profile { STEADY, PULSE, RAMP, GAME, STRESS, TRAIN, IRREGULAR, HOLDOUT,
               Q_IDLE, Q_SCREEN, Q_GAME, Q_WL_IDLE, Q_WL_SCREEN, Q_WL_GAME };
enum clock_mode { REGULAR, JITTER, DRIFT, STALL, FAILURE, MIXED, BURST, LONG_FAIL, LONG_STALL,
                  SHIFT_FAIL, SHIFT_STALL, CHECK_MIXED, EDGE_FAIL, EDGE_STALL, LATE_FAIL, LATE_STALL,
                  RETURN_FAIL, RETURN_STALL, GLIDE_FAIL, GLIDE_STALL, Q_FAIL, Q_STALL };
static const char *const profiles[] = {"steady", "pulse", "ramp", "game", "stress", "train", "irregular", "holdout",
    "wired_idle", "wired_screen", "wired_game", "wireless_idle", "wireless_screen", "wireless_game"};
static const char *const clocks[] = {"regular", "jitter", "drift", "stall", "failure", "mixed",
    "burst", "long_fail", "long_stall", "shift_fail", "shift_stall", "check_mixed", "edge_fail", "edge_stall",
    "late_fail", "late_stall", "return_fail", "return_stall", "glide_fail", "glide_stall", "q_fail", "q_stall"};
static const char *const methods[] = {"engine", "fallback", "hold", "quick5", "quick10", "timeout35", "timeout10", "early_only", "adaptive"};
_Static_assert(sizeof(methods)/sizeof(*methods) == ADAPTIVE+1, "missing recovery label");
static const int outages[][2] = {{70,75}, {320,335}, {1840,1870}, {4050,4053}, {6200,6210}};

static double load_w(enum profile profile, int tick) {
    double phase = (tick % (1800*HZ))/(double)HZ;
    switch (profile) {
        case PULSE: return 0.9 + (phase >= 60 && phase < 150 ? 2.0 : 0.0);
        case RAMP: return 0.9 + 1.8*fmax(0, 1-fabs(phase-420)/180);
        case TRAIN: {
            double t = (tick % (900*HZ))/(double)HZ;
            return 0.9 + (t >= 120 && t < 210 ? 1.6 : 0.)
                       + (t >= 330 && t < 390 ? 1.2 : 0.);
        }
        case IRREGULAR: {
            int t = (tick/HZ)%2400;
            if (t >= 96 && t < 170) return 2.4;
            if (t >= 202 && t < 246) return 2.9;
            if (t >= 530 && t < 680) return 1.9;
            if (t >= 991 && t < 1086) return 2.6;
            if (t >= 1100 && t < 1140) return 2.1;
            if (t >= 1873 && t < 1991) return 2.3;
            return 0.9;
        }
        case HOLDOUT: {
            /* Six staggered cycles, independent of the poll clock and policy. */
            int t = tick/HZ % 1200, cycle = tick/HZ / 1200;
            double ramp = fmax(0, 1-fabs(t-310.-60*cycle)/105);
            return 0.9 + 1.6*ramp + (t >= 865 && t < 935+6*cycle ? 1.7 : 0.);
        }
        case Q_IDLE: case Q_WL_IDLE: return 0.8 + (phase >= 191 && phase < 331 ? 1.5 : 0.);
        case Q_SCREEN: case Q_WL_SCREEN: return 1.2 + 1.4*fmax(0, 1-fabs(phase-680)/210);
        case Q_GAME: case Q_WL_GAME: return phase >= 385 && phase < 731 ? 4.2 : 1.7;
        case GAME: return phase >= 300 && phase < 780 ? 5.0 : 2.0;
        case STRESS: return phase >= 300 && phase < 1500 ? 4.5 : 1.5;
        default: return 0.9;
    }
}

typedef enum { VALID, SKIPPED, FAILED } event_t;

static event_t event_at(enum clock_mode mode, int tick) {
    if (mode == REGULAR || mode == JITTER || mode == DRIFT) return VALID;
    int sec = tick/HZ;
    if (mode == Q_FAIL || mode == Q_STALL) {
        static const int windows[][2] = {{22,25}, {197,203}, {460,471}, {699,707}, {2753,2763}, {4811,4825}};
        for (size_t i=0; i<sizeof(windows)/sizeof(*windows); ++i)
            if (sec >= windows[i][0] && sec < windows[i][1]) return mode == Q_FAIL ? FAILED : SKIPPED;
        return VALID;
    }
    if (mode == GLIDE_FAIL || mode == GLIDE_STALL) {
        static const int windows[][2] = {{143,148}, {309,318}, {861,865}, {1834,1845},
                                         {2268,2275}, {3613,3623}, {4814,4820}, {5927,5939}};
        for (size_t i=0; i<sizeof(windows)/sizeof(*windows); ++i)
            if (sec >= windows[i][0] && sec < windows[i][1])
                return mode == GLIDE_FAIL ? FAILED : SKIPPED;
        return VALID;
    }
    if (mode == RETURN_FAIL || mode == RETURN_STALL) {
        static const int windows[][2] = {{131,135}, {264,270}, {719,728}, {1615,1625},
                                         {2565,2578}, {3494,3499}, {5568,5576}, {6501,6512}};
        for (size_t i=0; i<sizeof(windows)/sizeof(*windows); ++i)
            if (sec >= windows[i][0] && sec < windows[i][1])
                return mode == RETURN_FAIL ? FAILED : SKIPPED;
        return VALID;
    }
    if (mode == LATE_FAIL || mode == LATE_STALL) {
        static const int late[][2] = {{107,113}, {272,277}, {596,605}, {1410,1421},
                                      {2418,2422}, {3688,3695}, {5411,5421}};
        for (size_t i=0; i<sizeof(late)/sizeof(*late); ++i)
            if (sec >= late[i][0] && sec < late[i][1])
                return mode == LATE_FAIL ? FAILED : SKIPPED;
        return VALID;
    }
    if (mode == EDGE_FAIL || mode == EDGE_STALL) {
        static const int edges[][2] = {{119,123}, {181,189}, {381,386}, {987,996}, {2130,2136}, {3981,3991}};
        for (size_t i=0; i<sizeof(edges)/sizeof(*edges); ++i)
            if (sec >= edges[i][0] && sec < edges[i][1])
                return mode == EDGE_FAIL ? FAILED : SKIPPED;
        return VALID;
    }
    if (mode == BURST)
        return (sec >= 70 && sec < 75) || (sec >= 83 && sec < 86) ||
               (sec >= 101 && sec < 109) || (sec >= 148 && sec < 150) ? FAILED : VALID;
    if (mode == LONG_FAIL || mode == LONG_STALL) {
        if ((sec >= 70 && sec < 130) || (sec >= 320 && sec < 440))
            return mode == LONG_FAIL ? FAILED : SKIPPED;
        return VALID;
    }
    if (mode == SHIFT_FAIL || mode == SHIFT_STALL) {
        static const int shifted[][2] = {{52,56}, {166,173}, {402,414}, {950,968},
                                         {2320,2345}, {3790,3835}, {5830,5920}};
        for (size_t i=0; i<sizeof(shifted)/sizeof(*shifted); ++i)
            if (sec >= shifted[i][0] && sec < shifted[i][1])
                return mode == SHIFT_FAIL ? FAILED : SKIPPED;
        return VALID;
    }
    if (mode == CHECK_MIXED) {
        static const int check[][2] = {{93,99}, {277,286}, {305,312}, {470,481},
                                       {1542,1558}, {3670,3692}, {5400,5465}};
        for (size_t i=0; i<sizeof(check)/sizeof(*check); ++i)
            if (sec >= check[i][0] && sec < check[i][1])
                return i%2 ? SKIPPED : FAILED;
        return VALID;
    }
    for (size_t i=0; i<sizeof(outages)/sizeof(*outages); ++i) {
        if (tick >= outages[i][0]*HZ && tick < outages[i][1]*HZ)
            return mode == FAILURE || (mode == MIXED && i%2) ? FAILED : SKIPPED;
    }
    return VALID;
}

typedef struct {
    double cell, body, sensor, amps, soc;
} plant_t;

/* Fixed 100 ms integration, not a variable-sized step per sensor reading.
 * Match the old current response (2/3 of the error left after one second). */
static double advance(plant_t *p, int target, double load, int capacity, int resistance,
                      int lag, double ambient, double conductance) {
    const double alpha = 1-pow(2./3, 1./HZ);
    double acceptance = fmin(12, 0.3+11.7*(100-p->soc)/25);
    p->amps = target ? p->amps + alpha*(target/1000.-p->amps) : 0;
    p->amps = fmin(p->amps, fmin(acceptance, (100-p->soc)*216*HZ));
    p->soc = fmin(100, p->soc+p->amps/(216*HZ));
    double transfer = 0.8*(p->cell-p->body), cooling = conductance*(p->body-ambient);
    double heat = p->amps*p->amps*resistance/1000.;
    p->cell += (heat-transfer)/(capacity*HZ);
    p->body += (load+0.16*p->amps+transfer-cooling)/(90*HZ);
    p->sensor += (p->cell-p->sensor)/(lag*HZ);
    assert(isfinite(p->cell) && isfinite(p->body) && isfinite(p->sensor));
    assert(p->amps >= 0 && p->amps <= acceptance && p->soc >= 15 && p->soc <= 100);
    return heat/HZ;
}

enum experiment { INERTIA_GRID, STEPS_GRID, BALANCE_GRID, MARGIN_GRID, SETTLE_GRID, RETURN_GRID, GLIDE_GRID, QUALIFY_GRID, RESERVE_GRID };

enum output_mode { TRACE, RECOVERY, COMPARISON, INERTIA, INERTIA_TRACE, BALANCE, BALANCE_TRACE, MARGIN_TRACE, GLIDE_TRACE };

enum sensor_mode { NORMAL, CLEAN, LOW, HIGH, NOISE, LOW_NOISE, HIGH_NOISE, WANDER, WANDER_NOISE, WANDER_FRESH, Q_NOISE };
static const char *const sensors[] = {"normal", "clean", "low", "high", "noise", "low_noise", "high_noise",
    "wander", "wander_noise", "wander_fresh", "q_noise"};

static bool solo;
static int requested, matched;
static char **cases;

/* Filter whole groups, never individual methods. Preserve matrix order. */
static bool selected(enum profile profile, int c, int r, int lag, enum clock_mode clock, int sensor) {
    if (!requested) return true;
    char key[96];
    snprintf(key, sizeof(key), "%s,%d,%d,%d,%s%s%s", profiles[profile], c, r, lag, clocks[clock],
             sensor < 0 ? "" : ",", sensor < 0 ? "" : sensors[sensor]);
    for (int i=0; i<requested; ++i) {
        if (!strcmp(key, cases[i])) {
            ++matched;
            return true;
        }
    }
    return false;
}

/* Noise is keyed to plant time, not the number of successful polls. All
 * controllers get the same disturbance, even after a run of failed reads. */
static int sensor_offset(enum sensor_mode sensor, int tick) {
    int bias = sensor == LOW || sensor == LOW_NOISE ? -3 : sensor == HIGH || sensor == HIGH_NOISE ? 3 : 0;
    if (sensor < NOISE) return bias;
    /* A triangular under-read, rounded to whole sensor counts, over 40 min. */
    if (sensor == WANDER || sensor == WANDER_NOISE || sensor == WANDER_FRESH || sensor == Q_NOISE) {
        int phase = tick % (2400*HZ);
        bias = -(1200*HZ-abs(phase-1200*HZ)+150*HZ)/(300*HZ);
        if (sensor == WANDER) return bias;
    }
    uint32_t x = (uint32_t)tick + (sensor == Q_NOISE ? 81971u : sensor == WANDER_FRESH ? 47351u : sensor == WANDER_NOISE ? 16231u : 7319u);
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    return bias + (int)(x%3)-1;
}

/* Policies sharing an identical prefix of applied targets see the same plant
 * and engine. The sampler, gap timers and vetoes always remain independent. */
typedef struct {
    plant_t plant;
    cp_engine_t engine;
    engine_decision_t decision;
    double peak;
    int target, edits, over, stopped, floor_ticks;
} path_t;

typedef struct {
    enum recovery_mode method;
    enum inertia_mode variant;
    cp_shadow_t tide;
    recovery_t recovery;
    inertia_t heat;
    tide_guard_t guard;
    reserve_state_t reserve;
    enum { HISTORICAL, ORIGINAL, ADVISORY, REFERENCE, TREND, CONSERVATIVE, RESERVE } trial;
    int path, ups, cuts, resumes, guarded, early, normal, late, forced, vetoes, relaxations;
} policy_t;

static int policy_step(policy_t *p, const engine_input_t *in, const engine_decision_t *d,
                       int floor, int previous, event_t event, bool gap, enum output_mode output) {
    bool guarded = p->trial == RESERVE;
    cp_shadow_t *s = guarded ? &p->reserve.sampler : &p->tide;
    recovery_t *r = guarded ? &p->reserve.recovery : &p->recovery;
    if (p->trial == ORIGINAL || p->trial == ADVISORY || p->trial == TREND || p->trial == CONSERVATIVE) {
        int engine = d->want_charge_stop ? 0 : d->target_ma;
        int result = event == VALID ? engine : previous;
        if (p->trial >= TREND && previous > 0 && engine && event != SKIPPED) {
            /* Simulated successful readback only; no access to a real HAL. */
            tide_channel_t c = {.enabled=true, .verified=true, .owned=true, .source=in->src,
                .generation=1, .confirmed_ma=previous, .floor_ma=floor,
                .max_ma=in->src == CHG_SRC_WIRED ? in->hal_wired_max_ma : in->hal_wireless_max_ma};
            tide_result_t offer = event == FAILED ? tide_missing(&p->guard, &c, in->now_s) :
                tide_propose(&p->guard, &c, in, d, p->trial == CONSERVATIVE);
            if (offer.cap_ma) {
                assert(offer.cap_ma >= floor && offer.cap_ma <= result);
                result = offer.cap_ma;
            }
            if (event == VALID && gap) assert(result <= previous);
        } else if (p->trial == ADVISORY && event != SKIPPED) {
            char row[112];
            shadow_sample(s, event == VALID, in, d, floor, true, row);
            if (s->observer.ready && s->cap < result) result = s->cap;
        } else if (!engine || !previous) tide_reset(&p->guard);
        if (event == VALID) {
            p->relaxations += previous > 0 && result > previous;
            if (gap) {
                ++p->resumes;
                p->ups += previous > 0 && result > previous;
            }
        }
        assert(result >= 0 && result <= d->target_ma && (!d->want_charge_stop || !result));
        return result;
    }
    int target = previous;
    bool was_stale = r->stale;
    if (output == COMPARISON && !gap && event != VALID && r->floor) {
        int timeout = recovery_timeout(r, p->method);
        p->early += timeout == 5;
        p->normal += timeout == 10;
        p->late += timeout == 20;
    }
    if (event == FAILED) {
        if (guarded) target = reserve_missing(&p->reserve, in->now_s, previous);
        else {
            recovery_gap(r, p->method, in->now_s);
            if (r->stale || r->stepped) target = r->cap;
            *s = (cp_shadow_t){0};
        }
    } else if (event == VALID) {
        bool cut, protected = r->cap && (gap || r->recovering);
        if (guarded) {
            reserve_step_t step = reserve_sample(&p->reserve, in, d, floor, gap);
            target = step.target;
            cut = step.cut;
            p->vetoes += step.held;
            assert(target <= step.proposed && target <= d->thermal_ceiling_ma);
            if (step.held) assert(target <= previous && previous < step.proposed);
            if (gap && previous > 0) assert(target <= previous);
        } else {
            prior_step_t before = prior_step(s);
            target = recovery_sample(r, p->method, s, in, d, floor, 1, &cut);
            if (output >= INERTIA) {
                int proposed = target;
                bool held = inertia_sample(&p->heat, p->variant, before, s, r, in, &target);
                p->vetoes += held;
                assert(target <= proposed && (!held || (target == previous && proposed > target)));
            }
        }
        if (output >= INERTIA) p->relaxations += previous > 0 && target > previous;
        if (protected && r->cap) assert(target <= previous);
        p->cuts += cut;
        if (gap) {
            ++p->resumes;
            p->ups += previous > 0 && target > previous;
            p->guarded += r->stale;
        }
        if (s->observer.ready) assert(s->cap >= floor && s->cap <= d->target_ma && !d->want_charge_stop);
    }
    if (!was_stale && r->stale && previous > floor && d->target_ma > floor) {
        assert(target == floor);
        ++p->forced;
    }
    if (event != VALID)
        assert(target == previous || (event == FAILED && (r->stale || r->stepped) && target < previous));
    assert(target <= d->target_ma && (d->want_charge_stop ? !target : target >= floor));
    return target;
}

static void trace_point(enum output_mode output, enum profile profile, int capacity, int resistance, int lag,
                        enum clock_mode mode, int t, int dt, event_t event, const engine_input_t *in,
                        const policy_t *p, const path_t *path, double cell, double amps, double peak, int over,
                        double joules, enum sensor_mode sensor) {
    const engine_decision_t *d = &path->decision;
    const cp_shadow_t *s = &p->tide;
    char reading[16] = "", advice[16] = "";
    if (event == VALID && output != INERTIA_TRACE)
        snprintf(reading, sizeof(reading), "%.1f", in->temp_deci_c/10.);
    if (output == MARGIN_TRACE || output == GLIDE_TRACE) {
        printf("%s,%s,%s,%d,%.5f,%s,%d,%.5f,%d,%d", profiles[profile], clocks[mode], variants[p->variant],
               t/HZ, cell, reading, path->target, peak, over*100, p->recovery.timeout_s);
        if (output == GLIDE_TRACE)
            printf(",%.8f,%.7f,%d,%d,%d,%s", joules, path->plant.soc, capacity, resistance, lag, sensors[sensor]);
        putchar('\n');
    }
    if (output == BALANCE_TRACE)
        printf("%s,%d,%d,%.5f,%s,%d,%.5f,%d\n", variants[p->variant], t*100, dt*100,
               cell, reading, path->target, peak, over*100);
    if (output == INERTIA_TRACE)
        printf("%s,%s,%d,%.5f,%d,%.5f,%d\n", profiles[profile], variants[p->variant],
               t/HZ, cell, path->target, peak, over*100);
    if (output == TRACE) {
        const char *state = event == SKIPPED ? "skipped" : event == FAILED ? "failed" :
                            s->observer.ready ? "ready" : s->tick ? "warming" : "paused";
        if (event == VALID && s->observer.ready) snprintf(advice, sizeof(advice), "%d", s->cap);
        printf("%s,%d,%d,%d,%s,%s,%d,%d,%.3f,%.5f,%.5f,%s,%d,%d,%d,%.5f,%.7f,%s,%s,%d,%d\n",
               profiles[profile], capacity, resistance, lag, clocks[mode], p->method == ENGINE_ONLY ? "engine" : "tide",
               t*100, dt*100, load_w(profile, t), cell, peak, reading, d->active_wall_deci_c/10,
               d->target_ma, path->target, amps, path->plant.soc, state, advice, over*100, d->want_charge_stop);
    }
}

static void simulate_group(enum profile profile, int capacity, int resistance, int lag, enum clock_mode mode,
                           enum output_mode output, enum sensor_mode sensor, policy_t *policies, int count) {
    bool wireless = profile >= Q_WL_IDLE;
    bool game = profile == GAME || profile == STRESS || profile == Q_GAME || profile == Q_WL_GAME;
    bool screen = game || profile == Q_SCREEN || profile == Q_WL_SCREEN;
    bool trace = output == TRACE || output == INERTIA_TRACE || output == BALANCE_TRACE ||
                 output == MARGIN_TRACE || output == GLIDE_TRACE;
    double ambient = profile == GAME ? 28 : 35, initial = profile == GAME ? 38 : 39;
    double conductance = profile == GAME ? 0.24 : game ? 0.20 : 0.18;
    if (profile >= Q_IDLE) {
        ambient = screen ? 29 : 34;
        conductance = wireless ? 0.19 : 0.22;
    }
    cp_config_t cfg;
    config_init_defaults(&cfg);
    strcpy(cfg.games[0], "com.test.game");
    cfg.games_count = 1;
    cfg.game_policy = GAME_POLICY_CURRENT;
    cfg.bypass_temp_enable = 0;
    engine_input_t in = {.src=CHG_SRC_WIRED, .hal_wired_max_ma=12000,
        .hal_caps=HAL_CAP_WIRED_CURR|HAL_CAP_CHARGE_DISABLE,
        .screen=screen ? SCREEN_INTERACTIVE : SCREEN_IDLE,
        .app_is_game=game, .fg_pkg=game ? cfg.games[0] : ""};
    if (wireless) {
        in.src = CHG_SRC_WIRELESS;
        in.hal_caps = HAL_CAP_WIRELESS_CURR | HAL_CAP_CHARGE_DISABLE;
        in.hal_wireless_max_ma = 5000;
        in.hal_wired_max_ma = 0;
        cfg.min_safe_ma = 800;
    }
    enum { MAX_PATHS = MODE_COUNT };
    assert(count > 0 && count <= MAX_PATHS && (!trace || count == 1));
    path_t paths[MAX_PATHS];
    paths[0] = (path_t){.plant={.cell=initial, .sensor=initial, .body=initial-1, .soc=15}};
    engine_init(&paths[0].engine);
    int path_count = 1;
    bool gap = false;
    uint32_t clock_seed = mode == CHECK_MIXED ? 7319 : 20261221;
    for (int t=0, poll=0; t<END; ++poll) {
        if (!(poll % 256)) sim_yield();
        event_t event = event_at(mode, t);
        in.now_s = 1000+t/(double)HZ;
        int dt = HZ;
        if (mode == JITTER || mode == DRIFT || mode == MIXED || mode == CHECK_MIXED) {
            clock_seed = 1664525u*clock_seed + 1013904223u;
            /* Jitter varies the phase, not the number of polls per hour. */
            if (mode == JITTER) dt = HZ + (int)(clock_seed >> 31) - t%HZ;
            else dt = 9 + (int)(clock_seed >> 30);
        }
        if (dt > END-t) dt = END-t;
        double load[HZ+2];
        assert(dt <= HZ+2);
        for (int i=0; i<dt; ++i) load[i] = load_w(profile, t+i) + (wireless ? 0.45 : 0);
        int targets[MAX_PATHS];
        int prior_count = path_count;
        for (int j=0; j<prior_count; ++j) {
            path_t *path = &paths[j];
            engine_decision_t *d = &path->decision;
            if (event == FAILED) {
                /* A failed read resets the predictor. A stall runs no handler. */
                path->engine.game_grace = (game_grace_t){0};
                predictor_reset(&path->engine.predictor);
            } else if (event == VALID) {
                in.temp_deci_c = (int)lround(path->plant.sensor*10) + sensor_offset(sensor, t);
                in.soc = (int)path->plant.soc;
                in.current_ma = (int)lround(path->plant.amps*1000);
                *d = engine_step(&path->engine, &cfg, &in);
                assert(!d->want_bypass && d->target_ma >= cfg.min_safe_ma);
                assert(d->target_ma <= (wireless ? in.hal_wireless_max_ma : game ? cfg.game_max_ma : in.hal_wired_max_ma));
                assert(in.temp_deci_c < cfg.hard_cutoff_deci || d->want_charge_stop);
            }
            assert(d->active_wall_deci_c == (screen ? 400 : 430));
            /* Split before integration, only among siblings. Equal targets
             * after a divergence do not imply equal heat or engine history. */
            int first_child = path_count;
            targets[j] = -1;
            for (int k=0; k<count; ++k) {
                policy_t *p = &policies[k];
                if (p->path != j) continue;
                int target = policy_step(p, &in, d, cfg.min_safe_ma, path->target, event, gap, output);
                if (targets[j] < 0) targets[j] = target;
                if (targets[j] == target) continue;
                int child = first_child;
                while (child < path_count && targets[child] != target) ++child;
                if (child == path_count) {
                    assert(path_count < count);
                    paths[child] = *path;
                    targets[child] = target;
                    ++path_count;
                }
                p->path = child;
            }
        }
        for (int j=0; j<path_count; ++j) {
            path_t *path = &paths[j];
            plant_t *p = &path->plant;
            int target = targets[j];
            assert(target >= 0);
            double cell = p->cell, peak = cell, amps = p->amps, joules = 0;
            int over = 0;
            for (int i=0; i<dt; ++i) {
                over += p->cell > path->decision.active_wall_deci_c/10.;
                double heat = advance(p, target, load[i], capacity, resistance, lag, ambient, conductance);
                if (output == GLIDE_TRACE) joules += heat;
                peak = fmax(peak, p->cell);
                assert(!path->decision.want_charge_stop || p->amps == 0);
            }
            path->edits += t && path->target != target;
            path->target = target;
            path->over += over;
            path->stopped += path->decision.want_charge_stop * dt;
            if (target == cfg.min_safe_ma) path->floor_ticks += dt;
            path->peak = fmax(path->peak, peak);
            if (trace) trace_point(output, profile, capacity, resistance, lag, mode, t, dt, event,
                                   &in, policies, path, cell, amps, peak, over, joules, sensor);
        }
        gap = event != VALID;
        t += dt;
    }
    if (trace) return;
    static const char *const trials[] = {NULL, "engine", "rc9", "brake", "trend", "conservative", "reserve"};
    for (int i=0; i<count; ++i) {
        const policy_t *p = &policies[i];
        const path_t *path = &paths[p->path];
        printf("%s,%d,%d,%d,%s,%s,%.5f,%.1f,%.7f,%.1f,%d,%d,%d,%d,%d",
               profiles[profile], capacity, resistance, lag, clocks[mode],
               p->trial ? trials[p->trial] : output >= INERTIA ? variants[p->variant] : methods[p->method], path->peak,
               path->over/(double)HZ, path->plant.soc, path->stopped/(double)HZ,
               path->edits, p->resumes, p->ups, p->cuts, p->guarded);
        if (output >= INERTIA) printf(",%d,%d", p->vetoes, p->relaxations);
        if (output == BALANCE) printf(",%s", sensors[sensor]);
        if (output == COMPARISON)
            printf(",%d,%d,%d,%d,%.1f", p->early, p->normal, p->late, p->forced, path->floor_ticks/(double)HZ);
        putchar('\n');
    }
}

static void simulate(enum profile profile, int capacity, int resistance, int lag,
                     enum clock_mode mode, enum recovery_mode method, enum output_mode output,
                     enum inertia_mode variant, enum sensor_mode sensor) {
    policy_t policy = {.method=method, .variant=variant};
    simulate_group(profile, capacity, resistance, lag, mode, output, sensor, &policy, 1);
}

static void run(enum profile profile, int capacity, int resistance, int lag,
                enum clock_mode mode, enum recovery_mode method, enum output_mode output, enum inertia_mode variant) {
    simulate(profile, capacity, resistance, lag, mode, method, output, variant, NORMAL);
}

static void compare_group(enum profile scene, int c, int r, int lag, enum clock_mode clock,
                          enum output_mode output, enum sensor_mode sensor, policy_t *policies, int count) {
    if (solo) {
        for (int i=0; i<count; ++i)
            simulate(scene, c, r, lag, clock, policies[i].method, output, policies[i].variant, sensor);
    } else {
        simulate_group(scene, c, r, lag, clock, output, sensor, policies, count);
    }
}

static void sensor_group(enum profile scene, int c, int r, int lag, enum clock_mode clock,
                         enum sensor_mode sensor, enum experiment grid) {
    if (!selected(scene, c, r, lag, clock, grid >= BALANCE_GRID ? (int)sensor : -1)) return;
    if (grid == QUALIFY_GRID || grid == RESERVE_GRID) {
        static const int reserve_trials[] = {ORIGINAL, REFERENCE, RESERVE};
        int count = grid == RESERVE_GRID ? 3 : CONSERVATIVE;
        policy_t group[CONSERVATIVE] = {0};
        for (int i=0; i<count; ++i) {
            int trial = grid == RESERVE_GRID ? reserve_trials[i] : i+1;
            group[i] = (policy_t){.method=EARLY_ONLY, .variant=BRAKE, .trial=trial};
            if (solo) simulate_group(scene, c, r, lag, clock, BALANCE, sensor, &group[i], 1);
        }
        if (!solo) simulate_group(scene, c, r, lag, clock, BALANCE, sensor, group, count);
        return;
    }
    static const int modes[][MODE_COUNT+1] = {
        [INERTIA_GRID] = {BASELINE, WAIT_ONLY, HEAT_ONLY, COMBINED, -1},
        [STEPS_GRID] = {BASELINE, COMBINED, FLOOR_ONLY, HYSTERESIS, PACED, -1},
        [BALANCE_GRID] = {COMBINED, PACED, PLATEAU, FASTER, BALANCED, -1},
        [MARGIN_GRID] = {COMBINED, PLATEAU, BALANCED, CONFIDENCE, FORECAST, EFFICIENT, RECHECK, -1},
        [SETTLE_GRID] = {COMBINED, RECHECK, QUIET, EQUILIBRIUM, SETTLED, -1},
        [RETURN_GRID] = {COMBINED, RECHECK, SETTLED, ANCHOR_ONLY, FULL_CUT, BRAKE, REFILL, -1},
        [GLIDE_GRID] = {COMBINED, FULL_CUT, PAUSE_ONLY, RISE_ONLY, BRAKE, FILTERED, GLIDE, PROBE, -1},
    };
    policy_t policies[MODE_COUNT] = {0};
    int count = 0;
    while (modes[grid][count] >= 0) {
        policies[count].method = EARLY_ONLY;
        policies[count].variant = modes[grid][count];
        ++count;
    }
    compare_group(scene, c, r, lag, clock, grid >= BALANCE_GRID ? BALANCE : INERTIA,
                  sensor, policies, count);
}

static void inertia_group(enum profile scene, int c, int r, int lag, enum clock_mode clock, enum experiment grid) {
    sensor_group(scene, c, r, lag, clock, NORMAL, grid);
}

static void recovery_group(enum profile scene, int c, int r, int lag, enum clock_mode clock, bool adaptive) {
    if (!selected(scene, c, r, lag, clock, -1)) return;
    int first = adaptive ? TIMEOUT10 : FALLBACK, last = adaptive ? ADAPTIVE : TIMEOUT10;
    policy_t policies[ADAPTIVE+1] = {0};
    for (int i=first; i<=last; ++i) policies[i-first].method = i;
    compare_group(scene, c, r, lag, clock, adaptive ? COMPARISON : RECOVERY,
                  NORMAL, policies, last-first+1);
}

static void run_inertia(enum experiment grid) {
    printf("profile,cell_J_K,mOhm,lag_s,clock,method,peak_C,over_s,end_pct,stop_s,"
         "edits,resumes,up_on_resume,cuts,guarded_resumes,vetoes,relaxations%s\n", grid >= BALANCE_GRID ? ",sensor" : "");
    const int capacities[] = {85,110,140};
    for (int scene=STEADY; scene<=TRAIN; ++scene)
        for (int c=0; c<3; ++c)
            for (int r=24; r<=42; r+=18)
                for (int lag=12; lag<=48; lag+=36)
                    for (int clock=REGULAR; clock<=LONG_STALL; ++clock)
                        inertia_group(scene, capacities[c], r, lag, clock, grid);
    const enum clock_mode checks[] = {REGULAR, BURST, SHIFT_FAIL, SHIFT_STALL, CHECK_MIXED};
    for (int c=95; c<=125; c+=30)
        for (int r=28; r<=38; r+=10)
            for (int lag=18; lag<=54; lag+=18)
                for (size_t i=0; i<sizeof(checks)/sizeof(*checks); ++i)
                    inertia_group(IRREGULAR, c, r, lag, checks[i], grid);
    if (grid == INERTIA_GRID) return;
    const enum clock_mode extra[] = {REGULAR, DRIFT, LONG_FAIL, LONG_STALL, SHIFT_FAIL, CHECK_MIXED};
    for (int c=90; c<=150; c+=30)
        for (int r=26; r<=46; r+=10)
            for (int lag=16; lag<=52; lag+=36)
                for (size_t i=0; i<sizeof(extra)/sizeof(*extra); ++i)
                    inertia_group(HOLDOUT, c, r, lag, extra[i], grid);
    if (grid < BALANCE_GRID) return;
    const enum profile loads[] = {STEADY, PULSE, RAMP, IRREGULAR};
    const enum clock_mode gaps[] = {REGULAR, BURST, LONG_FAIL, CHECK_MIXED};
    for (size_t j=0; j<sizeof(loads)/sizeof(*loads); ++j)
        for (int c=100; c<=130; c+=30)
            for (int r=27; r<=39; r+=12)
                for (int lag=24; lag<=72; lag+=48)
                    for (size_t i=0; i<sizeof(gaps)/sizeof(*gaps); ++i)
                        for (int sensor=CLEAN; sensor<=HIGH_NOISE; ++sensor)
                            sensor_group(loads[j], c, r, lag, gaps[i], sensor, grid);
    if (grid < MARGIN_GRID) return;
    const enum profile fresh[] = {STEADY, PULSE, RAMP, HOLDOUT};
    const enum clock_mode timing[] = {REGULAR, BURST, LONG_FAIL, SHIFT_STALL};
    const enum sensor_mode errors[] = {CLEAN, LOW, WANDER, WANDER_NOISE};
    for (size_t j=0; j<sizeof(fresh)/sizeof(*fresh); ++j)
        for (int c=105; c<=135; c+=30)
            for (int r=30; r<=44; r+=14)
                for (int lag=33; lag<=85; lag+=52)
                    for (size_t i=0; i<sizeof(timing)/sizeof(*timing); ++i)
                        for (size_t k=0; k<sizeof(errors)/sizeof(*errors); ++k)
                            sensor_group(fresh[j], c, r, lag, timing[i], errors[k], grid);
    /* Separate, post-fix cross-check with matched failures and stalls. */
    const enum profile edge_loads[] = {PULSE, RAMP, TRAIN, IRREGULAR};
    for (size_t j=0; j<sizeof(edge_loads)/sizeof(*edge_loads); ++j)
        for (int c=98; c<=138; c+=40)
            for (int r=29; r<=41; r+=12)
                for (int lag=45; lag<=90; lag+=45)
                    for (int clock=EDGE_FAIL; clock<=EDGE_STALL; ++clock)
                        for (size_t k=0; k<sizeof(errors)/sizeof(*errors); ++k)
                            sensor_group(edge_loads[j], c, r, lag, clock, errors[k], grid);
    if (grid < SETTLE_GRID) return;
    for (size_t j=0; j<sizeof(loads)/sizeof(*loads); ++j)
        for (int c=102; c<=132; c+=30)
            for (int r=31; r<=43; r+=12)
                for (int lag=37; lag<=81; lag+=44)
                    for (int clock=LATE_FAIL; clock<=LATE_STALL; ++clock)
                        for (size_t k=0; k<sizeof(errors)/sizeof(*errors); ++k)
                            sensor_group(loads[j], c, r, lag, clock, errors[k], grid);
    if (grid < RETURN_GRID) return;
    const enum profile returns[] = {STEADY, PULSE, RAMP, HOLDOUT};
    for (size_t j=0; j<sizeof(returns)/sizeof(*returns); ++j)
        for (int c=97; c<=128; c+=31)
            for (int r=32; r<=45; r+=13)
                for (int lag=41; lag<=77; lag+=36)
                    for (int clock=RETURN_FAIL; clock<=RETURN_STALL; ++clock)
                        for (size_t k=0; k<sizeof(errors)/sizeof(*errors); ++k)
                            sensor_group(returns[j], c, r, lag, clock, errors[k], grid);
    if (grid < GLIDE_GRID) return;
    const enum sensor_mode trials[] = {CLEAN, LOW, WANDER, WANDER_FRESH};
    for (size_t j=0; j<sizeof(returns)/sizeof(*returns); ++j)
        for (int c=93; c<=133; c+=40)
            for (int r=33; r<=47; r+=14)
                for (int lag=39; lag<=79; lag+=40)
                    for (int clock=GLIDE_FAIL; clock<=GLIDE_STALL; ++clock)
                        for (size_t k=0; k<sizeof(trials)/sizeof(*trials); ++k)
                            sensor_group(returns[j], c, r, lag, clock, trials[k], grid);
    if (grid < QUALIFY_GRID) return;
    for (int scene=Q_IDLE; scene<=Q_WL_GAME; ++scene)
        for (int c=96; c<=126; c+=30)
            for (int r=34; r<=48; r+=14)
                for (int lag=35; lag<=75; lag+=40)
                    for (int clock=Q_FAIL; clock<=Q_STALL; ++clock) {
                        sensor_group(scene, c, r, lag, clock, CLEAN, grid);
                        sensor_group(scene, c, r, lag, clock, Q_NOISE, grid);
                    }
}

static int run_mode(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--glide-trace")) {
        puts("profile,clock,method,t_s,cell_C,sensor_C,target_mA,peak_C,over_ms,timeout_s,"
             "joule_J,end_pct,cell_J_K,mOhm,lag_s,sensor");
        const enum inertia_mode modes[] = {FULL_CUT, PAUSE_ONLY, RISE_ONLY, BRAKE, FILTERED, GLIDE, PROBE};
        for (size_t i=0; i<sizeof(modes)/sizeof(*modes); ++i) {
            simulate(STEADY, 110, 42, 12, REGULAR, EARLY_ONLY, GLIDE_TRACE, modes[i], NORMAL);
            simulate(PULSE, 135, 30, 85, SHIFT_STALL, EARLY_ONLY, GLIDE_TRACE, modes[i], CLEAN);
            simulate(PULSE, 98, 29, 45, EDGE_FAIL, EARLY_ONLY, GLIDE_TRACE, modes[i], WANDER);
            simulate(RAMP, 102, 43, 37, LATE_STALL, EARLY_ONLY, GLIDE_TRACE, modes[i], WANDER);
            simulate(RAMP, 110, 42, 12, LONG_STALL, EARLY_ONLY, GLIDE_TRACE, modes[i], NORMAL);
            simulate(RAMP, 135, 30, 33, LONG_FAIL, EARLY_ONLY, GLIDE_TRACE, modes[i], WANDER_NOISE);
            simulate(PULSE, 102, 43, 37, LATE_FAIL, EARLY_ONLY, GLIDE_TRACE, modes[i], WANDER);
            simulate(PULSE, 97, 32, 41, RETURN_FAIL, EARLY_ONLY, GLIDE_TRACE, modes[i], WANDER_NOISE);
            simulate(PULSE, 133, 33, 39, GLIDE_FAIL, EARLY_ONLY, GLIDE_TRACE, modes[i], WANDER_FRESH);
            simulate(PULSE, 133, 33, 39, GLIDE_STALL, EARLY_ONLY, GLIDE_TRACE, modes[i], WANDER_FRESH);
            /* Retrospective diagnostics, not additional validation cases. */
            simulate(PULSE, 100, 27, 72, BURST, EARLY_ONLY, GLIDE_TRACE, modes[i], LOW_NOISE);
            simulate(PULSE, 105, 44, 33, SHIFT_STALL, EARLY_ONLY, GLIDE_TRACE, modes[i], WANDER_NOISE);
        }
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--return-trace")) {
        puts("profile,clock,method,t_s,cell_C,sensor_C,target_mA,peak_C,over_ms,timeout_s");
        const enum inertia_mode modes[] = {RECHECK, SETTLED, ANCHOR_ONLY, FULL_CUT, BRAKE, REFILL};
        for (size_t i=0; i<sizeof(modes)/sizeof(*modes); ++i) {
            simulate(STEADY, 110, 42, 12, REGULAR, EARLY_ONLY, MARGIN_TRACE, modes[i], NORMAL);
            simulate(PULSE, 135, 30, 85, SHIFT_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], CLEAN);
            simulate(PULSE, 98, 29, 45, EDGE_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            simulate(PULSE, 105, 30, 33, REGULAR, EARLY_ONLY, MARGIN_TRACE, modes[i], LOW);
            simulate(HOLDOUT, 135, 30, 33, SHIFT_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            simulate(RAMP, 102, 43, 37, LATE_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            simulate(RAMP, 102, 43, 37, LATE_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            simulate(PULSE, 98, 29, 45, EDGE_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], LOW);
            simulate(PULSE, 135, 44, 85, LONG_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            simulate(RAMP, 97, 45, 41, RETURN_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            simulate(RAMP, 97, 45, 41, RETURN_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            /* Post-run diagnostics only: regressions and two new crossings. */
            simulate(RAMP, 110, 42, 12, LONG_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], NORMAL);
            simulate(RAMP, 135, 30, 33, LONG_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER_NOISE);
            simulate(PULSE, 102, 43, 37, LATE_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            simulate(PULSE, 97, 32, 41, RETURN_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER_NOISE);
        }
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--settle-trace")) {
        puts("profile,clock,method,t_s,cell_C,sensor_C,target_mA,peak_C,over_ms,timeout_s");
        const enum inertia_mode modes[] = {RECHECK, QUIET, EQUILIBRIUM, SETTLED};
        for (size_t i=0; i<sizeof(modes)/sizeof(*modes); ++i) {
            simulate(STEADY, 110, 42, 12, REGULAR, EARLY_ONLY, MARGIN_TRACE, modes[i], NORMAL);
            simulate(PULSE, 135, 30, 85, SHIFT_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], CLEAN);
            simulate(PULSE, 98, 29, 45, EDGE_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            simulate(PULSE, 98, 29, 45, EDGE_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], LOW);
            simulate(RAMP, 98, 29, 45, EDGE_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], CLEAN);
            simulate(PULSE, 102, 31, 81, LATE_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            /* Post-run diagnostics: two new crossings and the largest validation regression. */
            simulate(PULSE, 105, 30, 33, REGULAR, EARLY_ONLY, MARGIN_TRACE, modes[i], LOW);
            simulate(HOLDOUT, 135, 30, 33, SHIFT_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
            simulate(RAMP, 102, 43, 37, LATE_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
        }
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--margin-trace")) {
        puts("profile,clock,method,t_s,cell_C,sensor_C,target_mA,peak_C,over_ms,timeout_s");
        const enum inertia_mode modes[] = {PLATEAU, BALANCED, EFFICIENT, RECHECK};
        for (size_t i=0; i<sizeof(modes)/sizeof(*modes); ++i) {
            simulate(PULSE, 100, 27, 24, REGULAR, EARLY_ONLY, MARGIN_TRACE, modes[i], NOISE);
            simulate(RAMP, 130, 39, 72, REGULAR, EARLY_ONLY, MARGIN_TRACE, modes[i], LOW);
            simulate(PULSE, 135, 30, 85, SHIFT_STALL, EARLY_ONLY, MARGIN_TRACE, modes[i], CLEAN);
            simulate(PULSE, 98, 29, 45, EDGE_FAIL, EARLY_ONLY, MARGIN_TRACE, modes[i], WANDER);
        }
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--balance-trace")) {
        puts("method,t_ms,dt_ms,cell_C,sensor_C,target_mA,peak_C,over_ms");
        const enum inertia_mode modes[] = {PACED, PLATEAU, BALANCED};
        for (size_t i=0; i<sizeof(modes)/sizeof(*modes); ++i)
            run(PULSE, 140, 24, 12, DRIFT, EARLY_ONLY, BALANCE_TRACE, modes[i]);
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    if (argc == 2 && (!strcmp(argv[1], "--qualify") || !strcmp(argv[1], "--reserve"))) {
        run_inertia(!strcmp(argv[1], "--reserve") ? RESERVE_GRID : QUALIFY_GRID);
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    bool glide = argc == 2 && !strcmp(argv[1], "--glide");
    bool returning = argc == 2 && !strcmp(argv[1], "--return");
    bool settle = argc == 2 && !strcmp(argv[1], "--settle");
    bool margin = argc == 2 && !strcmp(argv[1], "--margin");
    if (glide || returning || settle || margin || (argc == 2 && !strcmp(argv[1], "--balance"))) {
        enum experiment grid = glide ? GLIDE_GRID : returning ? RETURN_GRID : settle ? SETTLE_GRID :
                               margin ? MARGIN_GRID : BALANCE_GRID;
        run_inertia(grid);
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    bool steps_trace = argc == 2 && !strcmp(argv[1], "--steps-trace");
    if (steps_trace || (argc == 2 && !strcmp(argv[1], "--inertia-trace"))) {
        puts("profile,method,t_s,cell_C,target_mA,peak_C,over_ms");
        const enum inertia_mode modes[] = {steps_trace ? COMBINED : BASELINE, steps_trace ? PACED : COMBINED};
        for (int i=0; i<2; ++i) {
            run(PULSE, 140, 24, 48, BURST, EARLY_ONLY, INERTIA_TRACE, modes[i]);
            run(IRREGULAR, 125, 38, 18, REGULAR, EARLY_ONLY, INERTIA_TRACE, modes[i]);
        }
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    bool steps = argc == 2 && !strcmp(argv[1], "--steps");
    if (steps || (argc == 2 && !strcmp(argv[1], "--inertia"))) {
        run_inertia(steps ? STEPS_GRID : INERTIA_GRID);
        return fflush(stdout) || ferror(stdout) ? 1 : 0;
    }
    bool smoke = argc == 2 && !strcmp(argv[1], "--smoke");
    bool experiment = argc == 2 && !strcmp(argv[1], "--recovery");
    bool adaptive = argc == 2 && !strcmp(argv[1], "--adaptive");
    if (argc != 1 && !smoke && !experiment && !adaptive) {
        fputs("usage: thermal_dynamic [--smoke | --recovery | --adaptive | --inertia | --inertia-trace | --steps | --steps-trace | --balance | --balance-trace | --margin | --margin-trace | --settle | --settle-trace | --return | --return-trace | --glide | --glide-trace | --qualify | --reserve]\n", stderr);
        return 2;
    }
    if (experiment || adaptive) {
        printf("profile,cell_J_K,mOhm,lag_s,clock,method,peak_C,over_s,end_pct,stop_s,"
               "edits,resumes,up_on_resume,cuts,guarded_resumes%s\n",
               adaptive ? ",timeout5,timeout10,timeout20,forced_cuts,floor_s" : "");
    } else puts("profile,cell_J_K,mOhm,lag_s,clock,mode,t_ms,dt_ms,load_W,cell_C,peak_C,sensor_C,wall_C,"
         "engine_mA,target_mA,current_A,soc_end,state,advice_mA,over_ms,stop");
    const int capacities[] = {85,110,140};
    for (int scene=STEADY; scene<=STRESS; ++scene) {
        if (smoke && scene != PULSE && scene != STRESS) continue;
        for (int c=0; c<3; ++c)
            for (int r=24; r<=42; r+=18)
                for (int lag=12; lag<=48; lag+=36) {
                    if (smoke && (c != 1 || r != 42 || lag != 48)) continue;
                    for (int clock=REGULAR; clock<=(experiment || adaptive ? LONG_STALL : MIXED); ++clock) {
                        if (adaptive || experiment) {
                            recovery_group(scene, capacities[c], r, lag, clock, adaptive);
                        } else {
                            run(scene, capacities[c], r, lag, clock, ENGINE_ONLY, TRACE, BASELINE);
                            run(scene, capacities[c], r, lag, clock, FALLBACK, TRACE, BASELINE);
                        }
                    }
                }
        if (adaptive) {
            for (int capacity=95; capacity<=125; capacity+=30)
                for (int r=28; r<=38; r+=10)
                    for (int lag=18; lag<=54; lag+=18)
                        for (int clock=SHIFT_FAIL; clock<=SHIFT_STALL; ++clock)
                            recovery_group(scene, capacity, r, lag, clock, true);
            for (int capacity=90; capacity<=150; capacity+=30)
                for (int r=26; r<=46; r+=10)
                    for (int lag=15; lag<=45; lag+=30)
                        recovery_group(scene, capacity, r, lag, CHECK_MIXED, true);
        }
    }
    return fflush(stdout) || ferror(stdout) ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc > 2) {
        bool summary = !strcmp(argv[1], "--recovery") || !strcmp(argv[1], "--adaptive") ||
                       !strcmp(argv[1], "--inertia") || !strcmp(argv[1], "--steps") ||
                       !strcmp(argv[1], "--balance") || !strcmp(argv[1], "--margin") || !strcmp(argv[1], "--settle") ||
                       !strcmp(argv[1], "--return") || !strcmp(argv[1], "--glide") || !strcmp(argv[1], "--qualify") ||
                       !strcmp(argv[1], "--reserve");
        solo = !strcmp(argv[2], "--solo");
        int i = solo ? 3 : 2;
        if (!summary || (i < argc && (strcmp(argv[i], "--cases") || i+1 == argc))) {
            fputs("usage: thermal_dynamic SUMMARY_MODE [--solo] [--cases KEY ...]\n", stderr);
            return 2;
        }
        if (i < argc) {
            cases = argv+i+1;
            requested = argc-i-1;
        }
        argc = 2;
    }
    sim_budget_init();
    int status = run_mode(argc, argv);
    if (matched != requested) {
        fputs("thermal: unknown or duplicate case; discard incomplete output\n", stderr);
        return 2;
    }
    return status;
}
