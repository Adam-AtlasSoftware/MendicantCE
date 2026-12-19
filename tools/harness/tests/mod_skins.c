/*
MOD_SKINS.C (the harness's)

A mod's model skin (port/linux/game/mod_skins.c): skin files read and
refused; and the CPU's skinning of compressed vertices
(mod_skin_reference.h), the reference the renderers' compute skins are
checked against.
*/

#include "harness.h"

#include <stdlib.h>

/* (what mod_skin_new allocates, counted for mod_skin_size) */
static size_t allocated;

static void *counted_malloc(size_t size)
{
	allocated += size;
	return malloc(size);
}

static void *counted_calloc(size_t count, size_t size)
{
	allocated += count * size;
	return calloc(count, size);
}

#define malloc counted_malloc
#define calloc counted_calloc
#include "under_test.inc"
#undef malloc
#undef calloc
#include "mod_skin_reference.inc"

#define COUNT(array) ((int)(sizeof(array) / sizeof((array)[0])))

struct compressed { float position[3]; unsigned int normal, binormal, tangent; short u, v; unsigned char nodes[2]; short weight; };
typedef char verify_compressed[sizeof(struct compressed) == 32 ? 1 : -1];

static size_t file_of(unsigned char *bytes, long const *counts, int parts, struct mod_skin_vertex const *vertices)
{
	size_t at = 12;
	int part, index, joint;

	memcpy(bytes, "MSKN\1\0\0\0", 8);
	bytes[8] = (unsigned char)parts, bytes[9] = bytes[10] = bytes[11] = 0;
	for (part = 0; part < parts; part++)
	{
		bytes[at] = (unsigned char)counts[part], bytes[at + 1] = bytes[at + 2] = bytes[at + 3] = 0;
		at += 4;
		for (index = 0; index < counts[part]; index++, vertices++)
		{
			for (joint = 0; joint < 4; joint++)
			{
				bytes[at + 2 * joint] = (unsigned char)(vertices->joints[joint] & 0xff);
				bytes[at + 2 * joint + 1] = (unsigned char)(vertices->joints[joint] >> 8);
				bytes[at + 8 + joint] = vertices->weights[joint];
			}
			at += 12;
		}
	}
	return at;
}

static float const translate[3][12] = {
	{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0},
	{1, 0, 0, 2, 0, 1, 0, 0, 0, 0, 1, 0},
	/* a quarter turn about z, and up 1 */
	{0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 1}};
static float const scaled[1][12] = {{2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0}};

int main(int argc, char **argv)
{
	static long const counts[2] = {2, 1};
	static struct mod_skin_vertex const vertices[3] = {
		{{0, 1, 0, 0}, {128, 127, 0, 0}}, {{2, 0, 0, 0}, {255, 0, 0, 0}}, {{1, 2, 0, 0}, {200, 55, 0, 0}}};
	static unsigned char bytes[4096];
	char const *name = argc > 1 ? argv[1] : "";
	char const *reason;
	size_t size = file_of(bytes, counts, 2, vertices);

	if (!strcmp(name, "read"))
	{
		struct mod_skin *skin = mod_skin_new(bytes, size, counts, 2, 3, &reason);
		struct mod_skin_vertex const *part;
		long count;

		CHECK(skin, "a skin of two parts taken: %s", reason ? reason : "");
		part = mod_skin_part(skin, 0, &count);
		CHECK(count == 2 && !memcmp(&part[0], &vertices[0], sizeof(vertices[0])) &&
			!memcmp(&part[1], &vertices[1], sizeof(vertices[1])), "the first part's vertices");
		part = mod_skin_part(skin, 1, &count);
		CHECK(count == 1 && part[0].joints[1] == 2 && part[0].weights[0] == 200, "the second part's vertex");
		CHECK(!mod_skin_part(skin, 2, &count) && count == 0, "no part past the last");
		CHECK(!mod_skin_part(skin, -1, &count) && count == 0, "no part before the first");
		mod_skin_delete(skin);
	}
	else if (!strcmp(name, "refused"))
	{
		static long const other[2] = {2, 2};
		struct mod_skin_vertex bad[3];

		CHECK(!mod_skin_new(bytes, size, other, 2, 3, &reason), "a part of other vertices refused");
		CHECK(!mod_skin_new(bytes, size, counts, 1, 3, &reason), "other parts refused");
		CHECK(!mod_skin_new(bytes, size - 1, counts, 2, 3, &reason), "a short file refused");
		CHECK(!mod_skin_new(bytes, size + 1, counts, 2, 3, &reason), "a longer file refused");
		CHECK(!mod_skin_new(bytes, size, counts, 2, 2, &reason) && strstr(reason, "joint"), "a joint past the rig refused");
		/* another magic */
		bytes[0] = 'm';
		CHECK(!mod_skin_new(bytes, size, counts, 2, 3, &reason), "another magic refused");
		bytes[0] = 'M';
		/* cut inside the second part's count (3 of its 4 bytes) */
		CHECK(!mod_skin_new(bytes, 12 + 4 + 2 * 12 + 3, counts, 2, 3, &reason) && strstr(reason, "ends before"),
			"cut inside a part's count refused: %s", reason);
		/* a middle part claiming one vertex more than the file has room
		for (a model of parts of 2, 2 and 0 vertices; the file's 2, 1, 0) */
		{
			static long const three[3] = {2, 1, 0}, claimed[3] = {2, 2, 0};
			static unsigned char middle[256];
			size_t middle_size = file_of(middle, three, 3, vertices);

			middle[12 + 4 + 2 * 12] = 2;
			CHECK(!mod_skin_new(middle, middle_size, claimed, 3, 3, &reason) && strstr(reason, "ends before"),
				"a middle part of a vertex more refused: %s", reason);
		}
		/* another version alone, and the 2 bytes after it not 0 */
		bytes[4] = 2;
		CHECK(!mod_skin_new(bytes, size, counts, 2, 3, &reason), "another version refused");
		bytes[4] = 1;
		bytes[7] = 1;
		CHECK(!mod_skin_new(bytes, size, counts, 2, 3, &reason), "the 2 bytes after the version not 0 refused");
		bytes[7] = 0;
		/* a file of one part claiming two, for a model of one */
		{
			static unsigned char one[256];
			size_t one_size = file_of(one, counts, 1, vertices);
			struct mod_skin *skin;

			CHECK((skin = mod_skin_new(one, one_size, counts, 1, 3, &reason)) != NULL, "a skin of one part taken");
			mod_skin_delete(skin);
			one[8] = 2;
			CHECK(!mod_skin_new(one, one_size, counts, 1, 3, &reason), "its parts' count not the model's refused");
		}
		/* a joint of no weight not 0, past the rig or one of its bones:
		refused (an exporter's stray index) */
		memcpy(bad, vertices, sizeof(bad));
		bad[1].joints[3] = 999;
		size = file_of(bytes, counts, 2, bad);
		CHECK(!mod_skin_new(bytes, size, counts, 2, 3, &reason) && strstr(reason, "no weight"),
			"a joint of no weight past the rig refused");
		bad[1].joints[3] = 2;
		size = file_of(bytes, counts, 2, bad);
		CHECK(!mod_skin_new(bytes, size, counts, 2, 3, &reason) && strstr(reason, "no weight"),
			"a joint of no weight on a bone refused");
		/* a joint of a weight on the rig's last bone taken, one past it not */
		memcpy(bad, vertices, sizeof(bad));
		bad[1].joints[0] = 2;
		size = file_of(bytes, counts, 2, bad);
		{
			struct mod_skin *skin = mod_skin_new(bytes, size, counts, 2, 3, &reason);

			CHECK(skin, "a joint on the rig's last bone taken");
			mod_skin_delete(skin);
		}
		bad[1].joints[0] = 3;
		size = file_of(bytes, counts, 2, bad);
		CHECK(!mod_skin_new(bytes, size, counts, 2, 3, &reason) && strstr(reason, "rig's bones"),
			"a joint one past the rig's bones refused");
		memcpy(bad, vertices, sizeof(bad));
		bad[2].weights[1] = 54;
		size = file_of(bytes, counts, 2, bad);
		CHECK(!mod_skin_new(bytes, size, counts, 2, 3, &reason) && strstr(reason, "255"), "weights not 255 refused");
	}
	else if (!strcmp(name, "size"))
	{
		/* the memory counted against the mods' is what was allocated */
		static long const many[3] = {2, 1, 0};
		static unsigned char three[256];
		size_t three_size = file_of(three, many, 3, vertices);
		int pass;

		for (pass = 0; pass < 2; pass++)
		{
			struct mod_skin *skin;

			allocated = 0;
			skin = pass ? mod_skin_new(three, three_size, many, 3, 3, &reason) :
				mod_skin_new(bytes, size, counts, 2, 3, &reason);
			CHECK(skin, "taken");
			CHECK(mod_skin_size(skin) == allocated, "its size %lu, not the %lu allocated",
				(unsigned long)mod_skin_size(skin), (unsigned long)allocated);
			mod_skin_delete(skin);
		}
	}
	else if (!strcmp(name, "skin"))
	{
		struct compressed in[3], out[3];
		/* +x, +y, +z, a quarter's (x, y) */
		static unsigned int const x = 0x3ff, y = 0x3ff << 11, z = 0x1ffu << 22;

		memset(in, 0, sizeof(in));
		in[0].position[0] = 1, in[0].normal = x, in[0].binormal = y, in[0].tangent = z, in[0].u = 1000, in[0].v = -5;
		in[0].nodes[0] = 3, in[0].weight = 100;
		in[1] = in[0];
		in[1].position[0] = 0, in[1].position[1] = 1;
		mod_skin_vertices(translate, 3, vertices, in, 2, out);
		/* half (128/255) at node 0, half at node 1 (x + 2) */
		CHECK(fabsf(out[0].position[0] - (1.0f + 2.0f * 127.0f / 255.0f)) < 1e-6f && out[0].position[1] == 0.0f,
			"blended position %f", out[0].position[0]);
		CHECK(out[0].normal == x && out[0].binormal == y && out[0].tangent == z, "translations keep the directions");
		CHECK(out[0].u == 1000 && out[0].v == -5, "texture coordinates kept");
		CHECK(out[0].nodes[0] == 0 && out[0].nodes[1] == 0 && out[0].weight == 32767, "drawn with node 0 alone");
		/* all on the turn: (0, 1, 0) to (-1, 0, 1), +x to +y */
		CHECK(fabsf(out[1].position[0] + 1.0f) < 1e-6f && fabsf(out[1].position[2] - 1.0f) < 1e-6f, "turned");
		{
			float n[3], t[3];

			vector_uncompress(out[1].normal, n);
			vector_uncompress(out[1].tangent, t);
			CHECK(fabsf(n[0]) < 2e-3f && fabsf(n[1] - 1.0f) < 2e-3f && fabsf(n[2]) < 2e-3f, "the normal turned to +y: %f %f %f",
				n[0], n[1], n[2]);
			CHECK(fabsf(t[2] - 1.0f) < 3e-3f, "z kept");
		}
		/* a scaled bone: directions of unit length still */
		{
			static struct mod_skin_vertex const one = {{0, 0, 0, 0}, {255, 0, 0, 0}};
			float n[3];

			in[2] = in[0];
			in[2].normal = 0x1ff | (0x1ff << 11);
			mod_skin_vertices(scaled, 1, &one, &in[2], 1, &out[2]);
			vector_uncompress(out[2].normal, n);
			CHECK(fabsf(sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) - 1.0f) < 3e-3f, "a scaled normal of unit length");
			CHECK(fabsf(out[2].position[0] - 2.0f) < 1e-6f, "the position scaled");
		}
	}
	else
		return 2;
	return 0;
}
