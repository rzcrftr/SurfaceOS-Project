// Surface Laptop 4 AMD. Publish the firmware RTC resources for Darwin.
DefinitionBlock ("", "SSDT", 2, "SURFOS", "SL4RTC", 1)
{
    External (\_SB.PCI0.LPC0, DeviceObj)
    External (\_SB.PCI0.LPC0.RTC._CRS, BuffObj)
    External (\_SB.PCI0.LPC0.RTC._STA, MethodObj)

    Scope (\_SB.PCI0.LPC0)
    {
        Device (RTC0)
        {
            Name (_HID, EisaId ("PNP0B00"))
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin") && (\_SB.PCI0.LPC0.RTC._STA () == Zero))
                {
                    Return (0x0F)
                }
                Return (Zero)
            }
            Method (_CRS, 0, NotSerialized)
            {
                Return (\_SB.PCI0.LPC0.RTC._CRS)
            }
        }
    }
}
