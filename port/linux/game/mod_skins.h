/*
MOD_SKINS.H

A mod's model skin (mod_skins.c, docs/mods.md): four joints and weights for
each vertex of a model with a rig, its nodes' and helpers', which the
model's tag file (two nodes a vertex) cannot hold, and the skinning of its
parts' compressed vertices by a palette of its bones' skin matrices on the
CPU: the reference a renderer's skinning is checked against.

Matrices are 3x4, rows of (x, y, z, translation), as mod_rigs.h's.

This file and mod_skins.c use the C library alone, so that the asset-free
tests build them as they are (tools/harness/tests/mod_skins.c).
*/

#ifndef __MOD_SKINS_H
#define __MOD_SKINS_H
#pragma once

#include <stddef.h>

/* ---------- constants */

/* a skin file: 'MSKN', its version, then each part's vertices */
#define MOD_SKIN_FILE_EXTENSION ".skin"
/* the largest skin file read */
#define MOD_SKIN_FILE_MAXIMUM_SIZE (64UL * 1024UL * 1024UL)
#define MOD_SKIN_VERSION 1
#define MOD_SKIN_HEADER_SIZE 12
#define MOD_SKIN_VERTEX_SIZE 12
/* a vertex's joints */
#define MOD_SKIN_JOINTS 4
/* the compressed model vertex (rasterizer_model_types.h's
model_vertex_compressed) */
#define MOD_SKIN_COMPRESSED_VERTEX_SIZE 32

/* ---------- structures */

/* a vertex's joints (bones of the rig: its nodes', then its helpers') and
their weights, out of 255 */
struct mod_skin_vertex
{
	unsigned short joints[MOD_SKIN_JOINTS];
	unsigned char weights[MOD_SKIN_JOINTS];
};

struct mod_skin;

/* ---------- prototypes/MOD_SKINS.C */

/* The skin of a model of `part_count` parts, each of the vertices
`part_vertex_counts` gives, skinned to a rig of `bone_count` bones, read
from a skin file's `size` bytes; NULL with *reason if it is not one. The
file (little-endian): 'MSKN', its version (2 bytes, 1), 2 bytes of 0, the
parts' count (4 bytes); then for each part, in the model file's order
(geometries, then their parts), its vertices' count (4 bytes) and each
vertex's four joints (2 bytes each) and weights (a byte each, summing to
255; a joint of no weight is 0). */
struct mod_skin *mod_skin_new(unsigned char const *bytes, size_t size, long const *part_vertex_counts,
	long part_count, short bone_count, char const **reason);
void mod_skin_delete(struct mod_skin *skin);
/* a part's vertices' joints and weights, and their count */
struct mod_skin_vertex const *mod_skin_part(struct mod_skin const *skin, long part_index, long *count);
size_t mod_skin_size(struct mod_skin const *skin);

/* The compressed vertices `in` (`count` of them) skinned by the palette's
matrices (`bone_count` of them) to `out`, compressed vertices in the
world: each vertex's position by its joints' matrices weighted, its normal,
binormal and tangent by their rotations, normalized; its nodes 0 and 0 and
its weight all the first's, so that it is drawn with an identity node. */
void mod_skin_vertices(float const (*palette)[12], short bone_count, struct mod_skin_vertex const *skin,
	void const *in, long count, void *out);

#endif
