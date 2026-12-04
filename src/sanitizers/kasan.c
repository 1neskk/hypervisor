#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sanitizer.h"

#define KASAN_SHADOW_SHIFT   3
#define KASAN_GRANULE_SIZE   (1ul << KASAN_SHADOW_SHIFT)
#define KASAN_GRANULE_MASK   (KASAN_GRANULE_SIZE - 1)
#define KASAN_MAX_IMAGE_SIZE (4ul << 20) // anything past this is not tracked

#define KASAN_GLOBAL_REDZONE 0xF9

#define KASAN_MAX_GLOBAL_ARRAYS 64

#define RET_IP ((uintptr_t)__builtin_return_address(0))

// Global descriptor emitted by GCC and Clang (ASan ABI v8).
struct kasan_source_location {
    const char *filename;
    int line;
    int column;
};

struct kasan_global {
    uintptr_t beg;
    size_t size;
    size_t size_with_redzone;
    const char *name;
    const char *module_name;
    uintptr_t has_dynamic_init;
    const struct kasan_source_location *location;
    uintptr_t odr_indicator;
};

extern char __kernel_start[], __kernel_end[];

static int8_t shadow[KASAN_MAX_IMAGE_SIZE >> KASAN_SHADOW_SHIFT] __attribute__((aligned(4096)));

// Registered descriptor arrays, kept to name the global in reports.
static struct {
    const struct kasan_global *globals;
    size_t count;
} global_arrays[KASAN_MAX_GLOBAL_ARRAYS];
static size_t global_array_count;

static uintptr_t tracked_start(void) {
    return (uintptr_t)__kernel_start;
}

static uintptr_t tracked_end(void) {
    uintptr_t end = (uintptr_t)__kernel_end;
    uintptr_t max = tracked_start() + KASAN_MAX_IMAGE_SIZE;
    return end < max ? end : max;
}

static bool is_tracked(uintptr_t addr) {
    return addr >= tracked_start() && addr < tracked_end();
}

static int8_t *shadow_of(uintptr_t addr) {
    return &shadow[(addr - tracked_start()) >> KASAN_SHADOW_SHIFT];
}

// addr and size must be granule aligned.
static void poison(uintptr_t addr, size_t size, uint8_t value) {
    for (uintptr_t p = addr; p < addr + size; p += KASAN_GRANULE_SIZE) {
        if (is_tracked(p))
            *shadow_of(p) = (int8_t)value;
    }
}

// addr must be granule aligned.
static void unpoison(uintptr_t addr, size_t size) {
    size_t full = size & ~KASAN_GRANULE_MASK;
    poison(addr, full, 0);
    if (size & KASAN_GRANULE_MASK && is_tracked(addr + full))
        *shadow_of(addr + full) = (int8_t)(size & KASAN_GRANULE_MASK);
}

// First inaccessible byte of [addr, addr + size), or 0 if it is all accessible.
static uintptr_t first_bad_byte(uintptr_t addr, size_t size) {
    uintptr_t end = addr + size;
    if (end < addr)
        end = UINTPTR_MAX;

    uintptr_t start = addr > tracked_start() ? addr : tracked_start();
    if (end > tracked_end())
        end = tracked_end();

    for (uintptr_t p = start; p < end; p = (p & ~KASAN_GRANULE_MASK) + KASAN_GRANULE_SIZE) {
        int8_t s = *shadow_of(p);
        if (s == 0)
            continue;
        if (s < 0 || (int8_t)(p & KASAN_GRANULE_MASK) >= s)
            return p;
        uintptr_t limit = (p & ~KASAN_GRANULE_MASK) + (uintptr_t)s;
        if (end > limit)
            return limit;
    }
    return 0;
}

static const char *bug_type(uintptr_t bad) {
    int8_t s = *shadow_of(bad);
    // A partially accessible granule: the redzone kind is in the next one.
    if (s > 0 && is_tracked(bad + KASAN_GRANULE_SIZE))
        s = *shadow_of(bad + KASAN_GRANULE_SIZE);

    switch ((uint8_t)s) {
    case KASAN_GLOBAL_REDZONE:
        return "global-buffer-overflow";
    default:
        return "unknown-crash";
    }
}

static void describe_global(uintptr_t bad) {
    for (size_t a = 0; a < global_array_count; a++) {
        for (size_t i = 0; i < global_arrays[a].count; i++) {
            const struct kasan_global *g = &global_arrays[a].globals[i];
            if (bad < g->beg || bad >= g->beg + g->size_with_redzone)
                continue;

            puts("[kasan] address is ");
            if (bad >= g->beg + g->size) {
                san_putu(bad - (g->beg + g->size));
                puts(" bytes after");
            } else {
                san_putu(bad - g->beg);
                puts(" bytes inside");
            }
            puts(" global '");
            puts(g->name);
            puts("' of size ");
            san_putu(g->size);
            if (g->location && g->location->filename) {
                puts(" defined at ");
                puts(g->location->filename);
                puts(":");
                san_puti(g->location->line);
            } else if (g->module_name) {
                puts(" in ");
                puts(g->module_name);
            }
            puts("\n");
            return;
        }
    }
}

static __attribute__((noreturn)) void report(uintptr_t addr, size_t size, bool is_write,
                                             uintptr_t bad, uintptr_t ip) {
    puts("[kasan] ");
    puts(bug_type(bad));
    puts(" on address ");
    puthex(bad);
    puts("\n[kasan] ");
    puts(is_write ? "write" : "read");
    puts(" of size ");
    san_putu(size);
    puts(" at ");
    puthex(addr);
    puts(", ip ");
    puthex(ip);
    puts("\n");
    describe_global(bad);
    puts("[kasan] halting\n");
    san_halt();
}

static inline __attribute__((always_inline)) void check(uintptr_t addr, size_t size,
                                                        bool is_write, uintptr_t ip) {
    uintptr_t bad = first_bad_byte(addr, size);
    if (bad)
        report(addr, size, is_write, bad, ip);
}

#define DEFINE_ACCESS_CHECKS(size)                                              \
    void __asan_load##size##_noabort(uintptr_t addr) {                          \
        check(addr, size, false, RET_IP);                                       \
    }                                                                           \
    void __asan_store##size##_noabort(uintptr_t addr) {                         \
        check(addr, size, true, RET_IP);                                        \
    }

DEFINE_ACCESS_CHECKS(1)
DEFINE_ACCESS_CHECKS(2)
DEFINE_ACCESS_CHECKS(4)
DEFINE_ACCESS_CHECKS(8)
DEFINE_ACCESS_CHECKS(16)

void __asan_loadN_noabort(uintptr_t addr, size_t size) {
    check(addr, size, false, RET_IP);
}

void __asan_storeN_noabort(uintptr_t addr, size_t size) {
    check(addr, size, true, RET_IP);
}

// Called before noreturn calls to unpoison the stack; the stack is not tracked.
void __asan_handle_no_return(void) {}

void __asan_register_globals(const struct kasan_global *globals, size_t count) {
    static bool warned;
    if (!warned && (uintptr_t)__kernel_end > tracked_end()) {
        warned = true;
        puts("[kasan] kernel image is larger than KASAN_MAX_IMAGE_SIZE, its tail is not checked\n");
    }

    for (size_t i = 0; i < count; i++) {
        const struct kasan_global *g = &globals[i];
        if (g->beg & KASAN_GRANULE_MASK)
            continue; // compilers align instrumented globals; don't guess otherwise

        size_t aligned_size = (g->size + KASAN_GRANULE_MASK) & ~KASAN_GRANULE_MASK;
        unpoison(g->beg, g->size);
        poison(g->beg + aligned_size, g->size_with_redzone - aligned_size, KASAN_GLOBAL_REDZONE);
    }

    if (global_array_count < KASAN_MAX_GLOBAL_ARRAYS) {
        global_arrays[global_array_count].globals = globals;
        global_arrays[global_array_count].count = count;
        global_array_count++;
    }
}

// Only referenced by destructors, which link.ld discards.
void __asan_unregister_globals(const struct kasan_global *globals, size_t count) {
    (void)globals;
    (void)count;
}
