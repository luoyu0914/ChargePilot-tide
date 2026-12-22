#ifndef CP_TIDE_PILOT_H
#define CP_TIDE_PILOT_H
#ifndef CP_WIRED_PILOT
#error "Local wired pilot builds only"
#endif
#include <errno.h>
#include "node_io.h"
#include "tide_control.h"
#include "../tools/thermal_reserve.h"

/* An explicit adjustment of an existing engine limit. This is not a
 * production grant, a first write, or permission to restore a raw value. */
typedef struct {
    reserve_state_t state;
    char request[CP_MAX_PATH+40], claimed[CP_MAX_PATH+40];
    char consent[CP_MAX_PATH+40];
    double last_poll;
    int cap;
} tide_pilot_t;

static bool pilot_value(const cp_hal_t *h, const char *name, const char *expected) {
    char path[CP_MAX_PATH+96], value[96];
    snprintf(path, sizeof(path), "%s%s", h->sysfs_root, name);
    if (cp_read_node_line(path, value, sizeof(value))) return false;
    value[strcspn(value, "\r\n")] = 0;
    return !strcmp(value, expected);
}

static bool pilot_device(const cp_hal_t *h) {
#ifdef CP_PILOT_TEST
    return h->sysfs_root[0] && strcmp(h->sysfs_root,"/") && !strcmp(h->moddir,h->sysfs_root);
#else
    return geteuid() == 0 && !h->sysfs_root[0];
#endif
}

static bool pilot_online(const cp_hal_t *h) {
    if (!pilot_value(h,"/sys/class/power_supply/usb/online","1")) return false;
    /* A phone without a wireless supply has no online file. An inaccessible
     * or malformed file on an existing supply is not proof of offline. */
    char path[CP_MAX_PATH+48];
    snprintf(path,sizeof(path),"%s/sys/class/power_supply/wireless",h->sysfs_root);
    struct stat st;
    if (lstat(path,&st)) return errno == ENOENT;
    return pilot_value(h,"/sys/class/power_supply/wireless/online","0");
}

static bool pilot_channel(const cp_hal_t *h, const cp_config_t *cfg) {
    const char *leaf = strrchr(h->wired_node,'/');
    if (!leaf || (strcmp(leaf,"/wired_chg_curr") && strcmp(leaf,"/constant_charge_current") &&
                  strcmp(leaf,"/constant_charge_current_max"))) return false;
    return pilot_device(h) && cfg->charge_mode == MODE_THERMAL && cfg->min_safe_ma == 1000 &&
        h->wired_hw_max_ma > 1000 && h->wired_hw_max_ma <= 25000 &&
        h->control_configured && (h->caps & HAL_CAP_WIRED_CURR) && h->op_scope == OP_NONE &&
        (!strncmp(h->backend_name,"profile:",8) || !strcmp(h->backend_name,"override"));
}

/* PID and timestamp bind a single tap to a fresh daemon status. A stop is
 * always accepted. Neither request is replayed across daemon restarts. */
static int pilot_take(tide_pilot_t *p) {
    if (rename(p->request, p->claimed)) return 0;
    char data[64], expected[64];
    FILE *fp = fopen(p->claimed,"r");
    size_t n = fp ? fread(data,1,sizeof(data),fp) : 0;
    if (fp) fclose(fp);
    if (n == 5 && !memcmp(data,"stop\n",5)) {
        if (!unlink(p->consent) || errno == ENOENT) unlink(p->claimed);
        return -1;
    }
    unlink(p->claimed);
    long now = time(NULL);
    for (int i=0; i<=5; i++) {
        int len = snprintf(expected,sizeof(expected),"adaptive-v1 %d %ld\n",(int)getpid(),now-i);
        if (len > 0 && (size_t)len == n && !memcmp(expected,data,n)) return 1;
    }
    return 0;
}

/* Persist consent for one specific linear channel, never an applied current.
 * Changing the path, scale, backend or hardware ceiling invalidates the match. */
static bool pilot_consent(const tide_pilot_t *p, const cp_hal_t *h, bool save) {
    char record[CP_MAX_PATH+160], data[sizeof(record)];
    int n = snprintf(record,sizeof(record),"adaptive-v1\n%s\n%s\n%d %d\n",
        h->backend_name,h->wired_node,h->wired_unit_ua,h->wired_hw_max_ma);
    if (n <= 0 || (size_t)n >= sizeof(record)) return false;
    if (save) {
        char tmp[sizeof(p->consent)+8];
        snprintf(tmp,sizeof(tmp),"%s.tmp",p->consent);
        unlink(tmp);
        int fd = open(tmp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
        if (fd < 0) return false;
        bool ok = write(fd,record,n) == n && !fsync(fd);
        if (close(fd) || !ok || rename(tmp,p->consent)) { unlink(tmp); return false; }
        return true;
    }
    int fd = open(p->consent,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    bool ok = !fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
        !(st.st_mode & 0022) && st.st_size == n && read(fd,data,sizeof(data)) == n && !memcmp(data,record,n);
    close(fd);
    return ok;
}

static void pilot_end(tide_pilot_t *p, cp_telemetry_t *tel) {
    if (p->cap) telemetry_log(tel,"INFO","wired pilot ended; normal engine arbitration resumes");
    p->cap = 0;
    p->last_poll = 0;
}

static bool pilot_prepare(tide_pilot_t *p, cp_telemetry_t *tel, int action, cp_hal_t *h,
        const cp_config_t *cfg, const sensor_snapshot_t *s, const engine_input_t *in,
        engine_decision_t *d, bool blocked) {
    if (!tel->pilot_device || (!tel->pilot_authorized && action != 1)) return false;
    int previous = h->applied_wired_ma;
    tide_grant_t bounds = {.source=CHG_SRC_WIRED, .floor_ma=1000, .max_ma=h->wired_hw_max_ma};
    if (blocked || !pilot_channel(h,cfg) || !s->valid || s->src != CHG_SRC_WIRED ||
        !h->limit_confirmed || !h->touched_hardware || h->applied_stop || h->applied_bypass ||
        h->boot_unavailable || h->lease_blocked || h->restore_yielded || h->restore_pending ||
        h->switch_pending || h->limit_write_failed || h->limit_unconfirmed || cfg->dry_run ||
        previous < 1000 || previous > bounds.max_ma || (p->cap && previous != p->cap) ||
        s->wired_readback != previous*(h->wired_unit_ua ? 1000L : 1L) || !isfinite(in->now_s) ||
        d->want_bypass || d->want_charge_stop || d->state != ARB_THERMAL || d->target_ma < 1000 ||
        in->charge_request != CHARGE_NO_ACTION || d->profile_retained) {
        pilot_end(p,tel);
        return false;
    }
    bool online = pilot_online(h);
    if (!online) {
        /* Do not classify a held limit as a new wired confirmation. */
        if (p->cap && previous < d->target_ma) d->target_ma = previous;
        pilot_end(p,tel);
        return false;
    }
    bool valid = !strcmp(s->status,"Charging") && s->current_valid && s->charge_ma > 0 && tide_eligible(&bounds,in,d);
    if (!p->cap) {
        if (!valid || previous <= 1000 || s->temp_deci_c < 100 ||
            s->temp_deci_c >= d->active_wall_deci_c) return false;
        if (!tel->pilot_authorized) {
            if (action != 1 || !pilot_consent(p,h,true)) return false;
            tel->pilot_authorized = true;
        }
        p->state = (reserve_state_t){0};
        telemetry_log(tel,"INFO","wired adaptive control started");
    }
    int target = previous;
    if (valid) {
        bool gap = p->state.reserve.gap || (p->cap && in->now_s-p->last_poll > 1.5);
        int proposed = reserve_sample(&p->state,in,d,1000,gap).target;
        /* Never increase on entry or the first fresh point after a gap. */
        if (proposed >= 1000 && proposed <= bounds.max_ma &&
            (proposed <= previous || (p->cap && !gap))) target = proposed;
    } else {
        p->state.reserve.gap = true;
    }
    if (target < d->target_ma) d->target_ma = target;
    return true;
}

static void pilot_confirm(tide_pilot_t *p, cp_telemetry_t *tel, const cp_hal_t *h,
        const engine_decision_t *d, double now, int rc) {
    if (rc || !h->limit_confirmed || h->limit_unconfirmed || h->limit_write_failed ||
        h->applied_wired_ma != d->target_ma || h->lease_blocked || h->restore_yielded) {
        pilot_end(p,tel);
        tel->tide_phase = "locked";
        return;
    }
    p->cap = d->target_ma;
    p->last_poll = now;
    tel->tide_phase = "pilot";
    tel->tide_cap_ma = p->cap;
}
#endif
