/*
MAP_SIDECAR.C

The sidecar reader (map_sidecar.h has the format). C89 and no game headers,
so that the tests build it as it is (tools/test_map_sidecar.py).
*/

#include "map_sidecar.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#if defined(HALO_GUEST)
#include <fcntl.h>
#include <unistd.h>
#include "posix.h"
#elif defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../game/mcc_sha256.h"
/* the port's zlib, the one that unpacks the maps */
#include "../../third_party/zlib/zlib_prefixed.h"

enum
{
	PIECE_SIZE = 256 * 1024,
};

/* ---------- little-endian fields */

static uint32_t read_u16(const unsigned char *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t read_u32(const unsigned char *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t read_u64(const unsigned char *p)
{
	return (uint64_t)read_u32(p) | (uint64_t)read_u32(p + 4) << 32;
}

int map_sidecar_type_known(uint32_t type)
{
	return type == MAP_SIDECAR_GEOM || type == MAP_SIDECAR_LMUV;
}

/* ---------- sources */

static int memory_read(void *context, uint64_t offset, void *buffer, size_t size)
{
	memcpy(buffer, (const unsigned char *)context + offset, size);
	return 1;
}

void map_sidecar_source_memory(struct map_sidecar_source *source, const void *bytes, uint64_t size)
{
	source->context = (void *)bytes;
	source->read = memory_read;
	source->size = size;
}

static int file_read(void *context, uint64_t offset, void *buffer, size_t size)
{
	FILE *file = (FILE *)context;

	/* (stdio's long offsets: map_sidecar_source_file refuses a file past 2 GB) */
	if (offset > (uint64_t)LONG_MAX || fseek(file, (long)offset, SEEK_SET) != 0)
		return 0;
	return fread(buffer, 1, size, file) == size;
}

int map_sidecar_source_file(struct map_sidecar_source *source, FILE *file)
{
	long size;

	if (!file || fseek(file, 0, SEEK_END) != 0)
		return 0;
	size = ftell(file);
	if (size < 0 || (uint64_t)size > MAP_SIDECAR_MAXIMUM_FILE_BYTES)
		return 0;
	source->context = file;
	source->read = file_read;
	source->size = (uint64_t)size;
	return 1;
}

/* size bytes at offset of the source (checked inside it) */
static int source_read(const struct map_sidecar_source *source, uint64_t offset, void *buffer, size_t size)
{
	if (offset > source->size || (uint64_t)size > source->size - offset)
		return 0;
	if (!size)
		return 1;
	return source->read(source->context, offset, buffer, size);
}

/* ---------- the header and directory */

const char *map_sidecar_result_string(enum map_sidecar_result result)
{
	switch (result)
	{
		case MAP_SIDECAR_OK: return "ok";
		case MAP_SIDECAR_ERROR_READ: return "it could not be read";
		case MAP_SIDECAR_ERROR_SIGNATURE: return "it is not a map sidecar";
		case MAP_SIDECAR_ERROR_FORMAT: return "it is of a format this build does not read";
		case MAP_SIDECAR_ERROR_HEADER: return "its header is malformed";
		case MAP_SIDECAR_ERROR_DIRECTORY: return "its directory is malformed";
		case MAP_SIDECAR_ERROR_REQUIRED: return "it has a required section of a type this build does not know";
		case MAP_SIDECAR_ERROR_MEMORY: return "out of memory";
		case MAP_SIDECAR_ERROR_SIZE: return "a section is not the size its directory says";
		case MAP_SIDECAR_ERROR_HASH: return "a section's SHA-256 is not its directory's";
		case MAP_SIDECAR_ERROR_LIMIT: return "its sections inflate to more than a build reads of a file this size";
		case MAP_SIDECAR_ERROR_NOT_FILE: return "it is not a file";
		case MAP_SIDECAR_ERROR_CANCELLED: return "its reading was stopped";
	}
	return "?";
}

/* the directory's order: type (as its little-endian u32), BSP, collision
version */
static int key_compare(const struct map_sidecar_entry *x, const struct map_sidecar_entry *y)
{
	if (x->type != y->type)
		return x->type < y->type ? -1 : 1;
	if (x->bsp != y->bsp)
		return x->bsp < y->bsp ? -1 : 1;
	if (x->collv != y->collv)
		return x->collv < y->collv ? -1 : 1;
	return 0;
}

static int entry_compare(const void *a, const void *b)
{
	const struct map_sidecar_entry *x = *(const struct map_sidecar_entry *const *)a;
	const struct map_sidecar_entry *y = *(const struct map_sidecar_entry *const *)b;

	/* (two sections of bytes at one offset share a byte whichever is first:
	empty ones are not compared) */
	return x->offset < y->offset ? -1 : x->offset > y->offset ? 1 : 0;
}

enum map_sidecar_result map_sidecar_open(struct map_sidecar *sidecar, const struct map_sidecar_source *source)
{
	unsigned char header[MAP_SIDECAR_HEADER_SIZE];
	unsigned char *directory = NULL;
	const struct map_sidecar_entry **order = NULL;
	enum map_sidecar_result result = MAP_SIDECAR_OK;
	uint64_t directory_end, total = 0, end;
	uint32_t index;

	memset(sidecar, 0, sizeof(*sidecar));
	sidecar->source = *source;
	if (!source_read(source, 0, header, sizeof(header)))
		return source->size < MAP_SIDECAR_HEADER_SIZE ? MAP_SIDECAR_ERROR_SIGNATURE : MAP_SIDECAR_ERROR_READ;
	if (memcmp(header, "PRSX", 4) != 0)
		return MAP_SIDECAR_ERROR_SIGNATURE;
	if (read_u32(header + 4) != MAP_SIDECAR_FORMAT)
		return MAP_SIDECAR_ERROR_FORMAT;
	sidecar->section_count = read_u32(header + 8);
	if (read_u32(header + 12) != 0 || !sidecar->section_count ||
		sidecar->section_count > MAP_SIDECAR_MAXIMUM_SECTIONS)
	{
		sidecar->section_count = 0;
		return MAP_SIDECAR_ERROR_HEADER;
	}
	directory_end = MAP_SIDECAR_HEADER_SIZE + (uint64_t)sidecar->section_count * MAP_SIDECAR_ENTRY_SIZE;
	if (directory_end > source->size)
	{
		sidecar->section_count = 0;
		return MAP_SIDECAR_ERROR_DIRECTORY;
	}
	directory = (unsigned char *)malloc((size_t)sidecar->section_count * MAP_SIDECAR_ENTRY_SIZE);
	sidecar->entries = (struct map_sidecar_entry *)calloc(sidecar->section_count, sizeof(struct map_sidecar_entry));
	order = (const struct map_sidecar_entry **)malloc(sidecar->section_count * sizeof(*order));
	if (!directory || !sidecar->entries || !order)
	{
		result = MAP_SIDECAR_ERROR_MEMORY;
		goto done;
	}
	if (!source_read(source, MAP_SIDECAR_HEADER_SIZE, directory,
			(size_t)sidecar->section_count * MAP_SIDECAR_ENTRY_SIZE))
	{
		result = MAP_SIDECAR_ERROR_READ;
		goto done;
	}
	for (index = 0; index < sidecar->section_count; index++)
	{
		const unsigned char *p = directory + (size_t)index * MAP_SIDECAR_ENTRY_SIZE;
		struct map_sidecar_entry *entry = &sidecar->entries[index];
		uint32_t codec;

		entry->type = read_u32(p);
		entry->bsp = (uint16_t)read_u16(p + 4);
		entry->flags = (uint16_t)read_u16(p + 6);
		entry->collv = read_u32(p + 8);
		entry->offset = read_u64(p + 12);
		entry->csize = read_u64(p + 20);
		entry->usize = read_u64(p + 28);
		entry->fingerprint = read_u64(p + 36);
		memcpy(entry->sha256, p + 44, 32);
		codec = (entry->flags & MAP_SIDECAR_CODEC_MASK) >> MAP_SIDECAR_CODEC_SHIFT;
		/* (offset and size checked apart, so that no sum of two wraps) */
		if ((entry->flags & ~MAP_SIDECAR_FLAGS_KNOWN) || entry->offset < directory_end ||
			entry->offset > source->size || entry->csize > source->size - entry->offset ||
			entry->usize > MAP_SIDECAR_MAXIMUM_SECTION_BYTES ||
			(codec != MAP_SIDECAR_CODEC_STORED && codec != MAP_SIDECAR_CODEC_ZLIB) ||
			(codec == MAP_SIDECAR_CODEC_STORED && entry->csize != entry->usize))
		{
			result = MAP_SIDECAR_ERROR_DIRECTORY;
			goto done;
		}
		if (!map_sidecar_type_known(entry->type))
		{
			if (entry->flags & MAP_SIDECAR_REQUIRED)
			{
				result = MAP_SIDECAR_ERROR_REQUIRED;
				goto done;
			}
		}
		else
		{
			/* (the types known have no collision version: it is for the
			sections of a type this build skips) */
			if (entry->collv != 0)
			{
				result = MAP_SIDECAR_ERROR_DIRECTORY;
				goto done;
			}
			/* (a section this build skips is not read, and not counted: what a
			build reads is what it limits) */
			total += entry->usize;
		}
		/* (sorted by type, BSP and collision version, each key once) */
		if (index > 0 && key_compare(&sidecar->entries[index - 1], entry) >= 0)
		{
			result = MAP_SIDECAR_ERROR_DIRECTORY;
			goto done;
		}
		order[index] = entry;
	}
	/* (what the sections inflate to is limited, in all and against the size of
	the file: a few KB of zlib can inflate to a GB) */
	if (total > MAP_SIDECAR_MAXIMUM_TOTAL_BYTES ||
		(total > MAP_SIDECAR_RATIO_FLOOR && total / MAP_SIDECAR_MAXIMUM_RATIO > source->size))
	{
		result = MAP_SIDECAR_ERROR_LIMIT;
		goto done;
	}
	/* (no two sections share a byte: an empty section has none, so it is
	accepted wherever it is, inside another's range or not) */
	qsort((void *)order, sidecar->section_count, sizeof(*order), entry_compare);
	for (index = 0, end = 0; index < sidecar->section_count; index++)
	{
		if (!order[index]->csize)
			continue;
		if (end > order[index]->offset)
		{
			result = MAP_SIDECAR_ERROR_DIRECTORY;
			goto done;
		}
		end = order[index]->offset + order[index]->csize;
	}

done:
	free(directory);
	free((void *)order);
	if (result != MAP_SIDECAR_OK)
	{
		free(sidecar->entries);
		sidecar->entries = NULL;
		sidecar->section_count = 0;
	}
	return result;
}

void map_sidecar_close(struct map_sidecar *sidecar)
{
	free(sidecar->entries);
	memset(sidecar, 0, sizeof(*sidecar));
}

#ifndef _WIN32
/* whether an open descriptor is a file of bytes: not a pipe, a device or a
folder (the guest's from the host, posix_files.c) */
static int descriptor_is_file(int descriptor)
{
#ifdef HALO_GUEST
	struct posix_file_information information;

	return posix_fstat(descriptor, &information) == 0 && (information.flags & _posix_file_is_regular);
#else
	struct stat information;

	return fstat(descriptor, &information) == 0 && S_ISREG(information.st_mode);
#endif
}
#endif

enum map_sidecar_result map_sidecar_open_file(struct map_sidecar *sidecar, const char *path, FILE **file)
{
	struct map_sidecar_source source;
	enum map_sidecar_result result;

	memset(sidecar, 0, sizeof(*sidecar));
	*file = NULL;
#ifdef _WIN32
	*file = fopen(path, "rb");
	if (*file && GetFileType((HANDLE)_get_osfhandle(_fileno(*file))) != FILE_TYPE_DISK)
	{
		fclose(*file);
		*file = NULL;
		return MAP_SIDECAR_ERROR_NOT_FILE;
	}
#else
	{
		/* (opened without waiting, then looked at: a pipe put in its place
		since it was listed would wait for a writer) */
		int descriptor = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);

		if (descriptor < 0)
			return MAP_SIDECAR_ERROR_READ;
		if (!descriptor_is_file(descriptor))
		{
			close(descriptor);
			return MAP_SIDECAR_ERROR_NOT_FILE;
		}
		*file = fdopen(descriptor, "rb");
		if (!*file)
		{
			close(descriptor);
			return MAP_SIDECAR_ERROR_READ;
		}
	}
#endif
	if (!*file || !map_sidecar_source_file(&source, *file))
	{
		if (*file)
			fclose(*file);
		*file = NULL;
		return MAP_SIDECAR_ERROR_READ;
	}
	result = map_sidecar_open(sidecar, &source);
	if (result != MAP_SIDECAR_OK)
	{
		fclose(*file);
		*file = NULL;
	}
	return result;
}

void map_sidecar_close_file(struct map_sidecar *sidecar, FILE *file)
{
	map_sidecar_close(sidecar);
	if (file)
		fclose(file);
}

long map_sidecar_find(const struct map_sidecar *sidecar, uint32_t type, uint16_t bsp, uint64_t *fingerprint)
{
	uint32_t index;

	for (index = 0; index < sidecar->section_count; index++)
	{
		const struct map_sidecar_entry *entry = &sidecar->entries[index];

		if (entry->type == type && entry->bsp == bsp && entry->collv == 0)
		{
			if (fingerprint)
				*fingerprint = entry->fingerprint;
			return (long)index;
		}
	}
	return -1;
}

/* ---------- sections */

/* whether the caller has stopped the read (another thread sets it) */
static int cancelled(const int *cancel)
{
	return cancel && __atomic_load_n(cancel, __ATOMIC_ACQUIRE);
}

enum map_sidecar_result map_sidecar_inflate(const struct map_sidecar *sidecar, uint32_t index, void *buffer,
	int hash, const int *cancel)
{
	const struct map_sidecar_entry *entry;
	struct mcc_sha256 context;
	unsigned char digest[32];
	unsigned char *in = NULL, *scratch = NULL, *out = (unsigned char *)buffer;
	enum map_sidecar_result result = MAP_SIDECAR_OK;
	uint64_t done = 0;
	uint32_t codec;

	if (index >= sidecar->section_count)
		return MAP_SIDECAR_ERROR_READ;
	entry = &sidecar->entries[index];
	codec = (entry->flags & MAP_SIDECAR_CODEC_MASK) >> MAP_SIDECAR_CODEC_SHIFT;
	in = (unsigned char *)malloc(PIECE_SIZE);
	scratch = (unsigned char *)malloc(PIECE_SIZE);
	if (!in || !scratch)
	{
		result = MAP_SIDECAR_ERROR_MEMORY;
		goto done;
	}
	if (hash)
		mcc_sha256_begin(&context);
	if (codec == MAP_SIDECAR_CODEC_STORED)
	{
		while (done < entry->usize)
		{
			size_t want = entry->usize - done < PIECE_SIZE ? (size_t)(entry->usize - done) : PIECE_SIZE;
			unsigned char *piece = out ? out + done : in;

			if (cancelled(cancel))
			{
				result = MAP_SIDECAR_ERROR_CANCELLED;
				goto done;
			}
			if (!source_read(&sidecar->source, entry->offset + done, piece, want))
			{
				result = MAP_SIDECAR_ERROR_READ;
				goto done;
			}
			if (hash)
				mcc_sha256_add(&context, piece, (int)want);
			done += want;
		}
	}
	else
	{
		z_stream stream;
		uint64_t read = 0;
		int status = Z_OK;

		memset(&stream, 0, sizeof(stream));
		if (inflateInit(&stream) != Z_OK)
		{
			result = MAP_SIDECAR_ERROR_MEMORY;
			goto done;
		}
		while (status != Z_STREAM_END)
		{
			unsigned char *window;
			size_t room, produced;

			if (cancelled(cancel))
			{
				result = MAP_SIDECAR_ERROR_CANCELLED;
				break;
			}
			if (!stream.avail_in && read < entry->csize)
			{
				size_t want = entry->csize - read < PIECE_SIZE ? (size_t)(entry->csize - read) : PIECE_SIZE;

				if (!source_read(&sidecar->source, entry->offset + read, in, want))
				{
					result = MAP_SIDECAR_ERROR_READ;
					break;
				}
				read += want;
				stream.next_in = in;
				stream.avail_in = (uInt)want;
			}
			/* (into the caller's buffer while it has room, else into the
			scratch piece: what passes usize is found, never written past it) */
			if (out && done < entry->usize)
			{
				window = out + done;
				room = entry->usize - done < PIECE_SIZE ? (size_t)(entry->usize - done) : PIECE_SIZE;
			}
			else
			{
				window = scratch;
				room = PIECE_SIZE;
			}
			stream.next_out = window;
			stream.avail_out = (uInt)room;
			status = inflate(&stream, Z_NO_FLUSH);
			produced = (size_t)(stream.next_out - window);
			if (status != Z_OK && status != Z_STREAM_END)
			{
				result = MAP_SIDECAR_ERROR_SIZE;
				break;
			}
			if (!produced && !stream.avail_in && read >= entry->csize && status != Z_STREAM_END)
			{
				/* (the stream ends before its end) */
				result = MAP_SIDECAR_ERROR_SIZE;
				break;
			}
			/* (a stream that gives more than usize is stopped here: a few KB
			of zlib can inflate to a GB) */
			if (done + produced > entry->usize)
			{
				result = MAP_SIDECAR_ERROR_SIZE;
				break;
			}
			if (hash)
				mcc_sha256_add(&context, window, (int)produced);
			done += produced;
		}
		inflateEnd(&stream);
		/* (exactly usize bytes, the stream ending at the end of the section's
		bytes, with nothing after it in the piece read or after that) */
		if (result == MAP_SIDECAR_OK && (done != entry->usize || stream.avail_in != 0 || read != entry->csize))
			result = MAP_SIDECAR_ERROR_SIZE;
		if (result != MAP_SIDECAR_OK)
			goto done;
	}
	if (hash)
	{
		mcc_sha256_end(&context, digest);
		if (memcmp(digest, entry->sha256, 32) != 0)
			result = MAP_SIDECAR_ERROR_HASH;
	}

done:
	free(in);
	free(scratch);
	return result;
}

/* ---------- a mod's file */

static char lower_case(char character)
{
	return character >= 'A' && character <= 'Z' ? (char)(character - 'A' + 'a') : character;
}

int map_sidecar_name_is(const char *leaf, const char *map_name)
{
	static const char extension[] = ".prsx";
	size_t length = strlen(map_name), index;

	if (!length || strlen(leaf) != length + sizeof(extension) - 1)
		return 0;
	for (index = 0; index < length; index++)
	{
		if (lower_case(leaf[index]) != lower_case(map_name[index]))
			return 0;
	}
	for (index = 0; extension[index]; index++)
	{
		if (lower_case(leaf[length + index]) != extension[index])
			return 0;
	}
	return 1;
}
