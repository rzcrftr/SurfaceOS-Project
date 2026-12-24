DefinitionBlock ("", "SSDT", 2, "SURF", "SL4ALS", 0x00000001)
{
    Scope (\_SB)
    {
        // AppleSMCLMU matches ACPI0008. SurfaceNativeALS supplies the
        // live light measurements through VirtualSMC.
        Device (ALS0)
        {
            Name (_HID, "ACPI0008")

            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin"))
                {
                    Return (0x0F)
                }

                Return (Zero)
            }
        }
    }
}
