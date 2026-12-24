DefinitionBlock ("", "SSDT", 2, "SURFOS", "SL4PNLF", 1)
{
    External (\_SB.PCI0.GP17.VGA, DeviceObj)
    Scope (\_SB.PCI0.GP17.VGA)
    {
        Device (PNLF)
        {
            Name (_HID, EisaId ("APP0002"))
            Name (_CID, "backlight")
            Name (_UID, 19)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0B) }
                Return (Zero)
            }
        }
    }
}
