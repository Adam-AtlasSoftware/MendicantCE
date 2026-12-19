/*
MOD_SKINS.C

A mod's model skin (mod_skins.h): a skin file read and checked.
*/

/* ---------- headers */

#include "mod_skins.h"

#include <stdlib.h>
#include <string.h>

/* ---------- structures */

struct mod_skin
{
	long part_count;
	/* each part's first vertex in vertices, and its count */
	long *first;
	long *count;
	struct mod_skin_vertex *vertices;
	long vertex_count;
};

/* ---------- private code */

static unsigned long read_u32(
	unsigned char const *bytes)
{
	return (unsigned long)bytes[0] | ((unsigned long)bytes[1] << 8) | ((unsigned long)bytes[2] << 16) |
		((unsigned long)bytes[3] << 24);
}

static unsigned short read_u16(
	unsigned char const *bytes)
{
	return (unsigned short)(bytes[0] | (bytes[1] << 8));
}

/* ---------- public code */

struct mod_skin *mod_skin_new(
	unsigned char const *bytes,
	size_t size,
	long const *part_vertex_counts,
	long part_count,
	short bone_count,
	char const **reason)
{
	struct mod_skin *skin;
	size_t cursor = MOD_SKIN_HEADER_SIZE;
	long vertex_count = 0;
	long part;

	*reason = "it is not a skin file of version 1";
	if (size < MOD_SKIN_HEADER_SIZE || memcmp(bytes, "MSKN", 4) || read_u16(bytes + 4) != MOD_SKIN_VERSION ||
		read_u16(bytes + 6) != 0)
		return NULL;
	*reason = "it has not the model's parts";
	if ((long)read_u32(bytes + 8) != part_count || part_count < 0)
		return NULL;
	for (part = 0; part < part_count; part++)
	{
		unsigned long count;

		*reason = "it ends before its last part";
		if (size - cursor < 4)
			return NULL;
		count = read_u32(bytes + cursor);
		*reason = "a part's vertices are not the model's";
		if ((long)count != part_vertex_counts[part])
			return NULL;
		*reason = "it ends before its last part";
		if ((size - cursor - 4) / MOD_SKIN_VERTEX_SIZE < count)
			return NULL;
		cursor += 4 + count * MOD_SKIN_VERTEX_SIZE;
		vertex_count += (long)count;
	}
	*reason = "it does not end where its last part does";
	if (cursor != size)
		return NULL;
	*reason = "out of memory";
	skin = calloc(1, sizeof(*skin));
	if (!skin)
		return NULL;
	skin->part_count = part_count;
	skin->vertex_count = vertex_count;
	skin->first = malloc((size_t)(part_count + 1) * sizeof(*skin->first));
	skin->count = malloc((size_t)(part_count + 1) * sizeof(*skin->count));
	skin->vertices = malloc((size_t)(vertex_count + 1) * sizeof(*skin->vertices));
	if (!skin->first || !skin->count || !skin->vertices)
	{
		mod_skin_delete(skin);
		return NULL;
	}
	cursor = MOD_SKIN_HEADER_SIZE;
	vertex_count = 0;
	for (part = 0; part < part_count; part++)
	{
		long count = (long)read_u32(bytes + cursor);
		long index;

		cursor += 4;
		skin->first[part] = vertex_count;
		skin->count[part] = count;
		for (index = 0; index < count; index++, cursor += MOD_SKIN_VERTEX_SIZE)
		{
			struct mod_skin_vertex *vertex = &skin->vertices[vertex_count + index];
			unsigned long sum = 0;
			int joint;

			for (joint = 0; joint < MOD_SKIN_JOINTS; joint++)
			{
				vertex->joints[joint] = read_u16(bytes + cursor + 2 * joint);
				vertex->weights[joint] = bytes[cursor + 8 + joint];
				sum += vertex->weights[joint];
				/* (a joint of no weight is 0, so that an exporter's stray
				index is caught, not read past the palette by a renderer
				that skins without testing the weight) */
				if (vertex->weights[joint] ? vertex->joints[joint] >= bone_count : vertex->joints[joint] != 0)
				{
					*reason = vertex->weights[joint] ? "a vertex's joint is not one of the rig's bones" :
						"a vertex's joint of no weight is not 0";
					mod_skin_delete(skin);
					return NULL;
				}
			}
			if (sum != 255)
			{
				*reason = "a vertex's weights do not sum to 255";
				mod_skin_delete(skin);
				return NULL;
			}
		}
		vertex_count += count;
	}
	*reason = NULL;

	return skin;
}

void mod_skin_delete(
	struct mod_skin *skin)
{
	if (!skin)
		return;
	free(skin->first);
	free(skin->count);
	free(skin->vertices);
	free(skin);

	return;
}

struct mod_skin_vertex const *mod_skin_part(
	struct mod_skin const *skin,
	long part_index,
	long *count)
{
	if (part_index < 0 || part_index >= skin->part_count)
	{
		*count = 0;
		return NULL;
	}
	*count = skin->count[part_index];

	return skin->vertices + skin->first[part_index];
}

size_t mod_skin_size(
	struct mod_skin const *skin)
{
	/* (as mod_skin_new allocates them: one more of each) */
	return sizeof(*skin) + (size_t)(skin->part_count + 1) * 2 * sizeof(long) +
		(size_t)(skin->vertex_count + 1) * sizeof(struct mod_skin_vertex);
}
