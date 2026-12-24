// IOAccelContext2 selector 2, 24H241. Both busy-lock branches are
// downstream of this entry. X6000 signalGPUWorkSubmitted is too late:
// the HW channel has already committed the indirect buffer by then.
const void *videoContextTable;
bool videoSubmitRouted;
using VideoSubmit = IOReturn (*)(void *, void *, void *, UInt64, UInt64 *);
VideoSubmit originalVideoSubmit;

IOReturn submitVideoData(void *context, void *input, void *output, UInt64 length, UInt64 *written) {
    const auto native = [=] { return originalVideoSubmit(context, input, output, length, written); };
    const auto table = __atomic_load_n(&videoContextTable, __ATOMIC_ACQUIRE);
    if (!context || !table || schedulerField<const void *>(context, 0) != table)
        return native();
    if (bootRestoreOnly || (gateTrial && !gfxWakeRequired())) {
        const RenoirAdmission::Producer scope;
        if (gateTrial && (!scope.ready() || gfxWakeRequired())) return kIOReturnNotReady;
        const auto result = native();
        if (result == kIOReturnSuccess) {
            __atomic_fetch_add(&videoSubmissions, 1, __ATOMIC_RELAXED);
            noteWakeSource(VideoSource);
        }
        return result;
    }
    const RenoirAdmission::Producer claim;
    if (!claim.ready()) return kIOReturnNotReady;
    if (!gfxWakeRequired()) return native();

    // Preserve the native unbound-context error before accessing the device.
    auto *binding = schedulerField<void *>(context, 0x5a0);
    if (!binding) return native();
    auto *accelerator = schedulerField<void *>(context, 0x5a8);
    return withClientWake(accelerator, [=]() -> IOReturn {
        if (schedulerField<const void *>(context, 0) != table ||
            schedulerField<void *>(context, 0x5a0) != binding ||
            schedulerField<void *>(context, 0x5a8) != accelerator)
            return kIOReturnNotReady;
        return native();
    });
}
