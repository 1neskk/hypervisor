#include <stddef.h>
#include <stdint.h>
#include "mem.h"

#ifdef __SANITIZE_ADDRESS__
void __asan_loadN_noabort(uintptr_t addr, size_t size);
void __asan_storeN_noabort(uintptr_t addr, size_t size);
#define CHECK_READ(p, n)  __asan_loadN_noabort((uintptr_t)(p), (n))
#define CHECK_WRITE(p, n) __asan_storeN_noabort((uintptr_t)(p), (n))
#else
#define CHECK_READ(p, n)  ((void)0)
#define CHECK_WRITE(p, n) ((void)0)
#endif

void *memcpy(void *restrict dst, const void *restrict src, size_t n) {
    CHECK_READ(src, n);
    CHECK_WRITE(dst, n);
    void *d = dst;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(src), "+c"(n) : : "memory");
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    CHECK_READ(src, n);
    CHECK_WRITE(dst, n);
    void *d = dst;
    if ((uintptr_t)dst - (uintptr_t)src >= n) {
        __asm__ volatile("rep movsb" : "+D"(d), "+S"(src), "+c"(n) : : "memory");
    } else {
        d = (char *)dst + n - 1;
        src = (const char *)src + n - 1;
        __asm__ volatile("std; rep movsb; cld" : "+D"(d), "+S"(src), "+c"(n) : : "memory");
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    CHECK_WRITE(dst, n);
    void *d = dst;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *p = a, *q = b;
    for (size_t i = 0; i < n; i++) {
        if (p[i] != q[i])
            return p[i] - q[i];
    }
    return 0;
}
