#include <stdint.h>
#include "panic.h"
#include "console.h"
#include "serial.h"

[[noreturn]] void panic(const char *msg) {
    __asm__ volatile("cli" : : : "memory", "cc");

    console_lock();
    puts("\n[panic] ");
    puts(msg);
    puts("\n");

    kv("[panic] return address ", (uint64_t)__builtin_return_address(0));
    puts("[panic] halting\n");
    console_release(); // the other CPUs keep running their guests and printing

    halt_forever();
}
