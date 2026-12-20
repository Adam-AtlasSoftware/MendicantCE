/*
STRUCTURE_GEOMETRY.C

The structure BSP's render geometry from a provider, in the stock's place on
screen and nowhere else: debug.structure_geometry_provider, read as a map's
first BSP loads and kept until the map goes.

"none" (the default): nothing here does anything (no section of a sidecar is
read), and the game draws as it always has.

"identity": each material of the BSP drawn from its own vertices, and each
surface from its own triangle, by the provider: its way of drawing with the
stock's geometry, which draws the same frames byte for byte (its negative
control, with its counters: every draw of a pass the provider's, none
falling back).

"sidecar": each BSP's geometry from the map sidecar of the mods played bound
to it (mod_sidecars.c), its GEOM and LMUV read (inflated and hashed in one
pass) and decoded against the BSP (port/linux/src/structure_geometry_decode.c).
A provided BSP is provided whole: every material of it, each from its
sidecar parts and, for its surfaces no part has (and a material the sidecar
has none of), its own triangles from its own vertices. A BSP with no
sidecar, or whose sections are not their directory's, do not decode, have no
room within the budget or no buffers is drawn as the map has it, all of it,
and the log says why in one line. Not while the ray-traced lighting draws
(lt_lights_pass_on, at each frame's start): its traced scene reads the BSP as
the map has it (world_rt_source_structure_mesh), and the two would not agree.

The decode is off the game's thread but for the map's first BSP (under the
loading screen): a thread decodes, ahead of a switch, the BSPs the current
one switches to (its switch trigger volumes' destinations, then the BSPs
beside it), from their copies (structure_bsp_cache.c), within the budget. At
a switch only the renderer's buffers are made, from a decode ready; a BSP
whose decode is not is drawn as the map has it until it is, and taken at the
start of a frame, never within one. A Custom Edition map's BSPs, and an Xbox
map's past the BSP cache's room, have no copy: they are never decoded ahead,
but at their switch, from where they load, and are drawn as the map has them
until the thread has decoded them. A switch away stops (cancels) a decode
that reads the BSP where it loads and waits for it: the read and the decode
look at the cancel flag every piece, column and part. The slots' states, the
budget and the thread's wake are under one lock; the cancel flag is atomic.

The game keeps its BSP: collision, visibility, decals, the lights' samples,
the shadows' casters, the world's ambient occlusion field (world_ao.c) and
every other reader of the tag read it as the map has it. The draws of every
pass structure_render_pass makes are the provider's: the lightmaps, the
materials, the transparent ones it queues (drawn later in the window from
the same triangles), the shadows cast onto the structure
(structure_render_shadow), the specular and diffuse lights' passes and the
fog planes (structure_render_fog). Each tells structure_geometry_pass_surfaces
which surface each triangle of its dynamic triangles is, kept by their index
for the rasterizer window (rasterizer_dynamic_geometry_begin starts the
indices again each window, and structure_geometry_window_begin forgets the
passes), as many as the window has; a draw of those triangles with a
provided material's vertices (rasterizer_draw_dynamic_triangles_static_vertices
and ..._vertices2, rasterizer_xbox_draw_primitives.c) draws instead each
surface's run of the provider's own triangles, from its own index buffer and
vertices: runs that follow on in a part in one draw, never across a surface
the game left out. A sidecar part with a far level (fewer triangles, sealed
against its neighbours' edges either way) draws a surface far once the
camera is past the part's distance from the sphere about the surface, scaled
by the view's zoom, and a fifth further again once it was near in that view
(so that a camera at the distance does not switch it back and forth). The
levels are chosen once a view (render_window: structure_geometry_view_begin),
from its own camera, so that every pass of the view draws the same
triangles; each view (a window's screen, a mirror, a Spartan link feed, the
VR mode's scope) keeps its own hysteresis. Every other step of a pass (its
shaders, the lightmap, fog, the lights) is the game's: the provider's
vertices are the game's compressed environment and lightmap vertices.

Memory: a decode, its working copies and scratch are in the heap, within the
budget (it is never drawn from). The geometry drawn is in the Xbox's
contiguous memory, as the map's is, up to a cap (then the heap), in pages of
at most 4 MB, each aligned to the power of two it fits so that it is inside
one segment of the renderer's mirror of that memory (d3d8_device.c's
mirror_range): each array of a part (its vertices, lightmap vertices,
triangles) is inside one page, never larger than one (a decoded part's
arrays fit: structure_geometry_decode.h), placed first fit, so that a draw
reads them from the GPU's copy, uploaded once, and nothing is streamed per
draw (a part's range across two segments was, every draw: most of the
frame's time). Pages of a few MB, not one block a BSP, also leave room in the
window: a10's BSP 1, 64 MB of vertices in one block, found none.
*/

/* ---------- headers */

#include "cseries.h"
#include "errors.h"
#include "rasterizer/rasterizer_geometry.h"
#include "physics/collision_bsp_definitions.h"
#include "render/render.h"
#include "game/game.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "custom_edition_cache.h"
#include "mods.h"
#include "structure_bsp_cache.h"
#include "structure_geometry.h"
#include "../src/map_sidecar.h" /* port: port/linux/src/map_sidecar.c */
#include "../src/posix.h"
#include "../src/structure_geometry_decode.h" /* port: port/linux/src/structure_geometry_decode.c */

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>
#include "rasterizer/xbox/rasterizer_xbox.h"

char const *config_string(char const *name);
/* (lt_lights.c: the ray-traced lighting draws this frame) */
int lt_lights_pass_on(void);

/* ---------- constants */

enum
{
	_provider_none,
	_provider_identity,
	_provider_sidecar,

	/* the draws of one DrawIndexedPrimitive at most (the stock's) */
	MAXIMUM_TRIANGLES_PER_DRAW = 10000,
	/* a surface drawn near goes far only so many hundredths past its distance */
	FAR_HYSTERESIS_PERCENT = 20,
	/* the views a surface's level is kept for, each its own (a window's
	screen, mirror, Spartan link feed and other view: structure_geometry.h) */
	MAXIMUM_VIEWS = 16,
	/* the counters said to the log every so many frames */
	COUNTERS_FRAMES = 1024,
};

enum
{
	_slot_empty,
	_slot_wanted,
	_slot_decoding,
	_slot_ready,
	_slot_failed,
};

/* as mod_models.c: the geometry drawn in the Xbox's contiguous memory up to a
cap (what is left is the game's, and on Android a small window of it), then
the heap; the decodes kept at once (the heap's), and each section read, at
most so much (the guest's addresses are 32 bits) */
#ifdef HALO_ANDROID
#define MAXIMUM_CONTIGUOUS_STRUCTURE_GEOMETRY_BYTES (24UL * 1024 * 1024)
#define MAXIMUM_STRUCTURE_GEOMETRY_BYTES (64UL * 1024 * 1024)
#define MAXIMUM_STRUCTURE_SECTION_BYTES (64UL * 1024 * 1024)
#else
#define MAXIMUM_CONTIGUOUS_STRUCTURE_GEOMETRY_BYTES (128UL * 1024 * 1024)
#define MAXIMUM_STRUCTURE_GEOMETRY_BYTES (384UL * 1024 * 1024)
#define MAXIMUM_STRUCTURE_SECTION_BYTES (256UL * 1024 * 1024)
#endif
/* the renderer's mirror of the contiguous memory is in segments of this size
(port/linux/src/xgpu_backend.h's XGPU_MIRROR_SEGMENT_SIZE): a page of the
geometry drawn is at most one, and aligned so that it is inside one */
#define PROVIDED_PAGE_BYTES 0x400000UL
/* the vertical field of view a far level's distance is for: a view zoomed in
from it draws far that much further out */
#define REFERENCE_FIELD_OF_VIEW (70.f * 3.14159265f / 180.f)

/* ---------- structures */

/* a surface's run of a provided material's triangles: its part, its first
triangle among the material's, and how many; its far level's (the same if
it has none), the sphere about it and its part's distance (a radius below 0:
none), and the level it is drawn at, chosen at the stamp */
struct provided_run
{
	long part_index;
	long first_triangle;
	long triangle_count;
	long far_first_triangle;
	long far_triangle_count;
	real sphere[4];
	real far_distance;
	boolean far;
	unsigned long stamp;
	/* the views it was last drawn far in (a bit each) */
	unsigned long far_views;
};

struct provided_part
{
	/* its vertices and lightmap vertices: its own (a sidecar part's), or the
	stock material's */
	struct vertex_buffer const *vertices;
	struct vertex_buffer const *lightmap_vertices;
	/* its own triangles, and the first of them among the material's (its
	runs' are from it) */
	struct triangle_buffer triangles;
	long first_triangle;
	long vertex_count;
};

/* a part of the sidecar's for a material: its run of the material's
surfaces, and its triangles of each (runs[s] to runs[s + 1]) */
struct provided_cover
{
	long first_surface;
	long surface_count;
	uint32_t const *runs;
	long triangle_count;
	/* its far level (NULL none): each surface's far triangles (first and
	count), and the sphere about it; and its distance */
	uint32_t const *far_runs;
	float const *spheres;
	real far_distance;
};

struct provided_material
{
	/* the stock material's vertex buffers, as its draws name them */
	struct vertex_buffer const *vertices;
	struct vertex_buffer const *lightmap_vertices;
	long first_surface_index;
	long surface_count;
	/* its parts, the last the stock part (the material's own vertices) */
	long part_count;
	struct provided_part *parts;
	/* a run each surface */
	struct provided_run *runs;
};

struct provided_bsp
{
	short structure_bsp_index;
	long material_count;
	struct provided_material *materials;
	/* the material of each surface of the bsp (NONE: none) */
	long surface_count;
	long *surface_materials;
	/* the pages its parts' vertices, lightmap vertices and triangles are in,
	and their buffers (a part each) */
	long page_count;
	struct provided_page *pages;
	long buffer_count;
	struct provided_buffers *buffers;
};

/* a page of the geometry drawn: in contiguous memory, or the heap */
struct provided_page
{
	void *block;
	unsigned long size;
	unsigned long used;
	boolean contiguous;
};

/* a part's buffers, as the renderer reads them: its vertices and lightmap
vertices (a sidecar part's), and its triangles, each where it is in a page */
struct provided_buffers
{
	struct vertex_buffer vertex_buffers[2];
	D3DVertexBuffer vertex_headers[2];
	D3DIndexBuffer index_header;
};

/* the dynamic triangles of a structure pass, a surface each: its surfaces
in the window's table, and the window it is of */
struct provided_pass
{
	long first;
	long count;
	unsigned long window;
};

/* a rasterizer window's structure passes, by their dynamic triangles' index
(which starts again each window: rasterizer_dynamic_geometry_begin), and
their surfaces; the window's stamp, so that a pass of another window is
none of this one's */
struct provided_passes
{
	unsigned long window;
	struct provided_pass *passes;
	long pass_size;
	long *surfaces;
	long surface_count;
	long surface_size;
	/* the passes kept this window */
	long pass_count;
};

/* a bsp's decode: its state, and once it is ready or failed (the thread's
until then), its results */
struct geometry_slot
{
	short state;
	/* it reads the bsp where it loads: stopped and waited for at its unload */
	boolean from_loaded;
	boolean said;
	/* set (atomically) to stop its decode */
	int cancel;
	int sidecar_result;
	enum structure_geometry_result result;
	char const *why;
	size_t asked;
	unsigned long milliseconds;
	unsigned long priority;
	struct structure_geometry geometry;
};

/* the decodes, the thread that makes them and the budget they are made
within: a slot's state and priority, stopping and the budget are under the
lock, for the thread reads them; a slot's results are the thread's while it
decodes */
struct geometry_slots
{
	struct geometry_slot slots[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
	pthread_mutex_t lock;
	pthread_cond_t changed;
	boolean stopping;
	unsigned long next_priority;
	unsigned long budget_bytes;
	/* a slot's decode (any thread, not under the lock) */
	void (*decode)(struct geometry_slots *slots, struct geometry_slot *slot, short index);
};

/* where the decode reads the stock bsp: where it loads (direct), or its copy */
struct geometry_source
{
	boolean direct;
	struct structure_bsp const *structure_bsp;
	struct structure_bsp_cache_view view;
};

struct structure_geometry_counters
{
	unsigned long passes;
	unsigned long passes_dropped;
	/* the views drawn (render_window's), and the most passes of one
	rasterizer window */
	unsigned long views;
	unsigned long most_window_passes;
	unsigned long draws;
	unsigned long provider_draws;
	unsigned long draw_calls;
	unsigned long fallbacks;
	/* the surfaces the provider drew, and those of them at their far level */
	unsigned long surfaces;
	unsigned long far_surfaces;
};

/* ---------- globals */

static struct
{
	short provider;
	short structure_bsp_index;
	/* the current bsp's, made; and whether it draws this frame */
	struct provided_bsp *provided;
	boolean active;
	boolean traced;
	/* the identity's of the current bsp could not be made (said once) */
	boolean identity_failed;
	/* the rasterizer window's passes */
	struct provided_passes passes;
	unsigned long frames;
	struct structure_geometry_counters counters;
	/* the levels' stamp (a view: render_window), its view, camera and zoom */
	unsigned long level_stamp;
	short level_view;
	real_point3d level_camera;
	real level_scale;
	/* the decodes' sources (each the game's thread's while its slot is not
	asked for), and the thread */
	struct geometry_source sources[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
	boolean thread_running;
	pthread_t thread;
	/* the geometry drawn's pages in contiguous memory (the game's thread) */
	unsigned long contiguous_bytes;
} structure_geometry_globals = { _provider_none, NONE };

static void slot_decode(struct geometry_slots *slots, struct geometry_slot *slot, short structure_bsp_index);

static struct geometry_slots structure_geometry_slots = { { { 0 } }, PTHREAD_MUTEX_INITIALIZER,
	PTHREAD_COND_INITIALIZER, FALSE, 0, 0, slot_decode };

/* ---------- private code: the provider's plan (tools/harness/tests/test_structure_geometry_plan.py) */

/* a material's runs: each part's surfaces' triangles, then the material's
own triangle of each surface no part has (the stock part, last): FALSE if a
part's surfaces are not the material's, or a surface is in two parts. The
triangles in all in *triangle_count */
static boolean provided_material_cover(
	struct provided_material *provided,
	struct provided_cover const *covers,
	long cover_count,
	long *triangle_count)
{
	long total = 0;
	long cover_index;
	long surface;

	for (surface = 0; surface < provided->surface_count; surface++)
	{
		provided->runs[surface].part_index = NONE;
	}
	for (cover_index = 0; cover_index < cover_count; cover_index++)
	{
		struct provided_cover const *cover = &covers[cover_index];

		if (cover->first_surface < 0 || cover->surface_count < 0 ||
			cover->first_surface > provided->surface_count - cover->surface_count)
		{
			return FALSE;
		}
		for (surface = 0; surface < cover->surface_count; surface++)
		{
			struct provided_run *run = &provided->runs[cover->first_surface + surface];

			if (run->part_index != NONE)
			{
				return FALSE;
			}
			run->part_index = cover_index;
			run->first_triangle = total + (long)cover->runs[surface];
			run->triangle_count = (long)(cover->runs[surface + 1] - cover->runs[surface]);
			run->far_first_triangle = cover->far_runs ? total + (long)cover->far_runs[2 * surface] : run->first_triangle;
			run->far_triangle_count = cover->far_runs ? (long)cover->far_runs[2 * surface + 1] : run->triangle_count;
			run->sphere[0] = cover->spheres ? cover->spheres[4 * surface] : 0.f;
			run->sphere[1] = cover->spheres ? cover->spheres[4 * surface + 1] : 0.f;
			run->sphere[2] = cover->spheres ? cover->spheres[4 * surface + 2] : 0.f;
			run->sphere[3] = cover->spheres ? cover->spheres[4 * surface + 3] : -1.f;
			run->far_distance = cover->far_distance;
			run->far = FALSE;
			run->stamp = 0;
			run->far_views = 0;
		}
		total += cover->triangle_count;
	}
	for (surface = 0; surface < provided->surface_count; surface++)
	{
		if (provided->runs[surface].part_index == NONE)
		{
			struct provided_run *run = &provided->runs[surface];

			run->part_index = cover_count;
			run->first_triangle = total++;
			run->triangle_count = 1;
			run->far_first_triangle = run->first_triangle;
			run->far_triangle_count = 1;
			run->sphere[0] = run->sphere[1] = run->sphere[2] = 0.f;
			run->sphere[3] = -1.f;
			run->far_distance = 0.f;
			run->far = FALSE;
			run->stamp = 0;
			run->far_views = 0;
		}
	}
	*triangle_count = total;

	return TRUE;
}

/* each surface's material: FALSE if a material's surfaces are not the bsp's,
or two materials have one */
static boolean provided_bsp_index_surfaces(
	struct provided_bsp *bsp)
{
	long index;

	for (index = 0; index < bsp->surface_count; index++)
	{
		bsp->surface_materials[index] = NONE;
	}
	for (index = 0; index < bsp->material_count; index++)
	{
		struct provided_material const *provided = &bsp->materials[index];
		long surface;

		if (provided->first_surface_index < 0 || provided->surface_count < 0 ||
			provided->first_surface_index > bsp->surface_count - provided->surface_count)
		{
			return FALSE;
		}
		for (surface = 0; surface < provided->surface_count; surface++)
		{
			if (bsp->surface_materials[provided->first_surface_index + surface] != NONE)
			{
				return FALSE;
			}
			bsp->surface_materials[provided->first_surface_index + surface] = index;
		}
	}

	return TRUE;
}

/* the provided material of a surface of the bsp: NULL if none */
static struct provided_material const *provided_material_of(
	struct provided_bsp const *bsp,
	long surface_index)
{
	if (surface_index < 0 || surface_index >= bsp->surface_count || bsp->surface_materials[surface_index] == NONE)
	{
		return NULL;
	}

	return &bsp->materials[bsp->surface_materials[surface_index]];
}

/* the streams of a draw with the material's vertices: 0 (one stream), 1 (the
vertices twice), 2 (the lightmap vertices second); NONE if not its */
static short provided_streams(
	struct provided_material const *provided,
	struct vertex_buffer const *vertex_buffer0,
	struct vertex_buffer const *vertex_buffer1)
{
	if (vertex_buffer0 != provided->vertices)
	{
		return NONE;
	}
	if (!vertex_buffer1)
	{
		return 0;
	}
	if (vertex_buffer1 == vertex_buffer0)
	{
		return 1;
	}
	if (vertex_buffer1 == provided->lightmap_vertices)
	{
		return 2;
	}

	return NONE;
}

/* a stream's vertex buffer of a part: the second the lightmap vertices, or
the vertices again where the stock draw gives them twice */
static struct vertex_buffer const *provided_stream_buffer(
	struct provided_part const *part,
	short streams,
	short stream)
{
	return stream == 0 || streams == 1 ? part->vertices : part->lightmap_vertices;
}

/* the levels of the surfaces of triangles [first, first + count) of a pass:
each chosen once a stamp (a view drawn), far once the camera (scale: the
view's zoom) is past its part's distance from the sphere about it, and if it
was near in that view (each view its own: a mirror's, a feed's, a window's
screen), the hysteresis further again. How many of them are far */
static long provided_levels(
	struct provided_bsp const *bsp,
	long const *surface_indices,
	long first,
	long count,
	real_point3d const *camera,
	real scale,
	unsigned long stamp,
	short view)
{
	long index;
	long far = 0;

	for (index = first; index < first + count; index++)
	{
		struct provided_material const *provided = provided_material_of(bsp, surface_indices[index]);
		struct provided_run *run;

		if (!provided)
		{
			continue;
		}
		run = &provided->runs[surface_indices[index] - provided->first_surface_index];
		if (run->stamp != stamp)
		{
			unsigned long bit = 1UL << view;

			run->stamp = stamp;
			if (run->sphere[3] < 0.f)
			{
				run->far = FALSE;
			}
			else
			{
				real dx = camera->x - run->sphere[0];
				real dy = camera->y - run->sphere[1];
				real dz = camera->z - run->sphere[2];
				real distance = (real)(sqrt(dx * dx + dy * dy + dz * dz) - run->sphere[3]) * scale;

				run->far = distance > ((run->far_views & bit) ? run->far_distance :
					run->far_distance * (100 + FAR_HYSTERESIS_PERCENT) / 100.f);
			}
			run->far_views = run->far ? run->far_views | bit : run->far_views & ~bit;
		}
		far += run->far;
	}

	return far;
}

/* a surface's run at its level: its first triangle and how many */
static long provided_run_first(
	struct provided_run const *run,
	long *count)
{
	*count = run->far ? run->far_triangle_count : run->triangle_count;

	return run->far ? run->far_first_triangle : run->first_triangle;
}

/* the draws of triangles [first, first + count) of a pass (surface_indices
the surface of each): each surface's run, runs that follow on in a part of a
material one draw. How many draws; NONE (and none) if a triangle's surface
is not a provided material's */
static long provided_draws(
	struct provided_bsp const *bsp,
	long const *surface_indices,
	long first,
	long count,
	void (*draw)(void *context, struct provided_material const *provided, long part_index, long first_triangle,
		long triangle_count),
	void *context)
{
	long index;
	long draws = 0;

	for (index = first; index < first + count; index++)
	{
		if (!provided_material_of(bsp, surface_indices[index]))
		{
			return NONE;
		}
	}
	index = first;
	while (index < first + count)
	{
		struct provided_material const *provided = provided_material_of(bsp, surface_indices[index]);
		struct provided_run const *run = &provided->runs[surface_indices[index] - provided->first_surface_index];
		long part_index = run->part_index;
		long run_count;
		long run_first = provided_run_first(run, &run_count);

		for (index++; index < first + count; index++)
		{
			struct provided_material const *next_material = provided_material_of(bsp, surface_indices[index]);
			struct provided_run const *next = &next_material->runs[surface_indices[index] -
				next_material->first_surface_index];
			long next_count;
			long next_first = provided_run_first(next, &next_count);

			if (next_material != provided || next->part_index != part_index ||
				next_first != run_first + run_count)
			{
				break;
			}
			run_count += next_count;
		}
		if (run_count > 0)
		{
			draw(context, provided, part_index, run_first, run_count);
			draws++;
		}
	}

	return draws;
}

/* the page of the geometry drawn that size bytes go in (the first with room,
else a new one), and where in it: the pages' layout, before they are made.
NONE if it is larger than a page (a mirror's segment): its draws would be
streamed */
static long provided_page_place(
	struct provided_page *pages,
	long *page_count,
	unsigned long size,
	unsigned long *offset)
{
	long index;

	if (size > PROVIDED_PAGE_BYTES)
	{
		return NONE;
	}
	/* (32 bytes: a vertex's, and the cache line) */
	size = (size + 31) & ~31UL;
	for (index = 0; index < *page_count; index++)
	{
		if (pages[index].size - pages[index].used >= size)
		{
			break;
		}
	}
	if (index == *page_count)
	{
		pages[index].block = NULL;
		pages[index].size = PROVIDED_PAGE_BYTES;
		pages[index].used = 0;
		pages[index].contiguous = FALSE;
		(*page_count)++;
	}
	*offset = pages[index].used;
	pages[index].used += size;

	return index;
}

/* a page's alignment: the power of two it fits (4 KB at least), so that it
is inside one of the mirror's segments, of PROVIDED_PAGE_BYTES */
static unsigned long provided_page_alignment(
	unsigned long size)
{
	unsigned long alignment = 0x1000;

	while (alignment < size && alignment < PROVIDED_PAGE_BYTES)
	{
		alignment <<= 1;
	}

	return alignment;
}

/* a rasterizer window begun: its passes are none (its dynamic triangles'
indices start again) */
static void provided_passes_window(
	struct provided_passes *passes)
{
	passes->window++;
	passes->surface_count = 0;
	passes->pass_count = 0;

	return;
}

/* a pass's dynamic triangles, the surface of each, kept for the window (its
transparent materials are drawn later in it, from the same triangles): a
pass of the same index again in it is the last's. FALSE if it could not be
kept (out of memory) */
static boolean provided_passes_add(
	struct provided_passes *passes,
	long dynamic_triangles_index,
	long const *surface_indices,
	long surface_count)
{
	struct provided_pass *pass;

	if (dynamic_triangles_index < 0 || surface_count <= 0)
	{
		return FALSE;
	}
	if (dynamic_triangles_index >= passes->pass_size)
	{
		long size = 2 * (dynamic_triangles_index + 1);
		struct provided_pass *grown = (struct provided_pass *)realloc(passes->passes, size * sizeof(*grown));

		if (!grown)
		{
			return FALSE;
		}
		/* (none of a window yet: its stamp is never 0) */
		csmemset(grown + passes->pass_size, 0, (size - passes->pass_size) * sizeof(*grown));
		passes->passes = grown;
		passes->pass_size = size;
	}
	if (surface_count > passes->surface_size - passes->surface_count)
	{
		long size = 2 * (passes->surface_count + surface_count);
		long *grown = (long *)realloc(passes->surfaces, size * sizeof(long));

		if (!grown)
		{
			return FALSE;
		}
		passes->surfaces = grown;
		passes->surface_size = size;
	}
	pass = &passes->passes[dynamic_triangles_index];
	pass->window = passes->window;
	pass->first = passes->surface_count;
	pass->count = surface_count;
	csmemcpy(passes->surfaces + pass->first, surface_indices, surface_count * sizeof(long));
	passes->surface_count += surface_count;
	passes->pass_count++;

	return TRUE;
}

/* the surfaces of triangles [first_triangle_index, + triangle_count) of the
window's pass of the dynamic triangles: NULL if it has none of them */
static long const *provided_passes_find(
	struct provided_passes const *passes,
	long dynamic_triangles_index,
	long first_triangle_index,
	long triangle_count)
{
	struct provided_pass const *pass = dynamic_triangles_index >= 0 && dynamic_triangles_index < passes->pass_size &&
		passes->passes[dynamic_triangles_index].window == passes->window ? &passes->passes[dynamic_triangles_index] :
		NULL;

	return pass && first_triangle_index >= 0 && triangle_count > 0 && first_triangle_index <= pass->count - triangle_count ?
		passes->surfaces + pass->first + first_triangle_index : NULL;
}

/* whether the provider draws this frame: with a bsp provided, unless it
stands aside (traced) for the ray-traced lighting, whose traced scene reads
the map's bsp: the sidecar's does, the identity's (the map's triangles) need
not */
static boolean provided_active(
	short provider,
	boolean provided,
	boolean lights_traced,
	boolean *traced)
{
	*traced = provider == _provider_sidecar && lights_traced;

	return provided && !*traced;
}

/* ---------- private code: the decodes (tools/harness/tests/test_structure_geometry_slots.py) */

/* a slot's state: the thread's writes seen (its decode's results with it) */
static short slot_state(
	struct geometry_slots *slots,
	struct geometry_slot const *slot)
{
	short state;

	pthread_mutex_lock(&slots->lock);
	state = slot->state;
	pthread_mutex_unlock(&slots->lock);

	return state;
}

/* the budget's room for size bytes taken (TRUE), or not there (FALSE): any
thread */
static boolean slots_budget_take(
	struct geometry_slots *slots,
	unsigned long size)
{
	boolean taken;

	pthread_mutex_lock(&slots->lock);
	taken = size <= MAXIMUM_STRUCTURE_GEOMETRY_BYTES - slots->budget_bytes;
	if (taken)
	{
		slots->budget_bytes += size;
	}
	pthread_mutex_unlock(&slots->lock);

	return taken;
}

static void slots_budget_give(
	struct geometry_slots *slots,
	unsigned long size)
{
	pthread_mutex_lock(&slots->lock);
	slots->budget_bytes -= size;
	pthread_mutex_unlock(&slots->lock);

	return;
}

static unsigned long slots_budget_used(
	struct geometry_slots *slots)
{
	unsigned long used;

	pthread_mutex_lock(&slots->lock);
	used = slots->budget_bytes;
	pthread_mutex_unlock(&slots->lock);

	return used;
}

/* a slot's decode stopped (cancelled) and waited for; one asked for and not
begun is not made: the slot is not decoding after (the game's thread) */
static void slot_wait(
	struct geometry_slots *slots,
	struct geometry_slot *slot)
{
	pthread_mutex_lock(&slots->lock);
	if (slot->state == _slot_decoding)
	{
		__atomic_store_n(&slot->cancel, 1, __ATOMIC_RELEASE);
	}
	while (slot->state == _slot_decoding)
	{
		pthread_cond_wait(&slots->changed, &slots->lock);
	}
	if (slot->state == _slot_wanted)
	{
		slot->state = _slot_empty;
	}
	pthread_mutex_unlock(&slots->lock);

	return;
}

/* a slot's decode let go of, the slot empty (the game's thread, the slot
not decoding: slot_wait) */
static void slot_empty(
	struct geometry_slots *slots,
	struct geometry_slot *slot)
{
	struct structure_geometry geometry;

	pthread_mutex_lock(&slots->lock);
	geometry = slot->geometry;
	csmemset(slot, 0, sizeof(*slot));
	slot->state = _slot_empty;
	pthread_mutex_unlock(&slots->lock);
	/* (its release gives the budget back, under the lock) */
	if (geometry.block)
	{
		structure_geometry_free(&geometry);
	}

	return;
}

/* a slot's decode asked of the thread, or made now (and with no thread):
the game's thread, the slot empty and its source set */
static void slot_ask(
	struct geometry_slots *slots,
	short index,
	boolean now)
{
	struct geometry_slot *slot = &slots->slots[index];

	pthread_mutex_lock(&slots->lock);
	slot->priority = ++slots->next_priority;
	slot->state = now ? _slot_decoding : _slot_wanted;
	pthread_cond_broadcast(&slots->changed);
	pthread_mutex_unlock(&slots->lock);
	if (now)
	{
		slots->decode(slots, slot, index);
		pthread_mutex_lock(&slots->lock);
		slot->state = slot->result == STRUCTURE_GEOMETRY_OK ? _slot_ready : _slot_failed;
		pthread_cond_broadcast(&slots->changed);
		pthread_mutex_unlock(&slots->lock);
	}

	return;
}

/* a slot's priority among those the thread has to make */
static void slot_prefer(
	struct geometry_slots *slots,
	struct geometry_slot *slot,
	unsigned long priority)
{
	pthread_mutex_lock(&slots->lock);
	slot->priority = priority;
	pthread_mutex_unlock(&slots->lock);

	return;
}

/* the thread's: the wanted decode of the highest priority, until it stops */
static void slots_decode(
	struct geometry_slots *slots)
{
	pthread_mutex_lock(&slots->lock);
	while (!slots->stopping)
	{
		short best = NONE;
		short index;

		for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
		{
			struct geometry_slot const *slot = &slots->slots[index];

			if (slot->state == _slot_wanted && (best == NONE || slot->priority > slots->slots[best].priority))
			{
				best = index;
			}
		}
		if (best == NONE)
		{
			pthread_cond_wait(&slots->changed, &slots->lock);
			continue;
		}
		slots->slots[best].state = _slot_decoding;
		pthread_mutex_unlock(&slots->lock);
		slots->decode(slots, &slots->slots[best], best);
		pthread_mutex_lock(&slots->lock);
		slots->slots[best].state = slots->slots[best].result == STRUCTURE_GEOMETRY_OK ? _slot_ready : _slot_failed;
		pthread_cond_broadcast(&slots->changed);
	}
	pthread_mutex_unlock(&slots->lock);

	return;
}

/* the thread told to stop, its decode cancelled (it is joined after) */
static void slots_stop(
	struct geometry_slots *slots)
{
	short index;

	pthread_mutex_lock(&slots->lock);
	slots->stopping = TRUE;
	for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
	{
		__atomic_store_n(&slots->slots[index].cancel, 1, __ATOMIC_RELEASE);
	}
	pthread_cond_broadcast(&slots->changed);
	pthread_mutex_unlock(&slots->lock);

	return;
}

/* the decodes of bsps not wanted (wanted[index]) let go of while all of them
take more than half the budget, the oldest asked for first; and those asked
for and not begun, of no use now, not made */
static void slots_let_go(
	struct geometry_slots *slots,
	short current,
	boolean const *wanted)
{
	short index;

	for (;;)
	{
		short oldest = NONE;

		pthread_mutex_lock(&slots->lock);
		for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
		{
			struct geometry_slot const *slot = &slots->slots[index];

			if (index != current && !wanted[index] && slot->state == _slot_ready &&
				(oldest == NONE || slot->priority < slots->slots[oldest].priority))
			{
				oldest = index;
			}
		}
		pthread_mutex_unlock(&slots->lock);
		if (oldest == NONE || slots_budget_used(slots) <= MAXIMUM_STRUCTURE_GEOMETRY_BYTES / 2)
		{
			break;
		}
		slot_empty(slots, &slots->slots[oldest]);
	}
	for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
	{
		if (index != current && !wanted[index] && slot_state(slots, &slots->slots[index]) == _slot_wanted)
		{
			slot_wait(slots, &slots->slots[index]);
		}
	}

	return;
}

/* room for the current bsp's decode, which had none: every other decode
stopped and let go of (those ahead are asked for again at the next
switch). Whether there was any to let go of */
static boolean slots_make_room(
	struct geometry_slots *slots,
	short current)
{
	boolean any = FALSE;
	short index;

	for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
	{
		struct geometry_slot *slot = &slots->slots[index];

		if (index != current && slot_state(slots, slot) != _slot_empty)
		{
			slot_wait(slots, slot);
			slot_empty(slots, slot);
			any = TRUE;
		}
	}

	return any;
}

/* the bsp unloaded: a decode that reads it where it loads stopped and
waited for, and let go of (it goes) */
static void slots_unload(
	struct geometry_slots *slots)
{
	short index;

	for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
	{
		struct geometry_slot *slot = &slots->slots[index];

		if (slot->from_loaded && slot_state(slots, slot) != _slot_empty)
		{
			slot_wait(slots, slot);
			slot_empty(slots, slot);
		}
	}

	return;
}

/* ---------- private code: the game's */

/* a clock of milliseconds for the log's timings: not the game's
(system_milliseconds), whose reads the determinism log counts */
static unsigned long structure_geometry_milliseconds(
	void)
{
	return (unsigned long)(posix_realtime_nanoseconds() / 1000000ULL);
}

static short provider_setting(
	void)
{
	char const *setting = config_string("debug.structure_geometry_provider");

	if (setting && !strcmp(setting, "identity"))
	{
		return _provider_identity;
	}
	if (setting && !strcmp(setting, "sidecar"))
	{
		return _provider_sidecar;
	}

	return _provider_none;
}

/* count elements of size bytes at address of the stock bsp, as the decode
reads them: where the bsp loads, or in its copy (bounds checked); NULL if
not there */
static void const *source_at(
	struct geometry_source const *source,
	void const *address,
	long count,
	unsigned long size)
{
	if (!address || count < 0)
	{
		return NULL;
	}
	if (source->direct)
	{
		return address;
	}

	return structure_bsp_cache_view_at(&source->view, address, count, size);
}

static struct structure_material const *source_material(
	struct geometry_source const *source,
	uint32_t lightmap_index,
	uint32_t material_index)
{
	struct structure_bsp const *structure_bsp = source->structure_bsp;
	struct structure_lightmap const *lightmaps;
	struct structure_material const *materials;

	if ((long)lightmap_index >= structure_bsp->lightmaps.count)
	{
		return NULL;
	}
	lightmaps = source_at(source, structure_bsp->lightmaps.address, structure_bsp->lightmaps.count,
		sizeof(struct structure_lightmap));
	if (!lightmaps || (long)material_index >= lightmaps[lightmap_index].materials.count)
	{
		return NULL;
	}
	materials = source_at(source, lightmaps[lightmap_index].materials.address, lightmaps[lightmap_index].materials.count,
		sizeof(struct structure_material));

	return materials ? &materials[material_index] : NULL;
}

/* the stock bsp as the decode reads it */
static int stock_material(
	void *context,
	uint32_t lightmap_index,
	uint32_t material_index,
	struct structure_geometry_stock_material *stock)
{
	struct geometry_source const *source = (struct geometry_source const *)context;
	struct structure_bsp const *structure_bsp = source->structure_bsp;
	long vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_compressed);
	long lightmap_vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_lightmap_compressed);
	struct structure_material const *material = source_material(source, lightmap_index, material_index);
	long count;
	byte const *vertices;
	byte const *surfaces;

	if (!material)
	{
		return 0;
	}
	count = material->vertices.count;
	/* (mod_lightmap_material_readable's test, where the bsp loads or in its copy) */
	if (source->direct)
	{
		if (!mod_lightmap_material_readable(structure_bsp, material, vertex_size, lightmap_vertex_size))
		{
			return 0;
		}
	}
	else if (count <= 0 || material->lightmap_vertices.count != count ||
		material->compressed_vertex_data.size < count * (vertex_size + lightmap_vertex_size) ||
		material->surface_count < 0 || material->first_surface_index < 0 ||
		material->first_surface_index > structure_bsp->surfaces.count - material->surface_count)
	{
		return 0;
	}
	vertices = source_at(source, material->compressed_vertex_data.address, count, vertex_size + lightmap_vertex_size);
	surfaces = source_at(source, structure_bsp->surfaces.address, structure_bsp->surfaces.count,
		sizeof(struct structure_surface));
	if (!vertices || !surfaces)
	{
		return 0;
	}
	stock->vertex_count = (uint32_t)count;
	stock->vertices = vertices;
	stock->lightmap_vertices = vertices + count * vertex_size;
	stock->surface_count = (uint32_t)material->surface_count;
	stock->surfaces = surfaces + material->first_surface_index * sizeof(struct structure_surface);

	return 1;
}

static int stock_collision_vertex(
	void *context,
	uint32_t index,
	float point[3])
{
	struct geometry_source const *source = (struct geometry_source const *)context;
	struct structure_bsp const *structure_bsp = source->structure_bsp;
	struct collision_bsp const *collision_bsp;
	struct collision_vertex const *vertices;

	if (structure_bsp->collision_bsp.count <= 0)
	{
		return 0;
	}
	collision_bsp = source_at(source, structure_bsp->collision_bsp.address, 1, sizeof(struct collision_bsp));
	if (!collision_bsp || (long)index >= collision_bsp->vertices.count)
	{
		return 0;
	}
	vertices = source_at(source, collision_bsp->vertices.address, collision_bsp->vertices.count,
		sizeof(struct collision_vertex));
	if (!vertices)
	{
		return 0;
	}
	point[0] = vertices[index].point.x;
	point[1] = vertices[index].point.y;
	point[2] = vertices[index].point.z;

	return 1;
}

/* a decode's block: within the budget, in the heap (the C library's: any
thread; never drawn from, so not the contiguous memory the drawn need) */
static void *geometry_allocate(
	void *context,
	size_t size)
{
	void *block;

	(void)context;
	if (size > MAXIMUM_STRUCTURE_GEOMETRY_BYTES || !slots_budget_take(&structure_geometry_slots, (unsigned long)size))
	{
		return NULL;
	}
	block = malloc(size);
	if (!block)
	{
		slots_budget_give(&structure_geometry_slots, (unsigned long)size);
	}

	return block;
}

static void geometry_release(
	void *context,
	void *block,
	size_t size)
{
	(void)context;
	free(block);
	slots_budget_give(&structure_geometry_slots, (unsigned long)size);

	return;
}

/* a bsp's sections read (inflated and hashed in one pass: mod_sidecars.c)
and decoded against its source: any thread (the slot decoding, its source
set). The slot's result and why */
static void slot_decode(
	struct geometry_slots *slots,
	struct geometry_slot *slot,
	short structure_bsp_index)
{
	struct structure_geometry_stock stock;
	unsigned long long sizes[2];
	unsigned char *sections[2] = { NULL, NULL };
	unsigned long taken = 0;
	unsigned long start = structure_geometry_milliseconds();
	short index;

	slot->result = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
	slot->sidecar_result = MAP_SIDECAR_OK;
	slot->why = NULL;
	if (!mod_sidecars_section_size(structure_bsp_index, MAP_SIDECAR_GEOM, &sizes[0]) ||
		!mod_sidecars_section_size(structure_bsp_index, MAP_SIDECAR_LMUV, &sizes[1]))
	{
		slot->why = "it has no GEOM and LMUV for it";
		return;
	}
	if (sizes[0] > MAXIMUM_STRUCTURE_SECTION_BYTES || sizes[1] > MAXIMUM_STRUCTURE_SECTION_BYTES ||
		!slots_budget_take(slots, (unsigned long)(sizes[0] + sizes[1])))
	{
		slot->result = STRUCTURE_GEOMETRY_ERROR_MEMORY;
		slot->why = "its sections are larger than the budget leaves room for";
		return;
	}
	taken = (unsigned long)(sizes[0] + sizes[1]);
	for (index = 0; index < 2; index++)
	{
		sections[index] = (unsigned char *)malloc((size_t)sizes[index] + 1);
		if (!sections[index])
		{
			slot->result = STRUCTURE_GEOMETRY_ERROR_MEMORY;
			goto done;
		}
		/* (stopped within a piece once cancelled: a switch away waits for it) */
		slot->sidecar_result = mod_sidecars_section_read(structure_bsp_index,
			index == 0 ? MAP_SIDECAR_GEOM : MAP_SIDECAR_LMUV, sections[index], &slot->cancel);
		if (slot->sidecar_result == MAP_SIDECAR_ERROR_CANCELLED)
		{
			slot->result = STRUCTURE_GEOMETRY_ERROR_CANCELLED;
			goto done;
		}
		if (slot->sidecar_result != MAP_SIDECAR_OK)
		{
			slot->why = map_sidecar_result_string((enum map_sidecar_result)slot->sidecar_result);
			goto done;
		}
	}
	stock.context = &structure_geometry_globals.sources[structure_bsp_index];
	stock.material = stock_material;
	stock.collision_vertex = stock_collision_vertex;
	stock.allocate = geometry_allocate;
	stock.release = geometry_release;
	stock.cancel = &slot->cancel;
	slot->result = structure_geometry_decode(sections[0], (size_t)sizes[0], sections[1], (size_t)sizes[1], &stock,
		&slot->geometry, &slot->asked);

done:
	free(sections[0]);
	free(sections[1]);
	slots_budget_give(slots, taken);
	slot->milliseconds = structure_geometry_milliseconds() - start;

	return;
}

static void *structure_geometry_thread(
	void *unused)
{
	(void)unused;
	slots_decode(&structure_geometry_slots);

	return NULL;
}

/* a bsp's decode asked of the thread (or, with none or now, made now), from
its copy or where it loads (loaded, the current bsp): FALSE if it has no
source */
static boolean slot_want(
	short structure_bsp_index,
	struct structure_bsp const *loaded,
	boolean now)
{
	struct geometry_slots *slots = &structure_geometry_slots;
	struct geometry_slot *slot = &slots->slots[structure_bsp_index];
	struct geometry_source *source = &structure_geometry_globals.sources[structure_bsp_index];
	struct scenario *scenario = global_scenario_get();
	struct scenario_structure_bsp_reference const *reference;

	if (!scenario || structure_bsp_index >= scenario->structure_bsp_references.count)
	{
		return FALSE;
	}
	reference = TAG_BLOCK_GET_ELEMENT(&scenario->structure_bsp_references, structure_bsp_index,
		struct scenario_structure_bsp_reference);
	slot_wait(slots, slot);
	slot_empty(slots, slot);
	csmemset(source, 0, sizeof(*source));
	if (loaded)
	{
		/* (where it loads: the current bsp) */
		source->direct = TRUE;
		source->structure_bsp = loaded;
		slot->from_loaded = TRUE;
	}
	else
	{
		/* (its copy: an Xbox map's, whose vertices are in it) */
		if (custom_edition_cache_tags_loaded() || !structure_bsp_cache_view_get(reference, &source->view))
		{
			return FALSE;
		}
		source->structure_bsp = source->view.bsp;
	}
	slot_ask(slots, structure_bsp_index, now || !structure_geometry_globals.thread_running);

	return TRUE;
}

/* a page made, of the size its layout uses: in contiguous memory within the
cap, aligned to the power of two it fits (so inside one of the mirror's
segments), else the heap. FALSE if neither has room */
static boolean provided_page_allocate(
	struct provided_page *page)
{
	unsigned long size = (page->used + 0xFFF) & ~0xFFFUL;
	unsigned long alignment = provided_page_alignment(size);

	page->size = size;
	page->block = NULL;
	page->contiguous = FALSE;
	if (size <= MAXIMUM_CONTIGUOUS_STRUCTURE_GEOMETRY_BYTES - structure_geometry_globals.contiguous_bytes)
	{
		page->block = XPhysicalAlloc(size, (unsigned long)-1, alignment, PAGE_READWRITE);
		page->contiguous = page->block != NULL;
	}
	if (page->contiguous)
	{
		structure_geometry_globals.contiguous_bytes += size;
	}
	else
	{
		page->block = malloc(size);
	}

	return page->block != NULL;
}

static void provided_page_free(
	struct provided_page *page)
{
	if (page->contiguous)
	{
		XPhysicalFree(page->block);
		structure_geometry_globals.contiguous_bytes -= page->size;
	}
	else
	{
		free(page->block);
	}
	page->block = NULL;

	return;
}

static void provided_bsp_release(
	struct provided_bsp *bsp)
{
	long index;

	if (!bsp)
	{
		return;
	}
	for (index = 0; bsp->materials && index < bsp->material_count; index++)
	{
		free(bsp->materials[index].parts);
		free(bsp->materials[index].runs);
	}
	for (index = 0; bsp->pages && index < bsp->page_count; index++)
	{
		provided_page_free(&bsp->pages[index]);
	}
	free(bsp->pages);
	free(bsp->buffers);
	free(bsp->materials);
	free(bsp->surface_materials);
	free(bsp);

	return;
}

/* a provided material's runs and parts: its covers (the sidecar's parts of
it, none for the identity's), and the stock part (its own vertices) last;
its triangles in all in *triangle_count */
static boolean provided_material_plan(
	struct provided_material *provided,
	struct provided_buffers *buffers,
	struct structure_material const *material,
	struct structure_geometry_part const *const *parts,
	struct provided_cover *covers,
	long part_count,
	long *triangle_count)
{
	long first_triangle = 0;
	long part_index;

	provided->vertices = &material->vertices;
	provided->lightmap_vertices = &material->lightmap_vertices;
	provided->first_surface_index = material->first_surface_index;
	provided->surface_count = material->surface_count;
	provided->runs = (struct provided_run *)malloc((material->surface_count + 1) * sizeof(*provided->runs));
	provided->parts = (struct provided_part *)calloc(part_count + 1, sizeof(*provided->parts));
	if (!provided->runs || !provided->parts)
	{
		return FALSE;
	}
	provided->part_count = part_count + 1;
	for (part_index = 0; part_index < part_count; part_index++)
	{
		covers[part_index].first_surface = (long)parts[part_index]->first_surface;
		covers[part_index].surface_count = (long)parts[part_index]->surface_count;
		covers[part_index].runs = parts[part_index]->runs;
		covers[part_index].triangle_count = (long)parts[part_index]->triangle_count;
		covers[part_index].far_runs = parts[part_index]->far_runs;
		covers[part_index].spheres = parts[part_index]->spheres;
		covers[part_index].far_distance = parts[part_index]->far_distance;
		provided->parts[part_index].vertices = &buffers[part_index].vertex_buffers[0];
		provided->parts[part_index].lightmap_vertices = &buffers[part_index].vertex_buffers[1];
		provided->parts[part_index].triangles.hardware_format = &buffers[part_index].index_header;
		provided->parts[part_index].first_triangle = first_triangle;
		provided->parts[part_index].vertex_count = (long)parts[part_index]->vertex_count;
		first_triangle += (long)parts[part_index]->triangle_count;
	}
	provided->parts[part_count].vertices = &material->vertices;
	provided->parts[part_count].lightmap_vertices = &material->lightmap_vertices;
	provided->parts[part_count].triangles.hardware_format = &buffers[part_count].index_header;
	provided->parts[part_count].first_triangle = first_triangle;
	provided->parts[part_count].vertex_count = material->vertices.count;

	return provided_material_cover(provided, covers, part_count, triangle_count) && *triangle_count > 0;
}

/* a provided material's stock part's triangles (its surfaces' own, of the
surfaces no part has), at cursor */
static void provided_stock_triangles(
	struct provided_material const *provided,
	struct structure_bsp const *structure_bsp,
	word *cursor)
{
	long part_count = provided->part_count - 1;
	long surface;

	for (surface = 0; surface < provided->surface_count; surface++)
	{
		if (provided->runs[surface].part_index == part_count)
		{
			struct structure_surface const *stock = TAG_BLOCK_GET_ELEMENT(&structure_bsp->surfaces,
				provided->first_surface_index + surface, struct structure_surface);

			*cursor++ = (word)stock->vertex_indices[0];
			*cursor++ = (word)stock->vertex_indices[1];
			*cursor++ = (word)stock->vertex_indices[2];
		}
	}

	return;
}

/* a part's buffers, where its layout put them in the pages: its vertices and
lightmap vertices (vertex_count of them, NULL none: the stock part's are the
material's) and its triangles */
static void provided_buffers_place(
	struct provided_buffers *buffers,
	struct provided_page const *pages,
	long const *page_indices,
	unsigned long const *offsets,
	long vertex_count)
{
	short stream;

	for (stream = 0; vertex_count > 0 && stream < 2; stream++)
	{
		struct vertex_buffer *vertex_buffer = &buffers->vertex_buffers[stream];

		buffers->vertex_headers[stream].Common = D3DCOMMON_TYPE_VERTEXBUFFER | 1;
		buffers->vertex_headers[stream].Data = 0;
		buffers->vertex_headers[stream].Lock = 0;
		IDirect3DVertexBuffer8_Register(&buffers->vertex_headers[stream],
			(byte *)pages[page_indices[stream]].block + offsets[stream]);
		vertex_buffer->type = stream ? _rasterizer_vertex_type_environment_lightmap_compressed :
			_rasterizer_vertex_type_environment_compressed;
		vertex_buffer->count = vertex_count;
		vertex_buffer->offset = 0;
		/* (the decode's vertices it was made from are let go of) */
		vertex_buffer->base_address = NULL;
		vertex_buffer->hardware_format = &buffers->vertex_headers[stream];
	}
	/* (an index buffer's Data is its address, as the Xbox's) */
	buffers->index_header.Common = D3DCOMMON_TYPE_INDEXBUFFER | 1;
	buffers->index_header.Data = (unsigned long)((byte *)pages[page_indices[2]].block + offsets[2]);
	buffers->index_header.Lock = 0;

	return;
}

/* the current bsp provided: from its decode (sidecar), or its own (identity,
geometry NULL); its buffers made (the decode's vertices copied into the
renderer's: their base_address is NULL, the decode let go of after). NULL
(and the why) if it cannot be, all of it */
static struct provided_bsp *provided_bsp_make(
	short structure_bsp_index,
	struct structure_bsp const *structure_bsp,
	struct structure_geometry const *geometry,
	long *from_sidecar,
	char const **why)
{
	long vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_compressed);
	long lightmap_vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_lightmap_compressed);
	struct provided_bsp *bsp = (struct provided_bsp *)calloc(1, sizeof(*bsp));
	uint32_t part_total = geometry ? geometry->part_count : 0;
	struct structure_geometry_part const **parts = NULL;
	struct provided_cover *covers = NULL;
	long *first_material = NULL;
	long *part_material = NULL;
	long *part_counts = NULL;
	long *material_slots = NULL;
	long (*page_indices)[3] = NULL;
	unsigned long (*offsets)[3] = NULL;
	long lightmap_index;
	long material_count = 0;
	long triangle_total = 0;
	long buffer_index;
	long slot;
	uint32_t index;
	boolean success = FALSE;

	*from_sidecar = 0;
	*why = "out of memory";
	if (!bsp)
	{
		return NULL;
	}
	bsp->structure_bsp_index = structure_bsp_index;
	first_material = (long *)malloc((structure_bsp->lightmaps.count + 1) * sizeof(long));
	if (!first_material)
	{
		goto done;
	}
	for (lightmap_index = 0; lightmap_index < structure_bsp->lightmaps.count; lightmap_index++)
	{
		first_material[lightmap_index] = material_count;
		material_count += TAG_BLOCK_GET_ELEMENT(&structure_bsp->lightmaps, lightmap_index,
			struct structure_lightmap)->materials.count;
	}
	bsp->materials = (struct provided_material *)calloc(material_count + 1, sizeof(*bsp->materials));
	bsp->surface_count = structure_bsp->surfaces.count;
	bsp->surface_materials = (long *)malloc((bsp->surface_count + 1) * sizeof(long));
	parts = (struct structure_geometry_part const **)malloc((part_total + 1) * sizeof(*parts));
	covers = (struct provided_cover *)malloc((part_total + 1) * sizeof(*covers));
	part_material = (long *)malloc((part_total + 1) * sizeof(long));
	part_counts = (long *)calloc(material_count + 1, sizeof(long));
	material_slots = (long *)malloc((material_count + 1) * sizeof(long));
	/* (a part's buffers each: the sidecar's parts, and each material's stock
	part; and the pages, at most three arrays each) */
	bsp->buffers = (struct provided_buffers *)calloc(part_total + material_count + 1, sizeof(*bsp->buffers));
	bsp->pages = (struct provided_page *)calloc(3 * (part_total + material_count) + 1, sizeof(*bsp->pages));
	page_indices = (long (*)[3])malloc((part_total + material_count + 1) * sizeof(*page_indices));
	offsets = (unsigned long (*)[3])malloc((part_total + material_count + 1) * sizeof(*offsets));
	if (!bsp->materials || !bsp->surface_materials || !parts || !covers || !part_material || !part_counts ||
		!material_slots || !bsp->buffers || !bsp->pages || !page_indices || !offsets)
	{
		goto done;
	}
	/* (each part's material, by its place among the bsp's; the parts sorted
	by it, in their order) */
	*why = "a part of it names a material the bsp has not";
	for (index = 0; index < part_total; index++)
	{
		struct structure_geometry_part const *part = &geometry->parts[index];

		if ((long)part->lightmap_index >= structure_bsp->lightmaps.count ||
			(long)part->material_index >= TAG_BLOCK_GET_ELEMENT(&structure_bsp->lightmaps, part->lightmap_index,
				struct structure_lightmap)->materials.count)
		{
			goto done;
		}
		part_material[index] = first_material[part->lightmap_index] + (long)part->material_index;
		part_counts[part_material[index]]++;
	}
	for (slot = 0, index = 0; slot < material_count; slot++)
	{
		long count = part_counts[slot];

		part_counts[slot] = (long)index;
		index += (uint32_t)count;
	}
	part_counts[material_count] = (long)part_total;
	for (index = 0; index < part_total; index++)
	{
		parts[part_counts[part_material[index]]++] = &geometry->parts[index];
	}
	for (slot = material_count; slot > 0; slot--)
	{
		part_counts[slot] = part_counts[slot - 1];
	}
	part_counts[0] = 0;
	/* (each material's runs: the bsp's triangles in all) */
	*why = "a material of it is not one its parts can draw";
	buffer_index = 0;
	for (lightmap_index = 0; lightmap_index < structure_bsp->lightmaps.count; lightmap_index++)
	{
		struct structure_lightmap const *lightmap = TAG_BLOCK_GET_ELEMENT(&structure_bsp->lightmaps, lightmap_index,
			struct structure_lightmap);
		long material_index;

		for (material_index = 0; material_index < lightmap->materials.count; material_index++)
		{
			struct structure_material const *material = TAG_BLOCK_GET_ELEMENT(&lightmap->materials, material_index,
				struct structure_material);
			struct provided_material *provided = &bsp->materials[bsp->material_count];
			long material_slot = first_material[lightmap_index] + material_index;
			long count = part_counts[material_slot + 1] - part_counts[material_slot];
			long triangle_count;

			material_slots[bsp->material_count] = material_slot;
			if (!material->vertices.hardware_format || material->surface_count <= 0)
			{
				continue;
			}
			bsp->material_count++;
			if (!provided_material_plan(provided, bsp->buffers + buffer_index, material,
				parts + part_counts[material_slot], covers, count, &triangle_count))
			{
				goto done;
			}
			buffer_index += count + 1;
			triangle_total += triangle_count;
			*from_sidecar += count > 0;
		}
	}
	*why = "its materials' surfaces are not the bsp's";
	if (!provided_bsp_index_surfaces(bsp))
	{
		goto done;
	}
	/* (the pages' layout: each part's vertices, lightmap vertices and
	triangles, in the order the materials and their parts are) */
	if (triangle_total <= 0)
	{
		goto done;
	}
	for (buffer_index = 0, slot = 0; slot < bsp->material_count; slot++)
	{
		struct provided_material const *provided = &bsp->materials[slot];
		long part_index;

		for (part_index = 0; part_index < provided->part_count; part_index++, buffer_index++)
		{
			struct provided_part const *part = &provided->parts[part_index];
			long part_triangles = part_index + 1 < provided->part_count ?
				provided->parts[part_index + 1].first_triangle - part->first_triangle : 0;
			short array;

			if (part_index + 1 == provided->part_count)
			{
				long surface;

				for (surface = 0; surface < provided->surface_count; surface++)
				{
					part_triangles += provided->runs[surface].part_index == part_index;
				}
			}
			for (array = 0; array < 3; array++)
			{
				unsigned long size = array == 2 ? (unsigned long)part_triangles * 3 * sizeof(word) :
					part_index + 1 == provided->part_count ? 0 :
					(unsigned long)part->vertex_count * (array ? lightmap_vertex_size : vertex_size);

				page_indices[buffer_index][array] = size ?
					provided_page_place(bsp->pages, &bsp->page_count, size, &offsets[buffer_index][array]) : NONE;
				if (size && page_indices[buffer_index][array] == NONE)
				{
					*why = "an array of a part of it is larger than a page of the geometry drawn";
					goto done;
				}
			}
		}
	}
	*why = "the renderer has no room for its buffers (contiguous memory or the heap)";
	for (index = 0; index < (uint32_t)bsp->page_count; index++)
	{
		if (!provided_page_allocate(&bsp->pages[index]))
		{
			goto done;
		}
	}
	/* (each part's arrays copied into its pages: the decode's let go of after) */
	for (buffer_index = 0, slot = 0; slot < bsp->material_count; slot++)
	{
		struct provided_material const *provided = &bsp->materials[slot];
		long material_slot = material_slots[slot];
		struct structure_geometry_part const *const *material_parts = parts + part_counts[material_slot];
		long part_index;

		for (part_index = 0; part_index < provided->part_count; part_index++, buffer_index++)
		{
			long const *at = page_indices[buffer_index];

			if (part_index + 1 < provided->part_count)
			{
				struct structure_geometry_part const *part = material_parts[part_index];

				if (at[0] == NONE || at[1] == NONE || at[2] == NONE)
				{
					*why = "a part of it has no vertices or triangles";
					goto done;
				}
				csmemcpy((byte *)bsp->pages[at[0]].block + offsets[buffer_index][0], part->vertices,
					part->vertex_count * vertex_size);
				csmemcpy((byte *)bsp->pages[at[1]].block + offsets[buffer_index][1], part->lightmap_vertices,
					part->vertex_count * lightmap_vertex_size);
				csmemcpy((byte *)bsp->pages[at[2]].block + offsets[buffer_index][2], part->triangles,
					part->triangle_count * 3 * sizeof(word));
				provided_buffers_place(&bsp->buffers[buffer_index], bsp->pages, at, offsets[buffer_index],
					(long)part->vertex_count);
			}
			else if (at[2] != NONE)
			{
				provided_stock_triangles(provided, structure_bsp,
					(word *)((byte *)bsp->pages[at[2]].block + offsets[buffer_index][2]));
				provided_buffers_place(&bsp->buffers[buffer_index], bsp->pages, at, offsets[buffer_index], 0);
			}
		}
	}
	bsp->buffer_count = buffer_index;
	success = TRUE;

done:
	free(first_material);
	free(parts);
	free(covers);
	free(part_material);
	free(part_counts);
	free(material_slots);
	free(page_indices);
	free(offsets);
	if (!success)
	{
		provided_bsp_release(bsp);
		return NULL;
	}

	return bsp;
}

static void counters_say(
	char const *when)
{
	struct structure_geometry_counters const *counters = &structure_geometry_globals.counters;

	error(_error_silent, "structure geometry: counters (%s): bsp %d, %lu views, %lu passes (%lu not kept, at most %lu in a window), %lu draws of them, %lu by the provider in %lu draw calls, %lu fell back; %lu surfaces drawn, %lu of them far",
		when, structure_geometry_globals.structure_bsp_index, counters->views, counters->passes, counters->passes_dropped,
		counters->most_window_passes,
		counters->draws, counters->provider_draws, counters->draw_calls, counters->fallbacks, counters->surfaces,
		counters->far_surfaces);

	return;
}

static void slots_say(void);

/* the current bsp's decode, ready, made into the provider's: the game's
thread, at a switch or a frame's start. The identity's tried once a bsp */
static void provided_take(
	void)
{
	struct geometry_slots *slots = &structure_geometry_slots;
	short structure_bsp_index = structure_geometry_globals.structure_bsp_index;
	struct structure_bsp const *structure_bsp = global_structure_bsp_get();
	struct geometry_slot *slot;
	unsigned long start = structure_geometry_milliseconds();
	char const *leaf = "";
	char const *mod = "";
	char const *why;
	long from_sidecar;

	if (structure_bsp_index == NONE || !structure_bsp || structure_geometry_globals.provided)
	{
		return;
	}
	if (structure_geometry_globals.provider == _provider_identity)
	{
		if (structure_geometry_globals.identity_failed)
		{
			return;
		}
		structure_geometry_globals.provided = provided_bsp_make(structure_bsp_index, structure_bsp, NULL, &from_sidecar,
			&why);
		structure_geometry_globals.identity_failed = !structure_geometry_globals.provided;
		error(_error_silent, "structure geometry: bsp %d drawn by the identity provider: %ld materials%s%s",
			structure_bsp_index, structure_geometry_globals.provided ? structure_geometry_globals.provided->material_count : 0,
			structure_geometry_globals.provided ? "" : ", none: ", structure_geometry_globals.provided ? "" : why);
		return;
	}
	slot = &slots->slots[structure_bsp_index];
	if (slot_state(slots, slot) != _slot_ready)
	{
		return;
	}
	slots_say();
	mod_sidecars_structure_bsp_source(structure_bsp_index, &leaf, &mod);
	structure_geometry_globals.provided = provided_bsp_make(structure_bsp_index, structure_bsp, &slot->geometry,
		&from_sidecar, &why);
	if (!structure_geometry_globals.provided)
	{
		error(_error_silent, "structure geometry: bsp %d drawn as the map has it: map sidecar %s of %s: %s",
			structure_bsp_index, leaf, mod, why);
	}
	else
	{
		error(_error_silent, "structure geometry: bsp %d from map sidecar %s of %s: %ld of its %ld materials from it, made in %lu ms",
			structure_bsp_index, leaf, mod, from_sidecar, structure_geometry_globals.provided->material_count,
			structure_geometry_milliseconds() - start);
	}
	/* (its decode let go of: made into the renderer's buffers, or of no use) */
	slot_empty(slots, slot);

	return;
}

/* the decodes finished on the thread said, the failures once each */
static void slots_say(
	void)
{
	struct geometry_slots *slots = &structure_geometry_slots;
	short index;

	for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
	{
		struct geometry_slot *slot = &slots->slots[index];
		char const *leaf = "";
		char const *mod = "";
		short state = slot_state(slots, slot);

		if ((state != _slot_failed && state != _slot_ready) || slot->said)
		{
			continue;
		}
		slot->said = TRUE;
		mod_sidecars_structure_bsp_source(index, &leaf, &mod);
		if (state == _slot_ready)
		{
			error(_error_silent, "structure geometry: bsp %d decoded from map sidecar %s of %s: %lu parts (%lu left out), %llu vertices (%llu split at lightmap seams, %llu seams kept), %llu triangles, in %lu ms (%lu KB)",
				index, leaf, mod, (unsigned long)slot->geometry.part_count, (unsigned long)slot->geometry.parts_skipped,
				(unsigned long long)slot->geometry.vertex_count, (unsigned long long)slot->geometry.seams_split,
				(unsigned long long)slot->geometry.seams_kept, (unsigned long long)slot->geometry.triangle_count,
				slot->milliseconds, (unsigned long)(slot->asked / 1024));
		}
		else
		{
			error(_error_silent, "structure geometry: bsp %d drawn as the map has it: map sidecar %s of %s: %s", index, leaf,
				mod, slot->why ? slot->why : structure_geometry_result_string(slot->result));
		}
	}

	return;
}

/* the decodes ahead: the bsps the current one switches to (its trigger
volumes' destinations, then the bsps beside it), from their copies; the
others' let go of */
static void slots_ahead(
	void)
{
	struct scenario_bsp_switch_trigger_volume
	{
		short trigger_volume_index;
		short source_structure_bsp_index;
		short destination_structure_bsp_index;
		short cutscene_flag_index;
	};
	struct geometry_slots *slots = &structure_geometry_slots;
	struct scenario *scenario = global_scenario_get();
	short current = structure_geometry_globals.structure_bsp_index;
	boolean wanted[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
	short order[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
	short order_count = 0;
	short index;
	long volume;

	if (!scenario || current == NONE || structure_geometry_globals.provider != _provider_sidecar)
	{
		return;
	}
	csmemset(wanted, 0, sizeof(wanted));
	for (volume = 0; volume < scenario->bsp_switch_trigger_volumes.count; volume++)
	{
		struct scenario_bsp_switch_trigger_volume const *trigger = TAG_BLOCK_GET_ELEMENT(
			&scenario->bsp_switch_trigger_volumes, volume, struct scenario_bsp_switch_trigger_volume);
		short destination = trigger->destination_structure_bsp_index;

		if (trigger->source_structure_bsp_index == current && destination >= 0 &&
			destination < scenario->structure_bsp_references.count && destination < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO &&
			destination != current && !wanted[destination])
		{
			wanted[destination] = TRUE;
			order[order_count++] = destination;
		}
	}
	for (index = current - 1; index <= current + 1; index += 2)
	{
		if (index >= 0 && index < scenario->structure_bsp_references.count && index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO &&
			!wanted[index])
		{
			wanted[index] = TRUE;
			order[order_count++] = index;
		}
	}
	/* (decodes of others kept while they take no more than half the budget,
	for a switch back; past it, the oldest asked for let go of first) */
	slots_let_go(slots, current, wanted);
	for (index = 0; index < order_count; index++)
	{
		if (slot_state(slots, &slots->slots[order[index]]) == _slot_empty)
		{
			slot_want(order[index], NULL, FALSE);
		}
	}

	return;
}

static void structure_geometry_stop(
	void)
{
	struct geometry_slots *slots = &structure_geometry_slots;
	short index;

	if (structure_geometry_globals.thread_running)
	{
		slots_stop(slots);
		pthread_join(structure_geometry_globals.thread, NULL);
		structure_geometry_globals.thread_running = FALSE;
		pthread_mutex_lock(&slots->lock);
		slots->stopping = FALSE;
		pthread_mutex_unlock(&slots->lock);
	}
	for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
	{
		slot_empty(slots, &slots->slots[index]);
	}

	return;
}

/* a draw of a pass's triangles from a provided material's part (context:
the draw's streams) */
static void provided_draw(
	void *context,
	struct provided_material const *provided,
	long part_index,
	long first_triangle,
	long triangle_count)
{
	struct provided_part const *part = &provided->parts[part_index];
	short streams = *(short const *)context;
	short stream;

	for (stream = 0; stream < (streams ? 2 : 1); stream++)
	{
		struct vertex_buffer const *vertex_buffer = provided_stream_buffer(part, streams, stream);

		IDirect3DDevice8_SetStreamSource(global_d3d_device, stream,
			(IDirect3DVertexBuffer8 *)vertex_buffer->hardware_format,
			rasterizer_geometry_get_vertex_size(vertex_buffer->type));
	}
	IDirect3DDevice8_SetIndices(global_d3d_device, (D3DIndexBuffer *)part->triangles.hardware_format, 0);
	first_triangle -= part->first_triangle;
	while (triangle_count > 0)
	{
		long count = MIN(triangle_count, MAXIMUM_TRIANGLES_PER_DRAW);

		IDirect3DDevice8_DrawIndexedPrimitive(global_d3d_device, D3DPT_TRIANGLELIST, 0, part->vertex_count,
			NUMBER_OF_VERTICES_PER_TRIANGLE * first_triangle, count);
		first_triangle += count;
		triangle_count -= count;
	}

	return;
}

/* ---------- public code */

void structure_geometry_structure_bsp_loaded(
	short structure_bsp_index,
	struct structure_bsp const *structure_bsp,
	boolean first_of_map)
{
	struct geometry_slots *slots = &structure_geometry_slots;
	struct geometry_slot *slot;
	struct scenario_structure_bsp_reference const *reference;
	struct structure_bsp_cache_view view;
	char const *leaf;
	char const *mod;
	short state;

	if (first_of_map)
	{
		/* (latched for the map) */
		structure_geometry_map_unloaded();
		structure_geometry_globals.provider = provider_setting();
		if (structure_geometry_globals.provider == _provider_sidecar)
		{
			structure_geometry_globals.thread_running = !pthread_create(&structure_geometry_globals.thread, NULL,
				structure_geometry_thread, NULL);
			if (!structure_geometry_globals.thread_running)
			{
				error(_error_silent, "structure geometry: no thread to decode on; the game's decodes as each bsp loads");
			}
		}
	}
	if (structure_geometry_globals.provider == _provider_none || !structure_bsp || structure_bsp_index < 0 ||
		structure_bsp_index >= MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO)
	{
		return;
	}
	structure_geometry_globals.structure_bsp_index = structure_bsp_index;
	structure_geometry_globals.identity_failed = FALSE;
	csmemset(&structure_geometry_globals.counters, 0, sizeof(structure_geometry_globals.counters));
	if (structure_geometry_globals.provider == _provider_sidecar &&
		mod_sidecars_structure_bsp_source(structure_bsp_index, &leaf, &mod))
	{
		slot = &slots->slots[structure_bsp_index];
		state = slot_state(slots, slot);
		reference = TAG_BLOCK_GET_ELEMENT(&global_scenario_get()->structure_bsp_references, structure_bsp_index,
			struct scenario_structure_bsp_reference);
		/* (the map's first: decoded now, under the loading screen; at a switch,
		one not ready or asked for is asked for first, taken at a frame's
		start once it is: from its copy, or with none where it loads) */
		if (!first_of_map)
		{
			error(_error_silent, "structure geometry: bsp %d switched to at tick %ld: its decode %s", structure_bsp_index,
				game_time_get(),
				state == _slot_ready ? "ready" : state == _slot_decoding ? "being made" :
				state == _slot_wanted ? "asked for" : state == _slot_failed ? "failed" : "asked for now");
		}
		if (first_of_map || state == _slot_empty ||
			(state == _slot_failed && slot->result == STRUCTURE_GEOMETRY_ERROR_MEMORY))
		{
			slot_want(structure_bsp_index, custom_edition_cache_tags_loaded() ||
				!structure_bsp_cache_view_get(reference, &view) ? structure_bsp : NULL, first_of_map);
		}
		slot_prefer(slots, slot, ~0UL);
		slots_say();
	}
	provided_take();
	slots_ahead();

	return;
}

void structure_geometry_structure_bsp_unloaded(
	void)
{
	if (structure_geometry_globals.provided || structure_geometry_globals.counters.passes)
	{
		counters_say("bsp unloaded");
	}
	provided_bsp_release(structure_geometry_globals.provided);
	structure_geometry_globals.provided = NULL;
	structure_geometry_globals.active = FALSE;
	provided_passes_window(&structure_geometry_globals.passes);
	/* (a decode that reads the bsp where it loads stops: it goes) */
	slots_unload(&structure_geometry_slots);
	structure_geometry_globals.structure_bsp_index = NONE;

	return;
}

void structure_geometry_map_unloaded(
	void)
{
	if (structure_geometry_globals.provider != _provider_none &&
		(structure_geometry_globals.provided || structure_geometry_globals.counters.passes))
	{
		counters_say("map unloaded");
	}
	structure_geometry_stop();
	provided_bsp_release(structure_geometry_globals.provided);
	structure_geometry_globals.provided = NULL;
	structure_geometry_globals.active = FALSE;
	structure_geometry_globals.traced = FALSE;
	structure_geometry_globals.identity_failed = FALSE;
	free(structure_geometry_globals.passes.passes);
	free(structure_geometry_globals.passes.surfaces);
	csmemset(&structure_geometry_globals.passes, 0, sizeof(structure_geometry_globals.passes));
	csmemset(structure_geometry_globals.sources, 0, sizeof(structure_geometry_globals.sources));
	structure_geometry_globals.structure_bsp_index = NONE;
	structure_geometry_globals.provider = _provider_none;
	structure_geometry_globals.contiguous_bytes = 0;
	structure_geometry_globals.level_stamp = 0;
	csmemset(&structure_geometry_globals.counters, 0, sizeof(structure_geometry_globals.counters));

	return;
}

void structure_geometry_frame_begin(
	void)
{
	boolean traced;

	if (structure_geometry_globals.provider == _provider_none)
	{
		return;
	}
	slots_say();
	/* (a decode ready since the switch: taken now, between frames; one that
	found no room within the budget, the others' kept ahead taking it, asked
	for again once they are let go of) */
	if (!structure_geometry_globals.provided && structure_geometry_globals.structure_bsp_index != NONE)
	{
		short current = structure_geometry_globals.structure_bsp_index;
		struct geometry_slot *slot = &structure_geometry_slots.slots[current];
		struct structure_bsp_cache_view view;

		provided_take();
		if (structure_geometry_globals.provider == _provider_sidecar &&
			slot_state(&structure_geometry_slots, slot) == _slot_failed &&
			slot->result == STRUCTURE_GEOMETRY_ERROR_MEMORY && slots_make_room(&structure_geometry_slots, current))
		{
			error(_error_silent, "structure geometry: bsp %d had no room within the budget: the other decodes let go of, it is asked for again",
				current);
			slot_want(current, custom_edition_cache_tags_loaded() || !structure_bsp_cache_view_get(
				TAG_BLOCK_GET_ELEMENT(&global_scenario_get()->structure_bsp_references, current,
					struct scenario_structure_bsp_reference), &view) ? global_structure_bsp_get() : NULL, FALSE);
		}
	}
	structure_geometry_globals.active = provided_active(structure_geometry_globals.provider,
		structure_geometry_globals.provided != NULL, lt_lights_pass_on(), &traced);
	if (traced != structure_geometry_globals.traced)
	{
		error(_error_silent, traced ?
			"structure geometry: the sidecar's is not drawn while the ray-traced lighting is (its traced scene reads the map's)" :
			"structure geometry: the ray-traced lighting off: the sidecar's is drawn");
		structure_geometry_globals.traced = traced;
	}
	if (++structure_geometry_globals.frames % COUNTERS_FRAMES == 0 && structure_geometry_globals.provided)
	{
		counters_say("frames");
	}

	return;
}

void structure_geometry_window_begin(
	void)
{
	provided_passes_window(&structure_geometry_globals.passes);

	return;
}

void structure_geometry_view_begin(
	short window_index,
	short kind,
	struct render_camera const *camera)
{
	real zoom;

	if (!structure_geometry_globals.active)
	{
		return;
	}
	/* (each view its own levels' hysteresis; the levels chosen once a view,
	from its camera and zoom, so that every pass of it draws the same) */
	zoom = tangent(camera->vertical_field_of_view * 0.5f) / tangent(REFERENCE_FIELD_OF_VIEW * 0.5f);
	structure_geometry_globals.counters.views++;
	structure_geometry_globals.level_stamp++;
	structure_geometry_globals.level_view = (short)(((window_index & 3) << 2) | (kind & 3));
	structure_geometry_globals.level_camera = camera->position;
	/* (a wider view than the reference never draws far nearer) */
	structure_geometry_globals.level_scale = zoom > 0.f && zoom < 1.f ? zoom : 1.f;

	return;
}

void structure_geometry_pass_surfaces(
	long dynamic_triangles_index,
	long const *surface_indices,
	long surface_count)
{
	if (!structure_geometry_globals.active || dynamic_triangles_index == NONE || surface_count <= 0)
	{
		return;
	}
	structure_geometry_globals.counters.passes++;
	/* (out of memory: the pass is drawn as the map has it, counted, and said
	once a bsp) */
	if (!provided_passes_add(&structure_geometry_globals.passes, dynamic_triangles_index, surface_indices, surface_count) &&
		!structure_geometry_globals.counters.passes_dropped++)
	{
		error(_error_silent, "structure geometry: bsp %d: a pass's surfaces not kept (out of memory): drawn as the map has it",
			structure_geometry_globals.structure_bsp_index);
	}
	structure_geometry_globals.counters.most_window_passes = MAX(structure_geometry_globals.counters.most_window_passes,
		(unsigned long)structure_geometry_globals.passes.pass_count);

	return;
}

boolean structure_geometry_draw(
	long dynamic_triangles_index,
	long first_triangle_index,
	long triangle_count,
	struct vertex_buffer const *vertex_buffer0,
	struct vertex_buffer const *vertex_buffer1)
{
	struct provided_material const *provided;
	long const *surfaces;
	long draws;
	long far = 0;
	short streams;

	if (!structure_geometry_globals.active || dynamic_triangles_index == NONE || !vertex_buffer0 || !global_d3d_device)
	{
		return FALSE;
	}
	/* (the window's pass of these triangles) */
	surfaces = provided_passes_find(&structure_geometry_globals.passes, dynamic_triangles_index, first_triangle_index,
		triangle_count);
	if (!surfaces)
	{
		return FALSE;
	}
	structure_geometry_globals.counters.draws++;
	provided = provided_material_of(structure_geometry_globals.provided, surfaces[0]);
	streams = provided ? provided_streams(provided, vertex_buffer0, vertex_buffer1) : NONE;
	if (streams != NONE)
	{
		if (!structure_geometry_globals.level_stamp)
		{
			/* (a view not begun: the screen's) */
			structure_geometry_view_begin(render.window_index, 0, &render.camera);
		}
		far = provided_levels(structure_geometry_globals.provided, surfaces, 0, triangle_count,
			&structure_geometry_globals.level_camera, structure_geometry_globals.level_scale,
			structure_geometry_globals.level_stamp, structure_geometry_globals.level_view);
	}
	draws = streams != NONE ? provided_draws(structure_geometry_globals.provided, surfaces, 0, triangle_count,
		provided_draw, &streams) : NONE;
	if (draws == NONE)
	{
		structure_geometry_globals.counters.fallbacks++;
		return FALSE;
	}
	structure_geometry_globals.counters.provider_draws++;
	structure_geometry_globals.counters.draw_calls += draws;
	structure_geometry_globals.counters.surfaces += triangle_count;
	structure_geometry_globals.counters.far_surfaces += far;

	return TRUE;
}
