/*
MOD_RIGS.C (the harness's)

A mod model's rig (port/linux/game/mod_rigs.c) over the fixture of
test_mod_rigs.py: its rules' bytes, its bones' matrices over frames, each
rule against what it should give, its springs on the game's clock, the
springs' state of many instances, the rigs it refuses, and that it repeats
itself.
*/

#include "harness.h"

#include <math.h>
#include <stdlib.h>

/* (the bytes the rig code holds allocated, counted for mod_rig_size: each
block carries its size before it) */
static size_t allocated;

union block_head { size_t size; double align; void *pointer; };

static void *counted_malloc(size_t size)
{
	union block_head *head = malloc(sizeof(*head) + size);

	if (!head)
		return NULL;
	head->size = size;
	allocated += size;
	return head + 1;
}

static void *counted_calloc(size_t count, size_t size)
{
	void *block = counted_malloc(count * size);

	if (block)
		memset(block, 0, count * size);
	return block;
}

static void counted_free(void *block)
{
	union block_head *head = block ? (union block_head *)block - 1 : NULL;

	if (!head)
		return;
	allocated -= head->size;
	free(head);
}

static void *counted_realloc(void *block, size_t size)
{
	union block_head *head = block ? (union block_head *)block - 1 : NULL;
	size_t old = head ? head->size : 0;

	head = realloc(head, sizeof(*head) + size);
	if (!head)
		return NULL;
	allocated += size - old;
	head->size = size;
	return head + 1;
}

#define malloc counted_malloc
#define calloc counted_calloc
#define realloc counted_realloc
#define free counted_free
#include "under_test.inc"
#undef malloc
#undef calloc
#undef realloc
#undef free
#include "fixture.inc"

#define FIXTURE_NODES 5
#define COUNT(array) ((int)(sizeof(array) / sizeof((array)[0])))
/* the fixture's bones: its nodes, then deltoid, forearm twist, aimer, knee
volume, pouch and looker (rotated rigs: deltoid, forearm twist, knee volume
and copier) */
#define DELTOID 5
#define FOREARM_TWIST 6
#define AIMER 7
#define KNEE_VOLUME 8
#define POUCH 9
#define TOLERANCE 1e-5

typedef float palette_t[MOD_RIG_BONES_MAXIMUM][12];

static struct mod_rig *rig_of(struct mod_rig_node const *nodes, char const *json, enum mod_rig_status *status)
{
	char error[256];
	struct mod_rig *rig = mod_rig_new(nodes, FIXTURE_NODES, json, strlen(json), status, error, sizeof(error));

	if (!rig)
		printf("refused (%d): %s\n", *status, error);
	return rig;
}

static struct mod_rig *fixture_rig(char const *json, enum mod_rig_status *status)
{
	return rig_of(fixture_nodes, json, status);
}

/* a named rig of the fixture (fixture_rig_<name>), which must be taken */
#define NAMED_RIG(name) named_rig(fixture_rig_##name##_nodes, fixture_rig_##name, #name)

static struct mod_rig *named_rig(struct mod_rig_node const *nodes, char const *json, char const *name)
{
	enum mod_rig_status status;
	struct mod_rig *rig = rig_of(nodes, json, &status);

	CHECK(rig, "the rig %s taken", name);
	return rig;
}

static void print_bytes(void const *bytes, size_t size)
{
	size_t index;

	printf("bytes ");
	for (index = 0; index < size; index++)
		printf("%02x", ((unsigned char const *)bytes)[index]);
	printf("\n");
}

static void instance_of(int frame, struct mod_rig_instance *instance)
{
	memset(instance, 0, sizeof(*instance));
	instance->key = 1;
	instance->game_seconds = fixture_frames[frame].seconds;
	instance->node_matrices = fixture_frames[frame].matrices;
	instance->node_count = FIXTURE_NODES;
	memcpy(instance->functions, fixture_frames[frame].functions, sizeof(instance->functions));
	memcpy(instance->camera, fixture_frames[frame].camera, sizeof(instance->camera));
}

/* an instance of the pose `matrices` at `seconds` */
static void instance_at(struct mod_rig_instance *instance, double seconds, float const (*matrices)[12])
{
	memset(instance, 0, sizeof(*instance));
	instance->key = 1;
	instance->game_seconds = seconds;
	instance->node_matrices = matrices;
	instance->node_count = FIXTURE_NODES;
}

static void identity(float m[12])
{
	memset(m, 0, 12 * sizeof(float));
	m[0] = m[5] = m[10] = 1.0f;
}

/* a skin matrix turning by r (rows) about centre */
static void turn_about(double const r[9], double const centre[3], float m[12])
{
	int row;

	for (row = 0; row < 3; row++)
	{
		m[row * 4 + 0] = (float)r[row * 3 + 0];
		m[row * 4 + 1] = (float)r[row * 3 + 1];
		m[row * 4 + 2] = (float)r[row * 3 + 2];
		m[row * 4 + 3] = (float)(centre[row] -
			(r[row * 3 + 0] * centre[0] + r[row * 3 + 1] * centre[1] + r[row * 3 + 2] * centre[2]));
	}
}

static void rotation_z(double angle, double r[9])
{
	double c = cos(angle), s = sin(angle);

	r[0] = c, r[1] = -s, r[2] = 0;
	r[3] = s, r[4] = c, r[5] = 0;
	r[6] = 0, r[7] = 0, r[8] = 1;
}

/* the body at frame f: walking along x, turning about z and bobbing, moved
by offset (another draw of it); every node carried rigidly */
static void body(int f, float offset, float out[FIXTURE_NODES][12])
{
	double r[9], centre[3] = {0, 0, 1};
	int node;

	rotation_z(0.04 * f, r);
	turn_about(r, centre, out[0]);
	out[0][3] += (float)(0.05 * f + offset);
	out[0][11] += (float)(0.02 * sin(f * 0.7));
	for (node = 1; node < FIXTURE_NODES; node++)
		memcpy(out[node], out[0], sizeof(out[0]));
}

static double difference(float const *a, float const *b, int count)
{
	double d = 0.0;
	int index;

	for (index = 0; index < count; index++)
	{
		double e = fabs((double)a[index] - b[index]);

		if (!(e <= d))
			d = e;
	}
	return d;
}

/* a skin matrix's difference from the expected (rows) */
static double off(float const m[12], double const expected[12])
{
	float e[12];
	int index;

	for (index = 0; index < 12; index++)
		e[index] = (float)expected[index];
	return difference(m, e, 12);
}

/* every frame's bones' world then skin matrices, into out (or printed) */
static void evaluate_frames(struct mod_rig *rig, float (*out)[2][MOD_RIG_BONES_MAXIMUM][12], int print)
{
	struct mod_rig_states *states = mod_rig_states_new();
	static palette_t palette, world;
	int frame, bones = mod_rig_bone_count(rig);

	for (frame = 0; frame < COUNT(fixture_frames); frame++)
	{
		struct mod_rig_instance instance;

		instance_of(frame, &instance);
		CHECK(mod_rig_step(rig, states, &instance, palette, world) == MOD_RIG_OK, "frame %d", frame);
		mod_rig_states_age(states, instance.game_seconds);
		if (print)
		{
			print_bytes(world, bones * sizeof(world[0]));
			print_bytes(palette, bones * sizeof(palette[0]));
		}
		if (out)
		{
			memcpy(out[frame][0], world, bones * sizeof(world[0]));
			memcpy(out[frame][1], palette, bones * sizeof(palette[0]));
		}
	}
	CHECK(mod_rig_states_count(states) == (mod_rig_spring_count(rig) ? 1 : 0), "one instance's springs kept");
	mod_rig_states_delete(states);
}

static void compile_case(void)
{
	int variant;

	for (variant = 0; variant < COUNT(fixture_variants); variant++)
	{
		enum mod_rig_status status;
		struct mod_rig *rig = fixture_rig(fixture_variants[variant], &status);
		struct mod_rig_rule const *rules;
		short count;

		CHECK(rig && status == MOD_RIG_OK, "variant %d taken", variant);
		CHECK(mod_rig_bone_count(rig) == 11 && mod_rig_node_count(rig) == FIXTURE_NODES, "11 bones, 5 of them nodes");
		rules = mod_rig_rules(rig, &count);
		print_bytes(rules, count * sizeof(*rules));
		mod_rig_delete(rig);
	}
}

static void evaluate_case(void)
{
	enum mod_rig_status status;
	struct mod_rig *rig = fixture_rig(fixture_variants[0], &status);

	CHECK(rig, "the example taken");
	CHECK(mod_rig_spring_count(rig) == 1, "one spring");
	evaluate_frames(rig, NULL, 1);
	mod_rig_delete(rig);
}

static void refused_case(void)
{
	/* (more tokens than a rig may have: a comment of 70000 numbers) */
	static char many[256 + 70000 * 2];
	enum mod_rig_status status = MOD_RIG_OK;
	int index;

	for (index = 0; index < COUNT(fixture_refused); index++)
	{
		struct mod_rig *rig;

		status = MOD_RIG_OK;
		rig = fixture_rig(fixture_refused[index], &status);
		CHECK(!rig && (int)status == fixture_refused_status[index], "rig %d: status %d, not %d", index, status,
			fixture_refused_status[index]);
	}
	strcpy(many, "{\"version\": 1, \"bones\": [], \"helpers\": [], \"comment\": [0");
	{
		char *end = many + strlen(many);

		for (index = 1; index < 70000; index++, end += 2)
			memcpy(end, ",0", 2);
		strcpy(end, "]}");
	}
	CHECK(!fixture_rig(many, &status) && status == MOD_RIG_FORMAT, "a rig of too many tokens refused");
	/* (and one of fewer taken: the comment is not what refuses it) */
	strcpy(many, "{\"version\": 1, \"bones\": [], \"helpers\": [], \"comment\": [0,0,0]}");
	{
		struct mod_rig *rig = fixture_rig(many, &status);

		CHECK(rig, "a rig of a few tokens taken");
		mod_rig_delete(rig);
	}
}

static void repeat_case(void)
{
	static float first[8][2][MOD_RIG_BONES_MAXIMUM][12], second[8][2][MOD_RIG_BONES_MAXIMUM][12];
	static palette_t palette[2];
	enum mod_rig_status status;
	struct mod_rig *rig = fixture_rig(fixture_variants[0], &status);
	struct mod_rig_states *states;
	struct mod_rig_instance instance;
	int frame, bones;

	CHECK(rig, "the example taken");
	bones = mod_rig_bone_count(rig);
	evaluate_frames(rig, first, 0);
	evaluate_frames(rig, second, 0);
	CHECK(!memcmp(first, second, sizeof(first)), "the same frames, the same bits");
	/* a paused game: the same frame twice holds the springs where they are */
	states = mod_rig_states_new();
	for (frame = 0; frame < 6; frame++)
	{
		instance_of(frame, &instance);
		CHECK(mod_rig_step(rig, states, &instance, palette[0], NULL) == MOD_RIG_OK, "frame %d", frame);
	}
	CHECK(mod_rig_step(rig, states, &instance, palette[1], NULL) == MOD_RIG_OK, "the frame again");
	CHECK(!memcmp(palette[0], palette[1], bones * sizeof(palette[0][0])), "a paused game holds still");
	/* the pose stepped, evaluated: the same bits */
	CHECK(mod_rig_evaluate(rig, states, &instance, palette[1], NULL) == MOD_RIG_OK, "evaluated");
	CHECK(!memcmp(palette[0], palette[1], bones * sizeof(palette[0][0])), "the pose stepped and evaluated agree");
	/* no state kept: the spring follows its parent */
	instance.key = 0;
	CHECK(mod_rig_step(rig, states, &instance, palette[1], NULL) == MOD_RIG_OK, "no key");
	CHECK(mod_rig_states_count(states) == 1, "no state for an instance of no key");
	mod_rig_states_delete(states);
	mod_rig_delete(rig);
}

static void nodes_case(void)
{
	static palette_t palette;
	enum mod_rig_status status;
	struct mod_rig *rig = fixture_rig(fixture_variants[0], &status);
	struct mod_rig_states *states = mod_rig_states_new();
	struct mod_rig_instance instance;

	CHECK(rig, "the example taken");
	instance_of(0, &instance);
	instance.node_count = FIXTURE_NODES - 2;
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_NODES, "a pose of too few nodes refused");
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_NODES, "and not stepped");
	instance.node_matrices = NULL;
	instance.node_count = FIXTURE_NODES;
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_NODES, "no pose refused");
	mod_rig_states_delete(states);
	mod_rig_delete(rig);
}

/* Each frame the body is stepped; in the second run two more poses of it
(moved, as a reflection's or a shadow's) are drawn too. The body's bones
are the same bits in both, and the other draws carry its springs as their
pose carries their parents. */
static void two_poses_case(void)
{
	static palette_t other_palette, alone[40], drawn[40];
	struct mod_rig *rig = NAMED_RIG(spring);
	int run, f;

	for (run = 0; run < 2; run++)
	{
		struct mod_rig_states *states = mod_rig_states_new();

		for (f = 0; f < 40; f++)
		{
			float pose[FIXTURE_NODES][12], other[FIXTURE_NODES][12];
			struct mod_rig_instance instance;
			double seconds = 10.0 + f / 30.0 + (f % 2 ? 0.4 / 30.0 : 0.0);
			float moved[12];

			body(f, 0.0f, pose);
			instance_at(&instance, seconds, (float const (*)[12])pose);
			CHECK(mod_rig_step(rig, states, &instance, NULL, NULL) == MOD_RIG_OK, "stepped");
			CHECK(mod_rig_evaluate(rig, states, &instance, run ? drawn[f] : alone[f], NULL) == MOD_RIG_OK, "drawn");
			if (run)
			{
				int other_index;

				for (other_index = 0; other_index < 2; other_index++)
				{
					body(f, other_index ? -0.3f : 0.3f, other);
					instance.node_matrices = (float const (*)[12])other;
					/* (the glue steps each draw: once a frame does it) */
					CHECK(mod_rig_step(rig, states, &instance, NULL, NULL) == MOD_RIG_OK, "stepped again");
					CHECK(mod_rig_evaluate(rig, states, &instance, other_palette, NULL) == MOD_RIG_OK, "another");
					/* the other pose's spring helper: the body's, moved with it */
					memcpy(moved, drawn[f][POUCH], sizeof(moved));
					moved[3] += other_index ? -0.3f : 0.3f;
					CHECK(difference(other_palette[POUCH], moved, 12) < TOLERANCE,
						"frame %d: the other pose carries the spring", f);
				}
			}
			mod_rig_states_age(states, seconds);
		}
		mod_rig_states_delete(states);
	}
	CHECK(!memcmp(alone, drawn, sizeof(alone)), "other poses drawn leave the body's springs as they were");
	/* (and the spring moved: the test sees it) */
	CHECK(difference(alone[39][POUCH], alone[39][0], 12) > 1e-3, "the spring swings off its parent");
	mod_rig_delete(rig);
}

/* a pose turned and moved as a whole (and its camera): every bone's skin
matrix turned and moved the same, its springs as stepped in the first */
static void carried_case(void)
{
	static palette_t first, second;
	enum mod_rig_status status;
	struct mod_rig *rig = fixture_rig(fixture_variants[0], &status);
	struct mod_rig_states *states = mod_rig_states_new();
	double g[9], centre[3] = {1.0, -2.0, 0.5};
	float carry[12];
	int frame, bone, bones;

	CHECK(rig, "the example taken");
	bones = mod_rig_bone_count(rig);
	rotation_z(1.1, g);
	turn_about(g, centre, carry);
	carry[3] += 0.25f;
	for (frame = 0; frame < COUNT(fixture_frames); frame++)
	{
		struct mod_rig_instance instance, moved;
		float matrices[FIXTURE_NODES][12];
		int node;

		instance_of(frame, &instance);
		CHECK(mod_rig_step(rig, states, &instance, first, NULL) == MOD_RIG_OK, "stepped");
		moved = instance;
		for (node = 0; node < FIXTURE_NODES; node++)
			matrix_multiply(carry, fixture_frames[frame].matrices[node], matrices[node]);
		moved.node_matrices = (float const (*)[12])matrices;
		{
			float c[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, moved_camera[12];

			c[3] = instance.camera[0], c[7] = instance.camera[1], c[11] = instance.camera[2];
			matrix_multiply(carry, c, moved_camera);
			moved.camera[0] = moved_camera[3], moved.camera[1] = moved_camera[7], moved.camera[2] = moved_camera[11];
		}
		CHECK(mod_rig_evaluate(rig, states, &moved, second, NULL) == MOD_RIG_OK, "evaluated");
		for (bone = 0; bone < bones; bone++)
		{
			float expected[12];

			matrix_multiply(carry, first[bone], expected);
			CHECK(difference(second[bone], expected, 12) < 1e-4, "frame %d, bone %d: carried as its pose (%g)", frame,
				bone, difference(second[bone], expected, 12));
		}
	}
	mod_rig_states_delete(states);
	mod_rig_delete(rig);
}

/* the spring helper of the body stepped through frames 0..count-1, then
whatever `then` does; its palette */
static struct mod_rig_states *spring_run(struct mod_rig *rig, int count, palette_t palette, double *seconds)
{
	struct mod_rig_states *states = mod_rig_states_new();
	static float pose[FIXTURE_NODES][12];
	int f;

	for (f = 0; f < count; f++)
	{
		struct mod_rig_instance instance;

		*seconds = 10.0 + f / 30.0 + 0.4 / 30.0;
		body(f, 0.0f, pose);
		instance_at(&instance, *seconds, (float const (*)[12])pose);
		CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "stepped");
		mod_rig_states_age(states, *seconds);
	}
	return states;
}

/* its parent's alone: the spring as it starts (and with no state) */
static void spring_follow(struct mod_rig *rig, struct mod_rig_instance const *instance, palette_t palette)
{
	struct mod_rig_instance none = *instance;

	none.key = 0;
	CHECK(mod_rig_evaluate(rig, NULL, &none, palette, NULL) == MOD_RIG_OK, "followed");
}

/* paused, then unpaused: the clock drawn goes back less than a tick */
static void pause_case(void)
{
	static palette_t palette, paused, follow, unpaused;
	struct mod_rig *rig = NAMED_RIG(spring);
	double seconds;
	struct mod_rig_states *states = spring_run(rig, 20, paused, &seconds);
	struct mod_rig_instance instance;
	float pose[FIXTURE_NODES][12];

	body(19, 0.0f, pose);
	/* paused: the frame again */
	instance_at(&instance, seconds, (float const (*)[12])pose);
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "paused");
	CHECK(!memcmp(palette, paused, sizeof(palette)), "paused, held");
	/* unpaused: at the tick, 0.4 of one back */
	seconds -= 0.4 / 30.0;
	instance.game_seconds = seconds;
	mod_rig_states_age(states, seconds);
	CHECK(mod_rig_states_count(states) == 1, "the unpause forgets no springs");
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "unpaused");
	CHECK(!memcmp(palette[POUCH], paused[POUCH], sizeof(palette[POUCH])), "unpaused, held where it was");
	spring_follow(rig, &instance, follow);
	CHECK(difference(palette[POUCH], follow[POUCH], 12) > 1e-3, "not started again");
	/* and on from there, a tick later, the body moved on: as if never
	paused (the hold kept the time its targets were sampled at) */
	body(20, 0.0f, pose);
	instance.game_seconds = seconds + 1.0 / 30.0;
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "on");
	CHECK(difference(palette[POUCH], follow[POUCH], 12) > 1e-3, "still swinging");
	mod_rig_states_delete(states);
	states = spring_run(rig, 20, unpaused, &seconds);
	CHECK(mod_rig_step(rig, states, &instance, unpaused, NULL) == MOD_RIG_OK, "never paused");
	CHECK(!memcmp(palette[POUCH], unpaused[POUCH], sizeof(palette[POUCH])), "on from the hold as if never paused");
	mod_rig_states_delete(states);
	mod_rig_delete(rig);
}

/* a checkpoint's revert: the clock a second back starts the springs again,
and is forgotten as the states are aged */
static void revert_case(void)
{
	static palette_t palette, follow;
	struct mod_rig *rig = NAMED_RIG(spring);
	double seconds;
	struct mod_rig_states *states = spring_run(rig, 20, palette, &seconds);
	struct mod_rig_instance instance;
	float pose[FIXTURE_NODES][12];

	body(19, 0.0f, pose);
	instance_at(&instance, seconds - 1.0, (float const (*)[12])pose);
	spring_follow(rig, &instance, follow);
	CHECK(difference(palette[POUCH], follow[POUCH], 12) > 1e-3, "swinging before the revert");
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "reverted");
	CHECK(!memcmp(palette[POUCH], follow[POUCH], sizeof(follow[POUCH])), "started again where its parent has it");
	mod_rig_states_delete(states);
	/* aged at the earlier time: forgotten */
	states = spring_run(rig, 20, palette, &seconds);
	mod_rig_states_age(states, seconds - 1.0);
	CHECK(mod_rig_states_count(states) == 0, "a revert's age forgets them");
	mod_rig_states_delete(states);
	/* a step back of more than the hold, less than a second */
	states = spring_run(rig, 20, palette, &seconds);
	instance.game_seconds = seconds - 2.0 * MOD_RIG_SPRING_HOLD;
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "back two ticks");
	CHECK(!memcmp(palette[POUCH], follow[POUCH], sizeof(follow[POUCH])), "more than the hold back starts again");
	mod_rig_states_delete(states);
	mod_rig_delete(rig);
}

/* a gap of more steps than a frame may take: only the last
MOD_RIG_SPRING_STEPS_MAXIMUM are taken, so two gaps of the same pose either
side end the same */
static void gap_case(void)
{
	static palette_t after[2];
	struct mod_rig *rig = NAMED_RIG(spring);
	int run;

	for (run = 0; run < 2; run++)
	{
		double seconds;
		struct mod_rig_states *states = spring_run(rig, 20, after[run], &seconds);
		struct mod_rig_instance instance;
		float pose[FIXTURE_NODES][12];

		body(19, 0.0f, pose);
		/* (36 and 48 steps on, under MOD_RIG_STATE_FORGET_SECONDS) */
		instance_at(&instance, seconds + (run ? 0.4 : 0.3), (float const (*)[12])pose);
		CHECK(mod_rig_step(rig, states, &instance, after[run], NULL) == MOD_RIG_OK, "after the gap");
		mod_rig_states_delete(states);
	}
	CHECK(difference(after[0][POUCH], after[1][POUCH], 12) < 1e-6, "a gap's steps are capped (%g)",
		difference(after[0][POUCH], after[1][POUCH], 12));
	mod_rig_delete(rig);
}

/* a target's jump (a teleport) starts the spring again where it is */
static void jump_case(void)
{
	static palette_t palette, follow;
	struct mod_rig *rig = NAMED_RIG(spring);
	double seconds;
	struct mod_rig_states *states = spring_run(rig, 20, palette, &seconds);
	struct mod_rig_instance instance;
	float pose[FIXTURE_NODES][12];

	body(20, 5.0f, pose);
	instance_at(&instance, seconds + 1.0 / 30.0, (float const (*)[12])pose);
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "jumped");
	spring_follow(rig, &instance, follow);
	CHECK(!memcmp(palette[POUCH], follow[POUCH], sizeof(follow[POUCH])), "started again where it jumped to");
	CHECK(mod_rig_evaluate(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "drawn");
	CHECK(!memcmp(palette[POUCH], follow[POUCH], sizeof(follow[POUCH])), "and drawn so, no turn of before kept");
	/* a step of under MOD_RIG_SPRING_JUMP does not */
	mod_rig_states_delete(states);
	states = spring_run(rig, 20, palette, &seconds);
	body(20, 1.0f, pose);
	instance.game_seconds = seconds + 1.0 / 30.0;
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "stepped");
	spring_follow(rig, &instance, follow);
	CHECK(difference(palette[POUCH], follow[POUCH], 12) > 1e-3, "a smaller step swings it");
	mod_rig_states_delete(states);
	mod_rig_delete(rig);
}

/* an instance not drawn for MOD_RIG_STATE_FORGET_SECONDS is forgotten (by
age), or started again (drawn again before an age) */
static void forget_case(void)
{
	static palette_t palette, follow;
	struct mod_rig *rig = NAMED_RIG(spring);
	double seconds;
	struct mod_rig_states *states = spring_run(rig, 20, palette, &seconds);
	struct mod_rig_instance instance;
	float pose[FIXTURE_NODES][12];

	mod_rig_states_age(states, seconds + 0.4);
	CHECK(mod_rig_states_count(states) == 1, "kept 0.4 s");
	mod_rig_states_age(states, seconds + 0.6);
	CHECK(mod_rig_states_count(states) == 0, "forgotten after 0.6 s");
	mod_rig_states_delete(states);
	states = spring_run(rig, 20, palette, &seconds);
	body(19, 0.0f, pose);
	instance_at(&instance, seconds + 0.6, (float const (*)[12])pose);
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "drawn again");
	spring_follow(rig, &instance, follow);
	CHECK(!memcmp(palette[POUCH], follow[POUCH], sizeof(follow[POUCH])), "started again after 0.6 s");
	mod_rig_states_delete(states);
	mod_rig_delete(rig);
}

static void bind_pose(float matrices[FIXTURE_NODES][12])
{
	int node;

	for (node = 0; node < FIXTURE_NODES; node++)
		identity(matrices[node]);
}

/* a helper's expected skin matrix: turned by r about centre, then moved */
static void expected_turn(double const r[9], double const centre[3], double const move[3], double out[12])
{
	float m[12];
	int index;

	turn_about(r, centre, m);
	for (index = 0; index < 12; index++)
		out[index] = m[index];
	out[3] += move[0], out[7] += move[1], out[11] += move[2];
}

/* driven by a function, a bone's angle and two bones' distance: at half
their range, half their translation and rotation */
static void driven_case(void)
{
	static palette_t palette;
	float pose[FIXTURE_NODES][12];
	struct mod_rig_instance instance;
	double none[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, r[9], expected[12];
	double knee[3] = {0.3, 0.2, 1.4}, hand[3] = {0.58, 0.2, 1.4};
	double up[3] = {0, 0, 0.05}, along[3] = {0.05, 0, 0}, still[3] = {0, 0, 0};
	struct mod_rig *rig = NAMED_RIG(driven_function);

	bind_pose(pose);
	instance_at(&instance, 10.0, (float const (*)[12])pose);
	instance.functions[0] = 0.5f;
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "function");
	expected_turn(none, knee, up, expected);
	CHECK(off(palette[KNEE_VOLUME], expected) < TOLERANCE, "driven by a function: half its translation");
	instance.functions[0] = 0.0f;
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "function");
	expected_turn(none, knee, still, expected);
	CHECK(off(palette[KNEE_VOLUME], expected) < TOLERANCE, "driven by a function at 0: none");
	mod_rig_delete(rig);

	rig = NAMED_RIG(driven_angle);
	{
		/* the hand turned 45 degrees about its x */
		double c = cos(PI / 4.0), s = sin(PI / 4.0);
		double rx[9] = {1, 0, 0, 0, 0, 0, 0, 0, 0};

		rx[4] = c, rx[5] = -s, rx[7] = s, rx[8] = c;
		turn_about(rx, hand, pose[3]);
	}
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "angle");
	rotation_z(PI / 4.0, r);
	expected_turn(r, knee, still, expected);
	CHECK(off(palette[KNEE_VOLUME], expected) < TOLERANCE, "driven by an angle: half its rotation (%g)",
		off(palette[KNEE_VOLUME], expected));
	mod_rig_delete(rig);

	rig = NAMED_RIG(driven_distance);
	bind_pose(pose);
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "distance");
	expected_turn(none, knee, along, expected);
	CHECK(off(palette[KNEE_VOLUME], expected) < TOLERANCE, "driven by a distance: half its translation");
	mod_rig_delete(rig);
}

/* rules relative to turned binds: at the bind pose nothing turns; a turn
in the parent's space is copied in it */
static void rotated_case(void)
{
	static palette_t palette;
	float pose[FIXTURE_NODES][12];
	struct mod_rig_instance instance;
	struct mod_rig *rig = NAMED_RIG(rotated);
	double none[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, r[9], expected[12];
	double shoulder[3] = {0, 0.2, 1.4}, deltoid[3] = {0, 0.2, 1.45}, still[3] = {0, 0, 0};
	int bone, node;

	bind_pose(pose);
	instance_at(&instance, 10.0, (float const (*)[12])pose);
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "the bind pose");
	for (bone = 0; bone < mod_rig_bone_count(rig); bone++)
	{
		expected_turn(none, still, still, expected);
		CHECK(off(palette[bone], expected) < TOLERANCE, "bone %d unturned at the bind pose (%g)", bone,
			off(palette[bone], expected));
	}
	mod_rig_delete(rig);

	rig = NAMED_RIG(space_parent);
	/* the arm turned about the root's z (the upper arm's bind is turned
	about x: in its own frame, about its y) */
	rotation_z(0.3, r);
	for (node = 1; node < 4; node++)
		turn_about(r, shoulder, pose[node]);
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "turned");
	expected_turn(r, deltoid, still, expected);
	CHECK(off(palette[DELTOID], expected) < TOLERANCE, "copied about the parent's z (%g)",
		off(palette[DELTOID], expected));
	mod_rig_delete(rig);
}

/* a left-hander's mirrored pose (its nodes' matrices of x negated, the
camera's too): every bone mirrored the same */
static void mirror_case(void)
{
	static palette_t first, second;
	enum mod_rig_status status;
	struct mod_rig *rig = fixture_rig(fixture_variants[0], &status);
	struct mod_rig_states *states[2];
	int frame, bone, bones;

	CHECK(rig, "the example taken");
	bones = mod_rig_bone_count(rig);
	states[0] = mod_rig_states_new();
	states[1] = mod_rig_states_new();
	for (frame = 0; frame < COUNT(fixture_frames); frame++)
	{
		struct mod_rig_instance instance, mirrored;
		float matrices[FIXTURE_NODES][12];
		int node, column;

		instance_of(frame, &instance);
		mirrored = instance;
		for (node = 0; node < FIXTURE_NODES; node++)
		{
			memcpy(matrices[node], fixture_frames[frame].matrices[node], sizeof(matrices[node]));
			for (column = 0; column < 4; column++)
				matrices[node][column] = -matrices[node][column];
		}
		mirrored.node_matrices = (float const (*)[12])matrices;
		mirrored.camera[0] = -instance.camera[0];
		CHECK(mod_rig_step(rig, states[0], &instance, first, NULL) == MOD_RIG_OK, "stepped");
		CHECK(mod_rig_step(rig, states[1], &mirrored, second, NULL) == MOD_RIG_OK, "mirrored");
		for (bone = 0; bone < bones; bone++)
		{
			for (column = 0; column < 4; column++)
				first[bone][column] = -first[bone][column];
			CHECK(difference(second[bone], first[bone], 12) < 1e-4, "frame %d, bone %d: mirrored (%g)", frame, bone,
				difference(second[bone], first[bone], 12));
		}
	}
	mod_rig_states_delete(states[0]);
	mod_rig_states_delete(states[1]);
	mod_rig_delete(rig);
}

/* many instances' springs: those not drawn forgotten, those of a model
forgotten, and every other one still found (not made again) */
static void states_case(void)
{
	static palette_t palette, follow;
	struct mod_rig *rig = NAMED_RIG(spring);
	struct mod_rig_states *states = mod_rig_states_new();
	struct mod_rig_instance instance;
	float pose[FIXTURE_NODES][12];
	int index, count = 47, pass;

	body(3, 0.0f, pose);
	instance_at(&instance, 10.0, (float const (*)[12])pose);
	spring_follow(rig, &instance, follow);
	/* two models' (low 7 and 9) of the objects 1..47, all drawn at first,
	the odd objects drawn on */
	for (pass = 0; pass < 2; pass++)
	{
		for (index = 1; index <= count; index++)
		{
			if (pass && !(index & 1))
				continue;
			instance.key = ((unsigned long long)index << 32) | (index % 3 ? 7 : 9);
			instance.game_seconds = pass ? 10.3 : 10.0;
			CHECK(mod_rig_step(rig, states, &instance, NULL, NULL) == MOD_RIG_OK, "stepped");
		}
	}
	CHECK(mod_rig_states_count(states) == count, "%d instances", count);
	mod_rig_states_age(states, 10.6);
	CHECK(mod_rig_states_count(states) == (count + 1) / 2, "the even ones forgotten: %ld left",
		mod_rig_states_count(states));
	for (index = 1; index <= count; index += 2)
	{
		instance.key = ((unsigned long long)index << 32) | (index % 3 ? 7 : 9);
		CHECK(mod_rig_evaluate(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "evaluated");
		CHECK(difference(palette[POUCH], follow[POUCH], 12) > 1e-4, "object %d's springs found", index);
	}
	mod_rig_states_forget(states, 9);
	for (index = 1; index <= count; index += 2)
	{
		instance.key = ((unsigned long long)index << 32) | (index % 3 ? 7 : 9);
		CHECK(mod_rig_evaluate(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "evaluated");
		CHECK((difference(palette[POUCH], follow[POUCH], 12) > 1e-4) == (index % 3 != 0),
			"object %d's springs %s", index, index % 3 ? "found" : "forgotten with their model");
	}
	/* the state of a rig of another count of springs (a model's reloaded)
	not read: its springs follow their parents */
	{
		struct mod_rig *other = NAMED_RIG(two_springs);
		static palette_t other_follow;

		instance.key = (1ULL << 32) | 7;
		spring_follow(other, &instance, other_follow);
		CHECK(mod_rig_evaluate(other, states, &instance, palette, NULL) == MOD_RIG_OK, "another rig");
		CHECK(!memcmp(palette, other_follow, mod_rig_bone_count(other) * sizeof(palette[0])),
			"another rig's state not read");
		/* stepped by it: its springs start again where their parents carry them */
		instance.game_seconds = 10.32;
		CHECK(mod_rig_step(other, states, &instance, palette, NULL) == MOD_RIG_OK, "stepped by another rig");
		CHECK(!memcmp(palette, other_follow, mod_rig_bone_count(other) * sizeof(palette[0])),
			"another rig's springs started again");
		mod_rig_delete(other);
	}
	/* drawn on: none made again */
	for (index = 1; index <= count; index += 2)
	{
		instance.key = ((unsigned long long)index << 32) | (index % 3 ? 7 : 9);
		instance.game_seconds = 10.65;
		CHECK(mod_rig_step(rig, states, &instance, NULL, NULL) == MOD_RIG_OK, "stepped");
	}
	CHECK(mod_rig_states_count(states) == (count + 1) / 2, "each found again: %ld", mod_rig_states_count(states));
	mod_rig_states_delete(states);
	mod_rig_delete(rig);
}

/* an aim straight away from its target turns half a turn to it */
static void opposite_case(void)
{
	static palette_t palette, world;
	float pose[FIXTURE_NODES][12];
	struct mod_rig_instance instance;
	struct mod_rig *rig = NAMED_RIG(opposite);

	bind_pose(pose);
	instance_at(&instance, 10.0, (float const (*)[12])pose);
	instance.camera[0] = 0.0f, instance.camera[1] = -2.0f, instance.camera[2] = 1.5f;
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, world) == MOD_RIG_OK, "evaluated");
	CHECK(fabs(world[AIMER][1]) < TOLERANCE && fabs(world[AIMER][5] + 1.0) < TOLERANCE &&
		fabs(world[AIMER][9]) < TOLERANCE,
		"its y towards the target behind it: (%g %g %g)", world[AIMER][1], world[AIMER][5], world[AIMER][9]);
	mod_rig_delete(rig);
}

/* a copy of two Euler angles of a rotation at a right angle's pitch
(gimbal lock: x and z the same axis) */
static void gimbal_case(void)
{
	static palette_t palette;
	float pose[FIXTURE_NODES][12];
	struct mod_rig_instance instance;
	struct mod_rig *rig = NAMED_RIG(gimbal);
	double shoulder[3] = {0, 0.2, 1.4}, deltoid[3] = {0, 0.2, 1.4}, still[3] = {0, 0, 0}, expected[12];
	/* Ry(90) Rx(30), exactly as floats have it */
	double r[9] = {0, 0.5, 0, 0, 0, 0, -1, 0, 0};
	int node;

	r[2] = cos(PI / 6.0), r[4] = cos(PI / 6.0), r[5] = -0.5;
	bind_pose(pose);
	for (node = 1; node < 4; node++)
		turn_about(r, shoulder, pose[node]);
	instance_at(&instance, 10.0, (float const (*)[12])pose);
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "evaluated");
	expected_turn(r, deltoid, still, expected);
	CHECK(off(palette[DELTOID], expected) < TOLERANCE, "copied whole: its z angle is none (%g)",
		off(palette[DELTOID], expected));
	/* a source of no size (a node scaled away): no rotation to copy */
	for (node = 1; node < 4; node++)
	{
		int row;

		for (row = 0; row < 3; row++)
			pose[node][row * 4] = pose[node][row * 4 + 1] = pose[node][row * 4 + 2] = 0.0f;
	}
	mod_rig_delete(rig);
	rig = NAMED_RIG(copy_all);
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "evaluated");
	{
		double none[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

		expected_turn(none, deltoid, still, expected);
		CHECK(off(palette[DELTOID], expected) < TOLERANCE, "a source of no size: none copied");
	}
	mod_rig_delete(rig);
}

/* a capped gap: the target's velocity across the gap's left out (the
first step kept takes none), as a reference of the steps works it out (the
body moved 1 along x across 0.4 s, no gravity: the tip moves along x
alone) */
static void gap_velocity_case(void)
{
	static palette_t palette;
	struct mod_rig *rig = NAMED_RIG(spring_still);
	struct mod_rig_states *states = mod_rig_states_new();
	struct mod_rig_instance instance;
	float pose[FIXTURE_NODES][12];
	double t0 = 0.0, t1, h = MOD_RIG_SPRING_STEP, p, v, target_last, step_target, position[3], velocity[3];
	double k = 120.0, c = 9.0, tip = 0.1 + 0.08;
	long long step, from, to;
	int f, node;

	for (f = 0; f < 30; f++)
	{
		t0 = 10.0 + f / 30.0 + 0.4 / 30.0;
		for (node = 0; node < FIXTURE_NODES; node++)
			identity(pose[node]);
		instance_at(&instance, t0, (float const (*)[12])pose);
		CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "stepped");
	}
	CHECK(mod_rig_states_spring(states, 1, 0, position, velocity) && velocity[0] == 0.0 && fabs(position[0] - tip) < 1e-6,
		"at rest at its tip: %.17g %.17g", position[0], velocity[0]);
	tip = position[0];
	t1 = t0 + 0.4;
	for (node = 0; node < FIXTURE_NODES; node++)
		pose[node][3] = 1.0f;
	instance_at(&instance, t1, (float const (*)[12])pose);
	CHECK(mod_rig_step(rig, states, &instance, palette, NULL) == MOD_RIG_OK, "after the gap");
	CHECK(mod_rig_states_spring(states, 1, 0, position, velocity), "its spring");
	/* the reference */
	p = tip, v = 0.0, target_last = tip, step_target = tip;
	to = (long long)floor(t1 / h + 1e-6);
	from = to - MOD_RIG_SPRING_STEPS_MAXIMUM;
	for (step = from + 1; step <= to; step++)
	{
		double s = (step * h - t0) / (t1 - t0);
		double target, a;

		s = s < 0.0 ? 0.0 : s > 1.0 ? 1.0 : s;
		target = target_last + ((tip + 1.0) - target_last) * s;
		if (step == from + 1)
			step_target = target;
		a = -k * (p - target) - c * (v - (target - step_target) / h);
		step_target = target;
		v += h * a;
		p += h * v;
	}
	CHECK(fabs(position[0] - p) < 1e-6 && fabs(velocity[0] - v) < 1e-4, "as the reference: %.12g %.12g, not %.12g %.12g",
		position[0], velocity[0], p, v);
	CHECK(velocity[1] == 0.0 && velocity[2] == 0.0, "along x alone");
	mod_rig_states_delete(states);
	mod_rig_delete(rig);
}

/* a driven helper's smoothstep curve and its scale part of the way; an aim
a fraction of the way; a source of other scales along its axes read for its
rotation alone */
static void curves_case(void)
{
	static palette_t palette;
	float pose[FIXTURE_NODES][12];
	struct mod_rig_instance instance;
	double none[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, r[9], expected[12];
	double knee[3] = {0.3, 0.2, 1.4}, aimer[3] = {0, 0, 1.5}, shoulder[3] = {0, 0.2, 1.4};
	double up[3] = {0, 0, 0.1 * 0.15625}, still[3] = {0, 0, 0};
	struct mod_rig *rig = NAMED_RIG(driven_smooth);
	int node;

	bind_pose(pose);
	instance_at(&instance, 10.0, (float const (*)[12])pose);
	instance.functions[0] = 0.25f;
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "smoothstep");
	expected_turn(none, knee, up, expected);
	CHECK(off(palette[KNEE_VOLUME], expected) < TOLERANCE, "a quarter along a smoothstep: 0.15625 of it");
	mod_rig_delete(rig);

	rig = NAMED_RIG(driven_scale);
	instance.functions[0] = 0.5f;
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "scale");
	{
		double s[12] = {1.5, 0, 0, 0, 0, 1.5, 0, 0, 0, 0, 1, 0};

		s[3] = 0.3 - 1.5 * 0.3;
		s[7] = 0.2 - 1.5 * 0.2;
		CHECK(off(palette[KNEE_VOLUME], s) < TOLERANCE, "half way to a scale of 2 along x and y: 1.5");
	}
	mod_rig_delete(rig);

	rig = NAMED_RIG(aim_half);
	instance.camera[0] = 2.0f, instance.camera[1] = 0.0f, instance.camera[2] = 1.5f;
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "aim");
	rotation_z(-PI / 4.0, r);
	expected_turn(r, aimer, still, expected);
	CHECK(off(palette[AIMER], expected) < TOLERANCE, "half way to its target: 45 degrees (%g)",
		off(palette[AIMER], expected));
	mod_rig_delete(rig);

	rig = NAMED_RIG(copy_all);
	{
		/* the arm turned 40 degrees about x, and scaled 1.08 along y and z
		(as a driven helper's scale may be) */
		double c = cos(40.0 * PI / 180.0), sn = sin(40.0 * PI / 180.0);
		double rx[9] = {1, 0, 0, 0, 0, 0, 0, 0, 0}, scaled[9];
		int row;

		rx[4] = c, rx[5] = -sn, rx[7] = sn, rx[8] = c;
		for (row = 0; row < 3; row++)
		{
			scaled[row * 3 + 0] = rx[row * 3 + 0];
			scaled[row * 3 + 1] = rx[row * 3 + 1] * 1.08;
			scaled[row * 3 + 2] = rx[row * 3 + 2] * 1.08;
		}
		bind_pose(pose);
		for (node = 1; node < 4; node++)
			turn_about(scaled, shoulder, pose[node]);
		CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "scaled source");
		expected_turn(rx, shoulder, still, expected);
		CHECK(off(palette[DELTOID], expected) < TOLERANCE, "40 degrees read, whatever its scale (%g)",
			off(palette[DELTOID], expected));
	}
	mod_rig_delete(rig);
}

/* past a right angle the other way: the hand turned -150 degrees about its
x (a rotation whose quaternion comes out with w negative) */
static void wide_case(void)
{
	static palette_t palette;
	float pose[FIXTURE_NODES][12];
	struct mod_rig_instance instance;
	double angle = -150.0 * PI / 180.0, rx[9] = {1, 0, 0, 0, 0, 0, 0, 0, 0}, half[9] = {1, 0, 0, 0, 0, 0, 0, 0, 0};
	double r[9], expected[12], hand[3] = {0.58, 0.2, 1.4}, twist[3] = {0.44, 0.2, 1.4}, knee[3] = {0.3, 0.2, 1.4};
	double still[3] = {0, 0, 0};
	struct mod_rig *rig = NAMED_RIG(twist_wide);

	rx[4] = cos(angle), rx[5] = -sin(angle), rx[7] = sin(angle), rx[8] = cos(angle);
	half[4] = cos(angle / 2.0), half[5] = -sin(angle / 2.0), half[7] = sin(angle / 2.0), half[8] = cos(angle / 2.0);
	bind_pose(pose);
	turn_about(rx, hand, pose[3]);
	instance_at(&instance, 10.0, (float const (*)[12])pose);
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "twist");
	expected_turn(half, twist, still, expected);
	CHECK(off(palette[FOREARM_TWIST], expected) < TOLERANCE, "twisted half of -150 degrees (%g)",
		off(palette[FOREARM_TWIST], expected));
	mod_rig_delete(rig);

	/* -150 in -180 to 180: a twelfth of the way, a twelfth of 90 about z */
	rig = NAMED_RIG(driven_wide);
	CHECK(mod_rig_evaluate(rig, NULL, &instance, palette, NULL) == MOD_RIG_OK, "angle");
	rotation_z(PI / 2.0 / 12.0, r);
	expected_turn(r, knee, still, expected);
	CHECK(off(palette[KNEE_VOLUME], expected) < TOLERANCE, "driven by -150 degrees (%g)",
		off(palette[KNEE_VOLUME], expected));
	mod_rig_delete(rig);
}

/* a rig of 65 bones (past the stack's): its size what it holds; and each
tick's time in its own step */
static void sizes_case(void)
{
	static char json[16384];
	char *end = json;
	enum mod_rig_status status;
	struct mod_rig *rig;
	size_t before;
	int helper, tick, steps = (int)(1.0 / 30.0 / MOD_RIG_SPRING_STEP + 0.5);

	end += sprintf(end, "{\"version\": 1, \"helpers\": [], \"bones\": [");
	for (helper = 0; helper < 60; helper++)
		end += sprintf(end, "%s{\"name\": \"h%d\", \"parent\": \"root\", "
			"\"bind\": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, %d]}", helper ? ", " : "", helper, helper);
	strcpy(end, "]}");
	before = allocated;
	rig = fixture_rig(json, &status);
	CHECK(rig && mod_rig_bone_count(rig) == 65, "a rig of 65 bones taken");
	CHECK(mod_rig_size(rig) == allocated - before, "its size %lu, not the %lu it holds",
		(unsigned long)mod_rig_size(rig), (unsigned long)(allocated - before));
	mod_rig_delete(rig);
	CHECK(allocated == before, "all given back");
	/* (a tick's time summed as the game sums it, or as a fraction) */
	for (tick = 0; tick < 200000; tick++)
	{
		double summed = 10.0 + tick / 30.0, fraction = (300.0 + tick) / 30.0;

		CHECK(step_of(tick / 30.0) == (long long)tick * steps, "tick %d: step %lld", tick, step_of(tick / 30.0));
		CHECK(step_of(summed) == 1200LL + (long long)tick * steps, "tick %d summed: step %lld", tick, step_of(summed));
		CHECK(step_of(fraction) == 1200LL + (long long)tick * steps, "tick %d: step %lld", tick, step_of(fraction));
	}
}

int main(int argc, char **argv)
{
	static struct
	{
		char const *name;
		void (*run)(void);
	} const cases[] = {
		{"compile", compile_case}, {"evaluate", evaluate_case}, {"refused", refused_case}, {"repeat", repeat_case},
		{"nodes", nodes_case}, {"two_poses", two_poses_case}, {"carried", carried_case}, {"pause", pause_case},
		{"revert", revert_case}, {"gap", gap_case}, {"jump", jump_case}, {"forget", forget_case},
		{"driven", driven_case}, {"rotated", rotated_case}, {"mirror", mirror_case}, {"states", states_case},
		{"opposite", opposite_case}, {"gimbal", gimbal_case}, {"gap_velocity", gap_velocity_case},
		{"curves", curves_case}, {"wide", wide_case}, {"sizes", sizes_case}};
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
