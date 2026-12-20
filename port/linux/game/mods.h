/*
MODS.H

The mods' tags played over a map's (mods.c), and the files they come from
(port/linux/src/port_mods.c).
*/

#ifndef __MODS_H
#define __MODS_H
#pragma once

/* ---------- headers */

#include "cseries.h"

/* ---------- constants */

/* a tag file's header (Halo PC's, big-endian, as the Halo Editing Kit and
Invader write it): its group, its header's size, its group's version and
its signature, then its tag's root */
#define MOD_TAG_FILE_HEADER_SIZE 0x40
#define MOD_TAG_FILE_GROUP_OFFSET 0x24
#define MOD_TAG_FILE_HEADER_SIZE_OFFSET 0x2C
#define MOD_TAG_FILE_VERSION_OFFSET 0x38
#define MOD_TAG_FILE_SIGNATURE_OFFSET 0x3C

/* the largest tag file read whole (the largest of Halo PC's sounds is a few
MB; a bitmap's pixels are read as they are drawn) */
#define MAXIMUM_MOD_TAG_FILE_SIZE (64UL * 1024 * 1024)

/* ---------- structures */

struct sound_permutation;
struct bitmap_data;
struct vertex_buffer;
struct structure_bsp;
struct structure_material;

/* ---------- prototypes/PORT_MODS.C (the platform layer's: port_mods.h) */

long port_mods_scan(void);
unsigned long port_mods_scans(void);
long port_mods_played(void);
long port_mods_file_find(char const *tag_file, char const *map_name);
long port_mods_sidecar_count(char const *map_name);
int port_mods_sidecar(char const *map_name, long position, char *path, unsigned long size, char const **mod);
int port_mods_file_stamp(long file, unsigned long *size, unsigned long stamp[2]);
int port_mods_file_read(long file, unsigned long offset, void *buffer, unsigned long size);
int port_mods_path_stamp(char const *path, unsigned long *size, unsigned long stamp[2]);
int port_mods_path_read(char const *path, unsigned long offset, void *buffer, unsigned long size);
long port_mods_file_order(long file);
char const *port_mods_file_mod(long file);
char const *port_mods_file_path(long file);
long port_mods_count(void);
long port_mods_at(long position);
char const *port_mods_folder(long index);
int port_mods_describe(long index, char *text, unsigned long size, char const *map_name);
int port_mods_report(char *text, unsigned long size, char const *map_name, int most);

/* ---------- prototypes/HD_EFFECTS.C (the platform layer's: hd_effects.h) */

int hd_effects_wanted(void);
void hd_effects_build_now(const char *maps_folder);
unsigned long hd_effects_changes(void);
int hd_effects_bitmap_file(const char *tag, char *path, unsigned long size, unsigned int *stock_crc);

/* ---------- prototypes/MCC_IMPORT.C (the platform layer's: mcc_import.h) */

void mcc_import_now(const char *maps_folder, const char *only, int voices);
unsigned long mcc_import_changes(void);
int mcc_import_bitmap_file(const char *tag, char *path, unsigned long size, unsigned int *stock_crc);
int mcc_import_tag_file(const char *tag, const char *extension, char *path, unsigned long size);

/* ---------- prototypes/MODS.C */

/* the game's (cache_files.c, scenario_tags_load and scenario_tags_unload) */
void mods_tags_loaded(char const *map_name);
void mods_tags_unloaded(void);
/* the game's (cache_files.c, scenario_structure_bsps_read_ahead, and
scenario.c, scenario_switch_structure_bsp): a structure bsp of the map read
where it loads, its lightmap layout known (mod_bitmaps_structure_bsp_read) */
void mods_structure_bsp_read(short structure_bsp_index, struct structure_bsp const *structure_bsp);
/* a structure bsp of the map read from the map, before anything of it is
changed (cache_files.c's structure_bsp_read, before its light cards are fixed;
a Custom Edition bsp's as its vertices are made): its structure fingerprint
found, and its map sidecar bound, the first time a map (mod_sidecars.c) */
void mods_structure_bsp_fingerprint(long tag_index, struct structure_bsp const *structure_bsp);
/* the console's (hs.c) */
void mods_reload(void);
void mods_enable(boolean enabled);
void mods_list(void);
/* Existing sound-authoring commands and audio.loose_sounds. Loose files
take priority over mod packs and stay enabled when mods_enable is false. */
void loose_sounds_reload(void);
void loose_sounds_enable(boolean enabled);
boolean loose_sounds_enabled(void);
/* the Mods menu's (menu_functions.c): the mods played again as it left them */
void mods_apply(void);
/* for each group's: whether its update is the console's, to say what it did
there */
boolean mods_say(void);

/* for each group's: a tag file's bytes */
unsigned long mods_read_be16(byte const *bytes);
unsigned long mods_read_be32(byte const *bytes);
short mods_read_short(byte const *bytes);
real mods_read_real(byte const *bytes);
boolean mods_in_file(unsigned long offset, unsigned long size, unsigned long file_size);
boolean mods_finite_real(real value);
/* whether the first bytes of a tag file are a header of the group's, of
its version */
boolean mods_tag_file_header_valid(byte const *file, unsigned long group_tag, short version);
/* the file of the mods played that is the tag `tag_index`'s with its
group's `extension` (".sound"), or NONE */
long mods_tag_file_find(long tag_index, char const *extension);
/* the whole file, in a buffer of the game's allocator (free() it); NULL
with *reason saying why not */
byte *mods_tag_file_read(long file, unsigned long *size, char const **reason);
/* what the mods' tags keep in memory, of all their groups: FALSE when
`size` more would be too much */
boolean mods_memory_take(unsigned long size);
void mods_memory_give(unsigned long size);
unsigned long mods_memory_left(void);
/* the map loaded's name ("a10"), and whether its tags are loaded */
char const *mods_map_name(void);
boolean mods_map_loaded(void);
/* how many of the map's bitmaps the mods play (xbox_texture_cache.c) */
long mods_bitmap_count(void);
/* whether the built-ins (the HD effects, the MCC import) are played on the
map loaded (not on the menus' pictures' maps: mod_bitmaps.c) */
boolean mods_builtins_played(void);
/* (main.c, each frame) the built-in HD effects played again when the
setting changed or they were made */
void mods_builtins_update(void);
/* whether the mods are played on the map loaded (not given back by
mods_enable false, nor left off its menu pictures), and how many of its
string lists, bitmaps, sounds and models are theirs (a Save Report's:
report_game.c) */
boolean mods_played_on_map(long counts[4]);

/* ---------- prototypes/MOD_SOUNDS.C */

/* every one of a group's: the map's tags played from the mods' files (or,
remove_all, none); as the map loads (at_load) nothing plays yet, and
nothing is said at the console. How many of its tags the mods play */
/* Loose sounds remain independent of remove_all (which disables packs). */
long mod_sounds_update(boolean remove_all, boolean at_load);
void mod_sounds_tags_unloaded(void);
/* (sound_cache_start_loading_sound) whether a permutation is a mod's, its
samples made PCM into buffer, at once or on the decoder's thread: *loaded
set once they are there */
boolean mod_sounds_read(struct sound_permutation const *permutation, void *buffer, boolean *loaded);
/* (sound_cache_flush, sound_cache_close) every mod sound piece asked for decoded */
void mod_sounds_decode_wait(void);
/* Whether the map's sound tag `tag_index` plays from a mod's or a loose tag file (an override) */
boolean mod_sounds_replaced(long tag_index);

/* ---------- prototypes/MOD_BITMAPS.C */

/* (remove_all: none of the mods' files; the built-in HD effects as
mods_builtins_played says) */
long mod_bitmaps_update(boolean remove_all, boolean at_load);
void mod_bitmaps_tags_unloaded(void);
/* the bytes the built-in HD effects played take more than the map's
bitmaps they are drawn for (texture_cache_size_for_map) */
unsigned long mod_bitmaps_builtin_extra_bytes(void);
/* (texture_cache_start_loading_bitmap) whether a bitmap is a mod's, its
pixels read at once into buffer and made the hardware's */
boolean mod_bitmaps_read(struct bitmap_data *bitmap, void *buffer);
/* whether a bitmap is a mod's, drawn for the map's (its pixels not the map's) */
boolean mod_bitmaps_drawn(struct bitmap_data const *bitmap);
/* whether a bitmap is a mod's (whose linear rows are padded as they load) */
boolean mod_bitmaps_contain(struct bitmap_data const *bitmap);
/* the map's size of what a bitmap draws to its own: 1 for the map's own
bitmap; for a mod's, its sprites' (or pages') ratio to the map's (0.5 for
a redraw at twice the size), by which what sizes a sprite, particle, decal
or detail object from a bitmap's texels multiplies them, so that a
replacement of any size draws at the map's size */
real mod_bitmaps_size_scale(struct bitmap_data const *bitmap);
/* a structure bsp of the map read (as the map loads, or switched to): its
lightmap layout known, the mods' lightmaps for it are taken or left out.
How many of the map's bitmaps the mods play then */
long mod_bitmaps_structure_bsp_read(short structure_bsp_index, struct structure_bsp const *structure_bsp);
/* the mods' lightmaps waiting for their bsp to be read (they are the
map's until then) */
long mod_bitmaps_waiting_count(void);

/* ---------- prototypes/MOD_LIGHTMAPS.C */

/* "lm1-" and 16 hexadecimal digits */
#define MOD_LIGHTMAP_FINGERPRINT_TEXT_SIZE 21
/* (the picture check's: docs/mods.md) */
#define MOD_LIGHTMAP_MINIMUM_CORRELATION 0.9f

/* the structure bsp's lightmap layout fingerprint, and as text */
unsigned long long mod_lightmap_fingerprint(struct structure_bsp const *structure_bsp);
/* a 32-bit word into a fingerprint (FNV-1a, 64 bits, its bytes little-endian
first: the sidecars' structure fingerprint is made the same way) */
void mod_fingerprint_word(unsigned long long *hash, long word);
/* whether a material's compressed vertices, then its lightmap vertices, are
there to read, its surfaces among the bsp's (vertex sizes: the compressed
environment vertex's and lightmap vertex's) */
boolean mod_lightmap_material_readable(struct structure_bsp const *structure_bsp,
	struct structure_material const *material, long vertex_size, long lightmap_vertex_size);
void mod_lightmap_fingerprint_text(unsigned long long fingerprint, char text[MOD_LIGHTMAP_FINGERPRINT_TEXT_SIZE]);
/* the fingerprint a lightmap's layout file holds, lower case: FALSE if it
holds none */
boolean mod_lightmap_sidecar_parse(char const *bytes, unsigned long size, char text[MOD_LIGHTMAP_FINGERPRINT_TEXT_SIZE]);
/* the bytes of a page's first level, 0 for a format the picture check
cannot read */
unsigned long mod_lightmap_page_size(struct bitmap_data const *bitmap);
/* the luminance of a page's first level (0 to 255, width x height of them),
from its pixels: FALSE for a format it cannot read */
boolean mod_lightmap_page_luminance(struct bitmap_data const *bitmap, byte const *pixels, real *luminance);
/* the correlation of the map's page with the mod's of the same layout (1:
the same picture), each reduced to the map's size and blurred */
real mod_lightmap_page_correlation(real const *map_luminance, long map_width, long map_height,
	real const *mod_luminance, long mod_width, long mod_height);

/* ---------- prototypes/MOD_SIDECARS.C */

/* "geo1-" and 16 hexadecimal digits */
#define MOD_STRUCTURE_FINGERPRINT_TEXT_SIZE 22

/* the map's sidecars (map_sidecar.h) of the mods played, opened and checked
as the map loads (at_load); the set is kept until the map goes, and a change
of the mods while it plays (mods_enable, the Mods menu) takes effect at the
next map's load. How many are open */
long mod_sidecars_update(boolean remove_all, boolean at_load);
void mod_sidecars_tags_unloaded(void);
/* a structure bsp of the map first read (mods_structure_bsp_fingerprint): its
fingerprint found and the bsp bound to the last sidecar in the load order
with sections made for it. Reads no section */
void mod_sidecars_structure_bsp_fingerprint(long tag_index, struct structure_bsp const *structure_bsp);
/* the structure fingerprint of a bsp: the data of it a sidecar's sections
are made from (docs/mods.md), and as text */
unsigned long long mod_structure_fingerprint(struct structure_bsp const *structure_bsp);
void mod_structure_fingerprint_text(unsigned long long fingerprint, char text[MOD_STRUCTURE_FINGERPRINT_TEXT_SIZE]);
/* the size a section of `type` (map_sidecar.h's fourcc) for the bsp inflates
to, from the sidecar the bsp is bound to: FALSE if it has none */
boolean mod_sidecars_section_size(short structure_bsp_index, unsigned long type, unsigned long long *size);
/* that section inflated into buffer (its size's bytes) and its SHA-256 taken
of the bytes as they are made, in one pass, from the file opened as the map
loaded: map_sidecar.h's MAP_SIDECAR_OK, or what was wrong (the buffer's bytes
are then not to be used). Any thread may read, until the map goes; with
cancel, the read stops within a piece (256 KB) once another thread sets it
(atomically), MAP_SIDECAR_ERROR_CANCELLED */
int mod_sidecars_section_read(short structure_bsp_index, unsigned long type, void *buffer, int const *cancel);
/* the sidecar a bsp's sections come from: its file's name and its mod's
folder; FALSE if none */
boolean mod_sidecars_structure_bsp_source(short structure_bsp_index, char const **leaf, char const **mod);

/* ---------- prototypes/MOD_STRINGS.C */

long mod_strings_update(boolean remove_all, boolean at_load);
void mod_strings_tags_unloaded(void);

/* ---------- prototypes/MOD_MODELS.C */

long mod_models_update(boolean remove_all, boolean at_load);
/* (before the tags go: the map's models are given back, unless give_back
is FALSE (the tags are gone already), and the mods' buffers let go) */
void mod_models_tags_unloaded(boolean give_back);
/* (custom_edition_part_palette) the nodes a mod's part of a model of many
nodes is drawn with, by its vertex buffer: their count, 0 for any other */
short mod_models_part_palette(struct vertex_buffer const *vertex_buffer, byte const **nodes);

#endif
