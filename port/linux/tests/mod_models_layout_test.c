/*
MOD_MODELS_LAYOUT_TEST.C

Where a mod model's parts go in its geometry (port/linux/game/
mod_models_layout.h): over made-up models, that no part's vertices nor its
strip span two of the mirror's segments where they need not, that the parts
do not overlap, and, as the negative control, that a model that fits one
segment is laid out as it was before the placement: the parts' vertices one
after the other, then their strips, with no gap. Built by
tools/test_mod_models_layout.py.
*/

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "../game/mod_models_layout.h"

#define SEGMENT MOD_MODELS_SEGMENT_BYTES

/* the layout before the placement: every part's vertices, then every part's strip, packed */
static unsigned long stock(const struct mod_models_layout_part *parts, long count, unsigned long *vertex_offsets,
	unsigned long *strip_offsets)
{
	unsigned long offset = 0;
	long index;

	for (index = 0; index < count; index++)
	{
		vertex_offsets[index] = offset;
		offset += parts[index].vertex_bytes;
	}
	for (index = 0; index < count; index++)
	{
		strip_offsets[index] = offset;
		offset += parts[index].strip_bytes;
	}
	return offset;
}

static int spans(unsigned long offset, unsigned long bytes)
{
	return bytes && offset / SEGMENT != (offset + bytes - 1) / SEGMENT;
}

/* no block overlaps another */
static void check_disjoint(const struct mod_models_layout_part *parts, long count, const unsigned long *vertex_offsets,
	const unsigned long *strip_offsets, unsigned long total)
{
	long a, b;

	for (a = 0; a < count; a++)
	{
		assert(vertex_offsets[a] + parts[a].vertex_bytes <= total);
		assert(strip_offsets[a] + parts[a].strip_bytes <= total);
		for (b = 0; b < count; b++)
		{
			if (a != b)
			{
				assert(vertex_offsets[a] + parts[a].vertex_bytes <= vertex_offsets[b] ||
					vertex_offsets[b] + parts[b].vertex_bytes <= vertex_offsets[a]);
				assert(strip_offsets[a] + parts[a].strip_bytes <= strip_offsets[b] ||
					strip_offsets[b] + parts[b].strip_bytes <= strip_offsets[a]);
			}
			assert(vertex_offsets[a] + parts[a].vertex_bytes <= strip_offsets[b] ||
				strip_offsets[b] + parts[b].strip_bytes <= vertex_offsets[a]);
		}
	}
}

/* a model of the parts' sizes: laid out, and what it must be checked */
static unsigned long layout_checked(const struct mod_models_layout_part *parts, long count, unsigned long *alignment)
{
	unsigned long vertex_offsets[64], strip_offsets[64], total;
	long index;

	assert(count <= 64);
	total = mod_models_layout(parts, count, vertex_offsets, strip_offsets, alignment);
	check_disjoint(parts, count, vertex_offsets, strip_offsets, total);
	for (index = 0; index < count; index++)
	{
		/* (a block no longer than a segment spans none) */
		if (parts[index].vertex_bytes <= SEGMENT)
			assert(!spans(vertex_offsets[index], parts[index].vertex_bytes));
		if (parts[index].strip_bytes <= SEGMENT)
			assert(!spans(strip_offsets[index], parts[index].strip_bytes));
	}
	/* (the start's alignment: a power of two, at least a page, at most a segment) */
	assert(*alignment >= MOD_MODELS_ALIGNMENT_LEAST && *alignment <= SEGMENT && !(*alignment & (*alignment - 1)));
	if (total + 1 <= SEGMENT)
		assert(*alignment >= total + 1);
	return total;
}

int main(void)
{
	unsigned long alignment, total, offsets_a[64], offsets_b[64], stock_a[64], stock_b[64];
	long index;

	/* the placement of one block */
	assert(mod_models_layout_place(0, 100) == 0);
	assert(mod_models_layout_place(SEGMENT - 100, 100) == SEGMENT - 100);
	assert(mod_models_layout_place(SEGMENT - 99, 100) == SEGMENT);
	assert(mod_models_layout_place(SEGMENT - 1, 2) == SEGMENT);
	assert(mod_models_layout_place(SEGMENT + 5, 0) == SEGMENT + 5);
	/* a block of exactly a segment, at a nonzero offset, is moved to a segment's start (it fits one); at none, it stays */
	assert(mod_models_layout_place(1, SEGMENT) == SEGMENT);
	assert(mod_models_layout_place(SEGMENT - 1, SEGMENT) == SEGMENT);
	assert(mod_models_layout_place(0, SEGMENT) == 0);
	assert(mod_models_layout_place(SEGMENT, SEGMENT) == SEGMENT);
	{
		static const struct mod_models_layout_part whole[] = { { 100, 0 }, { SEGMENT, 2 }, { 7, 0 } };
		unsigned long vertex_offsets[3], strip_offsets[3], alignment;

		mod_models_layout(whole, 3, vertex_offsets, strip_offsets, &alignment);
		assert(vertex_offsets[0] == 0 && vertex_offsets[1] == SEGMENT && vertex_offsets[2] == 2 * SEGMENT);
		assert(!spans(vertex_offsets[1], SEGMENT));
	}
	/* the alignment: a page for a tiny model, and (the geometry is a byte more than its layout) the next power
	of two where the layout is exactly one */
	{
		static const struct mod_models_layout_part tiny[] = { { 32, 6 } };
		static const struct mod_models_layout_part exact[] = { { 4096 - 6, 6 } };
		unsigned long vertex_offsets[1], strip_offsets[1], alignment;

		mod_models_layout(tiny, 1, vertex_offsets, strip_offsets, &alignment);
		assert(alignment == 0x1000UL);
		assert(mod_models_layout(exact, 1, vertex_offsets, strip_offsets, &alignment) == 4096 && alignment == 0x2000UL);
	}
	/* a block longer than a segment spans them wherever it goes */
	assert(mod_models_layout_place(10, SEGMENT + 1) == 10);

	/* negative control: a model that fits a segment is laid out as before, byte for byte,
	whatever its parts' sizes (a first-person arms' remodel's, a small prop's, a single part's, and sizes of an odd
	byte: nothing is padded) */
	{
		static const struct mod_models_layout_part fits[][4] =
		{
			{ { 27000UL * 32, 40000 * 2 } },
			{ { 1000UL * 32, 2000 }, { 300UL * 32, 600 }, { 5UL * 32, 14 }, { 77UL * 32, 150 } },
			{ { 0, 0 }, { 32, 6 } },
			{ { 3UL * 1024 * 1024, 100000 }, { 100000, 20000 } },
			{ { 33, 6 }, { 8, 10 } },
		};
		static const long counts[] = { 1, 4, 2, 2, 2 };

		for (index = 0; index < 5; index++)
		{
			total = layout_checked(fits[index], counts[index], &alignment);
			assert(total == stock(fits[index], counts[index], stock_a, stock_b));
			mod_models_layout(fits[index], counts[index], offsets_a, offsets_b, &alignment);
			{
				long part;

				for (part = 0; part < counts[index]; part++)
					assert(offsets_a[part] == stock_a[part] && offsets_b[part] == stock_b[part]);
			}
			printf("fits a segment: model %ld, %lu bytes, as before, aligned to %lu\n", index, total, alignment);
		}
	}

	/* a heavy model, as the one that cost 6.5 ms a frame: a part of 120,000 vertices
	(32 bytes each) takes the first segment but 346 KB, so that the second part's
	vertices of 27,000 span the segment's end and are moved into the next */
	{
		static const struct mod_models_layout_part heavy[] =
		{
			{ 120000UL * 32, 300000 * 2 },
			{ 27000UL * 32, 70000 * 2 },
			{ 12000UL * 32, 30000 * 2 },
		};

		total = layout_checked(heavy, 3, &alignment);
		mod_models_layout(heavy, 3, offsets_a, offsets_b, &alignment);
		/* (the stock layout puts part 1's vertices across a segment) */
		stock(heavy, 3, stock_a, stock_b);
		assert(spans(stock_a[1], heavy[1].vertex_bytes) || spans(stock_a[2], heavy[2].vertex_bytes) ||
			spans(stock_b[0], heavy[0].strip_bytes) || spans(stock_b[1], heavy[1].strip_bytes));
		assert(alignment == SEGMENT);
		printf("heavy: %lu bytes (as before %lu), aligned to %lu\n", total, stock(heavy, 3, stock_a, stock_b), alignment);
		assert(total >= stock(heavy, 3, stock_a, stock_b));
	}

	/* many parts of assorted sizes, some past a segment: nothing overlaps, nothing that can fit spans */
	{
		struct mod_models_layout_part parts[64];
		unsigned long seed = 12345;
		long models;

		for (models = 0; models < 200; models++)
		{
			long count = 1 + (long)(seed % 64), part;

			for (part = 0; part < count; part++)
			{
				seed = seed * 1103515245UL + 12345UL;
				parts[part].vertex_bytes = ((seed >> 8) % (models % 7 ? 900000UL : 6000000UL)) & ~31UL;
				seed = seed * 1103515245UL + 12345UL;
				parts[part].strip_bytes = ((seed >> 8) % 400000UL) & ~1UL;
			}
			layout_checked(parts, count, &alignment);
		}
	}

	printf("mod_models_layout_test: ok\n");
	return 0;
}
