#ifndef CP_THERMAL_DAEMON_H
#define CP_THERMAL_DAEMON_H
#ifndef CP_TIDE_FIXTURE
#error "Only the isolated daemon test may include this file"
#endif
#include "thermal_mock.h"
#include "../src/telemetry.h"

#include <stdlib.h>
#include "../src/node_io.h"

bool hal_fixture_resume(cp_hal_t *h, charge_src_t src);

/* A Charging status alone is insufficient proof of an online channel. */
static inline bool fixture_online(const cp_hal_t *h, charge_src_t src) {
    char path[CP_MAX_PATH+64], usb[16], wireless[16];
    snprintf(path, sizeof(path), "%s/sys/class/power_supply/usb/online", h->sysfs_root);
    if (cp_read_node_line(path, usb, sizeof(usb))) return false;
    snprintf(path, sizeof(path), "%s/sys/class/power_supply/wireless/online", h->sysfs_root);
    if (cp_read_node_line(path, wireless, sizeof(wireless))) return false;
    return (src == CHG_SRC_WIRED && !strcmp(usb, "1") && !strcmp(wireless, "0")) ||
           (src == CHG_SRC_WIRELESS && !strcmp(usb, "0") && !strcmp(wireless, "1"));
}

/* Only a synthetic grant. No production lookup or user-configurable enable. */
static inline bool fixture_path(const cp_hal_t *h, charge_src_t source) {
    tide_grant_t g = {.source=source, .node=source == CHG_SRC_WIRED ? h->wired_node : h->wireless_node};
    return tide_fixture(h, &g);
}

static inline bool fixture_ready(const cp_hal_t *h) {
    return !strcmp(h->device, "synthetic") && !strcmp(h->model, "mock") &&
        !strcmp(h->backend_name, "override") && h->op_scope == OP_NONE &&
        h->caps == (HAL_CAP_WIRED_CURR | HAL_CAP_WIRELESS_CURR) &&
        h->wired_unit_ua && !h->wireless_unit_ua && h->wired_hw_max_ma == 12000 &&
        h->wireless_hw_max_ma == 5000 && fixture_path(h, CHG_SRC_WIRED) && fixture_path(h, CHG_SRC_WIRELESS);
}

static inline bool fixture_admitted(const cp_hal_t *h, const cp_config_t *cfg, charge_src_t src,
        unsigned generation, tide_grant_t *g) {
    bool wired = src == CHG_SRC_WIRED;
    *g = (tide_grant_t){.device="synthetic", .model="mock", .firmware="fixture-1", .backend="override",
        .source=src, .node=wired ? h->wired_node : h->wireless_node, .unit_ua=wired,
        .floor_ma=1000, .max_ma=wired ? 12000 : 5000, .generation=generation,
        .limit_verified=true, .restore_verified=true};
    return fixture_ready(h) && cfg->thermal_shadow && fixture_online(h, src) &&
        tide_admitted(h, g, getenv("CP_FIXTURE_FIRMWARE"), cfg, generation, src, false);
}

/* Cold starts never write the unrestricted engine target first. The HAL's
 * reduce-only path also checks the live node, not just the earlier sample. */
static inline bool fixture_step(tide_trial_t *trial, unsigned generation, cp_hal_t *h,
        const cp_config_t *cfg, cp_telemetry_t *tel, const sensor_snapshot_t *sens,
        const engine_input_t *in, engine_decision_t *d) {
    bool wired = sens->src == CHG_SRC_WIRED;
    tide_grant_t g;
    if (sens->src != CHG_SRC_WIRED && sens->src != CHG_SRC_WIRELESS) return false;
    if (d && (d->want_charge_stop || d->want_bypass || d->state == ARB_HARD_CUTOFF ||
              (d->state != ARB_THERMAL && d->state != ARB_GAME_CAP))) {
        *trial = (tide_trial_t){0};
        return false;
    }
    tel->tide_phase = "locked";
    if (trial->lease.blocked || h->restore_pending ||
        !fixture_admitted(h, cfg, sens->src, generation, &g)) return true;
    if (!trial->lease.generation) {
        if (!d || !sens->current_valid || !tide_eligible(&g, in, d) || cfg->charge_mode != MODE_THERMAL)
            return true;
        reserve_state_t next = {0};
        int target = reserve_sample(&next, in, d, g.floor_ma, false).target;
        long raw = wired ? sens->wired_readback : sens->wireless_readback;
        int scale = wired ? 1000 : 1;
        if (target < g.floor_ma || target > d->target_ma) return true;
        if (raw <= (long)target*scale) {
            /* A restart may resume a committed lease, never claim an equal OEM limit. */
            int applied = wired ? h->applied_wired_ma : h->applied_wireless_ma;
            if (applied < g.floor_ma || raw != (long)applied*scale || applied > target) return true;
            target = applied;
            next.reserve.cap_ma = next.recovery.cap = next.sampler.cap = target;
            next.heat.previous_ma = target;
        }
        engine_decision_t cmd = *d;
        cmd.target_ma = target;
        int rc = hal_apply_decision(h, cfg, sens, &cmd, in->now_s, false);
        if (!tide_commit(&trial->lease, h, &g, in->now_s, target, rc)) return true;
        trial->state = next;
    } else {
        if (!tide_trial_poll(trial, h, cfg, &g, getenv("CP_FIXTURE_FIRMWARE"), generation, sens, in,
                             d, false)) return true;
    }
    tel->tide_phase = trial->state.reserve.gap ? "gap" :
        trial->state.recovery.recovering ? "rebuild" : "control";
    tel->tide_cap_ma = trial->lease.confirmed_ma;
    if (d) d->target_ma = tel->tide_cap_ma;
    return true;
}
#endif
