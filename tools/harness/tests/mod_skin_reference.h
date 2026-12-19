/*
MOD_SKIN_REFERENCE.H

The CPU's skinning of a mod's model part's compressed vertices by a palette
of its bones' skin matrices and its skin (port/linux/game/mod_skins.h): the
reference the renderer's skinning is checked against, the same arithmetic in
the same order. The tests' alone: the game does not skin on the CPU.
*/

#ifndef __MOD_SKIN_REFERENCE_H
#define __MOD_SKIN_REFERENCE_H

#include <math.h>
#include <string.h>

/* the compressed model vertex (rasterizer_model_types.h's
model_vertex_compressed) */
#define MOD_SKIN_COMPRESSED_VERTEX_SIZE 32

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

/* The compressed vertices `in` (`count` of them) skinned by the palette's
matrices (`bone_count` of them) to `out`, compressed vertices in the
world: each vertex's position by its joints' matrices weighted, its normal,
binormal and tangent by their rotations, normalized; its nodes 0 and 0 and
its weight all the first's, so that it is drawn with an identity node. */
static void mod_skin_vertices(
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

#endif
