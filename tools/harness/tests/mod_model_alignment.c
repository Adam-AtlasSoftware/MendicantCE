/* A mod model's geometry is placed at the alignment its layout asks for (port/linux/game/mod_models.c's
geometry_allocate, which gives it to XPhysicalAlloc, and xbox_memory.c's platform_contiguous_alloc, which places a
block's first page at that alignment from the window's base: the mirror's segments are counted from it). Both are
compiled from the sources over a small window of real pages whose base is aligned to a segment, as the game's is. */
#include "harness.h"

#include <pthread.h>
#include <sys/mman.h>

typedef int BOOL;
typedef unsigned long DWORD;
typedef unsigned long SIZE_T;
typedef unsigned long ULONG_PTR;
typedef void *LPVOID;
#define WINAPI
#define ERROR_NOT_ENOUGH_MEMORY 8
#define SetLastError(error) ((void)(error))

#define SEGMENT 0x400000UL
static unsigned long window_base;
#define PLATFORM_CONTIGUOUS_BASE window_base
#define PLATFORM_CONTIGUOUS_SIZE 0x1000000UL
#define PLATFORM_ANY_PHYSICAL_ADDRESS 0xffffffffUL
#define PAGE_SIZE_BYTES 0x1000UL
#define CONTIGUOUS_PAGE_COUNT (0x1000000UL / PAGE_SIZE_BYTES)
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_WRITECOMBINE 0x400
#define PAGE_NOCACHE 0x200

static DWORD page_protection[CONTIGUOUS_PAGE_COUNT];
static unsigned long block_page_count[CONTIGUOUS_PAGE_COUNT];
static unsigned long block_first_page[CONTIGUOUS_PAGE_COUNT];
static BOOL arena_reserved = TRUE;
static pthread_mutex_t arena_lock = PTHREAD_MUTEX_INITIALIZER;

static void platform_log(const char *format, ...)
{
	(void)format;
}

static void memory_watch_forget(const void *address, unsigned long size)
{
	(void)address;
	(void)size;
}

static int halo_fresh_memory_fill(void)
{
	return 0;
}

#define _error_silent 0
static char error_text[512];
static void error(int category, const char *format, ...)
{
	va_list arguments;

	(void)category;
	va_start(arguments, format);
	vsnprintf(error_text, sizeof(error_text), format, arguments);
	va_end(arguments);
}

static struct { unsigned long contiguous_bytes; } mod_models_globals;
#define MAXIMUM_CONTIGUOUS_GEOMETRY_BYTES (12UL * 1024 * 1024)

/* the heap's blocks with a guard after them, checked as they are let go of (a write past a block is found
where it was made, not where it corrupts something) */
#define GUARD 64
static void *guarded_malloc(size_t size)
{
	unsigned char *block = malloc(size + GUARD + sizeof(size_t));

	*(size_t *)block = size;
	memset(block + sizeof(size_t) + size, 0xA5, GUARD);
	return block + sizeof(size_t);
}

static void guarded_free(void *memory)
{
	unsigned char *block = (unsigned char *)memory - sizeof(size_t);
	size_t size = *(size_t *)block, index;

	for (index = 0; index < GUARD; index++)
		CHECK(block[sizeof(size_t) + size + index] == 0xA5, "a block of %lu bytes was written past its end",
			(unsigned long)size);
	free(block);
}

#define malloc guarded_malloc
#define free guarded_free
#define system_malloc guarded_malloc
#define system_free guarded_free

/* the model code's own types, as the renderer's headers define them for it, in the sizes it relies on */
typedef unsigned short word;
typedef short _geometry_short;
struct tag_block { long count; void *address; void *definition; };
struct tag_reference { char reserved[16]; };
struct triangle_buffer { const word *strips; long count; };
struct vertex_buffer { const void *vertices; long count; };
struct model { struct tag_block geometries; };
struct model_region;
struct model_region_permutation;
struct model_vertex_uncompressed { byte bytes[0x44]; };
struct model_vertex_compressed { byte bytes[0x20]; };
enum { _rasterizer_vertex_type_model_uncompressed, _rasterizer_vertex_type_model_compressed };
enum { _triangle_buffer_type_precompiled_strip = 1 };
#define RASTERIZER_MAXIMUM_NODES_PER_MODEL 64
#define MAXIMUM_REGIONS_PER_MODEL 4
#define MAXIMUM_PERMUTATIONS_PER_MODEL_REGION 4
#define MAXIMUM_MARKERS_PER_MODEL 4
#define MAXIMUM_GEOMETRIES_PER_MODEL 4
#define MAXIMUM_SHADERS_PER_MODEL 4
#define MAXIMUM_NODES_PER_MODEL_GEOMETRY_PART 22
#define MODEL_BLEND_SHARED_NORMALS_BIT 0
#define PART_LOCAL_NODES_BIT 1
#define NULL_LINK 0xFF
#define PART_SHADER_OFFSET 0x04
#define PART_PREVIOUS_OFFSET 0x06
#define PART_NEXT_OFFSET 0x07
#define PART_CENTROID_OFFSET 0x14

#include "types.inc"

/* the model code's other calls, as the renderer and the file's readers make them: the vertices and strips
are what is written where the layout puts them, which is what is looked at */
static unsigned long mods_read_be32(byte const *bytes)
{
	return ((unsigned long)bytes[0] << 24) | ((unsigned long)bytes[1] << 16) | ((unsigned long)bytes[2] << 8) | bytes[3];
}
static unsigned long mods_read_be16(byte const *bytes)
{
	return ((unsigned long)bytes[0] << 8) | bytes[1];
}
static short mods_read_short(byte const *bytes)
{
	return (short)mods_read_be16(bytes);
}
static void read_point(byte const *bytes, real_point3d *point)
{
	(void)bytes;
	point->x = point->y = point->z = 0.0f;
}
static long rasterizer_geometry_get_vertex_size(int type)
{
	return type == _rasterizer_vertex_type_model_compressed ? 0x20 : 0x44;
}
static boolean part_vertices_read(struct model_file const *file, struct file_part const *part,
	struct model_vertex_uncompressed *vertices)
{
	(void)file; (void)part; (void)vertices;
	return TRUE;
}
static boolean shared_normals_blend(struct model_vertex_uncompressed *vertices, long count)
{
	(void)vertices; (void)count;
	return TRUE;
}
static void part_centroid_nodes(struct model_geometry_part *part, struct model_vertex_uncompressed const *vertices,
	long count, long node_count)
{
	(void)part; (void)vertices; (void)count; (void)node_count;
}
static boolean part_palette_make(void *palette, struct model_vertex_uncompressed const *vertices, long count)
{
	(void)palette; (void)vertices; (void)count;
	return TRUE;
}
#define csmemset memset
static void d3d8_geometry_named(const void *base, unsigned long size, const char *name)
{
	(void)base; (void)size; (void)name;
}
/* what the renderer was given: each part's vertices and strip, where they are and how long */
static struct { const unsigned char *vertices[8], *strips[8]; unsigned long vertex_bytes[8], strip_bytes[8]; long count; }
	made_log;
static void rasterizer_geometry_compress_vertices(int type, long count, void *destination, long destination_bytes,
	const void *source, long source_bytes)
{
	(void)type; (void)count; (void)source; (void)source_bytes;
	memset(destination, 0xCC, (size_t)destination_bytes);
	made_log.vertices[made_log.count] = destination;
	made_log.vertex_bytes[made_log.count] = (unsigned long)destination_bytes;
}
static boolean rasterizer_vertex_buffer_new(struct vertex_buffer *buffer, int type, long count, const void *vertices,
	long bytes)
{
	(void)buffer; (void)type; (void)count; (void)vertices; (void)bytes;
	return TRUE;
}
static boolean rasterizer_triangle_buffer_new(struct triangle_buffer *buffer, int type, long count, const word *strips)
{
	(void)buffer; (void)type;
	/* (a strip of count triangles has count + 2 indices) */
	made_log.strips[made_log.count] = (const unsigned char *)strips;
	made_log.strip_bytes[made_log.count] = ((unsigned long)count + 2) * sizeof(word);
	made_log.count++;
	return TRUE;
}

#include "alignment.inc"

int main(int argc, char **argv)
{
	const char *which = argc > 1 ? argv[1] : "";
	boolean contiguous;
	unsigned char *geometry;
	void *first;
	void *reserved = mmap(NULL, PLATFORM_CONTIGUOUS_SIZE + SEGMENT, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
		-1, 0);

	CHECK(reserved != MAP_FAILED, "window");
	/* (the window's base aligned to a segment, as 0x80000000's is) */
	window_base = ((unsigned long)reserved + SEGMENT - 1) & ~(SEGMENT - 1);
	if (!strcmp(which, "aligned"))
	{
		/* a small block first, then a geometry aligned to a segment: top-down first fit would put it just below the
		small one, a page boundary and not a segment's */
		first = geometry_allocate(0x19000UL, 0x1000UL, &contiguous);
		CHECK(contiguous && first, "the first block");
		CHECK(!error_text[0], "nothing said of a geometry that is in the window");
		geometry = geometry_allocate(0x20001UL, SEGMENT, &contiguous);
		CHECK(contiguous && geometry, "the geometry is in the window");
		CHECK(((unsigned long)geometry - PLATFORM_CONTIGUOUS_BASE) % SEGMENT == 0,
			"its start is a segment's from the window's base (at %lx)", (unsigned long)geometry - PLATFORM_CONTIGUOUS_BASE);
		/* a geometry that fits less: aligned to the power of two it fits */
		geometry = geometry_allocate(0x3001UL, 0x4000UL, &contiguous);
		CHECK(contiguous && ((unsigned long)geometry - PLATFORM_CONTIGUOUS_BASE) % 0x4000UL == 0,
			"and a smaller one's to its own power of two (at %lx)", (unsigned long)geometry - PLATFORM_CONTIGUOUS_BASE);
		/* (the mods' share of the contiguous memory is charged the blocks' sizes, not their alignment) */
		CHECK(mod_models_globals.contiguous_bytes == 0x19000UL + 0x20001UL + 0x3001UL,
			"the blocks' bytes counted (%lx)", mod_models_globals.contiguous_bytes);
		return 0;
	}
	if (!strcmp(which, "geometries"))
	{
		/* a model of three parts in two geometries laid out as a file's (offsets in its bytes): a small part
		first, then one of exactly a segment of vertices (131072 of 32 bytes), then another that would span the
		next segment's end. geometries_make places each so that none spans two segments, in a geometry aligned
		for it */
		static struct file_part parts[3];
		static byte bytes[0x80000];
		static struct model_file file;
		static struct mod_model made;
		static const long vertex_counts[3] = { 1, 131072, 40000 };
		static const long strip_counts[3] = { 9, 70000, 20 };
		const long vertex_size = 0x20;
		unsigned long base, alignment_asked = 0, total = 0, vertex_offsets[3], strip_offsets[3];
		struct mod_models_layout_part layout[3];
		const char *reason = NULL;
		long part, index;

		memset(&file, 0, sizeof(file));
		file.bytes = bytes;
		file.size = sizeof(bytes);
		file.node_count = 1;
		/* (two geometries, the first of one part and the second of two, so that the second's parts are the
		model's 1 and 2, not its geometry's 0 and 1) */
		file.geometry_count = 2;
		file.geometry_part_counts[0] = 1;
		file.geometry_part_counts[1] = 2;
		file.parts = parts;
		file.part_count = 3;
		for (part = 0; part < 3; part++)
		{
			parts[part].offset = (unsigned long)part * 0x80;
			parts[part].vertex_count = vertex_counts[part];
			parts[part].strip_index_count = strip_counts[part];
			parts[part].strip = 0x1000 + (unsigned long)part * 0x2000;
			/* (the strips' indices in the file: part + 1, then the index, each a big-endian word) */
			for (index = 0; index < strip_counts[part] && index < 100; index++)
			{
				bytes[parts[part].strip + 2 * (unsigned long)index] = (byte)(part + 1);
				bytes[parts[part].strip + 2 * (unsigned long)index + 1] = (byte)index;
			}
			layout[part].vertex_bytes = (unsigned long)vertex_counts[part] * (unsigned long)vertex_size;
			layout[part].strip_bytes = (unsigned long)strip_counts[part] * sizeof(word);
		}
		total = mod_models_layout(layout, 3, vertex_offsets, strip_offsets, &alignment_asked);
		/* (the second part is a whole segment, at the second segment's start: a block of exactly a segment
		at a nonzero offset is moved, not left across two) */
		CHECK(vertex_offsets[1] == SEGMENT, "a segment-long block is placed at a segment (at %lx)", vertex_offsets[1]);
		CHECK(alignment_asked == SEGMENT, "the geometry is aligned to a segment");
		/* a block taken first, so that a first fit would not land on a segment */
		CHECK(geometry_allocate(0x19000UL, 0x1000UL, &contiguous), "the first block");
		CHECK(geometries_make(&made, &file, &reason), "the model is made (%s)", reason ? reason : "");
		CHECK(made.geometry_contiguous && made.geometry && made.geometry_size == total + 1,
			"its geometry is in the window, of the layout's size");
		base = (unsigned long)made.geometry - PLATFORM_CONTIGUOUS_BASE;
		CHECK(base % SEGMENT == 0, "its start is where the allocation was asked to align it (at %lx)", base);
		CHECK(made_log.count == 3, "three parts' buffers made");
		for (part = 0; part < 3; part++)
		{
			unsigned long vertex_at = (unsigned long)(made_log.vertices[part] - made.geometry);
			unsigned long strip_at = (unsigned long)(made_log.strips[part] - made.geometry);

			/* (each within the geometry, where the layout put it, and spanning no two segments) */
			CHECK(vertex_at == vertex_offsets[part] && strip_at == strip_offsets[part],
				"part %ld's vertices at %lx and strip at %lx are where the layout put them", part, vertex_at, strip_at);
			CHECK(vertex_at + made_log.vertex_bytes[part] <= made.geometry_size &&
				strip_at + made_log.strip_bytes[part] <= made.geometry_size, "part %ld is within the geometry", part);
			CHECK((base + vertex_at) / SEGMENT == (base + vertex_at + made_log.vertex_bytes[part] - 1) / SEGMENT,
				"part %ld's vertices span two segments (at %lx)", part, vertex_at);
			CHECK((base + strip_at) / SEGMENT == (base + strip_at + made_log.strip_bytes[part] - 1) / SEGMENT,
				"part %ld's strip spans two segments", part);
			/* (the strip's first indices as the file has them, the vertices as compressed) */
			CHECK(((const word *)made_log.strips[part])[0] == (word)(((part + 1) << 8) | 0),
				"part %ld's strip was written where its buffer was told it is", part);
			CHECK(*made_log.vertices[part] == 0xCC, "part %ld's vertices were written", part);
		}
		return 0;
	}
	if (!strcmp(which, "heap"))
	{
		/* past the contiguous bytes a mod's models may take: the heap's, the alignment not asked of it */
		geometry = geometry_allocate(MAXIMUM_CONTIGUOUS_GEOMETRY_BYTES + 1, SEGMENT, &contiguous);
		CHECK(!contiguous && geometry && !platform_is_in_window(geometry), "in the heap");
		CHECK(strstr(error_text, "is in the heap, not the contiguous memory"), "said in the log (%s)", error_text);
		return 0;
	}
	CHECK(0, "no case %s", which);
	return 1;
}
