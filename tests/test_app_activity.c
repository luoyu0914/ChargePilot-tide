#include "../src/app_activity.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <utime.h>

#define PKG "com.example.maps"
#define HDR "ACTIVITY MANAGER SERVICES (dumpsys activity services)\n"
#define USER "  User 0 active services:\n"
#define REC "  * ServiceRecord{f123 u0 " PKG "/.Route}\n"
#define APP "    app=ProcessRecord{97e 1234:" PKG "/u0a201}\n"
#define FG "    isForeground=true foregroundId=17 types=0x0000000a foregroundNoti=Notification(...)\n"
#define ACTIVE HDR USER REC APP FG
#define NOTHING HDR USER "    (nothing)\n"
#define USER10 "  User 10 active services:\n"
#define REC10 "  * ServiceRecord{dead u10 " PKG "/.Route}\n"
#define APP10 "    app=ProcessRecord{97e 1234:" PKG "/u10a201}\n"
#define ACTIVE10 HDR USER10 REC10 APP10 FG

static char path[CP_MAX_PATH];
static cp_app_activity_t det;
static double now;

static void put(const char *s, size_t n) {
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(s, 1, n, f) == n && fclose(f) == 0);
}
static cp_activity_result_t query(void) {
    now += 15;
    return app_activity_check_user(&det, PKG, 0, now);
}
static void expect(const char *s, cp_activity_result_t r) {
    put(s, strlen(s));
    assert(query() == r);
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    char root[CP_MAX_PATH];
    int n = snprintf(root, sizeof(root), "%s/cp-activity-XXXXXX", tmp ? tmp : "/tmp");
    assert(n > 0 && (size_t)n < sizeof(root) && mkdtemp(root));
    n = snprintf(path, sizeof(path), "%s/mock_activity_services.%s", root, PKG);
    assert(n > 0 && (size_t)n < sizeof(path));
    app_activity_init(&det, root);

    assert(query() == CP_ACTIVITY_UNKNOWN); /* absent mock: no live fallback */
    expect(NOTHING, CP_ACTIVITY_UNKNOWN);
    expect(ACTIVE, CP_ACTIVITY_ACTIVE);
    put(NOTHING, strlen(NOTHING));
    assert(app_activity_check_user(&det, PKG, 0, now+1) == CP_ACTIVITY_UNKNOWN); /* not cached active */
    assert(query() == CP_ACTIVITY_ENDED);
    assert(query() == CP_ACTIVITY_UNKNOWN); /* one shot */

    expect(HDR USER REC APP, CP_ACTIVITY_UNKNOWN); /* alive is insufficient */
    expect(HDR USER REC "    app=ProcessRecord{abc 0:pkg/u0a201}\n" FG, CP_ACTIVITY_UNKNOWN);
    expect(HDR USER REC FG, CP_ACTIVITY_UNKNOWN); /* no running process */
    expect(HDR USER REC APP "    isForeground=true foregroundId=5 types=0x2\n", CP_ACTIVITY_UNKNOWN);
    expect(HDR USER REC APP "    isForeground=true foregroundId=5 foregroundNoti=types=0x8\n", CP_ACTIVITY_UNKNOWN);
    expect(HDR USER REC APP "    isForeground=true foregroundId=5 types=0xffffffff\n", CP_ACTIVITY_UNKNOWN);
    expect(HDR USER REC APP "  * ServiceRecord{a u0 com.example.maps2/.Nav}\n" FG, CP_ACTIVITY_UNKNOWN);
    expect(HDR USER "  * ServiceRecord{a u0 com.example.maps2/.Nav}\n" APP FG, CP_ACTIVITY_UNKNOWN);
    expect(HDR "  Restarting services:\n" REC APP FG, CP_ACTIVITY_UNKNOWN);
    expect(HDR "  User 10 active services:\n" REC APP FG, CP_ACTIVITY_UNKNOWN);
    expect(ACTIVE "  Permission Denial: access restricted\n", CP_ACTIVITY_UNKNOWN);
    expect(ACTIVE "Timeout", CP_ACTIVITY_UNKNOWN);
    put(ACTIVE "\0extra\n", sizeof(ACTIVE "\0extra\n") - 1);
    assert(query() == CP_ACTIVITY_UNKNOWN);
    put(ACTIVE, strlen(ACTIVE)-1);
    assert(query() == CP_ACTIVITY_UNKNOWN);
    char *huge = malloc(65536);
    assert(huge);
    memset(huge, ' ', 65536);
    memcpy(huge, ACTIVE, strlen(ACTIVE));
    huge[65535] = '\n';
    put(huge, 65536);
    free(huge);
    assert(query() == CP_ACTIVITY_UNKNOWN);

    expect(ACTIVE, CP_ACTIVITY_ACTIVE);
    expect(HDR "  (nothing)\n  Error: truncated\n", CP_ACTIVITY_UNKNOWN);
    expect(HDR USER REC APP, CP_ACTIVITY_UNKNOWN); /* transition is not inferred */
    expect(NOTHING, CP_ACTIVITY_ENDED);
    expect(ACTIVE, CP_ACTIVITY_ACTIVE);
    app_activity_reset(&det);
    expect(NOTHING, CP_ACTIVITY_UNKNOWN);
    expect(ACTIVE, CP_ACTIVITY_ACTIVE);
    now += 61;
    expect(NOTHING, CP_ACTIVITY_UNKNOWN); /* expired prior confirmation */
    expect(ACTIVE, CP_ACTIVITY_ACTIVE);
    assert(app_activity_check_user(&det, "com.other", 0, now+1) == CP_ACTIVITY_UNKNOWN);
    expect(NOTHING, CP_ACTIVITY_UNKNOWN);
    expect(ACTIVE, CP_ACTIVITY_ACTIVE);
    assert(app_activity_check_user(&det, PKG, 0, now-1) == CP_ACTIVITY_UNKNOWN);
    expect(NOTHING, CP_ACTIVITY_UNKNOWN);
    expect(ACTIVE, CP_ACTIVITY_ACTIVE);
    assert(app_activity_check_user(&det, "../../invalid;pkg", 0, now+1) == CP_ACTIVITY_UNKNOWN);
    expect(NOTHING, CP_ACTIVITY_UNKNOWN);
    put(ACTIVE, strlen(ACTIVE));
    struct utimbuf old = {.actime = 1, .modtime = 1};
    assert(utime(path, &old) == 0 && query() == CP_ACTIVITY_UNKNOWN);

    expect(ACTIVE10, CP_ACTIVITY_UNKNOWN); /* same package, other Android user */
    expect(HDR USER REC APP10 FG, CP_ACTIVITY_UNKNOWN); /* conflicting process uid */
    expect(HDR USER REC APP USER10 REC10 APP10 FG, CP_ACTIVITY_UNKNOWN);
    expect(ACTIVE, CP_ACTIVITY_ACTIVE);
    expect(HDR "  (nothing)\n", CP_ACTIVITY_UNKNOWN); /* unscoped empty */
    expect(HDR USER10 "    (nothing)\n", CP_ACTIVITY_UNKNOWN);
    expect(NOTHING, CP_ACTIVITY_ENDED);
    put(ACTIVE10, strlen(ACTIVE10));
    now += 15;
    assert(app_activity_check_user(&det, PKG, -1, now) == CP_ACTIVITY_UNKNOWN);
    assert(app_activity_check_user(&det, PKG, 10, now) == CP_ACTIVITY_ACTIVE);
    assert(app_activity_check_user(&det, PKG, 0, now+1) == CP_ACTIVITY_UNKNOWN);
    put(HDR USER10 "    (nothing)\n", strlen(HDR USER10 "    (nothing)\n"));
    now += 15;
    assert(app_activity_check_user(&det, PKG, 10, now) == CP_ACTIVITY_UNKNOWN);
    expect(ACTIVE, CP_ACTIVITY_ACTIVE);
    assert(app_activity_check(&det, PKG, now+1) == CP_ACTIVITY_UNKNOWN);
    expect(NOTHING, CP_ACTIVITY_UNKNOWN);

    assert(unlink(path) == 0 && rmdir(root) == 0);
    puts("PASS: app activity detector");
    return 0;
}
