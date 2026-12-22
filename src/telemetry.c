#include "telemetry.h"
#include "history.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>

/* Count and trim walk the entire CSV; batch those sequential passes. */
#define HISTORY_BUFFER_SIZE (16 * 1024)

static void json_escape(const char *src, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 2 < dst_sz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c == '\n') {
            dst[j++] = '\\';
            dst[j++] = 'n';
        } else if (c == '\r') {
            dst[j++] = '\\';
            dst[j++] = 'r';
        } else if (c == '\t') {
            dst[j++] = '\\';
            dst[j++] = 't';
        } else if (c < 0x20) {
            continue;
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static int ensure_dir(const char *dir) {
    struct stat st;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    return mkdir(dir, 0755);
}

int telemetry_init(cp_telemetry_t *tel, const char *moddir) {
    if (!tel || !moddir) return -1;
    memset(tel, 0, sizeof(*tel));

    snprintf(tel->runtime_dir, sizeof(tel->runtime_dir), "%s/runtime", moddir);
    ensure_dir(tel->runtime_dir);
    snprintf(tel->status_path, sizeof(tel->status_path), "%s/status.json", tel->runtime_dir);
    snprintf(tel->history_path, sizeof(tel->history_path), "%s/history.csv", tel->runtime_dir);
    snprintf(tel->log_path, sizeof(tel->log_path), "%s/daemon.log", tel->runtime_dir);

    /* Count existing history rows if file exists */
    FILE *fp = fopen(tel->history_path, "r");
    if (fp) {
        char io_buf[HISTORY_BUFFER_SIZE];
        setvbuf(fp, io_buf, _IOFBF, sizeof(io_buf));
        char line[256];
        int count = 0;
        while (fgets(line, sizeof(line), fp)) count++;
        fclose(fp);
        tel->history_rows = (count > 0) ? (count - 1) : 0;
    }
    return 0;
}

void telemetry_log(cp_telemetry_t *tel, const char *level, const char *fmt, ...) {
    if (!tel || !tel->log_path[0]) return;

    struct stat st;
    if (stat(tel->log_path, &st) == 0 && st.st_size >= CP_LOG_MAX_BYTES) {
        char prev[CP_MAX_PATH];
        snprintf(prev, sizeof(prev), "%s.prev", tel->log_path);
        rename(tel->log_path, prev);
    }

    FILE *fp = fopen(tel->log_path, "a");
    if (!fp) return;

    time_t now = time(NULL);
    struct tm tmb;
    gmtime_r(&now, &tmb);
    fprintf(fp, "%04d-%02d-%02dT%02d:%02d:%02dZ [%s] ",
            tmb.tm_year + 1900, tmb.tm_mon + 1, tmb.tm_mday,
            tmb.tm_hour, tmb.tm_min, tmb.tm_sec,
            level ? level : "INFO");

    va_list ap;
    va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    va_end(ap);
    fputc('\n', fp);
    fclose(fp);
}

static const char *switch_check(const char *command, bool pending, bool binder) {
    if (pending) return "unconfirmed";
    if (!command || !strstr(command, "_ok")) return "none";
    return binder ? "unavailable" : "match";
}

int telemetry_write_status(cp_telemetry_t *tel,
                           bool running,
                           bool auto_dry_run,
                           const cp_config_t *global,
                           const cp_config_t *cfg,
                           const cp_hal_t *hal,
                           const sensor_snapshot_t *sens,
                           const engine_decision_t *dec,
                           screen_state_t screen,
                           const char *fg_pkg) {
    if (!tel || !global || !cfg || !hal || !sens || !dec) return -1;

    char tmp_path[CP_MAX_PATH];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", tel->status_path);

    FILE *fp = fopen(tmp_path, "w");
    if (!fp) return -1;

    char e_dev[128], e_model[128], e_be[128], e_prof[128], e_reason[256], e_fg[256];
    char e_app[256], e_cat[128];
    json_escape(dec->profile_pkg, e_app, sizeof(e_app));
    json_escape(dec->profile_category, e_cat, sizeof(e_cat));
    char e_status[64], e_proto[64], e_wn[CP_MAX_PATH * 2], e_wln[CP_MAX_PATH * 2];
    char e_bpn[CP_MAX_PATH * 2], e_spn[CP_MAX_PATH * 2];

    json_escape(hal->device, e_dev, sizeof(e_dev));
    json_escape(hal->model, e_model, sizeof(e_model));
    json_escape(hal->backend_name, e_be, sizeof(e_be));
    json_escape(hal->profile_used, e_prof, sizeof(e_prof));
    json_escape(dec->reason, e_reason, sizeof(e_reason));
    json_escape(fg_pkg ? fg_pkg : "", e_fg, sizeof(e_fg));
    json_escape(sens->status, e_status, sizeof(e_status));
    json_escape(sens->protocol, e_proto, sizeof(e_proto));
    json_escape(hal->wired_node, e_wn, sizeof(e_wn));
    json_escape(hal->wireless_node, e_wln, sizeof(e_wln));
    json_escape(hal->bypass_node, e_bpn, sizeof(e_bpn));
    json_escape(hal->stop_node, e_spn, sizeof(e_spn));

    bool effective_dry_run = (cfg->dry_run != 0) || auto_dry_run;
    long ts = (long)time(NULL);

    bool valid = running && sens->valid && dec->state != ARB_SENSOR_MISSING;
    bool plugged = valid && sens->src != CHG_SRC_NONE;
    bool wired = sens->src == CHG_SRC_WIRED;
    const char *bp = hal->bypass_result ? hal->bypass_result : "none";
    const char *limit = hal->limit_unconfirmed ? "unconfirmed" : !plugged ? "idle" : effective_dry_run ? "observe" :
        !(wired ? hal->wired_node[0] : hal->wireless_node[0]) ? "unsupported" :
        hal->limit_write_failed ? "failed" :
        hal->limit_command && !strcmp(hal->limit_command, "retained") ? "retained" :
        wired && !dec->want_bypass && hal->applied_bypass && hal->applied_wired_ma != dec->target_ma ? "deferred" :
        !hal->limit_command ? "idle" : "ok";
    bool withheld = tel->tide_phase && !strcmp(tel->tide_phase, "locked") &&
                    !hal->limit_write_failed && !hal->limit_unconfirmed;
    if (withheld) limit = "idle";
    const op_control_t *op=&hal->op_control;
    if (wired && op->automatic && !effective_dry_run) {
        limit=(op->blocked&OP_SLOW) ? "failed" : !(op->armed&OP_SLOW) ? "unsupported" :
              !op->policy_ma ? "idle" : !(op->held&OP_SLOW) ? "no_svooc" :
              op->lease[OP_SLOW_SLOT].pending ? "step_pending" : "step_readback";
    }
    const char *mode = charge_mode_name(dec->session_mode >= 0 ? (charge_mode_t)dec->session_mode : cfg->charge_mode);
    const char *state = running ? arb_state_name(dec->state) : "stopped";
    const char *signal = plugged ? pred_signal_name(dec->pred.signal) : "none";
    /* Do not log package identifiers or a new event for every temperature tick. */
    char key[sizeof(tel->policy_key)];
    snprintf(key, sizeof(key),
             "state=%s src=%s mode=%s dry=%d target=%d wall=%d signal=%s category=%s retained=%d "
             "session=%d,%d,%d,%d bypass=%d bp=%s stop=%d limit=%s ceiling=%d grace=%d horizon=%d",
             state, valid ? charge_src_name(sens->src) : "unknown", mode, effective_dry_run,
             plugged ? dec->target_ma : -1, plugged ? dec->active_wall_deci_c : 0,
             signal, dec->profile_category[0] ? dec->profile_category : "-", dec->profile_retained,
             dec->session_amp_ma, dec->session_wall_deci, dec->session_mode, dec->session_bypass,
             dec->want_bypass, bp, dec->want_charge_stop, limit, plugged ? dec->thermal_ceiling_ma : 0,
             plugged && dec->game_grace_sec > 0, cfg->pred_horizon_s);
    bool profile_changed = strcmp(tel->last_profile, dec->profile_pkg) != 0;
    if (strcmp(key, tel->policy_key) || profile_changed || (plugged && dec->thermal_step_ma)) {
        char reason[sizeof(dec->reason)];
        snprintf(reason, sizeof(reason), "%s", dec->reason);
        reason[strcspn(reason, ":")] = '\0';
        telemetry_log(tel, "POLICY", "%s changed=%d temp=%.1f pred=%.2f control=%.2f slope=%.3f step=%d reason=%s",
                      key, profile_changed, valid ? sens->temp_deci_c / 10.0 : 0,
                      plugged ? dec->pred.pred_temp_c : 0, plugged ? dec->pred.control_temp_c : 0,
                      plugged ? dec->pred.slope_c_per_min : 0,
                      plugged ? dec->thermal_step_ma : 0, reason);
        strcpy(tel->policy_key, key);
        snprintf(tel->last_profile, sizeof(tel->last_profile), "%s", dec->profile_pkg);
    }
    fprintf(fp, "{\n"
            "  \"sample_valid\": %s,\n"
            "  \"game_grace_sec\": %d, \"game_grace_duration_s\": %d,\n"
            "  \"global_wired_ma\": %d, \"global_wireless_ma\": %d, \"global_screen_ma\": %d,\n"
            "  \"hal_wired_max_ma\": %d, \"hal_wireless_max_ma\": %d,\n"
            "  \"policy_max_ma\": %d, \"policy_screen_ma\": %d,\n"
            "  \"thermal_ceiling_ma\": %d, \"thermal_limit_ma\": %d, \"thermal_step_ma\": %d,\n"
            "  \"pred_horizon_s\": %d, \"bypass_result\": \"%s\", \"limit_result\": \"%s\",\n",
            valid ? "true" : "false", plugged ? dec->game_grace_sec : 0, cfg->game_bypass_grace_sec,
            global->max_ma_wired, global->max_ma_wireless, global->max_ma_screen_on,
            hal->wired_hw_max_ma, hal->wireless_hw_max_ma,
            !plugged ? 0 : wired ? cfg->max_ma_wired : cfg->max_ma_wireless,
            plugged && wired && screen == SCREEN_INTERACTIVE ? cfg->max_ma_screen_on : 0,
            plugged ? dec->thermal_ceiling_ma : 0, plugged ? dec->thermal_limit_ma : 0,
            plugged ? dec->thermal_step_ma : 0, cfg->pred_horizon_s, bp, limit);
    const char *phase = tel->tide_phase;
    if (!running) phase = "stopped";
    else if (hal->limit_unconfirmed || hal->lease_blocked || hal->restore_pending || hal->switch_pending)
        phase = "locked";
    else if (hal->restore_yielded) phase = "yielded";
    else if (!global->thermal_shadow && !phase) phase = "off";
    else if (!valid && !phase) phase = "missing";
    else if (valid && !plugged) phase = "idle";
    else if (!phase) phase = "observe";
    bool confirmed = !strcmp(phase, "gap") || !strcmp(phase, "rebuild") || !strcmp(phase, "control");
#ifdef CP_WIRED_PILOT
    if (tel->pilot_device && running) {
        confirmed |= !strcmp(phase,"pilot");
        fprintf(fp, "  \"tide_pilot_authorized\": %s, \"tide_pilot_ready\": %s,\n",tel->pilot_authorized ? "true" : "false",
                valid && tel->pilot_ready ? "true" : "false");
    }
#endif
    fprintf(fp, "  \"tide_phase\": \"%s\", \"tide_cap_ma\": %d,\n",
            phase, confirmed ? tel->tide_cap_ma : 0);
    /* Count daemon samples, not WebUI refreshes. This is not a control input. */
    if (hal->op_scope == OP_NONE) {
        long rb = wired ? sens->wired_readback : sens->wireless_readback;
        long scale = (wired ? hal->wired_unit_ua : hal->wireless_unit_ua) ? 1000 : 1;
        int target = dec->target_ma;
        bool comparable = plugged && sens->current_valid && !strcmp(limit, "ok") && hal->limit_confirmed &&
                    !dec->want_charge_stop && !hal->applied_stop && !dec->want_bypass && !hal->applied_bypass &&
                    target > 0 && rb == target * scale;
        bool high = comparable && sens->charge_ma > target + 300 &&
                    (long long)sens->charge_ma * 4 > (long long)target * 5;
        if (!high || tel->mismatch_target != target || tel->mismatch_source != sens->src ||
            strcmp(tel->mismatch_protocol, sens->protocol)) tel->mismatch_samples = 0;
        if (high && tel->mismatch_samples < 3) ++tel->mismatch_samples;
        tel->mismatch_target = target;
        tel->mismatch_source = sens->src;
        snprintf(tel->mismatch_protocol, sizeof(tel->mismatch_protocol), "%s", sens->protocol);
        const char *command = plugged && !withheld && hal->limit_command ? hal->limit_command : "none";
        const char *readback = !plugged || withheld ? "none" : hal->limit_confirmed ? "match" :
            !strcmp(command, "sent") && hal->limit_unconfirmed ? "unconfirmed" : "none";
        const char *effect = !comparable ? "unknown" : tel->mismatch_samples >= 3 ? "divergent" :
            high ? "above" : "sample_only";
        fprintf(fp, "  \"limit_writable\": %s, \"limit_command\": \"%s\", \"limit_check\": \"%s\", \"limit_effect\": \"%s\",\n",
                plugged && hal_limit_writable(hal, sens->src) ? "true" : "false", command, readback, effect);
        fprintf(fp, "  \"stop_result\": \"%s\", \"stop_check\": \"%s\", \"bypass_check\": \"%s\",\n",
                hal->stop_result ? hal->stop_result : "none",
                switch_check(hal->stop_result, hal->switch_pending & 1u, hal->use_micharge_stop),
                switch_check(bp, hal->switch_pending & 2u, hal->use_micharge_bypass));
        fprintf(fp, "  \"boot_unavailable\": %s,\n", hal->boot_unavailable ? "true" : "false");
        fprintf(fp, "  \"stop_unconfirmed\": %s, \"bypass_unconfirmed\": %s,\n",
                hal->switch_pending & 1u ? "true" : "false", hal->switch_pending & 2u ? "true" : "false");
        fprintf(fp, "  \"limit_mismatch_samples\": %d,\n", tel->mismatch_samples);
    }
    if (hal->op_scope == OP_NONE)
        fprintf(fp, "  \"restore_pending\": %s, \"restore_yielded\": %s,\n",
                (hal->switch_pending || hal->lease_blocked || hal->restore_pending) ? "true" : "false", hal->restore_yielded ? "true" : "false");
    if (!valid && hal->op_scope == OP_PJX_15_6118 && (op->held || op->automatic)) {
        /* Revoke-only UI: never publish a stale measurement as a live sample. */
        fprintf(fp, "  \"oplus\": {\"native\":{\"held\":%u,\"automatic\":%s,\"ack\":%ld,\"result\":\"%s\"}},\n",
                op->held,op->automatic?"true":"false",op->ack,op->held?"restore_pending":"paused");
    }
    if (hal->op_scope != OP_NONE && valid) {
        const op_sample_t *o = &sens->op;
        const op_watch_t *w = &hal->op_watch;
        const op_control_t *c = &hal->op_control;
        fprintf(fp, "  \"oplus\": {\"poll_sec\": %d, \"matched\": %s, \"unit\": \"unknown\", \"raw_valid\": %s, "
                "\"fast\": %d, \"mmi\": %d, \"usb_status\": %d, \"usb_online\": %d, "
                "\"usb_uv\": %d, \"usb_ua\": %d, \"limit_ua\": %d, "
                "\"cool_down\": %d, \"fast_type\": %d, \"otg\": %d, \"rm\": %d, \"fcc\": %d, "
                "\"counter_uah\": %d, \"bypass_battery\": %d, \"bypass_vendor\": %d, \"bypass_common\": %d, "
                "\"plc_protocol\": \"%s\", \"plc_status\": %d, \"protocol_type\": %d, "
                "\"firmware\": \"%s\", \"vooc_charging\": %d, \"adapter_mw\": %d, \"chip_soc\": %d, "
                "\"native\":{\"ready\":%s,\"available\":%u,\"armed\":%u,\"held\":%u,\"blocked\":%u,"
                "\"automatic\":%s,\"policy_ma\":%d,\"vote_ma\":%d,"
                "\"checking\":%u,\"unreadable\":%u,\"readonly\":%u,\"incompatible\":%u,"
                "\"ack\":%ld,\"result\":\"%s\",\"pct\":%d,\"watt\":%d,\"plc_enum\":%s,\"slow_disabled_only\":%s}, "
                "\"watch\": {\"samples\": %u, \"changes\": %u, \"previous\": %d, \"soc\": %d, \"temp\": %d}, "
                "\"slow_pct\": %d, \"slow_watt\": %d, \"slow_enable\": %d, \"slow_limit\": %d, "
                "\"soc_enable\": %d, \"soc_limit\": %d, \"soc_recharge\": %d, "
                "\"estimate_ma\": %d, \"average_ma\": %d, \"window_sec\": %d, \"stable\": %d, \"check\": \"%s\"},\n",
                cfg->poll_sec, hal->op_scope == OP_PJX_15_6118 ? "true" : "false", o->raw_valid ? "true" : "false",
                o->fast, o->mmi, o->usb_status, o->usb_online, o->usb_uv, o->usb_ua, o->limit_ua,
                o->cool_down, o->fast_type, o->otg, o->rm, o->fcc, o->counter_uah,
                o->bypass_battery, o->bypass_vendor, o->bypass_common, o->plc_protocol, o->plc_status, o->protocol_type,
                hal->op_firmware, o->vooc_charging, o->adapter_mw, o->chip_soc,
                c->ready?"true":"false", c->available, c->armed, c->held, c->blocked,
                c->automatic?"true":"false", c->policy_ma, c->vote_ma,
                c->checking, c->unreadable, c->readonly, c->incompatible, c->ack,
                c->result?c->result:"locked", c->pct, c->watt, c->ready && c->plc_off>=0?"true":"false",
                c->slow_disabled_only?"true":"false", w->samples, w->changes, w->previous_code, w->change_soc, w->change_temp,
                o->slow_pct, o->slow_watt, o->slow_enable, o->slow_limit, o->soc_enable, o->soc_limit, o->soc_recharge,
                o->estimate_ma, o->average_ma, o->window_sec, o->stable, o->check);
    }
    if (valid && hal->op_scope == OP_PJX_15_6118 && hal->op_test.state) {
        const op_comparison_t *t = &hal->op_test;
        fprintf(fp, "  \"op_comparison\": {\"on\": %ld, \"state\": \"%s\", \"phases\": [", t->on, t->state);
        for (int i=0; i<3; i++) {
            const op_phase_t *p = &t->phase[i];
            fprintf(fp, "%s{\"n\":%d,\"sec\":%d,\"raw\":%d,\"soc\":%d,\"temp\":%d,\"states\":%u,"
                        "\"cool\":%d,\"type\":%d,\"plc_protocol\":\"%s\",\"plc_status\":%d,\"bypass_battery\":%d,"
                        "\"bypass_vendor\":%d,\"bypass_common\":%d,\"delta_uah\":", i ? "," : "", p->count, p->span, p->raw,
                        p->soc, p->temp, p->states, p->cool, p->fast_type, p->plc_protocol, p->plc_status,
                        p->bypass_battery, p->bypass_vendor, p->bypass_common);
            if (p->counter_valid) fprintf(fp, "%d", p->delta_uah); else fputs("null", fp);
            fputc('}', fp);
        }
        fputs("]},\n", fp);
    }
    if (plugged && global->night_enable) {
        fprintf(fp, "  \"night_local_min\": %d, \"night_start\": %d, \"night_end\": %d, "
                "\"night_max_ma\": %d, \"night_exception\": %s, \"night_in_window\": %s,\n",
                dec->night_local_min, global->night_start_min, global->night_end_min,
                global->night_max_ma, cfg->night_enable ? "false" : "true",
                engine_is_night_time(dec->night_local_min, global->night_start_min, global->night_end_min) ? "true" : "false");
    }
    fprintf(fp, "  \"archive_error\": %s,\n", tel->archive_error ? "true" : "false");
    if (valid && tel->cpu.valid_count)
        fprintf(fp, "  \"cpu_temp_c\": %.1f, \"cpu_zone\": %d, \"cpu_zones_valid\": %d,\n",
                tel->cpu.milli_c / 1000.0, tel->cpu.hottest_zone, tel->cpu.valid_count);
    else fputs("  \"cpu_temp_c\": null, \"cpu_zone\": null, \"cpu_zones_valid\": 0,\n", fp);
    if (plugged) fprintf(fp, "  \"control_temp_c\": %.2f,\n", dec->pred.control_temp_c);
    else fputs("  \"control_temp_c\": null,\n", fp);
    fprintf(fp,
            "  \"version\": \"%s\",\n"
            "  \"ts\": %ld,\n"
            "  \"pid\": %d,\n"
            "  \"running\": %s,\n"
            "  \"dry_run_config\": %s,\n"
            "  \"auto_dry_run\": %s,\n"
            "  \"unverified_device\": %s,\n"
            "  \"effective_dry_run\": %s,\n"
            "  \"mode\": \"%s\",\n"
            "  \"state\": \"%s\",\n"
            "  \"reason\": \"%s\",\n"
            "  \"source\": \"%s\",\n"
            "  \"protocol\": \"%s\",\n"
            "  \"battery_status\": \"%s\",\n"
            "  \"screen\": \"%s\",\n"
            "  \"fg_pkg\": \"%s\",\n"
            "  \"profile_pkg\": \"%s\",\n"
            "  \"profile_category\": \"%s\",\n"
            "  \"profile_retained\": %s,\n"
            "  \"session_active\": %s,\n"
            "  \"session_amp_ma\": %d,\n"
            "  \"session_wall_deci\": %d,\n"
            "  \"session_mode\": %d,\n"
            "  \"session_bypass\": %d,\n"
            "  \"temp_c\": %.1f,\n"
            "  \"pred_temp_c\": %.2f,\n"
            "  \"slope_c_min\": %.3f,\n"
            "  \"pred_signal\": \"%s\",\n"
            "  \"active_wall_c\": %.1f,\n"
            "  \"hard_cutoff_c\": %.1f,\n"
            "  \"soc\": %d,\n"
            "  \"voltage_mv\": %d,\n"
            "  \"current_ma\": %d,\n"
            "  \"current_valid\": %s,\n"
            "  \"raw_current\": %ld,\n"
            "  \"power_mw\": %d,\n"
            "  \"target_ma\": %d,\n"
            "  \"want_bypass\": %s,\n"
            "  \"want_charge_stop\": %s,\n"
            "  \"manual_charge_action\": \"%s\",\n"
            "  \"applied_bypass\": %s,\n"
            "  \"applied_stop\": %s,\n"
            "  \"wired_readback\": %ld,\n"
            "  \"wireless_readback\": %ld,\n"
            "  \"device\": \"%s\",\n"
            "  \"model\": \"%s\",\n"
            "  \"hal\": {\n"
            "    \"backend\": \"%s\",\n"
            "    \"mca_check\": \"%s\",\n"
            "    \"profile\": \"%s\",\n"
            "    \"caps_mask\": %u,\n"
            "    \"wired_curr\": %s,\n"
            "    \"wireless_curr\": %s,\n"
            "    \"true_bypass\": %s,\n"
            "    \"pseudo_bypass\": %s,\n"
            "    \"charge_disable\": %s,\n"
            "    \"input_suspend\": %s,\n"
            "    \"wired_node\": \"%s\",\n"
            "    \"wired_unit\": \"%s\",\n"
            "    \"wireless_node\": \"%s\",\n"
            "    \"wireless_unit\": \"%s\",\n"
            "    \"bypass_node\": \"%s\",\n"
            "    \"stop_node\": \"%s\",\n"
            "    \"micharge_bypass\": %s,\n"
            "    \"micharge_stop\": %s\n"
            "  }\n"
            "}\n",
            CP_VERSION,
            ts,
            (int)getpid(),
            running ? "true" : "false",
            cfg->dry_run ? "true" : "false",
            auto_dry_run ? "true" : "false",
            (hal->op_scope != OP_NONE || (!hal->control_configured && hal->caps != HAL_CAP_NONE)) ? "true" : "false",
            effective_dry_run ? "true" : "false",
            mode,
            state,
            e_reason,
            charge_src_name(sens->src),
            e_proto,
            e_status,
            screen_state_name(screen),
            e_fg, e_app, e_cat, dec->profile_retained ? "true" : "false",
            dec->session_active ? "true" : "false", dec->session_amp_ma, dec->session_wall_deci,
            dec->session_mode, dec->session_bypass,
            sens->temp_deci_c / 10.0,
            dec->pred.pred_temp_c,
            dec->pred.slope_c_per_min,
            pred_signal_name(dec->pred.signal),
            dec->active_wall_deci_c / 10.0,
            cfg->hard_cutoff_deci / 10.0,
            sens->soc,
            sens->voltage_mv,
            sens->charge_ma,
            valid && sens->current_valid ? "true" : "false",
            sens->raw_current,
            sens->power_mw,
            dec->target_ma,
            dec->want_bypass ? "true" : "false",
            dec->want_charge_stop ? "true" : "false",
            !running || effective_dry_run || dec->want_charge_stop != hal->applied_stop ? "unavailable" :
                dec->next_charge_action == CHARGE_START ? "start" :
                dec->next_charge_action == CHARGE_STOP ? "stop" : "unavailable",
            hal->applied_bypass ? "true" : "false",
            hal->applied_stop ? "true" : "false",
            sens->wired_readback,
            sens->wireless_readback,
            e_dev,
            e_model,
            e_be,
            sens->mca_check ? sens->mca_check : "none",
            e_prof,
            hal->caps,
            (hal->caps & HAL_CAP_WIRED_CURR) ? "true" : "false",
            (hal->caps & HAL_CAP_WIRELESS_CURR) ? "true" : "false",
            (hal->caps & HAL_CAP_TRUE_BYPASS) ? "true" : "false",
            (hal->caps & HAL_CAP_PSEUDO_BYPASS) ? "true" : "false",
            (hal->caps & HAL_CAP_CHARGE_DISABLE) ? "true" : "false",
            (hal->caps & HAL_CAP_INPUT_SUSPEND) ? "true" : "false",
            e_wn,
            hal->wired_unit_ua ? "uA" : "mA",
            e_wln,
            hal->wireless_unit_ua ? "uA" : "mA",
            e_bpn,
            e_spn,
            hal->use_micharge_bypass ? "true" : "false",
            hal->use_micharge_stop ? "true" : "false");

    fflush(fp);
    fclose(fp);
    chmod(tmp_path, 0644);
    if (rename(tmp_path, tel->status_path) != 0) {
        unlink(tmp_path);
        return -1;
    }
    return 0;
}

static void trim_history_file(cp_telemetry_t *tel) {
    FILE *in = fopen(tel->history_path, "r");
    if (!in) return;
    char io_buf[HISTORY_BUFFER_SIZE];
    setvbuf(in, io_buf, _IOFBF, sizeof(io_buf));

    char **lines = calloc((size_t)(CP_HISTORY_MAX + 64), sizeof(char *));
    if (!lines) {
        fclose(in);
        return;
    }

    char header[256] = CP_HISTORY_HEADER;
    char buf[256];
    int total = 0;

    if (fgets(buf, sizeof(buf), in)) {
        snprintf(header, sizeof(header), "%s", buf);
    }

    int ring_cap = CP_HISTORY_MAX;
    while (fgets(buf, sizeof(buf), in)) {
        int slot = total % ring_cap;
        free(lines[slot]);
        lines[slot] = strdup(buf);
        total++;
    }
    fclose(in);

    char tmp_path[CP_MAX_PATH];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", tel->history_path);
    FILE *out = fopen(tmp_path, "w");
    if (out) {
        setvbuf(out, io_buf, _IOFBF, sizeof(io_buf));
        fputs(header, out);
        int keep = (total < ring_cap) ? total : ring_cap;
        int start = (total < ring_cap) ? 0 : (total % ring_cap);
        for (int i = 0; i < keep; i++) {
            int idx = (start + i) % ring_cap;
            if (lines[idx]) fputs(lines[idx], out);
        }
        fclose(out);
        chmod(tmp_path, 0644);
        rename(tmp_path, tel->history_path);
        tel->history_rows = keep;
    }

    for (int i = 0; i < ring_cap; i++) free(lines[i]);
    free(lines);
}

static int append_locked(cp_telemetry_t *tel,
                             const sensor_snapshot_t *sens,
                             const engine_decision_t *dec, const char *control, const char *extra) {
    if (!tel || !sens || !dec) return -1;

    char row[256];
    char current[16] = "", power[16] = "", voltage[16] = "", cpu[16] = "";
    if (tel->cpu.valid_count) snprintf(cpu, sizeof(cpu), "%.1f", tel->cpu.milli_c / 1000.0);
    if (sens->voltage_mv > 0) snprintf(voltage, sizeof(voltage), "%d", sens->voltage_mv);
    if (sens->current_valid) snprintf(current, sizeof(current), "%d", sens->charge_ma);
    if (sens->current_valid && sens->voltage_mv > 0) snprintf(power, sizeof(power), "%d", sens->power_mw);
    int len = snprintf(row, sizeof(row), "%ld,%.1f,%.2f,%.1f,%s,%d,%d,%s,%s,%s,%s,%s,%d,%s,%s,%s\n",
            (long)time(NULL),
            sens->temp_deci_c / 10.0,
            dec->pred.pred_temp_c,
            dec->active_wall_deci_c / 10.0,
            current,
            dec->target_ma,
            sens->soc,
            arb_state_name(dec->state),
            charge_src_name(sens->src), power, voltage, pred_signal_name(dec->pred.signal), dec->thermal_step_ma, control, extra, cpu);
    if (len <= 0 || len >= (int)sizeof(row)) return -1;
    bool failed = history_append(tel->runtime_dir, row, (size_t)len) != 0;
    if (failed != tel->archive_error)
        telemetry_log(tel, failed ? "WARN" : "INFO", failed ? "sample archive incomplete; check storage" : "sample archive resumed");
    tel->archive_error = failed;

    /* The rolling CSV is only a small WebUI cache, not the archive. */
    struct stat st;
    bool need_header = stat(tel->history_path, &st) != 0 || !st.st_size;
    int fd = open(tel->history_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    if (need_header) tel->history_rows = 0;
    int n = dprintf(fd, "%s%s", need_header ? CP_HISTORY_HEADER : "", row);
    if (close(fd) || n < 0) return -1;
    if (need_header) chmod(tel->history_path, 0644);

    tel->history_rows++;
    if (tel->history_rows > CP_HISTORY_MAX + 60) {
        trim_history_file(tel);
    }
    return 0;
}

int telemetry_append_history(cp_telemetry_t *tel, const sensor_snapshot_t *sens,
                             const engine_decision_t *dec, const char *control, const char *extra) {
    int root = open(tel->runtime_dir, O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (root < 0) return -1;
    /* A manual purge must not stall charge control. */
    int rc = flock(root, LOCK_SH|LOCK_NB) ? -1 : append_locked(tel, sens, dec, control, extra);
    close(root);
    return rc;
}

void telemetry_print_probe_json(const cp_hal_t *hal, const sensor_snapshot_t *sens) {
    if (!hal) return;
    char e_dev[128], e_be[128], e_wn[CP_MAX_PATH * 2], e_wln[CP_MAX_PATH * 2];
    json_escape(hal->device, e_dev, sizeof(e_dev));
    json_escape(hal->backend_name, e_be, sizeof(e_be));
    json_escape(hal->wired_node, e_wn, sizeof(e_wn));
    json_escape(hal->wireless_node, e_wln, sizeof(e_wln));

    printf("{\n"
           "  \"version\": \"%s\",\n"
           "  \"device\": \"%s\",\n"
           "  \"backend\": \"%s\",\n"
           "  \"control_configured\": %s,\n"
           "  \"caps_mask\": %u,\n"
           "  \"wired_curr\": %s,\n"
           "  \"wireless_curr\": %s,\n"
           "  \"true_bypass\": %s,\n"
           "  \"pseudo_bypass\": %s,\n"
           "  \"charge_disable\": %s,\n"
           "  \"input_suspend\": %s,\n"
           "  \"wired_node\": \"%s\",\n"
           "  \"wireless_node\": \"%s\",\n"
           "  \"temp_c\": %.1f,\n"
           "  \"soc\": %d,\n"
           "  \"source\": \"%s\"\n"
           "}\n",
           CP_VERSION, e_dev, e_be, hal->control_configured ? "true" : "false", hal->caps,
           (hal->caps & HAL_CAP_WIRED_CURR) ? "true" : "false",
           (hal->caps & HAL_CAP_WIRELESS_CURR) ? "true" : "false",
           (hal->caps & HAL_CAP_TRUE_BYPASS) ? "true" : "false",
           (hal->caps & HAL_CAP_PSEUDO_BYPASS) ? "true" : "false",
           (hal->caps & HAL_CAP_CHARGE_DISABLE) ? "true" : "false",
           (hal->caps & HAL_CAP_INPUT_SUSPEND) ? "true" : "false",
           e_wn, e_wln,
           sens ? sens->temp_deci_c / 10.0 : 0.0,
           sens ? sens->soc : 0,
           sens ? charge_src_name(sens->src) : "none");
}
