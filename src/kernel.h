#ifndef KERNEL_H
#define KERNEL_H
#include <stdint.h>
#include <stdbool.h>
#include "status.h"
#include "boot_info.h"

typedef struct __attribute__((packed)) __attribute__((aligned(8))) {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_mid;
    uint8_t access_byte;
    uint8_t flags_limit_high;
    uint8_t base_high;
} gdt_entry_t;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} gdt_ptr_t;

typedef struct __attribute__((packed)) __attribute__((aligned(8))) {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} tss64_t;

typedef struct __attribute__((packed)) __attribute__((aligned(8))) {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_mid;
    uint8_t access_byte;
    uint8_t flags_limit_high;
    uint8_t base_high;
    uint32_t base_upper;
    uint32_t reserved; 
} tss_desc_t;

typedef struct __attribute__((packed)) __attribute__((aligned(8))) {
    gdt_entry_t seg[3];
    tss_desc_t tss;
} gdt_t;

// Segment selector fields. SDM Vol. 3A, "Segment Selectors".
#define SELECTOR_RPL_MASK   0x0003u
#define SELECTOR_TI         0x0004u // 1: the selector indexes the LDT
#define SELECTOR_INDEX_MASK 0xFFF8u // the descriptor's byte offset in its table

// gdt_entry_t.flags_limit_high: limit bits 19:16 in its low nibble, the AVL,
// L, D/B and G flags in its high one. With G set, the limit counts 4 KiB
// units. SDM Vol. 3A, "Segment Descriptors".
#define DESC_LIMIT_HIGH_MASK   0x0Fu
#define DESC_LIMIT_HIGH_SHIFT  16
#define DESC_FLAGS_MASK        0xF0u
#define DESC_FLAG_G            0x80u
#define DESC_PAGE_LIMIT_SHIFT  12
#define DESC_PAGE_LIMIT_LOW    0xFFFu

// A segment limit as a segment register holds it, against its G bit: bits
// 11:0 all 1 unless G is 0, and bits 31:20 all 0 unless G is 1. The limit of
// GDTR and IDTR has 16 bits. SDM Vol. 3C, "Checks on Guest Segment Registers"
// and "Checks on Guest Descriptor-Table Registers".
#define SEGMENT_LIMIT_PAGE_BITS    0x00000FFFu
#define SEGMENT_LIMIT_HIGH_BITS    0xFFF00000u
#define DESCRIPTOR_TABLE_LIMIT_MAX 0xFFFFu

#define GDT_KERNEL_CODE_SELECTOR 0x08
#define GDT_KERNEL_DATA_SELECTOR 0x10
#define GDT_TSS_SELECTOR         0x18

extern void reload_gdt(gdt_ptr_t *gdt_ptr, uint16_t code_selector, uint16_t data_selector);
extern bool check_long_mode(void);
extern void load_tss(uint16_t tss_selector);

kstatus_t kernel_init(boot_info_t *boot_info, uint64_t rsp, uint64_t cr3);

kstatus_t kernel_init_ap(void);
kstatus_t write_tss(tss_desc_t* tss_desc, uint64_t tss_addr);

#endif // KERNEL_H
