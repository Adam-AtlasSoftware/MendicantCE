/*
MOD_MODELS_SKIN.C (the harness's)

A mod's model's skin as the model is made or read again
(port/linux/game/mod_models.c's model_skin_update and
mod_models_part_skin, over the real mod_skins.c), against stubs of the
mods' files: taken beside a model with a rig, refused without one, kept
while its file is unchanged, and found by a part's vertex buffer.
*/

#include "harness.h"

#include "mod_skins.inc"

#define MAXIMUM_FILES 4
#define _error_silent 0
#define MIN(a, b) ((a) < (b) ? (a) : (b))

struct vertex_buffer { short type; short pad; long count; long offset; void *base_address; void *hardware_format; };
struct model_geometry_part { struct vertex_buffer vertex_buffer; };
struct mod_rig { short bone_count; };
static short mod_rig_bone_count(struct mod_rig const *rig) { return rig->bone_count; }

struct mod_model
{
	struct mod_model *next;
	long tag_index;
	long file;
	struct model_geometry_part *parts;
	long part_count;
	struct mod_rig *rig;
	struct mod_skin *skin;
	char *skin_path;
	unsigned long skin_size;
	unsigned long skin_stamp[2];
	short skin_bones;
	unsigned long rig_bytes;
	unsigned long skin_bytes;
	byte *skin_sent;
	unsigned long skin_sent_serial;
};
struct mod_model_override { struct mod_model *model; };

/* the mods' files: the model's own (0) and its skin's (1, or in another mod 2) */
static struct
{
	char const *mod;
	char const *path;
	unsigned char bytes[256];
	unsigned long size;
	unsigned long stamp;
} files[MAXIMUM_FILES];
static long skin_file = 1;
static int reads, warnings;
static struct mod_model_override test_override;
struct rig_palette { struct mod_model *model; };
static struct
{
	struct mod_model *models;
	struct rig_palette *rig_palettes;
	long rig_palette_count;
	struct mod_model *rig_model;
	unsigned long rig_part_sent;
} mod_models_globals;
/* the renderer's MOD_SKIN records sent (kind, part's joints' key, count),
and the times what it was sent was forgotten */
#define XGPU_STREAM_MOD_SKIN_PART 0u
static char sent[256];
static unsigned long sent_serial = 1;
static int xgpu_backend_mod_skin(unsigned long kind, unsigned long key, const void *data, unsigned long count,
	long segment, unsigned long offset)
{
	size_t length = strlen(sent);

	(void)segment, (void)offset;
	snprintf(sent + length, sizeof(sent) - length, "%lu %s %lu%s;", kind, key ? "part" : "none", count,
		data ? "" : " (no data)");
	return TRUE;
}
static unsigned long xgpu_backend_sent_serial(void) { return sent_serial; }
static unsigned long memory_left = 1UL << 30;
static boolean mods_memory_take(unsigned long size)
{
	if (size > memory_left)
		return FALSE;
	memory_left -= size;
	return TRUE;
}
static void mods_memory_give(unsigned long size) { memory_left += size; }

static long mods_tag_file_find(long tag_index, char const *extension)
{
	(void)tag_index;
	return !strcmp(extension, ".skin") ? skin_file : NONE;
}
static char const *port_mods_file_mod(long file) { return files[file].mod; }
static char const *port_mods_file_path(long file) { return files[file].path; }
static boolean port_mods_file_stamp(long file, unsigned long *size, unsigned long stamp[2])
{
	*size = files[file].size;
	stamp[0] = files[file].stamp, stamp[1] = 0;
	return TRUE;
}
static boolean port_mods_file_read(long file, unsigned long offset, void *out, unsigned long size)
{
	reads++;
	memcpy(out, files[file].bytes + offset, size);
	return TRUE;
}
#define error(priority, ...) ((void)(priority))
#define console_warning(...) (warnings++)
static char const *tag_get_name(long tag_index) { (void)tag_index; return "characters\\cyborg\\cyborg"; }
static struct mod_model_override *override_get(long model_index)
{
	return model_index == 7 ? &test_override : NULL;
}

#include "under_test.inc"

/* a skin of the two parts (2 and 1 vertices): node 0, node 1 and the helper 2 */
static unsigned long skin_bytes(unsigned char *bytes, unsigned char third_joint)
{
	static unsigned char const file[] = {
		'M', 'S', 'K', 'N', 1, 0, 0, 0, 2, 0, 0, 0,
		2, 0, 0, 0,
		0, 0, 1, 0, 0, 0, 0, 0, 128, 127, 0, 0,
		1, 0, 0, 0, 0, 0, 0, 0, 255, 0, 0, 0,
		1, 0, 0, 0,
		2, 0, 0, 0, 0, 0, 0, 0, 255, 0, 0, 0};

	memcpy(bytes, file, sizeof(file));
	bytes[sizeof(file) - 12] = third_joint;
	return sizeof(file);
}

static struct model_geometry_part parts[2];
static struct mod_rig rig = {3};
static struct mod_model made;

static void setup(void)
{
	memset(&made, 0, sizeof(made));
	memset(files, 0, sizeof(files));
	parts[0].vertex_buffer.count = 2;
	parts[1].vertex_buffer.count = 1;
	made.tag_index = 7, made.file = 0, made.parts = parts, made.part_count = 2, made.rig = &rig;
	test_override.model = &made;
	mod_models_globals.models = &made;
	memory_left = 1UL << 30;
	files[0].mod = "chief", files[0].path = "mods/chief/tags/cyborg.gbxmodel";
	files[1].mod = "chief", files[1].path = "mods/chief/tags/cyborg.skin";
	files[1].size = skin_bytes(files[1].bytes, 2), files[1].stamp = 1;
	files[2] = files[1];
	files[2].mod = "other";
	skin_file = 1;
	reads = warnings = 0;
	sent[0] = 0;
	sent_serial = 1;
	mod_models_globals.rig_palettes = NULL;
	mod_models_globals.rig_palette_count = 0;
	mod_models_globals.rig_model = NULL;
	mod_models_globals.rig_part_sent = 0;
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";
	boolean refused;
	long count;

	setup();
	if (!strcmp(name, "taken"))
	{
		struct mod_skin_vertex const *vertices;

		model_skin_update(&made, &refused);
		CHECK(made.skin && !refused && reads == 1, "taken");
		vertices = mod_models_part_skin(&parts[1].vertex_buffer, &count);
		CHECK(vertices && count == 1 && vertices[0].joints[0] == 2, "the second part's found by its buffer");
		CHECK(!mod_models_part_skin(&parts[1].vertex_buffer + 5, &count), "another buffer: none");
		CHECK(memory_left == (1UL << 30) - mod_skin_size(made.skin), "its memory the mods'");
		/* unchanged: not read again */
		model_skin_update(&made, &refused);
		CHECK(made.skin && !refused && reads == 1, "kept while its file is unchanged");
		/* changed: read again */
		files[1].stamp = 2;
		model_skin_update(&made, &refused);
		CHECK(made.skin && reads == 2, "read again when its file changes");
		/* another file of the same size and time (moved, or another mod's
		order): read again */
		files[1].path = "mods/chief/tags/characters/cyborg.skin";
		model_skin_update(&made, &refused);
		CHECK(made.skin && reads == 3, "read again from another path");
		/* gone */
		skin_file = NONE;
		model_skin_update(&made, &refused);
		CHECK(!made.skin && !made.skin_path && !refused, "let go when its file goes");
		CHECK(memory_left == 1UL << 30, "and its memory given back");
	}
	else if (!strcmp(name, "refused"))
	{
		files[1].size = skin_bytes(files[1].bytes, 3);
		model_skin_update(&made, &refused);
		CHECK(!made.skin && refused && warnings == 1, "a joint past the rig's bones refused");
		/* unchanged: still counted as left out, not read again */
		model_skin_update(&made, &refused);
		CHECK(!made.skin && refused && reads == 1, "still left out, not read again");
		CHECK(!mod_models_part_skin(&parts[0].vertex_buffer, &count), "none found");
	}
	else if (!strcmp(name, "no_rig"))
	{
		made.rig = NULL;
		model_skin_update(&made, &refused);
		CHECK(!made.skin && refused && reads == 0, "a model with no rig: its skin left out");
		/* its rig comes: the same file read now */
		made.rig = &rig;
		model_skin_update(&made, &refused);
		CHECK(made.skin && !refused, "taken once the model has its rig");
		/* a rig of fewer bones: read again, and refused */
		rig.bone_count = 2;
		model_skin_update(&made, &refused);
		CHECK(!made.skin && refused, "read again for another rig: its joint past it");
		rig.bone_count = 3;
	}
	else if (!strcmp(name, "memory"))
	{
		memory_left = 10;
		model_skin_update(&made, &refused);
		CHECK(!made.skin && refused && memory_left == 10, "a skin past the mods' memory left out");
	}
	else if (!strcmp(name, "forget"))
	{
		static struct rig_palette palette;

		/* its second part's joints sent, the model's draws begun */
		model_skin_update(&made, &refused);
		CHECK(made.skin && !refused, "taken");
		made.skin_sent = calloc(2, 1);
		made.skin_sent[1] = TRUE;
		made.skin_sent_serial = 1;
		mod_models_globals.rig_model = &made;
		mod_models_globals.rig_part_sent = 77;
		palette.model = &made;
		mod_models_globals.rig_palettes = &palette;
		mod_models_globals.rig_palette_count = 1;
		/* its file changed: the part sent let go, the rest forgotten */
		files[1].stamp = 2;
		model_skin_update(&made, &refused);
		CHECK(made.skin && !strcmp(sent, "0 part 0 (no data);"), "the part sent let go: %s", sent);
		CHECK(!made.skin_sent, "what was sent forgotten");
		CHECK(!mod_models_globals.rig_model && !mod_models_globals.rig_part_sent && !palette.model,
			"its draws no longer of it");
		/* sent before the renderer's stream began again: nothing to let go */
		sent[0] = 0;
		made.skin_sent = calloc(2, 1);
		made.skin_sent[0] = TRUE;
		sent_serial = 2;
		skin_file = NONE;
		model_skin_update(&made, &refused);
		CHECK(!made.skin && !sent[0] && !made.skin_sent, "nothing the renderer keeps: %s", sent);
	}
	else if (!strcmp(name, "other_mod"))
	{
		skin_file = 2;
		model_skin_update(&made, &refused);
		CHECK(!made.skin && !refused && reads == 0, "another mod's skin not the model's");
	}
	else
		return 2;
	mod_skin_delete(made.skin);
	free(made.skin_path);
	return 0;
}
