#ifndef SERIAL_H
#define SERIAL_H

#include <stdint.h>
#include "log/hvlog.h"

#define COM1 0x3F8

// Offsets 0 and 1 select different registers depending on LCR.DLAB.
#define UART_THR 0  // Transmitter Holding Register (write, DLAB = 0)
#define UART_DLL 0  // Divisor Latch, low byte (DLAB = 1)
#define UART_IER 1  // Interrupt Enable Register (DLAB = 0)
#define UART_DLM 1  // Divisor Latch, high byte (DLAB = 1)
#define UART_FCR 2  // FIFO Control Register (write only; reads go to IIR)
#define UART_LCR 3  // Line Control Register
#define UART_MCR 4  // Modem Control Register
#define UART_LSR 5  // Line Status Register

#define UART_LCR_WLS_8 0x03  // 8N1 (8 bits, no parity, 1 stop bit) and clears DLAB
#define UART_LCR_DLAB  0x80  // Divisor Latch Access Bit

#define UART_FCR_FIFO_ENABLE     0x01  // enable both 16-byte FIFOs
#define UART_FCR_RCVR_RESET      0x02  // empty the receive FIFO
#define UART_FCR_XMIT_RESET      0x04  // empty the transmit FIFO
#define UART_FCR_RCVR_TRIGGER_14 0xC0  // receive interrupt at 14 bytes

#define UART_MCR_DTR 0x01  // Data Terminal Ready
#define UART_MCR_RTS 0x02  // Request To Send

#define UART_LSR_THRE 0x20  // Transmitter Holding Register Empty

#define UART_CLOCK_HZ 1843200
#define UART_BAUD     115200
#define UART_DIVISOR  (UART_CLOCK_HZ / (16 * UART_BAUD))
_Static_assert(UART_DIVISOR * 16 * UART_BAUD == UART_CLOCK_HZ, "the baud rate must divide the UART clock exactly");
_Static_assert(UART_DIVISOR >= 1 && UART_DIVISOR <= 0xFFFF, "the divisor latch is 16 bits");

static inline void outb(uint16_t port, uint8_t v) {
    __asm__ volatile ("outb %0, %1" : : "a"(v), "Nd"(port) : "memory", "cc");
}

static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port) : "memory", "cc");
    return v;
}

static inline void uart_init(void) {
    outb(COM1 + UART_IER, 0); // Disable interrupts (this assumes DLAB is 0)

    outb(COM1 + UART_LCR, UART_LCR_DLAB); // Enable DLAB
    outb(COM1 + UART_DLL, (uint8_t)(UART_DIVISOR & 0xFF));
    outb(COM1 + UART_DLM, (uint8_t)(UART_DIVISOR >> 8));

    // Writing LCR with DLAB clear also gives offsets 0 and 1 back to THR and IER.
    outb(COM1 + UART_LCR, UART_LCR_WLS_8);

    outb(COM1 + UART_FCR, UART_FCR_FIFO_ENABLE | UART_FCR_RCVR_RESET | UART_FCR_XMIT_RESET |
                          UART_FCR_RCVR_TRIGGER_14);

    outb(COM1 + UART_MCR, UART_MCR_DTR | UART_MCR_RTS);
}

static inline void putc(char c) {
    hvlog_putc(c);
    while (!(inb(COM1 + UART_LSR) & UART_LSR_THRE)) __builtin_ia32_pause();
    outb(COM1 + UART_THR, c);
}

static inline void puts(const char *s) {
    if (!s)
        return;

    while (*s != '\0') {
        if (*s == '\n')
            putc('\r');
        putc(*s++);
    }
}

static inline void puthex(uint64_t v) {
    puts("0x");
    for (int i = 60; i >= 0; i -= 4)
        putc("0123456789ABCDEF"[(v >> i) & 0xF]);
}

static inline void puthex_byte(uint8_t v) {
    putc("0123456789ABCDEF"[v >> 4]);
    putc("0123456789ABCDEF"[v & 0xF]);
}

static inline void putdec(uint64_t v) {
    char digits[20];
    int n = 0;
    do {
        digits[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        putc(digits[--n]);
}

static inline void kv(const char *k, uint64_t v) {
    puts(k);
    puthex(v);
    puts("\n");
}

#endif // SERIAL_H
