#ifndef CP_TELEMETRY_H
#define CP_TELEMETRY_H

#include "common.h"
#include "config.h"
#include "engine.h"
#include "hal.h"

typedef struct {
    char runtime_dir[CP_MAX_PATH];
    char status_path[CP_MAX_PATH];
    char history_path[CP_MAX_PATH];
    char log_path[CP_MAX_PATH];
    int history_rows;
    int mismatch_samples, mismatch_target;
    charge_src_t mismatch_source;
    char mismatch_protocol[32];
    char policy_key[512];
    char last_profile[CP_MAX_PKG_LEN];
} cp_telemetry_t;

int telemetry_init(cp_telemetry_t *tel, const char *moddir);
void telemetry_log(cp_telemetry_t *tel, const char *level, const char *fmt, ...);
int telemetry_write_status(cp_telemetry_t *tel,
                           bool running,
                           bool auto_dry_run,
                           const cp_config_t *global,
                           const cp_config_t *cfg,
                           const cp_hal_t *hal,
                           const sensor_snapshot_t *sens,
                           const engine_decision_t *dec,
                           screen_state_t screen,
                           const char *fg_pkg);
int telemetry_append_history(cp_telemetry_t *tel,
                             const sensor_snapshot_t *sens,
                             const engine_decision_t *dec);
void telemetry_print_probe_json(const cp_hal_t *hal, const sensor_snapshot_t *sens);

#endif /* CP_TELEMETRY_H */
