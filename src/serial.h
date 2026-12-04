#ifndef SERIAL_H
#define SERIAL_H

#include <stdint.h>

static inline void outb(uint16_t port, uint8_t v) {
    __asm__ volatile ("outb %0, %1" : : "a"(v), "Nd"(port));
}

static inline void puts(const char *s) {
    while (*s) {
        outb(0x3F8, *s++);
    }
}

static inline void puthex(uint64_t v) {
    puts("0x");
    for (int i = 60; i >= 0; i -= 4)
        outb(0x3F8, "0123456789ABCDEF"[(v >> i) & 0xF]);
}

static inline void kv(const char* k, uint64_t v) {
    puts(k);
    puthex(v);
    puts("\n");
}

#endif // SERIAL_H
