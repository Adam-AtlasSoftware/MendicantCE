/*
MAP_CONTENT_ID.H

A map's content id (map_content_id.c): the SHA-256 of the map's body, the
bytes after its 0x800-byte header, as the map inflates. It names what the
player's map holds whatever its file's compression, so a recompressed copy
and a map already inflated (a cache slot) have the same one, and a byte of
the body changed has another. Nothing about the header enters it: the
header's checksum and name are not the body.
*/

#ifndef MAP_CONTENT_ID_H
#define MAP_CONTENT_ID_H

#include <stdio.h>

#include "../game/mcc_sha256.h"

enum
{
	MAP_CONTENT_ID_SIZE = 32,
	/* a content id as text: 64 lower case hexadecimal digits and a terminator */
	MAP_CONTENT_ID_TEXT_SIZE = 2 * MAP_CONTENT_ID_SIZE + 1,
	MAP_CONTENT_ID_HEADER_SIZE = 0x800,
	/* the Xbox's cache file version: no other map has an id */
	MAP_CONTENT_ID_MAP_VERSION = 5,
	/* the first digits of the text, which a mod's file name carries
	(map_sidecar.h) */
	MAP_CONTENT_ID_SHORT_SIZE = 8,
};

/* ---------- streamed over the inflated body */

struct map_content_id
{
	struct mcc_sha256 sha;
};

void map_content_id_begin(struct map_content_id *context);
void map_content_id_add(struct map_content_id *context, const void *bytes, unsigned long size);
void map_content_id_end(struct map_content_id *context, unsigned char id[MAP_CONTENT_ID_SIZE]);

/* ---------- a map file

An Xbox disc map (its header and one zlib stream), or a map already inflated
(a cache slot: the header's file_length bytes are read, and the zeros a slot
carries past them are not). 1, or 0 if the file is not a whole map. */
int map_content_id_of_file(FILE *file, unsigned char id[MAP_CONTENT_ID_SIZE]);

/* ---------- by path, cached

The id of the map file at a host path, kept by the file's path, size,
modification time and change time (to the nanosecond): a file that has the same
is taken to have the same id, and one that has changed any of them is read again. The first read of a
map takes 0.1 to 1.5 s for a stock map. 1 and id, or 0 if the file cannot be
read or is not a whole map. */
int map_content_id_of_path(const char *path, unsigned char id[MAP_CONTENT_ID_SIZE]);
/* the id of the file if it is kept, read from nothing: 1, or 0 */
int map_content_id_cached(const char *path, unsigned char id[MAP_CONTENT_ID_SIZE]);
/* the host path of the stock map `map_name` in `directory` (the maps folder, as
a host path with its separator), into path: 0 where there is none to hash, a Custom
Edition map (custom_edition) being the one a stock name is not */
int map_content_id_map_path(const char *directory, const char *map_name, int custom_edition, char *path,
	unsigned long size);
/* the cache kept in the file at `path` (read now, written as an id is added),
or in memory alone for NULL: ids a run found are not read again by the next.
A file that cannot be read or written is left alone */
void map_content_id_cache_file(const char *path);
/* how many maps have been read for their ids since the game started (the
cache's hits are not) */
unsigned long map_content_id_reads(void);
/* the cache emptied (the file, if there is one, is kept) */
void map_content_id_cache_clear(void);

/* ---------- text */

void map_content_id_text(const unsigned char id[MAP_CONTENT_ID_SIZE], char text[MAP_CONTENT_ID_TEXT_SIZE]);
/* 1 and id, or 0 if text does not start with 64 hexadecimal digits (and end
or go on with a space or a line end) */
int map_content_id_parse(const char *text, unsigned char id[MAP_CONTENT_ID_SIZE]);

#endif
