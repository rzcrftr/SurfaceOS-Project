#ifndef SL4_KEYS_H
#define SL4_KEYS_H
#include <stdint.h>
#include <stddef.h>
/* Keyboard report 1 on 045e:09ae has a modifier byte and ten key slots.
 * Map a lone Print Screen to the macOS desktop screenshot shortcut. */
static inline int sl4_screenshot(uint8_t *report, size_t length) {
    if (length != 12 || report[0] != 1 || report[1]) return 0;
    size_t slot = 0;
    for (size_t i=2; i<length; ++i) {
        if (!report[i]) continue;
        if (slot || report[i]!=0x46) return 0;
        slot=i;
    }
    if (!slot) return 0;
    report[slot]=0x20; /* 3 */
    report[1]=0x0a;    /* left GUI and left Shift */
    return 1;
}
#endif
