#!/bin/sh
# Mistakes put into ec.c and power.c one at a time: run.sh has to notice each.
HERE=$(cd "$(dirname "$0")" && pwd)
ACPI=$HERE/../../../minix/drivers/power/acpi
M=$(mktemp -d)
trap 'rm -rf "$M"' EXIT
missed=0

m()	# file, sed expression, what it breaks
{
	cp "$ACPI/ec.c" "$ACPI/power.c" "$ACPI/service.h" "$M/"
	sed -i "$2" "$M/$1"
	if cmp -s "$M/$1" "$ACPI/$1"
	then	echo "STALE  $3"; missed=1; return
	fi
	if SRC=$M timeout 60 sh "$HERE/run.sh" >/dev/null 2>&1
	then	echo "MISSED $3"; missed=1
	else	echo "caught $3"
	fi
}

sh "$HERE/run.sh" >/dev/null || { echo "run.sh fails as it is"; exit 1; }
m ec.c 's/if (wait_status(EC_OBF, EC_OBF) != 0)/if (0)/' "reads before the byte is there"
m ec.c 's/if (port_in(ec.cmd) & EC_OBF)/if (0)/' "takes a forgotten byte for the answer"
m ec.c 's/try < EC_TRIES/try < 1/' "asks once only"
m ec.c 's/<< (8 \* i)/<< (4 * i)/' "wide fields put together wrongly"
m ec.c 's/n < 32 \&\&/n < 100000 \&\&/' "queries without a bound"
m ec.c 's/AcpiFinishGpe(NULL, ec.gpe);/;/' "the event stays off after the first"
m ec.c 's/ec.lock = obj.Integer.Value != 0/ec.lock = 0/' "ignores the firmware's lock"
m ec.c 's/EC_DEAD		5/EC_DEAD		100000/' "asks a dead controller for ever"
m ec.c 's/ec.failures = EC_DEAD - 1;/return -1;/' "never asks again"
m power.c 's/have \* 100 + full/have * 100 + 0 * full/' "rounds the charge down"
m power.c 's/v = b->full != UNKNOWN \&\& b->full != 0 ? b->full : b->design/v = b->full/' "a battery never measured"
m power.c 's/b->known = 0;	/;	/' "keeps the sheet of the battery before"
m power.c 's/batteries\[i\].known = 0;/;/' "ignores news of the sheet"
m power.c 's/t <= 0 || t > 150/0/;s/t < 150 \&\& t > max/t > max/' "believes any temperature"
m power.c 's/if (going)/if (0)/' "asks to shut down again and again"
m power.c 's/v == 0 : -1;/v != 0 : -1;/' "the lid the wrong way round"
m power.c 's/^	wake_up(why);/	;/' "programs held while they should shut down"
m power.c 's/if (going_down())/if (0)/' "sleeps in the middle of a shutdown"
m power.c 's/lid_closed == 1 \&\& lid_was == 0/lid_closed == 1/' "falls asleep again under the button"
m power.c 's/lid_closed != 1 \&\& asleep/lid_closed == 0 \&\& asleep/' "sleeps on when the lid is unknown"
m power.c 's/^		hold_programs(HOLD_MS);/		;/' "does not renew the hold"
exit $missed
