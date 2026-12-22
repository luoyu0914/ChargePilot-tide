#ifndef CP_CPU_TEMP_H
#define CP_CPU_TEMP_H
#include <stdbool.h>

typedef struct {
    int zones[32], count;
    double next_scan_s;
    int valid_count, hottest_zone, milli_c;
} cp_cpu_temp_t;

/* Telemetry only: a missing processor reading never invalidates the battery. */
void cpu_temp_sample(cp_cpu_temp_t *cpu, const char *root, double now_s, bool reprobe);
#endif
