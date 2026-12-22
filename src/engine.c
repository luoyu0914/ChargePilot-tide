#include "engine.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define HARD_CUTOFF_HYST_DECI 15   /* 1.5 degC recovery hysteresis */
#define TIGHTEN_COOLDOWN_S    6.0

static int clamp_int(int val, int lo, int hi) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

bool engine_session_active(const cp_session_override_t *s) {
    return s && (s->amp_ma >= 0 || s->wall_deci >= 0 || s->mode >= 0 || s->bypass >= 0);
}

void engine_report_session(engine_decision_t *out, const cp_session_override_t *s) {
    out->session_active = engine_session_active(s);
    out->session_amp_ma = s ? s->amp_ma : -1;
    out->session_wall_deci = s ? s->wall_deci : -1;
    out->session_mode = s ? s->mode : -1;
    out->session_bypass = s ? s->bypass : -1;
}

static bool parse_session_int(const char *value, int min, int max, int *out) {
    int n = 0;
    if (!*value) return false;
    for (; *value; ++value) {
        if (*value < '0' || *value > '9') return false;
        n = n * 10 + (*value - '0');
        if (n > max) return false;
    }
    if (n < min) return false;
    *out = n;
    return true;
}

bool engine_parse_session_request(const char *text, size_t len, cp_session_override_t *out) {
    if (!text || !out || !len || len > CP_SESSION_REQUEST_MAX || memchr(text, '\0', len)) return false;
    cp_session_override_t next = CP_SESSION_OVERRIDE_EMPTY;
    if (text[len - 1] == '\n') --len;
    if (!len) return false;
    char buf[CP_SESSION_REQUEST_MAX + 1];
    memcpy(buf, text, len);
    buf[len] = '\0';
    if (strcmp(buf, "clear")) {
        for (char *line = buf; line;) {
            char *end = strchr(line, '\n');
            if (end) *end++ = '\0';
            char *value = strchr(line, '=');
            if (!value) return false;
            *value++ = '\0';
            if (!strcmp(line, "amp_ma")) {
                if (next.amp_ma != -1 || !parse_session_int(value, 500, 25000, &next.amp_ma)) return false;
            } else if (!strcmp(line, "wall_deci")) {
                if (next.wall_deci != -1 || !parse_session_int(value, 300, 520, &next.wall_deci)) return false;
            } else if (!strcmp(line, "mode")) {
                if (next.mode != -1) return false;
                if (!strcmp(value, "thermal")) next.mode = MODE_THERMAL;
                else if (!strcmp(value, "cc")) next.mode = MODE_CC;
                else return false;
            } else if (!strcmp(line, "bypass")) {
                if (next.bypass != -1 || (strcmp(value, "0") && strcmp(value, "1"))) return false;
                next.bypass = *value - '0';
            } else return false;
            line = end;
        }
    }
    *out = next;
    return true;
}

void engine_reset_session(cp_engine_t *eng) {
    if (!eng) return;
    eng->game_grace = (game_grace_t){0};
    predictor_reset(&eng->predictor);
    eng->hard_cutoff_active = false;
    eng->manual_stop = false;
    eng->override_lower = false;
    eng->override_upper = false;
    eng->soc_hold_active = false;
    eng->soc_hold_enter_s = -1.0;
    eng->bypass_guard_active = false;
    eng->temp_bypass_active = false;
    eng->thermally_throttled = false;
    eng->thermal_ma = 0;
    eng->next_rise_guard_s = 0;
    eng->last_tighten_s = -1000.0;
    eng->last_relax_s = -1000.0;
    eng->last_src = CHG_SRC_NONE;
}

void engine_init(cp_engine_t *eng) {
    if (!eng) return;
    memset(eng, 0, sizeof(*eng));
    engine_reset_session(eng);
}

bool engine_is_night_time(int local_min, int start_min, int end_min) {
    if (local_min < 0 || local_min >= 1440) return false;
    if (start_min < 0 || start_min >= 1440 || end_min < 0 || end_min >= 1440) return false;
    if (start_min == end_min) return false;
    if (start_min < end_min) {
        return (local_min >= start_min && local_min < end_min);
    }
    /* Cross-midnight window (e.g., 23:00 -> 07:00) */
    return (local_min >= start_min || local_min < end_min);
}

static int compute_active_wall(const cp_config_t *cfg, charge_src_t src, screen_state_t screen) {
    int base_wall = (screen == SCREEN_INTERACTIVE) ? cfg->wall_screen_on_deci : cfg->wall_idle_deci;
    if (src == CHG_SRC_WIRELESS && cfg->wall_wireless_deci > 0) {
        return cfg->wall_wireless_deci;
    }
    return base_wall;
}

static int compute_channel_hw_max(const cp_config_t *cfg, const engine_input_t *in) {
    int max_ma = (in->src == CHG_SRC_WIRELESS) ? cfg->max_ma_wireless : cfg->max_ma_wired;
    int hw_cap = (in->src == CHG_SRC_WIRELESS) ? in->hal_wireless_max_ma : in->hal_wired_max_ma;
    if (hw_cap > 0 && hw_cap < max_ma) {
        max_ma = hw_cap;
    }
    if (max_ma < cfg->min_safe_ma) {
        max_ma = cfg->min_safe_ma;
    }
    return max_ma;
}

static int compute_thermal_ceiling(const cp_config_t *cfg, const engine_input_t *in, int hw_max_ma) {
    int ceil_ma = hw_max_ma;
    if (in->src == CHG_SRC_WIRED && in->screen == SCREEN_INTERACTIVE) {
        if (cfg->max_ma_screen_on < ceil_ma) {
            ceil_ma = cfg->max_ma_screen_on;
        }
    }
    if (ceil_ma < cfg->min_safe_ma) {
        ceil_ma = cfg->min_safe_ma;
    }
    return ceil_ma;
}

static int update_thermal_stepper(cp_engine_t *eng, const cp_config_t *cfg, const engine_input_t *in,
                                   int active_wall, int ceil_ma, const pred_result_t *pred) {
    if (eng->thermal_ma <= 0 || !eng->thermally_throttled) {
        eng->thermal_ma = ceil_ma;
    }
    eng->thermal_ma = clamp_int(eng->thermal_ma, cfg->min_safe_ma, ceil_ma);

    int before = eng->thermal_ma;
    if (pred->signal == PRED_TIGHTEN_UPPER || pred->signal == PRED_TIGHTEN_FORECAST) {
        if ((in->now_s - eng->last_tighten_s) >= TIGHTEN_COOLDOWN_S) {
            bool severe = (in->temp_deci_c >= active_wall + cfg->band_deci + 10) ||
                          (pred->slope_c_per_min >= 1.5);
            int pct = severe ? 25 : 15;
            int min_step = severe ? 800 : 500;
            int drop = (eng->thermal_ma * pct) / 100;
            if (drop < min_step) drop = min_step;
            eng->thermal_ma = clamp_int(eng->thermal_ma - drop, cfg->min_safe_ma, ceil_ma);
            eng->thermally_throttled = true;
            eng->last_tighten_s = in->now_s;
        }
    } else if (pred->signal == PRED_TIGHTEN_RISE) {
        /* A gentle pre-step must not delay the regular or hard protections. */
        if (in->now_s >= eng->next_rise_guard_s &&
            in->now_s - eng->last_tighten_s >= TIGHTEN_COOLDOWN_S) {
            int drop = clamp_int(eng->thermal_ma / 10, 200, 1000);
            eng->thermal_ma = clamp_int(eng->thermal_ma - drop, cfg->min_safe_ma, ceil_ma);
            eng->thermally_throttled = true;
            eng->next_rise_guard_s = in->now_s + 30.0;
        }
    } else if (eng->thermally_throttled && in->now_s >= eng->next_rise_guard_s && pred->signal == PRED_RELAX_CANDIDATE) {
        /* Margin below the lower edge, not below the wall itself. */
        double margin = (active_wall - cfg->band_deci) / 10.0 - pred->control_temp_c;
        double cooldown = margin >= 2.0 ? 9.0 : margin >= 1.0 ? 12.0 : 15.0;
        int rise = margin >= 2.0 ? 1000 : margin >= 1.0 ? 750 : 400;
        /* Leave time for heat to reach the sensor at higher currents. */
        if (eng->thermal_ma >= 6000) {
            cooldown += 3.0;
            rise = rise * 4 / 5;
        }
        if ((in->now_s - eng->last_tighten_s) >= cooldown &&
            (in->now_s - eng->last_relax_s) >= cooldown) {
            eng->thermal_ma = clamp_int(eng->thermal_ma + rise, cfg->min_safe_ma, ceil_ma);
            if (eng->thermal_ma >= ceil_ma) {
                eng->thermally_throttled = false;
            }
            eng->last_relax_s = in->now_s;
        }
    }
    return eng->thermal_ma - before;
}

static engine_decision_t decide(cp_engine_t *eng, const cp_config_t *cfg, const engine_input_t *in,
                                bool night_active) {
    engine_decision_t out;
    memset(&out, 0, sizeof(out));
    out.state = ARB_UNPLUGGED;
    out.night_local_min = in ? in->local_min_of_day : -1;
    out.target_ma = -1;
    engine_report_session(&out, NULL);

    if (!eng || !cfg || !in) {
        snprintf(out.reason, sizeof(out.reason), "invalid_args");
        return out;
    }

    const cp_session_override_t *session = !cfg->dry_run && engine_session_active(in->session) ? in->session : NULL;
    const cp_config_t *global = in->global_cfg ? in->global_cfg : cfg;
    engine_report_session(&out, session);
    /* Consume the latch every tick. Any early return (stop, SOC, hard cutoff,
     * unplug, etc.) cancels it unless a qualifying game renews it below. */
    game_grace_t previous = eng->game_grace;
    eng->game_grace = (game_grace_t){0};
    if (in->src == CHG_SRC_NONE) {
        engine_reset_session(eng);
        snprintf(out.reason, sizeof(out.reason), "unplugged");
        return out;
    }

    /* Reset predictor & stepper when switching between wired and wireless */
    if (eng->last_src != CHG_SRC_NONE && eng->last_src != in->src) {
        predictor_reset(&eng->predictor);
        eng->thermally_throttled = false;
        eng->thermal_ma = 0;
        eng->next_rise_guard_s = 0;
        eng->last_tighten_s = -1000.0;
        eng->last_relax_s = -1000.0;
    }
    eng->last_src = in->src;

    int active_wall = compute_active_wall(cfg, in->src, in->screen);
    if (session && session->wall_deci >= 0) {
        active_wall = session->wall_deci < cfg->hard_cutoff_deci ? session->wall_deci : cfg->hard_cutoff_deci - 1;
    }
    int hw_max_ma = compute_channel_hw_max(cfg, in);
    int thermal_ceil_ma = compute_thermal_ceiling(cfg, in, hw_max_ma);
    out.active_wall_deci_c = active_wall;

    /* Always feed predictor so telemetry stays live across every arbitration state */
    predictor_push(&eng->predictor, in->now_s, in->temp_deci_c);
    out.pred = predictor_evaluate(&eng->predictor, active_wall, cfg->band_deci, cfg->pred_horizon_s);

    /* Track both hysteresis bands even while a higher priority policy owns the output. */
    if (!cfg->bypass_temp_enable || !config_temp_bypass_valid(cfg) ||
        in->src != CHG_SRC_WIRED || (!(in->hal_caps & HAL_CAP_TRUE_BYPASS) && !in->oplus_plc) ||
        in->temp_deci_c <= cfg->bypass_temp_off_deci) {
        eng->temp_bypass_active = false;
    } else if (in->temp_deci_c >= cfg->bypass_temp_on_deci) {
        eng->temp_bypass_active = true;
    }
    if (!cfg->bypass_low_soc_guard || in->soc >= cfg->bypass_min_soc + 2) {
        eng->bypass_guard_active = false;
    } else if (in->soc < cfg->bypass_min_soc) {
        eng->bypass_guard_active = true;
    }

    bool can_toggle = !cfg->dry_run &&
                      (in->hal_caps & (HAL_CAP_CHARGE_DISABLE | HAL_CAP_INPUT_SUSPEND));
    if (!can_toggle) eng->manual_stop = false;
    if (!cfg->soc_limit_enable || !can_toggle || in->soc < cfg->soc_max) eng->override_upper = false;
    if (!cfg->soc_limit_enable || !can_toggle || in->soc > cfg->soc_min) eng->override_lower = false;

    /* =====================================================================
     * P0: HARD_CUTOFF (highest priority across all modes)
     * ===================================================================== */
    if (in->temp_deci_c >= cfg->hard_cutoff_deci) {
        eng->hard_cutoff_active = true;
    } else if (eng->hard_cutoff_active &&
               in->temp_deci_c <= (cfg->hard_cutoff_deci - HARD_CUTOFF_HYST_DECI)) {
        eng->hard_cutoff_active = false;
    }

    if (eng->hard_cutoff_active) {
        eng->thermal_ma = cfg->min_safe_ma;
        eng->thermally_throttled = true;
        eng->last_tighten_s = in->now_s;
        out.state = ARB_HARD_CUTOFF;
        out.target_ma = cfg->min_safe_ma;
        out.want_bypass = false;
        out.want_charge_stop = ((in->hal_caps & (HAL_CAP_CHARGE_DISABLE | HAL_CAP_INPUT_SUSPEND)) != 0);
        snprintf(out.reason, sizeof(out.reason), "hard_cutoff_%.1fC_wall_%.1fC",
                 in->temp_deci_c / 10.0, cfg->hard_cutoff_deci / 10.0);
        return out;
    }

    /* =====================================================================
     * P1: SOC_LIMIT (hysteresis or wired true-bypass hold)
     * ===================================================================== */
    if (!cfg->soc_limit_enable) {
        eng->soc_hold_active = false;
        eng->soc_hold_enter_s = -1.0;
    } else {
        if (!eng->soc_hold_active) {
            if (in->soc >= cfg->soc_max && !eng->override_upper) {
                eng->soc_hold_active = true;
                eng->soc_hold_enter_s = in->now_s;
            }
        } else {
            double held_s = in->now_s - eng->soc_hold_enter_s;
            if (in->soc <= cfg->soc_min && held_s >= (double)cfg->soc_min_hold_sec) {
                eng->soc_hold_active = false;
                eng->soc_hold_enter_s = -1.0;
            }
        }
    }

    /* If the user reverses an automatic transition right at its threshold,
     * don't undo the click on the next poll. Re-arm when SOC leaves that zone. */
    if (eng->soc_hold_active || (cfg->soc_limit_enable && in->soc <= cfg->soc_min && !eng->override_lower)) {
        eng->manual_stop = false;
    }
    if (can_toggle && in->charge_request == CHARGE_START && (eng->manual_stop || eng->soc_hold_active)) {
        eng->manual_stop = false;
        eng->soc_hold_active = false;
        eng->soc_hold_enter_s = -1.0;
        eng->override_lower = false;
        eng->override_upper = cfg->soc_limit_enable && in->soc >= cfg->soc_max;
    } else if (can_toggle && in->charge_request == CHARGE_STOP && !eng->soc_hold_active) {
        eng->manual_stop = true;
        eng->override_lower = cfg->soc_limit_enable && in->soc <= cfg->soc_min;
        eng->override_upper = false;
    }
    if (eng->manual_stop) {
        out.state = ARB_MANUAL_STOP;
        out.want_charge_stop = true;
        out.target_ma = cfg->min_safe_ma;
        out.next_charge_action = CHARGE_START;
        snprintf(out.reason, sizeof(out.reason), "manual_charge_stop");
        return out;
    }
    if (can_toggle) {
        out.next_charge_action = eng->soc_hold_active ? CHARGE_START : CHARGE_STOP;
    }

    if (eng->soc_hold_active) {
        bool can_true_bypass = (in->src == CHG_SRC_WIRED) &&
                               (cfg->soc_prefer_bypass != 0) &&
                               ((in->hal_caps & HAL_CAP_TRUE_BYPASS) != 0);
        bool can_stop = ((in->hal_caps & (HAL_CAP_CHARGE_DISABLE | HAL_CAP_INPUT_SUSPEND)) != 0);

        if (can_true_bypass) {
            out.state = ARB_SOC_LIMIT_BYPASS;
            out.want_bypass = true;
            out.want_charge_stop = false;
            out.target_ma = cfg->bypass_pseudo_ma;
            snprintf(out.reason, sizeof(out.reason), "soc_%d_ge_%d_true_bypass", in->soc, cfg->soc_max);
        } else if (can_stop) {
            out.state = ARB_SOC_LIMIT_STOP;
            out.want_bypass = false;
            out.want_charge_stop = true;
            out.target_ma = cfg->min_safe_ma;
            snprintf(out.reason, sizeof(out.reason), "soc_%d_hyst_stop_until_%d", in->soc, cfg->soc_min);
        } else {
            /* Graceful fallback when hardware exposes neither true bypass nor charge disable */
            out.state = ARB_SOC_LIMIT_BYPASS;
            out.want_bypass = ((in->src == CHG_SRC_WIRED) && ((in->hal_caps & HAL_CAP_PSEUDO_BYPASS) != 0));
            out.want_charge_stop = false;
            out.target_ma = cfg->min_safe_ma;
            snprintf(out.reason, sizeof(out.reason), "soc_%d_min_current_fallback", in->soc);
        }
        return out;
    }

    /* =====================================================================
     * P2: Wired bypass requests share the low-SOC guard. Game current mode
     * is not a bypass request: it caps the daily charging decision below.
     * ===================================================================== */
    bool wired = in->src == CHG_SRC_WIRED;
    bool game_hit = wired && cfg->bypass_auto_game &&
                    (in->app_resolved ? in->app_game_trigger : config_is_game_pkg(cfg, in->fg_pkg));
    bool session_bypass_set = session && session->bypass >= 0;
    bool session_amp = session && session->amp_ma >= 0;
    bool session_bypass_request = session_bypass_set && session->bypass == 1 && wired &&
                               ((in->hal_caps & HAL_CAP_TRUE_BYPASS) || in->oplus_plc);
    bool fallback_current = game_hit && cfg->game_policy == GAME_POLICY_BYPASS &&
                            in->app_resolved && !in->oplus_plc && !(in->hal_caps & HAL_CAP_TRUE_BYPASS) &&
                            (!in->app_allow_pseudo || !(in->hal_caps & HAL_CAP_PSEUDO_BYPASS) ||
                             (session_bypass_set && session->bypass == 1));
    bool game_current = game_hit && !session_amp && (cfg->game_policy == GAME_POLICY_CURRENT || fallback_current) &&
                        ((in->hal_caps & HAL_CAP_WIRED_CURR) || in->oplus_current);
    bool manual_bypass = wired && cfg->bypass_manual && !session_bypass_set;
    bool bypass_req = manual_bypass || (eng->temp_bypass_active && !(in->oplus_plc && session_bypass_set)) ||
                      (!session_bypass_set && game_hit && cfg->game_policy == GAME_POLICY_BYPASS && !fallback_current);
    bool grace_eligible = wired && cfg->game_bypass_grace && !cfg->dry_run &&
                          in->screen == SCREEN_INTERACTIVE && !session_bypass_set &&
                          ((in->hal_caps & (HAL_CAP_TRUE_BYPASS | HAL_CAP_PSEUDO_BYPASS)) || in->oplus_plc);
    if (bypass_req && !eng->bypass_guard_active) {
        out.state = ARB_BYPASS_ACTIVE;
        out.want_bypass = true;
        out.target_ma = clamp_int(cfg->bypass_pseudo_ma, 200, hw_max_ma);
        if (in->app_managed && out.target_ma > thermal_ceil_ma) out.target_ma = thermal_ceil_ma;
        if (night_active && out.target_ma > cfg->night_max_ma) out.target_ma = cfg->night_max_ma;
        if (manual_bypass) {
            snprintf(out.reason, sizeof(out.reason), "manual_bypass");
        } else if (eng->temp_bypass_active) {
            out.state = ARB_TEMP_BYPASS;
            snprintf(out.reason, sizeof(out.reason), "temp_bypass_%.1fC", in->temp_deci_c / 10.0);
        } else {
            snprintf(out.reason, sizeof(out.reason), "game_bypass:%.64s", in->fg_pkg);
            if (grace_eligible && (!in->app_resolved || in->app_is_game))
                eng->game_grace.target_ma = out.target_ma;
        }
        return out;
    }

    /* Never initiate a new bypass here. Keep the current foreground policy
     * in force, including its own lower ceilings, while delaying release. */
    bool holding = grace_eligible && previous.target_ma > 0 && in->bypass_applied &&
                   !bypass_req && !game_hit && !in->app_is_game && !in->block_game_grace;
    if (holding) {
        if (!previous.deadline_s) previous.deadline_s = in->now_s + cfg->game_bypass_grace_sec;
        double remaining = previous.deadline_s - in->now_s;
        holding = remaining > 0 && remaining <= cfg->game_bypass_grace_sec + 1e-9;
    }

    /* =====================================================================
     * P4: Base daily mode (thermal vs cc)
     * ===================================================================== */
    if (session_amp) {
        /* A session current replaces app/game current settings, not device or global ceilings. */
        hw_max_ma = compute_channel_hw_max(global, in);
        thermal_ceil_ma = compute_thermal_ceiling(global, in, hw_max_ma);
        if (session->amp_ma < thermal_ceil_ma)
            thermal_ceil_ma = clamp_int(session->amp_ma, cfg->min_safe_ma, thermal_ceil_ma);
    }
    out.thermal_ceiling_ma = thermal_ceil_ma;
    out.thermal_step_ma = update_thermal_stepper(eng, cfg, in, active_wall, thermal_ceil_ma, &out.pred);
    out.thermal_limit_ma = eng->thermal_ma;

    int base_ma = eng->thermal_ma;
    arb_state_t base_state = ARB_THERMAL;
    char base_reason[96];

    int mode = session && session->mode >= 0 ? session->mode : (int)cfg->charge_mode;
    bool session_daily_control = session && (session_amp || session->mode >= 0 || session->wall_deci >= 0 || session->bypass == 1);
    if (mode == MODE_CC) {
        int cc_req = clamp_int(session_amp ? session->amp_ma : cfg->cc_ma, cfg->min_safe_ma, hw_max_ma);
        if (!session_daily_control && cfg->cc_bypass_thermal_wall && (!game_current || in->app_explicit_cc_skip)) {
            base_ma = in->app_managed ? clamp_int(cc_req, cfg->min_safe_ma, thermal_ceil_ma) : cc_req;
            base_state = ARB_CC;
            snprintf(base_reason, sizeof(base_reason), "cc_direct_skip_wall_%dmA", base_ma);
        } else {
            if (eng->thermal_ma < cc_req) {
                base_ma = eng->thermal_ma;
                base_state = ARB_CC_THERMAL_CLAMP;
                snprintf(base_reason, sizeof(base_reason), "cc_%dmA_clamped_by_thermal_%dmA",
                         cc_req, base_ma);
            } else {
                base_ma = cc_req;
                base_state = ARB_CC;
                snprintf(base_reason, sizeof(base_reason), "cc_target_%dmA", base_ma);
            }
        }
    } else {
        base_ma = eng->thermal_ma;
        base_state = ARB_THERMAL;
        snprintf(base_reason, sizeof(base_reason), "thermal_%s_%dmA",
                 pred_signal_name(out.pred.signal), base_ma);
    }

    /* =====================================================================
     * P3: NIGHT_CAP (cross-midnight schedule caps daily mode)
     * ===================================================================== */
    if (night_active) {
        int night_cap = clamp_int(cfg->night_max_ma, 500, hw_max_ma);
        if (base_ma > night_cap) {
            snprintf(base_reason, sizeof(base_reason), "night_cap_%dmA_over_%s",
                     night_cap, arb_state_name(base_state));
            base_ma = night_cap;
            base_state = ARB_NIGHT_CAP;
        }
    }

    /* Only report a game cap when it tightens the daily/night result. */
    if (game_current && base_ma > cfg->game_max_ma) {
        base_ma = cfg->game_max_ma;
        base_state = ARB_GAME_CAP;
        snprintf(base_reason, sizeof(base_reason), "game_cap_%dmA:%.64s", base_ma, in->fg_pkg);
    }

    if (fallback_current && !session_amp && !session_bypass_set && base_state != ARB_GAME_CAP && (in->hal_caps & HAL_CAP_WIRED_CURR)) {
        snprintf(base_reason, sizeof(base_reason), "app_no_true_bypass_limit_%dmA", base_ma);
    }
    if (session && session->bypass == 1 && !session_bypass_request && base_state != ARB_NIGHT_CAP && base_state != ARB_GAME_CAP) {
        snprintf(base_reason, sizeof(base_reason), "session_no_true_bypass_limit_%dmA", base_ma);
    }
    if (eng->bypass_guard_active && (bypass_req || session_bypass_request || holding)) { /* Low SOC: slow-charge, never raise a stricter charging limit. */
        int guard_ma = clamp_int(cfg->bypass_pseudo_ma, cfg->min_safe_ma, thermal_ceil_ma);
        if (base_ma > guard_ma) base_ma = guard_ma;
        base_state = ARB_BYPASS_DEFERRED_LOW_SOC;
        snprintf(base_reason, sizeof(base_reason), "bypass_deferred_soc_%d", in->soc);
    }
    if (holding && !eng->bypass_guard_active) {
        eng->game_grace = previous;
        out.game_grace_sec = clamp_int((int)ceil(previous.deadline_s - in->now_s), 1, cfg->game_bypass_grace_sec);
        out.state = ARB_BYPASS_ACTIVE;
        out.want_bypass = true;
        out.target_ma = base_ma < previous.target_ma ? base_ma : previous.target_ma;
        snprintf(out.reason, sizeof(out.reason), "game_bypass_grace");
        return out;
    }
    if (session_bypass_request && !eng->bypass_guard_active) {
        int bypass_ma = clamp_int(cfg->bypass_pseudo_ma, 200, hw_max_ma);
        out.state = ARB_BYPASS_ACTIVE;
        out.want_bypass = true;
        out.target_ma = base_ma < bypass_ma ? base_ma : bypass_ma;
        snprintf(out.reason, sizeof(out.reason), "%s", in->oplus_plc ? "session_plc" : "session_true_bypass");
        return out;
    }
    out.state = base_state;
    out.target_ma = base_ma;
    out.want_bypass = false;
    out.want_charge_stop = false;
    snprintf(out.reason, sizeof(out.reason), "%s", base_reason);
    return out;
}

engine_decision_t engine_step(cp_engine_t *eng, const cp_config_t *cfg, const engine_input_t *in) {
    bool night = cfg && in && cfg->night_enable &&
                 engine_is_night_time(in->local_min_of_day, cfg->night_start_min, cfg->night_end_min);
    engine_decision_t out = decide(eng, cfg, in, night);
    if (out.target_ma <= 0) return out;

    /* A stop or bypass can still issue a current request. The thermal stepper's
     * floor must never raise that request above a stricter external ceiling. */
    bool wired = in->src == CHG_SRC_WIRED;
    int hw = wired ? in->hal_wired_max_ma : in->hal_wireless_max_ma;
    const cp_config_t *limits = out.session_amp_ma > 0 && in->global_cfg ? in->global_cfg : cfg;
    int cap = wired ? limits->max_ma_wired : limits->max_ma_wireless;
    if (hw > 0 && hw < cap) cap = hw;
    if (night && cfg->night_max_ma < cap) cap = cfg->night_max_ma;
    if (out.session_amp_ma > 0 && out.session_amp_ma < cap) cap = out.session_amp_ma;
    if (cap > 0 && out.target_ma > cap) {
        out.target_ma = cap;
        if (out.state == ARB_THERMAL || out.state == ARB_CC || out.state == ARB_CC_THERMAL_CLAMP)
            snprintf(out.reason, sizeof(out.reason), "current_ceiling_%dmA", cap);
        if (eng->game_grace.target_ma > cap) eng->game_grace.target_ma = cap;
    }
    return out;
}
