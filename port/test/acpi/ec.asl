/*
 * A laptop's firmware as they are made, for run.sh: every fact comes from the
 * embedded controller, and only after _REG has said that it may be asked.
 */
DefinitionBlock ("", "DSDT", 2, "MEECHO", "ECTEST", 1)
{
	Name (\ECOK, 0)
	Name (\INIS, 0xFF)

	Scope (\_SB)
	{
		Device (EC0)
		{
			Name (_HID, EisaId ("PNP0C09"))
			Name (_GPE, 0x16)
			Name (_GLK, 1)
			Name (_CRS, ResourceTemplate () {
				IO (Decode16, 0x0062, 0x0062, 0, 1)
				IO (Decode16, 0x0066, 0x0066, 0, 1)
			})
			OperationRegion (ERAM, EmbeddedControl, 0, 0xFF)
			Field (ERAM, ByteAcc, Lock, Preserve)
			{
				Offset (0x10),
				ACON, 1, BPRS, 1, LIDS, 1, , 5,
				BTST, 8,
				BRAT, 16,
				BREM, 16,
				BVOL, 16,
				BDES, 16,
				BFUL, 16,
				TMPC, 8,
				SCRT, 8,	/* the firmware writes here */
			}
			Mutex (MBAT, 0)

			Method (_REG, 2)
			{
				If (Arg0 == 3) { \ECOK = Arg1 }
			}
			Method (_Q0A) { Notify (ACAD, 0x80) Notify (BAT0, 0x80) }
			Method (_Q0B) { Notify (LID0, 0x80) }
			Method (_Q0C) { Notify (BAT0, 0x81) }
			Method (_Q1F) { SCRT = 0x5A }
			Method (_Q20) { Notify (PWRB, 0x80) }
		}

		Device (PWRB)
		{
			Name (_HID, EisaId ("PNP0C0C"))
		}

		Device (BAT0)
		{
			Name (_HID, EisaId ("PNP0C0A"))
			Name (PBIF, Package () { 1, 0xFFFFFFFF, 0xFFFFFFFF, 1,
			    0xFFFFFFFF, 0, 0, 1, 1, "Primary", "", "LION",
			    "HP" })
			Name (PBST, Package () { 0, 0xFFFFFFFF, 0xFFFFFFFF,
			    0xFFFFFFFF })
			Method (_STA)
			{
				If (ECOK) {
					If (^^EC0.BPRS) { Return (0x1F) }
				}
				Return (0x0F)
			}
			Method (_BIF, 0, Serialized)
			{
				If (ECOK) {
					Acquire (^^EC0.MBAT, 0xFFFF)
					PBIF [1] = ^^EC0.BDES
					PBIF [2] = ^^EC0.BFUL
					PBIF [4] = 11100
					Sleep (20)
					Release (^^EC0.MBAT)
				}
				Return (PBIF)
			}
			Method (_BST, 0, Serialized)
			{
				If (ECOK) {
					Acquire (^^EC0.MBAT, 0xFFFF)
					PBST [0] = ^^EC0.BTST
					PBST [1] = ^^EC0.BRAT
					PBST [2] = ^^EC0.BREM
					PBST [3] = ^^EC0.BVOL
					Release (^^EC0.MBAT)
				}
				Return (PBST)
			}
		}

		Device (ACAD)
		{
			Name (_HID, "ACPI0003")
			Method (_PSR)
			{
				If (ECOK) { Return (^^EC0.ACON) }
				Return (0)
			}
		}

		Device (LID0)
		{
			Name (_HID, EisaId ("PNP0C0D"))
			Method (_LID)
			{
				If (ECOK) { Return (^^EC0.LIDS) }
				Return (1)
			}
		}
	}

	Scope (\_TZ)
	{
		ThermalZone (TZ01)
		{
			Method (_TMP)
			{
				If (ECOK) {
					Return (\_SB.EC0.TMPC * 10 + 2732)
				}
				Return (0)
			}
			Method (_CRT) { Return (3782) }
		}
	}
}
