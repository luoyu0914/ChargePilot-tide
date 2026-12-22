#ifndef CP_CONFIG_H
#define CP_CONFIG_H

#include "common.h"
#include <sys/types.h>

typedef enum { GAME_POLICY_BYPASS, GAME_POLICY_CURRENT } game_policy_t;

typedef struct {
    /* Runtime & polling */
    int dry_run;
    bool thermal_shadow;
    charge_mode_t charge_mode;
    int poll_sec;
    int unplug_poll_sec;

    /* Thermal parameters (0.1 degC) */
    int wall_idle_deci;
    int wall_screen_on_deci;
    int wall_wireless_deci; /* 0 = follow idle/screen wall */
    int band_deci;          /* min 3 (0.3 degC) */
    int pred_horizon_s;     /* forecast horizon in seconds, 15..300, default 90 */
    int hard_cutoff_deci;   /* default 470 (47.0 degC) */

    /* Current limits (mA) */
    int max_ma_wired;
    int max_ma_screen_on;
    int max_ma_wireless;
    int min_safe_ma;
    int cc_ma;
    int cc_bypass_thermal_wall; /* 0 = clamp at thermal wall, 1 = skip daily wall (keep hard cutoff) */

    /* Bypass settings */
    int bypass_manual;
    int bypass_auto_game;
    int game_bypass_grace; /* opt-in */
    int game_bypass_grace_sec; /* 1..300, default 15 */
    game_policy_t game_policy;
    int game_max_ma;
    int bypass_temp_enable;
    int bypass_temp_on_deci;
    int bypass_temp_off_deci;
    int bypass_low_soc_guard;
    int bypass_min_soc;
    int bypass_pseudo_ma;

    /* SOC range protection */
    int soc_limit_enable;
    int soc_max;
    int soc_min;
    int soc_prefer_bypass;
    int soc_min_hold_sec;

    /* Night schedule */
    int night_enable;
    int night_start_min; /* minutes from 00:00 */
    int night_end_min;   /* minutes from 00:00 */
    int night_max_ma;

    /* Manual HAL override */
    int hal_override_enable;
    char hal_wired_node[CP_MAX_PATH];
    char hal_wired_unit[16];
    char hal_wireless_node[CP_MAX_PATH];
    char hal_wireless_unit[16];
    char hal_stop_node[CP_MAX_PATH];
    char hal_stop_on_val[32];
    char hal_stop_off_val[32];
    int hal_stop_is_bypass;

    /* Foreground game package list */
    char games[CP_MAX_GAMES][CP_MAX_PKG_LEN];
    int games_count;

    /* File mtime/inode/size tracking */
    time_t conf_mtime_sec;
    long conf_mtime_nsec;
    ino_t conf_ino;
    off_t conf_size;
    time_t games_mtime_sec;
    long games_mtime_nsec;
    ino_t games_ino;
    off_t games_size;
} cp_config_t;

bool config_temp_bypass_valid(const cp_config_t *cfg);
void config_init_defaults(cp_config_t *cfg);
int config_load_file(cp_config_t *cfg, const char *conf_path);
int config_load_games(cp_config_t *cfg, const char *games_path);
int config_reload_if_changed(cp_config_t *cfg, const char *conf_path, const char *games_path, bool *hal_override_changed);
bool config_is_game_pkg(const cp_config_t *cfg, const char *pkg);
int config_parse_hhmm(const char *str, int fallback_min);
void config_format_hhmm(int minutes, char *buf, size_t buf_sz);

#endif /* CP_CONFIG_H */
