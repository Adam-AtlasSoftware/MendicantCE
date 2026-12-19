/*
MOD_SKIN_PLAN_TEST.C

What the Vulkan renderer keeps of a mod's model's skinning
(xgpu_vulkan_mod_skin_plan.c) without Vulkan or a GPU
(tools/test_mod_skin_vulkan.py): the parts' joints kept by key, kept as
they are when sent again alike, replaced when not, let go by a PART of
none and the least recently drawn put out for another past the most; the
draws that are the named part's (their vertex stream 0 in its vertices by
the mirror, a palette given) and none else (another segment, before or
past it, between its vertices, of another stride, a part whose joints were
never kept or let go, no palette, the draws of dynamic vertices: no
place); the rings' ranges, free once the GPU is past their submission;
and a draw's skinning: once a submission for each palette, and by the
frame before's palette where it is given (of the palette's bones, until
the next palette), else the draws' positions of the frame before their
own; none counted where a ring has no room (the draw then by its nodes).
*/

#include "../xgpu_vulkan_mod_skin_plan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition) \
	do \
	{ \
		if (!(condition)) \
		{ \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

static struct mod_skin_plan plan;
static int released;

static void release(struct mod_skin_plan_part *part, void *context)
{
	(void)part;
	(void)context;
	released++;
}

static unsigned char joints[3000 * 12];
static float palette[4][12];

static void records_case(void)
{
	struct mod_skin_plan_part *part;
	uint32_t first = 99;

	memset(&plan, 0, sizeof(plan));
	plan.release = release;
	plan.draw_segment = -1;
	/* a part's joints kept; sent again alike, kept (not released) */
	CHECK(mod_skin_plan_record(&plan, 0, 0x1000, 100, joints, -1, 0, 1));
	CHECK(plan.part_count == 1 && plan.parts[0].count == 100);
	plan.parts[0].buffer = &plan;
	CHECK(mod_skin_plan_record(&plan, 0, 0x1000, 100, joints, -1, 0, 2));
	CHECK(plan.part_count == 1 && plan.parts[0].buffer == &plan && !released);
	/* the palette and the part drawn: its draws found */
	CHECK(mod_skin_plan_record(&plan, 1, 0, 4, palette, -1, 0, 2));
	CHECK(plan.bones == 4 && plan.palette_number == 1);
	CHECK(mod_skin_plan_record(&plan, 2, 0x1000, 100, NULL, 3, 0x400, 2));
	part = mod_skin_plan_drawn(&plan, 3, 0x400, 32, 100 * 32, &first);
	CHECK(part && part->key == 0x1000 && first == 0);
	/* (a draw of its vertices from the 10th, of 90) */
	part = mod_skin_plan_drawn(&plan, 3, 0x400 + 10 * 32, 32, 90 * 32, &first);
	CHECK(part && first == 10);
	/* none else: past its vertices, before them, between, another segment,
	another stride, no place (dynamic vertices), the last vertex's bytes past */
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400 + 10 * 32, 32, 91 * 32, &first));
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400 + 100 * 32, 32, 32, &first));
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400 - 32, 32, 32, &first));
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400 + 16, 32, 32, &first));
	CHECK(!mod_skin_plan_drawn(&plan, 4, 0x400, 32, 32, &first));
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400, 56, 56, &first));
	CHECK(!mod_skin_plan_drawn(&plan, -1, 0x400, 32, 32, &first));
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400, 32, 0, &first));
	/* a DRAW of no place: none of its draws found */
	CHECK(mod_skin_plan_record(&plan, 2, 0x1000, 100, NULL, -1, 0x400, 2));
	CHECK(!mod_skin_plan_drawn(&plan, -1, 0x400, 32, 32, &first) &&
		!mod_skin_plan_drawn(&plan, 3, 0x400, 32, 32, &first) && !mod_skin_plan_drawn(&plan, 3, 0, 32, 32, &first));
	/* a part named of another count than its joints': none */
	CHECK(mod_skin_plan_record(&plan, 2, 0x1000, 99, NULL, 3, 0x400, 2));
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400, 32, 32, &first));
	/* a part whose joints were never sent: none */
	CHECK(mod_skin_plan_record(&plan, 2, 0x2000, 100, NULL, 3, 0x400, 2));
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400, 32, 32, &first));
	/* the palette's end: none; a palette again: found again */
	CHECK(mod_skin_plan_record(&plan, 2, 0x1000, 100, NULL, 3, 0x400, 2));
	CHECK(mod_skin_plan_record(&plan, 1, 0, 0, NULL, -1, 0, 2));
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400, 32, 32, &first) && plan.palette_number == 2);
	CHECK(mod_skin_plan_record(&plan, 1, 0, 4, palette, -1, 0, 2));
	CHECK(mod_skin_plan_drawn(&plan, 3, 0x400, 32, 32, &first) && plan.palette_number == 3);
	/* the DRAW's end (key 0): none */
	CHECK(mod_skin_plan_record(&plan, 2, 0, 0, NULL, -1, 0, 2));
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400, 32, 32, &first));
	CHECK(mod_skin_plan_record(&plan, 2, 0x1000, 100, NULL, 3, 0x400, 2));
	/* other joints for the key (its model's skin read again): replaced */
	joints[5] = 7;
	CHECK(mod_skin_plan_record(&plan, 0, 0x1000, 100, joints, -1, 0, 3));
	CHECK(plan.part_count == 1 && released == 1 && plan.parts[0].joints[5] == 7 && !plan.parts[0].buffer);
	/* let go: none of its draws found */
	CHECK(mod_skin_plan_record(&plan, 0, 0x1000, 0, NULL, -1, 0, 4));
	CHECK(plan.part_count == 0 && released == 2);
	CHECK(!mod_skin_plan_drawn(&plan, 3, 0x400, 32, 32, &first));
	mod_skin_plan_clear(&plan);
}

/* more parts than are kept: the least recently drawn put out */
static void many_case(void)
{
	uint32_t index;

	memset(&plan, 0, sizeof(plan));
	plan.release = release;
	released = 0;
	for (index = 0; index < MOD_SKIN_PLAN_PARTS; index++)
		CHECK(mod_skin_plan_record(&plan, 0, 0x10000 + index, 3, joints, -1, 0, 10 + index));
	CHECK(plan.part_count == MOD_SKIN_PLAN_PARTS && !released);
	/* (the first drawn since: the second is the least recently) */
	plan.parts[0].used = 5000;
	CHECK(mod_skin_plan_record(&plan, 0, 0x90000, 3, joints, -1, 0, 6000));
	CHECK(plan.part_count == MOD_SKIN_PLAN_PARTS && released == 1);
	for (index = 0; index < plan.part_count; index++)
		CHECK(plan.parts[index].key != 0x10001);
	mod_skin_plan_clear(&plan);
	CHECK(released == 1 + MOD_SKIN_PLAN_PARTS && !plan.part_count);
}

static void ring_case(void)
{
	struct mod_skin_plan_ring ring;
	uint32_t a, b, c, d;

	memset(&ring, 0, sizeof(ring));
	ring.size = 1000;
	/* submission 1 takes 400, aligned; submission 2 400 more */
	CHECK(mod_skin_plan_ring_take(&ring, 300, 16, 1, 0, &a) && a == 0);
	CHECK(mod_skin_plan_ring_take(&ring, 100, 16, 1, 0, &b) && b == 304);
	CHECK(mod_skin_plan_ring_take(&ring, 400, 16, 2, 0, &c) && c == 416);
	/* no room until the GPU is past submission 1 */
	CHECK(!mod_skin_plan_ring_take(&ring, 300, 16, 3, 0, &d));
	/* past it: taken from the start, before submission 2's */
	CHECK(mod_skin_plan_ring_take(&ring, 300, 16, 3, 1, &d) && d == 0);
	/* (none up to the tail itself, 404, the end of submission 1's) */
	CHECK(!mod_skin_plan_ring_take(&ring, 100, 16, 3, 1, &d));
	CHECK(mod_skin_plan_ring_take(&ring, 96, 16, 3, 1, &d) && d == 304);
	/* all past: empty again */
	CHECK(mod_skin_plan_ring_take(&ring, 1000, 16, 4, 3, &d) && d == 0);
	CHECK(!mod_skin_plan_ring_take(&ring, 1001, 16, 5, 4, &d));
	CHECK(!mod_skin_plan_ring_take(&ring, 0, 16, 5, 4, &d));
}

/* many submissions in flight: no more than the marks, and the ranges
taken never overlap one the GPU may still read */
static void marks_case(void)
{
	struct mod_skin_plan_ring ring;
	static uint32_t taken_at[5000], taken_bytes[5000];
	uint64_t serial;
	uint32_t at;

	memset(&ring, 0, sizeof(ring));
	ring.size = 100000;
	for (serial = 1; serial <= MOD_SKIN_PLAN_RING_MARKS; serial++)
		CHECK(mod_skin_plan_ring_take(&ring, 10, 16, serial, 0, &at));
	CHECK(!mod_skin_plan_ring_take(&ring, 10, 16, serial, 0, &at));
	/* (the same submission's again: its mark's) */
	CHECK(mod_skin_plan_ring_take(&ring, 10, 16, serial - 1, 0, &at));
	memset(&ring, 0, sizeof(ring));
	ring.size = 4096;
	/* submissions of a few ranges each, the GPU four behind */
	for (serial = 1; serial < 5000; serial++)
	{
		uint64_t completed = serial > 4 ? serial - 4 : 0;
		uint32_t bytes = 16 + (uint32_t)(serial * 37 % 300);
		uint64_t other;

		if (!mod_skin_plan_ring_take(&ring, bytes, 16, serial, completed, &at))
			continue;
		CHECK(at + bytes <= ring.size);
		taken_at[serial] = at;
		taken_bytes[serial] = bytes;
		for (other = completed + 1; other < serial; other++)
		{
			if (taken_bytes[other])
				CHECK(at + bytes <= taken_at[other] || taken_at[other] + taken_bytes[other] <= at);
		}
	}
}

static float before[4][12];

/* a part's draws skinned: by this frame's palette and the frame before's */
static void skin_case(void)
{
	struct mod_skin_plan_ring palettes, skinned;
	struct mod_skin_plan_work work;
	struct mod_skin_plan_part *part;
	uint32_t first;

	memset(&plan, 0, sizeof(plan));
	memset(&palettes, 0, sizeof(palettes));
	memset(&skinned, 0, sizeof(skinned));
	palettes.size = 4096;
	skinned.size = 100 * 32 * 16;
	plan.draw_segment = -1;
	before[1][3] = 0.5f;
	CHECK(mod_skin_plan_record(&plan, 0, 0x1000, 100, joints, -1, 0, 1));
	CHECK(mod_skin_plan_record(&plan, 1, 0, 4, palette, -1, 0, 1));
	CHECK(mod_skin_plan_record(&plan, 2, 0x1000, 100, NULL, 3, 0x400, 1));
	part = mod_skin_plan_drawn(&plan, 3, 0x400, 32, 100 * 32, &first);
	CHECK(part != NULL);
	if (!part)
		return;
	/* no frame before's: one job, its positions of the frame before its own */
	CHECK(mod_skin_plan_skin(&plan, part, &palettes, &skinned, 1, 0, &work));
	CHECK(work.jobs == 1 && work.job[0].kind == 0 && work.job[0].palette_write && work.job[0].bones == 4);
	CHECK(work.job[0].palette == (const float (*)[12])plan.palette && work.previous_at == work.at &&
		work.at == work.job[0].out_at);
	/* (again in the submission: nothing to run, the same place) */
	first = work.at;
	CHECK(mod_skin_plan_skin(&plan, part, &palettes, &skinned, 1, 0, &work) && !work.jobs && work.at == first);
	/* the frame before's given: skinned by it too, apart, its palette
	written once */
	CHECK(mod_skin_plan_record(&plan, 1, 0, 4, palette, -1, 0, 2));
	CHECK(mod_skin_plan_record(&plan, 3, 0, 4, before, -1, 0, 2));
	CHECK(plan.previous_bones == 4 && plan.previous[1][3] == 0.5f);
	CHECK(mod_skin_plan_skin(&plan, part, &palettes, &skinned, 2, 1, &work));
	CHECK(work.jobs == 2 && work.job[1].kind == 1 && work.job[1].palette_write &&
		work.job[1].palette == (const float (*)[12])plan.previous);
	CHECK(work.previous_at == work.job[1].out_at && work.at == work.job[0].out_at && work.at != work.previous_at);
	CHECK(work.job[0].palette_at != work.job[1].palette_at);
	CHECK(mod_skin_plan_skin(&plan, part, &palettes, &skinned, 2, 1, &work) && !work.jobs &&
		work.previous_at != work.at);
	/* another part of the model, by the same palettes: skinned apart, the
	palettes where the first part's skinning wrote them */
	{
		struct mod_skin_plan_work other;
		struct mod_skin_plan_part *second;
		uint32_t palette_at = 0, previous_at = 0;

		CHECK(mod_skin_plan_skin(&plan, part, &palettes, &skinned, 2, 1, &work));
		palette_at = plan.palette_ring_at;
		previous_at = plan.previous_ring_at;
		CHECK(palette_at != previous_at);
		CHECK(mod_skin_plan_record(&plan, 0, 0x2000, 50, joints, -1, 0, 2));
		CHECK(mod_skin_plan_record(&plan, 2, 0x2000, 50, NULL, 3, 0x8000, 2));
		second = mod_skin_plan_drawn(&plan, 3, 0x8000, 32, 50 * 32, &first);
		CHECK(second != NULL && second != part);
		if (second)
		{
			CHECK(mod_skin_plan_skin(&plan, second, &palettes, &skinned, 2, 1, &other) && other.jobs == 2);
			CHECK(!other.job[0].palette_write && !other.job[1].palette_write);
			CHECK(other.job[0].palette_at == palette_at && other.job[1].palette_at == previous_at);
			CHECK(other.at != work.at && other.previous_at != work.previous_at && other.at != other.previous_at);
		}
		CHECK(mod_skin_plan_record(&plan, 2, 0x1000, 100, NULL, 3, 0x400, 2));
		part = mod_skin_plan_drawn(&plan, 3, 0x400, 32, 100 * 32, &first);
		CHECK(part != NULL);
		if (!part)
			return;
	}
	/* a new submission: both again */
	CHECK(mod_skin_plan_skin(&plan, part, &palettes, &skinned, 3, 2, &work) && work.jobs == 2);
	/* the next palette: no frame before's until it is given; one of other
	bones is none */
	CHECK(mod_skin_plan_record(&plan, 1, 0, 4, palette, -1, 0, 3));
	CHECK(!plan.previous_bones);
	CHECK(mod_skin_plan_record(&plan, 3, 0, 3, before, -1, 0, 3));
	CHECK(!plan.previous_bones);
	CHECK(mod_skin_plan_skin(&plan, part, &palettes, &skinned, 3, 2, &work) && work.jobs == 1 &&
		work.previous_at == work.at);
	/* room for this frame's skinning but not the frame before's: FALSE,
	nothing counted as skinned, and none of the palettes' places kept for
	the next */
	memset(&skinned, 0, sizeof(skinned));
	skinned.size = 100 * 32 * 2 - 100;
	CHECK(mod_skin_plan_record(&plan, 1, 0, 4, palette, -1, 0, 4));
	CHECK(mod_skin_plan_record(&plan, 3, 0, 4, before, -1, 0, 4));
	CHECK(!mod_skin_plan_skin(&plan, part, &palettes, &skinned, 4, 3, &work));
	CHECK(part->skinned_palette != plan.palette_number && part->previous_palette != plan.palette_number);
	CHECK(plan.palette_ring_number != plan.palette_number && plan.previous_ring_number != plan.palette_number);
	/* (a ring of room, the GPU past them: both run, both palettes written) */
	skinned.size = 100 * 32 * 16;
	CHECK(mod_skin_plan_skin(&plan, part, &palettes, &skinned, 5, 4, &work) && work.jobs == 2 &&
		work.job[0].palette_write && work.job[1].palette_write);
	/* no palette: none */
	CHECK(mod_skin_plan_record(&plan, 1, 0, 0, NULL, -1, 0, 6));
	CHECK(!mod_skin_plan_skin(&plan, part, &palettes, &skinned, 6, 5, &work));
	mod_skin_plan_clear(&plan);
	CHECK(!plan.previous_bones);
}

int main(void)
{
	skin_case();
	records_case();
	many_case();
	ring_case();
	marks_case();
	if (failures)
		printf("%d failed\n", failures);
	return failures != 0;
}
