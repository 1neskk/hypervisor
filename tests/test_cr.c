#include "arch/cr.h"
#include "test.h"

// The exit handler for XSETBV relies on these rules before it runs it.
// SDM Vol. 2D, "XSETBV—Set Extended Control Register"

// CPUID.(EAX=0DH,ECX=0) of a CPU with every state component used here.
#define ALL_GROUPS (XCR0_X87 | XCR0_SSE | XCR0_AVX | XCR0_MPX | XCR0_AVX512 | XCR0_AMX)

// The i7-12700K: x87, SSE, AVX and PKRU (bit 9). Linux under the VMM reported
// xstate features 0x207.
#define TARGET_SUPPORTED 0x207ull

static void test_accepts(void) {
    CHECK(xcr0_valid(XCR0_X87, ALL_GROUPS));
    CHECK(xcr0_valid(XCR0_X87 | XCR0_SSE, ALL_GROUPS));
    CHECK(xcr0_valid(XCR0_X87 | XCR0_SSE | XCR0_AVX, ALL_GROUPS));
    CHECK(xcr0_valid(XCR0_X87 | XCR0_SSE | XCR0_AVX | XCR0_AVX512, ALL_GROUPS));
    CHECK(xcr0_valid(XCR0_X87 | XCR0_MPX, ALL_GROUPS));
    CHECK(xcr0_valid(XCR0_X87 | XCR0_AMX, ALL_GROUPS));
    CHECK(xcr0_valid(ALL_GROUPS, ALL_GROUPS));
    CHECK(xcr0_valid(TARGET_SUPPORTED, TARGET_SUPPORTED));
}

static void test_rejects(void) {
    // x87 state can't be turned off.
    CHECK(!xcr0_valid(0, ALL_GROUPS));
    CHECK(!xcr0_valid(XCR0_SSE, ALL_GROUPS));

    // AVX needs SSE, and AVX-512 needs AVX.
    CHECK(!xcr0_valid(XCR0_X87 | XCR0_AVX, ALL_GROUPS));
    CHECK(!xcr0_valid(XCR0_X87 | XCR0_SSE | XCR0_AVX512, ALL_GROUPS));

    // The components of MPX, of AVX-512 and of AMX each go together.
    CHECK(!xcr0_valid(XCR0_X87 | XCR0_BNDREG, ALL_GROUPS));
    CHECK(!xcr0_valid(XCR0_X87 | XCR0_BNDCSR, ALL_GROUPS));
    CHECK(!xcr0_valid(XCR0_X87 | XCR0_SSE | XCR0_AVX | XCR0_OPMASK, ALL_GROUPS));
    CHECK(!xcr0_valid(XCR0_X87 | XCR0_SSE | XCR0_AVX | XCR0_OPMASK | XCR0_ZMM_HI256, ALL_GROUPS));
    CHECK(!xcr0_valid(XCR0_X87 | XCR0_TILECFG, ALL_GROUPS));
    CHECK(!xcr0_valid(XCR0_X87 | XCR0_TILEDATA, ALL_GROUPS));

    // A component the CPU doesn't support, including the reserved bit 63.
    CHECK(!xcr0_valid(XCR0_X87 | XCR0_SSE | XCR0_AVX | XCR0_AVX512, TARGET_SUPPORTED));
    CHECK(!xcr0_valid(XCR0_X87 | (1ull << 63), ALL_GROUPS));
}

int main(void) {
    test_accepts();
    test_rejects();
    return test_result();
}
