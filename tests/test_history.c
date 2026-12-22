#include "../src/history.h"
#include <assert.h>
#include <stdio.h>

int main(int argc, char **argv) {
    assert(argc == 2);
    for (int i = 0; i < 10000; ++i) {
        char row[128];
        int len = snprintf(row, sizeof(row), "%d,42.0,44.00,43.0,2000,1800,75,thermal,wired,8000,4000,hold,0,active\n", 1700000000+i);
        assert(history_append(argv[1], row, len) == 0);
    }
    return 0;
}
