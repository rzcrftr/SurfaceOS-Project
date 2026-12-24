#pragma once

#include <IOKit/IOMessage.h>

// Sent to attached clients after the published lux value changes or is removed.
static constexpr UInt32 kSurfaceALSMessageSampleChanged =
    iokit_vendor_specific_msg(0x153);
