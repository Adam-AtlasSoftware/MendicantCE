/*
MOD_RIGS.H

A mod's model rig (mod_rigs.c; docs/mods.md, Rigs, from the next PR,
mod-model-rigs): helper bones a mod's model may be skinned to beside the
model's own nodes, each worked out for every draw from the nodes as it
poses them, by the rules of <model>.rig.json. The game never sees a
helper: its nodes, markers, animations and collision stay the map's, and
nothing here reads or writes anything the game simulates.

Matrices are 3x4, rows of (x, y, z, translation), as the vertex shader's
node constants are (rasterizer_xbox.c's node_matrix_constants): a node's
skin matrix maps a point of the model's bind pose to the world, its bind
matrix maps the node's own frame to the model's, so its world matrix (its
frame in the world) is its skin matrix times its bind matrix.

This file and mod_rigs.c use the C library alone (and jsmn), so that the
asset-free tests build them as they are (tools/harness/tests/mod_rigs.c).
*/

#ifndef __MOD_RIGS_H
#define __MOD_RIGS_H
#pragma once

#include <stddef.h>

/* ---------- constants */

/* the bones of a rig: the model's nodes (MAXIMUM_NODES_PER_MODEL) and its
helpers */
#define MOD_RIG_NODES_MAXIMUM 64
#define MOD_RIG_BONES_MAXIMUM 1024
#define MOD_RIG_NAME_LENGTH 31
/* the largest .rig.json read */
#define MOD_RIG_FILE_MAXIMUM_SIZE (1024UL * 1024UL)

/* springs step on the game's clock, a tick four steps, at most this many
steps a frame: 8 ticks, the game at 4 times its speed drawn at 15 frames a
second (a longer gap moves the clock on without them, as a hitch does) */
#define MOD_RIG_SPRING_STEP (1.0 / 120.0)
#define MOD_RIG_SPRING_STEPS_MAXIMUM 32
/* a frame drawn less than a tick before the last a spring stepped to (the
clock drawn between ticks as a pause or the interpolation's change starts
it again) holds the springs where they are; one further back (a
checkpoint's revert, a film's seek) starts them again */
#define MOD_RIG_SPRING_HOLD (1.0 / 30.0)
/* an instance's springs are forgotten when it is not drawn for this long
(seconds of game time) */
#define MOD_RIG_STATE_FORGET_SECONDS 0.5
/* a spring whose target jumps further than this between two frames (world
units) starts again where its target is */
#define MOD_RIG_SPRING_JUMP 2.0f
/* a spring's gravity is a fraction of the game's (9.81 m/s^2 in world units:
3.048 m a world unit) */
#define MOD_RIG_GRAVITY 3.2185f

enum mod_rig_bone_flags
{
	MOD_RIG_BONE_NODE = 1,
	MOD_RIG_BONE_HELPER = 2
};

enum mod_rig_rule_type
{
	MOD_RIG_FOLLOW, /* carried by its parent (a helper with no rule) */
	MOD_RIG_COPY_ROTATION,
	MOD_RIG_TWIST,
	MOD_RIG_AIM,
	MOD_RIG_LOOK_AT,
	MOD_RIG_DRIVEN,
	MOD_RIG_SPRING,
	NUMBER_OF_MOD_RIG_RULE_TYPES
};

enum
{
	/* copy_rotation's space: the source's own bind frame, or its parent's */
	MOD_RIG_SPACE_LOCAL = 0,
	MOD_RIG_SPACE_PARENT = 1
};

enum
{
	MOD_RIG_DRIVER_ANGLE = 0, /* the source's rotation about an axis, radians */
	MOD_RIG_DRIVER_FUNCTION = 1, /* the object's function A-D, 0 to 1 */
	MOD_RIG_DRIVER_DISTANCE = 2 /* from the source to the target, world units */
};

enum
{
	MOD_RIG_CURVE_LINEAR = 0,
	MOD_RIG_CURVE_SMOOTHSTEP = 1
};

/* an aim's or look_at's target: the camera, not a bone */
#define MOD_RIG_TARGET_CAMERA (-2)
/* a rule's function: none */
#define MOD_RIG_NO_FUNCTION 0xff

enum mod_rig_status
{
	MOD_RIG_OK,
	MOD_RIG_FORMAT, /* the file, a rule's fields, a cycle */
	MOD_RIG_SKELETON, /* the bones: their count, parents or binds */
	MOD_RIG_UNKNOWN_BONE, /* a name no node or helper has */
	MOD_RIG_NODES /* fewer nodes posed than the rig has */
};

/* ---------- structures */

/* a bone: bones 0 to node_count - 1 are the model's nodes, in its order;
the helpers follow, each after its parent */
struct mod_rig_bone
{
	unsigned int name_hash; /* mod_rig_name_hash */
	short parent; /* -1 the root, else an earlier bone */
	unsigned short flags; /* mod_rig_bone_flags */
	short node; /* the model's node, -1 for a helper */
	unsigned short unused;
	float bind[12];
	float inverse_bind[12];
	/* its name, lower case */
	char name[MOD_RIG_NAME_LENGTH + 1];
};

/* a helper's rule (84 bytes) */
struct mod_rig_rule
{
	unsigned short bone;
	unsigned char type; /* mod_rig_rule_type */
	unsigned char flags; /* unused, 0 */
	short source; /* copy_rotation, twist: whose rotation; driven: the driver's bone; else -1 */
	short target; /* twist: the child; aim, look_at: a bone or MOD_RIG_TARGET_CAMERA; driven: distance's other bone */
	unsigned char axis; /* 0 x, 1 y, 2 z: twist's (the child's), aim's pointing axis, driven angle's, spring's */
	unsigned char axes; /* copy_rotation: bit 0 x, 1 y, 2 z; look_at: its up axis; twist: the helper's own axis */
	unsigned char space; /* copy_rotation: MOD_RIG_SPACE_* */
	unsigned char curve; /* driven: MOD_RIG_CURVE_* */
	unsigned char driver; /* driven: MOD_RIG_DRIVER_* */
	unsigned char function; /* driven by a function, a spring's drive: 0-3 (A-D), else MOD_RIG_NO_FUNCTION */
	unsigned short unused;
	float fraction; /* copy_rotation, twist, aim, look_at: 0 to 1 */
	/* driven: range[2], translate[3], rotate[3] (radians, x then y then z),
	scale[3], at the range's end (the curve's 1)
	spring: stiffness (1/s^2), damping (1/s), gravity (a fraction of
	MOD_RIG_GRAVITY), limit (radians, 0 none), length (world units, the tip's
	distance along axis), drive[3] (radians, times the function)
	aim, look_at: limit (radians, 0 none) */
	float values[16];
};

/* a node of the model the rig is for, as the game has it */
struct mod_rig_node
{
	char const *name;
	short parent; /* -1 the root */
	float bind[12]; /* its frame in the model's bind pose */
};

/* what a rig is posed by, each draw */
struct mod_rig_instance
{
	/* its springs' state (the object and its model); 0 keeps none */
	unsigned long long key;
	/* the game's clock: its ticks over 30 and the interpolation's fraction */
	double game_seconds;
	/* the model's nodes' skin matrices */
	float const (*node_matrices)[12];
	short node_count;
	float functions[4]; /* the object's function values A-D */
	float camera[3]; /* the camera's position, for aims at it */
};

struct mod_rig;
struct mod_rig_states;

/* ---------- prototypes/MOD_RIGS.C */

/* FNV-1a over a name's bytes, ASCII letters in lower case */
unsigned int mod_rig_name_hash(char const *name, size_t length);

/* the rig of a model of nodes `nodes` from its .rig.json (`length` bytes),
or NULL with *status and a message in `error` */
struct mod_rig *mod_rig_new(struct mod_rig_node const *nodes, short node_count, char const *json, size_t length,
	enum mod_rig_status *status, char *error, size_t error_size);
void mod_rig_delete(struct mod_rig *rig);
short mod_rig_bone_count(struct mod_rig const *rig);
short mod_rig_node_count(struct mod_rig const *rig);
short mod_rig_spring_count(struct mod_rig const *rig);
/* the memory a rig holds, in bytes */
size_t mod_rig_size(struct mod_rig const *rig);
struct mod_rig_bone const *mod_rig_bones(struct mod_rig const *rig);
/* the helpers' rules in the file's order, and their count */
struct mod_rig_rule const *mod_rig_rules(struct mod_rig const *rig, short *count);

/* The springs of the instance (its key) stepped to the instance's time from
its own pose (the object's nodes as the game has them), once a frame (asked
again at the same time for neither palette nor world, it does nothing);
then, if palette is not NULL, each bone's skin matrix (bone_count of them:
the nodes' as they are given, then the helpers') and, if world is not NULL,
each bone's world matrix in that pose. Nothing is allocated but a new
instance's springs' state; a rig works in memory of its own, so it is
posed on one thread only (the main thread's renderer). */
enum mod_rig_status mod_rig_step(struct mod_rig *rig, struct mod_rig_states *states,
	struct mod_rig_instance const *instance, float (*palette)[12], float (*world)[12]);
/* each bone's skin matrix in the instance's pose (a draw's: the legs' alone,
a mirror's, a shadow's) as mod_rig_step's, its springs where mod_rig_step
last left them, turned with their parents as this pose carries them; never
stepped. states may be NULL, or hold none of the instance's (its springs
follow their parents). */
enum mod_rig_status mod_rig_evaluate(struct mod_rig *rig, struct mod_rig_states const *states,
	struct mod_rig_instance const *instance, float (*palette)[12], float (*world)[12]);

/* the springs' state of every instance drawn */
struct mod_rig_states *mod_rig_states_new(void);
void mod_rig_states_delete(struct mod_rig_states *states);
/* forgets the instances not drawn for MOD_RIG_STATE_FORGET_SECONDS of game
time, or last drawn more than MOD_RIG_SPRING_HOLD after it (the clock went
back); once a frame */
void mod_rig_states_age(struct mod_rig_states *states, double game_seconds);
/* forgets the instances whose key's low 32 bits are low's (a model's) */
void mod_rig_states_forget(struct mod_rig_states *states, unsigned long low);
long mod_rig_states_count(struct mod_rig_states const *states);
/* the spring `spring` of the instance `key`: its tip's position and
velocity (world units, per second) as its last step left them; FALSE if
the instance keeps none (for tests and debugging) */
int mod_rig_states_spring(struct mod_rig_states const *states, unsigned long long key, short spring,
	double position[3], double velocity[3]);
void mod_rig_states_clear(struct mod_rig_states *states);

#endif
