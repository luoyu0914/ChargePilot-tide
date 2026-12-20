#ifndef CP_OPLUS_H
#define CP_OPLUS_H

#include <stdbool.h>

/* Only an exact match may use the PJX110 monitor. No measurement grants a HAL cap. */
typedef enum { OP_NONE, OP_PJX_UNKNOWN, OP_PJX_15_6118 } op_scope_t;
typedef struct {
    bool raw_valid;
    int fast, mmi, usb_status, cool_down, fast_type, otg;
    int usb_online, usb_uv, usb_ua, limit_ua;
    int rm, fcc, counter_uah, protocol_type;
    int vooc_charging, adapter_mw, chip_soc;
    int slow_pct, slow_watt, slow_enable, slow_limit;
    int soc_enable, soc_limit, soc_recharge;
    int bypass_battery, bypass_vendor, bypass_common, plc_status;
    char plc_protocol[40]; /* validated protocol[driver], not the PLC enable state */
    /* Separate from battery mA, USB input, power, history and policy. */
    int estimate_ma, average_ma, window_sec, stable;
    const char *check;
} op_sample_t;

typedef struct {
    double start, area;
    int initial_uah, steps, largest_step;
} op_segment_t;

typedef struct {
    double last, first_ratio, first_duration;
    int stable, last_raw, last_uah, first_gain;
    op_segment_t segment;
    bool conflict;
    int average_ma, window_sec;
} op_meter_t;

/* Consecutive wired observations only. No wall clock, log or extra polling. */
typedef struct {
    double last;
    unsigned samples, changes;
    int last_code, previous_code, change_soc, change_temp;
} op_watch_t;
void oplus_watch(op_watch_t *w, const op_sample_t *s, double now, int soc, int temp);
#define OP_FIRMWARE_SIZE 32
void oplus_firmware(const char *root, char out[OP_FIRMWARE_SIZE]);

/* Optional, time-bounded OEM switch observation, never a switch command. */
#define OP_ABA_SAMPLES 40
typedef struct {
    int count, span, first, initial_uah, delta_uah, raw, temp, soc, cool, fast_type;
    int currents[OP_ABA_SAMPLES];
    char plc_protocol[40];
    int bypass_battery, bypass_vendor, bypass_common, plc_status;
    unsigned states;
    bool counter_valid;
} op_phase_t;
typedef struct {
    long on, last_wall;
    double last_boot;
    const char *state;
    op_phase_t phase[3];
} op_comparison_t;

bool oplus_schedule(op_comparison_t *test, long on, long now, double boot);
void oplus_observe(op_comparison_t *test, long now, double boot, const op_sample_t *s,
                   const char *status, int raw, int temp, int soc);

op_scope_t oplus_scope(const char *model, const char *device, const char *root);
void oplus_sample(const char *root, bool matched, bool wired, op_sample_t *s, long *current);
void oplus_update_meter(op_meter_t *meter, op_sample_t *s, double now, bool charging,
                        int soc, long raw);

#endif
