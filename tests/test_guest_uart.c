#include <string.h>
#include "guest/uart.h"
#include "test.h"

static char     last[UART_LINE_MAX + 1];
static uint32_t lines;

static void emit(const char *line) {
    strcpy(last, line);
    lines++;
}

static void send(uart_t *uart, const char *text) {
    for (; *text; text++) {
        uart_write(uart, 0, (uint8_t)*text);
    }
}

static void test_lines(void) {
    uart_t uart;
    uart_reset(&uart, emit);
    lines = 0;
    send(&uart, "[    0.000000] Linux");
    CHECK_EQ(lines, 0);
    send(&uart, "\r\n");
    CHECK_EQ(lines, 1);
    CHECK(strcmp(last, "[    0.000000] Linux") == 0);
    send(&uart, "\n");
    CHECK_EQ(lines, 2);
    CHECK(strcmp(last, "") == 0);

    for (uint32_t i = 0; i < UART_LINE_MAX + 1; i++) {
        uart_write(&uart, 0, 'x');
    }
    CHECK_EQ(lines, 3);
    CHECK_EQ(strlen(last), UART_LINE_MAX);
    send(&uart, "\n");
    CHECK(strcmp(last, "x") == 0);
}

// What Linux's 8250 driver tests before it calls the port a 16550A.
static void test_probe(void) {
    uart_t uart;
    uart_reset(&uart, emit);
    lines = 0;
    uart_write(&uart, 1, 0xFF);
    CHECK_EQ(uart_read(&uart, 1), 0x0F);
    uart_write(&uart, 1, 0);
    CHECK_EQ(uart_read(&uart, 1), 0);
    uart_write(&uart, 7, 0xA5);
    CHECK_EQ(uart_read(&uart, 7), 0xA5);
    CHECK_EQ(uart_read(&uart, 2) & 0xC0, 0);
    uart_write(&uart, 2, 1);
    CHECK_EQ(uart_read(&uart, 2) & 0xC0, 0xC0);
    CHECK_EQ(uart_read(&uart, 5), 0x60); // ready to send, nothing received

    uart_write(&uart, 3, 0x80); // the divisor hides the first two registers
    uart_write(&uart, 0, 'A');
    uart_write(&uart, 1, 0x12);
    CHECK_EQ(uart_read(&uart, 0), 'A');
    CHECK_EQ(uart_read(&uart, 1), 0x12);
    uart_write(&uart, 3, 0x03);
    CHECK_EQ(uart_read(&uart, 3), 0x03);
    CHECK_EQ(uart_read(&uart, 0), 0);
    CHECK_EQ(uart_read(&uart, 1), 0);
    send(&uart, "\n");
    CHECK(strcmp(last, "") == 0);
}

// Reading IIR ends the interrupt that says the transmitter is empty.
static void test_transmit_interrupt(void) {
    uart_t uart;
    uart_reset(&uart, emit);
    CHECK_EQ(uart_read(&uart, 2) & 0x0F, 0x01);
    uart_write(&uart, 1, 0x02);
    CHECK_EQ(uart_read(&uart, 2) & 0x0F, 0x02);
    CHECK_EQ(uart_read(&uart, 2) & 0x0F, 0x01);
    uart_write(&uart, 0, 'a');
    CHECK_EQ(uart_read(&uart, 2) & 0x0F, 0x02);
}

int main(void) {
    test_lines();
    test_probe();
    test_transmit_interrupt();
    return test_result();
}
