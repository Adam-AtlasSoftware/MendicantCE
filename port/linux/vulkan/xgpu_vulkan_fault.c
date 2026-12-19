/*
XGPU_VULKAN_FAULT.C

A lost device's report as text (xgpu_vulkan_fault.h). A lost device ended
the game with "the device was lost" and nothing more; now the driver's own
account of it (VK_EXT_device_fault, where the device has it) is logged beside
the named work of the submissions the GPU had not passed (xgpu_vulkan.c's
serial_stalled lists the same names), and with HALO_VULKAN_DEVICE_FAULT=1 the
last step begun and finished.
*/

#include "xgpu_vulkan_fault.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* VkPipelineStageFlagBits' */
#define STAGE_TOP_OF_PIPE 0x00000001u
#define STAGE_BOTTOM_OF_PIPE 0x00002000u

uint32_t xgpu_fault_marker(uint64_t serial, uint32_t work)
{
	return (uint32_t)((serial & 0xffffffu) << 8) | (work >= XGPU_FAULT_UNNAMED - 1 ? XGPU_FAULT_UNNAMED : work + 1);
}

uint32_t xgpu_fault_marker_serial(uint32_t marker)
{
	return marker >> 8;
}

/* the work's number, or XGPU_FAULT_UNNAMED */
uint32_t xgpu_fault_marker_work(uint32_t marker)
{
	uint32_t work = marker & 0xffu;

	return work ? (work == XGPU_FAULT_UNNAMED ? work : work - 1) : XGPU_FAULT_UNNAMED;
}

static void marker_text(uint32_t marker, xgpu_fault_work_name name, void *context, char *text, size_t size)
{
	uint32_t work = xgpu_fault_marker_work(marker);

	if (!marker)
		snprintf(text, size, "nothing");
	else if (work != XGPU_FAULT_UNNAMED && name)
	{
		text[0] = 0;
		name(context, xgpu_fault_marker_serial(marker), work, text, size);
		if (!text[0])
			snprintf(text, size, "work %u of submission %u", (unsigned)work, (unsigned)xgpu_fault_marker_serial(marker));
	}
	else
		snprintf(text, size, "an unnamed step of submission %u", (unsigned)xgpu_fault_marker_serial(marker));
}

/* one line appended where it fits whole */
static unsigned line_add(char *text, size_t size, size_t *used, unsigned lines, unsigned *dropped,
	const char *format, ...)
{
	va_list arguments;
	int wrote;

	va_start(arguments, format);
	wrote = vsnprintf(text + *used, size - *used, format, arguments);
	va_end(arguments);
	/* (the line, its newline and the terminating zero) */
	if (wrote < 0 || (size_t)wrote + 2 > size - *used)
	{
		text[*used] = 0;
		(*dropped)++;
		return lines;
	}
	*used += (size_t)wrote;
	text[(*used)++] = '\n';
	text[*used] = 0;
	return lines + 1;
}

void xgpu_fault_plan(struct xgpu_fault_plan *plan, const char *setting, uint32_t vendor, int has_fault,
	int has_checkpoints, int has_markers)
{
	int asked = setting && *setting && atoi(setting) != 0;

	plan->fault = has_fault != 0;
	plan->checkpoints = asked && vendor == 0x10de && has_checkpoints;
	plan->markers = asked && !plan->checkpoints && has_markers;
}

unsigned xgpu_fault_format(const struct xgpu_fault_report *report, xgpu_fault_work_name name, void *context,
	char *text, size_t size, unsigned *dropped_out)
{
	unsigned dropped = 0;
	char words[192];
	size_t used = 0;
	unsigned lines = 0;
	uint32_t index;

	if (dropped_out)
		*dropped_out = 0;
	if (!text || !size)
		return 0;
	text[0] = 0;
	if (report->have_markers)
	{
		char begun[192];

		marker_text(report->begun, name, context, begun, sizeof(begun));
		marker_text(report->done, name, context, words, sizeof(words));
		lines = line_add(text, size, &used, lines, &dropped, "the device's markers: the last step begun: %s; every command "
			"before it finished: %s", begun, words);
	}
	if (report->have_checkpoints)
	{
		if (!report->checkpoint_count)
			lines = line_add(text, size, &used, lines, &dropped, "the device's checkpoints: none reached");
		for (index = 0; index < report->checkpoint_count; index++)
		{
			marker_text(report->checkpoints[index].marker, name, context, words, sizeof(words));
			if (report->checkpoints[index].stage == STAGE_TOP_OF_PIPE)
				lines = line_add(text, size, &used, lines, &dropped, "the device's checkpoints: the last step begun: %s", words);
			else if (report->checkpoints[index].stage == STAGE_BOTTOM_OF_PIPE)
				lines = line_add(text, size, &used, lines, &dropped, "the device's checkpoints: every command before it finished: "
					"%s", words);
			else
				lines = line_add(text, size, &used, lines, &dropped, "the device's checkpoints: %s at stage 0x%x", words,
					(unsigned)report->checkpoints[index].stage);
		}
	}
	if (report->description)
	{
		lines = line_add(text, size, &used, lines, &dropped, "the device's fault: %s",
			report->description[0] ? report->description : "(no description)");
		for (index = 0; index < report->address_count && index < XGPU_FAULT_ADDRESSES; index++)
			lines = line_add(text, size, &used, lines, &dropped, "the device's fault: address 0x%llx (+-0x%llx), kind %d",
				(unsigned long long)report->addresses[index].address,
				(unsigned long long)report->addresses[index].precision, report->addresses[index].type);
		for (index = 0; index < report->vendor_count && index < XGPU_FAULT_VENDORS; index++)
			lines = line_add(text, size, &used, lines, &dropped, "the device's fault: %s (code 0x%llx, data 0x%llx)",
				report->vendors[index].description ? report->vendors[index].description : "",
				(unsigned long long)report->vendors[index].code, (unsigned long long)report->vendors[index].data);
	}
	if (dropped_out)
		*dropped_out = dropped;
	return lines;
}

double xgpu_hang_limit(const char *setting)
{
	double seconds;
	char *end;

	if (!setting || !*setting)
		return 0.0;
	seconds = strtod(setting, &end);
	/* (not above 0, or not a number: off) */
	return end != setting && seconds > 0.0 ? seconds : 0.0;
}

uint64_t xgpu_hang_wait_ns(double limit, double stalled_for, uint64_t stall_ns)
{
	double remaining_ns;

	if (!(limit > 0.0))
		return stall_ns;
	remaining_ns = (limit - stalled_for) * 1e9;
	/* (a limit passed, or a time that is not a number: the least) */
	if (!(remaining_ns >= 1e6))
		return stall_ns < 1000000ull ? stall_ns : 1000000ull;
	if (remaining_ns >= (double)stall_ns)
		return stall_ns;
	return (uint64_t)remaining_ns;
}

int xgpu_hang_expired(double limit, double stalled_for)
{
	return limit > 0.0 && stalled_for >= limit;
}

void xgpu_hang_watch_idle(struct xgpu_hang_watch *watch)
{
	watch->waiting = 0;
	watch->flagged = 0;
}

void xgpu_hang_watch_wait(struct xgpu_hang_watch *watch, double now, uint64_t next)
{
	if (!(watch->limit > 0.0))
		return;
	/* (a wait for the next submission, the GPU not having finished one in between, goes on with the count) */
	if (!watch->waiting)
		watch->progressed = now;
	watch->waiting = next;
}

void xgpu_hang_watch_finished(struct xgpu_hang_watch *watch, double now)
{
	if (!(watch->limit > 0.0))
		return;
	watch->progressed = now;
	watch->flagged = 0;
}

int xgpu_hang_watch_timeout(struct xgpu_hang_watch *watch, double now)
{
	if (!xgpu_hang_expired(watch->limit, now - watch->progressed))
		return XGPU_HANG_NONE;
	if (!watch->flagged)
	{
		watch->flagged = 1;
		watch->flagged_at = now;
		return XGPU_HANG_FLAG;
	}
	/* (a render thread that is waiting takes the flag up at its next look, a quarter of a second at most: one
	that has not for the grace is not looking, whether it is in a call into the driver or in a wait that does
	not return) */
	return now - watch->flagged_at >= XGPU_HANG_GRACE ? XGPU_HANG_REPORT : XGPU_HANG_NONE;
}
