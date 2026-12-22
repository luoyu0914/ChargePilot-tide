#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int clamp_int(int val, int lo, int hi) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

static int parse_int_clamped(const char *s, int fallback, int lo, int hi) {
    if (!s || !*s) return fallback;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0') return fallback;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return (int)v;
}

/* Reject rather than clamp a typo into an actionable bypass threshold. */
static int parse_bypass_temp(const char *s) {
    char *end;
    long v = strtol(s, &end, 10);
    return (end != s && !*end && v >= 300 && v <= 520) ? (int)v : 0;
}

bool config_temp_bypass_valid(const cp_config_t *cfg) {
    return cfg->bypass_temp_off_deci >= 300 && cfg->bypass_temp_on_deci <= 520 &&
           cfg->bypass_temp_off_deci < cfg->bypass_temp_on_deci &&
           cfg->bypass_temp_on_deci < cfg->hard_cutoff_deci;
}

static void trim_inplace(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' || isspace((unsigned char)s[len - 1]))) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] && isspace((unsigned char)s[start])) {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, len - start + 1);
    }
}

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, dst_sz, "%s", src);
}

int config_parse_hhmm(const char *str, int fallback_min) {
    if (!str || !*str) return fallback_min;
    int hh = -1, mm = -1;
    /* Some time inputs serialize HH:MM:SS. Scheduling has minute precision. */
    int used = 0;
    if (sscanf(str, "%2d:%2d%n", &hh, &mm, &used) == 2) {
        const char *rest = str + used;
        if (*rest && !(rest[0] == ':' && rest[1] >= '0' && rest[1] <= '5' &&
                       rest[2] >= '0' && rest[2] <= '9' && !rest[3])) return fallback_min;
        if (hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59) {
            return hh * 60 + mm;
        }
    }
    return fallback_min;
}

void config_format_hhmm(int minutes, char *buf, size_t buf_sz) {
    if (!buf || buf_sz == 0) return;
    if (minutes < 0 || minutes >= 1440) minutes = 0;
    snprintf(buf, buf_sz, "%02d:%02d", minutes / 60, minutes % 60);
}

void config_init_defaults(cp_config_t *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));

    cfg->dry_run = 0;
    cfg->charge_mode = MODE_THERMAL;
    cfg->poll_sec = 1;
    cfg->unplug_poll_sec = 15;

    cfg->wall_idle_deci = 430;
    cfg->wall_screen_on_deci = 400;
    cfg->wall_wireless_deci = 0;
    cfg->band_deci = 10;
    cfg->pred_horizon_s = 90;
    cfg->hard_cutoff_deci = 470;

    cfg->max_ma_wired = 12000;
    cfg->max_ma_screen_on = 6000;
    cfg->max_ma_wireless = 5000;
    cfg->min_safe_ma = 1000;
    cfg->cc_ma = 6000;
    cfg->cc_bypass_thermal_wall = 0;

    cfg->bypass_manual = 0;
    cfg->bypass_auto_game = 1;
    cfg->game_bypass_grace = 0;
    cfg->game_bypass_grace_sec = 15;
    cfg->game_policy = GAME_POLICY_BYPASS;
    cfg->game_max_ma = 2000;
    cfg->bypass_temp_enable = 0;
    cfg->bypass_temp_on_deci = 420;
    cfg->bypass_temp_off_deci = 390;
    cfg->bypass_low_soc_guard = 1;
    cfg->bypass_min_soc = 20;
    cfg->bypass_pseudo_ma = 1200;

    cfg->soc_limit_enable = 0;
    cfg->soc_max = 80;
    cfg->soc_min = 70;
    cfg->soc_prefer_bypass = 1;
    cfg->soc_min_hold_sec = 300;

    cfg->night_enable = 0;
    cfg->night_start_min = 23 * 60;
    cfg->night_end_min = 7 * 60;
    cfg->night_max_ma = 2000;

    cfg->hal_override_enable = 0;
    copy_str(cfg->hal_wired_unit, sizeof(cfg->hal_wired_unit), "uA");
    copy_str(cfg->hal_wireless_unit, sizeof(cfg->hal_wireless_unit), "uA");
    copy_str(cfg->hal_stop_on_val, sizeof(cfg->hal_stop_on_val), "0");
    copy_str(cfg->hal_stop_off_val, sizeof(cfg->hal_stop_off_val), "1");
    cfg->hal_stop_is_bypass = 0;
}

static void normalize_unit(char *dst, size_t dst_sz, const char *val) {
    if (!val || !*val) return;
    if (strcmp(val, "mA") == 0 || strcmp(val, "ma") == 0 || strcmp(val, "MA") == 0) {
        copy_str(dst, dst_sz, "mA");
    } else {
        copy_str(dst, dst_sz, "uA");
    }
}

int config_load_file(cp_config_t *cfg, const char *conf_path) {
    if (!cfg || !conf_path) return -1;

    struct stat st;
    if (stat(conf_path, &st) != 0) {
        return -1;
    }

    FILE *fp = fopen(conf_path, "r");
    if (!fp) return -1;

    /* Preserve games list and file tracking across reload, reset scalar defaults first */
    char saved_games[CP_MAX_GAMES][CP_MAX_PKG_LEN];
    int saved_games_count = cfg->games_count;
    time_t saved_games_sec = cfg->games_mtime_sec;
    long saved_games_nsec = cfg->games_mtime_nsec;
    ino_t saved_games_ino = cfg->games_ino;
    off_t saved_games_size = cfg->games_size;
    if (saved_games_count > 0) {
        memcpy(saved_games, cfg->games, (size_t)saved_games_count * CP_MAX_PKG_LEN);
    }

    config_init_defaults(cfg);

    if (saved_games_count > 0) {
        memcpy(cfg->games, saved_games, (size_t)saved_games_count * CP_MAX_PKG_LEN);
        cfg->games_count = saved_games_count;
    }
    cfg->games_mtime_sec = saved_games_sec;
    cfg->games_mtime_nsec = saved_games_nsec;
    cfg->games_ino = saved_games_ino;
    cfg->games_size = saved_games_size;

    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        trim_inplace(line);
        if (line[0] == '\0' || line[0] == '#') continue;

        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        trim_inplace(key);
        trim_inplace(val);

        /* Strip inline comments outside quotes */
        if (val[0] != '"' && val[0] != '\'') {
            char *hash = strchr(val, '#');
            if (hash) {
                *hash = '\0';
                trim_inplace(val);
            }
        }

        /* Strip optional quotes */
        size_t vlen = strlen(val);
        if (vlen >= 2 && ((val[0] == '"' && val[vlen - 1] == '"') || (val[0] == '\'' && val[vlen - 1] == '\''))) {
            val[vlen - 1] = '\0';
            val++;
        }

        if (strcmp(key, "DRY_RUN") == 0) {
            cfg->dry_run = parse_int_clamped(val, cfg->dry_run, 0, 1);
        } else if (strcmp(key, "THERMAL_SHADOW") == 0) {
            cfg->thermal_shadow = !strcmp(val, "1");
        } else if (strcmp(key, "CHARGE_MODE") == 0) {
            cfg->charge_mode = (strcmp(val, "cc") == 0 || strcmp(val, "CC") == 0) ? MODE_CC : MODE_THERMAL;
        } else if (strcmp(key, "POLL_SEC") == 0) {
            cfg->poll_sec = 1; /* Legacy profiles: plugged cadence is now fixed. */
        } else if (strcmp(key, "UNPLUG_POLL_SEC") == 0) {
            cfg->unplug_poll_sec = parse_int_clamped(val, cfg->unplug_poll_sec, 3, 60);
        } else if (strcmp(key, "WALL_IDLE") == 0) {
            cfg->wall_idle_deci = parse_int_clamped(val, cfg->wall_idle_deci, 300, 520);
        } else if (strcmp(key, "WALL_SCREEN_ON") == 0) {
            cfg->wall_screen_on_deci = parse_int_clamped(val, cfg->wall_screen_on_deci, 300, 520);
        } else if (strcmp(key, "WALL_WIRELESS") == 0) {
            int w = parse_int_clamped(val, 0, 0, 520);
            cfg->wall_wireless_deci = (w == 0) ? 0 : clamp_int(w, 300, 520);
        } else if (strcmp(key, "BAND") == 0) {
            cfg->band_deci = parse_int_clamped(val, cfg->band_deci, 3, 50);
        } else if (strcmp(key, "PRED_HORIZON_S") == 0) {
            cfg->pred_horizon_s = parse_int_clamped(val, cfg->pred_horizon_s, 15, 300);
        } else if (strcmp(key, "HARD_CUTOFF_TEMP") == 0) {
            cfg->hard_cutoff_deci = parse_int_clamped(val, cfg->hard_cutoff_deci, 400, 550);
        } else if (strcmp(key, "MAX_MA_WIRED") == 0) {
            cfg->max_ma_wired = parse_int_clamped(val, cfg->max_ma_wired, 500, 25000);
        } else if (strcmp(key, "MAX_MA_SCREEN_ON") == 0) {
            cfg->max_ma_screen_on = parse_int_clamped(val, cfg->max_ma_screen_on, 500, 25000);
        } else if (strcmp(key, "MAX_MA_WIRELESS") == 0) {
            cfg->max_ma_wireless = parse_int_clamped(val, cfg->max_ma_wireless, 500, 15000);
        } else if (strcmp(key, "MIN_SAFE_MA") == 0) {
            cfg->min_safe_ma = parse_int_clamped(val, cfg->min_safe_ma, 300, 5000);
        } else if (strcmp(key, "CC_MA") == 0) {
            cfg->cc_ma = parse_int_clamped(val, cfg->cc_ma, 500, 25000);
        } else if (strcmp(key, "CC_BYPASS_THERMAL_WALL") == 0) {
            cfg->cc_bypass_thermal_wall = parse_int_clamped(val, cfg->cc_bypass_thermal_wall, 0, 1);
        } else if (strcmp(key, "BYPASS_MANUAL") == 0) {
            cfg->bypass_manual = parse_int_clamped(val, cfg->bypass_manual, 0, 1);
        } else if (strcmp(key, "BYPASS_AUTO_GAME") == 0) {
            cfg->bypass_auto_game = parse_int_clamped(val, cfg->bypass_auto_game, 0, 1);
        } else if (strcmp(key, "GAME_BYPASS_GRACE") == 0) {
            cfg->game_bypass_grace = strcmp(val, "1") == 0;
        } else if (strcmp(key, "GAME_BYPASS_GRACE_SEC") == 0) {
            cfg->game_bypass_grace_sec = parse_int_clamped(val, 15, 1, 300);
        } else if (strcmp(key, "GAME_POLICY") == 0) {
            cfg->game_policy = strcmp(val, "current") == 0 ? GAME_POLICY_CURRENT : GAME_POLICY_BYPASS;
        } else if (strcmp(key, "GAME_MAX_MA") == 0) {
            cfg->game_max_ma = parse_int_clamped(val, cfg->game_max_ma, 500, 25000);
        } else if (strcmp(key, "BYPASS_TEMP_ENABLE") == 0) {
            cfg->bypass_temp_enable = strcmp(val, "1") == 0;
        } else if (strcmp(key, "BYPASS_TEMP_ON") == 0) {
            cfg->bypass_temp_on_deci = parse_bypass_temp(val);
        } else if (strcmp(key, "BYPASS_TEMP_OFF") == 0) {
            cfg->bypass_temp_off_deci = parse_bypass_temp(val);
        } else if (strcmp(key, "BYPASS_LOW_SOC_GUARD") == 0) {
            cfg->bypass_low_soc_guard = parse_int_clamped(val, cfg->bypass_low_soc_guard, 0, 1);
        } else if (strcmp(key, "BYPASS_MIN_SOC") == 0) {
            cfg->bypass_min_soc = parse_int_clamped(val, cfg->bypass_min_soc, 5, 80);
        } else if (strcmp(key, "BYPASS_PSEUDO_MA") == 0) {
            cfg->bypass_pseudo_ma = parse_int_clamped(val, cfg->bypass_pseudo_ma, 200, 4000);
        } else if (strcmp(key, "SOC_LIMIT_ENABLE") == 0) {
            cfg->soc_limit_enable = parse_int_clamped(val, cfg->soc_limit_enable, 0, 1);
        } else if (strcmp(key, "SOC_MAX") == 0) {
            cfg->soc_max = parse_int_clamped(val, cfg->soc_max, 50, 100);
        } else if (strcmp(key, "SOC_MIN") == 0) {
            cfg->soc_min = parse_int_clamped(val, cfg->soc_min, 30, 95);
        } else if (strcmp(key, "SOC_PREFER_BYPASS") == 0) {
            cfg->soc_prefer_bypass = parse_int_clamped(val, cfg->soc_prefer_bypass, 0, 1);
        } else if (strcmp(key, "SOC_MIN_HOLD_SEC") == 0) {
            cfg->soc_min_hold_sec = parse_int_clamped(val, cfg->soc_min_hold_sec, 5, 3600);
        } else if (strcmp(key, "NIGHT_ENABLE") == 0) {
            cfg->night_enable = parse_int_clamped(val, cfg->night_enable, 0, 1);
        } else if (strcmp(key, "NIGHT_START") == 0) {
            cfg->night_start_min = config_parse_hhmm(val, cfg->night_start_min);
        } else if (strcmp(key, "NIGHT_END") == 0) {
            cfg->night_end_min = config_parse_hhmm(val, cfg->night_end_min);
        } else if (strcmp(key, "NIGHT_MAX_MA") == 0) {
            cfg->night_max_ma = parse_int_clamped(val, cfg->night_max_ma, 500, 10000);
        } else if (strcmp(key, "HAL_OVERRIDE_ENABLE") == 0) {
            cfg->hal_override_enable = parse_int_clamped(val, cfg->hal_override_enable, 0, 1);
        } else if (strcmp(key, "HAL_WIRED_NODE") == 0) {
            copy_str(cfg->hal_wired_node, sizeof(cfg->hal_wired_node), val);
        } else if (strcmp(key, "HAL_WIRED_UNIT") == 0) {
            normalize_unit(cfg->hal_wired_unit, sizeof(cfg->hal_wired_unit), val);
        } else if (strcmp(key, "HAL_WIRELESS_NODE") == 0) {
            copy_str(cfg->hal_wireless_node, sizeof(cfg->hal_wireless_node), val);
        } else if (strcmp(key, "HAL_WIRELESS_UNIT") == 0) {
            normalize_unit(cfg->hal_wireless_unit, sizeof(cfg->hal_wireless_unit), val);
        } else if (strcmp(key, "HAL_STOP_NODE") == 0) {
            copy_str(cfg->hal_stop_node, sizeof(cfg->hal_stop_node), val);
        } else if (strcmp(key, "HAL_STOP_ON_VAL") == 0) {
            copy_str(cfg->hal_stop_on_val, sizeof(cfg->hal_stop_on_val), val);
        } else if (strcmp(key, "HAL_STOP_OFF_VAL") == 0) {
            copy_str(cfg->hal_stop_off_val, sizeof(cfg->hal_stop_off_val), val);
        } else if (strcmp(key, "HAL_STOP_IS_BYPASS") == 0) {
            cfg->hal_stop_is_bypass = parse_int_clamped(val, cfg->hal_stop_is_bypass, 0, 1);
        }
    }
    fclose(fp);

    /* Check the complete temperature band after reading HARD_CUTOFF_TEMP too. */
    if (!config_temp_bypass_valid(cfg)) cfg->bypass_temp_enable = 0;

    /* Ensure consistency invariants */
    if (cfg->soc_min >= cfg->soc_max) {
        cfg->soc_min = clamp_int(cfg->soc_max - 5, 30, 95);
    }
    if (cfg->min_safe_ma > cfg->max_ma_wired) {
        cfg->min_safe_ma = cfg->max_ma_wired;
    }

    cfg->conf_mtime_sec = st.st_mtim.tv_sec;
    cfg->conf_mtime_nsec = st.st_mtim.tv_nsec;
    cfg->conf_ino = st.st_ino;
    cfg->conf_size = st.st_size;
    return 0;
}

static bool valid_pkg_char(char c) {
    return isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-';
}

int config_load_games(cp_config_t *cfg, const char *games_path) {
    if (!cfg || !games_path) return -1;

    struct stat st;
    if (stat(games_path, &st) != 0) {
        return -1;
    }

    FILE *fp = fopen(games_path, "r");
    if (!fp) return -1;

    cfg->games_count = 0;
    char line[256];
    while (fgets(line, sizeof(line), fp) && cfg->games_count < CP_MAX_GAMES) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        trim_inplace(line);
        if (line[0] == '\0') continue;

        bool ok = true;
        bool has_dot = false;
        for (size_t i = 0; line[i] != '\0'; i++) {
            if (!valid_pkg_char(line[i])) {
                ok = false;
                break;
            }
            if (line[i] == '.') has_dot = true;
        }
        if (ok && has_dot && strlen(line) < CP_MAX_PKG_LEN) {
            copy_str(cfg->games[cfg->games_count++], CP_MAX_PKG_LEN, line);
        }
    }
    fclose(fp);

    cfg->games_mtime_sec = st.st_mtim.tv_sec;
    cfg->games_mtime_nsec = st.st_mtim.tv_nsec;
    cfg->games_ino = st.st_ino;
    cfg->games_size = st.st_size;
    return 0;
}

int config_reload_if_changed(cp_config_t *cfg, const char *conf_path, const char *games_path, bool *hal_override_changed) {
    if (!cfg) return 0;
    if (hal_override_changed) *hal_override_changed = false;

    int reloaded = 0;
    struct stat st;

    if (conf_path && stat(conf_path, &st) == 0) {
        if (st.st_mtim.tv_sec != cfg->conf_mtime_sec ||
            st.st_mtim.tv_nsec != cfg->conf_mtime_nsec ||
            st.st_ino != cfg->conf_ino ||
            st.st_size != cfg->conf_size) {
            int old_en = cfg->hal_override_enable;
            char old_w[CP_MAX_PATH], old_wu[16], old_wl[CP_MAX_PATH], old_wlu[16], old_s[CP_MAX_PATH];
            char old_son[32], old_soff[32];
            int old_sbyp = cfg->hal_stop_is_bypass;
            copy_str(old_w, sizeof(old_w), cfg->hal_wired_node);
            copy_str(old_wu, sizeof(old_wu), cfg->hal_wired_unit);
            copy_str(old_wl, sizeof(old_wl), cfg->hal_wireless_node);
            copy_str(old_wlu, sizeof(old_wlu), cfg->hal_wireless_unit);
            copy_str(old_s, sizeof(old_s), cfg->hal_stop_node);
            copy_str(old_son, sizeof(old_son), cfg->hal_stop_on_val);
            copy_str(old_soff, sizeof(old_soff), cfg->hal_stop_off_val);

            if (config_load_file(cfg, conf_path) == 0) {
                reloaded |= 1;
                if (hal_override_changed) {
                    if (old_en != cfg->hal_override_enable ||
                        old_sbyp != cfg->hal_stop_is_bypass ||
                        strcmp(old_w, cfg->hal_wired_node) != 0 ||
                        strcmp(old_wu, cfg->hal_wired_unit) != 0 ||
                        strcmp(old_wl, cfg->hal_wireless_node) != 0 ||
                        strcmp(old_wlu, cfg->hal_wireless_unit) != 0 ||
                        strcmp(old_s, cfg->hal_stop_node) != 0 ||
                        strcmp(old_son, cfg->hal_stop_on_val) != 0 ||
                        strcmp(old_soff, cfg->hal_stop_off_val) != 0) {
                        *hal_override_changed = true;
                    }
                }
            }
        }
    }

    if (games_path && stat(games_path, &st) == 0) {
        if (st.st_mtim.tv_sec != cfg->games_mtime_sec ||
            st.st_mtim.tv_nsec != cfg->games_mtime_nsec ||
            st.st_ino != cfg->games_ino ||
            st.st_size != cfg->games_size) {
            if (config_load_games(cfg, games_path) == 0) {
                reloaded |= 2;
            }
        }
    }

    return reloaded;
}

bool config_is_game_pkg(const cp_config_t *cfg, const char *pkg) {
    if (!cfg || !pkg || !*pkg) return false;
    for (int i = 0; i < cfg->games_count; i++) {
        if (strcmp(cfg->games[i], pkg) == 0) {
            return true;
        }
    }
    return false;
}
