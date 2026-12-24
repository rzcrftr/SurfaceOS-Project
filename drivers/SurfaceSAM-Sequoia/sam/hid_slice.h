#ifndef SURFACE_HID_SLICE_H
#define SURFACE_HID_SLICE_H
#include <stdint.h>
#include <stddef.h>
/* Wire format of TC 0x15, CID 4. The requester controls the logical length,
 * firmware can return the entire last chunk. Never follow a remote offset. */
static inline uint32_t hid_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}
static inline size_t hid_slice_bytes(const uint8_t *p, size_t size, unsigned entry,
                                     size_t offset, size_t total) {
    if (size < 10 || offset >= total || p[0] != entry || hid_u32(p+1) != offset) return 0;
    size_t n = hid_u32(p+5);
    if (!n || n > 118 || n > size-10 || (p[9] && n < total-offset)) return 0;
    return n > total-offset ? total-offset : n;
}
#endif
