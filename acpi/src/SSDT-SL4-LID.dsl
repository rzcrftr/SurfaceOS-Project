DefinitionBlock ("", "SSDT", 2, "SURFOS", "SL4LID", 1)
{
    External (\_SB.LID0, DeviceObj)
    External (\_SB.LID0._LID, MethodObj)

    Scope (\_SB)
    {
        Device (SLID)
        {
            Name (_HID, "SFLD0001")
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0B) }
                Return (Zero)
            }
            Name (PREV, 0xFF)
            Method (LSMP, 0, Serialized)
            {
                Local0 = \_SB.LID0._LID ()
                If (Local0 > One) { Return (0xFF) }
                Local1 = PREV
                PREV = Local0
                If ((Local1 <= One) && (Local0 != Local1))
                {
                    Notify (\_SB.LID0, 0x80)
                    Return (Local0 | 0x02)
                }
                Return (Local0)
            }
        }
    }
}
