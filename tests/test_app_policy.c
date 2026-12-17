#define _POSIX_C_SOURCE 200809L
#include "../src/app_policy.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static cp_config_t base;
static cp_app_result_t out;
static cp_app_policy_t *p;
static char root[CP_MAX_PATH];
#define RULES "app-rules.conf"
#define CLOUD "runtime/cloud-apps.tsv"
#define MARK "runtime/fresh-app-defaults"

static void write_text(const char *path, const char *s) {
    FILE *fp = fopen("replacement.tmp", "w");
    assert(fp && fputs(s, fp) >= 0 && fclose(fp) == 0);
    assert(rename("replacement.tmp", path) == 0);
}
static void resolve(const char *pkg, screen_state_t screen, double t) {
    app_policy_resolve(p, &base, CHG_SRC_WIRED, screen, pkg, t, &out);
}
static void foreground(const char *pkg) { resolve(pkg, SCREEN_INTERACTIVE, 100); }

static void test_precedence(void) {
    write_text(CLOUD, "com.Cloud game removed\r\ncom.Cloud image active\ncom.other read active\n"
                      "com.other image active\ncom.Old image active\ncom.History game removed\ncom.bad game typo\n");
    assert(app_policy_reload(p) == 1 && app_policy_has_entries(p));
    assert(app_policy_reload(p) == 0);
    foreground("com.Cloud");
    assert(!strcmp(out.category, "image") && !out.game_trigger && !out.prefer_bypass);
    foreground("com.History"); assert(!strcmp(out.category, "game") && out.game_trigger);
    foreground("com.Old");
    assert(!strcmp(out.category, "image") && !out.game_trigger && !out.prefer_bypass);
    foreground("com.other"); assert(!strcmp(out.category, "image"));
    foreground("com.cloud"); assert(!*out.pkg);
    foreground("com.bad"); assert(!*out.pkg);

    write_text(RULES, "order read image game\norder game game\napp com.Cloud CATEGORY navigation\n"
                      "category navigation WALL 520\ncategory navigation MAX_MA_WIRED 4800\n"
                      "category navigation MAX_MA_SCREEN_ON 3200\ncategory navigation CC_MA 3200\n"
                      "category navigation MODE cc\ncategory navigation CC_BYPASS_THERMAL_WALL 1\n"
                      "category navigation NIGHT_EXCEPTION 1\ncategory navigation BYPASS prefer\n"
                      "app com.Cloud MAX_MA_WIRED 8000\napp com.Cloud MAX_MA_SCREEN_ON 501\n"
                      "app com.Cloud MAX_MA_WIRELESS 3300\napp com.Cloud CC_MA 50000\n"
                      "app com.Cloud HARD_CUTOFF_TEMP 510\napp com.Cloud SOC_LIMIT_ENABLE 0\n"
                      "app com.Cloud BYPASS_MANUAL 0\napp com.Cloud MAX_MA_WIRED 0x1234\n"
                      "app com.Cloud ALLOW_PSEUDO 1 # explicitly permit\n"
                      "app com.Only NIGHT_EXCEPTION 1\napp com.Only BYPASS none\n"
                      "app com.Bad KEEP_MIN 241\napp com.Bad MODE typo\napp com.Bad WALL 400 extra\n");
    assert(app_policy_reload(p) == 1);
    foreground("com.Cloud");
    assert(!strcmp(out.pkg, "com.Cloud") && !strcmp(out.category, "navigation"));
    assert(out.managed && out.game_trigger && out.prefer_bypass && out.allow_pseudo);
    assert(out.cfg.wall_idle_deci == base.hard_cutoff_deci - 1 && out.cfg.wall_screen_on_deci == out.cfg.wall_idle_deci &&
           out.cfg.wall_wireless_deci == out.cfg.wall_idle_deci);
    assert(out.cfg.charge_mode == MODE_CC && out.explicit_cc_skip && out.cfg.cc_bypass_thermal_wall && out.cfg.cc_ma == 3200);
    assert(out.cfg.max_ma_wired == 8000 && out.cfg.max_ma_screen_on == 3200 && out.cfg.max_ma_wireless == 3300);
    assert(out.cfg.hard_cutoff_deci == base.hard_cutoff_deci && out.cfg.soc_limit_enable == base.soc_limit_enable &&
           out.cfg.bypass_manual == base.bypass_manual && out.cfg.min_safe_ma == base.min_safe_ma);
    assert(out.cfg.night_enable && !out.night_exception);
    foreground("com.other"); assert(!strcmp(out.category, "read") && !out.game_trigger);
    assert(out.cfg.cc_bypass_thermal_wall && !out.explicit_cc_skip);
    foreground("com.Old"); assert(!strcmp(out.category, "image") && !out.game_trigger);
    foreground("com.Only"); assert(!strcmp(out.pkg, "com.Only") && !*out.category && !out.cfg.night_enable && out.night_exception);
    assert(out.block_game_grace);
    foreground("com.Bad"); assert(!*out.pkg && !memcmp(&out.cfg, &base, sizeof(base)));
    write_text(RULES, "app com.Old DELETED 1\napp com.Old CATEGORY game\ncategory game ALLOW_PSEUDO 1\n");
    assert(app_policy_reload(p) == 1);
    foreground("com.Old"); assert(!*out.pkg && !out.game_trigger && !out.allow_pseudo);
    write_text(RULES, "app com.Old DELETED 0\napp com.Old CATEGORY game\ncategory game BYPASS none\n");
    assert(app_policy_reload(p) == 1);
    foreground("com.Old"); assert(!out.game_trigger && !out.prefer_bypass);
    base.game_policy = GAME_POLICY_CURRENT;
    foreground("com.Old"); assert(out.game_trigger && !out.prefer_bypass && !out.allow_pseudo);
    base.bypass_auto_game = 0;
    write_text(RULES, "app com.other BYPASS prefer\n"); assert(app_policy_reload(p) == 1);
    foreground("com.other"); assert(out.cfg.bypass_auto_game && out.cfg.game_policy == GAME_POLICY_BYPASS && out.game_trigger);
    assert(base.bypass_auto_game == 0 && base.game_policy == GAME_POLICY_CURRENT);
    base.game_policy = GAME_POLICY_BYPASS; base.bypass_auto_game = 1;
}

static void test_retention(void) {
    write_text(RULES, "category navigation KEEP_LOCKED 1\ncategory navigation KEEP_MIN 1\n"
                      "app com.Nav CATEGORY navigation\napp com.Other KEEP_LOCKED 1\n");
    assert(app_policy_reload(p) == 1);
    foreground("com.Nav"); assert(!strcmp(app_policy_retained_candidate(p), "com.Nav"));
    resolve("com.Stale", SCREEN_IDLE, 159); assert(!strcmp(out.pkg, "com.Nav") && out.retained);
    resolve("com.Nav", SCREEN_IDLE, 160); assert(!*out.pkg && !*app_policy_retained_candidate(p));
    foreground("com.Nav"); app_policy_note_active(p, 158);
    resolve(NULL, SCREEN_IDLE, 200); assert(out.retained);
    app_policy_note_ended(p); resolve(NULL, SCREEN_IDLE, 201); assert(!out.retained && !*out.pkg);
    foreground("com.Nav"); app_policy_note_active(p, 160); assert(!*app_policy_retained_candidate(p));
    foreground("com.Nav"); resolve(NULL, SCREEN_INTERACTIVE, 105);
    resolve("com.Nav", SCREEN_IDLE, 106); assert(!*out.pkg);
    foreground("com.Nav"); resolve("com.Nav", SCREEN_UNKNOWN, 103); assert(!*out.pkg);
    foreground("com.Nav"); resolve("com.Nav", SCREEN_IDLE, 99); assert(!*out.pkg);
    foreground("com.Nav"); resolve(NULL, SCREEN_IDLE, NAN); assert(!*out.pkg);
    foreground("com.Nav"); app_policy_resolve(p, &base, CHG_SRC_NONE, SCREEN_INTERACTIVE, "com.Nav", 104, &out);
    assert(!*out.pkg && !*app_policy_retained_candidate(p) && !memcmp(&base, &out.cfg, sizeof(base)));
    foreground("com.Other"); resolve(NULL, SCREEN_IDLE, 999); assert(out.retained);
    resolve(NULL, SCREEN_IDLE, 1000); assert(!*out.pkg);
    foreground("com.Nav");
    write_text(RULES, "app com.Nav KEEP_LOCKED 1\napp com.unrelated CATEGORY navigation\n");
    assert(app_policy_reload(p) == 1);
    resolve(NULL, SCREEN_IDLE, 110); assert(out.retained && !strcmp(out.pkg, "com.Nav"));
    resolve(NULL, SCREEN_IDLE, 400); assert(out.retained);
    write_text(RULES, "app com.Nav KEEP_LOCKED 1\napp com.Nav KEEP_MIN 1\n");
    assert(app_policy_reload(p) == 1);
    resolve(NULL, SCREEN_IDLE, 401); assert(!*out.pkg && !*app_policy_retained_candidate(p));
    foreground("com.Nav");
    write_text(RULES, "app com.Nav KEEP_LOCKED 0\n"); assert(app_policy_reload(p) == 1);
    resolve("com.Nav", SCREEN_IDLE, 105); assert(!*out.pkg);
    write_text(CLOUD, "# no cloud category for the legacy-only package\n");
    write_text(RULES, "category game KEEP_LOCKED 1\n"); assert(app_policy_reload(p) == 1);
    foreground("com.Old"); assert(!strcmp(app_policy_retained_candidate(p), "com.Old"));
    base.games_count = 0; /* source changed without local rules file changing */
    resolve(NULL, SCREEN_IDLE, 102); assert(!*out.pkg && !*app_policy_retained_candidate(p));
    base.games_count = 1;
}

static void test_cache_and_legacy(void) {
    assert(unlink(CLOUD) == 0 && unlink(RULES) == 0 && app_policy_reload(p) == 1);
    assert(!app_policy_has_entries(p));
    foreground("com.Old"); assert(!out.managed && out.prefer_bypass && out.allow_pseudo);
    write_text(MARK, ""); assert(app_policy_reload(p) == 1);
    foreground("com.Old"); assert(out.prefer_bypass && !out.allow_pseudo);
    write_text(RULES, "app com.Old ALLOW_PSEUDO 1\n"); assert(app_policy_reload(p) == 1);
    foreground("com.Old"); assert(out.allow_pseudo && out.managed);
    write_text(RULES, "app com.Old ALLOW_PSEUDO 0\n"); assert(app_policy_reload(p) == 1);
    foreground("com.Old"); assert(!out.allow_pseudo && out.managed && out.block_pseudo_grace);
    write_text(CLOUD, "com.cache read active\n"); assert(app_policy_reload(p) == 1);
    FILE *fp = fopen(CLOUD, "w"); assert(fp);
    for (int i = 0; i <= CP_APP_MAX_CLOUD_ROWS; i++) fprintf(fp, "com.n%d game active\n", i);
    assert(!fclose(fp));
    assert(app_policy_reload(p) == -1);
    foreground("com.cache"); assert(!strcmp(out.category, "read"));
    foreground("com.n12"); assert(!*out.pkg);
    fp = fopen(CLOUD, "w"); assert(fp);
    fputs("com.partial game active\n", fp); for (int i = 0; i < 5000; i++) fputc('x', fp);
    assert(!fclose(fp) && app_policy_reload(p) == -1);
    foreground("com.partial"); assert(!*out.pkg);
    assert(unlink(CLOUD) == 0 && unlink(RULES) == 0 && unlink(MARK) == 0);
    assert(app_policy_reload(p) == 1 && !app_policy_has_entries(p));
    foreground("com.cache"); assert(!*out.pkg);
}

static void test_rule_widths(void) {
    char pkg[CP_MAX_PKG_LEN] = "com.", cat[CP_APP_CATEGORY_LEN];
    memset(pkg + 4, 'x', sizeof(pkg) - 5);
    memset(cat, 'z', sizeof(cat) - 1); cat[sizeof(cat)-1] = '\0';
    FILE *fp = fopen(CLOUD, "w"); assert(fp);
    fprintf(fp, "b.b read removed\na.a game active\n%s %s active\nb.b image active\n", pkg, cat);
    assert(!fclose(fp));
    fp = fopen(RULES, "w"); assert(fp);
    fprintf(fp, "category %s CC_MA 25000\napp a.a CATEGORY global\napp %s CATEGORY %s\n"
                "app b.b CC_MA 1800\napp b.b CC_MA 65537\n", cat, pkg, cat);
    assert(!fclose(fp) && app_policy_reload(p) == 1);
    foreground(pkg); assert(!strcmp(out.category, cat) && out.cfg.cc_ma == 25000);
    foreground("a.a"); assert(!*out.category);
    foreground("b.b"); assert(!strcmp(out.category, "image") && out.cfg.cc_ma == 1800);
    write_text(RULES, "app b.b CATEGORY game\n");
    assert(app_policy_reload(p) == 1);
    foreground(pkg); assert(!strcmp(out.category, cat) && out.cfg.cc_ma == base.cc_ma);
    foreground("b.b"); assert(out.game_trigger);
    assert(!unlink(CLOUD) && !unlink(RULES));
}

static void test_many_cloud_categories(void) {
    FILE *fp = fopen(CLOUD, "w"); assert(fp);
    for (int i = 0; i < CP_APP_MAX_ORDER + 8; i++)
        fprintf(fp, "com.item%02d group%02d active\n", i, i);
    fputs("com.mix group00 active\ncom.mix group39 active\n", fp);
    assert(!fclose(fp));
    write_text(RULES, "order group39 game\n");
    assert(app_policy_reload(p) == 1);
    for (int i = 0; i < CP_APP_MAX_ORDER + 8; i++) {
        char pkg[32], cat[32];
        snprintf(pkg, sizeof(pkg), "com.item%02d", i);
        snprintf(cat, sizeof(cat), "group%02d", i);
        foreground(pkg); assert(!strcmp(out.category, cat));
    }
    foreground("com.mix"); assert(!strcmp(out.category, "group39"));
    write_text(RULES, "order game\n");
    assert(app_policy_reload(p) == 1);
    foreground("com.mix"); assert(!strcmp(out.category, "group00"));
    assert(!unlink(CLOUD) && !unlink(RULES));
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    int n = snprintf(root, sizeof(root), "%s/cp-policy-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    assert(n > 0 && (size_t)n < sizeof(root) && mkdtemp(root));
    char saved[4096]; assert(getcwd(saved, sizeof(saved)));
    assert(!chdir(root) && !mkdir("runtime", 0700));
    config_init_defaults(&base);
    strcpy(base.games[0], "com.Old"); base.games_count = 1;
    base.min_safe_ma = 1000; base.bypass_auto_game = base.night_enable = 1;
    base.cc_bypass_thermal_wall = 1;
    base.bypass_manual = base.soc_limit_enable = 1;
    p = app_policy_create("."); assert(p && app_policy_reload(p) == 1);
    test_precedence(); test_retention(); test_cache_and_legacy(); test_rule_widths();
    test_many_cloud_categories();
    app_policy_destroy(p);
    assert(!rmdir("runtime") && !chdir(saved) && !rmdir(root));
    puts("PASS: app policy precedence, validation, retention, cache, legacy");
    return 0;
}
