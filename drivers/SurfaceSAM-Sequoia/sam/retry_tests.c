#include "retry.h"
#include <stdio.h>

int main(void) {
    const uint32_t expected[] = {120, 240, 480, 960, 1920, 3840, 5000};
    uint32_t failures = 0;
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i)
        if (surface_retry_delay(&failures, 120) != expected[i] || failures != i + 1) return 1;

    for (unsigned i = 0; i < 66000; ++i)
        if (surface_retry_delay(&failures, 120) != 5000) return 1;
    failures = UINT32_MAX - 1;
    if (surface_retry_delay(&failures, 150) != 5000 || failures != UINT32_MAX) return 1;
    if (surface_retry_delay(&failures, 150) != 5000 || failures != UINT32_MAX) return 1;

    failures = 0;
    if (surface_retry_delay(&failures, 150) != 150 || failures != 1) return 1;
    puts("PASS retry backoff and counter saturation");
    return 0;
}
