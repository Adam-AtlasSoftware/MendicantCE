/*
XGPU_VULKAN_FAULT.H

A lost device's report (xgpu_vulkan_fault.c): what the driver says of the
fault (VK_EXT_device_fault), the last step it began and finished
(VK_AMD_buffer_marker's markers, VK_NV_device_diagnostic_checkpoints'
checkpoints), and the named work of the last submissions. No Vulkan here, so
that the text can be tested over made-up reports (tests/fault_test.c).
*/
#ifndef XGPU_VULKAN_FAULT_H
#define XGPU_VULKAN_FAULT_H

#include <stddef.h>
#include <stdint.h>

#define XGPU_FAULT_ADDRESSES 16
#define XGPU_FAULT_VENDORS 16

/* a marker written into the commands, or kept as a checkpoint, names one
named work of one submission: the low 24 bits of the submission's serial,
and the work's number in it plus one (0: no marker written, 255: a work
past those the submission names) */
#define XGPU_FAULT_UNNAMED 255u
uint32_t xgpu_fault_marker(uint64_t serial, uint32_t work);
uint32_t xgpu_fault_marker_serial(uint32_t marker);
uint32_t xgpu_fault_marker_work(uint32_t marker);

struct xgpu_fault_address
{
	uint64_t address, precision;
	/* VkDeviceFaultAddressTypeEXT's value */
	int type;
};

struct xgpu_fault_vendor
{
	const char *description;
	uint64_t code, data;
};

struct xgpu_fault_checkpoint
{
	uint32_t marker;
	/* VkPipelineStageFlagBits: top of the pipe, bottom of the pipe, or another stage */
	uint32_t stage;
};

/* what the device said, where it has the extensions; a field not filled in is zero */
struct xgpu_fault_report
{
	/* VK_EXT_device_fault: the description, NULL where the device could not give it */
	const char *description;
	struct xgpu_fault_address addresses[XGPU_FAULT_ADDRESSES];
	uint32_t address_count;
	struct xgpu_fault_vendor vendors[XGPU_FAULT_VENDORS];
	uint32_t vendor_count;
	/* VK_AMD_buffer_marker: the last marker written at the top of the pipe
	(the step begun) and at the bottom (every command before it finished);
	have_markers is 1 where the device writes them */
	int have_markers;
	uint32_t begun, done;
	/* VK_NV_device_diagnostic_checkpoints: one a stage, the last it reached;
	have_checkpoints is 1 where the device keeps them */
	int have_checkpoints;
	struct xgpu_fault_checkpoint checkpoints[16];
	uint32_t checkpoint_count;
};

/* a marker as words: the work it names (the report's own name for it, written
into text), or the serial alone where it names none; "nothing" for 0 */
typedef void (*xgpu_fault_work_name)(void *context, uint32_t serial, uint32_t work, char *text, size_t size);

/* the report as lines, each ended with a newline, in text (only whole lines:
one that does not fit is left out, with the lines after it that also do not);
the number of lines written, and in *dropped (unless NULL) the number left
out. name tells each marker's work */
unsigned xgpu_fault_format(const struct xgpu_fault_report *report, xgpu_fault_work_name name, void *context,
	char *text, size_t size, unsigned *dropped);

/* what a device is made with for a lost device's report: setting is
HALO_VULKAN_DEVICE_FAULT's value (NULL unset), vendor the device's PCI vendor
and has_* what the device lists. The fault's description is wanted wherever
the device has it (it is asked for only after a loss; what the enabled extension
costs a running device was not measured); the record of the work begun
and finished, which costs a little each submission, only with the setting:
NVIDIA's checkpoints on NVIDIA's cards, else AMD's markers. A device with none
of the extensions, or without the setting, gets none of the others. */
struct xgpu_fault_plan
{
	int fault, checkpoints, markers;
};
void xgpu_fault_plan(struct xgpu_fault_plan *plan, const char *setting, uint32_t vendor, int has_fault,
	int has_checkpoints, int has_markers);

/* A GPU that hangs (NVIDIA's driver, after a fault it recovers the channel from, has been seen
to end neither the wait for the GPU nor say the device is lost): the render thread's wait for a
submission is taken as a lost device when the GPU has finished nothing for HALO_VULKAN_HANG_SECONDS.
The setting's value in seconds: 0 (off) where it is unset, empty, not a number or not above 0 */
double xgpu_hang_limit(const char *setting);
/* the wait on the timeline's next length in nanoseconds: stall_ns, or less where the limit's end
falls sooner, given that the GPU has finished nothing for stalled_for seconds (never under a
millisecond); stall_ns where the limit is 0 (off) */
uint64_t xgpu_hang_wait_ns(double limit, double stalled_for, uint64_t stall_ns);
/* whether the GPU, having finished nothing for stalled_for seconds, is hung: never where the
limit is 0 */
int xgpu_hang_expired(double limit, double stalled_for);

/* What the watcher thread (which waits for each submission in turn, whatever the render thread is in)
makes of the waits that time out: kept here over a clock it is given, so that it can be tested. A GPU
that has finished nothing for the limit is first flagged (XGPU_HANG_FLAG: the render thread is told, and
reports it itself when it is waiting, at its next look); when the flag has stood XGPU_HANG_GRACE seconds
and the render thread has not taken it up (it is in a call into the driver, or a wait, that does not
return), the watcher reports (XGPU_HANG_REPORT; once the flag is up the answer is never XGPU_HANG_FLAG
again). The count starts
where the watcher begins to wait for a submission after being idle, and again with each submission
the GPU finishes. Without a limit (0), none of it does anything. */
#define XGPU_HANG_GRACE 2.0
enum { XGPU_HANG_NONE, XGPU_HANG_FLAG, XGPU_HANG_REPORT };
struct xgpu_hang_watch
{
	double limit, progressed, flagged_at;
	uint64_t waiting;
	int flagged;
};
/* nothing submitted is waited for */
void xgpu_hang_watch_idle(struct xgpu_hang_watch *watch);
/* about to wait for submission next */
void xgpu_hang_watch_wait(struct xgpu_hang_watch *watch, double now, uint64_t next);
/* the GPU finished a submission */
void xgpu_hang_watch_finished(struct xgpu_hang_watch *watch, double now);
/* a wait timed out */
int xgpu_hang_watch_timeout(struct xgpu_hang_watch *watch, double now);

#endif
