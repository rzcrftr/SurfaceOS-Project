#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

struct cpu_sample {
    uint64_t capability, request, enabled, hwcr, aperf, mperf, tsc, pstate, seen;
};

int main(int argc, char **argv) {
    const int refresh = argc == 2 && strcmp(argv[1], "--refresh") == 0;
    const int beginTrial = argc == 2 && strcmp(argv[1], "--begin-minimum-trial") == 0;
    const int endTrial = argc == 2 && strcmp(argv[1], "--end-minimum-trial") == 0;
    if (argc != 1 && !refresh && !beginTrial && !endTrial) {
        fprintf(stderr, "Usage: cppc-sample [--refresh | --begin-minimum-trial | --end-minimum-trial]\n");
        return 2;
    }
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault,
        IOServiceMatching("SurfaceRenoirPower"));
    if (!service) {
        fprintf(stderr, "SurfaceRenoirPower service is unavailable\n");
        return 1;
    }
    if (refresh || beginTrial || endTrial) {
        const void *keys[] = {refresh ? CFSTR("SampleCPU") : CFSTR("MinimumTrial")};
        const void *values[] = {endTrial ? kCFBooleanFalse : kCFBooleanTrue};
        CFDictionaryRef request = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        kern_return_t result = request ? IORegistryEntrySetCFProperties(service, request)
            : kIOReturnNoMemory;
        if (request)
            CFRelease(request);
        if (result != KERN_SUCCESS) {
            fprintf(stderr, "CPPC request failed (0x%x)\n", result);
            IOObjectRelease(service);
            return 1;
        }
        if (!refresh) {
            IOObjectRelease(service);
            return 0;
        }
    }
    CFTypeRef value = IORegistryEntryCreateCFProperty(service, CFSTR("SurfaceCPPCSampleV1"),
        kCFAllocatorDefault, 0);
    CFTypeRef complete = IORegistryEntryCreateCFProperty(service, CFSTR("SurfaceCPPCSampleComplete"),
        kCFAllocatorDefault, 0);
    IOObjectRelease(service);

    struct cpu_sample rows[32];
    int result = 1;
    if (value && CFGetTypeID(value) == CFDataGetTypeID() && complete == kCFBooleanTrue &&
        CFDataGetLength(value) == sizeof(rows)) {
        CFDataGetBytes(value, CFRangeMake(0, sizeof(rows)), (UInt8 *)rows);
        puts("cpu,highest,nominal,efficient,lowest,min,max,desired,epp,enabled,boost,aperf,mperf,tsc,hw_pstate_mhz");
        for (unsigned cpu = 0; cpu < sizeof(rows) / sizeof(rows[0]); ++cpu) {
            const struct cpu_sample row = rows[cpu];
            if (!row.seen)
                continue;
            const unsigned divisor = row.pstate >> 8 & 63;
            const double mhz = divisor ? (row.pstate & 255) * 200.0 / divisor : 0;
            printf("%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",",
                cpu, (unsigned)(row.capability >> 24 & 255),
                (unsigned)(row.capability >> 16 & 255), (unsigned)(row.capability >> 8 & 255),
                (unsigned)(row.capability & 255), (unsigned)(row.request >> 8 & 255),
                (unsigned)(row.request & 255), (unsigned)(row.request >> 16 & 255),
                (unsigned)(row.request >> 24 & 255), (unsigned)(row.enabled & 1),
                (unsigned)((row.hwcr >> 25 & 1) == 0), row.aperf, row.mperf, row.tsc);
            if (divisor)
                printf("%.2f", mhz);
            putchar('\n');
        }
        result = 0;
    } else {
        fprintf(stderr, "No complete kernel sample is available\n");
    }
    if (complete)
        CFRelease(complete);
    if (value)
        CFRelease(value);
    return result;
}
