/*
 * A laptop for QEMU, which has none: a battery, the mains, a lid and a warm
 * spot, all of them words in the guest's memory above what the system uses
 * (maxmem=).  The memory is a file of the host, so qemu-laptop.py turns the
 * mains off by writing a word.  The machine's own events are not to be had
 * from here (QEMU raises none for us), so the service finds everything by
 * looking; events and the embedded controller are run.sh's.
 */
DefinitionBlock ("", "SSDT", 2, "MEECHO", "LAPTOP", 1)
{
	Scope (\_SB)
	{
		OperationRegion (LAPR, SystemMemory, 0x3F000000, 0x40)
		Field (LAPR, DWordAcc, NoLock, Preserve)
		{
			ACIN, 32,	/* 1: the mains */
			BPRE, 32,	/* 1: a battery is in */
			BSTA, 32,	/* _BST's four */
			BRAT, 32,
			BREM, 32,
			BVOL, 32,
			BDES, 32,	/* the sheet */
			BFUL, 32,
			LIDO, 32,	/* 1: open */
			TEMP, 32,	/* tenths of a kelvin */
			BLKC, 32,
		}

		Device (BAT0)
		{
			Name (_HID, EisaId ("PNP0C0A"))
			Method (_STA) {
				If (BPRE) { Return (0x1F) }
				Return (0x0F)
			}
			Method (_BIF, 0, Serialized)
			{
				Name (B, Package () { 1, 0, 0, 1, 11100, 300,
				    100, 1, 1, "MEECHO", "1", "LION", "HP" })
				B [1] = BDES
				B [2] = BFUL
				Return (B)
			}
			Method (_BST, 0, Serialized)
			{
				Name (B, Package () { 0, 0, 0, 0 })
				B [0] = BSTA
				B [1] = BRAT
				B [2] = BREM
				B [3] = BVOL
				Return (B)
			}
		}

		Device (ACAD)
		{
			Name (_HID, "ACPI0003")
			Method (_PSR) { Return (ACIN) }
		}

		Device (LID0)
		{
			Name (_HID, EisaId ("PNP0C0D"))
			/* 2: a firmware that does not come back */
			Method (_LID) {
				While (LIDO == 2) { Sleep (1000) }
				Return (LIDO)
			}
		}
	}

	Scope (\_TZ)
	{
		ThermalZone (THRM)
		{
			Method (_TMP) { Return (\_SB.TEMP) }
			Method (_CRT) { Return (3782) }	/* 105 C */
		}
	}
}
