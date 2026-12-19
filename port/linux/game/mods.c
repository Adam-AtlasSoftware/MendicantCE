/*
MODS.C

Mods: tag files played over a map's tags on this machine, as a resource
pack is: a map's sounds (mod_sounds.c), bitmaps (mod_bitmaps.c), text
(mod_strings.c) and models (mod_models.c) from Halo PC tag files, as the
Halo Editing Kit and Invader write them, in the mods of the mods folder that
are on, in their load order (port/linux/src/port_mods.c; the main menu's
Mods chooses: menu_functions.c; the mod.toml files: docs/mods.md). Nothing a
mod plays is anything the machines of a network game must agree on: no tag
that the game simulates is played from a file (a model's nodes, markers and
regions must be the map's: only what is drawn of it is the file's), and no
mod is sent to another machine, so a mod is this machine's alone, in any
game.

When a map's tags load (scenario_tags_load), when the console asks
(mods_reload) and when the Mods menu's OK keeps a new order (mods_apply),
the mods are found again, and each of the map's tags of those groups that a
mod has a file of (tags\<its name>.<its group's extension>)
is played from the file, made what this build plays: the tag's definition
takes the file's values in place, so everything that holds the tag keeps
holding it, and the map's own values come back when the file goes. A file
that is not what its group's reader can trust (each checks every count,
offset and value against the file and against what the game reads), or
that does not fit what the map's tags ask of the tag it replaces, is said
and left out, and the map's tag played. mods_enable false gives every tag
back until mods_enable true, or until the map changes.

The built-in HD effects (display.hd_effects: port/linux/src/hd_effects.h)
are bitmap tag files played the same way (mod_bitmaps.c), under the mods,
with them or without: mods_enable false leaves them, the setting alone turns
them off (mods_builtins_update, each frame). So is what the player imported
from MCC (display.mcc_import: port/linux/src/mcc_import.h): its bitmaps,
their material maps and its sounds, each under a mod's file of the same tag.
*/

/* ---------- headers */

#include "cseries.h"
#include "cache/cache_files.h"
#include "cache/texture_cache.h"
#include "main/console.h"
#include "mods.h"
#include "mod_materials.h"
#include "mcc_cache.h"

#include <stdlib.h>
#include <string.h>

/* the game's (port) */
char *tag_get_name(long tag_index);
int config_boolean(char const *key);
char *getenv(char const *name);

/* (port/linux/src/map_content_id.c, platform.h) */
int map_content_id_of_path(char const *path, unsigned char id[32]);
void map_content_id_cache_file(char const *path);
int map_content_id_cached(char const *path, unsigned char id[32]);
int map_content_id_map_path(char const *directory, char const *map_name, int custom_edition, char *path,
	unsigned long size);
boolean custom_edition_cache_tags_loaded(void);
void map_content_id_text(unsigned char const id[32], char text[65]);
void platform_translate_path(char const *xbox_path, char *host_path, unsigned long host_path_size);

/* the host consumes queued draws before their textures or models change */
void xgpu_backend_consume(void);
/* (port/linux/game/menu_pictures_render.c) */
int menu_pictures_stock_maps(void);

/* ---------- constants */

/* the most the mods' tags keep in memory (their sounds' values and mouth
and subtitle data, their bitmaps' tags and their models' geometry; sounds'
samples are read from their files as they load into the sound cache, and
bitmaps' pixels as they are drawn, so neither counts: OpenH1 issue 1202) */
#ifdef HALO_ANDROID
#define MAXIMUM_KEPT_BYTES (192UL * 1024 * 1024)
#else
#define MAXIMUM_KEPT_BYTES (512UL * 1024 * 1024)
#endif

/* ---------- globals */

static struct
{
	boolean map_loaded;
	boolean enabled;
	/* the built-in HD effects played on the map (not the menus' pictures'),
	and hd_effects_changes and mcc_import_changes when they last were */
	boolean builtins;
	unsigned long builtin_changes[2];
	boolean loose_sounds_enabled;
	char map_name[64];
	unsigned long kept_bytes;
	/* how many times the mods had been found when they last were here
	(port_mods_scans) */
	unsigned long scans;
	/* the groups' updates say what they did at the console (not as the
	Mods menu applies them) */
	boolean say;
	/* how many of the map's strings, bitmaps, sounds and models the mods play */
	long string_count;
	long bitmap_count;
	long sound_count;
	long model_count;
	/* the map's content id, once it has been asked for (mods_map_content_id) */
	boolean content_id_known;
	byte content_id[32];
} mods_globals;

/* ---------- private code */

static void mods_let_go(boolean give_back);

/* every group's tags played from the mods' files, or (remove_all) none */
static void mods_update(
	boolean remove_all,
	boolean at_load)
{
	if (!at_load)
		xgpu_backend_consume();
	mods_globals.string_count = mod_strings_update(remove_all, at_load);
	mods_globals.bitmap_count = mod_bitmaps_update(remove_all, at_load);
	mods_globals.sound_count = mod_sounds_update(remove_all, at_load);
	mods_globals.model_count = mod_models_update(remove_all, at_load);
	mod_materials_update(remove_all, at_load);
	/* (the texture cache's size follows the mods' bitmaps: as the map
	loads, mods_tags_loaded) */
	if (!at_load)
		texture_cache_size_for_map();

	return;
}

/* ---------- public code */

unsigned long mods_read_be16(
	byte const *bytes)
{
	return ((unsigned long)bytes[0] << 8) | bytes[1];
}

unsigned long mods_read_be32(
	byte const *bytes)
{
	return ((unsigned long)bytes[0] << 24) | ((unsigned long)bytes[1] << 16) |
		((unsigned long)bytes[2] << 8) | bytes[3];
}

short mods_read_short(
	byte const *bytes)
{
	return (short)mods_read_be16(bytes);
}

real mods_read_real(
	byte const *bytes)
{
	unsigned long bits = mods_read_be32(bytes);
	real value;

	memcpy(&value, &bits, sizeof(value));

	return value;
}

/* whether `size` bytes at `offset` lie within `file_size` */
boolean mods_in_file(
	unsigned long offset,
	unsigned long size,
	unsigned long file_size)
{
	return offset <= file_size && size <= file_size - offset;
}

boolean mods_finite_real(
	real value)
{
	return value == value && value - value == 0.f;
}

boolean mods_tag_file_header_valid(
	byte const *file,
	unsigned long group_tag,
	short version)
{
	return mods_read_be32(file + MOD_TAG_FILE_GROUP_OFFSET) == group_tag &&
		!memcmp(file + MOD_TAG_FILE_SIGNATURE_OFFSET, "blam", 4) &&
		mods_read_be32(file + MOD_TAG_FILE_HEADER_SIZE_OFFSET) == MOD_TAG_FILE_HEADER_SIZE &&
		mods_read_short(file + MOD_TAG_FILE_VERSION_OFFSET) == version;
}

long mods_tag_file_find(
	long tag_index,
	char const *extension)
{
	char const *name = tag_get_name(tag_index);
	char tag_file[512];

	if (!mods_globals.map_loaded || !name || !*name || strlen(name) + strlen(extension) >= sizeof(tag_file))
	{
		return NONE;
	}
	strcpy(tag_file, name);
	strcat(tag_file, extension);

	return port_mods_file_find(tag_file, mods_globals.map_name);
}

byte *mods_tag_file_read(
	long file,
	unsigned long *size,
	char const **reason)
{
	unsigned long stamp[2];
	byte *data;

	*reason = "it cannot be read";
	if (!port_mods_file_stamp(file, size, stamp))
	{
		return NULL;
	}
	if (*size < MOD_TAG_FILE_HEADER_SIZE || *size > MAXIMUM_MOD_TAG_FILE_SIZE)
	{
		*reason = "it is not the size of a tag file";
		return NULL;
	}
	data = malloc(*size);
	if (!data)
	{
		*reason = "out of memory";
		return NULL;
	}
	if (!port_mods_file_read(file, 0, data, *size))
	{
		free(data);
		return NULL;
	}

	return data;
}

boolean mods_memory_take(
	unsigned long size)
{
	if (size > MAXIMUM_KEPT_BYTES - mods_globals.kept_bytes)
	{
		return FALSE;
	}
	mods_globals.kept_bytes += size;

	return TRUE;
}

unsigned long mods_memory_left(
	void)
{
	return MAXIMUM_KEPT_BYTES - mods_globals.kept_bytes;
}

void mods_memory_give(
	unsigned long size)
{
	mods_globals.kept_bytes -= MIN(size, mods_globals.kept_bytes);

	return;
}

/* the host path of the map loaded, where it is the stock map of the maps folder:
not a Custom Edition map, which a stock map's name (the name its tags load by)
may be (custom_maps\\bloodgulch, the stock bloodgulch's) */
static boolean mods_map_file_path(
	char *path,
	unsigned long size)
{
	char xbox_path[256];

	if (!map_content_id_map_path(cache_files_map_directory(), mods_globals.map_name,
			custom_edition_cache_tags_loaded(), xbox_path, sizeof(xbox_path)))
	{
		return FALSE;
	}
	platform_translate_path(xbox_path, path, size);

	return path[0] != 0;
}

/* the ids kept in the cache's folder, so that the next start has them */
static void mods_content_id_cache(
	void)
{
	static boolean cache_set;
	char path[1024];

	if (!cache_set)
	{
		platform_translate_path("z:\\map_content_ids.txt", path, sizeof(path));
		map_content_id_cache_file(path[0] ? path : NULL);
		cache_set = TRUE;
	}

	return;
}

/* the map's file in the maps folder, read once for its id and kept by the
file's path, size and times (map_content_id.h) */
boolean mods_map_content_id(
	byte id[32])
{
	if (!mods_globals.map_loaded)
		return FALSE;
	if (!mods_globals.content_id_known)
	{
		char path[1024];

		mods_content_id_cache();
		if (!mods_map_file_path(path, sizeof(path)) || !map_content_id_of_path(path, mods_globals.content_id))
			return FALSE;
		mods_globals.content_id_known = TRUE;
	}
	memcpy(id, mods_globals.content_id, 32);

	return TRUE;
}

/* the same if it is known already (asked for, or kept from a start before):
the map's file is never read */
boolean mods_map_content_id_known(
	byte id[32])
{
	char path[1024];

	if (!mods_globals.map_loaded)
		return FALSE;
	if (!mods_globals.content_id_known)
	{
		mods_content_id_cache();
		if (!mods_map_file_path(path, sizeof(path)) || !map_content_id_cached(path, mods_globals.content_id))
			return FALSE;
		mods_globals.content_id_known = TRUE;
	}
	memcpy(id, mods_globals.content_id, 32);

	return TRUE;
}

char const *mods_map_name(
	void)
{
	return mods_globals.map_name;
}

boolean mods_map_loaded(
	void)
{
	return mods_globals.map_loaded;
}

/* how many of the map's bitmaps the mods play (texture_cache_size_for_map):
and their lightmaps waiting for their bsp, which the cache is sized for as
the map loads */
long mods_bitmap_count(
	void)
{
	return mods_globals.bitmap_count + mod_bitmaps_waiting_count();
}

/* the built-ins' changes: the HD effects' and the MCC import's, each with
whether it is on in its lowest bit */
static void builtin_changes_now(
	unsigned long changes[2])
{
	changes[0] = hd_effects_changes();
	changes[1] = mcc_import_changes();
}

static boolean builtins_on(
	unsigned long const changes[2])
{
	return (changes[0] & 1) || (changes[1] & 1);
}

boolean mods_builtins_played(
	void)
{
	unsigned long changes[2];

	builtin_changes_now(changes);
	return mods_globals.map_loaded && mods_globals.builtins && builtins_on(changes);
}

void mods_builtins_update(
	void)
{
	unsigned long changes[2];
	boolean remove_all;

	if (!mods_globals.map_loaded || !mods_globals.builtins)
		return;
	builtin_changes_now(changes);
	if (changes[0] == mods_globals.builtin_changes[0] && changes[1] == mods_globals.builtin_changes[1])
		return;
	/* (turned on in a map whose effects were never made: made now) */
	if ((changes[0] & 1) && hd_effects_wanted())
	{
		hd_effects_build_now(cache_files_map_directory());
		changes[0] = hd_effects_changes();
	}
	remove_all = !mods_globals.enabled || !port_mods_played();
	xgpu_backend_consume();
	mods_globals.bitmap_count = mod_bitmaps_update(remove_all, FALSE);
	/* (the import's material maps and sounds follow its switch and files) */
	if (changes[1] != mods_globals.builtin_changes[1])
	{
		mod_materials_update(remove_all, FALSE);
		mods_globals.sound_count = mod_sounds_update(remove_all, FALSE);
	}
	mods_globals.builtin_changes[0] = changes[0];
	mods_globals.builtin_changes[1] = changes[1];
	texture_cache_size_for_map();
}

void mods_structure_bsp_read(
	short structure_bsp_index,
	struct structure_bsp const *structure_bsp)
{
	if (!mods_globals.map_loaded || !structure_bsp)
	{
		return;
	}
	mods_globals.bitmap_count = mod_bitmaps_structure_bsp_read(structure_bsp_index, structure_bsp);

	return;
}

boolean mods_played_on_map(
	long counts[4])
{
	counts[0] = mods_globals.string_count;
	counts[1] = mods_globals.bitmap_count;
	counts[2] = mods_globals.sound_count;
	counts[3] = mods_globals.model_count;

	return mods_globals.map_loaded && mods_globals.enabled;
}

/* (scenario_tags_load, once a map's tags are loaded) */
void mods_tags_loaded(
	char const *map_name)
{
	/* (a map whose tags loaded, but not the rest of it, is not unloaded
	before the next map's tags load over its own: what the mods made for it
	goes, and nothing of it is written over the new map's tags) */
	if (mods_globals.map_loaded)
		mods_let_go(FALSE);
	/* MCC owns its converted tags. Leave mods inactive, including console
	and menu reapplication, until an Xbox or Custom Edition map loads. */
	if (mcc_level_name(map_name))
		return;
	mods_globals.map_loaded = TRUE;
	/* (none on the maps of the menus' pictures, drawn as they shipped:
	a mod changes a map's tags, not its file's checksum, so a picture drawn
	with one would be cached as the map's own; as mods_enable false, until
	the map changes) */
	mods_globals.enabled = !menu_pictures_stock_maps();
	mods_globals.builtins = mods_globals.enabled;
	/* (the HD effects, made as the game starts, made now if this map came
	first: a run that starts in a map, hd_effects.h) */
	if (mods_globals.builtins && hd_effects_wanted())
		hd_effects_build_now(cache_files_map_directory());
	/* (a test run's import from MCC, once, before the map's tags are played:
	HALO_MCC_IMPORT names the preview meshes, "all" for every one, and
	HALO_MCC_IMPORT_VOICES=1 imports the dialogue too) */
	{
		static boolean imported;
		char const *only = getenv("HALO_MCC_IMPORT");

		if (mods_globals.builtins && only && *only && !imported)
		{
			char const *voices = getenv("HALO_MCC_IMPORT_VOICES");

			imported = TRUE;
			mcc_import_now(cache_files_map_directory(), strcmp(only, "all") ? only : NULL,
				voices && *voices == '1');
		}
	}
	builtin_changes_now(mods_globals.builtin_changes);
	mods_globals.loose_sounds_enabled = mods_globals.enabled && config_boolean("audio.loose_sounds") != 0;
	csstrncpy(mods_globals.map_name, map_name ? map_name : "", sizeof(mods_globals.map_name) - 1);
	mods_globals.map_name[sizeof(mods_globals.map_name) - 1] = 0;
	/* (found again, unless the menus of this map just found them: the
	first map's, menu_tags.c) */
	if (port_mods_scans() == mods_globals.scans)
		port_mods_scan();
	mods_globals.scans = port_mods_scans();
	if (mods_globals.enabled && (port_mods_played() || mods_globals.loose_sounds_enabled))
	{
		mods_update(FALSE, TRUE);
	}
	/* (the built-ins, with no mods played) */
	else if (mods_globals.builtins && builtins_on(mods_globals.builtin_changes))
	{
		mods_globals.bitmap_count = mod_bitmaps_update(TRUE, TRUE);
		if (mods_globals.builtin_changes[1] & 1)
		{
			mod_materials_update(TRUE, TRUE);
			mods_globals.sound_count = mod_sounds_update(TRUE, TRUE);
		}
	}
	/* (the map's textures and the mods' bitmaps known, the texture cache
	takes the map's size: xbox_texture_cache.c) */
	texture_cache_size_for_map();

	return;
}

/* Every group lets go of what it made for the map; the map's models get
their own definitions back if `give_back` (their tags are still there). */
static void mods_let_go(
	boolean give_back)
{
	xgpu_backend_consume();
	mod_sounds_tags_unloaded();
	mod_bitmaps_tags_unloaded();
	mod_materials_tags_unloaded();
	mod_models_tags_unloaded(give_back);
	mod_strings_tags_unloaded();
	mods_globals.map_loaded = FALSE;
	mods_globals.enabled = FALSE;
	mods_globals.builtins = FALSE;
	mods_globals.loose_sounds_enabled = FALSE;
	mods_globals.map_name[0] = 0;
	mods_globals.content_id_known = FALSE;
	mods_globals.kept_bytes = 0;
	mods_globals.string_count = 0;
	mods_globals.bitmap_count = 0;
	mods_globals.sound_count = 0;
	mods_globals.model_count = 0;

	return;
}

/* (scenario_tags_unload, once the sound and texture caches are closed: no
cache block holds a mod's permutation or bitmap; nothing draws a model) */
void mods_tags_unloaded(
	void)
{
	mods_let_go(TRUE);

	return;
}

boolean mods_say(
	void)
{
	return mods_globals.say;
}

/* The data root's tags folder remains independent of mod packs. Both use
the same sound decoder and override table, so toggling either restores the
map's definition before applying the other source. */
boolean loose_sounds_enabled(
	void)
{
	return mods_globals.loose_sounds_enabled;
}

void loose_sounds_reload(
	void)
{
	if (!mods_globals.map_loaded)
		return;
	if (!mods_globals.loose_sounds_enabled)
	{
		console_warning("loose sounds are off (loose_sounds true, or audio.loose_sounds in config.toml)");
		return;
	}
	mods_globals.say = TRUE;
	mods_globals.sound_count = mod_sounds_update(!mods_globals.enabled, FALSE);
	mods_globals.say = FALSE;

	return;
}

void loose_sounds_enable(
	boolean enabled)
{
	if (!mods_globals.map_loaded || enabled == mods_globals.loose_sounds_enabled)
		return;
	mods_globals.loose_sounds_enabled = enabled;
	mods_globals.say = TRUE;
	mods_globals.sound_count = mod_sounds_update(!mods_globals.enabled, FALSE);
	mods_globals.say = FALSE;

	return;
}

/* (the script function mods_reload) */
void mods_reload(
	void)
{
	if (!mods_globals.map_loaded)
	{
		return;
	}
	if (!mods_globals.enabled)
	{
		console_warning("the mods are off until mods_enable true, or the map changes");
		return;
	}
	console_printf(FALSE, "mods: %ld played", port_mods_scan());
	mods_globals.scans = port_mods_scans();
	mods_globals.say = TRUE;
	mods_update(FALSE, FALSE);
	mods_globals.say = FALSE;

	return;
}

/* (the Mods menu's OK, menu_functions.c) The mods found again and played
on the map in their new order, quietly. */
void mods_apply(
	void)
{
	if (!mods_globals.map_loaded)
	{
		port_mods_scan();
		return;
	}
	port_mods_scan();
	mods_globals.scans = port_mods_scans();
	if (mods_globals.enabled)
	{
		mods_update(FALSE, FALSE);
	}

	return;
}

/* (the script function mods_enable) Plays the mods' tags, or gives the
map's back, until the map changes. */
void mods_enable(
	boolean enabled)
{
	if (!mods_globals.map_loaded || enabled == mods_globals.enabled)
	{
		return;
	}
	mods_globals.enabled = enabled;
	if (enabled)
	{
		port_mods_scan();
		mods_globals.scans = port_mods_scans();
	}
	mods_globals.say = TRUE;
	mods_update(!enabled, FALSE);
	mods_globals.say = FALSE;

	return;
}

/* (the script function mods_list) */
void mods_list(
	void)
{
	long count = port_mods_count();
	long index;

	if (!count)
	{
		console_printf(FALSE, "mods: none in the mods folder");
	}
	/* (in their load order) */
	for (index = 0; index < count; index++)
	{
		char text[512];

		if (port_mods_describe(port_mods_at(index), text, sizeof(text), mods_globals.map_name))
		{
			console_printf(FALSE, "%s", text);
		}
	}
	if (mods_globals.map_loaded)
	{
		byte id[32];
		char text[65];

		if (mods_map_content_id_known(id))
		{
			map_content_id_text(id, text);
			console_printf(FALSE, "mods: %s content id %s", mods_globals.map_name, text);
		}
		if (mods_globals.enabled)
		{
			console_printf(FALSE, "mods: on %s, %ld string lists, %ld bitmaps, %ld sounds and %ld models are theirs (%lu KB kept)",
				mods_globals.map_name, mods_globals.string_count, mods_globals.bitmap_count, mods_globals.sound_count,
				mods_globals.model_count, mods_globals.kept_bytes / 1024);
		}
		else
		{
			console_printf(FALSE, "mods: off on %s until mods_enable true", mods_globals.map_name);
		}
	}

	return;
}
