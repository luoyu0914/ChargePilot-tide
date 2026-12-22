#ifndef TIDE_THERMAL_BUDGET_H
#define TIDE_THERMAL_BUDGET_H

/* Host simulators only. Nothing here belongs in the daemon. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#ifdef __ANDROID__
#include <fcntl.h>
#include <limits.h>
#include <sched.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <unistd.h>

/* Keep the descriptor open until process exit. Separate builds, test runners
 * and manual jobs in the same private TMPDIR all use the same kernel lock. */
static void sim_lock(void) {
    const char *dir = getenv("TMPDIR");
    char path[PATH_MAX];
    if (!dir || dir[0] != '/' ||
        snprintf(path, sizeof(path), "%s/tide-thermal.lock", dir) >= (int)sizeof(path)) {
        fputs("thermal: set TMPDIR to a private absolute directory\n", stderr);
        exit(2);
    }
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        perror("thermal: open lock");
        exit(1);
    }
    if (!flock(fd, LOCK_EX | LOCK_NB)) return;
    if (errno == EWOULDBLOCK) {
        fputs("thermal: waiting for the other simulation\n", stderr);
        int result;
        do result = flock(fd, LOCK_EX); while (result && errno == EINTR);
        if (!result) return;
    }
    perror("thermal: lock");
    exit(1);
}

static int sim_prefer_small_cores(void) {
    cpu_set_t allowed, small;
    if (sched_getaffinity(0, sizeof(allowed), &allowed)) return -1;
    CPU_ZERO(&small);
    int least = INT_MAX;
    for (int i=0; i<CPU_SETSIZE; ++i) {
        if (!CPU_ISSET(i, &allowed)) continue;
        char path[96];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", i);
        FILE *f = fopen(path, "r");
        if (!f) return -1;
        int capacity = 0;
        int read = fscanf(f, "%d", &capacity);
        fclose(f);
        if (read != 1 || capacity <= 0) return -1;
        if (capacity < least) {
            least = capacity;
            CPU_ZERO(&small);
        }
        if (capacity == least) CPU_SET(i, &small);
    }
    return sched_setaffinity(0, sizeof(small), &small);
}
#endif

static int sim_percent = 100;
static int64_t sim_cpu_start, sim_wall_start;

static int64_t sim_ns(clockid_t clock) {
    struct timespec ts;
    if (clock_gettime(clock, &ts)) {
        perror("thermal: clock_gettime");
        exit(1);
    }
    return ts.tv_sec * INT64_C(1000000000) + ts.tv_nsec;
}

static void sim_budget_init(void) {
    const char *value = getenv("TIDE_SIM_CPU");
#ifdef __ANDROID__
    sim_percent = 50;
#endif
    if (value) {
        char *end;
        long percent = strtol(value, &end, 10);
        if (*end || percent < 1 || percent > 100) {
            fputs("thermal: TIDE_SIM_CPU must be an integer from 1 to 100\n", stderr);
            exit(2);
        }
        sim_percent = (int)percent;
    }
#ifdef __ANDROID__
    sim_lock();
    if (getpriority(PRIO_PROCESS, 0) < 12 && setpriority(PRIO_PROCESS, 0, 12))
        perror("thermal: nice");
    if (sim_prefer_small_cores())
        fputs("thermal: could not select the lowest-capacity CPUs; keeping current affinity\n", stderr);
#endif
    if (sim_percent < 100) {
        sim_wall_start = sim_ns(CLOCK_MONOTONIC);
        sim_cpu_start = sim_ns(CLOCK_PROCESS_CPUTIME_ID);
    }
}

/* Charge actual CPU time, not model seconds. Blocked output and preemption
 * already count as rest. Never bank a long idle period for the next burst. */
static void sim_yield(void) {
    if (sim_percent == 100) return;
    int64_t cpu = sim_ns(CLOCK_PROCESS_CPUTIME_ID) - sim_cpu_start;
    if (cpu < 10000000) return;
    int64_t rest = cpu*100/sim_percent - (sim_ns(CLOCK_MONOTONIC)-sim_wall_start);
    if (rest > 0) {
        struct timespec delay = {.tv_sec=rest/1000000000, .tv_nsec=rest%1000000000};
        while (nanosleep(&delay, &delay)) {
            if (errno != EINTR) {
                perror("thermal: nanosleep");
                exit(1);
            }
        }
    }
    sim_wall_start = sim_ns(CLOCK_MONOTONIC);
    sim_cpu_start = sim_ns(CLOCK_PROCESS_CPUTIME_ID);
}
#endif
