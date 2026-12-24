#include "acpi/tables.h"

// Packed, because table entries such as the XSDT's have no alignment guarantee.
typedef struct __attribute__((packed)) {
    uint32_t value;
} unaligned_u32_t;

typedef struct __attribute__((packed)) {
    uint64_t value;
} unaligned_u64_t;

static bool signature_is(const char *have, const char *want, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (have[i] != want[i]) {
            return false;
        }
    }
    return true;
}

bool acpi_checksum_ok(const void *data, uint64_t len) {
    const uint8_t *bytes = data;
    uint8_t sum = 0;
    for (uint64_t i = 0; i < len; i++) {
        sum += bytes[i];
    }
    return sum == 0;
}

static kstatus_t check_rsdp(acpi_tables_t *tables, uint64_t rsdp_phys) {
    // An ACPI 1.0 RSDP is only 20 bytes, so read those first, and the rest only
    // once the revision says it exists.
    const acpi_rsdp_t *rsdp = tables->map(tables->map_ctx, rsdp_phys, ACPI_RSDP_V1_SIZE);
    if (!rsdp || !signature_is(rsdp->signature, ACPI_RSDP_SIGNATURE, sizeof rsdp->signature)) {
        return KSTATUS_MALFORMED;
    }
    if (!acpi_checksum_ok(rsdp, ACPI_RSDP_V1_SIZE)) {
        return KSTATUS_BAD_CHECKSUM;
    }

    tables->rsdp_phys = rsdp_phys;
    tables->rsdp_revision = rsdp->revision;
    for (size_t i = 0; i < sizeof rsdp->oem_id; i++) {
        tables->oem_id[i] = rsdp->oem_id[i];
    }
    tables->oem_id[sizeof rsdp->oem_id] = '\0';
    tables->root_phys = rsdp->rsdt_phys;
    tables->xsdt = false;

    if (rsdp->revision < ACPI_RSDP_REVISION_2) {
        return KSTATUS_SUCCESS;
    }

    rsdp = tables->map(tables->map_ctx, rsdp_phys, sizeof *rsdp);
    if (!rsdp || rsdp->length < sizeof *rsdp) {
        return KSTATUS_MALFORMED;
    }
    // The extended checksum covers whatever length the structure states.
    uint32_t length = rsdp->length;
    rsdp = tables->map(tables->map_ctx, rsdp_phys, length);
    if (!rsdp) {
        return KSTATUS_MALFORMED;
    }
    if (!acpi_checksum_ok(rsdp, length)) {
        return KSTATUS_BAD_CHECKSUM;
    }

    // An OS must use the XSDT when there is one.
    // ACPI 6.5, "Extended System Description Table (XSDT)"
    if (rsdp->xsdt_phys) {
        tables->root_phys = rsdp->xsdt_phys;
        tables->xsdt = true;
    }
    return KSTATUS_SUCCESS;
}

kstatus_t acpi_tables_init(acpi_tables_t *tables, uint64_t rsdp_phys, acpi_map_fn map, void *map_ctx) {
    if (!tables || !map || !rsdp_phys) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    *tables = (acpi_tables_t){.map = map, .map_ctx = map_ctx};

    kstatus_t status = check_rsdp(tables, rsdp_phys);
    if (kstatus_failed(status)) {
        return status;
    }
    if (!tables->root_phys) {
        return KSTATUS_MALFORMED;
    }

    status = acpi_table_map(tables, tables->root_phys, tables->xsdt ? ACPI_SIG_XSDT : ACPI_SIG_RSDT,
                            &tables->root);
    if (kstatus_failed(status)) {
        return status;
    }

    // A length that ends partway through an entry leaves that entry out.
    uint32_t entry_size = tables->xsdt ? ACPI_XSDT_ENTRY_SIZE : ACPI_RSDT_ENTRY_SIZE;
    tables->count = (tables->root->length - (uint32_t)sizeof(acpi_sdt_header_t)) / entry_size;
    return KSTATUS_SUCCESS;
}

uint64_t acpi_table_phys(const acpi_tables_t *tables, uint32_t index) {
    if (!tables || !tables->root || index >= tables->count) {
        return 0;
    }

    const uint8_t *entries = (const uint8_t *)tables->root + sizeof(acpi_sdt_header_t);
    if (tables->xsdt) {
        return ((const unaligned_u64_t *)(entries + (size_t)index * ACPI_XSDT_ENTRY_SIZE))->value;
    }
    return ((const unaligned_u32_t *)(entries + (size_t)index * ACPI_RSDT_ENTRY_SIZE))->value;
}

kstatus_t acpi_table_map(const acpi_tables_t *tables, uint64_t phys, const char *sig,
                         const acpi_sdt_header_t **table_out) {
    if (!tables || !tables->map || !table_out) {
        return KSTATUS_INVALID_ARGUMENT;
    }
    if (!phys) {
        return KSTATUS_MALFORMED;
    }

    // Map the header first, to learn the length.
    const acpi_sdt_header_t *table = tables->map(tables->map_ctx, phys, sizeof *table);
    if (!table) {
        return KSTATUS_MALFORMED;
    }
    if (sig && !signature_is(table->signature, sig, sizeof table->signature)) {
        return KSTATUS_MALFORMED;
    }

    uint32_t length = table->length;
    if (length < sizeof *table) {
        return KSTATUS_MALFORMED;
    }
    table = tables->map(tables->map_ctx, phys, length);
    if (!table) {
        return KSTATUS_MALFORMED;
    }
    if (!acpi_checksum_ok(table, length)) {
        return KSTATUS_BAD_CHECKSUM;
    }

    *table_out = table;
    return KSTATUS_SUCCESS;
}

kstatus_t acpi_table_find(const acpi_tables_t *tables, const char *sig, uint32_t instance,
                          const acpi_sdt_header_t **table_out) {
    if (!tables || !tables->map || !tables->root || !sig || !table_out) {
        return KSTATUS_INVALID_ARGUMENT;
    }

    for (uint32_t i = 0; i < tables->count; i++) {
        uint64_t phys = acpi_table_phys(tables, i);
        if (!phys) {
            continue; // an empty slot
        }

        const acpi_sdt_header_t *header = tables->map(tables->map_ctx, phys, sizeof *header);
        if (!header) {
            return KSTATUS_MALFORMED;
        }
        if (!signature_is(header->signature, sig, sizeof header->signature)) {
            continue;
        }
        if (instance > 0) {
            instance--;
            continue;
        }
        return acpi_table_map(tables, phys, sig, table_out);
    }

    return KSTATUS_NOT_FOUND;
}

uint32_t acpi_tables_rename(const acpi_tables_t *tables, const char *from, const char *to) {
    uint32_t renamed = 0;
    for (uint32_t i = 0; i < tables->count; i++) {
        uint64_t phys = acpi_table_phys(tables, i);
        acpi_sdt_header_t *header = phys ? (acpi_sdt_header_t *)tables->map(tables->map_ctx, phys, sizeof *header)
                                         : nullptr;
        if (!header || !signature_is(header->signature, from, sizeof header->signature)) {
            continue;
        }
        for (size_t c = 0; c < sizeof header->signature; c++) {
            header->checksum += (uint8_t)header->signature[c] - (uint8_t)to[c];
            header->signature[c] = to[c];
        }
        renamed++;
    }
    return renamed;
}
