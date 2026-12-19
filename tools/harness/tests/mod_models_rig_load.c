/*
MOD_MODELS_RIG_LOAD.C (the harness's)

A mod's model's rig as the model is made or read again
(port/linux/game/mod_models.c's model_rig_update, over the real
mod_rigs.c), against stubs of the mods' files: taken, its memory the
mods', kept while its file is unchanged, still counted as left out while a
refused file is, another mod's not taken.
*/

#include "harness.h"

#include "mod_rigs.inc"

#define _error_silent 0
#define RIG_FILE_EXTENSION ".rig.json"
#define csstrncpy(to, from, size) (strncpy((to), (from), (size)), (to)[(size) - 1] = 0)

struct mod_model
{
	long tag_index;
	long file;
	struct mod_rig *rig;
	char *rig_path;
	unsigned long rig_size;
	unsigned long rig_stamp[2];
	unsigned long rig_bytes;
};

static struct
{
	char const *mod;
	char const *path;
	char const *text;
	unsigned long stamp;
} files[3];
static long rig_file = 1;
static int reads, warnings;
static unsigned long memory_left;

static long mods_tag_file_find(long tag_index, char const *extension)
{
	(void)tag_index;
	return !strcmp(extension, ".rig.json") ? rig_file : NONE;
}
static char const *port_mods_file_mod(long file) { return files[file].mod; }
static char const *port_mods_file_path(long file) { return files[file].path; }
static boolean port_mods_file_stamp(long file, unsigned long *size, unsigned long stamp[2])
{
	*size = (unsigned long)strlen(files[file].text);
	stamp[0] = files[file].stamp, stamp[1] = 0;
	return TRUE;
}
static boolean mods_memory_take(unsigned long size)
{
	if (size > memory_left)
		return FALSE;
	memory_left -= size;
	return TRUE;
}
static void mods_memory_give(unsigned long size) { memory_left += size; }
#define error(priority, ...) ((void)(priority))
#define console_warning(...) (warnings++)
static char const *tag_get_name(long tag_index) { (void)tag_index; return "characters\\cyborg\\cyborg"; }

/* (mod_models.c's reader of the file against the map's nodes: here two
nodes, root and pelvis) */
static struct mod_rig *model_rig_read(struct mod_model const *made, long file, unsigned long size, char *reason,
	unsigned long reason_size)
{
	static struct mod_rig_node const nodes[2] = {
		{"root", -1, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1}}, {"pelvis", 0, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0.9f}}};
	enum mod_rig_status status;

	(void)made;
	reads++;
	return mod_rig_new(nodes, 2, files[file].text, size, &status, reason, reason_size);
}

#include "under_test.inc"

static struct mod_model made;

static void setup(void)
{
	static char const good[] = "{\"version\": 1, \"bones\": [{\"name\": \"pouch\", \"parent\": \"pelvis\", "
		"\"bind\": [1,0,0,0.1, 0,1,0,0, 0,0,1,0.9]}], \"helpers\": [{\"bone\": \"pouch\", \"type\": \"spring\"}]}";

	memset(&made, 0, sizeof(made));
	made.tag_index = 7;
	files[0].mod = "chief", files[0].path = "mods/chief/tags/cyborg.gbxmodel", files[0].text = "";
	files[1].mod = "chief", files[1].path = "mods/chief/tags/cyborg.rig.json", files[1].text = good;
	files[1].stamp = 1;
	files[2] = files[1];
	files[2].mod = "other";
	rig_file = 1;
	reads = warnings = 0;
	memory_left = 1UL << 30;
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";
	boolean refused;

	setup();
	if (!strcmp(name, "taken"))
	{
		model_rig_update(&made, &refused);
		CHECK(made.rig && !refused && reads == 1, "taken");
		CHECK(memory_left == (1UL << 30) - mod_rig_size(made.rig) && made.rig_bytes == mod_rig_size(made.rig),
			"its memory the mods'");
		model_rig_update(&made, &refused);
		CHECK(made.rig && !refused && reads == 1, "kept while its file is unchanged");
		files[1].stamp = 2;
		model_rig_update(&made, &refused);
		CHECK(made.rig && reads == 2 && memory_left == (1UL << 30) - mod_rig_size(made.rig), "read again, once counted");
		/* another file of the same size and time: read again */
		files[1].path = "mods/chief/tags/characters/cyborg.rig.json";
		model_rig_update(&made, &refused);
		CHECK(made.rig && reads == 3, "read again from another path");
		rig_file = NONE;
		model_rig_update(&made, &refused);
		CHECK(!made.rig && !refused && memory_left == 1UL << 30, "let go when its file goes, its memory given back");
	}
	else if (!strcmp(name, "refused"))
	{
		files[1].text = "{\"version\": 1, \"bones\": [], \"helpers\": [{\"bone\": \"nobody\", \"type\": \"twist\"}]}";
		model_rig_update(&made, &refused);
		CHECK(!made.rig && refused && warnings == 1, "a rig naming no bone of the model left out");
		model_rig_update(&made, &refused);
		CHECK(!made.rig && refused && reads == 1, "still counted as left out, not read again");
	}
	else if (!strcmp(name, "memory"))
	{
		memory_left = 10;
		model_rig_update(&made, &refused);
		CHECK(!made.rig && refused && memory_left == 10, "a rig past the mods' memory left out");
	}
	else if (!strcmp(name, "other_mod"))
	{
		rig_file = 2;
		model_rig_update(&made, &refused);
		CHECK(!made.rig && !refused && reads == 0, "another mod's rig not the model's");
	}
	else
		return 2;
	mod_rig_delete(made.rig);
	free(made.rig_path);
	return 0;
}
