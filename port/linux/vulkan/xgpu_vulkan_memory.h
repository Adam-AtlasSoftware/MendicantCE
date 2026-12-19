/*
XGPU_VULKAN_MEMORY.H

What holds the Vulkan device's memory (xgpu_vulkan_memory.c): the bytes of
each use, counted as they are allocated and given back, and said in
halo.log as one line. No Vulkan here, so that the line can be tested over
made-up counts (tests/memory_test.c).
*/
#ifndef XGPU_VULKAN_MEMORY_H
#define XGPU_VULKAN_MEMORY_H

#include <stddef.h>
#include <stdint.h>

enum xgpu_memory_use
{
	/* the targets, the buffers, the uploads: what no other use names */
	XGPU_MEMORY_CORE,
	/* the texture store's images */
	XGPU_MEMORY_TEXTURES,
	/* the ray-traced lighting's images and buffers (lt2) */
	XGPU_MEMORY_LT2,
	/* the ray queries' acceleration structures, their scratch and what they read */
	XGPU_MEMORY_RT,
	XGPU_MEMORY_USES
};

struct xgpu_memory_counts
{
	/* each use's bytes: [0] in memory the device-local heap does not hold
	(the host's), [1] in the device-local heap */
	int64_t bytes[XGPU_MEMORY_USES][2];
};

/* bytes taken (> 0) or given back (< 0) by a use; safe from any thread */
void xgpu_memory_count(struct xgpu_memory_counts *counts, int use, int device_local, int64_t bytes);

const char *xgpu_memory_use_name(int use);

/* The line for halo.log, in text (cut to size): why it is said, what the
driver says of the device-local heap (VK_EXT_memory_budget: have_budget; the
bytes the game uses of it and the budget the driver allows it, else the
heap's size as budget and no usage), the bytes in the core's blocks (the
images share them; the core's count is their parts, the ray queries' their
whole blocks), and each use's device-local megabytes (and host megabytes)
where it has any, "under 1 MB" where it has less than one. */
void xgpu_memory_format(const struct xgpu_memory_counts *counts, const char *why, int have_budget, uint64_t usage,
	uint64_t budget, uint64_t blocks, char *text, size_t size);

#endif
