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

#endif
