// Guest 1's DSDT. After a change, compile it and commit both files:
//   iasl -p src/acpi/guest1 src/acpi/guest1.asl
DefinitionBlock ("guest1.aml", "DSDT", 2, "ELFKRN", "GUEST1", 1)
{
    Name (_S5, Package () { 5 }) // GUEST1_S5_TYPE in acpi/build.h

    Scope (_SB)
    {
        // It owns no function yet, so there are no memory windows.
        Device (PCI0)
        {
            Name (_HID, EisaId ("PNP0A08"))
            Name (_CID, EisaId ("PNP0A03"))
            Name (_UID, Zero)
            Name (_BBN, Zero)
            Name (_CRS, ResourceTemplate ()
            {
                WordBusNumber (ResourceProducer, MinFixed, MaxFixed, PosDecode, 0, 0, 0xFF, 0, 0x100)
                IO (Decode16, 0xCF8, 0xCF8, 1, 8)
            })
        }

        // Without an interrupt, so Linux polls it.
        Device (COM1)
        {
            Name (_HID, EisaId ("PNP0501"))
            Name (_UID, Zero)
            Name (_CRS, ResourceTemplate ()
            {
                IO (Decode16, 0x3F8, 0x3F8, 1, 8)
            })
        }
    }
}
