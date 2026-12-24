#pragma once
#include <stdint.h>

namespace RenoirRlc {
// Reserved FB block 6, accessed only through the native CAIL DWORD callbacks.
// Never overwrite a published image, including one from a previous owner.
template<class Valid, class Pointer, class Read>
bool compareImage(const uint32_t (&image)[512], uint32_t expected, Valid valid,
                  Pointer pointer, Read read, unsigned &different) {
    if (!valid() || pointer()!=expected) return false;
    unsigned mismatch=0;
    for (uint32_t i=0; i<512; ++i) {
        if (!valid()) return false;
        mismatch+=read(i*4)!=image[i];
    }
    if (!valid() || pointer()!=expected || !valid()) return false;
    different=mismatch;
    return true;
}

template<class Valid, class Pointer, class Read, class Write>
bool loadImage(const uint32_t (&image)[512], Valid valid, Pointer pointer,
               Read read, Write write, unsigned &different) {
    if (!valid() || pointer()!=0) return false;
    for (uint32_t i=0; i<512; ++i) {
        if (!valid()) return false;
        write(i*4,image[i]);
    }
    return compareImage(image,0,valid,pointer,read,different);
}
}
