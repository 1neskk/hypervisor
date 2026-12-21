#include <stdbool.h>
#include <string.h>
#include "arch/mtrr.h"
#include "test.h"

// A fake RDMSR over a table of (index, value) pairs. Reading an MSR outside the
// table is a test failure: on the CPU, an MSR that does not exist raises #GP.
#define MAX_MSRS   128
#define PHYS_BITS  46 // MAXPHYADDR on the target, an i7-12700K
#define GiB        (1ull << 30)
#define MiB        (1ull << 20)
#define ADDR_BITS  (((1ull << PHYS_BITS) - 1) & ~0xFFFull)

typedef struct {
    uint32_t msr;
    uint64_t value;
} msr_t;

static msr_t msrs[MAX_MSRS];
static size_t msr_count;
static unsigned stray_reads;

static void fake_reset(void) {
    msr_count = 0;
    stray_reads = 0;
}

static void fake_set(uint32_t msr, uint64_t value) {
    for (size_t i = 0; i < msr_count; i++) {
        if (msrs[i].msr == msr) {
            msrs[i].value = value;
            return;
        }
    }
    CHECK(msr_count < MAX_MSRS);
    msrs[msr_count++] = (msr_t){msr, value};
}

static uint64_t fake_rdmsr(uint32_t msr) {
    for (size_t i = 0; i < msr_count; i++) {
        if (msrs[i].msr == msr) {
            return msrs[i].value;
        }
    }
    fprintf(stderr, "read of MSR %#x, which the fake does not have\n", msr);
    stray_reads++;
    return 0;
}

// IA32_MTRRCAP and IA32_MTRR_DEF_TYPE, laid out as SDM Vol. 3A, "MTRR Feature
// Identification" and "IA32_MTRR_DEF_TYPE MSR" draw them.
static void set_cap(uint64_t vcnt, bool fix) {
    fake_set(0xFE, vcnt | (fix ? 1ull << 8 : 0));
}

static void set_def_type(uint64_t type, bool fe, bool e) {
    fake_set(0x2FF, type | (fe ? 1ull << 10 : 0) | (e ? 1ull << 11 : 0));
}

// The eleven fixed-range MSRs, each byte one type, the lowest address in the
// lowest byte.
static const uint32_t FIXED_MSRS[] = {0x250, 0x258, 0x259, 0x268, 0x269, 0x26A, 0x26B, 0x26C, 0x26D, 0x26E, 0x26F};

static uint64_t repeat(uint8_t type) {
    return 0x0101010101010101ull * type;
}

static void set_fixed_all(uint8_t type) {
    for (size_t i = 0; i < sizeof(FIXED_MSRS) / sizeof(FIXED_MSRS[0]); i++) {
        fake_set(FIXED_MSRS[i], repeat(type));
    }
}

// Variable range n as [base, base + size), size a power of two.
static void set_variable(uint32_t n, uint64_t base, uint64_t size, uint8_t type) {
    fake_set(0x200 + 2 * n, base | type);
    fake_set(0x201 + 2 * n, (~(size - 1) & ADDR_BITS) | (1ull << 11));
}

static void set_variable_off(uint32_t n) {
    fake_set(0x200 + 2 * n, 0);
    fake_set(0x201 + 2 * n, 0);
}

static kstatus_t read_state(mtrr_state_t *state) {
    return mtrr_read(state, fake_rdmsr, PHYS_BITS);
}

static void test_bad_arguments(void) {
    fake_reset();
    set_cap(0, false);
    set_def_type(MTRR_TYPE_WB, false, true);
    mtrr_state_t state;
    CHECK_EQ(mtrr_read(nullptr, fake_rdmsr, PHYS_BITS), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(mtrr_read(&state, nullptr, PHYS_BITS), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(mtrr_read(&state, fake_rdmsr, 12), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(mtrr_read(&state, fake_rdmsr, 53), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(mtrr_read(&state, fake_rdmsr, PHYS_BITS), KSTATUS_SUCCESS);
}

// E clear: everything is UC, and the registers that hold undefined values
// after a reset are neither read nor checked. The default type here is a
// reserved one, and the fake has no fixed or variable MSRs to read.
static void test_disabled(void) {
    fake_reset();
    set_cap(10, true);
    set_def_type(0xFF, true, false);

    mtrr_state_t state;
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(stray_reads, 0);
    CHECK(!state.enabled);
    CHECK_EQ(mtrr_type(&state, 0), MTRR_TYPE_UC);
    CHECK_EQ(mtrr_type(&state, 0xA0000), MTRR_TYPE_UC);
    CHECK_EQ(mtrr_type(&state, 4 * GiB), MTRR_TYPE_UC);
    CHECK_EQ(mtrr_next_edge(&state, 0), UINT64_MAX);
}

// The first 1 MiB from the fixed ranges: RAM write-back, the legacy VGA window
// uncached, the option and system ROMs write-protected. A variable range
// that covers the same addresses loses to them while they are on.
static void set_legacy_fixed(void) {
    set_fixed_all(MTRR_TYPE_WB);
    fake_set(0x259, repeat(MTRR_TYPE_UC)); // 0xA0000-0xBFFFF
    for (uint32_t msr = 0x268; msr <= 0x26F; msr++) {
        fake_set(msr, repeat(MTRR_TYPE_WP)); // 0xC0000-0xFFFFF
    }
    // One MSR with two types in it, to pin the byte order: 0xC8000-0xCBFFF
    // UC in bytes 0-3, 0xCC000-0xCFFFF WP in bytes 4-7.
    fake_set(0x269, 0x0505050500000000ull);
}

static void test_fixed_ranges(void) {
    fake_reset();
    set_cap(1, true);
    set_def_type(MTRR_TYPE_UC, true, true);
    set_legacy_fixed();
    set_variable(0, 0, 2 * GiB, MTRR_TYPE_WB);

    mtrr_state_t state;
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(stray_reads, 0);
    CHECK(state.fixed_enabled);
    CHECK_EQ(mtrr_type(&state, 0), MTRR_TYPE_WB);
    CHECK_EQ(mtrr_type(&state, 0x9FFFF), MTRR_TYPE_WB);
    CHECK_EQ(mtrr_type(&state, 0xA0000), MTRR_TYPE_UC);
    CHECK_EQ(mtrr_type(&state, 0xBFFFF), MTRR_TYPE_UC);
    CHECK_EQ(mtrr_type(&state, 0xC0000), MTRR_TYPE_WP);
    CHECK_EQ(mtrr_type(&state, 0xC7FFF), MTRR_TYPE_WP);
    CHECK_EQ(mtrr_type(&state, 0xC8000), MTRR_TYPE_UC);
    CHECK_EQ(mtrr_type(&state, 0xCBFFF), MTRR_TYPE_UC);
    CHECK_EQ(mtrr_type(&state, 0xCC000), MTRR_TYPE_WP);
    CHECK_EQ(mtrr_type(&state, 0xFFFFF), MTRR_TYPE_WP);
    CHECK_EQ(mtrr_type(&state, 0x100000), MTRR_TYPE_WB); // the variable range from 1 MiB on
    CHECK_EQ(mtrr_type(&state, 2 * GiB), MTRR_TYPE_UC);  // the default past it

    // Edges: each fixed range's end below 1 MiB, then the variable range's.
    CHECK_EQ(mtrr_next_edge(&state, 0), 0x10000);
    CHECK_EQ(mtrr_next_edge(&state, 0x7F000), 0x80000);
    CHECK_EQ(mtrr_next_edge(&state, 0x80000), 0x84000);
    CHECK_EQ(mtrr_next_edge(&state, 0xBC000), 0xC0000);
    CHECK_EQ(mtrr_next_edge(&state, 0xC0000), 0xC1000);
    CHECK_EQ(mtrr_next_edge(&state, 0xFF000), 0x100000);
    CHECK_EQ(mtrr_next_edge(&state, 0x100000), 2 * GiB);
    CHECK_EQ(mtrr_next_edge(&state, 2 * GiB), UINT64_MAX);

    // FE clear: the variable range covers the first 1 MiB too, and the fixed
    // MSRs are not read.
    fake_reset();
    set_cap(1, true);
    set_def_type(MTRR_TYPE_UC, false, true);
    set_variable(0, 0, 2 * GiB, MTRR_TYPE_WB);
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(stray_reads, 0);
    CHECK(!state.fixed_enabled);
    CHECK_EQ(mtrr_type(&state, 0xA0000), MTRR_TYPE_WB);
    CHECK_EQ(mtrr_next_edge(&state, 0), 2 * GiB);

    // FE set on a CPU without fixed ranges (IA32_MTRRCAP.FIX clear): the same.
    fake_reset();
    set_cap(1, false);
    set_def_type(MTRR_TYPE_UC, true, true);
    set_variable(0, 0, 2 * GiB, MTRR_TYPE_WB);
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(stray_reads, 0);
    CHECK(!state.fixed_enabled);
    CHECK_EQ(mtrr_type(&state, 0xA0000), MTRR_TYPE_WB);
}

// Default UC, RAM write-back through one large range, and a UC range inside it
// that wins by overlap.
static void test_variable_ranges(void) {
    fake_reset();
    set_cap(4, false);
    set_def_type(MTRR_TYPE_UC, false, true);
    set_variable(0, 0, 64 * GiB, MTRR_TYPE_WB);
    set_variable(1, 3 * GiB, GiB, MTRR_TYPE_UC);
    set_variable_off(2);
    set_variable_off(3);

    mtrr_state_t state;
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(stray_reads, 0);
    CHECK_EQ(state.variable_count, 4);
    CHECK(state.variable[0].valid);
    CHECK_EQ(state.variable[0].base, 0);
    CHECK_EQ(state.variable[0].size, 64 * GiB);
    CHECK_EQ(state.variable[1].base, 3 * GiB);
    CHECK_EQ(state.variable[1].size, GiB);
    CHECK_EQ(state.variable[1].type, MTRR_TYPE_UC);
    CHECK(!state.variable[2].valid);

    CHECK_EQ(mtrr_type(&state, 0), MTRR_TYPE_WB);
    CHECK_EQ(mtrr_type(&state, 3 * GiB - 1), MTRR_TYPE_WB);
    CHECK_EQ(mtrr_type(&state, 3 * GiB), MTRR_TYPE_UC);
    CHECK_EQ(mtrr_type(&state, 4 * GiB - 1), MTRR_TYPE_UC);
    CHECK_EQ(mtrr_type(&state, 4 * GiB), MTRR_TYPE_WB);
    CHECK_EQ(mtrr_type(&state, 64 * GiB - 1), MTRR_TYPE_WB);
    CHECK_EQ(mtrr_type(&state, 64 * GiB), MTRR_TYPE_UC); // no match: the default

    CHECK_EQ(mtrr_next_edge(&state, 0), 3 * GiB);
    CHECK_EQ(mtrr_next_edge(&state, 3 * GiB), 4 * GiB);
    CHECK_EQ(mtrr_next_edge(&state, 4 * GiB), 64 * GiB);
    CHECK_EQ(mtrr_next_edge(&state, 64 * GiB), UINT64_MAX);

    // The PHYSBASE bits under the mask are ignored, as the CPU's compare
    // ignores them: a base 1 MiB into a 1 GiB range still starts it at 3 GiB.
    set_variable(1, 3 * GiB + MiB, GiB, MTRR_TYPE_UC);
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(state.variable[1].base, 3 * GiB);
    CHECK_EQ(mtrr_type(&state, 3 * GiB), MTRR_TYPE_UC);
}

// Overlaps between variable ranges. SDM Vol. 3A, "MTRR Precedences".
static void test_overlaps(void) {
    struct {
        uint8_t a, b, want;
    } cases[] = {
        {MTRR_TYPE_WT, MTRR_TYPE_WB, MTRR_TYPE_WT}, // WT and WB: WT
        {MTRR_TYPE_WB, MTRR_TYPE_WT, MTRR_TYPE_WT},
        {MTRR_TYPE_WB, MTRR_TYPE_WB, MTRR_TYPE_WB}, // identical: that type
        {MTRR_TYPE_WC, MTRR_TYPE_WC, MTRR_TYPE_WC},
        {MTRR_TYPE_WB, MTRR_TYPE_UC, MTRR_TYPE_UC}, // any UC: UC
        {MTRR_TYPE_WC, MTRR_TYPE_UC, MTRR_TYPE_UC},
        {MTRR_TYPE_WC, MTRR_TYPE_WB, MTRR_TYPE_UC}, // undefined in the SDM: UC
        {MTRR_TYPE_WP, MTRR_TYPE_WT, MTRR_TYPE_UC},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        fake_reset();
        set_cap(3, false);
        set_def_type(MTRR_TYPE_WB, false, true);
        set_variable(0, 0, 4 * GiB, cases[i].a);
        set_variable(1, 2 * GiB, GiB, cases[i].b);
        set_variable(2, 2 * GiB, 2 * MiB, cases[i].a); // a third match of a type already there changes nothing

        mtrr_state_t state;
        CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
        CHECK_EQ(mtrr_type(&state, 2 * GiB), cases[i].want);
        CHECK_EQ(mtrr_type(&state, 2 * GiB + 4 * MiB), cases[i].want);
        CHECK_EQ(mtrr_type(&state, GiB), cases[i].a);
        CHECK_EQ(mtrr_type(&state, 8 * GiB), MTRR_TYPE_WB); // no match: the default
    }
}

// Firmware data is untrusted: a reserved type in a register in effect fails
// the read and leaves the caller's state as it was.
static void test_reserved_types(void) {
    mtrr_state_t before, state;
    memset(&before, 0x5A, sizeof(before));

    for (uint8_t type = 0; type < 16; type++) {
        bool reserved = type == 2 || type == 3 || type >= 7;

        fake_reset();
        set_cap(1, true);
        set_def_type(type, false, true);
        set_variable_off(0);
        state = before;
        CHECK_EQ(read_state(&state), reserved ? KSTATUS_MALFORMED : KSTATUS_SUCCESS);
        if (reserved) {
            CHECK(memcmp(&state, &before, sizeof(state)) == 0);
        }

        fake_reset();
        set_cap(1, true);
        set_def_type(MTRR_TYPE_UC, true, true);
        set_fixed_all(MTRR_TYPE_WB);
        fake_set(0x26F, (repeat(MTRR_TYPE_WB) >> 8) | ((uint64_t)type << 56)); // the last 4 KiB range, 0xFF000
        set_variable_off(0);
        CHECK_EQ(read_state(&state), reserved ? KSTATUS_MALFORMED : KSTATUS_SUCCESS);

        fake_reset();
        set_cap(1, false);
        set_def_type(MTRR_TYPE_UC, false, true);
        set_variable(0, 4 * GiB, GiB, type);
        CHECK_EQ(read_state(&state), reserved ? KSTATUS_MALFORMED : KSTATUS_SUCCESS);
    }

    // Registers not in effect are not checked: a range whose valid bit is
    // clear, or fixed ranges with FE clear.
    fake_reset();
    set_cap(1, true);
    set_def_type(MTRR_TYPE_UC, false, true);
    fake_set(0x200, 4 * GiB | 7);
    fake_set(0x201, ~(GiB - 1) & ADDR_BITS);
    set_fixed_all(7);
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK(!state.variable[0].valid);
    CHECK_EQ(mtrr_type(&state, 4 * GiB), MTRR_TYPE_UC);
}

// A mask with a gap matches a repeating pattern of blocks.
static void test_noncontiguous_mask(void) {
    fake_reset();
    set_cap(2, false);
    set_def_type(MTRR_TYPE_UC, false, true);
    set_variable(0, 0, 4 * GiB, MTRR_TYPE_WB);
    // Mask bits 45:31 and 29:12: bit 30 clear between set bits, so the 1 GiB
    // range repeats at 0 and 1 GiB, 2 and 3 GiB, and so on.
    fake_set(0x202, MTRR_TYPE_WB);
    fake_set(0x203, (ADDR_BITS & ~(1ull << 30)) | (1ull << 11));

    mtrr_state_t before, state;
    memset(&before, 0x5A, sizeof(before));
    state = before;
    CHECK_EQ(read_state(&state), KSTATUS_NOT_SUPPORTED);
    CHECK(memcmp(&state, &before, sizeof(state)) == 0);

    // The same mask with the valid bit clear is not in effect.
    fake_set(0x203, ADDR_BITS & ~(1ull << 30));
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);

    // A mask of zero is contiguous: one range over all of physical memory.
    fake_set(0x203, 1ull << 11);
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(state.variable[1].base, 0);
    CHECK_EQ(state.variable[1].size, 1ull << PHYS_BITS);
}

static void test_variable_count_cap(void) {
    mtrr_state_t state;

    fake_reset();
    set_cap(MTRR_MAX_VARIABLE + 1, false);
    set_def_type(MTRR_TYPE_UC, false, true);
    CHECK_EQ(read_state(&state), KSTATUS_NOT_SUPPORTED);

    fake_reset();
    set_cap(MTRR_MAX_VARIABLE, false);
    set_def_type(MTRR_TYPE_UC, false, true);
    for (uint32_t n = 0; n < MTRR_MAX_VARIABLE; n++) {
        set_variable_off(n);
    }
    set_variable(MTRR_MAX_VARIABLE - 1, 8 * GiB, GiB, MTRR_TYPE_WB);
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(stray_reads, 0);
    CHECK_EQ(mtrr_type(&state, 8 * GiB), MTRR_TYPE_WB);

    fake_reset();
    set_cap(0, false);
    set_def_type(MTRR_TYPE_WB, false, true);
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(state.variable_count, 0);
    CHECK_EQ(mtrr_type(&state, 8 * GiB), MTRR_TYPE_WB);
}

// A synthetic layout modeled on a typical Alder Lake desktop with 32 GiB of
// RAM. It is not the target's: its MTRRs need root to read, and the VMM
// prints them at boot, so a fixture from that report can replace this one.
// Default WB, so RAM needs no range; the first 1 MiB from the fixed ranges;
// UC for the graphics stolen memory below the PCI hole, for the PCI hole from
// 3 GiB to 4 GiB, and for a 256 GiB above-4G window where 64-bit BARs go.
static void test_alder_lake_like(void) {
    fake_reset();
    set_cap(10, true);
    set_def_type(MTRR_TYPE_WB, true, true);
    set_legacy_fixed();
    set_variable(0, 0xC0000000, GiB, MTRR_TYPE_UC);
    set_variable(1, 0xBC000000, 64 * MiB, MTRR_TYPE_UC);
    set_variable(2, 256 * GiB, 256 * GiB, MTRR_TYPE_UC);
    for (uint32_t n = 3; n < 10; n++) {
        set_variable_off(n);
    }

    mtrr_state_t state;
    CHECK_EQ(read_state(&state), KSTATUS_SUCCESS);
    CHECK_EQ(stray_reads, 0);
    CHECK_EQ(state.default_type, MTRR_TYPE_WB);

    struct {
        uint64_t phys;
        uint8_t type;
    } probes[] = {
        {0x0, MTRR_TYPE_WB},           {0xA0000, MTRR_TYPE_UC},       {0xF0000, MTRR_TYPE_WP},
        {0x100000, MTRR_TYPE_WB},      {0xBBFFF000, MTRR_TYPE_WB},    {0xBC000000, MTRR_TYPE_UC},
        {0xBFFFFFFF, MTRR_TYPE_UC},    {0xC0000000, MTRR_TYPE_UC},    {0xFEE00000, MTRR_TYPE_UC},
        {0x100000000, MTRR_TYPE_WB},   {32 * GiB, MTRR_TYPE_WB},      {256 * GiB, MTRR_TYPE_UC},
        {512 * GiB - 1, MTRR_TYPE_UC}, {512 * GiB, MTRR_TYPE_WB},
    };
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
        CHECK_EQ(mtrr_type(&state, probes[i].phys), probes[i].type);
    }

    // Above 1 MiB, the edges are the variable ranges' starts and ends.
    CHECK_EQ(mtrr_next_edge(&state, 0x100000), 0xBC000000);
    CHECK_EQ(mtrr_next_edge(&state, 0xBC000000), 0xC0000000);
    CHECK_EQ(mtrr_next_edge(&state, 0xC0000000), 0x100000000);
    CHECK_EQ(mtrr_next_edge(&state, 0x100000000), 256 * GiB);
    CHECK_EQ(mtrr_next_edge(&state, 256 * GiB), 512 * GiB);
    CHECK_EQ(mtrr_next_edge(&state, 512 * GiB), UINT64_MAX);

    // Every address between two edges has one type.
    for (uint64_t at = 0; at < 1024 * GiB;) {
        uint64_t edge = mtrr_next_edge(&state, at);
        CHECK(edge > at);
        uint64_t last = (edge < 1024 * GiB ? edge : 1024 * GiB) - 1;
        CHECK_EQ(mtrr_type(&state, last), mtrr_type(&state, at));
        at = last + 1;
    }
}

static void test_type_names(void) {
    CHECK(strcmp(mtrr_type_name(MTRR_TYPE_UC), "UC") == 0);
    CHECK(strcmp(mtrr_type_name(MTRR_TYPE_WC), "WC") == 0);
    CHECK(strcmp(mtrr_type_name(MTRR_TYPE_WT), "WT") == 0);
    CHECK(strcmp(mtrr_type_name(MTRR_TYPE_WP), "WP") == 0);
    CHECK(strcmp(mtrr_type_name(MTRR_TYPE_WB), "WB") == 0);
    CHECK(strcmp(mtrr_type_name(2), "??") == 0);
    CHECK(strcmp(mtrr_type_name(0xFF), "??") == 0);
}

int main(void) {
    test_bad_arguments();
    test_disabled();
    test_fixed_ranges();
    test_variable_ranges();
    test_overlaps();
    test_reserved_types();
    test_noncontiguous_mask();
    test_variable_count_cap();
    test_alder_lake_like();
    test_type_names();
    return test_result();
}
