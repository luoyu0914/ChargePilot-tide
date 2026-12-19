#include "scene.h"
#include "exec_util.h"
#include "node_io.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static void trim_ws(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' || isspace((unsigned char)s[len - 1]))) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] && isspace((unsigned char)s[start])) start++;
    if (start > 0) memmove(s, s + start, len - start + 1);
}

static int read_file_line(const char *path, char *buf, size_t sz) {
    if (cp_read_node_line(path, buf, sz)) return -1;
    trim_ws(buf);
    return 0;
}

/* Android's date knows the system zone even in a statically linked daemon.
 * Retry failed reads without discarding a previously valid offset. */
static void refresh_tz_offset(cp_scene_t *sc, double now_s) {
    char buf[32];
    const char *argv[] = {"date", "+%z", NULL};
    sc->tz_refresh_s = now_s + 30;
    if (cp_exec_capture_timeout(argv, buf, sizeof(buf), 500) != 0) return;
    trim_ws(buf);
    if (strlen(buf) != 5 || (buf[0] != '+' && buf[0] != '-') ||
        strspn(buf + 1, "0123456789") != 4) return;
    int hh = (buf[1] - '0') * 10 + buf[2] - '0';
    int mm = (buf[3] - '0') * 10 + buf[4] - '0';
    if (hh > 14 || mm > 59 || (hh == 14 && mm)) return;
    sc->tz_offset_min = (buf[0] == '-' ? -1 : 1) * (hh * 60 + mm);
    sc->tz_initialized = true;
    sc->tz_refresh_s = now_s + 300;
}

void scene_init(cp_scene_t *sc, const char *sysfs_root) {
    if (!sc) return;
    memset(sc, 0, sizeof(*sc));
    if (sysfs_root && *sysfs_root) {
        snprintf(sc->sysfs_root, sizeof(sc->sysfs_root), "%s", sysfs_root);
    }
    sc->last_fg_user = -1;
    sc->last_screen = SCREEN_UNKNOWN;
    sc->last_screen_check_s = -1000.0;
    sc->last_fg_check_s = -1000.0;
    sc->last_fg_fallback_s = -1000.0;
}

double scene_monotonic_sec(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
    }
    return (double)time(NULL);
}

static screen_state_t parse_screen_token(const char *tok) {
    if (!tok || !*tok) return SCREEN_UNKNOWN;
    if (strcmp(tok, "interactive") == 0 || strcmp(tok, "Awake") == 0 || strcmp(tok, "1") == 0 || strcmp(tok, "on") == 0) {
        return SCREEN_INTERACTIVE;
    }
    if (strcmp(tok, "idle") == 0 || strcmp(tok, "Asleep") == 0 || strcmp(tok, "Dozing") == 0 || strcmp(tok, "0") == 0 || strcmp(tok, "off") == 0) {
        return SCREEN_IDLE;
    }
    return SCREEN_UNKNOWN;
}

static screen_state_t probe_backlight_screen(const cp_scene_t *sc) {
    char p[CP_MAX_PATH];
    char buf[64];
    static const char *const bl_paths[] = {
        "/sys/class/backlight/panel0-backlight/brightness",
        "/sys/class/leds/lcd-backlight/brightness",
        NULL
    };
    for (int i = 0; bl_paths[i]; i++) {
        if (sc->sysfs_root[0]) snprintf(p, sizeof(p), "%s%s", sc->sysfs_root, bl_paths[i]);
        else snprintf(p, sizeof(p), "%s", bl_paths[i]);
        if (read_file_line(p, buf, sizeof(buf)) == 0 && buf[0] != '\0') {
            long b = strtol(buf, NULL, 10);
            return (b > 0) ? SCREEN_INTERACTIVE : SCREEN_IDLE;
        }
    }

    /* Scan /sys/class/backlight entries dynamically */
    char dirp[CP_MAX_PATH];
    if (sc->sysfs_root[0]) snprintf(dirp, sizeof(dirp), "%s/sys/class/backlight", sc->sysfs_root);
    else snprintf(dirp, sizeof(dirp), "/sys/class/backlight");

    DIR *d = opendir(dirp);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (ent->d_name[0] == '.') continue;
            snprintf(p, sizeof(p), "%s/%s/brightness", dirp, ent->d_name);
            if (read_file_line(p, buf, sizeof(buf)) == 0 && buf[0] != '\0') {
                long b = strtol(buf, NULL, 10);
                closedir(d);
                return (b > 0) ? SCREEN_INTERACTIVE : SCREEN_IDLE;
            }
        }
        closedir(d);
    }
    return SCREEN_UNKNOWN;
}

screen_state_t scene_get_screen(cp_scene_t *sc, double now_s, bool refresh) {
    if (!sc) return SCREEN_UNKNOWN;

    /* Mock hooks for deterministic closed-loop testing */
    const char *env_sc = getenv("CP_MOCK_SCREEN");
    if (env_sc && *env_sc) {
        sc->last_screen = parse_screen_token(env_sc);
        return sc->last_screen;
    }
    if (sc->sysfs_root[0]) {
        char mp[CP_MAX_PATH];
        char buf[64];
        snprintf(mp, sizeof(mp), "%s/mock_screen", sc->sysfs_root);
        if (read_file_line(mp, buf, sizeof(buf)) == 0) {
            sc->last_screen = parse_screen_token(buf);
            return sc->last_screen;
        }
    }

    /* Fast path: if backlight sysfs reads 0, screen is guaranteed off (zero dumpsys overhead) */
    screen_state_t bl = probe_backlight_screen(sc);
    if (bl == SCREEN_IDLE) {
        sc->last_screen = SCREEN_IDLE;
        sc->last_screen_check_s = -1000.0; /* Recheck power immediately on wake. */
        return SCREEN_IDLE;
    }

    if (!refresh && (now_s - sc->last_screen_check_s) < 12.0 && sc->last_screen != SCREEN_UNKNOWN) {
        return sc->last_screen;
    }
    sc->last_screen_check_s = now_s;

    /* On real devices when backlight > 0 or unreadable, verify via dumpsys power (OLED AOD safe) */
    if (sc->sysfs_root[0] == '\0') {
        char line[256] = "";
        const char *argv[] = {"dumpsys", "power", NULL};
        if (cp_exec_capture_match(argv, "mWakefulness=", NULL, line, sizeof(line)) == 0) {
            if (strstr(line, "Awake") != NULL) {
                sc->last_screen = SCREEN_INTERACTIVE;
                return sc->last_screen;
            }
            if (strstr(line, "Asleep") != NULL || strstr(line, "Dozing") != NULL) {
                sc->last_screen = SCREEN_IDLE;
                return sc->last_screen;
            }
        }
    }

    if (bl != SCREEN_UNKNOWN) {
        sc->last_screen = bl;
        return bl;
    }

    if (refresh) sc->last_screen = SCREEN_UNKNOWN;
    return sc->last_screen;
}

static bool is_focus_delim(char c) {
    unsigned char uc = (unsigned char)c;
    return isspace(uc) || c == '{' || c == '}' || c == '(' || c == ')' || c == ',' || c == '=';
}

void scene_extract_pkg_from_focus_line(const char *line, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    out[0] = '\0';
    if (!line) return;

    /* Find token containing '/' like "com.example.game/com.example.MainActivity" */
    const char *p = line;
    while (*p) {
        while (*p && is_focus_delim(*p)) p++;
        if (!*p) break;

        const char *start = p;
        while (*p && !is_focus_delim(*p)) p++;
        size_t len = (size_t)(p - start);

        if (len > 4) {
            const char *slash = memchr(start, '/', len);
            if (slash && slash > start) {
                size_t pkg_len = (size_t)(slash - start);
                if (pkg_len >= 3 && pkg_len < out_sz && memchr(start, '.', pkg_len) != NULL) {
                    bool ok = true;
                    for (size_t i = 0; i < pkg_len; i++) {
                        char c = start[i];
                        if (!isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-') {
                            ok = false;
                            break;
                        }
                    }
                    if (ok) {
                        memcpy(out, start, pkg_len);
                        out[pkg_len] = '\0';
                        return;
                    }
                }
            }
        }
    }
}

/* Bind evidence to the exact `u<decimal> pkg/component` focus token pair.
 * Unknown dump formats must not extend a locked package lease. */
int scene_user_from_focus_line(const char *line, const char *pkg) {
    if (!line || !pkg || !*pkg) return -1;
    size_t len = strlen(pkg);
    for (const char *p = line; *p; ++p) {
        if (*p != 'u' || (p != line && !is_focus_delim(p[-1]))) continue;
        const char *q = p + 1;
        int id = 0;
        if (*q < '0' || *q > '9') continue;
        while (*q >= '0' && *q <= '9') {
            if (id > 100000) return -1;
            id = id * 10 + (*q++ - '0');
        }
        if (*q != ' ') continue;
        while (*q == ' ') ++q;
        if (!strncmp(q, pkg, len) && q[len] == '/') return id;
    }
    return -1;
}

typedef struct {
    char pkg[CP_MAX_PKG_LEN];
    int user;
    bool saw_current_focus;
} fg_scan_ctx_t;

static int fg_focus_line_cb(const char *line, void *vctx) {
    fg_scan_ctx_t *ctx = (fg_scan_ctx_t *)vctx;
    bool is_cur = (strstr(line, "mCurrentFocus=") != NULL);
    bool is_app = (!is_cur && strstr(line, "mFocusedApp=") != NULL);
    if (!is_cur && !is_app) return 0;

    char pkg[CP_MAX_PKG_LEN];
    scene_extract_pkg_from_focus_line(line, pkg, sizeof(pkg));

    if (is_cur) {
        ctx->saw_current_focus = true;
        if (pkg[0]) {
            ctx->user = scene_user_from_focus_line(line, pkg);
            snprintf(ctx->pkg, sizeof(ctx->pkg), "%s", pkg);
            return 1; /* Immediate hit: stop scanning and terminate child */
        }
        /* System overlay (e.g. NotificationShade) or null: keep scanning for mFocusedApp */
        return 0;
    }

    if (is_app && pkg[0]) {
        ctx->user = scene_user_from_focus_line(line, pkg);
        snprintf(ctx->pkg, sizeof(ctx->pkg), "%s", pkg);
        if (ctx->saw_current_focus) return 1;
    }
    return 0;
}

const char *scene_get_fg_pkg(cp_scene_t *sc, double now_s, bool need_fg, bool refresh) {
    if (!sc) return "";
    if (!need_fg) {
        sc->last_fg_pkg[0] = '\0';
        sc->last_fg_check_s = -1000.0; /* never reuse pre-lock focus after wake */
        return "";
    }

    const char *env_pkg = getenv("CP_MOCK_FG_PKG");
    if (env_pkg) {
        sc->last_fg_user = 0;
        snprintf(sc->last_fg_pkg, sizeof(sc->last_fg_pkg), "%s", env_pkg);
        return sc->last_fg_pkg;
    }
    if (sc->sysfs_root[0]) {
        char mp[CP_MAX_PATH];
        char buf[CP_MAX_PKG_LEN];
        snprintf(mp, sizeof(mp), "%s/mock_fg_pkg", sc->sysfs_root);
        if (read_file_line(mp, buf, sizeof(buf)) == 0) {
            sc->last_fg_user = 0;
            snprintf(sc->last_fg_pkg, sizeof(sc->last_fg_pkg), "%s", buf);
            return sc->last_fg_pkg;
        }
        sc->last_fg_pkg[0] = '\0';
        return "";
    }

    if (!refresh && (now_s - sc->last_fg_check_s) < 8.0) {
        return sc->last_fg_pkg;
    }
    sc->last_fg_check_s = now_s;
    sc->last_fg_pkg[0] = '\0';

    fg_scan_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));

    /* Prefer lightweight 'dumpsys window displays' (orders of magnitude cheaper than full dump) */
    const char *argv_disp[] = {"dumpsys", "window", "displays", NULL};
    int r = cp_exec_scan_lines(argv_disp, fg_focus_line_cb, &ctx, 2500);

    /* Fallback to 'dumpsys window windows' only if 'displays' failed, rate-limited to 60s */
    if (r < 0 && ctx.pkg[0] == '\0' && (now_s - sc->last_fg_fallback_s) >= 60.0) {
        sc->last_fg_fallback_s = now_s;
        const char *argv_win[] = {"dumpsys", "window", "windows", NULL};
        cp_exec_scan_lines(argv_win, fg_focus_line_cb, &ctx, 2500);
    }

    if (ctx.pkg[0]) {
        sc->last_fg_user = ctx.user;
        snprintf(sc->last_fg_pkg, sizeof(sc->last_fg_pkg), "%s", ctx.pkg);
    }
    return sc->last_fg_pkg;
}

int scene_get_local_min_of_day(cp_scene_t *sc, double now_s, bool refresh) {
    const char *env_min = getenv("CP_MOCK_LOCAL_MIN");
    if (env_min && *env_min) {
        int m = atoi(env_min);
        if (m >= 0 && m < 1440) return m;
    }
    if (sc && sc->sysfs_root[0]) {
        char mp[CP_MAX_PATH];
        char buf[32];
        snprintf(mp, sizeof(mp), "%s/mock_local_min", sc->sysfs_root);
        if (read_file_line(mp, buf, sizeof(buf)) == 0 && buf[0]) {
            int m = atoi(buf);
            if (m >= 0 && m < 1440) return m;
        }
    }

    if (!sc) return -1;
    if (refresh || now_s >= sc->tz_refresh_s) refresh_tz_offset(sc, now_s);
    if (!sc->tz_initialized) return -1;
    time_t local_sec = time(NULL) + (time_t)sc->tz_offset_min * 60;
    struct tm tmb;
    if (!gmtime_r(&local_sec, &tmb)) return -1;
    return tmb.tm_hour * 60 + tmb.tm_min;
}
