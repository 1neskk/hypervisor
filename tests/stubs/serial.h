#ifndef SERIAL_H
#define SERIAL_H

// Stands in for src/serial.h, whose port I/O faults in a host process.

#include <stdint.h>

#define puts stub_puts // GCC knows another puts()
static inline void puts(const char *s) {}
static inline void puthex(uint64_t v) {}
static inline void putdec(uint64_t v) {}
static inline void kv(const char *k, uint64_t v) {}

#endif // SERIAL_H
