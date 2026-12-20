/*
STRUCTURE_GEOMETRY_PLAN.C (test)

The structure geometry provider's plan (port/linux/game/structure_geometry.c),
taken from the source by test_structure_geometry_plan.py (under_test.inc): which
triangles of a material each surface draws (a sidecar's parts, then the
material's own triangle of each surface no part has: the identity's every
surface), the material of each surface, the streams of a draw, and the draws
of a pass's triangles, one a run of surfaces that follow on in a part, never
across a surface the pass left out; each surface's level (near or far),
chosen once a stamp by the camera's distance, with its hysteresis and the
view's zoom, and the draws of the levels chosen; two views in a frame, each
with its own hysteresis; a rasterizer window's passes by their dynamic
triangles' index (grown, the last of an index, none of a window before); the
pages of the geometry drawn (first fit, none past a page, each aligned inside
a mirror segment); and the ray-traced lighting's gate.
*/

#include "harness.h"
#include <math.h>
#include <stdint.h>

#define csmemset memset
#define csmemcpy memcpy

/* the renderer's buffers, as the plan reads them (their addresses alone) */
struct vertex_buffer
{
	short type;
	long count;
	void *hardware_format;
};

struct triangle_buffer
{
	void *hardware_format;
};

#include "under_test.inc"

/* a bsp of one material of one surface, a far level's: two near triangles,
one far, the sphere about it of radius 1 at the origin, its distance 10 (far
past 12 once near, back near under 10) */
static struct provided_run view_runs[1];
static struct provided_part view_parts[1];
static struct provided_material view_material;
static long view_surface_materials[1];
static struct provided_bsp view_bsp;

static void view_bsp_make(void)
{
	memset(view_runs, 0, sizeof(view_runs));
	view_runs[0].triangle_count = 2;
	view_runs[0].far_first_triangle = 2;
	view_runs[0].far_triangle_count = 1;
	view_runs[0].sphere[3] = 1.f;
	view_runs[0].far_distance = 10.f;
	memset(&view_material, 0, sizeof(view_material));
	view_material.surface_count = 1;
	view_material.runs = view_runs;
	view_material.parts = view_parts;
	view_material.part_count = 1;
	memset(&view_bsp, 0, sizeof(view_bsp));
	view_bsp.material_count = 1;
	view_bsp.materials = &view_material;
	view_bsp.surface_count = 1;
	view_bsp.surface_materials = view_surface_materials;
	view_surface_materials[0] = 0;
}

/* the level of the surface in a view (its stamp) with the camera at x */
static boolean view_far(unsigned long stamp, short view, real x)
{
	real_point3d camera = { 0.f, 0.f, 0.f };
	long surfaces[1] = { 0 };

	camera.x = x;
	return provided_levels(&view_bsp, surfaces, 0, 1, &camera, 1.f, stamp, view) == 1;
}

/* the draws a plan makes: (material, part, first triangle, count) */
struct recorded
{
	struct provided_material const *material;
	long part_index;
	long first;
	long count;
};

static struct recorded draws[64];
static long draw_count;

static void record(void *context, struct provided_material const *provided, long part_index, long first_triangle,
	long triangle_count)
{
	(void)context;
	if (draw_count < 64)
	{
		draws[draw_count].material = provided;
		draws[draw_count].part_index = part_index;
		draws[draw_count].first = first_triangle;
		draws[draw_count].count = triangle_count;
	}
	draw_count++;
}

/* three materials of a bsp of 11 surfaces: material 0 has surfaces 1 to 4, a
sidecar part over its surfaces 1 and 2 (3 and 2 triangles) and another over
its surface 3 (4 triangles), its surface 0 the stock part's; materials 1 and
2 have surfaces 5 to 7 and 8 to 10, no part (as the identity's) */
static struct vertex_buffer vertices[3][2];
static struct provided_run runs0[4], runs1[3], runs2[3];
static struct provided_part parts0[3], parts1[1], parts2[1];
static struct provided_material materials[3];
static long surface_materials[11];
static struct provided_bsp bsp;
static uint32_t part_a_runs[] = { 0, 3, 5 };
static uint32_t part_b_runs[] = { 0, 4 };

static void bsp_make(void)
{
	struct provided_cover covers[2];
	long triangles = 0;

	memset(materials, 0, sizeof(materials));
	materials[0].vertices = &vertices[0][0];
	materials[0].lightmap_vertices = &vertices[0][1];
	materials[0].first_surface_index = 1;
	materials[0].surface_count = 4;
	materials[0].runs = runs0;
	materials[0].parts = parts0;
	materials[0].part_count = 3;
	materials[1].vertices = &vertices[1][0];
	materials[1].lightmap_vertices = &vertices[1][1];
	materials[1].first_surface_index = 5;
	materials[1].surface_count = 3;
	materials[1].runs = runs1;
	materials[1].parts = parts1;
	materials[1].part_count = 1;
	materials[2] = materials[1];
	materials[2].vertices = &vertices[2][0];
	materials[2].lightmap_vertices = &vertices[2][1];
	materials[2].first_surface_index = 8;
	materials[2].runs = runs2;
	materials[2].parts = parts2;
	covers[0].first_surface = 1;
	covers[0].surface_count = 2;
	covers[0].runs = part_a_runs;
	covers[0].triangle_count = 5;
	covers[1].first_surface = 3;
	covers[1].surface_count = 1;
	covers[1].runs = part_b_runs;
	covers[1].triangle_count = 4;
	covers[0].far_runs = covers[1].far_runs = NULL;
	covers[0].spheres = covers[1].spheres = NULL;
	covers[0].far_distance = covers[1].far_distance = 0.f;
	CHECK(provided_material_cover(&materials[0], covers, 2, &triangles), "material 0 not covered");
	CHECK(triangles == 10, "material 0 has %ld triangles, not 5 + 4 + 1", triangles);
	CHECK(provided_material_cover(&materials[1], covers, 0, &triangles), "material 1 not covered");
	CHECK(triangles == 3, "material 1 has %ld triangles, not its 3 surfaces'", triangles);
	CHECK(provided_material_cover(&materials[2], covers, 0, &triangles), "material 2 not covered");
	bsp.material_count = 3;
	bsp.materials = materials;
	bsp.surface_count = 11;
	bsp.surface_materials = surface_materials;
	CHECK(provided_bsp_index_surfaces(&bsp), "the surfaces not indexed");
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	bsp_make();
	/* each surface's run: a part's at its place among the parts' triangles,
	the stock part's after them, one triangle each, in order (the identity's:
	surface s its triangle s) */
	CASE("runs")
	{
		long expected0[4][3] = { { 2, 9, 1 }, { 0, 0, 3 }, { 0, 3, 2 }, { 1, 5, 4 } };
		long expected1[3][3] = { { 0, 0, 1 }, { 0, 1, 1 }, { 0, 2, 1 } };
		long surface;

		for (surface = 0; surface < 4; surface++)
		{
			CHECK(runs0[surface].part_index == expected0[surface][0] && runs0[surface].first_triangle == expected0[surface][1] &&
				runs0[surface].triangle_count == expected0[surface][2], "material 0's surface %ld: part %ld, %ld + %ld", surface,
				runs0[surface].part_index, runs0[surface].first_triangle, runs0[surface].triangle_count);
		}
		for (surface = 0; surface < 3; surface++)
		{
			CHECK(runs1[surface].part_index == expected1[surface][0] && runs1[surface].first_triangle == expected1[surface][1] &&
				runs1[surface].triangle_count == expected1[surface][2], "the identity's surface %ld: part %ld, %ld + %ld",
				surface, runs1[surface].part_index, runs1[surface].first_triangle, runs1[surface].triangle_count);
		}
		return 0;
	}
	/* a surface in two parts, or a part past the material's surfaces, is refused */
	CASE("two-parts-refused")
	{
		struct provided_cover covers[2];
		long triangles;

		covers[0].first_surface = 0;
		covers[0].surface_count = 2;
		covers[0].runs = part_a_runs;
		covers[0].triangle_count = 5;
		covers[1].first_surface = 1;
		covers[1].surface_count = 1;
		covers[1].runs = part_b_runs;
		covers[1].triangle_count = 4;
		covers[0].far_runs = covers[1].far_runs = NULL;
		covers[0].spheres = covers[1].spheres = NULL;
		covers[0].far_distance = covers[1].far_distance = 0.f;
		CHECK(!provided_material_cover(&materials[0], covers, 2, &triangles), "surface 1 in two parts was taken");
		{
			struct provided_material wider = materials[0];
			struct provided_run room[8];
			long index;

			for (index = 0; index < 8; index++)
				room[index].part_index = NONE;
			wider.runs = room;
			covers[0].first_surface = 3;
			covers[0].surface_count = 2;
			CHECK(!provided_material_cover(&wider, covers, 1, &triangles), "a part past the surfaces was taken");
		}
		return 0;
	}
	/* each surface's material; none for one no material has, or past the bsp's */
	CASE("materials")
	{
		CHECK(provided_material_of(&bsp, 0) == NULL, "surface 0 has a material");
		CHECK(provided_material_of(&bsp, 1) == &materials[0] && provided_material_of(&bsp, 4) == &materials[0],
			"material 0's surfaces not its");
		CHECK(provided_material_of(&bsp, 5) == &materials[1] && provided_material_of(&bsp, 7) == &materials[1],
			"material 1's surfaces not its");
		CHECK(provided_material_of(&bsp, 8) == &materials[2] && provided_material_of(&bsp, 10) == &materials[2],
			"material 2's surfaces not its");
		CHECK(provided_material_of(&bsp, 11) == NULL && provided_material_of(&bsp, -1) == NULL, "a surface past the bsp's");
		materials[1].first_surface_index = 4;
		CHECK(!provided_bsp_index_surfaces(&bsp), "two materials of a surface were indexed");
		return 0;
	}
	/* the streams: the vertices alone, twice, or with the lightmap vertices;
	none for another's vertices; and each stream's buffer of a part */
	CASE("streams")
	{
		struct provided_part part;

		memset(&part, 0, sizeof(part));
		CHECK(provided_streams(&materials[0], &vertices[0][0], NULL) == 0, "one stream");
		CHECK(provided_streams(&materials[0], &vertices[0][0], &vertices[0][0]) == 1, "the vertices twice");
		CHECK(provided_streams(&materials[0], &vertices[0][0], &vertices[0][1]) == 2, "with the lightmap vertices");
		CHECK(provided_streams(&materials[0], &vertices[1][0], NULL) == NONE, "another's vertices");
		CHECK(provided_streams(&materials[0], &vertices[0][0], &vertices[1][1]) == NONE, "another's lightmap vertices");
		part.vertices = &vertices[2][0];
		part.lightmap_vertices = &vertices[2][1];
		CHECK(provided_stream_buffer(&part, 2, 0) == &vertices[2][0], "stream 0 not the vertices");
		CHECK(provided_stream_buffer(&part, 2, 1) == &vertices[2][1], "stream 1 not the lightmap vertices");
		CHECK(provided_stream_buffer(&part, 1, 1) == &vertices[2][0], "stream 1 not the vertices again");
		return 0;
	}
	/* a pass's triangles, a surface each (the bsp's surfaces: material 0's
	are 1 to 4, its own 0 to 3) */
	CASE("draws")
	{
		/* the pass's: 2, 3, 4 (material 0's 1 and 2 in part 0, 3 in part 1) | 1 (its stock part's), 5, 6 (material
		1's) | 2, 4 (3 left out) | 0 (no material's) | 5, 7 (6 left out) | 5, 6, 10 (material 2's 10 its triangle
		2, after material 1's 0 and 1) */
		long surfaces[] = { 2, 3, 4, 1, 5, 6, 2, 4, 0, 5, 7, 5, 6, 10 };
		long count;

		draw_count = 0;
		count = provided_draws(&bsp, surfaces, 0, 3, record, NULL);
		CHECK(count == 2 && draw_count == 2, "surfaces 1, 2, 3 of material 0: %ld draws", count);
		CHECK(draws[0].material == &materials[0] && draws[0].part_index == 0 && draws[0].first == 0 && draws[0].count == 5,
			"part 0's surfaces 1 and 2 in one draw: part %ld, %ld + %ld", draws[0].part_index, draws[0].first,
			draws[0].count);
		CHECK(draws[1].part_index == 1 && draws[1].first == 5 && draws[1].count == 4, "part 1's surface 3");
		/* (material 1's two surfaces, the identity's: one draw of 2) */
		draw_count = 0;
		count = provided_draws(&bsp, surfaces, 4, 2, record, NULL);
		CHECK(count == 1 && draws[0].material == &materials[1] && draws[0].first == 0 && draws[0].count == 2,
			"the identity's surfaces 5 and 6: %ld draws", count);
		/* (material 0's 1 and 3: the run of 2 between them not drawn) */
		draw_count = 0;
		count = provided_draws(&bsp, surfaces, 6, 2, record, NULL);
		CHECK(count == 2 && draws[0].first == 0 && draws[0].count == 3 && draws[1].first == 5 && draws[1].count == 4,
			"surfaces 1 and 3, 2 left out, drawn as %ld draws", count);
		/* a coalesced draw across both materials: each its own */
		draw_count = 0;
		count = provided_draws(&bsp, surfaces, 3, 3, record, NULL);
		CHECK(count == 2 && draws[0].material == &materials[0] && draws[0].part_index == 2 && draws[0].first == 9 &&
			draws[1].material == &materials[1] && draws[1].count == 2, "a draw across two materials: %ld draws", count);
		/* a surface no material has: nothing drawn, the stock's draw */
		draw_count = 0;
		CHECK(provided_draws(&bsp, surfaces, 7, 2, record, NULL) == NONE && draw_count == 0,
			"surface 0, no material's, was drawn");
		/* the identity's 5 and 7: two draws, its triangle 1 (surface 6) not drawn */
		draw_count = 0;
		count = provided_draws(&bsp, surfaces, 9, 2, record, NULL);
		CHECK(count == 2 && draws[0].first == 0 && draws[0].count == 1 && draws[1].first == 2 && draws[1].count == 1,
			"surfaces 5 and 7, 6 left out: %ld draws", count);
		/* material 2's triangle 2 follows material 1's 0 and 1 in number, not in buffer: its own draw */
		draw_count = 0;
		count = provided_draws(&bsp, surfaces, 11, 3, record, NULL);
		CHECK(count == 2 && draws[0].material == &materials[1] && draws[0].count == 2 && draws[1].material == &materials[2],
			"material 2's surface drawn with material 1's: %ld draws", count);
		return 0;
	}
	/* the levels: a material of 4 surfaces; a sidecar part over its surface
	3 (one triangle, 0, no far level), then one over 0 and 1 (2 near
	triangles each, 1 to 4, and a far one each, 5 and 6; their spheres at the
	origin and at x 100, radius 5; its distance 10); surface 2 its stock
	part's (triangle 7, never far) */
	CASE("levels")
	{
		static uint32_t plain_runs[] = { 0, 1 };
		static uint32_t near_runs[] = { 0, 2, 4 };
		static uint32_t far_runs[] = { 4, 1, 5, 1 };
		static float spheres[] = { 0.f, 0.f, 0.f, 5.f, 100.f, 0.f, 0.f, 5.f };
		struct provided_run level_runs[4];
		struct provided_part level_parts[3];
		struct provided_material material;
		long level_surfaces[4];
		struct provided_bsp level_bsp;
		struct provided_cover covers[2];
		real_point3d camera = { 0.f, 0.f, 0.f };
		long surfaces[] = { 0, 1, 2, 3 };
		long triangles = 0;
		long count;

		memset(&material, 0, sizeof(material));
		material.vertices = &vertices[0][0];
		material.first_surface_index = 0;
		material.surface_count = 4;
		material.runs = level_runs;
		material.parts = level_parts;
		material.part_count = 3;
		covers[0].first_surface = 3;
		covers[0].surface_count = 1;
		covers[0].runs = plain_runs;
		covers[0].triangle_count = 1;
		covers[0].far_runs = NULL;
		covers[0].spheres = NULL;
		covers[0].far_distance = 0.f;
		covers[1].first_surface = 0;
		covers[1].surface_count = 2;
		covers[1].runs = near_runs;
		covers[1].triangle_count = 6;
		covers[1].far_runs = far_runs;
		covers[1].spheres = spheres;
		covers[1].far_distance = 10.f;
		CHECK(provided_material_cover(&material, covers, 2, &triangles) && triangles == 8, "not covered: %ld", triangles);
		CHECK(level_runs[0].first_triangle == 1 && level_runs[1].far_first_triangle == 6 &&
			level_runs[1].far_triangle_count == 1 && level_runs[2].far_first_triangle == 7 &&
			level_runs[2].far_triangle_count == 1 && level_runs[2].sphere[3] < 0.f && level_runs[3].sphere[3] < 0.f &&
			level_runs[3].far_first_triangle == 0 && level_runs[3].far_triangle_count == 1,
			"the far runs: surface 1 %ld + %ld, the stock part's %ld + %ld", level_runs[1].far_first_triangle,
			level_runs[1].far_triangle_count, level_runs[2].far_first_triangle, level_runs[2].far_triangle_count);
		memset(&level_bsp, 0, sizeof(level_bsp));
		level_bsp.material_count = 1;
		level_bsp.materials = &material;
		level_bsp.surface_count = 4;
		level_bsp.surface_materials = level_surfaces;
		CHECK(provided_bsp_index_surfaces(&level_bsp), "the surfaces not indexed");
		/* the camera at the origin: surface 0 near, 1 (90 away past its
		radius, past 12) far, 2 (the stock part's) and 3 (no far level) never */
		CHECK(provided_levels(&level_bsp, surfaces, 0, 4, &camera, 1.f, 1, 0) == 1, "not one far at the origin");
		CHECK(!level_runs[0].far && level_runs[1].far && !level_runs[2].far && !level_runs[3].far,
			"the levels at the origin");
		draw_count = 0;
		count = provided_draws(&level_bsp, surfaces, 0, 2, record, NULL);
		CHECK(count == 2 && draws[0].first == 1 && draws[0].count == 2 && draws[1].first == 6 && draws[1].count == 1,
			"surface 0 near and 1 far: %ld draws, %ld + %ld, %ld + %ld", count, draws[0].first, draws[0].count,
			draws[1].first, draws[1].count);
		/* the same stamp: the levels kept, wherever the camera is now */
		camera.x = 1000.f;
		provided_levels(&level_bsp, surfaces, 0, 4, &camera, 1.f, 1, 0);
		CHECK(!level_runs[0].far, "a level chosen again within its stamp");
		/* both far: their far triangles follow on, one draw; the part
		without a far level drawn as it is */
		CHECK(provided_levels(&level_bsp, surfaces, 0, 4, &camera, 1.f, 2, 0) == 2, "not two far at x 1000");
		CHECK(level_runs[0].far && level_runs[1].far, "far from both at x 1000");
		draw_count = 0;
		count = provided_draws(&level_bsp, surfaces, 0, 2, record, NULL);
		CHECK(count == 1 && draws[0].first == 5 && draws[0].count == 2, "both far: %ld draws, %ld + %ld", count,
			draws[0].first, draws[0].count);
		draw_count = 0;
		count = provided_draws(&level_bsp, surfaces, 3, 1, record, NULL);
		CHECK(count == 1 && draws[0].part_index == 0 && draws[0].first == 0 && draws[0].count == 1,
			"the part without a far level: %ld + %ld", draws[0].first, draws[0].count);
		/* the hysteresis: surface 0 at 11 past its radius (between 10 and
		12) stays far once far, and stays near once near; at 13 it goes far;
		at 9 near */
		camera.x = 16.f;
		provided_levels(&level_bsp, surfaces, 0, 1, &camera, 1.f, 3, 0);
		CHECK(level_runs[0].far, "far at 11 went near (10 is the way back)");
		camera.x = 14.f;
		provided_levels(&level_bsp, surfaces, 0, 1, &camera, 1.f, 4, 0);
		CHECK(!level_runs[0].far, "far at 9 stayed far");
		camera.x = 16.f;
		provided_levels(&level_bsp, surfaces, 0, 1, &camera, 1.f, 5, 0);
		CHECK(!level_runs[0].far, "near at 11 went far (12 is the way out)");
		camera.x = 18.f;
		provided_levels(&level_bsp, surfaces, 0, 1, &camera, 1.f, 6, 0);
		CHECK(level_runs[0].far, "near at 13 stayed near");
		/* zoomed in (a scale of a half): 13 is 6.5, near again; 30 is 15 */
		provided_levels(&level_bsp, surfaces, 0, 1, &camera, 0.5f, 7, 0);
		CHECK(!level_runs[0].far, "13 zoomed to 6.5 stayed far");
		camera.x = 35.f;
		provided_levels(&level_bsp, surfaces, 0, 1, &camera, 0.5f, 8, 0);
		CHECK(level_runs[0].far, "30 zoomed to 15 stayed near");
		/* the stock part's surface: never far, and its own triangle */
		camera.x = 100000.f;
		CHECK(provided_levels(&level_bsp, surfaces, 2, 1, &camera, 1.f, 9, 0) == 0 && !level_runs[2].far,
			"the stock part's surface went far");
		draw_count = 0;
		count = provided_draws(&level_bsp, surfaces, 2, 1, record, NULL);
		CHECK(count == 1 && draws[0].part_index == 2 && draws[0].first == 7 && draws[0].count == 1,
			"the stock part's surface: %ld + %ld", draws[0].first, draws[0].count);
		return 0;
	}
	/* two views in a frame (a mirror's, then the screen's, as render_frame
	draws them; a second window's), each with its own camera and its own
	hysteresis: the levels of one never move the other's */
	CASE("views")
	{
		view_bsp_make();
		CHECK(view_far(1, 1, 15.f), "the mirror at 14 not far");
		CHECK(!view_far(2, 0, 12.f), "the screen at 11 far: the mirror's hysteresis taken");
		CHECK(view_far(3, 1, 12.f), "the mirror at 11 near: the screen's hysteresis taken");
		CHECK(!view_far(4, 0, 12.f), "the screen at 11 far");
		CHECK(!view_far(4, 0, 100.f), "a level chosen again within its view");
		CHECK(!view_far(5, 4, 12.f), "a second window's screen at 11 far: another view's hysteresis taken");
		CHECK(view_far(6, 4, 13.5f) && view_far(7, 4, 11.5f) && view_far(8, 1, 11.5f) && !view_far(9, 0, 11.5f),
			"each view's levels its own");
		CHECK(!view_far(10, 1, 9.f) && !view_far(11, 1, 11.5f) && view_far(12, 4, 11.5f),
			"the mirror back near under 10, the second window's still far over it");
		return 0;
	}
	/* a window's passes, by their dynamic triangles' index: the surfaces of
	a draw's triangles, inside the pass; a pass of an index again the last's;
	none of a window before (its indices start again); as many as a window
	has, grown */
	CASE("passes")
	{
		struct provided_passes passes;
		long first[3] = { 5, 6, 7 }, second[2] = { 1, 2 }, again[1] = { 9 }, later[1] = { 4 };
		long many[1000];
		long const *found;
		long index;

		memset(&passes, 0, sizeof(passes));
		provided_passes_window(&passes);
		CHECK(provided_passes_add(&passes, 3, first, 3) && provided_passes_add(&passes, 0, second, 2), "not kept");
		found = provided_passes_find(&passes, 3, 1, 2);
		CHECK(found && found[0] == 6 && found[1] == 7, "pass 3's triangles 1 and 2");
		found = provided_passes_find(&passes, 0, 0, 2);
		CHECK(found && found[0] == 1 && found[1] == 2, "pass 0's triangles");
		CHECK(!provided_passes_find(&passes, 3, 2, 2) && !provided_passes_find(&passes, 3, -1, 1) &&
			!provided_passes_find(&passes, 3, 0, 0) && !provided_passes_find(&passes, 3, 0, 4),
			"triangles past pass 3's found");
		CHECK(!provided_passes_find(&passes, 1, 0, 1) && !provided_passes_find(&passes, 100, 0, 1) &&
			!provided_passes_find(&passes, -1, 0, 1), "a pass of no index found");
		CHECK(provided_passes_add(&passes, 3, again, 1), "pass 3 again not kept");
		found = provided_passes_find(&passes, 3, 0, 1);
		CHECK(found && found[0] == 9, "pass 3 again not the last's");
		/* (the next window: the indices start again) */
		provided_passes_window(&passes);
		CHECK(!provided_passes_find(&passes, 3, 0, 1) && !provided_passes_find(&passes, 0, 0, 1),
			"a pass of the window before found");
		CHECK(provided_passes_add(&passes, 3, later, 1), "not kept");
		found = provided_passes_find(&passes, 3, 0, 1);
		CHECK(found && found[0] == 4 && !provided_passes_find(&passes, 0, 0, 1), "the window's pass 3");
		/* (more passes than any fixed table: the shadows' and lights' too) */
		for (index = 0; index < 1000; index++)
		{
			many[index] = index;
		}
		for (index = 4; index < 3000; index++)
		{
			CHECK(provided_passes_add(&passes, index, many + index % 900, 100), "pass %ld not kept", index);
		}
		CHECK(provided_passes_add(&passes, 5000, many, 3), "pass 5000 not kept");
		for (index = 4; index < 3000; index++)
		{
			found = provided_passes_find(&passes, index, 99, 1);
			CHECK(found && found[0] == index % 900 + 99, "pass %ld's last triangle", index);
		}
		found = provided_passes_find(&passes, 3, 0, 1);
		CHECK(found && found[0] == 4, "pass 3 lost as the table grew");
		CHECK(provided_passes_find(&passes, 5000, 2, 1) && !provided_passes_find(&passes, 4999, 0, 1), "pass 5000");
		free(passes.passes);
		free(passes.surfaces);
		return 0;
	}
	/* the pages of the geometry drawn: each array in the first page with room
	for it (32-byte steps), a new one else, none larger than a page; each
	page aligned to the power of two it fits, so inside a mirror segment */
	CASE("pages")
	{
		struct provided_page pages[8];
		long page_count = 0;
		unsigned long offset;
		unsigned long size;

		memset(pages, 0, sizeof(pages));
		CHECK(provided_page_place(pages, &page_count, 3UL << 20, &offset) == 0 && offset == 0, "3 MB");
		CHECK(provided_page_place(pages, &page_count, 2UL << 20, &offset) == 1 && offset == 0, "2 MB in a page of its own");
		CHECK(provided_page_place(pages, &page_count, 33, &offset) == 0 && offset == 3UL << 20, "33 bytes after 3 MB");
		CHECK(provided_page_place(pages, &page_count, 100, &offset) == 0 && offset == (3UL << 20) + 64,
			"100 bytes after 64: %lu", offset);
		CHECK(provided_page_place(pages, &page_count, PROVIDED_PAGE_BYTES + 1, &offset) == NONE && page_count == 2,
			"an array over a page placed");
		CHECK(provided_page_place(pages, &page_count, PROVIDED_PAGE_BYTES, &offset) == 2 && offset == 0, "a page's worth");
		CHECK(pages[0].size == PROVIDED_PAGE_BYTES && pages[2].used == PROVIDED_PAGE_BYTES, "the pages' sizes");
		CHECK(provided_page_alignment(100) == 0x1000 && provided_page_alignment(0x1000) == 0x1000 &&
			provided_page_alignment(0x1001) == 0x2000 && provided_page_alignment(3UL << 20) == PROVIDED_PAGE_BYTES &&
			provided_page_alignment(PROVIDED_PAGE_BYTES) == PROVIDED_PAGE_BYTES, "the alignments");
		for (size = 0x1000; size <= PROVIDED_PAGE_BYTES; size += 0x1000)
		{
			unsigned long alignment = provided_page_alignment(size);

			/* (aligned to it, a page of size bytes never crosses a segment) */
			CHECK(!(alignment & (alignment - 1)) && alignment >= size && PROVIDED_PAGE_BYTES % alignment == 0,
				"a page of %lu bytes aligned to %lu", size, alignment);
		}
		return 0;
	}
	/* the provider stands aside (the stock draws) while the ray-traced
	lighting draws, the sidecar's alone; it draws only with a bsp made */
	CASE("rt-gate")
	{
		boolean traced;

		CHECK(!provided_active(_provider_sidecar, TRUE, TRUE, &traced) && traced, "the sidecar's drawn while traced");
		CHECK(provided_active(_provider_sidecar, TRUE, FALSE, &traced) && !traced, "the sidecar's not drawn");
		CHECK(provided_active(_provider_identity, TRUE, TRUE, &traced) && !traced, "the identity stood aside");
		CHECK(!provided_active(_provider_sidecar, FALSE, FALSE, &traced) && !provided_active(_provider_identity, FALSE,
			TRUE, &traced), "drawn with no bsp made");
		return 0;
	}
	return 2;
}
