#include "../src/config.h"
#include "../src/engine.h"
#include "../src/exec_util.h"
#include "../src/hal.h"
#include "../src/scene.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_str(const char *path, const char *s) {
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    fputs(s, fp);
    fclose(fp);
}

static void read_str(const char *path, char *buf, size_t sz) {
    FILE *fp = fopen(path, "r");
    assert(fp != NULL);
    assert(fgets(buf, (int)sz, fp) != NULL);
    fclose(fp);
    size_t l = strlen(buf);
    while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
}

static void mkdir_p(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void test_night_cross_midnight(void) {
    assert(config_parse_hhmm("21:17:00", -1) == 1277);
    assert(config_parse_hhmm("06:07:39", -1) == 367);
    assert(config_parse_hhmm("21:17:60", -1) == -1);
    assert(config_parse_hhmm("21:17:00x", -1) == -1);
    assert(!engine_is_night_time(-1, 1380, 420));
    assert(!engine_is_night_time(0, 0, 0));
    /* 23:00 (1380) -> 07:00 (420) */
    assert(engine_is_night_time(23 * 60, 23 * 60, 7 * 60) == true);
    assert(engine_is_night_time(23 * 60 + 59, 23 * 60, 7 * 60) == true);
    assert(engine_is_night_time(0, 23 * 60, 7 * 60) == true);
    assert(engine_is_night_time(6 * 60 + 59, 23 * 60, 7 * 60) == true);
    assert(engine_is_night_time(7 * 60, 23 * 60, 7 * 60) == false);
    assert(engine_is_night_time(14 * 60, 23 * 60, 7 * 60) == false);

    /* Same-day 01:00 -> 05:00 */
    assert(engine_is_night_time(3 * 60, 1 * 60, 5 * 60) == true);
    assert(engine_is_night_time(6 * 60, 1 * 60, 5 * 60) == false);
    printf("PASS: night cross-midnight schedule\n");
}

static void test_arbitration_priorities(void) {
    cp_config_t cfg;
    config_init_defaults(&cfg);
    snprintf(cfg.games[0], CP_MAX_PKG_LEN, "com.miHoYo.Yuanshen");
    cfg.games_count = 1;
    cfg.soc_limit_enable = 1;
    cfg.soc_max = 80;
    cfg.soc_min = 70;
    cfg.soc_min_hold_sec = 60;
    cfg.night_enable = 1;
    cfg.night_start_min = 23 * 60;
    cfg.night_end_min = 7 * 60;
    cfg.night_max_ma = 2000;

    cp_engine_t eng;
    engine_init(&eng);

    engine_input_t in;
    memset(&in, 0, sizeof(in));
    in.now_s = 100.0;
    in.local_min_of_day = 14 * 60; /* daytime */
    in.src = CHG_SRC_WIRED;
    in.temp_deci_c = 350;
    in.soc = 50;
    in.screen = SCREEN_IDLE;
    in.fg_pkg = "";
    in.hal_caps = HAL_CAP_WIRED_CURR | HAL_CAP_TRUE_BYPASS | HAL_CAP_CHARGE_DISABLE;
    in.hal_wired_max_ma = 15600;

    /* 1. Normal thermal idle */
    engine_decision_t d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_THERMAL);
    assert(d.active_wall_deci_c == 430);
    assert(d.target_ma == 12000);

    /* 2. Screen-on changes wall to 40.0C and ceiling to 6000mA */
    in.now_s = 105.0;
    in.screen = SCREEN_INTERACTIVE;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_THERMAL);
    assert(d.active_wall_deci_c == 400);
    assert(d.target_ma == 6000);

    /* 3. Night cap takes precedence over thermal */
    in.now_s = 110.0;
    in.local_min_of_day = 23 * 60 + 30;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_NIGHT_CAP);
    assert(d.target_ma == 2000);

    /* 4. Bypass keeps its priority, not a higher current than the night cap. */
    int saved_bypass_ma = cfg.bypass_pseudo_ma;
    cfg.bypass_pseudo_ma = 3000;
    in.now_s = 115.0;
    in.fg_pkg = "com.miHoYo.Yuanshen";
    in.soc = 50;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_BYPASS_ACTIVE);
    assert(d.want_bypass == true);

    assert(d.target_ma == 2000);
    cfg.bypass_pseudo_ma = saved_bypass_ma;

    /* 5. BYPASS_LOW_SOC_GUARD=1 defers bypass below 20%, with 2% hysteresis at 20% -> clears at 22% */
    in.now_s = 120.0;
    in.soc = 15;
    cfg.bypass_low_soc_guard = 1;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_BYPASS_DEFERRED_LOW_SOC);
    assert(d.want_bypass == false);

    in.now_s = 122.0;
    in.soc = 20; /* still deferred by +2% hysteresis */
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_BYPASS_DEFERRED_LOW_SOC);

    in.now_s = 123.0;
    in.soc = 22; /* hysteresis cleared */
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_BYPASS_ACTIVE);

    /* 6. BYPASS_LOW_SOC_GUARD=0 forces bypass even at 15% */
    in.now_s = 125.0;
    in.soc = 15;
    cfg.bypass_low_soc_guard = 0;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_BYPASS_ACTIVE);
    assert(d.want_bypass == true);

    /* 7. SOC_LIMIT takes precedence over BYPASS; true bypass on wired */
    in.now_s = 130.0;
    in.soc = 82;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_SOC_LIMIT_BYPASS);
    assert(d.want_bypass == true);
    assert(d.want_charge_stop == false);

    /* 8. SOC_LIMIT hysteresis holds even when soc drops to 75, and before min_hold_sec */
    in.now_s = 150.0; /* held 20s < 60s */
    in.soc = 68;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_SOC_LIMIT_BYPASS);

    /* 9. SOC_LIMIT fallback to charge_stop when hardware lacks TRUE_BYPASS */
    in.now_s = 160.0;
    in.hal_caps = HAL_CAP_WIRED_CURR | HAL_CAP_PSEUDO_BYPASS | HAL_CAP_CHARGE_DISABLE;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_SOC_LIMIT_STOP);
    assert(d.want_charge_stop == true);
    assert(d.want_bypass == false);

    /* 10. HARD_CUTOFF preempts SOC_LIMIT & BYPASS */
    in.now_s = 170.0;
    in.temp_deci_c = 472;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_HARD_CUTOFF);
    assert(d.target_ma == cfg.min_safe_ma);
    assert(d.want_bypass == false);

    /* 11. HARD_CUTOFF hysteresis stays active at 46.0C (> 47.0 - 1.5 = 45.5C) */
    in.now_s = 175.0;
    in.temp_deci_c = 460;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_HARD_CUTOFF);

    /* 12. HARD_CUTOFF clears at 45.5C, SOC_LIMIT clears once held >= 60s and soc <= 70 */
    in.now_s = 200.0; /* held 70s >= 60s */
    in.temp_deci_c = 455;
    in.soc = 68;
    in.fg_pkg = "";
    in.local_min_of_day = 14 * 60;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_THERMAL);

    printf("PASS: layered arbitration priorities & toggles\n");
}

static void test_manual_charge(void) {
    cp_config_t cfg;
    config_init_defaults(&cfg);
    cfg.dry_run = 0;
    cfg.soc_limit_enable = 1;
    cfg.soc_max = 80;
    cfg.soc_min = 70;
    cfg.soc_min_hold_sec = 60;
    cp_engine_t eng;
    engine_init(&eng);
    engine_input_t in = { .src = CHG_SRC_WIRED, .soc = 75, .temp_deci_c = 340,
                          .hal_caps = HAL_CAP_CHARGE_DISABLE, .charge_request = CHARGE_STOP };
    engine_decision_t d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_MANUAL_STOP && d.want_charge_stop && d.next_charge_action == CHARGE_START);
    in.charge_request = CHARGE_NO_ACTION;
    assert(engine_step(&eng, &cfg, &in).want_charge_stop);
    in.soc = 70;
    assert(!engine_step(&eng, &cfg, &in).want_charge_stop);
    in.charge_request = CHARGE_STOP;
    assert(engine_step(&eng, &cfg, &in).want_charge_stop); /* pause after automatic resume */
    in.charge_request = CHARGE_NO_ACTION;
    assert(engine_step(&eng, &cfg, &in).want_charge_stop);
    in.soc = 80;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_SOC_LIMIT_STOP && d.next_charge_action == CHARGE_START);
    in.charge_request = CHARGE_START;
    assert(!engine_step(&eng, &cfg, &in).want_charge_stop); /* resume after automatic pause */
    in.charge_request = CHARGE_NO_ACTION;
    assert(!engine_step(&eng, &cfg, &in).want_charge_stop);
    in.soc = 79;
    assert(!engine_step(&eng, &cfg, &in).want_charge_stop);
    in.soc = 80;
    assert(engine_step(&eng, &cfg, &in).want_charge_stop);
    in.soc = 76;
    in.charge_request = CHARGE_NO_ACTION;
    assert(engine_step(&eng, &cfg, &in).next_charge_action == CHARGE_START);
    in.charge_request = CHARGE_START;
    in.temp_deci_c = cfg.hard_cutoff_deci;
    assert(engine_step(&eng, &cfg, &in).state == ARB_HARD_CUTOFF);
    in.temp_deci_c = 340;
    assert(!engine_step(&eng, &cfg, &in).want_charge_stop); /* explicit resume in band */
    in.charge_request = CHARGE_NO_ACTION;
    in.soc = 80;
    assert(engine_step(&eng, &cfg, &in).want_charge_stop);
    cfg.soc_limit_enable = 0;
    in.charge_request = CHARGE_STOP;
    assert(engine_step(&eng, &cfg, &in).want_charge_stop);
    in.src = CHG_SRC_NONE;
    assert(engine_step(&eng, &cfg, &in).state == ARB_UNPLUGGED);
    in.src = CHG_SRC_WIRED;
    in.charge_request = CHARGE_NO_ACTION;
    assert(!engine_step(&eng, &cfg, &in).want_charge_stop);
    in.hal_caps = HAL_CAP_WIRED_CURR;
    in.charge_request = CHARGE_STOP;
    d = engine_step(&eng, &cfg, &in);
    assert(!d.want_charge_stop && d.next_charge_action == CHARGE_NO_ACTION);
    in.hal_caps = HAL_CAP_INPUT_SUSPEND;
    cfg.dry_run = 1;
    d = engine_step(&eng, &cfg, &in);
    assert(!d.want_charge_stop && d.next_charge_action == CHARGE_NO_ACTION);
    printf("PASS: manual charging & automatic SOC boundaries\n");
}

static void test_cc_and_thermal_wall_toggle(void) {
    cp_config_t cfg;
    config_init_defaults(&cfg);
    cfg.charge_mode = MODE_CC;
    cfg.cc_ma = 8000;
    cfg.wall_idle_deci = 430;
    cfg.band_deci = 10;
    cfg.hard_cutoff_deci = 470;
    cfg.cc_bypass_thermal_wall = 0;

    cp_engine_t eng;
    engine_init(&eng);

    engine_input_t in;
    memset(&in, 0, sizeof(in));
    in.src = CHG_SRC_WIRED;
    in.soc = 50;
    in.screen = SCREEN_IDLE;
    in.hal_caps = HAL_CAP_WIRED_CURR;
    in.hal_wired_max_ma = 15600;
    in.local_min_of_day = 12 * 60;

    /* Warm up above wall (44.5C) across several steps to drive thermal_ma down */
    for (int i = 0; i < 6; i++) {
        in.now_s = i * 8.0;
        in.temp_deci_c = 445;
        engine_step(&eng, &cfg, &in);
    }
    in.now_s = 60.0;
    in.temp_deci_c = 445;
    engine_decision_t d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_CC_THERMAL_CLAMP);
    assert(d.target_ma < 8000);

    /* Flip CC_BYPASS_THERMAL_WALL=1 -> skips daily wall, outputs full 8000mA */
    cfg.cc_bypass_thermal_wall = 1;
    in.now_s = 65.0;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_CC);
    assert(d.target_ma == 8000);

    /* Still guarded by HARD_CUTOFF at 47.0C */
    in.now_s = 70.0;
    in.temp_deci_c = 470;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_HARD_CUTOFF);

    printf("PASS: CC mode & CC_BYPASS_THERMAL_WALL toggle\n");
}

static void test_temp_bypass_transitions(void) {
    cp_config_t cfg;
    config_init_defaults(&cfg);
    cfg.bypass_temp_enable = 1;
    cp_engine_t eng;
    engine_init(&eng);
    engine_input_t in = { .src = CHG_SRC_WIRED, .soc = 50, .temp_deci_c = 419,
                          .hal_caps = HAL_CAP_TRUE_BYPASS | HAL_CAP_CHARGE_DISABLE };
    assert(!engine_step(&eng, &cfg, &in).want_bypass);
    in.temp_deci_c = 420;
    engine_decision_t d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_TEMP_BYPASS && d.want_bypass && !d.want_charge_stop);
    assert(strcmp(arb_state_name(d.state), "temp_bypass") == 0);
    in.temp_deci_c = 391;
    in.soc = 19;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_BYPASS_DEFERRED_LOW_SOC && !d.want_bypass);
    in.soc = 21;
    assert(!engine_step(&eng, &cfg, &in).want_bypass);
    in.soc = 22;
    assert(engine_step(&eng, &cfg, &in).state == ARB_TEMP_BYPASS);
    in.temp_deci_c = 390;
    assert(!engine_step(&eng, &cfg, &in).want_bypass);

    in.temp_deci_c = 420;
    in.charge_request = CHARGE_STOP;
    assert(engine_step(&eng, &cfg, &in).state == ARB_MANUAL_STOP);
    in.temp_deci_c = cfg.hard_cutoff_deci;
    in.charge_request = CHARGE_START;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_HARD_CUTOFF && d.want_charge_stop && !d.want_bypass);
    in.temp_deci_c = 391;
    assert(engine_step(&eng, &cfg, &in).state == ARB_TEMP_BYPASS);
    in.charge_request = CHARGE_NO_ACTION;
    cfg.soc_limit_enable = 1;
    cfg.soc_prefer_bypass = 0;
    in.soc = cfg.soc_max;
    assert(engine_step(&eng, &cfg, &in).state == ARB_SOC_LIMIT_STOP);
    in.temp_deci_c = 390; /* cool down while SOC owns the decision */
    assert(engine_step(&eng, &cfg, &in).want_charge_stop);
    cfg.soc_limit_enable = 0;
    in.temp_deci_c = 400;
    assert(!engine_step(&eng, &cfg, &in).want_bypass);

    in.temp_deci_c = 430;
    assert(engine_step(&eng, &cfg, &in).want_bypass);
    in.hal_caps = HAL_CAP_PSEUDO_BYPASS | HAL_CAP_INPUT_SUSPEND;
    assert(!engine_step(&eng, &cfg, &in).want_bypass);
    in.hal_caps = HAL_CAP_TRUE_BYPASS;
    in.temp_deci_c = 400;
    assert(!engine_step(&eng, &cfg, &in).want_bypass);
    in.temp_deci_c = 430;
    in.src = CHG_SRC_WIRELESS;
    assert(!engine_step(&eng, &cfg, &in).want_bypass);
    in.src = CHG_SRC_WIRED;
    assert(engine_step(&eng, &cfg, &in).want_bypass);
    in.src = CHG_SRC_NONE;
    assert(engine_step(&eng, &cfg, &in).state == ARB_UNPLUGGED);
    in.src = CHG_SRC_WIRED;
    in.temp_deci_c = 400;
    assert(!engine_step(&eng, &cfg, &in).want_bypass);
    printf("PASS: temperature bypass eligibility, hysteresis and priority\n");
}

static void test_game_current_transitions(void) {
    cp_config_t cfg;
    config_init_defaults(&cfg);
    strcpy(cfg.games[0], "com.test.game");
    cfg.games_count = 1;
    cfg.game_policy = GAME_POLICY_CURRENT;
    cfg.bypass_temp_enable = 1;
    cfg.charge_mode = MODE_CC;
    cfg.cc_bypass_thermal_wall = 1;
    cp_engine_t eng;
    engine_init(&eng);
    engine_input_t in = { .src = CHG_SRC_WIRED, .soc = 50, .temp_deci_c = 350,
                          .fg_pkg = cfg.games[0], .hal_caps = HAL_CAP_WIRED_CURR };
    engine_decision_t d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_GAME_CAP && d.target_ma == 2000 && !d.want_bypass && !d.want_charge_stop);
    assert(strcmp(arb_state_name(d.state), "game_cap") == 0);
    cfg.night_enable = 1; /* midnight */
    cfg.night_max_ma = 1500;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_NIGHT_CAP && d.target_ma == 1500);
    cfg.night_max_ma = 3000;
    assert(engine_step(&eng, &cfg, &in).target_ma == 2000);
    cfg.night_enable = 0;
    cfg.cc_ma = 1400;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_CC && d.target_ma == 1400);
    cfg.cc_ma = 6000;
    in.fg_pkg = NULL;
    assert(engine_step(&eng, &cfg, &in).target_ma == 6000);
    in.fg_pkg = cfg.games[0];
    cfg.bypass_auto_game = 0;
    assert(engine_step(&eng, &cfg, &in).target_ma == 6000);
    cfg.bypass_auto_game = 1;
    in.hal_caps = HAL_CAP_TRUE_BYPASS | HAL_CAP_WIRELESS_CURR;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_CC && !d.want_bypass);
    in.hal_caps |= HAL_CAP_WIRED_CURR;
    in.src = CHG_SRC_WIRELESS;
    assert(engine_step(&eng, &cfg, &in).state == ARB_CC);
    in.src = CHG_SRC_WIRED;
    in.temp_deci_c = 420;
    assert(engine_step(&eng, &cfg, &in).state == ARB_TEMP_BYPASS);
    in.temp_deci_c = 390;
    assert(engine_step(&eng, &cfg, &in).state == ARB_GAME_CAP);
    cfg.bypass_temp_enable = 0;
    in.temp_deci_c = 455; /* Even direct CC must respect thermal throttling during game cap. */
    for (int i = 1; i <= 15; i++) {
        in.now_s = 8.0 * i;
        d = engine_step(&eng, &cfg, &in);
        assert(d.target_ma <= cfg.game_max_ma && !d.want_bypass);
    }
    assert(d.state == ARB_CC_THERMAL_CLAMP && d.target_ma < cfg.game_max_ma);
    in.app_resolved = in.app_managed = in.app_game_trigger = true;
    assert(engine_step(&eng, &cfg, &in).target_ma < cfg.game_max_ma);
    in.app_explicit_cc_skip = true;
    assert(engine_step(&eng, &cfg, &in).target_ma == cfg.game_max_ma);
    in.app_explicit_cc_skip = in.app_resolved = in.app_managed = in.app_game_trigger = false;
    in.temp_deci_c = cfg.hard_cutoff_deci;
    assert(engine_step(&eng, &cfg, &in).state == ARB_HARD_CUTOFF);
    in.temp_deci_c = 350;
    cfg.game_policy = GAME_POLICY_BYPASS;
    assert(engine_step(&eng, &cfg, &in).state == ARB_BYPASS_ACTIVE);
    printf("PASS: game current cap composition, capability and exit\n");
}

static void test_game_bypass_grace(void) {
    cp_config_t cfg;
    config_init_defaults(&cfg);
    cp_engine_t eng;
    engine_init(&eng);
    engine_input_t game = { .src = CHG_SRC_WIRED, .screen = SCREEN_INTERACTIVE,
        .now_s = 100, .soc = 60, .temp_deci_c = 340, .fg_pkg = "com.example.game",
        .app_resolved = true, .app_game_trigger = true, .app_is_game = true,
        .hal_caps = HAL_CAP_TRUE_BYPASS | HAL_CAP_CHARGE_DISABLE | HAL_CAP_WIRED_CURR };
    engine_input_t chat = game;
    chat.app_game_trigger = chat.app_is_game = false;
    chat.bypass_applied = true;
    chat.fg_pkg = "com.example.chat";
    chat.now_s = 103;
    assert(!cfg.game_bypass_grace && engine_step(&eng, &cfg, &game).want_bypass);
    assert(!engine_step(&eng, &cfg, &chat).want_bypass);
    assert(cfg.game_bypass_grace_sec == 15);
    cfg.game_bypass_grace = 1;
    const int durations[] = {1, 15, 37, 300};
    for (int i = 0; i < 4; ++i) {
        cp_config_t c = cfg;
        c.game_bypass_grace_sec = durations[i];
        engine_input_t other = chat;
        engine_init(&eng);
        assert(engine_step(&eng, &c, &game).want_bypass);
        other.now_s = 103.1;
        engine_decision_t held = engine_step(&eng, &c, &other);
        assert(held.game_grace_sec == durations[i] && held.want_bypass);
        other.fg_pkg = "com.example.next";
        other.now_s = 103.1 + durations[i] - 0.01;
        assert(engine_step(&eng, &c, &other).game_grace_sec == 1);
        other.now_s = 103.1 + durations[i];
        assert(!engine_step(&eng, &c, &other).want_bypass);
        assert(!eng.game_grace.target_ma);
    }
    engine_init(&eng);
    assert(!engine_step(&eng, &cfg, &chat).want_bypass); /* cannot start from background */
    assert(engine_step(&eng, &cfg, &game).want_bypass);
    engine_decision_t d = engine_step(&eng, &cfg, &chat);
    assert(d.game_grace_sec == 15 && d.want_bypass && !strcmp(d.reason, "game_bypass_grace"));
    chat.fg_pkg = "com.example.mail";
    chat.now_s = 117.999;
    cfg.max_ma_screen_on = 1000;
    d = engine_step(&eng, &cfg, &chat);
    assert(d.game_grace_sec == 1 && d.target_ma == 1000);
    chat.now_s = 118;
    assert(!engine_step(&eng, &cfg, &chat).want_bypass);
    cfg.max_ma_screen_on = 6000;
    chat.now_s = 103;
    cp_session_override_t off = CP_SESSION_OVERRIDE_EMPTY;
    off.bypass = 0;
    for (int i = 0; i < 13; i++) {
        engine_init(&eng);
        cp_config_t c = cfg;
        assert(engine_step(&eng, &c, &game).want_bypass);
        assert(engine_step(&eng, &c, &chat).game_grace_sec == 15);
        engine_input_t x = chat;
        x.now_s = 105;
        switch (i) {
            case 0: x.charge_request = CHARGE_STOP; break;
            case 1: x.temp_deci_c = c.hard_cutoff_deci; break;
            case 2: x.soc = 10; break;
            case 3: x.src = CHG_SRC_NONE; break;
            case 4: x.src = CHG_SRC_WIRELESS; break;
            case 5: x.screen = SCREEN_IDLE; break;
            case 6: x.session = &off; break;
            case 7: x.bypass_applied = false; break;
            case 8: c.game_bypass_grace = 0; break;
            case 9: c.dry_run = 1; break;
            case 10: x.block_game_grace = true; break;
            case 11: c.soc_limit_enable = 1; c.soc_prefer_bypass = 0; x.soc = 90; break;
            case 12: x.screen = SCREEN_UNKNOWN; break;
        }
        d = engine_step(&eng, &c, &x);
        assert(!d.want_bypass && !d.game_grace_sec && !eng.game_grace.target_ma);
        if (i == 0 || i == 1 || i == 11) assert(d.want_charge_stop);
        if (i == 2) assert(d.state == ARB_BYPASS_DEFERRED_LOW_SOC);
    }
    engine_init(&eng);
    game.app_is_game = false; /* explicit navigation bypass is not a game */
    assert(engine_step(&eng, &cfg, &game).want_bypass);
    assert(!engine_step(&eng, &cfg, &chat).want_bypass);
    game.app_is_game = true;
    game.hal_caps = HAL_CAP_PSEUDO_BYPASS | HAL_CAP_WIRED_CURR;
    chat.hal_caps = game.hal_caps;
    assert(!engine_step(&eng, &cfg, &game).want_bypass); /* no pseudo permission */
    assert(!engine_step(&eng, &cfg, &chat).want_bypass);
    game.app_allow_pseudo = true;
    assert(engine_step(&eng, &cfg, &game).want_bypass);
    assert(engine_step(&eng, &cfg, &chat).game_grace_sec == 15);
    game.now_s = 117;
    assert(engine_step(&eng, &cfg, &game).game_grace_sec == 0);
    chat.now_s = 120;
    assert(engine_step(&eng, &cfg, &chat).game_grace_sec == 15);
    cfg.game_policy = GAME_POLICY_CURRENT;
    assert(!engine_step(&eng, &cfg, &game).want_bypass);
    assert(!engine_step(&eng, &cfg, &chat).want_bypass);
    printf("PASS: opt-in game bypass grace, expiry, re-entry, permissions and safety cancellations\n");
}

static void test_config_hot_reload_and_hal_boundaries(void) {
    const char *base_tmp = getenv("TMPDIR");
    if (!base_tmp || !*base_tmp) base_tmp = "/tmp";
    char tmpdir[CP_MAX_PATH];
    snprintf(tmpdir, sizeof(tmpdir), "%s/cp_ut_XXXXXX", base_tmp);
    assert(mkdtemp(tmpdir) != NULL);

    char conf_p[512], games_p[512], sys_p[512], mod_p[512];
    snprintf(conf_p, sizeof(conf_p), "%s/config.conf", tmpdir);
    snprintf(games_p, sizeof(games_p), "%s/games.list", tmpdir);
    snprintf(sys_p, sizeof(sys_p), "%s/mock_sysfs", tmpdir);
    snprintf(mod_p, sizeof(mod_p), "%s/mock_mod", tmpdir);

    cp_config_t horizons;
    config_init_defaults(&horizons);
    assert(horizons.pred_horizon_s == 90);
    const char *grace_values[] = {"1", "37 # comment", "300", "301", "0", "-10", "oops", "1.5"};
    const int grace_expected[] = {1, 37, 300, 300, 1, 1, 15, 15};
    for (size_t i = 0; i < sizeof(grace_values) / sizeof(grace_values[0]); ++i) {
        char text[96];
        snprintf(text, sizeof(text), "GAME_BYPASS_GRACE_SEC=%s\n", grace_values[i]);
        write_str(conf_p, text);
        assert(config_load_file(&horizons, conf_p) == 0);
        assert(!horizons.game_bypass_grace && horizons.game_bypass_grace_sec == grace_expected[i]);
    }
    const char *values[] = {"45", "120", "300", "999", "1", "oops"};
    const int expected[] = {45, 120, 300, 300, 15, 90};
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        char text[64];
        snprintf(text, sizeof(text), "PRED_HORIZON_S=%s\n", values[i]);
        write_str(conf_p, text);
        assert(config_load_file(&horizons, conf_p) == 0);
        assert(horizons.pred_horizon_s == expected[i]);
    }
    write_str(conf_p, "CHARGE_MODE=thermal # inline comment\nWALL_IDLE=420 # 42.0C\nBAND=3\n");
    write_str(games_p, "com.example.game1\n");

    cp_config_t cfg;
    config_init_defaults(&cfg);
    assert(config_load_file(&cfg, conf_p) == 0);
    assert(config_load_games(&cfg, games_p) == 0);
    assert(cfg.pred_horizon_s == 90);
    assert(cfg.wall_idle_deci == 420);
    assert(cfg.band_deci == 3);
    assert(config_is_game_pkg(&cfg, "com.example.game1"));

    assert(cfg.game_policy == GAME_POLICY_BYPASS && cfg.game_max_ma == 2000);
    assert(!cfg.bypass_temp_enable && cfg.bypass_temp_on_deci == 420 && cfg.bypass_temp_off_deci == 390);
    write_str(conf_p, "BYPASS_TEMP_ENABLE=1\nBYPASS_TEMP_ON=415\nBYPASS_TEMP_OFF=385\n"
                      "GAME_POLICY=current\nGAME_MAX_MA=1750\nGAME_BYPASS_GRACE=1\n");
    assert(config_reload_if_changed(&cfg, conf_p, games_p, NULL) & 1);
    assert(cfg.game_policy == GAME_POLICY_CURRENT && cfg.game_max_ma == 1750 && cfg.game_bypass_grace);
    assert(cfg.game_bypass_grace_sec == 15); /* legacy enabled config */
    assert(cfg.bypass_temp_enable && cfg.bypass_temp_on_deci == 415 && cfg.bypass_temp_off_deci == 385);
    const char *invalid_bands[] = {
        "BYPASS_TEMP_ENABLE=1\nBYPASS_TEMP_OFF=420\n",
        "BYPASS_TEMP_ENABLE=1\nBYPASS_TEMP_OFF=430\n",
        "BYPASS_TEMP_ENABLE=1\nBYPASS_TEMP_ON=470\n",
        "BYPASS_TEMP_ENABLE=1\nBYPASS_TEMP_OFF=-10\n",
        "BYPASS_TEMP_ENABLE=1\nBYPASS_TEMP_ON=oops\n"
    };
    for (size_t i = 0; i < sizeof(invalid_bands) / sizeof(invalid_bands[0]); ++i) {
        write_str(conf_p, invalid_bands[i]);
        assert(config_load_file(&cfg, conf_p) == 0 && !cfg.bypass_temp_enable);
        assert(cfg.game_policy == GAME_POLICY_BYPASS && config_is_game_pkg(&cfg, "com.example.game1"));
    }

    /* Sleep 10ms and modify conf to verify mtime hot reload */
    usleep(15000);
    write_str(conf_p, "CHARGE_MODE=cc\nCC_MA=5500\nHAL_OVERRIDE_ENABLE=1\nHAL_WIRED_NODE=/sys/class/power_supply/battery/constant_charge_current\nHAL_WIRED_UNIT=uA\n");
    bool hal_changed = false;
    int flags = config_reload_if_changed(&cfg, conf_p, games_p, &hal_changed);
    assert((flags & 1) != 0);
    assert(hal_changed == true);
    assert(cfg.charge_mode == MODE_CC);
    assert(cfg.cc_ma == 5500);

    /* Mock generic sysfs with ONLY input_suspend -> verify strictly NOT marked as bypass */
    char p[512];
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/battery", sys_p);
    mkdir_p(p);
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/usb", sys_p);
    mkdir_p(p);
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/wireless", sys_p);
    mkdir_p(p);

    snprintf(p, sizeof(p), "%s/sys/class/power_supply/battery/temp", sys_p); write_str(p, "350");
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/battery/capacity", sys_p); write_str(p, "55");
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/battery/voltage_now", sys_p); write_str(p, "4100000");
    char current_p[512];
    snprintf(current_p, sizeof(current_p), "%s/sys/class/power_supply/battery/current_now", sys_p);
    write_str(current_p, "40000");
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/battery/status", sys_p); write_str(p, "Charging");
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/usb/online", sys_p); write_str(p, "1");
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/wireless/online", sys_p); write_str(p, "0");
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/battery/input_suspend", sys_p); write_str(p, "0");
    /* Make constant_charge_current 0444 read-only to verify mode-bit check rejects it even under root */
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/battery/constant_charge_current", sys_p);
    write_str(p, "0");
    chmod(p, 0444);
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/battery/constant_charge_current_max", sys_p);
    write_str(p, "9000000");
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/wireless/current_max", sys_p); write_str(p, "3000000");

    /* Disable override to test auto:generic_psy */
    cfg.hal_override_enable = 0;
    cp_hal_t hal;
    snprintf(p, sizeof(p), "%s/runtime", mod_p); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/proc/sys/kernel/random", sys_p); mkdir_p(p);
    snprintf(p, sizeof(p), "%s/proc/sys/kernel/random/boot_id", sys_p);
    write_str(p, "00000000-0000-0000-0000-000000000001");
    hal_init(&hal, mod_p, sys_p);
    hal_probe(&hal, &cfg);
    assert(strcmp(hal.backend_name, "auto:generic_psy") == 0);
    assert((hal.caps & HAL_CAP_WIRED_CURR) != 0);
    assert(strstr(hal.wired_node, "constant_charge_current_max") != NULL);
    assert((hal.caps & HAL_CAP_WIRELESS_CURR) != 0);
    assert((hal.caps & HAL_CAP_INPUT_SUSPEND) != 0);
    assert((hal.caps & HAL_CAP_TRUE_BYPASS) == 0);
    assert((hal.caps & HAL_CAP_PSEUDO_BYPASS) == 0);

    /* 40 mA is below the polarity learning threshold, even while Charging. */
    sensor_snapshot_t sens;
    assert(hal_read_sensors(&hal, &sens) == 0);
    assert(sens.current_valid && sens.raw_current == 40000);
    assert(sens.voltage_mv == 4100);
    assert(sens.charge_ma == 40 && sens.power_mw == 164);
    assert(hal.current_sign_hint == 0);

    /* Learn the negative charging polarity from a higher-current sample. */
    write_str(current_p, "-5000000");
    assert(hal_read_sensors(&hal, &sens) == 0);
    assert(sens.charge_ma == 5000 && sens.power_mw == 20500);
    assert(hal.current_sign_hint == -1);

    write_str(current_p, "-40000");
    assert(hal_read_sensors(&hal, &sens) == 0);
    assert(sens.current_valid && sens.raw_current == -40000);
    assert(sens.charge_ma == 40 && sens.power_mw == 164);

    write_str(current_p, "40000");
    assert(hal_read_sensors(&hal, &sens) == 0);
    assert(sens.charge_ma == -40 && sens.power_mw == -164);

    write_str(current_p, "0");
    assert(hal_read_sensors(&hal, &sens) == 0);
    assert(sens.current_valid && sens.raw_current == 0);
    assert(sens.charge_ma == 0 && sens.power_mw == 0);

    write_str(current_p, "-5000000");
    assert(hal_read_sensors(&hal, &sens) == 0);

    /* Generic candidates are diagnostic only, even if a caller omits Dry-Run. */
    engine_decision_t dec;
    memset(&dec, 0, sizeof(dec));
    dec.state = ARB_THERMAL;
    dec.target_ma = 4000;
    assert(!hal_has_writable_control(&hal));
    assert(hal_apply_decision(&hal, &cfg, &sens, &dec, 99.0, false) == 0);
    char rb[64];
    snprintf(p, sizeof(p), "%s/sys/class/power_supply/battery/constant_charge_current_max", sys_p);
    read_str(p, rb, sizeof(rb));
    assert(!strcmp(rb, "9000000") && !hal.touched_hardware);

    /* A partial profile must not silently acquire stop or wireless controls. */
    char profile[512];
    snprintf(profile, sizeof(profile), "%s/profiles", mod_p); mkdir_p(profile);
    snprintf(profile, sizeof(profile), "%s/profiles/%s.conf", mod_p, hal.device);
    write_str(profile, "WIRED_NODE=/sys/class/power_supply/battery/constant_charge_current_max\nWIRED_UNIT=uA\n");
    assert(!hal_probe(&hal, &cfg) && hal_has_writable_control(&hal));
    assert(hal.caps == HAL_CAP_WIRED_CURR && !hal.stop_node[0] && !hal.wireless_node[0]);
    write_str(profile, "WIRED_NODE=/sys/class/power_supply/battery/constant_charge_current_max\nWIRED_UNIT=uA\n"
                       "WIRELESS_NODE=/sys/class/power_supply/wireless/current_max\nWIRELESS_UNIT=uA\n");
    assert(!hal_probe(&hal, &cfg) && hal_has_writable_control(&hal));
    /* Apply decision, simulate OEM drift, then restore defaults. */
    assert(hal_apply_decision(&hal, &cfg, &sens, &dec, 100.0, false) == 0);
    read_str(p, rb, sizeof(rb));
    assert(strcmp(rb, "4000000") == 0);

    /* Simulate OEM thermal daemon overwriting node to 2500000 behind our back */
    write_str(p, "2500000");
    assert(hal_read_sensors(&hal, &sens) == 0);
    assert(sens.wired_readback == 2500000);
    assert(hal_apply_decision(&hal, &cfg, &sens, &dec, 103.0, false) != 0);
    assert(hal.restore_yielded);
    hal_restore_defaults(&hal, false);
    read_str(p, rb, sizeof(rb));
    assert(strcmp(rb, "2500000") == 0);
    puts("PASS: live OEM thermal takeover retains the lower limit");
    hal.restore_yielded = false;
    write_str(p, "9000000");

    sensor_snapshot_t source;
    assert(hal_read_source(&hal, &source) == 0 && source.src == CHG_SRC_WIRED);
    assert(!source.valid && !source.current_valid && source.wired_readback == -1);
    assert(hal_finish_sample(&hal, &source) == 0 && source.valid);
    assert(source.wired_readback == 9000000 && source.wireless_readback == -1);

    /* USB takes priority, but each poll must notice unplug and reconnect. */
    char usb[512], wireless[512];
    snprintf(usb, sizeof(usb), "%s/sys/class/power_supply/usb/online", sys_p);
    snprintf(wireless, sizeof(wireless), "%s/sys/class/power_supply/wireless/online", sys_p);
    write_str(wireless, "1\n");
    assert(!hal_read_source(&hal, &source) && source.src == CHG_SRC_WIRED);
    assert(!strcmp(source.status, "Charging"));
    write_str(usb, "0\n");
    assert(!hal_read_sensors(&hal, &source) && source.src == CHG_SRC_WIRELESS);
    assert(source.wireless_readback == 3000000 && source.wired_readback == -1);
    assert(unlink(usb) == 0);
    assert(!hal_read_source(&hal, &source) && source.src == CHG_SRC_WIRELESS);
    write_str(usb, "1\n");
    assert(!hal_read_source(&hal, &source) && source.src == CHG_SRC_WIRED);
    write_str(wireless, "0\n");

    /* A failed release must not lift the current ceiling or forget the bypass. */
    snprintf(hal.bypass_node, sizeof(hal.bypass_node), "%s", sys_p); /* directory: write fails */
    snprintf(hal.bypass_off_val, sizeof(hal.bypass_off_val), "0");
    hal.applied_bypass = true;
    dec.target_ma = 1200;
    assert(hal_apply_decision(&hal, &cfg, &sens, &dec, 103.5, false) != 0);
    assert(hal.applied_wired_ma == 1200);
    dec.target_ma = 6000;
    assert(hal_apply_decision(&hal, &cfg, &sens, &dec, 104, false) != 0);
    assert(hal.applied_bypass && !strcmp(hal.bypass_result, "disable_failed"));
    read_str(p, rb, sizeof(rb));
    assert(!strcmp(rb, "1200000"));
    dec.target_ma = 1000;
    assert(hal_apply_decision(&hal, &cfg, &sens, &dec, 105, false) != 0);
    read_str(p, rb, sizeof(rb));
    assert(!strcmp(rb, "1000000"));
    sens.src = CHG_SRC_NONE;
    hal_apply_decision(&hal, &cfg, &sens, &dec, 106, false);
    assert(hal.applied_bypass);
    write_str(games_p, "1");
    struct stat game_stat;
    assert(!stat(games_p, &game_stat));
    hal.bypass_identity = (limit_origin_t){.dev=game_stat.st_dev, .ino=game_stat.st_ino};
    strcpy(hal.bypass_on_val, "1");
    snprintf(hal.bypass_node, sizeof(hal.bypass_node), "%s", games_p);
    hal_apply_decision(&hal, &cfg, &sens, &dec, 107, false);
    assert(!hal.applied_bypass && !strcmp(hal.bypass_result, "disable_ok"));

    /* A quick wake should not reuse the previous 12-second idle cache. */
    cp_scene_t sc;
    scene_init(&sc, sys_p);
    snprintf(p, sizeof(p), "%s/sys/class/backlight/panel0-backlight", sys_p);
    mkdir_p(p);
    snprintf(p, sizeof(p), "%s/sys/class/backlight/panel0-backlight/brightness", sys_p);
    write_str(p, "100");
    assert(scene_get_screen(&sc, 120, false) == SCREEN_INTERACTIVE);
    write_str(p, "0");
    assert(scene_get_screen(&sc, 121, false) == SCREEN_IDLE);
    write_str(p, "100");
    assert(scene_get_screen(&sc, 122, false) == SCREEN_INTERACTIVE);
    write_str(p, "0\r\n100\n");
    assert(scene_get_screen(&sc, 123, true) == SCREEN_IDLE);
    write_str(p, "");
    assert(scene_get_screen(&sc, 124, true) == SCREEN_UNKNOWN);
    assert(unlink(p) == 0);
    assert(scene_get_screen(&sc, 125, true) == SCREEN_UNKNOWN);

    /* Cleanup temp dir */
    char rm_cmd[600];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf '%s'", tmpdir);
    assert(system(rm_cmd) == 0);

    printf("PASS: config hot-reload, HAL auto-probe, input_suspend isolation & restore\n");
}

static void test_scene_focus_parser_and_exec_timeout(void) {
    char pkg[CP_MAX_PKG_LEN];

    /* Regression: system windows containing '}' or ')' without '/' must NOT infinite-loop! */
    scene_extract_pkg_from_focus_line("  mCurrentFocus=Window{a1b2c3d u0 NotificationShade}", pkg, sizeof(pkg));
    assert(pkg[0] == '\0');
    scene_extract_pkg_from_focus_line("  mCurrentFocus=Window{deadbeef u0 StatusBar}", pkg, sizeof(pkg));
    assert(pkg[0] == '\0');
    scene_extract_pkg_from_focus_line("  mCurrentFocus=Window{1234 u0 PopupWindow:abcd)}", pkg, sizeof(pkg));
    assert(pkg[0] == '\0');
    scene_extract_pkg_from_focus_line("  mCurrentFocus=null", pkg, sizeof(pkg));
    assert(pkg[0] == '\0');
    scene_extract_pkg_from_focus_line("}}})))(((,,,===", pkg, sizeof(pkg));
    assert(pkg[0] == '\0');

    /* Valid foreground apps and ActivityRecord formats */
    scene_extract_pkg_from_focus_line(
        "  mCurrentFocus=Window{7f3a1b u0 com.miHoYo.Yuanshen/com.miHoYo.GetMobileInfo.MainActivity}",
        pkg, sizeof(pkg));
    assert(strcmp(pkg, "com.miHoYo.Yuanshen") == 0);

    scene_extract_pkg_from_focus_line(
        "  mFocusedApp=ActivityRecord{99aa11 u0 com.tencent.tmgp.sgame/.SGameActivity t42}",
        pkg, sizeof(pkg));
    assert(strcmp(pkg, "com.tencent.tmgp.sgame") == 0);

    assert(scene_user_from_focus_line("mCurrentFocus=Window{abcd u10 com.a.b/.A}", "com.a.b") == 10);
    assert(scene_user_from_focus_line("mFocusedApp=u0 com.a.b/.B", "com.a") == -1);
    assert(scene_user_from_focus_line("mFocusedApp=com.a.b/.A", "com.a.b") == -1);

    /* Verify exec timeout kills a stalled child promptly instead of blocking forever */
    double t0 = scene_monotonic_sec();
    char out[64];
    const char *hang_argv[] = {"sleep", "10", NULL};
    int rc = cp_exec_capture_timeout(hang_argv, out, sizeof(out), 250);
    double elapsed = scene_monotonic_sec() - t0;
    assert(rc == -1);
    assert(elapsed < 1.5);

    printf("PASS: scene focus parser (no '}' spin) & exec timeout enforcement (%.2fs)\n", elapsed);
}

static void test_recovery(void) {
    cp_config_t cfg;
    config_init_defaults(&cfg);
    cfg.wall_screen_on_deci = 435;
    cfg.max_ma_screen_on = 9000;
    for (int interval = 1; interval <= 6; interval++) {
        cp_engine_t e;
        engine_init(&e);
        engine_input_t in = {.src=CHG_SRC_WIRED, .screen=SCREEN_INTERACTIVE, .soc=65,
            .fg_pkg="", .hal_caps=HAL_CAP_WIRED_CURR | HAL_CAP_CHARGE_DISABLE,
            .hal_wired_max_ma=8250, .temp_deci_c=400};
        e.thermally_throttled = true;
        e.thermal_ma = 1000;
        int previous = 1000, last = -100;
        for (int t = 0; t <= 210; t += interval) {
            in.now_s = t;
            engine_decision_t d = engine_step(&e, &cfg, &in);
            assert(d.target_ma >= previous && d.target_ma <= 8250);
            if (t < 50) assert(d.target_ma == 1000);
            if (d.thermal_step_ma) {
                int high = previous >= 6000;
                assert(t - last >= (high ? 12 : 9));
                assert(d.thermal_step_ma <= (high ? 800 : 1000));
                last = t;
            }
            previous = d.target_ma;
        }
        assert(previous == 8250 && !e.thermally_throttled);
        in.now_s = 215;
        in.temp_deci_c = cfg.hard_cutoff_deci;
        engine_decision_t d = engine_step(&e, &cfg, &in);
        assert(d.state == ARB_HARD_CUTOFF && d.want_charge_stop && d.target_ma == cfg.min_safe_ma);
    }
    /* Exact lower-edge margins, with a 3s sampling interval. */
    const int temps[] = {425, 424, 415, 405};
    const int rises[] = {0, 400, 750, 1000};
    const int waits[] = {0, 15, 12, 9};
    for (int i = 0; i < 4; ++i) {
        cp_engine_t e;
        engine_init(&e);
        e.thermally_throttled = true;
        e.thermal_ma = 1000;
        e.last_tighten_s = 60;
        engine_input_t in = {.src=CHG_SRC_WIRED, .screen=SCREEN_INTERACTIVE, .soc=65,
            .fg_pkg="", .temp_deci_c=temps[i]};
        for (int t = 0; t <= 60 + waits[i]; t += 3) {
            in.now_s = t;
            engine_decision_t d = engine_step(&e, &cfg, &in);
            assert(d.thermal_step_ma == (t == 60 + waits[i] ? rises[i] : 0));
        }
    }
    puts("PASS: recovery tiers, cadence, ceiling and hard cutoff");
}

static void test_final_current_limits(void) {
    cp_config_t cfg;
    config_init_defaults(&cfg);
    cp_engine_t eng;
    engine_init(&eng);
    cp_session_override_t session = CP_SESSION_OVERRIDE_EMPTY;
    session.amp_ma = 500;
    engine_input_t in = {.session=&session, .src=CHG_SRC_WIRED, .soc=50, .temp_deci_c=330,
        .fg_pkg="", .hal_caps=HAL_CAP_WIRED_CURR | HAL_CAP_TRUE_BYPASS};
    engine_decision_t d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_THERMAL && d.target_ma == 500 && d.session_active);
    cfg.bypass_manual = 1;
    d = engine_step(&eng, &cfg, &in);
    assert(d.want_bypass && d.target_ma == 500);
    cfg.bypass_manual = 0;
    in.session = NULL;
    cfg.night_enable = 1;
    cfg.night_start_min = 1380;
    cfg.night_end_min = 420;
    cfg.night_max_ma = 500;
    cfg.soc_limit_enable = 1;
    cfg.soc_max = 80;
    in.soc = 85;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_SOC_LIMIT_BYPASS && d.want_bypass && d.target_ma == 500);
    in.local_min_of_day = 420;
    in.hal_wired_max_ma = 700;
    assert(engine_step(&eng, &cfg, &in).target_ma == 700);
    in.hal_wired_max_ma = 0;
    assert(engine_step(&eng, &cfg, &in).target_ma == cfg.bypass_pseudo_ma);
    in.local_min_of_day = 0;
    in.temp_deci_c = cfg.hard_cutoff_deci;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_HARD_CUTOFF && !d.want_charge_stop && d.target_ma == 500);
    in.hal_caps |= HAL_CAP_CHARGE_DISABLE;
    d = engine_step(&eng, &cfg, &in);
    assert(d.state == ARB_HARD_CUTOFF && d.want_charge_stop && d.target_ma == 500);
    engine_init(&eng);
    cfg.night_enable = 0;
    in.temp_deci_c = 330;
    in.soc = 50;
    in.hal_wired_max_ma = 700;
    assert(engine_step(&eng, &cfg, &in).target_ma == 700);
    in.src = CHG_SRC_WIRELESS;
    in.hal_wireless_max_ma = 800;
    assert(engine_step(&eng, &cfg, &in).target_ma == 800);
    in.src = CHG_SRC_NONE;
    assert(engine_step(&eng, &cfg, &in).target_ma == -1);
    puts("PASS: session, night and channel ceilings survive protective and bypass decisions");
}

#ifdef CP_LIMIT_TEST
#include <sys/wait.h>
#include <errno.h>
static int record_fault;
ssize_t record_write(int fd, const void *data, size_t size) {
    if (record_fault == ENOSPC) { errno = ENOSPC; return -1; }
    return write(fd, data, record_fault ? size / 2 : size);
}
static int crash_phase, corrupt_phase;
static const char *corrupt_path;
static const char *takeover_path;
static const char *async_path, *async_old, *async_new;
static int reads;
void limit_test_point(int phase) {
    if (phase >= 4 && phase <= 7 && async_path) {
        ++reads;
        if (phase == 4) write_str(async_path, async_old);
        if (phase == 6 && async_new) write_str(async_path, async_new);
    }
    if (phase == corrupt_phase && corrupt_path) write_str(corrupt_path, "broken");
    if (phase == crash_phase) _exit(80 + phase);
    if ((phase == 1 || phase == 8) && takeover_path) write_str(takeover_path, "300000");
}

#include "../tools/thermal_mock.h"

static void test_tide_trial(cp_hal_t clean, cp_config_t cfg, bool wired) {
    strcpy(clean.backend_name, "mock");
    cp_hal_t h = clean;
    h.wired_hw_max_ma = 12000;
    h.wireless_hw_max_ma = 5000;
    cfg.min_safe_ma = wired ? 1000 : 800;
    int max = wired ? 12000 : 5000;
    charge_src_t src = wired ? CHG_SRC_WIRED : CHG_SRC_WIRELESS;
    char *path = wired ? h.wired_node : h.wireless_node;
    const char *original = wired ? "12500000" : "5500";
    write_str(path, original);
    tide_grant_t grant = {.device="synthetic", .model="mock", .firmware="test-1", .backend="mock", .node=path,
        .source=src, .unit_ua=wired, .limit_verified=true, .restore_verified=true,
        .floor_ma=cfg.min_safe_ma, .max_ma=max, .generation=7};
    strcpy(h.device, grant.device);
    strcpy(h.model, grant.model);
    sensor_snapshot_t sens = {.src=src, .valid=true, .current_valid=true, .charge_ma=max,
                               .temp_deci_c=390, .soc=35};
    engine_input_t in = {.src=src, .screen=SCREEN_IDLE, .soc=35, .current_ma=max,
                         .temp_deci_c=390, .now_s=100, .hal_caps=h.caps,
                         .hal_wired_max_ma=12000, .hal_wireless_max_ma=5000};
    cp_engine_t engine;
    engine_init(&engine);
    engine_decision_t d = engine_step(&engine, &cfg, &in);
    assert(d.state == ARB_THERMAL && d.target_ma == max);
    tide_trial_t trial = {0};
#define POLL(dec) tide_trial_poll(&trial, &h, &cfg, &grant, "test-1", 7, &sens, &in, dec, false)
    assert(tide_admitted(&h, &grant, "test-1", &cfg, 7, src, false));
    assert(!tide_admitted(&h, &grant, NULL, &cfg, 7, src, false));
    assert(!POLL(&d)); /* No lease before an independently confirmed engine command. */
    assert(!hal_apply_decision(&h, &cfg, &sens, &d, 99, false));
    assert(h.limit_confirmed && h.touched_hardware);
    for (int i=0; i<23; ++i) {
        tide_grant_t bad = grant;
        cp_hal_t other = h;
        engine_decision_t blocked = d;
        switch (i) {
            case 0: bad.restore_verified=false; break;
            case 1: bad.limit_verified=false; break;
            case 2: bad.firmware="test-2"; break;
            case 3: bad.device="other"; break;
            case 4: bad.model="other"; break;
            case 5: bad.source=wired ? CHG_SRC_WIRELESS : CHG_SRC_WIRED; break;
            case 6: bad.unit_ua=!wired; break;
            case 7: bad.generation++; break;
            case 8: bad.node="unknown"; break;
            case 9: other.op_scope=OP_PJX_UNKNOWN; break;
            case 10: other.lease_blocked=true; break;
            case 11: other.restore_pending=true; break;
            case 12: other.applied_stop=true; break;
            case 13: blocked.want_bypass=true; break;
            case 14: blocked.want_charge_stop=true; break;
            case 15: blocked.state=ARB_HARD_CUTOFF; break;
            case 16: blocked.state=ARB_CC; break;
            case 17: other.sysfs_root[0]=0; break;
            case 18: break; /* observation */
            case 19: break; /* no grant */
            case 20: bad.backend="other"; break;
            case 21: bad.max_ma--; break;
            case 22: bad.floor_ma++; break;
        }
        assert(!tide_trial_poll(&trial, &other, &cfg, i==19 ? NULL : &bad, "test-1", 7,
                                &sens, &in, &blocked, i==18));
        assert(!trial.lease.generation && !trial.state.reserve.cap_ma);
    }
    in.temp_deci_c = sens.temp_deci_c = wired ? 390 : 410;
    d = engine_step(&engine, &cfg, &in);
    int upstream = d.target_ma;
    assert(POLL(&d));
    int cap = trial.lease.confirmed_ma;
    assert(d.target_ma == upstream && cap < upstream && cap > cfg.min_safe_ma);
    assert(!POLL(&d)); /* repeated timestamp */
    char rb[64];
    read_str(path, rb, sizeof(rb));
    assert(atol(rb) == cap*(wired ? 1000L : 1L));
    sens.valid = false;
    in.now_s = 101;
    sens.src = CHG_SRC_NONE;
    assert(!POLL(NULL));
    sens.src = src;
    in.oplus_current = true;
    assert(!POLL(NULL));
    in.oplus_current = false;
    assert(!tide_trial_poll(&trial, &h, &cfg, &grant, "test-1", 8, &sens, &in, NULL, false));
    assert(POLL(NULL) && trial.lease.confirmed_ma == cap);
    in.now_s = 110;
    assert(POLL(NULL) && trial.lease.confirmed_ma == cfg.min_safe_ma);
    sens.valid = true;
    in.now_s = 111;
    in.current_ma = sens.charge_ma = cfg.min_safe_ma;
    assert(POLL(&d) && trial.lease.confirmed_ma == cfg.min_safe_ma);
    assert(!h.applied_stop && !h.applied_bypass);
    hal_restore_defaults(&h, false);
    read_str(path, rb, sizeof(rb));
    assert(!strcmp(rb, original) && !h.touched_hardware && !h.restore_pending);
    in.now_s = 112;
    assert(!POLL(&d));
    puts(wired ? "PASS: Tide wired grant, uA readback, timeout, recovery and restore" :
                 "PASS: Tide wireless grant, mA readback, timeout, recovery and restore");

    trial = (tide_trial_t){0};
    assert(!hal_apply_decision(&h, &cfg, &sens, &d, 113, false));
    in.now_s = 114;
    assert(POLL(&d));
    in.now_s = 125; /* Stalled loop: no synthetic failed reads before waking. */
    assert(POLL(&d) && trial.lease.confirmed_ma == cfg.min_safe_ma);
    double last_good = trial.state.reserve.last_good;
    cap = trial.lease.confirmed_ma;
    write_str(path, "300");
    in.now_s = 126;
    assert(!POLL(&d) && h.restore_yielded && trial.lease.blocked);
    assert(trial.state.reserve.last_good == last_good && trial.lease.confirmed_ma == cap);
    hal_restore_defaults(&h, false);
    read_str(path, rb, sizeof(rb));
    assert(!strcmp(rb, "300"));
    hal_acknowledge_yield(&h);
    puts("PASS: Tide rejects external takeover without speculative commit or stale restore");
    if (wired) {
        trial = (tide_trial_t){0};
        h = clean;
        h.wired_hw_max_ma = max;
        strcpy(h.device, grant.device);
        strcpy(h.model, grant.model);
        write_str(path, original);
        assert(!hal_apply_decision(&h, &cfg, &sens, &d, 127, false));
        char stale[32];
        snprintf(stale, sizeof(stale), "%d", d.target_ma*1000);
        async_path = path;
        async_old = stale;
        async_new = NULL;
        reads = 0;
        in.now_s = 128;
        assert(!POLL(&d) && reads == 4 && h.limit_unconfirmed && trial.lease.blocked);
        async_path = async_old = NULL;
        reads = 0;
        assert(!trial.lease.confirmed_ma && !trial.state.reserve.cap_ma);
        hal_restore_defaults(&h, false);
        read_str(path, rb, sizeof(rb));
        assert(!strcmp(rb, stale));
        hal_acknowledge_yield(&h);
        in.now_s = 129;
        assert(!POLL(&d));
        puts("PASS: Tide unconfirmed store blocks re-entry and never restores a stale baseline");
    }
#undef POLL
}

static void test_async_controls(cp_hal_t clean, cp_config_t *cfg) {
    sensor_snapshot_t sens = {.src=CHG_SRC_WIRED};
    engine_decision_t d = {.state=ARB_THERMAL, .target_ma=500};
    cp_hal_t h = clean;
    char rb[64];
    async_path = h.wired_node;
    write_str(async_path, "900000");
    async_old = "900000";
    async_new = "500000";
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 1, false));
    assert(reads == 3 && h.limit_confirmed && !strcmp(h.limit_command, "sent"));
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 2, false));
    assert(reads == 3 && !strcmp(h.limit_command, "unchanged"));
    d.target_ma = 600;
    reads = 0;
    async_old = "500000";
    async_new = NULL;
    assert(hal_apply_decision(&h, cfg, &sens, &d, 3, false));
    assert(h.limit_unconfirmed && h.restore_yielded && reads == 4 && h.applied_wired_ma < 0);
    async_path = NULL;
    hal_restore_defaults(&h, false);
    h = clean;
    hal_load_limits(&h);
    assert(h.restore_yielded && !h.restore_pending);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb, "500000"));
    hal_acknowledge_yield(&h);
    puts("PASS: delayed limit confirms once; rejected step cannot restore prior baseline on restart");

    async_path = h.wired_node;
    async_old = "320000";
    async_new = "600000";
    reads = 0;
    assert(hal_apply_decision(&h, cfg, &sens, &d, 4, false));
    assert(reads == 1 && h.restore_yielded && !h.limit_confirmed);
    hal_acknowledge_yield(&h);
    async_path = NULL;
    write_str(h.wired_node, "900000");
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 5, false));
    async_path = h.wired_node;
    async_old = "600000";
    async_new = NULL;
    hal_restore_defaults(&h, false);
    async_path = NULL;
    assert(h.restore_yielded && h.limit_unconfirmed && !h.restore_pending);
    h = clean;
    hal_load_limits(&h);
    assert(h.restore_yielded && !h.restore_pending);
    hal_acknowledge_yield(&h);
    puts("PASS: third-party lower value stops polling; delayed restore is not replayed");

    strcpy(clean.stop_node, clean.wireless_node);
    strcpy(clean.stop_on_val, "0");
    strcpy(clean.stop_off_val, "1");
    h = clean;
    d = (engine_decision_t){.state=ARB_HARD_CUTOFF, .want_charge_stop=true};
    write_str(h.stop_node, "0");
    assert(hal_apply_decision(&h, cfg, &sens, &d, 6, false));
    assert(h.switch_pending == 1 && !h.applied_stop && !strcmp(h.stop_result, "blocked"));
    hal_restore_defaults(&h, false);
    read_str(h.stop_node, rb, sizeof(rb));
    assert(!strcmp(rb, "0"));
    write_str(h.stop_node, "1");
    hal_load_limits(&h);
    assert(!h.switch_pending);
    puts("PASS: pre-existing system stop is never claimed or released");
    async_path = h.stop_node;
    write_str(async_path, "1");
    async_old = "1";
    async_new = "0";
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 6, false) && h.applied_stop);
    async_old = "0";
    async_new = NULL;
    d.state = ARB_THERMAL;
    d.want_charge_stop = false;
    assert(hal_apply_decision(&h, cfg, &sens, &d, 7, false));
    assert(h.switch_pending == 1 && h.applied_stop && !strcmp(h.stop_result, "disable_ok"));
    async_path = NULL;
    hal_restore_defaults(&h, false);
    read_str(h.stop_node, rb, sizeof(rb));
    assert(!strcmp(rb, "0"));
    h = clean;
    hal_load_limits(&h);
    assert(h.switch_pending == 1);
    write_str(h.stop_node, "1");
    hal_load_limits(&h);
    assert(!h.switch_pending);
    puts("PASS: inverted stop tolerates stale read; unconfirmed resume retains guard and never retries");

    strcpy(h.bypass_node, h.wireless_node);
    strcpy(h.bypass_on_val, "0");
    strcpy(h.bypass_off_val, "1");
    d.want_bypass = true;
    d.target_ma = 500;
    async_path = h.bypass_node;
    async_old = "1";
    assert(hal_apply_decision(&h, cfg, &sens, &d, 8, false));
    assert(h.switch_pending == 2 && !h.applied_bypass && !h.limit_command);
    async_path = NULL;
    hal_load_limits(&h);
    assert(!h.switch_pending);
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 9, false));
    char saved[CP_MAX_PATH+16];
    snprintf(saved, sizeof(saved), "%s.original", h.bypass_node);
    assert(!rename(h.bypass_node, saved));
    write_str(h.bypass_node, "0");
    cp_hal_t replaced = h;
    hal_restore_defaults(&replaced, false);
    read_str(h.bypass_node, rb, sizeof(rb));
    assert(replaced.switch_pending == 2 && !strcmp(rb, "0"));
    assert(!rename(saved, h.bypass_node));
    puts("PASS: release refuses a replacement switch inode even with the expected value");
    write_str(h.bypass_node, "1");
    assert(hal_apply_decision(&h, cfg, &sens, &d, 10, false));
    assert(h.switch_pending == 2);
    hal_restore_defaults(&h, false);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb, "500000"));
    h = clean;
    strcpy(h.bypass_node, h.wireless_node);
    strcpy(h.bypass_on_val, "0");
    strcpy(h.bypass_off_val, "1");
    hal_load_limits(&h);
    assert(!h.switch_pending && h.restore_pending);
    hal_restore_defaults(&h, false);
    puts("PASS: unconfirmed bypass and live switch drift block dependent limit writes and release");
}

static void test_record_faults(cp_hal_t clean, cp_config_t *cfg) {
    sensor_snapshot_t s = {.src=CHG_SRC_WIRED};
    char rb[64];
    for (int i = 0; i < 2; ++i) {
        cp_hal_t h = clean;
        engine_decision_t d = {.state=ARB_THERMAL, .target_ma=500};
        write_str(h.wired_node, "900000");
        record_fault = i ? ENOSPC : 1;
        assert(hal_apply_decision(&h, cfg, &s, &d, 1, false));
        read_str(h.wired_node, rb, sizeof(rb));
        assert(!strcmp(rb, "900000") && !h.touched_hardware);
        record_fault = 0;
        assert(!hal_apply_decision(&h, cfg, &s, &d, 2, false));
        record_fault = i ? ENOSPC : 1;
        d.target_ma = 400;
        assert(hal_apply_decision(&h, cfg, &s, &d, 3, false));
        read_str(h.wired_node, rb, sizeof(rb));
        assert(!strcmp(rb, "500000") && h.applied_wired_ma == 500);
        h = clean;
        hal_load_limits(&h);
        assert(h.restore_pending && !h.lease_blocked);
        hal_restore_defaults(&h, false);
        read_str(h.wired_node, rb, sizeof(rb));
        assert(!strcmp(rb, "900000") && !h.restore_pending);
        strcpy(h.stop_node, h.wireless_node);
        strcpy(h.stop_on_val, "1");
        strcpy(h.stop_off_val, "0");
        write_str(h.stop_node, "0");
        d = (engine_decision_t){.state=ARB_HARD_CUTOFF, .want_charge_stop=true};
        assert(hal_apply_decision(&h, cfg, &s, &d, 4, false));
        read_str(h.stop_node, rb, sizeof(rb));
        assert(!strcmp(rb, "0") && !h.applied_stop);
        record_fault = 0;
    }
    puts("PASS: short record writes and ENOSPC block new limits and stop; committed baseline survives restart");
}

static void test_channel_guards(cp_hal_t clean, cp_config_t *cfg) {
    cp_hal_t h = clean;
    sensor_snapshot_t s = {.src=CHG_SRC_WIRED};
    engine_decision_t d = {.state=ARB_THERMAL, .target_ma=500};
    char rb[64], lease[CP_MAX_PATH+64], pending[CP_MAX_PATH+80];
    snprintf(lease, sizeof(lease), "%s/runtime/limit-wired.lease", h.moddir);
    snprintf(pending, sizeof(pending), "%s.pending", lease);
    const int phases[] = {1, 2, 8};
    for (size_t i = 0; i < sizeof(phases)/sizeof(*phases); ++i) {
        h = clean;
        write_str(h.wired_node, "900000");
        d.target_ma = 500;
        assert(!hal_apply_decision(&h, cfg, &s, &d, 1, false));
        corrupt_phase = phases[i];
        corrupt_path = pending;
        d.target_ma = 400;
        if (corrupt_phase == 8) hal_restore_defaults(&h, false);
        else assert(hal_apply_decision(&h, cfg, &s, &d, 2, false));
        corrupt_path = NULL;
        assert(h.lease_blocked);
        hal_restore_defaults(&h, false);
        h = clean;
        hal_load_limits(&h);
        assert(h.lease_blocked && !h.restore_pending);
        read_str(h.wired_node, rb, sizeof(rb));
        assert(!strcmp(rb, corrupt_phase == 2 ? "400000" : "500000"));
        assert(!unlink(pending));
        if (corrupt_phase == 1) assert(!unlink(lease));
    }
    puts("PASS: staged record corruption before store, after store and during release blocks replay");
    h = clean;
    d.target_ma = 500;
    write_str(h.wired_node, "900000");
    write_str(h.wireless_node, "1800");
    assert(!hal_apply_decision(&h, cfg, &s, &d, 1, false));
    s.src = CHG_SRC_WIRELESS;
    assert(!hal_apply_decision(&h, cfg, &s, &d, 2, false));
    write_str(pending, "broken");
    hal_restore_defaults(&h, false);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb, "500000") && h.lease_blocked);
    read_str(h.wireless_node, rb, sizeof(rb));
    assert(!strcmp(rb, "1800"));
    h = clean;
    hal_load_limits(&h);
    assert(h.lease_blocked && !h.restore_pending && !access(pending, F_OK));
    assert(!unlink(pending) && !unlink(lease));
    puts("PASS: corrupt pending record cannot be overwritten on release; independent channel restores");

    h = clean;
    s.src = CHG_SRC_WIRED;
    write_str(h.wired_node, "900000");
    assert(!hal_apply_decision(&h, cfg, &s, &d, 3, false));
    write_str(lease, "broken");
    d.target_ma = 700;
    assert(hal_apply_decision(&h, cfg, &s, &d, 4, false));
    hal_restore_defaults(&h, false);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb, "500000") && h.lease_blocked);
    read_str(lease, rb, sizeof(rb));
    assert(!strcmp(rb, "broken") && !unlink(lease));
    puts("PASS: damaged live lease blocks a step and release without erasing evidence");

    h = clean;
    write_str(h.wired_node, "900000");
    /* The link is resolved from its parent, not from a relative TMPDIR. */
    char *target = realpath(h.wired_node, NULL);
    assert(target && !unlink(h.wireless_node) && !symlink(target, h.wireless_node));
    free(target);
    for (int i = 0; i < 2; ++i) {
        h = clean;
        s.src = i ? CHG_SRC_WIRELESS : CHG_SRC_WIRED;
        assert(hal_apply_decision(&h, cfg, &s, &d, 5+i, false));
        read_str(h.wired_node, rb, sizeof(rb));
        assert(!strcmp(rb, "900000") && !h.touched_hardware);
    }
    assert(!unlink(h.wireless_node));
    puts("PASS: two channel names for one node cannot apply different units or own two leases");
}

static void test_late_driver(cp_hal_t clean, cp_config_t *cfg) {
    sensor_snapshot_t sens = {.src=CHG_SRC_WIRED};
    engine_decision_t d = {.state=ARB_THERMAL, .target_ma=500};
    char rb[64];
    /* A delayed store can still show the old confirmed value after process death. */
    for (int release=0; release<2; ++release) {
        cp_hal_t h = clean;
        write_str(h.wired_node, "900000");
        assert(!hal_apply_decision(&h, cfg, &sens, &d, 1, false));
        pid_t pid = fork();
        assert(pid >= 0);
        if (!pid) {
            async_path = h.wired_node;
            async_old = "500000";
            async_new = NULL;
            crash_phase = 7;
            if (release) hal_restore_defaults(&h, false);
            else {
                d.target_ma = 400;
                hal_apply_decision(&h, cfg, &sens, &d, 2, false);
            }
            _exit(1);
        }
        int status;
        assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 87);
        h = clean;
        hal_load_limits(&h);
        hal_restore_defaults(&h, false);
        read_str(h.wired_node, rb, sizeof(rb));
        assert(!strcmp(rb, "500000") && h.restore_yielded && !h.restore_pending);
        usleep(30000);
        const char *late = release ? "900000" : "400000";
        write_str(h.wired_node, late);
        h = clean;
        hal_load_limits(&h);
        hal_restore_defaults(&h, false);
        read_str(h.wired_node, rb, sizeof(rb));
        assert(!strcmp(rb, late) && h.restore_yielded && !h.restore_pending);
        hal_acknowledge_yield(&h);
        assert(!h.restore_yielded);
    }
    puts("PASS: late step and release after crash cannot replay a stale matching lease");
    cp_hal_t h = clean;
    write_str(h.wired_node, "500000");
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 3, false));
    assert(h.applied_wired_ma < 0 && !h.touched_hardware);
    hal_restore_defaults(&h, false);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb,"500000"));
    puts("PASS: pre-existing matching limit grants no release ownership");
    write_str(h.wired_node, "900000");
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 4, false));
    takeover_path = h.wired_node;
    hal_restore_defaults(&h, false);
    takeover_path = NULL;
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb, "300000") && h.restore_yielded && !h.restore_pending);
    write_str(h.wired_node, "500000");
    h = clean;
    hal_load_limits(&h);
    hal_restore_defaults(&h, false);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb, "500000") && h.restore_yielded && !h.restore_pending);
    hal_acknowledge_yield(&h);
    puts("PASS: observed takeover during release invalidates a later same-value match");

    h = clean;
    write_str(h.wired_node, "900000");
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 5, false));
    d.target_ma = 400;
    takeover_path = h.wired_node;
    assert(hal_apply_decision(&h, cfg, &sens, &d, 6, false));
    takeover_path = NULL;
    read_str(h.wired_node, rb, sizeof(rb));
    assert(h.restore_yielded && !strcmp(rb, "300000"));
    write_str(h.wired_node, "500000");
    hal_restore_defaults(&h, false);
    h = clean;
    hal_load_limits(&h);
    hal_restore_defaults(&h, false);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb, "500000") && h.restore_yielded && !h.restore_pending);
    hal_acknowledge_yield(&h);
    puts("PASS: observed takeover during a staged step revokes live and persisted ownership");
}

static void test_hot_bypass(cp_hal_t h, cp_config_t *cfg) {
    sensor_snapshot_t sens = {.src=CHG_SRC_WIRED};
    engine_decision_t d = {.state=ARB_BYPASS_ACTIVE, .want_bypass=true, .target_ma=500};
    strcpy(h.bypass_node, h.wireless_node);
    strcpy(h.bypass_on_val, "1");
    strcpy(h.bypass_off_val, "0");
    write_str(h.wired_node, "1500000");
    write_str(h.bypass_node, "0");
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 1, false));
    d = (engine_decision_t){.state=ARB_HARD_CUTOFF, .target_ma=1000};
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 2, false));
    assert(!h.applied_bypass && !strcmp(h.limit_command, "retained"));
    char rb[64];
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb, "500000"));
    puts("PASS: hard cutoff without a stop interface never raises an existing bypass ceiling");
    d = (engine_decision_t){.state=ARB_BYPASS_ACTIVE, .want_bypass=true, .target_ma=1200};
    assert(!hal_apply_decision(&h, cfg, &sens, &d, 3, false));
    write_str(h.bypass_node, "unexpected");
    d = (engine_decision_t){.state=ARB_HARD_CUTOFF, .target_ma=500, .want_charge_stop=true};
    assert(hal_apply_decision(&h, cfg, &sens, &d, 4, false));
    assert(h.switch_pending == 2 && h.applied_wired_ma == 500 && !h.applied_stop);
    hal_restore_defaults(&h, false);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb, "500000"));
    read_str(h.bypass_node, rb, sizeof(rb));
    assert(!strcmp(rb, "unexpected"));
    write_str(h.bypass_node, "0");
    h.applied_bypass = false;
    hal_load_limits(&h);
    assert(!h.switch_pending && h.restore_pending);
    hal_restore_defaults(&h, false);
    puts("PASS: lower thermal cap precedes uncertain bypass release and stays in place");
}

static void test_interrupted_limit(cp_hal_t clean, cp_config_t *cfg) {
    sensor_snapshot_t sens = {.src=CHG_SRC_WIRED};
    char rb[64];
    for (int existing = 0; existing <= 1; ++existing) {
        for (int phase = 1; phase <= 3; ++phase) {
            cp_hal_t h = clean;
            engine_decision_t dec = {.state=ARB_THERMAL, .target_ma=500};
            write_str(h.wired_node, "900000");
            if (existing) assert(!hal_apply_decision(&h, cfg, &sens, &dec, 1, false));
            pid_t pid = fork();
            assert(pid >= 0);
            if (!pid) {
                crash_phase = phase;
                dec.target_ma = 600;
                hal_apply_decision(&h, cfg, &sens, &dec, 2, false);
                _exit(1);
            }
            int status;
            assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 80 + phase);
            if (!existing && phase == 1) write_str(h.wired_node, "600000");
            h = clean;
            hal_load_limits(&h);
            hal_restore_defaults(&h, false);
            read_str(h.wired_node, rb, sizeof(rb));
            /* Even phase 1 cannot prove that a delayed store was never issued. */
            bool uncertain = phase != 3;
            assert(!h.restore_pending && !h.lease_blocked && h.restore_yielded == uncertain);
            const char *expected = existing && phase == 1 ? "500000" : uncertain ? "600000" : "900000";
            assert(!strcmp(rb, expected));
            h = clean;
            hal_load_limits(&h);
            assert(h.restore_yielded == uncertain && !h.restore_pending);
            hal_acknowledge_yield(&h);
            assert(!h.restore_yielded);
            h = clean;
            hal_load_limits(&h);
            assert(!h.restore_yielded && !h.restore_pending && !h.lease_blocked);
        }
    }
    puts("PASS: uncertain staged limit survives another restart until acknowledgement");
    puts("PASS: first store and step change interrupted before store, before commit and after commit");
    engine_decision_t dec = {.state=ARB_THERMAL, .target_ma=500};
    takeover_path = clean.wired_node;
    assert(hal_apply_decision(&clean, cfg, &sens, &dec, 3, false) != 0);
    takeover_path = NULL;
    read_str(clean.wired_node, rb, sizeof(rb));
    assert(clean.restore_yielded && !strcmp(rb, "300000"));
    hal_acknowledge_yield(&clean);
    puts("PASS: external writer during journal staging wins without replay");
}
#endif

static void test_limit_release(void) {
    char dir[CP_MAX_PATH], saved[CP_MAX_PATH];
    const char *tmp = getenv("TMPDIR");
    assert(tmp && *tmp);
    snprintf(dir, sizeof(dir), "%s/release_XXXXXX", tmp);
    assert(mkdtemp(dir));
    cp_config_t cfg;
    config_init_defaults(&cfg);
    cp_hal_t h;
    char runtime[CP_MAX_PATH], boot[CP_MAX_PATH];
    snprintf(runtime, sizeof(runtime), "%s/runtime", dir);
    mkdir_p(runtime);
    snprintf(boot, sizeof(boot), "%s/proc/sys/kernel/random", dir); mkdir_p(boot);
    snprintf(boot, sizeof(boot), "%s/proc/sys/kernel/random/boot_id", dir);
    write_str(boot, "00000000-0000-0000-0000-000000000001");
    hal_init(&h, dir, dir);
    h.control_configured = true;
    h.caps = HAL_CAP_WIRED_CURR | HAL_CAP_WIRELESS_CURR;
    h.wired_unit_ua = true;
    h.wireless_unit_ua = false;
    snprintf(h.wired_node, sizeof(h.wired_node), "%s/w", dir);
    snprintf(h.wireless_node, sizeof(h.wireless_node), "%s/q", dir);
    snprintf(saved, sizeof(saved), "%s/saved", dir);
#ifdef CP_LIMIT_TEST
    test_tide_trial(h, cfg, true);
    test_tide_trial(h, cfg, false);
    test_record_faults(h, &cfg);
    test_channel_guards(h, &cfg);
    test_late_driver(h, &cfg);
    test_hot_bypass(h, &cfg);
    test_interrupted_limit(h, &cfg);
    test_async_controls(h, &cfg);
#endif
    char rb[64];
    sensor_snapshot_t sens = {.src=CHG_SRC_WIRED};
    engine_decision_t dec = {.state=ARB_THERMAL, .target_ma=500};
    const char *bad[] = {"0", "-1", "700000junk", "999999999999999999999999999999"};
    for (size_t i=0; i<sizeof(bad)/sizeof(*bad); ++i) {
        write_str(h.wired_node, bad[i]);
        assert(hal_apply_decision(&h, &cfg, &sens, &dec, 1, false) != 0);
        read_str(h.wired_node, rb, sizeof(rb));
        assert(!strcmp(rb,bad[i]) && !h.touched_hardware);
    }
    write_str(h.wired_node, "700000");
    assert(!hal_apply_decision(&h, &cfg, &sens, &dec, 2, false));
    char lease[CP_MAX_PATH];
    snprintf(lease, sizeof(lease), "%s/limit-wired.lease", runtime);
    struct stat original, after;
    assert(!stat(lease, &original));
    for (int i=0; i<50; ++i) assert(!hal_apply_decision(&h, &cfg, &sens, &dec, 3+i, false));
    assert(!stat(lease, &after) && original.st_ino == after.st_ino);
    puts("PASS: steady target preserves committed record across 50 polls");
    write_str(h.wireless_node, "2200");
    sens.src = CHG_SRC_WIRELESS;
    assert(!hal_apply_decision(&h, &cfg, &sens, &dec, 3, false));
    assert(!rename(h.wired_node, saved) && !mkdir(h.wired_node, 0700));
    hal_restore_defaults(&h, false);
    assert(h.restore_pending && h.touched_hardware && h.applied_wired_ma == 500);
    assert(h.applied_wireless_ma == -1 && hal_probe(&h, &cfg) != 0);
    read_str(h.wireless_node, rb, sizeof(rb));
    assert(!strcmp(rb,"2200"));
    write_str(h.wireless_node,"1700");
    assert(!rmdir(h.wired_node) && !rename(saved, h.wired_node));
    hal_restore_defaults(&h, true);
    assert(h.restore_pending);
    assert(!chmod(h.wired_node, 0444));
    hal_restore_defaults(&h, false);
    assert(h.restore_pending);
    assert(!chmod(h.wired_node, 0600));
    hal_restore_defaults(&h, false);
    assert(!h.restore_pending && !h.touched_hardware && !h.restore_yielded);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(!strcmp(rb,"700000"));
    read_str(h.wireless_node, rb, sizeof(rb));
    assert(!strcmp(rb,"1700"));
    puts("PASS: failed release retains original per channel; low baseline, units, dry-run and retry");

    sens.src = CHG_SRC_WIRED;
    assert(!hal_apply_decision(&h, &cfg, &sens, &dec, 4, false));
    write_str(h.wired_node, "320000");
    hal_restore_defaults(&h, false);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(h.restore_yielded && !h.restore_pending && !strcmp(rb,"320000"));
    h.restore_yielded = false;
    write_str(h.wired_node, "900000");
    assert(!hal_apply_decision(&h, &cfg, &sens, &dec, 5, false));
    assert(!rename(h.wired_node, saved));
    write_str(h.wired_node, "500000");
    hal_restore_defaults(&h, false);
    read_str(h.wired_node, rb, sizeof(rb));
    assert(h.restore_yielded && !h.restore_pending && !strcmp(rb,"500000"));
    h.restore_yielded = false;
    h.applied_stop = h.applied_bypass = h.touched_hardware = true;
    snprintf(h.bypass_node, sizeof(h.bypass_node), "%s", dir);
    snprintf(h.stop_node, sizeof(h.stop_node), "%s/q", dir);
    strcpy(h.stop_off_val, "0");
    strcpy(h.bypass_off_val, "0");
    write_str(h.stop_node, "1");
    strcpy(h.stop_on_val, "1");
    strcpy(h.bypass_on_val, "1");
    assert(!stat(h.stop_node, &after));
    h.stop_identity = (limit_origin_t){.dev=after.st_dev, .ino=after.st_ino};
    write_str(h.wired_node, "1");
    assert(!stat(h.wired_node, &after));
    h.bypass_identity = (limit_origin_t){.dev=after.st_dev, .ino=after.st_ino};
    hal_restore_defaults(&h, false);
    read_str(h.stop_node, rb, sizeof(rb));
    assert(h.restore_pending && h.applied_bypass && h.applied_stop && !strcmp(rb,"1"));
    snprintf(h.bypass_node, sizeof(h.bypass_node), "%s/w", dir);
    hal_restore_defaults(&h, false);
    read_str(h.stop_node, rb, sizeof(rb));
    assert(!h.restore_pending && !h.applied_bypass && !h.applied_stop && !strcmp(rb,"0"));
    puts("PASS: failed bypass release does not resume a held stop");
    assert(!unlink(boot) && !rmdir(runtime));
    for (int i=0; i<4; i++) {
        *strrchr(boot, '/') = 0;
        assert(!rmdir(boot));
    }
    assert(!unlink(saved) && !unlink(h.wired_node) && !unlink(h.wireless_node) && !rmdir(dir));
    puts("PASS: release yields on changed readback or replacement node at the same path");
}

static void test_thermal_replay(void) {
    for (int game = 0; game <= 1; ++game) {
        cp_config_t cfg;
        config_init_defaults(&cfg);
        strcpy(cfg.games[0], "com.test.game");
        cfg.games_count = 1;
        cfg.game_policy = GAME_POLICY_CURRENT;
        cfg.bypass_temp_enable = 0;
        cp_engine_t eng;
        engine_init(&eng);
        engine_input_t in = {.src=CHG_SRC_WIRED, .screen=game ? SCREEN_INTERACTIVE : SCREEN_IDLE,
            .soc=45, .hal_caps=HAL_CAP_WIRED_CURR|HAL_CAP_CHARGE_DISABLE,
            .hal_wired_max_ma=12000, .fg_pkg=game ? cfg.games[0] : ""};
        int wall = game ? cfg.wall_screen_on_deci : cfg.wall_idle_deci;
        int last_drop = -100, last_rise = -100, drops = 0, rises = 0;
        for (int t = 0; t < 600; ++t) {
            /* Warm-up, hot plateau, cooling, then noise below the dead band. */
            in.now_s = 1000+t;
            in.temp_deci_c = wall + (t < 60 ? -15+t/2 : t < 180 ? 15 :
                t < 270 ? 15-(t-180)/2 : t < 480 ? -30 : -30+t%3-1);
            engine_decision_t d = engine_step(&eng, &cfg, &in);
            assert(!d.want_bypass && !d.want_charge_stop);
            assert(d.target_ma >= cfg.min_safe_ma && d.target_ma <= (game ? cfg.game_max_ma : 12000));
            if (t >= 120 && t < 180) assert(d.target_ma == cfg.min_safe_ma);
            if (d.thermal_step_ma < 0) {
                assert(t < 180 && !rises);
                if (d.pred.signal != PRED_TIGHTEN_RISE) {
                    assert(t-last_drop >= 6);
                    last_drop = t;
                }
                ++drops;
            } else if (d.thermal_step_ma > 0) {
                assert(t > 180 && t-last_rise >= 9 && t < 480);
                last_rise = t;
                ++rises;
            }
            if (t >= 460) assert(d.target_ma == (game ? cfg.game_max_ma : 12000));
        }
        assert(drops && rises);
        printf("PASS: 600s %s thermal replay: %d cuts, %d recoveries, no direction chatter\n",
               game ? "game" : "idle", drops, rises);
    }
}

static void test_fast_rise(void) {
    cp_config_t cfg;
    config_init_defaults(&cfg);
    cp_engine_t e;
    engine_init(&e);
    engine_input_t in = {.src=CHG_SRC_WIRED, .screen=SCREEN_IDLE, .soc=45,
        .hal_caps=HAL_CAP_WIRED_CURR|HAL_CAP_CHARGE_DISABLE, .hal_wired_max_ma=12000, .fg_pkg=""};
    for (int i = 0; i <= 14; ++i) {
        in.now_s = 100+i;
        in.temp_deci_c = 415 + i/2;
        engine_decision_t d = engine_step(&e, &cfg, &in);
        assert(d.target_ma == (i < 10 ? 12000 : 11000));
        if (i == 10) assert(d.pred.signal == PRED_TIGHTEN_RISE && d.thermal_step_ma == -1000);
    }
    in.now_s++;
    in.temp_deci_c = 440;
    assert(engine_step(&e, &cfg, &in).target_ma < 11000);
    in.now_s++;
    in.temp_deci_c = 470;
    engine_decision_t d = engine_step(&e, &cfg, &in);
    assert(d.state == ARB_HARD_CUTOFF && d.want_charge_stop && d.target_ma == cfg.min_safe_ma);
    for (int mode = 0; mode < 3; ++mode) {
        engine_reset_session(&e);
        for (int i = 0; i <= 10; ++i) {
            in.now_s = 200+i+(mode == 1 && i > 4 ? 5 : 0);
            in.temp_deci_c = mode == 0 ? (i == 10 ? 422 : 415) : (mode == 1 ? 415 : 380) + i/2;
            assert(engine_step(&e, &cfg, &in).target_ma == 12000);
        }
    }
    engine_reset_session(&e);
    for (int i = 0; i <= 49; ++i) {
        in.now_s = 300+i;
        in.temp_deci_c = 416 + (i*4)/30;
        engine_decision_t d = engine_step(&e, &cfg, &in);
        assert(d.target_ma == (i >= 30 ? 11000 : 12000));
    }
    puts("PASS: near-wall sustained rise pre-step, no spike/gap/cold trigger, no delay to upper or hard protection");
}

int main(void) {
    test_fast_rise();
    test_thermal_replay();
    test_limit_release();
    test_final_current_limits();
    test_recovery();
    test_night_cross_midnight();
    test_arbitration_priorities();
    test_manual_charge();
    test_cc_and_thermal_wall_toggle();
    test_temp_bypass_transitions();
    test_game_current_transitions();
    test_game_bypass_grace();
    test_config_hot_reload_and_hal_boundaries();
    test_scene_focus_parser_and_exec_timeout();
    return 0;
}
