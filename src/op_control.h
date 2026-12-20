#ifndef CP_OP_CONTROL_H
#define CP_OP_CONTROL_H
#include "common.h"

/* Per-connection control bits, not a claim of verified hardware capabilities. */
enum { OP_STOP=1, OP_SLOW=2, OP_SOC=4, OP_PLC=8 };
enum { OP_MMI_SLOT, OP_SLOW_SLOT, OP_SOC_SLOT, OP_PLC_SLOT, OP_SLOTS };
typedef struct {
    char before[40], requested[40], previous[40];
    int pending;
} op_lease_t;
typedef struct {
    unsigned armed, available, held, blocked;
    unsigned checking, unreadable, readonly, incompatible;
    char baseline[OP_SLOTS][40];
    int pct, watt, plc_off, plc_on;
    long ack;
    bool ready, slow_disabled_only, automatic;
    int policy_ma, vote_ma;
    char boot[40];
    const char *result;
    op_lease_t lease[OP_SLOTS];
} op_control_t;
#endif
