/* Open-loop comparison on an explicitly supplied CSV. No HAL or history reader. */
#include "../src/history.h"
#include "thermal_legacy.h"
#include <limits.h>
#include <string.h>

enum { IDLE, SCREEN, GAME, SCENES, MAX_MA = 25000 };
typedef struct {
    engine_input_t in;
    engine_decision_t decision;
    int scene;
    bool active, warming;
} sample_t;

typedef struct {
    long long tighter, total_cut, changes, external;
    int max_cut;
} advice_t;

enum { FIRST_RC = 3, CURRENT_RC = 9, POLICIES = CURRENT_RC - FIRST_RC + 1 };

typedef struct {
    long long samples, paired, lower[POLICIES], higher[POLICIES];
    advice_t stats[POLICIES];
} bucket_t;

/* Only decimal integers or exact tenths, as emitted by telemetry. */
static long long number(const char *s, long long max, bool tenths) {
    if (*s < '0' || *s > '9') return -1;
    long long n = 0;
    while (*s >= '0' && *s <= '9') {
        n = n * 10 + (*s++ - '0');
        if (n > max) return -1;
    }
    if (tenths) {
        n *= 10;
        if (*s == '.' && s[1] >= '0' && s[1] <= '9') {
            n += s[1] - '0';
            s += 2;
        }
    }
    return *s || n > max ? -1 : n;
}

static bool parse(char *line, int columns, int floor, sample_t *s) {
    char *f[CP_HISTORY_COLUMNS];
    for (int i=0; i<columns; ++i) {
        if (!line) return false;
        f[i] = line;
        line = strchr(line, ',');
        if (line) *line++ = 0;
    }
    if (line) return false;
    engine_input_t *in = &s->in;
    engine_decision_t *d = &s->decision;
    in->now_s = number(f[0], 253402300799LL, false);
    in->temp_deci_c = number(f[1], 550, true);
    d->active_wall_deci_c = number(f[3], 520, true);
    in->current_ma = number(f[4], MAX_MA, false);
    d->target_ma = number(f[5], MAX_MA, false);
    in->soc = number(f[6], 99, false);
    if (in->now_s < 0 || in->temp_deci_c < 0 || d->active_wall_deci_c < 300 ||
        in->current_ma <= 0 || d->target_ma < floor || in->soc < 0) return false;
    /* The CSV omits the hardware ceiling. All versions clamp to the
     * recorded engine target, never the previously logged suggestion. */
    d->thermal_ceiling_ma = MAX_MA;
    if (!strcmp(f[8], "wired")) in->src = CHG_SRC_WIRED;
    else if (!strcmp(f[8], "wireless")) in->src = CHG_SRC_WIRELESS;
    else return false;
    s->active = !strcmp(f[13], "active");
    if (!s->active && strcmp(f[13], "observe")) return false;
    if (!strcmp(f[14], "idle")) in->screen = SCREEN_IDLE;
    else if (!strcmp(f[14], "interactive")) in->screen = SCREEN_INTERACTIVE;
    else return false;
    in->app_is_game = !strcmp(f[15], "game");
    if (in->app_is_game) s->scene = GAME;
    else if (in->screen == SCREEN_IDLE && !strcmp(f[15], "idle")) s->scene = IDLE;
    else if (in->screen == SCREEN_INTERACTIVE && !strcmp(f[15], "screen")) s->scene = SCREEN;
    else return false;
    if (!strcmp(f[7], "thermal")) d->state = ARB_THERMAL;
    else if (in->app_is_game && !strcmp(f[7], "game_cap")) d->state = ARB_GAME_CAP;
    else return false;
    s->warming = !strcmp(f[16], "warming");
    return s->warming || !strcmp(f[16], "ready");
}

static void record(advice_t *stats, const cp_shadow_t *s, int target, int previous) {
    int cut = target - s->cap;
    stats->tighter += cut > 0;
    stats->total_cut += cut;
    if (cut > stats->max_cut) stats->max_cut = cut;
    stats->changes += previous && previous != s->cap;
    stats->external += s->observer.external;
}

static void print_advice(const advice_t *a, long long n) {
    printf("{\"tighter\":%lld,\"mean_cut_ma\":", a->tighter);
    if (n) printf("%.2f", (double)a->total_cut/n);
    else printf("null");
    printf(",\"max_cut_ma\":%d,\"changes\":%lld,\"external_hint\":%lld}",
           a->max_cut, a->changes, a->external);
}

/* Bounded lines, including CRLF. A malformed line must not be split into
 * multiple samples or hide trailing bytes after an embedded NUL. */
static int read_line(char line[512]) {
    size_t n = 0;
    int c;
    bool bad = false;
    while ((c = getchar()) != EOF && c != '\n') {
        if (!c || n == 511) bad = true;
        else line[n++] = (char)c;
    }
    if (c == EOF && !n && !bad) return 0;
    if (n && line[n-1] == '\r') --n;
    line[n] = 0;
    return bad || strchr(line, '\r') ? -1 : 1;
}

int main(int argc, char **argv) {
    int floor = 1000;
    if (argc == 3 && !strcmp(argv[1], "--floor-ma")) floor = number(argv[2], 5000, false);
    else if (argc != 1) floor = -1;
    if (floor < 300) {
        fputs("usage: thermal_replay [--floor-ma 300..5000] < history.csv\n", stderr);
        return 2;
    }
    char line[512], extra[112];
    int columns = 0;
    if (read_line(line) == 1) {
        if (!strcmp(line, CP_HISTORY_V21)) columns = 21;
        else if (strlen(line) == sizeof(CP_HISTORY_HEADER)-2 &&
                 !strncmp(line, CP_HISTORY_HEADER, sizeof(CP_HISTORY_HEADER)-2)) columns = CP_HISTORY_COLUMNS;
    }
    if (!columns) {
        fputs("expected ChargePilot 21/22-column history header\n", stderr);
        return 2;
    }
    long long rows = 0, skipped = 0, segments = 0, paired = 0;
    bucket_t groups[2][SCENES] = {0};
    cp_shadow_t policy[POLICIES] = {0};
    bool active = false, warming = false;
    int status;
    while ((status = read_line(line))) {
        ++rows;
        sample_t s = {0};
        if (status < 0 || !parse(line, columns, floor, &s)) {
            memset(policy, 0, sizeof(policy));
            ++skipped;
            continue;
        }
        const engine_input_t *in = &s.in;
        const engine_decision_t *d = &s.decision;
        /* A new warm-up can indicate an unexported ceiling/config change.
         * The observers also reset on screen, scene, source and wall changes. */
        if (policy[0].tick && (in->now_s != policy[0].last_s+1 || active != s.active || policy[0].tick == INT_MAX ||
                       (s.warming && (!warming || policy[0].tick >= 40)))) {
            memset(policy, 0, sizeof(policy));
        }
        active = s.active;
        warming = s.warming;
        int previous[POLICIES];
        bool valid = true, ready = !warming;
        for (int i=0; i<POLICIES; ++i) {
            cp_shadow_t *p = &policy[i];
            previous[i] = p->observer.ready ? p->cap : 0;
            if (FIRST_RC+i == CURRENT_RC) shadow_sample(p, true, in, d, floor, true, extra);
            else legacy_sample(FIRST_RC+i, p, true, in, d, floor, true, extra);
            valid &= p->tick != 0;
            ready &= p->observer.ready;
        }
        if (!valid) {
            memset(policy, 0, sizeof(policy));
            ++skipped;
            continue;
        }
        segments += policy[0].tick == 1;
        bucket_t *g = &groups[in->src == CHG_SRC_WIRELESS][s.scene];
        ++g->samples;
        if (!ready) continue;
        ++paired;
        ++g->paired;
        for (int i=0; i<POLICIES; ++i) {
            int cap = policy[i].cap;
            if (cap < floor || cap > d->target_ma) return 1;
            if (i) {
                g->lower[i] += cap < policy[i-1].cap;
                g->higher[i] += cap > policy[i-1].cap;
            }
            record(&g->stats[i], &policy[i], d->target_ma, previous[i]);
        }
    }
    if (ferror(stdin)) return 1;
    printf("{\"schema\":1,\"open_loop\":true,\"assumed_floor_ma\":%d,\"assumed_ceiling_ma\":%d,"
           "\"rows\":%lld,\"skipped\":%lld,\"segments\":%lld,\"paired\":%lld,\"groups\":[",
           floor, MAX_MA, rows, skipped, segments, paired);
    const char *scenes[] = {"idle", "screen", "game"};
    const char *sep = "";
    for (int i=0; i<2; ++i) {
        for (int j=0; j<SCENES; ++j) {
            const bucket_t *g = &groups[i][j];
            if (!g->samples) continue;
            printf("%s{\"src\":\"%s\",\"scene\":\"%s\",\"samples\":%lld,\"paired\":%lld", sep,
                   i ? "wireless" : "wired", scenes[j], g->samples, g->paired);
            for (int k=1; k<POLICIES; ++k)
                printf(",\"rc%d_lower\":%lld,\"rc%d_higher\":%lld", FIRST_RC+k, g->lower[k], FIRST_RC+k, g->higher[k]);
            for (int k=0; k<POLICIES; ++k) {
                printf(",\"rc%d\":", FIRST_RC+k);
                print_advice(&g->stats[k], g->paired);
            }
            printf("}");
            sep = ",";
        }
    }
    puts("]}");
    return fflush(stdout) || ferror(stdout) ? 1 : 0;
}
