/*
XGPU_VULKAN_MEMORY.C

The device's memory by use (xgpu_vulkan_memory.h). A device that ran out of
memory, with "no memory for a buffer" and a count of the pipelines made,
did not say what held it; now the line says each use's bytes, at the end of
a map's preparation and whenever an allocation of the device's fails.
*/

#include "xgpu_vulkan_memory.h"

#include <stdio.h>
#include <string.h>

static const char *const use_names[XGPU_MEMORY_USES] =
{
	"core", "texture store", "ray-traced lighting", "ray queries (whole blocks)",
};

const char *xgpu_memory_use_name(int use)
{
	return use >= 0 && use < XGPU_MEMORY_USES ? use_names[use] : "unknown";
}

void xgpu_memory_count(struct xgpu_memory_counts *counts, int use, int device_local, int64_t bytes)
{
	if (use < 0 || use >= XGPU_MEMORY_USES)
		return;
	__atomic_add_fetch(&counts->bytes[use][device_local != 0], bytes, __ATOMIC_RELAXED);
}

/* a byte count as megabytes, "under 1 MB" where it has some but not one */
static size_t megabytes(char *text, size_t size, int64_t bytes)
{
	if (bytes > 0 && bytes < (1 << 20))
		return (size_t)snprintf(text, size, "under 1 MB");
	return (size_t)snprintf(text, size, "%lld MB", (long long)(bytes >> 20));
}

void xgpu_memory_format(const struct xgpu_memory_counts *counts, const char *why, int have_budget, uint64_t usage,
	uint64_t budget, uint64_t blocks, char *text, size_t size)
{
	size_t used;
	int use, listed = 0;

	if (!size)
		return;
	if (have_budget)
		used = (size_t)snprintf(text, size, "vulkan: device memory: %s: %llu of %llu MB used (budget), the core's blocks "
			"%llu MB:", why, (unsigned long long)(usage >> 20), (unsigned long long)(budget >> 20),
			(unsigned long long)(blocks >> 20));
	else
		used = (size_t)snprintf(text, size, "vulkan: device memory: %s: the heap's %llu MB (no budget told), the core's "
			"blocks %llu MB:", why, (unsigned long long)(budget >> 20), (unsigned long long)(blocks >> 20));
	for (use = 0; use < XGPU_MEMORY_USES && used < size; use++)
	{
		int64_t device = __atomic_load_n(&counts->bytes[use][1], __ATOMIC_RELAXED);
		int64_t host = __atomic_load_n(&counts->bytes[use][0], __ATOMIC_RELAXED);
		char device_text[32], host_text[32];

		if (!device && !host)
			continue;
		megabytes(device_text, sizeof(device_text), device);
		megabytes(host_text, sizeof(host_text), host);
		listed++;
		if (!host)
			used += (size_t)snprintf(text + used, size - used, " %s %s,", xgpu_memory_use_name(use), device_text);
		else if (!device)
			/* (all in the host's memory) */
			used += (size_t)snprintf(text + used, size - used, " %s %s (host),", xgpu_memory_use_name(use), host_text);
		else
			used += (size_t)snprintf(text + used, size - used, " %s %s (+%s host),", xgpu_memory_use_name(use),
				device_text, host_text);
	}
	if (used >= size)
		used = size - 1;
	if (!listed && used)
		/* (no use has any: the line ends there) */
		snprintf(text + used, size - used, " none");
	else if (used && text[used - 1] == ',')
		text[used - 1] = 0;
}
