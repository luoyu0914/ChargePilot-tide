#ifndef CP_ENGINE_H
#define CP_ENGINE_H

#include "common.h"
#include "config.h"
#include "predictor.h"

#include <stddef.h>

typedef enum { CHARGE_NO_ACTION, CHARGE_START, CHARGE_STOP } charge_action_t;

/* Values are -1 when omitted; mode uses charge_mode_t. */
typedef struct {
    int amp_ma, wall_deci, mode, bypass;
} cp_session_override_t;

#define CP_SESSION_REQUEST_MAX 128
#define CP_SESSION_OVERRIDE_EMPTY ((cp_session_override_t){-1, -1, -1, -1})

bool engine_parse_session_request(const char *text, size_t len, cp_session_override_t *out);
bool engine_session_active(const cp_session_override_t *session);

typedef struct {
    charge_action_t charge_request; /* one-shot WebUI command */
    double now_s;
    int local_min_of_day; /* 0..1439 */
    charge_src_t src;
    int temp_deci_c;
    int soc;
    int current_ma;
    screen_state_t screen;
    const char *fg_pkg;
    /* Set by profile resolver; zero-initialized callers retain legacy matching. */
    bool app_resolved;
    bool app_game_trigger;
    bool oplus_current; /* policy mA mapped to SVOOC steps, not a linear FCC node */
    bool oplus_plc; /* explicit native request path; not true or pseudo bypass */
    bool app_is_game; /* a non-game app may also explicitly prefer bypass */
    bool block_game_grace;
    bool bypass_applied; /* previous HAL result, not just a request */
    bool app_allow_pseudo;
    bool app_managed;
    bool app_explicit_cc_skip;
    const cp_session_override_t *session;
    const cp_config_t *global_cfg; /* pre-profile limits, when a session is supplied */
    uint32_t hal_caps;
    int hal_wired_max_ma;
    int hal_wireless_max_ma;
} engine_input_t;

typedef struct {
    arb_state_t state;
    charge_action_t next_charge_action;
    int target_ma;          /* -1 when unplugged / no current setpoint */
    bool want_bypass;       /* request bypass mode (wired) */
    bool want_charge_stop;  /* request charge pause/disable */
    int active_wall_deci_c; /* active thermal wall (0.1 degC) */
    pred_result_t pred;
    int thermal_ceiling_ma; /* daily stepper input, not a final current request */
    int thermal_step_ma;    /* actual step, independent of predictor signal */
    int thermal_limit_ma;
    char reason[96];
    char profile_pkg[CP_MAX_PKG_LEN];
    char profile_category[64];
    bool profile_retained;
    int night_local_min; /* minute used for this sample, -1 if unavailable */
    int game_grace_sec; /* remaining, 0 unless holding */
    bool session_active;
    int session_amp_ma, session_wall_deci, session_mode, session_bypass;
} engine_decision_t;

typedef struct {
    int target_ma; /* zero = inactive; preserve the game's stricter protective ceiling */
    double deadline_s; /* zero = still in foreground */
} game_grace_t;

typedef struct {
    game_grace_t game_grace;
    cp_predictor_t predictor;
    bool hard_cutoff_active;
    bool manual_stop;
    bool override_upper; /* user resumed while already at/above the upper limit */
    bool override_lower; /* user paused while already at/below the lower limit */
    bool soc_hold_active;
    double soc_hold_enter_s;
    bool bypass_guard_active;
    bool temp_bypass_active; /* temperature hysteresis, independent of winning policy */
    bool thermally_throttled;
    int thermal_ma;
    double next_rise_guard_s;
    double last_tighten_s;
    double last_relax_s;
    charge_src_t last_src;
} cp_engine_t;

void engine_report_session(engine_decision_t *out, const cp_session_override_t *session);
void engine_init(cp_engine_t *eng);
void engine_reset_session(cp_engine_t *eng);
bool engine_is_night_time(int local_min, int start_min, int end_min);
engine_decision_t engine_step(cp_engine_t *eng, const cp_config_t *cfg, const engine_input_t *in);

#endif /* CP_ENGINE_H */
