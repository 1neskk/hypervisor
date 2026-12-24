#ifndef GUEST_UART_H
#define GUEST_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Guest 1's COM1, a 16550 that only sends. Touches no hardware.

#define UART_LINE_MAX 200u

// Collects what a guest sends. Each line goes out through `emit`, so it doesn't mix
// with the VMM's own.
typedef struct {
    void   (*emit)(const char *text); // without the line's end
    uint32_t length;
    char     text[UART_LINE_MAX + 1];
} uart_line_t;

void uart_line_add(uart_line_t *line, uint8_t byte);

typedef struct {
    uint8_t  ier, lcr, mcr, scratch;
    uint8_t  divisor[2];
    bool     fifo;
    bool     thr_empty; // an interrupt for it is due, which only a poll sees
    uart_line_t line;
} uart_t;

void uart_reset(uart_t *uart, void (*emit)(const char *text));

// reg is the port's offset from the first, 0 to 7.
uint8_t uart_read(uart_t *uart, uint32_t reg);
void uart_write(uart_t *uart, uint32_t reg, uint8_t value);

#endif // GUEST_UART_H
