#ifndef CP_THERMAL_MOCK_H
#define CP_THERMAL_MOCK_H
#if !defined(CP_LIMIT_TEST) && !defined(CP_TIDE_FIXTURE)
#error "Tide HAL trials require the test-only HAL"
#endif

#include <sys/stat.h>
#include "thermal_reserve.h"
#include "../src/tide_control.h"

typedef struct {
    reserve_state_t state;
    tide_lease_t lease;
} tide_trial_t;

/* This fixture accepts only the two regular files created by test_limit_release.
 * No fallback to a system path, automatic grant, or production driver. */
static inline bool tide_fixture(const cp_hal_t *h, const tide_grant_t *g) {
    if (!g || !h->sysfs_root[0] || strcmp(h->sysfs_root, h->moddir)) return false;
    char path[CP_MAX_PATH+4];
    snprintf(path, sizeof(path), "%s/%c", h->sysfs_root, g->source == CHG_SRC_WIRED ? 'w' : 'q');
    struct stat st;
    return tide_exact(g->node, path) && !lstat(path, &st) && S_ISREG(st.st_mode);
}

/* A missing temperature is not proof of a source. A caller must still have
 * a fresh source reading. Never invent a successful write on a dropped poll. */
static inline bool tide_trial_poll(tide_trial_t *trial, cp_hal_t *h, const cp_config_t *cfg,
        const tide_grant_t *g, const char *firmware, unsigned generation,
        const sensor_snapshot_t *sens, const engine_input_t *in, const engine_decision_t *d,
        bool dry) {
    double now = in->now_s;
    tide_lease_t *lease = &trial->lease;
    if (!tide_fixture(h, g) || in->src != sens->src || in->oplus_current || in->oplus_plc ||
        in->bypass_applied || in->charge_request != CHARGE_NO_ACTION ||
        !tide_owned(h, g, firmware, cfg, lease, generation, sens->src, now, dry)) return false;
    bool valid = sens->valid && sens->current_valid;
    reserve_state_t next = trial->state;
    int previous = g->source == CHG_SRC_WIRED ? h->applied_wired_ma : h->applied_wireless_ma;
    engine_decision_t command = {.state=ARB_SENSOR_MISSING};
    int target;
    if (valid) {
        if (!d || !tide_eligible(g, in, d) || in->current_ma != sens->charge_ma ||
            in->temp_deci_c != sens->temp_deci_c || in->soc != sens->soc) return false;
        command = *d;
        bool wake = lease->generation && now-lease->last_poll > 1.5;
        target = reserve_sample(&next, in, d, g->floor_ma, wake).target;
        if (target > d->target_ma || ((!lease->generation || wake || trial->state.reserve.gap) &&
            target > previous)) return false;
    } else {
        if (!lease->generation || (d && (!sens->valid || d->want_bypass || d->want_charge_stop ||
            (d->state != ARB_THERMAL && d->state != ARB_GAME_CAP) || d->target_ma < g->floor_ma))) return false;
        target = reserve_missing(&next, now, previous);
        if (d && d->target_ma < target) {
            target = d->target_ma;
            next.recovery.cap = next.reserve.cap_ma = target;
            next.recovery.recovering = true;
        }
        if (target > previous) return false;
    }
    if (target < g->floor_ma || target > g->max_ma) return false;
    command.target_ma = target;
    int rc = hal_apply_decision(h, cfg, sens, &command, now, false);
    if (!tide_commit(lease, h, g, now, target, rc)) return false;
    trial->state = next;
    return true;
}
#endif
