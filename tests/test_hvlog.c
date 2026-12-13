#include <stdlib.h>
#include <string.h>
#include "log/hvlog.h"
#include "test.h"

#define DATA_SIZE 64u
#define TOTAL     (HVLOG_DATA_OFFSET + DATA_SIZE)

// What the loader writes before the kernel runs.
static void make_ring(uint8_t *buf, uint64_t head, uint64_t boot_start) {
    memset(buf, 0, TOTAL);
    hvlog_header_t *h = (hvlog_header_t *)buf;
    h->data_size = DATA_SIZE;
    h->head = head;
    h->boot_id = 0x1234;
    h->boot_start = boot_start;
    h->magic = HVLOG_MAGIC;
}

// Stream bytes [from, to) read back the way hvlog_tail.py does.
static void read_stream(const uint8_t *buf, uint64_t from, uint64_t to, char *out) {
    const uint8_t *data = buf + HVLOG_DATA_OFFSET;
    for (uint64_t n = from; n < to; n++) {
        *out++ = (char)data[n % DATA_SIZE];
    }
    *out = '\0';
}

static void test_rejects_bad_rings(uint8_t *buf) {
    make_ring(buf, 0, 0);
    ((hvlog_header_t *)buf)->magic ^= 1;
    CHECK_EQ(hvlog_attach(buf, TOTAL), KSTATUS_INVALID_ARGUMENT);

    make_ring(buf, 0, 0);
    ((hvlog_header_t *)buf)->data_size = 48; // not a power of two
    CHECK_EQ(hvlog_attach(buf, TOTAL), KSTATUS_INVALID_ARGUMENT);

    make_ring(buf, 0, 0);
    CHECK_EQ(hvlog_attach(buf, TOTAL - 1), KSTATUS_INVALID_ARGUMENT); // data past the end
    CHECK_EQ(hvlog_attach(buf, HVLOG_DATA_OFFSET - 1), KSTATUS_INVALID_ARGUMENT);
    CHECK_EQ(hvlog_attach(NULL, TOTAL), KSTATUS_INVALID_ARGUMENT);
    CHECK(!hvlog_attached());

    hvlog_putc('x'); // detached: must be a no-op, not a crash
}

static void test_appends_and_drops_cr(uint8_t *buf) {
    make_ring(buf, 0, 0);
    CHECK_EQ(hvlog_attach(buf, TOTAL), KSTATUS_SUCCESS);
    CHECK(hvlog_attached());

    hvlog_write("hello\r\n");
    hvlog_write(NULL);

    const hvlog_header_t *h = (const hvlog_header_t *)buf;
    CHECK_EQ(h->head, 6);
    char out[DATA_SIZE + 1];
    read_stream(buf, 0, h->head, out);
    CHECK(strcmp(out, "hello\n") == 0);
    CHECK_EQ(h->magic, HVLOG_MAGIC);
    CHECK_EQ(h->boot_id, 0x1234); // the kernel never rewrites the loader's fields
}

// The loader kept the previous run (head 100) and this boot starts there; the
// kernel continues the stream across the wrap instead of starting over.
static void test_continues_existing_stream(uint8_t *buf) {
    make_ring(buf, 100, 100);
    CHECK_EQ(hvlog_attach(buf, TOTAL), KSTATUS_SUCCESS);

    const char *line = "0123456789abcdefghijklmnopqrstuvwxyz\n"; // 37 bytes, wraps at 128
    hvlog_write(line);

    const hvlog_header_t *h = (const hvlog_header_t *)buf;
    CHECK_EQ(h->head, 100 + strlen(line));
    CHECK_EQ(h->boot_start, 100);
    char out[DATA_SIZE + 1];
    read_stream(buf, h->boot_start, h->head, out);
    CHECK(strcmp(out, line) == 0);
}

int main(void) {
    uint8_t *buf = malloc(TOTAL);
    CHECK(buf != NULL);
    if (!buf) {
        return test_result();
    }

    test_rejects_bad_rings(buf);
    test_appends_and_drops_cr(buf);
    test_continues_existing_stream(buf);

    free(buf);
    return test_result();
}
