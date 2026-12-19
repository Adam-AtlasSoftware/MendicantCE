/*
MOD_SKINS.C

A mod's model skin (mod_skins.h): a skin file read and checked, and the
CPU's skinning of a part's compressed vertices, the reference a renderer's
skinning is checked against (the same arithmetic, in the same order).
*/

/* ---------- headers */

#include "mod_skins.h"

#include <math.h>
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

static void read_float3(
	unsigned char const *bytes,
	float out[3])
{
	memcpy(out, bytes, 3 * sizeof(float));

	return;
}

/* a compressed unit vector (rasterizer_geometry.c's
uncompress_int32_to_real_vector3d): 11, 11 and 10 bits, each signed s
standing for (2 s + 1) / 2047, or / 1023 for the last */
static void vector_uncompress(
	unsigned long packed,
	float out[3])
{
	long i = (long)(packed & 0x7ff);
	long j = (long)((packed >> 11) & 0x7ff);
	long k = (long)((packed >> 22) & 0x3ff);

	if (i >= 0x400)
		i -= 0x800;
	if (j >= 0x400)
		j -= 0x800;
	if (k >= 0x200)
		k -= 0x400;
	out[0] = (float)(2 * i + 1) * (1.0f / 2047.0f);
	out[1] = (float)(2 * j + 1) * (1.0f / 2047.0f);
	out[2] = (float)(2 * k + 1) * (1.0f / 1023.0f);

	return;
}

static float clamp_unit(
	float value)
{
	return value < -1.0f ? -1.0f : value > 1.0f ? 1.0f : value;
}

/* as compress_real_vector3d_to_int32_clamp */
static unsigned long vector_compress(
	float const v[3])
{
	unsigned long i = (unsigned long)(long)floorf(clamp_unit(v[0]) * 1023.5f) & 0x7ff;
	unsigned long j = (unsigned long)(long)floorf(clamp_unit(v[1]) * 1023.5f) & 0x7ff;
	unsigned long k = (unsigned long)(long)floorf(clamp_unit(v[2]) * 511.5f) & 0x3ff;

	return (((k << 11) | j) << 11) | i;
}

/* a direction turned by the blended matrix, of unit length (as it was, if
the matrix takes it to nothing) */
static unsigned long vector_skin(
	float const m[12],
	unsigned long packed)
{
	float v[3], r[3], length;
	int row;

	vector_uncompress(packed, v);
	for (row = 0; row < 3; row++)
		r[row] = m[row * 4 + 0] * v[0] + m[row * 4 + 1] * v[1] + m[row * 4 + 2] * v[2];
	length = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
	if (!(length > 0.0f))
		return packed;
	r[0] /= length;
	r[1] /= length;
	r[2] /= length;

	return vector_compress(r);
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
				if (vertex->weights[joint] && vertex->joints[joint] >= bone_count)
				{
					*reason = "a vertex's joint is not one of the rig's bones";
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
	return sizeof(*skin) + (size_t)skin->part_count * 2 * sizeof(long) +
		(size_t)skin->vertex_count * sizeof(struct mod_skin_vertex);
}

void mod_skin_vertices(
	float const (*palette)[12],
	short bone_count,
	struct mod_skin_vertex const *skin,
	void const *in,
	long count,
	void *out)
{
	long index;

	for (index = 0; index < count; index++)
	{
		unsigned char const *source = (unsigned char const *)in + index * MOD_SKIN_COMPRESSED_VERTEX_SIZE;
		unsigned char *target = (unsigned char *)out + index * MOD_SKIN_COMPRESSED_VERTEX_SIZE;
		float m[12], p[3], q[3];
		short weight = 32767;
		int joint, element, row;

		memset(m, 0, sizeof(m));
		for (joint = 0; joint < MOD_SKIN_JOINTS; joint++)
		{
			float w = (float)skin[index].weights[joint] * (1.0f / 255.0f);
			unsigned short bone = skin[index].joints[joint];

			if (!skin[index].weights[joint] || bone >= bone_count)
				continue;
			for (element = 0; element < 12; element++)
				m[element] += palette[bone][element] * w;
		}
		read_float3(source, p);
		for (row = 0; row < 3; row++)
			q[row] = m[row * 4 + 0] * p[0] + m[row * 4 + 1] * p[1] + m[row * 4 + 2] * p[2] + m[row * 4 + 3];
		memmove(target, source, MOD_SKIN_COMPRESSED_VERTEX_SIZE);
		memcpy(target, q, sizeof(q));
		for (element = 0; element < 3; element++)
		{
			unsigned int word;

			memcpy(&word, source + 12 + 4 * element, 4);
			word = (unsigned int)vector_skin(m, (unsigned long)word);
			memcpy(target + 12 + 4 * element, &word, 4);
		}
		/* (its texture coordinates as they are; its nodes 0 and 0, the first
		weighing all) */
		target[28] = 0;
		target[29] = 0;
		memcpy(target + 30, &weight, 2);
	}

	return;
}
