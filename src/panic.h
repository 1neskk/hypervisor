#ifndef PANIC_H
#define PANIC_H

[[noreturn]] static inline void halt_forever(void) {
    for (;;) {
        __asm__ volatile("cli; hlt" : : : "memory", "cc");
    }
}

// Reports an unrecoverable kernel error on serial and halts. Print any
// context (addresses, statuses) with kv() before calling it.
[[noreturn]] void panic(const char *msg);

#endif // PANIC_H
