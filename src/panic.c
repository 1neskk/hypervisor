#include <stdint.h>
#include "panic.h"
#include "serial.h"

[[noreturn]] void panic(const char *msg) {
    __asm__ volatile("cli" : : : "memory", "cc");

    puts("\n[panic] ");
    puts(msg);
    puts("\n");

    kv("[panic] return address ", (uint64_t)__builtin_return_address(0));
    puts("[panic] halting\n");

    halt_forever();
}
