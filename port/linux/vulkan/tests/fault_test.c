/*
FAULT_TEST.C

A lost device's report (xgpu_vulkan_fault.c) over made-up reports: the
markers' and checkpoints' numbering, a marker named by the work it was
written for, the driver's fault description with its addresses and vendor
codes, a device that gives none of them (the report is empty), and a report
larger than the text it is written into.
*/

#include "../xgpu_vulkan_fault.c"
#include <assert.h>

struct work
{
	uint32_t serial;
	const char *name;
};

/* the slots as they stand: submission 7's work 0 and 1, submission 8's work 0 */
static void name_of(void *context, uint32_t serial, uint32_t work, char *text, size_t size)
{
	static const struct work works[] = { { 7, "ce_lt2_primary" }, { 7, "the scene's builds" }, { 8, "ce_lt2_primary" } };
	unsigned index, seen = 0;

	(void)context;
	for (index = 0; index < sizeof(works) / sizeof(works[0]); index++)
		if (works[index].serial == serial && seen++ == work)
			snprintf(text, size, "%s (submission %u)", works[index].name, (unsigned)serial);
}

static void print(const char *label, const char *text, unsigned lines)
{
	printf("%s: %u line(s)\n%s", label, lines, text);
}

int main(void)
{
	struct xgpu_fault_report report;
	char text[4096], small[96];
	unsigned lines, dropped = 0;
	uint32_t marker;

	/* the numbering: a work's number and the submission's serial survive, the
	serial's high bits are dropped, a work past the list is unnamed */
	marker = xgpu_fault_marker(7, 1);
	assert(xgpu_fault_marker_serial(marker) == 7 && xgpu_fault_marker_work(marker) == 1);
	marker = xgpu_fault_marker(0x12345678ull, 0);
	assert(xgpu_fault_marker_serial(marker) == 0x345678u && xgpu_fault_marker_work(marker) == 0);
	assert(xgpu_fault_marker_work(xgpu_fault_marker(9, 254)) == XGPU_FAULT_UNNAMED);
	assert(xgpu_fault_marker_work(xgpu_fault_marker(9, XGPU_FAULT_UNNAMED)) == XGPU_FAULT_UNNAMED);
	assert(xgpu_fault_marker_work(0) == XGPU_FAULT_UNNAMED);
	assert(xgpu_fault_marker(9, 0) != 0);

	/* negative control: a device with none of the extensions has nothing to say */
	memset(&report, 0, sizeof(report));
	lines = xgpu_fault_format(&report, name_of, NULL, text, sizeof(text), NULL);
	print("no extensions", text, lines);
	assert(lines == 0 && !text[0]);

	/* AMD's markers: begun the second work of 7, every command before the first of 7 done */
	report.have_markers = 1;
	report.begun = xgpu_fault_marker(7, 1);
	report.done = xgpu_fault_marker(7, 0);
	lines = xgpu_fault_format(&report, name_of, NULL, text, sizeof(text), NULL);
	print("markers", text, lines);
	assert(lines == 1);
	assert(strstr(text, "last step begun: the scene's builds (submission 7)"));
	assert(strstr(text, "finished: ce_lt2_primary (submission 7)"));

	/* markers written and nothing reached yet; a marker of a submission whose slot was reused */
	report.begun = report.done = 0;
	lines = xgpu_fault_format(&report, name_of, NULL, text, sizeof(text), NULL);
	assert(strstr(text, "begun: nothing; every command before it finished: nothing"));
	report.begun = xgpu_fault_marker(99, 0);
	report.done = xgpu_fault_marker(8, XGPU_FAULT_UNNAMED);
	lines = xgpu_fault_format(&report, name_of, NULL, text, sizeof(text), NULL);
	print("reused slot", text, lines);
	assert(strstr(text, "begun: work 0 of submission 99"));
	assert(strstr(text, "finished: an unnamed step of submission 8"));

	/* NVIDIA's checkpoints: one a stage */
	memset(&report, 0, sizeof(report));
	report.have_checkpoints = 1;
	report.checkpoint_count = 3;
	report.checkpoints[0].stage = 0x1;
	report.checkpoints[0].marker = xgpu_fault_marker(8, 0);
	report.checkpoints[1].stage = 0x2000;
	report.checkpoints[1].marker = xgpu_fault_marker(7, 1);
	report.checkpoints[2].stage = 0x800;
	report.checkpoints[2].marker = xgpu_fault_marker(7, 0);
	lines = xgpu_fault_format(&report, name_of, NULL, text, sizeof(text), NULL);
	print("checkpoints", text, lines);
	assert(lines == 3);
	assert(strstr(text, "checkpoints: the last step begun: ce_lt2_primary (submission 8)"));
	assert(strstr(text, "checkpoints: every command before it finished: the scene's builds (submission 7)"));
	assert(strstr(text, "ce_lt2_primary (submission 7) at stage 0x800"));
	report.checkpoint_count = 0;
	lines = xgpu_fault_format(&report, name_of, NULL, text, sizeof(text), NULL);
	assert(lines == 1 && strstr(text, "none reached"));

	/* VK_EXT_device_fault's description, an address and two vendor codes */
	memset(&report, 0, sizeof(report));
	{
		static const char description[] = "Fault in GFX: page fault";
		report.description = description;
	}
	report.address_count = 1;
	report.addresses[0].address = 0x7f0012340000ull;
	report.addresses[0].precision = 0x1000;
	report.addresses[0].type = 2;
	report.vendor_count = 2;
	report.vendors[0].description = "GCVM_L2_PROTECTION_FAULT_STATUS";
	report.vendors[0].code = 0x1c;
	report.vendors[0].data = 0xdeadbeefull;
	report.vendors[1].description = NULL;
	lines = xgpu_fault_format(&report, name_of, NULL, text, sizeof(text), NULL);
	print("fault", text, lines);
	assert(lines == 4);
	assert(strstr(text, "the device's fault: Fault in GFX: page fault\n"));
	assert(strstr(text, "address 0x7f0012340000 (+-0x1000), kind 2"));
	assert(strstr(text, "GCVM_L2_PROTECTION_FAULT_STATUS (code 0x1c, data 0xdeadbeef)"));
	/* a description the driver left empty */
	report.description = "";
	report.address_count = report.vendor_count = 0;
	lines = xgpu_fault_format(&report, name_of, NULL, text, sizeof(text), NULL);
	assert(lines == 1 && strstr(text, "(no description)"));

	/* all three, in order: markers, checkpoints, the fault */
	report.have_markers = report.have_checkpoints = 1;
	report.begun = report.done = xgpu_fault_marker(7, 0);
	report.checkpoint_count = 1;
	report.checkpoints[0].stage = 0x1;
	report.checkpoints[0].marker = xgpu_fault_marker(7, 0);
	lines = xgpu_fault_format(&report, name_of, NULL, text, sizeof(text), NULL);
	assert(lines == 3);
	assert(strstr(text, "markers") < strstr(text, "checkpoints") && strstr(text, "checkpoints") < strstr(text, "fault"));

	/* a text too small: only whole lines, ended with a newline, nothing past the size */
	lines = xgpu_fault_format(&report, name_of, NULL, small, sizeof(small), &dropped);
	print("small", small, lines);
	assert(lines < 3 && strlen(small) < sizeof(small));
	assert(dropped == 3 - lines);
	assert(!small[0] || small[strlen(small) - 1] == '\n');
	assert(xgpu_fault_format(&report, name_of, NULL, small, 0, NULL) == 0);

	/* the line, its newline and the terminating zero fit exactly, or one byte short: nothing
	is written past the size (a canary after the buffer) */
	{
		struct { char text[64]; char canary[16]; } boxed;
		struct xgpu_fault_report one;
		char reference[256];
		size_t length, exact;
		unsigned count;

		memset(&one, 0, sizeof(one));
		one.description = "page fault";
		xgpu_fault_format(&one, name_of, NULL, reference, sizeof(reference), NULL);
		length = strlen(reference);
		assert(length > 2 && reference[length - 1] == '\n');
		/* (length counts the newline: the line is length - 1) */
		for (exact = length - 1; exact <= length + 2; exact++)
		{
			memset(&boxed, 'C', sizeof(boxed));
			count = xgpu_fault_format(&one, name_of, NULL, boxed.text, exact, &dropped);
			assert(boxed.text[exact] == 'C' || exact >= sizeof(boxed.text));
			assert(memchr(boxed.canary, 'C', sizeof(boxed.canary)) == boxed.canary);
			assert(exact < length + 1 ? count == 0 && dropped == 1 && !boxed.text[0] :
				count == 1 && dropped == 0 && !strcmp(boxed.text, reference));
			printf("size %zu for a line of %zu: %u line(s), %u dropped\n", exact, length - 1, count, dropped);
		}
	}

	/* what the device is made with: the fault's description wherever the device has it, the
	record of the work begun and finished only with the setting, and a device with none of the
	extensions gets none (its extension list and chain are as before) */
	{
		struct xgpu_fault_plan plan;

		xgpu_fault_plan(&plan, NULL, 0x10de, 1, 1, 1);
		assert(plan.fault == 1 && plan.checkpoints == 0 && plan.markers == 0);
		xgpu_fault_plan(&plan, "", 0x10de, 1, 1, 1);
		assert(plan.fault == 1 && plan.checkpoints == 0 && plan.markers == 0);
		xgpu_fault_plan(&plan, "0", 0x1002, 1, 1, 1);
		assert(plan.fault == 1 && plan.checkpoints == 0 && plan.markers == 0);
		xgpu_fault_plan(&plan, "1", 0x10de, 1, 1, 1);
		assert(plan.fault == 1 && plan.checkpoints == 1 && plan.markers == 0);
		xgpu_fault_plan(&plan, "1", 0x1002, 1, 1, 1);
		assert(plan.fault == 1 && plan.checkpoints == 0 && plan.markers == 1);
		xgpu_fault_plan(&plan, "1", 0x10de, 1, 0, 1);
		assert(plan.checkpoints == 0 && plan.markers == 1);
		xgpu_fault_plan(&plan, "1", 0x1002, 0, 0, 0);
		assert(plan.fault == 0 && plan.checkpoints == 0 && plan.markers == 0);
		xgpu_fault_plan(&plan, NULL, 0x1002, 0, 1, 1);
		assert(plan.fault == 0 && plan.checkpoints == 0 && plan.markers == 0);
		xgpu_fault_plan(&plan, NULL, 0x10de, 1, 0, 0);
		assert(plan.fault == 1 && plan.checkpoints == 0 && plan.markers == 0);
	}

	/* the hang watch: the setting's value, and a fake clock's waits and verdict (xgpu_hang_*) */
	{
		const uint64_t stall = 10000000000ull;
		double limit, clock, progressed;
		uint64_t waited;
		int hung;

		assert(xgpu_hang_limit(NULL) == 0.0 && xgpu_hang_limit("") == 0.0 && xgpu_hang_limit("0") == 0.0);
		assert(xgpu_hang_limit("-5") == 0.0 && xgpu_hang_limit("soon") == 0.0 && xgpu_hang_limit("nan") == 0.0);
		assert(xgpu_hang_limit("15") == 15.0 && xgpu_hang_limit("2.5") == 2.5);

		/* off: never expired however long, and the wait is the stall's, whatever the time */
		assert(!xgpu_hang_expired(0.0, 0.0) && !xgpu_hang_expired(0.0, 1e9) && !xgpu_hang_expired(0.0, -1.0));
		assert(xgpu_hang_wait_ns(0.0, 0.0, stall) == stall && xgpu_hang_wait_ns(0.0, 1e9, stall) == stall);
		/* a clock run for a day with the GPU finishing nothing: not hung, ever */
		for (limit = 0.0, clock = 0.0, hung = 0; clock < 86400.0; clock += xgpu_hang_wait_ns(limit, clock, stall) / 1e9)
			hung |= xgpu_hang_expired(limit, clock);
		assert(!hung);

		/* on: expired at the limit and not before; the waits end where it falls */
		assert(!xgpu_hang_expired(15.0, 14.999) && xgpu_hang_expired(15.0, 15.0) && xgpu_hang_expired(15.0, 100.0));
		assert(xgpu_hang_wait_ns(15.0, 0.0, stall) == stall);
		assert(xgpu_hang_wait_ns(15.0, 10.0, stall) == 5000000000ull);
		assert(xgpu_hang_wait_ns(15.0, 14.9995, stall) == 1000000ull);
		assert(xgpu_hang_wait_ns(15.0, 15.0, stall) == 1000000ull && xgpu_hang_wait_ns(15.0, 99.0, stall) == 1000000ull);
		/* (a stall shorter than a millisecond is not made longer) */
		assert(xgpu_hang_wait_ns(15.0, 99.0, 500000ull) == 500000ull);
		/* (a time that is not a number, or a limit without an end, never an endless or huge wait) */
		assert(xgpu_hang_wait_ns(15.0, strtod("nan", NULL), stall) == 1000000ull);
		assert(xgpu_hang_wait_ns(1e300, 0.0, stall) == stall);

		/* a fake clock, the wait run as serial_wait runs it: the GPU finishes nothing; the verdict comes at 15 s,
		after waits of 10 s and 5 s */
		limit = 15.0;
		clock = progressed = 0.0;
		waited = 0;
		for (hung = 0; !hung && clock < 100.0; )
		{
			clock += xgpu_hang_wait_ns(limit, clock - progressed, stall) / 1e9;
			waited++;
			hung = xgpu_hang_expired(limit, clock - progressed);
		}
		assert(hung && waited == 2 && clock == 15.0);
		/* the GPU finishing something by the second wait's end (the timeline moved, as the check
		there sees) starts the count again: the verdict at 30 s, not at 15 */
		clock = progressed = 0.0;
		waited = 0;
		for (hung = 0; !hung && clock < 100.0; )
		{
			clock += xgpu_hang_wait_ns(limit, clock - progressed, stall) / 1e9;
			waited++;
			if (waited == 2)
				progressed = clock;
			hung = xgpu_hang_expired(limit, clock - progressed);
		}
		assert(hung && clock == 30.0);
		printf("hang: verdict at %.1f s after %llu waits\n", clock, (unsigned long long)waited);
	}

	/* the watcher's count (xgpu_hang_watch_*) over a fake clock */
	{
		struct xgpu_hang_watch watch;

		/* off: nothing flagged or reported however long, and nothing counted */
		memset(&watch, 0, sizeof(watch));
		xgpu_hang_watch_wait(&watch, 0.0, 1);
		assert(xgpu_hang_watch_timeout(&watch, 1e9) == XGPU_HANG_NONE);
		assert(xgpu_hang_watch_timeout(&watch, 2e9) == XGPU_HANG_NONE && !watch.flagged && !watch.waiting);
		xgpu_hang_watch_finished(&watch, 5.0);
		assert(watch.progressed == 0.0);

		/* on: the count starts where the first wait begins, and is not restarted by waiting on */
		memset(&watch, 0, sizeof(watch));
		watch.limit = 15.0;
		xgpu_hang_watch_wait(&watch, 100.0, 7);
		assert(watch.progressed == 100.0 && watch.waiting == 7);
		xgpu_hang_watch_wait(&watch, 110.0, 7);
		assert(watch.progressed == 100.0);
		assert(xgpu_hang_watch_timeout(&watch, 114.9) == XGPU_HANG_NONE);
		/* flagged once at the limit */
		assert(xgpu_hang_watch_timeout(&watch, 115.0) == XGPU_HANG_FLAG && watch.flagged);
		assert(xgpu_hang_watch_timeout(&watch, 115.05) == XGPU_HANG_NONE);
		/* the flag not taken up by the render thread for the grace: the watcher reports, and reports again if asked */
		assert(xgpu_hang_watch_timeout(&watch, 116.9) == XGPU_HANG_NONE);
		assert(xgpu_hang_watch_timeout(&watch, 117.0) == XGPU_HANG_REPORT);
		assert(xgpu_hang_watch_timeout(&watch, 200.0) == XGPU_HANG_REPORT);

		/* the GPU finishing a submission starts the count again, and takes the flag down */
		xgpu_hang_watch_finished(&watch, 118.0);
		assert(watch.progressed == 118.0 && !watch.flagged);
		xgpu_hang_watch_wait(&watch, 119.0, 8);
		assert(watch.progressed == 118.0);
		assert(xgpu_hang_watch_timeout(&watch, 132.9) == XGPU_HANG_NONE);
		assert(xgpu_hang_watch_timeout(&watch, 133.0) == XGPU_HANG_FLAG);

		/* idle (nothing submitted is waited for): the old count is forgotten, a new one starts with the next
		wait, not at the old time */
		xgpu_hang_watch_idle(&watch);
		assert(!watch.waiting && !watch.flagged);
		xgpu_hang_watch_wait(&watch, 500.0, 9);
		assert(watch.progressed == 500.0);
		assert(xgpu_hang_watch_timeout(&watch, 510.0) == XGPU_HANG_NONE);
		assert(xgpu_hang_watch_timeout(&watch, 515.0) == XGPU_HANG_FLAG);
		printf("hang watch: flagged and reported as the clock says\n");
	}

	printf("fault_test: ok\n");
	return 0;
}
