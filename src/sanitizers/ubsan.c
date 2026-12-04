#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sanitizer.h"

struct source_location {
    const char *file;
    uint32_t line;
    uint32_t column;
};

struct type_descriptor {
    uint16_t kind;
    uint16_t info; // integers: log2(bit width) << 1 | is_signed
    char name[];
};

#define TYPE_KIND_INTEGER 0

struct type_mismatch_data {
    struct source_location loc;
    const struct type_descriptor *type;
    uint8_t log_alignment;
    uint8_t type_check_kind;
};

struct overflow_data {
    struct source_location loc;
    const struct type_descriptor *type;
};

struct shift_out_of_bounds_data {
    struct source_location loc;
    const struct type_descriptor *lhs_type;
    const struct type_descriptor *rhs_type;
};

struct out_of_bounds_data {
    struct source_location loc;
    const struct type_descriptor *array_type;
    const struct type_descriptor *index_type;
};

struct unreachable_data {
    struct source_location loc;
};

struct vla_bound_data {
    struct source_location loc;
    const struct type_descriptor *type;
};

struct float_cast_overflow_data {
    struct source_location loc;
    const struct type_descriptor *from_type;
    const struct type_descriptor *to_type;
};

struct invalid_value_data {
    struct source_location loc;
    const struct type_descriptor *type;
};

struct invalid_builtin_data {
    struct source_location loc;
    uint8_t kind;
};

struct nonnull_return_data {
    struct source_location attr_loc;
};

struct nonnull_arg_data {
    struct source_location loc;
    struct source_location attr_loc;
    int arg_index;
};

struct pointer_overflow_data {
    struct source_location loc;
};

struct alignment_assumption_data {
    struct source_location loc;
    struct source_location assumption_loc;
    const struct type_descriptor *type;
};

// Claims the report for a check site; false if it was already reported.
static bool report_begin(struct source_location *loc) {
    uint32_t column = __atomic_exchange_n(&loc->column, UINT32_MAX, __ATOMIC_RELAXED);
    if (column == UINT32_MAX)
        return false;

    puts("[ubsan] ");
    puts(loc->file ? loc->file : "<unknown>");
    puts(":");
    san_putu(loc->line);
    puts(":");
    san_putu(column);
    puts(": ");
    return true;
}

static void report_end(void) {
    puts("\n");
}

static __attribute__((noreturn)) void halt(void) {
    puts("[ubsan] halting\n");
    san_halt();
}

// Values are passed inline when they fit in a pointer, else by address.
static unsigned int_bits(const struct type_descriptor *t) {
    return 1u << (t->info >> 1);
}

static bool is_signed_int(const struct type_descriptor *t) {
    return t->kind == TYPE_KIND_INTEGER && (t->info & 1);
}

static bool is_inline_int(const struct type_descriptor *t) {
    return int_bits(t) <= 64;
}

static int64_t signed_value(const struct type_descriptor *t, uintptr_t v) {
    unsigned extra = 64 - int_bits(t);
    return (int64_t)((uint64_t)v << extra) >> extra;
}

static bool is_negative(const struct type_descriptor *t, uintptr_t v) {
    if (!is_signed_int(t))
        return false;
    if (is_inline_int(t))
        return signed_value(t, v) < 0;
    return (int64_t)((const uint64_t *)v)[1] < 0;
}

static bool is_minus_one(const struct type_descriptor *t, uintptr_t v) {
    if (!is_signed_int(t))
        return false;
    if (is_inline_int(t))
        return signed_value(t, v) == -1;
    const uint64_t *p = (const uint64_t *)v;
    return p[0] == UINT64_MAX && p[1] == UINT64_MAX;
}

// Saturates for values that do not fit in 64 bits.
static uint64_t unsigned_value(const struct type_descriptor *t, uintptr_t v) {
    if (is_inline_int(t))
        return v;
    const uint64_t *p = (const uint64_t *)v;
    return p[1] ? UINT64_MAX : p[0];
}

static void put_value(const struct type_descriptor *t, uintptr_t v) {
    if (t->kind != TYPE_KIND_INTEGER)
        puts("<value>");
    else if (!is_inline_int(t))
        puts("<128-bit value>");
    else if (is_signed_int(t))
        san_puti(signed_value(t, v));
    else
        san_putu(v);
}

static const char *const type_check_kinds[] = {
    "load of", "store to", "reference binding to", "member access within",
    "member call on", "constructor call on", "downcast of", "downcast of",
    "upcast of", "cast to virtual base of", "_Nonnull binding to", "dynamic operation on",
};

static void type_mismatch_v1(struct type_mismatch_data *d, uintptr_t ptr) {
    if (!report_begin(&d->loc))
        return;

    const char *what = d->type_check_kind < sizeof(type_check_kinds) / sizeof(type_check_kinds[0])
                           ? type_check_kinds[d->type_check_kind]
                           : "access to";
    uintptr_t alignment = (uintptr_t)1 << d->log_alignment;

    puts(what);
    if (!ptr) {
        puts(" null pointer of type ");
        puts(d->type->name);
    } else if (ptr & (alignment - 1)) {
        puts(" misaligned address ");
        puthex(ptr);
        puts(" for type ");
        puts(d->type->name);
        puts(", which requires ");
        san_putu(alignment);
        puts(" byte alignment");
    } else {
        puts(" address ");
        puthex(ptr);
        puts(" with insufficient space for an object of type ");
        puts(d->type->name);
    }
    report_end();
}

static void arith_overflow(struct overflow_data *d, uintptr_t lhs, uintptr_t rhs, const char *op) {
    if (!report_begin(&d->loc))
        return;
    puts(is_signed_int(d->type) ? "signed" : "unsigned");
    puts(" integer overflow: ");
    put_value(d->type, lhs);
    puts(op);
    put_value(d->type, rhs);
    puts(" cannot be represented in type ");
    puts(d->type->name);
    report_end();
}

static void add_overflow(struct overflow_data *d, uintptr_t lhs, uintptr_t rhs) {
    arith_overflow(d, lhs, rhs, " + ");
}

static void sub_overflow(struct overflow_data *d, uintptr_t lhs, uintptr_t rhs) {
    arith_overflow(d, lhs, rhs, " - ");
}

static void mul_overflow(struct overflow_data *d, uintptr_t lhs, uintptr_t rhs) {
    arith_overflow(d, lhs, rhs, " * ");
}

static void negate_overflow(struct overflow_data *d, uintptr_t old) {
    if (!report_begin(&d->loc))
        return;
    puts("negation of ");
    put_value(d->type, old);
    puts(" cannot be represented in type ");
    puts(d->type->name);
    report_end();
}

static void divrem_overflow(struct overflow_data *d, uintptr_t lhs, uintptr_t rhs) {
    if (!report_begin(&d->loc))
        return;
    if (is_minus_one(d->type, rhs)) {
        puts("division of ");
        put_value(d->type, lhs);
        puts(" by -1 cannot be represented in type ");
        puts(d->type->name);
    } else {
        puts("division by zero");
    }
    report_end();
}

static void shift_out_of_bounds(struct shift_out_of_bounds_data *d, uintptr_t lhs, uintptr_t rhs) {
    if (!report_begin(&d->loc))
        return;
    if (is_negative(d->rhs_type, rhs)) {
        puts("shift exponent ");
        put_value(d->rhs_type, rhs);
        puts(" is negative");
    } else if (unsigned_value(d->rhs_type, rhs) >= int_bits(d->lhs_type)) {
        puts("shift exponent ");
        put_value(d->rhs_type, rhs);
        puts(" is too large for ");
        san_putu(int_bits(d->lhs_type));
        puts("-bit type ");
        puts(d->lhs_type->name);
    } else if (is_negative(d->lhs_type, lhs)) {
        puts("left shift of negative value ");
        put_value(d->lhs_type, lhs);
    } else {
        puts("left shift of ");
        put_value(d->lhs_type, lhs);
        puts(" by ");
        put_value(d->rhs_type, rhs);
        puts(" places cannot be represented in type ");
        puts(d->lhs_type->name);
    }
    report_end();
}

static void out_of_bounds(struct out_of_bounds_data *d, uintptr_t index) {
    if (!report_begin(&d->loc))
        return;
    puts("index ");
    put_value(d->index_type, index);
    puts(" out of bounds for type ");
    puts(d->array_type->name);
    report_end();
}

static void vla_bound_not_positive(struct vla_bound_data *d, uintptr_t bound) {
    if (!report_begin(&d->loc))
        return;
    puts("variable length array bound evaluates to non-positive value ");
    put_value(d->type, bound);
    report_end();
}

static void float_cast_overflow(struct float_cast_overflow_data *d, uintptr_t from) {
    (void)from;
    if (!report_begin(&d->loc))
        return;
    puts("value of type ");
    puts(d->from_type->name);
    puts(" is outside the range of representable values of type ");
    puts(d->to_type->name);
    report_end();
}

static void load_invalid_value(struct invalid_value_data *d, uintptr_t val) {
    if (!report_begin(&d->loc))
        return;
    puts("load of value ");
    put_value(d->type, val);
    puts(", which is not a valid value for type ");
    puts(d->type->name);
    report_end();
}

static void invalid_builtin(struct invalid_builtin_data *d) {
    if (!report_begin(&d->loc))
        return;
    if (d->kind <= 1) {
        puts("passing zero to ");
        puts(d->kind == 0 ? "ctz()" : "clz()");
        puts(", which is not a valid argument");
    } else {
        puts("assumption is violated during execution");
    }
    report_end();
}

static void nonnull_return_v1(struct nonnull_return_data *d, struct source_location *loc) {
    (void)d;
    if (!report_begin(loc))
        return;
    puts("null pointer returned from function declared to never return null");
    report_end();
}

static void nonnull_arg(struct nonnull_arg_data *d) {
    if (!report_begin(&d->loc))
        return;
    puts("null pointer passed as argument ");
    san_puti(d->arg_index);
    puts(", which is declared to never be null");
    report_end();
}

static void pointer_overflow(struct pointer_overflow_data *d, uintptr_t base, uintptr_t result) {
    if (!report_begin(&d->loc))
        return;
    if (!base && !result) {
        puts("applying zero offset to null pointer");
    } else if (!base) {
        puts("applying non-zero offset ");
        puthex(result);
        puts(" to null pointer");
    } else if (!result) {
        puts("applying non-zero offset to non-null pointer ");
        puthex(base);
        puts(" produced null pointer");
    } else {
        puts("pointer arithmetic on ");
        puthex(base);
        puts(" overflowed to ");
        puthex(result);
    }
    report_end();
}

static void alignment_assumption(struct alignment_assumption_data *d, uintptr_t ptr,
                                 uintptr_t alignment, uintptr_t offset) {
    if (!report_begin(&d->loc))
        return;
    puts("alignment assumption of ");
    san_putu(alignment);
    puts(" bytes failed for pointer ");
    puthex(ptr);
    if (offset) {
        puts(" (offset ");
        san_putu(offset);
        puts(")");
    }
    report_end();
}

#define DEFINE_HANDLER(name, params, args)                                      \
    void __ubsan_handle_##name params {                                         \
        name args;                                                              \
    }                                                                           \
    __attribute__((noreturn)) void __ubsan_handle_##name##_abort params {       \
        name args;                                                              \
        halt();                                                                 \
    }

DEFINE_HANDLER(type_mismatch_v1, (struct type_mismatch_data *d, uintptr_t ptr), (d, ptr))
DEFINE_HANDLER(add_overflow, (struct overflow_data *d, uintptr_t lhs, uintptr_t rhs), (d, lhs, rhs))
DEFINE_HANDLER(sub_overflow, (struct overflow_data *d, uintptr_t lhs, uintptr_t rhs), (d, lhs, rhs))
DEFINE_HANDLER(mul_overflow, (struct overflow_data *d, uintptr_t lhs, uintptr_t rhs), (d, lhs, rhs))
DEFINE_HANDLER(negate_overflow, (struct overflow_data *d, uintptr_t old), (d, old))
DEFINE_HANDLER(divrem_overflow, (struct overflow_data *d, uintptr_t lhs, uintptr_t rhs), (d, lhs, rhs))
DEFINE_HANDLER(shift_out_of_bounds, (struct shift_out_of_bounds_data *d, uintptr_t lhs, uintptr_t rhs), (d, lhs, rhs))
DEFINE_HANDLER(out_of_bounds, (struct out_of_bounds_data *d, uintptr_t index), (d, index))
DEFINE_HANDLER(vla_bound_not_positive, (struct vla_bound_data *d, uintptr_t bound), (d, bound))
DEFINE_HANDLER(float_cast_overflow, (struct float_cast_overflow_data *d, uintptr_t from), (d, from))
DEFINE_HANDLER(load_invalid_value, (struct invalid_value_data *d, uintptr_t val), (d, val))
DEFINE_HANDLER(invalid_builtin, (struct invalid_builtin_data *d), (d))
DEFINE_HANDLER(nonnull_return_v1, (struct nonnull_return_data *d, struct source_location *loc), (d, loc))
DEFINE_HANDLER(nonnull_arg, (struct nonnull_arg_data *d), (d))
DEFINE_HANDLER(pointer_overflow, (struct pointer_overflow_data *d, uintptr_t base, uintptr_t result), (d, base, result))
DEFINE_HANDLER(alignment_assumption,
               (struct alignment_assumption_data *d, uintptr_t ptr, uintptr_t alignment, uintptr_t offset),
               (d, ptr, alignment, offset))

__attribute__((noreturn)) void __ubsan_handle_builtin_unreachable(struct unreachable_data *d) {
    if (report_begin(&d->loc)) {
        puts("execution reached an unreachable program point");
        report_end();
    }
    halt();
}

__attribute__((noreturn)) void __ubsan_handle_missing_return(struct unreachable_data *d) {
    if (report_begin(&d->loc)) {
        puts("execution reached the end of a value-returning function without returning a value");
        report_end();
    }
    halt();
}
