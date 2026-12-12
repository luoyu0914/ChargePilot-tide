#ifndef CP_APP_ACTIVITY_H
#define CP_APP_ACTIVITY_H

#include "common.h"

typedef enum {
    CP_ACTIVITY_UNKNOWN = 0,
    CP_ACTIVITY_ACTIVE, /* fresh evidence of a running location foreground service */
    CP_ACTIVITY_ENDED   /* that evidence was recent, now explicitly no matching services */
} cp_activity_result_t;

typedef struct {
    char sysfs_root[CP_MAX_PATH];
    char pkg[CP_MAX_PKG_LEN];
    int user;
    double last_query_s, last_active_s;
    bool disabled;
} cp_app_activity_t;

/* A non-empty root uses only <root>/mock_activity_services.<pkg> (raw dumpsys text). */
void app_activity_init(cp_app_activity_t *det, const char *sysfs_root);
/* Forget confirmation on unlock, unplug or end of tracked session. Keeps query throttle. */
void app_activity_reset(cp_app_activity_t *det);
/* Caller gates on locked/relevant session; now_s is monotonic seconds. Rate-limited,
 * ambiguous or failed probes return UNKNOWN, never a cached ACTIVE or ENDED.
 * user is the numeric Android user from trusted focus evidence; -1 is unknown. */
cp_activity_result_t app_activity_check_user(cp_app_activity_t *det, const char *pkg, int user, double now_s);
/* An unscoped caller cannot establish user identity. Always UNKNOWN, without I/O. */
cp_activity_result_t app_activity_check(cp_app_activity_t *det, const char *pkg, double now_s);

#endif /* CP_APP_ACTIVITY_H */
