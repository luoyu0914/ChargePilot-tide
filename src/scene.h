#ifndef CP_SCENE_H
#define CP_SCENE_H

#include "common.h"

#include <stddef.h>

typedef struct {
    char sysfs_root[CP_MAX_PATH];
    screen_state_t last_screen;
    double last_screen_check_s;
    char last_fg_pkg[CP_MAX_PKG_LEN];
    int last_fg_user;
    double last_fg_check_s;
    double last_fg_fallback_s;
    int tz_offset_min; /* minutes east of UTC, e.g. +480 for UTC+8 */
    bool tz_initialized;
    double tz_refresh_s;
} cp_scene_t;

void scene_init(cp_scene_t *sc, const char *sysfs_root);
screen_state_t scene_get_screen(cp_scene_t *sc, double now_s, bool refresh);
const char *scene_get_fg_pkg(cp_scene_t *sc, double now_s, bool need_fg, bool refresh);
int scene_get_local_min_of_day(cp_scene_t *sc, double now_s, bool refresh);
double scene_monotonic_sec(void);

/* Exposed for unit testing against malformed / system window dumpsys lines */
int scene_user_from_focus_line(const char *line, const char *pkg);
void scene_extract_pkg_from_focus_line(const char *line, char *out, size_t out_sz);

#endif /* CP_SCENE_H */
