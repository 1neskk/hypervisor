#include "log/hvlog.h"

static volatile hvlog_header_t *ring;
static volatile uint8_t *ring_data;
static uint64_t ring_mask;

kstatus_t hvlog_attach(void *base, uint64_t size) {
    if (!base) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    volatile hvlog_header_t *header = base;
    uint64_t data_size = header->data_size;
    if (header->magic != HVLOG_MAGIC || data_size == 0 || (data_size & (data_size - 1))
        || size < HVLOG_DATA_OFFSET || data_size > size - HVLOG_DATA_OFFSET) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    ring_data = (volatile uint8_t *)base + HVLOG_DATA_OFFSET;
    ring_mask = data_size - 1;
    ring = header;
    return KSTATUS_SUCCESS;
}

bool hvlog_attached(void) {
    return ring != NULL;
}

void hvlog_putc(char c) {
    volatile hvlog_header_t *header = ring;
    if (!header || c == '\r') {
        return;
    }

    uint64_t head = header->head;
    ring_data[head & ring_mask] = (uint8_t)c;
    __atomic_store_n(&header->head, head + 1, __ATOMIC_RELEASE);
}

void hvlog_write(const char *s) {
    if (!s) {
        return;
    }
    while (*s) {
        hvlog_putc(*s++);
    }
}
