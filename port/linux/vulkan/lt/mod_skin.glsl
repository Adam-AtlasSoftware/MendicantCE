/*
MOD_SKIN.GLSL

A mod's model's part skinned to its rig's bones (lt/mod_skin.comp;
xgpu_vulkan_mod_skin.c): each of its compressed vertices (32 bytes,
rasterizer_model_types.h's model_vertex_compressed) by its four joints'
skin matrices, weighted, into a compressed vertex in the world, drawn with
node 0 as none. The arithmetic is the CPU's reference's (the tests'
tools/harness/tests/mod_skin_reference.h), step for step and in its order.

Written in what GLSL and C share, so that tools/test_mod_skin_kernel.py
builds this very text as C and checks it against the reference with no
GPU. The includer defines the part's, the palette's and the output's words
(MOD_SKIN_PART, MOD_SKIN_PALETTE, MOD_SKIN_OUT) and the conversions
(MOD_SKIN_FLOAT, MOD_SKIN_INT, MOD_SKIN_UINT); C's also uint, precise,
clamp, floor, sqrt, uintBitsToFloat and floatBitsToUint.

The part's words: its vertices, eight each, then their joints, three each
(four 16-bit joints, the first in the low half of the first word; four
8-bit weights, the first in the low byte, summing to 255). The palette's:
12 a bone, its 3x4 rows (x, y, z, translation), as the vertex shader's node
constants. A joint of no weight, or not one of the bones, counts for
nothing.
*/

/* a compressed unit vector (11, 11 and 10 bits, each signed s standing for
(2 s + 1) / 2047, or / 1023 for the last) turned by the rotation of m, of
unit length, compressed again (as it was, if m takes it to nothing) */
uint mod_skin_direction(float m[12], uint packed)
{
	int i = MOD_SKIN_INT(packed & 0x7ffu);
	int j = MOD_SKIN_INT((packed >> 11) & 0x7ffu);
	int k = MOD_SKIN_INT((packed >> 22) & 0x3ffu);
	precise float v[3];
	precise float r[3];
	precise float length;
	uint a;
	uint b;
	uint c;
	int row;

	if (i >= 0x400)
		i -= 0x800;
	if (j >= 0x400)
		j -= 0x800;
	if (k >= 0x200)
		k -= 0x400;
	v[0] = MOD_SKIN_FLOAT(2 * i + 1) * (1.0f / 2047.0f);
	v[1] = MOD_SKIN_FLOAT(2 * j + 1) * (1.0f / 2047.0f);
	v[2] = MOD_SKIN_FLOAT(2 * k + 1) * (1.0f / 1023.0f);
	for (row = 0; row < 3; row++)
		r[row] = m[row * 4 + 0] * v[0] + m[row * 4 + 1] * v[1] + m[row * 4 + 2] * v[2];
	length = sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
	if (!(length > 0.0f))
		return packed;
	r[0] /= length;
	r[1] /= length;
	r[2] /= length;
	a = MOD_SKIN_UINT(MOD_SKIN_INT(floor(clamp(r[0], -1.0f, 1.0f) * 1023.5f))) & 0x7ffu;
	b = MOD_SKIN_UINT(MOD_SKIN_INT(floor(clamp(r[1], -1.0f, 1.0f) * 1023.5f))) & 0x7ffu;
	c = MOD_SKIN_UINT(MOD_SKIN_INT(floor(clamp(r[2], -1.0f, 1.0f) * 511.5f))) & 0x3ffu;
	return (((c << 11) | b) << 11) | a;
}

/* the part's vertex `vertex` (of count) skinned by the palette's bones
(bones of them) into the output's vertex `vertex` */
void mod_skin_vertex(uint vertex, uint count, uint bones)
{
	uint at = vertex * 8u;
	uint joints_at = count * 8u + vertex * 3u;
	precise float m[12];
	precise float p[3];
	precise float q[3];
	int joint;
	int element;
	int row;

	for (element = 0; element < 12; element++)
		m[element] = 0.0f;
	for (joint = 0; joint < 4; joint++)
	{
		uint weight = (MOD_SKIN_PART(joints_at + 2u) >> (8 * joint)) & 0xffu;
		uint bone = (MOD_SKIN_PART(joints_at + MOD_SKIN_UINT(joint / 2)) >> (16 * (joint % 2))) & 0xffffu;
		precise float w = MOD_SKIN_FLOAT(weight) * (1.0f / 255.0f);

		if (weight == 0u || bone >= bones)
			continue;
		for (element = 0; element < 12; element++)
			m[element] += MOD_SKIN_PALETTE(bone * 12u + MOD_SKIN_UINT(element)) * w;
	}
	p[0] = uintBitsToFloat(MOD_SKIN_PART(at + 0u));
	p[1] = uintBitsToFloat(MOD_SKIN_PART(at + 1u));
	p[2] = uintBitsToFloat(MOD_SKIN_PART(at + 2u));
	for (row = 0; row < 3; row++)
		q[row] = m[row * 4 + 0] * p[0] + m[row * 4 + 1] * p[1] + m[row * 4 + 2] * p[2] + m[row * 4 + 3];
	MOD_SKIN_OUT(at + 0u) = floatBitsToUint(q[0]);
	MOD_SKIN_OUT(at + 1u) = floatBitsToUint(q[1]);
	MOD_SKIN_OUT(at + 2u) = floatBitsToUint(q[2]);
	/* (its normal, binormal and tangent) */
	MOD_SKIN_OUT(at + 3u) = mod_skin_direction(m, MOD_SKIN_PART(at + 3u));
	MOD_SKIN_OUT(at + 4u) = mod_skin_direction(m, MOD_SKIN_PART(at + 4u));
	MOD_SKIN_OUT(at + 5u) = mod_skin_direction(m, MOD_SKIN_PART(at + 5u));
	/* (its texture coordinates as they are; its nodes 0 and 0, the first
	weighing all: 32767) */
	MOD_SKIN_OUT(at + 6u) = MOD_SKIN_PART(at + 6u);
	MOD_SKIN_OUT(at + 7u) = 0x7fff0000u;
}
