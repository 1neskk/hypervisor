#ifndef SANITIZER_H
#define SANITIZER_H

#include <stdint.h>
#include "serial.h"

static inline __attribute__((noreturn)) void san_halt(void) {
    for (;;) __asm__ volatile("cli; hlt");
}

static inline void san_putu(uint64_t v) {
    char buf[21];
    int i = sizeof(buf) - 1;
    buf[i] = '\0';
    do {
        buf[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    puts(&buf[i]);
}

static inline void san_puti(int64_t v) {
    if (v < 0) {
        puts("-");
        san_putu(-(uint64_t)v);
    } else {
        san_putu((uint64_t)v);
    }
}

#endif // SANITIZER_H
