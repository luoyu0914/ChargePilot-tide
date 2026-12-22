#include "common.h"
#include "config.h"
#include "engine.h"
#include "hal.h"
#include "scene.h"
#include "app_policy.h"
#include "app_activity.h"
#include "telemetry.h"
#include "history.h"
#include "shadow.h"
#ifdef CP_TIDE_FIXTURE
#include "../tools/thermal_daemon.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>



#ifdef CP_WIRED_PILOT
#ifdef CP_TIDE_FIXTURE
#error "The pilot must never include synthetic grants"
#endif
#include "tide_pilot.h"
#endif

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static bool file_exists(const char *path) {
    struct stat st;
    return (stat(path, &st) == 0);
}

/* Claim the file by rename so a second tap arriving during the read is
 * left for the next tick. Only accept the two literal WebUI commands. */
static charge_action_t take_charge_request(const char *path, const char *claimed) {
    if (rename(path, claimed) != 0) return CHARGE_NO_ACTION;
    char buf[8];
    FILE *fp = fopen(claimed, "r");
    size_t n = fp ? fread(buf, 1, sizeof(buf), fp) : 0;
    if (fp) fclose(fp);
    unlink(claimed);
    if (n && buf[n - 1] == '\n') --n;
    if (n == 5 && memcmp(buf, "start", n) == 0) return CHARGE_START;
    if (n == 4 && memcmp(buf, "stop", n) == 0) return CHARGE_STOP;
    return CHARGE_NO_ACTION;
}

/* Claim the producer's atomic rename before reading. Do not follow links or
 * block on a non-regular request, and read one extra byte to detect oversize. */
static bool take_session_request(const char *path, const char *claimed, bool accept,
                                 cp_session_override_t *session) {
    if (rename(path, claimed) != 0) return false;
    bool applied = false;
    if (accept) {
        int fd = open(claimed, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd >= 0) {
            struct stat st;
            if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
                char buf[CP_SESSION_REQUEST_MAX + 1];
                size_t used = 0;
                while (used < sizeof(buf)) {
                    ssize_t n = read(fd, buf + used, sizeof(buf) - used);
                    if (n < 0 && errno == EINTR) continue;
                    if (n == 0) applied = engine_parse_session_request(buf, used, session);
                    if (n <= 0) break;
                    used += (size_t)n;
                }
            }
            close(fd);
        }
    }
    unlink(claimed);
    return applied;
}

/* A local comparison request contains this daemon's PID and an epoch second.
 * It is not a charge.request, never provides a path and never changes policy. */
static void take_oplus_request(const char *path, const char *claimed, op_comparison_t *test,
                               long now, double boot, bool wired) {
    if (rename(path, claimed)) return;
    int fd = open(claimed, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd >= 0) {
        struct stat st;
        char buf[48];
        if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size < (off_t)sizeof(buf) &&
            read(fd, buf, sizeof(buf)) == st.st_size) {
            buf[st.st_size] = 0;
            long pid, on;
            int end = 0;
            if (sscanf(buf, "%10ld %10ld%n", &pid, &on, &end) == 2 && pid == (long)getpid() &&
                end + 1 == st.st_size && buf[end] == '\n' && (!on || wired))
                oplus_schedule(test, on, now, boot);
        }
        close(fd);
    }
    unlink(claimed);
}

static int acquire_pid_lock(const char *pid_path) {
    int fd = open(pid_path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;

    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;

    if (fcntl(fd, F_SETLK, &fl) != 0) {
        close(fd);
        return -1;
    }

    if (ftruncate(fd, 0) == 0) {
        char buf[32];
        int n = snprintf(buf, sizeof(buf), "%d\n", (int)getpid());
        if (n > 0) {
            ssize_t ignored = write(fd, buf, (size_t)n);
            (void)ignored;
        }
    }
    return fd;
}

static void sleep_interruptible(double sec) {
    if (sec <= 0 || g_stop) return;
    struct timespec req = {(time_t)sec, (long)((sec - (time_t)sec) * 1e9)};
    struct timespec rem = {0, 0};
    while (!g_stop) {
        if (nanosleep(&req, &rem) == 0) break;
        if (errno == EINTR) {
            if (g_stop) break;
            req = rem;
            continue;
        }
        break;
    }
}

static void usage(const char *prog) {
    fprintf(stderr,
            "ChargePilot-tide daemon v%s\n"
            "Usage: %s [--moddir DIR] [--sysfs-root DIR] [--once] [--probe-only] [--export-history] [--history QUERY] [--version]\n",
            CP_VERSION, prog);
}

int main(int argc, char **argv) {
    const char *moddir = "/data/adb/modules/charge_pilot";
    const char *sysfs_override = NULL;
    const char *query = NULL;
    bool export_history = false;
    bool run_once = false;
    bool probe_only = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--moddir") == 0 && i + 1 < argc) {
            moddir = argv[++i];
        } else if (strcmp(argv[i], "--sysfs-root") == 0 && i + 1 < argc) {
            sysfs_override = argv[++i];
        } else if (!strcmp(argv[i], "--history")) {
            if (++i >= argc) return 2;
            query = argv[i];
        } else if (!strcmp(argv[i], "--export-history")) {
            export_history = true;
        } else if (strcmp(argv[i], "--once") == 0) {
            run_once = true;
        } else if (strcmp(argv[i], "--probe-only") == 0) {
            probe_only = true;
        } else if (strcmp(argv[i], "--version") == 0) {
#if defined(CP_PILOT_TEST) || defined(CP_TIDE_FIXTURE) || defined(OP_TEST_DRIVER) || defined(CP_LIMIT_TEST)
            puts("ChargePilot-tide " CP_VERSION " [test]");
#elif defined(CP_WIRED_PILOT)
            puts("ChargePilot-tide " CP_VERSION " [wired-pilot]");
#else
            puts("ChargePilot-tide " CP_VERSION);
#endif
            return 0;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        }
    }

#ifdef CP_TIDE_FIXTURE
    if (!sysfs_override || *sysfs_override != '/' || !sysfs_override[1] || strcmp(moddir, sysfs_override)) return 2;
    tide_trial_t trial = {0};
    unsigned generation = 1;
#endif
    if (query) return history_command(moddir, query);
    if (export_history) return history_export(moddir);

    cp_config_t cfg;
    config_init_defaults(&cfg);

    char conf_path[CP_MAX_PATH];
    char games_path[CP_MAX_PATH];
    char disable_path[CP_MAX_PATH];
    char remove_path[CP_MAX_PATH];
    char pid_path[CP_MAX_PATH];
    char reprobe_path[CP_MAX_PATH];

    snprintf(conf_path, sizeof(conf_path), "%s/config.conf", moddir);
    snprintf(games_path, sizeof(games_path), "%s/games.list", moddir);
    snprintf(disable_path, sizeof(disable_path), "%s/disable", moddir);
    snprintf(remove_path, sizeof(remove_path), "%s/remove", moddir);
    snprintf(pid_path, sizeof(pid_path), "%s/runtime/charged.pid", moddir);
    snprintf(reprobe_path, sizeof(reprobe_path), "%s/runtime/reprobe.trigger", moddir);

    config_load_file(&cfg, conf_path);
    config_load_games(&cfg, games_path);

    cp_hal_t hal;
    hal_init(&hal, moddir, sysfs_override);
    hal_probe(&hal, &cfg);

#ifdef CP_TIDE_FIXTURE
    if (!fixture_ready(&hal)) return 2;
#endif
    if (probe_only) {
        sensor_snapshot_t sens;
        hal_read_sensors(&hal, &sens);
        telemetry_print_probe_json(&hal, &sens);
        return 0;
    }

    cp_telemetry_t tel;
    telemetry_init(&tel, moddir);
    cp_shadow_t shadow = {0};

    int lock_fd = acquire_pid_lock(pid_path);
    if (lock_fd < 0) {
        telemetry_log(&tel, "WARN", "another charged instance holds %s, exiting", pid_path);
        return 1;
    }

#ifdef CP_WIRED_PILOT
    tide_pilot_t pilot = {0};
    snprintf(pilot.request,sizeof(pilot.request),"%s/runtime/tide.request",moddir);
    snprintf(pilot.claimed,sizeof(pilot.claimed),"%s/runtime/tide.processing",moddir);
    snprintf(pilot.consent,sizeof(pilot.consent),"%s/runtime/tide.adaptive",moddir);

    tel.pilot_device = !run_once && pilot_device(&hal);
    if (tel.pilot_device) {
        /* Process a pending revoke even if the daemon died before consuming it. */
        if (file_exists(pilot.claimed)) {
            unlink(pilot.consent);
            unlink(pilot.claimed);
        }
        if (pilot_take(&pilot) < 0) unlink(pilot.consent);
        tel.pilot_authorized = pilot_consent(&pilot,&hal,false);
    }
#endif
    char request_path[CP_MAX_PATH], claimed_path[CP_MAX_PATH];
    snprintf(request_path, sizeof(request_path), "%s/runtime/charge.request", moddir);
    snprintf(claimed_path, sizeof(claimed_path), "%s/runtime/charge.processing", moddir);
    unlink(request_path); /* Do not replay commands from a previous daemon session. */
    unlink(claimed_path);

    char session_path[CP_MAX_PATH], session_claimed[CP_MAX_PATH];
    snprintf(session_path, sizeof(session_path), "%s/runtime/session.request", moddir);
    snprintf(session_claimed, sizeof(session_claimed), "%s/runtime/session.processing", moddir);
    unlink(session_path);
    unlink(session_claimed);
    char op_path[CP_MAX_PATH], op_claimed[CP_MAX_PATH];
    if (hal.op_scope == OP_PJX_15_6118) {
        snprintf(op_path, sizeof(op_path), "%s/runtime/pjx110.compare", moddir);
        snprintf(op_claimed, sizeof(op_claimed), "%s/runtime/pjx110.processing", moddir);
        unlink(op_path);
        unlink(op_claimed);
    }
    if (!run_once) op_control_start(&hal);
    cp_session_override_t session = CP_SESSION_OVERRIDE_EMPTY;
    double session_unplug_since_s = -1.0;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    cp_scene_t scene;
    /* A root manager may export TZ=UTC, masking Android's own time zone. */
    if (access("/system/bin/date", X_OK) == 0) unsetenv("TZ");
    scene_init(&scene, hal.sysfs_root);

    cp_app_policy_t *policy = app_policy_create(moddir);
    cp_app_activity_t activity;
    app_activity_init(&activity, hal.sysfs_root);
    int candidate_user = -1;
    bool profile_read_failed = false;
    cp_engine_t engine;
    engine_init(&engine);

    hal_load_limits(&hal);
#ifdef CP_TIDE_FIXTURE
    if (hal.restore_pending && !cfg.dry_run) {
        sensor_snapshot_t start;
        tide_grant_t grant;
        if (hal_read_source(&hal, &start) || !fixture_admitted(&hal, &cfg, start.src, generation, &grant) ||
            !hal_fixture_resume(&hal, start.src)) return 2;
    }
#endif
    bool auto_dry_run = hal.boot_unavailable || !hal_has_writable_control(&hal);
    telemetry_log(&tel, "INFO",
                  "ChargePilot-tide v%s started (device=%s backend=%s caps=0x%x dry_run=%d auto_dry_run=%d)",
                  CP_VERSION, hal.device, hal.backend_name, hal.caps, cfg.dry_run, auto_dry_run ? 1 : 0);

    if (auto_dry_run) {
        telemetry_log(&tel, "WARN",
                      hal.boot_unavailable ? "boot identity unavailable; generic control disabled" :
                      "no configured writable control; automatic probes are observation only");
    }

    sensor_snapshot_t last_sens;
    engine_decision_t last_dec;
    memset(&last_sens, 0, sizeof(last_sens));
    memset(&last_dec, 0, sizeof(last_dec));
    engine_report_session(&last_dec, NULL);
    snprintf(last_sens.status, sizeof(last_sens.status), "Unknown");
    snprintf(last_sens.protocol, sizeof(last_sens.protocol), "None");
    double last_full_s = -1000.0;
    bool sample_failed = false;
    unlink(reprobe_path); /* A trigger left by an older process cannot acknowledge a new warning. */
    bool deferred_probe = false;
    int retries = 0;
    bool prev_effective_dry_run = (cfg.dry_run != 0) || auto_dry_run;

    while (!g_stop) {
        if (file_exists(disable_path) || file_exists(remove_path)) {
            telemetry_log(&tel, "INFO", "module disable/remove marker detected; shutting down");
            break;
        }

        /* Hot-reload config.conf and games.list by mtime/inode */
        bool hal_changed = false;
        int reloaded = config_reload_if_changed(&cfg, conf_path, games_path, &hal_changed);
        if (reloaded) {
            engine.game_grace = (game_grace_t){0};
            telemetry_log(&tel, "INFO", "reloaded config (flags=%d mode=%s dry_run=%d)",
                          reloaded, charge_mode_name(cfg.charge_mode), cfg.dry_run);
        }

        /* Keep the old paths until release is complete. A failed release
         * pauses policy writes; only an explicit probe restarts the retry budget. */
        bool explicit_probe = file_exists(reprobe_path);
        bool want_reprobe = hal_changed || explicit_probe;
        bool entering_dry = cfg.dry_run && !prev_effective_dry_run;
        if (explicit_probe) unlink(reprobe_path);
        if (want_reprobe) {
            engine.game_grace = (game_grace_t){0};
            deferred_probe = true;
        }
        if (explicit_probe) {
            retries = 0;
            /* Only a subsequent active probe acknowledges a prior takeover. */
            if (!cfg.dry_run) hal_acknowledge_yield(&hal);
        }
        bool retry = hal.restore_pending && !cfg.dry_run && retries < 2;
        if (retry) ++retries;
        if (retry || (!hal.restore_pending && (want_reprobe || entering_dry))) {
            hal_restore_defaults(&hal, false);
        }
        if (deferred_probe && !hal.restore_pending) {
            tel.mismatch_samples = 0;
            hal_probe(&hal, &cfg);
            hal_load_limits(&hal);
            if (!run_once) op_control_start(&hal);
            auto_dry_run = hal.boot_unavailable || !hal_has_writable_control(&hal);
            want_reprobe = true;
            deferred_probe = false;
            telemetry_log(&tel, "INFO", "HAL re-probed (backend=%s caps=0x%x auto_dry_run=%d)",
                          hal.backend_name, hal.caps, auto_dry_run ? 1 : 0);
        }
        if (hal.op_scope == OP_NONE) {
            auto_dry_run = hal.boot_unavailable || hal.switch_pending || hal.lease_blocked || hal.restore_pending || hal.restore_yielded || !hal_has_writable_control(&hal);
            if (!hal.restore_pending) retries = 0;
        }
        bool effective_dry_run = (cfg.dry_run != 0) || auto_dry_run;
        tel.tide_phase = NULL;
        tel.tide_cap_ma = 0;
#ifdef CP_TIDE_FIXTURE
        if (!fixture_ready(&hal)) break;
        if (reloaded || want_reprobe || entering_dry) {
            trial = (tide_trial_t){0};
            ++generation;
        }
#endif
        if (entering_dry) telemetry_log(&tel, "INFO", "entered Dry-Run mode");
        prev_effective_dry_run = effective_dry_run;
        if (effective_dry_run) {
            session = CP_SESSION_OVERRIDE_EMPTY;
            session_unplug_since_s = -1.0;
        }

        charge_action_t request = take_charge_request(request_path, claimed_path);
        double now_s = scene_monotonic_sec();
#ifdef CP_WIRED_PILOT
        int pilot_action = tel.pilot_device ? pilot_take(&pilot) : 0;
        if (pilot_action < 0) {
            if (unlink(pilot.consent) && errno != ENOENT)
                telemetry_log(&tel,"ERROR","wired consent removal failed");
            tel.pilot_authorized = pilot_consent(&pilot,&hal,false);
        }
        if (tel.pilot_device && want_reprobe) tel.pilot_authorized = pilot_consent(&pilot,&hal,false);
        if (reloaded || want_reprobe || effective_dry_run || pilot_action < 0) {
            pilot_end(&pilot,&tel);
            pilot_action = 0;
        }
#endif
        sensor_snapshot_t sens;
        int source_rc = hal_read_source(&hal, &sens);
        /* Keep the original plug detection cadence. When steadily unplugged,
         * combine expensive battery reads and writes into a <=45s heartbeat.
         * Never skip a transition, an outstanding restore or a session timer. */
        if (!run_once && !source_rc && sens.src == CHG_SRC_NONE &&
            last_sens.valid && last_sens.src == CHG_SRC_NONE && !sample_failed &&
            !engine_session_active(&session) && !hal.touched_hardware && !hal.op_control.automatic &&
            !hal.applied_bypass && !hal.applied_stop && !reloaded && !want_reprobe &&
            request == CHARGE_NO_ACTION && now_s >= last_full_s &&
            now_s - last_full_s + cfg.unplug_poll_sec <= 45.5) {
            take_session_request(session_path, session_claimed, false, &session);
            sleep_interruptible(cfg.unplug_poll_sec);
            continue;
        }
        if (source_rc || hal_finish_sample(&hal, &sens) != 0 || !sens.valid) {
            hal.op_meter = (op_meter_t){0};
            hal.op_watch = (op_watch_t){0};
            if (hal.op_scope == OP_PJX_15_6118) {
                if (!run_once) op_control_poll(&hal,&cfg,NULL);
                auto_dry_run=true;
                unlink(op_path);
                oplus_observe(&hal.op_test, time(NULL), now_s, NULL, NULL, 0, 0, 0);
            }
            take_session_request(session_path, session_claimed, false, &session);
            /* Invalid samples interrupt evidence of a continuous disconnect. */
            session_unplug_since_s = -1.0;
            /* An invalid sample is not an unplug event. Keep the session latches
             * and last applied controls until a valid sample lets us arbitrate. */
#ifdef CP_WIRED_PILOT
            if (pilot.cap) pilot.state.reserve.gap = true;
#endif
            if (!sample_failed) telemetry_log(&tel, "WARN", "sensor read failed; retaining charging session");
#ifdef CP_TIDE_FIXTURE
            if (!source_rc && !effective_dry_run && !g_stop && trial.lease.source == sens.src) {
                engine_input_t missing = {.src=sens.src, .now_s=now_s, .charge_request=request};
                fixture_step(&trial, generation, &hal, &cfg, &tel, &sens, &missing, NULL);
            }
#endif
            sample_failed = true;
            shadow = (cp_shadow_t){0};
            engine.game_grace = (game_grace_t){0};
            predictor_reset(&engine.predictor);
            engine_decision_t unavailable = last_dec;
            unavailable.game_grace_sec = 0;
            engine_report_session(&unavailable, &session);
            unavailable.state = ARB_SENSOR_MISSING;
            unavailable.next_charge_action = CHARGE_NO_ACTION;
            snprintf(unavailable.reason, sizeof(unavailable.reason), "%s", request == CHARGE_NO_ACTION ?
                     "sensor_missing_last_sample_shown" : "request_rejected_sensor_missing");
            telemetry_write_status(&tel, true, auto_dry_run, &cfg, &cfg, &hal, &last_sens, &unavailable, SCREEN_UNKNOWN, "");
            if (run_once) break;
            int retry_s = sens.src == CHG_SRC_NONE && !hal.touched_hardware ? cfg.unplug_poll_sec : cfg.poll_sec;
            if ((hal.op_control.automatic || hal.op_control.held) && retry_s>5) retry_s=5;
            sleep_interruptible(engine_session_active(&session) ? 1 : retry_s);
            continue;
        }

        if (hal.op_scope == OP_PJX_15_6118) {
            bool charging = sens.src == CHG_SRC_WIRED && !strcmp(sens.status, "Charging");
            oplus_watch(&hal.op_watch, sens.src == CHG_SRC_WIRED ? &sens.op : NULL,
                        now_s, sens.soc, sens.temp_deci_c);
            oplus_update_meter(&hal.op_meter, &sens.op, now_s, charging, sens.soc, sens.raw_current);
            const unsigned old_armed=hal.op_control.armed;
            if (!run_once) op_control_poll(&hal,&cfg,&sens);
            if (!old_armed || !hal.op_control.armed || ((old_armed^hal.op_control.armed)&OP_STOP)) {
                request=CHARGE_NO_ACTION;
                engine.manual_stop=false;
                engine.override_lower=engine.override_upper=false;
            }
            auto_dry_run = !hal_has_writable_control(&hal);
            effective_dry_run = cfg.dry_run || auto_dry_run;
            prev_effective_dry_run = effective_dry_run;
            long now = time(NULL);
            bool ready = !hal.op_control.automatic && !hal.op_control.armed && !hal.op_control.held && sens.src == CHG_SRC_WIRED && sens.op.usb_online == 1 && sens.op.raw_valid && cfg.poll_sec <= 5;
            take_oplus_request(op_path, op_claimed, &hal.op_test, now, now_s, ready);
            oplus_observe(&hal.op_test, now, now_s, sens.src == CHG_SRC_WIRED ? &sens.op : NULL,
                          sens.status, (int)sens.raw_current, sens.temp_deci_c, sens.soc);
        }
        bool recovered = sample_failed;
        sample_failed = false;
        bool plugged = sens.src == CHG_SRC_WIRED || sens.src == CHG_SRC_WIRELESS;
        /* Check the deadline before resetting on a reconnect sample. */
        if (session_unplug_since_s >= 0.0 && now_s - session_unplug_since_s >= 10.0)
            session = CP_SESSION_OVERRIDE_EMPTY;
        if (plugged || !engine_session_active(&session))
            session_unplug_since_s = -1.0;
        else if (session_unplug_since_s < 0.0)
            session_unplug_since_s = now_s;
        uint32_t session_caps = sens.src == CHG_SRC_WIRELESS ? HAL_CAP_WIRELESS_CURR :
                                HAL_CAP_WIRED_CURR | HAL_CAP_TRUE_BYPASS;
        if (hal.op_control.automatic && (hal.op_control.armed & (OP_SLOW|OP_PLC)))
            session_caps |= HAL_CAP_OPLUS_NATIVE;
        cp_session_override_t next_session=session;
        unsigned native=hal.op_control.armed;
        if (hal.op_scope==OP_PJX_15_6118) {
            if (!(native&OP_SLOW)) session.amp_ma=session.wall_deci=session.mode=-1;
            if (!(native&OP_PLC)) session.bypass=-1;
        }
        if (take_session_request(session_path, session_claimed,
                                 !effective_dry_run && plugged && (hal.caps & session_caps), &next_session) &&
            (hal.op_scope!=OP_PJX_15_6118 ||
             (((native&OP_SLOW) || (next_session.amp_ma<0 && next_session.wall_deci<0 && next_session.mode<0)) &&
              ((native&OP_PLC) || next_session.bypass<0)))) {
            session=next_session;
            telemetry_log(&tel, "INFO", "temporary session override %s",
                          engine_session_active(&session) ? "updated" : "cleared");
        }

        bool refresh_scene = recovered || reloaded || want_reprobe || !last_sens.valid || last_sens.src != sens.src;
        if (plugged && policy) {
            int rc = app_policy_reload(policy);
            if (rc > 0) {
                engine.game_grace = (game_grace_t){0};
                refresh_scene = true;
            }
            if (rc < 0 && !profile_read_failed)
                telemetry_log(&tel, "WARN", "app profile reload rejected; keeping last valid rules");
            profile_read_failed = rc < 0;
        }
        screen_state_t scr = SCREEN_UNKNOWN;
        const char *fg_pkg = "";
        if (sens.src != CHG_SRC_NONE) {
            /* Avoid an extra dumpsys power every second during long holds.
             * Check backlight every tick; refresh wakefulness at most 3s apart. */
            bool game_watch = engine.game_grace.target_ma > 0;
            bool refresh_power = refresh_scene || (game_watch && now_s - scene.last_screen_check_s >= 3.0);
            scr = scene_get_screen(&scene, now_s, refresh_power);
            bool need_fg = scr == SCREEN_INTERACTIVE &&
                           ((policy && app_policy_has_entries(policy)) || cfg.games_count > 0);
            /* Neither reloading rules nor switching apps during a hold should
             * re-arm the timer from an old cached foreground game. */
            fg_pkg = scene_get_fg_pkg(&scene, now_s, need_fg, refresh_scene || game_watch);
        } else {
            scene_get_fg_pkg(&scene, now_s, false, false);
        }
        cp_app_result_t profile = {0};
        const cp_config_t *effective = &cfg;
        if (policy) {
            const char *candidate = app_policy_retained_candidate(policy);
            if (sens.src != CHG_SRC_NONE && scr == SCREEN_IDLE && candidate && *candidate) {
                cp_activity_result_t evidence = app_activity_check_user(&activity, candidate, candidate_user, now_s);
                if (evidence == CP_ACTIVITY_ACTIVE) app_policy_note_active(policy, now_s);
                else if (evidence == CP_ACTIVITY_ENDED) app_policy_note_ended(policy);
            } else app_activity_reset(&activity);
            app_policy_resolve(policy, &cfg, sens.src, scr, fg_pkg, now_s, &profile);
            if (scr == SCREEN_INTERACTIVE)
                candidate_user = profile.pkg[0] ? scene.last_fg_user : -1;
            else if (!profile.retained) candidate_user = -1;
            effective = &profile.cfg;
        }

        engine_input_t in;
        memset(&in, 0, sizeof(in));
        in.charge_request = effective_dry_run ? CHARGE_NO_ACTION : request;
        in.now_s = scene_monotonic_sec(); /* focus probe may block */
        in.local_min_of_day = plugged && cfg.night_enable ?
            scene_get_local_min_of_day(&scene, in.now_s, reloaded || want_reprobe || last_sens.src != sens.src) : -1;
        in.src = sens.src;
        in.temp_deci_c = sens.temp_deci_c;
        in.soc = sens.soc;
        in.current_ma = sens.charge_ma;
        in.screen = scr;
        in.fg_pkg = profile.pkg[0] ? profile.pkg : fg_pkg;
        in.app_resolved = policy != NULL;
        in.app_game_trigger = profile.game_trigger;
        in.app_is_game = !strcmp(profile.category, "game");
        in.block_game_grace = profile.block_game_grace ||
                              (profile.block_pseudo_grace && !(hal.caps & HAL_CAP_TRUE_BYPASS));
        in.bypass_applied = !effective_dry_run && hal.applied_bypass && !hal.applied_stop &&
                            (!hal.bypass_result || strcmp(hal.bypass_result, "enable_failed") != 0);
        in.app_allow_pseudo = profile.allow_pseudo;
        in.app_managed = profile.managed;
        in.app_explicit_cc_skip = profile.explicit_cc_skip;
        in.session = &session;
        in.global_cfg = &cfg;
        in.hal_caps = hal.caps;
        in.oplus_current = hal.op_control.automatic && (hal.op_control.armed & OP_SLOW);
        in.oplus_plc = (hal.op_control.armed & OP_PLC) != 0;
        in.hal_wired_max_ma = hal.wired_hw_max_ma;
        in.hal_wireless_max_ma = hal.wireless_hw_max_ma;

        /* Native upper-limit control already owns SOC hysteresis. Never layer
         * an MMI stop on top, or lift it via a generic manual override. */
        cp_config_t native_cfg;
        const cp_config_t *decision_cfg = effective;
        if (hal.op_control.armed) {
            native_cfg=*effective;
            if ((hal.op_control.armed&OP_SOC) || !(hal.op_control.armed&OP_STOP)) native_cfg.soc_limit_enable=0;
            /* Power steps are not a direct CC path. Never skip thermal limits. */
            native_cfg.cc_bypass_thermal_wall=0;
            if (!(hal.op_control.armed&OP_PLC)) {
                native_cfg.bypass_manual=0;
                if (native_cfg.game_policy==GAME_POLICY_BYPASS && !in.oplus_current) native_cfg.bypass_auto_game=0;
                if (in.oplus_current) native_cfg.game_policy=GAME_POLICY_CURRENT;
            }
            decision_cfg=&native_cfg;
        }
        engine_decision_t dec = engine_step(&engine, decision_cfg, &in);
        snprintf(dec.profile_pkg, sizeof(dec.profile_pkg), "%s", profile.pkg);
        snprintf(dec.profile_category, sizeof(dec.profile_category), "%s", profile.category);
        dec.profile_retained = profile.retained;
        if (hal.op_control.armed && (g_stop || profile_read_failed || in.now_s-now_s>5 ||
            file_exists(disable_path) || file_exists(remove_path))) {
            op_control_release(&hal);
            auto_dry_run=effective_dry_run=true;
        }
        bool handled = false;
#ifdef CP_TIDE_FIXTURE
        if (!plugged || (trial.lease.generation && trial.lease.source != sens.src)) trial = (tide_trial_t){0};
        if (plugged && !effective_dry_run) {
            if ((g_stop || profile_read_failed || in.now_s-now_s > 5) &&
                !dec.want_charge_stop && dec.state != ARB_HARD_CUTOFF) {
                handled = true;
                tel.tide_phase = "locked";
            }
            else handled = fixture_step(&trial, generation, &hal, decision_cfg, &tel, &sens, &in, &dec);
        }
#endif
#ifdef CP_WIRED_PILOT
        bool adapting = pilot_prepare(&pilot,&tel,pilot_action,&hal,decision_cfg,&sens,&in,&dec,
            effective_dry_run || profile_read_failed || g_stop || in.now_s-now_s > 5);
#endif
        if (!handled) {
            int rc = hal_apply_decision(&hal, effective, &sens, &dec, now_s, effective_dry_run);
#ifdef CP_WIRED_PILOT
            tel.pilot_ready = tel.pilot_device && !effective_dry_run && !rc && sens.src == CHG_SRC_WIRED &&
                dec.state == ARB_THERMAL && !dec.want_bypass && !dec.want_charge_stop &&
                hal.limit_confirmed && hal.applied_wired_ma > 1000 && hal.applied_wired_ma == dec.target_ma &&
                sens.wired_readback == hal.applied_wired_ma*(hal.wired_unit_ua ? 1000L : 1L) &&
                sens.current_valid && sens.charge_ma > 0 && !strcmp(sens.status,"Charging") &&
                sens.temp_deci_c >= 100 && sens.temp_deci_c < dec.active_wall_deci_c &&
                pilot_channel(&hal,decision_cfg) && pilot_online(&hal);
            if (adapting) pilot_confirm(&pilot,&tel,&hal,&dec,in.now_s,rc);
#else
            (void)rc;
#endif
        }
        if (!effective_dry_run && !hal.limit_unconfirmed && !dec.want_charge_stop && dec.state != ARB_HARD_CUTOFF &&
            (hal.boot_unavailable || hal.restore_yielded || hal.lease_blocked) && hal.touched_hardware)
            hal_restore_defaults(&hal, false);
        if (hal.boot_unavailable || hal.switch_pending || hal.lease_blocked || hal.restore_pending || hal.restore_yielded) {
            auto_dry_run = effective_dry_run = true;
            dec.next_charge_action = CHARGE_NO_ACTION;
        } else if (hal.op_scope == OP_PJX_15_6118) {
            auto_dry_run = !hal_has_writable_control(&hal);
            if (auto_dry_run || !(hal.op_control.armed&OP_STOP)) dec.next_charge_action=CHARGE_NO_ACTION;
            if (!auto_dry_run && !in.oplus_current) dec.target_ma=0;
        } else if (!effective_dry_run && dec.want_charge_stop != hal.applied_stop) {
            snprintf(dec.reason, sizeof(dec.reason), "%s_%s_retry", arb_state_name(dec.state),
                     dec.want_charge_stop ? "stop_failed" : "resume_failed");
            dec.state = dec.want_charge_stop ? ARB_STOP_RETRY : ARB_RESUME_RETRY;
        } else if (!effective_dry_run && !dec.want_charge_stop && !dec.want_bypass && hal.applied_bypass) {
            snprintf(dec.reason, sizeof(dec.reason), "bypass_disable_failed_retry");
            dec.state = ARB_BYPASS_RETRY;
        } else if (!effective_dry_run && dec.want_bypass && (hal.caps & (HAL_CAP_TRUE_BYPASS | HAL_CAP_PSEUDO_BYPASS)) && !hal.applied_bypass) {
            snprintf(dec.reason, sizeof(dec.reason), "%s_enable_failed_retry", arb_state_name(dec.state));
            dec.state = ARB_BYPASS_RETRY; /* Keep the request; HAL retries next poll. */
        }

        /* CPU telemetry is sampled after arbitration and hardware control. */
        cpu_temp_sample(&tel.cpu, hal.sysfs_root, now_s, want_reprobe);
        if (plugged || last_sens.src != CHG_SRC_NONE || (sens.current_valid && session_unplug_since_s < 0) || run_once) {
            const char *control = hal.restore_yielded ? "yielded" :
                (hal.switch_pending || hal.lease_blocked || hal.restore_pending) ? "pending" :
                (cfg.dry_run || auto_dry_run) ? "observe" : "active";
            /* Advisory only. The HAL has already consumed the real decision. */
            if (reloaded || want_reprobe) shadow = (cp_shadow_t){0};
            char extra[112];
            shadow_sample(&shadow, cfg.thermal_shadow, &in, &dec, decision_cfg->min_safe_ma,
                          sens.current_valid && !profile_read_failed && !hal.limit_unconfirmed &&
                          !hal.applied_stop && !hal.applied_bypass && !hal.boot_unavailable &&
                          !strcmp(control, effective_dry_run ? "observe" : "active"), extra);
            if (cfg.thermal_shadow && !tel.tide_phase) {
                tel.tide_phase = shadow.observer.ready ? "observe" : shadow.tick ? "warming" : "paused";
            }
            telemetry_append_history(&tel, &sens, &dec, control, extra);
        }
        int written = telemetry_write_status(&tel, true, auto_dry_run, &cfg, effective, &hal, &sens, &dec, scr, fg_pkg);
        last_full_s = written == 0 ? now_s : -1000.0;

        last_sens = sens;
        last_dec = dec;

        if (run_once) break;
        int wait_s = (sens.src == CHG_SRC_NONE) ? cfg.unplug_poll_sec : cfg.poll_sec;
        if ((hal.op_control.automatic || hal.op_control.held) && wait_s>5) wait_s=5;
        /* Recovery needs at least eight samples in the last minute, even
         * when a long poll interval was configured. */
        if (engine.thermally_throttled && wait_s > 6) wait_s = 6;
        if (engine.game_grace.target_ma && wait_s > 3) wait_s = 3;
        if (dec.state == ARB_BYPASS_RETRY && wait_s > 3) wait_s = 3;
        if ((session_unplug_since_s >= 0.0 || dec.game_grace_sec > 0) && wait_s > 1) wait_s = 1;
        if (plugged) {
            /* Include probe and storage time; never burst to fill missed samples. */
            double remaining = 1.0 - (scene_monotonic_sec() - now_s);
            sleep_interruptible(remaining > 0.0 && remaining <= 1.0 ? remaining : 1.0);
        } else sleep_interruptible(wait_s);
    }

    /* A pending generic release in observation mode is not permission to retry. */
    if (!hal.restore_pending) hal_restore_defaults(&hal, false);
    engine_report_session(&last_dec, NULL);
    const bool pending_restore = hal.op_control.held != 0 || hal.switch_pending || hal.lease_blocked || hal.restore_pending;
    auto_dry_run = hal.boot_unavailable || hal.switch_pending || hal.lease_blocked || hal.restore_pending || hal.restore_yielded || !hal_has_writable_control(&hal);
    const char *reason = hal.op_control.held ? "oplus_restore_pending" :
                         hal.switch_pending ? "hal_switch_unconfirmed" :
                         (hal.lease_blocked || hal.restore_pending) ? "hal_restore_pending" :
                         hal.restore_yielded ? "hal_restore_yielded" :
                         hal.boot_unavailable ? "boot_identity_unavailable" : "daemon_stopped_restored";
    snprintf(last_dec.reason, sizeof(last_dec.reason), "%s", reason);
    telemetry_write_status(&tel, false, auto_dry_run, &cfg, &cfg, &hal, &last_sens, &last_dec, SCREEN_UNKNOWN, "");
    telemetry_log(&tel, pending_restore ? "WARN" : "INFO", "stopped; %s", reason);

    app_policy_destroy(policy);
    close(lock_fd);
    unlink(pid_path);
    return 0;
}
