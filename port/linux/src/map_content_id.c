/*
MAP_CONTENT_ID.C

A map's content id (map_content_id.h). C89 and no game headers, so that the
tests build it as it is (tools/test_map_content_id.py).

The ids found by path are kept in a few entries, each the file's path, size,
modification time and change time (to the nanosecond, as the file system
gives them) and its id, and in the file map_content_id_cache_file names, a
line each, led by a checksum of the rest of the line:

	openh1-content-ids 2
	<checksum> <size low> <size high> <seconds> <nanoseconds> <change seconds> <change nanoseconds> <64 digits> <path>
*/

#include "map_content_id.h"

#include <stdlib.h>
#include <string.h>

#include "posix.h"
#include "../../third_party/zlib/zlib_prefixed.h"

#if defined(_WIN32) && !defined(HALO_GUEST)
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#endif

enum
{
	CHUNK_SIZE = 256 * 1024,
	/* the longest map the game opens (cache_files.c: cache_file_header_verify) */
	MAXIMUM_MAP_LENGTH = 0x11600000,
	MAXIMUM_CACHE_ENTRIES = 64,
	MAXIMUM_PATH_LENGTH = 1024,
	CACHE_VERSION = 2,
};

struct cache_entry
{
	posix_ulong size_low, size_high, seconds, nanoseconds, change_seconds, change_nanoseconds;
	unsigned char id[MAP_CONTENT_ID_SIZE];
	char path[MAXIMUM_PATH_LENGTH];
};

static struct
{
	struct cache_entry entries[MAXIMUM_CACHE_ENTRIES];
	int count;
	/* where the next entry goes once they are all used */
	int next;
	char file[MAXIMUM_PATH_LENGTH];
	unsigned long reads;
} cache;

/* ---------- streamed */

void map_content_id_begin(struct map_content_id *context)
{
	mcc_sha256_begin(&context->sha);
}

void map_content_id_add(struct map_content_id *context, const void *bytes, unsigned long size)
{
	const unsigned char *p = (const unsigned char *)bytes;

	while (size > 0)
	{
		int step = size > 0x40000000UL ? 0x40000000 : (int)size;

		mcc_sha256_add(&context->sha, p, step);
		p += step;
		size -= (unsigned long)step;
	}
}

void map_content_id_end(struct map_content_id *context, unsigned char id[MAP_CONTENT_ID_SIZE])
{
	mcc_sha256_end(&context->sha, id);
}

/* ---------- a map file */

static unsigned long read_u32(const unsigned char *p)
{
	return (unsigned long)p[0] | (unsigned long)p[1] << 8 | (unsigned long)p[2] << 16 | (unsigned long)p[3] << 24;
}

/* the id begins with the header's fields that change how the body loads (its
version, its tag data's offset and size, and the word at 0x60 that says the
scenario's type), so that two maps of the same body that load differently
have different ids; its checksum, name and build, which a mod does not
change, are not in it */
static void begin_with_header(struct map_content_id *context, const unsigned char *header)
{
	map_content_id_begin(context);
	map_content_id_add(context, "map content id 2", 16);
	map_content_id_add(context, header + 4, 4);
	map_content_id_add(context, header + 0x10, 8);
	map_content_id_add(context, header + 0x60, 4);
}

/* the body inflated from the zlib stream at the file's position, into context:
1 if it was exactly `body` bytes */
static int add_inflated(FILE *file, unsigned long body, struct map_content_id *context, unsigned char *in,
	unsigned char *out)
{
	z_stream stream;
	unsigned long done = 0;
	int status = Z_OK;

	memset(&stream, 0, sizeof(stream));
	if (inflateInit(&stream) != Z_OK)
		return 0;
	while (done < body && status != Z_STREAM_END)
	{
		if (!stream.avail_in)
		{
			size_t count = fread(in, 1, CHUNK_SIZE, file);

			if (!count)
				break;
			stream.next_in = in;
			stream.avail_in = (uInt)count;
		}
		stream.next_out = out;
		stream.avail_out = (uInt)(body - done < CHUNK_SIZE ? body - done : CHUNK_SIZE);
		status = inflate(&stream, Z_NO_FLUSH);
		if (status != Z_OK && status != Z_STREAM_END)
			break;
		map_content_id_add(context, out, (unsigned long)(stream.next_out - out));
		done += (unsigned long)(stream.next_out - out);
	}
	inflateEnd(&stream);
	return done == body;
}

/* the body as it is in the file, at the file's position: 1 if it was all there */
static int add_plain(FILE *file, unsigned long body, struct map_content_id *context, unsigned char *out)
{
	unsigned long done = 0;

	while (done < body)
	{
		size_t want = body - done < CHUNK_SIZE ? (size_t)(body - done) : CHUNK_SIZE;

		if (fread(out, 1, want, file) != want)
			return 0;
		map_content_id_add(context, out, (unsigned long)want);
		done += (unsigned long)want;
	}
	return 1;
}

/* whether two bytes are a zlib stream's header (a deflate stream of a window
up to 32 KB, with no preset dictionary) */
static int zlib_header(const unsigned char *p)
{
	return (p[0] & 0x0F) == 8 && (p[0] >> 4) <= 7 && ((p[0] << 8) | p[1]) % 31 == 0 && !(p[1] & 0x20);
}

int map_content_id_of_file(FILE *file, unsigned char id[MAP_CONTENT_ID_SIZE])
{
	unsigned char header[MAP_CONTENT_ID_HEADER_SIZE], first[2];
	unsigned char *in = NULL, *out = NULL;
	struct map_content_id context;
	unsigned long body, length;
	long file_size;
	int whole = 0;

	if (!file || fseek(file, 0, SEEK_END) != 0 || (file_size = ftell(file)) < 0 || fseek(file, 0, SEEK_SET) != 0 ||
		fread(header, 1, sizeof(header), file) != sizeof(header) || memcmp(header, "daeh", 4) != 0 ||
		memcmp(header + 0x7FC, "toof", 4) != 0 || read_u32(header + 4) != MAP_CONTENT_ID_MAP_VERSION)
	{
		return 0;
	}
	length = read_u32(header + 8);
	if (length < MAP_CONTENT_ID_HEADER_SIZE || length > MAXIMUM_MAP_LENGTH)
		return 0;
	body = length - MAP_CONTENT_ID_HEADER_SIZE;
	in = (unsigned char *)malloc(CHUNK_SIZE);
	out = (unsigned char *)malloc(CHUNK_SIZE);
	if (!in || !out)
		goto done;
	/* (a disc map's body is a zlib stream: at any level, and stored whole
	where it does not compress, so that the file can be longer than the map;
	a map already inflated, a cache slot, is the body itself, at least as long
	as the map. A body that begins as a zlib stream does is tried as one first) */
	if (body > 0 && fread(first, 1, 2, file) == 2 && zlib_header(first) && fseek(file, MAP_CONTENT_ID_HEADER_SIZE, SEEK_SET) == 0)
	{
		begin_with_header(&context, header);
		whole = add_inflated(file, body, &context, in, out);
	}
	if (!whole && (unsigned long)file_size >= length && fseek(file, MAP_CONTENT_ID_HEADER_SIZE, SEEK_SET) == 0)
	{
		begin_with_header(&context, header);
		whole = add_plain(file, body, &context, out);
	}
	if (whole)
		map_content_id_end(&context, id);

done:
	free(in);
	free(out);
	return whole;
}

/* ---------- text */

void map_content_id_text(const unsigned char id[MAP_CONTENT_ID_SIZE], char text[MAP_CONTENT_ID_TEXT_SIZE])
{
	static const char digits[] = "0123456789abcdef";
	int index;

	for (index = 0; index < MAP_CONTENT_ID_SIZE; index++)
	{
		text[2 * index] = digits[id[index] >> 4];
		text[2 * index + 1] = digits[id[index] & 15];
	}
	text[2 * MAP_CONTENT_ID_SIZE] = 0;
}

static int digit_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

int map_content_id_parse(const char *text, unsigned char id[MAP_CONTENT_ID_SIZE])
{
	int index;

	for (index = 0; index < 2 * MAP_CONTENT_ID_SIZE; index++)
	{
		if (digit_value(text[index]) < 0)
			return 0;
	}
	if (text[2 * MAP_CONTENT_ID_SIZE] && text[2 * MAP_CONTENT_ID_SIZE] != ' ' &&
		text[2 * MAP_CONTENT_ID_SIZE] != '\n')
	{
		return 0;
	}
	for (index = 0; index < MAP_CONTENT_ID_SIZE; index++)
		id[index] = (unsigned char)(digit_value(text[2 * index]) << 4 | digit_value(text[2 * index + 1]));
	return 1;
}

/* ---------- by path, cached */

static int entry_find(const char *path, const struct posix_file_information *information)
{
	int index;

	for (index = 0; index < cache.count; index++)
	{
		const struct cache_entry *entry = &cache.entries[index];

		if (!strcmp(entry->path, path) && entry->size_low == information->size_low &&
			entry->size_high == information->size_high && entry->seconds == information->modification_seconds &&
			entry->nanoseconds == information->modification_nanoseconds &&
			entry->change_seconds == information->creation_seconds &&
			entry->change_nanoseconds == information->creation_nanoseconds)
		{
			return index;
		}
	}
	return -1;
}

/* FNV-1a, 32 bits: a line cut or changed does not agree with its own */
static unsigned long line_checksum(const char *text)
{
	unsigned long hash = 2166136261UL;

	while (*text)
	{
		hash ^= (unsigned char)*text++;
		hash = (hash * 16777619UL) & 0xFFFFFFFFUL;
	}
	return hash;
}

static unsigned long process_number(void)
{
#if defined(_WIN32) && !defined(HALO_GUEST)
	return (unsigned long)_getpid();
#else
	return (unsigned long)getpid();
#endif
}

static void cache_write(void)
{
	char temporary[MAXIMUM_PATH_LENGTH + 32];
	FILE *file;
	int index, written;

	if (!cache.file[0] || strlen(cache.file) + 24 > sizeof(temporary))
		return;
	/* (a file of this process's own: another running the game writes its own) */
	sprintf(temporary, "%s.%lu.new", cache.file, process_number());
	file = fopen(temporary, "wb");
	if (!file)
		return;
	written = fprintf(file, "openh1-content-ids %d\n", CACHE_VERSION) >= 0;
	for (index = 0; written && index < cache.count; index++)
	{
		const struct cache_entry *entry = &cache.entries[index];
		char text[MAP_CONTENT_ID_TEXT_SIZE], line[MAXIMUM_PATH_LENGTH + 200];

		map_content_id_text(entry->id, text);
		sprintf(line, "%lu %lu %lu %lu %lu %lu %s %s", (unsigned long)entry->size_low,
			(unsigned long)entry->size_high, (unsigned long)entry->seconds, (unsigned long)entry->nanoseconds,
			(unsigned long)entry->change_seconds, (unsigned long)entry->change_nanoseconds, text, entry->path);
		written = fprintf(file, "%08lx %s\n", line_checksum(line), line) >= 0;
	}
	if (fclose(file) != 0)
		written = 0;
	/* (put in the file's place whole, so that a write cut short leaves the
	file as it was) */
#if defined(_WIN32) && !defined(HALO_GUEST)
	if (!written || !MoveFileExA(temporary, cache.file, MOVEFILE_REPLACE_EXISTING))
		remove(temporary);
#else
	if (!written || rename(temporary, cache.file) != 0)
		remove(temporary);
#endif
}

static void cache_add(const char *path, const struct posix_file_information *information,
	const unsigned char id[MAP_CONTENT_ID_SIZE])
{
	struct cache_entry *entry;

	if (strlen(path) >= MAXIMUM_PATH_LENGTH)
		return;
	if (cache.count < MAXIMUM_CACHE_ENTRIES)
		entry = &cache.entries[cache.count++];
	else
	{
		entry = &cache.entries[cache.next];
		cache.next = (cache.next + 1) % MAXIMUM_CACHE_ENTRIES;
	}
	entry->size_low = information->size_low;
	entry->size_high = information->size_high;
	entry->seconds = information->modification_seconds;
	entry->nanoseconds = information->modification_nanoseconds;
	entry->change_seconds = information->creation_seconds;
	entry->change_nanoseconds = information->creation_nanoseconds;
	memcpy(entry->id, id, MAP_CONTENT_ID_SIZE);
	strcpy(entry->path, path);
}

static void cache_read(void)
{
	char line[MAXIMUM_PATH_LENGTH + 200], head[64];
	FILE *file = fopen(cache.file, "rb");

	if (!file)
		return;
	sprintf(head, "openh1-content-ids %d\n", CACHE_VERSION);
	if (fgets(line, sizeof(line), file) && !strcmp(line, head))
	{
		while (fgets(line, sizeof(line), file))
		{
			struct posix_file_information information;
			unsigned long checksum, size_low, size_high, seconds, nanoseconds, change_seconds, change_nanoseconds;
			unsigned char id[MAP_CONTENT_ID_SIZE];
			char text[MAP_CONTENT_ID_TEXT_SIZE + 1], *path;
			int length = (int)strlen(line);
			int used = 0, body = 0;

			if (length > 0 && line[length - 1] == '\n')
				line[--length] = 0;
			if (sscanf(line, "%lx %n", &checksum, &body) != 1 || body <= 0 || body >= length ||
				line_checksum(line + body) != checksum)
			{
				continue;
			}
			if (sscanf(line + body, "%lu %lu %lu %lu %lu %lu %64s %n", &size_low, &size_high, &seconds, &nanoseconds,
					&change_seconds, &change_nanoseconds, text, &used) != 7 || used <= 0 ||
				body + used >= length || !map_content_id_parse(text, id))
			{
				continue;
			}
			path = line + body + used;
			memset(&information, 0, sizeof(information));
			information.size_low = (posix_ulong)size_low;
			information.size_high = (posix_ulong)size_high;
			information.modification_seconds = (posix_ulong)seconds;
			information.modification_nanoseconds = (posix_ulong)nanoseconds;
			information.creation_seconds = (posix_ulong)change_seconds;
			information.creation_nanoseconds = (posix_ulong)change_nanoseconds;
			if (entry_find(path, &information) < 0)
				cache_add(path, &information, id);
		}
	}
	fclose(file);
}

void map_content_id_cache_file(const char *path)
{
	cache.file[0] = 0;
	if (!path || strlen(path) >= sizeof(cache.file))
		return;
	strcpy(cache.file, path);
	cache_read();
}

void map_content_id_cache_clear(void)
{
	cache.count = 0;
	cache.next = 0;
}

unsigned long map_content_id_reads(void)
{
	return cache.reads;
}

int map_content_id_cached(const char *path, unsigned char id[MAP_CONTENT_ID_SIZE])
{
	struct posix_file_information information;
	int index;

	if (!path || posix_stat(path, &information) != 0 || (information.flags & _posix_file_is_directory))
		return 0;
	index = entry_find(path, &information);
	if (index < 0)
		return 0;
	memcpy(id, cache.entries[index].id, MAP_CONTENT_ID_SIZE);
	return 1;
}

int map_content_id_of_path(const char *path, unsigned char id[MAP_CONTENT_ID_SIZE])
{
	struct posix_file_information information;
	unsigned char found[MAP_CONTENT_ID_SIZE];
	FILE *file;
	int index, whole;

	if (map_content_id_cached(path, id))
		return 1;
	if (!path || posix_stat(path, &information) != 0 || (information.flags & _posix_file_is_directory))
		return 0;
	file = fopen(path, "rb");
	whole = file && map_content_id_of_file(file, found);
	if (file)
		fclose(file);
	if (!whole)
		return 0;
	cache.reads++;
	/* (an entry of the path with another size or time is the file as it was) */
	for (index = 0; index < cache.count; index++)
	{
		if (!strcmp(cache.entries[index].path, path))
		{
			memcpy(&cache.entries[index], &cache.entries[--cache.count], sizeof(cache.entries[0]));
			if (cache.next > cache.count)
				cache.next = 0;
			break;
		}
	}
	cache_add(path, &information, found);
	cache_write();
	memcpy(id, found, MAP_CONTENT_ID_SIZE);
	return 1;
}

int map_content_id_map_path(const char *directory, const char *map_name, int custom_edition, char *path,
	unsigned long size)
{
	size_t index;

	path[0] = 0;
	/* (a Custom Edition map of the loaded name is not the stock map of that name,
	whose file the maps folder has: no id is made of it) */
	if (custom_edition || !directory || !map_name || !map_name[0])
		return 0;
	for (index = 0; map_name[index]; index++)
	{
		if (map_name[index] == '/' || map_name[index] == '\\' || map_name[index] == ':')
			return 0;
	}
	if (strlen(directory) + strlen(map_name) + 5 > size)
		return 0;
	sprintf(path, "%s%s.map", directory, map_name);
	return 1;
}
