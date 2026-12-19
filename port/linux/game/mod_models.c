/*
MOD_MODELS.C

The models of mods (mods.c): each of a map's model tags that a mod has a
tag file of (tags\...\name.gbxmodel, Halo PC's, or tags\...\name.model, the
Xbox's as invader-extract writes it) is drawn from that file instead of the
map, and mods_reload reads them again.

A model is more than what is drawn: its nodes are what its animations move,
its markers are where projectiles leave a weapon, where a unit sits and
where things attach, and its regions and permutations are what damage and
an object's variant choose among. Those are what the machines of a network
game agree on, so a mod's model must have the map's: the same nodes (names,
hierarchy, default positions), the same markers (names, regions,
permutations, nodes, positions and rotations, whether the file keeps them
on its permutations, as the Halo Editing Kit does, or on the model, as a
map does) and the same regions and permutations (names and flags). Only what
is drawn is the file's: its geometries and their parts, which geometry each
permutation draws at each detail level, the detail levels' cutoffs, the base
map's scale, and which of the map's shaders each part is drawn with (a mod
cannot add tags: every shader the file names must be one the map has). The
model played keeps the map's nodes, markers and regions; nothing a machine
simulates reads anything else of a model.

A tag file is big-endian, as the Halo Editing Kit's tool and Invader write
it: the model, then each block's elements followed by each element's own
blocks, in order (its markers and their instances, its nodes, its regions,
their permutations and their markers, its geometries, their parts and each
part's vertices, compressed vertices and strip, and its shaders and their
names). Everything is checked against the file before it is used, which must
end where its last shader's name does. A part's strip is the triangles
block's indices, three to an element, less the empty ones that end it, as
the tool builds a map's strips. What a map keeps that a tag file has not got
is made as the tool makes it: each part's centroid nodes and weights (its
two most weighted nodes). A part's vertices are compressed as a Custom
Edition map's are, by the game's own rasterizer_geometry_compress_vertices,
into the Xbox's contiguous memory, and given buffers by the game's own
rasterizer_vertex_buffer_new and rasterizer_triangle_buffer_new; a model of
more nodes than the renderer skins at once has each part drawn its own nodes
at a time (custom_edition_part_palette asks mod_models_part_palette).

The map's model tag takes the made model's definition in place, so every
object that holds the tag keeps holding it, and its own comes back when the
file goes. A model made is kept until the map goes, its buffers with it, as
a frame may still draw from it.

A model may have a rig beside it, tags\...\name.rig.json of the same mod
(mod_rigs.c): helper bones it may be skinned to besides its nodes, and a
skin, tags\...\name.skin (mod_skins.c): its vertices' four joints of the
rig's bones. Each is checked against the model (the map's nodes, its parts'
vertices) as it is made or read again; one that fails a check is left out,
and the model played without it. Nothing a machine simulates reads either.
*/

/* ---------- headers */

#include "cseries.h"
#include "cseries/cseries_windows.h"
#include "errors.h"
#include "game/game.h"
#include "cache/cache_files.h"
#include "main/console.h"
#include "math/real_math.h"
#include "models/model_definitions.h"
#include "models/models.h"
#include "objects/object_definitions.h"
#include "objects/objects.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_geometry.h"
#include "rasterizer/rasterizer_model_types.h"
#include "render/render.h"
#include "tag_files/tag_groups.h"
#include "mods.h"
#include "mod_rigs.h"
#include "motion_vectors.h"
#include "mod_skins.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <xtl.h>

/* the game's (port) */
char *tag_get_name(long tag_index);
unsigned long tag_get_group_tag(long tag_index);

/* ---------- constants */

/* the renderer's MOD_SKIN records (port/linux/src/xgpu_stream.h's
XGPU_STREAM_MOD_SKIN_*: the same) */
#define XGPU_STREAM_MOD_SKIN_PART 0u
#define XGPU_STREAM_MOD_SKIN_PALETTE 1u
#define XGPU_STREAM_MOD_SKIN_DRAW 2u
#define XGPU_STREAM_MOD_SKIN_PREVIOUS 3u

/* a model tag's file: tags\<its name>.gbxmodel (Halo PC's), else
tags\<its name>.model (the Xbox's) */
#define GBXMODEL_FILE_EXTENSION ".gbxmodel"
#define MODEL_FILE_EXTENSION ".model"
#define GBXMODEL_GROUP_TAG 'mod2'
/* a model's rig beside it: tags\<its name>.rig.json, of the same mod */
#define RIG_FILE_EXTENSION ".rig.json"
#define GBXMODEL_TAG_VERSION 5

/* the sizes of a tag file's model, marker, marker instance, node, region,
permutation, permutation marker, geometry, part (the Xbox's and Halo PC's),
vertex, compressed vertex, strip element and shader reference */
#define MODEL_SIZE 0xE8
#define MARKER_SIZE 0x40
#define MARKER_INSTANCE_SIZE 0x20
#define NODE_SIZE 0x9C
#define REGION_SIZE 0x4C
#define PERMUTATION_SIZE 0x58
#define PERMUTATION_MARKER_SIZE 0x50
#define GEOMETRY_SIZE 0x30
#define PART_SIZE 0x68
#define GBXMODEL_PART_SIZE 0x84
#define VERTEX_SIZE 0x44
#define COMPRESSED_VERTEX_SIZE 0x20
#define STRIP_ELEMENT_SIZE 6
#define SHADER_REFERENCE_SIZE 0x20

/* where a tag file's model, marker, node, region, permutation, permutation
marker, geometry, part and shader reference keep what is read of them */
#define MODEL_FLAGS_OFFSET 0x00
#define MODEL_CUTOFFS_OFFSET 0x08
#define MODEL_BASE_MAP_SCALE_OFFSET 0x30
#define MODEL_MARKERS_OFFSET 0xAC
#define MODEL_NODES_OFFSET 0xB8
#define MODEL_REGIONS_OFFSET 0xC4
#define MODEL_GEOMETRIES_OFFSET 0xD0
#define MODEL_SHADERS_OFFSET 0xDC
#define MARKER_INSTANCES_OFFSET 0x34
#define NODE_HIERARCHY_OFFSET 0x20
#define NODE_TRANSLATION_OFFSET 0x28
#define NODE_ROTATION_OFFSET 0x34
#define NODE_DISTANCE_OFFSET 0x44
#define REGION_PERMUTATIONS_OFFSET 0x40
#define PERMUTATION_FLAGS_OFFSET 0x20
#define PERMUTATION_GEOMETRIES_OFFSET 0x40
#define PERMUTATION_MARKERS_OFFSET 0x4C
#define PERMUTATION_MARKER_NODE_OFFSET 0x20
#define PERMUTATION_MARKER_ROTATION_OFFSET 0x24
#define PERMUTATION_MARKER_TRANSLATION_OFFSET 0x34
#define GEOMETRY_PARTS_OFFSET 0x24
#define PART_SHADER_OFFSET 0x04
#define PART_PREVIOUS_OFFSET 0x06
#define PART_NEXT_OFFSET 0x07
#define PART_CENTROID_OFFSET 0x14
#define PART_VERTICES_OFFSET 0x20
#define PART_COMPRESSED_VERTICES_OFFSET 0x2C
#define PART_TRIANGLES_OFFSET 0x38
#define GBXMODEL_PART_LOCAL_NODE_COUNT_OFFSET 0x6B
#define GBXMODEL_PART_LOCAL_NODES_OFFSET 0x6C
#define SHADER_REFERENCE_NAME_LENGTH_OFFSET 0x08
#define SHADER_REFERENCE_PERMUTATION_OFFSET 0x10

/* a tag file's model's flags: its vertices' normals blended where they
share a position (the tool does it as it builds a map), and its parts'
vertices name nodes through their parts' tables (Halo PC's: as
custom_edition_geometry.c's _gbxmodel_parts_have_local_nodes_bit) */
#define MODEL_BLEND_SHARED_NORMALS_BIT 0
#define MODEL_PARTS_HAVE_LOCAL_NODES_BIT 1
/* a part's flags: its vertices name local nodes (custom_edition_geometry.c) */
#define PART_LOCAL_NODES_BIT 1
/* a permutation's flags the machines agree on */
#define PERMUTATION_FLAGS_MASK FLAG(_model_region_permutation_cannot_be_chosen_randomly_bit)

/* an empty strip index (the tool's padding at a strip's end), and an empty
part link */
#define NULL_INDEX 0xFFFF
#define NULL_LINK 0xFF

/* how far a node's or marker's position or rotation may be from the map's
(a model exported again is not always bit for bit the map's) */
#define MAXIMUM_DIFFERENCE 0.001f

/* rasterizer_geometry_compress_vertices clamps normals and the like to
[-1, 1] and asserts the packed vector is within 0.01 of the original
(custom_edition_geometry.c's limit) */
#define MAXIMUM_COMPRESSIBLE_COMPONENT 1.005f

/* the most marker instances compared: a model's markers' (the most
markers of the most instances), and as many of its permutations' */
#define MAXIMUM_MARKER_INSTANCES (2 * MAXIMUM_MARKERS_PER_MODEL * MAXIMUM_INSTANCES_PER_MODEL_MARKER)

/* the most of the Xbox's contiguous memory the mods' models take (what is
left is the game's: its own maps' geometry, and on Android a window of it
in all); past it, their geometry is drawn from the heap */
#ifdef HALO_ANDROID
#define MAXIMUM_CONTIGUOUS_GEOMETRY_BYTES (24UL * 1024 * 1024)
#else
#define MAXIMUM_CONTIGUOUS_GEOMETRY_BYTES (128UL * 1024 * 1024)
#endif

/* ---------- structures */

/* this build's model geometry, part and shader reference, as models.c and
rasterizer.c each define them for themselves */
struct model_geometry
{
	byte reserved[0x24];
	struct tag_block parts;
};

struct model_geometry_part
{
	unsigned long flags;
	short shader_index;
	char previous_part_index;
	char next_part_index;
	short centroid_primary_node_index;
	short centroid_secondary_node_index;
	real centroid_primary_node_weight;
	real centroid_secondary_node_weight;
	real_point3d centroid;
	struct tag_block uncompressed_vertices;
	struct tag_block compressed_vertices;
	struct tag_block triangles;
	struct triangle_buffer triangle_buffer;
	struct vertex_buffer vertex_buffer;
};

struct model_shader_reference
{
	struct tag_reference shader;
	short permutation_index;
	word pad;
	long unused[3];
};

typedef char verify_model_size[sizeof(struct model) == MODEL_SIZE ? 1 : -1];
typedef char verify_model_node_size[sizeof(struct model_node) == NODE_SIZE ? 1 : -1];
typedef char verify_model_region_size[sizeof(struct model_region) == REGION_SIZE ? 1 : -1];
typedef char verify_model_region_permutation_size[
	sizeof(struct model_region_permutation) == PERMUTATION_SIZE ? 1 : -1];
typedef char verify_model_marker_size[sizeof(struct model_marker) == MARKER_SIZE ? 1 : -1];
typedef char verify_model_marker_instance_size[sizeof(struct model_marker_instance) == MARKER_INSTANCE_SIZE ? 1 : -1];
typedef char verify_model_geometry_size[sizeof(struct model_geometry) == GEOMETRY_SIZE ? 1 : -1];
typedef char verify_model_geometry_part_size[sizeof(struct model_geometry_part) == PART_SIZE ? 1 : -1];
typedef char verify_model_shader_reference_size[
	sizeof(struct model_shader_reference) == SHADER_REFERENCE_SIZE ? 1 : -1];
typedef char verify_model_vertex_size[sizeof(struct model_vertex_uncompressed) == VERTEX_SIZE ? 1 : -1];

/* a marker's instance, of a file or of the map: what is compared */
struct marker_instance
{
	char name[TAG_STRING_LENGTH + 1];
	short region_index;
	short permutation_index;
	short node_index;
	real_point3d translation;
	real_quaternion rotation;
	boolean matched;
};

/* where a file's part is, and its vertices and strip (offsets in the file) */
struct file_part
{
	unsigned long offset;
	unsigned long vertices;
	long vertex_count;
	unsigned long strip;
	long strip_element_count;
	/* the indices its strip has, less the empty ones that end it */
	long strip_index_count;
};

/* what a file has, and where (offsets in the file), as it is walked */
struct model_file
{
	byte const *bytes;
	unsigned long size;
	boolean gbxmodel;
	unsigned long part_size;
	unsigned long model_flags;
	unsigned long nodes;
	long node_count;
	unsigned long regions;
	long region_count;
	/* each region's permutations, and each permutation's markers */
	unsigned long permutations[MAXIMUM_REGIONS_PER_MODEL];
	long permutation_counts[MAXIMUM_REGIONS_PER_MODEL];
	unsigned long permutation_markers[MAXIMUM_REGIONS_PER_MODEL][MAXIMUM_PERMUTATIONS_PER_MODEL_REGION];
	long permutation_marker_counts[MAXIMUM_REGIONS_PER_MODEL][MAXIMUM_PERMUTATIONS_PER_MODEL_REGION];
	/* the model's markers (a map's way: the tool's tag files have none),
	and each one's instances */
	unsigned long markers;
	long marker_count;
	unsigned long marker_instances[MAXIMUM_MARKERS_PER_MODEL];
	long marker_instance_counts[MAXIMUM_MARKERS_PER_MODEL];
	long geometry_count;
	long geometry_part_counts[MAXIMUM_GEOMETRIES_PER_MODEL];
	struct file_part *parts;
	long part_count;
	unsigned long shaders;
	long shader_count;
	unsigned long shader_names[MAXIMUM_SHADERS_PER_MODEL];
};

/* the nodes a part of a model of many nodes is drawn with, by its vertex
buffer (custom_edition_geometry.c's part_palette) */
struct mod_model_palette
{
	struct vertex_buffer const *vertex_buffer;
	byte node_count;
	byte nodes[MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART];
};

/* a model tag file read, and what it makes */
struct mod_model
{
	struct mod_model *next;
	long tag_index;
	/* the file (its index in the mods' files of the last time they were
	found), and its path, size and modification time, to tell whether it
	changed */
	long file;
	char *path;
	unsigned long file_size;
	unsigned long stamp[2];
	/* the definition it makes, and the blocks it has of its own */
	struct model model;
	struct model_region *regions;
	struct model_region_permutation *permutations;
	struct model_geometry *geometries;
	struct model_geometry_part *parts;
	long part_count;
	struct model_shader_reference *shaders;
	struct mod_model_palette *palettes;
	long palette_count;
	/* the compressed vertices and strips the parts' buffers are made from,
	their size, and whether they are in contiguous memory */
	byte *geometry;
	unsigned long geometry_size;
	boolean geometry_contiguous;
	unsigned long kept_bytes;
	/* its rig (NULL: none), and the file it was read from (its path, size
	and modification time) */
	struct mod_rig *rig;
	char *rig_path;
	unsigned long rig_size;
	unsigned long rig_stamp[2];
	/* its skin's parts sent to the renderer (one a part; NULL none yet),
	while what it was sent is kept (xgpu_backend_sent_serial's count then) */
	byte *skin_sent;
	unsigned long skin_sent_serial;
	/* the mods' memory its rig and its skin hold */
	unsigned long rig_bytes;
	unsigned long skin_bytes;
	/* its skin (NULL: none): its parts' vertices' four joints and weights,
	of its rig's bones (<model>.skin, mod_skins.c), and its file's path,
	size and modification time */
	struct mod_skin *skin;
	char *skin_path;
	unsigned long skin_size;
	unsigned long skin_stamp[2];
	/* the rig's bones it was read against (0: no rig) */
	short skin_bones;
};

/* a draw's rig palette: its bones' skin matrices, found this frame by the
skin matrices the draw's skinning holds (key; NULL once the draw is over) */
struct rig_palette
{
	void const *key;
	short bone_count;
	short capacity;
	/* a copy's of the renderer's memory pool: RIG_COPY_QUEUED (released with
	the transparent geometry's queue) or RIG_COPY_WINDOW (with the window);
	else a draw's own */
	short copy;
	float (*matrices)[12];
	/* its model, which has a skin (its parts' draws are skinned by it) */
	struct mod_model *model;
	/* its object's and model's (as their springs' state is keyed; 0 none),
	whose palette of the frame before its motion takes (rig_motion) */
	unsigned long long object_key;
};

/* an object's palette as its motion has it (display.temporal_aa, the
ray-traced lighting's guides): of the draw its motion keeps, the frame's
and the frame before's (where it was drawn then, of as many bones) */
struct rig_motion
{
	unsigned long long key;
	long frame;
	short bone_count;
	short capacity;
	boolean history;
	float (*current)[12];
	float (*previous)[12];
};

enum
{
	RIG_COPY_NONE,
	RIG_COPY_QUEUED,
	RIG_COPY_WINDOW
};

/* a model of the map drawn from a file: the map's own definition, given
back when it goes */
struct mod_model_override
{
	struct mod_model *model;
	struct model map_model;
};

static struct
{
	/* by the map's tag, its override (none: the map's own) */
	struct mod_model_override *overrides;
	long override_count;
	/* every model made while the map is loaded, and the contiguous memory
	their geometry takes */
	struct mod_model *models;
	unsigned long contiguous_bytes;
	/* the rigs' springs' state (per object and model), and the game time it
	was last aged at */
	struct mod_rig_states *rig_states;
	double rig_states_aged;
	/* this frame's draws' palettes (rig_palette_count of them, in frame
	rig_palette_frame), by their skin matrices; their buffers kept from
	frame to frame */
	struct rig_palette *rig_palettes;
	long rig_palette_count;
	long rig_palette_capacity;
	long rig_palette_frame;
	/* the renderer's skinning: a palette sent for the draws that follow,
	and the part they draw (its key, 0 none), while what it was sent is kept
	(xgpu_backend_sent_serial's count then) */
	boolean rig_palette_sent;
	struct mod_model *rig_model;
	unsigned long rig_part_sent;
	unsigned long rig_sent_serial;
	/* the objects' palettes for their motion (rig_motion_count of them;
	those not drawn in the frame before taken again) */
	struct rig_motion *rig_motions;
	long rig_motion_count;
} mod_models_globals;

/* (the renderer's: xgpu_stream_encode.c) */
int xgpu_backend_mod_skin(unsigned long kind, unsigned long key, const void *data, unsigned long count,
	long segment, unsigned long offset);
unsigned long xgpu_backend_sent_serial(void);
/* (d3d8_device.c's) where the mirror holds a vertex buffer's first vertex */
BOOL d3d8_vertex_buffer_place(const void *buffer, unsigned long size, long *segment, unsigned long *offset);

/* ---------- private code */

static boolean close_enough(
	real first,
	real second)
{
	return fabs(first - second) <= MAXIMUM_DIFFERENCE;
}

static boolean points_close(
	real_point3d const *first,
	real_point3d const *second)
{
	return close_enough(first->x, second->x) && close_enough(first->y, second->y) &&
		close_enough(first->z, second->z);
}

/* (a rotation and its negation are the same) */
static boolean rotations_close(
	real_quaternion const *first,
	real_quaternion const *second)
{
	return (close_enough(first->v.i, second->v.i) && close_enough(first->v.j, second->v.j) &&
			close_enough(first->v.k, second->v.k) && close_enough(first->w, second->w)) ||
		(close_enough(first->v.i, -second->v.i) && close_enough(first->v.j, -second->v.j) &&
			close_enough(first->v.k, -second->v.k) && close_enough(first->w, -second->w));
}

static boolean vector_compressible(
	real_vector3d const *vector)
{
	/* a NaN fails every comparison */
	return fabs(vector->i) <= MAXIMUM_COMPRESSIBLE_COMPONENT &&
		fabs(vector->j) <= MAXIMUM_COMPRESSIBLE_COMPONENT &&
		fabs(vector->k) <= MAXIMUM_COMPRESSIBLE_COMPONENT;
}

static void read_point(
	byte const *bytes,
	real_point3d *point)
{
	point->x = mods_read_real(bytes);
	point->y = mods_read_real(bytes + 4);
	point->z = mods_read_real(bytes + 8);
}

static void read_vector(
	byte const *bytes,
	real_vector3d *vector)
{
	vector->i = mods_read_real(bytes);
	vector->j = mods_read_real(bytes + 4);
	vector->k = mods_read_real(bytes + 8);
}

static void read_quaternion(
	byte const *bytes,
	real_quaternion *quaternion)
{
	read_vector(bytes, &quaternion->v);
	quaternion->w = mods_read_real(bytes + 12);
}

static boolean point_finite(
	real_point3d const *point)
{
	return mods_finite_real(point->x) && mods_finite_real(point->y) && mods_finite_real(point->z);
}

static boolean quaternion_finite(
	real_quaternion const *quaternion)
{
	return mods_finite_real(quaternion->v.i) && mods_finite_real(quaternion->v.j) &&
		mods_finite_real(quaternion->v.k) && mods_finite_real(quaternion->w);
}

/* a tag file's name (TAG_STRING_LENGTH characters at most), terminated */
static void read_name(
	byte const *bytes,
	char name[TAG_STRING_LENGTH + 1])
{
	memcpy(name, bytes, TAG_STRING_LENGTH);
	name[TAG_STRING_LENGTH] = 0;
}

/* `count` elements of `size` bytes at *cursor, which passes them: FALSE
when they are more than `maximum` or not all in the file */
static boolean block_take(
	struct model_file const *file,
	unsigned long *cursor,
	long count,
	long maximum,
	unsigned long size,
	unsigned long *offset)
{
	if (count < 0 || count > maximum || !mods_in_file(*cursor, (unsigned long)count * size, file->size))
	{
		return FALSE;
	}
	*offset = *cursor;
	*cursor += (unsigned long)count * size;

	return TRUE;
}

/* a block's count, in a tag file's element */
static long block_count(
	byte const *element,
	unsigned long offset)
{
	return (long)mods_read_be32(element + offset);
}

/* Walks the file, finding where everything is: FALSE (with *reason) when a
count is past what the tool allows, something is not in the file, or the
file goes on past its last shader's name. */
static boolean model_file_walk(
	struct model_file *file,
	char const **reason)
{
	byte const *root = file->bytes + MOD_TAG_FILE_HEADER_SIZE;
	unsigned long cursor = MOD_TAG_FILE_HEADER_SIZE + MODEL_SIZE;
	long index;
	long part_index = 0;

	*reason = "a count of its blocks is past what the tool allows, or the blocks are not all in the file";
	file->model_flags = mods_read_be32(root + MODEL_FLAGS_OFFSET);
	file->marker_count = block_count(root, MODEL_MARKERS_OFFSET);
	file->node_count = block_count(root, MODEL_NODES_OFFSET);
	file->region_count = block_count(root, MODEL_REGIONS_OFFSET);
	file->geometry_count = block_count(root, MODEL_GEOMETRIES_OFFSET);
	file->shader_count = block_count(root, MODEL_SHADERS_OFFSET);

	if (!block_take(file, &cursor, file->marker_count, MAXIMUM_MARKERS_PER_MODEL, MARKER_SIZE, &file->markers))
	{
		return FALSE;
	}
	for (index = 0; index < file->marker_count; index++)
	{
		byte const *marker = file->bytes + file->markers + (unsigned long)index * MARKER_SIZE;

		file->marker_instance_counts[index] = block_count(marker, MARKER_INSTANCES_OFFSET);
		if (!block_take(file, &cursor, file->marker_instance_counts[index], MAXIMUM_INSTANCES_PER_MODEL_MARKER,
			MARKER_INSTANCE_SIZE, &file->marker_instances[index]))
		{
			return FALSE;
		}
	}
	if (!block_take(file, &cursor, file->node_count, MAXIMUM_NODES_PER_MODEL, NODE_SIZE, &file->nodes) ||
		!block_take(file, &cursor, file->region_count, MAXIMUM_REGIONS_PER_MODEL, REGION_SIZE, &file->regions))
	{
		return FALSE;
	}
	for (index = 0; index < file->region_count; index++)
	{
		byte const *region = file->bytes + file->regions + (unsigned long)index * REGION_SIZE;
		long permutation;

		file->permutation_counts[index] = block_count(region, REGION_PERMUTATIONS_OFFSET);
		if (!block_take(file, &cursor, file->permutation_counts[index], MAXIMUM_PERMUTATIONS_PER_MODEL_REGION,
			PERMUTATION_SIZE, &file->permutations[index]))
		{
			return FALSE;
		}
		for (permutation = 0; permutation < file->permutation_counts[index]; permutation++)
		{
			byte const *element = file->bytes + file->permutations[index] + (unsigned long)permutation * PERMUTATION_SIZE;

			file->permutation_marker_counts[index][permutation] = block_count(element, PERMUTATION_MARKERS_OFFSET);
			if (!block_take(file, &cursor, file->permutation_marker_counts[index][permutation],
				MAXIMUM_MARKERS_PER_MODEL_REGION_PERMUTATION, PERMUTATION_MARKER_SIZE,
				&file->permutation_markers[index][permutation]))
			{
				return FALSE;
			}
		}
	}
	{
		unsigned long geometries;

		if (!block_take(file, &cursor, file->geometry_count, MAXIMUM_GEOMETRIES_PER_MODEL, GEOMETRY_SIZE, &geometries))
		{
			return FALSE;
		}
		for (index = 0; index < file->geometry_count; index++)
		{
			byte const *geometry = file->bytes + geometries + (unsigned long)index * GEOMETRY_SIZE;
			unsigned long parts;
			long part;

			file->geometry_part_counts[index] = block_count(geometry, GEOMETRY_PARTS_OFFSET);
			if (!block_take(file, &cursor, file->geometry_part_counts[index], MAXIMUM_PARTS_PER_MODEL_GEOMETRY,
				file->part_size, &parts))
			{
				return FALSE;
			}
			for (part = 0; part < file->geometry_part_counts[index]; part++)
			{
				struct file_part *found = &file->parts[part_index++];
				byte const *element = file->bytes + parts + (unsigned long)part * file->part_size;
				unsigned long compressed;

				found->offset = parts + (unsigned long)part * file->part_size;
				found->vertex_count = block_count(element, PART_VERTICES_OFFSET);
				found->strip_element_count = block_count(element, PART_TRIANGLES_OFFSET);
				if (!block_take(file, &cursor, found->vertex_count, MAXIMUM_VERTICES_PER_MODEL_GEOMETRY_PART, VERTEX_SIZE,
						&found->vertices) ||
					!block_take(file, &cursor, block_count(element, PART_COMPRESSED_VERTICES_OFFSET),
						MAXIMUM_VERTICES_PER_MODEL_GEOMETRY_PART, COMPRESSED_VERTEX_SIZE, &compressed) ||
					!block_take(file, &cursor, found->strip_element_count, MAXIMUM_TRIANGLES_PER_MODEL_GEOMETRY_PART,
						STRIP_ELEMENT_SIZE, &found->strip))
				{
					return FALSE;
				}
			}
		}
	}
	file->part_count = part_index;
	if (!block_take(file, &cursor, file->shader_count, MAXIMUM_SHADERS_PER_MODEL, SHADER_REFERENCE_SIZE, &file->shaders))
	{
		return FALSE;
	}
	*reason = "a shader's name is not in the file";
	for (index = 0; index < file->shader_count; index++)
	{
		byte const *reference = file->bytes + file->shaders + (unsigned long)index * SHADER_REFERENCE_SIZE;
		unsigned long length = mods_read_be32(reference + SHADER_REFERENCE_NAME_LENGTH_OFFSET);

		file->shader_names[index] = cursor;
		if (!length || length > 255 || !mods_in_file(cursor, length + 1, file->size) ||
			file->bytes[cursor + length] != 0 || memchr(file->bytes + cursor, 0, length))
		{
			return FALSE;
		}
		cursor += length + 1;
	}
	*reason = "the file goes on past its last shader's name";

	return cursor == file->size;
}

/* the most parts a file walked can find (MAXIMUM_PARTS_PER_MODEL_GEOMETRY
for each of its geometries), for the room to note them in; NONE when its
geometries are more than the tool allows */
static long model_file_part_count(
	struct model_file const *file)
{
	byte const *root = file->bytes + MOD_TAG_FILE_HEADER_SIZE;
	long geometry_count = block_count(root, MODEL_GEOMETRIES_OFFSET);

	/* (model_file_walk finds the parts; this is only their most) */
	if (geometry_count < 0 || geometry_count > MAXIMUM_GEOMETRIES_PER_MODEL)
		return NONE;

	return geometry_count * MAXIMUM_PARTS_PER_MODEL_GEOMETRY;
}

/* Whether the file's nodes are the map's: their names, hierarchy and
default positions. */
static boolean nodes_match(
	struct model_file const *file,
	struct model const *map_model)
{
	long index;

	if (file->node_count != map_model->nodes.count)
	{
		return FALSE;
	}
	for (index = 0; index < file->node_count; index++)
	{
		byte const *element = file->bytes + file->nodes + (unsigned long)index * NODE_SIZE;
		struct model_node const *map_node = TAG_BLOCK_GET_ELEMENT(&map_model->nodes, index, struct model_node);
		char name[TAG_STRING_LENGTH + 1];
		real_point3d translation;
		real_quaternion rotation;

		if (!map_node)
			return FALSE;
		read_name(element, name);
		read_point(element + NODE_TRANSLATION_OFFSET, &translation);
		read_quaternion(element + NODE_ROTATION_OFFSET, &rotation);
		if (strncmp(name, map_node->name, TAG_STRING_LENGTH) ||
			mods_read_short(element + NODE_HIERARCHY_OFFSET) != map_node->next_sibling_node_index ||
			mods_read_short(element + NODE_HIERARCHY_OFFSET + 2) != map_node->first_child_node_index ||
			mods_read_short(element + NODE_HIERARCHY_OFFSET + 4) != map_node->parent_node_index ||
			!point_finite(&translation) || !quaternion_finite(&rotation) ||
			!points_close(&translation, &map_node->default_translation) ||
			!rotations_close(&rotation, &map_node->default_rotation) ||
			!close_enough(mods_read_real(element + NODE_DISTANCE_OFFSET), map_node->node_distance_from_parent))
		{
			return FALSE;
		}
	}

	return TRUE;
}

/* Whether the file's regions and permutations are the map's (names and the
flags the machines agree on), each permutation's geometries ones the file
has. */
static boolean regions_match(
	struct model_file const *file,
	struct model const *map_model)
{
	long region_index;

	if (file->region_count != map_model->regions.count)
	{
		return FALSE;
	}
	for (region_index = 0; region_index < file->region_count; region_index++)
	{
		byte const *region = file->bytes + file->regions + (unsigned long)region_index * REGION_SIZE;
		struct model_region const *map_region = TAG_BLOCK_GET_ELEMENT(&map_model->regions, region_index,
			struct model_region);
		char name[TAG_STRING_LENGTH + 1];
		long permutation_index;

		read_name(region, name);
		if (!map_region || strncmp(name, map_region->name, TAG_STRING_LENGTH) ||
			file->permutation_counts[region_index] != map_region->permutations.count)
		{
			return FALSE;
		}
		for (permutation_index = 0; permutation_index < file->permutation_counts[region_index]; permutation_index++)
		{
			byte const *permutation = file->bytes + file->permutations[region_index] +
				(unsigned long)permutation_index * PERMUTATION_SIZE;
			struct model_region_permutation const *map_permutation = TAG_BLOCK_GET_ELEMENT(&map_region->permutations,
				permutation_index, struct model_region_permutation);
			long detail;

			read_name(permutation, name);
			if (!map_permutation || strncmp(name, map_permutation->name, TAG_STRING_LENGTH) ||
				(mods_read_be32(permutation + PERMUTATION_FLAGS_OFFSET) & PERMUTATION_FLAGS_MASK) !=
					((unsigned long)map_permutation->flags & PERMUTATION_FLAGS_MASK))
			{
				return FALSE;
			}
			for (detail = 0; detail < 5; detail++)
			{
				short geometry = mods_read_short(permutation + PERMUTATION_GEOMETRIES_OFFSET + 2 * detail);

				/* (a detail level the map draws nothing at stays so) */
				if (map_permutation->geometry_indices[detail] == NONE ? geometry != NONE :
					geometry < 0 || geometry >= file->geometry_count)
				{
					return FALSE;
				}
			}
		}
	}

	return TRUE;
}

/* the marker instances of the map's model (its markers', and its
permutations' should it have any), into `instances`: their count, or NONE
when they are more than it holds */
static long map_marker_instances(
	struct model const *map_model,
	struct marker_instance *instances)
{
	long count = 0;
	long marker_index;
	long region_index;

	for (marker_index = 0; marker_index < map_model->markers.count; marker_index++)
	{
		struct model_marker const *marker = TAG_BLOCK_GET_ELEMENT(&map_model->markers, marker_index, struct model_marker);
		long instance_index;

		for (instance_index = 0; marker && instance_index < marker->instances.count; instance_index++)
		{
			struct model_marker_instance const *instance = TAG_BLOCK_GET_ELEMENT(&marker->instances, instance_index,
				struct model_marker_instance);
			struct marker_instance *found = &instances[count];

			if (!instance)
				continue;
			if (count == MAXIMUM_MARKER_INSTANCES)
				return NONE;
			memcpy(found->name, marker->name, TAG_STRING_LENGTH);
			found->name[TAG_STRING_LENGTH] = 0;
			found->region_index = instance->region_index;
			found->permutation_index = instance->permutation_index;
			found->node_index = instance->node_index;
			found->translation = instance->translation;
			found->rotation = instance->rotation;
			found->matched = FALSE;
			count++;
		}
	}
	for (region_index = 0; region_index < map_model->regions.count; region_index++)
	{
		struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&map_model->regions, region_index, struct model_region);
		long permutation_index;

		for (permutation_index = 0; region && permutation_index < region->permutations.count; permutation_index++)
		{
			struct model_region_permutation const *permutation = TAG_BLOCK_GET_ELEMENT(&region->permutations,
				permutation_index, struct model_region_permutation);
			long marker_index_in_permutation;

			/* (object_marker: a name, a node, a rotation and a translation,
			as a tag file's permutation markers are, PERMUTATION_MARKER_SIZE) */
			for (marker_index_in_permutation = 0; permutation &&
				marker_index_in_permutation < permutation->markers.count; marker_index_in_permutation++)
			{
				byte const *marker = (byte const *)permutation->markers.address +
					(unsigned long)marker_index_in_permutation * PERMUTATION_MARKER_SIZE;
				struct marker_instance *found = &instances[count];

				if (!permutation->markers.address)
					break;
				if (count == MAXIMUM_MARKER_INSTANCES)
					return NONE;
				memcpy(found->name, marker, TAG_STRING_LENGTH);
				found->name[TAG_STRING_LENGTH] = 0;
				found->region_index = (short)region_index;
				found->permutation_index = (short)permutation_index;
				csmemcpy(&found->node_index, marker + PERMUTATION_MARKER_NODE_OFFSET, sizeof(short));
				csmemcpy(&found->rotation, marker + PERMUTATION_MARKER_ROTATION_OFFSET, sizeof(found->rotation));
				csmemcpy(&found->translation, marker + PERMUTATION_MARKER_TRANSLATION_OFFSET, sizeof(found->translation));
				found->matched = FALSE;
				count++;
			}
		}
	}

	return count;
}

/* Whether a marker instance of the file is one of the map's not yet
matched, and matches it. */
static boolean marker_instance_match(
	struct marker_instance *instances,
	long count,
	char const *name,
	short region_index,
	short permutation_index,
	short node_index,
	real_point3d const *translation,
	real_quaternion const *rotation)
{
	long index;

	if (!point_finite(translation) || !quaternion_finite(rotation))
	{
		return FALSE;
	}
	for (index = 0; index < count; index++)
	{
		struct marker_instance *instance = &instances[index];

		if (!instance->matched && !strncmp(instance->name, name, TAG_STRING_LENGTH) &&
			instance->region_index == region_index && instance->permutation_index == permutation_index &&
			instance->node_index == node_index && points_close(&instance->translation, translation) &&
			rotations_close(&instance->rotation, rotation))
		{
			instance->matched = TRUE;
			return TRUE;
		}
	}

	return FALSE;
}

/* Whether the file's markers, on its model or on its permutations, are the
map's, every one of them (*reason says why not). */
static boolean markers_match(
	struct model_file const *file,
	struct model const *map_model,
	char const **reason)
{
	struct marker_instance *instances = malloc(MAXIMUM_MARKER_INSTANCES * sizeof(*instances));
	long count;
	long matched = 0;
	long index;
	boolean match = TRUE;

	*reason = "out of memory";
	if (!instances)
	{
		return FALSE;
	}
	*reason = "the map's model has more marker instances than are compared";
	count = map_marker_instances(map_model, instances);
	if (count == NONE)
	{
		free(instances);
		return FALSE;
	}
	*reason = "its markers are not the map's (their names, nodes, positions and rotations must be)";
	/* (as many as the map's first: each is then looked for among them) */
	for (index = 0; index < file->marker_count; index++)
		matched += file->marker_instance_counts[index];
	for (index = 0; index < file->region_count; index++)
	{
		long permutation_index;

		for (permutation_index = 0; permutation_index < file->permutation_counts[index]; permutation_index++)
			matched += file->permutation_marker_counts[index][permutation_index];
	}
	if (matched != count)
	{
		free(instances);
		return FALSE;
	}
	for (index = 0; match && index < file->marker_count; index++)
	{
		byte const *marker = file->bytes + file->markers + (unsigned long)index * MARKER_SIZE;
		char name[TAG_STRING_LENGTH + 1];
		long instance_index;

		read_name(marker, name);
		for (instance_index = 0; match && instance_index < file->marker_instance_counts[index]; instance_index++)
		{
			byte const *instance = file->bytes + file->marker_instances[index] +
				(unsigned long)instance_index * MARKER_INSTANCE_SIZE;
			real_point3d translation;
			real_quaternion rotation;

			read_point(instance + 4, &translation);
			read_quaternion(instance + 16, &rotation);
			match = marker_instance_match(instances, count, name, instance[0], instance[1], instance[2], &translation,
				&rotation);
		}
	}
	for (index = 0; match && index < file->region_count; index++)
	{
		long permutation_index;

		for (permutation_index = 0; match && permutation_index < file->permutation_counts[index]; permutation_index++)
		{
			long marker_index;

			for (marker_index = 0; match && marker_index < file->permutation_marker_counts[index][permutation_index];
				marker_index++)
			{
				byte const *marker = file->bytes + file->permutation_markers[index][permutation_index] +
					(unsigned long)marker_index * PERMUTATION_MARKER_SIZE;
				char name[TAG_STRING_LENGTH + 1];
				real_point3d translation;
				real_quaternion rotation;

				read_name(marker, name);
				read_quaternion(marker + PERMUTATION_MARKER_ROTATION_OFFSET, &rotation);
				read_point(marker + PERMUTATION_MARKER_TRANSLATION_OFFSET, &translation);
				match = marker_instance_match(instances, count, name, (short)index, (short)permutation_index,
					mods_read_short(marker + PERMUTATION_MARKER_NODE_OFFSET), &translation, &rotation);
			}
		}
	}
	free(instances);

	/* (each matched one of the map's, as many as it has: none is missing) */
	return match;
}

/* the map's shader the file's shader reference `index` names (a tag of one
of the shader groups of that name, its own group's first), or NONE */
static long shader_find(
	struct model_file const *file,
	long index)
{
	static unsigned long const shader_groups[] =
	{
		'soso', 'senv', 'schi', 'scex', 'sotr', 'sgla', 'smet', 'spla', 'swat',
	};
	byte const *reference = file->bytes + file->shaders + (unsigned long)index * SHADER_REFERENCE_SIZE;
	char const *name = (char const *)file->bytes + file->shader_names[index];
	unsigned long file_group = mods_read_be32(reference);
	long tag_index = NONE;
	long group;

	for (group = 0; tag_index == NONE && group < (long)NUMBEROF(shader_groups); group++)
	{
		if (shader_groups[group] == file_group)
			tag_index = tag_loaded((long)file_group, name);
	}
	for (group = 0; tag_index == NONE && group < (long)NUMBEROF(shader_groups); group++)
	{
		tag_index = tag_loaded((long)shader_groups[group], name);
	}

	return tag_index;
}

/* the model node a vertex's node index names, through its part's table
when the file's parts have local nodes; NONE for none, and for one past what
is named */
static short vertex_model_node(
	struct model_file const *file,
	byte const *part,
	short node_index)
{
	boolean local = file->gbxmodel && TEST_FLAG(file->model_flags, MODEL_PARTS_HAVE_LOCAL_NODES_BIT);

	if (node_index < 0)
	{
		return NONE;
	}
	if (local)
	{
		byte local_count = part[GBXMODEL_PART_LOCAL_NODE_COUNT_OFFSET];

		if (node_index >= local_count || local_count > MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART)
			return NONE;
		node_index = part[GBXMODEL_PART_LOCAL_NODES_OFFSET + node_index];
	}

	return node_index < file->node_count ? node_index : NONE;
}

/* A part's vertices, as this build keeps them uncompressed, into
`vertices`, their nodes the model's: FALSE when a vertex names a node the
model has not got, or has a value this build cannot draw. */
static boolean part_vertices_read(
	struct model_file const *file,
	struct file_part const *part,
	struct model_vertex_uncompressed *vertices)
{
	byte const *element = file->bytes + part->offset;
	long index;

	for (index = 0; index < part->vertex_count; index++)
	{
		byte const *bytes = file->bytes + part->vertices + (unsigned long)index * VERTEX_SIZE;
		struct model_vertex_uncompressed *vertex = &vertices[index];
		short second;

		read_point(bytes, &vertex->position);
		read_vector(bytes + 0x0C, &vertex->normal);
		read_vector(bytes + 0x18, &vertex->binormal);
		read_vector(bytes + 0x24, &vertex->tangent);
		vertex->texcoord.x = mods_read_real(bytes + 0x30);
		vertex->texcoord.y = mods_read_real(bytes + 0x34);
		vertex->nodes[0] = vertex_model_node(file, element, mods_read_short(bytes + 0x38));
		second = mods_read_short(bytes + 0x3A);
		vertex->node_weights[0] = mods_read_real(bytes + 0x3C);
		vertex->node_weights[1] = mods_read_real(bytes + 0x40);
		/* (none: the first node's alone; it is the first node again, of no
		weight, so that it names no node more) */
		if (second == NONE)
		{
			vertex->nodes[1] = vertex->nodes[0];
			vertex->node_weights[1] = 0.f;
		}
		else
		{
			vertex->nodes[1] = vertex_model_node(file, element, second);
		}
		if (vertex->nodes[0] == NONE || vertex->nodes[1] == NONE ||
			!point_finite(&vertex->position) || !mods_finite_real(vertex->texcoord.x) ||
			!mods_finite_real(vertex->texcoord.y) || !mods_finite_real(vertex->node_weights[0]) ||
			!mods_finite_real(vertex->node_weights[1]) || !vector_compressible(&vertex->normal) ||
			!vector_compressible(&vertex->binormal) || !vector_compressible(&vertex->tangent))
		{
			return FALSE;
		}
	}

	return TRUE;
}

/* The part's strip's indices (the triangles block's, less the empty ones
that end it) counted into part->strip_index_count: FALSE when it has not
got a triangle's, or names a vertex the part has not got. */
static boolean part_strip_check(
	struct model_file const *file,
	struct file_part *part)
{
	byte const *strip = file->bytes + part->strip;
	long count = part->strip_element_count * 3;
	long index;

	while (count > 0 && mods_read_be16(strip + 2 * (count - 1)) == NULL_INDEX)
	{
		count--;
	}
	if (count < 3)
	{
		return FALSE;
	}
	for (index = 0; index < count; index++)
	{
		if (mods_read_be16(strip + 2 * index) >= (unsigned long)part->vertex_count)
			return FALSE;
	}
	part->strip_index_count = count;

	return TRUE;
}

/* a part's link to the part drawn before or after it (prev_filthy_part_index,
next_filthy_part_index), NULL_LINK for none: a tag's two links of 0 are
none, as the tool takes them */
static byte part_link(
	byte const *element,
	unsigned long offset)
{
	return element[PART_PREVIOUS_OFFSET] == 0 && element[PART_NEXT_OFFSET] == 0 ? NULL_LINK : element[offset];
}

/* Whether the parts of each geometry are what this build can draw: their
shaders the file's, their links within the geometry and with no ring, their
strips and vertices sound. */
static boolean parts_check(
	struct model_file *file,
	struct model_vertex_uncompressed *scratch,
	char const **reason)
{
	long geometry_index;
	long first = 0;

	for (geometry_index = 0; geometry_index < file->geometry_count; geometry_index++)
	{
		long count = file->geometry_part_counts[geometry_index];
		long part_index;

		for (part_index = 0; part_index < count; part_index++)
		{
			struct file_part *part = &file->parts[first + part_index];
			byte const *element = file->bytes + part->offset;
			short shader = mods_read_short(element + PART_SHADER_OFFSET);
			byte previous = part_link(element, PART_PREVIOUS_OFFSET);
			byte next = part_link(element, PART_NEXT_OFFSET);
			long steps;
			long link;
			real_point3d centroid;

			*reason = "a part names a shader or part the model has not got, or its parts' links go round";
			if (shader < 0 || shader >= file->shader_count ||
				(previous != NULL_LINK && previous >= count) || (next != NULL_LINK && next >= count))
			{
				return FALSE;
			}
			/* (the transparent sort draws a part after those it links
			before it: the links must end) */
			for (link = part_index, steps = 0; link != NULL_LINK && steps <= count; steps++)
			{
				link = part_link(file->bytes + file->parts[first + link].offset, PART_NEXT_OFFSET);
				if (link != NULL_LINK && link >= count)
					return FALSE;
			}
			if (steps > count)
			{
				return FALSE;
			}
			*reason = "a part has no uncompressed vertices (the tool's tag files have them), or its strip has no triangle or names a vertex it has not got";
			if (part->vertex_count < 1 || !part_strip_check(file, part))
			{
				return FALSE;
			}
			*reason = "a part's vertex names a node the model has not got, or has a value this build cannot draw";
			read_point(element + PART_CENTROID_OFFSET, &centroid);
			if (!point_finite(&centroid) || !part_vertices_read(file, part, scratch))
			{
				return FALSE;
			}
		}
		first += count;
	}

	return TRUE;
}

/* the part's centroid's nodes and weights, as the tool makes them: its two
nodes most weighted by its vertices, their weights shared between them */
static void part_centroid_nodes(
	struct model_geometry_part *part,
	struct model_vertex_uncompressed const *vertices,
	long vertex_count,
	long node_count)
{
	real weights[MAXIMUM_NODES_PER_MODEL];
	short first = NONE;
	short second = NONE;
	long index;

	csmemset(weights, 0, sizeof(weights));
	for (index = 0; index < vertex_count; index++)
	{
		weights[vertices[index].nodes[0]] += vertices[index].node_weights[0];
		weights[vertices[index].nodes[1]] += vertices[index].node_weights[1];
	}
	for (index = 0; index < node_count; index++)
	{
		if (first == NONE || weights[index] > weights[first])
		{
			second = first;
			first = (short)index;
		}
		else if (second == NONE || weights[index] > weights[second])
		{
			second = (short)index;
		}
	}
	part->centroid_primary_node_index = 0;
	part->centroid_secondary_node_index = 0;
	part->centroid_primary_node_weight = 1.f;
	part->centroid_secondary_node_weight = 0.f;
	if (node_count > 1 && first != NONE && weights[first] > 0.f)
	{
		part->centroid_primary_node_index = first;
		if (second != NONE && weights[second] > 0.f)
		{
			real total = weights[first] + weights[second];

			part->centroid_secondary_node_index = second;
			part->centroid_primary_node_weight = weights[first] / total;
			part->centroid_secondary_node_weight = weights[second] / total;
		}
	}
}

/* The nodes a part's vertices name, at most
MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART of them, into the palette, and the
vertices made to name them by their place there: FALSE when there are more. */
static boolean part_palette_make(
	struct mod_model_palette *palette,
	struct model_vertex_uncompressed *vertices,
	long vertex_count)
{
	long index;

	palette->node_count = 0;
	for (index = 0; index < vertex_count; index++)
	{
		long slot;

		for (slot = 0; slot < 2; slot++)
		{
			short node = vertices[index].nodes[slot];
			short local;

			for (local = 0; local < palette->node_count && palette->nodes[local] != node; local++)
			{
			}
			if (local == palette->node_count)
			{
				if (palette->node_count == MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART)
					return FALSE;
				palette->nodes[palette->node_count++] = (byte)node;
			}
			vertices[index].nodes[slot] = local;
		}
	}

	return TRUE;
}

/* (d3d8_device.c's: geometry a map's preparation's record names, #1169) */
void d3d8_geometry_named(const void *base, unsigned long size, const char *name);
void d3d8_geometry_unnamed(const void *base);

/* geometry the renderer draws from: in the Xbox's contiguous memory, as a
map's is (custom_edition_geometry.c's geometry_allocate), while the mods'
models take no more of it than MAXIMUM_CONTIGUOUS_GEOMETRY_BYTES; else the
heap */
static void *geometry_allocate(
	unsigned long size,
	boolean *contiguous)
{
	void *geometry = NULL;

	if (size <= MAXIMUM_CONTIGUOUS_GEOMETRY_BYTES - mod_models_globals.contiguous_bytes)
		geometry = XPhysicalAlloc(size, (unsigned long)-1, 0, PAGE_READWRITE);
	*contiguous = geometry != NULL;
	if (geometry)
		mod_models_globals.contiguous_bytes += size;
	else
		geometry = system_malloc(size);

	return geometry;
}

static void geometry_free(
	void *geometry,
	unsigned long size,
	boolean contiguous)
{
	if (contiguous)
	{
		XPhysicalFree(geometry);
		mod_models_globals.contiguous_bytes -= size;
	}
	else
	{
		system_free(geometry);
	}
}

static void model_skin_forget(struct mod_model *made);

static void mod_model_free(
	struct mod_model *made)
{
	long index;

	for (index = 0; made->parts && index < made->part_count; index++)
	{
		rasterizer_triangle_buffer_delete(&made->parts[index].triangle_buffer);
		rasterizer_vertex_buffer_delete(&made->parts[index].vertex_buffer);
	}
	/* (the game's free, debug_free, does not take NULL) */
	if (made->geometry)
	{
		d3d8_geometry_unnamed(made->geometry);
		geometry_free(made->geometry, made->geometry_size, made->geometry_contiguous);
	}
	if (made->path)
		free(made->path);
	if (made->regions)
		free(made->regions);
	if (made->permutations)
		free(made->permutations);
	if (made->geometries)
		free(made->geometries);
	if (made->parts)
		free(made->parts);
	if (made->shaders)
		free(made->shaders);
	if (made->palettes)
		free(made->palettes);
	if (made->rig)
		mod_rig_delete(made->rig);
	if (made->rig_path)
		free(made->rig_path);
	mods_memory_give(made->rig_bytes + made->skin_bytes);
	model_skin_forget(made);
	if (made->skin)
		mod_skin_delete(made->skin);
	if (made->skin_path)
		free(made->skin_path);
	free(made);

	return;
}

/* The map's regions and permutations, as the map has them (their markers
the map's), each permutation drawing the file's geometries. */
static boolean regions_make(
	struct mod_model *made,
	struct model_file const *file,
	struct model const *map_model)
{
	long permutation_count = 0;
	long region_index;
	long next = 0;

	for (region_index = 0; region_index < map_model->regions.count; region_index++)
	{
		permutation_count += file->permutation_counts[region_index];
	}
	made->regions = malloc((size_t)map_model->regions.count * sizeof(*made->regions) + 1);
	made->permutations = malloc((size_t)permutation_count * sizeof(*made->permutations) + 1);
	if (!made->regions || !made->permutations)
	{
		return FALSE;
	}
	made->kept_bytes += (unsigned long)map_model->regions.count * sizeof(*made->regions) +
		(unsigned long)permutation_count * sizeof(*made->permutations);
	for (region_index = 0; region_index < map_model->regions.count; region_index++)
	{
		struct model_region const *map_region = TAG_BLOCK_GET_ELEMENT(&map_model->regions, region_index,
			struct model_region);
		long permutation_index;

		made->regions[region_index] = *map_region;
		made->regions[region_index].permutations.address = made->permutations + next;
		made->regions[region_index].permutations.definition = NULL;
		for (permutation_index = 0; permutation_index < map_region->permutations.count; permutation_index++)
		{
			struct model_region_permutation *permutation = &made->permutations[next++];
			byte const *element = file->bytes + file->permutations[region_index] +
				(unsigned long)permutation_index * PERMUTATION_SIZE;
			long detail;

			*permutation = *TAG_BLOCK_GET_ELEMENT(&map_region->permutations, permutation_index,
				struct model_region_permutation);
			for (detail = 0; detail < 5; detail++)
			{
				permutation->geometry_indices[detail] = mods_read_short(element + PERMUTATION_GEOMETRIES_OFFSET + 2 * detail);
			}
		}
	}
	made->model.regions.address = made->regions;
	made->model.regions.definition = NULL;

	return TRUE;
}

/* The file's shaders, each the map's of its name. */
static boolean shaders_make(
	struct mod_model *made,
	struct model_file const *file,
	char const **reason)
{
	long index;

	made->shaders = malloc((size_t)file->shader_count * sizeof(*made->shaders) + 1);
	if (!made->shaders)
	{
		*reason = "out of memory";
		return FALSE;
	}
	made->kept_bytes += (unsigned long)file->shader_count * sizeof(*made->shaders);
	for (index = 0; index < file->shader_count; index++)
	{
		struct model_shader_reference *shader = &made->shaders[index];
		long tag_index = shader_find(file, index);

		if (tag_index == NONE)
		{
			*reason = "it names a shader the map has not got (a mod cannot add tags)";
			return FALSE;
		}
		csmemset(shader, 0, sizeof(*shader));
		shader->shader.group_tag = tag_get_group_tag(tag_index);
		shader->shader.index = tag_index;
		shader->shader.name = tag_get_name(tag_index);
		shader->shader.name_length = (long)strlen(shader->shader.name);
		/* (a negative one, the tool's none, is the shader's first: the
		renderer takes the permutation modulo the bitmap's count) */
		shader->permutation_index = MAX(0, mods_read_short(file->bytes + file->shaders +
			(unsigned long)index * SHADER_REFERENCE_SIZE + SHADER_REFERENCE_PERMUTATION_OFFSET));
	}
	made->model.shaders.count = file->shader_count;
	made->model.shaders.address = made->shaders;
	made->model.shaders.definition = NULL;

	return TRUE;
}

/* the position's hash, by its bits */
static unsigned long position_hash(
	real_point3d const *position)
{
	unsigned long words[3];
	unsigned long hash = 2166136261UL;
	long index;

	memcpy(words, position, sizeof(words));
	for (index = 0; index < 3; index++)
		hash = (hash ^ words[index]) * 16777619UL;

	return hash;
}

/* Blends the normals of the model's vertices that have the same position,
every part's, as the tool does for a model whose tag asks for it: each
their sum made a unit vector (one that sums to none, the x axis). FALSE
when there is no memory for it. */
static boolean shared_normals_blend(
	struct model_vertex_uncompressed *vertices,
	long count)
{
	unsigned long size = 1;
	long *table;
	long *firsts;
	real_vector3d *sums;
	long index;

	while (size < (unsigned long)count * 2)
		size <<= 1;
	table = malloc(size * sizeof(*table));
	firsts = malloc((size_t)count * sizeof(*firsts) + 1);
	sums = malloc((size_t)count * sizeof(*sums) + 1);
	if (!table || !firsts || !sums)
	{
		if (table)
			free(table);
		if (firsts)
			free(firsts);
		if (sums)
			free(sums);
		return FALSE;
	}
	for (index = 0; index < (long)size; index++)
		table[index] = NONE;
	/* (each vertex's first of its position, and the sum of their normals) */
	for (index = 0; index < count; index++)
	{
		unsigned long slot = position_hash(&vertices[index].position) & (size - 1);

		while (table[slot] != NONE &&
			memcmp(&vertices[table[slot]].position, &vertices[index].position, sizeof(real_point3d)))
		{
			slot = (slot + 1) & (size - 1);
		}
		if (table[slot] == NONE)
		{
			table[slot] = index;
			sums[index].i = sums[index].j = sums[index].k = 0.f;
		}
		firsts[index] = table[slot];
		add_vectors3d(&sums[firsts[index]], &vertices[index].normal, &sums[firsts[index]]);
	}
	for (index = 0; index < count; index++)
	{
		if (firsts[index] == index && normalize3d(&sums[index]) == 0.f)
		{
			sums[index].i = 1.f;
			sums[index].j = sums[index].k = 0.f;
		}
	}
	for (index = 0; index < count; index++)
		vertices[index].normal = sums[firsts[index]];
	free(table);
	free(firsts);
	free(sums);

	return TRUE;
}

/* The file's geometries and parts, their vertices compressed and given
buffers, as a Custom Edition map's are. */
static boolean geometries_make(
	struct mod_model *made,
	struct model_file const *file,
	char const **reason)
{
	long vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_model_compressed);
	long uncompressed_vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_model_uncompressed);
	boolean palettes = file->node_count >= RASTERIZER_MAXIMUM_NODES_PER_MODEL;
	unsigned long geometry_bytes = 0;
	struct model_vertex_uncompressed *uncompressed;
	struct model_vertex_uncompressed *scratch;
	struct model_vertex_compressed *vertices;
	word *strips;
	long vertex_total = 0;
	long geometry_index;
	long part_index;
	long first = 0;

	*reason = "out of memory";
	for (part_index = 0; part_index < file->part_count; part_index++)
	{
		vertex_total += file->parts[part_index].vertex_count;
		geometry_bytes += (unsigned long)file->parts[part_index].vertex_count * (unsigned long)vertex_size +
			(unsigned long)file->parts[part_index].strip_index_count * sizeof(word);
	}
	/* (every part's vertices, as this build keeps them uncompressed, at once:
	their normals may be blended across parts. parts_check read them) */
	uncompressed = malloc((size_t)vertex_total * sizeof(*uncompressed) + 1);
	if (!uncompressed)
	{
		return FALSE;
	}
	for (part_index = 0, scratch = uncompressed; part_index < file->part_count; part_index++)
	{
		part_vertices_read(file, &file->parts[part_index], scratch);
		scratch += file->parts[part_index].vertex_count;
	}
	if (TEST_FLAG(file->model_flags, MODEL_BLEND_SHARED_NORMALS_BIT) && !shared_normals_blend(uncompressed, vertex_total))
	{
		free(uncompressed);
		return FALSE;
	}
	made->geometries = malloc((size_t)file->geometry_count * sizeof(*made->geometries) + 1);
	made->parts = malloc((size_t)file->part_count * sizeof(*made->parts) + 1);
	made->palettes = palettes ? malloc((size_t)file->part_count * sizeof(*made->palettes) + 1) : NULL;
	made->geometry_size = geometry_bytes + 1;
	made->geometry = geometry_allocate(made->geometry_size, &made->geometry_contiguous);
	/* (a record names its streams by it, wherever it is: the mod's file's, #1169) */
	if (made->geometry && made->path)
	{
		char name[300];

		snprintf(name, sizeof(name), "mod model %s", made->path);
		d3d8_geometry_named(made->geometry, made->geometry_size, name);
	}
	if (!made->geometries || !made->parts || (palettes && !made->palettes) || !made->geometry)
	{
		free(uncompressed);
		return FALSE;
	}
	csmemset(made->parts, 0, (size_t)file->part_count * sizeof(*made->parts));
	made->kept_bytes += geometry_bytes + (unsigned long)file->geometry_count * sizeof(*made->geometries) +
		(unsigned long)file->part_count * (sizeof(*made->parts) + (palettes ? sizeof(*made->palettes) : 0));
	vertices = (struct model_vertex_compressed *)made->geometry;
	strips = (word *)(vertices + vertex_total);
	scratch = uncompressed;

	for (geometry_index = 0; geometry_index < file->geometry_count; geometry_index++)
	{
		struct model_geometry *geometry = &made->geometries[geometry_index];
		long count = file->geometry_part_counts[geometry_index];

		csmemset(geometry, 0, sizeof(*geometry));
		geometry->parts.count = count;
		geometry->parts.address = made->parts + first;
		for (part_index = 0; part_index < count; part_index++)
		{
			struct file_part const *source = &file->parts[first + part_index];
			struct model_geometry_part *part = &made->parts[first + part_index];
			byte const *element = file->bytes + source->offset;
			long strip_index;

			part->flags = mods_read_be32(element) & ~FLAG(PART_LOCAL_NODES_BIT);
			part->shader_index = mods_read_short(element + PART_SHADER_OFFSET);
			part->previous_part_index = part_link(element, PART_PREVIOUS_OFFSET) == NULL_LINK ? NONE :
				(char)part_link(element, PART_PREVIOUS_OFFSET);
			part->next_part_index = part_link(element, PART_NEXT_OFFSET) == NULL_LINK ? NONE :
				(char)part_link(element, PART_NEXT_OFFSET);
			read_point(element + PART_CENTROID_OFFSET, &part->centroid);
			part_centroid_nodes(part, scratch, source->vertex_count, file->node_count);
			if (palettes)
			{
				struct mod_model_palette *palette = &made->palettes[made->palette_count];

				if (!part_palette_make(palette, scratch, source->vertex_count))
				{
					*reason = "a part of this model of many nodes has vertices that name more nodes than a part is drawn with";
					free(uncompressed);
					return FALSE;
				}
				palette->vertex_buffer = &part->vertex_buffer;
				made->palette_count++;
			}
			rasterizer_geometry_compress_vertices(
				_rasterizer_vertex_type_model_uncompressed,
				source->vertex_count,
				vertices,
				source->vertex_count * vertex_size,
				scratch,
				source->vertex_count * uncompressed_vertex_size);
			for (strip_index = 0; strip_index < source->strip_index_count; strip_index++)
			{
				strips[strip_index] = (word)mods_read_be16(file->bytes + source->strip + 2 * strip_index);
			}
			made->part_count = first + part_index + 1;
			*reason = "the renderer cannot make its buffers";
			if (!rasterizer_vertex_buffer_new(&part->vertex_buffer, _rasterizer_vertex_type_model_compressed,
					source->vertex_count, vertices, source->vertex_count * vertex_size) ||
				!rasterizer_triangle_buffer_new(&part->triangle_buffer, _triangle_buffer_type_precompiled_strip,
					source->strip_index_count - 2, strips))
			{
				free(uncompressed);
				return FALSE;
			}
			vertices += source->vertex_count;
			strips += source->strip_index_count;
			scratch += source->vertex_count;
		}
		first += count;
	}
	made->model.geometries.count = file->geometry_count;
	made->model.geometries.address = made->geometries;
	made->model.geometries.definition = NULL;
	free(uncompressed);

	return TRUE;
}

static struct mod_model *mod_model_new(
	long tag_index,
	long file_index,
	struct model const *map_model,
	char const **reason)
{
	struct mod_model *made;
	struct model_file file;
	struct model_vertex_uncompressed *scratch = NULL;
	byte *bytes;
	unsigned long size = 0;
	long part_room;
	long index;

	*reason = "out of memory";
	bytes = mods_tag_file_read(file_index, &size, reason);
	if (!bytes)
	{
		return NULL;
	}
	csmemset(&file, 0, sizeof(file));
	file.bytes = bytes;
	file.size = size;
	file.gbxmodel = mods_read_be32(bytes + MOD_TAG_FILE_GROUP_OFFSET) == GBXMODEL_GROUP_TAG;
	file.part_size = file.gbxmodel ? GBXMODEL_PART_SIZE : PART_SIZE;
	made = malloc(sizeof(*made));
	if (made)
	{
		csmemset(made, 0, sizeof(*made));
		made->tag_index = tag_index;
		made->file = file_index;
		made->path = malloc(strlen(port_mods_file_path(file_index)) + 1);
	}
	*reason = "out of memory";
	if (!made || !made->path || !port_mods_file_stamp(file_index, &made->file_size, made->stamp))
	{
		goto refused;
	}
	strcpy(made->path, port_mods_file_path(file_index));
	made->kept_bytes = sizeof(*made) + strlen(made->path) + 1;

	*reason = "it is not a model tag file of the Halo Editing Kit's version";
	if (size < MOD_TAG_FILE_HEADER_SIZE + MODEL_SIZE ||
		!(file.gbxmodel ? mods_tag_file_header_valid(bytes, GBXMODEL_GROUP_TAG, GBXMODEL_TAG_VERSION) :
			mods_tag_file_header_valid(bytes, MODELS_GROUP_TAG, MODELS_GROUP_VERSION)))
	{
		goto refused;
	}
	part_room = model_file_part_count(&file);
	*reason = "a count of its blocks is past what the tool allows";
	if (part_room == NONE)
	{
		goto refused;
	}
	*reason = "out of memory";
	file.parts = malloc((size_t)part_room * sizeof(*file.parts) + 1);
	scratch = malloc((size_t)MAXIMUM_VERTICES_PER_MODEL_GEOMETRY_PART * sizeof(*scratch));
	if (!file.parts || !scratch || !model_file_walk(&file, reason))
	{
		goto refused;
	}

	/* what the machines agree on: the map's */
	*reason = "its nodes are not the map's (their names, hierarchy and default positions must be)";
	if (!nodes_match(&file, map_model))
	{
		goto refused;
	}
	*reason = "its regions and permutations are not the map's, or a permutation draws a geometry it has not got";
	if (!regions_match(&file, map_model))
	{
		goto refused;
	}
	if (!markers_match(&file, map_model, reason))
	{
		goto refused;
	}
	if (!parts_check(&file, scratch, reason))
	{
		goto refused;
	}

	/* what is drawn: the file's */
	made->model = *map_model;
	made->model.flags &= ~FLAG(MODEL_PARTS_HAVE_LOCAL_NODES_BIT);
	/* (a tag file has its detail levels' cutoffs from super high to super
	low, a map from super low to super high: the tool turns them round) */
	for (index = 0; index < 5; index++)
	{
		made->model.detail_cutoff_pixels[index] = mods_read_real(bytes + MOD_TAG_FILE_HEADER_SIZE +
			MODEL_CUTOFFS_OFFSET + 4 * (4 - index));
	}
	/* (a scale of 0 is the tool's default, 1) */
	made->model.base_map_scale.i = mods_read_real(bytes + MOD_TAG_FILE_HEADER_SIZE + MODEL_BASE_MAP_SCALE_OFFSET);
	made->model.base_map_scale.j = mods_read_real(bytes + MOD_TAG_FILE_HEADER_SIZE + MODEL_BASE_MAP_SCALE_OFFSET + 4);
	if (made->model.base_map_scale.i == 0.f)
		made->model.base_map_scale.i = 1.f;
	if (made->model.base_map_scale.j == 0.f)
		made->model.base_map_scale.j = 1.f;
	*reason = "a detail level's cutoff or the base map's scale is not a number";
	if (!mods_finite_real(made->model.detail_cutoff_pixels[0]) || !mods_finite_real(made->model.detail_cutoff_pixels[1]) ||
		!mods_finite_real(made->model.detail_cutoff_pixels[2]) || !mods_finite_real(made->model.detail_cutoff_pixels[3]) ||
		!mods_finite_real(made->model.detail_cutoff_pixels[4]) || !mods_finite_real(made->model.base_map_scale.i) ||
		!mods_finite_real(made->model.base_map_scale.j))
	{
		goto refused;
	}
	*reason = "out of memory";
	if (!regions_make(made, &file, map_model) || !shaders_make(made, &file, reason) ||
		!geometries_make(made, &file, reason))
	{
		goto refused;
	}
	free(scratch);
	free(file.parts);
	free(bytes);

	return made;

refused:
	if (scratch)
		free(scratch);
	if (file.parts)
		free(file.parts);
	free(bytes);
	if (made)
		mod_model_free(made);

	return NULL;
}

/* the override of the model tag `tag_index` */
static struct mod_model_override *override_get(
	long tag_index)
{
	long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(tag_index);

	return absolute_index >= 0 && absolute_index < mod_models_globals.override_count ?
		&mod_models_globals.overrides[absolute_index] : NULL;
}

/* Makes the table of overrides, one for each of the map's tags up to its
last model tag; FALSE when it cannot be. */
static boolean overrides_new(
	void)
{
	struct tag_iterator iterator;
	long tag_index;
	long count = 0;

	if (mod_models_globals.overrides)
	{
		return TRUE;
	}
	tag_iterator_new(&iterator, MODELS_GROUP_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		count = MAX(count, DATUM_INDEX_TO_ABSOLUTE_INDEX(tag_index) + 1);
	}
	if (count <= 0 || !(mod_models_globals.overrides = malloc((size_t)count * sizeof(struct mod_model_override))))
	{
		return FALSE;
	}
	memset(mod_models_globals.overrides, 0, (size_t)count * sizeof(struct mod_model_override));
	mod_models_globals.override_count = count;

	return TRUE;
}

/* Gives the map's model tag `tag_index` its own definition back. */
static void model_unplug(
	long tag_index,
	struct mod_model_override *override)
{
	memcpy(model_definition_get(tag_index), &override->map_model, sizeof(override->map_model));
	override->model = NULL;

	return;
}

/* Draws the model made `made` for the map's model tag `tag_index`. */
static void model_plug(
	long tag_index,
	struct mod_model_override *override,
	struct mod_model *made)
{
	struct model *definition = model_definition_get(tag_index);

	memcpy(&override->map_model, definition, sizeof(*definition));
	memcpy(definition, &made->model, sizeof(*definition));
	override->model = made;

	return;
}

/* a model made before for the tag `tag_index` from the file at `path` as
it is now (`size` bytes, modified at `stamp`), played or not, or NULL */
static struct mod_model *model_kept(
	long tag_index,
	char const *path,
	unsigned long size,
	unsigned long const stamp[2])
{
	struct mod_model *made;

	for (made = mod_models_globals.models; made; made = made->next)
	{
		if (made->tag_index == tag_index && made->file_size == size && made->stamp[0] == stamp[0] &&
			made->stamp[1] == stamp[1] && !strcmp(made->path, path))
		{
			return made;
		}
	}

	return NULL;
}

/* a matrix as the vertex shader's node constants have it (rasterizer_xbox.c's
node_matrix_constants): rows of x, y, z and the translation */
static void rig_matrix_rows(
	real_matrix4x3 const *matrix,
	float rows[12])
{
	real scale = matrix->scale;

	rows[0] = scale * matrix->forward.i;
	rows[1] = scale * matrix->left.i;
	rows[2] = scale * matrix->up.i;
	rows[3] = matrix->position.x;
	rows[4] = scale * matrix->forward.j;
	rows[5] = scale * matrix->left.j;
	rows[6] = scale * matrix->up.j;
	rows[7] = matrix->position.y;
	rows[8] = scale * matrix->forward.k;
	rows[9] = scale * matrix->left.k;
	rows[10] = scale * matrix->up.k;
	rows[11] = matrix->position.z;

	return;
}

/* The rig of the model made `made` read from its file `file` (NULL with
*reason if it fails a check), against the map's nodes. */
static struct mod_rig *model_rig_read(
	struct mod_model const *made,
	long file,
	unsigned long size,
	char *reason,
	unsigned long reason_size)
{
	struct mod_rig_node nodes[MOD_RIG_NODES_MAXIMUM];
	struct mod_rig *rig = NULL;
	enum mod_rig_status status;
	char *text;
	short node_count = (short)MIN(made->model.nodes.count, MOD_RIG_NODES_MAXIMUM);
	short node_index;

	csstrncpy(reason, "it cannot be read", reason_size);
	if (size > MOD_RIG_FILE_MAXIMUM_SIZE)
	{
		csstrncpy(reason, "it is larger than a rig may be (1 MB)", reason_size);
		return NULL;
	}
	text = malloc(size + 1);
	if (!text || !port_mods_file_read(file, 0, text, size))
	{
		if (text)
			free(text);
		return NULL;
	}
	for (node_index = 0; node_index < node_count; node_index++)
	{
		struct model_node const *node = TAG_BLOCK_GET_ELEMENT(&made->model.nodes, node_index, struct model_node);
		real_matrix4x3 bind;

		/* (a node's frame in the model's bind pose: its default inverse's
		inverse, as the game skins with it) */
		matrix4x3_inverse(&node->runtime_default_inverse_matrix, &bind);
		nodes[node_index].name = node->name;
		nodes[node_index].parent = VALID_INDEX(node->parent_node_index, node_index) ? node->parent_node_index : -1;
		rig_matrix_rows(&bind, nodes[node_index].bind);
	}
	rig = mod_rig_new(nodes, node_count, text, size, &status, reason, reason_size);
	free(text);

	return rig;
}

/* The rig of the model made `made` brought up to date with its file beside
it (of the same mod), or let go if it has none; *refused is TRUE if a file
it has was left out. */
static void model_rig_update(
	struct mod_model *made,
	boolean *refused)
{
	long file = mods_tag_file_find(made->tag_index, RIG_FILE_EXTENSION);
	unsigned long size = 0;
	unsigned long stamp[2] = {0, 0};
	char reason[256];

	*refused = FALSE;
	if (file != NONE && strcmp(port_mods_file_mod(file), port_mods_file_mod(made->file)))
		file = NONE;
	if (file != NONE && !port_mods_file_stamp(file, &size, stamp))
		file = NONE;
	/* (the rig read before, from the file as it is) */
	if (file != NONE && made->rig_path && made->rig_size == size && made->rig_stamp[0] == stamp[0] &&
		made->rig_stamp[1] == stamp[1] && !strcmp(made->rig_path, port_mods_file_path(file)))
	{
		/* (still left out, if it was) */
		*refused = made->rig == NULL;
		return;
	}
	if (made->rig)
		mod_rig_delete(made->rig);
	if (made->rig_path)
		free(made->rig_path);
	made->rig = NULL;
	made->rig_path = NULL;
	mods_memory_give(made->rig_bytes);
	made->rig_bytes = 0;
	/* (its objects' springs start again; others' keep theirs) */
	if (mod_models_globals.rig_states)
		mod_rig_states_forget(mod_models_globals.rig_states, (unsigned long)made->tag_index);
	if (file == NONE)
		return;
	made->rig_path = malloc(strlen(port_mods_file_path(file)) + 1);
	if (!made->rig_path)
		return;
	strcpy(made->rig_path, port_mods_file_path(file));
	made->rig_size = size;
	made->rig_stamp[0] = stamp[0];
	made->rig_stamp[1] = stamp[1];
	made->rig = model_rig_read(made, file, size, reason, sizeof(reason));
	if (made->rig && !mods_memory_take(mod_rig_size(made->rig)))
	{
		csstrncpy(reason, "the mods' tags already hold too much memory", sizeof(reason));
		mod_rig_delete(made->rig);
		made->rig = NULL;
	}
	made->rig_bytes = made->rig ? mod_rig_size(made->rig) : 0;
	if (!made->rig)
	{
		error(_error_silent, "mods: %s left out: %s", made->rig_path, reason);
		console_warning("mods: the rig of %s of %s left out (the model plays without it): %s",
			tag_get_name(made->tag_index), port_mods_file_mod(file), reason);
		*refused = TRUE;
	}

	return;
}

/* The renderer's copies of the parts' joints of the model made `made`'s
skin let go (a PART of none for each sent while the renderer keeps them),
and what was sent forgotten, as the skin goes; the draws that follow no
longer of its parts. */
static void model_skin_forget(
	struct mod_model *made)
{
	long index;

	if (made->skin_sent && made->skin && made->skin_sent_serial == xgpu_backend_sent_serial())
	{
		for (index = 0; index < made->part_count; index++)
		{
			long count;
			struct mod_skin_vertex const *joints = mod_skin_part(made->skin, index, &count);

			if (made->skin_sent[index] && joints)
				xgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_PART, (unsigned long)joints, NULL, 0, -1, 0);
		}
	}
	if (made->skin_sent)
		free(made->skin_sent);
	made->skin_sent = NULL;
	if (mod_models_globals.rig_model == made)
	{
		mod_models_globals.rig_model = NULL;
		mod_models_globals.rig_part_sent = 0;
	}
	/* (and this frame's palettes no longer of it) */
	for (index = 0; index < mod_models_globals.rig_palette_count; index++)
	{
		if (mod_models_globals.rig_palettes[index].model == made)
			mod_models_globals.rig_palettes[index].model = NULL;
	}

	return;
}

/* The skin of the model made `made` brought up to date with its file beside
it (of the same mod, <model>.skin), or let go if it has none or the model
has no rig; *refused is TRUE if a file it has was left out. */
static void model_skin_update(
	struct mod_model *made,
	boolean *refused)
{
	long file = mods_tag_file_find(made->tag_index, MOD_SKIN_FILE_EXTENSION);
	unsigned long size = 0;
	unsigned long stamp[2] = {0, 0};
	char const *reason = "it cannot be read";
	long *counts;
	unsigned char *bytes;
	short bones = made->rig ? mod_rig_bone_count(made->rig) : 0;
	long index;

	*refused = FALSE;
	if (file != NONE && strcmp(port_mods_file_mod(file), port_mods_file_mod(made->file)))
		file = NONE;
	if (file != NONE && !port_mods_file_stamp(file, &size, stamp))
		file = NONE;
	/* (read before, from the file as it is, for the rig as it is) */
	if (file != NONE && made->skin_path && made->skin_size == size && made->skin_stamp[0] == stamp[0] &&
		made->skin_stamp[1] == stamp[1] && !strcmp(made->skin_path, port_mods_file_path(file)) &&
		made->skin_bones == bones)
	{
		*refused = made->skin == NULL;
		return;
	}
	model_skin_forget(made);
	if (made->skin)
		mod_skin_delete(made->skin);
	if (made->skin_path)
		free(made->skin_path);
	made->skin = NULL;
	made->skin_path = NULL;
	mods_memory_give(made->skin_bytes);
	made->skin_bytes = 0;
	if (file == NONE)
		return;
	made->skin_path = malloc(strlen(port_mods_file_path(file)) + 1);
	if (!made->skin_path)
		return;
	strcpy(made->skin_path, port_mods_file_path(file));
	made->skin_size = size;
	made->skin_stamp[0] = stamp[0];
	made->skin_stamp[1] = stamp[1];
	made->skin_bones = bones;
	counts = malloc((size_t)made->part_count * sizeof(*counts) + 1);
	bytes = size <= MOD_SKIN_FILE_MAXIMUM_SIZE ? malloc(size + 1) : NULL;
	if (!made->rig)
	{
		reason = "the model has no rig";
	}
	else if (size > MOD_SKIN_FILE_MAXIMUM_SIZE)
	{
		reason = "it is larger than a skin may be (64 MB)";
	}
	else if (counts && bytes && port_mods_file_read(file, 0, bytes, size))
	{
		for (index = 0; index < made->part_count; index++)
			counts[index] = made->parts[index].vertex_buffer.count;
		made->skin = mod_skin_new(bytes, size, counts, made->part_count, bones, &reason);
		if (made->skin && !mods_memory_take((unsigned long)mod_skin_size(made->skin)))
		{
			reason = "the mods' tags already hold too much memory";
			mod_skin_delete(made->skin);
			made->skin = NULL;
		}
		made->skin_bytes = made->skin ? (unsigned long)mod_skin_size(made->skin) : 0;
	}
	if (counts)
		free(counts);
	if (bytes)
		free(bytes);
	if (!made->skin)
	{
		error(_error_silent, "mods: %s left out: %s", made->skin_path, reason);
		console_warning("mods: the skin of %s of %s left out (the model is skinned to its nodes): %s",
			tag_get_name(made->tag_index), port_mods_file_mod(file), reason);
		*refused = TRUE;
	}

	return;
}

/* ---------- public code */

long mod_models_update(
	boolean remove_all,
	boolean at_load)
{
	struct tag_iterator iterator;
	long tag_index;
	long loaded_count = 0;
	long removed_count = 0;
	long refused_count = 0;
	long played_count = 0;
	long rig_count = 0;
	long rig_refused_count = 0;
	long skin_count = 0;
	long skin_refused_count = 0;
	boolean changed = FALSE;
	long index;

	if (!mods_map_loaded() || !overrides_new())
	{
		return 0;
	}

	tag_iterator_new(&iterator, MODELS_GROUP_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		struct mod_model_override *override = override_get(tag_index);
		struct model *definition = model_definition_get(tag_index);
		struct mod_model *made = NULL;
		long file = NONE;
		char const *reason = NULL;

		if (!override || !definition)
		{
			continue;
		}
		/* (of a .gbxmodel and a .model, the file of the mod loaded later;
		of one mod's two, the .gbxmodel) */
		if (!remove_all)
		{
			long xbox_file = mods_tag_file_find(tag_index, MODEL_FILE_EXTENSION);

			file = mods_tag_file_find(tag_index, GBXMODEL_FILE_EXTENSION);
			if (file == NONE || (xbox_file != NONE && port_mods_file_order(xbox_file) > port_mods_file_order(file)))
				file = xbox_file;
		}
		if (file != NONE)
		{
			unsigned long size;
			unsigned long stamp[2];

			/* (one made before from the file as it is: only where it is in the
			mods' files changes) */
			if (port_mods_file_stamp(file, &size, stamp))
				made = model_kept(tag_index, port_mods_file_path(file), size, stamp);
			if (made)
				made->file = file;
			if (made && made == override->model)
			{
				boolean rig_refused;

				model_rig_update(made, &rig_refused);
				rig_refused_count += rig_refused;
				model_skin_update(made, &rig_refused);
				skin_refused_count += rig_refused;
				continue;
			}
		}
		if (file != NONE && !made)
		{
			made = mod_model_new(tag_index, file, override->model ? &override->map_model : definition, &reason);
			if (made && !mods_memory_take(made->kept_bytes))
			{
				reason = "the mods' tags already hold too much memory";
				mod_model_free(made);
				made = NULL;
			}
			/* (one that changed and now fails a check leaves what was played
			before, as the other groups' files do) */
			if (!made)
			{
				error(_error_silent, "mods: %s left out: %s", port_mods_file_path(file), reason);
				console_warning("mods: the model %s of %s left out: %s", tag_get_name(tag_index), port_mods_file_mod(file),
					reason);
				refused_count++;
				continue;
			}
			else
			{
				made->next = mod_models_globals.models;
				mod_models_globals.models = made;
				loaded_count++;
			}
		}
		if (!made && !override->model)
		{
			continue;
		}
		if (override->model)
		{
			model_unplug(tag_index, override);
			if (!made)
				removed_count++;
		}
		if (made)
		{
			boolean rig_refused;

			model_plug(tag_index, override, made);
			model_rig_update(made, &rig_refused);
			rig_refused_count += rig_refused;
			model_skin_update(made, &rig_refused);
			skin_refused_count += rig_refused;
		}
		changed = TRUE;
	}
	for (index = 0; index < mod_models_globals.override_count; index++)
	{
		if (mod_models_globals.overrides[index].model)
		{
			played_count++;
			rig_count += mod_models_globals.overrides[index].model->rig != NULL;
			skin_count += mod_models_globals.overrides[index].model->skin != NULL;
		}
	}
	/* (a map's are linked as its render starts: render_initialize_for_new_map;
	a model whose parts are already linked is left as it is) */
	if (changed && !at_load)
	{
		models_fix_transparent_part_links();
	}
	if (!at_load || loaded_count || refused_count)
	{
		error(_error_silent, "mods: %ld models from their files (%ld new), %ld given back, %ld left out",
			played_count, loaded_count, removed_count, refused_count);
		if (!at_load && mods_say())
		{
			console_printf(FALSE, "mods: %ld models from their files (%ld new), %ld given back, %ld left out",
				played_count, loaded_count, removed_count, refused_count);
		}
	}
	if (rig_count || rig_refused_count)
	{
		error(_error_silent, "mods: %ld of the models with their rigs, %ld rigs left out", rig_count,
			rig_refused_count);
	}
	if (skin_count || skin_refused_count)
	{
		error(_error_silent, "mods: %ld of the models with their skins, %ld skins left out", skin_count,
			skin_refused_count);
	}

	return played_count;
}

/* (before the tags go: the map's models get their own definitions back,
unless they are gone already, and every model made lets go of its
buffers) */
void mod_models_tags_unloaded(
	boolean give_back)
{
	struct mod_model *made = mod_models_globals.models;
	long index;

	for (index = 0; give_back && index < mod_models_globals.override_count; index++)
	{
		struct mod_model_override *override = &mod_models_globals.overrides[index];

		if (override->model)
			model_unplug(override->model->tag_index, override);
	}
	while (made)
	{
		struct mod_model *next = made->next;

		mod_model_free(made);
		made = next;
	}
	if (mod_models_globals.overrides)
		free(mod_models_globals.overrides);
	mod_rig_states_delete(mod_models_globals.rig_states);
	for (index = 0; index < mod_models_globals.rig_palette_capacity; index++)
	{
		free(mod_models_globals.rig_palettes[index].matrices);
	}
	free(mod_models_globals.rig_palettes);
	for (index = 0; index < mod_models_globals.rig_motion_count; index++)
	{
		free(mod_models_globals.rig_motions[index].current);
		free(mod_models_globals.rig_motions[index].previous);
	}
	free(mod_models_globals.rig_motions);
	memset(&mod_models_globals, 0, sizeof(mod_models_globals));

	return;
}

short mod_models_part_palette(
	struct vertex_buffer const *vertex_buffer,
	byte const **nodes)
{
	struct mod_model *made;

	for (made = mod_models_globals.models; made; made = made->next)
	{
		long index;

		for (index = 0; index < made->palette_count; index++)
		{
			if (made->palettes[index].vertex_buffer == vertex_buffer)
			{
				*nodes = made->palettes[index].nodes;
				return made->palettes[index].node_count;
			}
		}
	}

	return 0;
}

/* a model's nodes' skin matrices (rows, as the vertex shader's node
constants) for its object's own pose as the game has it this frame (between
the ticks), or FALSE if the object is not one of this model */
static boolean rig_object_pose(
	struct mod_model const *made,
	long model_index,
	long object_index,
	short node_count,
	float (*rows)[12])
{
	struct object_datum *object = object_try_and_get(object_index);
	struct object_definition *definition;
	real_matrix4x3 const *node_matrices;
	short node_index;

	if (!object)
		return FALSE;
	definition = object_definition_get(object->definition_index);
	if (!definition || definition->object.model.index != model_index ||
		object->object.node_matrices.size < node_count * (long)sizeof(real_matrix4x3))
	{
		return FALSE;
	}
	node_matrices = object_get_node_matrices(object_index);
	for (node_index = 0; node_index < node_count; node_index++)
	{
		struct model_node const *node = TAG_BLOCK_GET_ELEMENT(&made->model.nodes, node_index, struct model_node);
		real_matrix4x3 skin;

		matrix4x3_multiply(&node_matrices[node_index], &node->runtime_default_inverse_matrix, &skin);
		rig_matrix_rows(&skin, rows[node_index]);
	}

	return TRUE;
}

/* a new palette of this frame for the draw of the skin matrices `key`, of
`bone_count` bones (the last frame's forgotten first); NULL if memory is
out */
static struct rig_palette *rig_palette_new(
	void const *key,
	short bone_count)
{
	struct rig_palette *entry;

	if (mod_models_globals.rig_palette_frame != render.frame_index)
	{
		mod_models_globals.rig_palette_frame = render.frame_index;
		mod_models_globals.rig_palette_count = 0;
	}
	if (mod_models_globals.rig_palette_count == mod_models_globals.rig_palette_capacity)
	{
		long capacity = mod_models_globals.rig_palette_capacity ? mod_models_globals.rig_palette_capacity * 2 : 16;
		struct rig_palette *palettes = realloc(mod_models_globals.rig_palettes, (size_t)capacity * sizeof(*palettes));

		if (!palettes)
			return NULL;
		csmemset(palettes + mod_models_globals.rig_palette_capacity, 0,
			(size_t)(capacity - mod_models_globals.rig_palette_capacity) * sizeof(*palettes));
		mod_models_globals.rig_palettes = palettes;
		mod_models_globals.rig_palette_capacity = capacity;
	}
	entry = &mod_models_globals.rig_palettes[mod_models_globals.rig_palette_count];
	if (entry->capacity < bone_count)
	{
		float (*matrices)[12] = realloc(entry->matrices, (size_t)bone_count * sizeof(*matrices));

		if (!matrices)
			return NULL;
		entry->matrices = matrices;
		entry->capacity = bone_count;
	}
	entry->key = key;
	entry->bone_count = bone_count;
	entry->copy = RIG_COPY_NONE;
	entry->model = NULL;
	entry->object_key = 0;
	mod_models_globals.rig_palette_count++;

	return entry;
}

/* this frame's palette found by the skin matrices `key`, NULL if none */
static struct rig_palette *rig_palette_find(
	void const *key)
{
	long index;

	if (!key || !mod_models_globals.rig_palette_count || mod_models_globals.rig_palette_frame != render.frame_index)
		return NULL;
	/* (the latest first: a key of the stack's is the latest draw's) */
	for (index = mod_models_globals.rig_palette_count - 1; index >= 0; index--)
	{
		if (mod_models_globals.rig_palettes[index].key == key)
			return &mod_models_globals.rig_palettes[index];
	}

	return NULL;
}

short mod_models_rig_pose(
	long model_index,
	real_matrix4x3 const *skin_matrices,
	short node_count,
	long object_index,
	real const *function_values)
{
	struct mod_model_override *override = override_get(model_index);
	struct mod_rig *rig;
	struct mod_rig_instance instance;
	float nodes[MOD_RIG_NODES_MAXIMUM][12];
	double ticks;
	short node_index;
	struct rig_palette *palette;
	unsigned long long object_key;

	/* (a rig without a skin: no draw is skinned by its bones) */
	if (!override || !override->model || !override->model->rig || !override->model->skin || !skin_matrices)
	{
		return 0;
	}
	rig = override->model->rig;
	node_count = (short)MIN(node_count, MOD_RIG_NODES_MAXIMUM);
	csmemset(&instance, 0, sizeof(instance));
	/* (its object's and model's, as its springs' state and its motion are
	kept) */
	object_key = ((unsigned long long)(unsigned long)object_index << 32) |
		((unsigned long long)(unsigned long)model_index & 0xffffffffULL);
	/* the time of the frame drawn, between the ticks (render_interpolation.c) */
	ticks = (double)game_time_get() - (double)render_interpolation_ticks_behind();
	instance.game_seconds = ticks > 0.0 ? ticks / TICKS_PER_SECOND : 0.0;
	instance.node_count = node_count;
	instance.node_matrices = (float const (*)[12])nodes;
	for (node_index = 0; node_index < 4; node_index++)
	{
		instance.functions[node_index] = function_values ? function_values[node_index] : 0.f;
	}
	instance.camera[0] = render.camera.position.x;
	instance.camera[1] = render.camera.position.y;
	instance.camera[2] = render.camera.position.z;
	/* an object's springs: stepped once a frame (mod_rig_step does nothing
	more for its other draws) from the object's own pose, or if the model
	is not its object's (a first-person model) from the pose of its first
	draw */
	if (mod_rig_spring_count(rig) && object_index != NONE &&
		(mod_models_globals.rig_states || (mod_models_globals.rig_states = mod_rig_states_new())))
	{
		/* (each instance's springs are forgotten once it is not drawn: once a
		frame) */
		if (instance.game_seconds != mod_models_globals.rig_states_aged)
		{
			mod_rig_states_age(mod_models_globals.rig_states, instance.game_seconds);
			mod_models_globals.rig_states_aged = instance.game_seconds;
		}
		instance.key = object_key;
		if (!rig_object_pose(override->model, model_index, object_index, node_count, nodes))
		{
			for (node_index = 0; node_index < node_count; node_index++)
			{
				rig_matrix_rows(&skin_matrices[node_index], nodes[node_index]);
			}
		}
		mod_rig_step(rig, mod_models_globals.rig_states, &instance, NULL, NULL);
	}
	/* the draw's own pose (the legs alone, a mirror's, a shadow's), its
	springs as the step left them, into this frame's palette of the draw */
	palette = rig_palette_new(skin_matrices, mod_rig_bone_count(rig));
	if (!palette)
	{
		return 0;
	}
	palette->model = override->model;
	palette->object_key = object_index != NONE ? object_key : 0;
	for (node_index = 0; node_index < node_count; node_index++)
	{
		rig_matrix_rows(&skin_matrices[node_index], nodes[node_index]);
	}
	if (mod_rig_evaluate(rig, mod_models_globals.rig_states, &instance, palette->matrices, NULL) != MOD_RIG_OK)
	{
		palette->key = NULL;
		return 0;
	}

	return mod_rig_bone_count(rig);
}

void mod_models_game_state_rewritten(
	void)
{
	/* (a checkpoint's revert or a game loaded: every object's springs start
	again) */
	if (mod_models_globals.rig_states)
	{
		mod_rig_states_clear(mod_models_globals.rig_states);
	}
	/* (and their palettes of the frame before: none) */
	mod_models_globals.rig_motion_count = 0;

	return;
}

struct mod_skin_vertex const *mod_models_part_skin(
	struct vertex_buffer const *vertex_buffer,
	long *count)
{
	struct mod_model *made;

	for (made = mod_models_globals.models; made; made = made->next)
	{
		long index;

		if (!made->skin || !made->rig)
			continue;
		for (index = 0; index < made->part_count; index++)
		{
			if (&made->parts[index].vertex_buffer == vertex_buffer)
				return mod_skin_part(made->skin, index, count);
		}
	}

	return NULL;
}

void mod_models_rig_drawn(
	void const *skin_matrices)
{
	struct rig_palette *entry;

	while ((entry = rig_palette_find(skin_matrices)) != NULL)
	{
		entry->key = NULL;
	}

	return;
}

void mod_models_rig_copied(
	void const *skin_matrices,
	void const *copy,
	boolean for_window)
{
	struct rig_palette *entry;
	struct rig_palette *copied;
	float (*matrices)[12];
	short bone_count;
	struct mod_model *model;

	/* (the pool's memory is used again within a frame: whatever was copied
	there before, of a draw with a rig or not, is not this draw's) */
	mod_models_rig_drawn(copy);
	entry = rig_palette_find(skin_matrices);
	if (!entry || !copy)
	{
		return;
	}
	/* (the entries may move as another is made; their matrices do not) */
	matrices = entry->matrices;
	bone_count = entry->bone_count;
	model = entry->model;
	copied = rig_palette_new(copy, bone_count);
	if (copied)
	{
		copied->model = model;
		csmemcpy(copied->matrices, matrices, (size_t)bone_count * sizeof(*matrices));
		copied->copy = for_window ? RIG_COPY_WINDOW : RIG_COPY_QUEUED;
	}

	return;
}

short mod_models_rig_palette(
	void const *skin_matrices,
	float const (**palette)[12])
{
	struct rig_palette *entry;

	if (!mod_models_globals.rig_palette_count || !(entry = rig_palette_find(skin_matrices)))
	{
		return 0;
	}
	*palette = (float const (*)[12])entry->matrices;

	return entry->bone_count;
}

void mod_models_rig_pool_released(
	boolean window_too)
{
	long index;

	if (mod_models_globals.rig_palette_frame != render.frame_index)
	{
		return;
	}
	for (index = 0; index < mod_models_globals.rig_palette_count; index++)
	{
		struct rig_palette *entry = &mod_models_globals.rig_palettes[index];

		if (entry->copy == RIG_COPY_QUEUED || (window_too && entry->copy == RIG_COPY_WINDOW))
			entry->key = NULL;
	}

	return;
}

/* the palette of the frame before of the draw of the skin matrices `key`,
whose palette is `entry`, for its motion (*previous): where they are its
object's drawn now whose motion is kept, of a frame before, and the
object's palette was of as many bones then; FALSE for any other draw (it
moves with the camera alone). Its object's palette of this frame is kept for the
next, the first of its draws whose motion is kept (another window's, or
the pre-pass's, have the same pose). */
static boolean rig_motion_previous(
	struct rig_palette const *entry,
	void const *key,
	float const (**previous)[12])
{
	struct rig_motion *motion = NULL;
	boolean history;
	long index;

	if (!entry->object_key || !motion_vectors_skinning_drawn((real_matrix4x3 const *)key, &history))
	{
		return FALSE;
	}
	for (index = 0; index < mod_models_globals.rig_motion_count && !motion; index++)
	{
		if (mod_models_globals.rig_motions[index].key == entry->object_key)
			motion = &mod_models_globals.rig_motions[index];
	}
	/* (another object's not drawn since the frame before: its place
	taken) */
	for (index = 0; index < mod_models_globals.rig_motion_count && !motion; index++)
	{
		if (mod_models_globals.rig_motions[index].frame + 1 < render.frame_index ||
			mod_models_globals.rig_motions[index].frame > render.frame_index)
		{
			motion = &mod_models_globals.rig_motions[index];
		}
	}
	if (!motion)
	{
		struct rig_motion *motions = realloc(mod_models_globals.rig_motions,
			(size_t)(mod_models_globals.rig_motion_count + 1) * sizeof(*motions));

		if (!motions)
			return FALSE;
		mod_models_globals.rig_motions = motions;
		motion = &motions[mod_models_globals.rig_motion_count++];
		csmemset(motion, 0, sizeof(*motion));
	}
	if (motion->key != entry->object_key || motion->frame != render.frame_index)
	{
		float (*swap)[12] = motion->previous;

		if (motion->capacity < entry->bone_count)
		{
			float (*current)[12] = realloc(motion->current, (size_t)entry->bone_count * sizeof(*current));
			float (*previous)[12] = current ? realloc(motion->previous, (size_t)entry->bone_count * sizeof(*previous)) :
				NULL;

			if (current)
				motion->current = current;
			if (previous)
				motion->previous = previous;
			if (!current || !previous)
			{
				motion->key = 0;
				return FALSE;
			}
			motion->capacity = entry->bone_count;
			swap = motion->previous;
		}
		motion->history = motion->key == entry->object_key && motion->frame + 1 == render.frame_index &&
			motion->bone_count == entry->bone_count;
		motion->previous = motion->current;
		motion->current = swap;
		csmemcpy(motion->current, entry->matrices, (size_t)entry->bone_count * sizeof(*entry->matrices));
		motion->key = entry->object_key;
		motion->frame = render.frame_index;
		motion->bone_count = entry->bone_count;
	}

	*previous = (float const (*)[12])motion->previous;

	return history && motion->history && motion->bone_count == entry->bone_count;
}

void mod_models_rig_skinning(
	void const *skin_matrices)
{
	struct rig_palette *entry = rig_palette_find(skin_matrices);

	if (entry && entry->model && xgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_PALETTE, 0, entry->matrices,
		(unsigned long)entry->bone_count, -1, 0))
	{
		float const (*previous)[12] = NULL;

		mod_models_globals.rig_palette_sent = TRUE;
		mod_models_globals.rig_model = entry->model;
		mod_models_globals.rig_part_sent = 0;
		/* (and the frame before's, for its motion: none, it moves with the
		camera alone) */
		if (rig_motion_previous(entry, skin_matrices, &previous))
		{
			xgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_PREVIOUS, 0, previous, (unsigned long)entry->bone_count, -1, 0);
		}
	}
	else if (mod_models_globals.rig_palette_sent)
	{
		/* (the draws that follow are not of a skinned model's) */
		xgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_PALETTE, 0, NULL, 0, -1, 0);
		mod_models_globals.rig_palette_sent = FALSE;
		mod_models_globals.rig_model = NULL;
		mod_models_globals.rig_part_sent = 0;
	}

	return;
}

void mod_models_rig_part(
	struct vertex_buffer const *vertex_buffer)
{
	struct mod_model *made = mod_models_globals.rig_model;
	struct mod_skin_vertex const *joints;
	unsigned long key = 0, offset = 0;
	unsigned long serial = xgpu_backend_sent_serial();
	long count = 0, segment = -1, index;

	if (!mod_models_globals.rig_palette_sent || !made || !made->skin)
	{
		return;
	}
	/* (what the renderer was sent forgotten: its stream begun again) */
	if (made->skin_sent && made->skin_sent_serial != serial)
		memset(made->skin_sent, 0, (size_t)made->part_count);
	/* (the part's joints, of the model whose palette was sent: none for
	another's part) */
	joints = mod_models_part_skin(vertex_buffer, &count);
	for (index = 0; joints && count && index < made->part_count; index++)
	{
		if (&made->parts[index].vertex_buffer != vertex_buffer)
			continue;
		/* (a part's joints sent once, and again once forgotten) */
		if (!made->skin_sent)
			made->skin_sent = calloc((size_t)made->part_count, 1);
		made->skin_sent_serial = serial;
		if (made->skin_sent && !made->skin_sent[index] &&
			xgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_PART, (unsigned long)joints, joints, (unsigned long)count, -1, 0))
			made->skin_sent[index] = TRUE;
		if (made->skin_sent && made->skin_sent[index])
			key = (unsigned long)joints;
		break;
	}
	if (key != mod_models_globals.rig_part_sent || serial != mod_models_globals.rig_sent_serial)
	{
		/* (its vertices' place in the mirror, where the renderer finds
		the draws of them: none if the mirror cannot hold them) */
		if (key && !d3d8_vertex_buffer_place(vertex_buffer->hardware_format,
			(unsigned long)count * sizeof(struct model_vertex_compressed), &segment, &offset))
		{
			segment = -1;
			offset = 0;
		}
		if (xgpu_backend_mod_skin(XGPU_STREAM_MOD_SKIN_DRAW, key, NULL, key ? (unsigned long)count : 0, segment,
			offset))
		{
			mod_models_globals.rig_part_sent = key;
			mod_models_globals.rig_sent_serial = serial;
		}
	}

	return;
}
