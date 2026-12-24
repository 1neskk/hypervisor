#include "guest/uart.h"

// TI PC16550D datasheet, "Registers". The names follow src/serial.h, whose
// inline port I/O this can't include in a host test.
enum {
    REG_THR, // or the divisor's low byte
    REG_IER, // or its high byte
    REG_IIR, // FCR when written
    REG_LCR,
    REG_MCR,
    REG_LSR,
    REG_MSR,
    REG_SCRATCH,
};

#define IER_MASK      0x0Fu
#define IER_THR_EMPTY 0x02u
#define IIR_NONE      0x01u
#define IIR_THR_EMPTY 0x02u
#define IIR_FIFO      0xC0u
#define FCR_ENABLE    0x01u
#define LCR_DLAB      0x80u
#define MCR_MASK      0x1Fu
#define LSR_IDLE      0x60u // nothing left to send
#define MSR_CONNECTED 0xB0u // DCD, DSR and CTS

void uart_reset(uart_t *uart, void (*emit)(const char *text)) {
    *uart = (uart_t){.line.emit = emit, .thr_empty = true};
}

static void flush(uart_line_t *line) {
    line->text[line->length] = '\0';
    line->length = 0;
    line->emit(line->text);
}

void uart_line_add(uart_line_t *line, uint8_t byte) {
    if (byte == '\n') {
        flush(line);
        return;
    }
    if (byte == '\r' || byte == '\0') {
        return;
    }
    line->text[line->length++] = (char)byte;
    if (line->length == UART_LINE_MAX) {
        flush(line);
    }
}

uint8_t uart_read(uart_t *uart, uint32_t reg) {
    bool divisor = uart->lcr & LCR_DLAB;
    switch (reg) {
    case REG_THR: // nothing is ever received
        return divisor ? uart->divisor[0] : 0;
    case REG_IER:
        return divisor ? uart->divisor[1] : uart->ier;
    case REG_IIR: {
        uint8_t fifo = uart->fifo ? IIR_FIFO : 0;
        if (uart->thr_empty && (uart->ier & IER_THR_EMPTY)) {
            uart->thr_empty = false;
            return fifo | IIR_THR_EMPTY;
        }
        return fifo | IIR_NONE;
    }
    case REG_LCR:
        return uart->lcr;
    case REG_MCR:
        return uart->mcr;
    case REG_LSR:
        return LSR_IDLE;
    case REG_MSR:
        return MSR_CONNECTED;
    default:
        return uart->scratch;
    }
}

void uart_write(uart_t *uart, uint32_t reg, uint8_t value) {
    bool divisor = uart->lcr & LCR_DLAB;
    switch (reg) {
    case REG_THR:
        if (divisor) {
            uart->divisor[0] = value;
        } else {
            uart_line_add(&uart->line, value);
            uart->thr_empty = true;
        }
        break;
    case REG_IER:
        if (divisor) {
            uart->divisor[1] = value;
        } else {
            uart->ier = value & IER_MASK;
            uart->thr_empty = true;
        }
        break;
    case REG_IIR:
        uart->fifo = value & FCR_ENABLE;
        break;
    case REG_LCR:
        uart->lcr = value;
        break;
    case REG_MCR:
        uart->mcr = value & MCR_MASK;
        break;
    case REG_SCRATCH:
        uart->scratch = value;
        break;
    }
}
