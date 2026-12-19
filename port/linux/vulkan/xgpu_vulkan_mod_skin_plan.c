/*
XGPU_VULKAN_MOD_SKIN_PLAN.C

What the Vulkan renderer keeps of a mod's model's skinning, without Vulkan
(xgpu_vulkan_mod_skin_plan.h).
*/

#include "xgpu_vulkan_mod_skin_plan.h"

#include <stdlib.h>
#include <string.h>

/* (xgpu_stream.h's MOD_SKIN kinds) */
#define PLAN_PART 0u
#define PLAN_PALETTE 1u
#define PLAN_DRAW 2u
#define PLAN_PREVIOUS 3u

static struct mod_skin_plan_part *part_find(struct mod_skin_plan *plan, uint32_t key)
{
	uint32_t index;

	for (index = 0; key && index < plan->part_count; index++)
	{
		if (plan->parts[index].key == key)
			return &plan->parts[index];
	}
	return NULL;
}

/* a part let go: the renderer's of it too, its place taken by the last */
static void part_release(struct mod_skin_plan *plan, struct mod_skin_plan_part *part)
{
	if (plan->release)
		plan->release(part, plan->context);
	free(part->joints);
	*part = plan->parts[--plan->part_count];
	memset(&plan->parts[plan->part_count], 0, sizeof(plan->parts[0]));
}

int mod_skin_plan_record(struct mod_skin_plan *plan, uint32_t kind, uint32_t key, uint32_t count, const void *data,
	int32_t segment, uint32_t offset, uint64_t serial)
{
	struct mod_skin_plan_part *part;

	if (kind == PLAN_PALETTE)
	{
		plan->bones = data && count <= MOD_SKIN_PLAN_BONES ? count : 0;
		if (plan->bones)
			memcpy(plan->palette, data, (size_t)plan->bones * MOD_SKIN_PLAN_BONE_BYTES);
		/* (the frame before's none until it is given) */
		plan->previous_bones = 0;
		plan->palette_number++;
		if (!plan->palette_number)
			plan->palette_number = 1;
		return 1;
	}
	if (kind == PLAN_PREVIOUS)
	{
		/* (of the palette's bones, or none) */
		plan->previous_bones = data && count && count == plan->bones ? count : 0;
		if (plan->previous_bones)
			memcpy(plan->previous, data, (size_t)plan->previous_bones * MOD_SKIN_PLAN_BONE_BYTES);
		plan->palette_number++;
		if (!plan->palette_number)
			plan->palette_number = 1;
		return 1;
	}
	if (kind == PLAN_DRAW)
	{
		plan->draw_key = key;
		plan->draw_count = key ? count : 0;
		plan->draw_segment = key ? segment : -1;
		plan->draw_offset = key && segment >= 0 ? offset : 0;
		return 1;
	}
	if (kind != PLAN_PART || !key)
		return 1;
	part = part_find(plan, key);
	/* (sent again as it was: the stream begun again, a frame played again) */
	if (part && count && data && part->count == count &&
		!memcmp(part->joints, data, (size_t)count * MOD_SKIN_PLAN_JOINT_BYTES))
		return 1;
	if (part)
		part_release(plan, part);
	/* (count 0: let go) */
	if (!count || !data)
		return 1;
	if (plan->part_count == MOD_SKIN_PLAN_PARTS)
	{
		struct mod_skin_plan_part *oldest = &plan->parts[0];
		uint32_t index;

		for (index = 1; index < plan->part_count; index++)
		{
			if (plan->parts[index].used < oldest->used)
				oldest = &plan->parts[index];
		}
		part_release(plan, oldest);
	}
	part = &plan->parts[plan->part_count];
	memset(part, 0, sizeof(*part));
	part->joints = malloc((size_t)count * MOD_SKIN_PLAN_JOINT_BYTES);
	if (!part->joints)
		return 0;
	memcpy(part->joints, data, (size_t)count * MOD_SKIN_PLAN_JOINT_BYTES);
	part->key = key;
	part->count = count;
	part->used = serial;
	plan->part_count++;
	return 1;
}

struct mod_skin_plan_part *mod_skin_plan_drawn(struct mod_skin_plan *plan, int32_t segment, uint32_t offset,
	uint32_t stride, uint32_t bytes, uint32_t *first)
{
	struct mod_skin_plan_part *part;
	uint32_t into;

	if (!plan->bones || !plan->draw_key || plan->draw_segment < 0 || segment != plan->draw_segment ||
		stride != MOD_SKIN_PLAN_VERTEX_BYTES || offset < plan->draw_offset || !bytes)
		return NULL;
	into = offset - plan->draw_offset;
	if (into % MOD_SKIN_PLAN_VERTEX_BYTES || into / MOD_SKIN_PLAN_VERTEX_BYTES >= plan->draw_count ||
		bytes > (plan->draw_count - into / MOD_SKIN_PLAN_VERTEX_BYTES) * MOD_SKIN_PLAN_VERTEX_BYTES)
		return NULL;
	part = part_find(plan, plan->draw_key);
	if (!part || part->count != plan->draw_count)
		return NULL;
	*first = into / MOD_SKIN_PLAN_VERTEX_BYTES;
	return part;
}

int mod_skin_plan_ring_take(struct mod_skin_plan_ring *ring, uint32_t bytes, uint32_t alignment, uint64_t serial,
	uint64_t completed, uint32_t *at)
{
	uint32_t start, last;

	/* (the submissions the GPU is past: their ranges free) */
	while (ring->mark_count && ring->mark_serial[ring->mark_first] <= completed)
	{
		ring->tail = ring->mark_head[ring->mark_first];
		ring->mark_first = (ring->mark_first + 1) % MOD_SKIN_PLAN_RING_MARKS;
		ring->mark_count--;
	}
	if (!ring->mark_count)
		ring->head = ring->tail = 0;
	last = (ring->mark_first + ring->mark_count + MOD_SKIN_PLAN_RING_MARKS - 1) % MOD_SKIN_PLAN_RING_MARKS;
	if (!bytes || bytes > ring->size ||
		(ring->mark_count == MOD_SKIN_PLAN_RING_MARKS && ring->mark_serial[last] != serial))
		return 0;
	start = (ring->head + alignment - 1) & ~(alignment - 1);
	/* (free: from the head to the end and from the start to the tail; or,
	wrapped, from the head to the tail; never up to the tail itself, which
	would be taken for an empty ring) */
	if (ring->head >= ring->tail)
	{
		if (start <= ring->size && bytes <= ring->size - start)
			*at = start;
		else if (bytes < ring->tail)
			*at = 0;
		else
			return 0;
	}
	else if (start < ring->tail && bytes < ring->tail - start)
		*at = start;
	else
		return 0;
	ring->head = *at + bytes;
	if (ring->mark_count && ring->mark_serial[last] == serial)
	{
		ring->mark_head[last] = ring->head;
	}
	else
	{
		last = (ring->mark_first + ring->mark_count) % MOD_SKIN_PLAN_RING_MARKS;
		ring->mark_serial[last] = serial;
		ring->mark_head[last] = ring->head;
		ring->mark_count++;
	}
	return 1;
}

int mod_skin_plan_skin(struct mod_skin_plan *plan, struct mod_skin_plan_part *part,
	struct mod_skin_plan_ring *palettes, struct mod_skin_plan_ring *skinned, uint64_t serial, uint64_t completed,
	struct mod_skin_plan_work *work)
{
	struct mod_skin_plan_work taken;
	uint32_t kinds = plan->previous_bones ? 2 : 1, kind, index;

	memset(&taken, 0, sizeof(taken));
	if (!plan->bones)
		return 0;
	for (kind = 0; kind < kinds; kind++)
	{
		struct mod_skin_plan_job *job;
		uint32_t *at = kind ? &taken.previous_at : &taken.at;

		/* (skinned so in this submission already) */
		if (!kind && part->skinned_serial == serial && part->skinned_palette == plan->palette_number)
		{
			*at = part->skinned_at;
			continue;
		}
		if (kind && part->previous_serial == serial && part->previous_palette == plan->palette_number)
		{
			*at = part->previous_at;
			continue;
		}
		job = &taken.job[taken.jobs++];
		job->kind = kind;
		job->palette = (const float (*)[12])(kind ? plan->previous : plan->palette);
		job->bones = plan->bones;
		/* (the palette in its ring, once a submission) */
		if (!kind && plan->palette_ring_number == plan->palette_number && plan->palette_ring_serial == serial)
			job->palette_at = plan->palette_ring_at;
		else if (kind && plan->previous_ring_number == plan->palette_number && plan->previous_ring_serial == serial)
			job->palette_at = plan->previous_ring_at;
		else if (mod_skin_plan_ring_take(palettes, plan->bones * MOD_SKIN_PLAN_BONE_BYTES, 16, serial, completed,
			&job->palette_at))
			job->palette_write = 1;
		else
			return 0;
		if (!mod_skin_plan_ring_take(skinned, part->count * MOD_SKIN_PLAN_VERTEX_BYTES, 256, serial, completed,
			&job->out_at))
			return 0;
		*at = job->out_at;
	}
	/* (no frame before's: the draws move with the camera alone) */
	if (kinds == 1)
		taken.previous_at = taken.at;
	/* (all had: counted as skinned, as the jobs will be) */
	for (index = 0; index < taken.jobs; index++)
	{
		const struct mod_skin_plan_job *job = &taken.job[index];

		if (!job->kind)
		{
			plan->palette_ring_number = plan->palette_number;
			plan->palette_ring_serial = serial;
			plan->palette_ring_at = job->palette_at;
			part->skinned_serial = serial;
			part->skinned_palette = plan->palette_number;
			part->skinned_at = job->out_at;
		}
		else
		{
			plan->previous_ring_number = plan->palette_number;
			plan->previous_ring_serial = serial;
			plan->previous_ring_at = job->palette_at;
			part->previous_serial = serial;
			part->previous_palette = plan->palette_number;
			part->previous_at = job->out_at;
		}
	}
	*work = taken;
	return 1;
}

void mod_skin_plan_clear(struct mod_skin_plan *plan)
{
	while (plan->part_count)
		part_release(plan, &plan->parts[plan->part_count - 1]);
	plan->bones = 0;
	plan->previous_bones = 0;
	plan->draw_key = 0;
	plan->draw_segment = -1;
}
