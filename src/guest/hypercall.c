#include "guest/hypercall.h"
#include "arch/clock.h"
#include "guest/guest1.h"
#include "guest/switch.h"
#include "hypercall_abi.h"

_Static_assert(HYPERCALL_NO_GUEST1 == KSTATUS_NOT_FOUND, "hvctl knows this status");

bool hypercall(vcpu_t *vcpu, guest_regs_t *regs) {
    uint64_t *gpr = regs->gpr;
    if (gpr[GPR_RCX] != HYPERCALL_MAGIC) {
        return false;
    }
    uint64_t argument = gpr[GPR_RDX];
    kstatus_t status = KSTATUS_SUCCESS;
    switch (gpr[GPR_RAX]) {
    case HYPERCALL_INFO:
        gpr[GPR_RBX] = vcpu->guest->id;
        gpr[GPR_RDX] = clock_rates()->tsc_hz;
        gpr[GPR_RSI] = guest1_exists() ? HYPERCALL_INFO_GUEST1 : 0;
        break;
    case HYPERCALL_SWITCH:
        status = switch_request(vcpu->guest->id == GUEST_0 ? argument : 0);
        break;
    case HYPERCALL_STATS: {
        switch_stats_t stats = switch_stats(argument == 1);
        gpr[GPR_RBX] = stats.count;
        gpr[GPR_RCX] = stats.last;
        gpr[GPR_RDX] = stats.longest;
        gpr[GPR_RSI] = stats.sum;
        break;
    }
    default:
        status = KSTATUS_NOT_IMPLEMENTED;
        break;
    }
    gpr[GPR_RAX] = (uint64_t)(int64_t)status;
    return true;
}
