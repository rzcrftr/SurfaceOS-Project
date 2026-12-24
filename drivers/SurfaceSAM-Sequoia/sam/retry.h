#ifndef SURFACE_SAM_RETRY_H
#define SURFACE_SAM_RETRY_H
#include <stdint.h>

// Start with the normal retry interval and cap repeated waits at five seconds.
// An outage never exhausts the counter or disables a retryable operation.
static inline uint32_t surface_retry_delay(uint32_t *failures, uint32_t initial_ms) {
    uint32_t shift = *failures < 6 ? *failures : 6;
    if (*failures < UINT32_MAX) ++*failures;
    uint64_t delay = (uint64_t)initial_ms << shift;
    return delay < 5000 ? (uint32_t)delay : 5000;
}
#endif
