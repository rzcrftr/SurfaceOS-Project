#include "hid_slice.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    uint8_t r[128]={1,118,0,0,0,118,0,0,0,0};
    assert(hid_slice_bytes(r,128,1,118,300)==118);
    assert(hid_slice_bytes(r,128,1,118,124)==6);
    assert(!hid_slice_bytes(r,127,1,118,300));
    assert(!hid_slice_bytes(r,128,0,118,300));
    assert(!hid_slice_bytes(r,128,1,119,300));
    assert(!hid_slice_bytes(r,128,1,118,118));
    r[9]=1; assert(!hid_slice_bytes(r,128,1,118,300));
    r[5]=0; assert(!hid_slice_bytes(r,128,1,118,124));
    r[5]=119; assert(!hid_slice_bytes(r,128,1,118,124));
    puts("PASS HID descriptor slices, final chunk and invalid boundaries");
    return 0;
}
