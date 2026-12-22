#include "cpu_temp.h"
#include "common.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool read_value(int dir, const char *name, char value[64]) {
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    ssize_t n = read(fd, value, 64);
    close(fd);
    if (n <= 0 || n == 64 || memchr(value, 0, n)) return false;
    if (value[n-1] == '\n') --n;
    value[n] = 0;
    return n != 0;
}

/* Match whole labels, not substrings such as gpu-cpu, cpu-skin or cpu-limit.
 * Android vendors expose both cluster names and per-core CPU-0-1-usr names. */
static bool cpu_type(char *type) {
    for (char *p=type; *p; ++p) {
        if (*p >= 'A' && *p <= 'Z') *p += 'a'-'A';
        if (*p == '_') *p = '-';
    }
    if (!strcmp(type, "mtktscpu")) return true;
    if (strncmp(type, "cpu", 3)) return false;
    const char *p = type + 3;
    if (!strncmp(p, "ss", 2)) p += 2;
    if (!strncmp(p, "-cluster", 8)) p += 8;
    else if (!strncmp(p, "-little", 7)) p += 7;
    else if (!strncmp(p, "-big", 4)) p += 4;
    else if (!strncmp(p, "-mid", 4)) p += 4;
    for (int part=0; part<2; ++part) {
        if (*p == '-' && p[1] >= '0' && p[1] <= '9') ++p;
        size_t n = strspn(p, "0123456789");
        if (!n) break;
        if (n > 2) return false;
        p += n;
    }
    return !*p || !strcmp(p, "-usr") || !strcmp(p, "-temp") ||
           !strcmp(p, "-therm") || !strcmp(p, "-thermal");
}

static bool sample_zone(cp_cpu_temp_t *cpu, int thermal, int id) {
    char name[32], value[64];
    snprintf(name, sizeof(name), "thermal_zone%d", id);
    /* The class entry itself is normally a symlink in sysfs. Recheck type
     * via the same directory descriptor in case the index was reused. */
    int zone = openat(thermal, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (zone < 0) return false;
    bool match = read_value(zone, "type", value) && cpu_type(value);
    bool ok = match && read_value(zone, "temp", value);
    close(zone);
    if (ok && strlen(value) <= 6 && !value[strspn(value, "0123456789")]) {
        /* Linux thermal ABI: millidegrees only. Do not guess other scales. */
        int raw = atoi(value);
        if (raw >= 5000 && raw <= 130000) {
            if (!cpu->valid_count || raw > cpu->milli_c) {
                cpu->milli_c = raw;
                cpu->hottest_zone = id;
            }
            ++cpu->valid_count;
        }
    }
    return match;
}

void cpu_temp_sample(cp_cpu_temp_t *cpu, const char *root, double now_s, bool reprobe) {
    cpu->valid_count = cpu->milli_c = 0;
    cpu->hottest_zone = -1;
    bool scan = reprobe || now_s >= cpu->next_scan_s;
    if (scan) {
        cpu->count = 0;
        cpu->next_scan_s = now_s + 60;
    } else if (!cpu->count) return;
    char path[CP_MAX_PATH];
    if (snprintf(path, sizeof(path), "%s/sys/class/thermal", root) >= (int)sizeof(path)) return;
    int dir = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return;
    if (!scan) {
        for (int i=0; i<cpu->count; ++i) sample_zone(cpu, dir, cpu->zones[i]);
        close(dir);
        return;
    }
    DIR *entries = fdopendir(dir);
    if (!entries) { close(dir); return; }
    struct dirent *entry;
    while ((entry = readdir(entries))) {
        if (strncmp(entry->d_name, "thermal_zone", 12)) continue;
        const char *s = entry->d_name + 12;
        if (!*s || (*s == '0' && s[1]) || strlen(s) > 5 || s[strspn(s, "0123456789")]) continue;
        int id = atoi(s);
        if (sample_zone(cpu, dir, id)) {
            cpu->zones[cpu->count++] = id;
            if (cpu->count == (int)(sizeof(cpu->zones)/sizeof(*cpu->zones))) break;
        }
    }
    closedir(entries);
}
