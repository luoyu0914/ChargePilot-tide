#ifndef CP_TIDE_CONTROL_H
#define CP_TIDE_CONTROL_H

#include "hal.h"
#include <math.h>
#include <string.h>

/* Evidence comes from outside the profile/capability probe. There is no
 * production grant source yet. A missing or partial grant never qualifies. */
typedef struct {
    const char *device, *model, *firmware, *backend, *node;
    charge_src_t source;
    bool unit_ua, limit_verified, restore_verified;
    int floor_ma, max_ma;
    unsigned generation;
} tide_grant_t;

typedef struct {
    unsigned generation;
    charge_src_t source;
    int confirmed_ma;
    double last_poll;
    bool blocked;
} tide_lease_t;

static inline bool tide_exact(const char *expected, const char *actual) {
    return expected && *expected && actual && !strcmp(expected, actual);
}

/* Check independent evidence before the first command and on every renewal.
 * This is not proof that the HAL still owns the node. */
static inline bool tide_admitted(const cp_hal_t *h, const tide_grant_t *g, const char *firmware,
        const cp_config_t *cfg, unsigned generation, charge_src_t src, bool dry) {
    if (!h || !cfg || !g || !g->limit_verified || !g->restore_verified || !generation ||
        generation != g->generation || g->source != src || cfg->dry_run || dry ||
        !tide_exact(g->device, h->device) || !tide_exact(g->model, h->model) ||
        !tide_exact(g->backend, h->backend_name) || !tide_exact(g->firmware, firmware) ||
        h->op_scope != OP_NONE || h->op_control.armed || h->op_control.held ||
        h->boot_unavailable || h->switch_pending || h->lease_blocked || h->restore_yielded ||
        h->applied_bypass || h->applied_stop || h->limit_unconfirmed || h->limit_write_failed ||
        !h->control_configured || cfg->charge_mode != MODE_THERMAL ||
        (src != CHG_SRC_WIRED && src != CHG_SRC_WIRELESS)) return false;
    bool wired = src == CHG_SRC_WIRED;
    return (h->caps & (wired ? HAL_CAP_WIRED_CURR : HAL_CAP_WIRELESS_CURR)) &&
           tide_exact(g->node, wired ? h->wired_node : h->wireless_node) &&
           g->unit_ua == (wired ? h->wired_unit_ua : h->wireless_unit_ua) &&
           g->floor_ma > 0 && g->floor_ma == cfg->min_safe_ma && g->floor_ma <= g->max_ma &&
           g->max_ma <= 25000 && g->max_ma == (wired ? h->wired_hw_max_ma : h->wireless_hw_max_ma);
}

/* Never acquire a channel from a matching read alone. The HAL must already
 * own the current limit; it rechecks the inode and journal on each change. */
static inline bool tide_owned(const cp_hal_t *h, const tide_grant_t *g, const char *firmware,
        const cp_config_t *cfg, const tide_lease_t *lease, unsigned generation,
        charge_src_t src, double now, bool dry) {
    if (!tide_admitted(h, g, firmware, cfg, generation, src, dry) || h->restore_pending ||
        !h->limit_confirmed || !h->touched_hardware || lease->blocked ||
        !isfinite(now) || now < 0) return false;
    int applied = src == CHG_SRC_WIRED ? h->applied_wired_ma : h->applied_wireless_ma;
    if (lease->generation && (lease->generation != generation || lease->source != src ||
        now <= lease->last_poll || lease->confirmed_ma != applied)) return false;
    return applied >= g->floor_ma && applied <= g->max_ma;
}

static inline bool tide_eligible(const tide_grant_t *g, const engine_input_t *in,
        const engine_decision_t *d) {
    return g && in->src == g->source && !in->oplus_current && !in->oplus_plc &&
           !in->bypass_applied && !d->want_bypass && !d->want_charge_stop && !d->profile_retained &&
           in->charge_request == CHARGE_NO_ACTION && d->next_charge_action == CHARGE_NO_ACTION &&
           (d->state == ARB_THERMAL || d->state == ARB_GAME_CAP) &&
           (in->screen == SCREEN_IDLE || in->screen == SCREEN_INTERACTIVE) &&
           in->current_ma > 0 && in->current_ma <= 25000 && in->soc >= 0 && in->soc < 100 &&
           in->temp_deci_c >= 0 && in->temp_deci_c <= 550 &&
           d->active_wall_deci_c >= 300 && d->active_wall_deci_c <= 520 &&
           d->target_ma >= g->floor_ma && d->target_ma <= g->max_ma &&
           d->target_ma <= d->thermal_ceiling_ma && d->thermal_ceiling_ma <= g->max_ma;
}

static inline bool tide_commit(tide_lease_t *lease, const cp_hal_t *h, const tide_grant_t *g,
        double now, int target, int rc) {
    int applied = g->source == CHG_SRC_WIRED ? h->applied_wired_ma : h->applied_wireless_ma;
    if (rc || h->limit_write_failed || h->limit_unconfirmed || !h->limit_confirmed ||
        h->lease_blocked || h->restore_yielded || h->restore_pending || applied != target ||
        target < g->floor_ma || target > g->max_ma) {
        lease->blocked = true;
        return false;
    }
    *lease = (tide_lease_t){.generation=g->generation, .source=g->source,
                            .confirmed_ma=target, .last_poll=now};
    return true;
}
#endif
