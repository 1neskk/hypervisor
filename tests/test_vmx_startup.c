#include "vmx/startup.h"
#include <stdlib.h>
#include <string.h>
#include "arch/apic.h"
#include "test.h"

// ICR decode ----------------------------------------------------------------

#define INIT    (ICR_DELIVERY_INIT | ICR_LEVEL_ASSERT)
#define SIPI(v) (ICR_DELIVERY_STARTUP | ICR_LEVEL_ASSERT | (v))
#define TO(id)  ((uint64_t)(id) << ICR_X2APIC_DEST_SHIFT)

static void test_icr_kind(void) {
    CHECK_EQ(icr_kind(TO(8) | INIT), ICR_INIT);
    CHECK_EQ(icr_kind(TO(8) | SIPI(0x96)), ICR_SIPI);

    // What Linux writes: send_init_sequence() and the SIPIs after it.
    CHECK_EQ(icr_kind(TO(8) | 0xC500), ICR_INIT);
    CHECK_EQ(icr_kind(TO(8) | 0x8500), ICR_INIT_DEASSERT);
    CHECK_EQ(icr_kind(TO(8) | 0x0696), ICR_SIPI);

    // An edge-triggered INIT always asserts, whatever the level bit says.
    CHECK_EQ(icr_kind(TO(8) | ICR_DELIVERY_INIT), ICR_INIT);
    CHECK_EQ(icr_kind(ICR_SHORTHAND_OTHERS | INIT), ICR_INIT);
    CHECK_EQ(icr_kind(ICR_SHORTHAND_OTHERS | SIPI(1)), ICR_SIPI);
    CHECK_EQ(icr_kind(TO(ICR_X2APIC_BROADCAST) | INIT), ICR_INIT);

    // Every other delivery mode, whatever its vector.
    for (uint64_t mode = 0; mode < 8; mode++) {
        if (mode << ICR_DELIVERY_SHIFT != ICR_DELIVERY_INIT && mode << ICR_DELIVERY_SHIFT != ICR_DELIVERY_STARTUP) {
            CHECK_EQ(icr_kind(TO(8) | (mode << ICR_DELIVERY_SHIFT) | 0x96), ICR_OTHER);
        }
    }

    // The shorthands that include the sender, and each reserved bit.
    CHECK_EQ(icr_kind((1ull << 18) | INIT), ICR_OTHER);
    CHECK_EQ(icr_kind((2ull << 18) | SIPI(1)), ICR_OTHER);
    static const unsigned reserved[] = {12, 13, 16, 17, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
    for (size_t i = 0; i < sizeof reserved / sizeof *reserved; i++) {
        CHECK_EQ(icr_kind(TO(8) | INIT | (1ull << reserved[i])), ICR_OTHER);
        CHECK_EQ(icr_kind(TO(8) | SIPI(1) | (1ull << reserved[i])), ICR_OTHER);
    }
}

// The target's APIC IDs, from its MADT (tests/fixtures/target-madt.bin).
static const uint32_t target_ids[] = {0,  1,  8,  9,  16, 17, 24, 25, 32, 33,
                                      40, 41, 48, 49, 56, 57, 72, 74, 76, 78};
#define ID_COUNT (sizeof target_ids / sizeof *target_ids)

static void test_icr_targets(void) {
    for (size_t i = 0; i < ID_COUNT; i++) {
        uint32_t id = target_ids[i];
        uint64_t logical = TO(((id >> 4) << 16) | (1u << (id & 15))) | ICR_LOGICAL | INIT;
        for (size_t j = 0; j < ID_COUNT; j++) {
            uint32_t other = target_ids[j];
            CHECK_EQ(icr_targets(TO(id) | INIT, 0, other), i == j);
            CHECK_EQ(icr_targets(logical, 0, other), i == j);
            CHECK_EQ(icr_targets(ICR_SHORTHAND_OTHERS | INIT, id, other), i != j);
        }
        CHECK(icr_targets(TO(ICR_X2APIC_BROADCAST) | INIT, 0, id));
        CHECK(icr_targets(TO(ICR_X2APIC_BROADCAST) | ICR_LOGICAL | INIT, 0, id));
    }

    // The four E-cores share cluster 4, members 8, 10, 12 and 14.
    uint64_t e_cores = TO(0x00045500u) | ICR_LOGICAL | INIT;
    for (size_t j = 0; j < ID_COUNT; j++) {
        CHECK_EQ(icr_targets(e_cores, 0, target_ids[j]), target_ids[j] >= 72);
    }
    // The shorthand wins over the destination field, and IDs use all 32 bits.
    CHECK(!icr_targets(TO(8) | ICR_SHORTHAND_OTHERS | INIT, 8, 8));
    CHECK(!icr_targets(TO(0x108) | INIT, 0, 8));
    CHECK(icr_targets(TO(0x108) | INIT, 0, 0x108));
}

#define XAPIC_TO(id) ((uint32_t)(id) << ICR_XAPIC_DEST_SHIFT)

static void check_xapic(uint32_t high, uint32_t low, icr_kind_t kind, uint64_t icr) {
    uint64_t got = 0;
    CHECK(icr_from_xapic(high, low, &got));
    CHECK_EQ(got, icr);
    CHECK_EQ(icr_kind(got), kind);
}

static void test_icr_from_xapic(void) {
    // What Linux writes to start APIC ID 8: INIT, its de-assert, and a SIPI.
    check_xapic(XAPIC_TO(8), 0xC500, ICR_INIT, TO(8) | 0xC500);
    check_xapic(XAPIC_TO(8), 0x8500, ICR_INIT_DEASSERT, TO(8) | 0x8500);
    check_xapic(XAPIC_TO(8), 0x0699, ICR_SIPI, TO(8) | 0x0699);
    // EDK2 starts every AP at once, with whatever the high register holds.
    check_xapic(XAPIC_TO(3), 0xC4500, ICR_INIT, TO(3) | 0xC4500);
    CHECK(icr_targets(TO(3) | 0xC4500, 0, 8) && !icr_targets(TO(3) | 0xC4500, 0, 0));
    // Every other IPI stays one that isn't about starting.
    check_xapic(XAPIC_TO(8), 0x00FB, ICR_OTHER, TO(8) | 0x00FB);
    check_xapic(XAPIC_TO(8), 0x0400, ICR_OTHER, TO(8) | 0x0400);
    check_xapic(XAPIC_TO(8), 0x44500, ICR_OTHER, TO(8) | 0x44500);

    // 8 bits of ones name every processor, as 32 do in x2APIC mode.
    check_xapic(XAPIC_TO(0xFF), 0x4500, ICR_INIT, TO(ICR_X2APIC_BROADCAST) | 0x4500);
    check_xapic(XAPIC_TO(0xFE), 0x4500, ICR_INIT, TO(0xFE) | 0x4500);
    // Reserved bits, where x2APIC mode raises #GP, change nothing.
    check_xapic(XAPIC_TO(8) | 0x00FFFFFF, 0xFFF33500, ICR_INIT, TO(8) | 0x0500);

    // A logical destination names no APIC ID, unless the shorthand replaces it.
    uint64_t icr;
    CHECK(!icr_from_xapic(XAPIC_TO(1), 0x4D00, &icr));
    CHECK(!icr_from_xapic(XAPIC_TO(0xFF), 0x4E99, &icr));
    check_xapic(XAPIC_TO(1), 0xC4D00, ICR_INIT, TO(1) | 0xC4D00);
}

// A model of one sender and one target around the real startup_t. The search tries
// every order of their steps, so an IPI can land wherever the target can be.

typedef enum {
    GUEST,
    OTHER_EXIT,   // in VMX root for an exit that isn't about starting
    INIT_HANDLER,
    PARKING,      // decided to park, still in VMX root
    PARKED,       // VMX non-root, wait-for-SIPI
} place_t;

typedef struct {
    enum { OP_X2_INIT, OP_X2_SIPI, OP_HW_INIT, OP_HW_SIPI, OP_UNTRAP, OP_SETTLE, OP_END } kind;
    uint8_t vector;
} op_t;

// What a sender does, in order.
#define X2_INIT    {OP_X2_INIT, 0} // trapped, in either APIC mode: post, then the doorbell if asked for
#define X2_SIPI(v) {OP_X2_SIPI, v} // trapped: post, then a real SIPI if asked for
#define HW_INIT    {OP_HW_INIT, 0} // from an xAPIC sender the VMM doesn't trap
#define HW_SIPI(v) {OP_HW_SIPI, v}
#define UNTRAP     {OP_UNTRAP, 0}  // the VMM stops trapping xAPIC senders
#define SETTLE     {OP_SETTLE, 0}  // wait until the target has nothing left to do
#define END        {OP_END, 0}

typedef struct {
    startup_t startup;
    place_t place;
    uint32_t init_held;  // an INIT is pending
    uint32_t next;       // the sender's next op
    uint32_t send;       // the op's post is done, its IPI isn't
    uint32_t starts;
    uint32_t vector;     // of the last start
} world_t;

typedef struct {
    const op_t *script;
    world_t seen[4096];
    size_t seen_count;
    // Over every way the run can end.
    size_t ends;
    uint32_t min_starts, max_starts;
    bool always_running, never_running;
    bool one_vector;
    uint32_t vector;
} search_t;

static void deliver_init(world_t *w) {
    // Wait-for-SIPI blocks INIT, but the SDM doesn't say if it is dropped or held.
    // Held is the worse case, because it exits later.
    w->init_held = 1;
}

static void deliver_sipi(world_t *w, uint8_t vector) {
    if (w->place == PARKED) {
        startup_on_sipi_exit(&w->startup);
        w->place = OTHER_EXIT;
        w->starts++;
        w->vector = vector;
    }
}

// The target's step that isn't optional. False if it has none.
static bool target_step(world_t *w) {
    uint8_t vector = 0;
    switch (w->place) {
    case GUEST:
        if (!w->init_held) {
            return false;
        }
        w->init_held = 0;
        w->place = INIT_HANDLER;
        return true;
    case OTHER_EXIT:
        w->place = GUEST;
        return true;
    case INIT_HANDLER:
        switch (startup_on_init_exit(&w->startup, &vector)) {
        case STARTUP_WAIT:
            return false;
        case STARTUP_RESUME:
            w->place = GUEST;
            return true;
        case STARTUP_PARK:
            w->place = PARKING;
            return true;
        case STARTUP_START:
            w->place = GUEST;
            w->starts++;
            w->vector = vector;
            return true;
        }
        abort();
    case PARKING:
        w->place = PARKED;
        return true;
    case PARKED:
        return false;
    }
    abort();
}

static bool sender_step(const op_t *script, world_t *w) {
    op_t op = script[w->next];
    bool posted = w->send;
    switch (op.kind) {
    case OP_END:
        return false;
    case OP_SETTLE: {
        world_t probe = *w;
        if (target_step(&probe)) {
            return false;
        }
        break;
    }
    case OP_HW_INIT:
        deliver_init(w);
        break;
    case OP_HW_SIPI:
        deliver_sipi(w, op.vector);
        break;
    case OP_UNTRAP:
        startup_untrap(&w->startup);
        break;
    case OP_X2_INIT:
        if (!posted && startup_post_init(&w->startup)) {
            w->send = 1;
            return true;
        }
        if (posted) {
            deliver_init(w);
        }
        break;
    case OP_X2_SIPI:
        if (!posted && startup_post_sipi(&w->startup, op.vector)) {
            w->send = 1;
            return true;
        }
        if (posted) {
            deliver_sipi(w, op.vector);
        }
        break;
    }
    w->send = 0;
    w->next++;
    return true;
}

static void explore(search_t *s, world_t w) {
    for (size_t i = 0; i < s->seen_count; i++) {
        if (!memcmp(&s->seen[i], &w, sizeof w)) {
            return;
        }
    }
    if (s->seen_count == sizeof s->seen / sizeof *s->seen) {
        fprintf(stderr, "the search needs more room\n");
        abort();
    }
    s->seen[s->seen_count++] = w;

    world_t after_sender = w, after_target = w;
    bool sender = sender_step(s->script, &after_sender);
    bool target = target_step(&after_target);
    if (sender) {
        explore(s, after_sender);
    }
    if (target) {
        explore(s, after_target);
    }
    if (w.place == GUEST) { // an exit the guest causes at any time, such as CPUID
        world_t exits = w;
        exits.place = OTHER_EXIT;
        explore(s, exits);
    }
    if (sender || target) {
        return;
    }

    bool running = w.place == GUEST;
    if (s->ends++ == 0) {
        s->min_starts = s->max_starts = w.starts;
        s->vector = w.vector;
        s->one_vector = s->always_running = s->never_running = true;
    }
    s->min_starts = w.starts < s->min_starts ? w.starts : s->min_starts;
    s->max_starts = w.starts > s->max_starts ? w.starts : s->max_starts;
    s->one_vector &= w.vector == s->vector;
    s->always_running &= running;
    s->never_running &= !running;
}

static search_t search;

static void run(const op_t *script, bool probe) {
    memset(&search, 0, sizeof search);
    search.script = script;
    world_t w;
    memset(&w, 0, sizeof w); // padding too: explore() compares bytes
    if (probe) {
        startup_expect_probe(&w.startup);
        w.place = OTHER_EXIT;
        w.init_held = 1;
    }
    explore(&search, w);
    CHECK(search.ends > 0);
}

// Every ending runs, last started at `vector`, after min to max starts.
#define CHECK_STARTED(want_vector, min, max)     \
    do {                                         \
        CHECK(search.always_running);            \
        CHECK(search.one_vector);                \
        CHECK_EQ(search.vector, want_vector);    \
        CHECK_EQ(search.min_starts, min);        \
        CHECK_EQ(search.max_starts, max);        \
    } while (0)

static void test_x2apic_never_loses_a_start(void) {
    // Linux: INIT, two SIPIs, no waiting in between.
    run((op_t[]){X2_INIT, X2_SIPI(0x96), X2_SIPI(0x96), END}, false);
    CHECK_STARTED(0x96, 1, 1);
    // The SDM's sequence with one SIPI is enough too, and vector 0 is a page.
    run((op_t[]){X2_INIT, X2_SIPI(0), END}, false);
    CHECK_STARTED(0, 1, 1);
    // Only the first SIPI counts, before or after the target took it.
    run((op_t[]){X2_INIT, X2_SIPI(1), X2_SIPI(2), END}, false);
    CHECK_STARTED(1, 1, 1);
    run((op_t[]){X2_INIT, X2_SIPI(1), SETTLE, X2_SIPI(2), END}, false);
    CHECK_STARTED(1, 1, 1);
}

static void test_restart(void) {
    // A second sequence that starts while the target still handles the first, so
    // the target may run the first vector on the way.
    run((op_t[]){X2_INIT, X2_SIPI(1), X2_SIPI(1), X2_INIT, X2_SIPI(2), X2_SIPI(2), END}, false);
    CHECK_STARTED(2, 1, 2);
    // Three in a row, as CPU hotplug does, with doorbells left over.
    run((op_t[]){X2_INIT, X2_SIPI(1), X2_INIT, X2_INIT, X2_SIPI(2), SETTLE, X2_INIT, X2_SIPI(3), END}, false);
    CHECK_STARTED(3, 2, 3);
}

static void test_init_alone_stops_the_processor(void) {
    // Linux parks the other processors this way before a kexec.
    run((op_t[]){X2_INIT, X2_SIPI(1), X2_SIPI(1), SETTLE, X2_INIT, END}, false);
    CHECK(search.never_running);
    // And a SIPI alone does nothing.
    run((op_t[]){X2_SIPI(1), X2_SIPI(1), END}, false);
    CHECK_STARTED(0, 0, 0);
}

static void test_after_xapic_firmware(void) {
    // The firmware started the processor over xAPIC, and the OS starts it again
    // over x2APIC.
    run((op_t[]){HW_INIT, SETTLE, HW_SIPI(0x87), SETTLE, X2_INIT, X2_SIPI(0x96), X2_SIPI(0x96), END}, false);
    CHECK_STARTED(0x96, 2, 2);
    // The firmware left it in wait-for-SIPI. That state blocks the doorbell, so
    // the SIPI has to be a real one.
    run((op_t[]){HW_INIT, SETTLE, X2_INIT, X2_SIPI(0x96), X2_SIPI(0x96), END}, false);
    CHECK_STARTED(0x96, 1, 1);
    // And the OS can restart it later.
    run((op_t[]){HW_INIT, SETTLE, X2_INIT, X2_SIPI(1), SETTLE, X2_INIT, X2_SIPI(2), X2_SIPI(2), END}, false);
    CHECK_STARTED(2, 2, 2);
}

static void test_probe(void) {
    // The VMM's own INIT leaves no trace, whoever starts the processor next.
    run((op_t[]){SETTLE, END}, true);
    CHECK_STARTED(0, 0, 0);
    run((op_t[]){SETTLE, HW_INIT, SETTLE, HW_SIPI(0x87), END}, true);
    CHECK_STARTED(0x87, 1, 1);
    run((op_t[]){X2_INIT, X2_SIPI(0x96), X2_SIPI(0x96), END}, true);
    CHECK_STARTED(0x96, 1, 1);
}

static void test_untrap(void) {
    // Trapped firmware started the processor, and the OS starts it again untrapped.
    run((op_t[]){X2_INIT, X2_SIPI(0x87), SETTLE, UNTRAP, HW_INIT, SETTLE, HW_SIPI(0x96), END}, false);
    CHECK_STARTED(0x96, 2, 2);
    // Between INIT and SIPI, and between the SIPI and the processor taking it.
    run((op_t[]){X2_INIT, UNTRAP, SETTLE, HW_SIPI(0x96), END}, false);
    CHECK_STARTED(0x96, 1, 1);
    run((op_t[]){X2_INIT, X2_SIPI(1), UNTRAP, SETTLE, HW_INIT, SETTLE, HW_SIPI(2), END}, false);
    CHECK_STARTED(2, 2, 2);
    // A processor nobody started yet, with and without the probe pending.
    run((op_t[]){UNTRAP, SETTLE, HW_INIT, SETTLE, HW_SIPI(0x87), END}, true);
    CHECK_STARTED(0x87, 1, 1);
    run((op_t[]){UNTRAP, HW_INIT, SETTLE, HW_SIPI(0x87), END}, false);
    CHECK_STARTED(0x87, 1, 1);
    // One the firmware left in wait-for-SIPI.
    run((op_t[]){HW_INIT, SETTLE, UNTRAP, HW_SIPI(0x87), END}, false);
    CHECK_STARTED(0x87, 1, 1);
}

static void test_model_shows_the_race(void) {
    // Over xAPIC, untrapped, with Linux's timing, some orders lose both SIPIs.
    // The trap fixes that bug, so the model has to be able to show it.
    run((op_t[]){HW_INIT, HW_SIPI(0x96), HW_SIPI(0x96), END}, false);
    CHECK(!search.always_running);
    CHECK_EQ(search.min_starts, 0);
    CHECK_EQ(search.max_starts, 1);
}

int main(void) {
    test_icr_kind();
    test_icr_targets();
    test_icr_from_xapic();
    test_x2apic_never_loses_a_start();
    test_restart();
    test_init_alone_stops_the_processor();
    test_after_xapic_firmware();
    test_probe();
    test_untrap();
    test_model_shows_the_race();
    return test_result();
}
