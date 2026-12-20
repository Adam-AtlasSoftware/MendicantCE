/*
MOD_SIDECARS.C

The map sidecars (port/linux/src/map_sidecar.h) of the mods played on the
map: mods/<mod>/maps/<map>.prsx, each a mod's data for some of the map's
structure bsps, a section each, made for the data of one bsp and saying so by
its structure fingerprint.

As the map loads, every sidecar of the mods played on it is opened and its
header and directory checked (a file that is not right is left out, and the
log says why), and kept open until the map goes: no sidecar is opened again,
so what is read of it later is the file that was checked. As each bsp is
first read, its structure fingerprint is found (mods_structure_bsp_fingerprint:
cache_files.c's structure_bsp_read, before the light cards are fixed, or
custom_edition_geometry.c as its vertices are made) and the bsp bound to the
last sidecar in the load order that has sections for it, if they are made for
its fingerprint; one whose sections for it were made for another's data
(another build of the level) is passed over quietly, the log saying so. No
section is read to bind it.

A section is read by its consumer (mod_sidecars_section_read), in one pass:
inflated into the consumer's buffer, its SHA-256 taken of the bytes as they
are made, so that the bytes it uses are the bytes checked, and nothing is
read or hashed that nothing uses. The consumer may read on a thread of its
own. The set of sidecars is the map's from its load: a change of the mods
while it plays (mods_enable, the Mods menu) takes effect at the next map's
load. Nothing is kept between runs.

The structure fingerprint is a 64-bit FNV-1a hash of 32-bit little-endian
words (mod_lightmaps.c's), of what a sidecar's sections are made from:
	'geo1', the bsp's lightmaps' count, then for each lightmap its materials'
	count, and for each material its surfaces' and vertices' counts, then, if
	its vertices can be read (mod_lightmap_material_readable), its surfaces'
	three vertex indices each (16 bits, zero-extended), its compressed
	vertices (32 bytes each) and its compressed lightmap vertices (8 bytes
	each) as words, or 'none'; then the bsp's collision bsp's vertices' count
	and each vertex's point (three floats' bits), or 'none' if it has no
	collision bsp.
It is written "geo1-" and 16 lower-case hexadecimal digits. Nothing else of
the map is in it: its shaders, lightmap pages, other bsps, header, name and
checksum may change and the sidecar stays the bsp's. A Custom Edition map's
bsp has one as its compressed vertices are made. tools/structure_fingerprint.py
prints an Xbox map's.
*/

/* ---------- headers */

#include "cseries.h"
#include "errors.h"
#include "main/console.h"
#include "physics/collision_bsp_definitions.h"
#include "rasterizer/rasterizer_geometry.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "mods.h"
#include "../src/map_sidecar.h" /* port: port/linux/src/map_sidecar.c */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- constants */

enum
{
	MAXIMUM_PATH_LENGTH = 1024,
	MAXIMUM_MOD_FOLDER_LENGTH = 64,
	MAXIMUM_SIDECARS = 32,
};

/* (the words of the bytes "geo1" and "none", little-endian) */
#define STRUCTURE_FINGERPRINT_VERSION 0x316F6567UL
#define STRUCTURE_FINGERPRINT_NONE 0x656E6F6EUL
#define FINGERPRINT_OFFSET_BASIS 0xCBF29CE484222325ULL

/* ---------- structures */

struct mod_sidecar
{
	FILE *file;
	struct map_sidecar sidecar;
	char path[MAXIMUM_PATH_LENGTH];
	char mod[MAXIMUM_MOD_FOLDER_LENGTH];
};

struct mod_sidecar_bsp
{
	boolean fingerprinted;
	unsigned long long fingerprint;
	/* (the sidecar its sections come from: NONE for none) */
	short sidecar_index;
};

/* ---------- globals */

static struct
{
	struct mod_sidecar sidecars[MAXIMUM_SIDECARS];
	long sidecar_count;
	/* the sidecars listed as the map loaded (opened or not) */
	long listed_count;
	struct mod_sidecar_bsp bsps[MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO];
	boolean change_said;
} mod_sidecars_globals;

/* (the sidecars' files, read by a consumer's thread as well as the game's) */
static pthread_mutex_t mod_sidecars_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---------- private code */

static char const *mod_sidecar_leaf(
	char const *path)
{
	char const *leaf = strrchr(path, '/');

	return leaf ? leaf + 1 : path;
}

static void mod_sidecar_bytes_words(
	unsigned long long *hash,
	byte const *bytes,
	long word_count)
{
	long index;

	for (index = 0; index < word_count; index++)
	{
		byte const *word = bytes + 4 * index;

		mod_fingerprint_word(hash, (long)((unsigned long)word[0] | (unsigned long)word[1] << 8 |
			(unsigned long)word[2] << 16 | (unsigned long)word[3] << 24));
	}

	return;
}

static void mod_sidecars_close_all(
	void)
{
	long index;

	pthread_mutex_lock(&mod_sidecars_lock);
	for (index = 0; index < mod_sidecars_globals.sidecar_count; index++)
	{
		map_sidecar_close_file(&mod_sidecars_globals.sidecars[index].sidecar, mod_sidecars_globals.sidecars[index].file);
	}
	mod_sidecars_globals.sidecar_count = 0;
	pthread_mutex_unlock(&mod_sidecars_lock);
	for (index = 0; index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
	{
		mod_sidecars_globals.bsps[index].fingerprinted = FALSE;
		mod_sidecars_globals.bsps[index].fingerprint = 0;
		mod_sidecars_globals.bsps[index].sidecar_index = NONE;
	}
	mod_sidecars_globals.listed_count = 0;
	mod_sidecars_globals.change_said = FALSE;

	return;
}

/* a sidecar opened and its header and directory checked: TRUE, or FALSE and
why in reason */
static boolean mod_sidecar_open(
	struct mod_sidecar *sidecar,
	char const **reason)
{
	enum map_sidecar_result result;

	/* (a file of bytes: opened without waiting and looked at then, so a pipe
	or a device of its name is never waited on) */
	result = map_sidecar_open_file(&sidecar->sidecar, sidecar->path, &sidecar->file);
	if (result != MAP_SIDECAR_OK)
	{
		*reason = map_sidecar_result_string(result);
		return FALSE;
	}

	return TRUE;
}

/* whether the sidecar has sections of a type this build knows for the bsp,
and if so, whether they are all made for its fingerprint (else *other, and
what they are made for in made): their count and what they inflate to */
static boolean mod_sidecar_bsp_sections(
	struct mod_sidecar const *sidecar,
	short structure_bsp_index,
	unsigned long long fingerprint,
	unsigned long *section_count,
	unsigned long long *bytes,
	boolean *other,
	unsigned long long *made)
{
	struct map_sidecar const *read = &sidecar->sidecar;
	uint32_t index;

	*section_count = 0;
	*bytes = 0;
	*other = FALSE;
	for (index = 0; index < read->section_count; index++)
	{
		struct map_sidecar_entry const *entry = &read->entries[index];

		if (entry->bsp != (uint16_t)structure_bsp_index || !map_sidecar_type_known(entry->type))
		{
			continue;
		}
		if (entry->fingerprint != fingerprint)
		{
			*other = TRUE;
			*made = entry->fingerprint;
			return FALSE;
		}
		(*section_count)++;
		*bytes += entry->usize;
	}

	return *section_count > 0;
}

/* the scenario's bsp of a structure bsp tag: NONE if none */
static short mod_sidecars_structure_bsp_index(
	long tag_index)
{
	struct scenario *scenario = global_scenario_get();
	short index;

	for (index = 0; scenario && index < scenario->structure_bsp_references.count &&
		index < MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO; index++)
	{
		struct scenario_structure_bsp_reference const *reference = TAG_BLOCK_GET_ELEMENT(
			&scenario->structure_bsp_references, index, struct scenario_structure_bsp_reference);

		if (reference->structure_bsp.index == tag_index)
		{
			return index;
		}
	}

	return NONE;
}

/* the entry of type for the bsp of the sidecar it is bound to: NULL if none */
static struct map_sidecar_entry const *mod_sidecars_entry(
	short structure_bsp_index,
	unsigned long type,
	struct mod_sidecar **sidecar,
	uint32_t *entry_index)
{
	struct mod_sidecar_bsp const *bsp;
	unsigned long long fingerprint;
	long index;

	if (structure_bsp_index < 0 || structure_bsp_index >= MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO)
	{
		return NULL;
	}
	bsp = &mod_sidecars_globals.bsps[structure_bsp_index];
	if (!bsp->fingerprinted || bsp->sidecar_index == NONE || bsp->sidecar_index >= mod_sidecars_globals.sidecar_count)
	{
		return NULL;
	}
	*sidecar = &mod_sidecars_globals.sidecars[bsp->sidecar_index];
	index = map_sidecar_find(&(*sidecar)->sidecar, (uint32_t)type, (uint16_t)structure_bsp_index, &fingerprint);
	if (index < 0 || fingerprint != bsp->fingerprint)
	{
		return NULL;
	}
	*entry_index = (uint32_t)index;

	return &(*sidecar)->sidecar.entries[index];
}

/* ---------- public code */

unsigned long long mod_structure_fingerprint(
	struct structure_bsp const *structure_bsp)
{
	unsigned long long hash = FINGERPRINT_OFFSET_BASIS;
	long vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_compressed);
	long lightmap_vertex_size = rasterizer_geometry_get_vertex_size(_rasterizer_vertex_type_environment_lightmap_compressed);
	long lightmap_index;

	mod_fingerprint_word(&hash, (long)STRUCTURE_FINGERPRINT_VERSION);
	mod_fingerprint_word(&hash, structure_bsp->lightmaps.count);
	for (lightmap_index = 0; lightmap_index < structure_bsp->lightmaps.count; lightmap_index++)
	{
		struct structure_lightmap const *lightmap = TAG_BLOCK_GET_ELEMENT(&structure_bsp->lightmaps, lightmap_index,
			struct structure_lightmap);
		long material_index;

		mod_fingerprint_word(&hash, lightmap->materials.count);
		for (material_index = 0; material_index < lightmap->materials.count; material_index++)
		{
			struct structure_material const *material = TAG_BLOCK_GET_ELEMENT(&lightmap->materials, material_index,
				struct structure_material);
			byte const *vertices = (byte const *)material->compressed_vertex_data.address;
			long surface_index;

			mod_fingerprint_word(&hash, material->surface_count);
			mod_fingerprint_word(&hash, material->vertices.count);
			if (!mod_lightmap_material_readable(structure_bsp, material, vertex_size, lightmap_vertex_size))
			{
				mod_fingerprint_word(&hash, (long)STRUCTURE_FINGERPRINT_NONE);
				continue;
			}
			for (surface_index = 0; surface_index < material->surface_count; surface_index++)
			{
				struct structure_surface const *surface = TAG_BLOCK_GET_ELEMENT(&structure_bsp->surfaces,
					material->first_surface_index + surface_index, struct structure_surface);
				long corner;

				for (corner = 0; corner < NUMBER_OF_VERTICES_PER_TRIANGLE; corner++)
					mod_fingerprint_word(&hash, (long)(unsigned short)surface->vertex_indices[corner]);
			}
			mod_sidecar_bytes_words(&hash, vertices, material->vertices.count * vertex_size / 4);
			mod_sidecar_bytes_words(&hash, vertices + material->vertices.count * vertex_size,
				material->vertices.count * lightmap_vertex_size / 4);
		}
	}
	if (structure_bsp->collision_bsp.count > 0 && structure_bsp->collision_bsp.address)
	{
		struct collision_bsp const *collision_bsp = TAG_BLOCK_GET_ELEMENT(&structure_bsp->collision_bsp, 0,
			struct collision_bsp);
		long vertex_index;

		mod_fingerprint_word(&hash, collision_bsp->vertices.count);
		for (vertex_index = 0; vertex_index < collision_bsp->vertices.count; vertex_index++)
		{
			struct collision_vertex const *vertex = TAG_BLOCK_GET_ELEMENT(&collision_bsp->vertices, vertex_index,
				struct collision_vertex);
			unsigned long bits[3];

			memcpy(bits, &vertex->point, sizeof(bits));
			mod_fingerprint_word(&hash, (long)bits[0]);
			mod_fingerprint_word(&hash, (long)bits[1]);
			mod_fingerprint_word(&hash, (long)bits[2]);
		}
	}
	else
	{
		mod_fingerprint_word(&hash, (long)STRUCTURE_FINGERPRINT_NONE);
	}

	return hash;
}

void mod_structure_fingerprint_text(
	unsigned long long fingerprint,
	char text[MOD_STRUCTURE_FINGERPRINT_TEXT_SIZE])
{
	static char const digits[] = "0123456789abcdef";
	int index;

	memcpy(text, "geo1-", 5);
	for (index = 0; index < 16; index++)
		text[5 + index] = digits[(fingerprint >> (60 - 4 * index)) & 0xF];
	text[21] = 0;

	return;
}

long mod_sidecars_update(
	boolean remove_all,
	boolean at_load)
{
	char const *map_name = mods_map_name();
	long count;
	long position;

	/* (a change while the map plays: what is open stays, as it was checked
	as the map loaded. The sidecars listed now against those listed then,
	opened or not: one left out as malformed is no change) */
	if (!at_load)
	{
		long wanted = remove_all || !mods_map_loaded() ? 0 : port_mods_sidecar_count(map_name);

		if (wanted != mod_sidecars_globals.listed_count && !mod_sidecars_globals.change_said)
		{
			error(_error_silent, "mods: the map sidecars on %s are the ones it loaded with: a change takes effect at the next map's load",
				map_name);
			mod_sidecars_globals.change_said = TRUE;
		}
		return mod_sidecars_globals.sidecar_count;
	}
	mod_sidecars_close_all();
	if (remove_all || !mods_map_loaded())
	{
		return 0;
	}
	count = port_mods_sidecar_count(map_name);
	mod_sidecars_globals.listed_count = count;
	/* (the last MAXIMUM_SIDECARS in the load order, the ones that would win
	a bsp: those before them left out, and the log says so) */
	position = 0;
	if (count > MAXIMUM_SIDECARS)
	{
		position = count - MAXIMUM_SIDECARS;
		error(_error_silent, "mods: %ld map sidecars on %s: the first %ld in the load order left out (at most %d are read)",
			count, map_name, position, (int)MAXIMUM_SIDECARS);
	}
	for (; position < count; position++)
	{
		struct mod_sidecar *sidecar = &mod_sidecars_globals.sidecars[mod_sidecars_globals.sidecar_count];
		char const *mod;
		char const *reason;

		csmemset(sidecar, 0, sizeof(*sidecar));
		if (!port_mods_sidecar(map_name, position, sidecar->path, sizeof(sidecar->path), &mod))
		{
			continue;
		}
		snprintf(sidecar->mod, sizeof(sidecar->mod), "%s", mod);
		if (!mod_sidecar_open(sidecar, &reason))
		{
			error(_error_silent, "mods: map sidecar %s of %s on %s: refused: %s", mod_sidecar_leaf(sidecar->path),
				sidecar->mod, map_name, reason);
			console_warning("mods: map sidecar %s of %s left out: %s", mod_sidecar_leaf(sidecar->path), sidecar->mod,
				reason);
			continue;
		}
		mod_sidecars_globals.sidecar_count++;
	}

	return mod_sidecars_globals.sidecar_count;
}

void mod_sidecars_tags_unloaded(
	void)
{
	mod_sidecars_close_all();

	return;
}

void mod_sidecars_structure_bsp_fingerprint(
	long tag_index,
	struct structure_bsp const *structure_bsp)
{
	short structure_bsp_index = mod_sidecars_structure_bsp_index(tag_index);
	struct mod_sidecar_bsp *bsp;
	char text[MOD_STRUCTURE_FINGERPRINT_TEXT_SIZE];
	long index;

	if (structure_bsp_index == NONE || !structure_bsp || !mod_sidecars_globals.sidecar_count)
	{
		return;
	}
	bsp = &mod_sidecars_globals.bsps[structure_bsp_index];
	/* (once a map: as it was first read) */
	if (bsp->fingerprinted)
	{
		return;
	}
	bsp->fingerprinted = TRUE;
	bsp->sidecar_index = NONE;
	bsp->fingerprint = mod_structure_fingerprint(structure_bsp);
	mod_structure_fingerprint_text(bsp->fingerprint, text);
	/* (the last in the load order that has sections for the bsp made for it:
	those before it are not read for it) */
	for (index = mod_sidecars_globals.sidecar_count - 1; index >= 0; index--)
	{
		struct mod_sidecar const *sidecar = &mod_sidecars_globals.sidecars[index];
		unsigned long section_count;
		unsigned long long bytes;
		unsigned long long made = 0;
		boolean other;

		if (mod_sidecar_bsp_sections(sidecar, structure_bsp_index, bsp->fingerprint, &section_count, &bytes, &other,
			&made))
		{
			bsp->sidecar_index = (short)index;
			error(_error_silent, "mods: map sidecar %s of %s on %s, bsp %d (%s): bound, %lu sections, %llu KB",
				mod_sidecar_leaf(sidecar->path), sidecar->mod, mods_map_name(), structure_bsp_index, text,
				section_count, bytes / 1024);
			break;
		}
		if (other)
		{
			char made_text[MOD_STRUCTURE_FINGERPRINT_TEXT_SIZE];

			/* (another build's: quietly, in the log alone) */
			mod_structure_fingerprint_text(made, made_text);
			error(_error_silent, "mods: map sidecar %s of %s on %s, bsp %d (%s): not this bsp's, its sections for it are made for %s",
				mod_sidecar_leaf(sidecar->path), sidecar->mod, mods_map_name(), structure_bsp_index, text, made_text);
		}
	}

	return;
}

boolean mod_sidecars_section_size(
	short structure_bsp_index,
	unsigned long type,
	unsigned long long *size)
{
	struct mod_sidecar *sidecar;
	struct map_sidecar_entry const *entry;
	uint32_t entry_index;

	*size = 0;
	entry = mod_sidecars_entry(structure_bsp_index, type, &sidecar, &entry_index);
	if (!entry)
	{
		return FALSE;
	}
	*size = entry->usize;

	return TRUE;
}

int mod_sidecars_section_read(
	short structure_bsp_index,
	unsigned long type,
	void *buffer,
	int const *cancel)
{
	struct mod_sidecar *sidecar;
	struct map_sidecar_entry const *entry;
	uint32_t entry_index;
	enum map_sidecar_result result;

	entry = mod_sidecars_entry(structure_bsp_index, type, &sidecar, &entry_index);
	if (!entry || !buffer)
	{
		return MAP_SIDECAR_ERROR_READ;
	}
	/* (inflated and hashed in one pass, from the file checked as the map
	loaded, open since) */
	pthread_mutex_lock(&mod_sidecars_lock);
	result = sidecar->file ? map_sidecar_inflate(&sidecar->sidecar, entry_index, buffer, TRUE, cancel) : MAP_SIDECAR_ERROR_READ;
	pthread_mutex_unlock(&mod_sidecars_lock);

	return (int)result;
}

boolean mod_sidecars_structure_bsp_source(
	short structure_bsp_index,
	char const **leaf,
	char const **mod)
{
	struct mod_sidecar_bsp const *bsp;

	if (structure_bsp_index < 0 || structure_bsp_index >= MAXIMUM_STRUCTURE_BSPS_PER_SCENARIO)
	{
		return FALSE;
	}
	bsp = &mod_sidecars_globals.bsps[structure_bsp_index];
	if (!bsp->fingerprinted || bsp->sidecar_index == NONE)
	{
		return FALSE;
	}
	*leaf = mod_sidecar_leaf(mod_sidecars_globals.sidecars[bsp->sidecar_index].path);
	*mod = mod_sidecars_globals.sidecars[bsp->sidecar_index].mod;

	return TRUE;
}
