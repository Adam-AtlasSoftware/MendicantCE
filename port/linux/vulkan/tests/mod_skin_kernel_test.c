/*
MOD_SKIN_KERNEL_TEST.C

A mod's model's parts' skinning kernel (lt/mod_skin.comp) without Vulkan or
a GPU (tools/test_mod_skin_vulkan.py): its arithmetic, lt/mod_skin.glsl's
very text built as C, against the CPU's reference
(tools/harness/tests/mod_skin_reference.h's mod_skin_vertices, copied
beside this file by the test) on fixtures: every vertex's
32 bytes alike, bit for bit (both built without contraction, as the kernel
is: its sums are precise), for parts skinned to one joint, four, joints of
no weight, joints past the palette's bones, matrices that take a direction
to nothing, and directions of every sign; and a skinned vertex where its
bones say (a control the comparison alone would not catch: both wrong
alike).
*/

#include "../../game/mod_skins.h"
#include "mod_skin_reference.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (GLSL's, for lt/mod_skin.glsl as C) */
typedef unsigned int uint;
#define precise
#define floor floorf
#define sqrt sqrtf
static float clamp(float value, float low, float high)
{
	return value < low ? low : value > high ? high : value;
}
static float uintBitsToFloat(uint bits)
{
	float value;

	memcpy(&value, &bits, sizeof(value));
	return value;
}
static uint floatBitsToUint(float value)
{
	uint bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits;
}
static uint *part_words, *palette_words, *out_words;
#define MOD_SKIN_PART(i) part_words[i]
#define MOD_SKIN_PALETTE(i) uintBitsToFloat(palette_words[i])
#define MOD_SKIN_OUT(i) out_words[i]
#define MOD_SKIN_FLOAT(x) ((float)(x))
#define MOD_SKIN_INT(x) ((int)(x))
#define MOD_SKIN_UINT(x) ((uint)(x))
#include "../lt/mod_skin.glsl"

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

static uint32_t seed = 12345u;

static uint32_t next(void)
{
	seed = seed * 1664525u + 1013904223u;
	return seed;
}

static float uniform(float low, float high)
{
	return low + (high - low) * (float)(next() >> 8) * (1.0f / 16777216.0f);
}

/* a compressed unit vector of a random direction (rasterizer_geometry.c's
packing) */
static uint32_t direction(void)
{
	float v[3], length;
	uint32_t i, j, k;

	do
	{
		v[0] = uniform(-1, 1), v[1] = uniform(-1, 1), v[2] = uniform(-1, 1);
		length = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	} while (length < 0.1f);
	i = (uint32_t)(int32_t)floorf(v[0] / length * 1023.5f) & 0x7ffu;
	j = (uint32_t)(int32_t)floorf(v[1] / length * 1023.5f) & 0x7ffu;
	k = (uint32_t)(int32_t)floorf(v[2] / length * 511.5f) & 0x3ffu;
	return (((k << 11) | j) << 11) | i;
}

/* the part's vertices (count of them, 32 bytes each), their joints, the
palette (bones of it) skinned both ways: alike, bit for bit */
static int skinned_alike(const unsigned char *vertices, const struct mod_skin_vertex *joints, long count,
	float (*palette)[12], short bones, unsigned char *kernel)
{
	unsigned char *reference = malloc((size_t)count * 32);
	long vertex;
	int joint;
	int alike;

	part_words = malloc((size_t)count * 44);
	palette_words = (uint *)palette;
	out_words = (uint *)kernel;
	memcpy(part_words, vertices, (size_t)count * 32);
	for (vertex = 0; vertex < count; vertex++)
	{
		uint *at = part_words + count * 8 + vertex * 3;

		at[0] = (uint)joints[vertex].joints[0] | ((uint)joints[vertex].joints[1] << 16);
		at[1] = (uint)joints[vertex].joints[2] | ((uint)joints[vertex].joints[3] << 16);
		at[2] = 0;
		for (joint = 0; joint < MOD_SKIN_JOINTS; joint++)
			at[2] |= (uint)joints[vertex].weights[joint] << (8 * joint);
	}
	for (vertex = 0; vertex < count; vertex++)
		mod_skin_vertex((uint)vertex, (uint)count, (uint)bones);
	mod_skin_vertices((float const (*)[12])palette, bones, joints, vertices, count, reference);
	alike = !memcmp(reference, kernel, (size_t)count * 32);
	for (vertex = 0; !alike && vertex < count; vertex++)
	{
		if (memcmp(reference + vertex * 32, kernel + vertex * 32, 32))
		{
			printf("vertex %ld differs\n", vertex);
			break;
		}
	}
	free(part_words);
	free(reference);
	return alike;
}

/* random fixtures: count vertices, bones bones, of joints as the case has
them */
static void fixtures_case(int joints_kind, short bones, long count)
{
	unsigned char *vertices = malloc((size_t)count * 32), *kernel = malloc((size_t)count * 32);
	struct mod_skin_vertex *joints = calloc((size_t)count, sizeof(*joints));
	float (*palette)[12] = malloc((size_t)(bones + 4) * sizeof(*palette));
	long vertex;
	int bone, element, joint;

	for (bone = 0; bone < bones + 4; bone++)
	{
		for (element = 0; element < 12; element++)
			palette[bone][element] = uniform(-1.5f, 1.5f) + ((element % 5) == 0 ? 1.0f : 0.0f);
		palette[bone][3] *= 40.0f, palette[bone][7] *= 40.0f, palette[bone][11] *= 40.0f;
	}
	/* (a bone that takes every direction to nothing: its vertices' as they were) */
	memset(palette[0], 0, sizeof(palette[0]));
	for (vertex = 0; vertex < count; vertex++)
	{
		unsigned char *at = vertices + vertex * 32;
		float position[3];
		uint32_t word;
		int left = 255;

		position[0] = uniform(-3, 3), position[1] = uniform(-3, 3), position[2] = uniform(-1, 8);
		memcpy(at, position, 12);
		for (element = 0; element < 3; element++)
		{
			word = direction();
			memcpy(at + 12 + 4 * element, &word, 4);
		}
		word = next();
		memcpy(at + 24, &word, 4);
		at[28] = (unsigned char)(next() % 40), at[29] = (unsigned char)(next() % 40);
		word = next();
		memcpy(at + 30, &word, 2);
		for (joint = 0; joint < MOD_SKIN_JOINTS; joint++)
		{
			int weight = joint == MOD_SKIN_JOINTS - 1 ? left : (int)(next() % (unsigned)(left + 1));

			if (joints_kind == 0)
				weight = joint ? 0 : 255;
			joints[vertex].weights[joint] = (unsigned char)weight;
			left -= weight;
			/* (joints of no weight named anything; with kind 2, past the
			bones too) */
			joints[vertex].joints[joint] = (unsigned short)(next() % (unsigned)(joints_kind == 2 ? bones + 4 : bones));
			if (!weight && joints_kind == 2 && (next() & 1))
				joints[vertex].joints[joint] = 60000;
		}
	}
	CHECK(skinned_alike(vertices, joints, count, palette, bones, kernel));
	free(vertices);
	free(kernel);
	free(joints);
	free(palette);
}

/* a vertex at (1, 2, 3), its normal up, skinned half to a bone that moves
it by (10, 0, 0) and half to one that turns it a quarter about x: where
those bones say */
static void placed_case(void)
{
	static float palette[2][12] = {{1, 0, 0, 10, 0, 1, 0, 0, 0, 0, 1, 0}, {1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0}};
	unsigned char vertex[32], kernel[32];
	struct mod_skin_vertex joints;
	float position[3] = {1, 2, 3}, skinned[3];
	uint32_t up = (uint32_t)511u << 22, word;
	short weight;

	memset(vertex, 0, sizeof(vertex));
	memcpy(vertex, position, 12);
	memcpy(vertex + 12, &up, 4);
	memset(&joints, 0, sizeof(joints));
	joints.joints[0] = 0, joints.joints[1] = 1;
	joints.weights[0] = 128, joints.weights[1] = 127;
	CHECK(skinned_alike(vertex, &joints, 1, palette, 2, kernel));
	memcpy(skinned, kernel, 12);
	/* (0.502 of (11, 2, 3) and 0.498 of (1, -3, 2)) */
	CHECK(fabsf(skinned[0] - (128.0f * 11 + 127.0f * 1) / 255.0f) < 1e-5f);
	CHECK(fabsf(skinned[1] - (128.0f * 2 - 127.0f * 3) / 255.0f) < 1e-5f);
	CHECK(fabsf(skinned[2] - (128.0f * 3 + 127.0f * 2) / 255.0f) < 1e-5f);
	/* (its normal between up and -y: y negative, z positive, x none) */
	memcpy(&word, kernel + 12, 4);
	CHECK((word & 0x7ffu) == 0 || (word & 0x7ffu) == 0x7ffu);
	CHECK(((word >> 11) & 0x400u) != 0 && ((word >> 22) & 0x200u) == 0 && (word >> 22) > 300u);
	/* (drawn with node 0 as none, weighing all) */
	memcpy(&weight, kernel + 30, 2);
	CHECK(kernel[28] == 0 && kernel[29] == 0 && weight == 32767);
}

int main(void)
{
	fixtures_case(0, 12, 300);
	fixtures_case(1, 60, 2000);
	fixtures_case(2, 60, 2000);
	fixtures_case(1, 1024, 500);
	placed_case();
	if (failures)
		printf("%d failed\n", failures);
	return failures != 0;
}
