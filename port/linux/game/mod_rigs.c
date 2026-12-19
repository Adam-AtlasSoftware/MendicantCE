/*
MOD_RIGS.C

A mod's model rig (mod_rigs.h): the helper bones of <model>.rig.json, and
how each is worked out from the model's nodes as they are posed.

A helper starts where its parent carries it (its bind relative to its
parent's); its rule then turns it about its own origin, or for a driven
helper moves, turns and scales it in its own frame:

- copy_rotation: a fraction of a bone's rotation away from its bind pose
  relative to its parent (by its shortest arc, or with fewer than three
  axes, its XYZ Euler angles on those axes), in the bone's own bind frame or
  its parent's;
- twist: a fraction of a child's twist about one of its axes relative to a
  source (the swing and twist split of the child's relative rotation),
  about one of the helper's own axes;
- aim: one of the helper's axes turned towards a bone or the camera by the
  shortest arc, limited, then a fraction of it; look_at: the same, keeping
  an up axis as near as it can be to where the parent carries it;
- driven: a translation, rotation and scale along a curve of a bone's
  angle, an object function's value or the distance of two bones;
- spring: a damped spring of the helper's tip towards where its parent
  carries it (damped against the target's own velocity, so steady motion
  carries it along and accelerations swing it), with gravity, a limit and
  a drive by an object function.

Rules are worked out in an order where each comes after its parent and
every bone it reads; rules that read each other in a cycle are refused.

Springs move on the game's clock, never the frame's: in steps of
MOD_RIG_SPRING_STEP of game time (a tick is four), their targets
interpolated between the frames' samples, the helper drawn between its
last two steps. A paused game holds them still, the same frames give the
same bits (a film), and frames drawn between ticks change only where
between two steps a frame is drawn. Their state is kept per instance (an
object's model) and stepped once a frame from the object's own pose
(mod_rig_step); each draw of it (its legs alone, a mirror's, a shadow's)
turns them with their parents as its pose carries them, never stepping them
(mod_rig_evaluate). They start again at a target's jump, a step back in time
of more than MOD_RIG_SPRING_HOLD (one of less, a pause's end, holds them) or
an instance not drawn for MOD_RIG_STATE_FORGET_SECONDS.

Rotations are worked out in double precision and made exactly orthonormal
(through their quaternions): a frame a little off a rotation would grow its
error down a chain of helpers.
*/

/* ---------- headers */

#include "mod_rigs.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JSMN_STATIC
#define JSMN_PARENT_LINKS
#define JSMN_STRICT
#include "../../third_party/jsmn/jsmn.h"

/* ---------- constants */

#define PI 3.14159265358979323846
/* a rig of at most this many bones is evaluated on the stack */
#define STACK_BONES 64
/* the most JSON tokens a .rig.json may have */
#define MAXIMUM_TOKENS 65536

typedef char verify_mod_rig_rule_size[sizeof(struct mod_rig_rule) == 84 ? 1 : -1];

/* ---------- structures */

struct mod_rig
{
	short bone_count;
	short node_count;
	short rule_count;
	short spring_count;
	struct mod_rig_bone *bones;
	/* the rules in the file's order */
	struct mod_rig_rule *rules;
	/* each bone's bind relative to its parent's (the root's: its bind) */
	float (*rest_local)[12];
	/* each helper's rule (a follow if it has none), in the order they are
	worked out in */
	struct mod_rig_rule *order;
	short order_count;
	/* per rule of order: its spring's number, else -1 */
	short *spring_index;
	/* rest_local's rotations; per rule of order, a twist's child's bind
	rotation relative to its source's */
	double (*rest_rotation)[9];
	double (*twist_rest)[9];
	/* a rig of more than STACK_BONES bones: an evaluation's rotations and
	worlds */
	double (*scratch_rotations)[9];
	float (*scratch_world)[12];
	/* a step's palette, when its caller wants none */
	float (*scratch_palette)[12];
};

struct spring_state
{
	double p[3];
	double v[3];
	double previous[3];
	double target[3]; /* the last frame's sampled tip */
	double step_target[3]; /* the target at the last step (its velocity's start) */
	/* the last step's turn of the helper (in the world), the frame its parent
	carried it in then, and the turn in that frame; none yet if not turned */
	double turn[9];
	double frame[9];
	double local[9];
	int turned;
};

struct state_entry
{
	unsigned long long key;
	long long step; /* the state's time, in springs' steps */
	double seen; /* the game time it was last evaluated at */
	double target_seconds; /* when its targets were last sampled */
	short spring_count;
	short fresh; /* no step taken yet */
	struct spring_state *springs;
};

/* a step of an instance's springs on the game's clock */
struct spring_clock
{
	double seconds; /* the time stepped to */
	double target_seconds; /* the time the targets were last sampled at */
	long long steps_from;
	long long steps_to;
	int reset; /* started again where their targets are */
	int skipped; /* steps left out (a gap longer than they may take) */
};

struct mod_rig_states
{
	struct state_entry *entries;
	unsigned long capacity;
	unsigned long count;
};

struct json
{
	char const *text;
	jsmntok_t *tokens;
	int count;
};

/* ---------- private code: 3x4 matrices, rows of (x, y, z, translation) */

static void matrix_multiply(
	float const a[12],
	float const b[12],
	float out[12])
{
	float r[12];
	int row;

	for (row = 0; row < 3; row++)
	{
		float const *x = a + row * 4;

		r[row * 4 + 0] = x[0] * b[0] + x[1] * b[4] + x[2] * b[8];
		r[row * 4 + 1] = x[0] * b[1] + x[1] * b[5] + x[2] * b[9];
		r[row * 4 + 2] = x[0] * b[2] + x[1] * b[6] + x[2] * b[10];
		r[row * 4 + 3] = x[0] * b[3] + x[1] * b[7] + x[2] * b[11] + x[3];
	}
	memcpy(out, r, sizeof(r));

	return;
}

/* the inverse of an affine 3x4, worked out in double precision; FALSE if
it has none */
static int matrix_inverse(
	float const m[12],
	float out[12])
{
	double a = m[0], b = m[1], c = m[2];
	double d = m[4], e = m[5], f = m[6];
	double g = m[8], h = m[9], i = m[10];
	double determinant = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
	double r[9];
	int row;

	if (!(fabs(determinant) > 1e-20) || !isfinite(determinant))
	{
		return 0;
	}
	r[0] = (e * i - f * h) / determinant;
	r[1] = (c * h - b * i) / determinant;
	r[2] = (b * f - c * e) / determinant;
	r[3] = (f * g - d * i) / determinant;
	r[4] = (a * i - c * g) / determinant;
	r[5] = (c * d - a * f) / determinant;
	r[6] = (d * h - e * g) / determinant;
	r[7] = (b * g - a * h) / determinant;
	r[8] = (a * e - b * d) / determinant;
	for (row = 0; row < 3; row++)
	{
		out[row * 4 + 0] = (float)r[row * 3 + 0];
		out[row * 4 + 1] = (float)r[row * 3 + 1];
		out[row * 4 + 2] = (float)r[row * 3 + 2];
		out[row * 4 + 3] = (float)-(r[row * 3 + 0] * m[3] + r[row * 3 + 1] * m[7] + r[row * 3 + 2] * m[11]);
	}

	return 1;
}

static void matrix_column(
	float const m[12],
	int column,
	double out[3])
{
	out[0] = m[column];
	out[1] = m[4 + column];
	out[2] = m[8 + column];

	return;
}

static void matrix_translation(
	float const m[12],
	double out[3])
{
	matrix_column(m, 3, out);

	return;
}

/* ---------- private code: rotations and quaternions (x, y, z, w) */

static void rotation_identity(
	double r[9])
{
	memset(r, 0, 9 * sizeof(double));
	r[0] = r[4] = r[8] = 1.0;

	return;
}

static void rotation_multiply(
	double const a[9],
	double const b[9],
	double out[9])
{
	double r[9];
	int row, column;

	for (row = 0; row < 3; row++)
	{
		for (column = 0; column < 3; column++)
		{
			r[row * 3 + column] = a[row * 3] * b[column] + a[row * 3 + 1] * b[3 + column] +
				a[row * 3 + 2] * b[6 + column];
		}
	}
	memcpy(out, r, sizeof(r));

	return;
}

static void rotation_transpose(
	double const a[9],
	double out[9])
{
	double r[9];

	r[0] = a[0], r[1] = a[3], r[2] = a[6];
	r[3] = a[1], r[4] = a[4], r[5] = a[7];
	r[6] = a[2], r[7] = a[5], r[8] = a[8];
	memcpy(out, r, sizeof(r));

	return;
}

static void quaternion_normalize(
	double q[4])
{
	double length = sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);

	if (length < 1e-20)
	{
		q[0] = q[1] = q[2] = 0.0;
		q[3] = 1.0;
		return;
	}
	q[0] /= length;
	q[1] /= length;
	q[2] /= length;
	q[3] /= length;

	return;
}

/* a proper rotation's (Shepperd's method), its w not negative */
static void quaternion_from_rotation(
	double const r[9],
	double q[4])
{
	double trace = r[0] + r[4] + r[8];

	if (trace > 0.0)
	{
		double s = sqrt(trace + 1.0) * 2.0;

		q[3] = 0.25 * s;
		q[0] = (r[7] - r[5]) / s;
		q[1] = (r[2] - r[6]) / s;
		q[2] = (r[3] - r[1]) / s;
	}
	else if (r[0] > r[4] && r[0] > r[8])
	{
		double s = sqrt(1.0 + r[0] - r[4] - r[8]) * 2.0;

		q[3] = (r[7] - r[5]) / s;
		q[0] = 0.25 * s;
		q[1] = (r[1] + r[3]) / s;
		q[2] = (r[2] + r[6]) / s;
	}
	else if (r[4] > r[8])
	{
		double s = sqrt(1.0 + r[4] - r[0] - r[8]) * 2.0;

		q[3] = (r[2] - r[6]) / s;
		q[0] = (r[1] + r[3]) / s;
		q[1] = 0.25 * s;
		q[2] = (r[5] + r[7]) / s;
	}
	else
	{
		double s = sqrt(1.0 + r[8] - r[0] - r[4]) * 2.0;

		q[3] = (r[3] - r[1]) / s;
		q[0] = (r[2] + r[6]) / s;
		q[1] = (r[5] + r[7]) / s;
		q[2] = 0.25 * s;
	}
	quaternion_normalize(q);
	if (q[3] < 0.0)
	{
		q[0] = -q[0];
		q[1] = -q[1];
		q[2] = -q[2];
		q[3] = -q[3];
	}

	return;
}

static void rotation_from_quaternion(
	double const q[4],
	double r[9])
{
	double x = q[0], y = q[1], z = q[2], w = q[3];

	r[0] = 1.0 - 2.0 * (y * y + z * z);
	r[1] = 2.0 * (x * y - z * w);
	r[2] = 2.0 * (x * z + y * w);
	r[3] = 2.0 * (x * y + z * w);
	r[4] = 1.0 - 2.0 * (x * x + z * z);
	r[5] = 2.0 * (y * z - x * w);
	r[6] = 2.0 * (x * z - y * w);
	r[7] = 2.0 * (y * z + x * w);
	r[8] = 1.0 - 2.0 * (x * x + y * y);

	return;
}

/* the matrix's 3x3 part as a rotation: each axis divided by its own length
(a driven helper's scale need not be uniform: as Blender reads a bone's
rotation), all by -1 if it mirrors (a left-hander's VR hands: only products
of two such are used, in which both cancel), then made exactly orthonormal */
static void rotation_of(
	float const m[12],
	double r[9])
{
	double determinant =
		m[0] * ((double)m[5] * m[10] - (double)m[6] * m[9]) -
		m[1] * ((double)m[4] * m[10] - (double)m[6] * m[8]) +
		m[2] * ((double)m[4] * m[9] - (double)m[5] * m[8]);
	double scaled[9], q[4];
	int row, column;

	for (column = 0; column < 3; column++)
	{
		double scale = sqrt((double)m[column] * m[column] + (double)m[4 + column] * m[4 + column] +
			(double)m[8 + column] * m[8 + column]);

		if (scale < 1e-12)
		{
			/* (a frame of no size has no rotation: none) */
			rotation_identity(r);
			return;
		}
		if (determinant < 0.0)
			scale = -scale;
		for (row = 0; row < 3; row++)
			scaled[row * 3 + column] = m[row * 4 + column] / scale;
	}
	quaternion_from_rotation(scaled, q);
	rotation_from_quaternion(q, r);

	return;
}

static void rotation_from_axis_angle(
	double const axis[3],
	double angle,
	double r[9])
{
	double length = sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
	double s, q[4];

	if (length < 1e-20)
	{
		q[0] = q[1] = q[2] = 0.0;
		q[3] = 1.0;
	}
	else
	{
		s = sin(angle * 0.5) / length;
		q[0] = axis[0] * s;
		q[1] = axis[1] * s;
		q[2] = axis[2] * s;
		q[3] = cos(angle * 0.5);
	}
	rotation_from_quaternion(q, r);

	return;
}

/* the rotation's angle (0 to pi) and axis */
static double quaternion_angle(
	double const q[4],
	double axis[3])
{
	double s = sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
	double w = q[3] < 0.0 ? -q[3] : q[3];
	double sign = q[3] < 0.0 ? -1.0 : 1.0;

	if (s < 1e-15)
	{
		axis[0] = 1.0;
		axis[1] = axis[2] = 0.0;
		return 0.0;
	}
	axis[0] = sign * q[0] / s;
	axis[1] = sign * q[1] / s;
	axis[2] = sign * q[2] / s;

	return 2.0 * atan2(s, w);
}

/* the rotation from none a fraction of the way to q, by its shortest arc */
static void quaternion_fraction(
	double const q[4],
	double fraction,
	double out[9])
{
	double axis[3];
	double angle = quaternion_angle(q, axis);

	rotation_from_axis_angle(axis, angle * fraction, out);

	return;
}

/* q's twist about a unit axis (the swing and twist split), in [-pi, pi]
(quaternion_from_rotation's w is not negative) */
static double twist_angle(
	double const q[4],
	double const axis[3])
{
	double projection = q[0] * axis[0] + q[1] * axis[1] + q[2] * axis[2];

	return 2.0 * atan2(projection, q[3]);
}

/* XYZ Euler angles: R = Rz(z) Ry(y) Rx(x) */
static void euler_from_rotation(
	double const r[9],
	double angles[3])
{
	double cy = sqrt(r[0] * r[0] + r[3] * r[3]);

	if (cy > 1e-9)
	{
		angles[0] = atan2(r[7], r[8]);
		angles[1] = atan2(-r[6], cy);
		angles[2] = atan2(r[3], r[0]);
	}
	else
	{
		angles[0] = atan2(-r[5], r[4]);
		angles[1] = atan2(-r[6], cy);
		angles[2] = 0.0;
	}

	return;
}

static void rotation_from_euler(
	double const angles[3],
	double r[9])
{
	double cx = cos(angles[0]), sx = sin(angles[0]);
	double cy = cos(angles[1]), sy = sin(angles[1]);
	double cz = cos(angles[2]), sz = sin(angles[2]);

	r[0] = cz * cy;
	r[1] = cz * sy * sx - sz * cx;
	r[2] = cz * sy * cx + sz * sx;
	r[3] = sz * cy;
	r[4] = sz * sy * sx + cz * cx;
	r[5] = sz * sy * cx - cz * sx;
	r[6] = -sy;
	r[7] = cy * sx;
	r[8] = cy * cx;

	return;
}

/* the shortest arc's rotation from a to b (none if either is zero) */
static void rotation_between(
	double const a[3],
	double const b[3],
	double r[9])
{
	double la = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
	double lb = sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
	double ua[3], ub[3], axis[3], c;

	if (la < 1e-15 || lb < 1e-15)
	{
		double none[3];

		none[0] = 1.0, none[1] = none[2] = 0.0;
		rotation_from_axis_angle(none, 0.0, r);
		return;
	}
	ua[0] = a[0] / la, ua[1] = a[1] / la, ua[2] = a[2] / la;
	ub[0] = b[0] / lb, ub[1] = b[1] / lb, ub[2] = b[2] / lb;
	axis[0] = ua[1] * ub[2] - ua[2] * ub[1];
	axis[1] = ua[2] * ub[0] - ua[0] * ub[2];
	axis[2] = ua[0] * ub[1] - ua[1] * ub[0];
	c = ua[0] * ub[0] + ua[1] * ub[1] + ua[2] * ub[2];
	if (c < -1.0)
		c = -1.0;
	if (c > 1.0)
		c = 1.0;
	if (sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]) < 1e-12)
	{
		if (c > 0.0)
		{
			axis[0] = 1.0, axis[1] = axis[2] = 0.0;
			rotation_from_axis_angle(axis, 0.0, r);
			return;
		}
		/* opposite: any perpendicular axis */
		axis[0] = 0.0, axis[1] = -ua[2], axis[2] = ua[1];
		if (fabs(ua[0]) > 0.9)
			axis[0] = -ua[1], axis[1] = ua[0], axis[2] = 0.0;
	}
	rotation_from_axis_angle(axis, acos(c), r);

	return;
}

/* a world rotation limited to an angle (0: none) and taken a fraction of
the way */
static void rotation_limit_fraction(
	double const r[9],
	double limit,
	double fraction,
	double out[9])
{
	double q[4], axis[3], angle;

	quaternion_from_rotation(r, q);
	angle = quaternion_angle(q, axis);
	if (limit > 0.0 && angle > limit)
		angle = limit;
	rotation_from_axis_angle(axis, angle * fraction, out);

	return;
}

/* m turned by the world rotation r about its own origin */
static void matrix_turn(
	float m[12],
	double const r[9])
{
	double basis[9], turned[9];
	int row;

	for (row = 0; row < 3; row++)
	{
		basis[row * 3 + 0] = m[row * 4 + 0];
		basis[row * 3 + 1] = m[row * 4 + 1];
		basis[row * 3 + 2] = m[row * 4 + 2];
	}
	rotation_multiply(r, basis, turned);
	for (row = 0; row < 3; row++)
	{
		m[row * 4 + 0] = (float)turned[row * 3 + 0];
		m[row * 4 + 1] = (float)turned[row * 3 + 1];
		m[row * 4 + 2] = (float)turned[row * 3 + 2];
	}

	return;
}

/* frame r frame^-1 */
static void rotation_conjugate(
	double const frame[9],
	double const r[9],
	double out[9])
{
	double transposed[9], product[9];

	rotation_transpose(frame, transposed);
	rotation_multiply(frame, r, product);
	rotation_multiply(product, transposed, out);

	return;
}

static void unit_axis(
	int axis,
	double out[3])
{
	out[0] = axis == 0;
	out[1] = axis == 1;
	out[2] = axis == 2;

	return;
}

/* whether m's 3x3 part mirrors (its determinant is negative) */
static int matrix_mirrors(
	float const m[12])
{
	double determinant =
		m[0] * ((double)m[5] * m[10] - (double)m[6] * m[9]) -
		m[1] * ((double)m[4] * m[10] - (double)m[6] * m[8]) +
		m[2] * ((double)m[4] * m[9] - (double)m[5] * m[8]);

	return determinant < 0.0;
}

/* one of m's axes, of unit length */
static void own_axis(
	float const m[12],
	int axis,
	double out[3])
{
	double length;

	matrix_column(m, axis, out);
	length = sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
	if (length > 1e-20)
		out[0] /= length, out[1] /= length, out[2] /= length;

	return;
}

static double clamp01(
	double value)
{
	return value < 0.0 ? 0.0 : value > 1.0 ? 1.0 : value;
}

/* ---------- private code: the rig */

static enum mod_rig_status fail(
	enum mod_rig_status status,
	char *error,
	size_t error_size,
	char const *format,
	...)
{
	va_list arguments;

	if (error && error_size)
	{
		va_start(arguments, format);
		vsnprintf(error, error_size, format, arguments);
		va_end(arguments);
	}

	return status;
}

static int bone_valid(
	struct mod_rig const *rig,
	int bone)
{
	return bone >= 0 && bone < rig->bone_count;
}

static enum mod_rig_status skeleton_check(
	struct mod_rig_bone const *bones,
	int bone_count,
	int node_count,
	char *error,
	size_t error_size)
{
	int index;

	if (!bones || bone_count <= 0 || bone_count > MOD_RIG_BONES_MAXIMUM)
		return fail(MOD_RIG_SKELETON, error, error_size, "%d bones (1 to %d)", bone_count, MOD_RIG_BONES_MAXIMUM);
	if (node_count <= 0 || node_count > MOD_RIG_NODES_MAXIMUM || node_count > bone_count)
		return fail(MOD_RIG_SKELETON, error, error_size, "%d nodes of %d bones", node_count, bone_count);
	for (index = 0; index < bone_count; index++)
	{
		struct mod_rig_bone const *bone = &bones[index];
		float product[12];
		int element;

		if (bone->parent < -1 || bone->parent >= index)
			return fail(MOD_RIG_SKELETON, error, error_size, "bone %d: its parent %d not an earlier bone", index,
				bone->parent);
		if (index < node_count)
		{
			if (bone->flags != MOD_RIG_BONE_NODE || bone->node != index)
				return fail(MOD_RIG_SKELETON, error, error_size, "bone %d: not node %d", index, index);
		}
		else if (bone->flags != MOD_RIG_BONE_HELPER || bone->node != -1)
		{
			return fail(MOD_RIG_SKELETON, error, error_size, "bone %d: not a helper", index);
		}
		for (element = 0; element < 12; element++)
		{
			if (!isfinite(bone->bind[element]) || !isfinite(bone->inverse_bind[element]))
				return fail(MOD_RIG_SKELETON, error, error_size, "bone %d: a matrix not finite", index);
		}
		matrix_multiply(bone->bind, bone->inverse_bind, product);
		for (element = 0; element < 12; element++)
		{
			float expected = (element == 0 || element == 5 || element == 10) ? 1.0f : 0.0f;

			if (fabsf(product[element] - expected) > 1e-3f)
				return fail(MOD_RIG_SKELETON, error, error_size, "bone %d: its inverse bind not its bind's inverse",
					index);
		}
	}

	return MOD_RIG_OK;
}

static enum mod_rig_status rule_check(
	struct mod_rig const *rig,
	struct mod_rig_rule const *rule,
	char *error,
	size_t error_size)
{
	int bone = rule->bone;
	int index;

	if (bone < rig->node_count || !bone_valid(rig, bone))
		return fail(MOD_RIG_FORMAT, error, error_size, "a rule for bone %d, not a helper", bone);
	if (rule->type >= NUMBER_OF_MOD_RIG_RULE_TYPES || rule->axis > 2 ||
		!(rule->fraction >= 0.0f && rule->fraction <= 1.0f))
		return fail(MOD_RIG_FORMAT, error, error_size, "bone %d: type %u, axis %u, fraction (0 to 1)", bone, rule->type,
			rule->axis);
	for (index = 0; index < 16; index++)
	{
		if (!isfinite(rule->values[index]))
			return fail(MOD_RIG_FORMAT, error, error_size, "bone %d: a value not finite", bone);
	}
	switch (rule->type)
	{
	case MOD_RIG_COPY_ROTATION:
		if (!bone_valid(rig, rule->source) || rule->source == bone || rule->axes == 0 || rule->axes > 7 ||
			rule->space > MOD_RIG_SPACE_PARENT)
			return fail(MOD_RIG_FORMAT, error, error_size, "bone %d: copy_rotation's source, axes or space", bone);
		break;
	case MOD_RIG_TWIST:
		if (!bone_valid(rig, rule->source) || !bone_valid(rig, rule->target) || rule->source == rule->target ||
			rule->source == bone || rule->target == bone || rule->axes > 2)
			return fail(MOD_RIG_FORMAT, error, error_size, "bone %d: twist's source or child", bone);
		break;
	case MOD_RIG_AIM:
	case MOD_RIG_LOOK_AT:
		if ((rule->target != MOD_RIG_TARGET_CAMERA && !bone_valid(rig, rule->target)) || rule->target == bone ||
			(rule->type == MOD_RIG_LOOK_AT && (rule->axes > 2 || rule->axes == rule->axis)))
			return fail(MOD_RIG_FORMAT, error, error_size, "bone %d: aim's target or up axis", bone);
		break;
	case MOD_RIG_DRIVEN:
		if (rule->driver > MOD_RIG_DRIVER_DISTANCE || rule->curve > MOD_RIG_CURVE_SMOOTHSTEP ||
			(rule->driver == MOD_RIG_DRIVER_FUNCTION && rule->function > 3) ||
			(rule->driver != MOD_RIG_DRIVER_FUNCTION && (!bone_valid(rig, rule->source) || rule->source == bone)) ||
			(rule->driver == MOD_RIG_DRIVER_DISTANCE && (!bone_valid(rig, rule->target) || rule->target == bone)) ||
			rule->values[0] == rule->values[1])
			return fail(MOD_RIG_FORMAT, error, error_size, "bone %d: driven's driver or range", bone);
		break;
	case MOD_RIG_SPRING:
		/* (the steps stay stable: stiffness h^2 + 2 damping h under 4, h the
		step) */
		if (rule->values[0] <= 0.0f || rule->values[1] < 0.0f || rule->values[3] < 0.0f ||
			rule->values[4] <= 0.0f || (rule->function != MOD_RIG_NO_FUNCTION && rule->function > 3) ||
			rule->values[0] * MOD_RIG_SPRING_STEP * MOD_RIG_SPRING_STEP + 2.0 * rule->values[1] * MOD_RIG_SPRING_STEP >= 4.0)
			return fail(MOD_RIG_FORMAT, error, error_size,
				"bone %d: spring's stiffness, damping, limit or length (stiffness / 14400 + damping / 60 under 4)", bone);
		break;
	default:
		break;
	}

	return MOD_RIG_OK;
}

/* the bones a rule reads, besides its own parent */
static int rule_reads(
	struct mod_rig_rule const *rule,
	int reads[2])
{
	int count = 0;

	switch (rule->type)
	{
	case MOD_RIG_COPY_ROTATION:
		reads[count++] = rule->source;
		break;
	case MOD_RIG_TWIST:
		reads[count++] = rule->source;
		reads[count++] = rule->target;
		break;
	case MOD_RIG_AIM:
	case MOD_RIG_LOOK_AT:
		if (rule->target >= 0)
			reads[count++] = rule->target;
		break;
	case MOD_RIG_DRIVEN:
		if (rule->driver != MOD_RIG_DRIVER_FUNCTION)
			reads[count++] = rule->source;
		if (rule->driver == MOD_RIG_DRIVER_DISTANCE)
			reads[count++] = rule->target;
		break;
	default:
		break;
	}

	return count;
}

/* The rig's bones checked, its rules checked and put in their order;
FALSE with *status if they cannot be. */
static enum mod_rig_status rig_prepare(
	struct mod_rig *rig,
	char *error,
	size_t error_size)
{
	short *rule = NULL; /* per bone: its rule's index, -1 none */
	unsigned char *done = NULL;
	enum mod_rig_status status;
	int helpers = rig->bone_count - rig->node_count;
	int index;

	status = skeleton_check(rig->bones, rig->bone_count, rig->node_count, error, error_size);
	if (status != MOD_RIG_OK)
		return status;
	rule = malloc(rig->bone_count * sizeof(*rule));
	done = calloc(rig->bone_count, 1);
	rig->rest_local = malloc(rig->bone_count * sizeof(*rig->rest_local));
	rig->order = calloc(helpers + 1, sizeof(*rig->order));
	rig->spring_index = calloc(helpers + 1, sizeof(*rig->spring_index));
	rig->rest_rotation = malloc(rig->bone_count * sizeof(*rig->rest_rotation));
	rig->twist_rest = calloc(helpers + 1, sizeof(*rig->twist_rest));
	rig->scratch_palette = malloc(rig->bone_count * sizeof(*rig->scratch_palette));
	if (rig->bone_count > STACK_BONES)
	{
		rig->scratch_rotations = malloc(rig->bone_count * sizeof(*rig->scratch_rotations));
		rig->scratch_world = malloc(rig->bone_count * sizeof(*rig->scratch_world));
	}
	if (!rule || !done || !rig->rest_local || !rig->order || !rig->spring_index || !rig->rest_rotation ||
		!rig->twist_rest || !rig->scratch_palette ||
		(rig->bone_count > STACK_BONES && (!rig->scratch_rotations || !rig->scratch_world)))
	{
		status = fail(MOD_RIG_FORMAT, error, error_size, "out of memory");
		goto done;
	}
	for (index = 0; index < rig->bone_count; index++)
	{
		struct mod_rig_bone const *bone = &rig->bones[index];

		if (bone->parent < 0)
			memcpy(rig->rest_local[index], bone->bind, sizeof(rig->rest_local[index]));
		else
			matrix_multiply(rig->bones[bone->parent].inverse_bind, bone->bind, rig->rest_local[index]);
		rotation_of(rig->rest_local[index], rig->rest_rotation[index]);
		rule[index] = -1;
	}
	for (index = 0; index < rig->rule_count; index++)
	{
		status = rule_check(rig, &rig->rules[index], error, error_size);
		if (status != MOD_RIG_OK)
			goto done;
		if (rule[rig->rules[index].bone] >= 0)
		{
			status = fail(MOD_RIG_FORMAT, error, error_size, "bone %u has two rules", rig->rules[index].bone);
			goto done;
		}
		rule[rig->rules[index].bone] = (short)index;
	}
	/* the order: the nodes are known; then over and over every helper whose
	parent and reads are known (a cycle leaves some never ready) */
	for (index = 0; index < rig->node_count; index++)
		done[index] = 1;
	for (;;)
	{
		int progress = 0;

		for (index = rig->node_count; index < rig->bone_count; index++)
		{
			struct mod_rig_rule follow;
			struct mod_rig_rule const *helper;
			int reads[2], count, read, ready;

			if (done[index])
				continue;
			if (rule[index] >= 0)
			{
				helper = &rig->rules[rule[index]];
			}
			else
			{
				memset(&follow, 0, sizeof(follow));
				follow.bone = (unsigned short)index;
				follow.type = MOD_RIG_FOLLOW;
				follow.source = follow.target = -1;
				follow.function = MOD_RIG_NO_FUNCTION;
				helper = &follow;
			}
			ready = rig->bones[index].parent < 0 || done[rig->bones[index].parent];
			count = rule_reads(helper, reads);
			for (read = 0; read < count; read++)
				ready = ready && done[reads[read]];
			if (!ready)
				continue;
			rig->spring_index[rig->order_count] = helper->type == MOD_RIG_SPRING ? rig->spring_count++ : -1;
			if (helper->type == MOD_RIG_TWIST)
			{
				float rest[12];

				matrix_multiply(rig->bones[helper->source].inverse_bind, rig->bones[helper->target].bind, rest);
				rotation_of(rest, rig->twist_rest[rig->order_count]);
			}
			rig->order[rig->order_count++] = *helper;
			done[index] = 1;
			progress = 1;
		}
		if (!progress)
			break;
	}
	if (rig->order_count != helpers)
	{
		status = fail(MOD_RIG_FORMAT, error, error_size, "the rules read each other in a cycle");
		goto done;
	}
	status = MOD_RIG_OK;

done:
	free(rule);
	free(done);

	return status;
}

/* ---------- private code: .rig.json */

/* the token after `token` and everything inside it */
static int json_skip(
	struct json const *json,
	int token)
{
	int end = json->tokens[token].end;
	int next = token + 1;

	while (next < json->count && json->tokens[next].start < end)
		next++;

	return next;
}

static int json_equals(
	struct json const *json,
	int token,
	char const *string)
{
	jsmntok_t const *t = &json->tokens[token];
	size_t length = strlen(string);

	return t->type == JSMN_STRING && (size_t)(t->end - t->start) == length &&
		memcmp(json->text + t->start, string, length) == 0;
}

static int json_number(
	struct json const *json,
	int token,
	double *value)
{
	jsmntok_t const *t = &json->tokens[token];
	char text[64], *end;
	int length = t->end - t->start;

	if (t->type != JSMN_PRIMITIVE || length <= 0 || length >= (int)sizeof(text))
		return 0;
	memcpy(text, json->text + t->start, (size_t)length);
	text[length] = 0;
	if (!((text[0] >= '0' && text[0] <= '9') || text[0] == '-'))
		return 0;
	/* (JSON's numbers alone: no hexadecimal, infinity or NaN strtod reads) */
	if (strspn(text, "0123456789+-.eE") != (size_t)length)
		return 0;
	*value = strtod(text, &end);

	return *end == 0 && isfinite(*value);
}

static int json_numbers(
	struct json const *json,
	int token,
	double *values,
	int count)
{
	int index, element;

	if (json->tokens[token].type != JSMN_ARRAY || json->tokens[token].size != count)
		return 0;
	element = token + 1;
	for (index = 0; index < count; index++)
	{
		if (!json_number(json, element, &values[index]))
			return 0;
		element = json_skip(json, element);
	}

	return 1;
}

static int json_axis(
	struct json const *json,
	int token,
	unsigned char *axis)
{
	if (json_equals(json, token, "x"))
		*axis = 0;
	else if (json_equals(json, token, "y"))
		*axis = 1;
	else if (json_equals(json, token, "z"))
		*axis = 2;
	else
		return 0;

	return 1;
}

static int json_function(
	struct json const *json,
	int token,
	unsigned char *function)
{
	jsmntok_t const *t = &json->tokens[token];
	char c;

	if (t->type != JSMN_STRING || t->end - t->start != 1)
		return 0;
	c = json->text[t->start];
	if (c >= 'a' && c <= 'd')
		c = (char)(c - 'a' + 'A');
	if (c < 'A' || c > 'D')
		return 0;
	*function = (unsigned char)(c - 'A');

	return 1;
}

/* whether `length` bytes at `text` are the name `name` (lower case), not
minding case */
static int name_is(
	char const *name,
	char const *text,
	int length)
{
	int index;

	if (length > MOD_RIG_NAME_LENGTH || (int)strlen(name) != length)
		return 0;
	for (index = 0; index < length; index++)
	{
		char c = text[index];

		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		if (c != name[index])
			return 0;
	}

	return 1;
}

/* a name, lower case, into `name` (MOD_RIG_NAME_LENGTH at most) */
static void name_copy(
	char *name,
	char const *text,
	size_t length)
{
	size_t index;

	if (length > MOD_RIG_NAME_LENGTH)
		length = MOD_RIG_NAME_LENGTH;
	for (index = 0; index < length; index++)
	{
		char c = text[index];

		name[index] = (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
	}
	name[length] = 0;

	return;
}

/* the bone a string names: -1 none, -2 two bones of that name */
static int json_bone(
	struct json const *json,
	int token,
	struct mod_rig_bone const *bones,
	int bone_count)
{
	jsmntok_t const *t = &json->tokens[token];
	unsigned int hash;
	int index;
	int found = -1;

	if (t->type != JSMN_STRING)
		return -1;
	hash = mod_rig_name_hash(json->text + t->start, (size_t)(t->end - t->start));
	for (index = 0; index < bone_count; index++)
	{
		if (bones[index].name_hash == hash && name_is(bones[index].name, json->text + t->start, t->end - t->start))
		{
			if (found >= 0)
				return -2;
			found = index;
		}
	}

	return found;
}

/* a bone a rule names: its number, else -1, with *unknown set when no bone
has that name (not when the name is not a string or two bones share it) */
static int json_reference(
	struct json const *json,
	int token,
	struct mod_rig_bone const *bones,
	int bone_count,
	int *unknown)
{
	int bone = json_bone(json, token, bones, bone_count);

	if (bone == -1 && json->tokens[token].type == JSMN_STRING)
		*unknown = 1;

	return bone < 0 ? -1 : bone;
}

static enum mod_rig_status rule_compile(
	struct json const *json,
	int object,
	struct mod_rig_bone const *bones,
	int bone_count,
	int node_count,
	struct mod_rig_rule *helper,
	char *error,
	size_t error_size)
{
	static char const *names[NUMBER_OF_MOD_RIG_RULE_TYPES] = {
		"follow", "copy_rotation", "twist", "aim", "look_at", "driven", "spring"};
	int keys = json->tokens[object].size;
	int key, pair;
	int type = -1, bone = -1, helper_axis = 0, unknown = 0;
	double number, values[3];
	char name[64];

	memset(helper, 0, sizeof(*helper));
	helper->source = helper->target = -1;
	helper->function = MOD_RIG_NO_FUNCTION;
	helper->fraction = 1.0f;
	helper->axes = 7;
	helper->values[8] = helper->values[9] = helper->values[10] = 1.0f; /* driven's scale */
	/* the type first: a spring's defaults */
	key = object + 1;
	for (pair = 0; pair < keys; pair++)
	{
		int value = key + 1;

		if (json_equals(json, key, "type"))
		{
			int index;

			for (index = 0; index < NUMBER_OF_MOD_RIG_RULE_TYPES; index++)
			{
				if (json_equals(json, value, names[index]))
					type = index;
			}
		}
		if (json_equals(json, key, "bone"))
			bone = json_bone(json, value, bones, bone_count);
		key = json_skip(json, value);
	}
	if (type < 0)
		return fail(MOD_RIG_FORMAT, error, error_size, "a helper of no known type");
	if (bone < 0)
		return fail(bone == -2 ? MOD_RIG_FORMAT : MOD_RIG_UNKNOWN_BONE, error, error_size, "a helper's bone");
	if (bone < node_count)
		return fail(MOD_RIG_FORMAT, error, error_size, "bone %d is one of the model's nodes", bone);
	helper->type = (unsigned char)type;
	helper->bone = (unsigned short)bone;
	if (type == MOD_RIG_SPRING)
	{
		helper->values[0] = 100.0f;
		helper->values[1] = 10.0f;
		helper->values[4] = 0.05f;
	}
	key = object + 1;
	for (pair = 0; pair < keys; pair++)
	{
		int value = key + 1;
		int ok = 1;
		jsmntok_t const *k = &json->tokens[key];

		snprintf(name, sizeof(name), "%.*s", k->end - k->start, json->text + k->start);
		if (json_equals(json, key, "type") || json_equals(json, key, "bone") || json_equals(json, key, "comment"))
		{
		}
		else if (json_equals(json, key, "source") && (type == MOD_RIG_COPY_ROTATION || type == MOD_RIG_TWIST))
		{
			ok = (helper->source = (short)json_reference(json, value, bones, bone_count, &unknown)) >= 0;
		}
		else if (json_equals(json, key, "child") && type == MOD_RIG_TWIST)
		{
			ok = (helper->target = (short)json_reference(json, value, bones, bone_count, &unknown)) >= 0;
		}
		else if (json_equals(json, key, "target") && (type == MOD_RIG_AIM || type == MOD_RIG_LOOK_AT))
		{
			if (json_equals(json, value, "camera"))
				helper->target = MOD_RIG_TARGET_CAMERA;
			else
				ok = (helper->target = (short)json_reference(json, value, bones, bone_count, &unknown)) >= 0;
		}
		else if (json_equals(json, key, "parent") && type == MOD_RIG_SPRING)
		{
			/* the skeleton's own parent, named again */
			ok = json_reference(json, value, bones, bone_count, &unknown) == bones[bone].parent;
		}
		else if (json_equals(json, key, "axis"))
		{
			ok = json_axis(json, value, &helper->axis);
		}
		else if (json_equals(json, key, "up") && type == MOD_RIG_LOOK_AT)
		{
			ok = json_axis(json, value, &helper->axes);
		}
		else if (json_equals(json, key, "helper_axis") && type == MOD_RIG_TWIST)
		{
			ok = json_axis(json, value, &helper->axes);
			helper_axis = 1;
		}
		else if (json_equals(json, key, "axes") && type == MOD_RIG_COPY_ROTATION)
		{
			jsmntok_t const *t = &json->tokens[value];
			int index;

			helper->axes = 0;
			ok = t->type == JSMN_STRING && t->end > t->start;
			for (index = t->start; ok && index < t->end; index++)
			{
				char c = json->text[index];
				unsigned char bit = c == 'x' ? 1 : c == 'y' ? 2 : c == 'z' ? 4 : 0;

				ok = bit && !(helper->axes & bit);
				helper->axes |= bit;
			}
		}
		else if (json_equals(json, key, "space") && type == MOD_RIG_COPY_ROTATION)
		{
			if (json_equals(json, value, "local"))
				helper->space = MOD_RIG_SPACE_LOCAL;
			else if (json_equals(json, value, "parent"))
				helper->space = MOD_RIG_SPACE_PARENT;
			else
				ok = 0;
		}
		else if (json_equals(json, key, "fraction") &&
			(type == MOD_RIG_COPY_ROTATION || type == MOD_RIG_TWIST || type == MOD_RIG_AIM || type == MOD_RIG_LOOK_AT))
		{
			ok = json_number(json, value, &number);
			helper->fraction = (float)number;
		}
		else if (json_equals(json, key, "limit_deg") && (type == MOD_RIG_SPRING || type == MOD_RIG_AIM ||
			type == MOD_RIG_LOOK_AT))
		{
			ok = json_number(json, value, &number) && number >= 0.0;
			helper->values[type == MOD_RIG_SPRING ? 3 : 0] = (float)(number * (PI / 180.0));
		}
		else if (type == MOD_RIG_SPRING && (json_equals(json, key, "stiffness") || json_equals(json, key, "damping") ||
			json_equals(json, key, "gravity") || json_equals(json, key, "length")))
		{
			int slot = json_equals(json, key, "stiffness") ? 0 : json_equals(json, key, "damping") ? 1 :
				json_equals(json, key, "gravity") ? 2 : 4;

			ok = json_number(json, value, &number);
			helper->values[slot] = (float)number;
		}
		else if (type == MOD_RIG_SPRING && json_equals(json, key, "drive"))
		{
			int inner = value + 1;
			int index;

			ok = json->tokens[value].type == JSMN_OBJECT;
			for (index = 0; ok && index < json->tokens[value].size; index++)
			{
				if (json_equals(json, inner, "comment"))
				{
				}
				else if (json_equals(json, inner, "function"))
				{
					ok = json_function(json, inner + 1, &helper->function);
				}
				else if (json_equals(json, inner, "rotate_deg"))
				{
					ok = json_numbers(json, inner + 1, values, 3);
					helper->values[5] = (float)(values[0] * (PI / 180.0));
					helper->values[6] = (float)(values[1] * (PI / 180.0));
					helper->values[7] = (float)(values[2] * (PI / 180.0));
				}
				else
				{
					ok = 0;
				}
				inner = json_skip(json, inner + 1);
			}
			ok = ok && helper->function != MOD_RIG_NO_FUNCTION;
		}
		else if (type == MOD_RIG_DRIVEN && json_equals(json, key, "driver"))
		{
			int inner = value + 1;
			int index, angle = 0;

			ok = json->tokens[value].type == JSMN_OBJECT;
			for (index = 0; ok && index < json->tokens[value].size; index++)
			{
				if (json_equals(json, inner, "comment"))
				{
				}
				else if (json_equals(json, inner, "bone"))
				{
					ok = (helper->source = (short)json_reference(json, inner + 1, bones, bone_count, &unknown)) >= 0;
					helper->driver = MOD_RIG_DRIVER_ANGLE;
				}
				else if (json_equals(json, inner, "angle"))
				{
					ok = json_axis(json, inner + 1, &helper->axis);
				}
				else if (json_equals(json, inner, "function"))
				{
					ok = json_function(json, inner + 1, &helper->function);
					helper->driver = MOD_RIG_DRIVER_FUNCTION;
				}
				else if (json_equals(json, inner, "distance"))
				{
					int first = inner + 2;

					ok = json->tokens[inner + 1].type == JSMN_ARRAY && json->tokens[inner + 1].size == 2;
					if (ok)
					{
						helper->source = (short)json_reference(json, first, bones, bone_count, &unknown);
						helper->target = (short)json_reference(json, json_skip(json, first), bones, bone_count, &unknown);
						ok = helper->source >= 0 && helper->target >= 0;
					}
					helper->driver = MOD_RIG_DRIVER_DISTANCE;
				}
				else if (json_equals(json, inner, "range_deg"))
				{
					ok = json_numbers(json, inner + 1, values, 2);
					helper->values[0] = (float)(values[0] * (PI / 180.0));
					helper->values[1] = (float)(values[1] * (PI / 180.0));
					angle = 1;
				}
				else if (json_equals(json, inner, "range"))
				{
					ok = json_numbers(json, inner + 1, values, 2);
					helper->values[0] = (float)values[0];
					helper->values[1] = (float)values[1];
				}
				else
				{
					ok = 0;
				}
				inner = json_skip(json, inner + 1);
			}
			/* an angle's range in degrees, the others' in their own units */
			ok = ok && angle == (helper->driver == MOD_RIG_DRIVER_ANGLE);
		}
		else if (type == MOD_RIG_DRIVEN && json_equals(json, key, "translate"))
		{
			ok = json_numbers(json, value, values, 3);
			helper->values[2] = (float)values[0], helper->values[3] = (float)values[1], helper->values[4] = (float)values[2];
		}
		else if (type == MOD_RIG_DRIVEN && json_equals(json, key, "rotate_deg"))
		{
			ok = json_numbers(json, value, values, 3);
			helper->values[5] = (float)(values[0] * (PI / 180.0));
			helper->values[6] = (float)(values[1] * (PI / 180.0));
			helper->values[7] = (float)(values[2] * (PI / 180.0));
		}
		else if (type == MOD_RIG_DRIVEN && json_equals(json, key, "scale"))
		{
			ok = json_numbers(json, value, values, 3);
			helper->values[8] = (float)values[0], helper->values[9] = (float)values[1], helper->values[10] = (float)values[2];
		}
		else if (type == MOD_RIG_DRIVEN && json_equals(json, key, "curve"))
		{
			if (json_equals(json, value, "linear"))
				helper->curve = MOD_RIG_CURVE_LINEAR;
			else if (json_equals(json, value, "smoothstep"))
				helper->curve = MOD_RIG_CURVE_SMOOTHSTEP;
			else
				ok = 0;
		}
		else
		{
			return fail(MOD_RIG_FORMAT, error, error_size, "bone %d's rule: \"%s\" is not a field of its type", bone, name);
		}
		if (!ok)
			return fail(unknown ? MOD_RIG_UNKNOWN_BONE : MOD_RIG_FORMAT, error, error_size,
				"bone %d's rule: \"%s\"%s", bone, name, unknown ? " names no node or helper" : "");
		key = json_skip(json, value);
	}
	/* a twist turns the helper about the child's axis unless told otherwise */
	if (type == MOD_RIG_TWIST && !helper_axis)
		helper->axes = helper->axis;

	return MOD_RIG_OK;
}

/* the helper bones of "bones": {"name", "parent", "bind"} each, after the
model's nodes; *count of them */
static enum mod_rig_status helpers_read(
	struct json const *json,
	int array,
	struct mod_rig_bone *bones,
	int node_count,
	int *count,
	char *error,
	size_t error_size)
{
	int helper_count = json->tokens[array].size;
	int token = array + 1;
	int index;

	if (node_count + helper_count > MOD_RIG_BONES_MAXIMUM)
		return fail(MOD_RIG_SKELETON, error, error_size, "%d helpers (at most %d bones in all)", helper_count,
			MOD_RIG_BONES_MAXIMUM);
	for (index = 0; index < helper_count; index++)
	{
		struct mod_rig_bone *bone = &bones[node_count + index];
		int pair, key = token + 1;
		int named = 0, parented = 0, bound = 0;
		int other;
		double bind[12];

		if (json->tokens[token].type != JSMN_OBJECT)
			return fail(MOD_RIG_FORMAT, error, error_size, "bone %d not an object", index);
		memset(bone, 0, sizeof(*bone));
		bone->flags = MOD_RIG_BONE_HELPER;
		bone->node = -1;
		for (pair = 0; pair < json->tokens[token].size; pair++)
		{
			int value = key + 1;
			jsmntok_t const *t = &json->tokens[value];

			if (json_equals(json, key, "name") && t->type == JSMN_STRING && t->end > t->start &&
				t->end - t->start <= MOD_RIG_NAME_LENGTH)
			{
				bone->name_hash = mod_rig_name_hash(json->text + t->start, (size_t)(t->end - t->start));
				name_copy(bone->name, json->text + t->start, (size_t)(t->end - t->start));
				named = 1;
			}
			else if (json_equals(json, key, "parent"))
			{
				int parent = json_bone(json, value, bones, node_count + index);

				if (parent < 0)
					return fail(parent == -1 && t->type == JSMN_STRING ? MOD_RIG_UNKNOWN_BONE : MOD_RIG_FORMAT, error,
						error_size, "helper %d's parent \"%.*s\" is no node or earlier helper", index, t->end - t->start,
						json->text + t->start);
				bone->parent = (short)parent;
				parented = 1;
			}
			else if (json_equals(json, key, "bind") && json_numbers(json, value, bind, 12))
			{
				int element;

				for (element = 0; element < 12; element++)
					bone->bind[element] = (float)bind[element];
				bound = 1;
			}
			else if (!json_equals(json, key, "comment"))
			{
				return fail(MOD_RIG_FORMAT, error, error_size, "helper %d: \"%.*s\" not known, or its value",
					index, json->tokens[key].end - json->tokens[key].start, json->text + json->tokens[key].start);
			}
			key = json_skip(json, value);
		}
		if (!named || !parented || !bound)
			return fail(MOD_RIG_FORMAT, error, error_size, "helper %d without its name, parent or bind", index);
		for (other = 0; other < node_count + index; other++)
		{
			if (!strcmp(bones[other].name, bone->name))
				return fail(MOD_RIG_FORMAT, error, error_size, "helper %d has the name of bone %d", index, other);
		}
		if (!matrix_inverse(bone->bind, bone->inverse_bind))
			return fail(MOD_RIG_SKELETON, error, error_size, "helper %d's bind has no inverse", index);
		token = json_skip(json, token);
	}
	*count = helper_count;

	return MOD_RIG_OK;
}

/* The rig of the bones `bones` (its nodes filled in) from the text; its
bones and rules filled in, else why not. */
static enum mod_rig_status rig_read(
	struct mod_rig *rig,
	char const *text,
	size_t length,
	char *error,
	size_t error_size)
{
	jsmn_parser parser;
	struct json json;
	enum mod_rig_status status = MOD_RIG_FORMAT;
	int token, pair, version = 0;
	int helpers_token = -1, bones_token = -1;
	int helper_count = 0, index;

	json.text = text;
	json.tokens = NULL;
	jsmn_init(&parser);
	json.count = jsmn_parse(&parser, text, length, NULL, 0);
	if (json.count < 1 || json.count > MAXIMUM_TOKENS)
		return fail(MOD_RIG_FORMAT, error, error_size, "not JSON");
	json.tokens = malloc((size_t)json.count * sizeof(*json.tokens));
	if (!json.tokens)
		return fail(MOD_RIG_FORMAT, error, error_size, "out of memory");
	jsmn_init(&parser);
	if (jsmn_parse(&parser, text, length, json.tokens, (unsigned int)json.count) != json.count)
	{
		fail(status, error, error_size, "not JSON");
		goto done;
	}
	if (json.tokens[0].type != JSMN_OBJECT)
	{
		fail(status, error, error_size, "not an object");
		goto done;
	}
	token = 1;
	for (pair = 0; pair < json.tokens[0].size; pair++)
	{
		if (json_equals(&json, token, "version") && json.tokens[token + 1].type == JSMN_PRIMITIVE &&
			json.tokens[token + 1].end - json.tokens[token + 1].start == 1 && text[json.tokens[token + 1].start] == '1')
			version = 1;
		else if (json_equals(&json, token, "helpers") && json.tokens[token + 1].type == JSMN_ARRAY)
			helpers_token = token + 1;
		else if (json_equals(&json, token, "bones") && json.tokens[token + 1].type == JSMN_ARRAY)
			bones_token = token + 1;
		else if (!json_equals(&json, token, "comment"))
		{
			fail(status, error, error_size, "\"%.*s\" not known", json.tokens[token].end - json.tokens[token].start,
				text + json.tokens[token].start);
			goto done;
		}
		token = json_skip(&json, token + 1);
	}
	if (version != 1 || helpers_token < 0 || bones_token < 0)
	{
		fail(status, error, error_size, "not version 1, or without its bones or helpers");
		goto done;
	}
	status = helpers_read(&json, bones_token, rig->bones, rig->node_count, &helper_count, error, error_size);
	if (status != MOD_RIG_OK)
		goto done;
	rig->bone_count = (short)(rig->node_count + helper_count);
	status = MOD_RIG_FORMAT;
	if (json.tokens[helpers_token].size > rig->bone_count - rig->node_count)
	{
		fail(status, error, error_size, "%d rules for %d helpers", json.tokens[helpers_token].size,
			rig->bone_count - rig->node_count);
		goto done;
	}
	rig->rule_count = (short)json.tokens[helpers_token].size;
	rig->rules = calloc((size_t)rig->rule_count + 1, sizeof(*rig->rules));
	if (!rig->rules)
	{
		fail(status, error, error_size, "out of memory");
		goto done;
	}
	token = helpers_token + 1;
	for (index = 0; index < rig->rule_count; index++)
	{
		if (json.tokens[token].type != JSMN_OBJECT)
		{
			status = fail(MOD_RIG_FORMAT, error, error_size, "rule %d not an object", index);
			goto done;
		}
		status = rule_compile(&json, token, rig->bones, rig->bone_count, rig->node_count, &rig->rules[index], error,
			error_size);
		if (status != MOD_RIG_OK)
			goto done;
		token = json_skip(&json, token);
	}
	status = MOD_RIG_OK;

done:
	free(json.tokens);

	return status;
}

/* ---------- private code: the springs' state */

static unsigned long key_slot(
	unsigned long long key,
	unsigned long capacity)
{
	key ^= key >> 33;
	key *= 0xff51afd7ed558ccdULL;
	key ^= key >> 33;

	return (unsigned long)key & (capacity - 1);
}

static int states_grow(
	struct mod_rig_states *states)
{
	unsigned long capacity = states->capacity ? states->capacity * 2 : 64;
	struct state_entry *entries = calloc(capacity, sizeof(*entries));
	unsigned long index;

	if (!entries)
		return 0;
	for (index = 0; index < states->capacity; index++)
	{
		struct state_entry *entry = &states->entries[index];
		unsigned long slot;

		if (!entry->key)
			continue;
		slot = key_slot(entry->key, capacity);
		while (entries[slot].key)
			slot = (slot + 1) & (capacity - 1);
		entries[slot] = *entry;
	}
	free(states->entries);
	states->entries = entries;
	states->capacity = capacity;

	return 1;
}

/* the entry of key, made (fresh) if there is none; NULL if memory is out */
static struct state_entry *states_find(
	struct mod_rig_states *states,
	unsigned long long key,
	short spring_count)
{
	struct state_entry *entry;
	unsigned long slot;

	if ((states->count + 1) * 4 > states->capacity * 3 && !states_grow(states))
		return NULL;
	slot = key_slot(key, states->capacity);
	while (states->entries[slot].key && states->entries[slot].key != key)
		slot = (slot + 1) & (states->capacity - 1);
	entry = &states->entries[slot];
	if (!entry->key)
	{
		memset(entry, 0, sizeof(*entry));
		entry->key = key;
		entry->fresh = 1;
		states->count++;
	}
	if (entry->spring_count != spring_count)
	{
		free(entry->springs);
		entry->springs = spring_count ? calloc(spring_count, sizeof(*entry->springs)) : NULL;
		entry->spring_count = entry->springs ? spring_count : 0;
		entry->fresh = 1;
	}

	return entry;
}

/* the entry of key, NULL if there is none */
static struct state_entry const *states_lookup(
	struct mod_rig_states const *states,
	unsigned long long key)
{
	unsigned long slot;

	if (!states || !states->capacity || !key)
		return NULL;
	slot = key_slot(key, states->capacity);
	while (states->entries[slot].key)
	{
		if (states->entries[slot].key == key)
			return &states->entries[slot];
		slot = (slot + 1) & (states->capacity - 1);
	}

	return NULL;
}

static void states_remove_slot(
	struct mod_rig_states *states,
	unsigned long slot)
{
	unsigned long mask = states->capacity - 1;
	unsigned long next;

	free(states->entries[slot].springs);
	memset(&states->entries[slot], 0, sizeof(states->entries[slot]));
	states->count--;
	/* the entries after it in its run moved back (linear probing's removal) */
	next = (slot + 1) & mask;
	while (states->entries[next].key)
	{
		unsigned long home = key_slot(states->entries[next].key, states->capacity);

		/* it may move back into the gap if its home is not after the gap */
		if (((next - home) & mask) >= ((next - slot) & mask))
		{
			states->entries[slot] = states->entries[next];
			memset(&states->entries[next], 0, sizeof(states->entries[next]));
			slot = next;
		}
		next = (next + 1) & mask;
	}

	return;
}

/* ---------- private code: evaluation */

/* the source's rotation away from its bind pose relative to its parent, in
its own bind frame (delta), its parent's world rotation and its bind
rotation relative to its parent: its world rotation is parent rest delta */
static void local_delta(
	struct mod_rig const *rig,
	double const (*rotations)[9],
	int source,
	double delta[9],
	double parent_rotation[9],
	double rest[9])
{
	int parent = rig->bones[source].parent;
	double relative[9], transposed[9];

	memcpy(rest, rig->rest_rotation[source], 9 * sizeof(double));
	if (parent >= 0)
		memcpy(parent_rotation, rotations[parent], 9 * sizeof(double));
	else
		/* a root: relative to the world, its bind its rest */
		rotation_identity(parent_rotation);
	rotation_transpose(parent_rotation, transposed);
	rotation_multiply(transposed, rotations[source], relative);
	rotation_transpose(rest, transposed);
	rotation_multiply(transposed, relative, delta);

	return;
}

static void evaluate_copy_rotation(
	struct mod_rig const *rig,
	struct mod_rig_rule const *rule,
	double const (*rotations)[9],
	float m[12])
{
	double delta[9], parent[9], rest[9], frame[9], q[4], part[9], world_delta[9];

	local_delta(rig, rotations, rule->source, delta, parent, rest);
	if (rule->space == MOD_RIG_SPACE_PARENT)
	{
		/* the same rotation in the parent's axes: rest delta rest^-1 */
		double in_parent[9];

		rotation_conjugate(rest, delta, in_parent);
		memcpy(delta, in_parent, sizeof(delta));
		memcpy(frame, parent, sizeof(frame));
	}
	else
	{
		/* the source's frame at its bind pose relative to its parent */
		rotation_multiply(parent, rest, frame);
	}
	if (rule->axes == 7)
	{
		quaternion_from_rotation(delta, q);
		quaternion_fraction(q, rule->fraction, part);
	}
	else
	{
		double angles[3];

		euler_from_rotation(delta, angles);
		angles[0] = (rule->axes & 1) ? angles[0] * rule->fraction : 0.0;
		angles[1] = (rule->axes & 2) ? angles[1] * rule->fraction : 0.0;
		angles[2] = (rule->axes & 4) ? angles[2] * rule->fraction : 0.0;
		rotation_from_euler(angles, part);
	}
	rotation_conjugate(frame, part, world_delta);
	matrix_turn(m, world_delta);

	return;
}

/* the twist of child relative to source about the child's axis (rest: the
child's bind rotation relative to the source's) */
static double source_child_twist(
	double const (*rotations)[9],
	double const rest_rotation[9],
	int source,
	int child,
	int axis)
{
	double relative[9], delta[9], transposed[9], q[4], unit[3];

	rotation_transpose(rotations[source], transposed);
	rotation_multiply(transposed, rotations[child], relative);
	rotation_transpose(rest_rotation, transposed);
	rotation_multiply(transposed, relative, delta);
	quaternion_from_rotation(delta, q);
	unit_axis(axis, unit);

	return twist_angle(q, unit);
}

static void evaluate_twist(
	struct mod_rig_rule const *rule,
	double const (*rotations)[9],
	double const rest_rotation[9],
	float m[12])
{
	double angle = source_child_twist(rotations, rest_rotation, rule->source, rule->target, rule->axis);
	double axis[3], r[9];

	/* (a mirrored frame's axis turns the other way about the world's) */
	if (matrix_mirrors(m))
		angle = -angle;
	own_axis(m, rule->axes, axis);
	rotation_from_axis_angle(axis, angle * rule->fraction, r);
	matrix_turn(m, r);

	return;
}

static void evaluate_aim(
	struct mod_rig_rule const *rule,
	float (*world)[12],
	struct mod_rig_instance const *instance,
	float m[12])
{
	double head[3], target[3], direction[3], pointing[3], r[9], limited[9];

	matrix_translation(m, head);
	if (rule->target == MOD_RIG_TARGET_CAMERA)
		target[0] = instance->camera[0], target[1] = instance->camera[1], target[2] = instance->camera[2];
	else
		matrix_translation(world[rule->target], target);
	direction[0] = target[0] - head[0];
	direction[1] = target[1] - head[1];
	direction[2] = target[2] - head[2];
	if (direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2] < 1e-14)
		return;
	own_axis(m, rule->axis, pointing);
	if (rule->type == MOD_RIG_LOOK_AT)
	{
		/* a frame whose axis points at the target and whose up axis is as
		near as it can be to the one its parent carries */
		double up[3], length, frame[3][3], current[9], wanted[9], transposed[9], along;
		int column;
		/* (axis, up, the third) x, y, z in a right-handed order, or not */
		int right_handed = ((rule->axis + 1) % 3) == rule->axes;

		own_axis(m, rule->axes, up);
		length = sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
		frame[0][0] = direction[0] / length, frame[0][1] = direction[1] / length, frame[0][2] = direction[2] / length;
		along = up[0] * frame[0][0] + up[1] * frame[0][1] + up[2] * frame[0][2];
		frame[1][0] = up[0] - along * frame[0][0];
		frame[1][1] = up[1] - along * frame[0][1];
		frame[1][2] = up[2] - along * frame[0][2];
		length = sqrt(frame[1][0] * frame[1][0] + frame[1][1] * frame[1][1] + frame[1][2] * frame[1][2]);
		if (length > 1e-6)
		{
			double s = right_handed ? 1.0 : -1.0;

			frame[1][0] /= length, frame[1][1] /= length, frame[1][2] /= length;
			frame[2][0] = s * (frame[0][1] * frame[1][2] - frame[0][2] * frame[1][1]);
			frame[2][1] = s * (frame[0][2] * frame[1][0] - frame[0][0] * frame[1][2]);
			frame[2][2] = s * (frame[0][0] * frame[1][1] - frame[0][1] * frame[1][0]);
			/* (a mirrored frame's rotation, as rotation_of has it, has its
			axes negated but the third, which the mirror turned already) */
			if (matrix_mirrors(m))
			{
				for (column = 0; column < 3; column++)
				{
					frame[0][column] = -frame[0][column];
					frame[1][column] = -frame[1][column];
				}
			}
			for (column = 0; column < 3; column++)
			{
				int which = column == rule->axis ? 0 : column == rule->axes ? 1 : 2;

				wanted[column] = frame[which][0];
				wanted[3 + column] = frame[which][1];
				wanted[6 + column] = frame[which][2];
			}
			rotation_of(m, current);
			rotation_transpose(current, transposed);
			rotation_multiply(wanted, transposed, r);
			rotation_limit_fraction(r, rule->values[0], rule->fraction, limited);
			matrix_turn(m, limited);
			return;
		}
	}
	rotation_between(pointing, direction, r);
	rotation_limit_fraction(r, rule->values[0], rule->fraction, limited);
	matrix_turn(m, limited);

	return;
}

static void evaluate_driven(
	struct mod_rig const *rig,
	struct mod_rig_rule const *rule,
	float (*world)[12],
	double const (*rotations)[9],
	struct mod_rig_instance const *instance,
	float m[12])
{
	double value = 0.0, t, angles[3], r[9];
	float offset[12];
	int row;

	switch (rule->driver)
	{
	case MOD_RIG_DRIVER_ANGLE:
	{
		double delta[9], parent[9], rest[9], q[4], unit[3];

		local_delta(rig, rotations, rule->source, delta, parent, rest);
		quaternion_from_rotation(delta, q);
		unit_axis(rule->axis, unit);
		value = twist_angle(q, unit);
		break;
	}
	case MOD_RIG_DRIVER_FUNCTION:
		value = instance->functions[rule->function];
		break;
	default:
	{
		double a[3], b[3];

		matrix_translation(world[rule->source], a);
		matrix_translation(world[rule->target], b);
		value = sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
		break;
	}
	}
	t = clamp01((value - rule->values[0]) / ((double)rule->values[1] - rule->values[0]));
	if (rule->curve == MOD_RIG_CURVE_SMOOTHSTEP)
		t = t * t * (3.0 - 2.0 * t);
	angles[0] = rule->values[5] * t;
	angles[1] = rule->values[6] * t;
	angles[2] = rule->values[7] * t;
	rotation_from_euler(angles, r);
	for (row = 0; row < 3; row++)
	{
		offset[row * 4 + 0] = (float)(r[row * 3 + 0] * (1.0 + (rule->values[8] - 1.0) * t));
		offset[row * 4 + 1] = (float)(r[row * 3 + 1] * (1.0 + (rule->values[9] - 1.0) * t));
		offset[row * 4 + 2] = (float)(r[row * 3 + 2] * (1.0 + (rule->values[10] - 1.0) * t));
		offset[row * 4 + 3] = (float)(rule->values[2 + row] * t);
	}
	matrix_multiply(m, offset, m);

	return;
}

static void spring_reset(
	struct spring_state *spring,
	double const tip[3])
{
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		spring->p[axis] = spring->previous[axis] = spring->target[axis] = spring->step_target[axis] = tip[axis];
		spring->v[axis] = 0.0;
	}
	spring->turned = 0;

	return;
}

/* the step a time falls in: ticks are whole steps, a little under one
counts as it */
static long long step_of(
	double seconds)
{
	return (long long)floor(seconds / MOD_RIG_SPRING_STEP + 1e-6);
}

/* a spring's helper turned by its drive (in its own frame, times the
object's function) */
static void spring_drive(
	struct mod_rig_rule const *rule,
	struct mod_rig_instance const *instance,
	float m[12])
{
	double drive, angles[3], d[9], basis[9], world_drive[9];

	if (rule->function == MOD_RIG_NO_FUNCTION)
		return;
	drive = instance->functions[rule->function];
	angles[0] = rule->values[5] * drive;
	angles[1] = rule->values[6] * drive;
	angles[2] = rule->values[7] * drive;
	rotation_from_euler(angles, d);
	rotation_of(m, basis);
	rotation_conjugate(basis, d, world_drive);
	matrix_turn(m, world_drive);

	return;
}

/* a spring stepped to the clock's time from the pose its helper is carried
in (m, driven), and its helper turned towards its tip */
static void spring_step(
	struct mod_rig_rule const *rule,
	struct spring_state *spring,
	struct spring_clock const *clock,
	float m[12])
{
	double head[3], along[3], tip[3], out[3], from[3], to[3], r[9], transposed[9];
	double length = rule->values[4];
	double gravity = rule->values[2] * MOD_RIG_GRAVITY;
	double alpha;
	long long step;
	int reset = clock->reset;
	int axis;

	matrix_translation(m, head);
	own_axis(m, rule->axis, along);
	for (axis = 0; axis < 3; axis++)
		tip[axis] = head[axis] + along[axis] * length;
	if (!reset)
	{
		double jump = 0.0;

		for (axis = 0; axis < 3; axis++)
			jump += (tip[axis] - spring->target[axis]) * (tip[axis] - spring->target[axis]);
		reset = jump > (double)MOD_RIG_SPRING_JUMP * MOD_RIG_SPRING_JUMP;
	}
	if (reset)
	{
		spring_reset(spring, tip);
		return;
	}
	for (step = clock->steps_from + 1; step <= clock->steps_to; step++)
	{
		/* the target where it was at this step's time, between the last
		frame's sample and this one's */
		double s = clock->seconds > clock->target_seconds ?
			clamp01((step * MOD_RIG_SPRING_STEP - clock->target_seconds) / (clock->seconds - clock->target_seconds)) :
			1.0;
		double h = MOD_RIG_SPRING_STEP;

		for (axis = 0; axis < 3; axis++)
		{
			/* damped against the target's own velocity: a body moving steadily
			carries the tip along without lag, its accelerations swing it */
			double target = spring->target[axis] + (tip[axis] - spring->target[axis]) * s;
			double target_velocity, acceleration;

			/* after a gap longer than a frame's steps, no velocity across it */
			if (clock->skipped && step == clock->steps_from + 1)
				spring->step_target[axis] = target;
			target_velocity = (target - spring->step_target[axis]) / h;
			acceleration = -rule->values[0] * (spring->p[axis] - target) -
				rule->values[1] * (spring->v[axis] - target_velocity);
			if (axis == 2)
				acceleration -= gravity;
			spring->previous[axis] = spring->p[axis];
			spring->step_target[axis] = target;
			spring->v[axis] += h * acceleration;
			spring->p[axis] += h * spring->v[axis];
		}
	}
	memcpy(spring->target, tip, sizeof(tip));
	/* drawn between the last two steps */
	alpha = clamp01((clock->seconds - clock->steps_to * MOD_RIG_SPRING_STEP) / MOD_RIG_SPRING_STEP);
	for (axis = 0; axis < 3; axis++)
	{
		out[axis] = spring->previous[axis] + (spring->p[axis] - spring->previous[axis]) * alpha;
		from[axis] = tip[axis] - head[axis];
		to[axis] = out[axis] - head[axis];
	}
	rotation_between(from, to, r);
	rotation_limit_fraction(r, rule->values[3], 1.0, spring->turn);
	/* the turn as the frame its parent carries it in has it, for the other
	poses drawn of it */
	rotation_of(m, spring->frame);
	rotation_transpose(spring->frame, transposed);
	rotation_conjugate(transposed, spring->turn, spring->local);
	spring->turned = 1;
	matrix_turn(m, spring->turn);

	return;
}

/* a spring's helper turned as its last step left it: the same turn in the
pose it stepped in, else the same turn relative to the frame its parent
carries it in */
static void spring_apply(
	struct spring_state const *spring,
	float m[12])
{
	double frame[9], turn[9];

	if (!spring->turned)
		return;
	rotation_of(m, frame);
	if (!memcmp(frame, spring->frame, sizeof(frame)))
	{
		matrix_turn(m, spring->turn);
	}
	else
	{
		rotation_conjugate(frame, spring->local, turn);
		matrix_turn(m, turn);
	}

	return;
}

/* each bone's skin matrix (palette) and world matrix (world) in the
instance's pose; its springs stepped (stepped, and the clock) or as they
were left (held), or following their parents (neither) */
static enum mod_rig_status rig_pose(
	struct mod_rig *rig,
	struct mod_rig_instance const *instance,
	struct state_entry *stepped,
	struct state_entry const *held,
	struct spring_clock const *clock,
	float (*palette)[12],
	float (*world_out)[12])
{
	float world_local[STACK_BONES][12];
	double rotations_local[STACK_BONES][9];
	float (*world)[12] = world_out;
	double (*rotations)[9] = rotations_local;
	int index;

	if (!instance->node_matrices || instance->node_count < rig->node_count)
		return MOD_RIG_NODES;
	if (!palette)
		palette = rig->scratch_palette;
	if (rig->bone_count > STACK_BONES)
		rotations = rig->scratch_rotations;
	if (!world)
		world = rig->bone_count > STACK_BONES ? rig->scratch_world : world_local;
	for (index = 0; index < rig->node_count; index++)
	{
		memcpy(palette[index], instance->node_matrices[index], sizeof(palette[index]));
		matrix_multiply(instance->node_matrices[index], rig->bones[index].bind, world[index]);
		rotation_of(world[index], rotations[index]);
	}
	for (index = 0; index < rig->order_count; index++)
	{
		struct mod_rig_rule const *rule = &rig->order[index];
		int bone = rule->bone;
		int parent = rig->bones[bone].parent;
		float *m = world[bone];

		/* carried by its parent (a helper always has one) */
		matrix_multiply(world[parent], rig->rest_local[bone], m);
		switch (rule->type)
		{
		case MOD_RIG_COPY_ROTATION:
			evaluate_copy_rotation(rig, rule, (double const (*)[9])rotations, m);
			break;
		case MOD_RIG_TWIST:
			evaluate_twist(rule, (double const (*)[9])rotations, rig->twist_rest[index], m);
			break;
		case MOD_RIG_AIM:
		case MOD_RIG_LOOK_AT:
			evaluate_aim(rule, world, instance, m);
			break;
		case MOD_RIG_DRIVEN:
			evaluate_driven(rig, rule, world, (double const (*)[9])rotations, instance, m);
			break;
		case MOD_RIG_SPRING:
			spring_drive(rule, instance, m);
			if (stepped)
				spring_step(rule, &stepped->springs[rig->spring_index[index]], clock, m);
			else if (held)
				spring_apply(&held->springs[rig->spring_index[index]], m);
			break;
		default:
			break;
		}
		matrix_multiply(m, rig->bones[bone].inverse_bind, palette[bone]);
		rotation_of(m, rotations[bone]);
	}

	return MOD_RIG_OK;
}

/* ---------- public code */

unsigned int mod_rig_name_hash(
	char const *name,
	size_t length)
{
	unsigned int hash = 2166136261u;
	size_t index;

	for (index = 0; index < length; index++)
	{
		unsigned char c = (unsigned char)name[index];

		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		hash = (hash ^ c) * 16777619u;
	}

	return hash;
}

struct mod_rig *mod_rig_new(
	struct mod_rig_node const *nodes,
	short node_count,
	char const *json,
	size_t length,
	enum mod_rig_status *status,
	char *error,
	size_t error_size)
{
	struct mod_rig *rig = calloc(1, sizeof(*rig));
	enum mod_rig_status result = MOD_RIG_FORMAT;
	int index;

	if (error && error_size)
		error[0] = 0;
	if (!rig || !(rig->bones = calloc(MOD_RIG_BONES_MAXIMUM, sizeof(*rig->bones))))
	{
		fail(result, error, error_size, "out of memory");
		goto done;
	}
	if (node_count <= 0 || node_count > MOD_RIG_NODES_MAXIMUM)
	{
		result = fail(MOD_RIG_SKELETON, error, error_size, "%d nodes (1 to %d)", node_count, MOD_RIG_NODES_MAXIMUM);
		goto done;
	}
	rig->node_count = node_count;
	for (index = 0; index < node_count; index++)
	{
		struct mod_rig_bone *bone = &rig->bones[index];

		bone->name_hash = mod_rig_name_hash(nodes[index].name, strlen(nodes[index].name));
		name_copy(bone->name, nodes[index].name, strlen(nodes[index].name));
		bone->parent = nodes[index].parent;
		bone->flags = MOD_RIG_BONE_NODE;
		bone->node = (short)index;
		memcpy(bone->bind, nodes[index].bind, sizeof(bone->bind));
		if (!matrix_inverse(bone->bind, bone->inverse_bind))
		{
			result = fail(MOD_RIG_SKELETON, error, error_size, "node %d's bind has no inverse", index);
			goto done;
		}
	}
	result = rig_read(rig, json, length, error, error_size);
	if (result != MOD_RIG_OK)
		goto done;
	/* (the bones read: only theirs kept) */
	{
		struct mod_rig_bone *bones = realloc(rig->bones, (size_t)rig->bone_count * sizeof(*rig->bones));

		if (bones)
			rig->bones = bones;
	}
	result = rig_prepare(rig, error, error_size);

done:
	if (result != MOD_RIG_OK)
	{
		mod_rig_delete(rig);
		rig = NULL;
	}
	if (status)
		*status = result;

	return rig;
}

void mod_rig_delete(
	struct mod_rig *rig)
{
	if (!rig)
		return;
	free(rig->bones);
	free(rig->rules);
	free(rig->rest_local);
	free(rig->order);
	free(rig->spring_index);
	free(rig->rest_rotation);
	free(rig->twist_rest);
	free(rig->scratch_rotations);
	free(rig->scratch_world);
	free(rig->scratch_palette);
	free(rig);

	return;
}

short mod_rig_bone_count(
	struct mod_rig const *rig)
{
	return rig->bone_count;
}

short mod_rig_node_count(
	struct mod_rig const *rig)
{
	return rig->node_count;
}

short mod_rig_spring_count(
	struct mod_rig const *rig)
{
	return rig->spring_count;
}

size_t mod_rig_size(
	struct mod_rig const *rig)
{
	size_t helpers = (size_t)(rig->bone_count - rig->node_count) + 1;

	return sizeof(*rig) + (size_t)rig->bone_count * (sizeof(*rig->bones) + sizeof(*rig->rest_local) +
		sizeof(*rig->rest_rotation) + sizeof(*rig->scratch_palette)) +
		((size_t)rig->rule_count + 1) * sizeof(*rig->rules) +
		helpers * (sizeof(*rig->order) + sizeof(*rig->spring_index) + sizeof(*rig->twist_rest)) +
		(rig->scratch_rotations ? (size_t)rig->bone_count * (sizeof(*rig->scratch_rotations) +
			sizeof(*rig->scratch_world)) : 0);
}

struct mod_rig_bone const *mod_rig_bones(
	struct mod_rig const *rig)
{
	return rig->bones;
}

struct mod_rig_rule const *mod_rig_rules(
	struct mod_rig const *rig,
	short *count)
{
	*count = rig->rule_count;

	return rig->rules;
}

enum mod_rig_status mod_rig_step(
	struct mod_rig *rig,
	struct mod_rig_states *states,
	struct mod_rig_instance const *instance,
	float (*palette)[12],
	float (*world)[12])
{
	struct state_entry *entry = NULL;
	struct spring_clock clock;
	enum mod_rig_status status;

	if (!instance->node_matrices || instance->node_count < rig->node_count)
		return MOD_RIG_NODES;
	memset(&clock, 0, sizeof(clock));
	if (rig->spring_count && states && instance->key)
	{
		entry = states_find(states, instance->key, rig->spring_count);
		if (entry && !entry->springs)
			entry = NULL;
	}
	if (entry)
	{
		double seconds = instance->game_seconds;

		/* stepped to this time already (another draw of it this frame) */
		if (!entry->fresh && seconds == entry->seen && !palette && !world)
			return MOD_RIG_OK;
		clock.reset = entry->fresh || seconds - entry->seen > MOD_RIG_STATE_FORGET_SECONDS ||
			entry->target_seconds - seconds > MOD_RIG_SPRING_HOLD;
		clock.seconds = seconds;
		/* a little back in time (the clock drawn between ticks as a pause
		ends): held where they were */
		if (!clock.reset && seconds < entry->target_seconds)
			clock.seconds = entry->target_seconds;
		clock.target_seconds = entry->target_seconds;
		clock.steps_to = step_of(clock.seconds);
		clock.steps_from = clock.reset ? clock.steps_to : entry->step;
		if (clock.steps_to - clock.steps_from > (long long)MOD_RIG_SPRING_STEPS_MAXIMUM)
		{
			clock.steps_from = clock.steps_to - MOD_RIG_SPRING_STEPS_MAXIMUM;
			clock.skipped = 1;
		}
	}
	status = rig_pose(rig, instance, entry, entry, &clock, palette, world);
	if (entry && status == MOD_RIG_OK)
	{
		entry->step = clock.steps_to;
		entry->seen = instance->game_seconds;
		entry->target_seconds = clock.seconds;
		entry->fresh = 0;
	}

	return status;
}

enum mod_rig_status mod_rig_evaluate(
	struct mod_rig *rig,
	struct mod_rig_states const *states,
	struct mod_rig_instance const *instance,
	float (*palette)[12],
	float (*world)[12])
{
	struct state_entry const *entry = NULL;

	if (rig->spring_count && instance->key)
	{
		entry = states_lookup(states, instance->key);
		if (entry && entry->spring_count != rig->spring_count)
			entry = NULL;
	}

	return rig_pose(rig, instance, NULL, entry, NULL, palette, world);
}

struct mod_rig_states *mod_rig_states_new(
	void)
{
	return calloc(1, sizeof(struct mod_rig_states));
}

void mod_rig_states_clear(
	struct mod_rig_states *states)
{
	unsigned long index;

	for (index = 0; index < states->capacity; index++)
		free(states->entries[index].springs);
	free(states->entries);
	states->entries = NULL;
	states->capacity = states->count = 0;

	return;
}

void mod_rig_states_delete(
	struct mod_rig_states *states)
{
	if (!states)
		return;
	mod_rig_states_clear(states);
	free(states);

	return;
}

int mod_rig_states_spring(
	struct mod_rig_states const *states,
	unsigned long long key,
	short spring,
	double position[3],
	double velocity[3])
{
	struct state_entry const *entry = states_lookup(states, key);

	if (!entry || spring < 0 || spring >= entry->spring_count)
		return 0;
	memcpy(position, entry->springs[spring].p, 3 * sizeof(double));
	memcpy(velocity, entry->springs[spring].v, 3 * sizeof(double));

	return 1;
}

long mod_rig_states_count(
	struct mod_rig_states const *states)
{
	return (long)states->count;
}

void mod_rig_states_age(
	struct mod_rig_states *states,
	double game_seconds)
{
	unsigned long index = 0;

	while (index < states->capacity)
	{
		struct state_entry *entry = &states->entries[index];

		if (entry->key && (game_seconds - entry->seen > MOD_RIG_STATE_FORGET_SECONDS ||
			entry->target_seconds - game_seconds > MOD_RIG_SPRING_HOLD))
		{
			states_remove_slot(states, index);
			continue; /* an entry may have moved into this slot */
		}
		index++;
	}

	return;
}

void mod_rig_states_forget(
	struct mod_rig_states *states,
	unsigned long low)
{
	unsigned long index = 0;

	while (index < states->capacity)
	{
		struct state_entry *entry = &states->entries[index];

		if (entry->key && (entry->key & 0xffffffffULL) == ((unsigned long long)low & 0xffffffffULL))
		{
			states_remove_slot(states, index);
			continue;
		}
		index++;
	}

	return;
}
