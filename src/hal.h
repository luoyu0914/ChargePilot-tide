#ifndef CP_HAL_H
#define CP_HAL_H

#include <sys/types.h>
#include "common.h"
#include "config.h"
#include "engine.h"
#include "oplus.h"
#include "op_control.h"

typedef struct {
    bool valid;
    charge_src_t src;
    int temp_deci_c;      /* 0.1 degC */
    int soc;              /* 0..100 */
    int voltage_mv;       /* mV */
    long raw_current;     /* raw value from battery/current_now */
    op_sample_t op;
    bool current_valid;   /* current_now is usable in mA */
    int charge_ma;        /* normalized positive charging current (mA), negative if discharging */
    int power_mw;         /* estimated battery-side power (mW) */
    char status[32];      /* Charging / Discharging / Full / Not charging */
    char protocol[32];    /* PD_PPS / USB_PD / QC / Wireless / Unknown */
    const char *mca_check; /* observation only; never an authorization */
    long wired_readback;  /* current readback from wired control node (-1 if N/A) */
    long wireless_readback;
} sensor_snapshot_t;

typedef struct {
    dev_t dev;
    ino_t ino;
    long raw;
} limit_origin_t;

typedef struct {
    char sysfs_root[CP_MAX_PATH];   /* "" on real device, or mock dir */
    char moddir[CP_MAX_PATH];
    char device[64];
    char model[64];
    op_scope_t op_scope;
    op_watch_t op_watch;
    op_control_t op_control;
    char op_firmware[OP_FIRMWARE_SIZE];
    op_meter_t op_meter; /* memory only, reset on disconnect/reprobe/invalid sample */
    op_comparison_t op_test; /* explicitly scheduled, never grants a control capability */
    char backend_name[64];          /* e.g. override / profile:warsaw / auto:xiaomi_mca / auto:generic_psy / readonly */
    char profile_used[64];
    uint32_t caps; /* detected interfaces are also useful in observation mode */
    bool control_configured; /* matched local profile or explicit manual override */

    int mca_path; /* 1-based index, auto detection only */
    unsigned mca_matches, mca_paths;
    limit_origin_t mca_last;

    /* Wired current limit node */
    char wired_node[CP_MAX_PATH];
    bool wired_unit_ua;
    int wired_hw_max_ma;
    limit_origin_t wired_origin;

    /* Wireless current limit node */
    char wireless_node[CP_MAX_PATH];
    bool wireless_unit_ua;
    int wireless_hw_max_ma;
    limit_origin_t wireless_origin;

    /* True bypass or charge-disable / suspend node */
    char bypass_node[CP_MAX_PATH];
    char bypass_on_val[32];
    char bypass_off_val[32];
    bool use_micharge_bypass;       /* Xiaomi IMiCharge service call 41 */

    char stop_node[CP_MAX_PATH];
    char stop_on_val[32];           /* value to STOP charging */
    char stop_off_val[32];          /* value to RESUME charging */
    bool use_micharge_stop;         /* Xiaomi IMiCharge service call 42 */
    bool stop_is_input_suspend;

    /* Current sign inference: +1 if positive=charging, -1 if negative=charging, 0=unknown */
    int current_sign_hint;

    /* Applied state tracking for idempotent writes & safe restore */
    /* Last actual bypass command, not a measurement of the battery power path. */
    const char *bypass_result;
    const char *stop_result;
    const char *limit_command; /* current decision only */
    bool limit_confirmed;
    bool limit_unconfirmed; /* store succeeded but ownership is uncertain */
    bool limit_write_failed;
    limit_origin_t stop_identity, bypass_identity;
    bool applied_bypass;
    double last_bypass_assert_s;
    bool applied_stop;
    int applied_wired_ma;
    int applied_wireless_ma;
    bool touched_hardware;
    unsigned switch_pending; /* unconfirmed stop (1) or bypass (2) */
    bool boot_unavailable;
    bool lease_blocked;
    bool restore_pending;
    bool restore_yielded;
} cp_hal_t;

void op_plc_enum(cp_hal_t *h);
void op_control_start(cp_hal_t *h);
void op_control_poll(cp_hal_t *h, const cp_config_t *cfg, const sensor_snapshot_t *s);
void op_control_apply(cp_hal_t *h, const cp_config_t *cfg, const sensor_snapshot_t *s, const engine_decision_t *d);
void op_control_release(cp_hal_t *h);
void hal_init(cp_hal_t *hal, const char *moddir, const char *sysfs_root_override);
int hal_probe(cp_hal_t *hal, const cp_config_t *cfg);
bool hal_limit_writable(const cp_hal_t *hal, charge_src_t src);
bool hal_has_writable_control(const cp_hal_t *hal);
/* Source-only samples are never valid telemetry. Complete them before use. */
int hal_read_source(cp_hal_t *hal, sensor_snapshot_t *out);
int hal_finish_sample(cp_hal_t *hal, sensor_snapshot_t *out);
int hal_read_sensors(cp_hal_t *hal, sensor_snapshot_t *out);
int hal_apply_decision(cp_hal_t *hal, const cp_config_t *cfg, const sensor_snapshot_t *sens,
                       const engine_decision_t *dec, double now_s, bool effective_dry_run);
void hal_load_limits(cp_hal_t *hal);
void hal_acknowledge_yield(cp_hal_t *hal);
void hal_restore_defaults(cp_hal_t *hal, bool effective_dry_run);

#endif /* CP_HAL_H */
