#define _POSIX_C_SOURCE 200809L
#include "app_policy.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FILE_LIMIT (2 * 1024 * 1024)
#define LINE_LIMIT 2048

typedef enum {
    WALL, WIRED, SCREEN_ON, WIRELESS, MODE, CC, SKIP_WALL, BYPASS, PSEUDO,
    KEEP, MINUTES, NIGHT, DELETED, FIELD_COUNT
} field_t;

typedef struct { const char *key; uint16_t min, max; } field_spec_t;
static const field_spec_t fields[FIELD_COUNT] = {
    [WALL] = {"WALL", 300, 520}, [WIRED] = {"MAX_MA_WIRED", 500, 25000},
    [SCREEN_ON] = {"MAX_MA_SCREEN_ON", 500, 25000}, [WIRELESS] = {"MAX_MA_WIRELESS", 500, 15000},
    [MODE] = {"MODE", 0, 1}, [CC] = {"CC_MA", 500, 25000},
    [SKIP_WALL] = {"CC_BYPASS_THERMAL_WALL", 0, 1}, [BYPASS] = {"BYPASS", 0, 1},
    [PSEUDO] = {"ALLOW_PSEUDO", 0, 1}, [KEEP] = {"KEEP_LOCKED", 0, 1},
    [MINUTES] = {"KEEP_MIN", 1, 240}, [NIGHT] = {"NIGHT_EXCEPTION", 0, 1},
    [DELETED] = {"DELETED", 0, 1}
};

_Static_assert(FIELD_COUNT <= 16, "rule presence must fit in uint16_t");
typedef struct {
    uint16_t present, nvalues;
    uint16_t val[]; /* values in field order, then name\0category\0 */
} rule_t;

static char *rule_name(rule_t *r) {
    return (char *)(r->val + r->nvalues);
}

/* In compacted rules, the slot of a present field is the number of earlier
 * fields set, including any explicit zero values. */
static uint16_t rule_value(const rule_t *r, field_t f) {
    return r->val[__builtin_popcount(r->present & ((1u << f) - 1))];
}

typedef struct { void *data; size_t count, stride; } rules_t;

typedef struct { char pkg[CP_MAX_PKG_LEN], category[CP_APP_CATEGORY_LEN]; bool active; } row_t;
typedef struct {
    void *rows; /* row_t while loading, packed string pairs after indexing */
    size_t row_stride;
    rules_t apps, cats;
    size_t nrows, norder;
    char order[CP_APP_MAX_ORDER][CP_APP_CATEGORY_LEN];
} snapshot_t;

typedef struct { bool exists; struct stat st; } stamp_t;
struct cp_app_policy {
    char paths[3][CP_MAX_PATH];
    stamp_t stamps[3]; /* third stamp is the fresh-install marker, not a data file */
    snapshot_t db;
    bool loaded;
    char candidate[CP_MAX_PKG_LEN];
    double last_evidence, last_tick;
    int keep_seconds; /* timeout used by evidence checks between resolves */
};

static bool alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static bool digit(char c) { return c >= '0' && c <= '9'; }

static bool category_ok(const char *s) {
    if (!s || *s < 'a' || *s > 'z' || strlen(s) >= CP_APP_CATEGORY_LEN) return false;
    for (; *s; s++)
        if (!(*s >= 'a' && *s <= 'z') && !digit(*s) && *s != '_' && *s != '-') return false;
    return true;
}

static bool pkg_ok(const char *s) {
    if (!s || !alpha(*s) || strlen(s) >= CP_MAX_PKG_LEN) return false;
    bool dotted = false;
    for (; *s; s++) {
        if (*s == '.') {
            if (!alpha(s[1])) return false;
            dotted = true;
        } else if (!alpha(*s) && !digit(*s) && *s != '_') return false;
    }
    return dotted;
}

static void clear_db(snapshot_t *db) {
    free(db->rows);
    free(db->apps.data);
    free(db->cats.data);
    memset(db, 0, sizeof(*db));
}

/* Grow geometrically, with no allocation for absent layers. */
static void *slot(void **data, size_t n, size_t limit, size_t size) {
    if (n >= limit) return NULL;
    if (!n || !(n & (n - 1))) {
        size_t capacity = n ? n * 2 : 1;
        if (capacity > limit) capacity = limit;
        void *tmp = realloc(*data, capacity * size);
        if (!tmp) return NULL;
        *data = tmp;
    }
    void *entry = (char *)*data + n * size;
    memset(entry, 0, size);
    return entry;
}

static rule_t *rule_at(const rules_t *rules, size_t i) {
    return (rule_t *)((char *)rules->data + i * rules->stride);
}

static rule_t *find_rule(const rules_t *rules, const char *name) {
    for (size_t i = 0; i < rules->count; i++) {
        rule_t *r = rule_at(rules, i);
        if (!strcmp(rule_name(r), name)) return r;
    }
    return NULL;
}

static size_t rule_stride(size_t values, size_t strings) {
    size_t align = _Alignof(rule_t);
    size_t size = sizeof(rule_t) + values * sizeof(uint16_t) + strings;
    return (size + align - 1) / align * align;
}

/* CATEGORY can be replaced until parsing finishes. Only then do we know
 * the final width, and can safely drop both unused slots and string space. */
static void compact_rules(rules_t *rules) {
    if (!rules->count) return;
    size_t stride = 0;
    for (size_t i = 0; i < rules->count; i++) {
        rule_t *r = rule_at(rules, i);
        const char *name = rule_name(r);
        size_t len = strlen(name) + 1;
        size_t strings = len + strlen(name + len) + 1;
        /* Parse into a dense field array so duplicate keys overwrite cheaply.
         * Once immutable, keep only present values, in field order. */
        r->nvalues = 0;
        for (unsigned f = 0; f < FIELD_COUNT; f++) {
            if (r->present & (1u << f)) r->val[r->nvalues++] = r->val[f];
        }
        memmove(rule_name(r), name, strings);
        size_t width = rule_stride(r->nvalues, strings);
        if (width > stride) stride = width;
    }
    if (stride < rules->stride) {
        for (size_t i = 1; i < rules->count; i++)
            memmove((char *)rules->data + i * stride, rule_at(rules, i), stride);
        rules->stride = stride;
    }
    void *compact = realloc(rules->data, rules->count * stride);
    if (compact) rules->data = compact;
}

static bool value_ok(field_t f, const char *s, int *out) {
    if (f == BYPASS || f == MODE) {
        if (!strcmp(s, f == MODE ? "thermal" : "none")) *out = 0;
        else if (!strcmp(s, f == MODE ? "cc" : "prefer")) *out = 1;
        else return false;
    } else {
        int n = 0;
        if (!*s) return false;
        for (; *s; s++) {
            if (!digit(*s)) return false;
            n = n * 10 + (*s - '0');
            if (n > fields[f].max) return false;
        }
        if (n < fields[f].min) return false;
        *out = n;
    }
    return true;
}

static int parse_line(snapshot_t *db, char *line, bool cloud) {
    char *v[CP_APP_MAX_ORDER + 1], *save = NULL;
    size_t n = 0;
    line[strcspn(line, "#")] = '\0';
    for (char *t = strtok_r(line, " \t\r", &save); t; t = strtok_r(NULL, " \t\r", &save)) {
        if (n == sizeof(v)/sizeof(*v)) return 0;
        v[n++] = t;
    }
    if (!n) return 0;
    if (cloud) {
        if (n != 3 || !pkg_ok(v[0]) || !category_ok(v[1]) ||
            (strcmp(v[2], "active") && strcmp(v[2], "removed"))) return 0;
        row_t *r = slot(&db->rows, db->nrows, CP_APP_MAX_CLOUD_ROWS, sizeof(*r));
        if (!r) return -1;
        strcpy(r->pkg, v[0]);
        strcpy(r->category, v[1]);
        r->active = !strcmp(v[2], "active");
        db->nrows++;
        return 0;
    }
    if (!strcmp(v[0], "order")) {
        if (n < 2) return 0;
        for (size_t i = 1; i < n; i++) {
            if (!category_ok(v[i])) return 0;
            for (size_t j = 1; j < i; j++) if (!strcmp(v[i], v[j])) return 0;
        }
        for (size_t i = 1; i < n; i++) strcpy(db->order[i-1], v[i]);
        db->norder = n-1;
        return 0;
    }
    bool app = !strcmp(v[0], "app");
    if (n != 4 || (!app && strcmp(v[0], "category")) ||
        !(app ? pkg_ok(v[1]) : category_ok(v[1]))) return 0;
    int value = 0;
    field_t f;
    for (f = WALL; f < FIELD_COUNT; f++) if (!strcmp(fields[f].key, v[2])) break;
    if (f == FIELD_COUNT) {
        if (!app || strcmp(v[2], "CATEGORY") || !category_ok(v[3])) return 0;
    } else if ((!app && (f == NIGHT || f == DELETED)) || !value_ok(f, v[3], &value)) return 0;

    rules_t *rules = app ? &db->apps : &db->cats;
    rule_t *r = find_rule(rules, v[1]);
    if (!r) {
        rules->stride = rule_stride(FIELD_COUNT, CP_MAX_PKG_LEN + CP_APP_CATEGORY_LEN);
        r = slot(&rules->data, rules->count, app ? CP_APP_MAX_APPS : CP_APP_MAX_CATEGORIES, rules->stride);
        if (!r) return -1;
        r->nvalues = FIELD_COUNT;
        strcpy(rule_name(r), v[1]);
        rules->count++;
    }
    if (f == FIELD_COUNT) strcpy(rule_name(r) + strlen(v[1]) + 1, v[3]);
    else { r->val[f] = value; r->present |= 1u << f; }
    return 0;
}

static bool same_stamp(const stamp_t *a, const stamp_t *b) {
    if (!a->exists || !b->exists) return a->exists == b->exists;
    return a->st.st_dev == b->st.st_dev && a->st.st_ino == b->st.st_ino &&
           a->st.st_size == b->st.st_size && a->st.st_mtim.tv_sec == b->st.st_mtim.tv_sec &&
           a->st.st_mtim.tv_nsec == b->st.st_mtim.tv_nsec &&
           a->st.st_ctim.tv_sec == b->st.st_ctim.tv_sec && a->st.st_ctim.tv_nsec == b->st.st_ctim.tv_nsec;
}

static int get_stamp(const char *path, stamp_t *s) {
    if (stat(path, &s->st) < 0) { s->exists = false; return errno == ENOENT ? 0 : -1; }
    s->exists = true;
    return S_ISREG(s->st.st_mode) && s->st.st_size <= FILE_LIMIT ? 0 : -1;
}

static int load_file(snapshot_t *db, const char *path, bool cloud, const stamp_t *expected) {
    if (!expected->exists) return 0;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    FILE *fp = fdopen(fd, "r");
    if (!fp) { close(fd); return -1; }
    /* Batch sequential reads of large catalogs. The stream closes before return. */
    char io_buf[16 * 1024];
    setvbuf(fp, io_buf, _IOFBF, sizeof(io_buf));
    int rc = -1, c;
    size_t pos = 0, total = 0;
    char line[LINE_LIMIT];
    stamp_t seen = {.exists = true};
    if (fstat(fd, &seen.st) || !same_stamp(&seen, expected)) goto done;
    while ((c = getc(fp)) != EOF) {
        if (++total > FILE_LIMIT || !c) goto done;
        if (c != '\n') {
            if (pos == sizeof(line)-1) goto done;
            line[pos++] = (char)c;
        } else {
            line[pos] = '\0';
            if (parse_line(db, line, cloud)) goto done;
            pos = 0;
        }
    }
    line[pos] = '\0';
    if (ferror(fp) || parse_line(db, line, cloud) || fstat(fd, &seen.st) || !same_stamp(&seen, expected)) goto done;
    rc = 0;
done:
    fclose(fp);
    return rc;
}

static int compare_rows(const void *a, const void *b) {
    return strcmp(((const row_t *)a)->pkg, ((const row_t *)b)->pkg);
}

static size_t rank(const snapshot_t *db, const char *cat);
static bool beats(const snapshot_t *db, const char *cat, const char *best);

/* After resolving priorities, reuse the order table as a small dictionary.
 * A category starts with a lowercase letter, so a one-byte index cannot
 * collide with a literal name. Excess categories stay inline. */
_Static_assert(CP_APP_MAX_ORDER <= 'a', "category indices must not overlap names");
static size_t encode_category(snapshot_t *db, char *cat) {
    size_t index = rank(db, cat);
    if (index == CP_APP_MAX_ORDER) return strlen(cat) + 1;
    if (index == db->norder) strcpy(db->order[db->norder++], cat);
    cat[0] = (char)index;
    return 1;
}

/* Collapse multiple memberships only after reading order. This keeps the hot
 * path one binary lookup, even if a package appears in many cloud records. */
static void index_rows(snapshot_t *db) {
    if (!db->nrows) return;
    row_t *rows = db->rows;
    qsort(rows, db->nrows, sizeof(*rows), compare_rows);
    size_t n = 0;
    for (size_t i = 0; i < db->nrows; i++) {
        row_t *r = &rows[i];
        if (n && !strcmp(rows[n-1].pkg, r->pkg)) {
            row_t *best = &rows[n-1];
            if ((r->active && !best->active) ||
                (r->active == best->active && beats(db, r->category, best->category))) *best = *r;
        } else rows[n++] = *r;
    }
    /* Size slots for the longest package and encoded category. Both fields
     * only move left, so overlapping copies cannot clobber unread data. */
    for (size_t i = 0; i < n; i++) {
        size_t len = strlen(rows[i].pkg) + 1 + encode_category(db, rows[i].category);
        if (len > db->row_stride) db->row_stride = len;
    }
    for (size_t i = 0; i < n; i++) {
        char *dst = (char *)db->rows + i * db->row_stride;
        size_t len = strlen(rows[i].pkg) + 1;
        const char *cat = rows[i].category;
        memmove(dst, rows[i].pkg, len);
        memmove(dst + len, cat, cat[0] < CP_APP_MAX_ORDER ? 1 : strlen(cat) + 1);
    }
    void *compact = realloc(db->rows, n * db->row_stride);
    if (compact) db->rows = compact;
    db->nrows = n;
}

cp_app_policy_t *app_policy_create(const char *moddir) {
    if (!moddir || !*moddir) return NULL;
    cp_app_policy_t *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    const char *suffix[] = {"runtime/cloud-apps.tsv", "app-rules.conf", "runtime/fresh-app-defaults"};
    for (size_t i = 0; i < 3; i++) {
        int n = snprintf(p->paths[i], sizeof(p->paths[i]), "%s/%s", moddir, suffix[i]);
        if (n < 0 || (size_t)n >= sizeof(p->paths[i])) { free(p); return NULL; }
    }
    return p;
}

void app_policy_destroy(cp_app_policy_t *p) {
    if (p) { clear_db(&p->db); free(p); }
}

int app_policy_reload(cp_app_policy_t *p) {
    stamp_t s[3] = {0};
    if (!p) return -1;
    bool changed = !p->loaded;
    for (size_t i = 0; i < 3; i++) {
        if (get_stamp(p->paths[i], &s[i])) return -1;
        if (!same_stamp(&s[i], &p->stamps[i])) changed = true;
    }
    if (!changed) return 0;
    snapshot_t next = {.norder = 1, .order = {"game"}};
    for (size_t i = 0; i < 2; i++) {
        if (load_file(&next, p->paths[i], !i, &s[i])) { clear_db(&next); return -1; }
    }
    /* Don't combine two file generations if an atomic rename happened mid-load. */
    for (size_t i = 0; i < 3; i++) {
        stamp_t end;
        if (get_stamp(p->paths[i], &end) || !same_stamp(&s[i], &end)) { clear_db(&next); return -1; }
    }
    index_rows(&next);
    compact_rules(&next.apps);
    compact_rules(&next.cats);
    clear_db(&p->db);
    p->db = next;
    memcpy(p->stamps, s, sizeof(s));
    p->loaded = true; /* resolve revalidates a retained candidate against the new rules */
    return 1;
}

bool app_policy_has_entries(const cp_app_policy_t *p) {
    return p && (p->db.apps.count || p->db.nrows);
}

static size_t rank(const snapshot_t *db, const char *cat) {
    for (size_t i = 0; i < db->norder; i++) if (!strcmp(db->order[i], cat)) return i;
    return db->norder;
}

static bool beats(const snapshot_t *db, const char *cat, const char *best) {
    if (!best) return true;
    size_t a = rank(db, cat), b = rank(db, best);
    return a != b ? a < b : strcmp(cat, best) < 0;
}

static const char *cloud_category(const snapshot_t *db, const char *pkg) {
    size_t lo = 0, hi = db->nrows;
    while (lo < hi) {
        size_t mid = lo + (hi - lo)/2;
        const char *key = (const char *)db->rows + mid * db->row_stride;
        int cmp = strcmp(key, pkg);
        if (!cmp) {
            const char *cat = key + strlen(key) + 1;
            unsigned index = (unsigned char)cat[0];
            return index < db->norder ? db->order[index] : cat;
        }
        if (cmp < 0) lo = mid+1; else hi = mid;
    }
    return NULL;
}

static bool has(const rule_t *r, field_t f) { return r && (r->present & (1u << f)); }
typedef struct { int bypass, pseudo, keep, minutes; } options_t;

static void overlay(cp_app_result_t *out, options_t *opts, const rule_t *r) {
    if (!r) return;
    cp_config_t *c = &out->cfg;
    if (has(r, WALL)) {
        int wall = rule_value(r, WALL);
        if (wall >= c->hard_cutoff_deci) wall = c->hard_cutoff_deci - 1;
        c->wall_idle_deci = c->wall_screen_on_deci = c->wall_wireless_deci = wall;
    }
    int *currents[] = {&c->max_ma_wired, &c->max_ma_screen_on, &c->max_ma_wireless, &c->cc_ma};
    const field_t keys[] = {WIRED, SCREEN_ON, WIRELESS, CC};
    for (size_t i = 0; i < sizeof(keys)/sizeof(*keys); i++) {
        field_t f = keys[i];
        if (!has(r, f)) continue;
        int value = rule_value(r, f);
        if (value >= c->min_safe_ma) *currents[i] = value;
    }
    if (has(r, MODE)) c->charge_mode = (charge_mode_t)rule_value(r, MODE);
    if (has(r, SKIP_WALL)) {
        c->cc_bypass_thermal_wall = rule_value(r, SKIP_WALL);
        out->explicit_cc_skip = c->cc_bypass_thermal_wall != 0;
    }
    if (has(r, BYPASS)) opts->bypass = rule_value(r, BYPASS);
    if (has(r, PSEUDO)) opts->pseudo = rule_value(r, PSEUDO);
    if (has(r, KEEP)) opts->keep = rule_value(r, KEEP);
    if (has(r, MINUTES)) opts->minutes = rule_value(r, MINUTES);
    if (has(r, NIGHT) && rule_value(r, NIGHT)) { c->night_enable = 0; out->night_exception = true; }
}

const char *app_policy_retained_candidate(const cp_app_policy_t *p) { return p ? p->candidate : ""; }
void app_policy_note_ended(cp_app_policy_t *p) { if (p) p->candidate[0] = '\0'; }
static bool valid_time(double t) { return isfinite(t) && t >= 0; }
static bool pending(const cp_app_policy_t *p, double now) {
    return p->candidate[0] && valid_time(now) && now >= p->last_tick &&
           now >= p->last_evidence && now - p->last_evidence < p->keep_seconds;
}
void app_policy_note_active(cp_app_policy_t *p, double now) {
    if (!p) return;
    if (pending(p, now)) p->last_evidence = p->last_tick = now;
    else app_policy_note_ended(p);
}

void app_policy_resolve(cp_app_policy_t *p, const cp_config_t *base, charge_src_t src,
                        screen_state_t screen, const char *fg, double now, cp_app_result_t *out) {
    if (!base || !out) return;
    memset(out, 0, sizeof(*out));
    out->cfg = *base;
    bool idle = screen == SCREEN_IDLE;
    if ((src != CHG_SRC_WIRED && src != CHG_SRC_WIRELESS) ||
        (!idle && screen != SCREEN_INTERACTIVE) || (idle && (!p || !pending(p, now)))) {
        app_policy_note_ended(p);
        return;
    }
    if (idle) fg = p->candidate;
    else app_policy_note_ended(p);
    if (!fg || !*fg || strlen(fg) >= CP_MAX_PKG_LEN) return;
    const bool legacy = config_is_game_pkg(base, fg);
    rule_t *app = p ? find_rule(&p->db.apps, fg) : NULL;
    if (has(app, DELETED) && rule_value(app, DELETED)) { app_policy_note_ended(p); return; }
    const char *cloud = p ? cloud_category(&p->db, fg) : NULL;
    const char *cat = cloud ? cloud : "";
    if (!cloud && legacy) cat = "game";
    if (app) {
        const char *override = rule_name(app) + strlen(fg) + 1;
        if (*override) cat = !strcmp(override, "global") ? "" : override;
    }
    if (!*cat && !app) { app_policy_note_ended(p); return; }
    const rule_t *group = p && *cat ? find_rule(&p->db.cats, cat) : NULL;
    out->managed = app || cloud || group;
    strcpy(out->pkg, fg);
    strcpy(out->category, cat);
    options_t opt = {.bypass = -1, .pseudo = legacy && p && p->loaded && !p->stamps[2].exists,
                     .minutes = 15};
    overlay(out, &opt, group);
    overlay(out, &opt, app);
    if (idle && (!opt.keep || now - p->last_evidence >= opt.minutes * 60)) {
        app_policy_note_ended(p);
        memset(out, 0, sizeof(*out));
        out->cfg = *base;
        return;
    }
    out->block_game_grace = opt.bypass == 0;
    out->block_pseudo_grace = (has(app, PSEUDO) || has(group, PSEUDO)) && !opt.pseudo;
    out->game_trigger = !strcmp(cat, "game");
    if (opt.bypass == 1) {
        out->game_trigger = true;
        out->cfg.bypass_auto_game = 1;
        out->cfg.game_policy = GAME_POLICY_BYPASS;
    } else if (opt.bypass == 0 && out->cfg.game_policy == GAME_POLICY_BYPASS) out->game_trigger = false;
    out->prefer_bypass = out->game_trigger && out->cfg.bypass_auto_game && out->cfg.game_policy == GAME_POLICY_BYPASS;
    out->allow_pseudo = out->prefer_bypass && opt.pseudo;
    out->retained = idle;
    if (p && opt.keep && valid_time(now)) {
        if (!idle) { strcpy(p->candidate, out->pkg); p->last_evidence = now; }
        p->keep_seconds = opt.minutes * 60;
        p->last_tick = now;
    }
}
