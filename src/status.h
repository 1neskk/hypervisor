#ifndef STATUS_H 
#define STATUS_H

#include <stdint.h>

#define MAX_BIT 0x8000000000000000ULL

typedef uint64_t status_t;

#define ENCODE_ERROR(code) ((status_t)(MAX_BIT | (code)))
#define ENCODE_WARNING(code) ((status_t)(code))

#define RETURN_ERROR(status) (((status_t)(status)) >= MAX_BIT)
#define RETURN_SUCCESS (status_t)(0)

#define STATUS_SUCCESS RETURN_SUCCESS
#define STATUS_ERROR(a) RETURN_ERROR(a)
#define STATUS_IS_SUCCESS(a) (!RETURN_ERROR(a))

typedef enum {
    STATUS_FAILURE = 1,
    STATUS_INVALID_ARGUMENT,
    STATUS_OUT_OF_MEMORY,
    STATUS_NOT_IMPLEMENTED,
    STATUS_NOT_FOUND,
    STATUS_ALREADY_EXISTS,
    STATUS_PERMISSION_DENIED,
    STATUS_IO_ERROR,
    STATUS_UNKNOWN_ERROR
} status_code_t;

#endif // STATUS_H 