#include "oplus.h"
#include "common.h"
#include "exec_util.h"
#include "node_io.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/utsname.h>

static bool line(const char *root, const char *suffix, char *buf, size_t size) {
    char path[CP_MAX_PATH];
    int n = snprintf(path, sizeof(path), "%s%s", root, suffix);
    if (n < 0 || (size_t)n >= sizeof(path) || cp_read_node_line(path, buf, size)) return false;
    buf[strcspn(buf, "\r\n")] = 0;
    return *buf && strlen(buf) < size - 1;
}

static bool property(const char *root, const char *mock, const char *name, char *buf, size_t size) {
    if (*root) return line(root, mock, buf, size);
    const char *args[] = {"getprop", name, NULL};
    if (cp_exec_capture(args, buf, size)) return false;
    buf[strcspn(buf, "\r\n")] = 0;
    return *buf && strlen(buf) < size - 1;
}

static bool prop(const char *root, const char *mock, const char *name, const char *wanted) {
    char buf[64];
    return property(root, mock, name, buf, sizeof(buf)) && !strcasecmp(buf, wanted);
}

/* Read once at probe. Do not expose arbitrary build IDs or fingerprints. */
void oplus_firmware(const char *root, char out[OP_FIRMWARE_SIZE]) {
    static const char prefix[] = "PJX110_15.0.0.";
    char buf[64];
    out[0] = 0;
    for (int i = 0; i < 2; i++) {
        if (!property(root, i ? "/mock_ota" : "/mock_display",
                      i ? "ro.build.version.ota" : "ro.build.display.id", buf, sizeof(buf)) ||
            strncmp(buf, prefix, sizeof(prefix)-1)) continue;
        const char *patch = buf + sizeof(prefix)-1;
        size_t n = strspn(patch, "0123456789");
        if (n && n <= 4 && (!patch[n] || !strcmp(patch+n, "(CN01)")) && strlen(buf) < OP_FIRMWARE_SIZE) {
            /* Do not authorize a reference display ID paired with a different OTA. */
            if (*out && strcmp(out,buf)) { out[0]=0; return; }
            strcpy(out, buf);
        }
    }
}

void oplus_watch(op_watch_t *w, const op_sample_t *s, double now, int soc, int temp) {
    if (!s || s->usb_online != 1 || s->plc_status < 0 || s->plc_status > 999) {
        *w = (op_watch_t){0};
        return;
    }
    if (!w->samples || now <= w->last || now - w->last > 8)
        *w = (op_watch_t){.last_code=s->plc_status};
    if (s->plc_status != w->last_code) {
        w->previous_code = w->last_code;
        w->last_code = s->plc_status;
        w->change_soc = soc;
        w->change_temp = temp;
        w->changes++;
    }
    w->samples++;
    w->last = now;
}

op_scope_t oplus_scope(const char *model, const char *device, const char *root) {
    /* A partial match must not drop into a stale writable override. */
    bool same_model = !strcmp(model, "PJX110"), same_device = !strcmp(device, "OP5D06L1");
    if (!same_model && !same_device) return OP_NONE;
    if (!same_model || !same_device) return OP_PJX_UNKNOWN;
    if (!prop(root, "/mock_brand", "ro.product.brand", "OnePlus") ||
        !prop(root, "/mock_platform", "ro.board.platform", "pineapple") ||
        !prop(root, "/mock_android", "ro.build.version.release", "15")) return OP_PJX_UNKNOWN;
    char release[128];
    if (*root) {
        if (!line(root, "/mock_kernel", release, sizeof(release))) return OP_PJX_UNKNOWN;
    } else {
        struct utsname info;
        if (uname(&info)) return OP_PJX_UNKNOWN;
        snprintf(release, sizeof(release), "%s", info.release);
    }
    release[strcspn(release, "-")] = 0;
    return !strcmp(release, "6.1.118") ? OP_PJX_15_6118 : OP_PJX_UNKNOWN;
}

static bool number(const char *root, const char *path, long low, long high, long *out) {
    char buf[32];
    if (!line(root, path, buf, sizeof(buf))) return false;
    const char *digits = buf + (*buf == '-');
    if (!*digits || strlen(digits) > 9 || digits[strspn(digits, "0123456789")]) return false;
    long n = strtol(buf, NULL, 10);
    if (n < low || n > high) return false;
    *out = n;
    return true;
}

static int metric(const char *root, const char *path, long max) {
    long n;
    return number(root, path, 0, max, &n) ? (int)n : -1;
}

#define OP "/sys/class/oplus_chg/"
#define PS "/sys/class/power_supply/"

/* The native slow-charge and SOC controls are tuples, not scalar mA nodes.
 * Reject the entire value on a format change. Never publish free-form text. */
static bool tuple(const char *root, const char *path, int *out, size_t count) {
    char buf[64];
    if (!line(root, path, buf, sizeof(buf))) return false;
    char *p = buf;
    for (size_t i=0; i<count; ++i) {
        size_t n = strspn(p, "0123456789");
        if (!n || n > 8 || p[n] != (i+1 == count ? '\0' : ',')) return false;
        out[i] = (int)strtol(p, NULL, 10);
        p += n + 1;
    }
    return true;
}

static void native_controls(const char *root, op_sample_t *s) {
    char buf[24];
    if (line(root, OP "common/plc", buf, sizeof(buf)) && !strncmp(buf, "status=", 7) &&
        buf[7] && strlen(buf+7) <= 3 && strspn(buf+7, "0123456789") == strlen(buf+7))
        s->plc_status = (int)strtol(buf+7, NULL, 10);
    int v[5];
    if (tuple(root, OP "battery/slow_chg_en", v, 4) && v[0] <= 100 && v[1] < 65535 && v[2] <= 1) {
        s->slow_pct = v[0]; s->slow_watt = v[1]; s->slow_enable = v[2]; s->slow_limit = v[3];
    }
    if (tuple(root, OP "common/chg_up_limit", v, 5) && v[0] <= 1 && v[1] <= 100 && v[2] <= 1 && v[3] <= 100) {
        s->soc_enable = v[0]; s->soc_limit = v[1]; s->soc_recharge = v[3];
    }
}

void oplus_sample(const char *root, bool matched, bool wired, op_sample_t *s, long *current) {
    *s = (op_sample_t){
        .fast=-1, .mmi=-1, .usb_status=-1, .cool_down=-1, .fast_type=-1, .otg=-1,
        .usb_online=-1, .usb_uv=-1, .usb_ua=-1, .limit_ua=-1,
        .vooc_charging=-1, .adapter_mw=-1, .chip_soc=-1,
        .rm=-1, .fcc=-1, .counter_uah=-1, .plc_status=-1, .protocol_type=-1,
        .slow_pct=-1, .slow_watt=-1, .slow_enable=-1, .slow_limit=-1,
        .soc_enable=-1, .soc_limit=-1, .soc_recharge=-1,
        .bypass_battery=-1, .bypass_vendor=-1, .bypass_common=-1,
        .estimate_ma=-1, .average_ma=-1, .check="idle"
    };
    s->raw_valid = number(root, PS "battery/current_now", -50000000, 50000000, current);
    if (!matched) return;
    native_controls(root, s);
    s->fast = metric(root, OP "battery/fast_charge", 1);
    s->protocol_type = metric(root, OP "common/protocol_type", 65535);
    s->mmi = metric(root, OP "battery/mmi_charging_enable", 1);
    s->usb_status = metric(root, OP "usb/usb_status", 65535);
    s->cool_down = metric(root, OP "battery/cool_down", 65535);
    s->fast_type = metric(root, OP "usb/fast_chg_type", 65535);
    s->otg = metric(root, OP "usb/otg_online", 65535);
    s->rm = metric(root, OP "battery/battery_rm", 30000);
    s->fcc = metric(root, OP "battery/battery_fcc", 30000);
    s->counter_uah = metric(root, PS "battery/charge_counter", 11000000);
    s->usb_online = metric(root, PS "usb/online", 1);
    if (!wired || s->usb_online != 1) return;
    s->vooc_charging = metric(root, OP "battery/voocchg_ing", 1);
    s->adapter_mw = metric(root, OP "common/adapter_power", 500000);
    s->chip_soc = metric(root, OP "battery/chip_soc", 100);
    s->usb_uv = metric(root, PS "usb/voltage_now", 60000000);
    s->usb_ua = metric(root, PS "usb/current_now", 50000000);
    s->limit_ua = metric(root, PS "usb/input_current_limit", 50000000);
    /* Independent raw observations. No inference from a level or a low current. */
    s->bypass_battery = metric(root, PS "battery/bypass_charging", 1);
    s->bypass_vendor = metric(root, OP "battery/bypass_charging", 1);
    s->bypass_common = metric(root, OP "common/bypass_charging", 1);
    /* Only accept the bounded pair format emitted by current_protocol_proc_read.
     * A default protocol may be returned even when PLC is not enabled. */
    char name[sizeof(s->plc_protocol)];
    const char *token = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    if (line(root, "/proc/charger/plc/current_protocol", name, sizeof(name))) {
        /* The reference CPA name table uses a dot only in BC1.2. */
        size_t left = !strncmp(name, "BC1.2[", 6) ? 5 : strspn(name, token);
        if (left && left <= 16 && name[left] == '[') {
            size_t right = strspn(name + left + 1, token);
            if (right && right <= 16 && !strcmp(name + left + 1 + right, "]"))
                strcpy(s->plc_protocol, name);
        }
    }
}

/* Use the existing daemon cadence and boot clock. Two consecutive ~44 s
 * segments compare charge gain (uAh) with the time integral of the raw node.
 * Only the observed wired 2x relationship may be reported, never persisted. */
void oplus_update_meter(op_meter_t *m, op_sample_t *s, double now, bool charging,
                        int soc, long raw) {
    s->estimate_ma = s->average_ma = -1;
    s->stable = s->window_sec = 0;
    s->check = "idle";
    if (!charging || s->usb_online != 1 || !s->raw_valid || raw > -100 || raw < -15000) {
        *m = (op_meter_t){0};
        return;
    }
    int q = s->counter_uah;
    if (soc < 3 || soc > 100 || q < 100000 || q > 11000000 ||
        q < soc * 15000 || q > soc * 110000) {
        *m = (op_meter_t){0};
        s->check = "no_counter";
        return;
    }
    double dt = now - m->last;
    if (m->stable && (dt < 0.5 || dt > 8.0 || q < m->last_uah)) {
        *m = (op_meter_t){0};
        s->check = "interrupted";
        return;
    }
    op_segment_t *seg = &m->segment;
    if (m->stable < 4) {
        if (++m->stable == 4) *seg = (op_segment_t){.start=now, .initial_uah=q};
    } else {
        int step = q - m->last_uah;
        if (step > 0) ++seg->steps;
        if (step > seg->largest_step) seg->largest_step = step;
        seg->area += (-raw - m->last_raw) * 0.5 * dt;
        double duration = now - seg->start;
        if (duration >= 44.0) {
            int gain = q - seg->initial_uah;
            double ratio = gain * 3.6 / seg->area;
            bool reliable = seg->steps >= 2 && gain >= 1000 && seg->largest_step <= gain * 0.7 &&
                            gain * 3.6 / duration <= 30000 && ratio >= 1.6 && ratio <= 2.4;
            if (!reliable || (m->first_ratio && (ratio < 0.82 * m->first_ratio || m->first_ratio < 0.82 * ratio))) {
                m->conflict = true;
                m->first_ratio = 0;
                m->average_ma = m->window_sec = 0;
            } else {
                if (m->first_ratio) {
                    double window = duration + m->first_duration;
                    m->average_ma = (int)((gain + m->first_gain) * 3.6 / window + 0.5);
                    m->window_sec = (int)(window + 0.5);
                    m->conflict = false;
                }
                m->first_ratio = ratio;
                m->first_duration = duration;
                m->first_gain = gain;
            }
            *seg = (op_segment_t){.start=now, .initial_uah=q};
        }
    }
    m->last_raw = (int)raw;
    m->last = now;
    m->last_uah = q;
    s->stable = m->stable;
    s->check = m->stable < 4 ? "settling" : m->conflict ? "inconclusive" :
               m->average_ma > 0 ? "consistent" : "sampling";
    if (m->stable == 4 && !m->conflict) s->estimate_ma = (int)(-raw * 2);
    if (m->average_ma > 0) {
        s->average_ma = m->average_ma;
        s->window_sec = m->window_sec;
    } else if (m->stable == 4) {
        s->window_sec = (int)(now - seg->start + (m->first_ratio ? m->first_duration : 0));
    }
}

/* Plan only. Device time defines the labels; BOOTTIME guards clock changes.
 * Windows are [-36,-6], [+9,+39], [+54,+84] relative to the first switch.
 * No shell, timers, wake locks, background jobs or hardware writes. */
bool oplus_schedule(op_comparison_t *test, long on, long now, double boot) {
    if (on == 0) {
        *test = (op_comparison_t){0};
        return true;
    }
    if (on < now + 40 || on > now + 90 || (test->state && !strcmp(test->state, "running")))
        return false;
    *test = (op_comparison_t){.on=on, .last_wall=now, .last_boot=boot, .state="running"};
    return true;
}

void oplus_observe(op_comparison_t *test, long now, double boot, const op_sample_t *s,
                   const char *status, int raw, int temp, int soc) {
    if (!test->state) return;
    if (boot - test->last_boot > 600 || boot < test->last_boot) {
        *test = (op_comparison_t){0};
        return;
    }
    if (strcmp(test->state, "running")) return;
    double gap = boot - test->last_boot;
    long elapsed = now - test->last_wall;
    if (elapsed < 0 || gap > 7 || elapsed - gap > 1.2 || gap - elapsed > 1.2) {
        test->state = "timing";
        return;
    }
    test->last_boot = boot;
    test->last_wall = now;
    if (!s || s->usb_online != 1 || !s->raw_valid) {
        test->state = "disconnected";
        return;
    }
    long offset = now - test->on;
    if (offset > 84) {
        test->state = "complete";
        for (int i=0; i<3; i++) {
            const op_phase_t *p = &test->phase[i];
            if (p->count < 5 || p->span < 20) test->state = "incomplete";
        }
        return;
    }
    if (offset < -36) return;
    int index = (int)(offset + 36) / 45;
    if ((offset + 36) % 45 > 30) return;
    op_phase_t *p = &test->phase[index];
    if (p->count == OP_ABA_SAMPLES) { test->state = "timing"; return; }
    if (!p->count) {
        p->first = (int)offset;
        p->initial_uah = s->counter_uah;
        p->counter_valid = true;
        p->cool = s->cool_down;
        p->fast_type = s->fast_type;
        p->bypass_battery = s->bypass_battery;
        p->bypass_vendor = s->bypass_vendor;
        p->bypass_common = s->bypass_common;
        strcpy(p->plc_protocol, s->plc_protocol);
        p->plc_status = s->plc_status;
    }
    if (p->plc_status != s->plc_status) p->plc_status = -2;
    if (strcmp(p->plc_protocol, s->plc_protocol)) strcpy(p->plc_protocol, "mixed");
    if (p->bypass_battery != s->bypass_battery) p->bypass_battery = -2;
    if (p->bypass_vendor != s->bypass_vendor) p->bypass_vendor = -2;
    if (p->bypass_common != s->bypass_common) p->bypass_common = -2;
    p->span = (int)offset - p->first;
    if (s->counter_uah < 0) p->counter_valid = false;
    p->delta_uah = s->counter_uah - p->initial_uah;
    if (s->cool_down != p->cool) p->cool = -2;
    if (s->fast_type != p->fast_type) p->fast_type = -2;
    p->states |= !strcmp(status,"Charging") ? 1u : !strcmp(status,"Full") ? 2u :
                 !strcmp(status,"Not charging") ? 4u : !strcmp(status,"Discharging") ? 8u : 16u;
    p->temp = temp;
    p->soc = soc;
    int i = p->count++;
    while (i && p->currents[i-1] > raw) {
        p->currents[i] = p->currents[i-1];
        --i;
    }
    p->currents[i] = raw;
    p->raw = (p->currents[(p->count-1)/2] + p->currents[p->count/2]) / 2;
}
