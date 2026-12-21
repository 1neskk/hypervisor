#include "arch/cr.h"
#include "test.h"

// The XCR0 values XSETBV accepts, which the VM exit for XSETBV checks before
// it runs the instruction. SDM Vol. 2D, "XSETBV—Set Extended Control
// Register", lists the #GP cases.

// Every state component this test uses, as CPUID.(EAX=0DH,ECX=0) would
// report them on a CPU with all of them.
#define ALL_GROUPS (XCR0_X87 | XCR0_SSE | XCR0_AVX | XCR0_MPX | XCR0_AVX512 | XCR0_AMX)

// The target, an i7-12700K: x87, SSE, AVX and PKRU (bit 9), no AVX-512, MPX
// or AMX. Linux under the VMM reported xstate features 0x207 in XCR0.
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

    // The two MPX components, the three AVX-512 ones and the two AMX ones go
    // together.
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
