/*
STRUCTURE_GEOMETRY_DECODE.H

A structure BSP's render geometry as a map sidecar carries it (its GEOM and
LMUV sections: map_sidecar.h), decoded against the BSP as the map has it into
the game's own compressed environment vertices, lightmap vertices and
triangles (structure_geometry.c draws them). C89 and no game headers, so
that the tests build it as it is (tools/test_structure_geometry.py).

GEOM, version 1 (little endian):
  "GEO1", u32 version (1), u32 part count, u32 column count, u32 part record
  size (at least 56; a reader skips what it does not know of each record)
  each part, part record size bytes: u16 lightmap index, u16 material index,
    u32 the material's surface count, u32 its vertex count, u32 topology check
    (not read), u32 first surface, u32 surface count (the part's run of the
    material's surfaces), u32 vertex count, u32 triangle count, u32 near
    triangle count (its first triangles; the rest are its far level's), u32
    far distance (float bits: world units, past which a surface may be drawn
    at its far level), u32 flags (bit 0: a far level), u32 set, u32
    material namespace (0: the stock material it names; 1: another, which
    this build does not draw), u32 that material's id
  column table, 16 bytes each: fourcc, u32 element width, u32 element count,
    u32 byte size; then the columns, each byte-plane shuffled by its width
    (every element's first byte, then every second byte, ...). A column of a
    fourcc this reader does not know is skipped:
    VOPS u8   per vertex: 0 LIT, 1 REF, 2 REFP, 3 REFM, 4 REFC, 10 REFPT,
              11 REFMT
    VREF u32  per vertex but LIT: a stock vertex's index, in the part's
              material (REF, REFP, REFPT), in VKEY's (REFM, REFMT), or the
              collision BSP's (REFC)
    VKEY u32  per REFM and REFMT vertex: lightmap index << 16 | material index
    VPOS u32  per LIT vertex, x y z: the zigzag of the delta from the previous
              LIT vertex's same axis (of any part), in 1/1024 world units
    VNRM u32  per vertex but REF: normal, binormal and tangent, packed 11:11:10
    VTEX u32  per vertex but REF, REFPT and REFMT: u and v, float bits
    TIDX u32  per triangle corner: the zigzag of the delta from the previous
              corner's vertex index (from 0 each part)
    SRUN u32  per part: surface count + 1 values, its near triangles of each
              of its surfaces (s's are [SRUN[s], SRUN[s + 1]))
    FRUN u32  per surface of a part with a far level, two: the first and the
              count of its far level's triangles (any of the part's: a surface
              whose far level is its near one names its near triangles)
    FSPH u32  per surface of a part with a far level, four: the centre and
              radius of a sphere about it (both levels), float bits
  A REF vertex is the stock vertex; REFP the stock vertex's position with
  its own vectors and coordinates (REFPT: the stock vertex's coordinates
  too); REFM the same of another material's vertex; REFC the collision
  vertex's position with its own vectors and coordinates.

LMUV, version 1 or 2, one beside each GEOM:
  "LMU1", u32 version, u32 part count (GEOM's), u32 column count
  version 2 then: u32 page count, and each page's u32 width and height
  each part: u32 vertex count (its GEOM part's); version 2: and u32 page
  the column table and columns as GEOM's:
    version 1: LOPS u8 per vertex (0 LIT, 1 REF); LREF u32 per REF vertex,
      the stock lightmap vertex of the part's material; LVTX u32 per LIT
      vertex, two: the packed incident radiosity, and u | v << 16
    version 2: LUV2 u32 per vertex, on the part's own page (a layout of its
      own, whose lightmap pages the map has not: not read here)
  For version 2 each vertex's lightmap vertex is the stock surface's under
  it: its corners' lightmap coordinates weighted by where the vertex lies
  over its stock triangle (its barycentric weights clamped to the triangle
  and renormalised), and the incident radiosity of the corner it is nearest,
  so that the map's own lightmap lights it as it lit the surface. A vertex
  of the triangles of two surfaces whose lightmap vertices differ there (a
  seam of the lightmap) is split: each further surface's triangles take a
  copy with that surface's, so that no triangle samples another surface's
  lightmap, as long as the part stays within 16-bit indices (else the first
  surface's is kept, and counted). This is the interim until the version 2
  layout's own lightmap pages (the nearest corner's radiosity and the
  clamped weights with it).

A far level keeps every vertex the near level has on the stock triangles'
edges, so that surfaces side by side meet without a crack whichever level
each is drawn at (the remodel's seal); structure_geometry.c chooses a
surface's level by the camera's distance to its sphere.

The decode is all at once, into one block whose size is known (from the
parts' records) before it is allocated, by the caller's allocator, which may
refuse it (a budget), as are its working copies of the columns and its
scratch; it allocates with the C library only for the parts' table (and for
everything with no allocator), and reads nothing shared, so it may run on
any thread. Once *cancel is set it stops: at the next column, every 64K
elements of a column it unpacks, and at the next part of each pass.

A part is drawn (decoded) when it names a stock material of the BSP with the
surface and vertex counts it says, its surfaces are among the material's,
its vertices fit 16-bit indices, its triangles fit one page of the geometry
drawn (4 MB: STRUCTURE_GEOMETRY_MAXIMUM_PART_TRIANGLES), and it has
triangles; a part of another namespace, past 65535 vertices or past that
many triangles is counted and left out. The sections are
untrusted: every count, index and reference is checked before it is used.
*/

#ifndef STRUCTURE_GEOMETRY_DECODE_H
#define STRUCTURE_GEOMETRY_DECODE_H

#include <stddef.h>
#include <stdint.h>

enum
{
	STRUCTURE_GEOMETRY_VERTEX_SIZE = 32,
	STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE = 8,
	STRUCTURE_GEOMETRY_MAXIMUM_PART_VERTICES = 0xFFFF,
	/* a part's triangles (16-bit indices) in at most one page of the geometry
	drawn, 4 MB (structure_geometry.c), as its vertices (2 MB at most) are */
	STRUCTURE_GEOMETRY_MAXIMUM_PART_TRIANGLES = 0x400000 / 6,
	STRUCTURE_GEOMETRY_MAXIMUM_PARTS = 1 << 16,
};

/* a stock material of the BSP, as the decode reads it */
struct structure_geometry_stock_material
{
	uint32_t vertex_count;
	/* compressed environment vertices (32 bytes each) and lightmap vertices
	(8 bytes each; NULL: none) */
	const unsigned char *vertices;
	const unsigned char *lightmap_vertices;
	uint32_t surface_count;
	/* its surfaces' three vertex indices, 16 bits little-endian each */
	const unsigned char *surfaces;
};

/* the BSP as the map has it */
struct structure_geometry_stock
{
	void *context;
	/* 1 and *material, or 0 if the BSP has no such material */
	int (*material)(void *context, uint32_t lightmap_index, uint32_t material_index,
		struct structure_geometry_stock_material *material);
	/* 1 and the collision BSP's vertex's point, or 0 if there is no such vertex */
	int (*collision_vertex)(void *context, uint32_t index, float point[3]);
	/* the output's block of size bytes, or NULL (no room, or over a budget);
	and its release (both NULL: the C library's) */
	void *(*allocate)(void *context, size_t size);
	void (*release)(void *context, void *block, size_t size);
	/* set (by another thread, atomically) to stop the decode: NULL never */
	const int *cancel;
};

/* a part decoded: its own vertices, lightmap vertices and triangles, and
its triangles of each of its surfaces */
struct structure_geometry_part
{
	uint32_t lightmap_index;
	uint32_t material_index;
	/* its run of the material's surfaces */
	uint32_t first_surface;
	uint32_t surface_count;
	uint32_t vertex_count;
	/* its triangles, near and far, and its near ones (the first) */
	uint32_t triangle_count;
	uint32_t near_count;
	/* its first vertex among the decode's (vertices below are there) */
	uint32_t first_vertex;
	unsigned char *vertices;
	unsigned char *lightmap_vertices;
	/* three 16-bit indices a triangle */
	uint16_t *triangles;
	/* surface_count + 1: its surface s's near triangles are [runs[s],
	runs[s + 1]) */
	uint32_t *runs;
	/* its far level, NULL if none (each surface's far level is its near
	one): surface s's far triangles are far_runs[2 s] on, far_runs[2 s + 1]
	of them; its sphere's centre and radius spheres[4 s] to [4 s + 3]; past
	far_distance (world units) from it a surface may be drawn far */
	uint32_t *far_runs;
	float *spheres;
	float far_distance;
};

struct structure_geometry
{
	uint32_t part_count;
	struct structure_geometry_part *parts;
	/* parts left out: of a material this build does not draw, or past 65535
	vertices */
	uint32_t parts_skipped;
	uint32_t lightmap_version;
	uint64_t vertex_count;
	uint64_t triangle_count;
	/* vertices split at a lightmap seam (version 2), and seams left as they
	were (no room in 16-bit indices) */
	uint64_t seams_split;
	uint64_t seams_kept;
	/* every part's vertices and lightmap vertices, one after the other (each
	part's room, its first_vertex on: what it does not use is zeros) */
	unsigned char *vertices;
	unsigned char *lightmap_vertices;
	uint32_t vertex_room;
	/* the block every part's arrays are in, its size, and its release */
	void *block;
	size_t block_size;
	void *release_context;
	void (*release)(void *context, void *block, size_t size);
};

enum structure_geometry_result
{
	STRUCTURE_GEOMETRY_OK,
	STRUCTURE_GEOMETRY_ERROR_LAYOUT,
	STRUCTURE_GEOMETRY_ERROR_REFERENCE,
	STRUCTURE_GEOMETRY_ERROR_LIGHTMAP,
	STRUCTURE_GEOMETRY_ERROR_MEMORY,
	STRUCTURE_GEOMETRY_ERROR_CANCELLED,
};

const char *structure_geometry_result_string(enum structure_geometry_result result);

/* GEOM and LMUV decoded against stock: STRUCTURE_GEOMETRY_OK and *geometry
(structure_geometry_free frees it), or what was wrong and nothing kept.
*bytes (if not NULL) is the block's size it asked for, refused or not */
enum structure_geometry_result structure_geometry_decode(const unsigned char *geom, size_t geom_size,
	const unsigned char *lmuv, size_t lmuv_size, const struct structure_geometry_stock *stock,
	struct structure_geometry *geometry, size_t *bytes);
void structure_geometry_free(struct structure_geometry *geometry);

#endif
