#include "app_activity.h"
#include "exec_util.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define QUERY_INTERVAL_S 15
#define MAX_CONFIRM_AGE_S 60
#define SNAPSHOT_CAP (64 * 1024)
#define HEADER "ACTIVITY MANAGER SERVICES (dumpsys activity services)"

static bool valid_pkg(const char *s) {
    if (!s || !*s || strnlen(s, CP_MAX_PKG_LEN) == CP_MAX_PKG_LEN) return false;
    bool start = true;
    for (; *s; ++s) {
        if (*s == '.' && !start) { start = true; continue; }
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
              (!start && ((*s >= '0' && *s <= '9') || *s == '_')))) return false;
        start = false;
    }
    return !start;
}

/* Only regular, recent, size-bounded files; in particular a missing mock must
 * never turn into a real dumpsys invocation. */
static bool read_fixture(const cp_app_activity_t *det, char *buf, size_t cap) {
    char path[CP_MAX_PATH];
    int n = snprintf(path, sizeof(path), "%s/mock_activity_services.%s", det->sysfs_root, det->pkg);
    if (n < 0 || (size_t)n >= sizeof(path)) return false;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st;
    time_t now = time(NULL);
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
              st.st_size < (off_t)cap - 1 && now != (time_t)-1 &&
              difftime(now, st.st_mtime) >= 0 && difftime(now, st.st_mtime) <= MAX_CONFIRM_AGE_S;
    size_t used = 0;
    while (ok && used < cap - 1) {
        ssize_t nr = read(fd, buf + used, cap - 1 - used);
        if (nr < 0 && errno == EINTR) continue;
        if (nr <= 0) { ok = nr == 0; break; }
        used += (size_t)nr;
    }
    close(fd);
    buf[used] = '\0';
    return ok && used == (size_t)st.st_size;
}

static bool service_record(const char *s, const char *user, const char *pkg) {
    const char prefix[] = "  * ServiceRecord{";
    if (strncmp(s, prefix, sizeof(prefix)-1)) return false;
    s += sizeof(prefix)-1;
    size_t n = strspn(s, "0123456789abcdefABCDEF");
    if (!n || strncmp(s+n, " u", 2)) return false;
    s += n+2;
    n = strlen(user);
    if (strncmp(s, user, n) || s[n] != ' ') return false;
    s += n+1;
    n = strlen(pkg);
    if (strncmp(s, pkg, n) || s[n] != '/') return false;
    s += n+1;
    n = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.$");
    return n && (s[n] == '}' || s[n] == ' ') && s[strlen(s)-1] == '}';
}

/* ProcessRecord{identity pid:process/uid}; a detached service may still have
 * foreground fields in its dump, so require an assigned positive PID too. */
static bool attached_process(const char *s, const char *user) {
    const char prefix[] = "    app=ProcessRecord{";
    if (strncmp(s, prefix, sizeof(prefix)-1)) return false;
    s += sizeof(prefix)-1;
    size_t n = strspn(s, "0123456789abcdefABCDEF");
    if (!n || s[n] != ' ') return false;
    s += n+1;
    n = strspn(s, "0123456789");
    if (*s < '1' || *s > '9' || n > 10 || s[n] != ':') return false;
    s += n+1;
    n = strcspn(s, "/} ");
    if (!n || strncmp(s+n, "/u", 2)) return false;
    s += n+2;
    n = strlen(user);
    if (strncmp(s, user, n) || (s[n] != 'a' && s[n] != 'i')) return false;
    s += n+1;
    n = strspn(s, "0123456789");
    return n && !strcmp(s+n, "}");
}

/* The ServiceRecord's runtime type mask, NOT manifest metadata, notification
 * text, service name, or process name. Ignore notification payload entirely. */
static bool location_foreground(char *s) {
    if (strncmp(s, "    isForeground=true ", 22)) return false;
    char *noti = strstr(s, " foregroundNoti=");
    if (noti) *noti = '\0';
    bool id = false, location = false;
    char *save = NULL;
    for (char *p = strtok_r(s+22, " ", &save); p; p = strtok_r(NULL, " ", &save)) {
        if (!strncmp(p, "foregroundId=", 13)) {
            char *v = p+13;
            if (id || !*v || strspn(v, "0123456789") != strlen(v) || strlen(v) > 10) return false;
            unsigned long long value = strtoull(v, NULL, 10);
            if (!value || value > 2147483647ULL) return false;
            id = true;
        } else if (!strncmp(p, "types=0x", 8)) {
            char *v = p+8;
            if (location || !*v || strlen(v) > 8 || strspn(v, "0123456789abcdefABCDEF") != strlen(v)) return false;
            unsigned long mask = strtoul(v, NULL, 16);
            if (mask > 0x7fffffffUL || !(mask & 8UL)) return false;
            location = true;
        } else return false;
    }
    return id && location;
}

static bool failure_line(const char *s) {
    while (*s == ' ') ++s;
    const char *const errors[] = {"permission denial", "permission denied", "error", "exception",
                                  "timeout", "dump timeout", "dump timed out", "failure", "***", "truncated", "... truncated"};
    for (size_t i = 0; i < sizeof(errors)/sizeof(errors[0]); ++i)
        if (!strncasecmp(s, errors[i], strlen(errors[i]))) return true;
    return false;
}

static cp_activity_result_t parse_snapshot(char *buf, const char *pkg, int user_id) {
    const size_t h = sizeof(HEADER)-1;
    if (strncmp(buf, HEADER "\n", h+1)) return CP_ACTIVITY_UNKNOWN;
    char user[16], section[64];
    snprintf(user, sizeof(user), "%d", user_id);
    snprintf(section, sizeof(section), "  User %s active services:", user);
    /* The services command accepts component selectors, not a portable --user
     * option. A top-level (nothing) has no user provenance. Only trust an
     * explicitly empty section for this user consuming the entire snapshot. */
    char *body = buf+h+1;
    size_t len = strlen(section);
    if (!strncmp(body, section, len) && !strcmp(body+len, "\n    (nothing)\n"))
        return CP_ACTIVITY_ENDED;
    bool in_section = false;
    bool record = false, running = false, foreground = false, found = false;
    for (char *s = buf+h+1; *s;) {
        char *nl = strchr(s, '\n');
        if (!nl || nl-s > 4096) return CP_ACTIVITY_UNKNOWN;
        *nl = '\0';
        if (failure_line(s) || (*s && *s != ' ')) return CP_ACTIVITY_UNKNOWN;
        if (s[0] && strncmp(s, "    ", 4)) {
            found |= record && running && foreground;
            if (!strncmp(s, "  * ServiceRecord{", 18)) {
                record = in_section && service_record(s, user, pkg);
            } else {
                in_section = !strcmp(s, section);
                record = false;
            }
            running = foreground = false;
        } else if (record && !strncmp(s, "    app=", 8)) {
            running = attached_process(s, user);
        } else if (record && !strncmp(s, "    isForeground=", 17)) {
            foreground = location_foreground(s);
        }
        s = nl+1;
    }
    return found || (record && running && foreground) ? CP_ACTIVITY_ACTIVE : CP_ACTIVITY_UNKNOWN;
}

void app_activity_reset(cp_app_activity_t *det) {
    if (!det) return;
    det->pkg[0] = '\0';
    det->user = -1;
    det->last_active_s = -1;
}

void app_activity_init(cp_app_activity_t *det, const char *sysfs_root) {
    if (!det) return;
    memset(det, 0, sizeof(*det));
    if (sysfs_root) {
        if (strlen(sysfs_root) >= sizeof(det->sysfs_root)) det->disabled = true;
        else strcpy(det->sysfs_root, sysfs_root);
    }
    det->last_query_s = -1;
    app_activity_reset(det);
}

cp_activity_result_t app_activity_check_user(cp_app_activity_t *det, const char *pkg, int user, double now_s) {
    if (!det || det->disabled) return CP_ACTIVITY_UNKNOWN;
    if (user < 0 || !valid_pkg(pkg) || !isfinite(now_s) || now_s < 0 || now_s < det->last_query_s) {
        app_activity_reset(det);
        return CP_ACTIVITY_UNKNOWN;
    }
    if (det->user != user || strcmp(det->pkg, pkg)) {
        app_activity_reset(det);
        strcpy(det->pkg, pkg);
        det->user = user;
    }
    if (now_s-det->last_active_s > MAX_CONFIRM_AGE_S) det->last_active_s = -1;
    if (det->last_query_s >= 0 && now_s-det->last_query_s < QUERY_INTERVAL_S) return CP_ACTIVITY_UNKNOWN;
    det->last_query_s = now_s;
    char *buf = malloc(SNAPSHOT_CAP);
    if (!buf) return CP_ACTIVITY_UNKNOWN;
    memset(buf, 0xff, SNAPSHOT_CAP); /* detect interior NULs despite capture's string API */
    bool ok;
    if (det->sysfs_root[0]) ok = read_fixture(det, buf, SNAPSHOT_CAP);
    else {
        const char *argv[] = {"dumpsys", "activity", "services", pkg, NULL};
        ok = cp_exec_capture_timeout(argv, buf, SNAPSHOT_CAP, 1500) == 0;
    }
    cp_activity_result_t r = CP_ACTIVITY_UNKNOWN;
    if (ok) {
        size_t n = strnlen(buf, SNAPSHOT_CAP);
        if (n && n < SNAPSHOT_CAP-1 && buf[n-1] == '\n' && !memchr(buf+n+1, 0, SNAPSHOT_CAP-n-1))
            r = parse_snapshot(buf, pkg, user);
    }
    free(buf);
    if (r == CP_ACTIVITY_ACTIVE) det->last_active_s = now_s;
    if (r == CP_ACTIVITY_ENDED) {
        if (det->last_active_s < 0) return CP_ACTIVITY_UNKNOWN;
        det->last_active_s = -1;
    }
    return r;
}

cp_activity_result_t app_activity_check(cp_app_activity_t *det, const char *pkg, double now_s) {
    return app_activity_check_user(det, pkg, -1, now_s);
}
