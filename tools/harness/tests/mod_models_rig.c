/*
MOD_MODELS_RIG.C (the harness's)

A mod's model's rig as render_model poses it for each draw
(port/linux/game/mod_models.c's mod_models_rig_pose, over the real
mod_rigs.c): its springs stepped once a frame from its object's own pose,
each draw evaluated from its own, the state per object and model, and
forgotten with the game state; and the palettes sent to the renderer,
with the object's palette of the frame before where its motion is kept.
*/

#include "harness.h"

#include <math.h>

#include "types.inc"
#include "mod_rigs.inc"
#include "mod_skins.inc"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define csmemset memset
#define csmemcpy memcpy
#define TICKS_PER_SECOND 30
#define COUNT(array) ((int)(sizeof(array) / sizeof((array)[0])))
#define NODES 5
/* (datum indices: their salts' high bits set, as the game's are) */
#define MODEL ((long)0xe7410003UL) /* the rigged model's tag */
#define OTHER_MODEL ((long)0xe7420004UL) /* a first-person model of the object */
#define OBJECT ((long)0xe1a50005UL)
#define POUCH 9
#define XGPU_STREAM_MOD_SKIN_PART 0u
#define XGPU_STREAM_MOD_SKIN_PALETTE 1u
#define XGPU_STREAM_MOD_SKIN_DRAW 2u
#define XGPU_STREAM_MOD_SKIN_PREVIOUS 3u

struct model_node
{
	real_matrix4x3 runtime_default_inverse_matrix;
};
struct model_node_block
{
	long count;
	struct model_node *elements;
};
#define TAG_BLOCK_GET_ELEMENT(block, index, type) (&(block)->elements[(index)])
struct vertex_buffer { short type; short pad; long count; long offset; void *base_address; void *hardware_format; };
struct model_geometry_part { struct vertex_buffer vertex_buffer; };
struct model_vertex_compressed { char bytes[32]; };
struct mod_model
{
	struct mod_model *next;
	struct
	{
		struct model_node_block nodes;
	} model;
	struct mod_rig *rig;
	struct mod_skin *skin;
	struct model_geometry_part *parts;
	long part_count;
	byte *skin_sent;
	unsigned long skin_sent_serial;
};
struct mod_model_override
{
	struct mod_model *model;
};
struct object_datum
{
	long definition_index;
	struct
	{
		struct
		{
			long size;
		} node_matrices;
	} object;
};
struct object_definition
{
	struct
	{
		struct
		{
			long index;
		} model;
	} object;
};

#include "palette.inc"
#include "layouts.inc"
static struct
{
	struct mod_rig_states *rig_states;
	double rig_states_aged;
	struct rig_palette *rig_palettes;
	long rig_palette_count;
	long rig_palette_capacity;
	long rig_palette_frame;
	boolean rig_palette_sent;
	struct mod_model *rig_model;
	unsigned long rig_part_sent;
	unsigned long rig_sent_serial;
	struct rig_motion *rig_motions;
	long rig_motion_count;
	struct mod_model *models;
} mod_models_globals;
static struct
{
	long frame_index;
	struct
	{
		real_point3d position;
	} camera;
} render;

/* the world: one object, of the rigged model (or of another), its nodes
as the game has them this frame; the game's clock */
static struct model_node test_nodes[NODES];
static struct mod_model test_model = {NULL, {{NODES, test_nodes}}, NULL, NULL, NULL, 0, NULL, 0};

/* the renderer's MOD_SKIN records sent: written out as text (a DRAW's
part's place in the mirror after it); the times what it was sent was
forgotten (its stream begun again) */
static char sent[4096];
static unsigned long test_sent_serial = 1;
static int test_sending_fails;
/* (the last PALETTE's and PREVIOUS's matrices) */
static float sent_palette[MOD_RIG_BONES_MAXIMUM][12], sent_previous[MOD_RIG_BONES_MAXIMUM][12];
static int xgpu_backend_mod_skin(unsigned long kind, unsigned long key, const void *data, unsigned long count,
	long segment, unsigned long offset)
{
	size_t length = strlen(sent);

	if (data && count <= MOD_RIG_BONES_MAXIMUM && kind == XGPU_STREAM_MOD_SKIN_PALETTE)
		memcpy(sent_palette, data, count * sizeof(sent_palette[0]));
	if (data && count <= MOD_RIG_BONES_MAXIMUM && kind == XGPU_STREAM_MOD_SKIN_PREVIOUS)
		memcpy(sent_previous, data, count * sizeof(sent_previous[0]));

	snprintf(sent + length, sizeof(sent) - length, "%lu %s %lu%s", kind, key ? "part" : "none", count,
		data ? "" : " (no data)");
	length = strlen(sent);
	if (kind == XGPU_STREAM_MOD_SKIN_DRAW && key)
		snprintf(sent + length, sizeof(sent) - length, " at %ld:%lu", segment, offset);
	else
		CHECK(segment == -1 && offset == 0, "no place but a DRAW's");
	length = strlen(sent);
	snprintf(sent + length, sizeof(sent) - length, ";");
	return !test_sending_fails;
}
static unsigned long xgpu_backend_sent_serial(void)
{
	return test_sent_serial;
}
/* (a vertex buffer the mirror holds: its first vertex at the address the
test gives it, of segment 2; none past 0x10000) */
static int d3d8_vertex_buffer_place(const void *buffer, unsigned long size, long *segment, unsigned long *offset)
{
	CHECK(size == 2 * 32, "the part's vertices' bytes: %lu", size);
	if (!buffer || (unsigned long)buffer + size > 0x10000)
		return FALSE;
	*segment = 2;
	*offset = (unsigned long)buffer;
	return TRUE;
}
static struct mod_model_override test_override = {&test_model};
static struct object_datum test_object = {1, {{NODES * (long)sizeof(real_matrix4x3)}}};
static struct object_definition test_definition = {{{MODEL}}};
static real_matrix4x3 test_object_nodes[NODES];
static long test_time;
static real test_behind;
static long test_object_reads;

static struct mod_model_override *override_get(long model_index)
{
	return model_index == MODEL || model_index == OTHER_MODEL ? &test_override : NULL;
}

static struct object_datum *object_try_and_get(long object_index)
{
	return object_index == OBJECT ? &test_object : NULL;
}

static struct object_definition *object_definition_get(long definition_index)
{
	return definition_index == 1 ? &test_definition : NULL;
}

static real_matrix4x3 *object_get_node_matrices(long object_index)
{
	CHECK(object_index == OBJECT, "the object's nodes");
	test_object_reads++;
	return test_object_nodes;
}

/* the motion's (motion_vectors.c): the nodes of the object drawn now whose
motion is kept (NULL none), and whether it has a frame before */
static void const *test_motion_nodes;
static boolean test_motion_history;
static boolean motion_vectors_skinning_drawn(real_matrix4x3 const *nodes, boolean *history)
{
	*history = FALSE;
	if (!nodes || nodes != test_motion_nodes)
		return FALSE;
	*history = test_motion_history;
	return TRUE;
}

static long game_time_get(void)
{
	return test_time;
}

static real render_interpolation_ticks_behind(void)
{
	return test_behind;
}

#include "under_test.inc"

static char const rig_json[] =
	"{\"version\": 1, \"bones\": ["
	"{\"name\": \"deltoid\", \"parent\": \"root\", \"bind\": [1,0,0,0, 0,1,0,0.2, 0,0,1,1.4]},"
	"{\"name\": \"forearm twist\", \"parent\": \"forearm\", \"bind\": [1,0,0,0.44, 0,1,0,0.2, 0,0,1,1.4]},"
	"{\"name\": \"aimer\", \"parent\": \"root\", \"bind\": [1,0,0,0, 0,1,0,0, 0,0,1,1.5]},"
	"{\"name\": \"knee volume\", \"parent\": \"forearm\", \"bind\": [1,0,0,0.3, 0,1,0,0.2, 0,0,1,1.4]},"
	"{\"name\": \"pouch\", \"parent\": \"pelvis\", \"bind\": [1,0,0,0.1, 0,1,0,0.15, 0,0,1,0.9]}],"
	" \"helpers\": [{\"bone\": \"pouch\", \"type\": \"spring\", \"stiffness\": 120, \"damping\": 9, \"gravity\": 0.3,"
	" \"limit_deg\": 25, \"length\": 0.08},"
	" {\"bone\": \"deltoid\", \"type\": \"copy_rotation\", \"source\": \"upperarm\", \"fraction\": 0.5},"
	" {\"bone\": \"knee volume\", \"type\": \"driven\", \"driver\": {\"function\": \"b\", \"range\": [0, 1]},"
	" \"translate\": [0, 0, 0.1]},"
	" {\"bone\": \"aimer\", \"type\": \"aim\", \"target\": \"camera\", \"axis\": \"y\"}]}";

static void matrix_identity(real_matrix4x3 *m)
{
	memset(m, 0, sizeof(*m));
	m->scale = 1.0f;
	m->forward.i = m->left.j = m->up.k = 1.0f;
}

static struct mod_rig_node const test_rig_nodes[NODES] = {
	{"root", -1, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1}},
	{"upperarm", 0, {1, 0, 0, 0, 0, 1, 0, 0.2f, 0, 0, 1, 1.4f}},
	{"forearm", 1, {1, 0, 0, 0.3f, 0, 1, 0, 0.2f, 0, 0, 1, 1.4f}},
	{"hand", 2, {1, 0, 0, 0.58f, 0, 1, 0, 0.2f, 0, 0, 1, 1.4f}},
	{"pelvis", 0, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0.9f}},
};

static void setup(void)
{
	struct mod_rig_node const *nodes = test_rig_nodes;
	enum mod_rig_status status;
	char error[256];
	int node;

	test_model.rig = mod_rig_new(nodes, NODES, rig_json, strlen(rig_json), &status, error, sizeof(error));
	CHECK(test_model.rig, "the rig taken: %s", error);
	/* (the nodes' default inverses: none, so a node's skin is its matrix) */
	for (node = 0; node < NODES; node++)
		matrix_identity(&test_nodes[node].runtime_default_inverse_matrix);
	memset(&mod_models_globals, 0, sizeof(mod_models_globals));
	test_definition.object.model.index = MODEL;
	test_object_reads = 0;
	test_object.object.node_matrices.size = NODES * (long)sizeof(real_matrix4x3);
	test_behind = 0.0f;
	render.camera.position.x = render.camera.position.y = render.camera.position.z = 0.0f;
	/* (a skin of no parts: a rig without one has no palettes) */
	{
		static unsigned char const none[12] = {'M', 'S', 'K', 'N', 1, 0, 0, 0, 0, 0, 0, 0};
		char const *reason;

		test_model.skin = mod_skin_new(none, sizeof(none), NULL, 0, 10, &reason);
		CHECK(test_model.skin, "the skin of no parts taken: %s", reason);
	}
	test_model.parts = NULL;
	test_model.part_count = 0;
	test_model.skin_sent = NULL;
	sent[0] = 0;
	test_sending_fails = 0;
}

static void teardown(void)
{
	long index;

	mod_skin_delete(test_model.skin);
	free(test_model.skin_sent);
	test_model.skin = NULL;
	test_model.skin_sent = NULL;
	for (index = 0; index < mod_models_globals.rig_palette_capacity; index++)
		free(mod_models_globals.rig_palettes[index].matrices);
	free(mod_models_globals.rig_palettes);
	mod_rig_states_delete(mod_models_globals.rig_states);
	mod_rig_delete(test_model.rig);
	for (index = 0; index < mod_models_globals.rig_motion_count; index++)
	{
		free(mod_models_globals.rig_motions[index].current);
		free(mod_models_globals.rig_motions[index].previous);
	}
	free(mod_models_globals.rig_motions);
	memset(&mod_models_globals, 0, sizeof(mod_models_globals));
	test_motion_nodes = NULL;
}

/* the body at tick t: walking along x and turning about z, moved by
offset (another draw of it), every node with it */
static void body(long t, real offset, real_matrix4x3 out[NODES])
{
	double angle = 0.04 * t;
	int node;

	for (node = 0; node < NODES; node++)
	{
		matrix_identity(&out[node]);
		out[node].forward.i = (real)cos(angle), out[node].forward.j = (real)sin(angle);
		out[node].left.i = (real)-sin(angle), out[node].left.j = (real)cos(angle);
		out[node].position.x = (real)(0.05 * t + offset + sin(angle));
		out[node].position.y = (real)(-cos(angle) + 1.0);
		out[node].position.z = (real)(0.02 * sin(t * 0.7));
	}
}

/* a draw of the object's model (or another), of the pose `pose`, as
render_model does it: posed, its palette found by its node matrices (copied
into palette), then over */
static short draw(long model, long object, real_matrix4x3 const pose[NODES], float (*palette)[12])
{
	real functions[4] = {0, 0, 0, 0};
	float const (*found)[12] = NULL;
	short count = mod_models_rig_pose(model, pose, NODES, object, functions);
	short found_count = mod_models_rig_palette(pose, &found);

	CHECK(found_count == count, "the draw's palette found by its node matrices (%d of %d)", found_count, count);
	if (count)
		memcpy(palette, found, count * sizeof(palette[0]));
	if (count)
		mod_models_rig_drawn(pose);
	CHECK(!mod_models_rig_palette(pose, &found), "and not found once the draw is over");
	return count;
}

static float palettes[4][MOD_RIG_BONES_MAXIMUM][12];

static void none_case(void)
{
	real_matrix4x3 pose[NODES];

	setup();
	body(0, 0.0f, pose);
	palettes[0][0][0] = 42.0f;
	CHECK(draw(0x00990001, OBJECT, pose, palettes[0]) == 0, "a model with no rig: no bones");
	CHECK(palettes[0][0][0] == 42.0f, "and its palette untouched");
	mod_rig_delete(test_model.rig);
	test_model.rig = NULL;
	CHECK(draw(MODEL, OBJECT, pose, palettes[0]) == 0, "a model whose rig was left out: none");
	CHECK(!mod_models_globals.rig_states, "and no springs' state made");
	teardown();
	/* a pose of fewer nodes than the rig's: none, and nothing found for it */
	setup();
	{
		real functions[4] = {0, 0, 0, 0};
		float const (*found)[12] = NULL;

		CHECK(mod_models_rig_pose(MODEL, pose, NODES - 2, NONE, functions) == 0, "a pose of too few nodes: none");
		CHECK(!mod_models_rig_palette(pose, &found), "and no palette found for it");
	}
	teardown();
}

static void palette_case(void)
{
	real_matrix4x3 pose[NODES];
	int node;

	setup();
	body(3, 0.0f, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	CHECK(draw(MODEL, OBJECT, pose, palettes[0]) == 10, "the rig's bones: 5 nodes and 5 helpers");
	for (node = 0; node < NODES; node++)
	{
		float rows[12];

		rig_matrix_rows(&pose[node], rows);
		CHECK(!memcmp(rows, palettes[0][node], sizeof(rows)), "node %d's skin matrix as drawn", node);
	}
	CHECK(palettes[0][5][0] != 0.0f, "the helpers worked out");
	teardown();
}

/* each frame the object drawn as the game has it, and in the second run
also from another pose (its reflection, its legs alone): the object's draw
is the same bits */
static void once_case(void)
{
	static float alone[3][MOD_RIG_BONES_MAXIMUM][12];
	real_matrix4x3 pose[NODES], other[NODES];
	int run;
	long t;

	for (run = 0; run < 2; run++)
	{
		setup();
		for (t = 0; t < 30; t++)
		{
			test_time = 300 + t;
			body(t, 0.0f, pose);
			memcpy(test_object_nodes, pose, sizeof(pose));
			if (run)
			{
				body(t, 0.4f, other);
				CHECK(draw(MODEL, OBJECT, other, palettes[1]) == 10, "another pose first");
			}
			CHECK(draw(MODEL, OBJECT, pose, palettes[0]) == 10, "the object's");
			if (run)
				CHECK(draw(MODEL, OBJECT, other, palettes[1]) == 10, "another pose after");
		}
		memcpy(alone[run], palettes[0], sizeof(palettes[0]));
		teardown();
	}
	CHECK(!memcmp(alone[0], alone[1], sizeof(alone[0])), "other draws leave the object's springs as they were");
	CHECK(fabs(alone[0][POUCH][3] - alone[0][4][3]) > 1e-4 || fabs(alone[0][POUCH][0] - alone[0][4][0]) > 1e-4,
		"the spring swings");
}

/* drawn only from another pose than the object's: its springs step from
the object's own */
static void object_pose_case(void)
{
	static float stepped[2][MOD_RIG_BONES_MAXIMUM][12];
	real_matrix4x3 pose[NODES], other[NODES];
	int run;
	long t;

	for (run = 0; run < 2; run++)
	{
		setup();
		for (t = 0; t < 30; t++)
		{
			test_time = 300 + t;
			body(t, 0.0f, pose);
			memcpy(test_object_nodes, pose, sizeof(pose));
			body(t, 0.4f + 0.05f * (t % 3), other);
			CHECK(draw(MODEL, OBJECT, run ? other : pose, palettes[0]) == 10, "drawn");
		}
		/* the object's own pose drawn: as its springs were stepped */
		CHECK(draw(MODEL, OBJECT, pose, stepped[run]) == 10, "the object's pose");
		teardown();
	}
	CHECK(!memcmp(stepped[0][POUCH], stepped[1][POUCH], sizeof(stepped[0][POUCH])),
		"stepped from the object's own pose, whatever was drawn");
}

/* nodes whose default inverses are not none: the object's own pose
stepped from is its nodes' skin matrices (node by default inverse), as
the draw's are; the same as a model stepping from the pose drawn */
static void inverse_case(void)
{
	static float stepped[2][MOD_RIG_BONES_MAXIMUM][12];
	real_matrix4x3 pose[NODES], skin[NODES];
	int run, node;
	long t;

	for (run = 0; run < 2; run++)
	{
		setup();
		for (node = 0; node < NODES; node++)
		{
			test_nodes[node].runtime_default_inverse_matrix.position.x = -0.1f * (real)node;
			test_nodes[node].runtime_default_inverse_matrix.position.z = -1.0f;
		}
		for (t = 0; t < 30; t++)
		{
			test_time = 300 + t;
			body(t, 0.0f, pose);
			memcpy(test_object_nodes, pose, sizeof(pose));
			for (node = 0; node < NODES; node++)
				matrix4x3_multiply(&pose[node], &test_nodes[node].runtime_default_inverse_matrix, &skin[node]);
			/* (the object's model, stepped from the object's nodes; or its
			first-person model, from the pose drawn) */
			CHECK(draw(run ? OTHER_MODEL : MODEL, OBJECT, skin, stepped[run]) == 10, "drawn");
		}
		teardown();
	}
	CHECK(!memcmp(stepped[0][POUCH], stepped[1][POUCH], sizeof(stepped[0][POUCH])),
		"the object's nodes taken by their default inverses");
}

/* a model not the object's own (its first-person model): its springs step
from the pose drawn, the object's nodes never read for it */
static void first_person_case(void)
{
	real_matrix4x3 pose[NODES];
	struct mod_rig_states *direct = mod_rig_states_new();
	long t;

	setup();
	for (t = 0; t < 30; t++)
	{
		struct mod_rig_instance instance;
		float rows[NODES][12];
		int node;

		test_time = 300 + t;
		body(t, 0.0f, pose);
		/* (the object's nodes are not this model's) */
		memset(test_object_nodes, 0, sizeof(test_object_nodes));
		CHECK(draw(OTHER_MODEL, OBJECT, pose, palettes[0]) == 10, "the first-person model");
		for (node = 0; node < NODES; node++)
			rig_matrix_rows(&pose[node], rows[node]);
		memset(&instance, 0, sizeof(instance));
		instance.key = 1;
		instance.game_seconds = test_time / 30.0;
		instance.node_matrices = (float const (*)[12])rows;
		instance.node_count = NODES;
		CHECK(mod_rig_step(test_model.rig, direct, &instance, palettes[1], NULL) == MOD_RIG_OK, "direct");
	}
	CHECK(test_object_reads == 0, "the object's nodes not read for another model");
	CHECK(!memcmp(palettes[0][POUCH], palettes[1][POUCH], sizeof(palettes[0][POUCH])), "stepped from the pose drawn");
	mod_rig_states_delete(direct);
	teardown();
}

/* the springs' state per object and model; none for no object; all
forgotten with the game state */
static void keys_case(void)
{
	real_matrix4x3 pose[NODES];

	setup();
	test_time = 300;
	body(0, 0.0f, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	CHECK(draw(MODEL, NONE, pose, palettes[0]) == 10, "no object");
	CHECK(!mod_models_globals.rig_states || mod_rig_states_count(mod_models_globals.rig_states) == 0,
		"no state for no object");
	CHECK(draw(MODEL, OBJECT, pose, palettes[0]) == 10, "the object");
	CHECK(draw(OTHER_MODEL, OBJECT, pose, palettes[0]) == 10, "its first-person model");
	CHECK(mod_rig_states_count(mod_models_globals.rig_states) == 2, "one state per object and model: %ld",
		mod_rig_states_count(mod_models_globals.rig_states));
	/* (a model's reloaded: its own forgotten, the other's kept) */
	mod_rig_states_forget(mod_models_globals.rig_states, (unsigned long)MODEL);
	CHECK(mod_rig_states_count(mod_models_globals.rig_states) == 1, "one model's forgotten: %ld left",
		mod_rig_states_count(mod_models_globals.rig_states));
	mod_models_game_state_rewritten();
	CHECK(mod_rig_states_count(mod_models_globals.rig_states) == 0, "forgotten with the game state");
	teardown();
}

/* a draw queued for later (its node matrices copied): its palette found by
the copy for the rest of the frame, not the next; a draw of a model with
no rig finds none */
static void queued_case(void)
{
	static real_matrix4x3 pose[NODES], copy[NODES];
	float const (*found)[12] = NULL;
	real functions[4] = {0, 0, 0, 0};

	setup();
	test_time = 300;
	render.frame_index = 7;
	body(0, 0.0f, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed");
	memcpy(palettes[0], mod_models_globals.rig_palettes[0].matrices, 10 * sizeof(palettes[0][0]));
	memcpy(copy, pose, sizeof(copy));
	mod_models_rig_copied(pose, copy, FALSE);
	mod_models_rig_drawn(pose);
	CHECK(mod_models_rig_palette(copy, &found) == 10 && !memcmp(found, palettes[0], 10 * sizeof(palettes[0][0])),
		"the queued copy's palette found");
	/* another draw at the same node matrices (the stack's), of no rig */
	CHECK(mod_models_rig_pose(0x00990001, pose, NODES, OBJECT, functions) == 0, "no rig");
	CHECK(!mod_models_rig_palette(pose, &found), "a later draw of no rig finds none");
	CHECK(mod_models_rig_palette(copy, &found) == 10, "the copy's kept for the frame");
	render.frame_index++;
	CHECK(!mod_models_rig_palette(copy, &found), "and not the next frame's");
	teardown();
}

/* the draw's skinning as the game has it (render.h): its Xbox layout, the
rig's palette kept beside it, not in it */
static void layout_case(void)
{
	printf("render_skinning %u\n", (unsigned)sizeof(struct render_skinning));
}

/* the renderer's memory pool used again in a frame (a window begun, the
transparent queue released): a copy's palette is not found by another
draw's copy at the same place */
static void pool_case(void)
{
	static real_matrix4x3 pose[NODES], other[NODES], copy[NODES];
	float const (*found)[12] = NULL;
	real functions[4] = {0, 0, 0, 0};

	setup();
	test_time = 300;
	render.frame_index = 9;
	body(0, 0.0f, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed");
	mod_models_rig_copied(pose, copy, FALSE);
	mod_models_rig_drawn(pose);
	CHECK(mod_models_rig_palette(copy, &found) == 10, "the queued copy's found");
	/* the queue released: its copies gone */
	mod_models_rig_pool_released(FALSE);
	CHECK(!mod_models_rig_palette(copy, &found), "a released queue's copy not found");
	/* a window's copy kept through the queue's release, not the window's */
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed again");
	mod_models_rig_copied(pose, copy, TRUE);
	mod_models_rig_drawn(pose);
	mod_models_rig_pool_released(FALSE);
	CHECK(mod_models_rig_palette(copy, &found) == 10, "a window's copy kept through the queue's release");
	mod_models_rig_pool_released(TRUE);
	CHECK(!mod_models_rig_palette(copy, &found), "and not the window's");
	/* a draw of no rig copied where a rigged draw's copy was, in the same
	pool: not given that palette */
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed a third time");
	mod_models_rig_copied(pose, copy, FALSE);
	mod_models_rig_drawn(pose);
	body(1, 0.0f, other);
	mod_models_rig_copied(other, copy, FALSE);
	CHECK(!mod_models_rig_palette(copy, &found), "another draw's copy at the same place finds none");
	/* the next frame: a draw's own palette (in a table entry a copy had)
	kept through the pool's release */
	render.frame_index++;
	CHECK(mod_models_rig_pose(MODEL, other, NODES, NONE, functions) == 10, "posed the next frame");
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "and again");
	mod_models_rig_pool_released(TRUE);
	CHECK(mod_models_rig_palette(pose, &found) == 10 && mod_models_rig_palette(other, &found) == 10,
		"draws' own palettes not the pool's");
	mod_models_rig_drawn(pose);
	mod_models_rig_drawn(other);
	teardown();
}

/* many draws in a frame (more than the table first holds), copied: each
copy's palette its draw's; the next frames' tables start again */
static void many_case(void)
{
	static real_matrix4x3 poses[40][NODES], copies[40][NODES];
	static float expected[MOD_RIG_BONES_MAXIMUM][12];
	float const (*found)[12] = NULL;
	real functions[4] = {0, 0, 0, 0};
	int index, frame;

	setup();
	test_time = 300;
	render.frame_index = 11;
	for (index = 0; index < 40; index++)
	{
		body(index, 0.0f, poses[index]);
		CHECK(mod_models_rig_pose(MODEL, poses[index], NODES, NONE, functions) == 10, "posed");
	}
	for (index = 0; index < 40; index++)
	{
		CHECK(mod_models_rig_palette(poses[index], &found) == 10, "draw %d's found", index);
		memcpy(expected, found, 10 * sizeof(expected[0]));
		mod_models_rig_copied(poses[index], copies[index], FALSE);
		CHECK(mod_models_rig_palette(copies[index], &found) == 10 && !memcmp(found, expected, 10 * sizeof(expected[0])),
			"copy %d's palette its draw's", index);
	}
	for (frame = 0; frame < 5; frame++)
	{
		render.frame_index++;
		CHECK(mod_models_rig_pose(MODEL, poses[0], NODES, NONE, functions) == 10, "posed");
		CHECK(mod_models_globals.rig_palette_count == 1, "frame %d's table: its own draw alone (%ld)", frame,
			mod_models_globals.rig_palette_count);
	}
	teardown();
}

/* the draw's object's functions, the camera and the clock between the
ticks as the game has them */
static void inputs_case(void)
{
	real_matrix4x3 pose[NODES], moved[NODES];
	real functions[4] = {0, 0, 0, 0};
	float const (*found)[12] = NULL;

	setup();
	test_time = 300;
	render.frame_index = 20;
	body(0, 0.0f, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	CHECK(draw(MODEL, OBJECT, pose, palettes[0]) == 10, "drawn");
	functions[1] = 1.0f;
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "with function B");
	CHECK(mod_models_rig_palette(pose, &found) == 10 && fabs(found[8][11] - palettes[0][8][11] - 0.1) < 1e-5,
		"function B drives the knee volume");
	mod_models_rig_drawn(pose);
	functions[1] = 0.0f;
	render.camera.position.x = 3.0f;
	CHECK(draw(MODEL, OBJECT, pose, palettes[1]) == 10, "the camera moved");
	CHECK(memcmp(palettes[0][7], palettes[1][7], sizeof(palettes[0][7])), "the aim follows the camera");
	/* the frame drawn between the ticks: 0.6 of a tick behind, then at the
	tick, the object moving: its springs step between them */
	render.camera.position.x = 0.0f;
	test_time = 301;
	test_behind = 0.6f;
	body(1, 0.0f, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	CHECK(draw(MODEL, OBJECT, pose, palettes[0]) == 10, "between the ticks");
	test_behind = 0.0f;
	body(2, 0.0f, moved);
	memcpy(test_object_nodes, moved, sizeof(moved));
	render.frame_index++;
	CHECK(draw(MODEL, OBJECT, moved, palettes[1]) == 10, "at the tick");
	CHECK(mod_models_globals.rig_states && mod_rig_states_count(mod_models_globals.rig_states) == 1, "one state");
	CHECK(mod_models_globals.rig_states_aged == 301.0 / TICKS_PER_SECOND &&
		fabs(mod_models_globals.rig_states_aged - (301.0 - 0.0) / 30.0) < 1e-12, "aged at the tick's time");
	teardown();
	setup();
	test_time = 301;
	test_behind = 0.6f;
	body(1, 0.0f, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	CHECK(draw(MODEL, OBJECT, pose, palettes[0]) == 10, "between the ticks");
	CHECK(fabs(mod_models_globals.rig_states_aged - (301.0 - 0.6) / 30.0) < 1e-6, "drawn 0.6 of a tick behind: %f",
		mod_models_globals.rig_states_aged * 30.0);
	teardown();
}

/* an object whose nodes are fewer than its model's (a map's): not read as
the model's pose */
static void short_object_case(void)
{
	real_matrix4x3 pose[NODES];
	real functions[4] = {0, 0, 0, 0};

	setup();
	test_time = 300;
	render.frame_index = 30;
	test_object.object.node_matrices.size = 2 * (long)sizeof(real_matrix4x3);
	body(0, 0.0f, pose);
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed");
	CHECK(test_object_reads == 0, "an object of fewer nodes not read");
	teardown();
}

/* a skinned model's draws: its palette sent, each part's joints once and
named for its draws, none for a part without a skin's... and nothing at
all for a model without one, or a draw after them */
static void stream_case(void)
{
	static unsigned char file[12 + 2 * (4 + 2 * 12)];
	static struct model_geometry_part parts[3];
	static long const counts[2] = {2, 2};
	static real_matrix4x3 pose[NODES], other[NODES];
	char const *reason;
	real functions[4] = {0, 0, 0, 0};
	int part, vertex;

	setup();
	render.frame_index = 40;
	memcpy(file, "MSKN\1\0\0\0\2\0\0\0", 12);
	for (part = 0; part < 2; part++)
	{
		unsigned char *at = file + 12 + part * (4 + 2 * 12);

		at[0] = 2;
		for (vertex = 0; vertex < 2; vertex++)
			at[4 + vertex * 12] = (unsigned char)(5 + part), at[4 + vertex * 12 + 8] = 255;
	}
	mod_skin_delete(test_model.skin);
	test_model.skin = mod_skin_new(file, sizeof(file), counts, 2, 10, &reason);
	CHECK(test_model.skin, "the skin taken");
	test_model.parts = parts, test_model.part_count = 2;
	for (part = 0; part < 3; part++)
		parts[part].vertex_buffer.hardware_format = (void *)(unsigned long)(0x1000 * (part + 1));
	mod_models_globals.models = &test_model;
	body(0, 0.0f, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	/* a model with no rig's draw: nothing */
	mod_models_rig_skinning(other);
	mod_models_rig_part(&parts[0].vertex_buffer);
	CHECK(!sent[0], "nothing for a model with no rig: %s", sent);
	/* the skinned model's draws: its palette, its parts' joints once */
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed");
	mod_models_rig_skinning(pose);
	mod_models_rig_part(&parts[0].vertex_buffer);
	mod_models_rig_part(&parts[1].vertex_buffer);
	mod_models_rig_part(&parts[0].vertex_buffer);
	mod_models_rig_part(&parts[2].vertex_buffer);
	CHECK(!strcmp(sent, "1 none 10;0 part 2;2 part 2 (no data) at 2:4096;0 part 2;2 part 2 (no data) at 2:8192;"
		"2 part 2 (no data) at 2:4096;2 none 0 (no data);"), "the palette, each part once: %s", sent);
	mod_models_rig_drawn(pose);
	/* the next model's (no rig): none; then nothing more */
	sent[0] = 0;
	mod_models_rig_skinning(other);
	mod_models_rig_part(&parts[0].vertex_buffer);
	mod_models_rig_skinning(other);
	CHECK(!strcmp(sent, "1 none 0 (no data);"), "the palette's end once: %s", sent);
	/* drawn again: the palette, its parts named, their joints not sent again */
	sent[0] = 0;
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed");
	mod_models_rig_skinning(pose);
	mod_models_rig_part(&parts[1].vertex_buffer);
	CHECK(!strcmp(sent, "1 none 10;2 part 2 (no data) at 2:8192;"), "not sent again: %s", sent);
	mod_models_rig_drawn(pose);
	/* a second instance of it (another palette) after the first's part:
	the same part named again for it */
	sent[0] = 0;
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed");
	mod_models_rig_skinning(pose);
	mod_models_rig_part(&parts[0].vertex_buffer);
	CHECK(mod_models_rig_pose(MODEL, other, NODES, OBJECT, functions) == 10, "the second posed");
	mod_models_rig_skinning(other);
	mod_models_rig_part(&parts[0].vertex_buffer);
	CHECK(!strcmp(sent, "1 none 10;2 part 2 (no data) at 2:4096;1 none 10;2 part 2 (no data) at 2:4096;"),
		"each instance's draws of the part named: %s", sent);
	/* its draw queued (the transparent geometry's): the copy's palette
	sent as it is drawn, its part named */
	{
		static real_matrix4x3 copy[NODES];

		mod_models_rig_copied(other, copy, FALSE);
		mod_models_rig_drawn(other);
		mod_models_rig_drawn(pose);
		sent[0] = 0;
		mod_models_rig_skinning(copy);
		mod_models_rig_part(&parts[1].vertex_buffer);
		CHECK(!strcmp(sent, "1 none 10;2 part 2 (no data) at 2:8192;"), "the queued copy skinned: %s", sent);
		mod_models_rig_pool_released(FALSE);
	}
	/* a record the renderer was not sent: not counted as sent (the stream
	not open), so sent as the part is next drawn */
	sent[0] = 0;
	mod_models_rig_skinning(other);
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed");
	test_sending_fails = 1;
	mod_models_rig_skinning(pose);
	test_sending_fails = 0;
	mod_models_rig_part(&parts[0].vertex_buffer);
	CHECK(!strcmp(sent, "1 none 0 (no data);1 none 10;"), "no palette, no part: %s", sent);
	sent[0] = 0;
	mod_models_rig_skinning(pose);
	test_sending_fails = 1;
	mod_models_rig_part(&parts[0].vertex_buffer);
	test_sending_fails = 0;
	mod_models_rig_part(&parts[0].vertex_buffer);
	CHECK(!strcmp(sent, "1 none 10;2 part 2 (no data) at 2:4096;2 part 2 (no data) at 2:4096;"),
		"the name not sent, sent again: %s", sent);
	mod_models_rig_drawn(pose);
	/* a rigged model without a skin: no palette at all */
	mod_skin_delete(test_model.skin);
	test_model.skin = NULL;
	mod_models_rig_skinning(other);
	sent[0] = 0;
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 0, "a rig with no skin: not posed");
	mod_models_rig_skinning(pose);
	mod_models_rig_part(&parts[1].vertex_buffer);
	CHECK(!sent[0], "a rig with no skin sends nothing: %s", sent);
	mod_models_globals.models = NULL;
	teardown();
}

/* what the renderer was sent forgotten (its stream begun again): a part's
joints sent again as it is next drawn, and its name; once; and a part the
mirror cannot hold named without a place */
static void restart_case(void)
{
	static unsigned char file[12 + 2 * (4 + 2 * 12)];
	static struct model_geometry_part parts[2];
	static long const counts[2] = {2, 2};
	static real_matrix4x3 pose[NODES];
	char const *reason;
	real functions[4] = {0, 0, 0, 0};
	int part, vertex;

	setup();
	render.frame_index = 50;
	memcpy(file, "MSKN\1\0\0\0\2\0\0\0", 12);
	for (part = 0; part < 2; part++)
	{
		unsigned char *at = file + 12 + part * (4 + 2 * 12);

		at[0] = 2;
		for (vertex = 0; vertex < 2; vertex++)
			at[4 + vertex * 12] = (unsigned char)(5 + part), at[4 + vertex * 12 + 8] = 255;
	}
	mod_skin_delete(test_model.skin);
	test_model.skin = mod_skin_new(file, sizeof(file), counts, 2, 10, &reason);
	CHECK(test_model.skin, "the skin taken");
	test_model.parts = parts, test_model.part_count = 2;
	parts[0].vertex_buffer.hardware_format = (void *)0x2000UL;
	/* (past what the mirror holds) */
	parts[1].vertex_buffer.hardware_format = (void *)0x20000UL;
	mod_models_globals.models = &test_model;
	body(0, 0.0f, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, OBJECT, functions) == 10, "posed");
	mod_models_rig_skinning(pose);
	mod_models_rig_part(&parts[0].vertex_buffer);
	mod_models_rig_part(&parts[1].vertex_buffer);
	CHECK(!strcmp(sent, "1 none 10;0 part 2;2 part 2 (no data) at 2:8192;0 part 2;2 part 2 (no data) at -1:0;"),
		"sent, one part without a place: %s", sent);
	/* the stream begun again: the part drawn has its joints and its name sent
	again, the other's as it is drawn */
	sent[0] = 0;
	test_sent_serial++;
	mod_models_rig_part(&parts[1].vertex_buffer);
	mod_models_rig_part(&parts[1].vertex_buffer);
	mod_models_rig_part(&parts[0].vertex_buffer);
	CHECK(!strcmp(sent, "0 part 2;2 part 2 (no data) at -1:0;0 part 2;2 part 2 (no data) at 2:8192;"),
		"sent again once: %s", sent);
	/* (the name of the part drawn sent again, though it is the last's) */
	sent[0] = 0;
	test_sent_serial++;
	mod_models_rig_part(&parts[0].vertex_buffer);
	CHECK(!strcmp(sent, "0 part 2;2 part 2 (no data) at 2:8192;"), "its name sent again: %s", sent);
	/* its joints not sent (the stream not open): its draws not named as
	the part's; sent as it is next drawn */
	sent[0] = 0;
	test_sent_serial++;
	test_sending_fails = 1;
	mod_models_rig_part(&parts[0].vertex_buffer);
	test_sending_fails = 0;
	mod_models_rig_part(&parts[0].vertex_buffer);
	CHECK(!strcmp(sent, "0 part 2;2 none 0 (no data);0 part 2;2 part 2 (no data) at 2:8192;"),
		"not named until its joints are sent: %s", sent);
	mod_models_rig_drawn(pose);
	mod_models_globals.models = NULL;
	teardown();
}

/* a frame's draw of the object (OBJECT, or `object`) of the pose of tick t
(moved by offset) as rasterizer_set_model_skinning sends it, its motion
kept where named, of a frame before where history; the palette sent kept
in palette (the frame before's, where sent, in previous) */
static short test_bones = 10;
static void motion_draw(long frame, long object, long t, real offset, boolean named, boolean history,
	float (*palette)[12], float (*previous)[12])
{
	static real_matrix4x3 pose[NODES];
	real functions[4] = {0, 0, 0, 0};

	render.frame_index = frame;
	body(t, offset, pose);
	memcpy(test_object_nodes, pose, sizeof(pose));
	CHECK(mod_models_rig_pose(MODEL, pose, NODES, object, functions) == test_bones, "posed");
	test_motion_nodes = named ? pose : NULL;
	test_motion_history = history;
	sent[0] = 0;
	memset(sent_previous, 0, sizeof(sent_previous));
	mod_models_rig_skinning(pose);
	memcpy(palette, sent_palette, 10 * sizeof(palette[0]));
	memcpy(previous, sent_previous, 10 * sizeof(previous[0]));
	mod_models_rig_drawn(pose);
}

/* the object's palette of the frame before, for its motion: sent where
its motion is kept with a frame before, and its palette was sent the frame
before; none for a draw whose motion is not kept (a reflection), the
first frame, a frame after a gap, a frame after one of no history (a
teleport) though kept for the next, after the game state is rewritten, an
object of no rig state (NONE); the first of a frame's draws kept, another
object's apart */
static void motion_case(void)
{
	static float now[8][MOD_RIG_BONES_MAXIMUM][12], before[MOD_RIG_BONES_MAXIMUM][12];
	static float other[MOD_RIG_BONES_MAXIMUM][12];

	setup();
	motion_draw(40, OBJECT, 0, 0.0f, TRUE, FALSE, now[0], before);
	CHECK(!strcmp(sent, "1 none 10;"), "the first frame: no frame before (%s)", sent);
	motion_draw(41, OBJECT, 1, 0.0f, TRUE, TRUE, now[1], before);
	CHECK(!strcmp(sent, "1 none 10;3 none 10;"), "the next: the frame before's (%s)", sent);
	CHECK(!memcmp(before, now[0], 10 * sizeof(before[0])), "the frame before's palette, frame 40's");
	CHECK(memcmp(now[1], now[0], 10 * sizeof(before[0])), "(which moved)");
	/* its draw in another window, of its pose: the frame before's, frame 40's */
	motion_draw(41, OBJECT, 1, 0.0f, TRUE, TRUE, now[2], before);
	CHECK(!strcmp(sent, "1 none 10;3 none 10;") && !memcmp(before, now[0], 10 * sizeof(before[0])),
		"another of the frame's draws: frame 40's still (%s)", sent);
	/* another object's draws, apart */
	motion_draw(41, (long)0xe1a60006UL, 1, 2.0f, TRUE, TRUE, other, before);
	CHECK(!strcmp(sent, "1 none 10;"), "another object's first frame: none (%s)", sent);
	/* a reflection's draw (its motion not kept): none */
	motion_draw(41, OBJECT, 1, 0.5f, FALSE, TRUE, now[3], before);
	CHECK(!strcmp(sent, "1 none 10;"), "a draw whose motion is not kept: none (%s)", sent);
	/* teleported (no history): none, but its palette kept for the next */
	motion_draw(42, OBJECT, 2, 0.0f, TRUE, FALSE, now[4], before);
	CHECK(!strcmp(sent, "1 none 10;"), "no history: none (%s)", sent);
	motion_draw(42, (long)0xe1a60006UL, 2, 2.0f, TRUE, TRUE, other, before);
	CHECK(!strcmp(sent, "1 none 10;3 none 10;"), "the other object's next frame: its own (%s)", sent);
	motion_draw(43, OBJECT, 3, 0.0f, TRUE, TRUE, now[5], before);
	CHECK(!strcmp(sent, "1 none 10;3 none 10;") && !memcmp(before, now[4], 10 * sizeof(before[0])),
		"after a teleport, the teleported frame's (%s)", sent);
	/* not drawn in frame 44: none in 45 */
	motion_draw(45, OBJECT, 5, 0.0f, TRUE, TRUE, now[6], before);
	CHECK(!strcmp(sent, "1 none 10;"), "after a gap: none (%s)", sent);
	/* the game state rewritten: none */
	mod_models_game_state_rewritten();
	motion_draw(46, OBJECT, 6, 0.0f, TRUE, TRUE, now[7], before);
	CHECK(!strcmp(sent, "1 none 10;"), "after a revert: none (%s)", sent);
	/* an object of no rig state (NONE): none */
	motion_draw(47, NONE, 7, 0.0f, TRUE, TRUE, now[7], before);
	motion_draw(48, NONE, 8, 0.0f, TRUE, TRUE, now[7], before);
	CHECK(!strcmp(sent, "1 none 10;"), "no object: none (%s)", sent);
	/* the rig read again, of other bones: none the frame after, its own
	the next */
	motion_draw(49, OBJECT, 9, 0.0f, TRUE, TRUE, now[7], before);
	{
		static char const fewer[] = "{\"version\": 1, \"bones\": [{\"name\": \"deltoid\", \"parent\": \"root\","
			" \"bind\": [1,0,0,0, 0,1,0,0.2, 0,0,1,1.4]}], \"helpers\": [{\"bone\": \"deltoid\", \"type\": \"copy_rotation\","
			" \"source\": \"upperarm\", \"fraction\": 0.5}]}";
		struct mod_rig_node nodes[NODES];
		enum mod_rig_status status;
		char error[256];
		int node;

		for (node = 0; node < NODES; node++)
			nodes[node] = test_rig_nodes[node];
		mod_rig_delete(test_model.rig);
		test_model.rig = mod_rig_new(nodes, NODES, fewer, strlen(fewer), &status, error, sizeof(error));
		CHECK(test_model.rig, "the other rig taken: %s", error);
	}
	test_bones = 6;
	motion_draw(50, OBJECT, 10, 0.0f, TRUE, TRUE, now[7], before);
	CHECK(!strcmp(sent, "1 none 6;"), "a rig of other bones: none (%s)", sent);
	motion_draw(51, OBJECT, 11, 0.0f, TRUE, TRUE, now[7], before);
	CHECK(!strcmp(sent, "1 none 6;3 none 6;"), "then its own (%s)", sent);
	test_bones = 10;
	teardown();
}

int main(int argc, char **argv)
{
	static struct
	{
		char const *name;
		void (*run)(void);
	} const cases[] = {
		{"none", none_case}, {"palette", palette_case}, {"once", once_case}, {"object_pose", object_pose_case},
		{"first_person", first_person_case}, {"keys", keys_case}, {"queued", queued_case},
		{"layout", layout_case}, {"pool", pool_case}, {"many", many_case}, {"inputs", inputs_case},
		{"short_object", short_object_case}, {"stream", stream_case}, {"restart", restart_case}, {"inverse", inverse_case},
		{"motion", motion_case}};
	char const *name = argc > 1 ? argv[1] : "";
	int index;

	for (index = 0; index < COUNT(cases); index++)
	{
		if (!strcmp(name, cases[index].name))
		{
			cases[index].run();
			return 0;
		}
	}
	return 2;
}
