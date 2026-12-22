#include "../src/cpu_temp.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static void put(const char *path, const char *s) {
    FILE *f = fopen(path, "w");
    assert(f && fputs(s, f) >= 0 && fclose(f) == 0);
}

int main(void) {
    assert(getenv("TMPDIR") && chdir(getenv("TMPDIR")) == 0);
    char root[] = "cpu-test.XXXXXX";
    assert(mkdtemp(root) && chdir(root) == 0);
    cp_cpu_temp_t cpu = {0};
    cpu_temp_sample(&cpu, ".", 10, false);
    assert(!cpu.valid_count && cpu.hottest_zone == -1);

    assert(!mkdir("sys", 0700) && !mkdir("sys/class", 0700) && !mkdir("sys/class/thermal", 0700));
    assert(!mkdir("core", 0700) && !symlink("../../../core", "sys/class/thermal/thermal_zone17"));
    put("core/type", "cpuss-0-usr\n");
    put("core/temp", "51325\n");
    cpu_temp_sample(&cpu, ".", 69, false);
    assert(!cpu.valid_count);
    cpu_temp_sample(&cpu, ".", 70, false);
    assert(cpu.valid_count == 1 && cpu.hottest_zone == 17 && cpu.milli_c == 51325);

    put("core/type", "CPU_CLUSTER1\n");
    assert(!rename("sys/class/thermal/thermal_zone17", "sys/class/thermal/thermal_zone2"));
    cpu_temp_sample(&cpu, ".", 71, false);
    assert(!cpu.valid_count && cpu.milli_c == 0 && cpu.hottest_zone == -1);
    cpu_temp_sample(&cpu, ".", 72, true);
    assert(cpu.valid_count == 1 && cpu.hottest_zone == 2);
    assert(!rename("core/temp", "core/alias") && !symlink("alias", "core/temp"));
    cpu_temp_sample(&cpu, ".", 73, false);
    assert(!cpu.valid_count);

    assert(!unlink("sys/class/thermal/thermal_zone2") && !unlink("core/type") && !unlink("core/temp"));
    assert(!unlink("core/alias"));
    assert(!rmdir("core") && !rmdir("sys/class/thermal") && !rmdir("sys/class") && !rmdir("sys"));
    assert(!chdir("..") && !rmdir(root));
    puts("PASS: CPU class symlinks, delayed discovery, missing zones and immediate re-probe");
    return 0;
}
