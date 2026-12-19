/*
MEMORY_TEST.C

The device memory line (xgpu_vulkan_memory.c) over made-up counts: bytes
counted and given back by use, the uses with less than a megabyte as "under
1 MB", the uses with nothing left out, the host's bytes beside the device's
or alone, a device that tells its budget and one that does not, a count
with nothing in it, and a line that does not fit.
*/

#include "../xgpu_vulkan_memory.c"
#include <assert.h>

#define MB (1024ll * 1024)

int main(void)
{
	struct xgpu_memory_counts counts;
	char text[768], small[64];
	int use;

	/* a count with nothing in it: the line says so, and nothing else is changed */
	memset(&counts, 0, sizeof(counts));
	xgpu_memory_format(&counts, "the map prepared", 1, 0, 6000ull << 20, 0, text, sizeof(text));
	printf("%s\n", text);
	assert(strstr(text, "the map prepared: 0 of 6000 MB used (budget), the core's blocks 0 MB: none"));
	for (use = 0; use < XGPU_MEMORY_USES; use++)
		assert(counts.bytes[use][0] == 0 && counts.bytes[use][1] == 0);

	/* taken and given back */
	xgpu_memory_count(&counts, XGPU_MEMORY_CORE, 1, 800 * MB);
	xgpu_memory_count(&counts, XGPU_MEMORY_TEXTURES, 1, 900 * MB);
	xgpu_memory_count(&counts, XGPU_MEMORY_TEXTURES, 0, 12 * MB);
	xgpu_memory_count(&counts, XGPU_MEMORY_LT2, 1, 600 * MB);
	xgpu_memory_count(&counts, XGPU_MEMORY_LT2, 1, -100 * MB);
	xgpu_memory_count(&counts, XGPU_MEMORY_RT, 1, 200 * 1024);
	/* a use that does not exist is not counted anywhere */
	xgpu_memory_count(&counts, XGPU_MEMORY_USES, 1, 5 * MB);
	xgpu_memory_count(&counts, -1, 1, 5 * MB);
	assert(counts.bytes[XGPU_MEMORY_LT2][1] == 500 * MB);
	xgpu_memory_format(&counts, "an allocation of 512 MB failed", 1, 3012ull << 20, 5800ull << 20, 1200ull << 20,
		text, sizeof(text));
	printf("%s\n", text);
	assert(strstr(text, "an allocation of 512 MB failed: 3012 of 5800 MB used (budget), the core's blocks 1200 MB:"));
	assert(strstr(text, " core 800 MB,"));
	assert(strstr(text, " texture store 900 MB (+12 MB host),"));
	assert(strstr(text, " ray-traced lighting 500 MB"));
	/* (200 KB is under a megabyte, not 0 MB) */
	assert(strstr(text, " ray queries (whole blocks) under 1 MB"));
	assert(!strstr(text, " 0 MB"));
	assert(text[strlen(text) - 1] != ',');

	/* a use with bytes in the host's memory alone */
	memset(&counts, 0, sizeof(counts));
	xgpu_memory_count(&counts, XGPU_MEMORY_TEXTURES, 0, 12 * MB);
	xgpu_memory_format(&counts, "the map prepared", 1, 0, 6000ull << 20, 0, text, sizeof(text));
	printf("%s\n", text);
	assert(strstr(text, " texture store 12 MB (host)"));
	assert(!strstr(text, " core "));
	/* (a count below zero, a bug, is not hidden) */
	xgpu_memory_count(&counts, XGPU_MEMORY_CORE, 1, -3 * MB);
	xgpu_memory_format(&counts, "x", 1, 0, 6000ull << 20, 0, text, sizeof(text));
	assert(strstr(text, " core -3 MB,"));
	xgpu_memory_count(&counts, XGPU_MEMORY_CORE, 1, 3 * MB);
	xgpu_memory_count(&counts, XGPU_MEMORY_TEXTURES, 0, -12 * MB);
	for (use = 0; use < XGPU_MEMORY_USES; use++)
		assert(counts.bytes[use][0] == 0 && counts.bytes[use][1] == 0);

	/* a megabyte is 1 MB, a byte less is under 1 MB */
	memset(&counts, 0, sizeof(counts));
	xgpu_memory_count(&counts, XGPU_MEMORY_CORE, 1, MB);
	xgpu_memory_count(&counts, XGPU_MEMORY_RT, 1, MB - 1);
	xgpu_memory_format(&counts, "x", 1, 0, 6000ull << 20, 0, text, sizeof(text));
	assert(strstr(text, " core 1 MB,") && strstr(text, " ray queries (whole blocks) under 1 MB"));
	xgpu_memory_count(&counts, XGPU_MEMORY_CORE, 1, -MB);
	xgpu_memory_count(&counts, XGPU_MEMORY_RT, 1, -(MB - 1));

	/* a device without VK_EXT_memory_budget: the heap's size, no usage */
	xgpu_memory_format(&counts, "the map prepared", 0, 0, 8192ull << 20, 0, text, sizeof(text));
	printf("%s\n", text);
	assert(strstr(text, "the heap's 8192 MB (no budget told), the core's blocks 0 MB:"));
	assert(!strstr(text, "used (budget)"));

	/* a line too long for its text is cut, ended, and within the size */
	xgpu_memory_format(&counts, "the map prepared", 1, 3012ull << 20, 5800ull << 20, 1200ull << 20, small, sizeof(small));
	assert(strlen(small) < sizeof(small));
	xgpu_memory_format(&counts, "x", 1, 0, 0, 0, small, 0);
	assert(!strcmp(xgpu_memory_use_name(XGPU_MEMORY_RT), "ray queries (whole blocks)"));
	assert(!strcmp(xgpu_memory_use_name(99), "unknown"));

	printf("memory_test: ok\n");
	return 0;
}
