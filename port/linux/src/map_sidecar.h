/*
MAP_SIDECAR.H

A map's sidecar (map_sidecar.c): a mod's data for the structure BSPs of a
map, read beside the player's unchanged map and never a copy of it, in
mods/<mod>/maps/<map>.prsx. Each section is made for one BSP, and says which
by the fingerprint of the BSP's data it was made from (mod_sidecars.c's
geo1): a BSP whose data is another's (another build of the level, a map
modded there) is not given it, and an edit elsewhere in the map changes
nothing. docs/mods.md has what the game does with it.

The file, little endian:

  header, MAP_SIDECAR_HEADER_SIZE bytes:
    "PRSX", u32 format (2), u32 section_count (1 to 4096), u32 flags (0)
  directory, section_count entries of MAP_SIDECAR_ENTRY_SIZE bytes, sorted by
  (type as a little-endian u32, bsp, collv), each key once:
    fourcc type, u16 bsp, u16 flags, u32 collv (0 for the types this build
    knows), u64 offset, u64 csize, u64 usize, u64 fingerprint (of the BSP
    `bsp` the section is made for), u8 sha256[32]
  sections, each csize bytes at its offset, after the directory, no two
  sharing a byte

An entry's flags:

  MAP_SIDECAR_REQUIRED  a reader that does not know the type refuses the file
  bits 12 to 15         its codec: 0 stored (csize is usize), 1 zlib

and every other bit 0. sha256 is the SHA-256 of the section's usize bytes as
its codec gives them back, taken as they are inflated (in pieces): a section
is used only if it is its directory's.

A section is at most 1 GB as it inflates, the sections of the types this
build knows at most 2 GB in all, and over 16 MB at most 64 times the file's
size (a sidecar's zlib is 3 to 5). Every count, offset and size is checked
against the file before it is used: the file is untrusted input.
*/

#ifndef MAP_SIDECAR_H
#define MAP_SIDECAR_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum
{
	MAP_SIDECAR_HEADER_SIZE = 16,
	MAP_SIDECAR_ENTRY_SIZE = 76,
	MAP_SIDECAR_FORMAT = 2,
	MAP_SIDECAR_MAXIMUM_SECTIONS = 4096,
	MAP_SIDECAR_MAXIMUM_SECTION_BYTES = 1024 * 1024 * 1024,
	MAP_SIDECAR_MAXIMUM_RATIO = 64,
};

/* a file is no more than 2 GB (stdio's offsets on every build), and what its
known sections inflate to no more than 2 GB, and over 16 MB no more than 64
times the file's size */
#define MAP_SIDECAR_MAXIMUM_FILE_BYTES 0x7FFFFFFFULL
#define MAP_SIDECAR_MAXIMUM_TOTAL_BYTES 0x80000000ULL
#define MAP_SIDECAR_RATIO_FLOOR (16ULL * 1024 * 1024)

enum
{
	MAP_SIDECAR_REQUIRED = 0x0001,
	MAP_SIDECAR_CODEC_SHIFT = 12,
	MAP_SIDECAR_CODEC_MASK = 0xF000,
	MAP_SIDECAR_FLAGS_KNOWN = MAP_SIDECAR_REQUIRED | MAP_SIDECAR_CODEC_MASK,
};

enum map_sidecar_codec
{
	MAP_SIDECAR_CODEC_STORED = 0,
	MAP_SIDECAR_CODEC_ZLIB = 1,
};

#define MAP_SIDECAR_FOURCC(a, b, c, d) \
	((uint32_t)(unsigned char)(a) | (uint32_t)(unsigned char)(b) << 8 | \
	 (uint32_t)(unsigned char)(c) << 16 | (uint32_t)(unsigned char)(d) << 24)

/* the section types this build knows: a BSP's render geometry and its
lightmap coordinates (structure_geometry.c). A section of another type is
skipped, unless it is REQUIRED */
#define MAP_SIDECAR_GEOM MAP_SIDECAR_FOURCC('G', 'E', 'O', 'M')
#define MAP_SIDECAR_LMUV MAP_SIDECAR_FOURCC('L', 'M', 'U', 'V')

int map_sidecar_type_known(uint32_t type);

/* a byte range to read from: read gives size bytes at offset and returns 1,
or 0 if it could not */
struct map_sidecar_source
{
	void *context;
	int (*read)(void *context, uint64_t offset, void *buffer, size_t size);
	uint64_t size;
};

void map_sidecar_source_memory(struct map_sidecar_source *source, const void *bytes, uint64_t size);
/* a stdio file opened "rb" by the caller, who keeps it open while the
source is used: 1, or 0 if its size cannot be known or is over 2 GB */
int map_sidecar_source_file(struct map_sidecar_source *source, FILE *file);

struct map_sidecar_entry
{
	uint32_t type;
	uint16_t bsp;
	uint16_t flags;
	uint32_t collv;
	uint64_t offset;
	uint64_t csize;
	uint64_t usize;
	uint64_t fingerprint;
	unsigned char sha256[32];
};

struct map_sidecar
{
	struct map_sidecar_source source;
	uint32_t section_count;
	struct map_sidecar_entry *entries;
};

enum map_sidecar_result
{
	MAP_SIDECAR_OK,
	MAP_SIDECAR_ERROR_READ,
	MAP_SIDECAR_ERROR_SIGNATURE,
	MAP_SIDECAR_ERROR_FORMAT,
	MAP_SIDECAR_ERROR_HEADER,
	MAP_SIDECAR_ERROR_DIRECTORY,
	MAP_SIDECAR_ERROR_REQUIRED,
	MAP_SIDECAR_ERROR_MEMORY,
	MAP_SIDECAR_ERROR_SIZE,
	MAP_SIDECAR_ERROR_HASH,
	MAP_SIDECAR_ERROR_LIMIT,
	MAP_SIDECAR_ERROR_NOT_FILE,
	MAP_SIDECAR_ERROR_CANCELLED,
};

/* what a result says, for the log */
const char *map_sidecar_result_string(enum map_sidecar_result result);

/* the header and directory read and checked: at least one section, every
section inside the file (with no sum that wraps) and after the directory, no
flag bit the format does not give, a codec this build reads, the directory
sorted with each key once, no two sections sharing a byte, every REQUIRED
type known, the known types' collv 0, and the limits. On MAP_SIDECAR_OK,
map_sidecar_close frees it */
enum map_sidecar_result map_sidecar_open(struct map_sidecar *sidecar, const struct map_sidecar_source *source);
void map_sidecar_close(struct map_sidecar *sidecar);
/* the file at `path` opened (the port's stdio, which the game's code does not
share) and read by map_sidecar_open, kept open in *file while it is used:
map_sidecar_close_file closes both. It is opened without waiting and then
looked at: a pipe, a device or a folder of the name (put there since it was
listed) is MAP_SIDECAR_ERROR_NOT_FILE, never waited on */
enum map_sidecar_result map_sidecar_open_file(struct map_sidecar *sidecar, const char *path, FILE **file);
void map_sidecar_close_file(struct map_sidecar *sidecar, FILE *file);

/* the entry of `type` for BSP `bsp`: its index, and in *fingerprint the
fingerprint it is made for; -1 if there is none */
long map_sidecar_find(const struct map_sidecar *sidecar, uint32_t type, uint16_t bsp, uint64_t *fingerprint);

/* section index inflated as its codec gives it back, in pieces: into
`buffer` (its usize bytes) if there is one, else only hashed; its SHA-256
taken and compared with the directory's if `hash`. Exactly usize bytes, the
stream ending at the end of its csize bytes with nothing after; a stream that
would give more is stopped where it passes usize. MAP_SIDECAR_OK or what was
wrong (buffer's bytes are then not to be used). With `cancel`, a piece at a
time: once *cancel is set (by another thread: read atomically),
MAP_SIDECAR_ERROR_CANCELLED */
enum map_sidecar_result map_sidecar_inflate(const struct map_sidecar *sidecar, uint32_t index, void *buffer,
	int hash, const int *cancel);

/* whether `leaf` is the file name of `map_name`'s sidecar: "<map>.prsx", the
map's name and the extension in any case, and nothing else */
int map_sidecar_name_is(const char *leaf, const char *map_name);

#endif
