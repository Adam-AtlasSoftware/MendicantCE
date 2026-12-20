/*
STRUCTURE_GEOMETRY_DECODE.C

The decode of a sidecar's GEOM and LMUV sections (structure_geometry_decode.h
has the layouts).
*/

#include "structure_geometry_decode.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum
{
	GEOM_HEADER_SIZE = 20,
	GEOM_PART_SIZE = 56,
	GEOM_VERSION = 1,
	LMUV_HEADER_SIZE = 16,
	LMUV_PAGES_HEADER_SIZE = 20,
	LMUV_MAXIMUM_PAGES = 64,
	MAXIMUM_COLUMNS = 64,
	/* a working block's size, kept before it (and its alignment) */
	WORK_HEADER_SIZE = 16,
	/* a column's elements unpacked between looks at the cancel flag */
	CANCEL_STRIDE = 0x10000,

	OP_LIT = 0,
	OP_REF = 1,
	OP_REFP = 2,
	OP_REFM = 3,
	OP_REFC = 4,
	OP_STOCK_TEXTURE = 8,

	NAMESPACE_STOCK = 0,
	/* the grid: 1024 steps a world unit, exact as a float under 2^24 steps */
	GRID_LIMIT = 1 << 24,
};

#define FOURCC(a, b, c, d) \
	((uint32_t)(unsigned char)(a) | (uint32_t)(unsigned char)(b) << 8 | \
	 (uint32_t)(unsigned char)(c) << 16 | (uint32_t)(unsigned char)(d) << 24)

const char *structure_geometry_result_string(enum structure_geometry_result result)
{
	switch (result)
	{
		case STRUCTURE_GEOMETRY_OK: return "ok";
		case STRUCTURE_GEOMETRY_ERROR_LAYOUT: return "its geometry's layout is broken";
		case STRUCTURE_GEOMETRY_ERROR_REFERENCE: return "a reference names no stock value of this BSP";
		case STRUCTURE_GEOMETRY_ERROR_LIGHTMAP: return "its lightmap coordinates disagree with its geometry";
		case STRUCTURE_GEOMETRY_ERROR_MEMORY: return "there is no room for it (memory, or the budget)";
		case STRUCTURE_GEOMETRY_ERROR_CANCELLED: return "stopped";
	}
	return "?";
}

static uint32_t read_u16(const unsigned char *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t read_u32(const unsigned char *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void write_u32(unsigned char *p, uint32_t value)
{
	p[0] = (unsigned char)value;
	p[1] = (unsigned char)(value >> 8);
	p[2] = (unsigned char)(value >> 16);
	p[3] = (unsigned char)(value >> 24);
}

static int32_t unzigzag(uint32_t value)
{
	return (int32_t)((value >> 1) ^ (0u - (value & 1u)));
}

/* ---------- columns */

struct column
{
	uint32_t fourcc;
	uint32_t width;
	uint32_t count;
	/* unshuffled: width 1 bytes, width 4 words (NULL if absent or of another width) */
	unsigned char *bytes;
	uint32_t *words;
};

struct columns
{
	struct column columns[MAXIMUM_COLUMNS];
	uint32_t count;
};

/* whether the caller has stopped the decode (another thread sets *cancel) */
static int cancelled(const struct structure_geometry_stock *stock)
{
	return stock->cancel && __atomic_load_n(stock->cancel, __ATOMIC_ACQUIRE);
}

/* a working block of the decode's (its columns, records and scratch): by the
caller's allocator if it has one, so within its budget, else the C
library's; its size kept before it, for its release. NULL if there is no
room */
static void *work_allocate(const struct structure_geometry_stock *stock, size_t size)
{
	unsigned char *block;

	if (size > ((size_t)-1 >> 1) - WORK_HEADER_SIZE)
		return NULL;
	size += WORK_HEADER_SIZE;
	block = (unsigned char *)(stock->allocate ? stock->allocate(stock->context, size) : malloc(size));
	if (!block)
		return NULL;
	memcpy(block, &size, sizeof(size));
	return block + WORK_HEADER_SIZE;
}

static void work_free(const struct structure_geometry_stock *stock, void *pointer)
{
	unsigned char *block;
	size_t size;

	if (!pointer)
		return;
	block = (unsigned char *)pointer - WORK_HEADER_SIZE;
	memcpy(&size, block, sizeof(size));
	if (stock->allocate)
		stock->release(stock->context, block, size);
	else
		free(block);
}

static void columns_free(const struct structure_geometry_stock *stock, struct columns *columns)
{
	uint32_t index;

	for (index = 0; index < columns->count; index++)
	{
		work_free(stock, columns->columns[index].bytes);
		work_free(stock, columns->columns[index].words);
	}
	columns->count = 0;
}

/* the column table at `at` of count entries and the columns after it, which
must end at the data's end: 1, or 0 if malformed (*why then
STRUCTURE_GEOMETRY_ERROR_MEMORY if out of it, or ..._CANCELLED if stopped;
else as it was) */
static int columns_read(const unsigned char *data, size_t size, size_t at, uint32_t count, struct columns *columns,
	const struct structure_geometry_stock *stock, enum structure_geometry_result *why)
{
	uint64_t offset;
	uint32_t index;

	memset(columns, 0, sizeof(*columns));
	if (count > MAXIMUM_COLUMNS || at > size || (uint64_t)count * 16 > size - at)
		return 0;
	offset = at + (uint64_t)count * 16;
	for (index = 0; index < count; index++)
	{
		const unsigned char *entry = data + at + 16 * (size_t)index;
		struct column *column = &columns->columns[index];
		uint32_t width = read_u32(entry + 4), elements = read_u32(entry + 8), bytes = read_u32(entry + 12);
		uint32_t other, plane, element;
		const unsigned char *source;

		if (cancelled(stock))
		{
			*why = STRUCTURE_GEOMETRY_ERROR_CANCELLED;
			return 0;
		}
		column->fourcc = read_u32(entry);
		column->width = width;
		column->count = elements;
		columns->count = index + 1;
		if ((width != 1 && width != 2 && width != 4 && width != 8) || (uint64_t)width * elements != bytes ||
			bytes > size - offset)
		{
			return 0;
		}
		for (other = 0; other < index; other++)
		{
			if (columns->columns[other].fourcc == column->fourcc)
				return 0;
		}
		source = data + offset;
		if (width == 1)
		{
			column->bytes = (unsigned char *)work_allocate(stock, elements ? elements : 1);
			if (!column->bytes)
			{
				*why = STRUCTURE_GEOMETRY_ERROR_MEMORY;
				return 0;
			}
			memcpy(column->bytes, source, elements);
		}
		else if (width == 4)
		{
			column->words = (uint32_t *)work_allocate(stock, elements ? (size_t)elements * 4 : 4);
			if (!column->words)
			{
				*why = STRUCTURE_GEOMETRY_ERROR_MEMORY;
				return 0;
			}
			for (element = 0; element < elements; element++)
			{
				uint32_t value = 0;

				if (!(element & (CANCEL_STRIDE - 1)) && cancelled(stock))
				{
					*why = STRUCTURE_GEOMETRY_ERROR_CANCELLED;
					return 0;
				}
				for (plane = 0; plane < 4; plane++)
					value |= (uint32_t)source[(size_t)plane * elements + element] << (8 * plane);
				column->words[element] = value;
			}
		}
		offset += bytes;
	}
	return offset == size;
}

/* a column by fourcc, of the width it must have; NULL if absent (empty) or of
another width */
static const struct column *column_find(const struct columns *columns, uint32_t fourcc, uint32_t width)
{
	uint32_t index;

	for (index = 0; index < columns->count; index++)
	{
		if (columns->columns[index].fourcc == fourcc)
			return columns->columns[index].width == width ? &columns->columns[index] : NULL;
	}
	return NULL;
}

static uint32_t column_count(const struct column *column)
{
	return column ? column->count : 0;
}

/* ---------- a stock lightmap vertex under a point */

static void point_of(const unsigned char *vertex, float point[3])
{
	memcpy(point, vertex, 3 * sizeof(float));
}

static float dot3(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* the lightmap vertex of the point at `position` over the stock triangle of
corners a, b, c (indices of the stock material's vertices): its corners'
coordinates weighted by the nearest point of the triangle, and the incident
radiosity of the corner nearest */
static void lightmap_vertex_under(const struct structure_geometry_stock_material *stock, uint32_t a, uint32_t b,
	uint32_t c, const float position[3], unsigned char out[8])
{
	uint32_t corners[3];
	float p[3][3], e0[3], e1[3], d[3];
	float d00, d01, d11, d20, d21, denominator, weights[3], sum, coordinate[2];
	int k, axis, nearest = 0;

	corners[0] = a;
	corners[1] = b;
	corners[2] = c;
	for (k = 0; k < 3; k++)
		point_of(stock->vertices + STRUCTURE_GEOMETRY_VERTEX_SIZE * (size_t)corners[k], p[k]);
	for (axis = 0; axis < 3; axis++)
	{
		e0[axis] = p[1][axis] - p[0][axis];
		e1[axis] = p[2][axis] - p[0][axis];
		d[axis] = position[axis] - p[0][axis];
	}
	d00 = dot3(e0, e0);
	d01 = dot3(e0, e1);
	d11 = dot3(e1, e1);
	d20 = dot3(d, e0);
	d21 = dot3(d, e1);
	denominator = d00 * d11 - d01 * d01;
	if (denominator > 1e-12f)
	{
		weights[1] = (d11 * d20 - d01 * d21) / denominator;
		weights[2] = (d00 * d21 - d01 * d20) / denominator;
		weights[0] = 1.f - weights[1] - weights[2];
	}
	else
	{
		weights[0] = 1.f;
		weights[1] = weights[2] = 0.f;
	}
	/* (the nearest point of the triangle: a point over its edge or past a
	corner takes the edge's or corner's coordinates) */
	sum = 0.f;
	for (k = 0; k < 3; k++)
	{
		if (weights[k] < 0.f)
			weights[k] = 0.f;
		sum += weights[k];
	}
	for (k = 0; k < 3; k++)
	{
		weights[k] = sum > 0.f ? weights[k] / sum : (k == 0 ? 1.f : 0.f);
		if (weights[k] > weights[nearest])
			nearest = k;
	}
	coordinate[0] = coordinate[1] = 0.f;
	for (k = 0; k < 3; k++)
	{
		const unsigned char *lightmap = stock->lightmap_vertices + STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE * (size_t)corners[k];
		int16_t u = (int16_t)read_u16(lightmap + 4), v = (int16_t)read_u16(lightmap + 6);

		/* (a compressed coordinate s is (2 s + 1) / 65535) */
		coordinate[0] += weights[k] * (2.f * u + 1.f) / 65535.f;
		coordinate[1] += weights[k] * (2.f * v + 1.f) / 65535.f;
	}
	memcpy(out, stock->lightmap_vertices + STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE * (size_t)corners[nearest], 4);
	for (k = 0; k < 2; k++)
	{
		float s = (float)floor((coordinate[k] * 65535.f - 1.f) / 2.f + 0.5f);

		if (s < -32768.f)
			s = -32768.f;
		if (s > 32767.f)
			s = 32767.f;
		out[4 + 2 * k] = (unsigned char)((uint32_t)(int32_t)s & 0xFF);
		out[5 + 2 * k] = (unsigned char)(((uint32_t)(int32_t)s >> 8) & 0xFF);
	}
}

/* ---------- the decode */

struct part_record
{
	uint32_t lightmap_index, material_index, stock_surfaces, stock_vertices;
	uint32_t first_surface, surface_count, vertex_count, triangle_count, near_count, flags, material_namespace;
	uint32_t page, far_bits;
	uint64_t first_vertex, first_corner, first_run, first_far, first_sphere;
	int drawn;
	/* its vertices with the most seams split (version 2), in 16 bits */
	uint32_t capacity;
	struct structure_geometry_stock_material stock;
};

/* the lightmap vertex at a vertex of a part (its position, v) over its stock
surface's triangle: 1, or 0 if that surface's corners are not the material's
vertices, or it has no lightmap vertices */
static int lightmap_vertex_of(const struct part_record *part, uint32_t surface, const unsigned char *v,
	unsigned char out[8])
{
	const unsigned char *corners = part->stock.surfaces ? part->stock.surfaces + 6 * (size_t)surface : NULL;
	uint32_t a, b, c;
	float position[3];

	if (!corners || !part->stock.lightmap_vertices)
		return 0;
	a = read_u16(corners);
	b = read_u16(corners + 2);
	c = read_u16(corners + 4);
	if (a >= part->stock.vertex_count || b >= part->stock.vertex_count || c >= part->stock.vertex_count)
		return 0;
	memcpy(position, v, sizeof(position));
	lightmap_vertex_under(&part->stock, a, b, c, position, out);
	return 1;
}

void structure_geometry_free(struct structure_geometry *geometry)
{
	if (geometry->block)
	{
		if (geometry->release)
			geometry->release(geometry->release_context, geometry->block, geometry->block_size);
		else
			free(geometry->block);
	}
	free(geometry->parts);
	memset(geometry, 0, sizeof(*geometry));
}

static int finite_float(float value)
{
	return value == value && value <= 3.402823466e38f && value >= -3.402823466e38f;
}

/* a part's far level's runs (FRUN) and spheres (FSPH), into far and spheres
(NULL: not wanted): 1, or 0 if a run is outside its triangles or a sphere is
not finite with a radius of 0 or more. A part with no far level has none */
static int part_far(const struct part_record *part, const struct column *frun, const struct column *fsph,
	uint32_t *far, float *spheres)
{
	uint32_t surface, k;

	if (!(part->flags & 1))
		return 1;
	for (surface = 0; surface < part->surface_count; surface++)
	{
		uint32_t first = frun->words[part->first_far + 2 * (uint64_t)surface];
		uint32_t count = frun->words[part->first_far + 2 * (uint64_t)surface + 1];
		float sphere[4];

		if (first > part->triangle_count || count > part->triangle_count - first)
			return 0;
		for (k = 0; k < 4; k++)
		{
			uint32_t bits = fsph->words[part->first_sphere + 4 * (uint64_t)surface + k];

			memcpy(&sphere[k], &bits, 4);
			if (!finite_float(sphere[k]))
				return 0;
		}
		if (!(sphere[3] >= 0.f))
			return 0;
		if (far)
		{
			far[2 * surface] = first;
			far[2 * surface + 1] = count;
		}
		if (spheres)
			memcpy(spheres + 4 * (size_t)surface, sphere, sizeof(sphere));
	}
	return 1;
}

/* the corners of surface s's triangles, near then far (far: the part's far
runs, NULL none): [*first, *first + *count) and [*far_first, *far_first +
*far_count), each a range of corners */
static void surface_corners(const uint32_t *runs, const uint32_t *far, uint32_t surface, uint32_t *first,
	uint32_t *count, uint32_t *far_first, uint32_t *far_count)
{
	*first = 3 * runs[surface];
	*count = 3 * (runs[surface + 1] - runs[surface]);
	*far_first = far ? 3 * far[2 * surface] : 0;
	*far_count = far ? 3 * far[2 * surface + 1] : 0;
}

/* a part's triangles' corners, near and far (indices from 0, each checked
against its vertices), and each vertex's surface: the first of its surfaces
whose near triangles have it, else whose far ones do (none: 0). 1, or 0 if a
corner is outside its vertices */
static int part_corners(const struct part_record *part, const struct column *tidx, const uint32_t *runs,
	const uint32_t *far, uint32_t *corners, uint32_t *surface_of, unsigned char *seen)
{
	uint32_t corner, surface, level;
	int32_t last_index = 0;

	for (corner = 0; corner < 3 * part->triangle_count; corner++)
	{
		last_index = (int32_t)((uint32_t)last_index + (uint32_t)unzigzag(tidx->words[part->first_corner + corner]));
		if (last_index < 0 || (uint32_t)last_index >= part->vertex_count)
			return 0;
		corners[corner] = (uint32_t)last_index;
	}
	memset(seen, 0, part->vertex_count);
	memset(surface_of, 0, (size_t)part->vertex_count * sizeof(uint32_t));
	for (level = 0; level < (far ? 2u : 1u); level++)
	{
		for (surface = 0; surface < part->surface_count; surface++)
		{
			uint32_t first, count, far_first, far_count;

			surface_corners(runs, far, surface, &first, &count, &far_first, &far_count);
			if (level)
			{
				first = far_first;
				count = far_count;
			}
			for (corner = first; corner < first + count; corner++)
			{
				if (!seen[corners[corner]])
				{
					seen[corners[corner]] = 1;
					surface_of[corners[corner]] = surface;
				}
			}
		}
	}
	return 1;
}

/* the most seams of a part (its vertices' (vertex, surface) pairs, near or
far, whose surface is not the vertex's own): each may be split */
static uint32_t part_seams_most(const struct part_record *part, const uint32_t *runs, const uint32_t *far,
	const uint32_t *corners, const uint32_t *surface_of, uint32_t *stamp)
{
	uint32_t surface, corner, most = 0;

	memset(stamp, 0, (size_t)part->vertex_count * sizeof(uint32_t));
	for (surface = 0; surface < part->surface_count; surface++)
	{
		uint32_t first, count, far_first, far_count, level;

		surface_corners(runs, far, surface, &first, &count, &far_first, &far_count);
		for (level = 0; level < 2; level++, first = far_first, count = far_count)
		{
			for (corner = first; corner < first + count; corner++)
			{
				uint32_t vertex = corners[corner];

				if (surface_of[vertex] != surface && stamp[vertex] != surface + 1)
				{
					stamp[vertex] = surface + 1;
					most++;
				}
			}
		}
	}
	return most;
}

/* a part's runs from SRUN: in order, of its near triangles, the first 0. 1,
or 0 if not */
static int part_runs(const struct part_record *part, const struct column *srun, uint32_t *runs)
{
	uint32_t k, previous = 0;

	for (k = 0; k <= part->surface_count; k++)
	{
		uint32_t first = srun->words[part->first_run + k];

		if (first < previous || first > part->near_count || (k == 0 && first != 0))
			return 0;
		previous = first;
		runs[k] = first;
	}
	return 1;
}

static size_t round_up(size_t size)
{
	return (size + 7) & ~(size_t)7;
}

enum structure_geometry_result structure_geometry_decode(const unsigned char *geom, size_t geom_size,
	const unsigned char *lmuv, size_t lmuv_size, const struct structure_geometry_stock *stock,
	struct structure_geometry *geometry, size_t *bytes)
{
	struct columns columns, lightmap_columns;
	struct part_record *records = NULL;
	const struct column *vops, *vref, *vkey, *vpos, *vnrm, *vtex, *tidx, *srun, *frun, *fsph, *lops, *lref, *lvtx, *luv2;
	uint32_t part_count, table_count, part_size, lightmap_column_count, index, drawn = 0, page_count = 0;
	uint64_t vertex_total = 0, corner_total = 0, run_total = 0, far_total = 0, sphere_total = 0;
	uint64_t lit = 0, refs = 0, attributed = 0, textured = 0, refm = 0, lightmap_refs = 0, lightmap_lit = 0;
	uint64_t ref_at = 0, key_at = 0, position_at = 0, vector_at = 0, texture_at = 0, lightmap_ref_at = 0, lightmap_word_at = 0;
	int32_t last[3] = { 0, 0, 0 };
	size_t part_table = LMUV_HEADER_SIZE, part_stride = 4;
	enum structure_geometry_result result = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
	enum structure_geometry_result why;
	int version;
	uint32_t *corners = NULL, *surface_of = NULL, *stamp = NULL, *copy_of = NULL, *runs = NULL, *far = NULL;
	unsigned char *seen = NULL;
	uint64_t block_size = 0, room = 0;
	uint32_t largest_vertices = 0, largest_corners = 0, largest_surfaces = 0;
	unsigned char *cursor;

	memset(geometry, 0, sizeof(*geometry));
	if (bytes)
		*bytes = 0;
	memset(&columns, 0, sizeof(columns));
	memset(&lightmap_columns, 0, sizeof(lightmap_columns));

	/* the GEOM header, its parts' records and its columns */
	if (!geom || geom_size < GEOM_HEADER_SIZE || memcmp(geom, "GEO1", 4) || read_u32(geom + 4) != GEOM_VERSION)
		goto done;
	part_count = read_u32(geom + 8);
	table_count = read_u32(geom + 12);
	part_size = read_u32(geom + 16);
	if (!part_count || part_count > STRUCTURE_GEOMETRY_MAXIMUM_PARTS || part_size < GEOM_PART_SIZE ||
		part_size > 4096 || part_size % 4 || (uint64_t)part_size * part_count > geom_size - GEOM_HEADER_SIZE)
	{
		goto done;
	}
	why = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
	if (!columns_read(geom, geom_size, GEOM_HEADER_SIZE + (size_t)part_size * part_count, table_count, &columns,
		stock, &why))
	{
		result = why;
		goto done;
	}
	/* the LMUV header: its version, its pages (version 2), its parts' table and columns */
	result = STRUCTURE_GEOMETRY_ERROR_LIGHTMAP;
	if (!lmuv || lmuv_size < LMUV_HEADER_SIZE || memcmp(lmuv, "LMU1", 4))
		goto done;
	version = (int)read_u32(lmuv + 4);
	if ((version != 1 && version != 2) || read_u32(lmuv + 8) != part_count)
		goto done;
	lightmap_column_count = read_u32(lmuv + 12);
	if (version == 2)
	{
		if (lmuv_size < LMUV_PAGES_HEADER_SIZE || (page_count = read_u32(lmuv + 16)) > LMUV_MAXIMUM_PAGES ||
			(uint64_t)page_count * 8 > lmuv_size - LMUV_PAGES_HEADER_SIZE)
		{
			goto done;
		}
		part_table = LMUV_PAGES_HEADER_SIZE + 8 * (size_t)page_count;
		part_stride = 8;
	}
	why = STRUCTURE_GEOMETRY_ERROR_LIGHTMAP;
	if (part_table > lmuv_size || (uint64_t)part_count * part_stride > lmuv_size - part_table ||
		!columns_read(lmuv, lmuv_size, part_table + (size_t)part_count * part_stride, lightmap_column_count,
			&lightmap_columns, stock, &why))
	{
		result = why;
		goto done;
	}
	geometry->lightmap_version = (uint32_t)version;
	vops = column_find(&columns, FOURCC('V', 'O', 'P', 'S'), 1);
	vref = column_find(&columns, FOURCC('V', 'R', 'E', 'F'), 4);
	vkey = column_find(&columns, FOURCC('V', 'K', 'E', 'Y'), 4);
	vpos = column_find(&columns, FOURCC('V', 'P', 'O', 'S'), 4);
	vnrm = column_find(&columns, FOURCC('V', 'N', 'R', 'M'), 4);
	vtex = column_find(&columns, FOURCC('V', 'T', 'E', 'X'), 4);
	tidx = column_find(&columns, FOURCC('T', 'I', 'D', 'X'), 4);
	srun = column_find(&columns, FOURCC('S', 'R', 'U', 'N'), 4);
	frun = column_find(&columns, FOURCC('F', 'R', 'U', 'N'), 4);
	fsph = column_find(&columns, FOURCC('F', 'S', 'P', 'H'), 4);
	lops = column_find(&lightmap_columns, FOURCC('L', 'O', 'P', 'S'), 1);
	lref = column_find(&lightmap_columns, FOURCC('L', 'R', 'E', 'F'), 4);
	lvtx = column_find(&lightmap_columns, FOURCC('L', 'V', 'T', 'X'), 4);
	luv2 = column_find(&lightmap_columns, FOURCC('L', 'U', 'V', '2'), 4);

	/* every op known, and each column as long as the ops say */
	result = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
	for (index = 0; index < column_count(vops); index++)
	{
		uint32_t op = vops->bytes[index];

		if (op != OP_LIT && op != OP_REF && op != OP_REFP && op != OP_REFM && op != OP_REFC &&
			op != (OP_REFP | OP_STOCK_TEXTURE) && op != (OP_REFM | OP_STOCK_TEXTURE))
		{
			goto done;
		}
		lit += op == OP_LIT;
		refs += op != OP_LIT;
		attributed += op != OP_REF;
		textured += op != OP_REF && !(op & OP_STOCK_TEXTURE);
		refm += (op & ~OP_STOCK_TEXTURE) == OP_REFM;
	}
	if (column_count(vpos) != 3 * lit || column_count(vref) != refs || column_count(vkey) != refm ||
		column_count(vnrm) != 3 * attributed || column_count(vtex) != 2 * textured)
	{
		goto done;
	}
	result = STRUCTURE_GEOMETRY_ERROR_LIGHTMAP;
	for (index = 0; version == 1 && index < column_count(lops); index++)
	{
		uint32_t op = lops->bytes[index];

		if (op != OP_LIT && op != OP_REF)
			goto done;
		lightmap_refs += op == OP_REF;
		lightmap_lit += op == OP_LIT;
	}
	if (version == 2 ? column_count(luv2) != column_count(vops) :
		(column_count(lops) != column_count(vops) || column_count(lref) != lightmap_refs ||
		column_count(lvtx) != 2 * lightmap_lit))
	{
		goto done;
	}

	/* the parts' records */
	result = STRUCTURE_GEOMETRY_ERROR_MEMORY;
	records = (struct part_record *)work_allocate(stock, (size_t)part_count * sizeof(*records));
	if (!records)
		goto done;
	memset(records, 0, (size_t)part_count * sizeof(*records));
	for (index = 0; index < part_count; index++)
	{
		const unsigned char *record = geom + GEOM_HEADER_SIZE + (size_t)part_size * index;
		struct part_record *part = &records[index];

		if (cancelled(stock))
		{
			result = STRUCTURE_GEOMETRY_ERROR_CANCELLED;
			goto done;
		}
		part->lightmap_index = read_u16(record);
		part->material_index = read_u16(record + 2);
		part->stock_surfaces = read_u32(record + 4);
		part->stock_vertices = read_u32(record + 8);
		part->first_surface = read_u32(record + 16);
		part->surface_count = read_u32(record + 20);
		part->vertex_count = read_u32(record + 24);
		part->triangle_count = read_u32(record + 28);
		part->near_count = read_u32(record + 32);
		part->far_bits = read_u32(record + 36);
		part->flags = read_u32(record + 40);
		part->material_namespace = read_u32(record + 48);
		result = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
		if ((part->flags & ~1u) || part->near_count > part->triangle_count || part->surface_count > 0x100000 ||
			part->triangle_count > 0x400000 || part->vertex_count > 0x1000000)
		{
			goto done;
		}
		if (!(part->flags & 1) && part->near_count != part->triangle_count)
			goto done;
		if (part->flags & 1)
		{
			float distance;

			memcpy(&distance, &part->far_bits, 4);
			if (!finite_float(distance) || !(distance >= 0.f))
				goto done;
		}
		result = STRUCTURE_GEOMETRY_ERROR_LIGHTMAP;
		if (read_u32(lmuv + part_table + part_stride * (size_t)index) != part->vertex_count)
			goto done;
		if (version == 2 && read_u32(lmuv + part_table + part_stride * (size_t)index + 4) >= page_count)
			goto done;
		part->first_vertex = vertex_total;
		part->first_corner = corner_total;
		part->first_run = run_total;
		part->first_far = far_total;
		part->first_sphere = sphere_total;
		vertex_total += part->vertex_count;
		corner_total += 3 * (uint64_t)part->triangle_count;
		run_total += part->surface_count + 1;
		if (part->flags & 1)
		{
			far_total += 2 * (uint64_t)part->surface_count;
			sphere_total += 4 * (uint64_t)part->surface_count;
		}
		/* (what this build draws: a part of a stock material, in 16-bit indices,
		its triangles in one page of the geometry drawn) */
		part->drawn = part->material_namespace == NAMESPACE_STOCK && part->vertex_count &&
			part->vertex_count <= STRUCTURE_GEOMETRY_MAXIMUM_PART_VERTICES &&
			part->triangle_count <= STRUCTURE_GEOMETRY_MAXIMUM_PART_TRIANGLES && part->near_count && part->surface_count;
		if (part->drawn)
		{
			result = STRUCTURE_GEOMETRY_ERROR_REFERENCE;
			if (!stock->material(stock->context, part->lightmap_index, part->material_index, &part->stock) ||
				part->stock.vertex_count != part->stock_vertices || part->stock.surface_count != part->stock_surfaces ||
				!part->stock.vertices || part->first_surface > part->stock.surface_count ||
				part->surface_count > part->stock.surface_count - part->first_surface ||
				((version == 2 || lightmap_refs) && !part->stock.lightmap_vertices))
			{
				goto done;
			}
			drawn++;
		}
		else
			geometry->parts_skipped++;
	}
	result = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
	if (vertex_total != column_count(vops) || corner_total != column_count(tidx) || run_total != column_count(srun) ||
		far_total != column_count(frun) || sphere_total != column_count(fsph))
	{
		goto done;
	}

	/* the scratch, as large as the largest part's: the runs of every part
	(each is checked), the rest of the drawn ones */
	for (index = 0; index < part_count; index++)
	{
		if (records[index].surface_count + 1 > largest_surfaces)
			largest_surfaces = records[index].surface_count + 1;
		if (!records[index].drawn)
			continue;
		if (records[index].vertex_count > largest_vertices)
			largest_vertices = records[index].vertex_count;
		if (3 * records[index].triangle_count > largest_corners)
			largest_corners = 3 * records[index].triangle_count;
	}
	result = STRUCTURE_GEOMETRY_ERROR_MEMORY;
	corners = (uint32_t *)work_allocate(stock, ((size_t)largest_corners + 1) * sizeof(uint32_t));
	surface_of = (uint32_t *)work_allocate(stock, ((size_t)largest_vertices + 1) * sizeof(uint32_t));
	stamp = (uint32_t *)work_allocate(stock, ((size_t)largest_vertices + 1) * sizeof(uint32_t));
	copy_of = (uint32_t *)work_allocate(stock, ((size_t)largest_vertices + 1) * sizeof(uint32_t));
	seen = (unsigned char *)work_allocate(stock, (size_t)largest_vertices + 1);
	runs = (uint32_t *)work_allocate(stock, ((size_t)largest_surfaces + 1) * sizeof(uint32_t));
	far = (uint32_t *)work_allocate(stock, ((size_t)largest_surfaces + 1) * 2 * sizeof(uint32_t));
	geometry->parts = (struct structure_geometry_part *)calloc(drawn ? drawn : 1, sizeof(*geometry->parts));
	if (!corners || !surface_of || !stamp || !copy_of || !seen || !runs || !far || !geometry->parts)
		goto done;

	/* each drawn part's room: its vertices, and with version 2 a copy for each
	seam that may be split (in 16 bits), its triangles and runs. All of it is
	known before the block is allocated */
	for (index = 0; index < part_count; index++)
	{
		struct part_record *part = &records[index];
		uint64_t capacity = part->vertex_count;

		if (cancelled(stock))
		{
			result = STRUCTURE_GEOMETRY_ERROR_CANCELLED;
			goto done;
		}
		if (!part->drawn)
			continue;
		result = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
		if (!part_runs(part, srun, runs) || !part_far(part, frun, fsph, far, NULL) ||
			!part_corners(part, tidx, runs, (part->flags & 1) ? far : NULL, corners, surface_of, seen))
		{
			goto done;
		}
		if (version == 2)
			capacity += part_seams_most(part, runs, (part->flags & 1) ? far : NULL, corners, surface_of, stamp);
		part->capacity = (uint32_t)(capacity > STRUCTURE_GEOMETRY_MAXIMUM_PART_VERTICES ?
			STRUCTURE_GEOMETRY_MAXIMUM_PART_VERTICES : capacity);
		room += part->capacity;
		block_size += round_up(3 * (size_t)part->triangle_count * sizeof(uint16_t)) +
			round_up(((size_t)part->surface_count + 1) * sizeof(uint32_t));
		if (part->flags & 1)
			block_size += round_up((size_t)part->surface_count * 2 * sizeof(uint32_t)) +
				round_up((size_t)part->surface_count * 4 * sizeof(float));
	}
	/* (the vertices first, every part's one after the other, then the lightmap
	vertices the same: a buffer each for the renderer) */
	block_size += round_up((size_t)room * STRUCTURE_GEOMETRY_VERTEX_SIZE) +
		round_up((size_t)room * STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE);
	if (bytes)
		*bytes = (size_t)block_size;
	result = STRUCTURE_GEOMETRY_ERROR_MEMORY;
	if (block_size > (uint64_t)((size_t)-1 >> 1))
		goto done;
	geometry->block_size = (size_t)block_size ? (size_t)block_size : 8;
	geometry->block = stock->allocate ? stock->allocate(stock->context, geometry->block_size) :
		malloc(geometry->block_size);
	if (!geometry->block)
	{
		geometry->block_size = 0;
		goto done;
	}
	geometry->release = stock->allocate ? stock->release : NULL;
	geometry->release_context = stock->context;
	geometry->vertices = (unsigned char *)geometry->block;
	geometry->lightmap_vertices = geometry->vertices + round_up((size_t)room * STRUCTURE_GEOMETRY_VERTEX_SIZE);
	geometry->vertex_room = (uint32_t)room;
	memset(geometry->vertices, 0, (size_t)room * STRUCTURE_GEOMETRY_VERTEX_SIZE);
	memset(geometry->lightmap_vertices, 0, (size_t)room * STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE);
	cursor = geometry->lightmap_vertices + round_up((size_t)room * STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE);
	room = 0;

	/* each part's vertices, in order (the running columns go through every
	part, drawn or not) */
	for (index = 0; index < part_count; index++)
	{
		struct part_record *part = &records[index];
		struct structure_geometry_part *out = NULL;
		uint32_t vertex, k, corner, surface;
		int32_t last_index = 0;

		if (cancelled(stock))
		{
			result = STRUCTURE_GEOMETRY_ERROR_CANCELLED;
			goto done;
		}
		/* its surfaces' runs and far level, its triangles (indices from 0 each
		part, every triangle's checked, near or far), and each vertex's
		surface */
		result = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
		if (!part_runs(part, srun, runs) || !part_far(part, frun, fsph, far, NULL))
			goto done;
		for (corner = 0; corner < 3 * part->triangle_count; corner++)
		{
			last_index = (int32_t)((uint32_t)last_index + (uint32_t)unzigzag(tidx->words[part->first_corner + corner]));
			if (last_index < 0 || (uint32_t)last_index >= part->vertex_count)
				goto done;
		}
		if (part->drawn)
		{
			if (!part_corners(part, tidx, runs, (part->flags & 1) ? far : NULL, corners, surface_of, seen))
				goto done;
			out = &geometry->parts[geometry->part_count++];
			out->lightmap_index = part->lightmap_index;
			out->material_index = part->material_index;
			out->first_surface = part->first_surface;
			out->surface_count = part->surface_count;
			out->vertex_count = part->vertex_count;
			out->triangle_count = part->triangle_count;
			out->near_count = part->near_count;
			out->first_vertex = (uint32_t)room;
			out->vertices = geometry->vertices + STRUCTURE_GEOMETRY_VERTEX_SIZE * (size_t)room;
			out->lightmap_vertices = geometry->lightmap_vertices + STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE * (size_t)room;
			room += part->capacity;
			out->triangles = (uint16_t *)cursor;
			cursor += round_up(3 * (size_t)part->triangle_count * sizeof(uint16_t));
			out->runs = (uint32_t *)cursor;
			cursor += round_up(((size_t)part->surface_count + 1) * sizeof(uint32_t));
			memcpy(out->runs, runs, ((size_t)part->surface_count + 1) * sizeof(uint32_t));
			if (part->flags & 1)
			{
				out->far_runs = (uint32_t *)cursor;
				cursor += round_up((size_t)part->surface_count * 2 * sizeof(uint32_t));
				out->spheres = (float *)cursor;
				cursor += round_up((size_t)part->surface_count * 4 * sizeof(float));
				memcpy(out->far_runs, far, (size_t)part->surface_count * 2 * sizeof(uint32_t));
				part_far(part, frun, fsph, NULL, out->spheres);
				memcpy(&out->far_distance, &part->far_bits, 4);
			}
			for (corner = 0; corner < 3 * part->triangle_count; corner++)
				out->triangles[corner] = (uint16_t)corners[corner];
		}
		/* its vertices */
		for (vertex = 0; vertex < part->vertex_count; vertex++)
		{
			uint32_t op = vops->bytes[part->first_vertex + vertex];
			uint32_t base = op & ~(uint32_t)OP_STOCK_TEXTURE;
			unsigned char *v = out ? out->vertices + STRUCTURE_GEOMETRY_VERTEX_SIZE * (size_t)vertex : NULL;
			unsigned char *l = out ? out->lightmap_vertices + STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE * (size_t)vertex : NULL;
			const unsigned char *source = NULL;
			uint32_t reference = 0;

			if (op != OP_LIT)
				reference = vref->words[ref_at++];
			if (op == OP_LIT)
			{
				for (k = 0; k < 3; k++)
				{
					float coordinate;

					last[k] = (int32_t)((uint32_t)last[k] + (uint32_t)unzigzag(vpos->words[position_at++]));
					if (last[k] <= -GRID_LIMIT || last[k] >= GRID_LIMIT)
					{
						result = STRUCTURE_GEOMETRY_ERROR_LAYOUT;
						goto done;
					}
					/* (exact: a power of two's division of an integer under 2^24) */
					coordinate = (float)last[k] / 1024.f;
					if (v)
						memcpy(v + 4 * k, &coordinate, 4);
				}
			}
			else if (base == OP_REF || base == OP_REFP)
			{
				if (v)
				{
					if (reference >= part->stock.vertex_count)
					{
						result = STRUCTURE_GEOMETRY_ERROR_REFERENCE;
						goto done;
					}
					source = part->stock.vertices + STRUCTURE_GEOMETRY_VERTEX_SIZE * (size_t)reference;
				}
			}
			else if (base == OP_REFM)
			{
				uint32_t key = vkey->words[key_at++];
				struct structure_geometry_stock_material other;

				if (v)
				{
					if (!stock->material(stock->context, key >> 16, key & 0xFFFF, &other) || !other.vertices ||
						reference >= other.vertex_count)
					{
						result = STRUCTURE_GEOMETRY_ERROR_REFERENCE;
						goto done;
					}
					source = other.vertices + STRUCTURE_GEOMETRY_VERTEX_SIZE * (size_t)reference;
				}
			}
			else if (base == OP_REFC)
			{
				float point[3];

				if (v)
				{
					if (!stock->collision_vertex(stock->context, reference, point))
					{
						result = STRUCTURE_GEOMETRY_ERROR_REFERENCE;
						goto done;
					}
					memcpy(v, point, 12);
				}
			}
			if (op == OP_REF)
			{
				if (v)
					memcpy(v, source, STRUCTURE_GEOMETRY_VERTEX_SIZE);
			}
			else
			{
				uint32_t packed[3];

				packed[0] = vnrm->words[vector_at++];
				packed[1] = vnrm->words[vector_at++];
				packed[2] = vnrm->words[vector_at++];
				if (v)
				{
					/* (a stock position: its float bits as stored) */
					if (source)
						memcpy(v, source, 12);
					for (k = 0; k < 3; k++)
						write_u32(v + 12 + 4 * k, packed[k]);
					if (op & OP_STOCK_TEXTURE)
						memcpy(v + 24, source + 24, 8);
				}
				if (!(op & OP_STOCK_TEXTURE))
				{
					uint32_t u = vtex->words[texture_at++], w = vtex->words[texture_at++];

					if (v)
					{
						write_u32(v + 24, u);
						write_u32(v + 28, w);
					}
				}
			}
			/* its lightmap vertex: version 2's, its own surface's (below) */
			if (version == 2)
			{
				if (l && !lightmap_vertex_of(part, out->first_surface + surface_of[vertex], v, l))
				{
					result = STRUCTURE_GEOMETRY_ERROR_REFERENCE;
					goto done;
				}
			}
			else if (lops->bytes[part->first_vertex + vertex] == OP_REF)
			{
				uint32_t stock_index = lref->words[lightmap_ref_at++];

				if (l)
				{
					if (stock_index >= part->stock.vertex_count)
					{
						result = STRUCTURE_GEOMETRY_ERROR_REFERENCE;
						goto done;
					}
					memcpy(l, part->stock.lightmap_vertices + STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE * (size_t)stock_index,
						STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE);
				}
			}
			else
			{
				uint32_t radiosity = lvtx->words[lightmap_word_at++], coordinates = lvtx->words[lightmap_word_at++];

				if (l)
				{
					write_u32(l, radiosity);
					write_u32(l + 4, coordinates);
				}
			}
		}
		/* version 2's seams: a vertex of a further surface's triangles whose
		lightmap vertex there is not its own surface's is that surface's copy
		(one a vertex and surface), while there is room in 16 bits */
		if (out && version == 2)
		{
			memset(stamp, 0, (size_t)part->vertex_count * sizeof(uint32_t));
			for (surface = 0; surface < part->surface_count; surface++)
			{
				uint32_t first, count, far_first, far_count, level;

				surface_corners(out->runs, out->far_runs, surface, &first, &count, &far_first, &far_count);
				for (level = 0; level < 2; level++, first = far_first, count = far_count)
				{
					for (corner = first; corner < first + count; corner++)
					{
						uint32_t original = corners[corner];
						unsigned char under[STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE];

						if (surface_of[original] == surface)
							continue;
						if (stamp[original] == surface + 1)
						{
							out->triangles[corner] = (uint16_t)copy_of[original];
							continue;
						}
						if (!lightmap_vertex_of(part, out->first_surface + surface,
							out->vertices + STRUCTURE_GEOMETRY_VERTEX_SIZE * (size_t)original, under))
						{
							result = STRUCTURE_GEOMETRY_ERROR_REFERENCE;
							goto done;
						}
						if (!memcmp(under, out->lightmap_vertices + STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE * (size_t)original,
							STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE))
						{
							continue;
						}
						if (out->vertex_count >= part->capacity)
						{
							geometry->seams_kept++;
							continue;
						}
						memcpy(out->vertices + STRUCTURE_GEOMETRY_VERTEX_SIZE * (size_t)out->vertex_count,
							out->vertices + STRUCTURE_GEOMETRY_VERTEX_SIZE * (size_t)original, STRUCTURE_GEOMETRY_VERTEX_SIZE);
						memcpy(out->lightmap_vertices + STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE * (size_t)out->vertex_count,
							under, STRUCTURE_GEOMETRY_LIGHTMAP_VERTEX_SIZE);
						stamp[original] = surface + 1;
						copy_of[original] = out->vertex_count;
						out->triangles[corner] = (uint16_t)out->vertex_count++;
						geometry->seams_split++;
					}
				}
			}
		}
		if (out)
		{
			geometry->vertex_count += out->vertex_count;
			geometry->triangle_count += out->triangle_count;
		}
	}
	result = STRUCTURE_GEOMETRY_OK;

done:
	columns_free(stock, &columns);
	columns_free(stock, &lightmap_columns);
	work_free(stock, records);
	work_free(stock, corners);
	work_free(stock, surface_of);
	work_free(stock, stamp);
	work_free(stock, copy_of);
	work_free(stock, seen);
	work_free(stock, runs);
	work_free(stock, far);
	if (result != STRUCTURE_GEOMETRY_OK)
		structure_geometry_free(geometry);
	return result;
}
