// Surface Laptop 4 AMD: additive compatibility devices only; no hardware accesses.
// Existing Surface SAM (MSHW0084), UART, GPIO and their power methods stay intact.
// EC/USBX pattern: Dortania Getting Started With ACPI, laptop SSDT.
// No standard EC/USBX was found in the available DSDT/SSDT dumps. The dump is
// incomplete, so namespace guards remain necessary at firmware load time.
DefinitionBlock ("", "SSDT", 2, "SURFOS", "SURFEC", 0x00000001)
{
    External (\_SB.PCI0.LPC0.EC, DeviceObj)
    External (\_SB.PCI0.LPCB.EC, DeviceObj)
    External (\_SB.PCI0.LPC.EC, DeviceObj)
    // CondRefOf is evaluated before these conditional definitions are loaded.
    // Declare them for iasl's compile-time namespace/forward-reference checks.
    External (\_SB.EC, DeviceObj)
    External (\_SB.USBX, DeviceObj)

    If (!CondRefOf (\_SB.EC) && !CondRefOf (\_SB.PCI0.LPC0.EC) &&
        !CondRefOf (\_SB.PCI0.LPCB.EC) && !CondRefOf (\_SB.PCI0.LPC.EC))
    {
        Scope (\_SB)
        {
            Device (EC)
            {
                Name (_HID, "ACID0001")
                Method (_STA, 0, NotSerialized)
                {
                    If (_OSI ("Darwin")) { Return (0x0F) }
                    Return (Zero)
                }
            }
        }
    }
    If (!CondRefOf (\_SB.USBX))
    {
        Scope (\_SB)
        {
            Device (USBX)
            {
                Name (_ADR, Zero)
                Method (_STA, 0, NotSerialized)
                {
                    If (_OSI ("Darwin")) { Return (0x0F) }
                    Return (Zero)
                }
                Method (_DSM, 4, NotSerialized)
                {
                    If (Arg2 == Zero) { Return (Buffer (One) { 0x03 }) }
                    // Initial macOS reporting values from the laptop template,
                    // not measured limits and not hardware power-limit writes.
                    Return (Package (0x08)
                    {
                        "kUSBSleepPowerSupply", 0x13EC,
                        "kUSBSleepPortCurrentLimit", 0x0834,
                        "kUSBWakePowerSupply", 0x13EC,
                        "kUSBWakePortCurrentLimit", 0x0834
                    })
                }
            }
        }
    }
}
