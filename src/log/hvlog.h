#ifndef LOG_HVLOG_H
#define LOG_HVLOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "status.h"

#define HVLOG_MAGIC       0x003276474F4C5648ULL // "HVLOGv2\0"
#define HVLOG_DATA_OFFSET 0x1000

typedef struct {
    uint64_t magic;      // HVLOG_MAGIC; written last
    uint32_t data_size;  // bytes of text, a power of two
    uint32_t reserved;
    uint64_t head;       // bytes ever written; advanced after the bytes it covers
    uint64_t boot_id;    // new value every boot
    uint64_t boot_start; // head when this boot began; older bytes are the previous run
} hvlog_header_t;

_Static_assert(sizeof(hvlog_header_t) == 40, "hvlog_header_t size");
_Static_assert(offsetof(hvlog_header_t, head) == 16, "hvlog_header_t head offset");
_Static_assert(offsetof(hvlog_header_t, boot_start) == 32, "hvlog_header_t boot_start offset");

kstatus_t hvlog_attach(void *base, uint64_t size);
bool hvlog_attached(void);

void hvlog_putc(char c);
void hvlog_write(const char *s);

#endif // LOG_HVLOG_H
