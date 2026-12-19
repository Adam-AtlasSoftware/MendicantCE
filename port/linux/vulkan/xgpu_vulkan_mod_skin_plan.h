/*
XGPU_VULKAN_MOD_SKIN_PLAN.H

What the Vulkan renderer keeps of a mod's model's skinning (xgpu_stream.h's
MOD_SKIN records; xgpu_vulkan_mod_skin.c draws by it), without Vulkan, so
that tools/test_mod_skin_vulkan.py checks it with no GPU: the parts' joints
by their keys, the palette of the draws that follow, the part they draw
and where the mirror holds its vertices; which draws are that part's (their
vertex stream 0 in its vertices); and the rings the palettes and the
skinned vertices of a submission take, each range free again once the
GPU is past the submission that took it.
*/

#ifndef __XGPU_VULKAN_MOD_SKIN_PLAN_H
#define __XGPU_VULKAN_MOD_SKIN_PLAN_H

#include <stdint.h>

/* the parts kept (the least recently drawn let go for another past it) */
#define MOD_SKIN_PLAN_PARTS 1024u
/* the most bones a palette has, and its bytes a bone (xgpu_stream.h's
XGPU_STREAM_MOD_SKIN_BONES, _MATRIX_BYTES) */
#define MOD_SKIN_PLAN_BONES 1024u
#define MOD_SKIN_PLAN_BONE_BYTES 48u
/* a compressed model vertex's bytes, and its joints' */
#define MOD_SKIN_PLAN_VERTEX_BYTES 32u
#define MOD_SKIN_PLAN_JOINT_BYTES 12u
/* the submissions a ring keeps ranges of at once */
#define MOD_SKIN_PLAN_RING_MARKS 64u

/* a part's joints (a PART record's), and the renderer's of it */
struct mod_skin_plan_part
{
	uint32_t key;
	uint32_t count;
	/* its joints (count of them, 12 bytes each, as the record had them) */
	unsigned char *joints;
	/* the submission it was last drawn in */
	uint64_t used;
	/* the renderer's (xgpu_vulkan_mod_skin.c): its buffer and set, made as
	it is first skinned; and its vertices skinned last: in submission
	skinned_serial, by palette skinned_palette, at skinned_at of the ring;
	and by that palette's frame before's (previous_*) */
	void *buffer;
	uint64_t set;
	uint64_t skinned_serial;
	uint32_t skinned_palette;
	uint32_t skinned_at;
	uint64_t previous_serial;
	uint32_t previous_palette;
	uint32_t previous_at;
};

/* a ring of a buffer: ranges taken in submissions, free once the GPU is
past the submission (marks: each submission's serial and the ring's head
after its last range) */
struct mod_skin_plan_ring
{
	uint32_t size, head, tail;
	uint32_t mark_first, mark_count;
	uint64_t mark_serial[MOD_SKIN_PLAN_RING_MARKS];
	uint32_t mark_head[MOD_SKIN_PLAN_RING_MARKS];
};

struct mod_skin_plan
{
	struct mod_skin_plan_part parts[MOD_SKIN_PLAN_PARTS];
	uint32_t part_count;
	/* the palette of the draws that follow (bones of it, 0 none) and its
	number (counted from 1: each PALETTE a new one) */
	float palette[MOD_SKIN_PLAN_BONES][12];
	uint32_t bones;
	uint32_t palette_number;
	/* the frame before's palette of the draws that follow, for their motion
	(a PREVIOUS's, of the palette's bones; 0 none: they move with the
	camera alone) */
	float previous[MOD_SKIN_PLAN_BONES][12];
	uint32_t previous_bones;
	/* the palette in the palettes' ring: its number, the submission, where;
	and the frame before's */
	uint32_t palette_ring_number;
	uint64_t palette_ring_serial;
	uint32_t palette_ring_at;
	uint32_t previous_ring_number;
	uint64_t previous_ring_serial;
	uint32_t previous_ring_at;
	/* the part the draws that follow draw (key 0 none), its vertices' count
	and where the mirror holds its first (segment -1 none) */
	uint32_t draw_key, draw_count;
	int32_t draw_segment;
	uint32_t draw_offset;
	/* the renderer's: a part's buffer and set let go (as it is replaced,
	let go or put out for another) */
	void (*release)(struct mod_skin_plan_part *part, void *context);
	void *context;
};

/* a MOD_SKIN record played (its kind, key, count, data, a DRAW's place),
in submission serial; FALSE if a part's joints could not be kept (no
memory: the part is drawn by its nodes) */
int mod_skin_plan_record(struct mod_skin_plan *plan, uint32_t kind, uint32_t key, uint32_t count, const void *data,
	int32_t segment, uint32_t offset, uint64_t serial);
/* the part a draw draws, if its vertex stream 0 (stride bytes a vertex,
bytes of them, at offset of the mirror's segment `segment`) is in the
vertices of the part the DRAW record named, and a palette is given: the
part, and the vertex of it the stream begins at (*first); NULL for any
other draw (drawn by its nodes) */
struct mod_skin_plan_part *mod_skin_plan_drawn(struct mod_skin_plan *plan, int32_t segment, uint32_t offset,
	uint32_t stride, uint32_t bytes, uint32_t *first);
/* bytes of a ring (alignment a power of two) taken in submission serial,
the GPU being past submission completed: their offset in *at; FALSE if the
ring has no room until the GPU is further on */
int mod_skin_plan_ring_take(struct mod_skin_plan_ring *ring, uint32_t bytes, uint32_t alignment, uint64_t serial,
	uint64_t completed, uint32_t *at);
/* a skinning of a part's vertices to run before the submission's draws:
by the palette of the draws (kind 0) or its frame before's (1), which is
at palette_at of the palettes' ring (bytes; to be written there first
where palette_write), into out_at of the skinned vertices' ring */
struct mod_skin_plan_job
{
	uint32_t kind;
	const float (*palette)[12];
	uint32_t bones;
	uint32_t palette_at;
	int palette_write;
	uint32_t out_at;
};

/* what a draw of a part needs: the jobs to run first (none where the
part was skinned so in the submission), and where its vertices skinned
are in the skinned vertices' ring (at), and skinned by the frame before's
palette (previous_at: at itself where there is none, the draws then moving
with the camera alone) */
struct mod_skin_plan_work
{
	uint32_t jobs;
	struct mod_skin_plan_job job[2];
	uint32_t at, previous_at;
};

/* the work a draw of the part `part` needs in submission serial (the GPU
being past submission completed), its ranges taken of the palettes' ring
and the skinned vertices'; FALSE if a ring has no room (the draw then by
its nodes; nothing counted as skinned) */
int mod_skin_plan_skin(struct mod_skin_plan *plan, struct mod_skin_plan_part *part,
	struct mod_skin_plan_ring *palettes, struct mod_skin_plan_ring *skinned, uint64_t serial, uint64_t completed,
	struct mod_skin_plan_work *work);
/* every part let go (the renderer's end) */
void mod_skin_plan_clear(struct mod_skin_plan *plan);

#endif
