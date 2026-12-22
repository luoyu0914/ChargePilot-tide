#ifndef CP_COMMON_H
#define CP_COMMON_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#define CP_VERSION         "1.6.0-beta.1"
#define CP_MODULE_ID       "charge_pilot"
#define CP_MAX_PATH        512
#define CP_MAX_GAMES       256
#define CP_MAX_PKG_LEN     128
#define CP_HISTORY_MAX     121
#define CP_LOG_MAX_BYTES   (256 * 1024)

typedef enum {
    CHG_SRC_NONE = 0,
    CHG_SRC_WIRED = 1,
    CHG_SRC_WIRELESS = 2
} charge_src_t;

typedef enum {
    SCREEN_UNKNOWN = 0,
    SCREEN_IDLE = 1,
    SCREEN_INTERACTIVE = 2
} screen_state_t;

typedef enum {
    MODE_THERMAL = 0,
    MODE_CC = 1
} charge_mode_t;

typedef enum {
    HAL_CAP_NONE           = 0,
    HAL_CAP_WIRED_CURR     = (1u << 0),
    HAL_CAP_WIRELESS_CURR  = (1u << 1),
    HAL_CAP_TRUE_BYPASS    = (1u << 2),
    HAL_CAP_PSEUDO_BYPASS  = (1u << 3),
    HAL_CAP_CHARGE_DISABLE = (1u << 4),
    HAL_CAP_INPUT_SUSPEND  = (1u << 5),
    HAL_CAP_OPLUS_NATIVE   = (1u << 6) /* OEM policy, not mA or true bypass */
} hal_caps_t;

typedef enum {
    ARB_UNPLUGGED = 0,
    ARB_HARD_CUTOFF,
    ARB_SOC_LIMIT_BYPASS,
    ARB_SOC_LIMIT_STOP,
    ARB_BYPASS_ACTIVE,
    ARB_BYPASS_DEFERRED_LOW_SOC,
    ARB_NIGHT_CAP,
    ARB_THERMAL,
    ARB_CC,
    ARB_CC_THERMAL_CLAMP,
    ARB_MANUAL_STOP,
    ARB_TEMP_BYPASS,
    ARB_GAME_CAP,
    ARB_BYPASS_RETRY,
    ARB_STOP_RETRY,
    ARB_RESUME_RETRY,
    ARB_SENSOR_MISSING
} arb_state_t;

static inline const char *charge_src_name(charge_src_t s) {
    switch (s) {
        case CHG_SRC_WIRED:    return "wired";
        case CHG_SRC_WIRELESS: return "wireless";
        default:               return "none";
    }
}

static inline const char *screen_state_name(screen_state_t s) {
    switch (s) {
        case SCREEN_IDLE:        return "idle";
        case SCREEN_INTERACTIVE: return "interactive";
        default:                 return "unknown";
    }
}

static inline const char *charge_mode_name(charge_mode_t m) {
    return (m == MODE_CC) ? "cc" : "thermal";
}

static inline const char *arb_state_name(arb_state_t st) {
    switch (st) {
        case ARB_UNPLUGGED:               return "unplugged";
        case ARB_HARD_CUTOFF:             return "hard_cutoff";
        case ARB_MANUAL_STOP:             return "manual_stop";
        case ARB_SOC_LIMIT_BYPASS:        return "soc_limit_bypass";
        case ARB_SOC_LIMIT_STOP:          return "soc_limit_stop";
        case ARB_BYPASS_ACTIVE:           return "bypass_active";
        case ARB_BYPASS_DEFERRED_LOW_SOC: return "bypass_deferred_low_soc";
        case ARB_TEMP_BYPASS:             return "temp_bypass";
        case ARB_STOP_RETRY: return "stop_retry";
        case ARB_RESUME_RETRY: return "resume_retry";
        case ARB_SENSOR_MISSING: return "sensor_missing";
        case ARB_BYPASS_RETRY:            return "bypass_retry";
        case ARB_GAME_CAP:                return "game_cap";
        case ARB_NIGHT_CAP:               return "night_cap";
        case ARB_THERMAL:                 return "thermal";
        case ARB_CC:                      return "cc";
        case ARB_CC_THERMAL_CLAMP:        return "cc_thermal_clamp";
        default:                          return "unknown";
    }
}

#endif /* CP_COMMON_H */
