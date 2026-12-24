DefinitionBlock ("", "SSDT", 2, "SURF", "SL4PWRB", 0x00000001)
{
    External (\_SB.MSBT, DeviceObj)
    External (\_SB.PWRB, DeviceObj)
    Scope (\_SB.MSBT)
    {
        Method (SLPB, 0, Serialized)
        {
            Notify (\_SB.PWRB, 0x80)
            Return (One)
        }
    }
}
