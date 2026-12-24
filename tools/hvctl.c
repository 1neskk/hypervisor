// Talks to the VMM from either guest. Needs no driver and no privilege.
//   gcc -O2 -o hvctl tools/hvctl.c        or, for Windows, x86_64-w64-mingw32-gcc
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/hypercall_abi.h"

// The leaf and "ElfKernelVMM" in EBX, ECX and EDX, as src/boot_info.h has them.
#define VMM_CPUID_LEAF 0x40000000u
#define VMM_SIGNATURE_EBX 0x4B666C45u
#define VMM_SIGNATURE_ECX 0x656E7265u
#define VMM_SIGNATURE_EDX 0x4D4D566Cu

typedef struct {
    int64_t  status;
    uint64_t rbx, rcx, rdx, rsi;
} result_t;

static int under_vmm(void) {
    uint32_t eax = VMM_CPUID_LEAF, ebx, ecx = 0, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    return ebx == VMM_SIGNATURE_EBX && ecx == VMM_SIGNATURE_ECX && edx == VMM_SIGNATURE_EDX;
}

static result_t call(uint64_t function, uint64_t argument) {
    result_t r;
    r.rcx = HYPERCALL_MAGIC;
    r.rdx = argument;
    __asm__ volatile("vmcall" : "=a"(r.status), "=b"(r.rbx), "+c"(r.rcx), "+d"(r.rdx), "=S"(r.rsi)
                     : "a"(function) : "memory", "cc");
    return r;
}

static double to_us(uint64_t ticks) {
    return (double)ticks * 1e6 / (double)call(HYPERCALL_INFO, 0).rdx;
}

static int switch_away(uint64_t limit_ms) {
    int64_t status = call(HYPERCALL_SWITCH, limit_ms).status;
    if (status != 0) {
        fprintf(stderr, "hvctl: the VMM refused to switch, status %lld%s\n", (long long)status,
                status == HYPERCALL_NO_GUEST1 ? ": hv.cfg defines no guest 1" : "");
        return 1;
    }
    return 0;
}

static int print_stats(int clear) {
    result_t r = call(HYPERCALL_STATS, (uint64_t)clear);
    printf("switches %llu", (unsigned long long)r.rbx);
    if (r.rbx) {
        printf(", last %.1f us, longest %.1f us, mean %.1f us", to_us(r.rcx), to_us(r.rdx), to_us(r.rsi / r.rbx));
    }
    printf("\n");
    return 0;
}

// Each round trip is two switches. Something in the other guest has to switch back,
// such as `hvctl serve`.
static int bench(uint64_t round_trips) {
    call(HYPERCALL_STATS, 1);
    for (uint64_t i = 0; i < round_trips; i++) {
        if (switch_away(0)) {
            return 1;
        }
    }
    return print_stats(0);
}

static int serve(void) {
    while (switch_away(0) == 0) {
    }
    return 1;
}

static int usage(void) {
    fprintf(stderr, "usage: hvctl info\n"
                    "       hvctl switch [seconds]   run the other guest. From guest 0, come back after that time\n"
                    "       hvctl stats [clear]\n"
                    "       hvctl bench ROUND_TRIPS  while the other guest runs `hvctl serve`\n"
                    "       hvctl serve              always switch back at once\n");
    return 2;
}

int main(int argc, char **argv) {
    const char *command = argc > 1 ? argv[1] : "";
    uint64_t number = argc > 2 ? strtoull(argv[2], NULL, 0) : 0;
    if (!under_vmm()) {
        fprintf(stderr, "hvctl: this machine doesn't run under the VMM\n");
        return 1;
    }
    if (!strcmp(command, "info")) {
        result_t r = call(HYPERCALL_INFO, 0);
        printf("this is guest %llu, guest 1 is %s, TSC %.3f MHz\n", (unsigned long long)r.rbx,
               r.rsi & HYPERCALL_INFO_GUEST1 ? "there" : "not configured", (double)r.rdx / 1e6);
        return 0;
    }
    if (!strcmp(command, "switch")) {
        return switch_away(number * 1000);
    }
    if (!strcmp(command, "stats")) {
        return print_stats(argc > 2 && !strcmp(argv[2], "clear"));
    }
    if (!strcmp(command, "bench") && number) {
        return bench(number);
    }
    if (!strcmp(command, "serve")) {
        return serve();
    }
    return usage();
}
