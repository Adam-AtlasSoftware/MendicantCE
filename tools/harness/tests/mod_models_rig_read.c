/*
MOD_MODELS_RIG_READ.C (the harness's)

A mod's model's rig read against the map's nodes
(port/linux/game/mod_models.c's model_rig_read and rig_matrix_rows, over
the real mod_rigs.c), with a stub node block: a node's parent out of range
taken as a root, a node's bind its default inverse's inverse in the rig's
rows (scaled and turned), and a file past the rigs' cap not read.
*/

#include "harness.h"

#include <stdlib.h>

#include "mod_rigs.inc"

typedef struct
{
	real scale;
	real_vector3d forward, left, up;
	real_point3d position;
} real_matrix4x3;

struct model_node
{
	char name[32];
	short parent_node_index;
	real_matrix4x3 runtime_default_inverse_matrix;
};

struct tag_block { long count; void *address; };
struct model { struct tag_block nodes; };
struct mod_model { struct model model; };

#define MIN(a, b) ((a) > (b) ? (b) : (a))
#define VALID_INDEX(index, count) (index >= 0 && index < count)
#define TAG_BLOCK_GET_ELEMENT(block, index, type) (&((type *)(block)->address)[index])
#define csstrncpy(to, from, size) (strncpy((to), (from), (size)), (to)[(size) - 1] = 0)

static char const *file_text;
static unsigned long file_size;
static int reads;

static boolean port_mods_file_read(long file, unsigned long offset, void *buffer, unsigned long size)
{
	(void)file;
	reads++;
	if (offset + size > file_size)
		return FALSE;
	memcpy(buffer, file_text + offset, size);
	return TRUE;
}

/* (a scaled rotation's inverse, as the game's) */
static void matrix4x3_inverse(real_matrix4x3 const *m, real_matrix4x3 *out)
{
	real s = 1.0f / m->scale;
	real_point3d p = m->position;

	out->scale = s;
	out->forward.i = m->forward.i, out->forward.j = m->left.i, out->forward.k = m->up.i;
	out->left.i = m->forward.j, out->left.j = m->left.j, out->left.k = m->up.j;
	out->up.i = m->forward.k, out->up.j = m->left.k, out->up.k = m->up.k;
	out->position.x = -s * (out->forward.i * p.x + out->left.i * p.y + out->up.i * p.z);
	out->position.y = -s * (out->forward.j * p.x + out->left.j * p.y + out->up.j * p.z);
	out->position.z = -s * (out->forward.k * p.x + out->left.k * p.y + out->up.k * p.z);
}

#include "under_test.inc"

static struct model_node nodes[3];
static struct mod_model made;

/* a node's frame: scaled by scale, its x, y and z taken to forward, left
and up, at position; its default inverse the frame's inverse */
static void node_at(struct model_node *node, char const *name, short parent, real scale, real_vector3d forward,
	real_vector3d left, real_vector3d up, real_point3d position)
{
	real_matrix4x3 frame;

	strcpy(node->name, name);
	node->parent_node_index = parent;
	frame.scale = scale, frame.forward = forward, frame.left = left, frame.up = up, frame.position = position;
	matrix4x3_inverse(&frame, &node->runtime_default_inverse_matrix);
}

int main(int argc, char **argv)
{
	static char const empty[] = "{\"version\": 1, \"bones\": [], \"helpers\": []}";
	real_vector3d x = {1, 0, 0}, y = {0, 1, 0}, z = {0, 0, 1}, minus_x = {-1, 0, 0};
	real_point3d origin = {0, 0, 1}, at = {1, 2, 3};
	char const *name = argc > 1 ? argv[1] : "";
	char reason[256];
	struct mod_rig *rig;
	int element;

	node_at(&nodes[0], "root", -1, 1, x, y, z, origin);
	node_at(&nodes[1], "pelvis", 0, 1, x, y, z, origin);
	node_at(&nodes[2], "spine", 1, 1, x, y, z, origin);
	made.model.nodes.count = 3;
	made.model.nodes.address = nodes;
	file_text = empty;
	file_size = (unsigned long)strlen(empty);
	if (!strcmp(name, "parent"))
	{
		/* (a tag's parent past its own index, or past the block) */
		nodes[2].parent_node_index = 7;
		rig = model_rig_read(&made, 1, file_size, reason, sizeof(reason));
		CHECK(rig, "a node whose parent is out of range taken: %s", reason);
		CHECK(mod_rig_bones(rig)[2].parent == -1 && mod_rig_bones(rig)[1].parent == 0, "taken as a root");
		mod_rig_delete(rig);
		nodes[2].parent_node_index = 2;
		rig = model_rig_read(&made, 1, file_size, reason, sizeof(reason));
		CHECK(rig && mod_rig_bones(rig)[2].parent == -1, "a node its own parent taken as a root");
		mod_rig_delete(rig);
	}
	else if (!strcmp(name, "matrix"))
	{
		/* spine: scaled 2, turned a quarter about z (x to y, y to -x), at
		(1, 2, 3): its bind in rows */
		static float const expected[12] = {0, -2, 0, 1, 2, 0, 0, 2, 0, 0, 2, 3};

		node_at(&nodes[2], "spine", 1, 2, y, minus_x, z, at);
		rig = model_rig_read(&made, 1, file_size, reason, sizeof(reason));
		CHECK(rig, "taken: %s", reason);
		for (element = 0; element < 12; element++)
			CHECK(fabsf(mod_rig_bones(rig)[2].bind[element] - expected[element]) < 1e-5f, "bind element %d: %g, not %g",
				element, mod_rig_bones(rig)[2].bind[element], expected[element]);
		mod_rig_delete(rig);
	}
	else if (!strcmp(name, "cap"))
	{
		/* a rig of the cap's size read; one byte more refused unread */
		static char big[MOD_RIG_FILE_MAXIMUM_SIZE + 2];

		memset(big, ' ', sizeof(big) - 1);
		memcpy(big, empty, strlen(empty));
		file_text = big;
		file_size = MOD_RIG_FILE_MAXIMUM_SIZE + 1;
		rig = model_rig_read(&made, 1, MOD_RIG_FILE_MAXIMUM_SIZE, reason, sizeof(reason));
		CHECK(rig && reads == 1, "a rig of the cap's size read: %s", reason);
		mod_rig_delete(rig);
		rig = model_rig_read(&made, 1, MOD_RIG_FILE_MAXIMUM_SIZE + 1, reason, sizeof(reason));
		CHECK(!rig && reads == 1 && strstr(reason, "larger"), "one byte more refused unread: %s", reason);
	}
	else
		return 2;
	return 0;
}
