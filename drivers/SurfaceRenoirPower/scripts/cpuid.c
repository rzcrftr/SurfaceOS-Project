#include <cpuid.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    unsigned a, b, c, d;
    char vendor[13] = {0}, brand[49] = {0};
    unsigned basic = __get_cpuid_max(0, 0), extended = __get_cpuid_max(0x80000000, 0);
    __cpuid(0, a, b, c, d);
    memcpy(vendor, &b, 4); memcpy(vendor + 4, &d, 4); memcpy(vendor + 8, &c, 4);
    for (unsigned i = 0; i < 3 && extended >= 0x80000004; i++) {
        unsigned words[4];
        __cpuid(0x80000002 + i, words[0], words[1], words[2], words[3]);
        memcpy(brand + i * 16, words, sizeof(words));
    }
    printf("%s\n%s\n", vendor, brand);
    for (unsigned leaf = 1; leaf <= 6 && leaf <= basic; leaf += 5) {
        __cpuid(leaf, a, b, c, d);
        printf("%08x %08x %08x %08x %08x\n", leaf, a, b, c, d);
    }
    unsigned leaves[] = {0x80000001, 0x80000007, 0x80000008, 0x8000001e};
    for (unsigned i = 0; i < sizeof(leaves) / sizeof(leaves[0]); i++) {
        if (leaves[i] > extended) continue;
        __cpuid(leaves[i], a, b, c, d);
        printf("%08x %08x %08x %08x %08x\n", leaves[i], a, b, c, d);
    }
}
