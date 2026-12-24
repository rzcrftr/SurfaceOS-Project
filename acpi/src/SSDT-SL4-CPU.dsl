// Surface Laptop 4 AMD. Processor IDs correspond to enabled MADT entries.
DefinitionBlock ("", "SSDT", 2, "SURFOS", "SL4CPU", 1)
{
    Scope (\_SB)
    {
        Processor (CP00, 0x00, 0, 0)
        {
            Name (_UID, 0x00)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP01, 0x01, 0, 0)
        {
            Name (_UID, 0x01)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP02, 0x02, 0, 0)
        {
            Name (_UID, 0x02)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP03, 0x03, 0, 0)
        {
            Name (_UID, 0x03)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP04, 0x04, 0, 0)
        {
            Name (_UID, 0x04)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP05, 0x05, 0, 0)
        {
            Name (_UID, 0x05)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP06, 0x06, 0, 0)
        {
            Name (_UID, 0x06)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP07, 0x07, 0, 0)
        {
            Name (_UID, 0x07)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP08, 0x08, 0, 0)
        {
            Name (_UID, 0x08)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP09, 0x09, 0, 0)
        {
            Name (_UID, 0x09)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP0A, 0x0A, 0, 0)
        {
            Name (_UID, 0x0A)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP0B, 0x0B, 0, 0)
        {
            Name (_UID, 0x0B)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP0C, 0x0C, 0, 0)
        {
            Name (_UID, 0x0C)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP0D, 0x0D, 0, 0)
        {
            Name (_UID, 0x0D)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP0E, 0x0E, 0, 0)
        {
            Name (_UID, 0x0E)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
        Processor (CP0F, 0x0F, 0, 0)
        {
            Name (_UID, 0x0F)
            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin")) { Return (0x0F) }
                Return (Zero)
            }
        }
    }
}
