#include "hal.h"
#include "exec_util.h"
#include "node_io.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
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

static int write_text_file(const char *path, const char *val) {
    if (!path || !*path || !val) return -1;
    int fd = open(path, O_WRONLY | O_TRUNC);
    if (fd < 0 && (errno == EINVAL || errno == EOPNOTSUPP)) {
        fd = open(path, O_WRONLY);
    }
    if (fd < 0) return -1;
    size_t len = strlen(val);
    ssize_t wr = write(fd, val, len);
    close(fd);
    return (wr == (ssize_t)len) ? 0 : -1;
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

static void record_orig_baselines(cp_hal_t *hal) {
    long v = 0;
    if (hal->wired_node[0]) {
        int def_ma = (hal->wired_hw_max_ma > 0) ? hal->wired_hw_max_ma : 12000;
        long def_raw = hal->wired_unit_ua ? ((long)def_ma * 1000L) : (long)def_ma;
        int min_sane_ma = (def_ma / 2 > 3000) ? (def_ma / 2) : 3000;
        long min_sane_raw = hal->wired_unit_ua ? ((long)min_sane_ma * 1000L) : (long)min_sane_ma;
        if (read_long_file(hal->wired_node, &v) == 0 && v >= min_sane_raw) {
            hal->orig_wired_raw = v;
        } else {
            hal->orig_wired_raw = def_raw;
        }
        hal->has_orig_wired = true;
    }

    if (hal->wireless_node[0]) {
        int def_ma = (hal->wireless_hw_max_ma > 0) ? hal->wireless_hw_max_ma : 5000;
        long def_raw = hal->wireless_unit_ua ? ((long)def_ma * 1000L) : (long)def_ma;
        int min_sane_ma = (def_ma / 2 > 1500) ? (def_ma / 2) : 1500;
        long min_sane_raw = hal->wireless_unit_ua ? ((long)min_sane_ma * 1000L) : (long)min_sane_ma;
        if (read_long_file(hal->wireless_node, &v) == 0 && v >= min_sane_raw) {
            hal->orig_wireless_raw = v;
        } else {
            hal->orig_wireless_raw = def_raw;
        }
        hal->has_orig_wireless = true;
    }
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

static void probe_xiaomi_mca(cp_hal_t *hal) {
    static const char *const wired_candidates[] = {
        "/sys/devices/platform/soc/soc:mca_charger_thermal/wired_chg_curr",
        "/sys/class/xm_power/charger/charger_thermal/wired_chg_curr",
        NULL
    };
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

    /* Reset probed fields while preserving identity and applied tracking */
    hal->bypass_result = NULL;
    hal->caps = HAL_CAP_NONE;
    hal->control_configured = false;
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
    hal->has_orig_wired = false;
    hal->has_orig_wireless = false;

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
        record_orig_baselines(hal);
        return 0;
    }

    /* A partial profile grants only its own interfaces. Never extend its
     * write permissions with nodes discovered by name alone. */
    if (try_load_profile(hal)) {
        hal->control_configured = true;
        record_orig_baselines(hal);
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

int hal_finish_sample(cp_hal_t *hal, sensor_snapshot_t *out) {
    if (!hal || !out) return -1;
    char p[CP_MAX_PATH];
    /* Temperature (deci-Celsius) */
    long temp_raw = 0;
    join_sysfs_path(hal, "/sys/class/power_supply/battery/temp", p, sizeof(p));
    if (battery_number(hal,p, &temp_raw) != 0 || temp_raw < 0 || temp_raw > 850) {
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

    out->valid = true;
    return 0;
}

static int apply_bypass_state(cp_hal_t *hal, bool enable, double now_s) {
    bool retrigger = (enable && hal->applied_bypass && hal->use_micharge_bypass &&
                      (now_s - hal->last_bypass_assert_s) >= 90.0);
    if (hal->applied_bypass == enable && !retrigger) return 0;
    int rc = 0;
    if (hal->bypass_node[0]) {
        rc = write_text_file(hal->bypass_node, enable ? hal->bypass_on_val : hal->bypass_off_val);
    } else if (hal->use_micharge_bypass) {
        rc = invoke_micharge(hal, 41, enable ? 1 : 0);
    } else {
        return 0;
    }
    hal->bypass_result = enable ? (rc == 0 ? "enable_ok" : "enable_failed")
                                : (rc == 0 ? "disable_ok" : "disable_failed");
    if (rc == 0) {
        hal->applied_bypass = enable;
        hal->last_bypass_assert_s = enable ? now_s : -1000.0;
        hal->touched_hardware = true;
    }
    return rc;
}

static int apply_stop_state(cp_hal_t *hal, bool stop) {
    if (hal->applied_stop == stop) return 0;
    int rc = 0;
    if (hal->stop_node[0]) {
        rc = write_text_file(hal->stop_node, stop ? hal->stop_on_val : hal->stop_off_val);
    } else if (hal->use_micharge_stop) {
        rc = invoke_micharge(hal, 42, stop ? 1 : 0);
    } else {
        return 0;
    }
    if (rc == 0) {
        hal->applied_stop = stop;
        hal->touched_hardware = true;
    }
    return rc;
}

static int write_current_limit(cp_hal_t *hal, const sensor_snapshot_t *sens, int target_ma) {
    if (target_ma <= 0 || !sens) return 0;
    char buf[64];

    if (sens->src == CHG_SRC_WIRED && hal->wired_node[0]) {
        long raw = hal->wired_unit_ua ? ((long)target_ma * 1000L) : (long)target_ma;
        /* Skip redundant write if hardware readback already matches our setpoint; re-assert on OEM drift */
        if (hal->applied_wired_ma == target_ma && sens->wired_readback == raw) {
            return 0;
        }
        snprintf(buf, sizeof(buf), "%ld", raw);
        if (write_text_file(hal->wired_node, buf) == 0) {
            hal->applied_wired_ma = target_ma;
            hal->touched_hardware = true;
            return 0;
        }
        return -1;
    }

    if (sens->src == CHG_SRC_WIRELESS && hal->wireless_node[0]) {
        long raw = hal->wireless_unit_ua ? ((long)target_ma * 1000L) : (long)target_ma;
        if (hal->applied_wireless_ma == target_ma && sens->wireless_readback == raw) {
            return 0;
        }
        snprintf(buf, sizeof(buf), "%ld", raw);
        if (write_text_file(hal->wireless_node, buf) == 0) {
            hal->applied_wireless_ma = target_ma;
            hal->touched_hardware = true;
            return 0;
        }
        return -1;
    }

    return 0;
}

static int apply_current_limit(cp_hal_t *hal, const sensor_snapshot_t *sens, int target_ma) {
    int rc = write_current_limit(hal, sens, target_ma);
    hal->limit_write_failed = rc != 0;
    return rc;
}

int hal_apply_decision(cp_hal_t *hal, const cp_config_t *cfg, const sensor_snapshot_t *sens,
                       const engine_decision_t *dec, double now_s, bool effective_dry_run) {
    (void)cfg;
    if (!hal || !sens || !dec) return -1;
    hal->limit_write_failed = false;
    if (hal->op_scope!=OP_NONE) {
        if (hal->op_scope==OP_PJX_15_6118 && !effective_dry_run)
            op_control_apply(hal,cfg,sens,dec);
        return 0;
    }
    if (effective_dry_run || !hal_has_writable_control(hal)) return 0;

    if (sens->src == CHG_SRC_NONE || dec->state == ARB_UNPLUGGED) {
        /* Retry a failed release on subsequent disconnected samples. */
        hal_restore_defaults(hal, false);
        return 0;
    }

    int rc = 0;

    /* 1. Manage stop / resume first so turning off stop does not race with current limit */
    if (dec->want_charge_stop) {
        if (hal->applied_bypass) apply_bypass_state(hal, false, now_s);
        if (dec->target_ma > 0) apply_current_limit(hal, sens, dec->target_ma);
        rc |= apply_stop_state(hal, true);
        return rc;
    }
    if (hal->applied_stop) {
        rc |= apply_stop_state(hal, false);
    }

    /* 2. Manage bypass state */
    if (dec->want_bypass && sens->src == CHG_SRC_WIRED) {
        rc |= apply_bypass_state(hal, true, now_s);
        /* For pseudo-bypass (or protective ceiling), also enforce bypass current limit */
        if (dec->target_ma > 0) {
            rc |= apply_current_limit(hal, sens, dec->target_ma);
        }
        return rc;
    }
    if (hal->applied_bypass && apply_bypass_state(hal, false, now_s) != 0) {
        /* Do not raise the wired limit until the bypass release succeeds.
         * Still apply a lower cap or an independent wireless limit. */
        int limit = dec->target_ma;
        if (sens->src == CHG_SRC_WIRED && hal->applied_wired_ma > 0 && limit > hal->applied_wired_ma)
            limit = hal->applied_wired_ma;
        if (limit > 0) apply_current_limit(hal, sens, limit);
        return -1;
    }

    /* 3. Apply wired/wireless current limit */
    if (dec->target_ma > 0) {
        rc |= apply_current_limit(hal, sens, dec->target_ma);
    }
    return rc;
}

void hal_restore_defaults(cp_hal_t *hal, bool effective_dry_run) {
    if (hal && hal->op_scope!=OP_NONE) {
        if (!effective_dry_run) op_control_release(hal);
        return;
    }
    if (effective_dry_run || !hal_has_writable_control(hal)) return;
    if (!hal->touched_hardware && !hal->applied_bypass && !hal->applied_stop) return;

    if (hal->applied_bypass) {
        apply_bypass_state(hal, false, 0.0);
    }
    if (hal->applied_stop) {
        apply_stop_state(hal, false);
    }

    char buf[64];
    if (hal->wired_node[0] && hal->has_orig_wired && hal->applied_wired_ma >= 0) {
        snprintf(buf, sizeof(buf), "%ld", hal->orig_wired_raw);
        write_text_file(hal->wired_node, buf);
        hal->applied_wired_ma = -1;
    }
    if (hal->wireless_node[0] && hal->has_orig_wireless && hal->applied_wireless_ma >= 0) {
        snprintf(buf, sizeof(buf), "%ld", hal->orig_wireless_raw);
        write_text_file(hal->wireless_node, buf);
        hal->applied_wireless_ma = -1;
    }

    hal->touched_hardware = false;
}
