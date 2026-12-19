/*
MODEL_PART_PALETTE.C (the harness's)

A model part's vertices' nodes as the raster skins them
(port/linux/game/model_part_palette.c; test_model_part_palette.py): a part
of a model of many nodes names its nodes through its palette, which the
loaders keep by its vertex buffer (an MCC map's first, then a Custom
Edition map's or a mod's) and say nothing of in its flags, and a model of
fewer is not asked; and each reader of a part's posed vertices takes them
so: the ray-traced lighting's mesh (world_rt_game.c's model_part_add),
debug.rt_export's (rt_export.c's model_part_append), an object's drawn
surface (object_mesh.c's object_mesh_add_part), the loading screen's scene
(loading_scene.c's loading_scene_add_part, a vertex's first node) and a
transparent part's bounds against planar glass
(rasterizer_xbox_transparent_geometry.c's transparent_model_world_bounds).
site.inc names the reader under test (none: the helpers alone).
*/

#include "harness.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "site.inc"

#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#define PIN(value, low, high) ((value) < (low) ? (low) : (value) > (high) ? (high) : (value))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define valid_real(value) isfinite(value)
#define TAG_BLOCK_GET_ELEMENT(block, index, type) ((type *)(block)->address + (index))

typedef unsigned short word;
typedef unsigned char BYTE;
typedef struct { real x, y; } real_point2d;
typedef struct { short x, y; } point2d;
typedef struct { real scale; real_vector3d forward, left, up; real_point3d position; } real_matrix4x3;
struct tag_block { long count; void *address; void *definition; };
struct tag_reference { long group_tag; char *name; long name_length; long index; };

/* ---------- the loaders' palettes

custom_edition_part_palette (a Custom Edition map's, or a mod's) and
mcc_cache_part_palette (an MCC map's; with one loaded, it sets *nodes NULL
on a miss, as mcc_geometry_part_palette does) each keep one part's, by its
vertex buffer; each counts the times it is asked */

struct vertex_buffer;

static struct vertex_buffer const *custom_edition_buffer, *mcc_buffer;
static byte const *custom_edition_nodes, *mcc_nodes;
static short custom_edition_count, mcc_count;
static boolean mcc_loaded;
static int palettes_asked;

short custom_edition_part_palette(struct vertex_buffer const *vertex_buffer, byte const **nodes)
{
	palettes_asked++;
	if (vertex_buffer != custom_edition_buffer || !custom_edition_count)
		return 0;
	*nodes = custom_edition_nodes;
	return custom_edition_count;
}

short mcc_cache_part_palette(void const *buffer, byte const **nodes)
{
	palettes_asked++;
	if (!mcc_loaded)
		return 0;
	*nodes = NULL;
	if (buffer != mcc_buffer || !mcc_count)
		return 0;
	*nodes = mcc_nodes;
	return mcc_count;
}

/* the rasterizer's buffers and vertices, and the helpers */
#include "palette_world.inc"

/* a part of a model of 50 nodes drawn with nodes 44, 45 and 9 (its
palette), or on an MCC map with 46, 47 and 11; each palette between nodes
it does not hold (what an index of -1 or of the palette's count would
read); its centroid on node 7 */
static byte const palette_held[5] = {21, 44, 45, 9, 33};
static byte const palette_mcc_held[5] = {22, 46, 47, 11, 35};
static byte const *const kept_palette = palette_held + 1;
static byte const *const kept_palette_mcc = palette_mcc_held + 1;
#define PALETTE_COUNT 3
#define MODEL_NODES 50
#define CENTROID_NODE 7
/* (what a reader can hold: rt_export.c's and object_mesh.c's 64) */
#define READER_ROOM 64

/* ---------- the readers' fake world: one part of five vertices, one
triangle, its shader opaque, read through locks that hand the arrays */

typedef void IDirect3DVertexBuffer8;
typedef void IDirect3DIndexBuffer8;
#define D3DLOCK_READONLY 0
#define IDirect3DVertexBuffer8_Lock(buffer, offset, size, out, flags) (*(out) = (void *)(buffer), 0)
#define IDirect3DIndexBuffer8_Lock(buffer, offset, size, out, flags) (*(out) = (void *)(buffer), 0)
#define IDirect3DVertexBuffer8_Unlock(buffer) ((void)0)
#define IDirect3DIndexBuffer8_Unlock(buffer) ((void)0)

struct shader { struct { short type; } base; unsigned long flags; };
struct model { struct tag_block nodes; struct tag_block shaders; struct { real i, j; } base_map_scale; };

static struct shader fake_shader;
#define SHADER_DEFINITION_TAG 0x73686472
#define tag_index_is_group(index, group) TRUE
#define shader_definition_get(index) (&fake_shader)
#define shader_type_is_valid_for_model(type) TRUE
#define shader_type_is_transparent(type) FALSE

#define VERTICES 5
static struct model_vertex_uncompressed fake_vertices[VERTICES];
static struct model_vertex_compressed fake_compressed[VERTICES];
static boolean compressed;
static real named_weights[VERTICES];
static unsigned short fake_indices[3] = {0, 1, 2};
static struct model fake_model;
/* the model's nodes, the reader's (rt_export.c's: at most the frame's),
the part's centroid's */
static long model_nodes = MODEL_NODES, reader_nodes = MODEL_NODES;
static short centroid_node = CENTROID_NODE;

/* the vertices' nodes (of the part's palette, or the model's) and node0's
weights, as their buffer has them: a compressed vertex's nodes three times
their index, its weight of 32767 */
static void vertices_name(long const (*nodes)[2], real const *weights)
{
	int index;

	for (index = 0; index < VERTICES; index++)
	{
		named_weights[index] = weights[index];
		fake_vertices[index].position.x = (real)index;
		fake_vertices[index].nodes[0] = (short)nodes[index][0];
		fake_vertices[index].nodes[1] = (short)nodes[index][1];
		fake_vertices[index].node_weights[0] = weights[index];
		fake_vertices[index].node_weights[1] = 1.0f - weights[index];
		fake_compressed[index].position.x = (real)index;
		fake_compressed[index].nodes[0] = (byte)(nodes[index][0] * 3);
		fake_compressed[index].nodes[1] = (byte)(nodes[index][1] * 3);
		fake_compressed[index].node_weight = (short)(weights[index] * 32767.0f + 0.5f);
		named_weights[index] = compressed ? (real)fake_compressed[index].node_weight / 32767.0f : weights[index];
	}
}

static void unpacked(unsigned long compressed_vector, float out[3])
{
	out[0] = out[1] = out[2] = 0.0f;
}

#if defined(SITE_WORLD_RT)
/* world_rt_game.c's model_part_add */
struct world_rt_shader_model { struct { short type; } base; unsigned long flags; };
struct world_rt_shader_environment { struct { short type; } base; unsigned long flags; };
#define shader_cutout(shader, material) FALSE
#define additive_map(shader, material) FALSE
#define material_describe(shader_index, material) ((void)0)
#elif defined(SITE_RT_EXPORT)
/* rt_export.c's model_part_append */
#define material_index(shader) 0L
#elif defined(SITE_LOADING_SCENE)
/* loading_scene.c's loading_scene_add_part */
#define loading_scene_shader(builder, model, shader, part) TRUE
static real_vector3d uncompress_int32_to_real_vector3d(unsigned long vector)
{
	real_vector3d zero = {0.0f, 0.0f, 0.0f};

	return zero;
}
static void matrix4x3_transform_vector(real_matrix4x3 const *matrix, real_vector3d const *in, real_vector3d *out)
{
	*out = *in;
}
#elif defined(SITE_TRANSPARENT)
/* rasterizer_xbox_transparent_geometry.c's transparent_model_world_bounds:
a model's transparent group, its shader a model's transparent one */
#undef shader_type_is_transparent
#define shader_type_is_transparent(type) TRUE
#define shader_is_water_decal(shader) FALSE
#define _shader_type_transparent_water 7
#define _rasterizer_geometry_no_fog_bit 0
#define _rasterizer_geometry_atmospheric_fog_but_no_planar_fog_bit 1
#define _rasterizer_geometry_parts_define_local_nodes_bit 2
#define UNSIGNED_SHORT_MAX 0xFFFF
#define MAXIMUM_NODES_PER_MODEL 64
#define rasterizer_geometry_get_vertex_size(type) ((type) == _rasterizer_vertex_type_model_compressed ? \
	(long)sizeof(struct model_vertex_compressed) : (long)sizeof(struct model_vertex_uncompressed))
struct transparent_geometry_group
{
	struct shader const *shader;
	struct vertex_buffer const *vertex_buffer;
	real_matrix4x3 const *node_matrices;
	short node_matrix_count;
	short effect_type;
	boolean cortana_hack;
	long active_camouflage_transparent_source_object_index;
	unsigned long geometry_flags;
};
struct transparent_fake_part
{
	unsigned long flags;
	short shader_index;
	short centroid_primary_node_index;
	struct vertex_buffer vertex_buffer;
	struct triangle_buffer triangle_buffer;
};
struct transparent_fake_reference { struct tag_reference shader; };
#endif
#if defined(SITE_LOADING_SCENE) || defined(SITE_TRANSPARENT)
/* each node's matrix a move by (node, node squared, 0) */
static void matrix4x3_transform_point(real_matrix4x3 const *matrix, real_point3d const *in, real_point3d *out)
{
	out->x = in->x + matrix->position.x;
	out->y = in->y + matrix->position.y;
	out->z = in->z + matrix->position.z;
}
#endif

#include "under_test.inc"

#if defined(SITE_WORLD_RT)
typedef struct world_rt_model_part fake_part_type;
typedef struct world_rt_model_shader_reference fake_reference_type;
#define LOCAL_NODES_BIT _world_rt_model_part_local_nodes_bit
#elif defined(SITE_RT_EXPORT)
typedef struct rt_export_model_part fake_part_type;
typedef struct rt_export_model_shader_reference fake_reference_type;
#define LOCAL_NODES_BIT _rt_export_part_local_nodes_bit
#elif defined(SITE_OBJECT_MESH)
typedef struct object_mesh_model_geometry_part fake_part_type;
typedef struct object_mesh_model_shader_reference fake_reference_type;
#define LOCAL_NODES_BIT _object_mesh_part_local_nodes_bit
#elif defined(SITE_LOADING_SCENE)
typedef struct loading_scene_model_geometry_part fake_part_type;
typedef struct loading_scene_model_shader_reference fake_reference_type;
/* (its first node alone, its part's flag not asked) */
#define LOCAL_NODES_BIT 1
#define FIRST_NODE_ONLY
#define NO_CENTROID
#elif defined(SITE_TRANSPARENT)
typedef struct transparent_fake_part fake_part_type;
typedef struct transparent_fake_reference fake_reference_type;
/* (its part's flag not asked) */
#define LOCAL_NODES_BIT 1
#define NO_CENTROID
#endif

/* each node's skinning a move by (node, node squared, 0): the nodes back
from a vertex at x `index` moved to (x, y) with node0's weight `weight`
(NONE: no pair) */
static void nodes_back(int index, float x, float y, real weight, long nodes[2])
{
	long a, b;

	nodes[0] = nodes[1] = NONE;
	for (a = 0; a < READER_ROOM; a++)
	{
		for (b = 0; b < READER_ROOM; b++)
		{
			float at_x = (float)index + weight * (float)a + (1.0f - weight) * (float)b;
			float at_y = weight * (float)(a * a) + (1.0f - weight) * (float)(b * b);

			if (fabsf(x - at_x) < 1e-3f && fabsf(y - at_y) < 1e-2f)
			{
				nodes[0] = a;
				nodes[1] = b;
				return;
			}
		}
	}
}

#ifdef LOCAL_NODES_BIT
static fake_part_type fake_part;
static fake_reference_type fake_reference;

/* the part read by the reader: its vertices' nodes and node0's weights as
the model's (-1 a node the reader does not say) */
static void part_read(unsigned long flags, long (*nodes)[2], real *weights)
{
	int index;

	memset(&fake_part, 0, sizeof(fake_part));
	fake_part.flags = flags;
	fake_part.shader_index = 0;
	fake_part.centroid_primary_node_index = centroid_node;
	fake_part.vertex_buffer.type = compressed ? _rasterizer_vertex_type_model_compressed :
		_rasterizer_vertex_type_model_uncompressed;
	fake_part.vertex_buffer.count = VERTICES;
	fake_part.vertex_buffer.hardware_format = compressed ? (void *)fake_compressed : (void *)fake_vertices;
	fake_part.triangle_buffer.type = _triangle_buffer_type_triangles;
	fake_part.triangle_buffer.count = 1;
	fake_part.triangle_buffer.hardware_format = fake_indices;
	fake_reference.shader.index = 1;
	fake_model.nodes.count = model_nodes;
	fake_model.shaders.count = 1;
	fake_model.shaders.address = &fake_reference;
#if defined(SITE_WORLD_RT)
	{
		static struct world_rt_source_vertex vertices[8];
		static unsigned long triangles[8][3];
		static unsigned short triangle_materials[8];
		static struct world_rt_source_material materials[8];
		struct world_rt_source_mesh mesh;

		fake_shader.base.type = _world_rt_shader_type_model;
		fake_shader.flags = FLAG(_world_rt_shader_model_not_alpha_tested_bit);
		memset(&mesh, 0, sizeof(mesh));
		mesh.vertices = vertices;
		mesh.triangles = triangles;
		mesh.triangle_materials = triangle_materials;
		mesh.materials = materials;
		CHECK(model_part_add(&mesh, &fake_model, &fake_part, 0, WORLD_RT_SURFACES_OPAQUE, (short)reader_nodes, TRUE, 8,
			8, 8), "the part read");
		CHECK(mesh.vertex_count == VERTICES && mesh.triangle_count == 1, "its vertices and triangle: %ld, %ld",
			mesh.vertex_count, mesh.triangle_count);
		for (index = 0; index < VERTICES; index++)
		{
			nodes[index][0] = vertices[index].nodes[0];
			nodes[index][1] = vertices[index].nodes[1];
			weights[index] = vertices[index].weight;
		}
	}
#elif defined(SITE_RT_EXPORT)
	{
		/* each node's transform a move by (node, node squared, 0): a
		vertex's position says which nodes it was skinned by */
		static float skin[READER_ROOM][3][4];
		struct rt_export_mesh mesh;
		long node;

		for (node = 0; node < READER_ROOM; node++)
		{
			memset(skin[node], 0, sizeof(skin[node]));
			skin[node][0][0] = skin[node][1][1] = skin[node][2][2] = 1.0f;
			skin[node][0][3] = (float)node;
			skin[node][1][3] = (float)(node * node);
		}
		memset(&mesh, 0, sizeof(mesh));
		CHECK(model_part_append(&mesh, &fake_model, &fake_part, (float const (*)[3][4])skin, (short)reader_nodes) == 1,
			"its triangle");
		CHECK(mesh.vertex_count == VERTICES, "its vertices: %ld", mesh.vertex_count);
		for (index = 0; index < VERTICES; index++)
		{
			float const *out = mesh.vertices + index * RT_EXPORT_VERTEX_FLOATS;

			weights[index] = named_weights[index];
			nodes_back(index, out[0], out[1], named_weights[index], nodes[index]);
		}
		free(mesh.vertices);
		free(mesh.faces);
	}
#elif defined(SITE_OBJECT_MESH)
	{
		static struct object_mesh_vertex vertices[8];
		static unsigned short triangles[8][3];
		struct object_mesh mesh;

		fake_shader.base.type = 4;
		memset(&mesh, 0, sizeof(mesh));
		mesh.node_count = (short)reader_nodes;
		mesh.vertices = vertices;
		mesh.triangles = triangles;
		CHECK(object_mesh_add_part(&mesh, &fake_model, &fake_part), "the part read");
		CHECK(mesh.vertex_count == VERTICES && mesh.triangle_count == 1, "its vertices and triangle: %ld, %ld",
			mesh.vertex_count, mesh.triangle_count);
		for (index = 0; index < VERTICES; index++)
		{
			nodes[index][0] = vertices[index].nodes[0];
			nodes[index][1] = vertices[index].nodes[1];
			weights[index] = (real)vertices[index].weight / 32767.0f;
		}
	}
#elif defined(SITE_LOADING_SCENE)
	{
		static real_matrix4x3 matrices[READER_ROOM];
		static struct loading_scene_builder builder;
		struct loading_scene_vertex const *out;
		long node;

		for (node = 0; node < READER_ROOM; node++)
		{
			memset(&matrices[node], 0, sizeof(matrices[node]));
			matrices[node].scale = 1.0f;
			matrices[node].position.x = (real)node;
			matrices[node].position.y = (real)(node * node);
		}
		free(builder.data);
		memset(&builder, 0, sizeof(builder));
		loading_scene_add_part(&builder, &fake_model, &fake_part, LOADING_SCENE_LAYER_WORLD, matrices, reader_nodes);
		CHECK(!builder.failed && builder.part_count == 1 && builder.parts[0].vertex_count == VERTICES, "the part read");
		out = (struct loading_scene_vertex const *)(builder.data + builder.parts[0].vertex_offset);
		for (index = 0; index < VERTICES; index++)
		{
			nodes[index][0] = (long)lroundf(out[index].position[0] - (float)index);
			nodes[index][1] = NONE;
			weights[index] = 1.0f;
		}
	}
#elif defined(SITE_TRANSPARENT)
	{
		/* (a vertex at a time: its bounds its skinned position) */
		static real_matrix4x3 matrices[READER_ROOM];
		struct transparent_geometry_group group;
		long node;

		for (node = 0; node < READER_ROOM; node++)
		{
			memset(&matrices[node], 0, sizeof(matrices[node]));
			matrices[node].scale = 1.0f;
			matrices[node].position.x = (real)node;
			matrices[node].position.y = (real)(node * node);
		}
		fake_shader.base.type = 5;
		memset(&group, 0, sizeof(group));
		group.shader = &fake_shader;
		group.vertex_buffer = &fake_part.vertex_buffer;
		group.node_matrices = matrices;
		group.node_matrix_count = (short)reader_nodes;
		fake_part.vertex_buffer.count = 1;
		for (index = 0; index < VERTICES; index++)
		{
			real bounds[2][3];

			fake_part.vertex_buffer.hardware_format = compressed ? (void *)&fake_compressed[index] :
				(void *)&fake_vertices[index];
			CHECK(transparent_model_world_bounds(&group, bounds), "vertex %d bounded", index);
			weights[index] = named_weights[index];
			nodes_back(index, bounds[0][0], bounds[0][1], named_weights[index], nodes[index]);
		}
	}
#endif
}

/* the reader's vertex named (node0, node1) with node0's weight (any, of
one node twice; node0 alone where the reader takes only it) */
static void vertex_check(long const (*nodes)[2], real const *weights, int index, long node0, long node1, real weight)
{
#ifdef FIRST_NODE_ONLY
	CHECK(nodes[index][0] == node0, "vertex %d: node %ld, not %ld", index, node0, nodes[index][0]);
#else
	CHECK(nodes[index][0] == node0 && nodes[index][1] == node1 &&
		(node0 == node1 || fabsf(weights[index] - weight) < 1e-3f),
		"vertex %d: nodes %ld and %ld (%.3f), not %ld and %ld (%.3f)", index, node0, node1, (double)weight,
		nodes[index][0], nodes[index][1], (double)weights[index]);
#endif
}

static void palette_kept(byte const *nodes, boolean mcc)
{
	if (mcc)
	{
		mcc_loaded = TRUE;
		mcc_buffer = &fake_part.vertex_buffer;
		mcc_nodes = nodes;
		mcc_count = PALETTE_COUNT;
	}
	else
	{
		custom_edition_buffer = &fake_part.vertex_buffer;
		custom_edition_nodes = nodes;
		custom_edition_count = PALETTE_COUNT;
	}
}

static int site_case(char const *name)
{
	/* the vertices name nodes 1 and 2, 0 and 1, 2 and 10 (10 past the
	palette, below the model's nodes), 3 and 0, 0 and 3 (3 the palette's
	count: past it) */
	static long const named[VERTICES][2] = {{1, 2}, {0, 1}, {2, 10}, {3, 0}, {0, 3}};
	static real const weights_named[VERTICES] = {0.25f, 0.5f, 0.75f, 0.4f, 0.6f};
	long nodes[VERTICES][2];
	real weights[VERTICES];

	if (!strcmp(name, "compressed"))
	{
		/* the loaders' buffers: compressed */
		compressed = TRUE;
		name = "palette";
	}
	vertices_name(named, weights_named);
	if (!strcmp(name, "palette"))
	{
		/* the loaders' part: its palette, its flag cleared */
		palette_kept(kept_palette, FALSE);
		part_read(0, nodes, weights);
		vertex_check(nodes, weights, 0, 45, 9, named_weights[0]);
		vertex_check(nodes, weights, 1, 44, 45, named_weights[1]);
		vertex_check(nodes, weights, 2, 9, 9, named_weights[2]);
		vertex_check(nodes, weights, 3, 0, 44, named_weights[3]);
		vertex_check(nodes, weights, 4, 44, 44, named_weights[4]);
	}
	else if (!strcmp(name, "one_node"))
	{
		/* a palette of one node: an index past it node 0, node1's node0's */
		palette_kept(kept_palette, FALSE);
		custom_edition_count = 1;
		part_read(0, nodes, weights);
		vertex_check(nodes, weights, 0, 0, 0, 1.0f);
		vertex_check(nodes, weights, 1, 44, 44, 1.0f);
	}
	else if (!strcmp(name, "mcc"))
	{
		/* an MCC map's part */
		palette_kept(kept_palette_mcc, TRUE);
		part_read(0, nodes, weights);
		vertex_check(nodes, weights, 0, 47, 11, 0.25f);
		vertex_check(nodes, weights, 1, 46, 47, 0.5f);
	}
	else if (!strcmp(name, "stock"))
	{
		/* a part of a model of few nodes (every stock map's): the model's
		nodes as they are */
		part_read(0, nodes, weights);
		vertex_check(nodes, weights, 0, 1, 2, 0.25f);
		vertex_check(nodes, weights, 2, 2, 10, 0.75f);
		vertex_check(nodes, weights, 3, 3, 0, 0.4f);
	}
	else if (!strcmp(name, "few"))
	{
		/* a model of fewer nodes than the raster skins a part at a time
		with: skinned whole, its parts' palettes not asked for */
		model_nodes = RASTERIZER_MAXIMUM_NODES_PER_MODEL - 1;
		reader_nodes = model_nodes;
		palette_kept(kept_palette, FALSE);
		palette_kept(kept_palette_mcc, TRUE);
		part_read(0, nodes, weights);
		vertex_check(nodes, weights, 0, 1, 2, 0.25f);
		vertex_check(nodes, weights, 2, 2, 10, 0.75f);
		CHECK(palettes_asked == 0, "no palette asked for: %d times", palettes_asked);
	}
	else if (!strcmp(name, "past"))
	{
		/* a reader holding fewer nodes than the model's (rt_export.c's
		frame's, object_mesh.c's 64): a palette's node at their count or
		past it, node 0 (node0's), node1's node0's */
		reader_nodes = 45;
		palette_kept(kept_palette, FALSE);
		part_read(0, nodes, weights);
		vertex_check(nodes, weights, 0, 0, 9, 0.25f);
		vertex_check(nodes, weights, 1, 44, 44, 1.0f);
		vertex_check(nodes, weights, 2, 9, 9, 0.75f);
		vertex_check(nodes, weights, 3, 0, 44, 0.4f);
#ifndef NO_CENTROID
		/* ... and a centroid at their count */
		custom_edition_count = 0;
		centroid_node = 45;
		part_read(FLAG(LOCAL_NODES_BIT), nodes, weights);
		vertex_check(nodes, weights, 0, 0, 0, 1.0f);
#endif
	}
	else if (!strcmp(name, "weight"))
	{
		/* a weight past 0 to 1 (a hostile map's uncompressed vertex) held
		to it, where the reader holds it */
		static real const weights_wild[VERTICES] = {1.5f, -0.5f, 0.75f, 0.4f, 0.6f};

		vertices_name(named, weights_wild);
#if defined(SITE_RT_EXPORT)
		named_weights[0] = 1.0f;
		named_weights[1] = 0.0f;
		part_read(0, nodes, weights);
		CHECK(nodes[0][0] == 1 && nodes[1][1] == 1, "the weights held to 0 to 1: nodes %ld and %ld", nodes[0][0],
			nodes[1][1]);
#elif defined(SITE_WORLD_RT) || defined(SITE_OBJECT_MESH)
		part_read(0, nodes, weights);
		vertex_check(nodes, weights, 0, 1, 2, 1.0f);
		vertex_check(nodes, weights, 1, 0, 1, 0.0f);
#endif
	}
	else if (!strcmp(name, "centroid"))
	{
		/* a part flagged as naming its own nodes, with no palette: its
		centroid's node, whole (loading_scene.c, as before: the model's) */
		part_read(FLAG(LOCAL_NODES_BIT), nodes, weights);
#ifdef NO_CENTROID
		vertex_check(nodes, weights, 0, 1, 2, 0.25f);
#else
		vertex_check(nodes, weights, 0, CENTROID_NODE, CENTROID_NODE, 1.0f);
#endif
	}
	else
		return 2;
	return 0;
}
#endif

/* ---------- the helpers alone */

static void nodes_of(byte const *nodes, short count, boolean local, long n0, long n1, real w,
	long *node0, long *node1, real *weight)
{
	*node0 = n0;
	*node1 = n1;
	*weight = w;
	model_part_palette_vertex_nodes(nodes, count, local, CENTROID_NODE, MODEL_NODES, node0, node1, weight);
}

static int helper_case(char const *name)
{
	static struct vertex_buffer buffer, other;
	byte const *nodes = (byte const *)"x";
	long node0, node1;
	real weight;
	short count;

	if (!strcmp(name, "custom_edition"))
	{
		/* a Custom Edition map's (or a mod's) part, no MCC map loaded */
		custom_edition_buffer = &buffer;
		custom_edition_nodes = kept_palette;
		custom_edition_count = PALETTE_COUNT;
		count = model_part_palette(&buffer, MODEL_NODES, &nodes);
		CHECK(count == PALETTE_COUNT && nodes == kept_palette, "its palette: %d", count);
		count = model_part_palette(&other, MODEL_NODES, &nodes);
		CHECK(count == 0 && !nodes, "another part's: none, %d", count);
	}
	else if (!strcmp(name, "mcc"))
	{
		/* an MCC map's part */
		mcc_loaded = TRUE;
		mcc_buffer = &buffer;
		mcc_nodes = kept_palette_mcc;
		mcc_count = PALETTE_COUNT;
		count = model_part_palette(&buffer, MODEL_NODES, &nodes);
		CHECK(count == PALETTE_COUNT && nodes == kept_palette_mcc, "the MCC map's palette: %d", count);
	}
	else if (!strcmp(name, "mcc_first"))
	{
		/* both: the MCC map's, as the raster takes it */
		custom_edition_buffer = mcc_buffer = &buffer;
		custom_edition_nodes = kept_palette;
		mcc_nodes = kept_palette_mcc;
		custom_edition_count = mcc_count = PALETTE_COUNT;
		mcc_loaded = TRUE;
		count = model_part_palette(&buffer, MODEL_NODES, &nodes);
		CHECK(count == PALETTE_COUNT && nodes == kept_palette_mcc, "the MCC map's palette first: %d", count);
	}
	else if (!strcmp(name, "mcc_miss"))
	{
		/* a Custom Edition map's or a mod's part with an MCC map loaded:
		the MCC map's lookup misses (its nodes NULL), the other palette
		still taken, with its nodes */
		mcc_loaded = TRUE;
		custom_edition_buffer = &buffer;
		custom_edition_nodes = kept_palette;
		custom_edition_count = PALETTE_COUNT;
		count = model_part_palette(&buffer, MODEL_NODES, &nodes);
		CHECK(count == PALETTE_COUNT && nodes == kept_palette, "the mod's palette: %d, %s", count,
			nodes ? "its nodes" : "no nodes");
	}
	else if (!strcmp(name, "no_nodes"))
	{
		/* a count with no nodes: none */
		custom_edition_buffer = &buffer;
		custom_edition_nodes = NULL;
		custom_edition_count = PALETTE_COUNT;
		count = model_part_palette(&buffer, MODEL_NODES, &nodes);
		CHECK(count == 0 && !nodes, "a count without nodes: none, %d", count);
		/* ... an MCC map's too: the other palette taken */
		custom_edition_nodes = kept_palette;
		mcc_loaded = TRUE;
		mcc_buffer = &buffer;
		mcc_nodes = NULL;
		mcc_count = PALETTE_COUNT;
		count = model_part_palette(&buffer, MODEL_NODES, &nodes);
		CHECK(count == PALETTE_COUNT && nodes == kept_palette, "an MCC count without nodes: the other palette, %d",
			count);
	}
	else if (!strcmp(name, "none"))
	{
		/* a stock part: none, and no nodes */
		count = model_part_palette(&buffer, MODEL_NODES, &nodes);
		CHECK(count == 0 && !nodes, "none: %d", count);
		mcc_loaded = TRUE;
		count = model_part_palette(&buffer, MODEL_NODES, &nodes);
		CHECK(count == 0 && !nodes, "none on an MCC map: %d", count);
	}
	else if (!strcmp(name, "few"))
	{
		/* a model of fewer nodes than RASTERIZER_MAXIMUM_NODES_PER_MODEL:
		not asked (as the raster skins it whole); of that many, asked */
		custom_edition_buffer = mcc_buffer = &buffer;
		custom_edition_nodes = kept_palette;
		mcc_nodes = kept_palette_mcc;
		custom_edition_count = mcc_count = PALETTE_COUNT;
		mcc_loaded = TRUE;
		count = model_part_palette(&buffer, RASTERIZER_MAXIMUM_NODES_PER_MODEL - 1, &nodes);
		CHECK(count == 0 && !nodes && palettes_asked == 0, "a model of few nodes: none, not asked (%d, %d times)",
			count, palettes_asked);
		count = model_part_palette(&buffer, RASTERIZER_MAXIMUM_NODES_PER_MODEL, &nodes);
		CHECK(count == PALETTE_COUNT && nodes == kept_palette_mcc, "a model of as many as the raster's: its palette, %d",
			count);
	}
	else if (!strcmp(name, "vertex_palette"))
	{
		/* the loaders' part: its palette, its flag cleared or set */
		nodes_of(kept_palette, PALETTE_COUNT, FALSE, 1, 2, 0.25f, &node0, &node1, &weight);
		CHECK(node0 == 45 && node1 == 9 && weight == 0.25f, "the palette's nodes 45 and 9, not %ld and %ld", node0, node1);
		nodes_of(kept_palette, PALETTE_COUNT, TRUE, 0, 1, 0.5f, &node0, &node1, &weight);
		CHECK(node0 == 44 && node1 == 45 && weight == 0.5f, "with the flag set too: %ld and %ld", node0, node1);
		/* node0's index past the palette: node 0 (at its count too) */
		nodes_of(kept_palette, PALETTE_COUNT, FALSE, 5, 0, 0.5f, &node0, &node1, &weight);
		CHECK(node0 == 0 && node1 == 44, "node0 past the palette: node 0, not %ld", node0);
		nodes_of(kept_palette, PALETTE_COUNT, FALSE, PALETTE_COUNT, 0, 0.5f, &node0, &node1, &weight);
		CHECK(node0 == 0 && node1 == 44, "node0 at the palette's count: node 0, not %ld", node0);
		/* ... or below it (an uncompressed vertex's short) */
		nodes_of(kept_palette, PALETTE_COUNT, FALSE, -1, 0, 0.5f, &node0, &node1, &weight);
		CHECK(node0 == 0 && node1 == 44, "node0 below the palette: node 0, not %ld", node0);
		/* node1's index past the palette, below the model's nodes: node0's
		node, not the model's node of that index (at its count too) */
		nodes_of(kept_palette, PALETTE_COUNT, FALSE, 1, 10, 0.5f, &node0, &node1, &weight);
		CHECK(node0 == 45 && node1 == 45, "node1 past the palette: node0's, 45, not %ld", node1);
		nodes_of(kept_palette, PALETTE_COUNT, FALSE, 1, -1, 0.5f, &node0, &node1, &weight);
		CHECK(node0 == 45 && node1 == 45, "node1 below the palette: node0's, 45, not %ld", node1);
		nodes_of(kept_palette, PALETTE_COUNT, FALSE, 1, PALETTE_COUNT, 0.5f, &node0, &node1, &weight);
		CHECK(node0 == 45 && node1 == 45, "node1 at the palette's count: node0's, 45, not %ld", node1);
	}
	else if (!strcmp(name, "vertex_one_node"))
	{
		/* a palette of one node */
		nodes_of(kept_palette, 1, FALSE, 0, 0, 0.5f, &node0, &node1, &weight);
		CHECK(node0 == 44 && node1 == 44, "a one-node palette's node 44, not %ld and %ld", node0, node1);
		nodes_of(kept_palette, 1, FALSE, 0, 1, 0.5f, &node0, &node1, &weight);
		CHECK(node0 == 44 && node1 == 44, "its second index past it: 44, not %ld", node1);
	}
	else if (!strcmp(name, "vertex_model"))
	{
		/* a part with no palette names the model's nodes (nodes of none
		too) */
		nodes_of(NULL, 0, FALSE, 1, 2, 0.75f, &node0, &node1, &weight);
		CHECK(node0 == 1 && node1 == 2 && weight == 0.75f, "the model's nodes as they are: %ld and %ld", node0, node1);
		nodes_of(kept_palette, 0, FALSE, 1, 2, 0.75f, &node0, &node1, &weight);
		CHECK(node0 == 1 && node1 == 2, "a palette of no nodes: the model's nodes, not %ld and %ld", node0, node1);
		/* a node past the model's */
		nodes_of(NULL, 0, FALSE, 3, 60, 0.75f, &node0, &node1, &weight);
		CHECK(node0 == 3 && node1 == 3 && weight == 1.0f, "a second node past the model's: the first, whole");
		nodes_of(NULL, 0, FALSE, 60, 2, 0.75f, &node0, &node1, &weight);
		CHECK(node0 == 0 && node1 == 2, "a first node past the model's: node 0, not %ld", node0);
		/* ... at its count, or below 0 */
		nodes_of(NULL, 0, FALSE, MODEL_NODES, 2, 0.75f, &node0, &node1, &weight);
		CHECK(node0 == 0 && node1 == 2, "a first node at the model's count: node 0, not %ld", node0);
		nodes_of(NULL, 0, FALSE, 3, MODEL_NODES, 0.75f, &node0, &node1, &weight);
		CHECK(node0 == 3 && node1 == 3 && weight == 1.0f, "a second node at the model's count: the first, whole, not %ld",
			node1);
		nodes_of(NULL, 0, FALSE, -1, 2, 0.75f, &node0, &node1, &weight);
		CHECK(node0 == 0 && node1 == 2, "a first node below 0: node 0, not %ld", node0);
	}
	else if (!strcmp(name, "vertex_centroid"))
	{
		/* a part whose flag says it names its own nodes, with no palette */
		nodes_of(NULL, 0, TRUE, 1, 2, 0.25f, &node0, &node1, &weight);
		CHECK(node0 == CENTROID_NODE && node1 == CENTROID_NODE && weight == 1.0f, "carried by its centroid's node");
		/* its centroid past the model's: node 0 */
		node0 = 1;
		node1 = 2;
		weight = 0.25f;
		model_part_palette_vertex_nodes(NULL, 0, TRUE, MODEL_NODES, MODEL_NODES, &node0, &node1, &weight);
		CHECK(node0 == 0 && node1 == 0 && weight == 1.0f, "a centroid at the model's count: node 0, not %ld and %ld",
			node0, node1);
	}
	else
		return 2;
	return 0;
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

#ifdef LOCAL_NODES_BIT
	return site_case(name);
#else
	return helper_case(name);
#endif
}
