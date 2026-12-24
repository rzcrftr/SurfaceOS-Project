// 24H241 X5000HWLibs only. This opt-in is independent of the gating trial.
void (*originalUpdateDpm)(void *);
mach_vm_address_t updateDpmReturn;
void updateRenoirDpm(void *phm) {
    originalUpdateDpm(phm);
    if (reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0)) != updateDpmReturn ||
        readField(phm,8) != 0x8e || readField(phm,0x10) != 0x91)
        return;
    auto *data = *reinterpret_cast<UInt8 **>(static_cast<UInt8 *>(phm)+0xa0);
    if (!data) return;
    auto *flags = reinterpret_cast<UInt32 *>(data+0x400);
    const auto before = *flags;
    RenoirDpm::Table table;
    memcpy(&table,data+0xd4,sizeof(table));
    const auto after = RenoirDpm::corrected(table,before);
    if (after != before) *flags = after;
}

void routeRenoirDpm(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    if (!gpuTrialOptIn("SurfaceRenoirDpmCountTrial")) return;
    // Fingerprint the complete producer, consumer and DAL interface builder,
    // plus the initialization sequence from table read through feature update.
    struct Pin { const char *name; unsigned offset, length; UInt64 hash; };
    static constexpr Pin pins[] = {
        {"_PhwRenoir_UpdateDPMFeatureBit",0,0xa7,0x15c89133c3cf1a6eULL},
        {"_PhwRenoir_GetDPMTables",0,0x16e,0x448c0a7a5972a0e2ULL},
        {"_PP_IRI_InitializeFunctionPointers",0,0x290,0xf3a872019632997bULL},
        {"_PhwRenoir_Initialize",0x1cd,0xaf,0xb1d956c8e670feb8ULL}
    };
    mach_vm_address_t address=0;
    for (const auto &pin : pins) {
        patcher.clearError();
        address=patcher.solveSymbol(id,pin.name,base,size,true);
        if (address < base || address-base >= size || pin.offset > size-(address-base) ||
            pin.length > size-(address-base)-pin.offset) return;
        const auto *bytes=reinterpret_cast<const UInt8 *>(address+pin.offset);
        UInt64 hash=14695981039346656037ULL;
        for (unsigned i=0;i<pin.length;++i) hash=(hash^bytes[i])*1099511628211ULL;
        if (hash!=pin.hash) return;
    }
    updateDpmReturn=address+0x27b;
    static constexpr UInt8 entry[]={0x55,0x48,0x89,0xe5,0x48,0x8b,0x87,0xa0,0,0,0,0x0f,0xb6,0x90,0x15,0x02};
    traceRoute(patcher,id,base,size,0,pins[0].name,entry,updateRenoirDpm,originalUpdateDpm);
}
