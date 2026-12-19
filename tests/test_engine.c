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
    assert(hal_apply_decision(&hal, &cfg, &sens, &dec, 103.0, false) == 0);
    read_str(p, rb, sizeof(rb));
    assert(strcmp(rb, "4000000") == 0);

    hal_restore_defaults(&hal, false);
    read_str(p, rb, sizeof(rb));
    assert(strcmp(rb, "9000000") == 0);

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
    hal.applied_wired_ma = 1200;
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

int main(void) {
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
