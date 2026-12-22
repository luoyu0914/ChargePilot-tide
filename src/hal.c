#include "hal.h"
#include "exec_util.h"
#include "node_io.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void trim_str(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' || isspace((unsigned char)s[len - 1]))) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] && isspace((unsigned char)s[start])) start++;
    if (start > 0) memmove(s, s + start, len - start + 1);
}

static void join_sysfs_path(const cp_hal_t *hal, const char *abs_sysfs, char *dst, size_t dst_sz) {
    if (!abs_sysfs || !*abs_sysfs) {
        dst[0] = '\0';
        return;
    }
    if (hal->sysfs_root[0] != '\0') {
        /* Avoid double-prefixing if already prefixed */
        size_t rlen = strlen(hal->sysfs_root);
        if (strncmp(abs_sysfs, hal->sysfs_root, rlen) == 0) {
            snprintf(dst, dst_sz, "%s", abs_sysfs);
        } else if (abs_sysfs[0] == '/') {
            snprintf(dst, dst_sz, "%s%s", hal->sysfs_root, abs_sysfs);
        } else {
            snprintf(dst, dst_sz, "%s/%s", hal->sysfs_root, abs_sysfs);
        }
    } else {
        snprintf(dst, dst_sz, "%s", abs_sysfs);
    }
}

static int read_text_file(const char *path, char *buf, size_t buf_sz) {
    if (cp_read_node_line(path, buf, buf_sz)) return -1;
    trim_str(buf);
    return 0;
}

static int read_long_file(const char *path, long *out_val) {
    char buf[128];
    if (read_text_file(path, buf, sizeof(buf)) != 0 || buf[0] == '\0') return -1;
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf) return -1;
    if (out_val) *out_val = v;
    return 0;
}

static bool is_writable_node(const char *path) {
    if (!path || !*path) return false;
    struct stat st;
    if (stat(path, &st) != 0) return false;
    if (!S_ISREG(st.st_mode)) return false;
    /*
     * On Linux, access(path, W_OK) returns 0 for uid=0 (root) even on 0444 read-only sysfs nodes.
     * Kernel sysfs attributes with a .store callback always expose at least one write mode bit.
     */
    if ((st.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)) == 0) return false;
    return (access(path, W_OK) == 0);
}

static void run_getprop(const char *prop, char *buf, size_t buf_sz) {
    const char *argv[] = {"getprop", prop, NULL};
    cp_exec_capture(argv, buf, buf_sz);
    trim_str(buf);
}

static bool detect_micharge_service(const cp_hal_t *hal) {
    /* In mock sysfs mode, use marker file or env variable; never hit live binder */
    if (hal->sysfs_root[0] != '\0') {
        const char *env = getenv("CP_MOCK_MICHARGE");
        if (env && strcmp(env, "1") == 0) return true;
        char marker[CP_MAX_PATH];
        snprintf(marker, sizeof(marker), "%s/mock_micharge_present", hal->sysfs_root);
        struct stat st;
        return (stat(marker, &st) == 0);
    }
    char out[256];
    const char *argv[] = {"service", "check", "vendor.xiaomi.hardware.micharge.IMiCharge/default", NULL};
    cp_exec_capture(argv, out, sizeof(out));
    return (strstr(out, "found") != NULL && strstr(out, "not found") == NULL);
}

static int invoke_micharge(const cp_hal_t *hal, int tx_code, int arg_val) {
    if (hal->sysfs_root[0] != '\0') {
        /* Record mock HAL call to mock_micharge.log for closed-loop test verification */
        char logp[CP_MAX_PATH];
        snprintf(logp, sizeof(logp), "%s/mock_micharge.log", hal->sysfs_root);
        FILE *fp = fopen(logp, "a");
        if (fp) {
            fprintf(fp, "tx=%d val=%d\n", tx_code, arg_val);
            fclose(fp);
        }
        return 0;
    }
    char tx_str[16], val_str[16];
    snprintf(tx_str, sizeof(tx_str), "%d", tx_code);
    snprintf(val_str, sizeof(val_str), "%d", arg_val);
    const char *argv[] = {
        "service", "call", "vendor.xiaomi.hardware.micharge.IMiCharge/default",
        tx_str, "s16", val_str, NULL
    };
    return (cp_exec_status(argv) == 0) ? 0 : -1;
}

void hal_init(cp_hal_t *hal, const char *moddir, const char *sysfs_root_override) {
    if (!hal) return;
    memset(hal, 0, sizeof(*hal));

    if (moddir) snprintf(hal->moddir, sizeof(hal->moddir), "%s", moddir);
    const char *env_root = (sysfs_root_override && *sysfs_root_override)
                               ? sysfs_root_override
                               : getenv("CP_SYSFS_ROOT");
    if (env_root && *env_root) {
        snprintf(hal->sysfs_root, sizeof(hal->sysfs_root), "%s", env_root);
        /* Strip trailing slash */
        size_t l = strlen(hal->sysfs_root);
        while (l > 1 && hal->sysfs_root[l - 1] == '/') {
            hal->sysfs_root[--l] = '\0';
        }
    }

    const char *env_dev = getenv("CP_DEVICE_NAME");
    if (env_dev && *env_dev) {
        snprintf(hal->device, sizeof(hal->device), "%s", env_dev);
    } else if (hal->sysfs_root[0] != '\0') {
        char p[CP_MAX_PATH];
        snprintf(p, sizeof(p), "%s/mock_device", hal->sysfs_root);
        if (read_text_file(p, hal->device, sizeof(hal->device)) != 0) {
            snprintf(hal->device, sizeof(hal->device), "generic_mock");
        }
    } else {
        run_getprop("ro.product.device", hal->device, sizeof(hal->device));
        if (hal->device[0] == '\0') snprintf(hal->device, sizeof(hal->device), "unknown");
    }

    const char *env_model = getenv("CP_MODEL_NAME");
    if (env_model && *env_model) {
        snprintf(hal->model, sizeof(hal->model), "%s", env_model);
    } else if (hal->sysfs_root[0] != '\0') {
        snprintf(hal->model, sizeof(hal->model), "MockDevice");
    } else {
        run_getprop("ro.product.model", hal->model, sizeof(hal->model));
        if (hal->model[0] == '\0') snprintf(hal->model, sizeof(hal->model), "unknown");
    }

    hal->op_scope = oplus_scope(hal->model, hal->device, hal->sysfs_root);
    hal->applied_wired_ma = -1;
    hal->applied_wireless_ma = -1;
    hal->last_bypass_assert_s = -1000.0;
    snprintf(hal->backend_name, sizeof(hal->backend_name), "unprobed");
}

static bool try_load_profile(cp_hal_t *hal) {
    if (!hal->moddir[0] || !hal->device[0] || !strcmp(hal->device, "unknown") ||
        !strcmp(hal->device, "example") || strchr(hal->device, '/') || strstr(hal->device, "..")) return false;

    char prof_path[CP_MAX_PATH];
    snprintf(prof_path, sizeof(prof_path), "%s/profiles/%s.conf", hal->moddir, hal->device);
    FILE *fp = fopen(prof_path, "r");
    if (!fp) return false;

    char wired_rel[CP_MAX_PATH] = "";
    char wireless_rel[CP_MAX_PATH] = "";
    char bypass_rel[CP_MAX_PATH] = "";
    char stop_rel[CP_MAX_PATH] = "";
    bool wired_ua = true;
    bool wireless_ua = true;
    int wired_max = 12000;
    int wireless_max = 5000;
    bool allow_micharge_bypass = false;
    bool allow_micharge_stop = false;
    char bypass_on[32] = "1", bypass_off[32] = "0";
    char stop_on[32] = "0", stop_off[32] = "1";
    int sign_hint = 0;

    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        trim_str(line);
        if (line[0] == '\0' || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        trim_str(k);
        trim_str(v);

        if (strcmp(k, "MATCH_MODEL") == 0) {
            if (!*v || !strcmp(hal->model, "unknown") || strcmp(hal->model, v)) {
                fclose(fp);
                return false;
            }
        } else if (strcmp(k, "WIRED_NODE") == 0) snprintf(wired_rel, sizeof(wired_rel), "%s", v);
        else if (strcmp(k, "WIRED_UNIT") == 0) wired_ua = (strcmp(v, "mA") != 0);
        else if (strcmp(k, "WIRED_MAX_MA") == 0) wired_max = atoi(v);
        else if (strcmp(k, "WIRELESS_NODE") == 0) snprintf(wireless_rel, sizeof(wireless_rel), "%s", v);
        else if (strcmp(k, "WIRELESS_UNIT") == 0) wireless_ua = (strcmp(v, "mA") != 0);
        else if (strcmp(k, "WIRELESS_MAX_MA") == 0) wireless_max = atoi(v);
        else if (strcmp(k, "BYPASS_NODE") == 0) snprintf(bypass_rel, sizeof(bypass_rel), "%s", v);
        else if (strcmp(k, "BYPASS_ON") == 0) snprintf(bypass_on, sizeof(bypass_on), "%s", v);
        else if (strcmp(k, "BYPASS_OFF") == 0) snprintf(bypass_off, sizeof(bypass_off), "%s", v);
        else if (strcmp(k, "STOP_NODE") == 0) snprintf(stop_rel, sizeof(stop_rel), "%s", v);
        else if (strcmp(k, "STOP_ON") == 0) snprintf(stop_on, sizeof(stop_on), "%s", v);
        else if (strcmp(k, "STOP_OFF") == 0) snprintf(stop_off, sizeof(stop_off), "%s", v);
        else if (strcmp(k, "USE_MICHARGE_BYPASS") == 0) allow_micharge_bypass = (atoi(v) != 0);
        else if (strcmp(k, "USE_MICHARGE_STOP") == 0) allow_micharge_stop = (atoi(v) != 0);
        else if (strcmp(k, "CURRENT_SIGN_CHARGING") == 0) sign_hint = atoi(v);
    }
    bool complete = !ferror(fp);
    fclose(fp);
    if (!complete) return false;

    bool matched_any = false;
    char full[CP_MAX_PATH];

    if (wired_rel[0]) {
        join_sysfs_path(hal, wired_rel, full, sizeof(full));
        if (is_writable_node(full)) {
            snprintf(hal->wired_node, sizeof(hal->wired_node), "%s", full);
            hal->wired_unit_ua = wired_ua;
            hal->wired_hw_max_ma = wired_max;
            hal->caps |= HAL_CAP_WIRED_CURR;
            matched_any = true;
        }
    }

    if (wireless_rel[0]) {
        join_sysfs_path(hal, wireless_rel, full, sizeof(full));
        if (is_writable_node(full)) {
            snprintf(hal->wireless_node, sizeof(hal->wireless_node), "%s", full);
            hal->wireless_unit_ua = wireless_ua;
            hal->wireless_hw_max_ma = wireless_max;
            hal->caps |= HAL_CAP_WIRELESS_CURR;
            matched_any = true;
        }
    }

    if (bypass_rel[0]) {
        join_sysfs_path(hal, bypass_rel, full, sizeof(full));
        if (is_writable_node(full) && strstr(bypass_rel, "input_suspend") == NULL) {
            snprintf(hal->bypass_node, sizeof(hal->bypass_node), "%s", full);
            snprintf(hal->bypass_on_val, sizeof(hal->bypass_on_val), "%s", bypass_on);
            snprintf(hal->bypass_off_val, sizeof(hal->bypass_off_val), "%s", bypass_off);
            hal->caps |= HAL_CAP_TRUE_BYPASS;
            matched_any = true;
        }
    }

    if (stop_rel[0]) {
        join_sysfs_path(hal, stop_rel, full, sizeof(full));
        if (is_writable_node(full)) {
            snprintf(hal->stop_node, sizeof(hal->stop_node), "%s", full);
            snprintf(hal->stop_on_val, sizeof(hal->stop_on_val), "%s", stop_on);
            snprintf(hal->stop_off_val, sizeof(hal->stop_off_val), "%s", stop_off);
            if (strstr(stop_rel, "input_suspend") != NULL) {
                hal->stop_is_input_suspend = true;
                hal->caps |= HAL_CAP_INPUT_SUSPEND;
            } else {
                hal->caps |= HAL_CAP_CHARGE_DISABLE;
            }
            matched_any = true;
        }
    }

    if ((allow_micharge_bypass || allow_micharge_stop) && detect_micharge_service(hal)) {
        if (allow_micharge_bypass && !(hal->caps & HAL_CAP_TRUE_BYPASS)) {
            hal->use_micharge_bypass = true;
            hal->caps |= HAL_CAP_PSEUDO_BYPASS;
            matched_any = true;
        }
        if (allow_micharge_stop && !(hal->caps & HAL_CAP_CHARGE_DISABLE)) {
            hal->use_micharge_stop = true;
            hal->caps |= HAL_CAP_CHARGE_DISABLE;
            matched_any = true;
        }
    }

    if (sign_hint == 1 || sign_hint == -1) {
        hal->current_sign_hint = sign_hint;
    }

    if (matched_any) {
        snprintf(hal->profile_used, sizeof(hal->profile_used), "%s.conf", hal->device);
        snprintf(hal->backend_name, sizeof(hal->backend_name), "profile:%s", hal->device);
        return true;
    }
    return false;
}

static const char *const wired_candidates[] = {
    "/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr",
    "/sys/class/xm_power/charger/charger_thermal/wired_chg_curr",
    NULL
};

static void probe_xiaomi_mca(cp_hal_t *hal) {
    static const char *const wireless_candidates[] = {
        "/sys/devices/platform/soc/soc:mca_charger_thermal/wireless_chg_curr",
        "/sys/class/xm_power/charger/charger_thermal/wireless_chg_curr",
        NULL
    };
    static const char *const true_bypass_candidates[] = {
        "/sys/devices/platform/soc/soc:smart_charge/smart_bypass",
        NULL
    };
    static const char *const stop_candidates[] = {
        "/sys/devices/platform/soc/soc:mca_soc_limit/soc_limit_enable",
        NULL
    };

    char full[CP_MAX_PATH];
    bool found_mca = false;

    if (!(hal->caps & HAL_CAP_WIRED_CURR)) {
        for (int i = 0; wired_candidates[i]; i++) {
            join_sysfs_path(hal, wired_candidates[i], full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->wired_node, sizeof(hal->wired_node), "%s", full);
                hal->wired_unit_ua = true;
                hal->mca_path = i + 1;
                hal->wired_hw_max_ma = 15600;
                hal->caps |= HAL_CAP_WIRED_CURR;
                found_mca = true;
                break;
            }
        }
    }

    if (!(hal->caps & HAL_CAP_WIRELESS_CURR)) {
        for (int i = 0; wireless_candidates[i]; i++) {
            join_sysfs_path(hal, wireless_candidates[i], full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->wireless_node, sizeof(hal->wireless_node), "%s", full);
                hal->wireless_unit_ua = true;
                hal->wireless_hw_max_ma = 5000;
                hal->caps |= HAL_CAP_WIRELESS_CURR;
                found_mca = true;
                break;
            }
        }
    }

    if (!(hal->caps & HAL_CAP_TRUE_BYPASS)) {
        for (int i = 0; true_bypass_candidates[i]; i++) {
            join_sysfs_path(hal, true_bypass_candidates[i], full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->bypass_node, sizeof(hal->bypass_node), "%s", full);
                snprintf(hal->bypass_on_val, sizeof(hal->bypass_on_val), "1");
                snprintf(hal->bypass_off_val, sizeof(hal->bypass_off_val), "0");
                hal->caps |= HAL_CAP_TRUE_BYPASS;
                found_mca = true;
                break;
            }
        }
    }

    if (!(hal->caps & HAL_CAP_CHARGE_DISABLE)) {
        for (int i = 0; stop_candidates[i]; i++) {
            join_sysfs_path(hal, stop_candidates[i], full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->stop_node, sizeof(hal->stop_node), "%s", full);
                snprintf(hal->stop_on_val, sizeof(hal->stop_on_val), "1");
                snprintf(hal->stop_off_val, sizeof(hal->stop_off_val), "0");
                hal->caps |= HAL_CAP_CHARGE_DISABLE;
                found_mca = true;
                break;
            }
        }
    }

    if (detect_micharge_service(hal)) {
        if (!(hal->caps & (HAL_CAP_TRUE_BYPASS | HAL_CAP_PSEUDO_BYPASS))) {
            hal->use_micharge_bypass = true;
            hal->caps |= HAL_CAP_PSEUDO_BYPASS;
        }
        if (!(hal->caps & HAL_CAP_CHARGE_DISABLE)) {
            hal->use_micharge_stop = true;
            hal->caps |= HAL_CAP_CHARGE_DISABLE;
        }
        found_mca = true;
    }

    /* Check MCA input_suspend strictly as INPUT_SUSPEND (never bypass!) */
    if (!(hal->caps & (HAL_CAP_CHARGE_DISABLE | HAL_CAP_INPUT_SUSPEND))) {
        join_sysfs_path(hal, "/sys/devices/platform/soc/soc:mca_charge_interface/input_suspend", full, sizeof(full));
        if (is_writable_node(full)) {
            snprintf(hal->stop_node, sizeof(hal->stop_node), "%s", full);
            snprintf(hal->stop_on_val, sizeof(hal->stop_on_val), "1");
            snprintf(hal->stop_off_val, sizeof(hal->stop_off_val), "0");
            hal->stop_is_input_suspend = true;
            hal->caps |= HAL_CAP_INPUT_SUSPEND;
            found_mca = true;
        }
    }

    if (found_mca && hal->profile_used[0] == '\0') {
        snprintf(hal->backend_name, sizeof(hal->backend_name), "auto:xiaomi_mca");
    }
}

static bool infer_node_is_ua(const char *path) {
    long v = 0;
    if (read_long_file(path, &v) == 0) {
        if (v > 50000 || v < -50000) return true;
        if (v > 0 && v <= 30000) return false;
    }
    return true; /* standard Android power_supply current properties use uA */
}

static void probe_generic_psy(cp_hal_t *hal) {
    char full[CP_MAX_PATH];

    if (!(hal->caps & HAL_CAP_WIRED_CURR)) {
        static const char *const wired_psy[] = {
            "/sys/class/power_supply/battery/constant_charge_current",
            "/sys/class/power_supply/battery/constant_charge_current_max",
            "/sys/class/power_supply/main/constant_charge_current_max",
            /* charge_control_limit may be a discrete level, not a current. */
            NULL
        };
        for (int i = 0; wired_psy[i]; i++) {
            join_sysfs_path(hal, wired_psy[i], full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->wired_node, sizeof(hal->wired_node), "%s", full);
                hal->wired_unit_ua = infer_node_is_ua(full);
                hal->wired_hw_max_ma = 12000;
                hal->caps |= HAL_CAP_WIRED_CURR;
                break;
            }
        }
    }

    if (!(hal->caps & HAL_CAP_WIRELESS_CURR)) {
        static const char *const wls_psy[] = {
            "/sys/class/power_supply/wireless/constant_charge_current_max",
            "/sys/class/power_supply/wireless/current_max",
            NULL
        };
        for (int i = 0; wls_psy[i]; i++) {
            join_sysfs_path(hal, wls_psy[i], full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->wireless_node, sizeof(hal->wireless_node), "%s", full);
                hal->wireless_unit_ua = infer_node_is_ua(full);
                hal->wireless_hw_max_ma = 5000;
                hal->caps |= HAL_CAP_WIRELESS_CURR;
                break;
            }
        }
    }

    /* Charge disable (battery charging only, preferred over input_suspend) */
    if (!(hal->caps & HAL_CAP_CHARGE_DISABLE)) {
        struct { const char *path; const char *stop_v; const char *resume_v; } stop_tbl[] = {
            {"/sys/class/power_supply/battery/charging_enabled", "0", "1"},
            {"/sys/class/power_supply/battery/battery_charging_enabled", "0", "1"},
            {"/sys/class/power_supply/battery/charge_disable", "1", "0"},
            {"/sys/class/power_supply/battery/mmi_charging_enable", "0", "1"},
            {NULL, NULL, NULL}
        };
        for (int i = 0; stop_tbl[i].path; i++) {
            join_sysfs_path(hal, stop_tbl[i].path, full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->stop_node, sizeof(hal->stop_node), "%s", full);
                snprintf(hal->stop_on_val, sizeof(hal->stop_on_val), "%s", stop_tbl[i].stop_v);
                snprintf(hal->stop_off_val, sizeof(hal->stop_off_val), "%s", stop_tbl[i].resume_v);
                hal->stop_is_input_suspend = false;
                hal->caps |= HAL_CAP_CHARGE_DISABLE;
                break;
            }
        }
    }

    /* Input suspend strictly tagged as HAL_CAP_INPUT_SUSPEND (never bypass!) */
    if (!(hal->caps & (HAL_CAP_CHARGE_DISABLE | HAL_CAP_INPUT_SUSPEND))) {
        static const char *const susp_tbl[] = {
            "/sys/class/power_supply/battery/input_suspend",
            "/sys/class/power_supply/usb/input_suspend",
            NULL
        };
        for (int i = 0; susp_tbl[i]; i++) {
            join_sysfs_path(hal, susp_tbl[i], full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->stop_node, sizeof(hal->stop_node), "%s", full);
                snprintf(hal->stop_on_val, sizeof(hal->stop_on_val), "1");
                snprintf(hal->stop_off_val, sizeof(hal->stop_off_val), "0");
                hal->stop_is_input_suspend = true;
                hal->caps |= HAL_CAP_INPUT_SUSPEND;
                break;
            }
        }
    }

    if (hal->caps != HAL_CAP_NONE &&
        hal->profile_used[0] == '\0' &&
        strcmp(hal->backend_name, "auto:xiaomi_mca") != 0) {
        snprintf(hal->backend_name, sizeof(hal->backend_name), "auto:generic_psy");
    }
}

int hal_probe(cp_hal_t *hal, const cp_config_t *cfg) {
    if (!hal || !cfg) return -1;

    /* Never transfer a pending release to a different profile or path. */
    if (hal->op_scope == OP_NONE && hal->touched_hardware) {
        if (!hal->switch_pending) return -1;
        /* Pending guards forbid release. Reprobe can only reload durable records. */
        hal->applied_stop = hal->applied_bypass = hal->touched_hardware = false;
        hal->applied_wired_ma = hal->applied_wireless_ma = -1;
    }
    hal->stop_result = NULL;
    hal->bypass_result = NULL;
    hal->caps = HAL_CAP_NONE;
    hal->control_configured = false;
    hal->mca_path = hal->mca_matches = 0;
    snprintf(hal->backend_name, sizeof(hal->backend_name), "unprobed");
    hal->wired_node[0] = '\0';
    hal->wireless_node[0] = '\0';
    hal->bypass_node[0] = '\0';
    hal->stop_node[0] = '\0';
    hal->profile_used[0] = '\0';
    hal->use_micharge_bypass = false;
    hal->use_micharge_stop = false;
    hal->stop_is_input_suspend = false;
    hal->wired_hw_max_ma = 0;
    hal->wireless_hw_max_ma = 0;

    /* Ignore old dev.2 same-source calibrations, overrides and generic candidates. */
    if (hal->op_scope != OP_NONE) {
        hal->op_meter = (op_meter_t){0};
        hal->op_watch = (op_watch_t){0};
        hal->op_firmware[0] = 0;
        if (hal->op_scope == OP_PJX_15_6118)
            oplus_firmware(hal->sysfs_root, hal->op_firmware);
        hal->op_test = (op_comparison_t){0};
        snprintf(hal->backend_name, sizeof(hal->backend_name), "%s",
                 hal->op_scope == OP_PJX_15_6118 ? "oplus:pjx110:monitor" : "oplus:pjx110:unmatched");
        return 0;
    }

    /* Priority 1: Manual node override */
    if (cfg->hal_override_enable) {
        char full[CP_MAX_PATH];
        if (cfg->hal_wired_node[0]) {
            join_sysfs_path(hal, cfg->hal_wired_node, full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->wired_node, sizeof(hal->wired_node), "%s", full);
                hal->wired_unit_ua = (strcmp(cfg->hal_wired_unit, "mA") != 0);
                hal->wired_hw_max_ma = cfg->max_ma_wired;
                hal->caps |= HAL_CAP_WIRED_CURR;
            }
        }
        if (cfg->hal_wireless_node[0]) {
            join_sysfs_path(hal, cfg->hal_wireless_node, full, sizeof(full));
            if (is_writable_node(full)) {
                snprintf(hal->wireless_node, sizeof(hal->wireless_node), "%s", full);
                hal->wireless_unit_ua = (strcmp(cfg->hal_wireless_unit, "mA") != 0);
                hal->wireless_hw_max_ma = cfg->max_ma_wireless;
                hal->caps |= HAL_CAP_WIRELESS_CURR;
            }
        }
        if (cfg->hal_stop_node[0]) {
            join_sysfs_path(hal, cfg->hal_stop_node, full, sizeof(full));
            if (is_writable_node(full)) {
                bool is_susp = (strstr(cfg->hal_stop_node, "input_suspend") != NULL);
                if (cfg->hal_stop_is_bypass && !is_susp) {
                    snprintf(hal->bypass_node, sizeof(hal->bypass_node), "%s", full);
                    snprintf(hal->bypass_on_val, sizeof(hal->bypass_on_val), "%s", cfg->hal_stop_on_val);
                    snprintf(hal->bypass_off_val, sizeof(hal->bypass_off_val), "%s", cfg->hal_stop_off_val);
                    hal->caps |= HAL_CAP_TRUE_BYPASS;
                } else {
                    snprintf(hal->stop_node, sizeof(hal->stop_node), "%s", full);
                    snprintf(hal->stop_on_val, sizeof(hal->stop_on_val), "%s", cfg->hal_stop_on_val);
                    snprintf(hal->stop_off_val, sizeof(hal->stop_off_val), "%s", cfg->hal_stop_off_val);
                    hal->stop_is_input_suspend = is_susp;
                    hal->caps |= is_susp ? HAL_CAP_INPUT_SUSPEND : HAL_CAP_CHARGE_DISABLE;
                }
            }
        }
        snprintf(hal->backend_name, sizeof(hal->backend_name),
                 (hal->caps != HAL_CAP_NONE) ? "override" : "override:readonly");
        hal->control_configured = hal->caps != HAL_CAP_NONE;
        return 0;
    }

    /* A partial profile grants only its own interfaces. Never extend its
     * write permissions with nodes discovered by name alone. */
    if (try_load_profile(hal)) {
        hal->control_configured = true;
        return 0;
    }

    /* Priority 3: Runtime auto-detection (Xiaomi MCA -> Generic power_supply) */
    probe_xiaomi_mca(hal);
    probe_generic_psy(hal);

    if (hal->caps == HAL_CAP_NONE) {
        snprintf(hal->backend_name, sizeof(hal->backend_name), "readonly");
    }

    /* Unmatched nodes remain visible for diagnostics only. */
    return 0;
}

bool hal_limit_writable(const cp_hal_t *hal, charge_src_t src) {
    return src == CHG_SRC_WIRED ? is_writable_node(hal->wired_node) :
           src == CHG_SRC_WIRELESS && is_writable_node(hal->wireless_node);
}

bool hal_has_writable_control(const cp_hal_t *hal) {
    if (!hal) return false;
    return hal->control_configured && hal->caps != HAL_CAP_NONE;
}

int hal_read_source(cp_hal_t *hal, sensor_snapshot_t *out) {
    if (!hal || !out) return -1;
    memset(out, 0, sizeof(*out));
    out->wired_readback = -1;
    out->wireless_readback = -1;
    snprintf(out->status, sizeof(out->status), "Unknown");
    snprintf(out->protocol, sizeof(out->protocol), "Unknown");

    char p[CP_MAX_PATH];
    long usb_online = 0, wls_online = 0;

    join_sysfs_path(hal, "/sys/class/power_supply/usb/online", p, sizeof(p));
    read_long_file(p, &usb_online);

    /* USB wins even if both inputs report online. */
    if (usb_online != 1) {
        join_sysfs_path(hal, "/sys/class/power_supply/wireless/online", p, sizeof(p));
        read_long_file(p, &wls_online);
    }

    join_sysfs_path(hal, "/sys/class/power_supply/battery/status", p, sizeof(p));
    read_text_file(p, out->status, sizeof(out->status));

    if (usb_online == 1) {
        out->src = CHG_SRC_WIRED;
    } else if (wls_online == 1) {
        out->src = CHG_SRC_WIRELESS;
    } else {
        long ac_online = 0;
        join_sysfs_path(hal, "/sys/class/power_supply/ac/online", p, sizeof(p));
        read_long_file(p, &ac_online);
        if (ac_online == 1) {
            out->src = CHG_SRC_WIRED;
        } else if (strcmp(out->status, "Charging") == 0) {
            out->src = CHG_SRC_WIRED;
        } else {
            out->src = CHG_SRC_NONE;
        }
    }

    return 0;
}

int hal_read_sensors(cp_hal_t *hal, sensor_snapshot_t *out) {
    if (hal_read_source(hal, out) != 0) return -1;
    return hal_finish_sample(hal, out);
}

static int battery_number(const cp_hal_t *hal, const char *path, long *value) {
    if (hal->op_scope!=OP_PJX_15_6118) return read_long_file(path,value);
    char text[32];
    if (read_text_file(path,text,sizeof(text)) || !*text || strlen(text)>4 ||
        text[strspn(text,"0123456789")]) return -1;
    *value=strtol(text,NULL,10);
    return 0;
}

/* Do not infer units or grant control from a plausible raw value. */
static const char *mca_observe(cp_hal_t *hal, const sensor_snapshot_t *s) {
    unsigned prior = hal->mca_matches;
    hal->mca_matches = 0;
    if (s->src != CHG_SRC_WIRED || strcmp(s->status, "Charging") ||
        !s->current_valid || s->charge_ma < 150) return "waiting";
    char path[CP_MAX_PATH], text[32];
    join_sysfs_path(hal, "/sys/class/power_supply/usb/online", path, sizeof(path));
    if (read_text_file(path, text, sizeof(text)) || strcmp(text, "1")) return "source";
    join_sysfs_path(hal, "/sys/class/power_supply/wireless/online", path, sizeof(path));
    if (read_text_file(path, text, sizeof(text)) || strcmp(text, "0")) return "source";

    unsigned paths = 0;
    limit_origin_t now = {0};
    for (int i = 0; wired_candidates[i]; ++i) {
        join_sysfs_path(hal, wired_candidates[i], path, sizeof(path));
        struct stat st;
        if (stat(path, &st)) {
            if (errno == ENOENT && i + 1 != hal->mca_path) continue;
            return "invalid";
        }
        if (!S_ISREG(st.st_mode) || read_text_file(path, text, sizeof(text)) ||
            !*text || strlen(text) > 8 || text[strspn(text, "0123456789")]) return "invalid";
        long raw = strtol(text, NULL, 10);
        if (raw != s->wired_readback) return "conflict";
        if (raw < 100000 || raw > 22000000) return "range";
        paths |= 1u << i;
        if (i + 1 == hal->mca_path) {
            if (!(st.st_mode & 0222)) return "invalid";
            now = (limit_origin_t){st.st_dev, st.st_ino, raw};
        }
    }
    if (paths != hal->mca_paths || now.dev != hal->mca_last.dev ||
        now.ino != hal->mca_last.ino || now.raw != hal->mca_last.raw) prior = 0;
    hal->mca_paths = paths;
    hal->mca_last = now;
    hal->mca_matches = prior < 3 ? prior + 1 : 3;
    return hal->mca_matches == 3 ? "consistent" : "sampling";
}

int hal_finish_sample(cp_hal_t *hal, sensor_snapshot_t *out) {
    if (!hal || !out) return -1;
    char p[CP_MAX_PATH];
    /* Temperature (deci-Celsius) */
    long temp_raw = 0;
    join_sysfs_path(hal, "/sys/class/power_supply/battery/temp", p, sizeof(p));
    if (battery_number(hal,p, &temp_raw) != 0 || temp_raw < 0 || temp_raw > 850) {
        hal->mca_matches = 0;
        out->valid = false;
        return -1;
    }
    out->temp_deci_c = (int)temp_raw;

    /* Capacity (SOC) */
    long soc_raw = 50;
    join_sysfs_path(hal, "/sys/class/power_supply/battery/capacity", p, sizeof(p));
    int soc_rc = battery_number(hal,p, &soc_raw);
    if (hal->op_scope == OP_PJX_15_6118 && (soc_rc || soc_raw < 0 || soc_raw > 100))
        return -1; /* Never validate the charge counter against a fallback SOC. */
    if (soc_raw < 0) soc_raw = 0;
    if (soc_raw > 100) soc_raw = 100;
    out->soc = (int)soc_raw;

    /* Voltage (normalize uV -> mV) */
    long volt_raw = 0;
    join_sysfs_path(hal, "/sys/class/power_supply/battery/voltage_now", p, sizeof(p));
    if (read_long_file(p, &volt_raw) == 0 && volt_raw > 0) {
        out->voltage_mv = (volt_raw > 100000) ? (int)(volt_raw / 1000) : (int)volt_raw;
    }

    /* Linux power_supply ABI: current_now is in uA. Normalize to mA and apply polarity. */
    long curr_raw = 0;
    join_sysfs_path(hal, "/sys/class/power_supply/battery/current_now", p, sizeof(p));
    if (hal->op_scope != OP_NONE) {
        oplus_sample(hal->sysfs_root, hal->op_scope == OP_PJX_15_6118,
                     out->src == CHG_SRC_WIRED, &out->op, &out->raw_current);
        if (out->voltage_mv < 1000 || out->voltage_mv > 20000) out->voltage_mv = 0;
    } else if (read_long_file(p, &curr_raw) == 0) {
        out->current_valid = true;
        out->raw_current = curr_raw;
        int mag_ma = (int)labs(curr_raw / 1000);

        /* Auto-learn sign when Charging with noticeable current */
        if (strcmp(out->status, "Charging") == 0 && mag_ma >= 150) {
            if (hal->current_sign_hint == 0) {
                hal->current_sign_hint = (curr_raw < 0) ? -1 : 1;
            }
        }
        if (hal->current_sign_hint == -1) {
            out->charge_ma = (curr_raw <= 0) ? mag_ma : -mag_ma;
        } else if (hal->current_sign_hint == 1) {
            out->charge_ma = (curr_raw >= 0) ? mag_ma : -mag_ma;
        } else {
            /* Before sign is known: treat Charging as positive magnitude */
            out->charge_ma = (strcmp(out->status, "Charging") == 0) ? mag_ma : -mag_ma;
        }
    }

    if (out->voltage_mv > 0) {
        out->power_mw = (int)(((long long)out->voltage_mv * (long long)out->charge_ma) / 1000LL);
    }

    /* Best-effort protocol read */
    if (out->src == CHG_SRC_WIRED) {
        char proto[32] = "";
        join_sysfs_path(hal, "/sys/class/power_supply/usb/real_type", p, sizeof(p));
        if (read_text_file(p, proto, sizeof(proto)) != 0 || proto[0] == '\0') {
            join_sysfs_path(hal, "/sys/class/power_supply/usb/type", p, sizeof(p));
            read_text_file(p, proto, sizeof(proto));
        }
        if (proto[0]) snprintf(out->protocol, sizeof(out->protocol), "%s", proto);
        else snprintf(out->protocol, sizeof(out->protocol), "USB");
    } else if (out->src == CHG_SRC_WIRELESS) {
        snprintf(out->protocol, sizeof(out->protocol), "Wireless");
    } else {
        snprintf(out->protocol, sizeof(out->protocol), "None");
    }

    if (out->src == CHG_SRC_WIRED && hal->wired_node[0]) {
        long rb = 0;
        if (read_long_file(hal->wired_node, &rb) == 0) out->wired_readback = rb;
    }
    if (out->src == CHG_SRC_WIRELESS && hal->wireless_node[0]) {
        long rb = 0;
        if (read_long_file(hal->wireless_node, &rb) == 0) out->wireless_readback = rb;
    }

    if (hal->mca_path) out->mca_check = mca_observe(hal, out);
    out->valid = true;
    return 0;
}

/* These markers are warnings, never authority to replay a switch command. */
static bool boot_id(const cp_hal_t *h, char *id);
static void switch_path(const cp_hal_t *h, bool stop, char *out) {
    snprintf(out, CP_MAX_PATH+64, "%s/runtime/switch-%s.guard", h->moddir, stop ? "stop" : "bypass");
}

typedef struct {
    char magic[8], boot[37], node[CP_MAX_PATH], off[32];
    uint64_t dev, ino;
    uint32_t stop, check;
} switch_guard_t;

/* Detect accidental damage only. Neither record grants node access. */
static uint32_t record_check(const void *data, size_t size) {
    const unsigned char *bytes = data;
    uint32_t sum = 0;
    for (size_t i=0; i<size; ++i) sum = sum*31u + bytes[i];
    return sum;
}

#ifdef CP_LIMIT_TEST
extern ssize_t record_write(int fd, const void *data, size_t size);
#else
#define record_write write
#endif

static bool save_record(const char *path, const void *data, size_t size) {
    char tmp[CP_MAX_PATH+80];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = record_write(fd, data, size) == (ssize_t)size && !fsync(fd);
    if (close(fd) || !ok || rename(tmp, path)) { unlink(tmp); return false; }
    return true;
}

static bool mark_switch(cp_hal_t *h, bool stop) {
    switch_guard_t g = {.magic="CPSW1", .stop=stop};
    if (!boot_id(h, g.boot)) { h->boot_unavailable = true; return false; }
    const char *node = stop ? h->stop_node : h->bypass_node;
    if (*node) {
        struct stat st;
        if (stat(node, &st) || !S_ISREG(st.st_mode)) return false;
        limit_origin_t *id = stop ? &h->stop_identity : &h->bypass_identity;
        *id = (limit_origin_t){.dev=st.st_dev, .ino=st.st_ino};
        g.dev = st.st_dev;
        g.ino = st.st_ino;
        snprintf(g.node, sizeof(g.node), "%s", node);
        snprintf(g.off, sizeof(g.off), "%s", stop ? h->stop_off_val : h->bypass_off_val);
    }
    g.check = record_check(&g, offsetof(switch_guard_t, check));
    char path[CP_MAX_PATH+64];
    switch_path(h, stop, path);
    return save_record(path, &g, sizeof(g));
}

static void clear_switch(cp_hal_t *h, bool stop) {
    char path[CP_MAX_PATH+64];
    switch_path(h, stop, path);
    if (unlink(path) && errno != ENOENT) {
        h->switch_pending |= stop ? 1u : 2u;
        h->restore_pending = false;
    }
}

static bool switch_unresolved(const cp_hal_t *h, bool stop) {
    char path[CP_MAX_PATH+64], boot[37];
    switch_path(h, stop, path);
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno != ENOENT;
    struct stat st;
    switch_guard_t g;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
              !(st.st_mode & 0077) && st.st_size == sizeof(g) && read(fd, &g, sizeof(g)) == sizeof(g);
    close(fd);
    if (!ok || g.check != record_check(&g, offsetof(switch_guard_t, check)) || memcmp(g.magic, "CPSW1\0\0", 8) ||
        g.stop != (unsigned)stop || !boot_id(h, boot)) return true;
    if (memcmp(boot, g.boot, sizeof(boot))) return unlink(path) != 0;

    /* Binder commands have no trustworthy readback. A different profile,
     * replacement inode or changed polarity also cannot confirm release. */
    const char *node = stop ? h->stop_node : h->bypass_node;
    const char *off = stop ? h->stop_off_val : h->bypass_off_val;
    const char *on = stop ? h->stop_on_val : h->bypass_on_val;
    if (!hal_has_writable_control(h) || !*node || !*off || !strcmp(on, off) ||
        strncmp(node, g.node, sizeof(g.node)) || strncmp(off, g.off, sizeof(g.off))) return true;
    fd = open(node, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return true;
    char value[64];
    ssize_t n = -1;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_dev == g.dev && st.st_ino == g.ino)
        n = read(fd, value, sizeof(value)-1);
    close(fd);
    if (n <= 0 || n == sizeof(value)-1 || memchr(value, 0, n)) return true;
    value[n] = 0;
    trim_str(value);
    return strcmp(value, off) || unlink(path);
}

#ifdef CP_LIMIT_TEST
extern void limit_test_point(int phase);
#else
#define limit_test_point(phase) ((void)0)
#endif

static bool same_node(const limit_origin_t *origin, const struct stat *st) {
    return origin->dev == st->st_dev && origin->ino == st->st_ino;
}

static int read_control(const char *path, struct stat *st, char buf[64]) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    ssize_t n = -1;
    if (!fstat(fd, st) && S_ISREG(st->st_mode)) n = read(fd, buf, 63);
    close(fd);
    if (n <= 0 || n == 63 || memchr(buf, 0, n)) return -1;
    buf[n] = 0;
    trim_str(buf);
    return *buf ? 0 : -1;
}

static int read_limit(const char *path, struct stat *st, long *value) {
    char buf[64];
    if (read_control(path, st, buf)) return -1;
    char *end;
    errno = 0;
    long v = strtol(buf, &end, 10);
    if (errno || end == buf || *end || v < 0) return -1;
    *value = v;
    return 0;
}

/* Check the writer before any change. Only mock files need truncation. */
static int store_control(const char *path, const limit_origin_t *id, const char *value, bool mock) {
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    size_t len = strlen(value);
    bool ok = len && !fstat(fd, &st) && S_ISREG(st.st_mode) && same_node(id, &st) &&
              (st.st_mode & 0222) && (!mock || !ftruncate(fd, 0)) && write(fd, value, len) == (ssize_t)len;
    return close(fd) == 0 && ok ? 0 : -1;
}

/* A successful store may precede the driver update. Only wait on the old
 * value or a missing sample, never rewrite or outwait another writer. */
static bool confirm_control(const char *path, const limit_origin_t *id, const char *want, const char *old) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt) usleep(20000);
        limit_test_point(4 + attempt);
        struct stat st;
        char value[64];
        if (read_control(path, &st, value)) continue;
        if (!same_node(id, &st)) return false;
        if (!strcmp(value, want)) return true;
        if (strcmp(value, old)) return false;
    }
    return false;
}

static int apply_switch(cp_hal_t *h, bool stop, bool enable, double now_s) {
    bool *applied = stop ? &h->applied_stop : &h->applied_bypass;
    const char **result = stop ? &h->stop_result : &h->bypass_result;
    const char *path = stop ? h->stop_node : h->bypass_node;
    const char *on = stop ? h->stop_on_val : h->bypass_on_val;
    const char *off = stop ? h->stop_off_val : h->bypass_off_val;
    limit_origin_t *id = stop ? &h->stop_identity : &h->bypass_identity;
    bool binder = stop ? h->use_micharge_stop : h->use_micharge_bypass;
    bool retrigger = !stop && enable && *applied && binder && now_s - h->last_bypass_assert_s >= 90.0;
    if (!*path && !binder) return 0;
    if (*applied == enable && !retrigger) {
        if (!enable || !*path || confirm_control(path, id, on, off)) return 0;
        goto uncertain;
    }
    *result = enable ? "enable_failed" : "disable_failed";
    if (enable && !retrigger && !mark_switch(h, stop)) return -1;
    if (*path) {
        struct stat st;
        char before[64];
        if (stat(path, &st) || !S_ISREG(st.st_mode)) return -1;
        /* An existing system stop/bypass is not ours to undo. Only transition
         * from the known opposite value on the originally marked node. */
        if (!*on || !*off || !strcmp(on, off) || read_control(path, &st, before) ||
            !same_node(id, &st) || strcmp(before, enable ? off : on)) {
            *result = "blocked";
            goto uncertain;
        }
        const char *value = enable ? on : off;
        if (store_control(path, id, value, h->sysfs_root[0])) return -1;
        *result = enable ? "enable_ok" : "disable_ok";
        if (!confirm_control(path, id, value, enable ? off : on)) goto uncertain;
    } else {
        if (invoke_micharge(h, stop ? 42 : 41, enable ? 1 : 0)) return -1;
        *result = enable ? "enable_ok" : "disable_ok";
    }
    *applied = enable;
    if (!stop) h->last_bypass_assert_s = enable ? now_s : -1000.0;
    h->touched_hardware = true;
    if (!enable) clear_switch(h, stop);
    return h->switch_pending ? -1 : 0;
uncertain:
    h->switch_pending |= stop ? 1u : 2u;
    h->restore_pending = false; /* guard takes precedence over automatic retries */
    return -1;
}

static int apply_bypass_state(cp_hal_t *h, bool enable, double now_s) {
    return apply_switch(h, false, enable, now_s);
}

static int apply_stop_state(cp_hal_t *h, bool stop) {
    return apply_switch(h, true, stop, 0);
}

static int store_limit(const char *path, const limit_origin_t *id, long raw, bool mock) {
    char buf[48];
    snprintf(buf, sizeof(buf), "%ld", raw);
    return store_control(path, id, buf, mock);
}

static bool confirm_limit(const char *path, const limit_origin_t *id, long raw, long initial) {
    char want[48], old[48];
    snprintf(want, sizeof(want), "%ld", raw);
    snprintf(old, sizeof(old), "%ld", initial);
    return confirm_control(path, id, want, old);
}

/* Private, same-boot records. Never use a path from disk as a write target. */
typedef struct {
    char magic[8], boot[37], path[CP_MAX_PATH];
    uint64_t dev, ino;
    int64_t baseline;
    int32_t target_ma, scale;
    uint32_t check;
} limit_record_t;

static void lease_path(const cp_hal_t *h, bool wired, char *out) {
    snprintf(out, CP_MAX_PATH + 64, "%s/runtime/limit-%s.lease", h->moddir,
             wired ? "wired" : "wireless");
}

static bool boot_id(const cp_hal_t *h, char *id) {
    char path[CP_MAX_PATH + 64], buf[64];
    snprintf(path, sizeof(path), "%s/proc/sys/kernel/random/boot_id", h->sysfs_root);
    if (cp_read_node_line(path, buf, sizeof(buf))) return false;
    trim_str(buf);
    if (strlen(buf) != 36) return false;
    for (int i = 0; i < 36; ++i) {
        bool separator = i == 8 || i == 13 || i == 18 || i == 23;
        if (separator ? buf[i] != '-' : !isxdigit((unsigned char)buf[i])) return false;
        buf[i] = (char)tolower((unsigned char)buf[i]);
    }
    memcpy(id, buf, 37);
    return true;
}

/* A staged request is never proof of ownership. Keep the last acknowledged
 * limit until the new store is confirmed, then commit by atomic rename. */
static void stage_path(const cp_hal_t *h, bool wired, char *out) {
    lease_path(h, wired, out);
    strcat(out, ".pending");
}

static bool stage_limit(cp_hal_t *h, bool wired, const limit_origin_t *origin, int target) {
    limit_record_t r = {.magic="CPLIM1", .dev=origin->dev, .ino=origin->ino,
                        .baseline=origin->raw, .target_ma=target,
                        .scale=(wired ? h->wired_unit_ua : h->wireless_unit_ua) ? 1000 : 1};
    if (!boot_id(h, r.boot)) { h->boot_unavailable = true; return false; }
    snprintf(r.path, sizeof(r.path), "%s", wired ? h->wired_node : h->wireless_node);
    r.check = record_check(&r, offsetof(limit_record_t, check));
    char path[CP_MAX_PATH+64];
    stage_path(h, wired, path);
    return save_record(path, &r, sizeof(r));
}

static bool forget_limit(const cp_hal_t *h, bool wired) {
    char path[CP_MAX_PATH+64];
    lease_path(h, wired, path);
    return !unlink(path) || errno == ENOENT;
}

static bool clear_stage(const cp_hal_t *h, bool wired) {
    char path[CP_MAX_PATH+64];
    stage_path(h, wired, path);
    return !unlink(path) || errno == ENOENT;
}

void hal_acknowledge_yield(cp_hal_t *h) {
    if (h->op_scope != OP_NONE || !h->restore_yielded || h->restore_pending ||
        h->lease_blocked || h->switch_pending) return;
    if (clear_stage(h, true) && clear_stage(h, false)) h->restore_yielded = h->limit_unconfirmed = false;
}

enum record_state { RECORD_MISSING, RECORD_VALID, RECORD_INVALID };

static enum record_state read_record(const char *path, limit_record_t *r) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? RECORD_MISSING : RECORD_INVALID;
    struct stat st;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
              !(st.st_mode & 0077) && st.st_size == sizeof(*r) && read(fd, r, sizeof(*r)) == sizeof(*r);
    close(fd);
    if (!ok || r->check != record_check(r, offsetof(limit_record_t, check)) ||
        memcmp(r->magic, "CPLIM1\0", 8)) return RECORD_INVALID;
    return RECORD_VALID;
}

static bool record_matches(const cp_hal_t *h, bool wired, const char *path, int target) {
    limit_record_t r;
    enum record_state state = read_record(path, &r);
    if (target < 0) return state == RECORD_MISSING;
    if (state != RECORD_VALID) return false;
    char boot[37];
    const limit_origin_t *id = wired ? &h->wired_origin : &h->wireless_origin;
    const char *node = wired ? h->wired_node : h->wireless_node;
    int scale = (wired ? h->wired_unit_ua : h->wireless_unit_ua) ? 1000 : 1;
    return boot_id(h, boot) && !memcmp(r.boot, boot, sizeof(boot)) &&
           !strncmp(r.path, node, sizeof(r.path)) && r.scale == scale && r.target_ma == target &&
           r.dev == id->dev && r.ino == id->ino && r.baseline == id->raw;
}

/* Never replace a live warning or use a different lease as restore authority. */
static bool journal_matches(const cp_hal_t *h, bool wired) {
    char path[CP_MAX_PATH+64];
    struct stat st;
    stage_path(h, wired, path);
    if (!lstat(path, &st) || errno != ENOENT) return false;
    lease_path(h, wired, path);
    return record_matches(h, wired, path, wired ? h->applied_wired_ma : h->applied_wireless_ma);
}

/* Check the warning first. Only an absent or expired warning permits loading a lease. */
static bool load_limit(cp_hal_t *h, bool wired, bool *pending) {
    bool stage = pending != NULL;
    char path[CP_MAX_PATH+64], boot[37];
    if (stage) stage_path(h, wired, path);
    else lease_path(h, wired, path);
    limit_record_t r;
    enum record_state state = read_record(path, &r);
    if (state == RECORD_MISSING) return true;
    if (state != RECORD_VALID || !boot_id(h, boot)) return false;
    if (memcmp(r.boot, boot, sizeof(boot))) {
        /* A reboot invalidates the old node identity. Do not replay it. */
        return stage ? clear_stage(h, wired) : forget_limit(h, wired);
    }
    if (stage) {
        /* A delayed store can still read as the old target. A pending record
         * invalidates any earlier lease, even if that target still matches. */
        *pending = true;
        h->restore_yielded = true;
        return forget_limit(h, wired);
    }
    const char *node = wired ? h->wired_node : h->wireless_node;
    int scale = (wired ? h->wired_unit_ua : h->wireless_unit_ua) ? 1000 : 1;
    if (!hal_has_writable_control(h) || !*node || strncmp(node, r.path, sizeof(r.path)) ||
        r.scale != scale || r.baseline <= 0 || r.baseline > LONG_MAX ||
        r.target_ma <= 0 || r.target_ma > 25000) return false;
    limit_origin_t *origin = wired ? &h->wired_origin : &h->wireless_origin;
    *origin = (limit_origin_t){.dev=r.dev, .ino=r.ino, .raw=r.baseline};
    if (wired) h->applied_wired_ma = r.target_ma;
    else h->applied_wireless_ma = r.target_ma;
    h->restore_pending = h->touched_hardware = true;
    return true;
}

void hal_load_limits(cp_hal_t *h) {
    if (h->op_scope != OP_NONE) return;
    char boot[37];
    h->boot_unavailable = hal_has_writable_control(h) && !boot_id(h, boot);
    h->switch_pending = (switch_unresolved(h, true) ? 1u : 0u) |
                        (switch_unresolved(h, false) ? 2u : 0u);
    if (h->switch_pending) return;
    h->lease_blocked = false;
    for (int i = 0; i < 2; ++i) {
        bool wired = i == 0;
        bool pending = false;
        if (!load_limit(h, wired, &pending) || (!pending && !load_limit(h, wired, NULL)))
            h->lease_blocked = true;
    }
}

#ifdef CP_TIDE_FIXTURE
/* The isolated daemon can resume one same-boot lease without first restoring
 * its higher baseline. Never adopt a replaced node or an ambiguous journal. */
bool hal_fixture_resume(cp_hal_t *h, charge_src_t src) {
    bool wired = src == CHG_SRC_WIRED;
    int applied = wired ? h->applied_wired_ma : h->applied_wireless_ma;
    if (!h->restore_pending || h->restore_yielded || h->lease_blocked || h->switch_pending ||
        h->boot_unavailable || applied <= 0 || (wired ? h->applied_wireless_ma : h->applied_wired_ma) >= 0 ||
        !journal_matches(h, wired)) return false;
    const limit_origin_t *origin = wired ? &h->wired_origin : &h->wireless_origin;
    struct stat st;
    long raw, scale = (wired ? h->wired_unit_ua : h->wireless_unit_ua) ? 1000 : 1;
    if (read_limit(wired ? h->wired_node : h->wireless_node, &st, &raw) ||
        !same_node(origin, &st) || raw != applied*scale) return false;
    h->restore_pending = false;
    return true;
}
#endif

/* Two names for a single control cannot own separate baselines or units. */
static bool shared_limit_node(const cp_hal_t *h, bool wired, const struct stat *st) {
    const char *other = wired ? h->wireless_node : h->wired_node;
    struct stat peer;
    return *other && !stat(other, &peer) && peer.st_dev == st->st_dev && peer.st_ino == st->st_ino;
}

static int write_current_limit(cp_hal_t *hal, const sensor_snapshot_t *sens, int target_ma, bool reduce_only) {
    if (target_ma <= 0 || !sens || sens->src == CHG_SRC_NONE) return 0;
    bool wired = sens->src == CHG_SRC_WIRED;
    const char *path = wired ? hal->wired_node : hal->wireless_node;
    if (!*path) return 0;
    int *applied = wired ? &hal->applied_wired_ma : &hal->applied_wireless_ma;
    limit_origin_t *origin = wired ? &hal->wired_origin : &hal->wireless_origin;
    hal->limit_command = "blocked";
    if (target_ma > 25000) return -1;
    struct stat st;
    long initial;
    long scale = (wired ? hal->wired_unit_ua : hal->wireless_unit_ua) ? 1000 : 1;
    long raw = target_ma * scale;
    if (read_limit(path, &st, &initial)) return -1;
    if (shared_limit_node(hal, wired, &st)) {
        hal->lease_blocked = true;
        return -1;
    }
    if (*applied < 0) {
        if (initial == 0) return -1;
        *origin = (limit_origin_t){.dev=st.st_dev, .ino=st.st_ino, .raw=initial};
    } else if (!same_node(origin, &st) || initial != *applied * scale) {
        hal->restore_yielded = true;
        *applied = -1;
        if (!forget_limit(hal, wired)) hal->lease_blocked = true;
        return -1;
    }
    if (reduce_only && initial < raw) {
        hal->limit_command = "retained";
        return 0;
    }
    if (initial == raw) {
        hal->limit_command = "unchanged";
        hal->limit_confirmed = true;
        return 0;
    }

    char path_record[CP_MAX_PATH+64], stage[CP_MAX_PATH+64];
    lease_path(hal, wired, path_record);
    stage_path(hal, wired, stage);
    if (!journal_matches(hal, wired)) {
        hal->lease_blocked = true;
        return -1;
    }
    if (!stage_limit(hal, wired, origin, target_ma)) return -1;
    limit_test_point(1);
    if (!record_matches(hal, wired, stage, target_ma)) {
        hal->lease_blocked = true;
        return -1;
    }
    /* The journal write may have taken time. Recheck ownership before storing. */
    long check;
    bool readable = !read_limit(path, &st, &check);
    if (readable && (!same_node(origin, &st) || check != initial)) {
        /* Leave the warning intact: a later match cannot undo observed takeover. */
        hal->restore_yielded = true;
        *applied = -1;
        if (!forget_limit(hal, wired)) hal->lease_blocked = true;
        return -1;
    }
    if (readable) hal->limit_command = "failed";
    if (!readable || store_limit(path, origin, raw, hal->sysfs_root[0] != 0)) {
        if (unlink(stage)) hal->lease_blocked = true;
        return -1;
    }
    limit_test_point(2);
    hal->limit_command = "sent";
    if (!confirm_limit(path, origin, raw, initial)) {
        /* Neither the staged request nor the prior target can authorize a restore. */
        hal->limit_unconfirmed = hal->restore_yielded = true;
        *applied = -1;
        if (!forget_limit(hal, wired)) hal->lease_blocked = true;
        return -1;
    }
    hal->limit_confirmed = true;
    *applied = target_ma;
    hal->touched_hardware = true;
    if (!record_matches(hal, wired, stage, target_ma) || rename(stage, path_record)) {
        *applied = -1;
        forget_limit(hal, wired);
        hal->lease_blocked = true;
        return -1;
    }
    limit_test_point(3);
    return 0;
}

static int apply_current_limit(cp_hal_t *hal, const sensor_snapshot_t *sens, int target_ma, bool reduce_only) {
    int rc = write_current_limit(hal, sens, target_ma, reduce_only);
    hal->limit_write_failed = rc != 0;
    return rc;
}

int hal_apply_decision(cp_hal_t *hal, const cp_config_t *cfg, const sensor_snapshot_t *sens,
                       const engine_decision_t *dec, double now_s, bool effective_dry_run) {
    (void)cfg;
    if (!hal || !sens || !dec) return -1;
    hal->limit_write_failed = false;
    hal->limit_confirmed = false;
    hal->limit_command = NULL;
    if (hal->op_scope!=OP_NONE) {
        if (hal->op_scope==OP_PJX_15_6118 && !effective_dry_run)
            op_control_apply(hal,cfg,sens,dec);
        return 0;
    }
    if (effective_dry_run || hal->boot_unavailable || hal->switch_pending || !hal_has_writable_control(hal)) return 0;

    if (sens->src == CHG_SRC_NONE || dec->state == ARB_UNPLUGGED) {
        /* Retry a failed release on subsequent disconnected samples. */
        hal_restore_defaults(hal, false);
        return 0;
    }

    if (hal->restore_pending || hal->restore_yielded || hal->lease_blocked) return -1;
    int rc = 0;

    /* Tighten first: an uncertain bypass release must not skip thermal
     * protection, and a protective floor must never lift a tighter cap. */
    bool hard = dec->state == ARB_HARD_CUTOFF;
    if (hard || dec->want_charge_stop) {
        if (dec->target_ma > 0) rc |= apply_current_limit(hal, sens, dec->target_ma, true);
        if (hal->boot_unavailable) return -1;
        if (hal->applied_bypass) rc |= apply_bypass_state(hal, false, now_s);
        if (hal->switch_pending) return -1;
        if (dec->want_charge_stop) rc |= apply_stop_state(hal, true);
        return rc;
    }
    if (hal->applied_stop) {
        if (hal->applied_bypass && apply_bypass_state(hal, false, now_s)) return -1;
        if (apply_stop_state(hal, false)) return -1;
    }

    /* 2. Manage bypass state */
    if (dec->want_bypass && sens->src == CHG_SRC_WIRED) {
        rc |= apply_bypass_state(hal, true, now_s);
        if (hal->boot_unavailable || hal->switch_pending) return -1;
        /* For pseudo-bypass (or protective ceiling), also enforce bypass current limit */
        if (dec->target_ma > 0) {
            rc |= apply_current_limit(hal, sens, dec->target_ma, false);
        }
        return rc;
    }
    if (hal->applied_bypass && apply_bypass_state(hal, false, now_s) != 0) {
        if (hal->switch_pending) return -1;
        /* Do not raise the wired limit until the bypass release succeeds.
         * Still apply a lower cap or an independent wireless limit. */
        if (dec->target_ma > 0)
            apply_current_limit(hal, sens, dec->target_ma, sens->src == CHG_SRC_WIRED);
        return -1;
    }

    /* 3. Apply wired/wireless current limit */
    if (dec->target_ma > 0) {
#ifdef CP_TIDE_FIXTURE
        bool cold = (sens->src == CHG_SRC_WIRED ? hal->applied_wired_ma : hal->applied_wireless_ma) < 0;
        rc |= apply_current_limit(hal, sens, dec->target_ma, cold);
#else
        rc |= apply_current_limit(hal, sens, dec->target_ma, false);
#endif
    }
    return rc;
}

static void release_limit(cp_hal_t *hal, bool wired) {
    int *applied = wired ? &hal->applied_wired_ma : &hal->applied_wireless_ma;
    if (*applied < 0) return;
    if (!journal_matches(hal, wired)) {
        hal->lease_blocked = true;
        return;
    }
    const char *path = wired ? hal->wired_node : hal->wireless_node;
    const limit_origin_t *origin = wired ? &hal->wired_origin : &hal->wireless_origin;
    long expected = (long)*applied * ((wired ? hal->wired_unit_ua : hal->wireless_unit_ua) ? 1000 : 1);
    struct stat st;
    long current;
    if (read_limit(path, &st, &current)) return;
    if (shared_limit_node(hal, wired, &st)) {
        hal->lease_blocked = true;
        return;
    }
    bool yielded = !same_node(origin, &st) || (current != expected && current != origin->raw);
    if (yielded) {
        /* A different writer or a replaced node wins. Never replay our old baseline. */
        hal->restore_yielded = true;
    } else if (current != origin->raw) {
        /* Withdraw restore authority before the store, not after its readback.
         * A crash in the confirmation window must leave only a warning. */
        char lease[CP_MAX_PATH+64], stage[CP_MAX_PATH+64];
        lease_path(hal, wired, lease);
        stage_path(hal, wired, stage);
        if (rename(lease, stage)) return;
        limit_test_point(8);
        if (!record_matches(hal, wired, stage, *applied)) {
            hal->lease_blocked = true;
            return;
        }
        bool readable = !read_limit(path, &st, &current);
        if (readable && (!same_node(origin, &st) || current != expected)) {
            *applied = -1;
            hal->restore_yielded = true;
            return;
        }
        if (!readable || store_limit(path, origin, origin->raw, hal->sysfs_root[0] != 0)) {
            if (rename(stage, lease)) hal->lease_blocked = true;
            return;
        }
        if (!confirm_limit(path, origin, origin->raw, current)) {
            hal->limit_unconfirmed = hal->restore_yielded = true;
            *applied = -1;
            return;
        }
    }
    *applied = -1;
    if ((!yielded && !clear_stage(hal, wired)) || !forget_limit(hal, wired)) hal->lease_blocked = true;
}

void hal_restore_defaults(cp_hal_t *hal, bool effective_dry_run) {
    if (hal && hal->op_scope!=OP_NONE) {
        if (!effective_dry_run) op_control_release(hal);
        return;
    }
    if (!hal || effective_dry_run || hal->switch_pending || !hal_has_writable_control(hal)) return;
    if (!hal->touched_hardware && !hal->applied_bypass && !hal->applied_stop) return;

    if (hal->applied_bypass) apply_bypass_state(hal, false, 0.0);
    if (hal->switch_pending) return;
    if (!hal->applied_bypass && hal->applied_stop) apply_stop_state(hal, false);
    if (hal->switch_pending) return;
    if (!hal->applied_bypass && !hal->applied_stop) release_limit(hal, true);
    if (!hal->applied_stop) release_limit(hal, false);
    hal->restore_pending = hal->applied_bypass || hal->applied_stop ||
                           hal->applied_wired_ma >= 0 || hal->applied_wireless_ma >= 0;
    hal->touched_hardware = hal->restore_pending;
}
