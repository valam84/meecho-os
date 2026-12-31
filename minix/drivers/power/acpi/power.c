/*
 * What a laptop knows about its power, asked of the firmware: the charge of
 * the batteries, whether the mains are there, how warm it is, whether the lid
 * is shut; and the power button.  The answers go out as a few lines of text,
 * /proc/power (minix/fs/procfs), and nobody who reads them waits for the
 * firmware: they are kept, and brought up to date here.
 *
 *	ac online		offline, or no line: the machine does not say
 *	battery 87		percent, of all batteries together
 *	state discharging	charging, full, idle
 *	minutes 95		until it is empty, or full
 *	temperature 54		degrees, the warmest of the sensors
 *	lid open		closed
 *
 * A line is absent when its fact is not known.
 */
#include "acpi.h"
#include "accommon.h"

#include <stdio.h>
#include <string.h>

#include "service.h"

#define MAX_BATTERIES	4
#define MAX_ZONES	8

#define BATTERY_MS	15000
#define TEMP_MS		10000

#define EMPTY_PERCENT	3		/* on battery: time to go */

#define UNKNOWN		0xffffffffU

/* _BST's state */
#define BST_DISCHARGING	1
#define BST_CHARGING	2

static struct battery {
	ACPI_HANDLE h;
	int known;		/* the sheet has been read */
	int milliamps;		/* mAh and mA, not mWh and mW */
	UINT32 design, full;
	UINT32 mv;		/* the design's voltage */
} batteries[MAX_BATTERIES];
static int nbatteries;

static struct zone {
	ACPI_HANDLE h;
	int critical;		/* degrees; 0: none */
} zones[MAX_ZONES];
static int nzones;

static ACPI_HANDLE mains, lid;

/* The facts; -1: not known. */
static int ac = -1, percent = -1, minutes = -1, degrees = -1, lid_closed = -1;
static const char *state;

static uint64_t battery_at, temp_at;
static int empty_seen, hot_seen, going;

static int lid_sleeps, asleep;
static int lid_was = -1;		/* at the look before */
static uint64_t asleep_since;

/*
 * Sleep: the lid is shut, no program runs, and the processors halt between
 * the drivers' interrupts.  The machine's own deep sleep (S3) is not used:
 * it takes the power from the video card, and nobody but its firmware could
 * start that again.  The hold is renewed at every tick and ends by itself if
 * this service does.
 */
#define HOLD_MS		(5 * POWER_TICK_MS)

static void
go_to_sleep(void)
{
	if (asleep || going)
		return;
	asleep = 1;
	asleep_since = now_ms();
	say("the lid is shut, sleeping\n");
	hold_programs(HOLD_MS);
}

static void
wake_up(const char *why)
{
	if (!asleep)
		return;
	asleep = 0;
	hold_programs(0);
	say("%s, awake after %lu s\n", why,
	    (unsigned long)((now_ms() - asleep_since) / 1000));
	battery_at = temp_at = 0;	/* what is known is old */
}

/* The programs are needed to go in order. */
static void
go_off(const char *why)
{
	if (going)
		return;
	wake_up(why);
	going = 1;
	power_off(why);
}

static int
number(ACPI_HANDLE h, char *name, UINT64 *val)
{
	ACPI_OBJECT obj;
	ACPI_BUFFER buf = { sizeof(obj), &obj };

	if (ACPI_FAILURE(AcpiEvaluateObjectTyped(h, name, NULL, &buf,
	    ACPI_TYPE_INTEGER)))
		return -1;
	*val = obj.Integer.Value;
	return 0;
}

/* A method's package of at least n elements, to be freed, or NULL. */
static ACPI_OBJECT *
package(ACPI_HANDLE h, char *name, unsigned n)
{
	ACPI_BUFFER buf = { ACPI_ALLOCATE_BUFFER, NULL };
	ACPI_OBJECT *o;

	if (ACPI_FAILURE(AcpiEvaluateObject(h, name, NULL, &buf)))
		return NULL;
	if ((o = buf.Pointer) == NULL)
		return NULL;
	if (o->Type != ACPI_TYPE_PACKAGE || o->Package.Count < n) {
		AcpiOsFree(o);
		return NULL;
	}
	return o;
}

static UINT32
element(const ACPI_OBJECT *o, unsigned i)
{
	const ACPI_OBJECT *e = &o->Package.Elements[i];

	return e->Type == ACPI_TYPE_INTEGER ? (UINT32)e->Integer.Value :
	    UNKNOWN;
}

/* The battery's data sheet: in the newer form, or the older. */
static void
battery_sheet(struct battery *b)
{
	ACPI_OBJECT *o;
	unsigned at = 1;

	if ((o = package(b->h, "_BIX", 7)) == NULL) {
		at = 0;
		if ((o = package(b->h, "_BIF", 5)) == NULL)
			return;
	}
	b->milliamps = element(o, at + 0) == 1;
	b->design = element(o, at + 1);
	b->full = element(o, at + 2);
	b->mv = element(o, at + 4);
	b->known = 1;
	AcpiOsFree(o);
}

static int
battery_there(const struct battery *b)
{
	UINT64 sta;

	/* No _STA: the device is there, and so is the battery. */
	return number(b->h, "_STA", &sta) != 0 || (sta & 0x10) != 0;
}

static uint64_t
milliwatts(const struct battery *b, uint64_t v, UINT32 mv)
{
	if (!b->milliamps)
		return v;
	if (b->mv != UNKNOWN && b->mv != 0)
		mv = b->mv;
	if (mv == UNKNOWN || mv == 0)
		mv = 11100;
	return v * mv / 1000;
}

static void
read_battery(void)
{
	uint64_t have = 0, full = 0, rate = 0, v;
	int i, seen = 0, charging = 0, discharging = 0, rated = 0;
	ACPI_OBJECT *o;
	UINT64 psr;
	UINT32 st, cap, r, mv;

	ac = mains != NULL && number(mains, "_PSR", &psr) == 0 ? psr == 1 : -1;

	for (i = 0; i < nbatteries; i++) {
		struct battery *b = &batteries[i];

		if (!battery_there(b)) {
			b->known = 0;	/* the next one is another */
			continue;
		}
		if (!b->known)
			battery_sheet(b);
		if (!b->known || (o = package(b->h, "_BST", 4)) == NULL)
			continue;
		st = element(o, 0);
		r = element(o, 1);
		cap = element(o, 2);
		mv = element(o, 3);
		AcpiOsFree(o);

		v = b->full != UNKNOWN && b->full != 0 ? b->full : b->design;
		if (cap == UNKNOWN || v == UNKNOWN || v == 0)
			continue;
		if (cap > v)		/* one that is new, or badly measured */
			cap = (UINT32)v;
		seen++;
		have += milliwatts(b, cap, mv);
		full += milliwatts(b, v, mv);
		if (st != UNKNOWN && (st & BST_DISCHARGING))
			discharging = 1;
		else if (st != UNKNOWN && (st & BST_CHARGING))
			charging = 1;
		/* Some give the current of a discharge as a negative number of
		 * sixteen bits. */
		if (r != UNKNOWN && r > 0x7fff && r <= 0xffff &&
		    b->milliamps)
			r = 0x10000 - r;
		if (r != UNKNOWN && r != 0) {
			rate += milliwatts(b, r, mv);
			rated = 1;
		}
	}

	percent = minutes = -1;
	state = NULL;
	if (seen == 0 || full == 0) {
		empty_seen = 0;
		return;
	}
	percent = (int)((have * 100 + full / 2) / full);
	if (discharging)
		state = "discharging";
	else if (charging)
		state = "charging";
	else
		state = percent >= 95 ? "full" : "idle";
	if (rated && rate > 0 && (charging || discharging)) {
		v = (discharging ? have : full - have) * 60 / rate;
		if (v < 100 * 60)
			minutes = (int)v;
	}

	/*
	 * Better to go in order than to fall.  Twice, because a battery that
	 * has just been put in, or a controller that is just waking up, may
	 * answer zero once.
	 */
	if (discharging && ac != 1 && percent <= EMPTY_PERCENT) {
		if (++empty_seen >= 2)
			go_off("the battery is empty");
	} else
		empty_seen = 0;
}

static void
read_temperature(void)
{
	UINT64 v;
	int i, t, max = -1, hot = 0;

	for (i = 0; i < nzones; i++) {
		if (number(zones[i].h, "_TMP", &v) != 0)
			continue;
		t = (int)((v & 0xffffffff) / 10) - 273;
		/* A zone that has no sensor behind it says 0 K or 0 C, or
		 * something that is no temperature. */
		if (t <= 0 || t > 150)
			continue;
		if (t > max)
			max = t;
		if (zones[i].critical != 0 && t >= zones[i].critical)
			hot = 1;
	}
	if (amd_temperature(&t) == 0 && t > 0 && t < 150 && t > max)
		max = t;
	degrees = max;

	if (!hot)
		hot_seen = 0;
	else if (++hot_seen >= 2)
		go_off("it is too hot");
}

static void
read_lid(void)
{
	UINT64 v;

	lid_closed = lid != NULL && number(lid, "_LID", &v) == 0 ? v == 0 : -1;
}

static void
tell(void)
{
	static char last[256];
	char text[256];
	size_t n = 0;

#define LINE(...) \
	n += snprintf(text + n, sizeof(text) - n, __VA_ARGS__)
	text[0] = '\0';
	if (ac != -1)
		LINE("ac %s\n", ac ? "online" : "offline");
	if (percent != -1)
		LINE("battery %d\n", percent);
	if (state != NULL)
		LINE("state %s\n", state);
	if (minutes != -1)
		LINE("minutes %d\n", minutes);
	if (degrees != -1)
		LINE("temperature %d\n", degrees);
	if (lid_closed != -1)
		LINE("lid %s\n", lid_closed ? "closed" : "open");
#undef LINE
	if (strcmp(text, last) != 0) {
		strcpy(last, text);
		publish(text);
	}
}

/*
 * The devices' own news.  Only the time of the next look is moved: a device
 * may report ten times in a row.
 */
static void
on_battery(ACPI_HANDLE h, UINT32 value, void *context)
{
	int i;

	(void)context;
	for (i = 0; i < nbatteries; i++)
		if (batteries[i].h == h && value != 0x80)
			batteries[i].known = 0;	/* another sheet */
	battery_at = 0;
}

static void
on_zone(ACPI_HANDLE h, UINT32 value, void *context)
{
	(void)h;
	(void)value;
	(void)context;
	temp_at = 0;
}

static void
on_lid(ACPI_HANDLE h, UINT32 value, void *context)
{
	(void)h;
	(void)value;
	(void)context;
	read_lid();		/* and see lid_moved() */
}

static void ACPI_SYSTEM_XFACE
button_pressed(void *context)
{
	(void)context;
	if (asleep)
		wake_up("the power button");
	else
		go_off("the power button");
}

static UINT32 ACPI_SYSTEM_XFACE
on_fixed_button(void *context)
{
	AcpiOsExecute(OSL_NOTIFY_HANDLER, button_pressed, context);
	return ACPI_INTERRUPT_HANDLED;
}

static void
on_button(ACPI_HANDLE h, UINT32 value, void *context)
{
	(void)h;
	if (value == 0x80)
		button_pressed(context);
}

static ACPI_STATUS
add_battery(ACPI_HANDLE h, UINT32 level, void *context, void **ret)
{
	(void)level;
	(void)context;
	(void)ret;
	if (nbatteries < MAX_BATTERIES) {
		batteries[nbatteries++].h = h;
		AcpiInstallNotifyHandler(h, ACPI_ALL_NOTIFY, on_battery, NULL);
	}
	return AE_OK;
}

static ACPI_STATUS
add_mains(ACPI_HANDLE h, UINT32 level, void *context, void **ret)
{
	(void)level;
	(void)context;
	(void)ret;
	if (mains == NULL) {
		mains = h;
		AcpiInstallNotifyHandler(h, ACPI_ALL_NOTIFY, on_battery, NULL);
	}
	return AE_OK;
}

static ACPI_STATUS
add_lid(ACPI_HANDLE h, UINT32 level, void *context, void **ret)
{
	(void)level;
	(void)context;
	(void)ret;
	if (lid == NULL) {
		lid = h;
		AcpiInstallNotifyHandler(h, ACPI_ALL_NOTIFY, on_lid, NULL);
	}
	return AE_OK;
}

static ACPI_STATUS
add_button(ACPI_HANDLE h, UINT32 level, void *context, void **ret)
{
	(void)level;
	(void)context;
	(void)ret;
	AcpiInstallNotifyHandler(h, ACPI_ALL_NOTIFY, on_button, NULL);
	return AE_OK;
}

static ACPI_STATUS
add_zone(ACPI_HANDLE h, UINT32 level, void *context, void **ret)
{
	UINT64 v;

	(void)level;
	(void)context;
	(void)ret;
	if (nzones < MAX_ZONES) {
		struct zone *z = &zones[nzones++];

		z->h = h;
		if (number(h, "_CRT", &v) == 0) {
			z->critical = (int)((v & 0xffffffff) / 10) - 273;
			/* Not a limit that a working machine could pass. */
			if (z->critical < 70 || z->critical > 150)
				z->critical = 0;
		}
		AcpiInstallNotifyHandler(h, ACPI_ALL_NOTIFY, on_zone, NULL);
	}
	return AE_OK;
}

void
power_init(int sleeps)
{
	lid_sleeps = sleeps;
	AcpiGetDevices("PNP0C0A", add_battery, NULL, NULL);
	AcpiGetDevices("ACPI0003", add_mains, NULL, NULL);
	AcpiGetDevices("PNP0C0D", add_lid, NULL, NULL);
	AcpiGetDevices("PNP0C0C", add_button, NULL, NULL);
	AcpiWalkNamespace(ACPI_TYPE_THERMAL, ACPI_ROOT_OBJECT, 16, add_zone,
	    NULL, NULL, NULL);
	if (ACPI_SUCCESS(AcpiInstallFixedEventHandler(ACPI_EVENT_POWER_BUTTON,
	    on_fixed_button, NULL)))
		AcpiEnableEvent(ACPI_EVENT_POWER_BUTTON, 0);

	say("%d batter%s, mains %s, lid %s, %d thermal zone%s\n", nbatteries,
	    nbatteries == 1 ? "y" : "ies", mains ? "known" : "unknown",
	    lid ? "known" : "unknown", nzones, nzones == 1 ? "" : "s");
	power_tick();
}

/*
 * Only the movement counts: a machine that was started with its lid shut, or
 * woken by its button, is wanted so.  A lid that cannot be read any more is
 * no reason to sleep on.
 */
static void
lid_moved(void)
{
	if (lid_closed == 1 && lid_was == 0 && lid_sleeps && !asleep) {
		if (going_down())
			return;		/* and look again, should it stay */
		go_to_sleep();
	}
	if (lid_closed != 1 && asleep)
		wake_up("the lid is open");
	if (lid_closed != -1)
		lid_was = lid_closed;
}

/* After an event: what it has marked as old. */
void
power_news(void)
{
	uint64_t now = now_ms();

	lid_moved();
	if (now >= battery_at) {
		battery_at = now + (asleep ? 4 : 1) * BATTERY_MS;
		read_battery();
	}
	if (now >= temp_at) {
		temp_at = now + TEMP_MS;
		read_temperature();
	}
	tell();
}

void
power_tick(void)
{
	/* An event that got lost is found here, two seconds late. */
	ec_queries();
	read_lid();
	power_news();
	if (asleep)
		hold_programs(HOLD_MS);
}
